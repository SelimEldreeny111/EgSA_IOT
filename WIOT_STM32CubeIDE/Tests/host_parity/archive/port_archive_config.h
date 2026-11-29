/* Force-included when building the port's real S25Fl064l.cpp, TelemetryJournal.cpp
 * and TelemetryArchive.cpp for the Arduino archive scenarios. Mirrors
 * Node/IoT_Node_Encrypted/tests/flash_journal/fakes/ArchiveConfig.h: AppState,
 * RTC, payload mapper and packet codec are replaced by the same small stubs;
 * AppConfig is the port's real header (built with APP_NODE_ID=2 and the
 * retention under test). */
#pragma once
#include "main.h"
#include <vector>
#define APP_STATE_H
#define WIOT_SENSOR_PAYLOAD_MAPPER_HPP
#define WIOT_RTC_HPP
#define WIOT_PACKET_CODEC_HPP
#include "generated/sensor.pb.h"
struct AppRuntimeState { uint32_t lastTimestamp = 0, samplingPeriodMs = 10000, transmissionPeriodMs = 60000; };
AppRuntimeState &appState();
uint32_t getEpochTime();
bool isRtcTrusted();
struct CalendarPeriodKeys { uint32_t day = 20261030; };
bool getCalendarPeriodKeys(uint32_t, CalendarPeriodKeys &);
void populateSensorPayloadFields(Telemetry &, const AppRuntimeState &);
bool encodeEncryptedMessage(const pb_msgdesc_t *, const void *, uint8_t *, size_t, size_t &);
namespace FakeClock { extern uint32_t nowMs; }
