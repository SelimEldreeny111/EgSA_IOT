/* Drives the REAL WIOT_STM32CubeIDE application sources on the host.
 * Modes print machine-readable lines "KEY=VALUE" on stdout; logs go to stderr. */
#include "app/AppState.hpp"
#include "comm/CommandHandler.hpp"
#include "comm/PacketCodec.hpp"
#include "comm/TelemetryPayload.hpp"
#include "config/AppConfig.hpp"
#include "devices/BatteryMonitor.hpp"
#include "devices/Rtc.hpp"
#include "generated/sensor.pb.h"
#include "comm/SensorPayloadMapper.hpp"
#include "platform/PowerResetCounter.hpp"
#include "platform/Watchdog.hpp"
#include "platform/WatchdogResetCounter.hpp"
#include "platform/Stm32Platform.hpp"
#include "storage/TelemetryArchive.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

static void hexOut(const char *key, const uint8_t *d, size_t n)
{
  std::printf("%s=", key);
  for (size_t i = 0; i < n; ++i) std::printf("%02x", d[i]);
  std::printf("\n");
}
static std::vector<uint8_t> unhex(const char *s)
{
  std::vector<uint8_t> v; size_t n = std::strlen(s);
  for (size_t i = 0; i + 1 < n; i += 2) { unsigned b; std::sscanf(s + i, "%2x", &b); v.push_back(static_cast<uint8_t>(b)); }
  return v;
}
/* Mirrors Application.cpp sensorNodeSetup() state initialisation (no radio). */
static void bootLikeSensorNode()
{
  AppRuntimeState &state = appState();
  (void)state; // node status keeps its boot value (2 = unknown), as in sensorNodeSetup()
  refreshEnabledSensorSummary();
  initializeBatteryMonitor();
  refreshBatteryVoltage();
  initializeRtc();
  if (!isRtcTimeSet()) setRtcEpoch(AppConfig::kDefaultRtcEpoch);
}
int main(int argc, char **argv)
{
  SerialMon.echoToStdout = std::getenv("WIOT_ECHO") != nullptr;
  if (argc < 2) { std::fprintf(stderr, "usage\n"); return 2; }
  const std::string mode = argv[1];
  TelemetryArchive::begin(); // as sensorNodeSetup(): probes SPI1 (no chip fitted in this tool)
  g_fakeAdcValue = argc > 2 && mode == "boot-status" ? static_cast<uint32_t>(std::atoi(argv[2])) : 2048U;
  if (mode == "boot-status" || mode == "status-after-hnda" || mode == "telemetry" || mode == "status-failed-tuf")
  {
    bootLikeSensorNode();
    if (mode == "status-after-hnda")
    {
      SoilMoistureTemperatureData d{23.4F, 41.5F, true};
      updateSoilMoistureTemperatureMetrics(d);
    }
    if (mode == "status-failed-tuf")
    {
      FlowData failed{};            // every TUF transaction failed
      updateFlowMetrics(failed);
    }
    uint8_t out[AppConfig::kCodecBufferSize]{}; size_t len = 0U;
    bool ok;
    if (mode == "telemetry")
    {
      CMD_Message cmd = CMD_Message_init_zero; cmd.node_id = AppConfig::kNodeId; cmd.cmd_id = 4;
      ok = handleGetTelemetryCommand(&cmd, out, len);
    }
    else ok = buildEncryptedStatusPayload(out, sizeof(out), len);
    std::printf("OK=%d\nLEN=%u\n", ok ? 1 : 0, static_cast<unsigned>(len));
    hexOut("FRAME", out, len);
    std::printf("PREFIX=%s\n", kMqttCompanyTopicPrefix);
    std::printf("NODE_ID=%u\nSENSOR_MASK=%u\nACTIVE=%u\nBATTERY=%.4f\nSRATE_MS=%lu\nSTRAN_MS=%lu\n",
        AppConfig::kNodeId, appState().sensorMask, appState().activeSensorCount, appState().batteryVoltage,
        static_cast<unsigned long>(appState().samplingPeriodMs), static_cast<unsigned long>(appState().transmissionPeriodMs));
    return ok ? 0 : 1;
  }
  if (mode == "decode-cmd" && argc > 2)
  {
    bootLikeSensorNode();
    std::vector<uint8_t> f = unhex(argv[2]);
    CMD_Message cmd = CMD_Message_init_zero;
    const bool ok = decodeEncryptedCommandPayload(f.data(), f.size(), cmd);
    std::printf("DECODE_OK=%d\n", ok ? 1 : 0);
    if (!ok) return 1;
    std::printf("NODE_ID=%lu\nCMD_ID=%lu\nCMD_DATA=%llu\n", static_cast<unsigned long>(cmd.node_id),
        static_cast<unsigned long>(cmd.cmd_id), static_cast<unsigned long long>(cmd.cmd_data));
    const bool broadcast = argc > 3 && std::strcmp(argv[3], "broadcast") == 0;
    handleCommand(cmd, broadcast);
    std::printf("AFTER_SRATE_MS=%lu\nAFTER_STRAN_MS=%lu\nAFTER_EPOCH=%lu\nAFTER_NODE_STATUS=%u\n",
        static_cast<unsigned long>(appState().samplingPeriodMs), static_cast<unsigned long>(appState().transmissionPeriodMs),
        static_cast<unsigned long>(getEpochTime()), appState().nodeStatus);
    return 0;
  }
  if (mode == "reply-cmd" && argc > 2)
  {
    /* Full node path for one command: decrypt, apply, build the ACK reply. */
    bootLikeSensorNode();
    std::vector<uint8_t> f = unhex(argv[2]);
    CMD_Message cmd = CMD_Message_init_zero;
    if (!decodeEncryptedCommandPayload(f.data(), f.size(), cmd)) { std::printf("DECODE_OK=0\n"); return 1; }
    const bool applied = cmd.cmd_id == CMD_GET_TELEMETRY ? true : handleCommand(cmd, false);
    uint8_t out[AppConfig::kCodecBufferSize]{}; size_t len = 0U;
    const bool ok = handleGetTelemetryCommand(&cmd, out, len, applied);
    std::printf("DECODE_OK=1\nAPPLIED=%d\nREPLY_OK=%d\nNODE_ID=%u\n", applied ? 1 : 0, ok ? 1 : 0, AppConfig::kNodeId);
    hexOut("FRAME", out, len);
    return ok ? 0 : 1;
  }
  if (mode == "rtc-roundtrip")
  {
    initializeRtc();
    unsigned failures = 0, checked = 0; uint32_t firstBad = 0;
    /* every day 2000-01-01 .. 2099-12-31 at a varying second-of-day */
    for (uint32_t e = 946684800UL; e < 4102444800UL; e += 86400UL + 3607UL)
    {
      setRtcEpoch(e); const uint32_t r = getEpochTime(); ++checked;
      if (r != e) { if (!failures) firstBad = e; ++failures; }
    }
    std::printf("RTC_CHECKED=%u\nRTC_FAILURES=%u\nRTC_FIRST_BAD=%lu\n", checked, failures, static_cast<unsigned long>(firstBad));
    const uint32_t probes[] = {0UL, 1UL, 946684799UL, 1704067200UL, 4102444799UL, 4102444800UL, 4294967295UL};
    for (uint32_t p : probes) { setRtcEpoch(p); std::printf("RTC_SET_%lu=%lu\n", static_cast<unsigned long>(p), static_cast<unsigned long>(getEpochTime())); }
    return 0;
  }
  if (mode == "counter-commands")
  {
    /* Arduino tests/remote_wake/remote_wake_test.cpp:273-284 sequence, run on the
     * port's real handleCommand + generated reset counters against the emulated EEPROM. */
    extern bool g_fakeFlashFailFlush;
    extern uint8_t g_fakeFlashImage[8192];
    extern WatchdogStage g_fakeWatchdogStage;
    unsigned failures = 0U;
    auto expect = [&](const char *name, bool ok) { std::printf("%s %s\n", ok ? "PASS" : "FAIL", name); if (!ok) ++failures; };
    /* Arduino counter record: magic, version 1, count, ~count, FNV-1a of the first 16 bytes. */
    auto seed = [](uint32_t address, uint32_t magic, uint32_t count) {
      const uint32_t head[4] = {magic, 1U, count, ~count};
      uint32_t hash = 2166136261UL;
      const uint8_t *bytes = reinterpret_cast<const uint8_t *>(head);
      for (size_t i = 0; i < sizeof(head); ++i) hash = (hash ^ bytes[i]) * 16777619UL;
      std::memcpy(g_fakeFlashImage + address, head, sizeof(head));
      std::memcpy(g_fakeFlashImage + address + sizeof(head), &hash, sizeof(hash));
    };
    seed(232U, 0x50574331UL, 3U);
    WatchdogResetCounter::initialize(true);
    PowerResetCounter::initialize(false);
    expect("boot counts: IWDG reset counted, power count loaded (wdt=1 power=3)",
           hardwareWatchdogResetCount() == 1U && powerResetCount() == 3U);
    Telemetry t = Telemetry_init_zero;
    populateSensorPayloadFields(t, appState());
    expect("telemetry carries wdt_reset_count=1 power_reset_count=3", t.wdt_reset_count == 1U && t.power_reset_count == 3U);
    const uint32_t node = AppConfig::kNodeId;
    CMD_Message c = CMD_Message_init_zero;
    c = {node, CMD_CLEAR_POWER_RESETS, 0U, 9001U};
    expect("CLEAR_POWER_RESETS direct data=0 request=9001 applied", handleCommand(c, false) && powerResetCount() == 0U && hardwareWatchdogResetCount() == 1U);
    expect("clear runs under the ResetCounterStorage watchdog stage", g_fakeWatchdogStage == WatchdogStage::ResetCounterStorage);
    expect("duplicate 9001 returns applied without a new effect", handleCommand(c, false));
    c = {node, CMD_CLEAR_WDT_RESETS, 0U, 9002U};
    expect("CLEAR_WDT_RESETS applied", handleCommand(c, false) && hardwareWatchdogResetCount() == 0U);
    c = {node, CMD_CLEAR_WDT_RESETS, 1U, 9003U};
    expect("CLEAR_WDT_RESETS data=1 rejected", !handleCommand(c, false));
    c = {node, CMD_CLEAR_WDT_RESETS, 0U, 0U};
    expect("CLEAR_WDT_RESETS request_id=0 rejected", !handleCommand(c, false));
    c = {node, CMD_CLEAR_POWER_RESETS, 0U, 9004U};
    expect("CLEAR_POWER_RESETS on broadcast rejected", !handleCommand(c, true));
    c = {node + 98U, CMD_CLEAR_POWER_RESETS, 0U, 9005U};
    expect("CLEAR_POWER_RESETS for another node rejected", !handleCommand(c, false));
    seed(192U, 0x57444331UL, 1U); // stored count 1, RAM 0: the clear must commit
    g_fakeFlashFailFlush = true;
    c = {node, CMD_CLEAR_WDT_RESETS, 0U, 9006U};
    expect("clear with a failing flash commit is reported as failed", !handleCommand(c, false) && !WatchdogResetCounter::storageHealthy());
    g_fakeFlashFailFlush = false;
    c = {node, CMD_CLEAR_WDT_RESETS, 0U, 9007U};
    expect("next clear succeeds and restores health", handleCommand(c, false) && WatchdogResetCounter::storageHealthy());
    std::printf("COUNTER_COMMAND_FAILURES=%u\n", failures);
    return failures ? 1 : 0;
  }
  if (mode == "battery")
  {
    for (int i = 2; i < argc; ++i) { g_fakeAdcValue = static_cast<uint32_t>(std::atoi(argv[i])); std::printf("BATTERY_%s=%.6f\n", argv[i], static_cast<double>(readBatteryVoltage())); }
    return 0;
  }
  std::fprintf(stderr, "unknown mode\n");
  return 2;
}
