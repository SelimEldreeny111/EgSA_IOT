/*
  Uflow WFD0606L2C3 latching solenoid valve (12 V DC, 6 W)
  STM32F401RCT6 + TB6612FNG (channel A)

  Wiring:
    TB6612 VM   <- 12 V supply (+), 100-470 uF capacitor to GND
    TB6612 VCC  <- 3.3 V
    TB6612 STBY <- 3.3 V (driver always enabled)
    TB6612 PWMA <- 3.3 V (must be HIGH or the output stays off)
    TB6612 AIN1 <- PB9   (10k pull-down to GND recommended)
    TB6612 AIN2 <- PB15  (10k pull-down to GND recommended)
    TB6612 GND  <- 12 V supply (-) and STM32 GND
    TB6612 AO1  -> valve yellow
    TB6612 AO2  -> valve black

  Serial1 (USART1): PA9 = TX, PA10 = RX, 115200 baud
    on     -> open valve
    off    -> close valve
    status -> print last commanded state
*/

#include <Arduino.h>

// "Generic F401RCTx" maps Serial to USART2 and doesn't create Serial1
#if !defined(HAVE_HWSERIAL1)
HardwareSerial Serial1(PA10, PA9);   // RX, TX
#endif

const uint32_t PIN_AIN1 = PB9;
const uint32_t PIN_AIN2 = PB15;

const uint32_t PULSE_MS = 50;        // raise toward 100 if the valve doesn't latch reliably
const uint32_t MIN_GAP_MS = 500;     // minimum time between coil pulses

bool valveOpen = false;
uint32_t lastPulse = 0;

String rxLine;
uint32_t lastRx = 0;

void coilOff() {
  digitalWrite(PIN_AIN1, LOW);
  digitalWrite(PIN_AIN2, LOW);
}

void pulse(bool forward) {
  while (millis() - lastPulse < MIN_GAP_MS) {}
  digitalWrite(PIN_AIN1, forward ? HIGH : LOW);
  digitalWrite(PIN_AIN2, forward ? LOW : HIGH);
  delay(PULSE_MS);
  coilOff();                         // never leave the coil energized
  lastPulse = millis();
}

// If ON/OFF turn out reversed, swap true/false here (or swap the valve wires)
void openValve() {
  pulse(true);
  valveOpen = true;
  Serial1.println("Valve ON (open)");
}

void closeValve() {
  pulse(false);
  valveOpen = false;
  Serial1.println("Valve OFF (closed)");
}

void handleCommand(String cmd) {
  cmd.trim();
  cmd.toLowerCase();
  if (cmd.length() == 0) return;

  if (cmd == "on") {
    openValve();
  } else if (cmd == "off") {
    closeValve();
  } else if (cmd == "status") {
    Serial1.println(valveOpen ? "Valve is ON (open)" : "Valve is OFF (closed)");
  } else {
    Serial1.print("Unknown command: ");
    Serial1.println(cmd);
    Serial1.println("Use: on | off | status");
  }
}

void setup() {
  pinMode(PIN_AIN1, OUTPUT);
  pinMode(PIN_AIN2, OUTPUT);
  coilOff();

  Serial1.setRx(PA10);
  Serial1.setTx(PA9);
  Serial1.begin(115200);
  delay(200);

  Serial1.println("Uflow valve controller ready");
  closeValve();                      // valve keeps its last state, so force a known one on boot
  Serial1.println("Commands: on | off | status");
}

void loop() {
  while (Serial1.available()) {
    char c = Serial1.read();
    lastRx = millis();
    if (c == '\n' || c == '\r') {
      handleCommand(rxLine);
      rxLine = "";
    } else if (rxLine.length() < 32) {
      rxLine += c;
    }
  }

  // Also accept commands sent with "No line ending"
  if (rxLine.length() > 0 && millis() - lastRx > 100) {
    handleCommand(rxLine);
    rxLine = "";
  }
}
