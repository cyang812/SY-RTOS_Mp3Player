#include <assert.h>
#include <stdbool.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lvgl.h"
#include "board.h"
#include "control_bus.h"
#include "os.h"
#include "console.h"
#include "player.h"
#include "player_ui.h"
#include "playlist.h"
#include "persist_store.h"
#include "boot_splash.h"
#include "calendar_time.h"
#include "display.h"
#include "ui_artwork.h"
#include "cover_fixture.h"

static PlayerDiagnostics player = {PLAYER_STOPPED};
static PlayerLibrary library = {LIBRARY_READY, 3, 0, 1};
static TrackMetadata metadata;
static DisplayTouch input;
static bool lift_release;
static uint16_t framebuffer[DISPLAY_WIDTH * DISPLAY_HEIGHT];
static uint16_t framebuffer_alt[DISPLAY_WIDTH * DISPLAY_HEIGHT];
static uint16_t mock_hud_buffer[DISPLAY_HUD_WIDTH * DISPLAY_HUD_HEIGHT];
static uint8_t mock_layer0_alpha = 255U;
static uint32_t mock_alpha_writes;
static uint32_t mock_flush_is_last_count;
static bool mock_hud_visible;
static uint32_t hud_show_calls;
static uint32_t hud_hide_calls;
static uint16_t last_hud_y_pos;
static uint8_t last_hud_alpha;
static bool reject_next_seek;
static bool defer_volume_updates;
static uint32_t volume_request_calls;
static uint32_t last_requested_volume;
static uint32_t stop_calls;
static uint32_t pause_calls;
static PlayerControlResult reject_next_play_result = PLAYER_CONTROL_OK;
static PlayerControlResult reject_next_pause_result = PLAYER_CONTROL_OK;
static PlayerControlResult reject_next_stop_result = PLAYER_CONTROL_OK;
static uint32_t reject_stop_count;
static PlayerControlResult reject_next_volume_result = PLAYER_CONTROL_OK;
static bool strict_pause_state_check;
static char selected_path[PLAYER_PATH_CAPACITY];
static uint32_t flush_count;
static uint32_t max_flush_rows;
static bool simulate_pending_switch;
static bool simulate_prio0_preemption;
static bool metadata_available = true;
static uint32_t simulated_os_ms;
static uint32_t os_tick_step_on_read;
static uint32_t mock_flush_stall_ms;
static uint32_t auto_release_reads;
static uint32_t test_yield_calls;
static uint32_t test_cancel_at;
static uint32_t seek_calls;
static uint32_t last_seek_ms;
static uint32_t last_play_start_ms;
static SpectrumSnapshot mock_spectrum;
static uint32_t eq_calls;
static AudioEqPreset last_eq_preset;
static uint32_t eq_band_calls;
static uint32_t eq_band_calls_per[5];
static uint32_t last_eq_band;
static int8_t last_eq_band_gain;
static uint32_t balance_calls;
static int8_t last_balance_val;
static uint32_t route_calls;
static AudioOutputRoute last_output_route;
static uint32_t mute_calls;
static bool last_mute_val;
static uint32_t stub_track_count = 3U;
static uint32_t mock_bkpsram[1024];
static uint8_t mock_qspi[DISPLAY_QSPI_JOURNAL_BYTES];
static uint32_t bkpsram_write_calls;
static uint32_t qspi_read_calls;
static uint32_t qspi_write_calls;
static uint32_t qspi_erase_calls;
static uint32_t qspi_latency_ms;
static bool mock_ota_quiesced;
static uint32_t ota_quiesce_enable_calls;
static uint32_t ota_quiesce_disable_calls;
static bool mock_user_button;
static bool mock_backlight_on = true;
static uint32_t usb_msc_calls;
static uint32_t last_usb_msc_val = UINT32_MAX;
static bool simulate_usb_rescan_delay;
static DisplayDiagnostics mock_display_diag;
static ControlBusDiagnostics mock_bus_diag;
static ConsoleDiagnostics mock_console_diag = { true };
static OsStackUsage mock_stacks[5] = {
    { "audio",  16384U, 1024U, 15360U },
    { "reader", 16384U, 2048U, 14336U },
    { "status", 16384U, 1536U, 14848U },
    { "ui",     16384U, 6144U, 10240U },
    { "idle",   16384U,  256U, 16128U }
};
static uint32_t mock_msp_used = 768U;
static uint32_t mock_msp_total = 4096U;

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
    "0:/Music/\xE4\xB8\xAD\xE6\x96\x87.mp3", "0:/Album/another.mp3", "0:/z.mp3", "0:/SFX/chime.wav"
};
static const char *const *active_stub_paths = paths;
static uint32_t rescan_calls;

static const char *stub_track_path(uint32_t index)
{
    assert(active_stub_paths != NULL && index < stub_track_count);
    return active_stub_paths[index];
}

static uint32_t selected_track_index(void)
{
    uint32_t i;
    for (i = 0U; i < stub_track_count; ++i) {
        if (strcmp(selected_path, stub_track_path(i)) == 0) {
            return i;
        }
    }
    assert(false);
    return 0U;
}

static bool library_ready_for_queries(void)
{
    return library.status == LIBRARY_READY || library.status == LIBRARY_LIMIT;
}

static void build_stub_library_index(LibraryIndex *idx)
{
    uint32_t i;
    uint32_t limit;
    memset(idx, 0, sizeof *idx);
    idx->status = library.status;
    limit = library.count <= stub_track_count ? library.count : stub_track_count;
    for (i = 0U; i < limit; ++i) {
        assert(library_append_path(idx, stub_track_path(i)));
    }
}

void player_get_diagnostics(PlayerDiagnostics *snapshot) { *snapshot = player; }
void player_get_spectrum(SpectrumSnapshot *snapshot)
{
    assert(snapshot != NULL);
    *snapshot = mock_spectrum;
}
void player_get_library(PlayerLibrary *snapshot) { *snapshot = library; }
void player_library_format_counts(uint32_t counts[AUDIO_FORMAT_COUNT])
{
    uint32_t i;
    uint32_t limit;
    if (counts == NULL) {
        return;
    }
    memset(counts, 0, AUDIO_FORMAT_COUNT * sizeof counts[0]);
    if (!library_ready_for_queries()) {
        return;
    }
    limit = library.count <= stub_track_count ? library.count : stub_track_count;
    for (i = 0U; i < limit; ++i) {
        AudioFormat fmt = audio_format_from_path(stub_track_path(i));
        if ((unsigned int)fmt < (unsigned int)AUDIO_FORMAT_COUNT) {
            counts[fmt]++;
        }
    }
}
const TrackMetadata *player_get_metadata(void) { return metadata_available ? &metadata : NULL; }
PlayerControlResult player_scan_library(void)
{
    rescan_calls++;
    return PLAYER_CONTROL_OK;
}

bool player_library_path(uint32_t index, char *path, size_t capacity)
{
    const char *src;
    if (library.status == LIBRARY_SCANNING || index >= library.count || index >= stub_track_count) {
        return false;
    }
    src = stub_track_path(index);
    if (strlen(src) >= capacity) {
        return false;
    }
    memcpy(path, src, strlen(src) + 1U);
    return true;
}

int32_t player_find_track_by_hash(uint64_t path_hash)
{
    static LibraryIndex idx;
    if (!library_ready_for_queries() || path_hash == 0ULL) {
        return -1;
    }
    build_stub_library_index(&idx);
    return playlist_find_track_by_hash(&idx, path_hash);
}

void player_list_folder_filtered(const char *folder, AudioFormat format_filter,
                                 uint32_t *total_subfolders, uint32_t subfolder_offset,
                                 PlaylistFolderEntry *subfolders, uint32_t subfolder_capacity,
                                 uint16_t *direct_tracks, uint32_t *direct_track_count,
                                 uint32_t direct_track_capacity)
{
    static LibraryIndex idx;
    if (total_subfolders != NULL) {
        *total_subfolders = 0U;
    }
    if (direct_track_count != NULL) {
        *direct_track_count = 0U;
    }
    if (!library_ready_for_queries() || folder == NULL) {
        return;
    }
    build_stub_library_index(&idx);
    playlist_list_folder_filtered(&idx, folder, format_filter,
                                  total_subfolders, subfolder_offset,
                                  subfolders, subfolder_capacity,
                                  direct_tracks, direct_track_count,
                                  direct_track_capacity);
}

void player_list_folder(const char *folder,
                        uint32_t *total_subfolders, uint32_t subfolder_offset,
                        PlaylistFolderEntry *subfolders, uint32_t subfolder_capacity,
                        uint16_t *direct_tracks, uint32_t *direct_track_count,
                        uint32_t direct_track_capacity)
{
    player_list_folder_filtered(folder, AUDIO_FORMAT_UNKNOWN,
                                total_subfolders, subfolder_offset,
                                subfolders, subfolder_capacity,
                                direct_tracks, direct_track_count,
                                direct_track_capacity);
}

uint32_t player_playlist_count(void)
{
    return library_ready_for_queries() ? 1U : 0U;
}

bool player_playlist_info(uint32_t index, PlaylistInfo *info)
{
    if (info != NULL) {
        memset(info, 0, sizeof *info);
    }
    if (!library_ready_for_queries() || info == NULL || index != 0U) {
        return false;
    }
    strcpy_s(info->name, sizeof info->name, "Chill Mix");
    info->path_hash = playlist_path_hash("0:/Lists/Chill Mix.m3u8");
    info->start = 0U;
    info->count = 2U;
    return true;
}

uint32_t player_playlist_tracks(uint32_t index, uint16_t *tracks, uint32_t capacity)
{
    static const uint16_t chill_tracks[2] = {2U, 0U};
    uint32_t count;
    if (!library_ready_for_queries() || tracks == NULL || capacity == 0U || index != 0U) {
        return 0U;
    }
    count = capacity < 2U ? capacity : 2U;
    memcpy(tracks, chill_tracks, count * sizeof tracks[0]);
    return count;
}

PlayerControlResult player_request(PlayerCommand command, const char *path, uint32_t value)
{
    if (command == PLAYER_COMMAND_PLAY) {
        size_t path_len;
        bool is_wav;
        assert(path != NULL);
        if (reject_next_play_result != PLAYER_CONTROL_OK) {
            PlayerControlResult err = reject_next_play_result;
            reject_next_play_result = PLAYER_CONTROL_OK;
            return err;
        }
        path_len = strlen(path);
        is_wav = path_len >= 4U && _stricmp(path + path_len - 4U, ".wav") == 0;
        strcpy_s(selected_path, sizeof selected_path, path);
        last_play_start_ms = value;
        if (simulate_pending_switch) {
            player.command_pending = true;
        } else if (simulate_prio0_preemption) {
            player.command_pending = false;
            player.generation++;
            player.state = PLAYER_STARTING;
            player.sample_rate = 0U;
            player.source_sample_rate = 0U;
            player.duration_ms = 0U;
            player.seekable = false;
            player.completed = false;
            player.consumed_frames = 0ULL;
        } else {
            player.command_pending = false;
            player.audio_source = PLAYER_AUDIO_SOURCE_SD;
            player.state = PLAYER_PLAYING;
            player.generation++;
            player.codec = is_wav ? TRACK_CODEC_WAV : TRACK_CODEC_MP3;
            player.sample_rate = is_wav ? 48000U : 44100U;
            player.source_sample_rate = player.sample_rate;
            player.duration_ms = is_wav ? 30000U : 180000U;
            player.seekable = true;
            player.completed = false;
            player.consumed_frames = ((uint64_t)value * player.sample_rate) / 1000ULL;
        }
    } else if (command == PLAYER_COMMAND_PAUSE) {
        if (reject_next_pause_result != PLAYER_CONTROL_OK) {
            PlayerControlResult err = reject_next_pause_result;
            reject_next_pause_result = PLAYER_CONTROL_OK;
            return err;
        }
        if (strict_pause_state_check &&
            player.state != PLAYER_PLAYING && player.state != PLAYER_DRAINING) {
            return PLAYER_CONTROL_INVALID;
        }
        pause_calls++;
        player.state = PLAYER_PAUSED;
    } else if (command == PLAYER_COMMAND_RESUME) {
        player.state = PLAYER_PLAYING;
    } else if (command == PLAYER_COMMAND_STOP) {
        if (reject_stop_count > 0U) {
            reject_stop_count--;
            return PLAYER_CONTROL_BUSY;
        }
        if (reject_next_stop_result != PLAYER_CONTROL_OK) {
            PlayerControlResult err = reject_next_stop_result;
            reject_next_stop_result = PLAYER_CONTROL_OK;
            return err;
        }
        stop_calls++;
        player.state = PLAYER_STOPPED;
        player.completed = false;
    } else if (command == PLAYER_COMMAND_VOLUME) {
        assert(value <= 100);
        if (reject_next_volume_result != PLAYER_CONTROL_OK) {
            PlayerControlResult err = reject_next_volume_result;
            reject_next_volume_result = PLAYER_CONTROL_OK;
            return err;
        }
        volume_request_calls++;
        last_requested_volume = value;
        if (!defer_volume_updates) {
            player.volume = value;
        }
    } else if (command == PLAYER_COMMAND_EQ) {
        assert(path == NULL && value <= (uint32_t)AUDIO_EQ_CUSTOM);
        eq_calls++;
        last_eq_preset = (AudioEqPreset)value;
        player.eq_preset = (AudioEqPreset)value;
    } else if (command == PLAYER_COMMAND_EQ_BAND) {
        uint32_t band = (value >> 8U) & 0xFFU;
        int32_t gain = (int32_t)(value & 0xFFU) - 12;
        assert(path == NULL && band < 5U && gain >= -12 && gain <= 12);
        eq_band_calls++;
        eq_band_calls_per[band]++;
        last_eq_band = band;
        last_eq_band_gain = (int8_t)gain;
        player.custom_eq_bands[band] = (int8_t)gain;
    } else if (command == PLAYER_COMMAND_BALANCE) {
        int32_t bal = (int32_t)value - 12;
        assert(path == NULL && bal >= -12 && bal <= 12);
        balance_calls++;
        last_balance_val = (int8_t)bal;
        player.stereo_balance = (int8_t)bal;
    } else if (command == PLAYER_COMMAND_ROUTE) {
        assert(path == NULL && value <= (uint32_t)AUDIO_ROUTE_BOTH);
        route_calls++;
        last_output_route = (AudioOutputRoute)value;
        player.output_route = (AudioOutputRoute)value;
    } else if (command == PLAYER_COMMAND_MUTE) {
        assert(path == NULL && value <= 1U);
        mute_calls++;
        last_mute_val = (value != 0U);
        player.muted = (value != 0U);
    } else if (command == PLAYER_COMMAND_SEEK) {
        assert(path == NULL && player.seekable);
        if (reject_next_seek) {
            reject_next_seek = false;
            return PLAYER_CONTROL_BUSY;
        }
        seek_calls++;
        last_seek_ms = value;
        if (simulate_pending_switch) {
            /* Simulate hardware async seek: command_pending cleared by audio task while seeking is in progress. */
            player.command_pending = false;
            player.seeking = true;
        } else {
            player.consumed_frames = ((uint64_t)value * player.sample_rate) / 1000ULL;
        }
    } else if (command == PLAYER_COMMAND_USB_MSC) {
        assert(path == NULL && value <= 1U);
        usb_msc_calls++;
        last_usb_msc_val = value;
        if (value == 1U) {
            if (player.state != PLAYER_STOPPED && player.state != PLAYER_ERROR) {
                return PLAYER_CONTROL_INVALID;
            }
            if (library.status == LIBRARY_SCANNING || player.command_pending) {
                return PLAYER_CONTROL_BUSY;
            }
            memset(&player.usb_msc, 0, sizeof player.usb_msc);
            player.usb_msc.active = true;
            player.usb_msc.media_present = true;
            player.usb_msc.block_count = 65536U;
        } else {
            memset(&player.usb_msc, 0, sizeof player.usb_msc);
            library.generation++;
            if (simulate_usb_rescan_delay) {
                library.status = LIBRARY_SCANNING;
            }
        }
    }
    return PLAYER_CONTROL_OK;
}

bool display_flush_ex(int32_t x1, int32_t y1, int32_t x2, int32_t y2,
                      const uint16_t *pixels, bool is_last)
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
    if (is_last) {
        mock_flush_is_last_count++;
        mock_display_diag.vsync_waits++;
        if (mock_flush_stall_ms != 0U) {
            simulated_os_ms += mock_flush_stall_ms;
        }
    }
    return true;
}

bool display_flush(int32_t x1, int32_t y1, int32_t x2, int32_t y2, const uint16_t *pixels)
{
    return display_flush_ex(x1, y1, x2, y2, pixels, true);
}

static uint16_t stub_pack_rgb565(uint8_t r8, uint8_t g8, uint8_t b8)
{
    return (uint16_t)((((uint16_t)r8 & 0xF8U) << 8U) |
                      (((uint16_t)g8 & 0xFCU) << 3U) |
                      ((uint16_t)b8 >> 3U));
}

static void stub_unpack_rgb565(uint16_t px, uint8_t *r8, uint8_t *g8, uint8_t *b8)
{
    uint32_t r5 = (px >> 11U) & 0x1FU;
    uint32_t g6 = (px >> 5U) & 0x3FU;
    uint32_t b5 = px & 0x1FU;
    *r8 = (uint8_t)((r5 << 3U) | (r5 >> 2U));
    *g8 = (uint8_t)((g6 << 2U) | (g6 >> 4U));
    *b8 = (uint8_t)((b5 << 3U) | (b5 >> 2U));
}

static uint16_t stub_blend_rgb888_over_rgb565(uint8_t fg_r, uint8_t fg_g, uint8_t fg_b,
                                              uint8_t alpha, uint16_t bg_px)
{
    uint8_t bg_r;
    uint8_t bg_g;
    uint8_t bg_b;
    uint32_t inv_a;
    if (alpha == 0U) {
        return bg_px;
    }
    if (alpha >= 253U) {
        return stub_pack_rgb565(fg_r, fg_g, fg_b);
    }
    stub_unpack_rgb565(bg_px, &bg_r, &bg_g, &bg_b);
    inv_a = 255U - alpha;
    return stub_pack_rgb565(
        (uint8_t)(((uint32_t)fg_r * alpha + (uint32_t)bg_r * inv_a + 127U) / 255U),
        (uint8_t)(((uint32_t)fg_g * alpha + (uint32_t)bg_g * inv_a + 127U) / 255U),
        (uint8_t)(((uint32_t)fg_b * alpha + (uint32_t)bg_b * inv_a + 127U) / 255U));
}

bool display_dma2d_fill_rgb565(uint16_t *dst, uint32_t dst_stride_px,
                               uint32_t width, uint32_t height,
                               uint32_t argb8888_color, uint8_t opa)
{
    uint32_t y;
    uint32_t x;
    uint8_t fg_r = (uint8_t)((argb8888_color >> 16U) & 0xFFU);
    uint8_t fg_g = (uint8_t)((argb8888_color >> 8U) & 0xFFU);
    uint8_t fg_b = (uint8_t)(argb8888_color & 0xFFU);
    if (dst == NULL || width == 0U || height == 0U || dst_stride_px < width) {
        return false;
    }
    for (y = 0U; y < height; ++y) {
        uint16_t *row = dst + (size_t)y * dst_stride_px;
        for (x = 0U; x < width; ++x) {
            row[x] = stub_blend_rgb888_over_rgb565(fg_r, fg_g, fg_b, opa, row[x]);
        }
    }
    mock_display_diag.dma2d_ops++;
    return true;
}

bool display_dma2d_blit_to_rgb565(uint16_t *dst, uint32_t dst_stride_px,
                                  const void *src, uint32_t src_stride_px,
                                  uint32_t src_format,
                                  uint32_t width, uint32_t height, uint8_t opa)
{
    uint32_t y;
    uint32_t x;
    if (dst == NULL || src == NULL || width == 0U || height == 0U ||
        dst_stride_px < width || src_stride_px < width) {
        return false;
    }
    if (src_format != DISPLAY_DMA2D_FMT_RGB565 && src_format != DISPLAY_DMA2D_FMT_ARGB8888) {
        return false;
    }
    for (y = 0U; y < height; ++y) {
        uint16_t *dst_row = dst + (size_t)y * dst_stride_px;
        if (src_format == DISPLAY_DMA2D_FMT_RGB565) {
            const uint16_t *src_row = (const uint16_t *)src + (size_t)y * src_stride_px;
            for (x = 0U; x < width; ++x) {
                if (opa >= 253U) {
                    dst_row[x] = src_row[x];
                } else {
                    uint8_t r8;
                    uint8_t g8;
                    uint8_t b8;
                    stub_unpack_rgb565(src_row[x], &r8, &g8, &b8);
                    dst_row[x] = stub_blend_rgb888_over_rgb565(r8, g8, b8, opa, dst_row[x]);
                }
            }
        } else {
            const uint32_t *src_row = (const uint32_t *)src + (size_t)y * src_stride_px;
            for (x = 0U; x < width; ++x) {
                uint32_t argb = src_row[x];
                uint8_t pa = (uint8_t)((argb >> 24U) & 0xFFU);
                uint8_t r8 = (uint8_t)((argb >> 16U) & 0xFFU);
                uint8_t g8 = (uint8_t)((argb >> 8U) & 0xFFU);
                uint8_t b8 = (uint8_t)(argb & 0xFFU);
                uint8_t eff_a = (opa >= 253U) ? pa : (uint8_t)(((uint32_t)pa * opa + 127U) / 255U);
                dst_row[x] = stub_blend_rgb888_over_rgb565(r8, g8, b8, eff_a, dst_row[x]);
            }
        }
    }
    mock_display_diag.dma2d_ops++;
    return true;
}

uint16_t *display_framebuffer(uint32_t index)
{
    return index == 0U ? framebuffer : (index == 1U ? framebuffer_alt : NULL);
}

bool display_present_framebuffer(uint32_t index)
{
    if (index > 1U) {
        return false;
    }
    mock_display_diag.active_fb = index;
    mock_display_diag.vsync_waits++;
    return true;
}

bool display_set_alpha(uint8_t alpha)
{
    mock_layer0_alpha = alpha;
    mock_alpha_writes++;
    mock_display_diag.layer0_alpha = alpha;
    mock_display_diag.vsync_waits++;
    return true;
}

uint16_t *display_hud_buffer(void)
{
    return mock_hud_buffer;
}

bool display_hud_show(uint16_t y_pos, uint8_t alpha)
{
    if (y_pos > (DISPLAY_HEIGHT - DISPLAY_HUD_HEIGHT)) {
        return false;
    }
    hud_show_calls++;
    last_hud_y_pos = y_pos;
    last_hud_alpha = alpha;
    mock_hud_visible = true;
    mock_display_diag.hud_visible = true;
    return true;
}

void display_hud_hide(void)
{
    hud_hide_calls++;
    mock_hud_visible = false;
    mock_display_diag.hud_visible = false;
}

void display_dcache_clean_range(const void *addr, size_t bytes)
{
    (void)addr;
    (void)bytes;
}

bool display_touch(DisplayTouch *touch)
{
    uint16_t phys_x = input.x < DISPLAY_WIDTH ? (uint16_t)((DISPLAY_WIDTH - 1U) - input.x) : input.x;
    uint16_t phys_y = input.y < DISPLAY_HEIGHT ? (uint16_t)((DISPLAY_HEIGHT - 1U) - input.y) : input.y;
    uint16_t phys_x2 = input.x2 < DISPLAY_WIDTH ? (uint16_t)((DISPLAY_WIDTH - 1U) - input.x2) : input.x2;
    uint16_t phys_y2 = input.y2 < DISPLAY_HEIGHT ? (uint16_t)((DISPLAY_HEIGHT - 1U) - input.y2) : input.y2;
    uint8_t count = input.pressed2 ? 2U : (input.pressed ? 1U : 0U);
    uint8_t packet[14];
    memset(packet, 0, sizeof packet);
    packet[0] = input.gesture;
    packet[1] = count;
    if (input.pressed) {
        packet[2] = (uint8_t)((phys_y >> 8) & 0x0FU);
        packet[3] = (uint8_t)(phys_y & 0xFFU);
        packet[4] = (uint8_t)((phys_x >> 8) & 0x0FU);
        packet[5] = (uint8_t)(phys_x & 0xFFU);
        packet[6] = input.weight;
    } else if (lift_release) {
        packet[1] = count < 1U ? 1U : count;
        packet[2] = (uint8_t)(0x40U | ((phys_y >> 8) & 0x0FU));
        packet[3] = (uint8_t)(phys_y & 0xFFU);
        packet[4] = (uint8_t)((phys_x >> 8) & 0x0FU);
        packet[5] = (uint8_t)(phys_x & 0xFFU);
    } else if (count >= 2U) {
        packet[2] = 0x40U;
    }
    if (input.pressed2) {
        packet[8] = (uint8_t)((phys_y2 >> 8) & 0x0FU);
        packet[9] = (uint8_t)(phys_y2 & 0xFFU);
        packet[10] = (uint8_t)((phys_x2 >> 8) & 0x0FU);
        packet[11] = (uint8_t)(phys_x2 & 0xFFU);
    }
    return display_decode_touch_ex(packet, touch);
}
void display_set_backlight(bool on) { mock_backlight_on = on; }
bool display_backlight_enabled(void) { return mock_backlight_on; }
void display_get_diagnostics(DisplayDiagnostics *snapshot) { *snapshot = mock_display_diag; }
void control_bus_get_diagnostics(ControlBusDiagnostics *snapshot) { *snapshot = mock_bus_diag; }
void console_get_diagnostics(ConsoleDiagnostics *snapshot) { *snapshot = mock_console_diag; }
bool board_user_button_pressed(void) { return mock_user_button; }
bool board_msp_stack_usage(uint32_t *used_bytes, uint32_t *total_bytes)
{
    if (used_bytes == NULL || total_bytes == NULL) {
        return false;
    }
    *used_bytes = mock_msp_used;
    *total_bytes = mock_msp_total;
    return true;
}
uint32_t os_stack_count(void) { return 5U; }
bool os_stack_usage(uint32_t index, OsStackUsage *usage)
{
    if (usage == NULL || index >= 5U) {
        return false;
    }
    *usage = mock_stacks[index];
    return true;
}
const uint8_t *display_font_memory(size_t *capacity) { *capacity = 0; return NULL; }

bool display_bkpsram_read_words(uint32_t offset_bytes, uint32_t *words, size_t word_count)
{
    size_t i;
    uint32_t word_offset;
    if (words == NULL || (offset_bytes & 3U) != 0U ||
        offset_bytes > sizeof mock_bkpsram ||
        word_count > (sizeof mock_bkpsram - offset_bytes) / sizeof(uint32_t)) {
        return false;
    }
    word_offset = offset_bytes / 4U;
    for (i = 0U; i < word_count; ++i) {
        words[i] = mock_bkpsram[word_offset + i];
    }
    return true;
}

bool display_bkpsram_write_words(uint32_t offset_bytes, const uint32_t *words, size_t word_count)
{
    size_t i;
    uint32_t word_offset;
    if (words == NULL || (offset_bytes & 3U) != 0U ||
        offset_bytes > sizeof mock_bkpsram ||
        word_count > (sizeof mock_bkpsram - offset_bytes) / sizeof(uint32_t)) {
        return false;
    }
    bkpsram_write_calls++;
    word_offset = offset_bytes / 4U;
    for (i = 0U; i < word_count; ++i) {
        mock_bkpsram[word_offset + i] = words[i];
    }
    return true;
}

bool display_qspi_read(uint32_t offset, uint8_t *data, size_t bytes)
{
    uint32_t rel;
    if (data == NULL || bytes == 0U || offset < DISPLAY_QSPI_JOURNAL_BASE) {
        return false;
    }
    rel = offset - DISPLAY_QSPI_JOURNAL_BASE;
    if (rel >= DISPLAY_QSPI_JOURNAL_BYTES || bytes > DISPLAY_QSPI_JOURNAL_BYTES - rel) {
        return false;
    }
    qspi_read_calls++;
    memcpy(data, &mock_qspi[rel], bytes);
    return true;
}

void display_qspi_set_ota_quiesced(bool quiesced)
{
    if (quiesced && !mock_ota_quiesced) {
        ota_quiesce_enable_calls++;
    } else if (!quiesced && mock_ota_quiesced) {
        ota_quiesce_disable_calls++;
    }
    mock_ota_quiesced = quiesced;
}

bool display_qspi_ota_quiesced(void)
{
    return mock_ota_quiesced;
}

bool display_qspi_erase_4k(uint32_t offset)
{
    uint32_t rel;
    if (offset < DISPLAY_QSPI_JOURNAL_BASE || (offset & 0xFFFU) != 0U) {
        return false;
    }
    rel = offset - DISPLAY_QSPI_JOURNAL_BASE;
    if (rel + 4096U > DISPLAY_QSPI_JOURNAL_BYTES) {
        return false;
    }
    qspi_erase_calls++;
    simulated_os_ms += qspi_latency_ms;
    memset(&mock_qspi[rel], 0xFF, 4096U);
    return true;
}

bool display_qspi_write(uint32_t offset, const uint8_t *data, size_t bytes)
{
    uint32_t rel;
    size_t i;
    if (data == NULL || bytes == 0U || offset < DISPLAY_QSPI_JOURNAL_BASE) {
        return false;
    }
    rel = offset - DISPLAY_QSPI_JOURNAL_BASE;
    if (rel >= DISPLAY_QSPI_JOURNAL_BYTES || bytes > DISPLAY_QSPI_JOURNAL_BYTES - rel) {
        return false;
    }
    qspi_write_calls++;
    simulated_os_ms += qspi_latency_ms;
    for (i = 0U; i < bytes; ++i) {
        mock_qspi[rel + i] &= data[i];
    }
    return true;
}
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

static void click_button_obj(lv_obj_t *btn)
{
    lv_area_t area;
    assert(btn != NULL && lv_obj_is_visible(btn));
    assert(!lv_obj_has_state(btn, LV_STATE_DISABLED));
    lv_obj_get_coords(btn, &area);
    assert(area.x1 >= 0 && area.y1 >= 0 &&
           area.x2 < (int32_t)DISPLAY_WIDTH && area.y2 < (int32_t)DISPLAY_HEIGHT);
    input.x = (uint16_t)((area.x1 + area.x2) / 2);
    input.y = (uint16_t)((area.y1 + area.y2) / 2);
    input.pressed = true;
    advance(2);
    input.pressed = false;
    advance(3);
}

static lv_obj_t *find_header_button(const char *exact_text)
{
    lv_obj_t *root = lv_screen_active();
    uint32_t i;
    for (i = 0U; i < lv_obj_get_child_count(root); ++i) {
        lv_obj_t *child = lv_obj_get_child(root, (int32_t)i);
        if (lv_obj_is_visible(child) && lv_obj_check_type(child, &lv_button_class) &&
            lv_obj_get_child_count(child) > 0U) {
            lv_obj_t *cap = lv_obj_get_child(child, 0);
            if (lv_obj_check_type(cap, &lv_label_class) &&
                strcmp(lv_label_get_text(cap), exact_text) == 0) {
                return child;
            }
        }
    }
    return NULL;
}

static lv_obj_t *find_row_fav_button(const char *track_substr)
{
    lv_obj_t *track_lbl = find_label(lv_screen_active(), track_substr, true);
    lv_obj_t *track_btn;
    lv_obj_t *list_obj;
    lv_area_t track_area;
    uint32_t i;
    assert(track_lbl != NULL);
    track_btn = lv_obj_get_parent(track_lbl);
    list_obj = lv_obj_get_parent(track_btn);
    lv_obj_get_coords(track_btn, &track_area);
    for (i = 0U; i < lv_obj_get_child_count(list_obj); ++i) {
        lv_obj_t *child = lv_obj_get_child(list_obj, (int32_t)i);
        if (child != track_btn && lv_obj_is_visible(child) &&
            lv_obj_check_type(child, &lv_button_class)) {
            lv_area_t area;
            lv_obj_get_coords(child, &area);
            if (area.y1 == track_area.y1 && area.x1 > track_area.x2) {
                return child;
            }
        }
    }
    return NULL;
}

static void click(const char *text);

static void browser_and_queue_check(void)
{
    lv_obj_t *up_lbl;
    lv_obj_t *up_btn;
    lv_obj_t *row_fav_btn;
    lv_obj_t *prev_lbl;
    lv_obj_t *next_lbl;
    MetadataResult saved_pic = metadata.picture_result;

    metadata.picture_result = METADATA_NONE;

    /* Verify root header on Library view: 4 mode tabs + Stats + USB + Now visible; Fav / Lyrics / Now playing hidden. */
    assert(find_header_button("All") != NULL);
    assert(find_header_button("Folders") != NULL);
    assert(find_header_button("Lists") != NULL);
    assert(find_header_button("Favs") != NULL);
    assert(find_header_button("Stats") != NULL);
    assert(find_header_button("USB") != NULL);
    assert(find_header_button("Now") != NULL);
    assert(find_header_button("Fav") == NULL);
    assert(find_header_button("Fav *") == NULL);
    assert(find_header_button("Lyrics") == NULL);
    assert(label(lv_screen_active(), "Now playing") == NULL);

    up_lbl = find_label(lv_screen_active(), "Up", true);
    assert(up_lbl != NULL);
    up_btn = lv_obj_get_parent(up_lbl);
    assert(lv_obj_has_state(up_btn, LV_STATE_DISABLED));

    /* Folders tab: root "0:" shows subfolders Album & Music + direct file z.mp3. */
    click_button_obj(find_header_button("Folders"));
    assert(label(lv_screen_active(), "0: | 2 folders, 1 tracks") != NULL);
    assert(lv_obj_has_state(up_btn, LV_STATE_DISABLED));
    assert(find_label(lv_screen_active(), "[Folder] Album  (1)", true) != NULL);
    assert(find_label(lv_screen_active(), "[Folder] Music  (1)", true) != NULL);
    assert(find_label(lv_screen_active(), "z.mp3", true) != NULL);

    /* Drill into Album -> Up becomes enabled, another.mp3 appears (1-track folder queue). */
    click("[Folder] Album");
    assert(label(lv_screen_active(), "0:/Album | 0 folders, 1 tracks") != NULL);
    assert(!lv_obj_has_state(up_btn, LV_STATE_DISABLED));
    assert(find_label(lv_screen_active(), "another.mp3", true) != NULL);
    assert(find_label(lv_screen_active(), "z.mp3", true) == NULL);

    click("another.mp3");
    advance(4);
    assert(player.state == PLAYER_PLAYING && strcmp(selected_path, paths[1]) == 0);
    assert(last_play_start_ms == 0U);
    assert(find_header_button("All") == NULL && find_header_button("Folders") == NULL);
    assert(find_header_button("Fav") != NULL && find_header_button("Lyrics") != NULL);

    /* In Repeat All mode, 1-track folder queue wraps another.mp3 to itself on EOF rather than z.mp3! */
    click("Seq");
    assert(find_label(lv_screen_active(), "All", true) != NULL);
    player.state = PLAYER_STOPPED;
    player.completed = true;
    advance(4);
    assert(player.state == PLAYER_PLAYING && strcmp(selected_path, paths[1]) == 0);

    /* Return to Seq mode -> Return to Library -> click Up back to "0:". */
    click("All");
    click("One");
    click("Shuf");
    assert(find_label(lv_screen_active(), "Seq", true) != NULL);
    click("Library");
    advance(4);
    assert(label(lv_screen_active(), "0:/Album | 0 folders, 1 tracks") != NULL);
    click("Up");
    assert(label(lv_screen_active(), "0: | 2 folders, 1 tracks") != NULL);
    assert(lv_obj_has_state(up_btn, LV_STATE_DISABLED));

    /* Lists tab -> Chill Mix ([2, 0] = z.mp3 then 中文.mp3). */
    click_button_obj(find_header_button("Lists"));
    assert(label(lv_screen_active(), "Playlists | 1 lists") != NULL);
    assert(lv_obj_has_state(up_btn, LV_STATE_DISABLED));
    assert(find_label(lv_screen_active(), "[List] Chill Mix  (2)", true) != NULL);

    click("[List] Chill Mix");
    assert(label(lv_screen_active(), "Chill Mix | 2 tracks") != NULL);
    assert(!lv_obj_has_state(up_btn, LV_STATE_DISABLED));
    assert(find_label(lv_screen_active(), "z.mp3", true) != NULL);
    assert(find_label(lv_screen_active(), "\xE4\xB8\xAD\xE6\x96\x87.mp3", true) != NULL);

    click("z.mp3");
    advance(4);
    assert(player.state == PLAYER_PLAYING && strcmp(selected_path, paths[2]) == 0);
    click(LV_SYMBOL_NEXT);
    assert(player.state == PLAYER_PLAYING && strcmp(selected_path, paths[0]) == 0);
    click(LV_SYMBOL_PREV);
    assert(player.state == PLAYER_PLAYING && strcmp(selected_path, paths[2]) == 0);

    /* Toggle Fav on Now playing header (z.mp3 -> Fav *). */
    {
        uint32_t qspi_before = qspi_write_calls;
        assert(find_header_button("Fav") != NULL);
        click_button_obj(find_header_button("Fav"));
        assert(find_header_button("Fav *") != NULL);
        assert(qspi_write_calls > qspi_before);
    }

    /* Switch to Library -> Up from Chill Mix -> All tab -> toggle row Fav on another.mp3 without starting playback. */
    click("Library");
    advance(4);
    click("Up");
    assert(label(lv_screen_active(), "Playlists | 1 lists") != NULL);
    assert(lv_obj_has_state(up_btn, LV_STATE_DISABLED));

    click_button_obj(find_header_button("All"));
    assert(label(lv_screen_active(), "3 tracks") != NULL);
    row_fav_btn = find_row_fav_button("another.mp3");
    assert(row_fav_btn != NULL);
    assert(strcmp(lv_label_get_text(lv_obj_get_child(row_fav_btn, 0)), "Fav") == 0);
    click_button_obj(row_fav_btn);
    assert(strcmp(selected_path, paths[2]) == 0); /* Toggling row Fav does not switch tracks! */
    row_fav_btn = find_row_fav_button("another.mp3");
    assert(row_fav_btn != NULL);
    assert(strcmp(lv_label_get_text(lv_obj_get_child(row_fav_btn, 0)), "Fav*") == 0);

    /* Switch to Favs tab -> start playback from Favs -> unfavorite all tracks while playing (Review Focus #5). */
    click_button_obj(find_header_button("Favs"));
    assert(lv_obj_has_state(up_btn, LV_STATE_DISABLED));
    assert(label(lv_screen_active(), "Favorites | 2 tracks") != NULL);
    assert(find_label(lv_screen_active(), "z.mp3", true) != NULL);
    assert(find_label(lv_screen_active(), "another.mp3", true) != NULL);
    assert(find_label(lv_screen_active(), "\xE4\xB8\xAD\xE6\x96\x87.mp3", true) == NULL);

    click("z.mp3");
    advance(4);
    assert(player.state == PLAYER_PLAYING && strcmp(selected_path, paths[2]) == 0);
    assert(find_header_button("Fav *") != NULL);
    click(LV_SYMBOL_NEXT);
    assert(player.state == PLAYER_PLAYING && strcmp(selected_path, paths[1]) == 0);
    assert(find_header_button("Fav *") != NULL);

    /* Unfavorite currently playing track (another.mp3) via header Fav * button. */
    click_button_obj(find_header_button("Fav *"));
    assert(find_header_button("Fav") != NULL);
    assert(player.state == PLAYER_PLAYING && strcmp(selected_path, paths[1]) == 0);

    /* Unfavorite the remaining favorite (z.mp3) from Favs tab row button while audio continues playing. */
    click("Library");
    advance(4);
    assert(label(lv_screen_active(), "Favorites | 1 tracks") != NULL);
    row_fav_btn = find_row_fav_button("z.mp3");
    assert(row_fav_btn != NULL);
    click_button_obj(row_fav_btn);
    assert(label(lv_screen_active(), "Favorites | 0 tracks") != NULL);
    assert(player.state == PLAYER_PLAYING && strcmp(selected_path, paths[1]) == 0);

    /* Return to Now playing: playback continues cleanly and Prev/Next are safely disabled! */
    click("Now");
    advance(4);
    assert(player.state == PLAYER_PLAYING && label(lv_screen_active(), "Playing") != NULL);
    prev_lbl = find_label(lv_screen_active(), LV_SYMBOL_PREV, true);
    next_lbl = find_label(lv_screen_active(), LV_SYMBOL_NEXT, true);
    assert(prev_lbl != NULL && lv_obj_has_state(lv_obj_get_parent(prev_lbl), LV_STATE_DISABLED));
    assert(next_lbl != NULL && lv_obj_has_state(lv_obj_get_parent(next_lbl), LV_STATE_DISABLED));

    /* Even in Repeat All / Shuffle, Prev/Next stay disabled and EOF stops cleanly when queue is empty. */
    click("Seq");
    assert(find_label(lv_screen_active(), "All", true) != NULL);
    assert(lv_obj_has_state(lv_obj_get_parent(prev_lbl), LV_STATE_DISABLED));
    assert(lv_obj_has_state(lv_obj_get_parent(next_lbl), LV_STATE_DISABLED));
    player.state = PLAYER_STOPPED;
    player.completed = true;
    advance(4);
    assert(player.state == PLAYER_STOPPED && label(lv_screen_active(), "Stopped") != NULL);
    click("All");
    click("One");
    click("Shuf");
    assert(find_label(lv_screen_active(), "Seq", true) != NULL);

    /* Return to All tab on Library view for subsequent checks. */
    click("Library");
    advance(4);
    click_button_obj(find_header_button("All"));
    assert(label(lv_screen_active(), "3 tracks") != NULL);
    assert(label(lv_screen_active(), "\xE4\xB8\xAD\xE6\x96\x87.mp3") != NULL);

    metadata.picture_result = saved_pic;
}

static void boot_resume_and_persistence_check(const uint8_t *font, size_t font_bytes, bool check_glyphs)
{
    PersistState seed;
    PersistState loaded;
    PlayerUiDiagnostics diag;
    lv_obj_t *status_lbl;
    lv_obj_t *view;
    lv_obj_t *slider = NULL;
    lv_area_t area;
    uint32_t i;
    uint32_t bkp_before;
    uint32_t qspi_before;

    memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
    memset(mock_qspi, 0xFF, sizeof mock_qspi);
    bkpsram_write_calls = 0U;
    qspi_write_calls = 0U;
    qspi_erase_calls = 0U;
    (void)qspi_erase_calls;

    /* Pre-seed valid PersistState in QSPI (and wipe BKPSRAM to simulate cold USB power-on). */
    persist_defaults(&seed);
    seed.volume = 65U;
    seed.play_mode = 1U; /* PLAY_MODE_REPEAT_ALL ("All") */
    seed.queue_kind = (uint8_t)PERSIST_QUEUE_ALL;
    seed.last_track_hash = playlist_path_hash(paths[1]);
    seed.last_position_ms = 90000U;
    seed.last_duration_ms = 180000U;
    strcpy_s(seed.last_title, sizeof seed.last_title, "Saved Song");
    strcpy_s(seed.last_artist, sizeof seed.last_artist, "Saved Artist");
    assert(persist_toggle_favorite(&seed, playlist_path_hash(paths[2]), NULL));
    assert(persist_save(&seed, true));
    memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);

    memset(&player, 0, sizeof player);
    player.state = PLAYER_STOPPED;
    player.volume = 40U;
    library.status = LIBRARY_SCANNING;
    library.count = 3U;
    library.error = 0U;
    library.generation = 1U;
    memset(&metadata, 0, sizeof metadata);
    metadata.picture_result = METADATA_NONE;
    metadata.lyrics_result = LYRICS_EMPTY;
    selected_path[0] = '\0';
    seek_calls = 0U;
    last_seek_ms = 0U;
    last_play_start_ms = UINT32_MAX;

    assert(player_ui_init(font, font_bytes));
    advance(28);
    assert(label(lv_screen_active(), "DIGITAL AUDIO PLAYER") != NULL);
    library.status = LIBRARY_READY;
    advance(4);
    assert(label(lv_screen_active(), "DIGITAL AUDIO PLAYER") == NULL);

    /* Opens directly onto Now playing (Stopped) with saved Song/Artist, 01:30 / 03:00, Vol 65, All. */
    assert(player.state == PLAYER_STOPPED);
    assert(last_play_start_ms == UINT32_MAX);
    assert(label(lv_screen_active(), "Now playing") != NULL);
    assert(find_header_button("Library") != NULL);
    assert(label(lv_screen_active(), "Stopped") != NULL);
    assert(label(lv_screen_active(), "another.mp3") != NULL);
    assert(label(lv_screen_active(), "Saved Artist") != NULL);
    assert(label(lv_screen_active(), "01:30") != NULL);
    assert(label(lv_screen_active(), "03:00") != NULL);
    assert(player.volume == 65U && label(lv_screen_active(), "Vol 65") != NULL);
    assert(find_label(lv_screen_active(), "All", true) != NULL);

    /* Scrub seek_slider while still in pre-loaded Stopped state to ~00:45: no SEEK sent! */
    status_lbl = label(lv_screen_active(), "Stopped");
    assert(status_lbl != NULL);
    view = lv_obj_get_parent(status_lbl);
    for (i = 0U; i < lv_obj_get_child_count(view); ++i) {
        lv_obj_t *child = lv_obj_get_child(view, (int32_t)i);
        if (lv_obj_check_type(child, &lv_slider_class) &&
            lv_slider_get_max_value(child) == 1000) {
            slider = child;
            break;
        }
    }
    assert(slider != NULL && !lv_obj_has_state(slider, LV_STATE_DISABLED));
    lv_obj_get_coords(slider, &area);
    input.x = (uint16_t)(area.x1 + (area.x2 - area.x1) / 4);
    input.y = (uint16_t)((area.y1 + area.y2) / 2);
    input.pressed = true;
    advance(2);
    input.pressed = false;
    advance(3);
    assert(seek_calls == 0U && player.state == PLAYER_STOPPED);
    assert(label(lv_screen_active(), "01:30") == NULL);
    assert(label(lv_screen_active(), "00:4") != NULL);

    /* Click Play under async MCU Opening window -> keeps unified filename with postfix and preserves
     * "Saved Artist", then commits filename + ID3 artist/duration_ms to QSPI once metadata arrives. */
    simulate_pending_switch = true;
    metadata_available = false;
    click(LV_SYMBOL_PLAY);
    assert(strcmp(selected_path, paths[1]) == 0);
    assert(last_play_start_ms >= 40000U && last_play_start_ms <= 50000U);
    assert(label(lv_screen_active(), "Opening") != NULL);
    assert(label(lv_screen_active(), "another.mp3") != NULL);
    assert(label(lv_screen_active(), "Saved Artist") != NULL);
    assert(label(lv_screen_active(), "0:/Album") == NULL);

    player.command_pending = false;
    player.generation++;
    player.state = PLAYER_STARTING;
    player_ui_step(16);
    assert(label(lv_screen_active(), "Opening") != NULL);
    assert(label(lv_screen_active(), "another.mp3") != NULL);
    assert(label(lv_screen_active(), "Saved Artist") != NULL);

    simulate_pending_switch = false;
    player.state = PLAYER_PLAYING;
    player.sample_rate = 44100U;
    player.duration_ms = 210000U;
    player.seekable = true;
    player.completed = false;
    player.consumed_frames = ((uint64_t)last_play_start_ms * 44100ULL) / 1000ULL;
    strcpy_s(metadata.title, sizeof metadata.title, "Resumed ID3 Title");
    strcpy_s(metadata.artist, sizeof metadata.artist, "Resumed ID3 Artist");
    strcpy_s(metadata.album, sizeof metadata.album, "Resumed Album");
    metadata_available = true;
    qspi_before = qspi_write_calls;
    advance(2);
    assert(qspi_write_calls > qspi_before);
    assert(label(lv_screen_active(), "Playing") != NULL);
    assert(label(lv_screen_active(), "another.mp3") != NULL);
    assert(label(lv_screen_active(), "Resumed ID3 Title") == NULL);
    assert(label(lv_screen_active(), "Resumed ID3 Artist \xC2\xB7 Resumed Album") != NULL);
    memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
    assert(persist_load(&loaded));
    assert(strcmp(loaded.last_title, "another.mp3") == 0);
    assert(strcmp(loaded.last_artist, "Resumed ID3 Artist \xC2\xB7 Resumed Album") == 0);
    assert(loaded.last_duration_ms == 210000U);

    /* 5000 ms live playback tick writes BKPSRAM only (zero QSPI writes). */
    player.consumed_frames = 60ULL * 44100ULL;
    bkp_before = bkpsram_write_calls;
    qspi_before = qspi_write_calls;
    advance(105);
    assert(bkpsram_write_calls > bkp_before);
    assert(qspi_write_calls == qspi_before);
    assert(persist_load(&loaded) && loaded.last_position_ms == 60000U);

    /* Pause commits non-zero elapsed_ms to QSPI; Stop resets last_position_ms to 0U in QSPI. */
    player.consumed_frames = 75ULL * 44100ULL;
    advance(1);
    qspi_before = qspi_write_calls;
    click(LV_SYMBOL_PAUSE);
    assert(player.state == PLAYER_PAUSED && qspi_write_calls > qspi_before);
    memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
    assert(persist_load(&loaded) && loaded.last_position_ms == 75000U);
    assert(loaded.fav_count == 1U && loaded.fav_hashes[0] == playlist_path_hash(paths[2]));

    click(LV_SYMBOL_PLAY);
    assert(player.state == PLAYER_PLAYING);
    qspi_before = qspi_write_calls;
    click(LV_SYMBOL_STOP);
    assert(player.state == PLAYER_STOPPED && qspi_write_calls > qspi_before);
    memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
    assert(persist_load(&loaded) && loaded.last_position_ms == 0U);
    assert(loaded.last_track_hash == playlist_path_hash(paths[1]));

    player_ui_get_diagnostics(&diag);
    assert(diag.fault == 0U && diag.frames != 0U);
    if (font != NULL && check_glyphs) {
        assert(diag.missing_glyphs == 0U);
    }

    /* Playlist queue persistence + missing-track fallback to Library view on card swap. */
    lv_deinit();
    memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
    memset(mock_qspi, 0xFF, sizeof mock_qspi);
    persist_defaults(&seed);
    seed.volume = 55U;
    seed.play_mode = 0U;
    seed.queue_kind = (uint8_t)PERSIST_QUEUE_PLAYLIST;
    seed.queue_hash = playlist_path_hash("0:/Lists/Chill Mix.m3u8");
    seed.last_track_hash = playlist_path_hash(paths[2]);
    seed.last_position_ms = 12000U;
    seed.last_duration_ms = 180000U;
    assert(persist_save(&seed, true));
    library.status = LIBRARY_READY;
    selected_path[0] = '\0';
    last_play_start_ms = UINT32_MAX;
    assert(player_ui_init(font, font_bytes));
    advance(30);
    assert(label(lv_screen_active(), "Now playing") != NULL);
    click(LV_SYMBOL_PLAY);
    assert(strcmp(selected_path, paths[2]) == 0 && last_play_start_ms == 12000U);

    /* Async rapid Next -> Prev -> Next coalesces QSPI writes to zero while pending,
     * then commits arriving ID3 title/artist/duration_ms to QSPI once (before Pause/Stop). */
    simulate_pending_switch = true;
    metadata_available = false;
    qspi_before = qspi_write_calls;
    click(LV_SYMBOL_NEXT);
    assert(strcmp(selected_path, paths[0]) == 0);
    assert(qspi_write_calls == qspi_before);
    click(LV_SYMBOL_PREV);
    assert(strcmp(selected_path, paths[2]) == 0);
    assert(qspi_write_calls == qspi_before);
    click(LV_SYMBOL_NEXT);
    assert(strcmp(selected_path, paths[0]) == 0);
    assert(label(lv_screen_active(), "Opening") != NULL);
    assert(qspi_write_calls == qspi_before);
    simulate_pending_switch = false;
    player.command_pending = false;
    player.generation++;
    player.state = PLAYER_PLAYING;
    player.sample_rate = 44100U;
    player.duration_ms = 245000U;
    player.seekable = true;
    player.completed = false;
    player.consumed_frames = 0ULL;
    strcpy_s(metadata.title, sizeof metadata.title, "Async Next Song");
    strcpy_s(metadata.artist, sizeof metadata.artist, "Async Next Artist");
    metadata.album[0] = '\0';
    metadata_available = true;
    advance(2);
    assert(qspi_write_calls == qspi_before + 1U);
    memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
    assert(persist_load(&loaded));
    assert(strcmp(loaded.last_title, "\xE4\xB8\xAD\xE6\x96\x87.mp3") == 0);
    assert(strcmp(loaded.last_artist, "Async Next Artist") == 0);
    assert(loaded.last_duration_ms == 245000U);

    /* 120 ms deadline flushes track change if metadata is delayed, and late metadata still updates QSPI. */
    simulate_pending_switch = true;
    metadata_available = false;
    qspi_before = qspi_write_calls;
    click(LV_SYMBOL_PREV);
    assert(strcmp(selected_path, paths[2]) == 0);
    assert(qspi_write_calls == qspi_before);
    simulate_pending_switch = false;
    player.command_pending = false;
    player.generation++;
    player.state = PLAYER_PLAYING;
    player.duration_ms = 195000U;
    advance(3);
    assert(qspi_write_calls == qspi_before + 1U);
    strcpy_s(metadata.title, sizeof metadata.title, "Late ID3 Song");
    strcpy_s(metadata.artist, sizeof metadata.artist, "Late ID3 Artist");
    metadata_available = true;
    advance(1);
    assert(qspi_write_calls == qspi_before + 2U);
    memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
    assert(persist_load(&loaded));
    assert(strcmp(loaded.last_title, "z.mp3") == 0);
    assert(strcmp(loaded.last_artist, "Late ID3 Artist") == 0);
    assert(loaded.last_duration_ms == 195000U);

    /* SY-RTOS prio-0 preemption: player_audio_task preempts os_event_set inside player_request(PLAY),
     * clearing command_pending, incrementing generation, and entering PLAYER_STARTING with metadata == NULL
     * until prefill finishes -> 0 QSPI writes while PLAYER_STARTING, 1 QSPI write once metadata arrives. */
    {
        uint32_t gen_before = player.generation;
        simulate_prio0_preemption = true;
        metadata_available = false;
        qspi_before = qspi_write_calls;
        click(LV_SYMBOL_NEXT);
        assert(strcmp(selected_path, paths[0]) == 0);
        assert(!player.command_pending && player.generation == gen_before + 1U);
        assert(player.state == PLAYER_STARTING && player_get_metadata() == NULL);
        assert(label(lv_screen_active(), "Opening") != NULL);
        assert(qspi_write_calls == qspi_before);
        player_ui_step(16);
        assert(player.state == PLAYER_STARTING && player_get_metadata() == NULL);
        assert(qspi_write_calls == qspi_before);

        simulate_prio0_preemption = false;
        player.state = PLAYER_PLAYING;
        player.sample_rate = 44100U;
        player.duration_ms = 205000U;
        player.seekable = true;
        player.completed = false;
        player.consumed_frames = 0ULL;
        strcpy_s(metadata.title, sizeof metadata.title, "Prio0 Preempt Song");
        strcpy_s(metadata.artist, sizeof metadata.artist, "Prio0 Preempt Artist");
        metadata.album[0] = '\0';
        metadata_available = true;
        advance(4);
        assert(qspi_write_calls == qspi_before + 1U);
        memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
        assert(persist_load(&loaded));
        assert(loaded.last_track_hash == playlist_path_hash(paths[0]));
        assert(strcmp(loaded.last_title, "\xE4\xB8\xAD\xE6\x96\x87.mp3") == 0);
        assert(strcmp(loaded.last_artist, "Prio0 Preempt Artist") == 0);
        assert(loaded.last_duration_ms == 205000U);

        /* Same prio-0 preemption on EOF auto-advance: 0 QSPI writes in PLAYER_STARTING, 1 once playing. */
        click("Seq");
        assert(find_label(lv_screen_active(), "All", true) != NULL);
        gen_before = player.generation;
        simulate_prio0_preemption = true;
        metadata_available = false;
        qspi_before = qspi_write_calls;
        player.state = PLAYER_STOPPED;
        player.completed = true;
        player_ui_step(16);
        assert(strcmp(selected_path, paths[2]) == 0);
        assert(!player.command_pending && player.generation == gen_before + 1U);
        assert(player.state == PLAYER_STARTING && player_get_metadata() == NULL);
        assert(qspi_write_calls == qspi_before);
        player_ui_step(16);
        assert(qspi_write_calls == qspi_before);

        simulate_prio0_preemption = false;
        player.state = PLAYER_PLAYING;
        player.sample_rate = 44100U;
        player.duration_ms = 172000U;
        player.seekable = true;
        player.completed = false;
        player.consumed_frames = 0ULL;
        strcpy_s(metadata.title, sizeof metadata.title, "Prio0 EOF Song");
        strcpy_s(metadata.artist, sizeof metadata.artist, "Prio0 EOF Artist");
        metadata.album[0] = '\0';
        metadata_available = true;
        advance(4);
        assert(qspi_write_calls == qspi_before + 1U);
        memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
        assert(persist_load(&loaded));
        assert(loaded.last_track_hash == playlist_path_hash(paths[2]));
        assert(strcmp(loaded.last_title, "z.mp3") == 0);
        assert(strcmp(loaded.last_artist, "Prio0 EOF Artist") == 0);
        assert(loaded.last_duration_ms == 172000U);
    }

    /* Partial queue fallback (track present on SD but absent from persisted playlist) syncs browser tab to All. */
    lv_deinit();
    memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
    memset(mock_qspi, 0xFF, sizeof mock_qspi);
    persist_defaults(&seed);
    seed.volume = 50U;
    seed.play_mode = 0U;
    seed.queue_kind = (uint8_t)PERSIST_QUEUE_PLAYLIST;
    seed.queue_hash = playlist_path_hash("0:/Lists/Chill Mix.m3u8");
    seed.last_track_hash = playlist_path_hash(paths[1]);
    seed.last_position_ms = 5000U;
    seed.last_duration_ms = 180000U;
    assert(persist_save(&seed, true));
    library.status = LIBRARY_READY;
    player.state = PLAYER_STOPPED;
    selected_path[0] = '\0';
    assert(player_ui_init(font, font_bytes));
    advance(30);
    assert(label(lv_screen_active(), "Now playing") != NULL);
    click("Library");
    assert(label(lv_screen_active(), "3 tracks") != NULL);
    assert(label(lv_screen_active(), "Chill Mix | 2 tracks") == NULL);

    lv_deinit();
    memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
    memset(mock_qspi, 0xFF, sizeof mock_qspi);
    persist_defaults(&seed);
    seed.volume = 70U;
    seed.last_track_hash = playlist_path_hash("0:/Missing/deleted.mp3");
    assert(persist_save(&seed, true));
    library.status = LIBRARY_READY;
    player.state = PLAYER_STOPPED;
    selected_path[0] = '\0';
    assert(player_ui_init(font, font_bytes));
    advance(30);
    assert(find_header_button("All") != NULL && find_header_button("Now") != NULL);
    assert(player.volume == 70U);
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

static lv_obj_t *now_view_from_status(void)
{
    lv_obj_t *status = label(lv_screen_active(), "Playing");
    if (status == NULL) {
        status = label(lv_screen_active(), "Opening");
    }
    if (status == NULL) {
        status = label(lv_screen_active(), "Paused");
    }
    if (status == NULL) {
        status = label(lv_screen_active(), "Stopped");
    }
    assert(status != NULL);
    return lv_obj_get_parent(status);
}

static lv_obj_t *now_cover_image(void)
{
    lv_obj_t *view = now_view_from_status();
    uint32_t index;
    for (index = 0; index < lv_obj_get_child_count(view); ++index) {
        lv_obj_t *child = lv_obj_get_child(view, (int32_t)index);
        if (lv_obj_check_type(child, &lv_image_class) &&
            lv_obj_get_width(child) == (int32_t)BOOT_SPLASH_COVER_SIZE) {
            return child;
        }
    }
    return NULL;
}

static lv_obj_t *now_backdrop_image(void)
{
    lv_obj_t *view = now_view_from_status();
    uint32_t index;
    for (index = 0; index < lv_obj_get_child_count(view); ++index) {
        lv_obj_t *child = lv_obj_get_child(view, (int32_t)index);
        if (lv_obj_check_type(child, &lv_image_class) &&
            lv_obj_get_width(child) == (int32_t)DISPLAY_WIDTH) {
            return child;
        }
    }
    return NULL;
}

static lv_obj_t *now_cover_progress_arc(void)
{
    lv_obj_t *view = now_view_from_status();
    uint32_t index;
    for (index = 0; index < lv_obj_get_child_count(view); ++index) {
        lv_obj_t *child = lv_obj_get_child(view, (int32_t)index);
        if (lv_obj_check_type(child, &lv_arc_class) &&
            lv_arc_get_min_value(child) == 0 && lv_arc_get_max_value(child) == 1000) {
            return child;
        }
    }
    return NULL;
}

static lv_obj_t *boot_vinyl_image(void)
{
    lv_obj_t *title = label(lv_screen_active(), "SY-RTOS");
    lv_obj_t *view;
    uint32_t index;
    assert(title != NULL);
    view = lv_obj_get_parent(title);
    for (index = 0; index < lv_obj_get_child_count(view); ++index) {
        lv_obj_t *child = lv_obj_get_child(view, (int32_t)index);
        if (lv_obj_check_type(child, &lv_image_class)) {
            return child;
        }
    }
    return NULL;
}

static uint32_t fnv1a_bytes(const uint8_t *data, size_t len)
{
    uint32_t hash = 2166136261U;
    size_t i;
    for (i = 0U; i < len; ++i) {
        hash ^= (uint32_t)data[i];
        hash *= 16777619U;
    }
    return hash;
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
        assert(framebuffer[(size_t)(area.y1 + 4) * DISPLAY_WIDTH + (size_t)(area.x1 + 4)] == 0xf800);
        /* Top-left corner pixel is clipped by the anti-aliased rounded mask rather than solid red. */
        assert(framebuffer[(size_t)area.y1 * DISPLAY_WIDTH + (size_t)area.x1] != 0xf800);
    }
}

static void artwork_palette_and_mask_check(void)
{
    uint32_t pixels[32U * 32U];
    lv_draw_buf_t buf;
    UiArtworkPalette def;
    UiArtworkPalette crimson;
    UiArtworkPalette ocean;
    UiArtworkPalette gray;
    size_t i;

    memset(&buf, 0, sizeof buf);
    buf.header.magic = LV_IMAGE_HEADER_MAGIC;
    buf.header.cf = LV_COLOR_FORMAT_ARGB8888;
    buf.header.w = 32U;
    buf.header.h = 32U;
    buf.header.stride = 32U * sizeof(uint32_t);
    buf.data_size = sizeof pixels;
    buf.data = (uint8_t *)pixels;

    ui_artwork_default_palette(&def);
    assert(def.accent != 0U && def.accent_glow != 0U && def.on_accent != 0U);

    /* Solid crimson artwork extracts a warm red-dominant accent with tinted surface. */
    for (i = 0U; i < 32U * 32U; ++i) {
        pixels[i] = 0xFFDC2626U;
    }
    ui_artwork_extract_palette(&buf, &crimson);
    assert(((crimson.accent >> 16) & 0xFFU) > ((crimson.accent >> 8) & 0xFFU));
    assert(((crimson.accent >> 16) & 0xFFU) > (crimson.accent & 0xFFU));
    assert(crimson.surface_tint != def.surface_tint);

    /* Solid ocean-cyan artwork extracts a cool blue/cyan-dominant accent. */
    for (i = 0U; i < 32U * 32U; ++i) {
        pixels[i] = 0xFF0EA5E9U;
    }
    ui_artwork_extract_palette(&buf, &ocean);
    assert((ocean.accent & 0xFFU) > ((ocean.accent >> 16) & 0xFFU));
    assert(ocean.accent != crimson.accent);

    /* Pure monochrome gray falls back cleanly to the default Hi-Fi cyan palette. */
    for (i = 0U; i < 32U * 32U; ++i) {
        pixels[i] = 0xFF555555U;
    }
    ui_artwork_extract_palette(&buf, &gray);
    assert(gray.accent == def.accent && gray.surface_tint == def.surface_tint);

    /* Smoothstep S-curve palette interpolation covers endpoints, gentle ramp-in, midpoint, and on_accent blend. */
    {
        UiArtworkPalette blended;
        UiArtworkPalette early;
        UiArtworkPalette dark_from = crimson;
        UiArtworkPalette light_to = ocean;
        uint32_t dr_full;
        uint32_t dr_early;
        dark_from.on_accent = 0xF5F8FCU;
        light_to.on_accent = 0x071119U;
        ui_artwork_lerp_palette(&dark_from, &light_to, 0U, &blended);
        assert(blended.accent == dark_from.accent && blended.surface_tint == dark_from.surface_tint);
        assert(blended.on_accent == dark_from.on_accent);
        ui_artwork_lerp_palette(&dark_from, &light_to, 256U, &blended);
        assert(blended.accent == light_to.accent && blended.surface_tint == light_to.surface_tint);
        assert(blended.on_accent == light_to.on_accent);
        ui_artwork_lerp_palette(&dark_from, &light_to, 64U, &early);
        ui_artwork_lerp_palette(&dark_from, &light_to, 128U, &blended);
        assert(blended.accent != dark_from.accent && blended.accent != light_to.accent);
        assert(blended.on_accent != dark_from.on_accent && blended.on_accent != light_to.on_accent);
        /* Smoothstep at t=25% eases gently (~15.6%), strictly less than linear 25%. */
        dr_full = ((dark_from.accent >> 16) & 0xFFU) - ((light_to.accent >> 16) & 0xFFU);
        dr_early = ((dark_from.accent >> 16) & 0xFFU) - ((early.accent >> 16) & 0xFFU);
        assert(dr_early * 4U < dr_full);
    }

    /* Anti-aliased rounded mask zeroes outer corners, preserves center alpha, and blends edges. */
    for (i = 0U; i < 32U * 32U; ++i) {
        pixels[i] = 0xFF112233U;
    }
    ui_artwork_apply_rounded_mask(&buf, 8U);
    assert((pixels[0] >> 24) == 0U);
    assert((pixels[31] >> 24) == 0U);
    assert((pixels[31U * 32U] >> 24) == 0U);
    assert((pixels[31U * 32U + 31U] >> 24) == 0U);
    assert((pixels[16U * 32U + 16U] >> 24) == 255U);
    assert((pixels[2U * 32U + 2U] >> 24) > 0U && (pixels[2U * 32U + 2U] >> 24) < 255U);
}

static void assert_areas_inside_and_disjoint(lv_obj_t *const *objs, size_t count)
{
    size_t i;
    size_t j;
    for (i = 0U; i < count; ++i) {
        lv_area_t a;
        assert(objs[i] != NULL && lv_obj_is_visible(objs[i]));
        lv_obj_get_coords(objs[i], &a);
        assert(a.x1 >= 0 && a.y1 >= 0 &&
               a.x2 < (int32_t)DISPLAY_WIDTH && a.y2 < (int32_t)DISPLAY_HEIGHT);
        for (j = i + 1U; j < count; ++j) {
            lv_area_t b;
            lv_obj_get_coords(objs[j], &b);
            assert(a.x2 < b.x1 || b.x2 < a.x1 || a.y2 < b.y1 || b.y2 < a.y1);
        }
    }
}

static lv_obj_t *find_exact_label(lv_obj_t *object, const char *exact_text)
{
    uint32_t index;
    if (!lv_obj_is_visible(object)) return NULL;
    if (lv_obj_check_type(object, &lv_label_class) &&
        strcmp(lv_label_get_text(object), exact_text) == 0) {
        return object;
    }
    for (index = 0; index < lv_obj_get_child_count(object); ++index) {
        lv_obj_t *found = find_exact_label(lv_obj_get_child(object, (int32_t)index), exact_text);
        if (found != NULL) return found;
    }
    return NULL;
}

static void inspect_vis_curtain_widgets(lv_obj_t *vis_curtain,
                                        uint32_t *spec_bar_count,
                                        uint32_t *active_spec_bars,
                                        uint32_t *visible_peak_caps,
                                        uint32_t *vu_bar_count,
                                        int32_t *vu_min_val,
                                        int32_t *vu_max_val)
{
    uint32_t i;
    *spec_bar_count = 0U;
    *active_spec_bars = 0U;
    *visible_peak_caps = 0U;
    *vu_bar_count = 0U;
    *vu_min_val = 101;
    *vu_max_val = -1;
    assert(vis_curtain != NULL && lv_obj_is_visible(vis_curtain));
    for (i = 0U; i < lv_obj_get_child_count(vis_curtain); ++i) {
        lv_obj_t *child = lv_obj_get_child(vis_curtain, (int32_t)i);
        if (lv_obj_check_type(child, &lv_bar_class)) {
            int32_t val = lv_bar_get_value(child);
            (*vu_bar_count)++;
            if (val < *vu_min_val) *vu_min_val = val;
            if (val > *vu_max_val) *vu_max_val = val;
        } else if (lv_obj_check_type(child, &lv_obj_class)) {
            int32_t h = lv_obj_get_height(child);
            int32_t w = lv_obj_get_width(child);
            if (w >= 16 && w <= 36) {
                if (h == 2) {
                    if (lv_obj_is_visible(child)) {
                        (*visible_peak_caps)++;
                    }
                } else {
                    (*spec_bar_count)++;
                    if (h > 0 && lv_obj_is_visible(child)) {
                        (*active_spec_bars)++;
                    }
                }
            }
        }
    }
}

static void milestone_2b_visualizer_audio_mute_and_wav_check(const uint8_t *font, size_t font_bytes)
{
    PersistState loaded;
    lv_obj_t *hdr_objs[6];
    lv_obj_t *vol_objs[3];
    lv_obj_t *status_lbl;
    lv_obj_t *vol_slider = NULL;
    lv_obj_t *vis_lbl_l;
    lv_obj_t *vis_curtain;
    uint32_t spec_total = 0U;
    uint32_t spec_active = 0U;
    uint32_t peak_visible = 0U;
    uint32_t vu_count = 0U;
    int32_t vu_min = 0;
    int32_t vu_max = 0;
    uint32_t qspi_before;
    uint32_t i;

    memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
    memset(mock_qspi, 0xFF, sizeof mock_qspi);
    bkpsram_write_calls = 0U;
    qspi_write_calls = 0U;
    qspi_erase_calls = 0U;
    memset(&player, 0, sizeof player);
    player.state = PLAYER_STOPPED;
    player.volume = 40U;
    player.eq_preset = AUDIO_EQ_FLAT;
    player.output_route = AUDIO_ROUTE_HEADPHONE;
    player.muted = false;
    eq_calls = 0U;
    route_calls = 0U;
    mute_calls = 0U;
    stub_track_count = 4U;
    library.status = LIBRARY_READY;
    library.count = 4U;
    library.error = 0U;
    library.generation++;
    memset(&metadata, 0, sizeof metadata);
    metadata.picture_result = METADATA_NONE;
    metadata.lyrics_result = LYRICS_OK;
    metadata.lyrics.count = 2U;
    metadata.lyrics.lines[0].milliseconds = 0U;
    metadata.lyrics.lines[0].offset = 0U;
    metadata.lyrics.lines[1].milliseconds = 5000U;
    metadata.lyrics.lines[1].offset = 10U;
    strcpy_s(metadata.lyrics.text, sizeof metadata.lyrics.text, "First lrc");
    strcpy_s(metadata.lyrics.text + 10, sizeof metadata.lyrics.text - 10, "Second lrc");
    metadata_available = true;
    memset(&mock_spectrum, 0, sizeof mock_spectrum);

    assert(player_ui_init(font, font_bytes));
    advance(30);

    /* On Library view, Vis and Audio header buttons are hidden; 4 tracks (including .wav) are listed. */
    assert(find_header_button("Vis") == NULL);
    assert(find_header_button("Audio") == NULL);
    assert(label(lv_screen_active(), "4 tracks") != NULL);

    /* Select first MP3 track -> verify Now playing header layout and zero overlap inside 480x272. */
    click("\xE4\xB8\xAD\xE6\x96\x87.mp3");
    advance(4);
    assert(player.state == PLAYER_PLAYING);
    hdr_objs[0] = label(lv_screen_active(), "Now playing");
    hdr_objs[1] = find_header_button("Fav");
    hdr_objs[2] = find_header_button("Vis");
    hdr_objs[3] = find_header_button("Audio");
    hdr_objs[4] = find_header_button("Lyrics");
    hdr_objs[5] = find_header_button("Library");
    assert_areas_inside_and_disjoint(hdr_objs, 6U);

    status_lbl = label(lv_screen_active(), "Playing");
    assert(status_lbl != NULL);
    for (i = 0U; i < lv_obj_get_child_count(lv_obj_get_parent(status_lbl)); ++i) {
        lv_obj_t *child = lv_obj_get_child(lv_obj_get_parent(status_lbl), (int32_t)i);
        if (lv_obj_check_type(child, &lv_slider_class) &&
            lv_slider_get_max_value(child) == 100) {
            vol_slider = child;
            break;
        }
    }
    vol_objs[0] = status_lbl;
    vol_objs[1] = vol_slider;
    vol_objs[2] = lv_obj_get_parent(find_label(lv_screen_active(), "Mute", true));
    assert_areas_inside_and_disjoint(vol_objs, 3U);

    /* Verify mutual exclusion between Lyrics, Vis, and Audio curtains on (10, 4, 460x100). */
    assert(lv_obj_is_visible(now_cover_image()));
    assert(find_label(lv_screen_active(), "Flat", true) == NULL);

    click_button_obj(find_header_button("Lyrics"));
    assert(!lv_obj_is_visible(now_cover_image()));
    assert(label(lv_screen_active(), "Second lrc") != NULL);

    /* Opening Vis closes Lyrics. */
    for (i = 0U; i < SPECTRUM_BANDS; ++i) {
        mock_spectrum.bands[i] = (uint8_t)(40U + i * 5U);
    }
    mock_spectrum.vu_left = 82U;
    mock_spectrum.vu_right = 68U;
    mock_spectrum.sequence = 1U;

    click_button_obj(find_header_button("Vis"));
    assert(label(lv_screen_active(), "Second lrc") == NULL);
    assert(!lv_obj_is_visible(now_cover_image()));
    vis_lbl_l = find_exact_label(lv_screen_active(), "L");
    assert(vis_lbl_l != NULL && find_exact_label(lv_screen_active(), "R") != NULL);
    vis_curtain = lv_obj_get_parent(vis_lbl_l);
    inspect_vis_curtain_widgets(vis_curtain, &spec_total, &spec_active, &peak_visible,
                                &vu_count, &vu_min, &vu_max);
    assert(spec_total == SPECTRUM_BANDS && spec_active == SPECTRUM_BANDS);
    assert(peak_visible == SPECTRUM_BANDS);
    assert(vu_count == 2U && vu_min == 68 && vu_max == 82);

    /* Pausing decays all 12 spectrum bars, peak-hold caps, and L/R VU meters cleanly to 0. */
    click(LV_SYMBOL_PAUSE);
    assert(player.state == PLAYER_PAUSED);
    advance(60);
    inspect_vis_curtain_widgets(vis_curtain, &spec_total, &spec_active, &peak_visible,
                                &vu_count, &vu_min, &vu_max);
    assert(spec_total == SPECTRUM_BANDS && spec_active == 0U && peak_visible == 0U);
    assert(vu_count == 2U && vu_min == 0 && vu_max == 0);

    /* Resuming re-animates spectrum & VU; clicking Mute toggles to Muted and decays to 0. */
    click(LV_SYMBOL_PLAY);
    advance(2);
    inspect_vis_curtain_widgets(vis_curtain, &spec_total, &spec_active, &peak_visible,
                                &vu_count, &vu_min, &vu_max);
    assert(spec_active == SPECTRUM_BANDS && vu_min == 68 && vu_max == 82);

    click("Mute");
    assert(mute_calls == 1U && last_mute_val && player.muted);
    assert(find_label(lv_screen_active(), "Muted", true) != NULL);
    advance(60);
    inspect_vis_curtain_widgets(vis_curtain, &spec_total, &spec_active, &peak_visible,
                                &vu_count, &vu_min, &vu_max);
    assert(spec_active == 0U && peak_visible == 0U && vu_min == 0 && vu_max == 0);

    /* Tapping Muted restores Mute (0) and re-animates bars. */
    click("Muted");
    assert(mute_calls == 2U && !last_mute_val && !player.muted);
    assert(find_label(lv_screen_active(), "Mute", true) != NULL);
    assert(find_label(lv_screen_active(), "Muted", true) == NULL);
    advance(2);
    inspect_vis_curtain_widgets(vis_curtain, &spec_total, &spec_active, &peak_visible,
                                &vu_count, &vu_min, &vu_max);
    assert(spec_active == SPECTRUM_BANDS && vu_min == 68 && vu_max == 82);

    /* Opening Audio closes Vis; Opening Lyrics closes Audio; toggling Lyrics returns to cover card. */
    click_button_obj(find_header_button("Audio"));
    assert(!lv_obj_is_visible(vis_curtain));
    assert(find_label(lv_screen_active(), "Flat", true) != NULL);
    assert(find_label(lv_screen_active(), "Bass", true) != NULL);
    assert(find_label(lv_screen_active(), "Vocal", true) != NULL);
    assert(find_label(lv_screen_active(), "Rock", true) != NULL);
    assert(find_label(lv_screen_active(), "HP", true) != NULL);
    assert(find_label(lv_screen_active(), "Spk", true) != NULL);
    assert(find_label(lv_screen_active(), "Both", true) != NULL);
    assert(label(lv_screen_active(), "MP3 44.1 kHz") != NULL);

    /* Upsampled MPEG-2 rate formatting check (22050 -> 44100 Hz = "MP3 22.1->44.1 kHz"). */
    player.source_sample_rate = 22050U;
    advance(1);
    assert(label(lv_screen_active(), "MP3 22.1->44.1 kHz") != NULL);
    player.source_sample_rate = 44100U;

    /* Select Bass EQ + Spk output route -> verify commands sent and persisted to QSPI. */
    qspi_before = qspi_write_calls;
    click("Bass");
    assert(eq_calls == 1U && last_eq_preset == AUDIO_EQ_BASS && player.eq_preset == AUDIO_EQ_BASS);
    assert(qspi_write_calls > qspi_before);

    qspi_before = qspi_write_calls;
    click("Spk");
    assert(route_calls == 1U && last_output_route == AUDIO_ROUTE_SPEAKER &&
           player.output_route == AUDIO_ROUTE_SPEAKER);
    assert(qspi_write_calls > qspi_before);

    memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
    assert(persist_load(&loaded));
    assert(loaded.eq_preset == (uint8_t)AUDIO_EQ_BASS);
    assert(loaded.output_route == (uint8_t)AUDIO_ROUTE_SPEAKER);

    /* Opening Lyrics closes Audio; second Lyrics tap restores cover card. */
    click_button_obj(find_header_button("Lyrics"));
    assert(find_label(lv_screen_active(), "Flat", true) == NULL);
    assert(label(lv_screen_active(), "Second lrc") != NULL);
    click_button_obj(find_header_button("Lyrics"));
    assert(lv_obj_is_visible(now_cover_image()));

    /* Verify .wav track in Library (All & Folders) displays and plays cleanly with WAV badge. */
    click_button_obj(find_header_button("Library"));
    advance(4);
    click_button_obj(find_header_button("All"));
    {
        lv_obj_t *row_lbl = find_label(lv_screen_active(), "z.mp3", true);
        assert(row_lbl != NULL);
        lv_obj_scroll_to_y(lv_obj_get_parent(lv_obj_get_parent(row_lbl)), 80, LV_ANIM_OFF);
        advance(1);
    }
    assert(find_label(lv_screen_active(), "chime.wav", true) != NULL);
    click_button_obj(find_header_button("Folders"));
    assert(find_label(lv_screen_active(), "[Folder] SFX  (1)", true) != NULL);
    click("[Folder] SFX");
    assert(label(lv_screen_active(), "0:/SFX | 0 folders, 1 tracks") != NULL);
    click("chime.wav");
    advance(4);
    assert(player.state == PLAYER_PLAYING && strcmp(selected_path, paths[3]) == 0);
    assert(player.codec == TRACK_CODEC_WAV && player.sample_rate == 48000U);
    click_button_obj(find_header_button("Audio"));
    assert(label(lv_screen_active(), "WAV 48.0 kHz") != NULL);
    player.codec = TRACK_CODEC_M4A;
    player.sample_rate = 44100U;
    advance(2);
    assert(label(lv_screen_active(), "M4A 44.1 kHz") != NULL);
    player.codec = TRACK_CODEC_APE;
    advance(2);
    assert(label(lv_screen_active(), "APE 44.1 kHz") != NULL);
    player.codec = TRACK_CODEC_WAV;
    player.sample_rate = 48000U;
    advance(1);

    /* Cold boot (BKPSRAM wiped, QSPI retained) restores Bass EQ & Spk route; Mute starts false. */
    lv_deinit();
    memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
    player.state = PLAYER_STOPPED;
    player.eq_preset = AUDIO_EQ_FLAT;
    player.output_route = AUDIO_ROUTE_HEADPHONE;
    player.muted = false;
    eq_calls = 0U;
    route_calls = 0U;
    mute_calls = 0U;
    assert(player_ui_init(font, font_bytes));
    advance(30);
    assert(eq_calls == 1U && player.eq_preset == AUDIO_EQ_BASS);
    assert(route_calls == 1U && player.output_route == AUDIO_ROUTE_SPEAKER);
    assert(!player.muted && find_label(lv_screen_active(), "Mute", true) != NULL);
    assert(find_label(lv_screen_active(), "Muted", true) == NULL);

    stub_track_count = 3U;
}

static void milestone_2c_gestures_sleep_stats_and_usb_check(const uint8_t *font, size_t font_bytes)
{
    PersistState loaded;
    lv_obj_t *lib_hdr[8];
    lv_obj_t *stats_hdr[4];
    lv_obj_t *usb_hdr[2];
    lv_obj_t *stop_lbl;
    lv_obj_t *stop_btn;
    lv_area_t stop_area;
    uint32_t qspi_before;

    memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
    memset(mock_qspi, 0xFF, sizeof mock_qspi);
    bkpsram_write_calls = 0U;
    qspi_write_calls = 0U;
    qspi_erase_calls = 0U;
    qspi_latency_ms = 0U;
    memset(&player, 0, sizeof player);
    player.state = PLAYER_STOPPED;
    player.volume = 40U;
    player.max_refill_cycles = 216000U; /* 1000 us at 216 MHz */
    player.min_ring_bytes = 28672U;
    player.storage_errors = 1U;
    memset(&mock_display_diag, 0, sizeof mock_display_diag);
    mock_display_diag.qspi_error = 2U;
    mock_display_diag.touch_errors = 5U;
    memset(&mock_bus_diag, 0, sizeof mock_bus_diag);
    mock_bus_diag.failures = 3U;
    memset(&mock_console_diag, 0, sizeof mock_console_diag);
    mock_console_diag.ready = true;
    mock_console_diag.failures = 4U;
    mock_user_button = false;
    mock_backlight_on = true;
    usb_msc_calls = 0U;
    last_usb_msc_val = UINT32_MAX;
    simulate_usb_rescan_delay = false;
    stub_track_count = 3U;
    library.status = LIBRARY_READY;
    library.count = 3U;
    library.error = 0U;
    library.generation++;
    memset(&metadata, 0, sizeof metadata);
    metadata.picture_result = METADATA_NONE;
    metadata.lyrics_result = LYRICS_EMPTY;
    metadata_available = true;

    assert(player_ui_init(font, font_bytes));
    advance(30);
    assert(display_backlight_enabled());

    /* Verify all 8 Library header buttons are visible and disjoint inside 480x36. */
    lib_hdr[0] = find_header_button("All");
    lib_hdr[1] = find_header_button("Formats");
    lib_hdr[2] = find_header_button("Folders");
    lib_hdr[3] = find_header_button("Lists");
    lib_hdr[4] = find_header_button("Favs");
    lib_hdr[5] = find_header_button("Stats");
    lib_hdr[6] = find_header_button("USB");
    lib_hdr[7] = find_header_button("Now");
    assert_areas_inside_and_disjoint(lib_hdr, 8U);
    assert(!lv_obj_has_state(lib_hdr[6], LV_STATE_DISABLED));

    /* 1. PI11 Physical Button Gestures (#10): short press, double press, long press, pocket control. */
    click("\xE4\xB8\xAD\xE6\x96\x87.mp3");
    advance(4);
    assert(player.state == PLAYER_PLAYING && strcmp(selected_path, paths[0]) == 0);
    assert(find_header_button("Stats") == NULL && find_header_button("USB") == NULL);

    /* 1-sample noisy bounce is ignored by 2-sample debounce. */
    mock_user_button = true;
    advance(1);
    mock_user_button = false;
    advance(8);
    assert(player.state == PLAYER_PLAYING);

    /* Short press (2 pressed steps + release + 7 idle steps > 280 ms) -> Play -> Pause -> Resume. */
    mock_user_button = true;
    advance(2);
    mock_user_button = false;
    advance(7);
    assert(player.state == PLAYER_PAUSED && label(lv_screen_active(), "Paused") != NULL);

    mock_user_button = true;
    advance(2);
    mock_user_button = false;
    advance(7);
    assert(player.state == PLAYER_PLAYING && label(lv_screen_active(), "Playing") != NULL);

    /* Double press (2 short presses separated by 2 steps < 280 ms) -> Next track. */
    mock_user_button = true;
    advance(2);
    mock_user_button = false;
    advance(2);
    mock_user_button = true;
    advance(2);
    mock_user_button = false;
    advance(2);
    assert(player.state == PLAYER_PLAYING && strcmp(selected_path, paths[1]) == 0);
    advance(6);
    assert(player.state == PLAYER_PLAYING && strcmp(selected_path, paths[1]) == 0);

    /* Long press (14 pressed steps >= 600 ms) -> backlight true -> false without triggering Play/Pause on release. */
    assert(display_backlight_enabled());
    mock_user_button = true;
    advance(14);
    assert(!display_backlight_enabled());
    assert(player.state == PLAYER_PLAYING);
    mock_user_button = false;
    advance(8);
    assert(!display_backlight_enabled());
    assert(player.state == PLAYER_PLAYING);

    /* Short press while screen backlight is OFF toggles Pause -> Resume (pocket control, screen stays OFF). */
    mock_user_button = true;
    advance(2);
    mock_user_button = false;
    advance(7);
    assert(player.state == PLAYER_PAUSED && !display_backlight_enabled());

    mock_user_button = true;
    advance(2);
    mock_user_button = false;
    advance(7);
    assert(player.state == PLAYER_PLAYING && !display_backlight_enabled());

    /* Second long press toggles backlight false -> true without triggering Pause on release. */
    mock_user_button = true;
    advance(14);
    assert(display_backlight_enabled());
    assert(player.state == PLAYER_PLAYING);
    mock_user_button = false;
    advance(8);
    assert(display_backlight_enabled());
    assert(player.state == PLAYER_PLAYING);

    /* 2. On-Screen System Diagnostics (#11): live telemetry + 6 stack watermarks + sleep settings. */
    click("Library");
    advance(4);
    /* USB button is disabled while audio is actively playing! */
    assert(lv_obj_has_state(find_header_button("USB"), LV_STATE_DISABLED));
    click_button_obj(find_header_button("Stats"));
    advance(4);

    stats_hdr[0] = label(lv_screen_active(), "System stats");
    stats_hdr[1] = find_header_button("Sleep: 60s");
    stats_hdr[2] = find_header_button("Off");
    stats_hdr[3] = find_header_button("Back");
    assert_areas_inside_and_disjoint(stats_hdr, 4U);

    assert(label(lv_screen_active(), "refill 1000us") != NULL);
    assert(label(lv_screen_active(), "ring 28672B") != NULL);
    assert(label(lv_screen_active(), "SD:1") != NULL);
    assert(label(lv_screen_active(), "QSPI:2") != NULL);
    assert(label(lv_screen_active(), "I2C:3") != NULL);
    assert(label(lv_screen_active(), "UART:4") != NULL);
    assert(label(lv_screen_active(), "v1.0.0 (s0)") != NULL);
    assert(label(lv_screen_active(), "GFX ") != NULL);
    assert(label(lv_screen_active(), "ms D2D:") != NULL);
    assert(label(lv_screen_active(), "VS:") != NULL);
    assert(find_exact_label(lv_screen_active(), "audio") != NULL);
    assert(find_exact_label(lv_screen_active(), "reader") != NULL);
    assert(find_exact_label(lv_screen_active(), "status") != NULL);
    assert(find_exact_label(lv_screen_active(), "ui") != NULL);
    assert(find_exact_label(lv_screen_active(), "idle") != NULL);
    assert(find_exact_label(lv_screen_active(), "msp") != NULL);
    assert(label(lv_screen_active(), "1024/16384") != NULL);
    assert(label(lv_screen_active(), "6144/16384") != NULL);
    assert(label(lv_screen_active(), "768/4096") != NULL);
    {
        lv_obj_t *stats_body = lv_obj_get_parent(find_exact_label(lv_screen_active(), "audio"));
        lv_obj_t *all_stats_objs[25];
        uint32_t cnt = lv_obj_get_child_count(stats_body);
        uint32_t idx;
        assert(cnt == 21U);
        for (idx = 0U; idx < 4U; ++idx) {
            all_stats_objs[idx] = stats_hdr[idx];
        }
        for (idx = 0U; idx < cnt; ++idx) {
            all_stats_objs[4U + idx] = lv_obj_get_child(stats_body, (int32_t)idx);
        }
        assert_areas_inside_and_disjoint(all_stats_objs, 25U);
    }

    /* Verify render diagnostics populate frames, vsync_waits, dma2d_ops, and bounded frame timing. */
    {
        PlayerUiDiagnostics ui_diag;
        os_tick_step_on_read = 3U;
        advance(64);
        os_tick_step_on_read = 0U;
        player_ui_get_diagnostics(&ui_diag);
        assert(ui_diag.frames > 0U);
        assert(ui_diag.vsync_waits > 0U);
        assert(ui_diag.dma2d_ops > 0U);
        assert(mock_flush_is_last_count > 0U);
        assert(ui_diag.max_frame_ms >= 3U);
        assert(ui_diag.avg_frame_ms >= 3U && ui_diag.avg_frame_ms <= ui_diag.max_frame_ms);
    }

    /* Verify 250 ms live telemetry refresh updates refill_us dynamically. */
    player.max_refill_cycles = 432000U; /* 2000 us at 216 MHz */
    advance(6);
    assert(label(lv_screen_active(), "refill 2000us") != NULL);

    /* Cycle "Sleep: 60s" -> "Sleep: 30s" -> "Sleep: Off" -> "Sleep: Amb" -> "Sleep: 60s" -> "Sleep: 30s"
     * with simulated QSPI erase/write latency and verify render max_frame_ms/avg_frame_ms exclude flash stalls. */
    {
        PlayerUiDiagnostics diag_before;
        PlayerUiDiagnostics diag_after;
        uint32_t qspi_erase_before = qspi_erase_calls;
        uint32_t os_ms_before = simulated_os_ms;
        player_ui_get_diagnostics(&diag_before);
        qspi_before = qspi_write_calls;
        qspi_latency_ms = 80U;
        click_button_obj(find_header_button("Sleep: 60s"));
        assert(find_header_button("Sleep: 30s") != NULL);
        click_button_obj(find_header_button("Sleep: 30s"));
        assert(find_header_button("Sleep: Off") != NULL);
        click_button_obj(find_header_button("Sleep: Off"));
        assert(find_header_button("Sleep: Amb") != NULL);
        click_button_obj(find_header_button("Sleep: Amb"));
        assert(find_header_button("Sleep: 60s") != NULL);
        click_button_obj(find_header_button("Sleep: 60s"));
        assert(find_header_button("Sleep: 30s") != NULL);
        qspi_latency_ms = 0U;
        assert(qspi_write_calls > qspi_before);
        assert(qspi_erase_calls > qspi_erase_before);
        assert(simulated_os_ms - os_ms_before >= 160U);
        player_ui_get_diagnostics(&diag_after);
        assert(diag_after.max_frame_ms == diag_before.max_frame_ms);
        assert(diag_after.max_frame_ms < 80U);
        assert(diag_after.avg_frame_ms <= diag_after.max_frame_ms);
    }
    memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
    assert(persist_load(&loaded) && loaded.screen_timeout_mode == 1U);

    /* "Off" turns backlight off immediately; external UART wake past idle timeout refreshes activity and stays ON. */
    click_button_obj(find_header_button("Off"));
    assert(!display_backlight_enabled());
    advance(605); /* > 30,000 ms idle while manually off */
    display_set_backlight(true);
    advance(12); /* 600 ms > 500 ms: stays ON without re-sleeping */
    assert(display_backlight_enabled());
    assert(mock_layer0_alpha == 255U);

    /* "Off" turns backlight off immediately; waking over "Back" swallows the wake touch! */
    click_button_obj(find_header_button("Off"));
    assert(!display_backlight_enabled());
    {
        lv_area_t back_area;
        lv_obj_get_coords(find_header_button("Back"), &back_area);
        input.x = (uint16_t)((back_area.x1 + back_area.x2) / 2);
        input.y = (uint16_t)((back_area.y1 + back_area.y2) / 2);
        input.pressed = true;
        advance(2);
        assert(display_backlight_enabled());
        input.pressed = false;
        advance(3);
        assert(label(lv_screen_active(), "System stats") != NULL);
    }

    /* "Back" returns cleanly to Music library. */
    click_button_obj(find_header_button("Back"));
    advance(4);
    assert(find_header_button("All") != NULL && find_header_button("Stats") != NULL);

    /* 3. Idle Auto-Sleep (300 ms LTDC dim-before-sleep), Mid-Dim Touch Cancel & Wake Fade-In (#10, Review Focus #3). */
    click("Now");
    advance(4);
    assert(player.state == PLAYER_PLAYING && label(lv_screen_active(), "Now playing") != NULL);
    stop_lbl = find_label(lv_screen_active(), LV_SYMBOL_STOP, true);
    assert(stop_lbl != NULL);
    stop_btn = lv_obj_get_parent(stop_lbl);
    lv_obj_get_coords(stop_btn, &stop_area);

    /* Anchor last_activity_ms cleanly and verify no redundant alpha writes during steady state. */
    {
        uint32_t alpha_writes_before;
        input.x = 2U;
        input.y = 2U;
        input.pressed = true;
        player_ui_step(50);
        input.pressed = false;
        assert(display_backlight_enabled() && mock_layer0_alpha == 255U);

        alpha_writes_before = mock_alpha_writes;
        advance(4);
        assert(mock_alpha_writes == alpha_writes_before);

        /* Re-anchor t = 0 and advance 30,150 ms (midway through the 300 ms fade-out). */
        input.pressed = true;
        player_ui_step(50);
        input.pressed = false;
        advance(603);
        assert(display_backlight_enabled());
        assert(mock_layer0_alpha < 255U && mock_layer0_alpha >= 48U);
        assert(player.state == PLAYER_PLAYING);

        /* Touch mid-dim cancels dimming immediately, restores alpha = 255, and keeps backlight ON past 500 ms. */
        input.x = (uint16_t)((stop_area.x1 + stop_area.x2) / 2);
        input.y = (uint16_t)((stop_area.y1 + stop_area.y2) / 2);
        input.pressed = true;
        player_ui_step(50);
        assert(display_backlight_enabled());
        assert(mock_layer0_alpha == 255U);
        assert(player.state == PLAYER_PLAYING);
        input.pressed = false;
        player_ui_step(50);
        advance(10); /* +500 ms */
        assert(display_backlight_enabled());
        assert(mock_layer0_alpha == 255U);
        assert(player.state == PLAYER_PLAYING);

        /* Let 30,350 ms total elapse untouched (500 ms already elapsed + 597 * 50 ms = 30,350 ms) -> dim completes to 48 and backlight turns OFF. */
        advance(597);
        assert(mock_layer0_alpha == 48U);
        assert(!display_backlight_enabled());
        assert(player.state == PLAYER_PLAYING);

        /* Touch directly on "Stop" while asleep -> wakes screen, swallows touch until lift, and ramps alpha 48 -> 255 over 180 ms. */
        input.x = (uint16_t)((stop_area.x1 + stop_area.x2) / 2);
        input.y = (uint16_t)((stop_area.y1 + stop_area.y2) / 2);
        input.pressed = true;
        player_ui_step(50); /* Wake at t=0 */
        assert(display_backlight_enabled());
        assert(mock_layer0_alpha == 48U);
        assert(player.state == PLAYER_PLAYING);
        player_ui_step(50); /* t=50 ms: midway through 180 ms fade-in */
        assert(display_backlight_enabled());
        assert(mock_layer0_alpha > 48U && mock_layer0_alpha < 255U);
        assert(player.state == PLAYER_PLAYING);
        input.pressed = false;
        player_ui_step(50); /* t=100 ms: lift clears swallow, fade continues */
        assert(mock_layer0_alpha > 48U && mock_layer0_alpha < 255U);
        assert(player.state == PLAYER_PLAYING);
        advance(2); /* t=200 ms >= 180 ms: fully bright */
        assert(display_backlight_enabled());
        assert(mock_layer0_alpha == 255U);
        assert(player.state == PLAYER_PLAYING && label(lv_screen_active(), "Playing") != NULL);

        alpha_writes_before = mock_alpha_writes;
        advance(3);
        assert(mock_alpha_writes == alpha_writes_before);

        /* External backlight wake (e.g. UART `screen on`) after idle dim-to-sleep (Sleep: 30s):
         * must refresh activity, stay ON (not immediately re-sleep), and fade 48 -> 255 over 180 ms. */
        input.x = 2U;
        input.y = 2U;
        input.pressed = true;
        player_ui_step(50);
        input.pressed = false;
        advance(607); /* 30,350 ms untouched -> dim completes to 48 and backlight OFF */
        assert(mock_layer0_alpha == 48U);
        assert(!display_backlight_enabled());
        display_set_backlight(true); /* External wake */
        player_ui_step(50); /* t = 0 ms: starts 48 -> 255 fade, stays ON */
        assert(display_backlight_enabled());
        assert(mock_layer0_alpha == 48U);
        player_ui_step(50); /* t = 50 ms: midway through 180 ms wake fade */
        assert(display_backlight_enabled());
        assert(mock_layer0_alpha > 48U && mock_layer0_alpha < 255U);
        advance(3); /* t = 200 ms >= 180 ms: reaches 255 */
        assert(display_backlight_enabled());
        assert(mock_layer0_alpha == 255U);
        advance(12); /* +600 ms (> 500 ms past wake): stays ON without re-sleeping */
        assert(display_backlight_enabled());
        assert(mock_layer0_alpha == 255U);

        /* Sleep-timer SLEEP_ACTION_STOP_AND_SLEEP also dims smoothly over 300 ms before backlight OFF. */
        click_button_obj(find_header_button("Audio"));
        click("Timer: Off");   /* 15m */
        click("Timer: 15:00"); /* 30m */
        click("Timer: 30:00"); /* 45m */
        click("Timer: 45:00"); /* 60m */
        click("Timer: 60:00"); /* Track */
        assert(find_label(lv_screen_active(), "Timer: Track", true) != NULL);
        click_button_obj(find_header_button("Audio"));
        player.state = PLAYER_STOPPED;
        player.completed = true;
        player_ui_step(50); /* Triggers SLEEP_ACTION_STOP_AND_SLEEP -> starts 300 ms dim & hides toast immediately */
        assert(display_backlight_enabled());
        assert(label(lv_screen_active(), "Sleep: Track") == NULL);
        assert(!mock_hud_visible);
        advance(3); /* 150 ms into dim */
        assert(display_backlight_enabled());
        assert(mock_layer0_alpha < 255U && mock_layer0_alpha >= 48U);
        advance(4); /* 350 ms >= 300 ms -> backlight OFF at alpha 48 */
        assert(mock_layer0_alpha == 48U);
        assert(!display_backlight_enabled());
        /* Wake cleanly and let 180 ms fade-in complete before continuing. */
        input.x = 2U;
        input.y = 2U;
        input.pressed = true;
        player_ui_step(50);
        input.pressed = false;
        advance(5);
        assert(display_backlight_enabled() && mock_layer0_alpha == 255U);
        player.completed = false;
        click(LV_SYMBOL_PLAY);
        assert(player.state == PLAYER_PLAYING);
    }

    /* Tap "Stop" while awake -> stops! */
    click(LV_SYMBOL_STOP);
    assert(player.state == PLAYER_STOPPED && label(lv_screen_active(), "Stopped") != NULL);

    /* 4. USB Card Reader UI (#12). */
    click("Library");
    advance(4);
    assert(!lv_obj_has_state(find_header_button("USB"), LV_STATE_DISABLED));
    usb_msc_calls = 0U;
    click_button_obj(find_header_button("USB"));
    advance(4);
    assert(usb_msc_calls == 1U && last_usb_msc_val == 1U && player.usb_msc.active);

    usb_hdr[0] = label(lv_screen_active(), "USB card reader");
    usb_hdr[1] = find_header_button("Exit USB");
    assert_areas_inside_and_disjoint(usb_hdr, 2U);
    assert(label(lv_screen_active(), "Waiting for USB host on CN13...") != NULL);
    assert(label(lv_screen_active(), "32 MiB") != NULL);
    assert(label(lv_screen_active(), "Read: 0 KB | Write: 0 KB | Err: 0") != NULL);
    assert(find_label(lv_screen_active(), "Exit USB & Rescan", true) != NULL);
    {
        lv_obj_t *usb_body = lv_obj_get_parent(label(lv_screen_active(), "32 MiB"));
        lv_obj_t *all_usb_objs[7];
        uint32_t cnt = lv_obj_get_child_count(usb_body);
        uint32_t idx;
        assert(cnt == 5U);
        all_usb_objs[0] = usb_hdr[0];
        all_usb_objs[1] = usb_hdr[1];
        for (idx = 0U; idx < cnt; ++idx) {
            all_usb_objs[2U + idx] = lv_obj_get_child(usb_body, (int32_t)idx);
        }
        assert_areas_inside_and_disjoint(all_usb_objs, 7U);
    }

    player.usb_msc.media_present = false;
    advance(2);
    assert(label(lv_screen_active(), "No microSD card detected") != NULL);
    player.usb_msc.media_present = true;

    /* Live enumeration, Read/Write KB counters, and Host Ejected state; auto-sleep suppressed during USB! */
    player.usb_msc.configured = true;
    player.usb_msc.read_sectors = 128U;
    player.usb_msc.write_sectors = 64U;
    advance(2);
    assert(label(lv_screen_active(), "Connected to PC - Ready") != NULL);
    assert(label(lv_screen_active(), "Read: 64 KB | Write: 32 KB | Err: 0") != NULL);

    advance(620);
    assert(display_backlight_enabled()); /* Never auto-sleeps during active USB session! */

    player.usb_msc.ejected = true;
    advance(2);
    assert(label(lv_screen_active(), "Host Ejected - Safe to Unplug") != NULL);

    /* Tapping "Exit USB" sends PLAYER_COMMAND_USB_MSC (0U) and returns to Music library once rescan finishes! */
    simulate_usb_rescan_delay = true;
    stub_track_count = 4U;
    library.count = 4U;
    click_button_obj(find_header_button("Exit USB"));
    assert(usb_msc_calls == 2U && last_usb_msc_val == 0U && !player.usb_msc.active);
    assert(library.status == LIBRARY_SCANNING);
    assert(label(lv_screen_active(), "USB card reader") != NULL);

    simulate_usb_rescan_delay = false;
    library.status = LIBRARY_READY;
    advance(2);
    assert(find_header_button("All") != NULL && label(lv_screen_active(), "4 tracks") != NULL);

    /* Cold boot restores screen_timeout_mode == 1 ("Sleep: 30s") from QSPI. */
    lv_deinit();
    memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
    stub_track_count = 3U;
    library.count = 3U;
    library.generation++;
    assert(player_ui_init(font, font_bytes));
    advance(30);
    if (find_header_button("Library") != NULL) {
        click_button_obj(find_header_button("Library"));
    }
    click_button_obj(find_header_button("Stats"));
    assert(find_header_button("Sleep: 30s") != NULL);
    click_button_obj(find_header_button("Sleep: 30s"));
    assert(find_header_button("Sleep: Off") != NULL);
    /* Sleep: Off disables idle auto-sleep past 60,000 ms. */
    advance(1250);
    assert(display_backlight_enabled());
    click_button_obj(find_header_button("Sleep: Off"));
    assert(find_header_button("Sleep: Amb") != NULL);
    click_button_obj(find_header_button("Sleep: Amb"));
    assert(find_header_button("Sleep: 60s") != NULL);
    click_button_obj(find_header_button("Back"));

    /* Also verify body "Exit USB & Rescan" button exits cleanly. */
    click_button_obj(find_header_button("USB"));
    advance(4);
    assert(player.usb_msc.active);
    click("Exit USB & Rescan");
    advance(4);
    assert(!player.usb_msc.active && find_header_button("All") != NULL);

    memset(&mock_display_diag, 0, sizeof mock_display_diag);
    memset(&mock_bus_diag, 0, sizeof mock_bus_diag);
    memset(&mock_console_diag, 0, sizeof mock_console_diag);
    mock_console_diag.ready = true;
}

static void tap_button_immediate(lv_obj_t *btn)
{
    lv_area_t area;
    assert(btn != NULL && lv_obj_is_visible(btn));
    lv_obj_get_coords(btn, &area);
    input.x = (uint16_t)((area.x1 + area.x2) / 2);
    input.y = (uint16_t)((area.y1 + area.y2) / 2);
    input.pressed = true;
    player_ui_step(50);
    input.pressed = false;
    player_ui_step(20);
}

static void swipe_drag(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1)
{
    uint16_t xm = (uint16_t)(((uint32_t)x0 + (uint32_t)x1) / 2U);
    uint16_t ym = (uint16_t)(((uint32_t)y0 + (uint32_t)y1) / 2U);
    input.x = x0;
    input.y = y0;
    input.pressed = true;
    player_ui_step(50);
    input.x = xm;
    input.y = ym;
    player_ui_step(50);
    input.x = x1;
    input.y = y1;
    player_ui_step(50);
    input.pressed = false;
    player_ui_step(50);
}

static void phase2_motion_gestures_hitbox_and_toast_check(const uint8_t *font, size_t font_bytes)
{
    lv_obj_t *now_view_obj;
    lv_obj_t *lib_view_obj;
    lv_obj_t *vis_curtain_obj;
    lv_obj_t *audio_curtain_obj;
    lv_obj_t *cover_img;
    lv_obj_t *seek_sl = NULL;
    lv_obj_t *vol_sl = NULL;
    lv_obj_t *play_btn;
    lv_obj_t *prev_btn;
    lv_obj_t *next_btn;
    uint32_t i;
    uint32_t hud_show_before;
    uint32_t hud_hide_before;
    uint32_t seek_before;
    uint32_t vol_before;

    memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
    memset(mock_qspi, 0xFF, sizeof mock_qspi);
    memset(mock_hud_buffer, 0x00, sizeof mock_hud_buffer);
    hud_show_calls = 0U;
    hud_hide_calls = 0U;
    last_hud_y_pos = 0U;
    last_hud_alpha = 0U;
    mock_hud_visible = false;
    reject_next_seek = false;
    defer_volume_updates = false;
    volume_request_calls = 0U;
    last_requested_volume = 0U;

    memset(&player, 0, sizeof player);
    player.state = PLAYER_STOPPED;
    player.volume = 40U;
    stub_track_count = 3U;
    library.status = LIBRARY_READY;
    library.count = 3U;
    library.error = 0U;
    library.generation++;
    memset(&metadata, 0, sizeof metadata);
    metadata.picture_result = METADATA_NONE;
    metadata.lyrics_result = LYRICS_OK;
    metadata.lyrics.count = 2U;
    metadata.lyrics.lines[0].milliseconds = 0U;
    metadata.lyrics.lines[0].offset = 0U;
    metadata.lyrics.lines[1].milliseconds = 5000U;
    metadata.lyrics.lines[1].offset = 10U;
    strcpy_s(metadata.lyrics.text, sizeof metadata.lyrics.text, "First lrc");
    strcpy_s(metadata.lyrics.text + 10, sizeof metadata.lyrics.text - 10, "Second lrc");
    metadata_available = true;
    mock_backlight_on = true;

    assert(player_ui_init(font, font_bytes));
    assert(hud_hide_calls >= 1U && !mock_hud_visible);
    advance(30);

    /* 1. Animated screen transition: Library -> Now slides x: +100 -> 0 at LV_OPA_COVER (DMA2D-friendly). */
    tap_button_immediate(find_header_button("Now"));
    player_ui_step(20);
    player_ui_step(20);
    player_ui_step(20); /* 60 ms into 180 ms animation */
    now_view_obj = lv_obj_get_parent(label(lv_screen_active(), "Stopped"));
    assert(now_view_obj != NULL && lv_obj_is_visible(now_view_obj));
    assert(lv_obj_get_x(now_view_obj) > 0);
    assert(lv_obj_get_style_opa(now_view_obj, 0) == LV_OPA_COVER);
    for (i = 0U; i < 11U; ++i) {
        player_ui_step(20); /* +220 ms */
    }
    assert(lv_obj_get_x(now_view_obj) == 0);
    assert(lv_obj_get_style_opa(now_view_obj, 0) == LV_OPA_COVER);
    assert(lv_anim_get(now_view_obj, NULL) == NULL);

    /* Return Now -> Library slides from negative X (-120 -> 0), then settles cleanly. */
    tap_button_immediate(find_header_button("Library"));
    player_ui_step(20);
    player_ui_step(20);
    player_ui_step(20);
    lib_view_obj = lv_obj_get_parent(label(lv_screen_active(), "3 tracks"));
    assert(lib_view_obj != NULL && lv_obj_is_visible(lib_view_obj));
    assert(lv_obj_get_x(lib_view_obj) < 0);
    for (i = 0U; i < 11U; ++i) {
        player_ui_step(20);
    }
    assert(lv_obj_get_x(lib_view_obj) == 0);
    assert(lv_obj_get_style_opa(lib_view_obj, 0) == LV_OPA_COVER);

    /* Start track 0 and settle onto Now Playing. */
    click("\xE4\xB8\xAD\xE6\x96\x87.mp3");
    advance(5);
    assert(player.state == PLAYER_PLAYING && strcmp(selected_path, paths[0]) == 0);
    now_view_obj = lv_obj_get_parent(label(lv_screen_active(), "Playing"));
    assert(lv_obj_get_x(now_view_obj) == 0);

    /* Verify micro-animation durations & tactile press scale on transport buttons. */
    for (i = 0U; i < lv_obj_get_child_count(now_view_obj); ++i) {
        lv_obj_t *child = lv_obj_get_child(now_view_obj, (int32_t)i);
        if (lv_obj_check_type(child, &lv_slider_class)) {
            if (lv_slider_get_max_value(child) == 1000) seek_sl = child;
            else if (lv_slider_get_max_value(child) == 100) vol_sl = child;
        }
    }
    assert(seek_sl != NULL && vol_sl != NULL);
    assert(lv_obj_get_style_anim_duration(seek_sl, 0) == 120U);
    assert(lv_obj_get_style_anim_duration(vol_sl, 0) == 120U);
    play_btn = lv_obj_get_parent(find_label(lv_screen_active(), LV_SYMBOL_PAUSE, true));
    prev_btn = lv_obj_get_parent(find_label(lv_screen_active(), LV_SYMBOL_PREV, true));
    next_btn = lv_obj_get_parent(find_label(lv_screen_active(), LV_SYMBOL_NEXT, true));
    assert(play_btn != NULL && prev_btn != NULL && next_btn != NULL);
    assert(lv_obj_get_style_transform_scale_x(play_btn, LV_STATE_PRESSED) == 243);
    assert(lv_obj_get_style_transform_scale_x(prev_btn, LV_STATE_PRESSED) == 243);
    assert(lv_obj_get_style_transform_scale_x(next_btn, LV_STATE_PRESSED) == 243);

    /* 2. Animated curtain transition + rapid double-tap ("Vis" then "Audio" within 50 ms). */
    tap_button_immediate(find_header_button("Vis"));
    player_ui_step(50);
    vis_curtain_obj = lv_obj_get_parent(find_exact_label(lv_screen_active(), "L"));
    assert(vis_curtain_obj != NULL && lv_obj_is_visible(vis_curtain_obj));
    assert(lv_obj_get_y(vis_curtain_obj) < 4);

    tap_button_immediate(find_header_button("Audio"));
    assert(!lv_obj_is_visible(vis_curtain_obj));
    assert(lv_anim_get(vis_curtain_obj, NULL) == NULL);
    audio_curtain_obj = lv_obj_get_parent(lv_obj_get_parent(find_label(lv_screen_active(), "Flat", true)));
    assert(audio_curtain_obj != NULL && lv_obj_is_visible(audio_curtain_obj));
    for (i = 0U; i < 10U; ++i) {
        player_ui_step(20); /* +200 ms in realistic 20 ms frames */
    }
    assert(lv_obj_get_y(audio_curtain_obj) == 4);
    assert(lv_obj_get_style_opa(audio_curtain_obj, 0) == LV_OPA_COVER);
    assert(lv_anim_get(vis_curtain_obj, NULL) == NULL);
    assert(lv_anim_get(audio_curtain_obj, NULL) == NULL);

    /* Close Audio curtain and settle back to hero_card. */
    click_button_obj(find_header_button("Audio"));
    advance(4);
    assert(lv_obj_is_visible(now_cover_image()));

    /* 3. Now Playing horizontal swipes on hero_card (Next / Prev + cover slide-in animation). */
    swipe_drag(320U, 90U, 210U, 90U);
    assert(strcmp(selected_path, paths[1]) == 0);
    player_ui_step(20);
    cover_img = now_cover_image();
    assert(cover_img != NULL && lv_obj_get_x(cover_img) > 18);
    for (i = 0U; i < 10U; ++i) {
        player_ui_step(20); /* +200 ms settles cover back to x == 18 */
    }
    assert(lv_obj_get_x(cover_img) == 18);

    swipe_drag(120U, 90U, 240U, 90U);
    assert(strcmp(selected_path, paths[0]) == 0);
    player_ui_step(20);
    cover_img = now_cover_image();
    assert(cover_img != NULL && lv_obj_get_x(cover_img) < 18);
    for (i = 0U; i < 10U; ++i) {
        player_ui_step(20);
    }
    assert(lv_obj_get_x(cover_img) == 18);

    /* 3b. Stray raw FT5336 GEST_ID with < 48 px movement must NOT spuriously skip tracks. */
    input.gesture = DISPLAY_GESTURE_MOVE_LEFT;
    swipe_drag(260U, 90U, 240U, 90U);
    input.gesture = DISPLAY_GESTURE_NONE;
    assert(strcmp(selected_path, paths[0]) == 0);

    /* 4. Now Playing vertical swipes on upper deck (Down -> Lyrics curtain, Up -> collapse). */
    swipe_drag(240U, 60U, 240U, 120U);
    assert(!lv_obj_is_visible(now_cover_image()));
    assert(label(lv_screen_active(), "Second lrc") != NULL);
    advance(4);

    swipe_drag(240U, 120U, 240U, 60U);
    assert(lv_obj_is_visible(now_cover_image()));
    assert(label(lv_screen_active(), "Second lrc") == NULL);
    advance(4);

    /* 5. Right-edge vertical volume drag ((456, 170) -> (456, 130) over 150 ms) -> +20 vol + Layer 1 HUD strip. */
    vol_before = player.volume;
    seek_before = seek_calls;
    hud_show_before = hud_show_calls;
    hud_hide_before = hud_hide_calls;
    swipe_drag(456U, 170U, 456U, 130U);
    assert(player.volume == vol_before + 20U);
    assert(seek_calls == seek_before);
    assert(player.state == PLAYER_PLAYING);
    assert(hud_show_calls > hud_show_before);
    assert(last_hud_y_pos == 4U && last_hud_alpha == 224U);
    assert(mock_hud_visible);
    assert(label(lv_screen_active(), "Vol 60%") != NULL);
    /* Verify 180-deg mirrored horizontal fill in mock_hud_buffer: logical left (phys x=435) filled, logical right (phys x=45) groove. */
    assert(mock_hud_buffer[18U * DISPLAY_HUD_WIDTH + 435U] != mock_hud_buffer[18U * DISPLAY_HUD_WIDTH + 45U]);
    /* Auto-hide after 2000 ms hides both toast_pill and LTDC Layer 1. */
    advance(40);
    assert(!mock_hud_visible && hud_hide_calls > hud_hide_before);
    assert(label(lv_screen_active(), "Vol 60%") == NULL);

    /* 5b. Async hardware lag regression: deferred player.volume across 4 consecutive 16 ms drag ticks. */
    player.volume = 40U;
    player_ui_step(50);
    assert(lv_slider_get_value(vol_sl) == 40);
    defer_volume_updates = true;
    volume_request_calls = 0U;
    last_requested_volume = 0U;
    input.x = 456U;
    input.y = 180U;
    input.pressed = true;
    player_ui_step(16);
    input.y = 170U;
    player_ui_step(16);
    input.y = 160U;
    player_ui_step(16); /* smooth_y=167 -> +6 -> 46 */
    assert(last_requested_volume == 46U && player.volume == 40U);
    assert(lv_slider_get_value(vol_sl) == 46);
    assert(label(lv_screen_active(), "Vol 46%") != NULL);
    input.y = 150U;
    player_ui_step(16); /* smooth_y=158 -> +5 -> 51 */
    assert(last_requested_volume == 51U && player.volume == 40U);
    assert(lv_slider_get_value(vol_sl) == 51);
    input.y = 140U;
    player_ui_step(16); /* smooth_y=149 -> +4 -> 55 */
    assert(last_requested_volume == 55U && player.volume == 40U);
    assert(lv_slider_get_value(vol_sl) == 55);
    input.y = 130U;
    player_ui_step(16); /* smooth_y=139 -> +5 -> 60 */
    assert(volume_request_calls == 4U);
    assert(last_requested_volume == 60U && player.volume == 40U);
    assert(lv_slider_get_value(vol_sl) == 60);
    assert(label(lv_screen_active(), "Vol 60%") != NULL);
    /* Release while player.volume still lags: UI must not stutter backward to 40. */
    input.pressed = false;
    player_ui_step(16);
    assert(lv_slider_get_value(vol_sl) == 60);
    /* Once hardware audio task catches up, accumulator releases cleanly to snap.volume. */
    player.volume = last_requested_volume;
    defer_volume_updates = false;
    player_ui_step(16);
    assert(lv_slider_get_value(vol_sl) == 60);
    player.volume = 35U;
    player_ui_step(16);
    assert(lv_slider_get_value(vol_sl) == 35);
    player.volume = 60U;
    advance(40);

    /* 6. Expanded slider hitbox: tap 10 px above seek_slider (y = 116 in now_view, screen y = 154) and drag horizontally. */
    seek_before = seek_calls;
    input.x = 150U;
    input.y = 154U;
    input.pressed = true;
    advance(2);
    input.x = 260U;
    advance(2);
    input.pressed = false;
    advance(3);
    assert(seek_calls == seek_before + 1U);

    /* 6b. 3 px hitbox overlap regression (screen y = 151 in [150, 152]): horizontal drag must commit SEEK, not Next/Prev skip. */
    swipe_drag(320U, 90U, 210U, 90U); /* Move to track 1 so both Prev and Next are valid. */
    advance(5);
    assert(strcmp(selected_path, paths[1]) == 0);
    seek_before = seek_calls;
    swipe_drag(280U, 151U, 140U, 151U);
    assert(seek_calls == seek_before + 1U);
    assert(strcmp(selected_path, paths[1]) == 0);
    swipe_drag(140U, 151U, 280U, 151U);
    assert(seek_calls == seek_before + 2U);
    assert(strcmp(selected_path, paths[1]) == 0);
    /* Verify upper-deck swipe still works after slider release (slider_drag_active cleared). */
    swipe_drag(120U, 90U, 240U, 90U);
    advance(5);
    assert(strcmp(selected_path, paths[0]) == 0);

    /* Rejected seek snaps seek_slider back with LV_ANIM_ON and displays toast notice. */
    player.consumed_frames = 10ULL * 44100ULL;
    advance(2);
    reject_next_seek = true;
    input.x = 300U;
    input.y = 154U;
    input.pressed = true;
    advance(2);
    input.pressed = false;
    advance(3);
    assert(label(lv_screen_active(), "Player busy; try again") != NULL);
    advance(44);
    assert(label(lv_screen_active(), "Player busy; try again") == NULL);

    /* 7. Toast HUD pill on Favorite toggle & Play Mode cycling, auto-hides after 2000 ms. */
    click_button_obj(find_header_button("Fav"));
    assert(label(lv_screen_active(), "Added to Favs") != NULL);
    assert(!mock_hud_visible); /* Text-only toast keeps Layer 1 disabled. */

    click("Seq");
    assert(label(lv_screen_active(), "Repeat All") != NULL);
    click("All");
    click("One");
    assert(label(lv_screen_active(), "Shuffle: On") != NULL);

    advance(40); /* +2000 ms */
    assert(label(lv_screen_active(), "Shuffle: On") == NULL);

    /* Sleep timer toast ("Sleep: 15m" -> "Sleep: 30m") and HUD hide on screen-off. */
    click_button_obj(find_header_button("Audio"));
    advance(4);
    click("Timer: Off");
    assert(label(lv_screen_active(), "Sleep: 15m") != NULL);
    click("Timer: 15:00");
    assert(label(lv_screen_active(), "Sleep: 30m") != NULL);
    click_button_obj(find_header_button("Audio"));
    advance(4);
    swipe_drag(456U, 170U, 456U, 150U);
    assert(mock_hud_visible);
    mock_user_button = true;
    advance(14); /* Long press user button -> backlight OFF must hide Layer 1 HUD immediately */
    assert(!display_backlight_enabled() && !mock_hud_visible);
    mock_user_button = false;
    advance(4);
    mock_user_button = true;
    advance(14); /* Wake back on cleanly */
    mock_user_button = false;
    advance(6);
    assert(display_backlight_enabled());
}

static lv_obj_t *find_child_button_exact(lv_obj_t *parent, const char *exact_text)
{
    uint32_t i;
    if (parent == NULL) {
        return NULL;
    }
    for (i = 0U; i < lv_obj_get_child_count(parent); ++i) {
        lv_obj_t *child = lv_obj_get_child(parent, (int32_t)i);
        if (lv_obj_is_visible(child) && lv_obj_check_type(child, &lv_button_class) &&
            lv_obj_get_child_count(child) > 0U) {
            lv_obj_t *cap = lv_obj_get_child(child, 0);
            if (lv_obj_check_type(cap, &lv_label_class) &&
                strcmp(lv_label_get_text(cap), exact_text) == 0) {
                return child;
            }
        }
    }
    return NULL;
}

static lv_obj_t *find_scrollable_child(lv_obj_t *parent)
{
    uint32_t i;
    if (parent == NULL) {
        return NULL;
    }
    for (i = 0U; i < lv_obj_get_child_count(parent); ++i) {
        lv_obj_t *child = lv_obj_get_child(parent, (int32_t)i);
        if (lv_obj_is_visible(child) && lv_obj_check_type(child, &lv_obj_class) &&
            lv_obj_has_flag(child, LV_OBJ_FLAG_SCROLLABLE)) {
            return child;
        }
    }
    return NULL;
}

static lv_obj_t *find_az_rail_child(lv_obj_t *lib_view)
{
    uint32_t i;
    if (lib_view == NULL) {
        return NULL;
    }
    for (i = 0U; i < lv_obj_get_child_count(lib_view); ++i) {
        lv_obj_t *child = lv_obj_get_child(lib_view, (int32_t)i);
        if (lv_obj_is_visible(child) && lv_obj_has_flag(child, LV_OBJ_FLAG_CLICKABLE) &&
            !lv_obj_check_type(child, &lv_button_class) &&
            lv_obj_get_width(child) == 24 && lv_obj_get_height(child) == 168) {
            return child;
        }
    }
    return NULL;
}

static void phase2_recycled_library_filter_and_rail_check(const uint8_t *font, size_t font_bytes)
{
    static const char *const twenty_tracks[20] = {
        "0:/Music/Alpha_00.mp3",  "0:/Music/Bravo_01.mp3",  "0:/Music/Charlie_02.mp3",
        "0:/Music/Delta_03.mp3",  "0:/Music/Echo_04.mp3",   "0:/Music/Foxtrot_05.mp3",
        "0:/Music/Golf_06.mp3",   "0:/Music/Hotel_07.mp3",  "0:/Music/India_08.mp3",
        "0:/Music/Juliet_09.mp3", "0:/Music/Kilo_10.mp3",   "0:/Music/Lima_11.mp3",
        "0:/Music/Mike_12.mp3",   "0:/Music/November_13.mp3","0:/Music/Oscar_14.mp3",
        "0:/Music/Papa_15.mp3",   "0:/Music/Quebec_16.mp3", "0:/Music/Romeo_17.mp3",
        "0:/Music/Sierra_18.mp3", "0:/Music/Tango_19.mp3"
    };
    lv_obj_t *up_btn;
    lv_obj_t *lib_view;
    lv_obj_t *list_obj;
    lv_obj_t *rail_obj;
    lv_obj_t *filter_btn;
    lv_obj_t *prev_btn;
    lv_obj_t *next_btn;
    lv_obj_t *rescan_btn;
    lv_obj_t *dock_objs[9];
    lv_area_t rail_area;
    int32_t saved_scroll;
    uint32_t initial_children;

    memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
    memset(mock_qspi, 0xFF, sizeof mock_qspi);
    memset(&player, 0, sizeof player);
    player.state = PLAYER_STOPPED;
    player.volume = 40U;
    active_stub_paths = paths;
    stub_track_count = 4U;
    library.status = LIBRARY_READY;
    library.count = 4U;
    library.error = 0U;
    library.generation++;
    selected_path[0] = '\0';
    memset(&metadata, 0, sizeof metadata);
    metadata.picture_result = METADATA_NONE;
    metadata.lyrics_result = LYRICS_EMPTY;
    metadata_available = true;
    mock_backlight_on = true;

    assert(player_ui_init(font, font_bytes));
    advance(30);

    up_btn = lv_obj_get_parent(find_label(lv_screen_active(), "Up", true));
    assert(up_btn != NULL);
    lib_view = lv_obj_get_parent(up_btn);
    list_obj = find_scrollable_child(lib_view);
    rail_obj = find_az_rail_child(lib_view);
    filter_btn = find_child_button_exact(lib_view, "Fmt: All");
    rescan_btn = lv_obj_get_parent(find_label(lv_screen_active(), "Rescan", true));
    prev_btn = find_child_button_exact(lib_view, LV_SYMBOL_LEFT);
    next_btn = find_child_button_exact(lib_view, LV_SYMBOL_RIGHT);
    assert(list_obj != NULL && rail_obj != NULL && filter_btn != NULL);
    assert(rescan_btn != NULL && prev_btn != NULL && next_btn != NULL);

    /* Geometry: library_status, track_list, az_rail, and lib_dock controls are inside & disjoint. */
    dock_objs[0] = label(lib_view, "4 tracks");
    dock_objs[1] = list_obj;
    dock_objs[2] = rail_obj;
    dock_objs[3] = up_btn;
    dock_objs[4] = rescan_btn;
    dock_objs[5] = filter_btn;
    dock_objs[6] = label(lib_view, " / 4");
    dock_objs[7] = prev_btn;
    dock_objs[8] = next_btn;
    assert_areas_inside_and_disjoint(dock_objs, 9U);

    /* 1. Format filter cycle: All -> FLAC -> M4A -> MP3 (3 tracks) -> WAV (chime.wav) -> APE -> AIFF -> All. */
    click_button_obj(filter_btn);
    assert(find_child_button_exact(lib_view, "Fmt: FLAC") == filter_btn);
    assert(label(lv_screen_active(), "Filter: FLAC") != NULL);
    assert(label(lib_view, "0 / 0") != NULL);
    assert(lv_obj_get_scroll_y(list_obj) == 0);
    assert(find_label(list_obj, ".mp3", true) == NULL);
    assert(find_label(list_obj, "chime.wav", true) == NULL);

    click_button_obj(filter_btn);
    assert(find_child_button_exact(lib_view, "Fmt: M4A") == filter_btn);
    assert(label(lv_screen_active(), "Filter: M4A") != NULL);
    assert(label(lib_view, "0 / 0") != NULL);

    click_button_obj(filter_btn);
    assert(find_child_button_exact(lib_view, "Fmt: MP3") == filter_btn);
    assert(label(lv_screen_active(), "Filter: MP3") != NULL);
    assert(find_label(list_obj, "another.mp3", true) != NULL);
    assert(find_label(list_obj, "chime.wav", true) == NULL);

    click_button_obj(filter_btn);
    assert(find_child_button_exact(lib_view, "Fmt: WAV") == filter_btn);
    assert(label(lv_screen_active(), "Filter: WAV") != NULL);
    assert(find_label(list_obj, "chime.wav", true) != NULL);
    assert(find_label(list_obj, "another.mp3", true) == NULL);

    click_button_obj(filter_btn);
    assert(find_child_button_exact(lib_view, "Fmt: APE") == filter_btn);
    assert(label(lv_screen_active(), "Filter: APE") != NULL);
    assert(label(lib_view, "0 / 0") != NULL);

    click_button_obj(filter_btn);
    assert(find_child_button_exact(lib_view, "Fmt: AIFF") == filter_btn);
    assert(label(lv_screen_active(), "Filter: AIFF") != NULL);
    assert(label(lib_view, "0 / 0") != NULL);
    assert(find_label(list_obj, "chime.wav", true) == NULL);

    click_button_obj(filter_btn);
    assert(find_child_button_exact(lib_view, "Fmt: All") == filter_btn);
    assert(label(lv_screen_active(), "Filter: All") != NULL);
    assert(find_label(list_obj, "another.mp3", true) != NULL);

    /* 2. Long-press (>= 600 ms) on a track row toggles Favorite + toast without starting playback. */
    {
        lv_obj_t *row_lbl = find_label(list_obj, "another.mp3", true);
        lv_obj_t *row_btn = row_lbl != NULL ? lv_obj_get_parent(row_lbl) : NULL;
        lv_obj_t *fav_btn;
        lv_area_t row_area;
        assert(row_btn != NULL);
        lv_obj_get_coords(row_btn, &row_area);
        input.x = (uint16_t)((row_area.x1 + row_area.x2) / 2);
        input.y = (uint16_t)((row_area.y1 + row_area.y2) / 2);
        input.pressed = true;
        advance(14); /* 700 ms >= 600 ms long press */
        assert(label(lv_screen_active(), "Added to Favs") != NULL);
        input.pressed = false;
        advance(3);
        assert(player.state == PLAYER_STOPPED);
        assert(find_header_button("All") != NULL); /* Stayed on Library; did NOT play! */
        fav_btn = find_row_fav_button("another.mp3");
        assert(fav_btn != NULL && strcmp(lv_label_get_text(lv_obj_get_child(fav_btn, 0)), "Fav*") == 0);

        /* Second long-press removes favorite cleanly. */
        input.pressed = true;
        advance(14);
        assert(label(lv_screen_active(), "Removed from Favs") != NULL);
        input.pressed = false;
        advance(3);
        assert(player.state == PLAYER_STOPPED);
        fav_btn = find_row_fav_button("another.mp3");
        assert(fav_btn != NULL && strcmp(lv_label_get_text(lv_obj_get_child(fav_btn, 0)), "Fav") == 0);
    }

    /* 3. 20-track recycled pool: fixed 12-slot widget count, scroll to bottom, tap 18th track (index 17),
     *    and verify scroll offset persists across Now playing -> Library round-trip. */
    active_stub_paths = twenty_tracks;
    stub_track_count = 20U;
    library.count = 20U;
    library.generation++;
    advance(2);

    initial_children = lv_obj_get_child_count(list_obj);
    assert(initial_children == 1U + 2U * 12U); /* list_spacer + 12 entry buttons + 12 fav buttons */
    assert(find_label(list_obj, "Alpha_00.mp3", true) != NULL);
    assert(find_label(list_obj, "Romeo_17.mp3", true) == NULL);

    /* Scroll to bottom (20 items: 19*54 + 48 - 160 = 914) -> slots recycle without creating widgets. */
    lv_obj_scroll_to_y(list_obj, 914, LV_ANIM_OFF);
    advance(2);
    assert(lv_obj_get_child_count(list_obj) == initial_children);
    assert(lv_obj_get_scroll_y(list_obj) == 914);
    assert(find_label(list_obj, "Alpha_00.mp3", true) == NULL);
    assert(find_label(list_obj, "Romeo_17.mp3", true) != NULL);
    assert(find_label(list_obj, "Tango_19.mp3", true) != NULL);

    /* Tap 18th track ("Romeo_17.mp3") -> plays index 17 (not a stale recycled binding!). */
    click("Romeo_17.mp3");
    advance(5);
    assert(player.state == PLAYER_PLAYING);
    assert(strcmp(selected_path, twenty_tracks[17]) == 0);

    /* Return to Library -> restores saved scroll offset (914) with Romeo_17.mp3 still visible! */
    click_button_obj(find_header_button("Library"));
    advance(5);
    saved_scroll = lv_obj_get_scroll_y(list_obj);
    assert(saved_scroll == 914);
    assert(find_label(list_obj, "Romeo_17.mp3", true) != NULL);

    /* Up button works as scroll-to-top in flat All list when scrolled down, then disables at top. */
    assert(!lv_obj_has_state(up_btn, LV_STATE_DISABLED));
    click_button_obj(up_btn);
    advance(2);
    assert(lv_obj_get_scroll_y(list_obj) == 0);
    assert(find_label(list_obj, "Alpha_00.mp3", true) != NULL);
    assert(lv_obj_has_state(up_btn, LV_STATE_DISABLED));
    /* Restore scrolled position so subsequent az_rail test starts from non-zero scroll. */
    lv_obj_scroll_to_y(list_obj, 914, LV_ANIM_OFF);
    advance(2);

    /* 4. Dragging az_rail jumps track_list scroll position to matching letter ('M' -> Mike_12.mp3) and flashes pill. */
    lv_obj_get_coords(rail_obj, &rail_area);
    input.x = (uint16_t)((rail_area.x1 + rail_area.x2) / 2);
    input.y = (uint16_t)(rail_area.y1 + 2);
    input.pressed = true;
    advance(2);
    assert(lv_obj_get_scroll_y(list_obj) == 0);
    assert(find_label(list_obj, "Alpha_00.mp3", true) != NULL);

    /* Drag vertically down to middle of az_rail (bucket 13 = 'M' -> track 12, y = 12 * 54 = 648). */
    input.y = (uint16_t)(rail_area.y1 + (rail_area.y2 - rail_area.y1 + 1) / 2);
    advance(2);
    assert(lv_obj_get_scroll_y(list_obj) == 12 * 54);
    assert(find_label(list_obj, "Mike_12.mp3", true) != NULL);
    assert(find_exact_label(lv_screen_active(), "M") != NULL);

    /* Drag past last present letter ('Z' when tracks end at 'T') -> clamps to bottom (914) showing Tango_19.mp3. */
    input.y = (uint16_t)(rail_area.y2 - 1);
    advance(2);
    assert(lv_obj_get_scroll_y(list_obj) == 914);
    assert(find_label(list_obj, "Tango_19.mp3", true) != NULL);
    assert(label(lib_view, "17-20 / 20") != NULL);

    /* Drag back to 'M' (648) before release. */
    input.y = (uint16_t)(rail_area.y1 + (rail_area.y2 - rail_area.y1 + 1) / 2);
    advance(2);
    assert(lv_obj_get_scroll_y(list_obj) == 12 * 54);
    input.pressed = false;
    advance(2);

    /* 4b. Per-tab scroll persistence across All -> Folders -> All and 1-tap < / > dock scroll buttons. */
    click_button_obj(find_header_button("Folders"));
    assert(lv_obj_get_scroll_y(list_obj) == 0);
    click_button_obj(find_header_button("All"));
    assert(lv_obj_get_scroll_y(list_obj) == 12 * 54);
    assert(find_label(list_obj, "Mike_12.mp3", true) != NULL);

    click_button_obj(prev_btn);
    advance(12);
    assert(lv_obj_get_scroll_y(list_obj) == 9 * 54);
    click_button_obj(next_btn);
    advance(12);
    assert(lv_obj_get_scroll_y(list_obj) == 12 * 54);

    /* 5. Mid-scroll rescan reset: stop playback, click Rescan while scrolled at y=648, simulate scan -> scroll resets to 0. */
    click_button_obj(find_header_button("Now"));
    advance(5);
    click(LV_SYMBOL_STOP);
    click_button_obj(find_header_button("Library"));
    advance(5);
    assert(lv_obj_get_scroll_y(list_obj) == 12 * 54);

    {
        uint32_t scans_before = rescan_calls;
        click_button_obj(rescan_btn);
        assert(rescan_calls == scans_before + 1U);
        library.status = LIBRARY_SCANNING;
        advance(2);
        assert(lv_obj_get_scroll_y(list_obj) == 0);
        assert(find_label(list_obj, "Mike_12.mp3", true) == NULL);

        library.status = LIBRARY_READY;
        library.generation++;
        advance(2);
        assert(lv_obj_get_scroll_y(list_obj) == 0);
        assert(find_label(list_obj, "Alpha_00.mp3", true) != NULL);
        assert(lv_obj_get_child_count(list_obj) == initial_children);
    }

    /* 6. Unsorted multi-folder All list: az_rail shows "<N> / <M>" proportional toast instead of A..Z letter. */
    {
        static const char *const unsorted_multi_folder[8] = {
            "0:/AlbumA/Mike.mp3",    "0:/AlbumA/Zebra.mp3",
            "0:/AlbumB/Alpha.mp3",   "0:/AlbumB/Bravo.mp3",
            "0:/AlbumB/Charlie.mp3", "0:/AlbumB/Delta.mp3",
            "0:/AlbumB/Echo.mp3",    "0:/AlbumB/Foxtrot.mp3"
        };
        int32_t rail_h;
        int32_t rel_y;
        uint32_t expected_idx;
        char expected_pill[24];

        active_stub_paths = unsorted_multi_folder;
        stub_track_count = 8U;
        library.count = 8U;
        library.generation++;
        advance(2);

        lv_obj_get_coords(rail_obj, &rail_area);
        rail_h = rail_area.y2 - rail_area.y1 + 1;
        rel_y = rail_h / 2;
        expected_idx = (uint32_t)(((uint64_t)(uint32_t)rel_y * 7U) /
                                  (uint64_t)(uint32_t)(rail_h - 1));
        (void)snprintf(expected_pill, sizeof expected_pill, "%lu / 8",
                       (unsigned long)(expected_idx + 1U));

        input.x = (uint16_t)((rail_area.x1 + rail_area.x2) / 2);
        input.y = (uint16_t)(rail_area.y1 + rel_y);
        input.pressed = true;
        advance(2);
        assert(find_exact_label(lv_screen_active(), expected_pill) != NULL);
        assert(find_exact_label(lv_screen_active(), "M") == NULL);
        input.pressed = false;
        advance(2);
    }

    active_stub_paths = paths;
    stub_track_count = 3U;
    library.count = 3U;
}

static void tap_point(uint16_t x, uint16_t y)
{
    input.x = x;
    input.y = y;
    input.pressed = true;
    advance(2);
    input.pressed = false;
    advance(3);
}

static lv_obj_t *find_visible_line_with_count(lv_obj_t *parent, uint32_t point_count, uint32_t skip)
{
    uint32_t i;
    uint32_t seen = 0U;
    if (parent == NULL) {
        return NULL;
    }
    for (i = 0U; i < lv_obj_get_child_count(parent); ++i) {
        lv_obj_t *child = lv_obj_get_child(parent, (int32_t)i);
        if (lv_obj_is_visible(child) && lv_obj_check_type(child, &lv_line_class) &&
            lv_line_get_point_count(child) == point_count) {
            if (seen == skip) {
                return child;
            }
            seen++;
        }
    }
    return NULL;
}

static lv_obj_t *find_visible_arc_by_range(lv_obj_t *parent, int32_t min_v, int32_t max_v, uint32_t skip)
{
    uint32_t i;
    uint32_t seen = 0U;
    if (parent == NULL) {
        return NULL;
    }
    for (i = 0U; i < lv_obj_get_child_count(parent); ++i) {
        lv_obj_t *child = lv_obj_get_child(parent, (int32_t)i);
        if (lv_obj_is_visible(child) && lv_obj_check_type(child, &lv_arc_class) &&
            lv_arc_get_min_value(child) == min_v && lv_arc_get_max_value(child) == max_v) {
            if (seen == skip) {
                return child;
            }
            seen++;
        }
    }
    return NULL;
}

static void assert_curtain_children_disjoint(lv_obj_t *curtain)
{
    lv_obj_t *visible[32];
    size_t count = 0U;
    uint32_t i;
    assert(curtain != NULL && lv_obj_is_visible(curtain));
    for (i = 0U; i < lv_obj_get_child_count(curtain); ++i) {
        lv_obj_t *child = lv_obj_get_child(curtain, (int32_t)i);
        if (lv_obj_is_visible(child)) {
            assert(count < 32U);
            visible[count++] = child;
        }
    }
    assert(count > 0U);
    assert_areas_inside_and_disjoint(visible, count);
}

static void phase3_multimode_vis_and_eq_curve_check(const uint8_t *font, size_t font_bytes)
{
    static const int8_t sine_quarter[16] = {
          0,  31,  59,  76,  80,  76,  59,  31,
          0, -31, -59, -76, -80, -76, -59, -31
    };
    lv_obj_t *vis_badge;
    lv_obj_t *vis_curtain_obj;
    lv_obj_t *wave_line;
    lv_obj_t *vu_arc_l;
    lv_obj_t *vu_arc_r;
    lv_obj_t *vu_needle_l;
    lv_obj_t *vu_needle_r;
    lv_obj_t *audio_curtain_obj;
    lv_obj_t *vol_arc_obj;
    lv_obj_t *bal_arc_obj;
    lv_obj_t *eq_curve_obj = NULL;
    lv_obj_t *eq_curve_line_obj;
    lv_area_t vis_area;
    lv_area_t curve_content;
    uint32_t i;

    memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
    memset(mock_qspi, 0xFF, sizeof mock_qspi);
    qspi_write_calls = 0U;
    memset(&player, 0, sizeof player);
    player.state = PLAYER_STOPPED;
    player.volume = 55U;
    player.eq_preset = AUDIO_EQ_FLAT;
    player.output_route = AUDIO_ROUTE_HEADPHONE;
    player.muted = false;
    eq_calls = 0U;
    eq_band_calls = 0U;
    memset(eq_band_calls_per, 0, sizeof eq_band_calls_per);
    last_eq_band = UINT32_MAX;
    last_eq_band_gain = 0;
    balance_calls = 0U;
    last_balance_val = 0;
    active_stub_paths = paths;
    stub_track_count = 3U;
    library.status = LIBRARY_READY;
    library.count = 3U;
    library.error = 0U;
    library.generation++;
    selected_path[0] = '\0';
    memset(&metadata, 0, sizeof metadata);
    metadata.picture_result = METADATA_NONE;
    metadata.lyrics_result = LYRICS_EMPTY;
    metadata_available = true;
    mock_backlight_on = true;

    memset(&mock_spectrum, 0, sizeof mock_spectrum);
    for (i = 0U; i < SPECTRUM_BANDS; ++i) {
        mock_spectrum.bands[i] = (uint8_t)(40U + i * 4U);
    }
    mock_spectrum.vu_left = 80U;
    mock_spectrum.vu_right = 40U;
    for (i = 0U; i < SPECTRUM_WAVE_SAMPLES; ++i) {
        mock_spectrum.wave[i] = sine_quarter[i % 16U];
    }
    mock_spectrum.sequence = 1U;

    assert(player_ui_init(font, font_bytes));
    advance(30);

    click("\xE4\xB8\xAD\xE6\x96\x87.mp3");
    advance(5);
    assert(player.state == PLAYER_PLAYING);

    /* 1. Multi-mode Vis curtain: Bars -> Mirror -> Scope -> VU -> Bars. */
    click_button_obj(find_header_button("Vis"));
    advance(5);
    assert(!lv_obj_is_visible(now_cover_image()));

    vis_badge = find_exact_label(lv_screen_active(), "Bars");
    assert(vis_badge != NULL);
    vis_curtain_obj = lv_obj_get_parent(vis_badge);
    assert(vis_curtain_obj != NULL && lv_obj_is_visible(vis_curtain_obj));
    lv_obj_get_coords(vis_curtain_obj, &vis_area);

    /* Tap 1 inside vis_curtain -> Mirror mode (symmetrical bars around local y=44). */
    tap_point((uint16_t)((vis_area.x1 + vis_area.x2) / 2),
              (uint16_t)((vis_area.y1 + vis_area.y2) / 2));
    assert(find_exact_label(lv_screen_active(), "Mirror") != NULL);
    assert(find_exact_label(lv_screen_active(), "Bars") == NULL);
    {
        int32_t axis_y = vis_area.y1 + 1 + 44;
        uint32_t mirrored_bars = 0U;
        for (i = 0U; i < lv_obj_get_child_count(vis_curtain_obj); ++i) {
            lv_obj_t *child = lv_obj_get_child(vis_curtain_obj, (int32_t)i);
            if (lv_obj_is_visible(child) && lv_obj_check_type(child, &lv_obj_class)) {
                int32_t w = lv_obj_get_width(child);
                int32_t h = lv_obj_get_height(child);
                if (w >= 16 && w <= 36 && h > 2) {
                    lv_area_t ba;
                    lv_obj_get_coords(child, &ba);
                    assert(ba.y1 < axis_y && ba.y2 > axis_y);
                    assert(abs(((ba.y1 + ba.y2) / 2) - axis_y) <= 1);
                    mirrored_bars++;
                }
            }
        }
        assert(mirrored_bars == SPECTRUM_BANDS);
    }

    /* Tap 2 inside vis_curtain -> Scope mode (64-pt lv_line rendering non-flat oscilloscope pixels). */
    tap_point((uint16_t)((vis_area.x1 + vis_area.x2) / 2),
              (uint16_t)((vis_area.y1 + vis_area.y2) / 2));
    assert(find_exact_label(lv_screen_active(), "Scope") != NULL);
    wave_line = find_visible_line_with_count(vis_curtain_obj, SPECTRUM_WAVE_SAMPLES, 0U);
    assert(wave_line != NULL);
    {
        static uint16_t scope_sine_fb[DISPLAY_WIDTH * DISPLAY_HEIGHT];
        const lv_point_precise_t *pts = lv_line_get_points(wave_line);
        int32_t min_y = 1000;
        int32_t max_y = -1000;
        uint32_t above_diff = 0U;
        uint32_t below_diff = 0U;
        int32_t x;
        int32_t y;
        assert(pts != NULL);
        for (i = 0U; i < SPECTRUM_WAVE_SAMPLES; ++i) {
            if ((int32_t)pts[i].y < min_y) min_y = (int32_t)pts[i].y;
            if ((int32_t)pts[i].y > max_y) max_y = (int32_t)pts[i].y;
        }
        assert(min_y < 40 && max_y > 68);
        /* Compare live sine framebuffer against flat-silence framebuffer strictly above & below center. */
        memcpy(scope_sine_fb, framebuffer, sizeof scope_sine_fb);
        memset(mock_spectrum.wave, 0, sizeof mock_spectrum.wave);
        advance(2);
        for (y = vis_area.y1 + 16; y <= vis_area.y1 + 48; ++y) {
            for (x = vis_area.x1 + 16; x <= vis_area.x2 - 16; ++x) {
                size_t idx = (size_t)y * DISPLAY_WIDTH + (size_t)x;
                if (scope_sine_fb[idx] != framebuffer[idx]) {
                    above_diff++;
                }
            }
        }
        for (y = vis_area.y1 + 60; y <= vis_area.y1 + 92; ++y) {
            for (x = vis_area.x1 + 16; x <= vis_area.x2 - 16; ++x) {
                size_t idx = (size_t)y * DISPLAY_WIDTH + (size_t)x;
                if (scope_sine_fb[idx] != framebuffer[idx]) {
                    below_diff++;
                }
            }
        }
        assert(above_diff >= 30U && below_diff >= 30U);
        for (i = 0U; i < SPECTRUM_WAVE_SAMPLES; ++i) {
            mock_spectrum.wave[i] = sine_quarter[i % 16U];
        }
        advance(2);
    }

    /* Tap 3 inside vis_curtain -> VU mode (dual 220..320 arcs + stereo ballistic needles). */
    tap_point((uint16_t)((vis_area.x1 + vis_area.x2) / 2),
              (uint16_t)((vis_area.y1 + vis_area.y2) / 2));
    assert(find_exact_label(lv_screen_active(), "VU") != NULL);
    assert(find_visible_line_with_count(vis_curtain_obj, SPECTRUM_WAVE_SAMPLES, 0U) == NULL);
    advance(6);
    vu_arc_l = find_visible_arc_by_range(vis_curtain_obj, 0, 100, 0U);
    vu_arc_r = find_visible_arc_by_range(vis_curtain_obj, 0, 100, 1U);
    vu_needle_l = find_visible_line_with_count(vis_curtain_obj, 2U, 0U);
    vu_needle_r = find_visible_line_with_count(vis_curtain_obj, 2U, 1U);
    assert(vu_arc_l != NULL && vu_arc_r != NULL);
    assert(vu_needle_l != NULL && vu_needle_r != NULL);
    assert((int32_t)lv_arc_get_bg_angle_start(vu_arc_l) == 220 &&
           (int32_t)lv_arc_get_bg_angle_end(vu_arc_l) == 320);
    assert((int32_t)lv_arc_get_bg_angle_start(vu_arc_r) == 220 &&
           (int32_t)lv_arc_get_bg_angle_end(vu_arc_r) == 320);
    {
        const lv_point_precise_t *nl = lv_line_get_points(vu_needle_l);
        const lv_point_precise_t *nr = lv_line_get_points(vu_needle_r);
        int32_t old_lx = (int32_t)nl[1].x;
        int32_t old_rx = (int32_t)nr[1].x;
        int32_t old_la = lv_arc_get_value(vu_arc_l);
        int32_t old_ra = lv_arc_get_value(vu_arc_r);
        assert((int32_t)nl[0].x == 118 && (int32_t)nl[0].y == 94);
        assert((int32_t)nr[0].x == 346 && (int32_t)nr[0].y == 94);
        assert(old_la > old_ra);
        assert(old_lx > 118 && old_rx < 346);

        /* Flip stereo VU targets (L=15, R=95) and verify ballistic arcs & needles respond. */
        mock_spectrum.vu_left = 15U;
        mock_spectrum.vu_right = 95U;
        advance(12);
        nl = lv_line_get_points(vu_needle_l);
        nr = lv_line_get_points(vu_needle_r);
        assert(lv_arc_get_value(vu_arc_l) < old_la);
        assert(lv_arc_get_value(vu_arc_r) > old_ra);
        assert((int32_t)nl[1].x < old_lx && (int32_t)nl[1].x < 118);
        assert((int32_t)nr[1].x > old_rx && (int32_t)nr[1].x > 346);
    }

    /* Tap 4 inside vis_curtain -> wraps back to Bars. */
    tap_point((uint16_t)((vis_area.x1 + vis_area.x2) / 2),
              (uint16_t)((vis_area.y1 + vis_area.y2) / 2));
    assert(find_exact_label(lv_screen_active(), "Bars") != NULL);
    assert(find_visible_arc_by_range(vis_curtain_obj, 0, 100, 0U) == NULL);

    /* Tapping header "Vis" button closes vis_curtain cleanly and restores hero_card. */
    click_button_obj(find_header_button("Vis"));
    advance(5);
    assert(!lv_obj_is_visible(vis_curtain_obj));
    assert(lv_obj_is_visible(now_cover_image()));

    /* Swiping up while vis_curtain is open also closes vis_curtain cleanly. */
    click_button_obj(find_header_button("Vis"));
    advance(5);
    assert(lv_obj_is_visible(vis_curtain_obj));
    swipe_drag(240U, 120U, 240U, 60U);
    advance(5);
    assert(!lv_obj_is_visible(vis_curtain_obj));
    assert(lv_obj_is_visible(now_cover_image()));

    /* 2. Audio curtain: radial vol_arc + symmetrical bal_arc + interactive 5-band EQ Curve. */
    click_button_obj(find_header_button("Audio"));
    advance(5);
    audio_curtain_obj = lv_obj_get_parent(lv_obj_get_parent(find_label(lv_screen_active(), "Flat", true)));
    assert(audio_curtain_obj != NULL && lv_obj_is_visible(audio_curtain_obj));
    assert_curtain_children_disjoint(audio_curtain_obj);

    vol_arc_obj = find_visible_arc_by_range(audio_curtain_obj, 0, 100, 0U);
    bal_arc_obj = find_visible_arc_by_range(audio_curtain_obj, -12, 12, 0U);
    assert(vol_arc_obj != NULL && lv_arc_get_value(vol_arc_obj) == 55);
    assert(bal_arc_obj != NULL && lv_arc_get_mode(bal_arc_obj) == LV_ARC_MODE_SYMMETRICAL);
    assert(lv_arc_get_value(bal_arc_obj) == 0);
    assert(find_label(audio_curtain_obj, "80:+0", true) != NULL);

    /* Step balance Right (+2 dB) and verify bal_arc updates live. */
    click_button_obj(find_child_button_exact(audio_curtain_obj, "R"));
    assert(balance_calls == 1U && last_balance_val == 2);
    assert(player.stereo_balance == 2 && lv_arc_get_value(bal_arc_obj) == 2);

    /* Switch to "Curve" view: hides 5-band buttons, shows eq_curve_panel (304x36), zero overlap. */
    click_button_obj(find_child_button_exact(audio_curtain_obj, "Curve"));
    advance(2);
    assert(find_child_button_exact(audio_curtain_obj, "Bands") != NULL);
    assert(find_label(audio_curtain_obj, "80:", true) == NULL);
    assert_curtain_children_disjoint(audio_curtain_obj);
    for (i = 0U; i < lv_obj_get_child_count(audio_curtain_obj); ++i) {
        lv_obj_t *child = lv_obj_get_child(audio_curtain_obj, (int32_t)i);
        if (lv_obj_is_visible(child) && lv_obj_get_width(child) == 304 && lv_obj_get_height(child) == 36) {
            eq_curve_obj = child;
            break;
        }
    }
    assert(eq_curve_obj != NULL);
    eq_curve_line_obj = find_visible_line_with_count(eq_curve_obj, 17U, 0U);
    assert(eq_curve_line_obj != NULL);
    assert(find_visible_line_with_count(eq_curve_obj, 2U, 0U) != NULL);

    /* Click "Rock" preset -> spline reflects Rock (+4, +1, -2, +2, +4). */
    click_button_obj(find_child_button_exact(audio_curtain_obj, "Rock"));
    advance(2);
    assert(player.eq_preset == AUDIO_EQ_ROCK);
    {
        uint32_t qspi_before;
        PersistState loaded;
        const lv_point_precise_t *pts = lv_line_get_points(eq_curve_line_obj);
        assert(pts != NULL);
        assert(pts[0].y < pts[8].y && pts[16].y < pts[8].y);
        assert(pts[0].y < 17 && pts[8].y > 17);

        /* Drag node 0 (80 Hz) upward across upper-deck swipe threshold -> boosts band 0 (+6..+12 dB),
         * switches preset to Cust, does NOT collapse audio_curtain via Swipe Up,
         * and commits to QSPI flash ONLY on release (not during intermediate dragging ticks). */
        lv_obj_get_content_coords(eq_curve_obj, &curve_content);
        eq_band_calls = 0U;
        memset(eq_band_calls_per, 0, sizeof eq_band_calls_per);
        qspi_before = qspi_write_calls;
        input.x = (uint16_t)(curve_content.x1 + (int32_t)pts[0].x);
        input.y = (uint16_t)(curve_content.y1 + (int32_t)pts[0].y);
        input.pressed = true;
        player_ui_step(50);
        assert(qspi_write_calls == qspi_before);
        input.y = (uint16_t)(curve_content.y1 + 5);
        player_ui_step(50);
        assert(qspi_write_calls == qspi_before);
        input.y = (uint16_t)(curve_content.y1 - 30); /* >40 px total upward drag */
        player_ui_step(50);
        assert(qspi_write_calls == qspi_before);
        input.pressed = false;
        advance(3);
        assert(qspi_write_calls == qspi_before + 1U);
        memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
        assert(persist_load(&loaded));
        assert(loaded.eq_preset == AUDIO_EQ_CUSTOM);
        assert(loaded.custom_eq_bands[0] == player.custom_eq_bands[0] &&
               loaded.custom_eq_bands[0] >= 6 && loaded.custom_eq_bands[0] <= 12);
        assert(loaded.custom_eq_bands[1] == 1 && loaded.custom_eq_bands[2] == -2 &&
               loaded.custom_eq_bands[3] == 2 && loaded.custom_eq_bands[4] == 4);
    }
    assert(lv_obj_is_visible(audio_curtain_obj) && lv_obj_is_visible(eq_curve_obj));
    assert(eq_band_calls_per[0] > 0U);
    assert(last_eq_band == 0U && last_eq_band_gain >= 6 && last_eq_band_gain <= 12);
    assert(player.custom_eq_bands[0] >= 6 && player.custom_eq_bands[0] <= 12);
    assert(player.eq_preset == AUDIO_EQ_CUSTOM);

    /* Drag node 4 (12 kHz, x >= 444 right-edge zone) downward -> cuts band 4, does NOT trigger edge volume,
     * and commits to QSPI flash ONLY on release (surviving cold power-off with cleared BKPSRAM). */
    {
        uint32_t vol_before_node4 = player.volume;
        uint32_t qspi_before = qspi_write_calls;
        PersistState loaded;
        const lv_point_precise_t *pts = lv_line_get_points(eq_curve_line_obj);
        lv_obj_get_content_coords(eq_curve_obj, &curve_content);
        input.x = (uint16_t)(curve_content.x1 + (int32_t)pts[16].x);
        input.y = (uint16_t)(curve_content.y1 + (int32_t)pts[16].y);
        input.pressed = true;
        player_ui_step(50);
        assert(qspi_write_calls == qspi_before);
        input.y = (uint16_t)(curve_content.y1 + 29);
        player_ui_step(50);
        assert(qspi_write_calls == qspi_before);
        input.y = (uint16_t)(curve_content.y1 + 32);
        player_ui_step(50);
        assert(qspi_write_calls == qspi_before);
        input.pressed = false;
        advance(3);
        assert(player.volume == vol_before_node4);
        assert(player.custom_eq_bands[4] <= -6);
        assert(lv_obj_is_visible(audio_curtain_obj));
        assert(qspi_write_calls == qspi_before + 1U);
        memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
        assert(persist_load(&loaded));
        assert(loaded.eq_preset == AUDIO_EQ_CUSTOM);
        assert(loaded.custom_eq_bands[0] == player.custom_eq_bands[0]);
        assert(loaded.custom_eq_bands[4] == player.custom_eq_bands[4] &&
               loaded.custom_eq_bands[4] <= -6);

        /* Tapping an unchanged node in Cust must not trigger an extra QSPI flash write. */
        qspi_before = qspi_write_calls;
        pts = lv_line_get_points(eq_curve_line_obj);
        input.x = (uint16_t)(curve_content.x1 + (int32_t)pts[0].x);
        input.y = (uint16_t)(curve_content.y1 + (int32_t)pts[0].y);
        input.pressed = true;
        player_ui_step(50);
        input.pressed = false;
        advance(3);
        assert(qspi_write_calls == qspi_before);

        /* Mid-drag backlight OFF must still flush pending EQ curve QSPI flash commit via reset_gesture_state(). */
        qspi_before = qspi_write_calls;
        pts = lv_line_get_points(eq_curve_line_obj);
        input.x = (uint16_t)(curve_content.x1 + (int32_t)pts[8].x);
        input.y = (uint16_t)(curve_content.y1 + (int32_t)pts[8].y);
        input.pressed = true;
        player_ui_step(50);
        input.y = (uint16_t)(curve_content.y1 + 2);
        player_ui_step(50);
        assert(player.custom_eq_bands[2] >= 6);
        assert(qspi_write_calls == qspi_before);
        display_set_backlight(false);
        player_ui_step(50);
        assert(qspi_write_calls == qspi_before + 1U);
        memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
        assert(persist_load(&loaded));
        assert(loaded.eq_preset == AUDIO_EQ_CUSTOM);
        assert(loaded.custom_eq_bands[2] == player.custom_eq_bands[2] &&
               loaded.custom_eq_bands[2] >= 6);
        input.pressed = false;
        display_set_backlight(true);
        advance(6);
    }

    /* Click "Bands" toggle -> 5-band buttons return with updated "80:+..." caption. */
    click_button_obj(find_child_button_exact(audio_curtain_obj, "Bands"));
    advance(2);
    assert(!lv_obj_is_visible(eq_curve_obj));
    assert(find_child_button_exact(audio_curtain_obj, "Curve") != NULL);
    assert(find_label(audio_curtain_obj, "80:+", true) != NULL);
    {
        char expected[16];
        (void)snprintf(expected, sizeof expected, "80:+%ld", (long)player.custom_eq_bands[0]);
        assert(find_label(audio_curtain_obj, expected, true) != NULL);
    }

    click_button_obj(find_header_button("Audio"));
    advance(5);
    assert(lv_obj_is_visible(now_cover_image()));
}

static void phase3_vinyl_crossfade_backdrop_and_arc_check(const uint8_t *font, size_t font_bytes)
{
    lv_obj_t *boot_img;
    lv_obj_t *cover_img;
    lv_obj_t *backdrop_img;
    lv_obj_t *progress_arc;
    const lv_image_dsc_t *boot_dsc;
    const lv_image_dsc_t *default_dsc;
    const lv_image_dsc_t *backdrop_dsc;
    lv_point_t pivot;
    uint32_t boot_hash_before;
    uint32_t cover_hash_before;
    uint32_t i;
    int32_t rot_after_300;
    int32_t rot_paused;
    lv_opa_t opa_start;
    lv_opa_t opa_mid;

    memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
    memset(mock_qspi, 0xFF, sizeof mock_qspi);
    memset(&player, 0, sizeof player);
    player.state = PLAYER_STOPPED;
    player.volume = 50U;
    player.duration_ms = 180000U;
    player.sample_rate = 44100U;
    player.seekable = true;
    active_stub_paths = paths;
    stub_track_count = 3U;
    library.status = LIBRARY_SCANNING;
    library.count = 3U;
    library.error = 0U;
    library.generation++;
    selected_path[0] = '\0';
    memset(&metadata, 0, sizeof metadata);
    metadata.picture_result = METADATA_NONE;
    metadata.lyrics_result = LYRICS_EMPTY;
    metadata_available = true;
    mock_backlight_on = true;
    simulate_pending_switch = false;

    assert(player_ui_init(font, font_bytes));

    /* 1. Boot vinyl rotates via LVGL transform (pivot 44,44) without CPU re-rasterization. */
    boot_img = boot_vinyl_image();
    assert(boot_img != NULL);
    lv_image_get_pivot(boot_img, &pivot);
    assert(pivot.x == (int32_t)(BOOT_SPLASH_VINYL_SIZE / 2U) &&
           pivot.y == (int32_t)(BOOT_SPLASH_VINYL_SIZE / 2U));
    boot_dsc = (const lv_image_dsc_t *)lv_image_get_src(boot_img);
    assert(boot_dsc != NULL && boot_dsc->data != NULL &&
           boot_dsc->header.w == BOOT_SPLASH_VINYL_SIZE &&
           boot_dsc->header.h == BOOT_SPLASH_VINYL_SIZE);
    boot_hash_before = fnv1a_bytes(boot_dsc->data, boot_dsc->data_size);
    for (i = 0U; i < 15U; ++i) {
        player_ui_step(20); /* 300 ms */
    }
    assert(lv_image_get_rotation(boot_img) > 0 && lv_image_get_rotation(boot_img) < 3600);
    assert(fnv1a_bytes(boot_dsc->data, boot_dsc->data_size) == boot_hash_before);

    /* Finish boot and start playing no-artwork track on Now playing. */
    library.status = LIBRARY_READY;
    advance(25);
    click("\xE4\xB8\xAD\xE6\x96\x87.mp3");
    advance(5);
    assert(player.state == PLAYER_PLAYING);

    cover_img = now_cover_image();
    backdrop_img = now_backdrop_image();
    progress_arc = now_cover_progress_arc();
    assert(cover_img != NULL && lv_obj_is_visible(cover_img));
    assert(backdrop_img != NULL && !lv_obj_is_visible(backdrop_img));
    assert(lv_obj_get_index(backdrop_img) == 0);
    assert(!lv_obj_has_flag(backdrop_img, LV_OBJ_FLAG_CLICKABLE));
    assert(progress_arc != NULL && lv_obj_is_visible(progress_arc));
    assert(lv_obj_get_x(progress_arc) == 14 && lv_obj_get_y(progress_arc) == 7);
    assert(lv_obj_get_width(progress_arc) == 104 && lv_obj_get_height(progress_arc) == 104);
    assert(!lv_obj_has_flag(progress_arc, LV_OBJ_FLAG_CLICKABLE));
    assert(!lv_obj_has_flag(progress_arc, LV_OBJ_FLAG_SCROLLABLE));

    /* 2. Fallback vinyl rotates smoothly via LVGL transform (pivot 48,48) with static pixels. */
    lv_image_get_pivot(cover_img, &pivot);
    assert(pivot.x == (int32_t)(BOOT_SPLASH_COVER_SIZE / 2U) &&
           pivot.y == (int32_t)(BOOT_SPLASH_COVER_SIZE / 2U));
    default_dsc = (const lv_image_dsc_t *)lv_image_get_src(cover_img);
    assert(default_dsc != NULL && default_dsc->data != NULL &&
           default_dsc->header.w == BOOT_SPLASH_COVER_SIZE &&
           default_dsc->header.h == BOOT_SPLASH_COVER_SIZE);
    cover_hash_before = fnv1a_bytes(default_dsc->data, default_dsc->data_size);
    for (i = 0U; i < 15U; ++i) {
        player_ui_step(20); /* 300 ms */
    }
    rot_after_300 = lv_image_get_rotation(cover_img);
    assert(rot_after_300 > 0 && rot_after_300 < 3600);
    assert(fnv1a_bytes(default_dsc->data, default_dsc->data_size) == cover_hash_before);

    /* Pausing freezes vinyl rotation; resuming continues spinning. */
    click(LV_SYMBOL_PAUSE);
    assert(player.state == PLAYER_PAUSED);
    rot_paused = lv_image_get_rotation(cover_img);
    for (i = 0U; i < 15U; ++i) {
        player_ui_step(20);
    }
    assert(lv_image_get_rotation(cover_img) == rot_paused);
    click(LV_SYMBOL_PLAY);
    assert(player.state == PLAYER_PLAYING);
    for (i = 0U; i < 15U; ++i) {
        player_ui_step(20);
    }
    assert(lv_image_get_rotation(cover_img) != rot_paused);

    /* 3. Cover progress arc mirrors 50% playback progress (~500 permille) and hides with curtains. */
    player.duration_ms = 180000U;
    player.sample_rate = 44100U;
    player.consumed_frames = 90ULL * 44100ULL;
    player_ui_step(20);
    assert(lv_arc_get_value(progress_arc) >= 495 && lv_arc_get_value(progress_arc) <= 505);
    click_button_obj(find_header_button("Vis"));
    advance(4);
    assert(!lv_obj_is_visible(progress_arc));
    click_button_obj(find_header_button("Vis"));
    advance(5);
    assert(lv_obj_is_visible(progress_arc));
    assert(lv_obj_get_y(progress_arc) == 7);

    /* 4. Binding an embedded PNG cover resets rotation to 0, cross-fades 0->255 over 200 ms,
     *    and activates now_backdrop_img with non-zero red-tinted 32x18 RGB565 pixels. */
    metadata.picture_result = METADATA_READY;
    metadata.picture_format = METADATA_PNG;
    metadata.picture_width = 128;
    metadata.picture_height = 128;
    metadata.picture_bytes = (uint32_t)test_cover_png_solid(
        metadata.picture, sizeof metadata.picture, 128, 128);
    simulate_pending_switch = true;
    click(LV_SYMBOL_NEXT);
    simulate_pending_switch = false;
    player.command_pending = false;
    player.generation++;
    player.state = PLAYER_PLAYING;
    for (i = 0U; i < 20U; ++i) {
        player_ui_step(20);
        if (lv_image_get_src(cover_img) != default_dsc) {
            break;
        }
    }
    assert(lv_image_get_src(cover_img) != default_dsc);
    assert(lv_image_get_rotation(cover_img) == 0);
    opa_start = lv_obj_get_style_image_opa(cover_img, 0);
    assert(opa_start < LV_OPA_COVER);

    assert(lv_obj_is_visible(backdrop_img));
    assert(!lv_image_get_antialias(backdrop_img));
    assert(lv_obj_get_style_image_opa(backdrop_img, 0) == LV_OPA_COVER);
    assert(lv_image_get_scale_x(backdrop_img) == LV_SCALE_NONE);
    assert(lv_image_get_scale_y(backdrop_img) == LV_SCALE_NONE);
    assert(lv_image_get_scale_x(cover_img) == LV_SCALE_NONE);
    backdrop_dsc = (const lv_image_dsc_t *)lv_image_get_src(backdrop_img);
    assert(backdrop_dsc != NULL && backdrop_dsc->data != NULL &&
           backdrop_dsc->header.cf == LV_COLOR_FORMAT_RGB565 &&
           backdrop_dsc->header.w == DISPLAY_WIDTH &&
           backdrop_dsc->header.h == 234U);
    {
        const uint16_t *px = (const uint16_t *)backdrop_dsc->data;
        uint32_t count = DISPLAY_WIDTH * 234U;
        uint32_t non_zero = 0U;
        uint32_t red_tinted = 0U;
        for (i = 0U; i < count; i += 37U) {
            uint16_t v = px[i];
            if (v != 0U) {
                uint32_t r5 = (v >> 11U) & 0x1FU;
                uint32_t g6 = (v >> 5U) & 0x3FU;
                uint32_t b5 = v & 0x1FU;
                non_zero++;
                if (r5 > b5 && (r5 * 2U) > g6) {
                    red_tinted++;
                }
            }
        }
        assert(non_zero > 0U && red_tinted == non_zero);
    }

    /* Mid-fade (~100 ms): strictly between start and full cover, driven through DMA2D blits. */
    {
        uint32_t dma2d_before = mock_display_diag.dma2d_ops;
        for (i = 0U; i < 5U; ++i) {
            player_ui_step(20);
        }
        assert(mock_display_diag.dma2d_ops > dma2d_before);
    }
    opa_mid = lv_obj_get_style_image_opa(cover_img, 0);
    assert(opa_mid > opa_start && opa_mid < LV_OPA_COVER);

    /* Settled (>= 250 ms post-bind): full LV_OPA_COVER and red cover pixels match cleanly. */
    advance(3); /* +150 ms -> 250 ms total */
    assert(lv_obj_get_style_image_opa(cover_img, 0) == LV_OPA_COVER);
    cover_render_check(true);
    /* Verify 1:1 pre-upscaled 480x234 backdrop paints red-tinted pixels across left, right, and bottom gutters. */
    {
        static const uint32_t gutter_pts[3][2] = {
            { 4U, 38U + 128U },
            { 475U, 38U + 128U },
            { 240U, 38U + 232U }
        };
        for (i = 0U; i < 3U; ++i) {
            uint16_t px = framebuffer[(size_t)gutter_pts[i][1] * DISPLAY_WIDTH + gutter_pts[i][0]];
            uint32_t r5 = (px >> 11U) & 0x1FU;
            uint32_t b5 = px & 0x1FU;
            assert(r5 >= 4U && r5 > b5);
        }
    }

    /* Regression: slow UI flush (55 ms) inside artwork_yield() must NOT starve PNG decode. */
    {
        uint32_t flushes_before = mock_flush_is_last_count;
        uint32_t os_before;
        metadata.picture_result = METADATA_READY;
        metadata.picture_format = METADATA_PNG;
        metadata.picture_width = 256;
        metadata.picture_height = 256;
        metadata.picture_bytes = (uint32_t)test_cover_png_solid(
            metadata.picture, sizeof metadata.picture, 256, 256);
        assert(metadata.picture_bytes > 0U);
        player.generation++;
        os_before = simulated_os_ms;
        os_tick_step_on_read = 1U;
        mock_flush_stall_ms = 55U;
        player_ui_step(20);
        os_tick_step_on_read = 0U;
        mock_flush_stall_ms = 0U;
        /* A 256x256 decode makes ~10+ yield checks; post-render 64 ms cooldown bounds mid-decode flushes. */
        assert(mock_flush_is_last_count - flushes_before <= 3U);
        assert(simulated_os_ms - os_before < 300U);
        advance(6);
        cover_render_check(true);
    }

    /* Real album artwork must never spin while playing. */
    for (i = 0U; i < 15U; ++i) {
        player_ui_step(20);
    }
    assert(lv_image_get_rotation(cover_img) == 0);

    /* 5. Switching to a no-artwork track hides now_backdrop_img and resumes vinyl spin. */
    metadata.picture_result = METADATA_NONE;
    click(LV_SYMBOL_NEXT);
    advance(4);
    assert(!lv_obj_is_visible(backdrop_img));
    assert(lv_image_get_src(cover_img) == default_dsc);
    for (i = 0U; i < 15U; ++i) {
        player_ui_step(20);
    }
    assert(lv_image_get_rotation(cover_img) > 0 && lv_image_get_rotation(cover_img) < 3600);
}

static lv_obj_t *find_header_bar(void)
{
    lv_obj_t *root = lv_screen_active();
    uint32_t i;
    for (i = 0U; i < lv_obj_get_child_count(root); ++i) {
        lv_obj_t *child = lv_obj_get_child(root, (int32_t)i);
        if (lv_obj_get_x(child) == 0 && lv_obj_get_y(child) == 0 &&
            lv_obj_get_width(child) == (int32_t)DISPLAY_WIDTH &&
            lv_obj_get_height(child) == 38) {
            return child;
        }
    }
    return NULL;
}

static lv_obj_t *find_visible_ambient_view(void)
{
    lv_obj_t *root = lv_screen_active();
    uint32_t i;
    for (i = 0U; i < lv_obj_get_child_count(root); ++i) {
        lv_obj_t *child = lv_obj_get_child(root, (int32_t)i);
        if (lv_obj_is_visible(child) &&
            lv_obj_get_x(child) == 0 && lv_obj_get_y(child) == 0 &&
            lv_obj_get_width(child) == (int32_t)DISPLAY_WIDTH &&
            lv_obj_get_height(child) == (int32_t)DISPLAY_HEIGHT &&
            label(child, "SY-RTOS") == NULL) {
            return child;
        }
    }
    return NULL;
}

static lv_obj_t *find_ambient_cover_img(lv_obj_t *ambient_view)
{
    uint32_t i;
    for (i = 0U; i < lv_obj_get_child_count(ambient_view); ++i) {
        lv_obj_t *child = lv_obj_get_child(ambient_view, (int32_t)i);
        if (lv_obj_check_type(child, &lv_image_class) &&
            lv_obj_get_width(child) != (int32_t)DISPLAY_WIDTH) {
            return child;
        }
    }
    return NULL;
}

static lv_obj_t *find_ambient_backdrop_img(lv_obj_t *ambient_view)
{
    uint32_t i;
    for (i = 0U; i < lv_obj_get_child_count(ambient_view); ++i) {
        lv_obj_t *child = lv_obj_get_child(ambient_view, (int32_t)i);
        if (lv_obj_check_type(child, &lv_image_class) &&
            lv_obj_get_width(child) == (int32_t)DISPLAY_WIDTH &&
            lv_obj_get_height(child) == (int32_t)DISPLAY_HEIGHT) {
            return child;
        }
    }
    return NULL;
}

static lv_obj_t *find_ambient_arc(lv_obj_t *ambient_view)
{
    uint32_t i;
    for (i = 0U; i < lv_obj_get_child_count(ambient_view); ++i) {
        lv_obj_t *child = lv_obj_get_child(ambient_view, (int32_t)i);
        if (lv_obj_check_type(child, &lv_arc_class)) {
            return child;
        }
    }
    return NULL;
}

static lv_obj_t *find_ambient_bar(lv_obj_t *ambient_view)
{
    uint32_t i;
    for (i = 0U; i < lv_obj_get_child_count(ambient_view); ++i) {
        lv_obj_t *child = lv_obj_get_child(ambient_view, (int32_t)i);
        if (lv_obj_check_type(child, &lv_bar_class)) {
            return child;
        }
    }
    return NULL;
}

static size_t lv_mem_used_bytes(void)
{
    lv_mem_monitor_t mon;
    memset(&mon, 0, sizeof mon);
    lv_mem_monitor(&mon);
    return mon.total_size - mon.free_size;
}

static void phase3_ambient_desk_mode_check(const uint8_t *font, size_t font_bytes)
{
    lv_obj_t *hdr;
    lv_obj_t *cover_img;
    lv_obj_t *amb_view;
    lv_obj_t *amb_cover;
    lv_obj_t *amb_backdrop;
    lv_obj_t *amb_arc;
    lv_obj_t *amb_bar;
    const lv_image_dsc_t *vinyl_dsc;
    PlayerUiDiagnostics ui_diag;
    PersistState loaded;
    size_t mem_now_no_art;
    size_t mem_amb_vinyl;
    size_t mem_amb_cover;
    size_t mem_after_exit;
    uint32_t i;
    int32_t rot_paused;
    lv_area_t cover_area;

    memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
    memset(mock_qspi, 0xFF, sizeof mock_qspi);
    memset(&player, 0, sizeof player);
    player.state = PLAYER_STOPPED;
    player.volume = 50U;
    player.codec = TRACK_CODEC_FLAC;
    player.duration_ms = 200000U;
    player.sample_rate = 48000U;
    player.consumed_frames = 100ULL * 48000ULL;
    player.seekable = true;
    active_stub_paths = paths;
    stub_track_count = 3U;
    library.status = LIBRARY_READY;
    library.count = 3U;
    library.error = 0U;
    library.generation++;
    selected_path[0] = '\0';
    memset(&metadata, 0, sizeof metadata);
    strcpy_s(metadata.artist, sizeof metadata.artist, "Desk Artist");
    strcpy_s(metadata.album, sizeof metadata.album, "Showcase");
    metadata.picture_result = METADATA_NONE;
    metadata.lyrics_result = LYRICS_OK;
    metadata.lyrics.count = 2U;
    metadata.lyrics.lines[0].milliseconds = 0U;
    metadata.lyrics.lines[0].offset = 0U;
    metadata.lyrics.lines[1].milliseconds = 150000U;
    metadata.lyrics.lines[1].offset = 20U;
    strcpy_s(metadata.lyrics.text, sizeof metadata.lyrics.text, "Ambient line one");
    strcpy_s(metadata.lyrics.text + 20, sizeof metadata.lyrics.text - 20, "Ambient line two");
    metadata_available = true;
    mock_backlight_on = true;
    simulate_pending_switch = false;

    assert(player_ui_init(font, font_bytes));
    advance(30);
    click("\xE4\xB8\xAD\xE6\x96\x87.mp3");
    advance(5);
    assert(player.state == PLAYER_PLAYING);

    hdr = find_header_bar();
    cover_img = now_cover_image();
    assert(hdr != NULL && lv_obj_is_visible(hdr));
    assert(cover_img != NULL && lv_obj_is_visible(cover_img));
    assert(find_visible_ambient_view() == NULL);
    mem_now_no_art = lv_mem_used_bytes();

    /* Swiping horizontally across cover changes track and must NOT enter Ambient mode. */
    lv_obj_get_coords(cover_img, &cover_area);
    swipe_drag((uint16_t)(cover_area.x2 - 10), (uint16_t)((cover_area.y1 + cover_area.y2) / 2),
               (uint16_t)(cover_area.x1 + 10), (uint16_t)((cover_area.y1 + cover_area.y2) / 2));
    advance(5);
    assert(lv_obj_is_visible(hdr));
    assert(find_visible_ambient_view() == NULL);
    assert(strcmp(selected_path, paths[1]) == 0);

    /* 1. Tapping cover (96x96) on Now Playing enters SCREEN_AMBIENT with 180x180 spinning vinyl. */
    player.codec = TRACK_CODEC_FLAC;
    player.duration_ms = 200000U;
    player.sample_rate = 48000U;
    player.source_sample_rate = 48000U;
    player.consumed_frames = 100ULL * 48000ULL;
    player_ui_step(20);
    tap_button_immediate(cover_img);
    advance(6);
    assert(!lv_obj_is_visible(hdr));
    amb_view = find_visible_ambient_view();
    assert(amb_view != NULL);
    amb_cover = find_ambient_cover_img(amb_view);
    amb_backdrop = find_ambient_backdrop_img(amb_view);
    amb_arc = find_ambient_arc(amb_view);
    amb_bar = find_ambient_bar(amb_view);
    assert(amb_cover != NULL && lv_obj_is_visible(amb_cover));
    assert(amb_backdrop != NULL && !lv_obj_is_visible(amb_backdrop));
    assert(amb_arc != NULL && lv_obj_is_visible(amb_arc));
    assert(lv_obj_get_x(amb_arc) == 16 && lv_obj_get_y(amb_arc) == 32 &&
           lv_obj_get_width(amb_arc) == 208 && lv_obj_get_height(amb_arc) == 208);
    assert(amb_bar != NULL && lv_obj_is_visible(amb_bar));
    assert(lv_obj_get_x(amb_bar) == 0 && lv_obj_get_y(amb_bar) == 269 &&
           lv_obj_get_width(amb_bar) == (int32_t)DISPLAY_WIDTH && lv_obj_get_height(amb_bar) == 3);
    assert(lv_arc_get_value(amb_arc) >= 495 && lv_arc_get_value(amb_arc) <= 505);
    assert(lv_bar_get_value(amb_bar) >= 495 && lv_bar_get_value(amb_bar) <= 505);

    vinyl_dsc = (const lv_image_dsc_t *)lv_image_get_src(amb_cover);
    assert(vinyl_dsc != NULL && vinyl_dsc->data != NULL &&
           vinyl_dsc->header.w == 180U && vinyl_dsc->header.h == 180U);
    mem_amb_vinyl = lv_mem_used_bytes();
    assert(mem_amb_vinyl >= mem_now_no_art + 60000U);

    for (i = 0U; i < 15U; ++i) {
        player_ui_step(20);
    }
    assert(lv_image_get_rotation(amb_cover) > 0 && lv_image_get_rotation(amb_cover) < 3600);
    assert(label(amb_view, "another.mp3") != NULL);
    assert(label(amb_view, "Desk Artist") != NULL);
    assert(label(amb_view, "FLAC") != NULL && label(amb_view, "48.0 kHz") != NULL);
    assert(label(amb_view, "Ambient line one") != NULL);
    assert(label(amb_view, "Ambient line two") != NULL);

    /* 2. Auto-hiding overlay controls: hidden initially -> tap reveals Prev/Pause/Next/Exit -> hides after 3000 ms. */
    assert(find_label(amb_view, "Exit", true) == NULL);
    input.x = 320U;
    input.y = 120U;
    input.pressed = true;
    player_ui_step(50);
    input.pressed = false;
    advance(4); /* 200 ms fade-in */
    {
        lv_obj_t *exit_lbl = find_label(amb_view, "Exit", true);
        lv_obj_t *controls_bar;
        assert(exit_lbl != NULL);
        assert(find_label(amb_view, LV_SYMBOL_PREV, true) != NULL);
        assert(find_label(amb_view, LV_SYMBOL_PAUSE, true) != NULL);
        assert(find_label(amb_view, LV_SYMBOL_NEXT, true) != NULL);
        controls_bar = lv_obj_get_parent(lv_obj_get_parent(exit_lbl));
        assert(lv_obj_get_y(controls_bar) == 216 && lv_obj_get_height(controls_bar) == 40);
    }

    /* Pause/Play inside overlay works and pauses/resumes vinyl spin. */
    click(LV_SYMBOL_PAUSE);
    assert(player.state == PLAYER_PAUSED);
    rot_paused = lv_image_get_rotation(amb_cover);
    for (i = 0U; i < 10U; ++i) {
        player_ui_step(20);
    }
    assert(lv_image_get_rotation(amb_cover) == rot_paused);
    click(LV_SYMBOL_PLAY);
    assert(player.state == PLAYER_PLAYING);

    /* Advance 3300 ms untouched -> overlay pills auto-hide cleanly. */
    advance(66);
    assert(find_label(amb_view, "Exit", true) == NULL);

    /* Right-edge vertical drag in Ambient adjusts volume cleanly without revealing controls overlay. */
    {
        uint32_t vol_before = player.volume;
        swipe_drag(456U, 170U, 456U, 130U);
        advance(2);
        assert(player.volume > vol_before);
        assert(find_label(amb_view, "Exit", true) == NULL);
    }

    /* 3. Switching from Ambient spinning vinyl to a large 640x640 (~740 KiB) embedded PNG cover
     *    frees ambient_vinyl_buf before decode so LODEPNG_MAX_ALLOC stays unobstructed, yields
     *    image_error == 0, binds 200x200 cover with rotation == 0, and activates backdrop. */
    metadata.picture_result = METADATA_READY;
    metadata.picture_format = METADATA_PNG;
    metadata.picture_width = 640;
    metadata.picture_height = 640;
    metadata.picture_bytes = (uint32_t)test_cover_png_solid(
        metadata.picture, sizeof metadata.picture, 640, 640);
    if (metadata.picture_bytes < 740000U) {
        memset(metadata.picture + metadata.picture_bytes, 0,
               740000U - metadata.picture_bytes);
        metadata.picture_bytes = 740000U;
    }
    swipe_drag(340U, 130U, 180U, 130U); /* Swipe Left -> Next track while staying in Ambient */
    for (i = 0U; i < 25U; ++i) {
        player_ui_step(20);
        if (lv_image_get_src(amb_cover) != vinyl_dsc &&
            lv_obj_get_width(amb_cover) == 200) {
            break;
        }
    }
    advance(6);
    player_ui_get_diagnostics(&ui_diag);
    assert(ui_diag.image_error == 0U);
    assert(find_visible_ambient_view() == amb_view);
    assert(lv_obj_get_x(amb_cover) == 20 && lv_obj_get_y(amb_cover) == 36 &&
           lv_obj_get_width(amb_cover) == 200 && lv_obj_get_height(amb_cover) == 200);
    assert(lv_image_get_rotation(amb_cover) == 0);
    assert(lv_obj_is_visible(amb_backdrop));
    assert(lv_obj_get_style_image_opa(amb_backdrop, 0) == LV_OPA_COVER);
    assert(lv_image_get_scale_x(amb_backdrop) == LV_SCALE_NONE);
    assert(lv_image_get_scale_y(amb_backdrop) == LV_SCALE_NONE);
    assert(lv_image_get_scale_x(amb_cover) == LV_SCALE_NONE);
    /* Verify 128x128 cover decodes cleanly and Ambient exit reclaims lazy Ambient art caches. */
    metadata.picture_width = 128;
    metadata.picture_height = 128;
    metadata.picture_bytes = (uint32_t)test_cover_png_solid(
        metadata.picture, sizeof metadata.picture, 128, 128);
    swipe_drag(180U, 130U, 340U, 130U); /* Swipe Right -> Prev track */
    for (i = 0U; i < 25U; ++i) {
        player_ui_step(20);
        if (lv_obj_get_width(amb_cover) == 200) {
            break;
        }
    }
    advance(6);
    player_ui_get_diagnostics(&ui_diag);
    assert(ui_diag.image_error == 0U);
    mem_amb_cover = lv_mem_used_bytes();
    assert(mem_amb_cover > mem_amb_vinyl); /* includes pre-scaled 1:1 DMA2D backdrop cache */

    /* Switching to a corrupt PNG track while in SCREEN_AMBIENT falls back cleanly to 180x180 vinyl. */
    metadata.picture_result = METADATA_READY;
    metadata.picture_format = METADATA_PNG;
    metadata.picture_bytes = 8U;
    memset(metadata.picture, 0xFF, 8U);
    swipe_drag(340U, 130U, 180U, 130U); /* Swipe Left -> Next track */
    advance(10);
    assert(find_visible_ambient_view() == amb_view);
    assert(!lv_obj_is_visible(amb_backdrop));
    assert(lv_obj_get_width(amb_cover) == 180 && lv_obj_get_height(amb_cover) == 180);
    metadata.picture_result = METADATA_NONE;

    /* 4. Tap ambient_view then click "Exit" -> returns to SCREEN_NOW, restores header_bar, frees vinyl buf. */
    input.x = 320U;
    input.y = 120U;
    input.pressed = true;
    player_ui_step(50);
    input.pressed = false;
    advance(4);
    assert(find_label(amb_view, "Exit", true) != NULL);
    click("Exit");
    advance(6);
    assert(lv_obj_is_visible(hdr));
    assert(find_visible_ambient_view() == NULL);
    assert(label(lv_screen_active(), "Now playing") != NULL);
    mem_after_exit = lv_mem_used_bytes();
    assert(mem_after_exit < mem_amb_vinyl - 50000U);

    /* Re-enter via cover tap and exit via Swipe Up. */
    tap_button_immediate(now_cover_image());
    advance(6);
    assert(find_visible_ambient_view() == amb_view && !lv_obj_is_visible(hdr));
    swipe_drag(240U, 190U, 240U, 90U);
    advance(6);
    assert(lv_obj_is_visible(hdr) && find_visible_ambient_view() == NULL);
    assert(label(lv_screen_active(), "Now playing") != NULL);

    /* 5. Select "Sleep: Amb" in Stats, return to Now playing while playing, advance 30,500 ms ->
     *    enters SCREEN_AMBIENT automatically with backlight ON and alpha == 255. */
    click("Library");
    advance(4);
    click_button_obj(find_header_button("Stats"));
    advance(4);
    click_button_obj(find_header_button("Sleep: 60s"));
    click_button_obj(find_header_button("Sleep: 30s"));
    click_button_obj(find_header_button("Sleep: Off"));
    assert(find_header_button("Sleep: Amb") != NULL);
    memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
    assert(persist_load(&loaded) &&
           loaded.screen_timeout_mode == (uint8_t)PERSIST_SCREEN_TIMEOUT_AMBIENT);
    click_button_obj(find_header_button("Back"));
    advance(4);
    click("Now");
    advance(4);
    assert(player.state == PLAYER_PLAYING && lv_obj_is_visible(hdr));

    /* Anchor activity and advance 30,500 ms untouched -> enters SCREEN_AMBIENT with backlight ON. */
    input.x = 2U;
    input.y = 2U;
    input.pressed = true;
    player_ui_step(50);
    input.pressed = false;
    advance(610); /* 30,500 ms */
    assert(display_backlight_enabled());
    assert(mock_layer0_alpha == 255U);
    assert(!lv_obj_is_visible(hdr));
    assert(find_visible_ambient_view() == amb_view);

    /* Staying in Ambient Desk Mode past another 35,000 ms keeps backlight ON. */
    advance(700);
    assert(display_backlight_enabled());
    assert(mock_layer0_alpha == 255U);
    assert(find_visible_ambient_view() == amb_view);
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

static void format_classification_and_persistence_check(const uint8_t *font, size_t font_bytes)
{
    static const char *const mixed_paths[8] = {
        "0:/Lossless/alpha.flac",
        "0:/Lossless/beta.flac",
        "0:/Lossless/monkey.ape",
        "0:/Mixed/live.m4a",
        "0:/Mixed/sound.wav",
        "0:/Mixed/tune.mp3",
        "0:/Mp3Only/pop1.mp3",
        "0:/Mp3Only/pop2.mp3"
    };
    static const char *const no_flac_paths[3] = {
        "0:/Mixed/live.m4a",
        "0:/Mixed/tune.mp3",
        "0:/Mp3Only/pop1.mp3"
    };
    lv_obj_t *up_btn;
    lv_obj_t *lib_view;
    lv_obj_t *list_obj;
    lv_obj_t *filter_btn;
    PlayerUiBrowseState browse;
    PersistState loaded;

    memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
    memset(mock_qspi, 0xFF, sizeof mock_qspi);
    bkpsram_write_calls = 0U;
    qspi_write_calls = 0U;
    memset(&player, 0, sizeof player);
    player.state = PLAYER_STOPPED;
    player.volume = 40U;
    player.generation = 1U;
    active_stub_paths = mixed_paths;
    stub_track_count = 8U;
    library.status = LIBRARY_READY;
    library.count = 8U;
    library.error = 0U;
    library.generation = 1U;
    selected_path[0] = '\0';
    metadata.picture_result = METADATA_NONE;
    metadata.lyrics_result = LYRICS_EMPTY;
    metadata_available = true;
    mock_backlight_on = true;

    assert(player_ui_init(font, font_bytes));
    advance(30);

    up_btn = lv_obj_get_parent(find_label(lv_screen_active(), "Up", true));
    lib_view = lv_obj_get_parent(up_btn);
    list_obj = find_scrollable_child(lib_view);
    filter_btn = find_child_button_exact(lib_view, "Fmt: All");
    assert(up_btn != NULL && lib_view != NULL && list_obj != NULL && filter_btn != NULL);

    /* 1. Formats tab overview: lossless-first order (FLAC first), absent AIFF omitted, filter_btn disabled (RF #5). */
    click_button_obj(find_header_button("Formats"));
    assert(label(lib_view, "Formats | 5 formats, 8 tracks") != NULL);
    assert(find_label(list_obj, "[Format] FLAC  (2)", true) != NULL);
    assert(find_label(list_obj, "[Format] APE  (1)", true) != NULL);
    assert(find_label(list_obj, "[Format] WAV  (1)", true) != NULL);
    assert(find_label(list_obj, "AIFF", true) == NULL);
    assert(lv_obj_has_state(filter_btn, LV_STATE_DISABLED));
    assert(find_child_button_exact(lib_view, "Fmt: All") == filter_btn);

    /* 2. Drill into FLAC -> only 2 FLAC tracks; Up returns to overview; re-tap Formats returns to overview. */
    click("[Format] FLAC  (2)");
    assert(label(lib_view, "Format: FLAC | 2 tracks") != NULL);
    assert(find_label(list_obj, "alpha.flac", true) != NULL);
    assert(find_label(list_obj, "beta.flac", true) != NULL);
    assert(find_label(list_obj, "live.m4a", true) == NULL);
    assert(lv_obj_has_state(filter_btn, LV_STATE_DISABLED));
    assert(find_child_button_exact(lib_view, "Fmt: FLAC") == filter_btn);
    assert(!lv_obj_has_state(up_btn, LV_STATE_DISABLED));

    click_button_obj(up_btn);
    assert(label(lib_view, "Formats | 5 formats, 8 tracks") != NULL);

    click("[Format] FLAC  (2)");
    assert(label(lib_view, "Format: FLAC | 2 tracks") != NULL);
    click_button_obj(find_header_button("Formats"));
    assert(label(lib_view, "Formats | 5 formats, 8 tracks") != NULL);

    /* 3. Clicking a FLAC track builds PERSIST_QUEUE_FORMAT queue (2 tracks) and persists it. */
    click("[Format] FLAC  (2)");
    click("alpha.flac");
    advance(4);
    assert(player.state == PLAYER_PLAYING && strcmp(selected_path, mixed_paths[0]) == 0);
    player_ui_get_browse_state(&browse);
    assert(browse.screen == PLAYER_UI_SCREEN_NOW);
    assert(browse.tab == PLAYER_UI_TAB_FORMATS);
    assert(browse.opened_format == AUDIO_FORMAT_FLAC);
    assert(browse.queue_kind == PERSIST_QUEUE_FORMAT);
    assert(browse.queue_filter == UI_FORMAT_FILTER_FLAC);
    assert(browse.queue_count == 2U);

    click(LV_SYMBOL_NEXT);
    advance(4);
    assert(strcmp(selected_path, mixed_paths[1]) == 0);
    assert(lv_obj_has_state(lv_obj_get_parent(label(lv_screen_active(), LV_SYMBOL_NEXT)), LV_STATE_DISABLED));
    assert(persist_load(&loaded));
    assert(loaded.queue_kind == (uint8_t)PERSIST_QUEUE_FORMAT);
    assert(loaded.queue_format_filter == (uint8_t)UI_FORMAT_FILTER_FLAC);

    /* 4. Review Focus #4 & Final Review #2: external rescan removing all FLAC tracks
     *    drops opened_format back to overview AND clears stale active_queue / selected indices. */
    click("Library");
    advance(12);
    active_stub_paths = no_flac_paths;
    stub_track_count = 3U;
    library.count = 3U;
    library.generation++;
    advance(4);
    assert(label(lib_view, "Formats | 2 formats, 3 tracks") != NULL);
    player_ui_get_browse_state(&browse);
    assert(browse.tab == PLAYER_UI_TAB_FORMATS && browse.opened_format == AUDIO_FORMAT_UNKNOWN);
    assert(browse.queue_kind == PERSIST_QUEUE_ALL &&
           browse.queue_filter == UI_FORMAT_FILTER_ALL &&
           browse.queue_count == 3U);

    /* Restore full 8-track mixed library. */
    active_stub_paths = mixed_paths;
    stub_track_count = 8U;
    library.count = 8U;
    library.generation++;
    advance(4);

    /* 5. Filter-aware Folders & Review Focus #3 (stay inside MP3-only folder under Fmt: FLAC). */
    click_button_obj(find_header_button("Folders"));
    assert(find_label(list_obj, "[Folder] Lossless  (3)", true) != NULL);
    assert(find_label(list_obj, "[Folder] Mp3Only  (2)", true) != NULL);
    click("[Folder] Mp3Only  (2)");
    assert(find_label(list_obj, "pop1.mp3", true) != NULL);

    /* Enable Fmt: FLAC while inside 0:/Mp3Only -> stays in 0:/Mp3Only with 0 tracks and Up enabled. */
    click_button_obj(filter_btn);
    assert(find_child_button_exact(lib_view, "Fmt: FLAC") == filter_btn);
    assert(label(lib_view, "0:/Mp3Only [FLAC] | 0 folders, 0 tracks") != NULL);
    assert(!lv_obj_has_state(up_btn, LV_STATE_DISABLED));
    assert(persist_load(&loaded) && loaded.format_filter == (uint8_t)UI_FORMAT_FILTER_FLAC);

    /* Up returns to 0: where ONLY Lossless (2) appears under FLAC filter. */
    click_button_obj(up_btn);
    assert(label(lib_view, "0: [FLAC] | 1 folders, 0 tracks") != NULL);
    assert(find_label(list_obj, "[Folder] Lossless  (2)", true) != NULL);
    assert(find_label(list_obj, "Mp3Only", true) == NULL);

    /* 6. Filter-aware Lists overview: Chill Mix tracks {2, 0} -> monkey.ape + alpha.flac.
     * Under Fmt: FLAC -> Chill Mix (1); under Fmt: M4A -> 0 lists! */
    click_button_obj(find_header_button("Lists"));
    assert(label(lib_view, "Playlists [FLAC] | 1 lists") != NULL);
    assert(find_label(list_obj, "[List] Chill Mix  (1)", true) != NULL);
    click_button_obj(filter_btn); /* FLAC -> M4A */
    assert(label(lib_view, "Playlists [M4A] | 0 lists") != NULL);

    /* 7. Cross-task UART UI bridge (Review Focus #5 & Final Review #1). */
    assert(!player_ui_request_action(PLAYER_UI_ACTION_NONE, 0U));
    assert(!player_ui_request_action((PlayerUiActionKind)99, 0U));
    assert(!player_ui_request_action(PLAYER_UI_ACTION_TAB, UI_LIST_BROWSER_TABS));
    assert(!player_ui_request_action(PLAYER_UI_ACTION_FORMAT, (uint32_t)AUDIO_FORMAT_COUNT));
    assert(!player_ui_request_action(PLAYER_UI_ACTION_FILTER, (uint32_t)UI_FORMAT_FILTER_COUNT));

    /* Back-to-back queued actions execute in FIFO order without dropping the first command. */
    assert(player_ui_request_action(PLAYER_UI_ACTION_FILTER, (uint32_t)UI_FORMAT_FILTER_ALL));
    assert(player_ui_request_action(PLAYER_UI_ACTION_FORMAT, (uint32_t)AUDIO_FORMAT_FLAC));
    advance(2);
    player_ui_get_browse_state(&browse);
    assert(browse.screen == PLAYER_UI_SCREEN_LIBRARY && browse.tab == PLAYER_UI_TAB_FORMATS);
    assert(browse.filter == UI_FORMAT_FILTER_ALL);
    assert(browse.opened_format == AUDIO_FORMAT_FLAC && browse.total_items == 2U);

    /* Out-of-bounds row play is safely ignored; back-to-back FORMAT + PLAY_ROW starts alpha.flac. */
    assert(player_ui_request_action(PLAYER_UI_ACTION_PLAY_ROW, 99U));
    advance(2);
    player_ui_get_browse_state(&browse);
    assert(browse.screen == PLAYER_UI_SCREEN_LIBRARY);

    assert(player_ui_request_action(PLAYER_UI_ACTION_TAB, (uint32_t)PLAYER_UI_TAB_PLAYLISTS));
    assert(player_ui_request_action(PLAYER_UI_ACTION_FORMAT, (uint32_t)AUDIO_FORMAT_FLAC));
    assert(player_ui_request_action(PLAYER_UI_ACTION_PLAY_ROW, 0U));
    advance(4);
    assert(player.state == PLAYER_PLAYING && strcmp(selected_path, mixed_paths[0]) == 0);
    assert(persist_load(&loaded) && loaded.queue_kind == (uint8_t)PERSIST_QUEUE_FORMAT &&
           loaded.queue_format_filter == (uint8_t)UI_FORMAT_FILTER_FLAC);

    /* Actions are rejected during LIBRARY_SCANNING so stale commands never fire after scan ends. */
    library.status = LIBRARY_SCANNING;
    library.generation++;
    advance(2);
    assert(!player_ui_request_action(PLAYER_UI_ACTION_PLAY_ROW, 0U));
    library.status = LIBRARY_READY;
    library.count = 8U;
    library.generation++;
    advance(2);

    /* 8. Cold boot persistence restore of PERSIST_QUEUE_FORMAT (FLAC) and dock filter,
     *    matching real hardware startup sequence: LIBRARY_IDLE -> LIBRARY_SCANNING -> LIBRARY_READY. */
    lv_deinit();
    memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
    memset(mock_qspi, 0xFF, sizeof mock_qspi);
    {
        PersistState seed;
        persist_defaults(&seed);
        seed.volume = 55U;
        seed.queue_kind = (uint8_t)PERSIST_QUEUE_FORMAT;
        seed.format_filter = (uint8_t)UI_FORMAT_FILTER_M4A;
        seed.queue_format_filter = (uint8_t)UI_FORMAT_FILTER_FLAC;
        seed.last_track_hash = playlist_path_hash(mixed_paths[1]);
        seed.last_position_ms = 12000U;
        seed.last_duration_ms = 240000U;
        strcpy_s(seed.last_title, sizeof seed.last_title, "beta.flac");
        assert(persist_save(&seed, true));
    }
    memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
    memset(&player, 0, sizeof player);
    player.state = PLAYER_STOPPED;
    player.volume = 40U;
    player.generation = 1U;
    selected_path[0] = '\0';
    library.status = LIBRARY_IDLE;
    library.count = 0U;
    library.generation = 0U;
    rescan_calls = 0U;
    assert(player_ui_init(font, font_bytes));
    /* Final Review #1 & #4: actions rejected during boot splash; idle library retries scan so boot never locks up. */
    assert(!player_ui_request_action(PLAYER_UI_ACTION_PLAY_ROW, 0U));
    advance(2);
    assert(rescan_calls > 0U);
    library.status = LIBRARY_SCANNING;
    library.generation = 1U;
    advance(2);
    library.status = LIBRARY_READY;
    library.count = 8U;
    advance(30);
    player_ui_get_browse_state(&browse);
    assert(browse.screen == PLAYER_UI_SCREEN_NOW);
    assert(browse.tab == PLAYER_UI_TAB_FORMATS);
    assert(browse.opened_format == AUDIO_FORMAT_FLAC);
    assert(browse.filter == UI_FORMAT_FILTER_M4A);
    assert(browse.queue_kind == PERSIST_QUEUE_FORMAT);
    assert(browse.queue_filter == UI_FORMAT_FILTER_FLAC);
    assert(browse.queue_count == 2U);

    /* 8b. Cold boot restore of filtered PERSIST_QUEUE_FOLDER (0:/Lossless + FLAC excludes monkey.ape). */
    lv_deinit();
    memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
    memset(mock_qspi, 0xFF, sizeof mock_qspi);
    {
        PersistState seed;
        persist_defaults(&seed);
        seed.volume = 55U;
        seed.queue_kind = (uint8_t)PERSIST_QUEUE_FOLDER;
        seed.queue_hash = playlist_path_hash("0:/Lossless");
        seed.format_filter = (uint8_t)UI_FORMAT_FILTER_FLAC;
        seed.queue_format_filter = (uint8_t)UI_FORMAT_FILTER_FLAC;
        seed.last_track_hash = playlist_path_hash(mixed_paths[0]);
        seed.last_position_ms = 4000U;
        seed.last_duration_ms = 180000U;
        strcpy_s(seed.last_title, sizeof seed.last_title, "alpha.flac");
        assert(persist_save(&seed, true));
    }
    memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
    memset(&player, 0, sizeof player);
    player.state = PLAYER_STOPPED;
    player.volume = 40U;
    player.generation = 1U;
    assert(player_ui_init(font, font_bytes));
    advance(30);
    player_ui_get_browse_state(&browse);
    assert(browse.tab == PLAYER_UI_TAB_FOLDERS);
    assert(browse.filter == UI_FORMAT_FILTER_FLAC);
    assert(browse.queue_kind == PERSIST_QUEUE_FOLDER);
    assert(browse.queue_filter == UI_FORMAT_FILTER_FLAC);
    assert(browse.queue_count == 2U);

    /* 9. Cold boot fallback when persisted FLAC track disappeared from SD (Review Focus #4). */
    lv_deinit();
    memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
    memset(mock_qspi, 0xFF, sizeof mock_qspi);
    {
        PersistState seed;
        persist_defaults(&seed);
        seed.queue_kind = (uint8_t)PERSIST_QUEUE_FORMAT;
        seed.queue_format_filter = (uint8_t)UI_FORMAT_FILTER_FLAC;
        seed.last_track_hash = playlist_path_hash(mixed_paths[1]);
        assert(persist_save(&seed, true));
    }
    memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
    active_stub_paths = no_flac_paths;
    stub_track_count = 3U;
    library.count = 3U;
    library.generation = 1U;
    memset(&player, 0, sizeof player);
    player.state = PLAYER_STOPPED;
    player.volume = 40U;
    player.generation = 1U;
    assert(player_ui_init(font, font_bytes));
    advance(30);
    player_ui_get_browse_state(&browse);
    assert(browse.tab == PLAYER_UI_TAB_ALL);
    assert(browse.opened_format == AUDIO_FORMAT_UNKNOWN);
    assert(browse.queue_kind == PERSIST_QUEUE_ALL);
    assert(browse.queue_filter == UI_FORMAT_FILTER_ALL);
    assert(browse.queue_count == 3U);

    /* Restore default stub paths. */
    active_stub_paths = paths;
    stub_track_count = 3U;
}

static void assert_only_flash_fonts_visible(lv_obj_t *obj)
{
    uint32_t i;
    if (obj == NULL || !lv_obj_is_visible(obj)) {
        return;
    }
    if (lv_obj_check_type(obj, &lv_label_class)) {
        const lv_font_t *f = lv_obj_get_style_text_font(obj, 0);
        assert(f == &lv_font_montserrat_12 ||
               f == &lv_font_montserrat_14 ||
               f == &lv_font_montserrat_16 ||
               f == &lv_font_montserrat_20 ||
               f == &lv_font_montserrat_24);
    }
    for (i = 0U; i < lv_obj_get_child_count(obj); ++i) {
        assert_only_flash_fonts_visible(lv_obj_get_child(obj, (int32_t)i));
    }
}

static lv_obj_t *find_visible_bar(lv_obj_t *obj)
{
    uint32_t i;
    if (obj == NULL || !lv_obj_is_visible(obj)) {
        return NULL;
    }
    if (lv_obj_check_type(obj, &lv_bar_class)) {
        return obj;
    }
    for (i = 0U; i < lv_obj_get_child_count(obj); ++i) {
        lv_obj_t *found = find_visible_bar(lv_obj_get_child(obj, (int32_t)i));
        if (found != NULL) {
            return found;
        }
    }
    return NULL;
}

static void task8_boot_vinyl_ota_lan_and_actions_check(const uint8_t *font, size_t font_bytes)
{
    lv_mem_monitor_t mon_boot;
    lv_mem_monitor_t mon_after;
    lv_obj_t *boot_img;
    lv_obj_t *ota_title;
    lv_obj_t *ota_bar;
    lv_obj_t *ota_card;
    lv_obj_t *ota_root;
    PlayerUiOtaState ota_state;
    PlayerUiNetSummary net;
    PlayerUiBrowseState browse;
    PlayerUiTrackSummary track;
    uint32_t qspi_r0;
    uint32_t qspi_w0;
    uint32_t qspi_e0;

    memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
    memset(mock_qspi, 0xFF, sizeof mock_qspi);
    bkpsram_write_calls = 0U;
    qspi_read_calls = 0U;
    qspi_write_calls = 0U;
    qspi_erase_calls = 0U;
    mock_ota_quiesced = false;
    ota_quiesce_enable_calls = 0U;
    ota_quiesce_disable_calls = 0U;
    mock_backlight_on = true;
    active_stub_paths = paths;
    stub_track_count = 3U;
    memset(&player, 0, sizeof player);
    player.state = PLAYER_STOPPED;
    player.volume = 40U;
    player.generation = 1U;
    library.status = LIBRARY_SCANNING;
    library.count = 3U;
    library.error = 0U;
    library.generation++;
    selected_path[0] = '\0';
    memset(&metadata, 0, sizeof metadata);
    metadata.picture_result = METADATA_NONE;
    metadata.lyrics_result = LYRICS_EMPTY;
    strcpy_s(metadata.title, sizeof metadata.title, "Track Zero");
    strcpy_s(metadata.artist, sizeof metadata.artist, "Artist Zero");
    strcpy_s(metadata.album, sizeof metadata.album, "Album Zero");
    metadata_available = true;

    /* 1. boot_vinyl_pixels lives in LV_MEM during boot and is freed before any PNG decode. */
    assert(player_ui_init(font, font_bytes));
    boot_img = boot_vinyl_image();
    assert(boot_img != NULL && lv_image_get_src(boot_img) != NULL);
    lv_mem_monitor(&mon_boot);
    advance(26);
    assert(label(lv_screen_active(), "DIGITAL AUDIO PLAYER") != NULL);
    library.status = LIBRARY_READY;
    advance(4);
    assert(label(lv_screen_active(), "DIGITAL AUDIO PLAYER") == NULL);
    assert(lv_image_get_src(boot_img) == NULL);
    lv_mem_monitor(&mon_after);
    assert(mon_after.free_size >= mon_boot.free_size + (88U * 88U * 3U));

    /* 2. Default LAN badge off on Library header, updates on player_ui_set_net_summary(). */
    assert(label(lv_screen_active(), "LAN off") != NULL);
    memset(&net, 0, sizeof net);
    net.link_up = true;
    net.speed_mbps = 100U;
    strcpy_s(net.ip, sizeof net.ip, "192.168.1.42");
    strcpy_s(net.state, sizeof net.state, "ready");
    player_ui_set_net_summary(&net);
    advance(1);
    assert(label(lv_screen_active(), "LAN 192.168.1.42") != NULL);
    {
        lv_obj_t *lan_lbl = label(lv_screen_active(), "LAN 192.168.1.42");
        lv_obj_t *lib_view = lan_lbl != NULL ? lv_obj_get_parent(lan_lbl) : NULL;
        lv_obj_t *lib_objs[5];
        lv_obj_t *lan_dot = NULL;
        uint32_t i;
        assert(lib_view != NULL);
        for (i = 0U; i < lv_obj_get_child_count(lib_view); ++i) {
            lv_obj_t *child = lv_obj_get_child(lib_view, (int32_t)i);
            if (lv_obj_check_type(child, &lv_obj_class) &&
                lv_obj_get_width(child) == 8 && lv_obj_get_height(child) == 8) {
                lan_dot = child;
                break;
            }
        }
        assert(lan_dot != NULL);
        lib_objs[0] = label(lib_view, "3 tracks");
        lib_objs[1] = lan_lbl;
        lib_objs[2] = lan_dot;
        lib_objs[3] = find_scrollable_child(lib_view);
        lib_objs[4] = find_az_rail_child(lib_view);
        assert_areas_inside_and_disjoint(lib_objs, 5U);
    }

    /* Verify LAN status & non-clipping worst-case IP/counters on stats_view via PLAYER_UI_ACTION_SCREEN. */
    assert(player_ui_request_action(PLAYER_UI_ACTION_SCREEN, (uint32_t)PLAYER_UI_SCREEN_STATS));
    advance(2);
    player_ui_get_browse_state(&browse);
    assert(browse.screen == PLAYER_UI_SCREEN_STATS);
    assert(label(lv_screen_active(), "192.168.1.42") != NULL);
    assert(label(lv_screen_active(), "100M") != NULL);
    {
        lv_obj_t *gfx_lbl;
        const char *gfx_txt;
        const lv_font_t *gfx_font;
        int32_t text_w;
        int32_t box_w;
        uint32_t saved_d2d = mock_display_diag.dma2d_ops;
        uint32_t saved_vs = mock_display_diag.vsync_waits;
        mock_display_diag.dma2d_ops = 123456U;
        mock_display_diag.vsync_waits = 654321U;
        strcpy_s(net.ip, sizeof net.ip, "192.168.100.200");
        player_ui_set_net_summary(&net);
        advance(1);
        gfx_lbl = label(lv_screen_active(), "192.168.100.200");
        assert(gfx_lbl != NULL);
        gfx_txt = lv_label_get_text(gfx_lbl);
        {
            char expected_tail[80];
            (void)snprintf(expected_tail, sizeof expected_tail,
                           "ms D2D:%lu VS:%lu | LAN 192.168.100.200 100M",
                           (unsigned long)mock_display_diag.dma2d_ops,
                           (unsigned long)mock_display_diag.vsync_waits);
            assert(strstr(gfx_txt, expected_tail) != NULL);
        }
        gfx_font = lv_obj_get_style_text_font(gfx_lbl, 0);
        text_w = lv_text_get_width(gfx_txt, (uint32_t)strlen(gfx_txt), gfx_font, 0);
        box_w = lv_obj_get_content_width(gfx_lbl);
        assert(text_w <= box_w);
        mock_display_diag.dma2d_ops = saved_d2d;
        mock_display_diag.vsync_waits = saved_vs;
    }

    /* DHCP pending (link up, empty ip) and link down states. */
    net.ip[0] = '\0';
    strcpy_s(net.state, sizeof net.state, "dhcp");
    player_ui_set_net_summary(&net);
    advance(1);
    assert(label(lv_screen_active(), "LAN dhcp") != NULL);
    assert(player_ui_request_action(PLAYER_UI_ACTION_SCREEN, (uint32_t)PLAYER_UI_SCREEN_LIBRARY));
    advance(2);
    assert(label(lv_screen_active(), "LAN dhcp") != NULL);

    net.link_up = false;
    net.speed_mbps = 0U;
    net.ip[0] = '\0';
    strcpy_s(net.state, sizeof net.state, "down");
    player_ui_set_net_summary(&net);
    advance(1);
    assert(label(lv_screen_active(), "LAN off") != NULL);

    /* 3. Remote actions: PLAY_ROW, NEXT, PREV, PLAY_MODE, TOGGLE_FAV, SCREEN & snapshots. */
    assert(!player_ui_request_action(PLAYER_UI_ACTION_PLAY_MODE, 4U));
    assert(!player_ui_request_action(PLAYER_UI_ACTION_SCREEN, (uint32_t)PLAYER_UI_SCREEN_OTA));
    assert(!player_ui_request_action(PLAYER_UI_ACTION_SCREEN, (uint32_t)PLAYER_UI_SCREEN_USB));
    assert(!player_ui_request_action(PLAYER_UI_ACTION_SCREEN, (uint32_t)PLAYER_UI_SCREEN_BOOT));
    assert(!player_ui_request_action(PLAYER_UI_ACTION_SCREEN, 99U));

    assert(player_ui_request_action(PLAYER_UI_ACTION_PLAY_ROW, 0U));
    advance(4);
    assert(player.state == PLAYER_PLAYING && strcmp(selected_path, paths[0]) == 0);
    player_ui_get_track_summary(&track);
    assert(track.track_index == 0 && track.play_mode == 0U && !track.is_favorite);
    assert(strcmp(track.title, "Track Zero") == 0);
    assert(strcmp(track.artist, "Artist Zero") == 0);
    assert(strcmp(track.album, "Album Zero") == 0);
    assert(!player_ui_is_track_favorite(playlist_path_hash(paths[0])));

    assert(player_ui_request_action(PLAYER_UI_ACTION_NEXT, 0U));
    advance(4);
    assert(strcmp(selected_path, paths[1]) == 0);
    player_ui_get_track_summary(&track);
    assert(track.track_index == 1);

    assert(player_ui_request_action(PLAYER_UI_ACTION_PREV, 0U));
    advance(4);
    assert(strcmp(selected_path, paths[0]) == 0);

    assert(player_ui_request_action(PLAYER_UI_ACTION_PLAY_MODE, 3U));
    advance(2);
    player_ui_get_track_summary(&track);
    assert(track.play_mode == 3U);

    assert(player_ui_request_action(PLAYER_UI_ACTION_TOGGLE_FAV, UINT32_MAX));
    advance(2);
    assert(player_ui_is_track_favorite(playlist_path_hash(paths[0])));
    player_ui_get_track_summary(&track);
    assert(track.is_favorite);

    assert(player_ui_request_action(PLAYER_UI_ACTION_TOGGLE_FAV, 2U));
    advance(2);
    assert(player_ui_is_track_favorite(playlist_path_hash(paths[2])));
    assert(strcmp(selected_path, paths[0]) == 0);

    assert(player_ui_request_action(PLAYER_UI_ACTION_TOGGLE_FAV, 99U));
    advance(2);

    assert(player_ui_request_action(PLAYER_UI_ACTION_SCREEN, (uint32_t)PLAYER_UI_SCREEN_AMBIENT));
    advance(2);
    player_ui_get_browse_state(&browse);
    assert(browse.screen == PLAYER_UI_SCREEN_AMBIENT);
    assert(player_ui_request_action(PLAYER_UI_ACTION_SCREEN, (uint32_t)PLAYER_UI_SCREEN_NOW));
    advance(2);
    player_ui_get_browse_state(&browse);
    assert(browse.screen == PLAYER_UI_SCREEN_NOW);

    /* 4. OTA view: UI task wakes LCD, Flash Montserrat fonts only, solid fill, QSPI quiesce & zero QSPI I/O. */
    {
        PlayerUiDiagnostics ui_diag_before;
        PlayerUiDiagnostics ui_diag_after;
        player_ui_get_diagnostics(&ui_diag_before);
        display_set_backlight(false);
        assert(!display_backlight_enabled());
        memset(&ota_state, 0, sizeof ota_state);
        ota_state.active = true;
        ota_state.percent = 42U;
        ota_state.received_bytes = 42000U;
        ota_state.total_bytes = 100000U;
        strcpy_s(ota_state.status, sizeof ota_state.status, "Receiving firmware");
        player_ui_set_ota_state(&ota_state);
        /* Cross-task setter must not touch display hardware directly; player_ui_step() owns wake. */
        assert(!display_backlight_enabled());
        assert(!player_ui_is_ota_quiesced());

        qspi_r0 = qspi_read_calls;
        qspi_w0 = qspi_write_calls;
        qspi_e0 = qspi_erase_calls;
        player_ui_step(5U); /* < LV_DEF_REFR_PERIOD: must still render ota_view before quiescing. */
        assert(display_backlight_enabled());
        assert(player_ui_is_ota_quiesced());
        assert(mock_ota_quiesced);
        assert(ota_quiesce_enable_calls == 1U);
        player_ui_get_browse_state(&browse);
        assert(browse.screen == PLAYER_UI_SCREEN_OTA);
        assert(!player_ui_request_action(PLAYER_UI_ACTION_PLAY_MODE, 0U));

        ota_title = label(lv_screen_active(), "LAN Firmware Update");
        assert(ota_title != NULL);
        assert(lv_obj_get_style_text_font(ota_title, 0) == &lv_font_montserrat_20);
        assert(label(lv_screen_active(), "Receiving firmware") != NULL);
        assert(label(lv_screen_active(), "42%") != NULL);
        ota_bar = find_visible_bar(lv_screen_active());
        assert(ota_bar != NULL && lv_bar_get_value(ota_bar) == 42);
        ota_card = lv_obj_get_parent(ota_title);
        ota_root = lv_obj_get_parent(ota_card);
        assert(lv_obj_get_style_bg_grad_dir(ota_root, 0) == LV_GRAD_DIR_NONE);
        assert(lv_obj_get_style_bg_grad_dir(ota_card, 0) == LV_GRAD_DIR_NONE);
        assert_only_flash_fonts_visible(lv_screen_active());

        /* Update progress while staying quiesced and verify zero QSPI access over >5s. */
        ota_state.percent = 84U;
        ota_state.received_bytes = 84000U;
        strcpy_s(ota_state.status, sizeof ota_state.status, "Verifying...");
        player_ui_set_ota_state(&ota_state);
        advance(10);
        assert(player_ui_is_ota_quiesced() && ota_quiesce_enable_calls == 1U);
        assert(lv_bar_get_value(ota_bar) == 84);
        assert(label(lv_screen_active(), "Verifying...") != NULL);
        assert(label(lv_screen_active(), "84%") != NULL);
        assert(qspi_read_calls == qspi_r0 && qspi_write_calls == qspi_w0 && qspi_erase_calls == qspi_e0);
        player_ui_get_diagnostics(&ui_diag_after);
        assert(ui_diag_after.missing_glyphs == ui_diag_before.missing_glyphs);

        /* Clearing active=false restores QSPI XIP before leaving ota_view back to Now playing. */
        memset(&ota_state, 0, sizeof ota_state);
        ota_state.active = false;
        player_ui_set_ota_state(&ota_state);
        player_ui_step(50U);
        assert(!player_ui_is_ota_quiesced());
        assert(!mock_ota_quiesced);
        assert(ota_quiesce_disable_calls == 1U);
        player_ui_get_browse_state(&browse);
        assert(browse.screen == PLAYER_UI_SCREEN_NOW);
        assert(label(lv_screen_active(), "LAN Firmware Update") == NULL);

        /* 4b. Active touch held on "Library" button when OTA enters must be cancelled cleanly. */
        {
            lv_obj_t *lib_btn = find_header_button("Library");
            lv_area_t lib_area;
            assert(lib_btn != NULL);
            lv_obj_get_coords(lib_btn, &lib_area);
            player_ui_get_diagnostics(&ui_diag_before);
            input.x = (uint16_t)((lib_area.x1 + lib_area.x2) / 2);
            input.y = (uint16_t)((lib_area.y1 + lib_area.y2) / 2);
            input.pressed = true;
            advance(2);
            assert(lv_obj_has_state(lib_btn, LV_STATE_PRESSED));

            qspi_r0 = qspi_read_calls;
            qspi_w0 = qspi_write_calls;
            qspi_e0 = qspi_erase_calls;
            ota_state.active = true;
            ota_state.percent = 50U;
            strcpy_s(ota_state.status, sizeof ota_state.status, "Pressed OTA");
            player_ui_set_ota_state(&ota_state);
            player_ui_step(16U);
            input.pressed = false;
            advance(4);
            assert(player_ui_is_ota_quiesced());
            player_ui_get_browse_state(&browse);
            assert(browse.screen == PLAYER_UI_SCREEN_OTA);
            assert(label(lv_screen_active(), "LAN Firmware Update") != NULL);
            assert(qspi_read_calls == qspi_r0 && qspi_write_calls == qspi_w0 && qspi_erase_calls == qspi_e0);
            player_ui_get_diagnostics(&ui_diag_after);
            assert(ui_diag_after.missing_glyphs == ui_diag_before.missing_glyphs);

            ota_state.active = false;
            player_ui_set_ota_state(&ota_state);
            player_ui_step(50U);
            assert(!player_ui_is_ota_quiesced());
            player_ui_get_browse_state(&browse);
            assert(browse.screen == PLAYER_UI_SCREEN_NOW);
            assert(!lv_obj_has_state(lib_btn, LV_STATE_PRESSED));
            click("Library");
            player_ui_get_browse_state(&browse);
            assert(browse.screen == PLAYER_UI_SCREEN_LIBRARY);
        }
    }

    /* 5. OTA triggered while boot_view is still active hides boot_view and frees boot_vinyl_pixels. */
    lv_deinit();
    mock_ota_quiesced = false;
    ota_quiesce_enable_calls = 0U;
    ota_quiesce_disable_calls = 0U;
    library.status = LIBRARY_SCANNING;
    library.generation++;
    assert(player_ui_init(font, font_bytes));
    boot_img = boot_vinyl_image();
    assert(boot_img != NULL && lv_image_get_src(boot_img) != NULL);
    lv_mem_monitor(&mon_boot);
    memset(&ota_state, 0, sizeof ota_state);
    ota_state.active = true;
    ota_state.percent = 10U;
    strcpy_s(ota_state.status, sizeof ota_state.status, "Boot OTA");
    player_ui_set_ota_state(&ota_state);
    player_ui_step(16U);
    assert(player_ui_is_ota_quiesced());
    assert(label(lv_screen_active(), "DIGITAL AUDIO PLAYER") == NULL);
    assert(label(lv_screen_active(), "Boot OTA") != NULL);
    assert(lv_image_get_src(boot_img) == NULL);
    lv_mem_monitor(&mon_after);
    assert(mon_after.free_size >= mon_boot.free_size + (88U * 88U * 3U) - 64U);
    ota_state.active = false;
    player_ui_set_ota_state(&ota_state);
    player_ui_step(16U);
    assert(!player_ui_is_ota_quiesced());
}

static void task7_ambient_clock_and_alarm_check(const uint8_t *font, size_t font_bytes)
{
    PlayerUiClockSummary clk;
    PlayerUiAlarmSnapshot snap;
    PlayerUiBrowseState browse;
    PlayerUiNetSummary net;
    PlayerUiOtaState ota_state;
    AlarmConfig cfg;
    PersistState loaded;
    lv_obj_t *amb_view;
    lv_obj_t *amb_cover;
    lv_obj_t *amb_lyric;
    lv_obj_t *corner_lbl;
    lv_obj_t *date_lbl;
    lv_obj_t *alarm_pill;
    lv_obj_t *hint_lbl;
    lv_obj_t *standby_group;
    lv_obj_t *banner_title;
    lv_obj_t *snooze_lbl;
    lv_obj_t *dismiss_lbl;
    uint32_t i;
    uint32_t lit_segments = 0U;
    uint32_t total_segments = 0U;
    uint32_t vol_before;
    uint32_t qspi_r0;
    uint32_t qspi_w0;
    uint32_t qspi_e0;

    memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
    memset(mock_qspi, 0xFF, sizeof mock_qspi);
    bkpsram_write_calls = 0U;
    qspi_read_calls = 0U;
    qspi_write_calls = 0U;
    qspi_erase_calls = 0U;
    mock_ota_quiesced = false;
    ota_quiesce_enable_calls = 0U;
    ota_quiesce_disable_calls = 0U;
    mock_backlight_on = true;
    active_stub_paths = paths;
    stub_track_count = 3U;
    memset(&player, 0, sizeof player);
    player.state = PLAYER_STOPPED;
    player.volume = 38U;
    player.muted = true;
    player.output_route = AUDIO_ROUTE_HEADPHONE;
    player.duration_ms = 180000U;
    player.sample_rate = 44100U;
    player.seekable = true;
    player.generation = 1U;
    library.status = LIBRARY_READY;
    library.count = 3U;
    library.error = 0U;
    library.generation++;
    selected_path[0] = '\0';
    memset(&metadata, 0, sizeof metadata);
    metadata.picture_result = METADATA_NONE;
    metadata.lyrics_result = LYRICS_OK;
    metadata.lyrics.count = 1U;
    metadata.lyrics.lines[0].milliseconds = 0U;
    metadata.lyrics.lines[0].offset = 0U;
    strcpy_s(metadata.lyrics.text, sizeof metadata.lyrics.text, "Alarm lyric line");
    metadata_available = true;
    route_calls = 0U;
    mute_calls = 0U;
    volume_request_calls = 0U;
    last_play_start_ms = UINT32_MAX;

    assert(player_ui_init(font, font_bytes));
    advance(30);

    /* Configure valid clock: 2026-12-22 Tue 20:15:00 local (UTC+8). */
    memset(&clk, 0, sizeof clk);
    clk.valid = true;
    clk.utc_epoch = 1797941700U;
    clk.year = 2026U;
    clk.month = 12U;
    clk.day = 22U;
    clk.hour = 20U;
    clk.minute = 15U;
    clk.second = 0U;
    clk.weekday = 2U; /* Tue */
    clk.tz_offset_min = 480;
    strcpy_s(clk.sntp_state, sizeof clk.sntp_state, "synced");
    player_ui_set_clock_summary(&clk);

    memset(&net, 0, sizeof net);
    net.link_up = true;
    net.speed_mbps = 100U;
    strcpy_s(net.ip, sizeof net.ip, "192.168.1.50");
    strcpy_s(net.state, sizeof net.state, "ready");
    player_ui_set_net_summary(&net);

    /* 1. Entering SCREEN_AMBIENT while PLAYING with valid clock shows corner clock ("20:15"),
     *    keeps vinyl & lyrics visible, and keeps standby 7-segment clock group hidden. */
    assert(player_ui_request_action(PLAYER_UI_ACTION_PLAY_ROW, 1U));
    advance(4);
    assert(player.state == PLAYER_PLAYING);
    assert(player_ui_request_action(PLAYER_UI_ACTION_SCREEN, (uint32_t)PLAYER_UI_SCREEN_AMBIENT));
    advance(4);
    amb_view = find_visible_ambient_view();
    assert(amb_view != NULL);
    amb_cover = find_ambient_cover_img(amb_view);
    amb_lyric = label(amb_view, "Alarm lyric line");
    corner_lbl = label(amb_view, "20:15");
    assert(amb_cover != NULL && lv_obj_is_visible(amb_cover));
    assert(amb_lyric != NULL && lv_obj_is_visible(amb_lyric));
    assert(corner_lbl != NULL && lv_obj_is_visible(corner_lbl));
    assert(label(amb_view, "2026-12-22  Tue") == NULL);
    assert(label(amb_view, "Tap to open library") == NULL);

    /* 2. Entering SCREEN_AMBIENT while STOPPED with valid clock hides vinyl/lyrics/corner clock
     *    and reveals the 7-segment bedside clock (28 rounded capsule segments + 2 colon dots),
     *    date/weekday ("2026-12-22  Tue"), alarm pill, LAN hint, and bottom tap hint. */
    player.state = PLAYER_STOPPED;
    advance(2);
    assert(!lv_obj_is_visible(amb_cover));
    assert(!lv_obj_is_visible(amb_lyric));
    assert(!lv_obj_is_visible(corner_lbl));
    date_lbl = label(amb_view, "2026-12-22  Tue");
    alarm_pill = label(amb_view, "Alarm Off");
    hint_lbl = label(amb_view, "Tap to open library");
    assert(date_lbl != NULL && lv_obj_is_visible(date_lbl));
    assert(alarm_pill != NULL && lv_obj_is_visible(alarm_pill));
    assert(hint_lbl != NULL && lv_obj_is_visible(hint_lbl));
    assert(label(amb_view, "192.168.1.50") != NULL);
    standby_group = lv_obj_get_parent(date_lbl);
    assert(standby_group != NULL && standby_group != amb_view);
    for (i = 0U; i < lv_obj_get_child_count(standby_group); ++i) {
        lv_obj_t *child = lv_obj_get_child(standby_group, (int32_t)i);
        if (lv_obj_check_type(child, &lv_obj_class) &&
            lv_obj_get_style_radius(child, 0) > 0 &&
            !(lv_obj_get_width(child) == 12 && lv_obj_get_height(child) == 12)) {
            total_segments++;
            if (lv_obj_get_style_bg_opa(child, 0) == LV_OPA_COVER) {
                lit_segments++;
            }
        }
    }
    /* Digits "2015": '2'(5) + '0'(6) + '1'(2) + '5'(5) = 18 lit segments out of 28. */
    assert(total_segments == 28U);
    assert(lit_segments == 18U);

    /* Single tap on standby bedside clock exits cleanly back to SCREEN_LIBRARY. */
    input.x = 240U;
    input.y = 120U;
    input.pressed = true;
    player_ui_step(50);
    input.pressed = false;
    advance(4);
    player_ui_get_browse_state(&browse);
    assert(browse.screen == PLAYER_UI_SCREEN_LIBRARY);

    /* 3. In PERSIST_SCREEN_TIMEOUT_AMBIENT, 30 s idle while STOPPED with valid clock
     *    transitions automatically to SCREEN_AMBIENT. */
    click_button_obj(find_header_button("Stats"));
    advance(2);
    /* Cycle Sleep: 60s -> 30s -> Off -> Amb. */
    click("Sleep:");
    click("Sleep:");
    click("Sleep:");
    assert(find_label(lv_screen_active(), "Sleep: Amb", true) != NULL);
    click("Back");
    advance(2);
    player_ui_get_browse_state(&browse);
    assert(browse.screen == PLAYER_UI_SCREEN_LIBRARY);
    for (i = 0U; i < 620U; ++i) {
        player_ui_step(50U);
    }
    player_ui_get_browse_state(&browse);
    assert(browse.screen == PLAYER_UI_SCREEN_AMBIENT);
    assert(display_backlight_enabled());
    assert(label(lv_screen_active(), "2026-12-22  Tue") != NULL);

    /* 4. Set alarm via player_ui_set_alarm_config() -> persists to PersistState, triggers at
     *    matching minute, wakes backlight, unmutes while preserving output_route, cancels active
     *    sleep_timer, resolves fallback track (favorites -> last_track -> track 0) without
     *    mutating persisted queue_kind, ramps volume 10 -> 70 over 15 s without overwriting
     *    persist_state.volume, displays Alarm Banner, loops on EOF, snoozes (+300 s resume/play
     *    + re-fade), and dismisses (stop + restore pre-alarm volume/mute). */
    /* Switch to Folders queue on track 1 first so we verify queue_kind stays untouched. */
    assert(player_ui_request_action(PLAYER_UI_ACTION_SCREEN, (uint32_t)PLAYER_UI_SCREEN_LIBRARY));
    advance(2);
    click_button_obj(find_header_button("Folders"));
    click("[Folder] Album");
    click("another.mp3");
    advance(4);
    player_ui_get_browse_state(&browse);
    assert(browse.queue_kind == PERSIST_QUEUE_FOLDER);
    /* Favorite track 2 (z.mp3) so ALARM_SOURCE_FAVORITES picks track 2 over track 1/0. */
    assert(player_ui_request_action(PLAYER_UI_ACTION_TOGGLE_FAV, 2U));
    advance(2);
    /* Stop playback, set muted=true, route=HEADPHONE, volume=38, backlight OFF, sleep timer ON. */
    click(LV_SYMBOL_STOP);
    advance(2);
    player.muted = true;
    player.output_route = AUDIO_ROUTE_HEADPHONE;
    player.volume = 38U;
    player_ui_request_action(PLAYER_UI_ACTION_SCREEN, (uint32_t)PLAYER_UI_SCREEN_NOW);
    advance(2);
    click_button_obj(find_header_button("Audio"));
    click("Timer:");
    advance(2);
    assert(find_label(lv_screen_active(), "Timer: 15", true) != NULL ||
           find_label(lv_screen_active(), "15m", true) != NULL);
    /* Also verify time prefs persistence. */
    assert(player_ui_set_time_prefs(true, 540, true, 0xC0A80101U));
    memset(&cfg, 0, sizeof cfg);
    cfg.enabled = true;
    cfg.hour = 7U;
    cfg.minute = 30U;
    cfg.repeat = (uint8_t)ALARM_REPEAT_DAILY;
    cfg.source = (uint8_t)ALARM_SOURCE_FAVORITES;
    cfg.volume = 70U;
    cfg.track_index = 0U;
    assert(player_ui_set_alarm_config(&cfg));
    advance(2);

    player_ui_get_alarm_snapshot(&snap);
    assert(snap.enabled && snap.hour == 7U && snap.minute == 30U && snap.volume == 70U);
    assert(snap.tz_offset_min == 540 && snap.ntp_server_ip == 0xC0A80101U);
    assert(snap.state == (uint8_t)ALARM_STATE_IDLE);
    memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
    assert(persist_load(&loaded));
    assert(loaded.alarm_enabled == 1U && loaded.alarm_hour == 7U && loaded.alarm_minute == 30U);
    assert(loaded.alarm_volume == 70U && loaded.tz_offset_min == 540);
    assert(loaded.ntp_server_ip == 0xC0A80101U);
    assert(loaded.queue_kind == (uint8_t)PERSIST_QUEUE_FOLDER);
    vol_before = loaded.volume;

    display_set_backlight(false);
    route_calls = 0U;
    mute_calls = 0U;
    clk.year = 2026U;
    clk.month = 12U;
    clk.day = 23U;
    clk.hour = 7U;
    clk.minute = 30U;
    clk.second = 0U;
    clk.weekday = 3U; /* Wed */
    clk.utc_epoch = 1797982200U;
    player_ui_set_clock_summary(&clk);
    player_ui_step(50U);

    assert(display_backlight_enabled());
    assert(!player.muted);
    assert(route_calls == 0U && player.output_route == AUDIO_ROUTE_HEADPHONE);
    assert(player.state == PLAYER_PLAYING);
    assert(strcmp(selected_path, paths[2]) == 0);
    assert(last_play_start_ms == 0U);
    assert(player.volume == ALARM_FADE_START_VOL);
    /* Sleep timer must be cancelled on alarm trigger. */
    assert(find_label(lv_screen_active(), "Timer: Off", true) != NULL);
    click_button_obj(find_header_button("Audio"));
    advance(2);
    /* Persisted queue_kind and volume must NOT be mutated by alarm playback. */
    player_ui_get_browse_state(&browse);
    assert(browse.queue_kind == PERSIST_QUEUE_FOLDER);
    memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
    assert(persist_load(&loaded));
    assert(loaded.volume == vol_before);
    assert(loaded.queue_kind == (uint8_t)PERSIST_QUEUE_FOLDER);

    /* Alarm Banner visible with ALARM 07:30 + Snooze + Dismiss. */
    banner_title = label(lv_screen_active(), "ALARM 07:30");
    snooze_lbl = find_label(lv_screen_active(), "Snooze", true);
    dismiss_lbl = find_label(lv_screen_active(), "Dismiss", true);
    assert(banner_title != NULL && lv_obj_is_visible(banner_title));
    assert(snooze_lbl != NULL && lv_obj_is_visible(snooze_lbl));
    assert(dismiss_lbl != NULL && lv_obj_is_visible(dismiss_lbl));

    /* Fade ramps from 10 -> 70 over 15 s without overwriting persist_state.volume. */
    for (i = 0U; i < 300U; ++i) {
        player_ui_step(50U);
    }
    assert(player.volume == 70U);
    memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
    assert(persist_load(&loaded));
    assert(loaded.volume == vol_before);

    /* EOF while RINGING loops the alarm track from 0 ms (ignoring play_mode). */
    {
        uint32_t gen_before = player.generation;
        player.state = PLAYER_STOPPED;
        player.completed = true;
        advance(2);
        assert(player.state == PLAYER_PLAYING);
        assert(player.generation == gen_before + 1U);
        assert(strcmp(selected_path, paths[2]) == 0);
        assert(last_play_start_ms == 0U);
    }

    /* Snooze via PLAYER_UI_ACTION_ALARM_SNOOZE pauses playback and hides banner. */
    assert(player_ui_request_action(PLAYER_UI_ACTION_ALARM_SNOOZE, 0U));
    advance(2);
    assert(player.state == PLAYER_PAUSED);
    player_ui_get_alarm_snapshot(&snap);
    assert(snap.state == (uint8_t)ALARM_STATE_SNOOZED);
    assert(label(lv_screen_active(), "ALARM 07:30") == NULL);

    /* +300 s resumes playback, re-shows banner, and starts fresh fade from 10 -> 70. */
    clk.minute = 35U;
    clk.utc_epoch += ALARM_SNOOZE_S;
    player_ui_set_clock_summary(&clk);
    player_ui_step(50U);
    assert(player.state == PLAYER_PLAYING);
    assert(player.volume == ALARM_FADE_START_VOL);
    assert(label(lv_screen_active(), "ALARM 07:30") != NULL);
    player_ui_get_alarm_snapshot(&snap);
    assert(snap.state == (uint8_t)ALARM_STATE_RINGING);

    /* Dismiss via PLAYER_UI_ACTION_ALARM_DISMISS stops playback and restores volume/mute (38, muted=true). */
    assert(player_ui_request_action(PLAYER_UI_ACTION_ALARM_DISMISS, 0U));
    advance(2);
    assert(player.state == PLAYER_STOPPED);
    assert(player.volume == 38U);
    assert(player.muted);
    assert(label(lv_screen_active(), "ALARM 07:30") == NULL);
    player_ui_get_alarm_snapshot(&snap);
    assert(snap.state == (uint8_t)ALARM_STATE_IDLE);

    /* 4b. Disabling alarm while RINGING via player_ui_set_alarm_config() dismisses & restores audio. */
    cfg.minute = 36U;
    cfg.repeat = (uint8_t)ALARM_REPEAT_ONCE;
    assert(player_ui_set_alarm_config(&cfg));
    advance(2);
    clk.minute = 36U;
    clk.utc_epoch += 60U;
    player_ui_set_clock_summary(&clk);
    player_ui_step(50U);
    assert(player.state == PLAYER_PLAYING && !player.muted);
    /* ALARM_REPEAT_ONCE auto-disables and persists alarm_enabled == 0. */
    player_ui_get_alarm_snapshot(&snap);
    assert(!snap.enabled && snap.state == (uint8_t)ALARM_STATE_RINGING);
    assert(label(lv_screen_active(), "ALARM 07:36") != NULL);
    memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
    assert(persist_load(&loaded));
    assert(loaded.alarm_enabled == 0U);
    cfg.enabled = false;
    assert(player_ui_set_alarm_config(&cfg));
    advance(2);
    assert(player.state == PLAYER_STOPPED && player.volume == 38U && player.muted);
    assert(label(lv_screen_active(), "ALARM 07:36") == NULL);

    /* 5. [Review Focus #5] Active OTA (ota_view) and USB MSC suppress alarm trigger and hide banner. */
    cfg.enabled = true;
    cfg.minute = 40U;
    cfg.repeat = (uint8_t)ALARM_REPEAT_DAILY;
    assert(player_ui_set_alarm_config(&cfg));
    advance(2);
    memset(&ota_state, 0, sizeof ota_state);
    ota_state.active = true;
    ota_state.percent = 25U;
    strcpy_s(ota_state.status, sizeof ota_state.status, "OTA active");
    player_ui_set_ota_state(&ota_state);
    player_ui_step(50U);
    assert(player_ui_is_ota_quiesced());
    qspi_r0 = qspi_read_calls;
    qspi_w0 = qspi_write_calls;
    qspi_e0 = qspi_erase_calls;
    clk.minute = 40U;
    clk.utc_epoch += 240U;
    player_ui_set_clock_summary(&clk);
    player_ui_step(50U);
    assert(player.state == PLAYER_STOPPED);
    assert(label(lv_screen_active(), "ALARM 07:40") == NULL);
    player_ui_get_alarm_snapshot(&snap);
    assert(snap.state == (uint8_t)ALARM_STATE_IDLE);
    assert(qspi_read_calls == qspi_r0 && qspi_write_calls == qspi_w0 && qspi_erase_calls == qspi_e0);

    /* Exit OTA, trigger alarm on minute 41, then enter OTA -> stops & hides banner cleanly. */
    ota_state.active = false;
    player_ui_set_ota_state(&ota_state);
    player_ui_step(50U);
    assert(!player_ui_is_ota_quiesced());
    cfg.minute = 41U;
    assert(player_ui_set_alarm_config(&cfg));
    advance(2);
    clk.minute = 41U;
    clk.utc_epoch += 60U;
    player_ui_set_clock_summary(&clk);
    player_ui_step(50U);
    assert(player.state == PLAYER_PLAYING);
    assert(label(lv_screen_active(), "ALARM 07:41") != NULL);
    ota_state.active = true;
    player_ui_set_ota_state(&ota_state);
    player_ui_step(50U);
    assert(player.state == PLAYER_STOPPED && player.volume == 38U && player.muted);
    assert(label(lv_screen_active(), "ALARM 07:41") == NULL);
    ota_state.active = false;
    player_ui_set_ota_state(&ota_state);
    player_ui_step(50U);

    /* USB MSC active suppresses alarm trigger and hides banner cleanly. */
    cfg.minute = 42U;
    assert(player_ui_set_alarm_config(&cfg));
    advance(2);
    player.usb_msc.active = true;
    clk.minute = 42U;
    clk.utc_epoch += 60U;
    player_ui_set_clock_summary(&clk);
    player_ui_step(50U);
    assert(player.state == PLAYER_STOPPED);
    assert(label(lv_screen_active(), "ALARM 07:42") == NULL);
    player_ui_get_alarm_snapshot(&snap);
    assert(snap.state == (uint8_t)ALARM_STATE_IDLE);
    player.usb_msc.active = false;

    /* 6. USB MSC entering WHILE ringing stops playback, restores audio, and hides banner. */
    cfg.minute = 43U;
    assert(player_ui_set_alarm_config(&cfg));
    advance(2);
    clk.minute = 43U;
    clk.utc_epoch += 60U;
    player_ui_set_clock_summary(&clk);
    player_ui_step(50U);
    assert(player.state == PLAYER_PLAYING && !player.muted);
    assert(label(lv_screen_active(), "ALARM 07:43") != NULL);
    player.usb_msc.active = true;
    player_ui_step(50U);
    assert(player.state == PLAYER_STOPPED && player.volume == 38U && player.muted);
    assert(label(lv_screen_active(), "ALARM 07:43") == NULL);
    player_ui_get_alarm_snapshot(&snap);
    assert(snap.state == (uint8_t)ALARM_STATE_IDLE);
    player.usb_msc.active = false;
    advance(2);

    /* 7. Direct touch clicks on alarm_snooze_btn / alarm_dismiss_btn, and 30-min auto-stop. */
    cfg.minute = 44U;
    assert(player_ui_set_alarm_config(&cfg));
    advance(2);
    clk.minute = 44U;
    clk.utc_epoch += 60U;
    player_ui_set_clock_summary(&clk);
    player_ui_step(50U);
    assert(player.state == PLAYER_PLAYING);
    click("Snooze");
    assert(player.state == PLAYER_PAUSED);
    player_ui_get_alarm_snapshot(&snap);
    assert(snap.state == (uint8_t)ALARM_STATE_SNOOZED);
    assert(label(lv_screen_active(), "ALARM 07:44") == NULL);
    clk.minute = 49U;
    clk.utc_epoch += ALARM_SNOOZE_S;
    player_ui_set_clock_summary(&clk);
    player_ui_step(50U);
    assert(player.state == PLAYER_PLAYING);
    assert(label(lv_screen_active(), "ALARM 07:44") != NULL);
    click("Dismiss");
    assert(player.state == PLAYER_STOPPED && player.volume == 38U && player.muted);
    assert(label(lv_screen_active(), "ALARM 07:44") == NULL);
    player_ui_get_alarm_snapshot(&snap);
    assert(snap.state == (uint8_t)ALARM_STATE_IDLE);

    /* 30-minute auto-stop (ALARM_AUTO_STOP_MS). */
    cfg.minute = 50U;
    assert(player_ui_set_alarm_config(&cfg));
    advance(2);
    clk.minute = 50U;
    clk.utc_epoch += 60U;
    player_ui_set_clock_summary(&clk);
    player_ui_step(50U);
    assert(player.state == PLAYER_PLAYING);
    for (i = 0U; i < 60U; ++i) {
        player_ui_step(ALARM_AUTO_STOP_MS / 60U);
    }
    assert(player.state == PLAYER_STOPPED && player.volume == 38U && player.muted);
    assert(label(lv_screen_active(), "ALARM 07:50") == NULL);
    player_ui_get_alarm_snapshot(&snap);
    assert(snap.state == (uint8_t)ALARM_STATE_IDLE);

    /* 8. Manual transport auto-dismiss: STOP (busy vs ok, no duplicate STOP),
     *    non-stopping PAUSE / PLAY_ROW (busy vs ok), and active_queue_pos update. */
    assert(player_ui_request_action(PLAYER_UI_ACTION_SCREEN, (uint32_t)PLAYER_UI_SCREEN_NOW));
    advance(2);
    cfg.minute = 51U;
    assert(player_ui_set_alarm_config(&cfg));
    advance(2);
    clk.minute = 51U;
    clk.utc_epoch += 60U;
    player_ui_set_clock_summary(&clk);
    player_ui_step(50U);
    assert(player.state == PLAYER_PLAYING);
    stop_calls = 0U;
    reject_next_stop_result = PLAYER_CONTROL_BUSY;
    click(LV_SYMBOL_STOP);
    assert(stop_calls == 0U);
    assert(player.state == PLAYER_PLAYING && !player.muted);
    assert(label(lv_screen_active(), "ALARM 07:51") != NULL);
    player_ui_get_alarm_snapshot(&snap);
    assert(snap.state == (uint8_t)ALARM_STATE_RINGING);
    click(LV_SYMBOL_STOP);
    assert(stop_calls == 1U);
    assert(player.state == PLAYER_STOPPED && player.volume == 38U && player.muted);
    assert(label(lv_screen_active(), "ALARM 07:51") == NULL);
    player_ui_get_alarm_snapshot(&snap);
    assert(snap.state == (uint8_t)ALARM_STATE_IDLE);

    /* Non-stopping manual PAUSE: rejected leaves ringing; accepted cancels alarm without restoring audio. */
    cfg.minute = 52U;
    assert(player_ui_set_alarm_config(&cfg));
    advance(2);
    clk.minute = 52U;
    clk.utc_epoch += 60U;
    player_ui_set_clock_summary(&clk);
    player_ui_step(50U);
    assert(player.state == PLAYER_PLAYING && player.volume == ALARM_FADE_START_VOL);
    reject_next_pause_result = PLAYER_CONTROL_BUSY;
    click(LV_SYMBOL_PAUSE);
    assert(player.state == PLAYER_PLAYING);
    player_ui_get_alarm_snapshot(&snap);
    assert(snap.state == (uint8_t)ALARM_STATE_RINGING);
    stop_calls = 0U;
    click(LV_SYMBOL_PAUSE);
    assert(player.state == PLAYER_PAUSED);
    assert(stop_calls == 0U);
    assert(player.volume != 38U && !player.muted);
    assert(label(lv_screen_active(), "ALARM 07:52") == NULL);
    player_ui_get_alarm_snapshot(&snap);
    assert(snap.state == (uint8_t)ALARM_STATE_IDLE);
    {
        uint32_t paused_vol = player.volume;
        for (i = 0U; i < 300U; ++i) {
            player_ui_step(50U);
        }
        assert(player.volume == paused_vol);
    }

    /* Non-stopping manual PLAY_ROW: rejected leaves ringing; accepted plays new track without restoring audio. */
    player.state = PLAYER_STOPPED;
    player.volume = 38U;
    player.muted = true;
    cfg.minute = 53U;
    assert(player_ui_set_alarm_config(&cfg));
    advance(2);
    clk.minute = 53U;
    clk.utc_epoch += 60U;
    player_ui_set_clock_summary(&clk);
    player_ui_step(50U);
    assert(player.state == PLAYER_PLAYING && strcmp(selected_path, paths[2]) == 0);
    assert(player_ui_request_action(PLAYER_UI_ACTION_SCREEN, (uint32_t)PLAYER_UI_SCREEN_LIBRARY));
    advance(2);
    assert(player_ui_request_action(PLAYER_UI_ACTION_TAB, (uint32_t)PLAYER_UI_TAB_ALL));
    advance(2);
    reject_next_play_result = PLAYER_CONTROL_BUSY;
    assert(player_ui_request_action(PLAYER_UI_ACTION_PLAY_ROW, 0U));
    advance(2);
    assert(strcmp(selected_path, paths[2]) == 0);
    player_ui_get_alarm_snapshot(&snap);
    assert(snap.state == (uint8_t)ALARM_STATE_RINGING);
    stop_calls = 0U;
    assert(player_ui_request_action(PLAYER_UI_ACTION_PLAY_ROW, 0U));
    advance(2);
    assert(player.state == PLAYER_PLAYING && strcmp(selected_path, paths[0]) == 0);
    assert(stop_calls == 0U && !player.muted && player.volume != 38U);
    player_ui_get_alarm_snapshot(&snap);
    assert(snap.state == (uint8_t)ALARM_STATE_IDLE);
    {
        uint32_t play_vol = player.volume;
        for (i = 0U; i < 300U; ++i) {
            player_ui_step(50U);
        }
        assert(player.volume == play_vol);
    }

    /* active_queue_pos updates to the alarm track's slot so Next steps relative to the alarm track. */
    cfg.source = (uint8_t)ALARM_SOURCE_TRACK_INDEX;
    cfg.track_index = 1U;
    cfg.minute = 54U;
    assert(player_ui_set_alarm_config(&cfg));
    advance(2);
    clk.minute = 54U;
    clk.utc_epoch += 60U;
    player_ui_set_clock_summary(&clk);
    player_ui_step(50U);
    assert(strcmp(selected_path, paths[1]) == 0);
    assert(player_ui_request_action(PLAYER_UI_ACTION_NEXT, 0U));
    advance(2);
    assert(strcmp(selected_path, paths[2]) == 0);
    player_ui_get_alarm_snapshot(&snap);
    assert(snap.state == (uint8_t)ALARM_STATE_IDLE);

    /* 9. Manual volume_slider override cancels fade and disables volume restore on dismiss. */
    player.state = PLAYER_STOPPED;
    player.volume = 38U;
    player.muted = true;
    cfg.source = (uint8_t)ALARM_SOURCE_FAVORITES;
    cfg.minute = 55U;
    assert(player_ui_set_alarm_config(&cfg));
    advance(2);
    clk.minute = 55U;
    clk.utc_epoch += 60U;
    player_ui_set_clock_summary(&clk);
    player_ui_step(50U);
    assert(player.state == PLAYER_PLAYING && player.volume == ALARM_FADE_START_VOL);
    assert(player_ui_request_action(PLAYER_UI_ACTION_SCREEN, (uint32_t)PLAYER_UI_SCREEN_NOW));
    advance(6);
    volume_release_check(false);
    {
        uint32_t manual_vol = player.volume;
        for (i = 0U; i < 300U; ++i) {
            player_ui_step(50U);
        }
        assert(player.volume == manual_vol);
        click("Dismiss");
        assert(player.state == PLAYER_STOPPED && player.volume == manual_vol);
    }

    /* 10. Empty-library silent banner-only alarm. */
    library.count = 0U;
    library.status = LIBRARY_READY;
    library.generation++;
    advance(2);
    cfg.hour = 8U;
    cfg.minute = 0U;
    assert(player_ui_set_alarm_config(&cfg));
    advance(2);
    clk.hour = 8U;
    clk.minute = 0U;
    clk.utc_epoch += 300U;
    player_ui_set_clock_summary(&clk);
    stop_calls = 0U;
    player_ui_step(50U);
    assert(player.state == PLAYER_STOPPED);
    assert(label(lv_screen_active(), "ALARM 08:00") != NULL);
    assert(label(lv_screen_active(), "No tracks in library") != NULL);
    click("Dismiss");
    assert(stop_calls == 0U);
    assert(label(lv_screen_active(), "ALARM 08:00") == NULL);

    /* Restore 3-track library & clear favorites for source/fallback/resume checks. */
    library.count = 3U;
    library.status = LIBRARY_READY;
    library.generation++;
    advance(2);
    /* Remove favorite on track 2 (z.mp3). */
    assert(player_ui_request_action(PLAYER_UI_ACTION_TOGGLE_FAV, 2U));
    advance(2);

    /* 11. ALARM_SOURCE_TRACK_INDEX fallback to track 0 when out of range and no fav/last_track,
     *     plus ALARM_SOURCE_LAST_TRACK preserving pre-alarm last_track_hash. */
    memset(&loaded, 0, sizeof loaded);
    assert(player_ui_request_action(PLAYER_UI_ACTION_SCREEN, (uint32_t)PLAYER_UI_SCREEN_LIBRARY));
    advance(2);
    assert(player_ui_request_action(PLAYER_UI_ACTION_PLAY_ROW, 1U));
    advance(2);
    /* Seek/advance to 45 s and pause so pre-alarm resume state is track 1 @ 45000 ms. */
    player.consumed_frames = 45ULL * 44100ULL;
    click(LV_SYMBOL_PAUSE);
    advance(2);
    memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
    assert(persist_load(&loaded));
    assert(loaded.last_track_hash == playlist_path_hash(paths[1]));
    assert(loaded.last_position_ms == 45000U);

    /* Re-favorite track 2 so alarm plays track 2 (different from pre-alarm track 1). */
    assert(player_ui_request_action(PLAYER_UI_ACTION_TOGGLE_FAV, 2U));
    advance(2);
    qspi_w0 = qspi_write_calls;
    qspi_e0 = qspi_erase_calls;
    cfg.source = (uint8_t)ALARM_SOURCE_FAVORITES;
    cfg.minute = 1U;
    assert(player_ui_set_alarm_config(&cfg));
    advance(2);
    qspi_w0 = qspi_write_calls;
    qspi_e0 = qspi_erase_calls;
    clk.minute = 1U;
    clk.utc_epoch += 60U;
    player_ui_set_clock_summary(&clk);
    player_ui_step(50U);
    assert(strcmp(selected_path, paths[2]) == 0 && player.state == PLAYER_PLAYING);
    /* Run alarm past 120 ms QSPI flush deadline and 5 s LIVE_CHECKPOINT_MS. */
    player.consumed_frames = 6ULL * 44100ULL;
    for (i = 0U; i < 140U; ++i) {
        player_ui_step(50U);
    }
    assert(qspi_write_calls == qspi_w0 && qspi_erase_calls == qspi_e0);
    memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
    assert(persist_load(&loaded));
    assert(loaded.last_track_hash == playlist_path_hash(paths[1]));
    assert(loaded.last_position_ms == 45000U);
    click("Dismiss");
    assert(player.state == PLAYER_STOPPED);
    memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
    assert(persist_load(&loaded));
    assert(loaded.last_track_hash == playlist_path_hash(paths[1]));
    assert(loaded.last_position_ms == 45000U);
    /* Pressing Play resumes pre-alarm track 1 at 45000 ms. */
    last_play_start_ms = UINT32_MAX;
    click(LV_SYMBOL_PLAY);
    assert(strcmp(selected_path, paths[1]) == 0 && last_play_start_ms == 45000U);
    click(LV_SYMBOL_STOP);
    advance(2);

    /* ALARM_SOURCE_LAST_TRACK resolves track 1; out-of-range TRACK_INDEX with no fav/last falls back to track 0. */
    cfg.source = (uint8_t)ALARM_SOURCE_LAST_TRACK;
    cfg.minute = 2U;
    assert(player_ui_set_alarm_config(&cfg));
    advance(2);
    /* Re-set track 1 as last track by playing & pausing at 10 s. */
    assert(player_ui_request_action(PLAYER_UI_ACTION_SCREEN, (uint32_t)PLAYER_UI_SCREEN_LIBRARY));
    advance(2);
    assert(player_ui_request_action(PLAYER_UI_ACTION_PLAY_ROW, 1U));
    advance(2);
    click(LV_SYMBOL_STOP);
    advance(2);
    clk.minute = 2U;
    clk.utc_epoch += 60U;
    player_ui_set_clock_summary(&clk);
    player_ui_step(50U);
    assert(strcmp(selected_path, paths[1]) == 0);
    click("Dismiss");
    /* Clear favorites and test invalid track_index with fresh init (last_track_hash == 0) -> track 0 fallback. */
    lv_deinit();
    memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
    memset(mock_qspi, 0xFF, sizeof mock_qspi);
    memset(&player, 0, sizeof player);
    player.state = PLAYER_STOPPED;
    player.volume = 52U;
    player.output_route = AUDIO_ROUTE_SPEAKER;
    player.sample_rate = 44100U;
    player.duration_ms = 180000U;
    player.seekable = true;
    player.generation = 1U;
    library.status = LIBRARY_READY;
    library.count = 3U;
    library.generation++;
    assert(player_ui_init(font, font_bytes));
    advance(30);
    clk.hour = 8U;
    clk.minute = 10U;
    clk.utc_epoch += 480U;
    player_ui_set_clock_summary(&clk);
    cfg.enabled = true;
    cfg.hour = 8U;
    cfg.minute = 11U;
    cfg.repeat = (uint8_t)ALARM_REPEAT_DAILY;
    cfg.source = (uint8_t)ALARM_SOURCE_TRACK_INDEX;
    cfg.track_index = 99U;
    cfg.volume = 70U;
    assert(player_ui_set_alarm_config(&cfg));
    advance(2);
    clk.minute = 11U;
    clk.utc_epoch += 60U;
    player_ui_set_clock_summary(&clk);
    player_ui_step(50U);
    assert(player.state == PLAYER_PLAYING && strcmp(selected_path, paths[0]) == 0);
    click("Dismiss");
    assert(player.state == PLAYER_STOPPED && player.volume == 52U);

    /* 12. Async PLAYER_STARTING -> Snooze retry once PLAYER_PLAYING,
     *     plus busy STOP retry on Dismiss and OTA early-return path. */
    simulate_prio0_preemption = true;
    strict_pause_state_check = true;
    pause_calls = 0U;
    cfg.source = (uint8_t)ALARM_SOURCE_TRACK_INDEX;
    cfg.track_index = 1U;
    cfg.minute = 12U;
    assert(player_ui_set_alarm_config(&cfg));
    advance(2);
    clk.minute = 12U;
    clk.utc_epoch += 60U;
    player_ui_set_clock_summary(&clk);
    player_ui_step(50U);
    assert(player.state == PLAYER_STARTING);
    click("Snooze");
    player_ui_get_alarm_snapshot(&snap);
    assert(snap.state == (uint8_t)ALARM_STATE_SNOOZED);
    assert(pause_calls == 0U);
    player.state = PLAYER_PLAYING;
    player_ui_step(50U);
    assert(pause_calls == 1U && player.state == PLAYER_PAUSED);
    simulate_prio0_preemption = false;
    strict_pause_state_check = false;
    click(LV_SYMBOL_STOP);
    advance(2);

    /* Busy STOP retry on Dismiss and on OTA early-return path. */
    player.volume = 52U;
    cfg.minute = 13U;
    assert(player_ui_set_alarm_config(&cfg));
    advance(2);
    clk.minute = 13U;
    clk.utc_epoch += 60U;
    player_ui_set_clock_summary(&clk);
    player_ui_step(50U);
    assert(player.state == PLAYER_PLAYING);
    stop_calls = 0U;
    {
        lv_obj_t *target = find_label(lv_screen_active(), "Dismiss", true);
        lv_area_t area;
        assert(target != NULL);
        lv_obj_get_coords(lv_obj_get_parent(target), &area);
        input.x = (uint16_t)((area.x1 + area.x2) / 2);
        input.y = (uint16_t)((area.y1 + area.y2) / 2);
        input.pressed = true;
        player_ui_step(50U);
        input.pressed = false;
        reject_stop_count = 2U;
        player_ui_step(50U);
        assert(stop_calls == 0U && player.state == PLAYER_PLAYING);
        player_ui_step(50U);
        assert(stop_calls == 1U && player.state == PLAYER_STOPPED && player.volume == 52U);
    }

    cfg.minute = 14U;
    assert(player_ui_set_alarm_config(&cfg));
    advance(2);
    clk.minute = 14U;
    clk.utc_epoch += 60U;
    player_ui_set_clock_summary(&clk);
    player_ui_step(50U);
    assert(player.state == PLAYER_PLAYING);
    stop_calls = 0U;
    reject_next_stop_result = PLAYER_CONTROL_BUSY;
    memset(&ota_state, 0, sizeof ota_state);
    ota_state.active = true;
    strcpy_s(ota_state.status, sizeof ota_state.status, "OTA busy stop");
    player_ui_set_ota_state(&ota_state);
    player_ui_step(50U);
    assert(stop_calls == 0U && player.state == PLAYER_PLAYING);
    assert(label(lv_screen_active(), "ALARM 08:14") == NULL);
    player_ui_step(50U);
    assert(stop_calls == 1U && player.state == PLAYER_STOPPED && player.volume == 52U);
    ota_state.active = false;
    player_ui_set_ota_state(&ota_state);
    player_ui_step(50U);

    /* 13. Sleep timer mid-fade and pending volume_restore_pending interaction (Fix 3). */
    {
        uint32_t base_vol;
        assert(player_ui_request_action(PLAYER_UI_ACTION_SCREEN, (uint32_t)PLAYER_UI_SCREEN_LIBRARY));
        advance(2);
        assert(player_ui_request_action(PLAYER_UI_ACTION_PLAY_ROW, 1U));
        advance(6);
        /* Set both player.volume and persist_state.volume via the real volume slider. */
        volume_release_check(false);
        base_vol = player.volume;
        click_button_obj(find_header_button("Audio"));
        click("Timer:");
        advance(2);
        /* Advance 14m55s (179 * 5000 ms) so sleep timer enters fade. */
        for (i = 0U; i < 179U; ++i) {
            player_ui_step(5000U);
        }
        assert(player.volume < base_vol && player.volume > 0U);
        cfg.minute = 15U;
        assert(player_ui_set_alarm_config(&cfg));
        advance(2);
        clk.minute = 15U;
        clk.utc_epoch += 60U;
        player_ui_set_clock_summary(&clk);
        player_ui_step(50U);
        assert(player.state == PLAYER_PLAYING && player.volume == ALARM_FADE_START_VOL);
        assert(find_label(lv_screen_active(), "Timer: Off", true) != NULL);
        click_button_obj(find_header_button("Audio"));
        advance(2);
        click("Dismiss");
        assert(player.state == PLAYER_STOPPED && player.volume == base_vol);

        /* Pending volume_restore_pending from SLEEP_ACTION_STOP_AND_SLEEP must not clobber alarm fade-in. */
        assert(player_ui_request_action(PLAYER_UI_ACTION_SCREEN, (uint32_t)PLAYER_UI_SCREEN_LIBRARY));
        advance(2);
        assert(player_ui_request_action(PLAYER_UI_ACTION_PLAY_ROW, 1U));
        advance(2);
        click_button_obj(find_header_button("Audio"));
        click("Timer:");
        advance(2);
        for (i = 0U; i < 179U; ++i) {
            player_ui_step(5000U);
        }
        assert(player.volume < base_vol && player.volume > 0U);
        cfg.minute = 16U;
        assert(player_ui_set_alarm_config(&cfg));
        advance(2);
        /* Reject sleep-timer stop volume restore so volume_restore_pending stays true. */
        reject_next_volume_result = PLAYER_CONTROL_BUSY;
        player_ui_step(5000U);
        assert(player.state == PLAYER_STOPPED && player.volume < base_vol);
        /* Reject line-7112 retry once on the same frame the alarm triggers. */
        reject_next_volume_result = PLAYER_CONTROL_BUSY;
        clk.minute = 16U;
        clk.utc_epoch += 60U;
        player_ui_set_clock_summary(&clk);
        player_ui_step(50U);
        assert(player.state == PLAYER_PLAYING && player.volume == ALARM_FADE_START_VOL);
        /* Next frame (no rejection) must NOT clobber alarm fade-in with base_vol. */
        player_ui_step(50U);
        assert(player.volume == ALARM_FADE_START_VOL);
        click("Dismiss");
        assert(player.state == PLAYER_STOPPED && player.volume == base_vol);
    }

    /* 14. Final fix wave regressions: remote transport/volume alarm hooks,
     *     sync_external_track defense-in-depth, suppressed SNOOZED after manual
     *     volume override, redundant pref QSPI wear guard, and standby cover guard. */
    {
        lv_obj_t *amb_backdrop;

        /* 14a. Remote STOP dismisses ringing alarm & restores pre-alarm audio without duplicate STOP. */
        assert(player_ui_request_action(PLAYER_UI_ACTION_SCREEN, (uint32_t)PLAYER_UI_SCREEN_NOW));
        advance(2);
        player.state = PLAYER_STOPPED;
        player.completed = false;
        player.volume = 38U;
        player.muted = true;
        cfg.enabled = true;
        cfg.repeat = (uint8_t)ALARM_REPEAT_DAILY;
        cfg.source = (uint8_t)ALARM_SOURCE_TRACK_INDEX;
        cfg.track_index = 2U;
        cfg.volume = 70U;
        cfg.minute = 17U;
        assert(player_ui_set_alarm_config(&cfg));
        advance(2);
        clk.minute = 17U;
        clk.utc_epoch += 60U;
        player_ui_set_clock_summary(&clk);
        player_ui_step(50U);
        assert(player.state == PLAYER_PLAYING && !player.muted);
        assert(label(lv_screen_active(), "ALARM 08:17") != NULL);
        stop_calls = 0U;
        player.state = PLAYER_STOPPED;
        player_ui_notify_remote_transport(true);
        player_ui_step(50U);
        assert(stop_calls == 0U && player.volume == 38U && player.muted);
        assert(label(lv_screen_active(), "ALARM 08:17") == NULL);
        player_ui_get_alarm_snapshot(&snap);
        assert(snap.state == (uint8_t)ALARM_STATE_IDLE);

        /* 14b. Remote PAUSE dismisses ringing alarm without restoring audio or continuing fade. */
        cfg.minute = 18U;
        assert(player_ui_set_alarm_config(&cfg));
        advance(2);
        clk.minute = 18U;
        clk.utc_epoch += 60U;
        player_ui_set_clock_summary(&clk);
        player_ui_step(50U);
        assert(player.state == PLAYER_PLAYING && player.volume == ALARM_FADE_START_VOL);
        stop_calls = 0U;
        player.state = PLAYER_PAUSED;
        player_ui_notify_remote_transport(false);
        player_ui_step(50U);
        assert(stop_calls == 0U && !player.muted && player.volume == ALARM_FADE_START_VOL);
        assert(label(lv_screen_active(), "ALARM 08:18") == NULL);
        player_ui_get_alarm_snapshot(&snap);
        assert(snap.state == (uint8_t)ALARM_STATE_IDLE);
        for (i = 0U; i < 300U; ++i) {
            player_ui_step(50U);
        }
        assert(player.volume == ALARM_FADE_START_VOL);

        /* 14c. Remote volume cancels alarm fade and blocks pre-alarm volume restore on remote STOP. */
        player.state = PLAYER_STOPPED;
        player.volume = 38U;
        player.muted = true;
        cfg.minute = 19U;
        assert(player_ui_set_alarm_config(&cfg));
        advance(2);
        clk.minute = 19U;
        clk.utc_epoch += 60U;
        player_ui_set_clock_summary(&clk);
        player_ui_step(50U);
        assert(player.state == PLAYER_PLAYING && player.volume == ALARM_FADE_START_VOL);
        player.volume = 44U;
        player_ui_notify_remote_volume();
        player_ui_step(50U);
        for (i = 0U; i < 300U; ++i) {
            player_ui_step(50U);
        }
        assert(player.volume == 44U);
        player.state = PLAYER_STOPPED;
        player_ui_notify_remote_transport(true);
        player_ui_step(50U);
        assert(player.volume == 44U);
        player_ui_get_alarm_snapshot(&snap);
        assert(snap.state == (uint8_t)ALARM_STATE_IDLE);

        /* 14d. Remote PLAY dismisses alarm so EOF does not hijack back; sync_external_track also dismisses. */
        cfg.minute = 20U;
        assert(player_ui_set_alarm_config(&cfg));
        advance(2);
        clk.minute = 20U;
        clk.utc_epoch += 60U;
        player_ui_set_clock_summary(&clk);
        player_ui_step(50U);
        assert(player.state == PLAYER_PLAYING && strcmp(selected_path, paths[2]) == 0);
        player.generation++;
        player.track_path_hash = playlist_path_hash(paths[0]);
        strcpy_s(selected_path, sizeof selected_path, paths[0]);
        player.state = PLAYER_PLAYING;
        player_ui_notify_remote_transport(false);
        player_ui_step(50U);
        player_ui_get_alarm_snapshot(&snap);
        assert(snap.state == (uint8_t)ALARM_STATE_IDLE);
        player.completed = true;
        player.state = PLAYER_STOPPED;
        player_ui_step(50U);
        assert(strcmp(selected_path, paths[0]) != 0 || player.state == PLAYER_STOPPED);
        assert(strcmp(selected_path, paths[2]) != 0);
        player.completed = false;

        /* Defense-in-depth: external track change without remote hook also dismisses alarm. */
        cfg.minute = 21U;
        assert(player_ui_set_alarm_config(&cfg));
        advance(2);
        clk.minute = 21U;
        clk.utc_epoch += 60U;
        player_ui_set_clock_summary(&clk);
        player_ui_step(50U);
        assert(player.state == PLAYER_PLAYING && strcmp(selected_path, paths[2]) == 0);
        player.generation++;
        player.track_path_hash = playlist_path_hash(paths[0]);
        strcpy_s(selected_path, sizeof selected_path, paths[0]);
        player_ui_step(50U);
        player_ui_get_alarm_snapshot(&snap);
        assert(snap.state == (uint8_t)ALARM_STATE_IDLE);

        /* 14e. Suppressed SNOOZED after manual volume override cleans alarm_playback_active & restores snapshot. */
        if (!player_ui_is_track_favorite(playlist_path_hash(paths[2]))) {
            assert(player_ui_request_action(PLAYER_UI_ACTION_TOGGLE_FAV, 2U));
            advance(2);
        }
        assert(player_ui_request_action(PLAYER_UI_ACTION_SCREEN, (uint32_t)PLAYER_UI_SCREEN_LIBRARY));
        advance(2);
        assert(player_ui_request_action(PLAYER_UI_ACTION_PLAY_ROW, 1U));
        advance(2);
        player.consumed_frames = 45ULL * 44100ULL;
        click(LV_SYMBOL_PAUSE);
        advance(2);
        cfg.source = (uint8_t)ALARM_SOURCE_FAVORITES;
        cfg.minute = 22U;
        assert(player_ui_set_alarm_config(&cfg));
        advance(2);
        clk.minute = 22U;
        clk.utc_epoch += 60U;
        player_ui_set_clock_summary(&clk);
        player_ui_step(50U);
        assert(player.state == PLAYER_PLAYING && strcmp(selected_path, paths[2]) == 0);
        player.volume = 48U;
        player_ui_notify_remote_volume();
        player_ui_step(50U);
        click("Snooze");
        player_ui_get_alarm_snapshot(&snap);
        assert(snap.state == (uint8_t)ALARM_STATE_SNOOZED);
        player.usb_msc.active = true;
        player.state = PLAYER_STOPPED;
        player_ui_step(50U);
        player_ui_get_alarm_snapshot(&snap);
        assert(snap.state == (uint8_t)ALARM_STATE_IDLE);
        player.usb_msc.active = false;
        advance(2);
        memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
        memset(&loaded, 0, sizeof loaded);
        assert(persist_load(&loaded));
        assert(loaded.last_track_hash == playlist_path_hash(paths[1]));
        assert(loaded.last_position_ms == 45000U);
        last_play_start_ms = UINT32_MAX;
        click(LV_SYMBOL_PLAY);
        assert(strcmp(selected_path, paths[1]) == 0 && last_play_start_ms == 45000U);
        assert(player_ui_request_action(PLAYER_UI_ACTION_SCREEN, (uint32_t)PLAYER_UI_SCREEN_LIBRARY));
        advance(2);
        assert(player_ui_request_action(PLAYER_UI_ACTION_PLAY_ROW, 0U));
        advance(2);
        player.consumed_frames = 7ULL * 44100ULL;
        for (i = 0U; i < 140U; ++i) {
            player_ui_step(50U);
        }
        memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
        memset(&loaded, 0, sizeof loaded);
        assert(persist_load(&loaded));
        assert(loaded.last_track_hash == playlist_path_hash(paths[0]));

        /* Repeat via OTA early-return path. */
        assert(player_ui_request_action(PLAYER_UI_ACTION_SCREEN, (uint32_t)PLAYER_UI_SCREEN_LIBRARY));
        advance(2);
        assert(player_ui_request_action(PLAYER_UI_ACTION_PLAY_ROW, 1U));
        advance(2);
        player.consumed_frames = 45ULL * 44100ULL;
        click(LV_SYMBOL_PAUSE);
        advance(2);
        cfg.minute = 23U;
        assert(player_ui_set_alarm_config(&cfg));
        advance(2);
        clk.minute = 23U;
        clk.utc_epoch += 60U;
        player_ui_set_clock_summary(&clk);
        player_ui_step(50U);
        assert(player.state == PLAYER_PLAYING && strcmp(selected_path, paths[2]) == 0);
        player.volume = 48U;
        player_ui_notify_remote_volume();
        player_ui_step(50U);
        click("Snooze");
        player_ui_get_alarm_snapshot(&snap);
        assert(snap.state == (uint8_t)ALARM_STATE_SNOOZED);
        memset(&ota_state, 0, sizeof ota_state);
        ota_state.active = true;
        player.state = PLAYER_STOPPED;
        strcpy_s(ota_state.status, sizeof ota_state.status, "OTA snooze clear");
        player_ui_set_ota_state(&ota_state);
        player_ui_step(50U);
        player_ui_get_alarm_snapshot(&snap);
        assert(snap.state == (uint8_t)ALARM_STATE_IDLE);
        ota_state.active = false;
        player_ui_set_ota_state(&ota_state);
        advance(2);
        memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
        memset(&loaded, 0, sizeof loaded);
        assert(persist_load(&loaded));
        assert(loaded.last_track_hash == playlist_path_hash(paths[1]));
        assert(loaded.last_position_ms == 45000U);
        last_play_start_ms = UINT32_MAX;
        click(LV_SYMBOL_PLAY);
        assert(strcmp(selected_path, paths[1]) == 0 && last_play_start_ms == 45000U);
        assert(player_ui_request_action(PLAYER_UI_ACTION_SCREEN, (uint32_t)PLAYER_UI_SCREEN_LIBRARY));
        advance(2);
        assert(player_ui_request_action(PLAYER_UI_ACTION_PLAY_ROW, 0U));
        advance(2);
        player.consumed_frames = 7ULL * 44100ULL;
        for (i = 0U; i < 140U; ++i) {
            player_ui_step(50U);
        }
        memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
        memset(&loaded, 0, sizeof loaded);
        assert(persist_load(&loaded));
        assert(loaded.last_track_hash == playlist_path_hash(paths[0]));

        /* 14f. Redundant alarm / TZ / NTP writes do not dirty QSPI. */
        assert(player_ui_set_time_prefs(true, 480, true, 0xCB6B0658U));
        assert(player_ui_set_alarm_config(&cfg));
        for (i = 0U; i < 10U; ++i) {
            player_ui_step(50U);
        }
        qspi_w0 = qspi_write_calls;
        qspi_e0 = qspi_erase_calls;
        assert(player_ui_set_time_prefs(true, 480, true, 0xCB6B0658U));
        assert(player_ui_set_alarm_config(&cfg));
        for (i = 0U; i < 12U; ++i) {
            player_ui_step(50U);
        }
        assert(qspi_write_calls == qspi_w0 && qspi_erase_calls == qspi_e0);

        /* 14g. Late cover decode completing in Ambient standby must not un-hide backdrop. */
        click(LV_SYMBOL_PAUSE);
        advance(2);
        assert(player_ui_request_action(PLAYER_UI_ACTION_SCREEN, (uint32_t)PLAYER_UI_SCREEN_AMBIENT));
        advance(4);
        amb_view = find_visible_ambient_view();
        assert(amb_view != NULL);
        amb_backdrop = find_ambient_backdrop_img(amb_view);
        assert(amb_backdrop != NULL && !lv_obj_is_visible(amb_backdrop));
        metadata.picture_result = METADATA_READY;
        metadata.picture_format = METADATA_PNG;
        metadata.picture_width = 128;
        metadata.picture_height = 128;
        metadata.picture_bytes = (uint32_t)test_cover_png_solid(
            metadata.picture, sizeof metadata.picture, 128, 128);
        player.generation++;
        player.track_path_hash = playlist_path_hash(paths[0]);
        for (i = 0U; i < 6U; ++i) {
            player_ui_step(50U);
        }
        assert(!lv_obj_is_visible(amb_backdrop));
        player.state = PLAYER_PLAYING;
        advance(4);
        assert(lv_obj_is_visible(amb_backdrop));
    }
}

static uint32_t count_lv_objects_recursive(lv_obj_t *node)
{
    uint32_t count = 1U;
    uint32_t i;
    uint32_t n;
    if (node == NULL) {
        return 0U;
    }
    n = lv_obj_get_child_count(node);
    for (i = 0U; i < n; ++i) {
        count += count_lv_objects_recursive(lv_obj_get_child(node, (int32_t)i));
    }
    return count;
}

static lv_obj_t *find_seek_slider(lv_obj_t *root)
{
    uint32_t i;
    uint32_t n;
    if (root == NULL) {
        return NULL;
    }
    if (lv_obj_check_type(root, &lv_slider_class) &&
        lv_slider_get_max_value(root) == 1000) {
        return root;
    }
    n = lv_obj_get_child_count(root);
    for (i = 0U; i < n; ++i) {
        lv_obj_t *found = find_seek_slider(lv_obj_get_child(root, (int32_t)i));
        if (found != NULL) {
            return found;
        }
    }
    return NULL;
}

static void task8_net_audio_ui_check(const uint8_t *font, size_t font_bytes)
{
    static PersistState loaded;
    PlayerUiNetAudioSummary net_sum;
    PlayerUiClockSummary clk;
    PlayerUiAlarmSnapshot snap;
    AlarmConfig cfg;
    lv_obj_t *slider;
    lv_obj_t *fav_btn;
    lv_obj_t *prev_lbl;
    lv_obj_t *next_lbl;
    lv_obj_t *amb_view;
    lv_area_t area;
    char saved_title[sizeof loaded.last_title];
    uint32_t qspi_w0;
    uint32_t qspi_e0;
    uint32_t obj_count_before;
    uint32_t i;

    /* Reset cleanly and start SD track 1, then pause at 45000 ms to persist bookmark. */
    memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
    memset(mock_qspi, 0xFF, sizeof mock_qspi);
    memset(&player, 0, sizeof player);
    player.state = PLAYER_STOPPED;
    player.audio_source = PLAYER_AUDIO_SOURCE_SD;
    player.volume = 38U;
    player.muted = true;
    player.output_route = AUDIO_ROUTE_HEADPHONE;
    player.sample_rate = 44100U;
    player.duration_ms = 180000U;
    player.seekable = true;
    player.generation = 1U;
    library.status = LIBRARY_READY;
    library.count = 3U;
    library.generation++;
    metadata_available = false;
    strict_pause_state_check = false;
    reject_next_play_result = PLAYER_CONTROL_OK;
    reject_next_pause_result = PLAYER_CONTROL_OK;
    reject_next_stop_result = PLAYER_CONTROL_OK;
    reject_stop_count = 0U;
    reject_next_volume_result = PLAYER_CONTROL_OK;
    assert(player_ui_init(font, font_bytes));
    advance(30);

    assert(player_ui_request_action(PLAYER_UI_ACTION_SCREEN, (uint32_t)PLAYER_UI_SCREEN_LIBRARY));
    advance(2);
    assert(player_ui_request_action(PLAYER_UI_ACTION_PLAY_ROW, 1U));
    advance(2);
    player.consumed_frames = 45ULL * 44100ULL;
    click(LV_SYMBOL_PAUSE);
    advance(2);

    memset(&loaded, 0, sizeof loaded);
    memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
    assert(persist_load(&loaded));
    assert(loaded.last_track_hash == playlist_path_hash(paths[1]));
    assert(loaded.last_position_ms == 45000U);
    memcpy(saved_title, loaded.last_title, sizeof saved_title);
    assert(saved_title[0] != '\0');

    /* 1. Transition SD -> NET_PCM (UDP): Now Playing & Ambient show live metadata,
     *    Seek/Fav/Prev/Next disabled, zero QSPI writes, SD bookmark stays 45000 ms. */
    qspi_w0 = qspi_write_calls;
    qspi_e0 = qspi_erase_calls;
    memset(&net_sum, 0, sizeof net_sum);
    net_sum.mode = (uint8_t)PLAYER_UI_NET_AUDIO_UDP;
    net_sum.sample_rate = 48000U;
    net_sum.fill_pct = 55U;
    strcpy_s(net_sum.title, sizeof net_sum.title, "Spotify - Track");
    strcpy_s(net_sum.subtitle, sizeof net_sum.subtitle, "LAN DAC \xC2\xB7 UDP 48kHz");
    strcpy_s(net_sum.badge, sizeof net_sum.badge, "UDP");
    player_ui_set_net_audio_summary(&net_sum);

    player.audio_source = PLAYER_AUDIO_SOURCE_NET_PCM;
    player.state = PLAYER_PLAYING;
    player.sample_rate = 48000U;
    player.source_sample_rate = 48000U;
    player.duration_ms = 0U;
    player.seekable = false;
    player.consumed_frames = 0ULL;
    player.track_path_hash = 0ULL;
    player.generation++;
    advance(4);

    assert(label(lv_screen_active(), "Spotify - Track") != NULL);
    assert(label(lv_screen_active(), "LAN DAC \xC2\xB7 UDP 48kHz") != NULL);
    assert(label(lv_screen_active(), "UDP") != NULL);

    /* Seek slider, Fav, Prev, Next must be disabled/no-op. */
    slider = find_seek_slider(lv_screen_active());
    assert(slider != NULL && lv_obj_has_state(slider, LV_STATE_DISABLED));
    seek_calls = 0U;
    lv_obj_get_coords(slider, &area);
    input.x = (uint16_t)((area.x1 + area.x2) / 2);
    input.y = (uint16_t)((area.y1 + area.y2) / 2);
    input.pressed = true;
    advance(2);
    input.pressed = false;
    advance(2);
    assert(seek_calls == 0U);

    fav_btn = find_header_button("Fav");
    if (fav_btn == NULL) {
        fav_btn = find_header_button("Fav *");
    }
    assert(fav_btn != NULL && lv_obj_has_state(fav_btn, LV_STATE_DISABLED));
    assert(!player_ui_is_track_favorite(playlist_path_hash(paths[1])));
    assert(player_ui_request_action(PLAYER_UI_ACTION_TOGGLE_FAV, UINT32_MAX));
    advance(2);
    assert(!player_ui_is_track_favorite(playlist_path_hash(paths[1])));

    prev_lbl = find_label(lv_screen_active(), LV_SYMBOL_PREV, true);
    next_lbl = find_label(lv_screen_active(), LV_SYMBOL_NEXT, true);
    assert(prev_lbl != NULL && lv_obj_has_state(lv_obj_get_parent(prev_lbl), LV_STATE_DISABLED));
    assert(next_lbl != NULL && lv_obj_has_state(lv_obj_get_parent(next_lbl), LV_STATE_DISABLED));

    /* Ambient also shows live Network Audio metadata and "UDP" badge. */
    assert(player_ui_request_action(PLAYER_UI_ACTION_SCREEN, (uint32_t)PLAYER_UI_SCREEN_AMBIENT));
    advance(4);
    amb_view = find_visible_ambient_view();
    assert(amb_view != NULL);
    assert(label(amb_view, "Spotify - Track") != NULL);
    assert(label(amb_view, "LAN DAC \xC2\xB7 UDP 48kHz") != NULL);
    assert(label(amb_view, "UDP") != NULL);

    /* Return to Now Playing; run > 5 s checkpoint window with zero QSPI writes/erases. */
    assert(player_ui_request_action(PLAYER_UI_ACTION_SCREEN, (uint32_t)PLAYER_UI_SCREEN_NOW));
    advance(2);
    player.consumed_frames = 12ULL * 48000ULL;
    for (i = 0U; i < 140U; ++i) {
        player_ui_step(50U);
    }
    assert(qspi_write_calls == qspi_w0 && qspi_erase_calls == qspi_e0);

    /* Pause/Resume on NET_PCM works without modifying SD bookmark. */
    pause_calls = 0U;
    click(LV_SYMBOL_PAUSE);
    assert(pause_calls == 1U && player.state == PLAYER_PAUSED);
    assert(qspi_write_calls == qspi_w0 && qspi_erase_calls == qspi_e0);
    click(LV_SYMBOL_PLAY);
    assert(player.state == PLAYER_PLAYING);

    /* Return to SD / STOPPED: bookmark stays intact at track 1 @ 45000 ms,
     * and stale Network Audio lyric status lines are cleared. */
    player.audio_source = PLAYER_AUDIO_SOURCE_SD;
    player.state = PLAYER_STOPPED;
    player.sample_rate = 44100U;
    player.duration_ms = 180000U;
    player.seekable = true;
    player.generation++;
    memset(&net_sum, 0, sizeof net_sum);
    player_ui_set_net_audio_summary(&net_sum);
    advance(4);
    assert(qspi_write_calls == qspi_w0 && qspi_erase_calls == qspi_e0);
    assert(label(lv_screen_active(), "Buffer 55%") == NULL);
    assert(label(lv_screen_active(), "Live stream") == NULL);
    assert(player_ui_request_action(PLAYER_UI_ACTION_SCREEN, (uint32_t)PLAYER_UI_SCREEN_AMBIENT));
    advance(3);
    amb_view = find_visible_ambient_view();
    assert(amb_view != NULL);
    assert(label(amb_view, "Buffer 55%") == NULL);
    assert(label(amb_view, "Live stream") == NULL);
    assert(player_ui_request_action(PLAYER_UI_ACTION_SCREEN, (uint32_t)PLAYER_UI_SCREEN_NOW));
    advance(2);

    memset(&loaded, 0, sizeof loaded);
    memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
    assert(persist_load(&loaded));
    assert(loaded.last_track_hash == playlist_path_hash(paths[1]));
    assert(loaded.last_position_ms == 45000U);
    assert(strcmp(loaded.last_title, saved_title) == 0);

    last_play_start_ms = UINT32_MAX;
    click(LV_SYMBOL_PLAY);
    assert(strcmp(selected_path, paths[1]) == 0 && last_play_start_ms == 45000U);
    player.consumed_frames = 45ULL * 44100ULL;
    click(LV_SYMBOL_PAUSE);
    advance(2);

    /* 2. NET_STREAM (RADIO): ICY title update allocates zero LVGL objects, zero QSPI writes,
     *    and Play/Pause never sends PAUSE (sends STOP cleanly instead). */
    qspi_w0 = qspi_write_calls;
    qspi_e0 = qspi_erase_calls;
    memset(&net_sum, 0, sizeof net_sum);
    net_sum.mode = (uint8_t)PLAYER_UI_NET_AUDIO_RADIO;
    net_sum.sample_rate = 44100U;
    strcpy_s(net_sum.title, sizeof net_sum.title, "SomaFM - Groove");
    strcpy_s(net_sum.subtitle, sizeof net_sum.subtitle, "Web Radio \xC2\xB7 SomaFM");
    strcpy_s(net_sum.badge, sizeof net_sum.badge, "ICY");
    player_ui_set_net_audio_summary(&net_sum);

    player.audio_source = PLAYER_AUDIO_SOURCE_NET_STREAM;
    player.state = PLAYER_PLAYING;
    player.codec = TRACK_CODEC_MP3;
    player.sample_rate = 44100U;
    player.source_sample_rate = 44100U;
    player.duration_ms = 0U;
    player.seekable = false;
    player.consumed_frames = 0ULL;
    player.track_path_hash = 0ULL;
    player.generation++;
    advance(4);

    assert(label(lv_screen_active(), "SomaFM - Groove") != NULL);
    assert(label(lv_screen_active(), "ICY") != NULL);

    obj_count_before = count_lv_objects_recursive(lv_screen_active());
    strcpy_s(net_sum.title, sizeof net_sum.title, "Live ICY Track 2");
    player_ui_set_net_audio_summary(&net_sum);
    advance(4);
    assert(label(lv_screen_active(), "Live ICY Track 2") != NULL);
    assert(count_lv_objects_recursive(lv_screen_active()) == obj_count_before);
    assert(qspi_write_calls == qspi_w0 && qspi_erase_calls == qspi_e0);

    assert(player_ui_request_action(PLAYER_UI_ACTION_SCREEN, (uint32_t)PLAYER_UI_SCREEN_AMBIENT));
    advance(4);
    amb_view = find_visible_ambient_view();
    assert(amb_view != NULL && label(amb_view, "Live ICY Track 2") != NULL);
    assert(count_lv_objects_recursive(lv_screen_active()) == obj_count_before);
    assert(qspi_write_calls == qspi_w0 && qspi_erase_calls == qspi_e0);

    assert(player_ui_request_action(PLAYER_UI_ACTION_SCREEN, (uint32_t)PLAYER_UI_SCREEN_NOW));
    advance(2);
    pause_calls = 0U;
    stop_calls = 0U;
    strict_pause_state_check = true;
    {
        lv_obj_t *act_lbl = find_label(lv_screen_active(), LV_SYMBOL_STOP, true);
        assert(act_lbl != NULL);
        click_button_obj(lv_obj_get_parent(act_lbl));
    }
    strict_pause_state_check = false;
    assert(pause_calls == 0U && stop_calls == 1U && player.state == PLAYER_STOPPED);
    assert(qspi_write_calls == qspi_w0 && qspi_erase_calls == qspi_e0);

    /* 3. Music Alarm preemption while NET_PCM is active: starts alarm with fade-in,
     *    shows alarm_banner, restores pre-alarm vol/mute and SD resume bookmark on Dismiss. */
    player.audio_source = PLAYER_AUDIO_SOURCE_NET_PCM;
    player.state = PLAYER_PLAYING;
    player.sample_rate = 48000U;
    player.volume = 38U;
    player.muted = true;
    player.duration_ms = 0U;
    player.seekable = false;
    player.generation++;
    net_sum.mode = (uint8_t)PLAYER_UI_NET_AUDIO_UDP;
    strcpy_s(net_sum.title, sizeof net_sum.title, "Spotify - Track");
    strcpy_s(net_sum.badge, sizeof net_sum.badge, "UDP");
    player_ui_set_net_audio_summary(&net_sum);
    advance(3);

    memset(&clk, 0, sizeof clk);
    clk.valid = true;
    clk.year = 2026U;
    clk.month = 12U;
    clk.day = 25U;
    clk.hour = 8U;
    clk.minute = 29U;
    clk.weekday = 5U;
    clk.utc_epoch = 1798187340U;
    player_ui_set_clock_summary(&clk);

    memset(&cfg, 0, sizeof cfg);
    cfg.enabled = true;
    cfg.hour = 8U;
    cfg.minute = 30U;
    cfg.repeat = (uint8_t)ALARM_REPEAT_DAILY;
    cfg.source = (uint8_t)ALARM_SOURCE_TRACK_INDEX;
    cfg.track_index = 2U;
    cfg.volume = 70U;
    assert(player_ui_set_alarm_config(&cfg));
    advance(2);

    /* Simulate async PLAYER_COMMAND_PLAY: audio_source stays NET_PCM with command_pending=true
     * for one update() tick before player_audio_task switches to SD. UI must not bounce back
     * into Network Audio mode during the handoff tick. */
    simulate_pending_switch = true;
    clk.minute = 30U;
    clk.utc_epoch += 60U;
    player_ui_set_clock_summary(&clk);
    player_ui_step(50U);

    assert(player.command_pending);
    assert(player.audio_source == PLAYER_AUDIO_SOURCE_NET_PCM);
    assert(label(lv_screen_active(), "Spotify - Track") == NULL);
    assert(label(lv_screen_active(), "UDP") == NULL);
    assert(label(lv_screen_active(), "ALARM 08:30") != NULL);

    simulate_pending_switch = false;
    player.command_pending = false;
    player.audio_source = PLAYER_AUDIO_SOURCE_SD;
    player.state = PLAYER_PLAYING;
    player.generation++;
    player_ui_step(50U);

    assert(player.audio_source == PLAYER_AUDIO_SOURCE_SD);
    assert(player.state == PLAYER_PLAYING && strcmp(selected_path, paths[2]) == 0);
    assert(player.volume == ALARM_FADE_START_VOL && !player.muted);
    assert(label(lv_screen_active(), "ALARM 08:30") != NULL);

    click("Dismiss");
    assert(player.state == PLAYER_STOPPED && player.volume == 38U && player.muted);
    assert(label(lv_screen_active(), "ALARM 08:30") == NULL);
    player_ui_get_alarm_snapshot(&snap);
    assert(snap.state == (uint8_t)ALARM_STATE_IDLE);

    memset(&loaded, 0, sizeof loaded);
    memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
    assert(persist_load(&loaded));
    assert(loaded.last_track_hash == playlist_path_hash(paths[1]));
    assert(loaded.last_position_ms == 45000U);
    assert(strcmp(loaded.last_title, saved_title) == 0);

    last_play_start_ms = UINT32_MAX;
    click(LV_SYMBOL_PLAY);
    assert(strcmp(selected_path, paths[1]) == 0 && last_play_start_ms == 45000U);
    metadata_available = true;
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
    memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
    memset(mock_qspi, 0xFF, sizeof mock_qspi);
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

            /* 640x640 ~740 KiB PNG re-decode succeeds when a transient UI block splits the upper TLSF pool. */
            {
                void *transient_pin;
                metadata.picture_format = METADATA_PNG;
                metadata.picture_width = 640;
                metadata.picture_height = 640;
                metadata.picture_bytes = (uint32_t)test_cover_png_solid(
                    metadata.picture, sizeof metadata.picture, 640, 640);
                if (metadata.picture_bytes < 740000U) {
                    memset(metadata.picture + metadata.picture_bytes, 0,
                           740000U - metadata.picture_bytes);
                    metadata.picture_bytes = 740000U;
                }
                image = ui_artwork_decode(&metadata, &error, NULL, NULL);
                assert(image != NULL && error == 0U);
                transient_pin = lv_malloc(1400U);
                assert(transient_pin != NULL);
                lv_draw_buf_destroy(image);
                image = ui_artwork_decode(&metadata, &error, NULL, NULL);
                assert(image != NULL && error == 0U &&
                       image->header.w == 320 && image->header.h == 320);
                lv_draw_buf_destroy(image);
                lv_free(transient_pin);
            }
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
    advance(5);
    cover_render_check(argc < 4);
    if (argc == 4) {
        write_bmp(argv[2]);
        strcpy_s(metadata.title, sizeof metadata.title, "Missing");
        strcpy_s(metadata.artist, sizeof metadata.artist, "\xE5\xB0\x8F\xE6\x9E\x97\xE9\xA6\x99\xE7\xB9\x94");
        strcpy_s(metadata.album, sizeof metadata.album, "Golden Best");
        advance(1);
    }
    /* 1. Unified filename-with-extension Title + Artist · Album rendering & empty-tag folder fallback. */
    assert(label(lv_screen_active(), "\xE4\xB8\xAD\xE6\x96\x87.mp3") != NULL);
    assert(label(lv_screen_active(), "Missing") == NULL);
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
        /* Switching from scaled real cover to a no-artwork track preserves the prior palette during
         * Opening (no intermediate default-teal flash), then smoothly morphs back to default cyan
         * monotonically over 600 ms without jumping backwards, and restores the 1:1 96x96 vinyl. */
        MetadataResult saved_result = metadata.picture_result;
        lv_obj_t *image;
        const lv_image_dsc_t *src;
        lv_obj_t *now_card;
        lv_color_t surf_settled;
        lv_color_t surf_opening;
        lv_color_t surf_step1;
        lv_color_t surf_mid;
        lv_color_t surf_end;
        UiArtworkPalette def_pal;
        uint32_t settled_hex;
        uint32_t opening_hex;
        uint32_t step1_hex;
        uint32_t mid_hex;
        uint32_t end_hex;

        ui_artwork_default_palette(&def_pal);
        advance(20); /* Let current cover palette finish 600 ms morph. */
        now_card = lv_obj_get_parent(now_cover_image());
        assert(now_card != NULL);
        surf_settled = lv_obj_get_style_bg_color(now_card, 0);
        settled_hex = ((uint32_t)surf_settled.red << 16) |
                      ((uint32_t)surf_settled.green << 8) |
                      (uint32_t)surf_settled.blue;
        assert(settled_hex != def_pal.surface_deep);

        metadata.picture_result = METADATA_NONE;
        simulate_pending_switch = true;
        click(LV_SYMBOL_NEXT);
        /* While Opening, palette stays on prior track's surface tint instead of snapping to default teal. */
        surf_opening = lv_obj_get_style_bg_color(now_card, 0);
        opening_hex = ((uint32_t)surf_opening.red << 16) |
                      ((uint32_t)surf_opening.green << 8) |
                      (uint32_t)surf_opening.blue;
        assert(opening_hex == settled_hex);

        /* Once track opens with no cover, morph starts from settled_hex and advances smoothly. */
        simulate_pending_switch = false;
        player.command_pending = false;
        player.generation++;
        player.state = PLAYER_PLAYING;
        player_ui_step(16);
        surf_step1 = lv_obj_get_style_bg_color(now_card, 0);
        step1_hex = ((uint32_t)surf_step1.red << 16) |
                    ((uint32_t)surf_step1.green << 8) |
                    (uint32_t)surf_step1.blue;
        /* Frame 0 starts gently at settled_hex (no instant 44% kick jump!). */
        assert(step1_hex == settled_hex);
        advance(6); /* ~300 ms midpoint */
        surf_mid = lv_obj_get_style_bg_color(now_card, 0);
        mid_hex = ((uint32_t)surf_mid.red << 16) |
                  ((uint32_t)surf_mid.green << 8) |
                  (uint32_t)surf_mid.blue;
        assert(mid_hex != settled_hex && mid_hex != def_pal.surface_deep);
        advance(12); /* >600 ms settled */
        surf_end = lv_obj_get_style_bg_color(now_card, 0);
        end_hex = ((uint32_t)surf_end.red << 16) |
                  ((uint32_t)surf_end.green << 8) |
                  (uint32_t)surf_end.blue;
        assert(end_hex == def_pal.surface_deep);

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
        click(LV_SYMBOL_PREV);
        advance(3);
    }
    volume_release_check(false);
    volume_release_check(true);
    player.consumed_frames = 44100;
    advance(3);
    assert(label(lv_screen_active(), "Line one") != NULL);
    click(LV_SYMBOL_PAUSE);
    for (index = 0; index < 100; ++index) player_ui_step(50);
    assert(label(lv_screen_active(), "Paused") != NULL && label(lv_screen_active(), "Line one") != NULL);
    click(LV_SYMBOL_PLAY);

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
    assert(find_label(lv_screen_active(), LV_SYMBOL_PAUSE, true) != NULL);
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
        /* Tapping the current lyric line (non-seekable) falls through to the curtain and closes it. */
        lv_obj_get_coords(label(lv_screen_active(), "Hello \xE4\xB8\xAD\xE6\x96\x87"), &area);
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
        click(LV_SYMBOL_PAUSE);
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
         * and transient command_pending on same generation must keep unified filename title and ID3 Artist. */
        strcpy_s(metadata.title, sizeof metadata.title, "Missing");
        strcpy_s(metadata.artist, sizeof metadata.artist, "\xE5\xB0\x8F\xE6\x9E\x97\xE9\xA6\x99\xE7\xB9\x94");
        strcpy_s(metadata.album, sizeof metadata.album, "Golden Best");
        player_ui_step(16);
        player.command_pending = true;
        player_ui_step(16);
        assert(label(lv_screen_active(), "\xE4\xB8\xAD\xE6\x96\x87.mp3") != NULL &&
               label(lv_screen_active(), "Missing") == NULL &&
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
        click(LV_SYMBOL_PLAY);
    }
    assert(max_flush_rows >= 46U);
    {
        /* Rapid Next->Next while command_pending is still true must not disable Next or decode stale/skipped covers. */
        uint8_t saved_byte = metadata.picture[0];
        metadata.picture[0] = 0U;
        simulate_pending_switch = true;
        click(LV_SYMBOL_NEXT);
        assert(strcmp(selected_path, paths[1]) == 0 && label(lv_screen_active(), "another.mp3") != NULL);
        {
            /* While opening / awaiting cover decode, 96x96 vinyl placeholder is bound with no status text. */
            lv_obj_t *image = now_cover_image();
            const lv_image_dsc_t *src = image != NULL ? lv_image_get_src(image) : NULL;
            assert(src != NULL && src->header.w == BOOT_SPLASH_COVER_SIZE &&
                   lv_image_get_scale_x(image) == LV_SCALE_NONE);
            assert_no_cover_status_labels();
        }
        click(LV_SYMBOL_NEXT);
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
            click(LV_SYMBOL_PREV);
            assert(strcmp(selected_path, paths[1]) == 0);
            simulate_pending_switch = false;
            player.command_pending = false;
            player.generation++;
            player.state = PLAYER_PLAYING;
            prev_target = find_label(lv_screen_active(), LV_SYMBOL_PREV, true);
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
    click(LV_SYMBOL_NEXT);
    assert(label(lv_screen_active(), "another.mp3") != NULL);
    click(LV_SYMBOL_PREV);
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
        click(LV_SYMBOL_NEXT);
        assert(strcmp(selected_path, paths[2]) == 0 && player.state == PLAYER_PLAYING);
        player.state = PLAYER_STOPPED;
        player.completed = true;
        advance(4);
        assert(player.state == PLAYER_STOPPED && strcmp(selected_path, paths[2]) == 0);
        assert(label(lv_screen_active(), "Stopped") != NULL);

        /* Seq -> All: EOF on track 2 wraps to track 0; manual Prev on track 0 wraps to track 2. */
        click("Seq");
        assert(find_label(lv_screen_active(), "All", true) != NULL);
        click(LV_SYMBOL_PLAY);
        assert(player.state == PLAYER_PLAYING && strcmp(selected_path, paths[2]) == 0);
        player.state = PLAYER_STOPPED;
        player.completed = true;
        advance(4);
        assert(player.state == PLAYER_PLAYING && strcmp(selected_path, paths[0]) == 0);
        click(LV_SYMBOL_PREV);
        assert(player.state == PLAYER_PLAYING && strcmp(selected_path, paths[2]) == 0);
        click(LV_SYMBOL_NEXT);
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
        click(LV_SYMBOL_NEXT);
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

    click(LV_SYMBOL_STOP);
    assert(label(lv_screen_active(), "Stopped") != NULL);
    click("Library");
    advance(4);
    assert(find_label(lv_screen_active(), "Lyrics", true) == NULL);
    assert(label(lv_screen_active(), "\xE4\xB8\xAD\xE6\x96\x87.mp3") != NULL);

    /* External play (e.g. UART RX command) syncs UI from Library to Now Playing and tracks switches. */
    {
        bool prev_meta_avail = metadata_available;
        metadata_available = false;
        player.state = PLAYER_PLAYING;
        player.completed = false;
        player.command_pending = false;
        player.generation++;
        player.track_path_hash = playlist_path_hash(paths[1]);
        advance(6);
        assert(find_label(lv_screen_active(), "Lyrics", true) != NULL);
        assert(label(lv_screen_active(), "another.mp3") != NULL);

        player.generation++;
        player.track_path_hash = playlist_path_hash(paths[2]);
        advance(4);
        assert(find_label(lv_screen_active(), "Lyrics", true) != NULL);
        assert(label(lv_screen_active(), "z.mp3") != NULL);

        click(LV_SYMBOL_STOP);
        click("Library");
        advance(4);
        assert(find_label(lv_screen_active(), "Lyrics", true) == NULL);
        player.track_path_hash = 0ULL;
        metadata_available = prev_meta_avail;
    }

    artwork_palette_and_mask_check();
    browser_and_queue_check();
    player_ui_get_diagnostics(&diagnostics);
    assert(diagnostics.fault == 0 && diagnostics.frames != 0);
    if (argc == 3) write_bmp(argv[2]);
    if (font != NULL) {
        assert(diagnostics.glyphs >= 20000);
        if (argc < 4) {
            assert(diagnostics.missing_glyphs == 0U);
        }
    }
    lv_deinit();
    boot_resume_and_persistence_check(font, font_bytes, argc < 4);
    lv_deinit();
    milestone_2b_visualizer_audio_mute_and_wav_check(font, font_bytes);
    lv_deinit();
    milestone_2c_gestures_sleep_stats_and_usb_check(font, font_bytes);
    lv_deinit();
    phase2_motion_gestures_hitbox_and_toast_check(font, font_bytes);
    lv_deinit();
    phase2_recycled_library_filter_and_rail_check(font, font_bytes);
    lv_deinit();
    phase3_multimode_vis_and_eq_curve_check(font, font_bytes);
    lv_deinit();
    phase3_vinyl_crossfade_backdrop_and_arc_check(font, font_bytes);
    lv_deinit();
    phase3_ambient_desk_mode_check(font, font_bytes);
    lv_deinit();
    format_classification_and_persistence_check(font, font_bytes);
    lv_deinit();
    task8_boot_vinyl_ota_lan_and_actions_check(font, font_bytes);
    lv_deinit();
    task7_ambient_clock_and_alarm_check(font, font_bytes);
    lv_deinit();
    task8_net_audio_ui_check(font, font_bytes);
    fatal_report_check();
    lv_deinit();
    free(font);
    puts("PASS: real LVGL touch selection, controls, EOF advance, sample-driven lyrics and bilingual rendering");
    return 0;
}
