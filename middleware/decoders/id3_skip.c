#include "id3_skip.h"
#include <assert.h>
#include <string.h>

Id3SkipResult id3_audio_offset(const uint8_t *header, size_t available,
                             uint32_t file_size, uint32_t *offset)
{
    uint32_t size;
    unsigned int index;
    uint8_t reserved;

    assert(offset != NULL && (header != NULL || available == 0));
    if (available > file_size) {
        return ID3_SKIP_INVALID;
    }
    if (available < 3) {
        if (file_size >= 3) {
            return ID3_SKIP_NEED_MORE;
        }
        *offset = 0;
        return ID3_SKIP_OK;
    }
    if (memcmp(header, "ID3", 3) != 0) {
        *offset = 0;
        return ID3_SKIP_OK;
    }
    if (available < 10) {
        return file_size < 10 ? ID3_SKIP_INVALID : ID3_SKIP_NEED_MORE;
    }
    if (header[3] != 3 && header[3] != 4) {
        return ID3_SKIP_UNSUPPORTED;
    }
    reserved = header[3] == 3 ? 0x1FU : 0x0FU;
    if (header[4] == 0xFF || (header[5] & reserved) != 0) {
        return ID3_SKIP_INVALID;
    }
    size = 0;
    for (index = 6; index < 10; ++index) {
        if ((header[index] & 0x80U) != 0) {
            return ID3_SKIP_INVALID;
        }
        size = (size << 7) | header[index];
    }
    size += 10;
    if (header[3] == 4 && (header[5] & 0x10U) != 0) {
        size += 10;
    }
    if (size > file_size) {
        return ID3_SKIP_INVALID;
    }
    *offset = size;
    return ID3_SKIP_OK;
}
