#include <assert.h>
#include <stdbool.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lvgl.h"
#include "os.h"
#include "console.h"
#include "player.h"
#include "player_ui.h"
#include "boot_splash.h"
#include "display.h"
#include "ui_artwork.h"
#include "cover_fixture.h"

static PlayerDiagnostics player = {PLAYER_STOPPED};
static PlayerLibrary library = {LIBRARY_READY, 3, 0, 1};
static TrackMetadata metadata;
static DisplayTouch input;
static bool lift_release;
static uint16_t framebuffer[DISPLAY_WIDTH * DISPLAY_HEIGHT];
static char selected_path[PLAYER_PATH_CAPACITY];
static uint32_t flush_count;
static uint32_t max_flush_rows;
static bool simulate_pending_switch;
static uint32_t simulated_os_ms;
static uint32_t os_tick_step_on_read;
static uint32_t auto_release_reads;
static uint32_t test_yield_calls;
static uint32_t test_cancel_at;
static uint32_t seek_calls;
static uint32_t last_seek_ms;

static bool count_artwork_yield(void *context)
{
    uint32_t *counter = context;
    (*counter)++;
    return test_cancel_at == 0U || *counter < test_cancel_at;
}
static jmp_buf fatal_return;
static bool expected_fatal;
static uint32_t fatal_code;
static uint32_t emergency_stops;
static uint32_t emergency_consoles;
static uint32_t console_write_calls;
static bool fail_console_write;
static char fatal_output[256];
static size_t fatal_output_len;
static const char *const paths[] = {
    "0:/Music/\xE4\xB8\xAD\xE6\x96\x87.mp3", "0:/Album/another.mp3", "0:/z.mp3"
};

static uint32_t selected_track_index(void)
{
    uint32_t i;
    for (i = 0U; i < 3U; ++i) {
        if (strcmp(selected_path, paths[i]) == 0) {
            return i;
        }
    }
    assert(false);
    return 0U;
}

void player_get_diagnostics(PlayerDiagnostics *snapshot) { *snapshot = player; }
void player_get_library(PlayerLibrary *snapshot) { *snapshot = library; }
const TrackMetadata *player_get_metadata(void) { return &metadata; }
PlayerControlResult player_scan_library(void) { return PLAYER_CONTROL_OK; }

bool player_library_path(uint32_t index, char *path, size_t capacity)
{
    if (index >= 3 || strlen(paths[index]) >= capacity) return false;
    memcpy(path, paths[index], strlen(paths[index]) + 1);
    return true;
}

PlayerControlResult player_request(PlayerCommand command, const char *path, uint32_t value)
{
    if (command == PLAYER_COMMAND_PLAY) {
        assert(path != NULL);
        strcpy_s(selected_path, sizeof selected_path, path);
        if (simulate_pending_switch) {
            player.command_pending = true;
        } else {
            player.command_pending = false;
            player.state = PLAYER_PLAYING;
            player.generation++;
            player.sample_rate = 44100;
            player.duration_ms = 180000U;
            player.seekable = true;
            player.completed = false;
            player.consumed_frames = 0;
        }
    } else if (command == PLAYER_COMMAND_PAUSE) {
        player.state = PLAYER_PAUSED;
    } else if (command == PLAYER_COMMAND_RESUME) {
        player.state = PLAYER_PLAYING;
    } else if (command == PLAYER_COMMAND_STOP) {
        player.state = PLAYER_STOPPED;
        player.completed = false;
    } else if (command == PLAYER_COMMAND_VOLUME) {
        assert(value <= 100);
        player.volume = value;
    } else if (command == PLAYER_COMMAND_SEEK) {
        assert(path == NULL && player.seekable);
        seek_calls++;
        last_seek_ms = value;
        if (simulate_pending_switch) {
            /* Simulate hardware async seek: command_pending cleared by audio task while seeking is in progress. */
            player.command_pending = false;
            player.seeking = true;
        } else {
            player.consumed_frames = ((uint64_t)value * player.sample_rate) / 1000ULL;
        }
    }
    return PLAYER_CONTROL_OK;
}

bool display_flush(int32_t x1, int32_t y1, int32_t x2, int32_t y2, const uint16_t *pixels)
{
    int32_t y;
    uint32_t rows = (uint32_t)(y2 - y1 + 1);
    flush_count++;
    if (rows > max_flush_rows) {
        max_flush_rows = rows;
    }
    assert(x1 >= 0 && y1 >= 0 && x2 < (int32_t)DISPLAY_WIDTH && y2 < (int32_t)DISPLAY_HEIGHT);
    for (y = y1; y <= y2; ++y) {
        memcpy(framebuffer + (size_t)y * DISPLAY_WIDTH + x1, pixels, (size_t)(x2-x1+1) * 2);
        pixels += x2-x1+1;
    }
    return true;
}

bool display_touch(DisplayTouch *touch)
{
    uint8_t packet[5] = {
        input.pressed ? 1U : 0U,
        (uint8_t)(input.y >> 8), (uint8_t)input.y,
        (uint8_t)(input.x >> 8), (uint8_t)input.x
    };
    if (!input.pressed && lift_release) {
        packet[0] = 1U;
        packet[1] |= 0x40U;
    }
    return display_decode_touch(packet, touch);
}
void display_get_diagnostics(DisplayDiagnostics *snapshot) { memset(snapshot, 0, sizeof *snapshot); }
const uint8_t *display_font_memory(size_t *capacity) { *capacity = 0; return NULL; }
uint32_t os_time_ms(void)
{
    uint32_t current = simulated_os_ms;
    simulated_os_ms += os_tick_step_on_read;
    if (auto_release_reads != 0U && --auto_release_reads == 0U) {
        input.pressed = false;
    }
    return current;
}
void os_delay_ms(uint32_t milliseconds) { (void)milliseconds; }
void audio_out_emergency_stop(void) { emergency_stops++; }
void console_enter_emergency(void)
{
    emergency_consoles++;
    assert(emergency_stops == emergency_consoles);
}
bool console_write(const unsigned char *bytes, size_t count)
{
    assert(bytes != NULL && count > 1U && count < sizeof fatal_output);
    assert(emergency_stops == emergency_consoles && emergency_consoles > 0U);
    console_write_calls++;
    fatal_output_len = count;
    memcpy(fatal_output, bytes, count);
    fatal_output[count] = '\0';
    return !fail_console_write;
}
void board_fail_stop(uint32_t code)
{
    PlayerUiDiagnostics state;
    if (expected_fatal) {
        fatal_code = code;
        longjmp(fatal_return, 1);
    }
    player_ui_get_diagnostics(&state);
    fprintf(stderr, "Unexpected UI fault %u at %s:%u\n", code,
            state.assert_file != NULL ? state.assert_file : "unknown", state.assert_line);
    abort();
}

static void fatal_report_check(void)
{
    PlayerUiDiagnostics state;
    char long_file[220];

    expected_fatal = true;
    if (setjmp(fatal_return) == 0) {
        player_ui_assert_at("fixture-ui.c", 123U);
    }
    expected_fatal = false;
    assert(fatal_code == 9U && emergency_stops == 1U && emergency_consoles == 1U);
    assert(console_write_calls == 1U);
    assert(strcmp(fatal_output, "[ui-fatal] file=fixture-ui.c line=123\r\n") == 0);
    assert(fatal_output_len == strlen("[ui-fatal] file=fixture-ui.c line=123\r\n"));
    player_ui_get_diagnostics(&state);
    assert(state.fault == 3U && state.fatal_uart_errors == 0U);

    memset(long_file, 'a', sizeof long_file - 1U);
    long_file[sizeof long_file - 1U] = '\0';
    expected_fatal = true;
    if (setjmp(fatal_return) == 0) {
        player_ui_assert_at(long_file, 999U);
    }
    expected_fatal = false;
    assert(fatal_code == 9U && emergency_stops == 2U && emergency_consoles == 2U);
    assert(console_write_calls == 2U && fatal_output_len == 191U);
    assert(strncmp(fatal_output, "[ui-fatal] file=aaaa", 20) == 0);
    assert(fatal_output[189] == '\r' && fatal_output[190] == '\n');
    player_ui_get_diagnostics(&state);
    assert(state.fatal_uart_errors == 0U);

    fail_console_write = true;
    expected_fatal = true;
    if (setjmp(fatal_return) == 0) {
        player_ui_assert_at("fixture-ui.c", 456U);
    }
    expected_fatal = false;
    fail_console_write = false;
    assert(fatal_code == 9U && emergency_stops == 3U && emergency_consoles == 3U);
    assert(console_write_calls == 3U);
    assert(strcmp(fatal_output, "[ui-fatal] file=fixture-ui.c line=456\r\n") == 0);
    player_ui_get_diagnostics(&state);
    assert(state.fatal_uart_errors == 1U);
}

static lv_obj_t *find_label(lv_obj_t *object, const char *text, bool button_only)
{
    uint32_t index;
    if (!lv_obj_is_visible(object)) return NULL;
    if (lv_obj_check_type(object, &lv_label_class) && strstr(lv_label_get_text(object), text) != NULL &&
        (!button_only || lv_obj_check_type(lv_obj_get_parent(object), &lv_button_class))) {
        return object;
    }
    for (index = 0; index < lv_obj_get_child_count(object); ++index) {
        lv_obj_t *found = find_label(lv_obj_get_child(object, (int32_t)index), text, button_only);
        if (found != NULL) return found;
    }
    return NULL;
}

static lv_obj_t *label(lv_obj_t *object, const char *text)
{
    return find_label(object, text, false);
}

static void advance(unsigned int iterations)
{
    while (iterations-- != 0) player_ui_step(50);
}

static void click(const char *text)
{
    lv_obj_t *target = find_label(lv_screen_active(), text, true);
    lv_area_t area;
    assert(target != NULL);
    lv_obj_get_coords(lv_obj_get_parent(target), &area);
    assert(area.x1 >= 0 && area.y1 >= 0 && area.x2 < (int32_t)DISPLAY_WIDTH && area.y2 < (int32_t)DISPLAY_HEIGHT);
    input.x = (uint16_t)((area.x1 + area.x2) / 2);
    input.y = (uint16_t)((area.y1 + area.y2) / 2);
    input.pressed = true;
    advance(2);
    input.pressed = false;
    advance(3);
}

static void volume_release_check(bool lift)
{
    lv_obj_t *value_label = label(lv_screen_active(), "Vol ");
    lv_obj_t *view;
    lv_obj_t *slider = NULL;
    lv_area_t area;
    uint32_t index;
    uint32_t chosen;
    assert(value_label != NULL);
    view = lv_obj_get_parent(value_label);
    for (index = 0; index < lv_obj_get_child_count(view); ++index) {
        lv_obj_t *child = lv_obj_get_child(view, (int32_t)index);
        if (lv_obj_check_type(child, &lv_slider_class) &&
            lv_slider_get_max_value(child) == 100) {
            slider = child;
            break;
        }
    }
    assert(slider != NULL);
    lv_obj_get_coords(slider, &area);
    input.x = (uint16_t)(area.x1 + (area.x2 - area.x1) / 4);
    input.y = (uint16_t)((area.y1 + area.y2) / 2);
    input.pressed = true;
    advance(2);
    input.x = (uint16_t)(area.x1 + (area.x2 - area.x1) * 3 / 4);
    advance(2);
    chosen = player.volume;
    assert(chosen >= 70U && chosen <= 80U);
    lift_release = lift;
    input.pressed = false;
    advance(3);
    assert(player.volume == chosen);
    assert(lv_slider_get_value(slider) == (int32_t)chosen);
    lift_release = false;
}

static void seek_slider_check(bool lift)
{
    lv_obj_t *status = label(lv_screen_active(), "Playing");
    lv_obj_t *view;
    lv_obj_t *slider = NULL;
    lv_area_t area;
    uint32_t index;
    assert(status != NULL);
    view = lv_obj_get_parent(status);
    for (index = 0; index < lv_obj_get_child_count(view); ++index) {
        lv_obj_t *child = lv_obj_get_child(view, (int32_t)index);
        if (lv_obj_check_type(child, &lv_slider_class) &&
            lv_slider_get_max_value(child) == 1000) {
            slider = child;
            break;
        }
    }
    assert(slider != NULL && !lv_obj_has_state(slider, LV_STATE_DISABLED));
    player.consumed_frames = 2U * 44100U;
    seek_calls = 0U;
    last_seek_ms = 0U;
    advance(2);
    assert(label(lv_screen_active(), "00:02") != NULL);
    assert(label(lv_screen_active(), "03:00") != NULL);
    assert(label(lv_screen_active(), "Hello \xE4\xB8\xAD\xE6\x96\x87") != NULL);

    lv_obj_get_coords(slider, &area);
    input.x = (uint16_t)(area.x1 + (area.x2 - area.x1) / 4);
    input.y = (uint16_t)((area.y1 + area.y2) / 2);
    input.pressed = true;
    advance(2);
    input.x = (uint16_t)(area.x1 + (area.x2 - area.x1) / 2);
    advance(2);
    /* While holding press, SEEK is not sent yet, elapsed previews ~01:30, and lyrics have not jumped. */
    assert(lv_obj_has_state(slider, LV_STATE_PRESSED));
    assert(seek_calls == 0U && player.consumed_frames == 2U * 44100U);
    assert(label(lv_screen_active(), "00:02") == NULL);
    assert(label(lv_screen_active(), "01:") != NULL);
    assert(label(lv_screen_active(), "Hello \xE4\xB8\xAD\xE6\x96\x87") != NULL);

    lift_release = lift;
    input.pressed = false;
    advance(3);
    lift_release = false;
    assert(seek_calls == 1U);
    assert(last_seek_ms >= 85000U && last_seek_ms <= 95000U);
    assert(player.consumed_frames == ((uint64_t)last_seek_ms * 44100ULL) / 1000ULL);
    assert(label(lv_screen_active(), "Next line") != NULL);
}

static lv_obj_t *now_cover_image(void)
{
    lv_obj_t *status = label(lv_screen_active(), "Playing");
    lv_obj_t *view;
    uint32_t index;
    if (status == NULL) {
        status = label(lv_screen_active(), "Opening");
    }
    assert(status != NULL);
    view = lv_obj_get_parent(status);
    for (index = 0; index < lv_obj_get_child_count(view); ++index) {
        lv_obj_t *child = lv_obj_get_child(view, (int32_t)index);
        if (lv_obj_check_type(child, &lv_image_class)) {
            return child;
        }
    }
    return NULL;
}

static void assert_no_cover_status_labels(void)
{
    assert(label(lv_screen_active(), "No artwork") == NULL);
    assert(label(lv_screen_active(), "Loading...") == NULL);
    assert(label(lv_screen_active(), "Cover limited") == NULL);
    assert(label(lv_screen_active(), "Cover error") == NULL);
}

static void cover_render_check(bool red_fixture)
{
    lv_obj_t *image = now_cover_image();
    const lv_image_dsc_t *source;
    lv_area_t area;
    PlayerUiDiagnostics snapshot;
    uint32_t longest;
    int32_t scale;
    assert_no_cover_status_labels();
    assert(image != NULL && lv_obj_is_visible(image));
    source = lv_image_get_src(image);
    assert(source != NULL && source->header.w != 0 && source->header.h != 0);
    longest = source->header.w > source->header.h ? source->header.w : source->header.h;
    scale = lv_image_get_scale_x(image);
    assert(scale > 0 && longest <= 512U);
    assert(longest * (uint32_t)scale <= BOOT_SPLASH_COVER_SIZE * LV_SCALE_NONE);
    assert(longest * (uint32_t)scale > (BOOT_SPLASH_COVER_SIZE - 3U) * LV_SCALE_NONE);
    player_ui_get_diagnostics(&snapshot);
    assert(snapshot.image_error == 0);
    if (red_fixture) {
        lv_obj_get_coords(image, &area);
        assert(area.x1 >= 0 && area.y1 >= 0 &&
               area.x2 < (int32_t)DISPLAY_WIDTH && area.y2 < (int32_t)DISPLAY_HEIGHT);
        assert(framebuffer[(size_t)(area.y1 + 4) * DISPLAY_WIDTH + area.x1 + 4] == 0xf800);
    }
}

static void write_bmp(const char *path)
{
    FILE *file = NULL;
    uint8_t header[54] = {'B', 'M'};
    uint32_t bytes = 54 + DISPLAY_WIDTH * DISPLAY_HEIGHT * 3;
    uint32_t offset = 54, info = 40, width = DISPLAY_WIDTH, height = DISPLAY_HEIGHT;
    uint16_t planes = 1, depth = 24;
    int32_t y;
    memcpy(header + 2, &bytes, 4); memcpy(header + 10, &offset, 4); memcpy(header + 14, &info, 4);
    memcpy(header + 18, &width, 4); memcpy(header + 22, &height, 4);
    memcpy(header + 26, &planes, 2); memcpy(header + 28, &depth, 2);
    assert(fopen_s(&file, path, "wb") == 0 && fwrite(header, 1, sizeof header, file) == sizeof header);
    for (y = (int32_t)DISPLAY_HEIGHT - 1; y >= 0; --y) {
        uint32_t x;
        for (x = 0; x < DISPLAY_WIDTH; ++x) {
            uint16_t pixel = framebuffer[(size_t)y * DISPLAY_WIDTH + x];
            uint8_t rgb[3] = {(uint8_t)((pixel & 31) * 255 / 31),
                              (uint8_t)(((pixel >> 5) & 63) * 255 / 63),
                              (uint8_t)(((pixel >> 11) & 31) * 255 / 31)};
            assert(fwrite(rgb, 1, 3, file) == 3);
        }
    }
    assert(fclose(file) == 0);
}

int main(int argc, char **argv)
{
    uint8_t *font = NULL;
    size_t font_bytes = 0;
    PlayerUiDiagnostics diagnostics;
    unsigned int index;
    assert(argc >= 1 && argc <= 4);
    if (argc >= 2) {
        FILE *file = NULL;
        long bytes;
        assert(fopen_s(&file, argv[1], "rb") == 0 && fseek(file, 0, SEEK_END) == 0);
        bytes = ftell(file);
        assert(bytes > 0);
        rewind(file);
        font_bytes = (size_t)bytes;
        font = malloc(font_bytes);
        assert(font != NULL && fread(font, 1, font_bytes, file) == font_bytes && fclose(file) == 0);
    }
    player.volume = 40;
    library.status = LIBRARY_SCANNING;
    assert(player_ui_init(font, font_bytes));
    {
        lv_draw_buf_t *image;
        uint32_t error;
        metadata.picture_result = METADATA_READY;
        metadata.picture_format = METADATA_PNG;
        metadata.picture_width = 2;
        metadata.picture_height = 2;
        metadata.picture_bytes = sizeof test_cover_png;
        memcpy(metadata.picture, test_cover_png, sizeof test_cover_png);
        image = ui_artwork_decode(&metadata, &error, NULL, NULL);
        assert(image != NULL && error == 0 && image->header.w == 2 && image->header.h == 2);
        assert(image->data[0] == 0 && image->data[1] == 0 && image->data[2] == 255 && image->data[3] == 255);
        lv_draw_buf_destroy(image);
        metadata.picture[45] ^= 1;
        image = ui_artwork_decode(&metadata, &error, NULL, NULL);
        assert(image == NULL && error != 0);

        {
            static const uint16_t png_dims[][4] = {
                {640, 640, 320, 320}, {640, 640, 320, 320},
                {672, 672, 336, 336}, {641, 513, 321, 257}
            };
            static const uint32_t min_insize[] = {1100000U, 354729U, 0U, 0U};
            for (index = 0; index < sizeof png_dims / sizeof png_dims[0]; ++index) {
                metadata.picture_format = METADATA_PNG;
                metadata.picture_width = png_dims[index][0];
                metadata.picture_height = png_dims[index][1];
                metadata.picture_bytes = (uint32_t)test_cover_png_solid(
                    metadata.picture, sizeof metadata.picture,
                    metadata.picture_width, metadata.picture_height);
                if (metadata.picture_bytes < min_insize[index]) {
                    memset(metadata.picture + metadata.picture_bytes, 0,
                           min_insize[index] - metadata.picture_bytes);
                    metadata.picture_bytes = min_insize[index];
                }
                test_yield_calls = 0U;
                test_cancel_at = 0U;
                image = ui_artwork_decode(&metadata, &error, count_artwork_yield, &test_yield_calls);
                assert(image != NULL && error == 0 && test_yield_calls >= 5U &&
                       image->header.w == png_dims[index][2] &&
                       image->header.h == png_dims[index][3]);
                assert(image->data[0] == 0 && image->data[1] == 0 &&
                       image->data[2] == 255 && image->data[3] == 255);
                {
                    const uint8_t *last = image->data +
                        (image->header.h - 1U) * image->header.stride +
                        (image->header.w - 1U) * 4U;
                    assert(last[0] == 0 && last[1] == 0 && last[2] == 255 && last[3] == 255);
                }
                lv_draw_buf_destroy(image);
            }
            /* Mid-PNG cancellation aborts cleanly with error == 0 and no leak. */
            test_yield_calls = 0U;
            test_cancel_at = 3U;
            image = ui_artwork_decode(&metadata, &error, count_artwork_yield, &test_yield_calls);
            assert(image == NULL && error == 0U && test_yield_calls == 3U);
            test_cancel_at = 0U;
        }

        metadata.picture_format = METADATA_JPEG;
        metadata.picture_width = 8;
        metadata.picture_height = 8;
        metadata.picture_bytes = sizeof test_cover_jpeg;
        memcpy(metadata.picture, test_cover_jpeg, sizeof test_cover_jpeg);
        image = ui_artwork_decode(&metadata, &error, NULL, NULL);
        assert(image != NULL && error == 0 && image->header.w == 8 && image->header.h == 8);
        assert(image->data[0] <= 2 && image->data[1] <= 2 &&
               image->data[2] >= 250 && image->data[3] == 255);
        assert(image->data[7U * image->header.stride + 7U * 4U + 2U] >= 250 &&
               image->data[7U * image->header.stride + 7U * 4U + 3U] == 255);
        lv_draw_buf_destroy(image);
        metadata.picture_bytes = sizeof test_cover_jpeg - 3U;
        image = ui_artwork_decode(&metadata, &error, NULL, NULL);
        assert(image == NULL && error != 0);

        {
            static const uint16_t dimensions[][4] = {
                {640,640,320,320}, {641,479,321,240}, {2048,9,512,3}
            };
            for (index = 0; index < sizeof dimensions / sizeof dimensions[0]; ++index) {
                metadata.picture_width = dimensions[index][0];
                metadata.picture_height = dimensions[index][1];
                metadata.picture_bytes = (uint32_t)test_cover_jpeg_tiled(
                    metadata.picture, sizeof metadata.picture,
                    metadata.picture_width, metadata.picture_height);
                test_yield_calls = 0U;
                test_cancel_at = 0U;
                image = ui_artwork_decode(&metadata, &error, count_artwork_yield, &test_yield_calls);
                assert(image != NULL && error == 0 && test_yield_calls >= 5U &&
                       image->header.w == dimensions[index][2] && image->header.h == dimensions[index][3]);
                assert(image->data[0] <= 2 && image->data[1] <= 2 &&
                       image->data[2] >= 250 && image->data[3] == 255);
                {
                    const uint8_t *last = image->data + (image->header.h - 1U) * image->header.stride +
                                          (image->header.w - 1U) * 4U;
                    assert(last[0] <= 2 && last[1] <= 2 && last[2] >= 250 && last[3] == 255);
                }
                lv_draw_buf_destroy(image);
            }
            /* Mid-JPEG cancellation aborts cleanly with error == 0. */
            test_yield_calls = 0U;
            test_cancel_at = 3U;
            image = ui_artwork_decode(&metadata, &error, count_artwork_yield, &test_yield_calls);
            assert(image == NULL && error == 0U && test_yield_calls == 3U);
            test_cancel_at = 0U;
        }
        metadata.picture_width = 640;
        metadata.picture_height = 640;
        metadata.picture_bytes = (uint32_t)test_cover_jpeg_tiled(
            metadata.picture, sizeof metadata.picture, 640, 640);
    }
    strcpy_s(metadata.title, sizeof metadata.title, "Missing");
    strcpy_s(metadata.artist, sizeof metadata.artist, "\xE5\xB0\x8F\xE6\x9E\x97\xE9\xA6\x99\xE7\xB9\x94");
    strcpy_s(metadata.album, sizeof metadata.album, "Golden Best");
    if (argc == 4) {
        FILE *file = NULL;
        assert(fopen_s(&file, argv[3], "rb") == 0);
        assert(fread(&metadata, sizeof metadata, 1, file) == 1);
        assert(fgetc(file) == EOF && !ferror(file) && fclose(file) == 0);
        assert(metadata.picture_result == METADATA_READY &&
               metadata.picture_bytes <= METADATA_PICTURE_CAPACITY);
    }
    memset(&metadata.lyrics, 0, sizeof metadata.lyrics);
    metadata.lyrics_result = LYRICS_OK;
    metadata.lyrics.count = 3;
    metadata.lyrics.lines[0].milliseconds = 1000;
    metadata.lyrics.lines[0].offset = 0;
    metadata.lyrics.lines[1].milliseconds = 2000;
    metadata.lyrics.lines[1].offset = 9;
    metadata.lyrics.lines[2].milliseconds = 3000;
    metadata.lyrics.lines[2].offset = 22;
    strcpy_s(metadata.lyrics.text, sizeof metadata.lyrics.text, "Line one");
    strcpy_s(metadata.lyrics.text + 9, sizeof metadata.lyrics.text - 9, "Hello \xE4\xB8\xAD\xE6\x96\x87");
    strcpy_s(metadata.lyrics.text + 22, sizeof metadata.lyrics.text - 22, "Next line");
    {
        uint32_t flushes_before;
        advance(2);
        flushes_before = flush_count;
        advance(2);
        assert(flush_count > flushes_before);
        assert(label(lv_screen_active(), "SY-RTOS") != NULL);
        assert(label(lv_screen_active(), "DIGITAL AUDIO PLAYER") != NULL);
        /* Pulse ring rendered at 150 ms (r ~ 40.3 px) must be unclipped across boot_vinyl's 88x88 diagonal corner. */
        assert(framebuffer[114U * DISPLAY_WIDTH + 268U] != 0x10C4U);
        /* Boot splash holds past 1200 ms while library is still scanning. */
        advance(24);
        assert(label(lv_screen_active(), "DIGITAL AUDIO PLAYER") != NULL);
        library.status = LIBRARY_READY;
        advance(4);
        assert(label(lv_screen_active(), "DIGITAL AUDIO PLAYER") == NULL);
        assert(label(lv_screen_active(), "\xE4\xB8\xAD\xE6\x96\x87.mp3") != NULL);
        assert(find_label(lv_screen_active(), "Lyrics", true) == NULL);
    }
    advance(16);
    {
        uint32_t previous_flushes = flush_count;
        advance(10);
        assert(flush_count == previous_flushes);
    }
    click("\xE4\xB8\xAD\xE6\x96\x87.mp3");
    assert(label(lv_screen_active(), "Playing") != NULL);
    assert(find_label(lv_screen_active(), "Lyrics", true) != NULL);
    assert(find_label(lv_screen_active(), "Seq", true) != NULL);
    advance(3);
    cover_render_check(argc < 4);
    if (argc == 4) {
        write_bmp(argv[2]);
        strcpy_s(metadata.title, sizeof metadata.title, "Missing");
        strcpy_s(metadata.artist, sizeof metadata.artist, "\xE5\xB0\x8F\xE6\x9E\x97\xE9\xA6\x99\xE7\xB9\x94");
        strcpy_s(metadata.album, sizeof metadata.album, "Golden Best");
        advance(1);
    }
    /* 1. ID3 Title / Artist · Album rendering & empty-tag filename/folder fallback. */
    assert(label(lv_screen_active(), "Missing") != NULL);
    assert(label(lv_screen_active(), "\xE5\xB0\x8F\xE6\x9E\x97\xE9\xA6\x99\xE7\xB9\x94 \xC2\xB7 Golden Best") != NULL);
    metadata.album[0] = '\0';
    advance(1);
    assert(label(lv_screen_active(), "\xE5\xB0\x8F\xE6\x9E\x97\xE9\xA6\x99\xE7\xB9\x94") != NULL);
    assert(label(lv_screen_active(), "Golden Best") == NULL);
    metadata.artist[0] = '\0';
    strcpy_s(metadata.album, sizeof metadata.album, "Golden Best");
    advance(1);
    assert(label(lv_screen_active(), "Golden Best") != NULL);
    metadata.title[0] = '\0';
    metadata.album[0] = '\0';
    {
        /* Switching from scaled real cover to a no-artwork track restores 1:1 96x96 vinyl placeholder & path fallback. */
        MetadataResult saved_result = metadata.picture_result;
        lv_obj_t *image;
        const lv_image_dsc_t *src;
        metadata.picture_result = METADATA_NONE;
        click("Next");
        assert(label(lv_screen_active(), "another.mp3") != NULL);
        assert(label(lv_screen_active(), "0:/Album") != NULL);
        image = now_cover_image();
        assert(image != NULL);
        src = lv_image_get_src(image);
        assert(src != NULL && src->header.w == BOOT_SPLASH_COVER_SIZE &&
               src->header.h == BOOT_SPLASH_COVER_SIZE);
        assert(lv_image_get_scale_x(image) == LV_SCALE_NONE);
        assert_no_cover_status_labels();
        metadata.picture_result = saved_result;
        click("Prev");
        advance(3);
    }
    volume_release_check(false);
    volume_release_check(true);
    player.consumed_frames = 44100;
    advance(3);
    assert(label(lv_screen_active(), "Line one") != NULL);
    click("Pause");
    for (index = 0; index < 100; ++index) player_ui_step(50);
    assert(label(lv_screen_active(), "Paused") != NULL && label(lv_screen_active(), "Line one") != NULL);
    click("Resume");

    /* 2. 3-Line Highlighted Lyrics Curtain toggle (header button + direct tap). */
    player.consumed_frames = 2U * 44100U;
    advance(3);
    assert(label(lv_screen_active(), "Hello \xE4\xB8\xAD\xE6\x96\x87") != NULL);
    assert(label(lv_screen_active(), "Line one") == NULL);
    assert(label(lv_screen_active(), "Next line") == NULL);
    click("Lyrics");
    assert(label(lv_screen_active(), "Line one") != NULL);
    assert(label(lv_screen_active(), "Hello \xE4\xB8\xAD\xE6\x96\x87") != NULL);
    assert(label(lv_screen_active(), "Next line") != NULL);
    assert(label(lv_screen_active(), "00:02") != NULL && label(lv_screen_active(), "03:00") != NULL);
    assert(find_label(lv_screen_active(), "Pause", true) != NULL);
    assert(find_label(lv_screen_active(), "Seq", true) != NULL);
    assert(!lv_obj_is_visible(now_cover_image()));
    click("Lyrics");
    assert(lv_obj_is_visible(now_cover_image()));
    assert(label(lv_screen_active(), "Line one") == NULL);
    assert(label(lv_screen_active(), "Hello \xE4\xB8\xAD\xE6\x96\x87") != NULL);
    {
        /* Tapping the 1-line lyric preview opens the 3-line curtain; tapping the curtain closes it. */
        lv_obj_t *preview = label(lv_screen_active(), "Hello \xE4\xB8\xAD\xE6\x96\x87");
        lv_area_t area;
        assert(preview != NULL);
        lv_obj_get_coords(preview, &area);
        input.x = (uint16_t)((area.x1 + area.x2) / 2);
        input.y = (uint16_t)((area.y1 + area.y2) / 2);
        input.pressed = true;
        advance(2);
        input.pressed = false;
        advance(3);
        assert(label(lv_screen_active(), "Line one") != NULL &&
               label(lv_screen_active(), "Next line") != NULL);
        lv_obj_get_coords(label(lv_screen_active(), "Line one"), &area);
        input.x = (uint16_t)((area.x1 + area.x2) / 2);
        input.y = (uint16_t)((area.y1 + area.y2) / 2);
        input.pressed = true;
        advance(2);
        input.pressed = false;
        advance(3);
        assert(lv_obj_is_visible(now_cover_image()) && label(lv_screen_active(), "Line one") == NULL);
    }

    /* 3. Interactive Touch Seek Slider (drag preview + single SEEK on release + lift_release + paused/unseekable). */
    seek_slider_check(false);
    seek_slider_check(true);
    {
        /* Seeking while PAUSED updates consumed_frames and lyrics while remaining PAUSED; duration_ms==0 shows --:-- and disables slider. */
        lv_obj_t *status_lbl;
        lv_obj_t *view;
        lv_obj_t *slider = NULL;
        lv_area_t area;
        uint32_t idx;
        click("Pause");
        assert(player.state == PLAYER_PAUSED && label(lv_screen_active(), "Paused") != NULL);
        status_lbl = label(lv_screen_active(), "Paused");
        view = lv_obj_get_parent(status_lbl);
        for (idx = 0U; idx < lv_obj_get_child_count(view); ++idx) {
            lv_obj_t *child = lv_obj_get_child(view, (int32_t)idx);
            if (lv_obj_check_type(child, &lv_slider_class) &&
                lv_slider_get_max_value(child) == 1000) {
                slider = child;
                break;
            }
        }
        assert(slider != NULL && !lv_obj_has_state(slider, LV_STATE_DISABLED));
        seek_calls = 0U;
        lv_obj_get_coords(slider, &area);
        input.x = (uint16_t)(area.x1 + 2);
        input.y = (uint16_t)((area.y1 + area.y2) / 2);
        input.pressed = true;
        advance(2);
        input.pressed = false;
        advance(3);
        assert(player.state == PLAYER_PAUSED && seek_calls == 1U && last_seek_ms < 2000U);

        /* Async hardware seek (command_pending == false && seeking == true) must not snap slider/MM:SS back,
         * and transient command_pending on same generation must not revert ID3 Title/Artist to path fallback. */
        strcpy_s(metadata.title, sizeof metadata.title, "Missing");
        strcpy_s(metadata.artist, sizeof metadata.artist, "\xE5\xB0\x8F\xE6\x9E\x97\xE9\xA6\x99\xE7\xB9\x94");
        strcpy_s(metadata.album, sizeof metadata.album, "Golden Best");
        player_ui_step(16);
        player.command_pending = true;
        player_ui_step(16);
        assert(label(lv_screen_active(), "Missing") != NULL &&
               label(lv_screen_active(), "\xE5\xB0\x8F\xE6\x9E\x97\xE9\xA6\x99\xE7\xB9\x94") != NULL);
        player.command_pending = false;
        metadata.title[0] = '\0';
        metadata.artist[0] = '\0';
        metadata.album[0] = '\0';
        player_ui_step(16);

        player.consumed_frames = 10ULL * 44100ULL;
        advance(2);
        simulate_pending_switch = true;
        seek_calls = 0U;
        lv_obj_get_coords(slider, &area);
        input.x = (uint16_t)((area.x1 + area.x2) / 2);
        input.y = (uint16_t)((area.y1 + area.y2) / 2);
        input.pressed = true;
        advance(2);
        input.pressed = false;
        player_ui_step(16);
        player_ui_step(16);
        assert(seek_calls == 1U && player.seeking);
        assert(lv_slider_get_value(slider) >= 450 && lv_slider_get_value(slider) <= 550);
        assert(label(lv_screen_active(), "00:10") == NULL);
        simulate_pending_switch = false;
        player.seeking = false;
        player.consumed_frames = ((uint64_t)last_seek_ms * player.sample_rate) / 1000ULL;
        advance(2);

        player.duration_ms = 0U;
        player.seekable = false;
        advance(2);
        assert(label(lv_screen_active(), "--:--") != NULL);
        assert(lv_obj_has_state(slider, LV_STATE_DISABLED));
        player.duration_ms = 180000U;
        player.seekable = true;
        click("Resume");
    }
    assert(max_flush_rows >= 46U);
    {
        /* Rapid Next->Next while command_pending is still true must not disable Next or decode stale/skipped covers. */
        uint8_t saved_byte = metadata.picture[0];
        metadata.picture[0] = 0U;
        simulate_pending_switch = true;
        click("Next");
        assert(strcmp(selected_path, paths[1]) == 0 && label(lv_screen_active(), "another.mp3") != NULL);
        {
            /* While opening / awaiting cover decode, 96x96 vinyl placeholder is bound with no status text. */
            lv_obj_t *image = now_cover_image();
            const lv_image_dsc_t *src = image != NULL ? lv_image_get_src(image) : NULL;
            assert(src != NULL && src->header.w == BOOT_SPLASH_COVER_SIZE &&
                   lv_image_get_scale_x(image) == LV_SCALE_NONE);
            assert_no_cover_status_labels();
        }
        click("Next");
        assert(strcmp(selected_path, paths[2]) == 0 && label(lv_screen_active(), "z.mp3") != NULL);
        player_ui_get_diagnostics(&diagnostics);
        assert(diagnostics.image_error == 0U);
        metadata.picture[0] = saved_byte;
        simulate_pending_switch = false;
        player.command_pending = false;
        player.generation++;
        player.state = PLAYER_PLAYING;
        {
            uint32_t frames_before;
            lv_obj_t *prev_target;
            lv_area_t prev_area;
            player_ui_get_diagnostics(&diagnostics);
            frames_before = diagnostics.frames;
            os_tick_step_on_read = 5U;
            advance(3);
            os_tick_step_on_read = 0U;
            player_ui_get_diagnostics(&diagnostics);
            /* Cover decode yields every >=16 ms to pump extra UI scroll frames mid-decode. */
            assert(diagnostics.image_error == 0U && diagnostics.frames > frames_before + 3U);

            /* Clicking Prev mid-cover-decode cancels cleanly without Cover error. */
            simulate_pending_switch = true;
            click("Prev");
            assert(strcmp(selected_path, paths[1]) == 0);
            simulate_pending_switch = false;
            player.command_pending = false;
            player.generation++;
            player.state = PLAYER_PLAYING;
            prev_target = find_label(lv_screen_active(), "Prev", true);
            assert(prev_target != NULL);
            lv_obj_get_coords(lv_obj_get_parent(prev_target), &prev_area);
            input.x = (uint16_t)((prev_area.x1 + prev_area.x2) / 2);
            input.y = (uint16_t)((prev_area.y1 + prev_area.y2) / 2);
            input.pressed = true;
            player_ui_step(50); /* Draws title for generation and presses Prev. */
            os_tick_step_on_read = 5U;
            auto_release_reads = 4U; /* Releases Prev inside artwork_yield -> lv_timer_handler(). */
            player_ui_step(50);
            os_tick_step_on_read = 0U;
            auto_release_reads = 0U;
            input.pressed = false;
            assert(strcmp(selected_path, paths[0]) == 0);
            player_ui_get_diagnostics(&diagnostics);
            assert(diagnostics.image_error == 0U && label(lv_screen_active(), "Cover error") == NULL);
            advance(3);
        }
        assert(strcmp(selected_path, paths[0]) == 0);
    }
    click("Next");
    assert(label(lv_screen_active(), "another.mp3") != NULL);
    click("Prev");
    assert(strcmp(selected_path, paths[0]) == 0);
    player.state = PLAYER_STOPPED;
    player.completed = true;
    advance(4);
    assert(label(lv_screen_active(), "another.mp3") != NULL);

    /* 4. Playback Modes: Seq -> All -> One -> Shuf -> Seq. */
    {
        uint32_t gen_before;
        uint32_t initial_idx;
        uint32_t mask;
        uint32_t prev_eof_idx;
        uint32_t step;

        /* Seq: EOF on track 2 (last track) stays STOPPED without wrapping. */
        click("Next");
        assert(strcmp(selected_path, paths[2]) == 0 && player.state == PLAYER_PLAYING);
        player.state = PLAYER_STOPPED;
        player.completed = true;
        advance(4);
        assert(player.state == PLAYER_STOPPED && strcmp(selected_path, paths[2]) == 0);
        assert(label(lv_screen_active(), "Stopped") != NULL);

        /* Seq -> All: EOF on track 2 wraps to track 0; manual Prev on track 0 wraps to track 2. */
        click("Seq");
        assert(find_label(lv_screen_active(), "All", true) != NULL);
        click("Play");
        assert(player.state == PLAYER_PLAYING && strcmp(selected_path, paths[2]) == 0);
        player.state = PLAYER_STOPPED;
        player.completed = true;
        advance(4);
        assert(player.state == PLAYER_PLAYING && strcmp(selected_path, paths[0]) == 0);
        click("Prev");
        assert(player.state == PLAYER_PLAYING && strcmp(selected_path, paths[2]) == 0);
        click("Next");
        assert(player.state == PLAYER_PLAYING && strcmp(selected_path, paths[0]) == 0);

        /* All -> One: natural EOF on track 0 replays track 0, whereas manual Next advances to track 1. */
        click("All");
        assert(find_label(lv_screen_active(), "One", true) != NULL);
        gen_before = player.generation;
        player.state = PLAYER_STOPPED;
        player.completed = true;
        advance(4);
        assert(player.state == PLAYER_PLAYING && player.generation == gen_before + 1U);
        assert(strcmp(selected_path, paths[0]) == 0);
        click("Next");
        assert(player.state == PLAYER_PLAYING && strcmp(selected_path, paths[1]) == 0);

        /* One -> Shuf: initial cycle + full 3-EOF reshuffled cycle visit {0, 1, 2} with zero repeats. */
        click("One");
        assert(find_label(lv_screen_active(), "Shuf", true) != NULL);
        initial_idx = selected_track_index();
        mask = 1U << initial_idx;
        for (step = 0U; step < 2U; ++step) {
            uint32_t next_idx;
            player.state = PLAYER_STOPPED;
            player.completed = true;
            advance(4);
            assert(player.state == PLAYER_PLAYING);
            next_idx = selected_track_index();
            assert((mask & (1U << next_idx)) == 0U);
            mask |= 1U << next_idx;
        }
        assert(mask == 0x7U);
        prev_eof_idx = selected_track_index();

        mask = 0U;
        for (step = 0U; step < 3U; ++step) {
            uint32_t next_idx;
            player.state = PLAYER_STOPPED;
            player.completed = true;
            advance(4);
            assert(player.state == PLAYER_PLAYING);
            next_idx = selected_track_index();
            if (step == 0U) {
                assert(next_idx != prev_eof_idx);
            }
            assert((mask & (1U << next_idx)) == 0U);
            mask |= 1U << next_idx;
        }
        assert(mask == 0x7U);

        click("Shuf");
        assert(find_label(lv_screen_active(), "Seq", true) != NULL);
    }

    click("Stop");
    assert(label(lv_screen_active(), "Stopped") != NULL);
    click("Library");
    assert(find_label(lv_screen_active(), "Lyrics", true) == NULL);
    assert(label(lv_screen_active(), "\xE4\xB8\xAD\xE6\x96\x87.mp3") != NULL);
    player_ui_get_diagnostics(&diagnostics);
    assert(diagnostics.fault == 0 && diagnostics.frames != 0);
    if (argc == 3) write_bmp(argv[2]);
    if (font != NULL) {
        assert(diagnostics.glyphs >= 20000);
        if (argc < 4) {
            assert(diagnostics.missing_glyphs == 0U);
        }
    }
    fatal_report_check();
    lv_deinit();
    free(font);
    puts("PASS: real LVGL touch selection, controls, EOF advance, sample-driven lyrics and bilingual rendering");
    return 0;
}
