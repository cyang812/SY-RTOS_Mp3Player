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
