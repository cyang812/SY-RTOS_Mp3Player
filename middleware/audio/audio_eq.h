#ifndef AUDIO_EQ_H
#define AUDIO_EQ_H

#include <stdbool.h>
#include <stdint.h>

#define AUDIO_EQ_BANDS       5U
#define AUDIO_EQ_MIN_DB      (-12)
#define AUDIO_EQ_MAX_DB      12
#define AUDIO_BALANCE_MIN_DB (-12)
#define AUDIO_BALANCE_MAX_DB 12

typedef struct {
    uint16_t eq_gains_1; /* WM8994 R0x480: bands 1..3 + EQ enable bit 0 */
    uint16_t eq_gains_2; /* WM8994 R0x481: bands 4..5 */
    uint16_t dac_volume; /* WM8994 R0x610..R0x613: digital headroom attenuation */
} AudioEqRegisters;

bool audio_eq_band_valid(int8_t gain_db);
bool audio_eq_bands_valid(const int8_t bands[AUDIO_EQ_BANDS]);
bool audio_eq_balance_valid(int8_t balance_db);
void audio_eq_preset_bands(uint8_t preset, const int8_t custom_bands[AUDIO_EQ_BANDS],
                           int8_t out_bands[AUDIO_EQ_BANDS]);
void audio_eq_encode(uint8_t preset, const int8_t custom_bands[AUDIO_EQ_BANDS],
                     AudioEqRegisters *regs);
void audio_eq_balance_pga(uint8_t base_pga, int8_t balance_db,
                          uint16_t *left_pga, uint16_t *right_pga);

#endif
