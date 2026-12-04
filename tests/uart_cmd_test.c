#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#endif
#include "console.h"
#include "display.h"
#include "player.h"
#include "uart_cmd.h"

static char tx_buf[4096];
static size_t tx_len;
static uint8_t rx_buf[1024];
static size_t rx_head;
static size_t rx_tail;

static PlayerDiagnostics fake_player;
static PlayerLibrary fake_library;
static ConsoleDiagnostics fake_console;
static bool fake_backlight;
static PlayerControlResult next_request_result;
static PlayerControlResult next_scan_result;
static PlayerCommand last_command;
static char last_path[PLAYER_PATH_CAPACITY];
static uint32_t last_value;
static uint32_t request_calls;
static uint32_t scan_calls;

static const char *const fake_tracks[3] = {
    "demo.mp3",
    "dir/second track.mp3",
    "music/third.wav"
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
    fake_backlight = true;
    next_request_result = PLAYER_CONTROL_OK;
    next_scan_result = PLAYER_CONTROL_OK;
    last_command = PLAYER_COMMAND_PLAY;
    last_path[0] = '\0';
    last_value = 0U;
    request_calls = 0U;
    scan_calls = 0U;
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
    size_t len;
    if (index >= fake_library.count || path == NULL) {
        return false;
    }
    len = strlen(fake_tracks[index]);
    if (len + 1U > capacity) {
        return false;
    }
    memcpy(path, fake_tracks[index], len + 1U);
    return true;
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

int main(void)
{
#ifdef _WIN32
    _set_error_mode(_OUT_TO_STDERR);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
#endif
    test_basic_commands();
    test_playback_and_audio_commands();
    test_line_framing_and_overflow();
    puts("PASS: uart_cmd parser, board controls, and line framing");
    return 0;
}
