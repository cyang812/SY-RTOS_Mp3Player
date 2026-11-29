#ifndef COVER_FIXTURE_H
#define COVER_FIXTURE_H

#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

static const uint8_t test_cover_png[] = {
    0x89,0x50,0x4e,0x47,0x0d,0x0a,0x1a,0x0a,0,0,0,0x0d,0x49,0x48,0x44,0x52,
    0,0,0,2,0,0,0,2,8,2,0,0,0,0xfd,0xd4,0x9a,0x73,0,0,0,0x14,0x49,0x44,0x41,0x54,
    0x78,0x9c,0x63,0xf8,0xcf,0xc0,0xc0,0,0xc2,0x0c,0xff,0xff,0xff,0x67,0,0,0x1e,0xef,4,
    0xfc,0xa3,0xc8,0xb4,0xf7,0,0,0,0,0x49,0x45,0x4e,0x44,0xae,0x42,0x60,0x82
};

/* One baseline 8x8 4:4:4 MCU with Y=76, Cb=85, Cr=255 (red). */
static const uint8_t test_cover_jpeg[] = {
    0xff,0xd8,0xff,0xdb,0,0x43,0,
    1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,
    1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,
    1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,
    1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,
    0xff,0xc0,0,0x11,8,0,8,0,8,3,1,0x11,0,2,0x11,0,3,0x11,0,
    0xff,0xc4,0,0x4c,
    0,0,2,0,0,0,0,0,0,0,0,0,0,0,0,0,0,9,10,
    0x10,1,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    1,0,2,0,0,0,0,0,0,0,0,0,0,0,0,0,0,9,10,
    0x11,1,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0xff,0xda,0,0x0c,3,1,0,2,0x11,3,0x11,0,0x3f,0,
    0x0b,0xe1,0x4e,0x7f,0x87,0xff,0xd9
};

static size_t test_cover_jpeg_tiled(uint8_t *data, size_t capacity,
                                    uint16_t width, uint16_t height)
{
    static const uint8_t restart_interval[] = {0xff,0xdd,0,4,0,1};
    const size_t sos = sizeof test_cover_jpeg - 21U;
    const size_t scan = sizeof test_cover_jpeg - 7U;
    size_t blocks;
    size_t bytes;
    size_t position;
    size_t sof = 0;
    size_t index;
    assert(width != 0 && height != 0);
    blocks = (((size_t)width + 7U) / 8U) * (((size_t)height + 7U) / 8U);
    bytes = sos + sizeof restart_interval + 14U + blocks * 5U + (blocks - 1U) * 2U + 2U;
    assert(bytes <= capacity);
    memcpy(data, test_cover_jpeg, sos);
    for (index = 2; index + 8U < sos; ++index) {
        if (data[index] == 0xff && data[index + 1U] == 0xc0) {
            sof = index;
            break;
        }
    }
    assert(sof != 0);
    data[sof + 5U] = (uint8_t)(height >> 8);
    data[sof + 6U] = (uint8_t)height;
    data[sof + 7U] = (uint8_t)(width >> 8);
    data[sof + 8U] = (uint8_t)width;
    memcpy(data + sos, restart_interval, sizeof restart_interval);
    position = sos + sizeof restart_interval;
    memcpy(data + position, test_cover_jpeg + sos, 14U);
    position += 14U;
    /* Restart each 8x8 MCU so its DC predictors reproduce the red fixture. */
    for (index = 0; index < blocks; ++index) {
        memcpy(data + position, test_cover_jpeg + scan, 5U);
        position += 5U;
        if (index + 1U < blocks) {
            data[position++] = 0xff;
            data[position++] = (uint8_t)(0xd0U + (index & 7U));
        }
    }
    data[position++] = 0xff;
    data[position++] = 0xd9;
    assert(position == bytes);
    return bytes;
}

static uint32_t test_png_crc32(const uint8_t *data, size_t length)
{
    uint32_t crc = 0xFFFFFFFFU;
    size_t index;
    for (index = 0; index < length; ++index) {
        uint32_t bit;
        crc ^= data[index];
        for (bit = 0; bit < 8U; ++bit) {
            crc = (crc >> 1) ^ (0xEDB88320U & (0U - (crc & 1U)));
        }
    }
    return ~crc;
}

static void test_png_be32(uint8_t *dst, uint32_t value)
{
    dst[0] = (uint8_t)(value >> 24);
    dst[1] = (uint8_t)(value >> 16);
    dst[2] = (uint8_t)(value >> 8);
    dst[3] = (uint8_t)value;
}

static uint16_t test_png_rev(uint16_t value, unsigned int bits)
{
    uint16_t out = 0;
    unsigned int i;
    for (i = 0; i < bits; ++i) {
        out = (uint16_t)((out << 1) | (value & 1U));
        value >>= 1;
    }
    return out;
}

/* Generates a valid 8-bit RGBA solid-red PNG of arbitrary width x height. */
static size_t test_cover_png_solid(uint8_t *data, size_t capacity,
                                   uint16_t width, uint16_t height)
{
    static const uint8_t sig_ihdr_head[] = {
        0x89,0x50,0x4e,0x47,0x0d,0x0a,0x1a,0x0a,
        0,0,0,13,'I','H','D','R'
    };
    size_t raw_len = (size_t)height * ((size_t)width * 4U + 1U);
    size_t pos = 0;
    size_t idat_len_pos;
    size_t idat_type_pos;
    uint32_t acc = 0;
    unsigned int nbits = 0;
    uint32_t s1 = 1U;
    uint32_t s2 = 0U;
    size_t idx = 0;
    uint8_t prev = 0;

    assert(width != 0 && height != 0 && capacity >= 128U);
    memcpy(data, sig_ihdr_head, sizeof sig_ihdr_head);
    pos = sizeof sig_ihdr_head;
    test_png_be32(data + pos, width);
    test_png_be32(data + pos + 4U, height);
    data[pos + 8U] = 8U;
    data[pos + 9U] = 6U;
    data[pos + 10U] = 0U;
    data[pos + 11U] = 0U;
    data[pos + 12U] = 0U;
    pos += 13U;
    test_png_be32(data + pos, test_png_crc32(data + 12U, 17U));
    pos += 4U;

    idat_len_pos = pos;
    pos += 4U;
    idat_type_pos = pos;
    memcpy(data + pos, "IDAT", 4U);
    pos += 4U;
    data[pos++] = 0x78U;
    data[pos++] = 0x01U;

    acc |= 3U << nbits;
    nbits += 3U;

    while (idx < raw_len) {
        size_t stride = (size_t)width * 4U + 1U;
        size_t col = idx % stride;
        size_t row = idx / stride;
        uint8_t byte = col == 0U ? (row == 0U ? 1U : 2U) :
                       (row == 0U && (col == 1U || col == 4U) ? 255U : 0U);
        if (idx > 0U && byte == prev && byte == 0U && idx + 258U <= raw_len) {
            size_t end_row_col = (idx + 257U) % stride;
            size_t same_zeros = stride - col;
            if (col > 4U && same_zeros >= 258U) {
                size_t k;
                for (k = 0; k < 258U; ++k) {
                    s2 = (s2 + s1) % 65521U;
                }
                acc |= (uint32_t)test_png_rev(0xC5U, 8U) << nbits;
                nbits += 8U;
                nbits += 5U; /* distance 1 = 5 zero bits */
                while (nbits >= 8U) {
                    assert(pos + 16U <= capacity);
                    data[pos++] = (uint8_t)(acc & 0xFFU);
                    acc >>= 8;
                    nbits -= 8U;
                }
                idx += 258U;
                (void)end_row_col;
                continue;
            }
        }
        s1 = (s1 + byte) % 65521U;
        s2 = (s2 + s1) % 65521U;
        if (byte < 144U) {
            acc |= (uint32_t)test_png_rev((uint16_t)(0x30U + byte), 8U) << nbits;
            nbits += 8U;
        } else {
            acc |= (uint32_t)test_png_rev((uint16_t)(0x190U + (byte - 144U)), 9U) << nbits;
            nbits += 9U;
        }
        while (nbits >= 8U) {
            assert(pos + 16U <= capacity);
            data[pos++] = (uint8_t)(acc & 0xFFU);
            acc >>= 8;
            nbits -= 8U;
        }
        prev = byte;
        idx++;
    }
    nbits += 7U; /* EOB symbol 256 = 7 zero bits */
    while (nbits >= 8U) {
        assert(pos + 16U <= capacity);
        data[pos++] = (uint8_t)(acc & 0xFFU);
        acc >>= 8;
        nbits -= 8U;
    }
    if (nbits != 0U) {
        assert(pos + 16U <= capacity);
        data[pos++] = (uint8_t)(acc & 0xFFU);
    }
    test_png_be32(data + pos, (s2 << 16) | s1);
    pos += 4U;

    test_png_be32(data + idat_len_pos, (uint32_t)(pos - idat_type_pos - 4U));
    test_png_be32(data + pos, test_png_crc32(data + idat_type_pos, pos - idat_type_pos));
    pos += 4U;

    assert(pos + 12U <= capacity);
    test_png_be32(data + pos, 0U);
    memcpy(data + pos + 4U, "IEND", 4U);
    test_png_be32(data + pos + 8U, 0xAE426082U);
    pos += 12U;
    return pos;
}

#endif
