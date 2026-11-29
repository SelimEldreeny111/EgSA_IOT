#ifndef WIOT_MODBUS_RTU_MASTER_HPP
#define WIOT_MODBUS_RTU_MASTER_HPP

#include "main.h"
#include "platform/Stm32Platform.hpp"

#include <cstddef>
#include <cstdint>

enum class ModbusResult : uint8_t
{
  Ok = 0,
  InvalidArgument = 1,
  TransmitFailed = 2,
  Timeout = 3,
  InvalidSlave = 4,
  InvalidFunction = 5,
  InvalidLength = 6,
  CrcError = 7,
  ExceptionBase = 0x80
};

class ModbusRtuMaster
{
public:
  ModbusRtuMaster(UART_HandleTypeDef &uart, const Platform::GpioPin &directionPin);
  ModbusResult readHoldingRegisters(
      uint8_t slave,
      uint16_t startAddress,
      uint16_t count,
      uint16_t *registers,
      uint32_t timeoutMs = 2000U); // Arduino ModbusMaster response timeout

private:
  static uint16_t crc16(const uint8_t *data, size_t length);
  UART_HandleTypeDef &uart_;
  const Platform::GpioPin &directionPin_;
  uint32_t lastTransactionMs_;
};

extern ModbusRtuMaster ModbusBus;
/** Interrupt-buffered RS485 receive (USART1 on the sensor node). */
extern Platform::UartPort SerialRs485;

/** Arduino Rs485Bus: foreground command service called while a Modbus reply is
 *  awaited, at most every 100 ms, with watchdog servicing paused (an RS485 wait
 *  must not hide a stuck command handler). */
void setRs485CommandService(void (*service)());

/** Arduino initializeRs485Bus(): DE low, 50 ms settle and the "RS485 bus ready" line (once). */
void initializeRs485Bus();

/** The ModbusMaster result code the Arduino prints for @p result, so log lines
 *  match: 0 success, 1..n Modbus exception, 0xE0 wrong slave, 0xE1 wrong
 *  function, 0xE2 timeout (also nothing sent), 0xE3 CRC or malformed frame. */
inline uint8_t modbusLogCode(ModbusResult result)
{
  const uint8_t raw = static_cast<uint8_t>(result);
  if ((raw & static_cast<uint8_t>(ModbusResult::ExceptionBase)) != 0U)
    return static_cast<uint8_t>(raw & 0x7FU);
  switch (result)
  {
    case ModbusResult::Ok: return 0x00U;
    case ModbusResult::InvalidSlave: return 0xE0U;
    case ModbusResult::InvalidFunction: return 0xE1U;
    case ModbusResult::CrcError:
    case ModbusResult::InvalidLength: return 0xE3U;
    default: return 0xE2U;
  }
}

#endif
