#ifndef M4A_STREAM_H
#define M4A_STREAM_H

#include <stddef.h>
#include <stdint.h>
#include "audio_decoder.h"

#define M4A_CODEC_NONE         0U
#define M4A_CODEC_AAC_LC       1U
#define M4A_CODEC_ALAC         2U
#define M4A_CONFIG_MAGIC       "SYMC"
#define M4A_PACKET_MAGIC       "SYM4"
#define M4A_CONFIG_PKT_SIZE    40U
#define M4A_PACKET_HDR_SIZE    8U

AudioDecoderResult m4a_reset(void);

AudioDecoderResult m4a_decode(uint8_t **input,
                              size_t *bytes_left,
                              int16_t *pcm,
                              size_t pcm_capacity_samples,
                              AudioPcmInfo *info);

AudioDecoderResult m4a_finish(int16_t *pcm,
                              size_t pcm_capacity_samples,
                              AudioPcmInfo *info);

int m4a_last_error(void);

#endif
