/* One simulated boot of either firmware's persistent reset counters against a
 * shared emulated-EEPROM image file (the 8 KB STM32duino image at 0x0803E000).
 *
 *   counter_boot <image> <rcc_csr_hex> <standby 0|1> [clear-wdt|clear-power] [fail-flush]
 *
 * Built twice by run_all.ps1:
 *  - without COUNTER_PORT: the unmodified Node/IoT_Node_Encrypted
 *    WatchdogResetCounter.cpp / PowerResetCounter.cpp / ResetCause.h, classified
 *    as the Arduino Watchdog.cpp initializeHardwareWatchdog() does;
 *  - with COUNTER_PORT: the port's generated Core/Src/platform/Watchdog.cpp and
 *    counters, booted through its real captureHardwareResetCause() and
 *    initializeHardwareWatchdog() with RCC->CSR / PWR SB faked, on the port's
 *    FlashEeprom-backed EEPROM API.
 * counter_parity.py drives boot sequences through both and compares results and
 * image bytes. */
#ifdef COUNTER_PORT
#include "main.h"
#include "config/AppConfig.hpp"
#include "platform/PowerResetCounter.hpp"
#include "platform/Watchdog.hpp"
#include "platform/WatchdogResetCounter.hpp"
extern uint32_t g_fakeIwdgTimeoutUs;
#else
#include "platform/PowerResetCounter.h"
#include "platform/ResetCause.h"
#include "platform/WatchdogResetCounter.h"
#endif
#include <cstdio>
#include <cstdlib>
#include <cstring>

extern uint8_t g_fakeFlashImage[8192];
extern bool g_fakeFlashFailFlush;

int main(int argc, char **argv)
{
  if (argc < 4) return 2;
  const char *image = argv[1];
  const uint32_t flags = static_cast<uint32_t>(std::strtoul(argv[2], nullptr, 16));
  const bool standby = std::atoi(argv[3]) != 0;
  const char *clear = "";
  for (int i = 4; i < argc; ++i)
  {
    if (std::strcmp(argv[i], "fail-flush") == 0) g_fakeFlashFailFlush = true;
    else clear = argv[i];
  }
  if (FILE *f = std::fopen(image, "rb"))
  {
    if (std::fread(g_fakeFlashImage, 1, sizeof(g_fakeFlashImage), f) != sizeof(g_fakeFlashImage)) return 3;
    std::fclose(f);
  }

#ifdef COUNTER_PORT
  fakeRCC.CSR = flags;
  fakePWR.CSR = standby ? PWR_FLAG_SB : 0U;
  captureHardwareResetCause();
  initializeHardwareWatchdog();
  if ((fakeRCC.CSR & 0xFF000000UL) != 0U) { std::printf("RESET FLAGS NOT CLEARED\n"); return 5; }
  if (g_fakeIwdgTimeoutUs != AppConfig::kWatchdogTimeoutUs) { std::printf("IWDG NOT ARMED\n"); return 6; }
#else
  const bool watchdogReset = (flags & ResetCause::Iwdg) != 0U; // IWatchdog.isReset(false)
  WatchdogResetCounter::initialize(watchdogReset);
  PowerResetCounter::initialize(!watchdogReset && ResetCause::isPowerReset(flags, standby));
#endif
  int cleared = -1;
  if (std::strcmp(clear, "clear-wdt") == 0) cleared = WatchdogResetCounter::clear();
  if (std::strcmp(clear, "clear-power") == 0) cleared = PowerResetCounter::clear();
  const uint32_t wdt = WatchdogResetCounter::value(), power = PowerResetCounter::value();
  const bool wdtOk = WatchdogResetCounter::storageHealthy(), powerOk = PowerResetCounter::storageHealthy();
  const bool wdtInvalid = WatchdogResetCounter::recoveredInvalidRecord();
  const bool powerInvalid = PowerResetCounter::recoveredInvalidRecord();

  FILE *f = std::fopen(image, "wb");
  if (!f) return 4;
  std::fwrite(g_fakeFlashImage, 1, sizeof(g_fakeFlashImage), f);
  std::fclose(f);
  std::printf("WDT=%lu POWER=%lu WDT_OK=%d POWER_OK=%d WDT_INVALID=%d POWER_INVALID=%d CLEAR=%d\n",
              static_cast<unsigned long>(wdt), static_cast<unsigned long>(power), wdtOk, powerOk,
              wdtInvalid, powerInvalid, cleared);
  return 0;
}
