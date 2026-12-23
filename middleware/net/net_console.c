#include "net_console.h"

#include <string.h>

#define TELNET_IAC          0xFFU
#define TELNET_SE           0xF0U
#define TELNET_SB           0xFAU
#define TELNET_WILL         0xFBU
#define TELNET_DONT         0xFEU

/* Worst-case length of "[netcon] dropped 4294967295 bytes\r\n" (35 B) + 1. */
#define NET_CONSOLE_DROP_RESERVE 36U

static const char k_greeting[] = "[netcon] connected (mp3player)\r\n";
static const char k_line_too_long[] = "[cmd] err - reason=line_too_long\r\n";

static void reset_session(NetConsole *con)
{
    con->conn = NULL;
    con->cursor = 0U;
    con->iac_state = NET_CONSOLE_IAC_NORMAL;
    con->rx_len = 0U;
    con->tx_len = 0U;
    con->rx_overflow = false;
    con->greeting_pending = false;
    con->overflow_notice_pending = false;
    con->suppress_initial_drop = false;
}

static size_t format_dropped_notice(char *out, size_t cap, uint32_t dropped)
{
    static const char prefix[] = "[netcon] dropped ";
    static const char suffix[] = " bytes\r\n";
    const size_t plen = sizeof(prefix) - 1U;
    const size_t slen = sizeof(suffix) - 1U;
    char digits[10];
    size_t dlen = 0U;
    size_t pos = 0U;

    if (dropped == 0U) {
        digits[dlen++] = '0';
    } else {
        while (dropped > 0U) {
            digits[dlen++] = (char)('0' + (dropped % 10U));
            dropped /= 10U;
        }
    }
    if (plen + dlen + slen > cap) {
        return 0U;
    }
    memcpy(out + pos, prefix, plen);
    pos += plen;
    while (dlen > 0U) {
        out[pos++] = digits[--dlen];
    }
    memcpy(out + pos, suffix, slen);
    pos += slen;
    return pos;
}

static void pump_tx(NetConsole *con, uint32_t now_ms)
{
    size_t rem;

    if (con == NULL || con->tcp == NULL || con->conn == NULL || con->ota_paused) {
        return;
    }
    if (!net_tcp_can_send(con->conn)) {
        return;
    }

    if (con->greeting_pending) {
        const size_t glen = sizeof(k_greeting) - 1U;
        if (NET_CONSOLE_TX_BUF_SIZE - con->tx_len >= glen) {
            memcpy(con->tx_buf + con->tx_len, k_greeting, glen);
            con->tx_len = (uint16_t)(con->tx_len + glen);
            con->greeting_pending = false;
        }
    }

    if (con->overflow_notice_pending) {
        const size_t olen = sizeof(k_line_too_long) - 1U;
        if (NET_CONSOLE_TX_BUF_SIZE - con->tx_len >= olen) {
            memcpy(con->tx_buf + con->tx_len, k_line_too_long, olen);
            con->tx_len = (uint16_t)(con->tx_len + olen);
            con->overflow_notice_pending = false;
        }
    }

    rem = NET_CONSOLE_TX_BUF_SIZE - (size_t)con->tx_len;
    if (con->ops.mirror_read != NULL && rem > NET_CONSOLE_DROP_RESERVE) {
        uint32_t dropped = 0U;
        size_t max_read = rem - NET_CONSOLE_DROP_RESERVE;
        size_t n = con->ops.mirror_read(con->ops_ctx, &con->cursor,
                                        con->tx_buf + con->tx_len,
                                        max_read, &dropped);
        if (con->suppress_initial_drop) {
            dropped = 0U;
            con->suppress_initial_drop = false;
        }
        if (dropped > 0U) {
            char notice[NET_CONSOLE_DROP_RESERVE];
            size_t nlen = format_dropped_notice(notice, sizeof(notice), dropped);
            if (nlen > 0U) {
                if (n > 0U) {
                    memmove(con->tx_buf + con->tx_len + nlen,
                            con->tx_buf + con->tx_len, n);
                }
                memcpy(con->tx_buf + con->tx_len, notice, nlen);
                con->tx_len = (uint16_t)(con->tx_len + nlen);
            }
        }
        con->tx_len = (uint16_t)(con->tx_len + n);
    }

    if (con->tx_len > 0U) {
        if (net_tcp_send(con->tcp, con->conn, con->tx_buf,
                         (size_t)con->tx_len, now_ms)) {
            con->tx_len = 0U;
        }
    }
}

static bool filter_telnet_byte(NetConsole *con, uint8_t byte)
{
    switch (con->iac_state) {
    case NET_CONSOLE_IAC_NORMAL:
        if (byte == TELNET_IAC) {
            con->iac_state = NET_CONSOLE_IAC_CMD;
            return false;
        }
        return true;

    case NET_CONSOLE_IAC_CMD:
        if (byte == TELNET_SB) {
            con->iac_state = NET_CONSOLE_IAC_SB;
        } else if (byte >= TELNET_WILL && byte <= TELNET_DONT) {
            con->iac_state = NET_CONSOLE_IAC_OPT;
        } else {
            con->iac_state = NET_CONSOLE_IAC_NORMAL;
        }
        return false;

    case NET_CONSOLE_IAC_OPT:
        con->iac_state = NET_CONSOLE_IAC_NORMAL;
        return false;

    case NET_CONSOLE_IAC_SB:
        if (byte == TELNET_IAC) {
            con->iac_state = NET_CONSOLE_IAC_SB_IAC;
        }
        return false;

    case NET_CONSOLE_IAC_SB_IAC:
        if (byte == TELNET_SE) {
            con->iac_state = NET_CONSOLE_IAC_NORMAL;
        } else {
            con->iac_state = NET_CONSOLE_IAC_SB;
        }
        return false;

    default:
        con->iac_state = NET_CONSOLE_IAC_NORMAL;
        return false;
    }
}

static void process_line_byte(NetConsole *con, uint8_t byte)
{
    if (byte == (uint8_t)'\r' || byte == 0x00U) {
        return;
    }
    if (byte == (uint8_t)'\n') {
        if (con->rx_overflow) {
            con->rx_overflow = false;
            con->rx_len = 0U;
            con->overflow_notice_pending = true;
            return;
        }
        if (con->rx_len == 0U) {
            return;
        }
        con->rx_line[con->rx_len] = '\0';
        con->rx_len = 0U;
        if (con->ops.exec_line != NULL) {
            con->ops.exec_line(con->ops_ctx, con->rx_line);
        }
        return;
    }
    if (con->rx_overflow) {
        return;
    }
    if (byte == 0x08U || byte == 0x7FU) {
        if (con->rx_len > 0U) {
            con->rx_len--;
        }
        return;
    }
    if (byte < 0x20U && byte != (uint8_t)'\t') {
        return;
    }
    if (con->rx_len >= NET_CONSOLE_LINE_MAX - 1U) {
        con->rx_overflow = true;
        con->rx_len = 0U;
        return;
    }
    con->rx_line[con->rx_len++] = (char)byte;
}

static bool console_on_accept(void *app_ctx, NetTcpConn *c)
{
    NetConsole *con = (NetConsole *)app_ctx;

    if (con == NULL || con->tcp == NULL || c == NULL) {
        return false;
    }
    if (con->ota_paused) {
        return false;
    }
    if (con->conn != NULL && con->conn != c) {
        return false;
    }

    reset_session(con);
    con->conn = c;
    c->user_ctx = con;
    con->greeting_pending = true;
    con->suppress_initial_drop = true;
    if (con->ops.mirror_head_seq != NULL) {
        con->cursor = con->ops.mirror_head_seq(con->ops_ctx) - NET_CONSOLE_REPLAY_BYTES;
    } else {
        con->cursor = 0U;
    }

    pump_tx(con, con->tcp->last_now_ms);
    return true;
}

static void console_on_rx(void *app_ctx, NetTcpConn *c,
                          const uint8_t *data, size_t len)
{
    NetConsole *con = (NetConsole *)app_ctx;
    size_t i;

    if (con == NULL || con->tcp == NULL || data == NULL || len == 0U) {
        return;
    }
    if (con->conn != c || con->ota_paused) {
        return;
    }

    for (i = 0U; i < len; i++) {
        if (filter_telnet_byte(con, data[i])) {
            process_line_byte(con, data[i]);
            if (con->conn != c || con->ota_paused) {
                return;
            }
        }
    }

    pump_tx(con, con->tcp->last_now_ms);
}

static void console_on_tx_ready(void *app_ctx, NetTcpConn *c)
{
    NetConsole *con = (NetConsole *)app_ctx;

    if (con == NULL || con->tcp == NULL || con->conn != c || con->ota_paused) {
        return;
    }
    pump_tx(con, con->tcp->last_now_ms);
}

static uint16_t console_rx_window(void *app_ctx, const NetTcpConn *c)
{
    (void)app_ctx;
    (void)c;
    return NET_TCP_MSS;
}

static void console_on_close(void *app_ctx, NetTcpConn *c, bool aborted)
{
    NetConsole *con = (NetConsole *)app_ctx;

    (void)aborted;
    if (con == NULL) {
        return;
    }
    if (con->conn == c) {
        reset_session(con);
    }
}

static const NetTcpCallbacks k_console_cbs = {
    console_on_accept,
    console_on_rx,
    console_on_tx_ready,
    console_rx_window,
    console_on_close
};

void net_console_init(NetConsole *con, NetTcp *tcp,
                      const NetConsoleOps *ops, void *ops_ctx)
{
    if (con == NULL) {
        return;
    }
    memset(con, 0, sizeof(*con));
    con->tcp = tcp;
    if (ops != NULL) {
        con->ops = *ops;
    }
    con->ops_ctx = ops_ctx;
    con->iac_state = NET_CONSOLE_IAC_NORMAL;
}

const NetTcpCallbacks *net_console_tcp_callbacks(void)
{
    return &k_console_cbs;
}

void net_console_poll(NetConsole *con, uint32_t now_ms)
{
    if (con == NULL || con->tcp == NULL || con->conn == NULL || con->ota_paused) {
        return;
    }
    if (con->conn->state == NET_TCP_CLOSE_WAIT) {
        net_tcp_close(con->tcp, con->conn, now_ms);
        return;
    }
    pump_tx(con, now_ms);
}

void net_console_set_ota_active(NetConsole *con, bool active, uint32_t now_ms)
{
    if (con == NULL) {
        return;
    }
    con->ota_paused = active;
    if (active) {
        if (con->tcp != NULL) {
            net_tcp_close_listener_conns(con->tcp, NET_CONSOLE_PORT, now_ms);
        }
        reset_session(con);
    }
}

void net_console_resume(NetConsole *con)
{
    if (con == NULL) {
        return;
    }
    con->ota_paused = false;
}

uint32_t net_console_client_count(const NetConsole *con)
{
    if (con == NULL || con->conn == NULL || con->ota_paused) {
        return 0U;
    }
    return 1U;
}
