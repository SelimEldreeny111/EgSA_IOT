/* Supmea sampling: port of Node/IoT_Node_Encrypted/src/app/FlowMeterManager.cpp
 * (sampleSupmea and its helpers are copied unchanged; only logging differs). */
#define APP_LOG_MODULE "SENSORS"
#include "platform/DebugLog.hpp"
#include "app/FlowMeterManager.hpp"

#include "app/AppState.hpp"
#include "app/SupmeaPeriodAccumulator.hpp"
#include "config/AppConfig.hpp"
#include "devices/FlowMeter.hpp"
#include "devices/Rtc.hpp"
#include "devices/SupmeaSensor.hpp"
#include "platform/Stm32Platform.hpp"

#include <math.h>
#include <stdint.h>

namespace
{
/** Convert a finite, nonnegative cumulative cubic-meter value to integer liters. */
bool unsignedM3ToLiters(float valueM3, uint64_t& liters)
{
    if (!isfinite(valueM3) || valueM3 < 0.0f)
    {
        return false;
    }
    const double scaled = static_cast<double>(valueM3) * 1000.0;
    if (scaled > static_cast<double>(UINT64_MAX))
    {
        return false;
    }
    liters = static_cast<uint64_t>(llround(scaled));
    return true;
}

/** Convert a finite signed net cubic-meter value to integer liters. */
bool signedM3ToLiters(float valueM3, int64_t& liters)
{
    if (!isfinite(valueM3))
    {
        return false;
    }
    const double scaled = static_cast<double>(valueM3) * 1000.0;
    if (scaled < static_cast<double>(INT64_MIN) ||
        scaled > static_cast<double>(INT64_MAX))
    {
        return false;
    }
    liters = static_cast<int64_t>(llround(scaled));
    return true;
}

/** Normalize Supmea volumetric rate units; reject unsupported mass-flow units. */
bool normalizeSupmeaFlowToM3h(float rawFlow, uint16_t unitCode, float& flowM3h)
{
    if (!isfinite(rawFlow))
    {
        return false;
    }

    switch (unitCode)
    {
        case 0U: // L/h
            flowM3h = rawFlow / 1000.0f;
            return true;
        case 1U: // L/min
            flowM3h = rawFlow * 60.0f / 1000.0f;
            return true;
        case 2U: // L/s
            flowM3h = rawFlow * 3600.0f / 1000.0f;
            return true;
        case 3U: // m3/h
            flowM3h = rawFlow;
            return true;
        case 4U: // m3/min
            flowM3h = rawFlow * 60.0f;
            return true;
        case 5U: // m3/s
            flowM3h = rawFlow * 3600.0f;
            return true;
        default:
            // Mass-flow units need a configured density and are deliberately
            // not presented as a volume rate.
            return false;
    }
}

[[gnu::unused]] const char* qualityName(FlowPeriodQuality quality)
{
    switch (quality)
    {
        case FlowPeriodQuality::Valid: return "VALID";
        case FlowPeriodQuality::Partial: return "PARTIAL";
        case FlowPeriodQuality::Estimated: return "ESTIMATED";
        case FlowPeriodQuality::CounterReset: return "COUNTER_RESET";
        case FlowPeriodQuality::Anomaly: return "ANOMALY";
        case FlowPeriodQuality::TimeUncertain: return "TIME_UNCERTAIN";
        default: return "INVALID";
    }
}

void printSupmeaCalculatedPeriods(const FlowMeterMetrics& metrics)
{
    APP_DEBUG_PRINTLN("---------- SUPMEA RTC CONSUMPTION ----------");
    APP_DEBUG_PRINT("Today's volume  : "); APP_DEBUG_PRINT(metrics.volumeTodayM3, 3); APP_DEBUG_PRINTLN(" m3");
    APP_DEBUG_PRINT("This month     : "); APP_DEBUG_PRINT(metrics.volumeThisMonthM3, 3); APP_DEBUG_PRINTLN(" m3");
    APP_DEBUG_PRINT("This year      : "); APP_DEBUG_PRINT(metrics.volumeThisYearM3, 3); APP_DEBUG_PRINTLN(" m3");
    APP_DEBUG_PRINT("RTC trusted    : "); APP_DEBUG_PRINTLN(metrics.rtcValid ? "YES" : "NO");
    APP_DEBUG_PRINT("Period quality : "); APP_DEBUG_PRINTLN(qualityName(metrics.periodQuality));
    APP_DEBUG_PRINTLN("--------------------------------------------");
}
}

void initializeSupmeaFlowMeter()
{
    if (!AppConfig::kEnableSupmeaSensor)
    {
        return;
    }
    APP_DEBUG_PRINTLN("Flow meter enabled: Supmea");
    FlowMeterMetrics metrics = {};
    metrics.type = FlowMeterType::Supmea;
    metrics.periodSource = FlowPeriodSource::NodeRtcCalculated;
    updateSupmeaFlowMetrics(metrics);
    initializeSupmeaPeriodAccumulator();
    initializeSupmeaSensor();
}

void initializeConfiguredFlowMeter()
{
    // TUF metrics type/source are preset in AppState.cpp.
    if (AppConfig::kEnableTufSensor)
    {
        APP_DEBUG_PRINTLN("Flow meter enabled: TUF");
        initFlowMeter();
    }
    initializeSupmeaFlowMeter();
    if (!AppConfig::kEnableTufSensor && !AppConfig::kEnableSupmeaSensor)
    {
        APP_DEBUG_PRINTLN("No flow meter selected");
    }
}

void sampleSupmeaFlowMeter()
{
    if (!AppConfig::kEnableSupmeaSensor)
    {
        return;
    }
    const SupmeaSensorData data = readSupmeaSensor();
    APP_DEBUG_ONLY(printSupmeaSensorData(data));
    Platform::watchdogRefresh();

    // Do not retain old wire readings when the current Modbus poll fails.
    // The independent RTC accumulator keeps its baseline/history internally.
    FlowMeterMetrics metrics = {};
    metrics.type = FlowMeterType::Supmea;
    metrics.periodSource = FlowPeriodSource::NodeRtcCalculated;
    metrics.liveDataValid = false;
    metrics.cumulativeTotalsValid = false;
    metrics.periodTotalsValid = false;
    metrics.rtcValid = isRtcTrusted();
    // Arduino: the alarm registers are no longer read, so alarmFlags stays 0.

    float normalizedFlowM3h = 0.0f;
    if (data.liveValid &&
        normalizeSupmeaFlowToM3h(data.flowRate, AppConfig::kSupmeaFlowUnitCode, normalizedFlowM3h))
    {
        metrics.flowRateM3h = normalizedFlowM3h;
        metrics.velocityMps = data.velocityMps;
        metrics.liveDataValid = true;
    }
    else if (data.liveValid)
    {
        APP_DEBUG_PRINTLN("SUP-FMC240 flow unit is a mass unit; configure a volumetric unit");
    }

    uint64_t forwardLiters = 0U;
    uint64_t reverseLiters = 0U;
    int64_t netLiters = 0;
    metrics.cumulativeTotalsValid = data.totalsValid &&
        unsignedM3ToLiters(data.forwardTotalM3, forwardLiters) &&
        unsignedM3ToLiters(data.reverseTotalM3, reverseLiters) &&
        signedM3ToLiters(data.netTotalM3, netLiters);

    if (metrics.cumulativeTotalsValid)
    {
        metrics.forwardTotalLiters = forwardLiters;
        metrics.reverseTotalLiters = reverseLiters;
        metrics.netTotalLiters = netLiters;

        const SupmeaPeriodResult period = updateSupmeaPeriodAccumulator(
            forwardLiters, getEpochTime(), metrics.rtcValid);
        metrics.volumeTodayM3 = static_cast<float>(period.volumeTodayLiters) / 1000.0f;
        metrics.volumeThisMonthM3 = static_cast<float>(period.volumeThisMonthLiters) / 1000.0f;
        metrics.volumeThisYearM3 = static_cast<float>(period.volumeThisYearLiters) / 1000.0f;
        metrics.periodQuality = period.quality;
        metrics.periodTotalsValid = period.valid;
    }
    else
    {
        metrics.periodQuality = metrics.rtcValid
            ? FlowPeriodQuality::Invalid
            : FlowPeriodQuality::TimeUncertain;
    }

    updateSupmeaFlowMetrics(metrics);
    printSupmeaCalculatedPeriods(metrics);
}
