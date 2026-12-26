#include "net_http.h"

#include <limits.h>
#include <string.h>

static const char k_continue_hdr[] = "HTTP/1.1 100 Continue\r\n\r\n";
static const char k_mime_json[] = "application/json";
static const char k_mime_html[] = "text/html; charset=utf-8";
static const char k_hex[] = "0123456789abcdef";

static char ascii_lower(char ch)
{
    if (ch >= 'A' && ch <= 'Z') {
        return (char)(ch - 'A' + 'a');
    }
    return ch;
}

static bool str_eq_ci_n(const char *a, const char *b, size_t n)
{
    size_t i;

    for (i = 0U; i < n; i++) {
        if (ascii_lower(a[i]) != ascii_lower(b[i])) {
            return false;
        }
    }
    return true;
}

static bool str_eq_ci(const char *a, size_t a_len, const char *b)
{
    size_t b_len = strlen(b);

    if (a_len != b_len) {
        return false;
    }
    return str_eq_ci_n(a, b, a_len);
}

static int hex_val(char ch)
{
    if (ch >= '0' && ch <= '9') {
        return (int)(ch - '0');
    }
    if (ch >= 'a' && ch <= 'f') {
        return 10 + (int)(ch - 'a');
    }
    if (ch >= 'A' && ch <= 'F') {
        return 10 + (int)(ch - 'A');
    }
    return -1;
}

static bool buf_append_bytes(char *dst, size_t cap, size_t *pos,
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

static bool buf_append_str(char *dst, size_t cap, size_t *pos, const char *s)
{
    return buf_append_bytes(dst, cap, pos, s, strlen(s));
}

static bool buf_append_u32(char *dst, size_t cap, size_t *pos, uint32_t value)
{
    char tmp[10];
    size_t n = 0U;

    if (value == 0U) {
        tmp[n++] = '0';
    } else {
        while (value > 0U) {
            tmp[n++] = (char)('0' + (value % 10U));
            value /= 10U;
        }
    }
    if (*pos + n >= cap) {
        return false;
    }
    while (n > 0U) {
        dst[*pos] = tmp[--n];
        (*pos)++;
    }
    dst[*pos] = '\0';
    return true;
}

static const char *status_reason(int status)
{
    switch (status) {
    case 200: return "OK";
    case 204: return "No Content";
    case 400: return "Bad Request";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 409: return "Conflict";
    case 411: return "Length Required";
    case 413: return "Payload Too Large";
    case 431: return "Request Header Fields Too Large";
    case 501: return "Not Implemented";
    case 503: return "Service Unavailable";
    case 507: return "Insufficient Storage";
    default:  return "Internal Server Error";
    }
}

static int normalize_status(int status)
{
    if (status < 100 || status > 599) {
        return 500;
    }
    return status;
}

static void record_status_stat(NetHttp *http, int status)
{
    if (status >= 200 && status < 300) {
        http->stats.responses_2xx++;
    } else if (status >= 400 && status < 500) {
        http->stats.responses_4xx++;
    } else if (status >= 500) {
        http->stats.responses_5xx++;
    }
}

static const char *find_crlf(const char *s, const char *end)
{
    while (s + 1 < end) {
        if (s[0] == '\r' && s[1] == '\n') {
            return s;
        }
        s++;
    }
    return NULL;
}

static size_t format_json_error(char *out, size_t cap, const char *msg)
{
    size_t pos = 0U;
    size_t esc_len;

    if (out == NULL || cap == 0U) {
        return 0U;
    }
    out[0] = '\0';
    if (!buf_append_str(out, cap, &pos, "{\"ok\":false,\"err\":\"")) {
        return 0U;
    }
    if (cap - pos > 2U) {
        esc_len = net_http_json_escape(out + pos, cap - pos - 2U,
                                       (msg != NULL && msg[0] != '\0') ? msg : "error");
        pos += esc_len;
    }
    if (!buf_append_str(out, cap, &pos, "\"}")) {
        return 0U;
    }
    return pos;
}

static size_t utf8_seq_len(const uint8_t *p)
{
    uint8_t b0 = p[0];

    if (b0 < 0x80U) {
        return 1U;
    }
    if (b0 >= 0xC2U && b0 <= 0xDFU) {
        if ((p[1] & 0xC0U) == 0x80U) {
            return 2U;
        }
        return 1U;
    }
    if (b0 >= 0xE0U && b0 <= 0xEFU) {
        if ((p[1] & 0xC0U) == 0x80U && (p[2] & 0xC0U) == 0x80U) {
            return 3U;
        }
        return 1U;
    }
    if (b0 >= 0xF0U && b0 <= 0xF4U) {
        if ((p[1] & 0xC0U) == 0x80U && (p[2] & 0xC0U) == 0x80U &&
            (p[3] & 0xC0U) == 0x80U) {
            return 4U;
        }
        return 1U;
    }
    return 1U;
}

size_t net_http_json_escape(char *dst, size_t dst_cap, const char *src)
{
    size_t out = 0U;
    const uint8_t *p = (const uint8_t *)src;

    if (dst == NULL || dst_cap == 0U) {
        return 0U;
    }
    if (src == NULL) {
        dst[0] = '\0';
        return 0U;
    }

    while (*p != 0U) {
        uint8_t ch = *p;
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
                esc[0] = '\\';
                esc[1] = 'u';
                esc[2] = '0';
                esc[3] = '0';
                esc[4] = k_hex[(ch >> 4) & 0x0FU];
                esc[5] = k_hex[ch & 0x0FU];
                elen = 6U;
                break;
            }
            if (out + elen >= dst_cap) {
                break;
            }
            memcpy(dst + out, esc, elen);
            out += elen;
            p++;
        } else if (ch >= 0x80U) {
            size_t slen = utf8_seq_len(p);
            if (out + slen >= dst_cap) {
                break;
            }
            memcpy(dst + out, p, slen);
            out += slen;
            p += slen;
        } else {
            if (out + 1U >= dst_cap) {
                break;
            }
            dst[out++] = (char)ch;
            p++;
        }
    }

    dst[out] = '\0';
    return out;
}

bool net_http_query_param(const char *query, const char *key, char *out, size_t cap)
{
    size_t key_len;
    const char *p;

    if (out != NULL && cap > 0U) {
        out[0] = '\0';
    }
    if (query == NULL || key == NULL || key[0] == '\0' || out == NULL || cap == 0U) {
        return false;
    }

    key_len = strlen(key);
    p = (*query == '?') ? (query + 1U) : query;

    while (*p != '\0') {
        const char *k_start = p;
        const char *eq = NULL;
        const char *amp = p;
        size_t k_len;

        while (*amp != '\0' && *amp != '&') {
            if (*amp == '=' && eq == NULL) {
                eq = amp;
            }
            amp++;
        }
        k_len = (eq != NULL) ? (size_t)(eq - k_start) : (size_t)(amp - k_start);

        if (k_len == key_len && memcmp(k_start, key, key_len) == 0) {
            const char *v = (eq != NULL) ? (eq + 1U) : amp;
            size_t w = 0U;

            while (v < amp) {
                char ch;
                if (*v == '+') {
                    ch = ' ';
                    v++;
                } else if (*v == '%' && (size_t)(amp - v) >= 3U) {
                    int hi = hex_val(v[1]);
                    int lo = hex_val(v[2]);
                    if (hi < 0 || lo < 0) {
                        out[0] = '\0';
                        return false;
                    }
                    ch = (char)((hi << 4) | lo);
                    v += 3U;
                } else {
                    ch = *v++;
                }
                if (w + 1U >= cap) {
                    out[w] = '\0';
                    return false;
                }
                out[w++] = ch;
            }
            out[w] = '\0';
            return true;
        }

        p = (*amp == '&') ? (amp + 1U) : amp;
    }

    return false;
}

static bool is_json_ws(char ch)
{
    return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n';
}

static const char *skip_json_ws(const char *p)
{
    while (is_json_ws(*p)) {
        p++;
    }
    return p;
}

static bool append_utf8_bmp(char *out, size_t cap, size_t *pos, uint32_t cp)
{
    if (cp == 0U) {
        return false;
    }
    if (cp <= 0x7FU) {
        if (*pos + 1U >= cap) {
            return false;
        }
        out[(*pos)++] = (char)cp;
        return true;
    }
    if (cp <= 0x7FFU) {
        if (*pos + 2U >= cap) {
            return false;
        }
        out[(*pos)++] = (char)(0xC0U | (cp >> 6));
        out[(*pos)++] = (char)(0x80U | (cp & 0x3FU));
        return true;
    }
    if (*pos + 3U >= cap) {
        return false;
    }
    out[(*pos)++] = (char)(0xE0U | (cp >> 12));
    out[(*pos)++] = (char)(0x80U | ((cp >> 6) & 0x3FU));
    out[(*pos)++] = (char)(0x80U | (cp & 0x3FU));
    return true;
}

static const char *parse_json_string(const char *p, char *out, size_t cap, bool *ok)
{
    size_t w = 0U;

    *ok = false;
    if (*p != '"') {
        return p;
    }
    p++;

    while (*p != '\0' && *p != '"') {
        uint8_t ch = (uint8_t)*p;
        if (ch < 0x20U) {
            return p;
        }
        if (ch == '\\') {
            char decoded;
            p++;
            switch (*p) {
            case '"':  decoded = '"';  p++; break;
            case '\\': decoded = '\\'; p++; break;
            case '/':  decoded = '/';  p++; break;
            case 'b':  decoded = '\b'; p++; break;
            case 'f':  decoded = '\f'; p++; break;
            case 'n':  decoded = '\n'; p++; break;
            case 'r':  decoded = '\r'; p++; break;
            case 't':  decoded = '\t'; p++; break;
            case 'u': {
                uint32_t cp = 0U;
                size_t i;
                p++;
                for (i = 0U; i < 4U; i++) {
                    int h = hex_val(p[i]);
                    if (h < 0) {
                        return p;
                    }
                    cp = (cp << 4) | (uint32_t)h;
                }
                p += 4U;
                if (out != NULL) {
                    if (!append_utf8_bmp(out, cap, &w, cp)) {
                        return p;
                    }
                }
                continue;
            }
            default:
                return p;
            }
            if (out != NULL) {
                if (w + 1U >= cap) {
                    return p;
                }
                out[w++] = decoded;
            }
        } else {
            if (out != NULL) {
                if (w + 1U >= cap) {
                    return p;
                }
                out[w++] = (char)ch;
            }
            p++;
        }
    }

    if (*p != '"') {
        return p;
    }
    if (out != NULL && cap > 0U) {
        out[w] = '\0';
    }
    *ok = true;
    return p + 1U;
}

static const char *skip_json_value(const char *p, bool *ok)
{
    uint32_t depth = 0U;

    *ok = false;
    p = skip_json_ws(p);
    if (*p == '"') {
        return parse_json_string(p, NULL, 0U, ok);
    }
    if (*p == '{' || *p == '[') {
        while (*p != '\0') {
            if (*p == '"') {
                bool sok = false;
                p = parse_json_string(p, NULL, 0U, &sok);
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
    while (*p != '\0' && *p != ',' && *p != '}' && !is_json_ws(*p)) {
        p++;
    }
    *ok = true;
    return p;
}

static const char *find_json_key_value(const char *json, const char *key)
{
    const char *p;
    char kbuf[64];

    if (json == NULL || key == NULL || key[0] == '\0') {
        return NULL;
    }
    p = skip_json_ws(json);
    if (*p != '{') {
        return NULL;
    }
    p = skip_json_ws(p + 1U);
    if (*p == '}') {
        return NULL;
    }

    while (*p != '\0') {
        bool ok = false;
        p = parse_json_string(p, kbuf, sizeof(kbuf), &ok);
        if (!ok) {
            return NULL;
        }
        p = skip_json_ws(p);
        if (*p != ':') {
            return NULL;
        }
        p = skip_json_ws(p + 1U);
        if (strcmp(kbuf, key) == 0) {
            return p;
        }
        p = skip_json_value(p, &ok);
        if (!ok) {
            return NULL;
        }
        p = skip_json_ws(p);
        if (*p == ',') {
            p = skip_json_ws(p + 1U);
            continue;
        }
        return NULL;
    }
    return NULL;
}

bool net_http_json_get_str(const char *json, const char *key, char *out, size_t cap)
{
    const char *val;
    bool ok = false;

    if (out != NULL && cap > 0U) {
        out[0] = '\0';
    }
    if (out == NULL || cap == 0U) {
        return false;
    }
    val = find_json_key_value(json, key);
    if (val == NULL || *val != '"') {
        return false;
    }
    (void)parse_json_string(val, out, cap, &ok);
    if (!ok) {
        out[0] = '\0';
    }
    return ok;
}

bool net_http_json_get_int(const char *json, const char *key, int32_t *out)
{
    const char *p;
    bool neg = false;
    uint32_t acc = 0U;
    uint32_t limit;
    size_t digits = 0U;

    if (out == NULL) {
        return false;
    }
    p = find_json_key_value(json, key);
    if (p == NULL) {
        return false;
    }
    if (*p == '-') {
        neg = true;
        p++;
    }
    limit = neg ? ((uint32_t)INT32_MAX + 1U) : (uint32_t)INT32_MAX;

    while (*p >= '0' && *p <= '9') {
        uint32_t d = (uint32_t)(*p - '0');
        if (acc > (limit - d) / 10U) {
            return false;
        }
        acc = acc * 10U + d;
        digits++;
        p++;
    }
    if (digits == 0U) {
        return false;
    }
    p = skip_json_ws(p);
    if (*p != ',' && *p != '}' && *p != '\0') {
        return false;
    }
    if (neg) {
        if (acc == ((uint32_t)INT32_MAX + 1U)) {
            *out = INT32_MIN;
        } else {
            *out = -(int32_t)acc;
        }
    } else {
        *out = (int32_t)acc;
    }
    return true;
}

static void reset_http_conn(NetHttpConn *hc)
{
    memset(hc, 0, sizeof(*hc));
    hc->state = NET_HTTP_CONN_IDLE;
    hc->pending_route = NET_HTTP_ROUTE_NONE;
}

static void start_response(NetHttp *http, NetHttpConn *hc, int status,
                           const char *mime, bool gzip,
                           const uint8_t *body, size_t body_len,
                           bool uses_json_scratch);
static void wake_json_waiters(NetHttp *http);

static void release_json_buf(NetHttp *http, NetHttpConn *hc)
{
    if (hc->uses_json_scratch) {
        hc->uses_json_scratch = false;
        if (http->json_owner == hc) {
            http->json_owner = NULL;
            wake_json_waiters(http);
        }
    }
}

static void abort_active_ota(NetHttp *http, NetHttpConn *hc)
{
    if (http->ota_conn == hc) {
        http->ota_conn = NULL;
        if (!hc->ota_finished) {
            hc->continue_pending = false;
            hc->ota_finished = true;
            http->stats.ota_aborts++;
            if (http->ops.ota_abort != NULL) {
                http->ops.ota_abort(http->app_ctx);
            }
        }
    }
}

static void abort_active_sd_upload(NetHttp *http, NetHttpConn *hc)
{
    bool need_abort = false;

    if (http->upload_conn == hc) {
        http->upload_conn = NULL;
        need_abort = true;
    }
    if (hc->state == NET_HTTP_CONN_RECV_UPLOAD) {
        hc->state = NET_HTTP_CONN_IDLE;
        need_abort = true;
    }
    if (need_abort && !hc->ota_finished) {
        hc->continue_pending = false;
        hc->ota_finished = true;
        if (http->ops.upload_abort != NULL) {
            http->ops.upload_abort(http->app_ctx);
        }
    }
}

static void pump_tx(NetHttp *http, NetHttpConn *hc)
{
    size_t chunk_len = 0U;
    size_t sent_len;
    size_t avail_hdr;
    size_t avail_body;
    size_t take;
    uint32_t now_ms;

    if (hc->tcp_conn == NULL || http->tcp == NULL) {
        return;
    }
    if (!net_tcp_can_send(hc->tcp_conn)) {
        return;
    }

    now_ms = http->tcp->last_now_ms;

    if (hc->continue_pending) {
        size_t clen = sizeof(k_continue_hdr) - 1U;
        if (net_tcp_send(http->tcp, hc->tcp_conn,
                         (const uint8_t *)k_continue_hdr, clen, now_ms)) {
            hc->continue_pending = false;
            http->stats.bytes_tx += (uint32_t)clen;
        }
        return;
    }

    if (hc->state == NET_HTTP_CONN_WS_AUDIO) {
        if (hc->hdr_off < hc->hdr_len) {
            take = hc->hdr_len - hc->hdr_off;
            if (take > NET_HTTP_TX_CHUNK_SIZE) {
                take = NET_HTTP_TX_CHUNK_SIZE;
            }
            if (net_tcp_send(http->tcp, hc->tcp_conn,
                             (const uint8_t *)(hc->resp_hdr + hc->hdr_off),
                             take, now_ms)) {
                hc->hdr_off += take;
                http->stats.bytes_tx += (uint32_t)take;
            }
        }
        return;
    }

    if (hc->state != NET_HTTP_CONN_SEND_RESP) {
        return;
    }

    if (hc->hdr_off >= hc->hdr_len && hc->body_off >= hc->body_len) {
        NetTcpConn *tc = hc->tcp_conn;
        hc->state = NET_HTTP_CONN_CLOSING;
        net_tcp_close(http->tcp, tc, now_ms);
        release_json_buf(http, hc);
        return;
    }

    avail_hdr = hc->hdr_len - hc->hdr_off;
    if (avail_hdr > 0U) {
        take = (avail_hdr > NET_HTTP_TX_CHUNK_SIZE)
               ? NET_HTTP_TX_CHUNK_SIZE
               : avail_hdr;
        memcpy(http->tx_chunk, hc->resp_hdr + hc->hdr_off, take);
        chunk_len += take;
    }

    avail_body = hc->body_len - hc->body_off;
    if (avail_body > 0U && chunk_len < NET_HTTP_TX_CHUNK_SIZE &&
        hc->body_ptr != NULL) {
        size_t room = NET_HTTP_TX_CHUNK_SIZE - chunk_len;
        take = (avail_body > room) ? room : avail_body;
        memcpy(http->tx_chunk + chunk_len, hc->body_ptr + hc->body_off, take);
        chunk_len += take;
    }

    if (chunk_len == 0U) {
        NetTcpConn *tc = hc->tcp_conn;
        hc->state = NET_HTTP_CONN_CLOSING;
        net_tcp_close(http->tcp, tc, now_ms);
        release_json_buf(http, hc);
        return;
    }

    if (!net_tcp_send(http->tcp, hc->tcp_conn, http->tx_chunk, chunk_len, now_ms)) {
        NetTcpConn *tc = hc->tcp_conn;
        hc->state = NET_HTTP_CONN_CLOSING;
        net_tcp_abort(http->tcp, tc);
        release_json_buf(http, hc);
        return;
    }

    sent_len = chunk_len;
    if (avail_hdr > 0U) {
        size_t adv = (avail_hdr > chunk_len) ? chunk_len : avail_hdr;
        hc->hdr_off += adv;
        chunk_len -= adv;
    }
    if (chunk_len > 0U) {
        hc->body_off += chunk_len;
    }
    http->stats.bytes_tx += (uint32_t)sent_len;

    if (hc->hdr_off >= hc->hdr_len && hc->body_off >= hc->body_len) {
        NetTcpConn *tc = hc->tcp_conn;
        hc->state = NET_HTTP_CONN_CLOSING;
        net_tcp_close(http->tcp, tc, now_ms);
        release_json_buf(http, hc);
    }
}

static void start_response(NetHttp *http, NetHttpConn *hc, int status,
                           const char *mime, bool gzip,
                           const uint8_t *body, size_t body_len,
                           bool uses_json_scratch)
{
    size_t pos = 0U;

    status = normalize_status(status);
    record_status_stat(http, status);

    hc->resp_hdr[0] = '\0';
    (void)buf_append_str(hc->resp_hdr, sizeof(hc->resp_hdr), &pos, "HTTP/1.1 ");
    (void)buf_append_u32(hc->resp_hdr, sizeof(hc->resp_hdr), &pos, (uint32_t)status);
    (void)buf_append_str(hc->resp_hdr, sizeof(hc->resp_hdr), &pos, " ");
    (void)buf_append_str(hc->resp_hdr, sizeof(hc->resp_hdr), &pos, status_reason(status));
    (void)buf_append_str(hc->resp_hdr, sizeof(hc->resp_hdr), &pos, "\r\n");

    if (mime != NULL) {
        (void)buf_append_str(hc->resp_hdr, sizeof(hc->resp_hdr), &pos, "Content-Type: ");
        (void)buf_append_str(hc->resp_hdr, sizeof(hc->resp_hdr), &pos, mime);
        (void)buf_append_str(hc->resp_hdr, sizeof(hc->resp_hdr), &pos, "\r\n");
    }
    if (gzip) {
        (void)buf_append_str(hc->resp_hdr, sizeof(hc->resp_hdr), &pos,
                             "Content-Encoding: gzip\r\n");
    }
    (void)buf_append_str(hc->resp_hdr, sizeof(hc->resp_hdr), &pos, "Content-Length: ");
    (void)buf_append_u32(hc->resp_hdr, sizeof(hc->resp_hdr), &pos, (uint32_t)body_len);
    (void)buf_append_str(hc->resp_hdr, sizeof(hc->resp_hdr), &pos,
                         gzip ? "\r\nCache-Control: no-cache\r\n"
                              : "\r\nCache-Control: no-store\r\n");
    (void)buf_append_str(hc->resp_hdr, sizeof(hc->resp_hdr), &pos,
                         "Connection: close\r\n\r\n");

    hc->hdr_len = pos;
    hc->hdr_off = 0U;
    hc->body_ptr = body;
    hc->body_len = body_len;
    hc->body_off = 0U;
    hc->uses_json_scratch = uses_json_scratch;
    hc->state = NET_HTTP_CONN_SEND_RESP;
    pump_tx(http, hc);
}

static void send_json_error(NetHttp *http, NetHttpConn *hc, int status, const char *msg)
{
    size_t len = format_json_error((char *)hc->buf, sizeof(hc->buf), msg);

    start_response(http, hc, status, k_mime_json, false,
                   hc->buf, len, false);
}

static bool run_post_json_route(NetHttp *http, NetHttpConn *hc,
                                int (*handler)(void *, const char *, size_t,
                                               char *, size_t),
                                int null_status, const char *null_msg,
                                const char *reject_msg,
                                int *out_status, size_t *out_len)
{
    int status;
    size_t len;

    if (handler == NULL) {
        http->json_owner = NULL;
        send_json_error(http, hc, null_status, null_msg);
        wake_json_waiters(http);
        return false;
    }
    hc->buf[hc->buf_len] = '\0';
    status = normalize_status(handler(http->app_ctx,
                                      (const char *)hc->buf,
                                      hc->buf_len,
                                      http->json_scratch,
                                      sizeof(http->json_scratch)));
    http->json_scratch[sizeof(http->json_scratch) - 1U] = '\0';
    len = strlen(http->json_scratch);
    if (len == 0U) {
        http->json_owner = NULL;
        send_json_error(http, hc, (status >= 400) ? status : 500,
                        (status >= 400) ? reject_msg : "empty response");
        wake_json_waiters(http);
        return false;
    }
    *out_status = status;
    *out_len = len;
    return true;
}

static void execute_json_route(NetHttp *http, NetHttpConn *hc, NetHttpRoute route)
{
    size_t len = 0U;
    int status = 200;

    if (http->json_owner != NULL) {
        hc->pending_route = route;
        hc->state = NET_HTTP_CONN_WAIT_TX_BUF;
        return;
    }

    http->json_owner = hc;
    hc->pending_route = NET_HTTP_ROUTE_NONE;
    http->json_scratch[0] = '\0';

    switch (route) {
    case NET_HTTP_ROUTE_STATUS:
        if (http->ops.build_status_json == NULL) {
            http->json_owner = NULL;
            send_json_error(http, hc, 500, "handler unavailable");
            wake_json_waiters(http);
            return;
        }
        len = http->ops.build_status_json(http->app_ctx, http->json_scratch,
                                          sizeof(http->json_scratch));
        break;
    case NET_HTTP_ROUTE_TRACKS:
        if (http->ops.build_tracks_json == NULL) {
            http->json_owner = NULL;
            send_json_error(http, hc, 500, "handler unavailable");
            wake_json_waiters(http);
            return;
        }
        len = http->ops.build_tracks_json(http->app_ctx, hc->query,
                                          http->json_scratch,
                                          sizeof(http->json_scratch));
        break;
    case NET_HTTP_ROUTE_STATS:
        if (http->ops.build_stats_json == NULL) {
            http->json_owner = NULL;
            send_json_error(http, hc, 500, "handler unavailable");
            wake_json_waiters(http);
            return;
        }
        len = http->ops.build_stats_json(http->app_ctx, http->json_scratch,
                                         sizeof(http->json_scratch));
        break;
    case NET_HTTP_ROUTE_OTA_STATUS:
        if (http->ops.build_ota_status_json == NULL) {
            http->json_owner = NULL;
            send_json_error(http, hc, 500, "handler unavailable");
            wake_json_waiters(http);
            return;
        }
        len = http->ops.build_ota_status_json(http->app_ctx, http->json_scratch,
                                              sizeof(http->json_scratch));
        break;
    case NET_HTTP_ROUTE_CONTROL:
        if (!run_post_json_route(http, hc, http->ops.handle_control,
                                 500, "handler unavailable",
                                 "control rejected", &status, &len)) {
            return;
        }
        break;
    case NET_HTTP_ROUTE_CONSOLE_GET:
        if (http->ops.build_console_json == NULL) {
            http->json_owner = NULL;
            send_json_error(http, hc, 501, "not implemented");
            wake_json_waiters(http);
            return;
        }
        len = http->ops.build_console_json(http->app_ctx, hc->query,
                                           http->json_scratch,
                                           sizeof(http->json_scratch));
        break;
    case NET_HTTP_ROUTE_CONSOLE_POST:
        if (!run_post_json_route(http, hc, http->ops.handle_console,
                                 501, "not implemented",
                                 "request rejected", &status, &len)) {
            return;
        }
        break;
    case NET_HTTP_ROUTE_TIME_GET:
        if (http->ops.build_time_json == NULL) {
            http->json_owner = NULL;
            send_json_error(http, hc, 501, "not implemented");
            wake_json_waiters(http);
            return;
        }
        len = http->ops.build_time_json(http->app_ctx, http->json_scratch,
                                        sizeof(http->json_scratch));
        break;
    case NET_HTTP_ROUTE_TIME_POST:
        if (!run_post_json_route(http, hc, http->ops.handle_time,
                                 501, "not implemented",
                                 "request rejected", &status, &len)) {
            return;
        }
        break;
    case NET_HTTP_ROUTE_ALARM_GET:
        if (http->ops.build_alarm_json == NULL) {
            http->json_owner = NULL;
            send_json_error(http, hc, 501, "not implemented");
            wake_json_waiters(http);
            return;
        }
        len = http->ops.build_alarm_json(http->app_ctx, http->json_scratch,
                                         sizeof(http->json_scratch));
        break;
    case NET_HTTP_ROUTE_ALARM_POST:
        if (!run_post_json_route(http, hc, http->ops.handle_alarm,
                                 501, "not implemented",
                                 "request rejected", &status, &len)) {
            return;
        }
        break;
    case NET_HTTP_ROUTE_STREAM_GET:
        if (http->ops.build_stream_json == NULL) {
            http->json_owner = NULL;
            send_json_error(http, hc, 501, "not implemented");
            wake_json_waiters(http);
            return;
        }
        len = http->ops.build_stream_json(http->app_ctx, http->json_scratch,
                                          sizeof(http->json_scratch));
        break;
    case NET_HTTP_ROUTE_STREAM_POST:
        if (!run_post_json_route(http, hc, http->ops.handle_stream,
                                 501, "not implemented",
                                 "request rejected", &status, &len)) {
            return;
        }
        break;
    case NET_HTTP_ROUTE_SD_GET:
        if (http->ops.build_sd_json == NULL) {
            http->json_owner = NULL;
            send_json_error(http, hc, 501, "not implemented");
            wake_json_waiters(http);
            return;
        }
        len = http->ops.build_sd_json(http->app_ctx, http->json_scratch,
                                      sizeof(http->json_scratch));
        break;
    case NET_HTTP_ROUTE_SD_DELETE:
        if (!run_post_json_route(http, hc, http->ops.handle_sd_delete,
                                 501, "not implemented",
                                 "request rejected", &status, &len)) {
            return;
        }
        break;
    default:
        http->json_owner = NULL;
        send_json_error(http, hc, 500, "internal error");
        wake_json_waiters(http);
        return;
    }

    if (len == 0U || len >= sizeof(http->json_scratch)) {
        http->json_owner = NULL;
        send_json_error(http, hc, 500, "response error");
        wake_json_waiters(http);
        return;
    }

    start_response(http, hc, status, k_mime_json, false,
                   (const uint8_t *)http->json_scratch, len, true);
}

static void wake_json_waiters(NetHttp *http)
{
    size_t i;

    if (http->json_owner != NULL) {
        return;
    }
    for (i = 0U; i < NET_HTTP_MAX_CONNS; i++) {
        NetHttpConn *w = &http->conns[i];
        if (w->state == NET_HTTP_CONN_WAIT_TX_BUF && w->tcp_conn != NULL) {
            execute_json_route(http, w, w->pending_route);
            return;
        }
    }
}

static void finish_stream_upload(NetHttp *http, NetHttpConn *hc, bool is_sd_upload)
{
    int (*finish_fn)(void *, char *, size_t);
    int status;
    size_t len;
    char *resp_buf;
    size_t resp_cap;
    bool use_shared = false;

    hc->continue_pending = false;
    hc->ota_finished = true;
    if (is_sd_upload) {
        if (http->upload_conn == hc) {
            http->upload_conn = NULL;
        }
        finish_fn = http->ops.upload_finish;
    } else {
        if (http->ota_conn == hc) {
            http->ota_conn = NULL;
        }
        http->stats.ota_uploads++;
        finish_fn = http->ops.ota_finish;
    }

    if (finish_fn == NULL) {
        send_json_error(http, hc, is_sd_upload ? 501 : 500,
                        is_sd_upload ? "not implemented" : "ota unavailable");
        return;
    }

    if (http->json_owner == NULL) {
        http->json_owner = hc;
        resp_buf = http->json_scratch;
        resp_cap = sizeof(http->json_scratch);
        use_shared = true;
    } else {
        resp_buf = (char *)hc->buf;
        resp_cap = sizeof(hc->buf);
    }

    resp_buf[0] = '\0';
    status = normalize_status(finish_fn(http->app_ctx, resp_buf, resp_cap));
    resp_buf[resp_cap - 1U] = '\0';
    len = strlen(resp_buf);
    if (len == 0U || len >= resp_cap) {
        if (use_shared) {
            http->json_owner = NULL;
        }
        send_json_error(http, hc, (status >= 400) ? status : 500,
                        (status >= 400)
                        ? (is_sd_upload ? "upload finish failed" : "ota finish failed")
                        : "empty response");
        if (use_shared) {
            wake_json_waiters(http);
        }
        return;
    }

    start_response(http, hc, status, k_mime_json, false,
                   (const uint8_t *)resp_buf, len, use_shared);
}

static void feed_stream_bytes(NetHttp *http, NetHttpConn *hc, bool is_sd_upload,
                              const uint8_t *data, size_t len)
{
    NetHttpConnState expected = is_sd_upload
                                ? NET_HTTP_CONN_RECV_UPLOAD
                                : NET_HTTP_CONN_RECV_OTA;
    int (*write_fn)(void *, const uint8_t *, size_t, char *, size_t);
    uint32_t remaining;
    size_t take;
    char err_msg[96];
    int status;

    if (hc->state != expected || len == 0U) {
        return;
    }
    remaining = hc->content_length - hc->ota_received;
    take = (len > remaining) ? (size_t)remaining : len;
    if (take == 0U) {
        return;
    }

    write_fn = is_sd_upload ? http->ops.upload_write : http->ops.ota_write;
    if (write_fn == NULL) {
        if (is_sd_upload) {
            abort_active_sd_upload(http, hc);
            send_json_error(http, hc, 501, "not implemented");
        } else {
            abort_active_ota(http, hc);
            send_json_error(http, hc, 500, "ota unavailable");
        }
        return;
    }

    err_msg[0] = '\0';
    status = normalize_status(write_fn(http->app_ctx, data, take,
                                       err_msg, sizeof(err_msg)));
    if (status < 200 || status >= 300) {
        hc->continue_pending = false;
        if (is_sd_upload) {
            abort_active_sd_upload(http, hc);
        } else {
            abort_active_ota(http, hc);
        }
        send_json_error(http, hc, (status >= 400) ? status : 500, err_msg);
        return;
    }

    hc->ota_received += (uint32_t)take;
    if (hc->ota_received >= hc->content_length) {
        finish_stream_upload(http, hc, is_sd_upload);
    }
}

static void feed_body_bytes(NetHttp *http, NetHttpConn *hc,
                            const uint8_t *data, size_t len)
{
    size_t remaining;
    size_t take;

    if (hc->state != NET_HTTP_CONN_RECV_BODY) {
        return;
    }
    remaining = (size_t)hc->content_length - hc->buf_len;
    take = (len > remaining) ? remaining : len;
    if (take > 0U) {
        memcpy(hc->buf + hc->buf_len, data, take);
        hc->buf_len += take;
    }
    if (hc->buf_len >= (size_t)hc->content_length) {
        execute_json_route(http, hc, hc->pending_route);
    }
}

static void begin_json_post(NetHttp *http, NetHttpConn *hc, NetHttpRoute route,
                            const uint8_t *tail1, size_t tail1_len,
                            const uint8_t *tail2, size_t tail2_len)
{
    if (!hc->has_content_length) {
        send_json_error(http, hc, 411, "missing content-length");
        return;
    }
    if (hc->content_length > NET_HTTP_MAX_BODY_LEN) {
        send_json_error(http, hc, 413, "body too large");
        return;
    }
    hc->pending_route = route;
    hc->buf_len = 0U;
    hc->state = NET_HTTP_CONN_RECV_BODY;
    if (tail1_len > 0U) {
        size_t mv = (tail1_len > (size_t)hc->content_length)
                    ? (size_t)hc->content_length
                    : tail1_len;
        memmove(hc->buf, tail1, mv);
        hc->buf_len = mv;
    }
    if (hc->buf_len >= (size_t)hc->content_length) {
        execute_json_route(http, hc, route);
    } else if (tail2_len > 0U) {
        feed_body_bytes(http, hc, tail2, tail2_len);
    }
}

static bool parse_u32_strict(const char *s, size_t len, uint32_t *out)
{
    uint32_t acc = 0U;
    size_t i;

    if (len == 0U) {
        return false;
    }
    for (i = 0U; i < len; i++) {
        uint32_t d;
        if (s[i] < '0' || s[i] > '9') {
            return false;
        }
        d = (uint32_t)(s[i] - '0');
        if (acc > (UINT32_MAX - d) / 10U) {
            return false;
        }
        acc = acc * 10U + d;
    }
    *out = acc;
    return true;
}

static bool parse_headers(NetHttpConn *hc, size_t hdr_end, int *err_status,
                          const char **err_msg)
{
    const char *cur = (const char *)hc->buf;
    const char *end = cur + hdr_end;
    const char *line_end;
    const char *sp1;
    const char *sp2;
    const char *target;
    size_t target_len;
    const char *qmark;
    size_t path_len;
    size_t method_len;

    hc->has_content_length = false;
    hc->expect_continue = false;
    hc->content_length = 0U;
    hc->method[0] = '\0';
    hc->path[0] = '\0';
    hc->query[0] = '\0';

    /* Request line: METHOD SP TARGET SP HTTP/1.x CRLF */
    line_end = find_crlf(cur, end);
    if (line_end == NULL) {
        *err_status = 400;
        *err_msg = "bad request line";
        return false;
    }

    sp1 = (const char *)memchr(cur, ' ', (size_t)(line_end - cur));
    if (sp1 == NULL || sp1 == cur) {
        *err_status = 400;
        *err_msg = "bad request line";
        return false;
    }
    sp2 = (const char *)memchr(sp1 + 1U, ' ', (size_t)(line_end - (sp1 + 1U)));
    if (sp2 == NULL || sp2 == sp1 + 1U) {
        *err_status = 400;
        *err_msg = "bad request line";
        return false;
    }
    if ((size_t)(line_end - (sp2 + 1U)) < 7U ||
        memcmp(sp2 + 1U, "HTTP/1.", 7U) != 0) {
        *err_status = 400;
        *err_msg = "unsupported http version";
        return false;
    }

    method_len = (size_t)(sp1 - cur);
    if (method_len >= sizeof(hc->method)) {
        *err_status = 400;
        *err_msg = "method too long";
        return false;
    }
    memcpy(hc->method, cur, method_len);
    hc->method[method_len] = '\0';

    target = sp1 + 1U;
    target_len = (size_t)(sp2 - target);
    qmark = (const char *)memchr(target, '?', target_len);
    if (qmark != NULL) {
        size_t qlen = (size_t)((target + target_len) - (qmark + 1U));
        path_len = (size_t)(qmark - target);
        if (path_len == (sizeof("/api/upload") - 1U) &&
            memcmp(target, "/api/upload", sizeof("/api/upload") - 1U) == 0) {
            /* Keep raw query in hc->buf so long UTF-8 paths need no extra conn buffer. */
            hc->query[0] = '\0';
        } else {
            if (qlen >= sizeof(hc->query)) {
                *err_status = 400;
                *err_msg = "query too long";
                return false;
            }
            memcpy(hc->query, qmark + 1U, qlen);
            hc->query[qlen] = '\0';
        }
    } else {
        path_len = target_len;
    }
    if (path_len == 0U || path_len >= sizeof(hc->path)) {
        *err_status = 404;
        *err_msg = "not found";
        return false;
    }
    memcpy(hc->path, target, path_len);
    hc->path[path_len] = '\0';

    /* Parse header fields. */
    cur = line_end + 2U;
    while (cur + 1 < end) {
        const char *colon;
        const char *val;
        size_t name_len;
        size_t val_len;

        if (cur[0] == '\r' && cur[1] == '\n') {
            break;
        }
        line_end = find_crlf(cur, end);
        if (line_end == NULL) {
            break;
        }
        colon = (const char *)memchr(cur, ':', (size_t)(line_end - cur));
        if (colon == NULL) {
            *err_status = 400;
            *err_msg = "bad header";
            return false;
        }
        name_len = (size_t)(colon - cur);
        val = colon + 1U;
        while (val < line_end && (*val == ' ' || *val == '\t')) {
            val++;
        }
        val_len = (size_t)(line_end - val);
        while (val_len > 0U && (val[val_len - 1U] == ' ' || val[val_len - 1U] == '\t')) {
            val_len--;
        }

        if (str_eq_ci(cur, name_len, "Content-Length")) {
            if (!parse_u32_strict(val, val_len, &hc->content_length)) {
                *err_status = 400;
                *err_msg = "bad content-length";
                return false;
            }
            hc->has_content_length = true;
        } else if (str_eq_ci(cur, name_len, "Expect")) {
            if (str_eq_ci(val, val_len, "100-continue")) {
                hc->expect_continue = true;
            }
        }
        cur = line_end + 2U;
    }

    return true;
}

typedef struct {
    NetHttp *http;
    NetHttpConn *hc;
    bool closed;
} WsFeedCtx;

static void close_ws_audio_conn(NetHttp *http, NetHttpConn *hc,
                                uint16_t close_code, uint32_t now_ms)
{
    NetTcpConn *tc;

    if (http == NULL || hc == NULL || hc->state != NET_HTTP_CONN_WS_AUDIO) {
        return;
    }
    tc = hc->tcp_conn;
    if (http->ws_conn == hc) {
        http->ws_conn = NULL;
    }
    hc->state = NET_HTTP_CONN_CLOSING;
    hc->hdr_len = 0U;
    hc->hdr_off = 0U;

    if (tc != NULL && http->tcp != NULL) {
        uint8_t close_payload[2];
        uint8_t frame[4];
        size_t flen;

        close_payload[0] = (uint8_t)((close_code >> 8) & 0xFFU);
        close_payload[1] = (uint8_t)(close_code & 0xFFU);
        flen = net_ws_build_frame(frame, sizeof(frame), NET_WS_OP_CLOSE,
                                  close_payload, sizeof(close_payload));
        if (flen > 0U && net_tcp_can_send(tc)) {
            if (net_tcp_send(http->tcp, tc, frame, flen, now_ms)) {
                http->stats.bytes_tx += (uint32_t)flen;
            }
        }
        net_tcp_close(http->tcp, tc, now_ms);
    }

    if (http->ops.ws_audio_close != NULL) {
        http->ops.ws_audio_close(http->app_ctx);
    }
}

static bool ws_feed_active(WsFeedCtx *fc)
{
    if (fc->closed || fc->http->ws_conn != fc->hc ||
        fc->hc->state != NET_HTTP_CONN_WS_AUDIO) {
        fc->closed = true;
        return false;
    }
    return true;
}

static void ws_cb_text(void *ctx, const char *text, size_t len)
{
    WsFeedCtx *fc = (WsFeedCtx *)ctx;
    if (ws_feed_active(fc) && fc->http->ops.ws_audio_text != NULL) {
        fc->http->ops.ws_audio_text(fc->http->app_ctx, text, len);
    }
}

static void ws_cb_pcm(void *ctx, const int16_t *pcm, uint32_t frames)
{
    WsFeedCtx *fc = (WsFeedCtx *)ctx;
    if (ws_feed_active(fc) && fc->http->ops.ws_audio_pcm != NULL) {
        fc->http->ops.ws_audio_pcm(fc->http->app_ctx, pcm, frames);
    }
}

static void ws_cb_ping(void *ctx, const uint8_t *payload, size_t len)
{
    WsFeedCtx *fc = (WsFeedCtx *)ctx;
    uint8_t frame[4U + NET_WS_CTRL_MAX];
    size_t flen;
    uint32_t now_ms;

    if (!ws_feed_active(fc) || fc->hc->tcp_conn == NULL || fc->http->tcp == NULL) {
        return;
    }
    if (!net_tcp_can_send(fc->hc->tcp_conn)) {
        return;
    }
    flen = net_ws_build_frame(frame, sizeof(frame), NET_WS_OP_PONG, payload, len);
    if (flen == 0U) {
        return;
    }
    now_ms = fc->http->tcp->last_now_ms;
    if (net_tcp_send(fc->http->tcp, fc->hc->tcp_conn, frame, flen, now_ms)) {
        fc->http->stats.bytes_tx += (uint32_t)flen;
    }
}

static void ws_cb_close(void *ctx, uint16_t code)
{
    WsFeedCtx *fc = (WsFeedCtx *)ctx;
    uint32_t now_ms = (fc->http->tcp != NULL) ? fc->http->tcp->last_now_ms : 0U;

    (void)code;
    if (!ws_feed_active(fc)) {
        return;
    }
    fc->closed = true;
    close_ws_audio_conn(fc->http, fc->hc, 1000U, now_ms);
}

static const NetWsCallbacks k_ws_cbs = {
    ws_cb_text,
    ws_cb_pcm,
    ws_cb_ping,
    ws_cb_close
};

static void feed_ws_bytes(NetHttp *http, NetHttpConn *hc,
                          const uint8_t *data, size_t len)
{
    WsFeedCtx fc;

    if (hc->state != NET_HTTP_CONN_WS_AUDIO || http->ws_conn != hc || len == 0U) {
        return;
    }
    fc.http = http;
    fc.hc = hc;
    fc.closed = false;
    if (!net_ws_feed(&http->ws_parser, data, len, &k_ws_cbs, &fc) &&
        !fc.closed && http->ws_conn == hc && hc->state == NET_HTTP_CONN_WS_AUDIO) {
        uint32_t now_ms = (http->tcp != NULL) ? http->tcp->last_now_ms : 0U;
        close_ws_audio_conn(http, hc, 1002U, now_ms);
    }
}

static bool header_value_has_token_ci(const char *val, size_t val_len,
                                      const char *token)
{
    const char *p = val;
    const char *end = val + val_len;

    while (p < end) {
        const char *comma;
        const char *t_end;

        while (p < end && (*p == ' ' || *p == '\t' || *p == ',')) {
            p++;
        }
        comma = p;
        while (comma < end && *comma != ',') {
            comma++;
        }
        t_end = comma;
        while (t_end > p && (t_end[-1] == ' ' || t_end[-1] == '\t')) {
            t_end--;
        }
        if (str_eq_ci(p, (size_t)(t_end - p), token)) {
            return true;
        }
        p = comma;
    }
    return false;
}

static bool extract_ws_upgrade_headers(const NetHttpConn *hc, size_t hdr_end,
                                       char *ws_key, size_t ws_key_cap)
{
    const char *cur = (const char *)hc->buf;
    const char *end = cur + hdr_end;
    const char *line_end = find_crlf(cur, end);
    bool has_upgrade = false;
    bool has_conn_upgrade = false;
    bool has_key = false;

    ws_key[0] = '\0';
    if (line_end == NULL) {
        return false;
    }
    cur = line_end + 2U;
    while (cur + 1 < end) {
        const char *colon;
        const char *val;
        size_t name_len;
        size_t val_len;

        if (cur[0] == '\r' && cur[1] == '\n') {
            break;
        }
        line_end = find_crlf(cur, end);
        if (line_end == NULL) {
            break;
        }
        colon = (const char *)memchr(cur, ':', (size_t)(line_end - cur));
        if (colon == NULL) {
            return false;
        }
        name_len = (size_t)(colon - cur);
        val = colon + 1U;
        while (val < line_end && (*val == ' ' || *val == '\t')) {
            val++;
        }
        val_len = (size_t)(line_end - val);
        while (val_len > 0U && (val[val_len - 1U] == ' ' || val[val_len - 1U] == '\t')) {
            val_len--;
        }

        if (str_eq_ci(cur, name_len, "Upgrade")) {
            has_upgrade = str_eq_ci(val, val_len, "websocket");
        } else if (str_eq_ci(cur, name_len, "Connection")) {
            if (header_value_has_token_ci(val, val_len, "upgrade")) {
                has_conn_upgrade = true;
            }
        } else if (str_eq_ci(cur, name_len, "Sec-WebSocket-Key")) {
            if (val_len > 0U && val_len < ws_key_cap) {
                memcpy(ws_key, val, val_len);
                ws_key[val_len] = '\0';
                has_key = true;
            }
        }
        cur = line_end + 2U;
    }
    return has_upgrade && has_conn_upgrade && has_key;
}

static void handle_ws_upgrade(NetHttp *http, NetHttpConn *hc, size_t hdr_end,
                              const uint8_t *tail1, size_t tail1_len,
                              const uint8_t *tail2, size_t tail2_len)
{
    char ws_key[65];
    char accept[NET_WS_ACCEPT_LEN];
    int accept_status = 409;
    size_t pos = 0U;
    uint32_t now_ms = (http->tcp != NULL) ? http->tcp->last_now_ms : 0U;

    if (!extract_ws_upgrade_headers(hc, hdr_end, ws_key, sizeof(ws_key)) ||
        !net_ws_compute_accept(ws_key, accept)) {
        send_json_error(http, hc, 400, "bad websocket upgrade");
        return;
    }
    if (http->ota_conn != NULL) {
        send_json_error(http, hc, 409, "ota busy");
        return;
    }
    if (http->upload_conn != NULL) {
        send_json_error(http, hc, 409, "sd upload active");
        return;
    }
    if (http->ops.ws_audio_accept == NULL) {
        send_json_error(http, hc, 501, "not implemented");
        return;
    }
    if (http->ws_conn != NULL) {
        close_ws_audio_conn(http, http->ws_conn, 1000U, now_ms);
    }
    if (!http->ops.ws_audio_accept(http->app_ctx, &accept_status)) {
        if (accept_status < 400 || accept_status > 599) {
            accept_status = 409;
        }
        send_json_error(http, hc, accept_status, "ws rejected");
        return;
    }

    hc->resp_hdr[0] = '\0';
    (void)buf_append_str(hc->resp_hdr, sizeof(hc->resp_hdr), &pos,
                         "HTTP/1.1 101 Switching Protocols\r\n"
                         "Upgrade: websocket\r\n"
                         "Connection: Upgrade\r\n"
                         "Sec-WebSocket-Accept: ");
    (void)buf_append_str(hc->resp_hdr, sizeof(hc->resp_hdr), &pos, accept);
    (void)buf_append_str(hc->resp_hdr, sizeof(hc->resp_hdr), &pos, "\r\n\r\n");

    hc->hdr_len = pos;
    hc->hdr_off = 0U;
    hc->body_ptr = NULL;
    hc->body_len = 0U;
    hc->body_off = 0U;
    hc->state = NET_HTTP_CONN_WS_AUDIO;
    http->ws_conn = hc;
    net_ws_init(&http->ws_parser);
    if (hc->tcp_conn != NULL) {
        hc->tcp_conn->idle_timeout_ms = NET_HTTP_WS_IDLE_MS;
    }
    pump_tx(http, hc);

    if (tail1_len > 0U) {
        feed_ws_bytes(http, hc, tail1, tail1_len);
    }
    if (http->ws_conn == hc && hc->state == NET_HTTP_CONN_WS_AUDIO &&
        tail2_len > 0U) {
        feed_ws_bytes(http, hc, tail2, tail2_len);
    }
}

static void extract_raw_query(const NetHttpConn *hc, size_t hdr_end,
                              const char **query_out, size_t *len_out)
{
    const char *cur = (const char *)hc->buf;
    const char *end = cur + hdr_end;
    const char *line_end = find_crlf(cur, end);
    const char *sp1;
    const char *sp2;
    const char *qmark;

    *query_out = "";
    *len_out = 0U;
    if (line_end == NULL) {
        return;
    }
    sp1 = (const char *)memchr(cur, ' ', (size_t)(line_end - cur));
    if (sp1 == NULL) {
        return;
    }
    sp2 = (const char *)memchr(sp1 + 1U, ' ', (size_t)(line_end - (sp1 + 1U)));
    if (sp2 == NULL) {
        return;
    }
    qmark = (const char *)memchr(sp1 + 1U, '?', (size_t)(sp2 - (sp1 + 1U)));
    if (qmark == NULL) {
        return;
    }
    *query_out = qmark + 1U;
    *len_out = (size_t)(sp2 - (qmark + 1U));
}

static void dispatch_request(NetHttp *http, NetHttpConn *hc, size_t hdr_end,
                             const uint8_t *tail1, size_t tail1_len,
                             const uint8_t *tail2, size_t tail2_len)
{
    bool is_get = (strcmp(hc->method, "GET") == 0);
    bool is_post = (strcmp(hc->method, "POST") == 0);

    http->stats.requests++;

    if (strcmp(hc->path, "/") == 0 || strcmp(hc->path, "/index.html") == 0) {
        if (!is_get) {
            send_json_error(http, hc, 405, "method not allowed");
            return;
        }
        if (http->webui_gz == NULL || http->webui_len == 0U) {
            send_json_error(http, hc, 404, "webui missing");
            return;
        }
        start_response(http, hc, 200, k_mime_html, true,
                       http->webui_gz, http->webui_len, false);
        return;
    }

    if (strcmp(hc->path, "/favicon.ico") == 0) {
        if (!is_get) {
            send_json_error(http, hc, 405, "method not allowed");
            return;
        }
        start_response(http, hc, 204, NULL, false, NULL, 0U, false);
        return;
    }

    if (strcmp(hc->path, "/api/status") == 0) {
        if (!is_get) {
            send_json_error(http, hc, 405, "method not allowed");
            return;
        }
        execute_json_route(http, hc, NET_HTTP_ROUTE_STATUS);
        return;
    }

    if (strcmp(hc->path, "/api/tracks") == 0) {
        if (!is_get) {
            send_json_error(http, hc, 405, "method not allowed");
            return;
        }
        execute_json_route(http, hc, NET_HTTP_ROUTE_TRACKS);
        return;
    }

    if (strcmp(hc->path, "/api/stats") == 0) {
        if (!is_get) {
            send_json_error(http, hc, 405, "method not allowed");
            return;
        }
        execute_json_route(http, hc, NET_HTTP_ROUTE_STATS);
        return;
    }

    if (strcmp(hc->path, "/api/ota/status") == 0) {
        if (!is_get) {
            send_json_error(http, hc, 405, "method not allowed");
            return;
        }
        execute_json_route(http, hc, NET_HTTP_ROUTE_OTA_STATUS);
        return;
    }

    if (strcmp(hc->path, "/api/control") == 0) {
        if (!is_post) {
            send_json_error(http, hc, 405, "method not allowed");
            return;
        }
        begin_json_post(http, hc, NET_HTTP_ROUTE_CONTROL,
                        tail1, tail1_len, tail2, tail2_len);
        return;
    }

    if (strcmp(hc->path, "/api/console") == 0) {
        if (is_get) {
            execute_json_route(http, hc, NET_HTTP_ROUTE_CONSOLE_GET);
        } else if (is_post) {
            begin_json_post(http, hc, NET_HTTP_ROUTE_CONSOLE_POST,
                            tail1, tail1_len, tail2, tail2_len);
        } else {
            send_json_error(http, hc, 405, "method not allowed");
        }
        return;
    }

    if (strcmp(hc->path, "/api/time") == 0) {
        if (is_get) {
            execute_json_route(http, hc, NET_HTTP_ROUTE_TIME_GET);
        } else if (is_post) {
            begin_json_post(http, hc, NET_HTTP_ROUTE_TIME_POST,
                            tail1, tail1_len, tail2, tail2_len);
        } else {
            send_json_error(http, hc, 405, "method not allowed");
        }
        return;
    }

    if (strcmp(hc->path, "/api/alarm") == 0) {
        if (is_get) {
            execute_json_route(http, hc, NET_HTTP_ROUTE_ALARM_GET);
        } else if (is_post) {
            begin_json_post(http, hc, NET_HTTP_ROUTE_ALARM_POST,
                            tail1, tail1_len, tail2, tail2_len);
        } else {
            send_json_error(http, hc, 405, "method not allowed");
        }
        return;
    }

    if (strcmp(hc->path, "/api/stream") == 0) {
        if (is_get) {
            execute_json_route(http, hc, NET_HTTP_ROUTE_STREAM_GET);
        } else if (is_post) {
            begin_json_post(http, hc, NET_HTTP_ROUTE_STREAM_POST,
                            tail1, tail1_len, tail2, tail2_len);
        } else {
            send_json_error(http, hc, 405, "method not allowed");
        }
        return;
    }

    if (strcmp(hc->path, "/api/sd") == 0) {
        if (!is_get) {
            send_json_error(http, hc, 405, "method not allowed");
            return;
        }
        execute_json_route(http, hc, NET_HTTP_ROUTE_SD_GET);
        return;
    }

    if (strcmp(hc->path, "/api/sd/delete") == 0) {
        if (!is_post) {
            send_json_error(http, hc, 405, "method not allowed");
            return;
        }
        begin_json_post(http, hc, NET_HTTP_ROUTE_SD_DELETE,
                        tail1, tail1_len, tail2, tail2_len);
        return;
    }

    if (strcmp(hc->path, "/ws/audio") == 0) {
        if (!is_get) {
            send_json_error(http, hc, 405, "method not allowed");
            return;
        }
        handle_ws_upgrade(http, hc, hdr_end, tail1, tail1_len, tail2, tail2_len);
        return;
    }

    {
        bool is_ota = (strcmp(hc->path, "/api/ota") == 0);
        bool is_upload = (!is_ota && strcmp(hc->path, "/api/upload") == 0);
        if (is_ota || is_upload) {
            NetHttpConnState recv_state = is_upload
                                          ? NET_HTTP_CONN_RECV_UPLOAD
                                          : NET_HTTP_CONN_RECV_OTA;
            char err_msg[96];
            int status;

            if (!is_post) {
                send_json_error(http, hc, 405, "method not allowed");
                return;
            }
            if (!hc->has_content_length) {
                send_json_error(http, hc, 411, "missing content-length");
                return;
            }
            if (is_upload) {
                if (http->ops.upload_begin == NULL ||
                    http->ops.upload_write == NULL ||
                    http->ops.upload_finish == NULL) {
                    send_json_error(http, hc, 501, "not implemented");
                    return;
                }
                if (http->ota_conn != NULL || http->upload_conn != NULL) {
                    send_json_error(http, hc, 409, "busy");
                    return;
                }
                if (hc->content_length == 0U) {
                    send_json_error(http, hc, 400, "empty file");
                    return;
                }
            } else {
                if (hc->content_length == 0U) {
                    send_json_error(http, hc, 400, "empty firmware");
                    return;
                }
                if (http->ota_conn != NULL) {
                    send_json_error(http, hc, 409, "ota busy");
                    return;
                }
                if (http->upload_conn != NULL) {
                    send_json_error(http, hc, 409, "sd upload active");
                    return;
                }
                if (http->ops.ota_begin == NULL) {
                    send_json_error(http, hc, 500, "ota unavailable");
                    return;
                }
            }

            if (hc->tcp_conn != NULL) {
                hc->tcp_conn->idle_timeout_ms = NET_TCP_OTA_TIMEOUT_MS;
            }
            err_msg[0] = '\0';
            if (is_upload) {
                const char *raw_query = "";
                size_t raw_query_len = 0U;
                extract_raw_query(hc, hdr_end, &raw_query, &raw_query_len);
                status = normalize_status(http->ops.upload_begin(http->app_ctx,
                                                                 raw_query,
                                                                 raw_query_len,
                                                                 hc->content_length,
                                                                 err_msg,
                                                                 sizeof(err_msg)));
            } else {
                status = normalize_status(http->ops.ota_begin(http->app_ctx,
                                                              hc->content_length,
                                                              err_msg,
                                                              sizeof(err_msg)));
            }
            if (status < 200 || status >= 300) {
                if (hc->tcp_conn != NULL) {
                    hc->tcp_conn->idle_timeout_ms = NET_TCP_IDLE_TIMEOUT_MS;
                }
                send_json_error(http, hc, (status >= 400) ? status : 500, err_msg);
                return;
            }

            if (is_upload) {
                http->upload_conn = hc;
            } else {
                http->ota_conn = hc;
            }
            hc->ota_received = 0U;
            hc->ota_finished = false;
            hc->state = recv_state;

            if (hc->expect_continue && tail1_len == 0U && tail2_len == 0U &&
                hc->tcp_conn != NULL && http->tcp != NULL) {
                size_t clen = sizeof(k_continue_hdr) - 1U;
                if (net_tcp_can_send(hc->tcp_conn) &&
                    net_tcp_send(http->tcp, hc->tcp_conn,
                                 (const uint8_t *)k_continue_hdr, clen,
                                 http->tcp->last_now_ms)) {
                    http->stats.bytes_tx += (uint32_t)clen;
                } else {
                    hc->continue_pending = true;
                }
            }

            if (tail1_len > 0U) {
                uint8_t local_tail[NET_HTTP_MAX_HDR_LEN];
                size_t tlen = (tail1_len > sizeof(local_tail))
                              ? sizeof(local_tail)
                              : tail1_len;
                memcpy(local_tail, tail1, tlen);
                feed_stream_bytes(http, hc, is_upload, local_tail, tlen);
            }
            if (hc->state == recv_state && tail2_len > 0U) {
                feed_stream_bytes(http, hc, is_upload, tail2, tail2_len);
            }
            return;
        }
    }

    send_json_error(http, hc, 404, "not found");
}

static size_t find_header_end(const uint8_t *buf, size_t len)
{
    size_t i;

    for (i = 0U; i + 3U < len; i++) {
        if (buf[i] == '\r' && buf[i + 1U] == '\n' &&
            buf[i + 2U] == '\r' && buf[i + 3U] == '\n') {
            return i + 4U;
        }
    }
    return 0U;
}

static bool http_on_accept(void *app_ctx, NetTcpConn *c)
{
    NetHttp *http = (NetHttp *)app_ctx;
    size_t i;

    if (http == NULL || c == NULL) {
        return false;
    }
    for (i = 0U; i < NET_HTTP_MAX_CONNS; i++) {
        NetHttpConn *hc = &http->conns[i];
        if (hc->state == NET_HTTP_CONN_IDLE) {
            reset_http_conn(hc);
            hc->tcp_conn = c;
            hc->state = NET_HTTP_CONN_RECV_HDR;
            c->user_ctx = hc;
            return true;
        }
    }
    return false;
}

static void http_on_rx(void *app_ctx, NetTcpConn *c,
                       const uint8_t *data, size_t len)
{
    NetHttp *http = (NetHttp *)app_ctx;
    NetHttpConn *hc;

    if (http == NULL || c == NULL || data == NULL || len == 0U) {
        return;
    }
    hc = (NetHttpConn *)c->user_ctx;
    if (hc == NULL) {
        return;
    }

    http->stats.bytes_rx += (uint32_t)len;

    if (hc->state == NET_HTTP_CONN_RECV_HDR) {
        size_t room = NET_HTTP_MAX_HDR_LEN - hc->buf_len;
        size_t copy_len = (len > room) ? room : len;
        size_t hdr_end;

        if (copy_len > 0U) {
            memcpy(hc->buf + hc->buf_len, data, copy_len);
            hc->buf_len += copy_len;
        }
        hdr_end = find_header_end(hc->buf, hc->buf_len);
        if (hdr_end == 0U) {
            if (hc->buf_len >= NET_HTTP_MAX_HDR_LEN) {
                http->stats.requests++;
                send_json_error(http, hc, 431, "headers too large");
            }
            return;
        }

        {
            int err_status = 400;
            const char *err_msg = "bad request";
            const uint8_t *tail1 = hc->buf + hdr_end;
            size_t tail1_len = hc->buf_len - hdr_end;
            const uint8_t *tail2 = data + copy_len;
            size_t tail2_len = len - copy_len;

            if (!parse_headers(hc, hdr_end, &err_status, &err_msg)) {
                http->stats.requests++;
                send_json_error(http, hc, err_status, err_msg);
                return;
            }
            dispatch_request(http, hc, hdr_end, tail1, tail1_len, tail2, tail2_len);
        }
        return;
    }

    if (hc->state == NET_HTTP_CONN_WS_AUDIO) {
        feed_ws_bytes(http, hc, data, len);
        return;
    }

    if (hc->state == NET_HTTP_CONN_RECV_BODY) {
        feed_body_bytes(http, hc, data, len);
        return;
    }

    if (hc->state == NET_HTTP_CONN_RECV_OTA) {
        feed_stream_bytes(http, hc, false, data, len);
        return;
    }

    if (hc->state == NET_HTTP_CONN_RECV_UPLOAD) {
        feed_stream_bytes(http, hc, true, data, len);
        return;
    }
}

static void http_on_tx_ready(void *app_ctx, NetTcpConn *c)
{
    NetHttp *http = (NetHttp *)app_ctx;
    NetHttpConn *hc;

    if (http == NULL || c == NULL) {
        return;
    }
    hc = (NetHttpConn *)c->user_ctx;
    if (hc == NULL) {
        return;
    }
    pump_tx(http, hc);
}

static uint16_t http_rx_window(void *app_ctx, const NetTcpConn *c)
{
    NetHttp *http = (NetHttp *)app_ctx;

    if (http != NULL && c != NULL) {
        const NetHttpConn *hc = (const NetHttpConn *)c->user_ctx;
        if (hc != NULL && hc->state == NET_HTTP_CONN_WS_AUDIO) {
            if (http->ops.ws_audio_rx_window != NULL) {
                uint16_t w = http->ops.ws_audio_rx_window(http->app_ctx);
                return (w > (uint16_t)(3U * NET_TCP_MSS))
                       ? (uint16_t)(3U * NET_TCP_MSS)
                       : w;
            }
            return (uint16_t)(3U * NET_TCP_MSS);
        }
    }
    if (http != NULL && http->ops.ota_busy_window_zero != NULL &&
        http->ops.ota_busy_window_zero(http->app_ctx)) {
        return 0U;
    }
    return NET_TCP_MSS;
}

static void http_on_close(void *app_ctx, NetTcpConn *c, bool aborted)
{
    NetHttp *http = (NetHttp *)app_ctx;
    NetHttpConn *hc;
    bool had_json;
    bool had_ws;

    (void)aborted;
    if (http == NULL || c == NULL) {
        return;
    }
    hc = (NetHttpConn *)c->user_ctx;
    if (hc == NULL) {
        return;
    }

    abort_active_ota(http, hc);
    abort_active_sd_upload(http, hc);

    had_ws = (http->ws_conn == hc);
    if (had_ws) {
        http->ws_conn = NULL;
    }

    had_json = hc->uses_json_scratch && (http->json_owner == hc);
    if (had_json) {
        http->json_owner = NULL;
    }

    reset_http_conn(hc);
    c->user_ctx = NULL;

    if (had_ws && http->ops.ws_audio_close != NULL) {
        http->ops.ws_audio_close(http->app_ctx);
    }
    if (had_json) {
        wake_json_waiters(http);
    }
}

static const NetTcpCallbacks k_http_tcp_cbs = {
    http_on_accept,
    http_on_rx,
    http_on_tx_ready,
    http_rx_window,
    http_on_close
};

void net_http_init(NetHttp *http, NetTcp *tcp, const NetHttpAppOps *ops, void *app_ctx)
{
    if (http == NULL) {
        return;
    }
    memset(http, 0, sizeof(*http));
    http->tcp = tcp;
    if (ops != NULL) {
        http->ops = *ops;
    }
    http->app_ctx = app_ctx;
}

const NetTcpCallbacks *net_http_tcp_callbacks(void)
{
    return &k_http_tcp_cbs;
}

void net_http_set_webui_asset(NetHttp *http, const uint8_t *gzip_data, size_t gzip_len)
{
    if (http == NULL) {
        return;
    }
    http->webui_gz = gzip_data;
    http->webui_len = gzip_len;
}

void net_http_close_ws_audio(NetHttp *http, uint32_t now_ms)
{
    if (http == NULL || http->ws_conn == NULL) {
        return;
    }
    close_ws_audio_conn(http, http->ws_conn, 1000U, now_ms);
}

void net_http_poll(NetHttp *http, uint32_t now_ms)
{
    if (http == NULL) {
        return;
    }
    if (http->ws_conn != NULL &&
        http->ws_conn->state == NET_HTTP_CONN_WS_AUDIO &&
        http->ws_conn->tcp_conn != NULL &&
        http->ws_conn->tcp_conn->state == NET_TCP_CLOSE_WAIT) {
        close_ws_audio_conn(http, http->ws_conn, 1000U, now_ms);
    }
    if (http->upload_conn != NULL &&
        http->upload_conn->state == NET_HTTP_CONN_RECV_UPLOAD &&
        http->upload_conn->tcp_conn != NULL &&
        http->upload_conn->tcp_conn->state == NET_TCP_CLOSE_WAIT) {
        NetHttpConn *uhc = http->upload_conn;
        NetTcpConn *utc = uhc->tcp_conn;
        abort_active_sd_upload(http, uhc);
        uhc->state = NET_HTTP_CONN_CLOSING;
        if (http->tcp != NULL) {
            net_tcp_close(http->tcp, utc, now_ms);
        }
    }
}

void net_http_ws_audio_wake_window(NetHttp *http, uint32_t now_ms)
{
    NetHttpConn *hc;

    if (http == NULL || http->tcp == NULL) {
        return;
    }
    hc = http->ws_conn;
    if (hc == NULL || hc->state != NET_HTTP_CONN_WS_AUDIO || hc->tcp_conn == NULL) {
        return;
    }
    if (http->ops.ws_audio_rx_window != NULL &&
        http->ops.ws_audio_rx_window(http->app_ctx) == 0U) {
        return;
    }
    net_tcp_send_window_update(http->tcp, hc->tcp_conn, now_ms);
}

const NetHttpStats *net_http_stats(const NetHttp *http)
{
    if (http == NULL) {
        return NULL;
    }
    return &http->stats;
}
