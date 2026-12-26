#ifndef SLEEP_TIMER_H
#define SLEEP_TIMER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SLEEP_TIMER_FADE_MS 10000U

typedef enum {
    SLEEP_TIMER_OFF = 0,
    SLEEP_TIMER_15M = 1,
    SLEEP_TIMER_30M = 2,
    SLEEP_TIMER_45M = 3,
    SLEEP_TIMER_60M = 4,
    SLEEP_TIMER_END_OF_TRACK = 5
} SleepTimerMode;

typedef enum {
    SLEEP_ACTION_NONE = 0,
    SLEEP_ACTION_SET_VOLUME = 1,
    SLEEP_ACTION_STOP_AND_SLEEP = 2
} SleepTimerAction;

typedef struct {
    SleepTimerMode mode;
    uint32_t remaining_ms;
    uint8_t base_volume;
    uint8_t applied_volume;
    bool fading;
} SleepTimer;

void sleep_timer_init(SleepTimer *timer);
bool sleep_timer_set_mode(SleepTimer *timer, SleepTimerMode mode,
                          uint8_t current_volume, uint8_t *restore_volume);
bool sleep_timer_cycle(SleepTimer *timer, uint8_t current_volume, uint8_t *restore_volume);
void sleep_timer_update_base_volume(SleepTimer *timer, uint8_t volume);
SleepTimerAction sleep_timer_tick(SleepTimer *timer, uint32_t elapsed_ms,
                                  bool playback_active, uint8_t *out_volume);
SleepTimerAction sleep_timer_on_track_end(SleepTimer *timer, uint8_t *out_volume);
bool sleep_timer_is_active(const SleepTimer *timer);
bool sleep_timer_is_fading(const SleepTimer *timer);
void sleep_timer_format(const SleepTimer *timer, char *buf, size_t capacity);

#endif
