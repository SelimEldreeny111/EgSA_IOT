/**
 * @file GatewayMqtt.hpp
 * @brief Gateway side of the Arduino MQTT.cpp, on the port's EspAtMqttClient.
 *
 * Same contract as the Arduino gateway:
 *  - QoS 1 subscriptions to wiot/<company>/<region>/+/cmd, .../broadcast and
 *    .../+/receipt; the session counts as ready only after the SUBACK.
 *  - Commands are validated, de-duplicated (120 s), superseded like the server
 *    does, queued, and reported as Gateway_Delivery events on
 *    .../gateway/<id>/event; the radio scheduler (GatewayApp) sends them.
 *  - Server receipts on .../<node>/receipt release correlated replies.
 * Function names follow the Arduino, so GatewayApp.cpp mirrors its source.
 */
#ifndef WIOT_GATEWAY_MQTT_HPP
#define WIOT_GATEWAY_MQTT_HPP

#include "comm/GatewayDelivery.hpp"
#include "config/AppConfig.hpp"

#include <cstddef>
#include <cstdint>

#if APP_ROLE == APP_ROLE_LORA_GATEWAY
/** Modem reset, MQTT identity (<client>-gateway-<id>) and the three topics. */
void initializeGatewayMqtt();
/** Join/reconnect when due; true only when connected and subscribed (ready). */
bool ensureMqttConnection();
/** Modem receive, deferred PUBACKs and keepalive (Arduino mqttLoop()). */
void mqttLoop();
/** Receive and queue commands/receipts without any modem write (radio windows). */
void serviceGatewayMqttIntake();
/** Incremented each time the MQTT session becomes ready. */
uint32_t mqttConnectionGeneration();
/** Publish one encrypted payload; false if not ready or the modem write failed. */
bool publishMqttPayload(const char *topic, const uint8_t *payload, size_t length);
/** True while a command waits for the radio scheduler. */
bool mqttCommandWorkPending();
/** True while the modem client is inside an AT/TCP operation. */
bool isAsyncPublishBusy();
#endif

#endif
