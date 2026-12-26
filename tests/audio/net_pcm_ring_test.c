#include <assert.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "decoder_sdram.h"
#include "net_pcm_ring.h"

_Static_assert(sizeof(decoder_sdram.net_pcm) <= sizeof(decoder_sdram),
               "net_pcm must fit inside existing DecoderSdramScratch union");
_Static_assert(sizeof(decoder_sdram) == 98816U,
               "DecoderSdramScratch size must remain 98816 B");
_Static_assert(sizeof(NetPcmRing) <= 64U,
               "NetPcmRing control struct must stay compact");

static int16_t stereo_l(uint32_t seq)
{
    return (int16_t)((int32_t)(seq % 30000U) - 15000);
}

static int16_t stereo_r(uint32_t seq)
{
    return (int16_t)(15000 - (int32_t)((seq * 3U) % 30000U));
}

static void fill_seq_pcm(int16_t *buf, uint32_t start_seq, uint32_t frames)
{
    uint32_t i;
    for (i = 0U; i < frames; ++i) {
        buf[(size_t)i * 2U] = stereo_l(start_seq + i);
        buf[(size_t)i * 2U + 1U] = stereo_r(start_seq + i);
    }
}

static void test_prefill_and_wraparound(void)
{
    static int16_t tx[PLAYER_PCM_FRAMES * 2U];
    static int16_t rx[PLAYER_PCM_FRAMES * 2U];
    NetPcmRing ring = {0};
    NetPcmRingStats stats;
    uint32_t wseq = 0U;
    uint32_t rseq = 0U;
    uint32_t round;
    bool underrun = true;
    int8_t drift = 99;

    net_pcm_ring_init(&ring, decoder_sdram.net_pcm.pcm_ring,
                      NET_PCM_RING_FRAMES, 3840U, true);
    assert(!net_pcm_ring_is_ready(&ring));
    assert(net_pcm_ring_used_frames(&ring) == 0U);
    assert(net_pcm_ring_free_frames(&ring) == NET_PCM_RING_FRAMES);
    assert(net_pcm_ring_fill_pct(&ring) == 0U);

    /* Reading before prefill completes returns false and zeroes dst. */
    memset(rx, 0x5A, sizeof(rx));
    assert(!net_pcm_ring_read_block(&ring, rx, PLAYER_PCM_FRAMES, &underrun, &drift));
    assert(!underrun);
    assert(drift == 0);
    assert(rx[0] == 0 && rx[PLAYER_PCM_FRAMES * 2U - 1U] == 0);

    /* Write 3839 frames: still below 3840 target. */
    fill_seq_pcm(tx, wseq, 1000U);
    assert(net_pcm_ring_write(&ring, tx, 1000U) == 1000U);
    wseq += 1000U;
    assert(!net_pcm_ring_is_ready(&ring));

    fill_seq_pcm(tx, wseq, 1000U);
    assert(net_pcm_ring_write(&ring, tx, 1000U) == 1000U);
    wseq += 1000U;
    fill_seq_pcm(tx, wseq, 1000U);
    assert(net_pcm_ring_write(&ring, tx, 1000U) == 1000U);
    wseq += 1000U;
    fill_seq_pcm(tx, wseq, 839U);
    assert(net_pcm_ring_write(&ring, tx, 839U) == 839U);
    wseq += 839U;
    assert(net_pcm_ring_used_frames(&ring) == 3839U);
    assert(!net_pcm_ring_is_ready(&ring));

    /* 3840th frame latches ready=true. */
    fill_seq_pcm(tx, wseq, 1U);
    assert(net_pcm_ring_write(&ring, tx, 1U) == 1U);
    wseq += 1U;
    assert(net_pcm_ring_used_frames(&ring) == 3840U);
    assert(net_pcm_ring_is_ready(&ring));

    /* Keep used inside deadband [1920, 6720] across multiple full 16384-frame wraps. */
    for (round = 0U; round < 25U; ++round) {
        uint32_t i;
        assert(net_pcm_ring_read_block(&ring, rx, PLAYER_PCM_FRAMES, &underrun, &drift));
        assert(!underrun);
        assert(drift == 0);
        for (i = 0U; i < PLAYER_PCM_FRAMES; ++i) {
            assert(rx[(size_t)i * 2U] == stereo_l(rseq + i));
            assert(rx[(size_t)i * 2U + 1U] == stereo_r(rseq + i));
        }
        rseq += PLAYER_PCM_FRAMES;

        fill_seq_pcm(tx, wseq, PLAYER_PCM_FRAMES);
        assert(net_pcm_ring_write(&ring, tx, PLAYER_PCM_FRAMES) == PLAYER_PCM_FRAMES);
        wseq += PLAYER_PCM_FRAMES;
    }

    net_pcm_ring_get_stats(&ring, &stats);
    assert(stats.ready);
    assert(stats.overruns == 0U);
    assert(stats.underruns == 0U);
    assert(stats.drift_samples == 0);
    assert(stats.used_frames == 3840U);
    assert(stats.target_frames == 3840U);
}

static void test_overrun_drops_oldest(void)
{
    static int16_t storage[256U * 2U];
    static int16_t tx[200U * 2U];
    static int16_t rx[256U * 2U];
    NetPcmRing ring = {0};
    uint32_t i;
    bool underrun = false;
    int8_t drift = 0;

    net_pcm_ring_init(&ring, storage, 256U, 64U, false);

    fill_seq_pcm(tx, 0U, 200U);
    assert(net_pcm_ring_write(&ring, tx, 200U) == 200U);
    assert(net_pcm_ring_used_frames(&ring) == 200U);
    assert(net_pcm_ring_is_ready(&ring));

    /* Consume 100 frames so head=200, tail=100, used=100 (forces wrap on next writes). */
    assert(net_pcm_ring_read_block(&ring, rx, 100U, &underrun, &drift));
    assert(!underrun && drift == 0);

    /* Write 150 frames -> used=250, free=6, no overrun yet. */
    fill_seq_pcm(tx, 200U, 150U);
    assert(net_pcm_ring_write(&ring, tx, 150U) == 150U);
    assert(net_pcm_ring_used_frames(&ring) == 250U);

    /* Write 106 frames -> overflows by 100 frames, keeping newest 256 frames [200..455]. */
    fill_seq_pcm(tx, 350U, 106U);
    assert(net_pcm_ring_write(&ring, tx, 106U) == 106U);
    assert(net_pcm_ring_used_frames(&ring) == 256U);
    assert(net_pcm_ring_free_frames(&ring) == 0U);
    assert(net_pcm_ring_fill_pct(&ring) == 100U);

    {
        NetPcmRingStats stats;
        net_pcm_ring_get_stats(&ring, &stats);
        assert(stats.overruns == 1U);
    }

    assert(net_pcm_ring_read_block(&ring, rx, 256U, &underrun, &drift));
    assert(!underrun && drift == 0);
    for (i = 0U; i < 256U; ++i) {
        assert(rx[(size_t)i * 2U] == stereo_l(200U + i));
        assert(rx[(size_t)i * 2U + 1U] == stereo_r(200U + i));
    }

    /* Reset clears counters and state while keeping storage/capacity/target. */
    net_pcm_ring_reset(&ring);
    assert(!net_pcm_ring_is_ready(&ring));
    assert(net_pcm_ring_used_frames(&ring) == 0U);
    assert(net_pcm_ring_write_silence(&ring, 64U) == 64U);
    assert(net_pcm_ring_is_ready(&ring));
    assert(net_pcm_ring_read_block(&ring, rx, 64U, &underrun, &drift));
    assert(!underrun);
    for (i = 0U; i < 128U; ++i) {
        assert(rx[i] == 0);
    }
}

static void test_underrun_plc_and_fade_in(void)
{
    static int16_t tx[PLAYER_PCM_FRAMES * 2U];
    static int16_t rx[PLAYER_PCM_FRAMES * 2U];
    NetPcmRing ring = {0};
    NetPcmRingStats stats;
    uint32_t i;
    bool underrun = false;
    int8_t drift = 0;

    net_pcm_ring_init(&ring, decoder_sdram.net_pcm.pcm_ring,
                      NET_PCM_RING_FRAMES, 200U, false);

    for (i = 0U; i < 200U; ++i) {
        tx[(size_t)i * 2U] = 20000;
        tx[(size_t)i * 2U + 1U] = -20000;
    }
    assert(net_pcm_ring_write(&ring, tx, 200U) == 200U);
    assert(net_pcm_ring_is_ready(&ring));

    /* Partial read: 200 buffered frames -> PLC tail ramp over 32 samples, then zeros. */
    assert(net_pcm_ring_read_block(&ring, rx, PLAYER_PCM_FRAMES, &underrun, &drift));
    assert(underrun);
    assert(drift == 0);
    for (i = 0U; i < 200U; ++i) {
        assert(rx[(size_t)i * 2U] == 20000);
        assert(rx[(size_t)i * 2U + 1U] == -20000);
    }
    /* Smooth monotonic fade-out toward 0 over up to 32 frames. */
    for (i = 200U; i < 232U; ++i) {
        int16_t cur_l = rx[(size_t)i * 2U];
        int16_t cur_r = rx[(size_t)i * 2U + 1U];
        int16_t prev_l = rx[(size_t)(i - 1U) * 2U];
        int16_t prev_r = rx[(size_t)(i - 1U) * 2U + 1U];
        assert(cur_l >= 0 && cur_l < prev_l);
        assert(cur_r <= 0 && cur_r > prev_r);
    }
    assert(rx[231U * 2U] == 0 && rx[231U * 2U + 1U] == 0);
    for (i = 232U; i < PLAYER_PCM_FRAMES; ++i) {
        assert(rx[(size_t)i * 2U] == 0 && rx[(size_t)i * 2U + 1U] == 0);
    }

    /* Repopulate with +20000 / -20000 and verify 32-sample linear fade-in. */
    for (i = 0U; i < PLAYER_PCM_FRAMES; ++i) {
        tx[(size_t)i * 2U] = 20000;
        tx[(size_t)i * 2U + 1U] = -20000;
    }
    assert(net_pcm_ring_write(&ring, tx, PLAYER_PCM_FRAMES) == PLAYER_PCM_FRAMES);
    assert(net_pcm_ring_read_block(&ring, rx, PLAYER_PCM_FRAMES, &underrun, &drift));
    assert(!underrun);
    assert(drift == 0);

    /* First sample must NOT jump straight from 0 to 20000. */
    assert(rx[0] > 0 && rx[0] < 1000);
    assert(rx[1] < 0 && rx[1] > -1000);
    for (i = 1U; i < 32U; ++i) {
        assert(rx[(size_t)i * 2U] > rx[(size_t)(i - 1U) * 2U]);
        assert(rx[(size_t)i * 2U + 1U] < rx[(size_t)(i - 1U) * 2U + 1U]);
    }
    assert(rx[31U * 2U] == 20000 && rx[31U * 2U + 1U] == -20000);
    for (i = 32U; i < PLAYER_PCM_FRAMES; ++i) {
        assert(rx[(size_t)i * 2U] == 20000 && rx[(size_t)i * 2U + 1U] == -20000);
    }

    net_pcm_ring_get_stats(&ring, &stats);
    assert(stats.underruns == 1U);
}

static void test_adaptive_clock_drift(void)
{
    static int16_t tx[8000U * 2U];
    static int16_t rx[PLAYER_PCM_FRAMES * 2U];
    NetPcmRing ring = {0};
    NetPcmRingStats stats;
    uint32_t target = 3840U;
    uint32_t i;
    bool underrun = false;
    int8_t drift = 0;

    /* 1. High-water (> 3840 * 7 / 4 = 6720) consumes 1153 frames, drift = -1. */
    net_pcm_ring_init(&ring, decoder_sdram.net_pcm.pcm_ring,
                      NET_PCM_RING_FRAMES, target, true);
    for (i = 0U; i < 7000U; ++i) {
        tx[(size_t)i * 2U] = (i % 2U == 0U) ? 10000 : -10000;
        tx[(size_t)i * 2U + 1U] = (i < 1153U) ? (int16_t)i : (int16_t)(i & 0x3FFFU);
    }
    /* Set last pair [1151], [1152] to INT16_MAX and INT16_MAX to test overflow safety. */
    tx[1151U * 2U] = INT16_MAX;
    tx[1152U * 2U] = INT16_MAX;
    tx[1151U * 2U + 1U] = INT16_MIN;
    tx[1152U * 2U + 1U] = INT16_MIN;

    assert(net_pcm_ring_write(&ring, tx, 7000U) == 7000U);
    assert(net_pcm_ring_read_block(&ring, rx, PLAYER_PCM_FRAMES, &underrun, &drift));
    assert(!underrun);
    assert(drift == -1);
    assert(net_pcm_ring_used_frames(&ring) == 7000U - 1153U);
    assert(rx[(PLAYER_PCM_FRAMES - 1U) * 2U] == INT16_MAX);
    assert(rx[(PLAYER_PCM_FRAMES - 1U) * 2U + 1U] == INT16_MIN);

    /* 2. Low-water (< 3840 / 2 = 1920 && >= 1152) consumes 1151 frames, drift = +1. */
    net_pcm_ring_reset(&ring);
    fill_seq_pcm(tx, 0U, 3840U);
    assert(net_pcm_ring_write(&ring, tx, 3840U) == 3840U);
    /* Drain down to 1536 frames (in [1152, 1919]). */
    assert(net_pcm_ring_read_block(&ring, rx, PLAYER_PCM_FRAMES, &underrun, &drift));
    assert(drift == 0);
    assert(net_pcm_ring_read_block(&ring, rx, PLAYER_PCM_FRAMES, &underrun, &drift));
    assert(drift == 0);
    assert(net_pcm_ring_used_frames(&ring) == 1536U);

    assert(net_pcm_ring_read_block(&ring, rx, PLAYER_PCM_FRAMES, &underrun, &drift));
    assert(!underrun);
    assert(drift == 1);
    assert(net_pcm_ring_used_frames(&ring) == 1536U - 1151U);
    /* Midpoint at index 1150 should average seq 3453 and 3454. */
    {
        int16_t exp_l = (int16_t)(((int32_t)stereo_l(2304U + 1149U) +
                                   (int32_t)stereo_l(2304U + 1150U)) / 2);
        int16_t exp_r = (int16_t)(((int32_t)stereo_r(2304U + 1149U) +
                                   (int32_t)stereo_r(2304U + 1150U)) / 2);
        assert(rx[1150U * 2U] == exp_l);
        assert(rx[1150U * 2U + 1U] == exp_r);
        assert(rx[1151U * 2U] == stereo_l(2304U + 1150U));
        assert(rx[1151U * 2U + 1U] == stereo_r(2304U + 1150U));
    }

    net_pcm_ring_get_stats(&ring, &stats);
    assert(stats.drift_samples == 1);

    /* 3. drift_enabled=false keeps exact 1152 consumption at both high and low water. */
    net_pcm_ring_init(&ring, decoder_sdram.net_pcm.pcm_ring,
                      NET_PCM_RING_FRAMES, target, false);
    fill_seq_pcm(tx, 0U, 7000U);
    assert(net_pcm_ring_write(&ring, tx, 7000U) == 7000U);
    assert(net_pcm_ring_read_block(&ring, rx, PLAYER_PCM_FRAMES, &underrun, &drift));
    assert(!underrun && drift == 0);
    assert(net_pcm_ring_used_frames(&ring) == 7000U - 1152U);

    net_pcm_ring_reset(&ring);
    fill_seq_pcm(tx, 0U, 3840U);
    assert(net_pcm_ring_write(&ring, tx, 3840U) == 3840U);
    assert(net_pcm_ring_read_block(&ring, rx, PLAYER_PCM_FRAMES, &underrun, &drift));
    assert(net_pcm_ring_read_block(&ring, rx, PLAYER_PCM_FRAMES, &underrun, &drift));
    assert(net_pcm_ring_used_frames(&ring) == 1536U);
    assert(net_pcm_ring_read_block(&ring, rx, PLAYER_PCM_FRAMES, &underrun, &drift));
    assert(!underrun && drift == 0);
    assert(net_pcm_ring_used_frames(&ring) == 1536U - 1152U);
}

int main(void)
{
    test_prefill_and_wraparound();
    test_overrun_drops_oldest();
    test_underrun_plc_and_fade_in();
    test_adaptive_clock_drift();
    puts("PASS: net_pcm_ring prefill, wraparound, overrun, PLC, and drift verified");
    return 0;
}
