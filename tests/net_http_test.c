#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "net_core.h"
#include "net_http.h"
#include "net_tcp.h"
#include "net_webui_asset.h"
#include "net_ws.h"

#define TEST_MAX_TX_FRAMES 32U

_Static_assert(NET_HTTP_MAX_CONNS == 4U, "NET_HTTP_MAX_CONNS must remain 4");
_Static_assert(NET_TCP_MAX_CONNS == 5U, "NET_TCP_MAX_CONNS expected to be 5");
#define TEST_IP(a, b, c, d) \
    (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | ((uint32_t)(c) << 8) | (uint32_t)(d))

#define TCP_FL_FIN 0x01U
#define TCP_FL_SYN 0x02U
#define TCP_FL_RST 0x04U
#define TCP_FL_PSH 0x08U
#define TCP_FL_ACK 0x10U

typedef struct {
    size_t count;
    size_t lens[TEST_MAX_TX_FRAMES];
    uint8_t frames[TEST_MAX_TX_FRAMES][NET_FRAME_MAX];
} CaptureTx;

typedef struct {
    uint16_t src_port;
    uint16_t dst_port;
    uint32_t seq;
    uint32_t ack;
    uint8_t flags;
    uint16_t wnd;
    const uint8_t *payload;
    size_t payload_len;
} ParsedTcp;

typedef struct {
    uint16_t port;
    uint32_t cli_seq;
    uint32_t srv_seq;
    uint8_t rx_buf[16384];
    size_t rx_len;
    size_t rx_segments;
    bool got_fin;
    bool got_rst;
    uint16_t last_wnd;
} FakeClient;

typedef struct {
    char status_json[4096];
    char tracks_json[4096];
    char last_query[128];
    char stats_json[512];
    char ota_status_json[256];

    uint32_t control_calls;
    char last_control_body[1024];
    size_t last_control_len;
    int control_status;
    char control_resp[256];

    uint32_t ota_begin_calls;
    uint32_t ota_begin_len;
    int ota_begin_status;
    char ota_begin_err[96];

    uint32_t ota_write_calls;
    uint8_t ota_buf[8192];
    size_t ota_pos;
    int ota_write_status;
    char ota_write_err[96];
    int ota_write_fail_at_call;

    uint32_t ota_finish_calls;
    int ota_finish_status;
    char ota_finish_resp[256];

    uint32_t ota_abort_calls;
    bool ota_busy_zero;

    char console_json[4096];
    uint32_t console_get_calls;
    char last_console_query[128];

    uint32_t console_post_calls;
    char last_console_body[1024];
    size_t last_console_len;
    int console_post_status;
    char console_post_resp[256];

    char time_json[512];
    uint32_t time_get_calls;

    uint32_t time_post_calls;
    char last_time_body[1024];
    size_t last_time_len;
    int time_post_status;
    char time_post_resp[256];

    char alarm_json[512];
    uint32_t alarm_get_calls;

    uint32_t alarm_post_calls;
    char last_alarm_body[1024];
    size_t last_alarm_len;
    int alarm_post_status;
    char alarm_post_resp[256];

    char stream_json[512];
    uint32_t stream_get_calls;

    uint32_t stream_post_calls;
    char last_stream_body[1024];
    size_t last_stream_len;
    int stream_post_status;
    char stream_post_resp[256];

    uint32_t ws_accept_calls;
    bool ws_accept_allow;
    int ws_accept_status;
    bool ws_active;
    uint32_t ws_text_calls;
    char ws_last_text[257];
    uint32_t ws_pcm_calls;
    int16_t ws_pcm[64];
    uint32_t ws_pcm_frames;
    uint16_t ws_rx_wnd;
    uint32_t ws_close_calls;
    char ws_events[128];
    size_t ws_events_len;
    NetHttp *ws_close_on_text_http;
    bool ws_close_on_text;
    uint32_t ws_close_on_text_now;

    char sd_json[512];
    uint32_t sd_get_calls;

    uint32_t sd_delete_calls;
    char last_sd_delete_body[1024];
    size_t last_sd_delete_len;
    int sd_delete_status;
    char sd_delete_resp[256];

    uint32_t upload_begin_calls;
    uint32_t upload_begin_len;
    char upload_last_query[1024];
    size_t upload_last_query_len;
    int upload_begin_status;
    char upload_begin_err[96];

    uint32_t upload_write_calls;
    uint8_t upload_buf[8192];
    size_t upload_pos;
    int upload_write_status;
    char upload_write_err[96];
    int upload_write_fail_at_call;

    uint32_t upload_finish_calls;
    int upload_finish_status;
    char upload_finish_resp[256];

    uint32_t upload_abort_calls;
    NetHttp *upload_abort_check_http;
    NetHttpConn *upload_abort_check_conn;
    bool upload_abort_saw_detached;
} MockApp;

static const uint8_t k_our_mac[6] = { 0x02U, 0x11U, 0x22U, 0x33U, 0x44U, 0x55U };
static const uint8_t k_peer_mac[6] = { 0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU, 0x01U };
static const uint32_t k_our_ip = TEST_IP(192, 168, 1, 42);
static const uint32_t k_mask = TEST_IP(255, 255, 255, 0);
static const uint32_t k_gw_ip = TEST_IP(192, 168, 1, 1);
static const uint32_t k_peer_ip = TEST_IP(192, 168, 1, 100);
static const uint16_t k_http_port = 80U;

static bool capture_tx_fn(void *ctx, const uint8_t *frame, size_t len)
{
    CaptureTx *tx = (CaptureTx *)ctx;
    assert(tx->count < TEST_MAX_TX_FRAMES);
    assert(len <= NET_FRAME_MAX);
    tx->lens[tx->count] = len;
    memcpy(tx->frames[tx->count], frame, len);
    tx->count++;
    return true;
}

static size_t copy_str(char *out, size_t cap, const char *s)
{
    size_t n;
    if (out == NULL || cap == 0U || s == NULL) {
        return 0U;
    }
    n = strlen(s);
    if (n >= cap) {
        return 0U;
    }
    memcpy(out, s, n + 1U);
    return n;
}

static size_t mock_build_status(void *ctx, char *out, size_t cap)
{
    MockApp *app = (MockApp *)ctx;
    return copy_str(out, cap, app->status_json);
}

static size_t mock_build_tracks(void *ctx, const char *query, char *out, size_t cap)
{
    MockApp *app = (MockApp *)ctx;
    if (query != NULL) {
        (void)copy_str(app->last_query, sizeof(app->last_query), query);
    } else {
        app->last_query[0] = '\0';
    }
    return copy_str(out, cap, app->tracks_json);
}

static size_t mock_build_stats(void *ctx, char *out, size_t cap)
{
    MockApp *app = (MockApp *)ctx;
    return copy_str(out, cap, app->stats_json);
}

static size_t mock_build_ota_status(void *ctx, char *out, size_t cap)
{
    MockApp *app = (MockApp *)ctx;
    return copy_str(out, cap, app->ota_status_json);
}

static int mock_handle_control(void *ctx, const char *body, size_t body_len,
                               char *resp_json, size_t resp_cap)
{
    MockApp *app = (MockApp *)ctx;
    app->control_calls++;
    assert(body_len < sizeof(app->last_control_body));
    memcpy(app->last_control_body, body, body_len);
    app->last_control_body[body_len] = '\0';
    app->last_control_len = body_len;
    (void)copy_str(resp_json, resp_cap, app->control_resp);
    return app->control_status;
}

static int mock_ota_begin(void *ctx, uint32_t content_length,
                          char *err_msg, size_t err_cap)
{
    MockApp *app = (MockApp *)ctx;
    app->ota_begin_calls++;
    app->ota_begin_len = content_length;
    if (app->ota_begin_status != 200) {
        (void)copy_str(err_msg, err_cap, app->ota_begin_err);
    }
    return app->ota_begin_status;
}

static int mock_ota_write(void *ctx, const uint8_t *data, size_t len,
                          char *err_msg, size_t err_cap)
{
    MockApp *app = (MockApp *)ctx;
    app->ota_write_calls++;
    if (app->ota_write_fail_at_call > 0 &&
        (int)app->ota_write_calls == app->ota_write_fail_at_call) {
        (void)copy_str(err_msg, err_cap, app->ota_write_err);
        return app->ota_write_status;
    }
    assert(app->ota_pos + len <= sizeof(app->ota_buf));
    memcpy(app->ota_buf + app->ota_pos, data, len);
    app->ota_pos += len;
    return 200;
}

static int mock_ota_finish(void *ctx, char *resp_json, size_t resp_cap)
{
    MockApp *app = (MockApp *)ctx;
    app->ota_finish_calls++;
    (void)copy_str(resp_json, resp_cap, app->ota_finish_resp);
    return app->ota_finish_status;
}

static void mock_ota_abort(void *ctx)
{
    MockApp *app = (MockApp *)ctx;
    app->ota_abort_calls++;
}

static bool mock_ota_busy_window_zero(void *ctx)
{
    MockApp *app = (MockApp *)ctx;
    return app->ota_busy_zero;
}

static size_t mock_build_console(void *ctx, const char *query, char *out, size_t cap)
{
    MockApp *app = (MockApp *)ctx;
    app->console_get_calls++;
    if (query != NULL) {
        (void)copy_str(app->last_console_query, sizeof(app->last_console_query), query);
    } else {
        app->last_console_query[0] = '\0';
    }
    return copy_str(out, cap, app->console_json);
}

static int mock_handle_console(void *ctx, const char *body, size_t body_len,
                               char *resp_json, size_t resp_cap)
{
    MockApp *app = (MockApp *)ctx;
    app->console_post_calls++;
    assert(body_len < sizeof(app->last_console_body));
    memcpy(app->last_console_body, body, body_len);
    app->last_console_body[body_len] = '\0';
    app->last_console_len = body_len;
    (void)copy_str(resp_json, resp_cap, app->console_post_resp);
    return app->console_post_status;
}

static size_t mock_build_time(void *ctx, char *out, size_t cap)
{
    MockApp *app = (MockApp *)ctx;
    app->time_get_calls++;
    return copy_str(out, cap, app->time_json);
}

static int mock_handle_time(void *ctx, const char *body, size_t body_len,
                            char *resp_json, size_t resp_cap)
{
    MockApp *app = (MockApp *)ctx;
    app->time_post_calls++;
    assert(body_len < sizeof(app->last_time_body));
    memcpy(app->last_time_body, body, body_len);
    app->last_time_body[body_len] = '\0';
    app->last_time_len = body_len;
    (void)copy_str(resp_json, resp_cap, app->time_post_resp);
    return app->time_post_status;
}

static size_t mock_build_alarm(void *ctx, char *out, size_t cap)
{
    MockApp *app = (MockApp *)ctx;
    app->alarm_get_calls++;
    return copy_str(out, cap, app->alarm_json);
}

static int mock_handle_alarm(void *ctx, const char *body, size_t body_len,
                             char *resp_json, size_t resp_cap)
{
    MockApp *app = (MockApp *)ctx;
    app->alarm_post_calls++;
    assert(body_len < sizeof(app->last_alarm_body));
    memcpy(app->last_alarm_body, body, body_len);
    app->last_alarm_body[body_len] = '\0';
    app->last_alarm_len = body_len;
    (void)copy_str(resp_json, resp_cap, app->alarm_post_resp);
    return app->alarm_post_status;
}

static void record_ws_event(MockApp *app, char ev)
{
    if (app->ws_events_len + 1U < sizeof(app->ws_events)) {
        app->ws_events[app->ws_events_len++] = ev;
        app->ws_events[app->ws_events_len] = '\0';
    }
}

static size_t mock_build_stream(void *ctx, char *out, size_t cap)
{
    MockApp *app = (MockApp *)ctx;
    app->stream_get_calls++;
    return copy_str(out, cap, app->stream_json);
}

static int mock_handle_stream(void *ctx, const char *body, size_t body_len,
                              char *resp_json, size_t resp_cap)
{
    MockApp *app = (MockApp *)ctx;
    app->stream_post_calls++;
    assert(body_len < sizeof(app->last_stream_body));
    memcpy(app->last_stream_body, body, body_len);
    app->last_stream_body[body_len] = '\0';
    app->last_stream_len = body_len;
    (void)copy_str(resp_json, resp_cap, app->stream_post_resp);
    return app->stream_post_status;
}

static bool mock_ws_accept(void *ctx, int *http_status_out)
{
    MockApp *app = (MockApp *)ctx;
    app->ws_accept_calls++;
    record_ws_event(app, 'A');
    if (!app->ws_accept_allow) {
        if (http_status_out != NULL) {
            *http_status_out = app->ws_accept_status;
        }
        return false;
    }
    app->ws_active = true;
    return true;
}

static void mock_ws_text(void *ctx, const char *text, size_t len)
{
    MockApp *app = (MockApp *)ctx;
    app->ws_text_calls++;
    assert(len < sizeof(app->ws_last_text));
    memcpy(app->ws_last_text, text, len);
    app->ws_last_text[len] = '\0';
    if (app->ws_close_on_text && app->ws_close_on_text_http != NULL) {
        app->ws_close_on_text = false;
        net_http_close_ws_audio(app->ws_close_on_text_http, app->ws_close_on_text_now);
    }
}

static void mock_ws_pcm(void *ctx, const int16_t *pcm, uint32_t frames)
{
    MockApp *app = (MockApp *)ctx;
    size_t samples = (size_t)frames * 2U;
    app->ws_pcm_calls++;
    assert((size_t)app->ws_pcm_frames * 2U + samples <= sizeof(app->ws_pcm) / sizeof(app->ws_pcm[0]));
    memcpy(app->ws_pcm + (size_t)app->ws_pcm_frames * 2U, pcm, samples * sizeof(int16_t));
    app->ws_pcm_frames += frames;
}

static uint16_t mock_ws_rx_window(void *ctx)
{
    MockApp *app = (MockApp *)ctx;
    return app->ws_rx_wnd;
}

static void mock_ws_close(void *ctx)
{
    MockApp *app = (MockApp *)ctx;
    app->ws_close_calls++;
    app->ws_active = false;
    record_ws_event(app, 'C');
}

static size_t mock_build_sd(void *ctx, char *out, size_t cap)
{
    MockApp *app = (MockApp *)ctx;
    app->sd_get_calls++;
    return copy_str(out, cap, app->sd_json);
}

static int mock_handle_sd_delete(void *ctx, const char *body, size_t body_len,
                                 char *resp_json, size_t resp_cap)
{
    MockApp *app = (MockApp *)ctx;
    app->sd_delete_calls++;
    assert(body_len < sizeof(app->last_sd_delete_body));
    memcpy(app->last_sd_delete_body, body, body_len);
    app->last_sd_delete_body[body_len] = '\0';
    app->last_sd_delete_len = body_len;
    (void)copy_str(resp_json, resp_cap, app->sd_delete_resp);
    return app->sd_delete_status;
}

static int mock_upload_begin(void *ctx, const char *raw_query, size_t raw_query_len,
                             uint32_t content_length, char *err_msg, size_t err_cap)
{
    MockApp *app = (MockApp *)ctx;
    app->upload_begin_calls++;
    app->upload_begin_len = content_length;
    assert(raw_query_len < sizeof(app->upload_last_query));
    if (raw_query_len > 0U) {
        memcpy(app->upload_last_query, raw_query, raw_query_len);
    }
    app->upload_last_query[raw_query_len] = '\0';
    app->upload_last_query_len = raw_query_len;
    (void)copy_str(err_msg, err_cap, app->upload_begin_err);
    return app->upload_begin_status;
}

static int mock_upload_write(void *ctx, const uint8_t *data, size_t len,
                             char *err_msg, size_t err_cap)
{
    MockApp *app = (MockApp *)ctx;
    app->upload_write_calls++;
    if (app->upload_write_fail_at_call > 0 &&
        (int)app->upload_write_calls == app->upload_write_fail_at_call) {
        (void)copy_str(err_msg, err_cap, app->upload_write_err);
        return app->upload_write_status;
    }
    assert(app->upload_pos + len <= sizeof(app->upload_buf));
    memcpy(app->upload_buf + app->upload_pos, data, len);
    app->upload_pos += len;
    return 200;
}

static int mock_upload_finish(void *ctx, char *resp_json, size_t resp_cap)
{
    MockApp *app = (MockApp *)ctx;
    app->upload_finish_calls++;
    (void)copy_str(resp_json, resp_cap, app->upload_finish_resp);
    return app->upload_finish_status;
}

static void mock_upload_abort(void *ctx)
{
    MockApp *app = (MockApp *)ctx;
    app->upload_abort_calls++;
    if (app->upload_abort_check_http != NULL) {
        bool detached = (app->upload_abort_check_http->upload_conn == NULL);
        if (app->upload_abort_check_conn != NULL) {
            detached = detached &&
                       (app->upload_abort_check_conn->state == NET_HTTP_CONN_IDLE);
        }
        app->upload_abort_saw_detached = detached;
    }
}

static const NetHttpAppOps k_ops = {
    mock_build_status,
    mock_build_tracks,
    mock_build_stats,
    mock_build_ota_status,
    mock_handle_control,
    mock_ota_begin,
    mock_ota_write,
    mock_ota_finish,
    mock_ota_abort,
    mock_ota_busy_window_zero,
    mock_build_console,
    mock_handle_console,
    mock_build_time,
    mock_handle_time,
    mock_build_alarm,
    mock_handle_alarm,
    mock_build_stream,
    mock_handle_stream,
    mock_ws_accept,
    mock_ws_text,
    mock_ws_pcm,
    mock_ws_rx_window,
    mock_ws_close,
    mock_build_sd,
    mock_handle_sd_delete,
    mock_upload_begin,
    mock_upload_write,
    mock_upload_finish,
    mock_upload_abort
};

static size_t build_tcp_frame(uint8_t *out, uint32_t src_ip, uint32_t dst_ip,
                              uint16_t src_port, uint16_t dst_port,
                              uint32_t seq, uint32_t ack, uint8_t flags,
                              uint16_t wnd, const uint8_t *payload,
                              size_t payload_len)
{
    size_t tcp_len = 20U + payload_len;
    size_t ip_len = 20U + tcp_len;
    uint8_t *ip = out + 14U;
    uint8_t *seg = ip + 20U;
    uint16_t csum;

    assert(14U + ip_len <= NET_FRAME_MAX);
    memcpy(out + 0U, k_our_mac, 6U);
    memcpy(out + 6U, k_peer_mac, 6U);
    net_put_be16(out + 12U, 0x0800U);

    ip[0U] = 0x45U;
    ip[1U] = 0U;
    net_put_be16(ip + 2U, (uint16_t)ip_len);
    net_put_be16(ip + 4U, 0x0001U);
    net_put_be16(ip + 6U, 0U);
    ip[8U] = 64U;
    ip[9U] = NET_IP_PROTO_TCP;
    net_put_be16(ip + 10U, 0U);
    net_put_be32(ip + 12U, src_ip);
    net_put_be32(ip + 16U, dst_ip);
    csum = net_ipv4_checksum(ip, 20U);
    net_put_be16(ip + 10U, csum);

    net_put_be16(seg + 0U, src_port);
    net_put_be16(seg + 2U, dst_port);
    net_put_be32(seg + 4U, seq);
    net_put_be32(seg + 8U, ack);
    seg[12U] = 0x50U;
    seg[13U] = flags;
    net_put_be16(seg + 14U, wnd);
    net_put_be16(seg + 16U, 0U);
    net_put_be16(seg + 18U, 0U);
    if (payload_len > 0U) {
        memcpy(seg + 20U, payload, payload_len);
    }
    csum = net_transport_checksum(src_ip, dst_ip, NET_IP_PROTO_TCP, seg, tcp_len);
    net_put_be16(seg + 16U, csum);
    return 14U + ip_len;
}

static ParsedTcp parse_tx_tcp(const CaptureTx *tx, size_t idx)
{
    ParsedTcp p;
    const uint8_t *ip = tx->frames[idx] + 14U;
    const uint8_t *seg = ip + 20U;
    uint16_t ip_total = net_be16(ip + 2U);
    size_t tcp_len = (size_t)(ip_total - 20U);
    size_t hdr_len;

    memset(&p, 0, sizeof(p));
    assert(idx < tx->count);
    assert(net_be16(tx->frames[idx] + 12U) == 0x0800U);
    assert(ip[9U] == NET_IP_PROTO_TCP);
    assert(net_ipv4_checksum(ip, 20U) == 0U);
    assert(net_transport_checksum(net_be32(ip + 12U), net_be32(ip + 16U),
                                  NET_IP_PROTO_TCP, seg, tcp_len) == 0U);

    hdr_len = (size_t)((seg[12U] >> 4) & 0x0FU) * 4U;
    p.src_port = net_be16(seg + 0U);
    p.dst_port = net_be16(seg + 2U);
    p.seq = net_be32(seg + 4U);
    p.ack = net_be32(seg + 8U);
    p.flags = seg[13U];
    p.wnd = net_be16(seg + 14U);
    p.payload = seg + hdr_len;
    p.payload_len = tcp_len - hdr_len;
    return p;
}

static void inject_tcp(NetCore *core, uint16_t src_port, uint32_t seq,
                       uint32_t ack, uint8_t flags, const uint8_t *payload,
                       size_t len, uint32_t now_ms)
{
    uint8_t frame[NET_FRAME_MAX];
    size_t n = build_tcp_frame(frame, k_peer_ip, k_our_ip, src_port, k_http_port,
                               seq, ack, flags, 8192U, payload, len);
    net_core_rx_frame(core, frame, n, now_ms);
}

static void drain_tx_for_client(NetCore *core, CaptureTx *tx, FakeClient *cli,
                                bool auto_ack, uint32_t *now_ms)
{
    size_t processed = 0U;
    while (processed < tx->count) {
        size_t batch = tx->count;
        size_t i;
        bool need_ack = false;
        bool need_fin = false;
        for (i = processed; i < batch; i++) {
            ParsedTcp p = parse_tx_tcp(tx, i);
            if (p.dst_port != cli->port) {
                continue;
            }
            cli->last_wnd = p.wnd;
            if ((p.flags & TCP_FL_RST) != 0U) {
                cli->got_rst = true;
            }
            if ((p.flags & TCP_FL_SYN) != 0U) {
                cli->srv_seq = p.seq + 1U;
            }
            if (p.payload_len > 0U && p.seq == cli->srv_seq) {
                assert(cli->rx_len + p.payload_len <= sizeof(cli->rx_buf));
                memcpy(cli->rx_buf + cli->rx_len, p.payload, p.payload_len);
                cli->rx_len += p.payload_len;
                cli->rx_segments++;
                cli->srv_seq += (uint32_t)p.payload_len;
                need_ack = true;
            }
            if ((p.flags & TCP_FL_FIN) != 0U && p.seq == cli->srv_seq) {
                cli->got_fin = true;
                cli->srv_seq += 1U;
                need_ack = true;
                need_fin = true;
            }
        }
        processed = batch;
        if (auto_ack && need_ack && !cli->got_rst) {
            uint8_t fl = (uint8_t)(TCP_FL_ACK | (need_fin ? TCP_FL_FIN : 0U));
            *now_ms += 1U;
            inject_tcp(core, cli->port, cli->cli_seq, cli->srv_seq,
                       fl, NULL, 0U, *now_ms);
            if (need_fin) {
                cli->cli_seq += 1U;
            }
        }
    }
    tx->count = 0U;
}

static void client_connect(NetCore *core, CaptureTx *tx, FakeClient *cli,
                           uint16_t port, uint32_t isn, uint32_t *now_ms)
{
    memset(cli, 0, sizeof(*cli));
    cli->port = port;
    cli->cli_seq = isn;
    tx->count = 0U;
    inject_tcp(core, port, cli->cli_seq, 0U, TCP_FL_SYN, NULL, 0U, *now_ms);
    cli->cli_seq += 1U;
    drain_tx_for_client(core, tx, cli, false, now_ms);
    *now_ms += 1U;
    inject_tcp(core, port, cli->cli_seq, cli->srv_seq, TCP_FL_ACK, NULL, 0U, *now_ms);
    drain_tx_for_client(core, tx, cli, true, now_ms);
}

static void client_send(NetCore *core, CaptureTx *tx, FakeClient *cli,
                        const uint8_t *data, size_t len, bool auto_ack,
                        uint32_t *now_ms)
{
    tx->count = 0U;
    inject_tcp(core, cli->port, cli->cli_seq, cli->srv_seq,
               TCP_FL_PSH | TCP_FL_ACK, data, len, *now_ms);
    cli->cli_seq += (uint32_t)len;
    drain_tx_for_client(core, tx, cli, auto_ack, now_ms);
}

static void client_send_str(NetCore *core, CaptureTx *tx, FakeClient *cli,
                            const char *s, bool auto_ack, uint32_t *now_ms)
{
    client_send(core, tx, cli, (const uint8_t *)s, strlen(s), auto_ack, now_ms);
}

static const uint8_t *find_http_body(const FakeClient *cli, size_t *out_hdr_len,
                                     size_t *out_body_len)
{
    size_t i;
    for (i = 0U; i + 3U < cli->rx_len; i++) {
        if (cli->rx_buf[i] == '\r' && cli->rx_buf[i + 1U] == '\n' &&
            cli->rx_buf[i + 2U] == '\r' && cli->rx_buf[i + 3U] == '\n') {
            *out_hdr_len = i + 4U;
            *out_body_len = cli->rx_len - (i + 4U);
            return cli->rx_buf + i + 4U;
        }
    }
    return NULL;
}

static void setup_env(NetCore *core, NetTcp *tcp, NetHttp *http,
                      CaptureTx *tx, MockApp *app)
{
    uint8_t arp[60];

    memset(tx, 0, sizeof(*tx));
    memset(app, 0, sizeof(*app));
    (void)copy_str(app->status_json, sizeof(app->status_json),
                   "{\"state\":\"PLAYING\",\"title\":\"\xE5\x91\xA8\xE6\x9D\xB0\xE4\xBC\xA6\"}");
    (void)copy_str(app->tracks_json, sizeof(app->tracks_json),
                   "{\"total\":1,\"items\":[{\"i\":0}]}");
    (void)copy_str(app->stats_json, sizeof(app->stats_json),
                   "{\"underrun\":0,\"http\":3}");
    (void)copy_str(app->ota_status_json, sizeof(app->ota_status_json),
                   "{\"state\":\"IDLE\",\"pct\":0}");
    app->control_status = 200;
    (void)copy_str(app->control_resp, sizeof(app->control_resp), "{\"ok\":true}");
    app->ota_begin_status = 200;
    app->ota_write_status = 200;
    app->ota_finish_status = 200;
    (void)copy_str(app->ota_finish_resp, sizeof(app->ota_finish_resp),
                   "{\"ok\":true,\"bytes\":4096,\"rebooting\":true}");
    (void)copy_str(app->console_json, sizeof(app->console_json),
                   "{\"seq\":121,\"dropped\":0,\"text\":\"ok\\r\\n\"}");
    app->console_post_status = 200;
    (void)copy_str(app->console_post_resp, sizeof(app->console_post_resp),
                   "{\"ok\":true,\"seq\":122,\"output\":\"state=PLAYING\"}");
    (void)copy_str(app->time_json, sizeof(app->time_json),
                   "{\"valid\":true,\"hhmm\":\"20:15\",\"tzMin\":480,\"rtc\":\"LSE\",\"sntp\":\"SYNCED\"}");
    app->time_post_status = 200;
    (void)copy_str(app->time_post_resp, sizeof(app->time_post_resp), "{\"ok\":true}");
    (void)copy_str(app->alarm_json, sizeof(app->alarm_json),
                   "{\"enabled\":true,\"hour\":7,\"minute\":30,\"repeat\":\"daily\",\"state\":\"IDLE\"}");
    app->alarm_post_status = 200;
    (void)copy_str(app->alarm_post_resp, sizeof(app->alarm_post_resp), "{\"ok\":true}");
    (void)copy_str(app->stream_json, sizeof(app->stream_json),
                   "{\"mode\":\"IDLE\",\"enabled\":true,\"rate\":0}");
    app->stream_post_status = 200;
    (void)copy_str(app->stream_post_resp, sizeof(app->stream_post_resp), "{\"ok\":true}");
    app->ws_accept_allow = true;
    app->ws_accept_status = 409;
    app->ws_rx_wnd = NET_TCP_MSS;
    (void)copy_str(app->sd_json, sizeof(app->sd_json),
                   "{\"mounted\":true,\"freeMb\":14200,\"totalMb\":15100,\"state\":\"IDLE\"}");
    app->sd_delete_status = 200;
    (void)copy_str(app->sd_delete_resp, sizeof(app->sd_delete_resp),
                   "{\"ok\":true,\"deleted\":true,\"index\":12}");
    app->upload_begin_status = 200;
    app->upload_write_status = 200;
    app->upload_finish_status = 200;
    (void)copy_str(app->upload_finish_resp, sizeof(app->upload_finish_resp),
                   "{\"ok\":true,\"path\":\"/upload/song.mp3\",\"bytes\":4096}");

    net_core_init(core, k_our_mac, capture_tx_fn, tx);
    net_core_set_link(core, true);
    net_core_set_ipv4(core, k_our_ip, k_mask, k_gw_ip);
    net_http_init(http, tcp, &k_ops, app);
    net_http_set_webui_asset(http, net_webui_html_gz, NET_WEBUI_HTML_GZ_LEN);
    net_tcp_init(tcp, core, k_http_port, net_http_tcp_callbacks(), http);

    /* Prime ARP cache for k_peer_ip. */
    memset(arp, 0, sizeof(arp));
    memcpy(arp + 0U, k_our_mac, 6U);
    memcpy(arp + 6U, k_peer_mac, 6U);
    net_put_be16(arp + 12U, 0x0806U);
    net_put_be16(arp + 14U, 1U);
    net_put_be16(arp + 16U, 0x0800U);
    arp[18U] = 6U;
    arp[19U] = 4U;
    net_put_be16(arp + 20U, 2U);
    memcpy(arp + 22U, k_peer_mac, 6U);
    net_put_be32(arp + 28U, k_peer_ip);
    memcpy(arp + 32U, k_our_mac, 6U);
    net_put_be32(arp + 38U, k_our_ip);
    net_core_rx_frame(core, arp, sizeof(arp), 0U);
    tx->count = 0U;
}

static bool header_contains(const FakeClient *cli, size_t hdr_len, const char *needle)
{
    char hdr[512];
    assert(hdr_len < sizeof(hdr));
    memcpy(hdr, cli->rx_buf, hdr_len);
    hdr[hdr_len] = '\0';
    return strstr(hdr, needle) != NULL;
}

static void test_webui_gzip_streaming(void)
{
    static NetCore core;
    static NetTcp tcp;
    static NetHttp http;
    static CaptureTx tx;
    static MockApp app;
    static FakeClient cli;
    uint32_t now = 100U;
    size_t hdr_len = 0U;
    size_t body_len = 0U;
    const uint8_t *body;
    char cl_hdr[64];

    setup_env(&core, &tcp, &http, &tx, &app);
    assert(NET_WEBUI_HTML_GZ_LEN > 1400U);
    assert(NET_WEBUI_HTML_GZ_LEN <= 14336U);

    client_connect(&core, &tx, &cli, 40001U, 1000U, &now);
    client_send_str(&core, &tx, &cli,
                    "GET / HTTP/1.1\r\nHost: mp3player.local\r\n\r\n", true, &now);

    body = find_http_body(&cli, &hdr_len, &body_len);
    assert(body != NULL);
    assert(cli.rx_segments >= 2U);
    assert(cli.got_fin);
    assert(header_contains(&cli, hdr_len, "HTTP/1.1 200 OK\r\n"));
    assert(header_contains(&cli, hdr_len, "Content-Encoding: gzip\r\n"));
    assert(header_contains(&cli, hdr_len, "Content-Type: text/html; charset=utf-8\r\n"));
    (void)snprintf(cl_hdr, sizeof(cl_hdr), "Content-Length: %u\r\n",
                   (unsigned)NET_WEBUI_HTML_GZ_LEN);
    assert(header_contains(&cli, hdr_len, cl_hdr));
    assert(body_len == NET_WEBUI_HTML_GZ_LEN);
    assert(memcmp(body, net_webui_html_gz, NET_WEBUI_HTML_GZ_LEN) == 0);

    /* /favicon.ico returns 204 No Content. */
    client_connect(&core, &tx, &cli, 40002U, 2000U, &now);
    client_send_str(&core, &tx, &cli,
                    "GET /favicon.ico HTTP/1.1\r\nHost: mp3player.local\r\n\r\n",
                    true, &now);
    body = find_http_body(&cli, &hdr_len, &body_len);
    assert(body != NULL);
    assert(header_contains(&cli, hdr_len, "HTTP/1.1 204 No Content\r\n"));
    assert(body_len == 0U);
    assert(cli.got_fin);
}

static void test_rest_get_and_404_405(void)
{
    static NetCore core;
    static NetTcp tcp;
    static NetHttp http;
    static CaptureTx tx;
    static MockApp app;
    static FakeClient cli;
    uint32_t now = 200U;
    size_t hdr_len = 0U;
    size_t body_len = 0U;
    const uint8_t *body;
    char val[64];

    setup_env(&core, &tcp, &http, &tx, &app);

    /* GET /api/status */
    client_connect(&core, &tx, &cli, 40100U, 1000U, &now);
    client_send_str(&core, &tx, &cli,
                    "GET /api/status HTTP/1.1\r\nHost: mp3player.local\r\n\r\n",
                    true, &now);
    body = find_http_body(&cli, &hdr_len, &body_len);
    assert(body != NULL);
    assert(header_contains(&cli, hdr_len, "HTTP/1.1 200 OK\r\n"));
    assert(header_contains(&cli, hdr_len, "Content-Type: application/json\r\n"));
    assert(body_len == strlen(app.status_json));
    assert(memcmp(body, app.status_json, body_len) == 0);

    /* GET /api/tracks?fmt=flac&fav=1&q=test&off=0&lim=16 */
    client_connect(&core, &tx, &cli, 40101U, 2000U, &now);
    client_send_str(&core, &tx, &cli,
                    "GET /api/tracks?fmt=flac&fav=1&q=test&off=0&lim=16 HTTP/1.1\r\n"
                    "Host: mp3player.local\r\n\r\n", true, &now);
    body = find_http_body(&cli, &hdr_len, &body_len);
    assert(body != NULL);
    assert(header_contains(&cli, hdr_len, "HTTP/1.1 200 OK\r\n"));
    assert(strcmp(app.last_query, "fmt=flac&fav=1&q=test&off=0&lim=16") == 0);
    assert(body_len == strlen(app.tracks_json));
    assert(memcmp(body, app.tracks_json, body_len) == 0);

    assert(net_http_query_param(app.last_query, "fmt", val, sizeof(val)));
    assert(strcmp(val, "flac") == 0);
    assert(net_http_query_param(app.last_query, "fav", val, sizeof(val)));
    assert(strcmp(val, "1") == 0);
    assert(net_http_query_param(app.last_query, "q", val, sizeof(val)));
    assert(strcmp(val, "test") == 0);
    assert(net_http_query_param(app.last_query, "off", val, sizeof(val)));
    assert(strcmp(val, "0") == 0);
    assert(net_http_query_param(app.last_query, "lim", val, sizeof(val)));
    assert(strcmp(val, "16") == 0);
    assert(!net_http_query_param(app.last_query, "missing", val, sizeof(val)));
    assert(net_http_query_param("q=a+b%20%E6%99%B4", "q", val, sizeof(val)));
    assert(strcmp(val, "a b \xE6\x99\xB4") == 0);
    assert(!net_http_query_param("q=abcdef", "q", val, 4U));

    /* GET /api/stats */
    client_connect(&core, &tx, &cli, 40102U, 3000U, &now);
    client_send_str(&core, &tx, &cli,
                    "GET /api/stats HTTP/1.1\r\nHost: mp3player.local\r\n\r\n",
                    true, &now);
    body = find_http_body(&cli, &hdr_len, &body_len);
    assert(body != NULL);
    assert(header_contains(&cli, hdr_len, "HTTP/1.1 200 OK\r\n"));
    assert(body_len == strlen(app.stats_json));
    assert(memcmp(body, app.stats_json, body_len) == 0);

    /* GET /api/ota/status */
    client_connect(&core, &tx, &cli, 40103U, 4000U, &now);
    client_send_str(&core, &tx, &cli,
                    "GET /api/ota/status HTTP/1.1\r\nHost: mp3player.local\r\n\r\n",
                    true, &now);
    body = find_http_body(&cli, &hdr_len, &body_len);
    assert(body != NULL);
    assert(header_contains(&cli, hdr_len, "HTTP/1.1 200 OK\r\n"));
    assert(body_len == strlen(app.ota_status_json));
    assert(memcmp(body, app.ota_status_json, body_len) == 0);

    /* Unknown path -> 404 */
    client_connect(&core, &tx, &cli, 40104U, 5000U, &now);
    client_send_str(&core, &tx, &cli,
                    "GET /does-not-exist HTTP/1.1\r\nHost: mp3player.local\r\n\r\n",
                    true, &now);
    body = find_http_body(&cli, &hdr_len, &body_len);
    assert(body != NULL);
    assert(header_contains(&cli, hdr_len, "HTTP/1.1 404 Not Found\r\n"));

    /* Wrong method -> 405 */
    client_connect(&core, &tx, &cli, 40105U, 6000U, &now);
    client_send_str(&core, &tx, &cli,
                    "POST /api/status HTTP/1.1\r\nContent-Length: 0\r\n\r\n",
                    true, &now);
    body = find_http_body(&cli, &hdr_len, &body_len);
    assert(body != NULL);
    assert(header_contains(&cli, hdr_len, "HTTP/1.1 405 Method Not Allowed\r\n"));

    assert(net_http_stats(&http)->requests == 6U);
    assert(net_http_stats(&http)->responses_2xx == 4U);
    assert(net_http_stats(&http)->responses_4xx == 2U);
    assert(net_http_stats(&http)->bytes_tx > 0U);
    assert(net_http_stats(&http)->bytes_rx > 0U);
}

static void test_post_control_and_json_helpers(void)
{
    static NetCore core;
    static NetTcp tcp;
    static NetHttp http;
    static CaptureTx tx;
    static MockApp app;
    static FakeClient cli;
    uint32_t now = 300U;
    size_t hdr_len = 0U;
    size_t body_len = 0U;
    const uint8_t *body;
    char sval[64];
    int32_t ival = 0;

    setup_env(&core, &tcp, &http, &tx, &app);

    /* Split header + body across two TCP segments. */
    client_connect(&core, &tx, &cli, 40200U, 1000U, &now);
    client_send_str(&core, &tx, &cli,
                    "POST /api/control HTTP/1.1\r\n"
                    "Content-Type: application/json\r\n"
                    "Content-Length: 27\r\n\r\n",
                    true, &now);
    assert(app.control_calls == 0U);
    assert(cli.rx_len == 0U);

    client_send_str(&core, &tx, &cli, "{\"cmd\":\"volume\",\"value\":65}", true, &now);
    assert(app.control_calls == 1U);
    assert(app.last_control_len == 27U);
    assert(strcmp(app.last_control_body, "{\"cmd\":\"volume\",\"value\":65}") == 0);
    body = find_http_body(&cli, &hdr_len, &body_len);
    assert(body != NULL);
    assert(header_contains(&cli, hdr_len, "HTTP/1.1 200 OK\r\n"));
    assert(body_len == strlen(app.control_resp));
    assert(memcmp(body, app.control_resp, body_len) == 0);

    assert(net_http_json_get_str(app.last_control_body, "cmd", sval, sizeof(sval)));
    assert(strcmp(sval, "volume") == 0);
    assert(net_http_json_get_int(app.last_control_body, "value", &ival));
    assert(ival == 65);

    /* Nested object keys must not spoof top-level keys; escapes & negative ints. */
    assert(!net_http_json_get_int("{\"nested\":{\"value\":99},\"cmd\":\"x\"}", "value", &ival));
    assert(net_http_json_get_int("{\"value\":-12,\"ok\":true}", "value", &ival));
    assert(ival == -12);
    assert(!net_http_json_get_int("{\"value\":12.5}", "value", &ival));
    assert(!net_http_json_get_int("{\"value\":999999999999}", "value", &ival));
    assert(net_http_json_get_str("{\"k\":\"a\\\"b\\\\c\\n\\u6674\"}", "k", sval, sizeof(sval)));
    assert(strcmp(sval, "a\"b\\c\n\xE6\x99\xB4") == 0);

    /* Propagate 409 status from handle_control. */
    app.control_status = 409;
    (void)copy_str(app.control_resp, sizeof(app.control_resp), "{\"ok\":false,\"err\":\"busy\"}");
    client_connect(&core, &tx, &cli, 40201U, 2000U, &now);
    client_send_str(&core, &tx, &cli,
                    "POST /api/control HTTP/1.1\r\nContent-Length: 14\r\n\r\n{\"cmd\":\"play\"}",
                    true, &now);
    body = find_http_body(&cli, &hdr_len, &body_len);
    assert(body != NULL);
    assert(header_contains(&cli, hdr_len, "HTTP/1.1 409 Conflict\r\n"));
    assert(body_len == strlen(app.control_resp));
    assert(memcmp(body, app.control_resp, body_len) == 0);

    /* Missing Content-Length on control POST -> 411. */
    client_connect(&core, &tx, &cli, 40202U, 3000U, &now);
    client_send_str(&core, &tx, &cli,
                    "POST /api/control HTTP/1.1\r\nHost: x\r\n\r\n", true, &now);
    body = find_http_body(&cli, &hdr_len, &body_len);
    assert(body != NULL);
    assert(header_contains(&cli, hdr_len, "HTTP/1.1 411 Length Required\r\n"));
}

static void test_ota_expect_continue_split_abort_and_errors(void)
{
    static NetCore core;
    static NetTcp tcp;
    static NetHttp http;
    static CaptureTx tx;
    static MockApp app;
    static FakeClient cli;
    static FakeClient cli2;
    static uint8_t payload[4096];
    static char big_hdr[1200];
    uint32_t now = 400U;
    size_t i;
    size_t hdr_len = 0U;
    size_t body_len = 0U;
    const uint8_t *body;
    size_t off;
    const size_t chunks[4] = { 1000U, 1000U, 1096U, 1000U };
    bool found_ota_timeout = false;

    for (i = 0U; i < sizeof(payload); i++) {
        payload[i] = (uint8_t)((i * 37U + 13U) & 0xFFU);
    }

    setup_env(&core, &tcp, &http, &tx, &app);

    /* 1. Split headers + Expect: 100-continue + streaming body + zero-window. */
    client_connect(&core, &tx, &cli, 40300U, 1000U, &now);
    client_send_str(&core, &tx, &cli,
                    "POST /api/ota HTTP/1.1\r\nHost: mp3player.local\r\n"
                    "expect: 100-Continue\r\n",
                    true, &now);
    assert(app.ota_begin_calls == 0U);
    assert(cli.rx_len == 0U);

    client_send_str(&core, &tx, &cli,
                    "Content-Length: 4096\r\n\r\n", true, &now);
    assert(app.ota_begin_calls == 1U);
    assert(app.ota_begin_len == 4096U);
    assert(cli.rx_len == strlen("HTTP/1.1 100 Continue\r\n\r\n"));
    assert(memcmp(cli.rx_buf, "HTTP/1.1 100 Continue\r\n\r\n", cli.rx_len) == 0);

    for (i = 0U; i < NET_TCP_MAX_CONNS; i++) {
        if (tcp.conns[i].remote_port == 40300U &&
            tcp.conns[i].idle_timeout_ms == NET_TCP_OTA_TIMEOUT_MS) {
            found_ota_timeout = true;
        }
    }
    assert(found_ota_timeout);

    /* Clear 100 Continue response so final 200 OK can be inspected cleanly. */
    cli.rx_len = 0U;
    cli.rx_segments = 0U;

    /* Concurrent 2nd OTA attempt gets 409 without aborting active upload. */
    client_connect(&core, &tx, &cli2, 40301U, 2000U, &now);
    client_send_str(&core, &tx, &cli2,
                    "POST /api/ota HTTP/1.1\r\nContent-Length: 100\r\n\r\n",
                    true, &now);
    body = find_http_body(&cli2, &hdr_len, &body_len);
    assert(body != NULL);
    assert(header_contains(&cli2, hdr_len, "HTTP/1.1 409 Conflict\r\n"));
    assert(app.ota_abort_calls == 0U);

    /* Stream chunks; assert zero-window backpressure while ota_busy_zero=true. */
    off = 0U;
    for (i = 0U; i < 4U; i++) {
        app.ota_busy_zero = (i == 1U);
        client_send(&core, &tx, &cli, payload + off, chunks[i], true, &now);
        if (i == 1U) {
            assert(cli.last_wnd == 0U);
        } else if (i < 3U) {
            assert(cli.last_wnd > 0U);
        }
        off += chunks[i];
    }
    assert(app.ota_pos == 4096U);
    assert(memcmp(app.ota_buf, payload, 4096U) == 0);
    assert(app.ota_finish_calls == 1U);
    assert(app.ota_abort_calls == 0U);

    body = find_http_body(&cli, &hdr_len, &body_len);
    assert(body != NULL);
    assert(header_contains(&cli, hdr_len, "HTTP/1.1 200 OK\r\n"));
    assert(body_len == strlen(app.ota_finish_resp));
    assert(memcmp(body, app.ota_finish_resp, body_len) == 0);
    assert(cli.got_fin);

    /* 2. Header + initial body arriving in the SAME TCP segment. */
    setup_env(&core, &tcp, &http, &tx, &app);
    {
        uint8_t combined[1200];
        const char *hdr = "POST /api/ota HTTP/1.1\r\nContent-Length: 500\r\n\r\n";
        size_t hlen = strlen(hdr);
        memcpy(combined, hdr, hlen);
        memcpy(combined + hlen, payload, 200U);
        client_connect(&core, &tx, &cli, 40310U, 1000U, &now);
        client_send(&core, &tx, &cli, combined, hlen + 200U, true, &now);
        assert(app.ota_begin_calls == 1U && app.ota_begin_len == 500U);
        assert(app.ota_pos == 200U);
        client_send(&core, &tx, &cli, payload + 200U, 300U, true, &now);
        assert(app.ota_pos == 500U);
        assert(memcmp(app.ota_buf, payload, 500U) == 0);
        assert(app.ota_finish_calls == 1U);
        assert(app.ota_abort_calls == 0U);
    }

    /* 3. Mid-body TCP RST invokes ota_abort() and not ota_finish(). */
    setup_env(&core, &tcp, &http, &tx, &app);
    client_connect(&core, &tx, &cli, 40320U, 1000U, &now);
    client_send_str(&core, &tx, &cli,
                    "POST /api/ota HTTP/1.1\r\nContent-Length: 2048\r\n\r\n",
                    true, &now);
    client_send(&core, &tx, &cli, payload, 512U, true, &now);
    assert(app.ota_abort_calls == 0U);
    tx.count = 0U;
    inject_tcp(&core, cli.port, cli.cli_seq, cli.srv_seq, TCP_FL_RST, NULL, 0U, now);
    assert(app.ota_abort_calls == 1U);
    assert(app.ota_finish_calls == 0U);

    /* 4. ota_write error aborts and returns HTTP error status. */
    setup_env(&core, &tcp, &http, &tx, &app);
    app.ota_write_fail_at_call = 1;
    app.ota_write_status = 400;
    (void)copy_str(app.ota_write_err, sizeof(app.ota_write_err), "bad \"sfb\"");
    client_connect(&core, &tx, &cli, 40325U, 1000U, &now);
    client_send_str(&core, &tx, &cli,
                    "POST /api/ota HTTP/1.1\r\nContent-Length: 100\r\n\r\n",
                    true, &now);
    client_send(&core, &tx, &cli, payload, 50U, true, &now);
    body = find_http_body(&cli, &hdr_len, &body_len);
    assert(body != NULL);
    assert(header_contains(&cli, hdr_len, "HTTP/1.1 400 Bad Request\r\n"));
    assert(app.ota_abort_calls == 1U);
    assert(strstr((const char *)body, "bad \\\"sfb\\\"") != NULL);

    /* 5. Missing Content-Length -> HTTP 411. */
    setup_env(&core, &tcp, &http, &tx, &app);
    client_connect(&core, &tx, &cli, 40330U, 1000U, &now);
    client_send_str(&core, &tx, &cli,
                    "POST /api/ota HTTP/1.1\r\nHost: mp3player.local\r\n\r\n",
                    true, &now);
    body = find_http_body(&cli, &hdr_len, &body_len);
    assert(body != NULL);
    assert(header_contains(&cli, hdr_len, "HTTP/1.1 411 Length Required\r\n"));
    assert(app.ota_begin_calls == 0U);

    /* 6. Oversized headers (> 1024 B) -> HTTP 431. */
    (void)snprintf(big_hdr, sizeof(big_hdr),
                   "POST /api/ota HTTP/1.1\r\nX-Pad: ");
    i = strlen(big_hdr);
    while (i < 1100U) {
        big_hdr[i++] = 'A';
    }
    big_hdr[i++] = '\r';
    big_hdr[i++] = '\n';
    big_hdr[i++] = '\r';
    big_hdr[i++] = '\n';
    big_hdr[i] = '\0';

    client_connect(&core, &tx, &cli, 40340U, 1000U, &now);
    client_send_str(&core, &tx, &cli, big_hdr, true, &now);
    body = find_http_body(&cli, &hdr_len, &body_len);
    assert(body != NULL);
    assert(header_contains(&cli, hdr_len, "HTTP/1.1 431 Request Header Fields Too Large\r\n"));
}

static void test_parallel_json_no_clobber_both_complete(void)
{
    static NetCore core;
    static NetTcp tcp;
    static NetHttp http;
    static CaptureTx tx;
    static MockApp app;
    static FakeClient c1;
    static FakeClient c2;
    uint32_t now = 600U;
    size_t iter;
    size_t h1 = 0U, b1 = 0U, h2 = 0U, b2 = 0U;
    const uint8_t *p1;
    const uint8_t *p2;

    setup_env(&core, &tcp, &http, &tx, &app);
    memset(app.status_json, 'S', 2500U);
    app.status_json[0U] = '"';
    app.status_json[2499U] = '"';
    app.status_json[2500U] = '\0';
    memset(app.tracks_json, 'T', 2200U);
    app.tracks_json[0U] = '"';
    app.tracks_json[2199U] = '"';
    app.tracks_json[2200U] = '\0';

    client_connect(&core, &tx, &c1, 40410U, 1000U, &now);
    client_connect(&core, &tx, &c2, 40411U, 2000U, &now);

    /* Send c1 (don't auto-ack yet). */
    tx.count = 0U;
    inject_tcp(&core, c1.port, c1.cli_seq, c1.srv_seq,
               TCP_FL_PSH | TCP_FL_ACK,
               (const uint8_t *)"GET /api/status HTTP/1.1\r\n\r\n", 28U, now);
    c1.cli_seq += 28U;
    drain_tx_for_client(&core, &tx, &c1, false, &now);
    assert(c1.rx_len > 0U && !c1.got_fin);

    /* Send c2 while c1 owns json_scratch. */
    tx.count = 0U;
    inject_tcp(&core, c2.port, c2.cli_seq, c2.srv_seq,
               TCP_FL_PSH | TCP_FL_ACK,
               (const uint8_t *)"GET /api/tracks HTTP/1.1\r\n\r\n", 28U, now);
    c2.cli_seq += 28U;
    drain_tx_for_client(&core, &tx, &c2, false, &now);
    assert(c2.rx_len == 0U);

    /* Step both clients by inspecting every emitted frame until both finish. */
    for (iter = 0U; iter < 16U && (!c1.got_fin || !c2.got_fin); iter++) {
        bool c1_ack = false;
        bool c2_ack = false;
        if (!c1.got_fin) {
            c1_ack = true;
        }
        if (!c2.got_fin && c2.rx_len > 0U) {
            c2_ack = true;
        }
        tx.count = 0U;
        if (c1_ack) {
            now += 1U;
            inject_tcp(&core, c1.port, c1.cli_seq, c1.srv_seq, TCP_FL_ACK, NULL, 0U, now);
        }
        if (c2_ack) {
            now += 1U;
            inject_tcp(&core, c2.port, c2.cli_seq, c2.srv_seq, TCP_FL_ACK, NULL, 0U, now);
        }
        /* Deliver frames to whichever client owns each destination port. */
        {
            size_t i;
            for (i = 0U; i < tx.count; i++) {
                ParsedTcp p = parse_tx_tcp(&tx, i);
                FakeClient *dst = (p.dst_port == c1.port) ? &c1 :
                                  (p.dst_port == c2.port) ? &c2 : NULL;
                if (dst == NULL) {
                    continue;
                }
                if (p.payload_len > 0U && p.seq == dst->srv_seq) {
                    memcpy(dst->rx_buf + dst->rx_len, p.payload, p.payload_len);
                    dst->rx_len += p.payload_len;
                    dst->srv_seq += (uint32_t)p.payload_len;
                }
                if ((p.flags & TCP_FL_FIN) != 0U && p.seq == dst->srv_seq) {
                    dst->got_fin = true;
                    dst->srv_seq += 1U;
                }
            }
            tx.count = 0U;
        }
    }

    assert(c1.got_fin && c2.got_fin);
    p1 = find_http_body(&c1, &h1, &b1);
    p2 = find_http_body(&c2, &h2, &b2);
    assert(p1 != NULL && b1 == 2500U && memcmp(p1, app.status_json, 2500U) == 0);
    assert(p2 != NULL && b2 == 2200U && memcmp(p2, app.tracks_json, 2200U) == 0);
}

static void test_json_escape_utf8_and_bounds(void)
{
    char out[64];
    size_t n;

    /* UTF-8 CJK preserved verbatim: "周杰伦 - 晴天" */
    n = net_http_json_escape(out, sizeof(out),
                             "\xE5\x91\xA8\xE6\x9D\xB0\xE4\xBC\xA6 - \xE6\x99\xB4\xE5\xA4\xA9");
    assert(n == strlen("\xE5\x91\xA8\xE6\x9D\xB0\xE4\xBC\xA6 - \xE6\x99\xB4\xE5\xA4\xA9"));
    assert(strcmp(out, "\xE5\x91\xA8\xE6\x9D\xB0\xE4\xBC\xA6 - \xE6\x99\xB4\xE5\xA4\xA9") == 0);

    /* Escape quotes, backslash, CR, LF, TAB, BS, FF, and <0x20 controls. */
    n = net_http_json_escape(out, sizeof(out), "a\"b\\c\r\n\t\b\f\x01\x1F");
    assert(strcmp(out, "a\\\"b\\\\c\\r\\n\\t\\b\\f\\u0001\\u001f") == 0);
    assert(n == strlen(out));

    /* Small buffer must not overflow or split escape sequences. */
    n = net_http_json_escape(out, 3U, "a\"b");
    assert(n == 1U && strcmp(out, "a") == 0);
    n = net_http_json_escape(out, 4U, "a\"b");
    assert(n == 3U && strcmp(out, "a\\\"") == 0);
    n = net_http_json_escape(out, 6U, "\x01");
    assert(n == 0U && strcmp(out, "") == 0);
    n = net_http_json_escape(out, 7U, "\x01");
    assert(n == 6U && strcmp(out, "\\u0001") == 0);

    /* Small buffer must not split a 3-byte UTF-8 CJK character. */
    n = net_http_json_escape(out, 6U, "\xE5\x91\xA8\xE6\x9D\xB0");
    assert(n == 3U && strcmp(out, "\xE5\x91\xA8") == 0);
    n = net_http_json_escape(out, 1U, "abc");
    assert(n == 0U && out[0] == '\0');
    n = net_http_json_escape(NULL, 0U, "abc");
    assert(n == 0U);
}

static void test_round1_regressions(void)
{
    static NetCore core;
    static NetTcp tcp;
    static NetHttp http;
    static CaptureTx tx;
    static MockApp app;
    static FakeClient c1;
    static FakeClient c2;
    uint32_t now = 700U;
    size_t hlen = 0U;
    size_t blen = 0U;
    const uint8_t *body;

    /* Finding 2: empty callback output with status 200 maps to HTTP 500. */
    setup_env(&core, &tcp, &http, &tx, &app);
    app.control_status = 200;
    app.control_resp[0] = '\0';
    client_connect(&core, &tx, &c1, 40500U, 1000U, &now);
    client_send_str(&core, &tx, &c1,
                    "POST /api/control HTTP/1.1\r\nContent-Length: 2\r\n\r\n{}",
                    true, &now);
    body = find_http_body(&c1, &hlen, &blen);
    assert(body != NULL);
    assert(header_contains(&c1, hlen, "HTTP/1.1 500 Internal Server Error\r\n"));
    assert(strstr((const char *)body, "empty response") != NULL);

    setup_env(&core, &tcp, &http, &tx, &app);
    app.ota_finish_status = 200;
    app.ota_finish_resp[0] = '\0';
    client_connect(&core, &tx, &c1, 40501U, 1000U, &now);
    client_send_str(&core, &tx, &c1,
                    "POST /api/ota HTTP/1.1\r\nContent-Length: 4\r\n\r\nABCD",
                    true, &now);
    body = find_http_body(&c1, &hlen, &blen);
    assert(body != NULL);
    assert(header_contains(&c1, hlen, "HTTP/1.1 500 Internal Server Error\r\n"));
    assert(strstr((const char *)body, "empty response") != NULL);

    /* Finding 3: queued JSON waiter wakes immediately once final chunk is sent (no extra RTT). */
    setup_env(&core, &tcp, &http, &tx, &app);
    memset(app.status_json, 'S', 2500U);
    app.status_json[0U] = '"';
    app.status_json[2499U] = '"';
    app.status_json[2500U] = '\0';
    memset(app.tracks_json, 'T', 100U);
    app.tracks_json[0U] = '"';
    app.tracks_json[99U] = '"';
    app.tracks_json[100U] = '\0';
    client_connect(&core, &tx, &c1, 40510U, 1000U, &now);
    client_connect(&core, &tx, &c2, 40511U, 2000U, &now);

    /* c1 sends chunk 1 (header + body < 2500); holds json_scratch. */
    tx.count = 0U;
    inject_tcp(&core, c1.port, c1.cli_seq, c1.srv_seq,
               TCP_FL_PSH | TCP_FL_ACK,
               (const uint8_t *)"GET /api/status HTTP/1.1\r\n\r\n", 28U, now);
    c1.cli_seq += 28U;
    drain_tx_for_client(&core, &tx, &c1, false, &now);
    assert(c1.rx_len > 0U && http.json_owner != NULL);

    /* c2 arrives and queues in WAIT_TX_BUF. */
    tx.count = 0U;
    inject_tcp(&core, c2.port, c2.cli_seq, c2.srv_seq,
               TCP_FL_PSH | TCP_FL_ACK,
               (const uint8_t *)"GET /api/tracks HTTP/1.1\r\n\r\n", 28U, now);
    c2.cli_seq += 28U;
    drain_tx_for_client(&core, &tx, &c2, false, &now);
    assert(c2.rx_len == 0U);

    /* ACK c1 chunk 1 -> c1 copies final chunk into net_tcp_send AND immediately wakes c2! */
    now += 1U;
    tx.count = 0U;
    inject_tcp(&core, c1.port, c1.cli_seq, c1.srv_seq, TCP_FL_ACK, NULL, 0U, now);
    {
        size_t i;
        bool saw_c1 = false;
        bool saw_c2 = false;
        for (i = 0U; i < tx.count; i++) {
            ParsedTcp p = parse_tx_tcp(&tx, i);
            if (p.dst_port == c1.port && p.payload_len > 0U) {
                saw_c1 = true;
                memcpy(c1.rx_buf + c1.rx_len, p.payload, p.payload_len);
                c1.rx_len += p.payload_len;
                c1.srv_seq += (uint32_t)p.payload_len;
            } else if (p.dst_port == c2.port && p.payload_len > 0U) {
                saw_c2 = true;
                memcpy(c2.rx_buf + c2.rx_len, p.payload, p.payload_len);
                c2.rx_len += p.payload_len;
                c2.srv_seq += (uint32_t)p.payload_len;
            }
        }
        assert(saw_c1 && saw_c2);
        assert(http.json_owner == NULL);
    }
    body = find_http_body(&c1, &hlen, &blen);
    assert(body != NULL && blen == 2500U && memcmp(body, app.status_json, 2500U) == 0);
    body = find_http_body(&c2, &hlen, &blen);
    assert(body != NULL && blen == 100U && memcmp(body, app.tracks_json, 100U) == 0);

    /* Finding 4: Expect: 100-continue + full body in initial packet never emits 100 Continue ahead of 200 OK. */
    setup_env(&core, &tcp, &http, &tx, &app);
    client_connect(&core, &tx, &c1, 40520U, 1000U, &now);
    client_send_str(&core, &tx, &c1,
                    "POST /api/ota HTTP/1.1\r\n"
                    "Expect: 100-continue\r\n"
                    "Content-Length: 4\r\n\r\nABCD",
                    true, &now);
    assert(app.ota_finish_calls == 1U);
    assert(c1.rx_len >= 15U);
    assert(memcmp(c1.rx_buf, "HTTP/1.1 200 OK\r\n", 17U) == 0);
    assert(strstr((const char *)c1.rx_buf, "100 Continue") == NULL);
    body = find_http_body(&c1, &hlen, &blen);
    assert(body != NULL && blen == strlen(app.ota_finish_resp));
    assert(memcmp(body, app.ota_finish_resp, blen) == 0);
}

static void test_console_time_alarm_routes(void)
{
    static NetCore core;
    static NetTcp tcp;
    static NetHttp http;
    static CaptureTx tx;
    static MockApp app;
    static FakeClient cli;
    static FakeClient c1;
    static FakeClient c2;
    static FakeClient c3;
    uint32_t now = 800U;
    size_t hdr_len = 0U;
    size_t body_len = 0U;
    const uint8_t *body;
    size_t iter;

    setup_env(&core, &tcp, &http, &tx, &app);

    /* 1. GET /api/console?since=120 */
    client_connect(&core, &tx, &cli, 40600U, 1000U, &now);
    client_send_str(&core, &tx, &cli,
                    "GET /api/console?since=120 HTTP/1.1\r\nHost: mp3player.local\r\n\r\n",
                    true, &now);
    assert(app.console_get_calls == 1U);
    assert(strcmp(app.last_console_query, "since=120") == 0);
    body = find_http_body(&cli, &hdr_len, &body_len);
    assert(body != NULL);
    assert(header_contains(&cli, hdr_len, "HTTP/1.1 200 OK\r\n"));
    assert(header_contains(&cli, hdr_len, "Content-Type: application/json\r\n"));
    assert(body_len == strlen(app.console_json));
    assert(memcmp(body, app.console_json, body_len) == 0);

    /* 2. POST /api/console split across two TCP segments */
    client_connect(&core, &tx, &cli, 40601U, 2000U, &now);
    client_send_str(&core, &tx, &cli,
                    "POST /api/console HTTP/1.1\r\n"
                    "Content-Type: application/json\r\n"
                    "Content-Length: 16\r\n\r\n",
                    true, &now);
    assert(app.console_post_calls == 0U);
    client_send_str(&core, &tx, &cli, "{\"cmd\":\"status\"}", true, &now);
    assert(app.console_post_calls == 1U);
    assert(app.last_console_len == 16U);
    assert(strcmp(app.last_console_body, "{\"cmd\":\"status\"}") == 0);
    body = find_http_body(&cli, &hdr_len, &body_len);
    assert(body != NULL);
    assert(header_contains(&cli, hdr_len, "HTTP/1.1 200 OK\r\n"));
    assert(header_contains(&cli, hdr_len, "Content-Type: application/json\r\n"));
    assert(body_len == strlen(app.console_post_resp));
    assert(memcmp(body, app.console_post_resp, body_len) == 0);

    /* POST /api/console propagates 409 during active OTA */
    app.console_post_status = 409;
    (void)copy_str(app.console_post_resp, sizeof(app.console_post_resp),
                   "{\"ok\":false,\"err\":\"ota active\"}");
    client_connect(&core, &tx, &cli, 40602U, 3000U, &now);
    client_send_str(&core, &tx, &cli,
                    "POST /api/console HTTP/1.1\r\nContent-Length: 14\r\n\r\n{\"cmd\":\"help\"}",
                    true, &now);
    body = find_http_body(&cli, &hdr_len, &body_len);
    assert(body != NULL);
    assert(header_contains(&cli, hdr_len, "HTTP/1.1 409 Conflict\r\n"));
    assert(body_len == strlen(app.console_post_resp));
    assert(memcmp(body, app.console_post_resp, body_len) == 0);

    /* 3. GET /api/time and split POST /api/time */
    client_connect(&core, &tx, &cli, 40603U, 4000U, &now);
    client_send_str(&core, &tx, &cli,
                    "GET /api/time HTTP/1.1\r\nHost: mp3player.local\r\n\r\n",
                    true, &now);
    assert(app.time_get_calls == 1U);
    body = find_http_body(&cli, &hdr_len, &body_len);
    assert(body != NULL);
    assert(header_contains(&cli, hdr_len, "HTTP/1.1 200 OK\r\n"));
    assert(body_len == strlen(app.time_json));
    assert(memcmp(body, app.time_json, body_len) == 0);

    client_connect(&core, &tx, &cli, 40604U, 5000U, &now);
    client_send_str(&core, &tx, &cli,
                    "POST /api/time HTTP/1.1\r\nContent-Length: 25\r\n\r\n{\"tzMin\":",
                    true, &now);
    assert(app.time_post_calls == 0U);
    client_send_str(&core, &tx, &cli, "480,\"sync\":true}", true, &now);
    assert(app.time_post_calls == 1U);
    assert(app.last_time_len == 25U);
    assert(strcmp(app.last_time_body, "{\"tzMin\":480,\"sync\":true}") == 0);
    body = find_http_body(&cli, &hdr_len, &body_len);
    assert(body != NULL);
    assert(header_contains(&cli, hdr_len, "HTTP/1.1 200 OK\r\n"));
    assert(body_len == strlen(app.time_post_resp));

    /* 4. GET /api/alarm and POST /api/alarm */
    client_connect(&core, &tx, &cli, 40605U, 6000U, &now);
    client_send_str(&core, &tx, &cli,
                    "GET /api/alarm HTTP/1.1\r\nHost: mp3player.local\r\n\r\n",
                    true, &now);
    assert(app.alarm_get_calls == 1U);
    body = find_http_body(&cli, &hdr_len, &body_len);
    assert(body != NULL);
    assert(header_contains(&cli, hdr_len, "HTTP/1.1 200 OK\r\n"));
    assert(body_len == strlen(app.alarm_json));
    assert(memcmp(body, app.alarm_json, body_len) == 0);

    client_connect(&core, &tx, &cli, 40606U, 7000U, &now);
    client_send_str(&core, &tx, &cli,
                    "POST /api/alarm HTTP/1.1\r\nContent-Length: 19\r\n\r\n{\"action\":\"snooze\"}",
                    true, &now);
    assert(app.alarm_post_calls == 1U);
    assert(strcmp(app.last_alarm_body, "{\"action\":\"snooze\"}") == 0);
    body = find_http_body(&cli, &hdr_len, &body_len);
    assert(body != NULL);
    assert(header_contains(&cli, hdr_len, "HTTP/1.1 200 OK\r\n"));
    assert(body_len == strlen(app.alarm_post_resp));

    /* Missing Content-Length on new POST -> 411 */
    client_connect(&core, &tx, &cli, 40607U, 8000U, &now);
    client_send_str(&core, &tx, &cli,
                    "POST /api/time HTTP/1.1\r\nHost: mp3player.local\r\n\r\n",
                    true, &now);
    body = find_http_body(&cli, &hdr_len, &body_len);
    assert(body != NULL);
    assert(header_contains(&cli, hdr_len, "HTTP/1.1 411 Length Required\r\n"));

    /* Wrong HTTP verbs -> 405 Method Not Allowed */
    client_connect(&core, &tx, &cli, 40608U, 9000U, &now);
    client_send_str(&core, &tx, &cli,
                    "PUT /api/console HTTP/1.1\r\nContent-Length: 0\r\n\r\n",
                    true, &now);
    body = find_http_body(&cli, &hdr_len, &body_len);
    assert(body != NULL && header_contains(&cli, hdr_len, "HTTP/1.1 405 Method Not Allowed\r\n"));

    client_connect(&core, &tx, &cli, 40609U, 10000U, &now);
    client_send_str(&core, &tx, &cli,
                    "DELETE /api/time HTTP/1.1\r\nHost: x\r\n\r\n", true, &now);
    body = find_http_body(&cli, &hdr_len, &body_len);
    assert(body != NULL && header_contains(&cli, hdr_len, "HTTP/1.1 405 Method Not Allowed\r\n"));

    client_connect(&core, &tx, &cli, 40610U, 11000U, &now);
    client_send_str(&core, &tx, &cli,
                    "DELETE /api/alarm HTTP/1.1\r\nHost: x\r\n\r\n", true, &now);
    body = find_http_body(&cli, &hdr_len, &body_len);
    assert(body != NULL && header_contains(&cli, hdr_len, "HTTP/1.1 405 Method Not Allowed\r\n"));

    /* Empty 200 response from new POST route -> 500 */
    app.alarm_post_status = 200;
    app.alarm_post_resp[0] = '\0';
    client_connect(&core, &tx, &cli, 40611U, 12000U, &now);
    client_send_str(&core, &tx, &cli,
                    "POST /api/alarm HTTP/1.1\r\nContent-Length: 2\r\n\r\n{}",
                    true, &now);
    body = find_http_body(&cli, &hdr_len, &body_len);
    assert(body != NULL && header_contains(&cli, hdr_len, "HTTP/1.1 500 Internal Server Error\r\n"));

    /* 5. json_scratch single-owner queuing across new GET/POST routes */
    setup_env(&core, &tcp, &http, &tx, &app);
    memset(app.console_json, 'C', 2400U);
    app.console_json[0U] = '"';
    app.console_json[2399U] = '"';
    app.console_json[2400U] = '\0';
    (void)copy_str(app.time_json, sizeof(app.time_json), "{\"valid\":true,\"hhmm\":\"21:00\"}");
    (void)copy_str(app.alarm_post_resp, sizeof(app.alarm_post_resp), "{\"ok\":true,\"queued\":1}");

    client_connect(&core, &tx, &c1, 40620U, 1000U, &now);
    client_connect(&core, &tx, &c2, 40621U, 2000U, &now);
    client_connect(&core, &tx, &c3, 40622U, 3000U, &now);

    tx.count = 0U;
    inject_tcp(&core, c1.port, c1.cli_seq, c1.srv_seq, TCP_FL_PSH | TCP_FL_ACK,
               (const uint8_t *)"GET /api/console?since=5 HTTP/1.1\r\n\r\n", 37U, now);
    c1.cli_seq += 37U;
    drain_tx_for_client(&core, &tx, &c1, false, &now);
    assert(c1.rx_len > 0U && !c1.got_fin && http.json_owner != NULL);

    tx.count = 0U;
    inject_tcp(&core, c2.port, c2.cli_seq, c2.srv_seq, TCP_FL_PSH | TCP_FL_ACK,
               (const uint8_t *)"GET /api/time HTTP/1.1\r\n\r\n", 26U, now);
    c2.cli_seq += 26U;
    drain_tx_for_client(&core, &tx, &c2, false, &now);
    assert(c2.rx_len == 0U && app.time_get_calls == 0U);

    tx.count = 0U;
    inject_tcp(&core, c3.port, c3.cli_seq, c3.srv_seq, TCP_FL_PSH | TCP_FL_ACK,
               (const uint8_t *)"POST /api/alarm HTTP/1.1\r\nContent-Length: 2\r\n\r\n{}", 49U, now);
    c3.cli_seq += 49U;
    drain_tx_for_client(&core, &tx, &c3, false, &now);
    assert(c3.rx_len == 0U && app.alarm_post_calls == 0U);

    for (iter = 0U; iter < 16U && (!c1.got_fin || !c2.got_fin || !c3.got_fin); iter++) {
        FakeClient *arr[3] = { &c1, &c2, &c3 };
        size_t k;
        tx.count = 0U;
        for (k = 0U; k < 3U; k++) {
            if (!arr[k]->got_fin && arr[k]->rx_len > 0U) {
                now += 1U;
                inject_tcp(&core, arr[k]->port, arr[k]->cli_seq, arr[k]->srv_seq,
                           TCP_FL_ACK, NULL, 0U, now);
            }
        }
        for (k = 0U; k < tx.count; k++) {
            ParsedTcp p = parse_tx_tcp(&tx, k);
            FakeClient *dst = (p.dst_port == c1.port) ? &c1 :
                              (p.dst_port == c2.port) ? &c2 :
                              (p.dst_port == c3.port) ? &c3 : NULL;
            if (dst == NULL) {
                continue;
            }
            if (p.payload_len > 0U && p.seq == dst->srv_seq) {
                memcpy(dst->rx_buf + dst->rx_len, p.payload, p.payload_len);
                dst->rx_len += p.payload_len;
                dst->srv_seq += (uint32_t)p.payload_len;
            }
            if ((p.flags & TCP_FL_FIN) != 0U && p.seq == dst->srv_seq) {
                dst->got_fin = true;
                dst->srv_seq += 1U;
            }
        }
        tx.count = 0U;
    }
    assert(c1.got_fin && c2.got_fin && c3.got_fin);
    assert(app.time_get_calls == 1U && app.alarm_post_calls == 1U);
    body = find_http_body(&c1, &hdr_len, &body_len);
    assert(body != NULL && body_len == 2400U && memcmp(body, app.console_json, 2400U) == 0);
    body = find_http_body(&c2, &hdr_len, &body_len);
    assert(body != NULL && body_len == strlen(app.time_json) &&
           memcmp(body, app.time_json, body_len) == 0);
    body = find_http_body(&c3, &hdr_len, &body_len);
    assert(body != NULL && body_len == strlen(app.alarm_post_resp) &&
           memcmp(body, app.alarm_post_resp, body_len) == 0);

    /* 6. NULL callbacks return 501 Not Implemented and release json_owner */
    {
        NetHttpAppOps null_ops;
        const char *reqs[6] = {
            "GET /api/console?since=0 HTTP/1.1\r\n\r\n",
            "POST /api/console HTTP/1.1\r\nContent-Length: 2\r\n\r\n{}",
            "GET /api/time HTTP/1.1\r\n\r\n",
            "POST /api/time HTTP/1.1\r\nContent-Length: 2\r\n\r\n{}",
            "GET /api/alarm HTTP/1.1\r\n\r\n",
            "POST /api/alarm HTTP/1.1\r\nContent-Length: 2\r\n\r\n{}"
        };
        size_t r;

        memset(&null_ops, 0, sizeof(null_ops));
        setup_env(&core, &tcp, &http, &tx, &app);
        net_http_init(&http, &tcp, &null_ops, NULL);
        for (r = 0U; r < 6U; r++) {
            client_connect(&core, &tx, &cli, (uint16_t)(40650U + r),
                           (uint32_t)(1000U + r * 1000U), &now);
            client_send_str(&core, &tx, &cli, reqs[r], true, &now);
            body = find_http_body(&cli, &hdr_len, &body_len);
            assert(body != NULL);
            assert(header_contains(&cli, hdr_len, "HTTP/1.1 501 Not Implemented\r\n"));
            assert(http.json_owner == NULL);
        }
    }
}

static size_t build_ws_masked_frame(uint8_t *out, uint8_t opcode,
                                   const uint8_t mask[4],
                                   const uint8_t *payload, size_t len)
{
    size_t i;
    out[0] = (uint8_t)(0x80U | (opcode & 0x0FU));
    assert(len < 126U);
    out[1] = (uint8_t)(0x80U | len);
    memcpy(out + 2U, mask, 4U);
    for (i = 0U; i < len; i++) {
        out[6U + i] = (uint8_t)(payload[i] ^ mask[i & 3U]);
    }
    return 6U + len;
}

static void test_ws_audio_and_stream_routes(void)
{
    static NetCore core;
    static NetTcp tcp;
    static NetHttp http;
    static CaptureTx tx;
    static MockApp app;
    static FakeClient c1;
    static FakeClient c2;
    static const uint8_t mask[4] = { 0x37U, 0xFAU, 0x21U, 0x3DU };
    uint32_t now = 900U;
    size_t hdr_len = 0U;
    size_t body_len = 0U;
    const uint8_t *body;
    uint8_t ws_frame[128];
    uint8_t pcm_bytes[8];
    size_t n;
    size_t i;
    bool found_ws_timeout = false;

    setup_env(&core, &tcp, &http, &tx, &app);

    /* 1. Upgrade GET /ws/audio with RFC 6455 test key. */
    client_connect(&core, &tx, &c1, 40700U, 1000U, &now);
    client_send_str(&core, &tx, &c1,
                    "GET /ws/audio HTTP/1.1\r\n"
                    "Host: mp3player.local\r\n"
                    "Upgrade: websocket\r\n"
                    "Connection: keep-alive, Upgrade\r\n"
                    "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n",
                    true, &now);
    body = find_http_body(&c1, &hdr_len, &body_len);
    assert(body != NULL && body_len == 0U);
    assert(header_contains(&c1, hdr_len, "HTTP/1.1 101 Switching Protocols\r\n"));
    assert(header_contains(&c1, hdr_len, "Upgrade: websocket\r\n"));
    assert(header_contains(&c1, hdr_len, "Connection: Upgrade\r\n"));
    assert(header_contains(&c1, hdr_len,
                           "Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=\r\n"));
    assert(http.ws_conn != NULL);
    assert(http.ws_conn->state == NET_HTTP_CONN_WS_AUDIO);
    assert(app.ws_accept_calls == 1U && app.ws_active);
    for (i = 0U; i < NET_TCP_MAX_CONNS; i++) {
        if (tcp.conns[i].remote_port == 40700U &&
            tcp.conns[i].idle_timeout_ms == 60000U) {
            found_ws_timeout = true;
        }
    }
    assert(found_ws_timeout);
    c1.rx_len = 0U;

    /* 2. Dispatch masked text JSON frame. */
    n = build_ws_masked_frame(ws_frame, 0x1U, mask,
                              (const uint8_t *)"{\"rate\":48000}", 14U);
    client_send(&core, &tx, &c1, ws_frame, n, true, &now);
    assert(app.ws_text_calls == 1U);
    assert(strcmp(app.ws_last_text, "{\"rate\":48000}") == 0);

    /* 3. Dispatch masked binary PCM frame (2 stereo frames) and check rx_window backpressure. */
    pcm_bytes[0] = 0x34U; pcm_bytes[1] = 0x12U; /* +0x1234 */
    pcm_bytes[2] = 0xCCU; pcm_bytes[3] = 0xEDU; /* -0x1234 */
    pcm_bytes[4] = 0x01U; pcm_bytes[5] = 0x00U; /* +1 */
    pcm_bytes[6] = 0xFFU; pcm_bytes[7] = 0xFFU; /* -1 */
    app.ws_rx_wnd = 0U;
    n = build_ws_masked_frame(ws_frame, 0x2U, mask, pcm_bytes, sizeof(pcm_bytes));
    client_send(&core, &tx, &c1, ws_frame, n, true, &now);
    assert(app.ws_pcm_calls == 1U && app.ws_pcm_frames == 2U);
    assert(app.ws_pcm[0] == 0x1234 && app.ws_pcm[1] == -0x1234);
    assert(app.ws_pcm[2] == 1 && app.ws_pcm[3] == -1);
    assert(c1.last_wnd == 0U);

    /* Recover window and verify net_http_ws_audio_wake_window clamps to 3*NET_TCP_MSS. */
    app.ws_rx_wnd = 8000U;
    tx.count = 0U;
    net_http_ws_audio_wake_window(&http, ++now);
    drain_tx_for_client(&core, &tx, &c1, true, &now);
    assert(c1.last_wnd == (uint16_t)(3U * NET_TCP_MSS));

    app.ws_rx_wnd = 1024U;
    tx.count = 0U;
    net_http_ws_audio_wake_window(&http, ++now);
    drain_tx_for_client(&core, &tx, &c1, true, &now);
    assert(c1.last_wnd == 1024U);

    /* 4. PING -> unmasked PONG reply. */
    c1.rx_len = 0U;
    n = build_ws_masked_frame(ws_frame, 0x9U, mask, (const uint8_t *)"yo", 2U);
    client_send(&core, &tx, &c1, ws_frame, n, true, &now);
    assert(c1.rx_len == 4U);
    assert(c1.rx_buf[0] == 0x8AU && c1.rx_buf[1] == 2U &&
           c1.rx_buf[2] == 'y' && c1.rx_buf[3] == 'o');

    /* 5. 2nd browser tab upgrading /ws/audio evicts older ws_conn BEFORE ws_audio_accept! */
    c1.rx_len = 0U;
    client_connect(&core, &tx, &c2, 40701U, 2000U, &now);
    tx.count = 0U;
    inject_tcp(&core, c2.port, c2.cli_seq, c2.srv_seq, TCP_FL_PSH | TCP_FL_ACK,
               (const uint8_t *)"GET /ws/audio HTTP/1.1\r\n"
                                "Upgrade: websocket\r\n"
                                "Connection: Upgrade\r\n"
                                "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n",
               112U, now);
    c2.cli_seq += 112U;
    for (i = 0U; i < tx.count; i++) {
        ParsedTcp p = parse_tx_tcp(&tx, i);
        if (p.dst_port == c1.port) {
            if (p.payload_len > 0U && p.seq == c1.srv_seq) {
                memcpy(c1.rx_buf + c1.rx_len, p.payload, p.payload_len);
                c1.rx_len += p.payload_len;
                c1.srv_seq += (uint32_t)p.payload_len;
            }
            if ((p.flags & TCP_FL_FIN) != 0U) {
                c1.got_fin = true;
            }
        } else if (p.dst_port == c2.port) {
            if (p.payload_len > 0U && p.seq == c2.srv_seq) {
                memcpy(c2.rx_buf + c2.rx_len, p.payload, p.payload_len);
                c2.rx_len += p.payload_len;
                c2.srv_seq += (uint32_t)p.payload_len;
            }
        }
    }
    tx.count = 0U;
    assert(c1.rx_len == 4U && c1.rx_buf[0] == 0x88U && c1.rx_buf[1] == 2U);
    assert(!c1.got_fin);
    /* ACKing c1's CLOSE frame lets net_tcp flush pending FIN. */
    inject_tcp(&core, c1.port, c1.cli_seq, c1.srv_seq, TCP_FL_ACK, NULL, 0U, ++now);
    drain_tx_for_client(&core, &tx, &c1, true, &now);
    assert(c1.got_fin);
    body = find_http_body(&c2, &hdr_len, &body_len);
    assert(body != NULL && header_contains(&c2, hdr_len, "HTTP/1.1 101 Switching Protocols\r\n"));
    assert(app.ws_accept_calls == 2U && app.ws_close_calls == 1U && app.ws_active);
    assert(strcmp(app.ws_events, "ACA") == 0);
    assert(http.ws_conn != NULL && http.ws_conn->tcp_conn->remote_port == 40701U);

    /* Explicit net_http_close_ws_audio detaches cleanly without double-close on TCP teardown. */
    net_http_close_ws_audio(&http, ++now);
    assert(http.ws_conn == NULL);
    assert(app.ws_close_calls == 2U && !app.ws_active);
    drain_tx_for_client(&core, &tx, &c2, true, &now);
    assert(app.ws_close_calls == 2U);

    /* Client-initiated WS CLOSE replies with unmasked CLOSE (1000) and invokes close once. */
    setup_env(&core, &tcp, &http, &tx, &app);
    client_connect(&core, &tx, &c1, 40705U, 1000U, &now);
    client_send_str(&core, &tx, &c1,
                    "GET /ws/audio HTTP/1.1\r\nUpgrade: websocket\r\n"
                    "Connection: Upgrade\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n",
                    true, &now);
    c1.rx_len = 0U;
    c1.got_fin = false;
    {
        uint8_t close_body[2] = { 0x03U, 0xE8U };
        n = build_ws_masked_frame(ws_frame, 0x8U, mask, close_body, 2U);
    }
    client_send(&core, &tx, &c1, ws_frame, n, true, &now);
    assert(http.ws_conn == NULL && app.ws_close_calls == 1U && c1.got_fin);
    assert(c1.rx_len == 4U && c1.rx_buf[0] == 0x88U && c1.rx_buf[1] == 2U &&
           c1.rx_buf[2] == 0x03U && c1.rx_buf[3] == 0xE8U);

    /* Unmasked client WS frame (protocol error) replies with CLOSE 1002 and closes cleanly. */
    setup_env(&core, &tcp, &http, &tx, &app);
    client_connect(&core, &tx, &c1, 40706U, 1000U, &now);
    client_send_str(&core, &tx, &c1,
                    "GET /ws/audio HTTP/1.1\r\nUpgrade: websocket\r\n"
                    "Connection: Upgrade\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n",
                    true, &now);
    c1.rx_len = 0U;
    c1.got_fin = false;
    {
        uint8_t bad_frame[4] = { 0x81U, 0x02U, 'h', 'i' };
        client_send(&core, &tx, &c1, bad_frame, sizeof(bad_frame), true, &now);
    }
    assert(http.ws_conn == NULL && app.ws_close_calls == 1U && c1.got_fin);
    assert(c1.rx_len == 4U && c1.rx_buf[0] == 0x88U && c1.rx_buf[1] == 2U &&
           c1.rx_buf[2] == 0x03U && c1.rx_buf[3] == 0xEAU);

    /* Pipelined WS text frame arriving in the same TCP segment as GET /ws/audio. */
    setup_env(&core, &tcp, &http, &tx, &app);
    client_connect(&core, &tx, &c1, 40707U, 1000U, &now);
    {
        static const char req[] =
            "GET /ws/audio HTTP/1.1\r\nUpgrade: websocket\r\n"
            "Connection: Upgrade\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n";
        uint8_t combined[256];
        size_t rlen = strlen(req);
        size_t flen;
        memcpy(combined, req, rlen);
        flen = build_ws_masked_frame(combined + rlen, 0x1U, mask,
                                     (const uint8_t *)"{\"rate\":44100}", 14U);
        client_send(&core, &tx, &c1, combined, rlen + flen, true, &now);
    }
    body = find_http_body(&c1, &hdr_len, &body_len);
    assert(body != NULL && header_contains(&c1, hdr_len, "HTTP/1.1 101 Switching Protocols\r\n"));
    assert(app.ws_text_calls == 1U && strcmp(app.ws_last_text, "{\"rate\":44100}") == 0);

    /* Reentrant net_http_close_ws_audio() from ws_audio_text suppresses trailing frames + CLOSE. */
    setup_env(&core, &tcp, &http, &tx, &app);
    client_connect(&core, &tx, &c1, 40708U, 1000U, &now);
    client_send_str(&core, &tx, &c1,
                    "GET /ws/audio HTTP/1.1\r\nUpgrade: websocket\r\n"
                    "Connection: Upgrade\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n",
                    true, &now);
    c1.rx_len = 0U;
    c1.got_fin = false;
    app.ws_close_on_text = true;
    app.ws_close_on_text_http = &http;
    app.ws_close_on_text_now = now;
    {
        uint8_t batch[128];
        uint8_t close_body[2] = { 0x03U, 0xE8U };
        size_t pos = 0U;
        pos += build_ws_masked_frame(batch + pos, 0x1U, mask,
                                     (const uint8_t *)"{\"cmd\":\"stop\"}", 14U);
        pos += build_ws_masked_frame(batch + pos, 0x2U, mask, pcm_bytes, 4U);
        pos += build_ws_masked_frame(batch + pos, 0x1U, mask,
                                     (const uint8_t *)"{\"late\":1}", 10U);
        pos += build_ws_masked_frame(batch + pos, 0x9U, mask,
                                     (const uint8_t *)"hi", 2U);
        pos += build_ws_masked_frame(batch + pos, 0x8U, mask, close_body, 2U);
        client_send(&core, &tx, &c1, batch, pos, true, &now);
    }
    assert(http.ws_conn == NULL && c1.got_fin);
    assert(app.ws_text_calls == 1U && app.ws_pcm_calls == 0U && app.ws_close_calls == 1U);
    assert(c1.rx_len == 4U && c1.rx_buf[0] == 0x88U && c1.rx_buf[1] == 2U &&
           c1.rx_buf[2] == 0x03U && c1.rx_buf[3] == 0xE8U);

    /* Reentrant net_http_close_ws_audio() from ws_audio_text ignores trailing unmasked protocol error. */
    setup_env(&core, &tcp, &http, &tx, &app);
    client_connect(&core, &tx, &c1, 40709U, 1000U, &now);
    client_send_str(&core, &tx, &c1,
                    "GET /ws/audio HTTP/1.1\r\nUpgrade: websocket\r\n"
                    "Connection: Upgrade\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n",
                    true, &now);
    c1.rx_len = 0U;
    c1.got_fin = false;
    app.ws_close_on_text = true;
    app.ws_close_on_text_http = &http;
    app.ws_close_on_text_now = now;
    {
        uint8_t batch[64];
        size_t pos = 0U;
        pos += build_ws_masked_frame(batch + pos, 0x1U, mask,
                                     (const uint8_t *)"{\"cmd\":\"stop\"}", 14U);
        batch[pos++] = 0x81U; /* unmasked client text frame -> protocol error */
        batch[pos++] = 0x02U;
        batch[pos++] = 'o';
        batch[pos++] = 'k';
        client_send(&core, &tx, &c1, batch, pos, true, &now);
    }
    assert(http.ws_conn == NULL && c1.got_fin);
    assert(app.ws_text_calls == 1U && app.ws_close_calls == 1U);
    assert(c1.rx_len == 4U && c1.rx_buf[0] == 0x88U && c1.rx_buf[1] == 2U &&
           c1.rx_buf[2] == 0x03U && c1.rx_buf[3] == 0xE8U);

    /* 5c. Abrupt peer TCP FIN without WS CLOSE -> net_http_poll() closes CLOSE_WAIT immediately. */
    setup_env(&core, &tcp, &http, &tx, &app);
    client_connect(&core, &tx, &c1, 40705U, 1000U, &now);
    client_send_str(&core, &tx, &c1,
                    "GET /ws/audio HTTP/1.1\r\nHost: x\r\nUpgrade: websocket\r\n"
                    "Connection: Upgrade\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n",
                    false, &now);
    assert(http.ws_conn != NULL && http.ws_conn->tcp_conn != NULL);
    drain_tx_for_client(&core, &tx, &c1, true, &now);
    c1.rx_len = 0U;
    c1.got_fin = false;
    inject_tcp(&core, c1.port, c1.cli_seq, c1.srv_seq,
               (uint8_t)(TCP_FL_FIN | TCP_FL_ACK), NULL, 0U, now);
    c1.cli_seq += 1U;
    drain_tx_for_client(&core, &tx, &c1, false, &now);
    assert(http.ws_conn != NULL && http.ws_conn->tcp_conn->state == NET_TCP_CLOSE_WAIT);
    assert(app.ws_close_calls == 0U);
    net_http_poll(&http, now);
    drain_tx_for_client(&core, &tx, &c1, true, &now);
    assert(http.ws_conn == NULL && app.ws_close_calls == 1U && c1.got_fin);

    /* 6. Missing WS headers -> 400; non-GET -> 405; OTA active -> 409; accept=false -> 409. */
    setup_env(&core, &tcp, &http, &tx, &app);
    client_connect(&core, &tx, &c1, 40702U, 3000U, &now);
    client_send_str(&core, &tx, &c1, "GET /ws/audio HTTP/1.1\r\nHost: x\r\n\r\n", true, &now);
    body = find_http_body(&c1, &hdr_len, &body_len);
    assert(body != NULL && header_contains(&c1, hdr_len, "HTTP/1.1 400 Bad Request\r\n"));

    client_connect(&core, &tx, &c1, 40703U, 4000U, &now);
    client_send_str(&core, &tx, &c1, "POST /ws/audio HTTP/1.1\r\nContent-Length: 0\r\n\r\n", true, &now);
    body = find_http_body(&c1, &hdr_len, &body_len);
    assert(body != NULL && header_contains(&c1, hdr_len, "HTTP/1.1 405 Method Not Allowed\r\n"));

    app.ws_accept_allow = false;
    app.ws_accept_status = 409;
    client_connect(&core, &tx, &c1, 40704U, 5000U, &now);
    client_send_str(&core, &tx, &c1,
                    "GET /ws/audio HTTP/1.1\r\nUpgrade: websocket\r\n"
                    "Connection: Upgrade\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n",
                    true, &now);
    body = find_http_body(&c1, &hdr_len, &body_len);
    assert(body != NULL && header_contains(&c1, hdr_len, "HTTP/1.1 409 Conflict\r\n"));
    assert(http.ws_conn == NULL);

    /* Active OTA blocks /ws/audio with 409 before calling ws_audio_accept. */
    setup_env(&core, &tcp, &http, &tx, &app);
    client_connect(&core, &tx, &c1, 40710U, 1000U, &now);
    client_send_str(&core, &tx, &c1,
                    "POST /api/ota HTTP/1.1\r\nContent-Length: 100\r\n\r\n", true, &now);
    assert(http.ota_conn != NULL);
    client_connect(&core, &tx, &c2, 40711U, 2000U, &now);
    client_send_str(&core, &tx, &c2,
                    "GET /ws/audio HTTP/1.1\r\nUpgrade: websocket\r\n"
                    "Connection: Upgrade\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n",
                    true, &now);
    body = find_http_body(&c2, &hdr_len, &body_len);
    assert(body != NULL && header_contains(&c2, hdr_len, "HTTP/1.1 409 Conflict\r\n"));
    assert(app.ws_accept_calls == 0U && http.ws_conn == NULL);

    /* 7. GET/POST /api/stream, wrong verb -> 405, NULL callbacks -> 501. */
    setup_env(&core, &tcp, &http, &tx, &app);
    client_connect(&core, &tx, &c1, 40720U, 1000U, &now);
    client_send_str(&core, &tx, &c1, "GET /api/stream HTTP/1.1\r\nHost: x\r\n\r\n", true, &now);
    assert(app.stream_get_calls == 1U);
    body = find_http_body(&c1, &hdr_len, &body_len);
    assert(body != NULL && header_contains(&c1, hdr_len, "HTTP/1.1 200 OK\r\n"));
    assert(body_len == strlen(app.stream_json) &&
           memcmp(body, app.stream_json, body_len) == 0);

    client_connect(&core, &tx, &c1, 40721U, 2000U, &now);
    client_send_str(&core, &tx, &c1,
                    "POST /api/stream HTTP/1.1\r\nContent-Length: 17\r\n\r\n{\"action\":\"stop\"}",
                    true, &now);
    assert(app.stream_post_calls == 1U);
    assert(strcmp(app.last_stream_body, "{\"action\":\"stop\"}") == 0);
    body = find_http_body(&c1, &hdr_len, &body_len);
    assert(body != NULL && header_contains(&c1, hdr_len, "HTTP/1.1 200 OK\r\n"));

    client_connect(&core, &tx, &c1, 40722U, 3000U, &now);
    client_send_str(&core, &tx, &c1, "DELETE /api/stream HTTP/1.1\r\nHost: x\r\n\r\n", true, &now);
    body = find_http_body(&c1, &hdr_len, &body_len);
    assert(body != NULL && header_contains(&c1, hdr_len, "HTTP/1.1 405 Method Not Allowed\r\n"));

    {
        NetHttpAppOps null_ops;
        memset(&null_ops, 0, sizeof(null_ops));
        setup_env(&core, &tcp, &http, &tx, &app);
        net_http_init(&http, &tcp, &null_ops, NULL);

        client_connect(&core, &tx, &c1, 40730U, 1000U, &now);
        client_send_str(&core, &tx, &c1, "GET /api/stream HTTP/1.1\r\n\r\n", true, &now);
        body = find_http_body(&c1, &hdr_len, &body_len);
        assert(body != NULL && header_contains(&c1, hdr_len, "HTTP/1.1 501 Not Implemented\r\n"));

        client_connect(&core, &tx, &c1, 40731U, 2000U, &now);
        client_send_str(&core, &tx, &c1,
                        "POST /api/stream HTTP/1.1\r\nContent-Length: 2\r\n\r\n{}",
                        true, &now);
        body = find_http_body(&c1, &hdr_len, &body_len);
        assert(body != NULL && header_contains(&c1, hdr_len, "HTTP/1.1 501 Not Implemented\r\n"));

        client_connect(&core, &tx, &c1, 40732U, 3000U, &now);
        client_send_str(&core, &tx, &c1,
                        "GET /ws/audio HTTP/1.1\r\nUpgrade: websocket\r\n"
                        "Connection: Upgrade\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n",
                        true, &now);
        body = find_http_body(&c1, &hdr_len, &body_len);
        assert(body != NULL && header_contains(&c1, hdr_len, "HTTP/1.1 501 Not Implemented\r\n"));
    }
}

static void test_sd_upload_and_sd_routes(void)
{
    static NetCore core;
    static NetTcp tcp;
    static NetHttp http;
    static CaptureTx tx;
    static MockApp app;
    static FakeClient cli;
    static FakeClient cli2;
    static uint8_t payload[4096];
    static char long_query[320];
    static char req_buf[1200];
    uint32_t now = 500U;
    size_t i;
    size_t qpos = 0U;
    size_t hdr_len = 0U;
    size_t body_len = 0U;
    const uint8_t *body;
    size_t off;
    const size_t chunks[4] = { 1000U, 1000U, 1096U, 1000U };
    bool found_timeout = false;

    assert(NET_HTTP_MAX_CONNS == 4U);
    assert(NET_HTTP_QUERY_MAX == 128U);

    for (i = 0U; i < sizeof(payload); i++) {
        payload[i] = (uint8_t)((i * 53U + 7U) & 0xFFU);
    }

    /* Build > 200 B URL-encoded CJK query string. */
    qpos = copy_str(long_query, sizeof(long_query), "path=%2Fupload%2F");
    for (i = 0U; i < 8U; i++) {
        qpos += copy_str(long_query + qpos, sizeof(long_query) - qpos,
                         "%E5%91%A8%E6%9D%B0%E4%BC%A6");
    }
    qpos += copy_str(long_query + qpos, sizeof(long_query) - qpos, ".mp3&rescan=1");
    assert(qpos > 200U);

    /* 1. Long CJK query + Expect: 100-continue + multi-chunk body + finish. */
    setup_env(&core, &tcp, &http, &tx, &app);
    (void)snprintf(req_buf, sizeof(req_buf),
                   "POST /api/upload?%s HTTP/1.1\r\n"
                   "Host: mp3player.local\r\n"
                   "Expect: 100-continue\r\n"
                   "Content-Length: 4096\r\n\r\n",
                   long_query);
    assert(strlen(req_buf) < NET_HTTP_MAX_HDR_LEN);

    client_connect(&core, &tx, &cli, 40800U, 1000U, &now);
    client_send_str(&core, &tx, &cli, req_buf, true, &now);
    assert(app.upload_begin_calls == 1U);
    assert(app.upload_begin_len == 4096U);
    assert(app.upload_last_query_len == qpos);
    assert(strcmp(app.upload_last_query, long_query) == 0);
    assert(http.upload_conn != NULL);
    assert(http.upload_conn->state == NET_HTTP_CONN_RECV_UPLOAD);
    assert(cli.rx_len == strlen("HTTP/1.1 100 Continue\r\n\r\n"));
    assert(memcmp(cli.rx_buf, "HTTP/1.1 100 Continue\r\n\r\n", cli.rx_len) == 0);

    for (i = 0U; i < NET_TCP_MAX_CONNS; i++) {
        if (tcp.conns[i].remote_port == 40800U &&
            tcp.conns[i].idle_timeout_ms == NET_TCP_OTA_TIMEOUT_MS) {
            found_timeout = true;
        }
    }
    assert(found_timeout);

    cli.rx_len = 0U;
    cli.rx_segments = 0U;

    /* Mutual exclusion while upload_conn != NULL. */
    client_connect(&core, &tx, &cli2, 40801U, 2000U, &now);
    client_send_str(&core, &tx, &cli2,
                    "POST /api/upload?path=%2Fupload%2Fb.mp3 HTTP/1.1\r\n"
                    "Content-Length: 100\r\n\r\n", true, &now);
    body = find_http_body(&cli2, &hdr_len, &body_len);
    assert(body != NULL && header_contains(&cli2, hdr_len, "HTTP/1.1 409 Conflict\r\n"));
    assert(app.upload_begin_calls == 1U && app.upload_abort_calls == 0U);

    client_connect(&core, &tx, &cli2, 40802U, 2100U, &now);
    client_send_str(&core, &tx, &cli2,
                    "POST /api/ota HTTP/1.1\r\nContent-Length: 100\r\n\r\n",
                    true, &now);
    body = find_http_body(&cli2, &hdr_len, &body_len);
    assert(body != NULL && header_contains(&cli2, hdr_len, "HTTP/1.1 409 Conflict\r\n"));
    assert(app.ota_begin_calls == 0U && app.upload_abort_calls == 0U);

    client_connect(&core, &tx, &cli2, 40803U, 2200U, &now);
    client_send_str(&core, &tx, &cli2,
                    "GET /ws/audio HTTP/1.1\r\nUpgrade: websocket\r\n"
                    "Connection: Upgrade\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n",
                    true, &now);
    body = find_http_body(&cli2, &hdr_len, &body_len);
    assert(body != NULL && header_contains(&cli2, hdr_len, "HTTP/1.1 409 Conflict\r\n"));
    assert(app.ws_accept_calls == 0U && http.ws_conn == NULL && app.upload_abort_calls == 0U);

    off = 0U;
    for (i = 0U; i < 4U; i++) {
        client_send(&core, &tx, &cli, payload + off, chunks[i], true, &now);
        off += chunks[i];
    }
    assert(app.upload_pos == 4096U);
    assert(memcmp(app.upload_buf, payload, 4096U) == 0);
    assert(app.upload_finish_calls == 1U);
    assert(app.upload_abort_calls == 0U);
    assert(http.upload_conn == NULL);
    assert(http.stats.ota_uploads == 0U && http.stats.ota_aborts == 0U);

    body = find_http_body(&cli, &hdr_len, &body_len);
    assert(body != NULL && header_contains(&cli, hdr_len, "HTTP/1.1 200 OK\r\n"));
    assert(body_len == strlen(app.upload_finish_resp));
    assert(memcmp(body, app.upload_finish_resp, body_len) == 0);
    assert(cli.got_fin);

    /* 2. Header + full body in the same TCP segment (with long query). */
    setup_env(&core, &tcp, &http, &tx, &app);
    {
        uint8_t combined[1200];
        size_t hlen = (size_t)snprintf((char *)combined, sizeof(combined),
                                       "POST /api/upload?%s HTTP/1.1\r\n"
                                       "Content-Length: 120\r\n\r\n",
                                       long_query);
        memcpy(combined + hlen, payload, 120U);
        client_connect(&core, &tx, &cli, 40810U, 1000U, &now);
        client_send(&core, &tx, &cli, combined, hlen + 120U, true, &now);
        assert(app.upload_begin_calls == 1U && app.upload_begin_len == 120U);
        assert(app.upload_last_query_len == qpos);
        assert(strcmp(app.upload_last_query, long_query) == 0);
        assert(app.upload_pos == 120U);
        assert(memcmp(app.upload_buf, payload, 120U) == 0);
        assert(app.upload_finish_calls == 1U);
        assert(app.upload_abort_calls == 0U);
        assert(http.upload_conn == NULL);
        body = find_http_body(&cli, &hdr_len, &body_len);
        assert(body != NULL && header_contains(&cli, hdr_len, "HTTP/1.1 200 OK\r\n"));
    }

    /* 3. Disconnect mid-upload calls upload_abort() once after detaching. */
    setup_env(&core, &tcp, &http, &tx, &app);
    client_connect(&core, &tx, &cli, 40820U, 1000U, &now);
    client_send_str(&core, &tx, &cli,
                    "POST /api/upload?path=%2Fupload%2Fa.mp3 HTTP/1.1\r\n"
                    "Content-Length: 2048\r\n\r\n", true, &now);
    app.upload_abort_check_http = &http;
    app.upload_abort_check_conn = http.upload_conn;
    client_send(&core, &tx, &cli, payload, 512U, true, &now);
    assert(app.upload_abort_calls == 0U && http.upload_conn != NULL);
    tx.count = 0U;
    inject_tcp(&core, cli.port, cli.cli_seq, cli.srv_seq, TCP_FL_RST, NULL, 0U, now);
    assert(app.upload_abort_calls == 1U);
    assert(app.upload_abort_saw_detached);
    assert(app.upload_finish_calls == 0U);
    assert(http.upload_conn == NULL);

    /* 3b. Abrupt peer TCP FIN mid-upload -> net_http_poll() aborts CLOSE_WAIT immediately. */
    setup_env(&core, &tcp, &http, &tx, &app);
    client_connect(&core, &tx, &cli, 40824U, 1000U, &now);
    client_send_str(&core, &tx, &cli,
                    "POST /api/upload?path=%2Fupload%2Fabort_fin.mp3 HTTP/1.1\r\n"
                    "Content-Length: 2048\r\n\r\n", true, &now);
    client_send(&core, &tx, &cli, payload, 512U, true, &now);
    assert(app.upload_abort_calls == 0U && http.upload_conn != NULL);
    cli.got_fin = false;
    inject_tcp(&core, cli.port, cli.cli_seq, cli.srv_seq,
               (uint8_t)(TCP_FL_FIN | TCP_FL_ACK), NULL, 0U, now);
    cli.cli_seq += 1U;
    drain_tx_for_client(&core, &tx, &cli, false, &now);
    assert(http.upload_conn != NULL && http.upload_conn->tcp_conn->state == NET_TCP_CLOSE_WAIT);
    net_http_poll(&http, now);
    drain_tx_for_client(&core, &tx, &cli, true, &now);
    assert(http.upload_conn == NULL && app.upload_abort_calls == 1U && cli.got_fin);

    /* 4. upload_write error (507) aborts exactly once (subsequent RST does not double-abort). */
    setup_env(&core, &tcp, &http, &tx, &app);
    app.upload_write_fail_at_call = 1;
    app.upload_write_status = 507;
    (void)copy_str(app.upload_write_err, sizeof(app.upload_write_err), "insufficient space");
    client_connect(&core, &tx, &cli, 40825U, 1000U, &now);
    client_send_str(&core, &tx, &cli,
                    "POST /api/upload?path=%2Fupload%2Fa.mp3 HTTP/1.1\r\n"
                    "Content-Length: 100\r\n\r\n", true, &now);
    client_send(&core, &tx, &cli, payload, 50U, true, &now);
    body = find_http_body(&cli, &hdr_len, &body_len);
    assert(body != NULL && header_contains(&cli, hdr_len, "HTTP/1.1 507 Insufficient Storage\r\n"));
    assert(strstr((const char *)body, "insufficient space") != NULL);
    assert(app.upload_abort_calls == 1U && http.upload_conn == NULL);
    inject_tcp(&core, cli.port, cli.cli_seq, cli.srv_seq, TCP_FL_RST, NULL, 0U, now);
    assert(app.upload_abort_calls == 1U);

    /* 5. upload_begin error does not latch upload_conn and restores idle timeout. */
    setup_env(&core, &tcp, &http, &tx, &app);
    app.upload_begin_status = 400;
    (void)copy_str(app.upload_begin_err, sizeof(app.upload_begin_err), "bad path");
    client_connect(&core, &tx, &cli, 40826U, 1000U, &now);
    client_send_str(&core, &tx, &cli,
                    "POST /api/upload?path=.. HTTP/1.1\r\n"
                    "Content-Length: 100\r\n\r\n", true, &now);
    body = find_http_body(&cli, &hdr_len, &body_len);
    assert(body != NULL && header_contains(&cli, hdr_len, "HTTP/1.1 400 Bad Request\r\n"));
    assert(http.upload_conn == NULL && app.upload_abort_calls == 0U);
    for (i = 0U; i < NET_TCP_MAX_CONNS; i++) {
        if (tcp.conns[i].remote_port == 40826U) {
            assert(tcp.conns[i].idle_timeout_ms == NET_TCP_IDLE_TIMEOUT_MS);
        }
    }

    /* 6. Active OTA blocks POST /api/upload with 409. */
    setup_env(&core, &tcp, &http, &tx, &app);
    client_connect(&core, &tx, &cli, 40830U, 1000U, &now);
    client_send_str(&core, &tx, &cli,
                    "POST /api/ota HTTP/1.1\r\nContent-Length: 100\r\n\r\n", true, &now);
    assert(http.ota_conn != NULL);
    client_connect(&core, &tx, &cli2, 40831U, 2000U, &now);
    client_send_str(&core, &tx, &cli2,
                    "POST /api/upload?path=%2Fupload%2Fa.mp3 HTTP/1.1\r\n"
                    "Content-Length: 100\r\n\r\n", true, &now);
    body = find_http_body(&cli2, &hdr_len, &body_len);
    assert(body != NULL && header_contains(&cli2, hdr_len, "HTTP/1.1 409 Conflict\r\n"));
    assert(app.upload_begin_calls == 0U && app.ota_abort_calls == 0U);

    /* 7. Validation: 405, 411, 400 empty file, and non-upload long query still 400. */
    setup_env(&core, &tcp, &http, &tx, &app);
    (void)snprintf(req_buf, sizeof(req_buf), "GET /api/upload?%s HTTP/1.1\r\n\r\n", long_query);
    client_connect(&core, &tx, &cli, 40840U, 1000U, &now);
    client_send_str(&core, &tx, &cli, req_buf, true, &now);
    body = find_http_body(&cli, &hdr_len, &body_len);
    assert(body != NULL && header_contains(&cli, hdr_len, "HTTP/1.1 405 Method Not Allowed\r\n"));

    client_connect(&core, &tx, &cli, 40841U, 2000U, &now);
    client_send_str(&core, &tx, &cli,
                    "POST /api/upload?path=%2Fupload%2Fa.mp3 HTTP/1.1\r\n\r\n", true, &now);
    body = find_http_body(&cli, &hdr_len, &body_len);
    assert(body != NULL && header_contains(&cli, hdr_len, "HTTP/1.1 411 Length Required\r\n"));

    client_connect(&core, &tx, &cli, 40842U, 3000U, &now);
    client_send_str(&core, &tx, &cli,
                    "POST /api/upload?path=%2Fupload%2Fa.mp3 HTTP/1.1\r\n"
                    "Content-Length: 0\r\n\r\n", true, &now);
    body = find_http_body(&cli, &hdr_len, &body_len);
    assert(body != NULL && header_contains(&cli, hdr_len, "HTTP/1.1 400 Bad Request\r\n"));
    assert(app.upload_begin_calls == 0U && http.upload_conn == NULL);

    (void)snprintf(req_buf, sizeof(req_buf), "GET /api/tracks?%s HTTP/1.1\r\n\r\n", long_query);
    client_connect(&core, &tx, &cli, 40843U, 4000U, &now);
    client_send_str(&core, &tx, &cli, req_buf, true, &now);
    body = find_http_body(&cli, &hdr_len, &body_len);
    assert(body != NULL && header_contains(&cli, hdr_len, "HTTP/1.1 400 Bad Request\r\n"));

    /* 8. GET /api/sd, POST /api/sd/delete, wrong verbs -> 405, NULL callbacks -> 501. */
    setup_env(&core, &tcp, &http, &tx, &app);
    client_connect(&core, &tx, &cli, 40850U, 1000U, &now);
    client_send_str(&core, &tx, &cli, "GET /api/sd HTTP/1.1\r\nHost: x\r\n\r\n", true, &now);
    assert(app.sd_get_calls == 1U);
    body = find_http_body(&cli, &hdr_len, &body_len);
    assert(body != NULL && header_contains(&cli, hdr_len, "HTTP/1.1 200 OK\r\n"));
    assert(body_len == strlen(app.sd_json) &&
           memcmp(body, app.sd_json, body_len) == 0);

    client_connect(&core, &tx, &cli, 40851U, 2000U, &now);
    client_send_str(&core, &tx, &cli,
                    "POST /api/sd HTTP/1.1\r\nContent-Length: 0\r\n\r\n", true, &now);
    body = find_http_body(&cli, &hdr_len, &body_len);
    assert(body != NULL && header_contains(&cli, hdr_len, "HTTP/1.1 405 Method Not Allowed\r\n"));

    client_connect(&core, &tx, &cli, 40852U, 3000U, &now);
    client_send_str(&core, &tx, &cli,
                    "POST /api/sd/delete HTTP/1.1\r\nContent-Length: 12\r\n\r\n{\"index\":12}",
                    true, &now);
    assert(app.sd_delete_calls == 1U);
    assert(strcmp(app.last_sd_delete_body, "{\"index\":12}") == 0);
    body = find_http_body(&cli, &hdr_len, &body_len);
    assert(body != NULL && header_contains(&cli, hdr_len, "HTTP/1.1 200 OK\r\n"));
    assert(body_len == strlen(app.sd_delete_resp) &&
           memcmp(body, app.sd_delete_resp, body_len) == 0);

    client_connect(&core, &tx, &cli, 40853U, 4000U, &now);
    client_send_str(&core, &tx, &cli, "GET /api/sd/delete HTTP/1.1\r\nHost: x\r\n\r\n", true, &now);
    body = find_http_body(&cli, &hdr_len, &body_len);
    assert(body != NULL && header_contains(&cli, hdr_len, "HTTP/1.1 405 Method Not Allowed\r\n"));

    {
        NetHttpAppOps null_ops;
        memset(&null_ops, 0, sizeof(null_ops));
        setup_env(&core, &tcp, &http, &tx, &app);
        net_http_init(&http, &tcp, &null_ops, NULL);

        client_connect(&core, &tx, &cli, 40860U, 1000U, &now);
        client_send_str(&core, &tx, &cli, "GET /api/sd HTTP/1.1\r\n\r\n", true, &now);
        body = find_http_body(&cli, &hdr_len, &body_len);
        assert(body != NULL && header_contains(&cli, hdr_len, "HTTP/1.1 501 Not Implemented\r\n"));

        client_connect(&core, &tx, &cli, 40861U, 2000U, &now);
        client_send_str(&core, &tx, &cli,
                        "POST /api/sd/delete HTTP/1.1\r\nContent-Length: 2\r\n\r\n{}",
                        true, &now);
        body = find_http_body(&cli, &hdr_len, &body_len);
        assert(body != NULL && header_contains(&cli, hdr_len, "HTTP/1.1 501 Not Implemented\r\n"));

        client_connect(&core, &tx, &cli, 40862U, 3000U, &now);
        client_send_str(&core, &tx, &cli,
                        "POST /api/upload?path=%2Fupload%2Fa.mp3 HTTP/1.1\r\n"
                        "Content-Length: 10\r\n\r\n", true, &now);
        body = find_http_body(&cli, &hdr_len, &body_len);
        assert(body != NULL && header_contains(&cli, hdr_len, "HTTP/1.1 501 Not Implemented\r\n"));

        /* Partial upload ops (missing write/finish) also returns 501. */
        null_ops.upload_begin = mock_upload_begin;
        net_http_init(&http, &tcp, &null_ops, &app);
        client_connect(&core, &tx, &cli, 40863U, 4000U, &now);
        client_send_str(&core, &tx, &cli,
                        "POST /api/upload?path=%2Fupload%2Fa.mp3 HTTP/1.1\r\n"
                        "Content-Length: 10\r\n\r\n", true, &now);
        body = find_http_body(&cli, &hdr_len, &body_len);
        assert(body != NULL && header_contains(&cli, hdr_len, "HTTP/1.1 501 Not Implemented\r\n"));
        assert(app.upload_begin_calls == 0U && http.upload_conn == NULL);
    }
}

int main(void)
{
    test_webui_gzip_streaming();
    test_rest_get_and_404_405();
    test_post_control_and_json_helpers();
    test_ota_expect_continue_split_abort_and_errors();
    test_parallel_json_no_clobber_both_complete();
    test_round1_regressions();
    test_console_time_alarm_routes();
    test_ws_audio_and_stream_routes();
    test_sd_upload_and_sd_routes();
    test_json_escape_utf8_and_bounds();
    puts("PASS: net-http");
    return 0;
}
