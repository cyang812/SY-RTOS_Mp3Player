#include <assert.h>
#include <stdio.h>
#include "id3_skip.h"

static void large_tag_and_partial_header(void)
{
    uint8_t header[10] = {'I', 'D', '3', 4, 0, 0, 0, 4, 0, 0};
    uint32_t offset = 123;

    assert(id3_audio_offset(header, 9, 100000, &offset) == ID3_SKIP_NEED_MORE);
    assert(offset == 123);
    assert(id3_audio_offset(header, 10, 100000, &offset) == ID3_SKIP_OK);
    assert(offset == 65546);
    header[5] = 0x10;
    assert(id3_audio_offset(header, 10, 100000, &offset) == ID3_SKIP_OK);
    assert(offset == 65556);
    assert(id3_audio_offset(header, 10, 1000, &offset) == ID3_SKIP_INVALID);
    header[6] = 0x80;
    assert(id3_audio_offset(header, 10, 100000, &offset) == ID3_SKIP_INVALID);
}

static void versions_flags_and_untagged_input(void)
{
    uint8_t header[10] = {'I', 'D', '3', 3, 0, 0, 0, 0, 0, 0};
    const uint8_t frame[] = {0xFF, 0xFB, 0x90};
    uint32_t offset = 99;

    assert(id3_audio_offset(header, 10, 10, &offset) == ID3_SKIP_OK);
    assert(offset == 10);
    header[5] = 0x10;
    assert(id3_audio_offset(header, 10, 10, &offset) == ID3_SKIP_INVALID);
    header[5] = 0;
    header[3] = 2;
    assert(id3_audio_offset(header, 10, 10, &offset) == ID3_SKIP_UNSUPPORTED);
    header[3] = 4;
    header[5] = 1;
    assert(id3_audio_offset(header, 10, 10, &offset) == ID3_SKIP_INVALID);
    header[5] = 0;
    assert(id3_audio_offset(header, 9, 9, &offset) == ID3_SKIP_INVALID);
    assert(id3_audio_offset(frame, sizeof frame, sizeof frame, &offset) == ID3_SKIP_OK);
    assert(offset == 0);
    assert(id3_audio_offset(NULL, 0, 0, &offset) == ID3_SKIP_OK);
    assert(offset == 0);
}

int main(void)
{
    large_tag_and_partial_header();
    versions_flags_and_untagged_input();
    puts("PASS: bounded ID3 sizes, footer, flags, and partial headers");
    return 0;
}
