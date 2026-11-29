/* Force-included (-include) when compiling the UNMODIFIED Arduino sources
 * src/devices/SupmeaSensor.cpp, src/app/FlowMeterManager.cpp,
 * src/app/SupmeaPeriodAccumulator.cpp and src/devices/RTC.cpp on the PC.
 * It replaces only AppConfig.h, ModbusMaster and the RS485 helpers; the
 * Arduino repository's own tests/rtc_supmea/fakes supply Arduino.h, EEPROM.h
 * and STM32RTC.h. Configuration values come from the same APP_* macros (and
 * defaults) as Node/IoT_Node_Encrypted/src/config/AppConfig.h lines 575-618. */
#ifndef SUPMEA_REF_CONFIG_H
#define SUPMEA_REF_CONFIG_H
#include "Arduino.h"
#include <cstdint>

#define APP_ENABLE_DEBUG false
#define APP_CONFIG_H
#define APP_CALENDAR_TIMEZONE_UTC 0
#define APP_CALENDAR_TIMEZONE_FIXED_OFFSET 1
#define APP_CALENDAR_TIMEZONE_AFRICA_CAIRO 2
#ifndef APP_CALENDAR_TIMEZONE
#define APP_CALENDAR_TIMEZONE APP_CALENDAR_TIMEZONE_AFRICA_CAIRO
#endif
#ifndef APP_CALENDAR_FIXED_UTC_OFFSET_MINUTES
#define APP_CALENDAR_FIXED_UTC_OFFSET_MINUTES 120
#endif
#ifndef APP_SUPMEA_COUNTER_NOISE_LITERS
#define APP_SUPMEA_COUNTER_NOISE_LITERS 2ULL
#endif
#ifndef APP_SUPMEA_MAX_EXPECTED_FLOW_M3H
#define APP_SUPMEA_MAX_EXPECTED_FLOW_M3H 0.0f
#endif
#ifndef APP_SUPMEA_MAX_FLOW_SAFETY_FACTOR
#define APP_SUPMEA_MAX_FLOW_SAFETY_FACTOR 1.5f
#endif
#ifndef APP_FLOW_FLASH_CHECKPOINT_SECONDS
#define APP_FLOW_FLASH_CHECKPOINT_SECONDS 86400UL
#endif
#ifndef APP_SUPMEA_FLOW_UNIT_CODE
#define APP_SUPMEA_FLOW_UNIT_CODE 3 /* m3/h, Arduino AppConfig.h default */
#endif
#ifndef APP_RESET_SUPMEA_PERIOD_STATE
#define APP_RESET_SUPMEA_PERIOD_STATE 0
#endif

namespace AppConfig
{
constexpr bool kEnableTufSensor = false;
constexpr bool kEnableSupmeaSensor = true;
constexpr uint8_t kSupmeaSensorModbusAddress = 2U;
constexpr uint16_t kSupmeaFlowUnitCode = APP_SUPMEA_FLOW_UNIT_CODE;
constexpr uint32_t kPowerMinimumValidRtcEpoch = 1704067200UL;
constexpr int kFlowAccumulatorEepromAddress = 128;
constexpr uint8_t kCalendarTimezone = APP_CALENDAR_TIMEZONE;
constexpr int16_t kCalendarFixedUtcOffsetMinutes = APP_CALENDAR_FIXED_UTC_OFFSET_MINUTES;
constexpr uint64_t kSupmeaCounterNoiseLiters = APP_SUPMEA_COUNTER_NOISE_LITERS;
constexpr float kSupmeaMaxExpectedFlowM3h = APP_SUPMEA_MAX_EXPECTED_FLOW_M3H;
constexpr float kSupmeaMaxFlowSafetyFactor = APP_SUPMEA_MAX_FLOW_SAFETY_FACTOR;
constexpr uint32_t kFlowFlashCheckpointSeconds = APP_FLOW_FLASH_CHECKPOINT_SECONDS;
constexpr bool kResetSupmeaPeriodState = APP_RESET_SUPMEA_PERIOD_STATE != 0;
}

/* HNDA/Sondas structures used by AppState.h. */
#define HNDA_SENSOR_H
struct HndaSensorData { float temperatureC; float moisturePercent; bool isValid; };
#define SONDAS_SENSOR_H
struct SondasSensorData { float temperatureC; float moisturePercent; float electricalConductivity; bool isValid; };

/* RS485 direction helpers (Rs485Bus.h) are irrelevant to the decoded values. */
#define RS485_BUS_H
inline void rs485PreTransmission() {}
inline void rs485PostTransmission() {}
inline void rs485ServiceCommands() {}

void delay(uint32_t ms);
extern HardwareSerial Serial1;

/* ModbusMaster API subset used by SupmeaSensor.cpp / TufSensor.h, backed by
 * the scripted replies (codes as in the real library). */
#define ModbusMaster_h
class ModbusMaster
{
public:
  static const uint8_t ku8MBIllegalDataAddress = 0x02;
  static const uint8_t ku8MBSuccess = 0x00;
  static const uint8_t ku8MBInvalidSlaveID = 0xE0;
  static const uint8_t ku8MBInvalidFunction = 0xE1;
  static const uint8_t ku8MBResponseTimedOut = 0xE2;
  static const uint8_t ku8MBInvalidCRC = 0xE3;
  void begin(uint8_t slave, HardwareSerial &) { slave_ = slave; }
  void idle(void (*)()) {}
  void preTransmission(void (*)()) {}
  void postTransmission(void (*)()) {}
  uint8_t readHoldingRegisters(uint16_t address, uint16_t count);
  uint16_t getResponseBuffer(uint8_t index) { return index < 64U ? buffer_[index] : 0xFFFFU; }
  void clearResponseBuffer() { for (auto &w : buffer_) w = 0U; }
private:
  uint8_t slave_ = 0U;
  uint16_t buffer_[64] = {};
};

/* Rs485Bus.h: bind a client to the shared bus (direction hooks are irrelevant here). */
inline void configureRs485Modbus(ModbusMaster &sensor, uint8_t address) { sensor.begin(address, Serial1); }

#endif
