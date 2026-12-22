#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "net_core.h"
#include "net_sntp.h"

#define TEST_MAX_TX_FRAMES 16U
#define TEST_IP(a, b, c, d) \
    (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | \
     ((uint32_t)(c) << 8) | (uint32_t)(d))

#define NTP_EPOCH_DELTA     2208988800U
#define MIN_VALID_UNIX      1704067200U /* 2024-01-01T00:00:00Z */
#define SNTP_TIMEOUT_MS     2500U
#define SNTP_BACKOFF_MS     (15U * 60U * 1000U)
#define SNTP_RESYNC_MS      (6U * 60U * 60U * 1000U)

typedef struct {
    size_t count;
    size_t lens[TEST_MAX_TX_FRAMES];
    uint8_t frames[TEST_MAX_TX_FRAMES][NET_FRAME_MAX];
} CaptureTx;

typedef struct {
    uint32_t calls;
    uint32_t utc_epoch;
    uint32_t server_ip;
} SyncLog;

static const uint8_t k_our_mac[6] = { 0x02U, 0x11U, 0x22U, 0x33U, 0x44U, 0x55U };
static const uint8_t k_gw_mac[6]  = { 0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU, 0x01U };
static const uint8_t k_ll_mac[6]  = { 0x10U, 0x20U, 0x30U, 0x40U, 0x50U, 0x60U };

static const uint32_t k_our_ip        = TEST_IP(192, 168, 1, 50);
static const uint32_t k_mask          = TEST_IP(255, 255, 255, 0);
static const uint32_t k_gw_ip         = TEST_IP(192, 168, 1, 1);
static const uint32_t k_custom_ntp_ip = TEST_IP(192, 168, 1, 20);
static const uint32_t k_dhcp_ntp_ip   = TEST_IP(192, 168, 1, 30);
static const uint32_t k_dhcp_dns_ip   = TEST_IP(192, 168, 1, 2);
static const uint32_t k_resolved_ip   = TEST_IP(120, 25, 115, 20);
static const uint32_t k_aliyun_ip     = TEST_IP(203, 107, 6, 88);
static const uint32_t k_cloudflare_ip = TEST_IP(162, 159, 200, 1);
static const uint32_t k_ll_ip         = TEST_IP(169, 254, 10, 20);
static const uint32_t k_ll_ntp_ip     = TEST_IP(169, 254, 10, 99);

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

static void on_sync_cb(void *ctx, uint32_t utc_epoch, uint32_t server_ip)
{
    SyncLog *log = (SyncLog *)ctx;
    log->calls++;
    log->utc_epoch = utc_epoch;
    log->server_ip = server_ip;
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
    net_put_be16(out + 18U, 0x3333U);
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

static void prime_arp(NetCore *core, uint32_t ip, const uint8_t mac[6],
                      uint32_t now_ms)
{
    uint8_t frame[64];
    size_t n = build_arp_reply(frame, k_our_mac, mac, ip, core->ip);
    net_core_rx_frame(core, frame, n, now_ms);
}

static const uint8_t *verify_udp_tx(const CaptureTx *tx, size_t idx,
                                    uint32_t expected_dst_ip,
                                    uint16_t expected_src_port,
                                    uint16_t expected_dst_port,
                                    size_t *payload_len_out)
{
    const uint8_t *f = tx->frames[idx];
    size_t udp_len;

    assert(tx->lens[idx] >= 42U);
    assert(net_be16(f + 12U) == NET_ETH_TYPE_IPV4);
    assert(net_ipv4_checksum(f + 14U, 20U) == 0U);
    assert(f[23U] == NET_IP_PROTO_UDP);
    assert(net_be32(f + 30U) == expected_dst_ip);
    assert(net_be16(f + 34U) == expected_src_port);
    assert(net_be16(f + 36U) == expected_dst_port);
    udp_len = net_be16(f + 38U);
    assert(udp_len >= 8U);
    assert(net_transport_checksum(net_be32(f + 26U), expected_dst_ip,
                                  NET_IP_PROTO_UDP, f + 34U, udp_len) == 0U);
    *payload_len_out = udp_len - 8U;
    return f + 42U;
}

static void verify_sntp_tx(const CaptureTx *tx, size_t idx,
                           uint32_t expected_dst_ip, uint8_t nonce_out[8])
{
    size_t plen = 0U;
    const uint8_t *p = verify_udp_tx(tx, idx, expected_dst_ip,
                                     NET_SNTP_CLIENT_PORT,
                                     NET_SNTP_SERVER_PORT, &plen);
    assert(plen == 48U);
    assert((p[0U] & 0x3FU) == ((4U << 3) | 3U)); /* VN=4, Mode=3 (client) */
    memcpy(nonce_out, p + 40U, 8U);
}

static uint16_t verify_dns_tx(const CaptureTx *tx, size_t idx,
                              uint32_t expected_dns_ip,
                              const char *expected_name)
{
    size_t plen = 0U;
    const uint8_t *p = verify_udp_tx(tx, idx, expected_dns_ip,
                                     NET_DNS_CLIENT_PORT,
                                     NET_DNS_SERVER_PORT, &plen);
    uint8_t wire[64];
    size_t wlen = encode_dns_name(wire, expected_name);

    assert(plen == 12U + wlen + 4U);
    assert(net_be16(p + 2U) == 0x0100U); /* RD=1 */
    assert(net_be16(p + 4U) == 1U);      /* QDCOUNT=1 */
    assert(memcmp(p + 12U, wire, wlen) == 0);
    assert(net_be16(p + 12U + wlen) == 1U);      /* QTYPE=A */
    assert(net_be16(p + 12U + wlen + 2U) == 1U); /* QCLASS=IN */
    return net_be16(p + 0U);
}

static size_t build_sntp_reply(uint8_t out[48], uint8_t byte0, uint8_t stratum,
                               const uint8_t orig_nonce[8],
                               uint32_t tx_sec, uint32_t tx_frac)
{
    memset(out, 0, 48U);
    out[0U] = byte0;
    out[1U] = stratum;
    memcpy(out + 24U, orig_nonce, 8U);
    net_put_be32(out + 40U, tx_sec);
    net_put_be32(out + 44U, tx_frac);
    return 48U;
}

static size_t build_dns_a_reply(uint8_t *out, uint16_t id, uint16_t flags,
                                const char *name, uint32_t ip,
                                bool use_cname_first)
{
    size_t pos = 12U;
    memset(out, 0, 12U);
    net_put_be16(out + 0U, id);
    net_put_be16(out + 2U, flags);
    net_put_be16(out + 4U, 1U);
    net_put_be16(out + 6U, use_cname_first ? 2U : 1U);

    pos += encode_dns_name(out + pos, name);
    net_put_be16(out + pos, 1U);
    net_put_be16(out + pos + 2U, 1U);
    pos += 4U;

    if (use_cname_first) {
        size_t cname_len;
        uint8_t cname[64];
        size_t cname_target_off;

        cname_len = encode_dns_name(cname, "edge.example.com");
        out[pos++] = 0xC0U;
        out[pos++] = 0x0CU; /* pointer to question name */
        net_put_be16(out + pos + 0U, 5U); /* CNAME */
        net_put_be16(out + pos + 2U, 1U); /* IN */
        net_put_be32(out + pos + 4U, 60U);
        net_put_be16(out + pos + 8U, (uint16_t)cname_len);
        pos += 10U;
        cname_target_off = pos;
        memcpy(out + pos, cname, cname_len);
        pos += cname_len;

        /* A record pointing to CNAME target offset. */
        out[pos++] = (uint8_t)(0xC0U | ((cname_target_off >> 8) & 0x3FU));
        out[pos++] = (uint8_t)(cname_target_off & 0xFFU);
    } else {
        /* A record using compressed name pointer 0xC0 0x0C. */
        out[pos++] = 0xC0U;
        out[pos++] = 0x0CU;
    }

    net_put_be16(out + pos + 0U, 1U);  /* A */
    net_put_be16(out + pos + 2U, 1U);  /* IN */
    net_put_be32(out + pos + 4U, 60U); /* TTL */
    net_put_be16(out + pos + 8U, 4U);  /* RDLENGTH */
    net_put_be32(out + pos + 10U, ip);
    pos += 14U;
    return pos;
}

static void init_bound_stack(NetCore *core, CaptureTx *tx, NetSntp *sntp,
                             SyncLog *log)
{
    memset(tx, 0, sizeof(*tx));
    memset(log, 0, sizeof(*log));
    net_core_init(core, k_our_mac, capture_tx_fn, tx);
    net_core_set_link(core, true);
    net_core_set_ipv4(core, k_our_ip, k_mask, k_gw_ip);
    prime_arp(core, k_gw_ip, k_gw_mac, 0U);
    prime_arp(core, k_custom_ntp_ip, k_gw_mac, 0U);
    prime_arp(core, k_dhcp_ntp_ip, k_gw_mac, 0U);
    prime_arp(core, k_dhcp_dns_ip, k_gw_mac, 0U);
    net_sntp_init(sntp, core, 0x13572468U, on_sync_cb, log);
    assert(net_sntp_state(sntp) == NET_SNTP_IDLE);
    assert(strcmp(net_sntp_state_name(NET_SNTP_IDLE), "IDLE") == 0);
}

static void test_sntp_full_6_tier_cascade_and_backoff(void)
{
    static NetCore core;
    static CaptureTx tx;
    static NetSntp sntp;
    static SyncLog log;
    uint8_t nonce[8];
    uint32_t t = 1000U;

    init_bound_stack(&core, &tx, &sntp, &log);
    net_sntp_set_servers(&sntp, k_custom_ntp_ip, k_dhcp_ntp_ip, k_dhcp_dns_ip);

    /* Step 0: custom static NTP IP (initial + 1 retry). */
    net_sntp_on_network(&sntp, true, true, t);
    assert(net_sntp_state(&sntp) == NET_SNTP_QUERYING);
    assert(strcmp(net_sntp_state_name(NET_SNTP_QUERYING), "QUERYING") == 0);
    assert(tx.count == 1U);
    verify_sntp_tx(&tx, 0U, k_custom_ntp_ip, nonce);

    capture_tx_reset(&tx);
    net_sntp_tick(&sntp, t + SNTP_TIMEOUT_MS - 1U);
    assert(tx.count == 0U);

    t += SNTP_TIMEOUT_MS;
    net_sntp_tick(&sntp, t);
    assert(tx.count == 1U);
    verify_sntp_tx(&tx, 0U, k_custom_ntp_ip, nonce);

    /* Step 1: DHCP Option 42 NTP IP (initial + 1 retry). */
    capture_tx_reset(&tx);
    t += SNTP_TIMEOUT_MS;
    net_sntp_tick(&sntp, t);
    assert(net_sntp_state(&sntp) == NET_SNTP_QUERYING);
    assert(tx.count == 1U);
    verify_sntp_tx(&tx, 0U, k_dhcp_ntp_ip, nonce);

    capture_tx_reset(&tx);
    t += SNTP_TIMEOUT_MS;
    net_sntp_tick(&sntp, t);
    assert(tx.count == 1U);
    verify_sntp_tx(&tx, 0U, k_dhcp_ntp_ip, nonce);

    /* Step 2: DNS lookup "ntp.aliyun.com" via dhcp_dns_ip. */
    capture_tx_reset(&tx);
    t += SNTP_TIMEOUT_MS;
    net_sntp_tick(&sntp, t);
    assert(net_sntp_state(&sntp) == NET_SNTP_DNS_QUERY);
    assert(strcmp(net_sntp_state_name(NET_SNTP_DNS_QUERY), "DNS_QUERY") == 0);
    assert(tx.count == 1U);
    (void)verify_dns_tx(&tx, 0U, k_dhcp_dns_ip, "ntp.aliyun.com");

    capture_tx_reset(&tx);
    t += SNTP_TIMEOUT_MS;
    net_sntp_tick(&sntp, t);
    assert(tx.count == 1U);
    (void)verify_dns_tx(&tx, 0U, k_dhcp_dns_ip, "ntp.aliyun.com");

    /* Step 3: DNS lookup "pool.ntp.org" via dhcp_dns_ip. */
    capture_tx_reset(&tx);
    t += SNTP_TIMEOUT_MS;
    net_sntp_tick(&sntp, t);
    assert(net_sntp_state(&sntp) == NET_SNTP_DNS_QUERY);
    assert(tx.count == 1U);
    (void)verify_dns_tx(&tx, 0U, k_dhcp_dns_ip, "pool.ntp.org");

    capture_tx_reset(&tx);
    t += SNTP_TIMEOUT_MS;
    net_sntp_tick(&sntp, t);
    assert(tx.count == 1U);
    (void)verify_dns_tx(&tx, 0U, k_dhcp_dns_ip, "pool.ntp.org");

    /* Step 4: direct 203.107.6.88. */
    capture_tx_reset(&tx);
    t += SNTP_TIMEOUT_MS;
    net_sntp_tick(&sntp, t);
    assert(net_sntp_state(&sntp) == NET_SNTP_QUERYING);
    assert(tx.count == 1U);
    verify_sntp_tx(&tx, 0U, k_aliyun_ip, nonce);

    capture_tx_reset(&tx);
    t += SNTP_TIMEOUT_MS;
    net_sntp_tick(&sntp, t);
    assert(tx.count == 1U);
    verify_sntp_tx(&tx, 0U, k_aliyun_ip, nonce);

    /* Step 5: direct 162.159.200.1. */
    capture_tx_reset(&tx);
    t += SNTP_TIMEOUT_MS;
    net_sntp_tick(&sntp, t);
    assert(net_sntp_state(&sntp) == NET_SNTP_QUERYING);
    assert(tx.count == 1U);
    verify_sntp_tx(&tx, 0U, k_cloudflare_ip, nonce);

    capture_tx_reset(&tx);
    t += SNTP_TIMEOUT_MS;
    net_sntp_tick(&sntp, t);
    assert(tx.count == 1U);
    verify_sntp_tx(&tx, 0U, k_cloudflare_ip, nonce);

    /* Exhausted -> BACKOFF for 15 minutes. */
    capture_tx_reset(&tx);
    t += SNTP_TIMEOUT_MS;
    net_sntp_tick(&sntp, t);
    assert(net_sntp_state(&sntp) == NET_SNTP_BACKOFF);
    assert(strcmp(net_sntp_state_name(NET_SNTP_BACKOFF), "BACKOFF") == 0);
    assert(tx.count == 0U);
    assert(log.calls == 0U);

    /* Repeating on_network(true, true) during backoff must not bypass backoff. */
    net_sntp_on_network(&sntp, true, true, t + 1000U);
    assert(net_sntp_state(&sntp) == NET_SNTP_BACKOFF);
    assert(tx.count == 0U);

    net_sntp_tick(&sntp, t + SNTP_BACKOFF_MS - 1U);
    assert(net_sntp_state(&sntp) == NET_SNTP_BACKOFF);
    assert(tx.count == 0U);

    prime_arp(&core, k_gw_ip, k_gw_mac, t + SNTP_BACKOFF_MS);
    prime_arp(&core, k_custom_ntp_ip, k_gw_mac, t + SNTP_BACKOFF_MS);
    net_sntp_tick(&sntp, t + SNTP_BACKOFF_MS);
    assert(net_sntp_state(&sntp) == NET_SNTP_QUERYING);
    assert(tx.count == 1U);
    verify_sntp_tx(&tx, 0U, k_custom_ntp_ip, nonce);

    /* Unconfigured optional tiers are skipped directly to 203.107.6.88. */
    init_bound_stack(&core, &tx, &sntp, &log);
    net_sntp_set_servers(&sntp, 0U, 0U, 0U);
    net_sntp_on_network(&sntp, true, true, 50U);
    assert(net_sntp_state(&sntp) == NET_SNTP_QUERYING);
    assert(tx.count == 1U);
    verify_sntp_tx(&tx, 0U, k_aliyun_ip, nonce);
}

static void test_sntp_valid_reply_rounding_and_6h_resync(void)
{
    static NetCore core;
    static CaptureTx tx;
    static NetSntp sntp;
    static SyncLog log;
    uint8_t nonce[8];
    uint8_t reply[48];
    uint8_t frame[160];
    const uint32_t k_unix_a = MIN_VALID_UNIX + 1000U;
    size_t n;
    uint32_t t;

    init_bound_stack(&core, &tx, &sntp, &log);
    net_sntp_set_servers(&sntp, k_custom_ntp_ip, 0U, 0U);

    /* Use timestamp near UINT32_MAX to verify wrap-safe 6h resync timer. */
    t = 0xFFFF0000U;
    prime_arp(&core, k_custom_ntp_ip, k_gw_mac, t);
    net_sntp_on_network(&sntp, true, true, t);
    assert(tx.count == 1U);
    verify_sntp_tx(&tx, 0U, k_custom_ntp_ip, nonce);

    /* tx_frac = 0x7FFFFFFF -> no rounding up. */
    n = build_sntp_reply(reply, 0x24U, 2U, nonce,
                         NTP_EPOCH_DELTA + k_unix_a, 0x7FFFFFFFU);
    n = build_udp_frame(frame, k_our_mac, k_gw_mac, k_custom_ntp_ip, k_our_ip,
                        NET_SNTP_SERVER_PORT, NET_SNTP_CLIENT_PORT, reply, n);
    net_core_rx_frame(&core, frame, n, t + 20U);

    assert(net_sntp_state(&sntp) == NET_SNTP_SYNCED);
    assert(strcmp(net_sntp_state_name(NET_SNTP_SYNCED), "SYNCED") == 0);
    assert(net_sntp_last_server_ip(&sntp) == k_custom_ntp_ip);
    assert(log.calls == 1U);
    assert(log.utc_epoch == k_unix_a);
    assert(log.server_ip == k_custom_ntp_ip);

    /* Automatic resync at +6 hours across 32-bit wrap. */
    capture_tx_reset(&tx);
    net_sntp_tick(&sntp, (t + 20U) + SNTP_RESYNC_MS - 1U);
    assert(net_sntp_state(&sntp) == NET_SNTP_SYNCED);
    assert(tx.count == 0U);

    prime_arp(&core, k_custom_ntp_ip, k_gw_mac, (t + 20U) + SNTP_RESYNC_MS);
    net_sntp_tick(&sntp, (t + 20U) + SNTP_RESYNC_MS);
    assert(net_sntp_state(&sntp) == NET_SNTP_QUERYING);
    assert(tx.count == 1U);
    verify_sntp_tx(&tx, 0U, k_custom_ntp_ip, nonce);

    /* tx_frac = 0x80000000 -> rounds up by 1 second. */
    n = build_sntp_reply(reply, 0x24U, 2U, nonce,
                         NTP_EPOCH_DELTA + k_unix_a, 0x80000000U);
    n = build_udp_frame(frame, k_our_mac, k_gw_mac, k_custom_ntp_ip, k_our_ip,
                        NET_SNTP_SERVER_PORT, NET_SNTP_CLIENT_PORT, reply, n);
    net_core_rx_frame(&core, frame, n, (t + 20U) + SNTP_RESYNC_MS + 10U);
    assert(net_sntp_state(&sntp) == NET_SNTP_SYNCED);
    assert(log.calls == 2U);
    assert(log.utc_epoch == k_unix_a + 1U);

    /* Max NTPv4 era-0 second with round-up must not overflow uint32_t. */
    capture_tx_reset(&tx);
    prime_arp(&core, k_custom_ntp_ip, k_gw_mac, 5001U);
    net_sntp_request_sync(&sntp, 5001U);
    verify_sntp_tx(&tx, 0U, k_custom_ntp_ip, nonce);
    n = build_sntp_reply(reply, 0x24U, 2U, nonce, 0xFFFFFFFFU, 0x80000000U);
    n = build_udp_frame(frame, k_our_mac, k_gw_mac, k_custom_ntp_ip, k_our_ip,
                        NET_SNTP_SERVER_PORT, NET_SNTP_CLIENT_PORT, reply, n);
    net_core_rx_frame(&core, frame, n, 5010U);
    assert(net_sntp_state(&sntp) == NET_SNTP_SYNCED);
    assert(log.calls == 3U);
    assert(log.utc_epoch == (0xFFFFFFFFU - NTP_EPOCH_DELTA) + 1U);
}

static void test_sntp_invalid_replies_ignored(void)
{
    static NetCore core;
    static CaptureTx tx;
    static NetSntp sntp;
    static SyncLog log;
    uint8_t nonce[8];
    uint8_t bad_nonce[8];
    uint8_t reply[48];
    uint8_t frame[160];
    size_t n;

    init_bound_stack(&core, &tx, &sntp, &log);
    net_sntp_set_servers(&sntp, k_custom_ntp_ip, 0U, 0U);
    net_sntp_on_network(&sntp, true, true, 100U);
    verify_sntp_tx(&tx, 0U, k_custom_ntp_ip, nonce);

    memcpy(bad_nonce, nonce, 8U);
    bad_nonce[7U] ^= 0x01U;

    /* 1. Wrong originate_ts nonce. */
    n = build_sntp_reply(reply, 0x24U, 2U, bad_nonce,
                         NTP_EPOCH_DELTA + MIN_VALID_UNIX + 10U, 0U);
    n = build_udp_frame(frame, k_our_mac, k_gw_mac, k_custom_ntp_ip, k_our_ip,
                        NET_SNTP_SERVER_PORT, NET_SNTP_CLIENT_PORT, reply, n);
    net_core_rx_frame(&core, frame, n, 110U);

    /* 2. stratum == 0 (Kiss-o'-Death). */
    n = build_sntp_reply(reply, 0x24U, 0U, nonce,
                         NTP_EPOCH_DELTA + MIN_VALID_UNIX + 10U, 0U);
    n = build_udp_frame(frame, k_our_mac, k_gw_mac, k_custom_ntp_ip, k_our_ip,
                        NET_SNTP_SERVER_PORT, NET_SNTP_CLIENT_PORT, reply, n);
    net_core_rx_frame(&core, frame, n, 111U);

    /* 3. mode != 4 (mode=3 client, mode=5 broadcast). */
    n = build_sntp_reply(reply, 0x23U, 2U, nonce,
                         NTP_EPOCH_DELTA + MIN_VALID_UNIX + 10U, 0U);
    n = build_udp_frame(frame, k_our_mac, k_gw_mac, k_custom_ntp_ip, k_our_ip,
                        NET_SNTP_SERVER_PORT, NET_SNTP_CLIENT_PORT, reply, n);
    net_core_rx_frame(&core, frame, n, 112U);

    n = build_sntp_reply(reply, 0x25U, 2U, nonce,
                         NTP_EPOCH_DELTA + MIN_VALID_UNIX + 10U, 0U);
    n = build_udp_frame(frame, k_our_mac, k_gw_mac, k_custom_ntp_ip, k_our_ip,
                        NET_SNTP_SERVER_PORT, NET_SNTP_CLIENT_PORT, reply, n);
    net_core_rx_frame(&core, frame, n, 113U);

    /* 4. LI == 3 (unsynchronized). */
    n = build_sntp_reply(reply, 0xE4U, 2U, nonce,
                         NTP_EPOCH_DELTA + MIN_VALID_UNIX + 10U, 0U);
    n = build_udp_frame(frame, k_our_mac, k_gw_mac, k_custom_ntp_ip, k_our_ip,
                        NET_SNTP_SERVER_PORT, NET_SNTP_CLIENT_PORT, reply, n);
    net_core_rx_frame(&core, frame, n, 114U);

    /* 5. len < 48 (47 bytes). */
    n = build_sntp_reply(reply, 0x24U, 2U, nonce,
                         NTP_EPOCH_DELTA + MIN_VALID_UNIX + 10U, 0U);
    n = build_udp_frame(frame, k_our_mac, k_gw_mac, k_custom_ntp_ip, k_our_ip,
                        NET_SNTP_SERVER_PORT, NET_SNTP_CLIENT_PORT, reply, 47U);
    net_core_rx_frame(&core, frame, n, 115U);

    /* 6. Timestamp before 2024-01-01 (and tx_sec < NTP_EPOCH_DELTA, and 0). */
    n = build_sntp_reply(reply, 0x24U, 2U, nonce,
                         NTP_EPOCH_DELTA + MIN_VALID_UNIX - 1U, 0U);
    n = build_udp_frame(frame, k_our_mac, k_gw_mac, k_custom_ntp_ip, k_our_ip,
                        NET_SNTP_SERVER_PORT, NET_SNTP_CLIENT_PORT, reply, n);
    net_core_rx_frame(&core, frame, n, 116U);

    n = build_sntp_reply(reply, 0x24U, 2U, nonce, NTP_EPOCH_DELTA - 1U, 0U);
    n = build_udp_frame(frame, k_our_mac, k_gw_mac, k_custom_ntp_ip, k_our_ip,
                        NET_SNTP_SERVER_PORT, NET_SNTP_CLIENT_PORT, reply, n);
    net_core_rx_frame(&core, frame, n, 117U);

    n = build_sntp_reply(reply, 0x24U, 2U, nonce, 0U, 0U);
    n = build_udp_frame(frame, k_our_mac, k_gw_mac, k_custom_ntp_ip, k_our_ip,
                        NET_SNTP_SERVER_PORT, NET_SNTP_CLIENT_PORT, reply, n);
    net_core_rx_frame(&core, frame, n, 118U);

    /* 7. Wrong src_ip and wrong src_port. */
    n = build_sntp_reply(reply, 0x24U, 2U, nonce,
                         NTP_EPOCH_DELTA + MIN_VALID_UNIX + 10U, 0U);
    n = build_udp_frame(frame, k_our_mac, k_gw_mac, k_dhcp_ntp_ip, k_our_ip,
                        NET_SNTP_SERVER_PORT, NET_SNTP_CLIENT_PORT, reply, n);
    net_core_rx_frame(&core, frame, n, 119U);

    n = build_sntp_reply(reply, 0x24U, 2U, nonce,
                         NTP_EPOCH_DELTA + MIN_VALID_UNIX + 10U, 0U);
    n = build_udp_frame(frame, k_our_mac, k_gw_mac, k_custom_ntp_ip, k_our_ip,
                        9123U, NET_SNTP_CLIENT_PORT, reply, n);
    net_core_rx_frame(&core, frame, n, 120U);

    assert(net_sntp_state(&sntp) == NET_SNTP_QUERYING);
    assert(log.calls == 0U);
}

static void test_sntp_dns_compressed_a_record_and_sntp_query(void)
{
    static NetCore core;
    static CaptureTx tx;
    static NetSntp sntp;
    static SyncLog log;
    uint8_t dns[160];
    uint8_t sntp_reply[48];
    uint8_t frame[256];
    uint8_t nonce[8];
    uint16_t dns_id;
    size_t n;

    /* Direct compressed A-record reply (0xC0 0x0C). */
    init_bound_stack(&core, &tx, &sntp, &log);
    net_sntp_set_servers(&sntp, 0U, 0U, k_dhcp_dns_ip);
    net_sntp_on_network(&sntp, true, true, 100U);
    assert(net_sntp_state(&sntp) == NET_SNTP_DNS_QUERY);
    assert(tx.count == 1U);
    dns_id = verify_dns_tx(&tx, 0U, k_dhcp_dns_ip, "ntp.aliyun.com");

    capture_tx_reset(&tx);
    n = build_dns_a_reply(dns, dns_id, 0x8180U, "ntp.aliyun.com",
                          k_resolved_ip, false);
    n = build_udp_frame(frame, k_our_mac, k_gw_mac, k_dhcp_dns_ip, k_our_ip,
                        NET_DNS_SERVER_PORT, NET_DNS_CLIENT_PORT, dns, n);
    net_core_rx_frame(&core, frame, n, 120U);

    assert(net_sntp_state(&sntp) == NET_SNTP_QUERYING);
    assert(tx.count == 1U);
    verify_sntp_tx(&tx, 0U, k_resolved_ip, nonce);

    n = build_sntp_reply(sntp_reply, 0x24U, 2U, nonce,
                         NTP_EPOCH_DELTA + MIN_VALID_UNIX + 500U, 0U);
    n = build_udp_frame(frame, k_our_mac, k_gw_mac, k_resolved_ip, k_our_ip,
                        NET_SNTP_SERVER_PORT, NET_SNTP_CLIENT_PORT,
                        sntp_reply, n);
    net_core_rx_frame(&core, frame, n, 140U);
    assert(net_sntp_state(&sntp) == NET_SNTP_SYNCED);
    assert(net_sntp_last_server_ip(&sntp) == k_resolved_ip);
    assert(log.calls == 1U);
    assert(log.utc_epoch == MIN_VALID_UNIX + 500U);

    /* CNAME followed by A record. */
    init_bound_stack(&core, &tx, &sntp, &log);
    net_sntp_set_servers(&sntp, 0U, 0U, k_dhcp_dns_ip);
    net_sntp_on_network(&sntp, true, true, 200U);
    dns_id = verify_dns_tx(&tx, 0U, k_dhcp_dns_ip, "ntp.aliyun.com");

    capture_tx_reset(&tx);
    n = build_dns_a_reply(dns, dns_id, 0x8180U, "ntp.aliyun.com",
                          k_resolved_ip, true);
    n = build_udp_frame(frame, k_our_mac, k_gw_mac, k_dhcp_dns_ip, k_our_ip,
                        NET_DNS_SERVER_PORT, NET_DNS_CLIENT_PORT, dns, n);
    net_core_rx_frame(&core, frame, n, 220U);

    assert(net_sntp_state(&sntp) == NET_SNTP_QUERYING);
    assert(tx.count == 1U);
    verify_sntp_tx(&tx, 0U, k_resolved_ip, nonce);
}

static void test_sntp_dns_malformed_and_cyclic_pointers(void)
{
    static NetCore core;
    static CaptureTx tx;
    static NetSntp sntp;
    static SyncLog log;
    uint8_t dns[128];
    uint8_t frame[256];
    uint16_t dns_id;
    size_t pos;
    size_t n;
    size_t i;

    init_bound_stack(&core, &tx, &sntp, &log);
    net_sntp_set_servers(&sntp, 0U, 0U, k_dhcp_dns_ip);
    net_sntp_on_network(&sntp, true, true, 100U);
    assert(net_sntp_state(&sntp) == NET_SNTP_DNS_QUERY);
    dns_id = verify_dns_tx(&tx, 0U, k_dhcp_dns_ip, "ntp.aliyun.com");
    capture_tx_reset(&tx);

    /* 1. Cyclic self-pointing compression pointer 0xC0 0x0C at offset 12. */
    memset(dns, 0, sizeof(dns));
    net_put_be16(dns + 0U, dns_id);
    net_put_be16(dns + 2U, 0x8180U);
    net_put_be16(dns + 4U, 1U);
    net_put_be16(dns + 6U, 1U);
    dns[12U] = 0xC0U;
    dns[13U] = 0x0CU;
    n = build_udp_frame(frame, k_our_mac, k_gw_mac, k_dhcp_dns_ip, k_our_ip,
                        NET_DNS_SERVER_PORT, NET_DNS_CLIENT_PORT, dns, 18U);
    net_core_rx_frame(&core, frame, n, 110U);

    /* 2. Mutual compression pointer loop: 12 -> 14 -> 12. */
    memset(dns, 0, sizeof(dns));
    net_put_be16(dns + 0U, dns_id);
    net_put_be16(dns + 2U, 0x8180U);
    net_put_be16(dns + 4U, 1U);
    net_put_be16(dns + 6U, 1U);
    dns[12U] = 0xC0U;
    dns[13U] = 0x0EU;
    dns[14U] = 0xC0U;
    dns[15U] = 0x0CU;
    n = build_udp_frame(frame, k_our_mac, k_gw_mac, k_dhcp_dns_ip, k_our_ip,
                        NET_DNS_SERVER_PORT, NET_DNS_CLIENT_PORT, dns, 20U);
    net_core_rx_frame(&core, frame, n, 111U);

    /* 3. Chain of 18 compression pointers (> 16 max hops). */
    memset(dns, 0, sizeof(dns));
    net_put_be16(dns + 0U, dns_id);
    net_put_be16(dns + 2U, 0x8180U);
    net_put_be16(dns + 4U, 1U);
    net_put_be16(dns + 6U, 1U);
    for (i = 0U; i < 18U; i++) {
        size_t off = 12U + (i * 2U);
        size_t target = off + 2U;
        dns[off] = 0xC0U;
        dns[off + 1U] = (uint8_t)target;
    }
    dns[12U + 36U] = 0U;
    n = build_udp_frame(frame, k_our_mac, k_gw_mac, k_dhcp_dns_ip, k_our_ip,
                        NET_DNS_SERVER_PORT, NET_DNS_CLIENT_PORT, dns, 56U);
    net_core_rx_frame(&core, frame, n, 112U);

    /* 4. Compression pointer past end of packet. */
    memset(dns, 0, sizeof(dns));
    net_put_be16(dns + 0U, dns_id);
    net_put_be16(dns + 2U, 0x8180U);
    net_put_be16(dns + 4U, 1U);
    net_put_be16(dns + 6U, 1U);
    dns[12U] = 0xC3U;
    dns[13U] = 0xFFU;
    n = build_udp_frame(frame, k_our_mac, k_gw_mac, k_dhcp_dns_ip, k_our_ip,
                        NET_DNS_SERVER_PORT, NET_DNS_CLIENT_PORT, dns, 20U);
    net_core_rx_frame(&core, frame, n, 113U);

    /* 5. Self-loop in Answer RR owner name after valid Question. */
    memset(dns, 0, sizeof(dns));
    net_put_be16(dns + 0U, dns_id);
    net_put_be16(dns + 2U, 0x8180U);
    net_put_be16(dns + 4U, 1U);
    net_put_be16(dns + 6U, 1U);
    pos = 12U;
    pos += encode_dns_name(dns + pos, "ntp.aliyun.com");
    net_put_be16(dns + pos, 1U);
    net_put_be16(dns + pos + 2U, 1U);
    pos += 4U;
    dns[pos] = 0xC0U;
    dns[pos + 1U] = (uint8_t)pos;
    pos += 2U;
    n = build_udp_frame(frame, k_our_mac, k_gw_mac, k_dhcp_dns_ip, k_our_ip,
                        NET_DNS_SERVER_PORT, NET_DNS_CLIENT_PORT, dns, pos);
    net_core_rx_frame(&core, frame, n, 114U);

    /* 6. RCODE != 0 (NXDOMAIN = 3). */
    n = build_dns_a_reply(dns, dns_id, 0x8183U, "ntp.aliyun.com",
                          k_resolved_ip, false);
    n = build_udp_frame(frame, k_our_mac, k_gw_mac, k_dhcp_dns_ip, k_our_ip,
                        NET_DNS_SERVER_PORT, NET_DNS_CLIENT_PORT, dns, n);
    net_core_rx_frame(&core, frame, n, 115U);

    /* 7. Truncated Answer RR (RDLENGTH exceeds remaining bytes). */
    n = build_dns_a_reply(dns, dns_id, 0x8180U, "ntp.aliyun.com",
                          k_resolved_ip, false);
    n = build_udp_frame(frame, k_our_mac, k_gw_mac, k_dhcp_dns_ip, k_our_ip,
                        NET_DNS_SERVER_PORT, NET_DNS_CLIENT_PORT, dns, n - 2U);
    net_core_rx_frame(&core, frame, n, 116U);

    /* 8. Mismatched DNS transaction ID. */
    n = build_dns_a_reply(dns, (uint16_t)(dns_id ^ 0x1234U), 0x8180U,
                          "ntp.aliyun.com", k_resolved_ip, false);
    n = build_udp_frame(frame, k_our_mac, k_gw_mac, k_dhcp_dns_ip, k_our_ip,
                        NET_DNS_SERVER_PORT, NET_DNS_CLIENT_PORT, dns, n);
    net_core_rx_frame(&core, frame, n, 117U);

    /* Still in DNS_QUERY with no bogus SNTP packet sent. */
    assert(net_sntp_state(&sntp) == NET_SNTP_DNS_QUERY);
    assert(tx.count == 0U);
    assert(log.calls == 0U);

    /* Timeout retry + advance cleanly reaches "pool.ntp.org". */
    net_sntp_tick(&sntp, 100U + SNTP_TIMEOUT_MS);
    assert(tx.count == 1U);
    (void)verify_dns_tx(&tx, 0U, k_dhcp_dns_ip, "ntp.aliyun.com");

    capture_tx_reset(&tx);
    net_sntp_tick(&sntp, 100U + 2U * SNTP_TIMEOUT_MS);
    assert(net_sntp_state(&sntp) == NET_SNTP_DNS_QUERY);
    assert(tx.count == 1U);
    (void)verify_dns_tx(&tx, 0U, k_dhcp_dns_ip, "pool.ntp.org");
}

static void test_sntp_manual_hold_and_request_sync(void)
{
    static NetCore core;
    static CaptureTx tx;
    static NetSntp sntp;
    static SyncLog log;
    uint8_t nonce[8];
    uint8_t reply[48];
    uint8_t frame[160];
    size_t n;

    init_bound_stack(&core, &tx, &sntp, &log);
    net_sntp_set_servers(&sntp, k_custom_ntp_ip, 0U, 0U);

    /* Start querying, then engage manual_hold -> cancels in-flight query. */
    net_sntp_on_network(&sntp, true, true, 100U);
    assert(net_sntp_state(&sntp) == NET_SNTP_QUERYING);
    verify_sntp_tx(&tx, 0U, k_custom_ntp_ip, nonce);

    net_sntp_set_manual_hold(&sntp, true);
    assert(net_sntp_state(&sntp) == NET_SNTP_IDLE);

    /* Late reply to cancelled query is ignored. */
    n = build_sntp_reply(reply, 0x24U, 2U, nonce,
                         NTP_EPOCH_DELTA + MIN_VALID_UNIX + 100U, 0U);
    n = build_udp_frame(frame, k_our_mac, k_gw_mac, k_custom_ntp_ip, k_our_ip,
                        NET_SNTP_SERVER_PORT, NET_SNTP_CLIENT_PORT, reply, n);
    net_core_rx_frame(&core, frame, n, 110U);
    assert(net_sntp_state(&sntp) == NET_SNTP_IDLE);
    assert(log.calls == 0U);

    /* DHCP-bind/on_network notifications and ticks do not auto-start while held. */
    capture_tx_reset(&tx);
    net_sntp_on_network(&sntp, false, false, 200U);
    net_sntp_on_network(&sntp, true, true, 300U);
    net_sntp_tick(&sntp, 300U + SNTP_RESYNC_MS);
    assert(net_sntp_state(&sntp) == NET_SNTP_IDLE);
    assert(tx.count == 0U);

    /* Explicit request_sync clears manual_hold and starts immediately. */
    net_sntp_request_sync(&sntp, 400U);
    assert(net_sntp_state(&sntp) == NET_SNTP_QUERYING);
    assert(tx.count == 1U);
    verify_sntp_tx(&tx, 0U, k_custom_ntp_ip, nonce);

    /* Complete sync, then hold suppresses 6-hour resync. */
    n = build_sntp_reply(reply, 0x24U, 2U, nonce,
                         NTP_EPOCH_DELTA + MIN_VALID_UNIX + 200U, 0U);
    n = build_udp_frame(frame, k_our_mac, k_gw_mac, k_custom_ntp_ip, k_our_ip,
                        NET_SNTP_SERVER_PORT, NET_SNTP_CLIENT_PORT, reply, n);
    net_core_rx_frame(&core, frame, n, 420U);
    assert(net_sntp_state(&sntp) == NET_SNTP_SYNCED);
    assert(log.calls == 1U);

    net_sntp_set_manual_hold(&sntp, true);
    capture_tx_reset(&tx);
    net_sntp_tick(&sntp, 420U + SNTP_RESYNC_MS + 1000U);
    assert(net_sntp_state(&sntp) == NET_SNTP_SYNCED);
    assert(tx.count == 0U);

    /* Manual hold during BACKOFF suppresses 15-minute backoff retry. */
    net_sntp_request_sync(&sntp, 1000U);
    net_sntp_set_servers(&sntp, k_custom_ntp_ip, 0U, 0U);
    net_sntp_tick(&sntp, 1000U + SNTP_TIMEOUT_MS);
    net_sntp_tick(&sntp, 1000U + 2U * SNTP_TIMEOUT_MS);
    net_sntp_tick(&sntp, 1000U + 3U * SNTP_TIMEOUT_MS);
    net_sntp_tick(&sntp, 1000U + 4U * SNTP_TIMEOUT_MS);
    net_sntp_tick(&sntp, 1000U + 5U * SNTP_TIMEOUT_MS);
    net_sntp_tick(&sntp, 1000U + 6U * SNTP_TIMEOUT_MS);
    assert(net_sntp_state(&sntp) == NET_SNTP_BACKOFF);

    net_sntp_set_manual_hold(&sntp, true);
    capture_tx_reset(&tx);
    net_sntp_tick(&sntp, 1000U + 6U * SNTP_TIMEOUT_MS + SNTP_BACKOFF_MS + 100U);
    assert(net_sntp_state(&sntp) == NET_SNTP_BACKOFF);
    assert(tx.count == 0U);

    prime_arp(&core, k_custom_ntp_ip, k_gw_mac, 2000000U);
    net_sntp_request_sync(&sntp, 2000000U);
    assert(net_sntp_state(&sntp) == NET_SNTP_QUERYING);
    assert(tx.count == 1U);
    verify_sntp_tx(&tx, 0U, k_custom_ntp_ip, nonce);
}

static void test_sntp_linklocal_custom_ntp_and_link_down(void)
{
    static NetCore core;
    static CaptureTx tx;
    static NetSntp sntp;
    static SyncLog log;
    uint8_t nonce[8];

    memset(&tx, 0, sizeof(tx));
    memset(&log, 0, sizeof(log));
    net_core_init(&core, k_our_mac, capture_tx_fn, &tx);
    net_core_set_link(&core, true);
    net_core_set_ipv4(&core, k_ll_ip, TEST_IP(255, 255, 0, 0), 0U);
    prime_arp(&core, k_ll_ntp_ip, k_ll_mac, 0U);
    net_sntp_init(&sntp, &core, 0xCAFE1234U, on_sync_cb, &log);

    /* Link-local without custom_ntp_ip stays IDLE. */
    net_sntp_set_servers(&sntp, 0U, k_dhcp_ntp_ip, k_dhcp_dns_ip);
    net_sntp_on_network(&sntp, false, true, 100U);
    assert(net_sntp_state(&sntp) == NET_SNTP_IDLE);
    assert(tx.count == 0U);

    /* Link-local WITH custom_ntp_ip queries step 0 ONLY, skips steps 1..5. */
    net_sntp_set_servers(&sntp, k_ll_ntp_ip, k_dhcp_ntp_ip, k_dhcp_dns_ip);
    net_sntp_on_network(&sntp, false, true, 200U);
    assert(net_sntp_state(&sntp) == NET_SNTP_QUERYING);
    assert(tx.count == 1U);
    verify_sntp_tx(&tx, 0U, k_ll_ntp_ip, nonce);

    capture_tx_reset(&tx);
    net_sntp_tick(&sntp, 200U + SNTP_TIMEOUT_MS);
    assert(tx.count == 1U);
    verify_sntp_tx(&tx, 0U, k_ll_ntp_ip, nonce);

    capture_tx_reset(&tx);
    net_sntp_tick(&sntp, 200U + 2U * SNTP_TIMEOUT_MS);
    assert(net_sntp_state(&sntp) == NET_SNTP_BACKOFF);
    assert(tx.count == 0U);

    /* Upgrading from link-local (bound=false) to DHCP bound starts full cascade. */
    net_core_set_ipv4(&core, k_our_ip, k_mask, k_gw_ip);
    prime_arp(&core, k_gw_ip, k_gw_mac, 6000U);
    prime_arp(&core, k_dhcp_ntp_ip, k_gw_mac, 6000U);
    net_sntp_set_servers(&sntp, 0U, k_dhcp_ntp_ip, k_dhcp_dns_ip);
    net_sntp_on_network(&sntp, true, true, 6000U);
    assert(net_sntp_state(&sntp) == NET_SNTP_QUERYING);
    assert(tx.count == 1U);
    verify_sntp_tx(&tx, 0U, k_dhcp_ntp_ip, nonce);

    /* Link-down cancels in-flight request cleanly and preserves servers. */
    net_sntp_on_network(&sntp, true, false, 6100U);
    assert(net_sntp_state(&sntp) == NET_SNTP_IDLE);
    capture_tx_reset(&tx);
    net_sntp_tick(&sntp, 20000U);
    assert(tx.count == 0U);

    /* Link back up restarts cascade with preserved server IPs. */
    net_sntp_on_network(&sntp, true, true, 21000U);
    assert(net_sntp_state(&sntp) == NET_SNTP_QUERYING);
    assert(tx.count == 1U);
    verify_sntp_tx(&tx, 0U, k_dhcp_ntp_ip, nonce);
}

int main(void)
{
    test_sntp_full_6_tier_cascade_and_backoff();
    test_sntp_valid_reply_rounding_and_6h_resync();
    test_sntp_invalid_replies_ignored();
    test_sntp_dns_compressed_a_record_and_sntp_query();
    test_sntp_dns_malformed_and_cyclic_pointers();
    test_sntp_manual_hold_and_request_sync();
    test_sntp_linklocal_custom_ntp_and_link_down();
    puts("PASS: net_sntp verified");
    return 0;
}
