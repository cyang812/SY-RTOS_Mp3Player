#ifndef LIBRARY_H
#define LIBRARY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "player_config.h"

#define LIBRARY_MAX_TRACKS      1024U
#define LIBRARY_PATH_POOL_BYTES (252U * 1024U)
#define LIBRARY_MAX_DEPTH       16U

typedef enum {
    LIBRARY_IDLE,
    LIBRARY_SCANNING,
    LIBRARY_READY,
    LIBRARY_EMPTY,
    LIBRARY_LIMIT,
    LIBRARY_ERROR
} LibraryStatus;

typedef struct {
    LibraryStatus status;
    uint32_t count;
    uint32_t error;
    uint32_t pool_used;
    uint32_t path_offsets[LIBRARY_MAX_TRACKS];
    char path_pool[LIBRARY_PATH_POOL_BYTES];
} LibraryIndex;

static inline const char *library_track_path(const LibraryIndex *index, uint32_t row)
{
    uint32_t offset;
    if (index == NULL || row >= index->count || row >= LIBRARY_MAX_TRACKS ||
        index->pool_used > LIBRARY_PATH_POOL_BYTES) {
        return NULL;
    }
    offset = index->path_offsets[row];
    if (offset >= index->pool_used) {
        return NULL;
    }
    return &index->path_pool[offset];
}

static inline bool library_append_path(LibraryIndex *index, const char *path)
{
    size_t len;
    if (index == NULL || path == NULL ||
        index->count >= LIBRARY_MAX_TRACKS ||
        index->pool_used > LIBRARY_PATH_POOL_BYTES) {
        return false;
    }
    len = strlen(path);
    if (len >= PLAYER_PATH_CAPACITY ||
        len + 1U > (size_t)(LIBRARY_PATH_POOL_BYTES - index->pool_used)) {
        return false;
    }
    index->path_offsets[index->count++] = index->pool_used;
    memcpy(index->path_pool + index->pool_used, path, len + 1U);
    index->pool_used += (uint32_t)(len + 1U);
    return true;
}

LibraryStatus library_scan(LibraryIndex *index, const char *root,
                           void (*yield)(void *), void *context);

#endif
