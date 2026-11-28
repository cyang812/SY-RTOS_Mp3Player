#include <assert.h>
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include "ff.h"
#include "id3_skip.h"
#include "track_reader.h"

static FATFS *mounted;
static uint32_t mount_calls;
static uint32_t unmount_calls;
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
    expect_chinese_path = false;
    assert(track_unmount() == TRACK_OK);
    mount_calls = 0;
    unmount_calls = 0;
}

FRESULT f_mount(FATFS *fs, const TCHAR *path, BYTE option)
{
    assert(path != NULL && path[0] == '0' && path[1] == ':' && path[2] == 0);
    if (fs == NULL) {
        assert(option == 0);
        unmount_calls++;
        mounted = NULL;
        return mount_result;
    }
    assert(option == 1);
    mount_calls++;
    if (mount_result == FR_OK) {
        mounted = fs;
    }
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

static void persistent_mount_reused_until_disk_error_or_unmount(void)
{
    const uint8_t file[] = {0xFF, 0xFB, 0x90, 0};
    uint8_t output[8];
    size_t count = 99;

    fixture(file, sizeof file);
    assert(track_open("first.mp3") == TRACK_OK);
    assert(track_close() == TRACK_OK);
    assert(track_open("second.mp3") == TRACK_OK);
    assert(track_close() == TRACK_OK);
    assert(mount_calls == 1 && unmount_calls == 0);
    assert(track_mount() == TRACK_OK);
    assert(mount_calls == 1 && unmount_calls == 0);

    assert(track_open("second.mp3") == TRACK_OK);
    assert(track_mount() == TRACK_IO_ERROR && track_last_error() == FR_LOCKED);
    assert(track_ensure_mounted() == TRACK_OK);
    assert(track_unmount() == TRACK_IO_ERROR && track_last_error() == FR_LOCKED);
    assert(mount_calls == 1 && unmount_calls == 0);

    read_result = FR_DISK_ERR;
    assert(track_read(output, sizeof output, &count) == TRACK_IO_ERROR);
    assert(count == 0 && track_last_error() == FR_DISK_ERR);
    read_result = FR_OK;
    assert(track_close() == TRACK_OK);
    assert(track_open("second.mp3") == TRACK_OK);
    assert(mount_calls == 2 && unmount_calls == 0);
    assert(track_close() == TRACK_OK);

    assert(track_unmount() == TRACK_OK);
    assert(unmount_calls == 1);
    assert(track_unmount() == TRACK_OK);
    assert(unmount_calls == 1);
    assert(track_open("third.mp3") == TRACK_OK);
    assert(mount_calls == 3 && unmount_calls == 1);
    assert(track_close() == TRACK_OK);

    open_result = FR_NO_FILE;
    assert(track_open("missing.mp3") == TRACK_NOT_FOUND);
    open_result = FR_OK;
    assert(track_open("third.mp3") == TRACK_OK);
    assert(mount_calls == 3);
    assert(track_close() == TRACK_OK);

    open_result = FR_INT_ERR;
    assert(track_open("corrupt.mp3") == TRACK_IO_ERROR);
    open_result = FR_OK;
    assert(track_open("third.mp3") == TRACK_OK);
    assert(mount_calls == 4);
    assert(track_close() == TRACK_OK);

    track_note_fs_error(FR_NO_FILE);
    track_note_fs_error(FR_NO_PATH);
    assert(track_open("third.mp3") == TRACK_OK);
    assert(mount_calls == 4);
    assert(track_close() == TRACK_OK);

    track_note_fs_error(FR_DISK_ERR);
    assert(track_open("third.mp3") == TRACK_OK);
    assert(mount_calls == 5);
    assert(track_close() == TRACK_OK);

    track_note_fs_error(FR_NOT_READY);
    assert(track_mount() == TRACK_OK);
    assert(mount_calls == 6);

    track_note_fs_error(FR_INVALID_DRIVE);
    assert(track_mount() == TRACK_OK);
    assert(mount_calls == 7);

    track_note_fs_error(FR_INT_ERR);
    assert(track_mount() == TRACK_OK);
    assert(mount_calls == 8);
}

int main(void)
{
    large_artwork_is_skipped_not_buffered();
    short_reads_preserve_the_untagged_prefix();
    failures_are_not_eof();
    persistent_mount_reused_until_disk_error_or_unmount();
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
