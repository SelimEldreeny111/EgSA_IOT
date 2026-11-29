/* Stand-in for the generated Core/Src/platform/Watchdog.cpp in host tools that do
 * not test the watchdog itself: servicing maps to the fake Platform refresh
 * counter, the reset counts come from the real generated reset counters. */
#include "platform/Watchdog.hpp"
#include "platform/PowerResetCounter.hpp"
#include "platform/Stm32Platform.hpp"
#include "platform/WatchdogResetCounter.hpp"
#include <cstdio>
#include <cstdlib>

static unsigned g_servicePause = 0U;
WatchdogStage g_fakeWatchdogStage = WatchdogStage::Unknown;

void initializeHardwareWatchdog() {}
void captureHardwareResetCause() {}
void reportHardwareWatchdogStatus() {}
void serviceHardwareWatchdog() { if (g_servicePause == 0U) Platform::watchdogRefresh(); }
void serviceHardwareWatchdog(WatchdogStage stage) { markHardwareWatchdogStage(stage); serviceHardwareWatchdog(); }
void markHardwareWatchdogStage(WatchdogStage stage) { if (g_servicePause == 0U) g_fakeWatchdogStage = stage; }
void watchdogDelay(uint32_t durationMs) { Platform::delayMs(durationMs); serviceHardwareWatchdog(); }
void forceHardwareWatchdogReset(const char *reason)
{
  std::fprintf(stderr, "forceHardwareWatchdogReset: %s\n", reason ? reason : "");
  std::exit(97);
}
void runHardwareWatchdogSelfTest(WatchdogSelfTestPoint) {}
bool previousResetWasHardwareWatchdog() { return false; }
uint32_t hardwareWatchdogResetCount() { return WatchdogResetCounter::value(); }
uint32_t powerResetCount() { return PowerResetCounter::value(); }
HardwareWatchdogServicePause::HardwareWatchdogServicePause() { ++g_servicePause; }
HardwareWatchdogServicePause::~HardwareWatchdogServicePause() { --g_servicePause; }
