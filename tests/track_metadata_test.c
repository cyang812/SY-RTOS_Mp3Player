#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include "ff.h"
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
    assert(mode == FA_READ);
    if (open_error) return FR_DISK_ERR;
    memset(file, 0, sizeof *file);
    file->obj.fs = &filesystem;
    file->obj.sclust = wcsstr(path, L".lrc") != NULL ? 2 : 1;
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
