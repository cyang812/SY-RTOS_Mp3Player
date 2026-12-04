#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ape_stream.h"
#include "audio_decoder.h"
#include "player_config.h"

/* Minimal Monkey's Audio (v3.97 / v3.98 / v3.99, c1000-c3000) reference
 * encoder used only by this unit test to verify bit-exact round-trip decode. */

static const uint16_t enc_counts_3970[22] = {
    0U, 14824U, 28224U, 39348U, 47855U, 53994U, 58171U, 60926U,
    62682U, 63786U, 64463U, 64878U, 65126U, 65276U, 65365U, 65419U,
    65450U, 65469U, 65480U, 65487U, 65491U, 65493U
};

static const uint16_t enc_counts_3980[22] = {
    0U, 19578U, 36160U, 48417U, 56323U, 60899U, 63265U, 64435U,
    64971U, 65232U, 65351U, 65416U, 65447U, 65466U, 65476U, 65482U,
    65485U, 65488U, 65490U, 65491U, 65492U, 65493U
};

static const uint32_t enc_k_sum_min[32] = {
    0U, 32U, 64U, 128U, 256U, 512U, 1024U, 2048U,
    4096U, 8192U, 16384U, 32768U, 65536U, 131072U, 262144U, 524288U,
    1048576U, 2097152U, 4194304U, 8388608U, 16777216U, 33554432U,
    67108864U, 134217728U, 268435456U, 536870912U, 1073741824U,
    2147483648U, 0U, 0U, 0U, 0U
};

typedef struct {
    uint8_t *buf;
    size_t cap;
    size_t len;
} ByteVec;

static void bv_push(ByteVec *v, uint8_t b)
{
    assert(v->len < v->cap);
    v->buf[v->len++] = b;
}

static void bv_push_le16(ByteVec *v, uint16_t x)
{
    bv_push(v, (uint8_t)(x & 0xFFU));
    bv_push(v, (uint8_t)((x >> 8U) & 0xFFU));
}

static void bv_push_le32(ByteVec *v, uint32_t x)
{
    bv_push(v, (uint8_t)(x & 0xFFU));
    bv_push(v, (uint8_t)((x >> 8U) & 0xFFU));
    bv_push(v, (uint8_t)((x >> 16U) & 0xFFU));
    bv_push(v, (uint8_t)((x >> 24U) & 0xFFU));
}

static void bv_push_be32(ByteVec *v, uint32_t x)
{
    bv_push(v, (uint8_t)((x >> 24U) & 0xFFU));
    bv_push(v, (uint8_t)((x >> 16U) & 0xFFU));
    bv_push(v, (uint8_t)((x >> 8U) & 0xFFU));
    bv_push(v, (uint8_t)(x & 0xFFU));
}

typedef struct {
    ByteVec *out;
    uint32_t low;
    uint32_t range;
    uint32_t help;
    uint8_t buffer;
    uint32_t buffered_ffs;
} RcEnc;

static void rc_enc_init(RcEnc *rc, ByteVec *out)
{
    rc->out = out;
    rc->low = 0U;
    rc->range = 0x80000000U;
    rc->help = 0U;
    rc->buffer = 0U;
    rc->buffered_ffs = 0U;
}

static void rc_enc_normalize(RcEnc *rc)
{
    while (rc->range <= 0x00800000U) {
        if (rc->low < (0xFFU << 23U)) {
            bv_push(rc->out, rc->buffer);
            while (rc->buffered_ffs > 0U) {
                bv_push(rc->out, 0xFFU);
                rc->buffered_ffs--;
            }
            rc->buffer = (uint8_t)(rc->low >> 23U);
        } else if ((rc->low & 0x80000000U) != 0U) {
            bv_push(rc->out, (uint8_t)(rc->buffer + 1U));
            while (rc->buffered_ffs > 0U) {
                bv_push(rc->out, 0x00U);
                rc->buffered_ffs--;
            }
            rc->buffer = (uint8_t)((rc->low >> 23U) & 0xFFU);
        } else {
            rc->buffered_ffs++;
        }
        rc->low = (rc->low << 8U) & 0x7FFFFFFFU;
        rc->range <<= 8U;
    }
}

static void rc_enc_freq(RcEnc *rc, uint32_t sy_f, uint32_t lt_f, uint32_t tot_f)
{
    rc_enc_normalize(rc);
    rc->help = rc->range / tot_f;
    rc->low += rc->help * lt_f;
    rc->range = rc->help * sy_f;
}

static void rc_enc_shift(RcEnc *rc, uint32_t sy_f, uint32_t lt_f, uint32_t shift)
{
    rc_enc_normalize(rc);
    rc->help = rc->range >> shift;
    rc->low += rc->help * lt_f;
    rc->range = rc->help * sy_f;
}

static void rc_enc_bits(RcEnc *rc, uint32_t val, uint32_t bits)
{
    if (bits == 0U) {
        return;
    }
    rc_enc_shift(rc, 1U, val, bits);
}

static void rc_enc_finish(RcEnc *rc)
{
    uint32_t tmp;
    rc_enc_normalize(rc);
    tmp = (rc->low >> 23U) + 1U;
    if (tmp > 0xFFU) {
        bv_push(rc->out, (uint8_t)(rc->buffer + 1U));
        while (rc->buffered_ffs > 0U) {
            bv_push(rc->out, 0x00U);
            rc->buffered_ffs--;
        }
    } else {
        bv_push(rc->out, rc->buffer);
        while (rc->buffered_ffs > 0U) {
            bv_push(rc->out, 0xFFU);
            rc->buffered_ffs--;
        }
    }
    bv_push(rc->out, (uint8_t)(tmp & 0xFFU));
    bv_push(rc->out, 0U);
    bv_push(rc->out, 0U);
    bv_push(rc->out, 0U);
    bv_push(rc->out, 0U);
}

static void rc_enc_symbol(RcEnc *rc, const uint16_t *counts, uint32_t sym)
{
    if (sym >= 21U) {
        uint32_t cf = (sym - 21U) + 65493U;
        rc_enc_shift(rc, 1U, cf, 16U);
    } else {
        rc_enc_shift(rc,
                     (uint32_t)counts[sym + 1U] - (uint32_t)counts[sym],
                     (uint32_t)counts[sym],
                     16U);
    }
}

typedef struct {
    uint32_t k;
    uint32_t ksum;
} EncRice;

static void enc_update_rice(EncRice *r, uint32_t x)
{
    uint32_t delta = (x + 1U) >> 1U;
    uint32_t decay = (r->ksum + 16U) >> 5U;
    r->ksum = (r->ksum + delta >= decay) ? (r->ksum + delta - decay) : 0U;
    if (r->k > 0U && r->ksum < enc_k_sum_min[r->k]) {
        r->k--;
    } else if (r->k < 27U && r->ksum >= enc_k_sum_min[r->k + 1U]) {
        r->k++;
    }
}

static uint32_t signed_to_zigzag(int32_t v)
{
    if (v > 0) {
        return ((uint32_t)(v - 1) << 1U) | 1U;
    }
    return ((uint32_t)(-v)) << 1U;
}

static void enc_value(RcEnc *rc, EncRice *r, uint16_t version, int32_t sv)
{
    uint32_t x = signed_to_zigzag(sv);

    if (version >= 3990U) {
        uint32_t pivot = r->ksum >> 5U;
        uint32_t overflow;
        uint32_t base;

        if (pivot == 0U) {
            pivot = 1U;
        }
        overflow = x / pivot;
        base = x - overflow * pivot;

        if (overflow < 63U) {
            rc_enc_symbol(rc, enc_counts_3980, overflow);
        } else {
            rc_enc_symbol(rc, enc_counts_3980, 63U);
            rc_enc_bits(rc, (overflow >> 16U) & 0xFFFFU, 16U);
            rc_enc_bits(rc, overflow & 0xFFFFU, 16U);
        }

        if (pivot < 0x10000U) {
            rc_enc_freq(rc, 1U, base, pivot);
        } else {
            uint32_t base_hi = pivot;
            uint32_t bbits = 0U;
            while ((base_hi & ~0xFFFFU) != 0U) {
                base_hi >>= 1U;
                bbits++;
            }
            rc_enc_freq(rc, 1U, base >> bbits, base_hi + 1U);
            rc_enc_bits(rc, base & ((1U << bbits) - 1U), bbits);
        }
        enc_update_rice(r, x);
    } else {
        const uint16_t *counts = (version < 3980U) ? enc_counts_3970 : enc_counts_3980;
        uint32_t tmpk = (r->k < 1U) ? 0U : (r->k - 1U);
        uint32_t overflow = x >> tmpk;
        uint32_t base = x & ((1U << tmpk) - 1U);

        if (overflow >= 63U) {
            uint32_t bits = 0U;
            uint32_t t = x;
            while (t > 0U) {
                t >>= 1U;
                bits++;
            }
            rc_enc_symbol(rc, counts, 63U);
            rc_enc_bits(rc, bits, 5U);
            tmpk = bits;
            base = x;
        } else {
            rc_enc_symbol(rc, counts, overflow);
        }

        if (tmpk <= 16U) {
            rc_enc_bits(rc, base, tmpk);
        } else {
            rc_enc_bits(rc, base & 0xFFFFU, 16U);
            rc_enc_bits(rc, base >> 16U, tmpk - 16U);
        }
        enc_update_rice(r, x);
    }
}

static int32_t enc_sgn(int32_t x)
{
    return (x > 0) ? 1 : ((x < 0) ? -1 : 0);
}

static int16_t enc_clip16(int32_t x)
{
    if (x > 32767) return 32767;
    if (x < -32768) return -32768;
    return (int16_t)x;
}

typedef struct {
    uint32_t order;
    uint32_t fracbits;
    int32_t avg;
    int16_t coeffs[64];
    int16_t delay[1024];
    int16_t adapt[1024];
    size_t pos;
} EncNNFilter;

static void enc_nn_init(EncNNFilter *f, uint32_t order, uint32_t fracbits)
{
    memset(f, 0, sizeof(*f));
    f->order = order;
    f->fracbits = fracbits;
    f->pos = order;
}

static int32_t enc_nn_compress(EncNNFilter *f, uint16_t version, int32_t in)
{
    int32_t dot = 0;
    int32_t out;
    uint32_t i;

    if (f->order == 0U) {
        return in;
    }

    for (i = 0U; i < f->order; i++) {
        dot += (int32_t)f->delay[f->pos - f->order + i] * (int32_t)f->coeffs[i];
    }

    out = in - ((dot + (1 << (f->fracbits - 1U))) >> f->fracbits);

    if (out > 0) {
        for (i = 0U; i < f->order; i++) {
            f->coeffs[i] = (int16_t)(f->coeffs[i] + f->adapt[f->pos - f->order + i]);
        }
    } else if (out < 0) {
        for (i = 0U; i < f->order; i++) {
            f->coeffs[i] = (int16_t)(f->coeffs[i] - f->adapt[f->pos - f->order + i]);
        }
    }

    f->delay[f->pos] = enc_clip16(in);

    if (version >= 3980U) {
        int32_t absin = (in < 0) ? -in : in;
        int32_t s = enc_sgn(in);

        if (absin > (f->avg * 3)) {
            f->adapt[f->pos] = (int16_t)(s * 32);
        } else if (absin > ((f->avg * 4) / 3)) {
            f->adapt[f->pos] = (int16_t)(s * 16);
        } else if (absin > 0) {
            f->adapt[f->pos] = (int16_t)(s * 8);
        } else {
            f->adapt[f->pos] = 0;
        }

        f->avg += (absin - f->avg) / 16;
        f->adapt[f->pos - 1U] = (int16_t)(f->adapt[f->pos - 1U] >> 1);
        f->adapt[f->pos - 2U] = (int16_t)(f->adapt[f->pos - 2U] >> 1);
        f->adapt[f->pos - 8U] = (int16_t)(f->adapt[f->pos - 8U] >> 1);
    } else {
        f->adapt[f->pos] = (int16_t)enc_sgn(in);
    }

    f->pos++;
    if (f->pos == 512U + f->order) {
        memmove(&f->delay[0], &f->delay[512], f->order * sizeof(int16_t));
        memmove(&f->adapt[0], &f->adapt[512], f->order * sizeof(int16_t));
        f->pos = f->order;
    }
    return out;
}

typedef struct {
    int32_t lastA[2];
    int32_t filterA[2];
    int32_t filterB[2];
    int32_t coeffsA[2][4];
    int32_t coeffsB[2][5];
    int32_t delayA[2][600];
    int32_t delayB[2][600];
    int32_t adaptA[2][600];
    int32_t adaptB[2][600];
    size_t pos;
} EncPred;

static void enc_pred_init(EncPred *p)
{
    uint32_t ch;
    memset(p, 0, sizeof(*p));
    for (ch = 0U; ch < 2U; ch++) {
        p->coeffsA[ch][0] = 360;
        p->coeffsA[ch][1] = 317;
        p->coeffsA[ch][2] = -109;
        p->coeffsA[ch][3] = 98;
    }
    p->pos = 8U;
}

static void enc_pred_step_pos(EncPred *p)
{
    uint32_t ch;
    p->pos++;
    if (p->pos == 520U) {
        for (ch = 0U; ch < 2U; ch++) {
            memmove(&p->delayA[ch][0], &p->delayA[ch][512], 8U * sizeof(int32_t));
            memmove(&p->delayB[ch][0], &p->delayB[ch][512], 8U * sizeof(int32_t));
            memmove(&p->adaptA[ch][0], &p->adaptA[ch][512], 8U * sizeof(int32_t));
            memmove(&p->adaptB[ch][0], &p->adaptB[ch][512], 8U * sizeof(int32_t));
        }
        p->pos = 8U;
    }
}

static int32_t enc_pred_mono(EncPred *p, int32_t sample)
{
    size_t idx = p->pos;
    int32_t currentA = sample - ((p->filterA[0] * 31) >> 5);
    int32_t predA;
    int32_t out;

    p->filterA[0] = sample;
    p->delayA[0][idx] = p->lastA[0];
    p->delayA[0][idx - 1U] = p->delayA[0][idx] - p->delayA[0][idx - 1U];

    predA = p->delayA[0][idx] * p->coeffsA[0][0] +
            p->delayA[0][idx - 1U] * p->coeffsA[0][1] +
            p->delayA[0][idx - 2U] * p->coeffsA[0][2] +
            p->delayA[0][idx - 3U] * p->coeffsA[0][3];

    out = currentA - (predA >> 10);

    p->adaptA[0][idx] = enc_sgn(p->delayA[0][idx]);
    p->adaptA[0][idx - 1U] = enc_sgn(p->delayA[0][idx - 1U]);

    if (out > 0) {
        p->coeffsA[0][0] += p->adaptA[0][idx];
        p->coeffsA[0][1] += p->adaptA[0][idx - 1U];
        p->coeffsA[0][2] += p->adaptA[0][idx - 2U];
        p->coeffsA[0][3] += p->adaptA[0][idx - 3U];
    } else if (out < 0) {
        p->coeffsA[0][0] -= p->adaptA[0][idx];
        p->coeffsA[0][1] -= p->adaptA[0][idx - 1U];
        p->coeffsA[0][2] -= p->adaptA[0][idx - 2U];
        p->coeffsA[0][3] -= p->adaptA[0][idx - 3U];
    }

    p->lastA[0] = currentA;
    enc_pred_step_pos(p);
    return out;
}

static int32_t enc_pred_stereo_ch(EncPred *p, uint32_t ch, int32_t sample_a, int32_t sample_b)
{
    size_t idx = p->pos;
    int32_t currentA = sample_a - ((p->filterA[ch] * 31) >> 5);
    int32_t predA;
    int32_t predB;
    int32_t out;

    p->filterA[ch] = sample_a;
    p->delayA[ch][idx] = p->lastA[ch];
    p->delayA[ch][idx - 1U] = p->delayA[ch][idx] - p->delayA[ch][idx - 1U];

    p->delayB[ch][idx] = sample_b - ((p->filterB[ch] * 31) >> 5);
    p->filterB[ch] = sample_b;
    p->delayB[ch][idx - 1U] = p->delayB[ch][idx] - p->delayB[ch][idx - 1U];

    predA = p->delayA[ch][idx] * p->coeffsA[ch][0] +
            p->delayA[ch][idx - 1U] * p->coeffsA[ch][1] +
            p->delayA[ch][idx - 2U] * p->coeffsA[ch][2] +
            p->delayA[ch][idx - 3U] * p->coeffsA[ch][3];

    predB = p->delayB[ch][idx] * p->coeffsB[ch][0] +
            p->delayB[ch][idx - 1U] * p->coeffsB[ch][1] +
            p->delayB[ch][idx - 2U] * p->coeffsB[ch][2] +
            p->delayB[ch][idx - 3U] * p->coeffsB[ch][3] +
            p->delayB[ch][idx - 4U] * p->coeffsB[ch][4];

    out = currentA - ((predA + (predB >> 1)) >> 10);

    p->adaptA[ch][idx] = enc_sgn(p->delayA[ch][idx]);
    p->adaptA[ch][idx - 1U] = enc_sgn(p->delayA[ch][idx - 1U]);
    p->adaptB[ch][idx] = enc_sgn(p->delayB[ch][idx]);
    p->adaptB[ch][idx - 1U] = enc_sgn(p->delayB[ch][idx - 1U]);

    if (out > 0) {
        p->coeffsA[ch][0] += p->adaptA[ch][idx];
        p->coeffsA[ch][1] += p->adaptA[ch][idx - 1U];
        p->coeffsA[ch][2] += p->adaptA[ch][idx - 2U];
        p->coeffsA[ch][3] += p->adaptA[ch][idx - 3U];
        p->coeffsB[ch][0] += p->adaptB[ch][idx];
        p->coeffsB[ch][1] += p->adaptB[ch][idx - 1U];
        p->coeffsB[ch][2] += p->adaptB[ch][idx - 2U];
        p->coeffsB[ch][3] += p->adaptB[ch][idx - 3U];
        p->coeffsB[ch][4] += p->adaptB[ch][idx - 4U];
    } else if (out < 0) {
        p->coeffsA[ch][0] -= p->adaptA[ch][idx];
        p->coeffsA[ch][1] -= p->adaptA[ch][idx - 1U];
        p->coeffsA[ch][2] -= p->adaptA[ch][idx - 2U];
        p->coeffsA[ch][3] -= p->adaptA[ch][idx - 3U];
        p->coeffsB[ch][0] -= p->adaptB[ch][idx];
        p->coeffsB[ch][1] -= p->adaptB[ch][idx - 1U];
        p->coeffsB[ch][2] -= p->adaptB[ch][idx - 2U];
        p->coeffsB[ch][3] -= p->adaptB[ch][idx - 3U];
        p->coeffsB[ch][4] -= p->adaptB[ch][idx - 4U];
    }

    p->lastA[ch] = currentA;
    return out;
}

static void append_syac(ByteVec *stream,
                        uint16_t version,
                        uint16_t comp,
                        uint16_t channels,
                        uint16_t bps,
                        uint32_t sample_rate,
                        uint32_t bitrate)
{
    bv_push(stream, 'S');
    bv_push(stream, 'Y');
    bv_push(stream, 'A');
    bv_push(stream, 'C');
    bv_push_le16(stream, version);
    bv_push_le16(stream, comp);
    bv_push_le16(stream, channels);
    bv_push_le16(stream, bps);
    bv_push_le32(stream, sample_rate);
    bv_push_le32(stream, bitrate);
}

static void append_syap_frame(ByteVec *stream,
                              uint16_t version,
                              uint16_t comp,
                              uint16_t channels,
                              uint32_t special_flags,
                              uint32_t skip_bytes,
                              const int32_t *left_in,
                              const int32_t *right_in,
                              size_t frame_count)
{
    static uint8_t logical_buf[262144];
    ByteVec logical = { logical_buf, sizeof(logical_buf), 0U };
    RcEnc rc;
    EncRice rice[2];
    EncNNFilter nn[2];
    EncPred pred;
    uint32_t order = 0U;
    size_t i;
    size_t aligned_len;

    for (i = 0U; i < skip_bytes; i++) {
        bv_push(&logical, (uint8_t)(0xA0U + i));
    }

    if (special_flags != 0U) {
        bv_push_be32(&logical, 0x80000000U | 0x12345678U);
        bv_push_be32(&logical, special_flags);
    } else {
        bv_push_be32(&logical, 0x12345678U);
    }

    if (comp == APE_COMP_NORMAL) {
        order = 16U;
    } else if (comp == APE_COMP_HIGH) {
        order = 64U;
    }

    rice[0].k = 10U;
    rice[0].ksum = (1U << 10U) * 16U;
    rice[1].k = 10U;
    rice[1].ksum = (1U << 10U) * 16U;
    enc_nn_init(&nn[0], order, 11U);
    enc_nn_init(&nn[1], order, 11U);
    enc_pred_init(&pred);
    rc_enc_init(&rc, &logical);

    if (channels == 1U) {
        if ((special_flags & APE_FRAME_MONO_SILENCE) == 0U) {
            for (i = 0U; i < frame_count; i++) {
                int32_t res = enc_pred_mono(&pred, left_in[i]);
                res = enc_nn_compress(&nn[0], version, res);
                enc_value(&rc, &rice[0], version, res);
            }
            rc_enc_finish(&rc);
        }
    } else if ((special_flags & APE_FRAME_STEREO_SILENCE) == APE_FRAME_STEREO_SILENCE) {
        /* Silent frame: no entropy payload needed. */
    } else if ((special_flags & APE_FRAME_PSEUDO_STEREO) != 0U) {
        for (i = 0U; i < frame_count; i++) {
            int32_t res = enc_pred_mono(&pred, left_in[i]);
            res = enc_nn_compress(&nn[0], version, res);
            enc_value(&rc, &rice[0], version, res);
        }
        rc_enc_finish(&rc);
    } else {
        int32_t prev_x = 0;
        for (i = 0U; i < frame_count; i++) {
            int32_t l = left_in[i];
            int32_t r = right_in[i];
            int32_t y = l - r;
            int32_t x = r + (y / 2);
            int32_t res_y = enc_pred_stereo_ch(&pred, 0U, y, prev_x);
            int32_t res_x = enc_pred_stereo_ch(&pred, 1U, x, y);
            enc_pred_step_pos(&pred);
            prev_x = x;

            res_y = enc_nn_compress(&nn[0], version, res_y);
            res_x = enc_nn_compress(&nn[1], version, res_x);
            enc_value(&rc, &rice[0], version, res_y);
            enc_value(&rc, &rice[1], version, res_x);
        }
        rc_enc_finish(&rc);
    }

    aligned_len = (logical.len + 3U) & ~(size_t)3U;
    while (logical.len < aligned_len) {
        bv_push(&logical, 0U);
    }

    bv_push(stream, 'S');
    bv_push(stream, 'Y');
    bv_push(stream, 'A');
    bv_push(stream, 'P');
    bv_push_le32(stream, (uint32_t)frame_count);
    bv_push_le32(stream, (uint32_t)aligned_len);
    bv_push_le32(stream, skip_bytes);

    /* Convert logical bytes into 32-bit LE word order (idx ^ 3). */
    for (i = 0U; i < aligned_len; i += 4U) {
        bv_push(stream, logical.buf[i + 3U]);
        bv_push(stream, logical.buf[i + 2U]);
        bv_push(stream, logical.buf[i + 1U]);
        bv_push(stream, logical.buf[i + 0U]);
    }
}

static size_t decode_all(const uint8_t *data,
                         size_t len,
                         size_t chunk_size,
                         int16_t *out_pcm,
                         size_t max_frames,
                         uint32_t expected_rate)
{
    size_t offset = 0U;
    size_t decoded_frames = 0U;
    int16_t block[PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS];
    AudioPcmInfo info;

    assert(ape_reset() == AUDIO_DEC_OK);

    while (offset < len) {
        size_t give = len - offset;
        uint8_t *ptr;
        size_t left;

        if (chunk_size > 0U && give > chunk_size) {
            give = chunk_size;
        }
        ptr = (uint8_t *)(data + offset);
        left = give;

        for (;;) {
            AudioDecoderResult res = ape_decode(&ptr, &left, block,
                                                PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS,
                                                &info);
            if (res == AUDIO_DEC_FRAME_READY) {
                assert(info.sample_rate == expected_rate);
                assert(info.frames == PLAYER_PCM_FRAMES);
                assert(decoded_frames + info.frames <= max_frames);
                memcpy(&out_pcm[decoded_frames * 2U], block,
                       info.frames * 2U * sizeof(int16_t));
                decoded_frames += info.frames;
                continue;
            }
            assert(res == AUDIO_DEC_NEED_INPUT);
            assert(left == 0U);
            break;
        }
        offset += give;
    }

    for (;;) {
        AudioDecoderResult res = ape_finish(block,
                                            PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS,
                                            &info);
        if (res == AUDIO_DEC_END) {
            break;
        }
        assert(res == AUDIO_DEC_FRAME_READY);
        assert(info.sample_rate == expected_rate);
        assert(info.frames > 0U);
        assert(decoded_frames + info.frames <= max_frames);
        memcpy(&out_pcm[decoded_frames * 2U], block,
               info.frames * 2U * sizeof(int16_t));
        decoded_frames += info.frames;
    }

    return decoded_frames;
}

static void generate_stereo_signal(int32_t *left, int32_t *right, size_t n, int32_t scale)
{
    size_t i;
    int32_t s = 12345;
    for (i = 0U; i < n; i++) {
        int32_t wave_l = (int32_t)(((int32_t)((i * 37U) % 257U) - 128) * scale / 128);
        int32_t wave_r = (int32_t)(((int32_t)((i * 53U + 19U) % 257U) - 128) * scale / 128);
        s = (s * 1103515245 + 12345) & 0x7FFFFFFF;
        left[i] = wave_l + ((s >> 22) - 256) * scale / 1024;
        right[i] = wave_r - ((s >> 23) - 128) * scale / 1024;
    }
}

static void test_roundtrip_variant(uint16_t version,
                                   uint16_t comp,
                                   uint16_t channels,
                                   uint16_t bps,
                                   uint32_t rate,
                                   size_t total_frames,
                                   size_t chunk_size,
                                   uint32_t skip_bytes)
{
    static uint8_t stream_buf[524288];
    static int32_t left[4096];
    static int32_t right[4096];
    static int16_t decoded[4096 * 2];
    ByteVec stream = { stream_buf, sizeof(stream_buf), 0U };
    int32_t scale = (bps == 8U) ? 100 : ((bps == 24U) ? 6000000 : 24000);
    size_t got;
    size_t i;

    assert(total_frames <= 4096U);
    generate_stereo_signal(left, right, total_frames, scale);

    append_syac(&stream, version, comp, channels, bps, rate, 900000U);
    append_syap_frame(&stream, version, comp, channels, 0U, skip_bytes,
                      left, right, total_frames);

    got = decode_all(stream.buf, stream.len, chunk_size, decoded, 4096U, rate);
    assert(got == total_frames);

    for (i = 0U; i < total_frames; i++) {
        int16_t exp_l;
        int16_t exp_r;

        if (bps == 8U) {
            exp_l = (int16_t)(left[i] * 256);
            exp_r = (channels == 1U) ? exp_l : (int16_t)(right[i] * 256);
        } else if (bps == 24U) {
            exp_l = (int16_t)(left[i] >> 8);
            exp_r = (channels == 1U) ? exp_l : (int16_t)(right[i] >> 8);
        } else {
            exp_l = (int16_t)left[i];
            exp_r = (channels == 1U) ? exp_l : (int16_t)right[i];
        }

        assert(decoded[i * 2U] == exp_l);
        assert(decoded[i * 2U + 1U] == exp_r);
    }
}

static void test_multi_frame_special_modes(void)
{
    static uint8_t stream_buf[524288];
    static int32_t left[1500];
    static int32_t right[1500];
    static int16_t decoded[4096 * 2];
    ByteVec stream = { stream_buf, sizeof(stream_buf), 0U };
    size_t got;
    size_t i;

    generate_stereo_signal(left, right, 1500U, 20000);

    append_syac(&stream, 3990U, APE_COMP_NORMAL, 2U, 16U, 44100U, 800000U);
    /* Frame 0: normal stereo (500 samples, skip=1) */
    append_syap_frame(&stream, 3990U, APE_COMP_NORMAL, 2U, 0U, 1U,
                      left, right, 500U);
    /* Frame 1: stereo silence (400 samples, skip=2) */
    append_syap_frame(&stream, 3990U, APE_COMP_NORMAL, 2U,
                      APE_FRAME_STEREO_SILENCE, 2U, NULL, NULL, 400U);
    /* Frame 2: pseudo-stereo (700 samples, skip=3) */
    append_syap_frame(&stream, 3990U, APE_COMP_NORMAL, 2U,
                      APE_FRAME_PSEUDO_STEREO, 3U, &left[500], NULL, 700U);

    got = decode_all(stream.buf, stream.len, 29U, decoded, 4096U, 44100U);
    assert(got == 1600U);

    for (i = 0U; i < 500U; i++) {
        assert(decoded[i * 2U] == (int16_t)left[i]);
        assert(decoded[i * 2U + 1U] == (int16_t)right[i]);
    }
    for (i = 500U; i < 900U; i++) {
        assert(decoded[i * 2U] == 0);
        assert(decoded[i * 2U + 1U] == 0);
    }
    for (i = 900U; i < 1600U; i++) {
        int16_t exp = (int16_t)left[i - 400U];
        assert(decoded[i * 2U] == exp);
        assert(decoded[i * 2U + 1U] == exp);
    }
}

static void test_unsupported_and_corrupt(void)
{
    uint8_t cfg[64];
    ByteVec v = { cfg, sizeof(cfg), 0U };
    int16_t pcm[PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS];
    AudioPcmInfo info;
    uint8_t *ptr;
    size_t left;

    /* Reject c4000 (Extra High). */
    append_syac(&v, 3990U, APE_COMP_EXTRA_HIGH, 2U, 16U, 44100U, 0U);
    assert(ape_reset() == AUDIO_DEC_OK);
    ptr = v.buf;
    left = v.len;
    assert(ape_decode(&ptr, &left, pcm, PLAYER_PCM_FRAMES * 2U, &info) ==
           AUDIO_DEC_UNSUPPORTED);

    /* Reject c5000 (Insane). */
    v.len = 0U;
    append_syac(&v, 3990U, APE_COMP_INSANE, 2U, 16U, 44100U, 0U);
    assert(ape_reset() == AUDIO_DEC_OK);
    ptr = v.buf;
    left = v.len;
    assert(ape_decode(&ptr, &left, pcm, PLAYER_PCM_FRAMES * 2U, &info) ==
           AUDIO_DEC_UNSUPPORTED);

    /* Reject version < 3970. */
    v.len = 0U;
    append_syac(&v, 3960U, APE_COMP_NORMAL, 2U, 16U, 44100U, 0U);
    assert(ape_reset() == AUDIO_DEC_OK);
    ptr = v.buf;
    left = v.len;
    assert(ape_decode(&ptr, &left, pcm, PLAYER_PCM_FRAMES * 2U, &info) ==
           AUDIO_DEC_UNSUPPORTED);

    /* Reject invalid magic. */
    memcpy(cfg, "NOPE0000", 8U);
    assert(ape_reset() == AUDIO_DEC_OK);
    ptr = cfg;
    left = 8U;
    assert(ape_decode(&ptr, &left, pcm, PLAYER_PCM_FRAMES * 2U, &info) ==
           AUDIO_DEC_CORRUPT);
}

static void test_large_frame_sliding_window(void)
{
    static uint8_t stream_buf[262144];
    static int32_t left[20000];
    static int32_t right[20000];
    static int16_t decoded[20000 * 2];
    ByteVec stream = { stream_buf, sizeof(stream_buf), 0U };
    uint32_t seed = 0x13579BDFU;
    size_t got;
    size_t i;

    /* High-entropy signal so compressed single APE frame exceeds 32 KB in_buf. */
    for (i = 0U; i < 20000U; i++) {
        seed = seed * 1664525U + 1013904223U;
        left[i] = (int16_t)(seed >> 16U);
        seed = seed * 1664525U + 1013904223U;
        right[i] = (int16_t)(seed >> 16U);
    }

    append_syac(&stream, 3990U, APE_COMP_NORMAL, 2U, 16U, 44100U, 1000000U);
    append_syap_frame(&stream, 3990U, APE_COMP_NORMAL, 2U, 0U, 2U,
                      left, right, 20000U);
    assert(stream.len > 48000U);

    got = decode_all(stream.buf, stream.len, 1024U, decoded, 20000U, 44100U);
    assert(got == 20000U);
    for (i = 0U; i < 20000U; i++) {
        assert(decoded[i * 2U] == (int16_t)left[i]);
        assert(decoded[i * 2U + 1U] == (int16_t)right[i]);
    }
}

int main(void)
{
    /* v3.99 c1000 / c2000 / c3000 stereo 16-bit across compaction boundaries */
    test_roundtrip_variant(3990U, APE_COMP_FAST,   2U, 16U, 44100U, 2600U, 0U,  0U);
    test_roundtrip_variant(3990U, APE_COMP_NORMAL, 2U, 16U, 48000U, 2600U, 37U, 1U);
    test_roundtrip_variant(3990U, APE_COMP_HIGH,   2U, 16U, 32000U, 2600U, 17U, 2U);

    /* Legacy v3.97 and v3.98 range/filter variants */
    test_roundtrip_variant(3970U, APE_COMP_NORMAL, 2U, 16U, 44100U, 1800U, 53U, 3U);
    test_roundtrip_variant(3980U, APE_COMP_HIGH,   2U, 16U, 44100U, 1800U, 64U, 1U);

    /* Mono 16-bit, 8-bit, and 24-bit */
    test_roundtrip_variant(3990U, APE_COMP_NORMAL, 1U, 16U, 44100U, 1500U, 41U, 2U);
    test_roundtrip_variant(3990U, APE_COMP_FAST,   2U, 8U,  44100U, 1300U, 31U, 0U);
    test_roundtrip_variant(3990U, APE_COMP_NORMAL, 2U, 24U, 48000U, 1500U, 73U, 1U);

    /* Multi-frame special modes + chunked streaming */
    test_multi_frame_special_modes();

    /* Single >48 KB APE frame forcing multiple 32 KB sliding-window compactions */
    test_large_frame_sliding_window();

    /* Rejection and error handling */
    test_unsupported_and_corrupt();

    printf("ape_stream_test passed\n");
    return 0;
}
