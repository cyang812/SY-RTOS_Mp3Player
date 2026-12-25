#include "net_tcp.h"

#include <string.h>

#define TCP_FLAG_FIN      0x01U
#define TCP_FLAG_SYN      0x02U
#define TCP_FLAG_RST      0x04U
#define TCP_FLAG_PSH      0x08U
#define TCP_FLAG_ACK      0x10U

#define TCP_OPT_EOL       0U
#define TCP_OPT_NOP       1U
#define TCP_OPT_MSS       2U
#define TCP_OPT_MSS_LEN   4U

#define TCP_MIN_PEER_MSS  64U
#define TCP_ISS_BASE            0x10000000U
#define TCP_ISS_STEP            64000U
#define TCP_ISS_MS_RATE         250U
#define TCP_EPHEMERAL_PORT_MIN  49152U
#define TCP_EPHEMERAL_PORT_MAX  65535U

static bool seq_lt(uint32_t a, uint32_t b)
{
    return (int32_t)(a - b) < 0;
}

static bool seq_le(uint32_t a, uint32_t b)
{
    return (int32_t)(a - b) <= 0;
}

static bool seq_gt(uint32_t a, uint32_t b)
{
    return (int32_t)(a - b) > 0;
}

static bool seq_ge(uint32_t a, uint32_t b)
{
    return (int32_t)(a - b) >= 0;
}

static uint32_t alloc_iss(NetTcp *tcp, uint32_t now_ms)
{
    tcp->iss_seq += TCP_ISS_STEP;
    return tcp->iss_seq + (now_ms * TCP_ISS_MS_RATE);
}

static int find_listener_idx(const NetTcp *tcp, uint16_t port)
{
    uint8_t i;

    if (port == 0U) {
        return -1;
    }
    for (i = 0U; i < tcp->listener_count; i++) {
        if (tcp->listeners[i].port == port) {
            return (int)i;
        }
    }
    return -1;
}

static const NetTcpCallbacks *listener_callbacks(const NetTcp *tcp,
                                                 uint8_t listener_idx,
                                                 void **app_ctx_out)
{
    if (listener_idx == NET_TCP_CLIENT_LISTENER) {
        if (app_ctx_out != NULL) {
            *app_ctx_out = tcp->client_app_ctx;
        }
        return &tcp->client_cbs;
    }
    if (listener_idx < tcp->listener_count) {
        const NetTcpListener *l = &tcp->listeners[listener_idx];
        if (app_ctx_out != NULL) {
            *app_ctx_out = l->app_ctx;
        }
        return &l->cbs;
    }
    if (app_ctx_out != NULL) {
        *app_ctx_out = NULL;
    }
    return NULL;
}

static bool has_active_client(const NetTcp *tcp)
{
    size_t i;

    for (i = 0U; i < NET_TCP_MAX_CONNS; i++) {
        const NetTcpConn *c = &tcp->conns[i];
        if (c->listener_idx == NET_TCP_CLIENT_LISTENER &&
            c->state != NET_TCP_CLOSED &&
            c->state != NET_TCP_TIME_WAIT) {
            return true;
        }
    }
    return false;
}

static uint16_t alloc_ephemeral_port(NetTcp *tcp)
{
    uint32_t tries;
    uint16_t port = tcp->next_ephemeral_port;

    if (port < TCP_EPHEMERAL_PORT_MIN) {
        port = TCP_EPHEMERAL_PORT_MIN;
    }

    for (tries = 0U;
         tries <= (uint32_t)(TCP_EPHEMERAL_PORT_MAX - TCP_EPHEMERAL_PORT_MIN);
         tries++) {
        uint16_t candidate = port;
        bool in_use = false;
        size_t i;

        port = (port == TCP_EPHEMERAL_PORT_MAX)
               ? (uint16_t)TCP_EPHEMERAL_PORT_MIN
               : (uint16_t)(port + 1U);

        for (i = 0U; i < NET_TCP_MAX_CONNS; i++) {
            const NetTcpConn *c = &tcp->conns[i];
            if (c->state != NET_TCP_CLOSED && c->local_port == candidate) {
                in_use = true;
                break;
            }
        }
        if (!in_use) {
            tcp->next_ephemeral_port = port;
            return candidate;
        }
    }

    return 0U;
}

static uint16_t query_rx_window(const NetTcp *tcp, const NetTcpConn *conn)
{
    void *app_ctx = NULL;
    const NetTcpCallbacks *cbs;

    if (conn->listener_idx == NET_TCP_CLIENT_LISTENER &&
        (conn->state == NET_TCP_CLOSED || conn->state == NET_TCP_TIME_WAIT)) {
        return NET_TCP_MSS;
    }
    cbs = listener_callbacks(tcp, conn->listener_idx, &app_ctx);
    if (cbs != NULL && cbs->rx_window != NULL) {
        return cbs->rx_window(app_ctx, conn);
    }
    return NET_TCP_MSS;
}

static void reset_conn_slot(NetTcpConn *conn)
{
    memset(conn, 0, sizeof(*conn));
    conn->state = NET_TCP_CLOSED;
}

static void close_conn_slot(NetTcp *tcp, NetTcpConn *conn, bool aborted)
{
    bool was_open = conn->app_open;
    uint8_t listener_idx = conn->listener_idx;
    void *saved_user_ctx = conn->user_ctx;
    void *app_ctx = NULL;
    const NetTcpCallbacks *cbs = listener_callbacks(tcp, listener_idx, &app_ctx);

    reset_conn_slot(conn);
    if (was_open && cbs != NULL && cbs->on_close != NULL) {
        conn->user_ctx = saved_user_ctx;
        cbs->on_close(app_ctx, conn, aborted);
        conn->user_ctx = NULL;
    }
}

static void enter_time_wait(NetTcp *tcp, NetTcpConn *conn, uint32_t now_ms)
{
    bool was_open = conn->app_open;
    uint8_t listener_idx = conn->listener_idx;
    void *saved_user_ctx = conn->user_ctx;
    void *app_ctx = NULL;
    const NetTcpCallbacks *cbs = listener_callbacks(tcp, listener_idx, &app_ctx);

    conn->state = NET_TCP_TIME_WAIT;
    conn->app_open = false;
    conn->fin_pending = false;
    conn->tx_in_flight = false;
    conn->tx_has_syn = false;
    conn->tx_has_fin = false;
    conn->tx_len = 0U;
    conn->tx_off = 0U;
    conn->tx_seg_len = 0U;
    conn->time_wait_start_ms = now_ms;
    conn->last_activity_ms = now_ms;
    conn->user_ctx = NULL;

    if (was_open && cbs != NULL && cbs->on_close != NULL) {
        conn->user_ctx = saved_user_ctx;
        cbs->on_close(app_ctx, conn, false);
        conn->user_ctx = NULL;
    }
}

static bool send_raw_segment(NetTcp *tcp, uint32_t dst_ip, uint16_t src_port,
                             uint16_t dst_port, uint32_t seq, uint32_t ack,
                             uint8_t flags, uint16_t wnd, bool include_mss,
                             const uint8_t *payload, size_t payload_len,
                             uint32_t now_ms)
{
    uint8_t *seg = tcp->tx_scratch;
    size_t hdr_len = include_mss ? NET_TCP_HDR_MAX_LEN : NET_TCP_HDR_LEN;
    size_t total_len = hdr_len + payload_len;
    uint16_t csum;

    if (tcp->core == NULL || payload_len > NET_TCP_TX_BUF_SIZE) {
        return false;
    }

    net_put_be16(seg + 0U, src_port);
    net_put_be16(seg + 2U, dst_port);
    net_put_be32(seg + 4U, seq);
    net_put_be32(seg + 8U, ack);
    seg[12U] = (uint8_t)((hdr_len / 4U) << 4);
    seg[13U] = flags;
    net_put_be16(seg + 14U, wnd);
    net_put_be16(seg + 16U, 0U);
    net_put_be16(seg + 18U, 0U);

    if (include_mss) {
        seg[20U] = TCP_OPT_MSS;
        seg[21U] = TCP_OPT_MSS_LEN;
        net_put_be16(seg + 22U, NET_TCP_MSS);
    }

    if (payload_len > 0U && payload != NULL) {
        memcpy(seg + hdr_len, payload, payload_len);
    }

    csum = net_transport_checksum(tcp->core->ip, dst_ip, NET_IP_PROTO_TCP,
                                  seg, total_len);
    net_put_be16(seg + 16U, csum);

    if ((flags & TCP_FLAG_RST) != 0U) {
        tcp->stats.rst_tx++;
    }
    return net_core_send_ip(tcp->core, dst_ip, NET_IP_PROTO_TCP,
                            seg, total_len, now_ms);
}

static bool send_conn_segment(NetTcp *tcp, NetTcpConn *conn, uint32_t seq,
                              uint8_t flags, bool include_mss,
                              const uint8_t *payload, size_t payload_len,
                              uint32_t now_ms)
{
    uint32_t ack = 0U;
    uint16_t wnd = 0U;

    if ((flags & TCP_FLAG_ACK) != 0U) {
        ack = conn->rcv_nxt;
    }
    if ((flags & TCP_FLAG_RST) == 0U) {
        wnd = query_rx_window(tcp, conn);
        if ((flags & TCP_FLAG_ACK) != 0U) {
            conn->ack_sent_in_step = true;
        }
    }

    return send_raw_segment(tcp, conn->remote_ip, conn->local_port,
                            conn->remote_port, seq, ack, flags, wnd,
                            include_mss, payload, payload_len, now_ms);
}

static void send_conn_ack(NetTcp *tcp, NetTcpConn *conn, uint32_t now_ms)
{
    (void)send_conn_segment(tcp, conn, conn->snd_nxt, TCP_FLAG_ACK,
                            false, NULL, 0U, now_ms);
}

static void send_rst_for_segment(NetTcp *tcp, uint32_t dst_ip,
                                 uint16_t src_port, uint16_t dst_port,
                                 uint32_t seg_seq, uint32_t seg_ack,
                                 uint32_t seg_len, uint8_t flags,
                                 uint32_t now_ms)
{
    if ((flags & TCP_FLAG_RST) != 0U) {
        return;
    }
    if ((flags & TCP_FLAG_ACK) != 0U) {
        (void)send_raw_segment(tcp, dst_ip, src_port, dst_port,
                               seg_ack, 0U, TCP_FLAG_RST, 0U,
                               false, NULL, 0U, now_ms);
    } else {
        (void)send_raw_segment(tcp, dst_ip, src_port, dst_port,
                               0U, seg_seq + seg_len,
                               TCP_FLAG_RST | TCP_FLAG_ACK, 0U,
                               false, NULL, 0U, now_ms);
    }
}

static void send_fin(NetTcp *tcp, NetTcpConn *conn, uint32_t now_ms)
{
    uint32_t seq = conn->snd_nxt;

    conn->tx_has_syn = false;
    conn->tx_has_fin = true;
    conn->tx_in_flight = true;
    conn->tx_len = 0U;
    conn->tx_off = 0U;
    conn->tx_seg_len = 0U;
    conn->tx_time_ms = now_ms;
    conn->rto_ms = NET_TCP_RTO_INITIAL_MS;
    conn->retries = 0U;
    conn->last_activity_ms = now_ms;
    conn->snd_nxt = seq + 1U;

    if (conn->state == NET_TCP_ESTABLISHED) {
        conn->state = NET_TCP_FIN_WAIT_1;
    } else if (conn->state == NET_TCP_CLOSE_WAIT) {
        conn->state = NET_TCP_LAST_ACK;
    }

    (void)send_conn_segment(tcp, conn, seq, TCP_FLAG_FIN | TCP_FLAG_ACK,
                            false, NULL, 0U, now_ms);
}

static void send_next_tx_chunk(NetTcp *tcp, NetTcpConn *conn, uint32_t now_ms)
{
    uint16_t remaining = (uint16_t)(conn->tx_len - conn->tx_off);
    uint16_t max_seg = conn->peer_mss;
    uint16_t chunk;
    uint32_t seq = conn->snd_una;

    conn->tx_has_syn = false;
    conn->tx_has_fin = false;
    conn->tx_in_flight = true;
    conn->tx_time_ms = now_ms;
    conn->rto_ms = NET_TCP_RTO_INITIAL_MS;
    conn->retries = 0U;
    conn->last_activity_ms = now_ms;

    if (conn->snd_wnd == 0U) {
        conn->tx_seg_len = 0U;
        conn->snd_nxt = seq;
        return;
    }

    if (conn->snd_wnd < max_seg) {
        max_seg = conn->snd_wnd;
    }
    chunk = (remaining > max_seg) ? max_seg : remaining;
    conn->tx_seg_len = chunk;
    conn->snd_nxt = seq + chunk;

    (void)send_conn_segment(tcp, conn, seq, TCP_FLAG_PSH | TCP_FLAG_ACK,
                            false, conn->tx_buf + conn->tx_off, chunk, now_ms);
}

static void retransmit_conn(NetTcp *tcp, NetTcpConn *conn, uint32_t now_ms)
{
    if (conn->tx_has_syn) {
        uint8_t syn_flags = (conn->state == NET_TCP_SYN_SENT)
                            ? TCP_FLAG_SYN
                            : (TCP_FLAG_SYN | TCP_FLAG_ACK);
        (void)send_conn_segment(tcp, conn, conn->snd_una,
                                syn_flags, true,
                                NULL, 0U, now_ms);
    } else if (conn->tx_seg_len > 0U) {
        (void)send_conn_segment(tcp, conn, conn->snd_una,
                                TCP_FLAG_PSH | TCP_FLAG_ACK, false,
                                conn->tx_buf + conn->tx_off,
                                conn->tx_seg_len, now_ms);
    } else if (conn->tx_has_fin) {
        (void)send_conn_segment(tcp, conn, conn->snd_una,
                                TCP_FLAG_FIN | TCP_FLAG_ACK, false,
                                NULL, 0U, now_ms);
    }
}

static void abort_conn_at(NetTcp *tcp, NetTcpConn *conn, uint32_t now_ms)
{
    uint32_t dst_ip = conn->remote_ip;
    uint16_t src_port = conn->local_port;
    uint16_t dst_port = conn->remote_port;
    uint32_t seq = conn->snd_nxt;
    uint32_t ack = conn->rcv_nxt;
    NetTcpState prev_state = conn->state;
    bool send_rst = (prev_state != NET_TCP_CLOSED &&
                     prev_state != NET_TCP_TIME_WAIT);
    uint8_t rst_flags = (prev_state == NET_TCP_SYN_SENT)
                        ? TCP_FLAG_RST
                        : (TCP_FLAG_RST | TCP_FLAG_ACK);

    close_conn_slot(tcp, conn, true);
    if (send_rst) {
        (void)send_raw_segment(tcp, dst_ip, src_port, dst_port, seq,
                               (prev_state == NET_TCP_SYN_SENT) ? 0U : ack,
                               rst_flags, 0U, false, NULL, 0U, now_ms);
    }
}

static uint16_t parse_mss_option(const uint8_t *seg, size_t hdr_len)
{
    size_t i = NET_TCP_HDR_LEN;
    uint16_t mss = NET_TCP_MSS;

    while (i < hdr_len) {
        uint8_t kind = seg[i];
        uint8_t opt_len;

        if (kind == TCP_OPT_EOL) {
            break;
        }
        if (kind == TCP_OPT_NOP) {
            i++;
            continue;
        }
        if (i + 2U > hdr_len) {
            break;
        }
        opt_len = seg[i + 1U];
        if (opt_len < 2U || i + opt_len > hdr_len) {
            break;
        }
        if (kind == TCP_OPT_MSS && opt_len == TCP_OPT_MSS_LEN) {
            uint16_t parsed = net_be16(seg + i + 2U);
            if (parsed > 0U) {
                if (parsed > NET_TCP_MSS) {
                    mss = NET_TCP_MSS;
                } else if (parsed < TCP_MIN_PEER_MSS) {
                    mss = TCP_MIN_PEER_MSS;
                } else {
                    mss = parsed;
                }
            }
        }
        i += opt_len;
    }

    return mss;
}

static NetTcpConn *find_conn(NetTcp *tcp, uint32_t src_ip,
                             uint16_t src_port, uint16_t dst_port)
{
    size_t i;

    for (i = 0U; i < NET_TCP_MAX_CONNS; i++) {
        NetTcpConn *c = &tcp->conns[i];
        if (c->state != NET_TCP_CLOSED &&
            c->remote_ip == src_ip &&
            c->remote_port == src_port &&
            c->local_port == dst_port) {
            return c;
        }
    }
    return NULL;
}

static NetTcpConn *alloc_conn_slot(NetTcp *tcp, uint32_t now_ms)
{
    size_t i;
    NetTcpConn *oldest_tw = NULL;
    uint32_t oldest_age = 0U;

    for (i = 0U; i < NET_TCP_MAX_CONNS; i++) {
        NetTcpConn *c = &tcp->conns[i];
        if (c->state == NET_TCP_CLOSED) {
            return c;
        }
        if (c->state == NET_TCP_TIME_WAIT) {
            uint32_t age = (uint32_t)(now_ms - c->time_wait_start_ms);
            if (oldest_tw == NULL || age >= oldest_age) {
                oldest_tw = c;
                oldest_age = age;
            }
        }
    }

    if (oldest_tw != NULL) {
        tcp->stats.tw_reclaimed++;
        reset_conn_slot(oldest_tw);
    }
    return oldest_tw;
}

static void handle_syn(NetTcp *tcp, NetTcpConn *existing, uint8_t listener_idx,
                       uint32_t src_ip, uint16_t src_port, uint16_t dst_port,
                       uint32_t seq, uint16_t wnd, uint16_t peer_mss,
                       uint32_t now_ms)
{
    const NetTcpListener *l = &tcp->listeners[listener_idx];
    NetTcpConn *conn;
    uint32_t iss;

    if (existing != NULL) {
        if (existing->state == NET_TCP_SYN_RCVD &&
            seq + 1U == existing->rcv_nxt) {
            retransmit_conn(tcp, existing, now_ms);
            return;
        }
        if (existing->state != NET_TCP_TIME_WAIT) {
            send_conn_ack(tcp, existing, now_ms);
            return;
        }
        tcp->stats.tw_reclaimed++;
        reset_conn_slot(existing);
        conn = existing;
    } else {
        size_t i;
        uint8_t active_count = 0U;
        uint8_t listener_tw_count = 0U;
        NetTcpConn *oldest_active = NULL;
        uint32_t oldest_active_age = 0U;
        NetTcpConn *listener_oldest_tw = NULL;
        uint32_t oldest_tw_age = 0U;

        uint8_t eff_max = l->max_conns;

        if (!l->takeover_on_full && has_active_client(tcp) &&
            eff_max > (uint8_t)(NET_TCP_MAX_CONNS - 2U)) {
            eff_max = (uint8_t)(NET_TCP_MAX_CONNS - 2U);
        }

        for (i = 0U; i < NET_TCP_MAX_CONNS; i++) {
            NetTcpConn *c = &tcp->conns[i];
            if (c->state == NET_TCP_CLOSED || c->listener_idx != listener_idx) {
                continue;
            }
            if (c->state == NET_TCP_TIME_WAIT) {
                uint32_t tw_age = (uint32_t)(now_ms - c->time_wait_start_ms);
                listener_tw_count++;
                if (listener_oldest_tw == NULL || tw_age >= oldest_tw_age) {
                    listener_oldest_tw = c;
                    oldest_tw_age = tw_age;
                }
            } else {
                uint32_t age = (uint32_t)(now_ms - c->last_activity_ms);
                active_count++;
                if (oldest_active == NULL || age > oldest_active_age) {
                    oldest_active = c;
                    oldest_active_age = age;
                }
            }
        }
        if (active_count >= eff_max) {
            if (!l->takeover_on_full || oldest_active == NULL) {
                send_rst_for_segment(tcp, src_ip, dst_port, src_port,
                                     seq, 0U, 1U, TCP_FLAG_SYN, now_ms);
                return;
            }
            abort_conn_at(tcp, oldest_active, now_ms);
            active_count--;
        }

        if ((uint16_t)active_count + (uint16_t)listener_tw_count >= eff_max &&
            listener_oldest_tw != NULL) {
            tcp->stats.tw_reclaimed++;
            reset_conn_slot(listener_oldest_tw);
            conn = listener_oldest_tw;
        } else {
            conn = alloc_conn_slot(tcp, now_ms);
        }
        if (conn == NULL) {
            send_rst_for_segment(tcp, src_ip, dst_port, src_port,
                                 seq, 0U, 1U, TCP_FLAG_SYN, now_ms);
            return;
        }
    }

    iss = alloc_iss(tcp, now_ms);
    reset_conn_slot(conn);
    conn->listener_idx = listener_idx;
    conn->user_ctx = NULL;
    conn->idle_timeout_ms = l->idle_timeout_ms;
    conn->state = NET_TCP_SYN_RCVD;
    conn->remote_ip = src_ip;
    conn->remote_port = src_port;
    conn->local_port = dst_port;
    conn->peer_mss = peer_mss;
    conn->snd_wnd = wnd;
    conn->snd_una = iss;
    conn->snd_nxt = iss + 1U;
    conn->rcv_nxt = seq + 1U;
    conn->tx_has_syn = true;
    conn->tx_in_flight = true;
    conn->tx_time_ms = now_ms;
    conn->rto_ms = NET_TCP_RTO_INITIAL_MS;
    conn->retries = 0U;
    conn->last_activity_ms = now_ms;

    (void)send_conn_segment(tcp, conn, iss, TCP_FLAG_SYN | TCP_FLAG_ACK,
                            true, NULL, 0U, now_ms);
}

static bool rst_seq_acceptable(const NetTcp *tcp, const NetTcpConn *conn,
                               uint32_t seq)
{
    uint16_t rwnd;

    if (seq == conn->rcv_nxt) {
        return true;
    }
    rwnd = query_rx_window(tcp, conn);
    if (rwnd > 0U && seq_ge(seq, conn->rcv_nxt) &&
        seq_lt(seq, conn->rcv_nxt + rwnd)) {
        return true;
    }
    return false;
}

static void handle_conn_rx_data(NetTcp *tcp, NetTcpConn *conn, uint32_t seq,
                                bool has_fin, const uint8_t *payload,
                                size_t payload_len, uint32_t now_ms)
{
    bool can_recv_data = (conn->state == NET_TCP_ESTABLISHED ||
                          conn->state == NET_TCP_FIN_WAIT_1 ||
                          conn->state == NET_TCP_FIN_WAIT_2);
    const uint8_t *deliver = payload;
    size_t deliver_len = payload_len;
    bool fin_in_order = false;
    bool need_dup_ack = false;

    if (conn->state == NET_TCP_TIME_WAIT) {
        if (has_fin || payload_len > 0U) {
            conn->time_wait_start_ms = now_ms;
            send_conn_ack(tcp, conn, now_ms);
        }
        return;
    }

    if (!can_recv_data) {
        if (has_fin) {
            send_conn_ack(tcp, conn, now_ms);
        }
        return;
    }

    if (seq_gt(seq, conn->rcv_nxt)) {
        send_conn_ack(tcp, conn, now_ms);
        return;
    }

    if (seq_lt(seq, conn->rcv_nxt)) {
        uint32_t already = conn->rcv_nxt - seq;
        if (already < payload_len) {
            deliver = payload + already;
            deliver_len = payload_len - (size_t)already;
            fin_in_order = has_fin;
        } else {
            deliver_len = 0U;
            if (has_fin && already == payload_len) {
                fin_in_order = true;
            } else if (payload_len > 0U || has_fin || already == 1U) {
                need_dup_ack = true;
            }
        }
    } else {
        fin_in_order = has_fin;
    }

    if (deliver_len > 0U) {
        void *app_ctx = NULL;
        const NetTcpCallbacks *cbs = listener_callbacks(tcp, conn->listener_idx,
                                                        &app_ctx);

        conn->rcv_nxt += (uint32_t)deliver_len;
        conn->last_activity_ms = now_ms;
        if (cbs != NULL && cbs->on_rx != NULL) {
            cbs->on_rx(app_ctx, conn, deliver, deliver_len);
            if (conn->state == NET_TCP_CLOSED) {
                return;
            }
        }
        if (!conn->ack_sent_in_step && !fin_in_order) {
            send_conn_ack(tcp, conn, now_ms);
        }
    } else if (need_dup_ack) {
        send_conn_ack(tcp, conn, now_ms);
    }

    if (fin_in_order) {
        conn->rcv_nxt += 1U;
        conn->last_activity_ms = now_ms;
        if (conn->state == NET_TCP_ESTABLISHED) {
            conn->state = NET_TCP_CLOSE_WAIT;
            send_conn_ack(tcp, conn, now_ms);
        } else if (conn->state == NET_TCP_FIN_WAIT_1) {
            conn->state = NET_TCP_CLOSING;
            send_conn_ack(tcp, conn, now_ms);
        } else if (conn->state == NET_TCP_FIN_WAIT_2) {
            send_conn_ack(tcp, conn, now_ms);
            enter_time_wait(tcp, conn, now_ms);
        }
    }
}

static bool process_conn_ack(NetTcp *tcp, NetTcpConn *conn, uint32_t ack,
                             uint16_t wnd, uint32_t now_ms,
                             bool *out_tx_ready)
{
    uint32_t acked;

    *out_tx_ready = false;

    if (seq_ge(ack, conn->snd_una) && seq_le(ack, conn->snd_nxt)) {
        conn->snd_wnd = wnd;
    }

    if (conn->tx_in_flight && !conn->tx_has_syn && !conn->tx_has_fin &&
        conn->tx_seg_len == 0U && conn->tx_off < conn->tx_len &&
        conn->snd_wnd > 0U) {
        send_next_tx_chunk(tcp, conn, now_ms);
        return true;
    }

    if (!conn->tx_in_flight ||
        !seq_gt(ack, conn->snd_una) ||
        !seq_le(ack, conn->snd_nxt)) {
        return true;
    }

    acked = ack - conn->snd_una;
    conn->snd_una = ack;
    conn->retries = 0U;
    conn->rto_ms = NET_TCP_RTO_INITIAL_MS;
    conn->last_activity_ms = now_ms;

    if (conn->tx_seg_len > 0U) {
        if (acked >= conn->tx_seg_len) {
            acked -= conn->tx_seg_len;
            conn->tx_off = (uint16_t)(conn->tx_off + conn->tx_seg_len);
            conn->tx_seg_len = 0U;
        } else {
            conn->tx_off = (uint16_t)(conn->tx_off + acked);
            conn->tx_seg_len = (uint16_t)(conn->tx_seg_len - acked);
            conn->tx_time_ms = now_ms;
            return true;
        }
    }

    if (conn->tx_off < conn->tx_len) {
        send_next_tx_chunk(tcp, conn, now_ms);
        return true;
    }

    conn->tx_len = 0U;
    conn->tx_off = 0U;

    if (conn->tx_has_fin) {
        if (acked >= 1U) {
            conn->tx_has_fin = false;
            conn->tx_in_flight = false;
            if (conn->state == NET_TCP_FIN_WAIT_1) {
                conn->state = NET_TCP_FIN_WAIT_2;
            } else if (conn->state == NET_TCP_CLOSING) {
                enter_time_wait(tcp, conn, now_ms);
            } else if (conn->state == NET_TCP_LAST_ACK) {
                close_conn_slot(tcp, conn, false);
                return false;
            }
        }
        return true;
    }

    conn->tx_in_flight = false;
    if (conn->fin_pending) {
        conn->fin_pending = false;
        send_fin(tcp, conn, now_ms);
    } else {
        *out_tx_ready = true;
    }
    return true;
}

static void on_tcp_segment(void *ctx, uint32_t src_ip, uint32_t dst_ip,
                           const uint8_t *seg, size_t len, uint32_t now_ms)
{
    NetTcp *tcp = (NetTcp *)ctx;
    uint16_t src_port;
    uint16_t dst_port;
    uint32_t seq;
    uint32_t ack;
    size_t hdr_len;
    uint8_t flags;
    uint16_t wnd;
    const uint8_t *payload;
    size_t payload_len;
    uint32_t seg_len;
    int listener_idx;
    void *app_ctx = NULL;
    const NetTcpCallbacks *cbs;
    NetTcpConn *conn;
    bool tx_ready = false;

    if (tcp == NULL || seg == NULL || len < NET_TCP_HDR_LEN) {
        if (tcp != NULL) {
            tcp->stats.rx_drop++;
        }
        return;
    }

    tcp->last_now_ms = now_ms;

    hdr_len = (size_t)((seg[12U] >> 4) & 0x0FU) * 4U;
    if (hdr_len < NET_TCP_HDR_LEN || hdr_len > len) {
        tcp->stats.rx_drop++;
        return;
    }

    if (net_transport_checksum(src_ip, dst_ip, NET_IP_PROTO_TCP,
                               seg, len) != 0U) {
        tcp->stats.rx_bad_csum++;
        tcp->stats.rx_drop++;
        return;
    }

    src_port = net_be16(seg + 0U);
    dst_port = net_be16(seg + 2U);
    seq = net_be32(seg + 4U);
    ack = net_be32(seg + 8U);
    flags = seg[13U];
    wnd = net_be16(seg + 14U);
    payload = seg + hdr_len;
    payload_len = len - hdr_len;
    seg_len = (uint32_t)payload_len +
              (((flags & TCP_FLAG_SYN) != 0U) ? 1U : 0U) +
              (((flags & TCP_FLAG_FIN) != 0U) ? 1U : 0U);

    conn = find_conn(tcp, src_ip, src_port, dst_port);

    if ((flags & TCP_FLAG_SYN) != 0U &&
        (flags & (TCP_FLAG_RST | TCP_FLAG_ACK)) == 0U) {
        listener_idx = find_listener_idx(tcp, dst_port);
        if (listener_idx < 0) {
            send_rst_for_segment(tcp, src_ip, dst_port, src_port,
                                 seq, ack, seg_len, flags, now_ms);
            return;
        }
        handle_syn(tcp, conn, (uint8_t)listener_idx, src_ip, src_port,
                   dst_port, seq, wnd, parse_mss_option(seg, hdr_len), now_ms);
        return;
    }

    if (conn == NULL) {
        send_rst_for_segment(tcp, src_ip, dst_port, src_port,
                             seq, ack, seg_len, flags, now_ms);
        return;
    }

    conn->ack_sent_in_step = false;

    if ((flags & TCP_FLAG_RST) != 0U) {
        if (conn->state == NET_TCP_SYN_SENT) {
            if ((flags & TCP_FLAG_ACK) == 0U || ack == conn->snd_nxt) {
                close_conn_slot(tcp, conn, true);
            }
            return;
        }
        if (conn->state != NET_TCP_TIME_WAIT &&
            rst_seq_acceptable(tcp, conn, seq)) {
            close_conn_slot(tcp, conn, true);
        }
        return;
    }

    if (conn->state == NET_TCP_SYN_SENT) {
        if ((flags & TCP_FLAG_SYN) != 0U &&
            (flags & TCP_FLAG_ACK) != 0U) {
            if (ack != conn->snd_una + 1U) {
                send_rst_for_segment(tcp, src_ip, dst_port, src_port,
                                     seq, ack, seg_len, flags, now_ms);
                return;
            }
            conn->snd_una = ack;
            conn->snd_nxt = ack;
            conn->rcv_nxt = seq + 1U;
            conn->peer_mss = parse_mss_option(seg, hdr_len);
            conn->snd_wnd = wnd;
            conn->tx_has_syn = false;
            conn->tx_in_flight = false;
            conn->retries = 0U;
            conn->rto_ms = NET_TCP_RTO_INITIAL_MS;
            conn->state = NET_TCP_ESTABLISHED;
            conn->last_activity_ms = now_ms;

            send_conn_ack(tcp, conn, now_ms);

            cbs = listener_callbacks(tcp, conn->listener_idx, &app_ctx);
            if (cbs != NULL && cbs->on_accept != NULL) {
                bool accepted = cbs->on_accept(app_ctx, conn);
                if (conn->state == NET_TCP_CLOSED) {
                    return;
                }
                if (!accepted) {
                    conn->app_open = false;
                    abort_conn_at(tcp, conn, now_ms);
                    return;
                }
            }
            if (payload_len > 0U || (flags & TCP_FLAG_FIN) != 0U) {
                conn->ack_sent_in_step = false;
                handle_conn_rx_data(tcp, conn, seq + 1U,
                                    (flags & TCP_FLAG_FIN) != 0U,
                                    payload, payload_len, now_ms);
            }
            return;
        }
        if ((flags & TCP_FLAG_ACK) != 0U && ack != conn->snd_nxt) {
            send_rst_for_segment(tcp, src_ip, dst_port, src_port,
                                 seq, ack, seg_len, flags, now_ms);
        }
        return;
    }

    if (conn->state == NET_TCP_SYN_RCVD) {
        if ((flags & TCP_FLAG_ACK) == 0U) {
            return;
        }
        if (ack != conn->snd_una + 1U) {
            send_rst_for_segment(tcp, src_ip, dst_port, src_port,
                                 seq, ack, seg_len, flags, now_ms);
            return;
        }
        conn->snd_una = ack;
        conn->snd_wnd = wnd;
        conn->tx_has_syn = false;
        conn->tx_in_flight = false;
        conn->retries = 0U;
        conn->rto_ms = NET_TCP_RTO_INITIAL_MS;
        conn->state = NET_TCP_ESTABLISHED;
        conn->last_activity_ms = now_ms;

        cbs = listener_callbacks(tcp, conn->listener_idx, &app_ctx);
        if (cbs != NULL && cbs->on_accept != NULL) {
            bool accepted = cbs->on_accept(app_ctx, conn);
            if (conn->state == NET_TCP_CLOSED) {
                return;
            }
            if (!accepted) {
                abort_conn_at(tcp, conn, now_ms);
                return;
            }
        }
        conn->app_open = true;

        if (payload_len > 0U || (flags & TCP_FLAG_FIN) != 0U) {
            conn->ack_sent_in_step = false;
            handle_conn_rx_data(tcp, conn, seq,
                                (flags & TCP_FLAG_FIN) != 0U,
                                payload, payload_len, now_ms);
        }
        return;
    }

    if ((flags & TCP_FLAG_ACK) == 0U) {
        return;
    }

    if (!process_conn_ack(tcp, conn, ack, wnd, now_ms, &tx_ready)) {
        return;
    }

    conn->ack_sent_in_step = false;
    handle_conn_rx_data(tcp, conn, seq, (flags & TCP_FLAG_FIN) != 0U,
                        payload, payload_len, now_ms);

    cbs = listener_callbacks(tcp, conn->listener_idx, &app_ctx);
    if (tx_ready &&
        (conn->state == NET_TCP_ESTABLISHED ||
         conn->state == NET_TCP_CLOSE_WAIT) &&
        !conn->tx_in_flight && !conn->fin_pending &&
        cbs != NULL && cbs->on_tx_ready != NULL) {
        cbs->on_tx_ready(app_ctx, conn);
    }
}

void net_tcp_init(NetTcp *tcp, NetCore *core, uint16_t listen_port,
                  const NetTcpCallbacks *cbs, void *app_ctx)
{
    if (tcp == NULL) {
        return;
    }
    memset(tcp, 0, sizeof(*tcp));
    tcp->core = core;
    tcp->next_ephemeral_port = TCP_EPHEMERAL_PORT_MIN;
    tcp->iss_seq = TCP_ISS_BASE;

    if (listen_port != 0U) {
        (void)net_tcp_add_listener(tcp, listen_port, 4U,
                                   NET_TCP_IDLE_TIMEOUT_MS, false,
                                   cbs, app_ctx);
    }

    if (core != NULL) {
        net_core_set_tcp_handler(core, on_tcp_segment, tcp);
    }
}

bool net_tcp_add_listener(NetTcp *tcp, uint16_t port, uint8_t max_conns,
                          uint32_t idle_timeout_ms, bool takeover_on_full,
                          const NetTcpCallbacks *cbs, void *app_ctx)
{
    NetTcpListener *l;

    if (tcp == NULL || port == 0U || max_conns == 0U ||
        max_conns > NET_TCP_MAX_CONNS) {
        return false;
    }
    if (find_listener_idx(tcp, port) >= 0) {
        return false;
    }
    if (tcp->listener_count >= NET_TCP_MAX_LISTENERS) {
        return false;
    }
    l = &tcp->listeners[tcp->listener_count];
    memset(l, 0, sizeof(*l));
    l->port = port;
    l->max_conns = max_conns;
    l->idle_timeout_ms = idle_timeout_ms;
    l->takeover_on_full = takeover_on_full;
    if (cbs != NULL) {
        l->cbs = *cbs;
    }
    l->app_ctx = app_ctx;
    tcp->listener_count++;
    return true;
}

void net_tcp_close_listener_conns(NetTcp *tcp, uint16_t port, uint32_t now_ms)
{
    int idx;
    size_t i;

    if (tcp == NULL) {
        return;
    }
    idx = find_listener_idx(tcp, port);
    if (idx < 0) {
        return;
    }
    tcp->last_now_ms = now_ms;
    for (i = 0U; i < NET_TCP_MAX_CONNS; i++) {
        NetTcpConn *c = &tcp->conns[i];
        if (c->state != NET_TCP_CLOSED &&
            c->state != NET_TCP_TIME_WAIT &&
            c->listener_idx == (uint8_t)idx) {
            net_tcp_close(tcp, c, now_ms);
        }
    }
}

NetTcpConn *net_tcp_connect(NetTcp *tcp, uint32_t remote_ip,
                            uint16_t remote_port, uint32_t idle_timeout_ms,
                            const NetTcpCallbacks *cbs, void *app_ctx,
                            uint32_t now_ms)
{
    NetTcpConn *conn;
    uint16_t local_port;
    uint32_t iss;

    if (tcp == NULL || tcp->core == NULL || !tcp->core->link_up ||
        remote_ip == 0U || remote_port == 0U || cbs == NULL) {
        return NULL;
    }
    if (has_active_client(tcp)) {
        return NULL;
    }

    local_port = alloc_ephemeral_port(tcp);
    if (local_port == 0U) {
        return NULL;
    }

    conn = alloc_conn_slot(tcp, now_ms);
    if (conn == NULL) {
        return NULL;
    }

    tcp->last_now_ms = now_ms;
    tcp->client_cbs = *cbs;
    tcp->client_app_ctx = app_ctx;

    iss = alloc_iss(tcp, now_ms);
    reset_conn_slot(conn);
    conn->listener_idx = NET_TCP_CLIENT_LISTENER;
    conn->user_ctx = NULL;
    conn->idle_timeout_ms = idle_timeout_ms;
    conn->state = NET_TCP_SYN_SENT;
    conn->app_open = true;
    conn->remote_ip = remote_ip;
    conn->remote_port = remote_port;
    conn->local_port = local_port;
    conn->peer_mss = NET_TCP_MSS;
    conn->snd_wnd = 0U;
    conn->snd_una = iss;
    conn->snd_nxt = iss + 1U;
    conn->rcv_nxt = 0U;
    conn->tx_has_syn = true;
    conn->tx_in_flight = true;
    conn->tx_time_ms = now_ms;
    conn->rto_ms = NET_TCP_RTO_INITIAL_MS;
    conn->retries = 0U;
    conn->last_activity_ms = now_ms;

    (void)send_conn_segment(tcp, conn, iss, TCP_FLAG_SYN,
                            true, NULL, 0U, now_ms);
    return conn;
}

bool net_tcp_can_send(const NetTcpConn *conn)
{
    if (conn == NULL) {
        return false;
    }
    if (conn->state != NET_TCP_ESTABLISHED &&
        conn->state != NET_TCP_CLOSE_WAIT) {
        return false;
    }
    return !conn->tx_in_flight && !conn->fin_pending;
}

bool net_tcp_send(NetTcp *tcp, NetTcpConn *conn, const uint8_t *data,
                  size_t len, uint32_t now_ms)
{
    if (tcp == NULL || conn == NULL || data == NULL ||
        len == 0U || len > NET_TCP_TX_BUF_SIZE) {
        return false;
    }
    if (tcp->core == NULL || !tcp->core->link_up) {
        return false;
    }
    if (!net_tcp_can_send(conn)) {
        return false;
    }

    tcp->last_now_ms = now_ms;
    memcpy(conn->tx_buf, data, len);
    conn->tx_len = (uint16_t)len;
    conn->tx_off = 0U;
    send_next_tx_chunk(tcp, conn, now_ms);
    return true;
}

void net_tcp_close(NetTcp *tcp, NetTcpConn *conn, uint32_t now_ms)
{
    if (tcp == NULL || conn == NULL) {
        return;
    }
    tcp->last_now_ms = now_ms;

    if (conn->state == NET_TCP_SYN_RCVD || conn->state == NET_TCP_SYN_SENT) {
        abort_conn_at(tcp, conn, now_ms);
        return;
    }
    if (conn->state != NET_TCP_ESTABLISHED &&
        conn->state != NET_TCP_CLOSE_WAIT) {
        return;
    }
    if (conn->tx_in_flight || conn->tx_off < conn->tx_len) {
        conn->fin_pending = true;
        return;
    }
    send_fin(tcp, conn, now_ms);
}

void net_tcp_abort(NetTcp *tcp, NetTcpConn *conn)
{
    if (tcp == NULL || conn == NULL || conn->state == NET_TCP_CLOSED) {
        return;
    }
    abort_conn_at(tcp, conn, tcp->last_now_ms);
}

void net_tcp_send_window_update(NetTcp *tcp, NetTcpConn *conn, uint32_t now_ms)
{
    if (tcp == NULL || conn == NULL) {
        return;
    }
    if (conn->state != NET_TCP_ESTABLISHED &&
        conn->state != NET_TCP_CLOSE_WAIT) {
        return;
    }
    tcp->last_now_ms = now_ms;
    send_conn_ack(tcp, conn, now_ms);
}

void net_tcp_on_link(NetTcp *tcp, bool up)
{
    size_t i;

    if (tcp == NULL || up) {
        return;
    }
    for (i = 0U; i < NET_TCP_MAX_CONNS; i++) {
        NetTcpConn *c = &tcp->conns[i];
        if (c->state != NET_TCP_CLOSED) {
            close_conn_slot(tcp, c, true);
        }
    }
}

void net_tcp_tick(NetTcp *tcp, uint32_t now_ms)
{
    size_t i;

    if (tcp == NULL) {
        return;
    }
    tcp->last_now_ms = now_ms;

    for (i = 0U; i < NET_TCP_MAX_CONNS; i++) {
        NetTcpConn *c = &tcp->conns[i];
        if (c->state == NET_TCP_CLOSED) {
            continue;
        }
        if (c->state == NET_TCP_TIME_WAIT) {
            if ((uint32_t)(now_ms - c->time_wait_start_ms) >= NET_TCP_TIME_WAIT_MS) {
                reset_conn_slot(c);
            }
            continue;
        }
        if (c->tx_in_flight) {
            if (!c->tx_has_syn && !c->tx_has_fin &&
                c->tx_seg_len == 0U && c->tx_off < c->tx_len) {
                if (c->idle_timeout_ms > 0U &&
                    (uint32_t)(now_ms - c->last_activity_ms) >= c->idle_timeout_ms) {
                    abort_conn_at(tcp, c, now_ms);
                }
                continue;
            }
            if ((uint32_t)(now_ms - c->tx_time_ms) >= c->rto_ms) {
                if (c->retries >= NET_TCP_MAX_RETRIES) {
                    if (c->state == NET_TCP_SYN_RCVD) {
                        reset_conn_slot(c);
                    } else if (c->state == NET_TCP_SYN_SENT) {
                        close_conn_slot(tcp, c, true);
                    } else {
                        abort_conn_at(tcp, c, now_ms);
                    }
                } else {
                    retransmit_conn(tcp, c, now_ms);
                    c->retries++;
                    c->tx_time_ms = now_ms;
                    if (c->rto_ms < NET_TCP_RTO_MAX_MS) {
                        uint32_t next_rto = c->rto_ms * 2U;
                        c->rto_ms = (next_rto > NET_TCP_RTO_MAX_MS)
                                    ? NET_TCP_RTO_MAX_MS
                                    : next_rto;
                    }
                    tcp->stats.retransmits++;
                }
            }
            continue;
        }
        if ((c->state == NET_TCP_ESTABLISHED ||
             c->state == NET_TCP_CLOSE_WAIT) &&
            c->idle_timeout_ms > 0U &&
            (uint32_t)(now_ms - c->last_activity_ms) >= c->idle_timeout_ms) {
            net_tcp_close(tcp, c, now_ms);
        } else if (c->state == NET_TCP_FIN_WAIT_2 &&
                   c->idle_timeout_ms > 0U &&
                   (uint32_t)(now_ms - c->last_activity_ms) >= c->idle_timeout_ms) {
            close_conn_slot(tcp, c, true);
        }
    }
}
