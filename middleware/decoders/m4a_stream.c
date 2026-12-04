#include "m4a_stream.h"
#include "alac_decode.h"
#include "decoder_sdram.h"
#include "aacdec.h"
#include "player_config.h"
#include <stdbool.h>
#include <string.h>

#define M4A_ERR_BAD_ARG     (-50000)
#define M4A_ERR_UNSUPPORTED (-50001)
#define M4A_ERR_CORRUPT     (-50002)
#define M4A_ERR_TRUNCATED   (-50003)
#define M4A_ERR_AAC_INIT    (-50004)
#define M4A_ERR_AAC_DECODE  (-50005)
#define M4A_ERR_ALAC_DECODE (-50006)

typedef enum {
    M4A_STATE_HDR,
    M4A_STATE_CONFIG_BODY,
    M4A_STATE_PACKET_BODY
} M4aState;

#define pkt_buf   (decoder_sdram.m4a.pkt_buf)
#define pcm_queue (decoder_sdram.m4a.pcm_queue)

static M4aState state;
static bool configured;
static uint8_t active_codec;
static uint8_t stream_channels;
static uint8_t stream_bps;
static uint32_t stream_sample_rate;
static uint32_t stream_output_rate;
static uint8_t aac_upsample_factor;
static uint32_t stream_bitrate;
static uint32_t current_bitrate;
static AlacConfig alac_cfg;
static HAACDecoder aac_dec;

static uint8_t hdr_buf[M4A_PACKET_HDR_SIZE];
static size_t hdr_used;
static uint8_t cfg_buf[M4A_CONFIG_PKT_SIZE];
static size_t cfg_used;
static size_t pkt_expected;
static size_t pkt_used;

static size_t pcm_head;
static size_t pcm_count;
static int last_error;

static uint32_t read_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) |
           ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) |
           (uint32_t)p[3];
}

static AudioDecoderResult fail(AudioDecoderResult result, int detail)
{
    last_error = detail;
    return result;
}

static int16_t scale_alac_sample_to_s16(int32_t sample, uint8_t bit_depth)
{
    int32_t scaled = sample;

    if (bit_depth > 16U) {
        unsigned int shift = (unsigned int)(bit_depth - 16U);
        if (scaled >= 0) {
            scaled = (int32_t)((uint32_t)scaled >> shift);
        } else {
            scaled = (int32_t)(((uint32_t)scaled >> shift) | (~(UINT32_MAX >> shift)));
        }
    } else if (bit_depth < 16U) {
        unsigned int shift = (unsigned int)(16U - bit_depth);
        scaled = (int32_t)((uint32_t)scaled << shift);
    }

    if (scaled > 32767) {
        return 32767;
    }
    if (scaled < -32768) {
        return -32768;
    }
    return (int16_t)scaled;
}

static void fill_info(AudioPcmInfo *info, uint16_t frames)
{
    info->sample_rate = stream_output_rate != 0U ? stream_output_rate : stream_sample_rate;
    info->frames = frames;
    info->input_channels = stream_channels;
    info->bitrate = current_bitrate != 0U ? current_bitrate : stream_bitrate;
}

static bool dequeue_full_block(int16_t *pcm, size_t pcm_capacity_samples, AudioPcmInfo *info)
{
    size_t tail;

    if (pcm_count < PLAYER_PCM_FRAMES) {
        return false;
    }
    if (pcm_capacity_samples < (PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS)) {
        return false;
    }

    memcpy(pcm,
           &pcm_queue[pcm_head * PLAYER_PCM_CHANNELS],
           PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS * sizeof(int16_t));
    pcm_head += PLAYER_PCM_FRAMES;
    pcm_count -= PLAYER_PCM_FRAMES;
    if (pcm_count == 0U) {
        pcm_head = 0U;
    } else if (pcm_head >= PLAYER_PCM_FRAMES) {
        tail = pcm_count * PLAYER_PCM_CHANNELS;
        memmove(pcm_queue, &pcm_queue[pcm_head * PLAYER_PCM_CHANNELS], tail * sizeof(int16_t));
        pcm_head = 0U;
    }

    fill_info(info, PLAYER_PCM_FRAMES);
    return true;
}

static void compact_pcm_queue(void)
{
    if (pcm_head > 0U && pcm_count > 0U) {
        memmove(pcm_queue,
                &pcm_queue[pcm_head * PLAYER_PCM_CHANNELS],
                pcm_count * PLAYER_PCM_CHANNELS * sizeof(int16_t));
    }
    pcm_head = 0U;
}

static void release_aac(void)
{
    if (aac_dec != NULL) {
        AACFreeDecoder(aac_dec);
        aac_dec = NULL;
    }
}

static AudioDecoderResult apply_config_packet(const uint8_t *cfg)
{
    uint8_t codec = cfg[4];
    uint8_t chans = cfg[5];
    uint8_t bps = cfg[6];
    uint8_t cookie_len = cfg[7];
    uint32_t rate = read_be32(&cfg[8]);
    uint32_t bitrate = read_be32(&cfg[12]);

    if (chans != 1U && chans != 2U) {
        return fail(AUDIO_DEC_UNSUPPORTED, M4A_ERR_UNSUPPORTED);
    }
    if (rate < 8000U || rate > 192000U) {
        return fail(AUDIO_DEC_UNSUPPORTED, M4A_ERR_UNSUPPORTED);
    }

    if (codec == M4A_CODEC_ALAC) {
        release_aac();
        if (cookie_len < 24U || !alac_parse_config(&cfg[16], 24U, &alac_cfg)) {
            return fail(AUDIO_DEC_UNSUPPORTED, M4A_ERR_UNSUPPORTED);
        }
        active_codec = M4A_CODEC_ALAC;
        stream_channels = alac_cfg.channels;
        stream_bps = alac_cfg.bit_depth;
        stream_sample_rate = alac_cfg.sample_rate;
        stream_output_rate = alac_cfg.sample_rate;
        aac_upsample_factor = 1U;
        stream_bitrate = bitrate != 0U ? bitrate : alac_cfg.avg_bit_rate;
        current_bitrate = stream_bitrate;
        configured = true;
        return AUDIO_DEC_OK;
    }

    if (codec == M4A_CODEC_AAC_LC) {
        AACFrameInfo frame_info;
        uint8_t factor = 1U;
        uint32_t out_rate = rate;

        if (rate == 16000U || rate == 22050U || rate == 24000U) {
            factor = 2U;
            out_rate = rate * 2U;
        }

        if (aac_dec == NULL) {
            aac_dec = AACInitDecoder();
            if (aac_dec == NULL) {
                return fail(AUDIO_DEC_NO_MEMORY, M4A_ERR_AAC_INIT);
            }
        } else {
            (void)AACFlushCodec(aac_dec);
        }

        memset(&frame_info, 0, sizeof(frame_info));
        frame_info.nChans = (int)chans;
        frame_info.sampRateCore = (int)rate;
        frame_info.profile = AAC_PROFILE_LC;
        if (AACSetRawBlockParams(aac_dec, 0, &frame_info) != ERR_AAC_NONE) {
            release_aac();
            return fail(AUDIO_DEC_UNSUPPORTED, M4A_ERR_UNSUPPORTED);
        }

        active_codec = M4A_CODEC_AAC_LC;
        stream_channels = chans;
        stream_bps = bps != 0U ? bps : 16U;
        stream_sample_rate = rate;
        stream_output_rate = out_rate;
        aac_upsample_factor = factor;
        stream_bitrate = bitrate;
        current_bitrate = bitrate;
        configured = true;
        return AUDIO_DEC_OK;
    }

    return fail(AUDIO_DEC_UNSUPPORTED, M4A_ERR_UNSUPPORTED);
}

static AudioDecoderResult decode_one_packet(void)
{
    if (!configured) {
        return fail(AUDIO_DEC_CORRUPT, M4A_ERR_CORRUPT);
    }

    if (active_codec == M4A_CODEC_ALAC) {
        size_t decoded_frames = 0U;
        uint8_t decoded_ch = 0U;
        int16_t *dst;

        if (!alac_decode_packet(&alac_cfg,
                                pkt_buf,
                                pkt_expected,
                                decoder_sdram.m4a.codec.alac.ch[0],
                                decoder_sdram.m4a.codec.alac.ch[1],
                                decoder_sdram.m4a.codec.alac.extra[0],
                                decoder_sdram.m4a.codec.alac.extra[1],
                                M4A_MAX_ALAC_FRAMES,
                                &decoded_frames,
                                &decoded_ch)) {
            return fail(AUDIO_DEC_CORRUPT, M4A_ERR_ALAC_DECODE);
        }

        compact_pcm_queue();
        if (decoded_frames > M4A_PCM_QUEUE_CAPACITY - pcm_count) {
            return fail(AUDIO_DEC_CORRUPT, M4A_ERR_ALAC_DECODE);
        }

        dst = &pcm_queue[pcm_count * PLAYER_PCM_CHANNELS];
        for (size_t i = 0U; i < decoded_frames; ++i) {
            int16_t left = scale_alac_sample_to_s16(decoder_sdram.m4a.codec.alac.ch[0][i],
                                                    alac_cfg.bit_depth);
            int16_t right = (decoded_ch == 2U)
                ? scale_alac_sample_to_s16(decoder_sdram.m4a.codec.alac.ch[1][i], alac_cfg.bit_depth)
                : left;
            dst[i * 2U] = left;
            dst[i * 2U + 1U] = right;
        }
        pcm_count += decoded_frames;

        if (decoded_frames > 0U && stream_sample_rate > 0U) {
            uint64_t bps_now = ((uint64_t)pkt_expected * 8U * (uint64_t)stream_sample_rate) /
                               (uint64_t)decoded_frames;
            current_bitrate = bps_now > UINT32_MAX ? UINT32_MAX : (uint32_t)bps_now;
        }
        return AUDIO_DEC_OK;
    }

    if (active_codec == M4A_CODEC_AAC_LC) {
        unsigned char *in_ptr = pkt_buf;
        int bytes_left = (int)pkt_expected;
        AACFrameInfo frame_info;
        int err;
        size_t decoded_frames;
        int16_t *dst;

        if (aac_dec == NULL) {
            return fail(AUDIO_DEC_NO_MEMORY, M4A_ERR_AAC_INIT);
        }
        memset(&pkt_buf[pkt_expected], 0, 8U);

        err = AACDecode(aac_dec, &in_ptr, &bytes_left, decoder_sdram.m4a.codec.aac.raw_pcm);
        if (err != ERR_AAC_NONE) {
            return fail(AUDIO_DEC_CORRUPT, err);
        }

        AACGetLastFrameInfo(aac_dec, &frame_info);
        if (frame_info.nChans <= 0 || frame_info.nChans > 2 || frame_info.outputSamps <= 0) {
            return fail(AUDIO_DEC_CORRUPT, M4A_ERR_AAC_DECODE);
        }

        decoded_frames = (size_t)(frame_info.outputSamps / frame_info.nChans);
        if (decoded_frames == 0U || decoded_frames > AAC_MAX_NSAMPS) {
            return fail(AUDIO_DEC_CORRUPT, M4A_ERR_AAC_DECODE);
        }

        size_t out_frames_produced = decoded_frames * (size_t)aac_upsample_factor;

        compact_pcm_queue();
        if (out_frames_produced > M4A_PCM_QUEUE_CAPACITY - pcm_count) {
            return fail(AUDIO_DEC_CORRUPT, M4A_ERR_AAC_DECODE);
        }

        dst = &pcm_queue[pcm_count * PLAYER_PCM_CHANNELS];
        if (aac_upsample_factor == 1U) {
            if (frame_info.nChans == 2) {
                memcpy(dst,
                       decoder_sdram.m4a.codec.aac.raw_pcm,
                       decoded_frames * 2U * sizeof(int16_t));
            } else {
                for (size_t i = 0U; i < decoded_frames; ++i) {
                    int16_t s = decoder_sdram.m4a.codec.aac.raw_pcm[i];
                    dst[i * 2U] = s;
                    dst[i * 2U + 1U] = s;
                }
            }
        } else {
            size_t out_idx = 0U;
            for (size_t i = 0U; i < decoded_frames; ++i) {
                int16_t l = (frame_info.nChans == 2)
                    ? decoder_sdram.m4a.codec.aac.raw_pcm[i * 2U]
                    : decoder_sdram.m4a.codec.aac.raw_pcm[i];
                int16_t r = (frame_info.nChans == 2)
                    ? decoder_sdram.m4a.codec.aac.raw_pcm[i * 2U + 1U]
                    : l;
                for (uint8_t rep = 0U; rep < aac_upsample_factor; ++rep) {
                    dst[out_idx * 2U] = l;
                    dst[out_idx * 2U + 1U] = r;
                    out_idx++;
                }
            }
        }
        pcm_count += out_frames_produced;

        if (frame_info.sampRateOut > 0) {
            stream_sample_rate = (uint32_t)frame_info.sampRateOut;
            stream_output_rate = stream_sample_rate * (uint32_t)aac_upsample_factor;
        }
        stream_channels = (uint8_t)frame_info.nChans;
        if (stream_sample_rate > 0U) {
            uint64_t bps_now = ((uint64_t)pkt_expected * 8U * (uint64_t)stream_sample_rate) /
                               (uint64_t)decoded_frames;
            current_bitrate = bps_now > UINT32_MAX ? UINT32_MAX : (uint32_t)bps_now;
        }
        return AUDIO_DEC_OK;
    }

    return fail(AUDIO_DEC_UNSUPPORTED, M4A_ERR_UNSUPPORTED);
}

AudioDecoderResult m4a_reset(void)
{
    release_aac();
    state = M4A_STATE_HDR;
    configured = false;
    active_codec = 0U;
    stream_channels = 0U;
    stream_bps = 16U;
    stream_sample_rate = 0U;
    stream_output_rate = 0U;
    aac_upsample_factor = 1U;
    stream_bitrate = 0U;
    current_bitrate = 0U;
    memset(&alac_cfg, 0, sizeof(alac_cfg));
    hdr_used = 0U;
    cfg_used = 0U;
    pkt_expected = 0U;
    pkt_used = 0U;
    pcm_head = 0U;
    pcm_count = 0U;
    last_error = 0;
    return AUDIO_DEC_OK;
}

AudioDecoderResult m4a_decode(uint8_t **input,
                              size_t *bytes_left,
                              int16_t *pcm,
                              size_t pcm_capacity_samples,
                              AudioPcmInfo *info)
{
    const uint8_t *in_buf;
    size_t input_size;
    size_t pos = 0U;

    if (input == NULL || bytes_left == NULL || pcm == NULL || info == NULL ||
        (*input == NULL && *bytes_left > 0U) ||
        pcm_capacity_samples < (PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS)) {
        return fail(AUDIO_DEC_BAD_ARGUMENT, M4A_ERR_BAD_ARG);
    }

    if (dequeue_full_block(pcm, pcm_capacity_samples, info)) {
        return AUDIO_DEC_FRAME_READY;
    }

    in_buf = *input;
    input_size = *bytes_left;

    while (pos < input_size) {
        if (state == M4A_STATE_HDR) {
            size_t need = M4A_PACKET_HDR_SIZE - hdr_used;
            size_t take = input_size - pos;
            if (take > need) {
                take = need;
            }
            memcpy(&hdr_buf[hdr_used], &in_buf[pos], take);
            hdr_used += take;
            pos += take;
            if (hdr_used < M4A_PACKET_HDR_SIZE) {
                break;
            }
            hdr_used = 0U;

            if (memcmp(hdr_buf, "SYMC", 4U) == 0) {
                memcpy(cfg_buf, hdr_buf, M4A_PACKET_HDR_SIZE);
                cfg_used = M4A_PACKET_HDR_SIZE;
                state = M4A_STATE_CONFIG_BODY;
            } else if (memcmp(hdr_buf, "SYM4", 4U) == 0) {
                pkt_expected = (size_t)read_be32(&hdr_buf[4]);
                if (pkt_expected == 0U || pkt_expected > (M4A_PKT_BUF_CAPACITY - 8U)) {
                    *input += pos;
                    *bytes_left -= pos;
                    return fail(AUDIO_DEC_CORRUPT, M4A_ERR_CORRUPT);
                }
                pkt_used = 0U;
                state = M4A_STATE_PACKET_BODY;
            } else {
                *input += pos;
                *bytes_left -= pos;
                return fail(AUDIO_DEC_CORRUPT, M4A_ERR_CORRUPT);
            }
            continue;
        }

        if (state == M4A_STATE_CONFIG_BODY) {
            size_t need = M4A_CONFIG_PKT_SIZE - cfg_used;
            size_t take = input_size - pos;
            AudioDecoderResult res;

            if (take > need) {
                take = need;
            }
            memcpy(&cfg_buf[cfg_used], &in_buf[pos], take);
            cfg_used += take;
            pos += take;
            if (cfg_used < M4A_CONFIG_PKT_SIZE) {
                break;
            }
            state = M4A_STATE_HDR;
            res = apply_config_packet(cfg_buf);
            if (res != AUDIO_DEC_OK) {
                *input += pos;
                *bytes_left -= pos;
                return res;
            }
            continue;
        }

        if (state == M4A_STATE_PACKET_BODY) {
            size_t need = pkt_expected - pkt_used;
            size_t take = input_size - pos;
            AudioDecoderResult res;

            if (take > need) {
                take = need;
            }
            memcpy(&pkt_buf[pkt_used], &in_buf[pos], take);
            pkt_used += take;
            pos += take;
            if (pkt_used < pkt_expected) {
                break;
            }
            state = M4A_STATE_HDR;
            res = decode_one_packet();
            if (res != AUDIO_DEC_OK) {
                *input += pos;
                *bytes_left -= pos;
                return res;
            }
            if (dequeue_full_block(pcm, pcm_capacity_samples, info)) {
                *input += pos;
                *bytes_left -= pos;
                return AUDIO_DEC_FRAME_READY;
            }
            continue;
        }
    }

    *input += pos;
    *bytes_left -= pos;
    return AUDIO_DEC_NEED_INPUT;
}

AudioDecoderResult m4a_finish(int16_t *pcm,
                              size_t pcm_capacity_samples,
                              AudioPcmInfo *info)
{
    if (pcm == NULL || info == NULL ||
        pcm_capacity_samples < (PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS)) {
        return fail(AUDIO_DEC_BAD_ARGUMENT, M4A_ERR_BAD_ARG);
    }

    if (dequeue_full_block(pcm, pcm_capacity_samples, info)) {
        return AUDIO_DEC_FRAME_READY;
    }

    if (pcm_count > 0U) {
        size_t frames = pcm_count;
        memset(pcm, 0, PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS * sizeof(int16_t));
        memcpy(pcm,
               &pcm_queue[pcm_head * PLAYER_PCM_CHANNELS],
               frames * PLAYER_PCM_CHANNELS * sizeof(int16_t));
        pcm_head = 0U;
        pcm_count = 0U;
        fill_info(info, (uint16_t)frames);
        return AUDIO_DEC_FRAME_READY;
    }

    if (state != M4A_STATE_HDR || hdr_used > 0U) {
        return fail(AUDIO_DEC_TRUNCATED, M4A_ERR_TRUNCATED);
    }

    return AUDIO_DEC_END;
}

int m4a_last_error(void)
{
    return last_error;
}
