#ifndef AUDIO_OUT_H
#define AUDIO_OUT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "audio_dma_state.h"
#include "audio_eq.h"

#define AUDIO_OUT_ERROR_LATE UINT32_C(0x80000000)
#define AUDIO_OUT_ERROR_IO   UINT32_C(0x40000000)

typedef enum {
    AUDIO_OUT_OK,
    AUDIO_OUT_INVALID,
    AUDIO_OUT_HW_ERROR,
    AUDIO_OUT_LATE
} AudioOutResult;

typedef enum {
    AUDIO_EQ_FLAT = 0,
    AUDIO_EQ_BASS = 1,
    AUDIO_EQ_VOCAL = 2,
    AUDIO_EQ_ROCK = 3,
    AUDIO_EQ_CUSTOM = 4
} AudioEqPreset;

typedef enum {
    AUDIO_ROUTE_HEADPHONE = 0,
    AUDIO_ROUTE_SPEAKER = 1,
    AUDIO_ROUTE_BOTH = 2
} AudioOutputRoute;

typedef struct {
    AudioOutResult last_result;
    uint32_t error_flags;
    uint32_t hal_error;
    uint32_t i2c_error;
    uint32_t i2c_status;
    uint32_t deadline_misses;
    uint32_t max_refill_cycles;
    uint32_t max_copy_cycles;
    uint32_t completed_frames;
    uint32_t unexpected_irqs;
    uint32_t sample_rate;
} AudioOutDiagnostics;

typedef void (*AudioOutNotify)(void *context);

AudioOutResult audio_out_init(uint32_t rate, AudioOutNotify notify, void *context);
AudioOutResult audio_out_prime(const int16_t *first, const int16_t *second,
                               size_t frames_per_half);
AudioOutResult audio_out_reprime(const int16_t *first, const int16_t *second,
                                 size_t frames_per_half, bool resume_now);
AudioOutResult audio_out_start(void);
AudioOutResult audio_out_pause(void);
AudioOutResult audio_out_resume(void);
AudioOutResult audio_out_volume(uint32_t volume);
AudioOutResult audio_out_set_eq(AudioEqPreset preset);
AudioOutResult audio_out_set_custom_eq(const int8_t bands[AUDIO_EQ_BANDS]);
AudioOutResult audio_out_set_balance(int8_t balance_db);
AudioOutResult audio_out_set_route(AudioOutputRoute route);
AudioOutResult audio_out_set_mute(bool muted);
AudioEqPreset audio_out_get_eq(void);
int8_t audio_out_get_balance(void);
AudioOutputRoute audio_out_get_route(void);
bool audio_out_is_muted(void);
void audio_out_emergency_stop(void);
AudioDmaSnapshot audio_out_progress(void);
AudioOutResult audio_out_refill(uint32_t sequence, const int16_t *pcm, size_t frames);
AudioOutResult audio_out_stop(void);
void audio_out_get_diagnostics(AudioOutDiagnostics *out);
void audio_out_dma_irq(void);
void audio_out_sai_irq(void);

#endif
