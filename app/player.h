#ifndef PLAYER_H
#define PLAYER_H

#include <stdbool.h>
#include <stdint.h>
#include "audio_out.h"
#include "sd_diskio.h"

typedef enum {
    PLAYER_STARTING,
    PLAYER_PLAYING,
    PLAYER_DRAINING,
    PLAYER_STOPPED,
    PLAYER_ERROR
} PlayerState;

typedef enum {
    PLAYER_ERROR_NONE,
    PLAYER_ERROR_ARGUMENT,
    PLAYER_ERROR_OS,
    PLAYER_ERROR_STORAGE,
    PLAYER_ERROR_DECODER,
    PLAYER_ERROR_EMPTY,
    PLAYER_ERROR_TRUNCATED,
    PLAYER_ERROR_AUDIO,
    PLAYER_ERROR_DEADLINE,
    PLAYER_ERROR_METADATA
} PlayerError;

typedef enum {
    PLAYER_SOURCE_NONE,
    PLAYER_SOURCE_CONFIG,
    PLAYER_SOURCE_OS,
    PLAYER_SOURCE_OPEN,
    PLAYER_SOURCE_READ,
    PLAYER_SOURCE_CLOSE,
    PLAYER_SOURCE_DECODER,
    PLAYER_SOURCE_AUDIO_INIT,
    PLAYER_SOURCE_AUDIO_START,
    PLAYER_SOURCE_AUDIO_REFILL,
    PLAYER_SOURCE_AUDIO_STOP,
    PLAYER_SOURCE_TAG
} PlayerSource;

typedef struct {
    PlayerError code;
    PlayerSource source;
    int32_t detail;
} PlayerFault;

typedef struct {
    PlayerState state;
    PlayerFault first_error;
    PlayerFault last_error;
    uint32_t decoded_frames;
    uint32_t played_frames;
    uint32_t dma_sequence;
    uint32_t underruns;
    uint32_t storage_errors;
    uint32_t decoder_errors;
    uint32_t min_ring_bytes;
    uint32_t max_refill_cycles;
    uint32_t max_copy_cycles;
    uint32_t sample_rate;
    uint32_t input_channels;
    uint32_t min_bitrate;
    uint32_t max_bitrate;
    uint32_t isr_error;
    AudioOutDiagnostics audio;
    SdDiskDiagnostics sd;
} PlayerDiagnostics;

/* Startup-only: initialize once before os_start; the path is copied. */
bool player_init(const char *path);
void player_reader_task(void *argument);
void player_audio_task(void *argument);
/* Task-only snapshot; inspect the retained state directly when the CPU is halted. */
void player_get_diagnostics(PlayerDiagnostics *snapshot);

#endif
