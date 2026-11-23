#ifndef LIBRARY_H
#define LIBRARY_H

#include <stddef.h>
#include <stdint.h>
#include "player_config.h"

#define LIBRARY_MAX_TRACKS 256U
#define LIBRARY_MAX_DEPTH 16U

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
    char paths[LIBRARY_MAX_TRACKS][PLAYER_PATH_CAPACITY];
} LibraryIndex;

LibraryStatus library_scan(LibraryIndex *index, const char *root,
                           void (*yield)(void *), void *context);

#endif
