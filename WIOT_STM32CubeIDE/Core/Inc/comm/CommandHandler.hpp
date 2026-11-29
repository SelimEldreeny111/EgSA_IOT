#ifndef COMMAND_HANDLER_H
#define COMMAND_HANDLER_H

#include "generated/sensor.pb.h"
#include <stddef.h>
#include <stdint.h>

/** Command IDs shared with the Arduino firmware and the server. */
enum CMD_ID : uint8_t {
  CMD_SET_SAMPLING_PERIOD = 1,
  CMD_SET_TRANSMISSION_PERIOD = 2,
  CMD_SYNC_RTC = 3,
  CMD_GET_TELEMETRY = 4,
  CMD_OPEN_CLOSE_NODE = 5,
  CMD_REMOTE_WAKE = 6,        // REMOTE_WAKE / QUEUED / LORA_WOR lease (power/PowerManager)
  CMD_CLEAR_POWER_RESETS = 7, // direct node only; data=0, nonzero request_id
  CMD_CLEAR_WDT_RESETS = 8,   // direct node only; data=0, nonzero request_id
  CMD_CLEAR_FLASH = 9,        // 9..14: SPI-flash journal (storage/TelemetryArchive)
  CMD_FLASH_STATUS = 10,
  CMD_FLASH_LAST = 11,
  CMD_FLASH_TODAY = 12,
  CMD_FLASH_CANCEL = 13,
  CMD_HISTORY_ACK = 14        // never answered (server-to-node acknowledgement)
};

/** Same reply policy as the Arduino CommandHandler.h. */
constexpr bool shouldSendCommandTelemetryReply(uint32_t commandId, bool ackRepliesEnabled)
{
  return commandId != CMD_HISTORY_ACK && (commandId == CMD_GET_TELEMETRY ||
      commandId == CMD_FLASH_STATUS || commandId == CMD_FLASH_LAST ||
      commandId == CMD_FLASH_TODAY || ackRepliesEnabled);
}

constexpr bool isFlashArchiveCommand(uint32_t commandId)
{
  return commandId >= CMD_CLEAR_FLASH && commandId <= CMD_HISTORY_ACK;
}

/** Apply an ordinary command; returns true only if it took effect. */
bool handleCommand(const CMD_Message &cmd, bool isBroadcastTopic);
/** WAKE needs a low-power profile; the port always rejects it. */
bool handleRemoteWakeCommand(const CMD_Message &cmd, bool isBroadcastTopic);
/** Build the encrypted Telemetry reply (GOSTM data or command ACK). */
bool handleGetTelemetryCommand(const CMD_Message *cmd, uint8_t *payload,
                               size_t &payloadLength, bool commandApplied = true);

#endif
