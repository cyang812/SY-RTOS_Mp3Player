#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "player_config.h"
#include "wav_stream.h"

static void put_le16(uint8_t *dst, int16_t sample)
{
    uint16_t u = (uint16_t)sample;
    dst[0] = (uint8_t)(u & 0xFFU);
    dst[1] = (uint8_t)(u >> 8);
}

static void test_init_and_bad_arguments(void)
{
    static const uint32_t valid_rates[] = {
        8000U, 11025U, 12000U, 16000U, 22050U, 24000U, 32000U, 44100U, 48000U
    };
    static const uint32_t expected_out[] = {
        32000U, 44100U, 48000U, 32000U, 44100U, 48000U, 32000U, 44100U, 48000U
    };
    static const uint8_t expected_factor[] = {
        4U, 4U, 4U, 2U, 2U, 2U, 1U, 1U, 1U
    };
    WavStream stream;
    WavPcmInfo info;
    int16_t pcm[PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS];
    uint8_t dummy[8] = {0};
    const uint8_t *in_ptr = dummy;
    const uint8_t *null_ptr = NULL;
    size_t left = sizeof dummy;
    size_t zero_left = 0U;
    size_t i;

    assert(!wav_stream_init(NULL, 44100U, 2U));
    assert(!wav_stream_init(&stream, 44100U, 0U));
    assert(!wav_stream_init(&stream, 44100U, 3U));
    assert(!wav_stream_init(&stream, 0U, 2U));
    assert(!wav_stream_init(&stream, 44000U, 2U));
    assert(!wav_stream_init(&stream, 96000U, 2U));

    for (i = 0U; i < sizeof valid_rates / sizeof valid_rates[0]; ++i) {
        assert(wav_stream_init(&stream, valid_rates[i], 1U));
        assert(stream.source_rate == valid_rates[i]);
        assert(stream.output_rate == expected_out[i]);
        assert(stream.upsample_factor == expected_factor[i]);
        assert(stream.channels == 1U && !stream.has_prev);

        assert(wav_stream_init(&stream, valid_rates[i], 2U));
        assert(stream.output_rate == expected_out[i]);
        assert(stream.upsample_factor == expected_factor[i]);
        assert(stream.channels == 2U && !stream.has_prev);
    }

    memset(&stream, 0, sizeof stream);
    assert(wav_stream_decode(&stream, &in_ptr, &left, false, pcm, 2304U, &info) ==
           WAV_STREAM_BAD_ARGUMENT);

    assert(wav_stream_init(&stream, 44100U, 2U));
    assert(wav_stream_decode(NULL, &in_ptr, &left, false, pcm, 2304U, &info) ==
           WAV_STREAM_BAD_ARGUMENT);
    assert(wav_stream_decode(&stream, NULL, &left, false, pcm, 2304U, &info) ==
           WAV_STREAM_BAD_ARGUMENT);
    assert(wav_stream_decode(&stream, &in_ptr, NULL, false, pcm, 2304U, &info) ==
           WAV_STREAM_BAD_ARGUMENT);
    assert(wav_stream_decode(&stream, &in_ptr, &left, false, NULL, 2304U, &info) ==
           WAV_STREAM_BAD_ARGUMENT);
    assert(wav_stream_decode(&stream, &in_ptr, &left, false, pcm, 2303U, &info) ==
           WAV_STREAM_BAD_ARGUMENT);
    assert(wav_stream_decode(&stream, &in_ptr, &left, false, pcm, 2304U, NULL) ==
           WAV_STREAM_BAD_ARGUMENT);
    assert(wav_stream_decode(&stream, &null_ptr, &left, false, pcm, 2304U, &info) ==
           WAV_STREAM_BAD_ARGUMENT);
    assert(wav_stream_decode(&stream, &null_ptr, &zero_left, true, pcm, 2304U, &info) ==
           WAV_STREAM_END);
}

static void test_native_1x_mono_and_stereo(void)
{
    static const uint32_t rates[] = {32000U, 44100U, 48000U};
    static uint8_t stereo_raw[PLAYER_PCM_FRAMES * 4U];
    static uint8_t mono_raw[PLAYER_PCM_FRAMES * 2U];
    int16_t pcm[PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS];
    WavStream stream;
    WavPcmInfo info;
    size_t r;
    size_t i;

    for (i = 0U; i < PLAYER_PCM_FRAMES; ++i) {
        int16_t left_s = (int16_t)((int32_t)(i * 29U) - 16384);
        int16_t right_s = (int16_t)(16000 - (int32_t)(i * 27U));
        if (i == 0U) {
            left_s = -32768;
            right_s = 32767;
        }
        put_le16(stereo_raw + i * 4U, left_s);
        put_le16(stereo_raw + i * 4U + 2U, right_s);
        put_le16(mono_raw + i * 2U, left_s);
    }

    for (r = 0U; r < sizeof rates / sizeof rates[0]; ++r) {
        const uint8_t *in_ptr = stereo_raw;
        size_t left = sizeof stereo_raw - 4U;

        assert(wav_stream_init(&stream, rates[r], 2U));
        assert(wav_stream_decode(&stream, &in_ptr, &left, false, pcm, 2304U, &info) ==
               WAV_STREAM_NEED_INPUT);
        assert(in_ptr == stereo_raw && left == sizeof stereo_raw - 4U);

        left = sizeof stereo_raw;
        assert(wav_stream_decode(&stream, &in_ptr, &left, false, pcm, 2304U, &info) ==
               WAV_STREAM_FRAME_READY);
        assert(in_ptr == stereo_raw + sizeof stereo_raw && left == 0U);
        assert(info.sample_rate == rates[r] && info.source_sample_rate == rates[r]);
        assert(info.frames == PLAYER_PCM_FRAMES);
        assert(info.bitrate == rates[r] * 2U * 16U && info.input_channels == 2U);
        assert(pcm[0] == -32768 && pcm[1] == 32767);
        for (i = 1U; i < PLAYER_PCM_FRAMES; ++i) {
            int16_t exp_l = (int16_t)((int32_t)(i * 29U) - 16384);
            int16_t exp_r = (int16_t)(16000 - (int32_t)(i * 27U));
            assert(pcm[i * 2U] == exp_l && pcm[i * 2U + 1U] == exp_r);
        }

        in_ptr = mono_raw;
        left = sizeof mono_raw;
        assert(wav_stream_init(&stream, rates[r], 1U));
        assert(wav_stream_decode(&stream, &in_ptr, &left, false, pcm, 2304U, &info) ==
               WAV_STREAM_FRAME_READY);
        assert(left == 0U && info.input_channels == 1U);
        assert(info.bitrate == rates[r] * 1U * 16U);
        assert(pcm[0] == -32768 && pcm[1] == -32768);
        for (i = 1U; i < PLAYER_PCM_FRAMES; ++i) {
            int16_t exp_s = (int16_t)((int32_t)(i * 29U) - 16384);
            assert(pcm[i * 2U] == exp_s && pcm[i * 2U + 1U] == exp_s);
        }
    }
}

static void test_upsample_2x_and_4x_continuity(void)
{
    /* 2x: 22050 -> 44100 Hz, two consecutive 576-frame stereo chunks */
    {
        static uint8_t raw_2x[576U * 2U * 4U];
        int16_t pcm[PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS];
        WavStream stream;
        WavPcmInfo info;
        const uint8_t *in_ptr = raw_2x;
        size_t left = sizeof raw_2x;
        size_t i;

        for (i = 0U; i < 576U * 2U; ++i) {
            int16_t l = (int16_t)(1000 + (int32_t)i * 10);
            int16_t r = (int16_t)(-2000 - (int32_t)i * 6);
            put_le16(raw_2x + i * 4U, l);
            put_le16(raw_2x + i * 4U + 2U, r);
        }

        assert(wav_stream_init(&stream, 22050U, 2U));
        assert(wav_stream_decode(&stream, &in_ptr, &left, false, pcm, 2304U, &info) ==
               WAV_STREAM_FRAME_READY);
        assert(left == 576U * 4U);
        assert(info.sample_rate == 44100U && info.source_sample_rate == 22050U);
        assert(info.frames == 1152U && info.bitrate == 22050U * 2U * 16U);
        /* Seeded to first sample: no startup ramp from 0 */
        assert(pcm[0] == 1000 && pcm[1] == -2000);
        assert(pcm[2] == 1000 && pcm[3] == -2000);
        for (i = 1U; i < 576U; ++i) {
            int32_t pl = 1000 + (int32_t)(i - 1U) * 10;
            int32_t cl = 1000 + (int32_t)i * 10;
            int32_t pr = -2000 - (int32_t)(i - 1U) * 6;
            int32_t cr = -2000 - (int32_t)i * 6;
            assert(pcm[i * 4U] == (int16_t)((pl + cl) >> 1));
            assert(pcm[i * 4U + 1U] == (int16_t)((pr + cr) >> 1));
            assert(pcm[i * 4U + 2U] == (int16_t)cl);
            assert(pcm[i * 4U + 3U] == (int16_t)cr);
        }

        /* Second chunk must bridge smoothly from sample 575 -> 576 */
        assert(wav_stream_decode(&stream, &in_ptr, &left, false, pcm, 2304U, &info) ==
               WAV_STREAM_FRAME_READY);
        assert(left == 0U);
        {
            int32_t pl = 1000 + 575 * 10;
            int32_t cl = 1000 + 576 * 10;
            int32_t pr = -2000 - 575 * 6;
            int32_t cr = -2000 - 576 * 6;
            assert(pcm[0] == (int16_t)((pl + cl) >> 1));
            assert(pcm[1] == (int16_t)((pr + cr) >> 1));
            assert(pcm[2] == (int16_t)cl);
            assert(pcm[3] == (int16_t)cr);
        }

        /* Reset clears prev_left/prev_right so post-seek frame re-seeds cleanly */
        wav_stream_reset(&stream);
        in_ptr = raw_2x + 576U * 4U;
        left = 576U * 4U;
        assert(wav_stream_decode(&stream, &in_ptr, &left, false, pcm, 2304U, &info) ==
               WAV_STREAM_FRAME_READY);
        assert(pcm[0] == (int16_t)(1000 + 576 * 10));
        assert(pcm[1] == (int16_t)(-2000 - 576 * 6));
    }

    /* 4x: 11025 -> 44100 Hz stereo and 8000 -> 32000 Hz mono across two 288-frame chunks */
    {
        static uint8_t raw_4x[288U * 2U * 4U];
        static uint8_t mono_8k[288U * 2U];
        int16_t pcm[PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS];
        WavStream stream;
        WavPcmInfo info;
        const uint8_t *in_ptr = raw_4x;
        size_t left = sizeof raw_4x;
        size_t i;

        for (i = 0U; i < 288U * 2U; ++i) {
            int16_t l = (int16_t)(-8000 + (int32_t)i * 24);
            int16_t r = (int16_t)(9000 - (int32_t)i * 16);
            put_le16(raw_4x + i * 4U, l);
            put_le16(raw_4x + i * 4U + 2U, r);
        }

        assert(wav_stream_init(&stream, 11025U, 2U));
        assert(wav_stream_decode(&stream, &in_ptr, &left, false, pcm, 2304U, &info) ==
               WAV_STREAM_FRAME_READY);
        assert(left == 288U * 4U);
        assert(info.sample_rate == 44100U && info.source_sample_rate == 11025U);
        assert(info.frames == 1152U);
        for (i = 0U; i < 4U; ++i) {
            assert(pcm[i * 2U] == -8000 && pcm[i * 2U + 1U] == 9000);
        }
        for (i = 1U; i < 288U; ++i) {
            int32_t pl = -8000 + (int32_t)(i - 1U) * 24;
            int32_t cl = -8000 + (int32_t)i * 24;
            int32_t pr = 9000 - (int32_t)(i - 1U) * 16;
            int32_t cr = 9000 - (int32_t)i * 16;
            assert(pcm[i * 8U + 0U] == (int16_t)((3 * pl + cl) >> 2));
            assert(pcm[i * 8U + 1U] == (int16_t)((3 * pr + cr) >> 2));
            assert(pcm[i * 8U + 2U] == (int16_t)((pl + cl) >> 1));
            assert(pcm[i * 8U + 3U] == (int16_t)((pr + cr) >> 1));
            assert(pcm[i * 8U + 4U] == (int16_t)((pl + 3 * cl) >> 2));
            assert(pcm[i * 8U + 5U] == (int16_t)((pr + 3 * cr) >> 2));
            assert(pcm[i * 8U + 6U] == (int16_t)cl);
            assert(pcm[i * 8U + 7U] == (int16_t)cr);
        }

        /* Second 288-frame chunk bridges from frame 287 -> 288 */
        assert(wav_stream_decode(&stream, &in_ptr, &left, false, pcm, 2304U, &info) ==
               WAV_STREAM_FRAME_READY);
        assert(left == 0U);
        {
            int32_t pl = -8000 + 287 * 24;
            int32_t cl = -8000 + 288 * 24;
            assert(pcm[0] == (int16_t)((3 * pl + cl) >> 2));
            assert(pcm[2] == (int16_t)((pl + cl) >> 1));
            assert(pcm[4] == (int16_t)((pl + 3 * cl) >> 2));
            assert(pcm[6] == (int16_t)cl);
        }

        /* 8000 -> 32000 Hz mono */
        for (i = 0U; i < 288U; ++i) {
            put_le16(mono_8k + i * 2U, (int16_t)(400 * (int32_t)(i & 31U)));
        }
        in_ptr = mono_8k;
        left = sizeof mono_8k;
        assert(wav_stream_init(&stream, 8000U, 1U));
        assert(wav_stream_decode(&stream, &in_ptr, &left, false, pcm, 2304U, &info) ==
               WAV_STREAM_FRAME_READY);
        assert(left == 0U && info.sample_rate == 32000U && info.source_sample_rate == 8000U);
        assert(info.input_channels == 1U && info.bitrate == 8000U * 16U);
        for (i = 0U; i < PLAYER_PCM_FRAMES; ++i) {
            assert(pcm[i * 2U] == pcm[i * 2U + 1U]);
        }
    }
}

static void test_short_wav_zero_padded_at_eof(void)
{
    uint8_t tiny_stereo[10U * 4U];
    uint8_t tiny_8k_mono[5U * 2U];
    int16_t pcm[PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS];
    WavStream stream;
    WavPcmInfo info;
    const uint8_t *in_ptr;
    size_t left;
    size_t i;

    for (i = 0U; i < 10U; ++i) {
        put_le16(tiny_stereo + i * 4U, (int16_t)(111 * (int32_t)(i + 1U)));
        put_le16(tiny_stereo + i * 4U + 2U, (int16_t)(-222 * (int32_t)(i + 1U)));
    }
    memset(pcm, 0x7F, sizeof pcm);
    assert(wav_stream_init(&stream, 44100U, 2U));
    in_ptr = tiny_stereo;
    left = sizeof tiny_stereo;
    assert(wav_stream_decode(&stream, &in_ptr, &left, false, pcm, 2304U, &info) ==
           WAV_STREAM_NEED_INPUT);
    assert(left == sizeof tiny_stereo);

    assert(wav_stream_decode(&stream, &in_ptr, &left, true, pcm, 2304U, &info) ==
           WAV_STREAM_FRAME_READY);
    assert(left == 0U && info.frames == PLAYER_PCM_FRAMES && info.sample_rate == 44100U);
    for (i = 0U; i < 10U; ++i) {
        assert(pcm[i * 2U] == (int16_t)(111 * (int32_t)(i + 1U)));
        assert(pcm[i * 2U + 1U] == (int16_t)(-222 * (int32_t)(i + 1U)));
    }
    for (i = 10U; i < PLAYER_PCM_FRAMES; ++i) {
        assert(pcm[i * 2U] == 0 && pcm[i * 2U + 1U] == 0);
    }
    assert(wav_stream_decode(&stream, &in_ptr, &left, true, pcm, 2304U, &info) ==
           WAV_STREAM_END);

    /* Short 8 kHz 4x WAV (5 mono samples -> 20 stereo frames + 1132 zero-padded frames) */
    for (i = 0U; i < 5U; ++i) {
        put_le16(tiny_8k_mono + i * 2U, 1200);
    }
    memset(pcm, 0x55, sizeof pcm);
    assert(wav_stream_init(&stream, 8000U, 1U));
    in_ptr = tiny_8k_mono;
    left = sizeof tiny_8k_mono;
    assert(wav_stream_decode(&stream, &in_ptr, &left, true, pcm, 2304U, &info) ==
           WAV_STREAM_FRAME_READY);
    assert(left == 0U && info.frames == PLAYER_PCM_FRAMES && info.sample_rate == 32000U);
    for (i = 0U; i < 20U; ++i) {
        assert(pcm[i * 2U] == 1200 && pcm[i * 2U + 1U] == 1200);
    }
    for (i = 20U; i < PLAYER_PCM_FRAMES; ++i) {
        assert(pcm[i * 2U] == 0 && pcm[i * 2U + 1U] == 0);
    }
    assert(wav_stream_decode(&stream, &in_ptr, &left, true, pcm, 2304U, &info) ==
           WAV_STREAM_END);
}

int main(void)
{
    test_init_and_bad_arguments();
    test_native_1x_mono_and_stereo();
    test_upsample_2x_and_4x_continuity();
    test_short_wav_zero_padded_at_eof();
    puts("PASS: 16-bit WAV streaming 1x/2x/4x upsampling and short EOF padding");
    return 0;
}
