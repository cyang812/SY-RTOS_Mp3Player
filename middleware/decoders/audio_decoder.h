#ifndef AUDIO_DECODER_H
#define AUDIO_DECODER_H

#include <stddef.h>
#include <stdint.h>
#include "audio_format.h"

typedef enum {
    AUDIO_DEC_OK,
    AUDIO_DEC_FRAME_READY,
    AUDIO_DEC_FRAME_SKIPPED,
    AUDIO_DEC_NEED_INPUT,
    AUDIO_DEC_END,
    AUDIO_DEC_UNSUPPORTED,
    AUDIO_DEC_CORRUPT,
    AUDIO_DEC_TRUNCATED,
    AUDIO_DEC_NO_MEMORY,
    AUDIO_DEC_BAD_ARGUMENT
} AudioDecoderResult;

typedef struct {
    uint32_t sample_rate;
    uint16_t frames;
    uint8_t input_channels;
    uint32_t bitrate; /* bits per second */
} AudioPcmInfo;

AudioDecoderResult audio_decoder_reset(AudioFormat format);
void audio_decoder_set_flac_bounds(uint64_t total_samples, uint16_t max_block_size);
AudioDecoderResult audio_decoder_prepare_seek(AudioFormat format, uint32_t sample_rate,
                                              uint8_t channels, uint8_t bps);
AudioDecoderResult audio_decoder_decode(uint8_t **input, size_t *bytes_left,
                                        int16_t *pcm, size_t pcm_capacity_samples,
                                        AudioPcmInfo *info);
AudioDecoderResult audio_decoder_finish(int16_t *pcm, size_t pcm_capacity_samples,
                                        AudioPcmInfo *info);
int audio_decoder_last_error(void);

#endif
