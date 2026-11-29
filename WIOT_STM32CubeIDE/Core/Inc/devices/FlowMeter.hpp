#ifndef WIOT_FLOW_METER_HPP
#define WIOT_FLOW_METER_HPP

#include <cstdint>

/** TUF-2000B snapshot with the same validity groups as the Arduino TufSensor. */
struct FlowData
{
  float flowRate;          // m3/h
  float velocity;          // m/s
  float flowRate_per_day;  // m3, meter native period total
  float flowRate_per_month;
  float flowRate_per_year;
  uint16_t errorCode;
  bool liveValid;          // flow + velocity read and finite
  bool dayMonthTotalsValid; // today/month read and finite
  bool yearTotalValid;     // year total read and finite
  bool periodTotalsValid;  // day, month and year totals all read and finite
  bool errorCodeValid;
  bool isValid;            // kept for printing: liveValid
};

void initFlowMeter();
FlowData readAllParameters();
void printFlowData(const FlowData &data);

#endif
