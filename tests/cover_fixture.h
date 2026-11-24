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

#endif
