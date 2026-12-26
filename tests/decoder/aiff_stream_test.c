#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "aiff_stream.h"
#include "player_config.h"

static void put_be16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xFFU);
}

static void put_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)(v >> 8);
}

static void put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)((v >> 16) & 0xFFU);
    p[2] = (uint8_t)((v >> 8) & 0xFFU);
    p[3] = (uint8_t)(v & 0xFFU);
}

static void put_ext80_rate(uint8_t *p, uint32_t rate)
{
    /* Works for positive integer rates like 44100, 48000, 32000 */
    uint64_t mant = rate;
    uint16_t exp = 16383U + 63U;
    while ((mant & (UINT64_C(1) << 63)) == 0U) {
        mant <<= 1;
        exp--;
    }
    put_be16(p, exp);
    put_be32(p + 2, (uint32_t)(mant >> 32));
    put_be32(p + 6, (uint32_t)(mant & 0xFFFFFFFFU));
}

static size_t decode_all(const uint8_t *data, size_t size, size_t step,
                         int16_t *out_pcm, size_t max_frames,
                         AudioPcmInfo *last_info, AudioDecoderResult *final_res)
{
    uint8_t window[512];
    size_t pos = 0;
    size_t used = 0;
    size_t frames_out = 0;
    int16_t block[PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS];
    AudioPcmInfo info;
    assert(aiff_reset() == AUDIO_DEC_OK);
    for (;;) {
        uint8_t *cursor;
        size_t rem;
        AudioDecoderResult r;
        if (used < sizeof window && pos < size) {
            size_t want = step < (sizeof window - used) ? step : (sizeof window - used);
            if (want > size - pos) {
                want = size - pos;
            }
            memcpy(window + used, data + pos, want);
            pos += want;
            used += want;
        }
        cursor = window;
        rem = used;
        r = aiff_decode(&cursor, &rem, block, PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS, &info);
        if (rem != used) {
            memmove(window, cursor, rem);
            used = rem;
        }
        if (r == AUDIO_DEC_FRAME_READY) {
            assert(info.frames == PLAYER_PCM_FRAMES);
            assert(frames_out + PLAYER_PCM_FRAMES <= max_frames);
            memcpy(out_pcm + frames_out * 2U, block, sizeof block);
            frames_out += PLAYER_PCM_FRAMES;
            *last_info = info;
            continue;
        }
        if (r == AUDIO_DEC_END) {
            *final_res = AUDIO_DEC_END;
            return frames_out;
        }
        if (r == AUDIO_DEC_NEED_INPUT) {
            if (pos < size) {
                continue;
            }
            for (;;) {
                r = aiff_finish(block, PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS, &info);
                if (r == AUDIO_DEC_FRAME_READY) {
                    assert(frames_out + PLAYER_PCM_FRAMES <= max_frames);
                    memcpy(out_pcm + frames_out * 2U, block, sizeof block);
                    frames_out += PLAYER_PCM_FRAMES;
                    *last_info = info;
                    continue;
                }
                *final_res = r;
                return frames_out;
            }
        }
        *final_res = r;
        return frames_out;
    }
}

static void test_aiff_pcm16_be_with_offset(void)
{
    static uint8_t buf[16384];
    static int16_t out[PLAYER_PCM_FRAMES * 2U * 3U];
    size_t p = 0;
    size_t i;
    uint32_t num_frames = 1300U;
    AudioPcmInfo info;
    AudioDecoderResult res;
    size_t total;

    memcpy(buf + p, "FORM", 4); p += 4;
    put_be32(buf + p, 0U); p += 4;
    memcpy(buf + p, "AIFF", 4); p += 4;
    /* Odd-sized ANNO chunk */
    memcpy(buf + p, "ANNO", 4); p += 4;
    put_be32(buf + p, 3U); p += 4;
    memcpy(buf + p, "hi!\0", 4); p += 4;
    /* COMM chunk */
    memcpy(buf + p, "COMM", 4); p += 4;
    put_be32(buf + p, 18U); p += 4;
    put_be16(buf + p, 2U); p += 2;
    put_be32(buf + p, num_frames); p += 4;
    put_be16(buf + p, 16U); p += 2;
    put_ext80_rate(buf + p, 44100U); p += 10;
    /* SSND chunk with 4-byte offset */
    memcpy(buf + p, "SSND", 4); p += 4;
    put_be32(buf + p, 8U + 4U + num_frames * 4U); p += 4;
    put_be32(buf + p, 4U); p += 4; /* offset */
    put_be32(buf + p, 0U); p += 4; /* blockSize */
    memset(buf + p, 0xEE, 4U); p += 4;
    for (i = 0; i < num_frames; ++i) {
        int16_t l = (int16_t)((int32_t)(i * 19U) - 8000);
        int16_t r = (int16_t)(-(int32_t)(i * 11U) + 4000);
        put_be16(buf + p, (uint16_t)l); p += 2;
        put_be16(buf + p, (uint16_t)r); p += 2;
    }
    put_be32(buf + 4, (uint32_t)(p - 8U));

    total = decode_all(buf, p, 1U, out, PLAYER_PCM_FRAMES * 3U, &info, &res);
    assert(res == AUDIO_DEC_END && total == PLAYER_PCM_FRAMES * 2U);
    assert(info.sample_rate == 44100U && info.input_channels == 2U);
    for (i = 0; i < num_frames; ++i) {
        int16_t l = (int16_t)((int32_t)(i * 19U) - 8000);
        int16_t r = (int16_t)(-(int32_t)(i * 11U) + 4000);
        assert(out[i * 2U + 0U] == l && out[i * 2U + 1U] == r);
    }
    for (i = num_frames; i < total; ++i) {
        assert(out[i * 2U + 0U] == 0 && out[i * 2U + 1U] == 0);
    }
}

static void test_aifc_sowt_and_companded(void)
{
    uint8_t buf[512];
    static int16_t out[PLAYER_PCM_FRAMES * 2U];
    AudioPcmInfo info;
    AudioDecoderResult res;
    size_t p;

    /* AIFC sowt (little-endian 16-bit mono 48 kHz) */
    p = 0;
    memcpy(buf + p, "FORM", 4); p += 4; put_be32(buf + p, 0U); p += 4;
    memcpy(buf + p, "AIFC", 4); p += 4;
    memcpy(buf + p, "COMM", 4); p += 4; put_be32(buf + p, 24U); p += 4;
    put_be16(buf + p, 1U); p += 2; put_be32(buf + p, 2U); p += 4;
    put_be16(buf + p, 16U); p += 2; put_ext80_rate(buf + p, 48000U); p += 10;
    memcpy(buf + p, "sowt", 4); p += 4;
    buf[p++] = 0U; buf[p++] = 0U; /* empty Pascal string + pad */
    memcpy(buf + p, "SSND", 4); p += 4; put_be32(buf + p, 12U); p += 4;
    put_be32(buf + p, 0U); p += 4; put_be32(buf + p, 0U); p += 4;
    put_le16(buf + p, (uint16_t)(int16_t)1234); p += 2;
    put_le16(buf + p, (uint16_t)(int16_t)-5678); p += 2;
    assert(decode_all(buf, p, 7U, out, PLAYER_PCM_FRAMES, &info, &res) == PLAYER_PCM_FRAMES);
    assert(res == AUDIO_DEC_END && info.sample_rate == 48000U && info.input_channels == 1U);
    assert(out[0] == 1234 && out[1] == 1234 && out[2] == -5678 && out[3] == -5678);

    /* AIFC ulaw mono 44.1 kHz */
    p = 0;
    memcpy(buf + p, "FORM", 4); p += 4; put_be32(buf + p, 0U); p += 4;
    memcpy(buf + p, "AIFC", 4); p += 4;
    memcpy(buf + p, "COMM", 4); p += 4; put_be32(buf + p, 22U); p += 4;
    put_be16(buf + p, 1U); p += 2; put_be32(buf + p, 1U); p += 4;
    put_be16(buf + p, 16U); p += 2; put_ext80_rate(buf + p, 44100U); p += 10;
    memcpy(buf + p, "ulaw", 4); p += 4;
    memcpy(buf + p, "SSND", 4); p += 4; put_be32(buf + p, 9U); p += 4;
    put_be32(buf + p, 0U); p += 4; put_be32(buf + p, 0U); p += 4;
    buf[p++] = 0xFFU;
    assert(decode_all(buf, p, 5U, out, PLAYER_PCM_FRAMES, &info, &res) == PLAYER_PCM_FRAMES);
    assert(res == AUDIO_DEC_END && out[0] == 0 && out[1] == 0);
}

static void test_errors(void)
{
    uint8_t bad[64];
    static int16_t out[PLAYER_PCM_FRAMES * 2U];
    AudioPcmInfo info;
    AudioDecoderResult res;

    memcpy(bad, "BAD_FORM_HEADER!", 16);
    decode_all(bad, 16, 16, out, PLAYER_PCM_FRAMES, &info, &res);
    assert(res == AUDIO_DEC_CORRUPT && aiff_last_error() == -30002);

    /* Unsupported sample rate 32000 Hz */
    memcpy(bad, "FORM", 4); put_be32(bad + 4, 0x30U);
    memcpy(bad + 8, "AIFFCOMM", 8); put_be32(bad + 16, 18U);
    put_be16(bad + 20, 2U); put_be32(bad + 22, 1U); put_be16(bad + 26, 16U);
    put_ext80_rate(bad + 28, 32000U);
    decode_all(bad, 38, 38, out, PLAYER_PCM_FRAMES, &info, &res);
    assert(res == AUDIO_DEC_UNSUPPORTED && aiff_last_error() == -30001);

    assert(aiff_decode(NULL, NULL, out, PLAYER_PCM_FRAMES * 2U, &info) == AUDIO_DEC_BAD_ARGUMENT);
}

int main(void)
{
    test_aiff_pcm16_be_with_offset();
    test_aifc_sowt_and_companded();
    test_errors();
    puts("PASS: AIFF/AIFC PCM, sowt, u-law, IEEE-80 rate, SSND offset, and errors");
    return 0;
}
