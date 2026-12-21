#include "net_service.h"

#include <inttypes.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#ifdef __ICCARM__
#include "stm32f7xx_hal.h"
#endif

#include "app_version.h"
#include "audio_eq.h"
#include "board.h"
#include "decoders/audio_format.h"
#include "display.h"
#include "eth_net.h"
#include "net_core.h"
#include "net_dhcp.h"
#include "net_http.h"
#include "net_mdns.h"
#include "net_ota.h"
#include "net_tcp.h"
#include "net_webui_asset.h"
#include "os.h"
#include "player.h"
#include "player_config.h"
#include "player_ui.h"
#include "playlist.h"

#define NET_SERVICE_HTTP_PORT        80U
#define NET_SERVICE_LINK_POLL_MS     500U
#define NET_SERVICE_MAX_RX_PER_POLL  16U
#define NET_SERVICE_DEFAULT_LIMIT    16U
#define NET_SERVICE_MAX_LIMIT        32U
#define NET_SERVICE_TRACKS_HDR_RESV  80U
#define NET_SERVICE_HOSTNAME         "mp3player"

/* Small core protocol instances stay in internal RAM (~11.6 KiB). */
static NetCore s_core;
static NetDhcp s_dhcp;
static NetMdns s_mdns;
static NetTcp s_tcp;

/* Large post-display_init() task-only objects live in .sdram (~19.7 KiB). */
#ifdef __ICCARM__
#pragma location = ".sdram"
__no_init
#endif
static NetHttp s_http;
#ifdef __ICCARM__
#pragma location = ".sdram"
__no_init
#endif
static NetOta s_ota;
#ifdef __ICCARM__
#pragma location = ".sdram"
__no_init
#endif
static uint8_t s_rx_frame_buf[NET_FRAME_MAX];
#ifdef __ICCARM__
#pragma location = ".sdram"
__no_init
#endif
static char s_path_scratch[PLAYER_PATH_CAPACITY];

static bool s_initialized;
static bool s_eth_ready;
static bool s_link_polled_once;
static bool s_cached_link_up;
static uint32_t s_cached_speed_mbps;
static uint32_t s_last_link_poll_ms;
static uint32_t s_last_now_ms;
static bool s_ui_summary_pushed;
static PlayerUiNetSummary s_last_ui_summary;

#ifdef TEST_NET_SERVICE
static NetServiceTestHooks s_test_hooks;

void net_service_test_set_hooks(const NetServiceTestHooks *hooks)
{
    if (hooks == NULL) {
        memset(&s_test_hooks, 0, sizeof s_test_hooks);
    } else {
        s_test_hooks = *hooks;
    }
}

static uint32_t net_service_now_ms(void)
{
    if (s_test_hooks.now_ms != NULL) {
        return s_test_hooks.now_ms(s_test_hooks.ctx);
    }
    return s_last_now_ms;
}
#else
static uint32_t net_service_now_ms(void)
{
    return os_time_ms();
}
#endif

static void copy_str(char *dst, size_t cap, const char *src)
{
    size_t len;

    if (dst == NULL || cap == 0U) {
        return;
    }
    if (src == NULL) {
        dst[0] = '\0';
        return;
    }
    len = strlen(src);
    if (len >= cap) {
        len = cap - 1U;
    }
    if (len > 0U) {
        memcpy(dst, src, len);
    }
    dst[len] = '\0';
}

static char ascii_lower(char ch)
{
    if (ch >= 'A' && ch <= 'Z') {
        return (char)(ch - 'A' + 'a');
    }
    return ch;
}

static bool str_eq_ci(const char *a, const char *b)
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

static bool contains_ci(const char *haystack, const char *needle)
{
    size_t nlen;
    const char *p;

    if (needle == NULL || needle[0] == '\0') {
        return true;
    }
    if (haystack == NULL) {
        return false;
    }
    nlen = strlen(needle);
    for (p = haystack; *p != '\0'; ++p) {
        size_t i = 0U;
        while (i < nlen && p[i] != '\0' &&
               ascii_lower(p[i]) == ascii_lower(needle[i])) {
            i++;
        }
        if (i == nlen) {
            return true;
        }
    }
    return false;
}

static void format_ipv4(uint32_t ip, char *buf, size_t cap)
{
    if (buf == NULL || cap == 0U) {
        return;
    }
    (void)snprintf(buf, cap, "%u.%u.%u.%u",
                   (unsigned)((ip >> 24) & 0xFFU),
                   (unsigned)((ip >> 16) & 0xFFU),
                   (unsigned)((ip >> 8) & 0xFFU),
                   (unsigned)(ip & 0xFFU));
}

static const char *dhcp_state_name(NetDhcpState state)
{
    switch (state) {
    case NET_DHCP_IDLE:       return "IDLE";
    case NET_DHCP_SELECTING:  return "SELECTING";
    case NET_DHCP_REQUESTING: return "REQUESTING";
    case NET_DHCP_BOUND:      return "BOUND";
    case NET_DHCP_RENEWING:   return "RENEWING";
    case NET_DHCP_LINKLOCAL:  return "LINKLOCAL";
    default:                  return "IDLE";
    }
}

static const char *player_state_name(PlayerState state)
{
    static const char *const k_names[] = {
        "STARTING", "PLAYING", "DRAINING", "STOPPED", "ERROR", "PAUSED"
    };
    return ((unsigned int)state < (sizeof k_names / sizeof k_names[0]))
           ? k_names[state]
           : "STOPPED";
}

static const char *play_mode_name(uint8_t mode)
{
    switch (mode) {
    case 1U:  return "repeat_all";
    case 2U:  return "repeat_one";
    case 3U:  return "shuffle";
    case 0U:
    default:  return "seq";
    }
}

static const char *route_name(AudioOutputRoute route)
{
    switch (route) {
    case AUDIO_ROUTE_SPEAKER:   return "spk";
    case AUDIO_ROUTE_BOTH:      return "both";
    case AUDIO_ROUTE_HEADPHONE:
    default:                    return "hp";
    }
}

static const char *eq_preset_name(AudioEqPreset preset)
{
    switch (preset) {
    case AUDIO_EQ_BASS:   return "bass";
    case AUDIO_EQ_VOCAL:  return "vocal";
    case AUDIO_EQ_ROCK:   return "rock";
    case AUDIO_EQ_CUSTOM: return "custom";
    case AUDIO_EQ_FLAT:
    default:              return "flat";
    }
}

static const char *codec_format_name(TrackCodec codec)
{
    switch (codec) {
    case TRACK_CODEC_MP3:     return "mp3";
    case TRACK_CODEC_WAV:
    case TRACK_CODEC_WAV_EXT: return "wav";
    case TRACK_CODEC_AIFF:    return "aiff";
    case TRACK_CODEC_FLAC:    return "flac";
    case TRACK_CODEC_M4A:     return "m4a";
    case TRACK_CODEC_APE:     return "ape";
    default:                  return "";
    }
}

static const char *format_token_name(AudioFormat fmt)
{
    switch (fmt) {
    case AUDIO_FORMAT_FLAC: return "flac";
    case AUDIO_FORMAT_M4A:  return "m4a";
    case AUDIO_FORMAT_MP3:  return "mp3";
    case AUDIO_FORMAT_WAV:  return "wav";
    case AUDIO_FORMAT_APE:  return "ape";
    case AUDIO_FORMAT_AIFF: return "aiff";
    default:                return "";
    }
}

static bool parse_format_query(const char *text, AudioFormat *out_fmt, bool *match_all)
{
    *match_all = false;
    *out_fmt = AUDIO_FORMAT_UNKNOWN;
    if (text == NULL || text[0] == '\0' || str_eq_ci(text, "all")) {
        *match_all = true;
        return true;
    }
    if (str_eq_ci(text, "mp3"))  { *out_fmt = AUDIO_FORMAT_MP3;  return true; }
    if (str_eq_ci(text, "flac")) { *out_fmt = AUDIO_FORMAT_FLAC; return true; }
    if (str_eq_ci(text, "wav"))  { *out_fmt = AUDIO_FORMAT_WAV;  return true; }
    if (str_eq_ci(text, "m4a"))  { *out_fmt = AUDIO_FORMAT_M4A;  return true; }
    if (str_eq_ci(text, "ape"))  { *out_fmt = AUDIO_FORMAT_APE;  return true; }
    if (str_eq_ci(text, "aiff") || str_eq_ci(text, "aif")) {
        *out_fmt = AUDIO_FORMAT_AIFF;
        return true;
    }
    return false;
}

static bool parse_u32_strict(const char *text, uint32_t *out)
{
    uint64_t val = 0ULL;

    if (text == NULL || text[0] == '\0' || out == NULL) {
        return false;
    }
    while (*text != '\0') {
        if (*text < '0' || *text > '9') {
            return false;
        }
        val = val * 10ULL + (uint64_t)(unsigned char)(*text - '0');
        if (val > UINT32_MAX) {
            return false;
        }
        text++;
    }
    *out = (uint32_t)val;
    return true;
}

/* ---- Bounded JSON builder helpers ---- */
static bool json_append_raw(char *dst, size_t cap, size_t *pos,
                            const char *src, size_t len)
{
    if (*pos + len >= cap) {
        return false;
    }
    if (len > 0U) {
        memcpy(dst + *pos, src, len);
        *pos += len;
    }
    dst[*pos] = '\0';
    return true;
}

static bool json_append_str(char *dst, size_t cap, size_t *pos, const char *s)
{
    return json_append_raw(dst, cap, pos, s, strlen(s));
}

static bool json_append_fmt(char *dst, size_t cap, size_t *pos, const char *fmt, ...)
{
    va_list args;
    int n;

    if (*pos >= cap) {
        return false;
    }
    va_start(args, fmt);
    n = vsnprintf(dst + *pos, cap - *pos, fmt, args);
    va_end(args);
    if (n < 0 || (size_t)n >= cap - *pos) {
        dst[*pos] = '\0';
        return false;
    }
    *pos += (size_t)n;
    return true;
}

static bool json_append_escaped_slice(char *dst, size_t cap, size_t *pos,
                                      const char *src, size_t src_len,
                                      size_t max_out_bytes)
{
    static const char k_hex[] = "0123456789abcdef";
    const uint8_t *p = (const uint8_t *)src;
    size_t i = 0U;
    size_t start_pos = *pos;

    if (!json_append_raw(dst, cap, pos, "\"", 1U)) {
        return false;
    }
    while (i < src_len) {
        uint8_t ch = p[i];
        size_t written = *pos - start_pos - 1U;

        if (ch < 0x20U || ch == '"' || ch == '\\') {
            char esc[6];
            size_t elen;
            switch (ch) {
            case '"':  esc[0] = '\\'; esc[1] = '"';  elen = 2U; break;
            case '\\': esc[0] = '\\'; esc[1] = '\\'; elen = 2U; break;
            case '\b': esc[0] = '\\'; esc[1] = 'b';  elen = 2U; break;
            case '\f': esc[0] = '\\'; esc[1] = 'f';  elen = 2U; break;
            case '\n': esc[0] = '\\'; esc[1] = 'n';  elen = 2U; break;
            case '\r': esc[0] = '\\'; esc[1] = 'r';  elen = 2U; break;
            case '\t': esc[0] = '\\'; esc[1] = 't';  elen = 2U; break;
            default:
                esc[0] = '\\'; esc[1] = 'u'; esc[2] = '0'; esc[3] = '0';
                esc[4] = k_hex[(ch >> 4) & 0x0FU];
                esc[5] = k_hex[ch & 0x0FU];
                elen = 6U;
                break;
            }
            if (written + elen > max_out_bytes || *pos + elen + 1U >= cap) {
                break;
            }
            memcpy(dst + *pos, esc, elen);
            *pos += elen;
            i++;
        } else if (ch >= 0x80U) {
            size_t slen = 1U;
            if (ch >= 0xC2U && ch <= 0xDFU && i + 1U < src_len &&
                (p[i + 1U] & 0xC0U) == 0x80U) {
                slen = 2U;
            } else if (ch >= 0xE0U && ch <= 0xEFU && i + 2U < src_len &&
                       (p[i + 1U] & 0xC0U) == 0x80U &&
                       (p[i + 2U] & 0xC0U) == 0x80U) {
                slen = 3U;
            } else if (ch >= 0xF0U && ch <= 0xF4U && i + 3U < src_len &&
                       (p[i + 1U] & 0xC0U) == 0x80U &&
                       (p[i + 2U] & 0xC0U) == 0x80U &&
                       (p[i + 3U] & 0xC0U) == 0x80U) {
                slen = 4U;
            }
            if (written + slen > max_out_bytes || *pos + slen + 1U >= cap) {
                break;
            }
            memcpy(dst + *pos, p + i, slen);
            *pos += slen;
            i += slen;
        } else {
            if (written + 1U > max_out_bytes || *pos + 2U >= cap) {
                break;
            }
            dst[(*pos)++] = (char)ch;
            i++;
        }
    }
    if (!json_append_raw(dst, cap, pos, "\"", 1U)) {
        return false;
    }
    return true;
}

static bool json_append_escaped_field(char *dst, size_t cap, size_t *pos,
                                      const char *src, size_t max_out_bytes)
{
    return json_append_escaped_slice(dst, cap, pos,
                                     src != NULL ? src : "",
                                     src != NULL ? strlen(src) : 0U,
                                     max_out_bytes);
}

static int json_reply_ok(char *out, size_t cap)
{
    copy_str(out, cap, "{\"ok\":true}");
    return 200;
}

static int json_reply_err(int status, const char *msg, char *out, size_t cap)
{
    size_t pos = 0U;

    if (out != NULL && cap > 0U) {
        out[0] = '\0';
        if (json_append_str(out, cap, &pos, "{\"ok\":false,\"err\":") &&
            json_append_escaped_field(out, cap, &pos,
                                      (msg != NULL && msg[0] != '\0') ? msg : "error",
                                      96U) &&
            json_append_str(out, cap, &pos, "}")) {
            return status;
        }
    }
    return status;
}

/* ---- UI summary synchronization ---- */
static void build_ui_net_summary(PlayerUiNetSummary *out)
{
    NetOtaStatus ota_st;
    const char *state_str;

    memset(out, 0, sizeof *out);
    net_ota_get_status(&s_ota, &ota_st);
    out->link_up = s_eth_ready && s_cached_link_up;
    out->speed_mbps = out->link_up ? s_cached_speed_mbps : 0U;
    if (s_core.ip != 0U) {
        format_ipv4(s_core.ip, out->ip, sizeof out->ip);
    } else {
        out->ip[0] = '\0';
    }
    if (ota_st.state != NET_OTA_IDLE) {
        state_str = net_ota_state_name(ota_st.state);
    } else if (!s_eth_ready) {
        state_str = "NO_ETH";
    } else if (!s_cached_link_up) {
        state_str = "DOWN";
    } else {
        state_str = dhcp_state_name(net_dhcp_state(&s_dhcp));
    }
    copy_str(out->state, sizeof out->state, state_str);
}

static void push_ui_summary_if_changed(void)
{
    PlayerUiNetSummary next;

    build_ui_net_summary(&next);
    if (!s_ui_summary_pushed || memcmp(&s_last_ui_summary, &next, sizeof next) != 0) {
        s_last_ui_summary = next;
        s_ui_summary_pushed = true;
        player_ui_set_net_summary(&next);
    }
}

/* ---- Lower-layer callbacks ---- */
static bool core_tx_cb(void *ctx, const uint8_t *frame, size_t len)
{
    (void)ctx;
    if (!s_eth_ready) {
        return false;
    }
    return eth_net_tx_frame(frame, len);
}

static void on_ip_changed(void *ctx, uint32_t ip, uint32_t mask,
                          uint32_t gw, NetDhcpState state)
{
    (void)ctx;
    (void)mask;
    (void)gw;
    push_ui_summary_if_changed();
    if (ip != 0U && (state == NET_DHCP_BOUND || state == NET_DHCP_LINKLOCAL)) {
        net_mdns_announce(&s_mdns, s_last_now_ms);
    }
}

/* ---- NetOtaIo callbacks ---- */
static bool ota_io_read(void *ctx, uint32_t off, uint8_t *dst, size_t len)
{
    (void)ctx;
    return display_qspi_ota_read(off, dst, len);
}

static bool ota_io_erase_4k(void *ctx, uint32_t off)
{
    (void)ctx;
    return display_qspi_ota_erase_4k(off);
}

static bool ota_io_write(void *ctx, uint32_t off, const uint8_t *src, size_t len)
{
    (void)ctx;
    return display_qspi_ota_write(off, src, len);
}

static bool ota_io_request_quiesce(void *ctx)
{
    PlayerDiagnostics player;
    PlayerUiOtaState ui_ota;

    (void)ctx;
    player_get_diagnostics(&player);
    if (player.usb_msc.active) {
        return false;
    }
    if (player.state != PLAYER_STOPPED && player.state != PLAYER_ERROR) {
        PlayerControlResult res = player_request(PLAYER_COMMAND_STOP, NULL, 0U);
        if (res == PLAYER_CONTROL_BUSY) {
            return false;
        }
    }
    memset(&ui_ota, 0, sizeof ui_ota);
    ui_ota.active = true;
    ui_ota.total_bytes = s_ota.total_bytes;
    copy_str(ui_ota.status, sizeof ui_ota.status, "Preparing...");
    player_ui_set_ota_state(&ui_ota);
    return true;
}

static bool ota_io_is_quiesced(void *ctx)
{
    PlayerDiagnostics player;

    (void)ctx;
    player_get_diagnostics(&player);
    return player_ui_is_ota_quiesced() &&
           display_qspi_ota_quiesced() &&
           (player.state == PLAYER_STOPPED || player.state == PLAYER_ERROR);
}

static void ota_io_release_quiesce(void *ctx)
{
    PlayerUiOtaState ui_ota;

    (void)ctx;
    memset(&ui_ota, 0, sizeof ui_ota);
    ui_ota.active = false;
    player_ui_set_ota_state(&ui_ota);
}

static bool ota_io_is_usb_msc_active(void *ctx)
{
    PlayerDiagnostics player;

    (void)ctx;
    player_get_diagnostics(&player);
    return player.usb_msc.active;
}

static void ota_io_on_progress(void *ctx, uint32_t received, uint32_t total,
                               const char *status)
{
    PlayerUiOtaState ui_ota;

    (void)ctx;
    /* Defer entering ota_view until header/vector validation calls request_quiesce(). */
    if (status != NULL && strcmp(status, "HEADER") == 0) {
        return;
    }
    memset(&ui_ota, 0, sizeof ui_ota);
    if (status == NULL || strcmp(status, "IDLE") == 0 || strcmp(status, "ERROR") == 0) {
        ui_ota.active = false;
    } else {
        ui_ota.active = true;
    }
    ui_ota.received_bytes = received;
    ui_ota.total_bytes = total;
    if (total > 0U) {
        uint32_t pct = (uint32_t)(((uint64_t)received * 100ULL) / total);
        if (pct > 100U) {
            pct = 100U;
        }
        ui_ota.percent = (uint8_t)pct;
    }
    copy_str(ui_ota.status, sizeof ui_ota.status, status != NULL ? status : "");
    player_ui_set_ota_state(&ui_ota);
}

static void ota_io_wait_quiesce_step(void *ctx)
{
    (void)ctx;
#ifdef TEST_NET_SERVICE
    if (s_test_hooks.wait_quiesce_step != NULL) {
        s_test_hooks.wait_quiesce_step(s_test_hooks.ctx);
    }
#else
    os_delay_ms(10U);
#endif
}

static void ota_io_reboot(void *ctx)
{
    (void)ctx;
#ifdef __ICCARM__
    NVIC_SystemReset();
#elif defined(TEST_NET_SERVICE)
    if (s_test_hooks.reboot != NULL) {
        s_test_hooks.reboot(s_test_hooks.ctx);
    }
#endif
}

static const NetOtaIo k_ota_io = {
    ota_io_read,
    ota_io_erase_4k,
    ota_io_write,
    ota_io_request_quiesce,
    ota_io_is_quiesced,
    ota_io_release_quiesce,
    ota_io_is_usb_msc_active,
    ota_io_on_progress,
    ota_io_reboot,
    ota_io_wait_quiesce_step
};

/* ---- Path splitting for /api/tracks ---- */
static void split_track_path(const char *path,
                             const char **title_ptr, size_t *title_len,
                             const char **artist_ptr, size_t *artist_len)
{
    const char *last_sep = NULL;
    const char *prev_sep = NULL;
    const char *p;
    const char *base;
    const char *dot;
    size_t blen;

    for (p = path; *p != '\0'; ++p) {
        if (*p == '/' || *p == '\\') {
            prev_sep = last_sep;
            last_sep = p;
        }
    }

    base = (last_sep != NULL) ? (last_sep + 1) : path;
    blen = strlen(base);
    dot = strrchr(base, '.');
    if (dot != NULL && dot > base) {
        blen = (size_t)(dot - base);
    }
    *title_ptr = base;
    *title_len = blen;

    if (last_sep != NULL) {
        const char *astart = (prev_sep != NULL) ? (prev_sep + 1) : path;
        size_t alen = (size_t)(last_sep - astart);
        if (alen > 0U && astart[alen - 1U] != ':') {
            *artist_ptr = astart;
            *artist_len = alen;
            return;
        }
    }
    *artist_ptr = "";
    *artist_len = 0U;
}

/* ---- NetHttpAppOps callbacks ---- */
static size_t http_build_status_json(void *ctx, char *out, size_t cap)
{
    PlayerDiagnostics player;
    PlayerUiTrackSummary ts;
    NetOtaStatus ota_st;
    const AppVersionDescriptor *ver = app_version_descriptor();
    int8_t eq_bands[AUDIO_EQ_BANDS];
    char ip_buf[16];
    uint32_t pos_ms = 0U;
    uint32_t sample_rate;
    uint32_t bitrate_kbps;
    size_t pos = 0U;

    (void)ctx;
    if (out == NULL || cap == 0U) {
        return 0U;
    }
    player_get_diagnostics(&player);
    player_ui_get_track_summary(&ts);
    net_ota_get_status(&s_ota, &ota_st);
    audio_eq_preset_bands((uint8_t)player.eq_preset, player.custom_eq_bands, eq_bands);
    format_ipv4(s_core.ip, ip_buf, sizeof ip_buf);

    if (player.sample_rate > 0U) {
        uint64_t ms = (player.consumed_frames * 1000ULL) / player.sample_rate;
        pos_ms = (ms > UINT32_MAX) ? UINT32_MAX : (uint32_t)ms;
    }
    sample_rate = (player.source_sample_rate != 0U)
                  ? player.source_sample_rate
                  : player.sample_rate;
    bitrate_kbps = (player.max_bitrate > 0U)
                   ? ((player.max_bitrate + 500U) / 1000U)
                   : 0U;

    out[0] = '\0';
    if (!json_append_fmt(out, cap, &pos,
                         "{\"state\":\"%s\",\"index\":%" PRId32 ",\"title\":",
                         player_state_name(player.state), ts.track_index) ||
        !json_append_escaped_field(out, cap, &pos, ts.title, 384U) ||
        !json_append_str(out, cap, &pos, ",\"artist\":") ||
        !json_append_escaped_field(out, cap, &pos, ts.artist, 384U) ||
        !json_append_str(out, cap, &pos, ",\"album\":") ||
        !json_append_escaped_field(out, cap, &pos, ts.album, 384U) ||
        !json_append_fmt(out, cap, &pos,
                         ",\"format\":\"%s\",\"sampleRate\":%" PRIu32
                         ",\"bitrate\":%" PRIu32
                         ",\"posMs\":%" PRIu32 ",\"durMs\":%" PRIu32
                         ",\"volume\":%" PRIu32 ",\"mute\":%s,\"fav\":%s"
                         ",\"mode\":\"%s\",\"route\":\"%s\",\"eqPreset\":\"%s\""
                         ",\"eq\":[%d,%d,%d,%d,%d]"
                         ",\"screen\":%s,\"link\":%s,\"ip\":\"%s\""
                         ",\"fw\":",
                         codec_format_name(player.codec),
                         sample_rate, bitrate_kbps,
                         pos_ms, player.duration_ms,
                         player.volume,
                         player.muted ? "true" : "false",
                         ts.is_favorite ? "true" : "false",
                         play_mode_name(ts.play_mode),
                         route_name(player.output_route),
                         eq_preset_name(player.eq_preset),
                         (int)eq_bands[0], (int)eq_bands[1], (int)eq_bands[2],
                         (int)eq_bands[3], (int)eq_bands[4],
                         display_backlight_enabled() ? "true" : "false",
                         (s_eth_ready && s_cached_link_up) ? "true" : "false",
                         ip_buf) ||
        !json_append_escaped_field(out, cap, &pos, ver->text, 32U) ||
        !json_append_fmt(out, cap, &pos,
                         ",\"sec\":%u,\"ota\":\"%s\",\"seekable\":%s,\"usb\":%s,\"gen\":%" PRIu32 "}",
                         (unsigned)ver->security_counter,
                         net_ota_state_name(ota_st.state),
                         player.seekable ? "true" : "false",
                         player.usb_msc.active ? "true" : "false",
                         player.generation)) {
        return 0U;
    }
    return pos;
}

static size_t http_build_tracks_json(void *ctx, const char *query, char *out, size_t cap)
{
    PlayerLibrary lib;
    char fmt_param[16];
    char fav_param[8];
    char q_param[64];
    char num_param[16];
    AudioFormat filter_fmt = AUDIO_FORMAT_UNKNOWN;
    bool match_all = true;
    bool fav_only = false;
    uint32_t offset = 0U;
    uint32_t limit = NET_SERVICE_DEFAULT_LIMIT;
    uint32_t total = 0U;
    uint32_t shown = 0U;
    uint32_t i;
    size_t items_pos;
    size_t items_len;
    bool items_full = false;
    char hdr[NET_SERVICE_TRACKS_HDR_RESV];
    int hdr_len;

    (void)ctx;
    if (out == NULL || cap <= NET_SERVICE_TRACKS_HDR_RESV + 4U) {
        return 0U;
    }

    if (net_http_query_param(query, "fmt", fmt_param, sizeof fmt_param)) {
        if (!parse_format_query(fmt_param, &filter_fmt, &match_all)) {
            int n = snprintf(out, cap, "{\"total\":0,\"off\":0,\"lim\":%u,\"items\":[]}",
                             (unsigned)limit);
            return (n > 0 && (size_t)n < cap) ? (size_t)n : 0U;
        }
    }
    if (net_http_query_param(query, "fav", fav_param, sizeof fav_param)) {
        fav_only = (strcmp(fav_param, "1") == 0 || str_eq_ci(fav_param, "true"));
    }
    if (!net_http_query_param(query, "q", q_param, sizeof q_param)) {
        q_param[0] = '\0';
    }
    if (net_http_query_param(query, "off", num_param, sizeof num_param)) {
        if (!parse_u32_strict(num_param, &offset)) {
            offset = 0U;
        }
    }
    if (net_http_query_param(query, "lim", num_param, sizeof num_param)) {
        uint32_t parsed = 0U;
        if (parse_u32_strict(num_param, &parsed) && parsed > 0U) {
            limit = (parsed > NET_SERVICE_MAX_LIMIT) ? NET_SERVICE_MAX_LIMIT : parsed;
        }
    }

    player_get_library(&lib);
    items_pos = NET_SERVICE_TRACKS_HDR_RESV;
    out[items_pos] = '\0';

    for (i = 0U; i < lib.count; ++i) {
        AudioFormat fmt;
        uint64_t hash;
        bool is_fav;

        if (!player_library_path(i, s_path_scratch, sizeof s_path_scratch)) {
            continue;
        }
        fmt = audio_format_from_path(s_path_scratch);
        if (!match_all && fmt != filter_fmt) {
            continue;
        }
        hash = playlist_path_hash(s_path_scratch);
        is_fav = player_ui_is_track_favorite(hash);
        if (fav_only && !is_fav) {
            continue;
        }
        if (q_param[0] != '\0' && !contains_ci(s_path_scratch, q_param)) {
            continue;
        }

        if (!items_full && total >= offset && shown < limit) {
            const char *title_ptr = "";
            size_t title_len = 0U;
            const char *artist_ptr = "";
            size_t artist_len = 0U;
            size_t saved = items_pos;
            size_t item_cap = cap - 2U; /* reserve "]}" */

            split_track_path(s_path_scratch, &title_ptr, &title_len,
                             &artist_ptr, &artist_len);
            if ((shown > 0U && !json_append_raw(out, item_cap, &items_pos, ",", 1U)) ||
                !json_append_fmt(out, item_cap, &items_pos, "{\"i\":%" PRIu32 ",\"title\":", i) ||
                !json_append_escaped_slice(out, item_cap, &items_pos, title_ptr, title_len, 192U) ||
                !json_append_str(out, item_cap, &items_pos, ",\"artist\":") ||
                !json_append_escaped_slice(out, item_cap, &items_pos, artist_ptr, artist_len, 128U) ||
                !json_append_fmt(out, item_cap, &items_pos,
                                 ",\"fmt\":\"%s\",\"fav\":%s}",
                                 format_token_name(fmt),
                                 is_fav ? "true" : "false")) {
                items_pos = saved;
                out[items_pos] = '\0';
                items_full = true;
            } else {
                shown++;
            }
        }
        total++;
    }

    items_len = items_pos - NET_SERVICE_TRACKS_HDR_RESV;
    hdr_len = snprintf(hdr, sizeof hdr,
                       "{\"total\":%" PRIu32 ",\"off\":%" PRIu32 ",\"lim\":%" PRIu32 ",\"items\":[",
                       total, offset, limit);
    if (hdr_len <= 0 || (size_t)hdr_len >= sizeof hdr) {
        return 0U;
    }
    memcpy(out, hdr, (size_t)hdr_len);
    memmove(out + hdr_len, out + NET_SERVICE_TRACKS_HDR_RESV, items_len);
    out[(size_t)hdr_len + items_len] = ']';
    out[(size_t)hdr_len + items_len + 1U] = '}';
    out[(size_t)hdr_len + items_len + 2U] = '\0';
    return (size_t)hdr_len + items_len + 2U;
}

static size_t http_build_stats_json(void *ctx, char *out, size_t cap)
{
    NetServiceDiagnostics d;
    PlayerDiagnostics player;
    const AppVersionDescriptor *ver = app_version_descriptor();
    char ip_buf[16];
    char mask_buf[16];
    char gw_buf[16];
    uint32_t stack_count;
    uint32_t i;
    uint32_t emitted_stacks = 0U;
    uint32_t msp_used = 0U;
    uint32_t msp_total = 0U;
    size_t pos = 0U;

    (void)ctx;
    if (out == NULL || cap == 0U) {
        return 0U;
    }
    net_service_get_diagnostics(&d);
    player_get_diagnostics(&player);
    format_ipv4(d.ip, ip_buf, sizeof ip_buf);
    format_ipv4(d.mask, mask_buf, sizeof mask_buf);
    format_ipv4(d.gw, gw_buf, sizeof gw_buf);

    out[0] = '\0';
    if (!json_append_str(out, cap, &pos, "{\"fw\":") ||
        !json_append_escaped_field(out, cap, &pos, ver->text, 32U) ||
        !json_append_fmt(out, cap, &pos,
                         ",\"sec\":%u,\"link\":%s,\"speed\":%" PRIu32
                         ",\"ip\":\"%s\",\"mask\":\"%s\",\"gw\":\"%s\""
                         ",\"dhcp\":\"%s\",\"rx\":%" PRIu32 ",\"tx\":%" PRIu32
                         ",\"http\":%" PRIu32 ",\"ethErr\":%" PRIu32
                         ",\"ota\":\"%s\",\"underrun\":%" PRIu32
                         ",\"decErr\":%" PRIu32 ",\"sdErr\":%" PRIu32
                         ",\"uptimeMs\":%" PRIu32 ",\"stacks\":[",
                         (unsigned)ver->security_counter,
                         d.link_up ? "true" : "false",
                         d.speed_mbps,
                         ip_buf, mask_buf, gw_buf,
                         d.dhcp_state,
                         d.rx_frames, d.tx_frames,
                         d.http_requests, d.eth_errors,
                         d.ota_state,
                         player.underruns,
                         player.decoder_errors,
                         player.storage_errors,
                         s_last_now_ms)) {
        return 0U;
    }

    stack_count = os_stack_count();
    for (i = 0U; i < stack_count; ++i) {
        OsStackUsage usage;
        if (!os_stack_usage(i, &usage) || usage.name == NULL) {
            continue;
        }
        if ((emitted_stacks > 0U && !json_append_raw(out, cap, &pos, ",", 1U)) ||
            !json_append_str(out, cap, &pos, "{\"name\":") ||
            !json_append_escaped_field(out, cap, &pos, usage.name, 32U) ||
            !json_append_fmt(out, cap, &pos,
                             ",\"used\":%" PRIu32 ",\"total\":%" PRIu32 "}",
                             usage.used_bytes, usage.stack_bytes)) {
            return 0U;
        }
        emitted_stacks++;
    }
    if (board_msp_stack_usage(&msp_used, &msp_total)) {
        if ((emitted_stacks > 0U && !json_append_raw(out, cap, &pos, ",", 1U)) ||
            !json_append_fmt(out, cap, &pos,
                             "{\"name\":\"msp\",\"used\":%" PRIu32 ",\"total\":%" PRIu32 "}",
                             msp_used, msp_total)) {
            return 0U;
        }
    }
    if (!json_append_str(out, cap, &pos, "]}")) {
        return 0U;
    }
    return pos;
}

static size_t http_build_ota_status_json(void *ctx, char *out, size_t cap)
{
    NetOtaStatus st;
    const AppVersionDescriptor *ver = app_version_descriptor();
    size_t pos = 0U;

    (void)ctx;
    if (out == NULL || cap == 0U) {
        return 0U;
    }
    net_ota_get_status(&s_ota, &st);
    out[0] = '\0';
    if (!json_append_fmt(out, cap, &pos,
                         "{\"state\":\"%s\",\"pct\":%u"
                         ",\"received\":%" PRIu32 ",\"total\":%" PRIu32
                         ",\"fw\":",
                         net_ota_state_name(st.state),
                         (unsigned)st.pct,
                         st.received, st.total) ||
        !json_append_escaped_field(out, cap, &pos, ver->text, 32U) ||
        !json_append_fmt(out, cap, &pos,
                         ",\"sec\":%u,\"fwVersion\":%u,\"rebootPending\":%s,\"err\":",
                         (unsigned)ver->security_counter,
                         (unsigned)st.fw_version,
                         st.reboot_pending ? "true" : "false") ||
        !json_append_escaped_field(out, cap, &pos, st.last_error, 96U) ||
        !json_append_str(out, cap, &pos, "}")) {
        return 0U;
    }
    return pos;
}

static int map_player_result(PlayerControlResult res, char *resp_json, size_t resp_cap)
{
    if (res == PLAYER_CONTROL_OK) {
        return json_reply_ok(resp_json, resp_cap);
    }
    if (res == PLAYER_CONTROL_BUSY) {
        return json_reply_err(409, "busy", resp_json, resp_cap);
    }
    return json_reply_err(400, "invalid", resp_json, resp_cap);
}

static int map_ui_action_result(bool ok, char *resp_json, size_t resp_cap)
{
    if (ok) {
        return json_reply_ok(resp_json, resp_cap);
    }
    return json_reply_err(409, "ui busy", resp_json, resp_cap);
}

static int http_handle_control(void *ctx, const char *body, size_t body_len,
                               char *resp_json, size_t resp_cap)
{
    char cmd[32];
    char val_str[32];
    int32_t val_int = 0;

    (void)ctx;
    (void)body_len;
    if (resp_json == NULL || resp_cap == 0U) {
        return 500;
    }
    if (s_ota.state == NET_OTA_HEADER || s_ota.state == NET_OTA_STAGING ||
        s_ota.state == NET_OTA_REBOOT_PENDING) {
        return json_reply_err(409, "ota active", resp_json, resp_cap);
    }
    if (body == NULL || !net_http_json_get_str(body, "cmd", cmd, sizeof cmd)) {
        return json_reply_err(400, "missing cmd", resp_json, resp_cap);
    }

    if (strcmp(cmd, "play") == 0) {
        int32_t start_ms = 0;
        if (!net_http_json_get_int(body, "index", &val_int) || val_int < 0) {
            return json_reply_err(400, "bad index", resp_json, resp_cap);
        }
        if (net_http_json_get_int(body, "startMs", &start_ms) ||
            net_http_json_get_int(body, "ms", &start_ms)) {
            if (start_ms < 0) {
                return json_reply_err(400, "bad startMs", resp_json, resp_cap);
            }
        }
        if (!player_library_path((uint32_t)val_int, s_path_scratch, sizeof s_path_scratch)) {
            return json_reply_err(404, "track not found", resp_json, resp_cap);
        }
        return map_player_result(player_request(PLAYER_COMMAND_PLAY, s_path_scratch, (uint32_t)start_ms),
                                 resp_json, resp_cap);
    }
    if (strcmp(cmd, "pause") == 0) {
        return map_player_result(player_request(PLAYER_COMMAND_PAUSE, NULL, 0U), resp_json, resp_cap);
    }
    if (strcmp(cmd, "resume") == 0) {
        return map_player_result(player_request(PLAYER_COMMAND_RESUME, NULL, 0U), resp_json, resp_cap);
    }
    if (strcmp(cmd, "stop") == 0) {
        return map_player_result(player_request(PLAYER_COMMAND_STOP, NULL, 0U), resp_json, resp_cap);
    }
    if (strcmp(cmd, "prev") == 0) {
        return map_ui_action_result(player_ui_request_action(PLAYER_UI_ACTION_PREV, 0U), resp_json, resp_cap);
    }
    if (strcmp(cmd, "next") == 0) {
        return map_ui_action_result(player_ui_request_action(PLAYER_UI_ACTION_NEXT, 0U), resp_json, resp_cap);
    }
    if (strcmp(cmd, "seek") == 0) {
        if (!net_http_json_get_int(body, "ms", &val_int) || val_int < 0) {
            return json_reply_err(400, "bad ms", resp_json, resp_cap);
        }
        return map_player_result(player_request(PLAYER_COMMAND_SEEK, NULL, (uint32_t)val_int),
                                 resp_json, resp_cap);
    }
    if (strcmp(cmd, "volume") == 0) {
        if (!net_http_json_get_int(body, "value", &val_int) || val_int < 0 || val_int > 100) {
            return json_reply_err(400, "bad volume", resp_json, resp_cap);
        }
        return map_player_result(player_request(PLAYER_COMMAND_VOLUME, NULL, (uint32_t)val_int),
                                 resp_json, resp_cap);
    }
    if (strcmp(cmd, "mute") == 0) {
        uint32_t muted_val;
        if (!net_http_json_get_int(body, "value", &val_int)) {
            PlayerDiagnostics player;
            player_get_diagnostics(&player);
            muted_val = player.muted ? 0U : 1U;
        } else if (val_int == 0 || val_int == 1) {
            muted_val = (uint32_t)val_int;
        } else {
            return json_reply_err(400, "bad mute", resp_json, resp_cap);
        }
        return map_player_result(player_request(PLAYER_COMMAND_MUTE, NULL, muted_val),
                                 resp_json, resp_cap);
    }
    if (strcmp(cmd, "mode") == 0) {
        uint32_t mode_val;
        if (!net_http_json_get_str(body, "value", val_str, sizeof val_str)) {
            return json_reply_err(400, "bad mode", resp_json, resp_cap);
        }
        if (strcmp(val_str, "seq") == 0)             { mode_val = 0U; }
        else if (strcmp(val_str, "repeat_all") == 0) { mode_val = 1U; }
        else if (strcmp(val_str, "repeat_one") == 0) { mode_val = 2U; }
        else if (strcmp(val_str, "shuffle") == 0)    { mode_val = 3U; }
        else { return json_reply_err(400, "bad mode", resp_json, resp_cap); }
        return map_ui_action_result(player_ui_request_action(PLAYER_UI_ACTION_PLAY_MODE, mode_val),
                                    resp_json, resp_cap);
    }
    if (strcmp(cmd, "route") == 0) {
        AudioOutputRoute route;
        if (!net_http_json_get_str(body, "value", val_str, sizeof val_str)) {
            return json_reply_err(400, "bad route", resp_json, resp_cap);
        }
        if (strcmp(val_str, "hp") == 0)        { route = AUDIO_ROUTE_HEADPHONE; }
        else if (strcmp(val_str, "spk") == 0)  { route = AUDIO_ROUTE_SPEAKER; }
        else if (strcmp(val_str, "both") == 0) { route = AUDIO_ROUTE_BOTH; }
        else { return json_reply_err(400, "bad route", resp_json, resp_cap); }
        return map_player_result(player_request(PLAYER_COMMAND_ROUTE, NULL, (uint32_t)route),
                                 resp_json, resp_cap);
    }
    if (strcmp(cmd, "eq") == 0) {
        AudioEqPreset preset;
        if (!net_http_json_get_str(body, "preset", val_str, sizeof val_str)) {
            return json_reply_err(400, "bad eq preset", resp_json, resp_cap);
        }
        if (strcmp(val_str, "flat") == 0)        { preset = AUDIO_EQ_FLAT; }
        else if (strcmp(val_str, "bass") == 0)   { preset = AUDIO_EQ_BASS; }
        else if (strcmp(val_str, "vocal") == 0)  { preset = AUDIO_EQ_VOCAL; }
        else if (strcmp(val_str, "rock") == 0)   { preset = AUDIO_EQ_ROCK; }
        else if (strcmp(val_str, "custom") == 0) { preset = AUDIO_EQ_CUSTOM; }
        else { return json_reply_err(400, "unsupported eq preset", resp_json, resp_cap); }
        return map_player_result(player_request(PLAYER_COMMAND_EQ, NULL, (uint32_t)preset),
                                 resp_json, resp_cap);
    }
    if (strcmp(cmd, "eq_band") == 0) {
        int32_t band = 0;
        uint32_t encoded;
        if (!net_http_json_get_int(body, "band", &band) ||
            band < 0 || band >= (int32_t)AUDIO_EQ_BANDS ||
            !net_http_json_get_int(body, "value", &val_int) ||
            val_int < AUDIO_EQ_MIN_DB || val_int > AUDIO_EQ_MAX_DB) {
            return json_reply_err(400, "bad eq_band", resp_json, resp_cap);
        }
        encoded = ((uint32_t)band << 8U) | (uint32_t)(val_int + 12);
        return map_player_result(player_request(PLAYER_COMMAND_EQ_BAND, NULL, encoded),
                                 resp_json, resp_cap);
    }
    if (strcmp(cmd, "fav") == 0) {
        uint32_t target = UINT32_MAX;
        if (net_http_json_get_int(body, "index", &val_int)) {
            if (val_int < -1) {
                return json_reply_err(400, "bad index", resp_json, resp_cap);
            }
            if (val_int >= 0) {
                PlayerLibrary lib;
                player_get_library(&lib);
                if ((uint32_t)val_int >= lib.count) {
                    return json_reply_err(404, "track not found", resp_json, resp_cap);
                }
                target = (uint32_t)val_int;
            }
        }
        return map_ui_action_result(player_ui_request_action(PLAYER_UI_ACTION_TOGGLE_FAV, target),
                                    resp_json, resp_cap);
    }
    if (strcmp(cmd, "screen") == 0) {
        bool next_on;
        if (!net_http_json_get_int(body, "value", &val_int)) {
            next_on = !display_backlight_enabled();
        } else if (val_int == 0 || val_int == 1) {
            next_on = (val_int != 0);
        } else {
            return json_reply_err(400, "bad screen", resp_json, resp_cap);
        }
        display_set_backlight(next_on);
        return json_reply_ok(resp_json, resp_cap);
    }
    if (strcmp(cmd, "rescan") == 0) {
        return map_player_result(player_scan_library(), resp_json, resp_cap);
    }

    return json_reply_err(400, "unknown cmd", resp_json, resp_cap);
}

static int http_ota_begin(void *ctx, uint32_t content_length,
                          char *err_msg, size_t err_cap)
{
    (void)ctx;
    return net_ota_begin(&s_ota, content_length, err_msg, err_cap);
}

static int http_ota_write(void *ctx, const uint8_t *data, size_t len,
                          char *err_msg, size_t err_cap)
{
    (void)ctx;
    return net_ota_write(&s_ota, data, len, err_msg, err_cap);
}

static int http_ota_finish(void *ctx, char *resp_json, size_t resp_cap)
{
    int status;

    (void)ctx;
    status = net_ota_finish(&s_ota, s_last_now_ms, resp_json, resp_cap);
    if (status == 200 && s_ota.reboot_pending) {
        /* Refresh clocks after synchronous QSPI sweep/verify/commit so the full 350 ms grace period survives. */
        uint32_t post_ms = net_service_now_ms();
        s_last_now_ms = post_ms;
        s_ota.reboot_start_ms = post_ms;
        s_tcp.last_now_ms = post_ms;
    }
    return status;
}

static void http_ota_abort(void *ctx)
{
    (void)ctx;
    net_ota_abort(&s_ota);
}

static bool http_ota_busy_window_zero(void *ctx)
{
    (void)ctx;
    return net_ota_is_busy_qspi(&s_ota);
}

static const NetHttpAppOps k_http_ops = {
    http_build_status_json,
    http_build_tracks_json,
    http_build_stats_json,
    http_build_ota_status_json,
    http_handle_control,
    http_ota_begin,
    http_ota_write,
    http_ota_finish,
    http_ota_abort,
    http_ota_busy_window_zero
};

/* ---- Public service API ---- */
bool net_service_init(void)
{
    uint8_t mac[6] = { 0U, 0U, 0U, 0U, 0U, 0U };
    uint32_t dhcp_seed;

    s_initialized = false;
    s_eth_ready = false;
    s_link_polled_once = false;
    s_cached_link_up = false;
    s_cached_speed_mbps = 0U;
    s_last_link_poll_ms = 0U;
    s_last_now_ms = 0U;
    s_ui_summary_pushed = false;
    memset(&s_last_ui_summary, 0, sizeof s_last_ui_summary);
    memset(s_rx_frame_buf, 0, sizeof s_rx_frame_buf);
    memset(s_path_scratch, 0, sizeof s_path_scratch);

    s_eth_ready = eth_net_init();
    if (s_eth_ready) {
        eth_net_get_mac(mac);
    }
    dhcp_seed = ((uint32_t)mac[2] << 24) |
                ((uint32_t)mac[3] << 16) |
                ((uint32_t)mac[4] << 8) |
                (uint32_t)mac[5];
    dhcp_seed ^= ((uint32_t)mac[0] << 8) | (uint32_t)mac[1];
    if (dhcp_seed == 0U) {
        dhcp_seed = 0x5A3C9615U;
    }

    net_core_init(&s_core, mac, core_tx_cb, NULL);
    net_dhcp_init(&s_dhcp, &s_core, dhcp_seed, on_ip_changed, NULL);
    net_mdns_init(&s_mdns, &s_core, NET_SERVICE_HOSTNAME);
    net_tcp_init(&s_tcp, &s_core, NET_SERVICE_HTTP_PORT, net_http_tcp_callbacks(), &s_http);
    net_http_init(&s_http, &s_tcp, &k_http_ops, NULL);
    net_http_set_webui_asset(&s_http, net_webui_html_gz, NET_WEBUI_HTML_GZ_LEN);
    net_ota_init(&s_ota, &k_ota_io, NULL);
    s_initialized = true;
    return s_eth_ready;
}

bool net_service_enable_task_sync(void)
{
    if (!s_initialized || !s_eth_ready) {
        return false;
    }
    return eth_net_enable_task_sync();
}

void net_service_poll(uint32_t now_ms)
{
    uint32_t i;

    if (!s_initialized) {
        return;
    }
    s_last_now_ms = now_ms;
    if (!s_eth_ready) {
        net_ota_tick(&s_ota, now_ms);
        return;
    }

    if (!s_link_polled_once ||
        (uint32_t)(now_ms - s_last_link_poll_ms) >= NET_SERVICE_LINK_POLL_MS) {
        bool changed = false;
        bool up;
        EthNetDiagnostics eth_diag;

        s_link_polled_once = true;
        s_last_link_poll_ms = now_ms;
        up = eth_net_poll_link(&changed);
        eth_net_get_diagnostics(&eth_diag);
        s_cached_speed_mbps = up ? eth_diag.speed_mbps : 0U;

        if (changed || up != s_cached_link_up) {
            s_cached_link_up = up;
            net_core_set_link(&s_core, up);
            net_dhcp_on_link(&s_dhcp, up, now_ms);
            if (!up) {
                net_tcp_on_link(&s_tcp, false);
            }
        }
    }

    for (i = 0U; i < NET_SERVICE_MAX_RX_PER_POLL; ++i) {
        size_t n = eth_net_rx_frame(s_rx_frame_buf, sizeof s_rx_frame_buf);
        if (n == 0U) {
            break;
        }
        net_core_rx_frame(&s_core, s_rx_frame_buf, n, s_last_now_ms);
    }

    net_core_tick(&s_core, s_last_now_ms);
    net_dhcp_tick(&s_dhcp, s_last_now_ms);
    net_mdns_tick(&s_mdns, s_last_now_ms);
    net_tcp_tick(&s_tcp, s_last_now_ms);
    net_ota_tick(&s_ota, s_last_now_ms);
    push_ui_summary_if_changed();
}

bool net_service_active_fast_poll(void)
{
    return s_initialized && s_eth_ready && (s_cached_link_up || s_ota.reboot_pending);
}

void net_service_get_diagnostics(NetServiceDiagnostics *out)
{
    EthNetDiagnostics eth_diag;
    const NetHttpStats *hstats;
    NetOtaStatus ota_st;

    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof *out);
    if (!s_initialized) {
        out->dhcp_state = "IDLE";
        out->ota_state = "IDLE";
        return;
    }
    eth_net_get_diagnostics(&eth_diag);
    hstats = net_http_stats(&s_http);
    net_ota_get_status(&s_ota, &ota_st);

    out->eth_ready = s_eth_ready;
    out->link_up = s_eth_ready && s_cached_link_up;
    out->speed_mbps = out->link_up ? eth_diag.speed_mbps : 0U;
    out->ip = s_core.ip;
    out->mask = s_core.mask;
    out->gw = s_core.gw;
    memcpy(out->mac, s_core.mac, sizeof out->mac);
    out->dhcp_state = dhcp_state_name(net_dhcp_state(&s_dhcp));
    out->ota_state = net_ota_state_name(ota_st.state);
    out->rx_frames = s_core.stats.rx_frames;
    out->tx_frames = s_core.stats.tx_frames;
    out->eth_errors = eth_diag.rx_drops + eth_diag.tx_errors;
    out->http_requests = (hstats != NULL) ? hstats->requests : 0U;
}

int net_service_format_status(char *buf, size_t cap)
{
    NetServiceDiagnostics d;
    char ip_buf[16];

    if (buf == NULL || cap == 0U) {
        return -1;
    }
    net_service_get_diagnostics(&d);
    format_ipv4(d.ip, ip_buf, sizeof ip_buf);
    return snprintf(buf, cap,
                    "[net] link=%u speed=%" PRIu32 " ip=%s dhcp=%s"
                    " rx=%" PRIu32 " tx=%" PRIu32 " http=%" PRIu32
                    " ota=%s err=%" PRIu32 "\r\n",
                    d.link_up ? 1U : 0U,
                    d.speed_mbps,
                    ip_buf,
                    d.dhcp_state != NULL ? d.dhcp_state : "IDLE",
                    d.rx_frames,
                    d.tx_frames,
                    d.http_requests,
                    d.ota_state != NULL ? d.ota_state : "IDLE",
                    d.eth_errors);
}
