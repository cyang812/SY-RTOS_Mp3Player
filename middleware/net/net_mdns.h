#ifndef NET_MDNS_H
#define NET_MDNS_H

#include <stdint.h>

#include "net_core.h"

#define NET_MDNS_PORT                 5353U
#define NET_MDNS_MCAST_IP             0xE00000FBU /* 224.0.0.251 */
#define NET_MDNS_TTL_S                120U
#define NET_MDNS_ANNOUNCE_INTERVAL_MS 1000U
#define NET_MDNS_MAX_HOSTNAME         63U

typedef struct {
    NetCore *core;
    char hostname[NET_MDNS_MAX_HOSTNAME + 1U];
    uint8_t hostname_len;
    uint8_t announce_remaining;
    uint32_t last_announce_ms;
    uint32_t queries_rx;
    uint32_t responses_tx;
    uint32_t malformed_rx;
} NetMdns;

void net_mdns_init(NetMdns *mdns, NetCore *core, const char *hostname);
void net_mdns_announce(NetMdns *mdns, uint32_t now_ms);
void net_mdns_tick(NetMdns *mdns, uint32_t now_ms);

#endif /* NET_MDNS_H */
