#ifndef SPECTRUM_H
#define SPECTRUM_H

#include <stddef.h>
#include <stdint.h>

#define SPECTRUM_BANDS        12U
#define SPECTRUM_WAVE_SAMPLES 64U

typedef struct {
    uint8_t bands[SPECTRUM_BANDS];      /* 0..100 */
    uint8_t vu_left;                    /* 0..100 */
    uint8_t vu_right;                   /* 0..100 */
    uint32_t sequence;
    int8_t wave[SPECTRUM_WAVE_SAMPLES]; /* -100..+100 decimated mono waveform */
} SpectrumSnapshot;

void spectrum_reset(SpectrumSnapshot *out);
void spectrum_analyze_block(const int16_t *interleaved_stereo, size_t frames,
                            uint32_t sample_rate, SpectrumSnapshot *out);

#endif
