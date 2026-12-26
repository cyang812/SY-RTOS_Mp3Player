#ifndef ID3_SKIP_H
#define ID3_SKIP_H

#include <stddef.h>
#include <stdint.h>

typedef enum {
    ID3_SKIP_OK,
    ID3_SKIP_NEED_MORE,
    ID3_SKIP_INVALID,
    ID3_SKIP_UNSUPPORTED
} Id3SkipResult;

Id3SkipResult id3_audio_offset(const uint8_t *header, size_t available,
                             uint32_t file_size, uint32_t *offset);

#endif
