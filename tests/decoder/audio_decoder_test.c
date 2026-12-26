#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "audio_decoder.h"
#include "player_config.h"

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

static void put_be16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xFFU);
}

static void put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)((v >> 16) & 0xFFU);
    p[2] = (uint8_t)((v >> 8) & 0xFFU);
    p[3] = (uint8_t)(v & 0xFFU);
}

int main(void)
{
    uint8_t wav[64];
    uint8_t aiff[64];
    uint8_t flac[64];
    static int16_t pcm[PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS];
    AudioPcmInfo info;
    uint8_t *cursor;
    size_t rem;

    /* Unknown format is rejected */
    assert(audio_decoder_reset(AUDIO_FORMAT_UNKNOWN) == AUDIO_DEC_UNSUPPORTED);

    /* Dispatch to WAV */
    memset(wav, 0, sizeof wav);
    memcpy(wav, "RIFF", 4); put_le32(wav + 4, 40U);
    memcpy(wav + 8, "WAVEfmt ", 8); put_le32(wav + 16, 16U);
    put_le16(wav + 20, 1U); put_le16(wav + 22, 1U);
    put_le32(wav + 24, 44100U); put_le32(wav + 28, 88200U);
    put_le16(wav + 32, 2U); put_le16(wav + 34, 16U);
    memcpy(wav + 36, "data", 4); put_le32(wav + 40, 2U);
    put_le16(wav + 44, (uint16_t)(int16_t)777);
    assert(audio_decoder_reset(AUDIO_FORMAT_WAV) == AUDIO_DEC_OK);
    cursor = wav;
    rem = 46U;
    assert(audio_decoder_decode(&cursor, &rem, pcm, PLAYER_PCM_FRAMES * 2U, &info) == AUDIO_DEC_FRAME_READY);
    assert(pcm[0] == 777 && pcm[1] == 777 && info.sample_rate == 44100U);
    assert(audio_decoder_decode(&cursor, &rem, pcm, PLAYER_PCM_FRAMES * 2U, &info) == AUDIO_DEC_END);

    /* Dispatch to AIFF */
    memset(aiff, 0, sizeof aiff);
    memcpy(aiff, "FORM", 4); put_be32(aiff + 4, 48U);
    memcpy(aiff + 8, "AIFFCOMM", 8); put_be32(aiff + 16, 18U);
    put_be16(aiff + 20, 1U); put_be32(aiff + 22, 1U); put_be16(aiff + 26, 16U);
    /* 48000 Hz in 80-bit IEEE 754 extended: 0x400E, 0xBB800000, 0x00000000 */
    put_be16(aiff + 28, 0x400EU); put_be32(aiff + 30, 0xBB800000U); put_be32(aiff + 34, 0U);
    memcpy(aiff + 38, "SSND", 4); put_be32(aiff + 42, 10U);
    put_be32(aiff + 46, 0U); put_be32(aiff + 50, 0U);
    put_be16(aiff + 54, (uint16_t)(int16_t)-321);
    assert(audio_decoder_reset(AUDIO_FORMAT_AIFF) == AUDIO_DEC_OK);
    cursor = aiff;
    rem = 56U;
    assert(audio_decoder_decode(&cursor, &rem, pcm, PLAYER_PCM_FRAMES * 2U, &info) == AUDIO_DEC_FRAME_READY);
    assert(pcm[0] == -321 && pcm[1] == -321 && info.sample_rate == 48000U);
    assert(audio_decoder_decode(&cursor, &rem, pcm, PLAYER_PCM_FRAMES * 2U, &info) == AUDIO_DEC_END);

    /* Dispatch to FLAC (error propagation) */
    memcpy(flac, "BAD!", 4);
    assert(audio_decoder_reset(AUDIO_FORMAT_FLAC) == AUDIO_DEC_OK);
    cursor = flac;
    rem = 4U;
    assert(audio_decoder_decode(&cursor, &rem, pcm, PLAYER_PCM_FRAMES * 2U, &info) == AUDIO_DEC_CORRUPT);
    assert(audio_decoder_last_error() == -40002);

    /* Dispatch to M4A (config + seek prepare + error propagation) */
    {
        uint8_t m4a[40];
        memset(m4a, 0, sizeof m4a);
        memcpy(m4a, "BAD!", 4);
        assert(audio_decoder_reset(AUDIO_FORMAT_M4A) == AUDIO_DEC_OK);
        cursor = m4a;
        rem = 40U;
        assert(audio_decoder_decode(&cursor, &rem, pcm, PLAYER_PCM_FRAMES * 2U, &info) == AUDIO_DEC_CORRUPT);
        assert(audio_decoder_last_error() < 0);
        assert(audio_decoder_prepare_seek(AUDIO_FORMAT_M4A, 44100U, 2U, 16U) == AUDIO_DEC_OK);
    }

    /* Dispatch to APE (SYAC + SYAP silence frame + finish + seek prepare) */
    {
        uint8_t ape[44];
        memset(ape, 0, sizeof ape);
        memcpy(ape, "SYAC", 4);
        put_le16(ape + 4, 3990U);
        put_le16(ape + 6, 1000U);
        put_le16(ape + 8, 2U);
        put_le16(ape + 10, 16U);
        put_le32(ape + 12, 44100U);
        put_le32(ape + 16, 700000U);
        memcpy(ape + 20, "SYAP", 4);
        put_le32(ape + 24, 16U); /* 16 blocks */
        put_le32(ape + 28, 8U);  /* 8 aligned payload bytes */
        put_le32(ape + 32, 0U);  /* skip 0 */
        /* CRC=0x80000000 (HAS_FLAGS), flags=3 (STEREO_SILENCE) in LE32 */
        put_le32(ape + 36, 0x80000000U);
        put_le32(ape + 40, 3U);
        assert(audio_decoder_reset(AUDIO_FORMAT_APE) == AUDIO_DEC_OK);
        cursor = ape;
        rem = sizeof ape;
        assert(audio_decoder_decode(&cursor, &rem, pcm, PLAYER_PCM_FRAMES * 2U, &info) == AUDIO_DEC_NEED_INPUT);
        assert(rem == 0U);
        assert(audio_decoder_finish(pcm, PLAYER_PCM_FRAMES * 2U, &info) == AUDIO_DEC_FRAME_READY);
        assert(info.sample_rate == 44100U && info.frames == 16U && info.input_channels == 2U);
        assert(pcm[0] == 0 && pcm[1] == 0);
        assert(audio_decoder_finish(pcm, PLAYER_PCM_FRAMES * 2U, &info) == AUDIO_DEC_END);
        assert(audio_decoder_prepare_seek(AUDIO_FORMAT_APE, 44100U, 2U, 16U) == AUDIO_DEC_OK);
    }

    /* Dispatch to MP3 (Helix reset + finish) */
    assert(audio_decoder_reset(AUDIO_FORMAT_MP3) == AUDIO_DEC_OK);
    assert(audio_decoder_finish(pcm, PLAYER_PCM_FRAMES * 2U, &info) == AUDIO_DEC_END);

    puts("PASS: audio_decoder dispatch across WAV, AIFF, FLAC, M4A, APE, and MP3");
    return 0;
}
