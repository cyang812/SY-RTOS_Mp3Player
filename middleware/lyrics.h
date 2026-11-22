#ifndef LYRICS_H
#define LYRICS_H

#include <stddef.h>
#include <stdint.h>

#define LYRICS_MAX_BYTES 65536U
#define LYRICS_MAX_LINES 256U

typedef enum {
    LYRICS_OK,
    LYRICS_EMPTY,
    LYRICS_INVALID,
    LYRICS_LIMIT,
    LYRICS_IO
} LyricsResult;

typedef struct {
    uint32_t milliseconds;
    uint32_t offset;
} LyricLine;

typedef struct {
    uint32_t count;
    LyricLine lines[LYRICS_MAX_LINES];
    char text[LYRICS_MAX_BYTES];
} Lyrics;

LyricsResult lyrics_parse(const char *source, size_t bytes, Lyrics *lyrics);
int32_t lyrics_current(const Lyrics *lyrics, uint64_t sample_frames, uint32_t sample_rate);

#endif
