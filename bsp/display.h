#ifndef DISPLAY_H
#define DISPLAY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define DISPLAY_WIDTH 480U
#define DISPLAY_HEIGHT 272U
#define DISPLAY_QSPI_JOURNAL_BASE 0x00FFE000U
#define DISPLAY_QSPI_JOURNAL_BYTES 0x00002000U

typedef struct {
    uint16_t x;
    uint16_t y;
    bool pressed;
} DisplayTouch;

typedef struct {
    uint32_t stage;
    uint32_t hal_status;
    uint32_t touch_errors;
    uint32_t qspi_error;
    uint32_t touch_identity;
} DisplayDiagnostics;

bool display_init(void);
void display_set_backlight(bool on);
bool display_backlight_enabled(void);
bool display_flush(int32_t x1, int32_t y1, int32_t x2, int32_t y2, const uint16_t *pixels);
bool display_touch(DisplayTouch *touch);
bool display_decode_touch(const uint8_t packet[5], DisplayTouch *touch);
const uint8_t *display_font_memory(size_t *capacity);
bool display_bkpsram_read_words(uint32_t offset_bytes, uint32_t *words, size_t word_count);
bool display_bkpsram_write_words(uint32_t offset_bytes, const uint32_t *words, size_t word_count);
bool display_qspi_read(uint32_t offset, uint8_t *data, size_t bytes);
bool display_qspi_erase_4k(uint32_t offset);
bool display_qspi_write(uint32_t offset, const uint8_t *data, size_t bytes);
void display_get_diagnostics(DisplayDiagnostics *snapshot);

#endif
