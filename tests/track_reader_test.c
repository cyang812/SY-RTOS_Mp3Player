#include <assert.h>
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include "ff.h"
#include "id3_skip.h"
#include "track_reader.h"

static FATFS *mounted;
static const uint8_t *contents;
static size_t length;
static UINT max_read;
static size_t bytes_read;
static FRESULT mount_result;
static FRESULT open_result;
static FRESULT read_result;
static FRESULT seek_result;
static FRESULT close_result;
static bool expect_chinese_path;

static void fixture(const uint8_t *data, size_t size)
{
    contents = data;
    length = size;
    max_read = UINT_MAX;
    bytes_read = 0;
    mount_result = FR_OK;
    open_result = FR_OK;
    read_result = FR_OK;
    seek_result = FR_OK;
    close_result = FR_OK;
}

FRESULT f_mount(FATFS *fs, const TCHAR *path, BYTE option)
{
    assert(path[0] == '0' && path[1] == ':' && path[2] == 0 && option == 1);
    mounted = fs;
    return mount_result;
}

FRESULT f_open(FIL *file, const TCHAR *path, BYTE mode)
{
    assert(path != NULL && mode == FA_READ);
    if (expect_chinese_path) {
        assert((uint32_t)path[0] == 0x97F3U && (uint32_t)path[1] == 0x4E50U);
        assert(path[2] == '.' && path[3] == 'm');
    }
    memset(file, 0, sizeof *file);
    file->obj.fs = mounted;
    file->obj.objsize = (FSIZE_t)length;
    return open_result;
}

FRESULT f_read(FIL *file, void *data, UINT requested, UINT *actual)
{
    size_t take = length - file->fptr;
    *actual = 0;
    if (read_result != FR_OK) {
        return read_result;
    }
    if (take > requested) {
        take = requested;
    }
    if (take > max_read) {
        take = max_read;
    }
    memcpy(data, contents + file->fptr, take);
    file->fptr += (FSIZE_t)take;
    bytes_read += take;
    *actual = (UINT)take;
    return FR_OK;
}

FRESULT f_lseek(FIL *file, FSIZE_t offset)
{
    if (seek_result != FR_OK) {
        return seek_result;
    }
    assert(offset <= length);
    file->fptr = offset;
    return FR_OK;
}

FRESULT f_close(FIL *file)
{
    file->obj.fs = NULL;
    return close_result;
}

static void large_artwork_is_skipped_not_buffered(void)
{
    static uint8_t file[65550];
    const uint8_t header[] = {'I', 'D', '3', 4, 0, 0, 0, 4, 0, 0};
    const uint8_t payload[] = {0xFF, 0xFB, 0x90, 0};
    uint8_t output[8];
    size_t count = 99;

    memcpy(file, header, sizeof header);
    memcpy(file + 65546, payload, sizeof payload);
    fixture(file, sizeof file);
    assert(track_open("demo.mp3") == TRACK_OK);
    assert(track_read(output, sizeof output, &count) == TRACK_OK);
    assert(count == 4 && memcmp(output, payload, 4) == 0);
    assert(bytes_read == 14);
    assert(track_read(output, sizeof output, &count) == TRACK_EOF);
    assert(count == 0);
    assert(track_close() == TRACK_OK);
}

static void short_reads_preserve_the_untagged_prefix(void)
{
    const uint8_t file[] = {0xFF, 0xFB, 0x90, 0, 10, 20, 30, 40};
    uint8_t output[8];
    size_t used = 0;
    size_t count;

    fixture(file, sizeof file);
    max_read = 2;
    assert(track_open("demo.mp3") == TRACK_OK);
    while (used < sizeof output) {
        assert(track_read(output + used, sizeof output - used, &count) == TRACK_OK);
        assert(count > 0 && count <= 2);
        used += count;
    }
    assert(memcmp(output, file, sizeof file) == 0);
    assert(track_read(output, sizeof output, &count) == TRACK_EOF && count == 0);
    assert(track_close() == TRACK_OK);
}

static void failures_are_not_eof(void)
{
    const uint8_t file[] = {0xFF, 0xFB, 0x90, 0};
    uint8_t output[8];
    size_t count = 99;

    fixture(file, sizeof file);
    mount_result = FR_NOT_READY;
    assert(track_open("demo.mp3") == TRACK_NO_MEDIA);
    assert(track_last_error() == FR_NOT_READY);
    assert(track_close() == TRACK_OK);

    fixture(file, sizeof file);
    open_result = FR_NO_FILE;
    assert(track_open("missing.mp3") == TRACK_NOT_FOUND);
    assert(track_close() == TRACK_OK);

    fixture(file, sizeof file);
    assert(track_open("demo.mp3") == TRACK_OK);
    read_result = FR_DISK_ERR;
    assert(track_read(output, sizeof output, &count) == TRACK_IO_ERROR);
    assert(count == 0 && track_last_error() == FR_DISK_ERR);
    assert(track_close() == TRACK_OK);

    fixture(file, sizeof file);
    seek_result = FR_DISK_ERR;
    assert(track_open("demo.mp3") == TRACK_IO_ERROR);
    assert(track_close() == TRACK_OK);
}

int main(void)
{
    large_artwork_is_skipped_not_buffered();
    short_reads_preserve_the_untagged_prefix();
    failures_are_not_eof();
    {
        const uint8_t data[] = {0xFF, 0xFB, 0x90, 0};
        fixture(data, sizeof data);
        expect_chinese_path = true;
        assert(track_open("\xE9\x9F\xB3\xE4\xB9\x90.mp3") == TRACK_OK);
        assert(track_close() == TRACK_OK);
    }
    puts("PASS: track reader seek, fragmented reads, EOF, and errors");
    return 0;
}
