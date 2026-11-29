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
    {
        static const size_t bit_flip_offsets[] = {32U, 45U, 57U};
        size_t idx;
        for (idx = 0U; idx < sizeof bit_flip_offsets / sizeof bit_flip_offsets[0]; ++idx) {
            memcpy(invalid, fixture, sizeof invalid);
            invalid[bit_flip_offsets[idx]] ^= 0x80U;
            assert(font_pack_open(invalid, sizeof invalid, &font) == FONT_PACK_CHECKSUM);
        }
    }
    {
        /* Odd-length payload (width=1, height=1 -> 1 bitmap byte, total 57 bytes) verifies nibble CRC tail. */
        uint8_t odd_fixture[57];
        memcpy(odd_fixture, fixture, sizeof odd_fixture);
        odd_fixture[8] = 57U;
        odd_fixture[20] = 1U;
        odd_fixture[22] = 1U;
        odd_fixture[40] = 1U;
        odd_fixture[46] = 1U;
        odd_fixture[48] = 1U;
        odd_fixture[56] = 0x80U;
        odd_fixture[12] = 0x2AU;
        odd_fixture[13] = 0x83U;
        odd_fixture[14] = 0xE2U;
        odd_fixture[15] = 0x6CU;
        assert(font_pack_open(odd_fixture, sizeof odd_fixture, &font) == FONT_PACK_OK);
        odd_fixture[56] ^= 0x01U;
        assert(font_pack_open(odd_fixture, sizeof odd_fixture, &font) == FONT_PACK_CHECKSUM);
    }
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
