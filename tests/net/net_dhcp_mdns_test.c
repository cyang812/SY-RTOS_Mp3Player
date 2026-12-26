#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "net_core.h"
#include "net_dhcp.h"
#include "net_mdns.h"

#define TEST_MAX_TX_FRAMES 8U
#define TEST_IP(a, b, c, d) \
    (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | ((uint32_t)(c) << 8) | (uint32_t)(d))

#define DHCP_MAGIC_COOKIE 0x63825363U
#define DHCP_PORT_SERVER  67U
#define DHCP_PORT_CLIENT  68U
#define MDNS_PORT         5353U
#define MDNS_MCAST_IP     TEST_IP(224, 0, 0, 251)
#define BCAST_IP          TEST_IP(255, 255, 255, 255)

typedef struct {
    size_t count;
    size_t lens[TEST_MAX_TX_FRAMES];
    uint8_t frames[TEST_MAX_TX_FRAMES][NET_FRAME_MAX];
} CaptureTx;

typedef struct {
    uint32_t calls;
    uint32_t ip;
    uint32_t mask;
    uint32_t gw;
    NetDhcpState state;
} IpChangeLog;

typedef struct {
    uint8_t msg_type;
    bool has_req_ip;
    uint32_t req_ip;
    bool has_server_id;
    uint32_t server_id;
    bool has_client_id;
    bool has_param_list;
    uint8_t param_list[16];
    uint8_t param_list_len;
} ParsedDhcpOpts;

static const uint8_t k_our_mac[6] = { 0x02U, 0x11U, 0x22U, 0x33U, 0x44U, 0x55U };
static const uint8_t k_srv_mac[6] = { 0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU, 0x01U };
static const uint8_t k_peer_mac[6] = { 0x10U, 0x20U, 0x30U, 0x40U, 0x50U, 0x60U };
static const uint8_t k_bcast_mac[6] = { 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU };
static const uint8_t k_mdns_mac[6] = { 0x01U, 0x00U, 0x5EU, 0x00U, 0x00U, 0xFBU };

static const uint32_t k_srv_ip = TEST_IP(192, 168, 1, 1);
static const uint32_t k_offer_ip = TEST_IP(192, 168, 1, 42);
static const uint32_t k_late_ip = TEST_IP(192, 168, 1, 55);
static const uint32_t k_mask = TEST_IP(255, 255, 255, 0);
static const uint32_t k_gw_ip = TEST_IP(192, 168, 1, 1);
static const uint32_t k_peer_ip = TEST_IP(192, 168, 1, 100);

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

static void on_ip_change(void *ctx, uint32_t ip, uint32_t mask,
                         uint32_t gw, NetDhcpState state)
{
    IpChangeLog *log = (IpChangeLog *)ctx;
    log->calls++;
    log->ip = ip;
    log->mask = mask;
    log->gw = gw;
    log->state = state;
}

static size_t build_arp_reply(uint8_t *out, const uint8_t dst_mac[6],
                              const uint8_t src_mac[6], uint32_t spa,
                              uint32_t tpa)
{
    memset(out, 0, 60U);
    memcpy(out + 0U, dst_mac, 6U);
    memcpy(out + 6U, src_mac, 6U);
    net_put_be16(out + 12U, NET_ETH_TYPE_ARP);
    net_put_be16(out + 14U, 1U);
    net_put_be16(out + 16U, NET_ETH_TYPE_IPV4);
    out[18U] = 6U;
    out[19U] = 4U;
    net_put_be16(out + 20U, 2U);
    memcpy(out + 22U, src_mac, 6U);
    net_put_be32(out + 28U, spa);
    memcpy(out + 32U, dst_mac, 6U);
    net_put_be32(out + 38U, tpa);
    return 60U;
}

static size_t build_udp_frame(uint8_t *out, const uint8_t dst_mac[6],
                              const uint8_t src_mac[6], uint32_t src_ip,
                              uint32_t dst_ip, uint16_t src_port,
                              uint16_t dst_port, const uint8_t *payload,
                              size_t payload_len)
{
    size_t udp_len = 8U + payload_len;
    size_t ip_len = 20U + udp_len;
    uint16_t csum;

    memcpy(out + 0U, dst_mac, 6U);
    memcpy(out + 6U, src_mac, 6U);
    net_put_be16(out + 12U, NET_ETH_TYPE_IPV4);

    out[14U] = 0x45U;
    out[15U] = 0U;
    net_put_be16(out + 16U, (uint16_t)ip_len);
    net_put_be16(out + 18U, 0x2222U);
    net_put_be16(out + 20U, 0U);
    out[22U] = 64U;
    out[23U] = NET_IP_PROTO_UDP;
    net_put_be16(out + 24U, 0U);
    net_put_be32(out + 26U, src_ip);
    net_put_be32(out + 30U, dst_ip);
    net_put_be16(out + 24U, net_ipv4_checksum(out + 14U, 20U));

    net_put_be16(out + 34U, src_port);
    net_put_be16(out + 36U, dst_port);
    net_put_be16(out + 38U, (uint16_t)udp_len);
    net_put_be16(out + 40U, 0U);
    if (payload_len > 0U) {
        memcpy(out + 42U, payload, payload_len);
    }
    csum = net_transport_checksum(src_ip, dst_ip, NET_IP_PROTO_UDP,
                                  out + 34U, udp_len);
    net_put_be16(out + 40U, csum == 0U ? 0xFFFFU : csum);
    return 14U + ip_len;
}

static size_t build_dhcp_reply(uint8_t *out, uint32_t xid, uint8_t msg_type,
                               uint32_t yiaddr, uint32_t mask, uint32_t gw,
                               uint32_t server_id, uint32_t lease_s,
                               const uint8_t chaddr[6])
{
    size_t pos = 240U;

    memset(out, 0, 300U);
    out[0U] = 2U; /* BOOTREPLY */
    out[1U] = 1U; /* Ethernet */
    out[2U] = 6U; /* MAC len */
    net_put_be32(out + 4U, xid);
    net_put_be32(out + 16U, yiaddr);
    memcpy(out + 28U, chaddr, 6U);
    net_put_be32(out + 236U, DHCP_MAGIC_COOKIE);

    out[pos++] = 53U;
    out[pos++] = 1U;
    out[pos++] = msg_type;

    if (server_id != 0U) {
        out[pos++] = 54U;
        out[pos++] = 4U;
        net_put_be32(out + pos, server_id);
        pos += 4U;
    }
    if (mask != 0U) {
        out[pos++] = 1U;
        out[pos++] = 4U;
        net_put_be32(out + pos, mask);
        pos += 4U;
    }
    if (gw != 0U) {
        out[pos++] = 3U;
        out[pos++] = 4U;
        net_put_be32(out + pos, gw);
        pos += 4U;
    }
    if (lease_s != 0U) {
        out[pos++] = 51U;
        out[pos++] = 4U;
        net_put_be32(out + pos, lease_s);
        pos += 4U;
    }
    out[pos++] = 255U;
    return 300U;
}

static void parse_dhcp_options(const uint8_t *pkt, size_t len, ParsedDhcpOpts *out)
{
    size_t i = 240U;
    memset(out, 0, sizeof(*out));
    assert(len >= 241U);
    assert(net_be32(pkt + 236U) == DHCP_MAGIC_COOKIE);

    while (i < len) {
        uint8_t code = pkt[i++];
        uint8_t opt_len;
        if (code == 0U) {
            continue;
        }
        if (code == 255U) {
            break;
        }
        assert(i < len);
        opt_len = pkt[i++];
        assert(opt_len <= len - i);
        if (code == 53U && opt_len == 1U) {
            out->msg_type = pkt[i];
        } else if (code == 50U && opt_len == 4U) {
            out->has_req_ip = true;
            out->req_ip = net_be32(pkt + i);
        } else if (code == 54U && opt_len == 4U) {
            out->has_server_id = true;
            out->server_id = net_be32(pkt + i);
        } else if (code == 61U && opt_len == 7U) {
            out->has_client_id = true;
        } else if (code == 55U && opt_len <= sizeof(out->param_list)) {
            out->has_param_list = true;
            out->param_list_len = opt_len;
            memcpy(out->param_list, pkt + i, opt_len);
        }
        i += opt_len;
    }
}

static const uint8_t *verify_dhcp_tx_frame(const CaptureTx *tx, size_t idx,
                                           uint32_t expected_src_ip,
                                           uint32_t expected_dst_ip,
                                           size_t *dhcp_len_out)
{
    const uint8_t *f = tx->frames[idx];
    size_t flen = tx->lens[idx];
    size_t udp_len;
    size_t dhcp_len;

    assert(flen >= 42U + 300U);
    assert(net_be16(f + 12U) == NET_ETH_TYPE_IPV4);
    assert(net_ipv4_checksum(f + 14U, 20U) == 0U);
    assert(f[22U] == 64U);
    assert(f[23U] == NET_IP_PROTO_UDP);
    assert(net_be32(f + 26U) == expected_src_ip);
    assert(net_be32(f + 30U) == expected_dst_ip);
    assert(net_be16(f + 34U) == DHCP_PORT_CLIENT);
    assert(net_be16(f + 36U) == DHCP_PORT_SERVER);

    udp_len = net_be16(f + 38U);
    assert(udp_len >= 8U + 300U);
    assert(net_transport_checksum(expected_src_ip, expected_dst_ip,
                                  NET_IP_PROTO_UDP, f + 34U, udp_len) == 0U);
    dhcp_len = udp_len - 8U;
    assert(f[42U] == 1U); /* BOOTREQUEST */
    assert(f[43U] == 1U); /* Ethernet */
    assert(f[44U] == 6U); /* hlen */
    assert(memcmp(f + 42U + 28U, k_our_mac, 6U) == 0);
    assert(net_be32(f + 42U + 236U) == DHCP_MAGIC_COOKIE);

    *dhcp_len_out = dhcp_len;
    return f + 42U;
}

static size_t encode_dns_name(uint8_t *out, const char *dotted)
{
    size_t pos = 0U;
    const char *p = dotted;

    while (*p != '\0') {
        const char *dot = strchr(p, '.');
        size_t label_len = dot != NULL ? (size_t)(dot - p) : strlen(p);
        assert(label_len > 0U && label_len <= 63U);
        out[pos++] = (uint8_t)label_len;
        memcpy(out + pos, p, label_len);
        pos += label_len;
        if (dot == NULL) {
            break;
        }
        p = dot + 1;
    }
    out[pos++] = 0U;
    return pos;
}

static size_t build_mdns_query(uint8_t *out, const char *name,
                               uint16_t qtype, uint16_t qclass, uint16_t flags)
{
    size_t pos = 12U;
    memset(out, 0, 12U);
    net_put_be16(out + 2U, flags);
    net_put_be16(out + 4U, 1U); /* QDCOUNT = 1 */
    pos += encode_dns_name(out + pos, name);
    net_put_be16(out + pos, qtype);
    pos += 2U;
    net_put_be16(out + pos, qclass);
    pos += 2U;
    return pos;
}

static void verify_mdns_a_response(const CaptureTx *tx, size_t idx,
                                   const char *expected_name,
                                   uint32_t expected_ip)
{
    const uint8_t *f = tx->frames[idx];
    size_t udp_len;
    const uint8_t *dns;
    size_t dns_len;
    uint8_t expected_wire[128];
    size_t wire_len;
    size_t off;

    assert(memcmp(f + 0U, k_mdns_mac, 6U) == 0);
    assert(net_be16(f + 12U) == NET_ETH_TYPE_IPV4);
    assert(net_ipv4_checksum(f + 14U, 20U) == 0U);
    assert(f[22U] == 255U); /* RFC 6762 requires IPv4 TTL = 255 for mDNS */
    assert(f[23U] == NET_IP_PROTO_UDP);
    assert(net_be32(f + 26U) == expected_ip);
    assert(net_be32(f + 30U) == MDNS_MCAST_IP);
    assert(net_be16(f + 34U) == MDNS_PORT);
    assert(net_be16(f + 36U) == MDNS_PORT);

    udp_len = net_be16(f + 38U);
    assert(net_transport_checksum(expected_ip, MDNS_MCAST_IP,
                                  NET_IP_PROTO_UDP, f + 34U, udp_len) == 0U);
    dns = f + 42U;
    dns_len = udp_len - 8U;

    assert(dns_len >= 12U);
    assert(net_be16(dns + 0U) == 0U);      /* ID = 0 */
    assert(net_be16(dns + 2U) == 0x8400U); /* QR=1, AA=1 */
    assert(net_be16(dns + 4U) == 0U);      /* QDCOUNT = 0 */
    assert(net_be16(dns + 6U) == 1U);      /* ANCOUNT = 1 */
    assert(net_be16(dns + 8U) == 0U);      /* NSCOUNT = 0 */
    assert(net_be16(dns + 10U) == 0U);     /* ARCOUNT = 0 */

    wire_len = encode_dns_name(expected_wire, expected_name);
    off = 12U;
    assert(dns_len == off + wire_len + 14U);
    assert(memcmp(dns + off, expected_wire, wire_len) == 0);
    off += wire_len;

    assert(net_be16(dns + off + 0U) == 1U);                  /* TYPE = A */
    assert((net_be16(dns + off + 2U) & 0x7FFFU) == 1U);      /* CLASS = IN */
    assert(net_be32(dns + off + 4U) == 120U);                /* TTL = 120 */
    assert(net_be16(dns + off + 8U) == 4U);                  /* RDLENGTH = 4 */
    assert(net_be32(dns + off + 10U) == expected_ip);        /* RDATA = ip */
}

static void test_dhcp_discover_offer_request_ack_renew_and_link_down(void)
{
    static NetCore core;
    static CaptureTx tx;
    static NetDhcp dhcp;
    static IpChangeLog log;
    uint8_t dhcp_pkt[300];
    uint8_t frame[512];
    const uint8_t *tx_dhcp;
    size_t tx_dhcp_len = 0U;
    size_t n;
    uint32_t xid;
    uint32_t renew_xid;
    ParsedDhcpOpts opts;

    memset(&tx, 0, sizeof(tx));
    memset(&log, 0, sizeof(log));
    net_core_init(&core, k_our_mac, capture_tx_fn, &tx);
    net_dhcp_init(&dhcp, &core, 0x12345678U, on_ip_change, &log);
    assert(net_dhcp_state(&dhcp) == NET_DHCP_IDLE);

    net_core_set_link(&core, true);
    net_dhcp_on_link(&dhcp, true, 100U);
    assert(net_dhcp_state(&dhcp) == NET_DHCP_SELECTING);
    assert(tx.count == 1U);
    assert(memcmp(tx.frames[0] + 0U, k_bcast_mac, 6U) == 0);

    tx_dhcp = verify_dhcp_tx_frame(&tx, 0U, 0U, BCAST_IP, &tx_dhcp_len);
    xid = net_be32(tx_dhcp + 4U);
    assert(xid != 0U);
    parse_dhcp_options(tx_dhcp, tx_dhcp_len, &opts);
    assert(opts.msg_type == 1U); /* DISCOVER */

    /* OFFER with mismatched XID must be ignored. */
    capture_tx_reset(&tx);
    n = build_dhcp_reply(dhcp_pkt, xid ^ 0x55U, 2U, k_offer_ip, k_mask, k_gw_ip,
                         k_srv_ip, 3600U, k_our_mac);
    n = build_udp_frame(frame, k_bcast_mac, k_srv_mac, k_srv_ip, BCAST_IP,
                        DHCP_PORT_SERVER, DHCP_PORT_CLIENT, dhcp_pkt, n);
    net_core_rx_frame(&core, frame, n, 120U);
    assert(net_dhcp_state(&dhcp) == NET_DHCP_SELECTING);
    assert(tx.count == 0U);

    /* Matching OFFER triggers DHCP REQUEST with options 50 and 54. */
    n = build_dhcp_reply(dhcp_pkt, xid, 2U, k_offer_ip, k_mask, k_gw_ip,
                         k_srv_ip, 3600U, k_our_mac);
    n = build_udp_frame(frame, k_bcast_mac, k_srv_mac, k_srv_ip, BCAST_IP,
                        DHCP_PORT_SERVER, DHCP_PORT_CLIENT, dhcp_pkt, n);
    net_core_rx_frame(&core, frame, n, 150U);
    assert(net_dhcp_state(&dhcp) == NET_DHCP_REQUESTING);
    assert(tx.count == 1U);

    tx_dhcp = verify_dhcp_tx_frame(&tx, 0U, 0U, BCAST_IP, &tx_dhcp_len);
    assert(net_be32(tx_dhcp + 4U) == xid);
    parse_dhcp_options(tx_dhcp, tx_dhcp_len, &opts);
    assert(opts.msg_type == 3U); /* REQUEST */
    assert(opts.has_req_ip && opts.req_ip == k_offer_ip);
    assert(opts.has_server_id && opts.server_id == k_srv_ip);

    /* Matching ACK transitions to BOUND, updates core->ip, fires callback, sends gARP. */
    capture_tx_reset(&tx);
    n = build_dhcp_reply(dhcp_pkt, xid, 5U, k_offer_ip, k_mask, k_gw_ip,
                         k_srv_ip, 3600U, k_our_mac);
    n = build_udp_frame(frame, k_bcast_mac, k_srv_mac, k_srv_ip, BCAST_IP,
                        DHCP_PORT_SERVER, DHCP_PORT_CLIENT, dhcp_pkt, n);
    net_core_rx_frame(&core, frame, n, 200U);
    assert(net_dhcp_state(&dhcp) == NET_DHCP_BOUND);
    assert(core.ip == k_offer_ip);
    assert(core.mask == k_mask);
    assert(core.gw == k_gw_ip);
    assert(log.calls == 1U);
    assert(log.ip == k_offer_ip && log.mask == k_mask && log.gw == k_gw_ip);
    assert(log.state == NET_DHCP_BOUND);
    assert(tx.count == 1U);
    assert(net_be16(tx.frames[0] + 12U) == NET_ETH_TYPE_ARP);
    assert(net_be16(tx.frames[0] + 20U) == 1U);
    assert(net_be32(tx.frames[0] + 28U) == k_offer_ip);
    assert(net_be32(tx.frames[0] + 38U) == k_offer_ip);

    /* Prime server MAC in ARP cache so unicast renewal emits IPv4 directly. */
    n = build_arp_reply(frame, k_our_mac, k_srv_mac, k_srv_ip, k_offer_ip);
    net_core_rx_frame(&core, frame, n, 1800000U);

    /* Just before T1 (lease/2 = 1800 s): no renewal yet. */
    capture_tx_reset(&tx);
    net_dhcp_tick(&dhcp, 200U + 1799999U);
    assert(net_dhcp_state(&dhcp) == NET_DHCP_BOUND);
    assert(tx.count == 0U);

    /* At T1: emits unicast DHCP REQUEST to server_id with ciaddr set, no opt 50/54. */
    net_dhcp_tick(&dhcp, 200U + 1800000U);
    assert(net_dhcp_state(&dhcp) == NET_DHCP_RENEWING);
    assert(tx.count == 1U);
    assert(memcmp(tx.frames[0] + 0U, k_srv_mac, 6U) == 0);
    tx_dhcp = verify_dhcp_tx_frame(&tx, 0U, k_offer_ip, k_srv_ip, &tx_dhcp_len);
    renew_xid = net_be32(tx_dhcp + 4U);
    assert(net_be32(tx_dhcp + 12U) == k_offer_ip); /* ciaddr */
    assert(net_be16(tx_dhcp + 10U) == 0U);         /* unicast flags */
    parse_dhcp_options(tx_dhcp, tx_dhcp_len, &opts);
    assert(opts.msg_type == 3U);
    assert(!opts.has_req_ip);
    assert(!opts.has_server_id);

    /* Renewal ACK returns state to BOUND. */
    capture_tx_reset(&tx);
    n = build_dhcp_reply(dhcp_pkt, renew_xid, 5U, k_offer_ip, k_mask, k_gw_ip,
                         k_srv_ip, 3600U, k_our_mac);
    n = build_udp_frame(frame, k_our_mac, k_srv_mac, k_srv_ip, k_offer_ip,
                        DHCP_PORT_SERVER, DHCP_PORT_CLIENT, dhcp_pkt, n);
    net_core_rx_frame(&core, frame, n, 200U + 1800100U);
    assert(net_dhcp_state(&dhcp) == NET_DHCP_BOUND);

    /* Link-down resets cleanly to IDLE and clears IP to 0. */
    net_dhcp_on_link(&dhcp, false, 200U + 1800200U);
    net_core_set_link(&core, false);
    assert(net_dhcp_state(&dhcp) == NET_DHCP_IDLE);
    assert(core.ip == 0U && core.mask == 0U && core.gw == 0U);
    assert(log.ip == 0U && log.state == NET_DHCP_IDLE);

    capture_tx_reset(&tx);
    net_dhcp_tick(&dhcp, 200U + 2000000U);
    assert(tx.count == 0U);
}

static void test_dhcp_linklocal_fallback_and_late_upgrade(void)
{
    static NetCore core;
    static CaptureTx tx;
    static NetDhcp dhcp;
    static IpChangeLog log;
    uint8_t dhcp_pkt[300];
    uint8_t frame[512];
    const uint8_t *tx_dhcp;
    size_t tx_dhcp_len = 0U;
    size_t n;
    uint32_t ll_ip;
    uint32_t bg_xid;
    uint8_t b0;
    uint8_t b1;
    ParsedDhcpOpts opts;

    memset(&tx, 0, sizeof(tx));
    memset(&log, 0, sizeof(log));
    net_core_init(&core, k_our_mac, capture_tx_fn, &tx);
    net_dhcp_init(&dhcp, &core, 0xCAFEBABEU, on_ip_change, &log);
    net_core_set_link(&core, true);

    /* 3 DISCOVER attempts at t=0, t=3000, t=6000. */
    net_dhcp_on_link(&dhcp, true, 0U);
    assert(tx.count == 1U);
    net_dhcp_tick(&dhcp, 2999U);
    assert(tx.count == 1U);
    net_dhcp_tick(&dhcp, 3000U);
    assert(tx.count == 2U);
    net_dhcp_tick(&dhcp, 6000U);
    assert(tx.count == 3U);
    assert(net_dhcp_state(&dhcp) == NET_DHCP_SELECTING);

    /* At ~9 s with no reply -> LINKLOCAL, ARP probe, 169.254.<1..254>.<1..254>. */
    capture_tx_reset(&tx);
    net_dhcp_tick(&dhcp, 8999U);
    assert(net_dhcp_state(&dhcp) == NET_DHCP_SELECTING);
    assert(tx.count == 0U);

    net_dhcp_tick(&dhcp, 9000U);
    assert(net_dhcp_state(&dhcp) == NET_DHCP_LINKLOCAL);
    ll_ip = core.ip;
    assert(((ll_ip >> 24) & 0xFFU) == 169U);
    assert(((ll_ip >> 16) & 0xFFU) == 254U);
    b0 = (uint8_t)((ll_ip >> 8) & 0xFFU);
    b1 = (uint8_t)(ll_ip & 0xFFU);
    assert(b0 >= 1U && b0 <= 254U);
    assert(b1 >= 1U && b1 <= 254U);
    assert(core.mask == TEST_IP(255, 255, 0, 0));
    assert(core.gw == 0U);
    assert(log.calls == 1U && log.ip == ll_ip && log.state == NET_DHCP_LINKLOCAL);

    /* Verify ARP probe frame. */
    assert(tx.count == 1U);
    assert(memcmp(tx.frames[0] + 0U, k_bcast_mac, 6U) == 0);
    assert(net_be16(tx.frames[0] + 12U) == NET_ETH_TYPE_ARP);
    assert(net_be16(tx.frames[0] + 20U) == 1U);
    assert(net_be32(tx.frames[0] + 28U) == 0U);
    assert(net_be32(tx.frames[0] + 38U) == ll_ip);

    /* Background DISCOVER emitted 30 s later while keeping LINKLOCAL IP. */
    capture_tx_reset(&tx);
    net_dhcp_tick(&dhcp, 9000U + 29999U);
    assert(tx.count == 0U);

    net_dhcp_tick(&dhcp, 9000U + 30000U);
    assert(net_dhcp_state(&dhcp) == NET_DHCP_LINKLOCAL);
    assert(core.ip == ll_ip);
    assert(tx.count == 1U);
    tx_dhcp = verify_dhcp_tx_frame(&tx, 0U, 0U, BCAST_IP, &tx_dhcp_len);
    bg_xid = net_be32(tx_dhcp + 4U);
    parse_dhcp_options(tx_dhcp, tx_dhcp_len, &opts);
    assert(opts.msg_type == 1U);

    /* NAK during late REQUESTING returns safely to LINKLOCAL without dropping IP. */
    capture_tx_reset(&tx);
    n = build_dhcp_reply(dhcp_pkt, bg_xid, 2U, k_late_ip, k_mask, k_gw_ip,
                         k_srv_ip, 1800U, k_our_mac);
    n = build_udp_frame(frame, k_bcast_mac, k_srv_mac, k_srv_ip, BCAST_IP,
                        DHCP_PORT_SERVER, DHCP_PORT_CLIENT, dhcp_pkt, n);
    net_core_rx_frame(&core, frame, n, 39100U);
    assert(net_dhcp_state(&dhcp) == NET_DHCP_REQUESTING);
    assert(core.ip == ll_ip);
    assert(tx.count == 1U);
    tx_dhcp = verify_dhcp_tx_frame(&tx, 0U, 0U, BCAST_IP, &tx_dhcp_len);
    parse_dhcp_options(tx_dhcp, tx_dhcp_len, &opts);
    assert(opts.msg_type == 3U);

    capture_tx_reset(&tx);
    n = build_dhcp_reply(dhcp_pkt, bg_xid, 6U, 0U, 0U, 0U,
                         k_srv_ip, 0U, k_our_mac);
    n = build_udp_frame(frame, k_bcast_mac, k_srv_mac, k_srv_ip, BCAST_IP,
                        DHCP_PORT_SERVER, DHCP_PORT_CLIENT, dhcp_pkt, n);
    net_core_rx_frame(&core, frame, n, 39150U);
    assert(net_dhcp_state(&dhcp) == NET_DHCP_LINKLOCAL);
    assert(core.ip == ll_ip);

    /* Next background DISCOVER 30 s later upgrades cleanly to BOUND. */
    net_dhcp_tick(&dhcp, 39150U + 30000U);
    assert(tx.count == 1U);
    tx_dhcp = verify_dhcp_tx_frame(&tx, 0U, 0U, BCAST_IP, &tx_dhcp_len);
    bg_xid = net_be32(tx_dhcp + 4U);

    capture_tx_reset(&tx);
    n = build_dhcp_reply(dhcp_pkt, bg_xid, 2U, k_late_ip, k_mask, k_gw_ip,
                         k_srv_ip, 1800U, k_our_mac);
    n = build_udp_frame(frame, k_bcast_mac, k_srv_mac, k_srv_ip, BCAST_IP,
                        DHCP_PORT_SERVER, DHCP_PORT_CLIENT, dhcp_pkt, n);
    net_core_rx_frame(&core, frame, n, 69200U);
    assert(net_dhcp_state(&dhcp) == NET_DHCP_REQUESTING);
    assert(tx.count == 1U);

    capture_tx_reset(&tx);
    n = build_dhcp_reply(dhcp_pkt, bg_xid, 5U, k_late_ip, k_mask, k_gw_ip,
                         k_srv_ip, 1800U, k_our_mac);
    n = build_udp_frame(frame, k_bcast_mac, k_srv_mac, k_srv_ip, BCAST_IP,
                        DHCP_PORT_SERVER, DHCP_PORT_CLIENT, dhcp_pkt, n);
    net_core_rx_frame(&core, frame, n, 69250U);
    assert(net_dhcp_state(&dhcp) == NET_DHCP_BOUND);
    assert(core.ip == k_late_ip);
    assert(log.ip == k_late_ip && log.state == NET_DHCP_BOUND);
    assert(tx.count == 1U);
    assert(net_be16(tx.frames[0] + 12U) == NET_ETH_TYPE_ARP);
}

static void test_dhcp_malformed_and_nak_restart(void)
{
    static NetCore core;
    static CaptureTx tx;
    static NetDhcp dhcp;
    uint8_t dhcp_pkt[300];
    uint8_t frame[512];
    const uint8_t *tx_dhcp;
    size_t tx_dhcp_len = 0U;
    size_t n;
    uint32_t xid;
    ParsedDhcpOpts opts;

    memset(&tx, 0, sizeof(tx));
    net_core_init(&core, k_our_mac, capture_tx_fn, &tx);
    net_dhcp_init(&dhcp, &core, 0x00000001U, NULL, NULL);
    net_core_set_link(&core, true);
    net_dhcp_on_link(&dhcp, true, 10U);
    assert(tx.count == 1U);
    tx_dhcp = verify_dhcp_tx_frame(&tx, 0U, 0U, BCAST_IP, &tx_dhcp_len);
    xid = net_be32(tx_dhcp + 4U);

    /* Truncated packet, bad cookie, wrong MAC, wrong src_port, bad opt len. */
    capture_tx_reset(&tx);
    memset(dhcp_pkt, 0, sizeof(dhcp_pkt));
    n = build_udp_frame(frame, k_bcast_mac, k_srv_mac, k_srv_ip, BCAST_IP,
                        DHCP_PORT_SERVER, DHCP_PORT_CLIENT, dhcp_pkt, 100U);
    net_core_rx_frame(&core, frame, n, 20U);

    n = build_dhcp_reply(dhcp_pkt, xid, 2U, k_offer_ip, k_mask, k_gw_ip,
                         k_srv_ip, 3600U, k_our_mac);
    dhcp_pkt[236U] = 0x00U;
    n = build_udp_frame(frame, k_bcast_mac, k_srv_mac, k_srv_ip, BCAST_IP,
                        DHCP_PORT_SERVER, DHCP_PORT_CLIENT, dhcp_pkt, n);
    net_core_rx_frame(&core, frame, n, 21U);

    n = build_dhcp_reply(dhcp_pkt, xid, 2U, k_offer_ip, k_mask, k_gw_ip,
                         k_srv_ip, 3600U, k_peer_mac);
    n = build_udp_frame(frame, k_bcast_mac, k_srv_mac, k_srv_ip, BCAST_IP,
                        DHCP_PORT_SERVER, DHCP_PORT_CLIENT, dhcp_pkt, n);
    net_core_rx_frame(&core, frame, n, 22U);

    n = build_dhcp_reply(dhcp_pkt, xid, 2U, k_offer_ip, k_mask, k_gw_ip,
                         k_srv_ip, 3600U, k_our_mac);
    n = build_udp_frame(frame, k_bcast_mac, k_srv_mac, k_srv_ip, BCAST_IP,
                        1234U, DHCP_PORT_CLIENT, dhcp_pkt, n);
    net_core_rx_frame(&core, frame, n, 23U);

    memset(dhcp_pkt, 0, sizeof(dhcp_pkt));
    dhcp_pkt[0U] = 2U;
    dhcp_pkt[1U] = 1U;
    dhcp_pkt[2U] = 6U;
    net_put_be32(dhcp_pkt + 4U, xid);
    net_put_be32(dhcp_pkt + 16U, k_offer_ip);
    memcpy(dhcp_pkt + 28U, k_our_mac, 6U);
    net_put_be32(dhcp_pkt + 236U, DHCP_MAGIC_COOKIE);
    dhcp_pkt[240U] = 53U;
    dhcp_pkt[241U] = 200U; /* Out-of-bounds option length */
    n = build_udp_frame(frame, k_bcast_mac, k_srv_mac, k_srv_ip, BCAST_IP,
                        DHCP_PORT_SERVER, DHCP_PORT_CLIENT, dhcp_pkt, 245U);
    net_core_rx_frame(&core, frame, n, 24U);

    assert(net_dhcp_state(&dhcp) == NET_DHCP_SELECTING);
    assert(tx.count == 0U);

    /* OFFER -> REQUESTING -> NAK restarts SELECTING with fresh DISCOVER. */
    n = build_dhcp_reply(dhcp_pkt, xid, 2U, k_offer_ip, k_mask, k_gw_ip,
                         k_srv_ip, 3600U, k_our_mac);
    n = build_udp_frame(frame, k_bcast_mac, k_srv_mac, k_srv_ip, BCAST_IP,
                        DHCP_PORT_SERVER, DHCP_PORT_CLIENT, dhcp_pkt, n);
    net_core_rx_frame(&core, frame, n, 30U);
    assert(net_dhcp_state(&dhcp) == NET_DHCP_REQUESTING);

    capture_tx_reset(&tx);
    n = build_dhcp_reply(dhcp_pkt, xid, 6U, 0U, 0U, 0U,
                         k_srv_ip, 0U, k_our_mac);
    n = build_udp_frame(frame, k_bcast_mac, k_srv_mac, k_srv_ip, BCAST_IP,
                        DHCP_PORT_SERVER, DHCP_PORT_CLIENT, dhcp_pkt, n);
    net_core_rx_frame(&core, frame, n, 40U);
    assert(net_dhcp_state(&dhcp) == NET_DHCP_SELECTING);
    assert(tx.count == 1U);
    tx_dhcp = verify_dhcp_tx_frame(&tx, 0U, 0U, BCAST_IP, &tx_dhcp_len);
    parse_dhcp_options(tx_dhcp, tx_dhcp_len, &opts);
    assert(opts.msg_type == 1U);
}

static void test_mdns_queries_safety_and_announce(void)
{
    static NetCore core;
    static CaptureTx tx;
    static NetMdns mdns;
    uint8_t dns[128];
    uint8_t frame[256];
    size_t dlen;
    size_t n;

    memset(&tx, 0, sizeof(tx));
    net_core_init(&core, k_our_mac, capture_tx_fn, &tx);
    net_mdns_init(&mdns, &core, NULL); /* defaults to "mp3player" */
    net_core_set_link(&core, true);

    /* With IP=0, queries and announce emit nothing. */
    dlen = build_mdns_query(dns, "mp3player.local", 1U, 1U, 0U);
    n = build_udp_frame(frame, k_mdns_mac, k_peer_mac, k_peer_ip, MDNS_MCAST_IP,
                        MDNS_PORT, MDNS_PORT, dns, dlen);
    net_core_rx_frame(&core, frame, n, 10U);
    net_mdns_announce(&mdns, 10U);
    net_mdns_tick(&mdns, 1100U);
    assert(tx.count == 0U);

    net_core_set_ipv4(&core, k_offer_ip, k_mask, k_gw_ip);

    /* Non-matching hostname ignored. */
    dlen = build_mdns_query(dns, "other.local", 1U, 1U, 0U);
    n = build_udp_frame(frame, k_mdns_mac, k_peer_mac, k_peer_ip, MDNS_MCAST_IP,
                        MDNS_PORT, MDNS_PORT, dns, dlen);
    net_core_rx_frame(&core, frame, n, 20U);
    assert(tx.count == 0U);

    /* Non-matching QTYPE (AAAA = 28) ignored. */
    dlen = build_mdns_query(dns, "mp3player.local", 28U, 1U, 0U);
    n = build_udp_frame(frame, k_mdns_mac, k_peer_mac, k_peer_ip, MDNS_MCAST_IP,
                        MDNS_PORT, MDNS_PORT, dns, dlen);
    net_core_rx_frame(&core, frame, n, 30U);
    assert(tx.count == 0U);

    /* DNS response packet (QR=1) ignored. */
    dlen = build_mdns_query(dns, "mp3player.local", 1U, 1U, 0x8000U);
    n = build_udp_frame(frame, k_mdns_mac, k_peer_mac, k_peer_ip, MDNS_MCAST_IP,
                        MDNS_PORT, MDNS_PORT, dns, dlen);
    net_core_rx_frame(&core, frame, n, 40U);
    assert(tx.count == 0U);

    /* Case-insensitive query MP3Player.LOCAL QTYPE=A -> A record, TTL=120. */
    dlen = build_mdns_query(dns, "MP3Player.LOCAL", 1U, 1U, 0U);
    n = build_udp_frame(frame, k_mdns_mac, k_peer_mac, k_peer_ip, MDNS_MCAST_IP,
                        MDNS_PORT, MDNS_PORT, dns, dlen);
    net_core_rx_frame(&core, frame, n, 50U);
    assert(tx.count == 1U);
    verify_mdns_a_response(&tx, 0U, "mp3player.local", k_offer_ip);

    /* Case-insensitive query MP3Player.LOCAL QTYPE=ANY (255) -> A record, TTL=120. */
    capture_tx_reset(&tx);
    dlen = build_mdns_query(dns, "MP3Player.LOCAL", 255U, 1U, 0U);
    n = build_udp_frame(frame, k_mdns_mac, k_peer_mac, k_peer_ip, MDNS_MCAST_IP,
                        MDNS_PORT, MDNS_PORT, dns, dlen);
    net_core_rx_frame(&core, frame, n, 60U);
    assert(tx.count == 1U);
    verify_mdns_a_response(&tx, 0U, "mp3player.local", k_offer_ip);

    /* Malformed compression self-loop: 0xC0 0x0C at offset 12. */
    capture_tx_reset(&tx);
    memset(dns, 0, 20U);
    net_put_be16(dns + 4U, 1U);
    dns[12U] = 0xC0U;
    dns[13U] = 0x0CU;
    net_put_be16(dns + 14U, 1U);
    net_put_be16(dns + 16U, 1U);
    n = build_udp_frame(frame, k_mdns_mac, k_peer_mac, k_peer_ip, MDNS_MCAST_IP,
                        MDNS_PORT, MDNS_PORT, dns, 18U);
    net_core_rx_frame(&core, frame, n, 70U);

    /* Mutual compression loop: 12 -> 14 -> 12. */
    memset(dns, 0, 24U);
    net_put_be16(dns + 4U, 1U);
    dns[12U] = 0xC0U;
    dns[13U] = 0x0EU;
    dns[14U] = 0xC0U;
    dns[15U] = 0x0CU;
    net_put_be16(dns + 16U, 1U);
    net_put_be16(dns + 18U, 1U);
    n = build_udp_frame(frame, k_mdns_mac, k_peer_mac, k_peer_ip, MDNS_MCAST_IP,
                        MDNS_PORT, MDNS_PORT, dns, 20U);
    net_core_rx_frame(&core, frame, n, 71U);

    /* Out-of-bounds label length and reserved label tag (0x80). */
    memset(dns, 0, 20U);
    net_put_be16(dns + 4U, 1U);
    dns[12U] = 60U;
    n = build_udp_frame(frame, k_mdns_mac, k_peer_mac, k_peer_ip, MDNS_MCAST_IP,
                        MDNS_PORT, MDNS_PORT, dns, 16U);
    net_core_rx_frame(&core, frame, n, 72U);

    dns[12U] = 0x80U;
    n = build_udp_frame(frame, k_mdns_mac, k_peer_mac, k_peer_ip, MDNS_MCAST_IP,
                        MDNS_PORT, MDNS_PORT, dns, 16U);
    net_core_rx_frame(&core, frame, n, 73U);
    assert(tx.count == 0U);

    /* Valid compression pointer in 2nd question referencing 1st question's name. */
    memset(dns, 0, 64U);
    net_put_be16(dns + 4U, 2U); /* QDCOUNT = 2 */
    dlen = 12U;
    dlen += encode_dns_name(dns + dlen, "mp3player.local");
    net_put_be16(dns + dlen, 28U); /* Q1: AAAA (ignored) */
    net_put_be16(dns + dlen + 2U, 1U);
    dlen += 4U;
    dns[dlen++] = 0xC0U;
    dns[dlen++] = 12U;             /* Q2: pointer to mp3player.local */
    net_put_be16(dns + dlen, 1U);  /* Q2: A */
    net_put_be16(dns + dlen + 2U, 1U);
    dlen += 4U;
    n = build_udp_frame(frame, k_mdns_mac, k_peer_mac, k_peer_ip, MDNS_MCAST_IP,
                        MDNS_PORT, MDNS_PORT, dns, dlen);
    net_core_rx_frame(&core, frame, n, 74U);
    assert(tx.count == 1U);
    verify_mdns_a_response(&tx, 0U, "mp3player.local", k_offer_ip);

    /* Unsolicited announce sends two packets 1 s apart. */
    capture_tx_reset(&tx);
    net_mdns_announce(&mdns, 1000U);
    assert(tx.count == 1U);
    verify_mdns_a_response(&tx, 0U, "mp3player.local", k_offer_ip);

    net_mdns_tick(&mdns, 1999U);
    assert(tx.count == 1U);

    net_mdns_tick(&mdns, 2000U);
    assert(tx.count == 2U);
    verify_mdns_a_response(&tx, 1U, "mp3player.local", k_offer_ip);

    net_mdns_tick(&mdns, 3500U);
    assert(tx.count == 2U);

    /* Custom hostname. */
    capture_tx_reset(&tx);
    net_mdns_init(&mdns, &core, "BoomBox");
    dlen = build_mdns_query(dns, "mp3player.local", 1U, 1U, 0U);
    n = build_udp_frame(frame, k_mdns_mac, k_peer_mac, k_peer_ip, MDNS_MCAST_IP,
                        MDNS_PORT, MDNS_PORT, dns, dlen);
    net_core_rx_frame(&core, frame, n, 4000U);
    assert(tx.count == 0U);

    dlen = build_mdns_query(dns, "boombox.local", 1U, 1U, 0U);
    n = build_udp_frame(frame, k_mdns_mac, k_peer_mac, k_peer_ip, MDNS_MCAST_IP,
                        MDNS_PORT, MDNS_PORT, dns, dlen);
    net_core_rx_frame(&core, frame, n, 4001U);
    assert(tx.count == 1U);
    verify_mdns_a_response(&tx, 0U, "boombox.local", k_offer_ip);
}

static bool param_list_has(const ParsedDhcpOpts *opts, uint8_t code)
{
    uint8_t i;

    if (!opts->has_param_list) {
        return false;
    }
    for (i = 0U; i < opts->param_list_len; i++) {
        if (opts->param_list[i] == code) {
            return true;
        }
    }
    return false;
}

static size_t build_dhcp_reply_with_opts(uint8_t *out, uint32_t xid,
                                         uint8_t msg_type, uint32_t yiaddr,
                                         uint32_t mask, uint32_t gw,
                                         uint32_t server_id, uint32_t lease_s,
                                         const uint8_t chaddr[6],
                                         const uint8_t *extra_opts,
                                         size_t extra_len)
{
    size_t pos = 240U;

    memset(out, 0, 300U);
    out[0U] = 2U; /* BOOTREPLY */
    out[1U] = 1U; /* Ethernet */
    out[2U] = 6U; /* MAC len */
    net_put_be32(out + 4U, xid);
    net_put_be32(out + 16U, yiaddr);
    memcpy(out + 28U, chaddr, 6U);
    net_put_be32(out + 236U, DHCP_MAGIC_COOKIE);

    out[pos++] = 53U;
    out[pos++] = 1U;
    out[pos++] = msg_type;

    if (server_id != 0U) {
        out[pos++] = 54U;
        out[pos++] = 4U;
        net_put_be32(out + pos, server_id);
        pos += 4U;
    }
    if (mask != 0U) {
        out[pos++] = 1U;
        out[pos++] = 4U;
        net_put_be32(out + pos, mask);
        pos += 4U;
    }
    if (gw != 0U) {
        out[pos++] = 3U;
        out[pos++] = 4U;
        net_put_be32(out + pos, gw);
        pos += 4U;
    }
    if (lease_s != 0U) {
        out[pos++] = 51U;
        out[pos++] = 4U;
        net_put_be32(out + pos, lease_s);
        pos += 4U;
    }
    if (extra_opts != NULL && extra_len > 0U) {
        assert(pos + extra_len < 300U);
        memcpy(out + pos, extra_opts, extra_len);
        pos += extra_len;
    }
    out[pos++] = 255U;
    return 300U;
}

static void test_dhcp_dns_and_ntp_options(void)
{
    static NetCore core;
    static CaptureTx tx;
    static NetDhcp dhcp;
    static IpChangeLog log;
    const uint32_t k_dns1 = TEST_IP(8, 8, 8, 8);
    const uint32_t k_dns2 = TEST_IP(1, 1, 1, 1);
    const uint32_t k_ntp1 = TEST_IP(192, 168, 1, 10);
    const uint32_t k_ntp2 = TEST_IP(192, 168, 1, 11);
    uint8_t extra[32];
    uint8_t dhcp_pkt[300];
    uint8_t frame[512];
    const uint8_t *tx_dhcp;
    size_t tx_dhcp_len = 0U;
    size_t elen;
    size_t n;
    uint32_t xid;
    ParsedDhcpOpts opts;

    memset(&tx, 0, sizeof(tx));
    memset(&log, 0, sizeof(log));
    net_core_init(&core, k_our_mac, capture_tx_fn, &tx);
    net_dhcp_init(&dhcp, &core, 0xA5A55A5AU, on_ip_change, &log);
    assert(net_dhcp_dns_ip(&dhcp) == 0U);
    assert(net_dhcp_ntp_ip(&dhcp) == 0U);
    assert(net_dhcp_dns_ip(NULL) == 0U);
    assert(net_dhcp_ntp_ip(NULL) == 0U);

    net_core_set_link(&core, true);
    net_dhcp_on_link(&dhcp, true, 100U);
    assert(tx.count == 1U);
    tx_dhcp = verify_dhcp_tx_frame(&tx, 0U, 0U, BCAST_IP, &tx_dhcp_len);
    xid = net_be32(tx_dhcp + 4U);
    parse_dhcp_options(tx_dhcp, tx_dhcp_len, &opts);
    assert(opts.msg_type == 1U);
    assert(param_list_has(&opts, 1U));
    assert(param_list_has(&opts, 3U));
    assert(param_list_has(&opts, 6U));
    assert(param_list_has(&opts, 42U));

    /* OFFER -> REQUEST (also requests 1, 3, 6, 42). */
    capture_tx_reset(&tx);
    n = build_dhcp_reply(dhcp_pkt, xid, 2U, k_offer_ip, k_mask, k_gw_ip,
                         k_srv_ip, 3600U, k_our_mac);
    n = build_udp_frame(frame, k_bcast_mac, k_srv_mac, k_srv_ip, BCAST_IP,
                        DHCP_PORT_SERVER, DHCP_PORT_CLIENT, dhcp_pkt, n);
    net_core_rx_frame(&core, frame, n, 120U);
    assert(net_dhcp_state(&dhcp) == NET_DHCP_REQUESTING);
    assert(tx.count == 1U);
    tx_dhcp = verify_dhcp_tx_frame(&tx, 0U, 0U, BCAST_IP, &tx_dhcp_len);
    parse_dhcp_options(tx_dhcp, tx_dhcp_len, &opts);
    assert(opts.msg_type == 3U);
    assert(param_list_has(&opts, 1U));
    assert(param_list_has(&opts, 3U));
    assert(param_list_has(&opts, 6U));
    assert(param_list_has(&opts, 42U));

    /* ACK with Option 6 (8 bytes: two DNS IPs) and Option 42 (4 bytes: NTP IP). */
    elen = 0U;
    extra[elen++] = 6U;
    extra[elen++] = 8U;
    net_put_be32(extra + elen, k_dns1);
    elen += 4U;
    net_put_be32(extra + elen, k_dns2);
    elen += 4U;
    extra[elen++] = 42U;
    extra[elen++] = 4U;
    net_put_be32(extra + elen, k_ntp1);
    elen += 4U;
    n = build_dhcp_reply_with_opts(dhcp_pkt, xid, 5U, k_offer_ip, k_mask,
                                   k_gw_ip, k_srv_ip, 3600U, k_our_mac,
                                   extra, elen);
    n = build_udp_frame(frame, k_bcast_mac, k_srv_mac, k_srv_ip, BCAST_IP,
                        DHCP_PORT_SERVER, DHCP_PORT_CLIENT, dhcp_pkt, n);
    net_core_rx_frame(&core, frame, n, 150U);
    assert(net_dhcp_state(&dhcp) == NET_DHCP_BOUND);
    assert(net_dhcp_dns_ip(&dhcp) == k_dns1);
    assert(net_dhcp_ntp_ip(&dhcp) == k_ntp1);

    /* Link-down clears both DNS and NTP IPs to 0. */
    net_dhcp_on_link(&dhcp, false, 200U);
    net_core_set_link(&core, false);
    assert(net_dhcp_dns_ip(&dhcp) == 0U);
    assert(net_dhcp_ntp_ip(&dhcp) == 0U);

    /* Rebind with malformed Option 6 (len=3) and Option 42 (len=6): both ignored. */
    capture_tx_reset(&tx);
    net_core_set_link(&core, true);
    net_dhcp_on_link(&dhcp, true, 300U);
    tx_dhcp = verify_dhcp_tx_frame(&tx, 0U, 0U, BCAST_IP, &tx_dhcp_len);
    xid = net_be32(tx_dhcp + 4U);
    n = build_dhcp_reply(dhcp_pkt, xid, 2U, k_offer_ip, k_mask, k_gw_ip,
                         k_srv_ip, 3600U, k_our_mac);
    n = build_udp_frame(frame, k_bcast_mac, k_srv_mac, k_srv_ip, BCAST_IP,
                        DHCP_PORT_SERVER, DHCP_PORT_CLIENT, dhcp_pkt, n);
    net_core_rx_frame(&core, frame, n, 320U);

    elen = 0U;
    extra[elen++] = 6U;
    extra[elen++] = 3U;
    extra[elen++] = 8U;
    extra[elen++] = 8U;
    extra[elen++] = 8U;
    extra[elen++] = 42U;
    extra[elen++] = 6U;
    extra[elen++] = 192U;
    extra[elen++] = 168U;
    extra[elen++] = 1U;
    extra[elen++] = 10U;
    extra[elen++] = 0U;
    extra[elen++] = 0U;
    n = build_dhcp_reply_with_opts(dhcp_pkt, xid, 5U, k_offer_ip, k_mask,
                                   k_gw_ip, k_srv_ip, 3600U, k_our_mac,
                                   extra, elen);
    n = build_udp_frame(frame, k_bcast_mac, k_srv_mac, k_srv_ip, BCAST_IP,
                        DHCP_PORT_SERVER, DHCP_PORT_CLIENT, dhcp_pkt, n);
    net_core_rx_frame(&core, frame, n, 350U);
    assert(net_dhcp_state(&dhcp) == NET_DHCP_BOUND);
    assert(net_dhcp_dns_ip(&dhcp) == 0U);
    assert(net_dhcp_ntp_ip(&dhcp) == 0U);

    /* Option 6 len=5 (not multiple of 4) ignored; Option 42 len=8 takes first IP. */
    net_dhcp_on_link(&dhcp, false, 400U);
    capture_tx_reset(&tx);
    net_dhcp_on_link(&dhcp, true, 500U);
    tx_dhcp = verify_dhcp_tx_frame(&tx, 0U, 0U, BCAST_IP, &tx_dhcp_len);
    xid = net_be32(tx_dhcp + 4U);
    n = build_dhcp_reply(dhcp_pkt, xid, 2U, k_offer_ip, k_mask, k_gw_ip,
                         k_srv_ip, 3600U, k_our_mac);
    n = build_udp_frame(frame, k_bcast_mac, k_srv_mac, k_srv_ip, BCAST_IP,
                        DHCP_PORT_SERVER, DHCP_PORT_CLIENT, dhcp_pkt, n);
    net_core_rx_frame(&core, frame, n, 520U);

    elen = 0U;
    extra[elen++] = 6U;
    extra[elen++] = 5U;
    net_put_be32(extra + elen, k_dns1);
    elen += 4U;
    extra[elen++] = 99U;
    extra[elen++] = 42U;
    extra[elen++] = 8U;
    net_put_be32(extra + elen, k_ntp1);
    elen += 4U;
    net_put_be32(extra + elen, k_ntp2);
    elen += 4U;
    n = build_dhcp_reply_with_opts(dhcp_pkt, xid, 5U, k_offer_ip, k_mask,
                                   k_gw_ip, k_srv_ip, 3600U, k_our_mac,
                                   extra, elen);
    n = build_udp_frame(frame, k_bcast_mac, k_srv_mac, k_srv_ip, BCAST_IP,
                        DHCP_PORT_SERVER, DHCP_PORT_CLIENT, dhcp_pkt, n);
    net_core_rx_frame(&core, frame, n, 550U);
    assert(net_dhcp_state(&dhcp) == NET_DHCP_BOUND);
    assert(net_dhcp_dns_ip(&dhcp) == 0U);
    assert(net_dhcp_ntp_ip(&dhcp) == k_ntp1);
}

int main(void)
{
    test_dhcp_discover_offer_request_ack_renew_and_link_down();
    test_dhcp_linklocal_fallback_and_late_upgrade();
    test_dhcp_malformed_and_nak_restart();
    test_dhcp_dns_and_ntp_options();
    test_mdns_queries_safety_and_announce();
    puts("PASS: net_dhcp and net_mdns verified");
    return 0;
}
