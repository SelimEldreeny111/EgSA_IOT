#ifndef WIOT_MQTT_NODE_HPP
#define WIOT_MQTT_NODE_HPP

#include <cstddef>
#include <cstdint>

/**
 * Direct-MQTT sensor node (APP_UPLINK_MQTT_DIRECT): port of the node half of the
 * Arduino src/comm/MQTT.cpp, with the same function names and behaviour.
 * Topics: wiot/<company>/<region>/<node>/status (Status), /data (command replies
 * and history), commands on /<node>/cmd and /broadcast. Command replies are
 * queued ahead of routine Status (PriorityPublishQueue) and a pass that handled
 * a command never sends Status.
 */
enum class AsyncPublishResult : uint8_t
{
  None,
  Success,
  Failure,
};

void initializeMqttTransport();
void initializeMqttClient();
bool ensureMqttConnection();
void mqttLoop();
bool publishMqttPayload(const char *topic, const uint8_t *payload, size_t payloadLength);
bool triggerAsyncPublish();
void asyncPublishStep();
bool isAsyncPublishBusy();
AsyncPublishResult takeAsyncPublishResult();
void beginMqttCommandPriorityPass();
void serviceMqttPriorityCommands();
bool mqttCommandWorkPending();
bool prepareMqttTransportForPowerDown(uint32_t timeoutMs);
void restoreMqttTransportAfterPowerDownAbort();

extern const char kMqttNodeStatusTopic[];
extern const char kMqttNodeDataTopic[];
extern const char kMqttNodeCommandTopic[];

#endif
