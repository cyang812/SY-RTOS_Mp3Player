#include "net_dhcp.h"

#include <string.h>

#define DHCP_BOOT_REQUEST    1U
#define DHCP_BOOT_REPLY      2U
#define DHCP_HTYPE_ETH       1U
#define DHCP_HLEN_ETH        6U
#define DHCP_FLAGS_BCAST     0x8000U

#define DHCP_MSG_DISCOVER    1U
#define DHCP_MSG_OFFER       2U
#define DHCP_MSG_REQUEST     3U
#define DHCP_MSG_ACK         5U
#define DHCP_MSG_NAK         6U

#define DHCP_OPT_PAD         0U
#define DHCP_OPT_SUBNET_MASK 1U
#define DHCP_OPT_ROUTER      3U
#define DHCP_OPT_DNS         6U
#define DHCP_OPT_HOSTNAME    12U
#define DHCP_OPT_NTP         42U
#define DHCP_OPT_REQ_IP      50U
#define DHCP_OPT_LEASE_TIME  51U
#define DHCP_OPT_MSG_TYPE    53U
#define DHCP_OPT_SERVER_ID   54U
#define DHCP_OPT_PARAM_LIST  55U
#define DHCP_OPT_RENEW_TIME  58U
#define DHCP_OPT_REBIND_TIME 59U
#define DHCP_OPT_CLIENT_ID   61U
#define DHCP_OPT_END         255U

#define DHCP_MIN_REPLY_LEN   240U
#define DHCP_COOKIE_OFF      236U
#define DHCP_OPTS_OFF        240U
#define DHCP_MAX_TIMEOUT_MS  0x7FFFFFFFU
#define DHCP_MAX_TIMEOUT_S   (DHCP_MAX_TIMEOUT_MS / 1000U)
#define DHCP_BCAST_IP        0xFFFFFFFFU
#define DHCP_RENEW_MIN_MS    3000U
#define DHCP_RENEW_MAX_MS    60000U

typedef struct {
    uint8_t msg_type;
    bool has_mask;
    uint32_t mask;
    bool has_gw;
    uint32_t gw;
    bool has_dns_ip;
    uint32_t dns_ip;
    bool has_ntp_ip;
    uint32_t ntp_ip;
    bool has_server_id;
    uint32_t server_id;
    bool has_lease_s;
    uint32_t lease_s;
    bool has_t1_s;
    uint32_t t1_s;
    bool has_t2_s;
    uint32_t t2_s;
} DhcpOptions;

static uint32_t next_xid(NetDhcp *dhcp, uint32_t now_ms)
{
    uint32_t x;

    dhcp->xid_seq++;
    x = dhcp->seed ^ now_ms ^ (dhcp->xid_seq * 0x9E3779B9U);
    if (x == 0U) {
        x = 1U;
    }
    return x;
}

static uint32_t clamp_sec_to_ms(uint32_t seconds)
{
    if (seconds > DHCP_MAX_TIMEOUT_S) {
        return DHCP_MAX_TIMEOUT_MS;
    }
    return seconds * 1000U;
}

static uint32_t derive_linklocal_ip(const NetDhcp *dhcp)
{
    const uint8_t *mac = dhcp->core->mac;
    uint32_t h = dhcp->seed ^
                 ((uint32_t)mac[2] << 24) ^
                 ((uint32_t)mac[3] << 16) ^
                 ((uint32_t)mac[4] << 8) ^
                 (uint32_t)mac[5];
    uint8_t b0 = (uint8_t)(1U + (h % 254U));
    uint8_t b1 = (uint8_t)(1U + (((h >> 8) ^ (h >> 16)) % 254U));

    return ((uint32_t)169U << 24) |
           ((uint32_t)254U << 16) |
           ((uint32_t)b0 << 8) |
           (uint32_t)b1;
}

static void notify_change(NetDhcp *dhcp)
{
    if (dhcp->on_change != NULL) {
        dhcp->on_change(dhcp->ctx, dhcp->ip, dhcp->mask, dhcp->gw, dhcp->state);
    }
}

static void send_dhcp_packet(NetDhcp *dhcp, uint8_t msg_type, uint32_t dst_ip,
                             uint32_t ciaddr, uint32_t req_ip,
                             uint32_t server_id, bool broadcast_flag,
                             uint32_t now_ms)
{
    static const char k_hostname[] = "mp3player";
    uint8_t *pkt = dhcp->tx_buf;
    size_t pos = DHCP_OPTS_OFF;

    memset(pkt, 0, NET_DHCP_PKT_LEN);
    pkt[0U] = DHCP_BOOT_REQUEST;
    pkt[1U] = DHCP_HTYPE_ETH;
    pkt[2U] = DHCP_HLEN_ETH;
    net_put_be32(pkt + 4U, dhcp->xid);
    if (broadcast_flag) {
        net_put_be16(pkt + 10U, DHCP_FLAGS_BCAST);
    }
    net_put_be32(pkt + 12U, ciaddr);
    memcpy(pkt + 28U, dhcp->core->mac, 6U);
    net_put_be32(pkt + DHCP_COOKIE_OFF, NET_DHCP_MAGIC_COOKIE);

    pkt[pos++] = DHCP_OPT_MSG_TYPE;
    pkt[pos++] = 1U;
    pkt[pos++] = msg_type;

    pkt[pos++] = DHCP_OPT_CLIENT_ID;
    pkt[pos++] = 7U;
    pkt[pos++] = DHCP_HTYPE_ETH;
    memcpy(pkt + pos, dhcp->core->mac, 6U);
    pos += 6U;

    if (req_ip != 0U) {
        pkt[pos++] = DHCP_OPT_REQ_IP;
        pkt[pos++] = 4U;
        net_put_be32(pkt + pos, req_ip);
        pos += 4U;
    }

    if (server_id != 0U) {
        pkt[pos++] = DHCP_OPT_SERVER_ID;
        pkt[pos++] = 4U;
        net_put_be32(pkt + pos, server_id);
        pos += 4U;
    }

    pkt[pos++] = DHCP_OPT_HOSTNAME;
    pkt[pos++] = (uint8_t)(sizeof(k_hostname) - 1U);
    memcpy(pkt + pos, k_hostname, sizeof(k_hostname) - 1U);
    pos += sizeof(k_hostname) - 1U;

    pkt[pos++] = DHCP_OPT_PARAM_LIST;
    pkt[pos++] = 4U;
    pkt[pos++] = DHCP_OPT_SUBNET_MASK;
    pkt[pos++] = DHCP_OPT_ROUTER;
    pkt[pos++] = DHCP_OPT_DNS;
    pkt[pos++] = DHCP_OPT_NTP;

    pkt[pos] = DHCP_OPT_END;

    {
        uint32_t saved_ip = dhcp->core->ip;
        uint32_t saved_mask = dhcp->core->mask;
        uint32_t saved_gw = dhcp->core->gw;
        bool use_zero_src = (ciaddr == 0U && dst_ip == DHCP_BCAST_IP &&
                             saved_ip != 0U);

        /* RFC 2131 §4.1: unleased DISCOVER/REQUEST with ciaddr=0 must use
         * IPv4 source 0.0.0.0 even while a link-local address stays active. */
        if (use_zero_src) {
            net_core_set_ipv4(dhcp->core, 0U, saved_mask, saved_gw);
        }
        (void)net_core_send_udp(dhcp->core, dst_ip, NET_DHCP_CLIENT_PORT,
                                NET_DHCP_SERVER_PORT, pkt, NET_DHCP_PKT_LEN,
                                now_ms);
        if (use_zero_src) {
            net_core_set_ipv4(dhcp->core, saved_ip, saved_mask, saved_gw);
        }
    }
}

static void start_selecting(NetDhcp *dhcp, bool clear_ip, uint32_t now_ms)
{
    bool had_change = false;

    if (clear_ip) {
        had_change = (dhcp->ip != 0U || dhcp->mask != 0U || dhcp->gw != 0U ||
                      dhcp->core->ip != 0U);
        dhcp->ip = 0U;
        dhcp->mask = 0U;
        dhcp->gw = 0U;
        net_core_set_ipv4(dhcp->core, 0U, 0U, 0U);
    }

    dhcp->state = NET_DHCP_SELECTING;
    dhcp->ll_active = false;
    dhcp->ll_ip = 0U;
    dhcp->dns_ip = 0U;
    dhcp->ntp_ip = 0U;
    dhcp->offered_ip = 0U;
    dhcp->server_id = 0U;
    dhcp->lease_s = 0U;
    dhcp->t1_ms = 0U;
    dhcp->t2_ms = 0U;
    dhcp->lease_ms = 0U;
    dhcp->infinite_lease = false;
    dhcp->xid = next_xid(dhcp, now_ms);
    dhcp->retries = 1U;
    dhcp->last_tx_ms = now_ms;

    if (had_change) {
        notify_change(dhcp);
    }

    send_dhcp_packet(dhcp, DHCP_MSG_DISCOVER, DHCP_BCAST_IP, 0U, 0U, 0U,
                     true, now_ms);
}

static void enter_linklocal(NetDhcp *dhcp, uint32_t now_ms)
{
    uint32_t ll_ip = derive_linklocal_ip(dhcp);

    dhcp->state = NET_DHCP_LINKLOCAL;
    dhcp->ll_active = true;
    dhcp->ll_ip = ll_ip;
    dhcp->ip = ll_ip;
    dhcp->mask = NET_DHCP_LL_MASK;
    dhcp->gw = 0U;
    dhcp->offered_ip = 0U;
    dhcp->server_id = 0U;
    dhcp->last_tx_ms = now_ms;
    dhcp->retries = 0U;

    (void)net_core_send_arp_probe(dhcp->core, ll_ip);
    net_core_set_ipv4(dhcp->core, ll_ip, NET_DHCP_LL_MASK, 0U);
    notify_change(dhcp);
}

static void restore_linklocal(NetDhcp *dhcp, uint32_t now_ms)
{
    dhcp->state = NET_DHCP_LINKLOCAL;
    dhcp->offered_ip = 0U;
    dhcp->server_id = 0U;
    dhcp->retries = 0U;
    dhcp->last_tx_ms = now_ms;
}

static void compute_lease_timers(NetDhcp *dhcp, const DhcpOptions *opts)
{
    uint32_t lease_s = dhcp->lease_s;
    uint32_t t1_s;
    uint32_t t2_s;

    if (lease_s == 0xFFFFFFFFU) {
        dhcp->infinite_lease = true;
        dhcp->t1_ms = DHCP_MAX_TIMEOUT_MS;
        dhcp->t2_ms = DHCP_MAX_TIMEOUT_MS;
        dhcp->lease_ms = DHCP_MAX_TIMEOUT_MS;
        return;
    }

    dhcp->infinite_lease = false;
    if (opts->has_t1_s && opts->t1_s > 0U && opts->t1_s < lease_s) {
        t1_s = opts->t1_s;
    } else {
        t1_s = lease_s / 2U;
    }
    if (opts->has_t2_s && opts->t2_s > t1_s && opts->t2_s < lease_s) {
        t2_s = opts->t2_s;
    } else {
        t2_s = (lease_s / 8U) * 7U + (((lease_s % 8U) * 7U) / 8U);
    }

    dhcp->t1_ms = clamp_sec_to_ms(t1_s);
    dhcp->t2_ms = clamp_sec_to_ms(t2_s);
    dhcp->lease_ms = clamp_sec_to_ms(lease_s);
}

static bool parse_options(const uint8_t *pkt, size_t len, DhcpOptions *out)
{
    size_t i = DHCP_OPTS_OFF;

    memset(out, 0, sizeof(*out));
    while (i < len) {
        uint8_t code = pkt[i++];
        uint8_t opt_len;

        if (code == DHCP_OPT_PAD) {
            continue;
        }
        if (code == DHCP_OPT_END) {
            return true;
        }
        if (i >= len) {
            return false;
        }
        opt_len = pkt[i++];
        if (opt_len > len - i) {
            return false;
        }

        switch (code) {
        case DHCP_OPT_MSG_TYPE:
            if (opt_len == 1U) {
                out->msg_type = pkt[i];
            }
            break;
        case DHCP_OPT_SUBNET_MASK:
            if (opt_len == 4U) {
                out->has_mask = true;
                out->mask = net_be32(pkt + i);
            }
            break;
        case DHCP_OPT_ROUTER:
            if (opt_len >= 4U) {
                out->has_gw = true;
                out->gw = net_be32(pkt + i);
            }
            break;
        case DHCP_OPT_DNS:
            if (opt_len >= 4U && (opt_len % 4U) == 0U) {
                out->has_dns_ip = true;
                out->dns_ip = net_be32(pkt + i);
            }
            break;
        case DHCP_OPT_NTP:
            if (opt_len >= 4U && (opt_len % 4U) == 0U) {
                out->has_ntp_ip = true;
                out->ntp_ip = net_be32(pkt + i);
            }
            break;
        case DHCP_OPT_LEASE_TIME:
            if (opt_len == 4U) {
                out->has_lease_s = true;
                out->lease_s = net_be32(pkt + i);
            }
            break;
        case DHCP_OPT_SERVER_ID:
            if (opt_len == 4U) {
                out->has_server_id = true;
                out->server_id = net_be32(pkt + i);
            }
            break;
        case DHCP_OPT_RENEW_TIME:
            if (opt_len == 4U) {
                out->has_t1_s = true;
                out->t1_s = net_be32(pkt + i);
            }
            break;
        case DHCP_OPT_REBIND_TIME:
            if (opt_len == 4U) {
                out->has_t2_s = true;
                out->t2_s = net_be32(pkt + i);
            }
            break;
        default:
            break;
        }
        i += opt_len;
    }

    return true;
}

static void dhcp_udp_rx(void *ctx, uint32_t src_ip, uint16_t src_port,
                        uint32_t dst_ip, uint16_t dst_port,
                        const uint8_t *payload, size_t len, uint32_t now_ms)
{
    NetDhcp *dhcp = (NetDhcp *)ctx;
    DhcpOptions opts;
    uint32_t yiaddr;

    (void)dst_ip;
    (void)dst_port;

    if (dhcp == NULL || dhcp->core == NULL || !dhcp->link_up ||
        dhcp->state == NET_DHCP_IDLE) {
        return;
    }
    if (src_port != NET_DHCP_SERVER_PORT || payload == NULL ||
        len < DHCP_MIN_REPLY_LEN) {
        return;
    }
    if (payload[0U] != DHCP_BOOT_REPLY ||
        payload[1U] != DHCP_HTYPE_ETH ||
        payload[2U] != DHCP_HLEN_ETH) {
        return;
    }
    if (net_be32(payload + 4U) != dhcp->xid) {
        return;
    }
    if (memcmp(payload + 28U, dhcp->core->mac, 6U) != 0) {
        return;
    }
    if (net_be32(payload + DHCP_COOKIE_OFF) != NET_DHCP_MAGIC_COOKIE) {
        return;
    }
    if (!parse_options(payload, len, &opts) || opts.msg_type == 0U) {
        return;
    }

    yiaddr = net_be32(payload + 16U);

    if (opts.msg_type == DHCP_MSG_OFFER &&
        (dhcp->state == NET_DHCP_SELECTING ||
         dhcp->state == NET_DHCP_LINKLOCAL)) {
        uint32_t srv = opts.has_server_id ? opts.server_id : src_ip;
        if (yiaddr == 0U || srv == 0U) {
            return;
        }
        dhcp->offered_ip = yiaddr;
        dhcp->server_id = srv;
        dhcp->state = NET_DHCP_REQUESTING;
        dhcp->retries = 1U;
        dhcp->last_tx_ms = now_ms;
        send_dhcp_packet(dhcp, DHCP_MSG_REQUEST, DHCP_BCAST_IP, 0U,
                         dhcp->offered_ip, dhcp->server_id, true, now_ms);
    } else if (opts.msg_type == DHCP_MSG_ACK &&
               (dhcp->state == NET_DHCP_REQUESTING ||
                dhcp->state == NET_DHCP_RENEWING)) {
        NetDhcpState prev_state = dhcp->state;
        uint32_t prev_ip = dhcp->ip;
        uint32_t prev_mask = dhcp->mask;
        uint32_t prev_gw = dhcp->gw;
        uint32_t prev_dns_ip = dhcp->dns_ip;
        uint32_t prev_ntp_ip = dhcp->ntp_ip;
        uint32_t new_mask;
        uint32_t new_gw;
        uint32_t new_dns_ip;
        uint32_t new_ntp_ip;

        if (yiaddr == 0U) {
            return;
        }

        if (opts.has_mask) {
            new_mask = opts.mask;
        } else if (prev_state == NET_DHCP_RENEWING) {
            new_mask = prev_mask;
        } else {
            new_mask = 0U;
        }

        if (opts.has_gw) {
            new_gw = opts.gw;
        } else if (prev_state == NET_DHCP_RENEWING) {
            new_gw = prev_gw;
        } else {
            new_gw = 0U;
        }

        if (opts.has_dns_ip) {
            new_dns_ip = opts.dns_ip;
        } else if (prev_state == NET_DHCP_RENEWING) {
            new_dns_ip = prev_dns_ip;
        } else {
            new_dns_ip = 0U;
        }

        if (opts.has_ntp_ip) {
            new_ntp_ip = opts.ntp_ip;
        } else if (prev_state == NET_DHCP_RENEWING) {
            new_ntp_ip = prev_ntp_ip;
        } else {
            new_ntp_ip = 0U;
        }

        if (opts.has_server_id && opts.server_id != 0U) {
            dhcp->server_id = opts.server_id;
        }
        if (opts.has_lease_s && opts.lease_s > 0U) {
            dhcp->lease_s = opts.lease_s;
        } else if (dhcp->lease_s == 0U) {
            dhcp->lease_s = NET_DHCP_DEFAULT_LEASE_S;
        }

        compute_lease_timers(dhcp, &opts);
        dhcp->ip = yiaddr;
        dhcp->mask = new_mask;
        dhcp->gw = new_gw;
        dhcp->dns_ip = new_dns_ip;
        dhcp->ntp_ip = new_ntp_ip;
        dhcp->ll_active = false;
        dhcp->ll_ip = 0U;
        dhcp->offered_ip = 0U;
        dhcp->state = NET_DHCP_BOUND;
        dhcp->lease_start_ms = now_ms;
        dhcp->last_tx_ms = now_ms;
        dhcp->retries = 0U;

        net_core_set_ipv4(dhcp->core, dhcp->ip, dhcp->mask, dhcp->gw);
        if (prev_state != NET_DHCP_BOUND || dhcp->ip != prev_ip ||
            dhcp->mask != prev_mask || dhcp->gw != prev_gw ||
            dhcp->dns_ip != prev_dns_ip || dhcp->ntp_ip != prev_ntp_ip) {
            notify_change(dhcp);
        }
        if (prev_state == NET_DHCP_REQUESTING || dhcp->ip != prev_ip) {
            (void)net_core_send_arp_announce(dhcp->core);
        }
    } else if (opts.msg_type == DHCP_MSG_NAK &&
               (dhcp->state == NET_DHCP_REQUESTING ||
                dhcp->state == NET_DHCP_RENEWING)) {
        if (dhcp->state == NET_DHCP_REQUESTING && dhcp->ll_active) {
            restore_linklocal(dhcp, now_ms);
        } else {
            start_selecting(dhcp, true, now_ms);
        }
    }
}

void net_dhcp_init(NetDhcp *dhcp, NetCore *core, uint32_t seed,
                   NetIpChangedFn on_change, void *ctx)
{
    if (dhcp == NULL) {
        return;
    }
    memset(dhcp, 0, sizeof(*dhcp));
    dhcp->core = core;
    dhcp->seed = seed;
    dhcp->on_change = on_change;
    dhcp->ctx = ctx;
    dhcp->state = NET_DHCP_IDLE;

    if (core != NULL) {
        (void)net_core_register_udp(core, NET_DHCP_CLIENT_PORT,
                                    dhcp_udp_rx, dhcp);
    }
}

void net_dhcp_on_link(NetDhcp *dhcp, bool up, uint32_t now_ms)
{
    if (dhcp == NULL || dhcp->core == NULL) {
        return;
    }

    if (!up) {
        bool had_state = (dhcp->ip != 0U || dhcp->mask != 0U || dhcp->gw != 0U ||
                          dhcp->core->ip != 0U || dhcp->state != NET_DHCP_IDLE);
        dhcp->link_up = false;
        dhcp->state = NET_DHCP_IDLE;
        dhcp->ll_active = false;
        dhcp->ll_ip = 0U;
        dhcp->ip = 0U;
        dhcp->mask = 0U;
        dhcp->gw = 0U;
        dhcp->dns_ip = 0U;
        dhcp->ntp_ip = 0U;
        dhcp->offered_ip = 0U;
        dhcp->server_id = 0U;
        dhcp->lease_s = 0U;
        dhcp->t1_ms = 0U;
        dhcp->t2_ms = 0U;
        dhcp->lease_ms = 0U;
        dhcp->infinite_lease = false;
        dhcp->retries = 0U;
        net_core_set_ipv4(dhcp->core, 0U, 0U, 0U);
        if (had_state) {
            notify_change(dhcp);
        }
        return;
    }

    if (dhcp->link_up && dhcp->state != NET_DHCP_IDLE) {
        return;
    }

    dhcp->link_up = true;
    dhcp->ip = 0U;
    dhcp->mask = 0U;
    dhcp->gw = 0U;
    net_core_set_ipv4(dhcp->core, 0U, 0U, 0U);
    start_selecting(dhcp, false, now_ms);
}

void net_dhcp_tick(NetDhcp *dhcp, uint32_t now_ms)
{
    uint32_t elapsed;

    if (dhcp == NULL || dhcp->core == NULL || !dhcp->link_up) {
        return;
    }

    switch (dhcp->state) {
    case NET_DHCP_IDLE:
        break;

    case NET_DHCP_SELECTING:
        if ((uint32_t)(now_ms - dhcp->last_tx_ms) >= NET_DHCP_RETRY_MS) {
            if (dhcp->retries < NET_DHCP_MAX_DISCOVER_RETRIES) {
                dhcp->retries++;
                dhcp->last_tx_ms = now_ms;
                send_dhcp_packet(dhcp, DHCP_MSG_DISCOVER, DHCP_BCAST_IP,
                                 0U, 0U, 0U, true, now_ms);
            } else {
                enter_linklocal(dhcp, now_ms);
            }
        }
        break;

    case NET_DHCP_REQUESTING:
        if ((uint32_t)(now_ms - dhcp->last_tx_ms) >= NET_DHCP_RETRY_MS) {
            if (dhcp->retries < NET_DHCP_MAX_REQUEST_RETRIES) {
                dhcp->retries++;
                dhcp->last_tx_ms = now_ms;
                send_dhcp_packet(dhcp, DHCP_MSG_REQUEST, DHCP_BCAST_IP, 0U,
                                 dhcp->offered_ip, dhcp->server_id, true,
                                 now_ms);
            } else if (dhcp->ll_active) {
                restore_linklocal(dhcp, now_ms);
            } else {
                start_selecting(dhcp, false, now_ms);
            }
        }
        break;

    case NET_DHCP_BOUND:
        if (!dhcp->infinite_lease &&
            (uint32_t)(now_ms - dhcp->lease_start_ms) >= dhcp->t1_ms) {
            uint32_t dst_ip = dhcp->server_id != 0U ?
                              dhcp->server_id : DHCP_BCAST_IP;
            dhcp->state = NET_DHCP_RENEWING;
            dhcp->xid = next_xid(dhcp, now_ms);
            dhcp->last_tx_ms = now_ms;
            dhcp->retries = 1U;
            send_dhcp_packet(dhcp, DHCP_MSG_REQUEST, dst_ip, dhcp->ip,
                             0U, 0U, false, now_ms);
        }
        break;

    case NET_DHCP_RENEWING:
        elapsed = (uint32_t)(now_ms - dhcp->lease_start_ms);
        if (!dhcp->infinite_lease && elapsed >= dhcp->lease_ms) {
            start_selecting(dhcp, true, now_ms);
        } else {
            uint32_t remaining = (!dhcp->infinite_lease &&
                                  elapsed < dhcp->lease_ms) ?
                                 (dhcp->lease_ms - elapsed) : DHCP_RENEW_MAX_MS;
            uint32_t retry_ms = remaining / 2U;
            if (retry_ms < DHCP_RENEW_MIN_MS) {
                retry_ms = DHCP_RENEW_MIN_MS;
            } else if (retry_ms > DHCP_RENEW_MAX_MS) {
                retry_ms = DHCP_RENEW_MAX_MS;
            }
            if ((uint32_t)(now_ms - dhcp->last_tx_ms) >= retry_ms) {
                uint32_t dst_ip = (elapsed >= dhcp->t2_ms ||
                                   dhcp->server_id == 0U) ?
                                  DHCP_BCAST_IP : dhcp->server_id;
                dhcp->last_tx_ms = now_ms;
                send_dhcp_packet(dhcp, DHCP_MSG_REQUEST, dst_ip, dhcp->ip,
                                 0U, 0U, false, now_ms);
            }
        }
        break;

    case NET_DHCP_LINKLOCAL:
        if ((uint32_t)(now_ms - dhcp->last_tx_ms) >= NET_DHCP_LL_DISCOVER_MS) {
            dhcp->xid = next_xid(dhcp, now_ms);
            dhcp->last_tx_ms = now_ms;
            send_dhcp_packet(dhcp, DHCP_MSG_DISCOVER, DHCP_BCAST_IP,
                             0U, 0U, 0U, true, now_ms);
        }
        break;
    }
}

NetDhcpState net_dhcp_state(const NetDhcp *dhcp)
{
    if (dhcp == NULL) {
        return NET_DHCP_IDLE;
    }
    return dhcp->state;
}

uint32_t net_dhcp_dns_ip(const NetDhcp *dhcp)
{
    if (dhcp == NULL) {
        return 0U;
    }
    return dhcp->dns_ip;
}

uint32_t net_dhcp_ntp_ip(const NetDhcp *dhcp)
{
    if (dhcp == NULL) {
        return 0U;
    }
    return dhcp->ntp_ip;
}
