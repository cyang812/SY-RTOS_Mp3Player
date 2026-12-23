#include "net_audio.h"

#include <string.h>

#define NET_AUDIO_PROTO_VERSION  1U
#define NET_AUDIO_GAP_MAX_PLC    4U
#define NET_AUDIO_UNPACK_FRAMES  128U

static uint32_t read_le32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void write_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static bool is_supported_rate(uint32_t rate)
{
    return rate == 32000U || rate == 44100U || rate == 48000U;
}

static bool is_utf8_cont(uint8_t b)
{
    return (b & 0xC0U) == 0x80U;
}

static size_t valid_utf8_len(const uint8_t *p, size_t avail)
{
    uint8_t b0;

    if (avail == 0U) {
        return 0U;
    }
    b0 = p[0];
    if (b0 < 0x20U || b0 == 0x7FU) {
        return 0U;
    }
    if (b0 < 0x80U) {
        return 1U;
    }
    if (b0 >= 0xC2U && b0 <= 0xDFU) {
        if (avail >= 2U && is_utf8_cont(p[1])) {
            return 2U;
        }
        return 0U;
    }
    if (b0 >= 0xE0U && b0 <= 0xEFU) {
        if (avail >= 3U && is_utf8_cont(p[1]) && is_utf8_cont(p[2])) {
            if ((b0 == 0xE0U && p[1] < 0xA0U) ||
                (b0 == 0xEDU && p[1] >= 0xA0U)) {
                return 0U;
            }
            return 3U;
        }
        return 0U;
    }
    if (b0 >= 0xF0U && b0 <= 0xF4U) {
        if (avail >= 4U && is_utf8_cont(p[1]) && is_utf8_cont(p[2]) &&
            is_utf8_cont(p[3])) {
            if ((b0 == 0xF0U && p[1] < 0x90U) ||
                (b0 == 0xF4U && p[1] >= 0x90U)) {
                return 0U;
            }
            return 4U;
        }
        return 0U;
    }
    return 0U;
}

static void extract_meta_field(const uint8_t *buf, size_t len, size_t *pos,
                               char *out, size_t cap)
{
    size_t i = *pos;
    size_t end = i;
    size_t w = 0U;

    while (end < len && buf[end] != 0U) {
        end++;
    }

    if (cap > 0U) {
        while (i < end) {
            size_t clen = valid_utf8_len(buf + i, end - i);
            if (clen == 0U) {
                i++;
                continue;
            }
            if (w + clen >= cap) {
                break;
            }
            memcpy(out + w, buf + i, clen);
            w += clen;
            i += clen;
        }
        out[w] = '\0';
    }

    *pos = (end < len) ? (end + 1U) : len;
}

static bool has_meta(const NetAudio *aud)
{
    return aud->title[0] != '\0' || aud->artist[0] != '\0' ||
           aud->source[0] != '\0';
}

static void clear_meta(NetAudio *aud, bool notify)
{
    bool had_meta = has_meta(aud);

    aud->meta_ip = 0U;
    aud->meta_port = 0U;
    aud->title[0] = '\0';
    aud->artist[0] = '\0';
    aud->source[0] = '\0';

    if (notify && had_meta && aud->ops.on_meta != NULL) {
        aud->ops.on_meta(aud->ops_ctx, "", "", "");
    }
}

static void stop_session(NetAudio *aud, bool notify)
{
    if (!aud->active) {
        clear_meta(aud, notify);
        return;
    }

    clear_meta(aud, false);
    aud->active = false;
    aud->has_seq = false;
    aud->sender_ip = 0U;
    aud->sender_port = 0U;
    aud->sample_rate = 0U;
    aud->expected_seq = 0U;
    aud->last_pkt_frames = 0U;
    aud->last_rx_ms = 0U;

    if (notify && aud->ops.on_stop != NULL) {
        aud->ops.on_stop(aud->ops_ctx);
    }
}

static void handle_ping(NetAudio *aud, uint32_t src_ip, uint16_t src_port,
                        uint32_t seq, uint32_t now_ms)
{
    uint8_t reply[NET_AUDIO_HDR_LEN];
    uint8_t state = NET_AUDIO_REPLY_IDLE;
    uint8_t fill_pct = 0U;
    uint32_t active_rate = 0U;

    if (aud->core == NULL || src_ip == 0U || src_port == 0U) {
        return;
    }

    if (!aud->enabled || aud->suppressed) {
        state = NET_AUDIO_REPLY_REJECTED;
    } else if (aud->active) {
        state = NET_AUDIO_REPLY_ACTIVE;
        active_rate = aud->sample_rate;
        if (aud->ops.get_fill_pct != NULL) {
            fill_pct = aud->ops.get_fill_pct(aud->ops_ctx);
            if (fill_pct > 100U) {
                fill_pct = 100U;
            }
        }
    }

    reply[0] = (uint8_t)'S';
    reply[1] = (uint8_t)'Y';
    reply[2] = (uint8_t)'N';
    reply[3] = (uint8_t)'R';
    reply[4] = NET_AUDIO_PROTO_VERSION;
    reply[5] = state;
    reply[6] = fill_pct;
    reply[7] = 0U;
    write_le32(reply + 8U, active_rate);
    write_le32(reply + 12U, seq);

    (void)net_core_send_udp(aud->core, src_ip, NET_AUDIO_UDP_PORT, src_port,
                            reply, sizeof(reply), now_ms);
}

static void handle_meta(NetAudio *aud, uint32_t src_ip, uint16_t src_port,
                        const uint8_t *payload, size_t payload_len)
{
    size_t pos = 0U;

    if (!aud->enabled || aud->suppressed || src_ip == 0U || src_port == 0U) {
        return;
    }
    if (aud->active &&
        (src_ip != aud->sender_ip || src_port != aud->sender_port)) {
        return;
    }

    aud->meta_ip = src_ip;
    aud->meta_port = src_port;
    extract_meta_field(payload, payload_len, &pos, aud->title,
                       sizeof(aud->title));
    extract_meta_field(payload, payload_len, &pos, aud->artist,
                       sizeof(aud->artist));
    extract_meta_field(payload, payload_len, &pos, aud->source,
                       sizeof(aud->source));

    if (aud->ops.on_meta != NULL) {
        aud->ops.on_meta(aud->ops_ctx, aud->title, aud->artist, aud->source);
    }
}

static void handle_pcm(NetAudio *aud, uint32_t src_ip, uint16_t src_port,
                       uint32_t seq, uint32_t sample_rate,
                       const uint8_t *payload, size_t payload_len,
                       uint32_t now_ms)
{
    uint32_t frames;

    if (!aud->enabled || aud->suppressed || src_ip == 0U || src_port == 0U) {
        return;
    }
    if (!is_supported_rate(sample_rate)) {
        return;
    }
    if (payload_len < 4U || (payload_len % 4U) != 0U) {
        return;
    }
    frames = (uint32_t)(payload_len / 4U);
    if (frames == 0U || frames > NET_AUDIO_MAX_PKT_FRAMES) {
        return;
    }

    if (aud->active &&
        (src_ip != aud->sender_ip || src_port != aud->sender_port)) {
        return;
    }

    if (!aud->active || aud->sample_rate != sample_rate) {
        bool was_active = aud->active;
        if (aud->ops.on_start != NULL &&
            !aud->ops.on_start(aud->ops_ctx, sample_rate, src_ip)) {
            if (was_active) {
                stop_session(aud, true);
            }
            return;
        }
        if (!was_active && aud->meta_ip != 0U &&
            (aud->meta_ip != src_ip || aud->meta_port != src_port)) {
            clear_meta(aud, true);
        }
        aud->active = true;
        aud->sender_ip = src_ip;
        aud->sender_port = src_port;
        aud->sample_rate = sample_rate;
        aud->has_seq = false;
    }

    if (!aud->has_seq) {
        aud->has_seq = true;
        aud->expected_seq = seq + 1U;
    } else {
        uint32_t delta = seq - aud->expected_seq;
        if (delta == 0U) {
            aud->expected_seq = seq + 1U;
        } else if (delta <= NET_AUDIO_GAP_MAX_PLC) {
            uint32_t per_pkt = aud->last_pkt_frames != 0U
                                   ? (uint32_t)aud->last_pkt_frames
                                   : frames;
            uint32_t silence_frames = delta * per_pkt;
            aud->packets_lost += delta;
            if (silence_frames > 0U && aud->ops.on_silence != NULL) {
                aud->ops.on_silence(aud->ops_ctx, silence_frames);
            }
            aud->expected_seq = seq + 1U;
        } else if (delta < 0x80000000U) {
            aud->packets_lost += delta;
            aud->expected_seq = seq + 1U;
        } else {
            /* Duplicate or old out-of-order packet. */
            return;
        }
    }

    aud->last_rx_ms = now_ms;
    aud->last_pkt_frames = (uint16_t)frames;
    aud->packets_rx++;
    aud->frames_rx += frames;

    if (aud->ops.on_pcm != NULL) {
        uint32_t done = 0U;
        const uint8_t *p = payload;

        while (done < frames) {
            int16_t chunk[NET_AUDIO_UNPACK_FRAMES * 2U];
            uint32_t n = frames - done;
            uint32_t i;

            if (n > NET_AUDIO_UNPACK_FRAMES) {
                n = NET_AUDIO_UNPACK_FRAMES;
            }
            for (i = 0U; i < n * 2U; i++) {
                uint16_t raw = (uint16_t)((uint16_t)p[0] |
                                          ((uint16_t)p[1] << 8));
                chunk[i] = (int16_t)raw;
                p += 2;
            }
            aud->ops.on_pcm(aud->ops_ctx, chunk, n);
            done += n;
        }
    }
}

static void on_udp_rx(void *ctx, uint32_t src_ip, uint16_t src_port,
                      uint32_t dst_ip, uint16_t dst_port,
                      const uint8_t *payload, size_t len, uint32_t now_ms)
{
    NetAudio *aud = (NetAudio *)ctx;
    uint8_t kind;
    uint32_t seq;
    uint32_t sample_rate;

    (void)dst_ip;
    (void)dst_port;

    if (aud == NULL || payload == NULL || len < NET_AUDIO_HDR_LEN) {
        return;
    }

    if (payload[0] != (uint8_t)'S' || payload[1] != (uint8_t)'Y' ||
        payload[2] != (uint8_t)'N' || payload[3] != (uint8_t)'A' ||
        payload[4] != NET_AUDIO_PROTO_VERSION) {
        return;
    }

    kind = payload[5];
    seq = read_le32(payload + 8U);
    sample_rate = read_le32(payload + 12U);

    switch (kind) {
    case NET_AUDIO_PKT_PCM:
        handle_pcm(aud, src_ip, src_port, seq, sample_rate,
                   payload + NET_AUDIO_HDR_LEN, len - NET_AUDIO_HDR_LEN,
                   now_ms);
        break;
    case NET_AUDIO_PKT_META:
        handle_meta(aud, src_ip, src_port,
                    payload + NET_AUDIO_HDR_LEN, len - NET_AUDIO_HDR_LEN);
        break;
    case NET_AUDIO_PKT_STOP:
        if (aud->active && src_ip == aud->sender_ip &&
            src_port == aud->sender_port) {
            stop_session(aud, true);
        } else if (!aud->active && aud->meta_ip != 0U &&
                   src_ip == aud->meta_ip && src_port == aud->meta_port) {
            clear_meta(aud, true);
        }
        break;
    case NET_AUDIO_PKT_PING:
        handle_ping(aud, src_ip, src_port, seq, now_ms);
        break;
    default:
        break;
    }
}

void net_audio_init(NetAudio *aud, NetCore *core,
                    const NetAudioOps *ops, void *ops_ctx)
{
    if (aud == NULL) {
        return;
    }

    memset(aud, 0, sizeof(*aud));
    aud->core = core;
    if (ops != NULL) {
        aud->ops = *ops;
    }
    aud->ops_ctx = ops_ctx;
    aud->enabled = true;

    if (core != NULL) {
        (void)net_core_register_udp(core, NET_AUDIO_UDP_PORT, on_udp_rx, aud);
    }
}

void net_audio_set_enabled(NetAudio *aud, bool enabled)
{
    if (aud == NULL) {
        return;
    }
    aud->enabled = enabled;
    if (!enabled) {
        stop_session(aud, true);
    }
}

void net_audio_set_suppressed(NetAudio *aud, bool suppressed)
{
    if (aud == NULL) {
        return;
    }
    aud->suppressed = suppressed;
    if (suppressed) {
        stop_session(aud, true);
    }
}

void net_audio_stop(NetAudio *aud)
{
    if (aud == NULL) {
        return;
    }
    stop_session(aud, true);
}

void net_audio_tick(NetAudio *aud, uint32_t now_ms)
{
    if (aud == NULL || !aud->active) {
        return;
    }
    if ((uint32_t)(now_ms - aud->last_rx_ms) >= NET_AUDIO_IDLE_TIMEOUT_MS) {
        stop_session(aud, true);
    }
}

bool net_audio_is_active(const NetAudio *aud)
{
    return (aud != NULL) && aud->active;
}

uint32_t net_audio_sample_rate(const NetAudio *aud)
{
    return (aud != NULL && aud->active) ? aud->sample_rate : 0U;
}

void net_audio_get_stats(const NetAudio *aud, NetAudioStats *out)
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (aud == NULL) {
        return;
    }

    out->active = aud->active;
    out->enabled = aud->enabled;
    out->suppressed = aud->suppressed;
    out->sample_rate = aud->active ? aud->sample_rate : 0U;
    out->sender_ip = aud->sender_ip;
    out->sender_port = aud->sender_port;
    out->packets_rx = aud->packets_rx;
    out->packets_lost = aud->packets_lost;
    out->frames_rx = aud->frames_rx;
    memcpy(out->title, aud->title, sizeof(out->title));
    memcpy(out->artist, aud->artist, sizeof(out->artist));
    memcpy(out->source, aud->source, sizeof(out->source));
}
