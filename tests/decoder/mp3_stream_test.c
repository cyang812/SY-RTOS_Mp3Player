#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <windows.h>
#include "mp3dec.h"
#include "mp3_fixture.h"
#ifndef HELIX_REFERENCE
#include "mp3_stream.h"

static void fixed_memory_and_fragmented_input(void)
{
    uint8_t frame[1440];
    int16_t pcm[2304];
    Mp3PcmInfo info;
    HMP3Decoder held = MP3InitDecoder();
    uint8_t *input = frame;
    size_t length = mp3_fixture(frame, sizeof frame, 44100, 2, 128, true, 0);
    size_t left = length - 1;

    assert(held != NULL);
    assert(MP3InitDecoder() == NULL);
    assert(mp3_init() == MP3_NO_MEMORY);
    MP3FreeDecoder(held);
    assert(mp3_init() == MP3_OK);
    assert(mp3_decode(&input, &left, pcm, 2304, &info) == MP3_NEED_INPUT);
    assert(input == frame && left == length - 1 && info.frames == 0);
    assert(info.bitrate == 0);
    left = length;
    assert(mp3_decode(&input, &left, pcm, 2304, &info) == MP3_FRAME_READY);
    assert(left == 0 && input == frame + length);
    assert(info.frames == 1152 && info.sample_rate == 44100 &&
           info.source_sample_rate == 44100 && info.input_channels == 2);
    assert(info.bitrate == 128000);
}

static void put_test_bits(uint8_t *data, size_t *position, unsigned int count, uint32_t value)
{
    while (count != 0U) {
        count--;
        if (((value >> count) & 1U) != 0U) {
            data[*position / 8U] |= (uint8_t)(1U << (7U - (*position % 8U)));
        }
        (*position)++;
    }
}

/* Builds a valid MPEG-2 (22050/24000/16000) or MPEG-2.5 (11025/12000/8000) Layer III frame at 64 kbps. */
static size_t mpeg_lsf_fixture(uint8_t *frame, size_t capacity, uint32_t rate,
                               unsigned int channels, bool signal)
{
    bool is_mpeg2 = (rate == 22050U || rate == 24000U || rate == 16000U);
    unsigned int sr_idx = (rate == 22050U || rate == 11025U) ? 0U :
                          ((rate == 24000U || rate == 12000U) ? 1U : 2U);
    unsigned int br_idx = 8U; /* 64 kbps in MPEG-2/2.5 Layer III */
    size_t length = (72U * 64000U) / rate;
    size_t bit = 32U;
    unsigned int ch;

    assert(capacity >= length && (channels == 1U || channels == 2U));
    memset(frame, 0, length);
    frame[0] = 0xFFU;
    frame[1] = is_mpeg2 ? 0xF3U : 0xE3U;
    frame[2] = (uint8_t)((br_idx << 4) | (sr_idx << 2));
    frame[3] = channels == 1U ? 0xC0U : 0x00U;

    put_test_bits(frame, &bit, 8U, 0U); /* mainDataBegin */
    put_test_bits(frame, &bit, channels == 1U ? 1U : 2U, 0U); /* privateBits */
    for (ch = 0U; ch < channels; ++ch) {
        put_test_bits(frame, &bit, 12U, signal ? 3U : 0U); /* part23Length */
        put_test_bits(frame, &bit, 9U, signal ? 1U : 0U);  /* nBigvals */
        put_test_bits(frame, &bit, 8U, signal ? 250U : 210U); /* globalGain */
        put_test_bits(frame, &bit, 9U, 0U); /* sfCompress = 0 -> 0 scalefactor bits */
        put_test_bits(frame, &bit, 1U, 0U); /* winSwitchFlag */
        put_test_bits(frame, &bit, 5U, signal ? 1U : 0U); /* tableSelect[0] */
        put_test_bits(frame, &bit, 5U, 0U); /* tableSelect[1] */
        put_test_bits(frame, &bit, 5U, 0U); /* tableSelect[2] */
        put_test_bits(frame, &bit, 4U, 0U); /* region0Count */
        put_test_bits(frame, &bit, 3U, 0U); /* region1Count */
        put_test_bits(frame, &bit, 1U, 0U); /* sfactScale */
        put_test_bits(frame, &bit, 1U, 0U); /* count1TableSelect */
    }
    assert(bit == (4U + (channels == 1U ? 9U : 17U)) * 8U);
    if (signal) {
        for (ch = 0U; ch < channels; ++ch) {
            put_test_bits(frame, &bit, 3U, 2U);
        }
    }
    return length;
}

static void mono_reservoir_and_formats(void)
{
    uint8_t frame[1440];
    uint8_t *input;
    int16_t pcm[2304];
    Mp3PcmInfo info;
    size_t left;
    size_t index;
    bool nonzero = false;

    assert(mp3_reset() == MP3_OK);
    left = mp3_fixture(frame, sizeof frame, 48000, 1, 160, true, 1);
    input = frame;
    assert(mp3_decode(&input, &left, pcm, 2304, &info) == MP3_FRAME_SKIPPED);
    assert(left == 0 && mp3_last_error() == ERR_MP3_MAINDATA_UNDERFLOW);
    assert(info.frames == 0 && info.bitrate == 0);
    left = mp3_fixture(frame, sizeof frame, 48000, 1, 160, true, 0);
    input = frame;
    assert(mp3_decode(&input, &left, pcm, 2304, &info) == MP3_FRAME_READY);
    assert(info.frames == 1152 && info.input_channels == 1 &&
           info.sample_rate == 48000 && info.source_sample_rate == 48000);
    assert(info.bitrate == 160000);
    for (index = 0; index < 1152; ++index) {
        assert(pcm[index * 2] == pcm[index * 2 + 1]);
        nonzero = nonzero || pcm[index * 2] != 0;
    }
    assert(nonzero);
    /* Mid-stream source sample-rate change (48000 -> 44100) is rejected */
    left = mp3_fixture(frame, sizeof frame, 44100, 2, 128, false, 0);
    input = frame;
    assert(mp3_decode(&input, &left, pcm, 2304, &info) == MP3_UNSUPPORTED);

    /* Layer II, Layer I, and reserved MPEG version (01) are rejected */
    assert(mp3_reset() == MP3_OK);
    left = mp3_fixture(frame, sizeof frame, 44100, 2, 128, false, 0);
    frame[1] = 0xFDU; /* MPEG-1 Layer II */
    input = frame;
    assert(mp3_decode(&input, &left, pcm, 2304, &info) == MP3_UNSUPPORTED);

    assert(mp3_reset() == MP3_OK);
    frame[1] = 0xFFU; /* MPEG-1 Layer I */
    left = 417U;
    input = frame;
    assert(mp3_decode(&input, &left, pcm, 2304, &info) == MP3_UNSUPPORTED);

    assert(mp3_reset() == MP3_OK);
    frame[1] = 0xEBU; /* Reserved MPEG version (bits 4:3 = 01), Layer III */
    left = 417U;
    input = frame;
    assert(mp3_decode(&input, &left, pcm, 2304, &info) == MP3_UNSUPPORTED);
}

static void multi_rate_32k_and_mpeg2_25_upsampling(void)
{
    static const uint32_t mpeg2_rates[] = {22050U, 24000U, 16000U};
    static const uint32_t mpeg2_out[] = {44100U, 48000U, 32000U};
    static const uint32_t mpeg25_rates[] = {11025U, 8000U, 12000U};
    static const uint32_t mpeg25_out[] = {44100U, 32000U, 48000U};
    uint8_t stream_buf[1440];
    int16_t pcm[2304];
    int16_t pcm_second[2304];
    Mp3PcmInfo info;
    uint8_t *input;
    size_t left;
    size_t i;
    size_t r;
    bool nonzero;

    /* 1. MPEG-1 32000 Hz (1x -> 32000 Hz, 1152 frames) + mid-stream switch to 16000 Hz rejected */
    assert(mp3_reset() == MP3_OK);
    left = mp3_fixture(stream_buf, sizeof stream_buf, 32000U, 2U, 128U, true, 0U);
    input = stream_buf;
    assert(mp3_decode(&input, &left, pcm, 2304U, &info) == MP3_FRAME_READY);
    assert(left == 0U && info.frames == 1152U && info.input_channels == 2U);
    assert(info.sample_rate == 32000U && info.source_sample_rate == 32000U);
    assert(info.bitrate == 128000U);
    nonzero = false;
    for (i = 0U; i < 2304U; ++i) {
        nonzero = nonzero || pcm[i] != 0;
    }
    assert(nonzero);
    left = mpeg_lsf_fixture(stream_buf, sizeof stream_buf, 16000U, 2U, true);
    input = stream_buf;
    assert(mp3_decode(&input, &left, pcm, 2304U, &info) == MP3_UNSUPPORTED);

    /* 2. MPEG-2 22050 / 24000 / 16000 Hz -> 2x upsampling onto 44100 / 48000 / 32000 Hz */
    for (r = 0U; r < sizeof mpeg2_rates / sizeof mpeg2_rates[0]; ++r) {
        unsigned int ch = (r == 2U) ? 1U : 2U;
        size_t len0 = mpeg_lsf_fixture(stream_buf, 600U, mpeg2_rates[r], ch, true);
        size_t len1 = mpeg_lsf_fixture(stream_buf + len0, 600U, mpeg2_rates[r], ch, true);

        assert(mp3_reset() == MP3_OK);
        input = stream_buf;
        left = len0 + len1;
        assert(mp3_decode(&input, &left, pcm, 2304U, &info) == MP3_FRAME_READY);
        assert(left == len1 && info.frames == 1152U && info.input_channels == ch);
        assert(info.source_sample_rate == mpeg2_rates[r]);
        assert(info.sample_rate == mpeg2_out[r]);
        assert(info.bitrate == 64000U);

        assert(mp3_decode(&input, &left, pcm_second, 2304U, &info) == MP3_FRAME_READY);
        assert(left == 0U && info.frames == 1152U);
        assert(info.source_sample_rate == mpeg2_rates[r] && info.sample_rate == mpeg2_out[r]);

        /* Verify exact 2x linear interpolation formula on internal samples: out[2*i] = (out[2*i-1] + out[2*i+1]) >> 1 */
        assert(pcm[0] == pcm[2] && pcm[1] == pcm[3]);
        nonzero = false;
        for (i = 1U; i < 576U; ++i) {
            int32_t pl = pcm[(i - 1U) * 4U + 2U];
            int32_t cl = pcm[i * 4U + 2U];
            int32_t pr = pcm[(i - 1U) * 4U + 3U];
            int32_t cr = pcm[i * 4U + 3U];
            assert(pcm[i * 4U] == (int16_t)((pl + cl) >> 1));
            assert(pcm[i * 4U + 1U] == (int16_t)((pr + cr) >> 1));
            nonzero = nonzero || cl != 0 || cr != 0;
        }
        assert(nonzero);
        /* Cross-frame C0 continuity from frame 0 sample 575 -> frame 1 sample 0 */
        assert(pcm_second[0] == (int16_t)(((int32_t)pcm[575U * 4U + 2U] + (int32_t)pcm_second[2]) >> 1));
        assert(pcm_second[1] == (int16_t)(((int32_t)pcm[575U * 4U + 3U] + (int32_t)pcm_second[3]) >> 1));
    }

    /* 3. MPEG-2.5 11025 / 8000 / 12000 Hz -> 4x upsampling (2 x 1152 frames, drains at bytes_left == 0!) */
    for (r = 0U; r < sizeof mpeg25_rates / sizeof mpeg25_rates[0]; ++r) {
        unsigned int ch = (r == 1U) ? 1U : 2U;
        size_t len = mpeg_lsf_fixture(stream_buf, sizeof stream_buf, mpeg25_rates[r], ch, true);
        uint8_t *eof_ptr = NULL;
        size_t eof_left = 0U;

        assert(mp3_reset() == MP3_OK);
        input = stream_buf;
        left = len;
        assert(mp3_decode(&input, &left, pcm, 2304U, &info) == MP3_FRAME_READY);
        assert(left == 0U && info.frames == 1152U && info.input_channels == ch);
        assert(info.source_sample_rate == mpeg25_rates[r]);
        assert(info.sample_rate == mpeg25_out[r]);
        assert(info.bitrate == 64000U);

        /* Review Focus #3: Drain second 1152-frame half when *bytes_left == 0 (and even *input == NULL) at EOF! */
        assert(mp3_decode(&eof_ptr, &eof_left, pcm_second, 2304U, &info) == MP3_FRAME_READY);
        assert(eof_left == 0U && info.frames == 1152U && info.input_channels == ch);
        assert(info.source_sample_rate == mpeg25_rates[r]);
        assert(info.sample_rate == mpeg25_out[r]);

        /* Third call with 0 bytes left now needs input */
        assert(mp3_decode(&eof_ptr, &eof_left, pcm_second, 2304U, &info) == MP3_NEED_INPUT);

        /* Verify 4x linear interpolation across first half, mid-frame bridge (287 -> 288), and second half */
        assert(pcm[0] == pcm[6] && pcm[2] == pcm[6] && pcm[4] == pcm[6]);
        nonzero = false;
        for (i = 1U; i < 288U; ++i) {
            int32_t pl = pcm[(i - 1U) * 8U + 6U];
            int32_t cl = pcm[i * 8U + 6U];
            assert(pcm[i * 8U + 0U] == (int16_t)((3 * pl + cl) >> 2));
            assert(pcm[i * 8U + 2U] == (int16_t)((pl + cl) >> 1));
            assert(pcm[i * 8U + 4U] == (int16_t)((pl + 3 * cl) >> 2));
            nonzero = nonzero || cl != 0;
        }
        {
            int32_t pl = pcm[287U * 8U + 6U];
            int32_t cl = pcm_second[6];
            assert(pcm_second[0] == (int16_t)((3 * pl + cl) >> 2));
            assert(pcm_second[2] == (int16_t)((pl + cl) >> 1));
            assert(pcm_second[4] == (int16_t)((pl + 3 * cl) >> 2));
        }
        for (i = 1U; i < 288U; ++i) {
            int32_t pl = pcm_second[(i - 1U) * 8U + 6U];
            int32_t cl = pcm_second[i * 8U + 6U];
            assert(pcm_second[i * 8U + 0U] == (int16_t)((3 * pl + cl) >> 2));
            assert(pcm_second[i * 8U + 2U] == (int16_t)((pl + cl) >> 1));
            assert(pcm_second[i * 8U + 4U] == (int16_t)((pl + 3 * cl) >> 2));
            nonzero = nonzero || cl != 0;
        }
        assert(nonzero);
    }

    /* Reset discards any undrained pending second half */
    left = mpeg_lsf_fixture(stream_buf, sizeof stream_buf, 8000U, 1U, true);
    input = stream_buf;
    assert(mp3_reset() == MP3_OK);
    assert(mp3_decode(&input, &left, pcm, 2304U, &info) == MP3_FRAME_READY);
    assert(left == 0U);
    assert(mp3_reset() == MP3_OK);
    assert(mp3_decode(&input, &left, pcm, 2304U, &info) == MP3_NEED_INPUT);
}

static void resync_bound_and_trailing_tag(void)
{
    uint8_t data[5600];
    uint8_t tag[128] = {'T', 'A', 'G'};
    uint8_t *input;
    size_t length;
    size_t left;
    int16_t pcm[2304];
    Mp3PcmInfo info;

    assert(mp3_reset() == MP3_OK);
    memset(data, 0x55, sizeof data);
    length = mp3_fixture(data + 4096, sizeof data - 4096, 44100, 2, 128, true, 0);
    input = data;
    left = 4096 + length;
    assert(mp3_decode(&input, &left, pcm, 2304, &info) == MP3_FRAME_READY);
    assert(left == 0 && mp3_skipped_bytes() == 4096);
    input = tag;
    left = 127;
    assert(mp3_decode(&input, &left, pcm, 2304, &info) == MP3_NEED_INPUT);
    assert(input == tag && left == 127);
    left = sizeof tag;
    assert(mp3_decode(&input, &left, pcm, 2304, &info) == MP3_FRAME_SKIPPED);
    assert(left == 0 && info.frames == 0);
    /* Proprietary trailing bytes appended after ID3v1 "TAG" (>4096 B, with false sync) are skipped cleanly */
    memset(data, 0x33, sizeof data);
    data[20] = 0xFFU;
    data[21] = 0xF3U;
    data[22] = 0xDAU;
    data[23] = 0x4AU;
    input = data;
    left = sizeof data;
    assert(mp3_decode(&input, &left, pcm, 2304, &info) == MP3_FRAME_SKIPPED);
    assert(left == 0 && info.frames == 0);

    /* Trailing APEv2 tag ("APETAGEX") after decoded frames skips remaining trailing metadata */
    assert(mp3_reset() == MP3_OK);
    length = mp3_fixture(data, sizeof data, 44100, 2, 128, true, 0);
    input = data;
    left = length;
    assert(mp3_decode(&input, &left, pcm, 2304, &info) == MP3_FRAME_READY);
    memset(data, 0x44, 512U);
    memcpy(data, "APETAGEX", 8U);
    data[40] = 0xFFU;
    data[41] = 0xE2U;
    input = data;
    left = 512U;
    assert(mp3_decode(&input, &left, pcm, 2304, &info) == MP3_FRAME_SKIPPED);
    assert(left == 0 && info.frames == 0);

    assert(mp3_reset() == MP3_OK);
    memset(data, 0x55, sizeof data);
    length = mp3_fixture(data + 4097, sizeof data - 4097, 44100, 2, 128, true, 0);
    input = data;
    left = 4097 + length;
    assert(mp3_decode(&input, &left, pcm, 2304, &info) == MP3_CORRUPT);
    assert(input == data + 4096 && mp3_skipped_bytes() == 4096);
}

static void protected_header_does_not_read_past_input(void)
{
    SYSTEM_INFO system;
    DWORD old;
    uint8_t *memory;
    uint8_t *input;
    size_t left = 4;
    int16_t pcm[2304];
    Mp3PcmInfo info;
    const uint8_t header[] = {0xFF, 0xFA, 0x90, 0};

    GetSystemInfo(&system);
    memory = VirtualAlloc(NULL, (SIZE_T)system.dwPageSize * 2U,
                          MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    assert(memory != NULL);
    assert(VirtualProtect(memory + system.dwPageSize, system.dwPageSize, PAGE_NOACCESS, &old));
    input = memory + system.dwPageSize - sizeof header;
    memcpy(input, header, sizeof header);
    assert(mp3_reset() == MP3_OK);
    assert(mp3_decode(&input, &left, pcm, 2304, &info) == MP3_NEED_INPUT);
    assert(left == 4);
    assert(VirtualFree(memory, 0, MEM_RELEASE));
}
#endif

static uint32_t hash_sample(uint32_t hash, int16_t sample)
{
    hash = (hash ^ ((uint16_t)sample & 0xFFU)) * UINT32_C(16777619);
    return (hash ^ ((uint16_t)sample >> 8)) * UINT32_C(16777619);
}

static void compare_clip(uint32_t rate, unsigned int channels, bool vbr, bool signal)
{
    uint8_t frame[1440];
    int16_t pcm[2304];
    uint32_t hash = UINT32_C(2166136261);
    unsigned int number;
    bool nonzero = false;
#ifdef HELIX_REFERENCE
    HMP3Decoder decoder = MP3InitDecoder();
    FILE *fixture_file;
    FILE *pcm_file;
    char filename[80];
    char pcm_name[84];
    assert(decoder != NULL);
    assert(snprintf(filename, sizeof filename, "fixture-%u-%u-%u-%u.mp3",
                    (unsigned int)rate, channels, vbr ? 1U : 0U, signal ? 1U : 0U) > 0);
    assert(fopen_s(&fixture_file, filename, "wb") == 0 && fixture_file != NULL);
    assert(snprintf(pcm_name, sizeof pcm_name, "%s.pcm", filename) > 0);
    assert(fopen_s(&pcm_file, pcm_name, "wb") == 0 && pcm_file != NULL);
#else
    assert(mp3_reset() == MP3_OK);
#endif
    for (number = 0; number < 6; ++number) {
        unsigned int bitrate = vbr && (number & 1U) != 0 ? 160U : 128U;
        size_t length = mp3_fixture(frame, sizeof frame, rate, channels, bitrate, signal, 0);
        uint8_t *input = frame;
        size_t index;
#ifdef HELIX_REFERENCE
        MP3FrameInfo info;
        int left = (int)length;
        assert(fwrite(frame, 1, length, fixture_file) == length);
        assert(MP3Decode(decoder, &input, &left, pcm, 0) == ERR_MP3_NONE);
        MP3GetLastFrameInfo(decoder, &info);
        assert(left == 0 && info.samprate == (int)rate && info.nChans == (int)channels);
        for (index = 0; index < 1152; ++index) {
            int16_t a = pcm[index * channels];
            int16_t b = channels == 1 ? a : pcm[index * channels + 1];
            hash = hash_sample(hash_sample(hash, a), b);
            nonzero = nonzero || a != 0 || b != 0;
            if (number < 2) {
                const uint8_t bytes[] = {
                    (uint8_t)a, (uint8_t)((uint16_t)a >> 8),
                    (uint8_t)b, (uint8_t)((uint16_t)b >> 8)
                };
                assert(fwrite(bytes, 1, sizeof bytes, pcm_file) == sizeof bytes);
            }
        }
#else
        Mp3PcmInfo info;
        size_t left = length;
        assert(mp3_decode(&input, &left, pcm, 2304, &info) == MP3_FRAME_READY);
        assert(left == 0 && info.frames == 1152 && info.sample_rate == rate);
        for (index = 0; index < 2304; ++index) {
            hash = hash_sample(hash, pcm[index]);
            nonzero = nonzero || pcm[index] != 0;
        }
#endif
    }
    assert(nonzero == signal);
    assert(hash == (signal ? UINT32_C(0x017ca8ed) : UINT32_C(0xf4ee8dc5)));
    printf("PCM %u %u %u %u %08x\n", (unsigned int)rate, channels,
           vbr ? 1U : 0U, signal ? 1U : 0U, (unsigned int)hash);
#ifdef HELIX_REFERENCE
    MP3FreeDecoder(decoder);
    assert(fclose(fixture_file) == 0);
    assert(fclose(pcm_file) == 0);
#endif
}

int main(void)
{
#ifndef HELIX_REFERENCE
    fixed_memory_and_fragmented_input();
    mono_reservoir_and_formats();
    multi_rate_32k_and_mpeg2_25_upsampling();
    resync_bound_and_trailing_tag();
    protected_header_does_not_read_past_input();
#endif
    compare_clip(44100, 2, false, true);
    compare_clip(48000, 1, true, true);
    compare_clip(44100, 2, false, false);
    return 0;
}
