#include "uart_cmd.h"
#include <inttypes.h>
#include <limits.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "alarm_clock.h"
#include "app_version.h"
#include "calendar_time.h"
#include "console.h"
#include "decoders/audio_format.h"
#include "display.h"
#include "net_service.h"
#include "player.h"
#include "player_config.h"
#include "player_ui.h"
#include "rtc_clock.h"

#define UART_CMD_LINE_CAPACITY 256U
#define UART_CMD_REPLY_CAPACITY 768U
#define UART_CMD_MAX_POLL_BYTES 512U
#define UART_CMD_DEFAULT_TRACK_LIMIT 16U
#define UART_CMD_MAX_TRACK_LIMIT 32U

static char rx_line[UART_CMD_LINE_CAPACITY];
static size_t rx_length;
static bool rx_overflow;
static char reply_buffer[UART_CMD_REPLY_CAPACITY];
static char path_buffer[PLAYER_PATH_CAPACITY];

static char ascii_lower(char ch)
{
    if (ch >= 'A' && ch <= 'Z') {
        return (char)(ch - 'A' + 'a');
    }
    return ch;
}

static bool equals_ci(const char *a, const char *b)
{
    if (a == NULL || b == NULL) {
        return false;
    }
    while (*a != '\0' && *b != '\0') {
        if (ascii_lower(*a) != ascii_lower(*b)) {
            return false;
        }
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static bool is_space(char ch)
{
    return ch == ' ' || ch == '\t';
}

static const char *skip_spaces(const char *p)
{
    while (*p != '\0' && is_space(*p)) {
        p++;
    }
    return p;
}

static bool next_token(const char **cursor, char *out, size_t capacity)
{
    const char *p = skip_spaces(*cursor);
    size_t len = 0U;
    if (*p == '\0' || out == NULL || capacity == 0U) {
        *cursor = p;
        return false;
    }
    if (*p == '"') {
        p++;
        while (*p != '\0' && *p != '"') {
            if (len + 1U >= capacity) {
                return false;
            }
            out[len++] = *p++;
        }
        if (*p != '"') {
            return false;
        }
        p++;
        if (*p != '\0' && !is_space(*p)) {
            return false;
        }
    } else {
        while (*p != '\0' && !is_space(*p)) {
            if (len + 1U >= capacity) {
                return false;
            }
            out[len++] = *p++;
        }
    }
    out[len] = '\0';
    *cursor = p;
    return true;
}

static bool has_more_tokens(const char *cursor)
{
    return *skip_spaces(cursor) != '\0';
}

static bool parse_u32(const char *text, uint32_t *out)
{
    uint64_t value = 0ULL;
    if (text == NULL || *text == '\0' || out == NULL) {
        return false;
    }
    while (*text != '\0') {
        if (*text < '0' || *text > '9') {
            return false;
        }
        value = value * 10ULL + (uint64_t)(unsigned char)(*text - '0');
        if (value > UINT32_MAX) {
            return false;
        }
        text++;
    }
    *out = (uint32_t)value;
    return true;
}

static bool parse_bool_toggle(const char *text, bool current, bool *out)
{
    if (equals_ci(text, "1") || equals_ci(text, "on") || equals_ci(text, "true")) {
        *out = true;
        return true;
    }
    if (equals_ci(text, "0") || equals_ci(text, "off") || equals_ci(text, "false")) {
        *out = false;
        return true;
    }
    if (equals_ci(text, "toggle")) {
        *out = !current;
        return true;
    }
    return false;
}

static bool parse_bool_strict(const char *text, bool *out)
{
    if (equals_ci(text, "1") || equals_ci(text, "on") || equals_ci(text, "true")) {
        *out = true;
        return true;
    }
    if (equals_ci(text, "0") || equals_ci(text, "off") || equals_ci(text, "false")) {
        *out = false;
        return true;
    }
    return false;
}

static bool parse_digits_u32(const char *text, size_t count, uint32_t *out)
{
    uint32_t val = 0U;
    size_t i;

    if (text == NULL || count == 0U || out == NULL) {
        return false;
    }
    for (i = 0U; i < count; ++i) {
        if (text[i] < '0' || text[i] > '9') {
            return false;
        }
        val = val * 10U + (uint32_t)(unsigned char)(text[i] - '0');
    }
    *out = val;
    return true;
}

static bool parse_ipv4_strict(const char *text, uint32_t *out)
{
    const char *p = text;
    uint32_t ip = 0U;
    uint32_t part;

    if (text == NULL || text[0] == '\0' || out == NULL) {
        return false;
    }
    for (part = 0U; part < 4U; ++part) {
        uint32_t octet = 0U;
        size_t digits = 0U;
        const char *start = p;

        while (*p >= '0' && *p <= '9') {
            if (digits >= 3U) {
                return false;
            }
            octet = octet * 10U + (uint32_t)(unsigned char)(*p - '0');
            digits++;
            p++;
        }
        if (digits == 0U || octet > 255U || (digits > 1U && start[0] == '0')) {
            return false;
        }
        ip = (ip << 8) | octet;
        if (part < 3U) {
            if (*p != '.') {
                return false;
            }
            p++;
        } else if (*p != '\0') {
            return false;
        }
    }
    if (ip == 0U || ip == 0xFFFFFFFFU) {
        return false;
    }
    *out = ip;
    return true;
}

static bool parse_date_ymd(const char *text, uint16_t *year, uint8_t *month, uint8_t *day)
{
    uint32_t y = 0U;
    uint32_t m = 0U;
    uint32_t d = 0U;

    if (text == NULL || strlen(text) != 10U || text[4] != '-' || text[7] != '-') {
        return false;
    }
    if (!parse_digits_u32(text, 4U, &y) ||
        !parse_digits_u32(text + 5U, 2U, &m) ||
        !parse_digits_u32(text + 8U, 2U, &d)) {
        return false;
    }
    if (y < 2000U || y > 2099U || m < 1U || m > 12U || d < 1U || d > 31U) {
        return false;
    }
    *year = (uint16_t)y;
    *month = (uint8_t)m;
    *day = (uint8_t)d;
    return true;
}

static bool parse_time_hms(const char *text, uint8_t *hour, uint8_t *minute, uint8_t *second)
{
    uint32_t h = 0U;
    uint32_t m = 0U;
    uint32_t s = 0U;

    if (text == NULL || strlen(text) != 8U || text[2] != ':' || text[5] != ':') {
        return false;
    }
    if (!parse_digits_u32(text, 2U, &h) ||
        !parse_digits_u32(text + 3U, 2U, &m) ||
        !parse_digits_u32(text + 6U, 2U, &s)) {
        return false;
    }
    if (h > 23U || m > 59U || s > 59U) {
        return false;
    }
    *hour = (uint8_t)h;
    *minute = (uint8_t)m;
    *second = (uint8_t)s;
    return true;
}

static bool parse_time_hm(const char *text, uint8_t *hour, uint8_t *minute)
{
    uint32_t h = 0U;
    uint32_t m = 0U;

    if (text == NULL || strlen(text) != 5U || text[2] != ':') {
        return false;
    }
    if (!parse_digits_u32(text, 2U, &h) ||
        !parse_digits_u32(text + 3U, 2U, &m)) {
        return false;
    }
    if (h > 23U || m > 59U) {
        return false;
    }
    *hour = (uint8_t)h;
    *minute = (uint8_t)m;
    return true;
}

static bool parse_tz_offset(const char *text, int16_t *out)
{
    const char *p = text;
    bool neg = false;
    const char *colon;
    int32_t total = 0;

    if (text == NULL || *p == '\0' || out == NULL) {
        return false;
    }
    if (*p == '+') {
        p++;
    } else if (*p == '-') {
        neg = true;
        p++;
    }
    if (*p == '\0') {
        return false;
    }
    colon = strchr(p, ':');
    if (colon != NULL) {
        size_t hdigits = (size_t)(colon - p);
        uint32_t h = 0U;
        uint32_t m = 0U;

        if (hdigits < 1U || hdigits > 2U || strlen(colon + 1U) != 2U) {
            return false;
        }
        if (!parse_digits_u32(p, hdigits, &h) || !parse_digits_u32(colon + 1U, 2U, &m)) {
            return false;
        }
        if (h > 14U || m > 59U) {
            return false;
        }
        total = (int32_t)(h * 60U + m);
    } else {
        size_t digits = strlen(p);
        uint32_t mag = 0U;

        if (digits < 1U || digits > 4U || !parse_digits_u32(p, digits, &mag)) {
            return false;
        }
        if (mag <= 14U) {
            total = (int32_t)(mag * 60U);
        } else if (mag < 30U) {
            return false;
        } else {
            total = (int32_t)mag;
        }
    }
    if (neg) {
        total = -total;
    }
    if (total < RTC_CLOCK_TZ_MIN_OFFSET || total > RTC_CLOCK_TZ_MAX_OFFSET) {
        return false;
    }
    *out = (int16_t)total;
    return true;
}

static void format_tz_offset(int16_t tz_min, char *buf, size_t cap)
{
    char sign = (tz_min < 0) ? '-' : '+';
    int32_t abs_min = (tz_min < 0) ? -(int32_t)tz_min : (int32_t)tz_min;

    (void)snprintf(buf, cap, "%c%02d:%02d",
                   sign, (int)(abs_min / 60), (int)(abs_min % 60));
}

static const char *alarm_source_token(uint8_t source)
{
    switch ((AlarmSource)source) {
    case ALARM_SOURCE_FAVORITES:   return "fav";
    case ALARM_SOURCE_LAST_TRACK:  return "last";
    case ALARM_SOURCE_TRACK_INDEX: return "index";
    default:                       return "fav";
    }
}

static void send_reply(const char *fmt, ...)
{
    va_list args;
    int length;
    va_start(args, fmt);
    length = vsnprintf(reply_buffer, sizeof reply_buffer, fmt, args);
    va_end(args);
    if (length > 0 && (size_t)length < sizeof reply_buffer) {
        (void)console_write((const unsigned char *)reply_buffer, (size_t)length);
    } else {
        static const unsigned char truncated[] = "[cmd] err - reason=reply_overflow\r\n";
        (void)console_write(truncated, sizeof truncated - 1U);
    }
}

static void send_error(const char *cmd, const char *reason)
{
    send_reply("[cmd] err %s reason=%s\r\n", cmd != NULL ? cmd : "-", reason);
}

static const char *control_error_reason(PlayerControlResult result)
{
    if (result == PLAYER_CONTROL_BUSY) {
        return "busy";
    }
    return "invalid";
}

static const char *state_name(PlayerState state)
{
    static const char *const names[] = {
        "STARTING", "PLAYING", "DRAINING", "STOPPED", "ERROR", "PAUSED"
    };
    return (unsigned int)state < (sizeof names / sizeof names[0]) ? names[state] : "UNKNOWN";
}

static const char *eq_name(AudioEqPreset preset)
{
    static const char *const names[] = {"flat", "bass", "vocal", "rock", "custom"};
    return (unsigned int)preset < (sizeof names / sizeof names[0]) ? names[preset] : "unknown";
}

static const char *route_name(AudioOutputRoute route)
{
    static const char *const names[] = {"hp", "spk", "both"};
    return (unsigned int)route < (sizeof names / sizeof names[0]) ? names[route] : "unknown";
}

static const char *codec_name(TrackCodec codec)
{
    switch (codec) {
    case TRACK_CODEC_MP3:
        return "mp3";
    case TRACK_CODEC_WAV:
    case TRACK_CODEC_WAV_EXT:
        return "wav";
    case TRACK_CODEC_AIFF:
        return "aiff";
    case TRACK_CODEC_FLAC:
        return "flac";
    case TRACK_CODEC_M4A:
        return "m4a";
    case TRACK_CODEC_APE:
        return "ape";
    case TRACK_CODEC_UNSUPPORTED:
        return "unsupported";
    default:
        return "unknown";
    }
}

static void handle_status(void)
{
    PlayerDiagnostics player;
    PlayerLibrary library;
    ConsoleDiagnostics console;
    uint32_t pos_ms = 0U;
    player_get_diagnostics(&player);
    player_get_library(&library);
    console_get_diagnostics(&console);
    if (player.sample_rate > 0U) {
        uint64_t ms = (player.consumed_frames * 1000ULL) / player.sample_rate;
        pos_ms = ms > UINT32_MAX ? UINT32_MAX : (uint32_t)ms;
    }
    send_reply(
        "[cmd] ok status state=%s gen=%" PRIu32 " pending=%u completed=%u"
        " vol=%" PRIu32 " mute=%u eq=%s route=%s"
        " pos_ms=%" PRIu32 " dur_ms=%" PRIu32 " seekable=%u codec=%s fs=%" PRIu32
        " lib=%u/%" PRIu32 " screen=%u usb=%u"
        " rx=%" PRIu32 "/%" PRIu32 "/%" PRIu32 "\r\n",
        state_name(player.state), player.generation,
        player.command_pending ? 1U : 0U, player.completed ? 1U : 0U,
        player.volume, player.muted ? 1U : 0U,
        eq_name(player.eq_preset), route_name(player.output_route),
        pos_ms, player.duration_ms, player.seekable ? 1U : 0U,
        codec_name(player.codec), player.sample_rate,
        (unsigned int)library.status, library.count,
        display_backlight_enabled() ? 1U : 0U,
        player.usb_msc.active ? 1U : 0U,
        console.rx_bytes, console.rx_overflows, console.rx_errors);
}

static const char *format_token_name(AudioFormat format)
{
    switch (format) {
    case AUDIO_FORMAT_FLAC:
        return "flac";
    case AUDIO_FORMAT_M4A:
        return "m4a";
    case AUDIO_FORMAT_MP3:
        return "mp3";
    case AUDIO_FORMAT_WAV:
        return "wav";
    case AUDIO_FORMAT_APE:
        return "ape";
    case AUDIO_FORMAT_AIFF:
        return "aiff";
    case AUDIO_FORMAT_UNKNOWN:
    default:
        return "none";
    }
}

static bool parse_format_token(const char *token, AudioFormat *out_format,
                               UiFormatFilter *out_filter, const char **out_name)
{
    if (equals_ci(token, "all")) {
        if (out_format != NULL) *out_format = AUDIO_FORMAT_UNKNOWN;
        if (out_filter != NULL) *out_filter = UI_FORMAT_FILTER_ALL;
        if (out_name != NULL) *out_name = "all";
        return true;
    }
    if (equals_ci(token, "flac")) {
        if (out_format != NULL) *out_format = AUDIO_FORMAT_FLAC;
        if (out_filter != NULL) *out_filter = UI_FORMAT_FILTER_FLAC;
        if (out_name != NULL) *out_name = "flac";
        return true;
    }
    if (equals_ci(token, "m4a")) {
        if (out_format != NULL) *out_format = AUDIO_FORMAT_M4A;
        if (out_filter != NULL) *out_filter = UI_FORMAT_FILTER_M4A;
        if (out_name != NULL) *out_name = "m4a";
        return true;
    }
    if (equals_ci(token, "mp3")) {
        if (out_format != NULL) *out_format = AUDIO_FORMAT_MP3;
        if (out_filter != NULL) *out_filter = UI_FORMAT_FILTER_MP3;
        if (out_name != NULL) *out_name = "mp3";
        return true;
    }
    if (equals_ci(token, "wav")) {
        if (out_format != NULL) *out_format = AUDIO_FORMAT_WAV;
        if (out_filter != NULL) *out_filter = UI_FORMAT_FILTER_WAV;
        if (out_name != NULL) *out_name = "wav";
        return true;
    }
    if (equals_ci(token, "ape")) {
        if (out_format != NULL) *out_format = AUDIO_FORMAT_APE;
        if (out_filter != NULL) *out_filter = UI_FORMAT_FILTER_APE;
        if (out_name != NULL) *out_name = "ape";
        return true;
    }
    if (equals_ci(token, "aiff") || equals_ci(token, "aif")) {
        if (out_format != NULL) *out_format = AUDIO_FORMAT_AIFF;
        if (out_filter != NULL) *out_filter = UI_FORMAT_FILTER_AIFF;
        if (out_name != NULL) *out_name = "aiff";
        return true;
    }
    return false;
}

static const char *ui_filter_token_name(UiFormatFilter filter)
{
    switch (filter) {
    case UI_FORMAT_FILTER_FLAC:
        return "flac";
    case UI_FORMAT_FILTER_M4A:
        return "m4a";
    case UI_FORMAT_FILTER_MP3:
        return "mp3";
    case UI_FORMAT_FILTER_WAV:
        return "wav";
    case UI_FORMAT_FILTER_APE:
        return "ape";
    case UI_FORMAT_FILTER_AIFF:
        return "aiff";
    case UI_FORMAT_FILTER_ALL:
    default:
        return "all";
    }
}

static const char *ui_screen_name(PlayerUiScreenId screen)
{
    switch (screen) {
    case PLAYER_UI_SCREEN_NOW:
        return "now";
    case PLAYER_UI_SCREEN_STATS:
        return "stats";
    case PLAYER_UI_SCREEN_USB:
        return "usb";
    case PLAYER_UI_SCREEN_AMBIENT:
        return "ambient";
    case PLAYER_UI_SCREEN_BOOT:
        return "boot";
    case PLAYER_UI_SCREEN_OTA:
        return "ota";
    case PLAYER_UI_SCREEN_LIBRARY:
    default:
        return "lib";
    }
}

static const char *ui_tab_name(PlayerUiTabId tab)
{
    switch (tab) {
    case PLAYER_UI_TAB_FORMATS:
        return "formats";
    case PLAYER_UI_TAB_FOLDERS:
        return "folders";
    case PLAYER_UI_TAB_PLAYLISTS:
        return "lists";
    case PLAYER_UI_TAB_FAVS:
        return "favs";
    case PLAYER_UI_TAB_ALL:
    default:
        return "all";
    }
}

static const char *queue_kind_name(PersistQueueKind kind)
{
    switch (kind) {
    case PERSIST_QUEUE_FOLDER:
        return "folder";
    case PERSIST_QUEUE_PLAYLIST:
        return "playlist";
    case PERSIST_QUEUE_FAVORITES:
        return "favs";
    case PERSIST_QUEUE_FORMAT:
        return "format";
    case PERSIST_QUEUE_ALL:
    default:
        return "all";
    }
}

static void handle_formats(const char *cursor)
{
    static const AudioFormat order[6] = {
        AUDIO_FORMAT_FLAC,
        AUDIO_FORMAT_APE,
        AUDIO_FORMAT_WAV,
        AUDIO_FORMAT_AIFF,
        AUDIO_FORMAT_M4A,
        AUDIO_FORMAT_MP3
    };
    PlayerLibrary library;
    uint32_t counts[AUDIO_FORMAT_COUNT];
    uint32_t i;

    if (has_more_tokens(cursor)) {
        send_error("formats", "bad_args");
        return;
    }
    player_get_library(&library);
    player_library_format_counts(counts);
    for (i = 0U; i < 6U; ++i) {
        AudioFormat fmt = order[i];
        send_reply("[cmd] item format=%s count=%" PRIu32 "\r\n",
                   format_token_name(fmt), counts[fmt]);
    }
    send_reply("[cmd] ok formats status=%u total=%" PRIu32
               " flac=%" PRIu32 " ape=%" PRIu32 " wav=%" PRIu32
               " aiff=%" PRIu32 " m4a=%" PRIu32 " mp3=%" PRIu32 "\r\n",
               (unsigned int)library.status, library.count,
               counts[AUDIO_FORMAT_FLAC], counts[AUDIO_FORMAT_APE],
               counts[AUDIO_FORMAT_WAV], counts[AUDIO_FORMAT_AIFF],
               counts[AUDIO_FORMAT_M4A], counts[AUDIO_FORMAT_MP3]);
}

static void handle_tracks(const char *cursor)
{
    PlayerLibrary library;
    char token[32];
    uint32_t offset = 0U;
    uint32_t limit = UART_CMD_DEFAULT_TRACK_LIMIT;
    uint32_t shown = 0U;
    uint32_t index;
    bool has_format = false;
    AudioFormat filter_fmt = AUDIO_FORMAT_UNKNOWN;
    const char *filter_name = "all";

    if (has_more_tokens(cursor)) {
        if (!next_token(&cursor, token, sizeof token)) {
            send_error("tracks", "bad_args");
            return;
        }
        if (parse_format_token(token, &filter_fmt, NULL, &filter_name)) {
            has_format = true;
            if (has_more_tokens(cursor)) {
                if (!next_token(&cursor, token, sizeof token) || !parse_u32(token, &offset)) {
                    send_error("tracks", "bad_args");
                    return;
                }
            }
        } else if (!parse_u32(token, &offset)) {
            send_error("tracks", "bad_args");
            return;
        }
    }
    if (has_more_tokens(cursor)) {
        if (!next_token(&cursor, token, sizeof token) || !parse_u32(token, &limit) ||
            limit == 0U || limit > UART_CMD_MAX_TRACK_LIMIT) {
            send_error("tracks", "bad_args");
            return;
        }
    }
    if (has_more_tokens(cursor)) {
        send_error("tracks", "bad_args");
        return;
    }
    player_get_library(&library);
    if (!has_format) {
        for (index = offset; index < library.count && shown < limit; ++index) {
            if (player_library_path(index, path_buffer, sizeof path_buffer)) {
                send_reply("[cmd] item index=%" PRIu32 " path=%s\r\n", index, path_buffer);
                shown++;
            }
        }
        send_reply("[cmd] ok tracks status=%u total=%" PRIu32 " shown=%" PRIu32 " offset=%" PRIu32 "\r\n",
                   (unsigned int)library.status, library.count, shown, offset);
        return;
    }
    {
        uint32_t matched = 0U;
        for (index = 0U; index < library.count; ++index) {
            if (!player_library_path(index, path_buffer, sizeof path_buffer)) {
                continue;
            }
            if (filter_fmt != AUDIO_FORMAT_UNKNOWN &&
                audio_format_from_path(path_buffer) != filter_fmt) {
                continue;
            }
            if (matched >= offset && shown < limit) {
                send_reply("[cmd] item index=%" PRIu32 " path=%s\r\n", index, path_buffer);
                shown++;
            }
            matched++;
        }
        send_reply("[cmd] ok tracks status=%u total=%" PRIu32 " shown=%" PRIu32
                   " offset=%" PRIu32 " format=%s\r\n",
                   (unsigned int)library.status, matched, shown, offset, filter_name);
    }
}

static void handle_ui(const char *cursor)
{
    char sub[32];
    char arg[32];

    if (!next_token(&cursor, sub, sizeof sub)) {
        send_error("ui", "bad_args");
        return;
    }
    if (equals_ci(sub, "status")) {
        PlayerUiBrowseState browse;
        if (has_more_tokens(cursor)) {
            send_error("ui", "bad_args");
            return;
        }
        player_ui_get_browse_state(&browse);
        send_reply("[cmd] ok ui screen=%s tab=%s opened_fmt=%s filter=%s"
                   " items=%" PRIu32 " queue_kind=%s queue_fmt=%s queue_len=%" PRIu32 "\r\n",
                   ui_screen_name(browse.screen),
                   ui_tab_name(browse.tab),
                   format_token_name(browse.opened_format),
                   ui_filter_token_name(browse.filter),
                   browse.total_items,
                   queue_kind_name(browse.queue_kind),
                   ui_filter_token_name(browse.queue_filter),
                   browse.queue_count);
        return;
    }
    if (!next_token(&cursor, arg, sizeof arg) || has_more_tokens(cursor)) {
        send_error("ui", "bad_args");
        return;
    }
    if (equals_ci(sub, "tab")) {
        PlayerUiTabId tab;
        if (equals_ci(arg, "all")) {
            tab = PLAYER_UI_TAB_ALL;
        } else if (equals_ci(arg, "formats") || equals_ci(arg, "fmt")) {
            tab = PLAYER_UI_TAB_FORMATS;
        } else if (equals_ci(arg, "folders")) {
            tab = PLAYER_UI_TAB_FOLDERS;
        } else if (equals_ci(arg, "lists") || equals_ci(arg, "playlists")) {
            tab = PLAYER_UI_TAB_PLAYLISTS;
        } else if (equals_ci(arg, "favs") || equals_ci(arg, "favorites")) {
            tab = PLAYER_UI_TAB_FAVS;
        } else {
            send_error("ui", "bad_args");
            return;
        }
        if (!player_ui_request_action(PLAYER_UI_ACTION_TAB, (uint32_t)tab)) {
            send_error("ui", "invalid");
            return;
        }
        send_reply("[cmd] ok ui tab=%s\r\n", ui_tab_name(tab));
    } else if (equals_ci(sub, "format")) {
        AudioFormat fmt = AUDIO_FORMAT_UNKNOWN;
        const char *name = "all";
        if (!parse_format_token(arg, &fmt, NULL, &name)) {
            send_error("ui", "bad_args");
            return;
        }
        if (!player_ui_request_action(PLAYER_UI_ACTION_FORMAT, (uint32_t)fmt)) {
            send_error("ui", "invalid");
            return;
        }
        send_reply("[cmd] ok ui format=%s\r\n", name);
    } else if (equals_ci(sub, "filter")) {
        UiFormatFilter filter = UI_FORMAT_FILTER_ALL;
        const char *name = "all";
        if (!parse_format_token(arg, NULL, &filter, &name)) {
            send_error("ui", "bad_args");
            return;
        }
        if (!player_ui_request_action(PLAYER_UI_ACTION_FILTER, (uint32_t)filter)) {
            send_error("ui", "invalid");
            return;
        }
        send_reply("[cmd] ok ui filter=%s\r\n", name);
    } else if (equals_ci(sub, "play")) {
        uint32_t row = 0U;
        if (!parse_u32(arg, &row)) {
            send_error("ui", "bad_args");
            return;
        }
        if (!player_ui_request_action(PLAYER_UI_ACTION_PLAY_ROW, row)) {
            send_error("ui", "invalid");
            return;
        }
        send_reply("[cmd] ok ui play=%" PRIu32 "\r\n", row);
    } else if (equals_ci(sub, "screen")) {
        PlayerUiScreenId screen;
        if (equals_ci(arg, "lib") || equals_ci(arg, "library")) {
            screen = PLAYER_UI_SCREEN_LIBRARY;
        } else if (equals_ci(arg, "now")) {
            screen = PLAYER_UI_SCREEN_NOW;
        } else if (equals_ci(arg, "stats")) {
            screen = PLAYER_UI_SCREEN_STATS;
        } else if (equals_ci(arg, "ambient")) {
            screen = PLAYER_UI_SCREEN_AMBIENT;
        } else {
            send_error("ui", "bad_args");
            return;
        }
        if (!player_ui_request_action(PLAYER_UI_ACTION_SCREEN, (uint32_t)screen)) {
            send_error("ui", "invalid");
            return;
        }
        send_reply("[cmd] ok ui screen=%s\r\n", ui_screen_name(screen));
    } else {
        send_error("ui", "bad_args");
    }
}

static void handle_playlists(const char *cursor)
{
    uint32_t count;
    uint32_t index;
    if (has_more_tokens(cursor)) {
        send_error("playlists", "bad_args");
        return;
    }
    count = player_playlist_count();
    for (index = 0U; index < count; ++index) {
        PlaylistInfo info;
        if (player_playlist_info(index, &info)) {
            send_reply(                       "[cmd] item index=%lu tracks=%u name=%s\r\n",
                       (unsigned long)index, (unsigned)info.count, info.name);
        }
    }
    send_reply("[cmd] ok playlists count=%" PRIu32 "\r\n", count);
}

static void handle_play(const char *cursor)
{
    char target[UART_CMD_LINE_CAPACITY];
    char start_token[32];
    uint32_t start_ms = 0U;
    uint32_t index = 0U;
    const char *play_path = target;
    PlayerControlResult result;

    if (!next_token(&cursor, target, sizeof target)) {
        send_error("play", "bad_args");
        return;
    }
    if (has_more_tokens(cursor)) {
        if (!next_token(&cursor, start_token, sizeof start_token) ||
            !parse_u32(start_token, &start_ms) || has_more_tokens(cursor)) {
            send_error("play", "bad_args");
            return;
        }
    }
    if (parse_u32(target, &index)) {
        if (!player_library_path(index, path_buffer, sizeof path_buffer)) {
            send_error("play", "not_found");
            return;
        }
        play_path = path_buffer;
    }
    result = player_request(PLAYER_COMMAND_PLAY, play_path, start_ms);
    if (result != PLAYER_CONTROL_OK) {
        send_error("play", control_error_reason(result));
        return;
    }
    player_ui_notify_remote_transport(false);
    send_reply("[cmd] ok play path=%s start_ms=%" PRIu32 "\r\n", play_path, start_ms);
}

static void handle_simple_player_cmd(const char *cmd, const char *cursor, PlayerCommand command)
{
    PlayerControlResult result;
    if (has_more_tokens(cursor)) {
        send_error(cmd, "bad_args");
        return;
    }
    result = player_request(command, NULL, 0U);
    if (result != PLAYER_CONTROL_OK) {
        send_error(cmd, control_error_reason(result));
        return;
    }
    if (command == PLAYER_COMMAND_STOP || command == PLAYER_COMMAND_PAUSE ||
        command == PLAYER_COMMAND_RESUME) {
        player_ui_notify_remote_transport(command == PLAYER_COMMAND_STOP);
    }
    send_reply("[cmd] ok %s\r\n", cmd);
}

static void handle_seek(const char *cursor)
{
    char token[32];
    uint32_t ms = 0U;
    PlayerControlResult result;
    if (!next_token(&cursor, token, sizeof token) || !parse_u32(token, &ms) ||
        has_more_tokens(cursor)) {
        send_error("seek", "bad_args");
        return;
    }
    result = player_request(PLAYER_COMMAND_SEEK, NULL, ms);
    if (result != PLAYER_CONTROL_OK) {
        send_error("seek", control_error_reason(result));
        return;
    }
    send_reply("[cmd] ok seek ms=%" PRIu32 "\r\n", ms);
}

static void handle_vol(const char *cursor)
{
    char token[32];
    uint32_t value = 0U;
    PlayerControlResult result;
    if (!next_token(&cursor, token, sizeof token) || !parse_u32(token, &value) ||
        value > 100U || has_more_tokens(cursor)) {
        send_error("vol", "bad_args");
        return;
    }
    result = player_request(PLAYER_COMMAND_VOLUME, NULL, value);
    if (result != PLAYER_CONTROL_OK) {
        send_error("vol", control_error_reason(result));
        return;
    }
    player_ui_notify_remote_volume();
    send_reply("[cmd] ok vol value=%" PRIu32 "\r\n", value);
}

static void handle_mute(const char *cursor)
{
    PlayerDiagnostics player;
    char token[32];
    bool next_muted;
    PlayerControlResult result;
    player_get_diagnostics(&player);
    if (!has_more_tokens(cursor)) {
        next_muted = !player.muted;
    } else if (!next_token(&cursor, token, sizeof token) || has_more_tokens(cursor) ||
               !parse_bool_toggle(token, player.muted, &next_muted)) {
        send_error("mute", "bad_args");
        return;
    }
    result = player_request(PLAYER_COMMAND_MUTE, NULL, next_muted ? 1U : 0U);
    if (result != PLAYER_CONTROL_OK) {
        send_error("mute", control_error_reason(result));
        return;
    }
    send_reply("[cmd] ok mute value=%u\r\n", next_muted ? 1U : 0U);
}

static void handle_eq(const char *cursor)
{
    char token[32];
    AudioEqPreset preset;
    PlayerControlResult result;
    if (!next_token(&cursor, token, sizeof token) || has_more_tokens(cursor)) {
        send_error("eq", "bad_args");
        return;
    }
    if (equals_ci(token, "flat") || equals_ci(token, "0")) {
        preset = AUDIO_EQ_FLAT;
    } else if (equals_ci(token, "bass") || equals_ci(token, "1")) {
        preset = AUDIO_EQ_BASS;
    } else if (equals_ci(token, "vocal") || equals_ci(token, "2")) {
        preset = AUDIO_EQ_VOCAL;
    } else if (equals_ci(token, "rock") || equals_ci(token, "3")) {
        preset = AUDIO_EQ_ROCK;
    } else if (equals_ci(token, "custom") || equals_ci(token, "4")) {
        preset = AUDIO_EQ_CUSTOM;
    } else {
        send_error("eq", "bad_args");
        return;
    }
    result = player_request(PLAYER_COMMAND_EQ, NULL, (uint32_t)preset);
    if (result != PLAYER_CONTROL_OK) {
        send_error("eq", control_error_reason(result));
        return;
    }
    send_reply("[cmd] ok eq preset=%s\r\n", eq_name(preset));
}

static void handle_route(const char *cursor)
{
    char token[32];
    AudioOutputRoute route;
    PlayerControlResult result;
    if (!next_token(&cursor, token, sizeof token) || has_more_tokens(cursor)) {
        send_error("route", "bad_args");
        return;
    }
    if (equals_ci(token, "hp") || equals_ci(token, "headphone") || equals_ci(token, "0")) {
        route = AUDIO_ROUTE_HEADPHONE;
    } else if (equals_ci(token, "spk") || equals_ci(token, "speaker") || equals_ci(token, "1")) {
        route = AUDIO_ROUTE_SPEAKER;
    } else if (equals_ci(token, "both") || equals_ci(token, "2")) {
        route = AUDIO_ROUTE_BOTH;
    } else {
        send_error("route", "bad_args");
        return;
    }
    result = player_request(PLAYER_COMMAND_ROUTE, NULL, (uint32_t)route);
    if (result != PLAYER_CONTROL_OK) {
        send_error("route", control_error_reason(result));
        return;
    }
    send_reply("[cmd] ok route value=%s\r\n", route_name(route));
}

static void handle_rescan(const char *cursor)
{
    PlayerControlResult result;
    if (has_more_tokens(cursor)) {
        send_error("rescan", "bad_args");
        return;
    }
    result = player_scan_library();
    if (result != PLAYER_CONTROL_OK) {
        send_error("rescan", control_error_reason(result));
        return;
    }
    send_reply("[cmd] ok rescan\r\n");
}

static void handle_screen(const char *cursor)
{
    char token[32];
    bool next_on;
    bool current = display_backlight_enabled();
    if (!has_more_tokens(cursor)) {
        next_on = !current;
    } else if (!next_token(&cursor, token, sizeof token) || has_more_tokens(cursor) ||
               !parse_bool_toggle(token, current, &next_on)) {
        send_error("screen", "bad_args");
        return;
    }
    display_set_backlight(next_on);
    send_reply("[cmd] ok screen on=%u\r\n", display_backlight_enabled() ? 1U : 0U);
}

static void handle_usb(const char *cursor)
{
    char token[32];
    bool enable;
    PlayerControlResult result;
    if (!next_token(&cursor, token, sizeof token) || has_more_tokens(cursor) ||
        !parse_bool_strict(token, &enable)) {
        send_error("usb", "bad_args");
        return;
    }
    result = player_request(PLAYER_COMMAND_USB_MSC, NULL, enable ? 1U : 0U);
    if (result != PLAYER_CONTROL_OK) {
        send_error("usb", control_error_reason(result));
        return;
    }
    send_reply("[cmd] ok usb enable=%u\r\n", enable ? 1U : 0U);
}

static void handle_net(const char *cursor)
{
    NetServiceDiagnostics d;
    if (has_more_tokens(cursor)) {
        send_error("net", "bad_args");
        return;
    }
    net_service_get_diagnostics(&d);
    send_reply(
        "[cmd] ok net link=%u speed=%" PRIu32
        " ip=%u.%u.%u.%u mask=%u.%u.%u.%u gw=%u.%u.%u.%u"
        " mac=%02x:%02x:%02x:%02x:%02x:%02x"
        " dhcp=%s rx=%" PRIu32 " tx=%" PRIu32
        " http=%" PRIu32 " ota=%s err=%" PRIu32 "\r\n",
        d.link_up ? 1U : 0U, d.speed_mbps,
        (unsigned)((d.ip >> 24) & 0xFFU), (unsigned)((d.ip >> 16) & 0xFFU),
        (unsigned)((d.ip >> 8) & 0xFFU), (unsigned)(d.ip & 0xFFU),
        (unsigned)((d.mask >> 24) & 0xFFU), (unsigned)((d.mask >> 16) & 0xFFU),
        (unsigned)((d.mask >> 8) & 0xFFU), (unsigned)(d.mask & 0xFFU),
        (unsigned)((d.gw >> 24) & 0xFFU), (unsigned)((d.gw >> 16) & 0xFFU),
        (unsigned)((d.gw >> 8) & 0xFFU), (unsigned)(d.gw & 0xFFU),
        (unsigned)d.mac[0], (unsigned)d.mac[1], (unsigned)d.mac[2],
        (unsigned)d.mac[3], (unsigned)d.mac[4], (unsigned)d.mac[5],
        d.dhcp_state != NULL ? d.dhcp_state : "IDLE",
        d.rx_frames, d.tx_frames, d.http_requests,
        d.ota_state != NULL ? d.ota_state : "IDLE",
        d.eth_errors);
}

static void handle_time(const char *cursor)
{
    PlayerUiAlarmSnapshot snap;
    RtcClockDiagnostics rtc_diag;
    NetServiceDiagnostics net_diag;
    char sub[32];
    char tz_buf[12];

    player_ui_get_alarm_snapshot(&snap);
    if (!has_more_tokens(cursor)) {
        uint32_t utc_epoch = 0U;
        RtcDateTime utc_dt;
        RtcDateTime local_dt;
        char utc_buf[24];
        char local_buf[24];
        bool valid;

        memset(&utc_dt, 0, sizeof utc_dt);
        memset(&local_dt, 0, sizeof local_dt);
        rtc_clock_get_diagnostics(&rtc_diag);
        net_service_get_diagnostics(&net_diag);
        format_tz_offset(snap.tz_offset_min, tz_buf, sizeof tz_buf);
        valid = rtc_clock_is_valid() && rtc_clock_get_utc(&utc_epoch) &&
                calendar_utc_to_datetime(utc_epoch, &utc_dt) &&
                calendar_utc_to_local(utc_epoch, snap.tz_offset_min, &local_dt);
        if (valid) {
            (void)snprintf(utc_buf, sizeof utc_buf, "%04u-%02u-%02uT%02u:%02u:%02uZ",
                           (unsigned)utc_dt.year, (unsigned)utc_dt.month, (unsigned)utc_dt.day,
                           (unsigned)utc_dt.hour, (unsigned)utc_dt.minute, (unsigned)utc_dt.second);
            (void)snprintf(local_buf, sizeof local_buf, "%04u-%02u-%02u %02u:%02u:%02u",
                           (unsigned)local_dt.year, (unsigned)local_dt.month, (unsigned)local_dt.day,
                           (unsigned)local_dt.hour, (unsigned)local_dt.minute, (unsigned)local_dt.second);
        } else {
            utc_buf[0] = '-';
            utc_buf[1] = '\0';
            local_buf[0] = '-';
            local_buf[1] = '\0';
        }
        send_reply("[cmd] ok time valid=%u utc=%s local=%s tz=%s src=%s rtc=%s sntp=%s\r\n",
                   valid ? 1U : 0U, utc_buf, local_buf, tz_buf,
                   rtc_clock_source_name(rtc_diag.time_source),
                   rtc_clock_osc_name(rtc_diag.osc),
                   net_diag.sntp_state != NULL ? net_diag.sntp_state : "IDLE");
        return;
    }

    if (!next_token(&cursor, sub, sizeof sub)) {
        send_error("time", "bad_args");
        return;
    }
    if (equals_ci(sub, "set")) {
        char date_tok[32];
        char time_tok[32];
        RtcDateTime local_dt;
        RtcDateTime utc_dt;
        uint32_t utc_epoch = 0U;

        memset(&local_dt, 0, sizeof local_dt);
        if (!next_token(&cursor, date_tok, sizeof date_tok) ||
            !next_token(&cursor, time_tok, sizeof time_tok) ||
            has_more_tokens(cursor) ||
            !parse_date_ymd(date_tok, &local_dt.year, &local_dt.month, &local_dt.day) ||
            !parse_time_hms(time_tok, &local_dt.hour, &local_dt.minute, &local_dt.second) ||
            !calendar_local_to_utc(&local_dt, snap.tz_offset_min, &utc_epoch) ||
            !calendar_utc_to_datetime(utc_epoch, &utc_dt)) {
            send_error("time", "bad_args");
            return;
        }
        if (!rtc_clock_set_utc(utc_epoch, RTC_TIME_SRC_MANUAL)) {
            send_error("time", "rtc_error");
            return;
        }
        net_service_on_manual_time_set();
        send_reply("[cmd] ok time set utc=%04u-%02u-%02uT%02u:%02u:%02uZ"
                   " local=%04u-%02u-%02u %02u:%02u:%02u\r\n",
                   (unsigned)utc_dt.year, (unsigned)utc_dt.month, (unsigned)utc_dt.day,
                   (unsigned)utc_dt.hour, (unsigned)utc_dt.minute, (unsigned)utc_dt.second,
                   (unsigned)local_dt.year, (unsigned)local_dt.month, (unsigned)local_dt.day,
                   (unsigned)local_dt.hour, (unsigned)local_dt.minute, (unsigned)local_dt.second);
    } else if (equals_ci(sub, "tz")) {
        char arg[32];
        int16_t tz_min = 0;

        if (!next_token(&cursor, arg, sizeof arg) || has_more_tokens(cursor) ||
            !parse_tz_offset(arg, &tz_min)) {
            send_error("time", "bad_args");
            return;
        }
        if (!player_ui_set_time_prefs(true, tz_min, false, 0U)) {
            send_error("time", "invalid");
            return;
        }
        format_tz_offset(tz_min, tz_buf, sizeof tz_buf);
        send_reply("[cmd] ok time tz=%s min=%d\r\n", tz_buf, (int)tz_min);
    } else if (equals_ci(sub, "sync")) {
        if (!has_more_tokens(cursor)) {
            net_service_request_time_sync();
            send_reply("[cmd] ok time sync\r\n");
        } else {
            char arg[32];
            uint32_t ip = 0U;
            bool is_auto;

            if (!next_token(&cursor, arg, sizeof arg) || has_more_tokens(cursor)) {
                send_error("time", "bad_args");
                return;
            }
            is_auto = equals_ci(arg, "auto");
            if (!is_auto && !parse_ipv4_strict(arg, &ip)) {
                send_error("time", "bad_args");
                return;
            }
            if (!player_ui_set_time_prefs(false, 0, true, ip)) {
                send_error("time", "invalid");
                return;
            }
            net_service_set_pending_ntp_ip(ip);
            net_service_request_time_sync();
            send_reply("[cmd] ok time sync ntp=%s\r\n", is_auto ? "auto" : arg);
        }
    } else {
        send_error("time", "bad_args");
    }
}

static void handle_alarm(const char *cursor)
{
    PlayerUiAlarmSnapshot snap;
    AlarmConfig cfg;
    char sub[32];

    player_ui_get_alarm_snapshot(&snap);
    if (!has_more_tokens(cursor)) {
        send_reply("[cmd] ok alarm enabled=%u time=%02u:%02u repeat=%s source=%s"
                   " index=%u vol=%u state=%s\r\n",
                   snap.enabled ? 1U : 0U,
                   (unsigned)snap.hour, (unsigned)snap.minute,
                   alarm_clock_repeat_name(snap.repeat),
                   alarm_source_token(snap.source),
                   (unsigned)snap.track_index,
                   (unsigned)snap.volume,
                   alarm_clock_state_name((AlarmState)snap.state));
        return;
    }

    if (!next_token(&cursor, sub, sizeof sub)) {
        send_error("alarm", "bad_args");
        return;
    }
    cfg.enabled = snap.enabled;
    cfg.hour = snap.hour;
    cfg.minute = snap.minute;
    cfg.repeat = snap.repeat;
    cfg.source = snap.source;
    cfg.volume = (snap.volume >= ALARM_MIN_VOLUME && snap.volume <= ALARM_MAX_VOLUME)
                 ? snap.volume : 55U;
    cfg.track_index = snap.track_index;

    if (equals_ci(sub, "set")) {
        char tok[32];

        if (!next_token(&cursor, tok, sizeof tok) ||
            !parse_time_hm(tok, &cfg.hour, &cfg.minute)) {
            send_error("alarm", "bad_args");
            return;
        }
        cfg.enabled = true;
        if (has_more_tokens(cursor)) {
            if (!next_token(&cursor, tok, sizeof tok)) {
                send_error("alarm", "bad_args");
                return;
            }
            if (equals_ci(tok, "once")) {
                cfg.repeat = (uint8_t)ALARM_REPEAT_ONCE;
            } else if (equals_ci(tok, "daily")) {
                cfg.repeat = (uint8_t)ALARM_REPEAT_DAILY;
            } else if (equals_ci(tok, "weekdays")) {
                cfg.repeat = (uint8_t)ALARM_REPEAT_WEEKDAYS;
            } else {
                send_error("alarm", "bad_args");
                return;
            }
        }
        if (has_more_tokens(cursor)) {
            uint32_t idx = 0U;
            if (!next_token(&cursor, tok, sizeof tok)) {
                send_error("alarm", "bad_args");
                return;
            }
            if (equals_ci(tok, "fav")) {
                cfg.source = (uint8_t)ALARM_SOURCE_FAVORITES;
            } else if (equals_ci(tok, "last")) {
                cfg.source = (uint8_t)ALARM_SOURCE_LAST_TRACK;
            } else if (parse_u32(tok, &idx) && idx <= UINT16_MAX) {
                cfg.source = (uint8_t)ALARM_SOURCE_TRACK_INDEX;
                cfg.track_index = (uint16_t)idx;
            } else {
                send_error("alarm", "bad_args");
                return;
            }
        }
        if (has_more_tokens(cursor)) {
            uint32_t vol = 0U;
            if (!next_token(&cursor, tok, sizeof tok) ||
                !parse_u32(tok, &vol) ||
                vol < ALARM_MIN_VOLUME || vol > ALARM_MAX_VOLUME) {
                send_error("alarm", "bad_args");
                return;
            }
            cfg.volume = (uint8_t)vol;
        }
        if (has_more_tokens(cursor) || !alarm_clock_config_valid(&cfg)) {
            send_error("alarm", "bad_args");
            return;
        }
        if (!player_ui_set_alarm_config(&cfg)) {
            send_error("alarm", "invalid");
            return;
        }
        send_reply("[cmd] ok alarm enabled=%u time=%02u:%02u repeat=%s source=%s"
                   " index=%u vol=%u\r\n",
                   cfg.enabled ? 1U : 0U,
                   (unsigned)cfg.hour, (unsigned)cfg.minute,
                   alarm_clock_repeat_name(cfg.repeat),
                   alarm_source_token(cfg.source),
                   (unsigned)cfg.track_index,
                   (unsigned)cfg.volume);
    } else if (equals_ci(sub, "on") || equals_ci(sub, "off")) {
        if (has_more_tokens(cursor)) {
            send_error("alarm", "bad_args");
            return;
        }
        cfg.enabled = equals_ci(sub, "on");
        if (!alarm_clock_config_valid(&cfg)) {
            send_error("alarm", "bad_args");
            return;
        }
        if (!player_ui_set_alarm_config(&cfg)) {
            send_error("alarm", "invalid");
            return;
        }
        send_reply("[cmd] ok alarm enabled=%u\r\n", cfg.enabled ? 1U : 0U);
    } else if (equals_ci(sub, "snooze")) {
        if (has_more_tokens(cursor)) {
            send_error("alarm", "bad_args");
            return;
        }
        if (!player_ui_request_action(PLAYER_UI_ACTION_ALARM_SNOOZE, 0U)) {
            send_error("alarm", "invalid");
            return;
        }
        send_reply("[cmd] ok alarm snooze\r\n");
    } else if (equals_ci(sub, "dismiss")) {
        if (has_more_tokens(cursor)) {
            send_error("alarm", "bad_args");
            return;
        }
        if (!player_ui_request_action(PLAYER_UI_ACTION_ALARM_DISMISS, 0U)) {
            send_error("alarm", "invalid");
            return;
        }
        send_reply("[cmd] ok alarm dismiss\r\n");
    } else {
        send_error("alarm", "bad_args");
    }
}

static const char *net_audio_mode_name(uint8_t mode)
{
    switch ((PlayerUiNetAudioMode)mode) {
    case PLAYER_UI_NET_AUDIO_UDP:   return "UDP";
    case PLAYER_UI_NET_AUDIO_WS:    return "WS";
    case PLAYER_UI_NET_AUDIO_RADIO: return "RADIO";
    case PLAYER_UI_NET_AUDIO_IDLE:
    default:                        return "IDLE";
    }
}

static void handle_netaudio(const char *cursor)
{
    char sub[32];

    if (!has_more_tokens(cursor)) {
        NetServiceAudioStatus st;
        net_service_get_audio_status(&st);
        send_reply("[cmd] ok netaudio mode=%s en=%u rate=%" PRIu32 " fill=%u"
                   " pkts=%" PRIu32 " lost=%" PRIu32 " underrun=%" PRIu32 " title=%s\r\n",
                   net_audio_mode_name(st.mode),
                   st.enabled ? 1U : 0U,
                   st.sample_rate,
                   (unsigned)st.fill_pct,
                   st.packets_rx,
                   st.packets_lost,
                   st.underruns,
                   st.title[0] != '\0' ? st.title : "-");
        return;
    }
    if (!next_token(&cursor, sub, sizeof sub) || has_more_tokens(cursor)) {
        send_error("netaudio", "bad_args");
        return;
    }
    if (equals_ci(sub, "on")) {
        net_service_set_audio_enabled(true);
        send_reply("[cmd] ok netaudio en=1\r\n");
    } else if (equals_ci(sub, "off")) {
        net_service_set_audio_enabled(false);
        send_reply("[cmd] ok netaudio en=0\r\n");
    } else if (equals_ci(sub, "stop")) {
        net_service_stop_audio();
        send_reply("[cmd] ok netaudio stopped\r\n");
    } else {
        send_error("netaudio", "bad_args");
    }
}

static void handle_radio(const char *cursor)
{
    char sub[32];

    if (!next_token(&cursor, sub, sizeof sub)) {
        send_error("radio", "bad_args");
        return;
    }
    if (equals_ci(sub, "play")) {
        char url[UART_CMD_LINE_CAPACITY];
        char err[64];
        if (!next_token(&cursor, url, sizeof url) || has_more_tokens(cursor)) {
            send_error("radio", "bad_args");
            return;
        }
        err[0] = '\0';
        if (!net_service_radio_play(url, err, sizeof err)) {
            send_error("radio", err[0] != '\0' ? err : "invalid");
            return;
        }
        send_reply("[cmd] ok radio url=%s\r\n", url);
    } else if (equals_ci(sub, "stop")) {
        if (has_more_tokens(cursor)) {
            send_error("radio", "bad_args");
            return;
        }
        net_service_stop_audio();
        send_reply("[cmd] ok radio stopped\r\n");
    } else {
        send_error("radio", "bad_args");
    }
}

static void handle_sd(const char *cursor)
{
    NetServiceSdStatus st;

    if (has_more_tokens(cursor)) {
        send_error("sd", "bad_args");
        return;
    }
    net_service_get_sd_status(&st);
    send_reply("[cmd] ok sd mounted=%u free=%" PRIu32 "MB total=%" PRIu32
               "MB state=%s rx=%" PRIu32 " total=%" PRIu32 "\r\n",
               st.mounted ? 1U : 0U,
               st.free_mb,
               st.total_mb,
               st.state != NULL ? st.state : "IDLE",
               st.received,
               st.total);
}

void uart_cmd_reset(void)
{
    rx_length = 0U;
    rx_overflow = false;
    rx_line[0] = '\0';
}

void uart_cmd_process_line(const char *line)
{
    char verb[32];
    const char *cursor = line;
    if (line == NULL) {
        return;
    }
    if (!has_more_tokens(cursor)) {
        return;
    }
    if (!next_token(&cursor, verb, sizeof verb)) {
        send_error("-", "bad_args");
        return;
    }
    if (equals_ci(verb, "ping")) {
        if (has_more_tokens(cursor)) {
            send_error("ping", "bad_args");
        } else {
            send_reply("[cmd] ok ping\r\n");
        }
    } else if (equals_ci(verb, "help")) {
        if (has_more_tokens(cursor)) {
            send_error("help", "bad_args");
        } else {
            send_reply("[cmd] ok help cmds=ping,status,tracks,playlists,play,pause,resume,"
                       "stop,seek,vol,mute,eq,route,rescan,screen,usb,net,time,alarm,"
                       "netaudio,radio,sd,formats,ui,version,help\r\n");
        }
    } else if (equals_ci(verb, "version")) {
        if (has_more_tokens(cursor)) {
            send_error("version", "bad_args");
        } else {
            const AppVersionDescriptor *ver = app_version_descriptor();
            send_reply("[cmd] ok version fw=%s major=%u minor=%u patch=%u sec=%u built=\"%s\" host=%s\r\n",
                       ver->text, (unsigned)ver->major, (unsigned)ver->minor,
                       (unsigned)ver->patch, (unsigned)ver->security_counter,
                       app_build_timestamp(), app_build_host());
        }
    } else if (equals_ci(verb, "status")) {
        if (has_more_tokens(cursor)) {
            send_error("status", "bad_args");
        } else {
            handle_status();
        }
    } else if (equals_ci(verb, "formats")) {
        handle_formats(cursor);
    } else if (equals_ci(verb, "tracks")) {
        handle_tracks(cursor);
    } else if (equals_ci(verb, "ui")) {
        handle_ui(cursor);
    } else if (equals_ci(verb, "playlists")) {
        handle_playlists(cursor);
    } else if (equals_ci(verb, "play")) {
        handle_play(cursor);
    } else if (equals_ci(verb, "pause")) {
        handle_simple_player_cmd("pause", cursor, PLAYER_COMMAND_PAUSE);
    } else if (equals_ci(verb, "resume")) {
        handle_simple_player_cmd("resume", cursor, PLAYER_COMMAND_RESUME);
    } else if (equals_ci(verb, "stop")) {
        handle_simple_player_cmd("stop", cursor, PLAYER_COMMAND_STOP);
    } else if (equals_ci(verb, "seek")) {
        handle_seek(cursor);
    } else if (equals_ci(verb, "vol") || equals_ci(verb, "volume")) {
        handle_vol(cursor);
    } else if (equals_ci(verb, "mute")) {
        handle_mute(cursor);
    } else if (equals_ci(verb, "eq")) {
        handle_eq(cursor);
    } else if (equals_ci(verb, "route")) {
        handle_route(cursor);
    } else if (equals_ci(verb, "rescan")) {
        handle_rescan(cursor);
    } else if (equals_ci(verb, "screen")) {
        handle_screen(cursor);
    } else if (equals_ci(verb, "usb")) {
        handle_usb(cursor);
    } else if (equals_ci(verb, "net")) {
        handle_net(cursor);
    } else if (equals_ci(verb, "time")) {
        handle_time(cursor);
    } else if (equals_ci(verb, "alarm")) {
        handle_alarm(cursor);
    } else if (equals_ci(verb, "netaudio")) {
        handle_netaudio(cursor);
    } else if (equals_ci(verb, "radio")) {
        handle_radio(cursor);
    } else if (equals_ci(verb, "sd")) {
        handle_sd(cursor);
    } else {
        send_error(verb, "unknown_cmd");
    }
}

bool uart_cmd_poll(void)
{
    uint8_t byte;
    uint32_t processed = 0U;
    bool handled = false;
    while (processed < UART_CMD_MAX_POLL_BYTES && console_read_byte(&byte)) {
        processed++;
        if (byte == '\r' || byte == '\n') {
            if (rx_overflow) {
                rx_overflow = false;
                rx_length = 0U;
                send_error("-", "line_too_long");
                handled = true;
            } else if (rx_length > 0U) {
                rx_line[rx_length] = '\0';
                rx_length = 0U;
                uart_cmd_process_line(rx_line);
                handled = true;
            }
        } else if (byte == '\b' || byte == 0x7FU) {
            if (!rx_overflow && rx_length > 0U) {
                rx_length--;
            }
        } else if (byte == '\t' || byte >= 0x20U) {
            if (!rx_overflow) {
                if (rx_length + 1U < sizeof rx_line) {
                    rx_line[rx_length++] = (char)byte;
                } else {
                    rx_overflow = true;
                }
            }
        }
    }
    return handled;
}
