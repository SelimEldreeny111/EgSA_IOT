#ifndef WIOT_ESP_AT_MQTT_CLIENT_HPP
#define WIOT_ESP_AT_MQTT_CLIENT_HPP

#include "comm/NetworkRetryPolicy.hpp"
#include "comm/WifiCredentialStore.hpp"
#include "config/AppConfig.hpp"

#include <cstddef>
#include <cstdint>

// ESP8266 LoRa gateway: Wi-Fi association runs as a cooperative state machine
// (Arduino GatewayWifiLink), so LoRa keeps being served while the modem boots
// and joins. Sensor nodes and the SIM800 gateway keep the blocking join.
#if APP_ROLE == APP_ROLE_LORA_GATEWAY && defined(USE_ESP8266)
#define WIOT_GATEWAY_COOPERATIVE_WIFI 1
#else
#define WIOT_GATEWAY_COOPERATIVE_WIFI 0
#endif

/**
 * Minimal MQTT 3.1.1 client (QoS 0, clean session, no credentials - the same
 * session parameters as the Arduino's PubSubClient) over one AT-modem TCP
 * connection on USART6. The modem dialect is chosen at build time with the
 * Arduino macros: USE_ESP8266 (ESP-AT) or USE_SIM800 (SIM800L GPRS with
 * AT+CIPHEAD=1, so received data arrives as "+IPD,<len>:" exactly like ESP-AT).
 *
 * Network join and recovery follow the Arduino connectNetwork() and
 * NetworkRetryPolicy: ESP8266 tries the configured Wi-Fi, then the fallback
 * stored in the EEPROM image (0..111), then (once per boot) credentials typed
 * on the debug console; SIM800 waits for registration, then attaches GPRS.
 * Every failed physical attempt counts; at APP_NETWORK_RETRIES_PER_STAGE the
 * modem is hardware-reset, at twice that the modem and the STM32 are reset.
 *
 * The ESP8266 LoRa gateway instead joins cooperatively, as the Arduino gateway:
 * serial-configured, firmware, then saved Wi-Fi, each step one short slice of
 * the loop; failures reset only the modem, never the STM32.
 */
class EspAtMqttClient
{
public:
  using MessageCallback = void (*)(const char *topic, const uint8_t *payload, size_t length);

  EspAtMqttClient();
  /** Hardware-reset the modem and remember the MQTT identity and the command topics.
   *  Gateway (Arduino): @p receiptTopic adds the server-receipt subscription and
   *  @p subscribeQos 1 makes every subscription QoS 1, verified by its SUBACK. */
  void begin(MessageCallback callback, const char *clientId, const char *commandTopic,
             const char *broadcastTopic, const char *receiptTopic = nullptr,
             uint8_t subscribeQos = 0U);
  bool ensureConnected();
  bool connected() const { return mqttConnected_; }
  /** CONNACK accepted and every subscription granted at the requested QoS. */
  bool ready() const { return mqttConnected_ && subscriptionsReady_; }
  /** Incremented each time the session becomes ready (Arduino g_connectionGeneration). */
  uint32_t connectionGeneration() const { return connectionGeneration_; }
  /** True while an AT/TCP operation owns the modem UART (Arduino g_modemOperationActive). */
  bool busy() const { return busy_; }
  /** Gateway radio windows (Arduino receive-only intake): deliver received PUBLISH
   *  callbacks, but defer PUBACKs and every other write to the next service(). */
  void serviceReceiveOnly();
  /** Close the session and reset the modem on the next reconnect (gateway faults). */
  void requestRecovery(const char *fault) { scheduleRecovery(fault); }
  /** PubSubClient-style state for the Arduino log lines: -4 CONNACK timeout,
   *  -3 connection lost, -2 TCP connect failed, -1 disconnected, 0 connected,
   *  1..5 CONNACK refusal code. */
  int state() const { return state_; }
  /** Read modem output, deliver PUBLISH callbacks, send keepalive PINGREQ. */
  void service();
  /** Bytes waiting on the modem UART (Arduino gsmClient.available()). */
  int inboundPending() const;
  bool publish(const char *topic, const uint8_t *payload, size_t length);
  /** MQTT DISCONNECT, then close the TCP link. */
  void disconnect();
  /** ESP8266 only: AT+GSLP=0 and stop the UART (woken by the next begin/reset). */
  bool enterModemDeepSleep();
  /** Hardware reset of the selected modem (ESP_RST/ESP_EN or SIM RST). */
  void hardwareResetModem();
  /** ESP8266 gateway: the access point is joined (Arduino gatewayWifiConnected()). */
  bool wifiOnline() const;

private:
  static constexpr size_t AtWindowCapacity = 192U;
  static constexpr size_t IpPayloadCapacity = 1024U;
  static constexpr size_t MqttRxCapacity = 1280U;
  static constexpr size_t PublishCapacity = 736U; // topic + 640 B payload + header
  static constexpr uint8_t TcpFailuresBeforeRejoin = 3U; // Arduino: 3 MQTT failures refresh the link

  bool initializeModem();
  bool joinNetwork();
  bool joinWifi(const char *source, const char *ssid, const char *password);
  bool joinGsm();
  bool simDataLinkUp(); // SIM800 builds only
  bool recordNetworkFailure();
  bool recordNetworkSuccess();
  bool openTcpAndMqtt();
  /** Gateway TLS (Arduino GatewayMqttTlsClient): validate the broker name and
   *  credentials, then make the modem verify the broker certificate. */
  bool prepareTls(const char *host);
  void closeTcp();
  bool sendAt(const char *command, const char *success, uint32_t timeoutMs);
  bool waitFor(const char *success, uint32_t timeoutMs, const char *alternative = nullptr);
  bool waitForLine(const char *line, uint32_t timeoutMs);
  void writeCommand(const char *command);
  bool sendTcp(const uint8_t *data, size_t length);
  bool sendConnect();
  bool sendSubscriptions();
  void pollSerial();
  void consumeSerialByte(uint8_t value);
  void appendAtText(uint8_t value);
  bool atWindowContains(const char *token) const;
  void clearAtWindow();
  void consumeMqttBytes(const uint8_t *data, size_t length);
  void parseMqttPackets();
  void handleMqttPacket(const uint8_t *packet, size_t length);
  void markDisconnected();
  void resetParser();
  void printEspFirmwareVersion();
  /** Gateway: a receive/protocol fault closes the session and resets the modem
   *  on the next reconnect attempt (Arduino scheduleGatewayMqttRecovery()). */
  void scheduleRecovery(const char *fault);
  void sendPendingAcks();
  /** True when the AT window holds @p line as a whole reply line (or a line
   *  starting with it when @p prefix), so echoed parameters never match. */
  bool atWindowHasLine(const char *line, bool prefix = false) const;

#if WIOT_GATEWAY_COOPERATIVE_WIFI
  /* Arduino GatewayWifiLink, one link (CIPMUX=0) as the rest of this client. */
  enum class WifiState : uint8_t { Idle, Reset, Boot, Echo, Station, Mux, Joining,
                                   NextNetwork, RetryCycle, RetryReset, Online };
  enum class WifiSource : uint8_t { Commissioned, Firmware, Saved, Exhausted };
  enum class WifiReply : uint8_t { Waiting, Ok, Error, Fail, Busy };
  /** Start a modem hardware reset and return at once (Arduino begin()). */
  void startWifiJoin();
  /** Advance one slice of association work; true once the AP is joined. */
  bool pollWifi();
  void wifiEnter(WifiState state, uint32_t now);
  void wifiAssertReset(uint32_t now);
  void wifiSend(const char *command, WifiState state, uint32_t now);
  WifiReply takeWifiReply();
  void wifiStartCandidate(uint32_t now);
  void wifiSendJoin(uint32_t now);
  void wifiJoinFailed(const char *reason, uint32_t now, bool reset);
  bool takeWifiDisconnect();

  WifiState wifiState_ = WifiState::Idle;
  WifiSource wifiSource_ = WifiSource::Commissioned;
  uint32_t wifiStarted_ = 0U;
  uint8_t wifiFailures_ = 0U;
  bool wifiLegacyMode_ = false;  // CWMODE_CUR refused: Non-OS AT 1.x
  bool wifiLegacyJoin_ = false;  // CWJAP_CUR refused: plain CWJAP
  bool wifiJoinErrorCode_ = false;
  const char *wifiSsid_ = nullptr;
  const char *wifiPassword_ = nullptr;
  WifiCredentialStore::Credentials wifiSaved_{};
#endif
  bool wifiDisconnectSeen_ = false; // a complete "WIFI DISCONNECT" line arrived
  size_t atLineStart_ = 0U;         // start of the current line in atWindow_

  static constexpr size_t PendingAckCapacity = 8U;
  MessageCallback callback_;
  const char *clientId_;
  const char *commandTopic_;
  const char *broadcastTopic_;
  const char *receiptTopic_;
  uint8_t subscribeQos_;
  bool subscriptionsReady_;
  bool recoveryPending_;
  bool receiveOnly_;
  bool busy_;
  uint16_t subscribePacketId_;
  uint32_t connectionGeneration_;
  uint16_t pendingAcks_[PendingAckCapacity];
  size_t pendingAckCount_;
  bool modemInitialized_;
  bool tcpConnected_;
  bool mqttConnected_;
  bool pingOutstanding_;
  bool provisioningPromptUsed_;
  uint32_t lastReconnectAttemptMs_;
  uint32_t lastTxMs_;
  uint32_t pingSentMs_;
  uint16_t packetId_;
  uint8_t tcpFailures_;
  NetworkRetryPolicy retryPolicy_;
  int state_;
  bool networkEverJoined_;

  char atWindow_[AtWindowCapacity];
  size_t atWindowLength_;
  char ipHeader_[24];
  size_t ipHeaderLength_;
  bool ipHeaderCandidate_;
  size_t ipExpectedLength_;
  size_t ipPayloadLength_;
  uint8_t ipPayload_[IpPayloadCapacity];
  uint8_t mqttRx_[MqttRxCapacity];
  size_t mqttRxLength_;
};

extern EspAtMqttClient MqttClient;

#endif
