#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "text_encoding.h"

int main(void)
{
    const char mixed[] = "Music \xE9\x9F\xB3\xE4\xB9\x90 \xF0\x9F\x8E\xB5";
    const uint16_t wide[] = {'M', 'u', 's', 'i', 'c', ' ', 0x97F3, 0x4E50, ' ', 0xD83C, 0xDFB5, 0};
    uint16_t output16[32];
    char output8[64];
    const uint16_t invalid[] = {0xD800, 'A', 0};

    assert(text_utf8_to_utf16(mixed, output16, 32) == TEXT_OK);
    assert(memcmp(output16, wide, sizeof wide) == 0);
    assert(text_utf16_to_utf8(wide, output8, sizeof output8) == TEXT_OK);
    assert(strcmp(output8, mixed) == 0);
    assert(text_utf8_to_utf16("\xC0\xAF", output16, 32) == TEXT_INVALID_ENCODING);
    assert(text_utf8_to_utf16("\xED\xA0\x80", output16, 32) == TEXT_INVALID_ENCODING);
    assert(text_utf8_to_utf16("\xF4\x90\x80\x80", output16, 32) == TEXT_INVALID_ENCODING);
    assert(text_utf16_to_utf8(invalid, output8, sizeof output8) == TEXT_INVALID_ENCODING);
    assert(text_utf8_to_utf16(mixed, output16, 4) == TEXT_NO_SPACE);
    assert(text_utf16_to_utf8(wide, output8, 4) == TEXT_NO_SPACE);
    assert(text_utf8_valid(mixed, strlen(mixed)));
    assert(!text_utf8_valid("x\xE9\x9F", 3));
    assert(!text_utf8_valid("a\0b", 3));
    puts("PASS: mixed Unicode paths, surrogate pairs, invalid encodings and bounds");
    return 0;
}
