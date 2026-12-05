#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "audio_eq.h"
#include "board.h"
#include "lvgl.h"
#include "player_ui.h"
#include "spectrum.h"
#include "ui_artwork.h"
#include "ui_vis_eq.h"

BOARD_NORETURN void player_ui_assert_at(const char *file, uint32_t line)
{
    fprintf(stderr, "LVGL ASSERT FAILED at %s:%u\n", file != NULL ? file : "?", (unsigned)line);
    abort();
}

static void test_waveform_mapping(void)
{
    int8_t wave[SPECTRUM_WAVE_SAMPLES];
    lv_point_precise_t pts[SPECTRUM_WAVE_SAMPLES];
    size_t i;

    memset(wave, 0, sizeof wave);
    wave[0] = 0;
    wave[16] = 100;
    wave[48] = -100;
    wave[32] = 50;
    wave[63] = -50;

    ui_vis_map_waveform(wave, 20, 100, 315, 40, pts);
    assert(pts[0].x == 20 && pts[0].y == 100);
    assert(pts[16].y == 60);
    assert(pts[48].y == 140);
    assert(pts[32].y == 80);
    assert(pts[63].x == 335 && pts[63].y == 120);
    for (i = 1U; i < SPECTRUM_WAVE_SAMPLES; ++i) {
        assert(pts[i].x >= pts[i - 1U].x);
        assert(pts[i].y >= 60 && pts[i].y <= 140);
    }

    /* Out-of-range wave values clamp cleanly; NULL wave produces flat center line. */
    wave[1] = 127;
    wave[2] = -128;
    ui_vis_map_waveform(wave, 10, 80, 126, 30, pts);
    assert(pts[1].y == 50);
    assert(pts[2].y == 110);

    ui_vis_map_waveform(NULL, 10, 80, 126, 30, pts);
    assert(pts[0].x == 10 && pts[0].y == 80);
    assert(pts[63].x == 136 && pts[63].y == 80);
    ui_vis_map_waveform(wave, 10, 80, 126, 30, NULL);
}

static void test_vu_ballistics(void)
{
    uint8_t up_step;
    uint8_t down_step;
    uint8_t level;
    uint32_t steps;

    up_step = ui_vu_ballistic_step(0U, 100U);
    down_step = (uint8_t)(100U - ui_vu_ballistic_step(100U, 0U));
    assert(up_step > down_step);
    assert(up_step >= 40U && up_step <= 50U);
    assert(down_step >= 15U && down_step <= 22U);

    /* Converges cleanly to 100 from 0 without stalling. */
    level = 0U;
    for (steps = 0U; steps < 64U && level < 100U; ++steps) {
        uint8_t next = ui_vu_ballistic_step(level, 100U);
        assert(next > level && next <= 100U);
        level = next;
    }
    assert(level == 100U);
    assert(ui_vu_ballistic_step(100U, 100U) == 100U);

    /* Converges cleanly to 0 from 100 without underflow or stalling. */
    for (steps = 0U; steps < 64U && level > 0U; ++steps) {
        uint8_t next = ui_vu_ballistic_step(level, 0U);
        assert(next < level);
        level = next;
    }
    assert(level == 0U);
    assert(ui_vu_ballistic_step(0U, 0U) == 0U);

    /* Small odd deltas settle exactly without overshoot. */
    assert(ui_vu_ballistic_step(1U, 0U) == 0U);
    assert(ui_vu_ballistic_step(99U, 100U) == 100U);
    assert(ui_vu_ballistic_step(51U, 50U) == 50U);
    assert(ui_vu_ballistic_step(120U, 120U) == 100U);
}

static void test_vu_needle_endpoint(void)
{
    const int32_t px = 200;
    const int32_t py = 180;
    const int32_t r = 60;
    int32_t x0 = 0, y0 = 0;
    int32_t xm = 0, ym = 0;
    int32_t x1 = 0, y1 = 0;
    int32_t prev_x = -1000;
    uint32_t lvl;

    ui_vu_needle_endpoint(px, py, r, 0U, &x0, &y0);
    ui_vu_needle_endpoint(px, py, r, 50U, &xm, &ym);
    ui_vu_needle_endpoint(px, py, r, 100U, &x1, &y1);

    assert(x0 < px && y0 < py);
    assert(xm == px && ym == py - r);
    assert(x1 > px && y1 < py);
    /* Exact left/right mirror symmetry around vertical. */
    assert((px - x0) == (x1 - px));
    assert(y0 == y1);

    /* Sweep is monotonically left-to-right across 0..100 and keeps radius within +-1 px. */
    for (lvl = 0U; lvl <= 100U; ++lvl) {
        int32_t tx = 0, ty = 0;
        int32_t dx, dy, dist_sq;
        ui_vu_needle_endpoint(px, py, r, (uint8_t)lvl, &tx, &ty);
        assert(tx >= prev_x);
        prev_x = tx;
        dx = tx - px;
        dy = py - ty;
        dist_sq = dx * dx + dy * dy;
        assert(dist_sq >= (r - 1) * (r - 1) && dist_sq <= (r + 1) * (r + 1));
    }

    /* Clamps level > 100 and tolerates NULL output pointers. */
    ui_vu_needle_endpoint(px, py, r, 150U, &xm, &ym);
    assert(xm == x1 && ym == y1);
    ui_vu_needle_endpoint(px, py, r, 50U, NULL, NULL);
}

static void test_eq_curve_and_y_to_db(void)
{
    static const int8_t bands[AUDIO_EQ_BANDS] = {12, 0, -12, 6, -6};
    static const int8_t flat[AUDIO_EQ_BANDS] = {0, 0, 0, 0, 0};
    lv_point_precise_t pts[17];
    const int32_t x0 = 24;
    const int32_t y_mid = 100;
    const int32_t width = 320;
    const int32_t half_h = 48;
    size_t i;
    size_t span;

    ui_eq_build_curve_points(bands, x0, y_mid, width, half_h, pts);

    /* Exact node coordinates at indices 0, 4, 8, 12, 16. */
    assert(pts[0].x == x0 && pts[0].y == y_mid - half_h);
    assert(pts[4].x == x0 + width / 4 && pts[4].y == y_mid);
    assert(pts[8].x == x0 + width / 2 && pts[8].y == y_mid + half_h);
    assert(pts[12].x == x0 + (width * 3) / 4 && pts[12].y == y_mid - half_h / 2);
    assert(pts[16].x == x0 + width && pts[16].y == y_mid + half_h / 2);

    /* Monotonic X, zero overshoot outside [y_mid - half_h, y_mid + half_h]. */
    for (i = 0U; i < 17U; ++i) {
        assert(pts[i].y >= y_mid - half_h && pts[i].y <= y_mid + half_h);
        if (i > 0U) {
            assert(pts[i].x > pts[i - 1U].x);
        }
    }

    /* Smooth monotonic progression within every span between consecutive nodes. */
    for (span = 0U; span < 4U; ++span) {
        size_t base = span * 4U;
        int32_t y_start = pts[base].y;
        int32_t y_end = pts[base + 4U].y;
        size_t k;
        for (k = 1U; k <= 4U; ++k) {
            if (y_end >= y_start) {
                assert(pts[base + k].y >= pts[base + k - 1U].y);
            } else {
                assert(pts[base + k].y <= pts[base + k - 1U].y);
            }
        }
    }

    /* Flat EQ sits cleanly on y_mid. */
    ui_eq_build_curve_points(flat, x0, y_mid, width, half_h, pts);
    for (i = 0U; i < 17U; ++i) {
        assert(pts[i].y == y_mid);
    }

    /* NULL safety. */
    ui_eq_build_curve_points(NULL, x0, y_mid, width, half_h, pts);
    assert(pts[0].y == y_mid && pts[16].y == y_mid);
    ui_eq_build_curve_points(bands, x0, y_mid, width, half_h, NULL);

    /* ui_eq_y_to_db: snaps to 3 dB steps clamped to [-12, +12]. */
    assert(ui_eq_y_to_db(y_mid - half_h, y_mid, half_h) == 12);
    assert(ui_eq_y_to_db(y_mid - half_h - 40, y_mid, half_h) == 12);
    assert(ui_eq_y_to_db(y_mid - 36, y_mid, half_h) == 9);
    assert(ui_eq_y_to_db(y_mid - 24, y_mid, half_h) == 6);
    assert(ui_eq_y_to_db(y_mid - 12, y_mid, half_h) == 3);
    assert(ui_eq_y_to_db(y_mid - 5, y_mid, half_h) == 0);
    assert(ui_eq_y_to_db(y_mid, y_mid, half_h) == 0);
    assert(ui_eq_y_to_db(y_mid + 5, y_mid, half_h) == 0);
    assert(ui_eq_y_to_db(y_mid + 12, y_mid, half_h) == -3);
    assert(ui_eq_y_to_db(y_mid + 24, y_mid, half_h) == -6);
    assert(ui_eq_y_to_db(y_mid + 36, y_mid, half_h) == -9);
    assert(ui_eq_y_to_db(y_mid + half_h, y_mid, half_h) == -12);
    assert(ui_eq_y_to_db(y_mid + half_h + 40, y_mid, half_h) == -12);
    assert(ui_eq_y_to_db(y_mid - 20, y_mid, 0) == 0);
}

static void test_ambient_backdrop(void)
{
    lv_draw_buf_t *src;
    lv_draw_buf_t *wrong_fmt;
    uint16_t dst[UI_AMBIENT_BACKDROP_W * UI_AMBIENT_BACKDROP_H];
    uint32_t x;
    uint32_t y;
    size_t i;

    src = lv_draw_buf_create(64U, 64U, LV_COLOR_FORMAT_ARGB8888, LV_STRIDE_AUTO);
    assert(src != NULL);

    /* Fill 64x64 with solid ARGB8888 red (0xFFFF0000 => B=0, G=0, R=255, A=255). */
    for (y = 0U; y < 64U; ++y) {
        uint32_t *row = (uint32_t *)(void *)(src->data + (size_t)y * src->header.stride);
        for (x = 0U; x < 64U; ++x) {
            row[x] = UINT32_C(0xFFFF0000);
        }
    }

    /* Defensive rejections. */
    assert(!ui_artwork_make_ambient_backdrop(NULL, dst, UI_AMBIENT_BACKDROP_W, UI_AMBIENT_BACKDROP_H));
    assert(!ui_artwork_make_ambient_backdrop(src, NULL, UI_AMBIENT_BACKDROP_W, UI_AMBIENT_BACKDROP_H));
    assert(!ui_artwork_make_ambient_backdrop(src, dst, 0U, UI_AMBIENT_BACKDROP_H));
    assert(!ui_artwork_make_ambient_backdrop(src, dst, UI_AMBIENT_BACKDROP_W, 0U));

    wrong_fmt = lv_draw_buf_create(16U, 16U, LV_COLOR_FORMAT_RGB565, LV_STRIDE_AUTO);
    assert(wrong_fmt != NULL);
    assert(!ui_artwork_make_ambient_backdrop(wrong_fmt, dst, UI_AMBIENT_BACKDROP_W, UI_AMBIENT_BACKDROP_H));
    lv_draw_buf_destroy(wrong_fmt);

    /* Solid red -> dimmed dark-red 32x18 RGB565 (R5 ~ 8/31, G6 == 0, B5 == 0). */
    memset(dst, 0xFF, sizeof dst);
    assert(ui_artwork_make_ambient_backdrop(src, dst, UI_AMBIENT_BACKDROP_W, UI_AMBIENT_BACKDROP_H));
    for (i = 0U; i < UI_AMBIENT_BACKDROP_W * UI_AMBIENT_BACKDROP_H; ++i) {
        uint16_t px = dst[i];
        uint32_t r5 = (px >> 11) & 0x1FU;
        uint32_t g6 = (px >> 5) & 0x3FU;
        uint32_t b5 = px & 0x1FU;
        assert(r5 >= 6U && r5 <= 12U);
        assert(g6 <= 1U);
        assert(b5 <= 1U);
    }

    /* Split left=red / right=blue verifies 3x3 box blur softens the center boundary. */
    for (y = 0U; y < 64U; ++y) {
        uint32_t *row = (uint32_t *)(void *)(src->data + (size_t)y * src->header.stride);
        for (x = 0U; x < 64U; ++x) {
            row[x] = (x < 32U) ? UINT32_C(0xFFFF0000) : UINT32_C(0xFF0000FF);
        }
    }
    assert(ui_artwork_make_ambient_backdrop(src, dst, UI_AMBIENT_BACKDROP_W, UI_AMBIENT_BACKDROP_H));
    {
        uint16_t seam_left = dst[9U * UI_AMBIENT_BACKDROP_W + 15U];
        uint16_t far_left = dst[9U * UI_AMBIENT_BACKDROP_W + 0U];
        uint16_t far_right = dst[9U * UI_AMBIENT_BACKDROP_W + 31U];
        assert(((far_left >> 11) & 0x1FU) > 0U && (far_left & 0x1FU) == 0U);
        assert(((far_right >> 11) & 0x1FU) == 0U && (far_right & 0x1FU) > 0U);
        assert(((seam_left >> 11) & 0x1FU) > 0U && (seam_left & 0x1FU) > 0U);
    }

    lv_draw_buf_destroy(src);
}

static void test_backdrop_upscale_and_cover_downscale(void)
{
    uint16_t src16[UI_AMBIENT_BACKDROP_W * UI_AMBIENT_BACKDROP_H];
    uint16_t dst16[64U * 36U];
    lv_draw_buf_t *big;
    lv_draw_buf_t *wide;
    lv_draw_buf_t *thumb;
    uint32_t x;
    uint32_t y;

    /* Solid bright red 32x18 upscaled to 64x36 with opa=140 over dark navy 0x0C1521. */
    for (y = 0U; y < UI_AMBIENT_BACKDROP_W * UI_AMBIENT_BACKDROP_H; ++y) {
        src16[y] = 0xF800U;
    }
    assert(!ui_artwork_upscale_backdrop(NULL, 32U, 18U, dst16, 64U, 64U, 36U, 0x0C1521U, 140U));
    assert(!ui_artwork_upscale_backdrop(src16, 32U, 18U, dst16, 32U, 64U, 36U, 0x0C1521U, 140U));
    assert(ui_artwork_upscale_backdrop(src16, 32U, 18U, dst16, 64U, 64U, 36U, 0x0C1521U, 140U));
    for (y = 0U; y < 36U; ++y) {
        for (x = 0U; x < 64U; ++x) {
            uint16_t px = dst16[y * 64U + x];
            uint32_t r5 = (px >> 11) & 0x1FU;
            uint32_t g6 = (px >> 5) & 0x3FU;
            uint32_t b5 = px & 0x1FU;
            assert(r5 >= 15U && r5 <= 20U);
            assert(g6 <= 4U);
            assert(b5 <= 3U);
        }
    }

    /* Square 192x192 ARGB8888 red -> exact 96x96 red thumbnail. */
    big = lv_draw_buf_create(192U, 192U, LV_COLOR_FORMAT_ARGB8888, LV_STRIDE_AUTO);
    assert(big != NULL);
    for (y = 0U; y < 192U; ++y) {
        uint32_t *row = (uint32_t *)(void *)(big->data + (size_t)y * big->header.stride);
        for (x = 0U; x < 192U; ++x) {
            row[x] = UINT32_C(0xFFFF0000);
        }
    }
    assert(ui_artwork_downscale_cover(NULL, 96U) == NULL);
    assert(ui_artwork_downscale_cover(big, 0U) == NULL);
    thumb = ui_artwork_downscale_cover(big, 96U);
    assert(thumb != NULL && thumb->header.w == 96U && thumb->header.h == 96U &&
           thumb->header.cf == LV_COLOR_FORMAT_ARGB8888);
    {
        const uint8_t *px = thumb->data + (size_t)48U * thumb->header.stride + 48U * 4U;
        assert(px[0] == 0U && px[1] == 0U && px[2] == 255U && px[3] == 255U);
    }
    lv_draw_buf_destroy(thumb);
    lv_draw_buf_destroy(big);

    /* Non-square 200x100 -> aspect-preserving 96x48 thumbnail. */
    wide = lv_draw_buf_create(200U, 100U, LV_COLOR_FORMAT_ARGB8888, LV_STRIDE_AUTO);
    assert(wide != NULL);
    memset(wide->data, 0x80, wide->data_size);
    thumb = ui_artwork_downscale_cover(wide, 96U);
    assert(thumb != NULL && thumb->header.w == 96U && thumb->header.h == 48U);
    lv_draw_buf_destroy(thumb);
    lv_draw_buf_destroy(wide);
}

int main(void)
{
    lv_init();
    test_waveform_mapping();
    test_vu_ballistics();
    test_vu_needle_endpoint();
    test_eq_curve_and_y_to_db();
    test_ambient_backdrop();
    test_backdrop_upscale_and_cover_downscale();
    printf("PASS: ui-vis-eq\n");
    return 0;
}
