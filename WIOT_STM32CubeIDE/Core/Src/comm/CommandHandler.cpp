#define APP_LOG_MODULE "CMD"
#include "platform/DebugLog.hpp"
#include "comm/CommandHandler.hpp"

#include "app/AppState.hpp"
#include "comm/CommandReplayCache.hpp"
#include "comm/PacketCodec.hpp"
#include "comm/SensorPayloadMapper.hpp"
#include "config/AppConfig.hpp"
#include "devices/Rtc.hpp"
#include "devices/ValveController.hpp"
#include "platform/PowerResetCounter.hpp"
#include "platform/Watchdog.hpp"
#include "platform/WatchdogResetCounter.hpp"
#include "power/PowerManager.hpp"
#include "storage/TelemetryArchive.hpp"
#include "platform/Stm32Platform.hpp"

#include <string.h>

namespace
{
CommandReplayCache ordinaryCommands;

/** Arduino SRATE/STRAN handling: same range check and messages. */
bool setPeriod(uint32_t &periodMs, uint64_t seconds, const char *invalidText, const char *newText)
{
  (void)invalidText; // used only by the debug build
  (void)newText;
  if (seconds < AppConfig::kMinimumRateSeconds || seconds > AppConfig::kMaximumRateSeconds)
  {
    APP_DEBUG_PRINT(invalidText);
    APP_DEBUG_PRINT(static_cast<unsigned long>(AppConfig::kMinimumRateSeconds));
    APP_DEBUG_PRINTLN(" seconds; maximum is 86400 seconds");
    return false;
  }
  periodMs = static_cast<uint32_t>(seconds) * 1000UL;
  APP_DEBUG_PRINT(newText);
  APP_DEBUG_PRINT(static_cast<unsigned long>(seconds));
  APP_DEBUG_PRINTLN(" sec");
  return true;
}
}

bool handleRemoteWakeCommand(const CMD_Message &cmd, bool isBroadcastTopic)
{
  if (cmd.cmd_id != CMD_REMOTE_WAKE || (!isBroadcastTopic && cmd.node_id != AppConfig::kNodeId))
  {
    APP_LOG_EVENT_WARN("WAKE rejected: command/node mismatch");
    return false;
  }
  const bool accepted = requestRemoteWake(cmd.cmd_data, cmd.request_id);
  APP_LOG_EVENT("result request=%lu command=WAKE hold_seconds=%s outcome=%s",
      static_cast<unsigned long>(cmd.request_id), WiotDebug::Decimal64(cmd.cmd_data).text,
      accepted ? "accepted" : "rejected");
  return accepted;
}

bool handleCommand(const CMD_Message &cmd, bool isBroadcastTopic)
{
  AppRuntimeState &state = appState();
  // Arduino: the "received" event is logged by the transport (APP_LOG_COMMAND_RX).
  if (!isBroadcastTopic && cmd.node_id != AppConfig::kNodeId)
  {
    APP_LOG_EVENT_WARN("command_rejected request=%lu reason=not_for_this_node local=%u",
        static_cast<unsigned long>(cmd.request_id), static_cast<unsigned>(AppConfig::kNodeId));
    return false;
  }

  if (TelemetryArchive::command(cmd.cmd_id))
  {
    // Storage commands bypass the ordinary replay cache (Arduino CommandHandler).
    const bool accepted = TelemetryArchive::handle(cmd, isBroadcastTopic);
    APP_LOG_EVENT("result request=%lu command=%s outcome=%s",
        static_cast<unsigned long>(cmd.request_id), WiotDebug::commandName(cmd.cmd_id),
        accepted ? "accepted" : "rejected");
    return accepted;
  }

  bool applied = false;
  const auto match = ordinaryCommands.lookup(cmd.request_id, cmd.node_id, cmd.cmd_id,
                                            cmd.cmd_data, isBroadcastTopic, applied);
  if (match != CommandReplayCache::Missing)
  {
    APP_DEBUG_PRINTLN(match == CommandReplayCache::Duplicate
        ? "Duplicate command: reply with original result; no repeated effect"
        : "Command rejected: request ID reused for different intent");
    APP_LOG_EVENT("replay request=%lu match=%s original_result=%s",
        static_cast<unsigned long>(cmd.request_id),
        match == CommandReplayCache::Duplicate ? "duplicate" : "conflicting_intent",
        applied ? "accepted" : "rejected");
    return match == CommandReplayCache::Duplicate && applied;
  }

  APP_DEBUG_PRINTLN(isBroadcastTopic ? " Broadcast command accepted" : " Direct node command accepted");

  switch (cmd.cmd_id)
  {
    case CMD_SET_SAMPLING_PERIOD:
      APP_DEBUG_PRINTLN("CMD: SET_SAMPLING_PERIOD");
      applied = setPeriod(state.samplingPeriodMs, cmd.cmd_data,
                          " Invalid sampling period. Minimum is ", "New Sampling Period: ");
      break;

    case CMD_SET_TRANSMISSION_PERIOD:
      APP_DEBUG_PRINTLN("CMD: SET_TRANSMISSION_PERIOD");
      applied = setPeriod(state.transmissionPeriodMs, cmd.cmd_data,
                          " Invalid transmission period. Minimum is ", "New Transmission Period: ");
      break;

    case CMD_SYNC_RTC:
      APP_DEBUG_PRINTLN("CMD: SYNC_RTC");
      if (cmd.cmd_data > UINT32_MAX)
      {
        APP_LOG_EVENT_WARN("STIME rejected: epoch exceeds the 32-bit RTC range");
        break;
      }
      markHardwareWatchdogStage(WatchdogStage::RtcSynchronization);
      if (!syncRTCFromEpoch(static_cast<uint32_t>(cmd.cmd_data)))
      {
        APP_LOG_ERROR("STIME failed; clock was not marked trusted");
        break;
      }
      state.lastTimestamp = getEpochTime();
      applied = true;
      APP_DEBUG_PRINT("RTC synced to epoch: ");
      APP_DEBUG_PRINTLN(static_cast<unsigned long>(state.lastTimestamp));
      break;

    case CMD_OPEN_CLOSE_NODE:
      APP_DEBUG_PRINTLN("CMD: OPEN_CLOSE_NODE");
      if (cmd.cmd_data != 0U && cmd.cmd_data != 1U)
      {
        APP_DEBUG_PRINTLN(" Invalid node status! Use 0=close/off, 1=open/on");
        break;
      }
      applied = commandValve(cmd.cmd_data == 1U); // bounded TB6612FNG pulse (Arduino)
      break;

    case CMD_CLEAR_POWER_RESETS:
    case CMD_CLEAR_WDT_RESETS:
      if (isBroadcastTopic || cmd.cmd_data != 0U || cmd.request_id == 0U)
      {
        APP_LOG_EVENT_WARN("Counter clear rejected: direct node, data=0 and request_id required");
        break;
      }
      markHardwareWatchdogStage(WatchdogStage::ResetCounterStorage);
      applied = cmd.cmd_id == CMD_CLEAR_POWER_RESETS ? PowerResetCounter::clear()
                                                     : WatchdogResetCounter::clear();
      APP_DEBUG_PRINTLN(applied ? "Reset counter cleared and verified"
                                : "Counter clear FAILED; previous RAM count retained");
      break;

    default:
      APP_DEBUG_PRINTLN(" Unknown CMD ID");
      break;
  }

  APP_LOG_EVENT("result request=%lu command=%s outcome=%s srate_ms=%lu stran_ms=%lu valve=%u",
      static_cast<unsigned long>(cmd.request_id), WiotDebug::commandName(cmd.cmd_id),
      applied ? "applied" : "rejected", static_cast<unsigned long>(state.samplingPeriodMs),
      static_cast<unsigned long>(state.transmissionPeriodMs), state.nodeStatus);
  ordinaryCommands.remember(cmd.request_id, cmd.node_id, cmd.cmd_id, cmd.cmd_data,
                            isBroadcastTopic, applied);
  return applied;
}

bool handleGetTelemetryCommand(const CMD_Message *cmd, uint8_t *payload, size_t &payloadLength,
                               bool commandApplied)
{
  AppRuntimeState &state = appState();
  state.lastTimestamp = getEpochTime();
  refreshBatteryVoltage();

  Telemetry tlm = Telemetry_init_zero;
  tlm.node_id = AppConfig::kNodeId;
  tlm.timestamp = state.lastTimestamp;
  tlm.sampling_rate = state.samplingPeriodMs;
  tlm.Transmission_rate = state.transmissionPeriodMs;
  populateSensorPayloadFields(tlm, state);
  // Acceptance of WAKE, not a fresh sample (Arduino handleGetTelemetryCommand).
  tlm.wake_command_ack = commandApplied && cmd != nullptr && cmd->cmd_id == CMD_REMOTE_WAKE;
  tlm.wake_request_id = tlm.wake_command_ack ? powerManagerWakeRequestId() : 0U;
  if (cmd != nullptr && cmd->request_id != 0U)
  {
    tlm.command_ack_request_id = cmd->request_id;
    tlm.command_ack_cmd_id = cmd->cmd_id;
    tlm.command_ack_success = commandApplied;
  }
  // Memory/history decoration (Arduino TelemetryArchive::reply); with the
  // flash disabled it reports flash_log state 0 for commands 9..13.
  if (cmd != nullptr) TelemetryArchive::reply(*cmd, tlm, commandApplied);

  if (!encodeEncryptedMessage(Telemetry_fields, &tlm, payload, AppConfig::kCodecBufferSize, payloadLength))
  {
    APP_LOG_ERROR(" Telemetry encode FAILED");
    return false;
  }
  APP_LOG_EVENT("reply_ready request=%lu command=%s result=%s epoch=%lu bytes=%lu sensor_mask=0x%X flash=%u history=%u",
      static_cast<unsigned long>(cmd ? cmd->request_id : 0U),
      cmd ? WiotDebug::commandName(cmd->cmd_id) : "GOSTM",
      tlm.command_ack_success ? "accepted" : "no_success_ack",
      static_cast<unsigned long>(tlm.timestamp), static_cast<unsigned long>(payloadLength),
      static_cast<unsigned>(tlm.sensor_mask), tlm.has_flash_log, tlm.has_history);
  return true; // Arduino: reply bytes are printed by logReplyData() in the encoder
}
