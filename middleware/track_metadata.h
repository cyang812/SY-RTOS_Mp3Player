#ifndef TRACK_METADATA_H
#define TRACK_METADATA_H

#include <stdint.h>
#include "lyrics.h"

#define METADATA_PICTURE_CAPACITY (1280U * 1024U)
#define METADATA_IMAGE_MAX_SIZE 512U
#define METADATA_PNG_MAX_SIZE 672U
#define METADATA_JPEG_MAX_SIZE 2048U
#define METADATA_TEXT_CAPACITY 128U

typedef enum {
    METADATA_NONE,
    METADATA_READY,
    METADATA_LIMIT,
    METADATA_UNSUPPORTED,
    METADATA_INVALID,
    METADATA_IO
} MetadataResult;

typedef enum {
    METADATA_NO_IMAGE,
    METADATA_JPEG,
    METADATA_PNG
} MetadataImage;

typedef struct {
    MetadataResult picture_result;
    MetadataImage picture_format;
    LyricsResult lyrics_result;
    uint32_t fs_error;
    uint32_t picture_bytes;
    uint16_t picture_width;
    uint16_t picture_height;
    uint8_t picture_type;
    char title[METADATA_TEXT_CAPACITY];
    char artist[METADATA_TEXT_CAPACITY];
    char album[METADATA_TEXT_CAPACITY];
    uint8_t picture[METADATA_PICTURE_CAPACITY];
    Lyrics lyrics;
} TrackMetadata;

/* Sole filesystem owner, before audio streaming; missing visuals are nonfatal. */
void metadata_load(const char *path, TrackMetadata *metadata);

#endif
