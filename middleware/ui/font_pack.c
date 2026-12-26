#include "font_pack.h"
#include <string.h>

static uint16_t read16(const uint8_t *data)
{
    return (uint16_t)((uint16_t)data[0] | ((uint16_t)data[1] << 8));
}

static uint32_t read32(const uint8_t *data)
{
    return (uint32_t)data[0] | ((uint32_t)data[1] << 8) |
           ((uint32_t)data[2] << 16) | ((uint32_t)data[3] << 24);
}

static uint32_t checksum(const uint8_t *data, uint32_t bytes)
{
    static const uint32_t crc_nibble[16] = {
        UINT32_C(0x00000000), UINT32_C(0x1DB71064), UINT32_C(0x3B6E20C8), UINT32_C(0x26D930AC),
        UINT32_C(0x76DC4190), UINT32_C(0x6B6B51F4), UINT32_C(0x4DB26158), UINT32_C(0x5005713C),
        UINT32_C(0xEDB88320), UINT32_C(0xF00F9344), UINT32_C(0xD6D6A3E8), UINT32_C(0xCB61B38C),
        UINT32_C(0x9B64C2B0), UINT32_C(0x86D3D2D4), UINT32_C(0xA00AE278), UINT32_C(0xBDBDF21C)
    };
    uint32_t value = UINT32_MAX;
    uint32_t index;
    for (index = 0; index < bytes; ++index) {
        uint8_t byte = data[index];
        value = (value >> 4U) ^ crc_nibble[(value ^ byte) & 0x0FU];
        value = (value >> 4U) ^ crc_nibble[(value ^ (byte >> 4U)) & 0x0FU];
    }
    return value ^ UINT32_MAX;
}

FontPackResult font_pack_open(const uint8_t *data, size_t capacity, FontPack *font)
{
    FontPack initial = {0};
    uint32_t bytes;
    uint32_t count;
    uint32_t records;
    uint32_t index;
    uint32_t previous = 0;
    if (font == NULL) {
        return FONT_PACK_INVALID;
    }
    *font = initial;
    if (data == NULL || capacity < 32 || memcmp(data, "SYFNT01\0", 8) != 0) {
        return FONT_PACK_INVALID;
    }
    bytes = read32(data + 8);
    count = read32(data + 24);
    records = read32(data + 28);
    if (bytes < 32 || bytes > capacity || bytes > UINT32_C(0x1000000) ||
        count == 0 || count > 65535U || records < 32 || records > bytes ||
        count > (bytes - records) / 24U || read16(data + 16) != 24 ||
        read16(data + 18) != 4 || read16(data + 20) == 0 ||
        read16(data + 20) > 128 || read16(data + 22) > read16(data + 20)) {
        return FONT_PACK_INVALID;
    }
    if (checksum(data + 16, bytes - 16U) != read32(data + 12)) {
        return FONT_PACK_CHECKSUM;
    }
    for (index = 0; index < count; ++index) {
        const uint8_t *record = data + records + index * 24U;
        uint32_t codepoint = read32(record);
        uint32_t offset = read32(record + 4);
        uint32_t bitmap_bytes = read32(record + 8);
        uint32_t width = read16(record + 14);
        uint32_t height = read16(record + 16);
        int16_t x = (int16_t)read16(record + 18);
        int16_t y = (int16_t)read16(record + 20);
        if (codepoint <= previous || codepoint > 0x10FFFFU ||
            (codepoint >= 0xD800U && codepoint <= 0xDFFFU) ||
            width > 64 || height > 64 || read16(record + 12) > 128 ||
            x < -64 || x > 64 || y < -64 || y > 64 ||
            offset < records + count * 24U || offset > bytes ||
            bitmap_bytes > bytes - offset || bitmap_bytes != (width * height + 1U) / 2U) {
            return FONT_PACK_INVALID;
        }
        previous = codepoint;
    }
    font->data = data;
    font->bytes = bytes;
    font->glyphs = count;
    font->records = records;
    font->pixel_size = read16(data + 16);
    font->line_height = read16(data + 20);
    font->baseline = read16(data + 22);
    return FONT_PACK_OK;
}

bool font_pack_glyph(const FontPack *font, uint32_t codepoint, FontGlyph *glyph)
{
    uint32_t low = 0;
    uint32_t high;
    if (font == NULL || font->data == NULL || glyph == NULL) {
        return false;
    }
    high = font->glyphs;
    while (low < high) {
        uint32_t middle = low + (high - low) / 2U;
        const uint8_t *record = font->data + font->records + middle * 24U;
        uint32_t current = read32(record);
        if (current < codepoint) {
            low = middle + 1U;
        } else if (current > codepoint) {
            high = middle;
        } else {
            glyph->bitmap = font->data + read32(record + 4);
            glyph->advance = read16(record + 12);
            glyph->width = read16(record + 14);
            glyph->height = read16(record + 16);
            glyph->x = (int16_t)read16(record + 18);
            glyph->y = (int16_t)read16(record + 20);
            return true;
        }
    }
    return false;
}
