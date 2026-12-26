#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "net_console.h"
#include "net_core.h"
#include "net_tcp.h"

#define TEST_MAX_TX_FRAMES 32U
#define MOCK_RING_CAP      4096U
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
    uint32_t src_ip;
    uint32_t dst_ip;
    uint16_t src_port;
    uint16_t dst_port;
    uint32_t seq;
    uint32_t ack;
    uint8_t flags;
    const uint8_t *payload;
    size_t payload_len;
} ParsedTcp;

typedef struct {
    uint8_t ring[MOCK_RING_CAP];
    uint32_t write_seq;
    uint32_t stored;

    uint32_t exec_count;
    char lines[16][NET_CONSOLE_LINE_MAX];
} MockConsoleOps;

typedef struct {
    uint32_t ip;
    uint16_t port;
    uint32_t cli_seq;
    uint32_t srv_seq;
    uint8_t rx_buf[16384];
    size_t rx_len;
    bool got_fin;
    bool got_rst;
} FakeClient;

static const uint8_t k_our_mac[6] = { 0x02U, 0x11U, 0x22U, 0x33U, 0x44U, 0x55U };
static const uint8_t k_peer1_mac[6] = { 0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU, 0x01U };
static const uint8_t k_peer2_mac[6] = { 0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU, 0x02U };
static const uint32_t k_our_ip = TEST_IP(192, 168, 1, 42);
static const uint32_t k_mask = TEST_IP(255, 255, 255, 0);
static const uint32_t k_gw_ip = TEST_IP(192, 168, 1, 1);
static const uint32_t k_peer1_ip = TEST_IP(192, 168, 1, 100);
static const uint32_t k_peer2_ip = TEST_IP(192, 168, 1, 101);

static const char k_greeting[] = "[netcon] connected (mp3player)\r\n";
static const char k_line_too_long[] = "[cmd] err - reason=line_too_long\r\n";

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

static void mock_ring_append(MockConsoleOps *m, const uint8_t *data, size_t len)
{
    size_t off = 0U;
    if (len >= MOCK_RING_CAP) {
        size_t i;
        off = len - MOCK_RING_CAP;
        m->write_seq += (uint32_t)off;
        for (i = 0U; i < MOCK_RING_CAP; i++) {
            m->ring[m->write_seq % MOCK_RING_CAP] = data[off + i];
            m->write_seq++;
        }
        m->stored = MOCK_RING_CAP;
        return;
    }
    while (off < len) {
        uint32_t idx = m->write_seq % MOCK_RING_CAP;
        m->ring[idx] = data[off++];
        m->write_seq++;
        if (m->stored < MOCK_RING_CAP) {
            m->stored++;
        }
    }
}

static void mock_ring_append_str(MockConsoleOps *m, const char *s)
{
    mock_ring_append(m, (const uint8_t *)s, strlen(s));
}

static uint32_t mock_head_seq(void *ctx)
{
    MockConsoleOps *m = (MockConsoleOps *)ctx;
    return m->write_seq;
}

static size_t mock_read(void *ctx, uint32_t *cursor, uint8_t *dst,
                        size_t cap, uint32_t *dropped_out)
{
    MockConsoleOps *m = (MockConsoleOps *)ctx;
    uint32_t head = m->write_seq;
    uint32_t stored = m->stored;
    uint32_t tail = head - stored;
    uint32_t lag;
    uint32_t dropped = 0U;
    uint32_t avail;
    size_t n;
    size_t i;

    if (dropped_out != NULL) {
        *dropped_out = 0U;
    }
    if (cursor == NULL || dst == NULL || cap == 0U) {
        return 0U;
    }
    lag = head - *cursor;
    if (lag > stored) {
        dropped = lag - stored;
        *cursor = tail;
        lag = stored;
    }
    avail = lag;
    n = (avail < cap) ? (size_t)avail : cap;
    for (i = 0U; i < n; i++) {
        dst[i] = m->ring[(*cursor + (uint32_t)i) % MOCK_RING_CAP];
    }
    *cursor += (uint32_t)n;
    if (dropped_out != NULL) {
        *dropped_out = dropped;
    }
    return n;
}

static void mock_exec_line(void *ctx, const char *line)
{
    MockConsoleOps *m = (MockConsoleOps *)ctx;
    size_t n = strlen(line);
    assert(m->exec_count < 16U);
    assert(n < NET_CONSOLE_LINE_MAX);
    memcpy(m->lines[m->exec_count], line, n + 1U);
    m->exec_count++;
}

static const NetConsoleOps k_mock_ops = {
    mock_head_seq,
    mock_read,
    mock_exec_line
};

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

static void setup_env(NetCore *core, NetTcp *tcp, NetConsole *con,
                      CaptureTx *tx, MockConsoleOps *ops)
{
    capture_tx_reset(tx);
    memset(ops, 0, sizeof(*ops));

    net_core_init(core, k_our_mac, capture_tx_fn, tx);
    net_core_set_link(core, true);
    net_core_set_ipv4(core, k_our_ip, k_mask, k_gw_ip);
    net_tcp_init(tcp, core, 80U, NULL, NULL);
    net_console_init(con, tcp, &k_mock_ops, ops);
    assert(net_tcp_add_listener(tcp, NET_CONSOLE_PORT, 1U, 0U, true,
                                net_console_tcp_callbacks(), con));
    warm_arp(core, tx, k_peer1_ip, k_peer1_mac);
    warm_arp(core, tx, k_peer2_ip, k_peer2_mac);
}

static void inject_tcp(NetCore *core, uint32_t src_ip, const uint8_t src_mac[6],
                       uint16_t src_port, uint16_t dst_port,
                       uint32_t seq, uint32_t ack, uint8_t flags,
                       const uint8_t *payload, size_t payload_len,
                       uint32_t now_ms)
{
    uint8_t frame[NET_FRAME_MAX];
    size_t tcp_len = 20U + payload_len;
    size_t ip_len = 20U + tcp_len;
    uint8_t *ip = frame + 14U;
    uint8_t *seg = ip + 20U;
    uint16_t csum;

    memcpy(frame + 0U, k_our_mac, 6U);
    memcpy(frame + 6U, src_mac, 6U);
    net_put_be16(frame + 12U, 0x0800U);

    ip[0U] = 0x45U;
    ip[1U] = 0U;
    net_put_be16(ip + 2U, (uint16_t)ip_len);
    net_put_be16(ip + 4U, 1U);
    net_put_be16(ip + 6U, 0U);
    ip[8U] = 64U;
    ip[9U] = NET_IP_PROTO_TCP;
    net_put_be16(ip + 10U, 0U);
    net_put_be32(ip + 12U, src_ip);
    net_put_be32(ip + 16U, k_our_ip);
    csum = net_ipv4_checksum(ip, 20U);
    net_put_be16(ip + 10U, csum);

    net_put_be16(seg + 0U, src_port);
    net_put_be16(seg + 2U, dst_port);
    net_put_be32(seg + 4U, seq);
    net_put_be32(seg + 8U, ack);
    seg[12U] = 0x50U;
    seg[13U] = flags;
    net_put_be16(seg + 14U, 8192U);
    net_put_be16(seg + 16U, 0U);
    net_put_be16(seg + 18U, 0U);
    if (payload_len > 0U) {
        memcpy(seg + 20U, payload, payload_len);
    }
    csum = net_transport_checksum(src_ip, k_our_ip, NET_IP_PROTO_TCP, seg, tcp_len);
    net_put_be16(seg + 16U, csum);

    net_core_rx_frame(core, frame, 14U + ip_len, now_ms);
}

static ParsedTcp parse_tx(const CaptureTx *tx, size_t idx)
{
    ParsedTcp p;
    const uint8_t *ip;
    const uint8_t *seg;
    uint16_t ip_total;
    size_t hdr_len;

    assert(idx < tx->count);
    memset(&p, 0, sizeof(p));
    ip = tx->frames[idx] + 14U;
    assert(ip[9U] == NET_IP_PROTO_TCP);
    ip_total = net_be16(ip + 2U);
    p.src_ip = net_be32(ip + 12U);
    p.dst_ip = net_be32(ip + 16U);
    seg = ip + 20U;
    p.src_port = net_be16(seg + 0U);
    p.dst_port = net_be16(seg + 2U);
    p.seq = net_be32(seg + 4U);
    p.ack = net_be32(seg + 8U);
    hdr_len = (size_t)((seg[12U] >> 4) & 0x0FU) * 4U;
    p.flags = seg[13U];
    p.payload = seg + hdr_len;
    p.payload_len = (size_t)(ip_total - 20U) - hdr_len;
    return p;
}

static void absorb_and_ack(NetCore *core, CaptureTx *tx, FakeClient *cli,
                           const uint8_t *mac, uint32_t *now_ms)
{
    size_t guard = 0U;

    while (guard < 32U) {
        size_t i;
        bool need_ack = false;

        for (i = 0U; i < tx->count; i++) {
            ParsedTcp p = parse_tx(tx, i);
            if (p.dst_ip != cli->ip || p.dst_port != cli->port) {
                continue;
            }
            if ((p.flags & TCP_FL_RST) != 0U) {
                cli->got_rst = true;
                continue;
            }
            if (p.payload_len > 0U && p.seq == cli->srv_seq) {
                assert(cli->rx_len + p.payload_len <= sizeof(cli->rx_buf));
                memcpy(cli->rx_buf + cli->rx_len, p.payload, p.payload_len);
                cli->rx_len += p.payload_len;
                cli->srv_seq += (uint32_t)p.payload_len;
                need_ack = true;
            }
            if ((p.flags & TCP_FL_FIN) != 0U && p.seq + (uint32_t)p.payload_len == cli->srv_seq) {
                cli->got_fin = true;
                cli->srv_seq += 1U;
                need_ack = true;
            }
        }
        capture_tx_reset(tx);
        if (!need_ack) {
            break;
        }
        *now_ms += 1U;
        inject_tcp(core, cli->ip, mac, cli->port, NET_CONSOLE_PORT,
                   cli->cli_seq, cli->srv_seq, TCP_FL_ACK, NULL, 0U, *now_ms);
        guard++;
    }
}

static bool cli_connect(NetCore *core, CaptureTx *tx, FakeClient *cli,
                        uint32_t ip, const uint8_t mac[6], uint16_t port,
                        uint32_t cli_isn, uint32_t *now_ms)
{
    ParsedTcp sa;

    memset(cli, 0, sizeof(*cli));
    cli->ip = ip;
    cli->port = port;
    cli->cli_seq = cli_isn;

    capture_tx_reset(tx);
    inject_tcp(core, ip, mac, port, NET_CONSOLE_PORT, cli_isn, 0U,
               TCP_FL_SYN, NULL, 0U, *now_ms);
    /* Takeover may emit RST to old peer before SYN|ACK to new peer. */
    assert(tx->count >= 1U);
    sa = parse_tx(tx, tx->count - 1U);
    if ((sa.flags & TCP_FL_RST) != 0U) {
        cli->got_rst = true;
        return false;
    }
    assert(sa.flags == (TCP_FL_SYN | TCP_FL_ACK));
    cli->cli_seq = cli_isn + 1U;
    cli->srv_seq = sa.seq + 1U;

    capture_tx_reset(tx);
    *now_ms += 1U;
    inject_tcp(core, ip, mac, port, NET_CONSOLE_PORT, cli->cli_seq,
               cli->srv_seq, TCP_FL_ACK, NULL, 0U, *now_ms);
    if (tx->count == 1U && (parse_tx(tx, 0U).flags & TCP_FL_RST) != 0U) {
        cli->got_rst = true;
        return false;
    }
    absorb_and_ack(core, tx, cli, mac, now_ms);
    return true;
}

static void cli_send(NetCore *core, CaptureTx *tx, FakeClient *cli,
                     const uint8_t mac[6], const uint8_t *data, size_t len,
                     uint32_t *now_ms)
{
    capture_tx_reset(tx);
    *now_ms += 1U;
    inject_tcp(core, cli->ip, mac, cli->port, NET_CONSOLE_PORT, cli->cli_seq,
               cli->srv_seq, TCP_FL_PSH | TCP_FL_ACK, data, len, *now_ms);
    cli->cli_seq += (uint32_t)len;
    absorb_and_ack(core, tx, cli, mac, now_ms);
}

static void cli_send_str(NetCore *core, CaptureTx *tx, FakeClient *cli,
                         const uint8_t mac[6], const char *s, uint32_t *now_ms)
{
    cli_send(core, tx, cli, mac, (const uint8_t *)s, strlen(s), now_ms);
}

static void test_connect_greeting_replay_and_live_stream(void)
{
    static NetCore core;
    static NetTcp tcp;
    static NetConsole con;
    static CaptureTx tx;
    static MockConsoleOps ops;
    static FakeClient cli;
    uint8_t seed[3000];
    size_t i;
    size_t glen = strlen(k_greeting);
    uint32_t now = 100U;

    setup_env(&core, &tcp, &con, &tx, &ops);
    for (i = 0U; i < sizeof(seed); i++) {
        seed[i] = (uint8_t)('A' + (i % 26U));
    }
    mock_ring_append(&ops, seed, sizeof(seed));

    assert(cli_connect(&core, &tx, &cli, k_peer1_ip, k_peer1_mac, 50001U, 1000U, &now));
    assert(net_console_client_count(&con) == 1U);
    assert(cli.rx_len == glen + NET_CONSOLE_REPLAY_BYTES);
    assert(memcmp(cli.rx_buf, k_greeting, glen) == 0);
    assert(memcmp(cli.rx_buf + glen,
                  seed + (sizeof(seed) - NET_CONSOLE_REPLAY_BYTES),
                  NET_CONSOLE_REPLAY_BYTES) == 0);

    /* Newly appended mirror lines stream out on net_console_poll(). */
    cli.rx_len = 0U;
    mock_ring_append_str(&ops, "[mp3] state=PLAYING\r\n");
    capture_tx_reset(&tx);
    now += 10U;
    net_console_poll(&con, now);
    absorb_and_ack(&core, &tx, &cli, k_peer1_mac, &now);
    assert(cli.rx_len == strlen("[mp3] state=PLAYING\r\n"));
    assert(memcmp(cli.rx_buf, "[mp3] state=PLAYING\r\n", cli.rx_len) == 0);

    /* Fresh boot mirror with < 2048 B must NOT emit a false dropped notice. */
    setup_env(&core, &tcp, &con, &tx, &ops);
    mock_ring_append_str(&ops, "[boot] ok\r\n");
    now = 200U;
    assert(cli_connect(&core, &tx, &cli, k_peer1_ip, k_peer1_mac, 50002U, 2000U, &now));
    assert(cli.rx_len == glen + strlen("[boot] ok\r\n"));
    assert(memcmp(cli.rx_buf, k_greeting, glen) == 0);
    assert(memcmp(cli.rx_buf + glen, "[boot] ok\r\n", strlen("[boot] ok\r\n")) == 0);
}

static void test_mirror_overflow_reports_dropped(void)
{
    static NetCore core;
    static NetTcp tcp;
    static NetConsole con;
    static CaptureTx tx;
    static MockConsoleOps ops;
    static FakeClient cli;
    uint8_t burst[5000];
    static const char expected_drop[] = "[netcon] dropped 904 bytes\r\n";
    size_t i;
    uint32_t now = 100U;

    setup_env(&core, &tcp, &con, &tx, &ops);
    assert(cli_connect(&core, &tx, &cli, k_peer1_ip, k_peer1_mac, 50100U, 1000U, &now));
    assert(cli.rx_len == strlen(k_greeting));
    cli.rx_len = 0U;

    for (i = 0U; i < sizeof(burst); i++) {
        burst[i] = (uint8_t)('0' + (i % 10U));
    }
    mock_ring_append(&ops, burst, sizeof(burst));

    capture_tx_reset(&tx);
    now += 20U;
    net_console_poll(&con, now);
    absorb_and_ack(&core, &tx, &cli, k_peer1_mac, &now);

    assert(cli.rx_len == strlen(expected_drop) + MOCK_RING_CAP);
    assert(memcmp(cli.rx_buf, expected_drop, strlen(expected_drop)) == 0);
    assert(memcmp(cli.rx_buf + strlen(expected_drop),
                  burst + (sizeof(burst) - MOCK_RING_CAP),
                  MOCK_RING_CAP) == 0);
}

static void test_telnet_iac_stripping(void)
{
    static NetCore core;
    static NetTcp tcp;
    static NetConsole con;
    static CaptureTx tx;
    static MockConsoleOps ops;
    static FakeClient cli;
    static const uint8_t iac_prefix[] = {
        0xFFU, 0xFBU, 0x01U,                     /* IAC WILL ECHO */
        0xFFU, 0xFDU, 0x1FU,                     /* IAC DO NAWS */
        0xFFU, 0xFAU, 0x18U, 0x00U, 0xFFU, 0xF0U, /* IAC SB TTYPE 0 IAC SE */
        0xFFU, 0xFAU, 0x18U, 0xFFU, 0xFFU, 0xF0U, 0xFFU, 0xF0U /* escaped IAC inside SB */
    };
    static const uint8_t part1[] = { 's', 't', 'a', 0xFFU, 0xFBU };
    static const uint8_t part2[] = { 0x01U, 0xFFU, 0xFAU, 0x18U, 0x00U };
    static const uint8_t part3[] = { 0xFFU, 0xF0U, 't', 'u', 's', '\r', '\n' };
    uint32_t now = 100U;

    setup_env(&core, &tcp, &con, &tx, &ops);
    assert(cli_connect(&core, &tx, &cli, k_peer1_ip, k_peer1_mac, 50200U, 1000U, &now));

    cli_send(&core, &tx, &cli, k_peer1_mac, iac_prefix, sizeof(iac_prefix), &now);
    cli_send(&core, &tx, &cli, k_peer1_mac, part1, sizeof(part1), &now);
    cli_send(&core, &tx, &cli, k_peer1_mac, part2, sizeof(part2), &now);
    cli_send(&core, &tx, &cli, k_peer1_mac, part3, sizeof(part3), &now);

    assert(ops.exec_count == 1U);
    assert(strcmp(ops.lines[0], "status") == 0);
}

static void test_line_editing_endings_empty_and_overflow(void)
{
    static NetCore core;
    static NetTcp tcp;
    static NetConsole con;
    static CaptureTx tx;
    static MockConsoleOps ops;
    static FakeClient cli;
    char max_ok[NET_CONSOLE_LINE_MAX + 2U];
    char too_long[NET_CONSOLE_LINE_MAX + 12U];
    uint32_t now = 100U;

    setup_env(&core, &tcp, &con, &tx, &ops);
    assert(cli_connect(&core, &tx, &cli, k_peer1_ip, k_peer1_mac, 50300U, 1000U, &now));
    cli.rx_len = 0U;

    /* Empty lines ignored. */
    cli_send_str(&core, &tx, &cli, k_peer1_mac, "\r\n\n\r\n", &now);
    assert(ops.exec_count == 0U);

    /* Backspace 0x08 and DEL 0x7F, CRLF and LF endings. */
    cli_send_str(&core, &tx, &cli, k_peer1_mac, "\x08\x7Fstaz\x08tux\x7Fs\r\n", &now);
    cli_send_str(&core, &tx, &cli, k_peer1_mac, "pause\n", &now);
    assert(ops.exec_count == 2U);
    assert(strcmp(ops.lines[0], "status") == 0);
    assert(strcmp(ops.lines[1], "pause") == 0);

    /* Exact 255-byte command line succeeds. */
    memset(max_ok, 'a', NET_CONSOLE_LINE_MAX - 1U);
    max_ok[NET_CONSOLE_LINE_MAX - 1U] = '\r';
    max_ok[NET_CONSOLE_LINE_MAX] = '\n';
    max_ok[NET_CONSOLE_LINE_MAX + 1U] = '\0';
    cli_send_str(&core, &tx, &cli, k_peer1_mac, max_ok, &now);
    assert(ops.exec_count == 3U);
    assert(strlen(ops.lines[2]) == NET_CONSOLE_LINE_MAX - 1U);

    /* 260-byte overflow line is dropped to next '\n' with line_too_long notice. */
    memset(too_long, 'x', 260U);
    too_long[260U] = '\r';
    too_long[261U] = '\n';
    too_long[262U] = '\0';
    cli_send_str(&core, &tx, &cli, k_peer1_mac, too_long, &now);
    assert(ops.exec_count == 3U);
    assert(cli.rx_len == strlen(k_line_too_long));
    assert(memcmp(cli.rx_buf, k_line_too_long, strlen(k_line_too_long)) == 0);

    /* Next valid line works cleanly. */
    cli_send_str(&core, &tx, &cli, k_peer1_mac, "vol 50\r\n", &now);
    assert(ops.exec_count == 4U);
    assert(strcmp(ops.lines[3], "vol 50") == 0);
}

static void test_ota_pause_and_zombie_takeover(void)
{
    static NetCore core;
    static NetTcp tcp;
    static NetConsole con;
    static CaptureTx tx;
    static MockConsoleOps ops;
    static FakeClient cli1;
    static FakeClient cli2;
    static FakeClient cli3;
    static const uint8_t partial_dirty[] = { 'x', 'y', 'z', 0xFFU, 0xFAU, 0x18U };
    size_t glen = strlen(k_greeting);
    uint32_t now = 100U;

    setup_env(&core, &tcp, &con, &tx, &ops);
    mock_ring_append_str(&ops, "L1\r\n");
    assert(cli_connect(&core, &tx, &cli1, k_peer1_ip, k_peer1_mac, 50400U, 1000U, &now));
    assert(net_console_client_count(&con) == 1U);

    cli_send(&core, &tx, &cli1, k_peer1_mac, partial_dirty, sizeof(partial_dirty), &now);

    /* OTA active closes current session and rejects new connects. */
    capture_tx_reset(&tx);
    net_console_set_ota_active(&con, true, now);
    assert(net_console_client_count(&con) == 0U);
    absorb_and_ack(&core, &tx, &cli1, k_peer1_mac, &now);
    assert(cli1.got_fin);

    assert(!cli_connect(&core, &tx, &cli2, k_peer2_ip, k_peer2_mac, 50401U, 2000U, &now));
    assert(cli2.got_rst);
    assert(net_console_client_count(&con) == 0U);

    /* OTA inactive allows reconnect with clean rx_len/IAC state and fresh replay. */
    mock_ring_append_str(&ops, "L2\r\n");
    net_console_set_ota_active(&con, false, now);
    assert(cli_connect(&core, &tx, &cli2, k_peer2_ip, k_peer2_mac, 50402U, 3000U, &now));
    assert(net_console_client_count(&con) == 1U);
    assert(cli2.rx_len == glen + strlen("L1\r\nL2\r\n"));
    assert(memcmp(cli2.rx_buf + glen, "L1\r\nL2\r\n", strlen("L1\r\nL2\r\n")) == 0);
    cli_send_str(&core, &tx, &cli2, k_peer2_mac, "status\r\n", &now);
    assert(ops.exec_count == 1U);
    assert(strcmp(ops.lines[0], "status") == 0);

    /* Direct net_console_resume() clears ota_paused and restores accepts cleanly. */
    capture_tx_reset(&tx);
    net_console_set_ota_active(&con, true, now);
    assert(net_console_client_count(&con) == 0U);
    assert(!cli_connect(&core, &tx, &cli3, k_peer1_ip, k_peer1_mac, 50404U, 3500U, &now));
    assert(cli3.got_rst);
    net_console_resume(&con);
    assert(!con.ota_paused);
    assert(cli_connect(&core, &tx, &cli2, k_peer2_ip, k_peer2_mac, 50405U, 3600U, &now));
    assert(net_console_client_count(&con) == 1U);

    /* Zombie peer holds dirty partial line + open IAC SB; Peer 3 takes over cleanly. */
    cli_send(&core, &tx, &cli2, k_peer2_mac, partial_dirty, sizeof(partial_dirty), &now);
    mock_ring_append_str(&ops, "L3\r\n");
    assert(cli_connect(&core, &tx, &cli3, k_peer1_ip, k_peer1_mac, 50403U, 4000U, &now));
    assert(net_console_client_count(&con) == 1U);
    assert(cli3.rx_len == glen + strlen("L1\r\nL2\r\nL3\r\n"));
    assert(memcmp(cli3.rx_buf + glen, "L1\r\nL2\r\nL3\r\n", strlen("L1\r\nL2\r\nL3\r\n")) == 0);
    cli_send_str(&core, &tx, &cli3, k_peer1_mac, "pause\r\n", &now);
    assert(ops.exec_count == 2U);
    assert(strcmp(ops.lines[1], "pause") == 0);
}

static void test_peer_fin_closes_console_cleanly(void)
{
    static NetCore core;
    static NetTcp tcp;
    static NetConsole con;
    static CaptureTx tx;
    static MockConsoleOps ops;
    static FakeClient cli;
    uint32_t now = 100U;

    setup_env(&core, &tcp, &con, &tx, &ops);
    assert(cli_connect(&core, &tx, &cli, k_peer1_ip, k_peer1_mac, 50500U, 1000U, &now));
    assert(net_console_client_count(&con) == 1U);

    /* Peer closes cleanly with FIN|ACK while mirror ring is idle (zero new bytes). */
    capture_tx_reset(&tx);
    inject_tcp(&core, k_peer1_ip, k_peer1_mac, cli.port, NET_CONSOLE_PORT,
               cli.cli_seq, cli.srv_seq, TCP_FL_FIN | TCP_FL_ACK, NULL, 0U, now);
    cli.cli_seq += 1U;
    now += 10U;

    /* Next console poll must respond with FIN so the slot returns cleanly to CLOSED. */
    capture_tx_reset(&tx);
    net_console_poll(&con, now);
    absorb_and_ack(&core, &tx, &cli, k_peer1_mac, &now);
    assert(cli.got_fin);
    assert(net_console_client_count(&con) == 0U);
}

int main(void)
{
    test_connect_greeting_replay_and_live_stream();
    test_mirror_overflow_reports_dropped();
    test_telnet_iac_stripping();
    test_line_editing_endings_empty_and_overflow();
    test_ota_pause_and_zombie_takeover();
    test_peer_fin_closes_console_cleanly();
    puts("PASS: net_console greeting, replay, overflow, Telnet IAC, line editor, OTA pause, and takeover verified");
    return 0;
}
