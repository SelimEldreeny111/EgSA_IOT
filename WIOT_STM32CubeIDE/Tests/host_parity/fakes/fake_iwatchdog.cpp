/* Host IWatchdog for the generated Core/Src/platform/Watchdog.cpp (the real one
 * in ArduinoCompat.cpp programs the HAL IWDG). It records what the firmware
 * asked for; isReset() reads the fake RCC->CSR IWDGRSTF like STM32duino. */
#include "platform/ArduinoCompat.hpp"

IWatchdogClass IWatchdog;
uint32_t g_fakeIwdgTimeoutUs = 0U;
unsigned g_fakeIwdgReloads = 0U;

void IWatchdogClass::begin(uint32_t timeoutUs) { g_fakeIwdgTimeoutUs = timeoutUs; enabled_ = true; }
void IWatchdogClass::set(uint32_t timeoutUs) { g_fakeIwdgTimeoutUs = timeoutUs; }
void IWatchdogClass::reload() { ++g_fakeIwdgReloads; }
bool IWatchdogClass::isReset(bool clear)
{
  const bool iwdg = (RCC->CSR & RCC_CSR_IWDGRSTF) != 0U;
  if (iwdg && clear) __HAL_RCC_CLEAR_RESET_FLAGS();
  return iwdg;
}
