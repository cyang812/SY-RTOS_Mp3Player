#ifndef NET_DNS_H
#define NET_DNS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifndef NET_DNS_SERVER_PORT
#define NET_DNS_SERVER_PORT 53U
#endif

#define NET_DNS_HDR_LEN       12U
#define NET_DNS_QUERY_MAX_LEN 288U

size_t net_dns_build_query(uint8_t *out, size_t cap, uint16_t tx_id,
                           const char *hostname);
bool net_dns_parse_first_a(const uint8_t *pkt, size_t len, uint16_t expected_id,
                           uint32_t *ip_out);
bool net_dns_parse_ipv4_literal(const char *str, uint32_t *ip_out);

#endif /* NET_DNS_H */
