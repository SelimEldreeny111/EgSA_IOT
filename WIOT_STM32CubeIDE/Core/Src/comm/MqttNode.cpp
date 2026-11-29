/* Direct-MQTT sensor node: port of the node half of Node/IoT_Node_Encrypted/src/comm/MQTT.cpp.
 * PubSubClient/TinyGSM are replaced by EspAtMqttClient (ESP-AT or SIM800); the
 * command, reply-priority and Status rules are the Arduino's. */
#define APP_LOG_MODULE "MQTT"
#include "platform/DebugLog.hpp"
#include "comm/MqttNode.hpp"

#include "config/AppConfig.hpp"
#include "config/RuntimeConfig.hpp"

#if APP_ROLE == APP_ROLE_SENSOR_NODE && APP_HAS_IP_UPLINK
#include "comm/CommandHandler.hpp"
#include "comm/EspAtMqttClient.hpp"
#include "comm/PacketCodec.hpp"
#include "comm/PriorityPublishQueue.hpp"
#include "comm/TelemetryPayload.hpp"
#include "platform/Stm32Platform.hpp"
#include "platform/Watchdog.hpp"
#include "storage/TelemetryArchive.hpp"

#include <cstring>

#define WIOT_NODE_TOPIC(suffix) APP_MQTT_PREFIX "/" APP_MQTT_STRINGIFY(APP_NODE_ID) suffix
const char kMqttNodeStatusTopic[] = WIOT_NODE_TOPIC("/status");
const char kMqttNodeDataTopic[] = WIOT_NODE_TOPIC("/data");
const char kMqttNodeCommandTopic[] = WIOT_NODE_TOPIC("/cmd");

namespace
{
// Arduino AppConfig.cpp.example kMqttClientId for a sensor node.
const char kNodeClientId[] = "wiot-" APP_MQTT_COMPANY "-" APP_MQTT_REGION "-" APP_MQTT_STRINGIFY(APP_NODE_ID);
PriorityPublishQueue<AppConfig::kCodecBufferSize, 4U> g_publishQueue;
AsyncPublishResult g_asyncResult = AsyncPublishResult::None;
bool g_modemOperationActive = false;
bool g_commandHandledThisPass = false;

void queueReply(const CMD_Message &cmd, bool applied, const char *what)
{
  uint8_t payload[AppConfig::kCodecBufferSize];
  size_t length = 0U;
  if (!handleGetTelemetryCommand(&cmd, payload, length, applied)) return;
  if (!g_publishQueue.pushReply(payload, length))
  {
    if (std::strcmp(what, "ACK") == 0) APP_LOG_ERROR("ERROR: command-reply queue full; ACK was NOT sent");
    else APP_LOG_ERROR("ERROR: command-reply queue full; reply was NOT sent");
  }
  else
  {
    APP_DEBUG_PRINTLN("[CMD] Telemetry reply queued with highest transmit priority");
  }
}

/** Arduino mqttCallback(), sensor-node branch. */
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
  // Arduino: the commissioned topics (serial console) when enabled.
  const bool isNodeTopic = std::strcmp(topic, WIOT_ACTIVE_TOPIC(kMqttNodeCommandTopic, command)) == 0;
  const bool isBroadcastTopic = std::strcmp(topic, WIOT_ACTIVE_TOPIC(kMqttBroadcastTopic, broadcast)) == 0;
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
  CMD_Message cmd = CMD_Message_init_zero;
  if (!decodeEncryptedCommandPayload(payload, length, cmd))
  {
    APP_LOG_ERROR("command_decode_failed transport=MQTT bytes=%u", static_cast<unsigned>(length));
    return;
  }
  APP_LOG_COMMAND_RX("MQTT", cmd, isBroadcastTopic);
  if (!isBroadcastTopic && cmd.node_id != AppConfig::kNodeId)
  {
    APP_LOG_EVENT_WARN("command_rejected request=%lu reason=not_for_this_node local=%u",
        static_cast<unsigned long>(cmd.request_id), static_cast<unsigned>(AppConfig::kNodeId));
    return;
  }
  if (cmd.cmd_id == CMD_HISTORY_ACK)
  {
    (void)TelemetryArchive::handle(cmd, isBroadcastTopic);
    return;
  }
  g_commandHandledThisPass = true;
  if (g_publishQueue.hasStatus())
  {
    // A command can invalidate the queued control-state snapshot.
    g_publishQueue.dropStatus();
    g_asyncResult = AsyncPublishResult::Failure;
  }
  if (cmd.cmd_id == CMD_GET_TELEMETRY || cmd.cmd_id == CMD_REMOTE_WAKE)
  {
    const bool applied = cmd.cmd_id != CMD_REMOTE_WAKE || handleRemoteWakeCommand(cmd, isBroadcastTopic);
    if (!shouldSendCommandTelemetryReply(cmd.cmd_id, AppConfig::kEnableCommandAckReplies))
    {
      APP_DEBUG_PRINTLN("[CMD] Automatic ACK reply disabled by configuration");
      return;
    }
    if (!applied && cmd.request_id == 0U) return;
    queueReply(cmd, applied, "reply");
    return;
  }
  const bool applied = handleCommand(cmd, isBroadcastTopic);
  if (shouldSendCommandTelemetryReply(cmd.cmd_id, AppConfig::kEnableCommandAckReplies) &&
      (cmd.request_id != 0U || cmd.cmd_id == CMD_OPEN_CLOSE_NODE))
  {
    queueReply(cmd, applied, "ACK");
  }
  else if (!AppConfig::kEnableCommandAckReplies)
  {
    APP_DEBUG_PRINTLN("[CMD] Automatic ACK reply disabled by configuration");
  }
}

/** Arduino sendCheckedMqttPayload(): a failed/partial packet closes the session. */
bool sendCheckedMqttPayload(const char *topic, const uint8_t *payload, size_t length)
{
  serviceHardwareWatchdog(WatchdogStage::MqttPublish);
  [[gnu::unused]] const uint32_t started = Platform::millis();
  const bool sent = MqttClient.publish(topic, payload, length);
  serviceHardwareWatchdog();
  APP_LOG_EVENT("tx topic=%s bytes=%lu queue_write=%u modem_write=%u elapsed_ms=%lu server_receipt=unconfirmed",
      topic, static_cast<unsigned long>(length), sent, sent,
      static_cast<unsigned long>(Platform::millis() - started));
  if (!sent)
  {
    MqttClient.disconnect();
    serviceHardwareWatchdog();
  }
  return sent;
}
}

void initializeMqttTransport()
{
  Platform::watchdogRefresh();
  MqttClient.begin(mqttCallback, WIOT_ACTIVE_TOPIC(kNodeClientId, clientId),
                   WIOT_ACTIVE_TOPIC(kMqttNodeCommandTopic, command), WIOT_ACTIVE_TOPIC(kMqttBroadcastTopic, broadcast));
  Platform::watchdogRefresh();
}

void initializeMqttClient() {} // session parameters are fixed in EspAtMqttClient

bool ensureMqttConnection()
{
  if (g_modemOperationActive) return false;
  Platform::watchdogRefresh();
  return MqttClient.ensureConnected();
}

void mqttLoop()
{
  // The callback only applies commands and queues responses; it never publishes
  // while the inbound packet is being decoded.
  if (g_modemOperationActive || !MqttClient.connected() || g_publishQueue.replyFull()) return;
  g_modemOperationActive = true;
  serviceHardwareWatchdog(WatchdogStage::MqttService);
  MqttClient.service();
  g_modemOperationActive = false;
  serviceHardwareWatchdog();
}

bool publishMqttPayload(const char *topic, const uint8_t *payload, size_t payloadLength)
{
  if (!topic || !payload || !payloadLength || g_modemOperationActive) return false;
  if (!ensureMqttConnection()) return false;
  serviceMqttPriorityCommands();
  if (g_publishQueue.hasReplies())
  {
    asyncPublishStep();
    if (g_publishQueue.hasReplies()) return false;
  }
  g_modemOperationActive = true;
  const bool accepted = sendCheckedMqttPayload(topic, payload, payloadLength);
  g_modemOperationActive = false;
  return accepted;
}

bool isAsyncPublishBusy() { return g_modemOperationActive || g_publishQueue.pending(); }

AsyncPublishResult takeAsyncPublishResult()
{
  const AsyncPublishResult result = g_asyncResult;
  g_asyncResult = AsyncPublishResult::None;
  return result;
}

bool triggerAsyncPublish()
{
  if (g_publishQueue.pending() || g_commandHandledThisPass || !MqttClient.connected()) return false;
  uint8_t payload[AppConfig::kCodecBufferSize];
  size_t length = 0U;
  if (!buildEncryptedStatusPayload(payload, sizeof(payload), length)) return false;
  g_asyncResult = AsyncPublishResult::None;
  return g_publishQueue.pushStatus(payload, length);
}

void asyncPublishStep()
{
  if (g_modemOperationActive || !MqttClient.connected() || !g_publishQueue.pending()) return;
  if (g_commandHandledThisPass && !g_publishQueue.hasReplies()) return;
  const bool reply = g_publishQueue.hasReplies();
  const auto &packet = g_publishQueue.front();
  g_modemOperationActive = true;
  const bool accepted = sendCheckedMqttPayload(reply ? WIOT_ACTIVE_TOPIC(kMqttNodeDataTopic, telemetry)
                                                 : WIOT_ACTIVE_TOPIC(kMqttNodeStatusTopic, status),
                                               packet.bytes, packet.length);
  g_modemOperationActive = false;
  if (accepted)
  {
    g_publishQueue.pop();
    APP_DEBUG_PRINTLN(reply ? "[MQTT] Command reply accepted by modem (server receipt not confirmed)"
                            : "[MQTT] Status accepted by modem (server receipt not confirmed)");
    if (!reply) g_asyncResult = AsyncPublishResult::Success;
  }
  else
  {
    // Keep correlated command ACKs for retry; never report a failed Status as sent.
    if (!reply)
    {
      g_publishQueue.dropStatus();
      g_asyncResult = AsyncPublishResult::Failure;
    }
    APP_LOG_ERROR("[MQTT] Send failed; reconnect required, command replies retained");
  }
}

void beginMqttCommandPriorityPass()
{
  g_commandHandledThisPass = false;
  mqttLoop();
}

void serviceMqttPriorityCommands()
{
  if (g_modemOperationActive || !MqttClient.connected() || g_publishQueue.replyFull()) return;
  if (MqttClient.inboundPending() > 0) mqttLoop();
}

bool mqttCommandWorkPending() { return g_commandHandledThisPass || g_publishQueue.hasReplies(); }

bool prepareMqttTransportForPowerDown(uint32_t)
{
#if defined(USE_ESP8266)
  if (isAsyncPublishBusy()) return false;
  APP_DEBUG_PRINTLN("Power: closing MQTT/TCP before ESP8266 deep sleep");
  serviceHardwareWatchdog(WatchdogStage::PowerTransition);
  const bool slept = MqttClient.enterModemDeepSleep();
  serviceHardwareWatchdog();
  if (!slept)
  {
    APP_LOG_WARN("Power: ESP8266 rejected AT+GSLP=0; sleep cancelled");
    return false;
  }
  APP_DEBUG_PRINTLN("Power: ESP8266 entered deep sleep");
  return true;
#else
  APP_DEBUG_PRINTLN("Power: SIM800L shutdown is disabled because PWRKEY is not routed to the STM32");
  return false;
#endif
}

void restoreMqttTransportAfterPowerDownAbort()
{
#if defined(USE_ESP8266)
  APP_DEBUG_PRINTLN("Power: waking ESP8266 after cancelled Standby handoff");
  initializeMqttTransport();
  // The port rejoins from ensureMqttConnection() on the next loop pass.
  APP_DEBUG_PRINTLN("Power: ESP8266 recovery will continue in the normal retry loop");
#endif
}

#endif
