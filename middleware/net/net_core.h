#ifndef NET_CORE_H
#define NET_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NET_ETH_MTU                1500U
#define NET_FRAME_MAX              1518U
#define NET_ETH_HDR_LEN            14U
#define NET_ETH_MIN_FRAME          60U
#define NET_ETH_TYPE_IPV4          0x0800U
#define NET_ETH_TYPE_ARP           0x0806U

#define NET_ARP_CACHE_SIZE         8U
#define NET_ARP_TTL_MS             60000U
#define NET_ARP_PENDING_TIMEOUT_MS 3000U
#define NET_ARP_PKT_LEN            28U

#define NET_IPV4_HDR_LEN           20U
#define NET_UDP_HDR_LEN            8U
#define NET_UDP_MAX_HANDLERS       6U

#define NET_IP_PROTO_ICMP          1U
#define NET_IP_PROTO_TCP           6U
#define NET_IP_PROTO_UDP           17U

typedef bool (*NetTxFrameFn)(void *ctx, const uint8_t *frame, size_t len);

typedef void (*NetUdpHandlerFn)(void *ctx, uint32_t src_ip, uint16_t src_port,
                                uint32_t dst_ip, uint16_t dst_port,
                                const uint8_t *payload, size_t len,
                                uint32_t now_ms);

typedef void (*NetTcpHandlerFn)(void *ctx, uint32_t src_ip, uint32_t dst_ip,
                                const uint8_t *seg, size_t len,
                                uint32_t now_ms);

typedef struct {
    uint8_t mac[6];
    uint32_t ip;
    uint32_t mask;
    uint32_t gw;
    NetTxFrameFn tx_fn;
    void *tx_ctx;
} NetCoreConfig;

typedef struct {
    uint32_t rx_frames;
    uint32_t tx_frames;
    uint32_t rx_arp;
    uint32_t rx_ipv4;
    uint32_t rx_icmp;
    uint32_t rx_udp;
    uint32_t rx_tcp;
    uint32_t rx_drop;
    uint32_t rx_bad_csum;
    uint32_t rx_frag_drop;
    uint32_t tx_drop;
    uint32_t tx_arp_queued;
    uint32_t tx_arp_timeout;
} NetCoreStats;

typedef struct {
    uint32_t ip;
    uint8_t mac[6];
    uint32_t timestamp_ms;
    bool valid;
} NetArpEntry;

typedef struct {
    uint16_t port;
    NetUdpHandlerFn fn;
    void *ctx;
    bool active;
} NetUdpBinding;

typedef struct {
    bool valid;
    uint32_t next_hop_ip;
    uint32_t queued_ms;
    uint16_t frame_len;
    uint8_t frame[NET_FRAME_MAX];
} NetPendingTx;

typedef struct {
    uint8_t mac[6];
    uint32_t ip;
    uint32_t mask;
    uint32_t gw;
    bool link_up;
    uint16_t ip_id;
    NetTxFrameFn tx_fn;
    void *tx_ctx;
    NetArpEntry arp_cache[NET_ARP_CACHE_SIZE];
    NetUdpBinding udp_handlers[NET_UDP_MAX_HANDLERS];
    NetTcpHandlerFn tcp_handler;
    void *tcp_ctx;
    NetPendingTx pending_tx;
    uint8_t tx_scratch[NET_FRAME_MAX];
    NetCoreStats stats;
} NetCore;

uint16_t net_be16(const uint8_t *p);
void net_put_be16(uint8_t *p, uint16_t v);
uint32_t net_be32(const uint8_t *p);
void net_put_be32(uint8_t *p, uint32_t v);

uint32_t net_checksum_add(uint32_t acc, const uint8_t *data, size_t len);
uint16_t net_checksum_finish(uint32_t acc);
uint16_t net_ipv4_checksum(const uint8_t *hdr, size_t len);
uint16_t net_transport_checksum(uint32_t src_ip, uint32_t dst_ip, uint8_t proto,
                                const uint8_t *seg, size_t len);

void net_core_init(NetCore *core, const uint8_t mac[6],
                   NetTxFrameFn tx_fn, void *tx_ctx);
void net_core_set_link(NetCore *core, bool up);
void net_core_set_ipv4(NetCore *core, uint32_t ip, uint32_t mask, uint32_t gw);
bool net_core_register_udp(NetCore *core, uint16_t port,
                           NetUdpHandlerFn fn, void *ctx);
void net_core_set_tcp_handler(NetCore *core, NetTcpHandlerFn fn, void *ctx);
void net_core_rx_frame(NetCore *core, const uint8_t *frame, size_t len,
                       uint32_t now_ms);
bool net_core_send_ip(NetCore *core, uint32_t dst_ip, uint8_t proto,
                      const uint8_t *payload, size_t len, uint32_t now_ms);
bool net_core_send_udp(NetCore *core, uint32_t dst_ip, uint16_t src_port,
                       uint16_t dst_port, const uint8_t *payload, size_t len,
                       uint32_t now_ms);
bool net_core_send_arp_probe(NetCore *core, uint32_t target_ip);
bool net_core_send_arp_announce(NetCore *core);
void net_core_tick(NetCore *core, uint32_t now_ms);

#endif /* NET_CORE_H */
