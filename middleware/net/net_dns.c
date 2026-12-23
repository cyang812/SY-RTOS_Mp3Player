#include "net_dns.h"

#include <stddef.h>
#include <string.h>

#include "net_core.h"

#define DNS_FLAG_QR           0x8000U
#define DNS_FLAG_OPCODE_MASK  0x7800U
#define DNS_FLAG_TC           0x0200U
#define DNS_FLAG_RD           0x0100U
#define DNS_FLAG_RCODE_MASK   0x000FU
#define DNS_TYPE_A            1U
#define DNS_CLASS_IN          1U
#define DNS_MAX_LABEL_LEN     63U
#define DNS_MAX_HOST_LEN      253U
#define DNS_MAX_PTR_HOPS      16U
#define DNS_MAX_LABELS        128U

static size_t dns_encode_name(uint8_t *out, size_t cap, const char *dotted)
{
    size_t pos = 0U;
    size_t host_len = 0U;
    const char *p = dotted;

    if (out == NULL || dotted == NULL || cap < 2U) {
        return 0U;
    }

    while (host_len <= DNS_MAX_HOST_LEN && dotted[host_len] != '\0') {
        host_len++;
    }
    if (host_len == 0U || host_len > DNS_MAX_HOST_LEN) {
        return 0U;
    }

    while (*p != '\0') {
        size_t label_len = 0U;
        while (p[label_len] != '\0' && p[label_len] != '.') {
            label_len++;
        }
        if (label_len == 0U || label_len > DNS_MAX_LABEL_LEN ||
            label_len + 2U > cap - pos) {
            return 0U;
        }
        out[pos++] = (uint8_t)label_len;
        memcpy(out + pos, p, label_len);
        pos += label_len;
        if (p[label_len] == '\0') {
            break;
        }
        if (p[label_len + 1U] == '\0') {
            return 0U;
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
            if (len - pos < 2U) {
                return false;
            }
            if (!jumped) {
                next_off = pos + 2U;
                jumped = true;
            }
            ptr = (uint16_t)((((uint16_t)(tag & 0x3FU)) << 8) |
                             (uint16_t)pkt[pos + 1U]);
            if ((size_t)ptr >= len || (size_t)ptr < NET_DNS_HDR_LEN ||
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
        if ((size_t)tag > len - pos - 1U) {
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

size_t net_dns_build_query(uint8_t *out, size_t cap, uint16_t tx_id,
                           const char *hostname)
{
    size_t name_len;
    size_t pos;

    if (out == NULL || hostname == NULL || cap < NET_DNS_HDR_LEN + 4U) {
        return 0U;
    }

    name_len = dns_encode_name(out + NET_DNS_HDR_LEN,
                               cap - NET_DNS_HDR_LEN - 4U, hostname);
    if (name_len == 0U) {
        return 0U;
    }

    memset(out, 0, NET_DNS_HDR_LEN);
    net_put_be16(out + 0U, tx_id);
    net_put_be16(out + 2U, DNS_FLAG_RD);
    net_put_be16(out + 4U, 1U); /* QDCOUNT = 1 */

    pos = NET_DNS_HDR_LEN + name_len;
    net_put_be16(out + pos + 0U, DNS_TYPE_A);
    net_put_be16(out + pos + 2U, DNS_CLASS_IN);
    return pos + 4U;
}

bool net_dns_parse_first_a(const uint8_t *pkt, size_t len, uint16_t expected_id,
                           uint32_t *ip_out)
{
    uint16_t flags;
    uint16_t qdcount;
    uint16_t ancount;
    uint16_t i;
    size_t off = NET_DNS_HDR_LEN;

    if (pkt == NULL || ip_out == NULL || len < NET_DNS_HDR_LEN) {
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

bool net_dns_parse_ipv4_literal(const char *str, uint32_t *ip_out)
{
    const char *p = str;
    uint32_t ip = 0U;
    uint32_t octet_idx;

    if (str == NULL || ip_out == NULL) {
        return false;
    }

    for (octet_idx = 0U; octet_idx < 4U; octet_idx++) {
        uint32_t val = 0U;

        if (p[0] < '0' || p[0] > '9') {
            return false;
        }
        if (p[0] == '0' && p[1] >= '0' && p[1] <= '9') {
            return false;
        }

        while (*p >= '0' && *p <= '9') {
            val = (val * 10U) + (uint32_t)(*p - '0');
            if (val > 255U) {
                return false;
            }
            p++;
        }

        ip = (ip << 8) | val;
        if (octet_idx < 3U) {
            if (*p != '.') {
                return false;
            }
            p++;
        } else if (*p != '\0') {
            return false;
        }
    }

    *ip_out = ip;
    return true;
}
