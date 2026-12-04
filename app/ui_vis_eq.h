#ifndef UI_VIS_EQ_H
#define UI_VIS_EQ_H

#include <stdint.h>
#include "audio_eq.h"
#include "lvgl.h"
#include "spectrum.h"

#define UI_EQ_CURVE_POINTS 17U

void ui_vis_map_waveform(const int8_t wave[SPECTRUM_WAVE_SAMPLES],
                         int32_t x0, int32_t y_mid, int32_t width, int32_t half_amp,
                         lv_point_precise_t out_pts[SPECTRUM_WAVE_SAMPLES]);

uint8_t ui_vu_ballistic_step(uint8_t current_level, uint8_t target_level);

void ui_vu_needle_endpoint(int32_t pivot_x, int32_t pivot_y, int32_t radius_px,
                           uint8_t level_0_100, int32_t *tip_x, int32_t *tip_y);

void ui_eq_build_curve_points(const int8_t bands_db[AUDIO_EQ_BANDS],
                              int32_t x0, int32_t y_mid, int32_t width, int32_t half_h,
                              lv_point_precise_t out_pts[17]);

int8_t ui_eq_y_to_db(int32_t y, int32_t y_mid, int32_t half_h);

#endif
