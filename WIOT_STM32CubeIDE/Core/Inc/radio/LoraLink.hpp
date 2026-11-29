#ifndef LORA_LINK_H
#define LORA_LINK_H

#include <stddef.h>
#include <stdint.h>

#include "config/AppConfig.hpp"

enum class LoraPayloadType : uint8_t
{
  StatusTelemetry = 1,
  Command = 2,
  Ack = 3,
  BroadcastCommand = 4,
  SystemTelemetry = 5,
  WakeProbe = 6,  // Mode-1 wake probe sent by an Arduino WOR gateway before a command
  UplinkGrant = 7,  // two-byte addressed permission for one routine uplink (coordinated mode)
  TransportFragment = 0xF0,
  TransportFragmentAck = 0xF1,
  TransportUplink = 0xF2,  // one complete node Status or Telemetry frame (single-frame uplink)
};

struct LoraFrame
{
  LoraPayloadType type;
  uint16_t sourceNodeId;
  uint8_t payload[AppConfig::kCodecBufferSize]; // 640 B, same as the Arduino
  size_t payloadLength;
};

void initializeLoraLink();
void serviceLoraInput();
bool isLoraReceiveTransactionActive();
/** Check transmit readiness after servicing the radio receive buffer (Arduino). */
bool loraCanStartTransmission();
bool sendLoraFrame(LoraPayloadType type, uint16_t sourceNodeId, const uint8_t* payload, size_t payloadLength);
bool receiveLoraFrame(LoraFrame& frame);
void printLoraFrameSummary(const LoraFrame& frame, const char* prefix);
void printLoraDiagnostics();

/* Low-power support (Arduino LoraLink.h): idle check, Mode 3 power-down,
 * Mode 2 wake-on-radio and back, gateway Mode-1 wake transmission. */
bool isLoraIdleForPowerDown();
bool prepareLoraForPowerDown(uint32_t timeoutMs);
bool prepareLoraForWakeOnRadio(uint32_t timeoutMs);
bool resumeLoraFromWakeOnRadio(uint32_t timeoutMs);
/** Gateway command downlink; with APP_LORA_GATEWAY_WOR_TX a Mode-1 probe precedes it. */
bool sendLoraWakeCommand(LoraPayloadType type, const uint8_t* payload, size_t length);
void forceLoraPowerDownPins();

#endif
