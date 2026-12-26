#include "track_metadata.h"
#include <assert.h>
#include <stdbool.h>
#include <string.h>
#include "filesystem_path.h"
#include "id3_skip.h"
#include "text_encoding.h"
#include "track_reader.h"
#include "player_config.h"

#define METADATA_YIELD_CHUNK 4096U

static TCHAR native_path[PLAYER_PATH_CAPACITY];
static char lyrics_path[PLAYER_PATH_CAPACITY];
static MetadataYield active_yield;
static void *active_yield_context;
static bool metadata_aborted;
#ifdef __ICCARM__
#pragma location = ".sdram"
__no_init
#endif
static char lyrics_input[LYRICS_MAX_BYTES + 1U];

static bool yield_metadata(void)
{
    if (metadata_aborted) {
        return false;
    }
    if (active_yield != NULL && !active_yield(active_yield_context)) {
        metadata_aborted = true;
        return false;
    }
    return true;
}

static uint32_t big32(const uint8_t *data)
{
    return ((uint32_t)data[0] << 24) | ((uint32_t)data[1] << 16) |
           ((uint32_t)data[2] << 8) | data[3];
}

static uint32_t little32(const uint8_t *data)
{
    return (uint32_t)data[0] | ((uint32_t)data[1] << 8) |
           ((uint32_t)data[2] << 16) | ((uint32_t)data[3] << 24);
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
    uint32_t since_yield = 0;
    if (!yield_metadata()) {
        return METADATA_INVALID;
    }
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
        UINT want = (UINT)(bytes - used);
        if (active_yield != NULL) {
            uint32_t slice_left = METADATA_YIELD_CHUNK - since_yield;
            if (want > slice_left) {
                want = (UINT)slice_left;
            }
        }
        result = f_read(file, data + used, want, &got);
        if (result != FR_OK) {
            track_note_fs_error((uint32_t)result);
            metadata->fs_error = (uint32_t)result;
            return METADATA_IO;
        }
        if (got == 0 || got > want) {
            return METADATA_INVALID;
        }
        used += got;
        if (active_yield != NULL && used < bytes) {
            since_yield += got;
            if (since_yield >= METADATA_YIELD_CHUNK) {
                since_yield = 0U;
                if (!yield_metadata()) {
                    return METADATA_INVALID;
                }
            }
        }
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

static size_t encode_utf8(uint32_t cp, char out[4])
{
    if (cp < 0x80U) {
        out[0] = (char)cp;
        return 1U;
    }
    if (cp < 0x800U) {
        out[0] = (char)(0xC0U | (cp >> 6));
        out[1] = (char)(0x80U | (cp & 0x3FU));
        return 2U;
    }
    if (cp < 0x10000U) {
        out[0] = (char)(0xE0U | (cp >> 12));
        out[1] = (char)(0x80U | ((cp >> 6) & 0x3FU));
        out[2] = (char)(0x80U | (cp & 0x3FU));
        return 3U;
    }
    out[0] = (char)(0xF0U | (cp >> 18));
    out[1] = (char)(0x80U | ((cp >> 12) & 0x3FU));
    out[2] = (char)(0x80U | ((cp >> 6) & 0x3FU));
    out[3] = (char)(0x80U | (cp & 0x3FU));
    return 4U;
}

static bool next_id3_codepoint(uint8_t enc, bool big_endian,
                               const uint8_t *src, size_t len,
                               size_t *consumed, uint32_t *codepoint)
{
    if (len == 0U) {
        *consumed = 0U;
        return false;
    }
    if (enc == 0U) {
        *consumed = 1U;
        *codepoint = src[0];
        return true;
    }
    if (enc == 1U || enc == 2U) {
        uint16_t units[3];
        char utf8[5];
        if (len < 2U) {
            *consumed = 0U;
            return false;
        }
        units[0] = big_endian ?
                   (uint16_t)(((uint16_t)src[0] << 8) | src[1]) :
                   (uint16_t)(((uint16_t)src[1] << 8) | src[0]);
        if (units[0] == 0U) {
            *consumed = 2U;
            *codepoint = 0U;
            return true;
        }
        if (units[0] >= 0xD800U && units[0] <= 0xDBFFU) {
            if (len < 4U) {
                *consumed = 0U;
                return false;
            }
            units[1] = big_endian ?
                       (uint16_t)(((uint16_t)src[2] << 8) | src[3]) :
                       (uint16_t)(((uint16_t)src[3] << 8) | src[2]);
            units[2] = 0U;
            if (text_utf16_to_utf8(units, utf8, sizeof utf8) != TEXT_OK) {
                *consumed = 2U;
                return false;
            }
            *consumed = 4U;
            *codepoint = 0x10000U + (((uint32_t)(units[0] - 0xD800U)) << 10) +
                         (uint32_t)(units[1] - 0xDC00U);
            return true;
        }
        units[1] = 0U;
        if (text_utf16_to_utf8(units, utf8, sizeof utf8) != TEXT_OK) {
            *consumed = 2U;
            return false;
        }
        *consumed = 2U;
        *codepoint = units[0];
        return true;
    }
    {
        uint8_t first = src[0];
        size_t width;
        if (first < 0x80U) {
            *consumed = 1U;
            *codepoint = first;
            return true;
        }
        width = (first >= 0xC2U && first <= 0xDFU) ? 2U :
                (first >= 0xE0U && first <= 0xEFU) ? 3U :
                (first >= 0xF0U && first <= 0xF4U) ? 4U : 0U;
        if (width == 0U) {
            *consumed = 1U;
            return false;
        }
        if (len < width) {
            *consumed = 0U;
            return false;
        }
        if (!text_utf8_valid((const char *)src, width)) {
            *consumed = 1U;
            return false;
        }
        if (width == 2U) {
            *codepoint = (((uint32_t)(first & 0x1FU)) << 6) | (uint32_t)(src[1] & 0x3FU);
        } else if (width == 3U) {
            *codepoint = (((uint32_t)(first & 0x0FU)) << 12) |
                         (((uint32_t)(src[1] & 0x3FU)) << 6) |
                         (uint32_t)(src[2] & 0x3FU);
        } else {
            *codepoint = (((uint32_t)(first & 0x07U)) << 18) |
                         (((uint32_t)(src[1] & 0x3FU)) << 12) |
                         (((uint32_t)(src[2] & 0x3FU)) << 6) |
                         (uint32_t)(src[3] & 0x3FU);
        }
        *consumed = width;
        return true;
    }
}

static void decode_id3_text(const uint8_t *payload, uint32_t bytes, char *out, size_t capacity)
{
    uint8_t enc;
    bool big_endian = false;
    size_t pos = 1U;
    size_t written = 0U;
    bool pending_space = false;

    if (out == NULL || capacity == 0U) {
        return;
    }
    out[0] = '\0';
    if (payload == NULL || bytes <= 1U) {
        return;
    }
    enc = payload[0];
    if (enc > 3U) {
        return;
    }
    if (enc == 1U) {
        if ((size_t)bytes - pos >= 2U) {
            if (payload[pos] == 0xFFU && payload[pos + 1U] == 0xFEU) {
                big_endian = false;
                pos += 2U;
            } else if (payload[pos] == 0xFEU && payload[pos + 1U] == 0xFFU) {
                big_endian = true;
                pos += 2U;
            }
        }
    } else if (enc == 2U) {
        big_endian = true;
    }

    while (pos < (size_t)bytes) {
        size_t consumed = 0U;
        uint32_t cp = 0U;
        char utf8[4];
        size_t utf8_len;
        size_t space_len;

        if (!next_id3_codepoint(enc, big_endian, payload + pos, (size_t)bytes - pos,
                                &consumed, &cp)) {
            if (consumed != 0U) {
                written = 0U;
            }
            break;
        }
        pos += consumed;
        if (cp == 0xFEFFU) {
            continue;
        }
        if (cp == 0U || cp == ' ' || cp == '\t' || cp == '\r' || cp == '\n') {
            if (written > 0U) {
                pending_space = true;
            }
            if (cp == 0U && enc == 1U && (size_t)bytes - pos >= 2U) {
                if (payload[pos] == 0xFFU && payload[pos + 1U] == 0xFEU) {
                    big_endian = false;
                    pos += 2U;
                } else if (payload[pos] == 0xFEU && payload[pos + 1U] == 0xFFU) {
                    big_endian = true;
                    pos += 2U;
                }
            }
            continue;
        }
        utf8_len = encode_utf8(cp, utf8);
        space_len = pending_space ? 1U : 0U;
        if (written + space_len + utf8_len > capacity - 1U) {
            break;
        }
        if (pending_space) {
            out[written++] = ' ';
            pending_space = false;
        }
        memcpy(out + written, utf8, utf8_len);
        written += utf8_len;
    }
    out[written] = '\0';
    assert(text_utf8_valid(out, written));
}

static MetadataResult text_frame(FIL *file, uint32_t offset, uint32_t bytes,
                                 char *target, size_t capacity, TrackMetadata *metadata)
{
    uint8_t raw[512];
    uint32_t read_len;
    MetadataResult result;

    if (target[0] != '\0') {
        return METADATA_READY;
    }
    read_len = bytes < sizeof raw ? bytes : (uint32_t)sizeof raw;
    result = read_at(file, offset, raw, read_len, metadata);
    if (result != METADATA_READY) {
        return result;
    }
    decode_id3_text(raw, read_len, target, capacity);
    return METADATA_READY;
}

static MetadataResult uslt_frame(FIL *file, uint32_t offset, uint32_t bytes,
                                 TrackMetadata *metadata)
{
    uint8_t buf[512];
    uint32_t first_bytes;
    uint32_t desc_pos = 4U;
    uint8_t enc;
    bool big_endian = false;
    uint32_t cur_offset;
    uint32_t remaining_file;
    size_t avail;
    size_t idx;
    size_t written = 0U;
    bool bom_checked = false;
    bool skip_lf = false;
    MetadataResult result;
    LyricsResult lr;

    if (metadata->lyrics_result != LYRICS_EMPTY || bytes < 5U) {
        return METADATA_READY;
    }
    first_bytes = bytes < sizeof buf ? bytes : (uint32_t)sizeof buf;
    result = read_at(file, offset, buf, first_bytes, metadata);
    if (result != METADATA_READY) {
        return result;
    }
    enc = buf[0];
    if (enc > 3U) {
        return METADATA_READY;
    }
    if (enc == 0U || enc == 3U) {
        while (desc_pos < first_bytes && buf[desc_pos] != 0U) {
            desc_pos++;
        }
        if (desc_pos >= first_bytes) {
            return METADATA_READY;
        }
        desc_pos += 1U;
    } else {
        big_endian = (enc == 2U);
        if (enc == 1U && desc_pos + 2U <= first_bytes) {
            if (buf[desc_pos] == 0xFFU && buf[desc_pos + 1U] == 0xFEU) {
                big_endian = false;
                desc_pos += 2U;
            } else if (buf[desc_pos] == 0xFEU && buf[desc_pos + 1U] == 0xFFU) {
                big_endian = true;
                desc_pos += 2U;
            }
        }
        while (desc_pos + 2U <= first_bytes &&
               (buf[desc_pos] != 0U || buf[desc_pos + 1U] != 0U)) {
            desc_pos += 2U;
        }
        if (desc_pos + 2U > first_bytes) {
            return METADATA_READY;
        }
        desc_pos += 2U;
    }

    idx = desc_pos;
    avail = first_bytes;
    cur_offset = offset + first_bytes;
    remaining_file = bytes - first_bytes;

    for (;;) {
        if (avail - idx < 4U && remaining_file > 0U) {
            size_t leftover = avail - idx;
            uint32_t space = (uint32_t)(sizeof buf - leftover);
            uint32_t to_read = remaining_file < space ? remaining_file : space;
            if (leftover > 0U) {
                memmove(buf, buf + idx, leftover);
            }
            idx = 0U;
            avail = leftover;
            result = read_at(file, cur_offset, buf + avail, to_read, metadata);
            if (result != METADATA_READY) {
                return result;
            }
            cur_offset += to_read;
            remaining_file -= to_read;
            avail += to_read;
        }
        if (!bom_checked) {
            bom_checked = true;
            if (enc == 1U && avail - idx >= 2U) {
                if (buf[idx] == 0xFFU && buf[idx + 1U] == 0xFEU) {
                    big_endian = false;
                    idx += 2U;
                } else if (buf[idx] == 0xFEU && buf[idx + 1U] == 0xFFU) {
                    big_endian = true;
                    idx += 2U;
                }
            } else if (enc == 3U && avail - idx >= 3U &&
                       buf[idx] == 0xEFU && buf[idx + 1U] == 0xBBU && buf[idx + 2U] == 0xBFU) {
                idx += 3U;
            }
            continue;
        }
        if (idx >= avail) {
            break;
        }
        if (avail - idx < 4U && remaining_file > 0U) {
            continue;
        }
        {
            size_t consumed = 0U;
            uint32_t cp = 0U;
            char utf8[4];
            size_t utf8_len;

            if (!next_id3_codepoint(enc, big_endian, buf + idx, avail - idx, &consumed, &cp)) {
                if (consumed != 0U) {
                    return METADATA_READY;
                }
                break;
            }
            idx += consumed;
            if (cp == 0U) {
                break;
            }
            if (cp == 0xFEFFU && written == 0U) {
                continue;
            }
            if (cp == '\n' && skip_lf) {
                skip_lf = false;
                continue;
            }
            skip_lf = false;
            if (cp == '\r') {
                cp = '\n';
                skip_lf = true;
            }
            utf8_len = encode_utf8(cp, utf8);
            if (written + utf8_len > LYRICS_MAX_BYTES) {
                break;
            }
            memcpy(lyrics_input + written, utf8, utf8_len);
            written += utf8_len;
        }
    }

    lyrics_input[written] = '\0';
    if (written == 0U) {
        return METADATA_READY;
    }
    lr = lyrics_parse(lyrics_input, written, &metadata->lyrics);
    if (lr == LYRICS_OK) {
        metadata->lyrics_result = LYRICS_OK;
    } else if (lr == LYRICS_LIMIT) {
        memset(&metadata->lyrics, 0, sizeof metadata->lyrics);
        metadata->lyrics_result = LYRICS_LIMIT;
    } else {
        memset(&metadata->lyrics, 0, sizeof metadata->lyrics);
        metadata->lyrics_result = LYRICS_EMPTY;
    }
    return METADATA_READY;
}

static bool unwrap_frame_payload(FIL *file, uint8_t version, const uint8_t frame[10],
                                 uint32_t position, uint32_t length,
                                 uint32_t *payload_offset, uint32_t *payload_length,
                                 MetadataResult *out_result, TrackMetadata *metadata)
{
    *payload_offset = position;
    *payload_length = length;
    if (version == 4U) {
        if ((frame[9] & ~0x01U) != 0U) {
            *out_result = METADATA_UNSUPPORTED;
            return false;
        }
        if ((frame[9] & 0x01U) != 0U) {
            uint8_t dli[4];
            uint32_t dli_len;
            if (length <= 4U) {
                *out_result = METADATA_INVALID;
                return false;
            }
            *out_result = read_at(file, position, dli, sizeof dli, metadata);
            if (*out_result != METADATA_READY) {
                return false;
            }
            if (!syncsafe(dli, &dli_len)) {
                *out_result = METADATA_INVALID;
                return false;
            }
            *payload_offset = position + 4U;
            *payload_length = length - 4U;
        }
    } else if (frame[9] != 0U) {
        *out_result = METADATA_UNSUPPORTED;
        return false;
    }
    *out_result = METADATA_READY;
    return true;
}

static void id3_frames_at(FIL *file, uint32_t base_offset, uint32_t limit_bytes,
                          TrackMetadata *metadata)
{
    uint8_t header[10];
    uint32_t file_bytes = (uint32_t)f_size(file);
    uint32_t max_avail;
    uint32_t region_bytes;
    uint32_t bytes;
    uint32_t tag_bytes;
    uint32_t position;
    uint32_t end;
    MetadataResult result;

    if (base_offset > file_bytes) {
        return;
    }
    max_avail = file_bytes - base_offset;
    region_bytes = limit_bytes < max_avail ? limit_bytes : max_avail;
    bytes = region_bytes < sizeof header ? region_bytes : (uint32_t)sizeof header;
    if (bytes == 0U) {
        return;
    }
    result = read_at(file, base_offset, header, bytes, metadata);
    if (result != METADATA_READY) {
        metadata->picture_result = result;
        return;
    }
    if (bytes < 3U || memcmp(header, "ID3", 3) != 0) {
        return;
    }
    if (id3_audio_offset(header, bytes, region_bytes, &tag_bytes) != ID3_SKIP_OK) {
        if (metadata->picture_result != METADATA_READY) {
            metadata->picture_result = METADATA_INVALID;
        }
        return;
    }
    if ((header[5] & 0xC0U) != 0) {
        if (metadata->picture_result != METADATA_READY) {
            metadata->picture_result = METADATA_UNSUPPORTED;
        }
        return;
    }
    position = base_offset + 10U;
    end = base_offset + tag_bytes - ((header[5] & 0x10U) != 0 ? 10U : 0U);
    while (position <= end && end - position >= 10U) {
        uint8_t frame[10];
        uint32_t length;
        uint32_t payload_offset;
        uint32_t payload_length;
        result = read_at(file, position, frame, sizeof frame, metadata);
        if (result != METADATA_READY) {
            if (result == METADATA_IO || metadata->picture_result != METADATA_READY) {
                metadata->picture_result = result;
            }
            break;
        }
        if (frame[0] == 0) {
            break;
        }
        if (header[3] == 4) {
            if (!syncsafe(frame + 4, &length)) {
                if (metadata->picture_result != METADATA_READY) {
                    metadata->picture_result = METADATA_INVALID;
                }
                break;
            }
        } else {
            length = big32(frame + 4);
        }
        position += 10U;
        if (length > end - position || length == 0) {
            if (metadata->picture_result != METADATA_READY) {
                metadata->picture_result = METADATA_INVALID;
            }
            break;
        }
        if (memcmp(frame, "APIC", 4) == 0) {
            if (metadata->picture_result != METADATA_READY || metadata->picture_type != 3U) {
                bool touched = false;
                if (unwrap_frame_payload(file, header[3], frame, position, length,
                                         &payload_offset, &payload_length, &result, metadata)) {
                    result = picture_frame(file, payload_offset, payload_length, metadata, &touched);
                }
                if (result == METADATA_READY || metadata->picture_result != METADATA_READY ||
                    touched || result == METADATA_IO) {
                    metadata->picture_result = result;
                }
                if (result == METADATA_IO) {
                    break;
                }
            }
        } else if (memcmp(frame, "TIT2", 4) == 0 ||
                   memcmp(frame, "TPE1", 4) == 0 ||
                   memcmp(frame, "TALB", 4) == 0) {
            char *target = memcmp(frame, "TIT2", 4) == 0 ? metadata->title :
                           memcmp(frame, "TPE1", 4) == 0 ? metadata->artist :
                           metadata->album;
            if (target[0] == '\0') {
                if (unwrap_frame_payload(file, header[3], frame, position, length,
                                         &payload_offset, &payload_length, &result, metadata)) {
                    result = text_frame(file, payload_offset, payload_length,
                                        target, METADATA_TEXT_CAPACITY, metadata);
                }
                if (result == METADATA_IO) {
                    metadata->picture_result = METADATA_IO;
                    break;
                }
            }
        } else if (memcmp(frame, "USLT", 4) == 0) {
            if (metadata->lyrics_result == LYRICS_EMPTY) {
                if (unwrap_frame_payload(file, header[3], frame, position, length,
                                         &payload_offset, &payload_length, &result, metadata)) {
                    result = uslt_frame(file, payload_offset, payload_length, metadata);
                }
                if (result == METADATA_IO) {
                    metadata->picture_result = METADATA_IO;
                    metadata->lyrics_result = LYRICS_IO;
                    break;
                }
            }
        }
        position += length;
        if (metadata->picture_result == METADATA_READY && metadata->picture_type == 3U &&
            metadata->title[0] != '\0' && metadata->artist[0] != '\0' &&
            metadata->album[0] != '\0' && metadata->lyrics_result != LYRICS_EMPTY) {
            break;
        }
    }
    if (metadata->picture_result != METADATA_READY) {
        metadata->picture_bytes = 0;
        metadata->picture_format = METADATA_NO_IMAGE;
        metadata->picture_width = 0;
        metadata->picture_height = 0;
    }
}

static MetadataResult riff_info_text(FIL *file, uint32_t offset, uint32_t bytes,
                                     char *target, size_t capacity,
                                     TrackMetadata *metadata)
{
    uint8_t raw[513];
    uint32_t read_len;
    uint32_t start = 0U;
    uint32_t str_len = 0U;
    MetadataResult result;

    if (target[0] != '\0' || bytes == 0U) {
        return METADATA_READY;
    }
    read_len = bytes < (sizeof raw - 1U) ? bytes : (uint32_t)(sizeof raw - 1U);
    result = read_at(file, offset, raw + 1U, read_len, metadata);
    if (result != METADATA_READY) {
        return result;
    }
    if (read_len >= 3U &&
        raw[1] == 0xEFU && raw[2] == 0xBBU && raw[3] == 0xBFU) {
        start = 3U;
    }
    while (start + str_len < read_len && raw[1U + start + str_len] != 0U) {
        str_len++;
    }
    if (str_len == 0U) {
        return METADATA_READY;
    }
    if (start != 0U) {
        memmove(raw + 1U, raw + 1U + start, str_len);
    }
    raw[0] = text_utf8_valid((const char *)(raw + 1U), str_len) ? 3U : 0U;
    decode_id3_text(raw, 1U + str_len, target, capacity);
    return METADATA_READY;
}

static void wav_list_info(FIL *file, uint32_t sub_pos, uint32_t list_end,
                          TrackMetadata *metadata)
{
    while (sub_pos <= list_end && list_end - sub_pos >= 8U) {
        uint8_t sub_hdr[8];
        uint32_t sub_size;
        uint32_t sub_payload;
        uint32_t avail;
        uint32_t pad;
        MetadataResult result = read_at(file, sub_pos, sub_hdr, sizeof sub_hdr, metadata);
        if (result != METADATA_READY) {
            if (result == METADATA_IO) {
                metadata->picture_result = METADATA_IO;
            }
            return;
        }
        sub_size = little32(sub_hdr + 4U);
        sub_payload = sub_pos + 8U;
        avail = list_end - sub_payload;
        if (sub_size > avail) {
            return;
        }
        if (memcmp(sub_hdr, "INAM", 4) == 0 ||
            memcmp(sub_hdr, "IART", 4) == 0 ||
            memcmp(sub_hdr, "IPRD", 4) == 0) {
            char *target = memcmp(sub_hdr, "INAM", 4) == 0 ? metadata->title :
                           memcmp(sub_hdr, "IART", 4) == 0 ? metadata->artist :
                           metadata->album;
            result = riff_info_text(file, sub_payload, sub_size,
                                    target, METADATA_TEXT_CAPACITY, metadata);
            if (result == METADATA_IO) {
                metadata->picture_result = METADATA_IO;
                return;
            }
        }
        pad = sub_size & 1U;
        if (pad > avail - sub_size) {
            return;
        }
        sub_pos = sub_payload + sub_size + pad;
    }
}

static void wav_metadata(FIL *file, TrackMetadata *metadata)
{
    uint32_t file_bytes = (uint32_t)f_size(file);
    uint32_t cursor = 12U;

    while (cursor <= file_bytes && file_bytes - cursor >= 8U) {
        uint8_t chunk_hdr[8];
        uint32_t chunk_size;
        uint32_t payload_pos;
        uint32_t avail;
        uint32_t bounded;
        uint32_t pad;
        MetadataResult result = read_at(file, cursor, chunk_hdr, sizeof chunk_hdr, metadata);
        if (result != METADATA_READY) {
            if (result == METADATA_IO) {
                metadata->picture_result = METADATA_IO;
            }
            break;
        }
        chunk_size = little32(chunk_hdr + 4U);
        payload_pos = cursor + 8U;
        avail = file_bytes - payload_pos;
        bounded = chunk_size < avail ? chunk_size : avail;

        if (memcmp(chunk_hdr, "LIST", 4) == 0 && bounded >= 4U) {
            uint8_t form_type[4];
            result = read_at(file, payload_pos, form_type, sizeof form_type, metadata);
            if (result == METADATA_IO) {
                metadata->picture_result = METADATA_IO;
                break;
            }
            if (result == METADATA_READY && memcmp(form_type, "INFO", 4) == 0) {
                wav_list_info(file, payload_pos + 4U, payload_pos + bounded, metadata);
                if (metadata->fs_error != 0U) {
                    metadata->picture_result = METADATA_IO;
                    break;
                }
            }
        } else if (memcmp(chunk_hdr, "ID3 ", 4) == 0 ||
                   memcmp(chunk_hdr, "id3 ", 4) == 0) {
            id3_frames_at(file, payload_pos, bounded, metadata);
            if (metadata->fs_error != 0U) {
                metadata->picture_result = METADATA_IO;
                break;
            }
        }

        if (chunk_size > avail) {
            break;
        }
        pad = chunk_size & 1U;
        if (pad > avail - chunk_size) {
            break;
        }
        cursor = payload_pos + chunk_size + pad;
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
    mime_len = big32(head + 4U);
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
    data_len = big32(tail + 16U);
    if (data_len == 0U || data_len > end - pos) {
        return METADATA_INVALID;
    }
    if (metadata->picture_result == METADATA_READY &&
        (metadata->picture_type == 3U || pic_type != 3U)) {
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

static MetadataResult flac_vorbis_comment_block(FIL *file, uint32_t offset, uint32_t bytes,
                                                TrackMetadata *metadata)
{
    uint8_t len_buf[4];
    uint8_t entry[513];
    uint32_t end = offset + bytes;
    uint32_t pos = offset;
    uint32_t vendor_len;
    uint32_t comment_count;
    uint32_t i;
    MetadataResult result;

    if (bytes < 8U) {
        return METADATA_READY;
    }
    result = read_at(file, pos, len_buf, 4U, metadata);
    if (result != METADATA_READY) {
        return result;
    }
    vendor_len = little32(len_buf);
    pos += 4U;
    if (vendor_len > end - pos || end - pos - vendor_len < 4U) {
        return METADATA_READY;
    }
    pos += vendor_len;
    result = read_at(file, pos, len_buf, 4U, metadata);
    if (result != METADATA_READY) {
        return result;
    }
    comment_count = little32(len_buf);
    pos += 4U;
    if (comment_count > 64U) {
        comment_count = 64U;
    }
    for (i = 0U; i < comment_count && end - pos >= 4U; ++i) {
        uint32_t entry_len;
        uint32_t read_len;
        uint32_t eq;
        char *target = NULL;

        result = read_at(file, pos, len_buf, 4U, metadata);
        if (result != METADATA_READY) {
            return result;
        }
        entry_len = little32(len_buf);
        pos += 4U;
        if (entry_len > end - pos) {
            break;
        }
        read_len = entry_len < (sizeof entry - 1U) ? entry_len : (uint32_t)(sizeof entry - 1U);
        if (read_len > 0U) {
            result = read_at(file, pos, entry + 1U, read_len, metadata);
            if (result != METADATA_READY) {
                return result;
            }
            eq = 0U;
            while (eq < read_len && entry[1U + eq] != (uint8_t)'=') {
                eq++;
            }
            if (eq > 0U && eq + 1U < read_len) {
                if (mime_equals_ci(entry + 1U, eq, "title")) {
                    target = metadata->title;
                } else if (mime_equals_ci(entry + 1U, eq, "artist")) {
                    target = metadata->artist;
                } else if (mime_equals_ci(entry + 1U, eq, "album")) {
                    target = metadata->album;
                }
                if (target != NULL && target[0] == '\0') {
                    uint32_t val_len = read_len - eq - 1U;
                    memmove(entry + 1U, entry + 1U + eq + 1U, val_len);
                    entry[0] = text_utf8_valid((const char *)(entry + 1U), val_len) ? 3U : 0U;
                    decode_id3_text(entry, 1U + val_len, target, METADATA_TEXT_CAPACITY);
                }
            }
        }
        pos += entry_len;
    }
    return METADATA_READY;
}

static void flac_metadata(FIL *file, TrackMetadata *metadata)
{
    uint32_t size = (uint32_t)f_size(file);
    uint32_t pos = 4U;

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
            if (metadata->picture_result != METADATA_READY) {
                metadata->picture_result = METADATA_INVALID;
            }
            break;
        }
        if (block_type == 4U) {
            result = flac_vorbis_comment_block(file, pos, block_len, metadata);
            if (result == METADATA_IO) {
                metadata->picture_result = METADATA_IO;
                break;
            }
        } else if (block_type == 6U) {
            result = flac_picture_block(file, pos, block_len, metadata);
            if (result != METADATA_READY || metadata->picture_result != METADATA_READY) {
                metadata->picture_result = result;
            }
            if (result == METADATA_IO) {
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
        metadata->picture_format = METADATA_NO_IMAGE;
        metadata->picture_width = 0;
        metadata->picture_height = 0;
    }
}

static void aiff_metadata(FIL *file, TrackMetadata *metadata)
{
    uint32_t file_bytes = (uint32_t)f_size(file);
    uint32_t cursor = 12U;

    while (cursor <= file_bytes && file_bytes - cursor >= 8U) {
        uint8_t chunk_hdr[8];
        uint32_t chunk_size;
        uint32_t payload_pos;
        uint32_t avail;
        uint32_t bounded;
        uint32_t pad;
        MetadataResult result = read_at(file, cursor, chunk_hdr, sizeof chunk_hdr, metadata);
        if (result != METADATA_READY) {
            if (result == METADATA_IO) {
                metadata->picture_result = METADATA_IO;
            }
            break;
        }
        chunk_size = big32(chunk_hdr + 4U);
        payload_pos = cursor + 8U;
        avail = file_bytes - payload_pos;
        bounded = chunk_size < avail ? chunk_size : avail;
        if (memcmp(chunk_hdr, "ID3 ", 4) == 0 || memcmp(chunk_hdr, "id3 ", 4) == 0) {
            id3_frames_at(file, payload_pos, bounded, metadata);
            if (metadata->fs_error != 0U) {
                metadata->picture_result = METADATA_IO;
            }
            break;
        }
        if (chunk_size > avail) {
            break;
        }
        pad = chunk_size & 1U;
        if (pad > avail - chunk_size) {
            break;
        }
        cursor = payload_pos + chunk_size + pad;
    }
}

static MetadataResult m4a_read_box(FIL *file, uint32_t cursor, uint32_t end,
                                   uint8_t type[4], uint32_t *payload_pos,
                                   uint32_t *payload_len, uint32_t *next_pos,
                                   bool *valid, TrackMetadata *metadata)
{
    uint8_t hdr[8];
    uint32_t size32;
    MetadataResult res;

    *valid = false;
    if (cursor > end || end - cursor < 8U) {
        return METADATA_READY;
    }
    res = read_at(file, cursor, hdr, sizeof hdr, metadata);
    if (res != METADATA_READY) {
        return res;
    }
    size32 = big32(hdr);
    memcpy(type, hdr + 4U, 4U);
    if (size32 == 0U) {
        *payload_pos = cursor + 8U;
        *payload_len = end - *payload_pos;
        *next_pos = end;
        *valid = true;
        return METADATA_READY;
    }
    if (size32 == 1U) {
        uint8_t ext[8];
        uint64_t size64;
        if (end - cursor < 16U) {
            return METADATA_READY;
        }
        res = read_at(file, cursor + 8U, ext, sizeof ext, metadata);
        if (res != METADATA_READY) {
            return res;
        }
        size64 = ((uint64_t)big32(ext) << 32) | (uint64_t)big32(ext + 4U);
        if (size64 < 16ULL || size64 > (uint64_t)(end - cursor)) {
            return METADATA_READY;
        }
        *payload_pos = cursor + 16U;
        *payload_len = (uint32_t)(size64 - 16ULL);
        *next_pos = cursor + (uint32_t)size64;
        *valid = true;
        return METADATA_READY;
    }
    if (size32 < 8U || size32 > end - cursor) {
        return METADATA_READY;
    }
    *payload_pos = cursor + 8U;
    *payload_len = size32 - 8U;
    *next_pos = cursor + size32;
    *valid = true;
    return METADATA_READY;
}

static MetadataResult m4a_ilst_text(FIL *file, uint32_t item_pos, uint32_t item_len,
                                    char *target, size_t capacity,
                                    TrackMetadata *metadata)
{
    uint32_t cur = item_pos;
    uint32_t end = item_pos + item_len;

    if (target[0] != '\0') {
        return METADATA_READY;
    }
    while (cur < end) {
        uint8_t dtype[4];
        uint32_t dpos = 0U, dlen = 0U, dnext = 0U;
        bool dok = false;
        MetadataResult res = m4a_read_box(file, cur, end, dtype, &dpos, &dlen, &dnext, &dok, metadata);
        if (res != METADATA_READY) {
            return res;
        }
        if (!dok) {
            break;
        }
        if (memcmp(dtype, "data", 4) == 0 && dlen > 8U) {
            uint8_t dhdr[8];
            uint32_t type_ind;
            uint32_t text_len;
            uint8_t raw[513];

            res = read_at(file, dpos, dhdr, sizeof dhdr, metadata);
            if (res != METADATA_READY) {
                return res;
            }
            type_ind = big32(dhdr) & 0x00FFFFFFU;
            if (type_ind == 1U || type_ind == 0U) {
                text_len = dlen - 8U;
                if (text_len > sizeof raw - 1U) {
                    text_len = (uint32_t)(sizeof raw - 1U);
                }
                res = read_at(file, dpos + 8U, raw + 1U, text_len, metadata);
                if (res != METADATA_READY) {
                    return res;
                }
                raw[0] = text_utf8_valid((const char *)(raw + 1U), text_len) ? 3U : 0U;
                decode_id3_text(raw, 1U + text_len, target, capacity);
                return METADATA_READY;
            }
        }
        cur = dnext;
    }
    return METADATA_READY;
}

static MetadataResult m4a_ilst_lyrics(FIL *file, uint32_t item_pos, uint32_t item_len,
                                      TrackMetadata *metadata)
{
    uint32_t cur = item_pos;
    uint32_t end = item_pos + item_len;

    if (metadata->lyrics_result != LYRICS_EMPTY) {
        return METADATA_READY;
    }
    while (cur < end) {
        uint8_t dtype[4];
        uint32_t dpos = 0U, dlen = 0U, dnext = 0U;
        bool dok = false;
        MetadataResult res = m4a_read_box(file, cur, end, dtype, &dpos, &dlen, &dnext, &dok, metadata);
        if (res != METADATA_READY) {
            return res;
        }
        if (!dok) {
            break;
        }
        if (memcmp(dtype, "data", 4) == 0 && dlen > 8U) {
            uint8_t dhdr[8];
            uint32_t type_ind;
            uint32_t text_len;

            res = read_at(file, dpos, dhdr, sizeof dhdr, metadata);
            if (res != METADATA_READY) {
                return res;
            }
            type_ind = big32(dhdr) & 0x00FFFFFFU;
            if (type_ind == 1U || type_ind == 0U) {
                text_len = dlen - 8U;
                if (text_len > LYRICS_MAX_BYTES) {
                    metadata->lyrics_result = LYRICS_LIMIT;
                } else {
                    res = read_at(file, dpos + 8U, (uint8_t *)lyrics_input, text_len, metadata);
                    if (res != METADATA_READY) {
                        metadata->lyrics_result = res == METADATA_IO ? LYRICS_IO : LYRICS_INVALID;
                        return res;
                    }
                    metadata->lyrics_result = lyrics_parse(lyrics_input, text_len, &metadata->lyrics);
                }
                return METADATA_READY;
            }
        }
        cur = dnext;
    }
    return METADATA_READY;
}

static MetadataResult m4a_ilst_cover(FIL *file, uint32_t item_pos, uint32_t item_len,
                                     TrackMetadata *metadata)
{
    uint32_t cur = item_pos;
    uint32_t end = item_pos + item_len;

    while (cur < end) {
        uint8_t dtype[4];
        uint32_t dpos = 0U, dlen = 0U, dnext = 0U;
        bool dok = false;
        MetadataResult res = m4a_read_box(file, cur, end, dtype, &dpos, &dlen, &dnext, &dok, metadata);
        if (res != METADATA_READY) {
            return res;
        }
        if (!dok) {
            break;
        }
        if (memcmp(dtype, "data", 4) == 0 && dlen > 8U) {
            uint8_t dhdr[8];
            uint32_t type_ind;
            uint32_t img_len = dlen - 8U;

            res = read_at(file, dpos, dhdr, sizeof dhdr, metadata);
            if (res != METADATA_READY) {
                return res;
            }
            type_ind = big32(dhdr) & 0x00FFFFFFU;
            if (type_ind != 13U && type_ind != 14U && type_ind != 0U) {
                if (metadata->picture_result != METADATA_READY) {
                    metadata->picture_result = METADATA_UNSUPPORTED;
                }
                cur = dnext;
                continue;
            }
            if (img_len > sizeof metadata->picture) {
                if (metadata->picture_result != METADATA_READY) {
                    metadata->picture_result = METADATA_LIMIT;
                }
                cur = dnext;
                continue;
            }
            res = read_at(file, dpos + 8U, metadata->picture, img_len, metadata);
            if (res != METADATA_READY) {
                return res;
            }
            metadata->picture_bytes = img_len;
            metadata->picture_type = 3U;
            res = image_dimensions(metadata);
            if (res == METADATA_READY) {
                metadata->picture_result = METADATA_READY;
                return METADATA_READY;
            }
            if (metadata->picture_result != METADATA_READY) {
                metadata->picture_result = res;
            }
        }
        cur = dnext;
    }
    return METADATA_READY;
}

static void m4a_parse_ilst(FIL *file, uint32_t ilst_pos, uint32_t ilst_len,
                           TrackMetadata *metadata)
{
    uint32_t cur = ilst_pos;
    uint32_t end = ilst_pos + ilst_len;

    while (cur < end) {
        uint8_t itype[4];
        uint32_t ipos = 0U, ilen = 0U, inext = 0U;
        bool iok = false;
        MetadataResult res = m4a_read_box(file, cur, end, itype, &ipos, &ilen, &inext, &iok, metadata);
        if (res != METADATA_READY) {
            if (res == METADATA_IO) {
                metadata->picture_result = METADATA_IO;
            }
            return;
        }
        if (!iok) {
            break;
        }
        if (itype[0] == 0xA9U && memcmp(itype + 1U, "nam", 3) == 0) {
            res = m4a_ilst_text(file, ipos, ilen, metadata->title, METADATA_TEXT_CAPACITY, metadata);
        } else if (itype[0] == 0xA9U && memcmp(itype + 1U, "ART", 3) == 0) {
            res = m4a_ilst_text(file, ipos, ilen, metadata->artist, METADATA_TEXT_CAPACITY, metadata);
        } else if (itype[0] == 0xA9U && memcmp(itype + 1U, "alb", 3) == 0) {
            res = m4a_ilst_text(file, ipos, ilen, metadata->album, METADATA_TEXT_CAPACITY, metadata);
        } else if (itype[0] == 0xA9U && memcmp(itype + 1U, "lyr", 3) == 0) {
            res = m4a_ilst_lyrics(file, ipos, ilen, metadata);
        } else if (memcmp(itype, "covr", 4) == 0 && metadata->picture_result != METADATA_READY) {
            res = m4a_ilst_cover(file, ipos, ilen, metadata);
        }
        if (res == METADATA_IO) {
            metadata->picture_result = METADATA_IO;
            return;
        }
        cur = inext;
    }
}

static void m4a_metadata(FIL *file, TrackMetadata *metadata)
{
    uint32_t file_bytes = (uint32_t)f_size(file);
    uint32_t cur = 0U;

    while (cur < file_bytes) {
        uint8_t top_type[4];
        uint32_t top_pos = 0U, top_len = 0U, top_next = 0U;
        bool top_ok = false;
        MetadataResult res = m4a_read_box(file, cur, file_bytes, top_type,
                                          &top_pos, &top_len, &top_next, &top_ok, metadata);
        if (res != METADATA_READY) {
            if (res == METADATA_IO) {
                metadata->picture_result = METADATA_IO;
            }
            break;
        }
        if (!top_ok) {
            break;
        }
        if (memcmp(top_type, "moov", 4) == 0) {
            uint32_t mcur = top_pos;
            uint32_t mend = top_pos + top_len;
            while (mcur < mend) {
                uint8_t mtype[4];
                uint32_t mpos = 0U, mlen = 0U, mnext = 0U;
                bool mok = false;
                res = m4a_read_box(file, mcur, mend, mtype, &mpos, &mlen, &mnext, &mok, metadata);
                if (res != METADATA_READY) {
                    if (res == METADATA_IO) {
                        metadata->picture_result = METADATA_IO;
                    }
                    break;
                }
                if (!mok) {
                    break;
                }
                if (memcmp(mtype, "udta", 4) == 0) {
                    uint32_t ucur = mpos;
                    uint32_t uend = mpos + mlen;
                    while (ucur < uend) {
                        uint8_t utype[4];
                        uint32_t upos = 0U, ulen = 0U, unext = 0U;
                        bool uok = false;
                        res = m4a_read_box(file, ucur, uend, utype, &upos, &ulen, &unext, &uok, metadata);
                        if (res != METADATA_READY) {
                            if (res == METADATA_IO) {
                                metadata->picture_result = METADATA_IO;
                            }
                            break;
                        }
                        if (!uok) {
                            break;
                        }
                        if (memcmp(utype, "meta", 4) == 0 && ulen >= 8U) {
                            uint8_t peek[8];
                            uint32_t icur = upos;
                            uint32_t iend = upos + ulen;
                            res = read_at(file, upos, peek, sizeof peek, metadata);
                            if (res != METADATA_READY) {
                                if (res == METADATA_IO) {
                                    metadata->picture_result = METADATA_IO;
                                }
                                break;
                            }
                            if (memcmp(peek + 4U, "hdlr", 4) != 0 &&
                                memcmp(peek + 4U, "ilst", 4) != 0 &&
                                ulen >= 12U) {
                                icur += 4U; /* FullBox version/flags */
                            }
                            while (icur < iend) {
                                uint8_t xtype[4];
                                uint32_t xpos = 0U, xlen = 0U, xnext = 0U;
                                bool xok = false;
                                res = m4a_read_box(file, icur, iend, xtype, &xpos, &xlen, &xnext, &xok, metadata);
                                if (res != METADATA_READY) {
                                    if (res == METADATA_IO) {
                                        metadata->picture_result = METADATA_IO;
                                    }
                                    break;
                                }
                                if (!xok) {
                                    break;
                                }
                                if (memcmp(xtype, "ilst", 4) == 0) {
                                    m4a_parse_ilst(file, xpos, xlen, metadata);
                                    break;
                                }
                                icur = xnext;
                            }
                        }
                        ucur = unext;
                    }
                }
                mcur = mnext;
            }
            break;
        }
        cur = top_next;
    }
    if (metadata->picture_result != METADATA_READY) {
        metadata->picture_bytes = 0;
        metadata->picture_format = METADATA_NO_IMAGE;
        metadata->picture_width = 0;
        metadata->picture_height = 0;
    }
}

static void apev2_copy_text(FIL *file, uint32_t val_pos, uint32_t val_len,
                            char *target, size_t capacity, TrackMetadata *metadata)
{
    uint8_t raw[513];
    uint32_t n;
    uint32_t i;
    MetadataResult res;

    if (target[0] != '\0' || val_len == 0U) {
        return;
    }
    n = val_len > (sizeof raw - 1U) ? (uint32_t)(sizeof raw - 1U) : val_len;
    res = read_at(file, val_pos, raw + 1U, n, metadata);
    if (res != METADATA_READY) {
        if (res == METADATA_IO) {
            metadata->picture_result = METADATA_IO;
        }
        return;
    }
    /* APEv2 multi-value strings use NUL separators; keep the first value. */
    for (i = 0U; i < n; ++i) {
        if (raw[1U + i] == 0U) {
            n = i;
            break;
        }
    }
    if (n == 0U) {
        return;
    }
    raw[0] = text_utf8_valid((const char *)(raw + 1U), n) ? 3U : 0U;
    decode_id3_text(raw, 1U + n, target, capacity);
}

static void apev2_cover(FIL *file, uint32_t val_pos, uint32_t val_len,
                        uint8_t pic_type, TrackMetadata *metadata)
{
    uint8_t head[256];
    uint32_t scan_len;
    uint32_t nul_idx;
    uint32_t img_pos;
    uint32_t img_len;
    MetadataResult res;

    if (metadata->picture_result == METADATA_READY && metadata->picture_type == 3U) {
        return;
    }
    if (val_len <= 2U) {
        return;
    }
    scan_len = val_len < sizeof head ? val_len : (uint32_t)sizeof head;
    res = read_at(file, val_pos, head, scan_len, metadata);
    if (res != METADATA_READY) {
        if (res == METADATA_IO) {
            metadata->picture_result = METADATA_IO;
        }
        return;
    }
    nul_idx = scan_len;
    for (uint32_t i = 0U; i < scan_len; ++i) {
        if (head[i] == 0U) {
            nul_idx = i;
            break;
        }
    }
    if (nul_idx >= scan_len || nul_idx + 1U >= val_len) {
        return;
    }
    img_pos = val_pos + nul_idx + 1U;
    img_len = val_len - (nul_idx + 1U);
    if (img_len > sizeof metadata->picture) {
        if (metadata->picture_result != METADATA_READY) {
            metadata->picture_result = METADATA_LIMIT;
        }
        return;
    }
    res = read_at(file, img_pos, metadata->picture, img_len, metadata);
    if (res != METADATA_READY) {
        if (res == METADATA_IO) {
            metadata->picture_result = METADATA_IO;
        }
        return;
    }
    metadata->picture_bytes = img_len;
    metadata->picture_type = pic_type;
    res = image_dimensions(metadata);
    if (res == METADATA_READY) {
        metadata->picture_result = METADATA_READY;
    } else if (metadata->picture_result != METADATA_READY) {
        metadata->picture_bytes = 0;
        metadata->picture_format = METADATA_NO_IMAGE;
        metadata->picture_width = 0;
        metadata->picture_height = 0;
        metadata->picture_result = res;
    }
}

static void apev2_metadata(FIL *file, TrackMetadata *metadata)
{
    uint32_t file_bytes = (uint32_t)f_size(file);
    uint32_t end = file_bytes;
    uint8_t footer[32];
    uint32_t version;
    uint32_t tag_size;
    uint32_t item_count;
    uint32_t footer_pos;
    uint32_t cur;
    uint32_t i;
    MetadataResult res;

    if (end >= 128U) {
        uint8_t id3v1[3];
        res = read_at(file, end - 128U, id3v1, sizeof id3v1, metadata);
        if (res != METADATA_READY) {
            if (res == METADATA_IO) {
                metadata->picture_result = METADATA_IO;
            }
            return;
        }
        if (memcmp(id3v1, "TAG", 3) == 0) {
            end -= 128U;
        }
    }
    if (end < 32U) {
        return;
    }
    footer_pos = end - 32U;
    res = read_at(file, footer_pos, footer, sizeof footer, metadata);
    if (res != METADATA_READY) {
        if (res == METADATA_IO) {
            metadata->picture_result = METADATA_IO;
        }
        return;
    }
    if (memcmp(footer, "APETAGEX", 8) != 0) {
        return;
    }
    version = little32(footer + 8U);
    tag_size = little32(footer + 12U);
    item_count = little32(footer + 16U);
    if ((version != 1000U && version != 2000U) ||
        tag_size < 32U || tag_size > end) {
        return;
    }

    cur = end - tag_size;
    for (i = 0U; i < item_count && cur + 9U <= footer_pos; ++i) {
        uint8_t ihdr[8];
        uint8_t key[256];
        uint32_t val_len;
        uint32_t flags;
        uint32_t item_type;
        uint32_t key_scan;
        uint32_t key_len = 0U;
        uint32_t val_pos;
        bool found_nul = false;

        res = read_at(file, cur, ihdr, sizeof ihdr, metadata);
        if (res != METADATA_READY) {
            if (res == METADATA_IO) {
                metadata->picture_result = METADATA_IO;
            }
            return;
        }
        val_len = little32(ihdr);
        flags = little32(ihdr + 4U);
        item_type = (flags >> 1U) & 3U;
        cur += 8U;

        key_scan = (footer_pos - cur) < sizeof key ? (footer_pos - cur) : (uint32_t)sizeof key;
        res = read_at(file, cur, key, key_scan, metadata);
        if (res != METADATA_READY) {
            if (res == METADATA_IO) {
                metadata->picture_result = METADATA_IO;
            }
            return;
        }
        while (key_len < key_scan) {
            if (key[key_len] == 0U) {
                found_nul = true;
                break;
            }
            key_len++;
        }
        if (!found_nul) {
            break;
        }
        val_pos = cur + key_len + 1U;
        if (val_len > footer_pos - val_pos) {
            break;
        }

        if (item_type == 0U) {
            if (mime_equals_ci(key, key_len, "title")) {
                apev2_copy_text(file, val_pos, val_len, metadata->title,
                                METADATA_TEXT_CAPACITY, metadata);
            } else if (mime_equals_ci(key, key_len, "artist")) {
                apev2_copy_text(file, val_pos, val_len, metadata->artist,
                                METADATA_TEXT_CAPACITY, metadata);
            } else if (mime_equals_ci(key, key_len, "album")) {
                apev2_copy_text(file, val_pos, val_len, metadata->album,
                                METADATA_TEXT_CAPACITY, metadata);
            } else if (metadata->lyrics_result == LYRICS_EMPTY &&
                       (mime_equals_ci(key, key_len, "lyrics") ||
                        mime_equals_ci(key, key_len, "unsynced lyrics"))) {
                if (val_len > LYRICS_MAX_BYTES) {
                    metadata->lyrics_result = LYRICS_LIMIT;
                } else {
                    res = read_at(file, val_pos, (uint8_t *)lyrics_input, val_len, metadata);
                    if (res == METADATA_READY) {
                        metadata->lyrics_result = lyrics_parse(lyrics_input, val_len,
                                                               &metadata->lyrics);
                    } else {
                        metadata->lyrics_result = res == METADATA_IO ? LYRICS_IO : LYRICS_INVALID;
                    }
                }
            }
        } else if (item_type == 1U) {
            if (mime_equals_ci(key, key_len, "cover art (front)")) {
                apev2_cover(file, val_pos, val_len, 3U, metadata);
            } else if (mime_equals_ci(key, key_len, "cover art (other)") ||
                       mime_equals_ci(key, key_len, "cover art")) {
                apev2_cover(file, val_pos, val_len, 0U, metadata);
            }
        }

        cur = val_pos + val_len;
    }

    if (metadata->picture_result != METADATA_READY) {
        metadata->picture_bytes = 0;
        metadata->picture_format = METADATA_NO_IMAGE;
        metadata->picture_width = 0;
        metadata->picture_height = 0;
    }
}

static void inspect_track_container(FIL *file, TrackMetadata *metadata)
{
    uint8_t probe[12];
    uint32_t file_bytes = (uint32_t)f_size(file);
    uint32_t probe_bytes = file_bytes < sizeof probe ? file_bytes : (uint32_t)sizeof probe;
    MetadataResult result;

    if (probe_bytes == 0U) {
        return;
    }
    result = read_at(file, 0U, probe, probe_bytes, metadata);
    if (result != METADATA_READY) {
        metadata->picture_result = result;
        return;
    }
    if (probe_bytes >= 12U &&
        memcmp(probe, "RIFF", 4) == 0 &&
        memcmp(probe + 8U, "WAVE", 4) == 0) {
        wav_metadata(file, metadata);
    } else if (probe_bytes >= 12U &&
               memcmp(probe, "FORM", 4) == 0 &&
               (memcmp(probe + 8U, "AIFF", 4) == 0 ||
                memcmp(probe + 8U, "AIFC", 4) == 0)) {
        aiff_metadata(file, metadata);
    } else if (probe_bytes >= 4U && memcmp(probe, "fLaC", 4) == 0) {
        flac_metadata(file, metadata);
    } else if (probe_bytes >= 8U && memcmp(probe + 4U, "ftyp", 4) == 0) {
        m4a_metadata(file, metadata);
    } else if (probe_bytes >= 4U && memcmp(probe, "MAC ", 4) == 0) {
        apev2_metadata(file, metadata);
    } else if (probe_bytes >= 3U && memcmp(probe, "ID3", 3) == 0) {
        id3_frames_at(file, 0U, file_bytes, metadata);
        apev2_metadata(file, metadata);
    }
}

static void load_sidecar_lyrics(const char *path, FIL *file, TrackMetadata *metadata)
{
    FRESULT result;
    MetadataResult read_result;
    uint32_t bytes;
    const char *extension = strrchr(path, '.');
    const char *separator = strrchr(path, '/');
    size_t length;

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
    result = f_open(file, native_path, FA_READ);
    if (result != FR_OK) {
        if (result != FR_NO_FILE && result != FR_NO_PATH) {
            track_note_fs_error((uint32_t)result);
            metadata->lyrics_result = LYRICS_IO;
            metadata->fs_error = (uint32_t)result;
        }
        return;
    }
    if (f_size(file) > LYRICS_MAX_BYTES) {
        metadata->lyrics_result = LYRICS_LIMIT;
    } else {
        bytes = (uint32_t)f_size(file);
        read_result = read_at(file, 0, (uint8_t *)lyrics_input, bytes, metadata);
        metadata->lyrics_result = read_result == METADATA_READY ?
                                  lyrics_parse(lyrics_input, bytes, &metadata->lyrics) :
                                  read_result == METADATA_IO ? LYRICS_IO : LYRICS_INVALID;
    }
    result = f_close(file);
    if (result != FR_OK) {
        track_note_fs_error((uint32_t)result);
        metadata->lyrics_result = LYRICS_IO;
        metadata->fs_error = (uint32_t)result;
    }
}

bool metadata_load_ex(const char *path, TrackMetadata *metadata,
                      MetadataYield yield, void *context)
{
    FIL file;
    FRESULT result;
    bool completed;

    assert(metadata != NULL);
    memset(metadata, 0, sizeof *metadata);
    metadata->lyrics_result = LYRICS_EMPTY;
    active_yield = yield;
    active_yield_context = context;
    metadata_aborted = false;
    if (path == NULL || filesystem_path_encode(path, native_path, PLAYER_PATH_CAPACITY) != TEXT_OK) {
        metadata->picture_result = METADATA_INVALID;
        metadata->lyrics_result = LYRICS_INVALID;
        active_yield = NULL;
        active_yield_context = NULL;
        return true;
    }
    if (track_ensure_mounted() != TRACK_OK) {
        metadata->picture_result = METADATA_IO;
        metadata->lyrics_result = LYRICS_IO;
        metadata->fs_error = track_last_error();
        active_yield = NULL;
        active_yield_context = NULL;
        return true;
    }
    if (yield_metadata()) {
        load_sidecar_lyrics(path, &file, metadata);
    }
    if (yield_metadata()) {
        (void)filesystem_path_encode(path, native_path, PLAYER_PATH_CAPACITY);
        result = f_open(&file, native_path, FA_READ);
        if (result == FR_OK) {
            inspect_track_container(&file, metadata);
            result = f_close(&file);
        }
        if (result != FR_OK) {
            track_note_fs_error((uint32_t)result);
            metadata->picture_result = METADATA_IO;
            metadata->fs_error = (uint32_t)result;
        }
    }
    completed = !metadata_aborted;
    active_yield = NULL;
    active_yield_context = NULL;
    metadata_aborted = false;
    return completed;
}

void metadata_load(const char *path, TrackMetadata *metadata)
{
    (void)metadata_load_ex(path, metadata, NULL, NULL);
}
