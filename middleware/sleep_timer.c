#include "sleep_timer.h"
#include <stdio.h>
#include <string.h>

static uint32_t mode_duration_ms(SleepTimerMode mode)
{
    switch (mode) {
    case SLEEP_TIMER_15M: return 15U * 60U * 1000U;
    case SLEEP_TIMER_30M: return 30U * 60U * 1000U;
    case SLEEP_TIMER_45M: return 45U * 60U * 1000U;
    case SLEEP_TIMER_60M: return 60U * 60U * 1000U;
    case SLEEP_TIMER_OFF:
    case SLEEP_TIMER_END_OF_TRACK:
    default:
        return 0U;
    }
}

void sleep_timer_init(SleepTimer *timer)
{
    if (timer == NULL) {
        return;
    }
    memset(timer, 0, sizeof *timer);
}

bool sleep_timer_set_mode(SleepTimer *timer, SleepTimerMode mode,
                          uint8_t current_volume, uint8_t *restore_volume)
{
    bool should_restore = false;
    uint8_t saved_base;
    if (timer == NULL || (unsigned int)mode > (unsigned int)SLEEP_TIMER_END_OF_TRACK) {
        return false;
    }
    if (current_volume > 100U) {
        current_volume = 100U;
    }
    saved_base = timer->fading ? timer->base_volume : current_volume;
    if (timer->fading && restore_volume != NULL) {
        *restore_volume = timer->base_volume;
        should_restore = true;
    }
    timer->mode = mode;
    timer->remaining_ms = mode_duration_ms(mode);
    timer->base_volume = saved_base;
    timer->applied_volume = saved_base;
    timer->fading = false;
    return should_restore;
}

bool sleep_timer_cycle(SleepTimer *timer, uint8_t current_volume, uint8_t *restore_volume)
{
    SleepTimerMode next;
    if (timer == NULL) {
        return false;
    }
    next = (SleepTimerMode)(((unsigned int)timer->mode + 1U) %
                            ((unsigned int)SLEEP_TIMER_END_OF_TRACK + 1U));
    return sleep_timer_set_mode(timer, next, current_volume, restore_volume);
}

void sleep_timer_update_base_volume(SleepTimer *timer, uint8_t volume)
{
    if (timer == NULL || timer->fading) {
        return;
    }
    if (volume > 100U) {
        volume = 100U;
    }
    timer->base_volume = volume;
    timer->applied_volume = volume;
}

SleepTimerAction sleep_timer_tick(SleepTimer *timer, uint32_t elapsed_ms,
                                  bool playback_active, uint8_t *out_volume)
{
    if (timer == NULL || elapsed_ms == 0U) {
        return SLEEP_ACTION_NONE;
    }
    if (timer->mode == SLEEP_TIMER_OFF || timer->mode == SLEEP_TIMER_END_OF_TRACK) {
        return SLEEP_ACTION_NONE;
    }
    if (elapsed_ms >= timer->remaining_ms) {
        uint8_t saved_base = timer->base_volume;
        timer->mode = SLEEP_TIMER_OFF;
        timer->remaining_ms = 0U;
        timer->fading = false;
        timer->applied_volume = saved_base;
        if (out_volume != NULL) {
            *out_volume = saved_base;
        }
        return SLEEP_ACTION_STOP_AND_SLEEP;
    }
    timer->remaining_ms -= elapsed_ms;
    if (timer->remaining_ms <= SLEEP_TIMER_FADE_MS && playback_active && timer->base_volume > 0U) {
        uint8_t target = (uint8_t)(((uint32_t)timer->base_volume * timer->remaining_ms +
                                    (SLEEP_TIMER_FADE_MS / 2U)) / SLEEP_TIMER_FADE_MS);
        if (target > timer->base_volume) {
            target = timer->base_volume;
        }
        timer->fading = true;
        if (target != timer->applied_volume) {
            timer->applied_volume = target;
            if (out_volume != NULL) {
                *out_volume = target;
            }
            return SLEEP_ACTION_SET_VOLUME;
        }
    }
    return SLEEP_ACTION_NONE;
}

SleepTimerAction sleep_timer_on_track_end(SleepTimer *timer, uint8_t *out_volume)
{
    if (timer == NULL || timer->mode != SLEEP_TIMER_END_OF_TRACK) {
        return SLEEP_ACTION_NONE;
    }
    timer->mode = SLEEP_TIMER_OFF;
    timer->remaining_ms = 0U;
    timer->fading = false;
    if (out_volume != NULL) {
        *out_volume = timer->base_volume;
    }
    return SLEEP_ACTION_STOP_AND_SLEEP;
}

bool sleep_timer_is_active(const SleepTimer *timer)
{
    return timer != NULL && timer->mode != SLEEP_TIMER_OFF;
}

bool sleep_timer_is_fading(const SleepTimer *timer)
{
    return timer != NULL && timer->fading;
}

void sleep_timer_format(const SleepTimer *timer, char *buf, size_t capacity)
{
    if (buf == NULL || capacity == 0U) {
        return;
    }
    if (timer == NULL || timer->mode == SLEEP_TIMER_OFF) {
        (void)snprintf(buf, capacity, "Timer: Off");
    } else if (timer->mode == SLEEP_TIMER_END_OF_TRACK) {
        (void)snprintf(buf, capacity, "Timer: Track");
    } else {
        uint32_t secs = (timer->remaining_ms + 999U) / 1000U;
        (void)snprintf(buf, capacity, "Timer: %02lu:%02lu",
                       (unsigned long)(secs / 60U),
                       (unsigned long)(secs % 60U));
    }
}
