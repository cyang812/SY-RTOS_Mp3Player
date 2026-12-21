#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#endif
#include "app_version.h"
#include "console.h"
#include "display.h"
#include "net_service.h"
#include "player.h"
#include "player_ui.h"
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
    fake_backlight = true;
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
    assert(strcmp(last_path, "dir/second track.mp3") == 0 && last_value == 15000U);
    assert(strcmp(tx_buf, "[cmd] ok play path=dir/second track.mp3 start_ms=15000\r\n") == 0);

    reset_env();
    uart_cmd_process_line("play \"music/my song.mp3\" 500");
    assert(request_calls == 1U && last_command == PLAYER_COMMAND_PLAY);
    assert(strcmp(last_path, "music/my song.mp3") == 0 && last_value == 500U);
    assert(strcmp(tx_buf, "[cmd] ok play path=music/my song.mp3 start_ms=500\r\n") == 0);

    reset_env();
    uart_cmd_process_line("play 99");
    assert(request_calls == 0U);
    assert(strcmp(tx_buf, "[cmd] err play reason=not_found\r\n") == 0);

    reset_env();
    uart_cmd_process_line("pause");
    assert(last_command == PLAYER_COMMAND_PAUSE && strcmp(tx_buf, "[cmd] ok pause\r\n") == 0);

    reset_env();
    uart_cmd_process_line("resume");
    assert(last_command == PLAYER_COMMAND_RESUME && strcmp(tx_buf, "[cmd] ok resume\r\n") == 0);

    reset_env();
    uart_cmd_process_line("stop");
    assert(last_command == PLAYER_COMMAND_STOP && strcmp(tx_buf, "[cmd] ok stop\r\n") == 0);

    reset_env();
    uart_cmd_process_line("seek 45000");
    assert(last_command == PLAYER_COMMAND_SEEK && last_value == 45000U);
    assert(strcmp(tx_buf, "[cmd] ok seek ms=45000\r\n") == 0);

    reset_env();
    uart_cmd_process_line("volume 75");
    assert(last_command == PLAYER_COMMAND_VOLUME && last_value == 75U);
    assert(strcmp(tx_buf, "[cmd] ok vol value=75\r\n") == 0);

    reset_env();
    uart_cmd_process_line("vol 101");
    assert(request_calls == 0U && strcmp(tx_buf, "[cmd] err vol reason=bad_args\r\n") == 0);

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
    assert(strcmp(tx_buf, "[cmd] ok version fw=1.0.0 major=1 minor=0 patch=0 sec=0\r\n") == 0);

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
    test_line_framing_and_overflow();
    puts("PASS: uart_cmd parser, board controls, and line framing");
    return 0;
}
