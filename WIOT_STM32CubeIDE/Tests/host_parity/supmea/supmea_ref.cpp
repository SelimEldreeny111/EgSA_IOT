/* Reference side: the UNMODIFIED Arduino SupmeaSensor.cpp, FlowMeterManager.cpp,
 * SupmeaPeriodAccumulator.cpp and RTC.cpp, linked against host fakes
 * (ref_config.h + Node/IoT_Node_Encrypted/tests/rtc_supmea/fakes). */
#include "devices/RTC.h"
#include "app/AppState.h"
#include "app/FlowMeterManager.h"
#include "devices/TufSensor.h"
#include "platform/Watchdog.h"
#include "EEPROM.h"
#include "supmea_common.h"
#include <array>
#include <ctime>

ScriptedModbus g_modbus;
HardwareSerial SerialMon;
HardwareSerial Serial1;
PWR_TypeDef g_power;
RTC_TypeDef g_rtc;
PWR_TypeDef *PWR = &g_power;
RTC_TypeDef *RTC = &g_rtc;
static std::array<uint32_t, 20> g_backup{};
static uint8_t g_flash[8192];
static uint8_t g_buffer[8192];
static uint32_t g_ticks = 0U;
static FlowMeterMetrics g_last{};
ModbusMaster tufSensor;

void HAL_PWR_EnableBkUpAccess() { PWR->CR |= PWR_CR_DBP; }
void HAL_PWR_DisableBkUpAccess() { PWR->CR &= ~PWR_CR_DBP; }
uint32_t HAL_RTCEx_BKUPRead(RTC_HandleTypeDef *, uint32_t index) { return g_backup.at(index); }
void HAL_RTCEx_BKUPWrite(RTC_HandleTypeDef *, uint32_t index, uint32_t value) { g_backup.at(index) = value; }
uint32_t millis() { return g_ticks; }
void delay(uint32_t ms) { g_ticks += ms; g_modbus.delayMs += ms; }
void markHardwareWatchdogStage(WatchdogStage) {}
void serviceHardwareWatchdog() {}
void serviceHardwareWatchdog(WatchdogStage) {}

STM32RTC &STM32RTC::getInstance() { static STM32RTC instance; return instance; }
void STM32RTC::begin() { HAL_PWR_EnableBkUpAccess(); }
void STM32RTC::setEpoch(uint32_t epoch)
{
  const std::time_t timestamp = epoch;
  const std::tm *c = std::gmtime(&timestamp);
  setDate(c->tm_wday == 0 ? 7 : c->tm_wday, c->tm_mday, c->tm_mon + 1, c->tm_year - 100);
  setTime(c->tm_hour, c->tm_min, c->tm_sec);
}
void STM32RTC::setDate(uint8_t wd, uint8_t d, uint8_t m, uint8_t y) { timeSet = true; weekDay = wd; day = d; month = m; year = y; }
void STM32RTC::setTime(uint8_t h, uint8_t m, uint8_t s) { timeSet = true; hour = h; minute = m; second = s; }
void STM32RTC::disableAlarm(int) {}
void STM32RTC::setAlarmEpoch(std::time_t, int, int) {}
RTC_HandleTypeDef *STM32RTC::getHandle() { static RTC_HandleTypeDef h; h.Instance = RTC; return &h; }

void eeprom_buffer_fill() { std::memcpy(g_buffer, g_flash, sizeof(g_flash)); }
uint8_t eeprom_buffered_read_byte(uint32_t address) { return g_buffer[address]; }
void eeprom_buffered_write_byte(uint32_t address, uint8_t value) { g_buffer[address] = value; }
void eeprom_buffer_flush() { std::memcpy(g_flash, g_buffer, sizeof(g_flash)); }

uint8_t ModbusMaster::readHoldingRegisters(uint16_t address, uint16_t count)
{
  static const uint8_t codes[] = {ku8MBSuccess, ku8MBResponseTimedOut, ku8MBInvalidCRC, ku8MBIllegalDataAddress};
  const int code = g_modbus.read(address, count, buffer_);
  return codes[code];
}

TufSensorData readTufSensor() { return TufSensorData{}; }
void initializeTufSensor() {}
void printTufSensorData(const TufSensorData &) {}
void updateTufFlowMetrics(const FlowMeterMetrics &) {}
void updateSupmeaFlowMetrics(const FlowMeterMetrics &metrics) { g_last = metrics; }

int main(int argc, char **argv)
{
  if (argc >= 2 && std::strcmp(argv[1], "calendar") == 0)
  {
    calendarDigest<CalendarPeriodKeys>([](uint32_t e, CalendarPeriodKeys &k) { return getCalendarPeriodKeys(e, k); });
    return 0;
  }
  if (argc < 3) return 2;
  loadState(argv[1], [](uint32_t i, uint32_t v) { g_backup.at(i) = v; }, g_flash);
  const std::vector<ScriptSample> samples = loadScript(argv[2]);
  initializeRtc();
  initializeConfiguredFlowMeter();
  for (const ScriptSample &s : samples)
  {
    setRtcEpoch(s.epoch);
    g_backup.at(RTC_BKP_DR14) = s.trusted ? 0x52544332UL : 0U;
    g_modbus.sample = &s;
    g_modbus.requests = 0U;
    g_modbus.delayMs = 0U;
    sampleSupmeaFlowMeter();
    printMetrics(g_last);
  }
  saveState(argv[1], [](uint32_t i) { return g_backup.at(i); }, g_flash);
  return 0;
}
