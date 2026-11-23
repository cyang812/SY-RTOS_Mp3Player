#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "font_pack.h"

static const uint8_t fixture[] = {
    0x53,0x59,0x46,0x4e,0x54,0x30,0x31,0x00,0x3a,0x00,0x00,0x00,0xc8,0x00,0x51,0xfc,
    0x18,0x00,0x04,0x00,0x03,0x00,0x00,0x00,0x01,0x00,0x00,0x00,0x20,0x00,0x00,0x00,
    0x41,0x00,0x00,0x00,0x38,0x00,0x00,0x00,0x02,0x00,0x00,0x00,0x02,0x00,0x01,0x00,
    0x03,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x08,0xf0
};

int main(int argc, char **argv)
{
    FontPack font;
    FontGlyph glyph;
    uint8_t invalid[sizeof fixture];
    assert(font_pack_open(fixture, sizeof fixture, &font) == FONT_PACK_OK);
    assert(font_pack_glyph(&font, 'A', &glyph));
    assert(glyph.width == 1 && glyph.height == 3 && glyph.advance == 2);
    assert(glyph.bitmap[0] == 0x08 && glyph.bitmap[1] == 0xF0);
    assert(!font_pack_glyph(&font, 0x4E2D, &glyph));
    assert(font_pack_open(fixture, sizeof fixture - 1, &font) == FONT_PACK_INVALID);
    memcpy(invalid, fixture, sizeof invalid);
    invalid[56] ^= 1;
    assert(font_pack_open(invalid, sizeof invalid, &font) == FONT_PACK_CHECKSUM);
    memcpy(invalid, fixture, sizeof invalid);
    memset(invalid + 36, 0xFF, 4);
    invalid[12] = 0x55; invalid[13] = 0xB0; invalid[14] = 0xAC; invalid[15] = 0x33;
    assert(font_pack_open(invalid, sizeof invalid, &font) == FONT_PACK_INVALID);
    if (argc == 2) {
        FILE *file = NULL;
        long bytes;
        uint8_t *data;
        assert(fopen_s(&file, argv[1], "rb") == 0);
        assert(fseek(file, 0, SEEK_END) == 0);
        bytes = ftell(file);
        assert(bytes > 0 && bytes <= 16 * 1024 * 1024);
        rewind(file);
        data = malloc((size_t)bytes);
        assert(data != NULL && fread(data, 1, (size_t)bytes, file) == (size_t)bytes);
        assert(fclose(file) == 0);
        assert(font_pack_open(data, (size_t)bytes, &font) == FONT_PACK_OK);
        assert(font.glyphs >= 20000 && font.pixel_size == 24);
        assert(font_pack_glyph(&font, 'A', &glyph));
        assert(font_pack_glyph(&font, 0x4E2D, &glyph));
        assert(font_pack_glyph(&font, 0x6587, &glyph));
        assert(font_pack_glyph(&font, 0x97F3, &glyph));
        free(data);
    }
    puts("PASS: font coverage, glyph opacity, checksum, truncation and QSPI bounds");
    return 0;
}
