#include "alarm_clock.h"
#include <stddef.h>
#include <string.h>

static AlarmAction empty_action(void)
{
    AlarmAction action;
    action.kind = ALARM_ACTION_NONE;
    action.volume = 0U;
    action.restore_audio = false;
    action.restore_muted = false;
    action.persist_config = false;
    return action;
}

static uint8_t fade_start_volume(uint8_t target_volume)
{
    return target_volume < (uint8_t)ALARM_FADE_START_VOL
        ? target_volume
        : (uint8_t)ALARM_FADE_START_VOL;
}

static uint32_t make_minute_key(uint16_t year, uint8_t month, uint8_t day,
                                uint8_t hour, uint8_t minute)
{
    return (((uint32_t)(year & 0x0FFFU)) << 20U) |
           (((uint32_t)(month & 0x0FU)) << 16U) |
           (((uint32_t)(day & 0x1FU)) << 11U) |
           (((uint32_t)(hour & 0x1FU)) << 6U) |
           ((uint32_t)(minute & 0x3FU));
}

static void reset_active_state(AlarmClock *alarm)
{
    alarm->state = ALARM_STATE_IDLE;
    alarm->ring_elapsed_ms = 0U;
    alarm->fade_elapsed_ms = 0U;
    alarm->snooze_until_epoch = 0U;
    alarm->applied_volume = 0U;
    alarm->fading = false;
    alarm->manual_vol_override = false;
}

static AlarmAction build_restore_action(const AlarmClock *alarm, AlarmActionKind kind)
{
    AlarmAction action = empty_action();
    action.kind = kind;
    action.restore_audio = !alarm->manual_vol_override;
    action.volume = alarm->pre_alarm_volume;
    action.restore_muted = alarm->pre_alarm_muted;
    return action;
}

static void start_ringing_fade(AlarmClock *alarm, AlarmAction *action)
{
    uint8_t start_vol = fade_start_volume(alarm->cfg.volume);
    alarm->state = ALARM_STATE_RINGING;
    alarm->ring_elapsed_ms = 0U;
    alarm->fade_elapsed_ms = 0U;
    alarm->snooze_until_epoch = 0U;
    alarm->manual_vol_override = false;
    alarm->applied_volume = start_vol;
    alarm->fading = (start_vol < alarm->cfg.volume);
    action->volume = start_vol;
}

static bool repeat_matches_weekday(uint8_t repeat, uint8_t local_weekday)
{
    if (repeat == (uint8_t)ALARM_REPEAT_WEEKDAYS) {
        return local_weekday >= 1U && local_weekday <= 5U;
    }
    return true;
}

bool alarm_clock_config_valid(const AlarmConfig *cfg)
{
    if (cfg == NULL) {
        return false;
    }
    return cfg->hour <= 23U &&
           cfg->minute <= 59U &&
           cfg->repeat <= (uint8_t)ALARM_REPEAT_WEEKDAYS &&
           cfg->source <= (uint8_t)ALARM_SOURCE_TRACK_INDEX &&
           cfg->volume >= ALARM_MIN_VOLUME &&
           cfg->volume <= ALARM_MAX_VOLUME;
}

void alarm_clock_init(AlarmClock *alarm, const AlarmConfig *cfg)
{
    if (alarm == NULL) {
        return;
    }
    memset(alarm, 0, sizeof *alarm);
    if (alarm_clock_config_valid(cfg)) {
        alarm->cfg = *cfg;
    } else {
        alarm->cfg.enabled = false;
        alarm->cfg.hour = 7U;
        alarm->cfg.minute = 30U;
        alarm->cfg.repeat = (uint8_t)ALARM_REPEAT_DAILY;
        alarm->cfg.source = (uint8_t)ALARM_SOURCE_FAVORITES;
        alarm->cfg.volume = 55U;
        alarm->cfg.track_index = 0U;
    }
    alarm->state = ALARM_STATE_IDLE;
}

bool alarm_clock_set_config(AlarmClock *alarm, const AlarmConfig *cfg)
{
    if (alarm == NULL || !alarm_clock_config_valid(cfg)) {
        return false;
    }
    alarm->cfg = *cfg;
    return true;
}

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
                             bool current_muted)
{
    AlarmAction action = empty_action();

    if (alarm == NULL) {
        return action;
    }

    if (suppressed) {
        if (alarm->state == ALARM_STATE_RINGING) {
            action = build_restore_action(alarm, ALARM_ACTION_STOP);
            reset_active_state(alarm);
        } else if (alarm->state == ALARM_STATE_SNOOZED) {
            action = build_restore_action(alarm, ALARM_ACTION_NONE);
            reset_active_state(alarm);
        }
        return action;
    }

    if (alarm->state == ALARM_STATE_RINGING) {
        if (elapsed_ms >= ALARM_AUTO_STOP_MS - alarm->ring_elapsed_ms) {
            action = build_restore_action(alarm, ALARM_ACTION_STOP);
            reset_active_state(alarm);
            return action;
        }
        alarm->ring_elapsed_ms += elapsed_ms;

        if (alarm->fading && !alarm->manual_vol_override) {
            uint8_t start_vol = fade_start_volume(alarm->cfg.volume);
            uint32_t span = (uint32_t)(alarm->cfg.volume - start_vol);
            uint8_t target;

            if (elapsed_ms >= ALARM_FADE_MS - alarm->fade_elapsed_ms) {
                alarm->fade_elapsed_ms = ALARM_FADE_MS;
            } else {
                alarm->fade_elapsed_ms += elapsed_ms;
            }

            target = (uint8_t)((uint32_t)start_vol +
                               (span * alarm->fade_elapsed_ms) / ALARM_FADE_MS);
            if (target > alarm->cfg.volume) {
                target = alarm->cfg.volume;
            }
            if (alarm->fade_elapsed_ms >= ALARM_FADE_MS) {
                alarm->fading = false;
            }
            if (target != alarm->applied_volume) {
                alarm->applied_volume = target;
                action.kind = ALARM_ACTION_SET_VOLUME;
                action.volume = target;
                return action;
            }
        }
        return action;
    }

    if (alarm->state == ALARM_STATE_SNOOZED) {
        if (rtc_valid && utc_epoch >= alarm->snooze_until_epoch) {
            action.kind = ALARM_ACTION_RESUME_OR_PLAY;
            start_ringing_fade(alarm, &action);
        }
        return action;
    }

    if (!alarm->cfg.enabled || !rtc_valid) {
        return action;
    }
    if (local_hour != alarm->cfg.hour || local_minute != alarm->cfg.minute) {
        return action;
    }
    if (!repeat_matches_weekday(alarm->cfg.repeat, local_weekday)) {
        return action;
    }

    {
        uint32_t minute_key = make_minute_key(local_year, local_month, local_day,
                                              local_hour, local_minute);
        if (alarm->has_fired_minute && alarm->last_fired_minute_key == minute_key) {
            return action;
        }
        alarm->has_fired_minute = true;
        alarm->last_fired_minute_key = minute_key;
    }

    alarm->pre_alarm_volume = current_volume;
    alarm->pre_alarm_muted = current_muted;
    action.kind = ALARM_ACTION_TRIGGER;
    start_ringing_fade(alarm, &action);
    if (alarm->cfg.repeat == (uint8_t)ALARM_REPEAT_ONCE) {
        alarm->cfg.enabled = false;
        action.persist_config = true;
    }
    return action;
}

AlarmAction alarm_clock_on_track_end(AlarmClock *alarm)
{
    AlarmAction action = empty_action();
    if (alarm != NULL && alarm->state == ALARM_STATE_RINGING) {
        action.kind = ALARM_ACTION_REPLAY;
    }
    return action;
}

AlarmAction alarm_clock_snooze(AlarmClock *alarm, uint32_t utc_epoch)
{
    AlarmAction action = empty_action();
    if (alarm == NULL || alarm->state != ALARM_STATE_RINGING) {
        return action;
    }
    alarm->state = ALARM_STATE_SNOOZED;
    alarm->snooze_until_epoch = utc_epoch + ALARM_SNOOZE_S;
    alarm->ring_elapsed_ms = 0U;
    alarm->fade_elapsed_ms = 0U;
    alarm->fading = false;
    action.kind = ALARM_ACTION_PAUSE;
    return action;
}

AlarmAction alarm_clock_dismiss(AlarmClock *alarm)
{
    if (alarm == NULL || alarm->state == ALARM_STATE_IDLE) {
        return empty_action();
    }
    {
        AlarmAction action = build_restore_action(alarm, ALARM_ACTION_STOP);
        reset_active_state(alarm);
        return action;
    }
}

AlarmAction alarm_clock_on_manual_transport(AlarmClock *alarm, bool stopping)
{
    AlarmAction action = empty_action();
    if (alarm == NULL || alarm->state == ALARM_STATE_IDLE) {
        return action;
    }
    if (stopping) {
        action = build_restore_action(alarm, ALARM_ACTION_NONE);
    }
    reset_active_state(alarm);
    return action;
}

void alarm_clock_on_manual_volume(AlarmClock *alarm)
{
    if (alarm == NULL || alarm->state == ALARM_STATE_IDLE) {
        return;
    }
    alarm->manual_vol_override = true;
    alarm->fading = false;
}

AlarmState alarm_clock_state(const AlarmClock *alarm)
{
    if (alarm == NULL) {
        return ALARM_STATE_IDLE;
    }
    return alarm->state;
}

const char *alarm_clock_state_name(AlarmState state)
{
    switch (state) {
    case ALARM_STATE_IDLE:
        return "IDLE";
    case ALARM_STATE_RINGING:
        return "RINGING";
    case ALARM_STATE_SNOOZED:
        return "SNOOZED";
    default:
        return "UNKNOWN";
    }
}

const char *alarm_clock_repeat_name(uint8_t repeat)
{
    switch (repeat) {
    case ALARM_REPEAT_ONCE:
        return "once";
    case ALARM_REPEAT_DAILY:
        return "daily";
    case ALARM_REPEAT_WEEKDAYS:
        return "weekdays";
    default:
        return "unknown";
    }
}

const char *alarm_clock_source_name(uint8_t source)
{
    switch (source) {
    case ALARM_SOURCE_FAVORITES:
        return "favorites";
    case ALARM_SOURCE_LAST_TRACK:
        return "last_track";
    case ALARM_SOURCE_TRACK_INDEX:
        return "track_index";
    default:
        return "unknown";
    }
}
