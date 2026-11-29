"""Generate the CubeIDE latching-valve driver from the Arduino reference.
Only the include block differs; the driver compiles against platform/ArduinoCompat.hpp
(GPIO, TIM10 HardwareTimer, buffered EEPROM on FlashEeprom, interrupts)."""
import os
from sync_common import ROOT, emit

A = ROOT + r"\Node\IoT_Node_Encrypted\src\devices"
P = ROOT + r"\WIOT_STM32CubeIDE\Core"
NOTE = "/* Generated from Node/IoT_Node_Encrypted/src/devices/%s (%s). */\n"


def rep(s, old, new):
    assert s.count(old) == 1, (old[:80], s.count(old))
    return s.replace(old, new)


h = open(os.path.join(A, "ValveController.h"), encoding="utf-8").read()
emit(P + r"\Inc\devices\ValveController.hpp", NOTE % ("ValveController.h", "unchanged") + h)

c = open(os.path.join(A, "ValveController.cpp"), encoding="utf-8").read()
c = rep(c, '''#define APP_LOG_MODULE "VALVE"
#include "../platform/DebugLog.h"
#include "ValveController.h"
#include "../config/AppConfig.h"
#include "../app/AppState.h"
#include <Arduino.h>
#include <EEPROM.h>
#include <HardwareTimer.h>
#include <cstring>

extern HardwareSerial SerialMon;
''', '''#define APP_LOG_MODULE "VALVE"
#include "platform/DebugLog.hpp"
#include "devices/ValveController.hpp"
#include "config/AppConfig.hpp"
#include "app/AppState.hpp"
#include "platform/ArduinoCompat.hpp" // GPIO, TIM10 HardwareTimer, buffered EEPROM
#include <cstring>
''')
for banned in ('"../', "<Arduino.h>", "<EEPROM.h>", "HardwareSerial"):
    assert banned not in c, banned
emit(P + r"\Src\devices\ValveController.cpp", NOTE % ("ValveController.cpp", "include block only") + c)
print("valve generated")
