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
static uint8_t mp3[METADATA_PICTURE_CAPACITY + 1024];
static const uint8_t *mp3_data = mp3;
static size_t mp3_bytes;
static const uint8_t lrc[] = "[00:01.00]Music \xE4\xB8\xAD\xE6\x96\x87\n";
static FATFS filesystem;
static unsigned int handles;
static size_t read_bytes;
static bool read_error;

TrackReadResult track_mount(void) { return TRACK_OK; }
uint32_t track_last_error(void) { return 0; }

FRESULT f_open(FIL *file, const TCHAR *path, BYTE mode)
{
    assert(mode == FA_READ);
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

static void flac_picture_fixture(void)
{
    size_t p = 0;
    size_t pic_len = sizeof test_cover_png;
    size_t blk_len = 4U + 4U + 9U + 4U + 16U + 4U + pic_len;
    memset(mp3, 0, sizeof mp3);
    memcpy(mp3 + p, "fLaC", 4); p += 4;
    /* STREAMINFO (34 bytes, not last) */
    mp3[p++] = 0x00U;
    mp3[p++] = 0x00U; mp3[p++] = 0x00U; mp3[p++] = 34U;
    p += 34U;
    /* PICTURE block (type 6, last) */
    mp3[p++] = 0x86U;
    mp3[p++] = (uint8_t)((blk_len >> 16) & 0xFFU);
    mp3[p++] = (uint8_t)((blk_len >> 8) & 0xFFU);
    mp3[p++] = (uint8_t)(blk_len & 0xFFU);
    /* picture type = 3 (front cover) */
    mp3[p++] = 0; mp3[p++] = 0; mp3[p++] = 0; mp3[p++] = 3;
    /* MIME = "image/png" (len 9) */
    mp3[p++] = 0; mp3[p++] = 0; mp3[p++] = 0; mp3[p++] = 9;
    memcpy(mp3 + p, "image/png", 9); p += 9;
    /* description len = 0 */
    mp3[p++] = 0; mp3[p++] = 0; mp3[p++] = 0; mp3[p++] = 0;
    /* width/height/depth/colors = 0 */
    p += 16U;
    /* data length */
    mp3[p++] = (uint8_t)(pic_len >> 24);
    mp3[p++] = (uint8_t)((pic_len >> 16) & 0xFFU);
    mp3[p++] = (uint8_t)((pic_len >> 8) & 0xFFU);
    mp3[p++] = (uint8_t)(pic_len & 0xFFU);
    memcpy(mp3 + p, test_cover_png, pic_len); p += pic_len;
    mp3_bytes = p;
    read_bytes = 0;
}

static void wav_id3_fixture(void)
{
    static const uint8_t prefix[] = {3,'i','m','a','g','e','/','p','n','g',0,3,0};
    size_t id3_len = 20U + sizeof prefix + sizeof test_cover_png;
    size_t p = 0;
    memset(mp3, 0, sizeof mp3);
    memcpy(mp3 + p, "RIFF", 4); p += 4;
    p += 4; /* RIFF size filled below */
    memcpy(mp3 + p, "WAVE", 4); p += 4;
    memcpy(mp3 + p, "id3 ", 4); p += 4;
    mp3[p++] = (uint8_t)(id3_len & 0xFFU);
    mp3[p++] = (uint8_t)((id3_len >> 8) & 0xFFU);
    mp3[p++] = (uint8_t)((id3_len >> 16) & 0xFFU);
    mp3[p++] = (uint8_t)(id3_len >> 24);
    memcpy(mp3 + p, "ID3\x04\0\0", 6);
    syncsafe(mp3 + p + 6, 10U + sizeof prefix + sizeof test_cover_png);
    memcpy(mp3 + p + 10, "APIC", 4);
    syncsafe(mp3 + p + 14, sizeof prefix + sizeof test_cover_png);
    memcpy(mp3 + p + 20, prefix, sizeof prefix);
    memcpy(mp3 + p + 20 + sizeof prefix, test_cover_png, sizeof test_cover_png);
    p += id3_len;
    mp3[4] = (uint8_t)((p - 8U) & 0xFFU);
    mp3[5] = (uint8_t)(((p - 8U) >> 8) & 0xFFU);
    mp3[6] = (uint8_t)(((p - 8U) >> 16) & 0xFFU);
    mp3[7] = (uint8_t)((p - 8U) >> 24);
    mp3_bytes = p;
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
    fixture(METADATA_PICTURE_CAPACITY + 1U);
    metadata_load("0:/Music/demo.mp3", &metadata);
    assert(metadata.picture_result == METADATA_LIMIT && read_bytes < 1024 && handles == 0);
    read_error = true;
    metadata_load("0:/Music/demo.mp3", &metadata);
    assert(metadata.picture_result == METADATA_IO && metadata.lyrics_result == LYRICS_IO);
    assert(metadata.fs_error == FR_DISK_ERR && handles == 0);
    read_error = false;
    flac_picture_fixture();
    metadata_load("0:/Music/demo.flac", &metadata);
    assert(metadata.picture_result == METADATA_READY && metadata.picture_format == METADATA_PNG);
    assert(metadata.picture_bytes == sizeof test_cover_png &&
           memcmp(metadata.picture, test_cover_png, sizeof test_cover_png) == 0 && handles == 0);
    wav_id3_fixture();
    metadata_load("0:/Music/demo.wav", &metadata);
    assert(metadata.picture_result == METADATA_READY && metadata.picture_format == METADATA_PNG);
    assert(metadata.picture_bytes == sizeof test_cover_png &&
           memcmp(metadata.picture, test_cover_png, sizeof test_cover_png) == 0 && handles == 0);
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
