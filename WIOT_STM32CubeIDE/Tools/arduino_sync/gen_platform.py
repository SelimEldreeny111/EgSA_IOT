"""Generate the platform modules shared with the Arduino reference:
DebugLog (console levels FULL/LITE/off), Watchdog (IWDG, crash stage, self-test),
WatchdogResetCounter, PowerResetCounter and ResetCause. Only include lines and
the Arduino serial/IWatchdog declarations differ; they compile against
platform/ArduinoCompat.hpp (IWatchdog, EEPROM, GPIO) and platform/Stm32Platform.hpp."""
import os
from sync_common import ROOT, emit

A = ROOT + r"\Node\IoT_Node_Encrypted\src\platform"
P = ROOT + r"\WIOT_STM32CubeIDE\Core"
NOTE = "/* Generated from Node/IoT_Node_Encrypted/src/platform/%s (%s). */\n"


def read(name):
    return open(os.path.join(A, name), encoding="utf-8").read()


def rep(s, old, new, count=1):
    assert s.count(old) == count, (old[:80], s.count(old))
    return s.replace(old, new)


# ---------------------------------------------------------------- DebugLog
d = read("DebugLog.h")
d = rep(d, '#include "../config/AppConfig.h"', '#include "config/AppConfig.hpp"')
d = rep(d, "#include <Arduino.h>\n", '#include "platform/Stm32Platform.hpp"\n')
d = rep(d, "extern HardwareSerial SerialMon;\n", "")
d = rep(d, "static_cast<unsigned long>(millis())", "static_cast<unsigned long>(Platform::millis())")
emit(P + r"\Inc\platform\DebugLog.hpp", NOTE % ("DebugLog.h", "include lines; SerialMon is the port UART") + d)

# ---------------------------------------------------------------- ResetCause / counters
emit(P + r"\Inc\platform\ResetCause.hpp", NOTE % ("ResetCause.h", "unchanged") + read("ResetCause.h"))
for name in ("WatchdogResetCounter", "PowerResetCounter"):
    emit(P + r"\Inc\platform\%s.hpp" % name, NOTE % (name + ".h", "unchanged") + read(name + ".h"))
    c = read(name + ".cpp")
    c = rep(c, '#include "%s.h"' % name, '#include "platform/%s.hpp"' % name)
    c = rep(c, '#include "../config/AppConfig.h"', '#include "config/AppConfig.hpp"')
    c = rep(c, "#include <EEPROM.h>", '#include "platform/ArduinoCompat.hpp" // STM32duino buffered EEPROM on FlashEeprom')
    emit(P + r"\Src\platform\%s.cpp" % name, NOTE % (name + ".cpp", "include lines only") + c)

# ---------------------------------------------------------------- Watchdog
h = read("Watchdog.h")
h = rep(h, "#include <Arduino.h>", "#include <stdint.h>")
emit(P + r"\Inc\platform\Watchdog.hpp", NOTE % ("Watchdog.h", "include line only") + h)
w = read("Watchdog.cpp")
w = rep(w, '#include "DebugLog.h"', '#include "platform/DebugLog.hpp"')
w = rep(w, '#include "Watchdog.h"', '#include "platform/Watchdog.hpp"')
w = rep(w, '#include "WatchdogResetCounter.h"', '#include "platform/WatchdogResetCounter.hpp"')
w = rep(w, '#include "PowerResetCounter.h"', '#include "platform/PowerResetCounter.hpp"')
w = rep(w, '#include "ResetCause.h"', '#include "platform/ResetCause.hpp"')
w = rep(w, '#include "../config/AppConfig.h"', '#include "config/AppConfig.hpp"')
w = rep(w, "#include <IWatchdog.h>", '#include "platform/ArduinoCompat.hpp" // IWatchdog on the HAL IWDG')
w = rep(w, "extern HardwareSerial SerialMon;\n", "")
w = rep(w, "const char* stageName(WatchdogStage stage)", "[[gnu::unused]] const char* stageName(WatchdogStage stage) // debug-only")
for banned in ('"../', "<Arduino.h>", "HardwareSerial", "<IWatchdog.h>"):
    assert banned not in w, banned
emit(P + r"\Src\platform\Watchdog.cpp", NOTE % ("Watchdog.cpp", "include lines only") + w)
print("platform generated")
