#define APP_LOG_MODULE "APP"
#include "platform/DebugLog.hpp"
#include "app/Application.hpp"

#include "app/AppState.hpp"
#include "app/FlowMeterManager.hpp"
#include "app/SensorPollCycle.hpp"
#include "app/GatewayApp.hpp"
#include "comm/CommandHandler.hpp"
#include "comm/PacketCodec.hpp"
#include "comm/TelemetryPayload.hpp"
#include "config/AppConfig.hpp"
#include "devices/BatteryMonitor.hpp"
#include "devices/FlowMeter.hpp"
#include "devices/Rtc.hpp"
#include "devices/ValveController.hpp"
#include "devices/SoilMoistureTemperatureEcSensor.hpp"
#include "devices/SoilMoistureTemperatureSensor.hpp"
#include "generated/sensor.pb.h"
#include "platform/Watchdog.hpp"
#include "devices/ModbusRtuMaster.hpp"
#include "platform/Stm32Platform.hpp"
#include "power/PowerManager.hpp"
#include "radio/LoraLink.hpp"
#include "comm/MqttNode.hpp"
#include "config/RuntimeConfig.hpp"
#include "storage/TelemetryArchive.hpp"

#include <cstring>

namespace
{
#if APP_ROLE == APP_ROLE_SENSOR_NODE
bool g_loraCommandHandledThisPass = false;

#if APP_HAS_LORA
#if APP_LORA_COORDINATED
/* Arduino coordinated mode: routine uplinks (Status, history, a retried reply)
 * are sent only inside a fresh grant addressed to this node. */
uint32_t g_loraGrantReceivedMs = 0U;
uint32_t g_loraGrantEpoch = 0U;
bool g_loraGrantPending = false;
uint8_t g_loraRetryReply[AppConfig::kCodecBufferSize];
size_t g_loraRetryReplyLength = 0U;
unsigned g_loraRetryAttempts = 0U;

void openLoraGrant()
{
  g_loraGrantReceivedMs = Platform::millis();
  g_loraGrantEpoch = getEpochTime();
  g_loraGrantPending = true;
}

bool canUseLoraGrant()
{
  return g_loraGrantPending && Platform::millis() - g_loraGrantReceivedMs < 2500U &&
         getEpochTime() - g_loraGrantEpoch <= 3U;
}
#endif

/** Arduino sendLoraCommandReply(): one correlated reply and its LoRa result. */
void sendLoraCommandReply(const CMD_Message &cmd, bool applied)
{
  uint8_t payload[AppConfig::kCodecBufferSize]{};
  size_t length = 0U;
  if (!handleGetTelemetryCommand(&cmd, payload, length, applied))
  {
    APP_LOG_ERROR("reply_encode_failed request=%lu", static_cast<unsigned long>(cmd.request_id));
    return;
  }
  const bool sent = sendLoraFrame(LoraPayloadType::SystemTelemetry, AppConfig::kNodeId, payload, length);
  APP_LOG_EVENT("reply_tx request=%lu command=%s(%lu) source=%u bytes=%lu transport=LoRa local_acceptance=%u server_receipt=unconfirmed",
      static_cast<unsigned long>(cmd.request_id), WiotDebug::commandName(cmd.cmd_id),
      static_cast<unsigned long>(cmd.cmd_id), static_cast<unsigned>(AppConfig::kNodeId),
      static_cast<unsigned long>(length), static_cast<unsigned>(sent));
#if APP_LORA_COORDINATED
  if (!sent && cmd.request_id && !g_loraRetryReplyLength)
  {
    memcpy(g_loraRetryReply, payload, length);
    g_loraRetryReplyLength = length;
    g_loraRetryAttempts = 0U;
  }
#endif
  (void)sent;
}

/** Port of the Arduino pollLoraCommands(): every complete command frame. */
void pollLoraCommands()
{
  LoraFrame frame{};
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
      if (frame.sourceNodeId == AppConfig::kGatewayNodeId && frame.payloadLength == 2U &&
          ((unsigned(frame.payload[0]) << 8) | frame.payload[1]) == AppConfig::kNodeId)
      {
        openLoraGrant();
      }
      continue;
    }
#endif
    const bool broadcast = frame.type == LoraPayloadType::BroadcastCommand;
    const bool direct = frame.type == LoraPayloadType::Command;
    if (frame.sourceNodeId != AppConfig::kGatewayNodeId || (!broadcast && !direct))
    {
      APP_DEBUG_PRINTLN("Sensor node ignored non-command LoRa frame");
      continue;
    }

    CMD_Message command = CMD_Message_init_zero;
    if (!decodeEncryptedCommandPayload(frame.payload, frame.payloadLength, command))
    {
      APP_LOG_ERROR("command_decode_failed transport=LoRa bytes=%lu",
          static_cast<unsigned long>(frame.payloadLength));
      continue;
    }
    APP_LOG_COMMAND_RX("LoRa", command, broadcast);

    if ((!broadcast && command.node_id != AppConfig::kNodeId)
#if APP_LORA_COORDINATED
        || broadcast
#endif
       ) continue;
    g_loraCommandHandledThisPass = true;
    if (command.cmd_id == CMD_HISTORY_ACK)
    {
      // Server persistence ACK for a history record: never answered.
      const bool advanced = TelemetryArchive::handle(command, broadcast);
#if APP_LORA_COORDINATED
      if (advanced) openLoraGrant();
#else
      (void)advanced;
#endif
      continue;
    }

    if (command.cmd_id == CMD_GET_TELEMETRY || command.cmd_id == CMD_REMOTE_WAKE)
    {
      const bool applied = command.cmd_id != CMD_REMOTE_WAKE ||
                           handleRemoteWakeCommand(command, broadcast);
      if (!shouldSendCommandTelemetryReply(command.cmd_id, AppConfig::kEnableCommandAckReplies))
      {
        APP_DEBUG_PRINTLN("[CMD] Automatic ACK reply disabled by configuration");
        continue;
      }
      if (!applied && command.request_id == 0U) continue;
      sendLoraCommandReply(command, applied);
      continue;
    }

    const bool applied = handleCommand(command, broadcast);
    if (shouldSendCommandTelemetryReply(command.cmd_id, AppConfig::kEnableCommandAckReplies) &&
        (command.request_id != 0U || command.cmd_id == CMD_OPEN_CLOSE_NODE))
    {
      sendLoraCommandReply(command, applied);
    }
    else if (!AppConfig::kEnableCommandAckReplies)
    {
      APP_DEBUG_PRINTLN("[CMD] Automatic ACK reply disabled by configuration");
    }
  }
}
#endif

/** Arduino setup_Init(): BOOT event, 1 s settle, watchdog/reset-counter report. */
void WiotDebug_bootEvent()
{
#if APP_ENABLE_DEBUG
  ::WiotDebug::event("BOOT", "INFO", "boot role=SENSOR node=%u topics=%s debug=%s raw_frames=%u command_ack=%u",
      AppConfig::kNodeId, kMqttCompanyTopicPrefix, APP_DEBUG_LITE ? "LITE" : "FULL",
      APP_DEBUG_FULL_ENABLED && APP_DEBUG_RAW_FRAMES, APP_ENABLE_COMMAND_ACK_REPLIES);
#endif
  watchdogDelay(1000);
  reportHardwareWatchdogStatus();
}

/** Foreground command pump invoked only in Modbus receive gaps, never an ISR. */
void serviceNodeCommandsDuringSensorWait()
{
#if APP_HAS_IP_UPLINK
  serviceMqttPriorityCommands();
#endif
#if APP_HAS_LORA
  serviceLoraInput();
  pollLoraCommands();
#endif
}

void sensorNodeSetup()
{
#if !APP_ENABLE_SERIAL_CONFIG
  APP_DEBUG_BEGIN(115200U); // otherwise SerialConfig::begin() opened the debug UART
#endif
  WiotDebug_bootEvent();
  APP_DEBUG_PRINTLN("===============      Setup Initialization     ================");
  APP_DEBUG_PRINTLN("==============================================================");
  APP_DEBUG_PRINTLN("\n=========== EgSA IOT Water Monitoring project  =============");
  // Port only: shows whether the 25 MHz crystal started (bench check).
  APP_DEBUG_PRINTLN(g_clockUsesHsiFallback ? "Clock: HSI fallback (25 MHz HSE failed to start)"
                                           : "Clock: 25 MHz HSE, 84 MHz SYSCLK");

  initializeValveController(); // node_status from the persisted command (Arduino setup_Init order)
  AppRuntimeState &state = appState();
  refreshEnabledSensorSummary();
  initializeBatteryMonitor();
  refreshBatteryVoltage();
  APP_DEBUG_PRINT("Battery voltage: "); APP_DEBUG_PRINT(state.batteryVoltage, 2); APP_DEBUG_PRINTLN(" V");
  Platform::watchdogRefresh();

  initializeRtc();
  if (!isRtcTimeSet())
  {
    setRtcEpoch(AppConfig::kDefaultRtcEpoch);
    APP_DEBUG_PRINTLN("RTC initial time set to 2024-01-01 00:00:00");
  }
  else
  {
    printRtcDateTime();
  }

  Platform::watchdogRefresh();
#if APP_HAS_LORA
  initializeLoraLink();
#else
  // Direct-MQTT node (Arduino setup_Init): modem reset, network join, MQTT session.
  initializeMqttTransport();
  if (!ensureMqttConnection())
    APP_LOG_ERROR("Network initialization failed, entering safe mode.");
  initializeMqttClient();
#endif
  Platform::gpioWrite(AppConfig::kRs485DirectionPin, GPIO_PIN_RESET);

  APP_DEBUG_PRINTLN("==============================================================");
  APP_DEBUG_PRINTLN("=== RS485 sensors: TUF / Supmea / HNDA / Sondas =============");
  APP_DEBUG_PRINTLN("==============================================================");
  APP_DEBUG_PRINT("TUF polling: ");
  APP_DEBUG_PRINTLN(AppConfig::kEnableTufSensor ? "ENABLED" : "DISABLED");
  if (AppConfig::kEnableTufSensor)
  {
    APP_DEBUG_PRINT("  Modbus address: ");
    APP_DEBUG_PRINTLN(static_cast<unsigned>(AppConfig::kTufModbusAddress));
  }
  APP_DEBUG_PRINT("HNDA polling: ");
  APP_DEBUG_PRINTLN(AppConfig::kEnableHndaSensor ? "ENABLED" : "DISABLED");
  if (AppConfig::kEnableHndaSensor)
  {
    APP_DEBUG_PRINT("  Modbus address: ");
    APP_DEBUG_PRINTLN(static_cast<unsigned>(AppConfig::kHndaModbusAddress));
  }
  APP_DEBUG_PRINT("Supmea polling: ");
  APP_DEBUG_PRINTLN(AppConfig::kEnableSupmeaSensor ? "ENABLED" : "DISABLED");
  if (AppConfig::kEnableSupmeaSensor)
  {
    APP_DEBUG_PRINT("  Modbus address: ");
    APP_DEBUG_PRINTLN(static_cast<unsigned>(AppConfig::kSupmeaSensorModbusAddress));
  }
  APP_DEBUG_PRINT("Sondas polling: ");
  APP_DEBUG_PRINTLN(AppConfig::kEnableSondasSensor ? "ENABLED" : "DISABLED");
  if (AppConfig::kEnableSondasSensor)
  {
    APP_DEBUG_PRINT("  Modbus address: ");
    APP_DEBUG_PRINTLN(static_cast<unsigned>(AppConfig::kSondasModbusAddress));
  }

  if (AppConfig::kEnableTufSensor || AppConfig::kEnableSupmeaSensor ||
      AppConfig::kEnableHndaSensor || AppConfig::kEnableSondasSensor)
  {
    initializeRs485Bus();
  }
  // After initializeRtc(): the Supmea accumulator restores from backup DR0..DR13.
  initializeConfiguredFlowMeter();
  Platform::watchdogRefresh();
  if (AppConfig::kEnableHndaSensor)
  {
    initSoilMoistureTemperatureSensor();
    Platform::watchdogRefresh();
  }
  if (AppConfig::kEnableSondasSensor)
  {
    initSoilMoistureTemperatureEcSensor();
    Platform::watchdogRefresh();
  }
  state.lastReadMs = Platform::millis();
  state.lastSendMs = Platform::millis();
  TelemetryArchive::begin(); // as the Arduino setup(): probe only, never auto-formats
  initializePowerManagerAfterSetup();
  setRs485CommandService(serviceNodeCommandsDuringSensorWait);
  Platform::watchdogRefresh();
}

/** One enabled sensor per foreground pass, in the Arduino order. */
void sampleOneSensor(SensorPollCycle::Sensor sensor)
{
  switch (sensor)
  {
    case SensorPollCycle::Sensor::Tuf:
    {
      serviceHardwareWatchdog(WatchdogStage::FlowMeterRead);
      const FlowData data = readAllParameters();
      updateFlowMetrics(data);
      APP_DEBUG_ONLY(printFlowData(data));
      break;
    }
    case SensorPollCycle::Sensor::Supmea:
      serviceHardwareWatchdog(WatchdogStage::FlowMeterRead);
      sampleSupmeaFlowMeter();
      break;
    case SensorPollCycle::Sensor::Hnda:
    {
      serviceHardwareWatchdog(WatchdogStage::HndaRead);
      const SoilMoistureTemperatureData data = readSoilMoistureTemperature();
      updateSoilMoistureTemperatureMetrics(data);
      APP_DEBUG_ONLY(printSoilMoistureTemperatureData(data));
      break;
    }
    case SensorPollCycle::Sensor::Sondas:
    {
      serviceHardwareWatchdog(WatchdogStage::SondasRead);
      const SoilMoistureTemperatureEcData data = readSoilMoistureTemperatureEc();
      updateSoilMoistureTemperatureEcMetrics(data);
      APP_DEBUG_ONLY(printSoilMoistureTemperatureEcData(data));
      break;
    }
    case SensorPollCycle::Sensor::None:
      break;
  }
}

/** Arduino: the history packet waits for the MQTT publisher and its commands. */
bool isTransportBusyForHistory()
{
#if APP_HAS_IP_UPLINK
  return isAsyncPublishBusy() || mqttCommandWorkPending();
#else
  return false;
#endif
}

/** Port of the Arduino sensor-node loop() (IoT_Node_Encrypted.ino). */
void sensorNodeLoop()
{
  AppRuntimeState &state = appState();
  // Reachable idle is CPU Sleep, never Standby; radio and IWDG stay serviced.
  // The profile can be chosen at run time (serial configuration console).
  if (WIOT_ACTIVE_VALUE(APP_CONTROLLER_POWER_MODE, powerMode) == APP_COMPONENT_MODE_REMOTE_WAKE)
  {
    servicePowerManager();
    if (!powerManagerShouldRunApplication())
    {
      powerManagerIdleCpu();
      return;
    }
  }
  // Command reception and replies are the first foreground work.
  g_loraCommandHandledThisPass = false;
#if APP_HAS_LORA
  serviceLoraInput();
  pollLoraCommands();
#if APP_LORA_COORDINATED
  // A reply that failed on air is retried once per grant, at most twice.
  if (canUseLoraGrant() && g_loraRetryReplyLength && !g_loraCommandHandledThisPass)
  {
    g_loraGrantPending = false;
    g_loraCommandHandledThisPass = true;
    const bool sent = sendLoraFrame(LoraPayloadType::SystemTelemetry, AppConfig::kNodeId,
        g_loraRetryReply, g_loraRetryReplyLength);
    if (sent || ++g_loraRetryAttempts >= 2U) g_loraRetryReplyLength = 0U;
  }
#endif
#else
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
  const uint32_t scheduleNowMs = Platform::millis();
  if (allowSensorWork && !commandPriority &&
      sensorCycle.shouldBegin(scheduleNowMs - state.lastReadMs >= state.samplingPeriodMs,
                              scheduleNowMs - state.lastSendMs >= state.transmissionPeriodMs))
  {
    state.lastReadMs = Platform::millis();
    refreshBatteryVoltage();
    if (AppConfig::kEnableBatteryMonitor)
    {
      APP_DEBUG_PRINT("Battery ADC reading: "); APP_DEBUG_PRINT(state.batteryVoltage, 2);
      APP_DEBUG_PRINTLN(" V (encoded in Status/Telemetry)");
    }
    APP_LOG_INFO("sample_begin epoch=%lu sensor_mask=0x%X srate_ms=%lu stran_ms=%lu",
        static_cast<unsigned long>(getEpochTime()), static_cast<unsigned>(state.sensorMask),
        static_cast<unsigned long>(state.samplingPeriodMs), static_cast<unsigned long>(state.transmissionPeriodMs));
    sensorCycle.begin();
  }

  // Exactly one enabled sensor per pass, so LoRa commands are serviced between
  // sensors. A half-finished cycle is never published.
  const bool samplingWasActive = sensorCycle.active();
  if (allowSensorWork && !commandPriority && sensorCycle.active())
  {
    const auto sensor = sensorCycle.next(AppConfig::kEnableTufSensor, AppConfig::kEnableSupmeaSensor,
                                         AppConfig::kEnableHndaSensor,
                                         AppConfig::kEnableSondasSensor);
    Platform::watchdogRefresh();
    sampleOneSensor(sensor);
    sensorCycle.completed();
    (void)sensorCycle.next(AppConfig::kEnableTufSensor, AppConfig::kEnableSupmeaSensor,
                           AppConfig::kEnableHndaSensor,
                           AppConfig::kEnableSondasSensor);
    Platform::watchdogRefresh();
  }
  if (samplingWasActive && !sensorCycle.active())
  {
    APP_LOG_INFO("sample_complete epoch=%lu tuf_valid=%u supmea_valid=%u rtc_trusted=%u",
        static_cast<unsigned long>(getEpochTime()), static_cast<unsigned>(state.tufFlow.liveDataValid),
        static_cast<unsigned>(state.supmeaFlow.liveDataValid), static_cast<unsigned>(isRtcTrusted()));
    TelemetryArchive::capture(); // one journal snapshot per completed cycle
  }
  notifyPowerManagerSensorCycle(sensorCycle.active());

  commandPriority = g_loraCommandHandledThisPass;
#if APP_HAS_IP_UPLINK
  commandPriority = commandPriority || mqttCommandWorkPending();
  const bool transportBusy = isAsyncPublishBusy();
#else
  const bool transportBusy = false;
#endif
  // Only complete sensor snapshots are eligible for a routine Status send.
  if (allowSensorWork &&
#if APP_LORA_COORDINATED && APP_HAS_LORA
      canUseLoraGrant() &&
#endif
      !sensorCycle.active() && !commandPriority && !TelemetryArchive::writePending() &&
      !transportBusy && Platform::millis() - state.lastSendMs >= state.transmissionPeriodMs)
  {
#if APP_HAS_IP_UPLINK
    // Queue Status; MQTT not ready yet still schedules the next attempt (Arduino).
    (void)triggerAsyncPublish();
    state.lastSendMs = Platform::millis();
#else
    uint8_t payload[AppConfig::kCodecBufferSize]{};
    size_t length = 0U;
    serviceHardwareWatchdog(WatchdogStage::LoraTransmit);
#if APP_LORA_COORDINATED
    g_loraGrantPending = false;
#endif
    const bool sent = buildEncryptedStatusPayload(payload, sizeof(payload), length) &&
                      sendLoraFrame(LoraPayloadType::StatusTelemetry, AppConfig::kNodeId, payload, length);
    if (sent)
      APP_LOG_EVENT("status_tx node=%u bytes=%lu stage=lora_transport_accepted server_receipt=unconfirmed",
          AppConfig::kNodeId, static_cast<unsigned long>(length));
    else
      APP_LOG_ERROR("status_tx_failed node=%u bytes=%lu", AppConfig::kNodeId, static_cast<unsigned long>(length));
    notifyPowerManagerTelemetryResult(sent);
#if APP_LORA_COORDINATED
    // An unacknowledged Status is retried on the next grant, not a period later.
    if (sent)
#endif
      state.lastSendMs = Platform::millis();
#endif
    sensorCycle.reportAttempted();
    Platform::watchdogRefresh();
  }

#if APP_HAS_IP_UPLINK
  // Catch commands that arrived during sampling before sending routine data.
  serviceMqttPriorityCommands();
  asyncPublishStep();
  const AsyncPublishResult publishResult = takeAsyncPublishResult();
  if (publishResult != AsyncPublishResult::None)
    notifyPowerManagerTelemetryResult(publishResult == AsyncPublishResult::Success);
#else
  static uint32_t lastDiagnosticsMs = 0U;
  if (Platform::millis() - lastDiagnosticsMs >= AppConfig::kLoraDiagnosticsPeriodMs)
  {
    lastDiagnosticsMs = Platform::millis();
    APP_DEBUG_ONLY(printLoraDiagnostics());
  }
#endif

  // History bulk is deliberately last: at most one packet per pass, each one
  // held until the server's HISTORY_ACK (command 14).
  if (!g_loraCommandHandledThisPass &&
#if APP_LORA_COORDINATED && APP_HAS_LORA
      canUseLoraGrant() &&
#endif
      !sensorCycle.active() && !isTransportBusyForHistory())
  {
    uint8_t archived[AppConfig::kCodecBufferSize];
    size_t archivedLength = 0U;
    if (TelemetryArchive::packet(archived, sizeof(archived), archivedLength))
    {
#if APP_HAS_LORA
#if APP_LORA_COORDINATED
      g_loraGrantPending = false;
#endif
      const bool sent = sendLoraFrame(LoraPayloadType::SystemTelemetry, AppConfig::kNodeId,
                                      archived, archivedLength);
#else
      const bool sent = publishMqttPayload(WIOT_ACTIVE_TOPIC(kMqttNodeDataTopic, telemetry), archived, archivedLength);
#endif
      TelemetryArchive::published(sent);
    }
  }
  servicePowerManager();
  Platform::watchdogRefresh();
  powerManagerIdleCpu();
}
#endif
}

namespace Application
{
void setup()
{
#if APP_ROLE == APP_ROLE_LORA_GATEWAY
  GatewayApp::setup();
#else
  sensorNodeSetup();
#endif
}

void loop()
{
#if APP_ROLE == APP_ROLE_LORA_GATEWAY
  GatewayApp::loop();
#else
  sensorNodeLoop();
#endif
}
}
