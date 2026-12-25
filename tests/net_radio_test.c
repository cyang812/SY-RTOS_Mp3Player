#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "net_core.h"
#include "net_dns.h"
#include "net_radio.h"
#include "net_tcp.h"

_Static_assert(sizeof(NetRadio) <= 1536U, "NetRadio must stay compact in SRAM1");

#define TEST_IP(a, b, c, d) \
    (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | ((uint32_t)(c) << 8) | (uint32_t)(d))

#define TCP_FLAG_FIN 0x01U
#define TCP_FLAG_SYN 0x02U
#define TCP_FLAG_RST 0x04U
#define TCP_FLAG_PSH 0x08U
#define TCP_FLAG_ACK 0x10U

static const uint8_t k_our_mac[6] = { 0x02U, 0x11U, 0x22U, 0x33U, 0x44U, 0x55U };
static const uint8_t k_srv_mac[6] = { 0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU, 0x10U };
static const uint8_t k_gw_mac[6] = { 0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU, 0x01U };

static const uint32_t k_our_ip = TEST_IP(192, 168, 1, 42);
static const uint32_t k_mask = TEST_IP(255, 255, 255, 0);
static const uint32_t k_gw_ip = TEST_IP(192, 168, 1, 1);
static const uint32_t k_srv_ip = TEST_IP(192, 168, 1, 5);
static const uint32_t k_srv2_ip = TEST_IP(192, 168, 1, 6);
static const uint32_t k_dns_ip = TEST_IP(192, 168, 1, 2);
static const uint32_t k_ali_dns_ip = TEST_IP(223, 5, 5, 5);
static const uint32_t k_cf_dns_ip = TEST_IP(1, 1, 1, 1);

#define MAX_TX_FRAMES 64U
#define MAX_AUDIO_CAP 4096U
#define MAX_META_LOG  8U

typedef struct {
    size_t count;
    size_t lens[MAX_TX_FRAMES];
    uint8_t frames[MAX_TX_FRAMES][NET_FRAME_MAX];
} CaptureTx;

typedef struct {
    bool allow_start;
    bool return_zero_push;
    bool consume_free;
    bool enforce_wav_align;
    size_t push_cap;
    size_t stream_free_val;
    uint32_t start_calls;
    NetRadioCodec start_codec;
    uint32_t start_rate;
    uint8_t start_channels;
    char start_station[NET_RADIO_STATION_MAX];
    size_t push_calls;
    size_t audio_len;
    uint8_t audio[MAX_AUDIO_CAP];
    uint32_t eof_calls;
    bool last_eof_error;
    uint32_t meta_calls;
    char meta_titles[MAX_META_LOG][NET_RADIO_TITLE_MAX];
    char meta_stations[MAX_META_LOG][NET_RADIO_STATION_MAX];
} MockSink;

typedef struct {
    NetCore core;
    NetTcp tcp;
    NetRadio radio;
    CaptureTx tx;
    MockSink sink;
} TestEnv;

typedef struct {
    uint32_t ip;
    uint16_t port;
    uint16_t client_port;
    uint32_t srv_seq;
    uint32_t cli_seq;
    char req[512];
    size_t req_len;
} FakeServer;

static bool capture_tx_fn(void *ctx, const uint8_t *frame, size_t len)
{
    CaptureTx *tx = (CaptureTx *)ctx;
    if (tx->count < MAX_TX_FRAMES && len <= NET_FRAME_MAX) {
        tx->lens[tx->count] = len;
        memcpy(tx->frames[tx->count], frame, len);
        tx->count++;
    }
    return true;
}

static bool sink_on_start(void *ctx, NetRadioCodec codec, uint32_t sample_rate,
                          uint8_t channels, const char *station)
{
    MockSink *s = (MockSink *)ctx;
    s->start_calls++;
    s->start_codec = codec;
    s->start_rate = sample_rate;
    s->start_channels = channels;
    snprintf(s->start_station, sizeof(s->start_station), "%s",
             station != NULL ? station : "");
    return s->allow_start;
}

static size_t sink_stream_free(void *ctx)
{
    MockSink *s = (MockSink *)ctx;
    return s->stream_free_val;
}

static size_t sink_stream_push(void *ctx, const uint8_t *data, size_t len)
{
    MockSink *s = (MockSink *)ctx;
    size_t accepted = len;

    s->push_calls++;
    if (s->enforce_wav_align) {
        size_t frame_bytes = (size_t)s->start_channels * 2U;
        assert(frame_bytes > 0U);
        assert((len % frame_bytes) == 0U);
        assert(len <= s->stream_free_val);
    }
    if (s->return_zero_push) {
        return 0U;
    }
    if (s->push_cap > 0U && accepted > s->push_cap) {
        accepted = s->push_cap;
    }
    if (s->audio_len + accepted <= MAX_AUDIO_CAP) {
        memcpy(s->audio + s->audio_len, data, accepted);
        s->audio_len += accepted;
    }
    if (s->consume_free) {
        assert(accepted <= s->stream_free_val);
        s->stream_free_val -= accepted;
    }
    return accepted;
}

static void sink_stream_eof(void *ctx, bool error)
{
    MockSink *s = (MockSink *)ctx;
    s->eof_calls++;
    s->last_eof_error = error;
}

static void sink_on_meta(void *ctx, const char *title, const char *station)
{
    MockSink *s = (MockSink *)ctx;
    if (s->meta_calls < MAX_META_LOG) {
        snprintf(s->meta_titles[s->meta_calls], NET_RADIO_TITLE_MAX, "%s",
                 title != NULL ? title : "");
        snprintf(s->meta_stations[s->meta_calls], NET_RADIO_STATION_MAX, "%s",
                 station != NULL ? station : "");
    }
    s->meta_calls++;
}

static const NetRadioOps k_mock_ops = {
    sink_on_start,
    sink_stream_free,
    sink_stream_push,
    sink_stream_eof,
    sink_on_meta
};

static size_t build_arp_reply(uint8_t *out, const uint8_t sha[6], uint32_t spa)
{
    memset(out, 0, 60U);
    memcpy(out + 0U, k_our_mac, 6U);
    memcpy(out + 6U, sha, 6U);
    net_put_be16(out + 12U, NET_ETH_TYPE_ARP);
    net_put_be16(out + 14U, 1U);
    net_put_be16(out + 16U, NET_ETH_TYPE_IPV4);
    out[18U] = 6U;
    out[19U] = 4U;
    net_put_be16(out + 20U, 2U);
    memcpy(out + 22U, sha, 6U);
    net_put_be32(out + 28U, spa);
    memcpy(out + 32U, k_our_mac, 6U);
    net_put_be32(out + 38U, k_our_ip);
    return 60U;
}

static size_t build_udp_frame(uint8_t *out, const uint8_t src_mac[6],
                              uint32_t src_ip, uint16_t src_port,
                              uint32_t dst_ip, uint16_t dst_port,
                              const uint8_t *payload, size_t payload_len)
{
    size_t udp_len = NET_UDP_HDR_LEN + payload_len;
    size_t ip_len = NET_IPV4_HDR_LEN + udp_len;
    uint8_t *ip = out + NET_ETH_HDR_LEN;
    uint8_t *udp = ip + NET_IPV4_HDR_LEN;
    uint16_t csum;

    memcpy(out + 0U, k_our_mac, 6U);
    memcpy(out + 6U, src_mac, 6U);
    net_put_be16(out + 12U, NET_ETH_TYPE_IPV4);

    ip[0] = 0x45U;
    ip[1] = 0U;
    net_put_be16(ip + 2U, (uint16_t)ip_len);
    net_put_be16(ip + 4U, 1U);
    net_put_be16(ip + 6U, 0U);
    ip[8] = 64U;
    ip[9] = NET_IP_PROTO_UDP;
    net_put_be16(ip + 10U, 0U);
    net_put_be32(ip + 12U, src_ip);
    net_put_be32(ip + 16U, dst_ip);
    net_put_be16(ip + 10U, net_ipv4_checksum(ip, NET_IPV4_HDR_LEN));

    net_put_be16(udp + 0U, src_port);
    net_put_be16(udp + 2U, dst_port);
    net_put_be16(udp + 4U, (uint16_t)udp_len);
    net_put_be16(udp + 6U, 0U);
    if (payload_len > 0U) {
        memcpy(udp + NET_UDP_HDR_LEN, payload, payload_len);
    }
    csum = net_transport_checksum(src_ip, dst_ip, NET_IP_PROTO_UDP, udp, udp_len);
    net_put_be16(udp + 6U, csum == 0U ? 0xFFFFU : csum);
    return NET_ETH_HDR_LEN + ip_len;
}

static size_t build_tcp_frame(uint8_t *out, const uint8_t src_mac[6],
                              uint32_t src_ip, uint16_t src_port,
                              uint32_t dst_ip, uint16_t dst_port,
                              uint32_t seq, uint32_t ack, uint8_t flags,
                              uint16_t wnd, const uint8_t *payload,
                              size_t payload_len)
{
    size_t tcp_len = NET_TCP_HDR_LEN + payload_len;
    size_t ip_len = NET_IPV4_HDR_LEN + tcp_len;
    uint8_t *ip = out + NET_ETH_HDR_LEN;
    uint8_t *tcp = ip + NET_IPV4_HDR_LEN;

    memcpy(out + 0U, k_our_mac, 6U);
    memcpy(out + 6U, src_mac, 6U);
    net_put_be16(out + 12U, NET_ETH_TYPE_IPV4);

    ip[0] = 0x45U;
    ip[1] = 0U;
    net_put_be16(ip + 2U, (uint16_t)ip_len);
    net_put_be16(ip + 4U, 2U);
    net_put_be16(ip + 6U, 0U);
    ip[8] = 64U;
    ip[9] = NET_IP_PROTO_TCP;
    net_put_be16(ip + 10U, 0U);
    net_put_be32(ip + 12U, src_ip);
    net_put_be32(ip + 16U, dst_ip);
    net_put_be16(ip + 10U, net_ipv4_checksum(ip, NET_IPV4_HDR_LEN));

    net_put_be16(tcp + 0U, src_port);
    net_put_be16(tcp + 2U, dst_port);
    net_put_be32(tcp + 4U, seq);
    net_put_be32(tcp + 8U, ack);
    tcp[12U] = 0x50U;
    tcp[13U] = flags;
    net_put_be16(tcp + 14U, wnd);
    net_put_be16(tcp + 16U, 0U);
    net_put_be16(tcp + 18U, 0U);
    if (payload_len > 0U && payload != NULL) {
        memcpy(tcp + NET_TCP_HDR_LEN, payload, payload_len);
    }
    net_put_be16(tcp + 16U,
                 net_transport_checksum(src_ip, dst_ip, NET_IP_PROTO_TCP,
                                        tcp, tcp_len));
    return NET_ETH_HDR_LEN + ip_len;
}

static void setup_env(TestEnv *env, const NetTcpCallbacks *srv_cbs)
{
    uint8_t arp[60];
    size_t alen;

    memset(env, 0, sizeof(*env));
    env->sink.allow_start = true;
    env->sink.stream_free_val = 16384U;

    net_core_init(&env->core, k_our_mac, capture_tx_fn, &env->tx);
    net_core_set_link(&env->core, true);
    net_core_set_ipv4(&env->core, k_our_ip, k_mask, k_gw_ip);

    alen = build_arp_reply(arp, k_gw_mac, k_gw_ip);
    net_core_rx_frame(&env->core, arp, alen, 1U);
    alen = build_arp_reply(arp, k_srv_mac, k_srv_ip);
    net_core_rx_frame(&env->core, arp, alen, 1U);
    alen = build_arp_reply(arp, k_srv_mac, k_srv2_ip);
    net_core_rx_frame(&env->core, arp, alen, 1U);
    alen = build_arp_reply(arp, k_gw_mac, k_dns_ip);
    net_core_rx_frame(&env->core, arp, alen, 1U);

    net_tcp_init(&env->tcp, &env->core, 80U, srv_cbs, NULL);
    (void)net_tcp_add_listener(&env->tcp, 2323U, 1U, NET_TCP_IDLE_TIMEOUT_MS,
                               true, srv_cbs, NULL);
    net_radio_init(&env->radio, &env->core, &env->tcp, 0x12345678U,
                   &k_mock_ops, &env->sink);
    net_radio_set_dns(&env->radio, k_dns_ip);
}

static bool frame_tcp_info(const uint8_t *frame, size_t flen,
                           uint32_t *dst_ip, uint16_t *src_port,
                           uint16_t *dst_port, uint32_t *seq, uint32_t *ack,
                           uint8_t *flags, uint16_t *wnd,
                           const uint8_t **payload, size_t *payload_len)
{
    const uint8_t *ip;
    const uint8_t *tcp;
    size_t ip_len;
    size_t ip_hdr_len;
    size_t tcp_hdr_len;

    if (flen < NET_ETH_HDR_LEN + NET_IPV4_HDR_LEN + NET_TCP_HDR_LEN) {
        return false;
    }
    if (net_be16(frame + 12U) != NET_ETH_TYPE_IPV4) {
        return false;
    }
    ip = frame + NET_ETH_HDR_LEN;
    if (ip[9] != NET_IP_PROTO_TCP) {
        return false;
    }
    ip_hdr_len = (size_t)(ip[0] & 0x0FU) * 4U;
    ip_len = net_be16(ip + 2U);
    if (NET_ETH_HDR_LEN + ip_len > flen || ip_len < ip_hdr_len + NET_TCP_HDR_LEN) {
        return false;
    }
    tcp = ip + ip_hdr_len;
    tcp_hdr_len = (size_t)((tcp[12] >> 4) & 0x0FU) * 4U;
    if (tcp_hdr_len < NET_TCP_HDR_LEN || ip_hdr_len + tcp_hdr_len > ip_len) {
        return false;
    }
    if (dst_ip != NULL) {
        *dst_ip = net_be32(ip + 16U);
    }
    if (src_port != NULL) {
        *src_port = net_be16(tcp + 0U);
    }
    if (dst_port != NULL) {
        *dst_port = net_be16(tcp + 2U);
    }
    if (seq != NULL) {
        *seq = net_be32(tcp + 4U);
    }
    if (ack != NULL) {
        *ack = net_be32(tcp + 8U);
    }
    if (flags != NULL) {
        *flags = tcp[13U];
    }
    if (wnd != NULL) {
        *wnd = net_be16(tcp + 14U);
    }
    if (payload != NULL) {
        *payload = tcp + tcp_hdr_len;
    }
    if (payload_len != NULL) {
        *payload_len = ip_len - ip_hdr_len - tcp_hdr_len;
    }
    return true;
}

static bool frame_udp_info(const uint8_t *frame, size_t flen,
                           uint32_t *dst_ip, uint16_t *src_port,
                           uint16_t *dst_port, const uint8_t **payload,
                           size_t *payload_len)
{
    const uint8_t *ip;
    const uint8_t *udp;
    size_t udp_len;

    if (flen < NET_ETH_HDR_LEN + NET_IPV4_HDR_LEN + NET_UDP_HDR_LEN) {
        return false;
    }
    if (net_be16(frame + 12U) != NET_ETH_TYPE_IPV4) {
        return false;
    }
    ip = frame + NET_ETH_HDR_LEN;
    if (ip[9] != NET_IP_PROTO_UDP) {
        return false;
    }
    udp = ip + NET_IPV4_HDR_LEN;
    udp_len = net_be16(udp + 4U);
    if (udp_len < NET_UDP_HDR_LEN ||
        NET_ETH_HDR_LEN + NET_IPV4_HDR_LEN + udp_len > flen) {
        return false;
    }
    if (dst_ip != NULL) {
        *dst_ip = net_be32(ip + 16U);
    }
    if (src_port != NULL) {
        *src_port = net_be16(udp + 0U);
    }
    if (dst_port != NULL) {
        *dst_port = net_be16(udp + 2U);
    }
    if (payload != NULL) {
        *payload = udp + NET_UDP_HDR_LEN;
    }
    if (payload_len != NULL) {
        *payload_len = udp_len - NET_UDP_HDR_LEN;
    }
    return true;
}

static size_t build_dns_a_reply(uint8_t *out, uint16_t tx_id, uint32_t ip_addr)
{
    size_t pos = 0U;

    memset(out, 0, 12U);
    net_put_be16(out + 0U, tx_id);
    net_put_be16(out + 2U, 0x8180U);
    net_put_be16(out + 4U, 1U);
    net_put_be16(out + 6U, 1U);
    pos = 12U;
    out[pos++] = 4U;
    memcpy(out + pos, "ice1", 4U);
    pos += 4U;
    out[pos++] = 6U;
    memcpy(out + pos, "somafm", 6U);
    pos += 6U;
    out[pos++] = 3U;
    memcpy(out + pos, "com", 3U);
    pos += 3U;
    out[pos++] = 0U;
    net_put_be16(out + pos, 1U);
    net_put_be16(out + pos + 2U, 1U);
    pos += 4U;
    out[pos++] = 0xC0U;
    out[pos++] = 0x0CU;
    net_put_be16(out + pos, 1U);
    net_put_be16(out + pos + 2U, 1U);
    net_put_be32(out + pos + 4U, 60U);
    net_put_be16(out + pos + 8U, 4U);
    net_put_be32(out + pos + 10U, ip_addr);
    pos += 14U;
    return pos;
}

static bool server_accept_handshake(TestEnv *env, FakeServer *srv,
                                    uint32_t expected_ip, uint16_t expected_port,
                                    uint32_t now_ms)
{
    size_t i;
    bool got_syn = false;
    uint8_t frame[NET_FRAME_MAX];
    size_t flen;

    memset(srv, 0, sizeof(*srv));
    for (i = 0U; i < env->tx.count; i++) {
        uint32_t dst_ip = 0U;
        uint16_t sp = 0U;
        uint16_t dp = 0U;
        uint32_t seq = 0U;
        uint8_t flags = 0U;
        if (frame_tcp_info(env->tx.frames[i], env->tx.lens[i], &dst_ip,
                           &sp, &dp, &seq, NULL, &flags, NULL, NULL, NULL) &&
            dst_ip == expected_ip && dp == expected_port &&
            (flags & TCP_FLAG_SYN) != 0U && (flags & TCP_FLAG_ACK) == 0U) {
            srv->ip = dst_ip;
            srv->port = dp;
            srv->client_port = sp;
            srv->cli_seq = seq + 1U;
            srv->srv_seq = 0x50001000U;
            got_syn = true;
        }
    }
    if (!got_syn) {
        return false;
    }

    env->tx.count = 0U;
    flen = build_tcp_frame(frame, k_srv_mac, srv->ip, srv->port,
                           k_our_ip, srv->client_port, srv->srv_seq,
                           srv->cli_seq, TCP_FLAG_SYN | TCP_FLAG_ACK, 4096U,
                           NULL, 0U);
    srv->srv_seq += 1U;
    net_core_rx_frame(&env->core, frame, flen, now_ms);

    /* Capture HTTP GET request emitted by net_radio on_accept. */
    for (i = 0U; i < env->tx.count; i++) {
        uint32_t dst_ip = 0U;
        uint16_t dp = 0U;
        uint32_t seq = 0U;
        const uint8_t *pl = NULL;
        size_t plen = 0U;
        if (frame_tcp_info(env->tx.frames[i], env->tx.lens[i], &dst_ip,
                           NULL, &dp, &seq, NULL, NULL, NULL, &pl, &plen) &&
            dst_ip == srv->ip && dp == srv->port && plen > 0U) {
            if (srv->req_len + plen < sizeof(srv->req)) {
                memcpy(srv->req + srv->req_len, pl, plen);
                srv->req_len += plen;
                srv->req[srv->req_len] = '\0';
            }
            srv->cli_seq = seq + (uint32_t)plen;
        }
    }

    /* ACK client's GET request. */
    if (srv->req_len > 0U) {
        flen = build_tcp_frame(frame, k_srv_mac, srv->ip, srv->port,
                               k_our_ip, srv->client_port, srv->srv_seq,
                               srv->cli_seq, TCP_FLAG_ACK, 4096U, NULL, 0U);
        net_core_rx_frame(&env->core, frame, flen, now_ms + 1U);
    }
    return true;
}

static void server_send(TestEnv *env, FakeServer *srv,
                        const void *data, size_t len, uint32_t now_ms)
{
    uint8_t frame[NET_FRAME_MAX];
    size_t flen = build_tcp_frame(frame, k_srv_mac, srv->ip, srv->port,
                                  k_our_ip, srv->client_port, srv->srv_seq,
                                  srv->cli_seq, TCP_FLAG_PSH | TCP_FLAG_ACK,
                                  4096U, (const uint8_t *)data, len);
    srv->srv_seq += (uint32_t)len;
    net_core_rx_frame(&env->core, frame, flen, now_ms);
}

static void server_send_fin(TestEnv *env, FakeServer *srv, uint32_t now_ms)
{
    uint8_t frame[NET_FRAME_MAX];
    size_t flen = build_tcp_frame(frame, k_srv_mac, srv->ip, srv->port,
                                  k_our_ip, srv->client_port, srv->srv_seq,
                                  srv->cli_seq, TCP_FLAG_FIN | TCP_FLAG_ACK,
                                  4096U, NULL, 0U);
    srv->srv_seq += 1U;
    net_core_rx_frame(&env->core, frame, flen, now_ms);
}

static bool last_tx_ack_wnd(const TestEnv *env, const FakeServer *srv,
                            uint16_t *wnd_out)
{
    size_t i;
    bool found = false;

    for (i = 0U; i < env->tx.count; i++) {
        uint32_t dst_ip = 0U;
        uint16_t dp = 0U;
        uint8_t flags = 0U;
        uint16_t wnd = 0U;
        if (frame_tcp_info(env->tx.frames[i], env->tx.lens[i], &dst_ip,
                           NULL, &dp, NULL, NULL, &flags, &wnd, NULL, NULL) &&
            dst_ip == srv->ip && dp == srv->port &&
            (flags & TCP_FLAG_ACK) != 0U) {
            *wnd_out = wnd;
            found = true;
        }
    }
    return found;
}

static bool tx_has_flag(const TestEnv *env, const FakeServer *srv,
                        uint8_t mask)
{
    size_t i;

    for (i = 0U; i < env->tx.count; i++) {
        uint32_t dst_ip = 0U;
        uint16_t dp = 0U;
        uint8_t flags = 0U;
        if (frame_tcp_info(env->tx.frames[i], env->tx.lens[i], &dst_ip,
                           NULL, &dp, NULL, NULL, &flags, NULL, NULL, NULL) &&
            dst_ip == srv->ip && dp == srv->port &&
            (flags & mask) != 0U) {
            return true;
        }
    }
    return false;
}

static bool tx_has_rst(const TestEnv *env, const FakeServer *srv)
{
    return tx_has_flag(env, srv, TCP_FLAG_RST);
}

static bool tx_has_fin(const TestEnv *env, const FakeServer *srv)
{
    return tx_has_flag(env, srv, TCP_FLAG_FIN);
}

static void put_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
}

static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static void test_url_parser(void)
{
    static TestEnv env;
    FakeServer srv;
    char err[NET_RADIO_ERR_MAX];
    char long_url[NET_RADIO_URL_MAX + 8U];

    setup_env(&env, NULL);
    assert(net_radio_state(&env.radio) == NET_RADIO_IDLE);
    assert(strcmp(net_radio_state_name(NET_RADIO_IDLE), "IDLE") == 0);
    assert(strcmp(net_radio_state_name(NET_RADIO_DNS), "DNS") == 0);
    assert(strcmp(net_radio_state_name(NET_RADIO_CONNECTING), "CONNECTING") == 0);
    assert(strcmp(net_radio_state_name(NET_RADIO_HTTP_HDR), "HTTP_HDR") == 0);
    assert(strcmp(net_radio_state_name(NET_RADIO_STREAMING), "STREAMING") == 0);
    assert(strcmp(net_radio_state_name(NET_RADIO_ERROR), "ERROR") == 0);

    /* Reject https:// */
    assert(!net_radio_start(&env.radio, "https://ice1.somafm.com/live", 10U,
                            err, sizeof(err)));
    assert(strcmp(err, "https unsupported") == 0);
    assert(net_radio_state(&env.radio) == NET_RADIO_ERROR);

    assert(!net_radio_start(&env.radio, "HTTPS://192.168.1.5/live.mp3", 10U,
                            err, sizeof(err)));
    assert(strcmp(err, "https unsupported") == 0);

    /* Reject non-http scheme, CR/LF, space, empty host, bad ports, overlong URL. */
    assert(!net_radio_start(&env.radio, "ftp://192.168.1.5/a.mp3", 10U,
                            err, sizeof(err)));
    assert(!net_radio_start(&env.radio, "http://192.168.1.5/a\r\nX-Bad: 1", 10U,
                            err, sizeof(err)));
    assert(!net_radio_start(&env.radio, "http://192.168.1.5/a\nb", 10U,
                            err, sizeof(err)));
    assert(!net_radio_start(&env.radio, "http://192.168.1.5/has space", 10U,
                            err, sizeof(err)));
    assert(!net_radio_start(&env.radio, "http:///live.mp3", 10U,
                            err, sizeof(err)));
    assert(!net_radio_start(&env.radio, "http://:8000/live.mp3", 10U,
                            err, sizeof(err)));
    assert(!net_radio_start(&env.radio, "http://192.168.1.5:0/live.mp3", 10U,
                            err, sizeof(err)));
    assert(!net_radio_start(&env.radio, "http://192.168.1.5:70000/live.mp3", 10U,
                            err, sizeof(err)));
    memset(long_url, 'a', sizeof(long_url) - 1U);
    long_url[sizeof(long_url) - 1U] = '\0';
    memcpy(long_url, "http://192.168.1.5/", 19U);
    assert(!net_radio_start(&env.radio, long_url, 10U, err, sizeof(err)));

    /* IPv4 literal with explicit port skips DNS directly to CONNECTING. */
    assert(net_radio_start(&env.radio, "http://192.168.1.5:8000/live.mp3", 100U,
                           err, sizeof(err)));
    assert(net_radio_state(&env.radio) == NET_RADIO_CONNECTING);
    assert(server_accept_handshake(&env, &srv, k_srv_ip, 8000U, 110U));
    assert(net_radio_state(&env.radio) == NET_RADIO_HTTP_HDR);
    assert(strstr(srv.req, "GET /live.mp3 HTTP/1.0\r\n") == srv.req);
    assert(strstr(srv.req, "Host: 192.168.1.5:8000\r\n") != NULL);
    assert(strstr(srv.req, "User-Agent: SY-RTOS-MP3Player/1.4\r\n") != NULL);
    assert(strstr(srv.req, "Icy-MetaData: 1\r\n") != NULL);
    assert(strstr(srv.req, "Connection: close\r\n") != NULL);

    /* Default port 80 and default path "/". */
    net_radio_stop(&env.radio, 120U);
    assert(net_radio_state(&env.radio) == NET_RADIO_IDLE);
    env.tx.count = 0U;
    assert(net_radio_start(&env.radio, "http://192.168.1.5", 130U,
                           err, sizeof(err)));
    assert(net_radio_state(&env.radio) == NET_RADIO_CONNECTING);
    assert(server_accept_handshake(&env, &srv, k_srv_ip, 80U, 140U));
    assert(strstr(srv.req, "GET / HTTP/1.0\r\n") == srv.req);
    assert(strstr(srv.req, "Host: 192.168.1.5\r\n") != NULL);

    /* Hostname enters NET_RADIO_DNS. */
    net_radio_stop(&env.radio, 150U);
    env.tx.count = 0U;
    assert(net_radio_start(&env.radio,
                           "http://ice1.somafm.com/groovesalad-128-mp3", 160U,
                           err, sizeof(err)));
    assert(net_radio_state(&env.radio) == NET_RADIO_DNS);

    /* Stopping while in SYN_SENT must not double-fire stream_eof. */
    net_radio_stop(&env.radio, 170U);
    env.tx.count = 0U;
    assert(net_radio_start(&env.radio, "http://192.168.1.5:8000/a.mp3", 180U,
                           err, sizeof(err)));
    assert(net_radio_state(&env.radio) == NET_RADIO_CONNECTING);
    net_radio_stop(&env.radio, 185U);
    assert(net_radio_state(&env.radio) == NET_RADIO_IDLE);
    assert(env.sink.eof_calls == 0U);
}

static void test_dns_icy_split_demux(void)
{
    static TestEnv env;
    FakeServer srv;
    NetRadioInfo info;
    uint32_t dst_ip = 0U;
    uint16_t sp = 0U;
    uint16_t dp = 0U;
    const uint8_t *pl = NULL;
    size_t plen = 0U;
    uint16_t tx_id;
    uint8_t dns_rep[128];
    size_t dns_len;
    uint8_t frame[NET_FRAME_MAX];
    size_t flen;
    char err[NET_RADIO_ERR_MAX];
    const char *hdr =
        "ICY 200 OK\r\n"
        "icy-name: Groove Salad\r\n"
        "icy-metaint: 16\r\n"
        "icy-br: 128\r\n"
        "icy-sr: 44100\r\n"
        "content-type: audio/mpeg\r\n"
        "\r\n";
    uint8_t stream[512];
    size_t slen = 0U;
    uint8_t expected[96];
    size_t elen = 0U;
    size_t i;
    const char *meta1 = "StreamTitle='Artist - Track Name';StreamUrl='';";
    size_t m1_pad = ((strlen(meta1) + 15U) / 16U) * 16U;
    const char *meta2 = "StreamTitle='Don't Stop - Live';";
    size_t m2_pad = ((strlen(meta2) + 15U) / 16U) * 16U;
    /* Oversized metadata: 20 * 16 = 320 B (> 256 B buffer). */
    size_t m3_pad = 20U * 16U;
    size_t hdr_len = strlen(hdr);
    size_t split_pts[9];
    size_t prev = 0U;

    setup_env(&env, NULL);
    /* Verify fallback DNS when dhcp_dns_ip == 0U (queries 223.5.5.5 then 1.1.1.1). */
    net_radio_set_dns(&env.radio, 0U);
    assert(net_radio_start(&env.radio,
                           "http://ice1.somafm.com/groovesalad-128-mp3", 100U,
                           err, sizeof(err)));
    assert(net_radio_state(&env.radio) == NET_RADIO_DNS);
    assert(env.tx.count == 1U);
    assert(frame_udp_info(env.tx.frames[0], env.tx.lens[0], &dst_ip, &sp, &dp,
                          &pl, &plen));
    assert(dst_ip == k_ali_dns_ip);
    assert(sp == NET_RADIO_DNS_PORT);
    assert(dp == NET_DNS_SERVER_PORT);

    /* Timeout after 1000 ms -> fallback to Cloudflare 1.1.1.1. */
    env.tx.count = 0U;
    net_radio_poll(&env.radio, 1100U);
    assert(net_radio_state(&env.radio) == NET_RADIO_DNS);
    assert(env.tx.count == 1U);
    assert(frame_udp_info(env.tx.frames[0], env.tx.lens[0], &dst_ip, &sp, &dp,
                          &pl, &plen));
    assert(dst_ip == k_cf_dns_ip);
    tx_id = net_be16(pl);

    /* Inject DNS A reply pointing to k_srv_ip. */
    env.tx.count = 0U;
    dns_len = build_dns_a_reply(dns_rep, tx_id, k_srv_ip);
    flen = build_udp_frame(frame, k_gw_mac, k_cf_dns_ip, NET_DNS_SERVER_PORT,
                           k_our_ip, NET_RADIO_DNS_PORT, dns_rep, dns_len);
    net_core_rx_frame(&env.core, frame, flen, 1150U);
    assert(net_radio_state(&env.radio) == NET_RADIO_CONNECTING);
    assert(server_accept_handshake(&env, &srv, k_srv_ip, 80U, 1160U));
    assert(net_radio_state(&env.radio) == NET_RADIO_HTTP_HDR);

    /* Build combined header + 4 audio blocks separated by 3 ICY metadata blocks. */
    memcpy(stream + slen, hdr, hdr_len);
    slen += hdr_len;

    for (i = 0U; i < 16U; i++) {
        uint8_t b = (uint8_t)(0x10U + i);
        stream[slen++] = b;
        expected[elen++] = b;
    }
    stream[slen++] = (uint8_t)(m1_pad / 16U);
    memset(stream + slen, 0, m1_pad);
    memcpy(stream + slen, meta1, strlen(meta1));
    slen += m1_pad;

    for (i = 0U; i < 16U; i++) {
        uint8_t b = (uint8_t)(0x40U + i);
        stream[slen++] = b;
        expected[elen++] = b;
    }
    stream[slen++] = (uint8_t)(m2_pad / 16U);
    memset(stream + slen, 0, m2_pad);
    memcpy(stream + slen, meta2, strlen(meta2));
    slen += m2_pad;

    for (i = 0U; i < 16U; i++) {
        uint8_t b = (uint8_t)(0x80U + i);
        stream[slen++] = b;
        expected[elen++] = b;
    }
    stream[slen++] = (uint8_t)(m3_pad / 16U);
    memset(stream + slen, 'X', m3_pad);
    memcpy(stream + slen, "StreamTitle='", 13U);
    stream[slen + m3_pad - 2U] = (uint8_t)'\'';
    stream[slen + m3_pad - 1U] = (uint8_t)';';
    slen += m3_pad;

    for (i = 0U; i < 16U; i++) {
        uint8_t b = (uint8_t)(0xC0U + i);
        stream[slen++] = b;
        expected[elen++] = b;
    }

    /* Split RIGHT INSIDE header, icy-metaint boundary, length byte, and meta payload. */
    split_pts[0] = 20U;                          /* mid-header */
    split_pts[1] = hdr_len + 16U;                /* exact end of audio block 1, before L */
    split_pts[2] = hdr_len + 17U;                /* right after L byte 1 */
    split_pts[3] = hdr_len + 17U + 13U;          /* mid StreamTitle='... */
    split_pts[4] = hdr_len + 17U + m1_pad + 5U;  /* mid audio block 2 */
    split_pts[5] = hdr_len + 17U + m1_pad + 16U + 1U; /* right after L byte 2 */
    split_pts[6] = hdr_len + 17U + m1_pad + 17U + m2_pad + 16U; /* before L byte 3 */
    split_pts[7] = hdr_len + 17U + m1_pad + 17U + m2_pad + 17U + 150U; /* mid oversized meta */
    split_pts[8] = slen;

    for (i = 0U; i < 9U; i++) {
        size_t chunk = split_pts[i] - prev;
        server_send(&env, &srv, stream + prev, chunk, 1200U + (uint32_t)i * 10U);
        prev = split_pts[i];
    }

    assert(net_radio_state(&env.radio) == NET_RADIO_STREAMING);
    assert(env.sink.start_calls == 1U);
    assert(env.sink.start_codec == NET_RADIO_CODEC_MP3);
    assert(env.sink.start_rate == 44100U);
    assert(env.sink.start_channels == 2U);
    assert(strcmp(env.sink.start_station, "Groove Salad") == 0);

    /* Pushed audio must be 100% pure MP3 payload with zero metadata bytes. */
    assert(env.sink.audio_len == elen);
    assert(memcmp(env.sink.audio, expected, elen) == 0);

    assert(env.sink.meta_calls == 3U);
    assert(strcmp(env.sink.meta_titles[0], "Artist - Track Name") == 0);
    assert(strcmp(env.sink.meta_stations[0], "Groove Salad") == 0);
    assert(strcmp(env.sink.meta_titles[1], "Don't Stop - Live") == 0);
    assert(strlen(env.sink.meta_titles[2]) == NET_RADIO_TITLE_MAX - 1U);

    net_radio_get_info(&env.radio, &info);
    assert(info.state == NET_RADIO_STREAMING);
    assert(info.codec == NET_RADIO_CODEC_MP3);
    assert(info.sample_rate == 44100U);
    assert(info.channels == 2U);
    assert(info.bitrate_kbps == 128U);
    assert(info.icy_metaint == 16U);
    assert(info.bytes_rx == elen);
    assert(strcmp(info.station, "Groove Salad") == 0);

    /* Verify stream_push() returning 0 still advances icy-metaint counters without desync. */
    {
        uint8_t extra[32];
        const char *m4 = "StreamTitle='After Zero';";
        size_t m4_pad = 32U;
        uint8_t blk[80];
        size_t bl = 0U;

        env.sink.return_zero_push = true;
        memset(extra, 0xEE, 16U);
        /* Audio block 4 ended exactly at the metaint boundary: next byte is L. */
        blk[bl++] = 0U;
        memcpy(blk + bl, extra, 16U);
        bl += 16U;
        blk[bl++] = (uint8_t)(m4_pad / 16U);
        memset(blk + bl, 0, m4_pad);
        memcpy(blk + bl, m4, strlen(m4));
        bl += m4_pad;
        server_send(&env, &srv, blk, bl, 1400U);
        assert(env.sink.meta_calls == 4U);
        assert(strcmp(env.sink.meta_titles[3], "After Zero") == 0);
        assert(env.sink.audio_len == elen);
        net_radio_get_info(&env.radio, &info);
        assert(info.bytes_rx == elen + 16U);
        assert(strcmp(info.title, "After Zero") == 0);
        env.sink.return_zero_push = false;
    }

    /* Clean server EOF (FIN -> CLOSE_WAIT, detected by poll) transitions to
     * IDLE with exactly one stream_eof(false) and a FIN back to the server. */
    server_send_fin(&env, &srv, 1410U);
    assert(env.sink.eof_calls == 0U);
    env.tx.count = 0U;
    net_radio_poll(&env.radio, 1411U);
    assert(net_radio_state(&env.radio) == NET_RADIO_IDLE);
    assert(!tx_has_rst(&env, &srv));
    net_radio_poll(&env.radio, 1412U);
    assert(env.sink.eof_calls == 1U);
    assert(!env.sink.last_eof_error);
}

static void test_redirects_and_errors(void)
{
    static TestEnv env;
    FakeServer srv;
    char err[NET_RADIO_ERR_MAX];
    const uint8_t mp3_bytes[4] = { 0xFFU, 0xFBU, 0x90U, 0x64U };
    const char *redir1 =
        "HTTP/1.1 302 Found\r\n"
        "Location: http://192.168.1.6:8000/stream.mp3\r\n"
        "Connection: close\r\n\r\n";
    const char *redir_rel =
        "HTTP/1.1 301 Moved Permanently\r\n"
        "Location: /alt/stream.mp3\r\n"
        "\r\n";
    const char *redir_https =
        "HTTP/1.1 302 Found\r\n"
        "Location: https://192.168.1.6/secure.mp3\r\n\r\n";
    const char *ok_mp3 =
        "HTTP/1.0 200 OK\r\n"
        "Content-Type: audio/mpeg\r\n\r\n";
    const char *not_found =
        "HTTP/1.1 404 Not Found\r\n"
        "Content-Type: text/plain\r\n\r\nmissing";

    /* 1. Follow 302 absolute http:// redirect. */
    setup_env(&env, NULL);
    assert(net_radio_start(&env.radio, "http://192.168.1.5:8000/old.mp3", 100U,
                           err, sizeof(err)));
    assert(server_accept_handshake(&env, &srv, k_srv_ip, 8000U, 110U));
    env.tx.count = 0U;
    server_send(&env, &srv, redir1, strlen(redir1), 120U);
    assert(tx_has_rst(&env, &srv));
    assert(net_radio_state(&env.radio) == NET_RADIO_CONNECTING);
    assert(env.sink.eof_calls == 0U);

    env.tx.count = 0U;
    net_radio_poll(&env.radio, 125U);
    assert(server_accept_handshake(&env, &srv, k_srv2_ip, 8000U, 130U));
    assert(strstr(srv.req, "GET /stream.mp3 HTTP/1.0\r\n") == srv.req);
    assert(strstr(srv.req, "Host: 192.168.1.6:8000\r\n") != NULL);
    server_send(&env, &srv, ok_mp3, strlen(ok_mp3), 140U);
    server_send(&env, &srv, mp3_bytes, sizeof(mp3_bytes), 145U);
    assert(net_radio_state(&env.radio) == NET_RADIO_STREAMING);
    assert(env.sink.audio_len == sizeof(mp3_bytes));
    assert(memcmp(env.sink.audio, mp3_bytes, sizeof(mp3_bytes)) == 0);

    /* 2. Follow 301 relative redirect. */
    setup_env(&env, NULL);
    assert(net_radio_start(&env.radio, "http://192.168.1.5:8000/start.mp3", 100U,
                           err, sizeof(err)));
    assert(server_accept_handshake(&env, &srv, k_srv_ip, 8000U, 110U));
    server_send(&env, &srv, redir_rel, strlen(redir_rel), 120U);
    env.tx.count = 0U;
    net_radio_poll(&env.radio, 125U);
    assert(server_accept_handshake(&env, &srv, k_srv_ip, 8000U, 130U));
    assert(strstr(srv.req, "GET /alt/stream.mp3 HTTP/1.0\r\n") == srv.req);
    assert(strstr(srv.req, "Host: 192.168.1.5:8000\r\n") != NULL);
    server_send(&env, &srv, ok_mp3, strlen(ok_mp3), 140U);
    assert(net_radio_state(&env.radio) == NET_RADIO_STREAMING);

    /* 3. Reject 302 to https:// */
    setup_env(&env, NULL);
    assert(net_radio_start(&env.radio, "http://192.168.1.5:8000/start.mp3", 100U,
                           err, sizeof(err)));
    assert(server_accept_handshake(&env, &srv, k_srv_ip, 8000U, 110U));
    server_send(&env, &srv, redir_https, strlen(redir_https), 120U);
    assert(net_radio_state(&env.radio) == NET_RADIO_ERROR);
    {
        NetRadioInfo info;
        net_radio_get_info(&env.radio, &info);
        assert(strcmp(info.last_error, "https redirect unsupported") == 0);
    }

    /* 4. Reject > 2 redirects. */
    setup_env(&env, NULL);
    assert(net_radio_start(&env.radio, "http://192.168.1.5:8000/r0", 100U,
                           err, sizeof(err)));
    /* hop 1 */
    assert(server_accept_handshake(&env, &srv, k_srv_ip, 8000U, 110U));
    server_send(&env, &srv, redir_rel, strlen(redir_rel), 120U);
    env.tx.count = 0U;
    net_radio_poll(&env.radio, 125U);
    /* hop 2 */
    assert(server_accept_handshake(&env, &srv, k_srv_ip, 8000U, 130U));
    server_send(&env, &srv, redir_rel, strlen(redir_rel), 140U);
    env.tx.count = 0U;
    net_radio_poll(&env.radio, 145U);
    /* hop 3 -> rejected */
    assert(server_accept_handshake(&env, &srv, k_srv_ip, 8000U, 150U));
    server_send(&env, &srv, redir_rel, strlen(redir_rel), 160U);
    assert(net_radio_state(&env.radio) == NET_RADIO_ERROR);
    {
        NetRadioInfo info;
        net_radio_get_info(&env.radio, &info);
        assert(strcmp(info.last_error, "too many redirects") == 0);
    }

    /* 5. Reject HTTP 404. */
    setup_env(&env, NULL);
    assert(net_radio_start(&env.radio, "http://192.168.1.5:8000/missing", 100U,
                           err, sizeof(err)));
    assert(server_accept_handshake(&env, &srv, k_srv_ip, 8000U, 110U));
    server_send(&env, &srv, not_found, strlen(not_found), 120U);
    assert(net_radio_state(&env.radio) == NET_RADIO_ERROR);
    {
        NetRadioInfo info;
        net_radio_get_info(&env.radio, &info);
        assert(strcmp(info.last_error, "http status 404") == 0);
    }

    /* 6. Peer FIN in the middle of the headers -> ERROR, no stream_eof. */
    setup_env(&env, NULL);
    assert(net_radio_start(&env.radio, "http://192.168.1.5:8000/half", 100U,
                           err, sizeof(err)));
    assert(server_accept_handshake(&env, &srv, k_srv_ip, 8000U, 110U));
    server_send(&env, &srv, "HTTP/1.0 200 OK\r\nContent-", 25U, 120U);
    server_send_fin(&env, &srv, 125U);
    net_radio_poll(&env.radio, 130U);
    assert(net_radio_state(&env.radio) == NET_RADIO_ERROR);
    assert(env.sink.eof_calls == 0U);
    {
        NetRadioInfo info;
        net_radio_get_info(&env.radio, &info);
        assert(strcmp(info.last_error, "unexpected eof") == 0);
    }
}

static size_t build_wav_with_junk(uint8_t *out, uint16_t audio_fmt,
                                  uint16_t channels, uint32_t sample_rate,
                                  uint16_t bits, bool include_junk,
                                  const uint8_t *pcm, size_t pcm_len)
{
    size_t pos = 0U;

    memcpy(out + 0U, "RIFF", 4U);
    put_le32(out + 4U, 0U);
    memcpy(out + 8U, "WAVE", 4U);
    pos = 12U;

    if (include_junk) {
        memcpy(out + pos, "JUNK", 4U);
        put_le32(out + pos + 4U, 5U); /* odd chunk size tests 1-byte pad */
        memset(out + pos + 8U, 0, 6U);
        pos += 14U;
    }

    memcpy(out + pos, "fmt ", 4U);
    put_le32(out + pos + 4U, 16U);
    put_le16(out + pos + 8U, audio_fmt);
    put_le16(out + pos + 10U, channels);
    put_le32(out + pos + 12U, sample_rate);
    put_le32(out + pos + 16U, sample_rate * channels * (bits / 8U));
    put_le16(out + pos + 20U, (uint16_t)(channels * (bits / 8U)));
    put_le16(out + pos + 22U, bits);
    pos += 24U;

    memcpy(out + pos, "data", 4U);
    put_le32(out + pos + 4U, (uint32_t)pcm_len);
    pos += 8U;

    if (pcm_len > 0U && pcm != NULL) {
        memcpy(out + pos, pcm, pcm_len);
        pos += pcm_len;
    }
    put_le32(out + 4U, (uint32_t)(pos - 8U));
    return pos;
}

static void test_chunked_wav_and_unsupported(void)
{
    static TestEnv env;
    FakeServer srv;
    char err[NET_RADIO_ERR_MAX];
    NetRadioInfo info;

    /* 1. Chunked transfer encoding with ;ext and split CRLF. */
    {
        const char *hdr =
            "HTTP/1.1 200 OK\r\n"
            "Content-Type: audio/mpeg\r\n"
            "Transfer-Encoding: chunked\r\n\r\n";
        const char *part1 = "5;ext=1\r\nHello\r";
        const char *part2 = "\n6\r\n World\r\n0\r\n\r\n";

        setup_env(&env, NULL);
        assert(net_radio_start(&env.radio, "http://192.168.1.5:8000/c.mp3",
                               100U, err, sizeof(err)));
        assert(server_accept_handshake(&env, &srv, k_srv_ip, 8000U, 110U));
        server_send(&env, &srv, hdr, strlen(hdr), 120U);
        server_send(&env, &srv, part1, strlen(part1), 130U);
        server_send(&env, &srv, part2, strlen(part2), 140U);
        assert(env.sink.audio_len == 11U);
        assert(memcmp(env.sink.audio, "Hello World", 11U) == 0);
        assert(net_radio_state(&env.radio) == NET_RADIO_IDLE);
        assert(env.sink.eof_calls == 1U);
        assert(!env.sink.last_eof_error);
    }

    /* 2. WAV 48000 Hz stereo 16-bit PCM (44-byte header + odd split). */
    {
        const char *hdr =
            "HTTP/1.0 200 OK\r\n"
            "Content-Type: audio/wav\r\n\r\n";
        uint8_t pcm[12];
        uint8_t wav[128];
        size_t wlen;
        size_t i;
        uint16_t wnd = 0U;

        for (i = 0U; i < sizeof(pcm); i++) {
            pcm[i] = (uint8_t)(0x30U + i);
        }
        wlen = build_wav_with_junk(wav, 1U, 2U, 48000U, 16U, false, pcm, sizeof(pcm));
        assert(wlen == 44U + sizeof(pcm));

        setup_env(&env, NULL);
        assert(net_radio_start(&env.radio, "http://192.168.1.5:8000/t.wav",
                               100U, err, sizeof(err)));
        assert(server_accept_handshake(&env, &srv, k_srv_ip, 8000U, 110U));
        /* Player gates stream_free() to 0 until started: the RIFF sniff
         * phase must keep the TCP window open (no deadlock). */
        env.sink.stream_free_val = 0U;
        env.tx.count = 0U;
        server_send(&env, &srv, hdr, strlen(hdr), 120U);
        server_send(&env, &srv, wav, 20U, 130U);
        assert(env.sink.start_calls == 0U);
        assert(last_tx_ack_wnd(&env, &srv, &wnd));
        assert(wnd == NET_TCP_MSS);
        env.tx.count = 0U;
        server_send(&env, &srv, wav + 20U, 24U + 3U, 140U); /* 3 bytes = partial stereo frame */
        assert(env.sink.start_calls == 1U);
        /* Once started, gated stream_free() == 0 pauses the window... */
        assert(last_tx_ack_wnd(&env, &srv, &wnd));
        assert(wnd == 0U);
        /* ...until the player is ready and poll() reopens it to 3*MSS. */
        env.sink.stream_free_val = 16384U;
        env.tx.count = 0U;
        net_radio_poll(&env.radio, 145U);
        assert(last_tx_ack_wnd(&env, &srv, &wnd));
        assert(wnd == NET_RADIO_RX_WINDOW_MAX);
        assert(env.sink.start_codec == NET_RADIO_CODEC_WAV);
        assert(env.sink.start_rate == 48000U);
        assert(env.sink.start_channels == 2U);
        assert(env.sink.audio_len == 0U); /* held until 4th byte arrives */
        server_send(&env, &srv, wav + 47U, wlen - 47U, 150U);
        assert(env.sink.audio_len == sizeof(pcm));
        assert(memcmp(env.sink.audio, pcm, sizeof(pcm)) == 0);
    }

    /* 3. WAV with odd-sized JUNK chunk before fmt/data. */
    {
        const char *hdr =
            "HTTP/1.0 200 OK\r\n"
            "Content-Type: audio/x-wav\r\n\r\n";
        uint8_t pcm[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
        uint8_t wav[128];
        size_t wlen = build_wav_with_junk(wav, 1U, 2U, 44100U, 16U, true,
                                          pcm, sizeof(pcm));
        setup_env(&env, NULL);
        assert(net_radio_start(&env.radio, "http://192.168.1.5:8000/j.wav",
                               100U, err, sizeof(err)));
        assert(server_accept_handshake(&env, &srv, k_srv_ip, 8000U, 110U));
        server_send(&env, &srv, hdr, strlen(hdr), 120U);
        server_send(&env, &srv, wav, wlen, 130U);
        assert(env.sink.start_calls == 1U);
        assert(env.sink.start_rate == 44100U);
        assert(env.sink.audio_len == sizeof(pcm));
        assert(memcmp(env.sink.audio, pcm, sizeof(pcm)) == 0);
    }

    /* 4. Reject non-PCM WAV (float format 3). */
    {
        const char *hdr =
            "HTTP/1.0 200 OK\r\n"
            "Content-Type: audio/wav\r\n\r\n";
        uint8_t wav[64];
        size_t wlen = build_wav_with_junk(wav, 3U, 2U, 48000U, 16U, false, NULL, 0U);
        setup_env(&env, NULL);
        assert(net_radio_start(&env.radio, "http://192.168.1.5:8000/f.wav",
                               100U, err, sizeof(err)));
        assert(server_accept_handshake(&env, &srv, k_srv_ip, 8000U, 110U));
        server_send(&env, &srv, hdr, strlen(hdr), 120U);
        server_send(&env, &srv, wav, wlen, 130U);
        assert(net_radio_state(&env.radio) == NET_RADIO_ERROR);
    }

    /* 5. Constrained WAV ring: non-frame-aligned stream_free() (6 -> 0 -> 6 -> 64)
     * across odd-sized TCP chunks must only ever push whole 4-byte stereo frames
     * with zero L/R channel swap or phase shift. */
    {
        const char *hdr =
            "HTTP/1.0 200 OK\r\n"
            "Content-Type: audio/wav\r\n\r\n";
        uint8_t pcm[64];
        uint8_t wav[128];
        size_t wlen;
        size_t k;
        static const uint16_t expected_frames[] = { 0U, 3U, 6U, 7U, 8U, 9U, 10U, 11U, 12U, 14U };
        size_t expected_count = sizeof(expected_frames) / sizeof(expected_frames[0]);

        for (k = 0U; k < 16U; k++) {
            put_le16(pcm + k * 4U + 0U, (uint16_t)(0x1000U + k)); /* L */
            put_le16(pcm + k * 4U + 2U, (uint16_t)(0x5000U + k)); /* R */
        }
        wlen = build_wav_with_junk(wav, 1U, 2U, 48000U, 16U, false, pcm, 48U);
        assert(wlen == 44U + 48U);

        setup_env(&env, NULL);
        env.sink.enforce_wav_align = true;
        env.sink.consume_free = true;
        assert(net_radio_start(&env.radio, "http://192.168.1.5:8000/align.wav",
                               100U, err, sizeof(err)));
        assert(server_accept_handshake(&env, &srv, k_srv_ip, 8000U, 110U));
        server_send(&env, &srv, hdr, strlen(hdr), 120U);
        server_send(&env, &srv, wav, 44U, 130U);
        assert(env.sink.start_calls == 1U);
        assert(env.sink.start_codec == NET_RADIO_CODEC_WAV);
        assert(env.sink.start_channels == 2U);

        /* Chunk 1: 9 B (F0, F1, F2[0]) with free=6 -> pushes F0 (4 B), drops F1, leaves free=2. */
        env.sink.stream_free_val = 6U;
        server_send(&env, &srv, pcm + 0U, 9U, 140U);
        assert(env.sink.audio_len == 4U);
        assert(env.sink.stream_free_val == 2U);

        /* Chunk 2: 6 B (F2[1..3], F3[0..2]) with free=0 -> drops F2, holds F3[0..2]. */
        env.sink.stream_free_val = 0U;
        server_send(&env, &srv, pcm + 9U, 6U, 150U);
        assert(env.sink.audio_len == 4U);

        /* Chunk 3: 10 B (F3[3], F4, F5, F6[0]) with free=6 -> pushes F3 (4 B), drops F4 & F5, holds F6[0]. */
        env.sink.stream_free_val = 6U;
        server_send(&env, &srv, pcm + 15U, 10U, 160U);
        assert(env.sink.audio_len == 8U);
        assert(env.sink.stream_free_val == 2U);

        /* Chunk 4: 23 B (F6[1..3], F7..F11) with free=64 -> pushes F6..F11 cleanly. */
        env.sink.stream_free_val = 64U;
        server_send(&env, &srv, pcm + 25U, 23U, 170U);
        assert(env.sink.audio_len == 32U);
        net_radio_get_info(&env.radio, &info);
        assert(info.bytes_rx == 48U);

        /* Short frame-aligned stream_push return (4 of 8 B) drops F13 cleanly and keeps F14 aligned. */
        env.sink.stream_free_val = 64U;
        env.sink.push_cap = 4U;
        server_send(&env, &srv, pcm + 48U, 8U, 180U); /* F12, F13 */
        env.sink.push_cap = 0U;
        server_send(&env, &srv, pcm + 56U, 4U, 190U); /* F14 */
        assert(net_radio_state(&env.radio) == NET_RADIO_STREAMING);
        assert(env.sink.audio_len == expected_count * 4U);

        for (k = 0U; k < expected_count; k++) {
            uint16_t got_l = (uint16_t)env.sink.audio[k * 4U + 0U] |
                             ((uint16_t)env.sink.audio[k * 4U + 1U] << 8);
            uint16_t got_r = (uint16_t)env.sink.audio[k * 4U + 2U] |
                             ((uint16_t)env.sink.audio[k * 4U + 3U] << 8);
            assert(got_l == (uint16_t)(0x1000U + expected_frames[k]));
            assert(got_r == (uint16_t)(0x5000U + expected_frames[k]));
        }

        net_radio_get_info(&env.radio, &info);
        assert(info.bytes_rx == 60U);

        /* Non-frame-aligned short stream_push return (contract violation) fails cleanly. */
        env.sink.stream_free_val = 64U;
        env.sink.push_cap = 2U;
        server_send(&env, &srv, pcm + 60U, 4U, 200U); /* F15 */
        assert(net_radio_state(&env.radio) == NET_RADIO_ERROR);
        assert(env.sink.eof_calls == 1U);
        assert(env.sink.last_eof_error);
        net_radio_get_info(&env.radio, &info);
        assert(strcmp(info.last_error, "wav stream misaligned") == 0);
    }

    /* 6. Reject unsupported audio/aacp and text/html. */
    {
        const char *aac_hdr =
            "ICY 200 OK\r\nContent-Type: audio/aacp\r\n\r\n";
        const char *html_hdr =
            "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\n\r\n";

        setup_env(&env, NULL);
        assert(net_radio_start(&env.radio, "http://192.168.1.5:8000/a.aac",
                               100U, err, sizeof(err)));
        assert(server_accept_handshake(&env, &srv, k_srv_ip, 8000U, 110U));
        server_send(&env, &srv, aac_hdr, strlen(aac_hdr), 120U);
        assert(net_radio_state(&env.radio) == NET_RADIO_ERROR);
        net_radio_get_info(&env.radio, &info);
        assert(strcmp(info.last_error, "unsupported stream type") == 0);

        assert(net_radio_start(&env.radio, "http://192.168.1.5:8000/index.html",
                               200U, err, sizeof(err)));
        assert(server_accept_handshake(&env, &srv, k_srv_ip, 8000U, 210U));
        server_send(&env, &srv, html_hdr, strlen(html_hdr), 220U);
        assert(net_radio_state(&env.radio) == NET_RADIO_ERROR);
        net_radio_get_info(&env.radio, &info);
        assert(strcmp(info.last_error, "unsupported stream type") == 0);
    }
}

static bool dummy_accept(void *ctx, NetTcpConn *c)
{
    (void)ctx;
    (void)c;
    return true;
}

static const NetTcpCallbacks k_dummy_srv_cbs = {
    dummy_accept, NULL, NULL, NULL, NULL
};

static void open_server_conn(TestEnv *env, uint16_t dst_port,
                             uint16_t client_port, uint32_t now_ms)
{
    uint8_t frame[NET_FRAME_MAX];
    size_t flen;
    size_t i;
    uint32_t srv_seq = 0U;

    env->tx.count = 0U;
    flen = build_tcp_frame(frame, k_srv_mac, k_srv_ip, client_port,
                           k_our_ip, dst_port, 0x2000U + client_port, 0U,
                           TCP_FLAG_SYN, 4096U, NULL, 0U);
    net_core_rx_frame(&env->core, frame, flen, now_ms);
    for (i = 0U; i < env->tx.count; i++) {
        uint16_t sp = 0U;
        uint16_t dp = 0U;
        uint32_t seq = 0U;
        uint8_t flags = 0U;
        if (frame_tcp_info(env->tx.frames[i], env->tx.lens[i], NULL, &sp, &dp,
                           &seq, NULL, &flags, NULL, NULL, NULL) &&
            sp == dst_port && dp == client_port &&
            (flags & (TCP_FLAG_SYN | TCP_FLAG_ACK)) ==
                (TCP_FLAG_SYN | TCP_FLAG_ACK)) {
            srv_seq = seq + 1U;
            break;
        }
    }
    assert(srv_seq != 0U);
    flen = build_tcp_frame(frame, k_srv_mac, k_srv_ip, client_port,
                           k_our_ip, dst_port, 0x2001U + client_port, srv_seq,
                           TCP_FLAG_ACK, 4096U, NULL, 0U);
    net_core_rx_frame(&env->core, frame, flen, now_ms + 1U);
}

static void close_server_conn(TestEnv *env, uint16_t dst_port,
                              uint16_t client_port, uint32_t now_ms)
{
    size_t i;

    for (i = 0U; i < NET_TCP_MAX_CONNS; i++) {
        NetTcpConn *c = &env->tcp.conns[i];
        if (c->state == NET_TCP_ESTABLISHED &&
            c->local_port == dst_port && c->remote_port == client_port) {
            net_tcp_abort(&env->tcp, c);
            (void)now_ms;
            return;
        }
    }
}

static void test_backpressure_retry_and_stall(void)
{
    static TestEnv env;
    FakeServer srv;
    char err[NET_RADIO_ERR_MAX];
    uint16_t wnd = 0U;
    const char *ok_mp3 =
        "HTTP/1.0 200 OK\r\nContent-Type: audio/mpeg\r\n\r\n";
    const uint8_t payload[4] = { 0x11U, 0x22U, 0x33U, 0x44U };
    NetRadioInfo info;

    /* 1. Backpressure (Clark's SWS): free < 1 MSS pauses at 0, then opens at >= 4096 free. */
    setup_env(&env, NULL);
    assert(net_radio_start(&env.radio, "http://192.168.1.5:8000/bp.mp3",
                           100U, err, sizeof(err)));
    assert(server_accept_handshake(&env, &srv, k_srv_ip, 8000U, 110U));
    server_send(&env, &srv, ok_mp3, strlen(ok_mp3), 120U);
    assert(net_radio_state(&env.radio) == NET_RADIO_STREAMING);

    /* Free = 1459 B (< NET_TCP_MSS) must advertise 0 (never < 1 MSS non-zero window). */
    env.sink.stream_free_val = NET_TCP_MSS - 1U;
    env.tx.count = 0U;
    server_send(&env, &srv, payload, sizeof(payload), 130U);
    assert(last_tx_ack_wnd(&env, &srv, &wnd));
    assert(wnd == 0U);

    /* Free = 512 B (< NET_TCP_MSS) also advertises 0. */
    env.sink.stream_free_val = 512U;
    env.tx.count = 0U;
    server_send(&env, &srv, payload, sizeof(payload), 135U);
    assert(last_tx_ack_wnd(&env, &srv, &wnd));
    assert(wnd == 0U);

    /* Free rises to 2048 (< 4096): no window update emitted yet. */
    env.sink.stream_free_val = 2048U;
    env.tx.count = 0U;
    net_radio_poll(&env.radio, 140U);
    assert(!last_tx_ack_wnd(&env, &srv, &wnd));

    /* Free rises to 4096: window update emitted with 4096 (< 3*MSS). */
    env.sink.stream_free_val = 4096U;
    env.tx.count = 0U;
    net_radio_poll(&env.radio, 150U);
    assert(last_tx_ack_wnd(&env, &srv, &wnd));
    assert(wnd == NET_RADIO_BACKPRESSURE_OPEN);

    /* Lost wake ACK retry: quiet at +249 ms, retries at +250 ms with 3*MSS clamp. */
    env.sink.stream_free_val = 16384U;
    env.tx.count = 0U;
    net_radio_poll(&env.radio, 399U);
    assert(!last_tx_ack_wnd(&env, &srv, &wnd));
    net_radio_poll(&env.radio, 400U);
    assert(last_tx_ack_wnd(&env, &srv, &wnd));
    assert(wnd == NET_RADIO_RX_WINDOW_MAX);

    /* Retry does NOT extend stall timeout from initial wake (t=150 -> stall at t=10150). */
    {
        uint8_t arp[60];
        size_t alen = build_arp_reply(arp, k_srv_mac, k_srv_ip);
        net_core_rx_frame(&env.core, arp, alen, 10100U);
    }
    env.tx.count = 0U;
    net_radio_poll(&env.radio, 10149U);
    assert(net_radio_state(&env.radio) == NET_RADIO_STREAMING);
    net_radio_poll(&env.radio, 10150U);
    assert(net_radio_state(&env.radio) == NET_RADIO_ERROR);
    assert(tx_has_rst(&env, &srv));

    /* Any radio_on_rx() cancels pending wake retries. */
    setup_env(&env, NULL);
    assert(net_radio_start(&env.radio, "http://192.168.1.5:8000/bp2.mp3",
                           100U, err, sizeof(err)));
    assert(server_accept_handshake(&env, &srv, k_srv_ip, 8000U, 110U));
    server_send(&env, &srv, ok_mp3, strlen(ok_mp3), 120U);
    env.sink.stream_free_val = NET_TCP_MSS - 1U;
    env.tx.count = 0U;
    server_send(&env, &srv, payload, sizeof(payload), 130U);
    assert(last_tx_ack_wnd(&env, &srv, &wnd) && wnd == 0U);
    env.sink.stream_free_val = 16384U;
    env.tx.count = 0U;
    net_radio_poll(&env.radio, 150U);
    assert(last_tx_ack_wnd(&env, &srv, &wnd) && wnd == NET_RADIO_RX_WINDOW_MAX);
    server_send(&env, &srv, payload, sizeof(payload), 200U);
    env.tx.count = 0U;
    net_radio_poll(&env.radio, 500U);
    assert(!last_tx_ack_wnd(&env, &srv, &wnd));

    /* 2. Stall timeout (10,000 ms) across uint32_t wraparound. */
    env.sink.eof_calls = 0U;
    {
        /* Refresh the ARP cache so the RST is not deferred behind ARP. */
        uint8_t arp[60];
        size_t alen = build_arp_reply(arp, k_srv_mac, k_srv_ip);
        net_core_rx_frame(&env.core, arp, alen, 0xFFFFEFFFU);
    }
    server_send(&env, &srv, payload, sizeof(payload), 0xFFFFF000U);
    env.tx.count = 0U;
    net_radio_poll(&env.radio, 0xFFFFF000U + 9999U);
    assert(net_radio_state(&env.radio) == NET_RADIO_STREAMING);
    assert(env.sink.eof_calls == 0U);

    net_radio_poll(&env.radio, 0xFFFFF000U + 10000U);
    assert(net_radio_state(&env.radio) == NET_RADIO_ERROR);
    assert(env.sink.eof_calls == 1U);
    assert(env.sink.last_eof_error);
    assert(tx_has_rst(&env, &srv));

    /* 3. TCP pool busy (all 5 slots occupied: 4 HTTP + 1 Console) -> retry every 50 ms. */
    setup_env(&env, &k_dummy_srv_cbs);
    open_server_conn(&env, 80U, 41001U, 10U);
    open_server_conn(&env, 80U, 41002U, 20U);
    open_server_conn(&env, 80U, 41003U, 30U);
    open_server_conn(&env, 80U, 41004U, 40U);
    open_server_conn(&env, 2323U, 42001U, 50U);

    env.tx.count = 0U;
    assert(net_radio_start(&env.radio, "http://192.168.1.5:8000/pool.mp3",
                           1000U, err, sizeof(err)));
    assert(net_radio_state(&env.radio) == NET_RADIO_CONNECTING);
    assert(env.tx.count == 0U);

    /* Free 1 HTTP slot, poll at 1049 ms (< 50 ms) -> still waiting. */
    close_server_conn(&env, 80U, 41004U, 1010U);
    env.tx.count = 0U;
    net_radio_poll(&env.radio, 1049U);
    assert(env.tx.count == 0U);

    /* Poll at 1050 ms -> retries and sends SYN. */
    net_radio_poll(&env.radio, 1050U);
    assert(server_accept_handshake(&env, &srv, k_srv_ip, 8000U, 1060U));
    assert(net_radio_state(&env.radio) == NET_RADIO_HTTP_HDR);

    /* 4. Pool stays full for 1000 ms -> NET_RADIO_ERROR ("tcp pool busy"). */
    setup_env(&env, &k_dummy_srv_cbs);
    open_server_conn(&env, 80U, 41001U, 10U);
    open_server_conn(&env, 80U, 41002U, 20U);
    open_server_conn(&env, 80U, 41003U, 30U);
    open_server_conn(&env, 80U, 41004U, 40U);
    open_server_conn(&env, 2323U, 42001U, 50U);

    assert(net_radio_start(&env.radio, "http://192.168.1.5:8000/busy.mp3",
                           2000U, err, sizeof(err)));
    net_radio_poll(&env.radio, 2999U);
    assert(net_radio_state(&env.radio) == NET_RADIO_CONNECTING);
    net_radio_poll(&env.radio, 3000U);
    assert(net_radio_state(&env.radio) == NET_RADIO_ERROR);
    net_radio_get_info(&env.radio, &info);
    assert(strcmp(info.last_error, "tcp pool busy") == 0);

    /* 5. net_tcp_tick() must not race net_radio_poll()'s 10 s stall timeout:
     * (a) window_update at t+9500 ms keeps the stream alive past t+10000 ms,
     * (b) on a true silent stall with net_tcp_tick() run BEFORE net_radio_poll(),
     *     net_radio_poll() emits RST + NET_RADIO_ERROR + stream_eof(true). */
    setup_env(&env, NULL);
    assert(net_radio_start(&env.radio, "http://192.168.1.5:8000/race.mp3",
                           100U, err, sizeof(err)));
    assert(server_accept_handshake(&env, &srv, k_srv_ip, 8000U, 110U));
    server_send(&env, &srv, ok_mp3, strlen(ok_mp3), 120U);
    assert(net_radio_state(&env.radio) == NET_RADIO_STREAMING);

    /* Pause window at t=130 ms. */
    env.sink.stream_free_val = 0U;
    env.tx.count = 0U;
    server_send(&env, &srv, payload, sizeof(payload), 130U);
    assert(last_tx_ack_wnd(&env, &srv, &wnd));
    assert(wnd == 0U);

    /* Reopen window at t=130+9500=9630 ms; net_tcp conn->last_activity_ms stays 130. */
    env.sink.stream_free_val = 4096U;
    env.tx.count = 0U;
    net_tcp_tick(&env.tcp, 9630U);
    net_radio_poll(&env.radio, 9630U);
    assert(last_tx_ack_wnd(&env, &srv, &wnd));
    assert(wnd == NET_RADIO_BACKPRESSURE_OPEN);
    assert(net_radio_state(&env.radio) == NET_RADIO_STREAMING);

    /* Past original 10 s idle mark (t=10130, 10500): no FIN, no RST, still streaming. */
    env.tx.count = 0U;
    net_tcp_tick(&env.tcp, 10130U);
    net_radio_poll(&env.radio, 10130U);
    net_tcp_tick(&env.tcp, 10500U);
    net_radio_poll(&env.radio, 10500U);
    assert(!tx_has_fin(&env, &srv));
    assert(!tx_has_rst(&env, &srv));
    assert(net_radio_state(&env.radio) == NET_RADIO_STREAMING);
    assert(env.sink.eof_calls == 0U);

    /* Server resumes at t=130+11000=11130 ms; payload flows normally. */
    server_send(&env, &srv, payload, sizeof(payload), 11130U);
    assert(net_radio_state(&env.radio) == NET_RADIO_STREAMING);
    assert(env.sink.audio_len == sizeof(payload) * 2U);

    /* True silent stall after t=11130 ms: run net_tcp_tick() BEFORE net_radio_poll(). */
    {
        uint8_t arp[60];
        size_t alen = build_arp_reply(arp, k_srv_mac, k_srv_ip);
        net_core_rx_frame(&env.core, arp, alen, 21100U);
    }
    env.tx.count = 0U;
    net_tcp_tick(&env.tcp, 21129U);
    net_radio_poll(&env.radio, 21129U);
    assert(net_radio_state(&env.radio) == NET_RADIO_STREAMING);
    assert(env.sink.eof_calls == 0U);
    assert(!tx_has_fin(&env, &srv));
    assert(!tx_has_rst(&env, &srv));

    env.tx.count = 0U;
    net_tcp_tick(&env.tcp, 21130U);
    assert(!tx_has_fin(&env, &srv));
    assert(!tx_has_rst(&env, &srv));
    net_radio_poll(&env.radio, 21130U);
    assert(net_radio_state(&env.radio) == NET_RADIO_ERROR);
    net_radio_get_info(&env.radio, &info);
    assert(strcmp(info.last_error, "stream stall timeout") == 0);
    assert(!tx_has_fin(&env, &srv));
    assert(tx_has_rst(&env, &srv));
    assert(env.sink.eof_calls == 1U);
    assert(env.sink.last_eof_error);
}

int main(void)
{
    test_url_parser();
    test_dns_icy_split_demux();
    test_redirects_and_errors();
    test_chunked_wav_and_unsupported();
    test_backpressure_retry_and_stall();
    printf("PASS: net_radio_test\n");
    return 0;
}
