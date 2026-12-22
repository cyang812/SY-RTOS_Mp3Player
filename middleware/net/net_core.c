#include "net_core.h"

#include <string.h>

#define NET_ARP_HTYPE_ETH    1U
#define NET_ARP_OPER_REQUEST 1U
#define NET_ARP_OPER_REPLY   2U

#define NET_ICMP_TYPE_REPLY  0U
#define NET_ICMP_TYPE_ECHO   8U
#define NET_ICMP_MIN_LEN     8U

#define NET_IPV4_DEFAULT_TTL   64U
#define NET_IPV4_LL_MCAST_TTL  255U
#define NET_IPV4_FRAG_MASK     0x3FFFU
#define NET_IPV4_BCAST_IP      0xFFFFFFFFU
#define NET_IPV4_MCAST_MASK    0xF0000000U
#define NET_IPV4_MCAST_VAL     0xE0000000U
#define NET_IPV4_LL_MCAST_MASK 0xFFFFFF00U
#define NET_IPV4_LL_MCAST_VAL  0xE0000000U

static const uint8_t k_eth_bcast_mac[6] = {
    0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU
};
static const uint8_t k_eth_zero_mac[6] = {
    0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U
};

uint16_t net_be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

void net_put_be16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)((v >> 8) & 0xFFU);
    p[1] = (uint8_t)(v & 0xFFU);
}

uint32_t net_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) |
           ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) |
           (uint32_t)p[3];
}

void net_put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)((v >> 24) & 0xFFU);
    p[1] = (uint8_t)((v >> 16) & 0xFFU);
    p[2] = (uint8_t)((v >> 8) & 0xFFU);
    p[3] = (uint8_t)(v & 0xFFU);
}

uint32_t net_checksum_add(uint32_t acc, const uint8_t *data, size_t len)
{
    size_t i = 0U;

    if (data == NULL || len == 0U) {
        return acc;
    }

    while (len >= 2U) {
        acc += ((uint32_t)data[i] << 8) | (uint32_t)data[i + 1U];
        i += 2U;
        len -= 2U;
    }
    if (len == 1U) {
        acc += ((uint32_t)data[i] << 8);
    }
    return acc;
}

uint16_t net_checksum_finish(uint32_t acc)
{
    while ((acc >> 16) != 0U) {
        acc = (acc & 0xFFFFU) + (acc >> 16);
    }
    return (uint16_t)(~acc & 0xFFFFU);
}

uint16_t net_ipv4_checksum(const uint8_t *hdr, size_t len)
{
    return net_checksum_finish(net_checksum_add(0U, hdr, len));
}

uint16_t net_transport_checksum(uint32_t src_ip, uint32_t dst_ip, uint8_t proto,
                                const uint8_t *seg, size_t len)
{
    uint8_t pseudo[12];
    uint32_t acc = 0U;

    if ((seg == NULL && len > 0U) || len > 0xFFFFU) {
        return 0U;
    }

    net_put_be32(pseudo + 0U, src_ip);
    net_put_be32(pseudo + 4U, dst_ip);
    pseudo[8U] = 0U;
    pseudo[9U] = proto;
    net_put_be16(pseudo + 10U, (uint16_t)len);

    acc = net_checksum_add(acc, pseudo, sizeof(pseudo));
    acc = net_checksum_add(acc, seg, len);
    return net_checksum_finish(acc);
}

static bool is_multicast_ip(uint32_t ip)
{
    return (ip & NET_IPV4_MCAST_MASK) == NET_IPV4_MCAST_VAL;
}

static bool is_broadcast_ip(const NetCore *core, uint32_t ip)
{
    if (ip == NET_IPV4_BCAST_IP) {
        return true;
    }
    if (core->ip != 0U && core->mask != 0U && core->mask != NET_IPV4_BCAST_IP) {
        if (ip == (core->ip | ~core->mask)) {
            return true;
        }
    }
    return false;
}

static void write_eth_header(uint8_t *frame, const uint8_t dst_mac[6],
                             const uint8_t src_mac[6], uint16_t eth_type)
{
    memcpy(frame + 0U, dst_mac, 6U);
    memcpy(frame + 6U, src_mac, 6U);
    net_put_be16(frame + 12U, eth_type);
}

static void write_ipv4_header(uint8_t *ip_hdr, uint16_t total_len, uint16_t id,
                              uint8_t proto, uint32_t src_ip, uint32_t dst_ip)
{
    uint16_t csum;
    uint8_t ttl = ((dst_ip & NET_IPV4_LL_MCAST_MASK) == NET_IPV4_LL_MCAST_VAL)
                  ? NET_IPV4_LL_MCAST_TTL
                  : NET_IPV4_DEFAULT_TTL;

    ip_hdr[0U] = 0x45U;
    ip_hdr[1U] = 0U;
    net_put_be16(ip_hdr + 2U, total_len);
    net_put_be16(ip_hdr + 4U, id);
    net_put_be16(ip_hdr + 6U, 0U);
    ip_hdr[8U] = ttl;
    ip_hdr[9U] = proto;
    net_put_be16(ip_hdr + 10U, 0U);
    net_put_be32(ip_hdr + 12U, src_ip);
    net_put_be32(ip_hdr + 16U, dst_ip);
    csum = net_ipv4_checksum(ip_hdr, NET_IPV4_HDR_LEN);
    net_put_be16(ip_hdr + 10U, csum);
}

static bool emit_frame(NetCore *core, const uint8_t *frame, size_t len)
{
    bool ok;

    if (!core->link_up || core->tx_fn == NULL) {
        core->stats.tx_drop++;
        return false;
    }

    ok = core->tx_fn(core->tx_ctx, frame, len);
    if (ok) {
        core->stats.tx_frames++;
    } else {
        core->stats.tx_drop++;
    }
    return ok;
}

static bool arp_entry_expired(const NetArpEntry *entry, uint32_t now_ms)
{
    return (uint32_t)(now_ms - entry->timestamp_ms) >= NET_ARP_TTL_MS;
}

static const uint8_t *arp_cache_lookup(NetCore *core, uint32_t ip, uint32_t now_ms)
{
    size_t i;

    for (i = 0U; i < NET_ARP_CACHE_SIZE; i++) {
        NetArpEntry *e = &core->arp_cache[i];
        if (e->valid && e->ip == ip) {
            if (arp_entry_expired(e, now_ms)) {
                e->valid = false;
                return NULL;
            }
            return e->mac;
        }
    }
    return NULL;
}

static void arp_cache_update(NetCore *core, uint32_t ip, const uint8_t mac[6],
                             uint32_t now_ms)
{
    size_t i;
    size_t slot = NET_ARP_CACHE_SIZE;
    uint32_t oldest_age = 0U;
    size_t oldest_idx = 0U;

    if (ip == 0U) {
        return;
    }

    for (i = 0U; i < NET_ARP_CACHE_SIZE; i++) {
        NetArpEntry *e = &core->arp_cache[i];
        if (e->valid && e->ip == ip) {
            memcpy(e->mac, mac, 6U);
            e->timestamp_ms = now_ms;
            return;
        }
        if (!e->valid || arp_entry_expired(e, now_ms)) {
            if (slot == NET_ARP_CACHE_SIZE) {
                slot = i;
            }
        } else {
            uint32_t age = (uint32_t)(now_ms - e->timestamp_ms);
            if (age >= oldest_age) {
                oldest_age = age;
                oldest_idx = i;
            }
        }
    }

    if (slot == NET_ARP_CACHE_SIZE) {
        slot = oldest_idx;
    }

    core->arp_cache[slot].ip = ip;
    memcpy(core->arp_cache[slot].mac, mac, 6U);
    core->arp_cache[slot].timestamp_ms = now_ms;
    core->arp_cache[slot].valid = true;
}

static bool send_arp_packet(NetCore *core, const uint8_t eth_dst[6],
                            uint16_t oper, uint32_t spa,
                            const uint8_t tha[6], uint32_t tpa)
{
    uint8_t *frame;
    uint8_t *arp;

    if (core == NULL || !core->link_up || core->tx_fn == NULL) {
        if (core != NULL) {
            core->stats.tx_drop++;
        }
        return false;
    }

    frame = core->tx_scratch;
    arp = frame + NET_ETH_HDR_LEN;

    memset(frame, 0, NET_ETH_MIN_FRAME);
    write_eth_header(frame, eth_dst, core->mac, NET_ETH_TYPE_ARP);

    net_put_be16(arp + 0U, NET_ARP_HTYPE_ETH);
    net_put_be16(arp + 2U, NET_ETH_TYPE_IPV4);
    arp[4U] = 6U;
    arp[5U] = 4U;
    net_put_be16(arp + 6U, oper);
    memcpy(arp + 8U, core->mac, 6U);
    net_put_be32(arp + 14U, spa);
    memcpy(arp + 18U, tha, 6U);
    net_put_be32(arp + 24U, tpa);

    return emit_frame(core, frame, NET_ETH_MIN_FRAME);
}

static bool send_ip_in_scratch(NetCore *core, uint32_t dst_ip, uint8_t proto,
                               size_t payload_len, uint32_t now_ms)
{
    uint8_t *frame;
    uint8_t dst_mac[6];
    size_t ip_total_len = NET_IPV4_HDR_LEN + payload_len;
    size_t frame_len = NET_ETH_HDR_LEN + ip_total_len;
    uint32_t next_hop;
    const uint8_t *cached_mac;

    if (core == NULL || !core->link_up || core->tx_fn == NULL) {
        if (core != NULL) {
            core->stats.tx_drop++;
        }
        return false;
    }
    if (payload_len > NET_ETH_MTU - NET_IPV4_HDR_LEN) {
        core->stats.tx_drop++;
        return false;
    }

    frame = core->tx_scratch;

    write_ipv4_header(frame + NET_ETH_HDR_LEN, (uint16_t)ip_total_len,
                      core->ip_id++, proto, core->ip, dst_ip);

    if (frame_len < NET_ETH_MIN_FRAME) {
        memset(frame + frame_len, 0, NET_ETH_MIN_FRAME - frame_len);
        frame_len = NET_ETH_MIN_FRAME;
    }

    if (is_broadcast_ip(core, dst_ip)) {
        memcpy(dst_mac, k_eth_bcast_mac, 6U);
        write_eth_header(frame, dst_mac, core->mac, NET_ETH_TYPE_IPV4);
        return emit_frame(core, frame, frame_len);
    }

    if (is_multicast_ip(dst_ip)) {
        dst_mac[0] = 0x01U;
        dst_mac[1] = 0x00U;
        dst_mac[2] = 0x5EU;
        dst_mac[3] = (uint8_t)((dst_ip >> 16) & 0x7FU);
        dst_mac[4] = (uint8_t)((dst_ip >> 8) & 0xFFU);
        dst_mac[5] = (uint8_t)(dst_ip & 0xFFU);
        write_eth_header(frame, dst_mac, core->mac, NET_ETH_TYPE_IPV4);
        return emit_frame(core, frame, frame_len);
    }

    if (core->mask != 0U && ((dst_ip & core->mask) != (core->ip & core->mask))) {
        if (core->gw == 0U) {
            core->stats.tx_drop++;
            return false;
        }
        next_hop = core->gw;
    } else {
        next_hop = dst_ip;
    }

    cached_mac = arp_cache_lookup(core, next_hop, now_ms);
    if (cached_mac != NULL) {
        write_eth_header(frame, cached_mac, core->mac, NET_ETH_TYPE_IPV4);
        return emit_frame(core, frame, frame_len);
    }

    /* Cold ARP: copy assembled frame into the 1-slot pending buffer before
     * reusing tx_scratch to transmit the ARP Request. */
    if (core->pending_tx.valid) {
        core->stats.tx_drop++;
    }
    write_eth_header(frame, k_eth_zero_mac, core->mac, NET_ETH_TYPE_IPV4);
    memcpy(core->pending_tx.frame, frame, frame_len);
    core->pending_tx.frame_len = (uint16_t)frame_len;
    core->pending_tx.next_hop_ip = next_hop;
    core->pending_tx.queued_ms = now_ms;
    core->pending_tx.valid = true;

    if (!send_arp_packet(core, k_eth_bcast_mac, NET_ARP_OPER_REQUEST,
                         core->ip, k_eth_zero_mac, next_hop)) {
        core->pending_tx.valid = false;
        core->pending_tx.frame_len = 0U;
        return false;
    }
    core->stats.tx_arp_queued++;
    return true;
}

static void handle_arp(NetCore *core, const uint8_t *frame, size_t len,
                       uint32_t now_ms)
{
    const uint8_t *arp;
    uint16_t htype;
    uint16_t ptype;
    uint16_t oper;
    const uint8_t *sha;
    uint32_t spa;
    uint32_t tpa;

    if (len < NET_ETH_HDR_LEN + NET_ARP_PKT_LEN) {
        core->stats.rx_drop++;
        return;
    }
    core->stats.rx_arp++;

    arp = frame + NET_ETH_HDR_LEN;
    htype = net_be16(arp + 0U);
    ptype = net_be16(arp + 2U);
    if (htype != NET_ARP_HTYPE_ETH || ptype != NET_ETH_TYPE_IPV4 ||
        arp[4U] != 6U || arp[5U] != 4U) {
        core->stats.rx_drop++;
        return;
    }

    oper = net_be16(arp + 6U);
    sha = arp + 8U;
    spa = net_be32(arp + 14U);
    tpa = net_be32(arp + 24U);

    if (memcmp(sha, core->mac, 6U) == 0) {
        return;
    }

    if (oper == NET_ARP_OPER_REQUEST) {
        if (core->ip != 0U && tpa == core->ip) {
            if (spa != 0U) {
                arp_cache_update(core, spa, sha, now_ms);
            }
            (void)send_arp_packet(core, sha, NET_ARP_OPER_REPLY,
                                  core->ip, sha, spa);
        }
    } else if (oper == NET_ARP_OPER_REPLY) {
        bool matches_pending = core->pending_tx.valid &&
                               core->pending_tx.next_hop_ip == spa;
        bool known_peer = arp_cache_lookup(core, spa, now_ms) != NULL;
        bool addressed_to_us = core->ip != 0U && tpa == core->ip;

        if (spa != 0U && (addressed_to_us || matches_pending || known_peer)) {
            arp_cache_update(core, spa, sha, now_ms);
            if (matches_pending) {
                uint16_t pending_len = core->pending_tx.frame_len;
                memcpy(core->pending_tx.frame + 0U, sha, 6U);
                core->pending_tx.valid = false;
                core->pending_tx.frame_len = 0U;
                (void)emit_frame(core, core->pending_tx.frame, pending_len);
            }
        }
    }
}

static void send_icmp_echo_reply(NetCore *core, const uint8_t dst_mac[6],
                                 uint32_t dst_ip, const uint8_t *req,
                                 size_t icmp_len)
{
    uint8_t *frame = core->tx_scratch;
    uint8_t *reply = frame + NET_ETH_HDR_LEN + NET_IPV4_HDR_LEN;
    size_t ip_total_len = NET_IPV4_HDR_LEN + icmp_len;
    size_t frame_len = NET_ETH_HDR_LEN + ip_total_len;
    uint16_t csum;

    if (frame_len > NET_FRAME_MAX) {
        core->stats.tx_drop++;
        return;
    }

    write_eth_header(frame, dst_mac, core->mac, NET_ETH_TYPE_IPV4);
    write_ipv4_header(frame + NET_ETH_HDR_LEN, (uint16_t)ip_total_len,
                      core->ip_id++, NET_IP_PROTO_ICMP, core->ip, dst_ip);

    memmove(reply, req, icmp_len);
    reply[0U] = NET_ICMP_TYPE_REPLY;
    reply[1U] = 0U;
    net_put_be16(reply + 2U, 0U);
    csum = net_ipv4_checksum(reply, icmp_len);
    net_put_be16(reply + 2U, csum);

    if (frame_len < NET_ETH_MIN_FRAME) {
        memset(frame + frame_len, 0, NET_ETH_MIN_FRAME - frame_len);
        frame_len = NET_ETH_MIN_FRAME;
    }

    (void)emit_frame(core, frame, frame_len);
}

static void handle_icmp(NetCore *core, const uint8_t eth_src[6],
                        uint32_t src_ip, bool is_ours,
                        const uint8_t *payload, size_t len)
{
    if (!is_ours) {
        return;
    }
    if (len < NET_ICMP_MIN_LEN) {
        core->stats.rx_drop++;
        return;
    }
    if (net_ipv4_checksum(payload, len) != 0U) {
        core->stats.rx_bad_csum++;
        core->stats.rx_drop++;
        return;
    }

    core->stats.rx_icmp++;
    if (payload[0U] == NET_ICMP_TYPE_ECHO && payload[1U] == 0U) {
        send_icmp_echo_reply(core, eth_src, src_ip, payload, len);
    }
}

static void handle_udp(NetCore *core, uint32_t src_ip, uint32_t dst_ip,
                       const uint8_t *payload, size_t len, uint32_t now_ms)
{
    uint16_t src_port;
    uint16_t dst_port;
    uint16_t udp_len;
    uint16_t udp_csum;
    size_t i;

    if (len < NET_UDP_HDR_LEN) {
        core->stats.rx_drop++;
        return;
    }

    src_port = net_be16(payload + 0U);
    dst_port = net_be16(payload + 2U);
    udp_len = net_be16(payload + 4U);
    udp_csum = net_be16(payload + 6U);

    if (udp_len < NET_UDP_HDR_LEN || udp_len > len) {
        core->stats.rx_drop++;
        return;
    }
    if (udp_csum != 0U &&
        net_transport_checksum(src_ip, dst_ip, NET_IP_PROTO_UDP,
                               payload, udp_len) != 0U) {
        core->stats.rx_bad_csum++;
        core->stats.rx_drop++;
        return;
    }

    core->stats.rx_udp++;
    for (i = 0U; i < NET_UDP_MAX_HANDLERS; i++) {
        NetUdpBinding *b = &core->udp_handlers[i];
        if (b->active && b->port == dst_port && b->fn != NULL) {
            b->fn(b->ctx, src_ip, src_port, dst_ip, dst_port,
                  payload + NET_UDP_HDR_LEN, udp_len - NET_UDP_HDR_LEN, now_ms);
            return;
        }
    }
}

static void handle_ipv4(NetCore *core, const uint8_t *frame, size_t len,
                        uint32_t now_ms)
{
    const uint8_t *ip;
    uint8_t version;
    size_t ihl;
    uint16_t total_len;
    uint16_t flags_frag;
    uint8_t proto;
    uint32_t src_ip;
    uint32_t dst_ip;
    const uint8_t *payload;
    size_t payload_len;
    bool is_ours;
    bool is_bcast;
    bool is_mcast;
    bool is_dhcp_prebind;

    if (len < NET_ETH_HDR_LEN + NET_IPV4_HDR_LEN) {
        core->stats.rx_drop++;
        return;
    }
    core->stats.rx_ipv4++;

    ip = frame + NET_ETH_HDR_LEN;
    version = (uint8_t)((ip[0U] >> 4) & 0x0FU);
    ihl = (size_t)(ip[0U] & 0x0FU) * 4U;
    if (version != 4U || ihl < NET_IPV4_HDR_LEN ||
        ihl > len - NET_ETH_HDR_LEN) {
        core->stats.rx_drop++;
        return;
    }

    total_len = net_be16(ip + 2U);
    if (total_len < ihl || total_len > len - NET_ETH_HDR_LEN) {
        core->stats.rx_drop++;
        return;
    }

    if (net_ipv4_checksum(ip, ihl) != 0U) {
        core->stats.rx_bad_csum++;
        core->stats.rx_drop++;
        return;
    }

    flags_frag = net_be16(ip + 6U);
    if ((flags_frag & NET_IPV4_FRAG_MASK) != 0U) {
        core->stats.rx_frag_drop++;
        core->stats.rx_drop++;
        return;
    }

    proto = ip[9U];
    src_ip = net_be32(ip + 12U);
    dst_ip = net_be32(ip + 16U);
    payload = ip + ihl;
    payload_len = total_len - ihl;

    is_ours = (core->ip != 0U && dst_ip == core->ip);
    is_bcast = is_broadcast_ip(core, dst_ip);
    is_mcast = is_multicast_ip(dst_ip);
    is_dhcp_prebind = (core->ip == 0U && proto == NET_IP_PROTO_UDP &&
                       memcmp(frame + 0U, core->mac, 6U) == 0);

    if (!is_ours && !is_bcast && !is_mcast && !is_dhcp_prebind) {
        core->stats.rx_drop++;
        return;
    }

    if (proto == NET_IP_PROTO_ICMP) {
        handle_icmp(core, frame + 6U, src_ip, is_ours, payload, payload_len);
    } else if (proto == NET_IP_PROTO_UDP) {
        handle_udp(core, src_ip, dst_ip, payload, payload_len, now_ms);
    } else if (proto == NET_IP_PROTO_TCP) {
        if (!is_ours) {
            core->stats.rx_drop++;
            return;
        }
        core->stats.rx_tcp++;
        if (core->tcp_handler != NULL) {
            core->tcp_handler(core->tcp_ctx, src_ip, dst_ip,
                              payload, payload_len, now_ms);
        }
    } else {
        core->stats.rx_drop++;
    }
}

void net_core_init(NetCore *core, const uint8_t mac[6],
                   NetTxFrameFn tx_fn, void *tx_ctx)
{
    if (core == NULL) {
        return;
    }
    memset(core, 0, sizeof(*core));
    if (mac != NULL) {
        memcpy(core->mac, mac, 6U);
    }
    core->tx_fn = tx_fn;
    core->tx_ctx = tx_ctx;
}

void net_core_set_link(NetCore *core, bool up)
{
    if (core == NULL) {
        return;
    }
    core->link_up = up;
    if (!up) {
        memset(core->arp_cache, 0, sizeof(core->arp_cache));
        core->pending_tx.valid = false;
        core->pending_tx.frame_len = 0U;
    }
}

void net_core_set_ipv4(NetCore *core, uint32_t ip, uint32_t mask, uint32_t gw)
{
    if (core == NULL) {
        return;
    }
    core->ip = ip;
    core->mask = mask;
    core->gw = gw;
}

bool net_core_register_udp(NetCore *core, uint16_t port,
                           NetUdpHandlerFn fn, void *ctx)
{
    size_t i;
    size_t free_slot = NET_UDP_MAX_HANDLERS;

    if (core == NULL || fn == NULL || port == 0U) {
        return false;
    }

    for (i = 0U; i < NET_UDP_MAX_HANDLERS; i++) {
        NetUdpBinding *b = &core->udp_handlers[i];
        if (b->active && b->port == port) {
            b->fn = fn;
            b->ctx = ctx;
            return true;
        }
        if (!b->active && free_slot == NET_UDP_MAX_HANDLERS) {
            free_slot = i;
        }
    }

    if (free_slot == NET_UDP_MAX_HANDLERS) {
        return false;
    }

    core->udp_handlers[free_slot].port = port;
    core->udp_handlers[free_slot].fn = fn;
    core->udp_handlers[free_slot].ctx = ctx;
    core->udp_handlers[free_slot].active = true;
    return true;
}

void net_core_set_tcp_handler(NetCore *core, NetTcpHandlerFn fn, void *ctx)
{
    if (core == NULL) {
        return;
    }
    core->tcp_handler = fn;
    core->tcp_ctx = ctx;
}

void net_core_rx_frame(NetCore *core, const uint8_t *frame, size_t len,
                       uint32_t now_ms)
{
    uint16_t eth_type;

    if (core == NULL) {
        return;
    }
    if (!core->link_up || frame == NULL ||
        len < NET_ETH_HDR_LEN || len > NET_FRAME_MAX) {
        core->stats.rx_drop++;
        return;
    }

    core->stats.rx_frames++;
    eth_type = net_be16(frame + 12U);
    if (eth_type == NET_ETH_TYPE_ARP) {
        handle_arp(core, frame, len, now_ms);
    } else if (eth_type == NET_ETH_TYPE_IPV4) {
        handle_ipv4(core, frame, len, now_ms);
    } else {
        core->stats.rx_drop++;
    }
}

bool net_core_send_ip(NetCore *core, uint32_t dst_ip, uint8_t proto,
                      const uint8_t *payload, size_t len, uint32_t now_ms)
{
    if (core == NULL || (payload == NULL && len > 0U) ||
        len > NET_ETH_MTU - NET_IPV4_HDR_LEN) {
        if (core != NULL) {
            core->stats.tx_drop++;
        }
        return false;
    }

    if (len > 0U) {
        memmove(core->tx_scratch + NET_ETH_HDR_LEN + NET_IPV4_HDR_LEN,
                payload, len);
    }
    return send_ip_in_scratch(core, dst_ip, proto, len, now_ms);
}

bool net_core_send_udp(NetCore *core, uint32_t dst_ip, uint16_t src_port,
                       uint16_t dst_port, const uint8_t *payload, size_t len,
                       uint32_t now_ms)
{
    uint8_t *udp;
    size_t udp_len;
    uint16_t csum;

    if (core == NULL || (payload == NULL && len > 0U) ||
        len > NET_ETH_MTU - NET_IPV4_HDR_LEN - NET_UDP_HDR_LEN) {
        if (core != NULL) {
            core->stats.tx_drop++;
        }
        return false;
    }

    udp = core->tx_scratch + NET_ETH_HDR_LEN + NET_IPV4_HDR_LEN;
    udp_len = NET_UDP_HDR_LEN + len;

    net_put_be16(udp + 0U, src_port);
    net_put_be16(udp + 2U, dst_port);
    net_put_be16(udp + 4U, (uint16_t)udp_len);
    net_put_be16(udp + 6U, 0U);
    if (len > 0U) {
        memmove(udp + NET_UDP_HDR_LEN, payload, len);
    }

    csum = net_transport_checksum(core->ip, dst_ip, NET_IP_PROTO_UDP,
                                  udp, udp_len);
    if (csum == 0U) {
        csum = 0xFFFFU;
    }
    net_put_be16(udp + 6U, csum);

    return send_ip_in_scratch(core, dst_ip, NET_IP_PROTO_UDP, udp_len, now_ms);
}

bool net_core_send_arp_probe(NetCore *core, uint32_t target_ip)
{
    return send_arp_packet(core, k_eth_bcast_mac, NET_ARP_OPER_REQUEST,
                           0U, k_eth_zero_mac, target_ip);
}

bool net_core_send_arp_announce(NetCore *core)
{
    if (core == NULL || core->ip == 0U) {
        return false;
    }
    return send_arp_packet(core, k_eth_bcast_mac, NET_ARP_OPER_REQUEST,
                           core->ip, k_eth_zero_mac, core->ip);
}

void net_core_tick(NetCore *core, uint32_t now_ms)
{
    size_t i;

    if (core == NULL) {
        return;
    }

    for (i = 0U; i < NET_ARP_CACHE_SIZE; i++) {
        NetArpEntry *e = &core->arp_cache[i];
        if (e->valid && arp_entry_expired(e, now_ms)) {
            e->valid = false;
        }
    }

    if (core->pending_tx.valid &&
        (uint32_t)(now_ms - core->pending_tx.queued_ms) >= NET_ARP_PENDING_TIMEOUT_MS) {
        core->pending_tx.valid = false;
        core->pending_tx.frame_len = 0U;
        core->stats.tx_arp_timeout++;
        core->stats.tx_drop++;
    }
}
