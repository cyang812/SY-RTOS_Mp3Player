#include "spectrum.h"
#include <stdbool.h>
#include <string.h>

#define GOERTZEL_N       256U
#define GOERTZEL_BANDS   10U
#define HF_MAX_FRAMES    512U

/* 16-tap symmetric anti-aliasing lowpass FIR (cutoff ~0.112 * fs, sum = 256). */
static const int16_t decimate_lpf_taps[16] = {
    -1, -1, -2, 0, 9, 25, 43, 55,
    55, 43, 25, 9, 0, -2, -1, -1
};

/* First half of symmetric N=256 Q15 Hann window: 0.5 * (1 - cos(2*pi*n/255)) * 32767. */
static const uint16_t hann_half_q15[128] = {
        0U,     5U,    20U,    45U,    80U,   124U,   179U,   243U,
      317U,   401U,   495U,   598U,   711U,   833U,   965U,  1106U,
     1257U,  1416U,  1585U,  1763U,  1949U,  2145U,  2349U,  2561U,
     2782U,  3011U,  3249U,  3494U,  3747U,  4008U,  4276U,  4552U,
     4834U,  5124U,  5421U,  5724U,  6034U,  6350U,  6672U,  7000U,
     7334U,  7673U,  8018U,  8367U,  8722U,  9081U,  9444U,  9812U,
    10184U, 10559U, 10938U, 11321U, 11706U, 12094U, 12485U, 12879U,
    13274U, 13671U, 14070U, 14470U, 14872U, 15274U, 15677U, 16081U,
    16484U, 16888U, 17291U, 17694U, 18096U, 18497U, 18897U, 19295U,
    19691U, 20085U, 20477U, 20867U, 21254U, 21638U, 22019U, 22396U,
    22770U, 23139U, 23505U, 23866U, 24223U, 24575U, 24922U, 25264U,
    25601U, 25932U, 26257U, 26576U, 26889U, 27195U, 27495U, 27789U,
    28075U, 28354U, 28626U, 28891U, 29148U, 29397U, 29638U, 29871U,
    30096U, 30313U, 30521U, 30721U, 30912U, 31094U, 31267U, 31432U,
    31587U, 31732U, 31869U, 31996U, 32114U, 32222U, 32320U, 32409U,
    32488U, 32557U, 32617U, 32666U, 32706U, 32736U, 32756U, 32766U
};

/* Q14 Goertzel coefficients 2 * cos(2 * pi * f_b / (fs / 4)) * 16384 for bands 0..9. */
static const int32_t goertzel_coeffs_32k[GOERTZEL_BANDS] = {
    32728, 32667, 32510, 32138, 31164, 28838, 23170, 10126, -12540, -30274
};
static const int32_t goertzel_coeffs_44k1[GOERTZEL_BANDS] = {
    32747, 32715, 32632, 32436, 31920, 30679, 27589, 20063, 4768, -24021
};
static const int32_t goertzel_coeffs_48k[GOERTZEL_BANDS] = {
    32750, 32723, 32653, 32488, 32052, 31001, 28378, 21926, 8481, -23170
};

/* Q8 fractional log2(1 + m / 16) lookup table for 4-bit mantissa m = 0..15. */
static const uint8_t log2_frac_q8[16] = {
    0U, 23U, 44U, 63U, 82U, 100U, 117U, 133U,
    149U, 164U, 179U, 193U, 207U, 220U, 232U, 245U
};

static uint32_t abs_i32(int32_t v)
{
    return v < 0 ? (uint32_t)(-(int64_t)v) : (uint32_t)v;
}

static uint8_t level_to_percent(uint32_t level)
{
    uint32_t msb = 7U;
    uint32_t tmp;
    uint32_t mant;
    uint32_t oct_q8;
    uint32_t pct;

    if (level < 128U) {
        return 0U;
    }
    if (level >= 32000U) {
        return 100U;
    }
    tmp = level >> 8;
    while (tmp != 0U) {
        msb++;
        tmp >>= 1;
    }
    mant = (level >> (msb - 4U)) & 0x0FU;
    oct_q8 = ((msb - 7U) << 8) + (uint32_t)log2_frac_q8[mant];
    pct = (oct_q8 * 100U + 1024U) >> 11;
    return pct > 100U ? 100U : (uint8_t)pct;
}

static uint32_t isqrt_u64(uint64_t x)
{
    uint64_t op = x;
    uint64_t res = 0ULL;
    uint64_t one = 1ULL << 62;

    while (one > op) {
        one >>= 2;
    }
    while (one != 0ULL) {
        if (op >= res + one) {
            op -= res + one;
            res = (res >> 1) + one;
        } else {
            res >>= 1;
        }
        one >>= 2;
    }
    return res > UINT32_MAX ? UINT32_MAX : (uint32_t)res;
}

static int32_t mono_sample_clamped(const int16_t *stereo, size_t frames, ptrdiff_t idx)
{
    size_t clamped;
    if (idx <= 0) {
        clamped = 0U;
    } else if ((size_t)idx >= frames) {
        clamped = frames - 1U;
    } else {
        clamped = (size_t)idx;
    }
    return ((int32_t)stereo[clamped * 2U + 0U] + (int32_t)stereo[clamped * 2U + 1U]) >> 1;
}

static uint16_t hann_weight_256(size_t index)
{
    size_t sym = index < 128U ? index : (255U - index);
    return hann_half_q15[sym];
}

void spectrum_reset(SpectrumSnapshot *out)
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof *out);
}

void spectrum_analyze_block(const int16_t *interleaved_stereo, size_t frames,
                            uint32_t sample_rate, SpectrumSnapshot *out)
{
    const int32_t *coeffs;
    int16_t decim[GOERTZEL_N];
    uint32_t peak_l = 0U;
    uint32_t peak_r = 0U;
    uint32_t next_seq;
    size_t n_dec;
    size_t hf_frames;
    int32_t dc_sum = 0;
    int32_t dc;
    size_t i;
    size_t b;

    if (out == NULL) {
        return;
    }
    if (sample_rate == 32000U) {
        coeffs = goertzel_coeffs_32k;
    } else if (sample_rate == 44100U) {
        coeffs = goertzel_coeffs_44k1;
    } else if (sample_rate == 48000U) {
        coeffs = goertzel_coeffs_48k;
    } else {
        coeffs = NULL;
    }
    if (interleaved_stereo == NULL || frames == 0U || coeffs == NULL) {
        memset(out->bands, 0, sizeof out->bands);
        memset(out->wave, 0, sizeof out->wave);
        out->vu_left = 0U;
        out->vu_right = 0U;
        return;
    }

    next_seq = out->sequence + 1U;
    for (i = 0U; i < frames; ++i) {
        uint32_t al = abs_i32((int32_t)interleaved_stereo[i * 2U + 0U]);
        uint32_t ar = abs_i32((int32_t)interleaved_stereo[i * 2U + 1U]);
        if (al > peak_l) {
            peak_l = al;
        }
        if (ar > peak_r) {
            peak_r = ar;
        }
    }
    out->vu_left = level_to_percent(peak_l);
    out->vu_right = level_to_percent(peak_r);

    if (peak_l < 128U && peak_r < 128U) {
        memset(out->bands, 0, sizeof out->bands);
        memset(out->wave, 0, sizeof out->wave);
        out->sequence = next_seq;
        return;
    }

    {
        size_t stride = frames / SPECTRUM_WAVE_SAMPLES;
        for (i = 0U; i < SPECTRUM_WAVE_SAMPLES; ++i) {
            size_t idx = stride != 0U ? (i * stride)
                                      : ((i * frames) / SPECTRUM_WAVE_SAMPLES);
            int32_t mono = ((int32_t)interleaved_stereo[idx * 2U + 0U] +
                            (int32_t)interleaved_stereo[idx * 2U + 1U]) >> 1;
            int32_t scaled = (mono * 100) / 32768;
            if (scaled > 100) {
                scaled = 100;
            } else if (scaled < -100) {
                scaled = -100;
            }
            out->wave[i] = (int8_t)scaled;
        }
    }

    n_dec = frames / 4U;
    if (n_dec > GOERTZEL_N) {
        n_dec = GOERTZEL_N;
    }
    if (n_dec >= 4U) {
        for (i = 0U; i < n_dec; ++i) {
            ptrdiff_t center = (ptrdiff_t)(i * 4U);
            int32_t acc = 0;
            size_t t;
            int32_t filtered;
            for (t = 0U; t < 16U; ++t) {
                acc += mono_sample_clamped(interleaved_stereo, frames,
                                           center + (ptrdiff_t)t - 7) *
                       (int32_t)decimate_lpf_taps[t];
            }
            filtered = acc >> 8;
            if (filtered > 32767) {
                filtered = 32767;
            } else if (filtered < -32768) {
                filtered = -32768;
            }
            decim[i] = (int16_t)filtered;
            dc_sum += filtered;
        }
        dc = dc_sum / (int32_t)n_dec;
        for (i = 0U; i < n_dec; ++i) {
            size_t win_idx = n_dec == GOERTZEL_N ? i : ((i * 255U) / (n_dec - 1U));
            int32_t centered = (int32_t)decim[i] - dc;
            decim[i] = (int16_t)((centered * (int32_t)hann_weight_256(win_idx)) >> 18);
        }
        for (i = n_dec; i < GOERTZEL_N; ++i) {
            decim[i] = 0;
        }

        for (b = 0U; b < GOERTZEL_BANDS; ++b) {
            int32_t coeff = coeffs[b];
            int32_t s1 = 0;
            int32_t s2 = 0;
            int64_t power;
            uint32_t mag;

            for (i = 0U; i < GOERTZEL_N; ++i) {
                int32_t s0 = (int32_t)decim[i] +
                             (int32_t)(((int64_t)coeff * (int64_t)s1) >> 14) - s2;
                s2 = s1;
                s1 = s0;
            }
            power = (int64_t)s1 * (int64_t)s1 + (int64_t)s2 * (int64_t)s2 -
                    ((((int64_t)coeff * (int64_t)s1) >> 14) * (int64_t)s2);
            mag = power > 0 ? (isqrt_u64((uint64_t)power) >> 3) : 0U;
            if (n_dec < GOERTZEL_N) {
                mag = (uint32_t)(((uint64_t)mag * (uint64_t)GOERTZEL_N) / (uint64_t)n_dec);
            }
            out->bands[b] = level_to_percent(mag);
        }
    } else {
        memset(out->bands, 0, GOERTZEL_BANDS);
    }

    hf_frames = frames < HF_MAX_FRAMES ? frames : HF_MAX_FRAMES;
    if (hf_frames >= 7U) {
        int32_t m1 = mono_sample_clamped(interleaved_stereo, frames, 1);
        int32_t m2 = mono_sample_clamped(interleaved_stereo, frames, 0);
        int32_t d2_1 = 0;
        int32_t d2_2 = 0;
        int32_t d2_3 = 0;
        int32_t d2_4 = 0;
        uint64_t acc10 = 0ULL;
        uint64_t acc11 = 0ULL;
        uint32_t count = 0U;
        uint32_t mag10;
        uint32_t mag11;

        for (i = 2U; i < hf_frames; ++i) {
            int32_t m0 = ((int32_t)interleaved_stereo[i * 2U + 0U] +
                          (int32_t)interleaved_stereo[i * 2U + 1U]) >> 1;
            int32_t d2_0 = m0 - 2 * m1 + m2;
            m2 = m1;
            m1 = m0;

            if (i >= 6U) {
                int32_t b10 = (d2_0 + 2 * d2_1 + 3 * d2_2 + 2 * d2_3 + d2_4) >> 2;
                int32_t b11 = ((d2_0 - 2 * d2_1 + d2_2) * 3) >> 3;
                acc10 += (uint64_t)abs_i32(b10);
                acc11 += (uint64_t)abs_i32(b11);
                count++;
            }
            d2_4 = d2_3;
            d2_3 = d2_2;
            d2_2 = d2_1;
            d2_1 = d2_0;
        }
        mag10 = (uint32_t)(((acc10 / (uint64_t)count) * 201ULL) >> 7);
        mag11 = (uint32_t)(((acc11 / (uint64_t)count) * 201ULL) >> 7);
        out->bands[10] = level_to_percent(mag10);
        out->bands[11] = level_to_percent(mag11);
    } else {
        out->bands[10] = 0U;
        out->bands[11] = 0U;
    }

    out->sequence = next_seq;
}
