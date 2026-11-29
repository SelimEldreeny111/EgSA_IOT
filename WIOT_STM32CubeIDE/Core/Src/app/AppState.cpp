#include "app/AppState.hpp"

#include "config/AppConfig.hpp"
#include "devices/BatteryMonitor.hpp"
#include "devices/Rtc.hpp"

namespace {
// Measurements start empty and invalid, like the Arduino reference: nothing is
// reported as a reading until a sensor has actually been read. The meter type
// and period source are set as Arduino initializeConfiguredFlowMeter() does.
constexpr FlowMeterMetrics kEmptyTuf = {
    0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0U, 0U, 0, 0U,
    FlowMeterType::Tuf, FlowPeriodSource::MeterNative, FlowPeriodQuality::Invalid,
    false, false, false, false};
constexpr FlowMeterMetrics kEmptySupmea = {
    0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0U, 0U, 0, 0U,
    FlowMeterType::Supmea, FlowPeriodSource::NodeRtcCalculated, FlowPeriodQuality::Invalid,
    false, false, false, false};

AppRuntimeState g_appState = {
    AppConfig::kDefaultSamplingPeriodMs,
    AppConfig::kDefaultTransmissionPeriodMs,
    0U,
    0U,
    0U,
    0.0f,
    kNodeStatusUnknown,
    0U,
    0U,
    kEmptyTuf,
    kEmptySupmea,
    {},
    {},
};
}

AppRuntimeState& appState()
{
    return g_appState;
}

void updateFlowMetrics(const FlowData& data)
{
    // Each poll replaces the snapshot; failed groups are zero and flagged
    // invalid (Arduino FlowMeterManager::sampleTuf()).
    FlowMeterMetrics metrics = kEmptyTuf;
    metrics.rtcValid = isRtcTrusted();
    metrics.liveDataValid = data.liveValid;
    metrics.periodTotalsValid = data.periodTotalsValid;
    metrics.cumulativeTotalsValid = false; // TUF supplies period totals, not liters
    metrics.periodQuality = data.periodTotalsValid ? FlowPeriodQuality::Valid
                                                   : FlowPeriodQuality::Invalid;
    metrics.alarmFlags = data.errorCodeValid ? data.errorCode : 0U;
    if (data.liveValid)
    {
        metrics.flowRateM3h = data.flowRate;
        metrics.velocityMps = data.velocity;
    }
    if (data.periodTotalsValid)
    {
        metrics.volumeTodayM3 = data.flowRate_per_day;
        metrics.volumeThisMonthM3 = data.flowRate_per_month;
        metrics.volumeThisYearM3 = data.flowRate_per_year;
    }
    appState().tufFlow = metrics;
}

void updateSupmeaFlowMetrics(const FlowMeterMetrics& metrics)
{
    appState().supmeaFlow = metrics;
}

void updateSoilMoistureTemperatureMetrics(const SoilMoistureTemperatureData& data)
{
    appState().soilMoistureTemperature = data;
}

void updateSoilMoistureTemperatureEcMetrics(const SoilMoistureTemperatureEcData& data)
{
    appState().soilMoistureTemperatureEc = data;
}

void refreshBatteryVoltage()
{
    appState().batteryVoltage = readBatteryVoltage();
}

void refreshEnabledSensorSummary()
{
    // Same order and bits as the Arduino: TUF, Supmea, HNDA, Sondas.
    AppRuntimeState& state = appState();
    state.sensorMask = 0;
    state.activeSensorCount = 0;

    if (AppConfig::kEnableTufSensor)
    {
        state.sensorMask |= AppConfig::kSensorMaskFlowMeter;
        ++state.activeSensorCount;
    }

    if (AppConfig::kEnableSupmeaSensor)
    {
        state.sensorMask |= AppConfig::kSensorMaskSupmea;
        ++state.activeSensorCount;
    }

    if (AppConfig::kEnableHndaSensor)
    {
        state.sensorMask |= AppConfig::kSensorMaskSoilMoistureTemperature;
        ++state.activeSensorCount;
    }

    if (AppConfig::kEnableSondasSensor)
    {
        state.sensorMask |= AppConfig::kSensorMaskSoilMoistureTemperatureEc;
        ++state.activeSensorCount;
    }
}
