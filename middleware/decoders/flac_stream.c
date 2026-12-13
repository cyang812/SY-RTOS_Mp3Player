#include "flac_stream.h"
#include "decoder_sdram.h"
#include <stdbool.h>
#include <limits.h>
#include <string.h>
#include "player_config.h"

#define FLAC_RESYNC_MAX_BYTES   131072U

#define FLAC_ERR_BAD_ARG     (-40000)
#define FLAC_ERR_UNSUPPORTED (-40001)
#define FLAC_ERR_CORRUPT     (-40002)
#define FLAC_ERR_TRUNCATED   (-40003)

typedef enum {
    FLAC_STATE_MAGIC,
    FLAC_STATE_META_HEADER,
    FLAC_STATE_STREAMINFO,
    FLAC_STATE_META_SKIP,
    FLAC_STATE_RESYNC,
    FLAC_STATE_FRAMES,
    FLAC_STATE_DONE
} FlacState;

typedef struct {
    const uint8_t *data;
    size_t size;
    size_t byte_pos;
    uint32_t bit_buf;
    unsigned int bit_count;
} BitReader;

static FlacState state;
static bool streaminfo_seen;
static bool meta_is_last;
static uint32_t meta_skip_bytes;
static uint8_t streaminfo_buf[34];
static size_t streaminfo_used;

static uint32_t stream_sample_rate;
static uint8_t stream_channels;
static uint8_t stream_bps;
static uint16_t stream_max_block_size;
static uint64_t stream_total_samples;
static size_t stream_frame_fill_target;
static uint32_t current_bitrate;
static uint32_t resync_discarded;
static int last_error;

#define frame_buf (decoder_sdram.flac.frame_buf)
#define subframes (decoder_sdram.flac.subframes)
#define pcm_queue (decoder_sdram.flac.pcm_queue)

static size_t frame_used;
static size_t pcm_head;
static size_t pcm_count;

static AudioDecoderResult fail(AudioDecoderResult result, int detail)
{
    last_error = detail;
    return result;
}

static uint16_t read_be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static uint32_t read_be24(const uint8_t *p)
{
    return ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | (uint32_t)p[2];
}

static uint8_t flac_crc8(const uint8_t *data, size_t length)
{
    uint8_t crc = 0;
    size_t i;
    for (i = 0; i < length; ++i) {
        unsigned int bit;
        crc ^= data[i];
        for (bit = 0; bit < 8U; ++bit) {
            if ((crc & 0x80U) != 0U) {
                crc = (uint8_t)(((unsigned int)crc << 1) ^ 0x07U);
            } else {
                crc = (uint8_t)((unsigned int)crc << 1);
            }
        }
    }
    return crc;
}

static const uint16_t flac_crc16_table[256] = {
    0x0000U, 0x8005U, 0x800FU, 0x000AU, 0x801BU, 0x001EU, 0x0014U, 0x8011U,
    0x8033U, 0x0036U, 0x003CU, 0x8039U, 0x0028U, 0x802DU, 0x8027U, 0x0022U,
    0x8063U, 0x0066U, 0x006CU, 0x8069U, 0x0078U, 0x807DU, 0x8077U, 0x0072U,
    0x0050U, 0x8055U, 0x805FU, 0x005AU, 0x804BU, 0x004EU, 0x0044U, 0x8041U,
    0x80C3U, 0x00C6U, 0x00CCU, 0x80C9U, 0x00D8U, 0x80DDU, 0x80D7U, 0x00D2U,
    0x00F0U, 0x80F5U, 0x80FFU, 0x00FAU, 0x80EBU, 0x00EEU, 0x00E4U, 0x80E1U,
    0x00A0U, 0x80A5U, 0x80AFU, 0x00AAU, 0x80BBU, 0x00BEU, 0x00B4U, 0x80B1U,
    0x8093U, 0x0096U, 0x009CU, 0x8099U, 0x0088U, 0x808DU, 0x8087U, 0x0082U,
    0x8183U, 0x0186U, 0x018CU, 0x8189U, 0x0198U, 0x819DU, 0x8197U, 0x0192U,
    0x01B0U, 0x81B5U, 0x81BFU, 0x01BAU, 0x81ABU, 0x01AEU, 0x01A4U, 0x81A1U,
    0x01E0U, 0x81E5U, 0x81EFU, 0x01EAU, 0x81FBU, 0x01FEU, 0x01F4U, 0x81F1U,
    0x81D3U, 0x01D6U, 0x01DCU, 0x81D9U, 0x01C8U, 0x81CDU, 0x81C7U, 0x01C2U,
    0x0140U, 0x8145U, 0x814FU, 0x014AU, 0x815BU, 0x015EU, 0x0154U, 0x8151U,
    0x8173U, 0x0176U, 0x017CU, 0x8179U, 0x0168U, 0x816DU, 0x8167U, 0x0162U,
    0x8123U, 0x0126U, 0x012CU, 0x8129U, 0x0138U, 0x813DU, 0x8137U, 0x0132U,
    0x0110U, 0x8115U, 0x811FU, 0x011AU, 0x810BU, 0x010EU, 0x0104U, 0x8101U,
    0x8303U, 0x0306U, 0x030CU, 0x8309U, 0x0318U, 0x831DU, 0x8317U, 0x0312U,
    0x0330U, 0x8335U, 0x833FU, 0x033AU, 0x832BU, 0x032EU, 0x0324U, 0x8321U,
    0x0360U, 0x8365U, 0x836FU, 0x036AU, 0x837BU, 0x037EU, 0x0374U, 0x8371U,
    0x8353U, 0x0356U, 0x035CU, 0x8359U, 0x0348U, 0x834DU, 0x8347U, 0x0342U,
    0x03C0U, 0x83C5U, 0x83CFU, 0x03CAU, 0x83DBU, 0x03DEU, 0x03D4U, 0x83D1U,
    0x83F3U, 0x03F6U, 0x03FCU, 0x83F9U, 0x03E8U, 0x83EDU, 0x83E7U, 0x03E2U,
    0x83A3U, 0x03A6U, 0x03ACU, 0x83A9U, 0x03B8U, 0x83BDU, 0x83B7U, 0x03B2U,
    0x0390U, 0x8395U, 0x839FU, 0x039AU, 0x838BU, 0x038EU, 0x0384U, 0x8381U,
    0x0280U, 0x8285U, 0x828FU, 0x028AU, 0x829BU, 0x029EU, 0x0294U, 0x8291U,
    0x82B3U, 0x02B6U, 0x02BCU, 0x82B9U, 0x02A8U, 0x82ADU, 0x82A7U, 0x02A2U,
    0x82E3U, 0x02E6U, 0x02ECU, 0x82E9U, 0x02F8U, 0x82FDU, 0x82F7U, 0x02F2U,
    0x02D0U, 0x82D5U, 0x82DFU, 0x02DAU, 0x82CBU, 0x02CEU, 0x02C4U, 0x82C1U,
    0x8243U, 0x0246U, 0x024CU, 0x8249U, 0x0258U, 0x825DU, 0x8257U, 0x0252U,
    0x0270U, 0x8275U, 0x827FU, 0x027AU, 0x826BU, 0x026EU, 0x0264U, 0x8261U,
    0x0220U, 0x8225U, 0x822FU, 0x022AU, 0x823BU, 0x023EU, 0x0234U, 0x8231U,
    0x8213U, 0x0216U, 0x021CU, 0x8219U, 0x0208U, 0x820DU, 0x8207U, 0x0202U
};

static const uint8_t clz8_table[256] = {
    8,7,6,6,5,5,5,5,4,4,4,4,4,4,4,4,3,3,3,3,3,3,3,3,3,3,3,3,3,3,3,3,
    2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,
    1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,
    1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0
};

static uint16_t flac_crc16(const uint8_t *data, size_t length)
{
    uint16_t crc = 0;
    size_t i;
    for (i = 0; i < length; ++i) {
        crc = (uint16_t)((crc << 8) ^ flac_crc16_table[((crc >> 8) ^ data[i]) & 0xFFU]);
    }
    return crc;
}

/* For two's-complement 64-bit values and 0 <= shift < 32, the low 32 bits of an
 * arithmetic right shift equal the low 32 bits of a logical right shift. */
static int32_t asr64_to_s32(int64_t value, unsigned int shift)
{
    return (int32_t)(uint32_t)((uint64_t)value >> shift);
}

static size_t default_frame_fill_target(uint16_t max_bs, uint8_t bps, uint32_t max_frame_size)
{
    if (max_bs < 2048U) {
        return 0U;
    }
    if (max_frame_size > 0U) {
        return max_frame_size <= 24576U ? (size_t)max_frame_size : 24576U;
    }
    return bps >= 24U ? 24576U : 16384U;
}

static int16_t clamp_s16(int32_t value)
{
    if (value > 32767) {
        return 32767;
    }
    if (value < -32768) {
        return -32768;
    }
    return (int16_t)value;
}

static void br_init(BitReader *br, const uint8_t *data, size_t size)
{
    br->data = data;
    br->size = size;
    br->byte_pos = 0;
    br->bit_buf = 0;
    br->bit_count = 0;
}

static size_t br_byte_offset(const BitReader *br)
{
    return br->byte_pos - (size_t)(br->bit_count >> 3);
}

static void br_fill(BitReader *br)
{
    while (br->bit_count <= 24U && br->byte_pos < br->size) {
        br->bit_buf = (br->bit_buf << 8) | br->data[br->byte_pos++];
        br->bit_count += 8U;
    }
}

static bool br_read_bits_le24(BitReader *br, unsigned int count, uint32_t *out)
{
    if (br->bit_count < count) {
        br_fill(br);
        if (br->bit_count < count) {
            return false;
        }
    }
    br->bit_count -= count;
    *out = (br->bit_buf >> br->bit_count) & ((UINT32_C(1) << count) - 1U);
    return true;
}

static bool br_read_bits(BitReader *br, unsigned int count, uint32_t *out)
{
    if (count == 0U) {
        *out = 0U;
        return true;
    }
    if (count <= 24U) {
        return br_read_bits_le24(br, count, out);
    }
    {
        uint32_t hi;
        uint32_t lo;
        unsigned int first = count - 16U;
        if (!br_read_bits_le24(br, first, &hi) || !br_read_bits_le24(br, 16U, &lo)) {
            return false;
        }
        *out = (hi << 16) | lo;
        return true;
    }
}

static bool br_read_signed(BitReader *br, unsigned int count, int32_t *out)
{
    uint32_t raw;
    if (!br_read_bits(br, count, &raw)) {
        return false;
    }
    if (count > 0U && count < 32U && (raw & (UINT32_C(1) << (count - 1U))) != 0U) {
        raw |= ~((UINT32_C(1) << count) - 1U);
    }
    *out = (int32_t)raw;
    return true;
}

static bool br_read_unary(BitReader *br, uint32_t *zeros_out)
{
    uint32_t zeros = 0;
    for (;;) {
        if (br->bit_count == 0U) {
            br_fill(br);
            if (br->bit_count == 0U) {
                return false;
            }
        }
        {
            uint32_t shifted = br->bit_buf << (32U - br->bit_count);
            if (shifted != 0U) {
                unsigned int lz = 0U;
                uint32_t v = shifted;
                if ((v & 0xFFFF0000U) == 0U) { lz += 16U; v <<= 16; }
                if ((v & 0xFF000000U) == 0U) { lz += 8U; v <<= 8; }
                lz += clz8_table[v >> 24];
                br->bit_count -= (lz + 1U);
                *zeros_out = zeros + lz;
                return true;
            }
            zeros += br->bit_count;
            br->bit_count = 0U;
            if (zeros > 1000000U) {
                return false;
            }
        }
    }
}

static bool br_align_zero(BitReader *br)
{
    unsigned int rem = br->bit_count & 7U;
    if (rem > 0U) {
        uint32_t pad;
        if (!br_read_bits(br, rem, &pad)) {
            return false;
        }
        if (pad != 0U) {
            return false;
        }
    }
    return true;
}

static bool br_read_utf8(BitReader *br, bool allow_seven, uint64_t *value_out)
{
    uint32_t first;
    unsigned int extra = 0;
    uint64_t value;
    unsigned int i;
    if (!br_read_bits(br, 8U, &first)) {
        return false;
    }
    if ((first & 0x80U) == 0U) {
        *value_out = first;
        return true;
    }
    if ((first & 0xE0U) == 0xC0U) {
        extra = 1U;
        value = first & 0x1FU;
    } else if ((first & 0xF0U) == 0xE0U) {
        extra = 2U;
        value = first & 0x0FU;
    } else if ((first & 0xF8U) == 0xF0U) {
        extra = 3U;
        value = first & 0x07U;
    } else if ((first & 0xFCU) == 0xF8U) {
        extra = 4U;
        value = first & 0x03U;
    } else if ((first & 0xFEU) == 0xFCU) {
        extra = 5U;
        value = first & 0x01U;
    } else if (allow_seven && first == 0xFEU) {
        extra = 6U;
        value = 0;
    } else {
        return false;
    }
    for (i = 0; i < extra; ++i) {
        uint32_t cont;
        if (!br_read_bits(br, 8U, &cont)) {
            return false;
        }
        if ((cont & 0xC0U) != 0x80U) {
            return false;
        }
        value = (value << 6) | (cont & 0x3FU);
    }
    *value_out = value;
    return true;
}

static AudioDecoderResult parse_streaminfo(void)
{
    uint16_t min_bs = read_be16(streaminfo_buf + 0);
    uint16_t max_bs = read_be16(streaminfo_buf + 2);
    uint32_t max_frame_size = read_be24(streaminfo_buf + 7);
    uint32_t rate = ((uint32_t)streaminfo_buf[10] << 12) |
                    ((uint32_t)streaminfo_buf[11] << 4) |
                    ((uint32_t)streaminfo_buf[12] >> 4);
    uint8_t ch = (uint8_t)(((streaminfo_buf[12] >> 1) & 0x07U) + 1U);
    uint8_t bps = (uint8_t)((((streaminfo_buf[12] & 0x01U) << 4) |
                             (streaminfo_buf[13] >> 4)) + 1U);
    uint64_t total_samples = ((uint64_t)(streaminfo_buf[13] & 0x0FU) << 32) |
                             ((uint64_t)streaminfo_buf[14] << 24) |
                             ((uint64_t)streaminfo_buf[15] << 16) |
                             ((uint64_t)streaminfo_buf[16] << 8) |
                             (uint64_t)streaminfo_buf[17];

    if (min_bs < 16U || max_bs < min_bs) {
        return fail(AUDIO_DEC_CORRUPT, FLAC_ERR_CORRUPT);
    }
    if (max_bs > FLAC_MAX_BLOCK_SIZE ||
        (rate != 44100U && rate != 48000U) ||
        (ch != 1U && ch != 2U) ||
        (bps != 8U && bps != 16U && bps != 24U)) {
        return fail(AUDIO_DEC_UNSUPPORTED, FLAC_ERR_UNSUPPORTED);
    }
    stream_sample_rate = rate;
    stream_channels = ch;
    stream_bps = bps;
    stream_max_block_size = max_bs;
    stream_total_samples = total_samples;
    stream_frame_fill_target = default_frame_fill_target(max_bs, bps, max_frame_size);
    streaminfo_seen = true;
    return AUDIO_DEC_OK;
}

static int decode_residual(BitReader *br, uint32_t block_size, uint32_t pred_order,
                           int32_t *out)
{
    uint32_t method;
    uint32_t part_order;
    uint32_t partitions;
    uint32_t part_samples;
    uint32_t param_bits;
    uint32_t escape;
    uint32_t p;
    uint32_t out_idx = pred_order;

    if (!br_read_bits(br, 2U, &method) || !br_read_bits(br, 4U, &part_order)) {
        return 0; /* need more input */
    }
    if (method > 1U) {
        return -1; /* corrupt */
    }
    param_bits = method == 0U ? 4U : 5U;
    escape = method == 0U ? 15U : 31U;
    partitions = UINT32_C(1) << part_order;
    if ((block_size % partitions) != 0U) {
        return -1;
    }
    part_samples = block_size >> part_order;
    if (part_samples < pred_order) {
        return -1;
    }

    for (p = 0; p < partitions; ++p) {
        uint32_t param;
        uint32_t count = p == 0U ? (part_samples - pred_order) : part_samples;
        uint32_t i;
        if (!br_read_bits(br, param_bits, &param)) {
            return 0;
        }
        if (param == escape) {
            uint32_t raw_bits;
            if (!br_read_bits(br, 5U, &raw_bits)) {
                return 0;
            }
            if (raw_bits == 0U) {
                for (i = 0; i < count; ++i) {
                    out[out_idx++] = 0;
                }
            } else {
                for (i = 0; i < count; ++i) {
                    int32_t sample;
                    if (!br_read_signed(br, raw_bits, &sample)) {
                        return 0;
                    }
                    out[out_idx++] = sample;
                }
            }
        } else {
            for (i = 0; i < count; ++i) {
                uint32_t q;
                uint32_t r = 0;
                uint32_t u;
                if (!br_read_unary(br, &q)) {
                    return 0;
                }
                if (param > 0U && !br_read_bits(br, param, &r)) {
                    return 0;
                }
                if (q > (UINT32_MAX >> param)) {
                    return -1;
                }
                u = (q << param) | r;
                out[out_idx++] = (u & 1U) != 0U ? -(int32_t)(u >> 1) - 1 : (int32_t)(u >> 1);
            }
        }
    }
    return 1;
}

static int decode_subframe(BitReader *br, uint32_t block_size, unsigned int bps,
                           int32_t *out)
{
    uint32_t pad;
    uint32_t type;
    uint32_t wasted_flag;
    uint32_t wasted = 0;
    unsigned int eff_bps;
    uint32_t i;

    if (!br_read_bits(br, 1U, &pad) ||
        !br_read_bits(br, 6U, &type) ||
        !br_read_bits(br, 1U, &wasted_flag)) {
        return 0;
    }
    if (pad != 0U) {
        return -1;
    }
    if (wasted_flag != 0U) {
        if (!br_read_unary(br, &wasted)) {
            return 0;
        }
        wasted += 1U;
        if (wasted >= bps) {
            return -1;
        }
    }
    eff_bps = bps - wasted;

    if (type == 0U) {
        /* CONSTANT */
        int32_t val;
        if (!br_read_signed(br, eff_bps, &val)) {
            return 0;
        }
        for (i = 0; i < block_size; ++i) {
            out[i] = val;
        }
    } else if (type == 1U) {
        /* VERBATIM */
        for (i = 0; i < block_size; ++i) {
            if (!br_read_signed(br, eff_bps, &out[i])) {
                return 0;
            }
        }
    } else if (type >= 8U && type <= 12U) {
        /* FIXED */
        uint32_t order = type - 8U;
        int res;
        if (order > block_size) {
            return -1;
        }
        for (i = 0; i < order; ++i) {
            if (!br_read_signed(br, eff_bps, &out[i])) {
                return 0;
            }
        }
        res = decode_residual(br, block_size, order, out);
        if (res <= 0) {
            return res;
        }
        for (i = order; i < block_size; ++i) {
            int64_t pred = 0;
            if (order == 1U) {
                pred = (int64_t)out[i - 1U];
            } else if (order == 2U) {
                pred = 2 * (int64_t)out[i - 1U] - (int64_t)out[i - 2U];
            } else if (order == 3U) {
                pred = 3 * (int64_t)out[i - 1U] - 3 * (int64_t)out[i - 2U] + (int64_t)out[i - 3U];
            } else if (order == 4U) {
                pred = 4 * (int64_t)out[i - 1U] - 6 * (int64_t)out[i - 2U] +
                       4 * (int64_t)out[i - 3U] - (int64_t)out[i - 4U];
            }
            out[i] = (int32_t)((int64_t)out[i] + pred);
        }
    } else if (type >= 32U) {
        /* LPC */
        uint32_t order = (type - 32U) + 1U;
        uint32_t qlp_prec;
        int32_t qlp_shift;
        int32_t coeffs[32];
        int res;
        if (order > block_size || order > 32U) {
            return -1;
        }
        for (i = 0; i < order; ++i) {
            if (!br_read_signed(br, eff_bps, &out[i])) {
                return 0;
            }
        }
        if (!br_read_bits(br, 4U, &qlp_prec) || !br_read_signed(br, 5U, &qlp_shift)) {
            return 0;
        }
        if (qlp_prec == 15U || qlp_shift < 0) {
            return -1;
        }
        qlp_prec += 1U;
        for (i = 0; i < order; ++i) {
            if (!br_read_signed(br, qlp_prec, &coeffs[i])) {
                return 0;
            }
        }
        res = decode_residual(br, block_size, order, out);
        if (res <= 0) {
            return res;
        }
        if (order <= 12U && eff_bps <= 17U && qlp_prec <= 12U) {
            unsigned int shift = (unsigned int)qlp_shift;
            for (i = order; i < block_size; ++i) {
                int32_t sum = 0;
                const int32_t *hist = &out[i - 1U];
                uint32_t j;
                for (j = 0; j < order; ++j) {
                    sum += coeffs[j] * hist[-(int32_t)j];
                }
                if (shift > 0U) {
                    sum = sum >= 0 ? (int32_t)((uint32_t)sum >> shift) :
                                     -(int32_t)((((uint32_t)(-(sum + 1))) >> shift) + 1U);
                }
                out[i] += sum;
            }
        } else {
            unsigned int shift = (unsigned int)qlp_shift;
            for (i = order; i < block_size; ++i) {
                int64_t sum = 0;
                const int32_t *hist = &out[i - 1U];
                uint32_t j;
                for (j = 0; j < order; ++j) {
                    sum += (int64_t)coeffs[j] * (int64_t)hist[-(int32_t)j];
                }
                out[i] = (int32_t)((uint32_t)out[i] + (uint32_t)((uint64_t)sum >> shift));
            }
        }
    } else {
        return -1;
    }

    if (wasted > 0U) {
        for (i = 0; i < block_size; ++i) {
            out[i] = (int32_t)((uint32_t)out[i] << wasted);
        }
    }
    return 1;
}

static int16_t scale_to_pcm16(int32_t sample, uint8_t bps)
{
    if (bps == 8U) {
        return clamp_s16((int32_t)((uint32_t)sample << 8));
    }
    if (bps == 16U) {
        return clamp_s16(sample);
    }
    /* 24-bit */
    return clamp_s16(asr64_to_s32((int64_t)sample, 8U));
}

/* Returns: 1 = decoded frame, 0 = need more input, -1 = corrupt, -2 = unsupported */
static int try_decode_frame(size_t *consumed_out)
{
    BitReader br;
    uint32_t sync;
    uint32_t reserved0;
    uint32_t blocking_strategy;
    uint32_t bs_code;
    uint32_t sr_code;
    uint32_t ch_assign;
    uint32_t ss_code;
    uint32_t reserved1;
    uint64_t frame_or_sample_num;
    uint32_t block_size = 0;
    uint32_t rate = 0;
    uint8_t ch = 0;
    uint8_t bps = 0;
    uint32_t hdr_crc_read;
    size_t hdr_bytes;
    uint32_t footer_crc_read;
    size_t frame_bytes;
    unsigned int c;
    uint32_t i;

    if (frame_used < 6U) {
        return 0;
    }
    br_init(&br, frame_buf, frame_used);
    if (!br_read_bits(&br, 14U, &sync) ||
        !br_read_bits(&br, 1U, &reserved0) ||
        !br_read_bits(&br, 1U, &blocking_strategy)) {
        return 0;
    }
    if (sync != 0x3FFEU || reserved0 != 0U) {
        return -1;
    }
    if (!br_read_bits(&br, 4U, &bs_code) ||
        !br_read_bits(&br, 4U, &sr_code) ||
        !br_read_bits(&br, 4U, &ch_assign) ||
        !br_read_bits(&br, 3U, &ss_code) ||
        !br_read_bits(&br, 1U, &reserved1)) {
        return 0;
    }
    if (reserved1 != 0U || bs_code == 0U || sr_code == 15U || ss_code == 3U || ss_code == 7U) {
        return -1;
    }
    if (!br_read_utf8(&br, blocking_strategy != 0U, &frame_or_sample_num)) {
        return br.byte_pos >= br.size ? 0 : -1;
    }

    /* Block size */
    if (bs_code == 1U) {
        block_size = 192U;
    } else if (bs_code >= 2U && bs_code <= 5U) {
        block_size = 576U << (bs_code - 2U);
    } else if (bs_code == 6U) {
        uint32_t v;
        if (!br_read_bits(&br, 8U, &v)) {
            return 0;
        }
        block_size = v + 1U;
    } else if (bs_code == 7U) {
        uint32_t v;
        if (!br_read_bits(&br, 16U, &v)) {
            return 0;
        }
        block_size = v + 1U;
    } else {
        block_size = 256U << (bs_code - 8U);
    }
    if (block_size == 0U || block_size > FLAC_MAX_BLOCK_SIZE) {
        return -2;
    }

    /* Sample rate */
    if (sr_code == 0U) {
        rate = stream_sample_rate;
    } else if (sr_code == 9U) {
        rate = 44100U;
    } else if (sr_code == 10U) {
        rate = 48000U;
    } else if (sr_code == 12U) {
        uint32_t v;
        if (!br_read_bits(&br, 8U, &v)) {
            return 0;
        }
        rate = v * 1000U;
    } else if (sr_code == 13U) {
        uint32_t v;
        if (!br_read_bits(&br, 16U, &v)) {
            return 0;
        }
        rate = v;
    } else if (sr_code == 14U) {
        uint32_t v;
        if (!br_read_bits(&br, 16U, &v)) {
            return 0;
        }
        rate = v * 10U;
    } else {
        return -2;
    }
    if (rate != stream_sample_rate) {
        return -2;
    }

    /* Channels */
    if (ch_assign == 0U) {
        ch = 1U;
    } else if (ch_assign == 1U || (ch_assign >= 8U && ch_assign <= 10U)) {
        ch = 2U;
    } else {
        return -2;
    }
    if (ch != stream_channels) {
        return -2;
    }

    /* Sample size */
    if (ss_code == 0U) {
        bps = stream_bps;
    } else if (ss_code == 1U) {
        bps = 8U;
    } else if (ss_code == 4U) {
        bps = 16U;
    } else if (ss_code == 6U) {
        bps = 24U;
    } else {
        return -2;
    }

    /* Header CRC-8 */
    hdr_bytes = br_byte_offset(&br);
    if (!br_read_bits(&br, 8U, &hdr_crc_read)) {
        return 0;
    }
    if (flac_crc8(frame_buf, hdr_bytes) != (uint8_t)hdr_crc_read) {
        return -1;
    }

    /* Subframes */
    for (c = 0; c < ch; ++c) {
        unsigned int sub_bps = bps;
        int sub_res;
        if ((ch_assign == 8U && c == 1U) ||
            (ch_assign == 9U && c == 0U) ||
            (ch_assign == 10U && c == 1U)) {
            sub_bps += 1U;
        }
        sub_res = decode_subframe(&br, block_size, sub_bps, subframes[c]);
        if (sub_res <= 0) {
            return sub_res;
        }
    }

    /* Byte alignment + CRC-16 footer */
    if (!br_align_zero(&br)) {
        return br_byte_offset(&br) >= br.size ? 0 : -1;
    }
    frame_bytes = br_byte_offset(&br);
    if (!br_read_bits(&br, 16U, &footer_crc_read)) {
        return 0;
    }
    if (flac_crc16(frame_buf, frame_bytes) != (uint16_t)footer_crc_read) {
        return -1;
    }

    /* Inter-channel decorrelation */
    if (ch_assign == 8U) {
        for (i = 0; i < block_size; ++i) {
            subframes[1][i] = subframes[0][i] - subframes[1][i];
        }
    } else if (ch_assign == 9U) {
        for (i = 0; i < block_size; ++i) {
            subframes[0][i] = subframes[0][i] + subframes[1][i];
        }
    } else if (ch_assign == 10U) {
        for (i = 0; i < block_size; ++i) {
            int32_t side = subframes[1][i];
            int32_t mid = (int32_t)((uint32_t)subframes[0][i] << 1) + (side & 1);
            subframes[0][i] = (mid + side) / 2;
            subframes[1][i] = (mid - side) / 2;
        }
    }

    /* Enqueue decoded stereo 16-bit PCM */
    {
        size_t slot = pcm_head + pcm_count;
        if (slot >= FLAC_PCM_QUEUE_CAPACITY) {
            slot -= FLAC_PCM_QUEUE_CAPACITY;
        }
        for (i = 0; i < block_size; ++i) {
            int16_t left = scale_to_pcm16(subframes[0][i], bps);
            int16_t right = ch == 2U ? scale_to_pcm16(subframes[1][i], bps) : left;
            pcm_queue[slot * 2U + 0U] = left;
            pcm_queue[slot * 2U + 1U] = right;
            if (++slot == FLAC_PCM_QUEUE_CAPACITY) {
                slot = 0U;
            }
        }
        pcm_count += block_size;
    }

    *consumed_out = br_byte_offset(&br);
    {
        uint64_t br_calc = (uint64_t)(*consumed_out) * 8U * stream_sample_rate / block_size;
        current_bitrate = br_calc > UINT32_MAX ? UINT32_MAX : (uint32_t)(br_calc == 0U ? 1U : br_calc);
    }
    /* Stop cleanly at STREAMINFO total_samples so trailing non-FLAC blobs do not trigger -40002. */
    if (stream_total_samples > 0ULL) {
        uint64_t frame_end = 0ULL;
        if (blocking_strategy != 0U) {
            frame_end = frame_or_sample_num + (uint64_t)block_size;
        } else if (stream_max_block_size > 0U) {
            frame_end = frame_or_sample_num * (uint64_t)stream_max_block_size +
                        (uint64_t)block_size;
        }
        if (frame_end >= stream_total_samples) {
            state = FLAC_STATE_DONE;
        }
    }
    return 1;
}

static void emit_queued_frame(int16_t *pcm, AudioPcmInfo *info)
{
    size_t count = pcm_count < PLAYER_PCM_FRAMES ? pcm_count : PLAYER_PCM_FRAMES;
    size_t slot = pcm_head;
    size_t i;
    for (i = 0; i < count; ++i) {
        pcm[i * 2U + 0U] = pcm_queue[slot * 2U + 0U];
        pcm[i * 2U + 1U] = pcm_queue[slot * 2U + 1U];
        if (++slot == FLAC_PCM_QUEUE_CAPACITY) {
            slot = 0U;
        }
    }
    if (count < PLAYER_PCM_FRAMES) {
        memset(pcm + count * PLAYER_PCM_CHANNELS, 0,
               (PLAYER_PCM_FRAMES - count) * PLAYER_PCM_CHANNELS * sizeof(int16_t));
    }
    pcm_head = slot;
    pcm_count -= count;
    info->sample_rate = stream_sample_rate;
    info->frames = PLAYER_PCM_FRAMES;
    info->input_channels = stream_channels;
    info->bitrate = current_bitrate != 0U ? current_bitrate :
                    (stream_sample_rate * stream_channels * stream_bps);
}

AudioDecoderResult flac_reset(void)
{
    state = FLAC_STATE_MAGIC;
    streaminfo_seen = false;
    meta_is_last = false;
    meta_skip_bytes = 0;
    streaminfo_used = 0;
    stream_sample_rate = 0;
    stream_channels = 0;
    stream_bps = 0;
    stream_max_block_size = 0U;
    stream_total_samples = 0ULL;
    stream_frame_fill_target = 0U;
    current_bitrate = 0;
    resync_discarded = 0U;
    last_error = 0;
    frame_used = 0;
    pcm_head = 0;
    pcm_count = 0;
    return AUDIO_DEC_OK;
}

void flac_set_stream_bounds(uint64_t total_samples, uint16_t max_block_size)
{
    if (total_samples > 0ULL) {
        stream_total_samples = total_samples;
    }
    if (max_block_size >= 16U && max_block_size <= FLAC_MAX_BLOCK_SIZE) {
        stream_max_block_size = max_block_size;
        if (stream_frame_fill_target == 0U && stream_max_block_size >= 2048U) {
            stream_frame_fill_target =
                default_frame_fill_target(stream_max_block_size, stream_bps, 0U);
        }
    }
}

AudioDecoderResult flac_prepare_seek(uint32_t sample_rate, uint8_t channels, uint8_t bps)
{
    last_error = 0;
    if (!streaminfo_seen) {
        if ((sample_rate != 44100U && sample_rate != 48000U) ||
            (channels != 1U && channels != 2U) ||
            (bps != 8U && bps != 16U && bps != 24U)) {
            return fail(AUDIO_DEC_UNSUPPORTED, FLAC_ERR_UNSUPPORTED);
        }
        stream_sample_rate = sample_rate;
        stream_channels = channels;
        stream_bps = bps;
        stream_frame_fill_target =
            default_frame_fill_target(stream_max_block_size, bps, 0U);
        streaminfo_seen = true;
    }
    state = FLAC_STATE_RESYNC;
    frame_used = 0U;
    pcm_head = 0U;
    pcm_count = 0U;
    resync_discarded = 0U;
    return AUDIO_DEC_OK;
}

AudioDecoderResult flac_decode(uint8_t **input, size_t *bytes_left,
                               int16_t *pcm, size_t pcm_capacity_samples,
                               AudioPcmInfo *info)
{
    if (input == NULL || bytes_left == NULL || pcm == NULL || info == NULL ||
        pcm_capacity_samples < PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS ||
        (*input == NULL && *bytes_left != 0U)) {
        return fail(AUDIO_DEC_BAD_ARGUMENT, FLAC_ERR_BAD_ARG);
    }
    memset(info, 0, sizeof *info);
    last_error = 0;

    for (;;) {
        if (pcm_count >= PLAYER_PCM_FRAMES) {
            emit_queued_frame(pcm, info);
            return AUDIO_DEC_FRAME_READY;
        }
        if (state == FLAC_STATE_DONE) {
            *input += *bytes_left;
            *bytes_left = 0U;
            frame_used = 0U;
            if (pcm_count > 0U) {
                emit_queued_frame(pcm, info);
                return AUDIO_DEC_FRAME_READY;
            }
            return AUDIO_DEC_END;
        }
        if (state == FLAC_STATE_MAGIC) {
            if (*bytes_left < 4U) {
                return AUDIO_DEC_NEED_INPUT;
            }
            if (memcmp(*input, "fLaC", 4) != 0) {
                return fail(AUDIO_DEC_CORRUPT, FLAC_ERR_CORRUPT);
            }
            *input += 4U;
            *bytes_left -= 4U;
            state = FLAC_STATE_META_HEADER;
            continue;
        }
        if (state == FLAC_STATE_META_HEADER) {
            uint8_t block_type;
            uint32_t block_len;
            if (*bytes_left < 4U) {
                return AUDIO_DEC_NEED_INPUT;
            }
            meta_is_last = ((*input)[0] & 0x80U) != 0U;
            block_type = (uint8_t)((*input)[0] & 0x7FU);
            block_len = read_be24(*input + 1);
            *input += 4U;
            *bytes_left -= 4U;
            if (block_type == 127U) {
                return fail(AUDIO_DEC_CORRUPT, FLAC_ERR_CORRUPT);
            }
            if (!streaminfo_seen) {
                if (block_type != 0U || block_len != 34U) {
                    return fail(AUDIO_DEC_CORRUPT, FLAC_ERR_CORRUPT);
                }
                streaminfo_used = 0;
                state = FLAC_STATE_STREAMINFO;
                continue;
            }
            meta_skip_bytes = block_len;
            if (meta_skip_bytes == 0U) {
                state = meta_is_last ? FLAC_STATE_FRAMES : FLAC_STATE_META_HEADER;
            } else {
                state = FLAC_STATE_META_SKIP;
            }
            continue;
        }
        if (state == FLAC_STATE_STREAMINFO) {
            size_t need = sizeof streaminfo_buf - streaminfo_used;
            size_t take = *bytes_left < need ? *bytes_left : need;
            if (take > 0U) {
                memcpy(streaminfo_buf + streaminfo_used, *input, take);
                *input += take;
                *bytes_left -= take;
                streaminfo_used += take;
            }
            if (streaminfo_used < sizeof streaminfo_buf) {
                return AUDIO_DEC_NEED_INPUT;
            }
            {
                AudioDecoderResult parsed = parse_streaminfo();
                if (parsed != AUDIO_DEC_OK) {
                    return parsed;
                }
            }
            state = meta_is_last ? FLAC_STATE_FRAMES : FLAC_STATE_META_HEADER;
            continue;
        }
        if (state == FLAC_STATE_META_SKIP) {
            size_t take = *bytes_left < meta_skip_bytes ? *bytes_left : meta_skip_bytes;
            *input += take;
            *bytes_left -= take;
            meta_skip_bytes -= (uint32_t)take;
            if (meta_skip_bytes == 0U) {
                state = meta_is_last ? FLAC_STATE_FRAMES : FLAC_STATE_META_HEADER;
                continue;
            }
            return AUDIO_DEC_NEED_INPUT;
        }
        if (state == FLAC_STATE_RESYNC) {
            if (*bytes_left > 0U && frame_used < sizeof frame_buf) {
                size_t space = sizeof frame_buf - frame_used;
                size_t take = *bytes_left < space ? *bytes_left : space;
                memcpy(frame_buf + frame_used, *input, take);
                *input += take;
                *bytes_left -= take;
                frame_used += take;
            }
            if (frame_used < 2U) {
                return AUDIO_DEC_NEED_INPUT;
            }
            {
                size_t scan = 0U;
                bool found_sync = false;
                while (scan + 1U < frame_used) {
                    if (frame_buf[scan] == 0xFFU &&
                        (frame_buf[scan + 1U] == 0xF8U || frame_buf[scan + 1U] == 0xF9U)) {
                        found_sync = true;
                        break;
                    }
                    scan++;
                }
                if (!found_sync) {
                    size_t discard = frame_buf[frame_used - 1U] == 0xFFU ? (frame_used - 1U) : frame_used;
                    if (discard > 0U) {
                        if (discard < frame_used) {
                            memmove(frame_buf, frame_buf + discard, frame_used - discard);
                        }
                        frame_used -= discard;
                        resync_discarded += (uint32_t)discard;
                        if (resync_discarded > FLAC_RESYNC_MAX_BYTES) {
                            return fail(AUDIO_DEC_CORRUPT, FLAC_ERR_CORRUPT);
                        }
                    }
                    if (*bytes_left > 0U) {
                        continue;
                    }
                    return AUDIO_DEC_NEED_INPUT;
                }
                if (scan > 0U) {
                    memmove(frame_buf, frame_buf + scan, frame_used - scan);
                    frame_used -= scan;
                    resync_discarded += (uint32_t)scan;
                    if (resync_discarded > FLAC_RESYNC_MAX_BYTES) {
                        return fail(AUDIO_DEC_CORRUPT, FLAC_ERR_CORRUPT);
                    }
                    if (*bytes_left > 0U && frame_used < sizeof frame_buf) {
                        size_t space = sizeof frame_buf - frame_used;
                        size_t take = *bytes_left < space ? *bytes_left : space;
                        memcpy(frame_buf + frame_used, *input, take);
                        *input += take;
                        *bytes_left -= take;
                        frame_used += take;
                    }
                }
                {
                    size_t consumed = 0U;
                    int res = try_decode_frame(&consumed);
                    if (res == 1) {
                        if (state == FLAC_STATE_DONE) {
                            frame_used = 0U;
                        } else {
                            if (consumed < frame_used) {
                                memmove(frame_buf, frame_buf + consumed, frame_used - consumed);
                            }
                            frame_used -= consumed;
                            state = FLAC_STATE_FRAMES;
                        }
                        continue;
                    }
                    if (res == 0) {
                        if (*bytes_left > 0U && frame_used < sizeof frame_buf) {
                            continue;
                        }
                        if (frame_used < sizeof frame_buf) {
                            return AUDIO_DEC_NEED_INPUT;
                        }
                    }
                    /* False sync candidate (or unparseable full buffer): advance 1 byte and keep scanning. */
                    memmove(frame_buf, frame_buf + 1U, frame_used - 1U);
                    frame_used -= 1U;
                    resync_discarded += 1U;
                    if (resync_discarded > FLAC_RESYNC_MAX_BYTES) {
                        return fail(AUDIO_DEC_CORRUPT, FLAC_ERR_CORRUPT);
                    }
                    continue;
                }
            }
        }
        /* FLAC_STATE_FRAMES */
        if (*bytes_left > 0U && frame_used < sizeof frame_buf) {
            size_t space = sizeof frame_buf - frame_used;
            size_t take = *bytes_left < space ? *bytes_left : space;
            memcpy(frame_buf + frame_used, *input, take);
            *input += take;
            *bytes_left -= take;
            frame_used += take;
        }
        if (frame_used == 0U) {
            return AUDIO_DEC_NEED_INPUT;
        }
        if (stream_frame_fill_target > 0U && frame_used < stream_frame_fill_target) {
            return AUDIO_DEC_NEED_INPUT;
        }
        {
            size_t consumed = 0;
            int res = try_decode_frame(&consumed);
            if (res == 1) {
                if (state == FLAC_STATE_DONE) {
                    frame_used = 0U;
                } else {
                    if (consumed < frame_used) {
                        memmove(frame_buf, frame_buf + consumed, frame_used - consumed);
                    }
                    frame_used -= consumed;
                }
                continue;
            }
            if (res == 0) {
                if (*bytes_left > 0U && frame_used < sizeof frame_buf) {
                    continue;
                }
                if (frame_used == sizeof frame_buf) {
                    return fail(AUDIO_DEC_CORRUPT, FLAC_ERR_CORRUPT);
                }
                return AUDIO_DEC_NEED_INPUT;
            }
            if (res == -2) {
                return fail(AUDIO_DEC_UNSUPPORTED, FLAC_ERR_UNSUPPORTED);
            }
            return fail(AUDIO_DEC_CORRUPT, FLAC_ERR_CORRUPT);
        }
    }
}

AudioDecoderResult flac_finish(int16_t *pcm, size_t pcm_capacity_samples,
                               AudioPcmInfo *info)
{
    if (pcm == NULL || info == NULL ||
        pcm_capacity_samples < PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS) {
        return fail(AUDIO_DEC_BAD_ARGUMENT, FLAC_ERR_BAD_ARG);
    }
    memset(info, 0, sizeof *info);
    last_error = 0;
    while (state == FLAC_STATE_RESYNC && frame_used >= 2U) {
        size_t scan = 0U;
        bool found_sync = false;
        while (scan + 1U < frame_used) {
            if (frame_buf[scan] == 0xFFU &&
                (frame_buf[scan + 1U] == 0xF8U || frame_buf[scan + 1U] == 0xF9U)) {
                found_sync = true;
                break;
            }
            scan++;
        }
        if (!found_sync) {
            frame_used = 0U;
            break;
        }
        if (scan > 0U) {
            memmove(frame_buf, frame_buf + scan, frame_used - scan);
            frame_used -= scan;
        }
        {
            size_t consumed = 0U;
            int res = try_decode_frame(&consumed);
            if (res == 1) {
                if (state == FLAC_STATE_DONE) {
                    frame_used = 0U;
                } else {
                    if (consumed < frame_used) {
                        memmove(frame_buf, frame_buf + consumed, frame_used - consumed);
                    }
                    frame_used -= consumed;
                    state = FLAC_STATE_FRAMES;
                }
                break;
            }
            memmove(frame_buf, frame_buf + 1U, frame_used - 1U);
            frame_used -= 1U;
        }
    }
    if (state == FLAC_STATE_RESYNC) {
        frame_used = 0U;
        if (pcm_count > 0U) {
            emit_queued_frame(pcm, info);
            return AUDIO_DEC_FRAME_READY;
        }
        return AUDIO_DEC_END;
    }
    while (pcm_count < PLAYER_PCM_FRAMES && state == FLAC_STATE_FRAMES && frame_used > 0U) {
        size_t consumed = 0;
        int res = try_decode_frame(&consumed);
        if (res == 1) {
            if (state == FLAC_STATE_DONE) {
                frame_used = 0U;
                break;
            }
            if (consumed < frame_used) {
                memmove(frame_buf, frame_buf + consumed, frame_used - consumed);
            }
            frame_used -= consumed;
            continue;
        }
        if (res == 0) {
            return fail(AUDIO_DEC_TRUNCATED, FLAC_ERR_TRUNCATED);
        }
        if (res == -2) {
            return fail(AUDIO_DEC_UNSUPPORTED, FLAC_ERR_UNSUPPORTED);
        }
        return fail(AUDIO_DEC_CORRUPT, FLAC_ERR_CORRUPT);
    }
    if (pcm_count > 0U) {
        emit_queued_frame(pcm, info);
        return AUDIO_DEC_FRAME_READY;
    }
    if (state == FLAC_STATE_DONE) {
        frame_used = 0U;
        return AUDIO_DEC_END;
    }
    if (state != FLAC_STATE_FRAMES || frame_used != 0U) {
        return fail(AUDIO_DEC_TRUNCATED, FLAC_ERR_TRUNCATED);
    }
    return AUDIO_DEC_END;
}

int flac_last_error(void)
{
    return last_error;
}
