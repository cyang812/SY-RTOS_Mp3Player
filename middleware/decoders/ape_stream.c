#include "ape_stream.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "decoder_sdram.h"
#include "player_config.h"

#define APE_ERR_BAD_ARG         (-1)
#define APE_ERR_CORRUPT         (-2)
#define APE_ERR_UNSUPPORTED     (-3)
#define APE_ERR_TRUNCATED       (-4)

#define APE_CODE_BITS           32U
#define APE_TOP_VALUE           (1UL << (APE_CODE_BITS - 1U))
#define APE_EXTRA_BITS          (((APE_CODE_BITS - 2U) % 8U) + 1U)
#define APE_BOTTOM_VALUE        (APE_TOP_VALUE >> 8U)
#define APE_MODEL_ELEMENTS      64U
#define APE_MIN_STREAM_MARGIN   64U

typedef enum {
    APE_STATE_HDR = 0,
    APE_STATE_CONFIG_BODY,
    APE_STATE_FRAME_HDR,
    APE_STATE_FRAME_DATA,
    APE_STATE_FRAME_DRAIN
} ApeParseState;

typedef struct {
    uint32_t low;
    uint32_t range;
    uint32_t help;
    uint32_t buffer;
} ApeRangeCoder;

typedef struct {
    uint32_t k;
    uint32_t ksum;
} ApeRiceState;

typedef struct {
    uint32_t order;
    uint32_t fracbits;
    int32_t avg;
    size_t pos;
} ApeFilterState;

typedef struct {
    int32_t lastA[2];
    int32_t filterA[2];
    int32_t filterB[2];
    int32_t coeffsA[2][4];
    int32_t coeffsB[2][5];
    size_t pos;
} ApePredictorState;

static const uint16_t counts_3970[22] = {
    0U, 14824U, 28224U, 39348U, 47855U, 53994U, 58171U, 60926U,
    62682U, 63786U, 64463U, 64878U, 65126U, 65276U, 65365U, 65419U,
    65450U, 65469U, 65480U, 65487U, 65491U, 65493U
};

static const uint16_t counts_3980[22] = {
    0U, 19578U, 36160U, 48417U, 56323U, 60899U, 63265U, 64435U,
    64971U, 65232U, 65351U, 65416U, 65447U, 65466U, 65476U, 65482U,
    65485U, 65488U, 65490U, 65491U, 65492U, 65493U
};

static const uint32_t k_sum_min_boundary[32] = {
    0U, 32U, 64U, 128U, 256U, 512U, 1024U, 2048U,
    4096U, 8192U, 16384U, 32768U, 65536U, 131072U, 262144U, 524288U,
    1048576U, 2097152U, 4194304U, 8388608U, 16777216U, 33554432U,
    67108864U, 134217728U, 268435456U, 536870912U, 1073741824U,
    2147483648U, 0U, 0U, 0U, 0U
};

static ApeParseState state;
static bool configured;
static uint16_t stream_version;
static uint16_t stream_compression;
static uint16_t stream_channels;
static uint16_t stream_bps;
static uint32_t stream_sample_rate;
static uint32_t stream_bitrate;

static uint8_t hdr_buf[APE_CONFIG_PKT_SIZE];
static size_t hdr_used;

static uint32_t frame_samples_left;
static uint32_t frame_bytes_unread;
static uint32_t frame_flags;
static bool frame_started;

static size_t in_len;
static size_t in_pos;
static size_t pcm_count;
static int last_error;

static ApeRangeCoder rc;
static ApeRiceState rice[2];
static ApeFilterState filter_state[2];
static ApePredictorState pred;

#define ape_in_buf   (decoder_sdram.ape.in_buf)
#define ape_filter   (decoder_sdram.ape.filter)
#define ape_pred_buf (decoder_sdram.ape.pred_buf)
#define ape_pcm_buf  (decoder_sdram.ape.pcm_buf)

static uint16_t read_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8U));
}

static uint32_t read_le32(const uint8_t *p)
{
    return ((uint32_t)p[0]) |
           ((uint32_t)p[1] << 8U) |
           ((uint32_t)p[2] << 16U) |
           ((uint32_t)p[3] << 24U);
}

static int32_t sgn_i32(int32_t x)
{
    if (x > 0) {
        return 1;
    }
    if (x < 0) {
        return -1;
    }
    return 0;
}

static int16_t clip_i16(int32_t v)
{
    if (v > 32767) {
        return 32767;
    }
    if (v < -32768) {
        return -32768;
    }
    return (int16_t)v;
}

static int16_t scale_to_i16(int32_t sample, uint16_t bps)
{
    if (bps == 8U) {
        int32_t v = sample * 256;
        return clip_i16(v);
    }
    if (bps == 24U) {
        if (sample > 8388607) {
            sample = 8388607;
        } else if (sample < -8388608) {
            sample = -8388608;
        }
        return clip_i16(sample >> 8);
    }
    return clip_i16(sample);
}

static AudioDecoderResult fail(AudioDecoderResult res, int err)
{
    last_error = err;
    return res;
}

static bool valid_rate(uint32_t rate)
{
    return rate == 32000U || rate == 44100U || rate == 48000U;
}

static bool valid_compression(uint16_t comp)
{
    return comp == APE_COMP_FAST ||
           comp == APE_COMP_NORMAL ||
           comp == APE_COMP_HIGH;
}

static void fill_info(AudioPcmInfo *info, uint16_t frames)
{
    info->sample_rate = stream_sample_rate;
    info->frames = frames;
    info->input_channels = (uint8_t)stream_channels;
    info->bitrate = stream_bitrate;
}

static uint8_t rc_read_byte(void)
{
    size_t idx = in_pos ^ 3U;
    in_pos++;
    if (idx < in_len) {
        return ape_in_buf[idx];
    }
    return 0U;
}

static uint32_t rc_read_u32(void)
{
    uint32_t v = ((uint32_t)rc_read_byte() << 24U);
    v |= ((uint32_t)rc_read_byte() << 16U);
    v |= ((uint32_t)rc_read_byte() << 8U);
    v |= (uint32_t)rc_read_byte();
    return v;
}

static void range_start_decoding(void)
{
    (void)rc_read_byte(); /* Skip leading Schindler dummy byte. */
    rc.buffer = (uint32_t)rc_read_byte();
    rc.low = rc.buffer >> (8U - APE_EXTRA_BITS);
    rc.range = 1UL << APE_EXTRA_BITS;
    rc.help = 0U;
}

static void range_dec_normalize(void)
{
    while (rc.range <= APE_BOTTOM_VALUE) {
        rc.buffer = (rc.buffer << 8U) | (uint32_t)rc_read_byte();
        rc.low = (rc.low << 8U) | ((rc.buffer >> 1U) & 0xFFU);
        rc.range <<= 8U;
    }
}

static uint32_t range_decode_culfreq(uint32_t tot_f)
{
    range_dec_normalize();
    rc.help = (tot_f > 0U) ? (rc.range / tot_f) : 1U;
    if (rc.help == 0U) {
        rc.help = 1U;
    }
    return rc.low / rc.help;
}

static uint32_t range_decode_culshift(uint32_t shift)
{
    range_dec_normalize();
    rc.help = rc.range >> shift;
    if (rc.help == 0U) {
        rc.help = 1U;
    }
    return rc.low / rc.help;
}

static void range_decode_update(uint32_t sy_f, uint32_t lt_f)
{
    rc.low -= rc.help * lt_f;
    rc.range = rc.help * sy_f;
}

static uint32_t range_decode_bits(uint32_t bits)
{
    uint32_t sym;
    if (bits == 0U) {
        return 0U;
    }
    sym = range_decode_culshift(bits);
    range_decode_update(1U, sym);
    return sym;
}

static uint32_t range_get_symbol(const uint16_t *counts)
{
    uint32_t cf = range_decode_culshift(16U);
    uint32_t symbol;

    if (cf > 65492U) {
        if (cf > 65535U) {
            cf = 65535U;
        }
        symbol = (cf - 65493U) + 21U;
        range_decode_update(1U, cf);
        return symbol;
    }

    symbol = 0U;
    while (symbol < 20U && counts[symbol + 1U] <= cf) {
        symbol++;
    }
    range_decode_update((uint32_t)counts[symbol + 1U] - (uint32_t)counts[symbol],
                        (uint32_t)counts[symbol]);
    return symbol;
}

static void update_rice(ApeRiceState *r, uint32_t x)
{
    uint32_t lim = (r->k > 0U) ? (r->k - 1U) : 0U;
    uint32_t delta = ((x + 1U) >> 1U);
    uint32_t decay = (r->ksum + 16U) >> 5U;

    if (r->ksum + delta >= decay) {
        r->ksum = r->ksum + delta - decay;
    } else {
        r->ksum = 0U;
    }

    if (r->k > 0U && r->ksum < k_sum_min_boundary[r->k]) {
        r->k = lim;
    } else if (r->k < 27U && r->ksum >= k_sum_min_boundary[r->k + 1U]) {
        r->k++;
    }
}

static int32_t zigzag_to_signed(uint32_t x)
{
    if ((x & 1U) != 0U) {
        return (int32_t)((x >> 1U) + 1U);
    }
    return -(int32_t)(x >> 1U);
}

static int32_t decode_entropy(ApeRiceState *r)
{
    uint32_t x;

    if (stream_version >= 3990U) {
        uint32_t pivot = r->ksum >> 5U;
        uint32_t overflow;
        uint32_t base;

        if (pivot == 0U) {
            pivot = 1U;
        }

        overflow = range_get_symbol(counts_3980);
        if (overflow == (APE_MODEL_ELEMENTS - 1U)) {
            overflow = range_decode_bits(16U) << 16U;
            overflow |= range_decode_bits(16U);
        }

        if (pivot < 0x10000U) {
            base = range_decode_culfreq(pivot);
            range_decode_update(1U, base);
        } else {
            uint32_t base_hi = pivot;
            uint32_t bbits = 0U;
            uint32_t hi;
            uint32_t lo;

            while ((base_hi & ~0xFFFFU) != 0U) {
                base_hi >>= 1U;
                bbits++;
            }
            hi = range_decode_culfreq(base_hi + 1U);
            range_decode_update(1U, hi);
            lo = range_decode_bits(bbits);
            base = (hi << bbits) + lo;
        }

        x = base + overflow * pivot;
        update_rice(r, x);
        return zigzag_to_signed(x);
    } else {
        const uint16_t *counts = (stream_version < 3980U) ? counts_3970 : counts_3980;
        uint32_t overflow = range_get_symbol(counts);
        uint32_t tmpk;

        if (overflow == (APE_MODEL_ELEMENTS - 1U)) {
            tmpk = range_decode_bits(5U);
            overflow = 0U;
        } else {
            tmpk = (r->k < 1U) ? 0U : (r->k - 1U);
        }

        if (tmpk <= 16U) {
            x = range_decode_bits(tmpk);
        } else {
            uint32_t lo = range_decode_bits(16U);
            uint32_t hi = range_decode_bits(tmpk - 16U);
            x = lo | (hi << 16U);
        }

        x += overflow << tmpk;
        update_rice(r, x);
        return zigzag_to_signed(x);
    }
}

static void init_nnfilter(uint32_t ch, uint32_t order, uint32_t fracbits)
{
    filter_state[ch].order = order;
    filter_state[ch].fracbits = fracbits;
    filter_state[ch].avg = 0;
    filter_state[ch].pos = order;
    if (order > 0U) {
        memset(&ape_filter[ch], 0, sizeof(ape_filter[ch]));
    }
}

static int32_t apply_nnfilter(uint32_t ch, int32_t data)
{
    ApeFilterState *fs = &filter_state[ch];
    uint32_t order = fs->order;
    ApeFilterSdram *buf;
    int16_t *coeffs;
    int16_t *delay;
    int16_t *adapt;
    size_t pos;
    int32_t dot = 0;
    int32_t res;
    uint32_t i;

    if (order == 0U) {
        return data;
    }

    buf = &ape_filter[ch];
    coeffs = buf->coeffs;
    delay = buf->delay;
    adapt = buf->adaptcoeffs;
    pos = fs->pos;

    for (i = 0U; i < order; i++) {
        dot += (int32_t)delay[pos - order + i] * (int32_t)coeffs[i];
    }

    if (data > 0) {
        for (i = 0U; i < order; i++) {
            coeffs[i] = (int16_t)(coeffs[i] + adapt[pos - order + i]);
        }
    } else if (data < 0) {
        for (i = 0U; i < order; i++) {
            coeffs[i] = (int16_t)(coeffs[i] - adapt[pos - order + i]);
        }
    }

    res = data + ((dot + (1 << (fs->fracbits - 1U))) >> fs->fracbits);
    delay[pos] = clip_i16(res);

    if (stream_version >= 3980U) {
        int32_t absres = (res < 0) ? -res : res;
        int32_t s = sgn_i32(res);

        if (absres > (fs->avg * 3)) {
            adapt[pos] = (int16_t)(s * 32);
        } else if (absres > ((fs->avg * 4) / 3)) {
            adapt[pos] = (int16_t)(s * 16);
        } else if (absres > 0) {
            adapt[pos] = (int16_t)(s * 8);
        } else {
            adapt[pos] = 0;
        }

        fs->avg += (absres - fs->avg) / 16;
        adapt[pos - 1U] = (int16_t)(adapt[pos - 1U] >> 1);
        adapt[pos - 2U] = (int16_t)(adapt[pos - 2U] >> 1);
        adapt[pos - 8U] = (int16_t)(adapt[pos - 8U] >> 1);
    } else {
        adapt[pos] = (int16_t)sgn_i32(res);
    }

    pos++;
    if (pos == (APE_FILTER_HISTORY_SIZE + order)) {
        memmove(&delay[0], &delay[APE_FILTER_HISTORY_SIZE], order * sizeof(int16_t));
        memmove(&adapt[0], &adapt[APE_FILTER_HISTORY_SIZE], order * sizeof(int16_t));
        pos = order;
    }
    fs->pos = pos;
    return res;
}

static void init_predictor(void)
{
    uint32_t ch;
    memset(&pred, 0, sizeof(pred));
    memset(ape_pred_buf, 0, sizeof(ape_pred_buf));
    for (ch = 0U; ch < 2U; ch++) {
        pred.coeffsA[ch][0] = 360;
        pred.coeffsA[ch][1] = 317;
        pred.coeffsA[ch][2] = -109;
        pred.coeffsA[ch][3] = 98;
    }
    pred.pos = 8U;
}

static void compact_predictor_if_needed(void)
{
    uint32_t ch;
    uint32_t arr;

    pred.pos++;
    if (pred.pos < (APE_PRED_HISTORY_SIZE + 8U)) {
        return;
    }

    for (ch = 0U; ch < 2U; ch++) {
        for (arr = 0U; arr < 4U; arr++) {
            memmove(&ape_pred_buf[ch][arr][0],
                    &ape_pred_buf[ch][arr][APE_PRED_HISTORY_SIZE],
                    8U * sizeof(int32_t));
        }
    }
    pred.pos = 8U;
}

static int32_t predictor_decode_mono(int32_t in_a)
{
    size_t p = pred.pos;
    int32_t *delayA = ape_pred_buf[0][0];
    int32_t *adaptA = ape_pred_buf[0][2];
    int32_t *cA = pred.coeffsA[0];
    int32_t predA;
    int32_t currentA;
    int32_t out;

    delayA[p] = pred.lastA[0];
    delayA[p - 1U] = delayA[p] - delayA[p - 1U];

    predA = delayA[p] * cA[0] +
            delayA[p - 1U] * cA[1] +
            delayA[p - 2U] * cA[2] +
            delayA[p - 3U] * cA[3];

    currentA = in_a + (predA >> 10);

    adaptA[p] = sgn_i32(delayA[p]);
    adaptA[p - 1U] = sgn_i32(delayA[p - 1U]);

    if (in_a > 0) {
        cA[0] += adaptA[p];
        cA[1] += adaptA[p - 1U];
        cA[2] += adaptA[p - 2U];
        cA[3] += adaptA[p - 3U];
    } else if (in_a < 0) {
        cA[0] -= adaptA[p];
        cA[1] -= adaptA[p - 1U];
        cA[2] -= adaptA[p - 2U];
        cA[3] -= adaptA[p - 3U];
    }

    pred.lastA[0] = currentA;
    out = currentA + ((pred.filterA[0] * 31) >> 5);
    pred.filterA[0] = out;

    compact_predictor_if_needed();
    return out;
}

static int32_t predictor_step_stereo_ch(uint32_t ch, int32_t in_a, int32_t in_b)
{
    size_t p = pred.pos;
    int32_t *delayA = ape_pred_buf[ch][0];
    int32_t *delayB = ape_pred_buf[ch][1];
    int32_t *adaptA = ape_pred_buf[ch][2];
    int32_t *adaptB = ape_pred_buf[ch][3];
    int32_t *cA = pred.coeffsA[ch];
    int32_t *cB = pred.coeffsB[ch];
    int32_t predA;
    int32_t predB;
    int32_t currentA;
    int32_t out;

    delayA[p] = pred.lastA[ch];
    delayA[p - 1U] = delayA[p] - delayA[p - 1U];

    delayB[p] = in_b - ((pred.filterB[ch] * 31) >> 5);
    pred.filterB[ch] = in_b;
    delayB[p - 1U] = delayB[p] - delayB[p - 1U];

    predA = delayA[p] * cA[0] +
            delayA[p - 1U] * cA[1] +
            delayA[p - 2U] * cA[2] +
            delayA[p - 3U] * cA[3];

    predB = delayB[p] * cB[0] +
            delayB[p - 1U] * cB[1] +
            delayB[p - 2U] * cB[2] +
            delayB[p - 3U] * cB[3] +
            delayB[p - 4U] * cB[4];

    currentA = in_a + ((predA + (predB >> 1)) >> 10);

    adaptA[p] = sgn_i32(delayA[p]);
    adaptA[p - 1U] = sgn_i32(delayA[p - 1U]);
    adaptB[p] = sgn_i32(delayB[p]);
    adaptB[p - 1U] = sgn_i32(delayB[p - 1U]);

    if (in_a > 0) {
        cA[0] += adaptA[p];
        cA[1] += adaptA[p - 1U];
        cA[2] += adaptA[p - 2U];
        cA[3] += adaptA[p - 3U];
        cB[0] += adaptB[p];
        cB[1] += adaptB[p - 1U];
        cB[2] += adaptB[p - 2U];
        cB[3] += adaptB[p - 3U];
        cB[4] += adaptB[p - 4U];
    } else if (in_a < 0) {
        cA[0] -= adaptA[p];
        cA[1] -= adaptA[p - 1U];
        cA[2] -= adaptA[p - 2U];
        cA[3] -= adaptA[p - 3U];
        cB[0] -= adaptB[p];
        cB[1] -= adaptB[p - 1U];
        cB[2] -= adaptB[p - 2U];
        cB[3] -= adaptB[p - 3U];
        cB[4] -= adaptB[p - 4U];
    }

    pred.lastA[ch] = currentA;
    out = currentA + ((pred.filterA[ch] * 31) >> 5);
    pred.filterA[ch] = out;
    return out;
}

static void predictor_decode_stereo(int32_t in_y, int32_t in_x, int32_t *out_y, int32_t *out_x)
{
    int32_t prev_x = pred.filterA[1];
    int32_t y = predictor_step_stereo_ch(0U, in_y, prev_x);
    int32_t x = predictor_step_stereo_ch(1U, in_x, y);
    compact_predictor_if_needed();
    *out_y = y;
    *out_x = x;
}

static bool frame_is_silent(void)
{
    if (stream_channels == 1U) {
        return (frame_flags & APE_FRAME_MONO_SILENCE) != 0U;
    }
    return (frame_flags & APE_FRAME_STEREO_SILENCE) == APE_FRAME_STEREO_SILENCE;
}

static void start_frame_decoding(void)
{
    uint32_t crc = rc_read_u32();
    uint32_t order = 0U;

    if ((crc & 0x80000000U) != 0U) {
        frame_flags = rc_read_u32();
    } else {
        frame_flags = 0U;
    }

    rice[0].k = 10U;
    rice[0].ksum = (1U << 10U) * 16U;
    rice[1].k = 10U;
    rice[1].ksum = (1U << 10U) * 16U;

    if (stream_compression == APE_COMP_NORMAL) {
        order = 16U;
    } else if (stream_compression == APE_COMP_HIGH) {
        order = 64U;
    }
    init_nnfilter(0U, order, 11U);
    init_nnfilter(1U, order, 11U);
    init_predictor();

    if (!frame_is_silent()) {
        range_start_decoding();
    }
    frame_started = true;
}

static void decode_one_sample(int16_t *out_l, int16_t *out_r)
{
    if (stream_channels == 1U) {
        int32_t s = 0;
        int16_t s16;

        if (!frame_is_silent()) {
            int32_t v = decode_entropy(&rice[0]);
            v = apply_nnfilter(0U, v);
            s = predictor_decode_mono(v);
        }
        s16 = scale_to_i16(s, stream_bps);
        *out_l = s16;
        *out_r = s16;
        return;
    }

    if (frame_is_silent()) {
        *out_l = 0;
        *out_r = 0;
        return;
    }

    if ((frame_flags & APE_FRAME_PSEUDO_STEREO) != 0U) {
        int32_t v = decode_entropy(&rice[0]);
        int32_t s;
        int16_t s16;

        v = apply_nnfilter(0U, v);
        s = predictor_decode_mono(v);
        s16 = scale_to_i16(s, stream_bps);
        *out_l = s16;
        *out_r = s16;
        return;
    }

    {
        int32_t ny = decode_entropy(&rice[0]);
        int32_t nx = decode_entropy(&rice[1]);
        int32_t y;
        int32_t x;
        int32_t r;
        int32_t l;

        ny = apply_nnfilter(0U, ny);
        nx = apply_nnfilter(1U, nx);
        predictor_decode_stereo(ny, nx, &y, &x);
        r = x - (y / 2);
        l = r + y;
        *out_l = scale_to_i16(l, stream_bps);
        *out_r = scale_to_i16(r, stream_bps);
    }
}

static AudioDecoderResult apply_config_packet(const uint8_t *cfg)
{
    uint16_t ver = read_le16(&cfg[4]);
    uint16_t comp = read_le16(&cfg[6]);
    uint16_t ch = read_le16(&cfg[8]);
    uint16_t bps = read_le16(&cfg[10]);
    uint32_t rate = read_le32(&cfg[12]);
    uint32_t br = read_le32(&cfg[16]);

    if (ver < APE_MIN_VERSION || !valid_compression(comp) ||
        (ch != 1U && ch != 2U) ||
        (bps != 8U && bps != 16U && bps != 24U) ||
        !valid_rate(rate)) {
        return fail(AUDIO_DEC_UNSUPPORTED, APE_ERR_UNSUPPORTED);
    }

    stream_version = ver;
    stream_compression = comp;
    stream_channels = ch;
    stream_bps = bps;
    stream_sample_rate = rate;
    stream_bitrate = br;
    configured = true;
    return AUDIO_DEC_OK;
}

static void compact_in_buf(void)
{
    /* Preserve 4-byte word alignment so idx ^ 3U stays valid. */
    size_t drop = in_pos & ~(size_t)3U;
    if (drop > 0U) {
        size_t rem = (in_len > drop) ? (in_len - drop) : 0U;
        if (rem > 0U) {
            memmove(ape_in_buf, &ape_in_buf[drop], rem);
        }
        in_len = rem;
        in_pos -= drop;
    }
}

static size_t available_logical_bytes(void)
{
    size_t usable = (frame_bytes_unread == 0U) ? in_len : (in_len & ~(size_t)3U);
    return (usable > in_pos) ? (usable - in_pos) : 0U;
}

AudioDecoderResult ape_reset(void)
{
    state = APE_STATE_HDR;
    configured = false;
    stream_version = 0U;
    stream_compression = 0U;
    stream_channels = 0U;
    stream_bps = 16U;
    stream_sample_rate = 0U;
    stream_bitrate = 0U;
    hdr_used = 0U;
    frame_samples_left = 0U;
    frame_bytes_unread = 0U;
    frame_flags = 0U;
    frame_started = false;
    in_len = 0U;
    in_pos = 0U;
    pcm_count = 0U;
    last_error = 0;
    return AUDIO_DEC_OK;
}

AudioDecoderResult ape_decode(uint8_t **input,
                              size_t *bytes_left,
                              int16_t *pcm,
                              size_t pcm_capacity_samples,
                              AudioPcmInfo *info)
{
    const uint8_t *in_src;
    size_t input_size;
    size_t pos = 0U;

    if (input == NULL || bytes_left == NULL || pcm == NULL || info == NULL ||
        (*input == NULL && *bytes_left > 0U) ||
        pcm_capacity_samples < (PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS)) {
        return fail(AUDIO_DEC_BAD_ARGUMENT, APE_ERR_BAD_ARG);
    }

    if (pcm_count >= PLAYER_PCM_FRAMES) {
        memcpy(pcm, ape_pcm_buf, PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS * sizeof(int16_t));
        pcm_count = 0U;
        fill_info(info, PLAYER_PCM_FRAMES);
        return AUDIO_DEC_FRAME_READY;
    }

    in_src = *input;
    input_size = *bytes_left;

    for (;;) {
        if (state == APE_STATE_HDR) {
            size_t need = 4U - hdr_used;
            size_t take = input_size - pos;
            if (take == 0U) {
                break;
            }
            if (take > need) {
                take = need;
            }
            memcpy(&hdr_buf[hdr_used], &in_src[pos], take);
            hdr_used += take;
            pos += take;
            if (hdr_used < 4U) {
                break;
            }
            if (memcmp(hdr_buf, APE_CONFIG_MAGIC, 4U) == 0) {
                state = APE_STATE_CONFIG_BODY;
            } else if (memcmp(hdr_buf, APE_FRAME_MAGIC, 4U) == 0) {
                state = APE_STATE_FRAME_HDR;
            } else {
                *input += pos;
                *bytes_left -= pos;
                return fail(AUDIO_DEC_CORRUPT, APE_ERR_CORRUPT);
            }
            continue;
        }

        if (state == APE_STATE_CONFIG_BODY) {
            size_t need = APE_CONFIG_PKT_SIZE - hdr_used;
            size_t take = input_size - pos;
            AudioDecoderResult res;

            if (take == 0U) {
                break;
            }
            if (take > need) {
                take = need;
            }
            memcpy(&hdr_buf[hdr_used], &in_src[pos], take);
            hdr_used += take;
            pos += take;
            if (hdr_used < APE_CONFIG_PKT_SIZE) {
                break;
            }
            hdr_used = 0U;
            state = APE_STATE_HDR;
            res = apply_config_packet(hdr_buf);
            if (res != AUDIO_DEC_OK) {
                *input += pos;
                *bytes_left -= pos;
                return res;
            }
            continue;
        }

        if (state == APE_STATE_FRAME_HDR) {
            size_t need = APE_FRAME_HDR_SIZE - hdr_used;
            size_t take = input_size - pos;
            uint32_t blocks;
            uint32_t aligned_bytes;
            uint32_t skip;

            if (take == 0U) {
                break;
            }
            if (take > need) {
                take = need;
            }
            memcpy(&hdr_buf[hdr_used], &in_src[pos], take);
            hdr_used += take;
            pos += take;
            if (hdr_used < APE_FRAME_HDR_SIZE) {
                break;
            }
            hdr_used = 0U;

            if (!configured) {
                *input += pos;
                *bytes_left -= pos;
                return fail(AUDIO_DEC_CORRUPT, APE_ERR_CORRUPT);
            }

            blocks = read_le32(&hdr_buf[4]);
            aligned_bytes = read_le32(&hdr_buf[8]);
            skip = read_le32(&hdr_buf[12]);

            if (blocks == 0U || aligned_bytes < 4U ||
                (aligned_bytes & 3U) != 0U || skip >= 4U) {
                *input += pos;
                *bytes_left -= pos;
                return fail(AUDIO_DEC_CORRUPT, APE_ERR_CORRUPT);
            }

            frame_samples_left = blocks;
            frame_bytes_unread = aligned_bytes;
            frame_flags = 0U;
            frame_started = false;
            in_len = 0U;
            in_pos = (size_t)skip;
            state = APE_STATE_FRAME_DATA;
            continue;
        }

        if (state == APE_STATE_FRAME_DATA) {
            size_t avail;

            if (frame_bytes_unread > 0U && pos < input_size) {
                size_t space;
                size_t take;

                if (in_len >= (APE_IN_BUF_CAPACITY / 2U) ||
                    available_logical_bytes() < APE_MIN_STREAM_MARGIN) {
                    compact_in_buf();
                }
                space = APE_IN_BUF_CAPACITY - in_len;
                take = input_size - pos;
                if (take > frame_bytes_unread) {
                    take = frame_bytes_unread;
                }
                if (take > space) {
                    take = space;
                }
                if (take > 0U) {
                    memcpy(&ape_in_buf[in_len], &in_src[pos], take);
                    in_len += take;
                    pos += take;
                    frame_bytes_unread -= (uint32_t)take;
                }
            }

            avail = available_logical_bytes();
            if (!frame_started) {
                if (frame_bytes_unread > 0U && avail < APE_MIN_STREAM_MARGIN) {
                    break;
                }
                start_frame_decoding();
            }

            while (frame_samples_left > 0U && pcm_count < PLAYER_PCM_FRAMES) {
                int16_t l;
                int16_t r;

                if (!frame_is_silent() &&
                    frame_bytes_unread > 0U &&
                    available_logical_bytes() < APE_MIN_STREAM_MARGIN) {
                    break;
                }

                decode_one_sample(&l, &r);
                ape_pcm_buf[pcm_count * PLAYER_PCM_CHANNELS] = l;
                ape_pcm_buf[pcm_count * PLAYER_PCM_CHANNELS + 1U] = r;
                pcm_count++;
                frame_samples_left--;
            }

            if (frame_samples_left == 0U) {
                in_len = 0U;
                in_pos = 0U;
                state = (frame_bytes_unread > 0U) ? APE_STATE_FRAME_DRAIN : APE_STATE_HDR;
            }

            if (pcm_count >= PLAYER_PCM_FRAMES) {
                memcpy(pcm, ape_pcm_buf,
                       PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS * sizeof(int16_t));
                pcm_count = 0U;
                fill_info(info, PLAYER_PCM_FRAMES);
                *input += pos;
                *bytes_left -= pos;
                return AUDIO_DEC_FRAME_READY;
            }

            if (state == APE_STATE_FRAME_DATA) {
                if (pos < input_size && frame_bytes_unread > 0U) {
                    continue;
                }
                break;
            }
            continue;
        }

        if (state == APE_STATE_FRAME_DRAIN) {
            size_t take = input_size - pos;
            if (take == 0U) {
                break;
            }
            if (take > frame_bytes_unread) {
                take = frame_bytes_unread;
            }
            pos += take;
            frame_bytes_unread -= (uint32_t)take;
            if (frame_bytes_unread == 0U) {
                state = APE_STATE_HDR;
            }
            continue;
        }
    }

    *input += pos;
    *bytes_left -= pos;
    return AUDIO_DEC_NEED_INPUT;
}

AudioDecoderResult ape_finish(int16_t *pcm,
                              size_t pcm_capacity_samples,
                              AudioPcmInfo *info)
{
    if (pcm == NULL || info == NULL ||
        pcm_capacity_samples < (PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS)) {
        return fail(AUDIO_DEC_BAD_ARGUMENT, APE_ERR_BAD_ARG);
    }

    if (pcm_count > 0U) {
        size_t frames = pcm_count;
        memset(pcm, 0, PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS * sizeof(int16_t));
        memcpy(pcm, ape_pcm_buf, frames * PLAYER_PCM_CHANNELS * sizeof(int16_t));
        pcm_count = 0U;
        fill_info(info, (uint16_t)frames);
        return AUDIO_DEC_FRAME_READY;
    }

    if (state != APE_STATE_HDR || hdr_used > 0U || frame_samples_left > 0U) {
        return fail(AUDIO_DEC_TRUNCATED, APE_ERR_TRUNCATED);
    }

    return AUDIO_DEC_END;
}

int ape_last_error(void)
{
    return last_error;
}
