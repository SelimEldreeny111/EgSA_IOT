/**
 * @file ArduinoCompat.hpp
 * @brief The small STM32duino API subset used by the power manager, on HAL.
 *
 * The Arduino power manager (src/power/PowerManager.cpp) is compiled almost
 * unchanged on top of this header (see Core/Src/power/PowerManager.cpp). Only
 * what that module needs is provided, with STM32duino semantics:
 *  - pin identifiers (PA8, PA12, PC13, ...) and Platform::GpioPin overloads,
 *  - digitalRead/digitalWrite/pinMode,
 *  - attachInterrupt/detachInterrupt on EXTI (callback per line; detach only
 *    masks the line and never changes the pin mode, so a UART RX keeps working),
 *  - an STM32RTC subset (epoch with sub-seconds, Alarm A callback, handle),
 *  - BackupDomainAccess (copied from the Arduino), an IWatchdog subset.
 * Logging comes from platform/DebugLog.hpp and watchdog stages from
 * platform/Watchdog.hpp, both generated from the Arduino sources.
 */
#ifndef WIOT_ARDUINO_COMPAT_HPP
#define WIOT_ARDUINO_COMPAT_HPP

#include "main.h"
#include "platform/Stm32Platform.hpp"

#include <cstdint>
#include <ctime>

/* ---------------------------------------------------------------- pins */
constexpr uint32_t arduinoPin(uint32_t portIndex, uint32_t pinIndex) { return (portIndex << 4) | pinIndex; }
constexpr uint32_t PA8 = arduinoPin(0U, 8U);
constexpr uint32_t PA9 = arduinoPin(0U, 9U);
constexpr uint32_t PA10 = arduinoPin(0U, 10U);
constexpr uint32_t PA11 = arduinoPin(0U, 11U);
constexpr uint32_t PA12 = arduinoPin(0U, 12U);
constexpr uint32_t PB1 = arduinoPin(1U, 1U);
constexpr uint32_t PB2 = arduinoPin(1U, 2U);
constexpr uint32_t PC13 = arduinoPin(2U, 13U);

constexpr int LOW = 0;
constexpr int HIGH = 1;
constexpr uint32_t INPUT = 0U;
constexpr uint32_t OUTPUT = 1U;
constexpr int RISING = 1;
constexpr int FALLING = 2;
constexpr int CHANGE = 3;
constexpr int HEX = 16;

GPIO_TypeDef *digitalPinToPort(uint32_t pin);
inline uint32_t digitalPinToBitMask(uint32_t pin) { return 1UL << (pin & 15U); }
inline uint32_t digitalPinToInterrupt(uint32_t pin) { return pin; }
inline GPIO_TypeDef *digitalPinToPort(const Platform::GpioPin &pin) { return pin.port; }
inline uint32_t digitalPinToBitMask(const Platform::GpioPin &pin) { return pin.pin; }
/** Arduino pin identifier of a board pin (for attachInterrupt/detachInterrupt). */
uint32_t digitalPinToInterrupt(const Platform::GpioPin &pin);

int digitalRead(uint32_t pin);
void digitalWrite(uint32_t pin, int value);
void pinMode(uint32_t pin, uint32_t mode);
inline int digitalRead(const Platform::GpioPin &pin) { return Platform::gpioRead(pin) == GPIO_PIN_SET ? HIGH : LOW; }
inline void digitalWrite(const Platform::GpioPin &pin, int value)
{
  Platform::gpioWrite(pin, value ? GPIO_PIN_SET : GPIO_PIN_RESET);
}
void pinMode(const Platform::GpioPin &pin, uint32_t mode);
inline bool isBoardPinPC13(const Platform::GpioPin &pin) { return pin.port == GPIOC && pin.pin == GPIO_PIN_13; }

/** EXTI edge interrupt on the pin's line (input mode, existing pull kept). */
void attachInterrupt(uint32_t pin, void (*callback)(), int mode);
/** Mask the pin's EXTI line; the pin mode and pending flag are left alone. */
void detachInterrupt(uint32_t pin);

/** Arduino name of the IP-modem UART (USART6). */
#define SerialAT SerialAt
inline uint32_t millis() { return Platform::millis(); }
inline uint32_t micros() { return Platform::micros(); }
inline void noInterrupts() { __disable_irq(); }
inline void interrupts() { __enable_irq(); }
inline void delay(uint32_t ms) { Platform::delayMs(ms); }
inline void yield() {}

/** Board clock tree (main.cpp); the power manager restores it after Stop. */
extern "C" void SystemClock_Config(void);

/** Arduino Serial1.flush(); Serial1.end() for the RS485 UART (USART1, PA9/PA10). */
void quiesceRs485Uart();

/* ---------------------------------------------------------------- EEPROM */
/* STM32duino buffered EEPROM API on the same 8 KB image (platform/FlashEeprom). */
#include "platform/FlashEeprom.hpp"
#define E2END (FlashEeprom::kSize - 1U)
inline void eeprom_buffer_fill() { FlashEeprom::fill(); }
inline uint8_t eeprom_buffered_read_byte(uint32_t address) { return FlashEeprom::readByte(address); }
inline void eeprom_buffered_write_byte(uint32_t address, uint8_t value) { FlashEeprom::writeByte(address, value); }
inline void eeprom_buffer_flush() { (void)FlashEeprom::flush(); }

/* ---------------------------------------------------------------- timer */
/** STM32duino HardwareTimer subset used by the valve driver, for TIM10 only:
 *  a periodic update interrupt whose callback runs in the TIM1_UP_TIM10 ISR. */
enum TimerFormat : uint32_t { MICROSEC_FORMAT = 1U };
class HardwareTimer
{
public:
  explicit HardwareTimer(TIM_TypeDef *instance) : instance_(instance) {}
  void pause();
  void resume();
  void setOverflow(uint32_t value, TimerFormat format);
  void refresh();
  void setCount(uint32_t count);
  void setInterruptPriority(uint32_t preemptPriority, uint32_t subPriority);
  void attachInterrupt(void (*callback)());
  void detachInterrupt();

private:
  TIM_TypeDef *instance_;
};

/* ---------------------------------------------------------------- RTC */
class STM32RTC
{
public:
  enum Alarm : uint32_t { ALARM_A = 0U };
  static STM32RTC &getInstance();
  /** UTC seconds; @p subSeconds receives elapsed milliseconds 0..999. */
  uint32_t getEpoch(uint32_t *subSeconds = nullptr);
  void attachInterrupt(void (*callback)(void *), Alarm alarm, void *data = nullptr);
  void detachInterrupt(Alarm alarm);
  RTC_HandleTypeDef *getHandle() { return &hrtc; }
};

/** Copied from Node/IoT_Node_Encrypted/src/devices/BackupDomainAccess.h. */
class BackupDomainAccess
{
public:
  BackupDomainAccess()
  {
    __HAL_RCC_PWR_CLK_ENABLE();
    wasEnabled_ = (PWR->CR & PWR_CR_DBP) != 0U;
    HAL_PWR_EnableBkUpAccess();
    __HAL_RCC_RTC_ENABLE();
  }
  ~BackupDomainAccess()
  {
    if (!wasEnabled_) HAL_PWR_DisableBkUpAccess();
  }
  BackupDomainAccess(const BackupDomainAccess &) = delete;
  BackupDomainAccess &operator=(const BackupDomainAccess &) = delete;

private:
  bool wasEnabled_ = false;
};

/* ---------------------------------------------------------------- IWDG */
/** STM32duino IWatchdog subset on the HAL IWDG (LSI ~32 kHz): the same
 *  prescaler/reload computation, so a timeout gives the same hardware setting. */
class IWatchdogClass
{
public:
  void begin(uint32_t timeoutUs);
  void set(uint32_t timeoutUs);
  void reload();
  bool isEnabled() const { return enabled_; }
  /** RCC IWDGRSTF; @p clear also clears every reset flag (STM32duino). */
  bool isReset(bool clear);

private:
  bool enabled_ = false;
};
extern IWatchdogClass IWatchdog;

inline void delayMicroseconds(uint32_t us) { Platform::delayUs(us); }

#endif
