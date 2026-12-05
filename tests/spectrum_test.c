#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "player_config.h"
#include "spectrum.h"

/* Quarter-wave sine table in Q15: round(32767 * sin((pi / 2) * i / 64)) for i = 0..64. */
static const int16_t quarter_sin_q15[65] = {
        0,   804,  1608,  2410,  3212,  4011,  4808,  5602,
     6393,  7179,  7962,  8739,  9512, 10278, 11039, 11793,
    12539, 13279, 14010, 14732, 15446, 16151, 16846, 17530,
    18204, 18868, 19519, 20159, 20787, 21403, 22005, 22594,
    23170, 23731, 24279, 24811, 25329, 25832, 26319, 26790,
    27245, 27683, 28105, 28510, 28898, 29268, 29621, 29956,
    30273, 30571, 30852, 31113, 31356, 31580, 31785, 31971,
    32137, 32285, 32412, 32521, 32609, 32678, 32728, 32757,
    32767
};

static int16_t sin_turn_q16(uint16_t phase_q16, int32_t amplitude)
{
    uint32_t quadrant = ((uint32_t)phase_q16 >> 14) & 3U;
    uint32_t offset = (uint32_t)phase_q16 & 0x3FFFU;
    uint32_t idx;
    uint32_t frac;
    int32_t s0;
    int32_t s1;
    int32_t q15;
    int32_t scaled;

    if ((quadrant & 1U) != 0U) {
        offset = 0x4000U - offset;
    }
    idx = offset >> 8;        /* 0..64 */
    frac = offset & 0xFFU;     /* 0..255 */
    s0 = quarter_sin_q15[idx];
    s1 = idx < 64U ? quarter_sin_q15[idx + 1U] : quarter_sin_q15[64];
    q15 = s0 + (((s1 - s0) * (int32_t)frac) >> 8);
    if ((quadrant & 2U) != 0U) {
        q15 = -q15;
    }
    scaled = (q15 * amplitude) / 32767;
    if (scaled > 32767) {
        scaled = 32767;
    } else if (scaled < -32768) {
        scaled = -32768;
    }
    return (int16_t)scaled;
}

static void fill_tone(int16_t *stereo, size_t frames, uint32_t freq_hz,
                      uint32_t sample_rate, int32_t amplitude, bool square,
                      bool left_enable, bool right_enable)
{
    size_t i;
    for (i = 0U; i < frames; ++i) {
        uint16_t phase = (uint16_t)((((uint64_t)i * (uint64_t)freq_hz) << 16) /
                                    (uint64_t)sample_rate);
        int16_t val;
        if (square) {
            val = (phase < 0x8000U) ? (int16_t)amplitude : (int16_t)(-amplitude);
        } else {
            val = sin_turn_q16(phase, amplitude);
        }
        stereo[i * 2U + 0U] = left_enable ? val : 0;
        stereo[i * 2U + 1U] = right_enable ? val : 0;
    }
}

static size_t peak_band_index(const SpectrumSnapshot *snap, uint8_t *peak_val)
{
    size_t best = 0U;
    size_t b;
    for (b = 1U; b < SPECTRUM_BANDS; ++b) {
        if (snap->bands[b] > snap->bands[best]) {
            best = b;
        }
    }
    if (peak_val != NULL) {
        *peak_val = snap->bands[best];
    }
    return best;
}

static void test_reset_and_silence(void)
{
    static const uint32_t rates[] = {32000U, 44100U, 48000U};
    int16_t silence[PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS];
    SpectrumSnapshot snap;
    size_t r;
    size_t b;

    spectrum_reset(NULL);
    memset(&snap, 0xA5, sizeof snap);
    spectrum_reset(&snap);
    assert(snap.vu_left == 0U && snap.vu_right == 0U && snap.sequence == 0U);
    for (b = 0U; b < SPECTRUM_BANDS; ++b) {
        assert(snap.bands[b] == 0U);
    }
    for (b = 0U; b < SPECTRUM_WAVE_SAMPLES; ++b) {
        assert(snap.wave[b] == 0);
    }

    memset(silence, 0, sizeof silence);
    for (r = 0U; r < sizeof rates / sizeof rates[0]; ++r) {
        memset(snap.wave, 42, sizeof snap.wave);
        spectrum_analyze_block(silence, PLAYER_PCM_FRAMES, rates[r], &snap);
        assert(snap.vu_left == 0U && snap.vu_right == 0U);
        assert(snap.sequence == (uint32_t)(r + 1U));
        for (b = 0U; b < SPECTRUM_BANDS; ++b) {
            assert(snap.bands[b] == 0U);
        }
        for (b = 0U; b < SPECTRUM_WAVE_SAMPLES; ++b) {
            assert(snap.wave[b] == 0);
        }
    }

    /* Defensive handling of NULL / zero-length / unsupported rates. */
    spectrum_analyze_block(silence, PLAYER_PCM_FRAMES, 44100U, NULL);
    memset(snap.bands, 55, sizeof snap.bands);
    memset(snap.wave, 55, sizeof snap.wave);
    snap.vu_left = 55U;
    snap.vu_right = 55U;
    spectrum_analyze_block(NULL, PLAYER_PCM_FRAMES, 44100U, &snap);
    assert(snap.vu_left == 0U && snap.vu_right == 0U && snap.bands[0] == 0U && snap.wave[0] == 0);

    snap.vu_left = 55U;
    snap.wave[0] = 55;
    spectrum_analyze_block(silence, 0U, 44100U, &snap);
    assert(snap.vu_left == 0U && snap.vu_right == 0U && snap.wave[0] == 0);

    snap.vu_left = 55U;
    snap.wave[0] = 55;
    spectrum_analyze_block(silence, PLAYER_PCM_FRAMES, 22050U, &snap);
    assert(snap.vu_left == 0U && snap.vu_right == 0U && snap.wave[0] == 0);
}

static void test_band_selectivity(void)
{
    static const uint32_t rates[] = {32000U, 44100U, 48000U};
    int16_t pcm[PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS];
    SpectrumSnapshot snap;
    size_t r;
    unsigned int sq;

    spectrum_reset(&snap);
    for (r = 0U; r < sizeof rates / sizeof rates[0]; ++r) {
        uint32_t fs = rates[r];
        for (sq = 0U; sq < 2U; ++sq) {
            bool is_square = (sq != 0U);
            uint8_t peak = 0U;
            size_t idx;

            /* 100 Hz low-bass tone -> peaks in bands[0..2]. */
            fill_tone(pcm, PLAYER_PCM_FRAMES, 100U, fs, 22000, is_square, true, true);
            spectrum_analyze_block(pcm, PLAYER_PCM_FRAMES, fs, &snap);
            idx = peak_band_index(&snap, &peak);
            assert(idx <= 2U && peak > 75U);
            assert(snap.bands[6] < peak && snap.bands[10] < peak && snap.bands[11] < peak);
            assert(snap.vu_left > 75U && snap.vu_right > 75U);

            /* 1000 Hz mid tone -> peaks in bands[5..7]. */
            fill_tone(pcm, PLAYER_PCM_FRAMES, 1000U, fs, 22000, is_square, true, true);
            spectrum_analyze_block(pcm, PLAYER_PCM_FRAMES, fs, &snap);
            idx = peak_band_index(&snap, &peak);
            assert(idx >= 5U && idx <= 7U && peak > 75U);
            assert(snap.bands[0] < peak && snap.bands[1] < peak);
            assert(snap.bands[10] < peak && snap.bands[11] < peak);

            /* 8000 Hz treble tone -> peaks in bands[10..11]. */
            fill_tone(pcm, PLAYER_PCM_FRAMES, 8000U, fs, 22000, is_square, true, true);
            spectrum_analyze_block(pcm, PLAYER_PCM_FRAMES, fs, &snap);
            idx = peak_band_index(&snap, &peak);
            assert((idx == 10U || idx == 11U) && peak > 75U);
            assert(snap.bands[1] < peak && snap.bands[6] < peak);
        }
    }
}

static void test_vu_isolation_and_scaling(void)
{
    static const uint32_t rates[] = {32000U, 44100U, 48000U};
    int16_t pcm[PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS];
    SpectrumSnapshot snap_low;
    SpectrumSnapshot snap_mid;
    SpectrumSnapshot snap_high;
    SpectrumSnapshot snap;
    size_t r;

    spectrum_reset(&snap);
    for (r = 0U; r < sizeof rates / sizeof rates[0]; ++r) {
        uint8_t peak = 0U;
        size_t idx;

        /* Left-only 1 kHz tone: vu_left > 70, vu_right == 0. */
        fill_tone(pcm, PLAYER_PCM_FRAMES, 1000U, rates[r], 20000, false, true, false);
        spectrum_analyze_block(pcm, PLAYER_PCM_FRAMES, rates[r], &snap);
        assert(snap.vu_left > 70U && snap.vu_left <= 100U);
        assert(snap.vu_right == 0U);
        idx = peak_band_index(&snap, &peak);
        assert(idx >= 5U && idx <= 7U && peak > 60U);

        /* Right-only 1 kHz tone: vu_right > 70, vu_left == 0. */
        fill_tone(pcm, PLAYER_PCM_FRAMES, 1000U, rates[r], 20000, false, false, true);
        spectrum_analyze_block(pcm, PLAYER_PCM_FRAMES, rates[r], &snap);
        assert(snap.vu_right > 70U && snap.vu_right <= 100U);
        assert(snap.vu_left == 0U);
        idx = peak_band_index(&snap, &peak);
        assert(idx >= 5U && idx <= 7U && peak > 60U);
    }

    /* Monotonic dB-like VU scaling and -32768 full-scale safety. */
    spectrum_reset(&snap_low);
    spectrum_reset(&snap_mid);
    spectrum_reset(&snap_high);
    fill_tone(pcm, PLAYER_PCM_FRAMES, 1000U, 44100U, 512, false, true, true);
    spectrum_analyze_block(pcm, PLAYER_PCM_FRAMES, 44100U, &snap_low);
    fill_tone(pcm, PLAYER_PCM_FRAMES, 1000U, 44100U, 4096, false, true, true);
    spectrum_analyze_block(pcm, PLAYER_PCM_FRAMES, 44100U, &snap_mid);
    fill_tone(pcm, PLAYER_PCM_FRAMES, 1000U, 44100U, 24000, false, true, true);
    spectrum_analyze_block(pcm, PLAYER_PCM_FRAMES, 44100U, &snap_high);
    assert(snap_low.vu_left > 0U && snap_low.vu_left < snap_mid.vu_left);
    assert(snap_mid.vu_left < snap_high.vu_left && snap_high.vu_left <= 100U);

    memset(pcm, 0, sizeof pcm);
    pcm[0] = INT16_MIN;
    spectrum_analyze_block(pcm, PLAYER_PCM_FRAMES, 48000U, &snap);
    assert(snap.vu_left == 100U && snap.vu_right == 0U);
}

static void test_waveform_capture(void)
{
    int16_t pcm[PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS];
    int16_t silence[PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS];
    SpectrumSnapshot snap;
    int8_t min_w = 127;
    int8_t max_w = -128;
    size_t i;

    spectrum_reset(&snap);
    fill_tone(pcm, PLAYER_PCM_FRAMES, 1000U, 48000U, 24000, false, true, true);
    spectrum_analyze_block(pcm, PLAYER_PCM_FRAMES, 48000U, &snap);
    for (i = 0U; i < SPECTRUM_WAVE_SAMPLES; ++i) {
        assert(snap.wave[i] >= -100 && snap.wave[i] <= 100);
        if (snap.wave[i] < min_w) {
            min_w = snap.wave[i];
        }
        if (snap.wave[i] > max_w) {
            max_w = snap.wave[i];
        }
    }
    assert(max_w >= 50 && min_w <= -50);

    /* Short frame count (< SPECTRUM_WAVE_SAMPLES) must still populate safely in [-100, +100]. */
    memset(pcm, 0, sizeof pcm);
    for (i = 0U; i < 16U; ++i) {
        int16_t v = (i < 8U) ? INT16_MAX : INT16_MIN;
        pcm[i * 2U + 0U] = v;
        pcm[i * 2U + 1U] = v;
    }
    spectrum_analyze_block(pcm, 16U, 48000U, &snap);
    assert(snap.wave[0] >= 90 && snap.wave[0] <= 100);
    assert(snap.wave[SPECTRUM_WAVE_SAMPLES - 1U] >= -100 &&
           snap.wave[SPECTRUM_WAVE_SAMPLES - 1U] <= -90);

    /* Silence must zero all waveform samples. */
    memset(silence, 0, sizeof silence);
    spectrum_analyze_block(silence, PLAYER_PCM_FRAMES, 48000U, &snap);
    for (i = 0U; i < SPECTRUM_WAVE_SAMPLES; ++i) {
        assert(snap.wave[i] == 0);
    }
}

int main(void)
{
    test_reset_and_silence();
    test_band_selectivity();
    test_vu_isolation_and_scaling();
    test_waveform_capture();
    printf("PASS: spectrum\n");
    return 0;
}
