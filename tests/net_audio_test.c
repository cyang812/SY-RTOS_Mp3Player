#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "net_audio.h"
#include "net_core.h"

_Static_assert(sizeof(NetAudio) <= 400U, "NetAudio must stay lean in SRAM1");

#define TEST_IP(a, b, c, d) \
    (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | ((uint32_t)(c) << 8) | (uint32_t)(d))

static const uint8_t k_our_mac[6] = { 0x02U, 0x11U, 0x22U, 0x33U, 0x44U, 0x55U };
static const uint8_t k_sender_mac[6] = { 0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU, 0x01U };
static const uint8_t k_other_mac[6] = { 0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU, 0x02U };

static const uint32_t k_our_ip = TEST_IP(192, 168, 1, 42);
static const uint32_t k_mask = TEST_IP(255, 255, 255, 0);
static const uint32_t k_gw_ip = TEST_IP(192, 168, 1, 1);
static const uint32_t k_sender_ip = TEST_IP(192, 168, 1, 100);
static const uint32_t k_other_ip = TEST_IP(192, 168, 1, 101);

#define MAX_TX_FRAMES 8U
#define MAX_CAP_SAMPLES (4096U * 2U)

typedef struct {
    size_t count;
    size_t lens[MAX_TX_FRAMES];
    uint8_t frames[MAX_TX_FRAMES][NET_FRAME_MAX];
} CaptureTx;

typedef struct {
    bool allow_start;
    uint8_t fill_pct;
    uint32_t start_calls;
    uint32_t start_rate;
    uint32_t start_ip;
    uint32_t pcm_calls;
    uint32_t pcm_frames;
    uint32_t silence_calls;
    uint32_t silence_frames;
    uint32_t meta_calls;
    uint32_t stop_calls;
    uint32_t event_seq;
    uint32_t last_silence_event;
    uint32_t first_pcm_after_silence_event;
    bool record_silence_order;
    char title[NET_AUDIO_TITLE_MAX];
    char artist[NET_AUDIO_ARTIST_MAX];
    char source[NET_AUDIO_SOURCE_MAX];
    int16_t pcm[MAX_CAP_SAMPLES];
} MockSink;

static uint16_t le16_at(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t le32_at(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void put_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
}

static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static bool capture_tx_fn(void *ctx, const uint8_t *frame, size_t len)
{
    CaptureTx *tx = (CaptureTx *)ctx;
    assert(tx->count < MAX_TX_FRAMES);
    assert(len <= NET_FRAME_MAX);
    tx->lens[tx->count] = len;
    memcpy(tx->frames[tx->count], frame, len);
    tx->count++;
    return true;
}

static bool sink_on_start(void *ctx, uint32_t sample_rate, uint32_t sender_ip)
{
    MockSink *s = (MockSink *)ctx;
    s->start_calls++;
    s->start_rate = sample_rate;
    s->start_ip = sender_ip;
    return s->allow_start;
}

static void sink_on_pcm(void *ctx, const int16_t *pcm, uint32_t frames)
{
    MockSink *s = (MockSink *)ctx;
    assert(pcm != NULL);
    assert(((uintptr_t)pcm % sizeof(int16_t)) == 0U);
    assert(frames > 0U);
    s->event_seq++;
    if (s->record_silence_order && s->last_silence_event != 0U &&
        s->first_pcm_after_silence_event == 0U) {
        s->first_pcm_after_silence_event = s->event_seq;
    }
    s->pcm_calls++;
    if (s->pcm_frames + frames <= (MAX_CAP_SAMPLES / 2U)) {
        memcpy(&s->pcm[(size_t)s->pcm_frames * 2U], pcm, (size_t)frames * 4U);
    }
    s->pcm_frames += frames;
}

static void sink_on_silence(void *ctx, uint32_t frames)
{
    MockSink *s = (MockSink *)ctx;
    s->event_seq++;
    s->last_silence_event = s->event_seq;
    s->silence_calls++;
    s->silence_frames += frames;
}

static void sink_on_meta(void *ctx, const char *title, const char *artist,
                         const char *source)
{
    MockSink *s = (MockSink *)ctx;
    s->meta_calls++;
    snprintf(s->title, sizeof(s->title), "%s", title != NULL ? title : "");
    snprintf(s->artist, sizeof(s->artist), "%s", artist != NULL ? artist : "");
    snprintf(s->source, sizeof(s->source), "%s", source != NULL ? source : "");
}

static void sink_on_stop(void *ctx)
{
    MockSink *s = (MockSink *)ctx;
    s->stop_calls++;
}

static uint8_t sink_get_fill_pct(void *ctx)
{
    MockSink *s = (MockSink *)ctx;
    return s->fill_pct;
}

static const NetAudioOps k_mock_ops = {
    sink_on_start,
    sink_on_pcm,
    sink_on_silence,
    sink_on_meta,
    sink_on_stop,
    sink_get_fill_pct
};

static size_t build_udp_frame(uint8_t *out, const uint8_t src_mac[6],
                              uint32_t src_ip, uint16_t src_port,
                              uint32_t dst_ip, uint16_t dst_port,
                              const uint8_t *payload, size_t payload_len)
{
    size_t udp_len = NET_UDP_HDR_LEN + payload_len;
    size_t ip_len = NET_IPV4_HDR_LEN + udp_len;
    uint8_t *ip = out + NET_ETH_HDR_LEN;
    uint8_t *udp = ip + NET_IPV4_HDR_LEN;
    uint16_t csum;

    memcpy(out + 0U, k_our_mac, 6U);
    memcpy(out + 6U, src_mac, 6U);
    net_put_be16(out + 12U, NET_ETH_TYPE_IPV4);

    ip[0] = 0x45U;
    ip[1] = 0U;
    net_put_be16(ip + 2U, (uint16_t)ip_len);
    net_put_be16(ip + 4U, 0x0001U);
    net_put_be16(ip + 6U, 0U);
    ip[8] = 64U;
    ip[9] = NET_IP_PROTO_UDP;
    net_put_be16(ip + 10U, 0U);
    net_put_be32(ip + 12U, src_ip);
    net_put_be32(ip + 16U, dst_ip);
    net_put_be16(ip + 10U, net_ipv4_checksum(ip, NET_IPV4_HDR_LEN));

    net_put_be16(udp + 0U, src_port);
    net_put_be16(udp + 2U, dst_port);
    net_put_be16(udp + 4U, (uint16_t)udp_len);
    net_put_be16(udp + 6U, 0U);
    if (payload_len > 0U) {
        memcpy(udp + NET_UDP_HDR_LEN, payload, payload_len);
    }
    csum = net_transport_checksum(src_ip, dst_ip, NET_IP_PROTO_UDP, udp, udp_len);
    if (csum == 0U) {
        csum = 0xFFFFU;
    }
    net_put_be16(udp + 6U, csum);
    return NET_ETH_HDR_LEN + ip_len;
}

static size_t build_arp_reply(uint8_t *out, const uint8_t sha[6], uint32_t spa)
{
    memset(out, 0, 60U);
    memcpy(out + 0U, k_our_mac, 6U);
    memcpy(out + 6U, sha, 6U);
    net_put_be16(out + 12U, NET_ETH_TYPE_ARP);
    net_put_be16(out + 14U, 1U);
    net_put_be16(out + 16U, NET_ETH_TYPE_IPV4);
    out[18U] = 6U;
    out[19U] = 4U;
    net_put_be16(out + 20U, 2U);
    memcpy(out + 22U, sha, 6U);
    net_put_be32(out + 28U, spa);
    memcpy(out + 32U, k_our_mac, 6U);
    net_put_be32(out + 38U, k_our_ip);
    return 60U;
}

static size_t build_syna_pkt(uint8_t *out, uint8_t version, uint8_t kind,
                             uint16_t flags, uint32_t seq, uint32_t rate,
                             const uint8_t *body, size_t body_len)
{
    out[0] = (uint8_t)'S';
    out[1] = (uint8_t)'Y';
    out[2] = (uint8_t)'N';
    out[3] = (uint8_t)'A';
    out[4] = version;
    out[5] = kind;
    put_le16(out + 6U, flags);
    put_le32(out + 8U, seq);
    put_le32(out + 12U, rate);
    if (body_len > 0U) {
        memcpy(out + NET_AUDIO_HDR_LEN, body, body_len);
    }
    return NET_AUDIO_HDR_LEN + body_len;
}

static void inject_syna(NetCore *core, const uint8_t mac[6], uint32_t src_ip,
                        uint16_t src_port, const uint8_t *syna, size_t syna_len,
                        uint32_t now_ms)
{
    uint8_t frame[NET_FRAME_MAX];
    size_t flen = build_udp_frame(frame, mac, src_ip, src_port, k_our_ip,
                                  NET_AUDIO_UDP_PORT, syna, syna_len);
    net_core_rx_frame(core, frame, flen, now_ms);
}

static size_t build_pcm_body(uint8_t *out, uint32_t frames, int16_t seed)
{
    uint32_t i;
    for (i = 0U; i < frames; ++i) {
        int16_t l = (int16_t)(seed + (int32_t)i);
        int16_t r = (int16_t)(-seed - (int32_t)i);
        put_le16(out + (size_t)i * 4U, (uint16_t)l);
        put_le16(out + (size_t)i * 4U + 2U, (uint16_t)r);
    }
    return (size_t)frames * 4U;
}

static void setup_env(NetCore *core, NetAudio *aud, CaptureTx *tx, MockSink *sink)
{
    uint8_t arp[60];
    size_t alen;

    memset(tx, 0, sizeof(*tx));
    memset(sink, 0, sizeof(*sink));
    sink->allow_start = true;

    net_core_init(core, k_our_mac, capture_tx_fn, tx);
    net_core_set_link(core, true);
    net_core_set_ipv4(core, k_our_ip, k_mask, k_gw_ip);

    alen = build_arp_reply(arp, k_sender_mac, k_sender_ip);
    net_core_rx_frame(core, arp, alen, 10U);
    alen = build_arp_reply(arp, k_other_mac, k_other_ip);
    net_core_rx_frame(core, arp, alen, 10U);

    net_audio_init(aud, core, &k_mock_ops, sink);
}

static void test_valid_pcm_and_rejects(void)
{
    static NetCore core;
    static NetAudio aud;
    static CaptureTx tx;
    static MockSink sink;
    uint8_t pkt[NET_ETH_MTU];
    uint8_t pcm_body[NET_AUDIO_MAX_PKT_FRAMES * 4U + 8U];
    size_t plen;
    uint32_t i;
    NetAudioStats stats;

    setup_env(&core, &aud, &tx, &sink);
    assert(!net_audio_is_active(&aud));
    assert(net_audio_sample_rate(&aud) == 0U);

    /* Reject short packet (< 16 B). */
    memset(pkt, 0, 15U);
    inject_syna(&core, k_sender_mac, k_sender_ip, 50001U, pkt, 15U, 100U);
    assert(!net_audio_is_active(&aud));

    /* Reject bad magic. */
    plen = build_pcm_body(pcm_body, 16U, 100);
    plen = build_syna_pkt(pkt, 1U, NET_AUDIO_PKT_PCM, 0U, 1U, 48000U, pcm_body, plen);
    pkt[3] = (uint8_t)'B';
    inject_syna(&core, k_sender_mac, k_sender_ip, 50001U, pkt, plen, 100U);
    assert(!net_audio_is_active(&aud));

    /* Reject bad version. */
    plen = build_pcm_body(pcm_body, 16U, 100);
    plen = build_syna_pkt(pkt, 2U, NET_AUDIO_PKT_PCM, 0U, 1U, 48000U, pcm_body, plen);
    inject_syna(&core, k_sender_mac, k_sender_ip, 50001U, pkt, plen, 100U);
    assert(!net_audio_is_active(&aud));

    /* Reject unsupported rate (96000 Hz). */
    plen = build_pcm_body(pcm_body, 16U, 100);
    plen = build_syna_pkt(pkt, 1U, NET_AUDIO_PKT_PCM, 0U, 1U, 96000U, pcm_body, plen);
    inject_syna(&core, k_sender_mac, k_sender_ip, 50001U, pkt, plen, 100U);
    assert(!net_audio_is_active(&aud));

    /* Reject unaligned payload (len % 4 != 0). */
    plen = build_pcm_body(pcm_body, 4U, 100);
    plen = build_syna_pkt(pkt, 1U, NET_AUDIO_PKT_PCM, 0U, 1U, 48000U, pcm_body, plen - 2U);
    inject_syna(&core, k_sender_mac, k_sender_ip, 50001U, pkt, plen, 100U);
    assert(!net_audio_is_active(&aud));

    /* Reject zero-frame PCM. */
    plen = build_syna_pkt(pkt, 1U, NET_AUDIO_PKT_PCM, 0U, 1U, 48000U, NULL, 0U);
    inject_syna(&core, k_sender_mac, k_sender_ip, 50001U, pkt, plen, 100U);
    assert(!net_audio_is_active(&aud));

    /* Reject > 352 frames (353 frames = 1412 B). */
    plen = build_pcm_body(pcm_body, NET_AUDIO_MAX_PKT_FRAMES + 1U, 100);
    plen = build_syna_pkt(pkt, 1U, NET_AUDIO_PKT_PCM, 0U, 1U, 48000U, pcm_body, plen);
    inject_syna(&core, k_sender_mac, k_sender_ip, 50001U, pkt, plen, 100U);
    assert(!net_audio_is_active(&aud));
    assert(sink.start_calls == 0U);
    assert(sink.pcm_calls == 0U);

    /* Valid 352-frame 48000 Hz PCM packet. */
    plen = build_pcm_body(pcm_body, NET_AUDIO_MAX_PKT_FRAMES, -1000);
    plen = build_syna_pkt(pkt, 1U, NET_AUDIO_PKT_PCM, 0U, 1U, 48000U, pcm_body, plen);
    inject_syna(&core, k_sender_mac, k_sender_ip, 50001U, pkt, plen, 120U);

    assert(net_audio_is_active(&aud));
    assert(net_audio_sample_rate(&aud) == 48000U);
    assert(sink.start_calls == 1U);
    assert(sink.start_rate == 48000U);
    assert(sink.start_ip == k_sender_ip);
    assert(sink.pcm_frames == NET_AUDIO_MAX_PKT_FRAMES);
    for (i = 0U; i < NET_AUDIO_MAX_PKT_FRAMES; ++i) {
        assert(sink.pcm[(size_t)i * 2U] == (int16_t)(-1000 + (int32_t)i));
        assert(sink.pcm[(size_t)i * 2U + 1U] == (int16_t)(1000 - (int32_t)i));
    }

    net_audio_get_stats(&aud, &stats);
    assert(stats.active);
    assert(stats.enabled);
    assert(!stats.suppressed);
    assert(stats.sample_rate == 48000U);
    assert(stats.sender_ip == k_sender_ip);
    assert(stats.sender_port == 50001U);
    assert(stats.packets_rx == 1U);
    assert(stats.packets_lost == 0U);
    assert(stats.frames_rx == 352U);

    /* Also accept 32000 Hz after stop. */
    net_audio_stop(&aud);
    assert(!net_audio_is_active(&aud));
    assert(sink.stop_calls == 1U);
    plen = build_pcm_body(pcm_body, 64U, 50);
    plen = build_syna_pkt(pkt, 1U, NET_AUDIO_PKT_PCM, 0U, 10U, 32000U, pcm_body, plen);
    inject_syna(&core, k_sender_mac, k_sender_ip, 50002U, pkt, plen, 200U);
    assert(net_audio_is_active(&aud));
    assert(net_audio_sample_rate(&aud) == 32000U);

    /* Reject when on_start returns false. */
    net_audio_stop(&aud);
    sink.allow_start = false;
    plen = build_pcm_body(pcm_body, 64U, 55);
    plen = build_syna_pkt(pkt, 1U, NET_AUDIO_PKT_PCM, 0U, 1U, 48000U, pcm_body, plen);
    inject_syna(&core, k_sender_mac, k_sender_ip, 50003U, pkt, plen, 210U);
    assert(!net_audio_is_active(&aud));
    assert(sink.stop_calls == 2U);
}

static void test_seq_gap_wrap_and_resync(void)
{
    static NetCore core;
    static NetAudio aud;
    static CaptureTx tx;
    static MockSink sink;
    uint8_t pkt[NET_ETH_MTU];
    uint8_t pcm_body[NET_AUDIO_MAX_PKT_FRAMES * 4U];
    size_t plen;
    NetAudioStats stats;

    setup_env(&core, &aud, &tx, &sink);

    /* seq 1 */
    plen = build_pcm_body(pcm_body, NET_AUDIO_MAX_PKT_FRAMES, 10);
    plen = build_syna_pkt(pkt, 1U, NET_AUDIO_PKT_PCM, 0U, 1U, 48000U, pcm_body, plen);
    inject_syna(&core, k_sender_mac, k_sender_ip, 50010U, pkt, plen, 100U);
    assert(sink.pcm_frames == 352U);

    /* seq 4: gap of 2 packets (seq 2, 3 lost) -> on_silence(704) BEFORE on_pcm(352). */
    sink.record_silence_order = true;
    sink.last_silence_event = 0U;
    sink.first_pcm_after_silence_event = 0U;
    plen = build_pcm_body(pcm_body, NET_AUDIO_MAX_PKT_FRAMES, 20);
    plen = build_syna_pkt(pkt, 1U, NET_AUDIO_PKT_PCM, 0U, 4U, 48000U, pcm_body, plen);
    inject_syna(&core, k_sender_mac, k_sender_ip, 50010U, pkt, plen, 120U);

    assert(sink.silence_calls == 1U);
    assert(sink.silence_frames == 2U * 352U);
    assert(sink.last_silence_event > 0U);
    assert(sink.first_pcm_after_silence_event > sink.last_silence_event);
    assert(sink.pcm_frames == 2U * 352U);

    net_audio_get_stats(&aud, &stats);
    assert(stats.packets_lost == 2U);
    assert(stats.packets_rx == 2U);

    /* Large jump seq 4 -> seq 20: resync without flooding silence. */
    sink.record_silence_order = false;
    plen = build_pcm_body(pcm_body, NET_AUDIO_MAX_PKT_FRAMES, 30);
    plen = build_syna_pkt(pkt, 1U, NET_AUDIO_PKT_PCM, 0U, 20U, 48000U, pcm_body, plen);
    inject_syna(&core, k_sender_mac, k_sender_ip, 50010U, pkt, plen, 140U);
    assert(sink.silence_calls == 1U);
    assert(sink.pcm_frames == 3U * 352U);

    /* Duplicate seq 20 and old seq 19 dropped cleanly. */
    inject_syna(&core, k_sender_mac, k_sender_ip, 50010U, pkt, plen, 150U);
    plen = build_syna_pkt(pkt, 1U, NET_AUDIO_PKT_PCM, 0U, 19U, 48000U, pcm_body,
                          NET_AUDIO_MAX_PKT_FRAMES * 4U);
    inject_syna(&core, k_sender_mac, k_sender_ip, 50010U, pkt, plen, 160U);
    assert(sink.pcm_frames == 3U * 352U);
    net_audio_get_stats(&aud, &stats);
    assert(stats.packets_rx == 3U);

    /* Test 32-bit wraparound across 0xFFFFFFFE -> 0xFFFFFFFF -> 0x00000000 -> 0x00000003. */
    net_audio_stop(&aud);
    sink.silence_calls = 0U;
    sink.silence_frames = 0U;
    sink.pcm_frames = 0U;

    plen = build_pcm_body(pcm_body, 100U, 1);
    plen = build_syna_pkt(pkt, 1U, NET_AUDIO_PKT_PCM, 0U, 0xFFFFFFFEU, 44100U,
                          pcm_body, plen);
    inject_syna(&core, k_sender_mac, k_sender_ip, 50011U, pkt, plen, 200U);

    plen = build_pcm_body(pcm_body, 100U, 2);
    plen = build_syna_pkt(pkt, 1U, NET_AUDIO_PKT_PCM, 0U, 0xFFFFFFFFU, 44100U,
                          pcm_body, plen);
    inject_syna(&core, k_sender_mac, k_sender_ip, 50011U, pkt, plen, 205U);

    plen = build_pcm_body(pcm_body, 100U, 3);
    plen = build_syna_pkt(pkt, 1U, NET_AUDIO_PKT_PCM, 0U, 0x00000000U, 44100U,
                          pcm_body, plen);
    inject_syna(&core, k_sender_mac, k_sender_ip, 50011U, pkt, plen, 210U);
    assert(sink.silence_calls == 0U);
    assert(sink.pcm_frames == 300U);

    /* Lost seq 1 and seq 2 across wrap -> seq 3 injects 2 * 100 silence frames. */
    plen = build_pcm_body(pcm_body, 100U, 4);
    plen = build_syna_pkt(pkt, 1U, NET_AUDIO_PKT_PCM, 0U, 0x00000003U, 44100U,
                          pcm_body, plen);
    inject_syna(&core, k_sender_mac, k_sender_ip, 50011U, pkt, plen, 220U);
    assert(sink.silence_calls == 1U);
    assert(sink.silence_frames == 200U);
    assert(sink.pcm_frames == 400U);

    /* Old pre-wrap seq 0xFFFFFFFF dropped cleanly. */
    plen = build_pcm_body(pcm_body, 100U, 5);
    plen = build_syna_pkt(pkt, 1U, NET_AUDIO_PKT_PCM, 0U, 0xFFFFFFFFU, 44100U,
                          pcm_body, plen);
    inject_syna(&core, k_sender_mac, k_sender_ip, 50011U, pkt, plen, 225U);
    assert(sink.pcm_frames == 400U);
}

static void assert_synr_reply(const CaptureTx *tx, size_t idx, uint8_t state,
                              uint8_t fill_pct, uint32_t active_rate,
                              uint32_t seq_echo, uint16_t expected_dst_port)
{
    const uint8_t *frame = tx->frames[idx];
    const uint8_t *udp = frame + NET_ETH_HDR_LEN + NET_IPV4_HDR_LEN;
    const uint8_t *synr = udp + NET_UDP_HDR_LEN;

    assert(tx->lens[idx] >= NET_ETH_HDR_LEN + NET_IPV4_HDR_LEN + NET_UDP_HDR_LEN + 16U);
    assert(net_be16(udp + 0U) == NET_AUDIO_UDP_PORT);
    assert(net_be16(udp + 2U) == expected_dst_port);
    assert(net_be16(udp + 4U) == NET_UDP_HDR_LEN + 16U);
    assert(synr[0] == (uint8_t)'S' && synr[1] == (uint8_t)'Y' &&
           synr[2] == (uint8_t)'N' && synr[3] == (uint8_t)'R');
    assert(synr[4] == 1U);
    assert(synr[5] == state);
    assert(synr[6] == fill_pct);
    assert(synr[7] == 0U);
    assert(le32_at(synr + 8U) == active_rate);
    assert(le32_at(synr + 12U) == seq_echo);
}

static void test_meta_and_ping_synr(void)
{
    static NetCore core;
    static NetAudio aud;
    static CaptureTx tx;
    static MockSink sink;
    uint8_t pkt[NET_ETH_MTU];
    uint8_t body[256];
    uint8_t pcm_body[64U * 4U];
    size_t plen;
    NetAudioStats stats;
    const char meta1[] = "Midnight City\0M83\0WASAPI Loopback";

    setup_env(&core, &aud, &tx, &sink);

    /* PING while idle -> state 0 (IDLE/READY), fill_pct 0, active_rate 0. */
    plen = build_syna_pkt(pkt, 1U, NET_AUDIO_PKT_PING, 0U, 0x12345678U, 0U, NULL, 0U);
    inject_syna(&core, k_sender_mac, k_sender_ip, 51000U, pkt, plen, 100U);
    assert(tx.count == 1U);
    assert_synr_reply(&tx, 0U, 0U, 0U, 0U, 0x12345678U, 51000U);

    /* META before PCM -> parsed cleanly and on_meta invoked. */
    plen = build_syna_pkt(pkt, 1U, NET_AUDIO_PKT_META, 0U, 0U, 0U,
                          (const uint8_t *)meta1, sizeof(meta1));
    inject_syna(&core, k_sender_mac, k_sender_ip, 51000U, pkt, plen, 110U);
    assert(sink.meta_calls == 1U);
    assert(strcmp(sink.title, "Midnight City") == 0);
    assert(strcmp(sink.artist, "M83") == 0);
    assert(strcmp(sink.source, "WASAPI Loopback") == 0);

    /* META with control chars, missing NUL, and over-long title (> 95 chars). */
    memset(body, 'A', 120U);
    body[3] = '\n';
    body[7] = '\r';
    body[10] = 0x07U;
    body[15] = 0x7FU;
    plen = build_syna_pkt(pkt, 1U, NET_AUDIO_PKT_META, 0U, 1U, 0U, body, 120U);
    inject_syna(&core, k_sender_mac, k_sender_ip, 51000U, pkt, plen, 120U);
    assert(sink.meta_calls == 2U);
    assert(strlen(sink.title) == NET_AUDIO_TITLE_MAX - 1U);
    assert(strchr(sink.title, '\n') == NULL);
    assert(strchr(sink.title, '\r') == NULL);
    assert(strchr(sink.title, 0x07) == NULL);
    assert(strchr(sink.title, 0x7F) == NULL);
    assert(sink.artist[0] == '\0');
    assert(sink.source[0] == '\0');

    net_audio_get_stats(&aud, &stats);
    assert(strlen(stats.title) == NET_AUDIO_TITLE_MAX - 1U);

    /* META with UTF-8 3-byte char at byte 93..95 stops cleanly at 93 (never splits UTF-8). */
    memset(body, 'B', 93U);
    body[93] = 0xE6U;
    body[94] = 0xB5U;
    body[95] = 0x8BU;
    body[96] = 0U;
    plen = build_syna_pkt(pkt, 1U, NET_AUDIO_PKT_META, 0U, 2U, 0U, body, 97U);
    inject_syna(&core, k_sender_mac, k_sender_ip, 51000U, pkt, plen, 125U);
    assert(strlen(sink.title) == 93U);

    /* Start active session from same sender (k_sender_ip:51000) -> pre-PCM META preserved. */
    sink.fill_pct = 67U;
    plen = build_pcm_body(pcm_body, 64U, 10);
    plen = build_syna_pkt(pkt, 1U, NET_AUDIO_PKT_PCM, 0U, 1U, 48000U, pcm_body, plen);
    inject_syna(&core, k_sender_mac, k_sender_ip, 51000U, pkt, plen, 130U);
    assert(strlen(sink.title) == 93U);
    net_audio_get_stats(&aud, &stats);
    assert(strlen(stats.title) == 93U);

    plen = build_syna_pkt(pkt, 1U, NET_AUDIO_PKT_PING, 0U, 0xCAFEBABEU, 0U, NULL, 0U);
    inject_syna(&core, k_sender_mac, k_sender_ip, 51001U, pkt, plen, 140U);
    assert(tx.count == 2U);
    assert_synr_reply(&tx, 1U, 1U, 67U, 48000U, 0xCAFEBABEU, 51001U);

    /* Stop, send pre-PCM META from Sender A, then start PCM from Sender B -> stale META cleared. */
    net_audio_stop(&aud);
    plen = build_syna_pkt(pkt, 1U, NET_AUDIO_PKT_META, 0U, 3U, 0U,
                          (const uint8_t *)meta1, sizeof(meta1));
    inject_syna(&core, k_sender_mac, k_sender_ip, 51000U, pkt, plen, 150U);
    assert(strcmp(sink.title, "Midnight City") == 0);
    assert(strcmp(sink.artist, "M83") == 0);
    assert(strcmp(sink.source, "WASAPI Loopback") == 0);

    {
        uint32_t meta_before = sink.meta_calls;
        plen = build_pcm_body(pcm_body, 64U, 20);
        plen = build_syna_pkt(pkt, 1U, NET_AUDIO_PKT_PCM, 0U, 1U, 48000U, pcm_body, plen);
        inject_syna(&core, k_other_mac, k_other_ip, 52000U, pkt, plen, 160U);
        assert(net_audio_is_active(&aud));
        assert(sink.meta_calls == meta_before + 1U);
        assert(sink.title[0] == '\0');
        assert(sink.artist[0] == '\0');
        assert(sink.source[0] == '\0');
        net_audio_get_stats(&aud, &stats);
        assert(stats.sender_ip == k_other_ip);
        assert(stats.title[0] == '\0');
        assert(stats.artist[0] == '\0');
        assert(stats.source[0] == '\0');
    }

    /* Stop, send pre-PCM META from Sender A, then STOP from Sender A -> pending META cleared. */
    net_audio_stop(&aud);
    plen = build_syna_pkt(pkt, 1U, NET_AUDIO_PKT_META, 0U, 4U, 0U,
                          (const uint8_t *)meta1, sizeof(meta1));
    inject_syna(&core, k_sender_mac, k_sender_ip, 51000U, pkt, plen, 170U);
    assert(strcmp(sink.title, "Midnight City") == 0);
    {
        uint32_t meta_before = sink.meta_calls;
        plen = build_syna_pkt(pkt, 1U, NET_AUDIO_PKT_STOP, 0U, 5U, 0U, NULL, 0U);
        inject_syna(&core, k_sender_mac, k_sender_ip, 51000U, pkt, plen, 180U);
        assert(sink.meta_calls == meta_before + 1U);
        assert(sink.title[0] == '\0');
        assert(sink.artist[0] == '\0');
        assert(sink.source[0] == '\0');
        net_audio_get_stats(&aud, &stats);
        assert(stats.title[0] == '\0');
    }
}

static void test_sender_lock_stop_timeout_and_rate_change(void)
{
    static NetCore core;
    static NetAudio aud;
    static CaptureTx tx;
    static MockSink sink;
    uint8_t pkt[NET_ETH_MTU];
    uint8_t pcm_body[64U * 4U];
    size_t plen;
    const char hijack_meta[] = "Bad\0Hacker\0Evil";

    setup_env(&core, &aud, &tx, &sink);

    /* Lock to sender_ip:52000 at 48000 Hz. */
    plen = build_pcm_body(pcm_body, 64U, 1);
    plen = build_syna_pkt(pkt, 1U, NET_AUDIO_PKT_PCM, 0U, 1U, 48000U, pcm_body, plen);
    inject_syna(&core, k_sender_mac, k_sender_ip, 52000U, pkt, plen, 1000U);
    assert(net_audio_is_active(&aud));
    assert(sink.pcm_frames == 64U);

    /* Different IP ignored. */
    inject_syna(&core, k_other_mac, k_other_ip, 52000U, pkt, plen, 1010U);
    assert(sink.pcm_frames == 64U);

    /* Same IP, different port ignored. */
    inject_syna(&core, k_sender_mac, k_sender_ip, 52001U, pkt, plen, 1020U);
    assert(sink.pcm_frames == 64U);

    /* META and STOP from non-locked sender ignored. */
    plen = build_syna_pkt(pkt, 1U, NET_AUDIO_PKT_META, 0U, 1U, 0U,
                          (const uint8_t *)hijack_meta, sizeof(hijack_meta));
    inject_syna(&core, k_other_mac, k_other_ip, 52000U, pkt, plen, 1030U);
    assert(sink.meta_calls == 0U);

    plen = build_syna_pkt(pkt, 1U, NET_AUDIO_PKT_STOP, 0U, 1U, 0U, NULL, 0U);
    inject_syna(&core, k_other_mac, k_other_ip, 52000U, pkt, plen, 1040U);
    assert(net_audio_is_active(&aud));
    assert(sink.stop_calls == 0U);

    /* Rate change from active sender (48000 -> 44100) restarts via on_start(44100). */
    plen = build_pcm_body(pcm_body, 64U, 2);
    plen = build_syna_pkt(pkt, 1U, NET_AUDIO_PKT_PCM, 0U, 2U, 44100U, pcm_body, plen);
    inject_syna(&core, k_sender_mac, k_sender_ip, 52000U, pkt, plen, 1050U);
    assert(net_audio_is_active(&aud));
    assert(net_audio_sample_rate(&aud) == 44100U);
    assert(sink.start_calls == 2U);
    assert(sink.start_rate == 44100U);
    assert(sink.stop_calls == 0U);
    assert(sink.pcm_frames == 128U);

    /* STOP from active sender calls on_stop() and unlocks. */
    plen = build_syna_pkt(pkt, 1U, NET_AUDIO_PKT_STOP, 0U, 3U, 0U, NULL, 0U);
    inject_syna(&core, k_sender_mac, k_sender_ip, 52000U, pkt, plen, 1060U);
    assert(!net_audio_is_active(&aud));
    assert(net_audio_sample_rate(&aud) == 0U);
    assert(sink.stop_calls == 1U);

    /* Now other_ip can lock and test 2500 ms idle timeout across uint32_t wrap. */
    plen = build_pcm_body(pcm_body, 64U, 3);
    plen = build_syna_pkt(pkt, 1U, NET_AUDIO_PKT_PCM, 0U, 0U, 48000U, pcm_body, plen);
    inject_syna(&core, k_other_mac, k_other_ip, 53000U, pkt, plen, 0xFFFFFF00U);
    assert(net_audio_is_active(&aud));

    /* 2499 ms later (0xFFFFFF00 + 2499 = 0x000008C3): still active. */
    net_audio_tick(&aud, 0xFFFFFF00U + NET_AUDIO_IDLE_TIMEOUT_MS - 1U);
    assert(net_audio_is_active(&aud));
    assert(sink.stop_calls == 1U);

    /* 2500 ms later (0xFFFFFF00 + 2500 = 0x000008C4): times out and stops. */
    net_audio_tick(&aud, 0xFFFFFF00U + NET_AUDIO_IDLE_TIMEOUT_MS);
    assert(!net_audio_is_active(&aud));
    assert(sink.stop_calls == 2U);
}

static void test_enable_and_suppress(void)
{
    static NetCore core;
    static NetAudio aud;
    static CaptureTx tx;
    static MockSink sink;
    uint8_t pkt[NET_ETH_MTU];
    uint8_t pcm_body[64U * 4U];
    size_t plen;

    setup_env(&core, &aud, &tx, &sink);

    /* Start active session. */
    plen = build_pcm_body(pcm_body, 64U, 10);
    plen = build_syna_pkt(pkt, 1U, NET_AUDIO_PKT_PCM, 0U, 1U, 48000U, pcm_body, plen);
    inject_syna(&core, k_sender_mac, k_sender_ip, 54000U, pkt, plen, 100U);
    assert(net_audio_is_active(&aud));

    /* Disable stops active session and rejects PCM; PING replies state=2 (REJECTED). */
    net_audio_set_enabled(&aud, false);
    assert(!net_audio_is_active(&aud));
    assert(sink.stop_calls == 1U);

    plen = build_pcm_body(pcm_body, 64U, 11);
    plen = build_syna_pkt(pkt, 1U, NET_AUDIO_PKT_PCM, 0U, 2U, 48000U, pcm_body, plen);
    inject_syna(&core, k_sender_mac, k_sender_ip, 54000U, pkt, plen, 110U);
    assert(!net_audio_is_active(&aud));
    assert(sink.pcm_frames == 64U);

    plen = build_syna_pkt(pkt, 1U, NET_AUDIO_PKT_PING, 0U, 77U, 0U, NULL, 0U);
    inject_syna(&core, k_sender_mac, k_sender_ip, 54000U, pkt, plen, 120U);
    assert(tx.count == 1U);
    assert_synr_reply(&tx, 0U, 2U, 0U, 0U, 77U, 54000U);

    /* Re-enable, start again, then suppress. */
    net_audio_set_enabled(&aud, true);
    plen = build_pcm_body(pcm_body, 64U, 12);
    plen = build_syna_pkt(pkt, 1U, NET_AUDIO_PKT_PCM, 0U, 1U, 48000U, pcm_body, plen);
    inject_syna(&core, k_sender_mac, k_sender_ip, 54000U, pkt, plen, 130U);
    assert(net_audio_is_active(&aud));

    net_audio_set_suppressed(&aud, true);
    assert(!net_audio_is_active(&aud));
    assert(sink.stop_calls == 2U);

    plen = build_pcm_body(pcm_body, 64U, 13);
    plen = build_syna_pkt(pkt, 1U, NET_AUDIO_PKT_PCM, 0U, 2U, 48000U, pcm_body, plen);
    inject_syna(&core, k_sender_mac, k_sender_ip, 54000U, pkt, plen, 140U);
    assert(!net_audio_is_active(&aud));
    assert(sink.pcm_frames == 128U);

    plen = build_syna_pkt(pkt, 1U, NET_AUDIO_PKT_PING, 0U, 88U, 0U, NULL, 0U);
    inject_syna(&core, k_sender_mac, k_sender_ip, 54000U, pkt, plen, 150U);
    assert(tx.count == 2U);
    assert_synr_reply(&tx, 1U, 2U, 0U, 0U, 88U, 54000U);

    /* Unsuppress -> PING replies state=0 (IDLE). */
    net_audio_set_suppressed(&aud, false);
    plen = build_syna_pkt(pkt, 1U, NET_AUDIO_PKT_PING, 0U, 89U, 0U, NULL, 0U);
    inject_syna(&core, k_sender_mac, k_sender_ip, 54000U, pkt, plen, 160U);
    assert(tx.count == 3U);
    assert_synr_reply(&tx, 2U, 0U, 0U, 0U, 89U, 54000U);
}

int main(void)
{
    test_valid_pcm_and_rejects();
    test_seq_gap_wrap_and_resync();
    test_meta_and_ping_synr();
    test_sender_lock_stop_timeout_and_rate_change();
    test_enable_and_suppress();
    printf("PASS: net_audio_test\n");
    return 0;
}
