#ifndef PLAYER_UI_H
#define PLAYER_UI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "decoders/audio_format.h"
#include "alarm_clock.h"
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
    PLAYER_UI_ACTION_PLAY_ROW,
    PLAYER_UI_ACTION_NEXT,
    PLAYER_UI_ACTION_PREV,
    PLAYER_UI_ACTION_PLAY_MODE,
    PLAYER_UI_ACTION_TOGGLE_FAV,
    PLAYER_UI_ACTION_SCREEN,
    PLAYER_UI_ACTION_ALARM_SNOOZE,
    PLAYER_UI_ACTION_ALARM_DISMISS
} PlayerUiActionKind;

typedef enum {
    PLAYER_UI_SCREEN_LIBRARY = 0,
    PLAYER_UI_SCREEN_NOW,
    PLAYER_UI_SCREEN_STATS,
    PLAYER_UI_SCREEN_USB,
    PLAYER_UI_SCREEN_AMBIENT,
    PLAYER_UI_SCREEN_BOOT,
    PLAYER_UI_SCREEN_OTA
} PlayerUiScreenId;

typedef struct {
    bool active;
    uint8_t percent;
    uint32_t received_bytes;
    uint32_t total_bytes;
    char status[48];
} PlayerUiOtaState;

typedef struct {
    bool link_up;
    uint32_t speed_mbps;
    char ip[20];
    char state[16];
} PlayerUiNetSummary;

typedef enum {
    PLAYER_UI_NET_AUDIO_IDLE = 0,
    PLAYER_UI_NET_AUDIO_UDP = 1,
    PLAYER_UI_NET_AUDIO_WS = 2,
    PLAYER_UI_NET_AUDIO_RADIO = 3
} PlayerUiNetAudioMode;

typedef struct {
    uint8_t mode;
    uint32_t sample_rate;
    uint8_t fill_pct;
    char title[96];
    char subtitle[64];
    char badge[8];
} PlayerUiNetAudioSummary;

typedef struct {
    bool valid;
    uint32_t utc_epoch;
    uint16_t year;
    uint8_t month;
    uint8_t day;
    uint8_t hour;
    uint8_t minute;
    uint8_t second;
    uint8_t weekday;
    int16_t tz_offset_min;
    char sntp_state[12];
} PlayerUiClockSummary;

typedef struct {
    bool enabled;
    uint8_t hour;
    uint8_t minute;
    uint8_t repeat;
    uint8_t source;
    uint8_t volume;
    uint16_t track_index;
    uint8_t state; /* AlarmState */
    int16_t tz_offset_min;
    uint32_t ntp_server_ip;
} PlayerUiAlarmSnapshot;

typedef struct {
    uint8_t play_mode;
    bool is_favorite;
    int32_t track_index;
    char title[128];
    char artist[128];
    char album[128];
} PlayerUiTrackSummary;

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
void player_ui_set_ota_state(const PlayerUiOtaState *state);
bool player_ui_is_ota_quiesced(void);
void player_ui_set_net_summary(const PlayerUiNetSummary *summary);
void player_ui_set_net_audio_summary(const PlayerUiNetAudioSummary *summary);
void player_ui_set_clock_summary(const PlayerUiClockSummary *summary);
void player_ui_get_alarm_snapshot(PlayerUiAlarmSnapshot *out);
bool player_ui_set_alarm_config(const AlarmConfig *cfg);
bool player_ui_set_time_prefs(bool set_tz, int16_t tz_offset_min, bool set_ntp, uint32_t ntp_server_ip);
void player_ui_get_track_summary(PlayerUiTrackSummary *out);
bool player_ui_is_track_favorite(uint64_t path_hash);
void player_ui_notify_remote_transport(bool stopping);
void player_ui_notify_remote_volume(void);
BOARD_NORETURN void player_ui_assert_fault(void);
BOARD_NORETURN void player_ui_assert_at(const char *file, uint32_t line);

#endif
