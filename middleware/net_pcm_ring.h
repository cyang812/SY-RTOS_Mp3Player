#ifndef NET_PCM_RING_H
#define NET_PCM_RING_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    int16_t *storage;
    uint32_t capacity_frames;
    uint32_t target_frames;
    uint32_t head;
    uint32_t tail;
    uint32_t used_frames;
    uint32_t overruns;
    uint32_t underruns;
    int32_t drift_samples;
    int16_t last_l;
    int16_t last_r;
    bool ready;
    bool drift_enabled;
    bool plc_fade_in;
    uint8_t reset_epoch;
} NetPcmRing;

typedef struct {
    uint32_t overruns;
    uint32_t underruns;
    int32_t drift_samples;
    uint32_t used_frames;
    uint32_t target_frames;
    bool ready;
} NetPcmRingStats;

void net_pcm_ring_init(NetPcmRing *ring, int16_t *storage, uint32_t capacity_frames,
                       uint32_t target_frames, bool drift_enabled);
void net_pcm_ring_reset(NetPcmRing *ring);
uint32_t net_pcm_ring_write(NetPcmRing *ring, const int16_t *pcm, uint32_t frames);
uint32_t net_pcm_ring_write_silence(NetPcmRing *ring, uint32_t frames);
uint32_t net_pcm_ring_used_frames(const NetPcmRing *ring);
uint32_t net_pcm_ring_free_frames(const NetPcmRing *ring);
uint8_t net_pcm_ring_fill_pct(const NetPcmRing *ring);
bool net_pcm_ring_is_ready(const NetPcmRing *ring);
bool net_pcm_ring_read_block(NetPcmRing *ring, int16_t *dst, uint32_t frames,
                             bool *underrun_out, int8_t *drift_out);
void net_pcm_ring_get_stats(const NetPcmRing *ring, NetPcmRingStats *out);

#endif
