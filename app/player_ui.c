#include "app_version.h"
#include "player_ui.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#ifdef __ICCARM__
#include <intrinsics.h>
#endif
#include "lvgl.h"
#include "board.h"
#include "control_bus.h"
#include "os.h"
#include "player.h"
#include "playlist.h"
#include "persist_store.h"
#include "text_encoding.h"
#include "console.h"
#include "boot_splash.h"
#include "display.h"
#include "display_dma2d.h"
#include "font_pack.h"
#include "ui_artwork.h"
#include "ui_gesture.h"
#include "ui_list_window.h"
#include "ui_vis_eq.h"
#include "audio_eq.h"
#include "sleep_timer.h"
#include "alarm_clock.h"
#include "calendar_time.h"

#define LIST_PAGE_STEP_ROWS 3U
#define LYRIC_NUDGE_STEP_MS 500
#define LYRIC_NUDGE_MAX_MS 10000
#define CUSTOM_EQ_STEP_DB 3
#define STEREO_BALANCE_STEP_DB 2
#define BOOT_DURATION_MS 1200U
#define LIVE_CHECKPOINT_MS 5000U
#define STATS_REFRESH_MS 250U
#define CORE_CLOCK_MHZ 216U
#define BUTTON_DOUBLE_CLICK_MS 280U
#define BUTTON_LONG_PRESS_MS 600U
#define STATS_STACK_ROWS 6U
#define VIS_BAR_X0 19
#define VIS_BAR_STEP 36
#define VIS_BAR_W 26
#define VIS_BAR_BOTTOM_Y 78
#define VIS_BAR_MAX_H 64
#define VIS_MIRROR_AXIS_Y 44
#define VIS_MIRROR_MAX_HALF_H 34
#define VIS_SCOPE_X0 14
#define VIS_SCOPE_Y_MID 54
#define VIS_SCOPE_WIDTH 434
#define VIS_SCOPE_HALF_AMP 40
#define VIS_VU_PIVOT_L_X 118
#define VIS_VU_PIVOT_R_X 346
#define VIS_VU_PIVOT_Y 94
#define VIS_VU_NEEDLE_R 62
#define VIS_VU_ARC_R 68
#define VIS_DECAY_STEP 6U
#define VIS_PEAK_HOLD 6U
#define VIS_PEAK_DECAY 2U
#define EQ_CURVE_X0 15
#define EQ_CURVE_Y_MID 17
#define EQ_CURVE_W 272
#define EQ_CURVE_HALF_H 12
#define NOW_VINYL_STEP_MS 33U
#define NOW_VINYL_DEG10_PER_SEC 600U
#define ARTWORK_YIELD_INTERVAL_MS 64U
#define AMBIENT_COVER_SIZE 200U
#define AMBIENT_VINYL_SIZE 180U
#define AMBIENT_TIMEOUT_MS 30000U
#define UI_ACTION_QUEUE_CAPACITY 8U
#define AMBIENT_CONTROLS_TIMEOUT_MS 3000U
#define AMBIENT_CONTROLS_FADE_IN_MS 160U
#define AMBIENT_CONTROLS_FADE_OUT_MS 220U
#define PALETTE_MORPH_MS 600U
#define COVER_FADE_MS 200U
#define COVER_CORNER_RADIUS_PX 9U
#define SCREEN_DIM_OUT_MS 300U
#define SCREEN_FADE_IN_MS 180U
#define SCREEN_ALPHA_FULL 255U
#define SCREEN_ALPHA_DIM  48U
#define SCREEN_ANIM_MS 180U
#define SCREEN_SLIDE_PX 100
#define CURTAIN_ANIM_MS 150U
#define CURTAIN_Y_SHOWN 4
#define CURTAIN_Y_HIDDEN (-20)
#define HERO_Y_HIDDEN (-16)
#define COVER_SWIPE_ANIM_MS 180U
#define COVER_X_BASE 18
#define COVER_X_SWIPE_LEFT 48
#define COVER_X_SWIPE_RIGHT (-30)
#define SLIDER_ANIM_MS 120U
#define SLIDER_EXT_CLICK_PX 14
#define TOAST_ANIM_MS 160U
#define TOAST_DEFAULT_MS 1800U
#define TOAST_Y_SHOWN 42
#define TOAST_Y_HIDDEN 28
#define HUD_BAR_X 40U
#define HUD_BAR_Y 13U
#define HUD_BAR_W 400U
#define HUD_BAR_H 10U
#define HUD_SHOW_Y 4U
#define HUD_SHOW_ALPHA 224U
#define NOW_UPPER_DECK_MIN_Y 42
#define NOW_UPPER_DECK_MAX_Y 152
#define EDGE_VOL_SETTLE_MS 500U

#define UI_BG_BASE          0x070B12U
#define UI_BG_OBSIDIAN      0x090F17U
#define UI_BG_DEEP          0x0C1521U
#define UI_HEADER_TOP       0x121E2DU
#define UI_HEADER_BOT       0x0B131EU
#define UI_HEADER_BORDER    0x1F3247U
#define UI_HEADER_DIVIDER   0x1F3247U
#define UI_CARD_TOP         0x131F2EU
#define UI_CARD_BOT         0x0C1521U
#define UI_BORDER_SUBTLE    0x203247U
#define UI_TRACK_GROOVE     0x182636U
#define UI_BTN_BG           0x162334U
#define UI_BTN_BORDER       0x25384EU
#define UI_BTN_PRESSED      0x22364DU
#define UI_BTN_DISABLED_BG  0x0C131DU
#define UI_BTN_DISABLED_BD  0x172332U
#define UI_BTN_DISABLED_TXT 0x4A6077U
#define UI_TEXT_PRIMARY     0xF2F7FCU
#define UI_TEXT_SECONDARY   0x9CB4CAU
#define UI_TEXT_MUTED       0x6C849CU
#define UI_GOLD_TEXT        0xF8C95EU
#define UI_GOLD_BG          0x302412U
#define UI_GOLD_BORDER      0xC99432U
#define UI_CORAL_TEXT       0xFF8396U
#define UI_CORAL_BG         0x331722U
#define UI_CORAL_BORDER     0xC4495DU
#define UI_INDIGO_BG        0x142238U
#define UI_INDIGO_BORDER    0x2B446BU
#define UI_INDIGO_ACCENT    0x7DA8F8U
#define UI_EMERALD_LIGHT    0x46E69DU
#define UI_EMERALD_DEEP     0x1A9461U

typedef enum {
    SCREEN_LIBRARY = 0,
    SCREEN_NOW,
    SCREEN_STATS,
    SCREEN_USB,
    SCREEN_AMBIENT,
    SCREEN_OTA
} ActiveScreen;

typedef enum {
    PLAY_MODE_SEQUENTIAL = 0,
    PLAY_MODE_REPEAT_ALL,
    PLAY_MODE_REPEAT_ONE,
    PLAY_MODE_SHUFFLE
} PlayMode;

typedef enum {
    CURTAIN_NONE = 0,
    CURTAIN_VIS,
    CURTAIN_AUDIO,
    CURTAIN_LYRICS
} CurtainMode;

typedef enum {
    VIS_MODE_BARS = 0,
    VIS_MODE_MIRRORED,
    VIS_MODE_OSCILLOSCOPE,
    VIS_MODE_ANALOG_VU,
    VIS_MODE_COUNT
} VisMode;

typedef enum {
    BROWSER_TAB_ALL = 0,
    BROWSER_TAB_FORMATS,
    BROWSER_TAB_FOLDERS,
    BROWSER_TAB_PLAYLISTS,
    BROWSER_TAB_FAVS
} BrowserTab;

typedef enum {
    ROW_KIND_TRACK = 0,
    ROW_KIND_FOLDER,
    ROW_KIND_PLAYLIST,
    ROW_KIND_FORMAT
} RowKind;

typedef enum {
    SCREEN_FADE_IDLE = 0,
    SCREEN_FADE_DIMMING,
    SCREEN_FADE_WAKING
} ScreenFadeState;

typedef struct {
    RowKind kind;
    uint32_t item_index;
    uint32_t queue_offset;
    uint64_t track_hash;
} RowItem;

typedef struct {
    lv_obj_t *entry;
    lv_obj_t *title_label;
    lv_obj_t *sub_label;
    lv_obj_t *badge;
    lv_obj_t *chevron;
    lv_obj_t *rail;
    lv_obj_t *fav_btn;
    RowItem item;
    bool active;
    uint32_t bound_row_idx;
} ListRowSlot;

static lv_obj_t *header_bar;
static lv_indev_t *touch_indev;
static lv_obj_t *library_view, *now_view, *stats_view, *usb_view, *ambient_view, *boot_view, *ota_view;
static lv_obj_t *ota_card, *ota_title_label, *ota_status_label, *ota_bar, *ota_bytes_label, *ota_hint_label;
static lv_obj_t *lib_lan_dot, *lib_lan_label;
static lv_obj_t *ambient_backdrop_img, *ambient_cover_glow, *ambient_progress_arc, *ambient_cover;
static lv_obj_t *ambient_title, *ambient_artist, *ambient_codec_pill, *ambient_time_label;
static lv_obj_t *ambient_lyric_curr, *ambient_lyric_next, *ambient_progress_bar;
static lv_obj_t *ambient_controls, *ambient_prev_btn, *ambient_play_btn, *ambient_next_btn, *ambient_exit_btn;
static lv_obj_t *ambient_clock_corner;
static lv_obj_t *ambient_standby_group;
static lv_obj_t *ambient_standby_segs[4][7];
static lv_obj_t *ambient_standby_colons[2];
static lv_obj_t *ambient_standby_date;
static lv_obj_t *ambient_standby_alarm;
static lv_obj_t *ambient_standby_lan;
static lv_obj_t *ambient_standby_hint;
static lv_obj_t *alarm_banner, *alarm_banner_title, *alarm_banner_track;
static lv_obj_t *alarm_snooze_btn, *alarm_dismiss_btn;
static lv_obj_t *navigation, *lyrics_toggle, *screen_title;
static lv_obj_t *vis_button, *audio_button, *mute_button;
static lv_obj_t *tab_all, *tab_formats, *tab_folders, *tab_playlists, *tab_favs, *fav_button, *up_button;
static lv_obj_t *stats_button, *usb_button;
static lv_obj_t *stats_sleep_button, *stats_off_button, *stats_back_button;
static lv_obj_t *stats_audio_label, *stats_bus_label, *stats_gfx_label;
static lv_obj_t *stack_name_labels[STATS_STACK_ROWS];
static lv_obj_t *stack_bars[STATS_STACK_ROWS];
static lv_obj_t *stack_val_labels[STATS_STACK_ROWS];
static lv_obj_t *usb_exit_hdr_button, *usb_exit_body_button;
static lv_obj_t *usb_state_label, *usb_media_label, *usb_io_label, *usb_hint_label;
static lv_obj_t *boot_pulse, *boot_vinyl, *boot_bar;
static lv_obj_t *library_status, *track_list, *list_spacer, *az_rail, *lib_dock;
static lv_obj_t *filter_button, *page_text, *rescan, *previous_page, *next_page;
static lv_obj_t *now_backdrop_img, *cover_progress_arc;
static lv_obj_t *hero_card, *hero_rim, *cover_glow, *hero_codec_badge, *deck_card, *deck_rim, *status_dot;
static lv_obj_t *track_title, *track_artist, *lyric_preview, *cover;
static lv_obj_t *lyrics_curtain, *lyric_highlight, *lyric_rail;
static lv_obj_t *lyric_prev, *lyric_curr, *lyric_next, *lyric_offset_label;
static lv_obj_t *vis_curtain, *vis_grid_hi, *vis_grid_lo, *vis_floor;
static lv_obj_t *vu_label_l, *vu_label_r, *vu_bar_left, *vu_bar_right;
static lv_obj_t *vis_bars[SPECTRUM_BANDS], *vis_peaks[SPECTRUM_BANDS];
static lv_obj_t *vis_wave_line, *vis_mode_badge;
static lv_obj_t *vu_arc_left, *vu_arc_right, *vu_needle_left, *vu_needle_right;
static lv_obj_t *vu_pivot_left, *vu_pivot_right, *vu_title_left, *vu_title_right;
static lv_obj_t *vu_scale_labels[6];
static lv_obj_t *audio_curtain, *codec_info_label;
static lv_obj_t *eq_buttons[5], *route_buttons[3];
static lv_obj_t *sleep_timer_button, *eq_view_button, *vol_arc;
static lv_obj_t *balance_label, *bal_arc;
static lv_obj_t *eq_band_buttons[AUDIO_EQ_BANDS];
static lv_obj_t *eq_band_meters[AUDIO_EQ_BANDS];
static lv_obj_t *eq_curve_panel, *eq_zero_line, *eq_curve_line;
static lv_obj_t *eq_curve_nodes[AUDIO_EQ_BANDS];
static lv_point_precise_t vis_wave_pts[SPECTRUM_WAVE_SAMPLES];
static lv_point_precise_t vu_needle_l_pts[2];
static lv_point_precise_t vu_needle_r_pts[2];
static lv_point_precise_t eq_curve_pts[UI_EQ_CURVE_POINTS];
static lv_point_precise_t eq_zero_pts[2];
static lv_obj_t *time_elapsed, *seek_slider, *time_total;
static lv_obj_t *play_button, *previous_button, *next_button, *stop_button, *mode_button;
static lv_obj_t *playback_status, *volume_slider, *volume_text;
static lv_obj_t *toast_pill, *toast_label;
static UiArtworkPalette active_palette;
static UiArtworkPalette palette_from;
static UiArtworkPalette palette_target;
static bool palette_anim_active;
static uint32_t palette_anim_start_ms;
static uint32_t last_vinyl_angle = UINT32_MAX;
static uint32_t last_vinyl_tick;
static lv_draw_buf_t *cover_pixels;
static lv_draw_buf_t *cover_thumb_pixels;
static lv_draw_buf_t *now_backdrop_buf;
static lv_draw_buf_t *ambient_vinyl_buf;
static lv_draw_buf_t *ambient_cover_thumb;
static lv_draw_buf_t *ambient_backdrop_buf;
static lv_image_dsc_t cover_descriptor;
static lv_image_dsc_t cover_thumb_descriptor;
static lv_image_dsc_t now_backdrop_descriptor;
static lv_image_dsc_t default_cover_descriptor;
static lv_image_dsc_t boot_vinyl_descriptor;
static lv_image_dsc_t ambient_vinyl_descriptor;
static lv_image_dsc_t ambient_cover_thumb_descriptor;
static lv_image_dsc_t ambient_backdrop_descriptor;
static lv_image_dsc_t ambient_backdrop_full_descriptor;
static bool ambient_backdrop_valid;
static bool ambient_controls_visible;
static bool ambient_controls_hiding;
static uint32_t ambient_controls_expire_ms;
static FontPack font_pack;
static lv_font_t cjk_font;
static const lv_font_t *text_font;
static const lv_font_t *sub_text_font;
static const lv_font_t *list_text_font;
static lv_font_t latin_font_12;
static lv_font_t latin_font_14;
static lv_font_t latin_font_16;
static lv_font_t latin_font_20;
static lv_font_t latin_font_24;
static lv_font_t dot_font_sm;
static lv_font_t dot_font_md;
static PlayerUiDiagnostics diagnostics;
static char last_library_warning[160];
static char notice[80];
static uint32_t notice_until;
static ListRowSlot list_slots[UI_LIST_POOL_SLOTS];
static UiListWindow list_win;
static uint32_t view_sub_count;
static uint32_t view_track_count;
static uint8_t view_first_chars[LIBRARY_MAX_TRACKS];
static bool view_az_sorted;
static bool view_can_go_up;
static bool view_library_scanning;
static bool list_scroll_sync_guard;
static uint64_t pending_long_press_fav_hash;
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
static uint32_t last_lvgl_wait_ms;
static uint32_t artwork_yield_next_ms;
static uint32_t boot_started_ms;
static uint32_t last_boot_angle = UINT32_MAX;
static bool boot_active;
static bool pending_switch;
static bool decoding_cover;
static bool cancel_cover_decode;
static CurtainMode active_curtain;
static CurtainMode last_applied_curtain;
static bool seek_in_flight;
static uint32_t seek_snap_until_ms;
static UiGestureTracker gesture_tracker;
static UiGestureEvent pending_gesture_event;
static int16_t pending_gesture_start_y;
static int32_t pending_edge_vol_delta;
static bool edge_vol_active;
static int32_t edge_vol_target;
static uint32_t edge_vol_settle_deadline_ms;
static bool slider_drag_active;
static bool suppress_click_until_release;
static bool toast_active;
static bool toast_hiding;
static bool toast_hud_active;
static uint32_t toast_expire_ms;
static PlayMode play_mode;
static BrowserTab active_tab;
static AudioFormat opened_format;
static AudioFormat view_formats[AUDIO_FORMAT_COUNT];
static uint32_t view_format_counts[AUDIO_FORMAT_COUNT];
static uint32_t view_format_count;
static uint16_t view_playlists[PLAYLIST_MAX_COUNT];
static uint16_t view_playlist_counts[PLAYLIST_MAX_COUNT];
static char current_folder[PLAYER_PATH_CAPACITY];
static int32_t opened_playlist = -1;
static char opened_playlist_name[PLAYLIST_NAME_CAPACITY];
static uint64_t opened_playlist_hash;
static uint16_t active_queue[LIBRARY_MAX_TRACKS];
static uint32_t active_queue_count;
static int32_t active_queue_pos = -1;
static uint32_t removed_queue_slot;
static PersistQueueKind active_queue_kind;
static UiFormatFilter active_queue_filter;
static uint64_t active_queue_hash;
static uint32_t active_queue_revision;
typedef struct {
    PlayerUiActionKind kind;
    uint32_t value;
} UiPendingAction;

static UiPendingAction ui_action_queue[UI_ACTION_QUEUE_CAPACITY];
static uint8_t ui_action_head;
static uint8_t ui_action_tail;
static uint8_t ui_action_count;
static bool ui_actions_enabled;
static PlayerUiBrowseState browse_state_snapshot;
static PlayerUiOtaState ota_requested;
static bool ota_ui_active;
static bool ota_ui_quiesced;
static ActiveScreen ota_return_screen;
static PlayerUiOtaState ota_drawn;
static bool ota_drawn_valid;
static PlayerUiNetSummary net_summary;
static bool net_summary_dirty;
static PlayerUiNetAudioSummary net_audio_summary_req;
static bool net_audio_summary_dirty;
static PlayerUiNetAudioSummary net_audio_summary;
static bool net_audio_ui_active;
static bool net_audio_ui_is_stream;
static PlayerUiClockSummary clock_summary_req;
static bool clock_summary_dirty;
static PlayerUiClockSummary clock_summary;
static PlayerUiAlarmSnapshot alarm_snapshot;
static AlarmConfig pending_alarm_cfg;
static bool pending_alarm_cfg_valid;
static bool pending_time_set_tz;
static int16_t pending_time_tz_offset_min;
static bool pending_time_set_ntp;
static uint32_t pending_time_ntp_server_ip;
static bool pending_remote_transport_stop;
static bool pending_remote_transport_other;
static bool pending_remote_volume;
typedef struct {
    bool valid;
    uint64_t last_track_hash;
    uint32_t last_position_ms;
    char last_title[sizeof(((PersistState *)0)->last_title)];
    char last_artist[sizeof(((PersistState *)0)->last_artist)];
    uint32_t last_duration_ms;
    int32_t selected;
    int32_t active_queue_pos;
    uint32_t removed_queue_slot;
    bool preloaded_resume;
    bool preserve_resumed_meta;
    uint32_t resume_position_ms;
    uint32_t resume_duration_ms;
    uint64_t current_track_hash;
    bool pending_track_qspi_flush;
    uint32_t track_qspi_deadline;
} AlarmResumeSnapshot;

static AlarmClock alarm_clock;
static int32_t alarm_track_index = -1;
static bool alarm_playback_active;
static AlarmResumeSnapshot alarm_resume_snapshot;
static bool alarm_pending_pause;
static bool alarm_pending_stop;
static bool alarm_pending_restore_vol;
static uint8_t alarm_pending_restore_vol_val;
static bool alarm_pending_restore_mute;
static bool alarm_pending_restore_mute_val;
static char alarm_banner_track_buf[METADATA_TEXT_CAPACITY];
static bool drawn_ambient_standby_valid;
static bool drawn_ambient_standby_active;
static uint16_t drawn_standby_hm = UINT16_MAX;
static uint32_t drawn_standby_date_key = UINT32_MAX;
static uint32_t drawn_standby_alarm_key = UINT32_MAX;
static uint32_t drawn_corner_key = UINT32_MAX;
static uint32_t drawn_standby_accent_hex = UINT32_MAX;
static bool drawn_alarm_banner_visible;
static uint32_t drawn_alarm_banner_key = UINT32_MAX;
static PlayerUiTrackSummary track_summary_snapshot;
static uint64_t fav_hashes_snapshot[PERSIST_MAX_FAVORITES];
static uint16_t fav_count_snapshot;
static uint16_t view_tracks[LIBRARY_MAX_TRACKS];
static PlaylistFolderEntry scratch_subfolder;
static char scratch_path[PLAYER_PATH_CAPACITY];
static char scratch_caption[PLAYER_PATH_CAPACITY + 16U];
static char artist_album_scratch[METADATA_TEXT_CAPACITY * 2U + 8U];
static char status_scratch[192];
static PersistState persist_state;
static bool has_persisted_state;
static bool boot_restored;
static bool volume_restore_pending;
static bool eq_restore_pending;
static bool route_restore_pending;
static bool balance_restore_pending;
static uint8_t eq_band_restore_mask;
static int8_t drawn_muted_state = -1;
static uint8_t drawn_eq_preset = UINT8_MAX;
static uint8_t drawn_output_route = UINT8_MAX;
static int8_t drawn_custom_eq[AUDIO_EQ_BANDS];
static int8_t drawn_stereo_balance = INT8_MAX;
static bool drawn_custom_eq_valid;
static bool audio_eq_curve_view;
static int8_t eq_curve_active_band = -1;
static bool eq_curve_dirty;
static int8_t drawn_eq_curve_bands[AUDIO_EQ_BANDS];
static int8_t drawn_eq_curve_active_band = -2;
static bool drawn_eq_curve_valid;
static int16_t drawn_vol_arc_val = -1;
static int8_t drawn_vol_arc_muted = -1;
static int16_t drawn_cover_arc_val = -1;
static SleepTimer sleep_timer;
static char sleep_timer_caption[24];
static int32_t lyric_offset_ms;
static int32_t current_lyric_line = -1;
static VisMode vis_mode;
static uint8_t vis_bar_level[SPECTRUM_BANDS];
static uint8_t vis_peak_level[SPECTRUM_BANDS];
static uint8_t vis_peak_hold[SPECTRUM_BANDS];
static uint8_t vis_vu_left;
static uint8_t vis_vu_right;
static uint8_t vis_vu_bal_left;
static uint8_t vis_vu_bal_right;
static int16_t vis_drawn_bar_px[SPECTRUM_BANDS];
static int16_t vis_drawn_peak_px[SPECTRUM_BANDS];
static uint8_t vis_drawn_peak_hot[SPECTRUM_BANDS];
static int16_t vis_drawn_vu_l;
static int16_t vis_drawn_vu_r;
static int16_t vis_drawn_vu_bal_l;
static int16_t vis_drawn_vu_bal_r;
static int8_t vis_drawn_wave[SPECTRUM_WAVE_SAMPLES];
static bool vis_wave_drawn_valid;
static uint32_t drawn_status_dot_hex;
static uint32_t drawn_status_txt_hex;
static int8_t drawn_vol_muted_color = -1;
static int8_t drawn_play_is_pause = -1;
static uint32_t drawn_usb_banner_color;
static uint32_t drawn_usb_border_color;
static uint8_t drawn_stack_tier[STATS_STACK_ROWS];
static bool preloaded_resume;
static bool preserve_resumed_meta;
static uint32_t persisted_meta_generation = UINT32_MAX;
static bool pending_track_qspi_flush;
static uint32_t track_qspi_deadline;
static uint32_t resume_position_ms;
static uint32_t resume_duration_ms;
static bool persist_dirty_bkp;
static bool persist_dirty_flash;
static uint32_t last_checkpoint_tick;
static uint64_t current_track_hash;
static uint16_t shuffle_order[LIBRARY_MAX_TRACKS];
static uint32_t shuffle_count;
static uint32_t shuffle_pos;
static uint32_t shuffle_queue_revision = UINT32_MAX;
static uint32_t shuffle_rng_state;
static uint32_t advanced_generation = UINT32_MAX;
static uint32_t synced_generation;
static bool pending_ui_start;
static const TrackMetadata *visuals;
static char current_path[PLAYER_PATH_CAPACITY];
static ActiveScreen active_screen;
static uint32_t last_activity_ms;
static bool swallow_wake_touch;
static bool prev_backlight_enabled;
static ScreenFadeState screen_fade_state;
static uint32_t screen_fade_start_ms;
static uint8_t screen_fade_from_alpha;
static uint8_t screen_layer0_alpha;
static uint64_t frame_ms_sum;
static uint32_t frame_ms_samples;
static bool btn_raw_prev;
static bool btn_debounced;
static uint32_t btn_edge_ms;
static uint32_t btn_press_start_ms;
static uint32_t btn_first_release_ms;
static bool btn_long_handled;
static bool btn_pending_single;
static bool btn_second_in_window;
static uint32_t last_stats_refresh_ms;
static bool stats_force_refresh;
static bool usb_exit_requested;
static bool initialized;

typedef struct {
    uint16_t rgb[BOOT_SPLASH_COVER_SIZE * BOOT_SPLASH_COVER_SIZE];
    uint8_t alpha[BOOT_SPLASH_COVER_SIZE * BOOT_SPLASH_COVER_SIZE];
} DefaultCoverVinylBuf;

typedef struct {
    uint16_t rgb[BOOT_SPLASH_VINYL_SIZE * BOOT_SPLASH_VINYL_SIZE];
    uint8_t alpha[BOOT_SPLASH_VINYL_SIZE * BOOT_SPLASH_VINYL_SIZE];
} BootVinylBuf;

#ifdef __ICCARM__
#pragma data_alignment = 32
#else
_Alignas(LV_DRAW_BUF_ALIGN)
#endif
static DefaultCoverVinylBuf default_cover_pixels;

static BootVinylBuf *boot_vinyl_pixels;

#ifdef __ICCARM__
#pragma data_alignment = 32
#else
_Alignas(LV_DRAW_BUF_ALIGN)
#endif
static uint16_t ambient_backdrop_pixels[UI_AMBIENT_BACKDROP_W * UI_AMBIENT_BACKDROP_H];

#if !DISPLAY_RENDER_MODE_DIRECT
#ifdef __ICCARM__
#pragma location = ".sdram"
#pragma data_alignment = 32
__no_init
#else
_Alignas(LV_DRAW_BUF_ALIGN)
#endif
static uint16_t draw_pixels[DISPLAY_WIDTH * 56U];
#endif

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
    if (ota_ui_quiesced) {
        diagnostics.missing_glyphs++;
        return false;
    }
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
    if (ota_ui_quiesced) {
        return NULL;
    }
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

static bool dot_glyph_descriptor(const lv_font_t *font, lv_font_glyph_dsc_t *descriptor,
                                 uint32_t character, uint32_t next)
{
    bool small = font->line_height <= 16;
    (void)next;
    if (character != 0x00B7U) {
        return false;
    }
    descriptor->adv_w = small ? 6 : 8;
    descriptor->box_w = small ? 3 : 4;
    descriptor->box_h = small ? 3 : 4;
    descriptor->ofs_x = small ? 1 : 2;
    descriptor->ofs_y = small ? 3 : 5;
    descriptor->gid.index = 0x00B7U;
    descriptor->format = LV_FONT_GLYPH_FORMAT_A8;
    descriptor->is_placeholder = 0;
    return true;
}

static const void *dot_glyph_bitmap(lv_font_glyph_dsc_t *descriptor, lv_draw_buf_t *buffer)
{
    static const uint8_t dot3[9] = {
        0x55U, 0xEEU, 0x55U,
        0xEEU, 0xFFU, 0xEEU,
        0x55U, 0xEEU, 0x55U
    };
    static const uint8_t dot4[16] = {
        0x30U, 0xCCU, 0xCCU, 0x30U,
        0xCCU, 0xFFU, 0xFFU, 0xCCU,
        0xCCU, 0xFFU, 0xFFU, 0xCCU,
        0x30U, 0xCCU, 0xCCU, 0x30U
    };
    uint32_t sz = descriptor->box_w;
    const uint8_t *src = (sz <= 3U) ? dot3 : dot4;
    uint32_t row;
    if (buffer == NULL || buffer->header.stride < sz ||
        buffer->data_size < buffer->header.stride * sz) {
        return NULL;
    }
    memset(buffer->data, 0, buffer->header.stride * sz);
    for (row = 0U; row < sz; ++row) {
        memcpy(buffer->data + row * buffer->header.stride, src + row * sz, sz);
    }
    return buffer;
}

static void hide_toast_immediate(void);

static void reset_gesture_state(void)
{
    ui_gesture_reset(&gesture_tracker);
    pending_gesture_event = UI_GESTURE_NONE;
    pending_edge_vol_delta = 0;
    pending_long_press_fav_hash = 0ULL;
    edge_vol_active = false;
    edge_vol_target = 0;
    edge_vol_settle_deadline_ms = 0U;
    slider_drag_active = false;
    suppress_click_until_release = false;
    eq_curve_active_band = -1;
    if (eq_curve_dirty) {
        persist_dirty_flash = true;
        eq_curve_dirty = false;
    }
}

static void sync_edge_vol_state(const PlayerDiagnostics *player)
{
    uint32_t now;
    if (!edge_vol_active) {
        return;
    }
    now = lv_tick_get();
    if (gesture_tracker.dragging_edge_vol || pending_edge_vol_delta != 0) {
        edge_vol_settle_deadline_ms = now + EDGE_VOL_SETTLE_MS;
        return;
    }
    if ((int32_t)player->volume == edge_vol_target ||
        (int32_t)(now - edge_vol_settle_deadline_ms) >= 0) {
        edge_vol_active = false;
    }
}

static void anim_set_x(void *var, int32_t value)
{
    lv_obj_set_x((lv_obj_t *)var, value);
}

static void anim_set_y(void *var, int32_t value)
{
    lv_obj_set_y((lv_obj_t *)var, value);
}

static uint32_t vinyl_isqrt32(uint32_t value)
{
    uint32_t root = 0U;
    uint32_t bit = UINT32_C(1) << 30U;
    while (bit > value) {
        bit >>= 2U;
    }
    while (bit != 0U) {
        if (value >= root + bit) {
            value -= root + bit;
            root = (root >> 1U) + bit;
        } else {
            root >>= 1U;
        }
        bit >>= 2U;
    }
    return root;
}

static void fill_vinyl_circular_alpha(uint8_t *alpha, uint32_t size)
{
    int32_t center_2x = (int32_t)(size - 1U);
    uint32_t disc_r_q4 = (size * 41U * 16U) / 104U;
    uint32_t inner_q4 = disc_r_q4 + 8U;
    uint32_t outer_q4 = disc_r_q4 + 24U;
    uint32_t y;
    for (y = 0U; y < size; ++y) {
        int32_t dy_q4 = ((int32_t)(2U * y) - center_2x) * 8;
        uint32_t x;
        for (x = 0U; x < size; ++x) {
            int32_t dx_q4 = ((int32_t)(2U * x) - center_2x) * 8;
            uint32_t dist_q4 = vinyl_isqrt32((uint32_t)(dx_q4 * dx_q4 + dy_q4 * dy_q4));
            uint8_t a;
            if (dist_q4 <= inner_q4) {
                a = 255U;
            } else if (dist_q4 >= outer_q4) {
                a = 0U;
            } else {
                a = (uint8_t)(((outer_q4 - dist_q4) * 255U) / (outer_q4 - inner_q4));
            }
            alpha[(size_t)y * size + x] = a;
        }
    }
}

static void anim_set_opa(void *var, int32_t value)
{
    if (value < 0) value = 0;
    if (value > 255) value = 255;
    lv_obj_set_style_opa((lv_obj_t *)var, (lv_opa_t)value, 0);
}

static void anim_set_img_opa(void *var, int32_t value)
{
    if (value < 0) value = 0;
    if (value > 255) value = 255;
    lv_obj_set_style_image_opa((lv_obj_t *)var, (lv_opa_t)value, 0);
}

static void set_hero_group_y(int32_t hero_y)
{
    int32_t dy = hero_y - CURTAIN_Y_SHOWN;
    bool has_cjk = (diagnostics.font_result == FONT_PACK_OK);
    lv_obj_set_y(hero_card, hero_y);
    lv_obj_set_y(hero_rim, 5 + dy);
    lv_obj_set_y(cover_glow, 9 + dy);
    lv_obj_set_y(cover_progress_arc, 7 + dy);
    lv_obj_set_y(cover, 11 + dy);
    lv_obj_set_y(track_title, (has_cjk ? 10 : 15) + dy);
    lv_obj_set_y(track_artist, (has_cjk ? 44 : 49) + dy);
    lv_obj_set_y(lyric_preview, (has_cjk ? 78 : 80) + dy);
}

static void set_hero_group_opa(lv_opa_t opa)
{
    lv_obj_set_style_opa(hero_card, opa, 0);
    lv_obj_set_style_opa(hero_rim, opa, 0);
    lv_obj_set_style_opa(cover_glow, opa, 0);
    lv_obj_set_style_opa(cover_progress_arc, opa, 0);
    lv_obj_set_style_opa(cover, opa, 0);
    lv_obj_set_style_opa(track_title, opa, 0);
    lv_obj_set_style_opa(track_artist, opa, 0);
    lv_obj_set_style_opa(lyric_preview, opa, 0);
}

static void anim_set_hero_y(void *var, int32_t value)
{
    (void)var;
    set_hero_group_y(value);
}

static void toast_hide_anim_ready(lv_anim_t *anim)
{
    (void)anim;
    if (toast_pill != NULL) {
        lv_obj_add_flag(toast_pill, LV_OBJ_FLAG_HIDDEN);
    }
    toast_active = false;
    toast_hiding = false;
    if (toast_hud_active) {
        display_hud_hide();
        toast_hud_active = false;
    }
}

static void ambient_controls_hide_anim_ready(lv_anim_t *anim)
{
    (void)anim;
    if (ambient_controls != NULL) {
        lv_obj_add_flag(ambient_controls, LV_OBJ_FLAG_HIDDEN);
    }
    ambient_controls_visible = false;
    ambient_controls_hiding = false;
}

static void start_eased_anim(void *var, lv_anim_exec_xcb_t exec_cb,
                             int32_t start, int32_t end, uint32_t duration_ms,
                             lv_anim_completed_cb_t completed_cb)
{
    lv_anim_t anim;
    lv_anim_init(&anim);
    lv_anim_set_var(&anim, var);
    lv_anim_set_exec_cb(&anim, exec_cb);
    lv_anim_set_values(&anim, start, end);
    lv_anim_set_duration(&anim, duration_ms);
    lv_anim_set_path_cb(&anim, lv_anim_path_ease_out);
    if (completed_cb != NULL) {
        lv_anim_set_completed_cb(&anim, completed_cb);
    }
    (void)lv_anim_start(&anim);
}

static void hide_toast_immediate(void)
{
    if (toast_active || toast_hiding) {
        if (toast_pill != NULL) {
            lv_anim_delete(toast_pill, NULL);
            lv_obj_add_flag(toast_pill, LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_y(toast_pill, TOAST_Y_SHOWN);
            lv_obj_set_style_opa(toast_pill, LV_OPA_COVER, 0);
        }
        toast_active = false;
        toast_hiding = false;
    }
    if (toast_hud_active) {
        display_hud_hide();
        toast_hud_active = false;
    }
}

static void set_text(lv_obj_t *object, const char *text);

static void render_hud_level_strip(int32_t level_0_100)
{
    uint16_t *hud = display_hud_buffer();
    uint32_t fill_w;
    uint32_t phys_bar_y = DISPLAY_HUD_HEIGHT - HUD_BAR_Y - HUD_BAR_H;
    uint32_t phys_groove_x = DISPLAY_HUD_WIDTH - HUD_BAR_X - HUD_BAR_W;

    if (hud == NULL) {
        return;
    }
    if (level_0_100 < 0) level_0_100 = 0;
    if (level_0_100 > 100) level_0_100 = 100;

    (void)display_dma2d_fill_rgb565(hud, DISPLAY_HUD_WIDTH,
                                    DISPLAY_HUD_WIDTH, DISPLAY_HUD_HEIGHT,
                                    0xFF0A121CU, 255U);
    (void)display_dma2d_fill_rgb565(hud, DISPLAY_HUD_WIDTH,
                                    DISPLAY_HUD_WIDTH, 1U,
                                    0xFF000000U | active_palette.border_tint, 255U);
    (void)display_dma2d_fill_rgb565(hud + (size_t)phys_bar_y * DISPLAY_HUD_WIDTH + phys_groove_x,
                                    DISPLAY_HUD_WIDTH, HUD_BAR_W, HUD_BAR_H,
                                    0xFF000000U | UI_TRACK_GROOVE, 255U);
    fill_w = ((uint32_t)level_0_100 * HUD_BAR_W + 50U) / 100U;
    if (fill_w > HUD_BAR_W) {
        fill_w = HUD_BAR_W;
    }
    if (fill_w > 0U) {
        uint32_t phys_fill_x = DISPLAY_WIDTH - HUD_BAR_X - fill_w;
        (void)display_dma2d_fill_rgb565(hud + (size_t)phys_bar_y * DISPLAY_HUD_WIDTH + phys_fill_x,
                                        DISPLAY_HUD_WIDTH, fill_w, HUD_BAR_H,
                                        0xFF000000U | active_palette.accent, 255U);
    }
    if (display_hud_show(HUD_SHOW_Y, HUD_SHOW_ALPHA)) {
        toast_hud_active = true;
    }
}

static void show_toast(const char *message, int32_t level_0_100, uint32_t duration_ms)
{
    bool already_visible;
    if (!initialized || toast_pill == NULL || toast_label == NULL ||
        message == NULL || message[0] == '\0' ||
        boot_active || !display_backlight_enabled()) {
        return;
    }
    if (duration_ms == 0U) {
        duration_ms = TOAST_DEFAULT_MS;
    }
    already_visible = toast_active && !toast_hiding &&
                      !lv_obj_has_flag(toast_pill, LV_OBJ_FLAG_HIDDEN);
    set_text(toast_label, message);
    lv_anim_delete(toast_pill, NULL);
    lv_obj_remove_flag(toast_pill, LV_OBJ_FLAG_HIDDEN);
    toast_active = true;
    toast_hiding = false;
    toast_expire_ms = lv_tick_get() + duration_ms;

    if (!already_visible) {
        lv_obj_set_y(toast_pill, TOAST_Y_HIDDEN);
        lv_obj_set_style_opa(toast_pill, LV_OPA_TRANSP, 0);
        start_eased_anim(toast_pill, anim_set_y, TOAST_Y_HIDDEN, TOAST_Y_SHOWN,
                         TOAST_ANIM_MS, NULL);
        start_eased_anim(toast_pill, anim_set_opa, LV_OPA_TRANSP, LV_OPA_COVER,
                         TOAST_ANIM_MS, NULL);
    } else {
        lv_obj_set_y(toast_pill, TOAST_Y_SHOWN);
        lv_obj_set_style_opa(toast_pill, LV_OPA_COVER, 0);
    }

    if (level_0_100 >= 0) {
        render_hud_level_strip(level_0_100);
    } else if (toast_hud_active) {
        display_hud_hide();
        toast_hud_active = false;
    }
}

static void step_toast(uint32_t now_ms)
{
    if (!toast_active || toast_hiding) {
        return;
    }
    if ((int32_t)(now_ms - toast_expire_ms) >= 0) {
        toast_hiding = true;
        if (toast_hud_active) {
            display_hud_hide();
            toast_hud_active = false;
        }
        lv_anim_delete(toast_pill, NULL);
        start_eased_anim(toast_pill, anim_set_y, TOAST_Y_SHOWN, TOAST_Y_HIDDEN,
                         TOAST_ANIM_MS, NULL);
        start_eased_anim(toast_pill, anim_set_opa, LV_OPA_COVER, LV_OPA_TRANSP,
                         TOAST_ANIM_MS, toast_hide_anim_ready);
    }
}

static void hide_ambient_controls_immediate(void)
{
    if (ambient_controls != NULL) {
        lv_anim_delete(ambient_controls, NULL);
        lv_obj_add_flag(ambient_controls, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_opa(ambient_controls, LV_OPA_COVER, 0);
    }
    ambient_controls_visible = false;
    ambient_controls_hiding = false;
}

static void show_ambient_controls(void)
{
    bool already_shown;
    if (!initialized || ambient_controls == NULL ||
        boot_active || active_screen != SCREEN_AMBIENT || !display_backlight_enabled()) {
        return;
    }
    already_shown = ambient_controls_visible && !ambient_controls_hiding &&
                    !lv_obj_has_flag(ambient_controls, LV_OBJ_FLAG_HIDDEN);
    {
        lv_opa_t start_opa = ambient_controls_hiding
                                 ? lv_obj_get_style_opa(ambient_controls, 0)
                                 : LV_OPA_TRANSP;
        lv_anim_delete(ambient_controls, NULL);
        lv_obj_remove_flag(ambient_controls, LV_OBJ_FLAG_HIDDEN);
        ambient_controls_visible = true;
        ambient_controls_hiding = false;
        ambient_controls_expire_ms = lv_tick_get() + AMBIENT_CONTROLS_TIMEOUT_MS;
        if (!already_shown) {
            lv_obj_set_style_opa(ambient_controls, start_opa, 0);
            start_eased_anim(ambient_controls, anim_set_opa, start_opa, LV_OPA_COVER,
                             AMBIENT_CONTROLS_FADE_IN_MS, NULL);
        } else {
            lv_obj_set_style_opa(ambient_controls, LV_OPA_COVER, 0);
        }
    }
}

static void step_ambient_controls(uint32_t now_ms)
{
    if (!ambient_controls_visible || ambient_controls_hiding ||
        active_screen != SCREEN_AMBIENT) {
        return;
    }
    if ((int32_t)(now_ms - ambient_controls_expire_ms) >= 0) {
        ambient_controls_hiding = true;
        lv_anim_delete(ambient_controls, NULL);
        start_eased_anim(ambient_controls, anim_set_opa, LV_OPA_COVER, LV_OPA_TRANSP,
                         AMBIENT_CONTROLS_FADE_OUT_MS, ambient_controls_hide_anim_ready);
    }
}

static void set_layer0_alpha(uint8_t alpha)
{
    if (alpha != screen_layer0_alpha) {
        if (display_set_alpha(alpha)) {
            screen_layer0_alpha = alpha;
        }
    }
}

static void set_backlight_enabled(bool on)
{
    display_set_backlight(on);
    prev_backlight_enabled = display_backlight_enabled();
}

static void start_screen_dim(uint32_t now)
{
    if (!display_backlight_enabled() || screen_fade_state == SCREEN_FADE_DIMMING) {
        return;
    }
    hide_toast_immediate();
    screen_fade_state = SCREEN_FADE_DIMMING;
    screen_fade_start_ms = now;
    screen_fade_from_alpha = screen_layer0_alpha;
}

static void cancel_screen_dim(void)
{
    if (screen_fade_state == SCREEN_FADE_DIMMING) {
        screen_fade_state = SCREEN_FADE_IDLE;
        set_layer0_alpha(SCREEN_ALPHA_FULL);
    }
}

static void wake_screen_fade(uint32_t now, bool swallow_touch)
{
    reset_gesture_state();
    set_layer0_alpha(SCREEN_ALPHA_DIM);
    set_backlight_enabled(true);
    screen_fade_state = SCREEN_FADE_WAKING;
    screen_fade_start_ms = now;
    screen_fade_from_alpha = screen_layer0_alpha;
    last_activity_ms = now;
    swallow_wake_touch = swallow_touch;
}

static void step_screen_fade(uint32_t now)
{
    if (!display_backlight_enabled()) {
        screen_fade_state = SCREEN_FADE_IDLE;
        swallow_wake_touch = false;
        hide_toast_immediate();
        return;
    }

    if (screen_fade_state == SCREEN_FADE_DIMMING) {
        uint32_t elapsed = now - screen_fade_start_ms;
        if (elapsed >= SCREEN_DIM_OUT_MS) {
            hide_toast_immediate();
            reset_gesture_state();
            set_layer0_alpha(SCREEN_ALPHA_DIM);
            set_backlight_enabled(false);
            swallow_wake_touch = false;
            screen_fade_state = SCREEN_FADE_IDLE;
        } else {
            uint32_t span = screen_fade_from_alpha > SCREEN_ALPHA_DIM
                                ? (uint32_t)(screen_fade_from_alpha - SCREEN_ALPHA_DIM)
                                : 0U;
            uint8_t next_alpha = (uint8_t)(screen_fade_from_alpha -
                                           (span * elapsed) / SCREEN_DIM_OUT_MS);
            set_layer0_alpha(next_alpha);
        }
        return;
    }

    if (screen_fade_state == SCREEN_FADE_WAKING) {
        uint32_t elapsed = now - screen_fade_start_ms;
        if (elapsed >= SCREEN_FADE_IN_MS) {
            set_layer0_alpha(SCREEN_ALPHA_FULL);
            screen_fade_state = SCREEN_FADE_IDLE;
        } else {
            uint32_t span = SCREEN_ALPHA_FULL > screen_fade_from_alpha
                                ? (uint32_t)(SCREEN_ALPHA_FULL - screen_fade_from_alpha)
                                : 0U;
            uint8_t next_alpha = (uint8_t)(screen_fade_from_alpha +
                                           (span * elapsed) / SCREEN_FADE_IN_MS);
            set_layer0_alpha(next_alpha);
        }
        return;
    }

    /* Recover if Layer 0 alpha is still dimmed while awake and idle. */
    if (screen_layer0_alpha < SCREEN_ALPHA_FULL) {
        screen_fade_state = SCREEN_FADE_WAKING;
        screen_fade_start_ms = now;
        screen_fade_from_alpha = screen_layer0_alpha;
        last_activity_ms = now;
    }
}

static void flush(lv_display_t *display, const lv_area_t *area, uint8_t *pixels)
{
    bool is_last = lv_display_flush_is_last(display);
#if DISPLAY_RENDER_MODE_DIRECT
    (void)area;
    if (is_last) {
        uint32_t fb_index = ((const uint16_t *)pixels == display_framebuffer(1U)) ? 1U : 0U;
        if (!display_present_framebuffer(fb_index)) {
            diagnostics.fault = 1;
        }
    }
#else
    if (!display_flush_ex(area->x1, area->y1, area->x2, area->y2,
                          (const uint16_t *)pixels, is_last)) {
        diagnostics.fault = 1;
    }
#endif
    lv_display_flush_ready(display);
}

static bool slider_is_pressed(void)
{
    return (seek_slider != NULL && lv_obj_has_state(seek_slider, LV_STATE_PRESSED)) ||
           (volume_slider != NULL && lv_obj_has_state(volume_slider, LV_STATE_PRESSED));
}

static bool eq_curve_is_pressed(void)
{
    return active_curtain == CURTAIN_AUDIO &&
           audio_eq_curve_view &&
           eq_curve_panel != NULL &&
           (eq_curve_active_band >= 0 || lv_obj_has_state(eq_curve_panel, LV_STATE_PRESSED));
}

static bool point_in_eq_curve(int16_t x, int16_t y)
{
    lv_area_t area;
    if (active_curtain != CURTAIN_AUDIO || !audio_eq_curve_view || eq_curve_panel == NULL) {
        return false;
    }
    lv_obj_get_coords(eq_curve_panel, &area);
    return x >= area.x1 && x <= area.x2 && y >= area.y1 && y <= area.y2;
}

static bool gesture_event_consumed(UiGestureEvent event, int16_t start_x, int16_t start_y)
{
    if (boot_active) {
        return false;
    }
    if (active_screen == SCREEN_AMBIENT) {
        return event == UI_GESTURE_SWIPE_LEFT ||
               event == UI_GESTURE_SWIPE_RIGHT ||
               event == UI_GESTURE_SWIPE_UP;
    }
    if (active_screen != SCREEN_NOW) {
        return false;
    }
    if (slider_drag_active || slider_is_pressed() || eq_curve_is_pressed() ||
        point_in_eq_curve(start_x, start_y)) {
        return false;
    }
    if (start_y < NOW_UPPER_DECK_MIN_Y || start_y > NOW_UPPER_DECK_MAX_Y) {
        return false;
    }
    return event == UI_GESTURE_SWIPE_LEFT ||
           event == UI_GESTURE_SWIPE_RIGHT ||
           event == UI_GESTURE_SWIPE_UP ||
           event == UI_GESTURE_SWIPE_DOWN;
}

static bool handle_gesture_long_press(int16_t start_x, int16_t start_y)
{
    lv_area_t list_area;
    uint32_t i;
    if (boot_active || active_screen != SCREEN_LIBRARY || track_list == NULL) {
        return false;
    }
    lv_obj_get_content_coords(track_list, &list_area);
    if (start_x < list_area.x1 || start_x > list_area.x2 ||
        start_y < list_area.y1 || start_y > list_area.y2) {
        return false;
    }
    for (i = 0U; i < UI_LIST_POOL_SLOTS; ++i) {
        lv_area_t row_area;
        if (!list_slots[i].active || list_slots[i].item.kind != ROW_KIND_TRACK ||
            list_slots[i].item.track_hash == 0ULL || list_slots[i].entry == NULL) {
            continue;
        }
        lv_obj_get_coords(list_slots[i].entry, &row_area);
        if (start_x >= row_area.x1 && start_x <= row_area.x2 &&
            start_y >= row_area.y1 && start_y <= row_area.y2) {
            pending_long_press_fav_hash = list_slots[i].item.track_hash;
            return true;
        }
    }
    return false;
}

static void touch_read(lv_indev_t *device, lv_indev_data_t *data)
{
    DisplayTouch raw = {0};
    DisplayTouch gesture_sample;
    UiGestureOutput gout;
    uint32_t now = lv_tick_get();
    bool allow_edge_vol;
    if (!display_touch(&raw)) {
        diagnostics.fault = 2;
    }
    if (ota_ui_active) {
        reset_gesture_state();
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }
    if (!display_backlight_enabled()) {
        reset_gesture_state();
        if (raw.pressed) {
            wake_screen_fade(now, true);
        }
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }
    if (swallow_wake_touch) {
        last_activity_ms = now;
        reset_gesture_state();
        if (!raw.pressed) {
            swallow_wake_touch = false;
        }
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }
    /* Release packets have no coordinates; LVGL retains the last valid point. */
    if (raw.pressed) {
        last_activity_ms = now;
        if (screen_fade_state == SCREEN_FADE_DIMMING) {
            cancel_screen_dim();
            reset_gesture_state();
            swallow_wake_touch = true;
            data->state = LV_INDEV_STATE_RELEASED;
            return;
        }
    }

    if (slider_is_pressed() || eq_curve_is_pressed() ||
        (raw.pressed && !gesture_tracker.active &&
         point_in_eq_curve((int16_t)raw.x, (int16_t)raw.y))) {
        slider_drag_active = true;
    }

    allow_edge_vol = !boot_active &&
                     (active_screen == SCREEN_NOW || active_screen == SCREEN_AMBIENT) &&
                     !slider_drag_active;
    /* Mask raw FT5336 GEST_ID until transposed+180-deg sensor axes are bench-verified;
     * logical-coordinate (dx, dy, dt_ms) tracking drives all UI swipes. */
    gesture_sample = raw;
    gesture_sample.gesture = DISPLAY_GESTURE_NONE;
    ui_gesture_update(&gesture_tracker, &gesture_sample, now, allow_edge_vol, &gout);

    if (gout.edge_volume_delta != 0) {
        pending_edge_vol_delta += (int32_t)gout.edge_volume_delta;
    }

    if (gout.event == UI_GESTURE_LONG_PRESS) {
        if (!slider_drag_active && handle_gesture_long_press(gout.start_x, gout.start_y)) {
            suppress_click_until_release = true;
            lv_indev_wait_release(device);
            data->state = LV_INDEV_STATE_RELEASED;
            return;
        }
    }

    if (suppress_click_until_release) {
        if (!raw.pressed) {
            suppress_click_until_release = false;
            slider_drag_active = false;
        }
        lv_indev_wait_release(device);
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }

    if (gout.consume_click) {
        bool consumed = false;
        if (gesture_tracker.dragging_edge_vol || (gout.event == UI_GESTURE_NONE && !raw.pressed)) {
            consumed = true;
            if (raw.pressed) {
                suppress_click_until_release = true;
            }
        } else if (gesture_event_consumed(gout.event, gout.start_x, gout.start_y)) {
            pending_gesture_event = gout.event;
            pending_gesture_start_y = gout.start_y;
            consumed = true;
        }
        if (consumed) {
            if (!raw.pressed) {
                slider_drag_active = false;
            }
            lv_indev_wait_release(device);
            data->state = LV_INDEV_STATE_RELEASED;
            return;
        }
    }

    if (raw.pressed) {
        data->point.x = gout.smooth_x;
        data->point.y = gout.smooth_y;
    } else {
        slider_drag_active = false;
    }
    data->state = raw.pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

static lv_obj_t *label(lv_obj_t *parent, int32_t x, int32_t y, int32_t width, int32_t height,
                       const char *text, const lv_font_t *font)
{
    lv_obj_t *object = lv_label_create(parent);
    int32_t font_h = lv_font_get_line_height(font);
    lv_obj_set_pos(object, x, y);
    lv_obj_set_size(object, width, height);
    if (font_h > height) {
        int32_t top_trim = (font_h - height) / 2;
        int32_t bottom_trim = (font_h - height) - top_trim;
        lv_obj_set_style_pad_top(object, -top_trim, 0);
        lv_obj_set_style_pad_bottom(object, -bottom_trim, 0);
    }
    lv_obj_set_style_text_font(object, font, 0);
    lv_obj_set_style_text_color(object, lv_color_hex(UI_TEXT_PRIMARY), 0);
    lv_obj_set_style_anim_duration(object, lv_anim_speed(62), 0);
    lv_label_set_long_mode(object, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_label_set_text(object, text);
    return object;
}

static void style_glass_button(lv_obj_t *object, const lv_font_t *font, int32_t radius)
{
    lv_obj_t *caption = lv_obj_get_child(object, 0);
    lv_obj_set_style_radius(object, radius, 0);
    lv_obj_set_style_bg_color(object, lv_color_hex(UI_BTN_BG), LV_STATE_DEFAULT);
    lv_obj_set_style_bg_opa(object, LV_OPA_COVER, LV_STATE_DEFAULT);
    lv_obj_set_style_border_width(object, 1, LV_STATE_DEFAULT);
    lv_obj_set_style_border_color(object, lv_color_hex(UI_BTN_BORDER), LV_STATE_DEFAULT);
    lv_obj_set_style_border_opa(object, LV_OPA_COVER, LV_STATE_DEFAULT);
    lv_obj_set_style_shadow_width(object, 0, LV_STATE_DEFAULT);
    lv_obj_set_style_bg_color(object, lv_color_hex(UI_BTN_PRESSED), LV_STATE_PRESSED);
    lv_obj_set_style_border_color(object, lv_color_hex(active_palette.accent), LV_STATE_PRESSED);
    lv_obj_set_style_bg_color(object, lv_color_hex(UI_BTN_DISABLED_BG), LV_STATE_DISABLED);
    lv_obj_set_style_bg_opa(object, LV_OPA_COVER, LV_STATE_DISABLED);
    lv_obj_set_style_border_color(object, lv_color_hex(UI_BTN_DISABLED_BD), LV_STATE_DISABLED);
    lv_obj_set_style_text_color(object, lv_color_hex(UI_BTN_DISABLED_TXT), LV_STATE_DISABLED);
    lv_obj_set_style_opa(object, LV_OPA_COVER, LV_STATE_DISABLED);
    lv_obj_set_style_color_filter_opa(object, LV_OPA_TRANSP, LV_STATE_DISABLED);
    if (caption != NULL) {
        if (font != NULL) {
            lv_obj_set_style_text_font(caption, font, 0);
        }
        lv_obj_set_style_text_color(caption, lv_color_hex(0xD2E1F0U), LV_STATE_DEFAULT);
        lv_obj_set_style_text_color(caption, lv_color_hex(UI_BTN_DISABLED_TXT), LV_STATE_DISABLED);
        lv_obj_set_style_color_filter_opa(caption, LV_OPA_TRANSP, LV_STATE_DISABLED);
    }
}

static lv_obj_t *button(lv_obj_t *parent, int32_t x, int32_t y, int32_t width, int32_t height,
                        const char *text, lv_event_cb_t callback, void *context)
{
    lv_obj_t *object = lv_button_create(parent);
    lv_obj_t *caption;
    lv_obj_set_pos(object, x, y);
    lv_obj_set_size(object, width, height);
    lv_obj_set_style_pad_hor(object, 4, 0);
    lv_obj_set_style_pad_ver(object, 0, 0);
    caption = lv_label_create(object);
    lv_label_set_text(caption, text);
    lv_obj_center(caption);
    style_glass_button(object, &lv_font_montserrat_14, 10);
    lv_obj_add_event_cb(object, callback, LV_EVENT_CLICKED, context);
    return object;
}

static void style_glass_panel(lv_obj_t *panel, uint32_t top_hex, uint32_t bot_hex,
                              uint32_t border_hex, int32_t radius)
{
    lv_obj_set_style_pad_all(panel, 0, 0);
    lv_obj_set_style_radius(panel, radius, 0);
    lv_obj_set_style_bg_color(panel, lv_color_hex(top_hex), 0);
    lv_obj_set_style_bg_grad_color(panel, lv_color_hex(bot_hex), 0);
    lv_obj_set_style_bg_grad_dir(panel, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(panel, 1, 0);
    lv_obj_set_style_border_color(panel, lv_color_hex(border_hex), 0);
    lv_obj_set_style_border_opa(panel, 200, 0);
    lv_obj_set_style_shadow_width(panel, 0, 0);
    lv_obj_remove_flag(panel, LV_OBJ_FLAG_SCROLLABLE);
}

static void copy_utf8_clean(char *dst, size_t capacity, const char *src)
{
    size_t src_len;
    size_t pos = 0U;
    size_t max_len;
    if (dst == NULL || capacity == 0U) {
        return;
    }
    if (src == NULL) {
        dst[0] = '\0';
        return;
    }
    src_len = strlen(src);
    max_len = capacity - 1U;
    if (src_len <= max_len && text_utf8_valid(src, src_len)) {
        if (src_len != 0U) {
            memcpy(dst, src, src_len);
        }
        dst[src_len] = '\0';
        return;
    }
    while (pos < src_len && pos < max_len) {
        unsigned char lead = (unsigned char)src[pos];
        size_t char_len = lead < 0x80U ? 1U :
                          (lead >= 0xC2U && lead <= 0xDFU) ? 2U :
                          (lead >= 0xE0U && lead <= 0xEFU) ? 3U :
                          (lead >= 0xF0U && lead <= 0xF4U) ? 4U : 0U;
        if (char_len == 0U || pos + char_len > src_len || pos + char_len > max_len ||
            !text_utf8_valid(src + pos, char_len)) {
            break;
        }
        pos += char_len;
    }
    if (pos != 0U) {
        memcpy(dst, src, pos);
    }
    dst[pos] = '\0';
}

static void set_button_text(lv_obj_t *object, const char *text)
{
    lv_obj_t *caption = lv_obj_get_child(object, 0);
    if (strcmp(lv_label_get_text(caption), text) != 0) {
        lv_label_set_text(caption, text);
    }
}

static void set_button_accent(lv_obj_t *object, bool highlighted)
{
    lv_obj_t *caption = lv_obj_get_child(object, 0);
    if (highlighted) {
        lv_obj_set_style_bg_color(object, lv_color_hex(active_palette.accent_deep), LV_STATE_DEFAULT);
        lv_obj_set_style_bg_grad_color(object, lv_color_hex(active_palette.accent), LV_STATE_DEFAULT);
        lv_obj_set_style_bg_grad_dir(object, LV_GRAD_DIR_HOR, LV_STATE_DEFAULT);
        lv_obj_set_style_border_color(object, lv_color_hex(active_palette.accent_glow), LV_STATE_DEFAULT);
        lv_obj_set_style_border_opa(object, 160, LV_STATE_DEFAULT);
        lv_obj_set_style_text_color(caption, lv_color_hex(active_palette.on_accent), LV_STATE_DEFAULT);
    } else {
        lv_obj_set_style_bg_color(object, lv_color_hex(UI_BTN_BG), LV_STATE_DEFAULT);
        lv_obj_set_style_bg_grad_dir(object, LV_GRAD_DIR_NONE, LV_STATE_DEFAULT);
        lv_obj_set_style_border_color(object, lv_color_hex(UI_BTN_BORDER), LV_STATE_DEFAULT);
        lv_obj_set_style_border_opa(object, LV_OPA_COVER, LV_STATE_DEFAULT);
        lv_obj_set_style_text_color(caption, lv_color_hex(0xD2E1F0U), LV_STATE_DEFAULT);
    }
}

static void set_button_warm(lv_obj_t *object, bool active)
{
    lv_obj_t *caption = lv_obj_get_child(object, 0);
    if (active) {
        lv_obj_set_style_bg_color(object, lv_color_hex(UI_GOLD_BG), LV_STATE_DEFAULT);
        lv_obj_set_style_bg_grad_dir(object, LV_GRAD_DIR_NONE, LV_STATE_DEFAULT);
        lv_obj_set_style_border_color(object, lv_color_hex(UI_GOLD_BORDER), LV_STATE_DEFAULT);
        lv_obj_set_style_border_opa(object, LV_OPA_COVER, LV_STATE_DEFAULT);
        lv_obj_set_style_text_color(caption, lv_color_hex(UI_GOLD_TEXT), LV_STATE_DEFAULT);
    } else {
        set_button_accent(object, false);
    }
}

static void set_button_alert(lv_obj_t *object, bool active)
{
    lv_obj_t *caption = lv_obj_get_child(object, 0);
    if (active) {
        lv_obj_set_style_bg_color(object, lv_color_hex(UI_CORAL_BG), LV_STATE_DEFAULT);
        lv_obj_set_style_bg_grad_dir(object, LV_GRAD_DIR_NONE, LV_STATE_DEFAULT);
        lv_obj_set_style_border_color(object, lv_color_hex(UI_CORAL_BORDER), LV_STATE_DEFAULT);
        lv_obj_set_style_border_opa(object, LV_OPA_COVER, LV_STATE_DEFAULT);
        lv_obj_set_style_text_color(caption, lv_color_hex(UI_CORAL_TEXT), LV_STATE_DEFAULT);
    } else {
        set_button_accent(object, false);
    }
}

static void style_hero_play_button(void)
{
    lv_obj_t *caption;
    if (play_button == NULL) {
        return;
    }
    caption = lv_obj_get_child(play_button, 0);
    lv_obj_set_style_radius(play_button, 19, 0);
    lv_obj_set_style_bg_color(play_button, lv_color_hex(active_palette.accent_deep), LV_STATE_DEFAULT);
    lv_obj_set_style_bg_grad_color(play_button, lv_color_hex(active_palette.accent), LV_STATE_DEFAULT);
    lv_obj_set_style_bg_grad_dir(play_button, LV_GRAD_DIR_HOR, LV_STATE_DEFAULT);
    lv_obj_set_style_border_width(play_button, 1, LV_STATE_DEFAULT);
    lv_obj_set_style_border_color(play_button, lv_color_hex(active_palette.accent_glow), LV_STATE_DEFAULT);
    lv_obj_set_style_border_opa(play_button, 180, LV_STATE_DEFAULT);
    lv_obj_set_style_shadow_width(play_button, 14, LV_STATE_DEFAULT);
    lv_obj_set_style_shadow_spread(play_button, 1, LV_STATE_DEFAULT);
    lv_obj_set_style_shadow_color(play_button, lv_color_hex(active_palette.accent), LV_STATE_DEFAULT);
    lv_obj_set_style_shadow_opa(play_button, 105, LV_STATE_DEFAULT);
    lv_obj_set_style_bg_color(play_button, lv_color_hex(active_palette.accent_glow), LV_STATE_PRESSED);
    lv_obj_set_style_bg_grad_dir(play_button, LV_GRAD_DIR_NONE, LV_STATE_PRESSED);
    lv_obj_set_style_bg_color(play_button, lv_color_hex(UI_BTN_DISABLED_BG), LV_STATE_DISABLED);
    lv_obj_set_style_bg_grad_dir(play_button, LV_GRAD_DIR_NONE, LV_STATE_DISABLED);
    lv_obj_set_style_border_color(play_button, lv_color_hex(UI_BTN_DISABLED_BD), LV_STATE_DISABLED);
    lv_obj_set_style_shadow_width(play_button, 0, LV_STATE_DISABLED);
    lv_obj_set_style_color_filter_opa(play_button, LV_OPA_TRANSP, LV_STATE_DISABLED);
    if (caption != NULL) {
        lv_obj_set_style_text_font(caption, &lv_font_montserrat_20, 0);
        lv_obj_set_style_text_color(caption, lv_color_hex(active_palette.on_accent), LV_STATE_DEFAULT);
        lv_obj_set_style_text_color(caption, lv_color_hex(UI_BTN_DISABLED_TXT), LV_STATE_DISABLED);
        lv_obj_set_style_color_filter_opa(caption, LV_OPA_TRANSP, LV_STATE_DISABLED);
    }
}

static void style_transport_press_feedback(lv_obj_t *btn)
{
    if (btn == NULL) {
        return;
    }
    lv_obj_set_style_transform_pivot_x(btn, LV_PCT(50), 0);
    lv_obj_set_style_transform_pivot_y(btn, LV_PCT(50), 0);
    lv_obj_set_style_transform_scale(btn, 243, LV_STATE_PRESSED);
    lv_obj_set_style_shadow_width(btn, 14, LV_STATE_PRESSED);
    lv_obj_set_style_shadow_color(btn, lv_color_hex(active_palette.accent), LV_STATE_PRESSED);
    lv_obj_set_style_shadow_opa(btn, 180, LV_STATE_PRESSED);
}

static void update_tab_accents(void);
static void apply_curtains(void);

static void apply_dynamic_palette(const UiArtworkPalette *palette)
{
    uint32_t i;
    if (palette != NULL) {
        active_palette = *palette;
    } else {
        ui_artwork_default_palette(&active_palette);
    }
    if (now_view == NULL) {
        return;
    }
    lv_obj_set_style_bg_color(now_view, lv_color_hex(active_palette.surface_deep), 0);
    lv_obj_set_style_bg_grad_dir(now_view, LV_GRAD_DIR_NONE, 0);

    if (hero_card != NULL) {
        style_glass_panel(hero_card, active_palette.surface_tint, UI_CARD_BOT,
                          active_palette.border_tint, 14);
    }
    if (hero_rim != NULL) {
        lv_obj_set_style_bg_color(hero_rim, lv_color_hex(active_palette.accent_glow), 0);
    }
    if (deck_rim != NULL) {
        lv_obj_set_style_bg_color(deck_rim, lv_color_hex(active_palette.accent_glow), 0);
    }
    if (cover_glow != NULL) {
        uint32_t frame_bg = cover_pixels != NULL ? active_palette.surface_tint : 0x101B27U;
        lv_obj_set_style_bg_color(cover_glow, lv_color_hex(frame_bg), 0);
        lv_obj_set_style_border_color(cover_glow, lv_color_hex(active_palette.accent), 0);
        lv_obj_set_style_shadow_color(cover_glow, lv_color_hex(active_palette.accent), 0);
        lv_obj_set_style_shadow_opa(cover_glow, active_palette.valid ? 115 : 80, 0);
    }
    if (cover_progress_arc != NULL) {
        lv_obj_set_style_arc_color(cover_progress_arc, lv_color_hex(active_palette.accent),
                                   LV_PART_INDICATOR);
    }
    if (hero_codec_badge != NULL) {
        lv_obj_set_style_bg_color(hero_codec_badge, lv_color_hex(active_palette.surface_deep), 0);
        lv_obj_set_style_border_color(hero_codec_badge, lv_color_hex(active_palette.border_tint), 0);
        lv_obj_set_style_text_color(hero_codec_badge, lv_color_hex(active_palette.accent_glow), 0);
    }
    if (lyric_preview != NULL) {
        lv_obj_set_style_text_color(lyric_preview, lv_color_hex(active_palette.accent_glow), 0);
    }
    if (seek_slider != NULL) {
        lv_obj_set_style_bg_color(seek_slider, lv_color_hex(active_palette.accent_deep), LV_PART_INDICATOR);
        lv_obj_set_style_bg_grad_color(seek_slider, lv_color_hex(active_palette.accent_glow), LV_PART_INDICATOR);
        lv_obj_set_style_bg_grad_dir(seek_slider, LV_GRAD_DIR_HOR, LV_PART_INDICATOR);
        lv_obj_set_style_border_color(seek_slider, lv_color_hex(active_palette.accent), LV_PART_KNOB);
        lv_obj_set_style_shadow_color(seek_slider, lv_color_hex(active_palette.accent), LV_PART_KNOB);
    }
    if (volume_slider != NULL) {
        lv_obj_set_style_bg_color(volume_slider, lv_color_hex(active_palette.accent_deep), LV_PART_INDICATOR);
        lv_obj_set_style_bg_grad_color(volume_slider, lv_color_hex(active_palette.accent), LV_PART_INDICATOR);
        lv_obj_set_style_bg_grad_dir(volume_slider, LV_GRAD_DIR_HOR, LV_PART_INDICATOR);
        lv_obj_set_style_border_color(volume_slider, lv_color_hex(active_palette.accent), LV_PART_KNOB);
    }
    style_hero_play_button();
    style_transport_press_feedback(play_button);
    style_transport_press_feedback(previous_button);
    style_transport_press_feedback(next_button);
    if (toast_pill != NULL) {
        lv_obj_set_style_border_color(toast_pill, lv_color_hex(active_palette.accent), 0);
    }
    if (ambient_view != NULL) {
        lv_obj_set_style_bg_color(ambient_view, lv_color_hex(active_palette.surface_deep), 0);
        lv_obj_set_style_bg_grad_dir(ambient_view, LV_GRAD_DIR_NONE, 0);
    }
    if (ambient_cover_glow != NULL) {
        uint32_t frame_bg = cover_pixels != NULL ? active_palette.surface_tint : 0x101B27U;
        lv_obj_set_style_bg_color(ambient_cover_glow, lv_color_hex(frame_bg), 0);
        lv_obj_set_style_border_color(ambient_cover_glow, lv_color_hex(active_palette.accent), 0);
        lv_obj_set_style_shadow_color(ambient_cover_glow, lv_color_hex(active_palette.accent), 0);
        lv_obj_set_style_shadow_opa(ambient_cover_glow, active_palette.valid ? 125 : 90, 0);
    }
    if (ambient_progress_arc != NULL) {
        lv_obj_set_style_arc_color(ambient_progress_arc, lv_color_hex(active_palette.accent),
                                   LV_PART_INDICATOR);
    }
    if (ambient_codec_pill != NULL) {
        lv_obj_set_style_bg_color(ambient_codec_pill, lv_color_hex(active_palette.surface_deep), 0);
        lv_obj_set_style_border_color(ambient_codec_pill, lv_color_hex(active_palette.border_tint), 0);
        lv_obj_set_style_text_color(ambient_codec_pill, lv_color_hex(active_palette.accent_glow), 0);
    }
    if (ambient_lyric_curr != NULL) {
        lv_obj_set_style_text_color(ambient_lyric_curr, lv_color_hex(active_palette.accent_glow), 0);
    }
    if (ambient_progress_bar != NULL) {
        lv_obj_set_style_bg_color(ambient_progress_bar, lv_color_hex(active_palette.accent_deep),
                                  LV_PART_INDICATOR);
        lv_obj_set_style_bg_grad_color(ambient_progress_bar, lv_color_hex(active_palette.accent_glow),
                                       LV_PART_INDICATOR);
        lv_obj_set_style_bg_grad_dir(ambient_progress_bar, LV_GRAD_DIR_HOR, LV_PART_INDICATOR);
    }
    if (ambient_controls != NULL) {
        lv_obj_set_style_border_color(ambient_controls, lv_color_hex(active_palette.border_tint), 0);
    }
    if (ambient_play_btn != NULL) {
        set_button_accent(ambient_play_btn, true);
        style_transport_press_feedback(ambient_play_btn);
    }
    style_transport_press_feedback(ambient_prev_btn);
    style_transport_press_feedback(ambient_next_btn);
    if (ambient_standby_group != NULL && drawn_standby_accent_hex != active_palette.accent_glow) {
        uint32_t d;
        uint32_t s;
        drawn_standby_accent_hex = active_palette.accent_glow;
        for (d = 0U; d < 4U; ++d) {
            for (s = 0U; s < 7U; ++s) {
                if (ambient_standby_segs[d][s] != NULL &&
                    lv_obj_get_style_bg_opa(ambient_standby_segs[d][s], 0) == LV_OPA_COVER) {
                    lv_obj_set_style_bg_color(ambient_standby_segs[d][s],
                                              lv_color_hex(active_palette.accent_glow), 0);
                }
            }
        }
        for (d = 0U; d < 2U; ++d) {
            if (ambient_standby_colons[d] != NULL) {
                lv_obj_set_style_bg_color(ambient_standby_colons[d],
                                          lv_color_hex(active_palette.accent_glow), 0);
            }
        }
        if (ambient_standby_alarm != NULL &&
            alarm_clock.cfg.enabled &&
            alarm_clock_state(&alarm_clock) != ALARM_STATE_SNOOZED) {
            lv_obj_set_style_border_color(ambient_standby_alarm,
                                          lv_color_hex(active_palette.accent), 0);
            lv_obj_set_style_text_color(ambient_standby_alarm,
                                        lv_color_hex(active_palette.accent_glow), 0);
        }
    }

    if (vis_curtain != NULL) {
        lv_obj_set_style_border_color(vis_curtain, lv_color_hex(active_palette.border_tint), 0);
        if (vis_floor != NULL) {
            lv_obj_set_style_bg_color(vis_floor, lv_color_hex(active_palette.border_tint), 0);
        }
        for (i = 0U; i < SPECTRUM_BANDS; ++i) {
            if (vis_bars[i] != NULL) {
                /* Top = luminous bright glow, bottom = rich deep accent. */
                lv_obj_set_style_bg_color(vis_bars[i], lv_color_hex(active_palette.accent_glow), 0);
                lv_obj_set_style_bg_grad_color(vis_bars[i], lv_color_hex(active_palette.accent_deep), 0);
                lv_obj_set_style_bg_grad_dir(vis_bars[i], LV_GRAD_DIR_VER, 0);
            }
        }
        if (vu_bar_left != NULL) {
            lv_obj_set_style_bg_color(vu_bar_left, lv_color_hex(active_palette.accent_deep), LV_PART_INDICATOR);
            lv_obj_set_style_bg_grad_color(vu_bar_left, lv_color_hex(active_palette.accent_glow), LV_PART_INDICATOR);
        }
        if (vu_bar_right != NULL) {
            lv_obj_set_style_bg_color(vu_bar_right, lv_color_hex(active_palette.accent_deep), LV_PART_INDICATOR);
            lv_obj_set_style_bg_grad_color(vu_bar_right, lv_color_hex(active_palette.accent_glow), LV_PART_INDICATOR);
        }
        if (vis_wave_line != NULL) {
            lv_obj_set_style_line_color(vis_wave_line, lv_color_hex(active_palette.accent_glow), 0);
        }
        if (vis_mode_badge != NULL) {
            lv_obj_set_style_border_color(vis_mode_badge, lv_color_hex(active_palette.border_tint), 0);
            lv_obj_set_style_text_color(vis_mode_badge, lv_color_hex(active_palette.accent_glow), 0);
        }
        if (vu_pivot_left != NULL) {
            lv_obj_set_style_bg_color(vu_pivot_left, lv_color_hex(active_palette.accent), 0);
        }
        if (vu_pivot_right != NULL) {
            lv_obj_set_style_bg_color(vu_pivot_right, lv_color_hex(active_palette.accent), 0);
        }
    }
    if (audio_curtain != NULL) {
        lv_obj_set_style_border_color(audio_curtain, lv_color_hex(active_palette.border_tint), 0);
        if (codec_info_label != NULL) {
            lv_obj_set_style_text_color(codec_info_label, lv_color_hex(active_palette.accent_glow), 0);
        }
        if (eq_view_button != NULL) {
            set_button_accent(eq_view_button, audio_eq_curve_view);
        }
        if (eq_curve_panel != NULL) {
            lv_obj_set_style_border_color(eq_curve_panel, lv_color_hex(active_palette.border_tint), 0);
        }
        if (eq_curve_line != NULL) {
            lv_obj_set_style_line_color(eq_curve_line, lv_color_hex(active_palette.accent_glow), 0);
            drawn_eq_curve_valid = false;
        }
        if (vol_arc != NULL && drawn_vol_arc_muted != 1) {
            lv_obj_set_style_arc_color(vol_arc, lv_color_hex(active_palette.accent), LV_PART_INDICATOR);
        }
    }
    if (lyrics_curtain != NULL) {
        lv_obj_set_style_border_color(lyrics_curtain, lv_color_hex(active_palette.border_tint), 0);
        if (lyric_highlight != NULL) {
            lv_obj_set_style_bg_color(lyric_highlight, lv_color_hex(active_palette.surface_tint), 0);
            lv_obj_set_style_border_color(lyric_highlight, lv_color_hex(active_palette.border_tint), 0);
        }
        if (lyric_rail != NULL) {
            lv_obj_set_style_bg_color(lyric_rail, lv_color_hex(active_palette.accent), 0);
        }
        if (lyric_offset_label != NULL) {
            lv_obj_set_style_text_color(lyric_offset_label, lv_color_hex(active_palette.accent_glow), 0);
        }
    }
    if (track_list != NULL) {
        lv_obj_set_style_bg_color(track_list, lv_color_hex(active_palette.accent), LV_PART_SCROLLBAR);
    }
    if (az_rail != NULL) {
        lv_obj_set_style_border_color(az_rail, lv_color_hex(active_palette.border_tint), 0);
    }
    if (filter_button != NULL) {
        if (active_tab == BROWSER_TAB_FORMATS) {
            set_button_accent(filter_button, opened_format != AUDIO_FORMAT_UNKNOWN);
        } else {
            set_button_accent(filter_button, list_win.filter != UI_FORMAT_FILTER_ALL);
        }
    }
    if (mode_button != NULL) {
        set_button_accent(mode_button, play_mode != PLAY_MODE_SEQUENTIAL);
    }
    if (drawn_eq_preset < 5U) {
        for (i = 0U; i < 5U; ++i) {
            if (eq_buttons[i] != NULL) {
                set_button_accent(eq_buttons[i], i == (uint32_t)drawn_eq_preset);
            }
        }
    }
    if (drawn_output_route < 3U) {
        for (i = 0U; i < 3U; ++i) {
            if (route_buttons[i] != NULL) {
                set_button_accent(route_buttons[i], i == (uint32_t)drawn_output_route);
            }
        }
    }
    if (drawn_custom_eq_valid) {
        for (i = 0U; i < AUDIO_EQ_BANDS; ++i) {
            if (eq_band_buttons[i] != NULL && drawn_custom_eq[i] > 0) {
                set_button_accent(eq_band_buttons[i], true);
                if (eq_band_meters[i] != NULL) {
                    lv_obj_set_style_bg_color(eq_band_meters[i], lv_color_hex(active_palette.on_accent), 0);
                }
            }
        }
    }
    if (bal_arc != NULL && drawn_stereo_balance == 0) {
        lv_obj_set_style_arc_color(bal_arc, lv_color_hex(active_palette.accent), LV_PART_INDICATOR);
    }
    if (vis_button != NULL && audio_button != NULL && lyrics_toggle != NULL) {
        set_button_accent(vis_button, active_curtain == CURTAIN_VIS);
        set_button_accent(audio_button, active_curtain == CURTAIN_AUDIO);
        set_button_accent(lyrics_toggle, active_curtain == CURTAIN_LYRICS);
    }
    if (tab_all != NULL) {
        update_tab_accents();
    }
}

static void transition_dynamic_palette(const UiArtworkPalette *target)
{
    UiArtworkPalette dst;
    if (target != NULL) {
        dst = *target;
    } else {
        ui_artwork_default_palette(&dst);
    }
    if (!initialized || now_view == NULL || boot_active ||
        (active_screen != SCREEN_NOW && active_screen != SCREEN_AMBIENT) ||
        memcmp(&active_palette, &dst, sizeof dst) == 0) {
        palette_anim_active = false;
        apply_dynamic_palette(&dst);
        return;
    }
    palette_from = active_palette;
    palette_target = dst;
    palette_anim_start_ms = lv_tick_get();
    palette_anim_active = true;
}

static void step_palette_animation(void)
{
    uint32_t elapsed;
    if (!palette_anim_active) {
        return;
    }
    elapsed = lv_tick_get() - palette_anim_start_ms;
    if (elapsed >= PALETTE_MORPH_MS) {
        palette_anim_active = false;
        apply_dynamic_palette(&palette_target);
    } else {
        UiArtworkPalette blended;
        uint32_t t256 = (elapsed * 256U) / PALETTE_MORPH_MS;
        ui_artwork_lerp_palette(&palette_from, &palette_target, t256, &blended);
        apply_dynamic_palette(&blended);
    }
}

static const char *mode_caption(PlayMode mode)
{
    if (mode == PLAY_MODE_REPEAT_ALL) return LV_SYMBOL_LOOP " All";
    if (mode == PLAY_MODE_REPEAT_ONE) return LV_SYMBOL_LOOP " One";
    if (mode == PLAY_MODE_SHUFFLE) return LV_SYMBOL_SHUFFLE " Shuf";
    return LV_SYMBOL_LIST " Seq";
}

static uint32_t next_shuffle_random(void)
{
    uint32_t x = shuffle_rng_state;
    if (x == 0U) {
        x = 0x9E3779B9U;
    }
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    shuffle_rng_state = x;
    return x;
}

static void build_shuffle_cycle(uint32_t count, int32_t anchor_first, int32_t avoid_first)
{
    uint32_t i;
    if (count > LIBRARY_MAX_TRACKS) {
        count = LIBRARY_MAX_TRACKS;
    }
    shuffle_rng_state ^= (lv_tick_get() ^ (count << 16) ^ 0x9E3779B9U) | 1U;
    if (shuffle_rng_state == 0U) {
        shuffle_rng_state = 0x9E3779B9U;
    }
    for (i = 0U; i < count; ++i) {
        shuffle_order[i] = (uint16_t)i;
    }
    for (i = count; i > 1U; --i) {
        uint32_t j = next_shuffle_random() % i;
        uint16_t tmp = shuffle_order[i - 1U];
        shuffle_order[i - 1U] = shuffle_order[j];
        shuffle_order[j] = tmp;
    }
    if (anchor_first >= 0 && (uint32_t)anchor_first < count) {
        for (i = 0U; i < count; ++i) {
            if (shuffle_order[i] == (uint16_t)anchor_first) {
                uint16_t tmp = shuffle_order[0];
                shuffle_order[0] = shuffle_order[i];
                shuffle_order[i] = tmp;
                break;
            }
        }
    } else if (count > 1U && avoid_first >= 0 &&
               shuffle_order[0] == (uint16_t)avoid_first) {
        uint32_t swap_idx = 1U + (next_shuffle_random() % (count - 1U));
        uint16_t tmp = shuffle_order[0];
        shuffle_order[0] = shuffle_order[swap_idx];
        shuffle_order[swap_idx] = tmp;
    }
    shuffle_count = count;
    shuffle_pos = 0U;
}

static void ensure_shuffle_ready(void)
{
    if (active_queue_count == 0U) {
        shuffle_count = 0U;
        shuffle_pos = 0U;
        return;
    }
    if (shuffle_queue_revision != active_queue_revision ||
        shuffle_count != active_queue_count) {
        build_shuffle_cycle(active_queue_count, active_queue_pos, -1);
        shuffle_queue_revision = active_queue_revision;
    }
}

static void apply_curtains(void)
{
    bool animate = initialized && !boot_active && (active_curtain != last_applied_curtain);
    last_applied_curtain = active_curtain;

    lv_anim_delete(vis_curtain, NULL);
    lv_anim_delete(audio_curtain, NULL);
    lv_anim_delete(lyrics_curtain, NULL);
    lv_anim_delete(hero_card, NULL);
    lv_anim_delete(cover, anim_set_x);
    lv_obj_set_x(cover, COVER_X_BASE);

    if (active_curtain == CURTAIN_NONE) {
        lv_obj_add_flag(vis_curtain, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(audio_curtain, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(lyrics_curtain, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_y(vis_curtain, CURTAIN_Y_SHOWN);
        lv_obj_set_style_opa(vis_curtain, LV_OPA_COVER, 0);
        lv_obj_set_y(audio_curtain, CURTAIN_Y_SHOWN);
        lv_obj_set_style_opa(audio_curtain, LV_OPA_COVER, 0);
        lv_obj_set_y(lyrics_curtain, CURTAIN_Y_SHOWN);
        lv_obj_set_style_opa(lyrics_curtain, LV_OPA_COVER, 0);

        lv_obj_remove_flag(hero_card, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(hero_rim, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(cover_glow, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(cover_progress_arc, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(cover, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(track_title, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(track_artist, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(lyric_preview, LV_OBJ_FLAG_HIDDEN);

        if (animate) {
            set_hero_group_y(HERO_Y_HIDDEN);
            set_hero_group_opa(LV_OPA_COVER);
            start_eased_anim(hero_card, anim_set_hero_y, HERO_Y_HIDDEN, CURTAIN_Y_SHOWN,
                             CURTAIN_ANIM_MS, NULL);
        } else {
            set_hero_group_y(CURTAIN_Y_SHOWN);
            set_hero_group_opa(LV_OPA_COVER);
        }
    } else {
        lv_obj_t *target = (active_curtain == CURTAIN_VIS) ? vis_curtain :
                           (active_curtain == CURTAIN_AUDIO) ? audio_curtain : lyrics_curtain;
        lv_obj_add_flag(hero_card, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(hero_rim, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(cover_glow, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(cover_progress_arc, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(cover, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(track_title, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(track_artist, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(lyric_preview, LV_OBJ_FLAG_HIDDEN);
        set_hero_group_y(CURTAIN_Y_SHOWN);
        set_hero_group_opa(LV_OPA_COVER);

        if (active_curtain != CURTAIN_VIS) {
            lv_obj_add_flag(vis_curtain, LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_y(vis_curtain, CURTAIN_Y_SHOWN);
            lv_obj_set_style_opa(vis_curtain, LV_OPA_COVER, 0);
        }
        if (active_curtain != CURTAIN_AUDIO) {
            lv_obj_add_flag(audio_curtain, LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_y(audio_curtain, CURTAIN_Y_SHOWN);
            lv_obj_set_style_opa(audio_curtain, LV_OPA_COVER, 0);
        }
        if (active_curtain != CURTAIN_LYRICS) {
            lv_obj_add_flag(lyrics_curtain, LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_y(lyrics_curtain, CURTAIN_Y_SHOWN);
            lv_obj_set_style_opa(lyrics_curtain, LV_OPA_COVER, 0);
        }

        lv_obj_remove_flag(target, LV_OBJ_FLAG_HIDDEN);
        if (animate) {
            lv_obj_set_y(target, CURTAIN_Y_HIDDEN);
            lv_obj_set_style_opa(target, LV_OPA_COVER, 0);
            start_eased_anim(target, anim_set_y, CURTAIN_Y_HIDDEN, CURTAIN_Y_SHOWN,
                             CURTAIN_ANIM_MS, NULL);
        } else {
            lv_obj_set_y(target, CURTAIN_Y_SHOWN);
            lv_obj_set_style_opa(target, LV_OPA_COVER, 0);
        }
    }
    if (active_curtain != CURTAIN_AUDIO) {
        eq_curve_active_band = -1;
        if (eq_curve_dirty) {
            persist_dirty_flash = true;
            eq_curve_dirty = false;
        }
    }
    set_button_accent(vis_button, active_curtain == CURTAIN_VIS);
    set_button_accent(audio_button, active_curtain == CURTAIN_AUDIO);
    set_button_accent(lyrics_toggle, active_curtain == CURTAIN_LYRICS);
}

static void set_text(lv_obj_t *object, const char *text);
static void notify_result(PlayerControlResult result);

static const char *vis_mode_caption(VisMode mode)
{
    switch (mode) {
    case VIS_MODE_MIRRORED:
        return "Mirror";
    case VIS_MODE_OSCILLOSCOPE:
        return "Scope";
    case VIS_MODE_ANALOG_VU:
        return "VU";
    default:
        return "Bars";
    }
}

static void set_obj_visible(lv_obj_t *obj, bool visible)
{
    if (obj == NULL) {
        return;
    }
    if (visible) {
        lv_obj_remove_flag(obj, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
    }
}

static void apply_vis_mode(void)
{
    uint32_t i;
    bool show_bars = (vis_mode == VIS_MODE_BARS || vis_mode == VIS_MODE_MIRRORED);
    bool show_vu_bars = (vis_mode == VIS_MODE_BARS || vis_mode == VIS_MODE_MIRRORED);
    bool show_grid = (vis_mode != VIS_MODE_ANALOG_VU);
    bool show_scope = (vis_mode == VIS_MODE_OSCILLOSCOPE);
    bool show_vu_analog = (vis_mode == VIS_MODE_ANALOG_VU);

    if (vis_mode_badge != NULL) {
        set_text(vis_mode_badge, vis_mode_caption(vis_mode));
    }
    set_obj_visible(vis_grid_hi, show_grid);
    set_obj_visible(vis_grid_lo, show_grid);
    set_obj_visible(vis_floor, show_grid);
    if (show_grid && vis_grid_hi != NULL && vis_grid_lo != NULL && vis_floor != NULL) {
        if (vis_mode == VIS_MODE_MIRRORED) {
            lv_obj_set_pos(vis_grid_hi, 16, 22);
            lv_obj_set_size(vis_grid_hi, 432, 1);
            lv_obj_set_pos(vis_floor, 16, VIS_MIRROR_AXIS_Y);
            lv_obj_set_size(vis_floor, 432, 1);
            lv_obj_set_pos(vis_grid_lo, 16, 66);
            lv_obj_set_size(vis_grid_lo, 432, 1);
        } else if (vis_mode == VIS_MODE_OSCILLOSCOPE) {
            lv_obj_set_pos(vis_grid_hi, VIS_SCOPE_X0, VIS_SCOPE_Y_MID - VIS_SCOPE_HALF_AMP / 2);
            lv_obj_set_size(vis_grid_hi, VIS_SCOPE_WIDTH, 1);
            lv_obj_set_pos(vis_floor, VIS_SCOPE_X0, VIS_SCOPE_Y_MID);
            lv_obj_set_size(vis_floor, VIS_SCOPE_WIDTH, 1);
            lv_obj_set_pos(vis_grid_lo, VIS_SCOPE_X0, VIS_SCOPE_Y_MID + VIS_SCOPE_HALF_AMP / 2);
            lv_obj_set_size(vis_grid_lo, VIS_SCOPE_WIDTH, 1);
        } else {
            lv_obj_set_pos(vis_grid_hi, 16, 34);
            lv_obj_set_size(vis_grid_hi, 432, 1);
            lv_obj_set_pos(vis_grid_lo, 16, 56);
            lv_obj_set_size(vis_grid_lo, 432, 1);
            lv_obj_set_pos(vis_floor, 16, VIS_BAR_BOTTOM_Y);
            lv_obj_set_size(vis_floor, 432, 1);
        }
    }
    for (i = 0U; i < SPECTRUM_BANDS; ++i) {
        set_obj_visible(vis_bars[i], show_bars);
        if (vis_mode != VIS_MODE_BARS) {
            set_obj_visible(vis_peaks[i], false);
        }
    }
    set_obj_visible(vu_label_l, show_vu_bars);
    set_obj_visible(vu_label_r, show_vu_bars);
    set_obj_visible(vu_bar_left, show_vu_bars);
    set_obj_visible(vu_bar_right, show_vu_bars);
    set_obj_visible(vis_wave_line, show_scope);
    set_obj_visible(vu_arc_left, show_vu_analog);
    set_obj_visible(vu_arc_right, show_vu_analog);
    set_obj_visible(vu_needle_left, show_vu_analog);
    set_obj_visible(vu_needle_right, show_vu_analog);
    set_obj_visible(vu_pivot_left, show_vu_analog);
    set_obj_visible(vu_pivot_right, show_vu_analog);
    set_obj_visible(vu_title_left, show_vu_analog);
    set_obj_visible(vu_title_right, show_vu_analog);
    for (i = 0U; i < 6U; ++i) {
        set_obj_visible(vu_scale_labels[i], show_vu_analog);
    }

    memset(vis_drawn_bar_px, 0xFF, sizeof vis_drawn_bar_px);
    memset(vis_drawn_peak_px, 0xFF, sizeof vis_drawn_peak_px);
    memset(vis_drawn_peak_hot, 0xFF, sizeof vis_drawn_peak_hot);
    vis_drawn_vu_l = -1;
    vis_drawn_vu_r = -1;
    vis_drawn_vu_bal_l = -1;
    vis_drawn_vu_bal_r = -1;
    vis_wave_drawn_valid = false;
}

static void vis_mode_cycle_event(lv_event_t *event)
{
    (void)event;
    vis_mode = (VisMode)(((unsigned int)vis_mode + 1U) % (unsigned int)VIS_MODE_COUNT);
    apply_vis_mode();
}

static void apply_audio_eq_view(void)
{
    uint32_t b;
    eq_curve_active_band = -1;
    if (eq_curve_dirty) {
        persist_dirty_flash = true;
        eq_curve_dirty = false;
    }
    if (eq_view_button != NULL) {
        set_button_text(eq_view_button, audio_eq_curve_view ? "Bands" : "Curve");
        set_button_accent(eq_view_button, audio_eq_curve_view);
    }
    for (b = 0U; b < AUDIO_EQ_BANDS; ++b) {
        set_obj_visible(eq_band_buttons[b], !audio_eq_curve_view);
    }
    set_obj_visible(eq_curve_panel, audio_eq_curve_view);
    if (audio_eq_curve_view) {
        drawn_eq_curve_valid = false;
    }
}

static void eq_view_toggle_event(lv_event_t *event)
{
    (void)event;
    audio_eq_curve_view = !audio_eq_curve_view;
    apply_audio_eq_view();
}

static void eq_curve_touch_event(lv_event_t *event)
{
    lv_event_code_t code = lv_event_get_code(event);
    lv_indev_t *indev;
    lv_point_t pt;
    lv_area_t content;
    PlayerDiagnostics snap;
    uint8_t cur_preset;
    int8_t cur_band_db;
    int32_t rel_x;
    int32_t rel_y;
    int8_t next_gain;
    uint32_t band;

    if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        if (eq_curve_active_band >= 0) {
            eq_curve_active_band = -1;
            drawn_eq_curve_valid = false;
        }
        if (eq_curve_dirty) {
            persist_dirty_flash = true;
            eq_curve_dirty = false;
        }
        return;
    }

    indev = lv_indev_active();
    if (indev == NULL || eq_curve_panel == NULL) {
        return;
    }
    lv_indev_get_point(indev, &pt);
    lv_obj_get_content_coords(eq_curve_panel, &content);
    rel_x = pt.x - content.x1;
    rel_y = pt.y - content.y1;

    if (code == LV_EVENT_PRESSED || eq_curve_active_band < 0) {
        uint32_t k;
        int32_t best_dist = INT32_MAX;
        uint32_t best_band = 0U;
        for (k = 0U; k < AUDIO_EQ_BANDS; ++k) {
            int32_t nx = EQ_CURVE_X0 + (int32_t)(k * (EQ_CURVE_W / (AUDIO_EQ_BANDS - 1U)));
            int32_t dist = rel_x >= nx ? (rel_x - nx) : (nx - rel_x);
            if (dist < best_dist) {
                best_dist = dist;
                best_band = k;
            }
        }
        eq_curve_active_band = (int8_t)best_band;
    }

    band = (uint32_t)eq_curve_active_band;
    if (band >= AUDIO_EQ_BANDS) {
        return;
    }
    next_gain = ui_eq_y_to_db(rel_y, EQ_CURVE_Y_MID, EQ_CURVE_HALF_H);

    player_get_diagnostics(&snap);
    cur_preset = eq_restore_pending ? persist_state.eq_preset : (uint8_t)snap.eq_preset;
    cur_band_db = ((eq_band_restore_mask & (uint8_t)(1U << band)) != 0U) ?
                  persist_state.custom_eq_bands[band] : snap.custom_eq_bands[band];

    if (cur_preset != (uint8_t)AUDIO_EQ_CUSTOM || cur_band_db != next_gain) {
        bool switching_from_preset = (cur_preset != (uint8_t)AUDIO_EQ_CUSTOM);
        uint32_t encoded = (band << 8U) | (uint32_t)((int32_t)next_gain - AUDIO_EQ_MIN_DB);

        if (switching_from_preset) {
            int8_t base_bands[AUDIO_EQ_BANDS];
            uint32_t j;
            audio_eq_preset_bands(cur_preset, snap.custom_eq_bands, base_bands);
            for (j = 0U; j < AUDIO_EQ_BANDS; ++j) {
                if (j != band) {
                    uint32_t enc_j = (j << 8U) |
                        (uint32_t)((int32_t)base_bands[j] - AUDIO_EQ_MIN_DB);
                    persist_state.custom_eq_bands[j] = base_bands[j];
                    if (player_request(PLAYER_COMMAND_EQ_BAND, NULL, enc_j) == PLAYER_CONTROL_OK) {
                        eq_band_restore_mask &= (uint8_t)~(1U << j);
                    } else {
                        eq_band_restore_mask |= (uint8_t)(1U << j);
                    }
                }
            }
        }

        persist_state.custom_eq_bands[band] = next_gain;
        if (player_request(PLAYER_COMMAND_EQ_BAND, NULL, encoded) == PLAYER_CONTROL_OK) {
            eq_band_restore_mask &= (uint8_t)~(1U << band);
        } else {
            eq_band_restore_mask |= (uint8_t)(1U << band);
        }

        if (switching_from_preset) {
            persist_state.eq_preset = (uint8_t)AUDIO_EQ_CUSTOM;
            if (player_request(PLAYER_COMMAND_EQ, NULL, (uint32_t)AUDIO_EQ_CUSTOM) == PLAYER_CONTROL_OK) {
                eq_restore_pending = false;
            } else {
                eq_restore_pending = true;
            }
        }
        persist_dirty_bkp = true;
        eq_curve_dirty = true;
    }
    drawn_eq_curve_valid = false;
}

static void toggle_curtain(CurtainMode mode)
{
    active_curtain = (active_curtain == mode) ? CURTAIN_NONE : mode;
    apply_curtains();
}

static void vis_toggle_event(lv_event_t *event)
{
    (void)event;
    toggle_curtain(CURTAIN_VIS);
}

static void audio_toggle_event(lv_event_t *event)
{
    (void)event;
    toggle_curtain(CURTAIN_AUDIO);
}

static void lyrics_toggle_event(lv_event_t *event)
{
    (void)event;
    toggle_curtain(CURTAIN_LYRICS);
}

static void refresh_lyric_offset_label(void)
{
    char buf[16];
    int32_t abs_ms = lyric_offset_ms < 0 ? -lyric_offset_ms : lyric_offset_ms;
    int32_t whole = abs_ms / 1000;
    int32_t tenths = (abs_ms % 1000) / 100;
    if (lyric_offset_label == NULL) {
        return;
    }
    if (lyric_offset_ms == 0) {
        (void)snprintf(buf, sizeof buf, "0.0s");
    } else {
        (void)snprintf(buf, sizeof buf, "%s%ld.%lds",
                       lyric_offset_ms < 0 ? "-" : "+",
                       (long)whole, (long)tenths);
    }
    set_text(lyric_offset_label, buf);
}

static void lyric_nudge_event(lv_event_t *event)
{
    intptr_t delta = (intptr_t)lv_event_get_user_data(event);
    if (delta == 0) {
        lyric_offset_ms = 0;
    } else {
        int32_t next = lyric_offset_ms + (int32_t)delta;
        if (next < -LYRIC_NUDGE_MAX_MS) next = -LYRIC_NUDGE_MAX_MS;
        if (next > LYRIC_NUDGE_MAX_MS) next = LYRIC_NUDGE_MAX_MS;
        lyric_offset_ms = next;
    }
    refresh_lyric_offset_label();
}

static bool is_net_audio_active(const PlayerDiagnostics *player)
{
    return player != NULL && player->audio_source != PLAYER_AUDIO_SOURCE_SD;
}

static const char *net_audio_badge_text(const PlayerDiagnostics *player)
{
    if (net_audio_summary.badge[0] != '\0') {
        return net_audio_summary.badge;
    }
    if (net_audio_summary.mode == (uint8_t)PLAYER_UI_NET_AUDIO_UDP) {
        return "UDP";
    }
    if (net_audio_summary.mode == (uint8_t)PLAYER_UI_NET_AUDIO_WS) {
        return "WS";
    }
    if (net_audio_summary.mode == (uint8_t)PLAYER_UI_NET_AUDIO_RADIO) {
        return "ICY";
    }
    if (player != NULL && player->audio_source == PLAYER_AUDIO_SOURCE_NET_STREAM) {
        return (player->codec == TRACK_CODEC_WAV || player->codec == TRACK_CODEC_WAV_EXT) ?
               "WAV" : "ICY";
    }
    return "UDP";
}

static const char *net_audio_title_text(const PlayerDiagnostics *player)
{
    if (net_audio_summary.title[0] != '\0') {
        return net_audio_summary.title;
    }
    if (net_audio_summary.mode == (uint8_t)PLAYER_UI_NET_AUDIO_WS) {
        return "Web Cast";
    }
    if (net_audio_summary.mode == (uint8_t)PLAYER_UI_NET_AUDIO_RADIO ||
        (player != NULL && player->audio_source == PLAYER_AUDIO_SOURCE_NET_STREAM)) {
        return "Web Radio";
    }
    return "LAN DAC";
}

static const char *net_audio_subtitle_text(const PlayerDiagnostics *player,
                                           char *buf, size_t cap)
{
    const char *prefix;
    const char *badge;
    uint32_t rate;

    if (net_audio_summary.subtitle[0] != '\0') {
        return net_audio_summary.subtitle;
    }
    if (net_audio_summary.mode == (uint8_t)PLAYER_UI_NET_AUDIO_WS) {
        prefix = "Web Cast";
    } else if (net_audio_summary.mode == (uint8_t)PLAYER_UI_NET_AUDIO_RADIO ||
               (player != NULL && player->audio_source == PLAYER_AUDIO_SOURCE_NET_STREAM)) {
        prefix = "Web Radio";
    } else {
        prefix = "LAN DAC";
    }
    badge = net_audio_badge_text(player);
    rate = (player != NULL && player->sample_rate != 0U) ?
           player->sample_rate : net_audio_summary.sample_rate;
    if (rate != 0U) {
        if ((rate % 1000U) == 0U) {
            (void)snprintf(buf, cap, "%s \xC2\xB7 %s %lukHz",
                           prefix, badge, (unsigned long)(rate / 1000U));
        } else {
            uint32_t tenths = (rate + 50U) / 100U;
            (void)snprintf(buf, cap, "%s \xC2\xB7 %s %lu.%lukHz",
                           prefix, badge,
                           (unsigned long)(tenths / 10U),
                           (unsigned long)(tenths % 10U));
        }
    } else {
        (void)snprintf(buf, cap, "%s \xC2\xB7 %s", prefix, badge);
    }
    return buf;
}

static void lyric_line_seek_event(lv_event_t *event)
{
    intptr_t rel = (intptr_t)lv_event_get_user_data(event);
    PlayerDiagnostics snap;
    int32_t target_line;
    uint32_t target_ms;
    PlayerControlResult result;
    player_get_diagnostics(&snap);
    if (is_net_audio_active(&snap)) {
        return;
    }
    if (visuals == NULL || visuals->lyrics_result != LYRICS_OK || visuals->lyrics.count == 0U) {
        return;
    }
    if (current_lyric_line < 0) {
        target_line = rel > 0 ? 0 : -1;
    } else {
        target_line = current_lyric_line + (int32_t)rel;
    }
    if (target_line < 0 || (uint32_t)target_line >= visuals->lyrics.count) {
        return;
    }
    if (!lyrics_line_time_ms(&visuals->lyrics, (uint32_t)target_line, lyric_offset_ms, &target_ms)) {
        return;
    }
    result = player_request(PLAYER_COMMAND_SEEK, NULL, target_ms);
    notify_result(result);
    if (result == PLAYER_CONTROL_OK) {
        seek_in_flight = true;
    }
}

static void refresh_sleep_timer_button(void)
{
    char next_caption[24];
    if (sleep_timer_button == NULL) {
        return;
    }
    sleep_timer_format(&sleep_timer, next_caption, sizeof next_caption);
    if (strcmp(sleep_timer_caption, next_caption) != 0) {
        (void)snprintf(sleep_timer_caption, sizeof sleep_timer_caption, "%s", next_caption);
        set_button_text(sleep_timer_button, sleep_timer_caption);
        set_button_warm(sleep_timer_button, sleep_timer.mode != SLEEP_TIMER_OFF);
    }
}

static const char *sleep_timer_toast_text(SleepTimerMode mode)
{
    switch (mode) {
    case SLEEP_TIMER_15M:
        return "Sleep: 15m";
    case SLEEP_TIMER_30M:
        return "Sleep: 30m";
    case SLEEP_TIMER_45M:
        return "Sleep: 45m";
    case SLEEP_TIMER_60M:
        return "Sleep: 60m";
    case SLEEP_TIMER_END_OF_TRACK:
        return "Sleep: Track";
    default:
        return "Sleep: Off";
    }
}

static void sleep_timer_cycle_event(lv_event_t *event)
{
    PlayerDiagnostics snap;
    uint8_t restore_vol = 0U;
    uint8_t cur_vol;
    (void)event;
    player_get_diagnostics(&snap);
    cur_vol = edge_vol_active ? (uint8_t)edge_vol_target : (uint8_t)snap.volume;
    if (sleep_timer_cycle(&sleep_timer, cur_vol, &restore_vol)) {
        edge_vol_active = false;
        (void)player_request(PLAYER_COMMAND_VOLUME, NULL, restore_vol);
    }
    refresh_sleep_timer_button();
    show_toast(sleep_timer_toast_text(sleep_timer.mode), -1, TOAST_DEFAULT_MS);
}

static void eq_preset_event(lv_event_t *event)
{
    uint32_t preset = (uint32_t)(uintptr_t)lv_event_get_user_data(event);
    PlayerControlResult result;
    if (preset > (uint32_t)AUDIO_EQ_CUSTOM) {
        return;
    }
    result = player_request(PLAYER_COMMAND_EQ, NULL, preset);
    notify_result(result);
    if (result == PLAYER_CONTROL_OK) {
        persist_state.eq_preset = (uint8_t)preset;
        eq_restore_pending = false;
        persist_dirty_bkp = true;
        persist_dirty_flash = true;
    }
}

static void eq_band_step_event(lv_event_t *event)
{
    uint32_t band = (uint32_t)(uintptr_t)lv_event_get_user_data(event);
    int32_t next_gain;
    uint32_t encoded;
    PlayerControlResult result;
    if (band >= AUDIO_EQ_BANDS) {
        return;
    }
    next_gain = (int32_t)persist_state.custom_eq_bands[band] + CUSTOM_EQ_STEP_DB;
    if (next_gain > AUDIO_EQ_MAX_DB) {
        next_gain = AUDIO_EQ_MIN_DB;
    }
    encoded = (band << 8U) | (uint32_t)(next_gain - AUDIO_EQ_MIN_DB);
    result = player_request(PLAYER_COMMAND_EQ_BAND, NULL, encoded);
    notify_result(result);
    if (result == PLAYER_CONTROL_OK) {
        persist_state.custom_eq_bands[band] = (int8_t)next_gain;
        persist_dirty_bkp = true;
        persist_dirty_flash = true;
        if (persist_state.eq_preset != (uint8_t)AUDIO_EQ_CUSTOM) {
            if (player_request(PLAYER_COMMAND_EQ, NULL, (uint32_t)AUDIO_EQ_CUSTOM) == PLAYER_CONTROL_OK) {
                persist_state.eq_preset = (uint8_t)AUDIO_EQ_CUSTOM;
            } else {
                persist_state.eq_preset = (uint8_t)AUDIO_EQ_CUSTOM;
                eq_restore_pending = true;
            }
        }
    }
}

static void balance_step_event(lv_event_t *event)
{
    intptr_t delta = (intptr_t)lv_event_get_user_data(event);
    int32_t next_bal = (int32_t)persist_state.stereo_balance + (int32_t)delta;
    uint32_t encoded;
    PlayerControlResult result;
    if (next_bal < AUDIO_BALANCE_MIN_DB) next_bal = AUDIO_BALANCE_MIN_DB;
    if (next_bal > AUDIO_BALANCE_MAX_DB) next_bal = AUDIO_BALANCE_MAX_DB;
    encoded = (uint32_t)(next_bal - AUDIO_BALANCE_MIN_DB);
    result = player_request(PLAYER_COMMAND_BALANCE, NULL, encoded);
    notify_result(result);
    if (result == PLAYER_CONTROL_OK) {
        persist_state.stereo_balance = (int8_t)next_bal;
        persist_dirty_bkp = true;
        persist_dirty_flash = true;
    }
}

static void output_route_event(lv_event_t *event)
{
    uint32_t route = (uint32_t)(uintptr_t)lv_event_get_user_data(event);
    PlayerControlResult result;
    if (route > (uint32_t)AUDIO_ROUTE_BOTH) {
        return;
    }
    result = player_request(PLAYER_COMMAND_ROUTE, NULL, route);
    notify_result(result);
    if (result == PLAYER_CONTROL_OK) {
        persist_state.output_route = (uint8_t)route;
        persist_dirty_bkp = true;
        persist_dirty_flash = true;
    }
}

static void mute_toggle_event(lv_event_t *event)
{
    PlayerDiagnostics snap;
    PlayerControlResult result;
    uint32_t next_mute;
    (void)event;
    player_get_diagnostics(&snap);
    next_mute = snap.muted ? 0U : 1U;
    result = player_request(PLAYER_COMMAND_MUTE, NULL, next_mute);
    notify_result(result);
}

static const char *codec_badge(TrackCodec codec)
{
    switch (codec) {
    case TRACK_CODEC_WAV:
    case TRACK_CODEC_WAV_EXT:
        return "WAV";
    case TRACK_CODEC_AIFF:
        return "AIFF";
    case TRACK_CODEC_FLAC:
        return "FLAC";
    case TRACK_CODEC_M4A:
        return "M4A";
    case TRACK_CODEC_APE:
        return "APE";
    default:
        return "MP3";
    }
}

static void refresh_audio_curtain_state(const PlayerDiagnostics *player)
{
    uint32_t i;
    char codec_buf[40];
    char hero_badge_buf[40];
    const char *codec_name;
    int8_t muted_val = player->muted ? 1 : 0;
    bool net_active = !pending_ui_start && is_net_audio_active(player);
    uint32_t disp_rate;

    codec_name = net_active ? net_audio_badge_text(player) : codec_badge(player->codec);
    disp_rate = player->sample_rate != 0U ? player->sample_rate :
                (net_active ? net_audio_summary.sample_rate : 0U);

    if (drawn_muted_state != muted_val) {
        drawn_muted_state = muted_val;
        set_button_text(mute_button, player->muted ? "Muted" : "Mute");
        set_button_alert(mute_button, player->muted);
    }
    if (drawn_eq_preset != (uint8_t)player->eq_preset) {
        drawn_eq_preset = (uint8_t)player->eq_preset;
        for (i = 0U; i < 5U; ++i) {
            set_button_accent(eq_buttons[i], i == (uint32_t)player->eq_preset);
        }
    }
    if (!drawn_custom_eq_valid ||
        memcmp(drawn_custom_eq, player->custom_eq_bands, sizeof drawn_custom_eq) != 0) {
        static const char *const band_names[AUDIO_EQ_BANDS] = {
            "80", "250", "1k", "4k", "12k"
        };
        char band_buf[16];
        drawn_custom_eq_valid = true;
        memcpy(drawn_custom_eq, player->custom_eq_bands, sizeof drawn_custom_eq);
        for (i = 0U; i < AUDIO_EQ_BANDS; ++i) {
            int32_t gain = (int32_t)player->custom_eq_bands[i];
            (void)snprintf(band_buf, sizeof band_buf, "%s:%+ld",
                           band_names[i], (long)gain);
            set_button_text(eq_band_buttons[i], band_buf);
            if (gain > 0) {
                set_button_accent(eq_band_buttons[i], true);
            } else if (gain < 0) {
                lv_obj_t *cap = lv_obj_get_child(eq_band_buttons[i], 0);
                lv_obj_set_style_bg_color(eq_band_buttons[i], lv_color_hex(UI_INDIGO_BG), LV_STATE_DEFAULT);
                lv_obj_set_style_bg_grad_dir(eq_band_buttons[i], LV_GRAD_DIR_NONE, LV_STATE_DEFAULT);
                lv_obj_set_style_border_color(eq_band_buttons[i], lv_color_hex(UI_INDIGO_ACCENT), LV_STATE_DEFAULT);
                lv_obj_set_style_text_color(cap, lv_color_hex(UI_INDIGO_ACCENT), LV_STATE_DEFAULT);
            } else {
                set_button_accent(eq_band_buttons[i], false);
            }
            if (eq_band_meters[i] != NULL) {
                int32_t mag = gain < 0 ? -gain : gain;
                int32_t meter_w = gain == 0 ? 10 : (14 + (mag * 31) / 12);
                uint32_t meter_hex = gain > 0 ? active_palette.on_accent :
                                     gain < 0 ? UI_INDIGO_ACCENT : UI_BTN_BORDER;
                if (meter_w > 45) {
                    meter_w = 45;
                }
                lv_obj_set_size(eq_band_meters[i], meter_w, 2);
                lv_obj_set_style_bg_color(eq_band_meters[i], lv_color_hex(meter_hex), 0);
                lv_obj_align(eq_band_meters[i], LV_ALIGN_BOTTOM_MID, 0, -2);
            }
        }
    }
    if (eq_curve_line != NULL) {
        int8_t eff_custom[AUDIO_EQ_BANDS];
        int8_t eff_bands[AUDIO_EQ_BANDS];
        uint8_t eff_preset = eq_restore_pending ? persist_state.eq_preset : (uint8_t)player->eq_preset;
        for (i = 0U; i < AUDIO_EQ_BANDS; ++i) {
            eff_custom[i] = ((eq_band_restore_mask & (uint8_t)(1U << i)) != 0U) ?
                            persist_state.custom_eq_bands[i] : player->custom_eq_bands[i];
        }
        audio_eq_preset_bands(eff_preset, eff_custom, eff_bands);
        if (!drawn_eq_curve_valid ||
            drawn_eq_curve_active_band != eq_curve_active_band ||
            memcmp(drawn_eq_curve_bands, eff_bands, sizeof eff_bands) != 0) {
            drawn_eq_curve_valid = true;
            drawn_eq_curve_active_band = eq_curve_active_band;
            memcpy(drawn_eq_curve_bands, eff_bands, sizeof eff_bands);
            ui_eq_build_curve_points(eff_bands, EQ_CURVE_X0, EQ_CURVE_Y_MID,
                                     EQ_CURVE_W, EQ_CURVE_HALF_H, eq_curve_pts);
            lv_line_set_points(eq_curve_line, eq_curve_pts, UI_EQ_CURVE_POINTS);
            for (i = 0U; i < AUDIO_EQ_BANDS; ++i) {
                if (eq_curve_nodes[i] != NULL) {
                    bool dragging = (eq_curve_active_band == (int8_t)i);
                    int32_t sz = dragging ? 10 : 8;
                    int32_t half = sz / 2;
                    int32_t px = (int32_t)eq_curve_pts[i * 4U].x;
                    int32_t py = (int32_t)eq_curve_pts[i * 4U].y;
                    uint32_t fill_hex = dragging ? UI_GOLD_TEXT :
                                        eff_bands[i] > 0 ? active_palette.accent_glow :
                                        eff_bands[i] < 0 ? UI_INDIGO_ACCENT :
                                        active_palette.accent;
                    lv_obj_set_size(eq_curve_nodes[i], sz, sz);
                    lv_obj_set_pos(eq_curve_nodes[i], px - half, py - half);
                    lv_obj_set_style_bg_color(eq_curve_nodes[i], lv_color_hex(fill_hex), 0);
                }
            }
        }
    }
    {
        uint32_t display_vol = edge_vol_active ? (uint32_t)edge_vol_target : player->volume;
        if (vol_arc != NULL &&
            (drawn_vol_arc_val != (int16_t)display_vol || drawn_vol_arc_muted != muted_val)) {
            drawn_vol_arc_val = (int16_t)display_vol;
            drawn_vol_arc_muted = muted_val;
            lv_arc_set_value(vol_arc, (int32_t)display_vol);
            lv_obj_set_style_arc_color(vol_arc,
                                       lv_color_hex(player->muted ? UI_CORAL_TEXT : active_palette.accent),
                                       LV_PART_INDICATOR);
        }
    }
    if (drawn_stereo_balance != player->stereo_balance) {
        char bal_buf[12];
        drawn_stereo_balance = player->stereo_balance;
        if (player->stereo_balance == 0) {
            (void)snprintf(bal_buf, sizeof bal_buf, "0dB");
        } else if (player->stereo_balance < 0) {
            (void)snprintf(bal_buf, sizeof bal_buf, "L%ld", (long)(-player->stereo_balance));
        } else {
            (void)snprintf(bal_buf, sizeof bal_buf, "R%ld", (long)player->stereo_balance);
        }
        set_text(balance_label, bal_buf);
        if (bal_arc != NULL) {
            uint32_t arc_hex = player->stereo_balance == 0 ? active_palette.accent : UI_GOLD_TEXT;
            lv_arc_set_value(bal_arc, (int32_t)player->stereo_balance);
            lv_obj_set_style_arc_color(bal_arc, lv_color_hex(arc_hex), LV_PART_INDICATOR);
        }
    }
    refresh_sleep_timer_button();
    if (drawn_output_route != (uint8_t)player->output_route) {
        drawn_output_route = (uint8_t)player->output_route;
        for (i = 0U; i < 3U; ++i) {
            set_button_accent(route_buttons[i], i == (uint32_t)player->output_route);
        }
    }
    if (net_active) {
        if (disp_rate != 0U) {
            uint32_t out_tenths = (disp_rate + 50U) / 100U;
            (void)snprintf(codec_buf, sizeof codec_buf, "%s %lu.%lu kHz",
                           codec_name,
                           (unsigned long)(out_tenths / 10U),
                           (unsigned long)(out_tenths % 10U));
        } else {
            (void)snprintf(codec_buf, sizeof codec_buf, "%s --.- kHz", codec_name);
        }
        (void)snprintf(hero_badge_buf, sizeof hero_badge_buf, "%s", codec_name);
    } else if (player->sample_rate != 0U) {
        uint32_t out_tenths = (player->sample_rate + 50U) / 100U;
        uint32_t src_rate = player->source_sample_rate != 0U ?
                            player->source_sample_rate : player->sample_rate;
        if (src_rate != player->sample_rate) {
            uint32_t src_tenths = (src_rate + 50U) / 100U;
            (void)snprintf(codec_buf, sizeof codec_buf, "%s %lu.%lu->%lu.%lu kHz",
                           codec_name,
                           (unsigned long)(src_tenths / 10U),
                           (unsigned long)(src_tenths % 10U),
                           (unsigned long)(out_tenths / 10U),
                           (unsigned long)(out_tenths % 10U));
            (void)snprintf(hero_badge_buf, sizeof hero_badge_buf, "%s %lu.%lu kHz",
                           codec_name,
                           (unsigned long)(out_tenths / 10U),
                           (unsigned long)(out_tenths % 10U));
        } else {
            (void)snprintf(codec_buf, sizeof codec_buf, "%s %lu.%lu kHz",
                           codec_name,
                           (unsigned long)(out_tenths / 10U),
                           (unsigned long)(out_tenths % 10U));
            (void)snprintf(hero_badge_buf, sizeof hero_badge_buf, "%s \xC2\xB7 %lu.%lu kHz",
                           codec_name,
                           (unsigned long)(out_tenths / 10U),
                           (unsigned long)(out_tenths % 10U));
        }
    } else {
        (void)snprintf(codec_buf, sizeof codec_buf, "%s --.- kHz", codec_name);
        (void)snprintf(hero_badge_buf, sizeof hero_badge_buf, "%s \xC2\xB7 Hi-Fi", codec_name);
    }
    set_text(codec_info_label, codec_buf);
    if (hero_codec_badge != NULL) {
        set_text(hero_codec_badge, hero_badge_buf);
    }
    if (ambient_codec_pill != NULL) {
        set_text(ambient_codec_pill, hero_badge_buf);
    }
}

static void refresh_visualizer(const PlayerDiagnostics *player)
{
    SpectrumSnapshot spec;
    bool live_audio = (player->state == PLAYER_PLAYING || player->state == PLAYER_DRAINING) &&
                      !player->muted && !pending_switch;
    uint32_t i;

    if (live_audio) {
        player_get_spectrum(&spec);
    } else {
        memset(&spec, 0, sizeof spec);
    }

    for (i = 0U; i < SPECTRUM_BANDS; ++i) {
        uint8_t target = spec.bands[i] > 100U ? 100U : spec.bands[i];
        if (target >= vis_bar_level[i]) {
            vis_bar_level[i] = target;
        } else if (vis_bar_level[i] > VIS_DECAY_STEP) {
            vis_bar_level[i] = (uint8_t)(vis_bar_level[i] - VIS_DECAY_STEP);
        } else {
            vis_bar_level[i] = 0U;
        }

        if (vis_bar_level[i] >= vis_peak_level[i]) {
            vis_peak_level[i] = vis_bar_level[i];
            vis_peak_hold[i] = vis_bar_level[i] > 0U ? VIS_PEAK_HOLD : 0U;
        } else if (vis_peak_hold[i] > 0U) {
            vis_peak_hold[i]--;
        } else if (vis_peak_level[i] > VIS_PEAK_DECAY) {
            vis_peak_level[i] = (uint8_t)(vis_peak_level[i] - VIS_PEAK_DECAY);
        } else {
            vis_peak_level[i] = 0U;
        }
    }

    if (spec.vu_left >= vis_vu_left) {
        vis_vu_left = spec.vu_left > 100U ? 100U : spec.vu_left;
    } else if (vis_vu_left > VIS_DECAY_STEP) {
        vis_vu_left = (uint8_t)(vis_vu_left - VIS_DECAY_STEP);
    } else {
        vis_vu_left = 0U;
    }
    if (spec.vu_right >= vis_vu_right) {
        vis_vu_right = spec.vu_right > 100U ? 100U : spec.vu_right;
    } else if (vis_vu_right > VIS_DECAY_STEP) {
        vis_vu_right = (uint8_t)(vis_vu_right - VIS_DECAY_STEP);
    } else {
        vis_vu_right = 0U;
    }
    vis_vu_bal_left = ui_vu_ballistic_step(vis_vu_bal_left, spec.vu_left);
    vis_vu_bal_right = ui_vu_ballistic_step(vis_vu_bal_right, spec.vu_right);

    if (active_curtain != CURTAIN_VIS) {
        return;
    }

    if (vis_mode == VIS_MODE_BARS || vis_mode == VIS_MODE_MIRRORED) {
        for (i = 0U; i < SPECTRUM_BANDS; ++i) {
            int32_t x = VIS_BAR_X0 + (int32_t)i * VIS_BAR_STEP;
            if (vis_mode == VIS_MODE_MIRRORED) {
                int16_t half_px = 0;
                int16_t bar_px = 0;
                if (vis_bar_level[i] > 0U) {
                    half_px = (int16_t)(((uint32_t)vis_bar_level[i] * VIS_MIRROR_MAX_HALF_H + 50U) / 100U);
                    if (half_px < 2) {
                        half_px = 2;
                    }
                    bar_px = (int16_t)(half_px * 2);
                }
                if (vis_drawn_bar_px[i] != bar_px) {
                    vis_drawn_bar_px[i] = bar_px;
                    lv_obj_set_pos(vis_bars[i], x, VIS_MIRROR_AXIS_Y - half_px);
                    lv_obj_set_size(vis_bars[i], VIS_BAR_W, bar_px);
                    lv_obj_set_style_bg_opa(vis_bars[i], bar_px > 0 ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
                }
            } else {
                int16_t bar_px = 0;
                int16_t peak_px = 0;
                if (vis_bar_level[i] > 0U) {
                    bar_px = (int16_t)(((uint32_t)vis_bar_level[i] * VIS_BAR_MAX_H + 50U) / 100U);
                    if (bar_px < 4) {
                        bar_px = 4;
                    }
                }
                if (vis_peak_level[i] > 0U) {
                    peak_px = (int16_t)(((uint32_t)vis_peak_level[i] * VIS_BAR_MAX_H + 50U) / 100U);
                    if (peak_px < bar_px) {
                        peak_px = bar_px;
                    }
                    if (peak_px < 4) {
                        peak_px = 4;
                    }
                }
                if (vis_drawn_bar_px[i] != bar_px) {
                    vis_drawn_bar_px[i] = bar_px;
                    lv_obj_set_pos(vis_bars[i], x, VIS_BAR_BOTTOM_Y - bar_px);
                    lv_obj_set_size(vis_bars[i], VIS_BAR_W, bar_px);
                    lv_obj_set_style_bg_opa(vis_bars[i], bar_px > 0 ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
                }
                if (vis_drawn_peak_px[i] != peak_px) {
                    vis_drawn_peak_px[i] = peak_px;
                    if (peak_px <= 0) {
                        lv_obj_add_flag(vis_peaks[i], LV_OBJ_FLAG_HIDDEN);
                    } else {
                        int32_t py = VIS_BAR_BOTTOM_Y - peak_px - 3;
                        uint8_t hot = vis_peak_level[i] >= 88U ? 2U : (vis_peak_level[i] >= 74U ? 1U : 0U);
                        if (py < 4) {
                            py = 4;
                        }
                        lv_obj_remove_flag(vis_peaks[i], LV_OBJ_FLAG_HIDDEN);
                        lv_obj_set_pos(vis_peaks[i], x, py);
                        if (vis_drawn_peak_hot[i] != hot) {
                            uint32_t peak_hex = hot == 2U ? UI_CORAL_TEXT :
                                                hot == 1U ? UI_GOLD_TEXT : 0xEAF8FAU;
                            vis_drawn_peak_hot[i] = hot;
                            lv_obj_set_style_bg_color(vis_peaks[i], lv_color_hex(peak_hex), 0);
                        }
                    }
                }
            }
        }
        if (vis_drawn_vu_l != (int16_t)vis_vu_left) {
            vis_drawn_vu_l = (int16_t)vis_vu_left;
            lv_bar_set_value(vu_bar_left, (int32_t)vis_vu_left, LV_ANIM_OFF);
            lv_obj_set_style_bg_grad_color(vu_bar_left,
                                           lv_color_hex(vis_vu_left >= 85U ? UI_CORAL_TEXT : active_palette.accent_glow),
                                           LV_PART_INDICATOR);
        }
        if (vis_drawn_vu_r != (int16_t)vis_vu_right) {
            vis_drawn_vu_r = (int16_t)vis_vu_right;
            lv_bar_set_value(vu_bar_right, (int32_t)vis_vu_right, LV_ANIM_OFF);
            lv_obj_set_style_bg_grad_color(vu_bar_right,
                                           lv_color_hex(vis_vu_right >= 85U ? UI_CORAL_TEXT : active_palette.accent_glow),
                                           LV_PART_INDICATOR);
        }
    } else if (vis_mode == VIS_MODE_OSCILLOSCOPE) {
        if (!vis_wave_drawn_valid ||
            memcmp(vis_drawn_wave, spec.wave, sizeof vis_drawn_wave) != 0) {
            vis_wave_drawn_valid = true;
            memcpy(vis_drawn_wave, spec.wave, sizeof vis_drawn_wave);
            ui_vis_map_waveform(spec.wave, VIS_SCOPE_X0, VIS_SCOPE_Y_MID,
                                VIS_SCOPE_WIDTH, VIS_SCOPE_HALF_AMP, vis_wave_pts);
            lv_line_set_points(vis_wave_line, vis_wave_pts, SPECTRUM_WAVE_SAMPLES);
        }
    } else if (vis_mode == VIS_MODE_ANALOG_VU) {
        if (vis_drawn_vu_bal_l != (int16_t)vis_vu_bal_left) {
            int32_t tx = VIS_VU_PIVOT_L_X;
            int32_t ty = VIS_VU_PIVOT_Y - VIS_VU_NEEDLE_R;
            vis_drawn_vu_bal_l = (int16_t)vis_vu_bal_left;
            lv_arc_set_value(vu_arc_left, (int32_t)vis_vu_bal_left);
            lv_obj_set_style_arc_color(vu_arc_left,
                                       lv_color_hex(vis_vu_bal_left >= 80U ? UI_CORAL_TEXT : UI_GOLD_TEXT),
                                       LV_PART_INDICATOR);
            ui_vu_needle_endpoint(VIS_VU_PIVOT_L_X, VIS_VU_PIVOT_Y, VIS_VU_NEEDLE_R,
                                  vis_vu_bal_left, &tx, &ty);
            vu_needle_l_pts[0].x = VIS_VU_PIVOT_L_X;
            vu_needle_l_pts[0].y = VIS_VU_PIVOT_Y;
            vu_needle_l_pts[1].x = tx;
            vu_needle_l_pts[1].y = ty;
            lv_line_set_points(vu_needle_left, vu_needle_l_pts, 2U);
            lv_obj_set_style_line_color(vu_needle_left,
                                        lv_color_hex(vis_vu_bal_left >= 85U ? UI_CORAL_TEXT : UI_GOLD_TEXT), 0);
        }
        if (vis_drawn_vu_bal_r != (int16_t)vis_vu_bal_right) {
            int32_t tx = VIS_VU_PIVOT_R_X;
            int32_t ty = VIS_VU_PIVOT_Y - VIS_VU_NEEDLE_R;
            vis_drawn_vu_bal_r = (int16_t)vis_vu_bal_right;
            lv_arc_set_value(vu_arc_right, (int32_t)vis_vu_bal_right);
            lv_obj_set_style_arc_color(vu_arc_right,
                                       lv_color_hex(vis_vu_bal_right >= 80U ? UI_CORAL_TEXT : UI_GOLD_TEXT),
                                       LV_PART_INDICATOR);
            ui_vu_needle_endpoint(VIS_VU_PIVOT_R_X, VIS_VU_PIVOT_Y, VIS_VU_NEEDLE_R,
                                  vis_vu_bal_right, &tx, &ty);
            vu_needle_r_pts[0].x = VIS_VU_PIVOT_R_X;
            vu_needle_r_pts[0].y = VIS_VU_PIVOT_Y;
            vu_needle_r_pts[1].x = tx;
            vu_needle_r_pts[1].y = ty;
            lv_line_set_points(vu_needle_right, vu_needle_r_pts, 2U);
            lv_obj_set_style_line_color(vu_needle_right,
                                        lv_color_hex(vis_vu_bal_right >= 85U ? UI_CORAL_TEXT : UI_GOLD_TEXT), 0);
        }
    }
    lv_obj_update_layout(vis_curtain);
}

static void format_mmss(char *buffer, size_t capacity, uint32_t total_seconds)
{
    (void)snprintf(buffer, capacity, "%02lu:%02lu",
                   (unsigned long)(total_seconds / 60U),
                   (unsigned long)(total_seconds % 60U));
}

static void set_text(lv_obj_t *object, const char *text)
{
    if (strcmp(lv_label_get_text(object), text) != 0) {
        lv_label_set_text(object, text);
    }
}

static void enabled(lv_obj_t *object, bool value)
{
    bool is_disabled = lv_obj_has_state(object, LV_STATE_DISABLED);
    lv_obj_t *caption = lv_obj_check_type(object, &lv_button_class) ? lv_obj_get_child(object, 0) : NULL;
    if (value && is_disabled) {
        lv_obj_remove_state(object, LV_STATE_DISABLED);
        if (caption != NULL) {
            lv_obj_remove_state(caption, LV_STATE_DISABLED);
        }
    } else if (!value && !is_disabled) {
        lv_obj_add_state(object, LV_STATE_DISABLED);
        if (caption != NULL) {
            lv_obj_add_state(caption, LV_STATE_DISABLED);
        }
    }
}

static void notify_result(PlayerControlResult result)
{
    if (result != PLAYER_CONTROL_OK) {
        (void)snprintf(notice, sizeof notice, "%s",
                       result == PLAYER_CONTROL_BUSY ? "Player busy; try again" : "Command unavailable");
        notice_until = lv_tick_get() + 2000U;
        show_toast(notice, -1, 2000U);
    }
}

#ifdef __ICCARM__
typedef __istate_t UiCritState;
static UiCritState ui_crit_enter(void)
{
    UiCritState state = __get_interrupt_state();
    __disable_interrupt();
    return state;
}
static void ui_crit_exit(UiCritState state)
{
    __set_interrupt_state(state);
}
#else
typedef uint32_t UiCritState;
static UiCritState ui_crit_enter(void) { return 0U; }
static void ui_crit_exit(UiCritState state) { (void)state; }
#endif

static const AudioFormat format_category_order[6] = {
    AUDIO_FORMAT_FLAC,
    AUDIO_FORMAT_APE,
    AUDIO_FORMAT_WAV,
    AUDIO_FORMAT_AIFF,
    AUDIO_FORMAT_M4A,
    AUDIO_FORMAT_MP3
};

static PlayerUiScreenId current_public_screen(void)
{
    if (boot_active) {
        return PLAYER_UI_SCREEN_BOOT;
    }
    switch (active_screen) {
    case SCREEN_NOW:
        return PLAYER_UI_SCREEN_NOW;
    case SCREEN_STATS:
        return PLAYER_UI_SCREEN_STATS;
    case SCREEN_USB:
        return PLAYER_UI_SCREEN_USB;
    case SCREEN_AMBIENT:
        return PLAYER_UI_SCREEN_AMBIENT;
    case SCREEN_OTA:
        return PLAYER_UI_SCREEN_OTA;
    case SCREEN_LIBRARY:
    default:
        return PLAYER_UI_SCREEN_LIBRARY;
    }
}

static void refresh_browse_state_snapshot(void)
{
    PlayerUiBrowseState next;
    bool accepting;
    UiCritState state;
    next.screen = current_public_screen();
    next.tab = (PlayerUiTabId)active_tab;
    next.opened_format = opened_format;
    next.filter = list_win.filter;
    next.total_items = list_win.total_items;
    next.queue_kind = active_queue_kind;
    next.queue_filter = active_queue_filter;
    next.queue_count = active_queue_count;
    accepting = !boot_active && active_screen != SCREEN_USB &&
                active_screen != SCREEN_OTA && !ota_ui_active && !view_library_scanning;
    state = ui_crit_enter();
    browse_state_snapshot = next;
    ui_actions_enabled = accepting;
    if (!accepting) {
        ui_action_head = 0U;
        ui_action_tail = 0U;
        ui_action_count = 0U;
    }
    ui_crit_exit(state);
}

static void refresh_fav_snapshot(void)
{
    uint16_t count = persist_state.fav_count;
    UiCritState state;
    if (count > PERSIST_MAX_FAVORITES) {
        count = PERSIST_MAX_FAVORITES;
    }
    state = ui_crit_enter();
    fav_count_snapshot = count;
    if (count > 0U) {
        memcpy(fav_hashes_snapshot, persist_state.fav_hashes,
               (size_t)count * sizeof(uint64_t));
    }
    ui_crit_exit(state);
}

static void refresh_track_summary_snapshot(const TrackMetadata *active_meta)
{
    PlayerUiTrackSummary next;
    UiCritState state;
    memset(&next, 0, sizeof next);
    next.play_mode = (uint8_t)play_mode;
    if (net_audio_ui_active) {
        PlayerDiagnostics net_diag;
        net_diag.audio_source = net_audio_ui_is_stream ?
                                PLAYER_AUDIO_SOURCE_NET_STREAM : PLAYER_AUDIO_SOURCE_NET_PCM;
        net_diag.sample_rate = net_audio_summary.sample_rate;
        net_diag.codec = TRACK_CODEC_MP3;
        next.track_index = -1;
        next.is_favorite = false;
        copy_utf8_clean(next.title, sizeof next.title, net_audio_title_text(&net_diag));
        copy_utf8_clean(next.artist, sizeof next.artist,
                        net_audio_subtitle_text(&net_diag, artist_album_scratch,
                                                sizeof artist_album_scratch));
    } else {
        next.track_index = selected;
        next.is_favorite = (current_track_hash != 0ULL) &&
                           persist_is_favorite(&persist_state, current_track_hash);
        if (selected >= 0 && current_path[0] != '\0') {
            const char *separator = strrchr(current_path, '/');
            const char *filename = separator != NULL ? separator + 1 : current_path;
            const char *src_title = (active_meta != NULL && active_meta->title[0] != '\0') ?
                                    active_meta->title : filename;
            const char *src_artist = "";
            const char *src_album = "";
            if (active_meta != NULL) {
                src_artist = active_meta->artist;
                src_album = active_meta->album;
            } else if (preloaded_resume) {
                src_artist = persist_state.last_artist;
            }
            copy_utf8_clean(next.title, sizeof next.title, src_title);
            copy_utf8_clean(next.artist, sizeof next.artist, src_artist);
            copy_utf8_clean(next.album, sizeof next.album, src_album);
        }
    }
    state = ui_crit_enter();
    if (memcmp(&track_summary_snapshot, &next, sizeof next) != 0) {
        track_summary_snapshot = next;
    }
    ui_crit_exit(state);
}

static void release_boot_vinyl(void)
{
    if (boot_vinyl != NULL) {
        lv_image_set_src(boot_vinyl, NULL);
    }
    lv_image_cache_drop(&boot_vinyl_descriptor);
    if (boot_vinyl_pixels != NULL) {
        lv_free(boot_vinyl_pixels);
        boot_vinyl_pixels = NULL;
    }
    memset(&boot_vinyl_descriptor, 0, sizeof boot_vinyl_descriptor);
}

static void refresh_lan_badge(const PlayerUiNetSummary *net)
{
    char badge[28];
    uint32_t dot_hex;
    uint32_t txt_hex;
    if (lib_lan_label == NULL || lib_lan_dot == NULL || net == NULL) {
        return;
    }
    if (!net->link_up) {
        (void)snprintf(badge, sizeof badge, "LAN off");
        dot_hex = UI_TEXT_MUTED;
        txt_hex = UI_TEXT_MUTED;
    } else if (net->ip[0] != '\0') {
        (void)snprintf(badge, sizeof badge, "LAN %s", net->ip);
        dot_hex = UI_EMERALD_LIGHT;
        txt_hex = UI_TEXT_SECONDARY;
    } else {
        (void)snprintf(badge, sizeof badge, "LAN %s",
                       net->state[0] != '\0' ? net->state : "up");
        dot_hex = UI_GOLD_TEXT;
        txt_hex = UI_GOLD_TEXT;
    }
    set_text(lib_lan_label, badge);
    lv_obj_set_style_text_color(lib_lan_label, lv_color_hex(txt_hex), 0);
    lv_obj_set_style_bg_color(lib_lan_dot, lv_color_hex(dot_hex), 0);
    if (ambient_standby_lan != NULL) {
        set_text(ambient_standby_lan, badge);
        lv_obj_set_style_text_color(ambient_standby_lan, lv_color_hex(txt_hex), 0);
    }
}

static void release_ambient_vinyl(void);
static void release_ambient_art_caches(void);
static void sync_ambient_cover(bool animate);
static bool start_track_core(uint32_t index, uint32_t start_ms);
static bool start_track_core_ex(uint32_t index, uint32_t start_ms, bool is_alarm);
static void refresh_header_fav_button(void);
static void set_track_title_text(const char *text);
static void set_track_artist_text(const char *text);
static void clear_visuals(bool preserve_palette);

static const uint8_t seven_seg_digit_mask[10] = {
    0x3FU, /* 0: A B C D E F */
    0x06U, /* 1: B C */
    0x5BU, /* 2: A B D E G */
    0x4FU, /* 3: A B C D G */
    0x66U, /* 4: B C F G */
    0x6DU, /* 5: A C D F G */
    0x7DU, /* 6: A C D E F G */
    0x07U, /* 7: A B C */
    0x7FU, /* 8: A B C D E F G */
    0x6FU  /* 9: A B C D F G */
};

static bool ambient_mode_is_standby(const PlayerDiagnostics *player)
{
    return clock_summary.valid &&
           !pending_switch &&
           (player->state == PLAYER_STOPPED ||
            player->state == PLAYER_PAUSED ||
            player->state == PLAYER_ERROR);
}

static const char *alarm_repeat_pill_name(uint8_t repeat)
{
    if (repeat == (uint8_t)ALARM_REPEAT_ONCE) {
        return "Once";
    }
    if (repeat == (uint8_t)ALARM_REPEAT_WEEKDAYS) {
        return "Weekdays";
    }
    return "Daily";
}

static void refresh_alarm_snapshot(void)
{
    PlayerUiAlarmSnapshot next;
    UiCritState crit;
    memset(&next, 0, sizeof next);
    next.enabled = alarm_clock.cfg.enabled;
    next.hour = alarm_clock.cfg.hour;
    next.minute = alarm_clock.cfg.minute;
    next.repeat = alarm_clock.cfg.repeat;
    next.source = alarm_clock.cfg.source;
    next.volume = alarm_clock.cfg.volume;
    next.track_index = alarm_clock.cfg.track_index;
    next.state = (uint8_t)alarm_clock_state(&alarm_clock);
    next.tz_offset_min = persist_state.tz_offset_min;
    next.ntp_server_ip = persist_state.ntp_server_ip;
    crit = ui_crit_enter();
    alarm_snapshot = next;
    ui_crit_exit(crit);
}

static void set_playing_ambient_visible(bool visible)
{
    if (!visible) {
        set_obj_visible(ambient_backdrop_img, false);
    } else if (cover_pixels != NULL && ambient_backdrop_valid) {
        set_obj_visible(ambient_backdrop_img, true);
    }
    set_obj_visible(ambient_cover_glow, visible);
    set_obj_visible(ambient_progress_arc, visible);
    set_obj_visible(ambient_cover, visible);
    set_obj_visible(ambient_title, visible);
    set_obj_visible(ambient_artist, visible);
    set_obj_visible(ambient_codec_pill, visible);
    set_obj_visible(ambient_time_label, visible);
    set_obj_visible(ambient_lyric_curr, visible);
    set_obj_visible(ambient_lyric_next, visible);
    set_obj_visible(ambient_progress_bar, visible);
}

static void refresh_ambient_clock_views(const PlayerDiagnostics *player)
{
    bool standby;
    uint32_t corner_key;
    if (ambient_view == NULL || ambient_standby_group == NULL || ambient_clock_corner == NULL) {
        return;
    }
    standby = ambient_mode_is_standby(player);
    if (!drawn_ambient_standby_valid || drawn_ambient_standby_active != standby) {
        drawn_ambient_standby_valid = true;
        drawn_ambient_standby_active = standby;
        if (standby) {
            hide_ambient_controls_immediate();
            release_ambient_vinyl();
            release_ambient_art_caches();
            set_playing_ambient_visible(false);
            set_obj_visible(ambient_clock_corner, false);
            set_obj_visible(ambient_standby_group, true);
            drawn_standby_hm = UINT16_MAX;
            drawn_standby_date_key = UINT32_MAX;
            drawn_standby_alarm_key = UINT32_MAX;
        } else {
            set_obj_visible(ambient_standby_group, false);
            set_playing_ambient_visible(true);
            if (active_screen == SCREEN_AMBIENT && !decoding_cover) {
                sync_ambient_cover(false);
            }
            drawn_corner_key = UINT32_MAX;
        }
    }

    if (standby) {
        uint8_t hh = clock_summary.hour <= 23U ? clock_summary.hour : 0U;
        uint8_t mm = clock_summary.minute <= 59U ? clock_summary.minute : 0U;
        uint16_t hm = (uint16_t)((uint16_t)hh * 60U + mm);
        uint32_t date_key = (((uint32_t)clock_summary.year & 0x0FFFU) << 16U) |
                            (((uint32_t)clock_summary.month & 0x0FU) << 12U) |
                            (((uint32_t)clock_summary.day & 0x1FU) << 7U) |
                            ((uint32_t)clock_summary.weekday & 0x07U);
        AlarmState astate = alarm_clock_state(&alarm_clock);
        uint32_t alarm_key = (alarm_clock.cfg.enabled ? 1U : 0U) |
                             (((uint32_t)astate & 0x03U) << 1U) |
                             (((uint32_t)alarm_clock.cfg.repeat & 0x03U) << 3U) |
                             (((uint32_t)alarm_clock.cfg.hour & 0x1FU) << 5U) |
                             (((uint32_t)alarm_clock.cfg.minute & 0x3FU) << 10U);
        if (drawn_standby_hm != hm || drawn_standby_accent_hex != active_palette.accent_glow) {
            uint8_t digits[4];
            uint32_t d;
            drawn_standby_hm = hm;
            drawn_standby_accent_hex = active_palette.accent_glow;
            digits[0] = (uint8_t)(hh / 10U);
            digits[1] = (uint8_t)(hh % 10U);
            digits[2] = (uint8_t)(mm / 10U);
            digits[3] = (uint8_t)(mm % 10U);
            for (d = 0U; d < 4U; ++d) {
                uint8_t mask = seven_seg_digit_mask[digits[d]];
                uint32_t s;
                for (s = 0U; s < 7U; ++s) {
                    lv_obj_t *seg = ambient_standby_segs[d][s];
                    bool lit = ((mask >> s) & 1U) != 0U;
                    if (seg == NULL) {
                        continue;
                    }
                    lv_obj_set_style_bg_color(seg,
                                              lv_color_hex(lit ? active_palette.accent_glow : 0x162231U),
                                              0);
                    lv_obj_set_style_bg_opa(seg, lit ? LV_OPA_COVER : 96, 0);
                }
            }
            for (d = 0U; d < 2U; ++d) {
                if (ambient_standby_colons[d] != NULL) {
                    lv_obj_set_style_bg_color(ambient_standby_colons[d],
                                              lv_color_hex(active_palette.accent_glow), 0);
                }
            }
        }
        if (drawn_standby_date_key != date_key) {
            char date_buf[24];
            drawn_standby_date_key = date_key;
            (void)snprintf(date_buf, sizeof date_buf, "%04u-%02u-%02u  %s",
                           (unsigned)clock_summary.year,
                           (unsigned)clock_summary.month,
                           (unsigned)clock_summary.day,
                           calendar_weekday_short(clock_summary.weekday));
            set_text(ambient_standby_date, date_buf);
        }
        if (drawn_standby_alarm_key != alarm_key) {
            char pill_buf[40];
            drawn_standby_alarm_key = alarm_key;
            if (astate == ALARM_STATE_SNOOZED) {
                (void)snprintf(pill_buf, sizeof pill_buf, "Snoozed \xC2\xB7 +5m");
                lv_obj_set_style_bg_color(ambient_standby_alarm, lv_color_hex(UI_GOLD_BG), 0);
                lv_obj_set_style_border_color(ambient_standby_alarm, lv_color_hex(UI_GOLD_BORDER), 0);
                lv_obj_set_style_text_color(ambient_standby_alarm, lv_color_hex(UI_GOLD_TEXT), 0);
            } else if (alarm_clock.cfg.enabled) {
                (void)snprintf(pill_buf, sizeof pill_buf, "Alarm %02u:%02u \xC2\xB7 %s",
                               (unsigned)alarm_clock.cfg.hour,
                               (unsigned)alarm_clock.cfg.minute,
                               alarm_repeat_pill_name(alarm_clock.cfg.repeat));
                lv_obj_set_style_bg_color(ambient_standby_alarm, lv_color_hex(UI_CARD_TOP), 0);
                lv_obj_set_style_border_color(ambient_standby_alarm, lv_color_hex(active_palette.accent), 0);
                lv_obj_set_style_text_color(ambient_standby_alarm, lv_color_hex(active_palette.accent_glow), 0);
            } else {
                (void)snprintf(pill_buf, sizeof pill_buf, "Alarm Off");
                lv_obj_set_style_bg_color(ambient_standby_alarm, lv_color_hex(UI_CARD_BOT), 0);
                lv_obj_set_style_border_color(ambient_standby_alarm, lv_color_hex(UI_BORDER_SUBTLE), 0);
                lv_obj_set_style_text_color(ambient_standby_alarm, lv_color_hex(UI_TEXT_MUTED), 0);
            }
            set_text(ambient_standby_alarm, pill_buf);
        }
        return;
    }

    if (!clock_summary.valid) {
        if (drawn_corner_key != 0U) {
            drawn_corner_key = 0U;
            set_obj_visible(ambient_clock_corner, false);
        }
        return;
    }
    corner_key = 1U |
                 (((uint32_t)clock_summary.hour & 0x1FU) << 1U) |
                 (((uint32_t)clock_summary.minute & 0x3FU) << 6U) |
                 (alarm_clock.cfg.enabled ? (1U << 12U) : 0U) |
                 (((uint32_t)alarm_clock.cfg.hour & 0x1FU) << 13U) |
                 (((uint32_t)alarm_clock.cfg.minute & 0x3FU) << 18U);
    if (drawn_corner_key != corner_key) {
        char corner_buf[32];
        drawn_corner_key = corner_key;
        if (alarm_clock.cfg.enabled) {
            (void)snprintf(corner_buf, sizeof corner_buf, "AL %02u:%02u \xC2\xB7 %02u:%02u",
                           (unsigned)alarm_clock.cfg.hour,
                           (unsigned)alarm_clock.cfg.minute,
                           (unsigned)clock_summary.hour,
                           (unsigned)clock_summary.minute);
        } else {
            (void)snprintf(corner_buf, sizeof corner_buf, "%02u:%02u",
                           (unsigned)clock_summary.hour,
                           (unsigned)clock_summary.minute);
        }
        set_text(ambient_clock_corner, corner_buf);
        set_obj_visible(ambient_clock_corner, true);
    }
}

static void refresh_alarm_banner(const PlayerDiagnostics *player, bool suppressed)
{
    bool show;
    if (alarm_banner == NULL) {
        return;
    }
    show = !suppressed &&
           !boot_active &&
           !ota_ui_active &&
           active_screen != SCREEN_OTA &&
           active_screen != SCREEN_USB &&
           !player->usb_msc.active &&
           alarm_clock_state(&alarm_clock) == ALARM_STATE_RINGING;
    if (!show) {
        if (drawn_alarm_banner_visible) {
            drawn_alarm_banner_visible = false;
            set_obj_visible(alarm_banner, false);
        }
        return;
    }
    {
        uint32_t banner_key = (((uint32_t)alarm_clock.cfg.hour & 0x1FU) << 6U) |
                              ((uint32_t)alarm_clock.cfg.minute & 0x3FU);
        if (drawn_alarm_banner_key != banner_key) {
            char title_buf[24];
            drawn_alarm_banner_key = banner_key;
            (void)snprintf(title_buf, sizeof title_buf, "ALARM %02u:%02u",
                           (unsigned)alarm_clock.cfg.hour,
                           (unsigned)alarm_clock.cfg.minute);
            set_text(alarm_banner_title, title_buf);
        }
        set_text(alarm_banner_track,
                 alarm_banner_track_buf[0] != '\0' ? alarm_banner_track_buf : "No tracks in library");
    }
    if (!drawn_alarm_banner_visible) {
        drawn_alarm_banner_visible = true;
        set_obj_visible(alarm_banner, true);
    }
}

static void wake_screen_for_alarm(void)
{
    uint32_t now = lv_tick_get();
    cancel_screen_dim();
    screen_fade_state = SCREEN_FADE_IDLE;
    set_layer0_alpha(SCREEN_ALPHA_FULL);
    set_backlight_enabled(true);
    swallow_wake_touch = false;
    last_activity_ms = now;
}

static void unmute_for_alarm(const PlayerDiagnostics *player)
{
    if (player->muted) {
        (void)player_request(PLAYER_COMMAND_MUTE, NULL, 0U);
    }
}

static int32_t find_first_favorite_track(void)
{
    uint16_t i;
    for (i = 0U; i < persist_state.fav_count; ++i) {
        int32_t t = player_find_track_by_hash(persist_state.fav_hashes[i]);
        if (t >= 0) {
            return t;
        }
    }
    return -1;
}

static int32_t resolve_alarm_track_index(const PlayerLibrary *library)
{
    int32_t idx = -1;
    if (library == NULL ||
        library->status == LIBRARY_IDLE ||
        library->status == LIBRARY_SCANNING ||
        library->count == 0U) {
        return -1;
    }
    if (alarm_clock.cfg.source == (uint8_t)ALARM_SOURCE_TRACK_INDEX &&
        (uint32_t)alarm_clock.cfg.track_index < library->count) {
        return (int32_t)alarm_clock.cfg.track_index;
    }
    if (alarm_clock.cfg.source == (uint8_t)ALARM_SOURCE_LAST_TRACK &&
        persist_state.last_track_hash != 0ULL) {
        idx = player_find_track_by_hash(persist_state.last_track_hash);
        if (idx >= 0) {
            return idx;
        }
    }
    /* Default & fallback chain: favorites -> last_track -> track 0. */
    idx = find_first_favorite_track();
    if (idx >= 0) {
        return idx;
    }
    if (persist_state.last_track_hash != 0ULL) {
        idx = player_find_track_by_hash(persist_state.last_track_hash);
        if (idx >= 0) {
            return idx;
        }
    }
    return 0;
}

static void save_alarm_resume_snapshot(void)
{
    if (alarm_resume_snapshot.valid) {
        return;
    }
    alarm_resume_snapshot.valid = true;
    alarm_resume_snapshot.last_track_hash = persist_state.last_track_hash;
    alarm_resume_snapshot.last_position_ms = persist_state.last_position_ms;
    memcpy(alarm_resume_snapshot.last_title, persist_state.last_title,
           sizeof alarm_resume_snapshot.last_title);
    memcpy(alarm_resume_snapshot.last_artist, persist_state.last_artist,
           sizeof alarm_resume_snapshot.last_artist);
    alarm_resume_snapshot.last_duration_ms = persist_state.last_duration_ms;
    alarm_resume_snapshot.selected = selected;
    alarm_resume_snapshot.active_queue_pos = active_queue_pos;
    alarm_resume_snapshot.removed_queue_slot = removed_queue_slot;
    alarm_resume_snapshot.preloaded_resume = preloaded_resume;
    alarm_resume_snapshot.preserve_resumed_meta = preserve_resumed_meta;
    alarm_resume_snapshot.resume_position_ms = resume_position_ms;
    alarm_resume_snapshot.resume_duration_ms = resume_duration_ms;
    alarm_resume_snapshot.current_track_hash = current_track_hash;
    alarm_resume_snapshot.pending_track_qspi_flush = pending_track_qspi_flush;
    alarm_resume_snapshot.track_qspi_deadline = track_qspi_deadline;
}

static void restore_alarm_resume_snapshot(void)
{
    if (!alarm_resume_snapshot.valid) {
        alarm_playback_active = false;
        return;
    }
    persist_state.last_track_hash = alarm_resume_snapshot.last_track_hash;
    persist_state.last_position_ms = alarm_resume_snapshot.last_position_ms;
    memcpy(persist_state.last_title, alarm_resume_snapshot.last_title,
           sizeof persist_state.last_title);
    memcpy(persist_state.last_artist, alarm_resume_snapshot.last_artist,
           sizeof persist_state.last_artist);
    persist_state.last_duration_ms = alarm_resume_snapshot.last_duration_ms;
    selected = alarm_resume_snapshot.selected;
    active_queue_pos = alarm_resume_snapshot.active_queue_pos;
    removed_queue_slot = alarm_resume_snapshot.removed_queue_slot;
    current_track_hash = alarm_resume_snapshot.current_track_hash;
    pending_track_qspi_flush = alarm_resume_snapshot.pending_track_qspi_flush;
    track_qspi_deadline = alarm_resume_snapshot.track_qspi_deadline;
    alarm_resume_snapshot.valid = false;
    alarm_playback_active = false;

    if (selected >= 0) {
        if (!player_library_path((uint32_t)selected, current_path, sizeof current_path)) {
            current_path[0] = '\0';
        }
        preloaded_resume = true;
        resume_position_ms = persist_state.last_position_ms;
        resume_duration_ms = persist_state.last_duration_ms;
        clear_visuals(true);
        preserve_resumed_meta = (persist_state.last_title[0] != '\0' ||
                                 persist_state.last_artist[0] != '\0');
        set_track_title_text(persist_state.last_title[0] != '\0' ?
                             persist_state.last_title : "");
        set_track_artist_text(persist_state.last_artist[0] != '\0' ?
                              persist_state.last_artist : "");
    } else {
        current_path[0] = '\0';
        preloaded_resume = false;
        resume_position_ms = 0U;
        resume_duration_ms = 0U;
        clear_visuals(false);
        set_track_title_text("Select a track");
        set_track_artist_text("");
    }
    refresh_header_fav_button();
}

static void commit_alarm_playback_to_user(void)
{
    if (!alarm_playback_active && !alarm_resume_snapshot.valid) {
        return;
    }
    alarm_playback_active = false;
    alarm_resume_snapshot.valid = false;
    if (selected >= 0 && current_path[0] != '\0') {
        const char *separator = strrchr(current_path, '/');
        const char *filename = separator != NULL ? separator + 1 : current_path;
        size_t folder_bytes = separator != NULL ? (size_t)(separator - current_path) : 0U;
        persist_state.last_track_hash = current_track_hash;
        copy_utf8_clean(persist_state.last_title, sizeof persist_state.last_title, filename);
        memcpy(scratch_path, current_path, folder_bytes);
        scratch_path[folder_bytes] = '\0';
        copy_utf8_clean(persist_state.last_artist, sizeof persist_state.last_artist, scratch_path);
        persisted_meta_generation = UINT32_MAX;
    }
}

static bool retry_pending_alarm_commands(const PlayerDiagnostics *player)
{
    bool refreshed = false;
    if (alarm_pending_stop) {
        if (player->state == PLAYER_STOPPED && !player->command_pending) {
            alarm_pending_stop = false;
        } else if (player_request(PLAYER_COMMAND_STOP, NULL, 0U) == PLAYER_CONTROL_OK) {
            alarm_pending_stop = false;
            refreshed = true;
        }
    } else if (alarm_pending_pause) {
        if (player->state == PLAYER_PAUSED ||
            ((player->state == PLAYER_STOPPED || player->state == PLAYER_ERROR) &&
             !player->command_pending)) {
            alarm_pending_pause = false;
        } else if ((player->state == PLAYER_PLAYING || player->state == PLAYER_DRAINING) &&
                   player_request(PLAYER_COMMAND_PAUSE, NULL, 0U) == PLAYER_CONTROL_OK) {
            alarm_pending_pause = false;
            refreshed = true;
        }
    }
    if (alarm_pending_restore_vol &&
        player_request(PLAYER_COMMAND_VOLUME, NULL, alarm_pending_restore_vol_val) == PLAYER_CONTROL_OK) {
        alarm_pending_restore_vol = false;
        edge_vol_active = false;
        refreshed = true;
    }
    if (alarm_pending_restore_mute &&
        player_request(PLAYER_COMMAND_MUTE, NULL, alarm_pending_restore_mute_val ? 1U : 0U) == PLAYER_CONTROL_OK) {
        alarm_pending_restore_mute = false;
        refreshed = true;
    }
    return refreshed;
}

static void start_alarm_track(const PlayerLibrary *library)
{
    int32_t idx = resolve_alarm_track_index(library);
    if (idx < 0) {
        alarm_track_index = -1;
        copy_utf8_clean(alarm_banner_track_buf, sizeof alarm_banner_track_buf,
                        "No tracks in library");
        return;
    }
    if (start_track_core_ex((uint32_t)idx, 0U, true)) {
        const char *sep = strrchr(current_path, '/');
        const char *fname = sep != NULL ? sep + 1 : current_path;
        alarm_track_index = idx;
        copy_utf8_clean(alarm_banner_track_buf, sizeof alarm_banner_track_buf, fname);
    } else {
        alarm_track_index = -1;
        copy_utf8_clean(alarm_banner_track_buf, sizeof alarm_banner_track_buf,
                        "Playback unavailable");
    }
}

static void execute_alarm_action(const AlarmAction *action,
                                 const PlayerDiagnostics *player,
                                 const PlayerLibrary *library)
{
    if (action == NULL) {
        return;
    }
    if (action->kind == ALARM_ACTION_TRIGGER) {
        alarm_pending_pause = false;
        alarm_pending_stop = false;
        alarm_pending_restore_vol = false;
        alarm_pending_restore_mute = false;
        volume_restore_pending = false;
        wake_screen_for_alarm();
        if (sleep_timer.mode != SLEEP_TIMER_OFF) {
            sleep_timer_init(&sleep_timer);
            refresh_sleep_timer_button();
        }
        unmute_for_alarm(player);
        (void)player_request(PLAYER_COMMAND_VOLUME, NULL, action->volume);
        edge_vol_active = false;
        start_alarm_track(library);
        if (action->persist_config) {
            persist_state.alarm_enabled = 0U;
            persist_dirty_bkp = true;
            persist_dirty_flash = true;
        }
        refresh_alarm_snapshot();
        return;
    }
    if (action->kind == ALARM_ACTION_RESUME_OR_PLAY) {
        alarm_pending_pause = false;
        alarm_pending_stop = false;
        alarm_pending_restore_vol = false;
        alarm_pending_restore_mute = false;
        volume_restore_pending = false;
        wake_screen_for_alarm();
        unmute_for_alarm(player);
        (void)player_request(PLAYER_COMMAND_VOLUME, NULL, action->volume);
        edge_vol_active = false;
        if (alarm_track_index >= 0 &&
            selected == alarm_track_index &&
            player->state == PLAYER_PAUSED) {
            (void)player_request(PLAYER_COMMAND_RESUME, NULL, 0U);
            last_checkpoint_tick = lv_tick_get();
        } else {
            start_alarm_track(library);
        }
        refresh_alarm_snapshot();
        return;
    }
    if (action->kind == ALARM_ACTION_SET_VOLUME) {
        (void)player_request(PLAYER_COMMAND_VOLUME, NULL, action->volume);
        edge_vol_active = false;
        return;
    }
    if (action->kind == ALARM_ACTION_PAUSE) {
        alarm_pending_stop = false;
        if (alarm_track_index >= 0) {
            if (player->state == PLAYER_PAUSED ||
                ((player->state == PLAYER_STOPPED || player->state == PLAYER_ERROR) &&
                 !player->command_pending)) {
                alarm_pending_pause = false;
            } else if (player->state == PLAYER_PLAYING || player->state == PLAYER_DRAINING) {
                alarm_pending_pause =
                    (player_request(PLAYER_COMMAND_PAUSE, NULL, 0U) != PLAYER_CONTROL_OK);
            } else {
                alarm_pending_pause = true;
            }
        } else {
            alarm_pending_pause = false;
        }
        refresh_alarm_snapshot();
        return;
    }
    if (action->kind == ALARM_ACTION_STOP) {
        alarm_pending_pause = false;
        if (alarm_track_index >= 0) {
            seek_in_flight = false;
            if (player->state != PLAYER_STOPPED || player->command_pending) {
                alarm_pending_stop =
                    (player_request(PLAYER_COMMAND_STOP, NULL, 0U) != PLAYER_CONTROL_OK);
            } else {
                alarm_pending_stop = false;
            }
        }
        alarm_track_index = -1;
        alarm_banner_track_buf[0] = '\0';
    }
    if (action->restore_audio) {
        alarm_pending_restore_vol_val = action->volume;
        alarm_pending_restore_vol =
            (player_request(PLAYER_COMMAND_VOLUME, NULL, action->volume) != PLAYER_CONTROL_OK);
        alarm_pending_restore_mute_val = action->restore_muted;
        alarm_pending_restore_mute =
            (player_request(PLAYER_COMMAND_MUTE, NULL, action->restore_muted ? 1U : 0U) != PLAYER_CONTROL_OK);
        edge_vol_active = false;
    }
    if (action->kind == ALARM_ACTION_STOP || action->restore_audio) {
        if (alarm_clock_state(&alarm_clock) == ALARM_STATE_IDLE) {
            alarm_pending_pause = false;
            restore_alarm_resume_snapshot();
            alarm_track_index = -1;
            alarm_banner_track_buf[0] = '\0';
        }
        refresh_alarm_snapshot();
    }
}

static void notify_alarm_manual_transport(bool stopping)
{
    AlarmState prev_state = alarm_clock_state(&alarm_clock);
    AlarmAction act;
    alarm_pending_pause = false;
    alarm_pending_stop = false;
    act = alarm_clock_on_manual_transport(&alarm_clock, stopping);
    if (stopping) {
        alarm_pending_restore_vol = false;
        alarm_pending_restore_mute = false;
        restore_alarm_resume_snapshot();
    } else {
        alarm_pending_restore_vol = false;
        alarm_pending_restore_mute = false;
        commit_alarm_playback_to_user();
    }
    if (act.restore_audio) {
        alarm_pending_restore_vol_val = act.volume;
        alarm_pending_restore_vol =
            (player_request(PLAYER_COMMAND_VOLUME, NULL, act.volume) != PLAYER_CONTROL_OK);
        alarm_pending_restore_mute_val = act.restore_muted;
        alarm_pending_restore_mute =
            (player_request(PLAYER_COMMAND_MUTE, NULL, act.restore_muted ? 1U : 0U) != PLAYER_CONTROL_OK);
        edge_vol_active = false;
    }
    if (alarm_clock_state(&alarm_clock) == ALARM_STATE_IDLE &&
        (prev_state != ALARM_STATE_IDLE || alarm_track_index >= 0 || act.restore_audio)) {
        alarm_track_index = -1;
        alarm_banner_track_buf[0] = '\0';
        refresh_alarm_snapshot();
    }
}

static bool process_pending_remote_alarm_hooks(void)
{
    bool do_vol;
    bool do_stop;
    bool do_other;
    UiCritState crit;

    crit = ui_crit_enter();
    do_vol = pending_remote_volume;
    do_stop = pending_remote_transport_stop;
    do_other = pending_remote_transport_other;
    pending_remote_volume = false;
    pending_remote_transport_stop = false;
    pending_remote_transport_other = false;
    ui_crit_exit(crit);

    if (do_vol) {
        alarm_clock_on_manual_volume(&alarm_clock);
        alarm_pending_restore_vol = false;
    }
    if (do_stop) {
        notify_alarm_manual_transport(true);
    } else if (do_other) {
        notify_alarm_manual_transport(false);
    }
    return do_vol || do_stop || do_other;
}

static void handle_alarm_snooze(const PlayerDiagnostics *player, const PlayerLibrary *library)
{
    AlarmAction act = alarm_clock_snooze(&alarm_clock, clock_summary.utc_epoch);
    execute_alarm_action(&act, player, library);
}

static void handle_alarm_dismiss(const PlayerDiagnostics *player, const PlayerLibrary *library)
{
    AlarmAction act = alarm_clock_dismiss(&alarm_clock);
    execute_alarm_action(&act, player, library);
}

static void alarm_snooze_event(lv_event_t *event)
{
    PlayerDiagnostics player;
    PlayerLibrary library;
    (void)event;
    player_get_diagnostics(&player);
    player_get_library(&library);
    handle_alarm_snooze(&player, &library);
}

static void alarm_dismiss_event(lv_event_t *event)
{
    PlayerDiagnostics player;
    PlayerLibrary library;
    (void)event;
    player_get_diagnostics(&player);
    player_get_library(&library);
    handle_alarm_dismiss(&player, &library);
}

static void apply_pending_alarm_and_time_prefs(const PlayerDiagnostics *player,
                                                 const PlayerLibrary *library)
{
    AlarmConfig next_cfg;
    bool have_alarm;
    bool do_tz;
    int16_t tz_val;
    bool do_ntp;
    uint32_t ntp_val;
    UiCritState crit;

    crit = ui_crit_enter();
    have_alarm = pending_alarm_cfg_valid;
    next_cfg = pending_alarm_cfg;
    pending_alarm_cfg_valid = false;
    do_tz = pending_time_set_tz;
    tz_val = pending_time_tz_offset_min;
    pending_time_set_tz = false;
    do_ntp = pending_time_set_ntp;
    ntp_val = pending_time_ntp_server_ip;
    pending_time_set_ntp = false;
    ui_crit_exit(crit);

    if (have_alarm) {
        bool alarm_changed =
            (persist_state.alarm_enabled != (next_cfg.enabled ? 1U : 0U)) ||
            (persist_state.alarm_hour != next_cfg.hour) ||
            (persist_state.alarm_minute != next_cfg.minute) ||
            (persist_state.alarm_repeat != next_cfg.repeat) ||
            (persist_state.alarm_source != next_cfg.source) ||
            (persist_state.alarm_volume != next_cfg.volume) ||
            (persist_state.alarm_track_index != next_cfg.track_index);
        if (!next_cfg.enabled && alarm_clock_state(&alarm_clock) != ALARM_STATE_IDLE) {
            AlarmAction dismiss_act = alarm_clock_dismiss(&alarm_clock);
            execute_alarm_action(&dismiss_act, player, library);
        }
        if (alarm_clock_set_config(&alarm_clock, &next_cfg) && alarm_changed) {
            persist_state.alarm_enabled = next_cfg.enabled ? 1U : 0U;
            persist_state.alarm_hour = next_cfg.hour;
            persist_state.alarm_minute = next_cfg.minute;
            persist_state.alarm_repeat = next_cfg.repeat;
            persist_state.alarm_source = next_cfg.source;
            persist_state.alarm_volume = next_cfg.volume;
            persist_state.alarm_track_index = next_cfg.track_index;
            persist_dirty_bkp = true;
            persist_dirty_flash = true;
        }
    }
    if (do_tz && persist_state.tz_offset_min != tz_val) {
        persist_state.tz_offset_min = tz_val;
        persist_dirty_bkp = true;
        persist_dirty_flash = true;
    }
    if (do_ntp && persist_state.ntp_server_ip != ntp_val) {
        persist_state.ntp_server_ip = ntp_val;
        persist_dirty_bkp = true;
        persist_dirty_flash = true;
    }
    if (have_alarm || do_tz || do_ntp) {
        refresh_alarm_snapshot();
    }
}

static uint32_t filter_track_array(uint16_t *tracks, uint32_t count, UiFormatFilter filter)
{
    uint32_t read_idx;
    uint32_t write_idx = 0U;
    if (tracks == NULL) {
        return 0U;
    }
    if (count > LIBRARY_MAX_TRACKS) {
        count = LIBRARY_MAX_TRACKS;
    }
    if (filter == UI_FORMAT_FILTER_ALL) {
        return count;
    }
    for (read_idx = 0U; read_idx < count; ++read_idx) {
        uint16_t track_idx = tracks[read_idx];
        if (player_library_path(track_idx, scratch_path, sizeof scratch_path) &&
            ui_list_format_matches(filter, scratch_path)) {
            tracks[write_idx++] = track_idx;
        }
    }
    return write_idx;
}

static void update_tab_accents(void)
{
    set_button_accent(tab_all, active_tab == BROWSER_TAB_ALL);
    set_button_accent(tab_formats, active_tab == BROWSER_TAB_FORMATS);
    set_button_accent(tab_folders, active_tab == BROWSER_TAB_FOLDERS);
    set_button_accent(tab_playlists, active_tab == BROWSER_TAB_PLAYLISTS);
    set_button_accent(tab_favs, active_tab == BROWSER_TAB_FAVS);
}

static void refresh_header_fav_button(void)
{
    bool is_fav = !net_audio_ui_active &&
                  current_track_hash != 0ULL &&
                  persist_is_favorite(&persist_state, current_track_hash);
    set_button_text(fav_button, is_fav ? "Fav *" : "Fav");
    set_button_warm(fav_button, is_fav);
    enabled(fav_button, !net_audio_ui_active && current_track_hash != 0ULL);
}

static uint32_t collect_favorite_tracks(uint16_t *out, uint32_t capacity)
{
    uint32_t count = 0U;
    uint16_t i;
    for (i = 0U; i < persist_state.fav_count && count < capacity; ++i) {
        int32_t t = player_find_track_by_hash(persist_state.fav_hashes[i]);
        if (t >= 0) {
            out[count++] = (uint16_t)t;
        }
    }
    return count;
}

static void populate_all_queue(const PlayerLibrary *library)
{
    uint32_t limit = library->count <= LIBRARY_MAX_TRACKS ? library->count : LIBRARY_MAX_TRACKS;
    uint32_t i;
    for (i = 0U; i < limit; ++i) {
        active_queue[i] = (uint16_t)i;
    }
    active_queue_count = limit;
    active_queue_kind = PERSIST_QUEUE_ALL;
    active_queue_filter = UI_FORMAT_FILTER_ALL;
    active_queue_hash = 0ULL;
    active_queue_pos = (selected >= 0 && (uint32_t)selected < limit) ? selected : -1;
    removed_queue_slot = 0U;
    active_queue_revision++;
    refresh_browse_state_snapshot();
}

static void sync_favorites_active_queue(void)
{
    uint32_t boundary = active_queue_pos >= 0 ? (uint32_t)active_queue_pos : removed_queue_slot;
    uint32_t remaining_before = 0U;
    uint32_t i;
    int32_t new_pos = -1;

    if (boundary > active_queue_count) {
        boundary = active_queue_count;
    }
    for (i = 0U; i < boundary; ++i) {
        if (player_library_path(active_queue[i], scratch_path, sizeof scratch_path) &&
            persist_is_favorite(&persist_state, playlist_path_hash(scratch_path)) &&
            ui_list_format_matches(active_queue_filter, scratch_path)) {
            remaining_before++;
        }
    }
    active_queue_count = collect_favorite_tracks(active_queue, LIBRARY_MAX_TRACKS);
    active_queue_count = filter_track_array(active_queue, active_queue_count, active_queue_filter);
    if (selected >= 0) {
        for (i = 0U; i < active_queue_count; ++i) {
            if (active_queue[i] == (uint16_t)selected) {
                new_pos = (int32_t)i;
                break;
            }
        }
    }
    active_queue_pos = new_pos;
    removed_queue_slot = remaining_before <= active_queue_count ?
                         remaining_before : active_queue_count;
    active_queue_revision++;
    if (active_queue_count == 0U) {
        shuffle_count = 0U;
        shuffle_pos = 0U;
    }
    refresh_browse_state_snapshot();
}

static bool can_step_prev(void)
{
    if (net_audio_ui_active || selected < 0 || active_queue_count == 0U) {
        return false;
    }
    if (play_mode == PLAY_MODE_REPEAT_ALL || play_mode == PLAY_MODE_SHUFFLE) {
        return true;
    }
    return active_queue_pos >= 0 ? (active_queue_pos > 0) : (removed_queue_slot > 0U);
}

static bool can_step_next(void)
{
    if (net_audio_ui_active || selected < 0 || active_queue_count == 0U) {
        return false;
    }
    if (play_mode == PLAY_MODE_REPEAT_ALL || play_mode == PLAY_MODE_SHUFFLE) {
        return true;
    }
    return active_queue_pos >= 0 ?
           ((uint32_t)(active_queue_pos + 1) < active_queue_count) :
           (removed_queue_slot < active_queue_count);
}

static void start_cover_fade_in(bool animate)
{
    if (cover == NULL) {
        return;
    }
    lv_anim_delete(cover, anim_set_img_opa);
    if (animate && initialized && !boot_active && active_screen == SCREEN_NOW) {
        lv_obj_set_style_image_opa(cover, LV_OPA_TRANSP, 0);
        start_eased_anim(cover, anim_set_img_opa, LV_OPA_TRANSP, LV_OPA_COVER,
                         COVER_FADE_MS, NULL);
    } else {
        lv_obj_set_style_image_opa(cover, LV_OPA_COVER, 0);
    }
}

static void set_cover_progress_arc(int32_t permille)
{
    if (permille < 0) permille = 0;
    if (permille > 1000) permille = 1000;
    if (drawn_cover_arc_val != permille) {
        drawn_cover_arc_val = (int16_t)permille;
        if (cover_progress_arc != NULL) {
            lv_arc_set_value(cover_progress_arc, permille);
        }
        if (ambient_progress_arc != NULL) {
            lv_arc_set_value(ambient_progress_arc, permille);
        }
        if (ambient_progress_bar != NULL) {
            lv_bar_set_value(ambient_progress_bar, permille, LV_ANIM_OFF);
        }
    }
}

static void set_track_title_text(const char *text)
{
    set_text(track_title, text);
    if (ambient_title != NULL) {
        set_text(ambient_title, text);
    }
}

static void set_track_artist_text(const char *text)
{
    set_text(track_artist, text);
    if (ambient_artist != NULL) {
        set_text(ambient_artist, text);
    }
}

static void release_ambient_vinyl(void)
{
    if (ambient_cover != NULL &&
        lv_image_get_src(ambient_cover) == &ambient_vinyl_descriptor) {
        lv_image_set_src(ambient_cover, &default_cover_descriptor);
        lv_obj_set_pos(ambient_cover, 30, 46);
        lv_obj_set_size(ambient_cover, AMBIENT_VINYL_SIZE, AMBIENT_VINYL_SIZE);
        lv_image_set_inner_align(ambient_cover, LV_IMAGE_ALIGN_CENTER);
        lv_image_set_scale(ambient_cover,
                           (AMBIENT_VINYL_SIZE * LV_SCALE_NONE) / BOOT_SPLASH_COVER_SIZE);
        lv_image_set_pivot(ambient_cover, (int32_t)(BOOT_SPLASH_COVER_SIZE / 2U),
                           (int32_t)(BOOT_SPLASH_COVER_SIZE / 2U));
        lv_image_set_rotation(ambient_cover, (int32_t)last_vinyl_angle);
    }
    if (ambient_vinyl_buf != NULL) {
        lv_image_cache_drop(&ambient_vinyl_descriptor);
        lv_draw_buf_destroy(ambient_vinyl_buf);
        ambient_vinyl_buf = NULL;
        memset(&ambient_vinyl_descriptor, 0, sizeof ambient_vinyl_descriptor);
    }
}

static void release_ambient_art_caches(void)
{
    if (ambient_cover != NULL &&
        lv_image_get_src(ambient_cover) == &ambient_cover_thumb_descriptor) {
        lv_image_set_src(ambient_cover, &default_cover_descriptor);
    }
    if (ambient_cover_thumb != NULL) {
        lv_image_cache_drop(&ambient_cover_thumb_descriptor);
        lv_draw_buf_destroy(ambient_cover_thumb);
        ambient_cover_thumb = NULL;
        memset(&ambient_cover_thumb_descriptor, 0, sizeof ambient_cover_thumb_descriptor);
    }
    if (ambient_backdrop_img != NULL) {
        lv_obj_add_flag(ambient_backdrop_img, LV_OBJ_FLAG_HIDDEN);
        if (lv_image_get_src(ambient_backdrop_img) == &ambient_backdrop_full_descriptor) {
            lv_image_set_src(ambient_backdrop_img, &ambient_backdrop_descriptor);
        }
    }
    if (ambient_backdrop_buf != NULL) {
        lv_image_cache_drop(&ambient_backdrop_full_descriptor);
        lv_draw_buf_destroy(ambient_backdrop_buf);
        ambient_backdrop_buf = NULL;
        memset(&ambient_backdrop_full_descriptor, 0, sizeof ambient_backdrop_full_descriptor);
    }
}

static void release_now_art_caches(void)
{
    if (cover != NULL && lv_image_get_src(cover) == &cover_thumb_descriptor) {
        lv_image_set_src(cover, &default_cover_descriptor);
    }
    if (cover_thumb_pixels != NULL) {
        lv_image_cache_drop(&cover_thumb_descriptor);
        lv_draw_buf_destroy(cover_thumb_pixels);
        cover_thumb_pixels = NULL;
        memset(&cover_thumb_descriptor, 0, sizeof cover_thumb_descriptor);
    }
    if (now_backdrop_img != NULL) {
        lv_obj_add_flag(now_backdrop_img, LV_OBJ_FLAG_HIDDEN);
        if (lv_image_get_src(now_backdrop_img) == &now_backdrop_descriptor) {
            lv_image_set_src(now_backdrop_img, &ambient_backdrop_descriptor);
        }
    }
    if (now_backdrop_buf != NULL) {
        lv_image_cache_drop(&now_backdrop_descriptor);
        lv_draw_buf_destroy(now_backdrop_buf);
        now_backdrop_buf = NULL;
        memset(&now_backdrop_descriptor, 0, sizeof now_backdrop_descriptor);
    }
}

static bool build_upscaled_backdrop(lv_draw_buf_t **buf_slot, lv_image_dsc_t *dsc_slot,
                                    uint32_t dst_w, uint32_t dst_h, uint8_t opa)
{
    lv_draw_buf_t *buf;
    if (!ambient_backdrop_valid) {
        return false;
    }
    buf = lv_draw_buf_create(dst_w, dst_h, LV_COLOR_FORMAT_RGB565, dst_w * sizeof(uint16_t));
    if (buf == NULL) {
        return false;
    }
    if (!ui_artwork_upscale_backdrop(ambient_backdrop_pixels,
                                     UI_AMBIENT_BACKDROP_W, UI_AMBIENT_BACKDROP_H,
                                     (uint16_t *)buf->data, buf->header.stride / sizeof(uint16_t),
                                     dst_w, dst_h, UI_BG_DEEP, opa)) {
        lv_draw_buf_destroy(buf);
        return false;
    }
    *buf_slot = buf;
    memset(dsc_slot, 0, sizeof *dsc_slot);
    dsc_slot->header = buf->header;
    dsc_slot->data_size = buf->data_size;
    dsc_slot->data = buf->data;
    return true;
}

static void ensure_ambient_vinyl_ready(void)
{
    if (ambient_vinyl_buf != NULL) {
        return;
    }
    ambient_vinyl_buf = lv_draw_buf_create(AMBIENT_VINYL_SIZE, AMBIENT_VINYL_SIZE,
                                           LV_COLOR_FORMAT_RGB565A8,
                                           AMBIENT_VINYL_SIZE * sizeof(uint16_t));
    if (ambient_vinyl_buf == NULL) {
        return;
    }
    boot_splash_render_vinyl((uint16_t *)ambient_vinyl_buf->data, AMBIENT_VINYL_SIZE, 0U, false);
    fill_vinyl_circular_alpha(ambient_vinyl_buf->data +
                              (size_t)AMBIENT_VINYL_SIZE * AMBIENT_VINYL_SIZE * sizeof(uint16_t),
                              AMBIENT_VINYL_SIZE);
    memset(&ambient_vinyl_descriptor, 0, sizeof ambient_vinyl_descriptor);
    ambient_vinyl_descriptor.header = ambient_vinyl_buf->header;
    ambient_vinyl_descriptor.data_size = ambient_vinyl_buf->data_size;
    ambient_vinyl_descriptor.data = ambient_vinyl_buf->data;
}

static void start_ambient_cover_fade_in(bool animate)
{
    if (ambient_cover == NULL) {
        return;
    }
    lv_anim_delete(ambient_cover, anim_set_img_opa);
    if (animate && initialized && !boot_active && active_screen == SCREEN_AMBIENT) {
        lv_obj_set_style_image_opa(ambient_cover, LV_OPA_TRANSP, 0);
        start_eased_anim(ambient_cover, anim_set_img_opa, LV_OPA_TRANSP, LV_OPA_COVER,
                         COVER_FADE_MS, NULL);
    } else {
        lv_obj_set_style_image_opa(ambient_cover, LV_OPA_COVER, 0);
    }
}

static void sync_ambient_cover(bool animate)
{
    PlayerDiagnostics snap;
    if (ambient_cover == NULL) {
        return;
    }
    player_get_diagnostics(&snap);
    if (ambient_mode_is_standby(&snap)) {
        if (ambient_backdrop_img != NULL) {
            lv_obj_add_flag(ambient_backdrop_img, LV_OBJ_FLAG_HIDDEN);
        }
        return;
    }
    if (cover_pixels != NULL) {
        uint32_t max_dim = cover_pixels->header.w > cover_pixels->header.h ?
                           cover_pixels->header.w : cover_pixels->header.h;
        release_ambient_vinyl();
        if (ambient_backdrop_img != NULL) {
            if (ambient_backdrop_valid) {
                if (active_screen == SCREEN_AMBIENT && !decoding_cover &&
                    ambient_backdrop_buf == NULL) {
                    (void)build_upscaled_backdrop(&ambient_backdrop_buf,
                                                  &ambient_backdrop_full_descriptor,
                                                  DISPLAY_WIDTH, DISPLAY_HEIGHT, 180U);
                }
                if (ambient_backdrop_buf != NULL) {
                    lv_image_set_src(ambient_backdrop_img, &ambient_backdrop_full_descriptor);
                    lv_image_set_scale_x(ambient_backdrop_img, LV_SCALE_NONE);
                    lv_image_set_scale_y(ambient_backdrop_img, LV_SCALE_NONE);
                    lv_image_set_antialias(ambient_backdrop_img, false);
                    lv_obj_set_style_image_opa(ambient_backdrop_img, LV_OPA_COVER, 0);
                } else {
                    lv_image_set_src(ambient_backdrop_img, &ambient_backdrop_descriptor);
                    lv_image_set_scale_x(ambient_backdrop_img,
                                         (DISPLAY_WIDTH * LV_SCALE_NONE) / UI_AMBIENT_BACKDROP_W);
                    lv_image_set_scale_y(ambient_backdrop_img,
                                         (DISPLAY_HEIGHT * LV_SCALE_NONE) / UI_AMBIENT_BACKDROP_H);
                    lv_image_set_antialias(ambient_backdrop_img, true);
                    lv_obj_set_style_image_opa(ambient_backdrop_img, 180, 0);
                }
                lv_obj_remove_flag(ambient_backdrop_img, LV_OBJ_FLAG_HIDDEN);
                lv_obj_invalidate(ambient_backdrop_img);
            } else {
                lv_obj_add_flag(ambient_backdrop_img, LV_OBJ_FLAG_HIDDEN);
            }
        }
        if (ambient_cover_glow != NULL) {
            lv_obj_set_pos(ambient_cover_glow, 18, 34);
            lv_obj_set_size(ambient_cover_glow, 204, 204);
            lv_obj_set_style_radius(ambient_cover_glow, 16, 0);
            lv_obj_set_style_bg_color(ambient_cover_glow,
                                      lv_color_hex(active_palette.surface_tint), 0);
        }
        if (active_screen == SCREEN_AMBIENT && !decoding_cover && ambient_cover_thumb == NULL) {
            ambient_cover_thumb = ui_artwork_downscale_cover(cover_pixels, AMBIENT_COVER_SIZE);
            if (ambient_cover_thumb != NULL) {
                uint32_t min_d = ambient_cover_thumb->header.w < ambient_cover_thumb->header.h ?
                                 ambient_cover_thumb->header.w : ambient_cover_thumb->header.h;
                uint32_t rad = (min_d * COVER_CORNER_RADIUS_PX) / BOOT_SPLASH_COVER_SIZE;
                if (rad >= 2U) {
                    ui_artwork_apply_rounded_mask(ambient_cover_thumb, rad);
                }
                memset(&ambient_cover_thumb_descriptor, 0, sizeof ambient_cover_thumb_descriptor);
                ambient_cover_thumb_descriptor.header = ambient_cover_thumb->header;
                ambient_cover_thumb_descriptor.data_size = ambient_cover_thumb->data_size;
                ambient_cover_thumb_descriptor.data = ambient_cover_thumb->data;
            }
        }
        if (ambient_cover_thumb != NULL) {
            lv_image_set_src(ambient_cover, &ambient_cover_thumb_descriptor);
            lv_image_set_scale(ambient_cover, LV_SCALE_NONE);
            lv_image_set_antialias(ambient_cover, false);
        } else {
            lv_image_set_src(ambient_cover, &cover_descriptor);
            lv_image_set_scale(ambient_cover, (AMBIENT_COVER_SIZE * LV_SCALE_NONE) / max_dim);
            lv_image_set_antialias(ambient_cover, true);
        }
        lv_obj_set_pos(ambient_cover, 20, 36);
        lv_obj_set_size(ambient_cover, AMBIENT_COVER_SIZE, AMBIENT_COVER_SIZE);
        lv_image_set_inner_align(ambient_cover, LV_IMAGE_ALIGN_CENTER);
        lv_image_set_rotation(ambient_cover, 0);
        lv_image_set_pivot(ambient_cover, LV_PCT(50), LV_PCT(50));
        start_ambient_cover_fade_in(animate);
        return;
    }

    release_ambient_art_caches();
    if (ambient_cover_glow != NULL) {
        lv_obj_set_pos(ambient_cover_glow, 28, 44);
        lv_obj_set_size(ambient_cover_glow, 184, 184);
        lv_obj_set_style_radius(ambient_cover_glow, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(ambient_cover_glow, lv_color_hex(0x101B27U), 0);
    }
    if (active_screen == SCREEN_AMBIENT && !decoding_cover) {
        ensure_ambient_vinyl_ready();
        if (ambient_vinyl_buf != NULL) {
            lv_image_set_src(ambient_cover, &ambient_vinyl_descriptor);
            lv_obj_set_pos(ambient_cover, 30, 46);
            lv_obj_set_size(ambient_cover, AMBIENT_VINYL_SIZE, AMBIENT_VINYL_SIZE);
            lv_image_set_inner_align(ambient_cover, LV_IMAGE_ALIGN_CENTER);
            lv_image_set_scale(ambient_cover, LV_SCALE_NONE);
            lv_image_set_pivot(ambient_cover, (int32_t)(AMBIENT_VINYL_SIZE / 2U),
                               (int32_t)(AMBIENT_VINYL_SIZE / 2U));
            lv_image_set_rotation(ambient_cover, (int32_t)last_vinyl_angle);
            lv_image_set_antialias(ambient_cover, false);
            start_ambient_cover_fade_in(animate);
            return;
        }
    } else {
        release_ambient_vinyl();
    }
    lv_image_set_src(ambient_cover, &default_cover_descriptor);
    lv_obj_set_pos(ambient_cover, 30, 46);
    lv_obj_set_size(ambient_cover, AMBIENT_VINYL_SIZE, AMBIENT_VINYL_SIZE);
    lv_image_set_inner_align(ambient_cover, LV_IMAGE_ALIGN_CENTER);
    lv_image_set_scale(ambient_cover,
                       (AMBIENT_VINYL_SIZE * LV_SCALE_NONE) / BOOT_SPLASH_COVER_SIZE);
    lv_image_set_pivot(ambient_cover, (int32_t)(BOOT_SPLASH_COVER_SIZE / 2U),
                       (int32_t)(BOOT_SPLASH_COVER_SIZE / 2U));
    lv_image_set_rotation(ambient_cover, (int32_t)last_vinyl_angle);
    lv_image_set_antialias(ambient_cover, false);
    start_ambient_cover_fade_in(animate);
}

static void bind_default_cover(bool update_palette)
{
    ambient_backdrop_valid = false;
    release_now_art_caches();
    last_vinyl_angle = 0U;
    last_vinyl_tick = lv_tick_get();
    lv_image_set_src(cover, &default_cover_descriptor);
    lv_obj_set_size(cover, BOOT_SPLASH_COVER_SIZE, BOOT_SPLASH_COVER_SIZE);
    lv_image_set_inner_align(cover, LV_IMAGE_ALIGN_CENTER);
    lv_image_set_scale(cover, LV_SCALE_NONE);
    lv_image_set_pivot(cover, (int32_t)(BOOT_SPLASH_COVER_SIZE / 2U),
                       (int32_t)(BOOT_SPLASH_COVER_SIZE / 2U));
    lv_image_set_rotation(cover, 0);
    lv_image_set_antialias(cover, false);
    lv_obj_set_style_radius(cover, 0, 0);
    lv_obj_set_style_clip_corner(cover, false, 0);
    start_cover_fade_in(true);
    sync_ambient_cover(true);
    if (update_palette) {
        transition_dynamic_palette(NULL);
    }
}

static void clear_visuals(bool preserve_palette)
{
    if (decoding_cover) {
        cancel_cover_decode = true;
    }
    release_now_art_caches();
    release_ambient_art_caches();
    lv_image_set_src(cover, &default_cover_descriptor);
    if (ambient_cover != NULL &&
        lv_image_get_src(ambient_cover) == &cover_descriptor) {
        lv_image_set_src(ambient_cover, &default_cover_descriptor);
    }
    lv_image_cache_drop(&cover_descriptor);
    if (cover_pixels != NULL) {
        lv_draw_buf_destroy(cover_pixels);
        cover_pixels = NULL;
    }
    bind_default_cover(!preserve_palette);
    visuals = NULL;
    lyrics_generation = UINT32_MAX;
    lyric_offset_ms = 0;
    current_lyric_line = -1;
    refresh_lyric_offset_label();
    cover_generation = UINT32_MAX;
    title_drawn_generation = UINT32_MAX;
    persisted_meta_generation = UINT32_MAX;
    preserve_resumed_meta = false;
    seek_in_flight = false;
    seek_snap_until_ms = 0U;
    lv_label_set_text(lyric_preview, "");
    lv_label_set_text(lyric_prev, "");
    lv_label_set_text(lyric_curr, "");
    lv_label_set_text(lyric_next, "");
    if (ambient_lyric_curr != NULL) {
        lv_label_set_text(ambient_lyric_curr, "");
    }
    if (ambient_lyric_next != NULL) {
        lv_label_set_text(ambient_lyric_next, "");
    }
}

static uint32_t screen_timeout_ms(uint8_t mode)
{
    if (mode == (uint8_t)PERSIST_SCREEN_TIMEOUT_30S) {
        return 30000U;
    }
    if (mode == (uint8_t)PERSIST_SCREEN_TIMEOUT_OFF) {
        return 0U;
    }
    if (mode == (uint8_t)PERSIST_SCREEN_TIMEOUT_AMBIENT) {
        return AMBIENT_TIMEOUT_MS;
    }
    return 60000U;
}

static const char *screen_timeout_caption(uint8_t mode)
{
    if (mode == (uint8_t)PERSIST_SCREEN_TIMEOUT_30S) {
        return "Sleep: 30s";
    }
    if (mode == (uint8_t)PERSIST_SCREEN_TIMEOUT_OFF) {
        return "Sleep: Off";
    }
    if (mode == (uint8_t)PERSIST_SCREEN_TIMEOUT_AMBIENT) {
        return "Sleep: Amb";
    }
    return "Sleep: 60s";
}

static void refresh_sleep_button(void)
{
    set_button_text(stats_sleep_button, screen_timeout_caption(persist_state.screen_timeout_mode));
    set_button_accent(stats_sleep_button,
                      persist_state.screen_timeout_mode != (uint8_t)PERSIST_SCREEN_TIMEOUT_OFF);
}

static void show_screen(ActiveScreen screen)
{
    ActiveScreen prev_screen = active_screen;
    bool animate = initialized && !boot_active && (screen != prev_screen) &&
                   (screen != SCREEN_OTA) && (prev_screen != SCREEN_OTA);
    lv_obj_t *target;

    if (prev_screen == SCREEN_LIBRARY && screen != SCREEN_LIBRARY && track_list != NULL) {
        list_win.saved_scroll_y[active_tab] =
            ui_list_clamp_scroll(list_win.total_items, lv_obj_get_scroll_y(track_list));
    }
    if (prev_screen == SCREEN_AMBIENT && screen != SCREEN_AMBIENT) {
        release_ambient_vinyl();
        release_ambient_art_caches();
        hide_ambient_controls_immediate();
    }

    active_screen = screen;

    lv_anim_delete(library_view, NULL);
    lv_anim_delete(now_view, NULL);
    lv_anim_delete(stats_view, NULL);
    lv_anim_delete(usb_view, NULL);
    if (ota_view != NULL) {
        lv_anim_delete(ota_view, NULL);
        lv_obj_add_flag(ota_view, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_x(ota_view, 0);
        lv_obj_set_style_opa(ota_view, LV_OPA_COVER, 0);
    }
    if (ambient_view != NULL) {
        lv_anim_delete(ambient_view, NULL);
        lv_obj_add_flag(ambient_view, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_x(ambient_view, 0);
        lv_obj_set_style_opa(ambient_view, LV_OPA_COVER, 0);
    }

    lv_obj_add_flag(library_view, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(now_view, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(stats_view, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(usb_view, LV_OBJ_FLAG_HIDDEN);

    lv_obj_set_x(library_view, 0);
    lv_obj_set_style_opa(library_view, LV_OPA_COVER, 0);
    lv_obj_set_x(now_view, 0);
    lv_obj_set_style_opa(now_view, LV_OPA_COVER, 0);
    lv_obj_set_x(stats_view, 0);
    lv_obj_set_style_opa(stats_view, LV_OPA_COVER, 0);
    lv_obj_set_x(usb_view, 0);
    lv_obj_set_style_opa(usb_view, LV_OPA_COVER, 0);

    if (screen == SCREEN_AMBIENT || screen == SCREEN_OTA) {
        lv_obj_add_flag(header_bar, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_remove_flag(header_bar, LV_OBJ_FLAG_HIDDEN);
    }

    lv_obj_add_flag(tab_all, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(tab_formats, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(tab_folders, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(tab_playlists, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(tab_favs, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(stats_button, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(usb_button, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(navigation, LV_OBJ_FLAG_HIDDEN);

    lv_obj_add_flag(screen_title, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(fav_button, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(vis_button, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(audio_button, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(lyrics_toggle, LV_OBJ_FLAG_HIDDEN);

    lv_obj_add_flag(stats_sleep_button, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(stats_off_button, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(stats_back_button, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(usb_exit_hdr_button, LV_OBJ_FLAG_HIDDEN);

    if (screen == SCREEN_OTA && ota_view != NULL) {
        target = ota_view;
        lv_obj_remove_flag(ota_view, LV_OBJ_FLAG_HIDDEN);
    } else if (screen == SCREEN_AMBIENT && ambient_view != NULL) {
        PlayerDiagnostics snap;
        player_get_diagnostics(&snap);
        target = ambient_view;
        lv_obj_remove_flag(ambient_view, LV_OBJ_FLAG_HIDDEN);
        hide_ambient_controls_immediate();
        last_vinyl_tick = lv_tick_get();
        drawn_ambient_standby_valid = false;
        refresh_ambient_clock_views(&snap);
    } else if (screen == SCREEN_NOW) {
        target = now_view;
        lv_obj_remove_flag(now_view, LV_OBJ_FLAG_HIDDEN);
        if (cover_pixels == NULL && cover != NULL) {
            lv_image_set_rotation(cover, (int32_t)last_vinyl_angle);
            last_vinyl_tick = lv_tick_get();
        }
        lv_obj_set_pos(screen_title, 10, 10);
        lv_obj_set_size(screen_title, 118, 20);
        set_text(screen_title, "Now playing");
        lv_obj_remove_flag(screen_title, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(fav_button, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(vis_button, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(audio_button, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(lyrics_toggle, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_pos(navigation, 386, 5);
        lv_obj_set_size(navigation, 86, 28);
        set_button_text(navigation, "Library");
        set_button_accent(navigation, false);
        lv_obj_remove_flag(navigation, LV_OBJ_FLAG_HIDDEN);
        refresh_header_fav_button();
    } else if (screen == SCREEN_STATS) {
        target = stats_view;
        lv_obj_remove_flag(stats_view, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_pos(screen_title, 10, 10);
        lv_obj_set_size(screen_title, 184, 20);
        set_text(screen_title, "System stats");
        lv_obj_remove_flag(screen_title, LV_OBJ_FLAG_HIDDEN);
        refresh_sleep_button();
        lv_obj_remove_flag(stats_sleep_button, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(stats_off_button, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(stats_back_button, LV_OBJ_FLAG_HIDDEN);
        stats_force_refresh = true;
    } else if (screen == SCREEN_USB) {
        target = usb_view;
        lv_obj_remove_flag(usb_view, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_pos(screen_title, 10, 10);
        lv_obj_set_size(screen_title, 220, 20);
        set_text(screen_title, "USB card reader");
        lv_obj_remove_flag(screen_title, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(usb_exit_hdr_button, LV_OBJ_FLAG_HIDDEN);
    } else {
        target = library_view;
        lv_obj_remove_flag(library_view, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(tab_all, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(tab_formats, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(tab_folders, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(tab_playlists, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(tab_favs, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(stats_button, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(usb_button, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_pos(navigation, 408, 5);
        lv_obj_set_size(navigation, 64, 28);
        set_button_text(navigation, "Now");
        set_button_accent(navigation, selected >= 0);
        lv_obj_remove_flag(navigation, LV_OBJ_FLAG_HIDDEN);
        update_tab_accents();
    }

    refresh_browse_state_snapshot();

    if (animate) {
        if (screen == SCREEN_AMBIENT || prev_screen == SCREEN_AMBIENT) {
            lv_obj_set_x(target, 0);
            lv_obj_set_style_opa(target, LV_OPA_COVER, 0);
        } else {
            int32_t start_x = ((int)screen > (int)prev_screen) ? SCREEN_SLIDE_PX : -SCREEN_SLIDE_PX;
            lv_obj_set_x(target, start_x);
            lv_obj_set_style_opa(target, LV_OPA_COVER, 0);
            start_eased_anim(target, anim_set_x, start_x, 0, SCREEN_ANIM_MS, NULL);
        }
    } else {
        lv_obj_set_x(target, 0);
        lv_obj_set_style_opa(target, LV_OPA_COVER, 0);
    }
}

static void show_now(bool value)
{
    show_screen(value ? SCREEN_NOW : SCREEN_LIBRARY);
}

static void rebuild_library(const PlayerLibrary *library);
static void sync_list_window(int32_t scroll_y, bool force_rebind);

static void navigation_event(lv_event_t *event)
{
    (void)event;
    if (active_screen == SCREEN_NOW) {
        PlayerLibrary library;
        show_screen(SCREEN_LIBRARY);
        player_get_library(&library);
        rebuild_library(&library);
    } else {
        show_screen(SCREEN_NOW);
    }
}

static bool start_track_core_ex(uint32_t index, uint32_t start_ms, bool is_alarm)
{
    PlayerDiagnostics before;
    PlayerControlResult result;
    if (!player_library_path(index, scratch_path, sizeof scratch_path)) {
        notify_result(PLAYER_CONTROL_INVALID);
        return false;
    }
    player_get_diagnostics(&before);
    result = player_request(PLAYER_COMMAND_PLAY, scratch_path, start_ms);
    notify_result(result);
    if (result != PLAYER_CONTROL_OK) {
        return false;
    }
    {
        PlayerDiagnostics after;
        bool was_preloaded_same = !is_alarm && preloaded_resume && selected == (int32_t)index;
        const char *separator;
        const char *filename;
        size_t folder_bytes;

        if (is_alarm) {
            save_alarm_resume_snapshot();
            alarm_playback_active = true;
            pending_track_qspi_flush = false;
        } else {
            alarm_playback_active = false;
            alarm_resume_snapshot.valid = false;
            alarm_pending_pause = false;
            alarm_pending_stop = false;
        }
        net_audio_ui_active = false;
        net_audio_ui_is_stream = false;

        clear_visuals(true);
        preserve_resumed_meta = was_preloaded_same &&
                                (persist_state.last_title[0] != '\0' ||
                                 persist_state.last_artist[0] != '\0');
        persisted_meta_generation = UINT32_MAX;
        selected = (int32_t)index;
        if (is_alarm) {
            uint32_t slot;
            active_queue_pos = -1;
            removed_queue_slot = 0U;
            for (slot = 0U; slot < active_queue_count; ++slot) {
                if (active_queue[slot] == (uint16_t)index) {
                    active_queue_pos = (int32_t)slot;
                    removed_queue_slot = slot;
                    break;
                }
            }
        }
        preloaded_resume = false;
        resume_position_ms = 0U;
        resume_duration_ms = 0U;
        memcpy(current_path, scratch_path, strlen(scratch_path) + 1U);
        current_track_hash = playlist_path_hash(current_path);
        refresh_header_fav_button();

        if (!is_alarm) {
            separator = strrchr(current_path, '/');
            filename = separator != NULL ? separator + 1 : current_path;
            folder_bytes = separator != NULL ? (size_t)(separator - current_path) : 0U;
            if (!was_preloaded_same) {
                copy_utf8_clean(persist_state.last_title, sizeof persist_state.last_title, filename);
                memcpy(scratch_path, current_path, folder_bytes);
                scratch_path[folder_bytes] = '\0';
                copy_utf8_clean(persist_state.last_artist, sizeof persist_state.last_artist, scratch_path);
                persist_state.last_duration_ms = 0U;
            }
            persist_state.last_track_hash = current_track_hash;
            persist_state.last_position_ms = start_ms;
            persist_dirty_bkp = true;
        }
        last_checkpoint_tick = lv_tick_get();

        player_get_diagnostics(&after);
        pending_switch = after.command_pending || after.generation == before.generation;
        pending_ui_start = pending_switch;
        if (!pending_switch) {
            synced_generation = after.generation;
        }
        if (!is_alarm) {
            pending_track_qspi_flush = true;
            track_qspi_deadline = lv_tick_get() + 120U;
        }
        pending_from_generation = before.generation;
        cover_ready_at = lv_tick_get() + 80U;
        if (active_screen == SCREEN_LIBRARY) {
            show_screen(SCREEN_NOW);
        }
    }
    return true;
}

static bool start_track_core(uint32_t index, uint32_t start_ms)
{
    return start_track_core_ex(index, start_ms, false);
}

static void sync_external_track(uint32_t index, const char *path, uint64_t hash)
{
    uint32_t slot;
    clear_visuals(true);
    preserve_resumed_meta = false;
    persisted_meta_generation = UINT32_MAX;
    selected = (int32_t)index;
    preloaded_resume = false;
    resume_position_ms = 0U;
    resume_duration_ms = 0U;
    memcpy(current_path, path, strlen(path) + 1U);
    current_track_hash = hash;
    if (alarm_clock_state(&alarm_clock) != ALARM_STATE_IDLE &&
        (!alarm_playback_active || (int32_t)index != alarm_track_index)) {
        notify_alarm_manual_transport(false);
    }
    for (slot = 0U; slot < active_queue_count; ++slot) {
        if (active_queue[slot] == (uint16_t)index) {
            active_queue_pos = (int32_t)slot;
            removed_queue_slot = slot;
            break;
        }
    }
    refresh_header_fav_button();
    cover_ready_at = lv_tick_get() + 80U;
    last_activity_ms = lv_tick_get();
    if (active_screen == SCREEN_LIBRARY) {
        show_screen(SCREEN_NOW);
    }
}

static bool start_queue_slot(uint32_t slot)
{
    if (slot >= active_queue_count) {
        return false;
    }
    if (start_track_core(active_queue[slot], 0U)) {
        active_queue_pos = (int32_t)slot;
        removed_queue_slot = slot;
        return true;
    }
    return false;
}

static void handle_container_item_click(const RowItem *item)
{
    PlayerLibrary library;
    if (item == NULL) {
        return;
    }
    player_get_library(&library);
    if (item->kind == ROW_KIND_FORMAT) {
        if (item->item_index < view_format_count) {
            opened_format = view_formats[item->item_index];
            list_win.saved_scroll_y[BROWSER_TAB_FORMATS] = 0;
            rebuild_library(&library);
        }
    } else if (item->kind == ROW_KIND_FOLDER) {
        uint32_t total_subs = 0U;
        player_list_folder_filtered(current_folder,
                                    ui_list_filter_to_audio_format(list_win.filter),
                                    &total_subs, item->item_index,
                                    &scratch_subfolder, 1U, NULL, NULL, 0U);
        if (item->item_index < total_subs && scratch_subfolder.path[0] != '\0') {
            copy_utf8_clean(current_folder, sizeof current_folder, scratch_subfolder.path);
            list_win.saved_scroll_y[active_tab] = 0;
            rebuild_library(&library);
        }
    } else if (item->kind == ROW_KIND_PLAYLIST) {
        PlaylistInfo info;
        if (player_playlist_info(item->item_index, &info)) {
            opened_playlist = (int32_t)item->item_index;
            copy_utf8_clean(opened_playlist_name, sizeof opened_playlist_name, info.name);
            opened_playlist_hash = info.path_hash;
            list_win.saved_scroll_y[active_tab] = 0;
            rebuild_library(&library);
        }
    }
}

static void handle_track_item_click(const RowItem *item)
{
    uint32_t track_index;
    uint32_t queue_offset;
    if (item == NULL || item->kind != ROW_KIND_TRACK) {
        return;
    }
    track_index = item->item_index;
    queue_offset = item->queue_offset;
    if (!start_track_core(track_index, 0U)) {
        return;
    }
    notify_alarm_manual_transport(false);
    if (active_tab == BROWSER_TAB_FORMATS && opened_format != AUDIO_FORMAT_UNKNOWN) {
        uint32_t count = view_track_count <= LIBRARY_MAX_TRACKS ? view_track_count : LIBRARY_MAX_TRACKS;
        if (count > 0U) {
            memcpy(active_queue, view_tracks, count * sizeof active_queue[0]);
        }
        active_queue_count = count;
        active_queue_kind = PERSIST_QUEUE_FORMAT;
        active_queue_filter = ui_list_filter_from_audio_format(opened_format);
        active_queue_hash = 0ULL;
    } else if (list_win.filter != UI_FORMAT_FILTER_ALL) {
        uint32_t count = view_track_count <= LIBRARY_MAX_TRACKS ? view_track_count : LIBRARY_MAX_TRACKS;
        if (count > 0U) {
            memcpy(active_queue, view_tracks, count * sizeof active_queue[0]);
        }
        active_queue_count = count;
        active_queue_filter = list_win.filter;
        if (active_tab == BROWSER_TAB_FOLDERS) {
            active_queue_kind = PERSIST_QUEUE_FOLDER;
            active_queue_hash = playlist_path_hash(current_folder);
        } else if (active_tab == BROWSER_TAB_PLAYLISTS && opened_playlist >= 0) {
            active_queue_kind = PERSIST_QUEUE_PLAYLIST;
            active_queue_hash = opened_playlist_hash;
        } else if (active_tab == BROWSER_TAB_FAVS) {
            active_queue_kind = PERSIST_QUEUE_FAVORITES;
            active_queue_hash = 0ULL;
        } else {
            active_queue_kind = PERSIST_QUEUE_ALL;
            active_queue_hash = 0ULL;
        }
    } else if (active_tab == BROWSER_TAB_FOLDERS) {
        uint32_t count = 0U;
        player_list_folder(current_folder, NULL, 0U, NULL, 0U,
                           active_queue, &count, LIBRARY_MAX_TRACKS);
        active_queue_count = count;
        active_queue_kind = PERSIST_QUEUE_FOLDER;
        active_queue_filter = UI_FORMAT_FILTER_ALL;
        active_queue_hash = playlist_path_hash(current_folder);
    } else if (active_tab == BROWSER_TAB_PLAYLISTS && opened_playlist >= 0) {
        active_queue_count = player_playlist_tracks((uint32_t)opened_playlist,
                                                    active_queue, LIBRARY_MAX_TRACKS);
        active_queue_kind = PERSIST_QUEUE_PLAYLIST;
        active_queue_filter = UI_FORMAT_FILTER_ALL;
        active_queue_hash = opened_playlist_hash;
    } else if (active_tab == BROWSER_TAB_FAVS) {
        active_queue_count = collect_favorite_tracks(active_queue, LIBRARY_MAX_TRACKS);
        active_queue_kind = PERSIST_QUEUE_FAVORITES;
        active_queue_filter = UI_FORMAT_FILTER_ALL;
        active_queue_hash = 0ULL;
    } else {
        PlayerLibrary library;
        player_get_library(&library);
        populate_all_queue(&library);
    }
    if (queue_offset < active_queue_count && active_queue[queue_offset] == (uint16_t)track_index) {
        active_queue_pos = (int32_t)queue_offset;
    } else {
        uint32_t i;
        active_queue_pos = -1;
        for (i = 0U; i < active_queue_count; ++i) {
            if (active_queue[i] == (uint16_t)track_index) {
                active_queue_pos = (int32_t)i;
                break;
            }
        }
    }
    removed_queue_slot = active_queue_pos >= 0 ? (uint32_t)active_queue_pos : 0U;
    active_queue_revision++;
    persist_state.queue_kind = (uint8_t)active_queue_kind;
    persist_state.queue_hash = active_queue_hash;
    persist_state.queue_format_filter = (uint8_t)active_queue_filter;
    if (play_mode == PLAY_MODE_SHUFFLE && active_queue_count > 0U) {
        build_shuffle_cycle(active_queue_count, active_queue_pos, -1);
        shuffle_queue_revision = active_queue_revision;
    }
    refresh_browse_state_snapshot();
}

static void list_row_event(lv_event_t *event)
{
    const ListRowSlot *slot = lv_event_get_user_data(event);
    if (slot == NULL || !slot->active) {
        return;
    }
    if (slot->item.kind == ROW_KIND_TRACK) {
        handle_track_item_click(&slot->item);
    } else {
        handle_container_item_click(&slot->item);
    }
}

static void toggle_favorite_by_hash(uint64_t track_hash)
{
    PlayerDiagnostics player;
    PlayerLibrary library;
    bool now_favorite = false;
    if (track_hash == 0ULL) {
        return;
    }
    if (!persist_toggle_favorite(&persist_state, track_hash, &now_favorite)) {
        return;
    }
    persist_dirty_bkp = true;
    persist_dirty_flash = true;
    refresh_fav_snapshot();
    refresh_header_fav_button();
    if (active_queue_kind == PERSIST_QUEUE_FAVORITES) {
        sync_favorites_active_queue();
    }
    player_get_library(&library);
    rebuild_library(&library);
    player_get_diagnostics(&player);
    enabled(previous_button, can_step_prev());
    enabled(next_button, can_step_next());
    if (ambient_prev_btn != NULL) {
        enabled(ambient_prev_btn, can_step_prev());
    }
    if (ambient_next_btn != NULL) {
        enabled(ambient_next_btn, can_step_next());
    }
    show_toast(now_favorite ? "Added to Favs" : "Removed from Favs", -1, TOAST_DEFAULT_MS);
    (void)player;
}

static void header_fav_event(lv_event_t *event)
{
    PlayerDiagnostics snap;
    (void)event;
    player_get_diagnostics(&snap);
    if (is_net_audio_active(&snap)) {
        return;
    }
    toggle_favorite_by_hash(current_track_hash);
}

static void row_fav_event(lv_event_t *event)
{
    const ListRowSlot *slot = lv_event_get_user_data(event);
    if (slot != NULL && slot->active && slot->item.kind == ROW_KIND_TRACK) {
        toggle_favorite_by_hash(slot->item.track_hash);
    }
}

static void select_browser_tab(BrowserTab next_tab)
{
    PlayerLibrary library;
    if (track_list != NULL) {
        list_win.saved_scroll_y[active_tab] =
            ui_list_clamp_scroll(list_win.total_items, lv_obj_get_scroll_y(track_list));
    }
    if (next_tab == active_tab) {
        if (active_tab == BROWSER_TAB_FORMATS && opened_format != AUDIO_FORMAT_UNKNOWN) {
            opened_format = AUDIO_FORMAT_UNKNOWN;
            list_win.saved_scroll_y[active_tab] = 0;
        } else if (active_tab == BROWSER_TAB_FOLDERS && strcmp(current_folder, "0:") != 0) {
            copy_utf8_clean(current_folder, sizeof current_folder, "0:");
            list_win.saved_scroll_y[active_tab] = 0;
        } else if (active_tab == BROWSER_TAB_PLAYLISTS && opened_playlist >= 0) {
            opened_playlist = -1;
            opened_playlist_name[0] = '\0';
            opened_playlist_hash = 0ULL;
            list_win.saved_scroll_y[active_tab] = 0;
        } else {
            return;
        }
    } else {
        active_tab = next_tab;
    }
    update_tab_accents();
    player_get_library(&library);
    rebuild_library(&library);
}

static void tab_event(lv_event_t *event)
{
    lv_obj_t *target = lv_event_get_target(event);
    BrowserTab next_tab = BROWSER_TAB_ALL;
    if (target == tab_formats) {
        next_tab = BROWSER_TAB_FORMATS;
    } else if (target == tab_folders) {
        next_tab = BROWSER_TAB_FOLDERS;
    } else if (target == tab_playlists) {
        next_tab = BROWSER_TAB_PLAYLISTS;
    } else if (target == tab_favs) {
        next_tab = BROWSER_TAB_FAVS;
    }
    select_browser_tab(next_tab);
}

static void up_event(lv_event_t *event)
{
    PlayerLibrary library;
    (void)event;
    player_get_library(&library);
    if (active_tab == BROWSER_TAB_FORMATS && opened_format != AUDIO_FORMAT_UNKNOWN) {
        opened_format = AUDIO_FORMAT_UNKNOWN;
        list_win.saved_scroll_y[active_tab] = 0;
        rebuild_library(&library);
        return;
    }
    if (active_tab == BROWSER_TAB_FOLDERS) {
        if (playlist_parent_folder(current_folder, scratch_path, sizeof scratch_path)) {
            copy_utf8_clean(current_folder, sizeof current_folder, scratch_path);
            list_win.saved_scroll_y[active_tab] = 0;
            rebuild_library(&library);
            return;
        }
    } else if (active_tab == BROWSER_TAB_PLAYLISTS && opened_playlist >= 0) {
        opened_playlist = -1;
        opened_playlist_name[0] = '\0';
        opened_playlist_hash = 0ULL;
        list_win.saved_scroll_y[active_tab] = 0;
        rebuild_library(&library);
        return;
    }
    if (!view_library_scanning && list_win.scroll_y > 0 && track_list != NULL) {
        list_scroll_sync_guard = true;
        lv_anim_delete(track_list, NULL);
        lv_obj_scroll_to_y(track_list, 0, LV_ANIM_OFF);
        list_scroll_sync_guard = false;
        list_win.saved_scroll_y[active_tab] = 0;
        sync_list_window(0, false);
    }
}

static void apply_format_filter(UiFormatFilter next_filter, bool show_feedback)
{
    PlayerLibrary library;
    char toast_buf[24];
    if ((unsigned int)next_filter >= (unsigned int)UI_FORMAT_FILTER_COUNT) {
        return;
    }
    list_win.filter = next_filter;
    persist_state.format_filter = (uint8_t)next_filter;
    persist_dirty_bkp = true;
    persist_dirty_flash = true;
    list_win.saved_scroll_y[active_tab] = 0;
    player_get_library(&library);
    rebuild_library(&library);
    if (show_feedback) {
        (void)snprintf(toast_buf, sizeof toast_buf, "Filter: %s",
                       ui_list_filter_caption(list_win.filter));
        show_toast(toast_buf, -1, TOAST_DEFAULT_MS);
    }
}

static void filter_event(lv_event_t *event)
{
    UiFormatFilter next_filter;
    (void)event;
    if (active_tab == BROWSER_TAB_FORMATS) {
        return;
    }
    next_filter = (UiFormatFilter)(((unsigned int)list_win.filter + 1U) %
                                   (unsigned int)UI_FORMAT_FILTER_COUNT);
    apply_format_filter(next_filter, true);
}

static const char *mode_toast_text(PlayMode mode)
{
    if (mode == PLAY_MODE_REPEAT_ALL) return "Repeat All";
    if (mode == PLAY_MODE_REPEAT_ONE) return "Repeat One";
    if (mode == PLAY_MODE_SHUFFLE) return "Shuffle: On";
    return "Sequential";
}

static void set_play_mode(PlayMode next_mode, bool show_feedback)
{
    if ((unsigned int)next_mode >= 4U) {
        return;
    }
    play_mode = next_mode;
    if (play_mode == PLAY_MODE_SHUFFLE && active_queue_count > 0U) {
        build_shuffle_cycle(active_queue_count, active_queue_pos, -1);
        shuffle_queue_revision = active_queue_revision;
    }
    set_button_text(mode_button, mode_caption(play_mode));
    set_button_accent(mode_button, play_mode != PLAY_MODE_SEQUENTIAL);
    persist_state.play_mode = (uint8_t)play_mode;
    persist_dirty_bkp = true;
    persist_dirty_flash = true;
    if (show_feedback) {
        show_toast(mode_toast_text(play_mode), -1, TOAST_DEFAULT_MS);
    }
}

static void mode_event(lv_event_t *event)
{
    (void)event;
    set_play_mode((PlayMode)(((unsigned int)play_mode + 1U) % 4U), true);
}

static void step_previous_track(void)
{
    bool started = false;
    if (!can_step_prev()) {
        return;
    }
    if (play_mode == PLAY_MODE_SHUFFLE) {
        ensure_shuffle_ready();
        if (shuffle_count > 0U) {
            uint32_t next_pos = shuffle_pos > 0U ? shuffle_pos - 1U : shuffle_count - 1U;
            started = start_queue_slot(shuffle_order[next_pos]);
            if (started) {
                shuffle_pos = next_pos;
            }
        }
    } else if (play_mode == PLAY_MODE_REPEAT_ALL) {
        uint32_t slot = active_queue_pos >= 0 ?
                        ((uint32_t)active_queue_pos + active_queue_count - 1U) % active_queue_count :
                        (removed_queue_slot + active_queue_count - 1U) % active_queue_count;
        started = start_queue_slot(slot);
    } else {
        uint32_t slot = active_queue_pos >= 0 ?
                        (uint32_t)(active_queue_pos - 1) :
                        (removed_queue_slot - 1U);
        started = start_queue_slot(slot);
    }
    if (started) {
        notify_alarm_manual_transport(false);
    }
}

static void step_next_track(void)
{
    bool started = false;
    if (!can_step_next()) {
        return;
    }
    if (play_mode == PLAY_MODE_SHUFFLE) {
        ensure_shuffle_ready();
        if (shuffle_count > 0U) {
            ++shuffle_pos;
            if (shuffle_pos >= shuffle_count) {
                build_shuffle_cycle(active_queue_count, -1, active_queue_pos);
                shuffle_queue_revision = active_queue_revision;
            }
            started = start_queue_slot(shuffle_order[shuffle_pos]);
        }
    } else if (play_mode == PLAY_MODE_REPEAT_ALL) {
        uint32_t slot = active_queue_pos >= 0 ?
                        ((uint32_t)active_queue_pos + 1U) % active_queue_count :
                        (removed_queue_slot % active_queue_count);
        started = start_queue_slot(slot);
    } else {
        uint32_t slot = active_queue_pos >= 0 ?
                        (uint32_t)(active_queue_pos + 1) :
                        removed_queue_slot;
        started = start_queue_slot(slot);
    }
    if (started) {
        notify_alarm_manual_transport(false);
    }
}

static void toggle_play_pause_action(const PlayerDiagnostics *player)
{
    PlayerCommand command;
    PlayerControlResult result;

    if (player->audio_source == PLAYER_AUDIO_SOURCE_NET_STREAM) {
        if (player->state == PLAYER_PLAYING || player->state == PLAYER_DRAINING) {
            result = player_request(PLAYER_COMMAND_STOP, NULL, 0);
            notify_result(result);
            if (result == PLAYER_CONTROL_OK) {
                notify_alarm_manual_transport(true);
            }
        }
        return;
    }

    if (player->audio_source == PLAYER_AUDIO_SOURCE_NET_PCM) {
        if (player->state == PLAYER_PAUSED) {
            command = PLAYER_COMMAND_RESUME;
        } else if (player->state == PLAYER_PLAYING || player->state == PLAYER_DRAINING) {
            command = PLAYER_COMMAND_PAUSE;
        } else {
            return;
        }
        result = player_request(command, NULL, 0);
        notify_result(result);
        if (result == PLAYER_CONTROL_OK) {
            notify_alarm_manual_transport(false);
        }
        return;
    }

    if (player->state == PLAYER_PAUSED) {
        command = PLAYER_COMMAND_RESUME;
    } else if (player->state == PLAYER_PLAYING || player->state == PLAYER_DRAINING) {
        command = PLAYER_COMMAND_PAUSE;
    } else {
        bool started = false;
        if (player->state == PLAYER_STARTING || player->command_pending) {
            return;
        }
        if (selected >= 0) {
            uint32_t start_ms = preloaded_resume ? resume_position_ms : 0U;
            started = start_track_core((uint32_t)selected, start_ms);
        } else if (active_queue_count > 0U) {
            started = start_queue_slot(0U);
        }
        if (started) {
            notify_alarm_manual_transport(false);
        }
        return;
    }
    result = player_request(command, NULL, 0);
    notify_result(result);
    if (result == PLAYER_CONTROL_OK) {
        notify_alarm_manual_transport(false);
        if (command == PLAYER_COMMAND_PAUSE) {
            uint32_t elapsed_ms = player->sample_rate != 0U ?
                                  (uint32_t)((player->consumed_frames * 1000ULL) / player->sample_rate) : 0U;
            persist_state.last_position_ms = elapsed_ms;
            if (player->duration_ms != 0U) {
                persist_state.last_duration_ms = player->duration_ms;
            }
            persist_dirty_bkp = true;
            persist_dirty_flash = true;
        } else if (command == PLAYER_COMMAND_RESUME) {
            last_checkpoint_tick = lv_tick_get();
        }
    }
}

static void control_event(lv_event_t *event)
{
    lv_obj_t *target = lv_event_get_target(event);
    PlayerDiagnostics player;
    PlayerControlResult result;
    player_get_diagnostics(&player);
    if (target == previous_button) {
        step_previous_track();
        return;
    }
    if (target == next_button) {
        step_next_track();
        return;
    }
    if (target != stop_button) {
        toggle_play_pause_action(&player);
        return;
    }
    seek_in_flight = false;
    result = player_request(PLAYER_COMMAND_STOP, NULL, 0);
    notify_result(result);
    if (result == PLAYER_CONTROL_OK) {
        bool was_alarm_playback = alarm_playback_active;
        bool was_net_audio = is_net_audio_active(&player);
        notify_alarm_manual_transport(true);
        if (!was_alarm_playback && !was_net_audio) {
            preloaded_resume = false;
            resume_position_ms = 0U;
            persist_state.last_position_ms = 0U;
            if (player.duration_ms != 0U) {
                persist_state.last_duration_ms = player.duration_ms;
            }
            persist_dirty_bkp = true;
            persist_dirty_flash = true;
        }
    }
}

static void cover_ambient_event(lv_event_t *event)
{
    (void)event;
    if (!boot_active && active_screen == SCREEN_NOW && active_curtain == CURTAIN_NONE) {
        show_screen(SCREEN_AMBIENT);
    }
}

static void ambient_tap_event(lv_event_t *event)
{
    PlayerDiagnostics player;
    (void)event;
    player_get_diagnostics(&player);
    if (ambient_mode_is_standby(&player)) {
        show_screen(SCREEN_LIBRARY);
        return;
    }
    show_ambient_controls();
}

static void ambient_control_event(lv_event_t *event)
{
    lv_obj_t *target = lv_event_get_target(event);
    if (target == ambient_exit_btn) {
        show_screen(SCREEN_NOW);
        return;
    }
    show_ambient_controls();
    if (target == ambient_prev_btn) {
        step_previous_track();
    } else if (target == ambient_next_btn) {
        step_next_track();
    } else if (target == ambient_play_btn) {
        PlayerDiagnostics player;
        player_get_diagnostics(&player);
        toggle_play_pause_action(&player);
    }
}

static void snap_seek_slider_back(const PlayerDiagnostics *player)
{
    int32_t actual_permille = 0;
    if (!pending_switch && player->duration_ms != 0U && player->sample_rate != 0U) {
        uint64_t elapsed_ms = (player->consumed_frames * 1000ULL) / player->sample_rate;
        uint64_t permille = (elapsed_ms * 1000ULL) / player->duration_ms;
        if (permille > 1000ULL) permille = 1000ULL;
        actual_permille = (int32_t)permille;
    }
    lv_slider_set_value(seek_slider, actual_permille, LV_ANIM_ON);
    set_cover_progress_arc(actual_permille);
    seek_snap_until_ms = lv_tick_get() + SLIDER_ANIM_MS;
}

static void seek_event(lv_event_t *event)
{
    lv_event_code_t code = lv_event_get_code(event);
    PlayerDiagnostics player;
    int32_t permille = lv_slider_get_value(seek_slider);
    uint32_t duration_ms;
    uint32_t target_ms;
    if (permille < 0) permille = 0;
    if (permille > 1000) permille = 1000;
    player_get_diagnostics(&player);
    if (is_net_audio_active(&player)) {
        return;
    }
    duration_ms = preloaded_resume ? resume_duration_ms : player.duration_ms;
    if (duration_ms == 0U) {
        if (code == LV_EVENT_RELEASED) {
            snap_seek_slider_back(&player);
        }
        return;
    }
    target_ms = (uint32_t)(((uint64_t)(uint32_t)permille * duration_ms) / 1000ULL);
    if (code == LV_EVENT_VALUE_CHANGED) {
        char text[16];
        seek_snap_until_ms = 0U;
        if (preloaded_resume) {
            resume_position_ms = target_ms;
        }
        format_mmss(text, sizeof text, target_ms / 1000U);
        set_text(time_elapsed, text);
        set_cover_progress_arc(permille);
    } else if (code == LV_EVENT_RELEASED) {
        bool active = player.state == PLAYER_PLAYING ||
                      player.state == PLAYER_PAUSED ||
                      player.state == PLAYER_DRAINING;
        if (preloaded_resume && !active) {
            char text[16];
            resume_position_ms = target_ms;
            persist_state.last_position_ms = target_ms;
            persist_dirty_bkp = true;
            format_mmss(text, sizeof text, target_ms / 1000U);
            set_text(time_elapsed, text);
        } else if (active && !pending_switch && player.seekable) {
            PlayerControlResult result = player_request(PLAYER_COMMAND_SEEK, NULL, target_ms);
            if (result == PLAYER_CONTROL_OK) {
                seek_in_flight = true;
                persist_state.last_position_ms = target_ms;
                persist_dirty_bkp = true;
                if (player.state == PLAYER_PAUSED) {
                    persist_dirty_flash = true;
                }
            } else {
                snap_seek_slider_back(&player);
            }
            notify_result(result);
        } else {
            snap_seek_slider_back(&player);
        }
    }
}

static void volume_event(lv_event_t *event)
{
    lv_event_code_t code = lv_event_get_code(event);
    int32_t value = lv_slider_get_value(lv_event_get_target(event));
    if (value < 0) value = 0;
    if (value > 100) value = 100;
    edge_vol_active = false;
    alarm_clock_on_manual_volume(&alarm_clock);
    alarm_pending_restore_vol = false;
    if (code == LV_EVENT_VALUE_CHANGED) {
        notify_result(player_request(PLAYER_COMMAND_VOLUME, NULL, (uint32_t)value));
        persist_state.volume = (uint8_t)value;
        sleep_timer_update_base_volume(&sleep_timer, (uint8_t)value);
    } else if (code == LV_EVENT_RELEASED) {
        persist_state.volume = (uint8_t)value;
        sleep_timer_update_base_volume(&sleep_timer, (uint8_t)value);
        persist_dirty_bkp = true;
    }
}

static bool ext_equals_ci(const char *ext, const char *target)
{
    while (*ext != '\0' && *target != '\0') {
        char a = *ext;
        char b = *target;
        if (a >= 'A' && a <= 'Z') a = (char)(a + ('a' - 'A'));
        if (b >= 'A' && b <= 'Z') b = (char)(b + ('a' - 'A'));
        if (a != b) {
            return false;
        }
        ++ext;
        ++target;
    }
    return *ext == '\0' && *target == '\0';
}

static void format_badge_style(AudioFormat format, const char **tag,
                               uint32_t *bg_hex, uint32_t *bd_hex, uint32_t *txt_hex)
{
    switch (format) {
    case AUDIO_FORMAT_FLAC:
        *tag = "FLAC";
        *bg_hex = 0x1E1736U;
        *bd_hex = 0x6D4CC9U;
        *txt_hex = 0xC4B5FDU;
        return;
    case AUDIO_FORMAT_WAV:
        *tag = "WAV";
        *bg_hex = 0x102821U;
        *bd_hex = 0x258560U;
        *txt_hex = UI_EMERALD_LIGHT;
        return;
    case AUDIO_FORMAT_AIFF:
        *tag = "AIFF";
        *bg_hex = UI_GOLD_BG;
        *bd_hex = UI_GOLD_BORDER;
        *txt_hex = UI_GOLD_TEXT;
        return;
    case AUDIO_FORMAT_M4A:
        *tag = "M4A";
        *bg_hex = 0x112038U;
        *bd_hex = 0x3B73B8U;
        *txt_hex = 0x93C5FDU;
        return;
    case AUDIO_FORMAT_APE:
        *tag = "APE";
        *bg_hex = 0x2B1620U;
        *bd_hex = 0xA64B6CU;
        *txt_hex = 0xFDA4AFU;
        return;
    case AUDIO_FORMAT_MP3:
    default:
        *tag = "MP3";
        *bg_hex = 0x102433U;
        *bd_hex = 0x295670U;
        *txt_hex = 0x7EDCE8U;
        return;
    }
}

static void track_format_badge(const char *filename, const char **tag,
                               uint32_t *bg_hex, uint32_t *bd_hex, uint32_t *txt_hex)
{
    AudioFormat fmt = audio_format_from_path(filename);
    if (fmt == AUDIO_FORMAT_UNKNOWN && filename != NULL) {
        const char *dot = strrchr(filename, '.');
        if (dot != NULL && ext_equals_ci(dot, ".aifc")) {
            fmt = AUDIO_FORMAT_AIFF;
        }
    }
    format_badge_style(fmt, tag, bg_hex, bd_hex, txt_hex);
}

static uint8_t name_az_initial(const char *name)
{
    unsigned char ch;
    if (name == NULL || name[0] == '\0') {
        return 0U;
    }
    ch = (unsigned char)name[0];
    if (ch >= 'a' && ch <= 'z') {
        return (uint8_t)(ch - ('a' - 'A'));
    }
    if (ch >= 'A' && ch <= 'Z') {
        return (uint8_t)ch;
    }
    return 0U;
}

static uint32_t az_bucket_of(uint8_t initial)
{
    if (initial >= (uint8_t)'A' && initial <= (uint8_t)'Z') {
        return (uint32_t)(initial - (uint8_t)'A') + 1U;
    }
    return 0U;
}

static uint32_t filter_view_tracks(uint32_t count)
{
    return filter_track_array(view_tracks, count, list_win.filter);
}

static void bind_format_slot(ListRowSlot *slot, uint32_t row_idx,
                             uint32_t format_slot_idx, AudioFormat fmt, uint32_t count)
{
    const char *fmt_tag;
    uint32_t fmt_bg;
    uint32_t fmt_bd;
    uint32_t fmt_txt;
    int32_t row_y = (int32_t)(row_idx * UI_LIST_ROW_PITCH);

    format_badge_style(fmt, &fmt_tag, &fmt_bg, &fmt_bd, &fmt_txt);

    slot->item.kind = ROW_KIND_FORMAT;
    slot->item.item_index = format_slot_idx;
    slot->item.queue_offset = 0U;
    slot->item.track_hash = 0ULL;
    slot->active = true;
    slot->bound_row_idx = row_idx;

    (void)snprintf(scratch_caption, sizeof scratch_caption, "[Format] %s  (%lu)",
                   fmt_tag, (unsigned long)count);

    lv_obj_remove_flag(slot->entry, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_pos(slot->entry, 0, row_y);
    lv_obj_set_size(slot->entry, 422, (int32_t)UI_LIST_ROW_HEIGHT);
    lv_obj_set_style_bg_color(slot->entry, lv_color_hex(UI_INDIGO_BG), LV_STATE_DEFAULT);
    lv_obj_set_style_border_color(slot->entry, lv_color_hex(fmt_bd), LV_STATE_DEFAULT);
    lv_obj_set_style_border_opa(slot->entry, 210, LV_STATE_DEFAULT);

    lv_obj_set_size(slot->title_label, 318, LV_SIZE_CONTENT);
    lv_obj_set_style_text_color(slot->title_label, lv_color_hex(UI_TEXT_PRIMARY), LV_STATE_DEFAULT);
    lv_obj_align(slot->title_label, LV_ALIGN_LEFT_MID, 14, 0);
    set_text(slot->title_label, scratch_caption);

    if (slot->sub_label != NULL) {
        lv_obj_add_flag(slot->sub_label, LV_OBJ_FLAG_HIDDEN);
    }
    lv_obj_set_pos(slot->badge, 344, 14);
    lv_obj_remove_flag(slot->badge, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_style_text_color(slot->badge, lv_color_hex(fmt_txt), 0);
    lv_obj_set_style_bg_color(slot->badge, lv_color_hex(fmt_bg), 0);
    lv_obj_set_style_border_color(slot->badge, lv_color_hex(fmt_bd), 0);
    set_text(slot->badge, fmt_tag);

    lv_obj_remove_flag(slot->chevron, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_pos(slot->rail, 3, 10);
    lv_obj_set_size(slot->rail, 3, 28);
    lv_obj_set_style_bg_color(slot->rail, lv_color_hex(fmt_txt), 0);
    lv_obj_remove_flag(slot->rail, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(slot->fav_btn, LV_OBJ_FLAG_HIDDEN);
}

static void hide_list_slot(ListRowSlot *slot)
{
    slot->active = false;
    slot->item.track_hash = 0ULL;
    lv_obj_add_flag(slot->entry, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(slot->fav_btn, LV_OBJ_FLAG_HIDDEN);
}

static void bind_container_slot(ListRowSlot *slot, uint32_t row_idx, RowKind kind,
                                uint32_t item_index, const char *prefix,
                                const char *name, uint32_t count)
{
    int32_t row_y = (int32_t)(row_idx * UI_LIST_ROW_PITCH);
    slot->item.kind = kind;
    slot->item.item_index = item_index;
    slot->item.queue_offset = 0U;
    slot->item.track_hash = 0ULL;
    slot->active = true;
    slot->bound_row_idx = row_idx;

    (void)snprintf(scratch_caption, sizeof scratch_caption, "[%s] %s  (%lu)",
                   prefix, name, (unsigned long)count);

    lv_obj_remove_flag(slot->entry, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_pos(slot->entry, 0, row_y);
    lv_obj_set_size(slot->entry, 422, (int32_t)UI_LIST_ROW_HEIGHT);
    lv_obj_set_style_bg_color(slot->entry, lv_color_hex(UI_INDIGO_BG), LV_STATE_DEFAULT);
    lv_obj_set_style_border_color(slot->entry, lv_color_hex(UI_INDIGO_BORDER), LV_STATE_DEFAULT);
    lv_obj_set_style_border_opa(slot->entry, LV_OPA_COVER, LV_STATE_DEFAULT);

    lv_obj_set_size(slot->title_label, 374, LV_SIZE_CONTENT);
    lv_obj_set_style_text_color(slot->title_label, lv_color_hex(UI_TEXT_PRIMARY), LV_STATE_DEFAULT);
    lv_obj_align(slot->title_label, LV_ALIGN_LEFT_MID, 14, 0);
    set_text(slot->title_label, scratch_caption);

    if (slot->sub_label != NULL) {
        lv_obj_add_flag(slot->sub_label, LV_OBJ_FLAG_HIDDEN);
    }
    lv_obj_add_flag(slot->badge, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(slot->chevron, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_pos(slot->rail, 3, 10);
    lv_obj_set_size(slot->rail, 3, 28);
    lv_obj_set_style_bg_color(slot->rail, lv_color_hex(UI_INDIGO_ACCENT), 0);
    lv_obj_remove_flag(slot->rail, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(slot->fav_btn, LV_OBJ_FLAG_HIDDEN);
}

static void bind_track_slot(ListRowSlot *slot, uint32_t row_idx,
                            uint32_t track_index, uint32_t queue_offset)
{
    char *separator;
    const char *filename;
    const char *folder;
    const char *fmt_tag;
    uint32_t fmt_bg;
    uint32_t fmt_bd;
    uint32_t fmt_txt;
    uint64_t hash;
    bool is_fav;
    bool is_current;
    bool has_cjk;
    int32_t row_y = (int32_t)(row_idx * UI_LIST_ROW_PITCH);

    if (!player_library_path(track_index, scratch_path, sizeof scratch_path)) {
        hide_list_slot(slot);
        return;
    }
    hash = playlist_path_hash(scratch_path);
    is_fav = persist_is_favorite(&persist_state, hash);
    is_current = (selected >= 0 && (uint32_t)selected == track_index);
    has_cjk = (diagnostics.font_result == FONT_PACK_OK);
    separator = strrchr(scratch_path, '/');
    filename = separator != NULL ? separator + 1 : scratch_path;
    if (separator != NULL) {
        *separator = '\0';
    }
    folder = separator != NULL ? scratch_path : "SD";
    track_format_badge(filename, &fmt_tag, &fmt_bg, &fmt_bd, &fmt_txt);

    slot->item.kind = ROW_KIND_TRACK;
    slot->item.item_index = track_index;
    slot->item.queue_offset = queue_offset;
    slot->item.track_hash = hash;
    slot->active = true;
    slot->bound_row_idx = row_idx;

    lv_obj_remove_flag(slot->entry, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_pos(slot->entry, 0, row_y);
    lv_obj_set_size(slot->entry, 368, (int32_t)UI_LIST_ROW_HEIGHT);
    lv_obj_set_style_bg_color(slot->entry,
                              lv_color_hex(is_current ? active_palette.surface_tint : UI_CARD_TOP),
                              LV_STATE_DEFAULT);
    lv_obj_set_style_border_color(slot->entry,
                                  lv_color_hex(is_current ? active_palette.accent : UI_BTN_BORDER),
                                  LV_STATE_DEFAULT);
    lv_obj_set_style_border_opa(slot->entry, is_current ? 210 : 160, LV_STATE_DEFAULT);

    lv_obj_set_size(slot->title_label, 294, LV_SIZE_CONTENT);
    lv_obj_set_style_text_color(slot->title_label,
                                lv_color_hex(is_current ? active_palette.accent_glow : UI_TEXT_PRIMARY),
                                LV_STATE_DEFAULT);
    if (has_cjk || slot->sub_label == NULL) {
        lv_obj_align(slot->title_label, LV_ALIGN_LEFT_MID, 14, 0);
        set_text(slot->title_label, filename);
    } else {
        lv_obj_align(slot->title_label, LV_ALIGN_TOP_LEFT, 14, 5);
        set_text(slot->title_label, filename);
        (void)snprintf(scratch_caption, sizeof scratch_caption,
                       LV_SYMBOL_DIRECTORY "  %s", folder);
        lv_obj_remove_flag(slot->sub_label, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_text_color(slot->sub_label,
                                    lv_color_hex(is_current ? UI_TEXT_SECONDARY : UI_TEXT_MUTED),
                                    0);
        set_text(slot->sub_label, scratch_caption);
    }

    lv_obj_set_pos(slot->badge, 314, 14);
    lv_obj_remove_flag(slot->badge, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_style_text_color(slot->badge, lv_color_hex(fmt_txt), 0);
    lv_obj_set_style_bg_color(slot->badge, lv_color_hex(fmt_bg), 0);
    lv_obj_set_style_border_color(slot->badge, lv_color_hex(fmt_bd), 0);
    set_text(slot->badge, fmt_tag);

    lv_obj_add_flag(slot->chevron, LV_OBJ_FLAG_HIDDEN);
    if (is_current) {
        lv_obj_set_pos(slot->rail, 3, 9);
        lv_obj_set_size(slot->rail, 3, 30);
        lv_obj_set_style_bg_color(slot->rail, lv_color_hex(active_palette.accent), 0);
        lv_obj_remove_flag(slot->rail, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(slot->rail, LV_OBJ_FLAG_HIDDEN);
    }

    lv_obj_remove_flag(slot->fav_btn, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_pos(slot->fav_btn, 374, row_y);
    set_button_text(slot->fav_btn, is_fav ? "Fav*" : "Fav");
    set_button_warm(slot->fav_btn, is_fav);
}

static void bind_row_item_to_slot(ListRowSlot *slot, uint32_t row_idx)
{
    if (active_tab == BROWSER_TAB_FORMATS) {
        if (opened_format == AUDIO_FORMAT_UNKNOWN) {
            if (row_idx < view_format_count) {
                bind_format_slot(slot, row_idx, row_idx,
                                 view_formats[row_idx], view_format_counts[row_idx]);
            } else {
                hide_list_slot(slot);
            }
        } else {
            if (row_idx < view_track_count) {
                bind_track_slot(slot, row_idx, view_tracks[row_idx], row_idx);
            } else {
                hide_list_slot(slot);
            }
        }
    } else if (active_tab == BROWSER_TAB_FOLDERS) {
        if (row_idx < view_sub_count) {
            player_list_folder_filtered(current_folder,
                                        ui_list_filter_to_audio_format(list_win.filter),
                                        NULL, row_idx, &scratch_subfolder, 1U,
                                        NULL, NULL, 0U);
            bind_container_slot(slot, row_idx, ROW_KIND_FOLDER, row_idx, "Folder",
                                scratch_subfolder.name, scratch_subfolder.track_count);
        } else {
            uint32_t offset = row_idx - view_sub_count;
            if (offset < view_track_count) {
                bind_track_slot(slot, row_idx, view_tracks[offset], offset);
            } else {
                hide_list_slot(slot);
            }
        }
    } else if (active_tab == BROWSER_TAB_PLAYLISTS && opened_playlist < 0) {
        PlaylistInfo info;
        if (row_idx < view_sub_count &&
            player_playlist_info(view_playlists[row_idx], &info)) {
            bind_container_slot(slot, row_idx, ROW_KIND_PLAYLIST, view_playlists[row_idx],
                                "List", info.name, view_playlist_counts[row_idx]);
        } else {
            hide_list_slot(slot);
        }
    } else {
        if (row_idx < view_track_count) {
            bind_track_slot(slot, row_idx, view_tracks[row_idx], row_idx);
        } else {
            hide_list_slot(slot);
        }
    }
}

static void sync_list_window(int32_t scroll_y, bool force_rebind)
{
    uint32_t total = view_library_scanning ? 0U : list_win.total_items;
    uint32_t i;
    bool slot_used[UI_LIST_POOL_SLOTS];
    int32_t max_scroll;
    char pos_buf[32];

    ui_list_compute_window(&list_win, total, scroll_y);
    memset(slot_used, 0, sizeof slot_used);

    for (i = 0U; i < list_win.visible_count; ++i) {
        uint32_t row_idx = list_win.first_item + i;
        uint32_t slot_idx = row_idx % UI_LIST_POOL_SLOTS;
        ListRowSlot *slot = &list_slots[slot_idx];
        slot_used[slot_idx] = true;
        if (!force_rebind && slot->active && slot->bound_row_idx == row_idx) {
            continue;
        }
        bind_row_item_to_slot(slot, row_idx);
    }

    for (i = 0U; i < UI_LIST_POOL_SLOTS; ++i) {
        if (!slot_used[i] && (force_rebind || list_slots[i].active)) {
            hide_list_slot(&list_slots[i]);
        }
    }

    if (total == 0U) {
        (void)snprintf(pos_buf, sizeof pos_buf, "0 / 0");
    } else {
        uint32_t vis_first = (uint32_t)list_win.scroll_y / UI_LIST_ROW_PITCH;
        uint32_t vis_last = (uint32_t)(list_win.scroll_y + (int32_t)UI_LIST_VIEWPORT_H - 1) /
                            UI_LIST_ROW_PITCH;
        if (vis_last >= total) {
            vis_last = total - 1U;
        }
        if (vis_first > vis_last) {
            vis_first = vis_last;
        }
        (void)snprintf(pos_buf, sizeof pos_buf, "%lu-%lu / %lu",
                       (unsigned long)(vis_first + 1U),
                       (unsigned long)(vis_last + 1U),
                       (unsigned long)total);
    }
    set_text(page_text, pos_buf);

    max_scroll = ui_list_content_height(total) - (int32_t)UI_LIST_VIEWPORT_H;
    enabled(up_button, !view_library_scanning && (view_can_go_up || list_win.scroll_y > 0));
    enabled(previous_page, !view_library_scanning && list_win.scroll_y > 0);
    enabled(next_page, !view_library_scanning && list_win.scroll_y < max_scroll);
    lv_obj_update_layout(track_list);
}

static void populate_az_index(uint32_t total_items)
{
    uint32_t idx;
    uint32_t prev_bucket = 0U;
    uint32_t limit = total_items <= LIBRARY_MAX_TRACKS ? total_items : LIBRARY_MAX_TRACKS;

    view_az_sorted = false;
    if (view_library_scanning || limit == 0U ||
        active_tab == BROWSER_TAB_FAVS ||
        (active_tab == BROWSER_TAB_FORMATS && opened_format == AUDIO_FORMAT_UNKNOWN) ||
        (active_tab == BROWSER_TAB_PLAYLISTS && opened_playlist >= 0)) {
        return;
    }

    view_az_sorted = true;
    for (idx = 0U; idx < limit; ++idx) {
        uint8_t init = 0U;
        uint32_t bucket;
        if (active_tab == BROWSER_TAB_FOLDERS) {
            if (idx < view_sub_count) {
                player_list_folder_filtered(current_folder,
                                            ui_list_filter_to_audio_format(list_win.filter),
                                            NULL, idx, &scratch_subfolder, 1U,
                                            NULL, NULL, 0U);
                init = name_az_initial(scratch_subfolder.name);
            } else {
                uint32_t offset = idx - view_sub_count;
                if (offset < view_track_count &&
                    player_library_path(view_tracks[offset], scratch_path, sizeof scratch_path)) {
                    const char *sep = strrchr(scratch_path, '/');
                    init = name_az_initial(sep != NULL ? sep + 1 : scratch_path);
                }
            }
        } else if (active_tab == BROWSER_TAB_PLAYLISTS) {
            PlaylistInfo info;
            if (idx < view_sub_count &&
                player_playlist_info(view_playlists[idx], &info)) {
                init = name_az_initial(info.name);
            }
        } else if (idx < view_track_count &&
                   player_library_path(view_tracks[idx], scratch_path, sizeof scratch_path)) {
            const char *sep = strrchr(scratch_path, '/');
            init = name_az_initial(sep != NULL ? sep + 1 : scratch_path);
        }
        view_first_chars[idx] = init;
        bucket = az_bucket_of(init);
        if (bucket < prev_bucket) {
            view_az_sorted = false;
        }
        prev_bucket = bucket;
    }
    if (total_items > LIBRARY_MAX_TRACKS) {
        view_az_sorted = false;
    }
}

static void rebuild_library(const PlayerLibrary *library)
{
    uint32_t i;
    uint32_t total_items = 0U;
    uint32_t sub_count = 0U;
    uint32_t direct_count = 0U;
    uint32_t playlist_count = 0U;
    bool can_go_up = false;
    int32_t target_y;
    const char *font_prefix = diagnostics.font_result != FONT_PACK_OK ? "CJK font missing | " : "";
    const char *scan_suffix = library->status == LIBRARY_SCANNING ? " | scanning..." :
                              library->status == LIBRARY_LIMIT ? " | library limit reached" :
                              library->status == LIBRARY_ERROR ? " | SD scan error" :
                              library->status == LIBRARY_EMPTY ? " | no MP3 files" : "";

    view_library_scanning = (library->status == LIBRARY_SCANNING ||
                             library->status == LIBRARY_IDLE);
    view_sub_count = 0U;
    view_track_count = 0U;
    view_format_count = 0U;

    if (active_tab == BROWSER_TAB_FORMATS) {
        uint32_t counts[AUDIO_FORMAT_COUNT];
        memset(counts, 0, sizeof counts);
        if (!view_library_scanning) {
            uint32_t f;
            player_library_format_counts(counts);
            for (f = 0U; f < (uint32_t)(sizeof format_category_order / sizeof format_category_order[0]); ++f) {
                AudioFormat fmt = format_category_order[f];
                if (counts[fmt] > 0U && view_format_count < AUDIO_FORMAT_COUNT) {
                    view_formats[view_format_count] = fmt;
                    view_format_counts[view_format_count] = counts[fmt];
                    view_format_count++;
                }
            }
            if (opened_format != AUDIO_FORMAT_UNKNOWN &&
                ((unsigned int)opened_format >= (unsigned int)AUDIO_FORMAT_COUNT ||
                 counts[opened_format] == 0U)) {
                opened_format = AUDIO_FORMAT_UNKNOWN;
                list_win.saved_scroll_y[BROWSER_TAB_FORMATS] = 0;
            }
            if (opened_format != AUDIO_FORMAT_UNKNOWN) {
                UiFormatFilter fmt_filter = ui_list_filter_from_audio_format(opened_format);
                uint32_t limit = library->count <= LIBRARY_MAX_TRACKS ? library->count : LIBRARY_MAX_TRACKS;
                for (i = 0U; i < limit; ++i) {
                    view_tracks[i] = (uint16_t)i;
                }
                view_track_count = filter_track_array(view_tracks, limit, fmt_filter);
                total_items = view_track_count;
                can_go_up = true;
            } else {
                view_sub_count = view_format_count;
                total_items = view_format_count;
                can_go_up = false;
            }
        }
        if (opened_format != AUDIO_FORMAT_UNKNOWN) {
            (void)snprintf(status_scratch, sizeof status_scratch, "%sFormat: %s | %lu tracks%s",
                           font_prefix, audio_format_name(opened_format),
                           (unsigned long)total_items, scan_suffix);
        } else {
            (void)snprintf(status_scratch, sizeof status_scratch, "%sFormats | %lu formats, %lu tracks%s",
                           font_prefix, (unsigned long)view_format_count,
                           (unsigned long)(view_library_scanning ? 0U : library->count), scan_suffix);
        }
    } else if (active_tab == BROWSER_TAB_FOLDERS) {
        AudioFormat folder_fmt = ui_list_filter_to_audio_format(list_win.filter);
        if (!view_library_scanning) {
            player_list_folder_filtered(current_folder, folder_fmt,
                                        &sub_count, 0U, NULL, 0U,
                                        view_tracks, &direct_count, LIBRARY_MAX_TRACKS);
            if (list_win.filter == UI_FORMAT_FILTER_ALL &&
                sub_count == 0U && direct_count == 0U && strcmp(current_folder, "0:") != 0) {
                copy_utf8_clean(current_folder, sizeof current_folder, "0:");
                player_list_folder_filtered(current_folder, AUDIO_FORMAT_UNKNOWN,
                                            &sub_count, 0U, NULL, 0U,
                                            view_tracks, &direct_count, LIBRARY_MAX_TRACKS);
            }
            view_sub_count = sub_count;
            view_track_count = direct_count;
            total_items = sub_count + direct_count;
            can_go_up = playlist_parent_folder(current_folder, scratch_path, sizeof scratch_path);
        }
        if (list_win.filter == UI_FORMAT_FILTER_ALL) {
            (void)snprintf(status_scratch, sizeof status_scratch, "%s%s | %lu folders, %lu tracks%s",
                           font_prefix, current_folder,
                           (unsigned long)sub_count, (unsigned long)direct_count, scan_suffix);
        } else {
            (void)snprintf(status_scratch, sizeof status_scratch, "%s%s [%s] | %lu folders, %lu tracks%s",
                           font_prefix, current_folder, ui_list_filter_caption(list_win.filter),
                           (unsigned long)sub_count, (unsigned long)direct_count, scan_suffix);
        }
    } else if (active_tab == BROWSER_TAB_PLAYLISTS) {
        if (!view_library_scanning) {
            playlist_count = player_playlist_count();
            if (playlist_count > PLAYLIST_MAX_COUNT) {
                playlist_count = PLAYLIST_MAX_COUNT;
            }
            if (opened_playlist >= 0) {
                PlaylistInfo info;
                if ((uint32_t)opened_playlist < playlist_count &&
                    player_playlist_info((uint32_t)opened_playlist, &info)) {
                    uint32_t raw_count;
                    copy_utf8_clean(opened_playlist_name, sizeof opened_playlist_name, info.name);
                    opened_playlist_hash = info.path_hash;
                    raw_count = player_playlist_tracks((uint32_t)opened_playlist,
                                                       view_tracks, LIBRARY_MAX_TRACKS);
                    view_track_count = filter_view_tracks(raw_count);
                    total_items = view_track_count;
                    can_go_up = true;
                } else {
                    opened_playlist = -1;
                    opened_playlist_name[0] = '\0';
                    opened_playlist_hash = 0ULL;
                }
            }
            if (opened_playlist < 0) {
                uint32_t shown_lists = 0U;
                for (i = 0U; i < playlist_count; ++i) {
                    PlaylistInfo info;
                    if (!player_playlist_info(i, &info)) {
                        continue;
                    }
                    if (list_win.filter == UI_FORMAT_FILTER_ALL) {
                        view_playlists[shown_lists] = (uint16_t)i;
                        view_playlist_counts[shown_lists] = info.count;
                        shown_lists++;
                    } else {
                        uint32_t raw_count = player_playlist_tracks(i, view_tracks, LIBRARY_MAX_TRACKS);
                        uint32_t matched = filter_view_tracks(raw_count);
                        if (matched > 0U) {
                            view_playlists[shown_lists] = (uint16_t)i;
                            view_playlist_counts[shown_lists] = (uint16_t)matched;
                            shown_lists++;
                        }
                    }
                }
                view_sub_count = shown_lists;
                total_items = shown_lists;
            }
        }
        if (opened_playlist >= 0) {
            if (list_win.filter == UI_FORMAT_FILTER_ALL) {
                (void)snprintf(status_scratch, sizeof status_scratch, "%s%s | %lu tracks%s",
                               font_prefix, opened_playlist_name,
                               (unsigned long)total_items, scan_suffix);
            } else {
                (void)snprintf(status_scratch, sizeof status_scratch, "%s%s [%s] | %lu tracks%s",
                               font_prefix, opened_playlist_name,
                               ui_list_filter_caption(list_win.filter),
                               (unsigned long)total_items, scan_suffix);
            }
        } else {
            if (list_win.filter == UI_FORMAT_FILTER_ALL) {
                (void)snprintf(status_scratch, sizeof status_scratch, "%sPlaylists | %lu lists%s",
                               font_prefix, (unsigned long)total_items, scan_suffix);
            } else {
                (void)snprintf(status_scratch, sizeof status_scratch, "%sPlaylists [%s] | %lu lists%s",
                               font_prefix, ui_list_filter_caption(list_win.filter),
                               (unsigned long)total_items, scan_suffix);
            }
        }
    } else if (active_tab == BROWSER_TAB_FAVS) {
        if (!view_library_scanning) {
            uint32_t raw_count = collect_favorite_tracks(view_tracks, LIBRARY_MAX_TRACKS);
            view_track_count = filter_view_tracks(raw_count);
            total_items = view_track_count;
        }
        if (list_win.filter == UI_FORMAT_FILTER_ALL) {
            (void)snprintf(status_scratch, sizeof status_scratch, "%sFavorites | %lu tracks%s",
                           font_prefix, (unsigned long)total_items, scan_suffix);
        } else {
            (void)snprintf(status_scratch, sizeof status_scratch, "%sFavorites [%s] | %lu tracks%s",
                           font_prefix, ui_list_filter_caption(list_win.filter),
                           (unsigned long)total_items, scan_suffix);
        }
    } else {
        if (!view_library_scanning) {
            uint32_t limit = library->count <= LIBRARY_MAX_TRACKS ? library->count : LIBRARY_MAX_TRACKS;
            for (i = 0U; i < limit; ++i) {
                view_tracks[i] = (uint16_t)i;
            }
            view_track_count = filter_view_tracks(limit);
            total_items = view_track_count;
        }
        if (list_win.filter == UI_FORMAT_FILTER_ALL) {
            (void)snprintf(status_scratch, sizeof status_scratch, "%s%lu tracks%s",
                           font_prefix, (unsigned long)library->count, scan_suffix);
        } else {
            (void)snprintf(status_scratch, sizeof status_scratch, "%s%lu %s tracks%s",
                           font_prefix, (unsigned long)total_items,
                           ui_list_filter_caption(list_win.filter), scan_suffix);
        }
    }

    set_text(library_status, status_scratch);
    list_win.total_items = total_items;
    view_can_go_up = can_go_up;
    populate_az_index(total_items);

    list_scroll_sync_guard = true;
    lv_anim_delete(track_list, NULL);
    for (i = 0U; i < UI_LIST_POOL_SLOTS; ++i) {
        hide_list_slot(&list_slots[i]);
    }
    lv_obj_set_height(list_spacer, ui_list_content_height(total_items));
    lv_obj_update_layout(track_list);

    target_y = view_library_scanning ?
               0 : ui_list_clamp_scroll(total_items, list_win.saved_scroll_y[active_tab]);
    list_win.saved_scroll_y[active_tab] = target_y;
    lv_obj_scroll_to_y(track_list, target_y, LV_ANIM_OFF);
    list_scroll_sync_guard = false;

    sync_list_window(target_y, true);
    enabled(up_button, !view_library_scanning && (view_can_go_up || list_win.scroll_y > 0));
    if (active_tab == BROWSER_TAB_FORMATS) {
        UiFormatFilter disp_fmt = ui_list_filter_from_audio_format(opened_format);
        enabled(filter_button, false);
        set_button_text(filter_button, ui_list_filter_button_caption(disp_fmt));
        set_button_accent(filter_button, disp_fmt != UI_FORMAT_FILTER_ALL);
    } else {
        enabled(filter_button, !view_library_scanning);
        set_button_text(filter_button, ui_list_filter_button_caption(list_win.filter));
        set_button_accent(filter_button, list_win.filter != UI_FORMAT_FILTER_ALL);
    }
    refresh_browse_state_snapshot();
}

static void track_list_scroll_event(lv_event_t *event)
{
    int32_t sy;
    (void)event;
    if (list_scroll_sync_guard) {
        return;
    }
    sy = ui_list_clamp_scroll(list_win.total_items, lv_obj_get_scroll_y(track_list));
    list_win.saved_scroll_y[active_tab] = sy;
    list_scroll_sync_guard = true;
    sync_list_window(sy, false);
    list_scroll_sync_guard = false;
}

static void az_rail_event(lv_event_t *event)
{
    lv_indev_t *indev;
    lv_point_t pt;
    lv_area_t area;
    int32_t rail_h;
    int32_t rel_y;
    uint32_t target_idx;
    int32_t target_scroll_y;
    char pill_buf[24];

    (void)event;
    if (view_library_scanning || list_win.total_items == 0U) {
        return;
    }
    indev = lv_indev_active();
    if (indev == NULL) {
        return;
    }
    lv_indev_get_point(indev, &pt);
    lv_obj_get_coords(az_rail, &area);
    rail_h = area.y2 - area.y1 + 1;
    if (rail_h <= 0) {
        return;
    }
    rel_y = pt.y - area.y1;
    if (rel_y < 0) {
        rel_y = 0;
    } else if (rel_y >= rail_h) {
        rel_y = rail_h - 1;
    }

    target_idx = ui_list_az_jump_index(rel_y, rail_h, list_win.total_items,
                                       view_az_sorted ? view_first_chars : NULL);
    target_scroll_y = ui_list_clamp_scroll(list_win.total_items,
                                           (int32_t)(target_idx * UI_LIST_ROW_PITCH));

    list_scroll_sync_guard = true;
    lv_anim_delete(track_list, NULL);
    lv_obj_scroll_to_y(track_list, target_scroll_y, LV_ANIM_OFF);
    list_scroll_sync_guard = false;
    list_win.saved_scroll_y[active_tab] = target_scroll_y;
    sync_list_window(target_scroll_y, false);

    if (view_az_sorted) {
        uint32_t bucket = (uint32_t)(((uint64_t)(uint32_t)rel_y * 27U) / (uint64_t)(uint32_t)rail_h);
        if (bucket > 26U) {
            bucket = 26U;
        }
        pill_buf[0] = (bucket == 0U) ? '#' : (char)('A' + (bucket - 1U));
        pill_buf[1] = '\0';
    } else {
        (void)snprintf(pill_buf, sizeof pill_buf, "%lu / %lu",
                       (unsigned long)(target_idx + 1U),
                       (unsigned long)list_win.total_items);
    }
    show_toast(pill_buf, -1, 900U);
}

static void page_event(lv_event_t *event)
{
    int32_t step = (int32_t)(LIST_PAGE_STEP_ROWS * UI_LIST_ROW_PITCH);
    int32_t cur_y;
    int32_t next_y;
    if (view_library_scanning || list_win.total_items == 0U) {
        return;
    }
    cur_y = lv_obj_get_scroll_y(track_list);
    next_y = (lv_event_get_target(event) == previous_page) ? (cur_y - step) : (cur_y + step);
    next_y = ui_list_clamp_scroll(list_win.total_items, next_y);
    list_win.saved_scroll_y[active_tab] = next_y;
    lv_obj_scroll_to_y(track_list, next_y, LV_ANIM_ON);
}

static void reset_selection_for_rescan(void)
{
    uint32_t tab_i;
    selected = -1;
    alarm_playback_active = false;
    alarm_resume_snapshot.valid = false;
    preloaded_resume = false;
    preserve_resumed_meta = false;
    persisted_meta_generation = UINT32_MAX;
    pending_track_qspi_flush = false;
    track_qspi_deadline = 0U;
    resume_position_ms = 0U;
    resume_duration_ms = 0U;
    for (tab_i = 0U; tab_i < UI_LIST_BROWSER_TABS; ++tab_i) {
        list_win.saved_scroll_y[tab_i] = 0;
    }
    list_win.scroll_y = 0;
    if (track_list != NULL) {
        list_scroll_sync_guard = true;
        lv_anim_delete(track_list, NULL);
        lv_obj_scroll_to_y(track_list, 0, LV_ANIM_OFF);
        list_scroll_sync_guard = false;
        sync_list_window(0, false);
    }
    current_path[0] = '\0';
    current_track_hash = 0ULL;
    active_queue_count = 0U;
    active_queue_pos = -1;
    removed_queue_slot = 0U;
    active_queue_kind = PERSIST_QUEUE_ALL;
    active_queue_filter = UI_FORMAT_FILTER_ALL;
    active_queue_hash = 0ULL;
    active_queue_revision++;
    refresh_browse_state_snapshot();
    clear_visuals(false);
    refresh_header_fav_button();
    set_track_title_text("Select a track");
    set_track_artist_text("");
}

static void rescan_event(lv_event_t *event)
{
    PlayerControlResult result;
    (void)event;
    result = player_scan_library();
    notify_result(result);
    if (result == PLAYER_CONTROL_OK) {
        reset_selection_for_rescan();
    }
}

static void stats_open_event(lv_event_t *event)
{
    (void)event;
    show_screen(SCREEN_STATS);
}

static void stats_back_event(lv_event_t *event)
{
    (void)event;
    show_screen(SCREEN_LIBRARY);
}

static void stats_sleep_event(lv_event_t *event)
{
    (void)event;
    persist_state.screen_timeout_mode = (uint8_t)((persist_state.screen_timeout_mode + 1U) % 4U);
    refresh_sleep_button();
    last_activity_ms = lv_tick_get();
    persist_dirty_bkp = true;
    persist_dirty_flash = true;
}

static void stats_off_event(lv_event_t *event)
{
    (void)event;
    hide_toast_immediate();
    reset_gesture_state();
    screen_fade_state = SCREEN_FADE_IDLE;
    set_backlight_enabled(false);
    swallow_wake_touch = false;
}

static void usb_enter_event(lv_event_t *event)
{
    PlayerControlResult result;
    (void)event;
    result = player_request(PLAYER_COMMAND_USB_MSC, NULL, 1U);
    notify_result(result);
    if (result == PLAYER_CONTROL_OK) {
        usb_exit_requested = false;
        reset_selection_for_rescan();
        show_screen(SCREEN_USB);
    }
}

static void usb_exit_event(lv_event_t *event)
{
    PlayerControlResult result;
    (void)event;
    result = player_request(PLAYER_COMMAND_USB_MSC, NULL, 0U);
    notify_result(result);
    if (result == PLAYER_CONTROL_OK) {
        usb_exit_requested = true;
    }
}

static void refresh_stats_view(const PlayerDiagnostics *player)
{
    static const char *const required_names[5] = {
        "audio", "reader", "status", "ui", "idle"
    };
    static const char *const fault_names[] = {
        "NONE", "ARG", "OS", "STORAGE", "DECODER", "EMPTY",
        "TRUNC", "AUDIO", "DEADLINE", "META"
    };
    DisplayDiagnostics disp;
    ControlBusDiagnostics bus;
    ConsoleDiagnostics con;
    OsStackUsage stacks[5];
    bool found[5] = { false, false, false, false, false };
    uint32_t msp_used = 0U;
    uint32_t msp_total = 0U;
    bool msp_ok;
    uint32_t count;
    uint32_t i;
    uint32_t refill_us = (uint32_t)(((uint64_t)player->max_refill_cycles + (CORE_CLOCK_MHZ / 2U)) /
                                    CORE_CLOCK_MHZ);
    const char *codec = player->sample_rate == 0U ? "IDLE" : codec_badge(player->codec);
    const char *fault = (unsigned int)player->last_error.code <
                        (sizeof fault_names / sizeof fault_names[0]) ?
                        fault_names[player->last_error.code] : "ERR";

    (void)snprintf(status_scratch, sizeof status_scratch,
                   "%s %luHz | refill %luus | ring %luB | urun %lu",
                   codec,
                   (unsigned long)player->sample_rate,
                   (unsigned long)refill_us,
                   (unsigned long)player->min_ring_bytes,
                   (unsigned long)player->underruns);
    set_text(stats_audio_label, status_scratch);

    display_get_diagnostics(&disp);
    diagnostics.dma2d_ops = disp.dma2d_ops;
    diagnostics.vsync_waits = disp.vsync_waits;
    control_bus_get_diagnostics(&bus);
    console_get_diagnostics(&con);
    (void)snprintf(status_scratch, sizeof status_scratch,
                   "SD:%lu QSPI:%lu I2C:%lu/%lu UART:%lu | Fault:%s | v%s (s%u)",
                   (unsigned long)player->storage_errors,
                   (unsigned long)disp.qspi_error,
                   (unsigned long)bus.failures,
                   (unsigned long)disp.touch_errors,
                   (unsigned long)con.failures,
                   fault,
                   app_version_string(),
                   (unsigned)app_version_security_counter());
    set_text(stats_bus_label, status_scratch);

    {
        PlayerUiNetSummary net;
        UiCritState crit = ui_crit_enter();
        net = net_summary;
        ui_crit_exit(crit);
        if (!net.link_up) {
            (void)snprintf(status_scratch, sizeof status_scratch,
                           "GFX %lu/%lums D2D:%lu VS:%lu | LAN NoLink",
                           (unsigned long)diagnostics.avg_frame_ms,
                           (unsigned long)diagnostics.max_frame_ms,
                           (unsigned long)disp.dma2d_ops,
                           (unsigned long)disp.vsync_waits);
        } else if (net.ip[0] != '\0') {
            (void)snprintf(status_scratch, sizeof status_scratch,
                           "GFX %lu/%lums D2D:%lu VS:%lu | LAN %s %luM",
                           (unsigned long)diagnostics.avg_frame_ms,
                           (unsigned long)diagnostics.max_frame_ms,
                           (unsigned long)disp.dma2d_ops,
                           (unsigned long)disp.vsync_waits,
                           net.ip,
                           (unsigned long)net.speed_mbps);
        } else {
            (void)snprintf(status_scratch, sizeof status_scratch,
                           "GFX %lu/%lums D2D:%lu VS:%lu | LAN %s",
                           (unsigned long)diagnostics.avg_frame_ms,
                           (unsigned long)diagnostics.max_frame_ms,
                           (unsigned long)disp.dma2d_ops,
                           (unsigned long)disp.vsync_waits,
                           net.state[0] != '\0' ? net.state : "up");
        }
    }
    set_text(stats_gfx_label, status_scratch);

    count = os_stack_count();
    for (i = 0U; i < count; ++i) {
        OsStackUsage usage;
        uint32_t slot;
        if (!os_stack_usage(i, &usage) || usage.name == NULL) {
            continue;
        }
        for (slot = 0U; slot < 5U; ++slot) {
            if (!found[slot] && strcmp(usage.name, required_names[slot]) == 0) {
                stacks[slot] = usage;
                found[slot] = true;
                break;
            }
        }
    }
    msp_ok = board_msp_stack_usage(&msp_used, &msp_total);

    for (i = 0U; i < STATS_STACK_ROWS; ++i) {
        uint32_t used = 0U;
        uint32_t total = 0U;
        bool valid = false;
        if (i < 5U) {
            if (found[i] && stacks[i].stack_bytes > 0U &&
                stacks[i].used_bytes <= stacks[i].stack_bytes) {
                used = stacks[i].used_bytes;
                total = stacks[i].stack_bytes;
                valid = true;
            }
        } else if (msp_ok && msp_total > 0U && msp_used <= msp_total) {
            used = msp_used;
            total = msp_total;
            valid = true;
        }
        if (valid) {
            uint32_t pct = (uint32_t)(((uint64_t)used * 100ULL + (total / 2U)) / total);
            uint8_t tier;
            if (pct > 100U) {
                pct = 100U;
            }
            tier = pct >= 80U ? 3U : (pct >= 65U ? 2U : 1U);
            lv_bar_set_value(stack_bars[i], (int32_t)pct, LV_ANIM_ON);
            if (drawn_stack_tier[i] != tier) {
                drawn_stack_tier[i] = tier;
                if (tier == 3U) {
                    lv_obj_set_style_bg_color(stack_bars[i], lv_color_hex(UI_CORAL_BORDER), LV_PART_INDICATOR);
                    lv_obj_set_style_bg_grad_color(stack_bars[i], lv_color_hex(UI_CORAL_TEXT), LV_PART_INDICATOR);
                } else if (tier == 2U) {
                    lv_obj_set_style_bg_color(stack_bars[i], lv_color_hex(UI_GOLD_BORDER), LV_PART_INDICATOR);
                    lv_obj_set_style_bg_grad_color(stack_bars[i], lv_color_hex(UI_GOLD_TEXT), LV_PART_INDICATOR);
                } else {
                    lv_obj_set_style_bg_color(stack_bars[i], lv_color_hex(UI_EMERALD_DEEP), LV_PART_INDICATOR);
                    lv_obj_set_style_bg_grad_color(stack_bars[i], lv_color_hex(UI_EMERALD_LIGHT), LV_PART_INDICATOR);
                }
            }
            (void)snprintf(status_scratch, sizeof status_scratch, "%lu/%lu (%lu%%)",
                           (unsigned long)used, (unsigned long)total, (unsigned long)pct);
            set_text(stack_val_labels[i], status_scratch);
        } else {
            lv_bar_set_value(stack_bars[i], 0, LV_ANIM_OFF);
            set_text(stack_val_labels[i], "--/--");
        }
    }
}

static void refresh_usb_view(const PlayerDiagnostics *player)
{
    const char *banner;
    uint32_t banner_color;
    uint32_t card_border;
    uint32_t read_kb = player->usb_msc.read_sectors / 2U;
    uint32_t write_kb = player->usb_msc.write_sectors / 2U;

    if (usb_exit_requested) {
        banner = LV_SYMBOL_REFRESH "  Stopping USB & rescanning SD...";
        banner_color = UI_TEXT_PRIMARY;
        card_border = UI_BTN_BORDER;
    } else if (!player->usb_msc.active) {
        banner = LV_SYMBOL_USB "  USB card reader inactive";
        banner_color = UI_GOLD_TEXT;
        card_border = UI_GOLD_BORDER;
    } else if (!player->usb_msc.media_present) {
        banner = LV_SYMBOL_WARNING "  No microSD card detected";
        banner_color = UI_GOLD_TEXT;
        card_border = UI_GOLD_BORDER;
    } else if (player->usb_msc.ejected) {
        banner = LV_SYMBOL_EJECT "  Host Ejected - Safe to Unplug";
        banner_color = UI_EMERALD_LIGHT;
        card_border = UI_EMERALD_DEEP;
    } else if (player->usb_msc.configured) {
        banner = LV_SYMBOL_USB "  Connected to PC - Ready";
        banner_color = UI_EMERALD_LIGHT;
        card_border = UI_EMERALD_DEEP;
    } else {
        banner = LV_SYMBOL_USB "  Waiting for USB host on CN13...";
        banner_color = UI_TEXT_PRIMARY;
        card_border = active_palette.border_tint;
    }
    set_text(usb_state_label, banner);
    if (drawn_usb_banner_color != banner_color) {
        drawn_usb_banner_color = banner_color;
        lv_obj_set_style_text_color(usb_state_label, lv_color_hex(banner_color), 0);
    }
    if (drawn_usb_border_color != card_border) {
        drawn_usb_border_color = card_border;
        lv_obj_set_style_border_color(usb_state_label, lv_color_hex(card_border), 0);
    }

    if (player->usb_msc.media_present && player->usb_msc.block_count > 0U) {
        uint32_t cap_mib = player->usb_msc.block_count / 2048U;
        (void)snprintf(status_scratch, sizeof status_scratch,
                       LV_SYMBOL_SD_CARD "  microSD: %lu MiB (%lu sectors)",
                       (unsigned long)cap_mib,
                       (unsigned long)player->usb_msc.block_count);
    } else {
        (void)snprintf(status_scratch, sizeof status_scratch,
                       LV_SYMBOL_SD_CARD "  microSD: unavailable (0 MiB)");
    }
    set_text(usb_media_label, status_scratch);

    (void)snprintf(status_scratch, sizeof status_scratch,
                   "Read: %lu KB | Write: %lu KB | Err: %lu",
                   (unsigned long)read_kb,
                   (unsigned long)write_kb,
                   (unsigned long)player->usb_msc.io_errors);
    set_text(usb_io_label, status_scratch);

    enabled(usb_exit_hdr_button, !usb_exit_requested);
    enabled(usb_exit_body_button, !usb_exit_requested);
}

static void handle_button_short_press(uint32_t now)
{
    PlayerDiagnostics player;
    if (boot_active) {
        return;
    }
    player_get_diagnostics(&player);
    if (player.usb_msc.active) {
        return;
    }
    if (display_backlight_enabled()) {
        cancel_screen_dim();
        last_activity_ms = now;
    }
    toggle_play_pause_action(&player);
}

static void handle_button_double_press(uint32_t now)
{
    PlayerDiagnostics player;
    if (boot_active) {
        return;
    }
    player_get_diagnostics(&player);
    if (player.usb_msc.active) {
        return;
    }
    if (display_backlight_enabled()) {
        cancel_screen_dim();
        last_activity_ms = now;
    }
    step_next_track();
}

static void poll_user_button(void)
{
    bool raw = board_user_button_pressed();
    uint32_t now = lv_tick_get();

    if (raw != btn_debounced) {
        if (raw != btn_raw_prev) {
            btn_raw_prev = raw;
            btn_edge_ms = now;
        } else {
            btn_debounced = raw;
            if (btn_debounced) {
                btn_press_start_ms = btn_edge_ms;
                btn_long_handled = false;
                btn_second_in_window = btn_pending_single &&
                    (uint32_t)(btn_press_start_ms - btn_first_release_ms) <= BUTTON_DOUBLE_CLICK_MS;
            } else {
                if (!btn_long_handled) {
                    if (btn_second_in_window) {
                        btn_pending_single = false;
                        btn_second_in_window = false;
                        handle_button_double_press(now);
                    } else {
                        btn_pending_single = true;
                        btn_first_release_ms = btn_edge_ms;
                    }
                } else {
                    btn_second_in_window = false;
                }
            }
        }
    } else {
        btn_raw_prev = raw;
    }

    if (btn_debounced && !btn_long_handled &&
        (uint32_t)(now - btn_press_start_ms) >= BUTTON_LONG_PRESS_MS) {
        bool next_on = !display_backlight_enabled();
        btn_long_handled = true;
        btn_pending_single = false;
        btn_second_in_window = false;
        if (next_on) {
            wake_screen_fade(now, false);
        } else {
            hide_toast_immediate();
            reset_gesture_state();
            screen_fade_state = SCREEN_FADE_IDLE;
            set_backlight_enabled(false);
            swallow_wake_touch = false;
        }
    }

    if (btn_pending_single && !btn_debounced && !raw &&
        (uint32_t)(now - btn_first_release_ms) > BUTTON_DOUBLE_CLICK_MS) {
        btn_pending_single = false;
        btn_second_in_window = false;
        handle_button_short_press(now);
    }
}

static bool find_folder_by_hash(const PlayerLibrary *library, uint64_t folder_hash,
                                char *out_folder, size_t capacity)
{
    uint32_t limit;
    uint32_t i;
    if (folder_hash == 0ULL) {
        return false;
    }
    if (playlist_path_hash("0:") == folder_hash) {
        copy_utf8_clean(out_folder, capacity, "0:");
        return true;
    }
    limit = library->count <= LIBRARY_MAX_TRACKS ? library->count : LIBRARY_MAX_TRACKS;
    for (i = 0U; i < limit; ++i) {
        char *sep;
        if (!player_library_path(i, scratch_path, sizeof scratch_path)) {
            continue;
        }
        sep = strrchr(scratch_path, '/');
        if (sep == NULL) {
            continue;
        }
        *sep = '\0';
        if (playlist_path_hash(scratch_path) == folder_hash) {
            copy_utf8_clean(out_folder, capacity, scratch_path);
            return true;
        }
    }
    return false;
}

static void restore_boot_state(const PlayerLibrary *library)
{
    bool queue_ready = false;
    int32_t found_track = -1;

    boot_restored = true;

    if (has_persisted_state) {
        PlayerDiagnostics snap;
        player_get_diagnostics(&snap);
        if (snap.volume != persist_state.volume) {
            if (player_request(PLAYER_COMMAND_VOLUME, NULL, persist_state.volume) != PLAYER_CONTROL_OK) {
                volume_restore_pending = true;
            }
        }
        if ((uint8_t)snap.eq_preset != persist_state.eq_preset) {
            if (player_request(PLAYER_COMMAND_EQ, NULL, persist_state.eq_preset) != PLAYER_CONTROL_OK) {
                eq_restore_pending = true;
            }
        }
        if ((uint8_t)snap.output_route != persist_state.output_route) {
            if (player_request(PLAYER_COMMAND_ROUTE, NULL, persist_state.output_route) != PLAYER_CONTROL_OK) {
                route_restore_pending = true;
            }
        }
        {
            uint32_t b;
            for (b = 0U; b < AUDIO_EQ_BANDS; ++b) {
                if (snap.custom_eq_bands[b] != persist_state.custom_eq_bands[b]) {
                    uint32_t enc = (b << 8U) |
                        (uint32_t)((int32_t)persist_state.custom_eq_bands[b] - AUDIO_EQ_MIN_DB);
                    if (player_request(PLAYER_COMMAND_EQ_BAND, NULL, enc) != PLAYER_CONTROL_OK) {
                        eq_band_restore_mask |= (uint8_t)(1U << b);
                    }
                }
            }
        }
        if (snap.stereo_balance != persist_state.stereo_balance) {
            uint32_t enc = (uint32_t)((int32_t)persist_state.stereo_balance - AUDIO_BALANCE_MIN_DB);
            if (player_request(PLAYER_COMMAND_BALANCE, NULL, enc) != PLAYER_CONTROL_OK) {
                balance_restore_pending = true;
            }
        }
        play_mode = (PlayMode)persist_state.play_mode;
        set_button_text(mode_button, mode_caption(play_mode));
        set_button_accent(mode_button, play_mode != PLAY_MODE_SEQUENTIAL);
    }

    if (has_persisted_state &&
        persist_state.format_filter < (uint8_t)UI_FORMAT_FILTER_COUNT) {
        list_win.filter = (UiFormatFilter)persist_state.format_filter;
    } else {
        list_win.filter = UI_FORMAT_FILTER_ALL;
    }

    {
        UiFormatFilter qf = (has_persisted_state &&
                             persist_state.queue_format_filter < (uint8_t)UI_FORMAT_FILTER_COUNT) ?
                            (UiFormatFilter)persist_state.queue_format_filter :
                            UI_FORMAT_FILTER_ALL;

        if (has_persisted_state && persist_state.queue_kind == (uint8_t)PERSIST_QUEUE_FORMAT &&
            qf != UI_FORMAT_FILTER_ALL) {
            uint32_t limit = library->count <= LIBRARY_MAX_TRACKS ? library->count : LIBRARY_MAX_TRACKS;
            uint32_t i;
            for (i = 0U; i < limit; ++i) {
                active_queue[i] = (uint16_t)i;
            }
            active_queue_count = filter_track_array(active_queue, limit, qf);
            if (active_queue_count > 0U) {
                active_tab = BROWSER_TAB_FORMATS;
                opened_format = ui_list_filter_to_audio_format(qf);
                active_queue_kind = PERSIST_QUEUE_FORMAT;
                active_queue_filter = qf;
                active_queue_hash = 0ULL;
                active_queue_revision++;
                queue_ready = true;
            }
        } else if (has_persisted_state && persist_state.queue_kind == (uint8_t)PERSIST_QUEUE_FAVORITES) {
            uint32_t raw_count = collect_favorite_tracks(active_queue, LIBRARY_MAX_TRACKS);
            active_queue_count = filter_track_array(active_queue, raw_count, qf);
            if (active_queue_count > 0U) {
                active_tab = BROWSER_TAB_FAVS;
                active_queue_kind = PERSIST_QUEUE_FAVORITES;
                active_queue_filter = qf;
                active_queue_hash = 0ULL;
                active_queue_revision++;
                queue_ready = true;
            }
        } else if (has_persisted_state && persist_state.queue_kind == (uint8_t)PERSIST_QUEUE_PLAYLIST &&
                   persist_state.queue_hash != 0ULL) {
            uint32_t pl_count = player_playlist_count();
            uint32_t i;
            for (i = 0U; i < pl_count; ++i) {
                PlaylistInfo info;
                if (player_playlist_info(i, &info) && info.path_hash == persist_state.queue_hash) {
                    uint32_t raw_count = player_playlist_tracks(i, active_queue, LIBRARY_MAX_TRACKS);
                    uint32_t count = filter_track_array(active_queue, raw_count, qf);
                    if (count > 0U) {
                        active_tab = BROWSER_TAB_PLAYLISTS;
                        opened_playlist = (int32_t)i;
                        copy_utf8_clean(opened_playlist_name, sizeof opened_playlist_name, info.name);
                        opened_playlist_hash = info.path_hash;
                        active_queue_count = count;
                        active_queue_kind = PERSIST_QUEUE_PLAYLIST;
                        active_queue_filter = qf;
                        active_queue_hash = info.path_hash;
                        active_queue_revision++;
                        queue_ready = true;
                    }
                    break;
                }
            }
        } else if (has_persisted_state && persist_state.queue_kind == (uint8_t)PERSIST_QUEUE_FOLDER &&
                   find_folder_by_hash(library, persist_state.queue_hash,
                                       current_folder, sizeof current_folder)) {
            uint32_t count = 0U;
            player_list_folder_filtered(current_folder, ui_list_filter_to_audio_format(qf),
                                        NULL, 0U, NULL, 0U,
                                        active_queue, &count, LIBRARY_MAX_TRACKS);
            if (count > 0U) {
                active_tab = BROWSER_TAB_FOLDERS;
                active_queue_count = count;
                active_queue_kind = PERSIST_QUEUE_FOLDER;
                active_queue_filter = qf;
                active_queue_hash = persist_state.queue_hash;
                active_queue_revision++;
                queue_ready = true;
            } else {
                copy_utf8_clean(current_folder, sizeof current_folder, "0:");
            }
        } else if (has_persisted_state && persist_state.queue_kind == (uint8_t)PERSIST_QUEUE_ALL &&
                   qf != UI_FORMAT_FILTER_ALL) {
            uint32_t limit = library->count <= LIBRARY_MAX_TRACKS ? library->count : LIBRARY_MAX_TRACKS;
            uint32_t i;
            for (i = 0U; i < limit; ++i) {
                active_queue[i] = (uint16_t)i;
            }
            active_queue_count = filter_track_array(active_queue, limit, qf);
            if (active_queue_count > 0U) {
                active_tab = BROWSER_TAB_ALL;
                active_queue_kind = PERSIST_QUEUE_ALL;
                active_queue_filter = qf;
                active_queue_hash = 0ULL;
                active_queue_revision++;
                queue_ready = true;
            }
        }
    }

    if (!queue_ready) {
        active_tab = BROWSER_TAB_ALL;
        opened_format = AUDIO_FORMAT_UNKNOWN;
        copy_utf8_clean(current_folder, sizeof current_folder, "0:");
        opened_playlist = -1;
        opened_playlist_name[0] = '\0';
        opened_playlist_hash = 0ULL;
        populate_all_queue(library);
    }

    if (has_persisted_state && persist_state.last_track_hash != 0ULL) {
        found_track = player_find_track_by_hash(persist_state.last_track_hash);
    }

    if (found_track >= 0 &&
        player_library_path((uint32_t)found_track, current_path, sizeof current_path)) {
        uint32_t i;
        const char *separator;
        const char *filename;
        size_t folder_bytes;

        selected = found_track;
        current_track_hash = playlist_path_hash(current_path);
        active_queue_pos = -1;
        for (i = 0U; i < active_queue_count; ++i) {
            if (active_queue[i] == (uint16_t)found_track) {
                active_queue_pos = (int32_t)i;
                break;
            }
        }
        if (active_queue_pos < 0 && active_queue_kind != PERSIST_QUEUE_FAVORITES) {
            active_tab = BROWSER_TAB_ALL;
            opened_format = AUDIO_FORMAT_UNKNOWN;
            copy_utf8_clean(current_folder, sizeof current_folder, "0:");
            opened_playlist = -1;
            opened_playlist_name[0] = '\0';
            opened_playlist_hash = 0ULL;
            populate_all_queue(library);
        }
        removed_queue_slot = active_queue_pos >= 0 ? (uint32_t)active_queue_pos : 0U;
        if (play_mode == PLAY_MODE_SHUFFLE && active_queue_count > 0U) {
            build_shuffle_cycle(active_queue_count, active_queue_pos, -1);
            shuffle_queue_revision = active_queue_revision;
        }

        preloaded_resume = true;
        resume_duration_ms = persist_state.last_duration_ms;
        resume_position_ms = persist_state.last_position_ms;
        if (resume_duration_ms > 0U && resume_position_ms > resume_duration_ms) {
            resume_position_ms = resume_duration_ms;
        }

        separator = strrchr(current_path, '/');
        filename = separator != NULL ? separator + 1 : current_path;
        folder_bytes = separator != NULL ? (size_t)(separator - current_path) : 0U;
        memcpy(scratch_path, current_path, folder_bytes);
        scratch_path[folder_bytes] = '\0';

        set_track_title_text(filename);
        set_track_artist_text(persist_state.last_artist[0] != '\0' ?
                              persist_state.last_artist : scratch_path);
        show_now(true);
    } else {
        if (has_persisted_state && persist_state.last_track_hash != 0ULL) {
            /* Persisted track disappeared from SD: fall back to unfiltered All queue cleanly. */
            active_tab = BROWSER_TAB_ALL;
            opened_format = AUDIO_FORMAT_UNKNOWN;
            copy_utf8_clean(current_folder, sizeof current_folder, "0:");
            opened_playlist = -1;
            opened_playlist_name[0] = '\0';
            opened_playlist_hash = 0ULL;
            populate_all_queue(library);
        }
        show_now(false);
    }

    update_tab_accents();
    refresh_header_fav_button();
    refresh_fav_snapshot();
    refresh_track_summary_snapshot(NULL);
}

static void refresh_live_status(const PlayerDiagnostics *player, const PlayerLibrary *library)
{
    char status[48];
    char time_buf[16];
    bool active;
    bool seek_dragging;
    bool net_active = !pending_ui_start && is_net_audio_active(player);
    bool net_stream = (player->audio_source == PLAYER_AUDIO_SOURCE_NET_STREAM);
    const char *state = pending_switch ? "Opening" :
                        player->state == PLAYER_PLAYING ? "Playing" :
                        player->state == PLAYER_PAUSED ? "Paused" :
                        player->state == PLAYER_DRAINING ? "Finishing" :
                        player->state == PLAYER_STARTING ? "Opening" :
                        player->state == PLAYER_ERROR ? "Error" : "Stopped";
    if (seek_in_flight && !player->command_pending && !player->seeking) {
        seek_in_flight = false;
    }
    {
        uint32_t dot_hex;
        uint32_t txt_hex;
        if (notice[0] != '\0' && (int32_t)(notice_until - lv_tick_get()) > 0) {
            set_text(playback_status, notice);
            dot_hex = UI_GOLD_TEXT;
            txt_hex = UI_GOLD_TEXT;
        } else {
            dot_hex = player->state == PLAYER_PLAYING ? UI_EMERALD_LIGHT :
                      player->state == PLAYER_PAUSED ? UI_GOLD_TEXT :
                      player->state == PLAYER_ERROR ? UI_CORAL_TEXT :
                      (pending_switch || player->state == PLAYER_STARTING) ? active_palette.accent :
                      UI_TEXT_MUTED;
            txt_hex = player->state == PLAYER_PLAYING ? UI_TEXT_PRIMARY : UI_TEXT_SECONDARY;
            set_text(playback_status, state);
        }
        if (drawn_status_dot_hex != dot_hex) {
            drawn_status_dot_hex = dot_hex;
            lv_obj_set_style_bg_color(status_dot, lv_color_hex(dot_hex), 0);
            lv_obj_set_style_shadow_color(status_dot, lv_color_hex(dot_hex), 0);
        }
        if (drawn_status_txt_hex != txt_hex) {
            drawn_status_txt_hex = txt_hex;
            lv_obj_set_style_text_color(playback_status, lv_color_hex(txt_hex), 0);
        }
    }
    active = player->state == PLAYER_PLAYING || player->state == PLAYER_DRAINING ||
             player->state == PLAYER_PAUSED;
    enabled(rescan, !net_active && !active && player->state != PLAYER_STARTING &&
                    !player->command_pending && library->status != LIBRARY_SCANNING &&
                    !player->usb_msc.active);
    enabled(usb_button, !net_active &&
                        (player->state == PLAYER_STOPPED || player->state == PLAYER_ERROR) &&
                        !player->command_pending && library->status != LIBRARY_SCANNING &&
                        !player->usb_msc.active);
    enabled(play_button, !player->command_pending && player->state != PLAYER_STARTING &&
                         !player->usb_msc.active &&
                         (net_active ? (active && (!net_stream || player->state != PLAYER_PAUSED))
                                     : (selected >= 0)));
    enabled(stop_button, active && !player->command_pending);
    enabled(previous_button, !net_active && can_step_prev());
    enabled(next_button, !net_active && can_step_next());
    if (ambient_play_btn != NULL) {
        enabled(ambient_play_btn, !player->command_pending && player->state != PLAYER_STARTING &&
                                  !player->usb_msc.active &&
                                  (net_active ? (active && (!net_stream || player->state != PLAYER_PAUSED))
                                              : (selected >= 0)));
    }
    if (ambient_prev_btn != NULL) {
        enabled(ambient_prev_btn, !net_active && can_step_prev());
    }
    if (ambient_next_btn != NULL) {
        enabled(ambient_next_btn, !net_active && can_step_next());
    }
    enabled(seek_slider, !net_active &&
                         ((preloaded_resume && !active && resume_duration_ms != 0U) ||
                          (active && !pending_switch && player->seekable && player->duration_ms != 0U)));
    {
        int8_t play_icon = (player->state == PLAYER_PLAYING || player->state == PLAYER_DRAINING) ?
                           (net_stream ? 2 : 1) : 0;
        if (drawn_play_is_pause != play_icon) {
            lv_obj_t *play_cap = lv_obj_get_child(play_button, 0);
            const char *sym = play_icon == 2 ? LV_SYMBOL_STOP :
                              play_icon == 1 ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY;
            drawn_play_is_pause = play_icon;
            set_button_text(play_button, sym);
            if (ambient_play_btn != NULL) {
                set_button_text(ambient_play_btn, sym);
            }
            if (play_cap != NULL) {
                /* Visually center asymmetric play triangle 2px right of bounding box center. */
                lv_obj_set_style_translate_x(play_cap, play_icon == 0 ? 2 : 0, 0);
            }
        }
    }

    if (!net_active && preloaded_resume && !active) {
        if (lv_obj_has_state(seek_slider, LV_STATE_PRESSED) && resume_duration_ms != 0U) {
            int32_t permille = lv_slider_get_value(seek_slider);
            uint32_t preview_ms;
            if (permille < 0) permille = 0;
            if (permille > 1000) permille = 1000;
            preview_ms = (uint32_t)(((uint64_t)(uint32_t)permille * resume_duration_ms) / 1000ULL);
            resume_position_ms = preview_ms;
            format_mmss(time_buf, sizeof time_buf, preview_ms / 1000U);
            set_text(time_elapsed, time_buf);
            set_cover_progress_arc(permille);
        } else {
            format_mmss(time_buf, sizeof time_buf, resume_position_ms / 1000U);
            set_text(time_elapsed, time_buf);
            if (resume_duration_ms != 0U) {
                uint64_t permille = ((uint64_t)resume_position_ms * 1000ULL) / resume_duration_ms;
                if (permille > 1000ULL) permille = 1000ULL;
                lv_slider_set_value(seek_slider, (int32_t)permille, LV_ANIM_OFF);
                set_cover_progress_arc((int32_t)permille);
            } else {
                lv_slider_set_value(seek_slider, 0, LV_ANIM_OFF);
                set_cover_progress_arc(0);
            }
        }
        if (resume_duration_ms != 0U) {
            format_mmss(time_buf, sizeof time_buf, resume_duration_ms / 1000U);
            set_text(time_total, time_buf);
        } else {
            set_text(time_total, "--:--");
        }
    } else {
        seek_dragging = lv_obj_has_state(seek_slider, LV_STATE_PRESSED) ||
                        (seek_in_flight && (player->command_pending || player->seeking));
        if (seek_dragging && !pending_switch && player->duration_ms != 0U) {
            int32_t permille = lv_slider_get_value(seek_slider);
            uint32_t preview_ms;
            if (permille < 0) permille = 0;
            if (permille > 1000) permille = 1000;
            preview_ms = (uint32_t)(((uint64_t)(uint32_t)permille * player->duration_ms) / 1000ULL);
            format_mmss(time_buf, sizeof time_buf, preview_ms / 1000U);
            set_text(time_elapsed, time_buf);
            set_cover_progress_arc(permille);
        } else {
            uint32_t seconds = (!pending_switch && player->sample_rate != 0U) ?
                               (uint32_t)(player->consumed_frames / player->sample_rate) : 0U;
            format_mmss(time_buf, sizeof time_buf, seconds);
            set_text(time_elapsed, time_buf);
            if (seek_snap_until_ms == 0U || (int32_t)(seek_snap_until_ms - lv_tick_get()) <= 0) {
                seek_snap_until_ms = 0U;
                if (!pending_switch && player->duration_ms != 0U && player->sample_rate != 0U) {
                    uint64_t elapsed_ms = (player->consumed_frames * 1000ULL) / player->sample_rate;
                    uint64_t permille = (elapsed_ms * 1000ULL) / player->duration_ms;
                    if (permille > 1000ULL) permille = 1000ULL;
                    lv_slider_set_value(seek_slider, (int32_t)permille, LV_ANIM_OFF);
                    set_cover_progress_arc((int32_t)permille);
                } else {
                    lv_slider_set_value(seek_slider, 0, LV_ANIM_OFF);
                    set_cover_progress_arc(0);
                }
            }
        }
        if (!pending_switch && player->duration_ms != 0U) {
            format_mmss(time_buf, sizeof time_buf, player->duration_ms / 1000U);
            set_text(time_total, time_buf);
        } else {
            set_text(time_total, "--:--");
        }
    }

    if (ambient_time_label != NULL) {
        char amb_time[24];
        (void)snprintf(amb_time, sizeof amb_time, "%s / %s",
                       lv_label_get_text(time_elapsed), lv_label_get_text(time_total));
        set_text(ambient_time_label, amb_time);
    }

    {
        uint32_t display_vol;
        const char *vol_icon;
        int8_t muted_color = player->muted ? 1 : 0;
        sync_edge_vol_state(player);
        display_vol = edge_vol_active ? (uint32_t)edge_vol_target : player->volume;
        vol_icon = (player->muted || display_vol == 0U) ? LV_SYMBOL_MUTE :
                   display_vol < 50U ? LV_SYMBOL_VOLUME_MID : LV_SYMBOL_VOLUME_MAX;
        (void)snprintf(status, sizeof status, "%s Vol %lu",
                       vol_icon,
                       (unsigned long)display_vol);
        set_text(volume_text, status);
        if (drawn_vol_muted_color != muted_color) {
            drawn_vol_muted_color = muted_color;
            lv_obj_set_style_text_color(volume_text,
                                        lv_color_hex(player->muted ? UI_CORAL_TEXT : UI_TEXT_SECONDARY), 0);
        }
        if (!lv_obj_has_state(volume_slider, LV_STATE_PRESSED)) {
            lv_slider_set_value(volume_slider, (int32_t)display_vol,
                                (boot_active || gesture_tracker.dragging_edge_vol) ? LV_ANIM_OFF : LV_ANIM_ON);
        }
    }
    if (!net_active && visuals != NULL && !preloaded_resume) {
        if (visuals->lyrics_result == LYRICS_OK) {
            int32_t line = lyrics_current_with_offset(&visuals->lyrics, player->consumed_frames,
                                                      player->sample_rate, lyric_offset_ms);
            current_lyric_line = line;
            if (line >= 0) {
                const char *curr = visuals->lyrics.text + visuals->lyrics.lines[line].offset;
                const char *prev = line > 0 ?
                                   visuals->lyrics.text + visuals->lyrics.lines[line - 1].offset : "";
                const char *next = (uint32_t)(line + 1) < visuals->lyrics.count ?
                                   visuals->lyrics.text + visuals->lyrics.lines[line + 1].offset : "";
                set_text(lyric_preview, curr);
                set_text(lyric_prev, prev);
                set_text(lyric_curr, curr);
                set_text(lyric_next, next);
                if (ambient_lyric_curr != NULL) {
                    set_text(ambient_lyric_curr, curr);
                }
                if (ambient_lyric_next != NULL) {
                    set_text(ambient_lyric_next, next);
                }
            } else {
                const char *upcoming = visuals->lyrics.count > 0U ?
                                       visuals->lyrics.text + visuals->lyrics.lines[0].offset : "";
                set_text(lyric_preview, "");
                set_text(lyric_prev, "");
                set_text(lyric_curr, "");
                set_text(lyric_next, upcoming);
                if (ambient_lyric_curr != NULL) {
                    set_text(ambient_lyric_curr, "");
                }
                if (ambient_lyric_next != NULL) {
                    set_text(ambient_lyric_next, upcoming);
                }
            }
        } else {
            const char *fallback = visuals->lyrics_result == LYRICS_EMPTY ?
                                   "No lyrics" : "Lyrics unavailable";
            set_text(lyric_preview, fallback);
            set_text(lyric_prev, "");
            set_text(lyric_curr, fallback);
            set_text(lyric_next, "");
            if (ambient_lyric_curr != NULL) {
                set_text(ambient_lyric_curr, fallback);
            }
            if (ambient_lyric_next != NULL) {
                set_text(ambient_lyric_next, "");
            }
        }
    }
    refresh_audio_curtain_state(player);
    refresh_visualizer(player);
}

static bool artwork_yield(void *context)
{
    uint32_t now;
    bool ota_pending;
    UiCritState crit;
    (void)context;
    crit = ui_crit_enter();
    ota_pending = ota_requested.active;
    ui_crit_exit(crit);
    if (cancel_cover_decode || ota_pending) {
        cancel_cover_decode = true;
        return false;
    }
    now = os_time_ms();
    if ((int32_t)(now - artwork_yield_next_ms) >= 0) {
        uint32_t elapsed = now - last_step_ms;
        PlayerDiagnostics player;
        PlayerLibrary library;
        lv_tick_inc(elapsed);
        (void)lv_timer_handler();
        diagnostics.frames++;
        if (cancel_cover_decode) {
            last_step_ms = os_time_ms();
            return false;
        }
        player_get_diagnostics(&player);
        if (player.generation != cover_generation) {
            cancel_cover_decode = true;
            last_step_ms = os_time_ms();
            return false;
        }
        player_get_library(&library);
        refresh_live_status(&player, &library);
        /* Measure next decode window AFTER lv_timer_handler finishes so VSYNC waits never starve decode. */
        last_step_ms = os_time_ms();
        artwork_yield_next_ms = last_step_ms + ARTWORK_YIELD_INTERVAL_MS;
    }
    return true;
}

static void bind_cover(uint32_t generation, const TrackMetadata *metadata)
{
    lv_draw_buf_t *decoded;
    uint32_t error = 0;
    cover_generation = generation;
    diagnostics.image_error = 0;
    release_boot_vinyl();
    release_now_art_caches();
    release_ambient_vinyl();
    release_ambient_art_caches();
    decoding_cover = true;
    cancel_cover_decode = false;
    artwork_yield_next_ms = os_time_ms() + ARTWORK_YIELD_INTERVAL_MS;
    decoded = ui_artwork_decode(metadata, &error, artwork_yield, NULL);
    decoding_cover = false;
    if (cancel_cover_decode) {
        if (decoded != NULL) {
            lv_draw_buf_destroy(decoded);
        }
        if (active_screen == SCREEN_AMBIENT && cover_pixels == NULL) {
            sync_ambient_cover(false);
        }
        return;
    }
    diagnostics.image_error = error;
    cover_pixels = decoded;
    if (cover_pixels != NULL) {
        UiArtworkPalette extracted;
        uint32_t min_dim = cover_pixels->header.w < cover_pixels->header.h ?
                           cover_pixels->header.w : cover_pixels->header.h;
        uint32_t radius_px = (min_dim * COVER_CORNER_RADIUS_PX) / BOOT_SPLASH_COVER_SIZE;
        ui_artwork_extract_palette(cover_pixels, &extracted);
        ambient_backdrop_valid = ui_artwork_make_ambient_backdrop(
            cover_pixels, ambient_backdrop_pixels,
            UI_AMBIENT_BACKDROP_W, UI_AMBIENT_BACKDROP_H);
        if (ambient_backdrop_valid) {
            lv_image_cache_drop(&ambient_backdrop_descriptor);
            if (now_backdrop_img != NULL) {
                if (build_upscaled_backdrop(&now_backdrop_buf, &now_backdrop_descriptor,
                                            DISPLAY_WIDTH, 234U, 140U)) {
                    lv_image_set_src(now_backdrop_img, &now_backdrop_descriptor);
                    lv_image_set_scale_x(now_backdrop_img, LV_SCALE_NONE);
                    lv_image_set_scale_y(now_backdrop_img, LV_SCALE_NONE);
                    lv_image_set_antialias(now_backdrop_img, false);
                    lv_obj_set_style_image_opa(now_backdrop_img, LV_OPA_COVER, 0);
                } else {
                    lv_image_set_src(now_backdrop_img, &ambient_backdrop_descriptor);
                    lv_image_set_scale_x(now_backdrop_img,
                                         (DISPLAY_WIDTH * LV_SCALE_NONE) / UI_AMBIENT_BACKDROP_W);
                    lv_image_set_scale_y(now_backdrop_img,
                                         (234U * LV_SCALE_NONE) / UI_AMBIENT_BACKDROP_H);
                    lv_image_set_antialias(now_backdrop_img, true);
                    lv_obj_set_style_image_opa(now_backdrop_img, 140, 0);
                }
                lv_obj_remove_flag(now_backdrop_img, LV_OBJ_FLAG_HIDDEN);
                lv_obj_invalidate(now_backdrop_img);
            }
        } else {
            if (now_backdrop_img != NULL) {
                lv_obj_add_flag(now_backdrop_img, LV_OBJ_FLAG_HIDDEN);
            }
        }
        /* Pre-scale 1:1 96x96 thumbnail so LVGL 9 DMA2D draw unit blits/blends cover in hardware. */
        cover_thumb_pixels = ui_artwork_downscale_cover(cover_pixels, BOOT_SPLASH_COVER_SIZE);
        if (cover_thumb_pixels != NULL) {
            uint32_t thumb_min = cover_thumb_pixels->header.w < cover_thumb_pixels->header.h ?
                                 cover_thumb_pixels->header.w : cover_thumb_pixels->header.h;
            uint32_t thumb_rad = (thumb_min * COVER_CORNER_RADIUS_PX) / BOOT_SPLASH_COVER_SIZE;
            if (thumb_rad >= 2U) {
                ui_artwork_apply_rounded_mask(cover_thumb_pixels, thumb_rad);
            }
            memset(&cover_thumb_descriptor, 0, sizeof cover_thumb_descriptor);
            cover_thumb_descriptor.header = cover_thumb_pixels->header;
            cover_thumb_descriptor.data_size = cover_thumb_pixels->data_size;
            cover_thumb_descriptor.data = cover_thumb_pixels->data;
        }
        if (radius_px >= 2U) {
            ui_artwork_apply_rounded_mask(cover_pixels, radius_px);
        }
        memset(&cover_descriptor, 0, sizeof cover_descriptor);
        cover_descriptor.header = cover_pixels->header;
        cover_descriptor.data_size = cover_pixels->data_size;
        cover_descriptor.data = cover_pixels->data;
        if (cover_thumb_pixels != NULL) {
            lv_image_set_src(cover, &cover_thumb_descriptor);
            lv_image_set_scale(cover, LV_SCALE_NONE);
            lv_image_set_antialias(cover, false);
        } else {
            lv_image_set_src(cover, &cover_descriptor);
            lv_image_set_scale(cover, BOOT_SPLASH_COVER_SIZE * LV_SCALE_NONE /
                                (cover_pixels->header.w > cover_pixels->header.h ?
                                 cover_pixels->header.w : cover_pixels->header.h));
            lv_image_set_antialias(cover, true);
        }
        lv_obj_set_size(cover, BOOT_SPLASH_COVER_SIZE, BOOT_SPLASH_COVER_SIZE);
        lv_image_set_inner_align(cover, LV_IMAGE_ALIGN_CENTER);
        lv_image_set_rotation(cover, 0);
        lv_image_set_pivot(cover, LV_PCT(50), LV_PCT(50));
        lv_obj_set_style_radius(cover, 0, 0);
        lv_obj_set_style_clip_corner(cover, false, 0);
        start_cover_fade_in(true);
        sync_ambient_cover(true);
        transition_dynamic_palette(&extracted);
    } else {
        bind_default_cover(true);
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
    if (elapsed >= BOOT_DURATION_MS &&
        library->status != LIBRARY_IDLE &&
        library->status != LIBRARY_SCANNING) {
        boot_active = false;
        lv_obj_add_flag(boot_view, LV_OBJ_FLAG_HIDDEN);
        release_boot_vinyl();
        refresh_browse_state_snapshot();
        return;
    }
    angle = (uint32_t)((((uint64_t)elapsed * 1800ULL) / 1000ULL) % 3600ULL);
    if (angle != last_boot_angle) {
        lv_image_set_rotation(boot_vinyl, (int32_t)angle);
        last_boot_angle = angle;
    }
    phase = elapsed % 800U;
    pulse_size = 76U + 2U * ((phase * 18U) / 800U);
    pulse_opa = 180U - (phase * 180U) / 800U;
    lv_obj_set_size(boot_pulse, (int32_t)pulse_size, (int32_t)pulse_size);
    lv_obj_set_pos(boot_pulse,
                   (int32_t)(DISPLAY_WIDTH / 2U - pulse_size / 2U),
                   (int32_t)(86U - pulse_size / 2U));
    lv_obj_set_style_border_opa(boot_pulse, (lv_opa_t)pulse_opa, 0);
    progress = elapsed < BOOT_DURATION_MS ?
               (int32_t)(8U + (elapsed * 84U) / BOOT_DURATION_MS) :
               ((library->status == LIBRARY_SCANNING || library->status == LIBRARY_IDLE) ? 92 : 100);
    lv_bar_set_value(boot_bar, progress, LV_ANIM_OFF);
}

static void flush_pending_persistence(void)
{
    if (persist_dirty_bkp || persist_dirty_flash) {
        bool flush_flash = persist_dirty_flash;
        persist_dirty_bkp = false;
        persist_dirty_flash = false;
        if (flush_flash) {
            pending_track_qspi_flush = false;
        }
        (void)persist_save(&persist_state, flush_flash);
    }
}

static void activate_row_by_index(uint32_t row_idx)
{
    RowItem item;
    if (active_screen != SCREEN_LIBRARY || view_library_scanning || row_idx >= list_win.total_items) {
        return;
    }
    memset(&item, 0, sizeof item);
    if (active_tab == BROWSER_TAB_FORMATS) {
        if (opened_format == AUDIO_FORMAT_UNKNOWN) {
            if (row_idx >= view_format_count) {
                return;
            }
            item.kind = ROW_KIND_FORMAT;
            item.item_index = row_idx;
            handle_container_item_click(&item);
            return;
        }
        if (row_idx >= view_track_count) {
            return;
        }
        item.kind = ROW_KIND_TRACK;
        item.item_index = view_tracks[row_idx];
        item.queue_offset = row_idx;
        handle_track_item_click(&item);
        return;
    }
    if (active_tab == BROWSER_TAB_FOLDERS) {
        if (row_idx < view_sub_count) {
            item.kind = ROW_KIND_FOLDER;
            item.item_index = row_idx;
            handle_container_item_click(&item);
            return;
        }
        {
            uint32_t offset = row_idx - view_sub_count;
            if (offset >= view_track_count) {
                return;
            }
            item.kind = ROW_KIND_TRACK;
            item.item_index = view_tracks[offset];
            item.queue_offset = offset;
            handle_track_item_click(&item);
            return;
        }
    }
    if (active_tab == BROWSER_TAB_PLAYLISTS && opened_playlist < 0) {
        if (row_idx >= view_sub_count) {
            return;
        }
        item.kind = ROW_KIND_PLAYLIST;
        item.item_index = view_playlists[row_idx];
        handle_container_item_click(&item);
        return;
    }
    if (row_idx < view_track_count) {
        item.kind = ROW_KIND_TRACK;
        item.item_index = view_tracks[row_idx];
        item.queue_offset = row_idx;
        handle_track_item_click(&item);
    }
}

static void process_pending_ui_action(const PlayerLibrary *library)
{
    uint32_t processed = 0U;

    while (processed < UI_ACTION_QUEUE_CAPACITY) {
        PlayerUiActionKind kind = PLAYER_UI_ACTION_NONE;
        uint32_t value = 0U;
        UiCritState state;

        if (boot_active || active_screen == SCREEN_USB ||
            library->status == LIBRARY_IDLE || library->status == LIBRARY_SCANNING) {
            state = ui_crit_enter();
            ui_action_head = 0U;
            ui_action_tail = 0U;
            ui_action_count = 0U;
            ui_actions_enabled = false;
            ui_crit_exit(state);
            return;
        }
        state = ui_crit_enter();
        if (ui_action_count > 0U) {
            kind = ui_action_queue[ui_action_head].kind;
            value = ui_action_queue[ui_action_head].value;
            ui_action_head = (uint8_t)((ui_action_head + 1U) % UI_ACTION_QUEUE_CAPACITY);
            ui_action_count--;
        }
        ui_crit_exit(state);

        if (kind == PLAYER_UI_ACTION_NONE) {
            return;
        }
        processed++;
        last_activity_ms = lv_tick_get();
        if (kind == PLAYER_UI_ACTION_TAB && value < UI_LIST_BROWSER_TABS) {
            if (active_screen != SCREEN_LIBRARY) {
                show_screen(SCREEN_LIBRARY);
            }
            select_browser_tab((BrowserTab)value);
        } else if (kind == PLAYER_UI_ACTION_FORMAT && value < (uint32_t)AUDIO_FORMAT_COUNT) {
            if (active_screen != SCREEN_LIBRARY) {
                show_screen(SCREEN_LIBRARY);
            }
            active_tab = BROWSER_TAB_FORMATS;
            opened_format = (AudioFormat)value;
            list_win.saved_scroll_y[BROWSER_TAB_FORMATS] = 0;
            update_tab_accents();
            rebuild_library(library);
        } else if (kind == PLAYER_UI_ACTION_FILTER && value < (uint32_t)UI_FORMAT_FILTER_COUNT) {
            apply_format_filter((UiFormatFilter)value, false);
        } else if (kind == PLAYER_UI_ACTION_PLAY_ROW) {
            activate_row_by_index(value);
        } else if (kind == PLAYER_UI_ACTION_NEXT) {
            step_next_track();
        } else if (kind == PLAYER_UI_ACTION_PREV) {
            step_previous_track();
        } else if (kind == PLAYER_UI_ACTION_PLAY_MODE && value < 4U) {
            set_play_mode((PlayMode)value, false);
        } else if (kind == PLAYER_UI_ACTION_TOGGLE_FAV) {
            if (value == UINT32_MAX) {
                PlayerDiagnostics snap;
                player_get_diagnostics(&snap);
                if (!is_net_audio_active(&snap)) {
                    toggle_favorite_by_hash(current_track_hash);
                }
            } else if (value < library->count &&
                       player_library_path(value, scratch_path, sizeof scratch_path)) {
                toggle_favorite_by_hash(playlist_path_hash(scratch_path));
            }
        } else if (kind == PLAYER_UI_ACTION_SCREEN) {
            if (value == (uint32_t)PLAYER_UI_SCREEN_LIBRARY) {
                show_screen(SCREEN_LIBRARY);
            } else if (value == (uint32_t)PLAYER_UI_SCREEN_NOW) {
                show_screen(SCREEN_NOW);
            } else if (value == (uint32_t)PLAYER_UI_SCREEN_STATS) {
                show_screen(SCREEN_STATS);
            } else if (value == (uint32_t)PLAYER_UI_SCREEN_AMBIENT) {
                show_screen(SCREEN_AMBIENT);
            }
        } else if (kind == PLAYER_UI_ACTION_ALARM_SNOOZE) {
            PlayerDiagnostics snap;
            player_get_diagnostics(&snap);
            handle_alarm_snooze(&snap, library);
        } else if (kind == PLAYER_UI_ACTION_ALARM_DISMISS) {
            PlayerDiagnostics snap;
            player_get_diagnostics(&snap);
            handle_alarm_dismiss(&snap, library);
        }
    }
}

static void update(uint32_t elapsed_ms)
{
    PlayerDiagnostics player;
    PlayerLibrary library;
    const TrackMetadata *metadata = NULL;
    bool should_decode_cover = false;
    bool alarm_suppressed;
    bool net_active;

    player_get_diagnostics(&player);
    player_get_library(&library);

    {
        UiCritState crit = ui_crit_enter();
        if (clock_summary_dirty) {
            clock_summary = clock_summary_req;
            clock_summary_dirty = false;
        }
        if (net_audio_summary_dirty) {
            net_audio_summary = net_audio_summary_req;
            net_audio_summary_dirty = false;
        }
        ui_crit_exit(crit);
    }

    if (pending_switch && !player.command_pending &&
        player.generation != pending_from_generation) {
        pending_switch = false;
        if (pending_ui_start) {
            synced_generation = player.generation;
            pending_ui_start = false;
        }
    }

    if (!boot_restored && library.status == LIBRARY_IDLE &&
        !player.command_pending && !player.usb_msc.active &&
        (player.state == PLAYER_STOPPED || player.state == PLAYER_ERROR)) {
        (void)player_scan_library();
        player_get_library(&library);
    }

    if (!boot_restored && library.status != LIBRARY_IDLE && library.status != LIBRARY_SCANNING) {
        restore_boot_state(&library);
        player_get_diagnostics(&player);
    } else if (boot_restored && library.status != LIBRARY_IDLE && library.status != LIBRARY_SCANNING) {
        bool refreshed = false;
        if (volume_restore_pending &&
            player_request(PLAYER_COMMAND_VOLUME, NULL, persist_state.volume) == PLAYER_CONTROL_OK) {
            volume_restore_pending = false;
            edge_vol_active = false;
            refreshed = true;
        }
        if (eq_restore_pending &&
            player_request(PLAYER_COMMAND_EQ, NULL, persist_state.eq_preset) == PLAYER_CONTROL_OK) {
            eq_restore_pending = false;
            refreshed = true;
        }
        if (route_restore_pending &&
            player_request(PLAYER_COMMAND_ROUTE, NULL, persist_state.output_route) == PLAYER_CONTROL_OK) {
            route_restore_pending = false;
            refreshed = true;
        }
        if (eq_band_restore_mask != 0U) {
            uint32_t b;
            for (b = 0U; b < AUDIO_EQ_BANDS; ++b) {
                if ((eq_band_restore_mask & (uint8_t)(1U << b)) != 0U) {
                    uint32_t enc = (b << 8U) |
                        (uint32_t)((int32_t)persist_state.custom_eq_bands[b] - AUDIO_EQ_MIN_DB);
                    if (player_request(PLAYER_COMMAND_EQ_BAND, NULL, enc) == PLAYER_CONTROL_OK) {
                        eq_band_restore_mask &= (uint8_t)~(1U << b);
                        refreshed = true;
                    }
                    break;
                }
            }
        }
        if (balance_restore_pending) {
            uint32_t enc = (uint32_t)((int32_t)persist_state.stereo_balance - AUDIO_BALANCE_MIN_DB);
            if (player_request(PLAYER_COMMAND_BALANCE, NULL, enc) == PLAYER_CONTROL_OK) {
                balance_restore_pending = false;
                refreshed = true;
            }
        }
        if (refreshed) {
            player_get_diagnostics(&player);
        }
    }

    if (boot_restored) {
        apply_pending_alarm_and_time_prefs(&player, &library);
    }

    if (library.generation != last_library_generation || library.status != last_library_status ||
        (library.status != LIBRARY_SCANNING && library.count != last_library_count)) {
        bool generation_changed = (last_library_generation != UINT32_MAX &&
                                   library.generation != last_library_generation);
        if (library.status == LIBRARY_SCANNING || generation_changed) {
            uint32_t tab_i;
            for (tab_i = 0U; tab_i < UI_LIST_BROWSER_TABS; ++tab_i) {
                list_win.saved_scroll_y[tab_i] = 0;
            }
            list_win.scroll_y = 0;
            if (track_list != NULL) {
                lv_anim_delete(track_list, NULL);
            }
        }
        if (boot_restored && generation_changed) {
            reset_selection_for_rescan();
        }
        if (boot_restored && library.status != LIBRARY_IDLE &&
            library.status != LIBRARY_SCANNING &&
            active_queue_count == 0U && selected < 0 &&
            active_queue_kind == PERSIST_QUEUE_ALL) {
            populate_all_queue(&library);
        }
        rebuild_library(&library);
        last_library_generation = library.generation;
        last_library_status = library.status;
        last_library_count = library.count;
    }

    process_pending_ui_action(&library);
    (void)process_pending_remote_alarm_hooks();
    player_get_diagnostics(&player);

    alarm_suppressed = boot_active || ota_ui_active ||
                       active_screen == SCREEN_OTA ||
                       active_screen == SCREEN_USB ||
                       player.usb_msc.active;
    {
        uint8_t cur_vol = (sleep_timer_is_fading(&sleep_timer) || volume_restore_pending)
                          ? persist_state.volume
                          : (edge_vol_active ? (uint8_t)edge_vol_target : (uint8_t)player.volume);
        AlarmState prev_alarm_state = alarm_clock_state(&alarm_clock);
        AlarmAction alarm_act = alarm_clock_tick(&alarm_clock,
                                                 elapsed_ms,
                                                 clock_summary.utc_epoch,
                                                 clock_summary.year,
                                                 clock_summary.month,
                                                 clock_summary.day,
                                                 clock_summary.hour,
                                                 clock_summary.minute,
                                                 clock_summary.weekday,
                                                 clock_summary.valid,
                                                 alarm_suppressed,
                                                 cur_vol,
                                                 player.muted);
        if (alarm_act.kind != ALARM_ACTION_NONE || alarm_act.restore_audio) {
            execute_alarm_action(&alarm_act, &player, &library);
            player_get_diagnostics(&player);
        } else {
            if (prev_alarm_state != ALARM_STATE_IDLE &&
                alarm_clock_state(&alarm_clock) == ALARM_STATE_IDLE) {
                alarm_pending_pause = false;
                alarm_track_index = -1;
                alarm_banner_track_buf[0] = '\0';
                restore_alarm_resume_snapshot();
                refresh_alarm_snapshot();
            }
            if (retry_pending_alarm_commands(&player)) {
                player_get_diagnostics(&player);
            }
        }
    }

    net_active = !pending_ui_start && is_net_audio_active(&player);
    if (net_active && !net_audio_ui_active) {
        net_audio_ui_active = true;
        net_audio_ui_is_stream = (player.audio_source == PLAYER_AUDIO_SOURCE_NET_STREAM);
        clear_visuals(false);
        refresh_header_fav_button();
    } else if (!net_active && net_audio_ui_active) {
        net_audio_ui_active = false;
        net_audio_ui_is_stream = false;
        if (!alarm_playback_active &&
            (player.state == PLAYER_STOPPED || player.state == PLAYER_ERROR)) {
            clear_visuals(false);
            if (selected >= 0 && persist_state.last_track_hash != 0ULL) {
                const char *separator = strrchr(current_path, '/');
                const char *filename = separator != NULL ? separator + 1 : current_path;
                preloaded_resume = true;
                resume_position_ms = persist_state.last_position_ms;
                resume_duration_ms = persist_state.last_duration_ms;
                preserve_resumed_meta = (persist_state.last_title[0] != '\0' ||
                                         persist_state.last_artist[0] != '\0');
                set_track_title_text(persist_state.last_title[0] != '\0' ?
                                     persist_state.last_title : filename);
                set_track_artist_text(persist_state.last_artist[0] != '\0' ?
                                      persist_state.last_artist : "");
            } else {
                set_track_title_text("Select a track");
                set_track_artist_text("");
            }
            synced_generation = player.generation;
        }
        refresh_header_fav_button();
    } else if (net_active) {
        net_audio_ui_is_stream = (player.audio_source == PLAYER_AUDIO_SOURCE_NET_STREAM);
    }

    if (!pending_switch && !pending_ui_start &&
        player.generation != 0U && player.generation != synced_generation &&
        library.status != LIBRARY_SCANNING) {
        if (!net_active && player.track_path_hash != 0ULL &&
            (player.state == PLAYER_STARTING || player.state == PLAYER_PLAYING ||
             player.state == PLAYER_PAUSED)) {
            int32_t ext_index = player_find_track_by_hash(player.track_path_hash);
            if (ext_index >= 0 &&
                player_library_path((uint32_t)ext_index, scratch_path, sizeof scratch_path)) {
                sync_external_track((uint32_t)ext_index, scratch_path, player.track_path_hash);
            }
        }
        synced_generation = player.generation;
    }

    if (!net_active && player.completed && player.state == PLAYER_STOPPED &&
        !player.command_pending && !pending_switch && selected >= 0 &&
        player.generation != advanced_generation) {
        uint8_t restore_vol = 0U;
        advanced_generation = player.generation;
        if (alarm_clock_on_track_end(&alarm_clock).kind == ALARM_ACTION_REPLAY) {
            int32_t replay_idx = alarm_track_index >= 0 ? alarm_track_index : selected;
            if (replay_idx >= 0) {
                (void)start_track_core_ex((uint32_t)replay_idx, 0U, true);
            }
            return;
        }
        if (sleep_timer_on_track_end(&sleep_timer, &restore_vol) == SLEEP_ACTION_STOP_AND_SLEEP) {
            persist_state.last_position_ms = 0U;
            persist_dirty_bkp = true;
            persist_dirty_flash = true;
            refresh_sleep_timer_button();
            start_screen_dim(lv_tick_get());
            return;
        }
        if (play_mode == PLAY_MODE_REPEAT_ONE) {
            (void)start_track_core((uint32_t)selected, 0U);
            return;
        }
        if (active_queue_count > 0U) {
            if (play_mode == PLAY_MODE_REPEAT_ALL) {
                uint32_t slot = active_queue_pos >= 0 ?
                                ((uint32_t)active_queue_pos + 1U) % active_queue_count :
                                (removed_queue_slot % active_queue_count);
                start_queue_slot(slot);
                return;
            }
            if (play_mode == PLAY_MODE_SHUFFLE) {
                ensure_shuffle_ready();
                if (shuffle_count > 0U) {
                    ++shuffle_pos;
                    if (shuffle_pos >= shuffle_count) {
                        build_shuffle_cycle(active_queue_count, -1, active_queue_pos);
                        shuffle_queue_revision = active_queue_revision;
                    }
                    start_queue_slot(shuffle_order[shuffle_pos]);
                    return;
                }
            } else if (active_queue_pos >= 0 &&
                       (uint32_t)(active_queue_pos + 1) < active_queue_count) {
                start_queue_slot((uint32_t)(active_queue_pos + 1));
                return;
            } else if (active_queue_pos < 0 && removed_queue_slot < active_queue_count) {
                start_queue_slot(removed_queue_slot);
                return;
            }
        }
        persist_state.last_position_ms = 0U;
        persist_dirty_bkp = true;
        persist_dirty_flash = true;
    }

    if (net_active) {
        char net_line[32];
        const char *net_title = net_audio_title_text(&player);
        const char *net_sub = net_audio_subtitle_text(&player, artist_album_scratch,
                                                      sizeof artist_album_scratch);
        set_track_title_text(net_title);
        set_track_artist_text(net_sub);
        if (player.audio_source == PLAYER_AUDIO_SOURCE_NET_PCM &&
            net_audio_summary.fill_pct > 0U) {
            (void)snprintf(net_line, sizeof net_line, "Buffer %u%%",
                           (unsigned)net_audio_summary.fill_pct);
        } else {
            (void)snprintf(net_line, sizeof net_line, "Live stream");
        }
        set_text(lyric_preview, net_line);
        set_text(lyric_prev, "");
        set_text(lyric_curr, net_line);
        set_text(lyric_next, "");
        if (ambient_lyric_curr != NULL) {
            set_text(ambient_lyric_curr, net_line);
        }
        if (ambient_lyric_next != NULL) {
            set_text(ambient_lyric_next, "");
        }
        refresh_track_summary_snapshot(NULL);
    } else if (!preloaded_resume) {
        bool holding_resumed_meta = false;
        const TrackMetadata *summary_meta = NULL;
        metadata = (!pending_switch && !player.command_pending) ? player_get_metadata() : NULL;
        if (current_path[0] != '\0') {
            const TrackMetadata *active_meta = metadata != NULL ? metadata :
                (!pending_switch && player.generation == lyrics_generation ? visuals : NULL);
            const char *separator = strrchr(current_path, '/');
            const char *filename = separator != NULL ? separator + 1 : current_path;
            const char *chosen_title;
            const char *chosen_artist;
            size_t bytes = separator != NULL ? (size_t)(separator - current_path) : 0U;
            summary_meta = active_meta;
            memcpy(scratch_path, current_path, bytes);
            scratch_path[bytes] = '\0';

            if (preserve_resumed_meta) {
                if (pending_switch || player.command_pending ||
                    player.state == PLAYER_STARTING || active_meta == NULL) {
                    holding_resumed_meta = true;
                } else {
                    preserve_resumed_meta = false;
                }
            }

            if (holding_resumed_meta) {
                set_track_title_text(filename);
                set_track_artist_text(persist_state.last_artist[0] != '\0' ?
                                      persist_state.last_artist : scratch_path);
            } else {
                chosen_title = filename;
                set_track_title_text(chosen_title);

                if (selected >= 0 && active_meta != NULL &&
                    (active_meta->artist[0] != '\0' || active_meta->album[0] != '\0')) {
                    if (active_meta->artist[0] != '\0' && active_meta->album[0] != '\0') {
                        (void)snprintf(artist_album_scratch, sizeof artist_album_scratch,
                                       "%s \xC2\xB7 %s", active_meta->artist, active_meta->album);
                        chosen_artist = artist_album_scratch;
                    } else if (active_meta->artist[0] != '\0') {
                        chosen_artist = active_meta->artist;
                    } else {
                        chosen_artist = active_meta->album;
                    }
                } else {
                    chosen_artist = scratch_path;
                }
                set_track_artist_text(chosen_artist);

                if (selected >= 0 && !alarm_playback_active) {
                    copy_utf8_clean(persist_state.last_title, sizeof persist_state.last_title,
                                    chosen_title);
                    copy_utf8_clean(persist_state.last_artist, sizeof persist_state.last_artist,
                                    chosen_artist);
                }
            }
        }
        if (selected >= 0 && !pending_switch && player.duration_ms != 0U && !alarm_playback_active) {
            persist_state.last_duration_ms = player.duration_ms;
        }
        if (!pending_switch && !player.command_pending && selected >= 0 && !alarm_playback_active) {
            if (metadata != NULL && !holding_resumed_meta &&
                persisted_meta_generation != player.generation) {
                persisted_meta_generation = player.generation;
                persist_dirty_bkp = true;
                persist_dirty_flash = true;
                pending_track_qspi_flush = false;
            } else if (pending_track_qspi_flush &&
                       (int32_t)(lv_tick_get() - track_qspi_deadline) >= 0) {
                pending_track_qspi_flush = false;
                persist_dirty_bkp = true;
                persist_dirty_flash = true;
            }
        }
        if (player.state == PLAYER_PLAYING && !pending_switch &&
            player.sample_rate != 0U && selected >= 0 && !alarm_playback_active &&
            (uint32_t)(lv_tick_get() - last_checkpoint_tick) >= LIVE_CHECKPOINT_MS) {
            persist_state.last_position_ms =
                (uint32_t)((player.consumed_frames * 1000ULL) / player.sample_rate);
            if (player.duration_ms != 0U) {
                persist_state.last_duration_ms = player.duration_ms;
            }
            persist_dirty_bkp = true;
            last_checkpoint_tick = lv_tick_get();
        }
        if (selected >= 0 && metadata != NULL) {
            if (player.generation != lyrics_generation) {
                visuals = metadata;
                lyrics_generation = player.generation;
                lyric_offset_ms = 0;
                current_lyric_line = -1;
                refresh_lyric_offset_label();
                diagnostics.image_error = 0;
                if (metadata->picture_result != METADATA_READY) {
                    cover_generation = player.generation;
                    transition_dynamic_palette(NULL);
                }
            }
            if (player.generation != cover_generation &&
                metadata->picture_result == METADATA_READY &&
                title_drawn_generation == player.generation &&
                player.state != PLAYER_STARTING &&
                (int32_t)(lv_tick_get() - cover_ready_at) >= 0) {
                should_decode_cover = true;
            }
        } else if (selected >= 0 && !pending_switch && !player.command_pending &&
                   player.state == PLAYER_ERROR && cover_pixels == NULL &&
                   cover_generation != player.generation) {
            cover_generation = player.generation;
            transition_dynamic_palette(NULL);
        }
        refresh_track_summary_snapshot(summary_meta);
    } else {
        refresh_track_summary_snapshot(NULL);
    }

    {
        PlayerUiNetSummary net_snap;
        bool net_changed;
        UiCritState crit = ui_crit_enter();
        net_changed = net_summary_dirty;
        net_summary_dirty = false;
        net_snap = net_summary;
        ui_crit_exit(crit);
        if (net_changed) {
            refresh_lan_badge(&net_snap);
            stats_force_refresh = true;
        }
    }

    step_palette_animation();
    refresh_live_status(&player, &library);
    if (active_screen == SCREEN_AMBIENT) {
        refresh_ambient_clock_views(&player);
    }
    refresh_alarm_banner(&player, alarm_suppressed);
    update_boot_overlay(&library);

    if (!boot_active && cover_pixels == NULL && player.state == PLAYER_PLAYING && !pending_switch &&
        display_backlight_enabled() &&
        ((active_screen == SCREEN_NOW && active_curtain == CURTAIN_NONE) ||
         (active_screen == SCREEN_AMBIENT && !ambient_mode_is_standby(&player)))) {
        uint32_t now_tick = lv_tick_get();
        uint32_t dt = now_tick - last_vinyl_tick;
        if (dt >= NOW_VINYL_STEP_MS) {
            uint32_t step_ms = dt > 100U ? 100U : dt;
            uint32_t delta = (step_ms * NOW_VINYL_DEG10_PER_SEC) / 1000U;
            if (delta == 0U) {
                delta = 1U;
            }
            last_vinyl_tick = now_tick;
            last_vinyl_angle = (last_vinyl_angle + delta) % 3600U;
            if (active_screen == SCREEN_AMBIENT) {
                if (ambient_cover != NULL) {
                    lv_image_set_rotation(ambient_cover, (int32_t)last_vinyl_angle);
                }
            } else {
                lv_image_set_rotation(cover, (int32_t)last_vinyl_angle);
            }
        }
    }

    if (active_screen == SCREEN_USB) {
        if (usb_exit_requested && !player.usb_msc.active && library.status != LIBRARY_SCANNING) {
            usb_exit_requested = false;
            show_screen(SCREEN_LIBRARY);
        } else {
            refresh_usb_view(&player);
        }
    }
    if (active_screen == SCREEN_STATS) {
        uint32_t now_ms = lv_tick_get();
        if (stats_force_refresh || (uint32_t)(now_ms - last_stats_refresh_ms) >= STATS_REFRESH_MS) {
            stats_force_refresh = false;
            last_stats_refresh_ms = now_ms;
            refresh_stats_view(&player);
        }
    }
    {
        uint32_t now_ms = lv_tick_get();
        bool backlight_on = display_backlight_enabled();
        if (backlight_on && !prev_backlight_enabled) {
            last_activity_ms = now_ms;
            swallow_wake_touch = false;
            if (screen_layer0_alpha < SCREEN_ALPHA_FULL) {
                screen_fade_state = SCREEN_FADE_WAKING;
                screen_fade_start_ms = now_ms;
                screen_fade_from_alpha = screen_layer0_alpha;
            }
        }
        prev_backlight_enabled = backlight_on;

        if (boot_active || player.usb_msc.active) {
            last_activity_ms = now_ms;
            cancel_screen_dim();
        } else if (persist_state.screen_timeout_mode == (uint8_t)PERSIST_SCREEN_TIMEOUT_AMBIENT) {
            if (backlight_on &&
                screen_fade_state != SCREEN_FADE_DIMMING &&
                (player.state == PLAYER_PLAYING || clock_summary.valid) &&
                active_screen != SCREEN_AMBIENT &&
                (uint32_t)(now_ms - last_activity_ms) >= AMBIENT_TIMEOUT_MS) {
                show_screen(SCREEN_AMBIENT);
                last_activity_ms = now_ms;
            }
        } else {
            uint32_t timeout_ms = screen_timeout_ms(persist_state.screen_timeout_mode);
            if (timeout_ms != 0U && backlight_on &&
                screen_fade_state != SCREEN_FADE_DIMMING &&
                (uint32_t)(now_ms - last_activity_ms) >= timeout_ms) {
                start_screen_dim(now_ms);
            }
        }
        step_screen_fade(now_ms);
        step_toast(now_ms);
        step_ambient_controls(now_ms);
    }

    if (!net_active && !preloaded_resume && !pending_switch &&
        !player.command_pending && selected >= 0) {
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

    memset(&diagnostics, 0, sizeof diagnostics);
    memset(&cjk_font, 0, sizeof cjk_font);
    memset(&cover_descriptor, 0, sizeof cover_descriptor);
    memset(&ambient_vinyl_descriptor, 0, sizeof ambient_vinyl_descriptor);
    cover_pixels = NULL;
    cover_thumb_pixels = NULL;
    now_backdrop_buf = NULL;
    ambient_vinyl_buf = NULL;
    ambient_cover_thumb = NULL;
    ambient_backdrop_buf = NULL;
    memset(&cover_thumb_descriptor, 0, sizeof cover_thumb_descriptor);
    memset(&now_backdrop_descriptor, 0, sizeof now_backdrop_descriptor);
    memset(&ambient_cover_thumb_descriptor, 0, sizeof ambient_cover_thumb_descriptor);
    memset(&ambient_backdrop_full_descriptor, 0, sizeof ambient_backdrop_full_descriptor);
    ambient_backdrop_valid = false;
    ambient_controls_visible = false;
    ambient_controls_hiding = false;
    ambient_controls_expire_ms = 0U;
    notice[0] = '\0';
    notice_until = 0U;
    memset(list_slots, 0, sizeof list_slots);
    ui_list_window_init(&list_win);
    view_sub_count = 0U;
    view_track_count = 0U;
    memset(view_first_chars, 0, sizeof view_first_chars);
    view_az_sorted = false;
    view_can_go_up = false;
    view_library_scanning = false;
    list_scroll_sync_guard = false;
    pending_long_press_fav_hash = 0ULL;
    last_library_generation = UINT32_MAX;
    last_library_status = LIBRARY_IDLE;
    last_library_count = UINT32_MAX;
    selected = -1;
    lyrics_generation = UINT32_MAX;
    cover_generation = UINT32_MAX;
    title_drawn_generation = UINT32_MAX;
    pending_from_generation = 0U;
    cover_ready_at = 0U;
    pending_switch = false;
    decoding_cover = false;
    cancel_cover_decode = false;
    active_curtain = CURTAIN_NONE;
    last_applied_curtain = CURTAIN_NONE;
    seek_in_flight = false;
    seek_snap_until_ms = 0U;
    eq_curve_dirty = false;
    reset_gesture_state();
    toast_pill = NULL;
    toast_label = NULL;
    toast_active = false;
    toast_hiding = false;
    toast_hud_active = false;
    toast_expire_ms = 0U;
    active_tab = BROWSER_TAB_ALL;
    opened_format = AUDIO_FORMAT_UNKNOWN;
    memset(view_formats, 0, sizeof view_formats);
    memset(view_format_counts, 0, sizeof view_format_counts);
    view_format_count = 0U;
    memset(view_playlists, 0, sizeof view_playlists);
    memset(view_playlist_counts, 0, sizeof view_playlist_counts);
    copy_utf8_clean(current_folder, sizeof current_folder, "0:");
    opened_playlist = -1;
    opened_playlist_name[0] = '\0';
    opened_playlist_hash = 0ULL;
    active_queue_count = 0U;
    active_queue_pos = -1;
    removed_queue_slot = 0U;
    active_queue_kind = PERSIST_QUEUE_ALL;
    active_queue_filter = UI_FORMAT_FILTER_ALL;
    active_queue_hash = 0ULL;
    active_queue_revision = 0U;
    memset(ui_action_queue, 0, sizeof ui_action_queue);
    ui_action_head = 0U;
    ui_action_tail = 0U;
    ui_action_count = 0U;
    ui_actions_enabled = false;
    memset(&browse_state_snapshot, 0, sizeof browse_state_snapshot);
    memset(&ota_requested, 0, sizeof ota_requested);
    ota_ui_active = false;
    ota_ui_quiesced = false;
    ota_return_screen = SCREEN_LIBRARY;
    memset(&ota_drawn, 0, sizeof ota_drawn);
    ota_drawn_valid = false;
    memset(&net_summary, 0, sizeof net_summary);
    net_summary_dirty = false;
    memset(&net_audio_summary_req, 0, sizeof net_audio_summary_req);
    net_audio_summary_dirty = false;
    memset(&net_audio_summary, 0, sizeof net_audio_summary);
    net_audio_ui_active = false;
    net_audio_ui_is_stream = false;
    memset(&clock_summary_req, 0, sizeof clock_summary_req);
    clock_summary_dirty = false;
    memset(&clock_summary, 0, sizeof clock_summary);
    memset(&alarm_snapshot, 0, sizeof alarm_snapshot);
    memset(&pending_alarm_cfg, 0, sizeof pending_alarm_cfg);
    pending_alarm_cfg_valid = false;
    pending_time_set_tz = false;
    pending_time_tz_offset_min = 0;
    pending_time_set_ntp = false;
    pending_time_ntp_server_ip = 0U;
    pending_remote_transport_stop = false;
    pending_remote_transport_other = false;
    pending_remote_volume = false;
    alarm_track_index = -1;
    alarm_playback_active = false;
    memset(&alarm_resume_snapshot, 0, sizeof alarm_resume_snapshot);
    alarm_pending_pause = false;
    alarm_pending_stop = false;
    alarm_pending_restore_vol = false;
    alarm_pending_restore_vol_val = 0U;
    alarm_pending_restore_mute = false;
    alarm_pending_restore_mute_val = false;
    alarm_banner_track_buf[0] = '\0';
    drawn_ambient_standby_valid = false;
    drawn_ambient_standby_active = false;
    drawn_standby_hm = UINT16_MAX;
    drawn_standby_date_key = UINT32_MAX;
    drawn_standby_alarm_key = UINT32_MAX;
    drawn_corner_key = UINT32_MAX;
    drawn_standby_accent_hex = UINT32_MAX;
    drawn_alarm_banner_visible = false;
    drawn_alarm_banner_key = UINT32_MAX;
    memset(&track_summary_snapshot, 0, sizeof track_summary_snapshot);
    memset(fav_hashes_snapshot, 0, sizeof fav_hashes_snapshot);
    fav_count_snapshot = 0U;
    boot_vinyl_pixels = NULL;
    boot_vinyl = NULL;
    ota_view = NULL;
    ota_card = NULL;
    ota_title_label = NULL;
    ota_status_label = NULL;
    ota_bar = NULL;
    ota_bytes_label = NULL;
    ota_hint_label = NULL;
    lib_lan_dot = NULL;
    lib_lan_label = NULL;
    boot_restored = false;
    volume_restore_pending = false;
    eq_restore_pending = false;
    route_restore_pending = false;
    balance_restore_pending = false;
    eq_band_restore_mask = 0U;
    drawn_muted_state = -1;
    drawn_eq_preset = UINT8_MAX;
    drawn_output_route = UINT8_MAX;
    memset(drawn_custom_eq, 0, sizeof drawn_custom_eq);
    drawn_stereo_balance = INT8_MAX;
    drawn_custom_eq_valid = false;
    audio_eq_curve_view = false;
    eq_curve_active_band = -1;
    memset(drawn_eq_curve_bands, 0, sizeof drawn_eq_curve_bands);
    drawn_eq_curve_active_band = -2;
    drawn_eq_curve_valid = false;
    drawn_vol_arc_val = -1;
    drawn_vol_arc_muted = -1;
    drawn_cover_arc_val = -1;
    sleep_timer_init(&sleep_timer);
    sleep_timer_caption[0] = '\0';
    lyric_offset_ms = 0;
    current_lyric_line = -1;
    vis_mode = VIS_MODE_BARS;
    memset(vis_bar_level, 0, sizeof vis_bar_level);
    memset(vis_peak_level, 0, sizeof vis_peak_level);
    memset(vis_peak_hold, 0, sizeof vis_peak_hold);
    vis_vu_left = 0U;
    vis_vu_right = 0U;
    vis_vu_bal_left = 0U;
    vis_vu_bal_right = 0U;
    memset(vis_drawn_bar_px, 0xFF, sizeof vis_drawn_bar_px);
    memset(vis_drawn_peak_px, 0xFF, sizeof vis_drawn_peak_px);
    memset(vis_drawn_peak_hot, 0xFF, sizeof vis_drawn_peak_hot);
    vis_drawn_vu_l = -1;
    vis_drawn_vu_r = -1;
    vis_drawn_vu_bal_l = -1;
    vis_drawn_vu_bal_r = -1;
    memset(vis_drawn_wave, 0, sizeof vis_drawn_wave);
    vis_wave_drawn_valid = false;
    drawn_status_dot_hex = UINT32_MAX;
    drawn_status_txt_hex = UINT32_MAX;
    drawn_vol_muted_color = -1;
    drawn_play_is_pause = -1;
    drawn_usb_banner_color = UINT32_MAX;
    drawn_usb_border_color = UINT32_MAX;
    memset(drawn_stack_tier, 0, sizeof drawn_stack_tier);
    palette_anim_active = false;
    palette_anim_start_ms = 0U;
    preloaded_resume = false;
    preserve_resumed_meta = false;
    persisted_meta_generation = UINT32_MAX;
    pending_track_qspi_flush = false;
    track_qspi_deadline = 0U;
    resume_position_ms = 0U;
    resume_duration_ms = 0U;
    persist_dirty_bkp = false;
    persist_dirty_flash = false;
    last_checkpoint_tick = 0U;
    current_track_hash = 0ULL;
    shuffle_count = 0U;
    shuffle_pos = 0U;
    shuffle_queue_revision = UINT32_MAX;
    advanced_generation = UINT32_MAX;
    synced_generation = 0U;
    pending_ui_start = false;
    visuals = NULL;
    current_path[0] = '\0';
    active_screen = SCREEN_LIBRARY;
    last_activity_ms = 0U;
    swallow_wake_touch = false;
    prev_backlight_enabled = true;
    screen_fade_state = SCREEN_FADE_IDLE;
    screen_fade_start_ms = 0U;
    screen_fade_from_alpha = SCREEN_ALPHA_FULL;
    screen_layer0_alpha = SCREEN_ALPHA_FULL;
    frame_ms_sum = 0ULL;
    frame_ms_samples = 0U;
    btn_raw_prev = false;
    btn_debounced = false;
    btn_edge_ms = 0U;
    btn_press_start_ms = 0U;
    btn_first_release_ms = 0U;
    btn_long_handled = false;
    btn_pending_single = false;
    btn_second_in_window = false;
    last_stats_refresh_ms = 0U;
    stats_force_refresh = true;
    usb_exit_requested = false;
    last_vinyl_angle = 0U;
    last_vinyl_tick = 0U;
    ui_artwork_default_palette(&active_palette);
    palette_from = active_palette;
    palette_target = active_palette;
    header_bar = NULL;
    touch_indev = NULL;
    lib_dock = NULL;
    now_backdrop_img = NULL;
    cover_progress_arc = NULL;
    hero_card = NULL;
    hero_rim = NULL;
    cover_glow = NULL;
    hero_codec_badge = NULL;
    deck_card = NULL;
    deck_rim = NULL;
    status_dot = NULL;
    lyric_highlight = NULL;
    lyric_rail = NULL;
    now_view = NULL;
    library_view = NULL;
    stats_view = NULL;
    stats_gfx_label = NULL;
    usb_view = NULL;
    ambient_view = NULL;
    ambient_backdrop_img = NULL;
    ambient_cover_glow = NULL;
    ambient_progress_arc = NULL;
    ambient_cover = NULL;
    ambient_title = NULL;
    ambient_artist = NULL;
    ambient_codec_pill = NULL;
    ambient_time_label = NULL;
    ambient_lyric_curr = NULL;
    ambient_lyric_next = NULL;
    ambient_progress_bar = NULL;
    ambient_controls = NULL;
    ambient_prev_btn = NULL;
    ambient_play_btn = NULL;
    ambient_next_btn = NULL;
    ambient_exit_btn = NULL;
    ambient_clock_corner = NULL;
    ambient_standby_group = NULL;
    memset(ambient_standby_segs, 0, sizeof ambient_standby_segs);
    ambient_standby_colons[0] = NULL;
    ambient_standby_colons[1] = NULL;
    ambient_standby_date = NULL;
    ambient_standby_alarm = NULL;
    ambient_standby_lan = NULL;
    ambient_standby_hint = NULL;
    alarm_banner = NULL;
    alarm_banner_title = NULL;
    alarm_banner_track = NULL;
    alarm_snooze_btn = NULL;
    alarm_dismiss_btn = NULL;
    track_list = NULL;
    list_spacer = NULL;
    az_rail = NULL;
    filter_button = NULL;
    lyric_preview = NULL;
    seek_slider = NULL;
    volume_slider = NULL;
    play_button = NULL;
    mode_button = NULL;
    vis_curtain = NULL;
    vis_grid_hi = NULL;
    vis_grid_lo = NULL;
    vis_floor = NULL;
    vu_label_l = NULL;
    vu_label_r = NULL;
    vis_wave_line = NULL;
    vis_mode_badge = NULL;
    vu_arc_left = NULL;
    vu_arc_right = NULL;
    vu_needle_left = NULL;
    vu_needle_right = NULL;
    vu_pivot_left = NULL;
    vu_pivot_right = NULL;
    vu_title_left = NULL;
    vu_title_right = NULL;
    memset(vu_scale_labels, 0, sizeof vu_scale_labels);
    audio_curtain = NULL;
    lyrics_curtain = NULL;
    lyric_offset_label = NULL;
    codec_info_label = NULL;
    eq_view_button = NULL;
    vol_arc = NULL;
    bal_arc = NULL;
    eq_curve_panel = NULL;
    eq_zero_line = NULL;
    eq_curve_line = NULL;
    memset(eq_curve_nodes, 0, sizeof eq_curve_nodes);
    vu_bar_left = NULL;
    vu_bar_right = NULL;
    vis_button = NULL;
    audio_button = NULL;
    lyrics_toggle = NULL;
    tab_all = NULL;
    tab_formats = NULL;
    tab_folders = NULL;
    tab_playlists = NULL;
    tab_favs = NULL;
    navigation = NULL;
    memset(vis_bars, 0, sizeof vis_bars);
    memset(vis_peaks, 0, sizeof vis_peaks);
    memset(eq_buttons, 0, sizeof eq_buttons);
    memset(route_buttons, 0, sizeof route_buttons);
    memset(eq_band_buttons, 0, sizeof eq_band_buttons);
    memset(eq_band_meters, 0, sizeof eq_band_meters);

    has_persisted_state = persist_load(&persist_state);
    {
        AlarmConfig init_alarm;
        init_alarm.enabled = (persist_state.alarm_enabled != 0U);
        init_alarm.hour = persist_state.alarm_hour;
        init_alarm.minute = persist_state.alarm_minute;
        init_alarm.repeat = persist_state.alarm_repeat;
        init_alarm.source = persist_state.alarm_source;
        init_alarm.volume = persist_state.alarm_volume;
        init_alarm.track_index = persist_state.alarm_track_index;
        alarm_clock_init(&alarm_clock, &init_alarm);
        refresh_alarm_snapshot();
    }
    refresh_fav_snapshot();
    play_mode = (PlayMode)persist_state.play_mode;
    refresh_track_summary_snapshot(NULL);
    set_backlight_enabled(true);
    (void)display_set_alpha(SCREEN_ALPHA_FULL);
    display_hud_hide();

    lv_init();
    display_dma2d_register_draw_unit();
    lv_log_register_print_cb(library_log);
    display = lv_display_create(DISPLAY_WIDTH, DISPLAY_HEIGHT);
    lv_display_set_color_format(display, LV_COLOR_FORMAT_RGB565);
#if DISPLAY_RENDER_MODE_DIRECT
    {
        uint16_t *fb0 = display_framebuffer(0U);
        uint16_t *fb1 = display_framebuffer(1U);
        if (fb0 == NULL || fb1 == NULL) {
            diagnostics.fault = 1;
            lv_deinit();
            return false;
        }
        lv_display_set_buffers(display, fb0, fb1, DISPLAY_FB_BYTES, LV_DISPLAY_RENDER_MODE_DIRECT);
    }
#else
    lv_display_set_buffers(display, draw_pixels, NULL, sizeof draw_pixels, LV_DISPLAY_RENDER_MODE_PARTIAL);
#endif
    lv_display_set_flush_cb(display, flush);
    input = lv_indev_create();
    touch_indev = input;
    lv_indev_set_type(input, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(input, touch_read);
    diagnostics.font_result = (uint32_t)font_pack_open(font_data, font_bytes, &font_pack);
    memset(&dot_font_sm, 0, sizeof dot_font_sm);
    dot_font_sm.get_glyph_dsc = dot_glyph_descriptor;
    dot_font_sm.get_glyph_bitmap = dot_glyph_bitmap;
    dot_font_sm.line_height = lv_font_montserrat_12.line_height;
    dot_font_sm.base_line = lv_font_montserrat_12.base_line;

    memset(&dot_font_md, 0, sizeof dot_font_md);
    dot_font_md.get_glyph_dsc = dot_glyph_descriptor;
    dot_font_md.get_glyph_bitmap = dot_glyph_bitmap;
    dot_font_md.line_height = lv_font_montserrat_16.line_height;
    dot_font_md.base_line = lv_font_montserrat_16.base_line;

    latin_font_12 = lv_font_montserrat_12;
    latin_font_12.fallback = &dot_font_sm;
    latin_font_14 = lv_font_montserrat_14;
    latin_font_14.fallback = &dot_font_sm;
    latin_font_16 = lv_font_montserrat_16;
    latin_font_16.fallback = &dot_font_md;
    latin_font_20 = lv_font_montserrat_20;
    latin_font_20.fallback = &dot_font_md;
    latin_font_24 = lv_font_montserrat_24;
    latin_font_24.fallback = &dot_font_md;

    text_font = &latin_font_20;
    sub_text_font = &latin_font_16;
    list_text_font = &latin_font_16;
    if (diagnostics.font_result == FONT_PACK_OK) {
        cjk_font.get_glyph_dsc = glyph_descriptor;
        cjk_font.get_glyph_bitmap = glyph_bitmap;
        cjk_font.line_height = font_pack.line_height;
        cjk_font.base_line = font_pack.baseline;
        cjk_font.dsc = &font_pack;
        text_font = &cjk_font;
        sub_text_font = &cjk_font;
        list_text_font = &cjk_font;
        diagnostics.glyphs = font_pack.glyphs;
    }
    root = lv_screen_active();
    lv_obj_set_style_bg_color(root, lv_color_hex(UI_BG_BASE), 0);
    lv_obj_set_style_text_font(root, &lv_font_montserrat_14, 0);

    header_bar = lv_obj_create(root);
    lv_obj_set_pos(header_bar, 0, 0);
    lv_obj_set_size(header_bar, DISPLAY_WIDTH, 38);
    lv_obj_set_style_pad_all(header_bar, 0, 0);
    lv_obj_set_style_radius(header_bar, 0, 0);
    lv_obj_set_style_bg_color(header_bar, lv_color_hex(UI_HEADER_TOP), 0);
    lv_obj_set_style_bg_grad_color(header_bar, lv_color_hex(UI_HEADER_BOT), 0);
    lv_obj_set_style_bg_grad_dir(header_bar, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(header_bar, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(header_bar, 1, 0);
    lv_obj_set_style_border_side(header_bar, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_color(header_bar, lv_color_hex(UI_HEADER_DIVIDER), 0);
    lv_obj_remove_flag(header_bar, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(header_bar, LV_OBJ_FLAG_SCROLLABLE);

    tab_all = button(root, 6, 5, 38, 28, "All", tab_event, NULL);
    tab_formats = button(root, 48, 5, 68, 28, "Formats", tab_event, NULL);
    tab_folders = button(root, 120, 5, 66, 28, "Folders", tab_event, NULL);
    tab_playlists = button(root, 190, 5, 50, 28, "Lists", tab_event, NULL);
    tab_favs = button(root, 244, 5, 48, 28, "Favs", tab_event, NULL);
    stats_button = button(root, 298, 5, 52, 28, "Stats", stats_open_event, NULL);
    usb_button = button(root, 354, 5, 46, 28, "USB", usb_enter_event, NULL);
    style_glass_button(tab_all, &lv_font_montserrat_12, 14);
    style_glass_button(tab_formats, &lv_font_montserrat_12, 14);
    style_glass_button(tab_folders, &lv_font_montserrat_12, 14);
    style_glass_button(tab_playlists, &lv_font_montserrat_12, 14);
    style_glass_button(tab_favs, &lv_font_montserrat_12, 14);
    style_glass_button(stats_button, &lv_font_montserrat_12, 14);
    style_glass_button(usb_button, &lv_font_montserrat_12, 14);
    lv_obj_set_style_pad_hor(tab_all, 2, 0);
    lv_obj_set_style_pad_hor(tab_formats, 2, 0);
    lv_obj_set_style_pad_hor(tab_folders, 2, 0);
    lv_obj_set_style_pad_hor(tab_playlists, 2, 0);
    lv_obj_set_style_pad_hor(tab_favs, 2, 0);
    lv_obj_set_style_pad_hor(stats_button, 2, 0);
    lv_obj_set_style_pad_hor(usb_button, 2, 0);

    screen_title = label(root, 10, 10, 118, 20, "Now playing", &lv_font_montserrat_16);
    lv_obj_set_style_text_color(screen_title, lv_color_hex(UI_TEXT_PRIMARY), 0);
    fav_button = button(root, 132, 5, 56, 28, "Fav", header_fav_event, NULL);
    vis_button = button(root, 192, 5, 48, 28, "Vis", vis_toggle_event, NULL);
    audio_button = button(root, 244, 5, 60, 28, "Audio", audio_toggle_event, NULL);
    lyrics_toggle = button(root, 308, 5, 68, 28, "Lyrics", lyrics_toggle_event, NULL);
    navigation = button(root, 408, 5, 64, 28, "Now", navigation_event, NULL);
    style_glass_button(fav_button, &lv_font_montserrat_12, 14);
    style_glass_button(vis_button, &lv_font_montserrat_12, 14);
    style_glass_button(audio_button, &lv_font_montserrat_12, 14);
    style_glass_button(lyrics_toggle, &lv_font_montserrat_12, 14);
    style_glass_button(navigation, &lv_font_montserrat_14, 14);

    stats_sleep_button = button(root, 204, 5, 96, 28,
                                screen_timeout_caption(persist_state.screen_timeout_mode),
                                stats_sleep_event, NULL);
    stats_off_button = button(root, 306, 5, 72, 28, "Off", stats_off_event, NULL);
    stats_back_button = button(root, 384, 5, 88, 28, "Back", stats_back_event, NULL);
    usb_exit_hdr_button = button(root, 366, 5, 106, 28, "Exit USB", usb_exit_event, NULL);
    style_glass_button(stats_sleep_button, &lv_font_montserrat_12, 14);
    style_glass_button(stats_off_button, &lv_font_montserrat_12, 14);
    style_glass_button(stats_back_button, &lv_font_montserrat_14, 14);
    style_glass_button(usb_exit_hdr_button, &lv_font_montserrat_14, 14);
    lv_obj_set_style_pad_hor(stats_sleep_button, 2, 0);
    lv_obj_set_style_pad_hor(stats_off_button, 2, 0);
    lv_obj_set_style_pad_hor(usb_exit_hdr_button, 2, 0);

    library_view = lv_obj_create(root);
    now_view = lv_obj_create(root);
    stats_view = lv_obj_create(root);
    usb_view = lv_obj_create(root);
    lv_obj_set_pos(library_view, 0, 38);
    lv_obj_set_pos(now_view, 0, 38);
    lv_obj_set_pos(stats_view, 0, 38);
    lv_obj_set_pos(usb_view, 0, 38);
    lv_obj_set_size(library_view, DISPLAY_WIDTH, 234);
    lv_obj_set_size(now_view, DISPLAY_WIDTH, 234);
    lv_obj_set_size(stats_view, DISPLAY_WIDTH, 234);
    lv_obj_set_size(usb_view, DISPLAY_WIDTH, 234);
    lv_obj_set_style_pad_all(library_view, 0, 0);
    lv_obj_set_style_pad_all(now_view, 0, 0);
    lv_obj_set_style_pad_all(stats_view, 0, 0);
    lv_obj_set_style_pad_all(usb_view, 0, 0);
    lv_obj_set_style_border_width(library_view, 0, 0);
    lv_obj_set_style_border_width(now_view, 0, 0);
    lv_obj_set_style_border_width(stats_view, 0, 0);
    lv_obj_set_style_border_width(usb_view, 0, 0);
    lv_obj_set_style_radius(library_view, 0, 0);
    lv_obj_set_style_radius(now_view, 0, 0);
    lv_obj_set_style_radius(stats_view, 0, 0);
    lv_obj_set_style_radius(usb_view, 0, 0);
    /* Solid screen fills let LVGL 9's DMA2D_R2M draw unit clear 480x234 in hardware. */
    lv_obj_set_style_bg_color(library_view, lv_color_hex(UI_BG_DEEP), 0);
    lv_obj_set_style_bg_grad_dir(library_view, LV_GRAD_DIR_NONE, 0);
    lv_obj_set_style_bg_color(now_view, lv_color_hex(UI_BG_DEEP), 0);
    lv_obj_set_style_bg_grad_dir(now_view, LV_GRAD_DIR_NONE, 0);
    lv_obj_set_style_bg_color(stats_view, lv_color_hex(UI_BG_DEEP), 0);
    lv_obj_set_style_bg_grad_dir(stats_view, LV_GRAD_DIR_NONE, 0);
    lv_obj_set_style_bg_color(usb_view, lv_color_hex(UI_BG_DEEP), 0);
    lv_obj_set_style_bg_grad_dir(usb_view, LV_GRAD_DIR_NONE, 0);
    lv_obj_remove_flag(library_view, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(now_view, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(stats_view, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(usb_view, LV_OBJ_FLAG_SCROLLABLE);

    {
        static const char *const stack_titles[STATS_STACK_ROWS] = {
            "audio", "reader", "status", "ui", "idle", "msp"
        };
        uint32_t i;
        stats_audio_label = label(stats_view, 10, 6, 460, 26, "", &lv_font_montserrat_14);
        lv_obj_set_style_text_color(stats_audio_label, lv_color_hex(UI_EMERALD_LIGHT), 0);
        lv_obj_set_style_bg_color(stats_audio_label, lv_color_hex(UI_CARD_TOP), 0);
        lv_obj_set_style_bg_opa(stats_audio_label, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(stats_audio_label, 1, 0);
        lv_obj_set_style_border_color(stats_audio_label, lv_color_hex(UI_BORDER_SUBTLE), 0);
        lv_obj_set_style_radius(stats_audio_label, 8, 0);
        lv_obj_set_style_pad_left(stats_audio_label, 10, 0);
        lv_obj_set_style_pad_top(stats_audio_label, 4, 0);
        lv_label_set_long_mode(stats_audio_label, LV_LABEL_LONG_CLIP);

        stats_bus_label = label(stats_view, 10, 36, 460, 26, "", &lv_font_montserrat_14);
        lv_obj_set_style_text_color(stats_bus_label, lv_color_hex(UI_TEXT_SECONDARY), 0);
        lv_obj_set_style_bg_color(stats_bus_label, lv_color_hex(UI_CARD_TOP), 0);
        lv_obj_set_style_bg_opa(stats_bus_label, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(stats_bus_label, 1, 0);
        lv_obj_set_style_border_color(stats_bus_label, lv_color_hex(UI_BORDER_SUBTLE), 0);
        lv_obj_set_style_radius(stats_bus_label, 8, 0);
        lv_obj_set_style_pad_left(stats_bus_label, 10, 0);
        lv_obj_set_style_pad_top(stats_bus_label, 4, 0);
        lv_label_set_long_mode(stats_bus_label, LV_LABEL_LONG_CLIP);

        stats_gfx_label = label(stats_view, 10, 66, 460, 24, "", &lv_font_montserrat_12);
        lv_obj_set_style_text_color(stats_gfx_label, lv_color_hex(UI_INDIGO_ACCENT), 0);
        lv_obj_set_style_bg_color(stats_gfx_label, lv_color_hex(UI_CARD_TOP), 0);
        lv_obj_set_style_bg_opa(stats_gfx_label, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(stats_gfx_label, 1, 0);
        lv_obj_set_style_border_color(stats_gfx_label, lv_color_hex(UI_BORDER_SUBTLE), 0);
        lv_obj_set_style_radius(stats_gfx_label, 8, 0);
        lv_obj_set_style_pad_left(stats_gfx_label, 10, 0);
        lv_obj_set_style_pad_top(stats_gfx_label, 4, 0);
        lv_label_set_long_mode(stats_gfx_label, LV_LABEL_LONG_CLIP);

        for (i = 0U; i < STATS_STACK_ROWS; ++i) {
            int32_t row_y = 94 + (int32_t)i * 22;
            stack_name_labels[i] = label(stats_view, 14, row_y, 66, 18,
                                         stack_titles[i], &lv_font_montserrat_14);
            lv_obj_set_style_text_color(stack_name_labels[i], lv_color_hex(UI_TEXT_PRIMARY), 0);
            lv_label_set_long_mode(stack_name_labels[i], LV_LABEL_LONG_CLIP);

            stack_bars[i] = lv_bar_create(stats_view);
            lv_obj_set_pos(stack_bars[i], 84, row_y + 4);
            lv_obj_set_size(stack_bars[i], 226, 10);
            lv_bar_set_range(stack_bars[i], 0, 100);
            lv_bar_set_value(stack_bars[i], 0, LV_ANIM_OFF);
            lv_obj_set_style_anim_duration(stack_bars[i], SLIDER_ANIM_MS, 0);
            lv_obj_set_style_radius(stack_bars[i], 5, LV_PART_MAIN);
            lv_obj_set_style_bg_color(stack_bars[i], lv_color_hex(UI_TRACK_GROOVE), LV_PART_MAIN);
            lv_obj_set_style_bg_opa(stack_bars[i], LV_OPA_COVER, LV_PART_MAIN);
            lv_obj_set_style_radius(stack_bars[i], 5, LV_PART_INDICATOR);
            lv_obj_set_style_bg_color(stack_bars[i], lv_color_hex(UI_EMERALD_DEEP), LV_PART_INDICATOR);
            lv_obj_set_style_bg_grad_color(stack_bars[i], lv_color_hex(UI_EMERALD_LIGHT), LV_PART_INDICATOR);
            lv_obj_set_style_bg_grad_dir(stack_bars[i], LV_GRAD_DIR_HOR, LV_PART_INDICATOR);

            stack_val_labels[i] = label(stats_view, 316, row_y, 150, 18, "--/--",
                                        &lv_font_montserrat_14);
            lv_obj_set_style_text_color(stack_val_labels[i], lv_color_hex(UI_TEXT_SECONDARY), 0);
            lv_obj_set_style_text_align(stack_val_labels[i], LV_TEXT_ALIGN_RIGHT, 0);
            lv_label_set_long_mode(stack_val_labels[i], LV_LABEL_LONG_CLIP);
        }
    }

    usb_state_label = label(usb_view, 20, 14, 440, 42,
                            LV_SYMBOL_USB "  Waiting for USB host on CN13...",
                            &lv_font_montserrat_20);
    lv_obj_set_style_text_color(usb_state_label, lv_color_hex(UI_TEXT_PRIMARY), 0);
    lv_obj_set_style_text_align(usb_state_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_bg_color(usb_state_label, lv_color_hex(UI_CARD_TOP), 0);
    lv_obj_set_style_bg_opa(usb_state_label, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(usb_state_label, 1, 0);
    lv_obj_set_style_border_color(usb_state_label, lv_color_hex(UI_BORDER_SUBTLE), 0);
    lv_obj_set_style_radius(usb_state_label, 12, 0);
    lv_obj_set_style_pad_top(usb_state_label, 9, 0);
    lv_label_set_long_mode(usb_state_label, LV_LABEL_LONG_CLIP);

    usb_media_label = label(usb_view, 20, 64, 440, 30,
                            LV_SYMBOL_SD_CARD "  microSD: -- MiB", &lv_font_montserrat_14);
    lv_obj_set_style_text_color(usb_media_label, lv_color_hex(UI_TEXT_PRIMARY), 0);
    lv_obj_set_style_text_align(usb_media_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_bg_color(usb_media_label, lv_color_hex(UI_CARD_BOT), 0);
    lv_obj_set_style_bg_opa(usb_media_label, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(usb_media_label, 1, 0);
    lv_obj_set_style_border_color(usb_media_label, lv_color_hex(UI_BTN_BORDER), 0);
    lv_obj_set_style_radius(usb_media_label, 9, 0);
    lv_obj_set_style_pad_top(usb_media_label, 6, 0);
    lv_label_set_long_mode(usb_media_label, LV_LABEL_LONG_CLIP);

    usb_io_label = label(usb_view, 20, 100, 440, 30,
                         "Read: 0 KB | Write: 0 KB | Err: 0", &lv_font_montserrat_14);
    lv_obj_set_style_text_color(usb_io_label, lv_color_hex(UI_TEXT_SECONDARY), 0);
    lv_obj_set_style_text_align(usb_io_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_bg_color(usb_io_label, lv_color_hex(UI_CARD_BOT), 0);
    lv_obj_set_style_bg_opa(usb_io_label, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(usb_io_label, 1, 0);
    lv_obj_set_style_border_color(usb_io_label, lv_color_hex(UI_BTN_BORDER), 0);
    lv_obj_set_style_radius(usb_io_label, 9, 0);
    lv_obj_set_style_pad_top(usb_io_label, 6, 0);
    lv_label_set_long_mode(usb_io_label, LV_LABEL_LONG_CLIP);

    usb_hint_label = label(usb_view, 20, 138, 440, 22,
                           "Eject drive on PC before tapping Exit USB", &lv_font_montserrat_14);
    lv_obj_set_style_text_color(usb_hint_label, lv_color_hex(UI_TEXT_MUTED), 0);
    lv_obj_set_style_text_align(usb_hint_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(usb_hint_label, LV_LABEL_LONG_CLIP);

    usb_exit_body_button = button(usb_view, 120, 172, 240, 42,
                                  "Exit USB & Rescan", usb_exit_event, NULL);
    style_glass_button(usb_exit_body_button, &lv_font_montserrat_16, 21);
    set_button_accent(usb_exit_body_button, true);

    library_status = label(library_view, 12, 3, 304, 18, "", &lv_font_montserrat_12);
    lv_obj_set_style_text_color(library_status, lv_color_hex(UI_TEXT_SECONDARY), 0);
    lv_label_set_long_mode(library_status, LV_LABEL_LONG_CLIP);

    lib_lan_label = label(library_view, 320, 3, 138, 18, "LAN off", &lv_font_montserrat_12);
    lv_obj_set_style_text_color(lib_lan_label, lv_color_hex(UI_TEXT_MUTED), 0);
    lv_obj_set_style_text_align(lib_lan_label, LV_TEXT_ALIGN_RIGHT, 0);
    lv_label_set_long_mode(lib_lan_label, LV_LABEL_LONG_CLIP);
    lv_obj_remove_flag(lib_lan_label, LV_OBJ_FLAG_CLICKABLE);

    lib_lan_dot = lv_obj_create(library_view);
    lv_obj_set_pos(lib_lan_dot, 462, 8);
    lv_obj_set_size(lib_lan_dot, 8, 8);
    lv_obj_set_style_pad_all(lib_lan_dot, 0, 0);
    lv_obj_set_style_border_width(lib_lan_dot, 0, 0);
    lv_obj_set_style_radius(lib_lan_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(lib_lan_dot, lv_color_hex(UI_TEXT_MUTED), 0);
    lv_obj_set_style_bg_opa(lib_lan_dot, LV_OPA_COVER, 0);
    lv_obj_remove_flag(lib_lan_dot, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(lib_lan_dot, LV_OBJ_FLAG_SCROLLABLE);
    refresh_lan_badge(&net_summary);

    track_list = lv_obj_create(library_view);
    lv_obj_set_pos(track_list, 8, 23);
    lv_obj_set_size(track_list, 438, 168);
    lv_obj_set_style_pad_hor(track_list, 4, 0);
    lv_obj_set_style_pad_ver(track_list, 3, 0);
    lv_obj_set_style_radius(track_list, 12, 0);
    lv_obj_set_style_bg_color(track_list, lv_color_hex(UI_CARD_BOT), 0);
    lv_obj_set_style_bg_opa(track_list, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(track_list, 1, 0);
    lv_obj_set_style_border_color(track_list, lv_color_hex(UI_BORDER_SUBTLE), 0);
    lv_obj_set_style_width(track_list, 4, LV_PART_SCROLLBAR);
    lv_obj_set_style_radius(track_list, 2, LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(track_list, 160, LV_PART_SCROLLBAR);
    lv_obj_set_scroll_dir(track_list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(track_list, LV_SCROLLBAR_MODE_ACTIVE);
    lv_obj_add_flag(track_list, LV_OBJ_FLAG_SCROLL_MOMENTUM);
    lv_obj_add_event_cb(track_list, track_list_scroll_event, LV_EVENT_SCROLL, NULL);

    list_spacer = lv_obj_create(track_list);
    lv_obj_set_pos(list_spacer, 0, 0);
    lv_obj_set_size(list_spacer, 428, (int32_t)UI_LIST_VIEWPORT_H);
    lv_obj_set_style_pad_all(list_spacer, 0, 0);
    lv_obj_set_style_border_width(list_spacer, 0, 0);
    lv_obj_set_style_radius(list_spacer, 0, 0);
    lv_obj_set_style_bg_opa(list_spacer, LV_OPA_TRANSP, 0);
    lv_obj_remove_flag(list_spacer, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(list_spacer, LV_OBJ_FLAG_SCROLLABLE);

    {
        uint32_t s;
        bool has_cjk = (diagnostics.font_result == FONT_PACK_OK);
        for (s = 0U; s < UI_LIST_POOL_SLOTS; ++s) {
            ListRowSlot *slot = &list_slots[s];
            slot->entry = button(track_list, 0, 0, 368, (int32_t)UI_LIST_ROW_HEIGHT, "",
                                 list_row_event, slot);
            lv_obj_set_style_radius(slot->entry, 10, 0);
            lv_obj_set_style_pad_all(slot->entry, 0, 0);

            slot->title_label = lv_obj_get_child(slot->entry, 0);
            lv_obj_set_size(slot->title_label, 294, LV_SIZE_CONTENT);
            lv_obj_set_style_text_font(slot->title_label, list_text_font, 0);
            lv_obj_set_style_text_color(slot->title_label, lv_color_hex(UI_TEXT_PRIMARY), 0);
            lv_obj_set_style_anim_duration(slot->title_label, lv_anim_speed(62), 0);
            lv_label_set_long_mode(slot->title_label, LV_LABEL_LONG_SCROLL_CIRCULAR);

            if (!has_cjk) {
                slot->sub_label = lv_label_create(slot->entry);
                lv_obj_set_pos(slot->sub_label, 14, 27);
                lv_obj_set_size(slot->sub_label, 294, 16);
                lv_obj_set_style_text_font(slot->sub_label, &lv_font_montserrat_12, 0);
                lv_obj_set_style_text_color(slot->sub_label, lv_color_hex(UI_TEXT_MUTED), 0);
                lv_label_set_long_mode(slot->sub_label, LV_LABEL_LONG_CLIP);
                lv_label_set_text(slot->sub_label, "");
            } else {
                slot->sub_label = NULL;
            }

            slot->badge = lv_label_create(slot->entry);
            lv_obj_set_pos(slot->badge, 314, 14);
            lv_obj_set_size(slot->badge, 46, 20);
            lv_obj_set_style_text_font(slot->badge, &lv_font_montserrat_12, 0);
            lv_obj_set_style_text_align(slot->badge, LV_TEXT_ALIGN_CENTER, 0);
            lv_obj_set_style_bg_opa(slot->badge, LV_OPA_COVER, 0);
            lv_obj_set_style_border_width(slot->badge, 1, 0);
            lv_obj_set_style_radius(slot->badge, 10, 0);
            lv_obj_set_style_pad_top(slot->badge, 2, 0);
            lv_label_set_text(slot->badge, "");

            slot->chevron = lv_label_create(slot->entry);
            lv_obj_set_style_text_font(slot->chevron, &lv_font_montserrat_14, 0);
            lv_obj_set_style_text_color(slot->chevron, lv_color_hex(UI_INDIGO_ACCENT), 0);
            lv_label_set_text(slot->chevron, LV_SYMBOL_RIGHT);
            lv_obj_align(slot->chevron, LV_ALIGN_RIGHT_MID, -12, 0);

            slot->rail = lv_obj_create(slot->entry);
            lv_obj_set_pos(slot->rail, 3, 9);
            lv_obj_set_size(slot->rail, 3, 30);
            lv_obj_set_style_radius(slot->rail, 2, 0);
            lv_obj_set_style_bg_opa(slot->rail, LV_OPA_COVER, 0);
            lv_obj_set_style_border_width(slot->rail, 0, 0);
            lv_obj_set_style_pad_all(slot->rail, 0, 0);
            lv_obj_remove_flag(slot->rail, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_remove_flag(slot->rail, LV_OBJ_FLAG_SCROLLABLE);

            slot->fav_btn = button(track_list, 374, 0, 48, (int32_t)UI_LIST_ROW_HEIGHT,
                                   "Fav", row_fav_event, slot);
            style_glass_button(slot->fav_btn, &lv_font_montserrat_12, 10);
            lv_obj_set_style_pad_hor(slot->fav_btn, 2, 0);

            hide_list_slot(slot);
        }
    }

    az_rail = lv_obj_create(library_view);
    lv_obj_set_pos(az_rail, 448, 23);
    lv_obj_set_size(az_rail, 24, 168);
    style_glass_panel(az_rail, UI_CARD_TOP, UI_CARD_BOT, UI_BORDER_SUBTLE, 10);
    lv_obj_add_flag(az_rail, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(az_rail, LV_OBJ_FLAG_SCROLL_CHAIN);
    lv_obj_add_event_cb(az_rail, az_rail_event, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(az_rail, az_rail_event, LV_EVENT_PRESSING, NULL);
    {
        lv_obj_t *rail_lbl = lv_label_create(az_rail);
        lv_obj_set_style_text_font(rail_lbl, &lv_font_montserrat_12, 0);
        lv_obj_set_style_text_color(rail_lbl, lv_color_hex(UI_TEXT_MUTED), 0);
        lv_obj_set_style_text_align(rail_lbl, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_line_space(rail_lbl, 6, 0);
        lv_label_set_text(rail_lbl, "#\nA\nE\nI\nM\nQ\nU\nZ");
        lv_obj_center(rail_lbl);
        lv_obj_remove_flag(rail_lbl, LV_OBJ_FLAG_CLICKABLE);
    }

    lib_dock = lv_obj_create(library_view);
    lv_obj_set_pos(lib_dock, 8, 195);
    lv_obj_set_size(lib_dock, 464, 34);
    style_glass_panel(lib_dock, UI_CARD_TOP, UI_CARD_BOT, UI_BORDER_SUBTLE, 10);
    lv_obj_remove_flag(lib_dock, LV_OBJ_FLAG_CLICKABLE);

    up_button = button(library_view, 14, 199, 58, 26, LV_SYMBOL_UP " Up", up_event, NULL);
    rescan = button(library_view, 76, 199, 82, 26, LV_SYMBOL_REFRESH " Rescan", rescan_event, NULL);
    filter_button = button(library_view, 162, 199, 88, 26, "Fmt: All", filter_event, NULL);
    page_text = label(library_view, 254, 204, 90, 18, "0 / 0", &lv_font_montserrat_12);
    lv_obj_set_style_text_color(page_text, lv_color_hex(UI_TEXT_SECONDARY), 0);
    lv_obj_set_style_text_align(page_text, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(page_text, LV_LABEL_LONG_CLIP);
    previous_page = button(library_view, 348, 199, 52, 26, LV_SYMBOL_LEFT, page_event, NULL);
    next_page = button(library_view, 404, 199, 58, 26, LV_SYMBOL_RIGHT, page_event, NULL);
    style_glass_button(up_button, &lv_font_montserrat_12, 13);
    style_glass_button(rescan, &lv_font_montserrat_12, 13);
    style_glass_button(filter_button, &lv_font_montserrat_12, 13);
    style_glass_button(previous_page, &lv_font_montserrat_12, 13);
    style_glass_button(next_page, &lv_font_montserrat_12, 13);
    lv_obj_set_style_pad_hor(up_button, 2, 0);
    lv_obj_set_style_pad_hor(rescan, 2, 0);
    lv_obj_set_style_pad_hor(filter_button, 2, 0);

    boot_splash_render_vinyl(default_cover_pixels.rgb, BOOT_SPLASH_COVER_SIZE, 0U, false);
    fill_vinyl_circular_alpha(default_cover_pixels.alpha, BOOT_SPLASH_COVER_SIZE);
    memset(&default_cover_descriptor, 0, sizeof default_cover_descriptor);
    default_cover_descriptor.header.magic = LV_IMAGE_HEADER_MAGIC;
    default_cover_descriptor.header.cf = LV_COLOR_FORMAT_RGB565A8;
    default_cover_descriptor.header.w = BOOT_SPLASH_COVER_SIZE;
    default_cover_descriptor.header.h = BOOT_SPLASH_COVER_SIZE;
    default_cover_descriptor.header.stride = BOOT_SPLASH_COVER_SIZE * sizeof(uint16_t);
    default_cover_descriptor.data_size = sizeof default_cover_pixels;
    default_cover_descriptor.data = (const uint8_t *)&default_cover_pixels;

    memset(&boot_vinyl_descriptor, 0, sizeof boot_vinyl_descriptor);
    boot_vinyl_pixels = (BootVinylBuf *)lv_malloc(sizeof(BootVinylBuf));
    if (boot_vinyl_pixels != NULL) {
        boot_splash_render_vinyl(boot_vinyl_pixels->rgb, BOOT_SPLASH_VINYL_SIZE, 0U, false);
        fill_vinyl_circular_alpha(boot_vinyl_pixels->alpha, BOOT_SPLASH_VINYL_SIZE);
        boot_vinyl_descriptor.header.magic = LV_IMAGE_HEADER_MAGIC;
        boot_vinyl_descriptor.header.cf = LV_COLOR_FORMAT_RGB565A8;
        boot_vinyl_descriptor.header.w = BOOT_SPLASH_VINYL_SIZE;
        boot_vinyl_descriptor.header.h = BOOT_SPLASH_VINYL_SIZE;
        boot_vinyl_descriptor.header.stride = BOOT_SPLASH_VINYL_SIZE * sizeof(uint16_t);
        boot_vinyl_descriptor.data_size = sizeof(BootVinylBuf);
        boot_vinyl_descriptor.data = (const uint8_t *)boot_vinyl_pixels;
    }

    memset(ambient_backdrop_pixels, 0, sizeof ambient_backdrop_pixels);
    memset(&ambient_backdrop_descriptor, 0, sizeof ambient_backdrop_descriptor);
    ambient_backdrop_descriptor.header.magic = LV_IMAGE_HEADER_MAGIC;
    ambient_backdrop_descriptor.header.cf = LV_COLOR_FORMAT_RGB565;
    ambient_backdrop_descriptor.header.w = UI_AMBIENT_BACKDROP_W;
    ambient_backdrop_descriptor.header.h = UI_AMBIENT_BACKDROP_H;
    ambient_backdrop_descriptor.header.stride = UI_AMBIENT_BACKDROP_W * sizeof(uint16_t);
    ambient_backdrop_descriptor.data_size = sizeof ambient_backdrop_pixels;
    ambient_backdrop_descriptor.data = (const uint8_t *)ambient_backdrop_pixels;

    now_backdrop_img = lv_image_create(now_view);
    lv_obj_set_pos(now_backdrop_img, 0, 0);
    lv_obj_set_size(now_backdrop_img, DISPLAY_WIDTH, 234);
    lv_image_set_src(now_backdrop_img, &ambient_backdrop_descriptor);
    lv_image_set_inner_align(now_backdrop_img, LV_IMAGE_ALIGN_TOP_LEFT);
    lv_image_set_pivot(now_backdrop_img, 0, 0);
    lv_image_set_scale_x(now_backdrop_img, (DISPLAY_WIDTH * LV_SCALE_NONE) / UI_AMBIENT_BACKDROP_W);
    lv_image_set_scale_y(now_backdrop_img, (234U * LV_SCALE_NONE) / UI_AMBIENT_BACKDROP_H);
    lv_image_set_antialias(now_backdrop_img, true);
    lv_obj_set_style_image_opa(now_backdrop_img, 140, 0);
    lv_obj_remove_flag(now_backdrop_img, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(now_backdrop_img, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(now_backdrop_img, LV_OBJ_FLAG_HIDDEN);

    hero_card = lv_obj_create(now_view);
    lv_obj_set_pos(hero_card, 8, 4);
    lv_obj_set_size(hero_card, 464, 110);
    style_glass_panel(hero_card, active_palette.surface_tint, UI_CARD_BOT,
                      active_palette.border_tint, 14);
    lv_obj_remove_flag(hero_card, LV_OBJ_FLAG_CLICKABLE);

    hero_rim = lv_obj_create(now_view);
    lv_obj_set_pos(hero_rim, 24, 5);
    lv_obj_set_size(hero_rim, 432, 1);
    lv_obj_set_style_pad_all(hero_rim, 0, 0);
    lv_obj_set_style_border_width(hero_rim, 0, 0);
    lv_obj_set_style_bg_color(hero_rim, lv_color_hex(active_palette.accent_glow), 0);
    lv_obj_set_style_bg_opa(hero_rim, 55, 0);
    lv_obj_remove_flag(hero_rim, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(hero_rim, LV_OBJ_FLAG_SCROLLABLE);

    cover_glow = lv_obj_create(now_view);
    lv_obj_set_pos(cover_glow, 16, 9);
    lv_obj_set_size(cover_glow, 100, 100);
    lv_obj_set_style_pad_all(cover_glow, 0, 0);
    lv_obj_set_style_radius(cover_glow, 12, 0);
    lv_obj_set_style_bg_color(cover_glow, lv_color_hex(0x101B27U), 0);
    lv_obj_set_style_bg_opa(cover_glow, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(cover_glow, 2, 0);
    lv_obj_set_style_border_color(cover_glow, lv_color_hex(active_palette.accent), 0);
    lv_obj_set_style_border_opa(cover_glow, 170, 0);
    lv_obj_set_style_shadow_width(cover_glow, 0, 0);
    lv_obj_remove_flag(cover_glow, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(cover_glow, LV_OBJ_FLAG_SCROLLABLE);

    cover_progress_arc = lv_arc_create(now_view);
    lv_obj_set_pos(cover_progress_arc, 14, 7);
    lv_obj_set_size(cover_progress_arc, 104, 104);
    lv_arc_set_range(cover_progress_arc, 0, 1000);
    lv_arc_set_rotation(cover_progress_arc, 270);
    lv_arc_set_bg_angles(cover_progress_arc, 0, 360);
    lv_arc_set_mode(cover_progress_arc, LV_ARC_MODE_NORMAL);
    lv_arc_set_value(cover_progress_arc, 0);
    lv_obj_remove_style(cover_progress_arc, NULL, LV_PART_KNOB);
    lv_obj_set_style_pad_all(cover_progress_arc, 0, LV_PART_MAIN);
    lv_obj_set_style_arc_width(cover_progress_arc, 2, LV_PART_MAIN);
    lv_obj_set_style_arc_color(cover_progress_arc, lv_color_hex(UI_TRACK_GROOVE), LV_PART_MAIN);
    lv_obj_set_style_arc_opa(cover_progress_arc, 120, LV_PART_MAIN);
    lv_obj_set_style_arc_width(cover_progress_arc, 2, LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(cover_progress_arc, true, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(cover_progress_arc, lv_color_hex(active_palette.accent), LV_PART_INDICATOR);
    lv_obj_remove_flag(cover_progress_arc, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(cover_progress_arc, LV_OBJ_FLAG_SCROLLABLE);

    cover = lv_image_create(now_view);
    lv_obj_set_pos(cover, 18, 11);
    lv_obj_add_flag(cover, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(cover, cover_ambient_event, LV_EVENT_CLICKED, NULL);
    bind_default_cover(false);
    {
        bool has_cjk = diagnostics.font_result == FONT_PACK_OK;
        track_title = label(now_view, 126, has_cjk ? 10 : 15, 336, has_cjk ? 32 : 28,
                            "Select a track", text_font);
        lv_obj_set_style_text_color(track_title, lv_color_hex(UI_TEXT_PRIMARY), 0);
        track_artist = label(now_view, 126, has_cjk ? 44 : 49, 336, has_cjk ? 30 : 24,
                             "", sub_text_font);
        lv_obj_set_style_text_color(track_artist, lv_color_hex(UI_TEXT_SECONDARY), 0);
        lyric_preview = label(now_view, 126, has_cjk ? 78 : 80, 336, has_cjk ? 30 : 24,
                              "", sub_text_font);
        lv_obj_set_style_text_color(lyric_preview, lv_color_hex(active_palette.accent_glow), 0);
        lv_obj_add_flag(lyric_preview, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(lyric_preview, lyrics_toggle_event, LV_EVENT_CLICKED, NULL);

        lyrics_curtain = lv_obj_create(now_view);
        lv_obj_set_pos(lyrics_curtain, 8, 4);
        lv_obj_set_size(lyrics_curtain, 464, 110);
        style_glass_panel(lyrics_curtain, UI_CARD_TOP, UI_CARD_BOT, active_palette.border_tint, 14);
        lv_obj_add_flag(lyrics_curtain, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(lyrics_curtain, lyrics_toggle_event, LV_EVENT_CLICKED, NULL);

        lyric_highlight = lv_obj_create(lyrics_curtain);
        lv_obj_set_pos(lyric_highlight, 10, 35);
        lv_obj_set_size(lyric_highlight, 372, 38);
        lv_obj_set_style_pad_all(lyric_highlight, 0, 0);
        lv_obj_set_style_radius(lyric_highlight, 9, 0);
        lv_obj_set_style_bg_color(lyric_highlight, lv_color_hex(active_palette.surface_tint), 0);
        lv_obj_set_style_bg_opa(lyric_highlight, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(lyric_highlight, 1, 0);
        lv_obj_set_style_border_color(lyric_highlight, lv_color_hex(active_palette.border_tint), 0);
        lv_obj_remove_flag(lyric_highlight, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(lyric_highlight, LV_OBJ_FLAG_SCROLLABLE);

        lyric_rail = lv_obj_create(lyrics_curtain);
        lv_obj_set_pos(lyric_rail, 14, 43);
        lv_obj_set_size(lyric_rail, 3, 22);
        lv_obj_set_style_pad_all(lyric_rail, 0, 0);
        lv_obj_set_style_border_width(lyric_rail, 0, 0);
        lv_obj_set_style_radius(lyric_rail, 2, 0);
        lv_obj_set_style_bg_color(lyric_rail, lv_color_hex(active_palette.accent), 0);
        lv_obj_set_style_bg_opa(lyric_rail, LV_OPA_COVER, 0);
        lv_obj_remove_flag(lyric_rail, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(lyric_rail, LV_OBJ_FLAG_SCROLLABLE);

        lyric_prev = label(lyrics_curtain, 20, has_cjk ? 4 : 8, 358, has_cjk ? 28 : 22,
                           "", sub_text_font);
        lv_obj_set_style_text_color(lyric_prev, lv_color_hex(UI_TEXT_MUTED), 0);
        lv_obj_set_style_text_align(lyric_prev, LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_long_mode(lyric_prev, LV_LABEL_LONG_CLIP);
        lv_obj_add_flag(lyric_prev, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(lyric_prev, lyric_line_seek_event, LV_EVENT_CLICKED, (void *)(intptr_t)-1);

        lyric_curr = label(lyrics_curtain, 22, has_cjk ? 39 : 42, 354, has_cjk ? 30 : 26,
                           "", text_font);
        lv_obj_set_style_text_color(lyric_curr, lv_color_hex(UI_TEXT_PRIMARY), 0);
        lv_obj_set_style_text_align(lyric_curr, LV_TEXT_ALIGN_CENTER, 0);

        lyric_next = label(lyrics_curtain, 20, has_cjk ? 76 : 79, 358, has_cjk ? 28 : 22,
                           "", sub_text_font);
        lv_obj_set_style_text_color(lyric_next, lv_color_hex(UI_TEXT_MUTED), 0);
        lv_obj_set_style_text_align(lyric_next, LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_long_mode(lyric_next, LV_LABEL_LONG_CLIP);
        lv_obj_add_flag(lyric_next, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(lyric_next, lyric_line_seek_event, LV_EVENT_CLICKED, (void *)(intptr_t)1);
    }

    {
        lv_obj_t *nudge_minus = button(lyrics_curtain, 392, 8, 62, 28, "-0.5s", lyric_nudge_event,
                                       (void *)(intptr_t)-LYRIC_NUDGE_STEP_MS);
        lv_obj_t *nudge_plus = button(lyrics_curtain, 392, 74, 62, 28, "+0.5s", lyric_nudge_event,
                                      (void *)(intptr_t)LYRIC_NUDGE_STEP_MS);
        style_glass_button(nudge_minus, &lv_font_montserrat_12, 10);
        style_glass_button(nudge_plus, &lv_font_montserrat_12, 10);
    }
    lyric_offset_label = label(lyrics_curtain, 392, 44, 62, 22, "0.0s", &lv_font_montserrat_14);
    lv_obj_set_style_text_color(lyric_offset_label, lv_color_hex(active_palette.accent_glow), 0);
    lv_obj_set_style_text_align(lyric_offset_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_add_flag(lyric_offset_label, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(lyric_offset_label, lyric_nudge_event, LV_EVENT_CLICKED, (void *)(intptr_t)0);

    vis_curtain = lv_obj_create(now_view);
    lv_obj_set_pos(vis_curtain, 8, 4);
    lv_obj_set_size(vis_curtain, 464, 110);
    style_glass_panel(vis_curtain, 0x0A101BU, 0x070B12U, active_palette.border_tint, 14);
    lv_obj_add_flag(vis_curtain, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(vis_curtain, vis_mode_cycle_event, LV_EVENT_CLICKED, NULL);
    {
        static const struct {
            int32_t x;
            int32_t y;
            int32_t w;
            const char *text;
        } vu_scale_defs[6] = {
            {  36, 46, 28, "-20" },
            { 104,  8, 28, "0dB" },
            { 174, 46, 24, "+3"  },
            { 264, 46, 28, "-20" },
            { 332,  8, 28, "0dB" },
            { 402, 46, 24, "+3"  }
        };
        uint32_t i;
        vis_grid_hi = lv_obj_create(vis_curtain);
        vis_grid_lo = lv_obj_create(vis_curtain);
        lv_obj_set_pos(vis_grid_hi, 16, 34);
        lv_obj_set_size(vis_grid_hi, 432, 1);
        lv_obj_set_style_pad_all(vis_grid_hi, 0, 0);
        lv_obj_set_style_border_width(vis_grid_hi, 0, 0);
        lv_obj_set_style_bg_color(vis_grid_hi, lv_color_hex(0x1B293DU), 0);
        lv_obj_set_style_bg_opa(vis_grid_hi, 140, 0);
        lv_obj_remove_flag(vis_grid_hi, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(vis_grid_hi, LV_OBJ_FLAG_SCROLLABLE);

        lv_obj_set_pos(vis_grid_lo, 16, 56);
        lv_obj_set_size(vis_grid_lo, 432, 1);
        lv_obj_set_style_pad_all(vis_grid_lo, 0, 0);
        lv_obj_set_style_border_width(vis_grid_lo, 0, 0);
        lv_obj_set_style_bg_color(vis_grid_lo, lv_color_hex(0x1B293DU), 0);
        lv_obj_set_style_bg_opa(vis_grid_lo, 140, 0);
        lv_obj_remove_flag(vis_grid_lo, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(vis_grid_lo, LV_OBJ_FLAG_SCROLLABLE);

        vis_floor = lv_obj_create(vis_curtain);
        lv_obj_set_pos(vis_floor, 16, VIS_BAR_BOTTOM_Y);
        lv_obj_set_size(vis_floor, 432, 1);
        lv_obj_set_style_pad_all(vis_floor, 0, 0);
        lv_obj_set_style_border_width(vis_floor, 0, 0);
        lv_obj_set_style_bg_color(vis_floor, lv_color_hex(active_palette.border_tint), 0);
        lv_obj_set_style_bg_opa(vis_floor, 180, 0);
        lv_obj_remove_flag(vis_floor, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(vis_floor, LV_OBJ_FLAG_SCROLLABLE);

        for (i = 0U; i < SPECTRUM_BANDS; ++i) {
            int32_t x = VIS_BAR_X0 + (int32_t)i * VIS_BAR_STEP;
            vis_bars[i] = lv_obj_create(vis_curtain);
            lv_obj_set_pos(vis_bars[i], x, VIS_BAR_BOTTOM_Y);
            lv_obj_set_size(vis_bars[i], VIS_BAR_W, 0);
            lv_obj_set_style_pad_all(vis_bars[i], 0, 0);
            lv_obj_set_style_border_width(vis_bars[i], 0, 0);
            lv_obj_set_style_radius(vis_bars[i], 4, 0);
            lv_obj_set_style_bg_color(vis_bars[i], lv_color_hex(active_palette.accent_glow), 0);
            lv_obj_set_style_bg_grad_color(vis_bars[i], lv_color_hex(active_palette.accent_deep), 0);
            lv_obj_set_style_bg_grad_dir(vis_bars[i], LV_GRAD_DIR_VER, 0);
            lv_obj_set_style_bg_opa(vis_bars[i], LV_OPA_TRANSP, 0);
            lv_obj_remove_flag(vis_bars[i], LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_remove_flag(vis_bars[i], LV_OBJ_FLAG_CLICKABLE);

            vis_peaks[i] = lv_obj_create(vis_curtain);
            lv_obj_set_pos(vis_peaks[i], x, VIS_BAR_BOTTOM_Y - 2);
            lv_obj_set_size(vis_peaks[i], VIS_BAR_W, 2);
            lv_obj_set_style_pad_all(vis_peaks[i], 0, 0);
            lv_obj_set_style_border_width(vis_peaks[i], 0, 0);
            lv_obj_set_style_radius(vis_peaks[i], 1, 0);
            lv_obj_set_style_bg_color(vis_peaks[i], lv_color_hex(0xE8FAF8U), 0);
            lv_obj_set_style_bg_opa(vis_peaks[i], LV_OPA_COVER, 0);
            lv_obj_remove_flag(vis_peaks[i], LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_remove_flag(vis_peaks[i], LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_flag(vis_peaks[i], LV_OBJ_FLAG_HIDDEN);
        }
        vu_label_l = label(vis_curtain, 16, 84, 14, 18, "L", &lv_font_montserrat_14);
        lv_obj_set_style_text_color(vu_label_l, lv_color_hex(UI_TEXT_SECONDARY), 0);
        lv_obj_remove_flag(vu_label_l, LV_OBJ_FLAG_CLICKABLE);
        vu_bar_left = lv_bar_create(vis_curtain);
        lv_obj_set_pos(vu_bar_left, 34, 89);
        lv_obj_set_size(vu_bar_left, 190, 8);
        lv_bar_set_range(vu_bar_left, 0, 100);
        lv_bar_set_value(vu_bar_left, 0, LV_ANIM_OFF);
        lv_obj_set_style_radius(vu_bar_left, 4, LV_PART_MAIN);
        lv_obj_set_style_bg_color(vu_bar_left, lv_color_hex(UI_TRACK_GROOVE), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(vu_bar_left, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_radius(vu_bar_left, 4, LV_PART_INDICATOR);
        lv_obj_set_style_bg_color(vu_bar_left, lv_color_hex(active_palette.accent_deep), LV_PART_INDICATOR);
        lv_obj_set_style_bg_grad_color(vu_bar_left, lv_color_hex(active_palette.accent_glow), LV_PART_INDICATOR);
        lv_obj_set_style_bg_grad_dir(vu_bar_left, LV_GRAD_DIR_HOR, LV_PART_INDICATOR);
        lv_obj_remove_flag(vu_bar_left, LV_OBJ_FLAG_CLICKABLE);

        vu_label_r = label(vis_curtain, 238, 84, 14, 18, "R", &lv_font_montserrat_14);
        lv_obj_set_style_text_color(vu_label_r, lv_color_hex(UI_TEXT_SECONDARY), 0);
        lv_obj_remove_flag(vu_label_r, LV_OBJ_FLAG_CLICKABLE);
        vu_bar_right = lv_bar_create(vis_curtain);
        lv_obj_set_pos(vu_bar_right, 256, 89);
        lv_obj_set_size(vu_bar_right, 190, 8);
        lv_bar_set_range(vu_bar_right, 0, 100);
        lv_bar_set_value(vu_bar_right, 0, LV_ANIM_OFF);
        lv_obj_set_style_radius(vu_bar_right, 4, LV_PART_MAIN);
        lv_obj_set_style_bg_color(vu_bar_right, lv_color_hex(UI_TRACK_GROOVE), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(vu_bar_right, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_radius(vu_bar_right, 4, LV_PART_INDICATOR);
        lv_obj_set_style_bg_color(vu_bar_right, lv_color_hex(active_palette.accent_deep), LV_PART_INDICATOR);
        lv_obj_set_style_bg_grad_color(vu_bar_right, lv_color_hex(active_palette.accent_glow), LV_PART_INDICATOR);
        lv_obj_set_style_bg_grad_dir(vu_bar_right, LV_GRAD_DIR_HOR, LV_PART_INDICATOR);
        lv_obj_remove_flag(vu_bar_right, LV_OBJ_FLAG_CLICKABLE);

        ui_vis_map_waveform(NULL, VIS_SCOPE_X0, VIS_SCOPE_Y_MID,
                            VIS_SCOPE_WIDTH, VIS_SCOPE_HALF_AMP, vis_wave_pts);
        vis_wave_line = lv_line_create(vis_curtain);
        lv_obj_set_pos(vis_wave_line, 0, 0);
        lv_obj_set_size(vis_wave_line, 462, 108);
        lv_line_set_points(vis_wave_line, vis_wave_pts, SPECTRUM_WAVE_SAMPLES);
        lv_obj_set_style_line_width(vis_wave_line, 2, 0);
        lv_obj_set_style_line_rounded(vis_wave_line, true, 0);
        lv_obj_set_style_line_color(vis_wave_line, lv_color_hex(active_palette.accent_glow), 0);
        lv_obj_remove_flag(vis_wave_line, LV_OBJ_FLAG_CLICKABLE);

        vu_arc_left = lv_arc_create(vis_curtain);
        lv_obj_set_pos(vu_arc_left, VIS_VU_PIVOT_L_X - VIS_VU_ARC_R, VIS_VU_PIVOT_Y - VIS_VU_ARC_R);
        lv_obj_set_size(vu_arc_left, VIS_VU_ARC_R * 2, VIS_VU_ARC_R * 2);
        lv_arc_set_range(vu_arc_left, 0, 100);
        lv_arc_set_bg_angles(vu_arc_left, 220, 320);
        lv_arc_set_mode(vu_arc_left, LV_ARC_MODE_NORMAL);
        lv_arc_set_value(vu_arc_left, 0);
        lv_obj_remove_style(vu_arc_left, NULL, LV_PART_KNOB);
        lv_obj_set_style_pad_all(vu_arc_left, 0, LV_PART_MAIN);
        lv_obj_set_style_arc_width(vu_arc_left, 6, LV_PART_MAIN);
        lv_obj_set_style_arc_rounded(vu_arc_left, true, LV_PART_MAIN);
        lv_obj_set_style_arc_color(vu_arc_left, lv_color_hex(UI_GOLD_BG), LV_PART_MAIN);
        lv_obj_set_style_arc_width(vu_arc_left, 6, LV_PART_INDICATOR);
        lv_obj_set_style_arc_rounded(vu_arc_left, true, LV_PART_INDICATOR);
        lv_obj_set_style_arc_color(vu_arc_left, lv_color_hex(UI_GOLD_TEXT), LV_PART_INDICATOR);
        lv_obj_remove_flag(vu_arc_left, LV_OBJ_FLAG_CLICKABLE);

        vu_arc_right = lv_arc_create(vis_curtain);
        lv_obj_set_pos(vu_arc_right, VIS_VU_PIVOT_R_X - VIS_VU_ARC_R, VIS_VU_PIVOT_Y - VIS_VU_ARC_R);
        lv_obj_set_size(vu_arc_right, VIS_VU_ARC_R * 2, VIS_VU_ARC_R * 2);
        lv_arc_set_range(vu_arc_right, 0, 100);
        lv_arc_set_bg_angles(vu_arc_right, 220, 320);
        lv_arc_set_mode(vu_arc_right, LV_ARC_MODE_NORMAL);
        lv_arc_set_value(vu_arc_right, 0);
        lv_obj_remove_style(vu_arc_right, NULL, LV_PART_KNOB);
        lv_obj_set_style_pad_all(vu_arc_right, 0, LV_PART_MAIN);
        lv_obj_set_style_arc_width(vu_arc_right, 6, LV_PART_MAIN);
        lv_obj_set_style_arc_rounded(vu_arc_right, true, LV_PART_MAIN);
        lv_obj_set_style_arc_color(vu_arc_right, lv_color_hex(UI_GOLD_BG), LV_PART_MAIN);
        lv_obj_set_style_arc_width(vu_arc_right, 6, LV_PART_INDICATOR);
        lv_obj_set_style_arc_rounded(vu_arc_right, true, LV_PART_INDICATOR);
        lv_obj_set_style_arc_color(vu_arc_right, lv_color_hex(UI_GOLD_TEXT), LV_PART_INDICATOR);
        lv_obj_remove_flag(vu_arc_right, LV_OBJ_FLAG_CLICKABLE);

        for (i = 0U; i < 6U; ++i) {
            vu_scale_labels[i] = label(vis_curtain, vu_scale_defs[i].x, vu_scale_defs[i].y,
                                       vu_scale_defs[i].w, 14, vu_scale_defs[i].text,
                                       &lv_font_montserrat_12);
            lv_obj_set_style_text_color(vu_scale_labels[i],
                                        lv_color_hex((i == 2U || i == 5U) ? UI_CORAL_TEXT : UI_GOLD_TEXT), 0);
            lv_obj_set_style_text_align(vu_scale_labels[i], LV_TEXT_ALIGN_CENTER, 0);
            lv_label_set_long_mode(vu_scale_labels[i], LV_LABEL_LONG_CLIP);
            lv_obj_remove_flag(vu_scale_labels[i], LV_OBJ_FLAG_CLICKABLE);
        }
        vu_title_left = label(vis_curtain, 96, 68, 44, 14, "VU L", &lv_font_montserrat_12);
        lv_obj_set_style_text_color(vu_title_left, lv_color_hex(UI_TEXT_SECONDARY), 0);
        lv_obj_set_style_text_align(vu_title_left, LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_long_mode(vu_title_left, LV_LABEL_LONG_CLIP);
        lv_obj_remove_flag(vu_title_left, LV_OBJ_FLAG_CLICKABLE);

        vu_title_right = label(vis_curtain, 324, 68, 44, 14, "VU R", &lv_font_montserrat_12);
        lv_obj_set_style_text_color(vu_title_right, lv_color_hex(UI_TEXT_SECONDARY), 0);
        lv_obj_set_style_text_align(vu_title_right, LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_long_mode(vu_title_right, LV_LABEL_LONG_CLIP);
        lv_obj_remove_flag(vu_title_right, LV_OBJ_FLAG_CLICKABLE);

        {
            int32_t tx = VIS_VU_PIVOT_L_X;
            int32_t ty = VIS_VU_PIVOT_Y;
            ui_vu_needle_endpoint(VIS_VU_PIVOT_L_X, VIS_VU_PIVOT_Y, VIS_VU_NEEDLE_R, 0U, &tx, &ty);
            vu_needle_l_pts[0].x = VIS_VU_PIVOT_L_X;
            vu_needle_l_pts[0].y = VIS_VU_PIVOT_Y;
            vu_needle_l_pts[1].x = tx;
            vu_needle_l_pts[1].y = ty;
            ui_vu_needle_endpoint(VIS_VU_PIVOT_R_X, VIS_VU_PIVOT_Y, VIS_VU_NEEDLE_R, 0U, &tx, &ty);
            vu_needle_r_pts[0].x = VIS_VU_PIVOT_R_X;
            vu_needle_r_pts[0].y = VIS_VU_PIVOT_Y;
            vu_needle_r_pts[1].x = tx;
            vu_needle_r_pts[1].y = ty;
        }
        vu_needle_left = lv_line_create(vis_curtain);
        lv_obj_set_pos(vu_needle_left, 0, 0);
        lv_obj_set_size(vu_needle_left, 462, 108);
        lv_line_set_points(vu_needle_left, vu_needle_l_pts, 2U);
        lv_obj_set_style_line_width(vu_needle_left, 2, 0);
        lv_obj_set_style_line_rounded(vu_needle_left, true, 0);
        lv_obj_set_style_line_color(vu_needle_left, lv_color_hex(UI_GOLD_TEXT), 0);
        lv_obj_remove_flag(vu_needle_left, LV_OBJ_FLAG_CLICKABLE);

        vu_needle_right = lv_line_create(vis_curtain);
        lv_obj_set_pos(vu_needle_right, 0, 0);
        lv_obj_set_size(vu_needle_right, 462, 108);
        lv_line_set_points(vu_needle_right, vu_needle_r_pts, 2U);
        lv_obj_set_style_line_width(vu_needle_right, 2, 0);
        lv_obj_set_style_line_rounded(vu_needle_right, true, 0);
        lv_obj_set_style_line_color(vu_needle_right, lv_color_hex(UI_GOLD_TEXT), 0);
        lv_obj_remove_flag(vu_needle_right, LV_OBJ_FLAG_CLICKABLE);

        vu_pivot_left = lv_obj_create(vis_curtain);
        lv_obj_set_pos(vu_pivot_left, VIS_VU_PIVOT_L_X - 4, VIS_VU_PIVOT_Y - 4);
        lv_obj_set_size(vu_pivot_left, 8, 8);
        lv_obj_set_style_pad_all(vu_pivot_left, 0, 0);
        lv_obj_set_style_border_width(vu_pivot_left, 1, 0);
        lv_obj_set_style_border_color(vu_pivot_left, lv_color_hex(UI_GOLD_TEXT), 0);
        lv_obj_set_style_radius(vu_pivot_left, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(vu_pivot_left, lv_color_hex(active_palette.accent), 0);
        lv_obj_set_style_bg_opa(vu_pivot_left, LV_OPA_COVER, 0);
        lv_obj_remove_flag(vu_pivot_left, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(vu_pivot_left, LV_OBJ_FLAG_SCROLLABLE);

        vu_pivot_right = lv_obj_create(vis_curtain);
        lv_obj_set_pos(vu_pivot_right, VIS_VU_PIVOT_R_X - 4, VIS_VU_PIVOT_Y - 4);
        lv_obj_set_size(vu_pivot_right, 8, 8);
        lv_obj_set_style_pad_all(vu_pivot_right, 0, 0);
        lv_obj_set_style_border_width(vu_pivot_right, 1, 0);
        lv_obj_set_style_border_color(vu_pivot_right, lv_color_hex(UI_GOLD_TEXT), 0);
        lv_obj_set_style_radius(vu_pivot_right, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(vu_pivot_right, lv_color_hex(active_palette.accent), 0);
        lv_obj_set_style_bg_opa(vu_pivot_right, LV_OPA_COVER, 0);
        lv_obj_remove_flag(vu_pivot_right, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(vu_pivot_right, LV_OBJ_FLAG_SCROLLABLE);

        vis_mode_badge = label(vis_curtain, 404, 4, 52, 18, "Bars", &lv_font_montserrat_12);
        lv_obj_set_style_text_align(vis_mode_badge, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_bg_color(vis_mode_badge, lv_color_hex(UI_CARD_TOP), 0);
        lv_obj_set_style_bg_opa(vis_mode_badge, 200, 0);
        lv_obj_set_style_border_width(vis_mode_badge, 1, 0);
        lv_obj_set_style_border_color(vis_mode_badge, lv_color_hex(active_palette.border_tint), 0);
        lv_obj_set_style_radius(vis_mode_badge, 8, 0);
        lv_obj_set_style_pad_top(vis_mode_badge, 1, 0);
        lv_obj_set_style_text_color(vis_mode_badge, lv_color_hex(active_palette.accent_glow), 0);
        lv_label_set_long_mode(vis_mode_badge, LV_LABEL_LONG_CLIP);
        lv_obj_remove_flag(vis_mode_badge, LV_OBJ_FLAG_CLICKABLE);
    }

    audio_curtain = lv_obj_create(now_view);
    lv_obj_set_pos(audio_curtain, 8, 4);
    lv_obj_set_size(audio_curtain, 464, 110);
    style_glass_panel(audio_curtain, UI_CARD_TOP, UI_CARD_BOT, active_palette.border_tint, 14);
    {
        lv_obj_t *eq_lbl = label(audio_curtain, 10, 12, 26, 18, "EQ", &lv_font_montserrat_12);
        lv_obj_t *out_lbl = label(audio_curtain, 10, 46, 28, 18, "Out", &lv_font_montserrat_12);
        lv_obj_t *bal_l;
        lv_obj_t *bal_r;
        uint32_t b;
        lv_obj_set_style_text_color(eq_lbl, lv_color_hex(UI_TEXT_SECONDARY), 0);
        lv_obj_set_style_text_color(out_lbl, lv_color_hex(UI_TEXT_SECONDARY), 0);
        eq_buttons[0] = button(audio_curtain, 40, 6, 78, 28, "Flat", eq_preset_event, (void *)(uintptr_t)0U);
        eq_buttons[1] = button(audio_curtain, 122, 6, 78, 28, "Bass", eq_preset_event, (void *)(uintptr_t)1U);
        eq_buttons[2] = button(audio_curtain, 204, 6, 82, 28, "Vocal", eq_preset_event, (void *)(uintptr_t)2U);
        eq_buttons[3] = button(audio_curtain, 290, 6, 78, 28, "Rock", eq_preset_event, (void *)(uintptr_t)3U);
        eq_buttons[4] = button(audio_curtain, 372, 6, 82, 28, "Cust", eq_preset_event, (void *)(uintptr_t)4U);
        for (b = 0U; b < 5U; ++b) {
            style_glass_button(eq_buttons[b], &lv_font_montserrat_14, 10);
        }
        route_buttons[0] = button(audio_curtain, 40, 40, 44, 28, "HP", output_route_event, (void *)(uintptr_t)0U);
        route_buttons[1] = button(audio_curtain, 88, 40, 46, 28, "Spk", output_route_event, (void *)(uintptr_t)1U);
        route_buttons[2] = button(audio_curtain, 138, 40, 52, 28, "Both", output_route_event, (void *)(uintptr_t)2U);
        for (b = 0U; b < 3U; ++b) {
            style_glass_button(route_buttons[b], &lv_font_montserrat_12, 10);
            lv_obj_set_style_pad_hor(route_buttons[b], 2, 0);
        }
        sleep_timer_button = button(audio_curtain, 194, 40, 100, 28, "Timer: Off", sleep_timer_cycle_event, NULL);
        style_glass_button(sleep_timer_button, &lv_font_montserrat_12, 10);
        lv_obj_set_style_pad_hor(sleep_timer_button, 2, 0);
        eq_view_button = button(audio_curtain, 298, 40, 56, 28, "Curve", eq_view_toggle_event, NULL);
        style_glass_button(eq_view_button, &lv_font_montserrat_12, 10);
        lv_obj_set_style_pad_hor(eq_view_button, 2, 0);

        vol_arc = lv_arc_create(audio_curtain);
        lv_obj_set_pos(vol_arc, 358, 41);
        lv_obj_set_size(vol_arc, 26, 26);
        lv_arc_set_range(vol_arc, 0, 100);
        lv_arc_set_bg_angles(vol_arc, 135, 45);
        lv_arc_set_mode(vol_arc, LV_ARC_MODE_NORMAL);
        lv_arc_set_value(vol_arc, 0);
        lv_obj_remove_style(vol_arc, NULL, LV_PART_KNOB);
        lv_obj_set_style_pad_all(vol_arc, 0, LV_PART_MAIN);
        lv_obj_set_style_arc_width(vol_arc, 3, LV_PART_MAIN);
        lv_obj_set_style_arc_rounded(vol_arc, true, LV_PART_MAIN);
        lv_obj_set_style_arc_color(vol_arc, lv_color_hex(UI_TRACK_GROOVE), LV_PART_MAIN);
        lv_obj_set_style_arc_width(vol_arc, 3, LV_PART_INDICATOR);
        lv_obj_set_style_arc_rounded(vol_arc, true, LV_PART_INDICATOR);
        lv_obj_set_style_arc_color(vol_arc, lv_color_hex(active_palette.accent), LV_PART_INDICATOR);
        lv_obj_remove_flag(vol_arc, LV_OBJ_FLAG_CLICKABLE);

        codec_info_label = label(audio_curtain, 388, 45, 68, 20, "MP3 --.- kHz", &lv_font_montserrat_12);
        lv_obj_set_style_text_color(codec_info_label, lv_color_hex(active_palette.accent_glow), 0);
        lv_obj_set_style_text_align(codec_info_label, LV_TEXT_ALIGN_RIGHT, 0);
        lv_label_set_long_mode(codec_info_label, LV_LABEL_LONG_CLIP);

        bal_l = button(audio_curtain, 10, 74, 32, 28, "L", balance_step_event,
                       (void *)(intptr_t)-STEREO_BALANCE_STEP_DB);
        style_glass_button(bal_l, &lv_font_montserrat_12, 10);

        bal_arc = lv_arc_create(audio_curtain);
        lv_obj_set_pos(bal_arc, 44, 74);
        lv_obj_set_size(bal_arc, 28, 28);
        lv_arc_set_range(bal_arc, AUDIO_BALANCE_MIN_DB, AUDIO_BALANCE_MAX_DB);
        lv_arc_set_bg_angles(bal_arc, 135, 45);
        lv_arc_set_mode(bal_arc, LV_ARC_MODE_SYMMETRICAL);
        lv_arc_set_value(bal_arc, 0);
        lv_obj_remove_style(bal_arc, NULL, LV_PART_KNOB);
        lv_obj_set_style_pad_all(bal_arc, 0, LV_PART_MAIN);
        lv_obj_set_style_arc_width(bal_arc, 3, LV_PART_MAIN);
        lv_obj_set_style_arc_rounded(bal_arc, true, LV_PART_MAIN);
        lv_obj_set_style_arc_color(bal_arc, lv_color_hex(UI_TRACK_GROOVE), LV_PART_MAIN);
        lv_obj_set_style_arc_width(bal_arc, 3, LV_PART_INDICATOR);
        lv_obj_set_style_arc_rounded(bal_arc, true, LV_PART_INDICATOR);
        lv_obj_set_style_arc_color(bal_arc, lv_color_hex(active_palette.accent), LV_PART_INDICATOR);
        lv_obj_remove_flag(bal_arc, LV_OBJ_FLAG_CLICKABLE);

        balance_label = label(audio_curtain, 74, 80, 34, 16, "0dB", &lv_font_montserrat_12);
        lv_obj_set_style_text_color(balance_label, lv_color_hex(UI_TEXT_SECONDARY), 0);
        lv_obj_set_style_text_align(balance_label, LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_long_mode(balance_label, LV_LABEL_LONG_CLIP);

        bal_r = button(audio_curtain, 110, 74, 32, 28, "R", balance_step_event,
                       (void *)(intptr_t)STEREO_BALANCE_STEP_DB);
        style_glass_button(bal_r, &lv_font_montserrat_12, 10);
        for (b = 0U; b < AUDIO_EQ_BANDS; ++b) {
            lv_obj_t *band_cap;
            eq_band_buttons[b] = button(audio_curtain, 152 + (int32_t)b * 61, 74, 57, 28, "80:+0",
                                        eq_band_step_event, (void *)(uintptr_t)b);
            style_glass_button(eq_band_buttons[b], &lv_font_montserrat_12, 10);
            lv_obj_set_style_pad_hor(eq_band_buttons[b], 2, 0);
            band_cap = lv_obj_get_child(eq_band_buttons[b], 0);
            if (band_cap != NULL) {
                lv_obj_set_style_translate_y(band_cap, -2, 0);
            }
            eq_band_meters[b] = lv_obj_create(eq_band_buttons[b]);
            lv_obj_set_size(eq_band_meters[b], 10, 2);
            lv_obj_set_style_pad_all(eq_band_meters[b], 0, 0);
            lv_obj_set_style_border_width(eq_band_meters[b], 0, 0);
            lv_obj_set_style_radius(eq_band_meters[b], 1, 0);
            lv_obj_set_style_bg_color(eq_band_meters[b], lv_color_hex(UI_BTN_BORDER), 0);
            lv_obj_set_style_bg_opa(eq_band_meters[b], LV_OPA_COVER, 0);
            lv_obj_align(eq_band_meters[b], LV_ALIGN_BOTTOM_MID, 0, -2);
            lv_obj_remove_flag(eq_band_meters[b], LV_OBJ_FLAG_CLICKABLE);
            lv_obj_remove_flag(eq_band_meters[b], LV_OBJ_FLAG_SCROLLABLE);
        }

        eq_curve_panel = lv_obj_create(audio_curtain);
        lv_obj_set_pos(eq_curve_panel, 152, 70);
        lv_obj_set_size(eq_curve_panel, 304, 36);
        style_glass_panel(eq_curve_panel, 0x0A121EU, 0x070C14U, active_palette.border_tint, 8);
        lv_obj_add_flag(eq_curve_panel, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(eq_curve_panel, LV_OBJ_FLAG_SCROLL_CHAIN);
        lv_obj_add_event_cb(eq_curve_panel, eq_curve_touch_event, LV_EVENT_PRESSED, NULL);
        lv_obj_add_event_cb(eq_curve_panel, eq_curve_touch_event, LV_EVENT_PRESSING, NULL);
        lv_obj_add_event_cb(eq_curve_panel, eq_curve_touch_event, LV_EVENT_RELEASED, NULL);
        lv_obj_add_event_cb(eq_curve_panel, eq_curve_touch_event, LV_EVENT_PRESS_LOST, NULL);

        eq_zero_pts[0].x = 8;
        eq_zero_pts[0].y = EQ_CURVE_Y_MID;
        eq_zero_pts[1].x = 294;
        eq_zero_pts[1].y = EQ_CURVE_Y_MID;
        eq_zero_line = lv_line_create(eq_curve_panel);
        lv_obj_set_pos(eq_zero_line, 0, 0);
        lv_obj_set_size(eq_zero_line, 302, 34);
        lv_line_set_points(eq_zero_line, eq_zero_pts, 2U);
        lv_obj_set_style_line_width(eq_zero_line, 1, 0);
        lv_obj_set_style_line_dash_width(eq_zero_line, 4, 0);
        lv_obj_set_style_line_dash_gap(eq_zero_line, 4, 0);
        lv_obj_set_style_line_color(eq_zero_line, lv_color_hex(0x2B4058U), 0);
        lv_obj_set_style_line_opa(eq_zero_line, 180, 0);
        lv_obj_remove_flag(eq_zero_line, LV_OBJ_FLAG_CLICKABLE);

        ui_eq_build_curve_points(NULL, EQ_CURVE_X0, EQ_CURVE_Y_MID,
                                 EQ_CURVE_W, EQ_CURVE_HALF_H, eq_curve_pts);
        eq_curve_line = lv_line_create(eq_curve_panel);
        lv_obj_set_pos(eq_curve_line, 0, 0);
        lv_obj_set_size(eq_curve_line, 302, 34);
        lv_line_set_points(eq_curve_line, eq_curve_pts, UI_EQ_CURVE_POINTS);
        lv_obj_set_style_line_width(eq_curve_line, 2, 0);
        lv_obj_set_style_line_rounded(eq_curve_line, true, 0);
        lv_obj_set_style_line_color(eq_curve_line, lv_color_hex(active_palette.accent_glow), 0);
        lv_obj_remove_flag(eq_curve_line, LV_OBJ_FLAG_CLICKABLE);

        for (b = 0U; b < AUDIO_EQ_BANDS; ++b) {
            int32_t px = (int32_t)eq_curve_pts[b * 4U].x;
            int32_t py = (int32_t)eq_curve_pts[b * 4U].y;
            eq_curve_nodes[b] = lv_obj_create(eq_curve_panel);
            lv_obj_set_pos(eq_curve_nodes[b], px - 4, py - 4);
            lv_obj_set_size(eq_curve_nodes[b], 8, 8);
            lv_obj_set_style_pad_all(eq_curve_nodes[b], 0, 0);
            lv_obj_set_style_radius(eq_curve_nodes[b], LV_RADIUS_CIRCLE, 0);
            lv_obj_set_style_bg_color(eq_curve_nodes[b], lv_color_hex(active_palette.accent), 0);
            lv_obj_set_style_bg_opa(eq_curve_nodes[b], LV_OPA_COVER, 0);
            lv_obj_set_style_border_width(eq_curve_nodes[b], 1, 0);
            lv_obj_set_style_border_color(eq_curve_nodes[b], lv_color_hex(0xFFFFFFU), 0);
            lv_obj_remove_flag(eq_curve_nodes[b], LV_OBJ_FLAG_CLICKABLE);
            lv_obj_remove_flag(eq_curve_nodes[b], LV_OBJ_FLAG_SCROLLABLE);
        }
    }

    time_elapsed = label(now_view, 10, 120, 50, 18, "00:00", &lv_font_montserrat_14);
    lv_obj_set_style_text_color(time_elapsed, lv_color_hex(UI_TEXT_PRIMARY), 0);
    lv_label_set_long_mode(time_elapsed, LV_LABEL_LONG_CLIP);
    seek_slider = lv_slider_create(now_view);
    lv_obj_set_pos(seek_slider, 64, 126);
    lv_obj_set_size(seek_slider, 352, 6);
    lv_slider_set_range(seek_slider, 0, 1000);
    lv_obj_set_style_anim_duration(seek_slider, SLIDER_ANIM_MS, 0);
    lv_obj_set_ext_click_area(seek_slider, SLIDER_EXT_CLICK_PX);
    lv_obj_set_style_radius(seek_slider, 3, LV_PART_MAIN);
    lv_obj_set_style_bg_color(seek_slider, lv_color_hex(UI_TRACK_GROOVE), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(seek_slider, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(seek_slider, 3, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(seek_slider, lv_color_hex(active_palette.accent_deep), LV_PART_INDICATOR);
    lv_obj_set_style_bg_grad_color(seek_slider, lv_color_hex(active_palette.accent_glow), LV_PART_INDICATOR);
    lv_obj_set_style_bg_grad_dir(seek_slider, LV_GRAD_DIR_HOR, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(seek_slider, lv_color_hex(0xFFFFFFU), LV_PART_KNOB);
    lv_obj_set_style_border_width(seek_slider, 2, LV_PART_KNOB);
    lv_obj_set_style_border_color(seek_slider, lv_color_hex(active_palette.accent), LV_PART_KNOB);
    lv_obj_set_style_pad_all(seek_slider, 4, LV_PART_KNOB);
    lv_obj_set_style_shadow_width(seek_slider, 8, LV_PART_KNOB);
    lv_obj_set_style_shadow_color(seek_slider, lv_color_hex(active_palette.accent), LV_PART_KNOB);
    lv_obj_set_style_shadow_opa(seek_slider, 140, LV_PART_KNOB);
    lv_obj_add_event_cb(seek_slider, seek_event, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(seek_slider, seek_event, LV_EVENT_RELEASED, NULL);
    time_total = label(now_view, 420, 120, 50, 18, "--:--", &lv_font_montserrat_14);
    lv_obj_set_style_text_color(time_total, lv_color_hex(UI_TEXT_SECONDARY), 0);
    lv_obj_set_style_text_align(time_total, LV_TEXT_ALIGN_RIGHT, 0);
    lv_label_set_long_mode(time_total, LV_LABEL_LONG_CLIP);

    deck_card = lv_obj_create(now_view);
    lv_obj_set_pos(deck_card, 8, 144);
    lv_obj_set_size(deck_card, 464, 86);
    style_glass_panel(deck_card, UI_CARD_TOP, UI_CARD_BOT, UI_BORDER_SUBTLE, 14);
    lv_obj_remove_flag(deck_card, LV_OBJ_FLAG_CLICKABLE);

    deck_rim = lv_obj_create(now_view);
    lv_obj_set_pos(deck_rim, 24, 145);
    lv_obj_set_size(deck_rim, 432, 1);
    lv_obj_set_style_pad_all(deck_rim, 0, 0);
    lv_obj_set_style_border_width(deck_rim, 0, 0);
    lv_obj_set_style_bg_color(deck_rim, lv_color_hex(active_palette.accent_glow), 0);
    lv_obj_set_style_bg_opa(deck_rim, 40, 0);
    lv_obj_remove_flag(deck_rim, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(deck_rim, LV_OBJ_FLAG_SCROLLABLE);

    previous_button = button(now_view, 16, 153, 56, 34, LV_SYMBOL_PREV, control_event, NULL);
    play_button = button(now_view, 78, 149, 78, 42, LV_SYMBOL_PLAY, control_event, NULL);
    next_button = button(now_view, 162, 153, 56, 34, LV_SYMBOL_NEXT, control_event, NULL);
    stop_button = button(now_view, 224, 153, 50, 34, LV_SYMBOL_STOP, control_event, NULL);
    mode_button = button(now_view, 280, 153, 76, 34, mode_caption(play_mode), mode_event, NULL);
    style_glass_button(previous_button, &lv_font_montserrat_16, 17);
    style_hero_play_button();
    style_glass_button(next_button, &lv_font_montserrat_16, 17);
    style_glass_button(stop_button, &lv_font_montserrat_14, 17);
    style_glass_button(mode_button, &lv_font_montserrat_12, 17);

    hero_codec_badge = label(now_view, 362, 158, 102, 24, "IDLE", &latin_font_12);
    lv_obj_set_style_text_align(hero_codec_badge, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_bg_color(hero_codec_badge, lv_color_hex(active_palette.surface_deep), 0);
    lv_obj_set_style_bg_opa(hero_codec_badge, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(hero_codec_badge, 1, 0);
    lv_obj_set_style_border_color(hero_codec_badge, lv_color_hex(active_palette.border_tint), 0);
    lv_obj_set_style_radius(hero_codec_badge, 12, 0);
    lv_obj_set_style_pad_top(hero_codec_badge, 4, 0);
    lv_obj_set_style_text_color(hero_codec_badge, lv_color_hex(active_palette.accent_glow), 0);
    lv_label_set_long_mode(hero_codec_badge, LV_LABEL_LONG_CLIP);

    status_dot = lv_obj_create(now_view);
    lv_obj_set_pos(status_dot, 16, 206);
    lv_obj_set_size(status_dot, 8, 8);
    lv_obj_set_style_pad_all(status_dot, 0, 0);
    lv_obj_set_style_border_width(status_dot, 0, 0);
    lv_obj_set_style_radius(status_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(status_dot, lv_color_hex(UI_TEXT_MUTED), 0);
    lv_obj_set_style_bg_opa(status_dot, LV_OPA_COVER, 0);
    lv_obj_set_style_shadow_width(status_dot, 8, 0);
    lv_obj_set_style_shadow_color(status_dot, lv_color_hex(UI_TEXT_MUTED), 0);
    lv_obj_set_style_shadow_opa(status_dot, 140, 0);
    lv_obj_remove_flag(status_dot, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(status_dot, LV_OBJ_FLAG_SCROLLABLE);

    playback_status = label(now_view, 28, 201, 84, 18, "Stopped", &lv_font_montserrat_14);
    lv_obj_set_style_text_color(playback_status, lv_color_hex(UI_TEXT_SECONDARY), 0);
    lv_label_set_long_mode(playback_status, LV_LABEL_LONG_CLIP);

    volume_text = label(now_view, 116, 201, 78, 18, LV_SYMBOL_VOLUME_MAX " Vol 40", &lv_font_montserrat_14);
    lv_obj_set_style_text_color(volume_text, lv_color_hex(UI_TEXT_SECONDARY), 0);
    lv_label_set_long_mode(volume_text, LV_LABEL_LONG_CLIP);

    volume_slider = lv_slider_create(now_view);
    lv_obj_set_pos(volume_slider, 200, 207);
    lv_obj_set_size(volume_slider, 200, 6);
    lv_slider_set_range(volume_slider, 0, 100);
    lv_obj_set_style_anim_duration(volume_slider, SLIDER_ANIM_MS, 0);
    lv_obj_set_ext_click_area(volume_slider, SLIDER_EXT_CLICK_PX);
    lv_obj_set_style_radius(volume_slider, 3, LV_PART_MAIN);
    lv_obj_set_style_bg_color(volume_slider, lv_color_hex(UI_TRACK_GROOVE), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(volume_slider, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(volume_slider, 3, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(volume_slider, lv_color_hex(active_palette.accent_deep), LV_PART_INDICATOR);
    lv_obj_set_style_bg_grad_color(volume_slider, lv_color_hex(active_palette.accent), LV_PART_INDICATOR);
    lv_obj_set_style_bg_grad_dir(volume_slider, LV_GRAD_DIR_HOR, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(volume_slider, lv_color_hex(0xFFFFFFU), LV_PART_KNOB);
    lv_obj_set_style_border_width(volume_slider, 2, LV_PART_KNOB);
    lv_obj_set_style_border_color(volume_slider, lv_color_hex(active_palette.accent), LV_PART_KNOB);
    lv_obj_set_style_pad_all(volume_slider, 3, LV_PART_KNOB);
    lv_obj_add_event_cb(volume_slider, volume_event, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(volume_slider, volume_event, LV_EVENT_RELEASED, NULL);

    mute_button = button(now_view, 408, 197, 56, 26, "Mute", mute_toggle_event, NULL);
    style_glass_button(mute_button, &lv_font_montserrat_12, 13);
    lv_obj_set_style_pad_hor(mute_button, 2, 0);

    ambient_view = lv_obj_create(root);
    lv_obj_set_pos(ambient_view, 0, 0);
    lv_obj_set_size(ambient_view, DISPLAY_WIDTH, DISPLAY_HEIGHT);
    lv_obj_set_style_pad_all(ambient_view, 0, 0);
    lv_obj_set_style_border_width(ambient_view, 0, 0);
    lv_obj_set_style_radius(ambient_view, 0, 0);
    lv_obj_set_style_bg_color(ambient_view, lv_color_hex(active_palette.surface_deep), 0);
    lv_obj_set_style_bg_grad_dir(ambient_view, LV_GRAD_DIR_NONE, 0);
    lv_obj_set_style_bg_opa(ambient_view, LV_OPA_COVER, 0);
    lv_obj_remove_flag(ambient_view, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(ambient_view, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(ambient_view, ambient_tap_event, LV_EVENT_CLICKED, NULL);
    lv_obj_add_flag(ambient_view, LV_OBJ_FLAG_HIDDEN);

    ambient_backdrop_img = lv_image_create(ambient_view);
    lv_obj_set_pos(ambient_backdrop_img, 0, 0);
    lv_obj_set_size(ambient_backdrop_img, DISPLAY_WIDTH, DISPLAY_HEIGHT);
    lv_image_set_src(ambient_backdrop_img, &ambient_backdrop_descriptor);
    lv_image_set_inner_align(ambient_backdrop_img, LV_IMAGE_ALIGN_TOP_LEFT);
    lv_image_set_pivot(ambient_backdrop_img, 0, 0);
    lv_image_set_scale_x(ambient_backdrop_img, (DISPLAY_WIDTH * LV_SCALE_NONE) / UI_AMBIENT_BACKDROP_W);
    lv_image_set_scale_y(ambient_backdrop_img, (DISPLAY_HEIGHT * LV_SCALE_NONE) / UI_AMBIENT_BACKDROP_H);
    lv_image_set_antialias(ambient_backdrop_img, true);
    lv_obj_set_style_image_opa(ambient_backdrop_img, 180, 0);
    lv_obj_remove_flag(ambient_backdrop_img, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(ambient_backdrop_img, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(ambient_backdrop_img, LV_OBJ_FLAG_HIDDEN);

    ambient_cover_glow = lv_obj_create(ambient_view);
    lv_obj_set_pos(ambient_cover_glow, 28, 44);
    lv_obj_set_size(ambient_cover_glow, 184, 184);
    lv_obj_set_style_pad_all(ambient_cover_glow, 0, 0);
    lv_obj_set_style_radius(ambient_cover_glow, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(ambient_cover_glow, lv_color_hex(0x101B27U), 0);
    lv_obj_set_style_bg_opa(ambient_cover_glow, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(ambient_cover_glow, 2, 0);
    lv_obj_set_style_border_color(ambient_cover_glow, lv_color_hex(active_palette.accent), 0);
    lv_obj_set_style_border_opa(ambient_cover_glow, 170, 0);
    lv_obj_set_style_shadow_width(ambient_cover_glow, 0, 0);
    lv_obj_remove_flag(ambient_cover_glow, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(ambient_cover_glow, LV_OBJ_FLAG_SCROLLABLE);

    ambient_progress_arc = lv_arc_create(ambient_view);
    lv_obj_set_pos(ambient_progress_arc, 16, 32);
    lv_obj_set_size(ambient_progress_arc, 208, 208);
    lv_arc_set_range(ambient_progress_arc, 0, 1000);
    lv_arc_set_rotation(ambient_progress_arc, 270);
    lv_arc_set_bg_angles(ambient_progress_arc, 0, 360);
    lv_arc_set_mode(ambient_progress_arc, LV_ARC_MODE_NORMAL);
    lv_arc_set_value(ambient_progress_arc, 0);
    lv_obj_remove_style(ambient_progress_arc, NULL, LV_PART_KNOB);
    lv_obj_set_style_pad_all(ambient_progress_arc, 0, LV_PART_MAIN);
    lv_obj_set_style_arc_width(ambient_progress_arc, 3, LV_PART_MAIN);
    lv_obj_set_style_arc_color(ambient_progress_arc, lv_color_hex(UI_TRACK_GROOVE), LV_PART_MAIN);
    lv_obj_set_style_arc_opa(ambient_progress_arc, 110, LV_PART_MAIN);
    lv_obj_set_style_arc_width(ambient_progress_arc, 3, LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(ambient_progress_arc, true, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(ambient_progress_arc, lv_color_hex(active_palette.accent), LV_PART_INDICATOR);
    lv_obj_remove_flag(ambient_progress_arc, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(ambient_progress_arc, LV_OBJ_FLAG_SCROLLABLE);

    ambient_cover = lv_image_create(ambient_view);
    lv_obj_set_pos(ambient_cover, 30, 46);
    lv_obj_set_size(ambient_cover, AMBIENT_VINYL_SIZE, AMBIENT_VINYL_SIZE);
    lv_obj_remove_flag(ambient_cover, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(ambient_cover, LV_OBJ_FLAG_SCROLLABLE);
    sync_ambient_cover(false);

    {
        bool has_cjk = (diagnostics.font_result == FONT_PACK_OK);
        ambient_title = label(ambient_view, 232, 36, 236, 34, "Select a track",
                              has_cjk ? text_font : &latin_font_24);
        lv_obj_set_style_text_color(ambient_title, lv_color_hex(UI_TEXT_PRIMARY), 0);
        lv_obj_remove_flag(ambient_title, LV_OBJ_FLAG_CLICKABLE);

        ambient_artist = label(ambient_view, 232, 74, 236, has_cjk ? 30 : 24,
                               "", sub_text_font);
        lv_obj_set_style_text_color(ambient_artist, lv_color_hex(UI_TEXT_SECONDARY), 0);
        lv_obj_remove_flag(ambient_artist, LV_OBJ_FLAG_CLICKABLE);

        ambient_codec_pill = label(ambient_view, 232, 108, 136, 24, "IDLE", &latin_font_12);
        lv_obj_set_style_text_align(ambient_codec_pill, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_bg_color(ambient_codec_pill, lv_color_hex(active_palette.surface_deep), 0);
        lv_obj_set_style_bg_opa(ambient_codec_pill, 220, 0);
        lv_obj_set_style_border_width(ambient_codec_pill, 1, 0);
        lv_obj_set_style_border_color(ambient_codec_pill, lv_color_hex(active_palette.border_tint), 0);
        lv_obj_set_style_radius(ambient_codec_pill, 12, 0);
        lv_obj_set_style_pad_top(ambient_codec_pill, 4, 0);
        lv_obj_set_style_text_color(ambient_codec_pill, lv_color_hex(active_palette.accent_glow), 0);
        lv_label_set_long_mode(ambient_codec_pill, LV_LABEL_LONG_CLIP);
        lv_obj_remove_flag(ambient_codec_pill, LV_OBJ_FLAG_CLICKABLE);

        ambient_time_label = label(ambient_view, 372, 112, 96, 18, "00:00 / --:--",
                                   &lv_font_montserrat_12);
        lv_obj_set_style_text_color(ambient_time_label, lv_color_hex(UI_TEXT_SECONDARY), 0);
        lv_obj_set_style_text_align(ambient_time_label, LV_TEXT_ALIGN_RIGHT, 0);
        lv_label_set_long_mode(ambient_time_label, LV_LABEL_LONG_CLIP);
        lv_obj_remove_flag(ambient_time_label, LV_OBJ_FLAG_CLICKABLE);

        ambient_lyric_curr = label(ambient_view, 232, 144, 236, has_cjk ? 32 : 28,
                                   "", text_font);
        lv_obj_set_style_text_color(ambient_lyric_curr, lv_color_hex(active_palette.accent_glow), 0);
        lv_obj_remove_flag(ambient_lyric_curr, LV_OBJ_FLAG_CLICKABLE);

        ambient_lyric_next = label(ambient_view, 232, 180, 236, has_cjk ? 28 : 22,
                                   "", sub_text_font);
        lv_obj_set_style_text_color(ambient_lyric_next, lv_color_hex(UI_TEXT_MUTED), 0);
        lv_label_set_long_mode(ambient_lyric_next, LV_LABEL_LONG_CLIP);
        lv_obj_remove_flag(ambient_lyric_next, LV_OBJ_FLAG_CLICKABLE);
    }

    ambient_progress_bar = lv_bar_create(ambient_view);
    lv_obj_set_pos(ambient_progress_bar, 0, 269);
    lv_obj_set_size(ambient_progress_bar, DISPLAY_WIDTH, 3);
    lv_bar_set_range(ambient_progress_bar, 0, 1000);
    lv_bar_set_value(ambient_progress_bar, 0, LV_ANIM_OFF);
    lv_obj_set_style_radius(ambient_progress_bar, 0, LV_PART_MAIN);
    lv_obj_set_style_bg_color(ambient_progress_bar, lv_color_hex(UI_TRACK_GROOVE), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(ambient_progress_bar, 140, LV_PART_MAIN);
    lv_obj_set_style_radius(ambient_progress_bar, 0, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(ambient_progress_bar, lv_color_hex(active_palette.accent_deep),
                              LV_PART_INDICATOR);
    lv_obj_set_style_bg_grad_color(ambient_progress_bar, lv_color_hex(active_palette.accent_glow),
                                   LV_PART_INDICATOR);
    lv_obj_set_style_bg_grad_dir(ambient_progress_bar, LV_GRAD_DIR_HOR, LV_PART_INDICATOR);
    lv_obj_remove_flag(ambient_progress_bar, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(ambient_progress_bar, LV_OBJ_FLAG_SCROLLABLE);

    ambient_controls = lv_obj_create(ambient_view);
    lv_obj_set_pos(ambient_controls, 76, 216);
    lv_obj_set_size(ambient_controls, 328, 40);
    style_glass_panel(ambient_controls, 0x101C2AU, 0x09111BU, active_palette.border_tint, 20);
    lv_obj_set_style_bg_opa(ambient_controls, 225, 0);
    lv_obj_set_style_shadow_width(ambient_controls, 14, 0);
    lv_obj_set_style_shadow_color(ambient_controls, lv_color_hex(0x000000U), 0);
    lv_obj_set_style_shadow_opa(ambient_controls, 160, 0);
    lv_obj_add_flag(ambient_controls, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(ambient_controls, ambient_tap_event, LV_EVENT_CLICKED, NULL);
    lv_obj_add_flag(ambient_controls, LV_OBJ_FLAG_HIDDEN);

    ambient_prev_btn = button(ambient_controls, 12, 5, 68, 30, LV_SYMBOL_PREV,
                              ambient_control_event, NULL);
    ambient_play_btn = button(ambient_controls, 88, 5, 76, 30, LV_SYMBOL_PLAY,
                              ambient_control_event, NULL);
    ambient_next_btn = button(ambient_controls, 172, 5, 68, 30, LV_SYMBOL_NEXT,
                              ambient_control_event, NULL);
    ambient_exit_btn = button(ambient_controls, 248, 5, 68, 30, "Exit",
                              ambient_control_event, NULL);
    style_glass_button(ambient_prev_btn, &lv_font_montserrat_14, 15);
    style_glass_button(ambient_play_btn, &lv_font_montserrat_16, 15);
    style_glass_button(ambient_next_btn, &lv_font_montserrat_14, 15);
    style_glass_button(ambient_exit_btn, &lv_font_montserrat_12, 15);
    set_button_accent(ambient_play_btn, true);

    ambient_clock_corner = label(ambient_view, 312, 8, 156, 20, "", &latin_font_14);
    lv_obj_set_style_text_color(ambient_clock_corner, lv_color_hex(UI_TEXT_SECONDARY), 0);
    lv_obj_set_style_text_align(ambient_clock_corner, LV_TEXT_ALIGN_RIGHT, 0);
    lv_label_set_long_mode(ambient_clock_corner, LV_LABEL_LONG_CLIP);
    lv_obj_remove_flag(ambient_clock_corner, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(ambient_clock_corner, LV_OBJ_FLAG_HIDDEN);

    ambient_standby_group = lv_obj_create(ambient_view);
    lv_obj_set_pos(ambient_standby_group, 0, 0);
    lv_obj_set_size(ambient_standby_group, DISPLAY_WIDTH, DISPLAY_HEIGHT);
    lv_obj_set_style_pad_all(ambient_standby_group, 0, 0);
    lv_obj_set_style_border_width(ambient_standby_group, 0, 0);
    lv_obj_set_style_radius(ambient_standby_group, 0, 0);
    lv_obj_set_style_bg_opa(ambient_standby_group, LV_OPA_TRANSP, 0);
    lv_obj_remove_flag(ambient_standby_group, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(ambient_standby_group, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(ambient_standby_group, LV_OBJ_FLAG_HIDDEN);

    ambient_standby_lan = label(ambient_standby_group, 260, 10, 204, 18, "LAN off",
                                &lv_font_montserrat_12);
    lv_obj_set_style_text_color(ambient_standby_lan, lv_color_hex(UI_TEXT_MUTED), 0);
    lv_obj_set_style_text_align(ambient_standby_lan, LV_TEXT_ALIGN_RIGHT, 0);
    lv_label_set_long_mode(ambient_standby_lan, LV_LABEL_LONG_CLIP);
    lv_obj_remove_flag(ambient_standby_lan, LV_OBJ_FLAG_CLICKABLE);

    {
        static const int32_t digit_x[4] = { 94, 166, 256, 328 };
        static const struct {
            int32_t x;
            int32_t y;
            int32_t w;
            int32_t h;
        } seg_geom[7] = {
            {  8,  0, 42, 12 }, /* A */
            { 46,  8, 12, 36 }, /* B */
            { 46, 48, 12, 36 }, /* C */
            {  8, 80, 42, 12 }, /* D */
            {  0, 48, 12, 36 }, /* E */
            {  0,  8, 12, 36 }, /* F */
            {  8, 40, 42, 12 }  /* G */
        };
        uint32_t d;
        uint32_t s;
        for (d = 0U; d < 4U; ++d) {
            for (s = 0U; s < 7U; ++s) {
                lv_obj_t *seg = lv_obj_create(ambient_standby_group);
                lv_obj_set_pos(seg, digit_x[d] + seg_geom[s].x, 66 + seg_geom[s].y);
                lv_obj_set_size(seg, seg_geom[s].w, seg_geom[s].h);
                lv_obj_set_style_pad_all(seg, 0, 0);
                lv_obj_set_style_border_width(seg, 0, 0);
                lv_obj_set_style_radius(seg, 6, 0);
                lv_obj_set_style_bg_color(seg, lv_color_hex(0x162231U), 0);
                lv_obj_set_style_bg_opa(seg, 96, 0);
                lv_obj_remove_flag(seg, LV_OBJ_FLAG_CLICKABLE);
                lv_obj_remove_flag(seg, LV_OBJ_FLAG_SCROLLABLE);
                ambient_standby_segs[d][s] = seg;
            }
        }
        for (d = 0U; d < 2U; ++d) {
            lv_obj_t *dot = lv_obj_create(ambient_standby_group);
            lv_obj_set_pos(dot, 234, d == 0U ? 92 : 126);
            lv_obj_set_size(dot, 12, 12);
            lv_obj_set_style_pad_all(dot, 0, 0);
            lv_obj_set_style_border_width(dot, 0, 0);
            lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
            lv_obj_set_style_bg_color(dot, lv_color_hex(active_palette.accent_glow), 0);
            lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
            lv_obj_remove_flag(dot, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_remove_flag(dot, LV_OBJ_FLAG_SCROLLABLE);
            ambient_standby_colons[d] = dot;
        }
    }

    ambient_standby_date = label(ambient_standby_group, 40, 178, 400, 22, "",
                                 &lv_font_montserrat_16);
    lv_obj_set_style_text_color(ambient_standby_date, lv_color_hex(UI_TEXT_SECONDARY), 0);
    lv_obj_set_style_text_align(ambient_standby_date, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(ambient_standby_date, LV_LABEL_LONG_CLIP);
    lv_obj_remove_flag(ambient_standby_date, LV_OBJ_FLAG_CLICKABLE);

    ambient_standby_alarm = label(ambient_standby_group, 100, 208, 280, 26, "Alarm Off",
                                  &latin_font_14);
    lv_obj_set_style_text_color(ambient_standby_alarm, lv_color_hex(UI_TEXT_MUTED), 0);
    lv_obj_set_style_text_align(ambient_standby_alarm, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_bg_color(ambient_standby_alarm, lv_color_hex(UI_CARD_BOT), 0);
    lv_obj_set_style_bg_opa(ambient_standby_alarm, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(ambient_standby_alarm, 1, 0);
    lv_obj_set_style_border_color(ambient_standby_alarm, lv_color_hex(UI_BORDER_SUBTLE), 0);
    lv_obj_set_style_radius(ambient_standby_alarm, 13, 0);
    lv_obj_set_style_pad_top(ambient_standby_alarm, 4, 0);
    lv_label_set_long_mode(ambient_standby_alarm, LV_LABEL_LONG_CLIP);
    lv_obj_remove_flag(ambient_standby_alarm, LV_OBJ_FLAG_CLICKABLE);

    ambient_standby_hint = label(ambient_standby_group, 80, 246, 320, 18,
                                 "Tap to open library", &lv_font_montserrat_12);
    lv_obj_set_style_text_color(ambient_standby_hint, lv_color_hex(UI_TEXT_MUTED), 0);
    lv_obj_set_style_text_align(ambient_standby_hint, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(ambient_standby_hint, LV_LABEL_LONG_CLIP);
    lv_obj_remove_flag(ambient_standby_hint, LV_OBJ_FLAG_CLICKABLE);

    refresh_lan_badge(&net_summary);

    toast_pill = lv_obj_create(root);
    lv_obj_set_pos(toast_pill, 110, TOAST_Y_SHOWN);
    lv_obj_set_size(toast_pill, 260, 28);
    style_glass_panel(toast_pill, UI_CARD_TOP, UI_CARD_BOT, active_palette.accent, 14);
    lv_obj_set_style_bg_opa(toast_pill, 235, 0);
    lv_obj_set_style_shadow_width(toast_pill, 12, 0);
    lv_obj_set_style_shadow_color(toast_pill, lv_color_hex(0x000000U), 0);
    lv_obj_set_style_shadow_opa(toast_pill, 140, 0);
    lv_obj_remove_flag(toast_pill, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(toast_pill, LV_OBJ_FLAG_HIDDEN);

    toast_label = lv_label_create(toast_pill);
    lv_obj_set_width(toast_label, 244);
    lv_obj_set_style_text_font(toast_label,
                               diagnostics.font_result == FONT_PACK_OK ? sub_text_font : &lv_font_montserrat_14,
                               0);
    lv_obj_set_style_text_color(toast_label, lv_color_hex(UI_TEXT_PRIMARY), 0);
    lv_obj_set_style_text_align(toast_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(toast_label, LV_LABEL_LONG_CLIP);
    lv_label_set_text(toast_label, "");
    lv_obj_center(toast_label);

    alarm_banner = lv_obj_create(root);
    lv_obj_set_pos(alarm_banner, 24, 46);
    lv_obj_set_size(alarm_banner, 432, 64);
    lv_obj_set_style_pad_all(alarm_banner, 0, 0);
    lv_obj_set_style_radius(alarm_banner, 12, 0);
    lv_obj_set_style_bg_color(alarm_banner, lv_color_hex(0x26141CU), 0);
    lv_obj_set_style_bg_grad_dir(alarm_banner, LV_GRAD_DIR_NONE, 0);
    lv_obj_set_style_bg_opa(alarm_banner, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(alarm_banner, 2, 0);
    lv_obj_set_style_border_color(alarm_banner, lv_color_hex(UI_CORAL_BORDER), 0);
    lv_obj_set_style_shadow_width(alarm_banner, 0, 0);
    lv_obj_remove_flag(alarm_banner, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(alarm_banner, LV_OBJ_FLAG_HIDDEN);

    alarm_banner_title = label(alarm_banner, 14, 10, 216, 22, "ALARM 07:30",
                               &lv_font_montserrat_16);
    lv_obj_set_style_text_color(alarm_banner_title, lv_color_hex(UI_CORAL_TEXT), 0);
    lv_label_set_long_mode(alarm_banner_title, LV_LABEL_LONG_CLIP);
    lv_obj_remove_flag(alarm_banner_title, LV_OBJ_FLAG_CLICKABLE);

    alarm_banner_track = label(alarm_banner, 14, 34, 216, 20, "", sub_text_font);
    lv_obj_set_style_text_color(alarm_banner_track, lv_color_hex(UI_TEXT_PRIMARY), 0);
    lv_obj_remove_flag(alarm_banner_track, LV_OBJ_FLAG_CLICKABLE);

    alarm_snooze_btn = button(alarm_banner, 240, 14, 86, 36, "Snooze",
                              alarm_snooze_event, NULL);
    style_glass_button(alarm_snooze_btn, &lv_font_montserrat_14, 10);
    set_button_warm(alarm_snooze_btn, true);

    alarm_dismiss_btn = button(alarm_banner, 334, 14, 86, 36, "Dismiss",
                               alarm_dismiss_event, NULL);
    style_glass_button(alarm_dismiss_btn, &lv_font_montserrat_14, 10);
    set_button_alert(alarm_dismiss_btn, true);

    apply_dynamic_palette(NULL);
    apply_vis_mode();
    apply_audio_eq_view();
    apply_curtains();
    set_button_accent(mode_button, play_mode != PLAY_MODE_SEQUENTIAL);
    refresh_header_fav_button();
    update_tab_accents();

    boot_view = lv_obj_create(root);
    lv_obj_set_pos(boot_view, 0, 0);
    lv_obj_set_size(boot_view, DISPLAY_WIDTH, DISPLAY_HEIGHT);
    lv_obj_set_style_pad_all(boot_view, 0, 0);
    lv_obj_set_style_border_width(boot_view, 0, 0);
    lv_obj_set_style_radius(boot_view, 0, 0);
    lv_obj_set_style_bg_color(boot_view, lv_color_hex(0x101B27U), 0);
    lv_obj_remove_flag(boot_view, LV_OBJ_FLAG_SCROLLABLE);
    boot_vinyl = lv_image_create(boot_view);
    lv_obj_set_pos(boot_vinyl,
                   (int32_t)(DISPLAY_WIDTH / 2U - BOOT_SPLASH_VINYL_SIZE / 2U),
                   (int32_t)(86U - BOOT_SPLASH_VINYL_SIZE / 2U));
    lv_obj_set_size(boot_vinyl, BOOT_SPLASH_VINYL_SIZE, BOOT_SPLASH_VINYL_SIZE);
    if (boot_vinyl_pixels != NULL) {
        lv_image_set_src(boot_vinyl, &boot_vinyl_descriptor);
    }
    lv_image_set_pivot(boot_vinyl, (int32_t)(BOOT_SPLASH_VINYL_SIZE / 2U),
                       (int32_t)(BOOT_SPLASH_VINYL_SIZE / 2U));
    lv_image_set_rotation(boot_vinyl, 0);
    lv_image_set_antialias(boot_vinyl, false);
    boot_pulse = lv_obj_create(boot_view);
    lv_obj_set_style_bg_opa(boot_pulse, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(boot_pulse, 2, 0);
    lv_obj_set_style_border_color(boot_pulse, lv_color_hex(0x36DCC8U), 0);
    lv_obj_set_style_radius(boot_pulse, LV_RADIUS_CIRCLE, 0);
    lv_obj_remove_flag(boot_pulse, LV_OBJ_FLAG_SCROLLABLE);
    {
        lv_obj_t *boot_title = lv_label_create(boot_view);
        lv_obj_t *boot_subtitle = lv_label_create(boot_view);
        lv_obj_set_style_text_font(boot_title, &lv_font_montserrat_24, 0);
        lv_obj_set_style_text_color(boot_title, lv_color_hex(UI_TEXT_PRIMARY), 0);
        lv_obj_set_style_text_letter_space(boot_title, 5, 0);
        lv_label_set_text(boot_title, "SY-RTOS");
        lv_obj_align(boot_title, LV_ALIGN_TOP_MID, 0, 140);

        lv_obj_set_style_text_font(boot_subtitle, &lv_font_montserrat_12, 0);
        lv_obj_set_style_text_color(boot_subtitle, lv_color_hex(0x7DA2BAU), 0);
        lv_obj_set_style_text_letter_space(boot_subtitle, 3, 0);
        lv_label_set_text(boot_subtitle, "HI-FI DIGITAL AUDIO PLAYER");
        lv_obj_align(boot_subtitle, LV_ALIGN_TOP_MID, 0, 174);
    }
    boot_bar = lv_bar_create(boot_view);
    lv_obj_set_pos(boot_bar, (int32_t)(DISPLAY_WIDTH / 2U - 105U), 206);
    lv_obj_set_size(boot_bar, 210, 6);
    {
        lv_obj_t *boot_version = lv_label_create(boot_view);
        lv_obj_set_style_text_font(boot_version, &lv_font_montserrat_12, 0);
        lv_obj_set_style_text_color(boot_version, lv_color_hex(0x7DA2BAU), 0);
        lv_label_set_text_fmt(boot_version, "v%s", app_version_string());
        lv_obj_align(boot_version, LV_ALIGN_TOP_MID, 0, 222);
    }
    lv_bar_set_range(boot_bar, 0, 100);
    lv_obj_set_style_radius(boot_bar, 3, LV_PART_MAIN);
    lv_obj_set_style_bg_color(boot_bar, lv_color_hex(UI_TRACK_GROOVE), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(boot_bar, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(boot_bar, 3, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(boot_bar, lv_color_hex(0x168A96U), LV_PART_INDICATOR);
    lv_obj_set_style_bg_grad_color(boot_bar, lv_color_hex(0x36DCC8U), LV_PART_INDICATOR);
    lv_obj_set_style_bg_grad_dir(boot_bar, LV_GRAD_DIR_HOR, LV_PART_INDICATOR);
    ota_view = lv_obj_create(root);
    lv_obj_set_pos(ota_view, 0, 0);
    lv_obj_set_size(ota_view, DISPLAY_WIDTH, DISPLAY_HEIGHT);
    lv_obj_set_style_pad_all(ota_view, 0, 0);
    lv_obj_set_style_border_width(ota_view, 0, 0);
    lv_obj_set_style_radius(ota_view, 0, 0);
    lv_obj_set_style_bg_color(ota_view, lv_color_hex(UI_BG_DEEP), 0);
    lv_obj_set_style_bg_grad_dir(ota_view, LV_GRAD_DIR_NONE, 0);
    lv_obj_set_style_bg_opa(ota_view, LV_OPA_COVER, 0);
    lv_obj_set_style_text_font(ota_view, &lv_font_montserrat_14, 0);
    lv_obj_remove_flag(ota_view, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(ota_view, LV_OBJ_FLAG_HIDDEN);

    ota_card = lv_obj_create(ota_view);
    lv_obj_set_pos(ota_card, 40, 44);
    lv_obj_set_size(ota_card, 400, 184);
    lv_obj_set_style_pad_all(ota_card, 0, 0);
    lv_obj_set_style_radius(ota_card, 12, 0);
    lv_obj_set_style_bg_color(ota_card, lv_color_hex(UI_CARD_BOT), 0);
    lv_obj_set_style_bg_grad_dir(ota_card, LV_GRAD_DIR_NONE, 0);
    lv_obj_set_style_bg_opa(ota_card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(ota_card, 1, 0);
    lv_obj_set_style_border_color(ota_card, lv_color_hex(UI_BORDER_SUBTLE), 0);
    lv_obj_set_style_shadow_width(ota_card, 0, 0);
    lv_obj_remove_flag(ota_card, LV_OBJ_FLAG_SCROLLABLE);

    ota_title_label = lv_label_create(ota_card);
    lv_obj_set_pos(ota_title_label, 20, 20);
    lv_obj_set_size(ota_title_label, 360, 28);
    lv_obj_set_style_text_font(ota_title_label, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(ota_title_label, lv_color_hex(UI_TEXT_PRIMARY), 0);
    lv_obj_set_style_text_align(ota_title_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(ota_title_label, LV_LABEL_LONG_CLIP);
    lv_label_set_text(ota_title_label, "LAN Firmware Update");

    ota_status_label = lv_label_create(ota_card);
    lv_obj_set_pos(ota_status_label, 20, 58);
    lv_obj_set_size(ota_status_label, 360, 22);
    lv_obj_set_style_text_font(ota_status_label, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(ota_status_label, lv_color_hex(0x7EDCE8U), 0);
    lv_obj_set_style_text_align(ota_status_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(ota_status_label, LV_LABEL_LONG_CLIP);
    lv_label_set_text(ota_status_label, "Updating...");

    ota_bar = lv_bar_create(ota_card);
    lv_obj_set_pos(ota_bar, 28, 92);
    lv_obj_set_size(ota_bar, 344, 14);
    lv_bar_set_range(ota_bar, 0, 100);
    lv_bar_set_value(ota_bar, 0, LV_ANIM_OFF);
    lv_obj_set_style_radius(ota_bar, 7, LV_PART_MAIN);
    lv_obj_set_style_bg_color(ota_bar, lv_color_hex(UI_TRACK_GROOVE), LV_PART_MAIN);
    lv_obj_set_style_bg_grad_dir(ota_bar, LV_GRAD_DIR_NONE, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(ota_bar, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(ota_bar, 7, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(ota_bar, lv_color_hex(0x36DCC8U), LV_PART_INDICATOR);
    lv_obj_set_style_bg_grad_dir(ota_bar, LV_GRAD_DIR_NONE, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(ota_bar, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_remove_flag(ota_bar, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(ota_bar, LV_OBJ_FLAG_SCROLLABLE);

    ota_bytes_label = lv_label_create(ota_card);
    lv_obj_set_pos(ota_bytes_label, 20, 118);
    lv_obj_set_size(ota_bytes_label, 360, 22);
    lv_obj_set_style_text_font(ota_bytes_label, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(ota_bytes_label, lv_color_hex(UI_TEXT_PRIMARY), 0);
    lv_obj_set_style_text_align(ota_bytes_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(ota_bytes_label, LV_LABEL_LONG_CLIP);
    lv_label_set_text(ota_bytes_label, "0%  (0 B)");

    ota_hint_label = lv_label_create(ota_card);
    lv_obj_set_pos(ota_hint_label, 20, 148);
    lv_obj_set_size(ota_hint_label, 360, 18);
    lv_obj_set_style_text_font(ota_hint_label, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(ota_hint_label, lv_color_hex(UI_TEXT_MUTED), 0);
    lv_obj_set_style_text_align(ota_hint_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(ota_hint_label, LV_LABEL_LONG_CLIP);
    lv_label_set_text(ota_hint_label, "Do not power off while updating");

    boot_started_ms = lv_tick_get();
    last_activity_ms = boot_started_ms;
    last_boot_angle = 0U;
    boot_active = true;

    show_screen(SCREEN_LIBRARY);
    initialized = true;
    update(0U);
    flush_pending_persistence();
    {
        DisplayDiagnostics disp;
        display_get_diagnostics(&disp);
        diagnostics.dma2d_ops = disp.dma2d_ops;
        diagnostics.vsync_waits = disp.vsync_waits;
    }
    return true;
}

static void animate_cover_slide_in(int32_t from_x)
{
    if (cover == NULL || active_curtain != CURTAIN_NONE) {
        return;
    }
    lv_anim_delete(cover, anim_set_x);
    lv_obj_set_x(cover, from_x);
    start_eased_anim(cover, anim_set_x, from_x, COVER_X_BASE,
                     COVER_SWIPE_ANIM_MS, NULL);
}

static void process_pending_gestures(void)
{
    if (boot_active) {
        pending_gesture_event = UI_GESTURE_NONE;
        pending_edge_vol_delta = 0;
        pending_long_press_fav_hash = 0ULL;
        edge_vol_active = false;
        return;
    }

    if (pending_long_press_fav_hash != 0ULL) {
        uint64_t hash = pending_long_press_fav_hash;
        pending_long_press_fav_hash = 0ULL;
        if (active_screen == SCREEN_LIBRARY) {
            toggle_favorite_by_hash(hash);
        }
    }

    if (pending_edge_vol_delta != 0) {
        PlayerDiagnostics snap;
        PlayerControlResult result;
        int32_t base_vol;
        int32_t next_vol;
        char vol_msg[24];

        player_get_diagnostics(&snap);
        if (edge_vol_active && !gesture_tracker.dragging_edge_vol &&
            ((int32_t)snap.volume == edge_vol_target ||
             (int32_t)(lv_tick_get() - edge_vol_settle_deadline_ms) >= 0)) {
            edge_vol_active = false;
        }
        base_vol = edge_vol_active ? edge_vol_target : (int32_t)snap.volume;
        next_vol = base_vol + pending_edge_vol_delta;
        pending_edge_vol_delta = 0;
        if (next_vol < 0) next_vol = 0;
        if (next_vol > 100) next_vol = 100;

        result = player_request(PLAYER_COMMAND_VOLUME, NULL, (uint32_t)next_vol);
        if (result == PLAYER_CONTROL_OK) {
            alarm_clock_on_manual_volume(&alarm_clock);
            alarm_pending_restore_vol = false;
            edge_vol_active = true;
            edge_vol_target = next_vol;
            edge_vol_settle_deadline_ms = lv_tick_get() + EDGE_VOL_SETTLE_MS;
            persist_state.volume = (uint8_t)next_vol;
            sleep_timer_update_base_volume(&sleep_timer, (uint8_t)next_vol);
            persist_dirty_bkp = true;
            (void)snprintf(vol_msg, sizeof vol_msg, "Vol %ld%%", (long)next_vol);
            show_toast(vol_msg, next_vol, TOAST_DEFAULT_MS);
        } else {
            notify_result(result);
        }
    }

    if (pending_gesture_event != UI_GESTURE_NONE) {
        UiGestureEvent ev = pending_gesture_event;
        pending_gesture_event = UI_GESTURE_NONE;

        if (active_screen == SCREEN_AMBIENT) {
            if (ev == UI_GESTURE_SWIPE_LEFT) {
                if (can_step_next()) {
                    step_next_track();
                }
            } else if (ev == UI_GESTURE_SWIPE_RIGHT) {
                if (can_step_prev()) {
                    step_previous_track();
                }
            } else if (ev == UI_GESTURE_SWIPE_UP) {
                show_screen(SCREEN_NOW);
            }
        } else if (active_screen == SCREEN_NOW &&
                   pending_gesture_start_y >= NOW_UPPER_DECK_MIN_Y &&
                   pending_gesture_start_y <= NOW_UPPER_DECK_MAX_Y) {
            if (ev == UI_GESTURE_SWIPE_LEFT) {
                if (can_step_next()) {
                    step_next_track();
                    animate_cover_slide_in(COVER_X_SWIPE_LEFT);
                }
            } else if (ev == UI_GESTURE_SWIPE_RIGHT) {
                if (can_step_prev()) {
                    step_previous_track();
                    animate_cover_slide_in(COVER_X_SWIPE_RIGHT);
                }
            } else if (ev == UI_GESTURE_SWIPE_DOWN) {
                if (active_curtain == CURTAIN_NONE) {
                    active_curtain = CURTAIN_LYRICS;
                } else if (active_curtain == CURTAIN_LYRICS) {
                    active_curtain = CURTAIN_VIS;
                } else if (active_curtain == CURTAIN_VIS) {
                    active_curtain = CURTAIN_AUDIO;
                } else {
                    active_curtain = CURTAIN_LYRICS;
                }
                apply_curtains();
            } else if (ev == UI_GESTURE_SWIPE_UP) {
                if (active_curtain != CURTAIN_NONE) {
                    active_curtain = CURTAIN_NONE;
                    apply_curtains();
                }
            }
        }
    }
}

static void apply_ota_widgets(const PlayerUiOtaState *req)
{
    char bytes_buf[48];
    uint8_t pct = req->percent > 100U ? 100U : req->percent;
    const char *status_text = req->status[0] != '\0' ? req->status : "Updating...";
    if (ota_drawn_valid &&
        ota_drawn.percent == pct &&
        ota_drawn.received_bytes == req->received_bytes &&
        ota_drawn.total_bytes == req->total_bytes &&
        strcmp(ota_drawn.status, req->status) == 0) {
        return;
    }
    ota_drawn = *req;
    ota_drawn.percent = pct;
    ota_drawn_valid = true;
    if (ota_bar != NULL) {
        lv_bar_set_value(ota_bar, (int32_t)pct, LV_ANIM_OFF);
    }
    if (ota_status_label != NULL) {
        set_text(ota_status_label, status_text);
    }
    if (ota_bytes_label != NULL) {
        if (req->total_bytes > 0U) {
            (void)snprintf(bytes_buf, sizeof bytes_buf, "%u%%  (%lu / %lu B)",
                           (unsigned)pct,
                           (unsigned long)req->received_bytes,
                           (unsigned long)req->total_bytes);
        } else {
            (void)snprintf(bytes_buf, sizeof bytes_buf, "%u%%  (%lu B)",
                           (unsigned)pct,
                           (unsigned long)req->received_bytes);
        }
        set_text(ota_bytes_label, bytes_buf);
    }
}

void player_ui_step(uint32_t elapsed_ms)
{
    uint32_t frame_ms;
    DisplayDiagnostics disp;
    PlayerUiOtaState ota_req;
    UiCritState crit;
    assert(initialized);
    last_step_ms = os_time_ms();
    lv_tick_inc(elapsed_ms);

    crit = ui_crit_enter();
    ota_req = ota_requested;
    ui_crit_exit(crit);

    if (ota_req.active) {
        {
            PlayerDiagnostics snap;
            PlayerLibrary lib_snap;
            uint8_t cur_vol;
            AlarmState prev_alarm_state;
            AlarmAction sup_act;
            (void)process_pending_remote_alarm_hooks();
            player_get_diagnostics(&snap);
            player_get_library(&lib_snap);
            cur_vol = (sleep_timer_is_fading(&sleep_timer) || volume_restore_pending)
                      ? persist_state.volume
                      : (edge_vol_active ? (uint8_t)edge_vol_target : (uint8_t)snap.volume);
            prev_alarm_state = alarm_clock_state(&alarm_clock);
            sup_act = alarm_clock_tick(&alarm_clock, 0U, clock_summary.utc_epoch,
                                       clock_summary.year, clock_summary.month, clock_summary.day,
                                       clock_summary.hour, clock_summary.minute, clock_summary.weekday,
                                       clock_summary.valid, true, cur_vol, snap.muted);
            if (sup_act.kind != ALARM_ACTION_NONE || sup_act.restore_audio) {
                execute_alarm_action(&sup_act, &snap, &lib_snap);
            } else {
                if (prev_alarm_state != ALARM_STATE_IDLE &&
                    alarm_clock_state(&alarm_clock) == ALARM_STATE_IDLE) {
                    alarm_pending_pause = false;
                    alarm_track_index = -1;
                    alarm_banner_track_buf[0] = '\0';
                    restore_alarm_resume_snapshot();
                    refresh_alarm_snapshot();
                }
                (void)retry_pending_alarm_commands(&snap);
            }
            if (drawn_alarm_banner_visible) {
                drawn_alarm_banner_visible = false;
                set_obj_visible(alarm_banner, false);
            }
        }
        if (!ota_ui_active) {
            ota_return_screen = active_screen;
            if (boot_active) {
                boot_active = false;
                if (boot_view != NULL) {
                    lv_obj_add_flag(boot_view, LV_OBJ_FLAG_HIDDEN);
                }
                release_boot_vinyl();
            }
            hide_toast_immediate();
            hide_ambient_controls_immediate();
            palette_anim_active = false;
            if (hero_card != NULL) lv_anim_delete(hero_card, NULL);
            if (cover != NULL) lv_anim_delete(cover, NULL);
            if (vis_curtain != NULL) lv_anim_delete(vis_curtain, NULL);
            if (audio_curtain != NULL) lv_anim_delete(audio_curtain, NULL);
            if (lyrics_curtain != NULL) lv_anim_delete(lyrics_curtain, NULL);
            if (ambient_cover != NULL) lv_anim_delete(ambient_cover, NULL);
            reset_gesture_state();
            if (touch_indev != NULL) {
                lv_indev_reset(touch_indev, NULL);
                lv_indev_enable(touch_indev, false);
            }
            screen_fade_state = SCREEN_FADE_IDLE;
            set_layer0_alpha(SCREEN_ALPHA_FULL);
            set_backlight_enabled(true);
            swallow_wake_touch = false;
            last_activity_ms = lv_tick_get();
            ota_ui_active = true;
            ota_drawn_valid = false;
            show_screen(SCREEN_OTA);
            apply_ota_widgets(&ota_req);
            lv_refr_now(NULL);
            last_lvgl_wait_ms = 14U;
            display_qspi_set_ota_quiesced(true);
            crit = ui_crit_enter();
            ota_ui_quiesced = true;
            ui_crit_exit(crit);
        } else {
            set_layer0_alpha(SCREEN_ALPHA_FULL);
            set_backlight_enabled(true);
            last_activity_ms = lv_tick_get();
            apply_ota_widgets(&ota_req);
            last_lvgl_wait_ms = lv_timer_handler();
        }
        frame_ms = os_time_ms() - last_step_ms;
        if (frame_ms > diagnostics.max_frame_ms) {
            diagnostics.max_frame_ms = frame_ms;
        }
        if (frame_ms_samples >= 64U) {
            frame_ms_sum = 0ULL;
            frame_ms_samples = 0U;
        }
        frame_ms_sum += frame_ms;
        frame_ms_samples++;
        diagnostics.avg_frame_ms = (uint32_t)(frame_ms_sum / frame_ms_samples);
        display_get_diagnostics(&disp);
        diagnostics.dma2d_ops = disp.dma2d_ops;
        diagnostics.vsync_waits = disp.vsync_waits;
        diagnostics.frames++;
        return;
    }

    if (ota_ui_active) {
        crit = ui_crit_enter();
        ota_ui_quiesced = false;
        ui_crit_exit(crit);
        display_qspi_set_ota_quiesced(false);
        if (touch_indev != NULL) {
            lv_indev_enable(touch_indev, true);
        }
        ota_ui_active = false;
        ota_drawn_valid = false;
        last_activity_ms = lv_tick_get();
        show_screen(ota_return_screen);
    }

    last_lvgl_wait_ms = lv_timer_handler();
    process_pending_gestures();
    poll_user_button();
    if (sleep_timer.mode != SLEEP_TIMER_OFF) {
        PlayerDiagnostics snap;
        uint8_t target_vol = 0U;
        SleepTimerAction action;
        player_get_diagnostics(&snap);
        action = sleep_timer_tick(&sleep_timer, elapsed_ms, snap.state == PLAYER_PLAYING, &target_vol);
        if (action == SLEEP_ACTION_SET_VOLUME) {
            edge_vol_active = false;
            (void)player_request(PLAYER_COMMAND_VOLUME, NULL, target_vol);
        } else if (action == SLEEP_ACTION_STOP_AND_SLEEP) {
            edge_vol_active = false;
            persist_state.volume = target_vol;
            volume_restore_pending = true;
            (void)player_request(PLAYER_COMMAND_STOP, NULL, 0U);
            persist_dirty_bkp = true;
            persist_dirty_flash = true;
            start_screen_dim(lv_tick_get());
        }
    }
    update(elapsed_ms);
    frame_ms = os_time_ms() - last_step_ms;
    if (frame_ms > diagnostics.max_frame_ms) {
        diagnostics.max_frame_ms = frame_ms;
    }
    if (frame_ms_samples >= 64U) {
        frame_ms_sum = 0ULL;
        frame_ms_samples = 0U;
    }
    frame_ms_sum += frame_ms;
    frame_ms_samples++;
    diagnostics.avg_frame_ms = (uint32_t)(frame_ms_sum / frame_ms_samples);
    flush_pending_persistence();
    display_get_diagnostics(&disp);
    diagnostics.dma2d_ops = disp.dma2d_ops;
    diagnostics.vsync_waits = disp.vsync_waits;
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
        uint32_t vsync_before = diagnostics.vsync_waits;
        uint32_t frame_ms;
        uint32_t delay_ms;
        player_ui_step(now - previous);
        previous = last_step_ms;
        frame_ms = os_time_ms() - last_step_ms;
        if (diagnostics.vsync_waits != vsync_before) {
            if (frame_ms >= 14U) {
                continue;
            }
            os_delay_ms(14U - frame_ms);
            continue;
        }
        delay_ms = last_lvgl_wait_ms;
        if (delay_ms < 1U) {
            delay_ms = 1U;
        } else if (delay_ms > 14U) {
            delay_ms = 14U;
        }
        os_delay_ms(delay_ms);
    }
}

void player_ui_get_diagnostics(PlayerUiDiagnostics *snapshot)
{
    assert(snapshot != NULL);
    *snapshot = diagnostics;
}

bool player_ui_request_action(PlayerUiActionKind kind, uint32_t value)
{
    UiCritState state;
    bool accepted = false;
    if (!initialized ||
        (unsigned int)kind < (unsigned int)PLAYER_UI_ACTION_TAB ||
        (unsigned int)kind > (unsigned int)PLAYER_UI_ACTION_ALARM_DISMISS) {
        return false;
    }
    if (kind == PLAYER_UI_ACTION_TAB && value >= UI_LIST_BROWSER_TABS) {
        return false;
    }
    if (kind == PLAYER_UI_ACTION_FORMAT && value >= (uint32_t)AUDIO_FORMAT_COUNT) {
        return false;
    }
    if (kind == PLAYER_UI_ACTION_FILTER && value >= (uint32_t)UI_FORMAT_FILTER_COUNT) {
        return false;
    }
    if (kind == PLAYER_UI_ACTION_PLAY_MODE && value >= 4U) {
        return false;
    }
    if (kind == PLAYER_UI_ACTION_SCREEN &&
        value != (uint32_t)PLAYER_UI_SCREEN_LIBRARY &&
        value != (uint32_t)PLAYER_UI_SCREEN_NOW &&
        value != (uint32_t)PLAYER_UI_SCREEN_STATS &&
        value != (uint32_t)PLAYER_UI_SCREEN_AMBIENT) {
        return false;
    }
    state = ui_crit_enter();
    if (ui_actions_enabled && ui_action_count < UI_ACTION_QUEUE_CAPACITY) {
        ui_action_queue[ui_action_tail].kind = kind;
        ui_action_queue[ui_action_tail].value = value;
        ui_action_tail = (uint8_t)((ui_action_tail + 1U) % UI_ACTION_QUEUE_CAPACITY);
        ui_action_count++;
        accepted = true;
    }
    ui_crit_exit(state);
    return accepted;
}

void player_ui_get_browse_state(PlayerUiBrowseState *snapshot)
{
    UiCritState state;
    if (snapshot == NULL) {
        return;
    }
    state = ui_crit_enter();
    *snapshot = browse_state_snapshot;
    ui_crit_exit(state);
}

void player_ui_set_ota_state(const PlayerUiOtaState *state)
{
    UiCritState crit;
    PlayerUiOtaState copy;
    if (state == NULL) {
        memset(&copy, 0, sizeof copy);
    } else {
        copy = *state;
        copy.status[sizeof copy.status - 1U] = '\0';
        if (copy.percent > 100U) {
            copy.percent = 100U;
        }
    }
    crit = ui_crit_enter();
    ota_requested = copy;
    ui_crit_exit(crit);
}

bool player_ui_is_ota_quiesced(void)
{
    bool quiesced;
    UiCritState crit = ui_crit_enter();
    quiesced = ota_ui_quiesced;
    ui_crit_exit(crit);
    return quiesced;
}

void player_ui_set_net_summary(const PlayerUiNetSummary *summary)
{
    UiCritState crit;
    PlayerUiNetSummary copy;
    if (summary == NULL) {
        memset(&copy, 0, sizeof copy);
    } else {
        copy = *summary;
        copy.ip[sizeof copy.ip - 1U] = '\0';
        copy.state[sizeof copy.state - 1U] = '\0';
    }
    crit = ui_crit_enter();
    if (memcmp(&net_summary, &copy, sizeof copy) != 0) {
        net_summary = copy;
        net_summary_dirty = true;
    }
    ui_crit_exit(crit);
}

void player_ui_set_net_audio_summary(const PlayerUiNetAudioSummary *summary)
{
    UiCritState crit;
    PlayerUiNetAudioSummary copy;
    if (summary == NULL) {
        memset(&copy, 0, sizeof copy);
    } else {
        copy = *summary;
        if (copy.fill_pct > 100U) {
            copy.fill_pct = 100U;
        }
        copy.title[sizeof copy.title - 1U] = '\0';
        copy.subtitle[sizeof copy.subtitle - 1U] = '\0';
        copy.badge[sizeof copy.badge - 1U] = '\0';
    }
    crit = ui_crit_enter();
    if (memcmp(&net_audio_summary_req, &copy, sizeof copy) != 0) {
        net_audio_summary_req = copy;
        net_audio_summary_dirty = true;
    }
    ui_crit_exit(crit);
}

void player_ui_set_clock_summary(const PlayerUiClockSummary *summary)
{
    UiCritState crit;
    PlayerUiClockSummary copy;
    if (summary == NULL) {
        memset(&copy, 0, sizeof copy);
    } else {
        copy = *summary;
        copy.sntp_state[sizeof copy.sntp_state - 1U] = '\0';
    }
    crit = ui_crit_enter();
    if (memcmp(&clock_summary_req, &copy, sizeof copy) != 0) {
        clock_summary_req = copy;
        clock_summary_dirty = true;
    }
    ui_crit_exit(crit);
}

void player_ui_get_alarm_snapshot(PlayerUiAlarmSnapshot *out)
{
    UiCritState crit;
    if (out == NULL) {
        return;
    }
    crit = ui_crit_enter();
    *out = alarm_snapshot;
    ui_crit_exit(crit);
}

bool player_ui_set_alarm_config(const AlarmConfig *cfg)
{
    UiCritState crit;
    if (!initialized || !alarm_clock_config_valid(cfg)) {
        return false;
    }
    crit = ui_crit_enter();
    pending_alarm_cfg = *cfg;
    pending_alarm_cfg_valid = true;
    ui_crit_exit(crit);
    return true;
}

bool player_ui_set_time_prefs(bool set_tz, int16_t tz_offset_min, bool set_ntp, uint32_t ntp_server_ip)
{
    UiCritState crit;
    if (!initialized) {
        return false;
    }
    if (set_tz && (tz_offset_min < PERSIST_MIN_TZ_MIN || tz_offset_min > PERSIST_MAX_TZ_MIN)) {
        return false;
    }
    crit = ui_crit_enter();
    if (set_tz) {
        pending_time_set_tz = true;
        pending_time_tz_offset_min = tz_offset_min;
    }
    if (set_ntp) {
        pending_time_set_ntp = true;
        pending_time_ntp_server_ip = ntp_server_ip;
    }
    ui_crit_exit(crit);
    return true;
}

void player_ui_get_track_summary(PlayerUiTrackSummary *out)
{
    UiCritState crit;
    if (out == NULL) {
        return;
    }
    crit = ui_crit_enter();
    *out = track_summary_snapshot;
    ui_crit_exit(crit);
}

bool player_ui_is_track_favorite(uint64_t path_hash)
{
    UiCritState crit;
    uint16_t i;
    bool found = false;
    if (path_hash == 0ULL) {
        return false;
    }
    crit = ui_crit_enter();
    for (i = 0U; i < fav_count_snapshot; ++i) {
        if (fav_hashes_snapshot[i] == path_hash) {
            found = true;
            break;
        }
    }
    ui_crit_exit(crit);
    return found;
}

void player_ui_notify_remote_transport(bool stopping)
{
    UiCritState crit;
    if (!initialized) {
        return;
    }
    crit = ui_crit_enter();
    if (stopping) {
        pending_remote_transport_stop = true;
        pending_remote_transport_other = false;
    } else {
        pending_remote_transport_other = true;
        pending_remote_transport_stop = false;
    }
    ui_crit_exit(crit);
}

void player_ui_notify_remote_volume(void)
{
    UiCritState crit;
    if (!initialized) {
        return;
    }
    crit = ui_crit_enter();
    pending_remote_volume = true;
    ui_crit_exit(crit);
}
