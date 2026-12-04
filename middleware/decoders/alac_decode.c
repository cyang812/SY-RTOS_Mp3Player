#include "alac_decode.h"
#include "decoder_sdram.h"
#include <string.h>

#define ALAC_ID_SCE 0U
#define ALAC_ID_CPE 1U
#define ALAC_ID_DSE 4U
#define ALAC_ID_FIL 6U
#define ALAC_ID_END 7U

typedef struct {
    const uint8_t *data;
    size_t size;
    size_t bit_pos;
    bool overflow;
} AlacBitReader;

static uint32_t read_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) |
           ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) |
           (uint32_t)p[3];
}

static unsigned int clz_u32(uint32_t x)
{
    unsigned int n = 0U;

    if (x == 0U) {
        return 32U;
    }
    while ((x & UINT32_C(0x80000000)) == 0U) {
        x <<= 1;
        n++;
    }
    return n;
}

static int32_t arith_rshift32(int32_t value, unsigned int shift)
{
    if (shift == 0U) {
        return value;
    }
    if (shift >= 32U) {
        return value < 0 ? -1 : 0;
    }
    if (value >= 0) {
        return (int32_t)((uint32_t)value >> shift);
    }
    return (int32_t)(((uint32_t)value >> shift) | (~(UINT32_MAX >> shift)));
}

static int64_t arith_rshift64(int64_t value, unsigned int shift)
{
    if (shift == 0U) {
        return value;
    }
    if (shift >= 64U) {
        return value < 0 ? -1 : 0;
    }
    if (value >= 0) {
        return (int64_t)((uint64_t)value >> shift);
    }
    return (int64_t)(((uint64_t)value >> shift) | (~(UINT64_MAX >> shift)));
}

static int32_t sign_extend_bits(int32_t value, unsigned int bits)
{
    uint32_t u;
    unsigned int shift;

    if (bits == 0U || bits >= 32U) {
        return value;
    }
    shift = 32U - bits;
    u = (uint32_t)value << shift;
    if ((u & UINT32_C(0x80000000)) != 0U) {
        return (int32_t)((u >> shift) | (~(UINT32_MAX >> shift)));
    }
    return (int32_t)(u >> shift);
}

static size_t br_bits_left(const AlacBitReader *br)
{
    size_t total = br->size * 8U;
    return br->bit_pos < total ? (total - br->bit_pos) : 0U;
}

static uint32_t br_peek_bits(const AlacBitReader *br, unsigned int n)
{
    uint32_t out = 0U;
    size_t pos = br->bit_pos;
    size_t total = br->size * 8U;

    for (unsigned int i = 0U; i < n; ++i) {
        out <<= 1;
        if (pos < total) {
            uint8_t byte = br->data[pos >> 3];
            unsigned int bit = 7U - (unsigned int)(pos & 7U);
            out |= (uint32_t)((byte >> bit) & 1U);
            pos++;
        }
    }
    return out;
}

static uint32_t br_read_bits(AlacBitReader *br, unsigned int n)
{
    uint32_t out = 0U;

    if (n == 0U) {
        return 0U;
    }
    if (br_bits_left(br) < (size_t)n) {
        br->overflow = true;
        br->bit_pos = br->size * 8U;
        return 0U;
    }
    while (n > 0U) {
        size_t byte_idx = br->bit_pos >> 3;
        unsigned int bit_off = (unsigned int)(br->bit_pos & 7U);
        unsigned int avail = 8U - bit_off;
        unsigned int take = n < avail ? n : avail;
        uint32_t chunk = ((uint32_t)br->data[byte_idx] >> (avail - take)) & ((1U << take) - 1U);
        out = (out << take) | chunk;
        br->bit_pos += take;
        n -= take;
    }
    return out;
}

static void br_skip_bits(AlacBitReader *br, size_t n)
{
    if (br_bits_left(br) < n) {
        br->overflow = true;
        br->bit_pos = br->size * 8U;
        return;
    }
    br->bit_pos += n;
}

static uint32_t decode_scalar(AlacBitReader *br, unsigned int k, unsigned int bps)
{
    uint32_t x = 0U;

    while (x < 9U) {
        uint32_t bit = br_read_bits(br, 1U);
        if (br->overflow) {
            return 0U;
        }
        if (bit == 0U) {
            break;
        }
        x++;
    }

    if (x >= 9U) {
        return br_read_bits(br, bps);
    }
    if (k <= 1U) {
        return x;
    }

    {
        uint32_t extrabits = br_peek_bits(br, k);
        uint32_t mult = (1U << k) - 1U;
        uint32_t result = x * mult;

        if (extrabits > 1U) {
            br_skip_bits(br, k);
            result += extrabits - 1U;
        } else {
            br_skip_bits(br, k - 1U);
        }
        return result;
    }
}

static bool dyn_decomp(AlacBitReader *br,
                       int32_t *out,
                       size_t num_samples,
                       unsigned int bps,
                       unsigned int pb_local,
                       unsigned int mb_init,
                       unsigned int kb_max)
{
    uint32_t history = mb_init;
    uint32_t sign_modifier = 0U;
    size_t i = 0U;

    while (i < num_samples) {
        unsigned int k = 31U - clz_u32((history >> 9) + 3U);
        uint32_t val;
        int32_t sval;

        if (k > kb_max) {
            k = kb_max;
        }
        val = decode_scalar(br, k, bps);
        if (br->overflow) {
            return false;
        }
        val += sign_modifier;
        sign_modifier = 0U;

        if ((val & 1U) != 0U) {
            sval = -(int32_t)((val >> 1) + 1U);
        } else {
            sval = (int32_t)(val >> 1);
        }
        out[i++] = sval;

        if (val > 0xFFFFU) {
            history = 0xFFFFU;
        } else {
            history += val * pb_local - ((history * pb_local) >> 9);
        }

        if (history < 128U && i < num_samples) {
            unsigned int zk = (clz_u32(history) - 24U) + ((history + 16U) >> 6);
            uint32_t run;

            if (zk > kb_max) {
                zk = kb_max;
            }
            run = decode_scalar(br, zk, 16U);
            if (br->overflow) {
                return false;
            }
            if (run > num_samples - i) {
                return false;
            }
            if (run > 0U) {
                memset(&out[i], 0, (size_t)run * sizeof(int32_t));
                i += (size_t)run;
            }
            if (run <= 0xFFFFU) {
                sign_modifier = 1U;
            }
            history = 0U;
        }
    }
    return true;
}

static void lpc_prediction_inplace(int32_t *buf,
                                   size_t num_samples,
                                   unsigned int bps,
                                   int16_t *coefs,
                                   unsigned int order,
                                   unsigned int quant)
{
    size_t i;

    if (num_samples <= 1U || order == 0U) {
        return;
    }

    if (order == 31U) {
        for (i = 1U; i < num_samples; ++i) {
            buf[i] = sign_extend_bits(buf[i] + buf[i - 1U], bps);
        }
        return;
    }

    for (i = 1U; i <= order && i < num_samples; ++i) {
        buf[i] = sign_extend_bits(buf[i] + buf[i - 1U], bps);
    }

    for (; i < num_samples; ++i) {
        int32_t top = buf[i - order - 1U];
        int32_t err = buf[i];
        int64_t sum = (quant > 0U) ? (int64_t)(UINT64_C(1) << (quant - 1U)) : 0;

        for (unsigned int j = 0U; j < order; ++j) {
            sum += (int64_t)(buf[i - 1U - j] - top) * (int64_t)coefs[j];
        }

        buf[i] = sign_extend_bits((int32_t)((int64_t)err + (int64_t)top + arith_rshift64(sum, quant)), bps);

        if (err > 0) {
            for (unsigned int j = 0U; j < order && err > 0; ++j) {
                int32_t d = buf[i - order + j] - top;
                int32_t s = (d > 0) ? 1 : ((d < 0) ? -1 : 0);
                coefs[order - 1U - j] = (int16_t)(coefs[order - 1U - j] + s);
                err -= arith_rshift32(d * s, quant) * (int32_t)(j + 1U);
            }
        } else if (err < 0) {
            for (unsigned int j = 0U; j < order && err < 0; ++j) {
                int32_t d = buf[i - order + j] - top;
                int32_t s = (d > 0) ? 1 : ((d < 0) ? -1 : 0);
                coefs[order - 1U - j] = (int16_t)(coefs[order - 1U - j] - s);
                err += arith_rshift32(d * s, quant) * (int32_t)(j + 1U);
            }
        }
    }
}

bool alac_parse_config(const uint8_t *cookie, size_t size, AlacConfig *out)
{
    uint32_t frame_len;
    uint32_t rate;
    uint8_t compat_ver;
    uint8_t depth;
    uint8_t chans;

    if (cookie == NULL || out == NULL || size < 24U) {
        return false;
    }

    frame_len = read_be32(&cookie[0]);
    compat_ver = cookie[4];
    depth = cookie[5];
    chans = cookie[9];
    rate = read_be32(&cookie[20]);

    if (compat_ver != 0U || frame_len == 0U || frame_len > M4A_MAX_ALAC_FRAMES) {
        return false;
    }
    if (depth != 8U && depth != 16U && depth != 20U && depth != 24U && depth != 32U) {
        return false;
    }
    if (chans != 1U && chans != 2U) {
        return false;
    }
    if (rate < 8000U || rate > 192000U) {
        return false;
    }

    out->frame_length = frame_len;
    out->bit_depth = depth;
    out->pb = cookie[6];
    out->mb = cookie[7];
    out->kb = cookie[8];
    out->channels = chans;
    out->avg_bit_rate = read_be32(&cookie[16]);
    out->sample_rate = rate;
    return true;
}

bool alac_decode_packet(const AlacConfig *cfg,
                        const uint8_t *packet,
                        size_t packet_size,
                        int32_t *ch0,
                        int32_t *ch1,
                        uint16_t *extra0,
                        uint16_t *extra1,
                        size_t max_frames,
                        size_t *out_frames,
                        uint8_t *out_channels)
{
    AlacBitReader br;
    int32_t *ch_buf[2];
    uint16_t *ex_buf[2];
    bool decoded_audio = false;

    if (cfg == NULL || packet == NULL || packet_size == 0U ||
        ch0 == NULL || ch1 == NULL || extra0 == NULL || extra1 == NULL ||
        out_frames == NULL || out_channels == NULL) {
        return false;
    }

    ch_buf[0] = ch0;
    ch_buf[1] = ch1;
    ex_buf[0] = extra0;
    ex_buf[1] = extra1;

    br.data = packet;
    br.size = packet_size;
    br.bit_pos = 0U;
    br.overflow = false;

    while (!br.overflow && br_bits_left(&br) >= 3U) {
        uint32_t tag = br_read_bits(&br, 3U);

        if (tag == ALAC_ID_END) {
            break;
        }

        if (tag == ALAC_ID_DSE) {
            uint32_t align;
            uint32_t count;

            (void)br_read_bits(&br, 4U);
            align = br_read_bits(&br, 1U);
            count = br_read_bits(&br, 8U);
            if (count == 255U) {
                count += br_read_bits(&br, 8U);
            }
            if (align != 0U && (br.bit_pos & 7U) != 0U) {
                br_skip_bits(&br, 8U - (br.bit_pos & 7U));
            }
            br_skip_bits(&br, (size_t)count * 8U);
            continue;
        }

        if (tag == ALAC_ID_FIL) {
            uint32_t count = br_read_bits(&br, 4U);
            if (count == 15U) {
                count += br_read_bits(&br, 8U) - 1U;
            }
            br_skip_bits(&br, (size_t)count * 8U);
            continue;
        }

        if (tag != ALAC_ID_SCE && tag != ALAC_ID_CPE) {
            return false;
        }
        if (decoded_audio) {
            return false;
        }

        {
            uint8_t ch_count = (tag == ALAC_ID_CPE) ? 2U : 1U;
            uint32_t unused;
            uint32_t has_size;
            uint32_t bytes_shifted;
            uint32_t is_verbatim;
            uint32_t num_samples;
            unsigned int extra_bits;

            (void)br_read_bits(&br, 4U); /* element_instance_tag */
            unused = br_read_bits(&br, 12U);
            if (unused != 0U) {
                return false;
            }
            has_size = br_read_bits(&br, 1U);
            bytes_shifted = br_read_bits(&br, 2U);
            is_verbatim = br_read_bits(&br, 1U);

            if (has_size != 0U) {
                num_samples = br_read_bits(&br, 32U);
            } else {
                num_samples = cfg->frame_length;
            }

            if (br.overflow || num_samples == 0U || num_samples > max_frames ||
                num_samples > cfg->frame_length) {
                return false;
            }

            extra_bits = bytes_shifted * 8U;
            if (extra_bits >= cfg->bit_depth || extra_bits > 16U) {
                return false;
            }

            if (is_verbatim != 0U) {
                for (uint32_t i = 0U; i < num_samples; ++i) {
                    for (uint8_t c = 0U; c < ch_count; ++c) {
                        uint32_t raw = br_read_bits(&br, cfg->bit_depth);
                        if (br.overflow) {
                            return false;
                        }
                        ch_buf[c][i] = sign_extend_bits((int32_t)raw, cfg->bit_depth);
                    }
                }
            } else {
                uint8_t mix_shift = (uint8_t)br_read_bits(&br, 8U);
                uint8_t mix_weight = (uint8_t)br_read_bits(&br, 8U);
                uint8_t mode[2];
                uint8_t den_shift[2];
                uint8_t pb_factor[2];
                uint8_t num_coefs[2];
                int16_t coefs[2][32];
                unsigned int chan_bits;

                for (uint8_t c = 0U; c < ch_count; ++c) {
                    mode[c] = (uint8_t)br_read_bits(&br, 4U);
                    den_shift[c] = (uint8_t)br_read_bits(&br, 4U);
                    pb_factor[c] = (uint8_t)br_read_bits(&br, 3U);
                    num_coefs[c] = (uint8_t)br_read_bits(&br, 5U);
                    for (uint8_t j = 0U; j < num_coefs[c]; ++j) {
                        coefs[c][j] = (int16_t)(uint16_t)br_read_bits(&br, 16U);
                    }
                }
                if (br.overflow) {
                    return false;
                }

                if (extra_bits > 0U) {
                    for (uint32_t i = 0U; i < num_samples; ++i) {
                        for (uint8_t c = 0U; c < ch_count; ++c) {
                            ex_buf[c][i] = (uint16_t)br_read_bits(&br, extra_bits);
                        }
                    }
                    if (br.overflow) {
                        return false;
                    }
                }

                chan_bits = (unsigned int)cfg->bit_depth - extra_bits + (unsigned int)(ch_count - 1U);
                if (chan_bits == 0U || chan_bits > 32U) {
                    return false;
                }

                for (uint8_t c = 0U; c < ch_count; ++c) {
                    unsigned int pb_local = ((unsigned int)cfg->pb * (unsigned int)pb_factor[c]) >> 2;
                    if (!dyn_decomp(&br, ch_buf[c], num_samples, chan_bits,
                                    pb_local, cfg->mb, cfg->kb)) {
                        return false;
                    }
                    if (mode[c] == 15U) {
                        lpc_prediction_inplace(ch_buf[c], num_samples, chan_bits, NULL, 31U, 0U);
                    } else if (mode[c] != 0U) {
                        return false;
                    }
                    lpc_prediction_inplace(ch_buf[c], num_samples, chan_bits,
                                           coefs[c], num_coefs[c], den_shift[c]);
                }

                if (ch_count == 2U && mix_weight != 0U) {
                    if (mix_shift > 31U) {
                        return false;
                    }
                    for (uint32_t i = 0U; i < num_samples; ++i) {
                        int32_t u = ch_buf[0][i];
                        int32_t v = ch_buf[1][i];
                        int32_t r = u - arith_rshift32(v * (int32_t)mix_weight, mix_shift);
                        int32_t l = r + v;
                        ch_buf[0][i] = l;
                        ch_buf[1][i] = r;
                    }
                }

                if (extra_bits > 0U) {
                    for (uint8_t c = 0U; c < ch_count; ++c) {
                        for (uint32_t i = 0U; i < num_samples; ++i) {
                            ch_buf[c][i] = (int32_t)(((uint32_t)ch_buf[c][i] << extra_bits) |
                                                     (uint32_t)ex_buf[c][i]);
                        }
                    }
                }
            }

            *out_frames = num_samples;
            *out_channels = ch_count;
            decoded_audio = true;
        }
    }

    return decoded_audio;
}
