/**
 * @file GatewayMqtt.cpp
 * @brief Port of the gateway part of the Arduino src/comm/MQTT.cpp (command
 *        intake, delivery events, server receipts) on the port's EspAtMqttClient.
 */
#define APP_LOG_MODULE "MQTT"
#include "platform/DebugLog.hpp"
#include "comm/GatewayMqtt.hpp"

#if APP_ROLE == APP_ROLE_LORA_GATEWAY
#include "comm/CommandHandler.hpp" // CMD_* identifiers
#include "comm/EspAtMqttClient.hpp"
#include "comm/MqttTopicRouting.hpp"
#include "comm/PacketCodec.hpp"
#include "config/RuntimeConfig.hpp"
#include "platform/Stm32Platform.hpp"
#include "platform/Watchdog.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace
{
template <class T, size_t Count>
struct Fifo
{
  static constexpr size_t kCapacity = Count;
  T entries[Count];
  size_t head = 0, count = 0;
  T *front() { return count ? &entries[head] : nullptr; }
  T *reserve() { return count < Count ? &entries[(head + count) % Count] : nullptr; }
  void push() { ++count; }
  void pop() { head = (head + 1) % Count; --count; }
};
Fifo<GatewayCommand, 8> g_gatewayCommands{};
Fifo<Gateway_Delivery, 16> g_gatewayEvents{};
Fifo<Gateway_Delivery, 12> g_gatewayReceipts{};
struct SeenCommand { uint64_t fingerprint; uint32_t receivedMs; };
SeenCommand g_seenCommands[16] = {};
unsigned g_seenNext = 0;
constexpr uint32_t kDuplicateWindowMs = 120000U; // Arduino: a repeated wire command within 2 min is dropped
char g_clientId[128] = {};
char g_receiptTopic[160] = {};

void queueGatewayEvent(Gateway_Delivery proof, GatewayDeliveryPhase phase)
{
  Gateway_Delivery *entry = g_gatewayEvents.reserve();
  if (!entry)
  {
    APP_LOG_EVENT_WARN("gateway_event_queue_full request=%lu phase=%u",
        static_cast<unsigned long>(proof.request_id), static_cast<unsigned>(phase));
    return;
  }
  proof.phase = phase;
  *entry = proof;
  g_gatewayEvents.push();
}

bool parseServerReceiptTopic(const char *topic, uint16_t &node)
{
  const char *prefix = WIOT_ACTIVE_TOPIC(kMqttCompanyTopicPrefix, prefix);
  const size_t length = std::strlen(prefix);
  if (std::strncmp(topic, prefix, length) || topic[length] != '/') return false;
  const char *number = topic + length + 1U;
  if (*number < '1' || *number > '9') return false;
  char *end = nullptr;
  const unsigned long id = std::strtoul(number, &end, 10);
  if (id > UINT16_MAX || std::strcmp(end, "/receipt")) return false;
  node = static_cast<uint16_t>(id);
  return true;
}

/** Gateway part of the Arduino mqttCallback(): receipts, then commands. */
void mqttCallback(const char *topic, const uint8_t *payload, size_t length)
{
  if (AppConfig::kEnableVerboseMqttLogs)
  {
    APP_DEBUG_PRINTLN("\n=========== MQTT CALLBACK ===========");
    APP_DEBUG_PRINT("Topic: ");
    APP_DEBUG_PRINTLN(topic);
    APP_DEBUG_PRINT("Payload length: ");
    APP_DEBUG_PRINTLN(static_cast<unsigned long>(length));
  }

  uint16_t topicNodeId = 0;
  if (parseServerReceiptTopic(topic, topicNodeId))
  {
    Gateway_Delivery proof = Gateway_Delivery_init_zero;
    auto *entry = g_gatewayReceipts.reserve();
    if (entry && decodeEncryptedGatewayDelivery(payload, length, proof) &&
        proof.phase == ServerPersisted && proof.node_id == topicNodeId)
    {
      *entry = proof;
      g_gatewayReceipts.push();
    }
    return;
  }
  bool isBroadcastTopic = false;
  const bool isNodeTopic = MqttTopicRouting::parseCommand(
      topic, WIOT_ACTIVE_TOPIC(kMqttCompanyTopicPrefix, prefix), topicNodeId, isBroadcastTopic);
  if (AppConfig::kEnableVerboseMqttLogs)
  {
    APP_DEBUG_PRINT("Is Node Topic      : ");
    APP_DEBUG_PRINTLN(static_cast<unsigned>(isNodeTopic));
    APP_DEBUG_PRINT("Is Broadcast Topic : ");
    APP_DEBUG_PRINTLN(static_cast<unsigned>(isBroadcastTopic));
  }
  if (!isNodeTopic && !isBroadcastTopic)
  {
    APP_DEBUG_PRINTLN(" Unknown topic - ignoring");
    return;
  }

  Gateway_Delivery proof = Gateway_Delivery_init_zero;
  proof.node_id = topicNodeId;
  proof.fingerprint = frameFingerprint(payload, length);
  proof.wire_bytes = length;
#if APP_ENABLE_DEBUG
  APP_LOG_EVENT("command_wire_rx topic=%s bytes=%u fingerprint=%s",
      topic, static_cast<unsigned>(length), WiotDebug::Decimal64(proof.fingerprint).text);
#endif
  CMD_Message cmd = CMD_Message_init_zero;
  if (!decodeEncryptedCommandPayload(payload, length, cmd))
  {
    APP_LOG_ERROR("command_decode_failed transport=MQTT bytes=%u", static_cast<unsigned>(length));
    queueGatewayEvent(proof, GatewayDecodeFailed);
    return;
  }
  APP_LOG_COMMAND_RX("MQTT", cmd, isBroadcastTopic);

  proof.request_id = cmd.request_id;
  if (!isBroadcastTopic && cmd.node_id != topicNodeId)
  {
    APP_LOG_EVENT_WARN("command_rejected request=%lu reason=topic_payload_mismatch",
        static_cast<unsigned long>(cmd.request_id));
    queueGatewayEvent(proof, GatewayDecodeFailed);
    return;
  }
  const uint32_t now = Platform::millis();
  for (const auto &seen : g_seenCommands)
  {
    if (seen.fingerprint == proof.fingerprint && now - seen.receivedMs < kDuplicateWindowMs) return;
  }
  // Match the server's desired-value supersession policy before either value can
  // leave the queue. A command already on the radio remains an uncertain outcome.
  if (cmd.cmd_id == CMD_OPEN_CLOSE_NODE || cmd.cmd_id == CMD_SET_SAMPLING_PERIOD ||
      cmd.cmd_id == CMD_SET_TRANSMISSION_PERIOD || cmd.cmd_id == CMD_SYNC_RTC)
  {
    for (size_t i = 0; i < g_gatewayCommands.count; ++i)
    {
      auto &older = g_gatewayCommands.entries[(g_gatewayCommands.head + i) % g_gatewayCommands.kCapacity];
      if (older.commandId == cmd.cmd_id && older.proof.node_id == topicNodeId &&
          older.broadcast == isBroadcastTopic) older.superseded = true;
    }
  }
  GatewayCommand *entry = g_gatewayCommands.reserve();
  if (entry && length > sizeof(entry->payload))
  {
    // Larger than any CMD_Message envelope; reject rather than truncate. The
    // server sees the same delivery phase as for a full queue.
    APP_LOG_ERROR("command_too_large request=%lu bytes=%u max=%u", static_cast<unsigned long>(cmd.request_id),
        static_cast<unsigned>(length), static_cast<unsigned>(sizeof(entry->payload)));
    queueGatewayEvent(proof, GatewayQueueFull);
    return;
  }
  if (!entry)
  {
    APP_LOG_ERROR("command_queue_full request=%lu", static_cast<unsigned long>(cmd.request_id));
    queueGatewayEvent(proof, GatewayQueueFull);
    return;
  }
  entry->proof = proof;
  entry->broadcast = isBroadcastTopic;
  entry->receivedMs = now;
  entry->commandId = cmd.cmd_id;
  entry->superseded = false;
  std::memcpy(entry->payload, payload, length);
  g_gatewayCommands.push();
  g_seenCommands[g_seenNext] = {proof.fingerprint, now};
  g_seenNext = (g_seenNext + 1U) % (sizeof(g_seenCommands) / sizeof(g_seenCommands[0]));
  queueGatewayEvent(proof, GatewayQueued);
  APP_LOG_EVENT("command_queued request=%lu target=%u", static_cast<unsigned long>(cmd.request_id),
      static_cast<unsigned>(topicNodeId));
}
}

void initializeGatewayMqtt()
{
  // Distinct from sensor-node clients even when AppConfig.cpp uses the same ID.
  const int clientIdLength = std::snprintf(g_clientId, sizeof(g_clientId), "%s-gateway-%u",
      WIOT_ACTIVE_TOPIC(kMqttClientId, clientId),
      static_cast<unsigned>(WIOT_ACTIVE_VALUE(APP_GATEWAY_ID, gatewayId)));
  if (clientIdLength <= 0 || static_cast<size_t>(clientIdLength) >= sizeof(g_clientId))
    APP_LOG_ERROR("Gateway MQTT client ID is too long");
  const int written = std::snprintf(g_receiptTopic, sizeof(g_receiptTopic), "%s/+/receipt",
      WIOT_ACTIVE_TOPIC(kMqttCompanyTopicPrefix, prefix));
  if (written <= 0 || static_cast<size_t>(written) >= sizeof(g_receiptTopic))
    APP_LOG_ERROR("Gateway receipt topic is too long");
  MqttClient.begin(mqttCallback, g_clientId,
      WIOT_ACTIVE_TOPIC(kMqttGatewayCommandWildcardTopic, gatewayCommands),
      WIOT_ACTIVE_TOPIC(kMqttBroadcastTopic, broadcast), g_receiptTopic, 1U);
}

bool ensureMqttConnection()
{
  if (MqttClient.busy()) return false;
  (void)MqttClient.ensureConnected();
  return MqttClient.ready();
}

void mqttLoop()
{
  if (MqttClient.busy()) return;
  serviceHardwareWatchdog(WatchdogStage::MqttService);
  MqttClient.service();
  serviceHardwareWatchdog();
}

void serviceGatewayMqttIntake()
{
  // Receive only during a reserved radio window. MQTT ACK/control writes
  // remain buffered until a quiet foreground pass can run the modem.
  MqttClient.serviceReceiveOnly();
}

#if defined(USE_ESP8266)
/** Strong definition of the LoRa layer's hook: drain ESP-AT receive only. */
void serviceGatewayModemRxDuringRadio()
{
  MqttClient.serviceReceiveOnly();
}
#endif

uint32_t mqttConnectionGeneration() { return MqttClient.connectionGeneration(); }

bool publishMqttPayload(const char *topic, const uint8_t *payload, size_t length)
{
  if (!topic || !payload || !length || MqttClient.busy()) return false;
  if (!ensureMqttConnection()) return false;
  serviceHardwareWatchdog(WatchdogStage::MqttPublish);
  const uint32_t started = Platform::millis();
  const bool sent = MqttClient.publish(topic, payload, length);
  serviceHardwareWatchdog();
  APP_LOG_EVENT("tx topic=%s bytes=%lu queue_write=%u modem_write=%u elapsed_ms=%lu server_receipt=unconfirmed",
      topic, static_cast<unsigned long>(length), static_cast<unsigned>(sent), static_cast<unsigned>(sent),
      static_cast<unsigned long>(Platform::millis() - started));
  (void)started;
  if (!sent)
  {
    // An ambiguous/partial MQTT packet must not be followed by another packet
    // on this TCP stream (Arduino: scheduleGatewayMqttRecovery).
    MqttClient.requestRecovery("mqtt_publish_write");
    return false;
  }
  return true;
}

bool mqttCommandWorkPending() { return g_gatewayCommands.front() != nullptr; }

bool isAsyncPublishBusy() { return MqttClient.busy(); }

const GatewayCommand *gatewayPendingCommand() { return g_gatewayCommands.front(); }

void completeGatewayCommand(GatewayDeliveryPhase phase)
{
  if (auto *entry = g_gatewayCommands.front())
  {
    queueGatewayEvent(entry->proof, phase);
    APP_LOG_EVENT("command_dispatch request=%lu target=%lu phase=%u",
        static_cast<unsigned long>(entry->proof.request_id), static_cast<unsigned long>(entry->proof.node_id),
        static_cast<unsigned>(phase));
    g_gatewayCommands.pop();
  }
}

bool takeGatewayReceipt(Gateway_Delivery &proof)
{
  auto *entry = g_gatewayReceipts.front();
  if (!entry) return false;
  proof = *entry;
  g_gatewayReceipts.pop();
  return true;
}

void reportGatewayReply(const Gateway_Delivery &proof) { queueGatewayEvent(proof, GatewayReplyQueued); }

void serviceGatewayDeliveryEvents()
{
  auto *entry = g_gatewayEvents.front();
  if (!entry || !MqttClient.ready()) return;
  char topic[160];
  const int written = std::snprintf(topic, sizeof(topic), "%s/gateway/%u/event",
      WIOT_ACTIVE_TOPIC(kMqttCompanyTopicPrefix, prefix),
      static_cast<unsigned>(WIOT_ACTIVE_VALUE(APP_GATEWAY_ID, gatewayId)));
  uint8_t packet[65];
  size_t length = 0;
  if (written > 0 && static_cast<size_t>(written) < sizeof(topic) &&
      encodeEncryptedMessage(Gateway_Delivery_fields, entry, packet, sizeof(packet), length) &&
      publishMqttPayload(topic, packet, length)) g_gatewayEvents.pop();
}
#endif
