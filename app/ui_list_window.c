#include "ui_list_window.h"
#include <limits.h>
#include <stddef.h>
#include <string.h>
#include "audio_format.h"

#define UI_LIST_OVERSCAN_ABOVE 3U
#define UI_LIST_AZ_BUCKETS     27U

static uint32_t char_to_az_bucket(uint8_t ch)
{
    if (ch >= (uint8_t)'A' && ch <= (uint8_t)'Z') {
        return (uint32_t)(ch - (uint8_t)'A') + 1U;
    }
    if (ch >= (uint8_t)'a' && ch <= (uint8_t)'z') {
        return (uint32_t)(ch - (uint8_t)'a') + 1U;
    }
    return 0U;
}

void ui_list_window_init(UiListWindow *win)
{
    if (win == NULL) {
        return;
    }
    memset(win, 0, sizeof *win);
    win->filter = UI_FORMAT_FILTER_ALL;
}

bool ui_list_format_matches(UiFormatFilter filter, const char *path)
{
    AudioFormat target;
    if (path == NULL) {
        return false;
    }
    if (filter == UI_FORMAT_FILTER_ALL) {
        return true;
    }
    target = ui_list_filter_to_audio_format(filter);
    if (target == AUDIO_FORMAT_UNKNOWN) {
        return false;
    }
    return audio_format_from_path(path) == target;
}

const char *ui_list_filter_caption(UiFormatFilter filter)
{
    switch (filter) {
    case UI_FORMAT_FILTER_FLAC:
        return "FLAC";
    case UI_FORMAT_FILTER_M4A:
        return "M4A";
    case UI_FORMAT_FILTER_MP3:
        return "MP3";
    case UI_FORMAT_FILTER_WAV:
        return "WAV";
    case UI_FORMAT_FILTER_APE:
        return "APE";
    case UI_FORMAT_FILTER_AIFF:
        return "AIFF";
    case UI_FORMAT_FILTER_ALL:
    default:
        return "All";
    }
}

const char *ui_list_filter_button_caption(UiFormatFilter filter)
{
    switch (filter) {
    case UI_FORMAT_FILTER_FLAC:
        return "Fmt: FLAC";
    case UI_FORMAT_FILTER_M4A:
        return "Fmt: M4A";
    case UI_FORMAT_FILTER_MP3:
        return "Fmt: MP3";
    case UI_FORMAT_FILTER_WAV:
        return "Fmt: WAV";
    case UI_FORMAT_FILTER_APE:
        return "Fmt: APE";
    case UI_FORMAT_FILTER_AIFF:
        return "Fmt: AIFF";
    case UI_FORMAT_FILTER_ALL:
    default:
        return "Fmt: All";
    }
}

AudioFormat ui_list_filter_to_audio_format(UiFormatFilter filter)
{
    switch (filter) {
    case UI_FORMAT_FILTER_FLAC:
        return AUDIO_FORMAT_FLAC;
    case UI_FORMAT_FILTER_M4A:
        return AUDIO_FORMAT_M4A;
    case UI_FORMAT_FILTER_MP3:
        return AUDIO_FORMAT_MP3;
    case UI_FORMAT_FILTER_WAV:
        return AUDIO_FORMAT_WAV;
    case UI_FORMAT_FILTER_APE:
        return AUDIO_FORMAT_APE;
    case UI_FORMAT_FILTER_AIFF:
        return AUDIO_FORMAT_AIFF;
    case UI_FORMAT_FILTER_ALL:
    default:
        return AUDIO_FORMAT_UNKNOWN;
    }
}

UiFormatFilter ui_list_filter_from_audio_format(AudioFormat format)
{
    switch (format) {
    case AUDIO_FORMAT_FLAC:
        return UI_FORMAT_FILTER_FLAC;
    case AUDIO_FORMAT_M4A:
        return UI_FORMAT_FILTER_M4A;
    case AUDIO_FORMAT_MP3:
        return UI_FORMAT_FILTER_MP3;
    case AUDIO_FORMAT_WAV:
        return UI_FORMAT_FILTER_WAV;
    case AUDIO_FORMAT_APE:
        return UI_FORMAT_FILTER_APE;
    case AUDIO_FORMAT_AIFF:
        return UI_FORMAT_FILTER_AIFF;
    case AUDIO_FORMAT_UNKNOWN:
    default:
        return UI_FORMAT_FILTER_ALL;
    }
}

int32_t ui_list_content_height(uint32_t total_items)
{
    uint64_t height;
    if (total_items == 0U) {
        return (int32_t)UI_LIST_VIEWPORT_H;
    }
    height = (uint64_t)(total_items - 1U) * UI_LIST_ROW_PITCH + UI_LIST_ROW_HEIGHT;
    if (height < UI_LIST_VIEWPORT_H) {
        height = UI_LIST_VIEWPORT_H;
    }
    if (height > (uint64_t)INT32_MAX) {
        height = (uint64_t)INT32_MAX;
    }
    return (int32_t)height;
}

int32_t ui_list_clamp_scroll(uint32_t total_items, int32_t scroll_y)
{
    int32_t max_scroll = ui_list_content_height(total_items) - (int32_t)UI_LIST_VIEWPORT_H;
    if (max_scroll < 0) {
        max_scroll = 0;
    }
    if (scroll_y < 0) {
        return 0;
    }
    if (scroll_y > max_scroll) {
        return max_scroll;
    }
    return scroll_y;
}

void ui_list_compute_window(UiListWindow *win, uint32_t total_items, int32_t scroll_y)
{
    uint32_t top_row;
    uint32_t first;

    if (win == NULL) {
        return;
    }
    win->total_items = total_items;
    win->scroll_y = ui_list_clamp_scroll(total_items, scroll_y);
    if (total_items == 0U) {
        win->first_item = 0U;
        win->visible_count = 0U;
        return;
    }
    if (total_items <= UI_LIST_POOL_SLOTS) {
        win->first_item = 0U;
        win->visible_count = total_items;
        return;
    }
    top_row = (uint32_t)win->scroll_y / UI_LIST_ROW_PITCH;
    first = (top_row > UI_LIST_OVERSCAN_ABOVE) ? (top_row - UI_LIST_OVERSCAN_ABOVE) : 0U;
    if (first + UI_LIST_POOL_SLOTS > total_items) {
        first = total_items - UI_LIST_POOL_SLOTS;
    }
    win->first_item = first;
    win->visible_count = UI_LIST_POOL_SLOTS;
}

uint32_t ui_list_az_jump_index(int32_t rail_y, int32_t rail_height,
                               uint32_t total_items, const uint8_t *first_chars)
{
    uint32_t clamped_y;
    uint32_t target_bucket;
    uint32_t i;

    if (total_items <= 1U) {
        return 0U;
    }
    if (rail_height <= 1) {
        return (rail_y > 0) ? (total_items - 1U) : 0U;
    }
    if (rail_y < 0) {
        clamped_y = 0U;
    } else if (rail_y >= rail_height) {
        clamped_y = (uint32_t)(rail_height - 1);
    } else {
        clamped_y = (uint32_t)rail_y;
    }

    if (first_chars == NULL) {
        return (uint32_t)(((uint64_t)clamped_y * (uint64_t)(total_items - 1U)) /
                          (uint64_t)(uint32_t)(rail_height - 1));
    }

    target_bucket = (uint32_t)(((uint64_t)clamped_y * UI_LIST_AZ_BUCKETS) /
                               (uint64_t)(uint32_t)rail_height);
    if (target_bucket >= UI_LIST_AZ_BUCKETS) {
        target_bucket = UI_LIST_AZ_BUCKETS - 1U;
    }
    for (i = 0U; i < total_items; ++i) {
        if (char_to_az_bucket(first_chars[i]) >= target_bucket) {
            return i;
        }
    }
    return total_items - 1U;
}
