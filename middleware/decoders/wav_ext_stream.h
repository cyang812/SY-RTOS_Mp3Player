#ifndef WAV_EXT_STREAM_H
#define WAV_EXT_STREAM_H

#include <stddef.h>
#include <stdint.h>
#include "audio_decoder.h"

AudioDecoderResult wav_ext_reset(void);
AudioDecoderResult wav_ext_decode(uint8_t **input, size_t *bytes_left,
                              int16_t *pcm, size_t pcm_capacity_samples,
                              AudioPcmInfo *info);
AudioDecoderResult wav_ext_finish(int16_t *pcm, size_t pcm_capacity_samples,
                              AudioPcmInfo *info);
int wav_ext_last_error(void);

#endif
