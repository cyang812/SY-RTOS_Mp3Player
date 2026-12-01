#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "sleep_timer.h"

static void test_modes_and_formatting(void)
{
    SleepTimer timer;
    char buf[32];
    uint8_t restore = 0U;

    sleep_timer_init(&timer);
    assert(!sleep_timer_is_active(&timer));
    assert(!sleep_timer_is_fading(&timer));
    sleep_timer_format(&timer, buf, sizeof buf);
    assert(strcmp(buf, "Timer: Off") == 0);

    assert(!sleep_timer_cycle(&timer, 50U, &restore));
    assert(timer.mode == SLEEP_TIMER_15M);
    assert(timer.remaining_ms == 15U * 60U * 1000U);
    assert(sleep_timer_is_active(&timer));
    sleep_timer_format(&timer, buf, sizeof buf);
    assert(strcmp(buf, "Timer: 15:00") == 0);

    assert(!sleep_timer_cycle(&timer, 50U, &restore));
    assert(timer.mode == SLEEP_TIMER_30M);
    assert(timer.remaining_ms == 30U * 60U * 1000U);

    assert(!sleep_timer_cycle(&timer, 50U, &restore));
    assert(timer.mode == SLEEP_TIMER_45M);
    assert(timer.remaining_ms == 45U * 60U * 1000U);

    assert(!sleep_timer_cycle(&timer, 50U, &restore));
    assert(timer.mode == SLEEP_TIMER_60M);
    assert(timer.remaining_ms == 60U * 60U * 1000U);

    assert(!sleep_timer_cycle(&timer, 50U, &restore));
    assert(timer.mode == SLEEP_TIMER_END_OF_TRACK);
    assert(timer.remaining_ms == 0U);
    sleep_timer_format(&timer, buf, sizeof buf);
    assert(strcmp(buf, "Timer: Track") == 0);

    assert(!sleep_timer_cycle(&timer, 50U, &restore));
    assert(timer.mode == SLEEP_TIMER_OFF);
    assert(!sleep_timer_is_active(&timer));
}

static void test_fade_out_and_stop(void)
{
    SleepTimer timer;
    uint8_t vol = 0U;
    uint8_t restore = 0U;
    char buf[32];

    sleep_timer_init(&timer);
    assert(!sleep_timer_set_mode(&timer, SLEEP_TIMER_15M, 60U, &restore));
    sleep_timer_update_base_volume(&timer, 80U);

    /* Advance to 15 seconds remaining: no fade yet. */
    assert(sleep_timer_tick(&timer, 15U * 60U * 1000U - 15000U, true, &vol) == SLEEP_ACTION_NONE);
    assert(!sleep_timer_is_fading(&timer));
    sleep_timer_format(&timer, buf, sizeof buf);
    assert(strcmp(buf, "Timer: 00:15") == 0);

    /* Advance 10 seconds -> 5 seconds remaining (50% of 10s fade -> vol 40). */
    assert(sleep_timer_tick(&timer, 10000U, true, &vol) == SLEEP_ACTION_SET_VOLUME);
    assert(sleep_timer_is_fading(&timer));
    assert(vol == 40U);

    /* Manual base volume updates are ignored while fading so restore stays exact. */
    sleep_timer_update_base_volume(&timer, 40U);
    assert(timer.base_volume == 80U);

    /* Advance 2.5 seconds -> 2.5 seconds remaining (25% -> vol 20). */
    assert(sleep_timer_tick(&timer, 2500U, true, &vol) == SLEEP_ACTION_SET_VOLUME);
    assert(vol == 20U);

    /* Expire -> STOP_AND_SLEEP with original base volume 80 returned for restore. */
    assert(sleep_timer_tick(&timer, 2500U, true, &vol) == SLEEP_ACTION_STOP_AND_SLEEP);
    assert(vol == 80U);
    assert(!sleep_timer_is_active(&timer));
    assert(!sleep_timer_is_fading(&timer));
}

static void test_cancel_during_fade_restores_volume(void)
{
    SleepTimer timer;
    uint8_t vol = 0U;
    uint8_t restore = 0U;

    sleep_timer_init(&timer);
    assert(!sleep_timer_set_mode(&timer, SLEEP_TIMER_15M, 70U, &restore));
    assert(sleep_timer_tick(&timer, 15U * 60U * 1000U - 4000U, true, &vol) == SLEEP_ACTION_SET_VOLUME);
    assert(sleep_timer_is_fading(&timer));
    assert(vol == 28U);

    /* Cancelling during fade restores the pre-fade base volume (70). */
    assert(sleep_timer_set_mode(&timer, SLEEP_TIMER_OFF, vol, &restore));
    assert(restore == 70U);
    assert(!sleep_timer_is_active(&timer));
    assert(!sleep_timer_is_fading(&timer));
}

static void test_end_of_track_mode(void)
{
    SleepTimer timer;
    uint8_t vol = 0U;
    uint8_t restore = 0U;

    sleep_timer_init(&timer);
    assert(!sleep_timer_set_mode(&timer, SLEEP_TIMER_END_OF_TRACK, 45U, &restore));
    assert(sleep_timer_tick(&timer, 60000U, true, &vol) == SLEEP_ACTION_NONE);
    assert(sleep_timer_is_active(&timer));

    assert(sleep_timer_on_track_end(&timer, &vol) == SLEEP_ACTION_STOP_AND_SLEEP);
    assert(vol == 45U);
    assert(!sleep_timer_is_active(&timer));
    assert(sleep_timer_on_track_end(&timer, &vol) == SLEEP_ACTION_NONE);
}

int main(void)
{
    test_modes_and_formatting();
    test_fade_out_and_stop();
    test_cancel_during_fade_restores_volume();
    test_end_of_track_mode();
    puts("PASS: sleep_timer modes, fade-out, cancel restore, and end-of-track verified");
    return 0;
}
