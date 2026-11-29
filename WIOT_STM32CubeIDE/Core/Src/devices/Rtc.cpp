#define APP_LOG_MODULE "RTC"
#include "platform/DebugLog.hpp"
#include "devices/Rtc.hpp"

#include "config/AppConfig.hpp"
#include "main.h"
#include "platform/Stm32Platform.hpp"

namespace
{
// Same backup-domain contract as the Arduino firmware (RTC.cpp): DR14 holds
// the "RTC2" trust marker written only after a verified STIME. DR0..DR13 stay
// free for the Arduino's Supmea record, DR15..DR19 for its sleep record.
constexpr uint32_t kRtcTrustedMagic = 0x52544332UL; // "RTC2"
constexpr uint32_t kRtcTrustedBackupRegister = RTC_BKP_DR14;

bool leapYear(uint16_t year)
{
  return (year % 4U == 0U && year % 100U != 0U) || year % 400U == 0U;
}

uint8_t daysInMonth(uint16_t year, uint8_t month)
{
  static const uint8_t days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  return month == 2U && leapYear(year) ? 29U : days[month - 1U];
}

void epochToDate(
    uint32_t epoch,
    uint16_t &year,
    uint8_t &month,
    uint8_t &day,
    uint8_t &hour,
    uint8_t &minute,
    uint8_t &second,
    uint8_t &weekday)
{
  uint32_t days = epoch / 86400UL;
  uint32_t seconds = epoch % 86400UL;
  hour = static_cast<uint8_t>(seconds / 3600UL);
  minute = static_cast<uint8_t>((seconds % 3600UL) / 60UL);
  second = static_cast<uint8_t>(seconds % 60UL);
  weekday = static_cast<uint8_t>(((days + 3U) % 7U) + 1U); // Monday=1

  year = 1970U;
  while (days >= (leapYear(year) ? 366U : 365U))
  {
    days -= leapYear(year) ? 366U : 365U;
    ++year;
  }
  month = 1U;
  while (days >= daysInMonth(year, month))
  {
    days -= daysInMonth(year, month);
    ++month;
  }
  day = static_cast<uint8_t>(days + 1U);
}

/** Weekday 0=Sunday..6=Saturday (Arduino RTC.cpp). */
uint8_t calendarWeekday(uint16_t year, uint8_t month, uint8_t day)
{
  return static_cast<uint8_t>(((dateToEpoch(year, month, day, 0U, 0U, 0U) / 86400UL) + 4UL) % 7UL);
}

uint8_t lastWeekdayOfMonth(uint16_t year, uint8_t month, uint8_t targetWeekday)
{
  uint8_t day = daysInMonth(year, month);
  while (calendarWeekday(year, month, day) != targetWeekday) --day;
  return day;
}

uint16_t yearFromEpoch(uint32_t epoch)
{
  uint32_t days = epoch / 86400UL;
  uint16_t year = 1970U;
  while (days >= (leapYear(year) ? 366U : 365U))
  {
    days -= leapYear(year) ? 366U : 365U;
    ++year;
  }
  return year;
}

/** Offline Africa/Cairo rule used since 2023: EET-2EEST,M4.5.5/0,M10.5.4/24. */
bool isCairoDst(uint32_t epoch)
{
  const uint16_t year = yearFromEpoch(epoch);
  const uint32_t startUtc = dateToEpoch(year, 4U, lastWeekdayOfMonth(year, 4U, 5U), 0U, 0U, 0U) - 2UL * 3600UL;
  const uint32_t endUtc = dateToEpoch(year, 10U, lastWeekdayOfMonth(year, 10U, 4U), 0U, 0U, 0U) +
                          24UL * 3600UL - 3UL * 3600UL;
  return epoch >= startUtc && epoch < endUtc;
}

/** Write the calendar; false if either HAL write fails or the year is outside 2000..2099. */
bool writeCalendar(uint32_t epoch)
{
  uint16_t year;
  uint8_t month, day, hour, minute, second, weekday;
  epochToDate(epoch, year, month, day, hour, minute, second, weekday);
  if (year < 2000U || year > 2099U) return false;

  RTC_TimeTypeDef time{};
  time.Hours = hour;
  time.Minutes = minute;
  time.Seconds = second;
  time.DayLightSaving = RTC_DAYLIGHTSAVING_NONE;
  time.StoreOperation = RTC_STOREOPERATION_RESET;
  RTC_DateTypeDef date{};
  date.WeekDay = weekday;
  date.Month = month;
  date.Date = day;
  date.Year = static_cast<uint8_t>(year - 2000U);
  // Date first, then time (as the Arduino does) to avoid invalid intermediates.
  return HAL_RTC_SetDate(&hrtc, &date, RTC_FORMAT_BIN) == HAL_OK &&
         HAL_RTC_SetTime(&hrtc, &time, RTC_FORMAT_BIN) == HAL_OK;
}
}

void initializeRtc()
{
  HAL_PWR_EnableBkUpAccess();
}

bool isRtcTimeSet()
{
  // Hardware "calendar initialised" flag, the same signal STM32duino's
  // STM32RTC::isTimeSet() uses on the Arduino firmware.
  return (hrtc.Instance->ISR & RTC_ISR_INITS) != 0U;
}

bool isRtcTrusted()
{
  return isRtcTimeSet() &&
         getEpochTime() >= AppConfig::kMinimumValidRtcEpoch &&
         HAL_RTCEx_BKUPRead(&hrtc, kRtcTrustedBackupRegister) == kRtcTrustedMagic;
}

void setRtcEpoch(uint32_t epoch)
{
  // Placeholder dates never carry trust; only a verified STIME does.
  HAL_RTCEx_BKUPWrite(&hrtc, kRtcTrustedBackupRegister, 0U);
  (void)writeCalendar(epoch);
}

bool syncRTCFromEpoch(uint32_t epoch)
{
  if (epoch < AppConfig::kMinimumValidRtcEpoch || epoch >= AppConfig::kFirstUnsupportedRtcEpoch)
  {
    APP_LOG_ERROR("ERROR: STIME epoch outside supported RTC range");
    return false;
  }
  HAL_RTCEx_BKUPWrite(&hrtc, kRtcTrustedBackupRegister, 0U);
  if (HAL_RTCEx_BKUPRead(&hrtc, kRtcTrustedBackupRegister) != 0U)
  {
    APP_LOG_ERROR("ERROR: RTC trust marker could not be cleared");
    return false;
  }
  if (!writeCalendar(epoch))
  {
    APP_DEBUG_PRINTLN("STIME failed: RTC write error");
    return false;
  }
  const uint32_t actual = getEpochTime();
  if (!isRtcTimeSet() || actual < epoch || actual - epoch > 2U)
  {
    APP_DEBUG_PRINT("ERROR: RTC sync verification failed; requested=");
    APP_DEBUG_PRINT(static_cast<unsigned long>(epoch));
    APP_DEBUG_PRINT(" actual=");
    APP_DEBUG_PRINTLN(static_cast<unsigned long>(actual));
    return false;
  }
  HAL_RTCEx_BKUPWrite(&hrtc, kRtcTrustedBackupRegister, kRtcTrustedMagic);
  if (HAL_RTCEx_BKUPRead(&hrtc, kRtcTrustedBackupRegister) != kRtcTrustedMagic)
  {
    APP_LOG_ERROR("ERROR: RTC trust marker write failed");
    return false;
  }
  APP_DEBUG_PRINTLN("RTC synced from epoch (verified)");
  printRtcDateTime();
  return true;
}

uint32_t getEpochTime()
{
  RTC_TimeTypeDef time{};
  RTC_DateTypeDef date{};
  if (HAL_RTC_GetTime(&hrtc, &time, RTC_FORMAT_BIN) != HAL_OK ||
      HAL_RTC_GetDate(&hrtc, &date, RTC_FORMAT_BIN) != HAL_OK)
  {
    return 0U;
  }
  const uint16_t year = 2000U + date.Year;
  uint32_t days = 0U;
  for (uint16_t current = 1970U; current < year; ++current)
    days += leapYear(current) ? 366U : 365U;
  for (uint8_t month = 1U; month < date.Month; ++month)
    days += daysInMonth(year, month);
  days += date.Date - 1U;
  return days * 86400UL + time.Hours * 3600UL + time.Minutes * 60UL + time.Seconds;
}

void printRtcDateTime()
{
  RTC_TimeTypeDef time{};
  RTC_DateTypeDef date{};
  (void)HAL_RTC_GetTime(&hrtc, &time, RTC_FORMAT_BIN);
  (void)HAL_RTC_GetDate(&hrtc, &date, RTC_FORMAT_BIN);
  (void)time;
  (void)date;
  APP_LOG_INFO("Current RTC time is : %04d-%02d-%02d %02d:%02d:%02d",
               2000 + date.Year, date.Month, date.Date,
               time.Hours, time.Minutes, time.Seconds);
}

uint32_t dateToEpoch(uint16_t year, uint8_t month, uint8_t day,
                     uint8_t hour, uint8_t minute, uint8_t second)
{
  uint32_t days = 0U;
  for (uint16_t current = 1970U; current < year; ++current)
    days += leapYear(current) ? 366U : 365U;
  for (uint8_t current = 1U; current < month; ++current)
    days += daysInMonth(year, current);
  days += static_cast<uint32_t>(day - 1U);
  return days * 86400UL + static_cast<uint32_t>(hour) * 3600UL +
         static_cast<uint32_t>(minute) * 60UL + second;
}

int16_t getCalendarUtcOffsetMinutes(uint32_t epoch)
{
  if (AppConfig::kCalendarTimezone == APP_CALENDAR_TIMEZONE_UTC) return 0;
  if (AppConfig::kCalendarTimezone == APP_CALENDAR_TIMEZONE_FIXED_OFFSET)
    return AppConfig::kCalendarFixedUtcOffsetMinutes;
  return static_cast<int16_t>(isCairoDst(epoch) ? 180 : 120);
}

bool getCalendarPeriodKeys(uint32_t epoch, CalendarPeriodKeys &keys)
{
  const int16_t offsetMinutes = getCalendarUtcOffsetMinutes(epoch);
  const int64_t adjusted = static_cast<int64_t>(epoch) + static_cast<int64_t>(offsetMinutes) * 60LL;
  if (adjusted < 0LL || adjusted > static_cast<int64_t>(UINT32_MAX)) return false;
  uint16_t year;
  uint8_t month, day, hour, minute, second, weekday;
  epochToDate(static_cast<uint32_t>(adjusted), year, month, day, hour, minute, second, weekday);
  keys.day = static_cast<uint32_t>(year) * 10000UL + static_cast<uint32_t>(month) * 100UL + day;
  keys.month = static_cast<uint32_t>(year) * 100UL + month;
  keys.year = year;
  keys.utcOffsetMinutes = offsetMinutes;
  return true;
}

bool scheduleRtcWakeAlarm(uint32_t epoch)
{
  // STM32duino STM32RTC::setAlarmEpoch(epoch, MATCH_DHHMMSS, ALARM_A).
  HAL_PWR_EnableBkUpAccess();
  (void)HAL_RTC_DeactivateAlarm(&hrtc, RTC_ALARM_A);
  uint16_t year;
  uint8_t month, day, hour, minute, second, weekday;
  epochToDate(epoch, year, month, day, hour, minute, second, weekday);
  RTC_AlarmTypeDef alarm{};
  alarm.AlarmTime.Hours = hour;
  alarm.AlarmTime.Minutes = minute;
  alarm.AlarmTime.Seconds = second;
  alarm.AlarmTime.SubSeconds = 0U;
  alarm.AlarmTime.DayLightSaving = RTC_DAYLIGHTSAVING_NONE;
  alarm.AlarmTime.StoreOperation = RTC_STOREOPERATION_RESET;
  alarm.AlarmMask = RTC_ALARMMASK_NONE;
  alarm.AlarmSubSecondMask = RTC_ALARMSUBSECONDMASK_ALL;
  alarm.AlarmDateWeekDaySel = RTC_ALARMDATEWEEKDAYSEL_DATE;
  alarm.AlarmDateWeekDay = day;
  alarm.Alarm = RTC_ALARM_A;
  if (HAL_RTC_SetAlarm_IT(&hrtc, &alarm, RTC_FORMAT_BIN) != HAL_OK) return false;
  HAL_NVIC_SetPriority(RTC_Alarm_IRQn, 2U, 0U);
  HAL_NVIC_EnableIRQ(RTC_Alarm_IRQn);
  return (hrtc.Instance->CR & RTC_CR_ALRAE) != 0U;
}

void cancelRtcWakeAlarm()
{
  HAL_PWR_EnableBkUpAccess();
  (void)HAL_RTC_DeactivateAlarm(&hrtc, RTC_ALARM_A);
  __HAL_RTC_ALARM_CLEAR_FLAG(&hrtc, RTC_FLAG_ALRAF);
  __HAL_RTC_ALARM_EXTI_CLEAR_FLAG();
}
