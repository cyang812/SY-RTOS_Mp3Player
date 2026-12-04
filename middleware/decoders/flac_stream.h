#ifndef FLAC_STREAM_H
#define FLAC_STREAM_H

#include <stddef.h>
#include <stdint.h>
#include "audio_decoder.h"

AudioDecoderResult flac_reset(void);
void flac_set_stream_bounds(uint64_t total_samples, uint16_t max_block_size);
AudioDecoderResult flac_prepare_seek(uint32_t sample_rate, uint8_t channels, uint8_t bps);
AudioDecoderResult flac_decode(uint8_t **input, size_t *bytes_left,
                               int16_t *pcm, size_t pcm_capacity_samples,
                               AudioPcmInfo *info);
AudioDecoderResult flac_finish(int16_t *pcm, size_t pcm_capacity_samples,
                               AudioPcmInfo *info);
int flac_last_error(void);

#endif
