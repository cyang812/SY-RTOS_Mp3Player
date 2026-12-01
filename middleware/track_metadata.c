#include "track_metadata.h"
#include <assert.h>
#include <stdbool.h>
#include <string.h>
#include "filesystem_path.h"
#include "id3_skip.h"
#include "track_reader.h"
#include "player_config.h"

static TCHAR native_path[PLAYER_PATH_CAPACITY];
static char lyrics_path[PLAYER_PATH_CAPACITY];
#ifdef __ICCARM__
#pragma location = ".sdram"
__no_init
#endif
static char lyrics_input[LYRICS_MAX_BYTES + 1U];

static uint32_t big32(const uint8_t *data)
{
    return ((uint32_t)data[0] << 24) | ((uint32_t)data[1] << 16) |
           ((uint32_t)data[2] << 8) | data[3];
}

static bool syncsafe(const uint8_t *data, uint32_t *value)
{
    if (((data[0] | data[1] | data[2] | data[3]) & 0x80U) != 0) {
        return false;
    }
    *value = ((uint32_t)data[0] << 21) | ((uint32_t)data[1] << 14) |
             ((uint32_t)data[2] << 7) | data[3];
    return true;
}

static MetadataResult read_at(FIL *file, uint32_t offset, uint8_t *data,
                              uint32_t bytes, TrackMetadata *metadata)
{
    FRESULT result;
    uint32_t used = 0;
    if (offset > f_size(file) || bytes > f_size(file) - offset) {
        return METADATA_INVALID;
    }
    result = f_lseek(file, (FSIZE_t)offset);
    if (result != FR_OK) {
        metadata->fs_error = (uint32_t)result;
        return METADATA_IO;
    }
    while (used < bytes) {
        UINT got = 0;
        result = f_read(file, data + used, bytes - used, &got);
        if (result != FR_OK) {
            metadata->fs_error = (uint32_t)result;
            return METADATA_IO;
        }
        if (got == 0 || got > bytes - used) {
            return METADATA_INVALID;
        }
        used += got;
    }
    return METADATA_READY;
}

static MetadataResult image_dimensions(TrackMetadata *metadata)
{
    const uint8_t *data = metadata->picture;
    uint32_t bytes = metadata->picture_bytes;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t maximum = metadata->picture_format == METADATA_JPEG ?
                       METADATA_JPEG_MAX_SIZE : METADATA_IMAGE_MAX_SIZE;
    if (metadata->picture_format == METADATA_PNG) {
        if (bytes < 29 || memcmp(data, "\x89PNG\r\n\x1A\n", 8) != 0 ||
            memcmp(data + 12, "IHDR", 4) != 0) {
            return METADATA_INVALID;
        }
        width = big32(data + 16);
        height = big32(data + 20);
        if (data[24] > 8) {
            return METADATA_UNSUPPORTED;
        }
    } else {
        uint32_t position = 2;
        if (bytes < 4 || data[0] != 0xFF || data[1] != 0xD8) {
            return METADATA_INVALID;
        }
        while (position + 4U <= bytes) {
            uint8_t marker;
            uint32_t length;
            if (data[position++] != 0xFF) {
                return METADATA_INVALID;
            }
            while (position < bytes && data[position] == 0xFF) {
                position++;
            }
            if (position + 3U > bytes) {
                return METADATA_INVALID;
            }
            marker = data[position++];
            length = ((uint32_t)data[position] << 8) | data[position + 1U];
            if (length < 2 || length > bytes - position) {
                return METADATA_INVALID;
            }
            if (marker == 0xC2) {
                return METADATA_UNSUPPORTED;
            }
            if (marker == 0xC0) {
                if (length < 8 || data[position + 2U] != 8) {
                    return METADATA_INVALID;
                }
                height = ((uint32_t)data[position + 3U] << 8) | data[position + 4U];
                width = ((uint32_t)data[position + 5U] << 8) | data[position + 6U];
                break;
            }
            position += length;
        }
    }
    if (width == 0 || height == 0) {
        return METADATA_INVALID;
    }
    if (width > maximum || height > maximum) {
        return METADATA_LIMIT;
    }
    metadata->picture_width = (uint16_t)width;
    metadata->picture_height = (uint16_t)height;
    return METADATA_READY;
}

static MetadataResult picture_frame(FIL *file, uint32_t offset, uint32_t bytes,
                                    TrackMetadata *metadata)
{
    uint8_t prefix[512];
    uint32_t prefix_bytes = bytes < sizeof prefix ? bytes : (uint32_t)sizeof prefix;
    uint32_t position = 1;
    uint8_t type;
    MetadataImage format;
    MetadataResult result = read_at(file, offset, prefix, prefix_bytes, metadata);
    if (result != METADATA_READY) {
        return result;
    }
    while (position < prefix_bytes && prefix[position] != 0) {
        position++;
    }
    if (position + 2U >= prefix_bytes) {
        return METADATA_UNSUPPORTED;
    }
    format = position == 10 && memcmp(prefix + 1, "image/png", 9) == 0 ? METADATA_PNG :
             position == 11 && memcmp(prefix + 1, "image/jpeg", 10) == 0 ? METADATA_JPEG :
             METADATA_NO_IMAGE;
    if (format == METADATA_NO_IMAGE || prefix[0] > 3) {
        return METADATA_UNSUPPORTED;
    }
    type = prefix[++position];
    position++;
    if (prefix[0] == 0 || prefix[0] == 3) {
        while (position < prefix_bytes && prefix[position] != 0) {
            position++;
        }
        position++;
    } else {
        while (position + 1U < prefix_bytes && (prefix[position] != 0 || prefix[position + 1U] != 0)) {
            position += 2;
        }
        position += 2;
    }
    if (position > prefix_bytes || position >= bytes) {
        return METADATA_UNSUPPORTED;
    }
    if (metadata->picture_result == METADATA_READY &&
        (metadata->picture_type == 3 || type != 3)) {
        return METADATA_READY;
    }
    if (bytes - position > sizeof metadata->picture) {
        return METADATA_LIMIT;
    }
    result = read_at(file, offset + position, metadata->picture, bytes - position, metadata);
    if (result != METADATA_READY) {
        return result;
    }
    metadata->picture_bytes = bytes - position;
    metadata->picture_format = format;
    metadata->picture_type = type;
    return image_dimensions(metadata);
}

static uint32_t little32(const uint8_t *data)
{
    return (uint32_t)data[0] | ((uint32_t)data[1] << 8) |
           ((uint32_t)data[2] << 16) | ((uint32_t)data[3] << 24);
}

static void id3_artwork(FIL *file, uint32_t base, uint32_t region_size,
                        TrackMetadata *metadata)
{
    uint8_t header[10];
    uint32_t bytes = region_size < sizeof header ? region_size : (uint32_t)sizeof header;
    uint32_t audio_offset;
    uint32_t position;
    uint32_t end;
    MetadataResult result = read_at(file, base, header, bytes, metadata);
    if (result != METADATA_READY) {
        metadata->picture_result = result;
        return;
    }
    if (bytes < 3 || memcmp(header, "ID3", 3) != 0) {
        return;
    }
    if (id3_audio_offset(header, bytes, region_size, &audio_offset) != ID3_SKIP_OK) {
        metadata->picture_result = METADATA_INVALID;
        return;
    }
    if ((header[5] & 0xC0U) != 0) {
        metadata->picture_result = METADATA_UNSUPPORTED;
        return;
    }
    position = base + 10U;
    end = base + audio_offset - ((header[5] & 0x10U) != 0 ? 10U : 0U);
    while (position <= end && end - position >= 10U) {
        uint8_t frame[10];
        uint32_t length;
        result = read_at(file, position, frame, sizeof frame, metadata);
        if (result != METADATA_READY) {
            metadata->picture_result = result;
            break;
        }
        if (frame[0] == 0) {
            break;
        }
        if (header[3] == 4) {
            if (!syncsafe(frame + 4, &length)) {
                metadata->picture_result = METADATA_INVALID;
                break;
            }
        } else {
            length = big32(frame + 4);
        }
        position += 10U;
        if (length > end - position || length == 0) {
            metadata->picture_result = METADATA_INVALID;
            break;
        }
        if (memcmp(frame, "APIC", 4) == 0) {
            result = frame[9] != 0 ? METADATA_UNSUPPORTED : picture_frame(file, position, length, metadata);
            if (result != METADATA_READY || metadata->picture_result != METADATA_READY) {
                metadata->picture_result = result;
            }
            if (result == METADATA_IO || (result == METADATA_READY && metadata->picture_type == 3)) {
                break;
            }
        }
        position += length;
    }
    if (metadata->picture_result != METADATA_READY) {
        metadata->picture_bytes = 0;
    }
}

static MetadataResult flac_picture_block(FIL *file, uint32_t offset, uint32_t length,
                                         TrackMetadata *metadata)
{
    uint8_t head[8];
    uint8_t mime[16];
    uint8_t tail[20];
    uint32_t pic_type;
    uint32_t mime_len;
    uint32_t desc_len;
    uint32_t data_len;
    uint32_t pos = offset;
    uint32_t end = offset + length;
    MetadataImage format;
    MetadataResult result;
    if (length < 32U) {
        return METADATA_INVALID;
    }
    result = read_at(file, pos, head, sizeof head, metadata);
    if (result != METADATA_READY) {
        return result;
    }
    pic_type = big32(head);
    mime_len = big32(head + 4);
    pos += 8U;
    if (mime_len > end - pos || mime_len > sizeof mime) {
        return mime_len > end - pos ? METADATA_INVALID : METADATA_UNSUPPORTED;
    }
    result = read_at(file, pos, mime, mime_len, metadata);
    if (result != METADATA_READY) {
        return result;
    }
    pos += mime_len;
    format = mime_len == 9U && memcmp(mime, "image/png", 9) == 0 ? METADATA_PNG :
             mime_len == 10U && memcmp(mime, "image/jpeg", 10) == 0 ? METADATA_JPEG :
             METADATA_NO_IMAGE;
    if (format == METADATA_NO_IMAGE) {
        return METADATA_UNSUPPORTED;
    }
    if (end - pos < 4U) {
        return METADATA_INVALID;
    }
    result = read_at(file, pos, head, 4U, metadata);
    if (result != METADATA_READY) {
        return result;
    }
    desc_len = big32(head);
    pos += 4U;
    if (desc_len > end - pos || end - pos - desc_len < sizeof tail) {
        return METADATA_INVALID;
    }
    pos += desc_len;
    result = read_at(file, pos, tail, sizeof tail, metadata);
    if (result != METADATA_READY) {
        return result;
    }
    pos += sizeof tail;
    data_len = big32(tail + 16);
    if (data_len == 0U || data_len > end - pos) {
        return METADATA_INVALID;
    }
    if (metadata->picture_result == METADATA_READY &&
        (metadata->picture_type == 3 || pic_type != 3U)) {
        return METADATA_READY;
    }
    if (data_len > sizeof metadata->picture) {
        return METADATA_LIMIT;
    }
    result = read_at(file, pos, metadata->picture, data_len, metadata);
    if (result != METADATA_READY) {
        return result;
    }
    metadata->picture_bytes = data_len;
    metadata->picture_format = format;
    metadata->picture_type = pic_type <= 255U ? (uint8_t)pic_type : 0U;
    return image_dimensions(metadata);
}

static void flac_artwork(FIL *file, uint32_t base, TrackMetadata *metadata)
{
    uint32_t size = (uint32_t)f_size(file);
    uint32_t pos = base + 4U;
    while (pos <= size && size - pos >= 4U) {
        uint8_t hdr[4];
        bool is_last;
        uint8_t block_type;
        uint32_t block_len;
        MetadataResult result = read_at(file, pos, hdr, sizeof hdr, metadata);
        if (result != METADATA_READY) {
            metadata->picture_result = result;
            break;
        }
        is_last = (hdr[0] & 0x80U) != 0U;
        block_type = (uint8_t)(hdr[0] & 0x7FU);
        block_len = ((uint32_t)hdr[1] << 16) | ((uint32_t)hdr[2] << 8) | hdr[3];
        pos += 4U;
        if (block_len > size - pos) {
            metadata->picture_result = METADATA_INVALID;
            break;
        }
        if (block_type == 6U) {
            result = flac_picture_block(file, pos, block_len, metadata);
            if (result != METADATA_READY || metadata->picture_result != METADATA_READY) {
                metadata->picture_result = result;
            }
            if (result == METADATA_IO || (result == METADATA_READY && metadata->picture_type == 3)) {
                break;
            }
        }
        pos += block_len;
        if (is_last) {
            break;
        }
    }
    if (metadata->picture_result != METADATA_READY) {
        metadata->picture_bytes = 0;
    }
}

static void chunked_id3_artwork(FIL *file, bool big_endian_sizes, TrackMetadata *metadata)
{
    uint32_t size = (uint32_t)f_size(file);
    uint32_t pos = 12U;
    while (pos <= size && size - pos >= 8U) {
        uint8_t hdr[8];
        uint32_t chunk_len;
        uint32_t advance;
        MetadataResult result = read_at(file, pos, hdr, sizeof hdr, metadata);
        if (result != METADATA_READY) {
            metadata->picture_result = result;
            return;
        }
        chunk_len = big_endian_sizes ? big32(hdr + 4) : little32(hdr + 4);
        pos += 8U;
        if (chunk_len > size - pos) {
            return;
        }
        if (memcmp(hdr, "id3 ", 4) == 0 || memcmp(hdr, "ID3 ", 4) == 0) {
            id3_artwork(file, pos, chunk_len, metadata);
            return;
        }
        advance = chunk_len + (chunk_len & 1U);
        if (advance < chunk_len || advance > size - pos) {
            return;
        }
        pos += advance;
    }
}

static void artwork(FIL *file, TrackMetadata *metadata)
{
    uint8_t header[12];
    uint32_t file_size = (uint32_t)f_size(file);
    uint32_t bytes = file_size < sizeof header ? file_size : (uint32_t)sizeof header;
    MetadataResult result = read_at(file, 0, header, bytes, metadata);
    if (result != METADATA_READY) {
        metadata->picture_result = result;
        return;
    }
    if (bytes >= 3U && memcmp(header, "ID3", 3) == 0) {
        id3_artwork(file, 0, file_size, metadata);
        return;
    }
    if (bytes >= 4U && memcmp(header, "fLaC", 4) == 0) {
        flac_artwork(file, 0, metadata);
        return;
    }
    if (bytes >= 12U && memcmp(header, "RIFF", 4) == 0 && memcmp(header + 8, "WAVE", 4) == 0) {
        chunked_id3_artwork(file, false, metadata);
        return;
    }
    if (bytes >= 12U && memcmp(header, "FORM", 4) == 0 &&
        (memcmp(header + 8, "AIFF", 4) == 0 || memcmp(header + 8, "AIFC", 4) == 0)) {
        chunked_id3_artwork(file, true, metadata);
    }
}

void metadata_load(const char *path, TrackMetadata *metadata)
{
    FIL file;
    FRESULT result;
    MetadataResult read_result;
    uint32_t bytes;
    const char *extension;
    const char *separator;
    size_t length;
    assert(metadata != NULL);
    memset(metadata, 0, sizeof *metadata);
    metadata->lyrics_result = LYRICS_EMPTY;
    if (path == NULL || filesystem_path_encode(path, native_path, PLAYER_PATH_CAPACITY) != TEXT_OK) {
        metadata->picture_result = METADATA_INVALID;
        metadata->lyrics_result = LYRICS_INVALID;
        return;
    }
    if (track_mount() != TRACK_OK) {
        metadata->picture_result = METADATA_IO;
        metadata->lyrics_result = LYRICS_IO;
        metadata->fs_error = track_last_error();
        return;
    }
    result = f_open(&file, native_path, FA_READ);
    if (result == FR_OK) {
        artwork(&file, metadata);
        result = f_close(&file);
    }
    if (result != FR_OK) {
        metadata->picture_result = METADATA_IO;
        metadata->fs_error = (uint32_t)result;
    }
    extension = strrchr(path, '.');
    separator = strrchr(path, '/');
    if (extension == NULL || (separator != NULL && extension < separator)) {
        metadata->lyrics_result = LYRICS_INVALID;
        return;
    }
    length = (size_t)(extension - path);
    if (length + 5U > sizeof lyrics_path) {
        metadata->lyrics_result = LYRICS_LIMIT;
        return;
    }
    memcpy(lyrics_path, path, length);
    memcpy(lyrics_path + length, ".lrc", 5);
    if (filesystem_path_encode(lyrics_path, native_path, PLAYER_PATH_CAPACITY) != TEXT_OK) {
        metadata->lyrics_result = LYRICS_INVALID;
        return;
    }
    result = f_open(&file, native_path, FA_READ);
    if (result == FR_NO_FILE || result == FR_NO_PATH) {
        return;
    }
    if (result != FR_OK) {
        metadata->lyrics_result = LYRICS_IO;
        metadata->fs_error = (uint32_t)result;
        return;
    }
    if (f_size(&file) > LYRICS_MAX_BYTES) {
        metadata->lyrics_result = LYRICS_LIMIT;
    } else {
        bytes = (uint32_t)f_size(&file);
        read_result = read_at(&file, 0, (uint8_t *)lyrics_input, bytes, metadata);
        metadata->lyrics_result = read_result == METADATA_READY ?
                                  lyrics_parse(lyrics_input, bytes, &metadata->lyrics) :
                                  read_result == METADATA_IO ? LYRICS_IO : LYRICS_INVALID;
    }
    result = f_close(&file);
    if (result != FR_OK) {
        metadata->lyrics_result = LYRICS_IO;
        metadata->fs_error = (uint32_t)result;
    }
}
