#ifndef ALARM_CLOCK_H
#define ALARM_CLOCK_H

#include <stdbool.h>
#include <stdint.h>

#define ALARM_FADE_START_VOL 10U
#define ALARM_FADE_MS        15000U
#define ALARM_SNOOZE_S       300U
#define ALARM_AUTO_STOP_MS   1800000U
#define ALARM_MIN_VOLUME     10U
#define ALARM_MAX_VOLUME     100U

typedef enum {
    ALARM_REPEAT_ONCE = 0,
    ALARM_REPEAT_DAILY = 1,
    ALARM_REPEAT_WEEKDAYS = 2
} AlarmRepeat;

typedef enum {
    ALARM_SOURCE_FAVORITES = 0,
    ALARM_SOURCE_LAST_TRACK = 1,
    ALARM_SOURCE_TRACK_INDEX = 2
} AlarmSource;

typedef enum {
    ALARM_STATE_IDLE = 0,
    ALARM_STATE_RINGING = 1,
    ALARM_STATE_SNOOZED = 2
} AlarmState;

typedef enum {
    ALARM_ACTION_NONE = 0,
    ALARM_ACTION_TRIGGER,
    ALARM_ACTION_RESUME_OR_PLAY,
    ALARM_ACTION_SET_VOLUME,
    ALARM_ACTION_REPLAY,
    ALARM_ACTION_PAUSE,
    ALARM_ACTION_STOP
} AlarmActionKind;

typedef struct {
    bool enabled;
    uint8_t hour;
    uint8_t minute;
    uint8_t repeat;
    uint8_t source;
    uint8_t volume;
    uint16_t track_index;
} AlarmConfig;

typedef struct {
    AlarmActionKind kind;
    uint8_t volume;
    bool restore_audio;
    bool restore_muted;
    bool persist_config;
} AlarmAction;

typedef struct {
    AlarmConfig cfg;
    AlarmState state;
    uint32_t ring_elapsed_ms;
    uint32_t fade_elapsed_ms;
    uint32_t snooze_until_epoch;
    uint32_t last_fired_minute_key;
    bool has_fired_minute;
    uint8_t pre_alarm_volume;
    bool pre_alarm_muted;
    uint8_t applied_volume;
    bool fading;
    bool manual_vol_override;
} AlarmClock;

void alarm_clock_init(AlarmClock *alarm, const AlarmConfig *cfg);
bool alarm_clock_set_config(AlarmClock *alarm, const AlarmConfig *cfg);
bool alarm_clock_config_valid(const AlarmConfig *cfg);
AlarmAction alarm_clock_tick(AlarmClock *alarm,
                             uint32_t elapsed_ms,
                             uint32_t utc_epoch,
                             uint16_t local_year,
                             uint8_t local_month,
                             uint8_t local_day,
                             uint8_t local_hour,
                             uint8_t local_minute,
                             uint8_t local_weekday,
                             bool rtc_valid,
                             bool suppressed,
                             uint8_t current_volume,
                             bool current_muted);
AlarmAction alarm_clock_on_track_end(AlarmClock *alarm);
AlarmAction alarm_clock_snooze(AlarmClock *alarm, uint32_t utc_epoch);
AlarmAction alarm_clock_dismiss(AlarmClock *alarm);
/*
 * Notify alarm state machine of a manual user transport command (STOP/PAUSE/PLAY/NEXT/PREV).
 * When stopping == true, transitions to IDLE and returns kind = ALARM_ACTION_NONE with
 * restore_audio = !manual_vol_override, volume = pre_alarm_volume, restore_muted = pre_alarm_muted
 * so the caller restores audio without issuing a duplicate STOP.
 * When stopping == false, transitions to IDLE with kind = ALARM_ACTION_NONE and restore_audio = false.
 */
AlarmAction alarm_clock_on_manual_transport(AlarmClock *alarm, bool stopping);
void alarm_clock_on_manual_volume(AlarmClock *alarm);
AlarmState alarm_clock_state(const AlarmClock *alarm);
const char *alarm_clock_state_name(AlarmState state);
const char *alarm_clock_repeat_name(uint8_t repeat);
const char *alarm_clock_source_name(uint8_t source);

#endif
