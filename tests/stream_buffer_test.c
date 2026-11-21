#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "stream_buffer.h"

static void wrap_and_backpressure(void)
{
    const uint8_t input[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
    const uint8_t expected[] = {4, 5, 6, 7, 8, 9, 10, 11};
    uint8_t storage[8];
    uint8_t output[8];
    StreamBuffer ring;

    stream_buffer_init(&ring, storage, sizeof storage);
    assert(stream_buffer_write(&ring, input, 6) == 6);
    assert(stream_buffer_read(&ring, output, 4) == 4);
    assert(memcmp(output, input, 4) == 0);
    assert(stream_buffer_write(&ring, input + 6, 6) == 6);
    assert(stream_buffer_free(&ring) == 0);
    assert(stream_buffer_write(&ring, input, 1) == 0);
    assert(stream_buffer_read(&ring, output, sizeof output) == 8);
    assert(memcmp(output, expected, sizeof expected) == 0);
    assert(stream_buffer_read(&ring, output, 1) == 0);
    assert(stream_buffer_used(&ring) == 0);
    assert(stream_buffer_free(&ring) == 8);
}

static void bounded_partial_transfers(void)
{
    const uint8_t input[] = {10, 20, 30, 40, 50};
    const uint8_t expected[] = {10, 20, 30};
    uint8_t storage[3];
    uint8_t output[] = {0, 0, 0, 0xA5, 0xA5};
    StreamBuffer ring;

    stream_buffer_init(&ring, storage, sizeof storage);
    assert(stream_buffer_write(&ring, input, sizeof input) == 3);
    assert(stream_buffer_read(&ring, output, sizeof output) == 3);
    assert(memcmp(output, expected, sizeof expected) == 0);
    assert(output[3] == 0xA5 && output[4] == 0xA5);
    assert(stream_buffer_write(&ring, NULL, 0) == 0);
    assert(stream_buffer_read(&ring, NULL, 0) == 0);
}

int main(void)
{
    wrap_and_backpressure();
    bounded_partial_transfers();
    puts("PASS: ring wrap, backpressure, and partial transfers");
    return 0;
}
