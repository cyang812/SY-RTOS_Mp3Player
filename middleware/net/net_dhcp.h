#ifndef NET_DHCP_H
#define NET_DHCP_H

#include <stdbool.h>
#include <stdint.h>

#include "net_core.h"

#define NET_DHCP_CLIENT_PORT          68U
#define NET_DHCP_SERVER_PORT          67U
#define NET_DHCP_MAGIC_COOKIE         0x63825363U
#define NET_DHCP_PKT_LEN              300U

#define NET_DHCP_RETRY_MS             3000U
#define NET_DHCP_MAX_DISCOVER_RETRIES 3U
#define NET_DHCP_MAX_REQUEST_RETRIES  3U
#define NET_DHCP_LL_DISCOVER_MS       30000U
#define NET_DHCP_DEFAULT_LEASE_S      3600U
#define NET_DHCP_LL_MASK              0xFFFF0000U

typedef enum {
    NET_DHCP_IDLE = 0,
    NET_DHCP_SELECTING,
    NET_DHCP_REQUESTING,
    NET_DHCP_BOUND,
    NET_DHCP_RENEWING,
    NET_DHCP_LINKLOCAL
} NetDhcpState;

typedef void (*NetIpChangedFn)(void *ctx, uint32_t ip, uint32_t mask,
                               uint32_t gw, NetDhcpState state);

typedef struct {
    NetCore *core;
    NetIpChangedFn on_change;
    void *ctx;
    NetDhcpState state;
    bool link_up;
    bool ll_active;
    bool infinite_lease;
    uint32_t seed;
    uint32_t xid;
    uint32_t xid_seq;
    uint32_t ip;
    uint32_t mask;
    uint32_t gw;
    uint32_t dns_ip;
    uint32_t ntp_ip;
    uint32_t ll_ip;
    uint32_t offered_ip;
    uint32_t server_id;
    uint32_t lease_s;
    uint32_t lease_start_ms;
    uint32_t t1_ms;
    uint32_t t2_ms;
    uint32_t lease_ms;
    uint32_t last_tx_ms;
    uint8_t retries;
    uint8_t tx_buf[NET_DHCP_PKT_LEN];
} NetDhcp;

void net_dhcp_init(NetDhcp *dhcp, NetCore *core, uint32_t seed,
                   NetIpChangedFn on_change, void *ctx);
void net_dhcp_on_link(NetDhcp *dhcp, bool up, uint32_t now_ms);
void net_dhcp_tick(NetDhcp *dhcp, uint32_t now_ms);
NetDhcpState net_dhcp_state(const NetDhcp *dhcp);
uint32_t net_dhcp_dns_ip(const NetDhcp *dhcp);
uint32_t net_dhcp_ntp_ip(const NetDhcp *dhcp);

#endif /* NET_DHCP_H */
