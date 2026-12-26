#ifndef CALENDAR_TIME_H
#define CALENDAR_TIME_H

#include <stdbool.h>
#include <stdint.h>

#define RTC_CLOCK_TZ_MIN_OFFSET (-720)
#define RTC_CLOCK_TZ_MAX_OFFSET (840)
#define RTC_CLOCK_DEFAULT_TZ_MIN (480)

typedef struct {
    uint16_t year;
    uint8_t month;
    uint8_t day;
    uint8_t hour;
    uint8_t minute;
    uint8_t second;
    uint8_t weekday; /* 0=Sun..6=Sat */
} RtcDateTime;

bool calendar_utc_to_datetime(uint32_t utc_epoch, RtcDateTime *out);
bool calendar_datetime_to_utc(const RtcDateTime *dt, uint32_t *utc_epoch_out);
bool calendar_utc_to_local(uint32_t utc_epoch, int16_t tz_offset_min, RtcDateTime *out);
bool calendar_local_to_utc(const RtcDateTime *local_dt, int16_t tz_offset_min, uint32_t *utc_epoch_out);
const char *calendar_weekday_short(uint8_t weekday);

#endif
