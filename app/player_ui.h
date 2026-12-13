#ifndef PLAYER_UI_H
#define PLAYER_UI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "decoders/audio_format.h"
#include "board.h"
#include "persist_store.h"
#include "ui_list_window.h"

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

typedef enum {
    PLAYER_UI_ACTION_NONE = 0,
    PLAYER_UI_ACTION_TAB,
    PLAYER_UI_ACTION_FORMAT,
    PLAYER_UI_ACTION_FILTER,
    PLAYER_UI_ACTION_PLAY_ROW
} PlayerUiActionKind;

typedef enum {
    PLAYER_UI_SCREEN_LIBRARY = 0,
    PLAYER_UI_SCREEN_NOW,
    PLAYER_UI_SCREEN_STATS,
    PLAYER_UI_SCREEN_USB,
    PLAYER_UI_SCREEN_AMBIENT,
    PLAYER_UI_SCREEN_BOOT
} PlayerUiScreenId;

typedef enum {
    PLAYER_UI_TAB_ALL = 0,
    PLAYER_UI_TAB_FORMATS,
    PLAYER_UI_TAB_FOLDERS,
    PLAYER_UI_TAB_PLAYLISTS,
    PLAYER_UI_TAB_FAVS
} PlayerUiTabId;

typedef struct {
    PlayerUiScreenId screen;
    PlayerUiTabId tab;
    AudioFormat opened_format;
    UiFormatFilter filter;
    uint32_t total_items;
    PersistQueueKind queue_kind;
    UiFormatFilter queue_filter;
    uint32_t queue_count;
} PlayerUiBrowseState;

bool player_ui_init(const uint8_t *font_data, size_t font_bytes);
void player_ui_step(uint32_t elapsed_ms);
void player_ui_task(void *argument);
void player_ui_get_diagnostics(PlayerUiDiagnostics *snapshot);
bool player_ui_request_action(PlayerUiActionKind kind, uint32_t value);
void player_ui_get_browse_state(PlayerUiBrowseState *snapshot);
BOARD_NORETURN void player_ui_assert_fault(void);
BOARD_NORETURN void player_ui_assert_at(const char *file, uint32_t line);

#endif
