#define APP_LOG_MODULE "TLM"
#include "platform/DebugLog.hpp"
#include "comm/TelemetryPayload.hpp"

#include "app/AppState.hpp"
#include "comm/PacketCodec.hpp"
#include "comm/SensorPayloadMapper.hpp"
#include "config/AppConfig.hpp"
#include "devices/Rtc.hpp"
#include "generated/sensor.pb.h"
#include "platform/Stm32Platform.hpp"
#include "storage/TelemetryArchive.hpp"

static_assert(((Telemetry_size / 16U + 1U) * 16U + 17U) <= AppConfig::kCodecBufferSize,
              "Telemetry schema exceeds the encrypted frame buffer");
static_assert(((Status_Message_size / 16U + 1U) * 16U + 17U) <= AppConfig::kCodecBufferSize,
              "Status schema exceeds the encrypted frame buffer");

bool buildEncryptedStatusPayload(uint8_t* payload, size_t payloadCapacity, size_t& payloadLength)
{
  AppRuntimeState& state = appState();
  state.lastTimestamp = getEpochTime();
  refreshBatteryVoltage();

  // Same construction as the Arduino buildEncryptedStatusPayload().
  Status_Message status = Status_Message_init_zero;
  status.node_id = AppConfig::kNodeId;
  status.timestamp = state.lastTimestamp;
  populateSensorPayloadFields(status, state);
  status.sample_time_valid = isRtcTrusted();
#if APP_ENABLE_SPI_FLASH && APP_ROLE == APP_ROLE_SENSOR_NODE
  // Measurements come from the newest committed journal record; without one
  // the live sample is sent and flagged. Operational state stays current.
  if (!TelemetryArchive::storedStatus(status)) status.live_fallback = true;
  status.node_status = state.nodeStatus;
  status.wdt_reset_count = hardwareWatchdogResetCount();
  status.power_reset_count = powerResetCount();
  status.power_mode = powerManagerMode();
  status.power_state = powerManagerState();
  status.wake_remaining_seconds = powerManagerWakeRemainingSeconds();
#endif

  if (!encodeEncryptedMessage(Status_Message_fields, &status, payload, payloadCapacity, payloadLength))
  {
    APP_LOG_ERROR("status_encode_failed node=%u", AppConfig::kNodeId);
    return false;
  }
  APP_LOG_EVENT("status_ready node=%u epoch=%lu sequence=%lu source=%s time_valid=%u sensor_mask=0x%X bytes=%lu valve=%u wdt_resets=%lu power_resets=%lu",
      AppConfig::kNodeId, static_cast<unsigned long>(status.timestamp),
      static_cast<unsigned long>(status.sample_sequence),
      status.stored_sample ? "flash_committed" : "live", status.sample_time_valid,
      static_cast<unsigned>(status.sensor_mask), static_cast<unsigned long>(payloadLength),
      static_cast<unsigned>(status.node_status), static_cast<unsigned long>(status.wdt_reset_count),
      static_cast<unsigned long>(status.power_reset_count));
  APP_DEBUG_HEX("encrypted_status", payload, payloadLength);
  return true;
}
