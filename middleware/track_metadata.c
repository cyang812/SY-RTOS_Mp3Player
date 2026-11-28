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
        track_note_fs_error((uint32_t)result);
        metadata->fs_error = (uint32_t)result;
        return METADATA_IO;
    }
    while (used < bytes) {
        UINT got = 0;
        result = f_read(file, data + used, bytes - used, &got);
        if (result != FR_OK) {
            track_note_fs_error((uint32_t)result);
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

static bool mime_equals_ci(const uint8_t *mime, size_t len, const char *expected)
{
    size_t i;
    for (i = 0; i < len; ++i) {
        uint8_t ch = mime[i];
        if (ch >= 'A' && ch <= 'Z') {
            ch = (uint8_t)(ch - 'A' + 'a');
        }
        if (expected[i] == '\0' || ch != (uint8_t)expected[i]) {
            return false;
        }
    }
    return expected[len] == '\0';
}

static bool supported_image_mime(const uint8_t *mime, size_t len)
{
    return len == 0U ||
           mime_equals_ci(mime, len, "image/jpeg") ||
           mime_equals_ci(mime, len, "image/jpg") ||
           mime_equals_ci(mime, len, "image/pjpeg") ||
           mime_equals_ci(mime, len, "image/png") ||
           mime_equals_ci(mime, len, "image/x-png") ||
           mime_equals_ci(mime, len, "jpeg") ||
           mime_equals_ci(mime, len, "jpg") ||
           mime_equals_ci(mime, len, "png");
}

static MetadataResult image_dimensions(TrackMetadata *metadata)
{
    const uint8_t *data = metadata->picture;
    uint32_t bytes = metadata->picture_bytes;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t maximum;
    if (bytes >= 8U && memcmp(data, "\x89PNG\r\n\x1A\n", 8) == 0) {
        if (bytes < 29 || memcmp(data + 12, "IHDR", 4) != 0) {
            return METADATA_INVALID;
        }
        metadata->picture_format = METADATA_PNG;
        maximum = METADATA_PNG_MAX_SIZE;
        width = big32(data + 16);
        height = big32(data + 20);
        if (data[24] > 8) {
            return METADATA_UNSUPPORTED;
        }
    } else if (bytes >= 4U && data[0] == 0xFF && data[1] == 0xD8) {
        uint32_t position = 2;
        metadata->picture_format = METADATA_JPEG;
        maximum = METADATA_JPEG_MAX_SIZE;
        while (position + 2U <= bytes) {
            uint8_t marker;
            uint32_t length;
            if (data[position++] != 0xFF) {
                return METADATA_INVALID;
            }
            while (position < bytes && data[position] == 0xFF) {
                position++;
            }
            if (position >= bytes) {
                return METADATA_INVALID;
            }
            marker = data[position++];
            if (marker == 0x01U || (marker >= 0xD0U && marker <= 0xD8U)) {
                continue;
            }
            if (marker == 0xD9U || marker == 0xDAU || position + 2U > bytes) {
                break;
            }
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
    } else {
        return METADATA_INVALID;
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
                                    TrackMetadata *metadata, bool *touched_picture)
{
    uint8_t prefix[512];
    uint32_t prefix_bytes = bytes < sizeof prefix ? bytes : (uint32_t)sizeof prefix;
    uint32_t position = 1;
    uint8_t type;
    MetadataResult result = read_at(file, offset, prefix, prefix_bytes, metadata);
    *touched_picture = false;
    if (result != METADATA_READY) {
        return result;
    }
    while (position < prefix_bytes && prefix[position] != 0) {
        position++;
    }
    if (position + 2U >= prefix_bytes) {
        return METADATA_UNSUPPORTED;
    }
    if (prefix[0] > 3 || !supported_image_mime(prefix + 1U, position - 1U)) {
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
    *touched_picture = true;
    result = read_at(file, offset + position, metadata->picture, bytes - position, metadata);
    if (result != METADATA_READY) {
        return result;
    }
    metadata->picture_bytes = bytes - position;
    metadata->picture_type = type;
    return image_dimensions(metadata);
}

static void artwork(FIL *file, TrackMetadata *metadata)
{
    uint8_t header[10];
    uint32_t bytes = f_size(file) < sizeof header ? (uint32_t)f_size(file) : (uint32_t)sizeof header;
    uint32_t audio_offset;
    uint32_t position = 10;
    uint32_t end;
    MetadataResult result = read_at(file, 0, header, bytes, metadata);
    if (result != METADATA_READY) {
        metadata->picture_result = result;
        return;
    }
    if (bytes < 3 || memcmp(header, "ID3", 3) != 0) {
        return;
    }
    if (id3_audio_offset(header, bytes, (uint32_t)f_size(file), &audio_offset) != ID3_SKIP_OK) {
        metadata->picture_result = METADATA_INVALID;
        return;
    }
    if ((header[5] & 0xC0U) != 0) {
        metadata->picture_result = METADATA_UNSUPPORTED;
        return;
    }
    end = audio_offset - ((header[5] & 0x10U) != 0 ? 10U : 0U);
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
            bool touched = false;
            uint32_t apic_offset = position;
            uint32_t apic_length = length;
            if (header[3] == 4 && (frame[9] & ~0x01U) == 0U && (frame[9] & 0x01U) != 0U) {
                uint8_t dli[4];
                uint32_t dli_len;
                result = length <= 4U ? METADATA_INVALID :
                         read_at(file, position, dli, sizeof dli, metadata);
                if (result == METADATA_READY && !syncsafe(dli, &dli_len)) {
                    result = METADATA_INVALID;
                }
                if (result == METADATA_READY) {
                    apic_offset += 4U;
                    apic_length -= 4U;
                    result = picture_frame(file, apic_offset, apic_length, metadata, &touched);
                }
            } else {
                result = frame[9] != 0 ? METADATA_UNSUPPORTED :
                         picture_frame(file, apic_offset, apic_length, metadata, &touched);
            }
            if (result == METADATA_READY || metadata->picture_result != METADATA_READY ||
                touched || result == METADATA_IO) {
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
        metadata->picture_format = METADATA_NO_IMAGE;
        metadata->picture_width = 0;
        metadata->picture_height = 0;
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
    if (track_ensure_mounted() != TRACK_OK) {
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
        track_note_fs_error((uint32_t)result);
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
    if (result != FR_OK) {
        track_note_fs_error((uint32_t)result);
        if (result != FR_NO_FILE && result != FR_NO_PATH) {
            metadata->lyrics_result = LYRICS_IO;
            metadata->fs_error = (uint32_t)result;
        }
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
        track_note_fs_error((uint32_t)result);
        metadata->lyrics_result = LYRICS_IO;
        metadata->fs_error = (uint32_t)result;
    }
}
