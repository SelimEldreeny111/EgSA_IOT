"""Generate the CubeIDE power manager from the Arduino reference.
PowerManager.cpp: include block, the two wake-pin constants, the PC13 test and
the RS485 Serial1 quiesce call are substituted; every other line is unchanged
and compiles against platform/ArduinoCompat.hpp."""
import os
from sync_common import ROOT, emit

A = ROOT + r"\Node\IoT_Node_Encrypted\src\power"
P = ROOT + r"\WIOT_STM32CubeIDE\Core"
os.makedirs(P + r"\Inc\power", exist_ok=True)
os.makedirs(P + r"\Src\power", exist_ok=True)


def read(name):
    return open(os.path.join(A, name), encoding="utf-8").read()


def write(path, text):
    emit(path, text)


def rep(s, old, new):
    n = s.count(old)
    assert n == 1, (old[:80], n)
    return s.replace(old, new)


NOTE = "/* Generated from Node/IoT_Node_Encrypted/src/power/%s (%s). */\n"

write(P + r"\Inc\power\PowerManager.hpp", NOTE % ("PowerManager.h", "unchanged") + read("PowerManager.h"))
write(P + r"\Inc\power\RemoteWakeCycle.hpp", NOTE % ("RemoteWakeCycle.h", "unchanged") + read("RemoteWakeCycle.h"))

w = read("WorWakeInput.h")
w = rep(w, "#include <Arduino.h>", '#include "platform/ArduinoCompat.hpp"')
w = rep(w, "inline bool uartModeReady(uint32_t pin) {", "inline bool uartModeReady(const Platform::GpioPin& pin) {")
w = rep(w, "inline bool attachUartRx(uint32_t pin, void (*callback)()) {",
        "inline bool attachUartRx(const Platform::GpioPin& pin, void (*callback)()) {")
write(P + r"\Inc\power\WorWakeInput.hpp", NOTE % ("WorWakeInput.h", "board-pin parameter type only") + w)

c = read("PowerManager.cpp")
c = rep(c, '''#define APP_LOG_MODULE "POWER"
#include "../platform/DebugLog.h"
#include "PowerManager.h"
#include "RemoteWakeCycle.h"
#include "../storage/TelemetryArchive.h"

#include "../app/AppState.h"
#include "../comm/MQTT.h"
#include "../config/AppConfig.h"
#include "../devices/RTC.h"
#include "../devices/BackupDomainAccess.h"
#include "../platform/Watchdog.h"
#include "../radio/LoraLink.h"

#include <Arduino.h>
#include <stm32f4xx_hal.h>
#include "../config/RuntimeConfig.h"
''', '''#define APP_LOG_MODULE "POWER"
#include "platform/DebugLog.hpp"
#include "power/PowerManager.hpp"
#include "power/RemoteWakeCycle.hpp"
#include "storage/TelemetryArchive.hpp"

#include "app/AppState.hpp"
#include "config/AppConfig.hpp"
#include "devices/Rtc.hpp"
#include "platform/ArduinoCompat.hpp" // millis/digitalRead/EXTI/STM32RTC/BackupDomainAccess
#include "platform/Watchdog.hpp"
#include "radio/LoraLink.hpp"
#include "comm/MqttNode.hpp"   // Arduino ../comm/MQTT.h (IP-uplink builds)

#include "main.h"
#include "config/RuntimeConfig.hpp"
''')
# Serial objects are declared by platform/Stm32Platform.hpp (SerialAT -> SerialAt).
c = rep(c, '''#if WIOT_POWER_HAS_WOR
#include "WorWakeInput.h"
#endif

extern HardwareSerial SerialMon;
extern HardwareSerial SerialAT;
extern HardwareSerial SerialLoRa;
''', '''#if WIOT_POWER_HAS_WOR
#include "power/WorWakeInput.hpp"
#endif
''')
c = rep(c, '''constexpr uint32_t kWorWakePin = AppConfig::kLoraRxPin;''',
        '''const Platform::GpioPin kWorWakePin{GPIOA, GPIO_PIN_12}; // USART6 RX, PA12 (the Arduino sensor-node LoRa RX pin)''')
c = rep(c, '''constexpr uint32_t kWorWakePin = AppConfig::kLoraAuxPin;''',
        '''const Platform::GpioPin& kWorWakePin = AppConfig::kLoraAuxPin;''')
c = rep(c, '#if defined(PC13) && defined(RTC_CR_OSEL) && defined(RTC_TAFCR_TAMP1E)',
        '#if defined(RTC_CR_OSEL) && defined(RTC_TAFCR_TAMP1E)')
c = rep(c, '  if (AppConfig::kLoraAuxPin != PC13) return true;',
        '  if (!isBoardPinPC13(AppConfig::kLoraAuxPin)) return true;')
c = rep(c, '''  Serial1.flush();
  Serial1.end();''', '''  quiesceRs485Uart(); // Arduino: flush and end the RS485 UART''')
c = rep(c, "const char* componentModeName(bool powerDown)", "[[gnu::unused]] const char* componentModeName(bool powerDown) // debug-only")
c = rep(c, "const char* worPhaseName(WorPhase phase)", "[[gnu::unused]] const char* worPhaseName(WorPhase phase) // debug-only")
c = rep(c, "  const char* exitReason = wakeArmed", "  [[gnu::unused]] const char* exitReason = wakeArmed // logged in FULL builds")
# scheduleFreshSensorCycle() carries __attribute__((unused)) in the Arduino source.
for banned in ('"../', "<Arduino.h>", "HardwareSerial", "kLoraRxPin", "Serial1."):
    assert banned not in c, banned
write(P + r"\Src\power\PowerManager.cpp",
      NOTE % ("PowerManager.cpp", "include block, wake-pin constants, PC13 test and RS485 quiesce call only") + c)
print("power generated")
