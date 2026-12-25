#include "net_pcm_ring.h"

#include <stddef.h>
#include <string.h>

#include "player_config.h"

#define NET_PCM_CHANNELS        PLAYER_PCM_CHANNELS
#define NET_PCM_PLC_FADE_FRAMES 32U

#ifdef __ICCARM__
#include <intrinsics.h>
typedef __istate_t NetPcmCritState;
static NetPcmCritState net_pcm_crit_enter(void)
{
    NetPcmCritState state = __get_interrupt_state();
    __disable_interrupt();
    return state;
}
static void net_pcm_crit_exit(NetPcmCritState state)
{
    __set_interrupt_state(state);
}
#else
typedef uint32_t NetPcmCritState;
static NetPcmCritState net_pcm_crit_enter(void)
{
    return 0U;
}
static void net_pcm_crit_exit(NetPcmCritState state)
{
    (void)state;
}
#endif

static void copy_into_ring(int16_t *storage, uint32_t cap, uint32_t write_pos,
                           const int16_t *pcm, uint32_t frames)
{
    uint32_t first = cap - write_pos;
    uint32_t second;

    if (first > frames) {
        first = frames;
    }
    second = frames - first;

    if (pcm != NULL) {
        memcpy(&storage[(size_t)write_pos * NET_PCM_CHANNELS], pcm,
               (size_t)first * NET_PCM_CHANNELS * sizeof(int16_t));
        if (second > 0U) {
            memcpy(storage, pcm + (size_t)first * NET_PCM_CHANNELS,
                   (size_t)second * NET_PCM_CHANNELS * sizeof(int16_t));
        }
    } else {
        memset(&storage[(size_t)write_pos * NET_PCM_CHANNELS], 0,
               (size_t)first * NET_PCM_CHANNELS * sizeof(int16_t));
        if (second > 0U) {
            memset(storage, 0,
                   (size_t)second * NET_PCM_CHANNELS * sizeof(int16_t));
        }
    }
}

static void copy_from_ring(const int16_t *storage, uint32_t cap, uint32_t read_pos,
                           int16_t *dst, uint32_t frames)
{
    uint32_t first;
    uint32_t second;

    if (frames == 0U) {
        return;
    }
    first = cap - read_pos;
    if (first > frames) {
        first = frames;
    }
    second = frames - first;

    memcpy(dst, &storage[(size_t)read_pos * NET_PCM_CHANNELS],
           (size_t)first * NET_PCM_CHANNELS * sizeof(int16_t));
    if (second > 0U) {
        memcpy(dst + (size_t)first * NET_PCM_CHANNELS, storage,
               (size_t)second * NET_PCM_CHANNELS * sizeof(int16_t));
    }
}

static int16_t avg_sample(int16_t a, int16_t b)
{
    return (int16_t)(((int32_t)a + (int32_t)b) / 2);
}

static uint32_t write_internal(NetPcmRing *ring, const int16_t *pcm, uint32_t frames)
{
    NetPcmCritState crit;
    uint32_t cap;
    uint32_t write_pos;
    uint8_t epoch;

    if (ring == NULL || ring->storage == NULL || ring->capacity_frames == 0U || frames == 0U) {
        return 0U;
    }

    crit = net_pcm_crit_enter();
    cap = ring->capacity_frames;
    epoch = ring->reset_epoch;

    if (frames >= cap) {
        bool overflow = (frames > cap) || (ring->used_frames > 0U);
        if (pcm != NULL && frames > cap) {
            pcm += (size_t)(frames - cap) * NET_PCM_CHANNELS;
        }
        frames = cap;
        if (overflow) {
            ring->overruns++;
        }
        ring->tail = ring->head;
        ring->used_frames = 0U;
    } else {
        uint32_t free_frames = cap - ring->used_frames;
        if (frames > free_frames) {
            uint32_t drop = frames - free_frames;
            ring->tail = (ring->tail + drop) % cap;
            ring->used_frames -= drop;
            ring->overruns++;
        }
    }
    write_pos = ring->head;
    net_pcm_crit_exit(crit);

    copy_into_ring(ring->storage, cap, write_pos, pcm, frames);

    crit = net_pcm_crit_enter();
    if (ring->reset_epoch != epoch) {
        net_pcm_crit_exit(crit);
        return 0U;
    }
    ring->head = (write_pos + frames) % cap;
    ring->used_frames += frames;
    if (!ring->ready && ring->used_frames >= ring->target_frames) {
        ring->ready = true;
    }
    net_pcm_crit_exit(crit);

    return frames;
}

void net_pcm_ring_init(NetPcmRing *ring, int16_t *storage, uint32_t capacity_frames,
                       uint32_t target_frames, bool drift_enabled)
{
    NetPcmCritState crit;
    uint32_t cap;

    if (ring == NULL) {
        return;
    }

    crit = net_pcm_crit_enter();
    cap = (storage != NULL) ? capacity_frames : 0U;
    if (target_frames > cap) {
        target_frames = cap;
    }
    memset(ring, 0, sizeof(*ring));
    ring->storage = storage;
    ring->capacity_frames = cap;
    ring->target_frames = target_frames;
    ring->drift_enabled = drift_enabled;
    net_pcm_crit_exit(crit);
}

void net_pcm_ring_reset(NetPcmRing *ring)
{
    NetPcmCritState crit;

    if (ring == NULL) {
        return;
    }

    crit = net_pcm_crit_enter();
    ring->head = 0U;
    ring->tail = 0U;
    ring->used_frames = 0U;
    ring->overruns = 0U;
    ring->underruns = 0U;
    ring->drift_samples = 0;
    ring->last_l = 0;
    ring->last_r = 0;
    ring->ready = false;
    ring->plc_fade_in = false;
    ring->reset_epoch++;
    net_pcm_crit_exit(crit);
}

uint32_t net_pcm_ring_write(NetPcmRing *ring, const int16_t *pcm, uint32_t frames)
{
    if (pcm == NULL) {
        return 0U;
    }
    return write_internal(ring, pcm, frames);
}

uint32_t net_pcm_ring_write_silence(NetPcmRing *ring, uint32_t frames)
{
    return write_internal(ring, NULL, frames);
}

uint32_t net_pcm_ring_used_frames(const NetPcmRing *ring)
{
    NetPcmCritState crit;
    uint32_t used;

    if (ring == NULL) {
        return 0U;
    }
    crit = net_pcm_crit_enter();
    used = ring->used_frames;
    net_pcm_crit_exit(crit);
    return used;
}

uint32_t net_pcm_ring_free_frames(const NetPcmRing *ring)
{
    NetPcmCritState crit;
    uint32_t free_frames;

    if (ring == NULL) {
        return 0U;
    }
    crit = net_pcm_crit_enter();
    free_frames = ring->capacity_frames - ring->used_frames;
    net_pcm_crit_exit(crit);
    return free_frames;
}

uint8_t net_pcm_ring_fill_pct(const NetPcmRing *ring)
{
    NetPcmCritState crit;
    uint32_t used;
    uint32_t cap;

    if (ring == NULL) {
        return 0U;
    }
    crit = net_pcm_crit_enter();
    used = ring->used_frames;
    cap = ring->capacity_frames;
    net_pcm_crit_exit(crit);

    if (cap == 0U) {
        return 0U;
    }
    if (used >= cap) {
        return 100U;
    }
    return (uint8_t)(((uint64_t)used * 100U) / cap);
}

bool net_pcm_ring_is_ready(const NetPcmRing *ring)
{
    NetPcmCritState crit;
    bool ready;

    if (ring == NULL) {
        return false;
    }
    crit = net_pcm_crit_enter();
    ready = ring->ready;
    net_pcm_crit_exit(crit);
    return ready;
}

bool net_pcm_ring_read_block(NetPcmRing *ring, int16_t *dst, uint32_t frames,
                             bool *underrun_out, int8_t *drift_out)
{
    NetPcmCritState crit;
    uint32_t cap;
    uint32_t tail;
    uint32_t used;
    uint32_t target;
    uint32_t consume;
    int16_t last_l;
    int16_t last_r;
    int16_t next_last_l;
    int16_t next_last_r;
    uint8_t epoch;
    bool ready;
    bool drift_en;
    bool plc_fade_in;
    bool next_plc_fade_in;
    bool underrun;
    int8_t drift;

    if (underrun_out != NULL) {
        *underrun_out = false;
    }
    if (drift_out != NULL) {
        *drift_out = 0;
    }
    if (ring == NULL || ring->storage == NULL || ring->capacity_frames == 0U ||
        dst == NULL || frames == 0U) {
        return false;
    }

    crit = net_pcm_crit_enter();
    cap = ring->capacity_frames;
    tail = ring->tail;
    used = ring->used_frames;
    target = ring->target_frames;
    ready = ring->ready;
    drift_en = ring->drift_enabled;
    last_l = ring->last_l;
    last_r = ring->last_r;
    plc_fade_in = ring->plc_fade_in;
    epoch = ring->reset_epoch;
    net_pcm_crit_exit(crit);

    if (!ready) {
        memset(dst, 0, (size_t)frames * NET_PCM_CHANNELS * sizeof(int16_t));
        return false;
    }

    drift = 0;
    if (used < frames) {
        underrun = true;
        consume = used;
    } else {
        underrun = false;
        consume = frames;
        if (drift_en && target > 0U) {
            uint32_t high_water = (uint32_t)(((uint64_t)target * 7U) / 4U);
            uint32_t low_water = target / 2U;

            if (used > high_water && used >= frames + 1U) {
                consume = frames + 1U;
                drift = -1;
            } else if (used < low_water && frames >= 2U) {
                consume = frames - 1U;
                drift = 1;
            }
        }
    }

    if (drift == 0) {
        copy_from_ring(ring->storage, cap, tail, dst, consume);
    } else if (drift < 0) {
        uint32_t idx_a = (tail + frames - 1U) % cap;
        uint32_t idx_b = (tail + frames) % cap;
        copy_from_ring(ring->storage, cap, tail, dst, frames - 1U);
        dst[(size_t)(frames - 1U) * NET_PCM_CHANNELS] = avg_sample(
            ring->storage[(size_t)idx_a * NET_PCM_CHANNELS],
            ring->storage[(size_t)idx_b * NET_PCM_CHANNELS]);
        dst[(size_t)(frames - 1U) * NET_PCM_CHANNELS + 1U] = avg_sample(
            ring->storage[(size_t)idx_a * NET_PCM_CHANNELS + 1U],
            ring->storage[(size_t)idx_b * NET_PCM_CHANNELS + 1U]);
    } else if (frames == 2U) {
        int16_t l0 = ring->storage[(size_t)tail * NET_PCM_CHANNELS];
        int16_t r0 = ring->storage[(size_t)tail * NET_PCM_CHANNELS + 1U];
        dst[0] = avg_sample(last_l, l0);
        dst[1] = avg_sample(last_r, r0);
        dst[2] = l0;
        dst[3] = r0;
    } else {
        uint32_t idx_last = (tail + frames - 2U) % cap;
        int16_t lb = ring->storage[(size_t)idx_last * NET_PCM_CHANNELS];
        int16_t rb = ring->storage[(size_t)idx_last * NET_PCM_CHANNELS + 1U];
        copy_from_ring(ring->storage, cap, tail, dst, frames - 2U);
        dst[(size_t)(frames - 2U) * NET_PCM_CHANNELS] = avg_sample(
            dst[(size_t)(frames - 3U) * NET_PCM_CHANNELS], lb);
        dst[(size_t)(frames - 2U) * NET_PCM_CHANNELS + 1U] = avg_sample(
            dst[(size_t)(frames - 3U) * NET_PCM_CHANNELS + 1U], rb);
        dst[(size_t)(frames - 1U) * NET_PCM_CHANNELS] = lb;
        dst[(size_t)(frames - 1U) * NET_PCM_CHANNELS + 1U] = rb;
    }

    if (plc_fade_in && consume > 0U) {
        uint32_t fade_len = (frames < NET_PCM_PLC_FADE_FRAMES)
                          ? frames : NET_PCM_PLC_FADE_FRAMES;
        uint32_t apply = (consume < fade_len) ? consume : fade_len;
        uint32_t i;
        for (i = 0U; i < apply; ++i) {
            int32_t gain = (int32_t)(i + 1U);
            dst[(size_t)i * NET_PCM_CHANNELS] = (int16_t)(
                ((int32_t)dst[(size_t)i * NET_PCM_CHANNELS] * gain) / (int32_t)fade_len);
            dst[(size_t)i * NET_PCM_CHANNELS + 1U] = (int16_t)(
                ((int32_t)dst[(size_t)i * NET_PCM_CHANNELS + 1U] * gain) / (int32_t)fade_len);
        }
    }

    if (!underrun) {
        next_last_l = dst[(size_t)(frames - 1U) * NET_PCM_CHANNELS];
        next_last_r = dst[(size_t)(frames - 1U) * NET_PCM_CHANNELS + 1U];
        next_plc_fade_in = false;
    } else {
        int32_t tail_l = (consume > 0U)
                       ? (int32_t)dst[(size_t)(consume - 1U) * NET_PCM_CHANNELS]
                       : (int32_t)last_l;
        int32_t tail_r = (consume > 0U)
                       ? (int32_t)dst[(size_t)(consume - 1U) * NET_PCM_CHANNELS + 1U]
                       : (int32_t)last_r;
        uint32_t rem = frames - consume;
        uint32_t ramp = (rem < NET_PCM_PLC_FADE_FRAMES) ? rem : NET_PCM_PLC_FADE_FRAMES;
        uint32_t i;

        for (i = 0U; i < ramp; ++i) {
            int32_t scale = (int32_t)(ramp - 1U - i);
            dst[(size_t)(consume + i) * NET_PCM_CHANNELS] =
                (int16_t)((tail_l * scale) / (int32_t)ramp);
            dst[(size_t)(consume + i) * NET_PCM_CHANNELS + 1U] =
                (int16_t)((tail_r * scale) / (int32_t)ramp);
        }
        if (rem > ramp) {
            memset(&dst[(size_t)(consume + ramp) * NET_PCM_CHANNELS], 0,
                   (size_t)(rem - ramp) * NET_PCM_CHANNELS * sizeof(int16_t));
        }
        next_last_l = 0;
        next_last_r = 0;
        next_plc_fade_in = true;
    }

    crit = net_pcm_crit_enter();
    if (ring->reset_epoch != epoch) {
        net_pcm_crit_exit(crit);
        memset(dst, 0, (size_t)frames * NET_PCM_CHANNELS * sizeof(int16_t));
        return false;
    }
    ring->tail = (tail + consume) % cap;
    ring->used_frames -= consume;
    if (underrun) {
        ring->underruns++;
    }
    ring->drift_samples += (int32_t)drift;
    ring->last_l = next_last_l;
    ring->last_r = next_last_r;
    ring->plc_fade_in = next_plc_fade_in;
    net_pcm_crit_exit(crit);

    if (underrun_out != NULL) {
        *underrun_out = underrun;
    }
    if (drift_out != NULL) {
        *drift_out = drift;
    }
    return true;
}

void net_pcm_ring_get_stats(const NetPcmRing *ring, NetPcmRingStats *out)
{
    NetPcmCritState crit;

    if (out == NULL) {
        return;
    }
    if (ring == NULL) {
        memset(out, 0, sizeof(*out));
        return;
    }
    crit = net_pcm_crit_enter();
    out->overruns = ring->overruns;
    out->underruns = ring->underruns;
    out->drift_samples = ring->drift_samples;
    out->used_frames = ring->used_frames;
    out->target_frames = ring->target_frames;
    out->ready = ring->ready;
    net_pcm_crit_exit(crit);
}
