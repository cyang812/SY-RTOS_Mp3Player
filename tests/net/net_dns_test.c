#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "net_core.h"
#include "net_dns.h"
#include "net_sntp.h"

#define TEST_IP(a, b, c, d) \
    (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | \
     ((uint32_t)(c) << 8) | (uint32_t)(d))

static size_t encode_expected_name(uint8_t *out, const char *dotted)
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

static size_t build_dns_a_reply(uint8_t *out, uint16_t id, uint16_t flags,
                                const char *name, uint32_t ip,
                                bool use_cname_first)
{
    size_t pos = NET_DNS_HDR_LEN;
    memset(out, 0, NET_DNS_HDR_LEN);
    net_put_be16(out + 0U, id);
    net_put_be16(out + 2U, flags);
    net_put_be16(out + 4U, 1U);
    net_put_be16(out + 6U, use_cname_first ? 2U : 1U);

    pos += encode_expected_name(out + pos, name);
    net_put_be16(out + pos + 0U, 1U);
    net_put_be16(out + pos + 2U, 1U);
    pos += 4U;

    if (use_cname_first) {
        uint8_t cname[64];
        size_t cname_len = encode_expected_name(cname, "ice-edge.somafm.com");
        size_t cname_target_off;

        out[pos++] = 0xC0U;
        out[pos++] = 0x0CU;
        net_put_be16(out + pos + 0U, 5U);
        net_put_be16(out + pos + 2U, 1U);
        net_put_be32(out + pos + 4U, 60U);
        net_put_be16(out + pos + 8U, (uint16_t)cname_len);
        pos += 10U;
        cname_target_off = pos;
        memcpy(out + pos, cname, cname_len);
        pos += cname_len;

        out[pos++] = (uint8_t)(0xC0U | ((cname_target_off >> 8) & 0x3FU));
        out[pos++] = (uint8_t)(cname_target_off & 0xFFU);
    } else {
        out[pos++] = 0xC0U;
        out[pos++] = 0x0CU;
    }

    net_put_be16(out + pos + 0U, 1U);
    net_put_be16(out + pos + 2U, 1U);
    net_put_be32(out + pos + 4U, 60U);
    net_put_be16(out + pos + 8U, 4U);
    net_put_be32(out + pos + 10U, ip);
    pos += 14U;
    return pos;
}

static void test_dns_build_query_valid_and_bounds(void)
{
    uint8_t pkt[NET_DNS_QUERY_MAX_LEN];
    uint8_t wire[256];
    char label64[65];
    char host253[254];
    char host254[255];
    size_t wire_len;
    size_t qlen;
    size_t i;

    assert(NET_DNS_SERVER_PORT == 53U);
    assert(NET_DNS_HDR_LEN == 12U);
    assert(NET_DNS_QUERY_MAX_LEN == 288U);

    /* "ntp.aliyun.com" */
    memset(pkt, 0xAA, sizeof(pkt));
    qlen = net_dns_build_query(pkt, sizeof(pkt), 0x1234U, "ntp.aliyun.com");
    wire_len = encode_expected_name(wire, "ntp.aliyun.com");
    assert(qlen == NET_DNS_HDR_LEN + wire_len + 4U);
    assert(net_be16(pkt + 0U) == 0x1234U);
    assert(net_be16(pkt + 2U) == 0x0100U); /* RD=1 */
    assert(net_be16(pkt + 4U) == 1U);      /* QDCOUNT=1 */
    assert(net_be16(pkt + 6U) == 0U);
    assert(net_be16(pkt + 8U) == 0U);
    assert(net_be16(pkt + 10U) == 0U);
    assert(memcmp(pkt + 12U, wire, wire_len) == 0);
    assert(net_be16(pkt + 12U + wire_len) == 1U);      /* QTYPE=A */
    assert(net_be16(pkt + 12U + wire_len + 2U) == 1U); /* QCLASS=IN */

    /* "ice1.somafm.com" */
    memset(pkt, 0xAA, sizeof(pkt));
    qlen = net_dns_build_query(pkt, sizeof(pkt), 0xBEEFU, "ice1.somafm.com");
    wire_len = encode_expected_name(wire, "ice1.somafm.com");
    assert(qlen == NET_DNS_HDR_LEN + wire_len + 4U);
    assert(net_be16(pkt + 0U) == 0xBEEFU);
    assert(net_be16(pkt + 2U) == 0x0100U);
    assert(net_be16(pkt + 4U) == 1U);
    assert(memcmp(pkt + 12U, wire, wire_len) == 0);
    assert(net_be16(pkt + 12U + wire_len) == 1U);
    assert(net_be16(pkt + 12U + wire_len + 2U) == 1U);

    /* Exact capacity check: 12 + 16 ("a.example.com" wire = 15) + 4 = 31 */
    qlen = net_dns_build_query(pkt, 31U, 0x0001U, "a.example.com");
    assert(qlen == 31U);
    assert(net_dns_build_query(pkt, 30U, 0x0001U, "a.example.com") == 0U);
    assert(net_dns_build_query(pkt, 0U, 0x0001U, "a.example.com") == 0U);
    assert(net_dns_build_query(pkt, 15U, 0x0001U, "a") == 0U);
    assert(net_dns_build_query(NULL, sizeof(pkt), 0x0001U, "a.com") == 0U);
    assert(net_dns_build_query(pkt, sizeof(pkt), 0x0001U, NULL) == 0U);

    /* Reject empty host, leading/trailing/double dots */
    assert(net_dns_build_query(pkt, sizeof(pkt), 1U, "") == 0U);
    assert(net_dns_build_query(pkt, sizeof(pkt), 1U, ".") == 0U);
    assert(net_dns_build_query(pkt, sizeof(pkt), 1U, ".ntp.aliyun.com") == 0U);
    assert(net_dns_build_query(pkt, sizeof(pkt), 1U, "ntp.aliyun.com.") == 0U);
    assert(net_dns_build_query(pkt, sizeof(pkt), 1U, "ntp..aliyun.com") == 0U);

    /* Reject label > 63 bytes */
    memset(label64, 'a', 64U);
    label64[64U] = '\0';
    assert(net_dns_build_query(pkt, sizeof(pkt), 1U, label64) == 0U);

    /* Accept max 253-byte hostname (63.63.63.61) */
    for (i = 0U; i < 253U; i++) {
        host253[i] = 'a';
    }
    host253[63U] = '.';
    host253[127U] = '.';
    host253[191U] = '.';
    host253[253U] = '\0';
    qlen = net_dns_build_query(pkt, sizeof(pkt), 0x4242U, host253);
    assert(qlen == NET_DNS_HDR_LEN + 255U + 4U);
    assert(qlen <= NET_DNS_QUERY_MAX_LEN);
    assert(net_dns_build_query(pkt, qlen - 1U, 0x4242U, host253) == 0U);

    /* Reject hostname > 253 bytes (254 bytes: 63.63.63.62) */
    memcpy(host254, host253, 253U);
    host254[253U] = 'b';
    host254[254U] = '\0';
    assert(net_dns_build_query(pkt, sizeof(pkt), 0x4242U, host254) == 0U);
}

static void test_dns_parse_first_a_valid_and_rejected(void)
{
    uint8_t dns[256];
    uint32_t ip = 0x11223344U;
    size_t len;
    size_t pos;
    const uint32_t k_expected = TEST_IP(203, 107, 6, 88);
    const uint32_t k_soma = TEST_IP(64, 71, 145, 22);

    /* Direct compressed A record (0xC0 0x0C) */
    len = build_dns_a_reply(dns, 0x1001U, 0x8180U, "ntp.aliyun.com",
                            k_expected, false);
    assert(net_dns_parse_first_a(dns, len, 0x1001U, &ip));
    assert(ip == k_expected);

    /* CNAME + compressed name pointer (0xC0 0x0C) */
    ip = 0U;
    len = build_dns_a_reply(dns, 0x1002U, 0x8180U, "ice1.somafm.com",
                            k_soma, true);
    assert(net_dns_parse_first_a(dns, len, 0x1002U, &ip));
    assert(ip == k_soma);

    /* Reject NULL / short / mismatched tx_id / QR=0 / RCODE!=0 / TC=1 */
    assert(!net_dns_parse_first_a(NULL, len, 0x1002U, &ip));
    assert(!net_dns_parse_first_a(dns, len, 0x1002U, NULL));
    assert(!net_dns_parse_first_a(dns, 11U, 0x1002U, &ip));
    assert(!net_dns_parse_first_a(dns, len, 0x9999U, &ip));

    len = build_dns_a_reply(dns, 0x1003U, 0x0100U, "ntp.aliyun.com",
                            k_expected, false); /* QR=0 */
    assert(!net_dns_parse_first_a(dns, len, 0x1003U, &ip));

    len = build_dns_a_reply(dns, 0x1004U, 0x8183U, "ntp.aliyun.com",
                            k_expected, false); /* RCODE=3 */
    assert(!net_dns_parse_first_a(dns, len, 0x1004U, &ip));

    len = build_dns_a_reply(dns, 0x1005U, 0x8380U, "ntp.aliyun.com",
                            k_expected, false); /* TC=1 */
    assert(!net_dns_parse_first_a(dns, len, 0x1005U, &ip));

    len = build_dns_a_reply(dns, 0x1006U, 0x8980U, "ntp.aliyun.com",
                            k_expected, false); /* OPCODE=1 */
    assert(!net_dns_parse_first_a(dns, len, 0x1006U, &ip));

    /* Reject 0.0.0.0 and 255.255.255.255 */
    len = build_dns_a_reply(dns, 0x1007U, 0x8180U, "ntp.aliyun.com",
                            0U, false);
    assert(!net_dns_parse_first_a(dns, len, 0x1007U, &ip));

    len = build_dns_a_reply(dns, 0x1008U, 0x8180U, "ntp.aliyun.com",
                            0xFFFFFFFFU, false);
    assert(!net_dns_parse_first_a(dns, len, 0x1008U, &ip));

    /* Skip 0.0.0.0 and 255.255.255.255, take subsequent valid A record */
    memset(dns, 0, sizeof(dns));
    net_put_be16(dns + 0U, 0x1009U);
    net_put_be16(dns + 2U, 0x8180U);
    net_put_be16(dns + 4U, 1U);
    net_put_be16(dns + 6U, 3U);
    pos = NET_DNS_HDR_LEN;
    pos += encode_expected_name(dns + pos, "ice1.somafm.com");
    net_put_be16(dns + pos + 0U, 1U);
    net_put_be16(dns + pos + 2U, 1U);
    pos += 4U;
    /* Answer 1: 0.0.0.0 */
    dns[pos++] = 0xC0U;
    dns[pos++] = 0x0CU;
    net_put_be16(dns + pos + 0U, 1U);
    net_put_be16(dns + pos + 2U, 1U);
    net_put_be32(dns + pos + 4U, 30U);
    net_put_be16(dns + pos + 8U, 4U);
    net_put_be32(dns + pos + 10U, 0U);
    pos += 14U;
    /* Answer 2: 255.255.255.255 */
    dns[pos++] = 0xC0U;
    dns[pos++] = 0x0CU;
    net_put_be16(dns + pos + 0U, 1U);
    net_put_be16(dns + pos + 2U, 1U);
    net_put_be32(dns + pos + 4U, 30U);
    net_put_be16(dns + pos + 8U, 4U);
    net_put_be32(dns + pos + 10U, 0xFFFFFFFFU);
    pos += 14U;
    /* Answer 3: valid A record */
    dns[pos++] = 0xC0U;
    dns[pos++] = 0x0CU;
    net_put_be16(dns + pos + 0U, 1U);
    net_put_be16(dns + pos + 2U, 1U);
    net_put_be32(dns + pos + 4U, 30U);
    net_put_be16(dns + pos + 8U, 4U);
    net_put_be32(dns + pos + 10U, k_soma);
    pos += 14U;
    ip = 0U;
    assert(net_dns_parse_first_a(dns, pos, 0x1009U, &ip));
    assert(ip == k_soma);
}

static void test_dns_parse_malformed_and_cyclic_pointers(void)
{
    uint8_t dns[320];
    uint32_t ip = 0U;
    size_t pos;
    size_t len;
    size_t i;

    /* 1. Self-loop 0xC0 0x0C at offset 12 */
    memset(dns, 0, sizeof(dns));
    net_put_be16(dns + 0U, 0x2001U);
    net_put_be16(dns + 2U, 0x8180U);
    net_put_be16(dns + 4U, 1U);
    net_put_be16(dns + 6U, 1U);
    dns[12U] = 0xC0U;
    dns[13U] = 0x0CU;
    assert(!net_dns_parse_first_a(dns, 18U, 0x2001U, &ip));

    /* 2. 2-node cycle: 12 -> 14 -> 12 */
    memset(dns, 0, sizeof(dns));
    net_put_be16(dns + 0U, 0x2002U);
    net_put_be16(dns + 2U, 0x8180U);
    net_put_be16(dns + 4U, 1U);
    net_put_be16(dns + 6U, 1U);
    dns[12U] = 0xC0U;
    dns[13U] = 0x0EU;
    dns[14U] = 0xC0U;
    dns[15U] = 0x0CU;
    assert(!net_dns_parse_first_a(dns, 20U, 0x2002U, &ip));

    /* 3. Pointer into 12-byte header (0xC0 0x00 and 0xC0 0x0B) */
    dns[12U] = 0xC0U;
    dns[13U] = 0x00U;
    assert(!net_dns_parse_first_a(dns, 20U, 0x2002U, &ip));
    dns[13U] = 0x0BU;
    assert(!net_dns_parse_first_a(dns, 20U, 0x2002U, &ip));

    /* 4. Truncated 1-byte pointer (0xC0 at EOF) */
    dns[12U] = 0xC0U;
    assert(!net_dns_parse_first_a(dns, 13U, 0x2002U, &ip));

    /* 5. Pointer past EOF */
    dns[12U] = 0xC3U;
    dns[13U] = 0xFFU;
    assert(!net_dns_parse_first_a(dns, 20U, 0x2002U, &ip));

    /* 6. Reserved label bits 0x40 and 0x80 */
    dns[12U] = 0x40U;
    dns[13U] = 0x00U;
    assert(!net_dns_parse_first_a(dns, 20U, 0x2002U, &ip));
    dns[12U] = 0x80U;
    assert(!net_dns_parse_first_a(dns, 20U, 0x2002U, &ip));

    /* 7. Truncated RR RDLENGTH */
    len = build_dns_a_reply(dns, 0x2003U, 0x8180U, "ice1.somafm.com",
                            TEST_IP(1, 2, 3, 4), false);
    assert(!net_dns_parse_first_a(dns, len - 1U, 0x2003U, &ip));
    assert(!net_dns_parse_first_a(dns, len - 5U, 0x2003U, &ip));

    /* 8. > 16 pointer hops rejected */
    memset(dns, 0, sizeof(dns));
    net_put_be16(dns + 0U, 0x2004U);
    net_put_be16(dns + 2U, 0x8180U);
    net_put_be16(dns + 4U, 1U);
    net_put_be16(dns + 6U, 1U);
    for (i = 0U; i < 17U; i++) {
        size_t off = 12U + (i * 2U);
        size_t target = off + 2U;
        dns[off] = 0xC0U;
        dns[off + 1U] = (uint8_t)target;
    }
    pos = 12U + (17U * 2U);
    dns[pos++] = 0U;
    net_put_be16(dns + pos + 0U, 1U);
    net_put_be16(dns + pos + 2U, 1U);
    pos += 4U;
    dns[pos++] = 0xC0U;
    dns[pos++] = (uint8_t)(12U + (17U * 2U));
    net_put_be16(dns + pos + 0U, 1U);
    net_put_be16(dns + pos + 2U, 1U);
    net_put_be32(dns + pos + 4U, 60U);
    net_put_be16(dns + pos + 8U, 4U);
    net_put_be32(dns + pos + 10U, TEST_IP(1, 2, 3, 4));
    pos += 14U;
    assert(!net_dns_parse_first_a(dns, pos, 0x2004U, &ip));

    /* 9. > 128 labels rejected */
    memset(dns, 0, sizeof(dns));
    net_put_be16(dns + 0U, 0x2005U);
    net_put_be16(dns + 2U, 0x8180U);
    net_put_be16(dns + 4U, 1U);
    net_put_be16(dns + 6U, 1U);
    pos = 12U;
    for (i = 0U; i < 129U; i++) {
        dns[pos++] = 1U;
        dns[pos++] = 'a';
    }
    dns[pos++] = 0U;
    net_put_be16(dns + pos + 0U, 1U);
    net_put_be16(dns + pos + 2U, 1U);
    pos += 4U;
    dns[pos++] = 0xC0U;
    dns[pos++] = 0x0CU;
    net_put_be16(dns + pos + 0U, 1U);
    net_put_be16(dns + pos + 2U, 1U);
    net_put_be32(dns + pos + 4U, 60U);
    net_put_be16(dns + pos + 8U, 4U);
    net_put_be32(dns + pos + 10U, TEST_IP(1, 2, 3, 4));
    pos += 14U;
    assert(!net_dns_parse_first_a(dns, pos, 0x2005U, &ip));
}

static void test_dns_parse_ipv4_literal(void)
{
    uint32_t ip = 0xCAFEBABEU;

    assert(net_dns_parse_ipv4_literal("0.0.0.0", &ip));
    assert(ip == 0U);

    assert(net_dns_parse_ipv4_literal("192.168.31.208", &ip));
    assert(ip == TEST_IP(192, 168, 31, 208));

    assert(net_dns_parse_ipv4_literal("203.107.6.88", &ip));
    assert(ip == TEST_IP(203, 107, 6, 88));

    assert(net_dns_parse_ipv4_literal("255.255.255.255", &ip));
    assert(ip == 0xFFFFFFFFU);

    /* Reject malformed inputs */
    ip = 0x12345678U;
    assert(!net_dns_parse_ipv4_literal(NULL, &ip));
    assert(!net_dns_parse_ipv4_literal("1.2.3.4", NULL));
    assert(!net_dns_parse_ipv4_literal("01.2.3.4", &ip));
    assert(!net_dns_parse_ipv4_literal("1.02.3.4", &ip));
    assert(!net_dns_parse_ipv4_literal("1.2.3.00", &ip));
    assert(!net_dns_parse_ipv4_literal("256.1.1.1", &ip));
    assert(!net_dns_parse_ipv4_literal("1.2.3.999", &ip));
    assert(!net_dns_parse_ipv4_literal("1.2.3", &ip));
    assert(!net_dns_parse_ipv4_literal("1.2.3.4.5", &ip));
    assert(!net_dns_parse_ipv4_literal("1.2.3.4:80", &ip));
    assert(!net_dns_parse_ipv4_literal("", &ip));
    assert(!net_dns_parse_ipv4_literal("1.2.3.4 ", &ip));
    assert(!net_dns_parse_ipv4_literal(" 1.2.3.4", &ip));
    assert(!net_dns_parse_ipv4_literal("1.2.3.", &ip));
    assert(!net_dns_parse_ipv4_literal(".1.2.3", &ip));
    assert(!net_dns_parse_ipv4_literal("1..2.3", &ip));
    assert(!net_dns_parse_ipv4_literal("1.2.3.a", &ip));
    assert(!net_dns_parse_ipv4_literal("+1.2.3.4", &ip));
    assert(ip == 0x12345678U);
}

int main(void)
{
    test_dns_build_query_valid_and_bounds();
    test_dns_parse_first_a_valid_and_rejected();
    test_dns_parse_malformed_and_cyclic_pointers();
    test_dns_parse_ipv4_literal();
    puts("PASS: net_dns verified");
    return 0;
}
