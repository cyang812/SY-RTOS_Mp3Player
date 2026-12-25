#ifndef NET_AUDIO_H
#define NET_AUDIO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "net_core.h"

#define NET_AUDIO_UDP_PORT        4010U
#define NET_AUDIO_HDR_LEN         16U
#define NET_AUDIO_MAX_PKT_FRAMES  352U
#define NET_AUDIO_IDLE_TIMEOUT_MS 2500U

#define NET_AUDIO_TITLE_MAX       96U
#define NET_AUDIO_ARTIST_MAX      64U
#define NET_AUDIO_SOURCE_MAX      32U

#define NET_AUDIO_REPLY_IDLE      0U
#define NET_AUDIO_REPLY_ACTIVE    1U
#define NET_AUDIO_REPLY_REJECTED  2U

typedef enum {
    NET_AUDIO_PKT_PCM = 1,
    NET_AUDIO_PKT_META = 2,
    NET_AUDIO_PKT_STOP = 3,
    NET_AUDIO_PKT_PING = 4
} NetAudioPktKind;

typedef struct {
    bool (*on_start)(void *ctx, uint32_t sample_rate, uint32_t sender_ip);
    void (*on_pcm)(void *ctx, const int16_t *pcm, uint32_t frames);
    void (*on_silence)(void *ctx, uint32_t frames);
    void (*on_meta)(void *ctx, const char *title, const char *artist,
                    const char *source);
    void (*on_stop)(void *ctx);
    uint8_t (*get_fill_pct)(void *ctx);
} NetAudioOps;

typedef struct {
    bool active;
    bool enabled;
    bool suppressed;
    uint32_t sample_rate;
    uint32_t sender_ip;
    uint16_t sender_port;
    uint32_t packets_rx;
    uint32_t packets_lost;
    uint32_t frames_rx;
    char title[NET_AUDIO_TITLE_MAX];
    char artist[NET_AUDIO_ARTIST_MAX];
    char source[NET_AUDIO_SOURCE_MAX];
} NetAudioStats;

typedef struct {
    NetCore *core;
    NetAudioOps ops;
    void *ops_ctx;
    bool enabled;
    bool suppressed;
    bool active;
    bool has_seq;
    uint16_t sender_port;
    uint16_t last_pkt_frames;
    uint16_t meta_port;
    uint32_t sample_rate;
    uint32_t sender_ip;
    uint32_t meta_ip;
    uint32_t expected_seq;
    uint32_t last_rx_ms;
    uint32_t packets_rx;
    uint32_t packets_lost;
    uint32_t frames_rx;
    char title[NET_AUDIO_TITLE_MAX];
    char artist[NET_AUDIO_ARTIST_MAX];
    char source[NET_AUDIO_SOURCE_MAX];
} NetAudio;

void net_audio_init(NetAudio *aud, NetCore *core,
                    const NetAudioOps *ops, void *ops_ctx);
void net_audio_set_enabled(NetAudio *aud, bool enabled);
void net_audio_set_suppressed(NetAudio *aud, bool suppressed);
void net_audio_stop(NetAudio *aud);
void net_audio_tick(NetAudio *aud, uint32_t now_ms);
bool net_audio_is_active(const NetAudio *aud);
uint32_t net_audio_sample_rate(const NetAudio *aud);
void net_audio_get_stats(const NetAudio *aud, NetAudioStats *out);

#endif /* NET_AUDIO_H */
