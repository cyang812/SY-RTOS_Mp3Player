#include "ui_vis_eq.h"
#include <stddef.h>

/* Q10 sine and cosine tables for 0..50 degrees: round(1024 * sin/cos(deg)). */
static const uint16_t vu_sin_q10[51] = {
      0U,  18U,  36U,  54U,  71U,  89U, 107U, 125U, 143U, 160U,
    178U, 195U, 213U, 230U, 248U, 265U, 282U, 299U, 316U, 333U,
    350U, 367U, 384U, 400U, 416U, 433U, 449U, 465U, 481U, 496U,
    512U, 527U, 543U, 558U, 573U, 587U, 602U, 616U, 630U, 644U,
    658U, 672U, 685U, 698U, 711U, 724U, 737U, 749U, 761U, 773U,
    784U
};

static const uint16_t vu_cos_q10[51] = {
    1024U, 1024U, 1023U, 1023U, 1022U, 1020U, 1018U, 1016U, 1014U, 1011U,
    1008U, 1005U, 1002U,  998U,  994U,  989U,  984U,  979U,  974U,  968U,
     962U,  956U,  949U,  943U,  935U,  928U,  920U,  912U,  904U,  896U,
     887U,  878U,  868U,  859U,  849U,  839U,  828U,  818U,  807U,  796U,
     784U,  773U,  761U,  749U,  737U,  724U,  711U,  698U,  685U,  672U,
     658U
};

/* Cubic Hermite basis weights * 64 at t = 1/4, 1/2, 3/4. */
static const int32_t hermite_h00[3] = {54, 32, 10};
static const int32_t hermite_h10[3] = { 9,  8,  3};
static const int32_t hermite_h01[3] = {10, 32, 54};
static const int32_t hermite_h11[3] = {-3, -8, -9};

static int32_t clamp_i32(int32_t v, int32_t lo, int32_t hi)
{
    if (v < lo) {
        return lo;
    }
    if (v > hi) {
        return hi;
    }
    return v;
}

static int32_t div_round_i64(int64_t num, int64_t den)
{
    int64_t num2 = num * 2;
    int64_t den2 = den * 2;
    if (num2 >= 0) {
        return (int32_t)((num2 + den) / den2);
    }
    return (int32_t)((num2 - den) / den2);
}

void ui_vis_map_waveform(const int8_t wave[SPECTRUM_WAVE_SAMPLES],
                         int32_t x0, int32_t y_mid, int32_t width, int32_t half_amp,
                         lv_point_precise_t out_pts[SPECTRUM_WAVE_SAMPLES])
{
    int32_t w = width > 0 ? width : 0;
    int32_t amp = half_amp > 0 ? half_amp : 0;
    int32_t y_min = y_mid - amp;
    int32_t y_max = y_mid + amp;
    size_t i;

    if (out_pts == NULL) {
        return;
    }

    for (i = 0U; i < SPECTRUM_WAVE_SAMPLES; ++i) {
        int32_t sample = wave != NULL ? clamp_i32((int32_t)wave[i], -100, 100) : 0;
        int32_t dx = div_round_i64((int64_t)i * (int64_t)w,
                                   (int64_t)(SPECTRUM_WAVE_SAMPLES - 1U));
        int32_t dy = div_round_i64((int64_t)sample * (int64_t)amp, 100);
        out_pts[i].x = x0 + dx;
        out_pts[i].y = clamp_i32(y_mid - dy, y_min, y_max);
    }
}

uint8_t ui_vu_ballistic_step(uint8_t current_level, uint8_t target_level)
{
    uint32_t cur = current_level > 100U ? 100U : (uint32_t)current_level;
    uint32_t tgt = target_level > 100U ? 100U : (uint32_t)target_level;

    if (tgt == cur) {
        return (uint8_t)cur;
    }
    if (tgt > cur) {
        uint32_t delta = tgt - cur;
        uint32_t step = (delta * 45U) / 100U;
        if (step < 1U) {
            step = 1U;
        }
        if (step > delta) {
            step = delta;
        }
        return (uint8_t)(cur + step);
    }
    {
        uint32_t delta = cur - tgt;
        uint32_t step = (delta * 18U) / 100U;
        if (step < 2U) {
            step = 2U;
        }
        if (step > delta) {
            step = delta;
        }
        return (uint8_t)(cur - step);
    }
}

void ui_vu_needle_endpoint(int32_t pivot_x, int32_t pivot_y, int32_t radius_px,
                           uint8_t level_0_100, int32_t *tip_x, int32_t *tip_y)
{
    uint32_t level = level_0_100 > 100U ? 100U : (uint32_t)level_0_100;
    int32_t r = radius_px > 0 ? radius_px : 0;
    int32_t deg = (int32_t)level - 50;
    uint32_t abs_deg = (uint32_t)(deg < 0 ? -deg : deg);
    int32_t s = deg < 0 ? -(int32_t)vu_sin_q10[abs_deg] : (int32_t)vu_sin_q10[abs_deg];
    int32_t c = (int32_t)vu_cos_q10[abs_deg];
    int32_t dx = div_round_i64((int64_t)r * (int64_t)s, 1024);
    int32_t dy = div_round_i64((int64_t)r * (int64_t)c, 1024);

    if (tip_x != NULL) {
        *tip_x = pivot_x + dx;
    }
    if (tip_y != NULL) {
        *tip_y = pivot_y - dy;
    }
}

void ui_eq_build_curve_points(const int8_t bands_db[AUDIO_EQ_BANDS],
                              int32_t x0, int32_t y_mid, int32_t width, int32_t half_h,
                              lv_point_precise_t out_pts[17])
{
    int32_t w = width > 0 ? width : 0;
    int32_t hh = half_h > 0 ? half_h : 0;
    int32_t y_min = y_mid - hh;
    int32_t y_max = y_mid + hh;
    int32_t node_y[AUDIO_EQ_BANDS];
    int32_t d[AUDIO_EQ_BANDS - 1U];
    int32_t m[AUDIO_EQ_BANDS];
    size_t k;
    size_t span;

    if (out_pts == NULL) {
        return;
    }

    for (k = 0U; k < AUDIO_EQ_BANDS; ++k) {
        int32_t db = bands_db != NULL
            ? clamp_i32((int32_t)bands_db[k], AUDIO_EQ_MIN_DB, AUDIO_EQ_MAX_DB)
            : 0;
        int32_t dy = div_round_i64((int64_t)db * (int64_t)hh, (int64_t)AUDIO_EQ_MAX_DB);
        node_y[k] = clamp_i32(y_mid - dy, y_min, y_max);
    }

    /* Monotone cubic Hermite tangents prevent overshoot and keep every span monotonic. */
    for (k = 0U; k < AUDIO_EQ_BANDS - 1U; ++k) {
        d[k] = node_y[k + 1U] - node_y[k];
    }
    m[0] = d[0] / 2;
    m[AUDIO_EQ_BANDS - 1U] = d[AUDIO_EQ_BANDS - 2U] / 2;
    for (k = 1U; k < AUDIO_EQ_BANDS - 1U; ++k) {
        int32_t d_prev = d[k - 1U];
        int32_t d_next = d[k];
        if ((d_prev > 0 && d_next > 0) || (d_prev < 0 && d_next < 0)) {
            int32_t avg = (d_prev + d_next) / 2;
            int32_t abs_prev = d_prev >= 0 ? d_prev : -d_prev;
            int32_t abs_next = d_next >= 0 ? d_next : -d_next;
            int32_t limit = (abs_prev < abs_next ? abs_prev : abs_next) * 2;
            m[k] = clamp_i32(avg, -limit, limit);
        } else {
            m[k] = 0;
        }
    }

    for (span = 0U; span < AUDIO_EQ_BANDS - 1U; ++span) {
        size_t base = span * 4U;
        int32_t y0 = node_y[span];
        int32_t y1 = node_y[span + 1U];
        int32_t m0 = m[span];
        int32_t m1 = m[span + 1U];
        int32_t lo = y0 < y1 ? y0 : y1;
        int32_t hi = y0 > y1 ? y0 : y1;
        size_t sub;

        out_pts[base].x = x0 + div_round_i64((int64_t)base * (int64_t)w, 16);
        out_pts[base].y = y0;

        for (sub = 0U; sub < 3U; ++sub) {
            size_t idx = base + sub + 1U;
            int64_t num = (int64_t)hermite_h00[sub] * (int64_t)y0 +
                          (int64_t)hermite_h10[sub] * (int64_t)m0 +
                          (int64_t)hermite_h01[sub] * (int64_t)y1 +
                          (int64_t)hermite_h11[sub] * (int64_t)m1;
            int32_t y = div_round_i64(num, 64);
            y = clamp_i32(y, lo, hi);
            out_pts[idx].x = x0 + div_round_i64((int64_t)idx * (int64_t)w, 16);
            out_pts[idx].y = clamp_i32(y, y_min, y_max);
        }
    }

    out_pts[16].x = x0 + w;
    out_pts[16].y = node_y[AUDIO_EQ_BANDS - 1U];
}

int8_t ui_eq_y_to_db(int32_t y, int32_t y_mid, int32_t half_h)
{
    int64_t dy;
    int64_t hh;
    int32_t step_idx;

    if (half_h <= 0) {
        return 0;
    }
    hh = (int64_t)half_h;
    dy = (int64_t)y_mid - (int64_t)y;
    if (dy > hh) {
        dy = hh;
    } else if (dy < -hh) {
        dy = -hh;
    }
    /* Map [-half_h, +half_h] to [-4, +4] rounded to nearest 3 dB step. */
    step_idx = div_round_i64(dy * 4, hh);
    step_idx = clamp_i32(step_idx, -4, 4);
    return (int8_t)(step_idx * 3);
}
