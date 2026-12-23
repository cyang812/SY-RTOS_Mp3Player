#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "net_core.h"
#include "net_tcp.h"

#define TEST_MAX_TX_FRAMES 16U
#define TEST_IP(a, b, c, d) \
    (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | ((uint32_t)(c) << 8) | (uint32_t)(d))

#define TCP_FL_FIN 0x01U
#define TCP_FL_SYN 0x02U
#define TCP_FL_RST 0x04U
#define TCP_FL_PSH 0x08U
#define TCP_FL_ACK 0x10U

typedef struct {
    size_t count;
    size_t lens[TEST_MAX_TX_FRAMES];
    uint8_t frames[TEST_MAX_TX_FRAMES][NET_FRAME_MAX];
} CaptureTx;

typedef struct {
    uint16_t src_port;
    uint16_t dst_port;
    uint32_t seq;
    uint32_t ack;
    size_t hdr_len;
    uint8_t flags;
    uint16_t wnd;
    uint16_t mss;
    bool has_mss;
    const uint8_t *payload;
    size_t payload_len;
    uint32_t dst_ip;
} ParsedTcp;

typedef struct {
    bool accept_next;
    bool abort_in_accept;
    NetTcp *tcp;
    uint16_t rx_wnd_value;
    uint32_t accept_calls;
    NetTcpConn *accepted[8];
    uint32_t rx_calls;
    size_t rx_total;
    uint8_t rx_buf[4096];
    uint32_t tx_ready_calls;
    NetTcpConn *last_tx_ready;
    uint32_t close_calls;
    NetTcpConn *closed[8];
    bool closed_aborted[8];
    void *closed_user_ctx[8];
} TestApp;

static const uint8_t k_our_mac[6] = { 0x02U, 0x11U, 0x22U, 0x33U, 0x44U, 0x55U };
static const uint8_t k_peer_mac[6] = { 0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU, 0x01U };
static const uint32_t k_our_ip = TEST_IP(192, 168, 1, 42);
static const uint32_t k_mask = TEST_IP(255, 255, 255, 0);
static const uint32_t k_gw_ip = TEST_IP(192, 168, 1, 1);
static const uint32_t k_peer_ip = TEST_IP(192, 168, 1, 100);
static const uint16_t k_listen_port = 80U;

static bool capture_tx_fn(void *ctx, const uint8_t *frame, size_t len)
{
    CaptureTx *tx = (CaptureTx *)ctx;
    assert(tx->count < TEST_MAX_TX_FRAMES);
    assert(len <= NET_FRAME_MAX);
    tx->lens[tx->count] = len;
    memcpy(tx->frames[tx->count], frame, len);
    tx->count++;
    return true;
}

static void capture_tx_reset(CaptureTx *tx)
{
    memset(tx, 0, sizeof(*tx));
}

static bool app_on_accept(void *app_ctx, NetTcpConn *c)
{
    TestApp *app = (TestApp *)app_ctx;
    if (app->accept_calls < 8U) {
        app->accepted[app->accept_calls] = c;
    }
    app->accept_calls++;
    if (app->abort_in_accept && app->tcp != NULL) {
        net_tcp_abort(app->tcp, c);
    }
    return app->accept_next;
}

static void app_on_rx(void *app_ctx, NetTcpConn *c, const uint8_t *data, size_t len)
{
    TestApp *app = (TestApp *)app_ctx;
    (void)c;
    app->rx_calls++;
    if (len > 0U) {
        assert(app->rx_total + len <= sizeof(app->rx_buf));
        memcpy(app->rx_buf + app->rx_total, data, len);
        app->rx_total += len;
    }
}

static void app_on_tx_ready(void *app_ctx, NetTcpConn *c)
{
    TestApp *app = (TestApp *)app_ctx;
    app->tx_ready_calls++;
    app->last_tx_ready = c;
}

static uint16_t app_rx_window(void *app_ctx, const NetTcpConn *c)
{
    TestApp *app = (TestApp *)app_ctx;
    (void)c;
    return app->rx_wnd_value;
}

static void app_on_close(void *app_ctx, NetTcpConn *c, bool aborted)
{
    TestApp *app = (TestApp *)app_ctx;
    if (app->close_calls < 8U) {
        app->closed[app->close_calls] = c;
        app->closed_aborted[app->close_calls] = aborted;
        app->closed_user_ctx[app->close_calls] = c->user_ctx;
    }
    app->close_calls++;
}

static const NetTcpCallbacks k_cbs = {
    app_on_accept,
    app_on_rx,
    app_on_tx_ready,
    app_rx_window,
    app_on_close
};

static void setup_stack(NetCore *core, NetTcp *tcp, CaptureTx *tx, TestApp *app)
{
    uint8_t arp[60];

    capture_tx_reset(tx);
    memset(app, 0, sizeof(*app));
    app->accept_next = true;
    app->rx_wnd_value = 4096U;

    net_core_init(core, k_our_mac, capture_tx_fn, tx);
    net_core_set_link(core, true);
    net_core_set_ipv4(core, k_our_ip, k_mask, k_gw_ip);
    net_tcp_init(tcp, core, k_listen_port, &k_cbs, app);

    /* Warm ARP cache for k_peer_ip so outgoing TCP frames emit immediately. */
    memset(arp, 0, sizeof(arp));
    memcpy(arp + 0U, k_our_mac, 6U);
    memcpy(arp + 6U, k_peer_mac, 6U);
    net_put_be16(arp + 12U, 0x0806U);
    net_put_be16(arp + 14U, 1U);
    net_put_be16(arp + 16U, 0x0800U);
    arp[18U] = 6U;
    arp[19U] = 4U;
    net_put_be16(arp + 20U, 2U);
    memcpy(arp + 22U, k_peer_mac, 6U);
    net_put_be32(arp + 28U, k_peer_ip);
    memcpy(arp + 32U, k_our_mac, 6U);
    net_put_be32(arp + 38U, k_our_ip);
    net_core_rx_frame(core, arp, sizeof(arp), 0U);
    capture_tx_reset(tx);
}

static size_t build_tcp_frame(uint8_t *out, uint32_t src_ip, uint32_t dst_ip,
                              uint16_t src_port, uint16_t dst_port,
                              uint32_t seq, uint32_t ack, uint8_t flags,
                              uint16_t wnd, const uint8_t *opts, size_t opts_len,
                              const uint8_t *payload, size_t payload_len)
{
    size_t tcp_hdr_len = 20U + opts_len;
    size_t tcp_len = tcp_hdr_len + payload_len;
    size_t ip_len = 20U + tcp_len;
    uint8_t *ip = out + 14U;
    uint8_t *seg = ip + 20U;
    uint16_t csum;

    assert((opts_len % 4U) == 0U);
    assert(14U + ip_len <= NET_FRAME_MAX);

    memcpy(out + 0U, k_our_mac, 6U);
    memcpy(out + 6U, k_peer_mac, 6U);
    net_put_be16(out + 12U, 0x0800U);

    ip[0U] = 0x45U;
    ip[1U] = 0U;
    net_put_be16(ip + 2U, (uint16_t)ip_len);
    net_put_be16(ip + 4U, 0x0001U);
    net_put_be16(ip + 6U, 0U);
    ip[8U] = 64U;
    ip[9U] = NET_IP_PROTO_TCP;
    net_put_be16(ip + 10U, 0U);
    net_put_be32(ip + 12U, src_ip);
    net_put_be32(ip + 16U, dst_ip);
    csum = net_ipv4_checksum(ip, 20U);
    net_put_be16(ip + 10U, csum);

    net_put_be16(seg + 0U, src_port);
    net_put_be16(seg + 2U, dst_port);
    net_put_be32(seg + 4U, seq);
    net_put_be32(seg + 8U, ack);
    seg[12U] = (uint8_t)((tcp_hdr_len / 4U) << 4);
    seg[13U] = flags;
    net_put_be16(seg + 14U, wnd);
    net_put_be16(seg + 16U, 0U);
    net_put_be16(seg + 18U, 0U);
    if (opts_len > 0U) {
        memcpy(seg + 20U, opts, opts_len);
    }
    if (payload_len > 0U) {
        memcpy(seg + tcp_hdr_len, payload, payload_len);
    }
    csum = net_transport_checksum(src_ip, dst_ip, NET_IP_PROTO_TCP, seg, tcp_len);
    net_put_be16(seg + 16U, csum);

    return 14U + ip_len;
}

static void inject_tcp(NetCore *core, uint16_t src_port, uint16_t dst_port,
                       uint32_t seq, uint32_t ack, uint8_t flags, uint16_t wnd,
                       const uint8_t *opts, size_t opts_len,
                       const uint8_t *payload, size_t payload_len,
                       uint32_t now_ms)
{
    uint8_t frame[NET_FRAME_MAX];
    size_t n = build_tcp_frame(frame, k_peer_ip, k_our_ip, src_port, dst_port,
                               seq, ack, flags, wnd, opts, opts_len,
                               payload, payload_len);
    net_core_rx_frame(core, frame, n, now_ms);
}

static ParsedTcp parse_tx_tcp(const CaptureTx *tx, size_t idx)
{
    ParsedTcp p;
    const uint8_t *frame;
    const uint8_t *ip;
    const uint8_t *seg;
    uint16_t ip_total;
    size_t tcp_len;
    size_t i;

    assert(idx < tx->count);
    memset(&p, 0, sizeof(p));
    frame = tx->frames[idx];
    assert(net_be16(frame + 12U) == 0x0800U);
    ip = frame + 14U;
    assert(ip[9U] == NET_IP_PROTO_TCP);
    assert(net_ipv4_checksum(ip, 20U) == 0U);
    ip_total = net_be16(ip + 2U);
    assert(ip_total >= 40U);
    p.dst_ip = net_be32(ip + 16U);
    seg = ip + 20U;
    tcp_len = (size_t)(ip_total - 20U);
    assert(net_transport_checksum(net_be32(ip + 12U), p.dst_ip,
                                  NET_IP_PROTO_TCP, seg, tcp_len) == 0U);

    p.src_port = net_be16(seg + 0U);
    p.dst_port = net_be16(seg + 2U);
    p.seq = net_be32(seg + 4U);
    p.ack = net_be32(seg + 8U);
    p.hdr_len = (size_t)((seg[12U] >> 4) & 0x0FU) * 4U;
    assert(p.hdr_len >= 20U && p.hdr_len <= tcp_len);
    p.flags = seg[13U];
    p.wnd = net_be16(seg + 14U);
    p.payload = seg + p.hdr_len;
    p.payload_len = tcp_len - p.hdr_len;

    i = 20U;
    while (i < p.hdr_len) {
        uint8_t kind = seg[i];
        if (kind == 0U) {
            break;
        }
        if (kind == 1U) {
            i++;
            continue;
        }
        assert(i + 2U <= p.hdr_len);
        assert(seg[i + 1U] >= 2U && i + seg[i + 1U] <= p.hdr_len);
        if (kind == 2U && seg[i + 1U] == 4U) {
            p.has_mss = true;
            p.mss = net_be16(seg + i + 2U);
        }
        i += seg[i + 1U];
    }
    return p;
}

static NetTcpConn *handshake(NetCore *core, CaptureTx *tx, TestApp *app,
                             uint16_t src_port, uint32_t cli_isn,
                             uint32_t *out_srv_isn, uint32_t now_ms)
{
    ParsedTcp sa;
    uint32_t prev_accept = app->accept_calls;

    capture_tx_reset(tx);
    inject_tcp(core, src_port, k_listen_port, cli_isn, 0U, TCP_FL_SYN, 8192U,
               NULL, 0U, NULL, 0U, now_ms);
    assert(tx->count == 1U);
    sa = parse_tx_tcp(tx, 0U);
    assert(sa.flags == (TCP_FL_SYN | TCP_FL_ACK));
    assert(sa.ack == cli_isn + 1U);
    assert(sa.has_mss && sa.mss == NET_TCP_MSS);
    *out_srv_isn = sa.seq;

    capture_tx_reset(tx);
    inject_tcp(core, src_port, k_listen_port, cli_isn + 1U, sa.seq + 1U,
               TCP_FL_ACK, 8192U, NULL, 0U, NULL, 0U, now_ms + 1U);
    assert(app->accept_calls == prev_accept + 1U);
    assert(tx->count == 0U);
    return app->accepted[prev_accept % 8U];
}

static void test_handshake_in_order_rx_and_reject(void)
{
    static NetCore core;
    static NetTcp tcp;
    static CaptureTx tx;
    static TestApp app;
    static const uint8_t req[] = "GET / HTTP/1.1\r\n\r\n";
    uint32_t srv_isn = 0U;
    uint8_t bad_frame[NET_FRAME_MAX];
    size_t n;
    ParsedTcp p;
    NetTcpConn *c;

    setup_stack(&core, &tcp, &tx, &app);
    app.rx_wnd_value = 3072U;

    /* Bad checksum segment is dropped silently. */
    n = build_tcp_frame(bad_frame, k_peer_ip, k_our_ip, 50000U, k_listen_port,
                        1000U, 0U, TCP_FL_SYN, 8192U, NULL, 0U, NULL, 0U);
    bad_frame[14U + 20U + 16U] ^= 0xFFU;
    net_core_rx_frame(&core, bad_frame, n, 10U);
    assert(tx.count == 0U);

    /* Wrong listen port replies with RST+ACK. */
    inject_tcp(&core, 50000U, 81U, 1000U, 0U, TCP_FL_SYN, 8192U,
               NULL, 0U, NULL, 0U, 15U);
    assert(tx.count == 1U);
    p = parse_tx_tcp(&tx, 0U);
    assert(p.flags == (TCP_FL_RST | TCP_FL_ACK));
    assert(p.ack == 1001U);

    /* Normal 3-way handshake advertises MSS=1460 and rx_window(). */
    capture_tx_reset(&tx);
    inject_tcp(&core, 50001U, k_listen_port, 10000U, 0U, TCP_FL_SYN, 8192U,
               NULL, 0U, NULL, 0U, 100U);
    assert(tx.count == 1U);
    p = parse_tx_tcp(&tx, 0U);
    assert(p.src_port == k_listen_port);
    assert(p.dst_port == 50001U);
    assert(p.flags == (TCP_FL_SYN | TCP_FL_ACK));
    assert(p.ack == 10001U);
    assert(p.wnd == 3072U);
    assert(p.has_mss && p.mss == 1460U);
    assert(app.accept_calls == 0U);
    srv_isn = p.seq;

    capture_tx_reset(&tx);
    inject_tcp(&core, 50001U, k_listen_port, 10001U, srv_isn + 1U, TCP_FL_ACK,
               8192U, NULL, 0U, NULL, 0U, 105U);
    assert(app.accept_calls == 1U);
    c = app.accepted[0];
    assert(c != NULL);
    assert(c->idle_timeout_ms == NET_TCP_IDLE_TIMEOUT_MS);
    assert(c->user_ctx == NULL);

    /* In-order payload invokes on_rx and ACKs with dynamic rx_window(). */
    app.rx_wnd_value = 2048U;
    capture_tx_reset(&tx);
    inject_tcp(&core, 50001U, k_listen_port, 10001U, srv_isn + 1U,
               TCP_FL_PSH | TCP_FL_ACK, 8192U, NULL, 0U,
               req, sizeof(req) - 1U, 110U);
    assert(app.rx_calls == 1U);
    assert(app.rx_total == sizeof(req) - 1U);
    assert(memcmp(app.rx_buf, req, sizeof(req) - 1U) == 0);
    assert(tx.count == 1U);
    p = parse_tx_tcp(&tx, 0U);
    assert(p.flags == TCP_FL_ACK);
    assert(p.ack == 10001U + (uint32_t)(sizeof(req) - 1U));
    assert(p.wnd == 2048U);

    /* Piggybacked payload on 3rd handshake ACK is delivered cleanly. */
    app.rx_total = 0U;
    app.rx_calls = 0U;
    capture_tx_reset(&tx);
    inject_tcp(&core, 50002U, k_listen_port, 20000U, 0U, TCP_FL_SYN, 8192U,
               NULL, 0U, NULL, 0U, 120U);
    p = parse_tx_tcp(&tx, 0U);
    srv_isn = p.seq;
    capture_tx_reset(&tx);
    inject_tcp(&core, 50002U, k_listen_port, 20001U, srv_isn + 1U,
               TCP_FL_PSH | TCP_FL_ACK, 8192U, NULL, 0U,
               (const uint8_t *)"HI", 2U, 125U);
    assert(app.accept_calls == 2U);
    assert(app.rx_calls == 1U);
    assert(app.rx_total == 2U);
    assert(memcmp(app.rx_buf, "HI", 2U) == 0);
    assert(tx.count == 1U);
    p = parse_tx_tcp(&tx, 0U);
    assert(p.ack == 20003U);

    /* on_accept returning false sends RST and does not call on_close. */
    app.accept_next = false;
    capture_tx_reset(&tx);
    inject_tcp(&core, 50003U, k_listen_port, 30000U, 0U, TCP_FL_SYN, 8192U,
               NULL, 0U, NULL, 0U, 130U);
    p = parse_tx_tcp(&tx, 0U);
    srv_isn = p.seq;
    capture_tx_reset(&tx);
    inject_tcp(&core, 50003U, k_listen_port, 30001U, srv_isn + 1U, TCP_FL_ACK,
               8192U, NULL, 0U, NULL, 0U, 135U);
    assert(tx.count == 1U);
    p = parse_tx_tcp(&tx, 0U);
    assert((p.flags & TCP_FL_RST) != 0U);
    assert(app.close_calls == 0U);
}

static void test_out_of_order_dup_ack_overlap_and_wrap(void)
{
    static NetCore core;
    static NetTcp tcp;
    static CaptureTx tx;
    static TestApp app;
    uint32_t srv_isn = 0U;
    uint32_t cli_isn = 0xFFFFFFF8U; /* Cross 32-bit wrap boundary. */
    ParsedTcp p;

    setup_stack(&core, &tcp, &tx, &app);
    (void)handshake(&core, &tx, &app, 51000U, cli_isn, &srv_isn, 100U);

    /* Out-of-order segment (seq > rcv_nxt) must NOT deliver and emits dup ACK. */
    capture_tx_reset(&tx);
    inject_tcp(&core, 51000U, k_listen_port, cli_isn + 5U, srv_isn + 1U,
               TCP_FL_PSH | TCP_FL_ACK, 8192U, NULL, 0U,
               (const uint8_t *)"WXYZ", 4U, 110U);
    assert(app.rx_calls == 0U);
    assert(tx.count == 1U);
    p = parse_tx_tcp(&tx, 0U);
    assert(p.flags == TCP_FL_ACK);
    assert(p.ack == cli_isn + 1U);

    /* Retransmitted in-order segment across 32-bit wrap delivers cleanly. */
    capture_tx_reset(&tx);
    inject_tcp(&core, 51000U, k_listen_port, cli_isn + 1U, srv_isn + 1U,
               TCP_FL_PSH | TCP_FL_ACK, 8192U, NULL, 0U,
               (const uint8_t *)"ABCDEFGH", 8U, 120U);
    assert(app.rx_calls == 1U);
    assert(app.rx_total == 8U);
    assert(memcmp(app.rx_buf, "ABCDEFGH", 8U) == 0);
    assert(tx.count == 1U);
    p = parse_tx_tcp(&tx, 0U);
    assert(p.ack == cli_isn + 9U);

    /* Partially overlapping retransmit delivers only the unseen tail bytes. */
    capture_tx_reset(&tx);
    inject_tcp(&core, 51000U, k_listen_port, cli_isn + 5U, srv_isn + 1U,
               TCP_FL_PSH | TCP_FL_ACK, 8192U, NULL, 0U,
               (const uint8_t *)"EFGHijkl", 8U, 130U);
    assert(app.rx_calls == 2U);
    assert(app.rx_total == 12U);
    assert(memcmp(app.rx_buf + 8U, "ijkl", 4U) == 0);
    assert(tx.count == 1U);
    p = parse_tx_tcp(&tx, 0U);
    assert(p.ack == cli_isn + 13U);

    /* Exact duplicate segment does not re-deliver and emits dup ACK. */
    capture_tx_reset(&tx);
    inject_tcp(&core, 51000U, k_listen_port, cli_isn + 9U, srv_isn + 1U,
               TCP_FL_PSH | TCP_FL_ACK, 8192U, NULL, 0U,
               (const uint8_t *)"ijkl", 4U, 140U);
    assert(app.rx_calls == 2U);
    assert(tx.count == 1U);
    p = parse_tx_tcp(&tx, 0U);
    assert(p.ack == cli_isn + 13U);
}

static void test_zero_window_backpressure_and_update(void)
{
    static NetCore core;
    static NetTcp tcp;
    static CaptureTx tx;
    static TestApp app;
    uint32_t srv_isn = 0U;
    NetTcpConn *c;
    ParsedTcp p;

    setup_stack(&core, &tcp, &tx, &app);
    c = handshake(&core, &tx, &app, 52000U, 1000U, &srv_isn, 100U);

    /* When rx_window() drops to 0, outgoing ACK advertises wnd = 0. */
    app.rx_wnd_value = 0U;
    capture_tx_reset(&tx);
    inject_tcp(&core, 52000U, k_listen_port, 1001U, srv_isn + 1U,
               TCP_FL_PSH | TCP_FL_ACK, 8192U, NULL, 0U,
               (const uint8_t *)"FULL", 4U, 110U);
    assert(tx.count == 1U);
    p = parse_tx_tcp(&tx, 0U);
    assert(p.flags == TCP_FL_ACK);
    assert(p.ack == 1005U);
    assert(p.wnd == 0U);

    /* Once buffer frees up, net_tcp_send_window_update() emits wnd = 4096. */
    app.rx_wnd_value = 4096U;
    capture_tx_reset(&tx);
    net_tcp_send_window_update(&tcp, c, 150U);
    assert(tx.count == 1U);
    p = parse_tx_tcp(&tx, 0U);
    assert(p.flags == TCP_FL_ACK);
    assert(p.seq == srv_isn + 1U);
    assert(p.ack == 1005U);
    assert(p.payload_len == 0U);
    assert(p.wnd == 4096U);
}

static void test_single_flight_tx_retransmit_and_abort(void)
{
    static NetCore core;
    static NetTcp tcp;
    static CaptureTx tx;
    static TestApp app;
    static const uint32_t backoffs[5] = { 250U, 500U, 1000U, 2000U, 4000U };
    uint8_t payload[NET_TCP_MSS];
    uint32_t srv_isn = 0U;
    uint32_t t;
    size_t i;
    NetTcpConn *c;
    ParsedTcp p;

    for (i = 0U; i < sizeof(payload); i++) {
        payload[i] = (uint8_t)(i & 0xFFU);
    }

    setup_stack(&core, &tcp, &tx, &app);
    c = handshake(&core, &tx, &app, 53000U, 2000U, &srv_isn, 1000U);

    assert(net_tcp_can_send(c));
    assert(!net_tcp_send(&tcp, c, payload, NET_TCP_MSS + 1U, 1000U));

    capture_tx_reset(&tx);
    assert(net_tcp_send(&tcp, c, payload, NET_TCP_MSS, 1000U));
    assert(!net_tcp_can_send(c));
    assert(!net_tcp_send(&tcp, c, payload, 10U, 1001U));
    assert(tx.count == 1U);
    p = parse_tx_tcp(&tx, 0U);
    assert(p.seq == srv_isn + 1U);
    assert(p.ack == 2001U);
    assert(p.payload_len == NET_TCP_MSS);
    assert(memcmp(p.payload, payload, NET_TCP_MSS) == 0);

    /* Retransmit after 250 ms, then ACK triggers on_tx_ready. */
    capture_tx_reset(&tx);
    net_tcp_tick(&tcp, 1249U);
    assert(tx.count == 0U);
    net_tcp_tick(&tcp, 1250U);
    assert(tx.count == 1U);
    p = parse_tx_tcp(&tx, 0U);
    assert(p.seq == srv_isn + 1U);
    assert(p.payload_len == NET_TCP_MSS);
    assert(memcmp(p.payload, payload, NET_TCP_MSS) == 0);

    capture_tx_reset(&tx);
    inject_tcp(&core, 53000U, k_listen_port, 2001U, srv_isn + 1U + NET_TCP_MSS,
               TCP_FL_ACK, 8192U, NULL, 0U, NULL, 0U, 1300U);
    assert(app.tx_ready_calls == 1U);
    assert(app.last_tx_ready == c);
    assert(net_tcp_can_send(c));

    /* Exponential backoff 250, 500, 1000, 2000, 4000 ms, then RST + abort. */
    t = 2000U;
    capture_tx_reset(&tx);
    assert(net_tcp_send(&tcp, c, (const uint8_t *)"RETRY", 5U, t));
    assert(tx.count == 1U);

    for (i = 0U; i < 5U; i++) {
        capture_tx_reset(&tx);
        net_tcp_tick(&tcp, t + backoffs[i] - 1U);
        assert(tx.count == 0U);
        t += backoffs[i];
        net_tcp_tick(&tcp, t);
        assert(tx.count == 1U);
        p = parse_tx_tcp(&tx, 0U);
        assert(p.seq == srv_isn + 1U + NET_TCP_MSS);
        assert(p.payload_len == 5U);
        assert(memcmp(p.payload, "RETRY", 5U) == 0);
        assert(app.close_calls == 0U);
    }

    /* Next RTO after 5th retry aborts with RST and on_close(aborted=true). */
    capture_tx_reset(&tx);
    net_tcp_tick(&tcp, t + 4000U);
    assert(tx.count == 1U);
    p = parse_tx_tcp(&tx, 0U);
    assert((p.flags & TCP_FL_RST) != 0U);
    assert(app.close_calls == 1U);
    assert(app.closed[0] == c);
    assert(app.closed_aborted[0] == true);
    assert(!net_tcp_can_send(c));
}

static void test_peer_mss_slicing(void)
{
    static NetCore core;
    static NetTcp tcp;
    static CaptureTx tx;
    static TestApp app;
    static const uint8_t mss_opt[4] = { 0x02U, 0x04U, 0x01U, 0xF4U }; /* MSS = 500 */
    uint8_t payload[1000];
    uint32_t srv_isn;
    size_t i;
    ParsedTcp p;
    NetTcpConn *c;

    for (i = 0U; i < sizeof(payload); i++) {
        payload[i] = (uint8_t)(i & 0xFFU);
    }

    setup_stack(&core, &tcp, &tx, &app);
    inject_tcp(&core, 53500U, k_listen_port, 500U, 0U, TCP_FL_SYN, 8192U,
               mss_opt, sizeof(mss_opt), NULL, 0U, 100U);
    p = parse_tx_tcp(&tx, 0U);
    srv_isn = p.seq;
    capture_tx_reset(&tx);
    inject_tcp(&core, 53500U, k_listen_port, 501U, srv_isn + 1U, TCP_FL_ACK,
               8192U, NULL, 0U, NULL, 0U, 101U);
    c = app.accepted[0];

    capture_tx_reset(&tx);
    assert(net_tcp_send(&tcp, c, payload, sizeof(payload), 110U));
    assert(tx.count == 1U);
    p = parse_tx_tcp(&tx, 0U);
    assert(p.payload_len == 500U);
    assert(memcmp(p.payload, payload, 500U) == 0);

    capture_tx_reset(&tx);
    inject_tcp(&core, 53500U, k_listen_port, 501U, srv_isn + 501U, TCP_FL_ACK,
               8192U, NULL, 0U, NULL, 0U, 120U);
    assert(app.tx_ready_calls == 0U);
    assert(tx.count == 1U);
    p = parse_tx_tcp(&tx, 0U);
    assert(p.seq == srv_isn + 501U);
    assert(p.payload_len == 500U);
    assert(memcmp(p.payload, payload + 500U, 500U) == 0);

    capture_tx_reset(&tx);
    inject_tcp(&core, 53500U, k_listen_port, 501U, srv_isn + 1001U, TCP_FL_ACK,
               8192U, NULL, 0U, NULL, 0U, 130U);
    assert(app.tx_ready_calls == 1U);
    assert(net_tcp_can_send(c));
}

static void test_pool_limit_time_wait_recycle_and_idle_timeout(void)
{
    static NetCore core;
    static NetTcp tcp;
    static CaptureTx tx;
    static TestApp app;
    NetTcpConn *conns[4U];
    uint32_t srv_isn[4U];
    uint32_t new_isn = 0U;
    ParsedTcp p;
    size_t i;

    setup_stack(&core, &tcp, &tx, &app);

    /* Open 4 concurrent sockets simultaneously. */
    for (i = 0U; i < 4U; i++) {
        conns[i] = handshake(&core, &tx, &app, (uint16_t)(54000U + i),
                             (uint32_t)(10000U + i * 1000U), &srv_isn[i], 100U);
        assert(conns[i] != NULL);
    }
    assert(app.accept_calls == 4U);

    /* 5th SYN while all 4 are ESTABLISHED gets immediate RST. */
    capture_tx_reset(&tx);
    inject_tcp(&core, 54999U, k_listen_port, 99000U, 0U, TCP_FL_SYN, 8192U,
               NULL, 0U, NULL, 0U, 110U);
    assert(tx.count == 1U);
    p = parse_tx_tcp(&tx, 0U);
    assert(p.flags == (TCP_FL_RST | TCP_FL_ACK));
    assert(p.dst_port == 54999U);
    assert(p.ack == 99001U);
    assert(app.close_calls == 0U);

    /* Verify all 4 active sockets remain undisturbed. */
    for (i = 0U; i < 4U; i++) {
        assert(net_tcp_can_send(conns[i]));
    }

    /* Close socket 0 into TIME_WAIT at t=200 and socket 1 into TIME_WAIT at t=300. */
    capture_tx_reset(&tx);
    net_tcp_close(&tcp, conns[0], 200U);
    assert(tx.count == 1U);
    p = parse_tx_tcp(&tx, 0U);
    assert((p.flags & TCP_FL_FIN) != 0U);
    capture_tx_reset(&tx);
    inject_tcp(&core, 54000U, k_listen_port, 10001U, srv_isn[0] + 2U,
               TCP_FL_FIN | TCP_FL_ACK, 8192U, NULL, 0U, NULL, 0U, 200U);
    assert(tx.count == 1U);
    p = parse_tx_tcp(&tx, 0U);
    assert(p.flags == TCP_FL_ACK);
    assert(app.close_calls == 1U);
    assert(app.closed[0] == conns[0] && app.closed_aborted[0] == false);

    capture_tx_reset(&tx);
    net_tcp_close(&tcp, conns[1], 300U);
    capture_tx_reset(&tx);
    inject_tcp(&core, 54001U, k_listen_port, 11001U, srv_isn[1] + 2U,
               TCP_FL_FIN | TCP_FL_ACK, 8192U, NULL, 0U, NULL, 0U, 300U);
    assert(app.close_calls == 2U);

    /* New SYN immediately reclaims oldest TIME_WAIT slot (conns[0]). */
    capture_tx_reset(&tx);
    inject_tcp(&core, 55000U, k_listen_port, 70000U, 0U, TCP_FL_SYN, 8192U,
               NULL, 0U, NULL, 0U, 400U);
    assert(tx.count == 1U);
    p = parse_tx_tcp(&tx, 0U);
    assert(p.flags == (TCP_FL_SYN | TCP_FL_ACK));
    new_isn = p.seq;
    capture_tx_reset(&tx);
    inject_tcp(&core, 55000U, k_listen_port, 70001U, new_isn + 1U, TCP_FL_ACK,
               8192U, NULL, 0U, NULL, 0U, 405U);
    assert(app.accept_calls == 5U);
    assert(app.accepted[4] == conns[0]);
    /* No spurious double on_close on TIME_WAIT reclamation. */
    assert(app.close_calls == 2U);

    /* Give conns[2] OTA timeout (30 s); conns[3] stays at default (15 s). */
    conns[2]->idle_timeout_ms = NET_TCP_OTA_TIMEOUT_MS;
    conns[0]->idle_timeout_ms = NET_TCP_OTA_TIMEOUT_MS;

    /* At t=2300 (2000 ms after conns[1] entered TIME_WAIT), conns[1] expires to CLOSED. */
    capture_tx_reset(&tx);
    net_tcp_tick(&tcp, 2300U);
    assert(tx.count == 0U);
    assert(conns[1]->state == NET_TCP_CLOSED);

    /* At t=15100 no idle close yet (last activity was 101); at t=15101 conns[3] emits FIN. */
    capture_tx_reset(&tx);
    net_tcp_tick(&tcp, 15100U);
    assert(tx.count == 0U);
    net_tcp_tick(&tcp, 15101U);
    assert(tx.count == 1U);
    p = parse_tx_tcp(&tx, 0U);
    assert(p.dst_port == 54003U);
    assert((p.flags & TCP_FL_FIN) != 0U);
    /* Complete conns[3] close so its FIN RTO doesn't fire at t=30100. */
    capture_tx_reset(&tx);
    inject_tcp(&core, 54003U, k_listen_port, 13001U, srv_isn[3] + 2U,
               TCP_FL_FIN | TCP_FL_ACK, 8192U, NULL, 0U, NULL, 0U, 15102U);
    assert(tx.count == 1U);
    /* conns[2] (30 s timeout) is still open and sendable. */
    assert(net_tcp_can_send(conns[2]));

    /* At t=30100 no idle close yet; at t=30101 conns[2] emits FIN. */
    capture_tx_reset(&tx);
    net_tcp_tick(&tcp, 30100U);
    assert(tx.count == 0U);
    net_tcp_tick(&tcp, 30101U);
    assert(tx.count == 1U);
    p = parse_tx_tcp(&tx, 0U);
    assert(p.dst_port == 54002U);
    assert((p.flags & TCP_FL_FIN) != 0U);
}

static void test_graceful_fin_both_directions_and_link_down(void)
{
    static NetCore core;
    static NetTcp tcp;
    static CaptureTx tx;
    static TestApp app;
    uint32_t srv_isn_a = 0U;
    uint32_t srv_isn_b = 0U;
    uint32_t srv_isn_c = 0U;
    NetTcpConn *ca;
    NetTcpConn *cb;
    NetTcpConn *cc;
    ParsedTcp p;

    setup_stack(&core, &tcp, &tx, &app);

    /* A: Client-initiated close (CLOSE_WAIT -> send + fin_pending -> LAST_ACK -> CLOSED). */
    ca = handshake(&core, &tx, &app, 56000U, 1000U, &srv_isn_a, 100U);
    ca->user_ctx = &srv_isn_a;
    capture_tx_reset(&tx);
    inject_tcp(&core, 56000U, k_listen_port, 1001U, srv_isn_a + 1U,
               TCP_FL_FIN | TCP_FL_ACK, 8192U, NULL, 0U, NULL, 0U, 110U);
    assert(tx.count == 1U);
    p = parse_tx_tcp(&tx, 0U);
    assert(p.flags == TCP_FL_ACK);
    assert(p.ack == 1002U);
    assert(app.close_calls == 0U);

    capture_tx_reset(&tx);
    assert(net_tcp_send(&tcp, ca, (const uint8_t *)"BYE", 3U, 120U));
    net_tcp_close(&tcp, ca, 120U);
    assert(tx.count == 1U);
    p = parse_tx_tcp(&tx, 0U);
    assert((p.flags & TCP_FL_FIN) == 0U); /* FIN queued behind in-flight data. */
    assert(p.payload_len == 3U);
    assert(!net_tcp_can_send(ca));

    /* ACKing data automatically transmits queued FIN (CLOSE_WAIT -> LAST_ACK). */
    capture_tx_reset(&tx);
    inject_tcp(&core, 56000U, k_listen_port, 1002U, srv_isn_a + 4U,
               TCP_FL_ACK, 8192U, NULL, 0U, NULL, 0U, 130U);
    assert(app.tx_ready_calls == 0U); /* Already closing; do not call on_tx_ready. */
    assert(tx.count == 1U);
    p = parse_tx_tcp(&tx, 0U);
    assert((p.flags & TCP_FL_FIN) != 0U);
    assert(p.seq == srv_isn_a + 4U);

    /* Peer ACKs our FIN -> CLOSED + on_close(aborted=false). */
    capture_tx_reset(&tx);
    inject_tcp(&core, 56000U, k_listen_port, 1002U, srv_isn_a + 5U,
               TCP_FL_ACK, 8192U, NULL, 0U, NULL, 0U, 140U);
    assert(app.close_calls == 1U);
    assert(app.closed[0] == ca && app.closed_aborted[0] == false);
    assert(app.closed_user_ctx[0] == &srv_isn_a);
    assert(ca->user_ctx == NULL);

    /* B: Server-initiated close with fin_pending (FIN_WAIT_1 -> FIN_WAIT_2 -> TIME_WAIT). */
    cb = handshake(&core, &tx, &app, 56001U, 2000U, &srv_isn_b, 200U);
    cb->user_ctx = &srv_isn_b;
    capture_tx_reset(&tx);
    assert(net_tcp_send(&tcp, cb, (const uint8_t *)"OK", 2U, 210U));
    net_tcp_close(&tcp, cb, 210U);
    assert(tx.count == 1U);
    p = parse_tx_tcp(&tx, 0U);
    assert((p.flags & TCP_FL_FIN) == 0U);
    assert(p.payload_len == 2U);

    capture_tx_reset(&tx);
    inject_tcp(&core, 56001U, k_listen_port, 2001U, srv_isn_b + 3U,
               TCP_FL_ACK, 8192U, NULL, 0U, NULL, 0U, 220U);
    assert(tx.count == 1U);
    p = parse_tx_tcp(&tx, 0U);
    assert((p.flags & TCP_FL_FIN) != 0U);
    assert(p.seq == srv_isn_b + 3U);

    capture_tx_reset(&tx);
    inject_tcp(&core, 56001U, k_listen_port, 2001U, srv_isn_b + 4U,
               TCP_FL_ACK, 8192U, NULL, 0U, NULL, 0U, 230U);
    assert(tx.count == 0U);
    assert(app.close_calls == 1U);

    capture_tx_reset(&tx);
    inject_tcp(&core, 56001U, k_listen_port, 2001U, srv_isn_b + 4U,
               TCP_FL_FIN | TCP_FL_ACK, 8192U, NULL, 0U, NULL, 0U, 240U);
    assert(tx.count == 1U);
    p = parse_tx_tcp(&tx, 0U);
    assert(p.flags == TCP_FL_ACK);
    assert(p.ack == 2002U);
    assert(app.close_calls == 2U);
    assert(app.closed[1] == cb && app.closed_aborted[1] == false);
    assert(app.closed_user_ctx[1] == &srv_isn_b);
    assert(cb->user_ctx == NULL);

    /* C: Simultaneous close (FIN_WAIT_1 -> CLOSING -> TIME_WAIT) + link-down abort. */
    cc = handshake(&core, &tx, &app, 56002U, 3000U, &srv_isn_c, 300U);
    capture_tx_reset(&tx);
    net_tcp_close(&tcp, cc, 310U);
    assert(tx.count == 1U);
    p = parse_tx_tcp(&tx, 0U);
    assert((p.flags & TCP_FL_FIN) != 0U);

    capture_tx_reset(&tx);
    inject_tcp(&core, 56002U, k_listen_port, 3001U, srv_isn_c + 1U,
               TCP_FL_FIN | TCP_FL_ACK, 8192U, NULL, 0U, NULL, 0U, 320U);
    assert(tx.count == 1U);
    p = parse_tx_tcp(&tx, 0U);
    assert(p.flags == TCP_FL_ACK);
    assert(p.ack == 3002U);
    assert(app.close_calls == 2U); /* Still waiting for ACK of our FIN. */

    capture_tx_reset(&tx);
    inject_tcp(&core, 56002U, k_listen_port, 3002U, srv_isn_c + 2U,
               TCP_FL_ACK, 8192U, NULL, 0U, NULL, 0U, 330U);
    assert(app.close_calls == 3U);
    assert(app.closed[2] == cc && app.closed_aborted[2] == false);

    /* Link-down aborts all remaining active sockets cleanly without TX. */
    ca = handshake(&core, &tx, &app, 56010U, 4000U, &srv_isn_a, 400U);
    cb = handshake(&core, &tx, &app, 56011U, 5000U, &srv_isn_b, 400U);
    capture_tx_reset(&tx);
    net_tcp_on_link(&tcp, false);
    assert(tx.count == 0U);
    assert(app.close_calls == 5U);
    assert(app.closed_aborted[3] == true);
    assert(app.closed_aborted[4] == true);
    assert(!net_tcp_can_send(ca));
    assert(!net_tcp_can_send(cb));

    /* Explicit net_tcp_abort() emits RST and invokes on_close(aborted=true). */
    net_tcp_on_link(&tcp, true);
    cc = handshake(&core, &tx, &app, 56012U, 6000U, &srv_isn_c, 500U);
    cc->user_ctx = &srv_isn_c;
    capture_tx_reset(&tx);
    net_tcp_abort(&tcp, cc);
    assert(tx.count == 1U);
    p = parse_tx_tcp(&tx, 0U);
    assert((p.flags & TCP_FL_RST) != 0U);
    assert(app.close_calls == 6U);
    assert(app.closed[5] == cc && app.closed_aborted[5] == true);
    assert(app.closed_user_ctx[5] == &srv_isn_c);
    assert(cc->user_ctx == NULL);
}

static void test_peer_snd_wnd_slicing_and_zero_window(void)
{
    static NetCore core;
    static NetTcp tcp;
    static CaptureTx tx;
    static TestApp app;
    uint8_t payload[700];
    uint32_t srv_isn;
    size_t i;
    ParsedTcp p;
    NetTcpConn *c;

    for (i = 0U; i < sizeof(payload); i++) {
        payload[i] = (uint8_t)((i * 3U) & 0xFFU);
    }

    setup_stack(&core, &tcp, &tx, &app);

    /* Peer advertises small window = 300 (< peer_mss 1460). */
    inject_tcp(&core, 53600U, k_listen_port, 900U, 0U, TCP_FL_SYN, 300U,
               NULL, 0U, NULL, 0U, 100U);
    p = parse_tx_tcp(&tx, 0U);
    srv_isn = p.seq;
    capture_tx_reset(&tx);
    inject_tcp(&core, 53600U, k_listen_port, 901U, srv_isn + 1U, TCP_FL_ACK,
               300U, NULL, 0U, NULL, 0U, 101U);
    c = app.accepted[0];

    /* Send 700 B: first flight must be clamped to snd_wnd = 300 B. */
    capture_tx_reset(&tx);
    assert(net_tcp_send(&tcp, c, payload, sizeof(payload), 110U));
    assert(tx.count == 1U);
    p = parse_tx_tcp(&tx, 0U);
    assert(p.seq == srv_isn + 1U);
    assert(p.payload_len == 300U);
    assert(memcmp(p.payload, payload, 300U) == 0);

    /* ACK 300 B with snd_wnd = 250: next flight must be clamped to 250 B. */
    capture_tx_reset(&tx);
    inject_tcp(&core, 53600U, k_listen_port, 901U, srv_isn + 301U, TCP_FL_ACK,
               250U, NULL, 0U, NULL, 0U, 120U);
    assert(app.tx_ready_calls == 0U);
    assert(tx.count == 1U);
    p = parse_tx_tcp(&tx, 0U);
    assert(p.seq == srv_isn + 301U);
    assert(p.payload_len == 250U);
    assert(memcmp(p.payload, payload + 300U, 250U) == 0);

    /* ACK 250 B with snd_wnd = 0: engine must pause without transmitting. */
    capture_tx_reset(&tx);
    inject_tcp(&core, 53600U, k_listen_port, 901U, srv_isn + 551U, TCP_FL_ACK,
               0U, NULL, 0U, NULL, 0U, 130U);
    assert(tx.count == 0U);
    assert(app.tx_ready_calls == 0U);
    assert(!net_tcp_can_send(c));

    /* Advancing past normal RTO while snd_wnd == 0 must not burst data. */
    net_tcp_tick(&tcp, 630U);
    assert(tx.count == 0U);

    /* Pure window-update ACK (ack == snd_una, wnd = 500) resumes final 150 B. */
    capture_tx_reset(&tx);
    inject_tcp(&core, 53600U, k_listen_port, 901U, srv_isn + 551U, TCP_FL_ACK,
               500U, NULL, 0U, NULL, 0U, 700U);
    assert(tx.count == 1U);
    p = parse_tx_tcp(&tx, 0U);
    assert(p.seq == srv_isn + 551U);
    assert(p.payload_len == 150U);
    assert(memcmp(p.payload, payload + 550U, 150U) == 0);

    /* ACK final 150 B -> on_tx_ready fires. */
    capture_tx_reset(&tx);
    inject_tcp(&core, 53600U, k_listen_port, 901U, srv_isn + 701U, TCP_FL_ACK,
               500U, NULL, 0U, NULL, 0U, 710U);
    assert(app.tx_ready_calls == 1U);
    assert(net_tcp_can_send(c));

    /* Calling net_tcp_send() while snd_wnd == 0 holds data until timeout abort. */
    inject_tcp(&core, 53600U, k_listen_port, 901U, srv_isn + 701U, TCP_FL_ACK,
               0U, NULL, 0U, NULL, 0U, 720U);
    capture_tx_reset(&tx);
    assert(net_tcp_send(&tcp, c, (const uint8_t *)"HOLD", 4U, 730U));
    assert(tx.count == 0U);
    assert(!net_tcp_can_send(c));
    net_tcp_tick(&tcp, 730U + NET_TCP_IDLE_TIMEOUT_MS - 1U);
    assert(tx.count == 0U);
    net_tcp_tick(&tcp, 730U + NET_TCP_IDLE_TIMEOUT_MS);
    assert(tx.count == 1U);
    p = parse_tx_tcp(&tx, 0U);
    assert((p.flags & TCP_FL_RST) != 0U);
    assert(app.close_calls == 1U);
    assert(app.closed[0] == c && app.closed_aborted[0] == true);
}

static void test_on_accept_reentrant_abort(void)
{
    static NetCore core;
    static NetTcp tcp;
    static CaptureTx tx;
    static TestApp app;
    uint32_t srv_isn;
    ParsedTcp p;
    NetTcpConn *c;

    setup_stack(&core, &tcp, &tx, &app);
    app.tcp = &tcp;
    app.abort_in_accept = true;
    app.accept_next = true;

    inject_tcp(&core, 53700U, k_listen_port, 4000U, 0U, TCP_FL_SYN, 8192U,
               NULL, 0U, NULL, 0U, 100U);
    p = parse_tx_tcp(&tx, 0U);
    srv_isn = p.seq;

    /* 3rd handshake ACK carries piggybacked payload while on_accept aborts. */
    capture_tx_reset(&tx);
    inject_tcp(&core, 53700U, k_listen_port, 4001U, srv_isn + 1U,
               TCP_FL_PSH | TCP_FL_ACK, 8192U, NULL, 0U,
               (const uint8_t *)"SHOULD_NOT_RX", 13U, 105U);
    assert(app.accept_calls == 1U);
    c = app.accepted[0];
    assert(c != NULL);
    assert(c->state == NET_TCP_CLOSED);
    assert(c->app_open == false);
    assert(app.rx_calls == 0U);
    assert(app.close_calls == 0U);
    assert(tx.count == 1U);
    p = parse_tx_tcp(&tx, 0U);
    assert((p.flags & TCP_FL_RST) != 0U);

    /* Slot remains clean and reusable by a subsequent connection. */
    app.abort_in_accept = false;
    (void)handshake(&core, &tx, &app, 53701U, 5000U, &srv_isn, 200U);
    assert(app.accepted[1] == c);
    assert(c->state == NET_TCP_ESTABLISHED);
    assert(c->app_open == true);
}

static void test_piggybacked_ack_and_data_acks_new_rx(void)
{
    static NetCore core;
    static NetTcp tcp;
    static CaptureTx tx;
    static TestApp app;
    static const uint8_t mss_opt[4] = { 0x02U, 0x04U, 0x01U, 0xF4U }; /* MSS = 500 */
    uint8_t payload[1000];
    uint32_t srv_isn;
    size_t i;
    ParsedTcp p0;
    ParsedTcp p1;
    NetTcpConn *c;

    for (i = 0U; i < sizeof(payload); i++) {
        payload[i] = (uint8_t)((i * 7U) & 0xFFU);
    }

    setup_stack(&core, &tcp, &tx, &app);

    /* Establish connection with MSS=500 so a 1000 B send splits into two chunks. */
    inject_tcp(&core, 53800U, k_listen_port, 6000U, 0U, TCP_FL_SYN, 8192U,
               mss_opt, sizeof(mss_opt), NULL, 0U, 100U);
    p0 = parse_tx_tcp(&tx, 0U);
    srv_isn = p0.seq;
    capture_tx_reset(&tx);
    inject_tcp(&core, 53800U, k_listen_port, 6001U, srv_isn + 1U, TCP_FL_ACK,
               8192U, NULL, 0U, NULL, 0U, 101U);
    c = app.accepted[0];

    /* Send first 500 B chunk (rcv_nxt is still 6001). */
    capture_tx_reset(&tx);
    assert(net_tcp_send(&tcp, c, payload, sizeof(payload), 110U));
    assert(tx.count == 1U);
    p0 = parse_tx_tcp(&tx, 0U);
    assert(p0.seq == srv_isn + 1U && p0.payload_len == 500U && p0.ack == 6001U);

    /*
     * Peer sends piggybacked ACK + DATA: ACKs first 500 B (triggering 2nd chunk
     * with pre-RX rcv_nxt=6001) AND delivers 6 new in-order RX bytes (6001..6007).
     * TCP must still emit an ACK reflecting the updated rcv_nxt=6007.
     */
    capture_tx_reset(&tx);
    inject_tcp(&core, 53800U, k_listen_port, 6001U, srv_isn + 501U,
               TCP_FL_PSH | TCP_FL_ACK, 8192U, NULL, 0U,
               (const uint8_t *)"PIGGY!", 6U, 120U);
    assert(app.rx_calls == 1U);
    assert(app.rx_total == 6U);
    assert(memcmp(app.rx_buf, "PIGGY!", 6U) == 0);
    assert(tx.count == 2U);
    p0 = parse_tx_tcp(&tx, 0U);
    p1 = parse_tx_tcp(&tx, 1U);
    assert(p0.seq == srv_isn + 501U && p0.payload_len == 500U);
    assert(memcmp(p0.payload, payload + 500U, 500U) == 0);
    assert(p1.flags == TCP_FL_ACK && p1.payload_len == 0U);
    assert(p1.seq == srv_isn + 1001U && p1.ack == 6007U);

    /*
     * Same check when process_conn_ack() transmits a queued FIN before RX runs:
     * peer ACKs 2nd 500 B chunk AND sends 4 more bytes (6007..6011).
     */
    net_tcp_close(&tcp, c, 125U);
    capture_tx_reset(&tx);
    inject_tcp(&core, 53800U, k_listen_port, 6007U, srv_isn + 1001U,
               TCP_FL_PSH | TCP_FL_ACK, 8192U, NULL, 0U,
               (const uint8_t *)"TAIL", 4U, 130U);
    assert(app.rx_calls == 2U);
    assert(app.rx_total == 10U);
    assert(memcmp(app.rx_buf + 6U, "TAIL", 4U) == 0);
    assert(tx.count == 2U);
    p0 = parse_tx_tcp(&tx, 0U);
    p1 = parse_tx_tcp(&tx, 1U);
    assert((p0.flags & TCP_FL_FIN) != 0U && p0.seq == srv_isn + 1001U);
    assert(p1.flags == TCP_FL_ACK && p1.payload_len == 0U);
    assert(p1.seq == srv_isn + 1002U && p1.ack == 6011U);
}

static void inject_tcp_from(NetCore *core, uint32_t src_ip,
                            uint16_t src_port, uint16_t dst_port,
                            uint32_t seq, uint32_t ack, uint8_t flags,
                            uint16_t wnd, const uint8_t *payload,
                            size_t payload_len, uint32_t now_ms)
{
    uint8_t frame[NET_FRAME_MAX];
    size_t n = build_tcp_frame(frame, src_ip, k_our_ip, src_port, dst_port,
                               seq, ack, flags, wnd, NULL, 0U,
                               payload, payload_len);
    net_core_rx_frame(core, frame, n, now_ms);
}

static void warm_arp(NetCore *core, CaptureTx *tx, uint32_t ip, const uint8_t mac[6])
{
    uint8_t arp[60];

    memset(arp, 0, sizeof(arp));
    memcpy(arp + 0U, k_our_mac, 6U);
    memcpy(arp + 6U, mac, 6U);
    net_put_be16(arp + 12U, 0x0806U);
    net_put_be16(arp + 14U, 1U);
    net_put_be16(arp + 16U, 0x0800U);
    arp[18U] = 6U;
    arp[19U] = 4U;
    net_put_be16(arp + 20U, 2U);
    memcpy(arp + 22U, mac, 6U);
    net_put_be32(arp + 28U, ip);
    memcpy(arp + 32U, k_our_mac, 6U);
    net_put_be32(arp + 38U, k_our_ip);
    net_core_rx_frame(core, arp, sizeof(arp), 0U);
    capture_tx_reset(tx);
}

static NetTcpConn *handshake_port_ip(NetCore *core, CaptureTx *tx, TestApp *app,
                                     uint32_t src_ip, uint16_t src_port,
                                     uint16_t dst_port, uint32_t cli_isn,
                                     uint32_t *out_srv_isn, uint32_t now_ms)
{
    ParsedTcp sa;
    uint32_t prev_accept = app->accept_calls;

    capture_tx_reset(tx);
    inject_tcp_from(core, src_ip, src_port, dst_port, cli_isn, 0U, TCP_FL_SYN,
                    8192U, NULL, 0U, now_ms);
    assert(tx->count == 1U);
    sa = parse_tx_tcp(tx, 0U);
    assert(sa.flags == (TCP_FL_SYN | TCP_FL_ACK));
    assert(sa.src_port == dst_port);
    assert(sa.dst_port == src_port);
    assert(sa.dst_ip == src_ip);
    assert(sa.ack == cli_isn + 1U);
    *out_srv_isn = sa.seq;

    capture_tx_reset(tx);
    inject_tcp_from(core, src_ip, src_port, dst_port, cli_isn + 1U,
                    sa.seq + 1U, TCP_FL_ACK, 8192U, NULL, 0U, now_ms + 1U);
    assert(app->accept_calls == prev_accept + 1U);
    assert(tx->count == 0U);
    return app->accepted[prev_accept % 8U];
}

static void test_multi_listener_routing_and_pool_isolation(void)
{
    static NetCore core;
    static NetTcp tcp;
    static CaptureTx tx;
    static TestApp http_app;
    static TestApp con_app;
    NetTcpConn *http_conns[4];
    uint32_t http_isn[4];
    NetTcpConn *con_conn;
    uint32_t con_isn = 0U;
    ParsedTcp p;
    size_t i;

    setup_stack(&core, &tcp, &tx, &http_app);
    memset(&con_app, 0, sizeof(con_app));
    con_app.accept_next = true;
    con_app.rx_wnd_value = 1460U;

    assert(!net_tcp_add_listener(&tcp, 80U, 1U, 0U, true, &k_cbs, &con_app));
    assert(!net_tcp_add_listener(&tcp, 0U, 1U, 0U, true, &k_cbs, &con_app));
    assert(!net_tcp_add_listener(&tcp, 2323U, 0U, 0U, true, &k_cbs, &con_app));
    assert(net_tcp_add_listener(&tcp, 2323U, 1U, 0U, true, &k_cbs, &con_app));
    assert(!net_tcp_add_listener(&tcp, 8080U, 1U, 0U, false, &k_cbs, &con_app));

    /* Fill all 4 port-80 slots. */
    for (i = 0U; i < 4U; i++) {
        http_conns[i] = handshake_port_ip(&core, &tx, &http_app, k_peer_ip,
                                          (uint16_t)(57000U + i), 80U,
                                          (uint32_t)(1000U + i * 500U),
                                          &http_isn[i], 100U);
        assert(http_conns[i] != NULL);
    }
    assert(http_app.accept_calls == 4U);
    assert(con_app.accept_calls == 0U);

    /* Port 2323 still gets the 5th slot in the global pool. */
    con_conn = handshake_port_ip(&core, &tx, &con_app, k_peer_ip, 57100U,
                                 2323U, 9000U, &con_isn, 110U);
    assert(con_conn != NULL);
    assert(con_conn->idle_timeout_ms == 0U);
    assert(con_app.accept_calls == 1U);
    assert(http_app.accept_calls == 4U);

    /* 5th port-80 SYN gets RST without disturbing port 80 or port 2323. */
    capture_tx_reset(&tx);
    inject_tcp_from(&core, k_peer_ip, 57099U, 80U, 42000U, 0U, TCP_FL_SYN,
                    8192U, NULL, 0U, 120U);
    assert(tx.count == 1U);
    p = parse_tx_tcp(&tx, 0U);
    assert(p.flags == (TCP_FL_RST | TCP_FL_ACK));
    assert(p.src_port == 80U && p.dst_port == 57099U);
    assert(http_app.close_calls == 0U);
    assert(con_app.close_calls == 0U);
    assert(net_tcp_can_send(con_conn));
    for (i = 0U; i < 4U; i++) {
        assert(net_tcp_can_send(http_conns[i]));
    }

    /* Data routes strictly to the owning listener's callbacks. */
    capture_tx_reset(&tx);
    inject_tcp_from(&core, k_peer_ip, 57000U, 80U, 1001U, http_isn[0] + 1U,
                    TCP_FL_PSH | TCP_FL_ACK, 8192U,
                    (const uint8_t *)"HTTP", 4U, 130U);
    inject_tcp_from(&core, k_peer_ip, 57100U, 2323U, 9001U, con_isn + 1U,
                    TCP_FL_PSH | TCP_FL_ACK, 8192U,
                    (const uint8_t *)"CON!", 4U, 131U);
    assert(http_app.rx_total == 4U && memcmp(http_app.rx_buf, "HTTP", 4U) == 0);
    assert(con_app.rx_total == 4U && memcmp(con_app.rx_buf, "CON!", 4U) == 0);

    /* Close routes strictly to the owning listener's on_close. */
    capture_tx_reset(&tx);
    net_tcp_close(&tcp, con_conn, 140U);
    inject_tcp_from(&core, k_peer_ip, 57100U, 2323U, 9005U, con_isn + 2U,
                    TCP_FL_FIN | TCP_FL_ACK, 8192U, NULL, 0U, 141U);
    assert(con_app.close_calls == 1U);
    assert(http_app.close_calls == 0U);
}

static void test_listener_zero_idle_timeout_survives(void)
{
    static NetCore core;
    static NetTcp tcp;
    static CaptureTx tx;
    static TestApp http_app;
    static TestApp con_app;
    NetTcpConn *hc;
    NetTcpConn *cc;
    uint32_t h_isn = 0U;
    uint32_t c_isn = 0U;
    uint32_t t;
    ParsedTcp p;

    setup_stack(&core, &tcp, &tx, &http_app);
    memset(&con_app, 0, sizeof(con_app));
    con_app.accept_next = true;
    con_app.rx_wnd_value = 1460U;
    assert(net_tcp_add_listener(&tcp, 2323U, 1U, 0U, true, &k_cbs, &con_app));

    hc = handshake_port_ip(&core, &tx, &http_app, k_peer_ip, 58000U, 80U,
                           1000U, &h_isn, 100U);
    cc = handshake_port_ip(&core, &tx, &con_app, k_peer_ip, 58001U, 2323U,
                           2000U, &c_isn, 100U);

    /* Port 80 expires at 15 s idle; port 2323 survives 60 s idle. */
    capture_tx_reset(&tx);
    net_tcp_tick(&tcp, 101U + NET_TCP_IDLE_TIMEOUT_MS);
    assert(tx.count == 1U);
    p = parse_tx_tcp(&tx, 0U);
    assert(p.src_port == 80U && p.dst_port == 58000U);
    assert((p.flags & TCP_FL_FIN) != 0U);
    inject_tcp_from(&core, k_peer_ip, 58000U, 80U, 1001U, h_isn + 2U,
                    TCP_FL_FIN | TCP_FL_ACK, 8192U, NULL, 0U,
                    102U + NET_TCP_IDLE_TIMEOUT_MS);
    assert(http_app.close_calls == 1U);
    assert(con_app.close_calls == 0U);
    (void)hc;

    capture_tx_reset(&tx);
    for (t = 20000U; t <= 60200U; t += 10000U) {
        net_tcp_tick(&tcp, t);
    }
    assert(tx.count == 0U);
    assert(con_app.close_calls == 0U);
    assert(cc->state == NET_TCP_ESTABLISHED);
    assert(net_tcp_can_send(cc));
    assert(net_tcp_send(&tcp, cc, (const uint8_t *)"ALIVE", 5U, 60200U));
    assert(tx.count == 1U);
}

static void test_listener_takeover_on_full(void)
{
    static const uint8_t k_peer2_mac[6] = { 0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU, 0x02U };
    static const uint32_t k_peer2_ip = TEST_IP(192, 168, 1, 101);
    static NetCore core;
    static NetTcp tcp;
    static CaptureTx tx;
    static TestApp http_app;
    static TestApp con_app;
    NetTcpConn *hc;
    NetTcpConn *c1;
    NetTcpConn *c2;
    uint32_t h_isn = 0U;
    uint32_t isn1 = 0U;
    uint32_t isn2 = 0U;
    ParsedTcp p0;
    ParsedTcp p1;

    setup_stack(&core, &tcp, &tx, &http_app);
    warm_arp(&core, &tx, k_peer2_ip, k_peer2_mac);
    memset(&con_app, 0, sizeof(con_app));
    con_app.accept_next = true;
    con_app.rx_wnd_value = 1460U;
    assert(net_tcp_add_listener(&tcp, 2323U, 1U, 0U, true, &k_cbs, &con_app));

    hc = handshake_port_ip(&core, &tx, &http_app, k_peer_ip, 58100U, 80U,
                           500U, &h_isn, 100U);
    c1 = handshake_port_ip(&core, &tx, &con_app, k_peer_ip, 58101U, 2323U,
                           1000U, &isn1, 110U);
    c1->user_ctx = &isn1;

    /* Peer 2 SYN takes over Peer 1's slot: RST to Peer 1 + on_close(aborted=true) + SYN|ACK to Peer 2. */
    capture_tx_reset(&tx);
    inject_tcp_from(&core, k_peer2_ip, 58102U, 2323U, 2000U, 0U, TCP_FL_SYN,
                    8192U, NULL, 0U, 500U);
    assert(con_app.close_calls == 1U);
    assert(con_app.closed[0] == c1);
    assert(con_app.closed_aborted[0] == true);
    assert(con_app.closed_user_ctx[0] == &isn1);
    assert(http_app.close_calls == 0U);
    assert(tx.count == 2U);
    p0 = parse_tx_tcp(&tx, 0U);
    p1 = parse_tx_tcp(&tx, 1U);
    assert(p0.flags == (TCP_FL_RST | TCP_FL_ACK));
    assert(p0.dst_ip == k_peer_ip && p0.dst_port == 58101U && p0.src_port == 2323U);
    assert(p1.flags == (TCP_FL_SYN | TCP_FL_ACK));
    assert(p1.dst_ip == k_peer2_ip && p1.dst_port == 58102U && p1.src_port == 2323U);
    isn2 = p1.seq;

    capture_tx_reset(&tx);
    inject_tcp_from(&core, k_peer2_ip, 58102U, 2323U, 2001U, isn2 + 1U,
                    TCP_FL_ACK, 8192U, NULL, 0U, 505U);
    assert(con_app.accept_calls == 2U);
    c2 = con_app.accepted[1];
    assert(net_tcp_can_send(c2));
    assert(net_tcp_can_send(hc));

    /* Half-open SYN_RCVD takeover: old SYN_RCVD aborted with RST, no spurious on_close. */
    capture_tx_reset(&tx);
    net_tcp_close(&tcp, c2, 600U);
    inject_tcp_from(&core, k_peer2_ip, 58102U, 2323U, 2001U, isn2 + 2U,
                    TCP_FL_FIN | TCP_FL_ACK, 8192U, NULL, 0U, 601U);
    assert(con_app.close_calls == 2U);

    capture_tx_reset(&tx);
    inject_tcp_from(&core, k_peer_ip, 58103U, 2323U, 3000U, 0U, TCP_FL_SYN,
                    8192U, NULL, 0U, 700U);
    assert(tx.count == 1U);
    capture_tx_reset(&tx);
    inject_tcp_from(&core, k_peer2_ip, 58104U, 2323U, 4000U, 0U, TCP_FL_SYN,
                    8192U, NULL, 0U, 710U);
    assert(con_app.close_calls == 2U);
    assert(tx.count == 2U);
    p0 = parse_tx_tcp(&tx, 0U);
    p1 = parse_tx_tcp(&tx, 1U);
    assert(p0.flags == (TCP_FL_RST | TCP_FL_ACK) && p0.dst_port == 58103U);
    assert(p1.flags == (TCP_FL_SYN | TCP_FL_ACK) && p1.dst_port == 58104U);
}

static void test_close_listener_conns_selective(void)
{
    static NetCore core;
    static NetTcp tcp;
    static CaptureTx tx;
    static TestApp http_app;
    static TestApp con_app;
    NetTcpConn *hc1;
    NetTcpConn *hc2;
    NetTcpConn *cc;
    uint32_t h1_isn = 0U;
    uint32_t h2_isn = 0U;
    uint32_t c_isn = 0U;
    ParsedTcp p;

    setup_stack(&core, &tcp, &tx, &http_app);
    memset(&con_app, 0, sizeof(con_app));
    con_app.accept_next = true;
    con_app.rx_wnd_value = 1460U;
    assert(net_tcp_add_listener(&tcp, 2323U, 1U, 0U, true, &k_cbs, &con_app));

    hc1 = handshake_port_ip(&core, &tx, &http_app, k_peer_ip, 59000U, 80U,
                            1000U, &h1_isn, 100U);
    hc2 = handshake_port_ip(&core, &tx, &http_app, k_peer_ip, 59001U, 80U,
                            2000U, &h2_isn, 100U);
    cc = handshake_port_ip(&core, &tx, &con_app, k_peer_ip, 59002U, 2323U,
                           3000U, &c_isn, 100U);

    capture_tx_reset(&tx);
    net_tcp_close_listener_conns(&tcp, 2323U, 500U);
    assert(tx.count == 1U);
    p = parse_tx_tcp(&tx, 0U);
    assert((p.flags & TCP_FL_FIN) != 0U);
    assert(p.src_port == 2323U && p.dst_port == 59002U);
    assert(net_tcp_can_send(hc1));
    assert(net_tcp_can_send(hc2));
    assert(!net_tcp_can_send(cc));

    capture_tx_reset(&tx);
    inject_tcp_from(&core, k_peer_ip, 59002U, 2323U, 3001U, c_isn + 2U,
                    TCP_FL_FIN | TCP_FL_ACK, 8192U, NULL, 0U, 505U);
    assert(con_app.close_calls == 1U);
    assert(http_app.close_calls == 0U);
    assert(net_tcp_can_send(hc1));
    assert(net_tcp_can_send(hc2));
}

static void test_outbound_client_handshake_data_window_and_fin(void)
{
    static NetCore core;
    static NetTcp tcp;
    static CaptureTx tx;
    static TestApp http_app;
    static TestApp cli_app;
    static const uint8_t mss_opt[4] = { 0x02U, 0x04U, 0x01U, 0xF4U }; /* MSS = 500 */
    static const uint8_t get_req[] = "GET /stream HTTP/1.0\r\nHost: x\r\n\r\n";
    static const uint8_t chunk1[] = "ICY 200 OK\r\n\r\n";
    static const uint8_t chunk2[] = "MP3DATA!";
    NetTcpConn *c;
    NetTcpConn *c2;
    uint16_t eph1;
    uint32_t cli_isn;
    uint32_t srv_isn = 0x55000000U;
    ParsedTcp p;

    assert(NET_TCP_MAX_CONNS == 5U);
    setup_stack(&core, &tcp, &tx, &http_app);
    memset(&cli_app, 0, sizeof(cli_app));
    cli_app.accept_next = true;
    cli_app.rx_wnd_value = 2048U;

    /* Invalid arguments are rejected. */
    assert(net_tcp_connect(NULL, k_peer_ip, 8000U, 10000U, &k_cbs, &cli_app, 100U) == NULL);
    assert(net_tcp_connect(&tcp, 0U, 8000U, 10000U, &k_cbs, &cli_app, 100U) == NULL);
    assert(net_tcp_connect(&tcp, k_peer_ip, 0U, 10000U, &k_cbs, &cli_app, 100U) == NULL);
    assert(net_tcp_connect(&tcp, k_peer_ip, 8000U, 10000U, NULL, &cli_app, 100U) == NULL);

    /* Link down rejects outbound connect; re-warm ARP after link bounce. */
    net_core_set_link(&core, false);
    assert(net_tcp_connect(&tcp, k_peer_ip, 8000U, 10000U, &k_cbs, &cli_app, 100U) == NULL);
    net_core_set_link(&core, true);
    warm_arp(&core, &tx, k_peer_ip, k_peer_mac);

    /* Valid connect emits pure SYN with MSS option from ephemeral port 49152..65535. */
    capture_tx_reset(&tx);
    c = net_tcp_connect(&tcp, k_peer_ip, 8000U, 10000U, &k_cbs, &cli_app, 1000U);
    assert(c != NULL);
    assert(c->state == NET_TCP_SYN_SENT);
    assert(c->listener_idx == NET_TCP_CLIENT_LISTENER);
    assert(tx.count == 1U);
    p = parse_tx_tcp(&tx, 0U);
    assert(p.dst_ip == k_peer_ip);
    assert(p.dst_port == 8000U);
    assert(p.src_port >= 49152U);
    assert(p.flags == TCP_FL_SYN);
    assert(p.has_mss && p.mss == NET_TCP_MSS);
    assert(p.wnd == 2048U);
    eph1 = p.src_port;
    cli_isn = p.seq;
    assert(cli_app.accept_calls == 0U);

    /* Second concurrent outbound client is rejected cleanly. */
    assert(net_tcp_connect(&tcp, k_peer_ip, 8001U, 10000U, &k_cbs, &cli_app, 1005U) == NULL);

    /* RTO timeout retransmits SYN (without ACK!) with MSS option. */
    capture_tx_reset(&tx);
    net_tcp_tick(&tcp, 1249U);
    assert(tx.count == 0U);
    net_tcp_tick(&tcp, 1250U);
    assert(tx.count == 1U);
    p = parse_tx_tcp(&tx, 0U);
    assert(p.flags == TCP_FL_SYN);
    assert(p.seq == cli_isn);
    assert(p.src_port == eph1 && p.dst_port == 8000U);
    assert(p.has_mss && p.mss == NET_TCP_MSS);

    /* SYN|ACK with bogus ACK elicits RST and stays in SYN_SENT. */
    capture_tx_reset(&tx);
    inject_tcp(&core, 8000U, eph1, srv_isn, cli_isn + 99U,
               TCP_FL_SYN | TCP_FL_ACK, 4096U, mss_opt, sizeof(mss_opt),
               NULL, 0U, 1260U);
    assert(tx.count == 1U);
    p = parse_tx_tcp(&tx, 0U);
    assert((p.flags & TCP_FL_RST) != 0U);
    assert(c->state == NET_TCP_SYN_SENT);
    assert(cli_app.accept_calls == 0U);

    /* Valid SYN|ACK completes handshake, sends ACK, and calls on_accept(). */
    capture_tx_reset(&tx);
    inject_tcp(&core, 8000U, eph1, srv_isn, cli_isn + 1U,
               TCP_FL_SYN | TCP_FL_ACK, 4096U, mss_opt, sizeof(mss_opt),
               NULL, 0U, 1270U);
    assert(c->state == NET_TCP_ESTABLISHED);
    assert(c->peer_mss == 500U);
    assert(cli_app.accept_calls == 1U);
    assert(cli_app.accepted[0] == c);
    assert(tx.count == 1U);
    p = parse_tx_tcp(&tx, 0U);
    assert(p.flags == TCP_FL_ACK);
    assert(p.src_port == eph1 && p.dst_port == 8000U);
    assert(p.seq == cli_isn + 1U);
    assert(p.ack == srv_isn + 1U);
    assert(p.wnd == 2048U);

    /* Send HTTP GET payload and verify peer ACK invokes on_tx_ready(). */
    capture_tx_reset(&tx);
    assert(net_tcp_send(&tcp, c, get_req, sizeof(get_req) - 1U, 1280U));
    assert(tx.count == 1U);
    p = parse_tx_tcp(&tx, 0U);
    assert(p.src_port == eph1 && p.dst_port == 8000U);
    assert(p.seq == cli_isn + 1U);
    assert(p.payload_len == sizeof(get_req) - 1U);
    assert(memcmp(p.payload, get_req, sizeof(get_req) - 1U) == 0);
    capture_tx_reset(&tx);
    inject_tcp(&core, 8000U, eph1, srv_isn + 1U,
               cli_isn + 1U + (uint32_t)(sizeof(get_req) - 1U),
               TCP_FL_ACK, 4096U, NULL, 0U, NULL, 0U, 1290U);
    assert(cli_app.tx_ready_calls == 1U);

    /* Receive data chunks with rx_window() backpressure and window update. */
    cli_app.rx_wnd_value = 0U;
    capture_tx_reset(&tx);
    inject_tcp(&core, 8000U, eph1, srv_isn + 1U,
               cli_isn + 1U + (uint32_t)(sizeof(get_req) - 1U),
               TCP_FL_PSH | TCP_FL_ACK, 4096U, NULL, 0U,
               chunk1, sizeof(chunk1) - 1U, 1300U);
    assert(cli_app.rx_total == sizeof(chunk1) - 1U);
    assert(memcmp(cli_app.rx_buf, chunk1, sizeof(chunk1) - 1U) == 0);
    assert(tx.count == 1U);
    p = parse_tx_tcp(&tx, 0U);
    assert(p.flags == TCP_FL_ACK && p.wnd == 0U);
    assert(p.ack == srv_isn + 1U + (uint32_t)(sizeof(chunk1) - 1U));

    cli_app.rx_wnd_value = 1460U;
    capture_tx_reset(&tx);
    net_tcp_send_window_update(&tcp, c, 1310U);
    assert(tx.count == 1U);
    p = parse_tx_tcp(&tx, 0U);
    assert(p.flags == TCP_FL_ACK && p.wnd == 1460U);

    capture_tx_reset(&tx);
    inject_tcp(&core, 8000U, eph1, srv_isn + 1U + (uint32_t)(sizeof(chunk1) - 1U),
               cli_isn + 1U + (uint32_t)(sizeof(get_req) - 1U),
               TCP_FL_PSH | TCP_FL_ACK, 4096U, NULL, 0U,
               chunk2, sizeof(chunk2) - 1U, 1320U);
    assert(cli_app.rx_total == (sizeof(chunk1) - 1U) + (sizeof(chunk2) - 1U));
    assert(memcmp(cli_app.rx_buf + (sizeof(chunk1) - 1U), chunk2, sizeof(chunk2) - 1U) == 0);

    /* Peer FIN -> CLOSE_WAIT -> net_tcp_close() -> LAST_ACK -> peer ACK -> CLOSED. */
    capture_tx_reset(&tx);
    inject_tcp(&core, 8000U, eph1,
               srv_isn + 1U + (uint32_t)(sizeof(chunk1) - 1U) + (uint32_t)(sizeof(chunk2) - 1U),
               cli_isn + 1U + (uint32_t)(sizeof(get_req) - 1U),
               TCP_FL_FIN | TCP_FL_ACK, 4096U, NULL, 0U, NULL, 0U, 1330U);
    assert(c->state == NET_TCP_CLOSE_WAIT);
    assert(cli_app.close_calls == 0U);
    assert(tx.count == 1U);
    p = parse_tx_tcp(&tx, 0U);
    assert(p.flags == TCP_FL_ACK);

    capture_tx_reset(&tx);
    net_tcp_close(&tcp, c, 1340U);
    assert(c->state == NET_TCP_LAST_ACK);
    assert(tx.count == 1U);
    p = parse_tx_tcp(&tx, 0U);
    assert((p.flags & TCP_FL_FIN) != 0U);

    capture_tx_reset(&tx);
    inject_tcp(&core, 8000U, eph1,
               srv_isn + 2U + (uint32_t)(sizeof(chunk1) - 1U) + (uint32_t)(sizeof(chunk2) - 1U),
               cli_isn + 2U + (uint32_t)(sizeof(get_req) - 1U),
               TCP_FL_ACK, 4096U, NULL, 0U, NULL, 0U, 1350U);
    assert(c->state == NET_TCP_CLOSED);
    assert(cli_app.close_calls == 1U);
    assert(cli_app.closed[0] == c && cli_app.closed_aborted[0] == false);
    assert(http_app.accept_calls == 0U && http_app.close_calls == 0U);

    /* Next outbound connect allocates a distinct ephemeral port in 49152..65535. */
    capture_tx_reset(&tx);
    c2 = net_tcp_connect(&tcp, k_peer_ip, 8000U, 10000U, &k_cbs, &cli_app, 1400U);
    assert(c2 != NULL);
    p = parse_tx_tcp(&tx, 0U);
    assert(p.src_port >= 49152U && p.src_port != eph1);
    net_tcp_abort(&tcp, c2);
}

static void test_outbound_client_rst_rto_abort_and_close(void)
{
    static const uint32_t backoffs[5] = { 250U, 500U, 1000U, 2000U, 4000U };
    static NetCore core;
    static NetTcp tcp;
    static CaptureTx tx;
    static TestApp http_app;
    static TestApp cli_app;
    NetTcpConn *c;
    ParsedTcp p;
    uint32_t t;
    uint16_t eph;
    uint32_t isn;
    size_t i;

    setup_stack(&core, &tcp, &tx, &http_app);
    memset(&cli_app, 0, sizeof(cli_app));
    cli_app.accept_next = true;
    cli_app.rx_wnd_value = 1460U;

    /* A: RST|ACK with mismatched ACK is ignored; matching ACK aborts cleanly. */
    capture_tx_reset(&tx);
    c = net_tcp_connect(&tcp, k_peer_ip, 8000U, 10000U, &k_cbs, &cli_app, 100U);
    assert(c != NULL);
    p = parse_tx_tcp(&tx, 0U);
    eph = p.src_port;
    isn = p.seq;
    inject_tcp(&core, 8000U, eph, 0U, isn + 77U, TCP_FL_RST | TCP_FL_ACK,
               0U, NULL, 0U, NULL, 0U, 110U);
    assert(c->state == NET_TCP_SYN_SENT);
    assert(cli_app.close_calls == 0U);

    inject_tcp(&core, 8000U, eph, 0U, isn + 1U, TCP_FL_RST | TCP_FL_ACK,
               0U, NULL, 0U, NULL, 0U, 120U);
    assert(c->state == NET_TCP_CLOSED);
    assert(cli_app.close_calls == 1U);
    assert(cli_app.closed[0] == c && cli_app.closed_aborted[0] == true);

    /* B: Bare RST (without ACK) in SYN_SENT also aborts cleanly. */
    capture_tx_reset(&tx);
    c = net_tcp_connect(&tcp, k_peer_ip, 8000U, 10000U, &k_cbs, &cli_app, 200U);
    assert(c != NULL);
    p = parse_tx_tcp(&tx, 0U);
    eph = p.src_port;
    inject_tcp(&core, 8000U, eph, 12345U, 0U, TCP_FL_RST, 0U,
               NULL, 0U, NULL, 0U, 210U);
    assert(c->state == NET_TCP_CLOSED);
    assert(cli_app.close_calls == 2U);
    assert(cli_app.closed_aborted[1] == true);

    /* C: Exhausting NET_TCP_MAX_RETRIES calls on_close(aborted=true) and frees slot. */
    t = 1000U;
    capture_tx_reset(&tx);
    c = net_tcp_connect(&tcp, k_peer_ip, 8000U, 10000U, &k_cbs, &cli_app, t);
    assert(c != NULL);
    p = parse_tx_tcp(&tx, 0U);
    isn = p.seq;
    for (i = 0U; i < NET_TCP_MAX_RETRIES; i++) {
        capture_tx_reset(&tx);
        net_tcp_tick(&tcp, t + backoffs[i] - 1U);
        assert(tx.count == 0U);
        t += backoffs[i];
        net_tcp_tick(&tcp, t);
        assert(tx.count == 1U);
        p = parse_tx_tcp(&tx, 0U);
        assert(p.flags == TCP_FL_SYN && p.seq == isn);
        assert(p.has_mss && p.mss == NET_TCP_MSS);
        assert(cli_app.close_calls == 2U);
    }
    capture_tx_reset(&tx);
    net_tcp_tick(&tcp, t + 4000U);
    assert(c->state == NET_TCP_CLOSED);
    assert(cli_app.close_calls == 3U);
    assert(cli_app.closed_aborted[2] == true);

    /* D: net_tcp_close() while in SYN_SENT releases slot cleanly without stranding. */
    capture_tx_reset(&tx);
    c = net_tcp_connect(&tcp, k_peer_ip, 8000U, 10000U, &k_cbs, &cli_app, 9000U);
    assert(c != NULL && c->state == NET_TCP_SYN_SENT);
    capture_tx_reset(&tx);
    net_tcp_close(&tcp, c, 9010U);
    assert(c->state == NET_TCP_CLOSED);
    assert(cli_app.close_calls == 4U);
    assert(cli_app.closed_aborted[3] == true);

    /* E: net_tcp_abort() while in SYN_SENT emits RST (no ACK) and frees slot. */
    capture_tx_reset(&tx);
    c = net_tcp_connect(&tcp, k_peer_ip, 8000U, 10000U, &k_cbs, &cli_app, 9100U);
    assert(c != NULL && c->state == NET_TCP_SYN_SENT);
    capture_tx_reset(&tx);
    net_tcp_abort(&tcp, c);
    assert(c->state == NET_TCP_CLOSED);
    assert(cli_app.close_calls == 5U);
    assert(cli_app.closed_aborted[4] == true);
    assert(tx.count == 1U);
    p = parse_tx_tcp(&tx, 0U);
    assert(p.flags == TCP_FL_RST);
}

static void test_outbound_client_pool_coexistence_and_dynamic_cap(void)
{
    static const uint8_t k_peer2_mac[6] = { 0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU, 0x02U };
    static const uint32_t k_peer2_ip = TEST_IP(192, 168, 1, 101);
    static NetCore core;
    static NetTcp tcp;
    static CaptureTx tx;
    static TestApp http_app;
    static TestApp con_app;
    static TestApp cli_app;
    NetTcpConn *http_conns[4];
    uint32_t http_isn[4];
    NetTcpConn *con1;
    NetTcpConn *con2;
    NetTcpConn *cli;
    uint32_t con1_isn = 0U;
    uint32_t con2_isn = 0U;
    uint32_t cli_isn;
    uint16_t cli_eph;
    ParsedTcp p0;
    ParsedTcp p1;
    size_t i;

    setup_stack(&core, &tcp, &tx, &http_app);
    warm_arp(&core, &tx, k_peer2_ip, k_peer2_mac);
    memset(&con_app, 0, sizeof(con_app));
    con_app.accept_next = true;
    con_app.rx_wnd_value = 1460U;
    memset(&cli_app, 0, sizeof(cli_app));
    cli_app.accept_next = true;
    cli_app.rx_wnd_value = 1460U;

    assert(net_tcp_add_listener(&tcp, 2323U, 1U, 0U, true, &k_cbs, &con_app));

    /* Establish 1 outbound client first; HTTP must dynamically cap at 3 even before Console connects. */
    capture_tx_reset(&tx);
    cli = net_tcp_connect(&tcp, k_peer_ip, 8000U, 10000U, &k_cbs, &cli_app, 100U);
    assert(cli != NULL);
    p0 = parse_tx_tcp(&tx, 0U);
    cli_eph = p0.src_port;
    cli_isn = p0.seq;
    capture_tx_reset(&tx);
    inject_tcp(&core, 8000U, cli_eph, 7000U, cli_isn + 1U,
               TCP_FL_SYN | TCP_FL_ACK, 4096U, NULL, 0U, NULL, 0U, 105U);
    assert(cli->state == NET_TCP_ESTABLISHED);
    assert(cli_app.accept_calls == 1U);

    for (i = 0U; i < 3U; i++) {
        http_conns[i] = handshake_port_ip(&core, &tx, &http_app, k_peer_ip,
                                          (uint16_t)(60000U + i), 80U,
                                          (uint32_t)(1000U + i * 500U),
                                          &http_isn[i], 110U);
        assert(http_conns[i] != NULL);
    }

    /* 4th HTTP SYN gets RST while outbound client is active (leaving 5th slot for Console). */
    capture_tx_reset(&tx);
    inject_tcp_from(&core, k_peer_ip, 60099U, 80U, 50000U, 0U, TCP_FL_SYN,
                    8192U, NULL, 0U, 120U);
    assert(tx.count == 1U);
    p0 = parse_tx_tcp(&tx, 0U);
    assert(p0.flags == (TCP_FL_RST | TCP_FL_ACK));
    assert(p0.src_port == 80U && p0.dst_port == 60099U);

    /* Console still acquires the 5th slot cleanly (3 HTTP + 1 Client + 1 Console = 5). */
    con1 = handshake_port_ip(&core, &tx, &con_app, k_peer_ip, 60100U, 2323U,
                             9000U, &con1_isn, 130U);
    assert(con1 != NULL);
    assert(net_tcp_can_send(cli));

    /* Console takeover evicts ONLY old Console, never touching Client or HTTP. */
    capture_tx_reset(&tx);
    inject_tcp_from(&core, k_peer2_ip, 60101U, 2323U, 12000U, 0U, TCP_FL_SYN,
                    8192U, NULL, 0U, 200U);
    assert(con_app.close_calls == 1U);
    assert(con_app.closed[0] == con1 && con_app.closed_aborted[0] == true);
    assert(cli_app.close_calls == 0U);
    assert(http_app.close_calls == 0U);
    assert(tx.count == 2U);
    p0 = parse_tx_tcp(&tx, 0U);
    p1 = parse_tx_tcp(&tx, 1U);
    assert(p0.flags == (TCP_FL_RST | TCP_FL_ACK) && p0.dst_port == 60100U);
    assert(p1.flags == (TCP_FL_SYN | TCP_FL_ACK) && p1.dst_port == 60101U);
    con2_isn = p1.seq;
    capture_tx_reset(&tx);
    inject_tcp_from(&core, k_peer2_ip, 60101U, 2323U, 12001U, con2_isn + 1U,
                    TCP_FL_ACK, 8192U, NULL, 0U, 205U);
    con2 = con_app.accepted[1];
    assert(net_tcp_can_send(con2));
    assert(net_tcp_can_send(cli));
    for (i = 0U; i < 3U; i++) {
        assert(net_tcp_can_send(http_conns[i]));
    }

    /* Close Client into TIME_WAIT; HTTP immediately regains 4 concurrent slots. */
    capture_tx_reset(&tx);
    net_tcp_close(&tcp, cli, 300U);
    inject_tcp(&core, 8000U, cli_eph, 7001U, cli_isn + 2U,
               TCP_FL_FIN | TCP_FL_ACK, 4096U, NULL, 0U, NULL, 0U, 305U);
    assert(cli_app.close_calls == 1U);
    assert(cli->state == NET_TCP_TIME_WAIT);

    http_conns[3] = handshake_port_ip(&core, &tx, &http_app, k_peer_ip,
                                      60003U, 80U, 2500U, &http_isn[3], 310U);
    assert(http_conns[3] != NULL);
    assert(http_app.accept_calls == 4U);
    assert(net_tcp_can_send(con2));
    for (i = 0U; i < 4U; i++) {
        assert(net_tcp_can_send(http_conns[i]));
    }

    /* With all 5 slots occupied (4 HTTP + 1 Console), net_tcp_connect() returns NULL. */
    assert(net_tcp_connect(&tcp, k_peer_ip, 8000U, 10000U, &k_cbs, &cli_app, 320U) == NULL);
}

int main(void)
{
    test_handshake_in_order_rx_and_reject();
    test_out_of_order_dup_ack_overlap_and_wrap();
    test_zero_window_backpressure_and_update();
    test_single_flight_tx_retransmit_and_abort();
    test_peer_mss_slicing();
    test_peer_snd_wnd_slicing_and_zero_window();
    test_on_accept_reentrant_abort();
    test_piggybacked_ack_and_data_acks_new_rx();
    test_pool_limit_time_wait_recycle_and_idle_timeout();
    test_graceful_fin_both_directions_and_link_down();
    test_multi_listener_routing_and_pool_isolation();
    test_listener_zero_idle_timeout_survives();
    test_listener_takeover_on_full();
    test_close_listener_conns_selective();
    test_outbound_client_handshake_data_window_and_fin();
    test_outbound_client_rst_rto_abort_and_close();
    test_outbound_client_pool_coexistence_and_dynamic_cap();
    puts("PASS: net_tcp handshake, flow control, retransmit, pool recycling, multi-listener, outbound client, and FIN verified");
    return 0;
}
