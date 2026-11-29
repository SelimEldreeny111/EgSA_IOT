#ifndef WIOT_SENSOR_PAYLOAD_MAPPER_HPP
#define WIOT_SENSOR_PAYLOAD_MAPPER_HPP

#include "app/AppState.hpp"
#include "config/AppConfig.hpp"
#include "generated/sensor.pb.h"
#include "platform/Watchdog.hpp"
#include "power/PowerManager.hpp"


/** Port of the Arduino populateFlowFields() (SensorPayloadMapper.h). */
template <typename FlowFields>
inline void populateFlowFields(FlowFields& fields, const FlowMeterMetrics& flow)
{
    // Invalid is unavailable, not a real zero-flow measurement. Encode zero
    // and keep the validity bits so consumers can tell the two apart.
    fields.flow_rate = flow.liveDataValid ? flow.flowRateM3h : 0.0f;
    fields.velocity = flow.liveDataValid ? flow.velocityMps : 0.0f;
    fields.flow_rate_per_day = flow.periodTotalsValid ? flow.volumeTodayM3 : 0.0f;
    fields.flow_rate_per_month = flow.periodTotalsValid ? flow.volumeThisMonthM3 : 0.0f;
    fields.flow_rate_per_year = flow.periodTotalsValid ? flow.volumeThisYearM3 : 0.0f;
    fields.flow_meter_type = static_cast<uint32_t>(flow.type);
    fields.flow_period_source = static_cast<uint32_t>(flow.periodSource);
    fields.flow_live_valid = flow.liveDataValid;
    fields.flow_period_totals_valid = flow.periodTotalsValid;
    fields.flow_cumulative_totals_valid = flow.cumulativeTotalsValid;
    fields.rtc_valid = flow.rtcValid;
    fields.forward_total_liters = flow.cumulativeTotalsValid ? flow.forwardTotalLiters : 0U;
    fields.reverse_total_liters = flow.cumulativeTotalsValid ? flow.reverseTotalLiters : 0U;
    fields.net_total_liters = flow.cumulativeTotalsValid ? flow.netTotalLiters : 0;
    fields.flow_period_quality = static_cast<uint32_t>(flow.periodQuality);
    fields.flow_meter_alarm_flags = flow.alarmFlags;
}

/**
 * Copy sensor, battery and status fields into Status_Message or Telemetry,
 * the same way as the Arduino populateSensorPayloadFields(). Disabled sensors
 * leave their fields zero with validity false.
 */
template <typename Message>
inline void populateSensorPayloadFields(Message& message, const AppRuntimeState& state)
{
    message.sensor_id = AppConfig::kSensorId;
    message.battery_voltage = state.batteryVoltage;
    message.wdt_reset_count = hardwareWatchdogResetCount();
    message.power_reset_count = powerResetCount();
    // V1 flow fields: TUF has priority when both meters are enabled; Supmea is
    // the primary meter in Supmea-only builds.
    if (AppConfig::kEnableTufSensor)
    {
        populateFlowFields(message, state.tufFlow);
    }
    else if (AppConfig::kEnableSupmeaSensor)
    {
        populateFlowFields(message, state.supmeaFlow);
    }
    message.has_secondary_flow_meter = AppConfig::kEnableTufSensor && AppConfig::kEnableSupmeaSensor;
    if (message.has_secondary_flow_meter)
    {
        populateFlowFields(message.secondary_flow_meter, state.supmeaFlow);
    }
    message.node_status = state.nodeStatus;

    const bool hndaValid = AppConfig::kEnableHndaSensor &&
                           state.soilMoistureTemperature.isValid;
    const bool sondasValid = AppConfig::kEnableSondasSensor &&
                             state.soilMoistureTemperatureEc.isValid;
    message.soil_temperature = hndaValid ? state.soilMoistureTemperature.temperatureC : 0.0f;
    message.soil_moisture = hndaValid ? state.soilMoistureTemperature.moisturePercent : 0.0f;
    message.soil_moisture_temp_valid = hndaValid ? 1U : 0U;
    message.ec_temperature = sondasValid ? state.soilMoistureTemperatureEc.temperatureC : 0.0f;
    message.ec_moisture = sondasValid ? state.soilMoistureTemperatureEc.moisturePercent : 0.0f;
    message.electrical_conductivity =
        sondasValid ? state.soilMoistureTemperatureEc.electricalConductivity : 0.0f;
    message.soil_moisture_temp_ec_valid = sondasValid ? 1U : 0U;
    message.active_sensor_count = state.activeSensorCount;
    message.sensor_mask = state.sensorMask;
    message.power_mode = powerManagerMode();
    message.power_state = powerManagerState();
    message.wake_remaining_seconds = powerManagerWakeRemainingSeconds();
}

#endif
