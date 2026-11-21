#include "stream_buffer.h"
#include <assert.h>
#include <string.h>

void stream_buffer_init(StreamBuffer *r, uint8_t *storage, size_t capacity)
{
    assert(r != NULL && storage != NULL && capacity != 0);
    r->storage = storage;
    r->capacity = capacity;
    r->read_index = 0;
    r->write_index = 0;
    r->used = 0;
}

size_t stream_buffer_write(StreamBuffer *r, const uint8_t *src, size_t count)
{
    size_t first;
    assert(r != NULL && (src != NULL || count == 0));
    if (count > r->capacity - r->used) {
        count = r->capacity - r->used;
    }
    if (count == 0) {
        return 0;
    }
    first = r->capacity - r->write_index;
    if (first > count) {
        first = count;
    }
    memcpy(r->storage + r->write_index, src, first);
    memcpy(r->storage, src + first, count - first);
    r->write_index += first;
    if (r->write_index == r->capacity) {
        r->write_index = 0;
    }
    r->write_index += count - first;
    r->used += count;
    return count;
}

size_t stream_buffer_read(StreamBuffer *r, uint8_t *dst, size_t count)
{
    size_t first;
    assert(r != NULL && (dst != NULL || count == 0));
    if (count > r->used) {
        count = r->used;
    }
    if (count == 0) {
        return 0;
    }
    first = r->capacity - r->read_index;
    if (first > count) {
        first = count;
    }
    memcpy(dst, r->storage + r->read_index, first);
    memcpy(dst + first, r->storage, count - first);
    r->read_index += first;
    if (r->read_index == r->capacity) {
        r->read_index = 0;
    }
    r->read_index += count - first;
    r->used -= count;
    return count;
}

size_t stream_buffer_used(const StreamBuffer *r)
{
    assert(r != NULL);
    return r->used;
}

size_t stream_buffer_free(const StreamBuffer *r)
{
    assert(r != NULL);
    return r->capacity - r->used;
}
