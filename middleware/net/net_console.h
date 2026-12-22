#ifndef NET_CONSOLE_H
#define NET_CONSOLE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "net_tcp.h"

#define NET_CONSOLE_PORT         2323U
#define NET_CONSOLE_LINE_MAX     256U
#define NET_CONSOLE_REPLAY_BYTES 2048U
#define NET_CONSOLE_TX_BUF_SIZE  1024U

typedef struct {
    uint32_t (*mirror_head_seq)(void *ctx);
    size_t (*mirror_read)(void *ctx, uint32_t *cursor, uint8_t *dst,
                          size_t cap, uint32_t *dropped_out);
    void (*exec_line)(void *ctx, const char *line);
} NetConsoleOps;

typedef enum {
    NET_CONSOLE_IAC_NORMAL = 0,
    NET_CONSOLE_IAC_CMD,
    NET_CONSOLE_IAC_OPT,
    NET_CONSOLE_IAC_SB,
    NET_CONSOLE_IAC_SB_IAC
} NetConsoleIacState;

typedef struct {
    NetTcp *tcp;
    NetConsoleOps ops;
    void *ops_ctx;
    NetTcpConn *conn;
    uint32_t cursor;
    NetConsoleIacState iac_state;
    uint16_t rx_len;
    uint16_t tx_len;
    bool rx_overflow;
    bool greeting_pending;
    bool overflow_notice_pending;
    bool suppress_initial_drop;
    bool ota_paused;
    uint8_t tx_buf[NET_CONSOLE_TX_BUF_SIZE];
    char rx_line[NET_CONSOLE_LINE_MAX];
} NetConsole;

void net_console_init(NetConsole *con, NetTcp *tcp,
                      const NetConsoleOps *ops, void *ops_ctx);
const NetTcpCallbacks *net_console_tcp_callbacks(void);
void net_console_poll(NetConsole *con, uint32_t now_ms);
void net_console_set_ota_active(NetConsole *con, bool active, uint32_t now_ms);
void net_console_resume(NetConsole *con);
uint32_t net_console_client_count(const NetConsole *con);

#endif /* NET_CONSOLE_H */
