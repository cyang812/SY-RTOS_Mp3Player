#ifndef MP3_STREAM_H
#define MP3_STREAM_H

#include <stddef.h>
#include <stdint.h>

typedef enum {
    MP3_OK,
    MP3_FRAME_READY,
    MP3_FRAME_SKIPPED,
    MP3_NEED_INPUT,
    MP3_UNSUPPORTED,
    MP3_CORRUPT,
    MP3_NO_MEMORY,
    MP3_BAD_ARGUMENT
} Mp3Result;

typedef struct {
    uint32_t sample_rate;
    uint32_t source_sample_rate;
    uint16_t frames;
    uint8_t input_channels;
    uint32_t bitrate; /* bits per second from the decoded frame */
} Mp3PcmInfo;

Mp3Result mp3_init(void);
Mp3Result mp3_reset(void);
Mp3Result mp3_decode(uint8_t **input, size_t *bytes_left, int16_t *pcm,
                     size_t pcm_capacity_samples, Mp3PcmInfo *info);
int mp3_last_error(void);
uint32_t mp3_skipped_bytes(void);

#endif
