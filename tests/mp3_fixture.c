#include "mp3_fixture.h"
#include <assert.h>
#include <string.h>

static void put_bits(uint8_t *data, size_t *position, unsigned int count, uint32_t value)
{
    while (count != 0) {
        count--;
        if (((value >> count) & 1U) != 0) {
            data[*position / 8U] |= (uint8_t)(1U << (7U - *position % 8U));
        }
        (*position)++;
    }
}

size_t mp3_fixture(uint8_t *frame, size_t capacity, uint32_t rate,
                   unsigned int channels, unsigned int kbps,
                   bool signal, unsigned int main_data_begin)
{
    size_t length = 144000U * kbps / rate;
    size_t bit = 32;
    unsigned int granule;
    unsigned int channel;
    unsigned int rate_index = rate == 44100U ? 0U : (rate == 48000U ? 1U : 2U);
    unsigned int bitrate_index = kbps == 128U ? 9U : 10U;

    assert(capacity >= length && main_data_begin <= 511U);
    assert(rate == 44100U || rate == 48000U || rate == 32000U);
    assert(channels == 1 || channels == 2);
    assert(kbps == 128 || kbps == 160);
    memset(frame, 0, length);
    frame[0] = 0xFF;
    frame[1] = 0xFB;
    frame[2] = (uint8_t)((bitrate_index << 4) | (rate_index << 2));
    frame[3] = channels == 1 ? 0xC0 : 0;
    put_bits(frame, &bit, 9, main_data_begin);
    put_bits(frame, &bit, channels == 1 ? 5U : 3U, 0);
    put_bits(frame, &bit, channels * 4U, 0);
    for (granule = 0; granule < 2; ++granule) {
        for (channel = 0; channel < channels; ++channel) {
            put_bits(frame, &bit, 12, signal ? 3U : 0U);
            put_bits(frame, &bit, 9, signal ? 1U : 0U);
            put_bits(frame, &bit, 8, signal ? 250U : 210U);
            put_bits(frame, &bit, 4, 0);
            put_bits(frame, &bit, 1, 0);
            put_bits(frame, &bit, 5, signal ? 1U : 0U);
            put_bits(frame, &bit, 5, 0);
            put_bits(frame, &bit, 5, 0);
            put_bits(frame, &bit, 4, 0);
            put_bits(frame, &bit, 3, 0);
            put_bits(frame, &bit, 1, 0);
            put_bits(frame, &bit, 1, 0);
            put_bits(frame, &bit, 1, 0);
        }
    }
    assert(bit == (4U + (channels == 1 ? 17U : 32U)) * 8U);
    if (signal) {
        for (granule = 0; granule < 2; ++granule) {
            for (channel = 0; channel < channels; ++channel) {
                /* Huffman table 1: (1,0) is 01, followed by its positive sign. */
                put_bits(frame, &bit, 3, 2);
            }
        }
    }
    return length;
}
