#include "platform/ArduinoCompat.hpp"

#include "devices/Rtc.hpp"

STM32RTC &rtc = STM32RTC::getInstance(); // Arduino RTC.cpp global

namespace
{
void (*g_extiCallbacks[16])() = {};
void (*g_alarmCallback)(void *) = nullptr;
void *g_alarmData = nullptr;

GPIO_TypeDef *portFromIndex(uint32_t index)
{
  switch (index)
  {
    case 0U: return GPIOA;
    case 1U: return GPIOB;
    case 2U: return GPIOC;
    default: return nullptr;
  }
}

void enablePortClock(GPIO_TypeDef *port)
{
  if (port == GPIOA) __HAL_RCC_GPIOA_CLK_ENABLE();
  else if (port == GPIOB) __HAL_RCC_GPIOB_CLK_ENABLE();
  else if (port == GPIOC) __HAL_RCC_GPIOC_CLK_ENABLE();
}

IRQn_Type extiIrq(uint32_t line)
{
  if (line <= 4U) return static_cast<IRQn_Type>(EXTI0_IRQn + static_cast<int>(line));
  return line <= 9U ? EXTI9_5_IRQn : EXTI15_10_IRQn;
}

void setPinMode(GPIO_TypeDef *port, uint16_t mask, uint32_t mode)
{
  if (port == nullptr) return;
  enablePortClock(port);
  GPIO_InitTypeDef gpio{};
  gpio.Pin = mask;
  gpio.Mode = mode == OUTPUT ? GPIO_MODE_OUTPUT_PP : GPIO_MODE_INPUT;
  gpio.Pull = GPIO_NOPULL;
  gpio.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(port, &gpio);
}

void dispatchExti(uint32_t first, uint32_t last)
{
  for (uint32_t line = first; line <= last; ++line)
  {
    const uint32_t bit = 1UL << line;
    if ((EXTI->PR & bit) != 0U && (EXTI->IMR & bit) != 0U)
    {
      EXTI->PR = bit; // clear before the callback, as HAL_GPIO_EXTI_IRQHandler
      if (g_extiCallbacks[line] != nullptr) g_extiCallbacks[line]();
    }
  }
}
}

GPIO_TypeDef *digitalPinToPort(uint32_t pin) { return portFromIndex(pin >> 4); }

uint32_t digitalPinToInterrupt(const Platform::GpioPin &pin)
{
  const uint32_t portIndex = pin.port == GPIOA ? 0U : pin.port == GPIOB ? 1U : 2U;
  return arduinoPin(portIndex, static_cast<uint32_t>(__builtin_ctz(pin.pin)));
}

int digitalRead(uint32_t pin)
{
  GPIO_TypeDef *port = digitalPinToPort(pin);
  if (port == nullptr) return LOW;
  return HAL_GPIO_ReadPin(port, static_cast<uint16_t>(digitalPinToBitMask(pin))) == GPIO_PIN_SET ? HIGH : LOW;
}

void digitalWrite(uint32_t pin, int value)
{
  GPIO_TypeDef *port = digitalPinToPort(pin);
  if (port == nullptr) return;
  HAL_GPIO_WritePin(port, static_cast<uint16_t>(digitalPinToBitMask(pin)), value ? GPIO_PIN_SET : GPIO_PIN_RESET);
}

void pinMode(uint32_t pin, uint32_t mode)
{
  setPinMode(digitalPinToPort(pin), static_cast<uint16_t>(digitalPinToBitMask(pin)), mode);
}

void pinMode(const Platform::GpioPin &pin, uint32_t mode) { setPinMode(pin.port, pin.pin, mode); }

void attachInterrupt(uint32_t pin, void (*callback)(), int mode)
{
  GPIO_TypeDef *port = digitalPinToPort(pin);
  if (port == nullptr || callback == nullptr) return;
  const uint32_t line = pin & 15U;
  const uint16_t mask = static_cast<uint16_t>(1U << line);
  enablePortClock(port);
  __HAL_RCC_SYSCFG_CLK_ENABLE();
  // Keep the configured pull (STM32duino behaviour); HAL_GPIO_Init routes the
  // SYSCFG EXTI source and sets the edge/IMR bits. EXTI PR history is kept.
  const uint32_t pull = (port->PUPDR >> (line * 2U)) & 3U;
  g_extiCallbacks[line] = callback;
  GPIO_InitTypeDef gpio{};
  gpio.Pin = mask;
  gpio.Mode = mode == RISING ? GPIO_MODE_IT_RISING
            : mode == CHANGE ? GPIO_MODE_IT_RISING_FALLING
                             : GPIO_MODE_IT_FALLING;
  gpio.Pull = pull == 1U ? GPIO_PULLUP : pull == 2U ? GPIO_PULLDOWN : GPIO_NOPULL;
  gpio.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(port, &gpio);
  const IRQn_Type irq = extiIrq(line);
  HAL_NVIC_SetPriority(irq, 6U, 0U);
  HAL_NVIC_EnableIRQ(irq);
}

void detachInterrupt(uint32_t pin)
{
  const uint32_t bit = 1UL << (pin & 15U);
  EXTI->IMR &= ~bit;
  EXTI->FTSR &= ~bit;
  EXTI->RTSR &= ~bit;
  g_extiCallbacks[pin & 15U] = nullptr;
}

void quiesceRs485Uart()
{
  while (huart1.Instance != nullptr && __HAL_UART_GET_FLAG(&huart1, UART_FLAG_TC) == RESET)
  {
  }
  (void)HAL_UART_Abort(&huart1);
  (void)HAL_UART_DeInit(&huart1);
}

STM32RTC &STM32RTC::getInstance()
{
  static STM32RTC instance;
  return instance;
}

uint32_t STM32RTC::getEpoch(uint32_t *subSeconds)
{
  RTC_TimeTypeDef time{};
  RTC_DateTypeDef date{};
  // Time first, then date: the date read releases the shadow registers.
  if (HAL_RTC_GetTime(&hrtc, &time, RTC_FORMAT_BIN) != HAL_OK ||
      HAL_RTC_GetDate(&hrtc, &date, RTC_FORMAT_BIN) != HAL_OK)
  {
    if (subSeconds != nullptr) *subSeconds = 0U;
    return 0U;
  }
  if (subSeconds != nullptr)
  {
    const uint32_t fraction = time.SecondFraction;
    const uint32_t remaining = time.SubSeconds <= fraction ? time.SubSeconds : fraction;
    *subSeconds = ((fraction - remaining) * 1000U) / (fraction + 1U);
  }
  return dateToEpoch(static_cast<uint16_t>(2000U + date.Year), date.Month, date.Date,
                              time.Hours, time.Minutes, time.Seconds);
}

void STM32RTC::attachInterrupt(void (*callback)(void *), Alarm, void *data)
{
  __disable_irq();
  g_alarmCallback = callback;
  g_alarmData = data;
  __enable_irq();
  HAL_NVIC_SetPriority(RTC_Alarm_IRQn, 2U, 0U);
  HAL_NVIC_EnableIRQ(RTC_Alarm_IRQn);
}

void STM32RTC::detachInterrupt(Alarm)
{
  __disable_irq();
  g_alarmCallback = nullptr;
  g_alarmData = nullptr;
  __enable_irq();
}

extern "C" void HAL_RTC_AlarmAEventCallback(RTC_HandleTypeDef *)
{
  if (g_alarmCallback != nullptr) g_alarmCallback(g_alarmData);
}

extern "C" void RTC_Alarm_IRQHandler(void) { HAL_RTC_AlarmIRQHandler(&hrtc); }
extern "C" void EXTI0_IRQHandler(void) { dispatchExti(0U, 0U); }
extern "C" void EXTI1_IRQHandler(void) { dispatchExti(1U, 1U); }
extern "C" void EXTI2_IRQHandler(void) { dispatchExti(2U, 2U); }
extern "C" void EXTI3_IRQHandler(void) { dispatchExti(3U, 3U); }
extern "C" void EXTI4_IRQHandler(void) { dispatchExti(4U, 4U); }
extern "C" void EXTI9_5_IRQHandler(void) { dispatchExti(5U, 9U); }
extern "C" void EXTI15_10_IRQHandler(void) { dispatchExti(10U, 15U); }

/* ---------------------------------------------------------------- TIM10 */
namespace
{
void (*g_tim10Callback)() = nullptr;
}

void HardwareTimer::pause() { instance_->CR1 &= ~TIM_CR1_CEN; }

void HardwareTimer::resume()
{
  __HAL_RCC_TIM10_CLK_ENABLE();
  instance_->CR1 |= TIM_CR1_CEN;
}

void HardwareTimer::setOverflow(uint32_t value, TimerFormat)
{
  // STM32duino: smallest prescaler whose 16-bit period reaches the overflow.
  __HAL_RCC_TIM10_CLK_ENABLE();
  const uint64_t ticks = static_cast<uint64_t>(HAL_RCC_GetPCLK2Freq()) * value / 1000000ULL; // APB2 x1
  uint32_t prescaler = static_cast<uint32_t>(ticks / 0x10000ULL) + 1U;
  if (prescaler > 0x10000U) prescaler = 0x10000U;
  uint64_t period = ticks / prescaler;
  if (period == 0U) period = 1U;
  if (period > 0x10000ULL) period = 0x10000ULL;
  instance_->PSC = prescaler - 1U;
  instance_->ARR = static_cast<uint32_t>(period - 1U);
}

void HardwareTimer::refresh()
{
  instance_->EGR = TIM_EGR_UG; // load PSC/ARR now (sets UIF, cleared by attachInterrupt)
}

void HardwareTimer::setCount(uint32_t count) { instance_->CNT = count; }

void HardwareTimer::setInterruptPriority(uint32_t preemptPriority, uint32_t subPriority)
{
  HAL_NVIC_SetPriority(TIM1_UP_TIM10_IRQn, preemptPriority, subPriority);
}

void HardwareTimer::attachInterrupt(void (*callback)())
{
  __disable_irq();
  g_tim10Callback = callback;
  instance_->SR = ~TIM_SR_UIF; // clear a stale update flag, as STM32duino
  instance_->DIER |= TIM_DIER_UIE;
  __enable_irq();
  HAL_NVIC_EnableIRQ(TIM1_UP_TIM10_IRQn);
}

void HardwareTimer::detachInterrupt()
{
  instance_->DIER &= ~TIM_DIER_UIE;
  g_tim10Callback = nullptr;
}

extern "C" void TIM1_UP_TIM10_IRQHandler(void)
{
  if ((TIM10->SR & TIM_SR_UIF) != 0U && (TIM10->DIER & TIM_DIER_UIE) != 0U)
  {
    TIM10->SR = ~TIM_SR_UIF;
    if (g_tim10Callback != nullptr) g_tim10Callback();
  }
}

/* ---------------------------------------------------------------- IWDG */
IWatchdogClass IWatchdog;

namespace
{
/** STM32duino IWatchdog::set(): smallest prescaler 4..256 whose 12-bit reload fits. */
bool iwdgSettings(uint32_t timeoutUs, uint32_t &prescalerCode, uint32_t &reload)
{
  const float ticks = static_cast<float>(timeoutUs) / 1000000.0f * 32000.0f; // LSI_VALUE
  uint32_t code = 0U;
  uint32_t divider = 4U;
  while (ticks / static_cast<float>(divider) > 4095.0f)
  {
    ++code;
    divider = 4U << code;
    if (code > 6U) return false; // beyond /256
  }
  prescalerCode = code; // IWDG_PR: 0 = /4 .. 6 = /256
  reload = static_cast<uint32_t>(ticks / static_cast<float>(divider)) - 1U;
  return true;
}

void iwdgWrite(uint32_t prescalerCode, uint32_t reload)
{
  IWDG->KR = 0x5555U; // enable register access
  while ((IWDG->SR & IWDG_SR_PVU) != 0U) {}
  IWDG->PR = prescalerCode;
  while ((IWDG->SR & IWDG_SR_RVU) != 0U) {}
  IWDG->RLR = reload;
  while ((IWDG->SR & (IWDG_SR_PVU | IWDG_SR_RVU)) != 0U) {}
  IWDG->KR = 0xAAAAU; // reload
}
}

void IWatchdogClass::begin(uint32_t timeoutUs)
{
  uint32_t prescalerCode = 0U, reload = 0U;
  if (enabled_ || !iwdgSettings(timeoutUs, prescalerCode, reload)) return;
  DBGMCU->APB1FZ |= DBGMCU_APB1_FZ_DBG_IWDG_STOP; // frozen while a debugger halts the core
  IWDG->KR = 0xCCCCU; // start (LSI is switched on by hardware)
  iwdgWrite(prescalerCode, reload);
  enabled_ = true;
}

void IWatchdogClass::set(uint32_t timeoutUs)
{
  uint32_t prescalerCode = 0U, reload = 0U;
  if (iwdgSettings(timeoutUs, prescalerCode, reload)) iwdgWrite(prescalerCode, reload);
}

void IWatchdogClass::reload() { IWDG->KR = 0xAAAAU; }

bool IWatchdogClass::isReset(bool clear)
{
  const bool status = __HAL_RCC_GET_FLAG(RCC_FLAG_IWDGRST) != RESET;
  if (clear) __HAL_RCC_CLEAR_RESET_FLAGS();
  return status;
}
