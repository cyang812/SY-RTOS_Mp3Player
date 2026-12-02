#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "player_config.h"
#include "wav_ext_stream.h"

static void put_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)(v >> 8);
}

static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)(v >> 24);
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
    assert(wav_ext_reset() == AUDIO_DEC_OK);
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
        r = wav_ext_decode(&cursor, &rem, block, PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS, &info);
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
                r = wav_ext_finish(block, PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS, &info);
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

static void test_pcm16_stereo_with_extra_chunks(void)
{
    static uint8_t buf[16384];
    static int16_t out[PLAYER_PCM_FRAMES * 2U * 3U];
    size_t p = 0;
    size_t i;
    uint32_t num_frames = 1500U;
    uint32_t data_bytes = num_frames * 4U;
    AudioPcmInfo info;
    AudioDecoderResult res;
    size_t total;

    memcpy(buf + p, "RIFF", 4); p += 4;
    put_le32(buf + p, 0); p += 4;
    memcpy(buf + p, "WAVE", 4); p += 4;
    /* Odd-sized JUNK chunk (5 bytes + 1 pad byte) */
    memcpy(buf + p, "JUNK", 4); p += 4;
    put_le32(buf + p, 5U); p += 4;
    memset(buf + p, 0xAA, 6U); p += 6U;
    /* fmt chunk */
    memcpy(buf + p, "fmt ", 4); p += 4;
    put_le32(buf + p, 16U); p += 4;
    put_le16(buf + p, 1U); p += 2;
    put_le16(buf + p, 2U); p += 2;
    put_le32(buf + p, 44100U); p += 4;
    put_le32(buf + p, 44100U * 4U); p += 4;
    put_le16(buf + p, 4U); p += 2;
    put_le16(buf + p, 16U); p += 2;
    /* data chunk */
    memcpy(buf + p, "data", 4); p += 4;
    put_le32(buf + p, data_bytes); p += 4;
    for (i = 0; i < num_frames; ++i) {
        int16_t l = (int16_t)((int32_t)(i * 17U) - 10000);
        int16_t r = (int16_t)(-(int32_t)(i * 13U) + 5000);
        put_le16(buf + p, (uint16_t)l); p += 2;
        put_le16(buf + p, (uint16_t)r); p += 2;
    }
    /* Trailing LIST chunk after data (must be ignored cleanly) */
    memcpy(buf + p, "LIST", 4); p += 4;
    put_le32(buf + p, 8U); p += 4;
    memcpy(buf + p, "INFOxxxx", 8); p += 8;
    put_le32(buf + 4, (uint32_t)(p - 8U));

    /* Test streaming 1 byte at a time */
    total = decode_all(buf, p, 1U, out, PLAYER_PCM_FRAMES * 3U, &info, &res);
    assert(res == AUDIO_DEC_END);
    assert(total == PLAYER_PCM_FRAMES * 2U);
    assert(info.sample_rate == 44100U && info.input_channels == 2U);
    assert(info.bitrate == 44100U * 4U * 8U);
    for (i = 0; i < num_frames; ++i) {
        int16_t l = (int16_t)((int32_t)(i * 17U) - 10000);
        int16_t r = (int16_t)(-(int32_t)(i * 13U) + 5000);
        assert(out[i * 2U + 0U] == l);
        assert(out[i * 2U + 1U] == r);
    }
    /* Padded tail must be silence */
    for (i = num_frames; i < total; ++i) {
        assert(out[i * 2U + 0U] == 0 && out[i * 2U + 1U] == 0);
    }
}

static void test_pcm8_24_32_and_extensible(void)
{
    uint8_t buf[2048];
    static int16_t out[PLAYER_PCM_FRAMES * 2U];
    AudioPcmInfo info;
    AudioDecoderResult res;
    size_t p;

    /* 8-bit unsigned mono 48 kHz */
    p = 0;
    memcpy(buf + p, "RIFF", 4); p += 4; put_le32(buf + p, 40U); p += 4;
    memcpy(buf + p, "WAVEfmt ", 8); p += 8; put_le32(buf + p, 16U); p += 4;
    put_le16(buf + p, 1U); p += 2; put_le16(buf + p, 1U); p += 2;
    put_le32(buf + p, 48000U); p += 4; put_le32(buf + p, 48000U); p += 4;
    put_le16(buf + p, 1U); p += 2; put_le16(buf + p, 8U); p += 2;
    memcpy(buf + p, "data", 4); p += 4; put_le32(buf + p, 4U); p += 4;
    buf[p++] = 0U;   /* -32768 */
    buf[p++] = 128U; /* 0 */
    buf[p++] = 255U; /* 32512 */
    buf[p++] = 129U; /* 256 */
    assert(decode_all(buf, p, 3U, out, PLAYER_PCM_FRAMES, &info, &res) == PLAYER_PCM_FRAMES);
    assert(res == AUDIO_DEC_END && info.sample_rate == 48000U && info.input_channels == 1U);
    assert(out[0] == -32768 && out[1] == -32768);
    assert(out[2] == 0 && out[3] == 0);
    assert(out[4] == 32512 && out[5] == 32512);
    assert(out[6] == 256 && out[7] == 256);

    /* WAVE_FORMAT_EXTENSIBLE 24-bit stereo 48 kHz */
    p = 0;
    memcpy(buf + p, "RIFF", 4); p += 4; put_le32(buf + p, 0U); p += 4;
    memcpy(buf + p, "WAVEfmt ", 8); p += 8; put_le32(buf + p, 40U); p += 4;
    put_le16(buf + p, 0xFFFEU); p += 2; put_le16(buf + p, 2U); p += 2;
    put_le32(buf + p, 48000U); p += 4; put_le32(buf + p, 48000U * 6U); p += 4;
    put_le16(buf + p, 6U); p += 2; put_le16(buf + p, 24U); p += 2;
    put_le16(buf + p, 22U); p += 2; put_le16(buf + p, 24U); p += 2;
    put_le32(buf + p, 3U); p += 4;
    {
        static const uint8_t pcm_guid[16] = {
            0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00,
            0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71
        };
        memcpy(buf + p, pcm_guid, 16U); p += 16U;
    }
    memcpy(buf + p, "data", 4); p += 4; put_le32(buf + p, 6U); p += 4;
    /* L = 0x123456 -> top 16 bits 0x1234; R = 0xFF8000 (-32768 in 24-bit -> 0xFF80 = -128) */
    buf[p++] = 0x56U; buf[p++] = 0x34U; buf[p++] = 0x12U;
    buf[p++] = 0x00U; buf[p++] = 0x80U; buf[p++] = 0xFFU;
    assert(decode_all(buf, p, 17U, out, PLAYER_PCM_FRAMES, &info, &res) == PLAYER_PCM_FRAMES);
    assert(res == AUDIO_DEC_END);
    assert(out[0] == 0x1234 && out[1] == -128);

    /* 32-bit signed mono 44.1 kHz */
    p = 0;
    memcpy(buf + p, "RIFF", 4); p += 4; put_le32(buf + p, 0U); p += 4;
    memcpy(buf + p, "WAVEfmt ", 8); p += 8; put_le32(buf + p, 16U); p += 4;
    put_le16(buf + p, 1U); p += 2; put_le16(buf + p, 1U); p += 2;
    put_le32(buf + p, 44100U); p += 4; put_le32(buf + p, 44100U * 4U); p += 4;
    put_le16(buf + p, 4U); p += 2; put_le16(buf + p, 32U); p += 2;
    memcpy(buf + p, "data", 4); p += 4; put_le32(buf + p, 4U); p += 4;
    put_le32(buf + p, 0x7FFF1234U); p += 4;
    assert(decode_all(buf, p, 11U, out, PLAYER_PCM_FRAMES, &info, &res) == PLAYER_PCM_FRAMES);
    assert(res == AUDIO_DEC_END && out[0] == 0x7FFF && out[1] == 0x7FFF);
}

static void test_alaw_ulaw_and_ima_adpcm(void)
{
    uint8_t buf[512];
    static int16_t out[PLAYER_PCM_FRAMES * 2U];
    AudioPcmInfo info;
    AudioDecoderResult res;
    size_t p;

    /* G.711 A-law mono 44.1 kHz */
    p = 0;
    memcpy(buf + p, "RIFF", 4); p += 4; put_le32(buf + p, 0U); p += 4;
    memcpy(buf + p, "WAVEfmt ", 8); p += 8; put_le32(buf + p, 16U); p += 4;
    put_le16(buf + p, 6U); p += 2; put_le16(buf + p, 1U); p += 2;
    put_le32(buf + p, 44100U); p += 4; put_le32(buf + p, 44100U); p += 4;
    put_le16(buf + p, 1U); p += 2; put_le16(buf + p, 8U); p += 2;
    memcpy(buf + p, "data", 4); p += 4; put_le32(buf + p, 2U); p += 4;
    buf[p++] = 0xD5U; /* positive zero (+8) */
    buf[p++] = 0x55U; /* negative zero (-8) */
    assert(decode_all(buf, p, 5U, out, PLAYER_PCM_FRAMES, &info, &res) == PLAYER_PCM_FRAMES);
    assert(res == AUDIO_DEC_END && out[0] == 8 && out[1] == 8 && out[2] == -8 && out[3] == -8);

    /* G.711 u-law stereo 48 kHz */
    p = 0;
    memcpy(buf + p, "RIFF", 4); p += 4; put_le32(buf + p, 0U); p += 4;
    memcpy(buf + p, "WAVEfmt ", 8); p += 8; put_le32(buf + p, 16U); p += 4;
    put_le16(buf + p, 7U); p += 2; put_le16(buf + p, 2U); p += 2;
    put_le32(buf + p, 48000U); p += 4; put_le32(buf + p, 96000U); p += 4;
    put_le16(buf + p, 2U); p += 2; put_le16(buf + p, 8U); p += 2;
    memcpy(buf + p, "data", 4); p += 4; put_le32(buf + p, 2U); p += 4;
    buf[p++] = 0xFFU; /* 0 */
    buf[p++] = 0x7FU; /* 0 */
    assert(decode_all(buf, p, 5U, out, PLAYER_PCM_FRAMES, &info, &res) == PLAYER_PCM_FRAMES);
    assert(res == AUDIO_DEC_END && out[0] == 0 && out[1] == 0);

    /* Microsoft IMA ADPCM mono 44.1 kHz: 1 block = 8 bytes (4-byte header + 4-byte 8 nibbles = 9 samples) */
    p = 0;
    memcpy(buf + p, "RIFF", 4); p += 4; put_le32(buf + p, 0U); p += 4;
    memcpy(buf + p, "WAVEfmt ", 8); p += 8; put_le32(buf + p, 20U); p += 4;
    put_le16(buf + p, 0x0011U); p += 2; put_le16(buf + p, 1U); p += 2;
    put_le32(buf + p, 44100U); p += 4; put_le32(buf + p, 22050U); p += 4;
    put_le16(buf + p, 8U); p += 2; put_le16(buf + p, 4U); p += 2;
    put_le16(buf + p, 2U); p += 2; put_le16(buf + p, 9U); p += 2;
    memcpy(buf + p, "data", 4); p += 4; put_le32(buf + p, 8U); p += 4;
    put_le16(buf + p, 1000U); p += 2; /* initial predictor = 1000 */
    buf[p++] = 10U;                   /* step_index = 10 (step = 19) */
    buf[p++] = 0U;                    /* reserved */
    /* nibble 0 = 0x0 -> diff = 19>>3 = 2 -> predictor = 1002; nibble 1 = 0x8 -> -2 -> 1000 */
    buf[p++] = 0x80U;
    buf[p++] = 0x00U;
    buf[p++] = 0x00U;
    buf[p++] = 0x00U;
    assert(decode_all(buf, p, 2U, out, PLAYER_PCM_FRAMES, &info, &res) == PLAYER_PCM_FRAMES);
    assert(res == AUDIO_DEC_END);
    assert(out[0] == 1000 && out[1] == 1000);
    assert(out[2] == 1002 && out[3] == 1002);
}

static void test_errors(void)
{
    uint8_t bad[64];
    static int16_t out[PLAYER_PCM_FRAMES * 2U];
    AudioPcmInfo info;
    AudioDecoderResult res;

    /* Bad magic */
    memcpy(bad, "NOT_A_WAV_FILE!!", 16);
    decode_all(bad, 16, 16, out, PLAYER_PCM_FRAMES, &info, &res);
    assert(res == AUDIO_DEC_CORRUPT && wav_ext_last_error() == -20002);

    /* Unsupported sample rate (22050 Hz) */
    memcpy(bad, "RIFF\x24\x00\x00\x00WAVEfmt \x10\x00\x00\x00", 20);
    put_le16(bad + 20, 1U); put_le16(bad + 22, 2U);
    put_le32(bad + 24, 22050U); put_le32(bad + 28, 88200U);
    put_le16(bad + 32, 4U); put_le16(bad + 34, 16U);
    memcpy(bad + 36, "data\x04\x00\x00\x00\x00\x00\x00\x00", 12);
    decode_all(bad, 48, 48, out, PLAYER_PCM_FRAMES, &info, &res);
    assert(res == AUDIO_DEC_UNSUPPORTED && wav_ext_last_error() == -20001);

    /* Truncated data chunk */
    put_le32(bad + 24, 44100U);
    put_le32(bad + 40, 100U); /* declares 100 bytes, only 4 present */
    decode_all(bad, 48, 48, out, PLAYER_PCM_FRAMES, &info, &res);
    assert(res == AUDIO_DEC_TRUNCATED && wav_ext_last_error() == -20003);

    /* Bad arguments */
    assert(wav_ext_decode(NULL, NULL, out, PLAYER_PCM_FRAMES * 2U, &info) == AUDIO_DEC_BAD_ARGUMENT);
    assert(wav_ext_finish(NULL, PLAYER_PCM_FRAMES * 2U, &info) == AUDIO_DEC_BAD_ARGUMENT);
}

int main(void)
{
    test_pcm16_stereo_with_extra_chunks();
    test_pcm8_24_32_and_extensible();
    test_alaw_ulaw_and_ima_adpcm();
    test_errors();
    puts("PASS: WAV PCM 8/16/24/32, EXTENSIBLE, A-law, u-law, IMA ADPCM, chunking, and errors");
    return 0;
}
