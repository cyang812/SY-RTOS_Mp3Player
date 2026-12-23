#ifndef NET_SNTP_H
#define NET_SNTP_H

#include <stdbool.h>
#include <stdint.h>

#include "net_core.h"

#define NET_SNTP_CLIENT_PORT 49152U
#define NET_DNS_CLIENT_PORT  49153U
#define NET_SNTP_SERVER_PORT 123U
#define NET_DNS_SERVER_PORT  53U

typedef enum {
    NET_SNTP_IDLE = 0,
    NET_SNTP_DNS_QUERY,
    NET_SNTP_QUERYING,
    NET_SNTP_SYNCED,
    NET_SNTP_BACKOFF
} NetSntpState;

typedef void (*NetSntpSyncFn)(void *ctx, uint32_t utc_epoch, uint32_t server_ip);

typedef struct {
    NetCore *core;
    NetSntpSyncFn on_sync;
    void *ctx;
    NetSntpState state;
    bool link_up;
    bool bound;
    bool manual_hold;
    uint8_t step;
    uint8_t retries;
    uint16_t dns_tx_id;
    uint32_t seed;
    uint32_t seq;
    uint32_t custom_ntp_ip;
    uint32_t dhcp_ntp_ip;
    uint32_t dhcp_dns_ip;
    uint32_t active_server_ip;
    uint32_t last_server_ip;
    uint32_t last_tx_ms;
    uint32_t last_sync_ms;
    uint32_t backoff_start_ms;
    uint8_t tx_nonce[8];
} NetSntp;

void net_sntp_init(NetSntp *sntp, NetCore *core, uint32_t seed,
                   NetSntpSyncFn on_sync, void *ctx);
void net_sntp_set_servers(NetSntp *sntp, uint32_t custom_ntp_ip,
                          uint32_t dhcp_ntp_ip, uint32_t dhcp_dns_ip);
void net_sntp_set_manual_hold(NetSntp *sntp, bool hold);
void net_sntp_on_network(NetSntp *sntp, bool bound, bool link_up,
                         uint32_t now_ms);
void net_sntp_request_sync(NetSntp *sntp, uint32_t now_ms);
void net_sntp_tick(NetSntp *sntp, uint32_t now_ms);
NetSntpState net_sntp_state(const NetSntp *sntp);
const char *net_sntp_state_name(NetSntpState state);
uint32_t net_sntp_last_server_ip(const NetSntp *sntp);

#endif /* NET_SNTP_H */
