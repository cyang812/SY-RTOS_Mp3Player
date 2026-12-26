#ifndef FONT_PACK_H
#define FONT_PACK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    FONT_PACK_OK,
    FONT_PACK_INVALID,
    FONT_PACK_CHECKSUM
} FontPackResult;

typedef struct {
    const uint8_t *data;
    uint32_t bytes;
    uint32_t glyphs;
    uint32_t records;
    uint16_t pixel_size;
    uint16_t line_height;
    uint16_t baseline;
} FontPack;

typedef struct {
    const uint8_t *bitmap;
    uint16_t width;
    uint16_t height;
    uint16_t advance;
    int16_t x;
    int16_t y;
} FontGlyph;

FontPackResult font_pack_open(const uint8_t *data, size_t capacity, FontPack *font);
bool font_pack_glyph(const FontPack *font, uint32_t codepoint, FontGlyph *glyph);

#endif
