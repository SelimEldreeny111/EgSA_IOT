#define APP_LOG_MODULE "SUPMEA"
#include "platform/DebugLog.hpp"
#include "devices/SupmeaSensor.hpp"

#include "config/AppConfig.hpp"
#include "devices/ModbusRtuMaster.hpp"
#include "platform/Stm32Platform.hpp"

#include <cmath>
#include <cstring>

namespace
{
// SUP-FMC240 user manual, chapter 9.4.1 (zero-based Modbus addresses).
constexpr uint16_t kForwardTotalRegister = 90U;
constexpr uint16_t kFlowRateRegister = 98U;
constexpr uint16_t kTotalsRegisterCount = 6U; // 90..95
constexpr uint16_t kLiveRegisterCount = 4U;   // 98..101: flow rate and velocity (Arduino)
constexpr uint32_t kInterRequestDelayMs = 100UL;
constexpr uint8_t kMaxReadAttempts = 2U;
// Holds the larger of the two blocks: the totals read fills 6 registers.
constexpr uint16_t kResponseRegisterCount =
    kTotalsRegisterCount > kLiveRegisterCount ? kTotalsRegisterCount : kLiveRegisterCount;
uint16_t g_response[kResponseRegisterCount];

bool isException(ModbusResult result)
{
  return (static_cast<uint8_t>(result) & static_cast<uint8_t>(ModbusResult::ExceptionBase)) != 0U;
}

/** Arduino readHoldingRegistersWithRetry(): wait 100 ms before every attempt,
 *  retry once on a transport failure, never retry a Modbus exception. */
ModbusResult readWithRetry(uint16_t address, uint16_t count)
{
  ModbusResult result = ModbusResult::Timeout;
  for (uint8_t attempt = 0U; attempt < kMaxReadAttempts; ++attempt)
  {
    Platform::watchdogRefresh();
    Platform::delayMs(kInterRequestDelayMs);
    std::memset(g_response, 0, sizeof(g_response));
    result = ModbusBus.readHoldingRegisters(AppConfig::kSupmeaSensorModbusAddress, address, count,
                                            g_response, AppConfig::kModbusResponseTimeoutMs);
    Platform::watchdogRefresh();
    if (result == ModbusResult::Ok) return result;
    std::memset(g_response, 0, sizeof(g_response));
    if (isException(result)) break;
    if (attempt + 1U < kMaxReadAttempts)
    {
      APP_DEBUG_PRINT("SUP-FMC240 transient Modbus error ");
      APP_DEBUG_PRINT(modbusLogCode(result));
      APP_DEBUG_PRINTLN(", retrying...");
    }
  }
  return result;
}

/** Big-endian IEEE-754: register 1 = bytes 1/2, register 2 = bytes 3/4. */
float responseFloat(uint8_t highWordIndex)
{
  const uint32_t bits = (static_cast<uint32_t>(g_response[highWordIndex]) << 16) |
                        g_response[highWordIndex + 1U];
  float value = 0.0f;
  std::memcpy(&value, &bits, sizeof(value));
  return value;
}
}

void initializeSupmeaSensor()
{
  APP_DEBUG_PRINTLN("Initializing Supmea SUP-FMC240 Modbus interface...");
  APP_DEBUG_PRINT("SUP-FMC240 slave address: ");
  APP_DEBUG_PRINTLN(static_cast<unsigned>(AppConfig::kSupmeaSensorModbusAddress));
  const ModbusResult result = readWithRetry(kFlowRateRegister, 2U);
  if (result == ModbusResult::Ok)
  {
    const float flowRate = responseFloat(0U);
    if (std::isfinite(flowRate))
    {
      APP_DEBUG_PRINT("SUP-FMC240 interface OK, flow rate=");
      APP_DEBUG_PRINTLN(flowRate, 3);
    }
    else
    {
      APP_DEBUG_PRINTLN("SUP-FMC240 replied, but flow-rate float is invalid");
    }
  }
  else
  {
    APP_DEBUG_PRINT("SUP-FMC240 not found, Modbus code=");
    APP_DEBUG_PRINTLN(modbusLogCode(result));
  }
}

SupmeaSensorData readSupmeaSensor()
{
  SupmeaSensorData data{};
  const ModbusResult totals = readWithRetry(kForwardTotalRegister, kTotalsRegisterCount);
  data.totalsResult = modbusLogCode(totals);
  if (totals == ModbusResult::Ok)
  {
    data.forwardTotalM3 = responseFloat(0U);
    data.reverseTotalM3 = responseFloat(2U);
    data.netTotalM3 = responseFloat(4U);
    data.totalsValid = std::isfinite(data.forwardTotalM3) && std::isfinite(data.reverseTotalM3) &&
                       std::isfinite(data.netTotalM3);
  }

  const ModbusResult live = readWithRetry(kFlowRateRegister, kLiveRegisterCount);
  data.liveResult = modbusLogCode(live);
  if (live == ModbusResult::Ok)
  {
    data.flowRate = responseFloat(0U);
    data.velocityMps = responseFloat(2U);
    data.liveValid = std::isfinite(data.flowRate) && std::isfinite(data.velocityMps);
  }
  data.isValid = data.totalsValid && data.liveValid;
  return data;
}

const char *supmeaFlowUnitName(uint16_t unitCode)
{
  static const char *const kUnits[] = {"L/h", "L/min", "L/s", "m3/h", "m3/min", "m3/s",
                                       "kg/h", "kg/min", "kg/s", "t/h", "t/min", "t/s"};
  return unitCode < sizeof(kUnits) / sizeof(kUnits[0]) ? kUnits[unitCode] : "unknown";
}

void printSupmeaSensorData(const SupmeaSensorData &data)
{
  APP_DEBUG_PRINTLN("\r\n=========== SUP-FMC240 READINGS =============");
  if (data.totalsValid)
  {
    APP_DEBUG_PRINT("Forward total : "); APP_DEBUG_PRINT(data.forwardTotalM3, 3); APP_DEBUG_PRINTLN(" m3");
    APP_DEBUG_PRINT("Reverse total : "); APP_DEBUG_PRINT(data.reverseTotalM3, 3); APP_DEBUG_PRINTLN(" m3");
    APP_DEBUG_PRINT("Net total     : "); APP_DEBUG_PRINT(data.netTotalM3, 3); APP_DEBUG_PRINTLN(" m3");
  }
  else
  {
    APP_DEBUG_PRINT("Totals read failed/invalid, Modbus code=");
    APP_DEBUG_PRINTLN(static_cast<unsigned>(data.totalsResult));
  }
  if (data.liveValid)
  {
    APP_DEBUG_PRINT("Flow rate     : "); APP_DEBUG_PRINT(data.flowRate, 3);
    APP_DEBUG_PRINT(' '); APP_DEBUG_PRINTLN(supmeaFlowUnitName(AppConfig::kSupmeaFlowUnitCode));
    APP_DEBUG_PRINT("Velocity      : "); APP_DEBUG_PRINT(data.velocityMps, 3); APP_DEBUG_PRINTLN(" m/s");
  }
  else
  {
    APP_DEBUG_PRINT("Live-data read failed/invalid, Modbus code=");
    APP_DEBUG_PRINTLN(static_cast<unsigned>(data.liveResult));
  }
  APP_DEBUG_PRINT("Overall result: ");
  APP_DEBUG_PRINTLN(data.isValid ? "VALID" : "INVALID");
}
