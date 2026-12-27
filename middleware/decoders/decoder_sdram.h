#ifndef DECODER_SDRAM_H
#define DECODER_SDRAM_H

#include <stddef.h>
#include <stdint.h>
#include "player_config.h"

#define FLAC_MAX_BLOCK_SIZE      4608U
#define FLAC_FRAME_BUF_CAPACITY  32768U
#define FLAC_PCM_QUEUE_CAPACITY  (FLAC_MAX_BLOCK_SIZE + PLAYER_PCM_FRAMES)

#define M4A_MAX_ALAC_FRAMES      4096U
#define M4A_PKT_BUF_CAPACITY     28672U
#define M4A_PCM_QUEUE_CAPACITY   (M4A_MAX_ALAC_FRAMES + PLAYER_PCM_FRAMES)
#define M4A_AAC_DEC_WORDS        32U   /* 256 B >= sizeof(AACDecInfo) (120 B) */
#define M4A_AAC_PS_WORDS         2816U /* 22528 B >= sizeof(PSInfoBase) (20800 B) */
#define M4A_AAC_RAW_PCM_SAMPLES  2048U /* 1024 stereo frames */

#define APE_IN_BUF_CAPACITY      32768U
#define APE_FILTER_MAX_ORDER     64U
#define APE_FILTER_HISTORY_SIZE  512U
#define APE_FILTER_DELAY_LEN     (APE_FILTER_HISTORY_SIZE + APE_FILTER_MAX_ORDER * 2U)
#define APE_PRED_HISTORY_SIZE    512U
#define APE_PRED_BUF_LEN         (APE_PRED_HISTORY_SIZE + 8U)

#define NET_PCM_RING_FRAMES      16384U

typedef struct {
    int16_t coeffs[APE_FILTER_MAX_ORDER];
    int16_t adaptcoeffs[APE_FILTER_DELAY_LEN];
    int16_t delay[APE_FILTER_DELAY_LEN];
} ApeFilterSdram;

typedef struct {
    uint8_t in_buf[APE_IN_BUF_CAPACITY];
    ApeFilterSdram filter[2];
    int32_t pred_buf[2][4][APE_PRED_BUF_LEN];
    int16_t pcm_buf[PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS];
} ApeDecoderSdram;

typedef union {
    struct {
        uint8_t frame_buf[FLAC_FRAME_BUF_CAPACITY];
        int32_t subframes[2][FLAC_MAX_BLOCK_SIZE];
        int16_t pcm_queue[FLAC_PCM_QUEUE_CAPACITY * PLAYER_PCM_CHANNELS];
    } flac;
    struct {
        uint8_t pkt_buf[M4A_PKT_BUF_CAPACITY];
        int16_t pcm_queue[M4A_PCM_QUEUE_CAPACITY * PLAYER_PCM_CHANNELS];
        union {
            struct {
                int32_t ch[2][M4A_MAX_ALAC_FRAMES];
                uint16_t extra[2][M4A_MAX_ALAC_FRAMES];
            } alac;
            struct {
                uint64_t dec_info[M4A_AAC_DEC_WORDS];
                uint64_t ps_info[M4A_AAC_PS_WORDS];
                int16_t raw_pcm[M4A_AAC_RAW_PCM_SAMPLES];
            } aac;
        } codec;
    } m4a;
    ApeDecoderSdram ape;
    struct {
        int16_t pcm_ring[NET_PCM_RING_FRAMES * PLAYER_PCM_CHANNELS];
    } net_pcm;
    struct {
        int16_t staging_pcm[PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS];
    } pcm_staging;
} DecoderSdramScratch;

extern DecoderSdramScratch decoder_sdram;

#endif
