#include "m4a_stream.h"
#include "alac_decode.h"
#include "player_config.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    uint8_t *buf;
    size_t cap;
    size_t bit_pos;
} BitWriter;

static void bw_init(BitWriter *bw, uint8_t *buf, size_t cap)
{
    memset(buf, 0, cap);
    bw->buf = buf;
    bw->cap = cap;
    bw->bit_pos = 0U;
}

static void bw_write_bits(BitWriter *bw, uint32_t value, unsigned int n)
{
    for (unsigned int i = 0U; i < n; ++i) {
        unsigned int shift = n - 1U - i;
        uint8_t bit = (uint8_t)((value >> shift) & 1U);
        size_t byte_idx = bw->bit_pos >> 3;
        unsigned int bit_off = 7U - (unsigned int)(bw->bit_pos & 7U);
        assert(byte_idx < bw->cap);
        if (bit != 0U) {
            bw->buf[byte_idx] |= (uint8_t)(1U << bit_off);
        }
        bw->bit_pos++;
    }
}

static size_t bw_byte_len(const BitWriter *bw)
{
    return (bw->bit_pos + 7U) >> 3;
}

static void write_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static unsigned int clz_u32_ref(uint32_t x)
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

static int32_t arith_rshift32_ref(int32_t v, unsigned int s)
{
    if (s == 0U) {
        return v;
    }
    if (v >= 0) {
        return (int32_t)((uint32_t)v >> s);
    }
    return (int32_t)(((uint32_t)v >> s) | (~(UINT32_MAX >> s)));
}

static int32_t sign_ext_ref(int32_t v, unsigned int bits)
{
    unsigned int shift = 32U - bits;
    uint32_t u = (uint32_t)v << shift;
    if ((u & UINT32_C(0x80000000)) != 0U) {
        return (int32_t)((u >> shift) | (~(UINT32_MAX >> shift)));
    }
    return (int32_t)(u >> shift);
}

static void alac_encode_scalar(BitWriter *bw, uint32_t val, unsigned int k, unsigned int bps)
{
    uint32_t m = (k <= 1U) ? 1U : ((1U << k) - 1U);
    uint32_t q = val / m;
    uint32_t r = val % m;

    if (q >= 9U) {
        bw_write_bits(bw, 0x1FFU, 9U);
        bw_write_bits(bw, val, bps);
        return;
    }
    for (uint32_t i = 0U; i < q; ++i) {
        bw_write_bits(bw, 1U, 1U);
    }
    bw_write_bits(bw, 0U, 1U);
    if (k > 1U) {
        if (r == 0U) {
            bw_write_bits(bw, 0U, k - 1U);
        } else {
            bw_write_bits(bw, r + 1U, k);
        }
    }
}

static void alac_encode_dyn(BitWriter *bw,
                            const int32_t *residuals,
                            size_t n,
                            unsigned int bps,
                            unsigned int pb_local,
                            unsigned int mb_init,
                            unsigned int kb_max)
{
    uint32_t history = mb_init;
    uint32_t sign_modifier = 0U;
    size_t i = 0U;

    while (i < n) {
        unsigned int k = 31U - clz_u32_ref((history >> 9) + 3U);
        int32_t sval = residuals[i++];
        uint32_t uval = (sval < 0) ? (uint32_t)((-sval) * 2 - 1) : (uint32_t)(sval * 2);

        if (k > kb_max) {
            k = kb_max;
        }
        assert(uval >= sign_modifier);
        alac_encode_scalar(bw, uval - sign_modifier, k, bps);
        sign_modifier = 0U;

        if (uval > 0xFFFFU) {
            history = 0xFFFFU;
        } else {
            history += uval * pb_local - ((history * pb_local) >> 9);
        }

        if (history < 128U && i < n) {
            unsigned int zk = (clz_u32_ref(history) - 24U) + ((history + 16U) >> 6);
            uint32_t run = 0U;
            while (i + run < n && residuals[i + run] == 0 && run < 65535U) {
                run++;
            }
            if (zk > kb_max) {
                zk = kb_max;
            }
            alac_encode_scalar(bw, run, zk, 16U);
            i += run;
            if (run <= 0xFFFFU) {
                sign_modifier = 1U;
            }
            history = 0U;
        }
    }
}

static void alac_lpc_encode(const int32_t *in,
                            int32_t *err_out,
                            size_t n,
                            unsigned int bps,
                            const int16_t *init_coefs,
                            unsigned int order,
                            unsigned int quant)
{
    int16_t coefs[32];
    size_t i;

    if (order > 0U && order < 31U) {
        memcpy(coefs, init_coefs, order * sizeof(int16_t));
    }
    err_out[0] = in[0];
    if (order == 0U) {
        for (i = 1U; i < n; ++i) {
            err_out[i] = in[i];
        }
        return;
    }
    if (order == 31U) {
        for (i = 1U; i < n; ++i) {
            err_out[i] = sign_ext_ref(in[i] - in[i - 1U], bps);
        }
        return;
    }
    for (i = 1U; i <= order && i < n; ++i) {
        err_out[i] = sign_ext_ref(in[i] - in[i - 1U], bps);
    }
    for (; i < n; ++i) {
        int32_t top = in[i - order - 1U];
        int32_t sum = (quant > 0U) ? (int32_t)(1U << (quant - 1U)) : 0;
        int32_t err;

        for (unsigned int j = 0U; j < order; ++j) {
            sum += (in[i - 1U - j] - top) * (int32_t)coefs[j];
        }
        err = sign_ext_ref(in[i] - (top + arith_rshift32_ref(sum, quant)), bps);
        err_out[i] = err;

        if (err > 0) {
            for (unsigned int j = 0U; j < order && err > 0; ++j) {
                int32_t d = in[i - order + j] - top;
                int32_t s = (d > 0) ? 1 : ((d < 0) ? -1 : 0);
                coefs[order - 1U - j] = (int16_t)(coefs[order - 1U - j] + s);
                err -= arith_rshift32_ref(d * s, quant) * (int32_t)(j + 1U);
            }
        } else if (err < 0) {
            for (unsigned int j = 0U; j < order && err < 0; ++j) {
                int32_t d = in[i - order + j] - top;
                int32_t s = (d > 0) ? 1 : ((d < 0) ? -1 : 0);
                coefs[order - 1U - j] = (int16_t)(coefs[order - 1U - j] - s);
                err += arith_rshift32_ref(d * s, quant) * (int32_t)(j + 1U);
            }
        }
    }
}

static void build_alac_config_pkt(uint8_t out[M4A_CONFIG_PKT_SIZE],
                                  uint32_t frame_len,
                                  uint8_t bit_depth,
                                  uint8_t channels,
                                  uint32_t sample_rate)
{
    memset(out, 0, M4A_CONFIG_PKT_SIZE);
    memcpy(out, "SYMC", 4U);
    out[4] = M4A_CODEC_ALAC;
    out[5] = channels;
    out[6] = bit_depth;
    out[7] = 24U;
    write_be32(&out[8], sample_rate);
    write_be32(&out[12], sample_rate * channels * bit_depth);
    /* 24-byte ALACSpecificConfig at offset 16 */
    write_be32(&out[16], frame_len);
    out[20] = 0U;       /* compatibleVersion */
    out[21] = bit_depth;
    out[22] = 40U;      /* pb */
    out[23] = 10U;      /* mb */
    out[24] = 14U;      /* kb */
    out[25] = channels;
    out[26] = 0U;
    out[27] = 255U;     /* maxRun */
    write_be32(&out[28], 16384U);
    write_be32(&out[32], sample_rate * channels * bit_depth);
    write_be32(&out[36], sample_rate);
}

static void build_aac_config_pkt(uint8_t out[M4A_CONFIG_PKT_SIZE],
                                 uint8_t channels,
                                 uint32_t sample_rate)
{
    memset(out, 0, M4A_CONFIG_PKT_SIZE);
    memcpy(out, "SYMC", 4U);
    out[4] = M4A_CODEC_AAC_LC;
    out[5] = channels;
    out[6] = 16U;
    out[7] = 0U;
    write_be32(&out[8], sample_rate);
    write_be32(&out[12], 128000U);
}

static size_t append_sym4_pkt(uint8_t *dst, const uint8_t *payload, size_t len)
{
    memcpy(dst, "SYM4", 4U);
    write_be32(&dst[4], (uint32_t)len);
    memcpy(&dst[8], payload, len);
    return 8U + len;
}

static size_t decode_stream_chunked(uint8_t *stream,
                                    size_t stream_len,
                                    size_t chunk_size,
                                    int16_t *pcm_out,
                                    size_t max_frames,
                                    AudioPcmInfo *last_info)
{
    int16_t block[PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS];
    size_t pos = 0U;
    size_t total_frames = 0U;

    while (pos < stream_len) {
        size_t take = stream_len - pos;
        uint8_t *ptr;
        size_t left;
        AudioDecoderResult res;

        if (take > chunk_size) {
            take = chunk_size;
        }
        ptr = &stream[pos];
        left = take;
        while (left > 0U) {
            res = m4a_decode(&ptr, &left, block, PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS, last_info);
            if (res == AUDIO_DEC_FRAME_READY) {
                assert(last_info->frames == PLAYER_PCM_FRAMES);
                assert(total_frames + last_info->frames <= max_frames);
                memcpy(&pcm_out[total_frames * 2U], block, (size_t)last_info->frames * 2U * sizeof(int16_t));
                total_frames += last_info->frames;
            } else {
                assert(res == AUDIO_DEC_NEED_INPUT);
                assert(left == 0U);
            }
        }
        pos += take;
    }

    for (;;) {
        AudioDecoderResult res = m4a_finish(block, PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS, last_info);
        if (res == AUDIO_DEC_END) {
            break;
        }
        assert(res == AUDIO_DEC_FRAME_READY);
        assert(last_info->frames > 0U && last_info->frames <= PLAYER_PCM_FRAMES);
        assert(total_frames + last_info->frames <= max_frames);
        memcpy(&pcm_out[total_frames * 2U], block, (size_t)last_info->frames * 2U * sizeof(int16_t));
        total_frames += last_info->frames;
    }

    return total_frames;
}

static void test_alac_verbatim_stereo(void)
{
    enum { N = 1400 };
    static uint8_t pkt[16384];
    static uint8_t stream[20480];
    static int16_t decoded[N * 2];
    int16_t expected[N * 2];
    BitWriter bw;
    size_t pkt_len;
    size_t stream_len = 0U;
    AudioPcmInfo info;
    size_t frames;

    bw_init(&bw, pkt, sizeof(pkt));
    bw_write_bits(&bw, 1U, 3U);     /* ID_CPE */
    bw_write_bits(&bw, 0U, 4U);     /* instance tag */
    bw_write_bits(&bw, 0U, 12U);    /* unused */
    bw_write_bits(&bw, 1U, 1U);     /* has_size */
    bw_write_bits(&bw, 0U, 2U);     /* bytes_shifted */
    bw_write_bits(&bw, 1U, 1U);     /* verbatim */
    bw_write_bits(&bw, N, 32U);
    for (int i = 0; i < N; ++i) {
        int16_t l = (int16_t)((i * 131 - 12000) & 0x7FFF);
        int16_t r = (int16_t)(-(i * 97 - 9000));
        expected[i * 2] = l;
        expected[i * 2 + 1] = r;
        bw_write_bits(&bw, (uint16_t)l, 16U);
        bw_write_bits(&bw, (uint16_t)r, 16U);
    }
    bw_write_bits(&bw, 7U, 3U);     /* ID_END */
    pkt_len = bw_byte_len(&bw);

    build_alac_config_pkt(stream, 4096U, 16U, 2U, 44100U);
    stream_len = M4A_CONFIG_PKT_SIZE;
    stream_len += append_sym4_pkt(&stream[stream_len], pkt, pkt_len);

    assert(m4a_reset() == AUDIO_DEC_OK);
    memset(&info, 0, sizeof(info));
    frames = decode_stream_chunked(stream, stream_len, 19U, decoded, N, &info);
    assert(frames == N);
    assert(info.sample_rate == 44100U);
    assert(info.input_channels == 2U);
    assert(memcmp(decoded, expected, sizeof(expected)) == 0);
}

static void test_alac_compressed_stereo_24bit_and_mix(void)
{
    enum { N = 1500 };
    static uint8_t pkt[24576];
    static uint8_t stream[28672];
    static int16_t decoded[N * 2];
    static int32_t orig_l[N], orig_r[N];
    static int32_t top_l[N], top_r[N], u_ch[N], v_ch[N], err_u[N], err_v[N];
    static uint16_t extra_l[N], extra_r[N];
    static const int16_t init_coefs[4] = { 1024, -512, 256, -128 };
    BitWriter bw;
    size_t pkt_len;
    size_t stream_len = 0U;
    AudioPcmInfo info;
    size_t frames;

    for (int i = 0; i < N; ++i) {
        int32_t l24;
        int32_t r24;
        if (i >= 400 && i < 520) {
            /* Zero-run stress region */
            l24 = 0;
            r24 = 0;
        } else {
            l24 = ((i * 4093) % 1600000) - 800000;
            r24 = l24 - (((i * 1013) % 200000) - 100000);
        }
        orig_l[i] = l24;
        orig_r[i] = r24;
        extra_l[i] = (uint16_t)((uint32_t)l24 & 0xFFU);
        extra_r[i] = (uint16_t)((uint32_t)r24 & 0xFFU);
        top_l[i] = arith_rshift32_ref(l24, 8U);
        top_r[i] = arith_rshift32_ref(r24, 8U);
        /* Stereo mix: shift=2, weight=1 => v = L - R, u = R + ((v * 1) >> 2) */
        v_ch[i] = top_l[i] - top_r[i];
        u_ch[i] = top_r[i] + arith_rshift32_ref(v_ch[i] * 1, 2U);
    }

    alac_lpc_encode(u_ch, err_u, N, 17U, init_coefs, 4U, 9U);
    alac_lpc_encode(v_ch, err_v, N, 17U, init_coefs, 4U, 9U);

    bw_init(&bw, pkt, sizeof(pkt));
    bw_write_bits(&bw, 1U, 3U);     /* ID_CPE */
    bw_write_bits(&bw, 0U, 4U);
    bw_write_bits(&bw, 0U, 12U);
    bw_write_bits(&bw, 1U, 1U);     /* has_size */
    bw_write_bits(&bw, 1U, 2U);     /* bytes_shifted = 1 (8 extra bits) */
    bw_write_bits(&bw, 0U, 1U);     /* compressed */
    bw_write_bits(&bw, N, 32U);
    bw_write_bits(&bw, 2U, 8U);     /* mix_shift */
    bw_write_bits(&bw, 1U, 8U);     /* mix_weight */
    for (int c = 0; c < 2; ++c) {
        bw_write_bits(&bw, 0U, 4U); /* mode = 0 */
        bw_write_bits(&bw, 9U, 4U); /* den_shift = 9 */
        bw_write_bits(&bw, 4U, 3U); /* pb_factor = 4 */
        bw_write_bits(&bw, 4U, 5U); /* num_coefs = 4 */
        for (int j = 0; j < 4; ++j) {
            bw_write_bits(&bw, (uint16_t)init_coefs[j], 16U);
        }
    }
    for (int i = 0; i < N; ++i) {
        bw_write_bits(&bw, extra_l[i], 8U);
        bw_write_bits(&bw, extra_r[i], 8U);
    }
    alac_encode_dyn(&bw, err_u, N, 17U, 40U, 10U, 14U);
    alac_encode_dyn(&bw, err_v, N, 17U, 40U, 10U, 14U);
    bw_write_bits(&bw, 7U, 3U);     /* ID_END */
    pkt_len = bw_byte_len(&bw);

    build_alac_config_pkt(stream, 4096U, 24U, 2U, 48000U);
    stream_len = M4A_CONFIG_PKT_SIZE;
    stream_len += append_sym4_pkt(&stream[stream_len], pkt, pkt_len);

    assert(m4a_reset() == AUDIO_DEC_OK);
    memset(&info, 0, sizeof(info));
    frames = decode_stream_chunked(stream, stream_len, 37U, decoded, N, &info);
    assert(frames == N);
    assert(info.sample_rate == 48000U);
    assert(info.input_channels == 2U);

    for (int i = 0; i < N; ++i) {
        int16_t exp_l = (int16_t)arith_rshift32_ref(orig_l[i], 8U);
        int16_t exp_r = (int16_t)arith_rshift32_ref(orig_r[i], 8U);
        assert(decoded[i * 2] == exp_l);
        assert(decoded[i * 2 + 1] == exp_r);
    }
}

static void test_alac_compressed_mono_mode15(void)
{
    enum { N = 600 };
    static uint8_t pkt[8192];
    static uint8_t stream[10240];
    static int16_t decoded[N * 2];
    static int32_t orig[N], d1[N], err[N];
    static const int16_t init_coefs[2] = { 512, -256 };
    BitWriter bw;
    size_t pkt_len;
    size_t stream_len = 0U;
    AudioPcmInfo info;
    size_t frames;

    for (int i = 0; i < N; ++i) {
        orig[i] = (int32_t)((i * 37) % 10000 - 5000);
    }
    alac_lpc_encode(orig, d1, N, 16U, init_coefs, 2U, 10U);
    alac_lpc_encode(d1, err, N, 16U, NULL, 31U, 0U);

    bw_init(&bw, pkt, sizeof(pkt));
    bw_write_bits(&bw, 0U, 3U);     /* ID_SCE */
    bw_write_bits(&bw, 0U, 4U);
    bw_write_bits(&bw, 0U, 12U);
    bw_write_bits(&bw, 1U, 1U);     /* has_size */
    bw_write_bits(&bw, 0U, 2U);     /* bytes_shifted */
    bw_write_bits(&bw, 0U, 1U);     /* compressed */
    bw_write_bits(&bw, N, 32U);
    bw_write_bits(&bw, 0U, 8U);     /* mix_shift */
    bw_write_bits(&bw, 0U, 8U);     /* mix_weight */
    bw_write_bits(&bw, 15U, 4U);    /* mode = 15 */
    bw_write_bits(&bw, 10U, 4U);    /* den_shift = 10 */
    bw_write_bits(&bw, 4U, 3U);     /* pb_factor = 4 */
    bw_write_bits(&bw, 2U, 5U);     /* num_coefs = 2 */
    bw_write_bits(&bw, (uint16_t)init_coefs[0], 16U);
    bw_write_bits(&bw, (uint16_t)init_coefs[1], 16U);
    alac_encode_dyn(&bw, err, N, 16U, 40U, 10U, 14U);
    bw_write_bits(&bw, 7U, 3U);     /* ID_END */
    pkt_len = bw_byte_len(&bw);

    build_alac_config_pkt(stream, 4096U, 16U, 1U, 44100U);
    stream_len = M4A_CONFIG_PKT_SIZE;
    stream_len += append_sym4_pkt(&stream[stream_len], pkt, pkt_len);

    assert(m4a_reset() == AUDIO_DEC_OK);
    memset(&info, 0, sizeof(info));
    frames = decode_stream_chunked(stream, stream_len, 23U, decoded, N, &info);
    assert(frames == N);
    assert(info.input_channels == 1U);
    for (int i = 0; i < N; ++i) {
        assert(decoded[i * 2] == (int16_t)orig[i]);
        assert(decoded[i * 2 + 1] == (int16_t)orig[i]);
    }
}

/* Build a minimal valid AAC-LC raw_data_block (44.1 kHz, long block)
 * with either silence or one active quantized MDCT band (codebook 11). */
static size_t build_aac_lc_raw_frame(uint8_t *out, size_t cap, uint8_t channels, bool tone)
{
    BitWriter bw;
    bw_init(&bw, out, cap);

    if (channels == 1U) {
        bw_write_bits(&bw, 0U, 3U); /* ID_SCE */
        bw_write_bits(&bw, 0U, 4U); /* element_instance_tag */
    } else {
        bw_write_bits(&bw, 1U, 3U); /* ID_CPE */
        bw_write_bits(&bw, 0U, 4U); /* element_instance_tag */
        bw_write_bits(&bw, 1U, 1U); /* common_window = 1 */
        bw_write_bits(&bw, 0U, 1U); /* ics_reserved_bit */
        bw_write_bits(&bw, 0U, 2U); /* window_sequence = ONLY_LONG_SEQUENCE */
        bw_write_bits(&bw, 0U, 1U); /* window_shape = sine */
        bw_write_bits(&bw, tone ? 1U : 0U, 6U); /* max_sfb */
        bw_write_bits(&bw, 0U, 1U); /* predictor_data_present = 0 */
        bw_write_bits(&bw, 0U, 2U); /* ms_mask_present = 0 */
    }

    for (uint8_t c = 0U; c < channels; ++c) {
        bw_write_bits(&bw, 180U, 8U); /* global_gain */
        if (channels == 1U) {
            bw_write_bits(&bw, 0U, 1U);
            bw_write_bits(&bw, 0U, 2U);
            bw_write_bits(&bw, 0U, 1U);
            bw_write_bits(&bw, tone ? 1U : 0U, 6U);
            bw_write_bits(&bw, 0U, 1U);
        }
        if (tone) {
            bw_write_bits(&bw, 1U, 4U);  /* sect_cb = 1 (signed quads) */
            bw_write_bits(&bw, 1U, 5U);  /* sect_len_incr = 1 */
            bw_write_bits(&bw, 0U, 1U);  /* sf_delta = 0 */
        }
        bw_write_bits(&bw, 0U, 1U); /* pulse_data_present = 0 */
        bw_write_bits(&bw, 0U, 1U); /* tns_data_present = 0 */
        bw_write_bits(&bw, 0U, 1U); /* gain_control_data_present = 0 */
        if (tone) {
            /* sfb 0 at 44.1 kHz long block has width 4 (1 quad in codebook 1):
             * code 0b10000 (0x10) => (+1, 0, 0, 0); code 0b10001 (0x11) => (-1, 0, 0, 0) */
            bw_write_bits(&bw, c == 0U ? 0x10U : 0x11U, 5U);
        }
    }

    bw_write_bits(&bw, 7U, 3U); /* ID_END */
    return bw_byte_len(&bw);
}

static void test_aac_lc_helix_stereo_and_mono(void)
{
    uint8_t aac_pkt[64];
    uint8_t stream[1024];
    int16_t decoded[3072 * 2];
    AudioPcmInfo info;
    size_t pkt_len;
    size_t stream_len;
    size_t frames;
    int64_t energy_l = 0;
    int64_t energy_r = 0;

    pkt_len = build_aac_lc_raw_frame(aac_pkt, sizeof(aac_pkt), 2U, true);
    build_aac_config_pkt(stream, 2U, 44100U);
    stream_len = M4A_CONFIG_PKT_SIZE;
    for (int f = 0; f < 3; ++f) {
        stream_len += append_sym4_pkt(&stream[stream_len], aac_pkt, pkt_len);
    }

    assert(m4a_reset() == AUDIO_DEC_OK);
    memset(&info, 0, sizeof(info));
    frames = decode_stream_chunked(stream, stream_len, 13U, decoded, 3072U, &info);
    assert(frames == 3072U);
    assert(info.sample_rate == 44100U);
    assert(info.input_channels == 2U);

    for (size_t i = 0U; i < frames; ++i) {
        energy_l += (int64_t)decoded[i * 2U] * (int64_t)decoded[i * 2U];
        energy_r += (int64_t)decoded[i * 2U + 1U] * (int64_t)decoded[i * 2U + 1U];
        assert(abs((int)decoded[i * 2U] + (int)decoded[i * 2U + 1U]) <= 2);
    }
    assert(energy_l > 100000);
    assert(energy_r > 100000);

    pkt_len = build_aac_lc_raw_frame(aac_pkt, sizeof(aac_pkt), 1U, true);
    build_aac_config_pkt(stream, 1U, 44100U);
    stream_len = M4A_CONFIG_PKT_SIZE;
    stream_len += append_sym4_pkt(&stream[stream_len], aac_pkt, pkt_len);
    stream_len += append_sym4_pkt(&stream[stream_len], aac_pkt, pkt_len);

    assert(m4a_reset() == AUDIO_DEC_OK);
    memset(&info, 0, sizeof(info));
    frames = decode_stream_chunked(stream, stream_len, 64U, decoded, 2048U, &info);
    assert(frames == 2048U);
    assert(info.input_channels == 1U);
    energy_l = 0;
    for (size_t i = 0U; i < frames; ++i) {
        assert(decoded[i * 2U] == decoded[i * 2U + 1U]);
        energy_l += (int64_t)decoded[i * 2U] * (int64_t)decoded[i * 2U];
    }
    assert(energy_l > 100000);
}

static void test_error_handling(void)
{
    uint8_t bad[16];
    int16_t pcm[PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS];
    AudioPcmInfo info;
    uint8_t *ptr;
    size_t left;
    AudioDecoderResult res;

    memset(bad, 'X', sizeof(bad));
    assert(m4a_reset() == AUDIO_DEC_OK);
    ptr = bad;
    left = sizeof(bad);
    res = m4a_decode(&ptr, &left, pcm, PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS, &info);
    assert(res == AUDIO_DEC_CORRUPT);
    assert(m4a_last_error() != 0);

    uint8_t cfg[M4A_CONFIG_PKT_SIZE];
    build_aac_config_pkt(cfg, 2U, 44100U);
    cfg[4] = 99U;
    assert(m4a_reset() == AUDIO_DEC_OK);
    ptr = cfg;
    left = sizeof(cfg);
    res = m4a_decode(&ptr, &left, pcm, PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS, &info);
    assert(res == AUDIO_DEC_UNSUPPORTED);
}

int main(void)
{
    test_alac_verbatim_stereo();
    test_alac_compressed_stereo_24bit_and_mix();
    test_alac_compressed_mono_mode15();
    test_aac_lc_helix_stereo_and_mono();
    test_error_handling();
    printf("PASS: m4a_stream_test (ALAC verbatim/compressed/24-bit/mode15 + Helix AAC-LC stereo/mono)\n");
    return 0;
}
