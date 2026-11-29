#include "player_ui.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "lvgl.h"
#include "os.h"
#include "player.h"
#include "console.h"
#include "boot_splash.h"
#include "display.h"
#include "font_pack.h"
#include "ui_artwork.h"

#define PAGE_TRACKS 8U
#define BOOT_DURATION_MS 1200U

static lv_obj_t *library_view, *now_view, *boot_view, *navigation, *screen_title;
static lv_obj_t *boot_pulse, *boot_vinyl, *boot_bar;
static lv_obj_t *library_status, *track_list, *page_text, *rescan, *previous_page, *next_page;
static lv_obj_t *track_title, *track_folder, *playback_status, *lyric_label, *cover;
static lv_obj_t *play_button, *previous_button, *next_button, *stop_button, *volume_slider, *volume_text;
static lv_draw_buf_t *cover_pixels;
static lv_image_dsc_t cover_descriptor;
static lv_image_dsc_t default_cover_descriptor;
static lv_image_dsc_t boot_vinyl_descriptor;
static FontPack font_pack;
static lv_font_t cjk_font;
static const lv_font_t *text_font;
static PlayerUiDiagnostics diagnostics;
static char last_library_warning[160];
static char notice[80];
static uint32_t notice_until;
static uint32_t page;
static uint32_t row_indices[PAGE_TRACKS];
static uint32_t last_library_generation = UINT32_MAX;
static LibraryStatus last_library_status = LIBRARY_IDLE;
static uint32_t last_library_count = UINT32_MAX;
static int32_t selected = -1;
static uint32_t lyrics_generation = UINT32_MAX;
static uint32_t cover_generation = UINT32_MAX;
static uint32_t title_drawn_generation = UINT32_MAX;
static uint32_t pending_from_generation;
static uint32_t cover_ready_at;
static uint32_t last_step_ms;
static uint32_t boot_started_ms;
static uint32_t last_boot_angle = UINT32_MAX;
static bool boot_active;
static bool pending_switch;
static bool decoding_cover;
static bool cancel_cover_decode;
static uint32_t advanced_generation;
static const TrackMetadata *visuals;
static char current_path[PLAYER_PATH_CAPACITY];
static bool initialized;

#ifdef __ICCARM__
#pragma data_alignment = 32
#else
_Alignas(LV_DRAW_BUF_ALIGN)
#endif
static uint16_t default_cover_pixels[BOOT_SPLASH_COVER_SIZE * BOOT_SPLASH_COVER_SIZE];

#ifdef __ICCARM__
#pragma data_alignment = 32
#else
_Alignas(LV_DRAW_BUF_ALIGN)
#endif
static uint16_t boot_vinyl_pixels[BOOT_SPLASH_VINYL_SIZE * BOOT_SPLASH_VINYL_SIZE];

#ifdef __ICCARM__
#pragma location = ".sdram"
#pragma data_alignment = 32
__no_init
#else
_Alignas(LV_DRAW_BUF_ALIGN)
#endif
static uint16_t draw_pixels[DISPLAY_WIDTH * 56U];

static void library_log(lv_log_level_t level, const char *message)
{
    size_t length = strlen(message);
    if (length >= sizeof last_library_warning) {
        length = sizeof last_library_warning - 1U;
    }
    memcpy(last_library_warning, message, length);
    last_library_warning[length] = '\0';
    if (level == LV_LOG_LEVEL_ERROR) {
        diagnostics.fault = 5;
    }
}

void player_ui_assert_fault(void)
{
    char fatal_line[192];
    int length;
    size_t len = 0U;
    diagnostics.fault = 3;
    audio_out_emergency_stop();
    console_enter_emergency();
    length = snprintf(fatal_line, sizeof fatal_line, "[ui-fatal] file=%s line=%lu\r\n",
                      diagnostics.assert_file != NULL ? diagnostics.assert_file : "<unknown>",
                      (unsigned long)diagnostics.assert_line);
    if (length > 0) {
        if ((size_t)length >= sizeof fatal_line) {
            len = sizeof fatal_line - 1U;
            fatal_line[len - 2U] = '\r';
            fatal_line[len - 1U] = '\n';
        } else {
            len = (size_t)length;
        }
    }
    if (length <= 0 || !console_write((const unsigned char *)fatal_line, len)) {
        diagnostics.fatal_uart_errors++;
    }
    board_fail_stop(9U);
}

void player_ui_assert_at(const char *file, uint32_t line)
{
    diagnostics.assert_file = file;
    diagnostics.assert_line = line;
    player_ui_assert_fault();
}

static bool glyph_descriptor(const lv_font_t *font, lv_font_glyph_dsc_t *descriptor,
                             uint32_t character, uint32_t next)
{
    const FontPack *pack = font->dsc;
    FontGlyph glyph;
    (void)next;
    if (!font_pack_glyph(pack, character, &glyph)) {
        diagnostics.missing_glyphs++;
        character = '?';
        if (!font_pack_glyph(pack, character, &glyph)) {
            return false;
        }
    }
    descriptor->adv_w = glyph.advance;
    descriptor->box_w = glyph.width;
    descriptor->box_h = glyph.height;
    descriptor->ofs_x = glyph.x;
    descriptor->ofs_y = glyph.y;
    descriptor->gid.index = character;
    descriptor->format = LV_FONT_GLYPH_FORMAT_A4;
    descriptor->is_placeholder = 0;
    return true;
}

static const void *glyph_bitmap(lv_font_glyph_dsc_t *descriptor, lv_draw_buf_t *buffer)
{
    const FontPack *pack = descriptor->resolved_font->dsc;
    FontGlyph glyph;
    uint32_t row;
    uint32_t pixel = 0;
    if (!font_pack_glyph(pack, descriptor->gid.index, &glyph) || glyph.width == 0 || glyph.height == 0) {
        return NULL;
    }
    if (buffer == NULL || buffer->header.stride < glyph.width ||
        buffer->data_size < buffer->header.stride * glyph.height) {
        diagnostics.fault = 4;
        return NULL;
    }
    memset(buffer->data, 0, buffer->header.stride * glyph.height);
    for (row = 0; row < glyph.height; ++row) {
        uint32_t column;
        for (column = 0; column < glyph.width; ++column, ++pixel) {
            uint32_t shift = (pixel & 1U) != 0 ? 0U : 4U;
            buffer->data[row * buffer->header.stride + column] =
                (uint8_t)(((glyph.bitmap[pixel / 2U] >> shift) & 15U) * 17U);
        }
    }
    return buffer;
}

static void flush(lv_display_t *display, const lv_area_t *area, uint8_t *pixels)
{
    if (!display_flush(area->x1, area->y1, area->x2, area->y2, (const uint16_t *)pixels)) {
        diagnostics.fault = 1;
    }
    lv_display_flush_ready(display);
}

static void touch_read(lv_indev_t *device, lv_indev_data_t *data)
{
    DisplayTouch touch = {0};
    (void)device;
    if (!display_touch(&touch)) {
        diagnostics.fault = 2;
    }
    /* Release packets have no coordinates; LVGL retains the last valid point. */
    if (touch.pressed) {
        data->point.x = touch.x;
        data->point.y = touch.y;
    }
    data->state = touch.pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

static lv_obj_t *label(lv_obj_t *parent, int32_t x, int32_t y, int32_t width, int32_t height,
                       const char *text, const lv_font_t *font)
{
    lv_obj_t *object = lv_label_create(parent);
    lv_obj_set_pos(object, x, y);
    lv_obj_set_size(object, width, height);
    lv_obj_set_style_text_font(object, font, 0);
    lv_obj_set_style_text_color(object, lv_color_hex(0xE8EEF4), 0);
    lv_obj_set_style_anim_duration(object, lv_anim_speed(62), 0);
    lv_label_set_long_mode(object, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_label_set_text(object, text);
    return object;
}

static lv_obj_t *button(lv_obj_t *parent, int32_t x, int32_t y, int32_t width, int32_t height,
                        const char *text, lv_event_cb_t callback, void *context)
{
    lv_obj_t *object = lv_button_create(parent);
    lv_obj_t *caption;
    lv_obj_set_pos(object, x, y);
    lv_obj_set_size(object, width, height);
    lv_obj_set_style_bg_color(object, lv_color_hex(0x176B72), 0);
    lv_obj_set_style_radius(object, 4, 0);
    caption = lv_label_create(object);
    lv_obj_set_style_text_font(caption, &lv_font_montserrat_16, 0);
    lv_label_set_text(caption, text);
    lv_obj_center(caption);
    lv_obj_add_event_cb(object, callback, LV_EVENT_CLICKED, context);
    return object;
}

static void set_button_text(lv_obj_t *object, const char *text)
{
    lv_obj_t *caption = lv_obj_get_child(object, 0);
    if (strcmp(lv_label_get_text(caption), text) != 0) {
        lv_label_set_text(caption, text);
    }
}

static void set_text(lv_obj_t *object, const char *text)
{
    if (strcmp(lv_label_get_text(object), text) != 0) {
        lv_label_set_text(object, text);
    }
}

static void enabled(lv_obj_t *object, bool value)
{
    if (value) {
        lv_obj_remove_state(object, LV_STATE_DISABLED);
    } else {
        lv_obj_add_state(object, LV_STATE_DISABLED);
    }
}

static void notify_result(PlayerControlResult result)
{
    if (result != PLAYER_CONTROL_OK) {
        (void)snprintf(notice, sizeof notice, "%s",
                       result == PLAYER_CONTROL_BUSY ? "Player busy; try again" : "Command unavailable");
        notice_until = lv_tick_get() + 2000U;
    }
}

static void bind_default_cover(void)
{
    lv_image_set_src(cover, &default_cover_descriptor);
    lv_obj_set_size(cover, BOOT_SPLASH_COVER_SIZE, BOOT_SPLASH_COVER_SIZE);
    lv_image_set_inner_align(cover, LV_IMAGE_ALIGN_CENTER);
    lv_image_set_scale(cover, LV_SCALE_NONE);
}

static void clear_visuals(void)
{
    if (decoding_cover) {
        cancel_cover_decode = true;
    }
    bind_default_cover();
    lv_image_cache_drop(&cover_descriptor);
    if (cover_pixels != NULL) {
        lv_draw_buf_destroy(cover_pixels);
        cover_pixels = NULL;
    }
    visuals = NULL;
    lyrics_generation = UINT32_MAX;
    cover_generation = UINT32_MAX;
    title_drawn_generation = UINT32_MAX;
    lv_label_set_text(lyric_label, "");
}

static void show_now(bool value)
{
    if (value) {
        lv_obj_add_flag(library_view, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(now_view, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(screen_title, "Now playing");
        set_button_text(navigation, "Library");
    } else {
        lv_obj_add_flag(now_view, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(library_view, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(screen_title, "Music library");
        set_button_text(navigation, "Now");
    }
}

static void navigation_event(lv_event_t *event)
{
    (void)event;
    show_now(lv_obj_has_flag(now_view, LV_OBJ_FLAG_HIDDEN));
}

static void start_track(uint32_t index)
{
    char path[PLAYER_PATH_CAPACITY];
    PlayerDiagnostics before;
    PlayerControlResult result;
    if (!player_library_path(index, path, sizeof path)) {
        notify_result(PLAYER_CONTROL_INVALID);
        return;
    }
    player_get_diagnostics(&before);
    result = player_request(PLAYER_COMMAND_PLAY, path, 0);
    notify_result(result);
    if (result == PLAYER_CONTROL_OK) {
        PlayerDiagnostics after;
        clear_visuals();
        selected = (int32_t)index;
        memcpy(current_path, path, strlen(path) + 1U);
        player_get_diagnostics(&after);
        pending_switch = after.command_pending || after.generation == before.generation;
        pending_from_generation = before.generation;
        cover_ready_at = lv_tick_get() + 80U;
        show_now(true);
    }
}

static void track_event(lv_event_t *event)
{
    const uint32_t *index = lv_event_get_user_data(event);
    start_track(*index);
}

static void control_event(lv_event_t *event)
{
    lv_obj_t *target = lv_event_get_target(event);
    PlayerDiagnostics player;
    PlayerCommand command;
    player_get_diagnostics(&player);
    if (target == previous_button) {
        if (selected > 0) start_track((uint32_t)(selected - 1));
        return;
    }
    if (target == next_button) {
        if (selected >= 0) start_track((uint32_t)(selected + 1));
        return;
    }
    if (target == stop_button) {
        command = PLAYER_COMMAND_STOP;
    } else if (player.state == PLAYER_PAUSED) {
        command = PLAYER_COMMAND_RESUME;
    } else if (player.state == PLAYER_PLAYING || player.state == PLAYER_DRAINING) {
        command = PLAYER_COMMAND_PAUSE;
    } else {
        if (selected >= 0) start_track((uint32_t)selected);
        return;
    }
    notify_result(player_request(command, NULL, 0));
}

static void volume_event(lv_event_t *event)
{
    int32_t value = lv_slider_get_value(lv_event_get_target(event));
    notify_result(player_request(PLAYER_COMMAND_VOLUME, NULL, (uint32_t)value));
}

static void rebuild_library(const PlayerLibrary *library)
{
    uint32_t row;
    char text[48];
    lv_obj_clean(track_list);
    if (page >= library->count) page = 0;
    if (library->status != LIBRARY_SCANNING) {
        for (row = 0; row < PAGE_TRACKS && page + row < library->count; ++row) {
            char path[PLAYER_PATH_CAPACITY];
            char caption[PLAYER_PATH_CAPACITY + 8U];
            char *separator;
            const char *filename;
            lv_obj_t *entry;
            lv_obj_t *entry_label;
            if (!player_library_path(page + row, path, sizeof path)) {
                continue;
            }
            separator = strrchr(path, '/');
            filename = separator != NULL ? separator + 1 : path;
            if (separator != NULL) *separator = '\0';
            (void)snprintf(caption, sizeof caption, "%s  [%s]", filename, separator != NULL ? path : "SD");
            row_indices[row] = page + row;
            entry = button(track_list, 0, (int32_t)(row * 60U), 442, 56, "",
                           track_event, &row_indices[row]);
            entry_label = lv_obj_get_child(entry, 0);
            lv_obj_set_pos(entry_label, 6, 0);
            lv_obj_set_size(entry_label, 430, 52);
            lv_obj_set_style_text_font(entry_label, text_font, 0);
            lv_obj_set_style_anim_duration(entry_label, lv_anim_speed(62), 0);
            lv_label_set_long_mode(entry_label, LV_LABEL_LONG_SCROLL_CIRCULAR);
            lv_label_set_text(entry_label, caption);
        }
    }
    (void)snprintf(text, sizeof text, "%lu / %lu", (unsigned long)(page / PAGE_TRACKS + 1U),
                   (unsigned long)(library->count == 0 ? 1U : (library->count + PAGE_TRACKS - 1U) / PAGE_TRACKS));
    lv_label_set_text(page_text, text);
    enabled(previous_page, page != 0 && library->status != LIBRARY_SCANNING);
    enabled(next_page, page + PAGE_TRACKS < library->count && library->status != LIBRARY_SCANNING);
    lv_obj_scroll_to_y(track_list, 0, LV_ANIM_OFF);
}

static void page_event(lv_event_t *event)
{
    PlayerLibrary library;
    player_get_library(&library);
    if (lv_event_get_target(event) == previous_page) {
        if (page >= PAGE_TRACKS) page -= PAGE_TRACKS;
    } else if (page + PAGE_TRACKS < library.count) {
        page += PAGE_TRACKS;
    }
    rebuild_library(&library);
}

static void rescan_event(lv_event_t *event)
{
    PlayerControlResult result;
    (void)event;
    result = player_scan_library();
    notify_result(result);
    if (result == PLAYER_CONTROL_OK) {
        selected = -1;
        page = 0;
        clear_visuals();
    }
}

static void refresh_live_status(const PlayerDiagnostics *player, const PlayerLibrary *library)
{
    char status[180];
    bool active;
    uint64_t seconds = player->sample_rate != 0 ? player->consumed_frames / player->sample_rate : 0;
    const char *state = pending_switch ? "Opening" :
                        player->state == PLAYER_PLAYING ? "Playing" :
                        player->state == PLAYER_PAUSED ? "Paused" :
                        player->state == PLAYER_DRAINING ? "Finishing" :
                        player->state == PLAYER_STARTING ? "Opening" :
                        player->state == PLAYER_ERROR ? "Error" : "Stopped";
    (void)snprintf(status, sizeof status, "%s | %02lu:%02lu", state,
                   (unsigned long)(seconds / 60U), (unsigned long)(seconds % 60U));
    if (notice[0] != '\0' && (int32_t)(notice_until - lv_tick_get()) > 0) {
        set_text(playback_status, notice);
    } else {
        set_text(playback_status, status);
    }
    active = player->state == PLAYER_PLAYING || player->state == PLAYER_DRAINING ||
             player->state == PLAYER_PAUSED;
    enabled(rescan, !active && player->state != PLAYER_STARTING && !player->command_pending &&
                    library->status != LIBRARY_SCANNING);
    enabled(play_button, selected >= 0 && !player->command_pending &&
                         player->state != PLAYER_STARTING);
    enabled(stop_button, active && !player->command_pending);
    enabled(previous_button, selected > 0);
    enabled(next_button, selected >= 0 && (uint32_t)(selected + 1) < library->count);
    set_button_text(play_button, player->state == PLAYER_PAUSED ? "Resume" :
                                 active ? "Pause" : "Play");
    (void)snprintf(status, sizeof status, "Vol %lu", (unsigned long)player->volume);
    set_text(volume_text, status);
    if (!lv_obj_has_state(volume_slider, LV_STATE_PRESSED)) {
        lv_slider_set_value(volume_slider, (int32_t)player->volume, LV_ANIM_OFF);
    }
    if (visuals != NULL) {
        if (visuals->lyrics_result == LYRICS_OK) {
            int32_t line = lyrics_current(&visuals->lyrics, player->consumed_frames,
                                          player->sample_rate);
            set_text(lyric_label, line >= 0 ?
                     visuals->lyrics.text + visuals->lyrics.lines[line].offset : "");
        } else {
            set_text(lyric_label, visuals->lyrics_result == LYRICS_EMPTY ?
                     "No lyrics" : "Lyrics unavailable");
        }
    }
}

static bool artwork_yield(void *context)
{
    uint32_t now;
    uint32_t elapsed;
    (void)context;
    if (cancel_cover_decode) {
        return false;
    }
    now = os_time_ms();
    elapsed = now - last_step_ms;
    if (elapsed >= 16U) {
        PlayerDiagnostics player;
        PlayerLibrary library;
        last_step_ms = now;
        lv_tick_inc(elapsed);
        (void)lv_timer_handler();
        diagnostics.frames++;
        if (cancel_cover_decode) {
            return false;
        }
        player_get_diagnostics(&player);
        if (player.generation != cover_generation) {
            cancel_cover_decode = true;
            return false;
        }
        player_get_library(&library);
        refresh_live_status(&player, &library);
    }
    return true;
}

static void bind_cover(uint32_t generation, const TrackMetadata *metadata)
{
    lv_draw_buf_t *decoded;
    uint32_t error = 0;
    cover_generation = generation;
    diagnostics.image_error = 0;
    decoding_cover = true;
    cancel_cover_decode = false;
    decoded = ui_artwork_decode(metadata, &error, artwork_yield, NULL);
    decoding_cover = false;
    if (cancel_cover_decode) {
        if (decoded != NULL) {
            lv_draw_buf_destroy(decoded);
        }
        return;
    }
    diagnostics.image_error = error;
    cover_pixels = decoded;
    if (cover_pixels != NULL) {
        memset(&cover_descriptor, 0, sizeof cover_descriptor);
        cover_descriptor.header = cover_pixels->header;
        cover_descriptor.data_size = cover_pixels->data_size;
        cover_descriptor.data = cover_pixels->data;
        lv_image_set_src(cover, &cover_descriptor);
        lv_obj_set_size(cover, BOOT_SPLASH_COVER_SIZE, BOOT_SPLASH_COVER_SIZE);
        lv_image_set_inner_align(cover, LV_IMAGE_ALIGN_CENTER);
        lv_image_set_scale(cover, BOOT_SPLASH_COVER_SIZE * LV_SCALE_NONE /
                            (cover_pixels->header.w > cover_pixels->header.h ?
                             cover_pixels->header.w : cover_pixels->header.h));
    } else {
        bind_default_cover();
    }
}

static void update_boot_overlay(const PlayerLibrary *library)
{
    uint32_t elapsed;
    uint32_t angle;
    uint32_t phase;
    uint32_t pulse_size;
    uint32_t pulse_opa;
    int32_t progress;
    if (!boot_active) {
        return;
    }
    elapsed = lv_tick_get() - boot_started_ms;
    if (elapsed >= BOOT_DURATION_MS && library->status != LIBRARY_SCANNING) {
        boot_active = false;
        lv_obj_add_flag(boot_view, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    angle = ((elapsed * 180U) / 1000U) % 360U;
    if (angle != last_boot_angle) {
        boot_splash_render_vinyl(boot_vinyl_pixels, BOOT_SPLASH_VINYL_SIZE, angle, false);
        last_boot_angle = angle;
        lv_obj_invalidate(boot_vinyl);
    }
    phase = elapsed % 800U;
    pulse_size = BOOT_SPLASH_VINYL_SIZE + (phase * 26U) / 800U;
    pulse_opa = 180U - (phase * 180U) / 800U;
    lv_obj_set_size(boot_pulse, (int32_t)pulse_size, (int32_t)pulse_size);
    lv_obj_set_pos(boot_pulse,
                   (int32_t)(DISPLAY_WIDTH / 2U - pulse_size / 2U),
                   (int32_t)(86U - pulse_size / 2U));
    lv_obj_set_style_border_opa(boot_pulse, (lv_opa_t)pulse_opa, 0);
    progress = elapsed < BOOT_DURATION_MS ?
               (int32_t)(8U + (elapsed * 84U) / BOOT_DURATION_MS) :
               (library->status == LIBRARY_SCANNING ? 92 : 100);
    lv_bar_set_value(boot_bar, progress, LV_ANIM_OFF);
}

static void update(void)
{
    PlayerDiagnostics player;
    PlayerLibrary library;
    const TrackMetadata *metadata;
    char status[180];
    bool should_decode_cover = false;
    player_get_diagnostics(&player);
    player_get_library(&library);
    if (pending_switch && !player.command_pending &&
        player.generation != pending_from_generation) {
        pending_switch = false;
    }
    if (library.generation != last_library_generation || library.status != last_library_status ||
        (library.status != LIBRARY_SCANNING && library.count != last_library_count)) {
        rebuild_library(&library);
        last_library_generation = library.generation;
        last_library_status = library.status;
        last_library_count = library.count;
    }
    (void)snprintf(status, sizeof status, "%s%lu tracks%s",
                   diagnostics.font_result != FONT_PACK_OK ? "CJK font missing | " : "",
                   (unsigned long)library.count,
                   library.status == LIBRARY_SCANNING ? " | scanning..." :
                   library.status == LIBRARY_LIMIT ? " | library limit reached" :
                   library.status == LIBRARY_ERROR ? " | SD scan error" :
                   library.status == LIBRARY_EMPTY ? " | no MP3 files" : "");
    set_text(library_status, status);
    if (player.completed && player.state == PLAYER_STOPPED && !player.command_pending &&
        !pending_switch && selected >= 0 && player.generation != advanced_generation) {
        advanced_generation = player.generation;
        if ((uint32_t)(selected + 1) < library.count) {
            start_track((uint32_t)(selected + 1));
            return;
        }
    }
    if (current_path[0] != '\0') {
        const char *separator = strrchr(current_path, '/');
        char folder[PLAYER_PATH_CAPACITY];
        size_t bytes = separator != NULL ? (size_t)(separator - current_path) : 0U;
        memcpy(folder, current_path, bytes);
        folder[bytes] = '\0';
        set_text(track_title, separator != NULL ? separator + 1 : current_path);
        set_text(track_folder, folder);
    }
    metadata = (!pending_switch && !player.command_pending) ? player_get_metadata() : NULL;
    if (selected >= 0 && metadata != NULL) {
        if (player.generation != lyrics_generation) {
            visuals = metadata;
            lyrics_generation = player.generation;
            diagnostics.image_error = 0;
            if (metadata->picture_result != METADATA_READY) {
                cover_generation = player.generation;
            }
        }
        if (player.generation != cover_generation &&
            metadata->picture_result == METADATA_READY &&
            title_drawn_generation == player.generation &&
            player.state != PLAYER_STARTING &&
            (int32_t)(lv_tick_get() - cover_ready_at) >= 0) {
            should_decode_cover = true;
        }
    }
    refresh_live_status(&player, &library);
    update_boot_overlay(&library);
    if (!pending_switch && !player.command_pending && selected >= 0) {
        title_drawn_generation = player.generation;
    }
    if (should_decode_cover) {
        bind_cover(player.generation, metadata);
    }
}

bool player_ui_init(const uint8_t *font_data, size_t font_bytes)
{
    lv_display_t *display;
    lv_indev_t *input;
    lv_obj_t *root;
    lv_init();
    lv_log_register_print_cb(library_log);
    display = lv_display_create(DISPLAY_WIDTH, DISPLAY_HEIGHT);
    lv_display_set_color_format(display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(display, draw_pixels, NULL, sizeof draw_pixels, LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(display, flush);
    input = lv_indev_create();
    lv_indev_set_type(input, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(input, touch_read);
    diagnostics.font_result = (uint32_t)font_pack_open(font_data, font_bytes, &font_pack);
    text_font = &lv_font_montserrat_24;
    if (diagnostics.font_result == FONT_PACK_OK) {
        cjk_font.get_glyph_dsc = glyph_descriptor;
        cjk_font.get_glyph_bitmap = glyph_bitmap;
        cjk_font.line_height = font_pack.line_height;
        cjk_font.base_line = font_pack.baseline;
        cjk_font.dsc = &font_pack;
        text_font = &cjk_font;
        diagnostics.glyphs = font_pack.glyphs;
    }
    root = lv_screen_active();
    lv_obj_set_style_bg_color(root, lv_color_hex(0x101B27), 0);
    lv_obj_set_style_text_font(root, &lv_font_montserrat_16, 0);
    screen_title = label(root, 12, 4, 300, 28, "Music library", &lv_font_montserrat_20);
    navigation = button(root, 374, 2, 98, 30, "Now", navigation_event, NULL);
    library_view = lv_obj_create(root);
    now_view = lv_obj_create(root);
    lv_obj_set_pos(library_view, 0, 36);
    lv_obj_set_pos(now_view, 0, 36);
    lv_obj_set_size(library_view, 480, 236);
    lv_obj_set_size(now_view, 480, 236);
    lv_obj_set_style_pad_all(library_view, 0, 0);
    lv_obj_set_style_pad_all(now_view, 0, 0);
    lv_obj_set_style_border_width(library_view, 0, 0);
    lv_obj_set_style_border_width(now_view, 0, 0);
    lv_obj_set_style_bg_color(library_view, lv_color_hex(0x101B27), 0);
    lv_obj_set_style_bg_color(now_view, lv_color_hex(0x101B27), 0);
    lv_obj_remove_flag(library_view, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(now_view, LV_OBJ_FLAG_SCROLLABLE);
    library_status = label(library_view, 12, 2, 456, 22, "", &lv_font_montserrat_16);
    track_list = lv_obj_create(library_view);
    lv_obj_set_pos(track_list, 8, 26);
    lv_obj_set_size(track_list, 464, 166);
    lv_obj_set_style_pad_all(track_list, 4, 0);
    lv_obj_set_style_bg_color(track_list, lv_color_hex(0x152636), 0);
    lv_obj_set_scroll_dir(track_list, LV_DIR_VER);
    rescan = button(library_view, 8, 200, 88, 30, "Rescan", rescan_event, NULL);
    previous_page = button(library_view, 108, 200, 78, 30, "Back", page_event, NULL);
    page_text = label(library_view, 200, 204, 94, 24, "", &lv_font_montserrat_16);
    next_page = button(library_view, 304, 200, 78, 30, "More", page_event, NULL);
    boot_splash_render_vinyl(default_cover_pixels, BOOT_SPLASH_COVER_SIZE, 45U, true);
    memset(&default_cover_descriptor, 0, sizeof default_cover_descriptor);
    default_cover_descriptor.header.magic = LV_IMAGE_HEADER_MAGIC;
    default_cover_descriptor.header.cf = LV_COLOR_FORMAT_RGB565;
    default_cover_descriptor.header.w = BOOT_SPLASH_COVER_SIZE;
    default_cover_descriptor.header.h = BOOT_SPLASH_COVER_SIZE;
    default_cover_descriptor.header.stride = BOOT_SPLASH_COVER_SIZE * sizeof(uint16_t);
    default_cover_descriptor.data_size = sizeof default_cover_pixels;
    default_cover_descriptor.data = (const uint8_t *)default_cover_pixels;

    boot_splash_render_vinyl(boot_vinyl_pixels, BOOT_SPLASH_VINYL_SIZE, 0U, false);
    memset(&boot_vinyl_descriptor, 0, sizeof boot_vinyl_descriptor);
    boot_vinyl_descriptor.header.magic = LV_IMAGE_HEADER_MAGIC;
    boot_vinyl_descriptor.header.cf = LV_COLOR_FORMAT_RGB565;
    boot_vinyl_descriptor.header.w = BOOT_SPLASH_VINYL_SIZE;
    boot_vinyl_descriptor.header.h = BOOT_SPLASH_VINYL_SIZE;
    boot_vinyl_descriptor.header.stride = BOOT_SPLASH_VINYL_SIZE * sizeof(uint16_t);
    boot_vinyl_descriptor.data_size = sizeof boot_vinyl_pixels;
    boot_vinyl_descriptor.data = (const uint8_t *)boot_vinyl_pixels;

    cover = lv_image_create(now_view);
    lv_obj_set_pos(cover, 10, 10);
    bind_default_cover();
    track_title = label(now_view, 122, 6, 346, 46, "Select a track", text_font);
    track_folder = label(now_view, 122, 52, 346, 46, "", text_font);
    playback_status = label(now_view, 122, 100, 346, 24, "Stopped", &lv_font_montserrat_16);
    lyric_label = label(now_view, 12, 125, 456, 46, "", text_font);
    lv_obj_set_style_text_color(lyric_label, lv_color_hex(0x58DBCA), 0);
    previous_button = button(now_view, 12, 176, 72, 34, "Previous", control_event, NULL);
    play_button = button(now_view, 90, 176, 110, 34, "Play", control_event, NULL);
    next_button = button(now_view, 206, 176, 72, 34, "Next", control_event, NULL);
    stop_button = button(now_view, 284, 176, 72, 34, "Stop", control_event, NULL);
    volume_text = label(now_view, 366, 183, 104, 24, "Vol 40", &lv_font_montserrat_16);
    volume_slider = lv_slider_create(now_view);
    lv_obj_set_pos(volume_slider, 20, 218);
    lv_obj_set_size(volume_slider, 440, 6);
    lv_slider_set_range(volume_slider, 0, 100);
    lv_obj_add_event_cb(volume_slider, volume_event, LV_EVENT_VALUE_CHANGED, NULL);

    boot_view = lv_obj_create(root);
    lv_obj_set_pos(boot_view, 0, 0);
    lv_obj_set_size(boot_view, DISPLAY_WIDTH, DISPLAY_HEIGHT);
    lv_obj_set_style_pad_all(boot_view, 0, 0);
    lv_obj_set_style_border_width(boot_view, 0, 0);
    lv_obj_set_style_radius(boot_view, 0, 0);
    lv_obj_set_style_bg_color(boot_view, lv_color_hex(0x101B27), 0);
    lv_obj_remove_flag(boot_view, LV_OBJ_FLAG_SCROLLABLE);
    boot_pulse = lv_obj_create(boot_view);
    lv_obj_set_style_bg_opa(boot_pulse, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(boot_pulse, 2, 0);
    lv_obj_set_style_border_color(boot_pulse, lv_color_hex(0x58DBCA), 0);
    lv_obj_set_style_radius(boot_pulse, LV_RADIUS_CIRCLE, 0);
    lv_obj_remove_flag(boot_pulse, LV_OBJ_FLAG_SCROLLABLE);
    boot_vinyl = lv_image_create(boot_view);
    lv_obj_set_pos(boot_vinyl,
                   (int32_t)(DISPLAY_WIDTH / 2U - BOOT_SPLASH_VINYL_SIZE / 2U),
                   (int32_t)(86U - BOOT_SPLASH_VINYL_SIZE / 2U));
    lv_obj_set_size(boot_vinyl, BOOT_SPLASH_VINYL_SIZE, BOOT_SPLASH_VINYL_SIZE);
    lv_image_set_src(boot_vinyl, &boot_vinyl_descriptor);
    {
        lv_obj_t *boot_title = lv_label_create(boot_view);
        lv_obj_t *boot_subtitle = lv_label_create(boot_view);
        lv_obj_set_style_text_font(boot_title, &lv_font_montserrat_24, 0);
        lv_obj_set_style_text_color(boot_title, lv_color_hex(0xFFFFFF), 0);
        lv_obj_set_style_text_letter_space(boot_title, 4, 0);
        lv_label_set_text(boot_title, "SY-RTOS");
        lv_obj_align(boot_title, LV_ALIGN_TOP_MID, 0, 138);

        lv_obj_set_style_text_font(boot_subtitle, &lv_font_montserrat_16, 0);
        lv_obj_set_style_text_color(boot_subtitle, lv_color_hex(0x7DA2BA), 0);
        lv_obj_set_style_text_letter_space(boot_subtitle, 2, 0);
        lv_label_set_text(boot_subtitle, "DIGITAL AUDIO PLAYER");
        lv_obj_align(boot_subtitle, LV_ALIGN_TOP_MID, 0, 170);
    }
    boot_bar = lv_bar_create(boot_view);
    lv_obj_set_pos(boot_bar, (int32_t)(DISPLAY_WIDTH / 2U - 100U), 204);
    lv_obj_set_size(boot_bar, 200, 6);
    lv_bar_set_range(boot_bar, 0, 100);
    lv_obj_set_style_bg_color(boot_bar, lv_color_hex(0x1A2D3F), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(boot_bar, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(boot_bar, lv_color_hex(0x176B72), LV_PART_INDICATOR);
    lv_obj_set_style_bg_grad_color(boot_bar, lv_color_hex(0x58DBCA), LV_PART_INDICATOR);
    lv_obj_set_style_bg_grad_dir(boot_bar, LV_GRAD_DIR_HOR, LV_PART_INDICATOR);
    boot_started_ms = lv_tick_get();
    last_boot_angle = 0U;
    boot_active = true;

    show_now(false);
    initialized = true;
    update();
    return true;
}

void player_ui_step(uint32_t elapsed_ms)
{
    assert(initialized);
    last_step_ms = os_time_ms();
    lv_tick_inc(elapsed_ms);
    (void)lv_timer_handler();
    update();
    diagnostics.frames++;
}

void player_ui_task(void *argument)
{
    size_t capacity;
    const uint8_t *font;
    uint32_t previous;
    (void)argument;
    font = display_font_memory(&capacity);
    if (!player_ui_init(font, capacity)) {
        player_ui_assert_fault();
    }
    notify_result(player_scan_library());
    previous = os_time_ms();
    for (;;) {
        uint32_t now = os_time_ms();
        uint32_t frame_ms;
        player_ui_step(now - previous);
        previous = last_step_ms;
        frame_ms = os_time_ms() - last_step_ms;
        os_delay_ms(frame_ms < 16U ? 16U - frame_ms : 2U);
    }
}

void player_ui_get_diagnostics(PlayerUiDiagnostics *snapshot)
{
    assert(snapshot != NULL);
    *snapshot = diagnostics;
}
