#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#endif
#include "alarm_clock.h"
#include "app_version.h"
#include "calendar_time.h"
#include "console.h"
#include "display.h"
#include "net_service.h"
#include "player.h"
#include "player_ui.h"
#include "rtc_clock.h"
#include "uart_cmd.h"

static char tx_buf[4096];
static size_t tx_len;
static uint8_t rx_buf[1024];
static size_t rx_head;
static size_t rx_tail;

static PlayerDiagnostics fake_player;
static PlayerLibrary fake_library;
static ConsoleDiagnostics fake_console;
static NetServiceDiagnostics fake_net;
static NetServiceAudioStatus fake_audio_status;
static NetServiceSdStatus fake_sd_status;
static uint32_t audio_enable_calls;
static bool last_audio_enabled;
static uint32_t audio_stop_calls;
static uint32_t radio_play_calls;
static char last_radio_url[256];
static bool next_radio_play_ok;
static const char *next_radio_play_err;
static bool fake_backlight;
static PlayerControlResult next_request_result;
static PlayerControlResult next_scan_result;
static PlayerCommand last_command;
static char last_path[PLAYER_PATH_CAPACITY];
static uint32_t last_value;
static uint32_t request_calls;
static uint32_t scan_calls;
static PlayerUiBrowseState fake_browse;
static bool next_ui_action_ok;
static uint32_t ui_action_calls;
static PlayerUiActionKind last_ui_action_kind;
static uint32_t last_ui_action_value;
static bool use_extended_tracks;

static RtcClockDiagnostics fake_rtc_diag;
static uint32_t fake_rtc_epoch;
static bool fake_rtc_set_ok;
static uint32_t rtc_set_calls;
static uint32_t last_rtc_set_epoch;
static RtcTimeSource last_rtc_set_src;

static PlayerUiAlarmSnapshot fake_alarm_snap;
static bool next_alarm_set_ok;
static uint32_t alarm_set_calls;
static AlarmConfig last_alarm_cfg;
static uint32_t remote_transport_calls;
static bool last_remote_transport_stopping;
static uint32_t remote_volume_calls;

static bool next_time_prefs_ok;
static uint32_t time_prefs_calls;
static bool last_prefs_set_tz;
static int16_t last_prefs_tz;
static bool last_prefs_set_ntp;
static uint32_t last_prefs_ntp;

static uint32_t time_sync_calls;
static uint32_t manual_time_calls;
static uint32_t pending_ntp_calls;
static uint32_t last_pending_ntp_ip;
static uint32_t time_call_seq;
static uint32_t time_prefs_seq;
static uint32_t pending_ntp_seq;
static uint32_t time_sync_seq;

static const char *const fake_tracks[3] = {
    "demo.mp3",
    "dir/second track.mp3",
    "music/third.wav"
};

static const char *const extended_tracks[6] = {
    "0:/Lossless/a.flac",
    "0:/Lossless/b.flac",
    "0:/Lossless/c.ape",
    "0:/Apple/d.m4a",
    "0:/Pop/e.mp3",
    "0:/Pop/f.wav"
};

static void reset_env(void)
{
    tx_len = 0U;
    tx_buf[0] = '\0';
    rx_head = 0U;
    rx_tail = 0U;
    memset(&fake_player, 0, sizeof fake_player);
    fake_player.state = PLAYER_PLAYING;
    fake_player.generation = 4U;
    fake_player.volume = 40U;
    fake_player.eq_preset = AUDIO_EQ_BASS;
    fake_player.output_route = AUDIO_ROUTE_HEADPHONE;
    fake_player.muted = false;
    fake_player.sample_rate = 48000U;
    fake_player.consumed_frames = 96000ULL;
    fake_player.duration_ms = 180000U;
    fake_player.seekable = true;
    fake_player.codec = TRACK_CODEC_MP3;
    memset(&fake_library, 0, sizeof fake_library);
    fake_library.status = LIBRARY_READY;
    fake_library.count = 3U;
    memset(&fake_console, 0, sizeof fake_console);
    fake_console.ready = true;
    fake_console.rx_bytes = 42U;
    fake_console.rx_overflows = 1U;
    fake_console.rx_errors = 2U;
    memset(&fake_net, 0, sizeof fake_net);
    fake_net.eth_ready = true;
    fake_net.link_up = true;
    fake_net.speed_mbps = 100U;
    fake_net.ip = 0xC0A8012AU; /* 192.168.1.42 */
    fake_net.mask = 0xFFFFFF00U;
    fake_net.gw = 0xC0A80101U;
    fake_net.mac[0] = 0x02U;
    fake_net.mac[1] = 0x11U;
    fake_net.mac[2] = 0x22U;
    fake_net.mac[3] = 0x33U;
    fake_net.mac[4] = 0x44U;
    fake_net.mac[5] = 0x55U;
    fake_net.dhcp_state = "BOUND";
    fake_net.ota_state = "IDLE";
    fake_net.rx_frames = 123U;
    fake_net.tx_frames = 45U;
    fake_net.eth_errors = 2U;
    fake_net.http_requests = 9U;
    fake_net.console_clients = 1U;
    fake_net.sntp_state = "SYNCED";
    fake_net.ntp_server_ip = 0xCB6B0658U;
    memset(&fake_audio_status, 0, sizeof fake_audio_status);
    fake_audio_status.mode = (uint8_t)PLAYER_UI_NET_AUDIO_IDLE;
    fake_audio_status.enabled = true;
    memset(&fake_sd_status, 0, sizeof fake_sd_status);
    fake_sd_status.mounted = true;
    fake_sd_status.free_mb = 1234U;
    fake_sd_status.total_mb = 15100U;
    fake_sd_status.state = "IDLE";
    fake_sd_status.received = 0U;
    fake_sd_status.total = 0U;
    audio_enable_calls = 0U;
    last_audio_enabled = false;
    audio_stop_calls = 0U;
    radio_play_calls = 0U;
    last_radio_url[0] = '\0';
    next_radio_play_ok = true;
    next_radio_play_err = "invalid url";
    fake_backlight = true;
    memset(&fake_rtc_diag, 0, sizeof fake_rtc_diag);
    fake_rtc_diag.ready = true;
    fake_rtc_diag.valid = false;
    fake_rtc_diag.osc = RTC_OSC_LSE;
    fake_rtc_diag.time_source = RTC_TIME_SRC_NONE;
    fake_rtc_epoch = 0U;
    fake_rtc_set_ok = true;
    rtc_set_calls = 0U;
    last_rtc_set_epoch = 0U;
    last_rtc_set_src = RTC_TIME_SRC_NONE;
    memset(&fake_alarm_snap, 0, sizeof fake_alarm_snap);
    fake_alarm_snap.enabled = true;
    fake_alarm_snap.hour = 7U;
    fake_alarm_snap.minute = 30U;
    fake_alarm_snap.repeat = (uint8_t)ALARM_REPEAT_DAILY;
    fake_alarm_snap.source = (uint8_t)ALARM_SOURCE_FAVORITES;
    fake_alarm_snap.volume = 55U;
    fake_alarm_snap.track_index = 0U;
    fake_alarm_snap.state = (uint8_t)ALARM_STATE_IDLE;
    fake_alarm_snap.tz_offset_min = RTC_CLOCK_DEFAULT_TZ_MIN;
    fake_alarm_snap.ntp_server_ip = 0U;
    next_alarm_set_ok = true;
    alarm_set_calls = 0U;
    memset(&last_alarm_cfg, 0, sizeof last_alarm_cfg);
    remote_transport_calls = 0U;
    last_remote_transport_stopping = false;
    remote_volume_calls = 0U;
    next_time_prefs_ok = true;
    time_prefs_calls = 0U;
    last_prefs_set_tz = false;
    last_prefs_tz = 0;
    last_prefs_set_ntp = false;
    last_prefs_ntp = 0U;
    time_sync_calls = 0U;
    manual_time_calls = 0U;
    pending_ntp_calls = 0U;
    last_pending_ntp_ip = 0U;
    time_call_seq = 0U;
    time_prefs_seq = 0U;
    pending_ntp_seq = 0U;
    time_sync_seq = 0U;
    next_request_result = PLAYER_CONTROL_OK;
    next_scan_result = PLAYER_CONTROL_OK;
    last_command = PLAYER_COMMAND_PLAY;
    last_path[0] = '\0';
    last_value = 0U;
    request_calls = 0U;
    scan_calls = 0U;
    use_extended_tracks = false;
    next_ui_action_ok = true;
    ui_action_calls = 0U;
    last_ui_action_kind = PLAYER_UI_ACTION_NONE;
    last_ui_action_value = 0U;
    memset(&fake_browse, 0, sizeof fake_browse);
    fake_browse.screen = PLAYER_UI_SCREEN_LIBRARY;
    fake_browse.tab = PLAYER_UI_TAB_FORMATS;
    fake_browse.opened_format = AUDIO_FORMAT_FLAC;
    fake_browse.filter = UI_FORMAT_FILTER_M4A;
    fake_browse.total_items = 2U;
    fake_browse.queue_kind = PERSIST_QUEUE_FORMAT;
    fake_browse.queue_filter = UI_FORMAT_FILTER_FLAC;
    fake_browse.queue_count = 2U;
    uart_cmd_reset();
}

static void feed_rx(const char *text)
{
    while (*text != '\0') {
        assert(rx_head < sizeof rx_buf);
        rx_buf[rx_head++] = (uint8_t)*text++;
    }
}

bool console_write(const unsigned char *bytes, size_t count)
{
    assert(bytes != NULL && count > 0U);
    assert(tx_len + count < sizeof tx_buf);
    memcpy(tx_buf + tx_len, bytes, count);
    tx_len += count;
    tx_buf[tx_len] = '\0';
    return true;
}

bool console_read_byte(uint8_t *byte)
{
    if (rx_tail == rx_head) {
        return false;
    }
    *byte = rx_buf[rx_tail++];
    return true;
}

void console_get_diagnostics(ConsoleDiagnostics *snapshot)
{
    *snapshot = fake_console;
}

void net_service_get_diagnostics(NetServiceDiagnostics *out)
{
    if (out != NULL) {
        *out = fake_net;
    }
}

void net_service_set_pending_ntp_ip(uint32_t ntp_server_ip)
{
    pending_ntp_calls++;
    last_pending_ntp_ip = ntp_server_ip;
    pending_ntp_seq = ++time_call_seq;
}

void net_service_request_time_sync(void)
{
    time_sync_calls++;
    time_sync_seq = ++time_call_seq;
}

void net_service_on_manual_time_set(void)
{
    manual_time_calls++;
}

void net_service_get_audio_status(NetServiceAudioStatus *out)
{
    if (out != NULL) {
        *out = fake_audio_status;
    }
}

void net_service_get_sd_status(NetServiceSdStatus *out)
{
    if (out != NULL) {
        *out = fake_sd_status;
    }
}

void net_service_set_audio_enabled(bool enabled)
{
    audio_enable_calls++;
    last_audio_enabled = enabled;
    fake_audio_status.enabled = enabled;
}

void net_service_stop_audio(void)
{
    audio_stop_calls++;
}

bool net_service_radio_play(const char *url, char *err_out, size_t err_cap)
{
    radio_play_calls++;
    if (url != NULL) {
        size_t len = strlen(url);
        assert(len < sizeof last_radio_url);
        memcpy(last_radio_url, url, len + 1U);
    } else {
        last_radio_url[0] = '\0';
    }
    if (!next_radio_play_ok) {
        if (err_out != NULL && err_cap > 0U) {
            (void)snprintf(err_out, err_cap, "%s",
                           next_radio_play_err != NULL ? next_radio_play_err : "error");
        }
        return false;
    }
    return true;
}

bool rtc_clock_is_valid(void)
{
    return fake_rtc_diag.valid;
}

bool rtc_clock_get_utc(uint32_t *utc_epoch_out)
{
    if (!fake_rtc_diag.valid || utc_epoch_out == NULL) {
        return false;
    }
    *utc_epoch_out = fake_rtc_epoch;
    return true;
}

bool rtc_clock_set_utc(uint32_t utc_epoch, RtcTimeSource src)
{
    rtc_set_calls++;
    last_rtc_set_epoch = utc_epoch;
    last_rtc_set_src = src;
    if (!fake_rtc_set_ok) {
        return false;
    }
    fake_rtc_epoch = utc_epoch;
    fake_rtc_diag.valid = true;
    fake_rtc_diag.time_source = src;
    fake_rtc_diag.set_count++;
    return true;
}

void rtc_clock_get_diagnostics(RtcClockDiagnostics *out)
{
    if (out != NULL) {
        *out = fake_rtc_diag;
    }
}

const char *rtc_clock_osc_name(RtcOscSource osc)
{
    switch (osc) {
    case RTC_OSC_LSE: return "LSE";
    case RTC_OSC_LSI: return "LSI";
    default:          return "NONE";
    }
}

const char *rtc_clock_source_name(RtcTimeSource src)
{
    switch (src) {
    case RTC_TIME_SRC_SNTP:   return "SNTP";
    case RTC_TIME_SRC_MANUAL: return "MANUAL";
    default:                  return "NONE";
    }
}

void player_ui_get_alarm_snapshot(PlayerUiAlarmSnapshot *out)
{
    if (out != NULL) {
        *out = fake_alarm_snap;
    }
}

bool player_ui_set_alarm_config(const AlarmConfig *cfg)
{
    alarm_set_calls++;
    if (cfg != NULL) {
        last_alarm_cfg = *cfg;
    }
    if (!next_alarm_set_ok || cfg == NULL) {
        return false;
    }
    fake_alarm_snap.enabled = cfg->enabled;
    fake_alarm_snap.hour = cfg->hour;
    fake_alarm_snap.minute = cfg->minute;
    fake_alarm_snap.repeat = cfg->repeat;
    fake_alarm_snap.source = cfg->source;
    fake_alarm_snap.track_index = cfg->track_index;
    fake_alarm_snap.volume = cfg->volume;
    return true;
}

bool player_ui_set_time_prefs(bool set_tz, int16_t tz_offset_min, bool set_ntp, uint32_t ntp_server_ip)
{
    time_prefs_calls++;
    time_prefs_seq = ++time_call_seq;
    last_prefs_set_tz = set_tz;
    last_prefs_tz = tz_offset_min;
    last_prefs_set_ntp = set_ntp;
    last_prefs_ntp = ntp_server_ip;
    if (!next_time_prefs_ok) {
        return false;
    }
    /* Match production async contract: UI task drains pending NTP IP later. */
    if (set_tz) {
        fake_alarm_snap.tz_offset_min = tz_offset_min;
    }
    return true;
}

void player_ui_notify_remote_transport(bool stopping)
{
    remote_transport_calls++;
    last_remote_transport_stopping = stopping;
}

void player_ui_notify_remote_volume(void)
{
    remote_volume_calls++;
}

void player_get_diagnostics(PlayerDiagnostics *snapshot)
{
    *snapshot = fake_player;
}

void player_get_library(PlayerLibrary *snapshot)
{
    *snapshot = fake_library;
}

bool player_library_path(uint32_t index, char *path, size_t capacity)
{
    const char *const *table = use_extended_tracks ? extended_tracks : fake_tracks;
    uint32_t max_count = use_extended_tracks ? 6U : 3U;
    size_t len;
    if (index >= fake_library.count || index >= max_count || path == NULL) {
        return false;
    }
    len = strlen(table[index]);
    if (len + 1U > capacity) {
        return false;
    }
    memcpy(path, table[index], len + 1U);
    return true;
}

void player_library_format_counts(uint32_t counts[AUDIO_FORMAT_COUNT])
{
    const char *const *table = use_extended_tracks ? extended_tracks : fake_tracks;
    uint32_t max_count = use_extended_tracks ? 6U : 3U;
    uint32_t i;
    if (counts == NULL) {
        return;
    }
    memset(counts, 0, AUDIO_FORMAT_COUNT * sizeof counts[0]);
    if (fake_library.status != LIBRARY_READY && fake_library.status != LIBRARY_LIMIT) {
        return;
    }
    for (i = 0U; i < fake_library.count && i < max_count; ++i) {
        AudioFormat fmt = audio_format_from_path(table[i]);
        if ((unsigned int)fmt < (unsigned int)AUDIO_FORMAT_COUNT) {
            counts[fmt]++;
        }
    }
}

bool player_ui_request_action(PlayerUiActionKind kind, uint32_t value)
{
    ui_action_calls++;
    last_ui_action_kind = kind;
    last_ui_action_value = value;
    return next_ui_action_ok;
}

void player_ui_get_browse_state(PlayerUiBrowseState *snapshot)
{
    if (snapshot != NULL) {
        *snapshot = fake_browse;
    }
}

uint32_t player_playlist_count(void)
{
    return 1U;
}

bool player_playlist_info(uint32_t index, PlaylistInfo *info)
{
    static const char name[] = "favorites.m3u8";
    if (index != 0U || info == NULL) {
        return false;
    }
    memset(info, 0, sizeof *info);
    assert(sizeof name <= sizeof info->name);
    memcpy(info->name, name, sizeof name);
    info->count = 2U;
    return true;
}

PlayerControlResult player_request(PlayerCommand command, const char *path, uint32_t value)
{
    request_calls++;
    last_command = command;
    last_value = value;
    if (path != NULL) {
        size_t len = strlen(path);
        assert(len < sizeof last_path);
        memcpy(last_path, path, len + 1U);
    } else {
        last_path[0] = '\0';
    }
    return next_request_result;
}

PlayerControlResult player_scan_library(void)
{
    scan_calls++;
    return next_scan_result;
}

void display_set_backlight(bool on)
{
    fake_backlight = on;
}

bool display_backlight_enabled(void)
{
    return fake_backlight;
}

static void test_basic_commands(void)
{
    reset_env();
    uart_cmd_process_line("PING");
    assert(strcmp(tx_buf, "[cmd] ok ping\r\n") == 0);

    reset_env();
    uart_cmd_process_line("help");
    assert(strstr(tx_buf, "[cmd] ok help cmds=ping,status,tracks,playlists,play,") != NULL);

    reset_env();
    uart_cmd_process_line("status");
    assert(strstr(tx_buf, "[cmd] ok status state=PLAYING gen=4 pending=0 completed=0") != NULL);
    assert(strstr(tx_buf, "vol=40 mute=0 eq=bass route=hp") != NULL);
    assert(strstr(tx_buf, "pos_ms=2000 dur_ms=180000 seekable=1 codec=mp3 fs=48000") != NULL);
    assert(strstr(tx_buf, "lib=2/3 screen=1 usb=0 rx=42/1/2\r\n") != NULL);

    reset_env();
    uart_cmd_process_line("tracks 1 2");
    assert(strstr(tx_buf, "[cmd] item index=1 path=dir/second track.mp3\r\n") != NULL);
    assert(strstr(tx_buf, "[cmd] item index=2 path=music/third.wav\r\n") != NULL);
    assert(strstr(tx_buf, "[cmd] ok tracks status=2 total=3 shown=2 offset=1\r\n") != NULL);

    reset_env();
    uart_cmd_process_line("playlists");
    assert(strstr(tx_buf, "[cmd] item index=0 tracks=2 name=favorites.m3u8\r\n") != NULL);
    assert(strstr(tx_buf, "[cmd] ok playlists count=1\r\n") != NULL);
}

static void test_playback_and_audio_commands(void)
{
    reset_env();
    uart_cmd_process_line("play 1 15000");
    assert(request_calls == 1U && last_command == PLAYER_COMMAND_PLAY);
    assert(remote_transport_calls == 1U && !last_remote_transport_stopping);
    assert(strcmp(last_path, "dir/second track.mp3") == 0 && last_value == 15000U);
    assert(strcmp(tx_buf, "[cmd] ok play path=dir/second track.mp3 start_ms=15000\r\n") == 0);

    reset_env();
    uart_cmd_process_line("play \"music/my song.mp3\" 500");
    assert(request_calls == 1U && last_command == PLAYER_COMMAND_PLAY);
    assert(remote_transport_calls == 1U && !last_remote_transport_stopping);
    assert(strcmp(last_path, "music/my song.mp3") == 0 && last_value == 500U);
    assert(strcmp(tx_buf, "[cmd] ok play path=music/my song.mp3 start_ms=500\r\n") == 0);

    reset_env();
    uart_cmd_process_line("play 99");
    assert(request_calls == 0U && remote_transport_calls == 0U);
    assert(strcmp(tx_buf, "[cmd] err play reason=not_found\r\n") == 0);

    reset_env();
    uart_cmd_process_line("pause");
    assert(last_command == PLAYER_COMMAND_PAUSE && strcmp(tx_buf, "[cmd] ok pause\r\n") == 0);
    assert(remote_transport_calls == 1U && !last_remote_transport_stopping);

    reset_env();
    uart_cmd_process_line("resume");
    assert(last_command == PLAYER_COMMAND_RESUME && strcmp(tx_buf, "[cmd] ok resume\r\n") == 0);
    assert(remote_transport_calls == 1U && !last_remote_transport_stopping);

    reset_env();
    uart_cmd_process_line("stop");
    assert(last_command == PLAYER_COMMAND_STOP && strcmp(tx_buf, "[cmd] ok stop\r\n") == 0);
    assert(remote_transport_calls == 1U && last_remote_transport_stopping);

    reset_env();
    uart_cmd_process_line("seek 45000");
    assert(last_command == PLAYER_COMMAND_SEEK && last_value == 45000U);
    assert(strcmp(tx_buf, "[cmd] ok seek ms=45000\r\n") == 0);

    reset_env();
    uart_cmd_process_line("volume 75");
    assert(last_command == PLAYER_COMMAND_VOLUME && last_value == 75U);
    assert(remote_volume_calls == 1U);
    assert(strcmp(tx_buf, "[cmd] ok vol value=75\r\n") == 0);

    reset_env();
    uart_cmd_process_line("vol 101");
    assert(request_calls == 0U && remote_volume_calls == 0U);
    assert(strcmp(tx_buf, "[cmd] err vol reason=bad_args\r\n") == 0);

    reset_env();
    uart_cmd_process_line("mute");
    assert(last_command == PLAYER_COMMAND_MUTE && last_value == 1U);
    assert(strcmp(tx_buf, "[cmd] ok mute value=1\r\n") == 0);

    reset_env();
    uart_cmd_process_line("mute off");
    assert(last_command == PLAYER_COMMAND_MUTE && last_value == 0U);
    assert(strcmp(tx_buf, "[cmd] ok mute value=0\r\n") == 0);

    reset_env();
    uart_cmd_process_line("eq rock");
    assert(last_command == PLAYER_COMMAND_EQ && last_value == (uint32_t)AUDIO_EQ_ROCK);
    assert(strcmp(tx_buf, "[cmd] ok eq preset=rock\r\n") == 0);

    reset_env();
    fake_player.codec = TRACK_CODEC_FLAC;
    uart_cmd_process_line("status");
    assert(strstr(tx_buf, "codec=flac") != NULL);

    reset_env();
    fake_player.codec = TRACK_CODEC_AIFF;
    uart_cmd_process_line("status");
    assert(strstr(tx_buf, "codec=aiff") != NULL);

    reset_env();
    uart_cmd_process_line("eq custom");
    assert(last_command == PLAYER_COMMAND_EQ && last_value == (uint32_t)AUDIO_EQ_CUSTOM);
    assert(strcmp(tx_buf, "[cmd] ok eq preset=custom\r\n") == 0);

    reset_env();
    uart_cmd_process_line("route both");
    assert(last_command == PLAYER_COMMAND_ROUTE && last_value == (uint32_t)AUDIO_ROUTE_BOTH);
    assert(strcmp(tx_buf, "[cmd] ok route value=both\r\n") == 0);

    reset_env();
    uart_cmd_process_line("rescan");
    assert(scan_calls == 1U && strcmp(tx_buf, "[cmd] ok rescan\r\n") == 0);

    reset_env();
    uart_cmd_process_line("screen off");
    assert(!fake_backlight && strcmp(tx_buf, "[cmd] ok screen on=0\r\n") == 0);

    reset_env();
    fake_backlight = false;
    uart_cmd_process_line("screen toggle");
    assert(fake_backlight && strcmp(tx_buf, "[cmd] ok screen on=1\r\n") == 0);

    reset_env();
    uart_cmd_process_line("usb on");
    assert(last_command == PLAYER_COMMAND_USB_MSC && last_value == 1U);
    assert(strcmp(tx_buf, "[cmd] ok usb enable=1\r\n") == 0);

    reset_env();
    next_request_result = PLAYER_CONTROL_BUSY;
    uart_cmd_process_line("stop");
    assert(remote_transport_calls == 0U);
    assert(strcmp(tx_buf, "[cmd] err stop reason=busy\r\n") == 0);

    reset_env();
    fake_player.codec = TRACK_CODEC_M4A;
    uart_cmd_process_line("status");
    assert(strstr(tx_buf, "codec=m4a") != NULL);

    reset_env();
    fake_player.codec = TRACK_CODEC_APE;
    uart_cmd_process_line("status");
    assert(strstr(tx_buf, "codec=ape") != NULL);

    reset_env();
    uart_cmd_process_line("bogus");
    assert(strcmp(tx_buf, "[cmd] err bogus reason=unknown_cmd\r\n") == 0);
}

static void test_line_framing_and_overflow(void)
{
    char huge[300];
    reset_env();
    feed_rx("\r\n  piz\bng \r\n\nvol 25\r");
    assert(uart_cmd_poll());
    assert(strcmp(tx_buf, "[cmd] ok ping\r\n[cmd] ok vol value=25\r\n") == 0);

    reset_env();
    memset(huge, 'a', sizeof huge - 2U);
    huge[sizeof huge - 2U] = '\n';
    huge[sizeof huge - 1U] = '\0';
    feed_rx(huge);
    feed_rx("ping\n");
    assert(uart_cmd_poll());
    assert(strcmp(tx_buf, "[cmd] err - reason=line_too_long\r\n[cmd] ok ping\r\n") == 0);
}

static void test_format_and_ui_commands(void)
{
    uint16_t major = 0U, minor = 0U, patch = 0U;

    reset_env();
    uart_cmd_process_line("help");
    assert(strstr(tx_buf, ",formats,ui,version,help\r\n") != NULL);

    reset_env();
    uart_cmd_process_line("version");
    assert(strncmp(tx_buf, "[cmd] ok version fw=1.0.0 major=1 minor=0 patch=0 sec=0 built=\"",
                   strlen("[cmd] ok version fw=1.0.0 major=1 minor=0 patch=0 sec=0 built=\"")) == 0);
    assert(strstr(tx_buf, " host=") != NULL);

    reset_env();
    uart_cmd_process_line("version extra");
    assert(strcmp(tx_buf, "[cmd] err version reason=bad_args\r\n") == 0);

    assert(app_version_parse_semver("0.0.0", &major, &minor, &patch) &&
           major == 0U && minor == 0U && patch == 0U);
    assert(app_version_parse_semver("1.23.456", &major, &minor, &patch) &&
           major == 1U && minor == 23U && patch == 456U);
    assert(app_version_parse_semver("65535.65535.65535", &major, &minor, &patch) &&
           major == 65535U && minor == 65535U && patch == 65535U);
    assert(!app_version_parse_semver("", &major, &minor, &patch));
    assert(!app_version_parse_semver("1.2", &major, &minor, &patch));
    assert(!app_version_parse_semver("1.2.3.4", &major, &minor, &patch));
    assert(!app_version_parse_semver("01.2.3", &major, &minor, &patch));
    assert(!app_version_parse_semver("1.02.3", &major, &minor, &patch));
    assert(!app_version_parse_semver("65536.0.0", &major, &minor, &patch));
    assert(!app_version_parse_semver("1.a.0", &major, &minor, &patch));

    reset_env();
    use_extended_tracks = true;
    fake_library.count = 6U;
    uart_cmd_process_line("formats");
    assert(strstr(tx_buf, "[cmd] item format=flac count=2\r\n") != NULL);
    assert(strstr(tx_buf, "[cmd] item format=ape count=1\r\n") != NULL);
    assert(strstr(tx_buf, "[cmd] item format=wav count=1\r\n") != NULL);
    assert(strstr(tx_buf, "[cmd] item format=aiff count=0\r\n") != NULL);
    assert(strstr(tx_buf, "[cmd] item format=m4a count=1\r\n") != NULL);
    assert(strstr(tx_buf, "[cmd] item format=mp3 count=1\r\n") != NULL);
    assert(strstr(tx_buf, "[cmd] ok formats status=2 total=6 flac=2 ape=1 wav=1 aiff=0 m4a=1 mp3=1\r\n") != NULL);

    reset_env();
    uart_cmd_process_line("formats extra");
    assert(strcmp(tx_buf, "[cmd] err formats reason=bad_args\r\n") == 0);

    reset_env();
    use_extended_tracks = true;
    fake_library.count = 6U;
    uart_cmd_process_line("tracks flac");
    assert(strstr(tx_buf, "[cmd] item index=0 path=0:/Lossless/a.flac\r\n") != NULL);
    assert(strstr(tx_buf, "[cmd] item index=1 path=0:/Lossless/b.flac\r\n") != NULL);
    assert(strstr(tx_buf, "[cmd] ok tracks status=2 total=2 shown=2 offset=0 format=flac\r\n") != NULL);

    reset_env();
    use_extended_tracks = true;
    fake_library.count = 6U;
    uart_cmd_process_line("tracks flac 1 1");
    assert(strstr(tx_buf, "[cmd] item index=1 path=0:/Lossless/b.flac\r\n") != NULL);
    assert(strstr(tx_buf, "a.flac") == NULL);
    assert(strstr(tx_buf, "[cmd] ok tracks status=2 total=2 shown=1 offset=1 format=flac\r\n") != NULL);

    reset_env();
    use_extended_tracks = true;
    fake_library.count = 6U;
    uart_cmd_process_line("tracks m4a");
    assert(strstr(tx_buf, "[cmd] item index=3 path=0:/Apple/d.m4a\r\n") != NULL);
    assert(strstr(tx_buf, "[cmd] ok tracks status=2 total=1 shown=1 offset=0 format=m4a\r\n") != NULL);

    reset_env();
    uart_cmd_process_line("tracks bogus");
    assert(strcmp(tx_buf, "[cmd] err tracks reason=bad_args\r\n") == 0);

    reset_env();
    uart_cmd_process_line("ui status");
    assert(strcmp(tx_buf,
                  "[cmd] ok ui screen=lib tab=formats opened_fmt=flac filter=m4a"
                  " items=2 queue_kind=format queue_fmt=flac queue_len=2\r\n") == 0);

    reset_env();
    uart_cmd_process_line("ui tab formats");
    assert(ui_action_calls == 1U && last_ui_action_kind == PLAYER_UI_ACTION_TAB &&
           last_ui_action_value == (uint32_t)PLAYER_UI_TAB_FORMATS);
    assert(strcmp(tx_buf, "[cmd] ok ui tab=formats\r\n") == 0);

    reset_env();
    uart_cmd_process_line("ui format flac");
    assert(ui_action_calls == 1U && last_ui_action_kind == PLAYER_UI_ACTION_FORMAT &&
           last_ui_action_value == (uint32_t)AUDIO_FORMAT_FLAC);
    assert(strcmp(tx_buf, "[cmd] ok ui format=flac\r\n") == 0);

    reset_env();
    uart_cmd_process_line("ui format all");
    assert(ui_action_calls == 1U && last_ui_action_kind == PLAYER_UI_ACTION_FORMAT &&
           last_ui_action_value == (uint32_t)AUDIO_FORMAT_UNKNOWN);
    assert(strcmp(tx_buf, "[cmd] ok ui format=all\r\n") == 0);

    reset_env();
    uart_cmd_process_line("ui filter ape");
    assert(ui_action_calls == 1U && last_ui_action_kind == PLAYER_UI_ACTION_FILTER &&
           last_ui_action_value == (uint32_t)UI_FORMAT_FILTER_APE);
    assert(strcmp(tx_buf, "[cmd] ok ui filter=ape\r\n") == 0);

    reset_env();
    uart_cmd_process_line("ui play 0");
    assert(ui_action_calls == 1U && last_ui_action_kind == PLAYER_UI_ACTION_PLAY_ROW &&
           last_ui_action_value == 0U);
    assert(strcmp(tx_buf, "[cmd] ok ui play=0\r\n") == 0);

    reset_env();
    next_ui_action_ok = false;
    uart_cmd_process_line("ui tab all");
    assert(strcmp(tx_buf, "[cmd] err ui reason=invalid\r\n") == 0);

    reset_env();
    uart_cmd_process_line("ui nope");
    assert(strcmp(tx_buf, "[cmd] err ui reason=bad_args\r\n") == 0);

    reset_env();
    fake_browse.screen = PLAYER_UI_SCREEN_OTA;
    uart_cmd_process_line("ui status");
    assert(strstr(tx_buf, "screen=ota ") != NULL);
}

static void test_net_command(void)
{
    reset_env();
    uart_cmd_process_line("help");
    assert(strstr(tx_buf, ",net,") != NULL);
    assert(strstr(tx_buf, ",time,alarm,") != NULL);

    reset_env();
    uart_cmd_process_line("net");
    assert(strcmp(tx_buf,
                  "[cmd] ok net link=1 speed=100 ip=192.168.1.42 mask=255.255.255.0"
                  " gw=192.168.1.1 mac=02:11:22:33:44:55 dhcp=BOUND rx=123 tx=45"
                  " http=9 ota=IDLE err=2\r\n") == 0);

    reset_env();
    uart_cmd_process_line("net extra");
    assert(strcmp(tx_buf, "[cmd] err net reason=bad_args\r\n") == 0);
}

static void test_time_and_alarm_commands(void)
{
    uint32_t expected_utc = 0U;
    RtcDateTime local_dt;

    /* Invalid RTC prints '-' placeholders. */
    reset_env();
    uart_cmd_process_line("time");
    assert(strcmp(tx_buf,
                  "[cmd] ok time valid=0 utc=- local=- tz=+08:00"
                  " src=NONE rtc=LSE sntp=SYNCED\r\n") == 0);

    /* Valid RTC prints UTC and TZ-adjusted local timestamps. */
    reset_env();
    fake_rtc_diag.valid = true;
    fake_rtc_diag.time_source = RTC_TIME_SRC_SNTP;
    fake_rtc_epoch = 1797941700U; /* 2026-12-22T12:15:00Z -> 2026-12-22 20:15:00 +08:00 */
    uart_cmd_process_line("time");
    assert(strcmp(tx_buf,
                  "[cmd] ok time valid=1 utc=2026-12-22T12:15:00Z"
                  " local=2026-12-22 20:15:00 tz=+08:00"
                  " src=SNTP rtc=LSE sntp=SYNCED\r\n") == 0);

    /* time set converts local -> UTC via current TZ and enables manual hold. */
    reset_env();
    memset(&local_dt, 0, sizeof local_dt);
    local_dt.year = 2026U;
    local_dt.month = 12U;
    local_dt.day = 22U;
    local_dt.hour = 20U;
    local_dt.minute = 15U;
    local_dt.second = 0U;
    assert(calendar_local_to_utc(&local_dt, 480, &expected_utc));
    uart_cmd_process_line("time set 2026-12-22 20:15:00");
    assert(rtc_set_calls == 1U && last_rtc_set_epoch == expected_utc);
    assert(last_rtc_set_src == RTC_TIME_SRC_MANUAL);
    assert(manual_time_calls == 1U);
    assert(strstr(tx_buf, "[cmd] ok time set ") == tx_buf);

    /* Malformed date/time rejected. */
    reset_env();
    uart_cmd_process_line("time set 2026-02-30 12:00:00");
    assert(rtc_set_calls == 0U && manual_time_calls == 0U);
    assert(strcmp(tx_buf, "[cmd] err time reason=bad_args\r\n") == 0);

    reset_env();
    uart_cmd_process_line("time set 2026-12-22 25:00:00");
    assert(rtc_set_calls == 0U);
    assert(strcmp(tx_buf, "[cmd] err time reason=bad_args\r\n") == 0);

    /* time tz supports +H, -H, +H:MM, -H:MM, 0, and raw minutes. */
    reset_env();
    uart_cmd_process_line("time tz +8");
    assert(time_prefs_calls == 1U && last_prefs_set_tz && last_prefs_tz == 480 && !last_prefs_set_ntp);
    assert(strcmp(tx_buf, "[cmd] ok time tz=+08:00 min=480\r\n") == 0);

    reset_env();
    uart_cmd_process_line("time tz -5");
    assert(time_prefs_calls == 1U && last_prefs_tz == -300);
    assert(strcmp(tx_buf, "[cmd] ok time tz=-05:00 min=-300\r\n") == 0);

    reset_env();
    uart_cmd_process_line("time tz +5:30");
    assert(time_prefs_calls == 1U && last_prefs_tz == 330);
    assert(strcmp(tx_buf, "[cmd] ok time tz=+05:30 min=330\r\n") == 0);

    reset_env();
    uart_cmd_process_line("time tz -3:30");
    assert(time_prefs_calls == 1U && last_prefs_tz == -210);
    assert(strcmp(tx_buf, "[cmd] ok time tz=-03:30 min=-210\r\n") == 0);

    reset_env();
    uart_cmd_process_line("time tz 0");
    assert(time_prefs_calls == 1U && last_prefs_tz == 0);
    assert(strcmp(tx_buf, "[cmd] ok time tz=+00:00 min=0\r\n") == 0);

    reset_env();
    uart_cmd_process_line("time tz 480");
    assert(time_prefs_calls == 1U && last_prefs_tz == 480);

    reset_env();
    uart_cmd_process_line("time tz -300");
    assert(time_prefs_calls == 1U && last_prefs_tz == -300);

    reset_env();
    uart_cmd_process_line("time tz +15");
    assert(time_prefs_calls == 0U && strcmp(tx_buf, "[cmd] err time reason=bad_args\r\n") == 0);

    reset_env();
    uart_cmd_process_line("time tz -721");
    assert(time_prefs_calls == 0U && strcmp(tx_buf, "[cmd] err time reason=bad_args\r\n") == 0);

    reset_env();
    uart_cmd_process_line("time tz 841");
    assert(time_prefs_calls == 0U && strcmp(tx_buf, "[cmd] err time reason=bad_args\r\n") == 0);

    /* time sync [auto|<ipv4>] */
    reset_env();
    uart_cmd_process_line("time sync");
    assert(time_prefs_calls == 0U && pending_ntp_calls == 0U && time_sync_calls == 1U);
    assert(strcmp(tx_buf, "[cmd] ok time sync\r\n") == 0);

    reset_env();
    uart_cmd_process_line("time sync 203.107.6.88");
    assert(time_prefs_calls == 1U && last_prefs_set_ntp && last_prefs_ntp == 0xCB6B0658U);
    assert(pending_ntp_calls == 1U && last_pending_ntp_ip == 0xCB6B0658U);
    assert(time_sync_calls == 1U);
    assert(time_prefs_seq < pending_ntp_seq && pending_ntp_seq < time_sync_seq);
    assert(fake_alarm_snap.ntp_server_ip == 0U);
    assert(strcmp(tx_buf, "[cmd] ok time sync ntp=203.107.6.88\r\n") == 0);

    reset_env();
    fake_alarm_snap.ntp_server_ip = 0xCB6B0658U;
    uart_cmd_process_line("time sync auto");
    assert(time_prefs_calls == 1U && last_prefs_set_ntp && last_prefs_ntp == 0U);
    assert(pending_ntp_calls == 1U && last_pending_ntp_ip == 0U);
    assert(time_sync_calls == 1U);
    assert(time_prefs_seq < pending_ntp_seq && pending_ntp_seq < time_sync_seq);
    assert(fake_alarm_snap.ntp_server_ip == 0xCB6B0658U);
    assert(strcmp(tx_buf, "[cmd] ok time sync ntp=auto\r\n") == 0);

    reset_env();
    next_time_prefs_ok = false;
    uart_cmd_process_line("time sync 203.107.6.88");
    assert(time_prefs_calls == 1U && pending_ntp_calls == 0U && time_sync_calls == 0U);
    assert(strcmp(tx_buf, "[cmd] err time reason=invalid\r\n") == 0);

    reset_env();
    uart_cmd_process_line("time sync 999.1.2.3");
    assert(time_prefs_calls == 0U && pending_ntp_calls == 0U && time_sync_calls == 0U);
    assert(strcmp(tx_buf, "[cmd] err time reason=bad_args\r\n") == 0);

    reset_env();
    uart_cmd_process_line("time bogus");
    assert(strcmp(tx_buf, "[cmd] err time reason=bad_args\r\n") == 0);

    /* alarm status, set, on, off, snooze, dismiss, and rejections. */
    reset_env();
    uart_cmd_process_line("alarm");
    assert(strcmp(tx_buf,
                  "[cmd] ok alarm enabled=1 time=07:30 repeat=daily"
                  " source=fav index=0 vol=55 state=IDLE\r\n") == 0);

    reset_env();
    fake_alarm_snap.enabled = false;
    uart_cmd_process_line("alarm set 07:30 daily fav 55");
    assert(alarm_set_calls == 1U && last_alarm_cfg.enabled);
    assert(last_alarm_cfg.hour == 7U && last_alarm_cfg.minute == 30U);
    assert(last_alarm_cfg.repeat == (uint8_t)ALARM_REPEAT_DAILY);
    assert(last_alarm_cfg.source == (uint8_t)ALARM_SOURCE_FAVORITES);
    assert(last_alarm_cfg.volume == 55U);
    assert(strstr(tx_buf, "[cmd] ok alarm enabled=1 time=07:30 repeat=daily source=fav") == tx_buf);

    reset_env();
    uart_cmd_process_line("alarm set 06:15 weekdays 12 60");
    assert(alarm_set_calls == 1U && last_alarm_cfg.enabled);
    assert(last_alarm_cfg.hour == 6U && last_alarm_cfg.minute == 15U);
    assert(last_alarm_cfg.repeat == (uint8_t)ALARM_REPEAT_WEEKDAYS);
    assert(last_alarm_cfg.source == (uint8_t)ALARM_SOURCE_TRACK_INDEX);
    assert(last_alarm_cfg.track_index == 12U && last_alarm_cfg.volume == 60U);

    reset_env();
    uart_cmd_process_line("alarm set 08:00 once last");
    assert(alarm_set_calls == 1U && last_alarm_cfg.repeat == (uint8_t)ALARM_REPEAT_ONCE);
    assert(last_alarm_cfg.source == (uint8_t)ALARM_SOURCE_LAST_TRACK);

    reset_env();
    uart_cmd_process_line("alarm set 24:00 daily fav 55");
    assert(alarm_set_calls == 0U && strcmp(tx_buf, "[cmd] err alarm reason=bad_args\r\n") == 0);

    reset_env();
    uart_cmd_process_line("alarm set 07:30 daily fav 5");
    assert(alarm_set_calls == 0U && strcmp(tx_buf, "[cmd] err alarm reason=bad_args\r\n") == 0);

    reset_env();
    fake_alarm_snap.enabled = false;
    uart_cmd_process_line("alarm on");
    assert(alarm_set_calls == 1U && last_alarm_cfg.enabled);
    assert(strcmp(tx_buf, "[cmd] ok alarm enabled=1\r\n") == 0);

    reset_env();
    uart_cmd_process_line("alarm off");
    assert(alarm_set_calls == 1U && !last_alarm_cfg.enabled);
    assert(strcmp(tx_buf, "[cmd] ok alarm enabled=0\r\n") == 0);

    reset_env();
    uart_cmd_process_line("alarm snooze");
    assert(ui_action_calls == 1U && last_ui_action_kind == PLAYER_UI_ACTION_ALARM_SNOOZE);
    assert(strcmp(tx_buf, "[cmd] ok alarm snooze\r\n") == 0);

    reset_env();
    uart_cmd_process_line("alarm dismiss");
    assert(ui_action_calls == 1U && last_ui_action_kind == PLAYER_UI_ACTION_ALARM_DISMISS);
    assert(strcmp(tx_buf, "[cmd] ok alarm dismiss\r\n") == 0);

    reset_env();
    uart_cmd_process_line("alarm bogus");
    assert(strcmp(tx_buf, "[cmd] err alarm reason=bad_args\r\n") == 0);

    /* ui screen <lib|now|stats|ambient> */
    reset_env();
    uart_cmd_process_line("ui screen ambient");
    assert(ui_action_calls == 1U && last_ui_action_kind == PLAYER_UI_ACTION_SCREEN &&
           last_ui_action_value == (uint32_t)PLAYER_UI_SCREEN_AMBIENT);
    assert(strcmp(tx_buf, "[cmd] ok ui screen=ambient\r\n") == 0);

    reset_env();
    uart_cmd_process_line("ui screen lib");
    assert(ui_action_calls == 1U && last_ui_action_value == (uint32_t)PLAYER_UI_SCREEN_LIBRARY);
    assert(strcmp(tx_buf, "[cmd] ok ui screen=lib\r\n") == 0);

    reset_env();
    uart_cmd_process_line("ui screen now");
    assert(ui_action_calls == 1U && last_ui_action_value == (uint32_t)PLAYER_UI_SCREEN_NOW);

    reset_env();
    uart_cmd_process_line("ui screen stats");
    assert(ui_action_calls == 1U && last_ui_action_value == (uint32_t)PLAYER_UI_SCREEN_STATS);

    reset_env();
    uart_cmd_process_line("ui screen bogus");
    assert(ui_action_calls == 0U && strcmp(tx_buf, "[cmd] err ui reason=bad_args\r\n") == 0);
}

static void test_netaudio_and_radio_commands(void)
{
    reset_env();
    uart_cmd_process_line("help");
    assert(strstr(tx_buf, ",netaudio,radio,") != NULL);

    reset_env();
    uart_cmd_process_line("netaudio");
    assert(strcmp(tx_buf,
                  "[cmd] ok netaudio mode=IDLE en=1 rate=0 fill=0"
                  " pkts=0 lost=0 underrun=0 title=-\r\n") == 0);

    reset_env();
    fake_audio_status.mode = (uint8_t)PLAYER_UI_NET_AUDIO_UDP;
    fake_audio_status.enabled = true;
    fake_audio_status.sample_rate = 48000U;
    fake_audio_status.fill_pct = 55U;
    fake_audio_status.packets_rx = 120U;
    fake_audio_status.packets_lost = 2U;
    fake_audio_status.underruns = 1U;
    memcpy(fake_audio_status.title, "Test Song", sizeof("Test Song"));
    uart_cmd_process_line("netaudio");
    assert(strcmp(tx_buf,
                  "[cmd] ok netaudio mode=UDP en=1 rate=48000 fill=55"
                  " pkts=120 lost=2 underrun=1 title=Test Song\r\n") == 0);

    reset_env();
    uart_cmd_process_line("netaudio off");
    assert(audio_enable_calls == 1U && !last_audio_enabled);
    assert(strcmp(tx_buf, "[cmd] ok netaudio en=0\r\n") == 0);

    reset_env();
    uart_cmd_process_line("netaudio on");
    assert(audio_enable_calls == 1U && last_audio_enabled);
    assert(strcmp(tx_buf, "[cmd] ok netaudio en=1\r\n") == 0);

    reset_env();
    uart_cmd_process_line("netaudio stop");
    assert(audio_stop_calls == 1U);
    assert(strcmp(tx_buf, "[cmd] ok netaudio stopped\r\n") == 0);

    reset_env();
    uart_cmd_process_line("netaudio bogus");
    assert(strcmp(tx_buf, "[cmd] err netaudio reason=bad_args\r\n") == 0);

    reset_env();
    uart_cmd_process_line("netaudio on extra");
    assert(audio_enable_calls == 0U &&
           strcmp(tx_buf, "[cmd] err netaudio reason=bad_args\r\n") == 0);

    reset_env();
    uart_cmd_process_line("radio play http://192.168.1.5:8000/live.mp3");
    assert(radio_play_calls == 1U);
    assert(strcmp(last_radio_url, "http://192.168.1.5:8000/live.mp3") == 0);
    assert(strcmp(tx_buf, "[cmd] ok radio url=http://192.168.1.5:8000/live.mp3\r\n") == 0);

    reset_env();
    next_radio_play_ok = false;
    next_radio_play_err = "https unsupported";
    uart_cmd_process_line("radio play https://bad");
    assert(radio_play_calls == 1U);
    assert(strcmp(last_radio_url, "https://bad") == 0);
    assert(strcmp(tx_buf, "[cmd] err radio reason=https unsupported\r\n") == 0);

    reset_env();
    uart_cmd_process_line("radio stop");
    assert(audio_stop_calls == 1U);
    assert(strcmp(tx_buf, "[cmd] ok radio stopped\r\n") == 0);

    reset_env();
    uart_cmd_process_line("radio");
    assert(strcmp(tx_buf, "[cmd] err radio reason=bad_args\r\n") == 0);
    reset_env();
    uart_cmd_process_line("radio play");
    assert(strcmp(tx_buf, "[cmd] err radio reason=bad_args\r\n") == 0);
    reset_env();
    uart_cmd_process_line("radio stop extra");
    assert(audio_stop_calls == 0U &&
           strcmp(tx_buf, "[cmd] err radio reason=bad_args\r\n") == 0);
}

static void test_sd_command(void)
{
    reset_env();
    uart_cmd_process_line("help");
    assert(strstr(tx_buf, ",sd,") != NULL);

    reset_env();
    uart_cmd_process_line("sd");
    assert(strcmp(tx_buf,
                  "[cmd] ok sd mounted=1 free=1234MB total=15100MB state=IDLE rx=0 total=0\r\n") == 0);

    reset_env();
    fake_sd_status.mounted = false;
    fake_sd_status.free_mb = 0U;
    fake_sd_status.total_mb = 0U;
    fake_sd_status.state = "RECEIVING";
    fake_sd_status.received = 100U;
    fake_sd_status.total = 500U;
    uart_cmd_process_line("sd");
    assert(strcmp(tx_buf,
                  "[cmd] ok sd mounted=0 free=0MB total=0MB state=RECEIVING rx=100 total=500\r\n") == 0);

    reset_env();
    uart_cmd_process_line("sd extra");
    assert(strcmp(tx_buf, "[cmd] err sd reason=bad_args\r\n") == 0);
}

int main(void)
{
#ifdef _WIN32
    _set_error_mode(_OUT_TO_STDERR);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
#endif
    test_basic_commands();
    test_playback_and_audio_commands();
    test_format_and_ui_commands();
    test_net_command();
    test_time_and_alarm_commands();
    test_netaudio_and_radio_commands();
    test_sd_command();
    test_line_framing_and_overflow();
    puts("PASS: uart_cmd parser, board controls, and line framing");
    return 0;
}
