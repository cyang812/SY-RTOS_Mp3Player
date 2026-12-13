#ifndef UI_LIST_WINDOW_H
#define UI_LIST_WINDOW_H

#include <stdbool.h>
#include <stdint.h>
#include "decoders/audio_format.h"

#define UI_LIST_POOL_SLOTS   12U
#define UI_LIST_ROW_PITCH    54U
#define UI_LIST_ROW_HEIGHT   48U
#define UI_LIST_VIEWPORT_H   160U
#define UI_LIST_BROWSER_TABS 5U

typedef enum {
    UI_FORMAT_FILTER_ALL = 0,
    UI_FORMAT_FILTER_FLAC,
    UI_FORMAT_FILTER_M4A,
    UI_FORMAT_FILTER_MP3,
    UI_FORMAT_FILTER_WAV,
    UI_FORMAT_FILTER_APE,
    UI_FORMAT_FILTER_AIFF,
    UI_FORMAT_FILTER_COUNT
} UiFormatFilter;

typedef struct {
    uint32_t total_items;
    uint32_t first_item;
    uint32_t visible_count;
    int32_t scroll_y;
    int32_t saved_scroll_y[UI_LIST_BROWSER_TABS]; /* indexed by BrowserTab */
    UiFormatFilter filter;
} UiListWindow;

void ui_list_window_init(UiListWindow *win);
bool ui_list_format_matches(UiFormatFilter filter, const char *path);
const char *ui_list_filter_caption(UiFormatFilter filter);
const char *ui_list_filter_button_caption(UiFormatFilter filter);
AudioFormat ui_list_filter_to_audio_format(UiFormatFilter filter);
UiFormatFilter ui_list_filter_from_audio_format(AudioFormat format);
int32_t ui_list_content_height(uint32_t total_items);
int32_t ui_list_clamp_scroll(uint32_t total_items, int32_t scroll_y);
void ui_list_compute_window(UiListWindow *win, uint32_t total_items, int32_t scroll_y);
uint32_t ui_list_az_jump_index(int32_t rail_y, int32_t rail_height,
                               uint32_t total_items, const uint8_t *first_chars);

#endif
