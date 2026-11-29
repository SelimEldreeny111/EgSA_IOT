#define APP_LOG_MODULE "TUF"
#include "platform/DebugLog.hpp"
#include "devices/FlowMeter.hpp"

#include "config/AppConfig.hpp"
#include "devices/ModbusRtuMaster.hpp"
#include "platform/Stm32Platform.hpp"

#include <cmath>
#include <cstring>

namespace
{
constexpr uint16_t kFlowRateRegister = 0x0000U;
constexpr uint16_t kVelocityRegisterOffset = 4U;
constexpr uint16_t kErrorCodeRegister = 0x0047U;
constexpr uint16_t kDayAndMonthTotalsRegister = 0x007CU;
constexpr uint16_t kYearTotalRegister = 0x0090U;
uint32_t g_lastTransactionMs = 0U;
bool g_hasTransaction = false;

/** TUF 32-bit values are low word first. */
float wordsToFloat(uint16_t lowWord, uint16_t highWord)
{
  const uint32_t raw = static_cast<uint32_t>(highWord) << 16U | lowWord;
  float value;
  std::memcpy(&value, &raw, sizeof(value));
  return value;
}

bool isException(ModbusResult result)
{
  return (static_cast<uint8_t>(result) & static_cast<uint8_t>(ModbusResult::ExceptionBase)) != 0U;
}

/** Arduino logOptionalReadFailed(): an optional block failed, live data stays valid. */
void logOptionalReadFailed(const char *name, ModbusResult result)
{
  (void)name; // used only by the debug build
  (void)result;
  APP_DEBUG_PRINT("Optional TUF ");
  APP_DEBUG_PRINT(name);
  APP_DEBUG_PRINT(" read skipped, code=");
  APP_DEBUG_PRINTLN(modbusLogCode(result));
}

/** Same policy as the Arduino: >=100 ms between TUF transactions (retries
 *  included), one retry for transport failures, no retry for an exception. */
ModbusResult readWithRetry(uint16_t address, uint16_t count, uint16_t *values)
{
  ModbusResult result = ModbusResult::Timeout;
  for (uint8_t attempt = 0U; attempt < 2U; ++attempt)
  {
    if (g_hasTransaction)
    {
      const uint32_t elapsed = Platform::millis() - g_lastTransactionMs;
      if (elapsed < AppConfig::kTufInterRequestDelayMs)
        Platform::delayMs(AppConfig::kTufInterRequestDelayMs - elapsed);
    }
    result = ModbusBus.readHoldingRegisters(
        AppConfig::kTufModbusAddress, address, count, values,
        AppConfig::kModbusResponseTimeoutMs);
    g_lastTransactionMs = Platform::millis();
    g_hasTransaction = true;
    if (result == ModbusResult::Ok) return result;
    if (isException(result) || attempt + 1U >= 2U) break;
    Platform::watchdogRefresh(); // each attempt is bounded by the response timeout
    APP_DEBUG_PRINT("TUF transient read error ");
    APP_DEBUG_PRINT(modbusLogCode(result));
    APP_DEBUG_PRINTLN(", retrying...");
  }
  return result;
}
}

void initFlowMeter()
{
  APP_DEBUG_PRINTLN("Initializing TUF RS485 Modbus sensor...");
  APP_DEBUG_PRINT("Modbus test... ");
  uint16_t error = 0U;
  // The probe runs in every build; only its report depends on the debug level.
  const ModbusResult result = readWithRetry(kErrorCodeRegister, 1U, &error);
  if (result == ModbusResult::Ok)
  {
    APP_DEBUG_PRINTLN("OK");
  }
  else
  {
    APP_DEBUG_PRINT("FAIL (");
    APP_DEBUG_PRINT(modbusLogCode(result));
    APP_DEBUG_PRINTLN(") , no sensor found");
  }
  (void)result;
}

FlowData readAllParameters()
{
  APP_DEBUG_PRINTLN("\n================ TUF SENSOR READINGS ================");
  FlowData data{};
  uint16_t values[6]{};
  ModbusResult result = readWithRetry(kFlowRateRegister, 6U, values);
  if (result != ModbusResult::Ok)
  {
    // Arduino: no totals or error-code reads after a failed live read.
    APP_DEBUG_PRINT("TUF live-data read failed, code=");
    APP_DEBUG_PRINTLN(modbusLogCode(result));
    return data;
  }
  data.flowRate = wordsToFloat(values[0], values[1]);
  data.velocity = wordsToFloat(values[kVelocityRegisterOffset], values[kVelocityRegisterOffset + 1U]);
  data.liveValid = std::isfinite(data.flowRate) && std::isfinite(data.velocity);
  data.isValid = data.liveValid;
  if (!data.liveValid)
  {
    APP_DEBUG_PRINTLN("TUF live-data reply contains an invalid float");
    data.flowRate = 0.0F;
    data.velocity = 0.0F;
    return data;
  }

  result = readWithRetry(kDayAndMonthTotalsRegister, 4U, values);
  if (result == ModbusResult::Ok)
  {
    data.flowRate_per_day = wordsToFloat(values[0], values[1]);
    data.flowRate_per_month = wordsToFloat(values[2], values[3]);
    data.dayMonthTotalsValid = std::isfinite(data.flowRate_per_day) && std::isfinite(data.flowRate_per_month);
    if (!data.dayMonthTotalsValid)
      APP_DEBUG_PRINTLN("TUF day/month totalizer contains an invalid float");
  }
  else
  {
    logOptionalReadFailed("day/month totalizer", result);
  }

  result = readWithRetry(kYearTotalRegister, 4U, values);
  if (result == ModbusResult::Ok)
  {
    const int32_t integerPart = static_cast<int32_t>(
        static_cast<uint32_t>(values[1]) << 16U | values[0]);
    const float fraction = wordsToFloat(values[2], values[3]);
    data.flowRate_per_year = static_cast<float>(integerPart) + fraction;
    data.yearTotalValid = std::isfinite(fraction) && std::isfinite(data.flowRate_per_year);
    if (!data.yearTotalValid)
      APP_DEBUG_PRINTLN("TUF year totalizer contains an invalid float");
  }
  else
  {
    logOptionalReadFailed("year totalizer", result);
  }

  result = readWithRetry(kErrorCodeRegister, 1U, values);
  if (result == ModbusResult::Ok)
  {
    data.errorCode = values[0];
    data.errorCodeValid = true;
  }
  else
  {
    logOptionalReadFailed("error-code", result);
  }
  data.periodTotalsValid = data.dayMonthTotalsValid && data.yearTotalValid;

  // Unavailable is not a real zero: an invalid group is 0 with its flag false
  // (the payload sends the totals only when periodTotalsValid).
  if (!data.dayMonthTotalsValid)
  {
    data.flowRate_per_day = 0.0F;
    data.flowRate_per_month = 0.0F;
  }
  if (!data.yearTotalValid) data.flowRate_per_year = 0.0F;
  return data;
}

void printFlowData(const FlowData &data)
{
  if (!data.isValid)
  {
    APP_LOG_ERROR("ERROR: Modbus read failed");
    return;
  }

  APP_DEBUG_PRINT("Flow Rate : ");
  APP_DEBUG_PRINT(data.flowRate);
  APP_DEBUG_PRINTLN(" m3/h");

  APP_DEBUG_PRINT("velocity  : ");
  APP_DEBUG_PRINT(data.velocity);
  APP_DEBUG_PRINTLN(" m/s");

  if (data.dayMonthTotalsValid)
  {
    APP_DEBUG_PRINT("Volume today      : ");
    APP_DEBUG_PRINT(data.flowRate_per_day);
    APP_DEBUG_PRINTLN(" m3");

    APP_DEBUG_PRINT("Volume this month : ");
    APP_DEBUG_PRINT(data.flowRate_per_month);
    APP_DEBUG_PRINTLN(" m3");
  }
  else
  {
    APP_DEBUG_PRINTLN("Daily/monthly totals: unavailable");
  }

  if (data.yearTotalValid)
  {
    APP_DEBUG_PRINT("Volume this year  : ");
    APP_DEBUG_PRINT(data.flowRate_per_year);
    APP_DEBUG_PRINTLN(" m3");
  }
  else
  {
    APP_DEBUG_PRINTLN("Yearly total: unavailable");
  }

  APP_DEBUG_PRINT("TUF error code     : ");
  if (data.errorCodeValid)
  {
    APP_DEBUG_PRINT("0x");
    APP_DEBUG_PRINTLN(data.errorCode, 16);
  }
  else
  {
    APP_DEBUG_PRINTLN("unavailable");
  }
  APP_DEBUG_PRINTLN("====================================================\n");
}
