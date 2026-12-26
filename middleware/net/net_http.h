#ifndef NET_HTTP_H
#define NET_HTTP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "net_tcp.h"
#include "net_ws.h"

#define NET_HTTP_MAX_CONNS        4U
#define NET_HTTP_MAX_HDR_LEN      1024U
#define NET_HTTP_MAX_BODY_LEN     (NET_HTTP_MAX_HDR_LEN - 1U)
#define NET_HTTP_RESP_SCRATCH_LEN 4096U
#define NET_HTTP_HDR_SCRATCH_LEN  256U
#define NET_HTTP_TX_CHUNK_SIZE    1400U
#define NET_HTTP_METHOD_MAX       8U
#define NET_HTTP_PATH_MAX         64U
#define NET_HTTP_QUERY_MAX        128U
#define NET_HTTP_WS_IDLE_MS       60000U

typedef struct {
    size_t (*build_status_json)(void *ctx, char *out, size_t cap);
    size_t (*build_tracks_json)(void *ctx, const char *query, char *out, size_t cap);
    size_t (*build_stats_json)(void *ctx, char *out, size_t cap);
    size_t (*build_ota_status_json)(void *ctx, char *out, size_t cap);
    int (*handle_control)(void *ctx, const char *body, size_t body_len,
                          char *resp_json, size_t resp_cap);
    int (*ota_begin)(void *ctx, uint32_t content_length,
                     char *err_msg, size_t err_cap);
    int (*ota_write)(void *ctx, const uint8_t *data, size_t len,
                     char *err_msg, size_t err_cap);
    int (*ota_finish)(void *ctx, char *resp_json, size_t resp_cap);
    void (*ota_abort)(void *ctx);
    bool (*ota_busy_window_zero)(void *ctx);
    size_t (*build_console_json)(void *ctx, const char *query, char *out, size_t cap);
    int (*handle_console)(void *ctx, const char *body, size_t body_len,
                          char *resp_json, size_t resp_cap);
    size_t (*build_time_json)(void *ctx, char *out, size_t cap);
    int (*handle_time)(void *ctx, const char *body, size_t body_len,
                       char *resp_json, size_t resp_cap);
    size_t (*build_alarm_json)(void *ctx, char *out, size_t cap);
    int (*handle_alarm)(void *ctx, const char *body, size_t body_len,
                        char *resp_json, size_t resp_cap);
    size_t (*build_stream_json)(void *ctx, char *out, size_t cap);
    int (*handle_stream)(void *ctx, const char *body, size_t body_len,
                         char *resp_json, size_t resp_cap);
    bool (*ws_audio_accept)(void *ctx, int *http_status_out);
    void (*ws_audio_text)(void *ctx, const char *text, size_t len);
    void (*ws_audio_pcm)(void *ctx, const int16_t *pcm, uint32_t frames);
    uint16_t (*ws_audio_rx_window)(void *ctx);
    void (*ws_audio_close)(void *ctx);
    size_t (*build_sd_json)(void *ctx, char *out, size_t cap);
    int (*handle_sd_delete)(void *ctx, const char *body, size_t body_len,
                            char *resp_json, size_t resp_cap);
    int (*upload_begin)(void *ctx, const char *raw_query, size_t raw_query_len,
                        uint32_t content_length, char *err_msg, size_t err_cap);
    int (*upload_write)(void *ctx, const uint8_t *data, size_t len,
                        char *err_msg, size_t err_cap);
    int (*upload_finish)(void *ctx, char *resp_json, size_t resp_cap);
    void (*upload_abort)(void *ctx);
} NetHttpAppOps;

typedef struct {
    uint32_t requests;
    uint32_t responses_2xx;
    uint32_t responses_4xx;
    uint32_t responses_5xx;
    uint32_t ota_uploads;
    uint32_t ota_aborts;
    uint32_t bytes_tx;
    uint32_t bytes_rx;
} NetHttpStats;

typedef enum {
    NET_HTTP_CONN_IDLE = 0,
    NET_HTTP_CONN_RECV_HDR,
    NET_HTTP_CONN_RECV_BODY,
    NET_HTTP_CONN_RECV_OTA,
    NET_HTTP_CONN_RECV_UPLOAD,
    NET_HTTP_CONN_WS_AUDIO,
    NET_HTTP_CONN_WAIT_TX_BUF,
    NET_HTTP_CONN_SEND_RESP,
    NET_HTTP_CONN_CLOSING
} NetHttpConnState;

typedef enum {
    NET_HTTP_ROUTE_NONE = 0,
    NET_HTTP_ROUTE_STATUS,
    NET_HTTP_ROUTE_TRACKS,
    NET_HTTP_ROUTE_STATS,
    NET_HTTP_ROUTE_OTA_STATUS,
    NET_HTTP_ROUTE_CONTROL,
    NET_HTTP_ROUTE_CONSOLE_GET,
    NET_HTTP_ROUTE_CONSOLE_POST,
    NET_HTTP_ROUTE_TIME_GET,
    NET_HTTP_ROUTE_TIME_POST,
    NET_HTTP_ROUTE_ALARM_GET,
    NET_HTTP_ROUTE_ALARM_POST,
    NET_HTTP_ROUTE_STREAM_GET,
    NET_HTTP_ROUTE_STREAM_POST,
    NET_HTTP_ROUTE_SD_GET,
    NET_HTTP_ROUTE_SD_DELETE
} NetHttpRoute;

typedef struct {
    NetHttpConnState state;
    NetHttpRoute pending_route;
    NetTcpConn *tcp_conn;

    bool has_content_length;
    bool expect_continue;
    bool continue_pending;
    bool ota_finished;      /* Also tracks NET_HTTP_CONN_RECV_UPLOAD (mutually exclusive). */
    bool uses_json_scratch;

    uint32_t content_length;
    uint32_t ota_received;  /* Also tracks NET_HTTP_CONN_RECV_UPLOAD (mutually exclusive). */
    size_t buf_len;
    size_t hdr_len;
    size_t hdr_off;
    const uint8_t *body_ptr;
    size_t body_len;
    size_t body_off;

    char method[NET_HTTP_METHOD_MAX];
    char path[NET_HTTP_PATH_MAX];
    char query[NET_HTTP_QUERY_MAX];
    uint8_t buf[NET_HTTP_MAX_HDR_LEN];
    char resp_hdr[NET_HTTP_HDR_SCRATCH_LEN];
} NetHttpConn;

typedef struct {
    NetTcp *tcp;
    NetHttpAppOps ops;
    void *app_ctx;
    const uint8_t *webui_gz;
    size_t webui_len;
    NetHttpConn *json_owner;
    NetHttpConn *ota_conn;
    NetHttpConn *upload_conn;
    NetHttpConn *ws_conn;
    NetWsParser ws_parser;
    NetHttpConn conns[NET_HTTP_MAX_CONNS];
    char json_scratch[NET_HTTP_RESP_SCRATCH_LEN];
    uint8_t tx_chunk[NET_HTTP_TX_CHUNK_SIZE];
    NetHttpStats stats;
} NetHttp;

void net_http_init(NetHttp *http, NetTcp *tcp, const NetHttpAppOps *ops, void *app_ctx);
const NetTcpCallbacks *net_http_tcp_callbacks(void);
void net_http_set_webui_asset(NetHttp *http, const uint8_t *gzip_data, size_t gzip_len);
size_t net_http_json_escape(char *dst, size_t dst_cap, const char *src);
bool net_http_query_param(const char *query, const char *key, char *out, size_t cap);
bool net_http_json_get_str(const char *json, const char *key, char *out, size_t cap);
bool net_http_json_get_int(const char *json, const char *key, int32_t *out);
/*
 * Closes the active /ws/audio connection if any.
 * Clears http->ws_conn and transitions the slot to CLOSING before closing TCP
 * and invoking ops.ws_audio_close(); callbacks must not call this recursively.
 * On a 2nd /ws/audio upgrade, the old ws_conn is closed (invoking
 * ops.ws_audio_close()) before ops.ws_audio_accept() is called for the new one.
 */
void net_http_close_ws_audio(NetHttp *http, uint32_t now_ms);
/* Polls active HTTP/WebSocket connections (e.g., closes peer FIN in CLOSE_WAIT). */
void net_http_poll(NetHttp *http, uint32_t now_ms);
/* Emits a TCP window update if /ws/audio is open and rx_window() > 0. */
void net_http_ws_audio_wake_window(NetHttp *http, uint32_t now_ms);
const NetHttpStats *net_http_stats(const NetHttp *http);

#endif /* NET_HTTP_H */
