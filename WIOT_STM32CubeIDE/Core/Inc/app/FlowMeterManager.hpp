#ifndef WIOT_FLOW_METER_MANAGER_HPP
#define WIOT_FLOW_METER_MANAGER_HPP

/* Supmea half of the Arduino FlowMeterManager (the TUF half is FlowMeter.cpp +
 * updateFlowMetrics()). */

/** Arduino initializeConfiguredFlowMeter(): probe the TUF (if enabled), then
 *  the Supmea half, with the same "Flow meter enabled" log lines. */
void initializeConfiguredFlowMeter();
/** Restore the period accumulator, then probe the SUP-FMC240. */
void initializeSupmeaFlowMeter();
/** Read the meter, normalize live flow to m3/h, convert totals to liters and
 *  advance the RTC calendar consumption (Arduino sampleSupmea()). */
void sampleSupmeaFlowMeter();

#endif
