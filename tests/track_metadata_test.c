#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>
#include "ff.h"
#include "track_reader.h"
#include "track_metadata.h"
#include "cover_fixture.h"

static TrackMetadata metadata;
static uint8_t mp3[METADATA_PICTURE_CAPACITY + 1024];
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
    const uint8_t *source = file->obj.sclust == 2 ? lrc : mp3;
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

int main(void)
{
    fixture(sizeof test_cover_png);
    metadata_load("0:/Music/demo.mp3", &metadata);
    assert(metadata.picture_result == METADATA_READY && metadata.picture_format == METADATA_PNG);
    assert(metadata.picture_width == 2 && metadata.picture_height == 2);
    assert(metadata.picture_bytes == sizeof test_cover_png &&
           memcmp(metadata.picture, test_cover_png, sizeof test_cover_png) == 0);
    assert(metadata.lyrics_result == LYRICS_OK && metadata.lyrics.count == 1 && handles == 0);
    assert(strcmp(metadata.lyrics.text, "Music \xE4\xB8\xAD\xE6\x96\x87") == 0);
    fixture(METADATA_PICTURE_CAPACITY + 1U);
    metadata_load("0:/Music/demo.mp3", &metadata);
    assert(metadata.picture_result == METADATA_LIMIT && read_bytes < 1024 && handles == 0);
    read_error = true;
    metadata_load("0:/Music/demo.mp3", &metadata);
    assert(metadata.picture_result == METADATA_IO && metadata.lyrics_result == LYRICS_IO);
    assert(metadata.fs_error == FR_DISK_ERR && handles == 0);
    puts("PASS: embedded APIC, UTF-8 sidecar association, fragmented reads, bounds and metadata I/O faults");
    return 0;
}
