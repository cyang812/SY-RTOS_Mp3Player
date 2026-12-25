#ifndef NET_WS_H
#define NET_WS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NET_WS_ACCEPT_LEN    29U
#define NET_WS_TEXT_MAX      256U
#define NET_WS_CTRL_MAX      125U
#define NET_WS_MAX_FRAME_LEN 65536U

#define NET_WS_OP_CONT       0x0U
#define NET_WS_OP_TEXT       0x1U
#define NET_WS_OP_BINARY     0x2U
#define NET_WS_OP_CLOSE      0x8U
#define NET_WS_OP_PING       0x9U
#define NET_WS_OP_PONG       0xAU

typedef struct {
    void (*on_text)(void *ctx, const char *text, size_t len);
    void (*on_binary_pcm)(void *ctx, const int16_t *pcm, uint32_t frames);
    void (*on_ping)(void *ctx, const uint8_t *payload, size_t len);
    void (*on_close)(void *ctx, uint16_t code);
} NetWsCallbacks;

typedef struct {
    uint32_t payload_rem;
    uint16_t text_len;
    uint16_t ctrl_len;
    uint8_t state;
    uint8_t cur_opcode;
    uint8_t data_opcode;
    uint8_t cur_fin;
    uint8_t hdr_len;
    uint8_t hdr_need;
    uint8_t mask_pos;
    uint8_t rem_len;
    uint8_t mask_key[4];
    uint8_t rem[4];
    uint8_t hdr_buf[14];
    char text_buf[NET_WS_TEXT_MAX + 1U];
} NetWsParser;

/* Computes RFC 6455 Sec-WebSocket-Accept (28 Base64 chars + NUL). */
bool net_ws_compute_accept(const char *client_key, char out[NET_WS_ACCEPT_LEN]);

void net_ws_init(NetWsParser *ws);

/*
 * Feeds arbitrary TCP chunks into the incremental RFC 6455 parser.
 * Returns false on protocol error (unmasked client frame, non-zero RSV bits,
 * reserved opcode, fragmented control frame, control frame > 125 B,
 * text frame > 256 B, invalid continuation, or 64-bit length overflow).
 * Note: empty CLOSE frames report code 1005U (RFC 6455 no status received).
 */
bool net_ws_feed(NetWsParser *ws, const uint8_t *data, size_t len,
                 const NetWsCallbacks *cbs, void *ctx);

/* Builds an unmasked server->client FIN=1 frame (PONG/CLOSE/TEXT/BINARY). */
size_t net_ws_build_frame(uint8_t *out, size_t cap, uint8_t opcode,
                          const uint8_t *payload, size_t len);

#endif /* NET_WS_H */
