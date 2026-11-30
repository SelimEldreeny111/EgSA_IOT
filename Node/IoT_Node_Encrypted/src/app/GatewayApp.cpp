/** @file GatewayApp.cpp @brief LoRa gateway startup, receive routing, and forwarding. */
#define APP_LOG_MODULE "GATEWAY"
#include "../platform/DebugLog.h"
#include "GatewayApp.h"

#include "../comm/MQTT.h"
#include "../comm/GatewayDelivery.h"
#include "../comm/PacketCodec.h"
#include "../comm/ReplyDiagnostics.h"
#include "../comm/RoutingReport.h"
#include "../config/AppConfig.h"
#include "../config/RuntimeConfig.h"
#include "../platform/Watchdog.h"
#include "../radio/LoraLink.h"

#include <Arduino.h>
#include <stdio.h>

#if APP_ROLE == APP_ROLE_LORA_GATEWAY

#if APP_LORA_ROUTING && APP_ENABLE_SPI_FLASH
#include "../storage/S25Fl064l.h"
#include "../storage/UplinkOutbox.h"
#define WIOT_GATEWAY_OUTBOX 1
#else
#define WIOT_GATEWAY_OUTBOX 0
#endif

extern HardwareSerial SerialMon;

namespace
{
uint64_t g_uptimeMs = 0;
uint64_t g_lastNodeUptimeMs = 0;
uint32_t g_previousTickMs = 0;
uint32_t g_receivedNodeFrames = 0;
uint32_t g_forwardedNodeFrames = 0;
uint32_t g_forwardFailures = 0;
bool g_hasNodeUplink = false;

constexpr uint32_t kUplinkLifetimeMs = 300000U;       // Drop an unconfirmed reply after 5 min.
constexpr uint32_t kCommandQueueLifetimeMs = 60000U;  // Expire a command not yet sent on LoRa.
constexpr uint32_t kStartWindowMs = 5000U;            // Time a granted node has to start sending.
constexpr uint32_t kUplinkRepublishMs = 3000U;        // Spacing between MQTT attempts for one uplink.
constexpr uint32_t kHeartbeatRetryMs = 5000U;         // Retry spacing after a failed heartbeat.
#if APP_LORA_COORDINATED
constexpr uint32_t kGrantSpacingMs = 1200U;           // Minimum time between two uplink grants.
constexpr unsigned kCommandsPerGrant = 2U;            // Commands sent before the next grant is due.
#endif

struct Uplink {
  LoraFrame frame;
  uint32_t request, queuedAt, attemptedAt;
  uint64_t fingerprint;
  bool used, attempted, published;
};
Uplink g_replies[8] = {};
Uplink g_statuses[8] = {};
uint32_t g_windowStart = 0;
uint16_t g_radioOwner = 0;
uint32_t g_radioRequest = 0;
Gateway_Delivery g_radioProof = Gateway_Delivery_init_zero;
#if APP_LORA_COORDINATED
constexpr uint16_t kRoster[] = {APP_LORA_COORDINATED_NODES};
constexpr size_t kRosterSize = sizeof(kRoster) / sizeof(kRoster[0]);
static_assert(kRosterSize > 0 && kRosterSize <= 32, "Specify 1 to 32 coordinated LoRa node IDs");
size_t g_rosterNext = 0;
uint32_t g_lastGrant = 0;
unsigned g_commandsSinceGrant = 0;
uint32_t g_lastNodeGrant[kRosterSize] = {};
bool g_nodeWasGranted[kRosterSize] = {};
#endif

#if WIOT_GATEWAY_OUTBOX
// Flash outbox (design 5.7): uplinks received while MQTT is down are stored on the
// S25FL064L, so the gateway keeps acknowledging the tree instead of pushing back.
WiotStorage::S25Fl064l g_flashChip(AppConfig::kFlashMosiPin, AppConfig::kFlashMisoPin, AppConfig::kFlashSckPin,
                                   AppConfig::kFlashCsPin, AppConfig::kFlashSpiHz, AppConfig::kFlashExpectedJedec);
WiotStorage::UplinkOutbox g_outbox(g_flashChip, 0U, AppConfig::kFlashCapacityBytes);
bool g_mqttWasReady = false;
#endif

/** @brief MQTT topic suffix of an uplink type (routed command replies: cmd_result). */
const char* uplinkSuffix(LoraPayloadType type)
{
  return type == LoraPayloadType::StatusTelemetry ? "status"
      : (type == LoraPayloadType::CommandResult ? "cmd_result" : "data");
}

/** @brief Log the application reply that the gateway has already decoded. */
void logNodeReply(const LoraFrame& frame, const Telemetry& reply)
{
  (void)frame;
  if (reply.command_ack_request_id != 0U)
  {
    APP_LOG_EVENT("reply_rx request=%lu command=%s(%lu) source=%u result=%s bytes=%lu transport=LoRa flash=%u history=%u",
        static_cast<unsigned long>(reply.command_ack_request_id),
        WiotDebug::commandName(reply.command_ack_cmd_id),
        static_cast<unsigned long>(reply.command_ack_cmd_id), static_cast<unsigned>(frame.sourceNodeId),
        reply.command_ack_success ? "accepted" : "rejected",
        static_cast<unsigned long>(frame.payloadLength), static_cast<unsigned>(reply.has_flash_log),
        static_cast<unsigned>(reply.has_history));
  }
  else if (reply.has_history && reply.history.request_id != 0U)
  {
    APP_LOG_EVENT("history_rx request=%lu source=%u index=%lu total=%lu phase=%lu result=%lu bytes=%lu transport=LoRa",
        static_cast<unsigned long>(reply.history.request_id), static_cast<unsigned>(frame.sourceNodeId),
        static_cast<unsigned long>(reply.history.index), static_cast<unsigned long>(reply.history.total),
        static_cast<unsigned long>(reply.history.phase), static_cast<unsigned long>(reply.history.result),
        static_cast<unsigned long>(frame.payloadLength));
  }
  APP_DEBUG_ONLY(logReplyData("RX", reply, frame.payload, frame.payloadLength));
}

/** @brief Send the newest gateway health snapshot between radio transactions.
 * Uses uptime and server receive time, so no gateway RTC commissioning is required.
 * A failed send is retried after five seconds. Connection recovery sends a fresh
 * heartbeat immediately. Heartbeats are QoS 0 and are never retained or queued.
 */
void serviceGatewayHeartbeat()
{
#if APP_ENABLE_SERIAL_CONFIG || APP_ENABLE_GATEWAY_HEARTBEAT
  if (!WIOT_ACTIVE_VALUE(APP_ENABLE_GATEWAY_HEARTBEAT, gatewayHeartbeat)) return;
  static uint32_t lastAttemptMs = 0;
  static uint32_t lastSuccessMs = 0;
  static uint32_t publishedConnection = 0;
  static uint32_t sequence = 0;
  static bool attempted = false;
  static bool published = false;
  const uint32_t now = millis();
  const uint32_t connection = mqttConnectionGeneration();
  if ((attempted && now - lastAttemptMs < kHeartbeatRetryMs) ||
      (published && connection == publishedConnection &&
       now - lastSuccessMs < WIOT_ACTIVE_VALUE(APP_GATEWAY_HEARTBEAT_SECONDS, heartbeatSeconds) * 1000UL)) return;
  attempted = true;
  lastAttemptMs = now;

  char topic[160];
  const int written = snprintf(topic, sizeof(topic), "%s/gateway/%u/status",
      WIOT_ACTIVE_TOPIC(kMqttCompanyTopicPrefix, prefix), static_cast<unsigned>(WIOT_ACTIVE_VALUE(APP_GATEWAY_ID, gatewayId)));
  if (written <= 0 || static_cast<size_t>(written) >= sizeof(topic))
  {
    APP_LOG_ERROR("Heartbeat topic is too long");
    return;
  }
  Gateway_Status status = Gateway_Status_init_zero;
  status.gateway_id = WIOT_ACTIVE_VALUE(APP_GATEWAY_ID, gatewayId);
  status.uptime_seconds = g_uptimeMs / 1000U;
  status.heartbeat_sequence = ++sequence;
  status.heartbeat_interval_seconds = WIOT_ACTIVE_VALUE(APP_GATEWAY_HEARTBEAT_SECONDS, heartbeatSeconds);
#if defined(USE_SIM800)
  status.uplink_transport = 2;
#else
  status.uplink_transport = 1;
#endif
  status.received_node_frames = g_receivedNodeFrames;
  status.forwarded_node_frames = g_forwardedNodeFrames;
  status.forward_failures = g_forwardFailures;
  status.has_node_uplink = g_hasNodeUplink;
  status.last_node_age_seconds = g_hasNodeUplink ? (g_uptimeMs - g_lastNodeUptimeMs) / 1000U : 0;
  status.wdt_reset_count = hardwareWatchdogResetCount();
  status.power_reset_count = powerResetCount();
  status.lora_aux_high = digitalRead(AppConfig::kLoraAuxPin) == HIGH;
  uint8_t payload[AppConfig::kCodecBufferSize];
  size_t length = 0;
#if APP_LORA_ROUTING
  // Routing health, and retained so a restarted server sees the gateway at once.
  status.has_routing = RoutingReport::fillHealth(status.routing, millis());
#if WIOT_GATEWAY_OUTBOX
  status.outbox_pending = g_outbox.pending();
  status.outbox_dropped = g_outbox.dropped();
#endif
  const bool accepted = encodeEncryptedMessage(Gateway_Status_fields, &status,
      payload, sizeof(payload), length) && publishMqttPayloadRetained(topic, payload, length);
#else
  const bool accepted = encodeEncryptedMessage(Gateway_Status_fields, &status,
      payload, sizeof(payload), length) && publishMqttPayload(topic, payload, length);
#endif
  if (accepted)
  {
    published = true;
    publishedConnection = connection;
    lastSuccessMs = millis();
  }
  APP_LOG_EVENT("heartbeat gateway=%u sequence=%lu uptime_s=%s bytes=%lu local_write=%u",
      WIOT_ACTIVE_VALUE(APP_GATEWAY_ID, gatewayId), static_cast<unsigned long>(sequence),
      WiotDebug::Decimal64(status.uptime_seconds).text,
      static_cast<unsigned long>(length), accepted);
#endif
}

/** @brief Format a node-scoped MQTT topic, rejecting a truncated result. */
bool buildNodeMqttTopic(uint16_t nodeId, const char* suffix, char* topic, size_t topicSize)
{
  const int written = snprintf(
      topic,
      topicSize,
      "%s/%u/%s",
      WIOT_ACTIVE_TOPIC(kMqttCompanyTopicPrefix, prefix),
      static_cast<unsigned>(nodeId),
      suffix);
  return written > 0 && static_cast<size_t>(written) < topicSize;
}
Uplink* freeReplySlot()
{
  for (auto& entry : g_replies)
    if (!entry.used) return &entry;
  return nullptr;
}

void storeUplink(const LoraFrame& frame, Uplink& reservedReply)
{
  uint32_t request = 0;
  Uplink* entry = &reservedReply;
  if (frame.type == LoraPayloadType::StatusTelemetry)
  {
    entry = &g_statuses[0];
    for (auto& status : g_statuses)
    {
      if (status.used && status.frame.sourceNodeId == frame.sourceNodeId) {
        entry = &status;
        break;
      }
      if (!status.used || (entry->used && millis() - status.queuedAt > millis() - entry->queuedAt))
        entry = &status;
    }
  }
  else if (frame.type == LoraPayloadType::SystemTelemetry || frame.type == LoraPayloadType::CommandResult)
  {
    Telemetry telemetry = Telemetry_init_zero;
    if (!decodeEncryptedTelemetryPayload(frame.payload, frame.payloadLength, telemetry) ||
        telemetry.node_id != frame.sourceNodeId)
    {
      ++g_forwardFailures;
      APP_LOG_EVENT_WARN("uplink_decode_failed source=%u", static_cast<unsigned>(frame.sourceNodeId));
      return;
    }
    request = telemetry.command_ack_request_id;
    if (!request && telemetry.has_history) request = telemetry.history.request_id;
    logNodeReply(frame, telemetry);
  }
  else return;

  ++g_receivedNodeFrames;
  g_hasNodeUplink = true;
  g_lastNodeUptimeMs = g_uptimeMs;
  entry->frame = frame;
  entry->queuedAt = millis();
  entry->request = request;
  entry->fingerprint = request ? frameFingerprint(frame.payload, frame.payloadLength) : 0U;
  if (request)
  {
    for (const auto& queued : g_replies) {
      if (queued.used && queued.request == request && queued.fingerprint == entry->fingerprint &&
          queued.frame.sourceNodeId == frame.sourceNodeId && queued.frame.payloadLength == frame.payloadLength)
        return;
    }
  }
  entry->used = true;
  entry->attempted = false;
  entry->published = false;
  if (g_radioOwner == frame.sourceNodeId && (!g_radioRequest || g_radioRequest == request))
    g_radioOwner = 0;
  if (request && g_radioProof.request_id == request && g_radioProof.node_id == frame.sourceNodeId) {
    reportGatewayReply(g_radioProof);
    g_radioProof.request_id = 0;
  }
}

void serviceServerReceipts()
{
  Gateway_Delivery proof;
  while (takeGatewayReceipt(proof))
  {
    for (auto& entry : g_replies) {
      if (entry.used && entry.request == proof.request_id && entry.fingerprint == proof.fingerprint &&
          entry.frame.sourceNodeId == proof.node_id && entry.frame.payloadLength == proof.wire_bytes)
      {
        entry.used = false;
        APP_LOG_EVENT("uplink_persisted request=%lu source=%u",
            static_cast<unsigned long>(proof.request_id), static_cast<unsigned>(proof.node_id));
        break;
      }
    }
  }
}

void expireUplinks()
{
  for (auto& reply : g_replies) {
    if (!reply.used || millis() - reply.queuedAt < kUplinkLifetimeMs) continue;
    reply.used = false;
    ++g_forwardFailures;
    APP_LOG_EVENT_WARN("uplink_expired request=%lu source=%u server_receipt=unconfirmed",
        static_cast<unsigned long>(reply.request), static_cast<unsigned>(reply.frame.sourceNodeId));
  }
}

bool serviceOneUplink(bool allowStatus)
{
  const uint32_t now = millis();
  Uplink* next = nullptr;
  for (auto& reply : g_replies) {
    if (reply.used && (!reply.attempted || now - reply.attemptedAt >= kUplinkRepublishMs) &&
        (!next || now - reply.queuedAt > now - next->queuedAt)) next = &reply;
  }
  if (!next && allowStatus) {
    for (auto& status : g_statuses) {
      if (status.used && (!status.attempted || now - status.attemptedAt >= kUplinkRepublishMs) &&
          (!next || now - status.queuedAt > now - next->queuedAt)) next = &status;
    }
  }
  if (!next) return false;
  const LoraFrame& frame = next->frame;
  char topic[144];
  next->attempted = true;
  next->attemptedAt = now;
  // Routed command replies use the DDS cmd_result topic (design section 8); the
  // server reads them like /data, where legacy gateways keep publishing replies.
  if (buildNodeMqttTopic(frame.sourceNodeId, uplinkSuffix(frame.type), topic, sizeof(topic)) &&
      publishMqttPayload(topic, frame.payload, frame.payloadLength))
  {
    ++g_forwardedNodeFrames;
    next->published = true;
    if (!next->request) next->used = false;
  }
  else {
    ++g_forwardFailures;
    APP_LOG_EVENT_WARN("uplink_publish_deferred request=%lu source=%u",
        static_cast<unsigned long>(next->request), static_cast<unsigned>(frame.sourceNodeId));
  }
  return true;
}

#if WIOT_GATEWAY_OUTBOX
/** @brief MQTT down: move one received uplink into the flash outbox. @return True if a frame was taken. */
bool divertToOutbox(LoraFrame& frame)
{
  if (!g_outbox.accepting() || !loraInboundPending() || !receiveLoraFrame(frame)) return false;
  if (frame.type != LoraPayloadType::StatusTelemetry && frame.type != LoraPayloadType::SystemTelemetry &&
      frame.type != LoraPayloadType::CommandResult) return true;
  ++g_receivedNodeFrames;
  g_hasNodeUplink = true;
  g_lastNodeUptimeMs = g_uptimeMs;
  if (g_outbox.append(static_cast<uint8_t>(frame.type), frame.sourceNodeId, frame.payload, frame.payloadLength)) {
    APP_LOG_EVENT("outbox_stored source=%u bytes=%lu pending=%lu", static_cast<unsigned>(frame.sourceNodeId),
        static_cast<unsigned long>(frame.payloadLength), static_cast<unsigned long>(g_outbox.pending() + 1U));
  } else {
    ++g_forwardFailures;
    APP_LOG_EVENT_WARN("outbox_store_failed source=%u", static_cast<unsigned>(frame.sourceNodeId));
  }
  return true;
}

/** @brief MQTT up: publish the oldest stored uplink. @return True when a publication was attempted. */
bool serviceOutboxDrain()
{
  WiotStorage::OutboxView stored;
  if (!g_outbox.pending() || g_outbox.busy() || !g_outbox.peek(stored)) return false;
  char topic[144];
  if (buildNodeMqttTopic(stored.source, uplinkSuffix(static_cast<LoraPayloadType>(stored.type)), topic, sizeof(topic)) &&
      publishMqttPayload(topic, stored.payload, stored.length)) {
    g_outbox.consume(stored.sequence);
    ++g_forwardedNodeFrames;
    APP_LOG_INFO("outbox_published source=%u sequence=%lu left=%lu", static_cast<unsigned>(stored.source),
        static_cast<unsigned long>(stored.sequence), static_cast<unsigned long>(g_outbox.pending() - 1U));
  } else {
    ++g_forwardFailures;
  }
  return true;
}
#endif

bool serviceRadioScheduler()
{
  const auto* command = gatewayPendingCommand();
  if (command && command->superseded)
  {
    completeGatewayCommand(GatewaySuperseded);
    return true;
  }
  if (command && millis() - command->receivedMs >= kCommandQueueLifetimeMs)
  {
    completeGatewayCommand(GatewayQueueExpired);
    return true;
  }
  if (!loraCanStartTransmission()) return false;

#if APP_LORA_ROUTING
  if (!command) return false;
  // The routing core queues the command, finds the reverse path (or floods a
  // bounded copy) and retries on every hop. The gateway keeps receiving meanwhile.
  const uint32_t lifetimeMs = static_cast<uint32_t>(
      WIOT_ACTIVE_VALUE(APP_ROUTING_COMMAND_LIFETIME_SECONDS, routingCommandLifetimeSeconds)) * 1000UL;
  const uint32_t ageMs = millis() - command->receivedMs;
  const uint16_t target = command->broadcast ? Routing::kBroadcastAddress
                                             : static_cast<uint16_t>(command->proof.node_id);
  const bool queued = sendLoraCommandTo(target, command->payload, command->proof.wire_bytes,
                                        ageMs < lifetimeMs ? lifetimeMs - ageMs : 1000UL);
  if (queued && !command->broadcast) g_radioProof = command->proof;
  APP_LOG_EVENT("route_cmd_queued target=%u request=%lu bytes=%lu result=%u", target,
      static_cast<unsigned long>(command->proof.request_id),
      static_cast<unsigned long>(command->proof.wire_bytes), static_cast<unsigned>(queued));
  completeGatewayCommand(queued ? GatewayDispatched : GatewayRadioFailed);
  return true;
#else
#if APP_LORA_COORDINATED
  if ((!command || g_commandsSinceGrant >= kCommandsPerGrant) && millis() - g_lastGrant >= kGrantSpacingMs)
  {
    const uint32_t now = millis();
    for (size_t i = 0; i < kRosterSize; ++i)
    {
      const size_t slot = (g_rosterNext + i) % kRosterSize;
      if (g_nodeWasGranted[slot] && now - g_lastNodeGrant[slot] < APP_LORA_GRANT_POLL_MS) continue;
      const uint16_t target = kRoster[slot];
      g_rosterNext = (slot + 1U) % kRosterSize;
      g_nodeWasGranted[slot] = true;
      g_lastNodeGrant[slot] = now;
      g_commandsSinceGrant = 0U;
      g_lastGrant = now;
      const uint8_t payload[] = {static_cast<uint8_t>(target >> 8), static_cast<uint8_t>(target)};
      if (target && sendLoraWakeCommand(LoraPayloadType::UplinkGrant, payload, sizeof(payload)))
      {
        g_radioOwner = target;
        g_radioRequest = 0;
        g_windowStart = millis();
      }
      return true;
    }
  }
#endif
  if (!command) return false;
#if APP_LORA_COORDINATED
  if (command->broadcast)
  {
    APP_LOG_EVENT_WARN("broadcast_requires_unicast_in_coordinated_mode");
    completeGatewayCommand(GatewayRadioFailed);
    return true;
  }
  ++g_commandsSinceGrant;
#endif
  const auto type = command->broadcast ? LoraPayloadType::BroadcastCommand : LoraPayloadType::Command;
  const bool sent = sendLoraWakeCommand(type, command->payload, command->proof.wire_bytes);
  if (sent && !command->broadcast) {
    g_radioOwner = static_cast<uint16_t>(command->proof.node_id);
    g_radioRequest = command->proof.request_id;
    g_radioProof = command->proof;
    g_windowStart = millis();
  }
  completeGatewayCommand(sent ? GatewayDispatched : GatewayRadioFailed);
  return true;
#endif // APP_LORA_ROUTING
}

#if APP_LORA_ROUTING
/** @brief Format a gateway-scoped topic: <prefix>/gateway/<gw>/<suffix>. */
bool buildGatewayTopic(const char* suffix, char* topic, size_t topicSize)
{
  const int written = snprintf(topic, topicSize, "%s/gateway/%u/%s",
      WIOT_ACTIVE_TOPIC(kMqttCompanyTopicPrefix, prefix),
      static_cast<unsigned>(WIOT_ACTIVE_VALUE(APP_GATEWAY_ID, gatewayId)), suffix);
  return written > 0 && static_cast<size_t>(written) < topicSize;
}

/** @brief A routed uplink may take the slot of a reply the broker already has. */
Uplink* reclaimPublishedReply()
{
  Uplink* oldest = nullptr;
  for (auto& reply : g_replies)
    if (reply.used && reply.published && (!oldest || millis() - reply.queuedAt > millis() - oldest->queuedAt))
      oldest = &reply;
  if (oldest == nullptr) return nullptr;
  APP_LOG_EVENT("uplink_slot_reclaimed request=%lu source=%u server_receipt=unconfirmed",
      static_cast<unsigned long>(oldest->request), static_cast<unsigned>(oldest->frame.sourceNodeId));
  oldest->used = false;
  return oldest;
}

/**
 * @brief Publish the routing view for the server's Routing tab (design 5.7, 8).
 *
 * Traffic batches leave every two seconds while frames move (at once when a
 * batch is full). A topology snapshot leaves every APP_ROUTING_TOPOLOGY_SECONDS,
 * and within 30 s of a neighbour or route change, one page per call. Both are
 * QoS 0 monitoring data: they never delay node uplinks, which are sent first.
 * @return True when a message was published or attempted in this call.
 */
/**
 * @brief "online" (retained) on <prefix>/gateway/<gw>/presence once per MQTT
 * connection; the broker publishes the retained Last Will "offline" when the
 * gateway disappears without a clean disconnect.
 * @return True when a message was published or attempted in this call.
 */
bool serviceGatewayPresence()
{
  static uint32_t announcedConnection = 0;
  static uint32_t lastAttemptMs = 0;
  static bool attempted = false;
  const uint32_t connection = mqttConnectionGeneration();
  if (connection == announcedConnection || (attempted && millis() - lastAttemptMs < kHeartbeatRetryMs)) return false;
  char topic[160];
  if (!buildGatewayTopic("presence", topic, sizeof(topic))) return false;
  attempted = true;
  lastAttemptMs = millis();
  static const uint8_t kOnline[] = {'o', 'n', 'l', 'i', 'n', 'e'};
  if (publishMqttPayloadRetained(topic, kOnline, sizeof(kOnline))) {
    announcedConnection = connection;
    attempted = false;
    APP_LOG_EVENT("gateway_presence online connection=%lu", static_cast<unsigned long>(connection));
  }
  return true;
}

bool serviceRoutingReports()
{
  constexpr uint32_t kTrafficSpacingMs = 2000U;
  constexpr size_t kTrafficFullBatch = 12U;
  constexpr uint32_t kTopologyChangeSpacingMs = 30000U;
  static uint32_t lastTrafficMs = 0, trafficSequence = 0;
  static uint32_t lastTopologyMs = 0, topologySequence = 0, lastSignature = 0;
  static size_t nextPage = 0, pages = 0;
  static bool topologyStarted = false;
  const uint32_t now = millis();
  uint8_t payload[AppConfig::kCodecBufferSize];
  size_t length = 0;
  char topic[160];

  const size_t pending = loraTrafficRecordCount();
  if (pending && (pending >= kTrafficFullBatch || now - lastTrafficMs >= kTrafficSpacingMs))
  {
    lastTrafficMs = now;
    size_t taken = 0;
    if (RoutingReport::encodeTrafficBatch(trafficSequence + 1U, g_uptimeMs, now, payload, sizeof(payload), length, taken) &&
        buildGatewayTopic("traffic", topic, sizeof(topic)) && publishMqttPayload(topic, payload, length))
    {
      ++trafficSequence;
      dropLoraTrafficRecords(taken);
      APP_LOG_INFO("route_traffic_published batch=%lu records=%lu bytes=%lu",
          static_cast<unsigned long>(trafficSequence), static_cast<unsigned long>(taken),
          static_cast<unsigned long>(length));
    }
    return true;
  }

  // Signature of the neighbour and route tables: a change brings the next snapshot forward.
  const Routing::Engine* engine = loraRoutingEngine();
  if (engine == nullptr) return false;
  uint32_t signature = 2166136261UL;
  for (size_t i = 0; i < Routing::Engine::neighbourCapacity(); ++i)
  {
    const Routing::Neighbour& n = engine->neighbour(i);
    if (!n.used) continue;
    const uint32_t value = (static_cast<uint32_t>(n.address) << 16) | (static_cast<uint32_t>(n.rank) << 8) |
                           (n.state == Routing::NeighbourState::Active ? 1U : 0U);
    signature = (signature ^ value) * 16777619UL;
  }
  signature = (signature ^ static_cast<uint32_t>(RoutingReport::liveRouteCount(now))) * 16777619UL;

  if (nextPage >= pages)
  {
    const bool periodic = !topologyStarted || now - lastTopologyMs >=
        static_cast<uint32_t>(WIOT_ACTIVE_VALUE(APP_ROUTING_TOPOLOGY_SECONDS, routingTopologySeconds)) * 1000UL;
    const bool changed = signature != lastSignature && now - lastTopologyMs >= kTopologyChangeSpacingMs;
    if (!periodic && !changed) return false;
    topologyStarted = true;
    lastTopologyMs = now;
    lastSignature = signature;
    ++topologySequence;
    pages = RoutingReport::topologyPages(RoutingReport::liveRouteCount(now));
    nextPage = 0;
  }
  const size_t page = nextPage++;
  if (RoutingReport::encodeTopologyPage(page, pages, topologySequence, g_uptimeMs, now, payload, sizeof(payload), length) &&
      buildGatewayTopic("topology", topic, sizeof(topic)) && publishMqttPayload(topic, payload, length))
  {
    APP_LOG_INFO("route_topology_published sequence=%lu page=%lu/%lu bytes=%lu",
        static_cast<unsigned long>(topologySequence), static_cast<unsigned long>(page + 1U),
        static_cast<unsigned long>(pages), static_cast<unsigned long>(length));
  }
  return true;
}
#endif // APP_LORA_ROUTING

}

void gatewaySetup()
{
#if !APP_ENABLE_SERIAL_CONFIG
  APP_DEBUG_BEGIN(115200);
#endif
  watchdogDelay(1000);
  reportHardwareWatchdogStatus();
  serviceHardwareWatchdog();

  APP_DEBUG_PRINTLN("=============== EgSA LoRa MQTT Gateway ===============");
  APP_LOG_EVENT("boot role=GATEWAY node=%u topics=%s debug=%s raw_frames=%u command_ack=%u",
      AppConfig::kNodeId, WIOT_ACTIVE_TOPIC(kMqttCompanyTopicPrefix, prefix), APP_DEBUG_LITE ? "LITE" : "FULL",
        APP_DEBUG_FULL_ENABLED && APP_DEBUG_RAW_FRAMES, AppConfig::kEnableCommandAckReplies);

  initializeLoraLink();
  serviceHardwareWatchdog();
#if WIOT_GATEWAY_OUTBOX
  if (g_outbox.begin())
    APP_LOG_EVENT("gateway_outbox recovering capacity=%lu", static_cast<unsigned long>(g_outbox.capacity()));
  else
    APP_LOG_EVENT_WARN("gateway_outbox unavailable: no SPI flash; uplinks wait in RAM while MQTT is down");
#endif
  initializeMqttTransport();
  serviceHardwareWatchdog();
#if !defined(USE_ESP8266)
  if (!connectNetwork())
  {
    APP_LOG_ERROR("Gateway network initialization failed; will retry in loop.");
  }
#endif
  initializeMqttClient();
  serviceHardwareWatchdog();

  APP_DEBUG_PRINTLN("Gateway setup complete. Entering LoRa receive loop...");
}

void gatewayLoop()
{
  static uint32_t lastHeartbeatMs = 0;
  const uint32_t now = millis();
  g_uptimeMs += static_cast<uint32_t>(now - g_previousTickMs);
  g_previousTickMs = now;

  serviceLoraInput();
#if WIOT_GATEWAY_OUTBOX
  g_outbox.step();
#endif
  expireUplinks();
  LoraFrame frame;
#if WIOT_GATEWAY_OUTBOX
  const bool toFlash = !g_mqttWasReady && g_outbox.state() == WiotStorage::UplinkOutbox::State::Ready;
  if (toFlash) divertToOutbox(frame);
  while (!toFlash)
#else
  while (true)
#endif
  {
    Uplink* free = freeReplySlot();
#if APP_LORA_ROUTING
    // A full reply table must not hold back the whole tree (the routing core
    // answers QUEUE_FULL while uplinks wait here).
    if (free == nullptr && loraInboundPending()) free = reclaimPublishedReply();
#endif
    if (free == nullptr) break;
    if (!receiveLoraFrame(frame)) break;
    storeUplink(frame, *free);
    serviceHardwareWatchdog();
  }

  // Receive and queue commands during a reserved radio exchange.
  // The intake path never sends modem traffic or preempts the radio owner.
  serviceGatewayMqttIntake();
  serviceServerReceipts();

  if (g_radioOwner && millis() - g_windowStart >= kStartWindowMs) g_radioOwner = 0;
  if (g_radioOwner || isLoraReceiveTransactionActive()) {
    serviceHardwareWatchdog();
    return;
  }

  const bool mqttReady = ensureMqttConnection();
#if WIOT_GATEWAY_OUTBOX
  g_mqttWasReady = mqttReady;
#endif
  mqttLoop();
  serviceServerReceipts();
  serviceHardwareWatchdog();
  if (isLoraReceiveTransactionActive()) return;

  if (mqttReady)
  {
    serviceGatewayDeliveryEvents();
    if (!serviceOneUplink(!mqttCommandWorkPending()) && !mqttCommandWorkPending() && !isAsyncPublishBusy())
    {
#if WIOT_GATEWAY_OUTBOX
      if (!serviceGatewayPresence() && !serviceOutboxDrain() && !serviceRoutingReports())
#elif APP_LORA_ROUTING
      if (!serviceGatewayPresence() && !serviceRoutingReports())
#endif
        serviceGatewayHeartbeat();
    }
  }
  serviceHardwareWatchdog();
  if (!isLoraReceiveTransactionActive()) serviceRadioScheduler();

  if (AppConfig::kEnableGatewayHeartbeatLogs && millis() - lastHeartbeatMs >= 5000UL)
  {
    lastHeartbeatMs = millis();
    APP_DEBUG_PRINTLN("Gateway alive; waiting for LoRa frames");
    APP_DEBUG_ONLY(printLoraDiagnostics());
  }
}
#endif
