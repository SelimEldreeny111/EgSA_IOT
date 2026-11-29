#define APP_LOG_MODULE "RS485"
#include "platform/DebugLog.hpp"
#include "devices/ModbusRtuMaster.hpp"

#include "config/AppConfig.hpp"
#include "platform/Watchdog.hpp"

#include <cstdio>
#include <cstring>

ModbusRtuMaster ModbusBus(huart1, AppConfig::kRs485DirectionPin);
Platform::UartPort SerialRs485;

namespace
{
// Arduino Rs485Bus.cpp timing and command service.
constexpr uint32_t kMinimumSilentIntervalUs = 4000U;
constexpr uint32_t kCommandServiceIntervalMs = 100U;
uint32_t g_lastTransmitReleaseUs = 0U;
bool g_hasTransmitted = false;
void (*g_commandService)() = nullptr;
uint32_t g_lastCommandServiceMs = 0U;

void rs485ServiceCommands()
{
  if (g_commandService == nullptr || Platform::millis() - g_lastCommandServiceMs < kCommandServiceIntervalMs)
    return;
  const HardwareWatchdogServicePause pause;
  g_commandService();
  g_lastCommandServiceMs = Platform::millis();
}

#if APP_ENABLE_DEBUG && APP_DEBUG_RS485_RX
/** Arduino Rs485Bus logModbusResponse(): the received ADU in wire order,
 *  including incomplete or invalid replies (APP_DEBUG_RS485_RX). */
void logModbusResponse(uint8_t unit, uint8_t function, uint8_t result, const uint8_t *bytes, uint8_t length)
{
  char label[68];
  std::snprintf(label, sizeof(label), "modbus_rx unit=%u function=0x%02X result=0x%02X",
                static_cast<unsigned>(unit), static_cast<unsigned>(function), static_cast<unsigned>(result));
  WiotDebug::hex(APP_LOG_MODULE, label, bytes, length);
}
#endif
}

void setRs485CommandService(void (*service)()) { g_commandService = service; }

void initializeRs485Bus()
{
  static bool initialized = false;
  if (initialized) return;
  Platform::gpioWrite(AppConfig::kRs485DirectionPin, GPIO_PIN_RESET);
  Platform::delayMs(50U);
  initialized = true;

  APP_DEBUG_PRINT("RS485 bus ready: ");
  APP_DEBUG_PRINT(AppConfig::kRs485BaudRate);
  APP_DEBUG_PRINTLN(" baud, 8N1");
}

ModbusRtuMaster::ModbusRtuMaster(
    UART_HandleTypeDef &uart,
    const Platform::GpioPin &directionPin)
    : uart_(uart), directionPin_(directionPin), lastTransactionMs_(0U)
{
}

uint16_t ModbusRtuMaster::crc16(const uint8_t *data, size_t length)
{
  uint16_t crc = 0xFFFFU;
  for (size_t index = 0U; index < length; ++index)
  {
    crc ^= data[index];
    for (uint8_t bit = 0U; bit < 8U; ++bit)
    {
      crc = (crc & 1U) != 0U
          ? static_cast<uint16_t>((crc >> 1U) ^ 0xA001U)
          : static_cast<uint16_t>(crc >> 1U);
    }
  }
  return crc;
}

ModbusResult ModbusRtuMaster::readHoldingRegisters(
    uint8_t slave,
    uint16_t startAddress,
    uint16_t count,
    uint16_t *registers,
    uint32_t timeoutMs)
{
  if (slave == 0U || count == 0U || count > 32U || registers == nullptr)
  {
    return ModbusResult::InvalidArgument;
  }

  // Arduino rs485PreTransmission(): >= 4 ms of bus silence since DE release.
  const uint32_t silentUs = Platform::micros() - g_lastTransmitReleaseUs;
  if (g_hasTransmitted && silentUs < kMinimumSilentIntervalUs)
    Platform::delayUs(kMinimumSilentIntervalUs - silentUs);

  uint8_t request[8] = {
      slave,
      0x03U,
      static_cast<uint8_t>(startAddress >> 8U),
      static_cast<uint8_t>(startAddress),
      static_cast<uint8_t>(count >> 8U),
      static_cast<uint8_t>(count),
      0U,
      0U};
  const uint16_t requestCrc = crc16(request, 6U);
  request[6] = static_cast<uint8_t>(requestCrc);
  request[7] = static_cast<uint8_t>(requestCrc >> 8U);

  SerialRs485.clearRx(); // stale bytes must not be read as this reply
  Platform::gpioWrite(directionPin_, GPIO_PIN_SET);
  Platform::delayUs(50U);
  const HAL_StatusTypeDef transmitResult =
      HAL_UART_Transmit(&uart_, request, sizeof(request), 100U);
  while (__HAL_UART_GET_FLAG(&uart_, UART_FLAG_TC) == RESET) {}
  Platform::delayUs(50U);
  Platform::gpioWrite(directionPin_, GPIO_PIN_RESET);
  g_lastTransmitReleaseUs = Platform::micros();
  g_hasTransmitted = true;
  lastTransactionMs_ = Platform::millis();
  if (transmitResult != HAL_OK) return ModbusResult::TransmitFailed;

  uint8_t response[69]{};
  size_t responseLength = 0U;
  size_t expectedLength = 0U;
  bool oversizedReply = false;
  const uint32_t start = Platform::millis();
  while (Platform::millis() - start < timeoutMs && responseLength < sizeof(response))
  {
    if (SerialRs485.available() <= 0)
    {
      rs485ServiceCommands(); // ModbusMaster idle callback (bytes keep arriving by interrupt)
      continue;
    }
    const uint8_t value = static_cast<uint8_t>(SerialRs485.read());
    {
      response[responseLength++] = value;
      if (responseLength == 3U)
      {
        expectedLength = (response[1] & 0x80U) != 0U
            ? 5U
            : static_cast<size_t>(5U + response[2]);
        if (expectedLength > sizeof(response))
        {
          oversizedReply = true;
          break;
        }
      }
      if (expectedLength != 0U && responseLength >= expectedLength) break;
    }
  }
  lastTransactionMs_ = Platform::millis();

  const auto validate = [&]() -> ModbusResult {
    if (oversizedReply) return ModbusResult::InvalidLength;
    if (expectedLength == 0U || responseLength < expectedLength) return ModbusResult::Timeout;
    if (response[0] != slave) return ModbusResult::InvalidSlave;
    const uint16_t receivedCrc = static_cast<uint16_t>(response[expectedLength - 2U]) |
                                 static_cast<uint16_t>(response[expectedLength - 1U] << 8U);
    if (crc16(response, expectedLength - 2U) != receivedCrc) return ModbusResult::CrcError;
    if ((response[1] & 0x80U) != 0U)
    {
      return static_cast<ModbusResult>(
          static_cast<uint8_t>(ModbusResult::ExceptionBase) | response[2]);
    }
    if (response[1] != 0x03U) return ModbusResult::InvalidFunction;
    if (response[2] != count * 2U) return ModbusResult::InvalidLength;

    for (uint16_t index = 0U; index < count; ++index)
    {
      registers[index] = static_cast<uint16_t>(response[3U + index * 2U] << 8U) |
                         response[4U + index * 2U];
    }
    return ModbusResult::Ok;
  };
  const ModbusResult result = validate();
#if APP_ENABLE_DEBUG && APP_DEBUG_RS485_RX
  logModbusResponse(slave, 0x03U, modbusLogCode(result), response, static_cast<uint8_t>(responseLength));
#endif
  return result;
}
