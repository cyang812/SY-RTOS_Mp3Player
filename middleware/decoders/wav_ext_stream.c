#include "wav_ext_stream.h"
#include <stdbool.h>
#include <limits.h>
#include <string.h>
#include "player_config.h"
#include "decoder_sdram.h"

#define WAV_FORMAT_PCM        0x0001U
#define WAV_FORMAT_ALAW       0x0006U
#define WAV_FORMAT_ULAW       0x0007U
#define WAV_FORMAT_IMA_ADPCM  0x0011U
#define WAV_FORMAT_EXTENSIBLE 0xFFFEU

#define WAV_ERR_BAD_ARG     (-20000)
#define WAV_ERR_UNSUPPORTED (-20001)
#define WAV_ERR_CORRUPT     (-20002)
#define WAV_ERR_TRUNCATED   (-20003)

typedef enum {
    WAV_STATE_RIFF,
    WAV_STATE_CHUNK_HEADER,
    WAV_STATE_FMT,
    WAV_STATE_SKIP,
    WAV_STATE_DATA,
    WAV_STATE_DONE
} WavState;

typedef enum {
    WAV_CODEC_NONE,
    WAV_CODEC_PCM8,
    WAV_CODEC_PCM16,
    WAV_CODEC_PCM24,
    WAV_CODEC_PCM32,
    WAV_CODEC_ALAW,
    WAV_CODEC_ULAW,
    WAV_CODEC_IMA_ADPCM
} WavCodec;

static const int8_t ima_index_table[16] = {
    -1, -1, -1, -1, 2, 4, 6, 8,
    -1, -1, -1, -1, 2, 4, 6, 8
};

static const int16_t ima_step_table[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17,
    19, 21, 23, 25, 28, 31, 34, 37, 41, 45,
    50, 55, 60, 66, 73, 80, 88, 97, 107, 118,
    130, 143, 157, 173, 190, 209, 230, 253, 279, 307,
    337, 371, 408, 449, 494, 544, 598, 658, 724, 796,
    876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066,
    2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358,
    5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899,
    15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767
};

static WavState state;
static WavCodec codec;
static bool fmt_seen;
static uint16_t channels;
static uint32_t sample_rate;
static uint16_t block_align;
static uint32_t bitrate;
static uint16_t adpcm_samples_per_block;
static uint32_t data_remaining;
static uint64_t skip_bytes;
static uint8_t fmt_buf[40];
static size_t fmt_expected;
static size_t fmt_used;
static uint64_t fmt_trailing_skip;
#define staging_pcm (decoder_sdram.pcm_staging.staging_pcm)
static size_t staging_frames;
static int last_error;

/* Incremental IMA ADPCM block state */
static int32_t ima_predictor[2];
static int32_t ima_step_index[2];
static uint32_t ima_block_bytes_left;
static uint32_t ima_block_samples_left;
static int16_t ima_group_pcm[8 * 2];
static size_t ima_group_pos;
static size_t ima_group_count;

static uint16_t read_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t read_le32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static int16_t alaw_to_pcm16(uint8_t value)
{
    int32_t t;
    int32_t seg;
    value ^= 0x55U;
    t = (int32_t)((value & 0x0FU) << 4);
    seg = (int32_t)((value & 0x70U) >> 4);
    if (seg == 0) {
        t += 8;
    } else if (seg == 1) {
        t += 0x108;
    } else {
        t += 0x108;
        t <<= (seg - 1);
    }
    return (int16_t)((value & 0x80U) != 0 ? t : -t);
}

static int16_t ulaw_to_pcm16(uint8_t value)
{
    int32_t t;
    value = (uint8_t)(~value);
    t = (int32_t)(((value & 0x0FU) << 3) + 0x84);
    t <<= (int32_t)((value & 0x70U) >> 4);
    return (int16_t)((value & 0x80U) != 0 ? (0x84 - t) : (t - 0x84));
}

static int16_t ima_decode_nibble(uint8_t nibble, unsigned int channel)
{
    int32_t step = ima_step_table[ima_step_index[channel]];
    int32_t diff = step >> 3;
    int32_t predictor = ima_predictor[channel];
    int32_t index = ima_step_index[channel] + ima_index_table[nibble & 0x0FU];
    if ((nibble & 1U) != 0) {
        diff += step >> 2;
    }
    if ((nibble & 2U) != 0) {
        diff += step >> 1;
    }
    if ((nibble & 4U) != 0) {
        diff += step;
    }
    if ((nibble & 8U) != 0) {
        predictor -= diff;
    } else {
        predictor += diff;
    }
    if (predictor > 32767) {
        predictor = 32767;
    } else if (predictor < -32768) {
        predictor = -32768;
    }
    if (index < 0) {
        index = 0;
    } else if (index > 88) {
        index = 88;
    }
    ima_predictor[channel] = predictor;
    ima_step_index[channel] = index;
    return (int16_t)predictor;
}

static AudioDecoderResult fail(AudioDecoderResult result, int detail)
{
    last_error = detail;
    return result;
}

static void emit_frame(int16_t *pcm, AudioPcmInfo *info)
{
    if (staging_frames < PLAYER_PCM_FRAMES) {
        memset(staging_pcm + staging_frames * PLAYER_PCM_CHANNELS, 0,
               (PLAYER_PCM_FRAMES - staging_frames) * PLAYER_PCM_CHANNELS * sizeof(int16_t));
    }
    memcpy(pcm, staging_pcm, sizeof staging_pcm);
    staging_frames = 0;
    info->sample_rate = sample_rate;
    info->frames = PLAYER_PCM_FRAMES;
    info->input_channels = (uint8_t)channels;
    info->bitrate = bitrate;
}

static AudioDecoderResult parse_fmt(void)
{
    static const uint8_t guid_tail[14] = {
        0x00, 0x00, 0x10, 0x00, 0x80, 0x00,
        0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71, 0x00, 0x00
    };
    uint16_t format_tag = read_le16(fmt_buf + 0);
    uint16_t ch = read_le16(fmt_buf + 2);
    uint32_t rate = read_le32(fmt_buf + 4);
    uint32_t byte_rate = read_le32(fmt_buf + 8);
    uint16_t align = read_le16(fmt_buf + 12);
    uint16_t bits = read_le16(fmt_buf + 14);
    uint16_t effective_tag = format_tag;

    if ((ch != 1U && ch != 2U) || (rate != 44100U && rate != 48000U)) {
        return fail(AUDIO_DEC_UNSUPPORTED, WAV_ERR_UNSUPPORTED);
    }

    if (format_tag == WAV_FORMAT_EXTENSIBLE) {
        uint16_t cb_size;
        uint16_t valid_bits;
        if (fmt_expected < 40U) {
            return fail(AUDIO_DEC_CORRUPT, WAV_ERR_CORRUPT);
        }
        cb_size = read_le16(fmt_buf + 16);
        valid_bits = read_le16(fmt_buf + 18);
        if (cb_size < 22U || valid_bits > bits) {
            return fail(AUDIO_DEC_CORRUPT, WAV_ERR_CORRUPT);
        }
        if (fmt_buf[26] != 0x00U || fmt_buf[27] != 0x00U ||
            memcmp(fmt_buf + 28, guid_tail, 12) != 0) {
            return fail(AUDIO_DEC_UNSUPPORTED, WAV_ERR_UNSUPPORTED);
        }
        effective_tag = read_le16(fmt_buf + 24);
    }

    if (effective_tag == WAV_FORMAT_PCM) {
        if (bits == 8U) {
            codec = WAV_CODEC_PCM8;
        } else if (bits == 16U) {
            codec = WAV_CODEC_PCM16;
        } else if (bits == 24U) {
            codec = WAV_CODEC_PCM24;
        } else if (bits == 32U) {
            codec = WAV_CODEC_PCM32;
        } else {
            return fail(AUDIO_DEC_UNSUPPORTED, WAV_ERR_UNSUPPORTED);
        }
        if (align != (uint16_t)(ch * (bits / 8U))) {
            return fail(AUDIO_DEC_CORRUPT, WAV_ERR_CORRUPT);
        }
    } else if (effective_tag == WAV_FORMAT_ALAW) {
        if (bits != 8U || align != ch) {
            return fail(AUDIO_DEC_UNSUPPORTED, WAV_ERR_UNSUPPORTED);
        }
        codec = WAV_CODEC_ALAW;
    } else if (effective_tag == WAV_FORMAT_ULAW) {
        if (bits != 8U || align != ch) {
            return fail(AUDIO_DEC_UNSUPPORTED, WAV_ERR_UNSUPPORTED);
        }
        codec = WAV_CODEC_ULAW;
    } else if (effective_tag == WAV_FORMAT_IMA_ADPCM) {
        uint16_t cb_size;
        uint16_t spb;
        uint32_t max_spb;
        if (bits != 4U || fmt_expected < 20U) {
            return fail(AUDIO_DEC_UNSUPPORTED, WAV_ERR_UNSUPPORTED);
        }
        cb_size = read_le16(fmt_buf + 16);
        spb = read_le16(fmt_buf + 18);
        if (cb_size < 2U || align < (uint16_t)(4U * ch) ||
            ((uint32_t)(align - 4U * ch) % (4U * ch)) != 0U) {
            return fail(AUDIO_DEC_CORRUPT, WAV_ERR_CORRUPT);
        }
        max_spb = 1U + ((uint32_t)(align - 4U * ch) * 2U) / ch;
        if (spb == 0U || spb > max_spb) {
            return fail(AUDIO_DEC_CORRUPT, WAV_ERR_CORRUPT);
        }
        adpcm_samples_per_block = spb;
        codec = WAV_CODEC_IMA_ADPCM;
    } else {
        return fail(AUDIO_DEC_UNSUPPORTED, WAV_ERR_UNSUPPORTED);
    }

    channels = ch;
    sample_rate = rate;
    block_align = align;
    if (byte_rate != 0U && byte_rate <= UINT32_MAX / 8U) {
        bitrate = byte_rate * 8U;
    } else {
        bitrate = rate * ch * bits;
    }
    if (bitrate == 0U) {
        bitrate = 1U;
    }
    fmt_seen = true;
    return AUDIO_DEC_OK;
}

static void decode_pcm_sample_frame(const uint8_t *src, int16_t *dst)
{
    int16_t left = 0;
    int16_t right = 0;
    switch (codec) {
    case WAV_CODEC_PCM8:
        left = (int16_t)(((int32_t)src[0] - 128) * 256);
        right = channels == 2U ? (int16_t)(((int32_t)src[1] - 128) * 256) : left;
        break;
    case WAV_CODEC_PCM16:
        left = (int16_t)read_le16(src);
        right = channels == 2U ? (int16_t)read_le16(src + 2) : left;
        break;
    case WAV_CODEC_PCM24:
        left = (int16_t)((uint16_t)src[1] | ((uint16_t)src[2] << 8));
        right = channels == 2U ? (int16_t)((uint16_t)src[4] | ((uint16_t)src[5] << 8)) : left;
        break;
    case WAV_CODEC_PCM32:
        left = (int16_t)read_le16(src + 2);
        right = channels == 2U ? (int16_t)read_le16(src + 6) : left;
        break;
    case WAV_CODEC_ALAW:
        left = alaw_to_pcm16(src[0]);
        right = channels == 2U ? alaw_to_pcm16(src[1]) : left;
        break;
    case WAV_CODEC_ULAW:
        left = ulaw_to_pcm16(src[0]);
        right = channels == 2U ? ulaw_to_pcm16(src[1]) : left;
        break;
    default:
        break;
    }
    dst[0] = left;
    dst[1] = right;
}

static AudioDecoderResult decode_ima_data(uint8_t **input, size_t *bytes_left,
                                          int16_t *pcm, AudioPcmInfo *info)
{
    size_t header_bytes = (size_t)channels * 4U;
    for (;;) {
        while (ima_group_pos < ima_group_count && staging_frames < PLAYER_PCM_FRAMES) {
            staging_pcm[staging_frames * 2U + 0U] = ima_group_pcm[ima_group_pos * 2U + 0U];
            staging_pcm[staging_frames * 2U + 1U] = ima_group_pcm[ima_group_pos * 2U + 1U];
            staging_frames++;
            ima_group_pos++;
        }
        if (staging_frames == PLAYER_PCM_FRAMES) {
            emit_frame(pcm, info);
            return AUDIO_DEC_FRAME_READY;
        }
        if (ima_block_bytes_left == 0U || ima_block_samples_left == 0U) {
            if (ima_block_bytes_left != 0U) {
                size_t skip = ima_block_bytes_left;
                if (skip > *bytes_left) {
                    skip = *bytes_left;
                }
                if (skip > data_remaining) {
                    skip = data_remaining;
                }
                *input += skip;
                *bytes_left -= skip;
                data_remaining -= (uint32_t)skip;
                ima_block_bytes_left -= (uint32_t)skip;
                if (ima_block_bytes_left != 0U) {
                    return AUDIO_DEC_NEED_INPUT;
                }
            }
            if (data_remaining == 0U) {
                state = WAV_STATE_DONE;
                if (staging_frames > 0U) {
                    emit_frame(pcm, info);
                    return AUDIO_DEC_FRAME_READY;
                }
                return AUDIO_DEC_END;
            }
            if (data_remaining < header_bytes) {
                return fail(AUDIO_DEC_TRUNCATED, WAV_ERR_TRUNCATED);
            }
            if (*bytes_left < header_bytes) {
                return AUDIO_DEC_NEED_INPUT;
            }
            {
                unsigned int ch;
                for (ch = 0; ch < channels; ++ch) {
                    const uint8_t *hdr = *input + ch * 4U;
                    ima_predictor[ch] = (int16_t)read_le16(hdr);
                    ima_step_index[ch] = hdr[2];
                    if (ima_step_index[ch] > 88) {
                        ima_step_index[ch] = 88;
                    }
                }
                *input += header_bytes;
                *bytes_left -= header_bytes;
                data_remaining -= (uint32_t)header_bytes;
                ima_block_bytes_left = (data_remaining >= (uint32_t)(block_align - header_bytes)) ?
                                       (uint32_t)(block_align - header_bytes) : data_remaining;
                ima_block_samples_left = adpcm_samples_per_block;
                ima_group_pcm[0] = (int16_t)ima_predictor[0];
                ima_group_pcm[1] = channels == 2U ? (int16_t)ima_predictor[1] : (int16_t)ima_predictor[0];
                ima_group_pos = 0;
                ima_group_count = 1;
                ima_block_samples_left--;
            }
            continue;
        }
        if (ima_block_bytes_left < header_bytes) {
            return fail(AUDIO_DEC_TRUNCATED, WAV_ERR_TRUNCATED);
        }
        if (*bytes_left < header_bytes) {
            return AUDIO_DEC_NEED_INPUT;
        }
        {
            unsigned int idx;
            size_t produce = ima_block_samples_left < 8U ? ima_block_samples_left : 8U;
            const uint8_t *src = *input;
            for (idx = 0; idx < 8U; ++idx) {
                uint8_t byte0 = src[idx / 2U];
                uint8_t nib0 = (idx & 1U) == 0U ? (uint8_t)(byte0 & 0x0FU) : (uint8_t)(byte0 >> 4);
                int16_t s0 = ima_decode_nibble(nib0, 0U);
                int16_t s1 = s0;
                if (channels == 2U) {
                    uint8_t byte1 = src[4U + idx / 2U];
                    uint8_t nib1 = (idx & 1U) == 0U ? (uint8_t)(byte1 & 0x0FU) : (uint8_t)(byte1 >> 4);
                    s1 = ima_decode_nibble(nib1, 1U);
                }
                ima_group_pcm[idx * 2U + 0U] = s0;
                ima_group_pcm[idx * 2U + 1U] = s1;
            }
            *input += header_bytes;
            *bytes_left -= header_bytes;
            data_remaining -= (uint32_t)header_bytes;
            ima_block_bytes_left -= (uint32_t)header_bytes;
            ima_block_samples_left -= (uint32_t)produce;
            ima_group_pos = 0;
            ima_group_count = produce;
        }
    }
}

AudioDecoderResult wav_ext_reset(void)
{
    state = WAV_STATE_RIFF;
    codec = WAV_CODEC_NONE;
    fmt_seen = false;
    channels = 0;
    sample_rate = 0;
    block_align = 0;
    bitrate = 0;
    adpcm_samples_per_block = 0;
    data_remaining = 0;
    skip_bytes = 0;
    fmt_expected = 0;
    fmt_used = 0;
    fmt_trailing_skip = 0;
    staging_frames = 0;
    last_error = 0;
    ima_predictor[0] = 0;
    ima_predictor[1] = 0;
    ima_step_index[0] = 0;
    ima_step_index[1] = 0;
    ima_block_bytes_left = 0;
    ima_block_samples_left = 0;
    ima_group_pos = 0;
    ima_group_count = 0;
    return AUDIO_DEC_OK;
}

AudioDecoderResult wav_ext_decode(uint8_t **input, size_t *bytes_left,
                              int16_t *pcm, size_t pcm_capacity_samples,
                              AudioPcmInfo *info)
{
    if (input == NULL || bytes_left == NULL || pcm == NULL || info == NULL ||
        pcm_capacity_samples < PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS ||
        (*input == NULL && *bytes_left != 0U)) {
        return fail(AUDIO_DEC_BAD_ARGUMENT, WAV_ERR_BAD_ARG);
    }
    memset(info, 0, sizeof *info);
    last_error = 0;

    for (;;) {
        if (state == WAV_STATE_DONE) {
            *input += *bytes_left;
            *bytes_left = 0;
            if (staging_frames > 0U) {
                emit_frame(pcm, info);
                return AUDIO_DEC_FRAME_READY;
            }
            return AUDIO_DEC_END;
        }
        if (state == WAV_STATE_RIFF) {
            if (*bytes_left < 12U) {
                return AUDIO_DEC_NEED_INPUT;
            }
            if (memcmp(*input, "RIFF", 4) != 0 || memcmp(*input + 8, "WAVE", 4) != 0) {
                return fail(AUDIO_DEC_CORRUPT, WAV_ERR_CORRUPT);
            }
            *input += 12U;
            *bytes_left -= 12U;
            state = WAV_STATE_CHUNK_HEADER;
            continue;
        }
        if (state == WAV_STATE_SKIP) {
            size_t take = *bytes_left;
            if ((uint64_t)take > skip_bytes) {
                take = (size_t)skip_bytes;
            }
            *input += take;
            *bytes_left -= take;
            skip_bytes -= take;
            if (skip_bytes == 0U) {
                state = WAV_STATE_CHUNK_HEADER;
                continue;
            }
            return AUDIO_DEC_NEED_INPUT;
        }
        if (state == WAV_STATE_FMT) {
            size_t need = fmt_expected - fmt_used;
            size_t take = *bytes_left < need ? *bytes_left : need;
            if (take > 0U) {
                memcpy(fmt_buf + fmt_used, *input, take);
                *input += take;
                *bytes_left -= take;
                fmt_used += take;
            }
            if (fmt_used < fmt_expected) {
                return AUDIO_DEC_NEED_INPUT;
            }
            {
                AudioDecoderResult parsed = parse_fmt();
                if (parsed != AUDIO_DEC_OK) {
                    return parsed;
                }
            }
            if (fmt_trailing_skip > 0U) {
                skip_bytes = fmt_trailing_skip;
                fmt_trailing_skip = 0;
                state = WAV_STATE_SKIP;
            } else {
                state = WAV_STATE_CHUNK_HEADER;
            }
            continue;
        }
        if (state == WAV_STATE_CHUNK_HEADER) {
            uint32_t chunk_size;
            if (*bytes_left < 8U) {
                return AUDIO_DEC_NEED_INPUT;
            }
            chunk_size = read_le32(*input + 4);
            if (memcmp(*input, "fmt ", 4) == 0) {
                if (chunk_size < 16U) {
                    return fail(AUDIO_DEC_CORRUPT, WAV_ERR_CORRUPT);
                }
                *input += 8U;
                *bytes_left -= 8U;
                fmt_expected = chunk_size < sizeof fmt_buf ? (size_t)chunk_size : sizeof fmt_buf;
                fmt_used = 0;
                fmt_trailing_skip = (uint64_t)(chunk_size - fmt_expected) + (uint64_t)(chunk_size & 1U);
                state = WAV_STATE_FMT;
                continue;
            }
            if (memcmp(*input, "data", 4) == 0) {
                if (!fmt_seen) {
                    return fail(AUDIO_DEC_CORRUPT, WAV_ERR_CORRUPT);
                }
                *input += 8U;
                *bytes_left -= 8U;
                data_remaining = chunk_size;
                if (data_remaining == 0U) {
                    state = WAV_STATE_DONE;
                    return AUDIO_DEC_END;
                }
                state = WAV_STATE_DATA;
                continue;
            }
            *input += 8U;
            *bytes_left -= 8U;
            skip_bytes = (uint64_t)chunk_size + (uint64_t)(chunk_size & 1U);
            state = skip_bytes == 0U ? WAV_STATE_CHUNK_HEADER : WAV_STATE_SKIP;
            continue;
        }
        /* WAV_STATE_DATA */
        if (codec == WAV_CODEC_IMA_ADPCM) {
            return decode_ima_data(input, bytes_left, pcm, info);
        }
        while (staging_frames < PLAYER_PCM_FRAMES && data_remaining >= block_align) {
            if (*bytes_left < block_align) {
                return AUDIO_DEC_NEED_INPUT;
            }
            decode_pcm_sample_frame(*input, staging_pcm + staging_frames * PLAYER_PCM_CHANNELS);
            *input += block_align;
            *bytes_left -= block_align;
            data_remaining -= block_align;
            staging_frames++;
        }
        if (staging_frames == PLAYER_PCM_FRAMES) {
            emit_frame(pcm, info);
            return AUDIO_DEC_FRAME_READY;
        }
        if (data_remaining == 0U) {
            state = WAV_STATE_DONE;
            if (staging_frames > 0U) {
                emit_frame(pcm, info);
                return AUDIO_DEC_FRAME_READY;
            }
            return AUDIO_DEC_END;
        }
        if (data_remaining < block_align) {
            return fail(AUDIO_DEC_TRUNCATED, WAV_ERR_TRUNCATED);
        }
        return AUDIO_DEC_NEED_INPUT;
    }
}

AudioDecoderResult wav_ext_finish(int16_t *pcm, size_t pcm_capacity_samples,
                              AudioPcmInfo *info)
{
    if (pcm == NULL || info == NULL ||
        pcm_capacity_samples < PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS) {
        return fail(AUDIO_DEC_BAD_ARGUMENT, WAV_ERR_BAD_ARG);
    }
    memset(info, 0, sizeof *info);
    last_error = 0;
    if (state == WAV_STATE_DONE) {
        if (staging_frames > 0U) {
            emit_frame(pcm, info);
            return AUDIO_DEC_FRAME_READY;
        }
        return AUDIO_DEC_END;
    }
    return fail(AUDIO_DEC_TRUNCATED, WAV_ERR_TRUNCATED);
}

int wav_ext_last_error(void)
{
    return last_error;
}
