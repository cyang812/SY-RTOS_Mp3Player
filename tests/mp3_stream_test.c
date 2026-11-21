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
    assert(info.frames == 1152 && info.sample_rate == 44100 && info.input_channels == 2);
    assert(info.bitrate == 128000);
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
    assert(info.frames == 1152 && info.input_channels == 1 && info.sample_rate == 48000);
    assert(info.bitrate == 160000);
    for (index = 0; index < 1152; ++index) {
        assert(pcm[index * 2] == pcm[index * 2 + 1]);
        nonzero = nonzero || pcm[index * 2] != 0;
    }
    assert(nonzero);
    left = mp3_fixture(frame, sizeof frame, 44100, 2, 128, false, 0);
    input = frame;
    assert(mp3_decode(&input, &left, pcm, 2304, &info) == MP3_UNSUPPORTED);
    assert(mp3_reset() == MP3_OK);
    left = mp3_fixture(frame, sizeof frame, 32000, 2, 128, false, 0);
    input = frame;
    assert(mp3_decode(&input, &left, pcm, 2304, &info) == MP3_UNSUPPORTED);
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
    resync_bound_and_trailing_tag();
    protected_header_does_not_read_past_input();
#endif
    compare_clip(44100, 2, false, true);
    compare_clip(48000, 1, true, true);
    compare_clip(44100, 2, false, false);
    return 0;
}
