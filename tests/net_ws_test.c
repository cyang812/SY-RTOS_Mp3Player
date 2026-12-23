#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "net_ws.h"

_Static_assert(NET_WS_ACCEPT_LEN == 29U, "NET_WS_ACCEPT_LEN must be 29");
_Static_assert(sizeof(NetWsParser) <= 320U, "NetWsParser must remain compact (<= 320 B)");

typedef struct {
    uint32_t text_calls;
    char last_text[NET_WS_TEXT_MAX + 1U];
    size_t last_text_len;

    uint32_t pcm_calls;
    int16_t pcm[512];
    uint32_t pcm_frames;

    uint32_t ping_calls;
    uint8_t last_ping[NET_WS_CTRL_MAX];
    size_t last_ping_len;

    uint32_t close_calls;
    uint16_t last_close_code;
} WsRecorder;

static void rec_text(void *ctx, const char *text, size_t len)
{
    WsRecorder *r = (WsRecorder *)ctx;
    r->text_calls++;
    assert(len <= NET_WS_TEXT_MAX);
    assert(text[len] == '\0');
    memcpy(r->last_text, text, len + 1U);
    r->last_text_len = len;
}

static void rec_pcm(void *ctx, const int16_t *pcm, uint32_t frames)
{
    WsRecorder *r = (WsRecorder *)ctx;
    size_t samples = (size_t)frames * 2U;
    r->pcm_calls++;
    assert((size_t)r->pcm_frames * 2U + samples <= sizeof(r->pcm) / sizeof(r->pcm[0]));
    memcpy(r->pcm + (size_t)r->pcm_frames * 2U, pcm, samples * sizeof(int16_t));
    r->pcm_frames += frames;
}

static void rec_ping(void *ctx, const uint8_t *payload, size_t len)
{
    WsRecorder *r = (WsRecorder *)ctx;
    r->ping_calls++;
    assert(len <= NET_WS_CTRL_MAX);
    if (len > 0U) {
        memcpy(r->last_ping, payload, len);
    }
    r->last_ping_len = len;
}

static void rec_close(void *ctx, uint16_t code)
{
    WsRecorder *r = (WsRecorder *)ctx;
    r->close_calls++;
    r->last_close_code = code;
}

static const NetWsCallbacks k_rec_cbs = {
    rec_text,
    rec_pcm,
    rec_ping,
    rec_close
};

static size_t build_client_frame(uint8_t *out, size_t cap,
                                 bool fin, uint8_t opcode,
                                 bool masked, const uint8_t mask[4],
                                 int len_mode, /* 0=auto, 16=force16, 64=force64 */
                                 const uint8_t *payload, size_t len)
{
    size_t pos = 0U;
    size_t i;

    assert(cap >= 14U + len);
    out[pos++] = (uint8_t)((fin ? 0x80U : 0x00U) | (opcode & 0x0FU));
    if (len_mode == 64) {
        out[pos++] = (uint8_t)((masked ? 0x80U : 0x00U) | 127U);
        out[pos++] = 0U; out[pos++] = 0U; out[pos++] = 0U; out[pos++] = 0U;
        out[pos++] = (uint8_t)((len >> 24) & 0xFFU);
        out[pos++] = (uint8_t)((len >> 16) & 0xFFU);
        out[pos++] = (uint8_t)((len >> 8) & 0xFFU);
        out[pos++] = (uint8_t)(len & 0xFFU);
    } else if (len_mode == 16 || len >= 126U) {
        assert(len <= 65535U);
        out[pos++] = (uint8_t)((masked ? 0x80U : 0x00U) | 126U);
        out[pos++] = (uint8_t)((len >> 8) & 0xFFU);
        out[pos++] = (uint8_t)(len & 0xFFU);
    } else {
        out[pos++] = (uint8_t)((masked ? 0x80U : 0x00U) | len);
    }
    if (masked) {
        memcpy(out + pos, mask, 4U);
        pos += 4U;
        for (i = 0U; i < len; i++) {
            out[pos++] = (uint8_t)(payload[i] ^ mask[i & 3U]);
        }
    } else if (len > 0U) {
        memcpy(out + pos, payload, len);
        pos += len;
    }
    return pos;
}

static void feed_chunked(NetWsParser *ws, const uint8_t *buf, size_t len,
                         WsRecorder *rec, const size_t *steps, size_t num_steps)
{
    size_t off = 0U;
    size_t si = 0U;

    while (off < len) {
        size_t take = steps[si % num_steps];
        si++;
        if (take > len - off) {
            take = len - off;
        }
        assert(net_ws_feed(ws, buf + off, take, &k_rec_cbs, rec));
        off += take;
    }
}

static void test_rfc6455_accept_vector(void)
{
    char accept[NET_WS_ACCEPT_LEN];

    assert(net_ws_compute_accept("dGhlIHNhbXBsZSBub25jZQ==", accept));
    assert(strcmp(accept, "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=") == 0);
    assert(strlen(accept) == 28U);

    assert(!net_ws_compute_accept(NULL, accept));
    assert(!net_ws_compute_accept("", accept));
    assert(!net_ws_compute_accept("abc\r\n", accept));
    assert(!net_ws_compute_accept("dGhlIHNhbXBsZSBub25jZQ==", NULL));
}

static void test_binary_16bit_split_and_unaligned_carry(void)
{
    static const uint8_t mask1[4] = { 0x37U, 0xFAU, 0x21U, 0x3DU };
    static const uint8_t mask2[4] = { 0xA5U, 0x5AU, 0xC3U, 0x3CU };
    static const uint8_t mask3[4] = { 0x11U, 0x22U, 0x33U, 0x44U };
    static const size_t steps[] = { 1U, 2U, 3U, 5U, 7U, 4U, 1U, 6U };
    NetWsParser ws;
    WsRecorder rec;
    uint8_t pcm_bytes[64U * 4U];
    uint8_t wire[512];
    size_t i;
    size_t n;

    /* Part 1: 16-bit extended length (126) with 64 stereo frames (256 B), split 1-7 B. */
    for (i = 0U; i < 64U; i++) {
        int16_t l = (int16_t)(-20000 + (int)i * 617);
        int16_t r = (int16_t)(18000 - (int)i * 521);
        pcm_bytes[i * 4U + 0U] = (uint8_t)((uint16_t)l & 0xFFU);
        pcm_bytes[i * 4U + 1U] = (uint8_t)(((uint16_t)l >> 8) & 0xFFU);
        pcm_bytes[i * 4U + 2U] = (uint8_t)((uint16_t)r & 0xFFU);
        pcm_bytes[i * 4U + 3U] = (uint8_t)(((uint16_t)r >> 8) & 0xFFU);
    }

    net_ws_init(&ws);
    memset(&rec, 0, sizeof(rec));
    n = build_client_frame(wire, sizeof(wire), true, 0x2U, true, mask1,
                           16, pcm_bytes, sizeof(pcm_bytes));
    feed_chunked(&ws, wire, n, &rec, steps, sizeof(steps) / sizeof(steps[0]));
    assert(rec.pcm_frames == 64U);
    for (i = 0U; i < 64U; i++) {
        int16_t exp_l = (int16_t)(-20000 + (int)i * 617);
        int16_t exp_r = (int16_t)(18000 - (int)i * 521);
        assert(rec.pcm[i * 2U + 0U] == exp_l);
        assert(rec.pcm[i * 2U + 1U] == exp_r);
    }

    /* Part 2: Unaligned fragmented binary (3 B + interleaved PING + 5 B + 4 B = 3 stereo frames). */
    net_ws_init(&ws);
    memset(&rec, 0, sizeof(rec));
    n = 0U;
    n += build_client_frame(wire + n, sizeof(wire) - n, false, 0x2U, true, mask1,
                            0, pcm_bytes, 3U);
    n += build_client_frame(wire + n, sizeof(wire) - n, true, 0x9U, true, mask2,
                            0, (const uint8_t *)"hb", 2U);
    n += build_client_frame(wire + n, sizeof(wire) - n, false, 0x0U, true, mask2,
                            0, pcm_bytes + 3U, 5U);
    n += build_client_frame(wire + n, sizeof(wire) - n, true, 0x0U, true, mask3,
                            0, pcm_bytes + 8U, 4U);
    feed_chunked(&ws, wire, n, &rec, steps, sizeof(steps) / sizeof(steps[0]));

    assert(rec.ping_calls == 1U);
    assert(rec.last_ping_len == 2U && memcmp(rec.last_ping, "hb", 2U) == 0);
    assert(rec.pcm_frames == 3U);
    for (i = 0U; i < 3U; i++) {
        int16_t exp_l = (int16_t)(-20000 + (int)i * 617);
        int16_t exp_r = (int16_t)(18000 - (int)i * 521);
        assert(rec.pcm[i * 2U + 0U] == exp_l);
        assert(rec.pcm[i * 2U + 1U] == exp_r);
    }

    /* Part 3: 64-bit extended length (127) with top 32 bits == 0 works cleanly. */
    net_ws_init(&ws);
    memset(&rec, 0, sizeof(rec));
    n = build_client_frame(wire, sizeof(wire), true, 0x2U, true, mask1,
                           64, pcm_bytes, 16U);
    assert(net_ws_feed(&ws, wire, n, &k_rec_cbs, &rec));
    assert(rec.pcm_frames == 4U);
    assert(rec.pcm[0] == (int16_t)-20000 && rec.pcm[1] == (int16_t)18000);
}

static void test_text_control_and_protocol_errors(void)
{
    static const uint8_t mask[4] = { 0x12U, 0x34U, 0x56U, 0x78U };
    static const size_t steps[] = { 3U, 1U, 2U, 4U };
    NetWsParser ws;
    WsRecorder rec;
    uint8_t wire[512];
    uint8_t big_text[257];
    uint8_t close_payload[2] = { 0x03U, 0xE8U }; /* 1000 */
    const char *json = "{\"rate\":48000,\"title\":\"Hi\"}";
    size_t n;

    net_ws_init(&ws);
    memset(&rec, 0, sizeof(rec));
    n = build_client_frame(wire, sizeof(wire), true, 0x1U, true, mask,
                           0, (const uint8_t *)json, strlen(json));
    feed_chunked(&ws, wire, n, &rec, steps, sizeof(steps) / sizeof(steps[0]));
    assert(rec.text_calls == 1U);
    assert(rec.last_text_len == strlen(json));
    assert(strcmp(rec.last_text, json) == 0);

    /* Fragmented text frame reassembles properly. */
    net_ws_init(&ws);
    memset(&rec, 0, sizeof(rec));
    n = 0U;
    n += build_client_frame(wire + n, sizeof(wire) - n, false, 0x1U, true, mask,
                            0, (const uint8_t *)"{\"cmd\":", 7U);
    n += build_client_frame(wire + n, sizeof(wire) - n, true, 0x0U, true, mask,
                            0, (const uint8_t *)"\"stop\"}", 7U);
    assert(net_ws_feed(&ws, wire, n, &k_rec_cbs, &rec));
    assert(rec.text_calls == 1U);
    assert(strcmp(rec.last_text, "{\"cmd\":\"stop\"}") == 0);

    /* PING (0x9) and PONG (0xA) and CLOSE (0x8) with close code 1000. */
    net_ws_init(&ws);
    memset(&rec, 0, sizeof(rec));
    n = build_client_frame(wire, sizeof(wire), true, 0x9U, true, mask,
                           0, (const uint8_t *)"ping", 4U);
    assert(net_ws_feed(&ws, wire, n, &k_rec_cbs, &rec));
    assert(rec.ping_calls == 1U && rec.last_ping_len == 4U &&
           memcmp(rec.last_ping, "ping", 4U) == 0);

    n = build_client_frame(wire, sizeof(wire), true, 0xAU, true, mask,
                           0, (const uint8_t *)"ok", 2U);
    assert(net_ws_feed(&ws, wire, n, &k_rec_cbs, &rec));

    n = build_client_frame(wire, sizeof(wire), true, 0x8U, true, mask,
                           0, close_payload, 2U);
    assert(net_ws_feed(&ws, wire, n, &k_rec_cbs, &rec));
    assert(rec.close_calls == 1U && rec.last_close_code == 1000U);

    /* Server -> client frame builder produces unmasked FIN=1 frame. */
    n = net_ws_build_frame(wire, sizeof(wire), 0xAU, (const uint8_t *)"ping", 4U);
    assert(n == 6U);
    assert(wire[0] == 0x8AU && wire[1] == 4U);
    assert(memcmp(wire + 2U, "ping", 4U) == 0);

    /* Unmasked client frame -> false. */
    net_ws_init(&ws);
    n = build_client_frame(wire, sizeof(wire), true, 0x1U, false, mask,
                           0, (const uint8_t *)"hi", 2U);
    assert(!net_ws_feed(&ws, wire, n, &k_rec_cbs, &rec));

    /* Reserved opcode (0x3) -> false. */
    net_ws_init(&ws);
    n = build_client_frame(wire, sizeof(wire), true, 0x3U, true, mask,
                           0, NULL, 0U);
    assert(!net_ws_feed(&ws, wire, n, &k_rec_cbs, &rec));

    /* Non-zero RSV1 bit -> false. */
    net_ws_init(&ws);
    n = build_client_frame(wire, sizeof(wire), true, 0x1U, true, mask,
                           0, (const uint8_t *)"a", 1U);
    wire[0] |= 0x40U;
    assert(!net_ws_feed(&ws, wire, n, &k_rec_cbs, &rec));

    /* Fragmented control frame -> false. */
    net_ws_init(&ws);
    n = build_client_frame(wire, sizeof(wire), false, 0x9U, true, mask,
                           0, (const uint8_t *)"x", 1U);
    assert(!net_ws_feed(&ws, wire, n, &k_rec_cbs, &rec));

    /* Control frame > 125 B -> false. */
    net_ws_init(&ws);
    memset(big_text, 'P', 126U);
    n = build_client_frame(wire, sizeof(wire), true, 0x9U, true, mask,
                           16, big_text, 126U);
    assert(!net_ws_feed(&ws, wire, n, &k_rec_cbs, &rec));

    /* Text frame > 256 B -> false. */
    net_ws_init(&ws);
    memset(big_text, 'T', sizeof(big_text));
    n = build_client_frame(wire, sizeof(wire), true, 0x1U, true, mask,
                           16, big_text, 257U);
    assert(!net_ws_feed(&ws, wire, n, &k_rec_cbs, &rec));

    /* Unexpected continuation (0x0) with no open message -> false. */
    net_ws_init(&ws);
    n = build_client_frame(wire, sizeof(wire), true, 0x0U, true, mask,
                           0, (const uint8_t *)"x", 1U);
    assert(!net_ws_feed(&ws, wire, n, &k_rec_cbs, &rec));

    /* New data opcode while fragmented data message is open -> false. */
    net_ws_init(&ws);
    n = 0U;
    n += build_client_frame(wire + n, sizeof(wire) - n, false, 0x2U, true, mask,
                            0, (const uint8_t *)"ab", 2U);
    n += build_client_frame(wire + n, sizeof(wire) - n, true, 0x1U, true, mask,
                            0, (const uint8_t *)"cd", 2U);
    assert(!net_ws_feed(&ws, wire, n, &k_rec_cbs, &rec));

    /* 64-bit length with non-zero top 32 bits -> false. */
    net_ws_init(&ws);
    n = build_client_frame(wire, sizeof(wire), true, 0x2U, true, mask,
                           64, (const uint8_t *)"abcd", 4U);
    wire[5] = 0x01U;
    assert(!net_ws_feed(&ws, wire, n, &k_rec_cbs, &rec));

    /* CLOSE with 1-byte payload -> false. */
    net_ws_init(&ws);
    n = build_client_frame(wire, sizeof(wire), true, 0x8U, true, mask,
                           0, (const uint8_t *)"x", 1U);
    assert(!net_ws_feed(&ws, wire, n, &k_rec_cbs, &rec));
}

int main(void)
{
    test_rfc6455_accept_vector();
    test_binary_16bit_split_and_unaligned_carry();
    test_text_control_and_protocol_errors();
    puts("PASS: net-ws");
    return 0;
}
