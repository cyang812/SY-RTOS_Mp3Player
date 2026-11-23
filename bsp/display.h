#ifndef DISPLAY_H
#define DISPLAY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define DISPLAY_WIDTH 480U
#define DISPLAY_HEIGHT 272U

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
bool display_flush(int32_t x1, int32_t y1, int32_t x2, int32_t y2, const uint16_t *pixels);
bool display_touch(DisplayTouch *touch);
bool display_decode_touch(const uint8_t packet[5], DisplayTouch *touch);
const uint8_t *display_font_memory(size_t *capacity);
void display_get_diagnostics(DisplayDiagnostics *snapshot);

#endif
