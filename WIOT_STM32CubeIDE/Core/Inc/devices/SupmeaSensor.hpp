#ifndef WIOT_SUPMEA_SENSOR_HPP
#define WIOT_SUPMEA_SENSOR_HPP

#include <stdint.h>

/**
 * Raw SUP-FMC240 totalizer, live-flow and alarm readings (port of the Arduino
 * SupmeaSensor.h). The flow manager converts the meter's flow unit to m3/h and
 * derives calendar consumption from the forward totalizer.
 */
struct SupmeaSensorData
{
    float forwardTotalM3;
    float reverseTotalM3;
    float netTotalM3;
    float flowRate;               // in the configured unit (APP_SUPMEA_FLOW_UNIT_CODE)
    float velocityMps;
    uint8_t totalsResult;         // ModbusMaster code (modbusLogCode) of the 90..95 block
    uint8_t liveResult;           // ModbusMaster code (modbusLogCode) of the 98..101 block
    bool totalsValid;
    bool liveValid;
    bool isValid;
};

/** Probe the configured SUP-FMC240 slave (live flow register). */
void initializeSupmeaSensor();
/** Read the totalizer and live blocks with the Arduino retry policy. */
SupmeaSensorData readSupmeaSensor();
void printSupmeaSensorData(const SupmeaSensorData &data);
const char *supmeaFlowUnitName(uint16_t unitCode);

#endif
