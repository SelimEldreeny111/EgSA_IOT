#ifndef WIOT_RTC_HPP
#define WIOT_RTC_HPP

#include <cstdint>

void initializeRtc();
/** True once the RTC calendar has been initialised (hardware INITS flag). */
bool isRtcTimeSet();
/** True only after a verified STIME (Arduino trust contract, backup DR14). */
bool isRtcTrusted();
/** Set a placeholder time; clears trust. */
void setRtcEpoch(uint32_t epoch);
/** Validated STIME: 2024-01-01 <= epoch < 2100-01-01, read-back verified. */
bool syncRTCFromEpoch(uint32_t epoch);
uint32_t getEpochTime();
void printRtcDateTime();
/** Arm Alarm A (date + hh:mm:ss match, interrupt) for a UTC epoch; true when enabled. */
bool scheduleRtcWakeAlarm(uint32_t epoch);
/** Disable Alarm A and clear its pending flags (RTC and EXTI line 17). */
void cancelRtcWakeAlarm();

/** Local calendar identifiers derived from a UTC sample (Arduino RTC.h). */
struct CalendarPeriodKeys
{
  uint32_t day;             // YYYYMMDD in the configured calendar zone
  uint32_t month;           // YYYYMM
  uint16_t year;
  int16_t utcOffsetMinutes; // offset applied to the UTC sample
};
/** UTC calendar date to Unix seconds. */
uint32_t dateToEpoch(uint16_t year, uint8_t month, uint8_t day,
                     uint8_t hour, uint8_t minute, uint8_t second);
/** UTC, fixed offset, or offline Africa/Cairo DST offset (minutes east). */
int16_t getCalendarUtcOffsetMinutes(uint32_t epoch);
/** Day/month/year keys of a UTC sample; false if the offset overflows. */
bool getCalendarPeriodKeys(uint32_t epoch, CalendarPeriodKeys &keys);

#endif
