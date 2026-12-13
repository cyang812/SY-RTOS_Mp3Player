#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "ui_list_window.h"

static void test_init_and_zero_items(void)
{
    UiListWindow win;
    uint32_t i;

    ui_list_window_init(NULL);
    memset(&win, 0xA5, sizeof win);
    ui_list_window_init(&win);

    assert(win.total_items == 0U);
    assert(win.first_item == 0U);
    assert(win.visible_count == 0U);
    assert(win.scroll_y == 0);
    assert(win.filter == UI_FORMAT_FILTER_ALL);
    assert(UI_LIST_BROWSER_TABS == 5U);
    for (i = 0U; i < UI_LIST_BROWSER_TABS; ++i) {
        assert(win.saved_scroll_y[i] == 0);
    }

    /* Empty library or empty format filter clamps cleanly to 0 with viewport spacer height. */
    assert(ui_list_content_height(0U) == (int32_t)UI_LIST_VIEWPORT_H);
    assert(ui_list_clamp_scroll(0U, 0) == 0);
    assert(ui_list_clamp_scroll(0U, 500) == 0);
    assert(ui_list_clamp_scroll(0U, -100) == 0);

    ui_list_compute_window(NULL, 0U, 0);
    ui_list_compute_window(&win, 0U, 500);
    assert(win.total_items == 0U);
    assert(win.first_item == 0U);
    assert(win.visible_count == 0U);
    assert(win.scroll_y == 0);

    ui_list_compute_window(&win, 0U, -42);
    assert(win.scroll_y == 0 && win.visible_count == 0U && win.first_item == 0U);
}

static void test_256_item_window_recycling(void)
{
    UiListWindow win;
    int32_t max_scroll;
    int32_t y;

    ui_list_window_init(&win);

    /* Small list fitting inside viewport has zero scrollable overflow. */
    assert(ui_list_content_height(1U) == (int32_t)UI_LIST_VIEWPORT_H);
    assert(ui_list_content_height(3U) == (int32_t)UI_LIST_VIEWPORT_H);
    assert(ui_list_clamp_scroll(3U, 80) == 0);
    ui_list_compute_window(&win, 3U, 80);
    assert(win.scroll_y == 0 && win.first_item == 0U && win.visible_count == 3U);

    /* 4 items exceed viewport by 50 px (3*54 + 48 - 160 = 50). */
    assert(ui_list_content_height(4U) == 210);
    assert(ui_list_clamp_scroll(4U, 999) == 50);

    /* 256-item list at scroll_y = 0. */
    max_scroll = ui_list_content_height(256U) - (int32_t)UI_LIST_VIEWPORT_H;
    assert(max_scroll > 5400);

    ui_list_compute_window(&win, 256U, 0);
    assert(win.total_items == 256U);
    assert(win.scroll_y == 0);
    assert(win.first_item == 0U);
    assert(win.visible_count > 0U && win.visible_count <= UI_LIST_POOL_SLOTS);
    assert(win.first_item + win.visible_count <= 256U);

    /* Negative scroll clamps to 0. */
    ui_list_compute_window(&win, 256U, -200);
    assert(win.scroll_y == 0 && win.first_item == 0U);

    /* scroll_y = 5400 (item 100). */
    ui_list_compute_window(&win, 256U, 5400);
    assert(win.scroll_y == 5400);
    assert(win.visible_count > 0U && win.visible_count <= UI_LIST_POOL_SLOTS);
    assert(win.first_item <= 100U && 100U < win.first_item + win.visible_count);
    assert(win.first_item + win.visible_count <= 256U);

    /* scroll_y = 99999 clamps cleanly to last page. */
    ui_list_compute_window(&win, 256U, 99999);
    assert(win.scroll_y == max_scroll);
    assert(win.visible_count > 0U && win.visible_count <= UI_LIST_POOL_SLOTS);
    assert(win.first_item + win.visible_count == 256U);

    /* Sweep entire 256-item scroll range and verify invariants everywhere. */
    for (y = -50; y <= max_scroll + 100; y += 137) {
        uint32_t top_item;
        ui_list_compute_window(&win, 256U, y);
        assert(win.scroll_y >= 0 && win.scroll_y <= max_scroll);
        assert(win.visible_count == UI_LIST_POOL_SLOTS);
        assert(win.first_item + win.visible_count <= 256U);
        top_item = (uint32_t)win.scroll_y / UI_LIST_ROW_PITCH;
        assert(win.first_item <= top_item && top_item < win.first_item + win.visible_count);
    }

    /* 1024-item library window clamping & recycling. */
    max_scroll = ui_list_content_height(1024U) - (int32_t)UI_LIST_VIEWPORT_H;
    assert(max_scroll == (int32_t)(1023U * UI_LIST_ROW_PITCH + UI_LIST_ROW_HEIGHT - UI_LIST_VIEWPORT_H));
    ui_list_compute_window(&win, 1024U, 999999);
    assert(win.scroll_y == max_scroll);
    assert(win.visible_count == UI_LIST_POOL_SLOTS);
    assert(win.first_item + win.visible_count == 1024U);
}

static void test_format_filter_matching_and_captions(void)
{
    assert(UI_FORMAT_FILTER_COUNT == 7U);
    assert(strcmp(ui_list_filter_caption(UI_FORMAT_FILTER_ALL), "All") == 0);
    assert(strcmp(ui_list_filter_caption(UI_FORMAT_FILTER_FLAC), "FLAC") == 0);
    assert(strcmp(ui_list_filter_caption(UI_FORMAT_FILTER_M4A), "M4A") == 0);
    assert(strcmp(ui_list_filter_caption(UI_FORMAT_FILTER_MP3), "MP3") == 0);
    assert(strcmp(ui_list_filter_caption(UI_FORMAT_FILTER_WAV), "WAV") == 0);
    assert(strcmp(ui_list_filter_caption(UI_FORMAT_FILTER_APE), "APE") == 0);
    assert(strcmp(ui_list_filter_caption(UI_FORMAT_FILTER_AIFF), "AIFF") == 0);

    assert(strcmp(ui_list_filter_button_caption(UI_FORMAT_FILTER_ALL), "Fmt: All") == 0);
    assert(strcmp(ui_list_filter_button_caption(UI_FORMAT_FILTER_FLAC), "Fmt: FLAC") == 0);
    assert(strcmp(ui_list_filter_button_caption(UI_FORMAT_FILTER_M4A), "Fmt: M4A") == 0);
    assert(strcmp(ui_list_filter_button_caption(UI_FORMAT_FILTER_MP3), "Fmt: MP3") == 0);
    assert(strcmp(ui_list_filter_button_caption(UI_FORMAT_FILTER_WAV), "Fmt: WAV") == 0);
    assert(strcmp(ui_list_filter_button_caption(UI_FORMAT_FILTER_APE), "Fmt: APE") == 0);
    assert(strcmp(ui_list_filter_button_caption(UI_FORMAT_FILTER_AIFF), "Fmt: AIFF") == 0);

    assert(ui_list_filter_to_audio_format(UI_FORMAT_FILTER_ALL) == AUDIO_FORMAT_UNKNOWN);
    assert(ui_list_filter_to_audio_format(UI_FORMAT_FILTER_FLAC) == AUDIO_FORMAT_FLAC);
    assert(ui_list_filter_to_audio_format(UI_FORMAT_FILTER_M4A) == AUDIO_FORMAT_M4A);
    assert(ui_list_filter_to_audio_format(UI_FORMAT_FILTER_MP3) == AUDIO_FORMAT_MP3);
    assert(ui_list_filter_to_audio_format(UI_FORMAT_FILTER_WAV) == AUDIO_FORMAT_WAV);
    assert(ui_list_filter_to_audio_format(UI_FORMAT_FILTER_APE) == AUDIO_FORMAT_APE);
    assert(ui_list_filter_to_audio_format(UI_FORMAT_FILTER_AIFF) == AUDIO_FORMAT_AIFF);

    assert(ui_list_filter_from_audio_format(AUDIO_FORMAT_UNKNOWN) == UI_FORMAT_FILTER_ALL);
    assert(ui_list_filter_from_audio_format(AUDIO_FORMAT_FLAC) == UI_FORMAT_FILTER_FLAC);
    assert(ui_list_filter_from_audio_format(AUDIO_FORMAT_M4A) == UI_FORMAT_FILTER_M4A);
    assert(ui_list_filter_from_audio_format(AUDIO_FORMAT_MP3) == UI_FORMAT_FILTER_MP3);
    assert(ui_list_filter_from_audio_format(AUDIO_FORMAT_WAV) == UI_FORMAT_FILTER_WAV);
    assert(ui_list_filter_from_audio_format(AUDIO_FORMAT_APE) == UI_FORMAT_FILTER_APE);
    assert(ui_list_filter_from_audio_format(AUDIO_FORMAT_AIFF) == UI_FORMAT_FILTER_AIFF);

    /* ALL matches every valid audio path including M4A and APE. */
    assert(ui_list_format_matches(UI_FORMAT_FILTER_ALL, "0:/a.flac"));
    assert(ui_list_format_matches(UI_FORMAT_FILTER_ALL, "0:/a.mp3"));
    assert(ui_list_format_matches(UI_FORMAT_FILTER_ALL, "0:/a.wav"));
    assert(ui_list_format_matches(UI_FORMAT_FILTER_ALL, "0:/a.aiff"));
    assert(ui_list_format_matches(UI_FORMAT_FILTER_ALL, "0:/a.m4a"));
    assert(ui_list_format_matches(UI_FORMAT_FILTER_ALL, "0:/a.ape"));
    assert(!ui_list_format_matches(UI_FORMAT_FILTER_ALL, NULL));

    /* FLAC matches .flac case-insensitively and rejects all other codecs. */
    assert(ui_list_format_matches(UI_FORMAT_FILTER_FLAC, "0:/a.flac"));
    assert(ui_list_format_matches(UI_FORMAT_FILTER_FLAC, "0:/A.FLAC"));
    assert(!ui_list_format_matches(UI_FORMAT_FILTER_FLAC, "0:/a.mp3"));
    assert(!ui_list_format_matches(UI_FORMAT_FILTER_FLAC, "0:/a.wav"));
    assert(!ui_list_format_matches(UI_FORMAT_FILTER_FLAC, "0:/a.aiff"));
    assert(!ui_list_format_matches(UI_FORMAT_FILTER_FLAC, "0:/a.m4a"));
    assert(!ui_list_format_matches(UI_FORMAT_FILTER_FLAC, "0:/a.ape"));
    assert(!ui_list_format_matches(UI_FORMAT_FILTER_FLAC, NULL));

    /* M4A / MP3 / WAV / APE / AIFF match their respective formats cleanly. */
    assert(ui_list_format_matches(UI_FORMAT_FILTER_M4A, "0:/live/track.m4a"));
    assert(ui_list_format_matches(UI_FORMAT_FILTER_M4A, "0:/live/TRACK.M4A"));
    assert(!ui_list_format_matches(UI_FORMAT_FILTER_M4A, "0:/live/track.mp3"));

    assert(ui_list_format_matches(UI_FORMAT_FILTER_MP3, "0:/track.MP3"));
    assert(!ui_list_format_matches(UI_FORMAT_FILTER_MP3, "0:/track.flac"));

    assert(ui_list_format_matches(UI_FORMAT_FILTER_WAV, "0:/SFX/chime.wav"));
    assert(!ui_list_format_matches(UI_FORMAT_FILTER_WAV, "0:/SFX/chime.mp3"));

    assert(ui_list_format_matches(UI_FORMAT_FILTER_APE, "0:/lossless/monkey.ape"));
    assert(ui_list_format_matches(UI_FORMAT_FILTER_APE, "0:/lossless/MONKEY.APE"));
    assert(!ui_list_format_matches(UI_FORMAT_FILTER_APE, "0:/lossless/monkey.flac"));

    assert(ui_list_format_matches(UI_FORMAT_FILTER_AIFF, "0:/studio.aif"));
    assert(ui_list_format_matches(UI_FORMAT_FILTER_AIFF, "0:/studio.AIFF"));
    assert(!ui_list_format_matches(UI_FORMAT_FILTER_AIFF, "0:/studio.wav"));

    assert(!ui_list_format_matches(UI_FORMAT_FILTER_COUNT, "0:/a.mp3"));
}

static void test_az_jump_index(void)
{
    static const uint8_t initials[5] = { 'A', 'A', 'B', 'M', 'Z' };
    static const uint8_t no_z[3] = { 'A', 'B', 'M' };
    static const uint8_t with_non_ascii[4] = { 0U, 'A', 'M', 'Z' };
    /* Use rail_height = 270 so each of the 27 buckets is 10 px:
     * bucket 0 ('#') = 0..9, 1 ('A') = 10..19, 2 ('B') = 20..29,
     * 7 ('G') = 70..79, 13 ('M') = 130..139, 26 ('Z') = 260..269. */
    assert(ui_list_az_jump_index(0, 270, 0U, initials) == 0U);
    assert(ui_list_az_jump_index(5, 270, 5U, initials) == 0U);      /* '#' -> 0 */
    assert(ui_list_az_jump_index(-20, 270, 5U, initials) == 0U);    /* clamp < 0 -> '#' -> 0 */
    assert(ui_list_az_jump_index(15, 270, 5U, initials) == 0U);     /* 'A' -> 0 */
    assert(ui_list_az_jump_index(25, 270, 5U, initials) == 2U);     /* 'B' -> 2 */
    assert(ui_list_az_jump_index(75, 270, 5U, initials) == 3U);     /* absent 'G' -> 3 ('M') */
    assert(ui_list_az_jump_index(135, 270, 5U, initials) == 3U);    /* 'M' -> 3 */
    assert(ui_list_az_jump_index(265, 270, 5U, initials) == 4U);    /* 'Z' -> 4 */
    assert(ui_list_az_jump_index(999, 270, 5U, initials) == 4U);    /* past 'Z' -> 4 */

    /* Absent trailing letters clamp cleanly to total_items - 1. */
    assert(ui_list_az_jump_index(265, 270, 3U, no_z) == 2U);

    /* Non-ASCII / numeric bucket 0 matches '#' and skips to 'A' for bucket 1. */
    assert(ui_list_az_jump_index(0, 270, 4U, with_non_ascii) == 0U);
    assert(ui_list_az_jump_index(15, 270, 4U, with_non_ascii) == 1U);

    /* NULL first_chars uses proportional mapping (rail_y * (total - 1)) / (rail_h - 1). */
    assert(ui_list_az_jump_index(0, 168, 20U, NULL) == 0U);
    assert(ui_list_az_jump_index(167, 168, 20U, NULL) == 19U);
    assert(ui_list_az_jump_index(84, 168, 20U, NULL) == (84U * 19U) / 167U);
    assert(ui_list_az_jump_index(500, 168, 20U, NULL) == 19U);
    assert(ui_list_az_jump_index(-10, 168, 20U, NULL) == 0U);
    assert(ui_list_az_jump_index(50, 168, 1U, NULL) == 0U);
}

int main(void)
{
    test_init_and_zero_items();
    test_256_item_window_recycling();
    test_format_filter_matching_and_captions();
    test_az_jump_index();
    puts("PASS: ui_list_window recycling, clamping, format filter, and A-Z jump index");
    return 0;
}
