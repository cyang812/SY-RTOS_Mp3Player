#include "audio_eq.h"
#include <stddef.h>

#define WM8994_DAC_VOL_0DB     0x01C0U
#define WM8994_DAC_VOL_PRESET  0x01B4U /* -4.5 dB headroom for fixed presets */
#define WM8994_DAC_VOL_MIN     0x01A0U /* -12.0 dB headroom floor */
#define WM8994_PGA_FLAGS       0x0140U /* VU | ZC */
#define WM8994_PGA_MAX_LEVEL   0x3FU

static const int8_t preset_table[4][AUDIO_EQ_BANDS] = {
    {  0,  0,  0,  0,  0 }, /* Flat */
    {  5,  3,  0,  0,  1 }, /* Bass */
    { -2,  1,  4,  3,  0 }, /* Vocal */
    {  4,  1, -2,  2,  4 }  /* Rock */
};

static int8_t clamp_db(int8_t value, int8_t lo, int8_t hi)
{
    if (value < lo) {
        return lo;
    }
    if (value > hi) {
        return hi;
    }
    return value;
}

bool audio_eq_band_valid(int8_t gain_db)
{
    return gain_db >= AUDIO_EQ_MIN_DB && gain_db <= AUDIO_EQ_MAX_DB;
}

bool audio_eq_bands_valid(const int8_t bands[AUDIO_EQ_BANDS])
{
    uint32_t i;
    if (bands == NULL) {
        return false;
    }
    for (i = 0U; i < AUDIO_EQ_BANDS; ++i) {
        if (!audio_eq_band_valid(bands[i])) {
            return false;
        }
    }
    return true;
}

bool audio_eq_balance_valid(int8_t balance_db)
{
    return balance_db >= AUDIO_BALANCE_MIN_DB && balance_db <= AUDIO_BALANCE_MAX_DB;
}

void audio_eq_preset_bands(uint8_t preset, const int8_t custom_bands[AUDIO_EQ_BANDS],
                           int8_t out_bands[AUDIO_EQ_BANDS])
{
    uint32_t i;
    if (out_bands == NULL) {
        return;
    }
    if (preset < 4U) {
        for (i = 0U; i < AUDIO_EQ_BANDS; ++i) {
            out_bands[i] = preset_table[preset][i];
        }
    } else if (custom_bands != NULL) {
        for (i = 0U; i < AUDIO_EQ_BANDS; ++i) {
            out_bands[i] = clamp_db(custom_bands[i], AUDIO_EQ_MIN_DB, AUDIO_EQ_MAX_DB);
        }
    } else {
        for (i = 0U; i < AUDIO_EQ_BANDS; ++i) {
            out_bands[i] = 0;
        }
    }
}

void audio_eq_encode(uint8_t preset, const int8_t custom_bands[AUDIO_EQ_BANDS],
                     AudioEqRegisters *regs)
{
    int8_t bands[AUDIO_EQ_BANDS];
    uint16_t codes[AUDIO_EQ_BANDS];
    bool any_nonzero = false;
    int8_t max_boost = 0;
    uint32_t i;

    if (regs == NULL) {
        return;
    }
    audio_eq_preset_bands(preset, custom_bands, bands);
    for (i = 0U; i < AUDIO_EQ_BANDS; ++i) {
        if (bands[i] != 0) {
            any_nonzero = true;
        }
        if (bands[i] > max_boost) {
            max_boost = bands[i];
        }
        codes[i] = (uint16_t)(bands[i] + 12);
    }

    regs->eq_gains_1 = (uint16_t)((codes[0] << 11U) | (codes[1] << 6U) |
                                  (codes[2] << 1U) | (any_nonzero ? 1U : 0U));
    regs->eq_gains_2 = (uint16_t)((codes[3] << 11U) | (codes[4] << 6U));

    if (!any_nonzero) {
        regs->dac_volume = WM8994_DAC_VOL_0DB;
    } else if (preset < 4U) {
        regs->dac_volume = WM8994_DAC_VOL_PRESET;
    } else if (max_boost <= 0) {
        regs->dac_volume = WM8994_DAC_VOL_0DB;
    } else {
        uint16_t steps = (uint16_t)(((uint32_t)max_boost * 8U + 2U) / 3U);
        uint16_t vol = steps < WM8994_DAC_VOL_0DB ? (uint16_t)(WM8994_DAC_VOL_0DB - steps) : WM8994_DAC_VOL_MIN;
        if (vol < WM8994_DAC_VOL_MIN) {
            vol = WM8994_DAC_VOL_MIN;
        }
        regs->dac_volume = vol;
    }
}

void audio_eq_balance_pga(uint8_t base_pga, int8_t balance_db,
                          uint16_t *left_pga, uint16_t *right_pga)
{
    uint8_t clamped_base = base_pga > WM8994_PGA_MAX_LEVEL ? WM8994_PGA_MAX_LEVEL : base_pga;
    int8_t bal = clamp_db(balance_db, AUDIO_BALANCE_MIN_DB, AUDIO_BALANCE_MAX_DB);
    uint8_t left = clamped_base;
    uint8_t right = clamped_base;

    if (bal < 0) {
        uint8_t atten = (uint8_t)(-bal);
        right = clamped_base > atten ? (uint8_t)(clamped_base - atten) : 0U;
    } else if (bal > 0) {
        uint8_t atten = (uint8_t)bal;
        left = clamped_base > atten ? (uint8_t)(clamped_base - atten) : 0U;
    }
    if (left_pga != NULL) {
        *left_pga = (uint16_t)left | WM8994_PGA_FLAGS;
    }
    if (right_pga != NULL) {
        *right_pga = (uint16_t)right | WM8994_PGA_FLAGS;
    }
}
