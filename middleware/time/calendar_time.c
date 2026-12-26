#include "calendar_time.h"
#include <stddef.h>

#define CALENDAR_YEAR_MIN 2000U
#define CALENDAR_YEAR_MAX 2099U
#define CALENDAR_SECONDS_PER_DAY 86400U
/* 2000-01-01 00:00:00 UTC */
#define CALENDAR_EPOCH_MIN 946684800U
/* 2099-12-31 23:59:59 UTC */
#define CALENDAR_EPOCH_MAX 4102444799U

static bool is_leap_year(uint16_t year)
{
    return (year % 4U == 0U) && ((year % 100U != 0U) || (year % 400U == 0U));
}

static uint8_t days_in_month(uint16_t year, uint8_t month)
{
    static const uint8_t k_days[12] = {
        31U, 28U, 31U, 30U, 31U, 30U, 31U, 31U, 30U, 31U, 30U, 31U
    };
    if (month < 1U || month > 12U) {
        return 0U;
    }
    if (month == 2U && is_leap_year(year)) {
        return 29U;
    }
    return k_days[month - 1U];
}

static bool valid_tz_offset(int16_t tz_offset_min)
{
    return tz_offset_min >= RTC_CLOCK_TZ_MIN_OFFSET &&
           tz_offset_min <= RTC_CLOCK_TZ_MAX_OFFSET;
}

static bool valid_datetime(const RtcDateTime *dt)
{
    uint8_t max_day;

    if (dt == NULL) {
        return false;
    }
    if (dt->year < CALENDAR_YEAR_MIN || dt->year > CALENDAR_YEAR_MAX) {
        return false;
    }
    if (dt->month < 1U || dt->month > 12U) {
        return false;
    }
    max_day = days_in_month(dt->year, dt->month);
    if (dt->day < 1U || dt->day > max_day) {
        return false;
    }
    if (dt->hour > 23U || dt->minute > 59U || dt->second > 59U) {
        return false;
    }
    return true;
}

/* Howard Hinnant civil-from-days / days-from-civil relative to 1970-01-01. */
static int32_t days_from_civil(uint16_t year, uint8_t month, uint8_t day)
{
    int32_t y = (int32_t)year - ((month <= 2U) ? 1 : 0);
    int32_t era = (y >= 0 ? y : y - 399) / 400;
    uint32_t yoe = (uint32_t)(y - era * 400);
    uint32_t m_adj = (month > 2U) ? ((uint32_t)month - 3U) : ((uint32_t)month + 9U);
    uint32_t doy = (153U * m_adj + 2U) / 5U + (uint32_t)day - 1U;
    uint32_t doe = yoe * 365U + yoe / 4U - yoe / 100U + doy;

    return era * 146097 + (int32_t)doe - 719468;
}

static void civil_from_days(int32_t z, uint16_t *year_out, uint8_t *month_out, uint8_t *day_out)
{
    int32_t shifted = z + 719468;
    int32_t era = (shifted >= 0 ? shifted : shifted - 146096) / 146097;
    uint32_t doe = (uint32_t)(shifted - era * 146097);
    uint32_t yoe = (doe - doe / 1460U + doe / 36524U - doe / 146096U) / 365U;
    int32_t y = (int32_t)yoe + era * 400;
    uint32_t doy = doe - (365U * yoe + yoe / 4U - yoe / 100U);
    uint32_t mp = (5U * doy + 2U) / 153U;
    uint32_t d = doy - (153U * mp + 2U) / 5U + 1U;
    uint32_t m = (mp < 10U) ? (mp + 3U) : (mp - 9U);

    y += (m <= 2U) ? 1 : 0;
    *year_out = (uint16_t)y;
    *month_out = (uint8_t)m;
    *day_out = (uint8_t)d;
}

bool calendar_utc_to_datetime(uint32_t utc_epoch, RtcDateTime *out)
{
    uint32_t days;
    uint32_t rem;

    if (out == NULL || utc_epoch < CALENDAR_EPOCH_MIN || utc_epoch > CALENDAR_EPOCH_MAX) {
        return false;
    }

    days = utc_epoch / CALENDAR_SECONDS_PER_DAY;
    rem = utc_epoch % CALENDAR_SECONDS_PER_DAY;

    civil_from_days((int32_t)days, &out->year, &out->month, &out->day);
    out->hour = (uint8_t)(rem / 3600U);
    rem %= 3600U;
    out->minute = (uint8_t)(rem / 60U);
    out->second = (uint8_t)(rem % 60U);
    /* 1970-01-01 was Thursday (4). */
    out->weekday = (uint8_t)((days + 4U) % 7U);
    return true;
}

bool calendar_datetime_to_utc(const RtcDateTime *dt, uint32_t *utc_epoch_out)
{
    int32_t days;
    uint32_t day_sec;

    if (utc_epoch_out == NULL || !valid_datetime(dt)) {
        return false;
    }

    days = days_from_civil(dt->year, dt->month, dt->day);
    if (days < 0) {
        return false;
    }

    day_sec = (uint32_t)dt->hour * 3600U +
              (uint32_t)dt->minute * 60U +
              (uint32_t)dt->second;
    *utc_epoch_out = (uint32_t)days * CALENDAR_SECONDS_PER_DAY + day_sec;
    return true;
}

bool calendar_utc_to_local(uint32_t utc_epoch, int16_t tz_offset_min, RtcDateTime *out)
{
    int64_t shifted;

    if (out == NULL || !valid_tz_offset(tz_offset_min)) {
        return false;
    }
    if (utc_epoch < CALENDAR_EPOCH_MIN || utc_epoch > CALENDAR_EPOCH_MAX) {
        return false;
    }

    shifted = (int64_t)utc_epoch + (int64_t)tz_offset_min * 60;
    if (shifted < (int64_t)CALENDAR_EPOCH_MIN || shifted > (int64_t)CALENDAR_EPOCH_MAX) {
        return false;
    }

    return calendar_utc_to_datetime((uint32_t)shifted, out);
}

bool calendar_local_to_utc(const RtcDateTime *local_dt, int16_t tz_offset_min, uint32_t *utc_epoch_out)
{
    uint32_t local_epoch = 0U;
    int64_t utc_shifted;

    if (utc_epoch_out == NULL || !valid_tz_offset(tz_offset_min)) {
        return false;
    }
    if (!calendar_datetime_to_utc(local_dt, &local_epoch)) {
        return false;
    }

    utc_shifted = (int64_t)local_epoch - (int64_t)tz_offset_min * 60;
    if (utc_shifted < (int64_t)CALENDAR_EPOCH_MIN || utc_shifted > (int64_t)CALENDAR_EPOCH_MAX) {
        return false;
    }

    *utc_epoch_out = (uint32_t)utc_shifted;
    return true;
}

const char *calendar_weekday_short(uint8_t weekday)
{
    static const char *const k_names[7] = {
        "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"
    };
    if (weekday >= 7U) {
        return "---";
    }
    return k_names[weekday];
}
