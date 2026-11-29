#define APP_LOG_MODULE "MQTT"
#include "platform/DebugLog.hpp"
#include "comm/EspAtMqttClient.hpp"

#include "comm/WifiCredentialStore.hpp"

#include "config/AppConfig.hpp"
#include "config/RuntimeConfig.hpp"
#include "platform/Stm32Platform.hpp"
#include "platform/Watchdog.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>

#if APP_HAS_IP_UPLINK

#if APP_GATEWAY_MQTT_TLS
// Optional broker credentials for the TLS gateway (Arduino MQTT.cpp). Define
// them in the private AppSecrets.hpp or as build flags; the username is only
// sent to WIOT_MQTT_CREDENTIAL_HOST, so a changed broker never receives it.
#ifndef WIOT_MQTT_CREDENTIAL_HOST
#define WIOT_MQTT_CREDENTIAL_HOST ""
#endif
#ifndef WIOT_MQTT_USERNAME
#define WIOT_MQTT_USERNAME ""
#endif
#ifndef WIOT_MQTT_PASSWORD
#define WIOT_MQTT_PASSWORD ""
#endif
#endif

EspAtMqttClient MqttClient;

namespace
{
bool appendByte(uint8_t *buffer, size_t capacity, size_t &length, uint8_t value)
{
  if (length >= capacity) return false;
  buffer[length++] = value;
  return true;
}

bool appendData(uint8_t *buffer, size_t capacity, size_t &length, const uint8_t *data, size_t dataLength)
{
  if (data == nullptr || length + dataLength > capacity) return false;
  std::memcpy(buffer + length, data, dataLength);
  length += dataLength;
  return true;
}

bool appendMqttString(uint8_t *buffer, size_t capacity, size_t &length, const char *value)
{
  const size_t valueLength = std::strlen(value);
  if (valueLength > 0xFFFFU || length + 2U + valueLength > capacity) return false;
  return appendByte(buffer, capacity, length, static_cast<uint8_t>(valueLength >> 8U)) &&
         appendByte(buffer, capacity, length, static_cast<uint8_t>(valueLength)) &&
         appendData(buffer, capacity, length, reinterpret_cast<const uint8_t *>(value), valueLength);
}

size_t encodeRemainingLength(size_t value, uint8_t *output)
{
  size_t length = 0U;
  do
  {
    uint8_t encoded = static_cast<uint8_t>(value % 128U);
    value /= 128U;
    if (value > 0U) encoded |= 0x80U;
    output[length++] = encoded;
  } while (value > 0U && length < 4U);
  return length;
}

/** Build header + body into one packet buffer. */
bool buildPacket(uint8_t type, const uint8_t *body, size_t bodyLength,
                 uint8_t *packet, size_t capacity, size_t &length)
{
  uint8_t remaining[4];
  const size_t remainingLength = encodeRemainingLength(bodyLength, remaining);
  length = 0U;
  return appendByte(packet, capacity, length, type) &&
         appendData(packet, capacity, length, remaining, remainingLength) &&
         appendData(packet, capacity, length, body, bodyLength);
}

/** Escape one value for a quoted ESP-AT parameter ('"', '\\' and ',' get a
 *  backslash). False if it does not fit or contains CR/LF. */
[[gnu::unused]] bool escapeAtString(const char *input, char *output, size_t outputSize)
{
  size_t used = 0U;
  for (const char *c = input; *c != '\0'; ++c)
  {
    if (*c == '\r' || *c == '\n') return false;
    const bool reserved = *c == '"' || *c == '\\' || *c == ',';
    if (used + (reserved ? 2U : 1U) >= outputSize) return false;
    if (reserved) output[used++] = '\\';
    output[used++] = *c;
  }
  output[used] = '\0';
  return true;
}

/** Marks the client busy for one AT/TCP wait (Arduino g_modemOperationActive). */
struct BusyScope
{
  explicit BusyScope(bool &flag) : flag_(flag), previous_(flag) { flag_ = true; }
  ~BusyScope() { flag_ = previous_; }
  BusyScope(const BusyScope &) = delete;
  BusyScope &operator=(const BusyScope &) = delete;

private:
  bool &flag_;
  bool previous_;
};

#if defined(USE_SIM800)
// Arduino IoT_Node.cpp GPRS_MAX_RETRIES / GPRS_RETRY_INTERVAL.
constexpr uint8_t kGprsMaxRetries = 5U;
constexpr uint32_t kGprsRetryIntervalMs = 5000UL;
#endif

/** Arduino logMqttStateDetails(): PubSubClient status text (verbose logs only). */
void logMqttStateDetails(int state)
{
  (void)state;
  if (!AppConfig::kEnableVerboseMqttLogs) return;
  switch (state)
  {
    case -4: APP_DEBUG_PRINTLN("  Connection Timeout"); break;
    case -3: APP_DEBUG_PRINTLN("  Connection Lost"); break;
    case -2: APP_DEBUG_PRINTLN("  Connect Failed"); break;
    case -1: APP_DEBUG_PRINTLN("  Disconnected"); break;
    case 0: APP_DEBUG_PRINTLN("  Connected"); break;
    case 1: APP_DEBUG_PRINTLN("  Connect Bad Protocol"); break;
    case 2: APP_DEBUG_PRINTLN("  Connect Bad Client ID"); break;
    case 3: APP_DEBUG_PRINTLN("  Connect Unavailable"); break;
    case 4: APP_DEBUG_PRINTLN("  Connect Bad Credentials"); break;
    case 5: APP_DEBUG_PRINTLN("  Connect Unauthorized"); break;
    default: APP_DEBUG_PRINTLN("  Unknown State"); break;
  }
}
}

void EspAtMqttClient::printEspFirmwareVersion()
{
#if !defined(USE_SIM800) && APP_DEBUG_FULL_ENABLED
  // Arduino printEspFirmwareVersion(): FULL debug only, after every modem reset.
  APP_DEBUG_PRINTLN("\n--- Querying ESP-AT firmware version (AT+GMR) ---");
  SerialAt.clearRx();
  writeCommand("AT+GMR");
  const uint32_t start = Platform::millis();
  bool sawAnything = false;
  while (Platform::millis() - start < 2000U)
  {
    while (SerialAt.available() > 0)
    {
      const int c = SerialAt.read();
      if (c < 0) break;
      APP_DEBUG_WRITE(static_cast<uint8_t>(c));
      sawAnything = true;
    }
    Platform::delayMs(1U); // bounded 2 s read inside the ModemInitialization window
  }
  if (!sawAnything)
  {
    APP_DEBUG_PRINTLN("(no response from ESP — check baud / wiring)");
  }
  APP_DEBUG_PRINTLN("\n--- End AT+GMR ---");
  clearAtWindow();
#endif
}

EspAtMqttClient::EspAtMqttClient()
    : callback_(nullptr), clientId_(""), commandTopic_(""), broadcastTopic_(""),
      receiptTopic_(nullptr), subscribeQos_(0U), subscriptionsReady_(false),
      recoveryPending_(false), receiveOnly_(false), busy_(false), subscribePacketId_(0U),
      connectionGeneration_(0U), pendingAcks_{}, pendingAckCount_(0U),
      modemInitialized_(false), tcpConnected_(false), mqttConnected_(false),
      pingOutstanding_(false), provisioningPromptUsed_(false), lastReconnectAttemptMs_(0U),
      lastTxMs_(0U), pingSentMs_(0U), packetId_(1U), tcpFailures_(0U),
      retryPolicy_(AppConfig::kNetworkRetriesPerStage), state_(-1), networkEverJoined_(false),
      atWindow_{}, atWindowLength_(0U), ipHeader_{}, ipHeaderLength_(0U),
      ipHeaderCandidate_(false), ipExpectedLength_(0U), ipPayloadLength_(0U),
      ipPayload_{}, mqttRx_{}, mqttRxLength_(0U)
{
}

void EspAtMqttClient::hardwareResetModem()
{
#if defined(USE_SIM800)
  // Arduino resetSim800Hardware(): open-drain LOW pulse (never drive the
  // modem's pulled-up RESET to 3.3 V), then the UART and the boot delay.
  GPIO_InitTypeDef gpio{};
  gpio.Pin = AppConfig::kSimResetPin.pin;
  gpio.Mode = GPIO_MODE_OUTPUT_OD;
  gpio.Pull = GPIO_NOPULL;
  gpio.Speed = GPIO_SPEED_FREQ_LOW;
  Platform::gpioWrite(AppConfig::kSimResetPin, GPIO_PIN_SET);
  HAL_GPIO_Init(AppConfig::kSimResetPin.port, &gpio);
  Platform::gpioWrite(AppConfig::kSimResetPin, GPIO_PIN_RESET);
  Platform::delayMs(AppConfig::kSimResetPulseMs);
  Platform::gpioWrite(AppConfig::kSimResetPin, GPIO_PIN_SET);
  (void)SerialAt.begin(AppConfig::kModemBaud, Platform::UartFrameFormat::Data8N1);
  const uint32_t bootDelayMs = AppConfig::kSimBootDelayMs;
#else
  // Same sequence as the Arduino resetAndWakeEsp8266(): hold ESP_RST low,
  // enable ESP_EN, start the UART, release reset, wait for ESP-AT to boot.
  // It also wakes ESP-AT from AT+GSLP deep sleep.
  Platform::configureOutput(AppConfig::kEspResetPin, GPIO_PIN_RESET);
  Platform::configureOutput(AppConfig::kEspEnablePin, GPIO_PIN_SET);
  Platform::delayMs(AppConfig::kEspResetPulseMs);
  (void)SerialAt.begin(AppConfig::kModemBaud, Platform::UartFrameFormat::Data8N1);
  Platform::gpioWrite(AppConfig::kEspResetPin, GPIO_PIN_SET);
  const uint32_t bootDelayMs = AppConfig::kEspBootDelayMs;
#endif
  const uint32_t start = Platform::millis();
  while (Platform::millis() - start < bootDelayMs)
  {
    Platform::watchdogRefresh(); // bounded by the boot delay
    Platform::delayMs(10U);
  }
  SerialAt.clearRx();
  resetParser();
  modemInitialized_ = false;
  tcpConnected_ = false;
  mqttConnected_ = false;
}

void EspAtMqttClient::begin(MessageCallback callback, const char *clientId, const char *commandTopic,
                            const char *broadcastTopic, const char *receiptTopic, uint8_t subscribeQos)
{
  callback_ = callback;
  clientId_ = clientId;
  commandTopic_ = commandTopic;
  broadcastTopic_ = broadcastTopic;
  receiptTopic_ = receiptTopic;
  subscribeQos_ = subscribeQos > 1U ? 1U : subscribeQos;
  subscriptionsReady_ = false;
  recoveryPending_ = false;
  pendingAckCount_ = 0U;
  serviceHardwareWatchdog(WatchdogStage::ModemInitialization);
#if WIOT_GATEWAY_COOPERATIVE_WIFI
  // Arduino initializeMqttTransport() on the ESP8266 gateway: start the modem
  // reset and return; boot and association advance from the loop.
  startWifiJoin();
#else
  // Arduino initializeMqttTransport(): modem hardware reset, then (FULL debug)
  // the ESP-AT firmware query.
  hardwareResetModem();
  APP_DEBUG_ONLY(printEspFirmwareVersion());
#endif
  serviceHardwareWatchdog(WatchdogStage::ModemInitialization);
  lastReconnectAttemptMs_ = Platform::millis() - AppConfig::kMqttReconnectIntervalMs;
}

void EspAtMqttClient::clearAtWindow()
{
  atWindowLength_ = 0U;
  atWindow_[0] = '\0';
  atLineStart_ = 0U;
}

void EspAtMqttClient::appendAtText(uint8_t value)
{
  if (atWindowLength_ + 1U >= sizeof(atWindow_))
  {
    const size_t keep = sizeof(atWindow_) / 2U;
    const size_t dropped = atWindowLength_ - keep;
    std::memmove(atWindow_, atWindow_ + dropped, keep);
    atWindowLength_ = keep;
    atLineStart_ = atLineStart_ > dropped ? atLineStart_ - dropped : 0U;
  }
  atWindow_[atWindowLength_++] = static_cast<char>(value);
  atWindow_[atWindowLength_] = '\0';
  if (value == '\n')
  {
    // Arduino GatewayEspAtStream: the association loss is reported once per
    // complete "WIFI DISCONNECT" line, whatever the connection state.
    if (std::strcmp(atWindow_ + atLineStart_, "WIFI DISCONNECT\r\n") == 0) wifiDisconnectSeen_ = true;
    atLineStart_ = atWindowLength_;
  }
  // Only act on a complete line, so the same text is not re-detected on
  // every following byte.
  if (value == '\n' && tcpConnected_)
  {
    if (std::strstr(atWindow_, "CLOSED\r\n") != nullptr ||
        std::strstr(atWindow_, "WIFI DISCONNECT\r\n") != nullptr ||
        std::strstr(atWindow_, "+PDP: DEACT\r\n") != nullptr)
    {
      APP_DEBUG_PRINTLN("Modem reported link loss");
      if (std::strstr(atWindow_, "+PDP: DEACT") != nullptr) modemInitialized_ = false; // GPRS lost
      markDisconnected();
      clearAtWindow();
    }
  }
}

bool EspAtMqttClient::atWindowContains(const char *token) const
{
  return token != nullptr && std::strstr(atWindow_, token) != nullptr;
}

bool EspAtMqttClient::atWindowHasLine(const char *line, bool prefix) const
{
  const size_t length = std::strlen(line);
  for (const char *p = std::strstr(atWindow_, line); p != nullptr; p = std::strstr(p + 1, line))
  {
    if (p != atWindow_ && p[-1] != '\n') continue;
    if (prefix || p[length] == '\r' || p[length] == '\n') return true;
  }
  return false;
}

bool EspAtMqttClient::wifiOnline() const
{
#if WIOT_GATEWAY_COOPERATIVE_WIFI
  return wifiState_ == WifiState::Online;
#else
  return modemInitialized_;
#endif
}

void EspAtMqttClient::consumeSerialByte(uint8_t value)
{
  static const char prefix[] = "+IPD,";
  if (ipExpectedLength_ > 0U)
  {
    if (ipPayloadLength_ < sizeof(ipPayload_)) ipPayload_[ipPayloadLength_] = value;
    ++ipPayloadLength_;
    if (ipPayloadLength_ >= ipExpectedLength_)
    {
      if (ipPayloadLength_ <= sizeof(ipPayload_))
        consumeMqttBytes(ipPayload_, ipPayloadLength_);
      ipExpectedLength_ = 0U;
      ipPayloadLength_ = 0U;
    }
    return;
  }

  if (!ipHeaderCandidate_)
  {
    if (value == '+')
    {
      ipHeaderCandidate_ = true;
      ipHeaderLength_ = 0U;
      ipHeader_[ipHeaderLength_++] = static_cast<char>(value);
    }
    else
    {
      appendAtText(value);
    }
    return;
  }

  if (ipHeaderLength_ < sizeof(ipHeader_) - 1U)
    ipHeader_[ipHeaderLength_++] = static_cast<char>(value);
  ipHeader_[ipHeaderLength_] = '\0';

  if (ipHeaderLength_ <= sizeof(prefix) - 1U)
  {
    if (std::strncmp(ipHeader_, prefix, ipHeaderLength_) == 0) return;
    for (size_t index = 0U; index < ipHeaderLength_; ++index)
      appendAtText(static_cast<uint8_t>(ipHeader_[index]));
    ipHeaderCandidate_ = false;
    ipHeaderLength_ = 0U;
    return;
  }

  if (value == ':')
  {
    char *digits = ipHeader_ + sizeof(prefix) - 1U;
    char *lastComma = std::strrchr(digits, ',');
    if (lastComma != nullptr) digits = lastComma + 1;
    ipExpectedLength_ = static_cast<size_t>(std::strtoul(digits, nullptr, 10));
    ipPayloadLength_ = 0U;
    ipHeaderCandidate_ = false;
    ipHeaderLength_ = 0U;
    if (ipExpectedLength_ == 0U)
    {
      markDisconnected();
    }
    // A segment larger than the buffer is still consumed byte for byte (and
    // dropped) so it can never be misread as AT text.
  }
  else if (ipHeaderLength_ + 1U >= sizeof(ipHeader_) || value == '\n')
  {
    for (size_t index = 0U; index < ipHeaderLength_; ++index)
      appendAtText(static_cast<uint8_t>(ipHeader_[index]));
    ipHeaderCandidate_ = false;
    ipHeaderLength_ = 0U;
  }
}

void EspAtMqttClient::pollSerial()
{
  while (SerialAt.available() > 0)
  {
    const int value = SerialAt.read();
    if (value >= 0) consumeSerialByte(static_cast<uint8_t>(value));
  }
}

bool EspAtMqttClient::waitFor(const char *success, uint32_t timeoutMs, const char *alternative)
{
  // No watchdog refresh inside a modem wait (Arduino/TinyGSM): the caller
  // services the IWDG around each modem operation, so an operation that stays
  // blocked for longer than the IWDG timeout resets the STM32 with its stage
  // recorded, exactly as an Arduino TinyGSM call that never returns.
  BusyScope busy(busy_);
  clearAtWindow();
  const uint32_t start = Platform::millis();
  while (Platform::millis() - start < timeoutMs)
  {
    pollSerial();
    if (atWindowContains(success) || atWindowContains(alternative)) return true;
    if (atWindowContains("ERROR") || atWindowContains("FAIL")) return false;
    Platform::delayMs(1U);
  }
  return false;
}

bool EspAtMqttClient::waitForLine(const char *line, uint32_t timeoutMs)
{
  // Match a whole response line, so "WIFI CONNECTED"/"WIFI DISCONNECT" can
  // never satisfy a CIPSTART that waits for "CONNECT".
  char framed[32];
  std::snprintf(framed, sizeof(framed), "\n%s\r", line);
  const size_t lineLength = std::strlen(line);
  BusyScope busy(busy_);
  clearAtWindow();
  const uint32_t start = Platform::millis();
  while (Platform::millis() - start < timeoutMs)
  {
    pollSerial(); // no IWDG refresh inside a modem wait (see waitFor)
    if (atWindowContains(framed) ||
        (std::strncmp(atWindow_, line, lineLength) == 0 && atWindow_[lineLength] == '\r'))
      return true;
    if (atWindowContains("ERROR") || atWindowContains("FAIL") || atWindowContains("ALREADY CONNECTED"))
      return false;
    Platform::delayMs(1U);
  }
  return false;
}

void EspAtMqttClient::writeCommand(const char *command)
{
  clearAtWindow();
  SerialAt.write(reinterpret_cast<const uint8_t *>(command), std::strlen(command));
  static const uint8_t crlf[] = {'\r', '\n'};
  SerialAt.write(crlf, sizeof(crlf));
}

bool EspAtMqttClient::sendAt(const char *command, const char *success, uint32_t timeoutMs)
{
  writeCommand(command);
  return waitFor(success, timeoutMs);
}

bool EspAtMqttClient::recordNetworkFailure()
{
  // Arduino recordNetworkConnectionFailure(): count one failed physical
  // attempt and execute the two-stage recovery.
  APP_DEBUG_PRINT("[NETWORK] Failed attempt, stage ");
  APP_DEBUG_PRINT(static_cast<unsigned>(retryPolicy_.stage()));
  APP_DEBUG_PRINT(": ");
  APP_DEBUG_PRINT(static_cast<unsigned>(retryPolicy_.failures() + 1U));
  APP_DEBUG_PRINT('/');
  APP_DEBUG_PRINTLN(static_cast<unsigned>(AppConfig::kNetworkRetriesPerStage));
  const NetworkRetryPolicy::Action action = retryPolicy_.failedAttempt();
  if (action == NetworkRetryPolicy::Action::ResetModem)
  {
    // Arduino resetMqttTransportForNetworkRecovery(): close, modem RST and
    // re-initialisation; correlated replies stay queued in RAM.
    APP_DEBUG_PRINTLN("[NETWORK] First retry budget exhausted: resetting active modem RST");
    serviceHardwareWatchdog(WatchdogStage::ModemInitialization);
    hardwareResetModem();
    APP_DEBUG_ONLY(printEspFirmwareVersion());
    serviceHardwareWatchdog(WatchdogStage::ModemInitialization);
    tcpFailures_ = 0U;
    APP_DEBUG_PRINTLN("[NETWORK] Modem reset finished; starting second retry budget");
  }
  else if (action == NetworkRetryPolicy::Action::ResetControllerAndModem)
  {
    // Arduino resetModemAndControllerForNetworkFailure(): pulse the modem RST,
    // then the fast IWDG reset, so the next boot counts it as a watchdog reset
    // with the "deliberate recovery reset" stage.
    APP_DEBUG_PRINTLN("[NETWORK] Second retry budget exhausted: resetting modem RST + STM32");
    serviceHardwareWatchdog(WatchdogStage::ModemInitialization);
    hardwareResetModem();
    forceHardwareWatchdogReset("Second GSM/WiFi retry budget exhausted; modem RST pulsed");
  }
  Platform::watchdogRefresh();
  return false;
}

bool EspAtMqttClient::recordNetworkSuccess()
{
  // Arduino recordNetworkConnectionSuccess().
  if (retryPolicy_.failures() != 0U || retryPolicy_.stage() != 1U)
  {
    APP_DEBUG_PRINTLN("[NETWORK] Connected; retry recovery cleared (stage 1, 0 failures)");
  }
  retryPolicy_.connected();
  networkEverJoined_ = true;
  Platform::watchdogRefresh();
  return true;
}

bool EspAtMqttClient::initializeModem()
{
  // Arduino: serviceHardwareWatchdog(ModemInitialization); modem.init(); serviceHardwareWatchdog();
  serviceHardwareWatchdog(WatchdogStage::ModemInitialization);
  if (!sendAt("AT", "OK", 1500U) && !sendAt("AT", "OK", 1500U))
  {
    APP_DEBUG_PRINTLN("Modem did not answer AT");
    serviceHardwareWatchdog();
    return false;
  }
  (void)sendAt("ATE0", "OK", 1000U);
  serviceHardwareWatchdog();
  return true;
}

#if defined(USE_SIM800)
bool EspAtMqttClient::simDataLinkUp()
{
  // Arduino ensureMqttConnection(): TinyGSM isNetworkConnected() (registered,
  // home or roaming) and isGprsConnected() (attached with a local IP), each
  // followed by a watchdog refresh.
  const bool registered = sendAt("AT+CREG?", "OK", 1000U) &&
                          (atWindowContains(",1\r") || atWindowContains(",5\r"));
  serviceHardwareWatchdog();
  if (!registered) return false;
  bool attached = sendAt("AT+CGATT?", "OK", 1000U) && atWindowContains("+CGATT: 1");
  if (attached)
  {
    writeCommand("AT+CIFSR"); // answers with the local IP address, no OK
    attached = waitFor(".", 10000U);
  }
  serviceHardwareWatchdog();
  return attached;
}
#endif

#if defined(USE_SIM800)
bool EspAtMqttClient::joinGsm()
{
  // Arduino connectNetwork(): waitForNetwork(10 s), then gprsConnect(APN);
  // single-connection TCP with +IPD headers (same parser as ESP-AT).
  serviceHardwareWatchdog(WatchdogStage::GsmRegistration);
  APP_DEBUG_PRINTLN("Connecting to GSM network.......");
  bool registered = false;
  const uint32_t start = Platform::millis();
  while (!registered && Platform::millis() - start < 10000U)
  {
    if (sendAt("AT+CREG?", "OK", 1000U))
      registered = atWindowContains(",1\r") || atWindowContains(",5\r");
    if (!registered) Platform::delayMs(250U);
  }
  serviceHardwareWatchdog(); // TinyGSM waitForNetwork(10 s) returned
  if (!registered)
  {
    APP_LOG_ERROR("Network FAILED, retrying......");
    return false;
  }
  APP_DEBUG_PRINTLN("Network connected, connecting GPRS...");
  // One IWDG window for the whole attach, as for TinyGSM gprsConnect(): a
  // modem that stays silent past the IWDG timeout resets the STM32 with the
  // "SIM800 GPRS attach" stage recorded.
  serviceHardwareWatchdog(WatchdogStage::GprsAttach);
  char command[160];
  (void)sendAt("AT+CIPSHUT", "SHUT OK", 65000U);
#if APP_ENABLE_SERIAL_CONFIG
  // Arduino: a commissioned APN replaces the firmware APN.
  const char *apn = RuntimeConfig::active().apn[0] ? RuntimeConfig::active().apn : kApn;
#else
  const char *apn = kApn;
#endif
  const int written = std::snprintf(command, sizeof(command), "AT+CSTT=\"%s\",\"%s\",\"%s\"",
                                    apn, kNetworkUser, kNetworkPassword);
  bool ok = sendAt("AT+CGATT=1", "OK", 60000U) && sendAt("AT+CIPMUX=0", "OK", 1500U) &&
            sendAt("AT+CIPHEAD=1", "OK", 1500U) && sendAt("AT+CIPQSEND=0", "OK", 1500U) &&
            written > 0 && static_cast<size_t>(written) < sizeof(command) &&
            sendAt(command, "OK", 5000U) && sendAt("AT+CIICR", "OK", 85000U);
  bool hasIp = false;
  if (ok)
  {
    writeCommand("AT+CIFSR"); // answers with the local IP address, no OK
    hasIp = waitFor(".", 10000U);
  }
  serviceHardwareWatchdog(); // the attach returned
  if (!ok)
  {
    APP_LOG_ERROR("GPRS FAILED, retrying...");
    return false;
  }
  if (!hasIp)
  {
    APP_DEBUG_PRINTLN("GPRS FAILED (no IP address), retrying...");
    return false;
  }
  APP_DEBUG_PRINTLN("GPRS Connected");
  return true;
}
#else
bool EspAtMqttClient::joinWifi(const char *source, const char *ssid, const char *password)
{
  // Arduino connectWifiWithCredentials(): two attempts, each failure counted.
  for (int attempt = 0; attempt < 2; ++attempt)
  {
    serviceHardwareWatchdog(WatchdogStage::WifiJoin);
    APP_DEBUG_PRINT("Connecting to ");
    APP_DEBUG_PRINT(source);
    APP_DEBUG_PRINT(" WiFi SSID: ");
    APP_DEBUG_PRINTLN(ssid);
    // ESP-AT requires '"', '\\' and ',' to be escaped inside a quoted
    // parameter (Arduino review fix); 2 x (32 + 64) bytes covers the worst case.
    char atSsid[2U * 32U + 1U];
    char atPassword[2U * 64U + 1U];
    if (!escapeAtString(ssid, atSsid, sizeof(atSsid)) ||
        !escapeAtString(password, atPassword, sizeof(atPassword)))
    {
      APP_LOG_ERROR("WiFi credentials are too long or contain line breaks");
      return false;
    }
    char join[224];
    const int written = std::snprintf(join, sizeof(join), "AT+CWJAP=\"%s\",\"%s\"", atSsid, atPassword);
    const bool connected = written > 0 && static_cast<size_t>(written) < sizeof(join) &&
                           sendAt("AT+CWMODE=1", "OK", 1500U) && sendAt(join, "OK", 25000U);
    // The join returned normally: refresh so the next bounded retry gets a
    // full window (Arduino). A join that never returns is not refreshed.
    serviceHardwareWatchdog();
    if (connected)
    {
      APP_DEBUG_PRINT(source);
      APP_DEBUG_PRINTLN(" WiFi connected");
      return true;
    }
    APP_LOG_ERROR("WiFi join failed");
    recordNetworkFailure();
    if (!modemInitialized_ && !initializeModem()) return false; // reset by the retry policy
    const uint32_t start = Platform::millis();
    while (Platform::millis() - start < 5000U) // WIFI_RETRY_INTERVAL
    {
      Platform::watchdogRefresh();
      Platform::delayMs(10U);
    }
  }
  return false;
}
#endif

bool EspAtMqttClient::joinNetwork()
{
  serviceHardwareWatchdog(WatchdogStage::ModemInitialization);
  if (!initializeModem()) return recordNetworkFailure();
  modemInitialized_ = true;
#if defined(USE_SIM800)
  // Arduino connectNetwork(): up to GPRS_MAX_RETRIES (5) registration/GPRS
  // attempts in one call, GPRS_RETRY_INTERVAL (5 s) apart, every failure counted.
  bool joined = false;
  for (uint8_t attempt = 0U; attempt < kGprsMaxRetries && !joined; ++attempt)
  {
    joined = joinGsm();
    if (joined) break;
    recordNetworkFailure(); // may reset the modem (stage 1) or the STM32 (stage 2)
    if (!modemInitialized_)
    {
      // Arduino: the stage-1 reset re-runs modem.init() before the loop continues.
      (void)initializeModem();
      modemInitialized_ = true;
    }
    watchdogDelay(kGprsRetryIntervalMs);
  }
  if (!joined)
  {
    APP_LOG_ERROR("GPRS connection failed after retries!");
    modemInitialized_ = false;
    return false; // every failed attempt was already counted
  }
#else
  // Priority (Arduino connectNetwork()): serial-configured -> configured firmware
  // -> saved flash fallback -> operator. A configured connection never
  // overwrites the saved fallback.
  bool joined = false;
#if APP_ENABLE_SERIAL_CONFIG
  const auto &configured = RuntimeConfig::active();
  if (configured.ssid[0])
  {
    APP_DEBUG_PRINTLN("Trying the serial-configured network first.");
    joined = joinWifi("serial configured", configured.ssid, configured.password);
  }
#endif
  if (!joined)
  {
    APP_DEBUG_PRINTLN("WiFi priority: configured firmware -> saved flash fallback -> operator fallback.");
    joined = joinWifi("configured firmware", kWifiSsid, kWifiPassword);
  }
  if (joined)
  {
    APP_DEBUG_PRINTLN("Configured WiFi connected; saved flash fallback remains unchanged.");
  }
  else
  {
    APP_DEBUG_PRINTLN("Configured firmware WiFi is not connected.");
    WifiCredentialStore::Credentials saved{};
    if (WifiCredentialStore::load(saved))
    {
      APP_DEBUG_PRINTLN("Fallback WiFi credentials found in flash.");
      if (WifiCredentialStore::matches(saved, kWifiSsid, kWifiPassword))
      {
        APP_DEBUG_PRINTLN("Saved fallback matches configured WiFi; duplicate attempt skipped.");
      }
      else
      {
        joined = joinWifi("saved flash fallback", saved.ssid, saved.password);
        if (!joined) APP_LOG_ERROR("Saved flash fallback WiFi failed.");
      }
    }
    else
    {
      APP_DEBUG_PRINTLN("No valid fallback WiFi credentials found in flash.");
    }
  }
  if (!joined)
  {
    if (provisioningPromptUsed_)
    {
      APP_DEBUG_PRINTLN("WiFi provisioning prompt already used this boot; automatic retry will continue later.");
      modemInitialized_ = false;
      return false; // no new physical network attempt in this branch
    }
    provisioningPromptUsed_ = true;
    char ssid[WifiCredentialStore::kSsidMaxLength + 1U] = {};
    char password[WifiCredentialStore::kPasswordMaxLength + 1U] = {};
    if (!WifiCredentialStore::promptOperator(ssid, sizeof(ssid), password, sizeof(password)))
    {
      APP_DEBUG_PRINTLN("WiFi credential entry cancelled or timed out.");
      modemInitialized_ = false;
      return false; // operator timeout is not a failed modem join
    }
    if (!joinWifi("operator fallback", ssid, password))
    {
      APP_LOG_ERROR("WiFi connection failed after configured, saved fallback, and operator credentials.");
      modemInitialized_ = false;
      return false; // individual attempts were already counted
    }
    joined = true;
    // Arduino saveConnectedWifiAsFallback().
    if (WifiCredentialStore::save(ssid, password))
    {
      APP_DEBUG_PRINTLN("Saved operator fallback WiFi as the flash fallback network.");
    }
    else
    {
      APP_DEBUG_PRINTLN("Connected to operator fallback WiFi, but could not save it as the flash fallback.");
    }
  }
  (void)sendAt("AT+CIPCLOSE", "OK", 1500U); // drop any stale link before CIPMUX
  if (!sendAt("AT+CIPMUX=0", "OK", 1500U))
  {
    modemInitialized_ = false;
    return recordNetworkFailure();
  }
#endif
  modemInitialized_ = true;
  return recordNetworkSuccess();
}

#if WIOT_GATEWAY_COOPERATIVE_WIFI
/* ============ ESP8266 gateway: cooperative Wi-Fi join (Arduino GatewayWifiLink) ============
 * Every call does one bounded slice of work and returns, so the gateway loop
 * keeps receiving, acknowledging and granting LoRa while the modem boots and
 * associates. Differences from the Arduino: one TCP link (AT+CIPMUX=0, as the
 * rest of this client) and replies read from the shared AT window. */
namespace
{
constexpr uint32_t kWifiAtTimeoutMs = 3000U;
constexpr uint32_t kWifiJoinTimeoutMs = 30000U;
constexpr uint32_t kWifiRetrySpacingMs = 5000U;
constexpr uint32_t kWifiRetryCycleMs = 30000U;
}

void EspAtMqttClient::wifiEnter(WifiState state, uint32_t now)
{
  wifiState_ = state;
  wifiStarted_ = now;
  clearAtWindow(); // replies seen so far belong to the previous step
}

void EspAtMqttClient::wifiAssertReset(uint32_t now)
{
  Platform::configureOutput(AppConfig::kEspResetPin, GPIO_PIN_RESET); // ESP_RST is active low
  SerialAt.clearRx();
  resetParser();
  markDisconnected();
  modemInitialized_ = false;
  wifiLegacyMode_ = false;
  wifiLegacyJoin_ = false;
  wifiDisconnectSeen_ = false;
  wifiEnter(WifiState::Reset, now);
}

void EspAtMqttClient::startWifiJoin()
{
  wifiAssertReset(Platform::millis());
  Platform::configureOutput(AppConfig::kEspEnablePin, GPIO_PIN_SET);
  (void)SerialAt.begin(AppConfig::kModemBaud, Platform::UartFrameFormat::Data8N1);
  wifiSource_ = WifiSource::Commissioned;
  wifiFailures_ = 0U;
}

void EspAtMqttClient::wifiSend(const char *command, WifiState state, uint32_t now)
{
  writeCommand(command);
  wifiEnter(state, now);
}

EspAtMqttClient::WifiReply EspAtMqttClient::takeWifiReply()
{
  if (atWindowHasLine("+CWJAP:", true)) wifiJoinErrorCode_ = true;
  if (atWindowHasLine("OK")) return WifiReply::Ok;
  if (atWindowHasLine("ERROR")) return WifiReply::Error;
  if (atWindowHasLine("FAIL")) return WifiReply::Fail;
  if (atWindowHasLine("busy", true)) return WifiReply::Busy;
  return WifiReply::Waiting;
}

bool EspAtMqttClient::takeWifiDisconnect()
{
  const bool seen = wifiDisconnectSeen_;
  wifiDisconnectSeen_ = false;
  return seen;
}

void EspAtMqttClient::wifiStartCandidate(uint32_t now)
{
#if APP_ENABLE_SERIAL_CONFIG
  const char *configuredSsid = RuntimeConfig::active().ssid;
  const char *configuredPassword = RuntimeConfig::active().password;
#else
  const char *configuredSsid = "";
  const char *configuredPassword = "";
#endif
  // Priority: serial-configured -> firmware -> saved flash fallback; a source
  // equal to one already tried is skipped. No operator prompt on the gateway.
  const char *label = nullptr;
  wifiSsid_ = nullptr;
  wifiPassword_ = nullptr;
  while (wifiSource_ != WifiSource::Exhausted && wifiSsid_ == nullptr)
  {
    switch (wifiSource_)
    {
      case WifiSource::Commissioned:
        if (*configuredSsid)
        {
          wifiSsid_ = configuredSsid;
          wifiPassword_ = configuredPassword;
          label = "serial";
        }
        else wifiSource_ = WifiSource::Firmware;
        break;
      case WifiSource::Firmware:
        if (*kWifiSsid && (std::strcmp(kWifiSsid, configuredSsid) != 0 ||
                           std::strcmp(kWifiPassword, configuredPassword) != 0))
        {
          wifiSsid_ = kWifiSsid;
          wifiPassword_ = kWifiPassword;
          label = "firmware";
        }
        else wifiSource_ = WifiSource::Saved;
        break;
      case WifiSource::Saved:
        if (WifiCredentialStore::load(wifiSaved_) &&
            !WifiCredentialStore::matches(wifiSaved_, configuredSsid, configuredPassword) &&
            !WifiCredentialStore::matches(wifiSaved_, kWifiSsid, kWifiPassword))
        {
          wifiSsid_ = wifiSaved_.ssid;
          wifiPassword_ = wifiSaved_.password;
          label = "flash";
        }
        else wifiSource_ = WifiSource::Exhausted;
        break;
      default:
        break;
    }
  }
  if (wifiSsid_ == nullptr)
  {
    APP_LOG_EVENT_WARN("wifi_offline reason=credentials_exhausted lora=active retry_ms=%lu",
        static_cast<unsigned long>(kWifiRetryCycleMs));
    wifiEnter(WifiState::RetryCycle, now);
    return;
  }
  APP_LOG_EVENT("wifi_join_started source=%s lora=active", label);
  (void)label;
  wifiLegacyJoin_ = false;
  wifiSendJoin(now);
}

void EspAtMqttClient::wifiSendJoin(uint32_t now)
{
  // ESP-AT quoted parameters: '"', '\\' and ',' escaped; CR/LF refused.
  char atSsid[2U * WifiCredentialStore::kSsidMaxLength + 1U];
  char atPassword[2U * WifiCredentialStore::kPasswordMaxLength + 1U];
  if (std::strlen(wifiSsid_) > WifiCredentialStore::kSsidMaxLength ||
      !escapeAtString(wifiSsid_, atSsid, sizeof(atSsid)))
  {
    wifiJoinFailed("invalid_ssid", now, false);
    return;
  }
  if (std::strlen(wifiPassword_) > WifiCredentialStore::kPasswordMaxLength ||
      !escapeAtString(wifiPassword_, atPassword, sizeof(atPassword)))
  {
    wifiJoinFailed("invalid_password", now, false);
    return;
  }
  char command[224];
  const int written = std::snprintf(command, sizeof(command), "%s\"%s\",\"%s\"",
      wifiLegacyJoin_ ? "AT+CWJAP=" : "AT+CWJAP_CUR=", atSsid, atPassword);
  if (written <= 0 || static_cast<size_t>(written) >= sizeof(command))
  {
    wifiJoinFailed("invalid_password", now, false);
    return;
  }
  wifiJoinErrorCode_ = false;
  (void)takeWifiDisconnect();
  wifiSend(command, WifiState::Joining, now);
}

void EspAtMqttClient::wifiJoinFailed(const char *reason, uint32_t now, bool reset)
{
  APP_LOG_EVENT_WARN("wifi_join_failed reason=%s lora=active", reason);
  (void)reason;
  wifiSource_ = static_cast<WifiSource>(static_cast<uint8_t>(wifiSource_) + 1U);
  if (++wifiFailures_ >= AppConfig::kNetworkRetriesPerStage)
  {
    wifiFailures_ = 0U;
    reset = true; // modem only: the gateway never resets the STM32 for Wi-Fi
  }
  wifiEnter(reset ? WifiState::RetryReset : WifiState::NextNetwork, now);
}

bool EspAtMqttClient::pollWifi()
{
  if (wifiState_ == WifiState::Idle) return false;
  const uint32_t now = Platform::millis();
  const uint32_t elapsed = now - wifiStarted_;
  pollSerial();

  if (wifiState_ == WifiState::Online)
  {
    if (takeWifiDisconnect())
    {
      APP_LOG_EVENT_WARN("wifi_offline reason=disconnected lora=active");
      modemInitialized_ = false;
      wifiSource_ = WifiSource::Commissioned;
      wifiEnter(WifiState::NextNetwork, now);
    }
    return wifiOnline();
  }

  const WifiReply reply = takeWifiReply();
  switch (wifiState_)
  {
    case WifiState::Reset:
      if (elapsed >= AppConfig::kEspResetPulseMs)
      {
        Platform::gpioWrite(AppConfig::kEspResetPin, GPIO_PIN_SET);
        wifiEnter(WifiState::Boot, now);
      }
      break;
    case WifiState::Boot:
      if (elapsed >= AppConfig::kEspBootDelayMs)
      {
        SerialAt.clearRx(); // boot ROM output
        resetParser();
        wifiSend("ATE0", WifiState::Echo, now);
      }
      break;
    case WifiState::Echo:
    case WifiState::Station:
    case WifiState::Mux:
      if (reply == WifiReply::Ok)
      {
        if (wifiState_ == WifiState::Echo) wifiSend("AT+CWMODE_CUR=1", WifiState::Station, now);
        else if (wifiState_ == WifiState::Station) wifiSend("AT+CIPMUX=0", WifiState::Mux, now);
        else wifiStartCandidate(now);
      }
      else if (wifiState_ == WifiState::Station && reply == WifiReply::Error && !wifiLegacyMode_)
      {
        wifiLegacyMode_ = true; // ESP8266 Non-OS AT 1.x has no _CUR forms
        wifiSend("AT+CWMODE=1", WifiState::Station, now);
      }
      else if (reply != WifiReply::Waiting || elapsed >= kWifiAtTimeoutMs)
      {
        APP_LOG_EVENT_WARN("wifi_offline reason=modem_setup lora=active");
        wifiEnter(WifiState::RetryReset, now);
      }
      break;
    case WifiState::Joining:
      if (reply == WifiReply::Ok)
      {
        if (takeWifiDisconnect()) wifiJoinFailed("disconnected", now, false);
        else
        {
          APP_LOG_EVENT("wifi_online lora=active");
          wifiFailures_ = 0U;
          modemInitialized_ = true;
          networkEverJoined_ = true;
          wifiEnter(WifiState::Online, now);
        }
      }
      else if (reply == WifiReply::Error && !wifiLegacyJoin_ && !wifiJoinErrorCode_)
      {
        wifiLegacyJoin_ = true;
        wifiSendJoin(now);
      }
      else if (reply != WifiReply::Waiting || elapsed >= kWifiJoinTimeoutMs)
      {
        const bool timeout = reply == WifiReply::Waiting;
        wifiJoinFailed(timeout ? "timeout" : "rejected", now, timeout || reply == WifiReply::Busy);
      }
      break;
    case WifiState::NextNetwork:
      if (elapsed >= kWifiRetrySpacingMs) wifiStartCandidate(now);
      break;
    case WifiState::RetryCycle:
      if (elapsed >= kWifiRetryCycleMs)
      {
        wifiSource_ = WifiSource::Commissioned;
        wifiStartCandidate(now);
      }
      break;
    case WifiState::RetryReset:
      if (elapsed >= kWifiRetrySpacingMs) wifiAssertReset(now);
      break;
    default:
      break;
  }
  return wifiOnline();
}
#endif

void EspAtMqttClient::closeTcp()
{
  (void)sendAt("AT+CIPCLOSE", "OK", 1500U);
  tcpConnected_ = false;
}

bool EspAtMqttClient::sendTcp(const uint8_t *data, size_t length)
{
  if (!tcpConnected_ || data == nullptr || length == 0U) return false;
  BusyScope busy(busy_);
  char command[32];
  std::snprintf(command, sizeof(command), "AT+CIPSEND=%u", static_cast<unsigned>(length));
  writeCommand(command);
  if (!waitFor(">", 3000U))
  {
    markDisconnected();
    return false;
  }
  if (SerialAt.write(data, length) != length || !waitFor("SEND OK", 5000U))
  {
    markDisconnected();
    return false;
  }
  lastTxMs_ = Platform::millis();
  return true;
}

bool EspAtMqttClient::sendConnect()
{
  uint8_t body[256]{};
  size_t bodyLength = 0U;
#if APP_GATEWAY_MQTT_TLS
  const char *const username = WIOT_MQTT_USERNAME;
  const char *const password = WIOT_MQTT_PASSWORD;
  const uint8_t flags = static_cast<uint8_t>(0x02U | (*username ? 0x80U : 0U) | (*password ? 0x40U : 0U));
#else
  const uint8_t flags = 0x02U; // clean session, no credentials (PubSubClient)
#endif
  const uint8_t protocolHeader[] = {0x00, 0x04, 'M', 'Q', 'T', 'T', 0x04, flags,
      static_cast<uint8_t>(AppConfig::kMqttKeepAliveSeconds >> 8U),
      static_cast<uint8_t>(AppConfig::kMqttKeepAliveSeconds)};
  if (!appendData(body, sizeof(body), bodyLength, protocolHeader, sizeof(protocolHeader)) ||
      !appendMqttString(body, sizeof(body), bodyLength, clientId_)) return false;
#if APP_GATEWAY_MQTT_TLS
  if ((*username && !appendMqttString(body, sizeof(body), bodyLength, username)) ||
      (*password && !appendMqttString(body, sizeof(body), bodyLength, password))) return false;
#endif
  uint8_t packet[270]{};
  size_t length = 0U;
  if (!buildPacket(0x10U, body, bodyLength, packet, sizeof(packet), length)) return false;
  mqttConnected_ = false;
  if (!sendTcp(packet, length)) return false;

  // CONNACK wait: part of the caller's MqttConnect watchdog window.
  const uint32_t start = Platform::millis();
  while (Platform::millis() - start < 5000U && !mqttConnected_ && tcpConnected_)
  {
    pollSerial();
    Platform::delayMs(1U);
  }
  return mqttConnected_;
}

bool EspAtMqttClient::sendSubscriptions()
{
  uint8_t body[320]{};
  size_t bodyLength = 0U;
  if (packetId_ == 0U) packetId_ = 1U;
  const uint16_t id = packetId_++;
  appendByte(body, sizeof(body), bodyLength, static_cast<uint8_t>(id >> 8U));
  appendByte(body, sizeof(body), bodyLength, static_cast<uint8_t>(id));
  // Gateway (Arduino): command wildcard, broadcast and server receipts, all at
  // QoS 1. The session is ready only after the SUBACK grants every topic.
  if (!appendMqttString(body, sizeof(body), bodyLength, commandTopic_) ||
      !appendByte(body, sizeof(body), bodyLength, subscribeQos_) ||
      !appendMqttString(body, sizeof(body), bodyLength, broadcastTopic_) ||
      !appendByte(body, sizeof(body), bodyLength, subscribeQos_)) return false;
  if (receiptTopic_ != nullptr &&
      (!appendMqttString(body, sizeof(body), bodyLength, receiptTopic_) ||
       !appendByte(body, sizeof(body), bodyLength, subscribeQos_))) return false;
  uint8_t packet[330]{};
  size_t length = 0U;
  subscriptionsReady_ = false;
  subscribePacketId_ = id;
  return buildPacket(0x82U, body, bodyLength, packet, sizeof(packet), length) &&
         sendTcp(packet, length);
}

#if APP_GATEWAY_MQTT_TLS
namespace
{
/** Arduino GatewayMqttTlsClient::isBrokerName(): a DNS name the certificate can
 *  match (letters required, so IP literals are refused), sent as a quoted AT
 *  parameter of at most 63 characters. */
bool isBrokerName(const char *host)
{
  if (host == nullptr || *host == '\0') return false;
  size_t length = 0U;
  bool hasLetter = false;
  for (const char *p = host; *p != '\0'; ++p)
  {
    const bool letter = (*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z');
    hasLetter |= letter;
    if (++length > 63U || !(letter || (*p >= '0' && *p <= '9') || *p == '-' || *p == '.')) return false;
  }
  return hasLetter;
}
}

bool EspAtMqttClient::prepareTls(const char *host)
{
  if (!isBrokerName(host) || AppConfig::kMqttPort == 0U)
  {
    APP_LOG_ERROR("Gateway MQTT/TLS requires a valid broker hostname and port");
    return false;
  }
  const char *const username = WIOT_MQTT_USERNAME;
  if (!*username && *WIOT_MQTT_PASSWORD)
  {
    APP_LOG_ERROR("Gateway MQTT requires a username when a password is configured");
    return false;
  }
  if (*username && std::strcmp(host, WIOT_MQTT_CREDENTIAL_HOST) != 0)
  {
    APP_LOG_ERROR("Gateway MQTT broker does not match the configured credential host");
    return false;
  }
#if defined(USE_SIM800) || APP_MQTT_TLS_ESP_LEGACY
  // These modems verify against a CA provisioned in the modem itself; it must
  // issue certificates only for the WIOT broker (no hostname check).
  if (!APP_MQTT_TLS_DEDICATED_CA_PROVISIONED)
  {
    APP_LOG_ERROR("Gateway MQTT/TLS requires the provisioned broker-only CA");
    return false;
  }
#endif
  bool trusted = false;
#if defined(USE_SIM800)
  // SIMCom option 0 controls ignoring invalid server certificates (0 = verify).
  trusted = sendAt("AT+SSLOPT=0,0", "OK", 1000U) && sendAt("AT+CIPSSL=1", "OK", 1000U);
#elif APP_MQTT_TLS_ESP_LEGACY
  // ESP8266 Non-OS AT 1.7.x: larger TLS buffer (as TinyGSM), then CA verification.
  (void)sendAt("AT+CIPSSLSIZE=4096", "OK", 1000U);
  trusted = sendAt("AT+CIPSSLCCONF=2", "OK", 1000U);
#else
  // ESP-AT with per-link CA, common name and SNI. The port uses one link
  // (CIPMUX=0), so the single-connection forms are used (Arduino: link 0).
  char command[96];
  trusted = sendAt("AT+CIPSSLCCONF=2,0,0", "OK", 1000U);
  std::snprintf(command, sizeof(command), "AT+CIPSSLCCN=\"%s\"", host);
  trusted = trusted && sendAt(command, "OK", 1000U);
  std::snprintf(command, sizeof(command), "AT+CIPSSLCSNI=\"%s\"", host);
  trusted = trusted && sendAt(command, "OK", 1000U);
#endif
  if (!trusted) APP_LOG_ERROR("Gateway MQTT/TLS trust setup failed");
  return trusted;
}
#endif

bool EspAtMqttClient::openTcpAndMqtt()
{
  // Arduino: serviceHardwareWatchdog(MqttConnect); mqtt.connect(); refresh.
  // TCP open + CONNECT + CONNACK share one IWDG window, as PubSubClient over
  // TinyGSM does; subscriptions follow with a refresh after each.
  serviceHardwareWatchdog(WatchdogStage::MqttConnect);
  resetParser();
  closeTcp(); // a link left open by an earlier error must not be reused
  const char *const broker = WIOT_ACTIVE_VALUE(kMqttServer, broker);
#if APP_GATEWAY_MQTT_TLS
  if (!prepareTls(broker))
  {
    APP_LOG_EVENT_WARN("Gateway MQTT/TLS connection failed, mqtt_state=%d", -2);
    state_ = -2; // PubSubClient MQTT_CONNECT_FAILED
    serviceHardwareWatchdog();
    return false;
  }
#if defined(USE_SIM800)
  const char *const transport = "TCP"; // SIM800: AT+CIPSSL=1 makes this link TLS
#else
  const char *const transport = "SSL";
#endif
#else
  const char *const transport = "TCP";
#endif
  char command[128];
  std::snprintf(command, sizeof(command), "AT+CIPSTART=\"%s\",\"%s\",%u",
                transport, broker, static_cast<unsigned>(AppConfig::kMqttPort));
  writeCommand(command);
#if defined(USE_SIM800)
  const bool tcpOpened = waitForLine("CONNECT OK", 30000U);
#elif APP_GATEWAY_MQTT_TLS
  const bool tcpOpened = waitForLine("CONNECT", 12000U); // Arduino: 12 s TLS connect
#else
  const bool tcpOpened = waitForLine("CONNECT", 10000U);
#endif
  if (!tcpOpened)
  {
    state_ = -2; // PubSubClient MQTT_CONNECT_FAILED
    serviceHardwareWatchdog();
    return false;
  }
  tcpConnected_ = true;
  state_ = -4; // CONNACK pending; the CONNACK handler stores its return code
  const bool connected = sendConnect();
  serviceHardwareWatchdog();
  if (!connected)
  {
    markDisconnected();
    return false;
  }
  const bool subscribed = sendSubscriptions();
  serviceHardwareWatchdog();
  if (!subscribed)
  {
    APP_LOG_ERROR("ERROR: command SUBSCRIBE send failed; reconnecting next pass");
    markDisconnected();
    state_ = -1; // Arduino mqtt.disconnect()
    return false;
  }
  pingOutstanding_ = false;
  if (AppConfig::kEnableVerboseMqttLogs)
  {
    APP_DEBUG_PRINTLN("CONNECTED");
    APP_DEBUG_PRINT("Command subscription sent: ");
    APP_DEBUG_PRINTLN(commandTopic_);
    APP_DEBUG_PRINT("Command subscription sent: ");
    APP_DEBUG_PRINTLN(broadcastTopic_);
    if (receiptTopic_ != nullptr)
    {
      APP_DEBUG_PRINT("Receipt subscription sent: ");
      APP_DEBUG_PRINTLN(receiptTopic_);
    }
  }
  return true;
}

bool EspAtMqttClient::ensureConnected()
{
  if (recoveryPending_)
  {
    // Arduino gateway: after a receive fault the modem is reset first, and
    // TCP/MQTT/subscriptions follow on a later pass.
    if (Platform::millis() - lastReconnectAttemptMs_ < AppConfig::kMqttReconnectIntervalMs) return false;
    recoveryPending_ = false;
    APP_LOG_EVENT("mqtt_recovery modem_reset_begin");
    serviceHardwareWatchdog(WatchdogStage::ModemInitialization);
#if WIOT_GATEWAY_COOPERATIVE_WIFI
    startWifiJoin(); // Arduino: gatewayWifi.begin(), the join follows from the loop
#else
    hardwareResetModem();
#endif
    serviceHardwareWatchdog();
    lastReconnectAttemptMs_ = Platform::millis();
    return false;
  }
#if WIOT_GATEWAY_COOPERATIVE_WIFI
  const bool wasOnline = wifiOnline();
  if (!pollWifi())
  {
    // Arduino: stop TCP and MQTT; a booting, searching or offline ESP never
    // starts TCP/MQTT.
    if (tcpConnected_ || mqttConnected_) markDisconnected();
    return false;
  }
  if (!wasOnline) lastReconnectAttemptMs_ = Platform::millis() - AppConfig::kMqttReconnectIntervalMs;
#endif
  serviceHardwareWatchdog(WatchdogStage::MqttStatus);
  service();
  if (mqttConnected_) return true;
  const uint32_t now = Platform::millis();
  if (now - lastReconnectAttemptMs_ < AppConfig::kMqttReconnectIntervalMs) return false;
  lastReconnectAttemptMs_ = now;
#if !WIOT_GATEWAY_COOPERATIVE_WIFI
  bool linkUp = modemInitialized_;
#if defined(USE_SIM800)
  // Arduino ensureMqttConnection(): before every MQTT reconnect attempt a
  // SIM800 node checks registration and GPRS, and rejoins if either is down.
  if (linkUp) linkUp = simDataLinkUp();
#endif
  if (!linkUp)
  {
    // After a first successful join this is a lost data link (Arduino:
    // reconnect the transport before MQTT).
    const bool reconnecting = networkEverJoined_;
    if (reconnecting && AppConfig::kEnableVerboseMqttLogs)
    {
      APP_DEBUG_PRINTLN("\n Network link is down - reconnecting transport first");
    }
    if (!joinNetwork())
    {
      if (reconnecting) APP_LOG_ERROR("Network reconnection failed");
      lastReconnectAttemptMs_ = Platform::millis();
      return false;
    }
  }
#endif
  if (AppConfig::kEnableVerboseMqttLogs)
  {
    APP_DEBUG_PRINTLN("\n MQTT CONNECTION LOST - Attempting Reconnection");
    APP_DEBUG_PRINT("MQTT State: ");
    APP_DEBUG_PRINTLN(state_);
    logMqttStateDetails(state_);
    APP_DEBUG_PRINT("Connecting to MQTT... ");
  }
  if (!openTcpAndMqtt())
  {
    if (AppConfig::kEnableVerboseMqttLogs)
    {
      APP_DEBUG_PRINT(" FAILED, mqtt state=");
      logMqttStateDetails(state_);
      APP_DEBUG_PRINTLN(" retry scheduled");
    }
#if !defined(USE_SIM800) && !WIOT_GATEWAY_COOPERATIVE_WIFI
    // ESP8266 sensor node only (Arduino): broker failures retry every 3 s, and
    // the third consecutive one rejoins the Wi-Fi network at once
    // (connectNetwork()). SIM800 instead checks its data link before every
    // attempt (above); the ESP8266 gateway keeps its cooperative Wi-Fi link.
    if (++tcpFailures_ >= TcpFailuresBeforeRejoin)
    {
      tcpFailures_ = 0U;
      APP_LOG_ERROR("MQTT failed repeatedly - refreshing ESP8266 WiFi link");
      modemInitialized_ = false;
      (void)joinNetwork();
      serviceHardwareWatchdog();
    }
#endif
    lastReconnectAttemptMs_ = Platform::millis();
    return false;
  }
  tcpFailures_ = 0U;
  return true;
}

int EspAtMqttClient::inboundPending() const { return SerialAt.available(); }

void EspAtMqttClient::disconnect()
{
  if (mqttConnected_)
  {
    const uint8_t packet[] = {0xE0U, 0x00U}; // DISCONNECT
    (void)sendTcp(packet, sizeof(packet));
  }
  if (tcpConnected_) closeTcp();
  markDisconnected();
  state_ = -1; // PubSubClient MQTT_DISCONNECTED
}

bool EspAtMqttClient::enterModemDeepSleep()
{
#if defined(USE_SIM800)
  return false; // PWRKEY is not routed to the STM32 on this PCB
#else
  disconnect();
  // ESP-AT stays asleep until the PB8 reset pulse of the next begin().
  if (!sendAt("AT+GSLP=0", "OK", 2000U)) return false;
  SerialAt.flush();
  SerialAt.end();
  modemInitialized_ = false;
  return true;
#endif
}

void EspAtMqttClient::resetParser()
{
  mqttRxLength_ = 0U;
  ipExpectedLength_ = 0U;
  ipPayloadLength_ = 0U;
  ipHeaderCandidate_ = false;
  ipHeaderLength_ = 0U;
  pingOutstanding_ = false;
}

void EspAtMqttClient::markDisconnected()
{
  if (mqttConnected_) state_ = -3; // PubSubClient MQTT_CONNECTION_LOST
  tcpConnected_ = false;
  mqttConnected_ = false;
  subscriptionsReady_ = false;
  pingOutstanding_ = false;
  mqttRxLength_ = 0U;
  pendingAckCount_ = 0U; // PUBACKs belong to the closed session
}

void EspAtMqttClient::scheduleRecovery(const char *fault)
{
  if (recoveryPending_) return;
  APP_LOG_ERROR("mqtt_receive_fault reason=%s staged_bytes=%lu action=modem_recovery",
      fault, static_cast<unsigned long>(mqttRxLength_));
  (void)fault;
  markDisconnected();
  recoveryPending_ = true;
  lastReconnectAttemptMs_ = Platform::millis();
}

void EspAtMqttClient::sendPendingAcks()
{
  // PUBACKs are sent only from service(), never from inside packet parsing:
  // parsing also runs inside AT waits (waitFor), where a write would interleave.
  while (pendingAckCount_ > 0U && mqttConnected_ && !busy_ && !receiveOnly_)
  {
    const uint16_t id = pendingAcks_[0];
    const uint8_t puback[] = {0x40U, 0x02U, static_cast<uint8_t>(id >> 8U), static_cast<uint8_t>(id)};
    if (!sendTcp(puback, sizeof(puback)))
    {
      scheduleRecovery("mqtt_control_write");
      return;
    }
    --pendingAckCount_;
    std::memmove(pendingAcks_, pendingAcks_ + 1, pendingAckCount_ * sizeof(pendingAcks_[0]));
  }
}

void EspAtMqttClient::serviceReceiveOnly()
{
  if (busy_ || recoveryPending_ || !tcpConnected_) return;
  receiveOnly_ = true;
  pollSerial();
  receiveOnly_ = false;
}

void EspAtMqttClient::consumeMqttBytes(const uint8_t *data, size_t length)
{
  if (mqttRxLength_ + length > sizeof(mqttRx_))
  {
    mqttRxLength_ = 0U;
    markDisconnected();
    return;
  }
  std::memcpy(mqttRx_ + mqttRxLength_, data, length);
  mqttRxLength_ += length;
  parseMqttPackets();
}

void EspAtMqttClient::parseMqttPackets()
{
  while (mqttRxLength_ >= 2U)
  {
    size_t multiplier = 1U;
    size_t remaining = 0U;
    size_t index = 1U;
    uint8_t encoded;
    do
    {
      if (index >= mqttRxLength_ || index > 4U) return;
      encoded = mqttRx_[index++];
      remaining += (encoded & 0x7FU) * multiplier;
      multiplier *= 128U;
    } while ((encoded & 0x80U) != 0U);
    const size_t packetLength = index + remaining;
    if (packetLength > sizeof(mqttRx_))
    {
      mqttRxLength_ = 0U;
      markDisconnected();
      return;
    }
    if (packetLength > mqttRxLength_) return;
    handleMqttPacket(mqttRx_, packetLength);
    // The handler can close the session (SUBACK refusal, PUBACK backlog, bad
    // PUBLISH header); markDisconnected() has then discarded the buffer.
    if (mqttRxLength_ < packetLength) return;
    std::memmove(mqttRx_, mqttRx_ + packetLength, mqttRxLength_ - packetLength);
    mqttRxLength_ -= packetLength;
  }
}

void EspAtMqttClient::handleMqttPacket(const uint8_t *packet, size_t length)
{
  size_t index = 1U;
  while (index < length && (packet[index++] & 0x80U) != 0U) {}
  const uint8_t packetType = packet[0] >> 4U;
  if (packetType == 2U) // CONNACK
  {
    if (index + 2U <= length)
    {
      state_ = packet[index + 1U]; // 0 accepted, 1..5 refused (PubSubClient state)
      if (packet[index + 1U] == 0U) mqttConnected_ = true;
    }
    return;
  }
  if (packetType == 13U) // PINGRESP
  {
    pingOutstanding_ = false;
    return;
  }
  if (packetType == 9U) // SUBACK
  {
    // Arduino gateway (GatewayMqttReceive): the matching packet ID and every
    // topic granted at the requested QoS, or the session is not usable.
    const size_t topics = receiptTopic_ != nullptr ? 3U : 2U;
    bool granted = index + 2U + topics == length &&
        ((static_cast<uint16_t>(packet[index]) << 8U) | packet[index + 1U]) == subscribePacketId_;
    for (size_t topic = 0U; granted && topic < topics; ++topic)
      granted = packet[index + 2U + topic] == subscribeQos_;
    if (!granted)
    {
      if (subscribeQos_ > 0U) scheduleRecovery("mqtt_suback_qos");
      return;
    }
    if (!subscriptionsReady_)
    {
      subscriptionsReady_ = true;
      ++connectionGeneration_;
      if (subscribeQos_ > 0U) APP_LOG_EVENT("mqtt_subscriptions_ready qos=1");
    }
    return;
  }
  if (packetType != 3U || index + 2U > length) return;

  const uint8_t qos = (packet[0] >> 1U) & 0x03U;
  const bool retained = (packet[0] & 0x01U) != 0U;
  if (subscribeQos_ > 0U && qos > 1U)
  {
    scheduleRecovery("mqtt_publish_header");
    return;
  }
  const size_t topicLength = static_cast<size_t>(packet[index] << 8U) | packet[index + 1U];
  index += 2U;
  if (topicLength == 0U || topicLength >= 96U || index + topicLength > length) return;
  char topic[96];
  std::memcpy(topic, packet + index, topicLength);
  topic[topicLength] = '\0';
  index += topicLength;
  uint16_t messageId = 0U;
  if (qos > 0U)
  {
    if (index + 2U > length) return;
    messageId = static_cast<uint16_t>((packet[index] << 8U) | packet[index + 1U]);
    index += 2U;
  }
  // Gateway (Arduino): retained operator commands/receipts cannot affect a new session.
  if (subscribeQos_ > 0U && retained) return;
  if (callback_ != nullptr) callback_(topic, packet + index, length - index);
  if (qos == 1U)
  {
    if (pendingAckCount_ >= PendingAckCapacity)
    {
      scheduleRecovery("mqtt_puback_backlog");
      return;
    }
    pendingAcks_[pendingAckCount_++] = messageId;
  }
}

void EspAtMqttClient::service()
{
  pollSerial();
  if (!mqttConnected_) return;
  sendPendingAcks();
  if (!mqttConnected_) return;
  const uint32_t now = Platform::millis();
  const uint32_t keepAliveMs = static_cast<uint32_t>(AppConfig::kMqttKeepAliveSeconds) * 1000UL;
  if (pingOutstanding_ && now - pingSentMs_ >= keepAliveMs)
  {
    // No PINGRESP within one keepalive: the session is dead (half-open TCP).
    APP_DEBUG_PRINTLN("MQTT PINGRESP timeout; reconnecting");
    markDisconnected();
    return;
  }
  // MQTT 3.1.1 keepalive counts packets the CLIENT sends; inbound traffic
  // does not keep the session alive at the broker.
  if (!pingOutstanding_ && now - lastTxMs_ >= keepAliveMs / 2U)
  {
    const uint8_t ping[] = {0xC0U, 0x00U};
    // Marked before the write: a fast broker's PINGRESP can arrive (and be
    // parsed) while sendTcp() still waits for the modem's SEND OK.
    pingOutstanding_ = true;
    pingSentMs_ = now;
    if (!sendTcp(ping, sizeof(ping)))
    {
      pingOutstanding_ = false;
      APP_LOG_ERROR("[MQTT] Keepalive/socket send failed; closing connection");
    }
  }
}

bool EspAtMqttClient::publish(const char *topic, const uint8_t *payload, size_t length)
{
  if (!mqttConnected_ || topic == nullptr || payload == nullptr) return false;
  uint8_t body[PublishCapacity]{};
  size_t bodyLength = 0U;
  if (!appendMqttString(body, sizeof(body), bodyLength, topic) ||
      !appendData(body, sizeof(body), bodyLength, payload, length)) return false;
  uint8_t packet[PublishCapacity + 8U]{};
  size_t packetLength = 0U;
  return buildPacket(0x30U, body, bodyLength, packet, sizeof(packet), packetLength) &&
         sendTcp(packet, packetLength);
}

#endif
