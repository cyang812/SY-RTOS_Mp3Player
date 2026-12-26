#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "id3_skip.h"
#include "mp3_fixture.h"
#include "mp3_stream.h"

static void save_fixture(const char *name, const uint8_t *data, size_t length)
{
    FILE *file;
    assert(fopen_s(&file, name, "wb") == 0 && file != NULL);
    assert(fwrite(data, 1, length, file) == length);
    assert(fclose(file) == 0);
}

int main(void)
{
    uint8_t data[4096] = {0};
    uint8_t *input;
    size_t length;
    size_t left;
    unsigned int index;
    int16_t pcm[2304];
    Mp3PcmInfo info;
    uint32_t offset;
    const uint8_t bad_tag[] = {'I', 'D', '3', 4, 0, 0, 0x80, 0, 0, 0};

    save_fixture("accept-empty.mp3", data, 0);
    assert(id3_audio_offset(bad_tag, sizeof bad_tag, sizeof bad_tag, &offset) == ID3_SKIP_INVALID);
    save_fixture("accept-bad-tag.mp3", bad_tag, sizeof bad_tag);

    length = mp3_fixture(data, sizeof data, 44100, 2, 128, true, 0);
    left = length - 1;
    input = data;
    assert(mp3_init() == MP3_OK);
    assert(mp3_decode(&input, &left, pcm, 2304, &info) == MP3_NEED_INPUT);
    save_fixture("accept-truncated.mp3", data, length - 1);

    length = mp3_fixture(data, sizeof data, 44100, 2, 128, false, 0);
    data[1] = 0xFDU; /* MPEG-1 Layer II: unsupported profile */
    left = length;
    input = data;
    assert(mp3_reset() == MP3_OK);
    assert(mp3_decode(&input, &left, pcm, 2304, &info) == MP3_UNSUPPORTED);
    save_fixture("accept-unsupported.mp3", data, length);

    length = mp3_fixture(data, sizeof data, 44100, 2, 128, true, 0);
    length += mp3_fixture(data + length, sizeof data - length, 48000, 2, 128, true, 0);
    left = length;
    input = data;
    assert(mp3_reset() == MP3_OK);
    assert(mp3_decode(&input, &left, pcm, 2304, &info) == MP3_FRAME_READY);
    assert(mp3_decode(&input, &left, pcm, 2304, &info) == MP3_UNSUPPORTED);
    save_fixture("accept-rate-change.mp3", data, length);

    length = 0;
    for (index = 0; index < 6; ++index) {
        length += mp3_fixture(data + length, sizeof data - length, 44100, 2, 128, true, 0);
    }
    input = data;
    left = length;
    assert(mp3_reset() == MP3_OK);
    for (index = 0; index < 6; ++index) {
        assert(mp3_decode(&input, &left, pcm, 2304, &info) == MP3_FRAME_READY);
        assert(info.frames == 1152 && info.sample_rate == 44100 && info.bitrate == 128000);
    }
    assert(left == 0);
    save_fixture("accept-eof.mp3", data, length);
    puts("PASS: original EOF/empty/ID3/truncation/unsupported/rate-change board fixtures");
    return 0;
}
