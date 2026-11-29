/* Shared by supmea_ref.cpp (Arduino sources) and supmea_port.cpp (CubeIDE sources).
 *
 * One process = one boot. The persisted state (RTC backup DR0..DR13 and the
 * 8 KB EEPROM image) is loaded from a state file, the accumulator is
 * initialized, scripted Supmea Modbus replies are sampled, and the state is
 * written back. Each sample prints one line with every FlowMeterMetrics field
 * (floats as %a, exact), the number of Modbus requests and the delay spent.
 *
 * Script line: S <epoch> <trusted 0|1> <totals code> <6 hex words> <live code> <10 hex words>
 * Codes: 0 ok, 1 response timeout, 2 CRC error, 3 Modbus exception (illegal address). */
#ifndef SUPMEA_COMMON_H
#define SUPMEA_COMMON_H
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

struct ScriptSample
{
  uint32_t epoch;
  int trusted;
  int totalsCode;
  uint16_t totals[6];
  int liveCode;
  uint16_t live[10];
};

/* Modbus reply source shared by both fakes. */
struct ScriptedModbus
{
  const ScriptSample *sample = nullptr;
  unsigned requests = 0U;
  uint32_t delayMs = 0U;
  /* Returns the script code for a request and fills registers on success. */
  int read(uint16_t address, uint16_t count, uint16_t *out)
  {
    ++requests;
    if (!sample) return 1;
    if (address == 90U && count == 6U)
    {
      if (sample->totalsCode == 0) std::memcpy(out, sample->totals, sizeof(sample->totals));
      return sample->totalsCode;
    }
    if (address == 98U && count <= 10U)
    {
      if (sample->liveCode == 0) std::memcpy(out, sample->live, count * sizeof(uint16_t));
      return sample->liveCode;
    }
    return 3;
  }
};
extern ScriptedModbus g_modbus;

inline std::vector<ScriptSample> loadScript(const char *path)
{
  std::vector<ScriptSample> samples;
  FILE *f = std::fopen(path, "r");
  if (!f) return samples;
  char tag[4];
  while (std::fscanf(f, "%3s", tag) == 1)
  {
    ScriptSample s{};
    unsigned long epoch;
    unsigned w;
    if (std::fscanf(f, "%lu %d %d", &epoch, &s.trusted, &s.totalsCode) != 3) break;
    s.epoch = static_cast<uint32_t>(epoch);
    for (auto &r : s.totals) { if (std::fscanf(f, "%x", &w) != 1) break; r = static_cast<uint16_t>(w); }
    if (std::fscanf(f, "%d", &s.liveCode) != 1) break;
    for (auto &r : s.live) { if (std::fscanf(f, "%x", &w) != 1) break; r = static_cast<uint16_t>(w); }
    samples.push_back(s);
  }
  std::fclose(f);
  return samples;
}

/* State file: 14 little-endian backup words followed by the 8 KB EEPROM image. */
template <typename WriteBackup>
inline void loadState(const char *path, WriteBackup writeBackup, uint8_t *flash)
{
  uint32_t words[14] = {};
  std::memset(flash, 0xFF, 8192U);
  if (FILE *f = std::fopen(path, "rb"))
  {
    if (std::fread(words, 4, 14, f) == 14U) (void)std::fread(flash, 1, 8192U, f);
    std::fclose(f);
  }
  for (uint32_t i = 0; i < 14U; ++i) writeBackup(i, words[i]);
}

template <typename ReadBackup>
inline void saveState(const char *path, ReadBackup readBackup, const uint8_t *flash)
{
  uint32_t words[14];
  for (uint32_t i = 0; i < 14U; ++i) words[i] = readBackup(i);
  FILE *f = std::fopen(path, "wb");
  if (!f) std::exit(4);
  std::fwrite(words, 4, 14, f);
  std::fwrite(flash, 1, 8192U, f);
  std::fclose(f);
}

/* Exact IEEE-754 bits (MinGW's printf("%a") is unreliable). */
inline unsigned long floatBits(float value)
{
  uint32_t bits;
  std::memcpy(&bits, &value, sizeof(bits));
  return static_cast<unsigned long>(bits);
}

template <typename Metrics>
inline void printMetrics(const Metrics &m)
{
  std::printf("M flow=%08lx vel=%08lx day=%08lx month=%08lx year=%08lx fwd=%llu rev=%llu net=%lld alarm=%lu "
              "type=%u src=%u quality=%u live=%d cumulative=%d period=%d rtc=%d requests=%u delay=%lu\n",
              floatBits(m.flowRateM3h), floatBits(m.velocityMps),
              floatBits(m.volumeTodayM3), floatBits(m.volumeThisMonthM3),
              floatBits(m.volumeThisYearM3),
              static_cast<unsigned long long>(m.forwardTotalLiters),
              static_cast<unsigned long long>(m.reverseTotalLiters),
              static_cast<long long>(m.netTotalLiters), static_cast<unsigned long>(m.alarmFlags),
              static_cast<unsigned>(m.type), static_cast<unsigned>(m.periodSource),
              static_cast<unsigned>(m.periodQuality), m.liveDataValid ? 1 : 0,
              m.cumulativeTotalsValid ? 1 : 0, m.periodTotalsValid ? 1 : 0, m.rtcValid ? 1 : 0,
              g_modbus.requests, static_cast<unsigned long>(g_modbus.delayMs));
}

/* FNV-1a over calendar keys: every 3607 s from 2024 to 2099, and every 300 s
 * through the April and October Cairo transition windows of every year. */
template <typename Keys, typename Fn>
inline void calendarDigest(Fn getKeys)
{
  uint32_t hash = 2166136261UL;
  unsigned long count = 0, failures = 0;
  auto add = [&](uint32_t epoch) {
    Keys k{};
    if (!getKeys(epoch, k)) { ++failures; return; }
    const uint32_t parts[4] = {k.day, k.month, k.year, static_cast<uint32_t>(static_cast<int32_t>(k.utcOffsetMinutes))};
    for (uint32_t p : parts)
      for (int b = 0; b < 4; ++b) hash = (hash ^ ((p >> (8 * b)) & 0xFFU)) * 16777619UL;
    ++count;
  };
  for (uint32_t e = 1704067200UL; e < 4102444800UL; e += 3607UL) add(e);
  for (uint32_t year = 2024; year < 2100; ++year)
  {
    uint32_t days = 0;
    for (uint32_t y = 1970; y < year; ++y) days += (y % 4 == 0 && (y % 100 != 0 || y % 400 == 0)) ? 366 : 365;
    const bool leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
    const uint32_t jan1 = days * 86400UL;
    const uint32_t april20 = jan1 + (31 + (leap ? 29 : 28) + 31 + 19) * 86400UL;
    const uint32_t october20 = jan1 + (leap ? 293 : 292) * 86400UL;
    for (uint32_t e = april20; e < april20 + 16 * 86400UL; e += 300UL) add(e);
    for (uint32_t e = october20; e < october20 + 16 * 86400UL; e += 300UL) add(e);
    add(jan1 - 1U); add(jan1); // year boundary
  }
  std::printf("CALENDAR count=%lu failures=%lu hash=%08lx\n", count, failures, static_cast<unsigned long>(hash));
}

#endif
