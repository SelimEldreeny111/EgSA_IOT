/* Host mapping of Core/Inc/platform/ArduinoCompat.hpp onto the Arduino test fakes
 * (Arduino.h + TestAppConfig.h of Node/IoT_Node_Encrypted/tests/<suite>/fakes). */
#pragma once
#include "Arduino.h"
#include "src/devices/BackupDomainAccess.h"
extern HardwareSerial SerialMon;
extern HardwareSerial SerialLoRa;
extern HardwareSerial SerialAT; // IP-uplink builds of the Arduino tests only
#if defined(WOR_TEST_ARDUINO_H) // WOR fakes: GPIO/EXTI model
/* Board pins are the fakes' pin numbers (digitalPinToBitMask(pin) == 1 << pin). */
#define GPIOA (&fakeRxPort)
#define GPIOC (&fakeRxPort)
#define GPIO_PIN_12 (1U << 12)
#define GPIO_PIN_13 (1U << 13)
namespace Platform {
struct GpioPin {
  uint32_t id;
  GpioPin(uint32_t arduinoPin) : id(arduinoPin) {}
  GpioPin(GPIO_TypeDef*, uint32_t mask) : id(static_cast<uint32_t>(__builtin_ctz(mask))) {}
};
}
inline int digitalRead(const Platform::GpioPin& pin) { return digitalRead(pin.id); }
inline uint32_t digitalPinToBitMask(const Platform::GpioPin& pin) { return 1U << pin.id; }
inline uint32_t digitalPinToInterrupt(const Platform::GpioPin& pin) { return pin.id; }
inline GPIO_TypeDef* digitalPinToPort(const Platform::GpioPin& pin) { return digitalPinToPort(pin.id); }
inline bool isBoardPinPC13(uint32_t pin) { return pin == PC13; }
#endif
void quiesceRs485Uart();
