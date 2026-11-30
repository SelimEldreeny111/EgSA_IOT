/******************************************************************************


 * 
 * @file      IoT_Noded
 * @author    IoT Development Team
 * @version   1.13.0
 * @date      2026-09-12
 * @brief     STM32 sensor-node or LoRa-gateway sketch with RS485 acquisition.
 *
 * @details   This sketch selects a sensor-node or gateway role at build time. It:
 *            - Supports TUF, Supmea, HNDA, and Sondas RS485 sensors
 *            - Sends encrypted telemetry over the selected MQTT or LoRa route
 *            - Handles periodic sampling and transmission cycles
 *            - Provides optional watchdog-safe RTC Standby cycles for LoRa or Wi-Fi nodes
 *            - Provides debug monitoring via hardware serial
 *
 * @section HARDWARE_SETUP
 *   - Debug Interface:  PA3 (RX), PA2 (TX) - SerialMon
 *   - IP modem UART:    PA12 (RX), PA11 (TX) - SerialAT
 *   - RS485 Sensors:    TUF / Supmea / HNDA / Sondas on Serial1
 *
 * @section SYSTEM_ARCHITECTURE
 *   The system operates in a main loop with two primary timed operations:
 *   1. Sensor sampling at configurable intervals (samplingPeriodMs)
 *   2. Telemetry transmission at configurable intervals (transmissionPeriodMs)
 *
 * @section CONFIGURATION
 *   Modify these parameters in application configuration (AppConfig.h):
 *   - MQTT broker address and port
 *   - Sampling and transmission periods
 *   - Topic subscriptions and publications
 *
 * @warning The application AES-CBC frame has no authentication tag. Encryption
 *          alone does not prove the origin or integrity of a received command.
 *
 ******************************************************************************/

/* ================== INCLUDES ================== */
#define APP_LOG_MODULE "APP"
#include "src/platform/DebugLog.h"
#include "src/storage/TelemetryArchive.h"
#include "src/app/IoT_Node.h"
#include "src/app/GatewayApp.h"
#include "src/app/FlowMeterManager.h"
#include "src/app/SensorPollCycle.h"
#include "src/devices/Rs485Bus.h"
#include "src/comm/CommandHandler.h"
#include "src/comm/PacketCodec.h"
#include "src/comm/TelemetryPayload.h"
#include "src/config/AppConfig.h"
#include "src/config/RuntimeConfig.h"
#include "src/config/SerialConfig.h"
#include "src/devices/HndaSensor.h"
#include "src/devices/SondasSensor.h"
#include "src/devices/ValveController.h"
#include "src/platform/Watchdog.h"
#include "src/power/PowerManager.h"
#include "src/radio/LoraLink.h"

/* ==================================== SERIAL ===================================== */
/** @brief Debug UART (RX=PA3, TX=PA2). */
HardwareSerial SerialMon(PA3, PA2);   // Debug interface (RX, TX)

#if APP_HAS_IP_UPLINK
/** @brief IP-modem UART when Wi-Fi or SIM800 is compiled in. */
HardwareSerial SerialAT(PA12, PA11);  // ESP8266/SIM800 modem interface (RX, TX)
#else
// In LoRa-only sensor-node mode, PA12/PA11 belong exclusively to SerialLoRa.
// Keep this unused placeholder away from the LoRa pins because MQTT.cpp still
// references SerialAT at link time even though APP_HAS_IP_UPLINK is disabled.
/** @brief Unused compatibility UART in LoRa-only builds. */
HardwareSerial SerialAT(PB_11, PB_10);
#endif

/** @brief AS32/E32 LoRa module UART. */
HardwareSerial SerialLoRa(AppConfig::kLoraRxPin, AppConfig::kLoraTxPin);
bool g_loraCommandHandledThisPass = false;

#if APP_ROLE == APP_ROLE_SENSOR_NODE && APP_HAS_LORA
#if APP_LORA_COORDINATED
static uint32_t g_loraGrantReceivedMs = 0, g_loraGrantEpoch = 0;
static bool g_loraGrantPending = false;
static uint8_t g_loraRetryReply[AppConfig::kCodecBufferSize];
static size_t g_loraRetryReplyLength = 0;
static unsigned g_loraRetryAttempts = 0;
static void openLoraGrant()
{
  g_loraGrantReceivedMs = millis();
  g_loraGrantEpoch = getEpochTime();
  g_loraGrantPending = true;
}
static bool canUseLoraGrant()
{
  return g_loraGrantPending && millis() - g_loraGrantReceivedMs < 2500U &&
         getEpochTime() - g_loraGrantEpoch <= 3U;
}
#endif
/** @brief Send one correlated telemetry reply and report the LoRa send result. */
static void sendLoraCommandReply(const CMD_Message& cmd, bool applied)
{
  uint8_t payload[AppConfig::kCodecBufferSize];
  size_t length = 0;
  if (!handleGetTelemetryCommand(&cmd, payload, length, applied))
  {
    APP_LOG_ERROR("reply_encode_failed request=%lu", static_cast<unsigned long>(cmd.request_id));
    return;
  }
#if APP_LORA_ROUTING
  // CMD_RESULT: forwarded ahead of routine readings on every hop (design 3.4).
  constexpr LoraPayloadType kReplyType = LoraPayloadType::CommandResult;
#else
  constexpr LoraPayloadType kReplyType = LoraPayloadType::SystemTelemetry;
#endif
  const bool sent = sendLoraFrame(kReplyType, AppConfig::kNodeId, payload, length);
  APP_LOG_EVENT("reply_tx request=%lu command=%s(%lu) source=%u bytes=%lu transport=LoRa local_acceptance=%u server_receipt=unconfirmed",
      static_cast<unsigned long>(cmd.request_id), WiotDebug::commandName(cmd.cmd_id),
      static_cast<unsigned long>(cmd.cmd_id), static_cast<unsigned>(AppConfig::kNodeId),
      static_cast<unsigned long>(length), static_cast<unsigned>(sent));
#if APP_LORA_COORDINATED
  if (!sent && cmd.request_id && !g_loraRetryReplyLength)
  {
    memcpy(g_loraRetryReply, payload, length);
    g_loraRetryReplyLength = length;
    g_loraRetryAttempts = 0;
  }
#endif
  (void)sent;
}

/**
 * @brief Process all complete LoRa command frames currently available.
 *
 * Only direct and broadcast command types are accepted. A direct telemetry
 * request must target this node. The watchdog is serviced between complete
 * frames, not inside a blocked receive or command operation.
 */
void pollLoraCommands()
{
  LoraFrame frame;
  while (receiveLoraFrame(frame))
  {
    // Reaching the next complete frame proves that the prior frame was fully
    // handled. A single blocked command/LoRa operation is intentionally not
    // serviced and will be recovered by the IWDG.
    serviceHardwareWatchdog();
    APP_DEBUG_ONLY(printLoraFrameSummary(frame, "LoRa CMD RX"));

#if APP_LORA_COORDINATED
    if (frame.type == LoraPayloadType::UplinkGrant)
    {
      if (frame.sourceNodeId == AppConfig::kGatewayNodeId && frame.payloadLength == 2 &&
          ((unsigned(frame.payload[0]) << 8) | frame.payload[1]) == AppConfig::kNodeId)
      {
        openLoraGrant();
      }
      continue;
    }
#endif
    const bool isBroadcastCommand = frame.type == LoraPayloadType::BroadcastCommand;
    const bool isDirectCommand = frame.type == LoraPayloadType::Command;
#if APP_LORA_ROUTING
    // The routing core delivers only commands for this node or for everyone;
    // the origin is the gateway's routing address (1..1022).
    const bool fromGateway = true;
#else
    const bool fromGateway = frame.sourceNodeId == AppConfig::kGatewayNodeId;
#endif
    if (!fromGateway || (!isBroadcastCommand && !isDirectCommand))
    {
      APP_DEBUG_PRINTLN("Sensor node ignored non-command LoRa frame");
      continue;
    }

    CMD_Message cmd = CMD_Message_init_zero;
    if (!decodeEncryptedCommandPayload(frame.payload, frame.payloadLength, cmd))
    {
      APP_LOG_ERROR("command_decode_failed transport=LoRa bytes=%lu",
          static_cast<unsigned long>(frame.payloadLength));
      continue;
    }
    APP_LOG_COMMAND_RX("LoRa", cmd, isBroadcastCommand);

    if ((!isBroadcastCommand && cmd.node_id != AppConfig::kNodeId)
#if APP_LORA_COORDINATED
        || isBroadcastCommand
#endif
       ) continue;
    g_loraCommandHandledThisPass = true;
    if (cmd.cmd_id == CMD_HISTORY_ACK) {
      const bool advanced = TelemetryArchive::handle(cmd, isBroadcastCommand);
#if APP_LORA_COORDINATED
      if (advanced) openLoraGrant();
#else
      (void)advanced;
#endif
      continue;
    }
    if (cmd.cmd_id == CMD_GET_TELEMETRY || cmd.cmd_id == CMD_REMOTE_WAKE)
    {
      const bool applied = cmd.cmd_id != CMD_REMOTE_WAKE ||
          handleRemoteWakeCommand(cmd, isBroadcastCommand);
      if (!shouldSendCommandTelemetryReply(cmd.cmd_id, AppConfig::kEnableCommandAckReplies))
      {
        APP_DEBUG_PRINTLN("[CMD] Automatic ACK reply disabled by configuration");
        continue;
      }
      if (!applied && cmd.request_id == 0U) continue;

      sendLoraCommandReply(cmd, applied);
      continue;
    }

    const bool applied = handleCommand(cmd, isBroadcastCommand);
    if (shouldSendCommandTelemetryReply(cmd.cmd_id, AppConfig::kEnableCommandAckReplies) &&
        (cmd.request_id != 0U || cmd.cmd_id == CMD_OPEN_CLOSE_NODE))
    {
      sendLoraCommandReply(cmd, applied);
    }
    else if (!AppConfig::kEnableCommandAckReplies)
      APP_DEBUG_PRINTLN("[CMD] Automatic ACK reply disabled by configuration");
  }
}
#endif

/** @brief Foreground command pump invoked only in receive gaps, never an ISR. */
void serviceNodeCommandsDuringSensorWait()
{
#if APP_HAS_IP_UPLINK
  serviceMqttPriorityCommands();
#endif
#if APP_ROLE == APP_ROLE_SENSOR_NODE && APP_HAS_LORA
  pollLoraCommands();
#endif
}

/* ======================================= SETUP ==================================== */
/** @brief Initialize hardware, application state, transport and power policy.
 * @note Runs once after reset; IWDG is armed before blocking setup operations.
 */
void setup()
{
  initializeValveSafetyPins(); // STBY LOW even on reset-to-Standby early boots.
  // Periodic power mode uses a checksummed reset-to-sleep handoff. This early
  // hook must run before the independent watchdog is armed so the IWDG still
  // protects every active operation without running through long Standby time.
  captureHardwareResetCause(); // Snapshot Standby flag before PowerManager clears it.
#if APP_ENABLE_SERIAL_CONFIG
  const auto configLoad = RuntimeConfig::load();
  __HAL_RCC_PWR_CLK_ENABLE();
  const bool offerConfigWindow = __HAL_PWR_GET_FLAG(PWR_FLAG_SB) == RESET;
  appState().samplingPeriodMs = RuntimeConfig::active().sampleSeconds * 1000UL;
  appState().transmissionPeriodMs = RuntimeConfig::active().transmitSeconds * 1000UL;
#endif
  powerManagerEarlyBoot();

  // Arm the independent hardware watchdog before radio or network setup so a
  // modem/library call that never returns is covered during boot as well.
  initializeHardwareWatchdog();
  serviceHardwareWatchdog(WatchdogStage::Setup);
#if APP_ENABLE_SERIAL_CONFIG
  SerialConfig::begin(offerConfigWindow, configLoad == RuntimeConfig::LoadResult::Invalid);
#endif
#if APP_ROLE == APP_ROLE_LORA_GATEWAY
  gatewaySetup();
#else
  setup_Init();
#endif
  TelemetryArchive::begin();
  initializePowerManagerAfterSetup();
  setRs485CommandService(serviceNodeCommandsDuringSensorWait);
  serviceHardwareWatchdog(WatchdogStage::Setup);
  runHardwareWatchdogSelfTest(WatchdogSelfTestPoint::AfterSetup);
}

/* ================================= LOOP =========================================== */
/**
 * @brief Run one cooperative gateway or sensor-node iteration.
 *
 * A completed iteration is a watchdog progress checkpoint. The sensor-node
 * path polls commands, samples enabled sensors, advances the asynchronous
 * publish state machine, and services the configured power policy.
 */
void loop()
{
  // This checkpoint means the previous Arduino loop iteration completed.
  serviceHardwareWatchdog(WatchdogStage::MainLoop);
  if (SerialConfig::service()) return;
  static bool watchdogMainLoopSelfTestChecked = false;
  if (!watchdogMainLoopSelfTestChecked)
  {
    watchdogMainLoopSelfTestChecked = true;
    runHardwareWatchdogSelfTest(WatchdogSelfTestPoint::MainLoop);
  }
#if APP_ROLE == APP_ROLE_LORA_GATEWAY
  gatewayLoop();
  serviceHardwareWatchdog(WatchdogStage::MainLoop);
  return;
#else
  AppRuntimeState& state = appState();

  // Reachable-idle is CPU Sleep, never Standby. Short foreground passes still
  // service radio/MQTT keepalive and IWDG; RX interrupts or SysTick resume WFI.
  if (WIOT_ACTIVE_VALUE(APP_CONTROLLER_POWER_MODE, powerMode) == APP_COMPONENT_MODE_REMOTE_WAKE)
  {
    servicePowerManager();
    if (!powerManagerShouldRunApplication())
    {
      powerManagerIdleCpu();
      return;
    }
  }

  // Command reception and queued replies are the first foreground work.
  // Queued publishes no longer seize the UART or disable TinyGSM reception.
  g_loraCommandHandledThisPass = false;
#if APP_ROLE == APP_ROLE_SENSOR_NODE && APP_HAS_LORA
  pollLoraCommands();
#if APP_LORA_COORDINATED
  if (canUseLoraGrant() && g_loraRetryReplyLength && !g_loraCommandHandledThisPass)
  {
    g_loraGrantPending = false;
    g_loraCommandHandledThisPass = true;
    const bool sent = sendLoraFrame(LoraPayloadType::SystemTelemetry, AppConfig::kNodeId,
        g_loraRetryReply, g_loraRetryReplyLength);
    if (sent || ++g_loraRetryAttempts >= 2U) g_loraRetryReplyLength = 0;
  }
#endif
#endif
#if APP_HAS_IP_UPLINK
  beginMqttCommandPriorityPass();
  ensureMqttConnection();
  serviceMqttPriorityCommands();
  asyncPublishStep(); // correlated replies precede routine sensor/status work
#endif

  TelemetryArchive::step();
  const bool allowSensorWork = powerManagerAllowsSensorWork();
  bool commandPriority = g_loraCommandHandledThisPass;
#if APP_HAS_IP_UPLINK
  commandPriority = commandPriority || mqttCommandWorkPending();
#endif
  static SensorPollCycle sensorCycle;
  const uint32_t scheduleNowMs = millis();
  if (allowSensorWork && !commandPriority &&
      sensorCycle.shouldBegin(scheduleNowMs - state.lastReadMs >= state.samplingPeriodMs,
                             scheduleNowMs - state.lastSendMs >= state.transmissionPeriodMs))
  {
    state.lastReadMs = millis();
    refreshBatteryVoltage();
    if (AppConfig::kEnableBatteryMonitor)
    {
      APP_DEBUG_PRINT("Battery ADC reading: ");
      APP_DEBUG_PRINT(state.batteryVoltage, 2);
      APP_DEBUG_PRINTLN(" V (encoded in Status/Telemetry)");
    }
    APP_LOG_INFO("sample_begin epoch=%lu sensor_mask=0x%X srate_ms=%lu stran_ms=%lu",
        static_cast<unsigned long>(getEpochTime()), static_cast<unsigned>(state.sensorMask),
        static_cast<unsigned long>(state.samplingPeriodMs), static_cast<unsigned long>(state.transmissionPeriodMs));
    sensorCycle.begin();
  }

  // Exactly one enabled sensor per pass; RX is serviced between every sensor
  // and in rate-limited Modbus wait gaps. Never publish a half-finished cycle.
  const bool samplingWasActive = sensorCycle.active();
  if (allowSensorWork && !commandPriority && sensorCycle.active())
  {
    const auto sensor = sensorCycle.next(AppConfig::kEnableTufSensor,
        AppConfig::kEnableSupmeaSensor, AppConfig::kEnableHndaSensor,
        AppConfig::kEnableSondasSensor);
    switch (sensor)
    {
      case SensorPollCycle::Sensor::Tuf:
        serviceHardwareWatchdog(WatchdogStage::FlowMeterRead);
        sampleTufFlowMeter();
        break;
      case SensorPollCycle::Sensor::Supmea:
        serviceHardwareWatchdog(WatchdogStage::FlowMeterRead);
        sampleSupmeaFlowMeter();
        break;
      case SensorPollCycle::Sensor::Hnda: {
        serviceHardwareWatchdog(WatchdogStage::HndaRead);
        const HndaSensorData data = readHndaSensor();
        updateHndaMetrics(data); APP_DEBUG_ONLY(printHndaSensorData(data));
        break;
      }
      case SensorPollCycle::Sensor::Sondas: {
        serviceHardwareWatchdog(WatchdogStage::SondasRead);
        const SondasSensorData data = readSondasSensor();
        updateSondasMetrics(data); APP_DEBUG_ONLY(printSondasSensorData(data));
        break;
      }
      case SensorPollCycle::Sensor::None: break;
    }
    sensorCycle.completed();
    (void)sensorCycle.next(AppConfig::kEnableTufSensor, AppConfig::kEnableSupmeaSensor,
        AppConfig::kEnableHndaSensor, AppConfig::kEnableSondasSensor);
    serviceHardwareWatchdog();
  }
  // A partial multi-sensor snapshot must finish even when its start deadline
  // was already consumed. Commands still take priority between sensor reads.
  if (samplingWasActive && !sensorCycle.active()) {
    APP_LOG_INFO("sample_complete epoch=%lu tuf_valid=%u supmea_valid=%u rtc_trusted=%u",
        static_cast<unsigned long>(getEpochTime()), state.tufFlow.liveDataValid,
        state.supmeaFlow.liveDataValid, isRtcTrusted());
    TelemetryArchive::capture();
  }
  notifyPowerManagerSensorCycle(sensorCycle.active());

  commandPriority = g_loraCommandHandledThisPass;
#if APP_HAS_IP_UPLINK
  commandPriority = commandPriority || mqttCommandWorkPending();
#endif
  // Only complete sensor snapshots are eligible for a routine Status send.
  if (allowSensorWork &&
#if APP_LORA_COORDINATED && APP_HAS_LORA
      canUseLoraGrant() &&
#endif
      !sensorCycle.active() && !commandPriority && !TelemetryArchive::writePending() && !isAsyncPublishBusy() &&
      (millis() - state.lastSendMs >= state.transmissionPeriodMs))
  {
#if APP_HAS_LORA
    uint8_t payload[AppConfig::kCodecBufferSize];
    size_t payloadLength = 0;
    serviceHardwareWatchdog(WatchdogStage::LoraTransmit);
#if APP_LORA_COORDINATED
    g_loraGrantPending = false;
#endif
    const bool telemetryDelivered =
        buildEncryptedStatusPayload(payload, sizeof(payload), payloadLength) &&
        sendLoraFrame(
            LoraPayloadType::StatusTelemetry,
            AppConfig::kNodeId,
            payload,
            payloadLength);
    if (telemetryDelivered)
    {
      APP_LOG_EVENT("status_tx node=%u bytes=%lu stage=lora_transport_accepted server_receipt=unconfirmed",
          AppConfig::kNodeId, static_cast<unsigned long>(payloadLength));
    }
    else
    {
      APP_LOG_ERROR("status_tx_failed node=%u bytes=%lu", AppConfig::kNodeId, static_cast<unsigned long>(payloadLength));
    }
    notifyPowerManagerTelemetryResult(telemetryDelivered);
#if APP_LORA_COORDINATED
    if (telemetryDelivered)
#endif
      state.lastSendMs = millis();
#else
    if (triggerAsyncPublish())
    {
      state.lastSendMs = millis();
    }
    else
    {
      // MQTT is not ready yet. Schedule the next attempt instead of printing
      // this failure on every loop iteration.
      state.lastSendMs = millis();
    }
#endif
    sensorCycle.reportAttempted();
    serviceHardwareWatchdog();
  }

#if APP_HAS_IP_UPLINK
  // Catch commands that arrived during sampling before sending routine data.
  serviceMqttPriorityCommands();
  asyncPublishStep();
  const AsyncPublishResult publishResult = takeAsyncPublishResult();
  if (publishResult != AsyncPublishResult::None)
  {
    notifyPowerManagerTelemetryResult(
        publishResult == AsyncPublishResult::Success);
  }
#endif

#if APP_HAS_LORA
  static uint32_t s_lastLoraDiagnosticsMs = 0U;
  if (millis() - s_lastLoraDiagnosticsMs >= AppConfig::kLoraDiagnosticsPeriodMs)
  {
    s_lastLoraDiagnosticsMs = millis();
    APP_DEBUG_ONLY(printLoraDiagnostics());
  }
#endif
  // Bulk is deliberately last: at most one packet, with server-persistence ACK.
  if (!g_loraCommandHandledThisPass &&
#if APP_LORA_COORDINATED && APP_HAS_LORA
      canUseLoraGrant() &&
#endif
      !sensorCycle.active() && !isAsyncPublishBusy()
#if APP_HAS_IP_UPLINK
      && !mqttCommandWorkPending()
#endif
      ) {
    uint8_t archived[AppConfig::kCodecBufferSize];
    size_t archivedLength=0;
    if (TelemetryArchive::packet(archived,sizeof(archived),archivedLength)) {
#if APP_HAS_LORA
#if APP_LORA_COORDINATED
      g_loraGrantPending = false;
#endif
      const bool sent=sendLoraFrame(LoraPayloadType::SystemTelemetry,AppConfig::kNodeId,archived,archivedLength);
#else
      const bool sent=publishMqttPayload(kMqttPublishTopicTlm,archived,archivedLength);
#endif
      TelemetryArchive::published(sent);
    }
  }
  servicePowerManager();
  serviceHardwareWatchdog(WatchdogStage::MainLoop);
  powerManagerIdleCpu();
#endif
}

/* =============================================================================
 * END OF FILE - IoT_Node_Encrypted.ino
 * ============================================================================= */
