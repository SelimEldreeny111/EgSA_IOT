"""Generate the commissioning modules shared with the Arduino reference:
RuntimeConfig (versioned settings record in the EEPROM image at address 256)
and SerialConfig (the "config" console on the debug UART). Only include lines
and the Arduino serial declaration differ; they compile against
platform/ArduinoCompat.hpp (buffered EEPROM, millis, delay) and the port's
SerialMon (platform/Stm32Platform.hpp)."""
import os
from sync_common import ROOT, emit

A = ROOT + r"\Node\IoT_Node_Encrypted\src\config"
P = ROOT + r"\WIOT_STM32CubeIDE\Core"
NOTE = "/* Generated from Node/IoT_Node_Encrypted/src/config/%s (%s). */\n"


def read(name):
    return open(os.path.join(A, name), encoding="utf-8").read()


def rep(s, old, new, count=1):
    assert s.count(old) == count, (old[:80], s.count(old))
    return s.replace(old, new)


def check(text):
    for banned in ('"../', "<Arduino.h>", "<EEPROM.h>", "HardwareSerial"):
        assert banned not in text, banned
    return text


# ---------------------------------------------------------------- RuntimeConfig
h = read("RuntimeConfig.h")
h = rep(h, '#include "AppConfig.h"', '#include "config/AppConfig.hpp"')
emit(P + r"\Inc\config\RuntimeConfig.hpp", NOTE % ("RuntimeConfig.h", "include line only") + check(h))

c = read("RuntimeConfig.cpp")
c = rep(c, '#include "RuntimeConfig.h"', '#include "config/RuntimeConfig.hpp"')
c = rep(c, "#include <EEPROM.h>", '#include "platform/ArduinoCompat.hpp" // STM32duino buffered EEPROM on FlashEeprom')
emit(P + r"\Src\config\RuntimeConfig.cpp", NOTE % ("RuntimeConfig.cpp", "include lines only") + check(c))

# ---------------------------------------------------------------- SerialConfig
h = read("SerialConfig.h")
h = rep(h, '#include "AppConfig.h"', '#include "config/AppConfig.hpp"')
emit(P + r"\Inc\config\SerialConfig.hpp", NOTE % ("SerialConfig.h", "include line only") + check(h))

c = read("SerialConfig.cpp")
c = rep(c, '#include "SerialConfig.h"', '#include "config/SerialConfig.hpp"')
c = rep(c, '#include "RuntimeConfig.h"', '#include "config/RuntimeConfig.hpp"')
c = rep(c, '#include "../platform/Watchdog.h"',
        '#include "platform/Watchdog.hpp"\n#include "platform/ArduinoCompat.hpp" // millis, delay, HEX')
c = rep(c, "extern HardwareSerial SerialMon;\n", "")
emit(P + r"\Src\config\SerialConfig.cpp",
     NOTE % ("SerialConfig.cpp", "include lines; SerialMon is the port UART") + check(c))
print("config generated")
