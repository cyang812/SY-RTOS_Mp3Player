#include <assert.h>
#include <stdio.h>
#include "audio_eq.h"

static void test_fixed_presets_match_wm8994_words(void)
{
    AudioEqRegisters regs;

    audio_eq_encode(0U, NULL, &regs); /* Flat */
    assert(regs.eq_gains_1 == 0x6318U && regs.eq_gains_2 == 0x6300U && regs.dac_volume == 0x01C0U);

    audio_eq_encode(1U, NULL, &regs); /* Bass */
    assert(regs.eq_gains_1 == 0x8BD9U && regs.eq_gains_2 == 0x6340U && regs.dac_volume == 0x01B4U);

    audio_eq_encode(2U, NULL, &regs); /* Vocal */
    assert(regs.eq_gains_1 == 0x5361U && regs.eq_gains_2 == 0x7B00U && regs.dac_volume == 0x01B4U);

    audio_eq_encode(3U, NULL, &regs); /* Rock */
    assert(regs.eq_gains_1 == 0x8355U && regs.eq_gains_2 == 0x7400U && regs.dac_volume == 0x01B4U);
}

static void test_custom_eq_and_headroom(void)
{
    AudioEqRegisters regs;
    const int8_t flat_custom[5] = { 0, 0, 0, 0, 0 };
    const int8_t cut_only[5] = { -6, -3, 0, -2, -4 };
    const int8_t max_boost[5] = { 12, 0, 0, 0, 12 };
    const int8_t invalid_hi[5] = { 13, 0, 0, 0, 0 };
    const int8_t invalid_lo[5] = { 0, 0, -13, 0, 0 };

    assert(audio_eq_bands_valid(flat_custom));
    assert(audio_eq_bands_valid(cut_only));
    assert(audio_eq_bands_valid(max_boost));
    assert(!audio_eq_bands_valid(invalid_hi));
    assert(!audio_eq_bands_valid(invalid_lo));

    /* All-zero custom bypasses EQ and keeps 0 dB headroom. */
    audio_eq_encode(4U, flat_custom, &regs);
    assert(regs.eq_gains_1 == 0x6318U && regs.eq_gains_2 == 0x6300U && regs.dac_volume == 0x01C0U);

    /* Cut-only custom enables EQ bit 0 without extra digital attenuation. */
    audio_eq_encode(4U, cut_only, &regs);
    assert((regs.eq_gains_1 & 1U) == 1U);
    assert(regs.dac_volume == 0x01C0U);

    /* +12 dB boost applies full -12 dB headroom floor (0x01A0). */
    audio_eq_encode(4U, max_boost, &regs);
    assert((regs.eq_gains_1 & 1U) == 1U);
    assert(((regs.eq_gains_1 >> 11U) & 0x1FU) == 24U);
    assert(((regs.eq_gains_2 >> 6U) & 0x1FU) == 24U);
    assert(regs.dac_volume == 0x01A0U);
}

static void test_stereo_balance_pga(void)
{
    uint16_t left = 0U;
    uint16_t right = 0U;

    assert(audio_eq_balance_valid(-12));
    assert(audio_eq_balance_valid(0));
    assert(audio_eq_balance_valid(12));
    assert(!audio_eq_balance_valid(-13));
    assert(!audio_eq_balance_valid(13));

    audio_eq_balance_pga(0x30U, 0, &left, &right);
    assert(left == 0x0170U && right == 0x0170U);

    /* Negative balance attenuates Right channel. */
    audio_eq_balance_pga(0x30U, -6, &left, &right);
    assert(left == 0x0170U && right == 0x016AU);

    /* Positive balance attenuates Left channel. */
    audio_eq_balance_pga(0x30U, 6, &left, &right);
    assert(left == 0x016AU && right == 0x0170U);

    /* Clamps cleanly at 0 without underflow. */
    audio_eq_balance_pga(4U, -12, &left, &right);
    assert(left == 0x0144U && right == 0x0140U);
}

int main(void)
{
    test_fixed_presets_match_wm8994_words();
    test_custom_eq_and_headroom();
    test_stereo_balance_pga();
    puts("PASS: audio_eq WM8994 preset/custom encoding and stereo balance verified");
    return 0;
}
