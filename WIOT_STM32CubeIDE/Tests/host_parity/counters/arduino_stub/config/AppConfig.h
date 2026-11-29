/* Stub of Node/IoT_Node_Encrypted/src/config/AppConfig.h with only the EEPROM
 * map the reset counters use (AppConfig.h lines 620-624 and 735). run_all.ps1
 * copies the unmodified Arduino counter sources next to this file. */
#ifndef WIOT_ARDUINO_APPCONFIG_STUB_H
#define WIOT_ARDUINO_APPCONFIG_STUB_H
#include <stddef.h>
#include <stdint.h>
namespace AppConfig {
constexpr int kFlowAccumulatorEepromAddress = 128;
constexpr int kWatchdogCounterEepromAddress = 192;
constexpr int kPowerCounterEepromAddress = 232;
constexpr uint32_t kValveEepromAddress = 212U;
}
#endif
