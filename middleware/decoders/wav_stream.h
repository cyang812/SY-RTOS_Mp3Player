#ifndef WAV_STREAM_H
#define WAV_STREAM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    WAV_STREAM_NEED_INPUT = 0,
    WAV_STREAM_FRAME_READY = 1,
    WAV_STREAM_END = 2,
    WAV_STREAM_BAD_ARGUMENT = 3
} WavStreamResult;

typedef struct {
    uint32_t sample_rate;        /* output DAC rate: 32000, 44100, or 48000 */
    uint32_t source_sample_rate; /* 8000..48000 */
    uint32_t frames;             /* always PLAYER_PCM_FRAMES (1152) on WAV_STREAM_FRAME_READY */
    uint32_t bitrate;            /* source_sample_rate * channels * 16 */
    uint8_t input_channels;      /* 1 or 2 */
} WavPcmInfo;

typedef struct {
    uint32_t source_rate;
    uint32_t output_rate;
    uint8_t channels;
    uint8_t upsample_factor;     /* 1, 2, or 4 */
    bool has_prev;
    int16_t prev_left;
    int16_t prev_right;
} WavStream;

bool wav_stream_init(WavStream *stream, uint32_t source_rate, uint8_t channels);
void wav_stream_reset(WavStream *stream);
WavStreamResult wav_stream_decode(WavStream *stream, const uint8_t **input,
                                  size_t *bytes_left, bool eof,
                                  int16_t *pcm, size_t capacity_samples,
                                  WavPcmInfo *info);

#endif
