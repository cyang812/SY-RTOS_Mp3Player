#include "aiff_stream.h"
#include <stdbool.h>
#include <limits.h>
#include <string.h>
#include "player_config.h"
#include "decoder_sdram.h"

#define AIFF_ERR_BAD_ARG     (-30000)
#define AIFF_ERR_UNSUPPORTED (-30001)
#define AIFF_ERR_CORRUPT     (-30002)
#define AIFF_ERR_TRUNCATED   (-30003)

typedef enum {
    AIFF_STATE_FORM,
    AIFF_STATE_CHUNK_HEADER,
    AIFF_STATE_COMM,
    AIFF_STATE_SSND_HEADER,
    AIFF_STATE_SKIP,
    AIFF_STATE_SKIP_SSND_OFFSET,
    AIFF_STATE_DATA,
    AIFF_STATE_DONE
} AiffState;

typedef enum {
    AIFF_CODEC_NONE,
    AIFF_CODEC_PCM8,
    AIFF_CODEC_PCM16_BE,
    AIFF_CODEC_PCM16_LE,
    AIFF_CODEC_PCM24_BE,
    AIFF_CODEC_PCM24_LE,
    AIFF_CODEC_PCM32_BE,
    AIFF_CODEC_PCM32_LE,
    AIFF_CODEC_ALAW,
    AIFF_CODEC_ULAW
} AiffCodec;

static AiffState state;
static AiffCodec codec;
static bool is_aifc;
static bool comm_seen;
static uint16_t channels;
static uint32_t sample_rate;
static uint32_t frames_remaining;
static uint16_t frame_bytes;
static uint32_t bitrate;
static uint64_t skip_bytes;
static uint8_t comm_buf[22];
static size_t comm_expected;
static size_t comm_used;
static uint64_t comm_trailing_skip;
static uint32_t ssnd_chunk_size;
#define staging_pcm (decoder_sdram.pcm_staging.staging_pcm)
static size_t staging_frames;
static int last_error;

static uint16_t read_be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static uint16_t read_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t read_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) |
           ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) |
           (uint32_t)p[3];
}

static uint64_t read_be64(const uint8_t *p)
{
    return ((uint64_t)read_be32(p) << 32) | (uint64_t)read_be32(p + 4);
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

static bool parse_ieee_extended_rate(const uint8_t *bytes, uint32_t *rate_out)
{
    uint16_t exp_field = read_be16(bytes);
    uint64_t mantissa = read_be64(bytes + 2);
    uint16_t exponent = (uint16_t)(exp_field & 0x7FFFU);
    unsigned int shift;
    if ((exp_field & 0x8000U) != 0U || exponent == 0x7FFFU ||
        exponent < 16383U || exponent > 16383U + 30U ||
        (mantissa & (UINT64_C(1) << 63)) == 0U) {
        return false;
    }
    shift = 63U - (unsigned int)(exponent - 16383U);
    if (shift > 0U && (mantissa & ((UINT64_C(1) << shift) - 1U)) != 0U) {
        return false;
    }
    *rate_out = (uint32_t)(mantissa >> shift);
    return true;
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

static AudioDecoderResult parse_comm(void)
{
    uint16_t ch = read_be16(comm_buf + 0);
    uint32_t num_frames = read_be32(comm_buf + 2);
    uint16_t bits = read_be16(comm_buf + 6);
    uint32_t rate = 0;
    uint16_t bytes_per_sample;
    bool little_endian = false;

    if (!parse_ieee_extended_rate(comm_buf + 8, &rate)) {
        return fail(AUDIO_DEC_UNSUPPORTED, AIFF_ERR_UNSUPPORTED);
    }
    if ((ch != 1U && ch != 2U) || (rate != 44100U && rate != 48000U)) {
        return fail(AUDIO_DEC_UNSUPPORTED, AIFF_ERR_UNSUPPORTED);
    }

    if (is_aifc) {
        const uint8_t *comp = comm_buf + 18;
        if (memcmp(comp, "NONE", 4) == 0) {
            little_endian = false;
        } else if (memcmp(comp, "sowt", 4) == 0) {
            little_endian = true;
        } else if (memcmp(comp, "alaw", 4) == 0 || memcmp(comp, "ALAW", 4) == 0) {
            codec = AIFF_CODEC_ALAW;
            channels = ch;
            sample_rate = rate;
            frames_remaining = num_frames;
            frame_bytes = ch;
            bitrate = rate * ch * 8U;
            comm_seen = true;
            return AUDIO_DEC_OK;
        } else if (memcmp(comp, "ulaw", 4) == 0 || memcmp(comp, "ULAW", 4) == 0) {
            codec = AIFF_CODEC_ULAW;
            channels = ch;
            sample_rate = rate;
            frames_remaining = num_frames;
            frame_bytes = ch;
            bitrate = rate * ch * 8U;
            comm_seen = true;
            return AUDIO_DEC_OK;
        } else {
            return fail(AUDIO_DEC_UNSUPPORTED, AIFF_ERR_UNSUPPORTED);
        }
    }

    if (bits == 8U) {
        codec = AIFF_CODEC_PCM8;
        bytes_per_sample = 1U;
    } else if (bits == 16U) {
        codec = little_endian ? AIFF_CODEC_PCM16_LE : AIFF_CODEC_PCM16_BE;
        bytes_per_sample = 2U;
    } else if (bits == 24U) {
        codec = little_endian ? AIFF_CODEC_PCM24_LE : AIFF_CODEC_PCM24_BE;
        bytes_per_sample = 3U;
    } else if (bits == 32U) {
        codec = little_endian ? AIFF_CODEC_PCM32_LE : AIFF_CODEC_PCM32_BE;
        bytes_per_sample = 4U;
    } else {
        return fail(AUDIO_DEC_UNSUPPORTED, AIFF_ERR_UNSUPPORTED);
    }

    channels = ch;
    sample_rate = rate;
    frames_remaining = num_frames;
    frame_bytes = (uint16_t)(ch * bytes_per_sample);
    bitrate = rate * ch * bits;
    comm_seen = true;
    return AUDIO_DEC_OK;
}

static void decode_sample_frame(const uint8_t *src, int16_t *dst)
{
    int16_t left = 0;
    int16_t right = 0;
    switch (codec) {
    case AIFF_CODEC_PCM8:
        left = (int16_t)((int32_t)(int8_t)src[0] * 256);
        right = channels == 2U ? (int16_t)((int32_t)(int8_t)src[1] * 256) : left;
        break;
    case AIFF_CODEC_PCM16_BE:
        left = (int16_t)read_be16(src);
        right = channels == 2U ? (int16_t)read_be16(src + 2) : left;
        break;
    case AIFF_CODEC_PCM16_LE:
        left = (int16_t)read_le16(src);
        right = channels == 2U ? (int16_t)read_le16(src + 2) : left;
        break;
    case AIFF_CODEC_PCM24_BE:
        left = (int16_t)read_be16(src);
        right = channels == 2U ? (int16_t)read_be16(src + 3) : left;
        break;
    case AIFF_CODEC_PCM24_LE:
        left = (int16_t)read_le16(src + 1);
        right = channels == 2U ? (int16_t)read_le16(src + 4) : left;
        break;
    case AIFF_CODEC_PCM32_BE:
        left = (int16_t)read_be16(src);
        right = channels == 2U ? (int16_t)read_be16(src + 4) : left;
        break;
    case AIFF_CODEC_PCM32_LE:
        left = (int16_t)read_le16(src + 2);
        right = channels == 2U ? (int16_t)read_le16(src + 6) : left;
        break;
    case AIFF_CODEC_ALAW:
        left = alaw_to_pcm16(src[0]);
        right = channels == 2U ? alaw_to_pcm16(src[1]) : left;
        break;
    case AIFF_CODEC_ULAW:
        left = ulaw_to_pcm16(src[0]);
        right = channels == 2U ? ulaw_to_pcm16(src[1]) : left;
        break;
    default:
        break;
    }
    dst[0] = left;
    dst[1] = right;
}

AudioDecoderResult aiff_reset(void)
{
    state = AIFF_STATE_FORM;
    codec = AIFF_CODEC_NONE;
    is_aifc = false;
    comm_seen = false;
    channels = 0;
    sample_rate = 0;
    frames_remaining = 0;
    frame_bytes = 0;
    bitrate = 0;
    skip_bytes = 0;
    comm_expected = 0;
    comm_used = 0;
    comm_trailing_skip = 0;
    ssnd_chunk_size = 0;
    staging_frames = 0;
    last_error = 0;
    return AUDIO_DEC_OK;
}

AudioDecoderResult aiff_decode(uint8_t **input, size_t *bytes_left,
                               int16_t *pcm, size_t pcm_capacity_samples,
                               AudioPcmInfo *info)
{
    if (input == NULL || bytes_left == NULL || pcm == NULL || info == NULL ||
        pcm_capacity_samples < PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS ||
        (*input == NULL && *bytes_left != 0U)) {
        return fail(AUDIO_DEC_BAD_ARGUMENT, AIFF_ERR_BAD_ARG);
    }
    memset(info, 0, sizeof *info);
    last_error = 0;

    for (;;) {
        if (state == AIFF_STATE_DONE) {
            *input += *bytes_left;
            *bytes_left = 0;
            if (staging_frames > 0U) {
                emit_frame(pcm, info);
                return AUDIO_DEC_FRAME_READY;
            }
            return AUDIO_DEC_END;
        }
        if (state == AIFF_STATE_FORM) {
            if (*bytes_left < 12U) {
                return AUDIO_DEC_NEED_INPUT;
            }
            if (memcmp(*input, "FORM", 4) != 0) {
                return fail(AUDIO_DEC_CORRUPT, AIFF_ERR_CORRUPT);
            }
            if (memcmp(*input + 8, "AIFF", 4) == 0) {
                is_aifc = false;
            } else if (memcmp(*input + 8, "AIFC", 4) == 0) {
                is_aifc = true;
            } else {
                return fail(AUDIO_DEC_UNSUPPORTED, AIFF_ERR_UNSUPPORTED);
            }
            *input += 12U;
            *bytes_left -= 12U;
            state = AIFF_STATE_CHUNK_HEADER;
            continue;
        }
        if (state == AIFF_STATE_SKIP || state == AIFF_STATE_SKIP_SSND_OFFSET) {
            size_t take = *bytes_left;
            if ((uint64_t)take > skip_bytes) {
                take = (size_t)skip_bytes;
            }
            *input += take;
            *bytes_left -= take;
            skip_bytes -= take;
            if (skip_bytes == 0U) {
                state = state == AIFF_STATE_SKIP ? AIFF_STATE_CHUNK_HEADER : AIFF_STATE_DATA;
                continue;
            }
            return AUDIO_DEC_NEED_INPUT;
        }
        if (state == AIFF_STATE_COMM) {
            size_t need = comm_expected - comm_used;
            size_t take = *bytes_left < need ? *bytes_left : need;
            if (take > 0U) {
                memcpy(comm_buf + comm_used, *input, take);
                *input += take;
                *bytes_left -= take;
                comm_used += take;
            }
            if (comm_used < comm_expected) {
                return AUDIO_DEC_NEED_INPUT;
            }
            {
                AudioDecoderResult parsed = parse_comm();
                if (parsed != AUDIO_DEC_OK) {
                    return parsed;
                }
            }
            if (comm_trailing_skip > 0U) {
                skip_bytes = comm_trailing_skip;
                comm_trailing_skip = 0;
                state = AIFF_STATE_SKIP;
            } else {
                state = AIFF_STATE_CHUNK_HEADER;
            }
            continue;
        }
        if (state == AIFF_STATE_SSND_HEADER) {
            uint32_t offset;
            uint64_t available;
            uint64_t required;
            if (*bytes_left < 8U) {
                return AUDIO_DEC_NEED_INPUT;
            }
            offset = read_be32(*input);
            *input += 8U;
            *bytes_left -= 8U;
            if (offset > ssnd_chunk_size - 8U) {
                return fail(AUDIO_DEC_CORRUPT, AIFF_ERR_CORRUPT);
            }
            available = (uint64_t)(ssnd_chunk_size - 8U - offset);
            required = (uint64_t)frames_remaining * (uint64_t)frame_bytes;
            if (available < required) {
                return fail(AUDIO_DEC_TRUNCATED, AIFF_ERR_TRUNCATED);
            }
            if (frames_remaining == 0U) {
                state = AIFF_STATE_DONE;
                return AUDIO_DEC_END;
            }
            if (offset > 0U) {
                skip_bytes = offset;
                state = AIFF_STATE_SKIP_SSND_OFFSET;
            } else {
                state = AIFF_STATE_DATA;
            }
            continue;
        }
        if (state == AIFF_STATE_CHUNK_HEADER) {
            uint32_t chunk_size;
            if (*bytes_left < 8U) {
                return AUDIO_DEC_NEED_INPUT;
            }
            chunk_size = read_be32(*input + 4);
            if (memcmp(*input, "COMM", 4) == 0) {
                size_t min_size = is_aifc ? 22U : 18U;
                if (chunk_size < min_size) {
                    return fail(AUDIO_DEC_CORRUPT, AIFF_ERR_CORRUPT);
                }
                *input += 8U;
                *bytes_left -= 8U;
                comm_expected = min_size;
                comm_used = 0;
                comm_trailing_skip = (uint64_t)(chunk_size - min_size) + (uint64_t)(chunk_size & 1U);
                state = AIFF_STATE_COMM;
                continue;
            }
            if (memcmp(*input, "SSND", 4) == 0) {
                if (!comm_seen) {
                    return fail(AUDIO_DEC_UNSUPPORTED, AIFF_ERR_UNSUPPORTED);
                }
                if (chunk_size < 8U) {
                    return fail(AUDIO_DEC_CORRUPT, AIFF_ERR_CORRUPT);
                }
                *input += 8U;
                *bytes_left -= 8U;
                ssnd_chunk_size = chunk_size;
                state = AIFF_STATE_SSND_HEADER;
                continue;
            }
            *input += 8U;
            *bytes_left -= 8U;
            skip_bytes = (uint64_t)chunk_size + (uint64_t)(chunk_size & 1U);
            state = skip_bytes == 0U ? AIFF_STATE_CHUNK_HEADER : AIFF_STATE_SKIP;
            continue;
        }
        /* AIFF_STATE_DATA */
        while (staging_frames < PLAYER_PCM_FRAMES && frames_remaining > 0U) {
            if (*bytes_left < frame_bytes) {
                return AUDIO_DEC_NEED_INPUT;
            }
            decode_sample_frame(*input, staging_pcm + staging_frames * PLAYER_PCM_CHANNELS);
            *input += frame_bytes;
            *bytes_left -= frame_bytes;
            frames_remaining--;
            staging_frames++;
        }
        if (staging_frames == PLAYER_PCM_FRAMES) {
            emit_frame(pcm, info);
            return AUDIO_DEC_FRAME_READY;
        }
        if (frames_remaining == 0U) {
            state = AIFF_STATE_DONE;
            if (staging_frames > 0U) {
                emit_frame(pcm, info);
                return AUDIO_DEC_FRAME_READY;
            }
            return AUDIO_DEC_END;
        }
        return AUDIO_DEC_NEED_INPUT;
    }
}

AudioDecoderResult aiff_finish(int16_t *pcm, size_t pcm_capacity_samples,
                               AudioPcmInfo *info)
{
    if (pcm == NULL || info == NULL ||
        pcm_capacity_samples < PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS) {
        return fail(AUDIO_DEC_BAD_ARGUMENT, AIFF_ERR_BAD_ARG);
    }
    memset(info, 0, sizeof *info);
    last_error = 0;
    if (state == AIFF_STATE_DONE) {
        if (staging_frames > 0U) {
            emit_frame(pcm, info);
            return AUDIO_DEC_FRAME_READY;
        }
        return AUDIO_DEC_END;
    }
    return fail(AUDIO_DEC_TRUNCATED, AIFF_ERR_TRUNCATED);
}

int aiff_last_error(void)
{
    return last_error;
}
