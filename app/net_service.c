#include "net_service.h"

#include <inttypes.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#ifdef __ICCARM__
#include "stm32f7xx_hal.h"
#endif

#include "alarm_clock.h"
#include "app_version.h"
#include "audio_eq.h"
#include "board.h"
#include "calendar_time.h"
#include "console.h"
#include "decoders/audio_format.h"
#include "display.h"
#include "eth_net.h"
#include "net_audio.h"
#include "net_console.h"
#include "net_core.h"
#include "net_dhcp.h"
#include "net_http.h"
#include "net_mdns.h"
#include "net_ota.h"
#include "net_pcm_ring.h"
#include "net_radio.h"
#include "net_sntp.h"
#include "net_tcp.h"
#include "net_upload.h"
#include "net_webui_asset.h"
#include "net_ws.h"
#include "os.h"
#include "player.h"
#include "player_config.h"
#include "player_ui.h"
#include "playlist.h"
#include "rtc_clock.h"
#include "track_reader.h"
#include "uart_cmd.h"

#define NET_SERVICE_HTTP_PORT        80U
#define NET_SERVICE_LINK_POLL_MS     500U
#define NET_SERVICE_MAX_RX_PER_POLL  16U
#define NET_SERVICE_DEFAULT_LIMIT    16U
#define NET_SERVICE_MAX_LIMIT        32U
#define NET_SERVICE_TRACKS_HDR_RESV  80U
#define NET_SERVICE_CONSOLE_HDR_RESV 64U
#define NET_SERVICE_CONSOLE_CHUNK    256U
#define NET_SERVICE_CAL_EPOCH_MIN    946684800U
#define NET_SERVICE_CAL_EPOCH_MAX    4102444799U
#define NET_SERVICE_LL_PREFIX        0xA9FE0000U
#define NET_SERVICE_NTP_OVERRIDE_MS  1000U
#define NET_SERVICE_HOSTNAME         "mp3player"
#define NET_SERVICE_WS_PAUSE_BYTES   NET_TCP_MSS
#define NET_SERVICE_WS_WAKE_BYTES    4096U
#define NET_SERVICE_WS_RX_WINDOW_MAX (3U * NET_TCP_MSS)
#define NET_SERVICE_WS_WAKE_RETRY_MS 250U

typedef enum {
    NET_AUDIO_OWNER_NONE = 0,
    NET_AUDIO_OWNER_UDP = 1,
    NET_AUDIO_OWNER_WS = 2,
    NET_AUDIO_OWNER_RADIO = 3
} NetAudioOwner;

/* Small core protocol instances stay in internal RAM (SRAM1; .sdram delta 0 B). */
static NetCore s_core;
static NetDhcp s_dhcp;
static NetMdns s_mdns;
static NetSntp s_sntp;
static NetTcp s_tcp;
static NetConsole s_console;
static NetAudio s_audio;
static NetRadio s_radio;
static NetUpload s_upload;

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
static bool s_clock_summary_pushed;
static PlayerUiClockSummary s_last_clock_summary;
static bool s_pending_ntp_valid;
static uint32_t s_pending_ntp_ip;
static uint32_t s_pending_ntp_set_ms;

static NetAudioOwner s_audio_owner;
static uint32_t s_owner_start_gen;
static bool s_owner_player_seen;
static bool s_audio_enabled;
static bool s_ws_active;
static bool s_ws_started;
static bool s_ws_window_paused;
static bool s_ws_wake_pending;
static uint32_t s_ws_wake_ms;
static bool s_ws_close_requested;
static uint32_t s_ws_sample_rate;
static uint32_t s_ws_pending_rate;
static uint32_t s_ws_start_gen;
static char s_ws_title[NET_AUDIO_TITLE_MAX];
static char s_ws_artist[NET_AUDIO_ARTIST_MAX];
static char s_ws_source[NET_AUDIO_SOURCE_MAX];
static uint32_t s_radio_sample_rate;
static uint32_t s_radio_start_gen;
static bool s_radio_stop_requested;
static bool s_radio_start_pending;
static char s_radio_pending_url[NET_RADIO_URL_MAX];
static uint32_t s_last_underruns;
static int32_t s_last_drift_samples;
static bool s_net_audio_summary_pushed;
static PlayerUiNetAudioSummary s_last_net_audio_summary;

static bool s_sd_space_valid;
static uint64_t s_sd_free_bytes;
static uint64_t s_sd_total_bytes;
static bool s_upload_lock_held;
static bool s_upload_rescan;
static bool s_upload_file_open;
static bool s_last_usb_msc_active;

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

static const char *alarm_source_token(uint8_t source)
{
    switch ((AlarmSource)source) {
    case ALARM_SOURCE_FAVORITES:   return "fav";
    case ALARM_SOURCE_LAST_TRACK:  return "last";
    case ALARM_SOURCE_TRACK_INDEX: return "index";
    default:                       return "fav";
    }
}

static bool is_json_ws_ch(char ch)
{
    return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n';
}

static const char *skip_json_ws_ptr(const char *p)
{
    while (is_json_ws_ch(*p)) {
        p++;
    }
    return p;
}

static const char *json_skip_string_local(const char *p, char *key_out, size_t key_cap, bool *ok)
{
    size_t w = 0U;

    *ok = false;
    if (*p != '"') {
        return p;
    }
    p++;
    while (*p != '\0' && *p != '"') {
        if ((uint8_t)*p < 0x20U) {
            return p;
        }
        if (*p == '\\') {
            p++;
            if (*p == '\0') {
                return p;
            }
            if (*p == 'u') {
                size_t i;
                p++;
                for (i = 0U; i < 4U; ++i) {
                    if (p[i] == '\0') {
                        return p;
                    }
                }
                if (key_out != NULL) {
                    return p;
                }
                p += 4U;
                continue;
            }
            if (key_out != NULL) {
                if (w + 1U >= key_cap) {
                    return p;
                }
                key_out[w++] = *p;
            }
            p++;
        } else {
            if (key_out != NULL) {
                if (w + 1U >= key_cap) {
                    return p;
                }
                key_out[w++] = *p;
            }
            p++;
        }
    }
    if (*p != '"') {
        return p;
    }
    if (key_out != NULL && key_cap > 0U) {
        key_out[w] = '\0';
    }
    *ok = true;
    return p + 1U;
}

static const char *json_skip_val_local(const char *p, bool *ok)
{
    uint32_t depth = 0U;

    *ok = false;
    p = skip_json_ws_ptr(p);
    if (*p == '"') {
        return json_skip_string_local(p, NULL, 0U, ok);
    }
    if (*p == '{' || *p == '[') {
        while (*p != '\0') {
            if (*p == '"') {
                bool sok = false;
                p = json_skip_string_local(p, NULL, 0U, &sok);
                if (!sok) {
                    return p;
                }
                continue;
            }
            if (*p == '{' || *p == '[') {
                depth++;
            } else if (*p == '}' || *p == ']') {
                if (depth == 0U) {
                    return p;
                }
                depth--;
                if (depth == 0U) {
                    *ok = true;
                    return p + 1U;
                }
            }
            p++;
        }
        return p;
    }
    if (*p == '\0') {
        return p;
    }
    while (*p != '\0' && *p != ',' && *p != '}' && !is_json_ws_ch(*p)) {
        p++;
    }
    *ok = true;
    return p;
}

static const char *json_find_val_local(const char *json, const char *key)
{
    const char *p;
    char kbuf[32];

    if (json == NULL || key == NULL) {
        return NULL;
    }
    p = skip_json_ws_ptr(json);
    if (*p != '{') {
        return NULL;
    }
    p = skip_json_ws_ptr(p + 1U);
    if (*p == '}') {
        return NULL;
    }
    while (*p != '\0') {
        bool ok = false;
        p = json_skip_string_local(p, kbuf, sizeof kbuf, &ok);
        if (!ok) {
            return NULL;
        }
        p = skip_json_ws_ptr(p);
        if (*p != ':') {
            return NULL;
        }
        p = skip_json_ws_ptr(p + 1U);
        if (strcmp(kbuf, key) == 0) {
            return p;
        }
        p = json_skip_val_local(p, &ok);
        if (!ok) {
            return NULL;
        }
        p = skip_json_ws_ptr(p);
        if (*p == ',') {
            p = skip_json_ws_ptr(p + 1U);
            continue;
        }
        return NULL;
    }
    return NULL;
}

static bool json_parse_u32_field(const char *json, const char *key,
                                 bool *present, uint32_t *out)
{
    const char *p = json_find_val_local(json, key);
    uint32_t acc = 0U;
    size_t digits = 0U;

    *present = (p != NULL);
    if (p == NULL) {
        return false;
    }
    while (*p >= '0' && *p <= '9') {
        uint32_t d = (uint32_t)(unsigned char)(*p - '0');
        if (acc > (UINT32_MAX - d) / 10U) {
            return false;
        }
        acc = acc * 10U + d;
        digits++;
        p++;
    }
    if (digits == 0U) {
        return false;
    }
    p = skip_json_ws_ptr(p);
    if (*p != ',' && *p != '}' && *p != '\0') {
        return false;
    }
    *out = acc;
    return true;
}

static bool json_parse_i32_field(const char *json, const char *key,
                                 bool *present, int32_t *out)
{
    const char *p = json_find_val_local(json, key);

    *present = (p != NULL);
    if (p == NULL) {
        return false;
    }
    return net_http_json_get_int(json, key, out);
}

static bool json_parse_bool_field(const char *json, const char *key,
                                  bool *present, bool *out)
{
    const char *p = json_find_val_local(json, key);

    *present = (p != NULL);
    if (p == NULL) {
        return false;
    }
    if (strncmp(p, "true", 4U) == 0) {
        p = skip_json_ws_ptr(p + 4U);
        if (*p == ',' || *p == '}' || *p == '\0') {
            *out = true;
            return true;
        }
        return false;
    }
    if (strncmp(p, "false", 5U) == 0) {
        p = skip_json_ws_ptr(p + 5U);
        if (*p == ',' || *p == '}' || *p == '\0') {
            *out = false;
            return true;
        }
        return false;
    }
    return false;
}

static bool json_parse_str_field(const char *json, const char *key,
                                 bool *present, char *out, size_t cap)
{
    const char *p = json_find_val_local(json, key);

    *present = (p != NULL);
    if (p == NULL || *p != '"') {
        return false;
    }
    return net_http_json_get_str(json, key, out, cap);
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

static int utf8_check_len(const uint8_t *p, size_t avail)
{
    uint8_t ch = p[0];

    if (ch < 0x80U) {
        return 1;
    }
    if (ch >= 0xC2U && ch <= 0xDFU) {
        if (avail < 2U) {
            return 0;
        }
        return ((p[1] & 0xC0U) == 0x80U) ? 2 : -1;
    }
    if (ch >= 0xE0U && ch <= 0xEFU) {
        if (avail >= 2U && (p[1] & 0xC0U) != 0x80U) {
            return -1;
        }
        if (avail < 3U) {
            return 0;
        }
        return ((p[2] & 0xC0U) == 0x80U) ? 3 : -1;
    }
    if (ch >= 0xF0U && ch <= 0xF4U) {
        if (avail >= 2U && (p[1] & 0xC0U) != 0x80U) {
            return -1;
        }
        if (avail >= 3U && (p[2] & 0xC0U) != 0x80U) {
            return -1;
        }
        if (avail < 4U) {
            return 0;
        }
        return ((p[3] & 0xC0U) == 0x80U) ? 4 : -1;
    }
    return -1;
}

static void json_append_console_stream(char *dst, size_t cap, size_t *pos,
                                       uint32_t *cursor, uint32_t max_raw_bytes,
                                       uint32_t *dropped_out)
{
    static const char k_hex[] = "0123456789abcdef";
    const size_t reserve_tail = 3U; /* closing quote, brace, NUL */
    uint8_t chunk[NET_SERVICE_CONSOLE_CHUNK];
    uint32_t total_raw = 0U;
    uint32_t total_dropped = 0U;
    bool stop = false;

    while (!stop && total_raw < max_raw_bytes) {
        uint32_t rem_raw = max_raw_bytes - total_raw;
        size_t take = (rem_raw < sizeof chunk) ? (size_t)rem_raw : sizeof chunk;
        uint32_t chunk_cursor = *cursor;
        uint32_t chunk_dropped = 0U;
        size_t n = console_mirror_read(&chunk_cursor, chunk, take, &chunk_dropped);
        size_t i = 0U;
        bool may_have_more;

        if (chunk_dropped > 0U) {
            if (UINT32_MAX - total_dropped < chunk_dropped) {
                total_dropped = UINT32_MAX;
            } else {
                total_dropped += chunk_dropped;
            }
        }
        if (n == 0U) {
            *cursor = chunk_cursor;
            break;
        }
        may_have_more = (n == take) && (total_raw + (uint32_t)n < max_raw_bytes);

        while (i < n) {
            uint8_t ch = chunk[i];
            char esc[6];
            size_t elen;

            if (ch < 0x20U || ch == '"' || ch == '\\') {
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
                if (*pos + elen + reserve_tail > cap) {
                    stop = true;
                    break;
                }
                memcpy(dst + *pos, esc, elen);
                *pos += elen;
                i++;
            } else if (ch >= 0x80U) {
                int ulen = utf8_check_len(chunk + i, n - i);
                if (ulen == 0 && i > 0U && may_have_more) {
                    break;
                }
                if (ulen > 1) {
                    size_t slen = (size_t)ulen;
                    if (*pos + slen + reserve_tail > cap) {
                        stop = true;
                        break;
                    }
                    memcpy(dst + *pos, chunk + i, slen);
                    *pos += slen;
                    i += slen;
                } else {
                    esc[0] = '\\'; esc[1] = 'u'; esc[2] = '0'; esc[3] = '0';
                    esc[4] = k_hex[(ch >> 4) & 0x0FU];
                    esc[5] = k_hex[ch & 0x0FU];
                    elen = 6U;
                    if (*pos + elen + reserve_tail > cap) {
                        stop = true;
                        break;
                    }
                    memcpy(dst + *pos, esc, elen);
                    *pos += elen;
                    i++;
                }
            } else {
                if (*pos + 1U + reserve_tail > cap) {
                    stop = true;
                    break;
                }
                dst[(*pos)++] = (char)ch;
                i++;
            }
        }

        *cursor = chunk_cursor - (uint32_t)(n - i);
        total_raw += (uint32_t)i;
        if (i < n || n < take) {
            break;
        }
    }

    dst[*pos] = '\0';
    if (dropped_out != NULL) {
        *dropped_out = total_dropped;
    }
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

static uint32_t effective_custom_ntp_ip(const PlayerUiAlarmSnapshot *snap)
{
    if (s_pending_ntp_valid) {
        if (snap->ntp_server_ip == s_pending_ntp_ip ||
            (uint32_t)(s_last_now_ms - s_pending_ntp_set_ms) >= NET_SERVICE_NTP_OVERRIDE_MS) {
            s_pending_ntp_valid = false;
        } else {
            return s_pending_ntp_ip;
        }
    }
    return snap->ntp_server_ip;
}

static void update_sntp_servers(bool bound)
{
    PlayerUiAlarmSnapshot snap;
    uint32_t custom_ip;

    player_ui_get_alarm_snapshot(&snap);
    custom_ip = effective_custom_ntp_ip(&snap);
    if (!bound && (custom_ip & NET_DHCP_LL_MASK) != NET_SERVICE_LL_PREFIX) {
        custom_ip = 0U;
    }
    net_sntp_set_servers(&s_sntp, custom_ip,
                         net_dhcp_ntp_ip(&s_dhcp),
                         net_dhcp_dns_ip(&s_dhcp));
}

static void build_ui_clock_summary(PlayerUiClockSummary *out)
{
    PlayerUiAlarmSnapshot alm;
    RtcDateTime local_dt;
    uint32_t utc_epoch = 0U;
    bool valid;

    memset(out, 0, sizeof *out);
    memset(&local_dt, 0, sizeof local_dt);
    player_ui_get_alarm_snapshot(&alm);
    out->tz_offset_min = alm.tz_offset_min;
    copy_str(out->sntp_state, sizeof out->sntp_state,
             net_sntp_state_name(net_sntp_state(&s_sntp)));

    valid = rtc_clock_is_valid() && rtc_clock_get_utc(&utc_epoch) &&
            calendar_utc_to_local(utc_epoch, alm.tz_offset_min, &local_dt);
    if (valid) {
        out->valid = true;
        out->utc_epoch = utc_epoch;
        out->year = local_dt.year;
        out->month = local_dt.month;
        out->day = local_dt.day;
        out->hour = local_dt.hour;
        out->minute = local_dt.minute;
        out->second = local_dt.second;
        out->weekday = local_dt.weekday;
    }
}

static void push_ui_clock_summary_if_changed(void)
{
    PlayerUiClockSummary next;

    build_ui_clock_summary(&next);
    if (!s_clock_summary_pushed ||
        memcmp(&s_last_clock_summary, &next, sizeof next) != 0) {
        s_last_clock_summary = next;
        s_clock_summary_pushed = true;
        player_ui_set_clock_summary(&next);
    }
}

static uint32_t console_op_head_seq(void *ctx)
{
    (void)ctx;
    return console_mirror_head_seq();
}

static size_t console_op_read(void *ctx, uint32_t *cursor, uint8_t *dst,
                              size_t cap, uint32_t *dropped_out)
{
    (void)ctx;
    return console_mirror_read(cursor, dst, cap, dropped_out);
}

static void console_op_exec_line(void *ctx, const char *line)
{
    (void)ctx;
    uart_cmd_process_line(line);
}

static const NetConsoleOps k_console_ops = {
    console_op_head_seq,
    console_op_read,
    console_op_exec_line
};

static void on_sntp_sync(void *ctx, uint32_t utc_epoch, uint32_t server_ip)
{
    (void)ctx;
    (void)server_ip;
    (void)rtc_clock_set_utc(utc_epoch, RTC_TIME_SRC_SNTP);
    push_ui_clock_summary_if_changed();
}

static bool http_ota_is_active(void)
{
    return s_ota.state == NET_OTA_HEADER ||
           s_ota.state == NET_OTA_STAGING ||
           s_ota.state == NET_OTA_REBOOT_PENDING;
}

static bool sd_upload_busy(void)
{
    return s_upload_lock_held ||
           net_upload_state(&s_upload) == NET_UPLOAD_RECEIVING ||
           player_sd_rw_active();
}

static bool is_valid_pcm_rate(uint32_t rate)
{
    return rate == 32000U || rate == 44100U || rate == 48000U;
}

static bool is_hard_suppressed(const PlayerDiagnostics *diag, const PlayerUiAlarmSnapshot *alm)
{
    return http_ota_is_active() ||
           sd_upload_busy() ||
           (diag != NULL && diag->usb_msc.active) ||
           (alm != NULL && alm->state == (uint8_t)ALARM_STATE_RINGING);
}

static bool radio_is_active(void)
{
    NetRadioState st;

    if (s_radio_start_pending) {
        return true;
    }
    if (s_radio_stop_requested) {
        return false;
    }
    st = net_radio_state(&s_radio);
    return st == NET_RADIO_DNS ||
           st == NET_RADIO_CONNECTING ||
           st == NET_RADIO_HTTP_HDR ||
           st == NET_RADIO_STREAMING;
}

static void flush_deferred_net_audio(uint32_t now_ms)
{
    if (s_ws_close_requested) {
        s_ws_close_requested = false;
        net_http_close_ws_audio(&s_http, now_ms);
    }
    if (s_radio_stop_requested) {
        s_radio_stop_requested = false;
        net_radio_stop(&s_radio, now_ms);
    }
    if (s_radio_start_pending) {
        char err[NET_RADIO_ERR_MAX];
        s_radio_start_pending = false;
        err[0] = '\0';
        (void)net_radio_start(&s_radio, s_radio_pending_url, now_ms,
                              err, sizeof err);
        s_radio_pending_url[0] = '\0';
    }
}

static PlayerUiNetAudioMode active_audio_mode(void)
{
    if (!s_initialized) {
        return PLAYER_UI_NET_AUDIO_IDLE;
    }
    if (radio_is_active()) {
        return PLAYER_UI_NET_AUDIO_RADIO;
    }
    if (s_ws_active && !s_ws_close_requested) {
        return PLAYER_UI_NET_AUDIO_WS;
    }
    if (net_audio_is_active(&s_audio)) {
        return PLAYER_UI_NET_AUDIO_UDP;
    }
    return PLAYER_UI_NET_AUDIO_IDLE;
}

static const char *net_audio_mode_name(PlayerUiNetAudioMode mode)
{
    switch (mode) {
    case PLAYER_UI_NET_AUDIO_UDP:   return "UDP";
    case PLAYER_UI_NET_AUDIO_WS:    return "WS";
    case PLAYER_UI_NET_AUDIO_RADIO: return "RADIO";
    case PLAYER_UI_NET_AUDIO_IDLE:
    default:                        return "IDLE";
    }
}

static void format_rate_subtitle(char *buf, size_t cap, const char *prefix, uint32_t rate)
{
    if (buf == NULL || cap == 0U) {
        return;
    }
    if (rate == 0U) {
        (void)snprintf(buf, cap, "%s", prefix);
    } else if ((rate % 1000U) == 0U) {
        (void)snprintf(buf, cap, "%s %lukHz", prefix, (unsigned long)(rate / 1000U));
    } else {
        uint32_t tenths = (rate + 50U) / 100U;
        (void)snprintf(buf, cap, "%s %lu.%lukHz", prefix,
                       (unsigned long)(tenths / 10U),
                       (unsigned long)(tenths % 10U));
    }
}

static uint32_t radio_current_sample_rate(void)
{
    if (s_radio.codec == NET_RADIO_CODEC_WAV) {
        return s_radio.wav_rate;
    }
    if (s_radio.codec == NET_RADIO_CODEC_MP3) {
        return s_radio.icy_sr;
    }
    return 0U;
}

static void build_ui_net_audio_summary(PlayerUiNetAudioSummary *out)
{
    PlayerUiNetAudioMode mode;

    memset(out, 0, sizeof *out);
    if (!s_initialized) {
        return;
    }
    mode = active_audio_mode();
    out->mode = (uint8_t)mode;
    if (mode == PLAYER_UI_NET_AUDIO_IDLE) {
        return;
    }
    if (mode == PLAYER_UI_NET_AUDIO_UDP) {
        uint32_t rate = s_audio.active ? s_audio.sample_rate : 0U;
        out->sample_rate = rate;
        out->fill_pct = player_net_pcm_fill_pct();
        copy_str(out->badge, sizeof out->badge, "UDP");
        copy_str(out->title, sizeof out->title,
                 s_audio.title[0] != '\0' ? s_audio.title : "LAN DAC");
        if (s_audio.artist[0] != '\0') {
            copy_str(out->subtitle, sizeof out->subtitle, s_audio.artist);
        } else {
            format_rate_subtitle(out->subtitle, sizeof out->subtitle,
                                 "LAN DAC \xC2\xB7 UDP", rate);
        }
    } else if (mode == PLAYER_UI_NET_AUDIO_WS) {
        out->sample_rate = s_ws_sample_rate;
        out->fill_pct = player_net_pcm_fill_pct();
        copy_str(out->badge, sizeof out->badge, "WS");
        copy_str(out->title, sizeof out->title,
                 s_ws_title[0] != '\0' ? s_ws_title : "Web Cast");
        if (s_ws_artist[0] != '\0') {
            copy_str(out->subtitle, sizeof out->subtitle, s_ws_artist);
        } else {
            format_rate_subtitle(out->subtitle, sizeof out->subtitle,
                                 "Web Cast \xC2\xB7", s_ws_sample_rate);
        }
    } else if (s_radio_start_pending) {
        out->sample_rate = 0U;
        out->fill_pct = 0U;
        copy_str(out->badge, sizeof out->badge, "ICY");
        copy_str(out->title, sizeof out->title, "Web Radio");
        copy_str(out->subtitle, sizeof out->subtitle, "HTTP Radio");
    } else {
        uint32_t radio_sr = radio_current_sample_rate();
        if (radio_sr == 0U && s_audio_owner == NET_AUDIO_OWNER_RADIO && s_owner_player_seen) {
            PlayerDiagnostics diag;
            player_get_diagnostics(&diag);
            radio_sr = diag.sample_rate;
        }
        out->sample_rate = radio_sr;
        out->fill_pct = 0U;
        copy_str(out->badge, sizeof out->badge,
                 (s_radio.codec == NET_RADIO_CODEC_WAV) ? "WAV" : "ICY");
        if (s_radio.title[0] != '\0') {
            copy_str(out->title, sizeof out->title, s_radio.title);
        } else if (s_radio.station[0] != '\0') {
            copy_str(out->title, sizeof out->title, s_radio.station);
        } else {
            copy_str(out->title, sizeof out->title, "Web Radio");
        }
        if (s_radio.station[0] != '\0') {
            (void)snprintf(out->subtitle, sizeof out->subtitle,
                           "HTTP Radio \xC2\xB7 %s", s_radio.station);
        } else {
            copy_str(out->subtitle, sizeof out->subtitle, "HTTP Radio");
        }
    }
}

static void push_ui_net_audio_summary_if_changed(void)
{
    PlayerUiNetAudioSummary next;

    if (!s_initialized) {
        return;
    }
    build_ui_net_audio_summary(&next);
    if (!s_net_audio_summary_pushed ||
        memcmp(&s_last_net_audio_summary, &next, sizeof next) != 0) {
        s_last_net_audio_summary = next;
        s_net_audio_summary_pushed = true;
        player_ui_set_net_audio_summary(&next);
    }
}

static void clear_owner_if(NetAudioOwner owner, bool send_player_stop)
{
    if (s_audio_owner != owner) {
        return;
    }
    if (owner == NET_AUDIO_OWNER_UDP || owner == NET_AUDIO_OWNER_WS) {
        NetPcmRingStats rstats;
        player_net_pcm_get_stats(&rstats);
        s_last_underruns = rstats.underruns;
        s_last_drift_samples = rstats.drift_samples;
    } else if (owner == NET_AUDIO_OWNER_RADIO && s_owner_player_seen) {
        PlayerDiagnostics d;
        player_get_diagnostics(&d);
        s_last_underruns = d.underruns;
        s_last_drift_samples = 0;
    }
    s_audio_owner = NET_AUDIO_OWNER_NONE;
    s_owner_player_seen = false;
    if (send_player_stop) {
        PlayerDiagnostics diag;
        PlayerUiAlarmSnapshot alm;
        player_get_diagnostics(&diag);
        player_ui_get_alarm_snapshot(&alm);
        if (!diag.usb_msc.active && alm.state != (uint8_t)ALARM_STATE_RINGING) {
            (void)player_request(PLAYER_COMMAND_STOP, NULL, 0U);
        }
    }
}

static void sync_udp_suppression(bool hard_suppressed)
{
    bool suppress = hard_suppressed || s_ws_active || s_ws_close_requested || radio_is_active();
    net_audio_set_suppressed(&s_audio, suppress);
}

static void stop_all_net_audio(bool send_player_stop)
{
    bool had_owner = (s_audio_owner != NET_AUDIO_OWNER_NONE);
    NetAudioOwner prev = s_audio_owner;

    if (had_owner) {
        clear_owner_if(prev, send_player_stop);
    }
    net_audio_stop(&s_audio);
    s_radio_start_pending = false;
    s_radio_pending_url[0] = '\0';
    if (net_radio_state(&s_radio) != NET_RADIO_IDLE &&
        net_radio_state(&s_radio) != NET_RADIO_ERROR) {
        s_radio_stop_requested = true;
    }
    if (s_ws_active) {
        s_ws_started = false;
        s_ws_window_paused = false;
        s_ws_wake_pending = false;
        s_ws_close_requested = true;
    }
    {
        PlayerDiagnostics diag;
        PlayerUiAlarmSnapshot alm;
        player_get_diagnostics(&diag);
        player_ui_get_alarm_snapshot(&alm);
        sync_udp_suppression(is_hard_suppressed(&diag, &alm));
    }
    push_ui_net_audio_summary_if_changed();
}

static void enforce_arbitration(void)
{
    PlayerDiagnostics diag;
    PlayerUiAlarmSnapshot alm;
    bool hard;

    if (!s_initialized) {
        return;
    }
    player_get_diagnostics(&diag);
    player_ui_get_alarm_snapshot(&alm);
    if (diag.usb_msc.active || s_last_usb_msc_active) {
        if (diag.usb_msc.active) {
            s_sd_space_valid = false;
        }
        s_last_usb_msc_active = diag.usb_msc.active;
    }
    hard = is_hard_suppressed(&diag, &alm);
    if (hard) {
        bool allow_stop = http_ota_is_active() &&
                          !diag.usb_msc.active &&
                          alm.state != (uint8_t)ALARM_STATE_RINGING;
        stop_all_net_audio(allow_stop);
        return;
    }

    if (s_audio_owner != NET_AUDIO_OWNER_NONE) {
        PlayerAudioSource expected = (s_audio_owner == NET_AUDIO_OWNER_RADIO)
                                     ? PLAYER_AUDIO_SOURCE_NET_STREAM
                                     : PLAYER_AUDIO_SOURCE_NET_PCM;
        if (diag.generation != s_owner_start_gen && diag.audio_source == expected) {
            s_owner_player_seen = true;
        }
        if ((diag.audio_source == PLAYER_AUDIO_SOURCE_SD &&
             (diag.state == PLAYER_PLAYING || diag.state == PLAYER_STARTING) &&
             (s_owner_player_seen || (!diag.command_pending && diag.generation != s_owner_start_gen))) ||
            (diag.generation != s_owner_start_gen && !diag.command_pending &&
             (diag.state == PLAYER_STOPPED || diag.state == PLAYER_ERROR))) {
            stop_all_net_audio(false);
            return;
        }
    } else {
        bool sd_started = (diag.audio_source == PLAYER_AUDIO_SOURCE_SD &&
                           (diag.state == PLAYER_PLAYING || diag.state == PLAYER_STARTING) &&
                           !diag.command_pending);
        if (sd_started && s_ws_active && !s_ws_started && !s_ws_close_requested &&
            diag.generation != s_ws_start_gen) {
            s_ws_window_paused = false;
            s_ws_wake_pending = false;
            s_ws_close_requested = true;
            sync_udp_suppression(false);
            push_ui_net_audio_summary_if_changed();
            return;
        }
        if (sd_started && radio_is_active() &&
            diag.generation != s_radio_start_gen) {
            s_radio_start_pending = false;
            s_radio_pending_url[0] = '\0';
            s_radio_stop_requested = true;
            sync_udp_suppression(false);
            push_ui_net_audio_summary_if_changed();
            return;
        }
    }

    sync_udp_suppression(false);
}

/* ---- NetAudio callbacks (UDP 4010) ---- */
static bool udp_on_start(void *ctx, uint32_t sample_rate, uint32_t sender_ip)
{
    PlayerDiagnostics diag;
    PlayerUiAlarmSnapshot alm;

    (void)ctx;
    (void)sender_ip;
    player_get_diagnostics(&diag);
    player_ui_get_alarm_snapshot(&alm);
    if (!s_audio_enabled || is_hard_suppressed(&diag, &alm) ||
        s_ws_active || s_ws_close_requested || radio_is_active()) {
        return false;
    }
    if (!player_net_pcm_configure((sample_rate * 80U) / 1000U, true)) {
        return false;
    }
    if (player_request(PLAYER_COMMAND_NET_PCM, "UDP", sample_rate) != PLAYER_CONTROL_OK) {
        return false;
    }
    s_audio_owner = NET_AUDIO_OWNER_UDP;
    s_owner_start_gen = diag.generation;
    s_owner_player_seen = false;
    s_last_underruns = 0U;
    s_last_drift_samples = 0;
    push_ui_net_audio_summary_if_changed();
    return true;
}

static void udp_on_pcm(void *ctx, const int16_t *pcm, uint32_t frames)
{
    (void)ctx;
    (void)player_net_pcm_write(pcm, frames);
}

static void udp_on_silence(void *ctx, uint32_t frames)
{
    (void)ctx;
    player_net_pcm_write_silence(frames);
}

static void udp_on_meta(void *ctx, const char *title, const char *artist, const char *source)
{
    (void)ctx;
    (void)title;
    (void)artist;
    (void)source;
    push_ui_net_audio_summary_if_changed();
}

static void udp_on_stop(void *ctx)
{
    (void)ctx;
    clear_owner_if(NET_AUDIO_OWNER_UDP, true);
    push_ui_net_audio_summary_if_changed();
}

static uint8_t udp_get_fill_pct(void *ctx)
{
    (void)ctx;
    return player_net_pcm_fill_pct();
}

static const NetAudioOps k_audio_ops = {
    udp_on_start,
    udp_on_pcm,
    udp_on_silence,
    udp_on_meta,
    udp_on_stop,
    udp_get_fill_pct
};

/* ---- NetRadio callbacks (HTTP/ICY pull) ---- */
static bool radio_on_stream_start(void *ctx, NetRadioCodec codec,
                                  uint32_t sample_rate, uint8_t channels,
                                  const char *station)
{
    PlayerDiagnostics diag;
    PlayerUiAlarmSnapshot alm;
    TrackCodec track_codec;
    uint32_t param;

    (void)ctx;
    (void)station;
    player_get_diagnostics(&diag);
    player_ui_get_alarm_snapshot(&alm);
    if (is_hard_suppressed(&diag, &alm)) {
        return false;
    }
    if (codec == NET_RADIO_CODEC_MP3) {
        track_codec = TRACK_CODEC_MP3;
        param = PLAYER_NET_STREAM_PARAM(track_codec, channels <= 2U ? channels : 2U, 0U);
    } else if (codec == NET_RADIO_CODEC_WAV) {
        track_codec = TRACK_CODEC_WAV;
        param = PLAYER_NET_STREAM_PARAM(track_codec, channels, sample_rate);
    } else {
        return false;
    }
    if (player_request(PLAYER_COMMAND_NET_STREAM,
                       (codec == NET_RADIO_CODEC_WAV) ? "WAV" : "ICY",
                       param) != PLAYER_CONTROL_OK) {
        return false;
    }
    s_audio_owner = NET_AUDIO_OWNER_RADIO;
    s_owner_start_gen = diag.generation;
    s_owner_player_seen = false;
    s_radio_sample_rate = sample_rate;
    s_last_underruns = 0U;
    s_last_drift_samples = 0;
    push_ui_net_audio_summary_if_changed();
    return true;
}

static size_t radio_stream_free(void *ctx)
{
    (void)ctx;
    return player_net_stream_free();
}

static size_t radio_stream_push(void *ctx, const uint8_t *data, size_t len)
{
    (void)ctx;
    return player_net_stream_push(data, len);
}

static void radio_stream_eof(void *ctx, bool error)
{
    (void)ctx;
    player_net_stream_eof(error);
    if (error) {
        clear_owner_if(NET_AUDIO_OWNER_RADIO, true);
    } else if (s_audio_owner == NET_AUDIO_OWNER_RADIO) {
        s_audio_owner = NET_AUDIO_OWNER_NONE;
        s_owner_player_seen = false;
    }
    push_ui_net_audio_summary_if_changed();
}

static void radio_on_meta(void *ctx, const char *title, const char *station)
{
    (void)ctx;
    (void)title;
    (void)station;
    push_ui_net_audio_summary_if_changed();
}

static const NetRadioOps k_radio_ops = {
    radio_on_stream_start,
    radio_stream_free,
    radio_stream_push,
    radio_stream_eof,
    radio_on_meta
};

/* ---- WebSocket /ws/audio callbacks (acyclic per Ruling #3) ---- */
static bool start_ws_playback(uint32_t rate)
{
    PlayerDiagnostics diag;
    PlayerUiAlarmSnapshot alm;

    if (!s_ws_active || s_ws_close_requested || !is_valid_pcm_rate(rate)) {
        return false;
    }
    player_get_diagnostics(&diag);
    player_ui_get_alarm_snapshot(&alm);
    if (is_hard_suppressed(&diag, &alm)) {
        s_ws_close_requested = true;
        return false;
    }
    if (!player_net_pcm_configure((rate * 120U) / 1000U, false)) {
        return false;
    }
    if (player_request(PLAYER_COMMAND_NET_PCM, "WS", rate) != PLAYER_CONTROL_OK) {
        return false;
    }
    s_ws_started = true;
    s_ws_sample_rate = rate;
    s_audio_owner = NET_AUDIO_OWNER_WS;
    s_owner_start_gen = diag.generation;
    s_owner_player_seen = false;
    s_last_underruns = 0U;
    s_last_drift_samples = 0;
    push_ui_net_audio_summary_if_changed();
    return true;
}

static bool ws_audio_accept(void *ctx, int *http_status_out)
{
    PlayerDiagnostics diag;
    PlayerUiAlarmSnapshot alm;

    (void)ctx;
    player_get_diagnostics(&diag);
    player_ui_get_alarm_snapshot(&alm);
    if (is_hard_suppressed(&diag, &alm)) {
        if (http_status_out != NULL) {
            *http_status_out = 409;
        }
        return false;
    }

    s_ws_close_requested = false;
    net_audio_set_suppressed(&s_audio, true);
    clear_owner_if(NET_AUDIO_OWNER_RADIO, true);
    s_radio_start_pending = false;
    s_radio_pending_url[0] = '\0';
    if (net_radio_state(&s_radio) != NET_RADIO_IDLE &&
        net_radio_state(&s_radio) != NET_RADIO_ERROR) {
        s_radio_stop_requested = true;
    }

    s_ws_active = true;
    s_ws_started = false;
    s_ws_window_paused = false;
    s_ws_wake_pending = false;
    s_ws_sample_rate = 0U;
    s_ws_pending_rate = 0U;
    s_ws_start_gen = diag.generation;
    s_ws_title[0] = '\0';
    s_ws_artist[0] = '\0';
    copy_str(s_ws_source, sizeof s_ws_source, "Web Cast");
    s_last_underruns = 0U;
    s_last_drift_samples = 0;
    push_ui_net_audio_summary_if_changed();
    return true;
}

static void ws_audio_text(void *ctx, const char *text, size_t len)
{
    char local[NET_WS_TEXT_MAX + 1U];
    char cmd[16];
    char str_buf[NET_AUDIO_TITLE_MAX];
    bool has_field = false;
    int32_t rate_i32 = 48000;
    uint32_t rate = (s_ws_sample_rate != 0U)
                    ? s_ws_sample_rate
                    : ((s_ws_pending_rate != 0U) ? s_ws_pending_rate : 48000U);
    size_t copy_len;

    (void)ctx;
    if (!s_ws_active || s_ws_close_requested || text == NULL || len == 0U) {
        return;
    }
    s_ws_wake_pending = false;
    copy_len = (len > NET_WS_TEXT_MAX) ? NET_WS_TEXT_MAX : len;
    memcpy(local, text, copy_len);
    local[copy_len] = '\0';

    if (net_http_json_get_str(local, "cmd", cmd, sizeof cmd)) {
        if (strcmp(cmd, "ping") == 0) {
            return;
        }
        if (strcmp(cmd, "stop") == 0) {
            s_ws_started = false;
            s_ws_window_paused = false;
            clear_owner_if(NET_AUDIO_OWNER_WS, true);
            s_ws_close_requested = true;
            push_ui_net_audio_summary_if_changed();
            return;
        }
        return;
    }

    if (json_parse_i32_field(local, "rate", &has_field, &rate_i32) && has_field) {
        if (rate_i32 <= 0 || !is_valid_pcm_rate((uint32_t)rate_i32)) {
            return;
        }
        rate = (uint32_t)rate_i32;
    } else if (has_field) {
        return;
    }
    s_ws_pending_rate = rate;

    if (net_http_json_get_str(local, "title", str_buf, sizeof str_buf)) {
        copy_str(s_ws_title, sizeof s_ws_title, str_buf);
    }
    if (net_http_json_get_str(local, "artist", str_buf, sizeof str_buf)) {
        copy_str(s_ws_artist, sizeof s_ws_artist, str_buf);
    }
    if (net_http_json_get_str(local, "source", str_buf, sizeof str_buf)) {
        copy_str(s_ws_source, sizeof s_ws_source, str_buf);
    } else if (s_ws_source[0] == '\0') {
        copy_str(s_ws_source, sizeof s_ws_source, "Web Cast");
    }

    if (!s_ws_started || s_ws_sample_rate != rate) {
        (void)start_ws_playback(rate);
    } else {
        push_ui_net_audio_summary_if_changed();
    }
}

static void ws_audio_pcm(void *ctx, const int16_t *pcm, uint32_t frames)
{
    (void)ctx;
    if (!s_ws_active || s_ws_close_requested || pcm == NULL || frames == 0U) {
        return;
    }
    s_ws_wake_pending = false;
    if (!s_ws_started) {
        if (s_ws_source[0] == '\0') {
            copy_str(s_ws_source, sizeof s_ws_source, "Web Cast");
        }
        if (!start_ws_playback(s_ws_pending_rate != 0U ? s_ws_pending_rate : 48000U)) {
            return;
        }
    }
    (void)player_net_pcm_write(pcm, frames);
}

static uint16_t ws_audio_rx_window(void *ctx)
{
    uint32_t free_bytes;

    (void)ctx;
    if (!s_ws_active || s_ws_close_requested) {
        return 0U;
    }
    if (!s_ws_started) {
        return NET_TCP_MSS;
    }
    free_bytes = player_net_pcm_free_frames() * 4U;
    if (free_bytes < NET_SERVICE_WS_PAUSE_BYTES) {
        s_ws_window_paused = true;
        return 0U;
    }
    s_ws_window_paused = false;
    return (uint16_t)(free_bytes > NET_SERVICE_WS_RX_WINDOW_MAX
                      ? NET_SERVICE_WS_RX_WINDOW_MAX
                      : free_bytes);
}

static void ws_audio_close(void *ctx)
{
    PlayerDiagnostics diag;
    PlayerUiAlarmSnapshot alm;

    (void)ctx;
    /* Pre-flight Ruling #3: never call net_http_close_ws_audio() from this callback. */
    s_ws_active = false;
    s_ws_started = false;
    s_ws_window_paused = false;
    s_ws_wake_pending = false;
    s_ws_close_requested = false;
    s_ws_sample_rate = 0U;
    s_ws_pending_rate = 0U;
    s_ws_title[0] = '\0';
    s_ws_artist[0] = '\0';
    s_ws_source[0] = '\0';
    clear_owner_if(NET_AUDIO_OWNER_WS, true);
    player_get_diagnostics(&diag);
    player_ui_get_alarm_snapshot(&alm);
    sync_udp_suppression(is_hard_suppressed(&diag, &alm));
    push_ui_net_audio_summary_if_changed();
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
    bool bound = (state == NET_DHCP_BOUND);

    (void)ctx;
    (void)mask;
    (void)gw;
    push_ui_summary_if_changed();
    if (ip != 0U && (state == NET_DHCP_BOUND || state == NET_DHCP_LINKLOCAL)) {
        net_mdns_announce(&s_mdns, s_last_now_ms);
    }
    update_sntp_servers(bound);
    net_radio_set_dns(&s_radio, bound ? net_dhcp_dns_ip(&s_dhcp) : 0U);
    net_sntp_on_network(&s_sntp, bound, s_eth_ready && s_cached_link_up, s_last_now_ms);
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
    PlayerUiAlarmSnapshot alm;
    RtcDateTime local_dt;
    NetOtaStatus ota_st;
    const AppVersionDescriptor *ver = app_version_descriptor();
    int8_t eq_bands[AUDIO_EQ_BANDS];
    char ip_buf[16];
    char clock_buf[8];
    char alarm_buf[8];
    uint32_t utc_epoch = 0U;
    bool clock_valid;
    uint32_t pos_ms = 0U;
    uint32_t sample_rate;
    uint32_t bitrate_kbps;
    const char *format_str;
    size_t pos = 0U;

    (void)ctx;
    if (out == NULL || cap == 0U) {
        return 0U;
    }
    player_get_diagnostics(&player);
    player_ui_get_track_summary(&ts);
    player_ui_get_alarm_snapshot(&alm);
    net_ota_get_status(&s_ota, &ota_st);
    audio_eq_preset_bands((uint8_t)player.eq_preset, player.custom_eq_bands, eq_bands);
    format_ipv4(s_core.ip, ip_buf, sizeof ip_buf);

    memset(&local_dt, 0, sizeof local_dt);
    clock_valid = rtc_clock_is_valid() && rtc_clock_get_utc(&utc_epoch) &&
                  calendar_utc_to_local(utc_epoch, alm.tz_offset_min, &local_dt);
    if (clock_valid) {
        (void)snprintf(clock_buf, sizeof clock_buf, "%02u:%02u",
                       (unsigned)local_dt.hour, (unsigned)local_dt.minute);
    } else {
        clock_buf[0] = '\0';
    }
    (void)snprintf(alarm_buf, sizeof alarm_buf, "%02u:%02u",
                   (unsigned)alm.hour, (unsigned)alm.minute);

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
    format_str = codec_format_name(player.codec);
    if (player.state == PLAYER_STOPPED && ts.track_index >= 0) {
        if (player_library_path((uint32_t)ts.track_index,
                                s_path_scratch, sizeof s_path_scratch)) {
            AudioFormat bm_fmt = audio_format_from_path(s_path_scratch);
            if (bm_fmt != AUDIO_FORMAT_UNKNOWN) {
                format_str = format_token_name(bm_fmt);
            }
        }
    }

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
                         format_str,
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
                         ",\"sec\":%u,\"ota\":\"%s\",\"seekable\":%s,\"usb\":%s"
                         ",\"gen\":%" PRIu32
                         ",\"clock\":\"%s\",\"clockValid\":%s"
                         ",\"alarmEnabled\":%s,\"alarmTime\":\"%s\",\"alarmState\":\"%s\""
                         ",\"netAudio\":\"%s\"}",
                         (unsigned)ver->security_counter,
                         net_ota_state_name(ota_st.state),
                         player.seekable ? "true" : "false",
                         player.usb_msc.active ? "true" : "false",
                         player.generation,
                         clock_buf,
                         clock_valid ? "true" : "false",
                         alm.enabled ? "true" : "false",
                         alarm_buf,
                         alarm_clock_state_name((AlarmState)alm.state),
                         net_audio_mode_name(active_audio_mode()))) {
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
    RtcClockDiagnostics rtc_diag;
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
    rtc_clock_get_diagnostics(&rtc_diag);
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
                         ",\"uptimeMs\":%" PRIu32
                         ",\"rtc\":\"%s\",\"sntp\":\"%s\",\"conClients\":%" PRIu32
                         ",\"stacks\":[",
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
                         s_last_now_ms,
                         rtc_clock_osc_name(rtc_diag.osc),
                         d.sntp_state != NULL ? d.sntp_state : "IDLE",
                         d.console_clients)) {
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
    if (sd_upload_busy() &&
        (strcmp(cmd, "play") == 0 || strcmp(cmd, "pause") == 0 ||
         strcmp(cmd, "resume") == 0 || strcmp(cmd, "stop") == 0 ||
         strcmp(cmd, "prev") == 0 || strcmp(cmd, "next") == 0 ||
         strcmp(cmd, "seek") == 0 || strcmp(cmd, "rescan") == 0)) {
        return json_reply_err(409, "sd upload active", resp_json, resp_cap);
    }

    if (strcmp(cmd, "play") == 0) {
        int32_t start_ms = 0;
        PlayerControlResult res;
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
        res = player_request(PLAYER_COMMAND_PLAY, s_path_scratch, (uint32_t)start_ms);
        if (res == PLAYER_CONTROL_OK) {
            stop_all_net_audio(false);
            player_ui_notify_remote_transport(false);
        }
        return map_player_result(res, resp_json, resp_cap);
    }
    if (strcmp(cmd, "pause") == 0) {
        PlayerControlResult res = player_request(PLAYER_COMMAND_PAUSE, NULL, 0U);
        if (res == PLAYER_CONTROL_OK) {
            player_ui_notify_remote_transport(false);
        }
        return map_player_result(res, resp_json, resp_cap);
    }
    if (strcmp(cmd, "resume") == 0) {
        PlayerControlResult res = player_request(PLAYER_COMMAND_RESUME, NULL, 0U);
        if (res == PLAYER_CONTROL_OK) {
            player_ui_notify_remote_transport(false);
        }
        return map_player_result(res, resp_json, resp_cap);
    }
    if (strcmp(cmd, "stop") == 0) {
        PlayerControlResult res = player_request(PLAYER_COMMAND_STOP, NULL, 0U);
        if (res == PLAYER_CONTROL_OK) {
            stop_all_net_audio(false);
            player_ui_notify_remote_transport(true);
        }
        return map_player_result(res, resp_json, resp_cap);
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
        PlayerControlResult res;
        if (!net_http_json_get_int(body, "value", &val_int) || val_int < 0 || val_int > 100) {
            return json_reply_err(400, "bad volume", resp_json, resp_cap);
        }
        res = player_request(PLAYER_COMMAND_VOLUME, NULL, (uint32_t)val_int);
        if (res == PLAYER_CONTROL_OK) {
            player_ui_notify_remote_volume();
        }
        return map_player_result(res, resp_json, resp_cap);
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

static size_t http_build_console_json(void *ctx, const char *query, char *out, size_t cap)
{
    char since_param[16];
    uint32_t since = 0U;
    bool has_since;
    uint32_t cursor;
    uint32_t dropped = 0U;
    size_t text_pos;
    size_t text_len;
    char hdr[NET_SERVICE_CONSOLE_HDR_RESV];
    int hdr_len;

    (void)ctx;
    if (out == NULL || cap <= NET_SERVICE_CONSOLE_HDR_RESV + 4U) {
        return 0U;
    }

    has_since = net_http_query_param(query, "since", since_param, sizeof since_param) &&
                parse_u32_strict(since_param, &since);
    if (!has_since || since == 0U) {
        uint32_t head = console_mirror_head_seq();
        cursor = (head > NET_CONSOLE_REPLAY_BYTES) ? (head - NET_CONSOLE_REPLAY_BYTES) : 0U;
    } else {
        cursor = since;
    }

    text_pos = NET_SERVICE_CONSOLE_HDR_RESV;
    out[text_pos] = '\0';
    json_append_console_stream(out, cap, &text_pos, &cursor,
                               NET_CONSOLE_REPLAY_BYTES, &dropped);
    text_len = text_pos - NET_SERVICE_CONSOLE_HDR_RESV;
    hdr_len = snprintf(hdr, sizeof hdr,
                       "{\"seq\":%" PRIu32 ",\"dropped\":%" PRIu32 ",\"text\":\"",
                       cursor, dropped);
    if (hdr_len <= 0 || (size_t)hdr_len >= sizeof hdr) {
        return 0U;
    }
    memcpy(out, hdr, (size_t)hdr_len);
    memmove(out + hdr_len, out + NET_SERVICE_CONSOLE_HDR_RESV, text_len);
    out[(size_t)hdr_len + text_len] = '"';
    out[(size_t)hdr_len + text_len + 1U] = '}';
    out[(size_t)hdr_len + text_len + 2U] = '\0';
    return (size_t)hdr_len + text_len + 2U;
}

static int http_handle_console(void *ctx, const char *body, size_t body_len,
                               char *resp_json, size_t resp_cap)
{
    char cmd[NET_CONSOLE_LINE_MAX];
    size_t start;
    size_t end;
    size_t i;
    uint32_t before_seq;
    uint32_t after_seq;
    uint32_t cursor;
    uint32_t max_bytes;
    size_t text_pos;
    size_t text_len;
    char hdr[NET_SERVICE_CONSOLE_HDR_RESV];
    int hdr_len;

    (void)ctx;
    (void)body_len;
    if (resp_json == NULL || resp_cap <= NET_SERVICE_CONSOLE_HDR_RESV + 4U) {
        return 500;
    }
    if (http_ota_is_active()) {
        return json_reply_err(409, "ota active", resp_json, resp_cap);
    }
    if (body == NULL || !net_http_json_get_str(body, "cmd", cmd, sizeof cmd)) {
        return json_reply_err(400, "bad cmd", resp_json, resp_cap);
    }
    start = 0U;
    while (cmd[start] == ' ' || cmd[start] == '\t') {
        start++;
    }
    end = strlen(cmd);
    while (end > start && (cmd[end - 1U] == ' ' || cmd[end - 1U] == '\t')) {
        end--;
    }
    if (end <= start) {
        return json_reply_err(400, "empty cmd", resp_json, resp_cap);
    }
    cmd[end] = '\0';
    for (i = start; i < end; ++i) {
        if ((uint8_t)cmd[i] < 0x20U && cmd[i] != '\t') {
            return json_reply_err(400, "bad cmd", resp_json, resp_cap);
        }
    }

    before_seq = console_mirror_head_seq();
    uart_cmd_process_line(cmd + start);
    after_seq = console_mirror_head_seq();
    cursor = before_seq;
    max_bytes = after_seq - before_seq;
    if (max_bytes > CONSOLE_MIRROR_CAPACITY) {
        max_bytes = CONSOLE_MIRROR_CAPACITY;
    }

    text_pos = NET_SERVICE_CONSOLE_HDR_RESV;
    resp_json[text_pos] = '\0';
    json_append_console_stream(resp_json, resp_cap, &text_pos, &cursor, max_bytes, NULL);
    text_len = text_pos - NET_SERVICE_CONSOLE_HDR_RESV;
    hdr_len = snprintf(hdr, sizeof hdr,
                       "{\"ok\":true,\"seq\":%" PRIu32 ",\"output\":\"",
                       cursor);
    if (hdr_len <= 0 || (size_t)hdr_len >= sizeof hdr) {
        return 500;
    }
    memcpy(resp_json, hdr, (size_t)hdr_len);
    memmove(resp_json + hdr_len, resp_json + NET_SERVICE_CONSOLE_HDR_RESV, text_len);
    resp_json[(size_t)hdr_len + text_len] = '"';
    resp_json[(size_t)hdr_len + text_len + 1U] = '}';
    resp_json[(size_t)hdr_len + text_len + 2U] = '\0';
    return 200;
}

static size_t http_build_time_json(void *ctx, char *out, size_t cap)
{
    PlayerUiAlarmSnapshot alm;
    RtcClockDiagnostics rtc_diag;
    RtcDateTime utc_dt;
    RtcDateTime local_dt;
    uint32_t utc_epoch = 0U;
    uint32_t last_ntp;
    uint32_t custom_ntp;
    bool valid;
    char utc_buf[24];
    char local_buf[24];
    char hhmm_buf[8];
    char date_buf[12];
    char ntp_buf[16];
    char custom_buf[16];
    unsigned wday = 0U;
    size_t pos = 0U;

    (void)ctx;
    if (out == NULL || cap == 0U) {
        return 0U;
    }
    player_ui_get_alarm_snapshot(&alm);
    rtc_clock_get_diagnostics(&rtc_diag);
    memset(&utc_dt, 0, sizeof utc_dt);
    memset(&local_dt, 0, sizeof local_dt);
    valid = rtc_clock_is_valid() && rtc_clock_get_utc(&utc_epoch) &&
            calendar_utc_to_datetime(utc_epoch, &utc_dt) &&
            calendar_utc_to_local(utc_epoch, alm.tz_offset_min, &local_dt);
    if (valid) {
        (void)snprintf(utc_buf, sizeof utc_buf, "%04u-%02u-%02uT%02u:%02u:%02uZ",
                       (unsigned)utc_dt.year, (unsigned)utc_dt.month, (unsigned)utc_dt.day,
                       (unsigned)utc_dt.hour, (unsigned)utc_dt.minute, (unsigned)utc_dt.second);
        (void)snprintf(local_buf, sizeof local_buf, "%04u-%02u-%02u %02u:%02u:%02u",
                       (unsigned)local_dt.year, (unsigned)local_dt.month, (unsigned)local_dt.day,
                       (unsigned)local_dt.hour, (unsigned)local_dt.minute, (unsigned)local_dt.second);
        (void)snprintf(hhmm_buf, sizeof hhmm_buf, "%02u:%02u",
                       (unsigned)local_dt.hour, (unsigned)local_dt.minute);
        (void)snprintf(date_buf, sizeof date_buf, "%04u-%02u-%02u",
                       (unsigned)local_dt.year, (unsigned)local_dt.month, (unsigned)local_dt.day);
        wday = (unsigned)local_dt.weekday;
    } else {
        utc_buf[0] = '\0';
        local_buf[0] = '\0';
        hhmm_buf[0] = '\0';
        date_buf[0] = '\0';
    }
    last_ntp = net_sntp_last_server_ip(&s_sntp);
    if (last_ntp != 0U) {
        format_ipv4(last_ntp, ntp_buf, sizeof ntp_buf);
    } else {
        ntp_buf[0] = '\0';
    }
    custom_ntp = effective_custom_ntp_ip(&alm);
    if (custom_ntp != 0U) {
        format_ipv4(custom_ntp, custom_buf, sizeof custom_buf);
    } else {
        custom_buf[0] = '\0';
    }

    out[0] = '\0';
    if (!json_append_fmt(out, cap, &pos,
                         "{\"valid\":%s,\"utc\":\"%s\",\"local\":\"%s\""
                         ",\"hhmm\":\"%s\",\"date\":\"%s\",\"wday\":%u"
                         ",\"tzMin\":%d,\"rtc\":\"%s\",\"src\":\"%s\""
                         ",\"sntp\":\"%s\",\"ntpIp\":\"%s\",\"customNtpIp\":\"%s\"}",
                         valid ? "true" : "false",
                         utc_buf, local_buf, hhmm_buf, date_buf, wday,
                         (int)alm.tz_offset_min,
                         rtc_clock_osc_name(rtc_diag.osc),
                         rtc_clock_source_name(rtc_diag.time_source),
                         net_sntp_state_name(net_sntp_state(&s_sntp)),
                         ntp_buf, custom_buf)) {
        return 0U;
    }
    return pos;
}

static int http_handle_time(void *ctx, const char *body, size_t body_len,
                            char *resp_json, size_t resp_cap)
{
    bool has_tz = false;
    bool has_epoch = false;
    bool has_ntp = false;
    bool has_sync = false;
    int32_t tz_val = 0;
    uint32_t epoch_val = 0U;
    uint32_t ntp_ip = 0U;
    bool sync_val = false;
    char ntp_str[32];

    (void)ctx;
    (void)body_len;
    if (resp_json == NULL || resp_cap == 0U) {
        return 500;
    }
    if (body == NULL) {
        return json_reply_err(400, "missing body", resp_json, resp_cap);
    }

    if (!json_parse_i32_field(body, "tzMin", &has_tz, &tz_val) && has_tz) {
        return json_reply_err(400, "bad tzMin", resp_json, resp_cap);
    }
    if (has_tz && (tz_val < RTC_CLOCK_TZ_MIN_OFFSET || tz_val > RTC_CLOCK_TZ_MAX_OFFSET)) {
        return json_reply_err(400, "bad tzMin", resp_json, resp_cap);
    }

    if (!json_parse_u32_field(body, "epoch", &has_epoch, &epoch_val) && has_epoch) {
        return json_reply_err(400, "bad epoch", resp_json, resp_cap);
    }
    if (has_epoch &&
        (epoch_val < NET_SERVICE_CAL_EPOCH_MIN || epoch_val > NET_SERVICE_CAL_EPOCH_MAX)) {
        return json_reply_err(400, "bad epoch", resp_json, resp_cap);
    }

    if (!json_parse_str_field(body, "ntpIp", &has_ntp, ntp_str, sizeof ntp_str) && has_ntp) {
        return json_reply_err(400, "bad ntpIp", resp_json, resp_cap);
    }
    if (has_ntp && ntp_str[0] != '\0' && !parse_ipv4_strict(ntp_str, &ntp_ip)) {
        return json_reply_err(400, "bad ntpIp", resp_json, resp_cap);
    }

    if (!json_parse_bool_field(body, "sync", &has_sync, &sync_val) && has_sync) {
        return json_reply_err(400, "bad sync", resp_json, resp_cap);
    }

    if (!has_tz && !has_epoch && !has_ntp && !has_sync) {
        return json_reply_err(400, "no fields", resp_json, resp_cap);
    }

    if (has_tz || has_ntp) {
        if (!player_ui_set_time_prefs(has_tz, (int16_t)tz_val, has_ntp, ntp_ip)) {
            return json_reply_err(409, "ui busy", resp_json, resp_cap);
        }
        if (has_ntp) {
            net_service_set_pending_ntp_ip(ntp_ip);
        }
    }

    if (has_epoch) {
        if (!rtc_clock_set_utc(epoch_val, RTC_TIME_SRC_MANUAL)) {
            return json_reply_err(500, "rtc unavailable", resp_json, resp_cap);
        }
        if (!(has_sync && sync_val)) {
            net_service_on_manual_time_set();
        }
    }

    if (has_sync && sync_val) {
        net_service_request_time_sync();
    } else if (has_tz) {
        push_ui_clock_summary_if_changed();
    }
    return json_reply_ok(resp_json, resp_cap);
}

static size_t http_build_alarm_json(void *ctx, char *out, size_t cap)
{
    PlayerUiAlarmSnapshot alm;
    size_t pos = 0U;

    (void)ctx;
    if (out == NULL || cap == 0U) {
        return 0U;
    }
    player_ui_get_alarm_snapshot(&alm);
    out[0] = '\0';
    if (!json_append_fmt(out, cap, &pos,
                         "{\"enabled\":%s,\"hour\":%u,\"minute\":%u"
                         ",\"repeat\":\"%s\",\"source\":\"%s\""
                         ",\"index\":%u,\"volume\":%u,\"state\":\"%s\"}",
                         alm.enabled ? "true" : "false",
                         (unsigned)alm.hour, (unsigned)alm.minute,
                         alarm_clock_repeat_name(alm.repeat),
                         alarm_source_token(alm.source),
                         (unsigned)alm.track_index,
                         (unsigned)alm.volume,
                         alarm_clock_state_name((AlarmState)alm.state))) {
        return 0U;
    }
    return pos;
}

static int http_handle_alarm(void *ctx, const char *body, size_t body_len,
                             char *resp_json, size_t resp_cap)
{
    bool has_action = false;
    char action_str[16];
    PlayerUiAlarmSnapshot snap;
    AlarmConfig cfg;
    bool has_enabled = false;
    bool has_hour = false;
    bool has_minute = false;
    bool has_repeat = false;
    bool has_source = false;
    bool has_index = false;
    bool has_volume = false;
    bool enabled_val = false;
    int32_t int_val = 0;
    char str_val[24];

    (void)ctx;
    (void)body_len;
    if (resp_json == NULL || resp_cap == 0U) {
        return 500;
    }
    if (body == NULL) {
        return json_reply_err(400, "missing body", resp_json, resp_cap);
    }

    if (!json_parse_str_field(body, "action", &has_action, action_str, sizeof action_str) &&
        has_action) {
        return json_reply_err(400, "bad action", resp_json, resp_cap);
    }
    if (has_action) {
        if (strcmp(action_str, "snooze") == 0) {
            return map_ui_action_result(
                player_ui_request_action(PLAYER_UI_ACTION_ALARM_SNOOZE, 0U),
                resp_json, resp_cap);
        }
        if (strcmp(action_str, "dismiss") == 0) {
            return map_ui_action_result(
                player_ui_request_action(PLAYER_UI_ACTION_ALARM_DISMISS, 0U),
                resp_json, resp_cap);
        }
        return json_reply_err(400, "bad action", resp_json, resp_cap);
    }

    player_ui_get_alarm_snapshot(&snap);
    cfg.enabled = snap.enabled;
    cfg.hour = snap.hour;
    cfg.minute = snap.minute;
    cfg.repeat = snap.repeat;
    cfg.source = snap.source;
    cfg.volume = snap.volume;
    cfg.track_index = snap.track_index;

    if (!json_parse_bool_field(body, "enabled", &has_enabled, &enabled_val) && has_enabled) {
        return json_reply_err(400, "bad enabled", resp_json, resp_cap);
    }
    if (has_enabled) {
        cfg.enabled = enabled_val;
    }

    if (!json_parse_i32_field(body, "hour", &has_hour, &int_val) && has_hour) {
        return json_reply_err(400, "bad hour", resp_json, resp_cap);
    }
    if (has_hour) {
        if (int_val < 0 || int_val > 23) {
            return json_reply_err(400, "bad hour", resp_json, resp_cap);
        }
        cfg.hour = (uint8_t)int_val;
    }

    if (!json_parse_i32_field(body, "minute", &has_minute, &int_val) && has_minute) {
        return json_reply_err(400, "bad minute", resp_json, resp_cap);
    }
    if (has_minute) {
        if (int_val < 0 || int_val > 59) {
            return json_reply_err(400, "bad minute", resp_json, resp_cap);
        }
        cfg.minute = (uint8_t)int_val;
    }

    if (!json_parse_str_field(body, "repeat", &has_repeat, str_val, sizeof str_val) && has_repeat) {
        return json_reply_err(400, "bad repeat", resp_json, resp_cap);
    }
    if (has_repeat) {
        if (strcmp(str_val, "once") == 0) {
            cfg.repeat = (uint8_t)ALARM_REPEAT_ONCE;
        } else if (strcmp(str_val, "daily") == 0) {
            cfg.repeat = (uint8_t)ALARM_REPEAT_DAILY;
        } else if (strcmp(str_val, "weekdays") == 0) {
            cfg.repeat = (uint8_t)ALARM_REPEAT_WEEKDAYS;
        } else {
            return json_reply_err(400, "bad repeat", resp_json, resp_cap);
        }
    }

    if (!json_parse_str_field(body, "source", &has_source, str_val, sizeof str_val) && has_source) {
        return json_reply_err(400, "bad source", resp_json, resp_cap);
    }
    if (has_source) {
        if (strcmp(str_val, "fav") == 0) {
            cfg.source = (uint8_t)ALARM_SOURCE_FAVORITES;
        } else if (strcmp(str_val, "last") == 0) {
            cfg.source = (uint8_t)ALARM_SOURCE_LAST_TRACK;
        } else if (strcmp(str_val, "index") == 0) {
            cfg.source = (uint8_t)ALARM_SOURCE_TRACK_INDEX;
        } else {
            return json_reply_err(400, "bad source", resp_json, resp_cap);
        }
    }

    if (!json_parse_i32_field(body, "index", &has_index, &int_val) && has_index) {
        return json_reply_err(400, "bad index", resp_json, resp_cap);
    }
    if (has_index) {
        if (int_val < 0 || int_val > (int32_t)UINT16_MAX) {
            return json_reply_err(400, "bad index", resp_json, resp_cap);
        }
        cfg.track_index = (uint16_t)int_val;
    }

    if (!json_parse_i32_field(body, "volume", &has_volume, &int_val) && has_volume) {
        return json_reply_err(400, "bad volume", resp_json, resp_cap);
    }
    if (has_volume) {
        if (int_val < (int32_t)ALARM_MIN_VOLUME || int_val > (int32_t)ALARM_MAX_VOLUME) {
            return json_reply_err(400, "bad volume", resp_json, resp_cap);
        }
        cfg.volume = (uint8_t)int_val;
    }

    if (!has_enabled && !has_hour && !has_minute && !has_repeat &&
        !has_source && !has_index && !has_volume) {
        return json_reply_err(400, "no fields", resp_json, resp_cap);
    }
    if (!alarm_clock_config_valid(&cfg)) {
        return json_reply_err(400, "invalid alarm", resp_json, resp_cap);
    }
    return map_ui_action_result(player_ui_set_alarm_config(&cfg), resp_json, resp_cap);
}

static size_t http_build_stream_json(void *ctx, char *out, size_t cap)
{
    PlayerUiNetAudioMode mode;
    uint32_t sample_rate = 0U;
    uint8_t fill_pct = 0U;
    uint32_t underruns = s_last_underruns;
    int32_t drift_samples = s_last_drift_samples;
    const char *title = "";
    const char *artist = "";
    const char *source = "";
    NetRadioState radio_state = NET_RADIO_IDLE;
    const char *radio_url = "";
    const char *radio_station = "";
    const char *radio_err = "";
    size_t pos = 0U;

    (void)ctx;
    if (out == NULL || cap == 0U) {
        return 0U;
    }
    mode = active_audio_mode();
    if (s_initialized) {
        if (s_radio_start_pending) {
            radio_state = NET_RADIO_CONNECTING;
            radio_url = s_radio_pending_url;
        } else if (s_radio_stop_requested) {
            radio_state = NET_RADIO_IDLE;
            radio_url = s_radio.url;
            radio_station = s_radio.station;
            radio_err = s_radio.last_error;
        } else {
            radio_state = s_radio.state;
            radio_url = s_radio.url;
            radio_station = s_radio.station;
            radio_err = s_radio.last_error;
        }
        if (s_audio_owner == NET_AUDIO_OWNER_UDP || s_audio_owner == NET_AUDIO_OWNER_WS) {
            NetPcmRingStats rstats;
            player_net_pcm_get_stats(&rstats);
            underruns = rstats.underruns;
            drift_samples = rstats.drift_samples;
            fill_pct = player_net_pcm_fill_pct();
        } else if (s_audio_owner == NET_AUDIO_OWNER_RADIO && s_owner_player_seen) {
            PlayerDiagnostics diag;
            player_get_diagnostics(&diag);
            underruns = diag.underruns;
            drift_samples = 0;
        }

        if (mode == PLAYER_UI_NET_AUDIO_UDP) {
            sample_rate = s_audio.active ? s_audio.sample_rate : 0U;
            title = s_audio.title;
            artist = s_audio.artist;
            source = s_audio.source;
        } else if (mode == PLAYER_UI_NET_AUDIO_WS) {
            sample_rate = s_ws_sample_rate;
            title = s_ws_title;
            artist = s_ws_artist;
            source = s_ws_source;
        } else if (mode == PLAYER_UI_NET_AUDIO_RADIO) {
            if (s_radio_start_pending) {
                sample_rate = 0U;
                title = "";
                artist = "";
                source = "HTTP Radio";
            } else {
                uint32_t radio_sr = radio_current_sample_rate();
                if (radio_sr == 0U) {
                    if (s_audio_owner == NET_AUDIO_OWNER_RADIO && s_owner_player_seen) {
                        PlayerDiagnostics diag;
                        player_get_diagnostics(&diag);
                        radio_sr = diag.sample_rate;
                    } else {
                        radio_sr = s_radio_sample_rate;
                    }
                }
                sample_rate = radio_sr;
                title = s_radio.title;
                artist = s_radio.station;
                source = "HTTP Radio";
            }
        }
    }

    out[0] = '\0';
    if (!json_append_fmt(out, cap, &pos,
                         "{\"mode\":\"%s\",\"enabled\":%s,\"rate\":%" PRIu32
                         ",\"fillPct\":%u,\"pkts\":%" PRIu32 ",\"lost\":%" PRIu32
                         ",\"underrun\":%" PRIu32 ",\"drift\":%" PRId32
                         ",\"title\":",
                         net_audio_mode_name(mode),
                         (!s_initialized || s_audio_enabled) ? "true" : "false",
                         sample_rate,
                         (unsigned)fill_pct,
                         s_initialized ? s_audio.packets_rx : 0U,
                         s_initialized ? s_audio.packets_lost : 0U,
                         underruns,
                         drift_samples) ||
        !json_append_escaped_field(out, cap, &pos, title, 288U) ||
        !json_append_str(out, cap, &pos, ",\"artist\":") ||
        !json_append_escaped_field(out, cap, &pos, artist, 192U) ||
        !json_append_str(out, cap, &pos, ",\"source\":") ||
        !json_append_escaped_field(out, cap, &pos, source, 96U) ||
        !json_append_fmt(out, cap, &pos,
                         ",\"radioState\":\"%s\",\"radioUrl\":",
                         net_radio_state_name(radio_state)) ||
        !json_append_escaped_field(out, cap, &pos, radio_url, 512U) ||
        !json_append_str(out, cap, &pos, ",\"radioStation\":") ||
        !json_append_escaped_field(out, cap, &pos, radio_station, 288U) ||
        !json_append_str(out, cap, &pos, ",\"radioErr\":") ||
        !json_append_escaped_field(out, cap, &pos, radio_err, 144U) ||
        !json_append_str(out, cap, &pos, "}")) {
        return 0U;
    }
    return pos;
}

static int http_handle_stream(void *ctx, const char *body, size_t body_len,
                              char *resp_json, size_t resp_cap)
{
    PlayerDiagnostics diag;
    PlayerUiAlarmSnapshot alm;
    bool has_action = false;
    bool has_enabled = false;
    bool has_url = false;
    bool enabled_val = false;
    char action_str[24];
    char url_str[NET_RADIO_URL_MAX];

    (void)ctx;
    (void)body_len;
    if (resp_json == NULL || resp_cap == 0U) {
        return 500;
    }
    player_get_diagnostics(&diag);
    player_ui_get_alarm_snapshot(&alm);
    if (http_ota_is_active()) {
        return json_reply_err(409, "ota active", resp_json, resp_cap);
    }
    if (diag.usb_msc.active) {
        return json_reply_err(409, "usb msc active", resp_json, resp_cap);
    }
    if (body == NULL) {
        return json_reply_err(400, "missing body", resp_json, resp_cap);
    }
    if (!json_parse_str_field(body, "action", &has_action, action_str, sizeof action_str) &&
        has_action) {
        return json_reply_err(400, "bad action", resp_json, resp_cap);
    }
    if (!json_parse_bool_field(body, "enabled", &has_enabled, &enabled_val) &&
        has_enabled) {
        return json_reply_err(400, "bad enabled", resp_json, resp_cap);
    }
    if (!json_parse_str_field(body, "url", &has_url, url_str, sizeof url_str) &&
        has_url) {
        return json_reply_err(400, "bad url", resp_json, resp_cap);
    }

    if (has_action) {
        if (strcmp(action_str, "stop") == 0) {
            net_service_stop_audio();
            return json_reply_ok(resp_json, resp_cap);
        }
        if (strcmp(action_str, "udp_enable") == 0) {
            if (!has_enabled) {
                return json_reply_err(400, "missing enabled", resp_json, resp_cap);
            }
            net_service_set_audio_enabled(enabled_val);
            return json_reply_ok(resp_json, resp_cap);
        }
        if (strcmp(action_str, "radio_play") == 0) {
            char err_buf[NET_RADIO_ERR_MAX];
            if (alm.state == (uint8_t)ALARM_STATE_RINGING) {
                return json_reply_err(409, "alarm ringing", resp_json, resp_cap);
            }
            if (sd_upload_busy()) {
                return json_reply_err(409, "sd upload active", resp_json, resp_cap);
            }
            if (!has_url || url_str[0] == '\0') {
                return json_reply_err(400, "missing url", resp_json, resp_cap);
            }
            err_buf[0] = '\0';
            if (!net_service_radio_play(url_str, err_buf, sizeof err_buf)) {
                return json_reply_err(400, err_buf[0] != '\0' ? err_buf : "invalid url",
                                      resp_json, resp_cap);
            }
            return json_reply_ok(resp_json, resp_cap);
        }
        return json_reply_err(400, "bad action", resp_json, resp_cap);
    }

    if (has_enabled) {
        net_service_set_audio_enabled(enabled_val);
        return json_reply_ok(resp_json, resp_cap);
    }
    return json_reply_err(400, "no fields", resp_json, resp_cap);
}

static int http_ota_begin(void *ctx, uint32_t content_length,
                          char *err_msg, size_t err_cap)
{
    int status;

    (void)ctx;
    if (sd_upload_busy()) {
        copy_str(err_msg, err_cap, "sd upload active");
        return 409;
    }
    status = net_ota_begin(&s_ota, content_length, err_msg, err_cap);
    if (status >= 200 && status < 300) {
        stop_all_net_audio(true);
        net_console_set_ota_active(&s_console, true, net_service_now_ms());
    }
    return status;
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
    } else {
        net_console_resume(&s_console);
    }
    return status;
}

static void http_ota_abort(void *ctx)
{
    (void)ctx;
    net_ota_abort(&s_ota);
    net_console_resume(&s_console);
}

static bool http_ota_busy_window_zero(void *ctx)
{
    (void)ctx;
    return net_ota_is_busy_qspi(&s_ota);
}

/* ---- SD card upload, delete & cached space ---- */
static bool refresh_sd_space_locked(void)
{
    uint64_t free_b = 0U;
    uint64_t total_b = 0U;

    if (!track_sd_get_space(&free_b, &total_b)) {
        s_sd_space_valid = false;
        return false;
    }
    s_sd_free_bytes = free_b;
    s_sd_total_bytes = total_b;
    s_sd_space_valid = true;
    return true;
}

static bool sd_space_get_cached_or_lazy(void)
{
    PlayerUiAlarmSnapshot alm;

    if (s_sd_space_valid) {
        return true;
    }
    if (!s_initialized || s_upload_lock_held || http_ota_is_active()) {
        return false;
    }
    player_ui_get_alarm_snapshot(&alm);
    if (alm.state == (uint8_t)ALARM_STATE_RINGING ||
        active_audio_mode() != PLAYER_UI_NET_AUDIO_IDLE) {
        return false;
    }
    if (!player_sd_rw_try_begin()) {
        return false;
    }
    (void)refresh_sd_space_locked();
    player_sd_rw_end();
    return s_sd_space_valid;
}

static bool upload_io_get_space(void *ctx, uint64_t *free_bytes, uint64_t *total_bytes)
{
    (void)ctx;
    if (!s_sd_space_valid && !refresh_sd_space_locked()) {
        return false;
    }
    if (free_bytes != NULL) {
        *free_bytes = s_sd_free_bytes;
    }
    if (total_bytes != NULL) {
        *total_bytes = s_sd_total_bytes;
    }
    return true;
}

static int upload_io_begin(void *ctx, const char *fat_path, const char *part_path,
                           uint32_t expected_size, char *err_msg, size_t err_cap)
{
    size_t flen;
    size_t i;
    TrackReadResult tr;

    (void)ctx;
    (void)expected_size;
    if (fat_path == NULL || part_path == NULL) {
        copy_str(err_msg, err_cap, "invalid path");
        return 400;
    }
    flen = strlen(fat_path);
    if (flen >= sizeof s_path_scratch) {
        copy_str(err_msg, err_cap, "path too long");
        return 400;
    }
    if (flen > 3U && fat_path[0] == '0' && fat_path[1] == ':' && fat_path[2] == '/') {
        for (i = 3U; i < flen; ++i) {
            if (fat_path[i] == '/') {
                memcpy(s_path_scratch, fat_path, i);
                s_path_scratch[i] = '\0';
                tr = track_sd_mkdir(s_path_scratch);
                if (tr != TRACK_OK) {
                    copy_str(err_msg, err_cap,
                             (tr == TRACK_NO_MEDIA) ? "sd unavailable" : "mkdir failed");
                    return 500;
                }
            }
        }
    }

    tr = track_sd_open_write(part_path);
    if (tr != TRACK_OK) {
        copy_str(err_msg, err_cap,
                 (tr == TRACK_NO_MEDIA) ? "sd unavailable" : "sd open failed");
        return 500;
    }
    s_upload_file_open = true;
    return 200;
}

static int upload_io_write(void *ctx, const uint8_t *data, size_t len,
                           char *err_msg, size_t err_cap)
{
    size_t off = 0U;

    (void)ctx;
    while (off < len) {
        size_t written = 0U;
        TrackReadResult tr = track_sd_write(data + off, len - off, &written);
        if (tr == TRACK_NO_SPACE) {
            copy_str(err_msg, err_cap, "disk full");
            return 507;
        }
        if (tr != TRACK_OK) {
            copy_str(err_msg, err_cap,
                     (tr == TRACK_NO_MEDIA) ? "sd unavailable" : "sd write failed");
            return 500;
        }
        if (written == 0U) {
            copy_str(err_msg, err_cap, "disk full");
            return 507;
        }
        if (written > len - off) {
            copy_str(err_msg, err_cap, "sd write failed");
            return 500;
        }
        off += written;
    }
    return 200;
}

static int upload_io_commit(void *ctx, const char *part_path, const char *fat_path,
                            char *err_msg, size_t err_cap)
{
    TrackReadResult tr;

    (void)ctx;
    tr = track_sd_close_write(true);
    s_upload_file_open = false;
    if (tr != TRACK_OK) {
        (void)track_sd_unlink(part_path);
        copy_str(err_msg, err_cap, "sd sync failed");
        return 500;
    }
    tr = track_sd_rename(part_path, fat_path);
    if (tr != TRACK_OK) {
        (void)track_sd_unlink(part_path);
        copy_str(err_msg, err_cap, "sd rename failed");
        return 500;
    }
    return 200;
}

static void upload_io_abort(void *ctx, const char *part_path)
{
    (void)ctx;
    if (s_upload_file_open) {
        (void)track_sd_close_write(false);
        s_upload_file_open = false;
    }
    if (part_path != NULL && part_path[0] != '\0') {
        (void)track_sd_unlink(part_path);
    }
}

static const NetUploadIo k_upload_io = {
    upload_io_begin,
    upload_io_write,
    upload_io_commit,
    upload_io_abort,
    upload_io_get_space
};

static void release_upload_lock(void)
{
    if (s_upload_lock_held) {
        s_upload_lock_held = false;
        player_sd_rw_end();
    }
}

static size_t http_build_sd_json(void *ctx, char *out, size_t cap)
{
    bool mounted;
    uint32_t free_mb = 0U;
    uint32_t total_mb = 0U;
    const char *disp;
    size_t pos = 0U;

    (void)ctx;
    if (out == NULL || cap == 0U) {
        return 0U;
    }
    mounted = sd_space_get_cached_or_lazy();
    if (mounted) {
        free_mb = (uint32_t)(s_sd_free_bytes / (1024ULL * 1024ULL));
        total_mb = (uint32_t)(s_sd_total_bytes / (1024ULL * 1024ULL));
    }
    disp = s_upload.fat_path;
    if (disp[0] == '0' && disp[1] == ':' && disp[2] == '/') {
        disp += 2U;
    }
    out[0] = '\0';
    if (!json_append_fmt(out, cap, &pos,
                         "{\"mounted\":%s,\"freeMb\":%" PRIu32 ",\"totalMb\":%" PRIu32
                         ",\"state\":\"%s\",\"received\":%" PRIu32 ",\"total\":%" PRIu32
                         ",\"path\":",
                         mounted ? "true" : "false",
                         free_mb, total_mb,
                         net_upload_state_name(s_upload.state),
                         s_upload.received, s_upload.total) ||
        !json_append_escaped_field(out, cap, &pos, disp, NET_UPLOAD_PATH_MAX * 2U) ||
        !json_append_str(out, cap, &pos, ",\"err\":") ||
        !json_append_escaped_field(out, cap, &pos, s_upload.err, NET_UPLOAD_ERR_MAX * 2U) ||
        !json_append_str(out, cap, &pos, "}")) {
        return 0U;
    }
    return pos;
}

static int http_handle_sd_delete(void *ctx, const char *body, size_t body_len,
                                 char *resp_json, size_t resp_cap)
{
    PlayerDiagnostics diag;
    PlayerUiAlarmSnapshot alm;
    int32_t idx = -1;
    bool has_idx = false;
    TrackReadResult tr;
    size_t pos = 0U;

    (void)ctx;
    (void)body_len;
    if (resp_json == NULL || resp_cap == 0U) {
        return 500;
    }
    player_get_diagnostics(&diag);
    player_ui_get_alarm_snapshot(&alm);
    if (http_ota_is_active()) {
        return json_reply_err(409, "ota busy", resp_json, resp_cap);
    }
    if (diag.usb_msc.active) {
        return json_reply_err(409, "usb msc active", resp_json, resp_cap);
    }
    if (alm.state == (uint8_t)ALARM_STATE_RINGING) {
        return json_reply_err(409, "alarm ringing", resp_json, resp_cap);
    }
    if (s_upload_lock_held || net_upload_state(&s_upload) == NET_UPLOAD_RECEIVING) {
        return json_reply_err(409, "busy", resp_json, resp_cap);
    }
    if (body == NULL || !json_parse_i32_field(body, "index", &has_idx, &idx) ||
        !has_idx || idx < 0) {
        return json_reply_err(400, "bad index", resp_json, resp_cap);
    }
    if (!player_library_path((uint32_t)idx, s_path_scratch, sizeof s_path_scratch)) {
        return json_reply_err(404, "track not found", resp_json, resp_cap);
    }

    stop_all_net_audio(false);
    if (!player_sd_rw_begin(5000U)) {
        return json_reply_err(409, "sd busy", resp_json, resp_cap);
    }
    tr = track_sd_unlink(s_path_scratch);
    if (tr == TRACK_OK) {
        s_sd_space_valid = false;
    }
    player_sd_rw_end();

    if (tr == TRACK_NOT_FOUND) {
        return json_reply_err(404, "track not found", resp_json, resp_cap);
    }
    if (tr != TRACK_OK) {
        return json_reply_err(500, "delete failed", resp_json, resp_cap);
    }
    (void)player_scan_library();

    resp_json[0] = '\0';
    if (json_append_fmt(resp_json, resp_cap, &pos,
                        "{\"ok\":true,\"deleted\":true,\"index\":%" PRId32 "}", idx)) {
        return 200;
    }
    return json_reply_ok(resp_json, resp_cap);
}

static int http_upload_begin(void *ctx, const char *raw_query, size_t raw_query_len,
                             uint32_t content_length, char *err_msg, size_t err_cap)
{
    PlayerDiagnostics diag;
    PlayerUiAlarmSnapshot alm;
    bool rescan = false;
    int status;

    (void)ctx;
    player_get_diagnostics(&diag);
    player_ui_get_alarm_snapshot(&alm);
    if (http_ota_is_active()) {
        copy_str(err_msg, err_cap, "ota busy");
        return 409;
    }
    if (diag.usb_msc.active) {
        copy_str(err_msg, err_cap, "usb msc active");
        return 409;
    }
    if (alm.state == (uint8_t)ALARM_STATE_RINGING) {
        copy_str(err_msg, err_cap, "alarm ringing");
        return 409;
    }
    if (s_upload_lock_held || net_upload_state(&s_upload) == NET_UPLOAD_RECEIVING) {
        copy_str(err_msg, err_cap, "busy");
        return 409;
    }

    /* Validate query, path, extension, and size BEFORE stopping active playback. */
    if (!net_upload_validate_path(raw_query, raw_query_len,
                                  NULL, 0U, NULL, 0U, NULL, 0U,
                                  &rescan, err_msg, err_cap)) {
        return 400;
    }
    if (content_length == 0U) {
        copy_str(err_msg, err_cap, "empty file");
        return 400;
    }
    if (content_length > NET_UPLOAD_MAX_BYTES) {
        copy_str(err_msg, err_cap, "file too large");
        return 413;
    }
    if (s_sd_space_valid &&
        s_sd_free_bytes < (uint64_t)content_length + (uint64_t)NET_UPLOAD_SPACE_MARGIN) {
        copy_str(err_msg, err_cap, "insufficient space");
        return 507;
    }

    stop_all_net_audio(false);
    if (!player_sd_rw_begin(5000U)) {
        copy_str(err_msg, err_cap, "sd busy");
        return 409;
    }
    s_upload_lock_held = true;
    status = net_upload_begin(&s_upload, raw_query, raw_query_len,
                              content_length, err_msg, err_cap);
    if (status != 200) {
        s_upload_rescan = false;
        release_upload_lock();
        return status;
    }
    s_upload_rescan = rescan;
    return 200;
}

static int http_upload_write(void *ctx, const uint8_t *data, size_t len,
                             char *err_msg, size_t err_cap)
{
    (void)ctx;
    return net_upload_write(&s_upload, data, len, err_msg, err_cap);
}

static int http_upload_finish(void *ctx, char *resp_json, size_t resp_cap)
{
    char err[NET_UPLOAD_ERR_MAX];
    uint32_t bytes;
    bool do_rescan = s_upload_rescan;
    const char *disp;
    size_t pos = 0U;
    int status;

    (void)ctx;
    s_upload_rescan = false;
    bytes = s_upload.total;
    err[0] = '\0';
    status = net_upload_finish(&s_upload, err, sizeof err);
    release_upload_lock();
    if (status != 200) {
        return json_reply_err(status, err[0] != '\0' ? err : "upload failed",
                              resp_json, resp_cap);
    }
    s_sd_space_valid = false;
    if (do_rescan) {
        (void)player_scan_library();
    }
    disp = s_upload.fat_path;
    if (disp[0] == '0' && disp[1] == ':' && disp[2] == '/') {
        disp += 2U;
    }
    if (resp_json != NULL && resp_cap > 0U) {
        resp_json[0] = '\0';
        if (json_append_str(resp_json, resp_cap, &pos, "{\"ok\":true,\"path\":") &&
            json_append_escaped_field(resp_json, resp_cap, &pos, disp,
                                      NET_UPLOAD_PATH_MAX * 2U) &&
            json_append_fmt(resp_json, resp_cap, &pos,
                            ",\"bytes\":%" PRIu32 "}", bytes)) {
            return 200;
        }
    }
    return json_reply_ok(resp_json, resp_cap);
}

static void http_upload_abort(void *ctx)
{
    (void)ctx;
    s_upload_rescan = false;
    net_upload_abort(&s_upload);
    release_upload_lock();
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
    http_ota_busy_window_zero,
    http_build_console_json,
    http_handle_console,
    http_build_time_json,
    http_handle_time,
    http_build_alarm_json,
    http_handle_alarm,
    http_build_stream_json,
    http_handle_stream,
    ws_audio_accept,
    ws_audio_text,
    ws_audio_pcm,
    ws_audio_rx_window,
    ws_audio_close,
    http_build_sd_json,
    http_handle_sd_delete,
    http_upload_begin,
    http_upload_write,
    http_upload_finish,
    http_upload_abort
};

/* ---- Public service API ---- */
bool net_service_init(void)
{
    uint8_t mac[6] = { 0U, 0U, 0U, 0U, 0U, 0U };
    uint32_t dhcp_seed;
    RtcClockDiagnostics rtc_diag;

    s_initialized = false;
    s_eth_ready = false;
    s_link_polled_once = false;
    s_cached_link_up = false;
    s_cached_speed_mbps = 0U;
    s_last_link_poll_ms = 0U;
    s_last_now_ms = 0U;
    s_ui_summary_pushed = false;
    memset(&s_last_ui_summary, 0, sizeof s_last_ui_summary);
    s_clock_summary_pushed = false;
    memset(&s_last_clock_summary, 0, sizeof s_last_clock_summary);
    s_pending_ntp_valid = false;
    s_pending_ntp_ip = 0U;
    s_pending_ntp_set_ms = 0U;
    s_audio_owner = NET_AUDIO_OWNER_NONE;
    s_owner_start_gen = 0U;
    s_owner_player_seen = false;
    s_audio_enabled = true;
    s_ws_active = false;
    s_ws_started = false;
    s_ws_window_paused = false;
    s_ws_wake_pending = false;
    s_ws_wake_ms = 0U;
    s_ws_close_requested = false;
    s_ws_sample_rate = 0U;
    s_ws_pending_rate = 0U;
    s_ws_start_gen = 0U;
    s_ws_title[0] = '\0';
    s_ws_artist[0] = '\0';
    s_ws_source[0] = '\0';
    s_radio_sample_rate = 0U;
    s_radio_start_gen = 0U;
    s_radio_stop_requested = false;
    s_radio_start_pending = false;
    s_radio_pending_url[0] = '\0';
    s_last_underruns = 0U;
    s_last_drift_samples = 0;
    s_net_audio_summary_pushed = false;
    memset(&s_last_net_audio_summary, 0, sizeof s_last_net_audio_summary);
    s_sd_space_valid = false;
    s_sd_free_bytes = 0U;
    s_sd_total_bytes = 0U;
    s_upload_lock_held = false;
    s_upload_rescan = false;
    s_upload_file_open = false;
    s_last_usb_msc_active = false;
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
    net_sntp_init(&s_sntp, &s_core, dhcp_seed ^ 0xA55A3C3CU, on_sntp_sync, NULL);
    rtc_clock_get_diagnostics(&rtc_diag);
    if (rtc_diag.valid && rtc_diag.time_source == RTC_TIME_SRC_MANUAL) {
        net_sntp_set_manual_hold(&s_sntp, true);
    }
    net_tcp_init(&s_tcp, &s_core, NET_SERVICE_HTTP_PORT, net_http_tcp_callbacks(), &s_http);
    net_console_init(&s_console, &s_tcp, &k_console_ops, NULL);
    (void)net_tcp_add_listener(&s_tcp, NET_CONSOLE_PORT, 1U, 0U, true,
                               net_console_tcp_callbacks(), &s_console);
    net_http_init(&s_http, &s_tcp, &k_http_ops, NULL);
    net_http_set_webui_asset(&s_http, net_webui_html_gz, NET_WEBUI_HTML_GZ_LEN);
    net_audio_init(&s_audio, &s_core, &k_audio_ops, NULL);
    net_radio_init(&s_radio, &s_core, &s_tcp, dhcp_seed ^ 0x3C6EF372U, &k_radio_ops, NULL);
    net_ota_init(&s_ota, &k_ota_io, NULL);
    net_upload_init(&s_upload, &k_upload_io, NULL);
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
    bool bound;

    if (!s_initialized) {
        return;
    }
    s_last_now_ms = now_ms;
    if (!s_eth_ready) {
        net_ota_tick(&s_ota, now_ms);
        enforce_arbitration();
        push_ui_clock_summary_if_changed();
        push_ui_net_audio_summary_if_changed();
        return;
    }

    flush_deferred_net_audio(now_ms);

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
                stop_all_net_audio(true);
                update_sntp_servers(false);
                net_radio_set_dns(&s_radio, 0U);
                net_sntp_on_network(&s_sntp, false, false, now_ms);
            }
        }
    }

    enforce_arbitration();
    flush_deferred_net_audio(now_ms);

    for (i = 0U; i < NET_SERVICE_MAX_RX_PER_POLL; ++i) {
        size_t n = eth_net_rx_frame(s_rx_frame_buf, sizeof s_rx_frame_buf);
        if (n == 0U) {
            break;
        }
        net_core_rx_frame(&s_core, s_rx_frame_buf, n, s_last_now_ms);
        flush_deferred_net_audio(s_last_now_ms);
    }

    net_core_tick(&s_core, s_last_now_ms);
    net_dhcp_tick(&s_dhcp, s_last_now_ms);
    net_mdns_tick(&s_mdns, s_last_now_ms);
    bound = (net_dhcp_state(&s_dhcp) == NET_DHCP_BOUND);
    update_sntp_servers(bound);
    net_radio_set_dns(&s_radio, bound ? net_dhcp_dns_ip(&s_dhcp) : 0U);
    net_sntp_on_network(&s_sntp, bound, s_cached_link_up, s_last_now_ms);
    net_sntp_tick(&s_sntp, s_last_now_ms);
    net_tcp_tick(&s_tcp, s_last_now_ms);
    net_http_poll(&s_http, s_last_now_ms);
    net_console_poll(&s_console, s_last_now_ms);
    net_audio_tick(&s_audio, s_last_now_ms);
    net_radio_poll(&s_radio, s_last_now_ms);
    net_ota_tick(&s_ota, s_last_now_ms);

    flush_deferred_net_audio(s_last_now_ms);
    enforce_arbitration();
    flush_deferred_net_audio(s_last_now_ms);

    if (s_ws_active && s_ws_started && !s_ws_close_requested) {
        uint32_t free_bytes = player_net_pcm_free_frames() * 4U;
        if (s_ws_window_paused) {
            if (free_bytes >= NET_SERVICE_WS_WAKE_BYTES) {
                s_ws_window_paused = false;
                s_ws_wake_pending = true;
                s_ws_wake_ms = s_last_now_ms;
                net_http_ws_audio_wake_window(&s_http, s_last_now_ms);
            }
        } else if (s_ws_wake_pending &&
                   (uint32_t)(s_last_now_ms - s_ws_wake_ms) >=
                       NET_SERVICE_WS_WAKE_RETRY_MS &&
                   free_bytes >= NET_SERVICE_WS_WAKE_BYTES) {
            s_ws_wake_ms = s_last_now_ms;
            net_http_ws_audio_wake_window(&s_http, s_last_now_ms);
        }
    }

    push_ui_summary_if_changed();
    push_ui_clock_summary_if_changed();
    push_ui_net_audio_summary_if_changed();
}

bool net_service_active_fast_poll(void)
{
    if (!s_initialized) {
        return false;
    }
    return (s_eth_ready && (s_cached_link_up ||
                            net_audio_is_active(&s_audio) ||
                            s_ws_active ||
                            s_ws_close_requested ||
                            radio_is_active())) ||
           s_ota.reboot_pending;
}

void net_service_get_audio_status(NetServiceAudioStatus *out)
{
    PlayerUiNetAudioMode mode;

    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof *out);
    if (!s_initialized) {
        out->enabled = true;
        return;
    }
    mode = active_audio_mode();

    out->mode = (uint8_t)mode;
    out->enabled = s_audio_enabled;
    out->packets_rx = s_audio.packets_rx;
    out->packets_lost = s_audio.packets_lost;
    if (s_radio_start_pending) {
        out->radio_state = (uint8_t)NET_RADIO_CONNECTING;
        copy_str(out->radio_url, sizeof out->radio_url, s_radio_pending_url);
        out->radio_station[0] = '\0';
        out->radio_err[0] = '\0';
    } else if (s_radio_stop_requested) {
        out->radio_state = (uint8_t)NET_RADIO_IDLE;
        copy_str(out->radio_url, sizeof out->radio_url, s_radio.url);
        copy_str(out->radio_station, sizeof out->radio_station, s_radio.station);
        copy_str(out->radio_err, sizeof out->radio_err, s_radio.last_error);
    } else {
        out->radio_state = (uint8_t)s_radio.state;
        copy_str(out->radio_url, sizeof out->radio_url, s_radio.url);
        copy_str(out->radio_station, sizeof out->radio_station, s_radio.station);
        copy_str(out->radio_err, sizeof out->radio_err, s_radio.last_error);
    }

    if (s_audio_owner == NET_AUDIO_OWNER_UDP || s_audio_owner == NET_AUDIO_OWNER_WS) {
        NetPcmRingStats rstats;
        player_net_pcm_get_stats(&rstats);
        out->underruns = rstats.underruns;
        out->drift_samples = rstats.drift_samples;
        out->fill_pct = player_net_pcm_fill_pct();
    } else if (s_audio_owner == NET_AUDIO_OWNER_RADIO && s_owner_player_seen) {
        PlayerDiagnostics diag;
        player_get_diagnostics(&diag);
        out->underruns = diag.underruns;
        out->drift_samples = 0;
        out->fill_pct = 0U;
    } else {
        out->underruns = s_last_underruns;
        out->drift_samples = s_last_drift_samples;
        out->fill_pct = 0U;
    }

    if (mode == PLAYER_UI_NET_AUDIO_UDP) {
        out->sample_rate = s_audio.active ? s_audio.sample_rate : 0U;
        copy_str(out->title, sizeof out->title, s_audio.title);
        copy_str(out->artist, sizeof out->artist, s_audio.artist);
        copy_str(out->source, sizeof out->source, s_audio.source);
    } else if (mode == PLAYER_UI_NET_AUDIO_WS) {
        out->sample_rate = s_ws_sample_rate;
        copy_str(out->title, sizeof out->title, s_ws_title);
        copy_str(out->artist, sizeof out->artist, s_ws_artist);
        copy_str(out->source, sizeof out->source, s_ws_source);
    } else if (mode == PLAYER_UI_NET_AUDIO_RADIO) {
        if (s_radio_start_pending) {
            out->sample_rate = 0U;
            out->title[0] = '\0';
            out->artist[0] = '\0';
            copy_str(out->source, sizeof out->source, "HTTP Radio");
        } else {
            uint32_t radio_sr = radio_current_sample_rate();
            if (radio_sr == 0U) {
                if (s_audio_owner == NET_AUDIO_OWNER_RADIO && s_owner_player_seen) {
                    PlayerDiagnostics diag;
                    player_get_diagnostics(&diag);
                    radio_sr = diag.sample_rate;
                } else {
                    radio_sr = s_radio_sample_rate;
                }
            }
            out->sample_rate = radio_sr;
            copy_str(out->title, sizeof out->title, s_radio.title);
            copy_str(out->artist, sizeof out->artist, s_radio.station);
            copy_str(out->source, sizeof out->source, "HTTP Radio");
        }
    }
}

void net_service_get_sd_status(NetServiceSdStatus *out)
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof *out);
    if (!s_initialized) {
        out->state = "IDLE";
        return;
    }
    out->mounted = sd_space_get_cached_or_lazy();
    if (out->mounted) {
        out->free_mb = (uint32_t)(s_sd_free_bytes / (1024ULL * 1024ULL));
        out->total_mb = (uint32_t)(s_sd_total_bytes / (1024ULL * 1024ULL));
    }
    out->state = net_upload_state_name(s_upload.state);
    out->received = s_upload.received;
    out->total = s_upload.total;
}

void net_service_set_audio_enabled(bool enabled)
{
    if (!s_initialized) {
        return;
    }
    s_audio_enabled = enabled;
    net_audio_set_enabled(&s_audio, enabled);
    push_ui_net_audio_summary_if_changed();
}

void net_service_stop_audio(void)
{
    if (!s_initialized) {
        return;
    }
    stop_all_net_audio(true);
}

bool net_service_radio_play(const char *url, char *err_out, size_t err_cap)
{
    PlayerDiagnostics diag;
    PlayerUiAlarmSnapshot alm;

    if (err_out != NULL && err_cap > 0U) {
        err_out[0] = '\0';
    }
    if (!s_initialized || !s_eth_ready) {
        copy_str(err_out, err_cap, "network unavailable");
        return false;
    }
    player_get_diagnostics(&diag);
    player_ui_get_alarm_snapshot(&alm);
    if (http_ota_is_active()) {
        copy_str(err_out, err_cap, "ota active");
        return false;
    }
    if (sd_upload_busy()) {
        copy_str(err_out, err_cap, "sd upload active");
        return false;
    }
    if (diag.usb_msc.active) {
        copy_str(err_out, err_cap, "usb msc active");
        return false;
    }
    if (alm.state == (uint8_t)ALARM_STATE_RINGING) {
        copy_str(err_out, err_cap, "alarm ringing");
        return false;
    }

    if (!net_radio_validate_url(url, err_out, err_cap)) {
        return false;
    }
    if (!s_cached_link_up) {
        copy_str(err_out, err_cap, "link down");
        return false;
    }

    /* Defer net_radio_start() to net_service_poll() so HTTP/console routes
     * never invoke net_tcp_abort() synchronously inside execute_json_route(). */
    s_radio_stop_requested = false;
    copy_str(s_radio_pending_url, sizeof s_radio_pending_url, url);
    s_radio_start_pending = true;

    /* Valid radio start succeeded: suppress/stop UDP and defer-close any active WS. */
    s_radio_start_gen = diag.generation;
    clear_owner_if(NET_AUDIO_OWNER_UDP, true);
    clear_owner_if(NET_AUDIO_OWNER_WS, true);
    net_audio_set_suppressed(&s_audio, true);
    if (s_ws_active) {
        s_ws_started = false;
        s_ws_window_paused = false;
        s_ws_wake_pending = false;
        s_ws_close_requested = true;
    }
    push_ui_net_audio_summary_if_changed();
    return true;
}

void net_service_set_pending_ntp_ip(uint32_t ntp_server_ip)
{
    if (!s_initialized) {
        return;
    }
    s_pending_ntp_valid = true;
    s_pending_ntp_ip = ntp_server_ip;
    s_pending_ntp_set_ms = s_last_now_ms;
}

void net_service_request_time_sync(void)
{
    bool bound;

    if (!s_initialized) {
        return;
    }
    bound = (net_dhcp_state(&s_dhcp) == NET_DHCP_BOUND);
    update_sntp_servers(bound);
    net_sntp_set_manual_hold(&s_sntp, true);
    net_sntp_on_network(&s_sntp, bound, s_eth_ready && s_cached_link_up, s_last_now_ms);
    net_sntp_request_sync(&s_sntp, s_last_now_ms);
    push_ui_clock_summary_if_changed();
}

void net_service_on_manual_time_set(void)
{
    if (!s_initialized) {
        return;
    }
    net_sntp_set_manual_hold(&s_sntp, true);
    push_ui_clock_summary_if_changed();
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
        out->sntp_state = "IDLE";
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
    out->console_clients = net_console_client_count(&s_console);
    out->sntp_state = net_sntp_state_name(net_sntp_state(&s_sntp));
    out->ntp_server_ip = net_sntp_last_server_ip(&s_sntp);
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
