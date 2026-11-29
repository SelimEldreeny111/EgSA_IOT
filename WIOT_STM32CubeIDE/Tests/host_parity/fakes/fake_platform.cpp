/* Host implementation of the faked HAL/Platform surface for WIOT_STM32CubeIDE. */
#include "main.h"
#include "platform/Stm32Platform.hpp"
#include <cstdarg>
#include <cstring>
#include <cstdlib>
#include <map>

GPIO_TypeDef fakeGPIOA{0}, fakeGPIOB{1}, fakeGPIOC{2};
DWT_Type fakeDWT{1U, 0U};
UART_HandleTypeDef huart1{1}, huart2{2}, huart6{6};
ADC_HandleTypeDef hadc1{1};
FakeRtcRegs fakeRtcRegs{0U, 0U, 0U, 0U};
FakePwrRegs fakePWR{0U, 0U};
FakeRccRegs fakeRCC{0U};
#define g_rtcRegs fakeRtcRegs
bool g_clockUsesHsiFallback = false;
uint32_t g_resetCauseFlags = 0U;
unsigned g_watchdogRefreshes = 0U;
// Simulated time between IWDG refreshes: a gap above the IWDG timeout means
// the real board would have reset there. Tests may install an observer.
uint32_t g_watchdogLastRefreshMs = 0U;
uint32_t g_watchdogMaxGapMs = 0U;
void (*g_watchdogGapObserver)(uint32_t gapMs) = nullptr;
RTC_HandleTypeDef hrtc{&g_rtcRegs};
uint32_t g_fakeAdcValue = 0U;
static std::map<uint32_t, uint32_t> g_backup;

namespace FakeClock { uint32_t nowMs = 1000U; uint32_t autoAdvancePerCallUs = 0U; static uint32_t usAcc = 0U; }
namespace FakeGpio { int auxLevel = 1; int md0 = 0, md1 = 0, rs485de = 0, espEn = 0, espRst = 0, simRst = 1; unsigned simResetPulses = 0, espResetPulses = 0; }

extern "C" {
uint32_t HAL_GetTick(void) { return FakeClock::nowMs; }
uint32_t HAL_GetUIDw0(void) { return 0x00360041U; }
uint32_t HAL_GetUIDw1(void) { return 0x3532510AU; }
uint32_t HAL_GetUIDw2(void) { return 0x33363932U; }
void Error_Handler(void) { std::fprintf(stderr, "Error_Handler called\n"); std::exit(99); }
void NVIC_SystemReset(void) { std::fprintf(stderr, "NVIC_SystemReset called\n"); std::exit(98); }

static uint8_t byteToBcd2(uint8_t number) /* HAL v1.8.5 RTC_ByteToBcd2, verbatim logic */
{
  uint32_t bcdhigh = 0U;
  while (number >= 10U) { bcdhigh++; number -= 10U; }
  return ((uint8_t)(bcdhigh << 4U) | number);
}
static uint8_t bcd2ToByte(uint8_t number) /* HAL v1.8.5 RTC_Bcd2ToByte */
{
  uint32_t tens = (((uint32_t)number & 0xF0U) >> 4U) * 10U;
  return (uint8_t)(tens + ((uint32_t)number & 0x0FU));
}
HAL_StatusTypeDef HAL_RTC_SetTime(RTC_HandleTypeDef *h, RTC_TimeTypeDef *t, uint32_t)
{
  t->TimeFormat = 0U; /* 24h mode */
  uint32_t tmp = ((uint32_t)byteToBcd2(t->Hours) << 16U) | ((uint32_t)byteToBcd2(t->Minutes) << 8U) |
                 (uint32_t)byteToBcd2(t->Seconds) | ((uint32_t)t->TimeFormat << 22U);
  h->Instance->TR = tmp & 0x007F7F7FU; /* RTC_TR_RESERVED_MASK */
  return HAL_OK;
}
HAL_StatusTypeDef HAL_RTC_GetTime(RTC_HandleTypeDef *h, RTC_TimeTypeDef *t, uint32_t)
{
  uint32_t tmp = h->Instance->TR & 0x007F7F7FU;
  t->Hours = bcd2ToByte((uint8_t)((tmp & 0x003F0000U) >> 16U));
  t->Minutes = bcd2ToByte((uint8_t)((tmp & 0x00007F00U) >> 8U));
  t->Seconds = bcd2ToByte((uint8_t)(tmp & 0x0000007FU));
  t->TimeFormat = (uint8_t)((tmp & 0x00400000U) >> 16U);
  return HAL_OK;
}
HAL_StatusTypeDef HAL_RTC_SetDate(RTC_HandleTypeDef *h, RTC_DateTypeDef *d, uint32_t)
{
  if ((d->Month & 0x10U) == 0x10U) d->Month = (uint8_t)((d->Month & (uint8_t)~(0x10U)) + (uint8_t)0x0AU);
  uint32_t tmp = ((uint32_t)byteToBcd2(d->Year) << 16U) | ((uint32_t)byteToBcd2(d->Month) << 8U) |
                 (uint32_t)byteToBcd2(d->Date) | ((uint32_t)d->WeekDay << 13U);
  h->Instance->DR = tmp & 0x00FFFF3FU; /* RTC_DR_RESERVED_MASK */
  h->Instance->ISR |= RTC_ISR_INITS;  /* calendar initialised */
  return HAL_OK;
}
HAL_StatusTypeDef HAL_RTC_GetDate(RTC_HandleTypeDef *h, RTC_DateTypeDef *d, uint32_t)
{
  uint32_t tmp = h->Instance->DR & 0x00FFFF3FU;
  d->Year = bcd2ToByte((uint8_t)((tmp & 0x00FF0000U) >> 16U));
  d->Month = bcd2ToByte((uint8_t)((tmp & 0x00001F00U) >> 8U));
  d->Date = bcd2ToByte((uint8_t)(tmp & 0x0000003FU));
  d->WeekDay = (uint8_t)((tmp & 0x0000E000U) >> 13U);
  return HAL_OK;
}
uint32_t HAL_RTCEx_BKUPRead(RTC_HandleTypeDef *, uint32_t reg) { return g_backup[reg]; }
void HAL_RTCEx_BKUPWrite(RTC_HandleTypeDef *, uint32_t reg, uint32_t value) { g_backup[reg] = value; }
void HAL_PWR_EnableBkUpAccess(void) { fakePWR.CR |= PWR_CR_DBP; }
void HAL_PWR_DisableBkUpAccess(void) { fakePWR.CR &= ~PWR_CR_DBP; }
HAL_StatusTypeDef HAL_RTC_SetAlarm_IT(RTC_HandleTypeDef *h, RTC_AlarmTypeDef *, uint32_t) { h->Instance->CR |= RTC_CR_ALRAE; return HAL_OK; }
HAL_StatusTypeDef HAL_RTC_DeactivateAlarm(RTC_HandleTypeDef *h, uint32_t) { h->Instance->CR &= ~RTC_CR_ALRAE; return HAL_OK; }
HAL_StatusTypeDef HAL_ADC_Start(ADC_HandleTypeDef *) { return HAL_OK; }
HAL_StatusTypeDef HAL_ADC_PollForConversion(ADC_HandleTypeDef *, uint32_t) { return HAL_OK; }
uint32_t HAL_ADC_GetValue(ADC_HandleTypeDef *) { return g_fakeAdcValue; }
HAL_StatusTypeDef HAL_ADC_Stop(ADC_HandleTypeDef *) { return HAL_OK; }
}

Platform::UartPort SerialMon;
Platform::UartPort SerialLoRa;
Platform::UartPort SerialAt;

namespace Platform
{
uint32_t millis()
{
  if (FakeClock::autoAdvancePerCallUs) {
    FakeClock::usAcc += FakeClock::autoAdvancePerCallUs;
    FakeClock::nowMs += FakeClock::usAcc / 1000U; FakeClock::usAcc %= 1000U;
  }
  return FakeClock::nowMs;
}
uint32_t micros() { return FakeClock::nowMs * 1000U; }
void delayMs(uint32_t delay) { FakeClock::nowMs += delay; }
void delayUs(uint32_t delay) { FakeClock::usAcc += delay; FakeClock::nowMs += FakeClock::usAcc / 1000U; FakeClock::usAcc %= 1000U; }
void yield() {}
void watchdogStart() {}
void watchdogRefresh()
{
  ++g_watchdogRefreshes;
  const uint32_t gap = FakeClock::nowMs - g_watchdogLastRefreshMs;
  if (gap > g_watchdogMaxGapMs) g_watchdogMaxGapMs = gap;
  if (g_watchdogGapObserver != nullptr) g_watchdogGapObserver(gap);
  g_watchdogLastRefreshMs = FakeClock::nowMs;
}
const char *resetCauseText() { return "host test"; }
static int* pinVar(const GpioPin &pin)
{
  if (pin.port == GPIOC && pin.pin == GPIO_PIN_13) return &FakeGpio::auxLevel;
  if (pin.port == GPIOB && pin.pin == GPIO_PIN_2) return &FakeGpio::md0;
  if (pin.port == GPIOB && pin.pin == GPIO_PIN_1) return &FakeGpio::md1;
  if (pin.port == GPIOA && pin.pin == GPIO_PIN_8) return &FakeGpio::rs485de;
  if (pin.port == GPIOB && pin.pin == GPIO_PIN_7) return &FakeGpio::espEn;
  if (pin.port == GPIOB && pin.pin == GPIO_PIN_8) return &FakeGpio::espRst;
  if (pin.port == GPIOB && pin.pin == GPIO_PIN_0) return &FakeGpio::simRst;
  return nullptr;
}
void configureOutput(const GpioPin &pin, GPIO_PinState s) { gpioWrite(pin, s); }
void configureInput(const GpioPin &, uint32_t) {}
void gpioWrite(const GpioPin &pin, GPIO_PinState s)
{
  int *v = pinVar(pin);
  if (v == nullptr) return;
  if (*v && !s && v == &FakeGpio::simRst) ++FakeGpio::simResetPulses; /* falling edge = reset pulse */
  if (*v && !s && v == &FakeGpio::espRst) ++FakeGpio::espResetPulses;
  *v = s;
}
GPIO_PinState gpioRead(const GpioPin &pin) { int *v = pinVar(pin); return (v && *v) ? GPIO_PIN_SET : GPIO_PIN_RESET; }

/* Print: same algorithm as the real Stm32Platform.cpp, but host printf supports %ll. */
void Print::print(const char *value) { if (value) write(reinterpret_cast<const uint8_t *>(value), std::strlen(value)); }
void Print::print(char value) { write(static_cast<uint8_t>(value)); }
void Print::print(bool value) { print(value ? "true" : "false"); }
template <typename T> static void printInteger(Print &o, T value, int base, bool s)
{
  char b[32];
  if (base == Hexadecimal) std::snprintf(b, sizeof(b), "%llX", static_cast<unsigned long long>(value));
  else if (s) std::snprintf(b, sizeof(b), "%lld", static_cast<long long>(value));
  else std::snprintf(b, sizeof(b), "%llu", static_cast<unsigned long long>(value));
  o.print(b);
}
void Print::print(int v, int b) { printInteger(*this, v, b, true); }
void Print::print(unsigned v, int b) { printInteger(*this, v, b, false); }
void Print::print(long v, int b) { printInteger(*this, v, b, true); }
void Print::print(unsigned long v, int b) { printInteger(*this, v, b, false); }
void Print::print(long long v, int b) { printInteger(*this, v, b, true); }
void Print::print(unsigned long long v, int b) { printInteger(*this, v, b, false); }
void Print::print(float v, int d) { print(static_cast<double>(v), d); }
void Print::print(double v, int d) { char b[48]; std::snprintf(b, sizeof(b), "%.*f", d, v); print(b); }
void Print::println() { static const uint8_t nl[] = {'\r', '\n'}; write(nl, sizeof(nl)); }
int Print::printf(const char *format, ...)
{
  char b[256]; va_list a; va_start(a, format); const int w = std::vsnprintf(b, sizeof(b), format, a); va_end(a);
  if (w > 0) write(reinterpret_cast<const uint8_t *>(b), static_cast<size_t>(w) < sizeof(b) ? static_cast<size_t>(w) : sizeof(b) - 1U);
  return w;
}
int UartPort::available() const
{
  if (onPoll) { auto f = onPoll; const_cast<UartPort*>(this)->onPoll = nullptr; f(); const_cast<UartPort*>(this)->onPoll = f; }
  return static_cast<int>(rx.size());
}
int UartPort::read() { if (rx.empty()) return -1; const uint8_t v = rx.front(); rx.pop_front(); return v; }
size_t UartPort::write(const uint8_t *data, size_t length)
{
  if (!data || !length) return 0U;
  if (echoToStdout) std::fwrite(data, 1, length, stderr);
  tx.insert(tx.end(), data, data + length);
  if (onWrite) onWrite(data, length);
  return length;
}
void initializePortsForRole() {}
}

extern "C" void HAL_GPIO_Init(GPIO_TypeDef *, GPIO_InitTypeDef *) {}
