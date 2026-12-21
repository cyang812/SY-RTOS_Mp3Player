#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "net_core.h"

#define TEST_MAX_TX_FRAMES 8U
#define TEST_IP(a, b, c, d) \
    (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | ((uint32_t)(c) << 8) | (uint32_t)(d))

typedef struct {
    size_t count;
    size_t lens[TEST_MAX_TX_FRAMES];
    uint8_t frames[TEST_MAX_TX_FRAMES][NET_FRAME_MAX];
} CaptureTx;

typedef struct {
    uint32_t calls;
    uint32_t src_ip;
    uint16_t src_port;
    uint32_t dst_ip;
    uint16_t dst_port;
    uint32_t now_ms;
    size_t len;
    uint8_t data[NET_ETH_MTU];
} CaptureUdp;

typedef struct {
    uint32_t calls;
    uint32_t src_ip;
    uint32_t dst_ip;
    uint32_t now_ms;
    size_t len;
    uint8_t data[NET_ETH_MTU];
} CaptureTcp;

static const uint8_t k_our_mac[6] = { 0x02U, 0x11U, 0x22U, 0x33U, 0x44U, 0x55U };
static const uint8_t k_peer_mac[6] = { 0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU, 0x01U };
static const uint8_t k_gw_mac[6] = { 0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU, 0xFEU };
static const uint8_t k_bcast_mac[6] = { 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU };

static const uint32_t k_our_ip = TEST_IP(192, 168, 1, 42);
static const uint32_t k_mask = TEST_IP(255, 255, 255, 0);
static const uint32_t k_gw_ip = TEST_IP(192, 168, 1, 1);
static const uint32_t k_peer_ip = TEST_IP(192, 168, 1, 100);
static const uint32_t k_remote_ip = TEST_IP(10, 20, 30, 40);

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

static void capture_udp_fn(void *ctx, uint32_t src_ip, uint16_t src_port,
                           uint32_t dst_ip, uint16_t dst_port,
                           const uint8_t *payload, size_t len, uint32_t now_ms)
{
    CaptureUdp *cap = (CaptureUdp *)ctx;
    cap->calls++;
    cap->src_ip = src_ip;
    cap->src_port = src_port;
    cap->dst_ip = dst_ip;
    cap->dst_port = dst_port;
    cap->now_ms = now_ms;
    cap->len = len;
    if (len > 0U) {
        memcpy(cap->data, payload, len);
    }
}

static void capture_tcp_fn(void *ctx, uint32_t src_ip, uint32_t dst_ip,
                           const uint8_t *seg, size_t len, uint32_t now_ms)
{
    CaptureTcp *cap = (CaptureTcp *)ctx;
    cap->calls++;
    cap->src_ip = src_ip;
    cap->dst_ip = dst_ip;
    cap->now_ms = now_ms;
    cap->len = len;
    if (len > 0U) {
        memcpy(cap->data, seg, len);
    }
}

static void setup_core(NetCore *core, CaptureTx *tx)
{
    capture_tx_reset(tx);
    net_core_init(core, k_our_mac, capture_tx_fn, tx);
    net_core_set_link(core, true);
    net_core_set_ipv4(core, k_our_ip, k_mask, k_gw_ip);
}

static size_t build_arp_frame(uint8_t *out, const uint8_t dst_mac[6],
                              const uint8_t src_mac[6], uint16_t oper,
                              const uint8_t sha[6], uint32_t spa,
                              const uint8_t tha[6], uint32_t tpa)
{
    memset(out, 0, 60U);
    memcpy(out + 0U, dst_mac, 6U);
    memcpy(out + 6U, src_mac, 6U);
    net_put_be16(out + 12U, 0x0806U);
    net_put_be16(out + 14U, 1U);
    net_put_be16(out + 16U, 0x0800U);
    out[18U] = 6U;
    out[19U] = 4U;
    net_put_be16(out + 20U, oper);
    memcpy(out + 22U, sha, 6U);
    net_put_be32(out + 28U, spa);
    memcpy(out + 32U, tha, 6U);
    net_put_be32(out + 38U, tpa);
    return 60U;
}

static size_t build_ipv4_frame(uint8_t *out, const uint8_t dst_mac[6],
                               const uint8_t src_mac[6], uint32_t src_ip,
                               uint32_t dst_ip, uint8_t proto, uint16_t flags_frag,
                               const uint8_t *payload, size_t payload_len)
{
    size_t total_len = 20U + payload_len;
    uint16_t csum;

    memcpy(out + 0U, dst_mac, 6U);
    memcpy(out + 6U, src_mac, 6U);
    net_put_be16(out + 12U, 0x0800U);

    out[14U] = 0x45U;
    out[15U] = 0U;
    net_put_be16(out + 16U, (uint16_t)total_len);
    net_put_be16(out + 18U, 0x1234U);
    net_put_be16(out + 20U, flags_frag);
    out[22U] = 64U;
    out[23U] = proto;
    net_put_be16(out + 24U, 0U);
    net_put_be32(out + 26U, src_ip);
    net_put_be32(out + 30U, dst_ip);
    csum = net_ipv4_checksum(out + 14U, 20U);
    net_put_be16(out + 24U, csum);

    if (payload_len > 0U) {
        memcpy(out + 34U, payload, payload_len);
    }
    return 14U + total_len;
}

static void test_endian_and_checksum(void)
{
    uint8_t buf[4];
    static const uint8_t rfc1071[] = {
        0x45U, 0x00U, 0x00U, 0x73U, 0x00U, 0x00U, 0x40U, 0x00U,
        0x40U, 0x11U, 0xB8U, 0x61U, 0xC0U, 0xA8U, 0x00U, 0x01U,
        0xC0U, 0xA8U, 0x00U, 0xC7U
    };

    net_put_be16(buf, 0xABCDU);
    assert(buf[0] == 0xABU && buf[1] == 0xCDU);
    assert(net_be16(buf) == 0xABCDU);

    net_put_be32(buf, 0x12345678U);
    assert(buf[0] == 0x12U && buf[1] == 0x34U && buf[2] == 0x56U && buf[3] == 0x78U);
    assert(net_be32(buf) == 0x12345678U);

    assert(net_ipv4_checksum(rfc1071, sizeof(rfc1071)) == 0U);
}

static void test_arp_request_reply_and_cache(void)
{
    static NetCore core;
    static CaptureTx tx;
    uint8_t frame[128];
    uint8_t zero_mac[6] = { 0 };
    size_t n;
    const uint8_t *reply;

    setup_core(&core, &tx);

    /* ARP request for another IP must be ignored. */
    n = build_arp_frame(frame, k_bcast_mac, k_peer_mac, 1U,
                        k_peer_mac, k_peer_ip, zero_mac, TEST_IP(192, 168, 1, 99));
    net_core_rx_frame(&core, frame, n, 100U);
    assert(tx.count == 0U);

    /* ARP request for our IP emits ARP reply and caches sender. */
    n = build_arp_frame(frame, k_bcast_mac, k_peer_mac, 1U,
                        k_peer_mac, k_peer_ip, zero_mac, k_our_ip);
    net_core_rx_frame(&core, frame, n, 100U);
    assert(tx.count == 1U);
    assert(tx.lens[0] >= 60U);
    reply = tx.frames[0];
    assert(memcmp(reply + 0U, k_peer_mac, 6U) == 0);
    assert(memcmp(reply + 6U, k_our_mac, 6U) == 0);
    assert(net_be16(reply + 12U) == 0x0806U);
    assert(net_be16(reply + 20U) == 2U);
    assert(memcmp(reply + 22U, k_our_mac, 6U) == 0);
    assert(net_be32(reply + 28U) == k_our_ip);
    assert(memcmp(reply + 32U, k_peer_mac, 6U) == 0);
    assert(net_be32(reply + 38U) == k_peer_ip);

    /* Subsequent UDP send to k_peer_ip hits ARP cache directly. */
    capture_tx_reset(&tx);
    {
        static const uint8_t msg[] = "hi";
        assert(net_core_send_udp(&core, k_peer_ip, 1234U, 5678U, msg, 2U, 200U));
    }
    assert(tx.count == 1U);
    assert(net_be16(tx.frames[0] + 12U) == 0x0800U);
    assert(memcmp(tx.frames[0] + 0U, k_peer_mac, 6U) == 0);

    /* Probe and announce helpers. */
    capture_tx_reset(&tx);
    assert(net_core_send_arp_probe(&core, TEST_IP(169, 254, 12, 34)));
    assert(tx.count == 1U);
    assert(memcmp(tx.frames[0] + 0U, k_bcast_mac, 6U) == 0);
    assert(net_be16(tx.frames[0] + 20U) == 1U);
    assert(net_be32(tx.frames[0] + 28U) == 0U);
    assert(net_be32(tx.frames[0] + 38U) == TEST_IP(169, 254, 12, 34));

    capture_tx_reset(&tx);
    assert(net_core_send_arp_announce(&core));
    assert(tx.count == 1U);
    assert(net_be16(tx.frames[0] + 20U) == 1U);
    assert(net_be32(tx.frames[0] + 28U) == k_our_ip);
    assert(net_be32(tx.frames[0] + 38U) == k_our_ip);
}

static void test_icmp_echo_and_bad_checksum_and_fragments(void)
{
    static NetCore core;
    static CaptureTx tx;
    uint8_t icmp[8U + 64U];
    uint8_t frame[256];
    size_t n;
    size_t i;
    uint16_t csum;
    const uint8_t *rf;

    setup_core(&core, &tx);

    icmp[0] = 8U; /* Echo Request */
    icmp[1] = 0U;
    net_put_be16(icmp + 2U, 0U);
    net_put_be16(icmp + 4U, 0x4242U); /* ID */
    net_put_be16(icmp + 6U, 0x0007U); /* Seq */
    for (i = 0U; i < 64U; i++) {
        icmp[8U + i] = (uint8_t)(0x30U + i);
    }
    csum = net_ipv4_checksum(icmp, sizeof(icmp));
    net_put_be16(icmp + 2U, csum);

    n = build_ipv4_frame(frame, k_our_mac, k_peer_mac, k_peer_ip, k_our_ip,
                         NET_IP_PROTO_ICMP, 0U, icmp, sizeof(icmp));
    net_core_rx_frame(&core, frame, n, 500U);

    assert(tx.count == 1U);
    rf = tx.frames[0];
    assert(tx.lens[0] == 14U + 20U + sizeof(icmp));
    assert(memcmp(rf + 0U, k_peer_mac, 6U) == 0);
    assert(memcmp(rf + 6U, k_our_mac, 6U) == 0);
    assert(net_be16(rf + 12U) == 0x0800U);
    assert(net_ipv4_checksum(rf + 14U, 20U) == 0U);
    assert(net_be32(rf + 26U) == k_our_ip);
    assert(net_be32(rf + 30U) == k_peer_ip);
    assert(rf[23U] == NET_IP_PROTO_ICMP);
    assert(rf[34U] == 0U && rf[35U] == 0U); /* Echo Reply */
    assert(net_be16(rf + 38U) == 0x4242U);
    assert(net_be16(rf + 40U) == 0x0007U);
    assert(memcmp(rf + 42U, icmp + 8U, 64U) == 0);
    assert(net_ipv4_checksum(rf + 34U, sizeof(icmp)) == 0U);

    /* Corrupt IPv4 header checksum -> dropped, rx_bad_csum increments. */
    capture_tx_reset(&tx);
    frame[24U] ^= 0xFFU;
    net_core_rx_frame(&core, frame, n, 510U);
    assert(tx.count == 0U);
    assert(core.stats.rx_bad_csum == 1U);

    /* IPv4 fragment (MF bit set) -> dropped cleanly. */
    n = build_ipv4_frame(frame, k_our_mac, k_peer_mac, k_peer_ip, k_our_ip,
                         NET_IP_PROTO_ICMP, 0x2000U, icmp, sizeof(icmp));
    net_core_rx_frame(&core, frame, n, 520U);
    assert(tx.count == 0U);
    assert(core.stats.rx_frag_drop == 1U);

    /* IPv4 fragment (non-zero offset) -> dropped cleanly. */
    n = build_ipv4_frame(frame, k_our_mac, k_peer_mac, k_peer_ip, k_our_ip,
                         NET_IP_PROTO_ICMP, 0x0008U, icmp, sizeof(icmp));
    net_core_rx_frame(&core, frame, n, 530U);
    assert(tx.count == 0U);
    assert(core.stats.rx_frag_drop == 2U);

    /* Corrupt ICMP checksum -> dropped, rx_bad_csum increments. */
    icmp[8U] ^= 0x01U;
    n = build_ipv4_frame(frame, k_our_mac, k_peer_mac, k_peer_ip, k_our_ip,
                         NET_IP_PROTO_ICMP, 0U, icmp, sizeof(icmp));
    net_core_rx_frame(&core, frame, n, 540U);
    assert(tx.count == 0U);
    assert(core.stats.rx_bad_csum == 2U);
}

static void test_cold_arp_queue_and_gateway_resolution(void)
{
    static NetCore core;
    static CaptureTx tx;
    uint8_t frame[128];
    static const uint8_t payload[] = "ping-udp";
    size_t n;

    setup_core(&core, &tx);

    /* On-subnet cold ARP sends ARP Request and queues 1 pending packet. */
    assert(net_core_send_udp(&core, k_peer_ip, 5000U, 6000U, payload, 8U, 1000U));
    assert(tx.count == 1U);
    assert(net_be16(tx.frames[0] + 12U) == 0x0806U);
    assert(net_be16(tx.frames[0] + 20U) == 1U);
    assert(net_be32(tx.frames[0] + 38U) == k_peer_ip);
    assert(core.stats.tx_arp_queued == 1U);

    /* Feeding ARP Reply flushes queued UDP packet automatically. */
    capture_tx_reset(&tx);
    n = build_arp_frame(frame, k_our_mac, k_peer_mac, 2U,
                        k_peer_mac, k_peer_ip, k_our_mac, k_our_ip);
    net_core_rx_frame(&core, frame, n, 1050U);
    assert(tx.count == 1U);
    assert(memcmp(tx.frames[0] + 0U, k_peer_mac, 6U) == 0);
    assert(net_be16(tx.frames[0] + 12U) == 0x0800U);
    assert(net_be32(tx.frames[0] + 30U) == k_peer_ip);
    assert(tx.frames[0][23U] == NET_IP_PROTO_UDP);
    assert(net_be16(tx.frames[0] + 34U) == 5000U);
    assert(net_be16(tx.frames[0] + 36U) == 6000U);
    assert(memcmp(tx.frames[0] + 42U, payload, 8U) == 0);
    assert(net_ipv4_checksum(tx.frames[0] + 14U, 20U) == 0U);
    assert(net_transport_checksum(k_our_ip, k_peer_ip, NET_IP_PROTO_UDP,
                                  tx.frames[0] + 34U, 16U) == 0U);

    /* Off-subnet destination resolves gateway MAC, not destination IP. */
    capture_tx_reset(&tx);
    assert(net_core_send_udp(&core, k_remote_ip, 5001U, 6001U, payload, 8U, 2000U));
    assert(tx.count == 1U);
    assert(net_be16(tx.frames[0] + 12U) == 0x0806U);
    assert(net_be32(tx.frames[0] + 38U) == k_gw_ip);

    capture_tx_reset(&tx);
    n = build_arp_frame(frame, k_our_mac, k_gw_mac, 2U,
                        k_gw_mac, k_gw_ip, k_our_mac, k_our_ip);
    net_core_rx_frame(&core, frame, n, 2010U);
    assert(tx.count == 1U);
    assert(memcmp(tx.frames[0] + 0U, k_gw_mac, 6U) == 0);
    assert(net_be32(tx.frames[0] + 30U) == k_remote_ip);

    /* Verify pending packet times out if ARP reply never arrives. */
    capture_tx_reset(&tx);
    assert(net_core_send_udp(&core, TEST_IP(192, 168, 1, 200), 5002U, 6002U,
                             payload, 8U, 3000U));
    assert(tx.count == 1U);
    net_core_tick(&core, 6500U);
    assert(core.stats.tx_arp_timeout == 1U);

    /* Late ARP reply after timeout must not send stale packet. */
    capture_tx_reset(&tx);
    n = build_arp_frame(frame, k_our_mac, k_peer_mac, 2U,
                        k_peer_mac, TEST_IP(192, 168, 1, 200), k_our_mac, k_our_ip);
    net_core_rx_frame(&core, frame, n, 6600U);
    assert(tx.count == 0U);
}

static void test_multicast_and_broadcast_mapping(void)
{
    static NetCore core;
    static CaptureTx tx;
    static const uint8_t mdns_mac[6] = { 0x01U, 0x00U, 0x5EU, 0x00U, 0x00U, 0xFBU };
    static const uint8_t payload[] = "mdns";

    setup_core(&core, &tx);

    /* Multicast 224.0.0.251:5353 maps straight to 01:00:5E:00:00:FB without ARP. */
    assert(net_core_send_udp(&core, TEST_IP(224, 0, 0, 251), 5353U, 5353U,
                             payload, 4U, 100U));
    assert(tx.count == 1U);
    assert(memcmp(tx.frames[0] + 0U, mdns_mac, 6U) == 0);
    assert(net_be16(tx.frames[0] + 12U) == 0x0800U);
    assert(net_be32(tx.frames[0] + 30U) == TEST_IP(224, 0, 0, 251));
    assert(core.stats.tx_arp_queued == 0U);

    /* Broadcast 255.255.255.255 maps straight to FF:FF:FF:FF:FF:FF without ARP. */
    capture_tx_reset(&tx);
    net_core_set_ipv4(&core, 0U, 0U, 0U); /* Must also work before DHCP lease. */
    assert(net_core_send_udp(&core, TEST_IP(255, 255, 255, 255), 68U, 67U,
                             payload, 4U, 200U));
    assert(tx.count == 1U);
    assert(memcmp(tx.frames[0] + 0U, k_bcast_mac, 6U) == 0);
    assert(net_be32(tx.frames[0] + 26U) == 0U);
    assert(net_be32(tx.frames[0] + 30U) == TEST_IP(255, 255, 255, 255));
    assert(core.stats.tx_arp_queued == 0U);
}

static void test_udp_tcp_dispatch_and_link_down(void)
{
    static NetCore core;
    static CaptureTx tx;
    static CaptureUdp udp_cap;
    static CaptureTcp tcp_cap;
    static const uint8_t mdns_mac[6] = { 0x01U, 0x00U, 0x5EU, 0x00U, 0x00U, 0xFBU };
    uint8_t udp_seg[8U + 5U];
    uint8_t tcp_seg[20U];
    uint8_t frame[128];
    uint16_t csum;
    size_t n;
    size_t i;

    setup_core(&core, &tx);
    memset(&udp_cap, 0, sizeof(udp_cap));
    memset(&tcp_cap, 0, sizeof(tcp_cap));

    assert(net_core_register_udp(&core, 5353U, capture_udp_fn, &udp_cap));
    net_core_set_tcp_handler(&core, capture_tcp_fn, &tcp_cap);

    /* Enforce fixed UDP handler capacity. */
    for (i = 1U; i < NET_UDP_MAX_HANDLERS; i++) {
        assert(net_core_register_udp(&core, (uint16_t)(9000U + i), capture_udp_fn, &udp_cap));
    }
    assert(!net_core_register_udp(&core, 9999U, capture_udp_fn, &udp_cap));

    /* Incoming multicast UDP on registered port invokes handler. */
    net_put_be16(udp_seg + 0U, 40000U);
    net_put_be16(udp_seg + 2U, 5353U);
    net_put_be16(udp_seg + 4U, (uint16_t)sizeof(udp_seg));
    net_put_be16(udp_seg + 6U, 0U);
    memcpy(udp_seg + 8U, "hello", 5U);
    csum = net_transport_checksum(k_peer_ip, TEST_IP(224, 0, 0, 251),
                                  NET_IP_PROTO_UDP, udp_seg, sizeof(udp_seg));
    net_put_be16(udp_seg + 6U, csum == 0U ? 0xFFFFU : csum);
    n = build_ipv4_frame(frame, mdns_mac, k_peer_mac, k_peer_ip,
                         TEST_IP(224, 0, 0, 251), NET_IP_PROTO_UDP, 0U,
                         udp_seg, sizeof(udp_seg));
    net_core_rx_frame(&core, frame, n, 777U);

    assert(udp_cap.calls == 1U);
    assert(udp_cap.src_ip == k_peer_ip);
    assert(udp_cap.src_port == 40000U);
    assert(udp_cap.dst_ip == TEST_IP(224, 0, 0, 251));
    assert(udp_cap.dst_port == 5353U);
    assert(udp_cap.now_ms == 777U);
    assert(udp_cap.len == 5U);
    assert(memcmp(udp_cap.data, "hello", 5U) == 0);

    /* Incoming TCP segment invokes TCP handler. */
    memset(tcp_seg, 0, sizeof(tcp_seg));
    net_put_be16(tcp_seg + 0U, 54321U);
    net_put_be16(tcp_seg + 2U, 80U);
    tcp_seg[12U] = 0x50U;
    tcp_seg[13U] = 0x02U; /* SYN */
    n = build_ipv4_frame(frame, k_our_mac, k_peer_mac, k_peer_ip, k_our_ip,
                         NET_IP_PROTO_TCP, 0U, tcp_seg, sizeof(tcp_seg));
    net_core_rx_frame(&core, frame, n, 888U);

    assert(tcp_cap.calls == 1U);
    assert(tcp_cap.src_ip == k_peer_ip);
    assert(tcp_cap.dst_ip == k_our_ip);
    assert(tcp_cap.now_ms == 888U);
    assert(tcp_cap.len == sizeof(tcp_seg));
    assert(memcmp(tcp_cap.data, tcp_seg, sizeof(tcp_seg)) == 0);

    /* Populate ARP cache and queue 1 pending TX, then drop link. */
    capture_tx_reset(&tx);
    n = build_arp_frame(frame, k_our_mac, k_peer_mac, 2U,
                        k_peer_mac, k_peer_ip, k_our_mac, k_our_ip);
    net_core_rx_frame(&core, frame, n, 900U);
    assert(net_core_send_udp(&core, TEST_IP(192, 168, 1, 77), 1000U, 2000U,
                             (const uint8_t *)"x", 1U, 910U));
    assert(tx.count == 1U); /* ARP request */

    net_core_set_link(&core, false);

    /* TX must fail while link is down. */
    capture_tx_reset(&tx);
    assert(!net_core_send_udp(&core, k_peer_ip, 1000U, 2000U,
                              (const uint8_t *)"x", 1U, 920U));
    assert(tx.count == 0U);

    /* Bringing link back up: ARP cache is empty and pending TX is gone. */
    net_core_set_link(&core, true);
    n = build_arp_frame(frame, k_our_mac, k_peer_mac, 2U,
                        k_peer_mac, TEST_IP(192, 168, 1, 77), k_our_mac, k_our_ip);
    net_core_rx_frame(&core, frame, n, 930U);
    assert(tx.count == 0U);

    /* Sending to previously cached k_peer_ip now triggers a fresh ARP Request. */
    assert(net_core_send_udp(&core, k_peer_ip, 1000U, 2000U,
                             (const uint8_t *)"y", 1U, 940U));
    assert(tx.count == 1U);
    assert(net_be16(tx.frames[0] + 12U) == 0x0806U);

    /* ARP cache TTL expiry at 60,000 ms. */
    capture_tx_reset(&tx);
    n = build_arp_frame(frame, k_our_mac, k_peer_mac, 2U,
                        k_peer_mac, k_peer_ip, k_our_mac, k_our_ip);
    net_core_rx_frame(&core, frame, n, 1000U);
    assert(tx.count == 1U); /* flushed pending "y" */
    capture_tx_reset(&tx);
    net_core_tick(&core, 1000U + 60000U);
    assert(net_core_send_udp(&core, k_peer_ip, 1000U, 2000U,
                             (const uint8_t *)"z", 1U, 61001U));
    assert(tx.count == 1U);
    assert(net_be16(tx.frames[0] + 12U) == 0x0806U);
}

int main(void)
{
    test_endian_and_checksum();
    test_arp_request_reply_and_cache();
    test_icmp_echo_and_bad_checksum_and_fragments();
    test_cold_arp_queue_and_gateway_resolution();
    test_multicast_and_broadcast_mapping();
    test_udp_tcp_dispatch_and_link_down();
    puts("PASS: net_core Ethernet, ARP, IPv4, ICMP, and UDP verified");
    return 0;
}
