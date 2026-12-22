#include "net_mdns.h"

#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#define MDNS_HDR_LEN         12U
#define MDNS_FLAG_RESPONSE   0x8000U
#define MDNS_FLAG_OPCODE_MSK 0x7800U
#define MDNS_RESP_FLAGS      0x8400U /* QR=1, AA=1 */

#define MDNS_TYPE_A          1U
#define MDNS_TYPE_ANY        255U
#define MDNS_CLASS_IN        1U
#define MDNS_CLASS_ANY       255U
#define MDNS_CLASS_FLUSH     0x8000U
#define MDNS_CLASS_MASK      0x7FFFU

#define MDNS_MAX_JUMPS       8U
#define MDNS_MAX_LABELS      32U

/* 12-byte header + len + hostname(63) + 5 + "local" + 0 + 14-byte A RR */
#define MDNS_RESP_MAX_LEN    (MDNS_HDR_LEN + 1U + NET_MDNS_MAX_HOSTNAME + 7U + 14U)

static uint8_t ascii_lower(uint8_t c)
{
    if (c >= (uint8_t)'A' && c <= (uint8_t)'Z') {
        return (uint8_t)(c + ('a' - 'A'));
    }
    return c;
}

static bool ascii_eq_nocase(const uint8_t *wire, const char *lower_ref,
                            size_t len)
{
    size_t i;

    for (i = 0U; i < len; i++) {
        if (ascii_lower(wire[i]) != (uint8_t)lower_ref[i]) {
            return false;
        }
    }
    return true;
}

static bool parse_and_match_qname(const NetMdns *mdns, const uint8_t *pkt,
                                  size_t len, size_t start_off,
                                  size_t *next_off_out, bool *matched_out)
{
    size_t pos = start_off;
    size_t next_off = 0U;
    bool jumped = false;
    uint32_t jumps = 0U;
    uint32_t label_idx = 0U;
    bool matched = true;

    while (pos < len) {
        uint8_t tag = pkt[pos];

        if (tag == 0U) {
            if (!jumped) {
                next_off = pos + 1U;
            }
            if (label_idx != 2U) {
                matched = false;
            }
            *next_off_out = next_off;
            *matched_out = matched;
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
            /* Reject self/forward pointers to guarantee loop-free parsing. */
            if ((size_t)ptr >= pos || (size_t)ptr < MDNS_HDR_LEN) {
                return false;
            }
            jumps++;
            if (jumps > MDNS_MAX_JUMPS) {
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
        label_idx++;
        if (label_idx > MDNS_MAX_LABELS) {
            return false;
        }

        if (matched) {
            if (label_idx == 1U) {
                if ((size_t)tag != (size_t)mdns->hostname_len ||
                    !ascii_eq_nocase(pkt + pos + 1U, mdns->hostname,
                                     (size_t)mdns->hostname_len)) {
                    matched = false;
                }
            } else if (label_idx == 2U) {
                if (tag != 5U ||
                    !ascii_eq_nocase(pkt + pos + 1U, "local", 5U)) {
                    matched = false;
                }
            } else {
                matched = false;
            }
        }

        pos += 1U + (size_t)tag;
    }

    return false;
}

static void mdns_send_a_record(NetMdns *mdns, uint32_t now_ms)
{
    uint8_t pkt[MDNS_RESP_MAX_LEN];
    size_t pos = MDNS_HDR_LEN;

    if (mdns->core == NULL || !mdns->core->link_up || mdns->core->ip == 0U) {
        return;
    }

    memset(pkt, 0, MDNS_HDR_LEN);
    net_put_be16(pkt + 2U, MDNS_RESP_FLAGS);
    net_put_be16(pkt + 6U, 1U); /* ANCOUNT = 1 */

    pkt[pos++] = mdns->hostname_len;
    memcpy(pkt + pos, mdns->hostname, mdns->hostname_len);
    pos += mdns->hostname_len;
    pkt[pos++] = 5U;
    memcpy(pkt + pos, "local", 5U);
    pos += 5U;
    pkt[pos++] = 0U;

    net_put_be16(pkt + pos + 0U, MDNS_TYPE_A);
    net_put_be16(pkt + pos + 2U, (uint16_t)(MDNS_CLASS_IN | MDNS_CLASS_FLUSH));
    net_put_be32(pkt + pos + 4U, NET_MDNS_TTL_S);
    net_put_be16(pkt + pos + 8U, 4U);
    net_put_be32(pkt + pos + 10U, mdns->core->ip);
    pos += 14U;

    if (net_core_send_udp(mdns->core, NET_MDNS_MCAST_IP, NET_MDNS_PORT,
                          NET_MDNS_PORT, pkt, pos, now_ms)) {
        mdns->responses_tx++;
    }
}

static void mdns_udp_rx(void *ctx, uint32_t src_ip, uint16_t src_port,
                        uint32_t dst_ip, uint16_t dst_port,
                        const uint8_t *payload, size_t len, uint32_t now_ms)
{
    NetMdns *mdns = (NetMdns *)ctx;
    uint16_t flags;
    uint16_t qdcount;
    size_t off = MDNS_HDR_LEN;
    uint16_t i;
    bool should_reply = false;

    (void)src_ip;
    (void)src_port;
    (void)dst_ip;
    (void)dst_port;

    if (mdns == NULL || mdns->core == NULL || !mdns->core->link_up ||
        mdns->core->ip == 0U || payload == NULL || len < MDNS_HDR_LEN) {
        return;
    }

    flags = net_be16(payload + 2U);
    if ((flags & MDNS_FLAG_RESPONSE) != 0U ||
        (flags & MDNS_FLAG_OPCODE_MSK) != 0U) {
        return;
    }

    qdcount = net_be16(payload + 4U);
    mdns->queries_rx++;

    for (i = 0U; i < qdcount; i++) {
        size_t next_off = 0U;
        bool matched = false;
        uint16_t qtype;
        uint16_t qclass;

        if (!parse_and_match_qname(mdns, payload, len, off,
                                   &next_off, &matched)) {
            mdns->malformed_rx++;
            return;
        }
        if (next_off > len || len - next_off < 4U) {
            mdns->malformed_rx++;
            return;
        }

        qtype = net_be16(payload + next_off);
        qclass = (uint16_t)(net_be16(payload + next_off + 2U) & MDNS_CLASS_MASK);
        off = next_off + 4U;

        if (matched &&
            (qtype == MDNS_TYPE_A || qtype == MDNS_TYPE_ANY) &&
            (qclass == MDNS_CLASS_IN || qclass == MDNS_CLASS_ANY)) {
            should_reply = true;
        }
    }

    if (should_reply) {
        mdns_send_a_record(mdns, now_ms);
    }
}

void net_mdns_init(NetMdns *mdns, NetCore *core, const char *hostname)
{
    const char *src = (hostname != NULL && hostname[0] != '\0') ?
                      hostname : "mp3player";
    size_t len = 0U;

    if (mdns == NULL) {
        return;
    }
    memset(mdns, 0, sizeof(*mdns));
    mdns->core = core;

    while (src[len] != '\0' && len < NET_MDNS_MAX_HOSTNAME) {
        mdns->hostname[len] = (char)ascii_lower((uint8_t)src[len]);
        len++;
    }
    mdns->hostname[len] = '\0';
    mdns->hostname_len = (uint8_t)len;

    if (core != NULL) {
        (void)net_core_register_udp(core, NET_MDNS_PORT, mdns_udp_rx, mdns);
    }
}

void net_mdns_announce(NetMdns *mdns, uint32_t now_ms)
{
    if (mdns == NULL || mdns->core == NULL || !mdns->core->link_up ||
        mdns->core->ip == 0U) {
        if (mdns != NULL) {
            mdns->announce_remaining = 0U;
        }
        return;
    }

    mdns_send_a_record(mdns, now_ms);
    mdns->announce_remaining = 1U;
    mdns->last_announce_ms = now_ms;
}

void net_mdns_tick(NetMdns *mdns, uint32_t now_ms)
{
    if (mdns == NULL || mdns->core == NULL || mdns->announce_remaining == 0U) {
        return;
    }
    if (!mdns->core->link_up || mdns->core->ip == 0U) {
        mdns->announce_remaining = 0U;
        return;
    }
    if ((uint32_t)(now_ms - mdns->last_announce_ms) >=
        NET_MDNS_ANNOUNCE_INTERVAL_MS) {
        mdns->announce_remaining--;
        mdns->last_announce_ms = now_ms;
        mdns_send_a_record(mdns, now_ms);
    }
}
