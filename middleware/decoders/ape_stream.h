#ifndef APE_STREAM_H
#define APE_STREAM_H

#include <stddef.h>
#include <stdint.h>
#include "audio_decoder.h"

#define APE_CONFIG_MAGIC        "SYAC"
#define APE_FRAME_MAGIC         "SYAP"
#define APE_CONFIG_PKT_SIZE     20U
#define APE_FRAME_HDR_SIZE      16U

#define APE_COMP_FAST           1000U
#define APE_COMP_NORMAL         2000U
#define APE_COMP_HIGH           3000U
#define APE_COMP_EXTRA_HIGH     4000U
#define APE_COMP_INSANE         5000U

#define APE_MIN_VERSION         3970U

#define APE_FRAME_LEFT_SILENCE   0x01U
#define APE_FRAME_MONO_SILENCE   0x01U
#define APE_FRAME_RIGHT_SILENCE  0x02U
#define APE_FRAME_STEREO_SILENCE 0x03U
#define APE_FRAME_PSEUDO_STEREO  0x04U

AudioDecoderResult ape_reset(void);

AudioDecoderResult ape_decode(uint8_t **input,
                              size_t *bytes_left,
                              int16_t *pcm,
                              size_t pcm_capacity_samples,
                              AudioPcmInfo *info);

AudioDecoderResult ape_finish(int16_t *pcm,
                              size_t pcm_capacity_samples,
                              AudioPcmInfo *info);

int ape_last_error(void);

#endif
