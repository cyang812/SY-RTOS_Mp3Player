#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include "ff.h"
#include "text_encoding.h"
#include "track_reader.h"
#include "track_metadata.h"
#include "cover_fixture.h"

static TrackMetadata metadata;
static uint8_t mp3[1310720U + 2048U];
static const uint8_t *mp3_data = mp3;
static size_t mp3_bytes;
static const uint8_t lrc[] = "[00:01.00]Music \xE4\xB8\xAD\xE6\x96\x87\n";
static FATFS filesystem;
static unsigned int handles;
static size_t read_bytes;
static bool open_error;
static bool seek_error;
static bool read_error;
static bool lrc_missing;
static uint32_t noted_fs_errors;
static uint32_t last_noted_fs_error;

TrackReadResult track_mount(void) { return TRACK_OK; }
TrackReadResult track_ensure_mounted(void) { return TRACK_OK; }
uint32_t track_last_error(void) { return 0; }
void track_note_fs_error(uint32_t error)
{
    noted_fs_errors++;
    last_noted_fs_error = error;
}

FRESULT f_open(FIL *file, const TCHAR *path, BYTE mode)
{
    bool is_lrc = wcsstr(path, L".lrc") != NULL;
    assert(mode == FA_READ);
    if (open_error) return FR_DISK_ERR;
    if (is_lrc && lrc_missing) return FR_NO_FILE;
    memset(file, 0, sizeof *file);
    file->obj.fs = &filesystem;
    file->obj.sclust = is_lrc ? 2 : 1;
    file->obj.objsize = (FSIZE_t)(file->obj.sclust == 2 ? sizeof lrc - 1U : mp3_bytes);
    handles++;
    return FR_OK;
}

FRESULT f_read(FIL *file, void *destination, UINT requested, UINT *actual)
{
    const uint8_t *source = file->obj.sclust == 2 ? lrc : mp3_data;
    size_t remaining = (size_t)(file->obj.objsize - file->fptr);
    *actual = 0;
    if (read_error) return FR_DISK_ERR;
    if (remaining > requested) remaining = requested;
    if (remaining > 7) remaining = 7;
    memcpy(destination, source + file->fptr, remaining);
    file->fptr += (FSIZE_t)remaining;
    read_bytes += remaining;
    *actual = (UINT)remaining;
    return FR_OK;
}

FRESULT f_lseek(FIL *file, FSIZE_t offset)
{
    if (seek_error) return FR_DISK_ERR;
    assert(offset <= file->obj.objsize);
    file->fptr = offset;
    return FR_OK;
}

FRESULT f_close(FIL *file)
{
    assert(handles != 0);
    handles--;
    file->obj.fs = NULL;
    return FR_OK;
}

static void syncsafe(uint8_t *data, size_t value)
{
    data[0] = (uint8_t)((value >> 21) & 127);
    data[1] = (uint8_t)((value >> 14) & 127);
    data[2] = (uint8_t)((value >> 7) & 127);
    data[3] = (uint8_t)(value & 127);
}

static void fixture(size_t picture_bytes)
{
    static const uint8_t prefix[] = {3,'i','m','a','g','e','/','p','n','g',0,3,0};
    memset(mp3, 0, sizeof mp3);
    memcpy(mp3, "ID3\x04\0\0", 6);
    syncsafe(mp3 + 6, 10 + sizeof prefix + picture_bytes);
    memcpy(mp3 + 10, "APIC", 4);
    syncsafe(mp3 + 14, sizeof prefix + picture_bytes);
    memcpy(mp3 + 20, prefix, sizeof prefix);
    memcpy(mp3 + 20 + sizeof prefix, test_cover_png, sizeof test_cover_png);
    mp3_bytes = 20 + sizeof prefix + picture_bytes + 4;
    read_bytes = 0;
}

static void jpeg_fixture(uint16_t width, uint16_t height)
{
    static const uint8_t prefix[] = {0,'i','m','a','g','e','/','j','p','e','g',0,6,0};
    size_t offset = 20U + sizeof prefix;
    size_t picture_bytes;
    size_t frame_bytes;
    memset(mp3, 0, sizeof mp3);
    picture_bytes = test_cover_jpeg_tiled(mp3 + offset, sizeof mp3 - offset, width, height);
    frame_bytes = sizeof prefix + picture_bytes;
    memcpy(mp3, "ID3\x03\0\0", 6);
    syncsafe(mp3 + 6, 10U + frame_bytes);
    memcpy(mp3 + 10, "APIC", 4);
    mp3[14] = (uint8_t)(frame_bytes >> 24);
    mp3[15] = (uint8_t)(frame_bytes >> 16);
    mp3[16] = (uint8_t)(frame_bytes >> 8);
    mp3[17] = (uint8_t)frame_bytes;
    memcpy(mp3 + 20, prefix, sizeof prefix);
    mp3_bytes = offset + picture_bytes + 4U;
    read_bytes = 0;
}

static void apic_png_fixture(const char *mime, uint16_t width, uint16_t height, size_t min_bytes)
{
    size_t mime_len = strlen(mime);
    size_t prefix_len = 1U + mime_len + 1U + 2U;
    size_t offset = 20U + prefix_len;
    size_t png_bytes;
    size_t picture_bytes;
    size_t frame_bytes;
    memset(mp3, 0, sizeof mp3);
    mp3[20] = 0U;
    memcpy(mp3 + 21U, mime, mime_len + 1U);
    mp3[21U + mime_len + 1U] = 3U;
    mp3[21U + mime_len + 2U] = 0U;
    png_bytes = test_cover_png_solid(mp3 + offset, sizeof mp3 - offset - 8U, width, height);
    picture_bytes = png_bytes < min_bytes ? min_bytes : png_bytes;
    assert(offset + picture_bytes + 4U <= sizeof mp3);
    frame_bytes = prefix_len + picture_bytes;
    memcpy(mp3, "ID3\x03\0\0", 6);
    syncsafe(mp3 + 6, 10U + frame_bytes);
    memcpy(mp3 + 10, "APIC", 4);
    mp3[14] = (uint8_t)(frame_bytes >> 24);
    mp3[15] = (uint8_t)(frame_bytes >> 16);
    mp3[16] = (uint8_t)(frame_bytes >> 8);
    mp3[17] = (uint8_t)frame_bytes;
    mp3_bytes = offset + picture_bytes + 4U;
    read_bytes = 0;
}

static void apic_jpeg_mime_fixture(const char *mime)
{
    size_t mime_len = strlen(mime);
    size_t prefix_len = 1U + mime_len + 1U + 2U;
    size_t offset = 20U + prefix_len;
    size_t frame_bytes = prefix_len + sizeof test_cover_jpeg;
    memset(mp3, 0, sizeof mp3);
    memcpy(mp3, "ID3\x03\0\0", 6);
    syncsafe(mp3 + 6, 10U + frame_bytes);
    memcpy(mp3 + 10, "APIC", 4);
    mp3[14] = (uint8_t)(frame_bytes >> 24);
    mp3[15] = (uint8_t)(frame_bytes >> 16);
    mp3[16] = (uint8_t)(frame_bytes >> 8);
    mp3[17] = (uint8_t)frame_bytes;
    mp3[20] = 0U;
    memcpy(mp3 + 21U, mime, mime_len + 1U);
    mp3[21U + mime_len + 1U] = 3U;
    mp3[21U + mime_len + 2U] = 0U;
    memcpy(mp3 + offset, test_cover_jpeg, sizeof test_cover_jpeg);
    mp3_bytes = offset + sizeof test_cover_jpeg + 4U;
    read_bytes = 0;
}

static size_t append_id3_frame(size_t offset, uint8_t version, const char id[4],
                               uint8_t format_flags, const uint8_t *payload, size_t payload_len)
{
    size_t frame_len = payload_len + ((version == 4U && (format_flags & 0x01U) != 0U) ? 4U : 0U);
    assert(offset + 10U + frame_len + 4U <= sizeof mp3);
    memcpy(mp3 + offset, id, 4U);
    if (version == 4U) {
        syncsafe(mp3 + offset + 4U, frame_len);
    } else {
        mp3[offset + 4U] = (uint8_t)(frame_len >> 24);
        mp3[offset + 5U] = (uint8_t)(frame_len >> 16);
        mp3[offset + 6U] = (uint8_t)(frame_len >> 8);
        mp3[offset + 7U] = (uint8_t)frame_len;
    }
    mp3[offset + 8U] = 0U;
    mp3[offset + 9U] = format_flags;
    offset += 10U;
    if (version == 4U && (format_flags & 0x01U) != 0U) {
        syncsafe(mp3 + offset, payload_len);
        offset += 4U;
    }
    memcpy(mp3 + offset, payload, payload_len);
    return offset + payload_len;
}

static void finish_id3_tag(uint8_t version, size_t end_offset)
{
    assert(end_offset >= 10U && end_offset + 4U <= sizeof mp3);
    memcpy(mp3, "ID3", 3U);
    mp3[3] = version;
    mp3[4] = 0U;
    mp3[5] = 0U;
    syncsafe(mp3 + 6U, end_offset - 10U);
    mp3[end_offset] = 0xFFU;
    mp3[end_offset + 1U] = 0xFBU;
    mp3[end_offset + 2U] = 0x90U;
    mp3[end_offset + 3U] = 0x00U;
    mp3_bytes = end_offset + 4U;
    read_bytes = 0;
}

static void test_id3_text_and_uslt(void)
{
    /* 1a. ID3v2.3 UTF-16LE with BOM (FF FE): TIT2="Missing", TPE1="小林香織", TALB="Golden Best". */
    {
        static const uint8_t tit2_le[] = {
            1, 0xFF, 0xFE,
            'M',0, 'i',0, 's',0, 's',0, 'i',0, 'n',0, 'g',0, 0,0
        };
        static const uint8_t tpe1_le[] = {
            1, 0xFF, 0xFE,
            0x0F,0x5C, 0x97,0x67, 0x99,0x99, 0x54,0x7E, 0,0
        };
        static const uint8_t talb_le[] = {
            1, 0xFF, 0xFE,
            'G',0, 'o',0, 'l',0, 'd',0, 'e',0, 'n',0, ' ',0, 'B',0, 'e',0, 's',0, 't',0, 0,0
        };
        static const uint8_t tit2_second[] = { 3, 'I', 'g', 'n', 'o', 'r', 'e', 'd', 0 };
        size_t pos = 10U;
        memset(mp3, 0, sizeof mp3);
        pos = append_id3_frame(pos, 3U, "TIT2", 0U, tit2_le, sizeof tit2_le);
        pos = append_id3_frame(pos, 3U, "TIT2", 0U, tit2_second, sizeof tit2_second);
        pos = append_id3_frame(pos, 3U, "TPE1", 0U, tpe1_le, sizeof tpe1_le);
        pos = append_id3_frame(pos, 3U, "TALB", 0U, talb_le, sizeof talb_le);
        finish_id3_tag(3U, pos);
        metadata_load("0:/Music/demo.mp3", &metadata);
        assert(METADATA_TEXT_CAPACITY == 128U);
        assert(strcmp(metadata.title, "Missing") == 0);
        assert(strcmp(metadata.artist, "\xE5\xB0\x8F\xE6\x9E\x97\xE9\xA6\x99\xE7\xB9\x94") == 0);
        assert(strcmp(metadata.album, "Golden Best") == 0);
        assert(text_utf8_valid(metadata.title, strlen(metadata.title)));
        assert(text_utf8_valid(metadata.artist, strlen(metadata.artist)));
        assert(text_utf8_valid(metadata.album, strlen(metadata.album)));
        assert(metadata.picture_result == METADATA_NONE && handles == 0);
    }

    /* 1b. ID3v2.3 UTF-16BE with BOM (FE FF) + surrogate pair + BOM-less UTF-16 default LE. */
    {
        static const uint8_t tit2_be[] = {
            1, 0xFE, 0xFF,
            0x5C,0x0F, 0x67,0x97, 0xD8,0x3C, 0xDF,0xB5, 0,0
        };
        static const uint8_t tpe1_be[] = {
            1, 0xFE, 0xFF,
            0,'K', 0,'a', 0,'o', 0,'r', 0,'i', 0,0
        };
        static const uint8_t talb_bomless_le[] = {
            1, 'B',0, 'O',0, 'M',0, 'l',0, 'e',0, 's',0, 's',0
        };
        size_t pos = 10U;
        memset(mp3, 0, sizeof mp3);
        pos = append_id3_frame(pos, 3U, "TIT2", 0U, tit2_be, sizeof tit2_be);
        pos = append_id3_frame(pos, 3U, "TPE1", 0U, tpe1_be, sizeof tpe1_be);
        pos = append_id3_frame(pos, 3U, "TALB", 0U, talb_bomless_le, sizeof talb_bomless_le);
        finish_id3_tag(3U, pos);
        metadata_load("0:/Music/demo.mp3", &metadata);
        assert(strcmp(metadata.title, "\xE5\xB0\x8F\xE6\x9E\x97\xF0\x9F\x8E\xB5") == 0);
        assert(strcmp(metadata.artist, "Kaori") == 0);
        assert(strcmp(metadata.album, "BOMless") == 0);
        assert(text_utf8_valid(metadata.title, strlen(metadata.title)));
        assert(handles == 0);
    }

    /* 2. ID3v2.4 UTF-8 (enc=3 + DLI 0x01), UTF-16BE (enc=2), and ISO-8859-1 (enc=0, 0xE9 -> "é"). */
    {
        static const uint8_t tit2_empty[] = { 3, ' ', '\r', '\n', 0 };
        static const uint8_t tit2_utf8[] = {
            3, ' ', 'N', 'i', 'g', 'h', 't', 0, 'D', 'r', 'i', 'v', 'e', '\r', '\n', ' ', 0, 0
        };
        static const uint8_t tpe1_u16be[] = {
            2, 0x5C,0x0F, 0x67,0x97, 0x99,0x99, 0x7E,0x54, 0,' ', 0,'\n', 0,0
        };
        static const uint8_t talb_latin1[] = {
            0, ' ', 'C', 'a', 'f', 0xE9, '\n', 'N', 'o', 'i', 'r', ' ', '\r', 0, 0
        };
        size_t pos = 10U;
        memset(mp3, 0, sizeof mp3);
        pos = append_id3_frame(pos, 4U, "TIT2", 0U, tit2_empty, sizeof tit2_empty);
        pos = append_id3_frame(pos, 4U, "TIT2", 0x01U, tit2_utf8, sizeof tit2_utf8);
        pos = append_id3_frame(pos, 4U, "TPE1", 0x01U, tpe1_u16be, sizeof tpe1_u16be);
        pos = append_id3_frame(pos, 4U, "TALB", 0U, talb_latin1, sizeof talb_latin1);
        finish_id3_tag(4U, pos);
        metadata_load("0:/Music/demo.mp3", &metadata);
        assert(strcmp(metadata.title, "Night Drive") == 0);
        assert(strcmp(metadata.artist, "\xE5\xB0\x8F\xE6\x9E\x97\xE9\xA6\x99\xE7\xB9\x94") == 0);
        assert(strcmp(metadata.album, "Caf\xC3\xA9 Noir") == 0);
        assert(text_utf8_valid(metadata.album, strlen(metadata.album)));
        assert(handles == 0);
    }

    /* 3. Overlong CJK UTF-16 & UTF-8 TIT2 (>128 UTF-8 bytes) + 4-byte codepoint boundary truncation. */
    {
        uint8_t long_u16[3U + 60U * 2U];
        uint8_t long_utf8[1U + 60U * 3U];
        uint8_t boundary_surrogate[3U + 125U * 2U + 4U];
        size_t i;
        size_t pos;

        long_u16[0] = 1U;
        long_u16[1] = 0xFFU;
        long_u16[2] = 0xFEU;
        long_utf8[0] = 3U;
        for (i = 0; i < 60U; ++i) {
            long_u16[3U + i * 2U] = 0x2DU;
            long_u16[3U + i * 2U + 1U] = 0x4EU;
            long_utf8[1U + i * 3U] = 0xE4U;
            long_utf8[1U + i * 3U + 1U] = 0xB8U;
            long_utf8[1U + i * 3U + 2U] = 0xADU;
        }

        memset(mp3, 0, sizeof mp3);
        pos = append_id3_frame(10U, 3U, "TIT2", 0U, long_u16, sizeof long_u16);
        pos = append_id3_frame(pos, 3U, "TPE1", 0U, long_utf8, sizeof long_utf8);
        finish_id3_tag(3U, pos);
        metadata_load("0:/Music/demo.mp3", &metadata);
        assert(strlen(metadata.title) == 126U && strlen(metadata.title) <= 127U);
        assert(text_utf8_valid(metadata.title, strlen(metadata.title)));
        assert(strlen(metadata.artist) == 126U && strlen(metadata.artist) <= 127U);
        assert(text_utf8_valid(metadata.artist, strlen(metadata.artist)));

        boundary_surrogate[0] = 1U;
        boundary_surrogate[1] = 0xFEU;
        boundary_surrogate[2] = 0xFFU;
        for (i = 0; i < 125U; ++i) {
            boundary_surrogate[3U + i * 2U] = 0U;
            boundary_surrogate[3U + i * 2U + 1U] = 'a';
        }
        boundary_surrogate[3U + 250U] = 0xD8U;
        boundary_surrogate[3U + 251U] = 0x3CU;
        boundary_surrogate[3U + 252U] = 0xDFU;
        boundary_surrogate[3U + 253U] = 0xB5U;
        memset(mp3, 0, sizeof mp3);
        pos = append_id3_frame(10U, 3U, "TIT2", 0U, boundary_surrogate, sizeof boundary_surrogate);
        finish_id3_tag(3U, pos);
        metadata_load("0:/Music/demo.mp3", &metadata);
        assert(strlen(metadata.title) == 125U);
        assert(text_utf8_valid(metadata.title, strlen(metadata.title)));
    }

    /* 4a & 4b. Embedded USLT (UTF-16 BOM + "eng" + empty descriptor + LRC) fallback vs .lrc precedence. */
    {
        static const char synced_lrc[] = "[00:01.00]Embedded line\n[00:02.50]Second line\n";
        uint8_t uslt_u16[8U + (sizeof synced_lrc - 1U) * 2U + 2U];
        static const uint8_t tit2_utf8[] = { 3, 'U', 'S', 'L', 'T', ' ', 'S', 'o', 'n', 'g' };
        size_t i;
        size_t pos;

        uslt_u16[0] = 1U;
        memcpy(uslt_u16 + 1U, "eng", 3U);
        uslt_u16[4] = 0U;
        uslt_u16[5] = 0U;
        uslt_u16[6] = 0xFFU;
        uslt_u16[7] = 0xFEU;
        for (i = 0; i < sizeof synced_lrc - 1U; ++i) {
            uslt_u16[8U + i * 2U] = (uint8_t)synced_lrc[i];
            uslt_u16[8U + i * 2U + 1U] = 0U;
        }
        uslt_u16[8U + (sizeof synced_lrc - 1U) * 2U] = 0U;
        uslt_u16[8U + (sizeof synced_lrc - 1U) * 2U + 1U] = 0U;

        memset(mp3, 0, sizeof mp3);
        pos = append_id3_frame(10U, 3U, "TIT2", 0U, tit2_utf8, sizeof tit2_utf8);
        pos = append_id3_frame(pos, 3U, "USLT", 0U, uslt_u16, sizeof uslt_u16);
        finish_id3_tag(3U, pos);

        /* No sidecar .lrc -> embedded USLT populates LYRICS_OK. */
        lrc_missing = true;
        noted_fs_errors = 0U;
        metadata_load("0:/Music/demo.mp3", &metadata);
        assert(metadata.lyrics_result == LYRICS_OK && metadata.lyrics.count == 2U);
        assert(metadata.lyrics.lines[0].milliseconds == 1000U);
        assert(strcmp(metadata.lyrics.text + metadata.lyrics.lines[0].offset, "Embedded line") == 0);
        assert(metadata.lyrics.lines[1].milliseconds == 2500U);
        assert(strcmp(metadata.lyrics.text + metadata.lyrics.lines[1].offset, "Second line") == 0);
        assert(strcmp(metadata.title, "USLT Song") == 0);
        assert(noted_fs_errors == 0U && handles == 0);

        /* Sidecar .lrc exists -> sidecar takes precedence over USLT. */
        lrc_missing = false;
        metadata_load("0:/Music/demo.mp3", &metadata);
        assert(metadata.lyrics_result == LYRICS_OK && metadata.lyrics.count == 1U);
        assert(strcmp(metadata.lyrics.text + metadata.lyrics.lines[0].offset, "Music \xE4\xB8\xAD\xE6\x96\x87") == 0);
        assert(handles == 0);
    }

    /* 4b-extra. USLT UTF-16 with BOM on descriptor (Mutagen/Mp3tag layout: FF FE 00 00 FF FE ...). */
    {
        static const uint8_t uslt_bom_desc[] = {
            1, 'e','n','g',
            0xFF,0xFE, 0,0,
            0xFF,0xFE,
            '[',0, '0',0, '0',0, ':',0, '0',0, '3',0, '.',0, '2',0, '5',0, ']',0,
            0x0F,0x5C, 0x97,0x67, '\n',0, 0,0
        };
        size_t pos;
        lrc_missing = true;
        memset(mp3, 0, sizeof mp3);
        pos = append_id3_frame(10U, 3U, "USLT", 0U, uslt_bom_desc, sizeof uslt_bom_desc);
        finish_id3_tag(3U, pos);
        metadata_load("0:/Music/demo.mp3", &metadata);
        assert(metadata.lyrics_result == LYRICS_OK && metadata.lyrics.count == 1U);
        assert(metadata.lyrics.lines[0].milliseconds == 3250U);
        assert(strcmp(metadata.lyrics.text + metadata.lyrics.lines[0].offset, "\xE5\xB0\x8F\xE6\x9E\x97") == 0);
        lrc_missing = false;
    }

    /* 4b-chunk. Multi-chunk USLT (>512 B) with 3-byte UTF-8 CJK straddling the 512-byte refill boundary. */
    {
        uint8_t uslt_large[1024];
        size_t cur = 0U;
        size_t pos;

        memset(uslt_large, 'x', sizeof uslt_large);
        uslt_large[cur++] = 3U;
        memcpy(uslt_large + cur, "eng", 3U);
        cur += 3U;
        uslt_large[cur++] = 0U;
        memcpy(uslt_large + cur, "[00:01.00]", 10U);
        cur += 10U;
        /* Pad ASCII up to payload offset 510 so a 3-byte CJK char spans offsets 510..512 across chunk[512]. */
        while (cur < 510U) {
            uslt_large[cur++] = 'a';
        }
        uslt_large[cur++] = 0xE5U;
        uslt_large[cur++] = 0xB0U;
        uslt_large[cur++] = 0x8FU;
        uslt_large[cur++] = '\n';
        memcpy(uslt_large + cur, "[00:09.50]Tail after 512B\r[00:12.00]Final CR line\0", 50U);
        cur += 50U;

        lrc_missing = true;
        memset(mp3, 0, sizeof mp3);
        pos = append_id3_frame(10U, 3U, "USLT", 0U, uslt_large, cur);
        finish_id3_tag(3U, pos);
        metadata_load("0:/Music/demo.mp3", &metadata);
        assert(metadata.lyrics_result == LYRICS_OK && metadata.lyrics.count == 3U);
        assert(metadata.lyrics.lines[0].milliseconds == 1000U);
        assert(strstr(metadata.lyrics.text + metadata.lyrics.lines[0].offset, "\xE5\xB0\x8F") != NULL);
        assert(metadata.lyrics.lines[1].milliseconds == 9500U);
        assert(strcmp(metadata.lyrics.text + metadata.lyrics.lines[1].offset, "Tail after 512B") == 0);
        assert(metadata.lyrics.lines[2].milliseconds == 12000U);
        assert(strcmp(metadata.lyrics.text + metadata.lyrics.lines[2].offset, "Final CR line") == 0);
        lrc_missing = false;
    }

    /* 4c & 5. Unsynced USLT -> LYRICS_EMPTY; mutual frame isolation between APIC, text, and USLT. */
    {
        static const uint8_t apic_prefix[] = { 3, 'i','m','a','g','e','/','p','n','g', 0, 3, 0 };
        static const uint8_t apic_bad_mime[] = { 0, '-','-','>', 0, 3, 0, 0xFF, 0xD8, 0xFF, 0xD9 };
        static const uint8_t uslt_plain[] = {
            3, 'e','n','g', 0,
            'J','u','s','t',' ','p','l','a','i','n',' ','u','n','s','y','n','c','e','d','\n',
            '[','1',']',' ','V','e','r','s','e',' ','w','i','t','h','o','u','t',' ','c','o','l','o','n','\n'
        };
        static const uint8_t uslt_corrupt_enc[] = { 9, 'e','n','g', 0, '[','0','0',':','0','1','.','0','0',']','X' };
        static const uint8_t tit2_compressed[] = { 3, 'B','a','d' };
        static const uint8_t tit2_good[] = { 3, 'A','f','t','e','r',' ','C','o','v','e','r' };
        static const uint8_t uslt_utf8_desc[] = {
            3, 'j','p','n', 'D','e','s','c', 0,
            '[','0','0',':','0','5','.','0','0',']','A','f','t','e','r',' ','A','P','I','C','\n'
        };
        uint8_t apic_good[sizeof apic_prefix + sizeof test_cover_png];
        size_t pos;

        memcpy(apic_good, apic_prefix, sizeof apic_prefix);
        memcpy(apic_good + sizeof apic_prefix, test_cover_png, sizeof test_cover_png);

        /* Plain/unsynced USLT + encrypted/corrupt frames do not disturb valid front-cover APIC or later TIT2. */
        lrc_missing = true;
        memset(mp3, 0, sizeof mp3);
        pos = append_id3_frame(10U, 4U, "APIC", 0U, apic_good, sizeof apic_good);
        pos = append_id3_frame(pos, 4U, "TIT2", 0x08U, tit2_compressed, sizeof tit2_compressed);
        pos = append_id3_frame(pos, 4U, "USLT", 0U, uslt_corrupt_enc, sizeof uslt_corrupt_enc);
        pos = append_id3_frame(pos, 4U, "USLT", 0x01U, uslt_plain, sizeof uslt_plain);
        pos = append_id3_frame(pos, 4U, "TIT2", 0U, tit2_good, sizeof tit2_good);
        finish_id3_tag(4U, pos);
        metadata_load("0:/Music/demo.mp3", &metadata);
        assert(metadata.picture_result == METADATA_READY && metadata.picture_format == METADATA_PNG);
        assert(strcmp(metadata.title, "After Cover") == 0);
        assert(metadata.lyrics_result == LYRICS_EMPTY && metadata.lyrics.count == 0U && handles == 0);

        /* Unsupported APIC does not disturb valid TIT2 or valid USLT. */
        memset(mp3, 0, sizeof mp3);
        pos = append_id3_frame(10U, 4U, "APIC", 0U, apic_bad_mime, sizeof apic_bad_mime);
        pos = append_id3_frame(pos, 4U, "TIT2", 0U, tit2_good, sizeof tit2_good);
        pos = append_id3_frame(pos, 4U, "USLT", 0x01U, uslt_utf8_desc, sizeof uslt_utf8_desc);
        finish_id3_tag(4U, pos);
        metadata_load("0:/Music/demo.mp3", &metadata);
        assert(metadata.picture_result == METADATA_UNSUPPORTED && metadata.picture_bytes == 0U);
        assert(strcmp(metadata.title, "After Cover") == 0);
        assert(metadata.lyrics_result == LYRICS_OK && metadata.lyrics.count == 1U);
        assert(metadata.lyrics.lines[0].milliseconds == 5000U);
        assert(strcmp(metadata.lyrics.text + metadata.lyrics.lines[0].offset, "After APIC") == 0);
        lrc_missing = false;
    }
}

static void put_le32_meta(uint8_t *dst, uint32_t value)
{
    dst[0] = (uint8_t)(value & 0xFFU);
    dst[1] = (uint8_t)((value >> 8) & 0xFFU);
    dst[2] = (uint8_t)((value >> 16) & 0xFFU);
    dst[3] = (uint8_t)((value >> 24) & 0xFFU);
}

static size_t append_riff_subchunk(uint8_t *buf, size_t pos, const char id[4],
                                   const void *payload, size_t len)
{
    memcpy(buf + pos, id, 4U);
    put_le32_meta(buf + pos + 4U, (uint32_t)len);
    memcpy(buf + pos + 8U, payload, len);
    pos += 8U + len;
    if ((len & 1U) != 0U) {
        buf[pos++] = 0U;
    }
    return pos;
}

static void test_wav_riff_list_info_and_id3_chunks(void)
{
    /* 1. RIFF LIST/INFO (INAM, IART UTF-8 with odd size + pad byte, IPRD) + .lrc sidecar */
    {
        static const char inam[] = "Ocean Waves"; /* 12 bytes incl NUL */
        static const char iart[] = "\xE5\xB0\x8F\xE6\x9E\x97\xE9\xA6\x99\xE7\xB9\x94"; /* 13 bytes incl NUL (odd!) */
        static const char iprd[] = "Summer Sound";
        size_t pos = 12U;
        size_t list_start;
        size_t list_payload_len;

        memset(mp3, 0, sizeof mp3);
        memcpy(mp3, "RIFF", 4U);
        memcpy(mp3 + 8U, "WAVE", 4U);
        pos = append_riff_subchunk(mp3, pos, "fmt ",
                                   "\x01\x00\x02\x00\x44\xAC\x00\x00\x10\xB1\x02\x00\x04\x00\x10\x00", 16U);
        pos = append_riff_subchunk(mp3, pos, "data", "\x00\x00\x00\x00\x01\x00\x01\x00", 8U);

        list_start = pos;
        memcpy(mp3 + pos, "LIST", 4U);
        pos += 8U;
        memcpy(mp3 + pos, "INFO", 4U);
        pos += 4U;
        pos = append_riff_subchunk(mp3, pos, "INAM", inam, sizeof inam);
        pos = append_riff_subchunk(mp3, pos, "IART", iart, sizeof iart);
        pos = append_riff_subchunk(mp3, pos, "IPRD", iprd, sizeof iprd);
        list_payload_len = pos - (list_start + 8U);
        put_le32_meta(mp3 + list_start + 4U, (uint32_t)list_payload_len);
        if ((list_payload_len & 1U) != 0U) {
            mp3[pos++] = 0U;
        }
        put_le32_meta(mp3 + 4U, (uint32_t)(pos - 8U));
        mp3_bytes = pos;
        read_bytes = 0U;
        lrc_missing = false;

        metadata_load("0:/Music/ocean.wav", &metadata);
        assert(strcmp(metadata.title, "Ocean Waves") == 0);
        assert(strcmp(metadata.artist, "\xE5\xB0\x8F\xE6\x9E\x97\xE9\xA6\x99\xE7\xB9\x94") == 0);
        assert(strcmp(metadata.album, "Summer Sound") == 0);
        assert(metadata.picture_result == METADATA_NONE);
        assert(metadata.lyrics_result == LYRICS_OK && metadata.lyrics.count == 1U);
        assert(handles == 0);
    }

    /* 2. Embedded RIFF "ID3 " chunk (TIT2 + TPE1 + APIC + USLT) on .wav */
    {
        static const uint8_t tit2[] = {3U, 'W', 'A', 'V', ' ', 'A', 'r', 't', 0U};
        static const uint8_t tpe1[] = {3U, 'R', 'I', 'F', 'F', ' ', 'B', 'a', 'n', 'd', 0U};
        static const uint8_t apic_prefix[] = {3U, 'i','m','a','g','e','/','p','n','g', 0U, 3U, 0U};
        static const uint8_t uslt[] = {
            3U, 'e','n','g', 0U,
            '[','0','0',':','0','2','.','0','0',']','W','A','V',' ','l','y','r','i','c','\n', 0U
        };
        uint8_t apic_payload[sizeof apic_prefix + sizeof test_cover_png];
        uint8_t id3_blob[512];
        size_t id3_pos = 10U;
        size_t pos = 12U;

        memcpy(apic_payload, apic_prefix, sizeof apic_prefix);
        memcpy(apic_payload + sizeof apic_prefix, test_cover_png, sizeof test_cover_png);

        /* Build standalone ID3v2.4 tag in mp3 first using existing helpers, then copy into id3_blob */
        memset(mp3, 0, sizeof mp3);
        id3_pos = append_id3_frame(id3_pos, 4U, "TIT2", 0U, tit2, sizeof tit2);
        id3_pos = append_id3_frame(id3_pos, 4U, "TPE1", 0U, tpe1, sizeof tpe1);
        id3_pos = append_id3_frame(id3_pos, 4U, "APIC", 0U, apic_payload, sizeof apic_payload);
        id3_pos = append_id3_frame(id3_pos, 4U, "USLT", 0U, uslt, sizeof uslt);
        memcpy(mp3, "ID3\x04\x00\x00", 6U);
        syncsafe(mp3 + 6U, id3_pos - 10U);
        assert(id3_pos <= sizeof id3_blob);
        memcpy(id3_blob, mp3, id3_pos);

        memset(mp3, 0, sizeof mp3);
        memcpy(mp3, "RIFF", 4U);
        memcpy(mp3 + 8U, "WAVE", 4U);
        pos = append_riff_subchunk(mp3, pos, "fmt ",
                                   "\x01\x00\x02\x00\x80\xBB\x00\x00\x00\xEE\x02\x00\x04\x00\x10\x00", 16U);
        pos = append_riff_subchunk(mp3, pos, "data", "\x00\x00\x00\x00", 4U);
        pos = append_riff_subchunk(mp3, pos, "ID3 ", id3_blob, id3_pos);
        put_le32_meta(mp3 + 4U, (uint32_t)(pos - 8U));
        mp3_bytes = pos;
        read_bytes = 0U;
        lrc_missing = true;

        metadata_load("0:/Music/studio.wav", &metadata);
        assert(strcmp(metadata.title, "WAV Art") == 0);
        assert(strcmp(metadata.artist, "RIFF Band") == 0);
        assert(metadata.picture_result == METADATA_READY && metadata.picture_format == METADATA_PNG);
        assert(metadata.picture_width == 2U && metadata.picture_height == 2U);
        assert(metadata.lyrics_result == LYRICS_OK && metadata.lyrics.count == 1U);
        assert(metadata.lyrics.lines[0].milliseconds == 2000U);
        assert(strcmp(metadata.lyrics.text + metadata.lyrics.lines[0].offset, "WAV lyric") == 0);
        assert(handles == 0);

        /* 3. Embedded AIFF "ID3 " chunk (big-endian chunk size) */
        pos = 12U;
        memset(mp3, 0, sizeof mp3);
        memcpy(mp3, "FORM", 4U);
        memcpy(mp3 + 8U, "AIFF", 4U);
        memcpy(mp3 + pos, "COMM", 4U);
        mp3[pos + 7U] = 18U;
        pos += 8U + 18U;
        memcpy(mp3 + pos, "ID3 ", 4U);
        mp3[pos + 4U] = (uint8_t)((id3_pos >> 24) & 0xFFU);
        mp3[pos + 5U] = (uint8_t)((id3_pos >> 16) & 0xFFU);
        mp3[pos + 6U] = (uint8_t)((id3_pos >> 8) & 0xFFU);
        mp3[pos + 7U] = (uint8_t)(id3_pos & 0xFFU);
        memcpy(mp3 + pos + 8U, id3_blob, id3_pos);
        pos += 8U + id3_pos + (id3_pos & 1U);
        mp3[4U] = (uint8_t)(((pos - 8U) >> 24) & 0xFFU);
        mp3[5U] = (uint8_t)(((pos - 8U) >> 16) & 0xFFU);
        mp3[6U] = (uint8_t)(((pos - 8U) >> 8) & 0xFFU);
        mp3[7U] = (uint8_t)((pos - 8U) & 0xFFU);
        mp3_bytes = pos;
        read_bytes = 0U;
        lrc_missing = true;

        metadata_load("0:/Music/studio.aiff", &metadata);
        assert(strcmp(metadata.title, "WAV Art") == 0);
        assert(strcmp(metadata.artist, "RIFF Band") == 0);
        assert(metadata.picture_result == METADATA_READY && metadata.picture_format == METADATA_PNG);
        assert(metadata.picture_width == 2U && metadata.picture_height == 2U);
        assert(handles == 0);

        /* 4. FLAC PICTURE metadata block (block type 6, front cover type 3, image/png) */
        {
            static const char mime[] = "image/png";
            size_t block_len = 8U + 9U + 4U + 20U + sizeof test_cover_png;
            pos = 0U;
            memset(mp3, 0, sizeof mp3);
            memcpy(mp3, "fLaC", 4U);
            pos = 4U;
            /* STREAMINFO block (type 0, length 34) */
            mp3[pos++] = 0x00U;
            mp3[pos++] = 0U; mp3[pos++] = 0U; mp3[pos++] = 34U;
            pos += 34U;
            /* PICTURE block (last=1, type 6) */
            mp3[pos++] = 0x86U;
            mp3[pos++] = (uint8_t)((block_len >> 16) & 0xFFU);
            mp3[pos++] = (uint8_t)((block_len >> 8) & 0xFFU);
            mp3[pos++] = (uint8_t)(block_len & 0xFFU);
            /* pic_type = 3 (front cover) */
            mp3[pos + 3U] = 3U; pos += 4U;
            /* mime_len = 9 */
            mp3[pos + 3U] = 9U; pos += 4U;
            memcpy(mp3 + pos, mime, 9U); pos += 9U;
            /* desc_len = 0, width/height/depth/colors = 0 */
            pos += 4U + 16U;
            /* data_len */
            mp3[pos + 3U] = (uint8_t)(sizeof test_cover_png); pos += 4U;
            memcpy(mp3 + pos, test_cover_png, sizeof test_cover_png);
            pos += sizeof test_cover_png;
            mp3_bytes = pos;
            read_bytes = 0U;
            lrc_missing = true;

            metadata_load("0:/Music/lossless.flac", &metadata);
            assert(metadata.picture_result == METADATA_READY && metadata.picture_format == METADATA_PNG);
            assert(metadata.picture_width == 2U && metadata.picture_height == 2U);
            assert(metadata.picture_type == 3U && handles == 0);
        }
        lrc_missing = false;
    }
}

static void test_flac_vorbis_comment_and_picture(void)
{
    static const char vendor[] = "test-enc";
    static const char c0[] = "TITLE=Flac Song";
    static const char c1[] = "artist=Flac Artist";
    static const char c2[] = "Album=Flac Album";
    static const char mime[] = "image/png";
    uint8_t *p = mp3;
    uint32_t vc_len;
    uint32_t pic_len;
    static TrackMetadata meta;

    memset(mp3, 0, 4096U);
    memcpy(p, "fLaC", 4U);
    p += 4U;

    /* Block 1: VORBIS_COMMENT (type 4, not last). */
    vc_len = 4U + (uint32_t)(sizeof vendor - 1U) + 4U +
             (4U + (uint32_t)(sizeof c0 - 1U)) +
             (4U + (uint32_t)(sizeof c1 - 1U)) +
             (4U + (uint32_t)(sizeof c2 - 1U));
    p[0] = 4U;
    p[1] = (uint8_t)(vc_len >> 16);
    p[2] = (uint8_t)(vc_len >> 8);
    p[3] = (uint8_t)vc_len;
    p += 4U;
    p[0] = (uint8_t)(sizeof vendor - 1U);
    p += 4U;
    memcpy(p, vendor, sizeof vendor - 1U);
    p += sizeof vendor - 1U;
    p[0] = 3U;
    p += 4U;
    p[0] = (uint8_t)(sizeof c0 - 1U);
    p += 4U;
    memcpy(p, c0, sizeof c0 - 1U);
    p += sizeof c0 - 1U;
    p[0] = (uint8_t)(sizeof c1 - 1U);
    p += 4U;
    memcpy(p, c1, sizeof c1 - 1U);
    p += sizeof c1 - 1U;
    p[0] = (uint8_t)(sizeof c2 - 1U);
    p += 4U;
    memcpy(p, c2, sizeof c2 - 1U);
    p += sizeof c2 - 1U;

    /* Block 2: PICTURE (type 6, last). */
    pic_len = 4U + 4U + (uint32_t)(sizeof mime - 1U) + 4U + 16U + 4U + (uint32_t)sizeof test_cover_png;
    p[0] = (uint8_t)(0x80U | 6U);
    p[1] = (uint8_t)(pic_len >> 16);
    p[2] = (uint8_t)(pic_len >> 8);
    p[3] = (uint8_t)pic_len;
    p += 4U;
    p[3] = 3U; /* Front cover */
    p += 4U;
    p[3] = (uint8_t)(sizeof mime - 1U);
    p += 4U;
    memcpy(p, mime, sizeof mime - 1U);
    p += sizeof mime - 1U;
    p += 4U; /* desc_len = 0 */
    p += 16U; /* width/height/depth/colors */
    p[0] = (uint8_t)((uint32_t)sizeof test_cover_png >> 24);
    p[1] = (uint8_t)((uint32_t)sizeof test_cover_png >> 16);
    p[2] = (uint8_t)((uint32_t)sizeof test_cover_png >> 8);
    p[3] = (uint8_t)(uint32_t)sizeof test_cover_png;
    p += 4U;
    memcpy(p, test_cover_png, sizeof test_cover_png);
    p += sizeof test_cover_png;

    mp3_data = mp3;
    mp3_bytes = (size_t)(p - mp3);
    lrc_missing = true;
    read_error = false;
    seek_error = false;
    open_error = false;
    metadata_load("0:/Music/demo.flac", &meta);
    lrc_missing = false;
    assert(strcmp(meta.title, "Flac Song") == 0);
    assert(strcmp(meta.artist, "Flac Artist") == 0);
    assert(strcmp(meta.album, "Flac Album") == 0);
    assert(meta.picture_result == METADATA_READY && meta.picture_format == METADATA_PNG);
    assert(meta.picture_width == 2U && meta.picture_height == 2U && handles == 0);
}

static void put_be32_meta(uint8_t *dst, uint32_t value)
{
    dst[0] = (uint8_t)(value >> 24);
    dst[1] = (uint8_t)(value >> 16);
    dst[2] = (uint8_t)(value >> 8);
    dst[3] = (uint8_t)value;
}

static size_t append_mp4_ilst_data(uint8_t *dst, size_t pos, const uint8_t atom[4],
                                   uint32_t data_type, const void *payload, size_t payload_len)
{
    uint32_t data_size = (uint32_t)(16U + payload_len);
    uint32_t item_size = 8U + data_size;
    put_be32_meta(dst + pos, item_size);
    memcpy(dst + pos + 4U, atom, 4U);
    pos += 8U;
    put_be32_meta(dst + pos, data_size);
    memcpy(dst + pos + 4U, "data", 4U);
    put_be32_meta(dst + pos + 8U, data_type);
    put_be32_meta(dst + pos + 12U, 0U);
    memcpy(dst + pos + 16U, payload, payload_len);
    return pos + data_size;
}

static void test_m4a_ilst_tags_cover_and_lyrics(void)
{
    static const uint8_t a_nam[4] = {0xA9U, 'n', 'a', 'm'};
    static const uint8_t a_art[4] = {0xA9U, 'A', 'R', 'T'};
    static const uint8_t a_alb[4] = {0xA9U, 'a', 'l', 'b'};
    static const uint8_t a_lyr[4] = {0xA9U, 'l', 'y', 'r'};
    static const uint8_t a_cov[4] = {'c', 'o', 'v', 'r'};
    static const char lyr[] = "[00:05.00]M4A line\n";
    size_t pos = 0U;
    size_t p_moov, p_udta, p_meta, p_ilst;
    static TrackMetadata meta;

    memset(mp3, 0, 4096U);
    /* ftyp */
    put_be32_meta(mp3 + pos, 20U);
    memcpy(mp3 + pos + 4U, "ftypM4A \x00\x00\x00\x00isom", 16U);
    pos += 20U;
    /* mdat before moov */
    put_be32_meta(mp3 + pos, 16U);
    memcpy(mp3 + pos + 4U, "mdat\x01\x02\x03\x04\x05\x06\x07\x08", 12U);
    pos += 16U;
    /* moov -> udta -> meta (FullBox 4-byte ver/flags) -> ilst */
    p_moov = pos; memcpy(mp3 + pos + 4U, "moov", 4U); pos += 8U;
    p_udta = pos; memcpy(mp3 + pos + 4U, "udta", 4U); pos += 8U;
    p_meta = pos; memcpy(mp3 + pos + 4U, "meta", 4U); pos += 8U;
    put_be32_meta(mp3 + pos, 0U); pos += 4U; /* FullBox ver/flags */
    p_ilst = pos; memcpy(mp3 + pos + 4U, "ilst", 4U); pos += 8U;

    pos = append_mp4_ilst_data(mp3, pos, a_nam, 1U, "Apple Song", 10U);
    pos = append_mp4_ilst_data(mp3, pos, a_art, 1U, "\xE5\xB0\x8F\xE6\x9E\x97", 6U);
    pos = append_mp4_ilst_data(mp3, pos, a_alb, 1U, "ALAC Album", 10U);
    pos = append_mp4_ilst_data(mp3, pos, a_lyr, 1U, lyr, sizeof lyr - 1U);
    pos = append_mp4_ilst_data(mp3, pos, a_cov, 14U, test_cover_png, sizeof test_cover_png);

    put_be32_meta(mp3 + p_ilst, (uint32_t)(pos - p_ilst));
    put_be32_meta(mp3 + p_meta, (uint32_t)(pos - p_meta));
    put_be32_meta(mp3 + p_udta, (uint32_t)(pos - p_udta));
    put_be32_meta(mp3 + p_moov, (uint32_t)(pos - p_moov));

    mp3_data = mp3;
    mp3_bytes = pos;
    lrc_missing = true;
    read_error = false;
    seek_error = false;
    open_error = false;
    metadata_load("0:/Music/track.m4a", &meta);
    lrc_missing = false;
    assert(strcmp(meta.title, "Apple Song") == 0);
    assert(strcmp(meta.artist, "\xE5\xB0\x8F\xE6\x9E\x97") == 0);
    assert(strcmp(meta.album, "ALAC Album") == 0);
    assert(meta.picture_result == METADATA_READY && meta.picture_format == METADATA_PNG);
    assert(meta.picture_width == 2U && meta.picture_height == 2U && meta.picture_type == 3U);
    assert(meta.lyrics_result == LYRICS_OK && meta.lyrics.count == 1U);
    assert(meta.lyrics.lines[0].milliseconds == 5000U);
    assert(strcmp(meta.lyrics.text + meta.lyrics.lines[0].offset, "M4A line") == 0);
    assert(handles == 0);
}

static size_t append_apev2_item(uint8_t *dst, size_t pos, const char *key,
                                uint32_t flags, const void *val, size_t val_len)
{
    size_t klen = strlen(key);
    put_le32_meta(dst + pos, (uint32_t)val_len);
    put_le32_meta(dst + pos + 4U, flags);
    memcpy(dst + pos + 8U, key, klen + 1U);
    memcpy(dst + pos + 9U + klen, val, val_len);
    return pos + 9U + klen + val_len;
}

static void test_apev2_tags_cover_and_lyrics(void)
{
    static const char lyr[] = "[00:12.00]APE line\n";
    uint8_t cover_val[16 + sizeof test_cover_png];
    size_t cover_len;
    size_t pos = 0U;
    size_t items_start;
    size_t tag_size;
    static TrackMetadata meta;

    memset(mp3, 0, 4096U);
    memcpy(mp3, "MAC \x96\x0F", 6U); /* minimal MAC header stub */
    pos = 64U;
    items_start = pos;

    pos = append_apev2_item(mp3, pos, "Title", 0U, "Monkey Song", 11U);
    pos = append_apev2_item(mp3, pos, "ARTIST", 0U, "\xE9\x99\x88\xE5\xA5\x95\xE8\xBF\x85", 9U);
    pos = append_apev2_item(mp3, pos, "album", 0U, "Lossless LP", 11U);
    pos = append_apev2_item(mp3, pos, "Lyrics", 0U, lyr, sizeof lyr - 1U);

    memcpy(cover_val, "front.png", 10U); /* includes NUL terminator */
    memcpy(cover_val + 10U, test_cover_png, sizeof test_cover_png);
    cover_len = 10U + sizeof test_cover_png;
    pos = append_apev2_item(mp3, pos, "Cover Art (Front)", 0x02U, cover_val, cover_len);

    tag_size = (pos - items_start) + 32U;
    memcpy(mp3 + pos, "APETAGEX", 8U);
    put_le32_meta(mp3 + pos + 8U, 2000U);
    put_le32_meta(mp3 + pos + 12U, (uint32_t)tag_size);
    put_le32_meta(mp3 + pos + 16U, 5U);
    put_le32_meta(mp3 + pos + 20U, 0U);
    pos += 32U;
    /* Also append a 128-byte ID3v1 tag after APEv2 to test offset stripping. */
    memcpy(mp3 + pos, "TAG", 3U);
    pos += 128U;

    mp3_data = mp3;
    mp3_bytes = pos;
    lrc_missing = true;
    read_error = false;
    seek_error = false;
    open_error = false;
    metadata_load("0:/Music/monkey.ape", &meta);
    lrc_missing = false;
    assert(strcmp(meta.title, "Monkey Song") == 0);
    assert(strcmp(meta.artist, "\xE9\x99\x88\xE5\xA5\x95\xE8\xBF\x85") == 0);
    assert(strcmp(meta.album, "Lossless LP") == 0);
    assert(meta.picture_result == METADATA_READY && meta.picture_format == METADATA_PNG);
    assert(meta.picture_width == 2U && meta.picture_height == 2U && meta.picture_type == 3U);
    assert(meta.lyrics_result == LYRICS_OK && meta.lyrics.count == 1U);
    assert(meta.lyrics.lines[0].milliseconds == 12000U);
    assert(strcmp(meta.lyrics.text + meta.lyrics.lines[0].offset, "APE line") == 0);
    assert(handles == 0);
}

typedef struct {
    unsigned int calls;
    unsigned int abort_at;
} YieldCounter;

static bool count_yields_cb(void *context)
{
    YieldCounter *counter = context;
    counter->calls++;
    if (counter->abort_at != 0U && counter->calls >= counter->abort_at) {
        return false;
    }
    return true;
}

static void test_metadata_load_ex_yield_and_abort(void)
{
    static const char mime[] = "image/png";
    static const uint32_t pic_bytes = 680706U;
    static TrackMetadata meta;
    YieldCounter counter;
    uint32_t pic_len;
    uint8_t *p = mp3;
    bool completed;

    memset(mp3, 0, 128U + pic_bytes);
    memcpy(p, "fLaC", 4U);
    p += 4U;
    /* STREAMINFO (type 0, 34 B) */
    p[0] = 0x00U;
    p[3] = 34U;
    p += 4U + 34U;
    /* Large PICTURE block (type 6, last, 680,706 B PNG) */
    pic_len = 4U + 4U + (uint32_t)(sizeof mime - 1U) + 4U + 16U + 4U + pic_bytes;
    p[0] = (uint8_t)(0x80U | 6U);
    p[1] = (uint8_t)(pic_len >> 16);
    p[2] = (uint8_t)(pic_len >> 8);
    p[3] = (uint8_t)pic_len;
    p += 4U;
    p[3] = 3U; /* Front cover */
    p += 4U;
    p[3] = (uint8_t)(sizeof mime - 1U);
    p += 4U;
    memcpy(p, mime, sizeof mime - 1U);
    p += sizeof mime - 1U;
    p += 4U; /* desc_len */
    p += 16U; /* width/height/depth/colors */
    put_be32_meta(p, pic_bytes);
    p += 4U;
    memcpy(p, test_cover_png, sizeof test_cover_png);
    p[16] = 0U; p[17] = 0U; p[18] = 2U; p[19] = 0x80U; /* 640 */
    p[20] = 0U; p[21] = 0U; p[22] = 2U; p[23] = 0x80U; /* 640 */
    p += pic_bytes;

    mp3_data = mp3;
    mp3_bytes = (size_t)(p - mp3);
    lrc_missing = false;
    read_error = false;
    seek_error = false;
    open_error = false;
    noted_fs_errors = 0U;

    /* 1. Full cooperative load yields at least once per 4 KiB slice */
    read_bytes = 0U;
    counter.calls = 0U;
    counter.abort_at = 0U;
    completed = metadata_load_ex("0:/Music/large.flac", &meta, count_yields_cb, &counter);
    assert(completed);
    assert(counter.calls >= 165U);
    assert(meta.picture_result == METADATA_READY && meta.picture_format == METADATA_PNG);
    assert(meta.picture_bytes == pic_bytes && meta.picture_width == 640U && meta.picture_height == 640U);
    assert(meta.lyrics_result == LYRICS_OK && handles == 0 && noted_fs_errors == 0U);

    /* 2. Returning false from yield aborts early, closes all FIL handles, and records no FS fault */
    read_bytes = 0U;
    counter.calls = 0U;
    counter.abort_at = 5U;
    completed = metadata_load_ex("0:/Music/large.flac", &meta, count_yields_cb, &counter);
    assert(!completed);
    assert(counter.calls == 5U);
    assert(read_bytes < 32768U);
    assert(handles == 0 && noted_fs_errors == 0U);
}

int main(int argc, char **argv)
{
    fixture(sizeof test_cover_png);
    metadata_load("0:/Music/demo.mp3", &metadata);
    assert(metadata.picture_result == METADATA_READY && metadata.picture_format == METADATA_PNG);
    assert(metadata.picture_width == 2 && metadata.picture_height == 2);
    assert(metadata.picture_bytes == sizeof test_cover_png &&
           memcmp(metadata.picture, test_cover_png, sizeof test_cover_png) == 0);
    assert(metadata.lyrics_result == LYRICS_OK && metadata.lyrics.count == 1 && handles == 0);
    assert(strcmp(metadata.lyrics.text, "Music \xE4\xB8\xAD\xE6\x96\x87") == 0);
    jpeg_fixture(640, 640);
    metadata_load("0:/Music/demo.mp3", &metadata);
    assert(metadata.picture_result == METADATA_READY && metadata.picture_format == METADATA_JPEG);
    assert(metadata.picture_width == 640 && metadata.picture_height == 640 && handles == 0);
    jpeg_fixture(2048, 9);
    metadata_load("0:/Music/demo.mp3", &metadata);
    assert(metadata.picture_result == METADATA_READY &&
           metadata.picture_width == 2048 && metadata.picture_height == 9 && handles == 0);
    jpeg_fixture(2049, 8);
    metadata_load("0:/Music/demo.mp3", &metadata);
    assert(metadata.picture_result == METADATA_LIMIT && metadata.picture_bytes == 0 && handles == 0);

    /* Real-world mislabeled MIME ("image/jpeg" / "image/jpg") wrapping 640x640 >256KiB PNG. */
    apic_png_fixture("image/jpeg", 640, 640, 950000U);
    metadata_load("0:/Music/demo.mp3", &metadata);
    assert(metadata.picture_result == METADATA_READY && metadata.picture_format == METADATA_PNG);
    assert(metadata.picture_width == 640 && metadata.picture_height == 640 &&
           metadata.picture_bytes == 950000U && handles == 0);

    apic_png_fixture("image/jpg", 500, 500, 0U);
    metadata_load("0:/Music/demo.mp3", &metadata);
    assert(metadata.picture_result == METADATA_READY && metadata.picture_format == METADATA_PNG);
    assert(metadata.picture_width == 500 && metadata.picture_height == 500 && handles == 0);

    apic_jpeg_mime_fixture("IMAGE/JPG");
    metadata_load("0:/Music/demo.mp3", &metadata);
    assert(metadata.picture_result == METADATA_READY && metadata.picture_format == METADATA_JPEG);
    assert(metadata.picture_width == 8 && metadata.picture_height == 8 && handles == 0);

    apic_jpeg_mime_fixture("-->");
    metadata_load("0:/Music/demo.mp3", &metadata);
    assert(metadata.picture_result == METADATA_UNSUPPORTED && metadata.picture_bytes == 0 && handles == 0);

    apic_png_fixture("image/png", 672, 672, 1100000U);
    metadata_load("0:/Music/demo.mp3", &metadata);
    assert(metadata.picture_result == METADATA_READY && metadata.picture_format == METADATA_PNG);
    assert(metadata.picture_width == 672 && metadata.picture_height == 672 && handles == 0);

    apic_png_fixture("image/png", 673, 673, 0U);
    metadata_load("0:/Music/demo.mp3", &metadata);
    assert(metadata.picture_result == METADATA_LIMIT && metadata.picture_bytes == 0 && handles == 0);

    /* ID3v2.4 APIC with Data Length Indicator (frame[9] == 0x01). */
    {
        static const uint8_t prefix[] = {3,'i','m','a','g','e','/','p','n','g',0,3,0};
        size_t payload = sizeof prefix + sizeof test_cover_png;
        size_t frame_len = 4U + payload;
        memset(mp3, 0, sizeof mp3);
        memcpy(mp3, "ID3\x04\0\0", 6);
        syncsafe(mp3 + 6, 10U + frame_len);
        memcpy(mp3 + 10, "APIC", 4);
        syncsafe(mp3 + 14, frame_len);
        mp3[18] = 0U;
        mp3[19] = 0x01U;
        syncsafe(mp3 + 20, payload);
        memcpy(mp3 + 24, prefix, sizeof prefix);
        memcpy(mp3 + 24 + sizeof prefix, test_cover_png, sizeof test_cover_png);
        mp3_bytes = 24U + payload + 4U;
        read_bytes = 0;
        metadata_load("0:/Music/demo.mp3", &metadata);
        assert(metadata.picture_result == METADATA_READY && metadata.picture_format == METADATA_PNG);
        assert(metadata.picture_width == 2 && metadata.picture_height == 2 && handles == 0);
    }

    /* Multi-APIC: a second oversized front-cover APIC preserves an earlier valid APIC. */
    {
        static const uint8_t prefix_other[] = {0,'i','m','a','g','e','/','p','n','g',0,0,0};
        static const uint8_t prefix_front[] = {0,'i','m','a','g','e','/','p','n','g',0,3,0};
        size_t f1_len = sizeof prefix_other + sizeof test_cover_png;
        size_t f2_pic = METADATA_PICTURE_CAPACITY + 1U;
        size_t f2_len = sizeof prefix_front + f2_pic;
        size_t tag_body = 10U + f1_len + 10U + f2_len;
        assert(10U + tag_body + 4U <= sizeof mp3);
        memset(mp3, 0, sizeof mp3);
        memcpy(mp3, "ID3\x03\0\0", 6);
        syncsafe(mp3 + 6, tag_body);
        memcpy(mp3 + 10, "APIC", 4);
        mp3[14] = (uint8_t)(f1_len >> 24);
        mp3[15] = (uint8_t)(f1_len >> 16);
        mp3[16] = (uint8_t)(f1_len >> 8);
        mp3[17] = (uint8_t)f1_len;
        memcpy(mp3 + 20, prefix_other, sizeof prefix_other);
        memcpy(mp3 + 20 + sizeof prefix_other, test_cover_png, sizeof test_cover_png);
        memcpy(mp3 + 20 + f1_len, "APIC", 4);
        mp3[20 + f1_len + 4] = (uint8_t)(f2_len >> 24);
        mp3[20 + f1_len + 5] = (uint8_t)(f2_len >> 16);
        mp3[20 + f1_len + 6] = (uint8_t)(f2_len >> 8);
        mp3[20 + f1_len + 7] = (uint8_t)f2_len;
        memcpy(mp3 + 20 + f1_len + 10, prefix_front, sizeof prefix_front);
        mp3_bytes = 10U + tag_body + 4U;
        read_bytes = 0;
        metadata_load("0:/Music/demo.mp3", &metadata);
        assert(metadata.picture_result == METADATA_READY && metadata.picture_format == METADATA_PNG);
        assert(metadata.picture_width == 2 && metadata.picture_height == 2 && handles == 0);
    }

    fixture(1310720U + 1U);
    metadata_load("0:/Music/demo.mp3", &metadata);
    assert(metadata.picture_result == METADATA_LIMIT && read_bytes < 1024 && handles == 0);
    assert(noted_fs_errors == 0U);

    read_error = true;
    noted_fs_errors = 0U;
    last_noted_fs_error = 0U;
    metadata_load("0:/Music/demo.mp3", &metadata);
    assert(metadata.picture_result == METADATA_IO && metadata.lyrics_result == LYRICS_IO);
    assert(metadata.fs_error == FR_DISK_ERR && handles == 0);
    assert(noted_fs_errors == 2U && last_noted_fs_error == FR_DISK_ERR);
    read_error = false;

    seek_error = true;
    noted_fs_errors = 0U;
    last_noted_fs_error = 0U;
    metadata_load("0:/Music/demo.mp3", &metadata);
    assert(metadata.picture_result == METADATA_IO && metadata.lyrics_result == LYRICS_IO);
    assert(metadata.fs_error == FR_DISK_ERR && handles == 0);
    assert(noted_fs_errors == 2U && last_noted_fs_error == FR_DISK_ERR);
    seek_error = false;

    open_error = true;
    noted_fs_errors = 0U;
    last_noted_fs_error = 0U;
    metadata_load("0:/Music/demo.mp3", &metadata);
    assert(metadata.picture_result == METADATA_IO && metadata.lyrics_result == LYRICS_IO);
    assert(metadata.fs_error == FR_DISK_ERR && handles == 0);
    assert(noted_fs_errors == 2U && last_noted_fs_error == FR_DISK_ERR);
    open_error = false;
    test_id3_text_and_uslt();
    test_wav_riff_list_info_and_id3_chunks();
    test_flac_vorbis_comment_and_picture();
    test_m4a_ilst_tags_cover_and_lyrics();
    test_apev2_tags_cover_and_lyrics();
    test_metadata_load_ex_yield_and_abort();
    assert(argc >= 1 && argc <= 3);
    if (argc >= 2) {
        FILE *file = NULL;
        long bytes;
        uint8_t *data;
        assert(fopen_s(&file, argv[1], "rb") == 0);
        assert(fseek(file, 0, SEEK_END) == 0);
        bytes = ftell(file);
        assert(bytes > 0);
        rewind(file);
        data = malloc((size_t)bytes);
        assert(data != NULL && fread(data, 1, (size_t)bytes, file) == (size_t)bytes);
        assert(fclose(file) == 0);
        mp3_data = data;
        mp3_bytes = (size_t)bytes;
        read_error = false;
        read_bytes = 0;
        metadata_load("0:/Music/demo.mp3", &metadata);
        printf("Real MP3 artwork: result=%u format=%u bytes=%lu size=%ux%u fs_error=%lu\n",
               (unsigned int)metadata.picture_result, (unsigned int)metadata.picture_format,
               (unsigned long)metadata.picture_bytes, (unsigned int)metadata.picture_width,
               (unsigned int)metadata.picture_height, (unsigned long)metadata.fs_error);
        assert(fflush(stdout) == 0);
        assert(metadata.picture_result == METADATA_READY && handles == 0);
        assert(text_utf8_valid(metadata.title, strlen(metadata.title)));
        assert(text_utf8_valid(metadata.artist, strlen(metadata.artist)));
        assert(text_utf8_valid(metadata.album, strlen(metadata.album)));
        if (argc == 3) {
            assert(fopen_s(&file, argv[2], "wb") == 0);
            assert(fwrite(&metadata, sizeof metadata, 1, file) == 1 && fclose(file) == 0);
        }
        mp3_data = mp3;
        free(data);
    }
    puts("PASS: embedded APIC, UTF-8 sidecar association, fragmented reads, bounds and metadata I/O faults");
    return 0;
}
