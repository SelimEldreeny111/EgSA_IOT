"""Generate the CubeIDE Supmea period accumulator from the Arduino reference.
Only include lines differ: EEPROM, backup-domain access, millis() and logging come
from platform/ArduinoCompat.hpp and platform/DebugLog.hpp, the watchdog stages from
the generated platform/Watchdog.hpp, so the record format and the calculation
are the Arduino's, line for line."""
from sync_common import ROOT, emit

A = ROOT + r"\Node\IoT_Node_Encrypted\src\app"
P = ROOT + r"\WIOT_STM32CubeIDE\Core"
NOTE = "/* Generated from Node/IoT_Node_Encrypted/src/app/%s (%s). */\n"


def rep(s, old, new):
    assert s.count(old) == 1, (old[:80], s.count(old))
    return s.replace(old, new)


src = open(A + r"\SupmeaPeriodAccumulator.cpp", encoding="utf-8").read()
src = rep(src, '#include "../platform/DebugLog.h"', '#include "platform/DebugLog.hpp"')
src = rep(src, '#include "SupmeaPeriodAccumulator.h"', '#include "app/SupmeaPeriodAccumulator.hpp"')
src = rep(src, '#include "../config/AppConfig.h"', '#include "config/AppConfig.hpp"')
src = rep(src, '#include "../devices/BackupDomainAccess.h"\n', '')
src = rep(src, '#include "../devices/RTC.h"', '#include "devices/Rtc.hpp"')
src = rep(src, '#include "../platform/Watchdog.h"', '#include "platform/Watchdog.hpp"')
src = rep(src, "#include <Arduino.h>\n#include <EEPROM.h>\n",
          '#include "platform/ArduinoCompat.hpp" // EEPROM, BackupDomainAccess, millis\n')
src = rep(src, "extern HardwareSerial SerialMon;\n", "")
# Values used only by debug prints (unused in LITE/silent builds).
src = rep(src, "    const uint32_t startedMs = millis();", "    [[gnu::unused]] const uint32_t startedMs = millis();")
src = rep(src, "        const bool cleared = clearStoredState();", "        [[gnu::unused]] const bool cleared = clearStoredState();")
for banned in ('"../', "<Arduino.h>", "<EEPROM.h>", "HardwareSerial"):
    assert banned not in src, banned
emit(P + r"\Src\app\SupmeaPeriodAccumulator.cpp", NOTE % ("SupmeaPeriodAccumulator.cpp", "include lines only") + src)

hdr = open(A + r"\SupmeaPeriodAccumulator.h", encoding="utf-8").read()
hdr = rep(hdr, '#include "AppState.h"', '#include "app/AppState.hpp"')
emit(P + r"\Inc\app\SupmeaPeriodAccumulator.hpp", NOTE % ("SupmeaPeriodAccumulator.h", "include line only") + hdr)
print("generated")
