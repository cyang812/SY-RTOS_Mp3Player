#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "alarm_clock.h"

static AlarmConfig make_cfg(bool enabled, uint8_t hour, uint8_t minute,
                            uint8_t repeat, uint8_t source, uint8_t volume,
                            uint16_t track_index)
{
    AlarmConfig cfg;
    cfg.enabled = enabled;
    cfg.hour = hour;
    cfg.minute = minute;
    cfg.repeat = repeat;
    cfg.source = source;
    cfg.volume = volume;
    cfg.track_index = track_index;
    return cfg;
}

static void test_minute_dedup_and_repeat_modes(void)
{
    AlarmClock alarm;
    AlarmConfig cfg;
    AlarmAction act;
    uint8_t wd;

    /* Disabled or invalid RTC never triggers. */
    cfg = make_cfg(false, 7U, 30U, ALARM_REPEAT_DAILY, ALARM_SOURCE_FAVORITES, 55U, 0U);
    alarm_clock_init(&alarm, &cfg);
    act = alarm_clock_tick(&alarm, 100U, 1700000000U, 2026U, 12U, 22U, 7U, 30U, 2U, true, false, 40U, false);
    assert(act.kind == ALARM_ACTION_NONE);

    cfg.enabled = true;
    assert(alarm_clock_set_config(&alarm, &cfg));
    act = alarm_clock_tick(&alarm, 100U, 1700000000U, 2026U, 12U, 22U, 7U, 30U, 2U, false, false, 40U, false);
    assert(act.kind == ALARM_ACTION_NONE);

    /* Non-matching minute does not trigger. */
    act = alarm_clock_tick(&alarm, 100U, 1700000000U, 2026U, 12U, 22U, 7U, 29U, 2U, true, false, 40U, false);
    assert(act.kind == ALARM_ACTION_NONE);

    /* Matching minute triggers once; dismiss within same minute does NOT re-trigger. */
    act = alarm_clock_tick(&alarm, 100U, 1700000000U, 2026U, 12U, 22U, 7U, 30U, 2U, true, false, 40U, false);
    assert(act.kind == ALARM_ACTION_TRIGGER);
    assert(act.volume == ALARM_FADE_START_VOL);
    assert(!act.persist_config);
    assert(alarm_clock_state(&alarm) == ALARM_STATE_RINGING);

    act = alarm_clock_dismiss(&alarm);
    assert(act.kind == ALARM_ACTION_STOP);
    assert(act.restore_audio && act.volume == 40U && !act.restore_muted);
    assert(alarm_clock_state(&alarm) == ALARM_STATE_IDLE);

    act = alarm_clock_tick(&alarm, 5000U, 1700000005U, 2026U, 12U, 22U, 7U, 30U, 2U, true, false, 40U, false);
    assert(act.kind == ALARM_ACTION_NONE);
    assert(alarm_clock_state(&alarm) == ALARM_STATE_IDLE);

    /* Next day at same HH:MM fires for DAILY (and check all 7 weekdays). */
    for (wd = 0U; wd <= 6U; ++wd) {
        uint8_t day = (uint8_t)(23U + wd);
        act = alarm_clock_tick(&alarm, 100U, 1700086400U + wd * 86400U,
                               2026U, 12U, day, 7U, 30U, wd, true, false, 40U, false);
        assert(act.kind == ALARM_ACTION_TRIGGER);
        assert(alarm_clock_dismiss(&alarm).kind == ALARM_ACTION_STOP);
    }

    /* ALARM_REPEAT_ONCE sets persist_config = true and disables alarm on trigger. */
    cfg = make_cfg(true, 8U, 15U, ALARM_REPEAT_ONCE, ALARM_SOURCE_LAST_TRACK, 60U, 0U);
    assert(alarm_clock_set_config(&alarm, &cfg));
    act = alarm_clock_tick(&alarm, 100U, 1701000000U, 2026U, 12U, 23U, 8U, 15U, 3U, true, false, 45U, false);
    assert(act.kind == ALARM_ACTION_TRIGGER);
    assert(act.persist_config);
    assert(!alarm.cfg.enabled);
    assert(alarm_clock_dismiss(&alarm).kind == ALARM_ACTION_STOP);
    act = alarm_clock_tick(&alarm, 100U, 1701086400U, 2026U, 12U, 24U, 8U, 15U, 4U, true, false, 45U, false);
    assert(act.kind == ALARM_ACTION_NONE);

    /* ALARM_REPEAT_WEEKDAYS fires Mon..Fri (1..5) and skips Sun (0) & Sat (6). */
    cfg = make_cfg(true, 6U, 45U, ALARM_REPEAT_WEEKDAYS, ALARM_SOURCE_TRACK_INDEX, 50U, 3U);
    assert(alarm_clock_set_config(&alarm, &cfg));
    for (wd = 0U; wd <= 6U; ++wd) {
        uint8_t day = (uint8_t)(10U + wd);
        act = alarm_clock_tick(&alarm, 100U, 1702000000U + wd * 86400U,
                               2026U, 11U, day, 6U, 45U, wd, true, false, 30U, false);
        if (wd >= 1U && wd <= 5U) {
            assert(act.kind == ALARM_ACTION_TRIGGER);
            assert(alarm_clock_dismiss(&alarm).kind == ALARM_ACTION_STOP);
        } else {
            assert(act.kind == ALARM_ACTION_NONE);
            assert(alarm_clock_state(&alarm) == ALARM_STATE_IDLE);
        }
    }
}

static void test_fade_in_and_auto_stop_restore(void)
{
    AlarmClock alarm;
    AlarmConfig cfg = make_cfg(true, 7U, 0U, ALARM_REPEAT_DAILY, ALARM_SOURCE_FAVORITES, 70U, 0U);
    AlarmAction act;
    uint8_t prev_vol;
    uint32_t elapsed;

    alarm_clock_init(&alarm, &cfg);
    act = alarm_clock_tick(&alarm, 50U, 1700000000U, 2026U, 12U, 22U, 7U, 0U, 2U, true, false, 35U, true);
    assert(act.kind == ALARM_ACTION_TRIGGER);
    assert(act.volume == 10U);
    prev_vol = act.volume;

    /* 15,000 ms linear ramp from 10 -> 70 in 500 ms increments. */
    for (elapsed = 500U; elapsed <= ALARM_FADE_MS; elapsed += 500U) {
        act = alarm_clock_tick(&alarm, 500U, 1700000000U + elapsed / 1000U,
                               2026U, 12U, 22U, 7U, 0U, 2U, true, false, prev_vol, false);
        assert(act.kind == ALARM_ACTION_SET_VOLUME);
        assert(act.volume > prev_vol && act.volume <= 70U);
        prev_vol = act.volume;
    }
    assert(prev_vol == 70U);

    /* Further ticks while ringing never exceed 70 and stay quiet until 30 min auto-stop. */
    act = alarm_clock_tick(&alarm, 1000U, 1700000016U, 2026U, 12U, 22U, 7U, 0U, 2U, true, false, 70U, false);
    assert(act.kind == ALARM_ACTION_NONE);

    /* Advance to 1,799,999 ms total -> still ringing. */
    act = alarm_clock_tick(&alarm, ALARM_AUTO_STOP_MS - ALARM_FADE_MS - 1001U,
                           1700001799U, 2026U, 12U, 22U, 7U, 29U, 2U, true, false, 70U, false);
    assert(act.kind == ALARM_ACTION_NONE);
    assert(alarm_clock_state(&alarm) == ALARM_STATE_RINGING);

    /* Advance 1 ms -> hits 1,800,000 ms auto-stop and restores pre-alarm volume/mute. */
    act = alarm_clock_tick(&alarm, 1U, 1700001800U, 2026U, 12U, 22U, 7U, 30U, 2U, true, false, 70U, false);
    assert(act.kind == ALARM_ACTION_STOP);
    assert(act.restore_audio);
    assert(act.volume == 35U);
    assert(act.restore_muted);
    assert(alarm_clock_state(&alarm) == ALARM_STATE_IDLE);

    /* Target volume == ALARM_FADE_START_VOL (10): starts at 10 with no fade steps. */
    cfg.volume = 10U;
    cfg.hour = 9U;
    assert(alarm_clock_set_config(&alarm, &cfg));
    act = alarm_clock_tick(&alarm, 100U, 1700007200U, 2026U, 12U, 22U, 9U, 0U, 2U, true, false, 50U, false);
    assert(act.kind == ALARM_ACTION_TRIGGER);
    assert(act.volume == 10U);
    act = alarm_clock_tick(&alarm, 5000U, 1700007205U, 2026U, 12U, 22U, 9U, 0U, 2U, true, false, 10U, false);
    assert(act.kind == ALARM_ACTION_NONE);
}

static void test_track_end_and_snooze(void)
{
    AlarmClock alarm;
    AlarmConfig cfg = make_cfg(true, 7U, 30U, ALARM_REPEAT_DAILY, ALARM_SOURCE_FAVORITES, 55U, 0U);
    AlarmAction act;

    alarm_clock_init(&alarm, &cfg);
    assert(alarm_clock_on_track_end(&alarm).kind == ALARM_ACTION_NONE);
    assert(alarm_clock_snooze(&alarm, 1000U).kind == ALARM_ACTION_NONE);

    act = alarm_clock_tick(&alarm, 50U, 1000U, 2026U, 12U, 22U, 7U, 30U, 2U, true, false, 25U, true);
    assert(act.kind == ALARM_ACTION_TRIGGER);
    assert(alarm_clock_on_track_end(&alarm).kind == ALARM_ACTION_REPLAY);

    /* Snooze emits PAUSE and enters SNOOZED. */
    act = alarm_clock_snooze(&alarm, 1010U);
    assert(act.kind == ALARM_ACTION_PAUSE);
    assert(alarm_clock_state(&alarm) == ALARM_STATE_SNOOZED);
    assert(alarm_clock_on_track_end(&alarm).kind == ALARM_ACTION_NONE);

    /* Before +300 s, stays SNOOZED. */
    act = alarm_clock_tick(&alarm, 1000U, 1309U, 2026U, 12U, 22U, 7U, 35U, 2U, true, false, 10U, false);
    assert(act.kind == ALARM_ACTION_NONE);
    assert(alarm_clock_state(&alarm) == ALARM_STATE_SNOOZED);

    /* At +300 s, emits RESUME_OR_PLAY with fresh 15 s fade-in. */
    act = alarm_clock_tick(&alarm, 1000U, 1310U, 2026U, 12U, 22U, 7U, 35U, 2U, true, false, 10U, false);
    assert(act.kind == ALARM_ACTION_RESUME_OR_PLAY);
    assert(act.volume == 10U);
    assert(alarm_clock_state(&alarm) == ALARM_STATE_RINGING);

    act = alarm_clock_tick(&alarm, 15000U, 1325U, 2026U, 12U, 22U, 7U, 35U, 2U, true, false, 10U, false);
    assert(act.kind == ALARM_ACTION_SET_VOLUME);
    assert(act.volume == 55U);

    /* Dismiss still restores original pre-alarm volume/mute (25, muted=true). */
    act = alarm_clock_dismiss(&alarm);
    assert(act.kind == ALARM_ACTION_STOP);
    assert(act.restore_audio && act.volume == 25U && act.restore_muted);
    assert(alarm_clock_state(&alarm) == ALARM_STATE_IDLE);
}

static void test_manual_transport_and_volume_override(void)
{
    AlarmClock alarm;
    AlarmConfig cfg = make_cfg(true, 7U, 30U, ALARM_REPEAT_DAILY, ALARM_SOURCE_FAVORITES, 80U, 0U);
    AlarmAction act;

    alarm_clock_init(&alarm, &cfg);
    assert(alarm_clock_on_manual_transport(&alarm, true).kind == ALARM_ACTION_NONE);

    /* Manual stop while RINGING dismisses and requests pre-alarm audio restore. */
    assert(alarm_clock_tick(&alarm, 50U, 2000U, 2026U, 12U, 22U, 7U, 30U, 2U, true, false, 42U, false).kind == ALARM_ACTION_TRIGGER);
    act = alarm_clock_on_manual_transport(&alarm, true);
    assert(act.kind == ALARM_ACTION_NONE);
    assert(act.restore_audio && act.volume == 42U && !act.restore_muted);
    assert(alarm_clock_state(&alarm) == ALARM_STATE_IDLE);

    /* Manual PLAY/NEXT (stopping=false) while SNOOZED dismisses without restore. */
    cfg.minute = 31U;
    assert(alarm_clock_set_config(&alarm, &cfg));
    assert(alarm_clock_tick(&alarm, 50U, 2060U, 2026U, 12U, 22U, 7U, 31U, 2U, true, false, 42U, false).kind == ALARM_ACTION_TRIGGER);
    assert(alarm_clock_snooze(&alarm, 2065U).kind == ALARM_ACTION_PAUSE);
    act = alarm_clock_on_manual_transport(&alarm, false);
    assert(act.kind == ALARM_ACTION_NONE);
    assert(!act.restore_audio);
    assert(alarm_clock_state(&alarm) == ALARM_STATE_IDLE);

    /* Manual volume adjustment cancels fade and skips volume restore on dismiss. */
    cfg.minute = 32U;
    assert(alarm_clock_set_config(&alarm, &cfg));
    assert(alarm_clock_tick(&alarm, 50U, 2120U, 2026U, 12U, 22U, 7U, 32U, 2U, true, false, 42U, false).kind == ALARM_ACTION_TRIGGER);
    alarm_clock_on_manual_volume(&alarm);
    act = alarm_clock_tick(&alarm, 5000U, 2125U, 2026U, 12U, 22U, 7U, 32U, 2U, true, false, 55U, false);
    assert(act.kind == ALARM_ACTION_NONE);
    act = alarm_clock_dismiss(&alarm);
    assert(act.kind == ALARM_ACTION_STOP);
    assert(!act.restore_audio);
    assert(alarm_clock_state(&alarm) == ALARM_STATE_IDLE);
}

static void test_suppression_behavior(void)
{
    AlarmClock alarm;
    AlarmConfig cfg = make_cfg(true, 7U, 30U, ALARM_REPEAT_DAILY, ALARM_SOURCE_FAVORITES, 65U, 0U);
    AlarmAction act;

    /* Review Focus #5: suppressed == true while IDLE prevents trigger. */
    alarm_clock_init(&alarm, &cfg);
    act = alarm_clock_tick(&alarm, 50U, 3000U, 2026U, 12U, 22U, 7U, 30U, 2U, true, true, 33U, false);
    assert(act.kind == ALARM_ACTION_NONE);
    assert(alarm_clock_state(&alarm) == ALARM_STATE_IDLE);

    /* Unsuppressed triggers, then suppressed == true immediately stops & restores audio. */
    act = alarm_clock_tick(&alarm, 50U, 3001U, 2026U, 12U, 22U, 7U, 30U, 2U, true, false, 33U, true);
    assert(act.kind == ALARM_ACTION_TRIGGER);
    assert(alarm_clock_state(&alarm) == ALARM_STATE_RINGING);

    act = alarm_clock_tick(&alarm, 0U, 3001U, 2026U, 12U, 22U, 7U, 30U, 2U, true, true, 10U, false);
    assert(act.kind == ALARM_ACTION_STOP);
    assert(act.restore_audio && act.volume == 33U && act.restore_muted);
    assert(alarm_clock_state(&alarm) == ALARM_STATE_IDLE);

    /* suppressed == true while SNOOZED exits to IDLE and restores audio. */
    cfg.minute = 31U;
    assert(alarm_clock_set_config(&alarm, &cfg));
    assert(alarm_clock_tick(&alarm, 50U, 3060U, 2026U, 12U, 22U, 7U, 31U, 2U, true, false, 28U, false).kind == ALARM_ACTION_TRIGGER);
    assert(alarm_clock_snooze(&alarm, 3065U).kind == ALARM_ACTION_PAUSE);
    act = alarm_clock_tick(&alarm, 100U, 3066U, 2026U, 12U, 22U, 7U, 31U, 2U, true, true, 10U, false);
    assert(act.kind == ALARM_ACTION_NONE);
    assert(act.restore_audio && act.volume == 28U && !act.restore_muted);
    assert(alarm_clock_state(&alarm) == ALARM_STATE_IDLE);
}

static void test_config_validation_and_names(void)
{
    AlarmConfig cfg;

    assert(!alarm_clock_config_valid(NULL));
    cfg = make_cfg(true, 23U, 59U, ALARM_REPEAT_WEEKDAYS, ALARM_SOURCE_TRACK_INDEX, 100U, 65535U);
    assert(alarm_clock_config_valid(&cfg));

    cfg.hour = 24U;
    assert(!alarm_clock_config_valid(&cfg));
    cfg.hour = 23U;
    cfg.minute = 60U;
    assert(!alarm_clock_config_valid(&cfg));
    cfg.minute = 59U;
    cfg.repeat = 3U;
    assert(!alarm_clock_config_valid(&cfg));
    cfg.repeat = 2U;
    cfg.source = 3U;
    assert(!alarm_clock_config_valid(&cfg));
    cfg.source = 2U;
    cfg.volume = 9U;
    assert(!alarm_clock_config_valid(&cfg));
    cfg.volume = 101U;
    assert(!alarm_clock_config_valid(&cfg));

    assert(strcmp(alarm_clock_state_name(ALARM_STATE_IDLE), "IDLE") == 0);
    assert(strcmp(alarm_clock_state_name(ALARM_STATE_RINGING), "RINGING") == 0);
    assert(strcmp(alarm_clock_state_name(ALARM_STATE_SNOOZED), "SNOOZED") == 0);
    assert(strcmp(alarm_clock_repeat_name(ALARM_REPEAT_ONCE), "once") == 0);
    assert(strcmp(alarm_clock_repeat_name(ALARM_REPEAT_DAILY), "daily") == 0);
    assert(strcmp(alarm_clock_repeat_name(ALARM_REPEAT_WEEKDAYS), "weekdays") == 0);
    assert(strcmp(alarm_clock_source_name(ALARM_SOURCE_FAVORITES), "favorites") == 0);
    assert(strcmp(alarm_clock_source_name(ALARM_SOURCE_LAST_TRACK), "last_track") == 0);
    assert(strcmp(alarm_clock_source_name(ALARM_SOURCE_TRACK_INDEX), "track_index") == 0);
}

int main(void)
{
    test_minute_dedup_and_repeat_modes();
    test_fade_in_and_auto_stop_restore();
    test_track_end_and_snooze();
    test_manual_transport_and_volume_override();
    test_suppression_behavior();
    test_config_validation_and_names();
    puts("PASS: alarm_clock trigger, repeat, fade-in, snooze, dismiss, and suppression verified");
    return 0;
}
