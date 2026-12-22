#include "net_sntp.h"

#include <stddef.h>
#include <string.h>

#define SNTP_PKT_LEN          48U
#define SNTP_HDR_CLIENT_V4    0x23U /* LI=0, VN=4, Mode=3 (client) */
#define SNTP_MODE_SERVER      4U
#define SNTP_LI_ALARM         3U
#define SNTP_MAX_STRATUM      15U
#define NTP_EPOCH_DELTA       2208988800U
#define MIN_VALID_UNIX        1704067200U /* 2024-01-01T00:00:00Z */

#define SNTP_TIMEOUT_MS       2500U
#define SNTP_MAX_ATTEMPTS     2U /* Initial attempt + 1 retry per step */
#define SNTP_BACKOFF_MS       (15U * 60U * 1000U)
#define SNTP_RESYNC_MS        (6U * 60U * 60U * 1000U)

#define SNTP_STEP_CUSTOM      0U
#define SNTP_STEP_DHCP_NTP    1U
#define SNTP_STEP_DNS_ALIYUN  2U
#define SNTP_STEP_DNS_POOL    3U
#define SNTP_STEP_IP_ALIYUN   4U
#define SNTP_STEP_IP_CF       5U
#define SNTP_STEP_COUNT       6U

#define SNTP_FALLBACK_ALIYUN  0xCB6B0658U /* 203.107.6.88 */
#define SNTP_FALLBACK_CF      0xA29FC801U /* 162.159.200.1 */

#define DNS_HDR_LEN           12U
#define DNS_FLAG_QR           0x8000U
#define DNS_FLAG_OPCODE_MASK  0x7800U
#define DNS_FLAG_TC           0x0200U
#define DNS_FLAG_RD           0x0100U
#define DNS_FLAG_RCODE_MASK   0x000FU
#define DNS_TYPE_A            1U
#define DNS_CLASS_IN          1U
#define DNS_MAX_PTR_HOPS      16U
#define DNS_MAX_LABELS        128U
#define DNS_QUERY_BUF_LEN     64U

static const char *step_dns_name(uint8_t step)
{
    if (step == SNTP_STEP_DNS_ALIYUN) {
        return "ntp.aliyun.com";
    }
    if (step == SNTP_STEP_DNS_POOL) {
        return "pool.ntp.org";
    }
    return NULL;
}

static uint32_t next_rand32(NetSntp *sntp, uint32_t now_ms)
{
    uint32_t x;

    sntp->seq++;
    x = sntp->seed ^ now_ms ^ (sntp->seq * 0x9E3779B9U);
    x ^= x >> 16;
    x *= 0x7FEB352DU;
    x ^= x >> 15;
    if (x == 0U) {
        x = 1U;
    }
    return x;
}

static uint16_t next_dns_id(NetSntp *sntp, uint32_t now_ms)
{
    uint16_t id = (uint16_t)(next_rand32(sntp, now_ms) & 0xFFFFU);
    if (id == 0U) {
        id = 1U;
    }
    return id;
}

static void generate_nonce(NetSntp *sntp, uint32_t now_ms)
{
    uint32_t hi = next_rand32(sntp, now_ms);
    uint32_t lo = next_rand32(sntp, now_ms ^ 0xA5A55A5AU);
    net_put_be32(sntp->tx_nonce + 0U, hi);
    net_put_be32(sntp->tx_nonce + 4U, lo);
}

static void cancel_inflight(NetSntp *sntp)
{
    sntp->state = NET_SNTP_IDLE;
    sntp->step = 0U;
    sntp->retries = 0U;
    sntp->dns_tx_id = 0U;
    sntp->active_server_ip = 0U;
    memset(sntp->tx_nonce, 0, sizeof(sntp->tx_nonce));
}

static bool network_usable(const NetSntp *sntp)
{
    return sntp->link_up && (sntp->bound || sntp->custom_ntp_ip != 0U);
}

static size_t dns_encode_name(uint8_t *out, size_t cap, const char *dotted)
{
    size_t pos = 0U;
    const char *p = dotted;

    if (out == NULL || dotted == NULL || cap < 2U) {
        return 0U;
    }

    while (*p != '\0') {
        size_t label_len = 0U;
        while (p[label_len] != '\0' && p[label_len] != '.') {
            label_len++;
        }
        if (label_len == 0U || label_len > 63U || label_len + 2U > cap - pos) {
            return 0U;
        }
        out[pos++] = (uint8_t)label_len;
        memcpy(out + pos, p, label_len);
        pos += label_len;
        if (p[label_len] == '\0') {
            break;
        }
        p += label_len + 1U;
    }

    if (pos >= cap) {
        return 0U;
    }
    out[pos++] = 0U;
    return pos;
}

static bool dns_skip_name(const uint8_t *pkt, size_t len, size_t start_off,
                          size_t *next_off_out)
{
    size_t pos = start_off;
    size_t next_off = 0U;
    bool jumped = false;
    uint32_t hops = 0U;
    uint32_t labels = 0U;

    while (pos < len) {
        uint8_t tag = pkt[pos];

        if (tag == 0U) {
            if (!jumped) {
                next_off = pos + 1U;
            }
            *next_off_out = next_off;
            return true;
        }

        if ((tag & 0xC0U) == 0xC0U) {
            uint16_t ptr;
            if (pos + 1U >= len) {
                return false;
            }
            if (!jumped) {
                next_off = pos + 2U;
                jumped = true;
            }
            ptr = (uint16_t)((((uint16_t)(tag & 0x3FU)) << 8) |
                             (uint16_t)pkt[pos + 1U]);
            if ((size_t)ptr >= len || (size_t)ptr < DNS_HDR_LEN ||
                (size_t)ptr == pos) {
                return false;
            }
            hops++;
            if (hops > DNS_MAX_PTR_HOPS) {
                return false;
            }
            pos = (size_t)ptr;
            continue;
        }

        if ((tag & 0xC0U) != 0U) {
            return false;
        }
        if ((size_t)tag > len - (pos + 1U)) {
            return false;
        }
        labels++;
        if (labels > DNS_MAX_LABELS) {
            return false;
        }
        pos += 1U + (size_t)tag;
    }

    return false;
}

static bool dns_parse_first_a(const uint8_t *pkt, size_t len,
                              uint16_t expected_id, uint32_t *ip_out)
{
    uint16_t flags;
    uint16_t qdcount;
    uint16_t ancount;
    uint16_t i;
    size_t off = DNS_HDR_LEN;

    if (pkt == NULL || len < DNS_HDR_LEN) {
        return false;
    }
    if (net_be16(pkt + 0U) != expected_id) {
        return false;
    }

    flags = net_be16(pkt + 2U);
    if ((flags & DNS_FLAG_QR) == 0U ||
        (flags & DNS_FLAG_OPCODE_MASK) != 0U ||
        (flags & DNS_FLAG_TC) != 0U ||
        (flags & DNS_FLAG_RCODE_MASK) != 0U) {
        return false;
    }

    qdcount = net_be16(pkt + 4U);
    ancount = net_be16(pkt + 6U);
    if (qdcount == 0U || ancount == 0U) {
        return false;
    }

    for (i = 0U; i < qdcount; i++) {
        size_t next_off = 0U;
        if (!dns_skip_name(pkt, len, off, &next_off)) {
            return false;
        }
        if (next_off > len || len - next_off < 4U) {
            return false;
        }
        off = next_off + 4U;
    }

    for (i = 0U; i < ancount; i++) {
        size_t next_off = 0U;
        uint16_t rr_type;
        uint16_t rr_class;
        uint16_t rdlen;

        if (!dns_skip_name(pkt, len, off, &next_off)) {
            return false;
        }
        if (next_off > len || len - next_off < 10U) {
            return false;
        }
        rr_type = net_be16(pkt + next_off + 0U);
        rr_class = net_be16(pkt + next_off + 2U);
        rdlen = net_be16(pkt + next_off + 8U);
        off = next_off + 10U;
        if ((size_t)rdlen > len - off) {
            return false;
        }
        if (rr_type == DNS_TYPE_A && rr_class == DNS_CLASS_IN && rdlen == 4U) {
            uint32_t ip = net_be32(pkt + off);
            if (ip != 0U && ip != 0xFFFFFFFFU) {
                *ip_out = ip;
                return true;
            }
        }
        off += (size_t)rdlen;
    }

    return false;
}

static void send_dns_query(NetSntp *sntp, uint32_t dns_ip,
                           const char *hostname, uint32_t now_ms)
{
    uint8_t pkt[DNS_QUERY_BUF_LEN];
    size_t pos = DNS_HDR_LEN;
    size_t name_len;

    memset(pkt, 0, DNS_HDR_LEN);
    net_put_be16(pkt + 0U, sntp->dns_tx_id);
    net_put_be16(pkt + 2U, DNS_FLAG_RD);
    net_put_be16(pkt + 4U, 1U); /* QDCOUNT = 1 */

    name_len = dns_encode_name(pkt + pos, sizeof(pkt) - pos - 4U, hostname);
    if (name_len == 0U) {
        return;
    }
    pos += name_len;
    net_put_be16(pkt + pos + 0U, DNS_TYPE_A);
    net_put_be16(pkt + pos + 2U, DNS_CLASS_IN);
    pos += 4U;

    (void)net_core_send_udp(sntp->core, dns_ip, NET_DNS_CLIENT_PORT,
                            NET_DNS_SERVER_PORT, pkt, pos, now_ms);
}

static void send_sntp_query(NetSntp *sntp, uint32_t server_ip, uint32_t now_ms)
{
    uint8_t pkt[SNTP_PKT_LEN];

    memset(pkt, 0, sizeof(pkt));
    pkt[0U] = SNTP_HDR_CLIENT_V4;
    generate_nonce(sntp, now_ms);
    memcpy(pkt + 40U, sntp->tx_nonce, sizeof(sntp->tx_nonce));

    (void)net_core_send_udp(sntp->core, server_ip, NET_SNTP_CLIENT_PORT,
                            NET_SNTP_SERVER_PORT, pkt, sizeof(pkt), now_ms);
}

static void start_from_step(NetSntp *sntp, uint8_t start_step, uint32_t now_ms)
{
    uint8_t step;

    for (step = start_step; step < SNTP_STEP_COUNT; step++) {
        if (step == SNTP_STEP_CUSTOM) {
            if (sntp->custom_ntp_ip != 0U) {
                sntp->state = NET_SNTP_QUERYING;
                sntp->step = step;
                sntp->retries = 1U;
                sntp->dns_tx_id = 0U;
                sntp->active_server_ip = sntp->custom_ntp_ip;
                sntp->last_tx_ms = now_ms;
                send_sntp_query(sntp, sntp->active_server_ip, now_ms);
                return;
            }
            continue;
        }

        /* Link-local interfaces have no gateway: skip DHCP/DNS/WAN steps. */
        if (!sntp->bound) {
            break;
        }

        if (step == SNTP_STEP_DHCP_NTP) {
            if (sntp->dhcp_ntp_ip != 0U) {
                sntp->state = NET_SNTP_QUERYING;
                sntp->step = step;
                sntp->retries = 1U;
                sntp->dns_tx_id = 0U;
                sntp->active_server_ip = sntp->dhcp_ntp_ip;
                sntp->last_tx_ms = now_ms;
                send_sntp_query(sntp, sntp->active_server_ip, now_ms);
                return;
            }
        } else if (step == SNTP_STEP_DNS_ALIYUN || step == SNTP_STEP_DNS_POOL) {
            if (sntp->dhcp_dns_ip != 0U) {
                const char *name = step_dns_name(step);
                sntp->state = NET_SNTP_DNS_QUERY;
                sntp->step = step;
                sntp->retries = 1U;
                sntp->dns_tx_id = next_dns_id(sntp, now_ms);
                sntp->active_server_ip = sntp->dhcp_dns_ip;
                sntp->last_tx_ms = now_ms;
                memset(sntp->tx_nonce, 0, sizeof(sntp->tx_nonce));
                send_dns_query(sntp, sntp->active_server_ip, name, now_ms);
                return;
            }
        } else if (step == SNTP_STEP_IP_ALIYUN) {
            sntp->state = NET_SNTP_QUERYING;
            sntp->step = step;
            sntp->retries = 1U;
            sntp->dns_tx_id = 0U;
            sntp->active_server_ip = SNTP_FALLBACK_ALIYUN;
            sntp->last_tx_ms = now_ms;
            send_sntp_query(sntp, sntp->active_server_ip, now_ms);
            return;
        } else if (step == SNTP_STEP_IP_CF) {
            sntp->state = NET_SNTP_QUERYING;
            sntp->step = step;
            sntp->retries = 1U;
            sntp->dns_tx_id = 0U;
            sntp->active_server_ip = SNTP_FALLBACK_CF;
            sntp->last_tx_ms = now_ms;
            send_sntp_query(sntp, sntp->active_server_ip, now_ms);
            return;
        }
    }

    sntp->state = NET_SNTP_BACKOFF;
    sntp->step = 0U;
    sntp->retries = 0U;
    sntp->dns_tx_id = 0U;
    sntp->active_server_ip = 0U;
    sntp->backoff_start_ms = now_ms;
    memset(sntp->tx_nonce, 0, sizeof(sntp->tx_nonce));
}

static void dns_udp_rx(void *ctx, uint32_t src_ip, uint16_t src_port,
                       uint32_t dst_ip, uint16_t dst_port,
                       const uint8_t *payload, size_t len, uint32_t now_ms)
{
    NetSntp *sntp = (NetSntp *)ctx;
    uint32_t resolved_ip = 0U;

    (void)dst_ip;
    (void)dst_port;

    if (sntp == NULL || sntp->core == NULL || !sntp->link_up ||
        sntp->manual_hold || sntp->state != NET_SNTP_DNS_QUERY) {
        return;
    }
    if (src_port != NET_DNS_SERVER_PORT || src_ip != sntp->active_server_ip) {
        return;
    }
    if (!dns_parse_first_a(payload, len, sntp->dns_tx_id, &resolved_ip)) {
        return;
    }

    sntp->state = NET_SNTP_QUERYING;
    sntp->retries = 1U;
    sntp->dns_tx_id = 0U;
    sntp->active_server_ip = resolved_ip;
    sntp->last_tx_ms = now_ms;
    send_sntp_query(sntp, resolved_ip, now_ms);
}

static void sntp_udp_rx(void *ctx, uint32_t src_ip, uint16_t src_port,
                        uint32_t dst_ip, uint16_t dst_port,
                        const uint8_t *payload, size_t len, uint32_t now_ms)
{
    NetSntp *sntp = (NetSntp *)ctx;
    uint8_t li;
    uint8_t vn;
    uint8_t mode;
    uint8_t stratum;
    uint32_t tx_sec;
    uint32_t tx_frac;
    uint32_t utc_epoch;

    (void)dst_ip;
    (void)dst_port;

    if (sntp == NULL || sntp->core == NULL || !sntp->link_up ||
        sntp->manual_hold || sntp->state != NET_SNTP_QUERYING) {
        return;
    }
    if (src_port != NET_SNTP_SERVER_PORT || src_ip != sntp->active_server_ip ||
        payload == NULL || len < SNTP_PKT_LEN) {
        return;
    }

    li = (uint8_t)((payload[0U] >> 6) & 0x03U);
    vn = (uint8_t)((payload[0U] >> 3) & 0x07U);
    mode = (uint8_t)(payload[0U] & 0x07U);
    stratum = payload[1U];

    if (li == SNTP_LI_ALARM || (vn != 3U && vn != 4U) ||
        mode != SNTP_MODE_SERVER || stratum == 0U ||
        stratum > SNTP_MAX_STRATUM) {
        return;
    }
    if (memcmp(payload + 24U, sntp->tx_nonce, sizeof(sntp->tx_nonce)) != 0) {
        return;
    }

    tx_sec = net_be32(payload + 40U);
    tx_frac = net_be32(payload + 44U);
    if (tx_sec < NTP_EPOCH_DELTA) {
        return;
    }

    utc_epoch = tx_sec - NTP_EPOCH_DELTA;
    if (utc_epoch < MIN_VALID_UNIX) {
        return;
    }
    if (tx_frac >= 0x80000000U) {
        utc_epoch += 1U;
    }

    sntp->state = NET_SNTP_SYNCED;
    sntp->last_server_ip = src_ip;
    sntp->last_sync_ms = now_ms;
    sntp->retries = 0U;
    sntp->dns_tx_id = 0U;
    sntp->active_server_ip = 0U;
    memset(sntp->tx_nonce, 0, sizeof(sntp->tx_nonce));

    if (sntp->on_sync != NULL) {
        sntp->on_sync(sntp->ctx, utc_epoch, src_ip);
    }
}

void net_sntp_init(NetSntp *sntp, NetCore *core, uint32_t seed,
                   NetSntpSyncFn on_sync, void *ctx)
{
    if (sntp == NULL) {
        return;
    }
    memset(sntp, 0, sizeof(*sntp));
    sntp->core = core;
    sntp->seed = seed;
    sntp->on_sync = on_sync;
    sntp->ctx = ctx;
    sntp->state = NET_SNTP_IDLE;

    if (core != NULL) {
        (void)net_core_register_udp(core, NET_SNTP_CLIENT_PORT,
                                    sntp_udp_rx, sntp);
        (void)net_core_register_udp(core, NET_DNS_CLIENT_PORT,
                                    dns_udp_rx, sntp);
    }
}

void net_sntp_set_servers(NetSntp *sntp, uint32_t custom_ntp_ip,
                          uint32_t dhcp_ntp_ip, uint32_t dhcp_dns_ip)
{
    if (sntp == NULL) {
        return;
    }
    sntp->custom_ntp_ip = custom_ntp_ip;
    sntp->dhcp_ntp_ip = dhcp_ntp_ip;
    sntp->dhcp_dns_ip = dhcp_dns_ip;
}

void net_sntp_set_manual_hold(NetSntp *sntp, bool hold)
{
    if (sntp == NULL) {
        return;
    }
    sntp->manual_hold = hold;
    if (hold && (sntp->state == NET_SNTP_DNS_QUERY ||
                 sntp->state == NET_SNTP_QUERYING)) {
        cancel_inflight(sntp);
    }
}

void net_sntp_on_network(NetSntp *sntp, bool bound, bool link_up,
                         uint32_t now_ms)
{
    bool prev_bound;

    if (sntp == NULL || sntp->core == NULL) {
        return;
    }

    prev_bound = sntp->bound;
    sntp->bound = bound;
    sntp->link_up = link_up;

    if (!link_up || (!bound && sntp->custom_ntp_ip == 0U)) {
        cancel_inflight(sntp);
        return;
    }

    if (sntp->manual_hold) {
        return;
    }

    if (sntp->state == NET_SNTP_IDLE ||
        (!prev_bound && bound && sntp->state == NET_SNTP_BACKOFF)) {
        start_from_step(sntp, 0U, now_ms);
    }
}

void net_sntp_request_sync(NetSntp *sntp, uint32_t now_ms)
{
    if (sntp == NULL || sntp->core == NULL) {
        return;
    }
    sntp->manual_hold = false;
    if (!network_usable(sntp)) {
        cancel_inflight(sntp);
        return;
    }
    start_from_step(sntp, 0U, now_ms);
}

void net_sntp_tick(NetSntp *sntp, uint32_t now_ms)
{
    if (sntp == NULL || sntp->core == NULL) {
        return;
    }

    if (!sntp->link_up) {
        if (sntp->state == NET_SNTP_DNS_QUERY ||
            sntp->state == NET_SNTP_QUERYING) {
            cancel_inflight(sntp);
        }
        return;
    }

    if (sntp->state == NET_SNTP_DNS_QUERY ||
        sntp->state == NET_SNTP_QUERYING) {
        if (sntp->manual_hold || !network_usable(sntp)) {
            cancel_inflight(sntp);
            return;
        }
        if ((uint32_t)(now_ms - sntp->last_tx_ms) >= SNTP_TIMEOUT_MS) {
            if (sntp->retries < SNTP_MAX_ATTEMPTS) {
                sntp->retries++;
                sntp->last_tx_ms = now_ms;
                if (sntp->state == NET_SNTP_DNS_QUERY) {
                    const char *name = step_dns_name(sntp->step);
                    send_dns_query(sntp, sntp->active_server_ip, name, now_ms);
                } else {
                    send_sntp_query(sntp, sntp->active_server_ip, now_ms);
                }
            } else {
                start_from_step(sntp, (uint8_t)(sntp->step + 1U), now_ms);
            }
        }
    } else if (sntp->state == NET_SNTP_BACKOFF) {
        if (!sntp->manual_hold && network_usable(sntp) &&
            (uint32_t)(now_ms - sntp->backoff_start_ms) >= SNTP_BACKOFF_MS) {
            start_from_step(sntp, 0U, now_ms);
        }
    } else if (sntp->state == NET_SNTP_SYNCED) {
        if (!sntp->manual_hold && network_usable(sntp) &&
            (uint32_t)(now_ms - sntp->last_sync_ms) >= SNTP_RESYNC_MS) {
            start_from_step(sntp, 0U, now_ms);
        }
    }
}

NetSntpState net_sntp_state(const NetSntp *sntp)
{
    if (sntp == NULL) {
        return NET_SNTP_IDLE;
    }
    return sntp->state;
}

const char *net_sntp_state_name(NetSntpState state)
{
    switch (state) {
    case NET_SNTP_IDLE:
        return "IDLE";
    case NET_SNTP_DNS_QUERY:
        return "DNS_QUERY";
    case NET_SNTP_QUERYING:
        return "QUERYING";
    case NET_SNTP_SYNCED:
        return "SYNCED";
    case NET_SNTP_BACKOFF:
        return "BACKOFF";
    default:
        return "UNKNOWN";
    }
}

uint32_t net_sntp_last_server_ip(const NetSntp *sntp)
{
    if (sntp == NULL) {
        return 0U;
    }
    return sntp->last_server_ip;
}
