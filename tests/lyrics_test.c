#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "lyrics.h"

static Lyrics lyrics;

int main(void)
{
    const char input[] = "[00:01.00]Hello\r\n[00:02.125][00:03.00]\xE4\xB8\xAD\xE6\x96\x87\r\n[offset:-100]\r\n";
    assert(lyrics_parse(input, sizeof input - 1, &lyrics) == LYRICS_OK);
    assert(lyrics.count == 3);
    assert(lyrics.lines[0].milliseconds == 900 && lyrics.lines[1].milliseconds == 2025);
    assert(lyrics.lines[2].milliseconds == 2900);
    assert(lyrics_current(&lyrics, 0, 44100) == -1);
    assert(lyrics_current(&lyrics, 44100, 44100) == 0);
    assert(lyrics_current(&lyrics, 88200, 44100) == 0);
    assert(lyrics_current(&lyrics, 144000, 48000) == 2);
    /* Nudge +500 ms advances highlight: at 500 ms playback, effective time is 1000 ms -> line 0 (900 ms). */
    assert(lyrics_current_with_offset(&lyrics, 22050, 44100, 500) == 0);
    /* Nudge -500 ms delays highlight: at 1000 ms playback, effective time is 500 ms -> -1. */
    assert(lyrics_current_with_offset(&lyrics, 44100, 44100, -500) == -1);
    /* Tap-to-seek timestamp lookup respects offset and clamps at 0. */
    {
        uint32_t seek_ms = 0U;
        assert(lyrics_line_time_ms(&lyrics, 0, 0, &seek_ms) && seek_ms == 900U);
        assert(lyrics_line_time_ms(&lyrics, 0, 500, &seek_ms) && seek_ms == 400U);
        assert(lyrics_line_time_ms(&lyrics, 0, 1500, &seek_ms) && seek_ms == 0U);
        assert(lyrics_line_time_ms(&lyrics, 2, -500, &seek_ms) && seek_ms == 3400U);
        assert(!lyrics_line_time_ms(&lyrics, -1, 0, &seek_ms));
        assert(!lyrics_line_time_ms(&lyrics, 3, 0, &seek_ms));
    }
    assert(strcmp(lyrics.text + lyrics.lines[0].offset, "Hello") == 0);
    assert(strcmp(lyrics.text + lyrics.lines[1].offset, "\xE4\xB8\xAD\xE6\x96\x87") == 0);
    assert(lyrics_parse("[00:99.00]bad", 13, &lyrics) == LYRICS_INVALID);
    assert(lyrics_parse("[00:01.00]\xC0\xAF", 12, &lyrics) == LYRICS_INVALID);
    assert(lyrics_parse("[ti:Title]", 10, &lyrics) == LYRICS_EMPTY);
    {
        const char overflow[] = "[999999:00]overflow";
        assert(lyrics_parse(overflow, sizeof overflow - 1, &lyrics) == LYRICS_INVALID);
    }
    puts("PASS: UTF-8 LRC, offsets, multiple timestamps, sample clocks and invalid input");
    return 0;
}
