#ifndef NET_TCP_H
#define NET_TCP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "net_core.h"

#define NET_TCP_MAX_CONNS       5U
#define NET_TCP_MAX_LISTENERS   2U
#define NET_TCP_CLIENT_LISTENER 0xFFU
#define NET_TCP_MSS             1460U
#define NET_TCP_TX_BUF_SIZE     1460U
#define NET_TCP_HDR_LEN         20U
#define NET_TCP_HDR_MAX_LEN     24U
#define NET_TCP_IDLE_TIMEOUT_MS 15000U
#define NET_TCP_OTA_TIMEOUT_MS  30000U
#define NET_TCP_TIME_WAIT_MS    2000U
#define NET_TCP_RTO_INITIAL_MS  250U
#define NET_TCP_RTO_MAX_MS      4000U
#define NET_TCP_MAX_RETRIES     5U

typedef struct NetTcpConn NetTcpConn;

typedef struct {
    bool (*on_accept)(void *app_ctx, NetTcpConn *c);
    void (*on_rx)(void *app_ctx, NetTcpConn *c, const uint8_t *data, size_t len);
    void (*on_tx_ready)(void *app_ctx, NetTcpConn *c);
    uint16_t (*rx_window)(void *app_ctx, const NetTcpConn *c);
    void (*on_close)(void *app_ctx, NetTcpConn *c, bool aborted);
} NetTcpCallbacks;

typedef enum {
    NET_TCP_CLOSED = 0,
    NET_TCP_SYN_RCVD,
    NET_TCP_SYN_SENT,
    NET_TCP_ESTABLISHED,
    NET_TCP_CLOSE_WAIT,
    NET_TCP_LAST_ACK,
    NET_TCP_FIN_WAIT_1,
    NET_TCP_FIN_WAIT_2,
    NET_TCP_CLOSING,
    NET_TCP_TIME_WAIT
} NetTcpState;

struct NetTcpConn {
    void *user_ctx;
    uint32_t idle_timeout_ms;
    uint8_t listener_idx;

    NetTcpState state;
    bool app_open;
    bool fin_pending;
    bool tx_in_flight;
    bool tx_has_syn;
    bool tx_has_fin;
    bool ack_sent_in_step;

    uint32_t remote_ip;
    uint16_t remote_port;
    uint16_t local_port;
    uint16_t peer_mss;
    uint16_t snd_wnd;

    uint32_t snd_una;
    uint32_t snd_nxt;
    uint32_t rcv_nxt;

    uint16_t tx_len;
    uint16_t tx_off;
    uint16_t tx_seg_len;
    uint32_t tx_time_ms;
    uint32_t rto_ms;
    uint8_t retries;

    uint32_t last_activity_ms;
    uint32_t time_wait_start_ms;

    uint8_t tx_buf[NET_TCP_TX_BUF_SIZE];
};

typedef struct {
    uint32_t rx_bad_csum;
    uint32_t rx_drop;
    uint32_t rst_tx;
    uint32_t retransmits;
    uint32_t tw_reclaimed;
} NetTcpStats;

typedef struct {
    uint16_t port;
    uint8_t max_conns;
    bool takeover_on_full;
    uint32_t idle_timeout_ms;
    NetTcpCallbacks cbs;
    void *app_ctx;
} NetTcpListener;

typedef struct {
    NetCore *core;
    uint8_t listener_count;
    NetTcpListener listeners[NET_TCP_MAX_LISTENERS];
    NetTcpCallbacks client_cbs;
    void *client_app_ctx;
    uint16_t next_ephemeral_port;
    uint32_t iss_seq;
    uint32_t last_now_ms;
    NetTcpConn conns[NET_TCP_MAX_CONNS];
    uint8_t tx_scratch[NET_TCP_HDR_MAX_LEN + NET_TCP_TX_BUF_SIZE];
    NetTcpStats stats;
} NetTcp;

void net_tcp_init(NetTcp *tcp, NetCore *core, uint16_t listen_port,
                  const NetTcpCallbacks *cbs, void *app_ctx);
bool net_tcp_add_listener(NetTcp *tcp, uint16_t port, uint8_t max_conns,
                          uint32_t idle_timeout_ms, bool takeover_on_full,
                          const NetTcpCallbacks *cbs, void *app_ctx);
void net_tcp_close_listener_conns(NetTcp *tcp, uint16_t port, uint32_t now_ms);
NetTcpConn *net_tcp_connect(NetTcp *tcp, uint32_t remote_ip,
                            uint16_t remote_port, uint32_t idle_timeout_ms,
                            const NetTcpCallbacks *cbs, void *app_ctx,
                            uint32_t now_ms);
bool net_tcp_can_send(const NetTcpConn *conn);
bool net_tcp_send(NetTcp *tcp, NetTcpConn *conn, const uint8_t *data,
                  size_t len, uint32_t now_ms);
void net_tcp_close(NetTcp *tcp, NetTcpConn *conn, uint32_t now_ms);
void net_tcp_abort(NetTcp *tcp, NetTcpConn *conn);
void net_tcp_send_window_update(NetTcp *tcp, NetTcpConn *conn, uint32_t now_ms);
void net_tcp_on_link(NetTcp *tcp, bool up);
void net_tcp_tick(NetTcp *tcp, uint32_t now_ms);

#endif /* NET_TCP_H */
