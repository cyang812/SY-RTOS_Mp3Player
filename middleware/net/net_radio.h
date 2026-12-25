#ifndef NET_RADIO_H
#define NET_RADIO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "net_core.h"
#include "net_tcp.h"

#define NET_RADIO_DNS_PORT           49154U
#define NET_RADIO_URL_MAX            256U
#define NET_RADIO_TITLE_MAX          128U
#define NET_RADIO_STATION_MAX        96U
#define NET_RADIO_ERR_MAX            64U

#define NET_RADIO_DNS_TIMEOUT_MS     1000U
#define NET_RADIO_DNS_MAX_ATTEMPTS   4U
#define NET_RADIO_CONNECT_RETRY_MS   50U
#define NET_RADIO_CONNECT_TIMEOUT_MS 1000U
#define NET_RADIO_STALL_TIMEOUT_MS   10000U
#define NET_RADIO_MAX_REDIRECTS      2U
#define NET_RADIO_BACKPRESSURE_MIN   NET_TCP_MSS
#define NET_RADIO_BACKPRESSURE_OPEN  4096U
#define NET_RADIO_RX_WINDOW_MAX      (3U * NET_TCP_MSS)
#define NET_RADIO_WINDOW_WAKE_MS     250U

typedef enum {
    NET_RADIO_IDLE = 0,
    NET_RADIO_DNS,
    NET_RADIO_CONNECTING,
    NET_RADIO_HTTP_HDR,
    NET_RADIO_STREAMING,
    NET_RADIO_ERROR
} NetRadioState;

typedef enum {
    NET_RADIO_CODEC_NONE = 0,
    NET_RADIO_CODEC_MP3 = 1,
    NET_RADIO_CODEC_WAV = 2
} NetRadioCodec;

typedef struct {
    bool (*on_stream_start)(void *ctx, NetRadioCodec codec,
                            uint32_t sample_rate, uint8_t channels,
                            const char *station);
    size_t (*stream_free)(void *ctx);
    /* For NET_RADIO_CODEC_WAV, len is always a whole-frame (channels * 2)
     * multiple clamped to stream_free() (when non-NULL). Implementations must
     * write whole-frame multiples (all-or-nothing or frame-aligned); a short
     * frame-aligned return drops the remaining whole frames cleanly, while a
     * non-frame-aligned short return fails the stream ("wav stream misaligned"). */
    size_t (*stream_push)(void *ctx, const uint8_t *data, size_t len);
    void (*stream_eof)(void *ctx, bool error);
    void (*on_meta)(void *ctx, const char *title, const char *station);
} NetRadioOps;

typedef struct {
    NetRadioState state;
    NetRadioCodec codec;
    uint32_t sample_rate;
    uint8_t channels;
    uint16_t bitrate_kbps;
    uint32_t icy_metaint;
    uint32_t bytes_rx;
    char title[NET_RADIO_TITLE_MAX];
    char station[NET_RADIO_STATION_MAX];
    char url[NET_RADIO_URL_MAX];
    char last_error[NET_RADIO_ERR_MAX];
} NetRadioInfo;

typedef struct {
    NetCore *core;
    NetTcp *tcp;
    NetTcpConn *conn;
    NetRadioOps ops;
    void *ops_ctx;

    uint32_t seed;
    uint32_t seq;
    uint32_t dhcp_dns_ip;
    uint32_t active_dns_ip;
    uint32_t target_ip;
    uint16_t dns_tx_id;
    uint16_t port;
    uint16_t host_off;
    uint16_t host_len;
    uint16_t path_off;

    NetRadioState state;
    NetRadioCodec codec;
    uint8_t dns_attempt;
    uint8_t redirects;
    uint8_t hdr_stage;
    uint8_t chunk_state;
    uint8_t meta_state;
    uint8_t wav_state;
    uint8_t wav_pos;
    uint8_t wav_rem_len;
    uint8_t wav_channels;
    bool line_overflow;
    bool is_icy_status;
    bool content_type_seen;
    bool chunked;
    bool chunk_has_digit;
    bool chunk_in_ext;
    bool trailer_empty;
    bool redirect_url_ready;
    bool redirect_pending;
    bool dns_pending;
    bool connect_pending;
    bool req_pending;
    bool stream_started;
    bool window_paused;
    bool window_wake_pending;
    bool wav_fmt_seen;

    uint16_t http_status;
    uint16_t bitrate_kbps;
    uint16_t scratch_len;
    uint16_t meta_rem;
    uint16_t wav_hdr_bytes;
    uint32_t icy_sr;
    uint32_t icy_metaint;
    uint32_t meta_audio_rem;
    uint32_t chunk_rem;
    uint32_t wav_skip_rem;
    uint32_t wav_rate;
    uint32_t bytes_rx;

    uint32_t last_activity_ms;
    uint32_t connect_start_ms;
    uint32_t last_connect_try_ms;
    uint32_t window_wake_ms;

    uint8_t wav_buf[16];
    uint8_t wav_rem[4];

    char url[NET_RADIO_URL_MAX];
    char title[NET_RADIO_TITLE_MAX];
    char station[NET_RADIO_STATION_MAX];
    char last_error[NET_RADIO_ERR_MAX];

    union {
        char line[288];
        char meta[256];
        char dns_host[256];
    } scratch;
} NetRadio;

void net_radio_init(NetRadio *radio, NetCore *core, NetTcp *tcp,
                    uint32_t seed, const NetRadioOps *ops, void *ops_ctx);
void net_radio_set_dns(NetRadio *radio, uint32_t dhcp_dns_ip);
bool net_radio_validate_url(const char *url, char *err_out, size_t err_cap);
bool net_radio_start(NetRadio *radio, const char *url, uint32_t now_ms,
                     char *err_out, size_t err_cap);
void net_radio_stop(NetRadio *radio, uint32_t now_ms);
void net_radio_poll(NetRadio *radio, uint32_t now_ms);
NetRadioState net_radio_state(const NetRadio *radio);
const char *net_radio_state_name(NetRadioState state);
void net_radio_get_info(const NetRadio *radio, NetRadioInfo *out);

#endif /* NET_RADIO_H */
