/**
 * @file LoraLink.h
 * @brief E32/AS32 LoRa transport framing, receive service, and power control.
 */
#ifndef LORA_LINK_H
#define LORA_LINK_H

#include <stddef.h>
#include <stdint.h>

#include "../config/AppConfig.h"

enum class LoraPayloadType : uint8_t
{
  StatusTelemetry = 1,
  Command = 2,
  Ack = 3,
  BroadcastCommand = 4,
  SystemTelemetry = 5,
  WakeProbe = 6,  // Mode-1 preamble/probe wakes a Stop-mode node before CMD
  UplinkGrant = 7,  // two-byte addressed permission for one routine uplink
  CommandResult = 8, // routed link: a command reply (CMD_RESULT, command priority)
  TransportFragment = 0xF0,
  TransportFragmentAck = 0xF1,
  TransportUplink = 0xF2,  // One complete node Status or Telemetry frame
};

/** @brief Decoded LoRa frame with source identity and bounded payload buffer. */
struct LoraFrame
{
  LoraPayloadType type;
  uint16_t sourceNodeId;
  uint8_t payload[AppConfig::kCodecBufferSize];
  size_t payloadLength;
  uint16_t previousHop; ///< routed link: neighbour that delivered it (gateway metadata)
  uint8_t hopsUsed;     ///< routed link: radio hops from the origin
};

/** @brief Initialize module pins, serial settings, and link state. */
void initializeLoraLink();
/** @brief Consume incoming UART bytes and advance frame/fragment processing. */
void serviceLoraInput();
/** @brief Query whether a multi-part receive transaction is in progress. @return True while the receiver owns an incomplete transaction. */
bool isLoraReceiveTransactionActive();
/** @brief Check transmit readiness after servicing the radio receive buffer. */
bool loraCanStartTransmission();
/** @brief Check whether the link can safely enter its configured sleep mode. @return True only when no in-flight work requires the radio. */
bool isLoraIdleForPowerDown();
/** @brief Quiesce the radio within a deadline. @param timeoutMs Maximum wait for in-flight work and AUX readiness. @return True if radio sleep preparation succeeded. */
bool prepareLoraForPowerDown(uint32_t timeoutMs);
/** Enter E32 Mode 2; retain UART RX so arming does not discard received data. */
bool prepareLoraForWakeOnRadio(uint32_t timeoutMs);
/** Return from E32 Mode 2 to normal bidirectional Mode 0. */
bool resumeLoraFromWakeOnRadio(uint32_t timeoutMs);
/** Gateway Mode-1 probe followed by the actual command. */
bool sendLoraWakeCommand(LoraPayloadType type, const uint8_t* payload, size_t length);
void forceLoraPowerDownPins();
/** @brief Frame and transmit an application payload, fragmenting when required. @param type Payload classification. @param sourceNodeId Claimed source node identity. @param payload Payload bytes. @param payloadLength Byte count. @return True only after the transport accepts the complete frame. */
bool sendLoraFrame(LoraPayloadType type, uint16_t sourceNodeId, const uint8_t* payload, size_t payloadLength);
/** @brief Retrieve a completed received frame. @param frame Receives frame fields and payload. @return True when a complete frame was available. */
bool receiveLoraFrame(LoraFrame& frame);
/** @brief Print a concise frame diagnostic. @param frame Frame to describe. @param prefix Label placed before the frame details. */
void printLoraFrameSummary(const LoraFrame& frame, const char* prefix);
/** @brief Print current module/link counters and RSSI diagnostics. */
void printLoraDiagnostics();

#if APP_LORA_ROUTING
#include "../routing/RoutingEngine.h"

/** @brief Gateway: send a command to @p target (kBroadcastAddress for all) through the tree. */
bool sendLoraCommandTo(uint16_t target, const uint8_t* payload, size_t length, uint32_t lifetimeMs);
/** @brief The routing engine (neighbours, routes, statistics) for topology reports. */
const Routing::Engine* loraRoutingEngine();
/** @brief Configured LoRa air data rate in bit/s (AS32_AIR_RATE_CODE). */
uint32_t loraAirRateBps();

/** @brief One radio event for the server's Routing tab (gateway traffic topic). */
struct LoraTrafficRecord
{
  uint32_t atMs;
  uint8_t kind;      ///< Routing::EventKind
  uint8_t type;      ///< Routing::MessageType
  uint16_t origin;
  uint16_t sequence;
  uint16_t peer;     ///< previous or next hop
  uint8_t value;     ///< hop count, attempt or ACK status
  uint8_t reason;    ///< Routing::DropReason
  uint16_t target;   ///< final destination: 0 = server (uplinks), 1023 = every node
};
/** @brief A complete delivered message waits for receiveLoraFrame(). */
bool loraInboundPending();
/** @brief Gateway: unpublished traffic records, oldest first. */
size_t loraTrafficRecordCount();
/** @brief Gateway: copy unpublished record @p index (0 = oldest). */
bool peekLoraTrafficRecord(size_t index, LoraTrafficRecord& record);
/** @brief Gateway: discard the @p count oldest records after they were published. */
void dropLoraTrafficRecords(size_t count);
/** @brief Gateway: records overwritten before they were published, since boot. */
uint32_t loraTrafficRecordsLost();

/**
 * @brief Keep the routed link running from any wait.
 *
 * Reads the radio UART, acknowledges and forwards frames and runs the routing
 * timers. Routed builds call it from yield(), so delay() and the modem and MQTT
 * libraries keep the network moving while they wait. Safe to call at any time.
 */
void serviceLoraBackground();

#if APP_ROUTING_BENCH_TOOLS
/**
 * @brief Bench builds: run a debug-console "ignore" command (neighbour filter,
 * bench test plan 1.1). @return false when @p line is not such a command.
 */
bool loraBenchCommand(const char* line);
#endif
#endif

#endif
