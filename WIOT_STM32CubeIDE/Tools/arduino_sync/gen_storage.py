"""Generate the CubeIDE storage modules from the Arduino reference.
NorFlash and TelemetryJournal: include paths only. TelemetryArchive: include
paths, logging macros, millis() and the chip constructor; logic unchanged."""
import os
from sync_common import ROOT, emit

A = ROOT + r"\Node\IoT_Node_Encrypted\src\storage"
P = ROOT + r"\WIOT_STM32CubeIDE\Core"
os.makedirs(P + r"\Inc\storage", exist_ok=True)
os.makedirs(P + r"\Src\storage", exist_ok=True)
NOTE = "/* Generated from Node/IoT_Node_Encrypted/src/storage/%s (%s). */\n"


def read(name):
    return open(os.path.join(A, name), encoding="utf-8").read()


def write(path, text):
    emit(path, text)


def rep(s, old, new, count=None):
    n = s.count(old)
    assert n >= 1 and (count is None or n == count), (old, n)
    return s.replace(old, new)


write(P + r"\Inc\storage\NorFlash.hpp", NOTE % ("NorFlash.h", "unchanged") + read("NorFlash.h"))

h = rep(read("TelemetryJournal.h"), '#include "NorFlash.h"', '#include "storage/NorFlash.hpp"')
write(P + r"\Inc\storage\TelemetryJournal.hpp", NOTE % ("TelemetryJournal.h", "include path only") + h)
c = rep(read("TelemetryJournal.cpp"), '#include "TelemetryJournal.h"', '#include "storage/TelemetryJournal.hpp"')
write(P + r"\Src\storage\TelemetryJournal.cpp", NOTE % ("TelemetryJournal.cpp", "include path only") + c)

h = read("TelemetryArchive.h")
h = rep(h, '#include "../config/AppConfig.h"', '#include "config/AppConfig.hpp"')
h = rep(h, '#include "../generated/sensor.pb.h"', '#include "generated/sensor.pb.h"')
write(P + r"\Inc\storage\TelemetryArchive.hpp", NOTE % ("TelemetryArchive.h", "include paths only") + h)

c = read("TelemetryArchive.cpp")
c = rep(c, '#define APP_LOG_MODULE "FLASH"\n#include "../platform/DebugLog.h"\n#include "TelemetryArchive.h"\n',
        '#define APP_LOG_MODULE "FLASH"\n#include "platform/DebugLog.hpp"\n#include "storage/TelemetryArchive.hpp"\n')
c = rep(c, '#include "../config/RuntimeConfig.h"', '#include "config/RuntimeConfig.hpp"')
c = rep(c, '''#include "TelemetryJournal.h"
#include "S25Fl064l.h"
#include "../app/AppState.h"
#include "../comm/SensorPayloadMapper.h"
#include "../comm/PacketCodec.h"
#include "../devices/RTC.h"
#include "../third_party/nanopb/pb_encode.h"
#include "../third_party/nanopb/pb_decode.h"
#include <Arduino.h>
extern HardwareSerial SerialMon;
''', '''#include "storage/TelemetryJournal.hpp"
#include "storage/S25Fl064l.hpp"
#include "app/AppState.hpp"
#include "comm/SensorPayloadMapper.hpp"
#include "comm/PacketCodec.hpp"
#include "devices/Rtc.hpp"
#include "platform/Stm32Platform.hpp"
#include "pb_encode.h"
#include "pb_decode.h"
''')
c = rep(c, '''S25Fl064l chip(AppConfig::kFlashMosiPin,AppConfig::kFlashMisoPin,AppConfig::kFlashSckPin,
    AppConfig::kFlashCsPin,AppConfig::kFlashSpiHz,AppConfig::kFlashExpectedJedec);''',
        '''S25Fl064l chip(AppConfig::kFlashExpectedJedec); // SPI1 PA4..PA7, see main.cpp MX_SPI1_Init''')
c = rep(c, "millis()", "Platform::millis()")
for banned in ("Arduino.h", "HardwareSerial", "../", "kFlashMosiPin"):
    assert banned not in c, banned
write(P + r"\Src\storage\TelemetryArchive.cpp",
      NOTE % ("TelemetryArchive.cpp", "include paths, millis() and the SPI chip constructor") + c)
print("generated")
