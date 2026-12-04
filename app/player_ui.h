#ifndef PLAYER_UI_H
#define PLAYER_UI_H

#include <stddef.h>
#include <stdint.h>
#include "board.h"

typedef struct {
    uint32_t fault;
    uint32_t frames;
    uint32_t glyphs;
    uint32_t missing_glyphs;
    uint32_t font_result;
    uint32_t image_error;
    const char *assert_file;
    uint32_t assert_line;
    uint32_t fatal_uart_errors;
    uint32_t avg_frame_ms;
    uint32_t max_frame_ms;
    uint32_t dma2d_ops;
    uint32_t vsync_waits;
} PlayerUiDiagnostics;

bool player_ui_init(const uint8_t *font_data, size_t font_bytes);
void player_ui_step(uint32_t elapsed_ms);
void player_ui_task(void *argument);
void player_ui_get_diagnostics(PlayerUiDiagnostics *snapshot);
BOARD_NORETURN void player_ui_assert_fault(void);
BOARD_NORETURN void player_ui_assert_at(const char *file, uint32_t line);

#endif
