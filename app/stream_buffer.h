#ifndef STREAM_BUFFER_H
#define STREAM_BUFFER_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint8_t *storage;
    size_t capacity;
    size_t read_index;
    size_t write_index;
    size_t used;
} StreamBuffer;

/* The caller synchronizes shared access. NULL data is valid only for a zero count. */
void stream_buffer_init(StreamBuffer *r, uint8_t *storage, size_t capacity);
size_t stream_buffer_write(StreamBuffer *r, const uint8_t *src, size_t count);
size_t stream_buffer_read(StreamBuffer *r, uint8_t *dst, size_t count);
size_t stream_buffer_used(const StreamBuffer *r);
size_t stream_buffer_free(const StreamBuffer *r);

#endif
