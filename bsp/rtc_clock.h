#ifndef RTC_CLOCK_H
#define RTC_CLOCK_H

#include <stdbool.h>
#include <stdint.h>
#include "calendar_time.h"

typedef enum {
    RTC_OSC_NONE = 0,
    RTC_OSC_LSE = 1,
    RTC_OSC_LSI = 2
} RtcOscSource;

typedef enum {
    RTC_TIME_SRC_NONE = 0,
    RTC_TIME_SRC_SNTP = 1,
    RTC_TIME_SRC_MANUAL = 2
} RtcTimeSource;

typedef struct {
    bool ready;
    bool valid;
    RtcOscSource osc;
    RtcTimeSource time_source;
    uint32_t set_count;
    uint32_t hal_status;
} RtcClockDiagnostics;

bool rtc_clock_init(void);
bool rtc_clock_is_valid(void);
bool rtc_clock_set_utc(uint32_t utc_epoch, RtcTimeSource src);
bool rtc_clock_get_utc(uint32_t *utc_epoch_out);
void rtc_clock_get_diagnostics(RtcClockDiagnostics *out);
const char *rtc_clock_osc_name(RtcOscSource osc);
const char *rtc_clock_source_name(RtcTimeSource src);

#endif
