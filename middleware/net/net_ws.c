#include "net_ws.h"

#include <string.h>

#define WS_STATE_HDR        0U
#define WS_STATE_PAYLOAD    1U
#define WS_MAX_KEY_LEN      64U
#define WS_CLOSE_NO_STATUS  1005U
#define WS_PCM_SCRATCH_SIZE 256U

static const char k_ws_guid[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
static const char k_b64[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static uint32_t rotl32(uint32_t x, unsigned n)
{
    return (x << n) | (x >> (32U - n));
}

static uint16_t read_be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t read_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) |
           ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) |
           (uint32_t)p[3];
}

static void write_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)((v >> 24) & 0xFFU);
    p[1] = (uint8_t)((v >> 16) & 0xFFU);
    p[2] = (uint8_t)((v >> 8) & 0xFFU);
    p[3] = (uint8_t)(v & 0xFFU);
}

static void sha1_block(uint32_t h[5], const uint8_t block[64])
{
    uint32_t w[80];
    uint32_t a;
    uint32_t b;
    uint32_t c;
    uint32_t d;
    uint32_t e;
    size_t t;

    for (t = 0U; t < 16U; t++) {
        w[t] = read_be32(block + t * 4U);
    }
    for (t = 16U; t < 80U; t++) {
        w[t] = rotl32(w[t - 3U] ^ w[t - 8U] ^ w[t - 14U] ^ w[t - 16U], 1U);
    }

    a = h[0];
    b = h[1];
    c = h[2];
    d = h[3];
    e = h[4];

    for (t = 0U; t < 80U; t++) {
        uint32_t f;
        uint32_t k;
        uint32_t temp;

        if (t < 20U) {
            f = (b & c) | ((~b) & d);
            k = 0x5A827999U;
        } else if (t < 40U) {
            f = b ^ c ^ d;
            k = 0x6ED9EBA1U;
        } else if (t < 60U) {
            f = (b & c) | (b & d) | (c & d);
            k = 0x8F1BBCDCU;
        } else {
            f = b ^ c ^ d;
            k = 0xCA62C1D6U;
        }
        temp = rotl32(a, 5U) + f + e + k + w[t];
        e = d;
        d = c;
        c = rotl32(b, 30U);
        b = a;
        a = temp;
    }

    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    h[4] += e;
}

static void sha1_short(const uint8_t *msg, size_t len, uint8_t digest[20])
{
    uint32_t h[5] = {
        0x67452301U, 0xEFCDAB89U, 0x98BADCFEU, 0x10325476U, 0xC3D2E1F0U
    };
    uint8_t padded[128];
    size_t padded_len;
    size_t i;

    memset(padded, 0, sizeof(padded));
    memcpy(padded, msg, len);
    padded[len] = 0x80U;
    padded_len = (len + 9U <= 64U) ? 64U : 128U;
    write_be32(padded + padded_len - 4U, (uint32_t)(len * 8U));

    for (i = 0U; i < padded_len; i += 64U) {
        sha1_block(h, padded + i);
    }
    for (i = 0U; i < 5U; i++) {
        write_be32(digest + i * 4U, h[i]);
    }
}

static void base64_encode_20(const uint8_t in[20], char out[NET_WS_ACCEPT_LEN])
{
    size_t i;
    size_t o = 0U;

    for (i = 0U; i < 18U; i += 3U) {
        uint32_t v = ((uint32_t)in[i] << 16) |
                     ((uint32_t)in[i + 1U] << 8) |
                     (uint32_t)in[i + 2U];
        out[o++] = k_b64[(v >> 18) & 0x3FU];
        out[o++] = k_b64[(v >> 12) & 0x3FU];
        out[o++] = k_b64[(v >> 6) & 0x3FU];
        out[o++] = k_b64[v & 0x3FU];
    }
    {
        uint32_t v = ((uint32_t)in[18] << 16) | ((uint32_t)in[19] << 8);
        out[o++] = k_b64[(v >> 18) & 0x3FU];
        out[o++] = k_b64[(v >> 12) & 0x3FU];
        out[o++] = k_b64[(v >> 6) & 0x3FU];
        out[o++] = '=';
    }
    out[o] = '\0';
}

bool net_ws_compute_accept(const char *client_key, char out[NET_WS_ACCEPT_LEN])
{
    uint8_t msg[WS_MAX_KEY_LEN + sizeof(k_ws_guid)];
    uint8_t digest[20];
    size_t key_len;
    size_t i;

    if (client_key == NULL || out == NULL) {
        return false;
    }
    key_len = strlen(client_key);
    if (key_len == 0U || key_len > WS_MAX_KEY_LEN) {
        return false;
    }
    for (i = 0U; i < key_len; i++) {
        uint8_t ch = (uint8_t)client_key[i];
        if (ch <= 0x20U || ch >= 0x7FU) {
            return false;
        }
    }

    memcpy(msg, client_key, key_len);
    memcpy(msg + key_len, k_ws_guid, sizeof(k_ws_guid) - 1U);
    sha1_short(msg, key_len + (sizeof(k_ws_guid) - 1U), digest);
    base64_encode_20(digest, out);
    return true;
}

void net_ws_init(NetWsParser *ws)
{
    if (ws == NULL) {
        return;
    }
    memset(ws, 0, sizeof(*ws));
    ws->state = WS_STATE_HDR;
    ws->hdr_need = 2U;
}

static bool is_valid_opcode(uint8_t op)
{
    return op == NET_WS_OP_CONT ||
           op == NET_WS_OP_TEXT ||
           op == NET_WS_OP_BINARY ||
           op == NET_WS_OP_CLOSE ||
           op == NET_WS_OP_PING ||
           op == NET_WS_OP_PONG;
}

static void reset_to_hdr(NetWsParser *ws)
{
    ws->state = WS_STATE_HDR;
    ws->hdr_len = 0U;
    ws->hdr_need = 2U;
    ws->payload_rem = 0U;
    ws->ctrl_len = 0U;
    ws->mask_pos = 0U;
}

static uint8_t effective_data_opcode(const NetWsParser *ws)
{
    if (ws->cur_opcode == NET_WS_OP_CONT) {
        return ws->data_opcode;
    }
    return ws->cur_opcode;
}

static bool complete_frame(NetWsParser *ws, const NetWsCallbacks *cbs, void *ctx,
                           bool *stop_feeding)
{
    uint8_t op = ws->cur_opcode;
    bool fin = (ws->cur_fin != 0U);

    *stop_feeding = false;

    if (op == NET_WS_OP_PING) {
        if (cbs != NULL && cbs->on_ping != NULL) {
            cbs->on_ping(ctx, (const uint8_t *)(ws->text_buf + ws->text_len),
                         (size_t)ws->ctrl_len);
        }
    } else if (op == NET_WS_OP_CLOSE) {
        uint16_t code = WS_CLOSE_NO_STATUS;
        if (ws->ctrl_len >= 2U) {
            code = read_be16(ws->hdr_buf);
        }
        reset_to_hdr(ws);
        if (cbs != NULL && cbs->on_close != NULL) {
            cbs->on_close(ctx, code);
        }
        *stop_feeding = true;
        return true;
    } else if (op == NET_WS_OP_PONG) {
        /* Ignored. */
    } else {
        uint8_t data_op = effective_data_opcode(ws);
        if (data_op == NET_WS_OP_TEXT) {
            if (fin) {
                ws->text_buf[ws->text_len] = '\0';
                if (cbs != NULL && cbs->on_text != NULL) {
                    cbs->on_text(ctx, ws->text_buf, (size_t)ws->text_len);
                }
                ws->text_len = 0U;
                ws->data_opcode = 0U;
            }
        } else if (data_op == NET_WS_OP_BINARY) {
            if (fin) {
                ws->rem_len = 0U;
                ws->data_opcode = 0U;
            }
        }
    }

    reset_to_hdr(ws);
    return true;
}

static bool parse_header_bytes(NetWsParser *ws, const uint8_t *data,
                               size_t len, size_t *off,
                               const NetWsCallbacks *cbs, void *ctx,
                               bool *stop_feeding)
{
    *stop_feeding = false;

    while (*off < len && ws->hdr_len < ws->hdr_need) {
        ws->hdr_buf[ws->hdr_len++] = data[(*off)++];

        if (ws->hdr_len == 2U) {
            uint8_t b0 = ws->hdr_buf[0];
            uint8_t b1 = ws->hdr_buf[1];
            uint8_t op = (uint8_t)(b0 & 0x0FU);
            uint8_t len7 = (uint8_t)(b1 & 0x7FU);
            bool fin = (b0 & 0x80U) != 0U;
            bool masked = (b1 & 0x80U) != 0U;

            if ((b0 & 0x70U) != 0U || !masked || !is_valid_opcode(op)) {
                return false;
            }
            if (op >= 0x8U && (!fin || len7 > NET_WS_CTRL_MAX)) {
                return false;
            }

            if (len7 <= 125U) {
                ws->hdr_need = 6U;
            } else if (len7 == 126U) {
                ws->hdr_need = 8U;
            } else {
                ws->hdr_need = 14U;
            }
        }
    }

    if (ws->hdr_len < ws->hdr_need) {
        return true;
    }

    {
        uint8_t b0 = ws->hdr_buf[0];
        uint8_t op = (uint8_t)(b0 & 0x0FU);
        uint8_t len7 = (uint8_t)(ws->hdr_buf[1] & 0x7FU);
        bool fin = (b0 & 0x80U) != 0U;
        uint32_t payload_len;
        size_t mask_off;

        if (len7 <= 125U) {
            payload_len = (uint32_t)len7;
            mask_off = 2U;
        } else if (len7 == 126U) {
            payload_len = (uint32_t)read_be16(ws->hdr_buf + 2U);
            mask_off = 4U;
        } else {
            if (read_be32(ws->hdr_buf + 2U) != 0U) {
                return false;
            }
            payload_len = read_be32(ws->hdr_buf + 6U);
            mask_off = 10U;
        }

        if (payload_len > NET_WS_MAX_FRAME_LEN) {
            return false;
        }
        if (op == NET_WS_OP_CLOSE && payload_len == 1U) {
            return false;
        }
        if (op == NET_WS_OP_CONT) {
            if (ws->data_opcode == 0U) {
                return false;
            }
            if (ws->data_opcode == NET_WS_OP_TEXT &&
                (uint32_t)ws->text_len + payload_len > NET_WS_TEXT_MAX) {
                return false;
            }
        } else if (op == NET_WS_OP_TEXT) {
            if (ws->data_opcode != 0U || payload_len > NET_WS_TEXT_MAX) {
                return false;
            }
            ws->text_len = 0U;
        } else if (op == NET_WS_OP_BINARY) {
            if (ws->data_opcode != 0U) {
                return false;
            }
            ws->rem_len = 0U;
        } else if (op == NET_WS_OP_PING) {
            /* Interleaved PING fits in text_buf tail unless text fragment is near full;
               single-chunk fast path below handles full-buffer interleaved PINGs too. */
            if ((uint32_t)ws->text_len + payload_len > NET_WS_TEXT_MAX &&
                (len - *off) < (size_t)payload_len) {
                return false;
            }
        }

        memcpy(ws->mask_key, ws->hdr_buf + mask_off, 4U);
        ws->cur_opcode = op;
        ws->cur_fin = fin ? 1U : 0U;
        ws->mask_pos = 0U;
        ws->ctrl_len = 0U;
        ws->payload_rem = payload_len;
        if ((op == NET_WS_OP_TEXT || op == NET_WS_OP_BINARY) && !fin) {
            ws->data_opcode = op;
        }

        if (payload_len == 0U) {
            return complete_frame(ws, cbs, ctx, stop_feeding);
        }

        /* Fast path for complete interleaved PING when text_buf lacks room. */
        if (op == NET_WS_OP_PING &&
            (uint32_t)ws->text_len + payload_len > NET_WS_TEXT_MAX) {
            uint8_t ping_buf[NET_WS_CTRL_MAX];
            size_t i;
            for (i = 0U; i < (size_t)payload_len; i++) {
                ping_buf[i] = (uint8_t)(data[*off + i] ^ ws->mask_key[i & 3U]);
            }
            *off += (size_t)payload_len;
            reset_to_hdr(ws);
            if (cbs != NULL && cbs->on_ping != NULL) {
                cbs->on_ping(ctx, ping_buf, (size_t)payload_len);
            }
            return true;
        }

        ws->state = WS_STATE_PAYLOAD;
    }

    return true;
}

static void feed_binary_chunk(NetWsParser *ws, const uint8_t *data,
                              size_t take, const NetWsCallbacks *cbs,
                              void *ctx)
{
    uint8_t raw[WS_PCM_SCRATCH_SIZE];
    int16_t pcm[WS_PCM_SCRATCH_SIZE / 2U];
    size_t consumed = 0U;

    while (consumed < take) {
        size_t prefix = (size_t)ws->rem_len;
        size_t room = sizeof(raw) - prefix;
        size_t batch = take - consumed;
        size_t i;
        size_t total;
        size_t frames;
        size_t rem_after;

        if (batch > room) {
            batch = room;
        }
        if (prefix > 0U) {
            memcpy(raw, ws->rem, prefix);
        }
        for (i = 0U; i < batch; i++) {
            raw[prefix + i] = (uint8_t)(data[consumed + i] ^
                                        ws->mask_key[ws->mask_pos & 3U]);
            ws->mask_pos = (uint8_t)((ws->mask_pos + 1U) & 3U);
        }
        consumed += batch;

        total = prefix + batch;
        frames = total / 4U;
        rem_after = total % 4U;

        if (frames > 0U && cbs != NULL && cbs->on_binary_pcm != NULL) {
            size_t samples = frames * 2U;
            for (i = 0U; i < samples; i++) {
                uint16_t u = (uint16_t)raw[i * 2U] |
                             ((uint16_t)raw[i * 2U + 1U] << 8);
                pcm[i] = (int16_t)u;
            }
            cbs->on_binary_pcm(ctx, pcm, (uint32_t)frames);
        }

        if (rem_after > 0U) {
            memcpy(ws->rem, raw + frames * 4U, rem_after);
        }
        ws->rem_len = (uint8_t)rem_after;
    }
}

bool net_ws_feed(NetWsParser *ws, const uint8_t *data, size_t len,
                 const NetWsCallbacks *cbs, void *ctx)
{
    size_t off = 0U;

    if (ws == NULL) {
        return false;
    }
    if (len == 0U) {
        return true;
    }
    if (data == NULL) {
        return false;
    }

    while (off < len) {
        bool stop_feeding = false;

        if (ws->state == WS_STATE_HDR) {
            if (!parse_header_bytes(ws, data, len, &off, cbs, ctx, &stop_feeding)) {
                return false;
            }
            if (stop_feeding) {
                return true;
            }
            continue;
        }

        {
            size_t avail = len - off;
            size_t take = (avail > (size_t)ws->payload_rem)
                          ? (size_t)ws->payload_rem
                          : avail;
            uint8_t op = ws->cur_opcode;
            size_t i;

            if (op == NET_WS_OP_BINARY ||
                (op == NET_WS_OP_CONT && ws->data_opcode == NET_WS_OP_BINARY)) {
                feed_binary_chunk(ws, data + off, take, cbs, ctx);
            } else if (op == NET_WS_OP_TEXT ||
                       (op == NET_WS_OP_CONT && ws->data_opcode == NET_WS_OP_TEXT)) {
                for (i = 0U; i < take; i++) {
                    ws->text_buf[ws->text_len++] =
                        (char)(data[off + i] ^ ws->mask_key[ws->mask_pos & 3U]);
                    ws->mask_pos = (uint8_t)((ws->mask_pos + 1U) & 3U);
                }
            } else if (op == NET_WS_OP_PING) {
                for (i = 0U; i < take; i++) {
                    ws->text_buf[ws->text_len + ws->ctrl_len++] =
                        (char)(data[off + i] ^ ws->mask_key[ws->mask_pos & 3U]);
                    ws->mask_pos = (uint8_t)((ws->mask_pos + 1U) & 3U);
                }
            } else if (op == NET_WS_OP_CLOSE) {
                for (i = 0U; i < take; i++) {
                    uint8_t b = (uint8_t)(data[off + i] ^
                                          ws->mask_key[ws->mask_pos & 3U]);
                    ws->mask_pos = (uint8_t)((ws->mask_pos + 1U) & 3U);
                    if (ws->ctrl_len < 2U) {
                        ws->hdr_buf[ws->ctrl_len] = b;
                    }
                    ws->ctrl_len++;
                }
            } else {
                /* PONG: discard payload bytes while advancing mask position. */
                ws->mask_pos = (uint8_t)((ws->mask_pos + (take & 3U)) & 3U);
            }

            off += take;
            ws->payload_rem -= (uint32_t)take;

            if (ws->payload_rem == 0U) {
                (void)complete_frame(ws, cbs, ctx, &stop_feeding);
                if (stop_feeding) {
                    return true;
                }
            }
        }
    }

    return true;
}

size_t net_ws_build_frame(uint8_t *out, size_t cap, uint8_t opcode,
                          const uint8_t *payload, size_t len)
{
    size_t hdr_len;

    if (out == NULL || opcode > 0x0FU) {
        return 0U;
    }
    if (len > 0U && payload == NULL) {
        return 0U;
    }
    if (opcode >= 0x8U && len > NET_WS_CTRL_MAX) {
        return 0U;
    }
    if (len <= 125U) {
        hdr_len = 2U;
    } else if (len <= 65535U) {
        hdr_len = 4U;
    } else {
        return 0U;
    }
    if (hdr_len + len > cap) {
        return 0U;
    }

    out[0] = (uint8_t)(0x80U | opcode);
    if (hdr_len == 2U) {
        out[1] = (uint8_t)len;
    } else {
        out[1] = 126U;
        out[2] = (uint8_t)((len >> 8) & 0xFFU);
        out[3] = (uint8_t)(len & 0xFFU);
    }
    if (len > 0U) {
        memcpy(out + hdr_len, payload, len);
    }
    return hdr_len + len;
}
