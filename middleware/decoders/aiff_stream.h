#ifndef AIFF_STREAM_H
#define AIFF_STREAM_H

#include <stddef.h>
#include <stdint.h>
#include "audio_decoder.h"

AudioDecoderResult aiff_reset(void);
AudioDecoderResult aiff_decode(uint8_t **input, size_t *bytes_left,
                               int16_t *pcm, size_t pcm_capacity_samples,
                               AudioPcmInfo *info);
AudioDecoderResult aiff_finish(int16_t *pcm, size_t pcm_capacity_samples,
                               AudioPcmInfo *info);
int aiff_last_error(void);

#endif
