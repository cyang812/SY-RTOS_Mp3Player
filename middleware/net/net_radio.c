#include "net_radio.h"

#include <stdio.h>
#include <string.h>

#include "net_dns.h"

#define RADIO_DNS_FALLBACK_ALI 0xDF050505U /* 223.5.5.5 */
#define RADIO_DNS_FALLBACK_CF  0x01010101U /* 1.1.1.1 */

#define RADIO_HDR_STATUS       0U
#define RADIO_HDR_FIELD        1U

#define RADIO_CHUNK_NONE       0U
#define RADIO_CHUNK_SIZE       1U
#define RADIO_CHUNK_DATA       2U
#define RADIO_CHUNK_DATA_CR    3U
#define RADIO_CHUNK_DATA_LF    4U
#define RADIO_CHUNK_TRAILER    5U

#define RADIO_META_AUDIO       0U
#define RADIO_META_LEN         1U
#define RADIO_META_DATA        2U

#define RADIO_WAV_NONE         0U
#define RADIO_WAV_RIFF_HDR     1U
#define RADIO_WAV_CHUNK_HDR    2U
#define RADIO_WAV_FMT          3U
#define RADIO_WAV_SKIP         4U
#define RADIO_WAV_DATA         5U

#define RADIO_WAV_MAX_HDR      4096U
#define RADIO_MAX_CHUNK_SIZE   0x0FFFFFFFU

typedef struct {
    uint16_t host_off;
    uint16_t host_len;
    uint16_t path_off;
    uint16_t port;
} ParsedUrl;

static uint16_t le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static char ascii_lower(char c)
{
    if (c >= 'A' && c <= 'Z') {
        return (char)(c + ('a' - 'A'));
    }
    return c;
}

static bool ascii_ieq_n(const char *a, const char *b, size_t n)
{
    size_t i;

    for (i = 0U; i < n; i++) {
        if (ascii_lower(a[i]) != ascii_lower(b[i])) {
            return false;
        }
    }
    return true;
}

static bool ascii_ieq(const char *a, const char *b)
{
    size_t i = 0U;

    while (a[i] != '\0' && b[i] != '\0') {
        if (ascii_lower(a[i]) != ascii_lower(b[i])) {
            return false;
        }
        i++;
    }
    return a[i] == '\0' && b[i] == '\0';
}

static bool ascii_istarts_with(const char *s, const char *prefix)
{
    size_t n = strlen(prefix);
    size_t sl = strlen(s);

    if (sl < n) {
        return false;
    }
    return ascii_ieq_n(s, prefix, n);
}

static bool ascii_icontains_token(const char *s, const char *tok)
{
    size_t tok_len = strlen(tok);
    size_t i = 0U;

    if (tok_len == 0U) {
        return false;
    }
    while (s[i] != '\0') {
        while (s[i] == ' ' || s[i] == '\t' || s[i] == ',') {
            i++;
        }
        if (s[i] == '\0') {
            break;
        }
        {
            size_t start = i;
            size_t len;
            while (s[i] != '\0' && s[i] != ',' && s[i] != ';') {
                i++;
            }
            len = i - start;
            while (len > 0U && (s[start + len - 1U] == ' ' ||
                                s[start + len - 1U] == '\t')) {
                len--;
            }
            if (len == tok_len && ascii_ieq_n(s + start, tok, tok_len)) {
                return true;
            }
            if (s[i] == ';') {
                while (s[i] != '\0' && s[i] != ',') {
                    i++;
                }
            }
        }
    }
    return false;
}

static void copy_str(char *dst, size_t cap, const char *src)
{
    size_t n;

    if (dst == NULL || cap == 0U) {
        return;
    }
    if (src == NULL) {
        dst[0] = '\0';
        return;
    }
    n = strlen(src);
    if (n >= cap) {
        n = cap - 1U;
    }
    if (n > 0U) {
        memcpy(dst, src, n);
    }
    dst[n] = '\0';
}

static size_t sanitize_utf8(char *dst, size_t dst_cap,
                            const char *src, size_t src_len)
{
    size_t i = 0U;
    size_t out = 0U;

    if (dst == NULL || dst_cap == 0U) {
        return 0U;
    }
    if (src == NULL) {
        dst[0] = '\0';
        return 0U;
    }

    while (i < src_len && out + 1U < dst_cap) {
        uint8_t b0 = (uint8_t)src[i];

        if (b0 < 0x20U || b0 == 0x7FU) {
            i++;
            continue;
        }
        if (b0 < 0x80U) {
            dst[out++] = (char)b0;
            i++;
            continue;
        }
        if (b0 >= 0xC2U && b0 <= 0xDFU) {
            if (i + 2U <= src_len && out + 2U < dst_cap &&
                ((uint8_t)src[i + 1U] & 0xC0U) == 0x80U) {
                dst[out++] = src[i];
                dst[out++] = src[i + 1U];
                i += 2U;
                continue;
            }
            if (i + 2U <= src_len &&
                ((uint8_t)src[i + 1U] & 0xC0U) == 0x80U) {
                break;
            }
            i++;
            continue;
        }
        if (b0 >= 0xE0U && b0 <= 0xEFU) {
            if (i + 3U <= src_len &&
                ((uint8_t)src[i + 1U] & 0xC0U) == 0x80U &&
                ((uint8_t)src[i + 2U] & 0xC0U) == 0x80U) {
                if (out + 3U >= dst_cap) {
                    break;
                }
                dst[out++] = src[i];
                dst[out++] = src[i + 1U];
                dst[out++] = src[i + 2U];
                i += 3U;
                continue;
            }
            i++;
            continue;
        }
        if (b0 >= 0xF0U && b0 <= 0xF4U) {
            if (i + 4U <= src_len &&
                ((uint8_t)src[i + 1U] & 0xC0U) == 0x80U &&
                ((uint8_t)src[i + 2U] & 0xC0U) == 0x80U &&
                ((uint8_t)src[i + 3U] & 0xC0U) == 0x80U) {
                if (out + 4U >= dst_cap) {
                    break;
                }
                dst[out++] = src[i];
                dst[out++] = src[i + 1U];
                dst[out++] = src[i + 2U];
                dst[out++] = src[i + 3U];
                i += 4U;
                continue;
            }
            i++;
            continue;
        }
        i++;
    }

    dst[out] = '\0';
    return out;
}

static bool is_valid_host_char(char c)
{
    return (c >= 'a' && c <= 'z') ||
           (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') ||
           c == '.' || c == '-';
}

static bool parse_url(const char *url, ParsedUrl *out, const char **err_msg)
{
    size_t len = 0U;
    size_t i;
    size_t host_start;
    size_t auth_end;
    size_t colon_pos;
    uint32_t port = 80U;

    if (url == NULL || url[0] == '\0') {
        *err_msg = "empty url";
        return false;
    }

    while (len < NET_RADIO_URL_MAX && url[len] != '\0') {
        uint8_t ch = (uint8_t)url[len];
        if (ch <= 0x20U || ch == 0x7FU) {
            *err_msg = "invalid url";
            return false;
        }
        len++;
    }
    if (len >= NET_RADIO_URL_MAX) {
        *err_msg = "url too long";
        return false;
    }

    if (ascii_istarts_with(url, "https://")) {
        *err_msg = "https unsupported";
        return false;
    }
    if (!ascii_istarts_with(url, "http://")) {
        *err_msg = "unsupported scheme";
        return false;
    }

    host_start = 7U;
    auth_end = host_start;
    colon_pos = 0U;
    while (auth_end < len && url[auth_end] != '/' &&
           url[auth_end] != '?' && url[auth_end] != '#') {
        if (url[auth_end] == ':') {
            if (colon_pos != 0U) {
                *err_msg = "invalid host";
                return false;
            }
            colon_pos = auth_end;
        }
        auth_end++;
    }

    if (auth_end < len && url[auth_end] != '/') {
        *err_msg = "invalid url";
        return false;
    }

    if (colon_pos != 0U) {
        size_t host_len = colon_pos - host_start;
        size_t p = colon_pos + 1U;
        if (host_len == 0U) {
            *err_msg = "empty host";
            return false;
        }
        if (p >= auth_end) {
            *err_msg = "invalid port";
            return false;
        }
        port = 0U;
        while (p < auth_end) {
            if (url[p] < '0' || url[p] > '9') {
                *err_msg = "invalid port";
                return false;
            }
            port = port * 10U + (uint32_t)(url[p] - '0');
            if (port > 65535U) {
                *err_msg = "invalid port";
                return false;
            }
            p++;
        }
        if (port == 0U) {
            *err_msg = "invalid port";
            return false;
        }
        out->host_len = (uint16_t)host_len;
    } else {
        size_t host_len = auth_end - host_start;
        if (host_len == 0U) {
            *err_msg = "empty host";
            return false;
        }
        out->host_len = (uint16_t)host_len;
    }

    if (out->host_len > 253U) {
        *err_msg = "host too long";
        return false;
    }
    for (i = 0U; i < (size_t)out->host_len; i++) {
        if (!is_valid_host_char(url[host_start + i])) {
            *err_msg = "invalid host";
            return false;
        }
    }

    out->host_off = (uint16_t)host_start;
    out->port = (uint16_t)port;
    out->path_off = (auth_end < len) ? (uint16_t)auth_end : 0U;
    return true;
}

static bool parse_u32_decimal(const char *s, uint32_t max_val, uint32_t *out)
{
    uint32_t val = 0U;
    bool any = false;

    if (s == NULL) {
        return false;
    }
    while (*s == ' ' || *s == '\t') {
        s++;
    }
    while (*s >= '0' && *s <= '9') {
        uint32_t d = (uint32_t)(*s - '0');
        if (val > (max_val - d) / 10U) {
            return false;
        }
        val = val * 10U + d;
        any = true;
        s++;
    }
    if (!any) {
        return false;
    }
    while (*s == ' ' || *s == '\t') {
        s++;
    }
    if (*s != '\0') {
        return false;
    }
    *out = val;
    return true;
}

static int hex_nibble(char c)
{
    if (c >= '0' && c <= '9') {
        return (int)(c - '0');
    }
    if (c >= 'a' && c <= 'f') {
        return (int)(c - 'a' + 10);
    }
    if (c >= 'A' && c <= 'F') {
        return (int)(c - 'A' + 10);
    }
    return -1;
}

static bool is_redirect_status(uint16_t code)
{
    return code == 301U || code == 302U || code == 303U ||
           code == 307U || code == 308U;
}

static uint16_t next_dns_id(NetRadio *radio, uint32_t now_ms)
{
    uint32_t x;

    radio->seq++;
    x = radio->seed ^ now_ms ^ (radio->seq * 0x9E3779B9U);
    x ^= x >> 16;
    x *= 0x7FEB352DU;
    x ^= x >> 15;
    x &= 0xFFFFU;
    if (x == 0U) {
        x = 1U;
    }
    return (uint16_t)x;
}

static uint32_t dns_server_for_attempt(const NetRadio *radio, uint8_t attempt)
{
    uint32_t servers[3];
    size_t count = 0U;
    size_t i;
    bool found;

    if (radio->dhcp_dns_ip != 0U) {
        servers[count++] = radio->dhcp_dns_ip;
    }

    found = false;
    for (i = 0U; i < count; i++) {
        if (servers[i] == RADIO_DNS_FALLBACK_ALI) {
            found = true;
            break;
        }
    }
    if (!found) {
        servers[count++] = RADIO_DNS_FALLBACK_ALI;
    }

    found = false;
    for (i = 0U; i < count; i++) {
        if (servers[i] == RADIO_DNS_FALLBACK_CF) {
            found = true;
            break;
        }
    }
    if (!found) {
        servers[count++] = RADIO_DNS_FALLBACK_CF;
    }

    return servers[(size_t)attempt % count];
}

static void fail_radio_closed(NetRadio *radio, const char *msg)
{
    bool was_started = radio->stream_started;

    radio->conn = NULL;
    radio->stream_started = false;
    radio->window_paused = false;
    radio->window_wake_pending = false;
    radio->req_pending = false;
    radio->dns_pending = false;
    radio->connect_pending = false;
    radio->redirect_pending = false;
    radio->dns_tx_id = 0U;
    radio->state = NET_RADIO_ERROR;
    copy_str(radio->last_error, sizeof(radio->last_error), msg);

    if (was_started && radio->ops.stream_eof != NULL) {
        radio->ops.stream_eof(radio->ops_ctx, true);
    }
}

static void fail_radio(NetRadio *radio, const char *msg)
{
    NetTcpConn *c = radio->conn;

    radio->conn = NULL;
    if (c != NULL && radio->tcp != NULL) {
        net_tcp_abort(radio->tcp, c);
    }
    fail_radio_closed(radio, msg);
}

static void close_graceful_eof_closed(NetRadio *radio)
{
    bool was_started = radio->stream_started;

    radio->conn = NULL;
    radio->stream_started = false;
    radio->window_paused = false;
    radio->window_wake_pending = false;
    radio->req_pending = false;
    radio->dns_pending = false;
    radio->connect_pending = false;
    radio->redirect_pending = false;
    radio->dns_tx_id = 0U;
    radio->state = NET_RADIO_IDLE;

    if (was_started && radio->ops.stream_eof != NULL) {
        radio->ops.stream_eof(radio->ops_ctx, false);
    }
}

static void close_graceful_eof(NetRadio *radio, uint32_t now_ms)
{
    NetTcpConn *c = radio->conn;

    radio->conn = NULL;
    if (c != NULL && radio->tcp != NULL) {
        net_tcp_close(radio->tcp, c, now_ms);
    }
    close_graceful_eof_closed(radio);
}

static void send_dns_query(NetRadio *radio, uint32_t now_ms)
{
    uint8_t pkt[NET_DNS_QUERY_MAX_LEN];
    size_t pkt_len;
    uint32_t dns_ip;

    if (radio->core == NULL || radio->host_len == 0U ||
        radio->host_len >= sizeof(radio->scratch.dns_host)) {
        fail_radio_closed(radio, "invalid host");
        return;
    }

    memcpy(radio->scratch.dns_host, radio->url + radio->host_off,
           radio->host_len);
    radio->scratch.dns_host[radio->host_len] = '\0';

    dns_ip = dns_server_for_attempt(radio, radio->dns_attempt);
    radio->active_dns_ip = dns_ip;
    radio->dns_tx_id = next_dns_id(radio, now_ms);
    radio->last_activity_ms = now_ms;

    pkt_len = net_dns_build_query(pkt, sizeof(pkt), radio->dns_tx_id,
                                  radio->scratch.dns_host);
    if (pkt_len == 0U) {
        fail_radio_closed(radio, "dns query failed");
        return;
    }

    (void)net_core_send_udp(radio->core, dns_ip, NET_RADIO_DNS_PORT,
                            NET_DNS_SERVER_PORT, pkt, pkt_len, now_ms);
}

static bool radio_on_accept(void *app_ctx, NetTcpConn *conn);
static void radio_on_rx(void *app_ctx, NetTcpConn *conn,
                        const uint8_t *data, size_t len);
static void radio_on_tx_ready(void *app_ctx, NetTcpConn *conn);
static uint16_t radio_rx_window(void *app_ctx, const NetTcpConn *conn);
static void radio_on_close(void *app_ctx, NetTcpConn *conn, bool aborted);

static const NetTcpCallbacks k_radio_tcp_cbs = {
    radio_on_accept,
    radio_on_rx,
    radio_on_tx_ready,
    radio_rx_window,
    radio_on_close
};

static void try_connect(NetRadio *radio, uint32_t now_ms)
{
    NetTcpConn *c;

    if (radio->tcp == NULL || radio->core == NULL || !radio->core->link_up) {
        fail_radio_closed(radio, "link down");
        return;
    }

    radio->last_connect_try_ms = now_ms;
    /* Disable net_tcp's idle timeout so net_radio_poll() exclusively owns
     * connect/header/stream stall timeouts (and window_update refreshes). */
    c = net_tcp_connect(radio->tcp, radio->target_ip, radio->port,
                        0U, &k_radio_tcp_cbs, radio, now_ms);
    if (c != NULL) {
        radio->conn = c;
        radio->last_activity_ms = now_ms;
    }
}

static void prepare_target(NetRadio *radio, uint32_t now_ms, bool send_now)
{
    uint32_t ip = 0U;

    radio->conn = NULL;
    radio->window_paused = false;
    radio->window_wake_pending = false;
    radio->req_pending = false;
    radio->stream_started = false;
    radio->redirect_url_ready = false;
    radio->redirect_pending = false;
    radio->dns_pending = false;
    radio->connect_pending = false;
    radio->dns_tx_id = 0U;
    radio->codec = NET_RADIO_CODEC_NONE;
    radio->bytes_rx = 0U;
    radio->icy_metaint = 0U;
    radio->icy_sr = 0U;
    radio->bitrate_kbps = 0U;
    radio->hdr_stage = RADIO_HDR_STATUS;
    radio->scratch_len = 0U;
    radio->line_overflow = false;
    radio->is_icy_status = false;
    radio->content_type_seen = false;
    radio->chunked = false;
    radio->chunk_state = RADIO_CHUNK_NONE;
    radio->meta_state = RADIO_META_AUDIO;
    radio->wav_state = RADIO_WAV_NONE;
    radio->wav_pos = 0U;
    radio->wav_rem_len = 0U;
    radio->wav_hdr_bytes = 0U;
    radio->wav_fmt_seen = false;

    memcpy(radio->scratch.dns_host, radio->url + radio->host_off,
           radio->host_len);
    radio->scratch.dns_host[radio->host_len] = '\0';

    if (net_dns_parse_ipv4_literal(radio->scratch.dns_host, &ip)) {
        if (ip == 0U || ip == 0xFFFFFFFFU) {
            fail_radio_closed(radio, "invalid host");
            return;
        }
        radio->target_ip = ip;
        radio->state = NET_RADIO_CONNECTING;
        radio->connect_start_ms = now_ms;
        radio->last_connect_try_ms = now_ms;
        radio->last_activity_ms = now_ms;
        if (send_now) {
            try_connect(radio, now_ms);
        } else {
            radio->connect_pending = true;
        }
    } else {
        radio->target_ip = 0U;
        radio->state = NET_RADIO_DNS;
        radio->dns_attempt = 0U;
        radio->last_activity_ms = now_ms;
        if (send_now) {
            send_dns_query(radio, now_ms);
        } else {
            radio->dns_pending = true;
        }
    }
}

static bool try_send_request(NetRadio *radio, NetTcpConn *conn, uint32_t now_ms)
{
    char req[512];
    const char *path;
    size_t path_len;
    size_t pos = 0U;
    int n;

    path = (radio->path_off > 0U) ? (radio->url + radio->path_off) : "/";
    path_len = strlen(path);

    if (4U + path_len + 17U + (size_t)radio->host_len + 6U + 76U >= sizeof(req)) {
        fail_radio(radio, "url too long");
        return false;
    }

    memcpy(req + pos, "GET ", 4U);
    pos += 4U;
    memcpy(req + pos, path, path_len);
    pos += path_len;
    memcpy(req + pos, " HTTP/1.0\r\nHost: ", 17U);
    pos += 17U;
    memcpy(req + pos, radio->url + radio->host_off, radio->host_len);
    pos += radio->host_len;
    if (radio->port != 80U) {
        n = snprintf(req + pos, sizeof(req) - pos, ":%u",
                     (unsigned)radio->port);
        if (n <= 0 || (size_t)n >= sizeof(req) - pos) {
            fail_radio(radio, "request build failed");
            return false;
        }
        pos += (size_t)n;
    }
    n = snprintf(req + pos, sizeof(req) - pos,
                 "\r\nUser-Agent: SY-RTOS-MP3Player/1.4\r\n"
                 "Icy-MetaData: 1\r\n"
                 "Connection: close\r\n\r\n");
    if (n <= 0 || (size_t)n >= sizeof(req) - pos) {
        fail_radio(radio, "request build failed");
        return false;
    }
    pos += (size_t)n;

    if (net_tcp_send(radio->tcp, conn, (const uint8_t *)req, pos, now_ms)) {
        radio->req_pending = false;
        radio->last_activity_ms = now_ms;
    } else {
        radio->req_pending = true;
    }
    return true;
}

static bool radio_on_accept(void *app_ctx, NetTcpConn *conn)
{
    NetRadio *radio = (NetRadio *)app_ctx;
    uint32_t now_ms;

    if (radio == NULL || conn == NULL || conn != radio->conn ||
        radio->state != NET_RADIO_CONNECTING || radio->tcp == NULL) {
        return false;
    }

    now_ms = radio->tcp->last_now_ms;
    radio->state = NET_RADIO_HTTP_HDR;
    radio->hdr_stage = RADIO_HDR_STATUS;
    radio->scratch_len = 0U;
    radio->line_overflow = false;
    radio->http_status = 0U;
    radio->is_icy_status = false;
    radio->content_type_seen = false;
    radio->chunked = false;
    radio->redirect_url_ready = false;
    radio->codec = NET_RADIO_CODEC_NONE;
    radio->icy_metaint = 0U;
    radio->icy_sr = 0U;
    radio->bitrate_kbps = 0U;
    radio->station[0] = '\0';
    radio->title[0] = '\0';
    radio->last_activity_ms = now_ms;

    return try_send_request(radio, conn, now_ms);
}

static void radio_on_tx_ready(void *app_ctx, NetTcpConn *conn)
{
    NetRadio *radio = (NetRadio *)app_ctx;

    if (radio == NULL || conn == NULL || conn != radio->conn ||
        !radio->req_pending || radio->tcp == NULL) {
        return;
    }
    (void)try_send_request(radio, conn, radio->tcp->last_now_ms);
}

static uint16_t radio_rx_window(void *app_ctx, const NetTcpConn *conn)
{
    NetRadio *radio = (NetRadio *)app_ctx;
    size_t free_bytes;

    if (radio == NULL) {
        return 0U;
    }
    /* Header phases (HTTP headers, WAV RIFF sniff before on_stream_start)
     * must never pause: the player gates stream_free() to 0 until the
     * stream is started, which would otherwise deadlock the sniff. */
    if (radio->state != NET_RADIO_STREAMING || conn != radio->conn ||
        !radio->stream_started) {
        return NET_TCP_MSS;
    }
    if (radio->ops.stream_free == NULL) {
        radio->window_paused = false;
        return NET_RADIO_RX_WINDOW_MAX;
    }

    free_bytes = radio->ops.stream_free(radio->ops_ctx);
    if (free_bytes < NET_RADIO_BACKPRESSURE_MIN) {
        radio->window_paused = true;
        return 0U;
    }
    radio->window_paused = false;
    if (free_bytes > NET_RADIO_RX_WINDOW_MAX) {
        return NET_RADIO_RX_WINDOW_MAX;
    }
    return (uint16_t)free_bytes;
}

/* Peer finished sending (FIN seen -> CLOSE_WAIT, or slot closed gracefully).
 * All in-order bytes were already delivered through on_rx. */
static void handle_peer_eof_closed(NetRadio *radio)
{
    if (radio->state == NET_RADIO_STREAMING && radio->stream_started &&
        (!radio->chunked || radio->chunk_state == RADIO_CHUNK_TRAILER)) {
        close_graceful_eof_closed(radio);
        return;
    }
    if (radio->state == NET_RADIO_STREAMING && radio->chunked) {
        fail_radio_closed(radio, "truncated chunk");
        return;
    }
    fail_radio_closed(radio, "unexpected eof");
}

static void radio_on_close(void *app_ctx, NetTcpConn *conn, bool aborted)
{
    NetRadio *radio = (NetRadio *)app_ctx;

    /* net_radio always detaches radio->conn before net_tcp_close/abort, so
     * synchronous callbacks for connections we dropped are ignored here. */
    if (radio == NULL || conn == NULL || conn != radio->conn) {
        return;
    }

    radio->conn = NULL;
    if (radio->state == NET_RADIO_IDLE || radio->state == NET_RADIO_ERROR) {
        radio->stream_started = false;
        radio->window_paused = false;
        radio->window_wake_pending = false;
        radio->req_pending = false;
        return;
    }

    if (aborted) {
        fail_radio_closed(radio, (radio->state == NET_RADIO_CONNECTING)
                                 ? "connect failed"
                                 : "connection aborted");
        return;
    }

    handle_peer_eof_closed(radio);
}

static void radio_dns_rx(void *ctx, uint32_t src_ip, uint16_t src_port,
                         uint32_t dst_ip, uint16_t dst_port,
                         const uint8_t *payload, size_t len, uint32_t now_ms)
{
    NetRadio *radio = (NetRadio *)ctx;
    uint32_t resolved_ip = 0U;

    (void)dst_ip;
    (void)dst_port;

    if (radio == NULL || radio->state != NET_RADIO_DNS ||
        radio->core == NULL || !radio->core->link_up) {
        return;
    }
    if (src_port != NET_DNS_SERVER_PORT || src_ip != radio->active_dns_ip) {
        return;
    }
    if (!net_dns_parse_first_a(payload, len, radio->dns_tx_id, &resolved_ip)) {
        return;
    }

    radio->dns_tx_id = 0U;
    radio->target_ip = resolved_ip;
    radio->state = NET_RADIO_CONNECTING;
    radio->connect_start_ms = now_ms;
    radio->last_connect_try_ms = now_ms;
    radio->last_activity_ms = now_ms;
    try_connect(radio, now_ms);
}

static bool push_audio(NetRadio *radio, const uint8_t *data, size_t len)
{
    if (len == 0U) {
        return true;
    }
    radio->bytes_rx += (uint32_t)len;
    if (radio->ops.stream_push != NULL) {
        (void)radio->ops.stream_push(radio->ops_ctx, data, len);
    }
    return true;
}

static bool push_wav_frames(NetRadio *radio, const uint8_t *data,
                            size_t len, size_t frame_bytes)
{
    size_t max_push = len;
    size_t pushed;

    if (len == 0U) {
        return true;
    }
    radio->bytes_rx += (uint32_t)len;
    if (radio->ops.stream_push == NULL) {
        return true;
    }
    if (radio->ops.stream_free != NULL) {
        size_t avail_free = radio->ops.stream_free(radio->ops_ctx);
        size_t aligned_free = (avail_free / frame_bytes) * frame_bytes;
        if (aligned_free < max_push) {
            max_push = aligned_free;
        }
    }
    if (max_push == 0U) {
        return true;
    }
    pushed = radio->ops.stream_push(radio->ops_ctx, data, max_push);
    if (pushed < max_push && (pushed % frame_bytes) != 0U) {
        fail_radio(radio, "wav stream misaligned");
        return false;
    }
    return true;
}

static bool process_wav_bytes(NetRadio *radio, const uint8_t *data, size_t len)
{
    size_t pos = 0U;

    while (pos < len) {
        if (radio->wav_state == RADIO_WAV_DATA) {
            size_t frame_bytes = (size_t)radio->wav_channels * 2U;
            size_t avail = len - pos;

            if (radio->wav_rem_len > 0U) {
                size_t need = frame_bytes - (size_t)radio->wav_rem_len;
                size_t take = (avail < need) ? avail : need;
                memcpy(radio->wav_rem + radio->wav_rem_len, data + pos, take);
                radio->wav_rem_len = (uint8_t)(radio->wav_rem_len + take);
                pos += take;
                if (radio->wav_rem_len < frame_bytes) {
                    return true;
                }
                if (!push_wav_frames(radio, radio->wav_rem, frame_bytes,
                                     frame_bytes)) {
                    radio->wav_rem_len = 0U;
                    return false;
                }
                radio->wav_rem_len = 0U;
                continue;
            }

            {
                size_t aligned = (avail / frame_bytes) * frame_bytes;
                size_t rem = avail - aligned;
                if (aligned > 0U) {
                    if (!push_wav_frames(radio, data + pos, aligned,
                                         frame_bytes)) {
                        return false;
                    }
                    pos += aligned;
                }
                if (rem > 0U) {
                    memcpy(radio->wav_rem, data + pos, rem);
                    radio->wav_rem_len = (uint8_t)rem;
                    pos += rem;
                }
            }
            return true;
        }

        if (radio->wav_state == RADIO_WAV_SKIP) {
            size_t avail = len - pos;
            size_t take = (avail < radio->wav_skip_rem)
                          ? avail
                          : (size_t)radio->wav_skip_rem;
            if (radio->wav_hdr_bytes + take > RADIO_WAV_MAX_HDR) {
                fail_radio(radio, "invalid wav header");
                return false;
            }
            radio->wav_hdr_bytes = (uint16_t)(radio->wav_hdr_bytes + take);
            radio->wav_skip_rem -= (uint32_t)take;
            pos += take;
            if (radio->wav_skip_rem == 0U) {
                radio->wav_state = RADIO_WAV_CHUNK_HDR;
                radio->wav_pos = 0U;
            }
            continue;
        }

        {
            size_t need = 0U;
            size_t avail = len - pos;
            size_t take;

            if (radio->wav_state == RADIO_WAV_RIFF_HDR) {
                need = 12U - (size_t)radio->wav_pos;
            } else if (radio->wav_state == RADIO_WAV_CHUNK_HDR) {
                need = 8U - (size_t)radio->wav_pos;
            } else if (radio->wav_state == RADIO_WAV_FMT) {
                need = 16U - (size_t)radio->wav_pos;
            } else {
                fail_radio(radio, "invalid wav state");
                return false;
            }

            take = (avail < need) ? avail : need;
            if (radio->wav_hdr_bytes + take > RADIO_WAV_MAX_HDR) {
                fail_radio(radio, "invalid wav header");
                return false;
            }
            memcpy(radio->wav_buf + radio->wav_pos, data + pos, take);
            radio->wav_pos = (uint8_t)(radio->wav_pos + take);
            radio->wav_hdr_bytes = (uint16_t)(radio->wav_hdr_bytes + take);
            pos += take;
            if (take < need) {
                return true;
            }

            if (radio->wav_state == RADIO_WAV_RIFF_HDR) {
                if (memcmp(radio->wav_buf + 0U, "RIFF", 4U) != 0 ||
                    memcmp(radio->wav_buf + 8U, "WAVE", 4U) != 0) {
                    fail_radio(radio, "invalid wav header");
                    return false;
                }
                radio->wav_state = RADIO_WAV_CHUNK_HDR;
                radio->wav_pos = 0U;
            } else if (radio->wav_state == RADIO_WAV_CHUNK_HDR) {
                uint32_t chunk_size = le32(radio->wav_buf + 4U);
                if (memcmp(radio->wav_buf, "fmt ", 4U) == 0) {
                    if (chunk_size < 16U || chunk_size > 256U) {
                        fail_radio(radio, "invalid wav fmt");
                        return false;
                    }
                    radio->wav_skip_rem = chunk_size - 16U + (chunk_size & 1U);
                    radio->wav_state = RADIO_WAV_FMT;
                    radio->wav_pos = 0U;
                } else if (memcmp(radio->wav_buf, "data", 4U) == 0) {
                    if (!radio->wav_fmt_seen) {
                        fail_radio(radio, "invalid wav header");
                        return false;
                    }
                    if (radio->ops.on_stream_start != NULL &&
                        !radio->ops.on_stream_start(radio->ops_ctx,
                                                    NET_RADIO_CODEC_WAV,
                                                    radio->wav_rate,
                                                    radio->wav_channels,
                                                    radio->station)) {
                        fail_radio(radio, "stream start failed");
                        return false;
                    }
                    radio->stream_started = true;
                    radio->wav_state = RADIO_WAV_DATA;
                    radio->wav_rem_len = 0U;
                } else {
                    uint32_t skip = chunk_size + (chunk_size & 1U);
                    if (skip < chunk_size ||
                        skip > (uint32_t)(RADIO_WAV_MAX_HDR -
                                          radio->wav_hdr_bytes)) {
                        fail_radio(radio, "invalid wav header");
                        return false;
                    }
                    radio->wav_skip_rem = skip;
                    radio->wav_pos = 0U;
                    radio->wav_state = (skip > 0U)
                                       ? RADIO_WAV_SKIP
                                       : RADIO_WAV_CHUNK_HDR;
                }
            } else if (radio->wav_state == RADIO_WAV_FMT) {
                uint16_t audio_fmt = le16(radio->wav_buf + 0U);
                uint16_t channels = le16(radio->wav_buf + 2U);
                uint32_t rate = le32(radio->wav_buf + 4U);
                uint16_t block_align = le16(radio->wav_buf + 12U);
                uint16_t bits = le16(radio->wav_buf + 14U);

                if (audio_fmt != 1U || bits != 16U ||
                    (channels != 1U && channels != 2U) ||
                    rate < 8000U || rate > 48000U ||
                    block_align != (uint16_t)(channels * 2U)) {
                    fail_radio(radio, "unsupported wav format");
                    return false;
                }
                radio->wav_channels = (uint8_t)channels;
                radio->wav_rate = rate;
                radio->wav_fmt_seen = true;
                radio->wav_pos = 0U;
                radio->wav_state = (radio->wav_skip_rem > 0U)
                                   ? RADIO_WAV_SKIP
                                   : RADIO_WAV_CHUNK_HDR;
            }
        }
    }

    return true;
}

static bool process_codec_bytes(NetRadio *radio, const uint8_t *data, size_t len)
{
    if (len == 0U) {
        return true;
    }
    if (radio->codec == NET_RADIO_CODEC_WAV) {
        return process_wav_bytes(radio, data, len);
    }
    return push_audio(radio, data, len);
}

static void parse_icy_metadata(NetRadio *radio)
{
    const char *meta = radio->scratch.meta;
    size_t mlen = (size_t)radio->scratch_len;
    const char *key = "streamtitle='";
    size_t key_len = 13U;
    size_t i;
    size_t start;
    size_t end;
    char new_title[NET_RADIO_TITLE_MAX];

    if (mlen < key_len) {
        return;
    }
    for (i = 0U; i + key_len <= mlen; i++) {
        if (ascii_ieq_n(meta + i, key, key_len)) {
            break;
        }
    }
    if (i + key_len > mlen) {
        return;
    }

    start = i + key_len;
    end = mlen;
    for (i = start; i < mlen; i++) {
        if (meta[i] == '\'') {
            if (i + 1U == mlen || meta[i + 1U] == ';') {
                end = i;
                break;
            }
        }
    }

    (void)sanitize_utf8(new_title, sizeof(new_title),
                        meta + start, end - start);
    if (new_title[0] != '\0' && strcmp(new_title, radio->title) != 0) {
        copy_str(radio->title, sizeof(radio->title), new_title);
        if (radio->ops.on_meta != NULL) {
            radio->ops.on_meta(radio->ops_ctx, radio->title, radio->station);
        }
    }
}

static bool process_icy_bytes(NetRadio *radio, const uint8_t *data, size_t len)
{
    size_t pos = 0U;

    if (radio->icy_metaint == 0U) {
        return process_codec_bytes(radio, data, len);
    }

    while (pos < len) {
        if (radio->meta_state == RADIO_META_AUDIO) {
            size_t avail = len - pos;
            size_t take = (avail < (size_t)radio->meta_audio_rem)
                          ? avail
                          : (size_t)radio->meta_audio_rem;
            if (!process_codec_bytes(radio, data + pos, take)) {
                return false;
            }
            pos += take;
            radio->meta_audio_rem -= (uint32_t)take;
            if (radio->meta_audio_rem == 0U) {
                radio->meta_state = RADIO_META_LEN;
            }
        } else if (radio->meta_state == RADIO_META_LEN) {
            uint8_t l = data[pos++];
            radio->meta_rem = (uint16_t)((uint16_t)l * 16U);
            radio->scratch_len = 0U;
            if (radio->meta_rem == 0U) {
                radio->meta_audio_rem = radio->icy_metaint;
                radio->meta_state = RADIO_META_AUDIO;
            } else {
                radio->meta_state = RADIO_META_DATA;
            }
        } else {
            size_t avail = len - pos;
            size_t take = (avail < (size_t)radio->meta_rem)
                          ? avail
                          : (size_t)radio->meta_rem;
            size_t room = sizeof(radio->scratch.meta) - 1U -
                          (size_t)radio->scratch_len;
            size_t copy_n = (take < room) ? take : room;

            if (copy_n > 0U) {
                memcpy(radio->scratch.meta + radio->scratch_len,
                       data + pos, copy_n);
                radio->scratch_len = (uint16_t)(radio->scratch_len + copy_n);
            }
            pos += take;
            radio->meta_rem = (uint16_t)(radio->meta_rem - take);
            if (radio->meta_rem == 0U) {
                radio->scratch.meta[radio->scratch_len] = '\0';
                parse_icy_metadata(radio);
                radio->meta_audio_rem = radio->icy_metaint;
                radio->meta_state = RADIO_META_AUDIO;
            }
        }
    }
    return true;
}

static bool process_body_bytes(NetRadio *radio, const uint8_t *data,
                               size_t len, uint32_t now_ms)
{
    size_t pos = 0U;

    if (!radio->chunked) {
        return process_icy_bytes(radio, data, len);
    }

    while (pos < len) {
        if (radio->chunk_state == RADIO_CHUNK_DATA) {
            size_t avail = len - pos;
            size_t take = (avail < (size_t)radio->chunk_rem)
                          ? avail
                          : (size_t)radio->chunk_rem;
            if (!process_icy_bytes(radio, data + pos, take)) {
                return false;
            }
            pos += take;
            radio->chunk_rem -= (uint32_t)take;
            if (radio->chunk_rem == 0U) {
                radio->chunk_state = RADIO_CHUNK_DATA_CR;
            }
        } else if (radio->chunk_state == RADIO_CHUNK_SIZE) {
            char ch = (char)data[pos++];
            if (ch == '\r') {
                continue;
            }
            if (ch == '\n') {
                if (!radio->chunk_has_digit) {
                    fail_radio(radio, "bad chunk size");
                    return false;
                }
                radio->chunk_has_digit = false;
                radio->chunk_in_ext = false;
                if (radio->chunk_rem == 0U) {
                    radio->chunk_state = RADIO_CHUNK_TRAILER;
                    radio->trailer_empty = true;
                } else {
                    radio->chunk_state = RADIO_CHUNK_DATA;
                }
            } else if (radio->chunk_in_ext) {
                continue;
            } else if (ch == ';') {
                if (!radio->chunk_has_digit) {
                    fail_radio(radio, "bad chunk size");
                    return false;
                }
                radio->chunk_in_ext = true;
            } else {
                int nib = hex_nibble(ch);
                if (nib < 0 || radio->chunk_rem > (RADIO_MAX_CHUNK_SIZE >> 4)) {
                    fail_radio(radio, "bad chunk size");
                    return false;
                }
                radio->chunk_rem = (radio->chunk_rem << 4) | (uint32_t)nib;
                radio->chunk_has_digit = true;
            }
        } else if (radio->chunk_state == RADIO_CHUNK_DATA_CR) {
            char ch = (char)data[pos++];
            if (ch == '\r') {
                radio->chunk_state = RADIO_CHUNK_DATA_LF;
            } else if (ch == '\n') {
                radio->chunk_state = RADIO_CHUNK_SIZE;
                radio->chunk_rem = 0U;
                radio->chunk_has_digit = false;
                radio->chunk_in_ext = false;
            } else {
                fail_radio(radio, "bad chunk framing");
                return false;
            }
        } else if (radio->chunk_state == RADIO_CHUNK_DATA_LF) {
            char ch = (char)data[pos++];
            if (ch != '\n') {
                fail_radio(radio, "bad chunk framing");
                return false;
            }
            radio->chunk_state = RADIO_CHUNK_SIZE;
            radio->chunk_rem = 0U;
            radio->chunk_has_digit = false;
            radio->chunk_in_ext = false;
        } else if (radio->chunk_state == RADIO_CHUNK_TRAILER) {
            char ch = (char)data[pos++];
            if (ch == '\r') {
                continue;
            }
            if (ch == '\n') {
                if (radio->trailer_empty) {
                    close_graceful_eof(radio, now_ms);
                    return false;
                }
                radio->trailer_empty = true;
            } else {
                radio->trailer_empty = false;
            }
        } else {
            return false;
        }
    }

    return true;
}

static bool handle_location_header(NetRadio *radio, const char *val)
{
    char resolved[NET_RADIO_URL_MAX];
    ParsedUrl parsed;
    const char *err = NULL;

    if (radio->redirect_url_ready) {
        return true;
    }
    if (radio->line_overflow) {
        fail_radio(radio, "redirect url too long");
        return false;
    }
    if (ascii_istarts_with(val, "https://")) {
        fail_radio(radio, "https redirect unsupported");
        return false;
    }
    if (val[0] == '/') {
        size_t prefix_len = (radio->path_off > 0U)
                            ? (size_t)radio->path_off
                            : strlen(radio->url);
        size_t val_len = strlen(val);
        if (prefix_len + val_len >= sizeof(resolved)) {
            fail_radio(radio, "redirect url too long");
            return false;
        }
        memcpy(resolved, radio->url, prefix_len);
        memcpy(resolved + prefix_len, val, val_len + 1U);
    } else {
        size_t val_len = strlen(val);
        if (val_len >= sizeof(resolved)) {
            fail_radio(radio, "redirect url too long");
            return false;
        }
        memcpy(resolved, val, val_len + 1U);
    }

    if (!parse_url(resolved, &parsed, &err)) {
        if (err != NULL && strcmp(err, "https unsupported") == 0) {
            fail_radio(radio, "https redirect unsupported");
        } else {
            fail_radio(radio, "invalid redirect");
        }
        return false;
    }

    copy_str(radio->url, sizeof(radio->url), resolved);
    radio->host_off = parsed.host_off;
    radio->host_len = parsed.host_len;
    radio->path_off = parsed.path_off;
    radio->port = parsed.port;
    radio->redirect_url_ready = true;
    return true;
}

static NetRadioCodec parse_content_type(const char *val)
{
    char media[64];
    size_t len = 0U;

    while (val[len] != '\0' && val[len] != ';' && len + 1U < sizeof(media)) {
        media[len] = val[len];
        len++;
    }
    while (len > 0U && (media[len - 1U] == ' ' || media[len - 1U] == '\t')) {
        len--;
    }
    media[len] = '\0';

    if (len == 0U) {
        return NET_RADIO_CODEC_MP3;
    }
    if (ascii_ieq(media, "audio/mpeg") ||
        ascii_ieq(media, "audio/mp3") ||
        ascii_ieq(media, "audio/x-mpeg")) {
        return NET_RADIO_CODEC_MP3;
    }
    if (ascii_ieq(media, "audio/wav") ||
        ascii_ieq(media, "audio/x-wav") ||
        ascii_ieq(media, "audio/wave") ||
        ascii_ieq(media, "audio/vnd.wave")) {
        return NET_RADIO_CODEC_WAV;
    }
    return NET_RADIO_CODEC_NONE;
}

static bool handle_header_line(NetRadio *radio, uint32_t now_ms)
{
    char *line = radio->scratch.line;
    size_t len = (size_t)radio->scratch_len;

    line[len] = '\0';

    if (radio->hdr_stage == RADIO_HDR_STATUS) {
        size_t off = 0U;
        uint16_t code;

        if (radio->line_overflow) {
            fail_radio(radio, "bad http status");
            return false;
        }
        if (ascii_istarts_with(line, "HTTP/1.0 ") ||
            ascii_istarts_with(line, "HTTP/1.1 ")) {
            off = 9U;
            radio->is_icy_status = false;
        } else if (ascii_istarts_with(line, "ICY ")) {
            off = 4U;
            radio->is_icy_status = true;
        } else {
            fail_radio(radio, "bad http status");
            return false;
        }

        while (line[off] == ' ') {
            off++;
        }
        if (line[off] < '0' || line[off] > '9' ||
            line[off + 1U] < '0' || line[off + 1U] > '9' ||
            line[off + 2U] < '0' || line[off + 2U] > '9') {
            fail_radio(radio, "bad http status");
            return false;
        }
        code = (uint16_t)((uint16_t)(line[off] - '0') * 100U +
                          (uint16_t)(line[off + 1U] - '0') * 10U +
                          (uint16_t)(line[off + 2U] - '0'));
        radio->http_status = code;
        radio->hdr_stage = RADIO_HDR_FIELD;
        return true;
    }

    /* Empty line marks end of HTTP/ICY headers. */
    if (len == 0U && !radio->line_overflow) {
        if (is_redirect_status(radio->http_status)) {
            NetTcpConn *c;

            if (!radio->redirect_url_ready) {
                fail_radio(radio, "missing redirect location");
                return false;
            }
            if (radio->redirects >= NET_RADIO_MAX_REDIRECTS) {
                fail_radio(radio, "too many redirects");
                return false;
            }
            radio->redirects++;
            c = radio->conn;
            radio->conn = NULL;
            if (c != NULL && radio->tcp != NULL) {
                net_tcp_abort(radio->tcp, c);
            }
            /* Defer DNS/connect until next poll to avoid net_tcp slot reuse inside on_rx. */
            prepare_target(radio, now_ms, false);
            return false;
        }

        if (radio->http_status != 200U) {
            char msg[32];
            (void)snprintf(msg, sizeof(msg), "http status %u",
                           (unsigned)radio->http_status);
            fail_radio(radio, msg);
            return false;
        }

        if (!radio->content_type_seen) {
            radio->codec = NET_RADIO_CODEC_MP3;
        }
        if (radio->codec == NET_RADIO_CODEC_NONE) {
            fail_radio(radio, "unsupported stream type");
            return false;
        }

        radio->chunk_state = radio->chunked ? RADIO_CHUNK_SIZE : RADIO_CHUNK_NONE;
        radio->chunk_rem = 0U;
        radio->chunk_has_digit = false;
        radio->chunk_in_ext = false;
        radio->trailer_empty = true;
        radio->meta_state = RADIO_META_AUDIO;
        radio->meta_audio_rem = radio->icy_metaint;
        radio->meta_rem = 0U;
        radio->scratch_len = 0U;
        radio->wav_state = (radio->codec == NET_RADIO_CODEC_WAV)
                           ? RADIO_WAV_RIFF_HDR
                           : RADIO_WAV_NONE;
        radio->wav_pos = 0U;
        radio->wav_rem_len = 0U;
        radio->wav_hdr_bytes = 0U;
        radio->wav_fmt_seen = false;
        radio->state = NET_RADIO_STREAMING;

        if (radio->codec == NET_RADIO_CODEC_MP3) {
            if (radio->ops.on_stream_start != NULL &&
                !radio->ops.on_stream_start(radio->ops_ctx,
                                            NET_RADIO_CODEC_MP3,
                                            radio->icy_sr, 2U,
                                            radio->station)) {
                fail_radio(radio, "stream start failed");
                return false;
            }
            radio->stream_started = true;
        }
        return true;
    }

    {
        char *colon = strchr(line, ':');
        char *val;
        size_t val_len;
        uint32_t num = 0U;

        if (colon == NULL) {
            return true;
        }
        *colon = '\0';
        val = colon + 1;
        while (*val == ' ' || *val == '\t') {
            val++;
        }
        val_len = strlen(val);
        while (val_len > 0U && (val[val_len - 1U] == ' ' ||
                                val[val_len - 1U] == '\t')) {
            val[--val_len] = '\0';
        }

        if (ascii_ieq(line, "location")) {
            if (is_redirect_status(radio->http_status)) {
                return handle_location_header(radio, val);
            }
        } else if (ascii_ieq(line, "content-type")) {
            radio->content_type_seen = true;
            radio->codec = parse_content_type(val);
        } else if (ascii_ieq(line, "transfer-encoding")) {
            if (ascii_icontains_token(val, "chunked")) {
                radio->chunked = true;
            }
        } else if (ascii_ieq(line, "icy-metaint")) {
            if (parse_u32_decimal(val, 1048576U, &num) && num > 0U) {
                radio->icy_metaint = num;
            }
        } else if (ascii_ieq(line, "icy-name")) {
            (void)sanitize_utf8(radio->station, sizeof(radio->station),
                                val, val_len);
        } else if (ascii_ieq(line, "icy-br")) {
            if (parse_u32_decimal(val, 65535U, &num)) {
                radio->bitrate_kbps = (uint16_t)num;
            }
        } else if (ascii_ieq(line, "icy-sr")) {
            if (parse_u32_decimal(val, 192000U, &num)) {
                radio->icy_sr = num;
            }
        }
    }

    return true;
}

static void radio_on_rx(void *app_ctx, NetTcpConn *conn,
                        const uint8_t *data, size_t len)
{
    NetRadio *radio = (NetRadio *)app_ctx;
    uint32_t now_ms;
    size_t pos = 0U;

    if (radio == NULL || conn == NULL || conn != radio->conn ||
        data == NULL || len == 0U || radio->tcp == NULL) {
        return;
    }

    now_ms = radio->tcp->last_now_ms;
    radio->last_activity_ms = now_ms;
    radio->window_wake_pending = false;

    while (pos < len && radio->state == NET_RADIO_HTTP_HDR) {
        char ch = (char)data[pos++];
        if (ch == '\r') {
            continue;
        }
        if (ch == '\n') {
            bool ok = handle_header_line(radio, now_ms);
            radio->scratch_len = 0U;
            radio->line_overflow = false;
            if (!ok) {
                return;
            }
        } else if (radio->scratch_len + 1U < sizeof(radio->scratch.line)) {
            radio->scratch.line[radio->scratch_len++] = ch;
        } else {
            radio->line_overflow = true;
        }
    }

    if (pos < len && radio->state == NET_RADIO_STREAMING) {
        (void)process_body_bytes(radio, data + pos, len - pos, now_ms);
    }
}

void net_radio_init(NetRadio *radio, NetCore *core, NetTcp *tcp,
                    uint32_t seed, const NetRadioOps *ops, void *ops_ctx)
{
    if (radio == NULL) {
        return;
    }
    memset(radio, 0, sizeof(*radio));
    radio->core = core;
    radio->tcp = tcp;
    radio->seed = seed;
    if (ops != NULL) {
        radio->ops = *ops;
    }
    radio->ops_ctx = ops_ctx;
    radio->state = NET_RADIO_IDLE;

    if (core != NULL) {
        (void)net_core_register_udp(core, NET_RADIO_DNS_PORT,
                                    radio_dns_rx, radio);
    }
}

void net_radio_set_dns(NetRadio *radio, uint32_t dhcp_dns_ip)
{
    if (radio == NULL) {
        return;
    }
    radio->dhcp_dns_ip = dhcp_dns_ip;
}

bool net_radio_validate_url(const char *url, char *err_out, size_t err_cap)
{
    ParsedUrl parsed;
    const char *err_msg = NULL;
    char host[256];
    uint32_t ip = 0U;

    if (err_out != NULL && err_cap > 0U) {
        err_out[0] = '\0';
    }
    if (!parse_url(url, &parsed, &err_msg)) {
        copy_str(err_out, err_cap, err_msg);
        return false;
    }
    if (parsed.host_len < sizeof(host)) {
        memcpy(host, url + parsed.host_off, parsed.host_len);
        host[parsed.host_len] = '\0';
        if (net_dns_parse_ipv4_literal(host, &ip) &&
            (ip == 0U || ip == 0xFFFFFFFFU)) {
            copy_str(err_out, err_cap, "invalid host");
            return false;
        }
    }
    return true;
}

bool net_radio_start(NetRadio *radio, const char *url, uint32_t now_ms,
                     char *err_out, size_t err_cap)
{
    ParsedUrl parsed;
    const char *err_msg = NULL;

    if (err_out != NULL && err_cap > 0U) {
        err_out[0] = '\0';
    }
    if (radio == NULL) {
        copy_str(err_out, err_cap, "radio unavailable");
        return false;
    }

    if (!parse_url(url, &parsed, &err_msg)) {
        copy_str(err_out, err_cap, err_msg);
        copy_str(radio->last_error, sizeof(radio->last_error), err_msg);
        if (radio->state == NET_RADIO_IDLE || radio->state == NET_RADIO_ERROR) {
            radio->state = NET_RADIO_ERROR;
        }
        return false;
    }

    net_radio_stop(radio, now_ms);

    radio->last_error[0] = '\0';
    radio->station[0] = '\0';
    radio->title[0] = '\0';
    radio->redirects = 0U;
    copy_str(radio->url, sizeof(radio->url), url);
    radio->host_off = parsed.host_off;
    radio->host_len = parsed.host_len;
    radio->path_off = parsed.path_off;
    radio->port = parsed.port;

    prepare_target(radio, now_ms, true);
    if (radio->state == NET_RADIO_ERROR) {
        copy_str(err_out, err_cap, radio->last_error);
        return false;
    }
    return true;
}

void net_radio_stop(NetRadio *radio, uint32_t now_ms)
{
    NetTcpConn *c;
    bool was_started;

    (void)now_ms;

    if (radio == NULL) {
        return;
    }

    c = radio->conn;
    radio->conn = NULL;
    was_started = radio->stream_started;
    radio->stream_started = false;
    radio->window_paused = false;
    radio->window_wake_pending = false;
    radio->req_pending = false;
    radio->dns_pending = false;
    radio->connect_pending = false;
    radio->redirect_pending = false;
    radio->dns_tx_id = 0U;
    radio->state = NET_RADIO_IDLE;

    if (c != NULL && radio->tcp != NULL) {
        net_tcp_abort(radio->tcp, c);
    }
    if (was_started && radio->ops.stream_eof != NULL) {
        radio->ops.stream_eof(radio->ops_ctx, false);
    }
}

void net_radio_poll(NetRadio *radio, uint32_t now_ms)
{
    if (radio == NULL) {
        return;
    }

    if (radio->state == NET_RADIO_DNS) {
        if (radio->dns_pending) {
            radio->dns_pending = false;
            send_dns_query(radio, now_ms);
            return;
        }
        if ((uint32_t)(now_ms - radio->last_activity_ms) >=
            NET_RADIO_DNS_TIMEOUT_MS) {
            radio->dns_attempt++;
            if (radio->dns_attempt >= NET_RADIO_DNS_MAX_ATTEMPTS) {
                fail_radio(radio, "dns timeout");
                return;
            }
            send_dns_query(radio, now_ms);
        }
        return;
    }

    if (radio->state == NET_RADIO_CONNECTING) {
        if (radio->conn == NULL) {
            if (radio->connect_pending) {
                radio->connect_pending = false;
                try_connect(radio, now_ms);
                return;
            }
            if ((uint32_t)(now_ms - radio->connect_start_ms) >=
                NET_RADIO_CONNECT_TIMEOUT_MS) {
                fail_radio(radio, "tcp pool busy");
                return;
            }
            if ((uint32_t)(now_ms - radio->last_connect_try_ms) >=
                NET_RADIO_CONNECT_RETRY_MS) {
                try_connect(radio, now_ms);
            }
            return;
        }
        if ((uint32_t)(now_ms - radio->last_activity_ms) >=
            NET_RADIO_STALL_TIMEOUT_MS) {
            fail_radio(radio, "connect timeout");
        }
        return;
    }

    if ((radio->state == NET_RADIO_HTTP_HDR ||
         radio->state == NET_RADIO_STREAMING) &&
        radio->conn != NULL && radio->conn->state == NET_TCP_CLOSE_WAIT) {
        /* net_tcp does not notify the app of a peer FIN; detect it here. */
        if (radio->state == NET_RADIO_STREAMING && radio->stream_started &&
            (!radio->chunked || radio->chunk_state == RADIO_CHUNK_TRAILER)) {
            close_graceful_eof(radio, now_ms);
        } else if (radio->state == NET_RADIO_STREAMING && radio->chunked) {
            fail_radio(radio, "truncated chunk");
        } else {
            fail_radio(radio, "unexpected eof");
        }
        return;
    }

    if (radio->state == NET_RADIO_HTTP_HDR) {
        if ((uint32_t)(now_ms - radio->last_activity_ms) >=
            NET_RADIO_STALL_TIMEOUT_MS) {
            fail_radio(radio, "header timeout");
        }
        return;
    }

    if (radio->state == NET_RADIO_STREAMING) {
        if (radio->conn != NULL && radio->tcp != NULL &&
            radio->ops.stream_free != NULL) {
            if (radio->window_paused) {
                if (radio->ops.stream_free(radio->ops_ctx) >=
                    NET_RADIO_BACKPRESSURE_OPEN) {
                    radio->window_paused = false;
                    radio->window_wake_pending = true;
                    radio->window_wake_ms = now_ms;
                    radio->last_activity_ms = now_ms;
                    net_tcp_send_window_update(radio->tcp, radio->conn, now_ms);
                }
            } else if (radio->window_wake_pending &&
                       (uint32_t)(now_ms - radio->window_wake_ms) >=
                           NET_RADIO_WINDOW_WAKE_MS &&
                       radio->ops.stream_free(radio->ops_ctx) >=
                           NET_RADIO_BACKPRESSURE_OPEN) {
                /* Retry a lost window-update ACK without extending stall timeout. */
                radio->window_wake_ms = now_ms;
                net_tcp_send_window_update(radio->tcp, radio->conn, now_ms);
            }
        }
        if ((uint32_t)(now_ms - radio->last_activity_ms) >=
            NET_RADIO_STALL_TIMEOUT_MS) {
            fail_radio(radio, "stream stall timeout");
        }
    }
}

NetRadioState net_radio_state(const NetRadio *radio)
{
    if (radio == NULL) {
        return NET_RADIO_IDLE;
    }
    return radio->state;
}

const char *net_radio_state_name(NetRadioState state)
{
    switch (state) {
    case NET_RADIO_IDLE:
        return "IDLE";
    case NET_RADIO_DNS:
        return "DNS";
    case NET_RADIO_CONNECTING:
        return "CONNECTING";
    case NET_RADIO_HTTP_HDR:
        return "HTTP_HDR";
    case NET_RADIO_STREAMING:
        return "STREAMING";
    case NET_RADIO_ERROR:
        return "ERROR";
    default:
        return "UNKNOWN";
    }
}

void net_radio_get_info(const NetRadio *radio, NetRadioInfo *out)
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (radio == NULL) {
        return;
    }
    out->state = radio->state;
    out->codec = radio->codec;
    if (radio->codec == NET_RADIO_CODEC_WAV) {
        out->sample_rate = radio->wav_rate;
        out->channels = radio->wav_channels;
    } else if (radio->codec == NET_RADIO_CODEC_MP3) {
        out->sample_rate = radio->icy_sr;
        out->channels = 2U;
    }
    out->bitrate_kbps = radio->bitrate_kbps;
    out->icy_metaint = radio->icy_metaint;
    out->bytes_rx = radio->bytes_rx;
    copy_str(out->title, sizeof(out->title), radio->title);
    copy_str(out->station, sizeof(out->station), radio->station);
    copy_str(out->url, sizeof(out->url), radio->url);
    copy_str(out->last_error, sizeof(out->last_error), radio->last_error);
}
