#include "track_reader.h"
#include <stdbool.h>
#include <limits.h>
#include "ff.h"
#include "id3_skip.h"
#include "filesystem_path.h"
#include "player_config.h"

#if _FS_EXFAT != 0
#error "The Phase 1 track reader requires 32-bit FAT file sizes."
#endif

static const TCHAR drive[] = {'0', ':', 0};
static FATFS filesystem;
static FIL file;
static bool mounted;
static bool opened;
static uint32_t last_error;
static TCHAR native_path[PLAYER_PATH_CAPACITY];

#if _USE_LFN == 0 || _LFN_UNICODE == 0
#error "The library requires Unicode long filenames."
#endif

void track_note_fs_error(uint32_t error)
{
    FRESULT fs_error = (FRESULT)error;
    if (fs_error == FR_DISK_ERR || fs_error == FR_NOT_READY ||
        fs_error == FR_INVALID_DRIVE || fs_error == FR_INT_ERR) {
        mounted = false;
    }
}

static TrackReadResult record_error(FRESULT error)
{
    last_error = (uint32_t)error;
    track_note_fs_error((uint32_t)error);
    if (error == FR_NOT_READY || error == FR_INVALID_DRIVE) {
        return TRACK_NO_MEDIA;
    }
    if (error == FR_NO_FILE || error == FR_NO_PATH) {
        return TRACK_NOT_FOUND;
    }
    return TRACK_IO_ERROR;
}

TrackReadResult track_mount(void)
{
    FRESULT result;
    if (opened) {
        return record_error(FR_LOCKED);
    }
    if (mounted) {
        return TRACK_OK;
    }
    result = f_mount(&filesystem, drive, 1);
    if (result != FR_OK) {
        return record_error(result);
    }
    mounted = true;
    return TRACK_OK;
}

TrackReadResult track_ensure_mounted(void)
{
    return mounted ? TRACK_OK : track_mount();
}

TrackReadResult track_unmount(void)
{
    FRESULT result;
    if (opened) {
        return record_error(FR_LOCKED);
    }
    if (!mounted) {
        return TRACK_OK;
    }
    result = f_mount(NULL, drive, 0);
    mounted = false;
    return result == FR_OK ? TRACK_OK : record_error(result);
}

TrackReadResult track_open(const char *path)
{
    uint8_t header[10];
    UINT used = 0;
    UINT needed;
    uint32_t offset;
    uint32_t file_size;
    FRESULT result;
    Id3SkipResult tag;

    if (path == NULL) {
        return record_error(FR_INVALID_PARAMETER);
    }
    if (opened) {
        return record_error(FR_LOCKED);
    }
    last_error = 0;
    if (filesystem_path_encode(path, native_path, PLAYER_PATH_CAPACITY) != TEXT_OK) {
        return record_error(FR_INVALID_NAME);
    }
    if (track_mount() != TRACK_OK) {
        return record_error((FRESULT)last_error);
    }
    result = f_open(&file, native_path, FA_READ);
    if (result != FR_OK) {
        return record_error(result);
    }
    opened = true;
    file_size = (uint32_t)f_size(&file);
    needed = file_size < sizeof header ? (UINT)file_size : (UINT)sizeof header;
    while (used < needed) {
        UINT got = 0;
        result = f_read(&file, header + used, needed - used, &got);
        if (result != FR_OK) {
            return record_error(result);
        }
        if (got == 0) {
            return record_error(FR_INT_ERR);
        }
        used += got;
    }
    tag = id3_audio_offset(header, used, file_size, &offset);
    if (tag != ID3_SKIP_OK) {
        last_error = (uint32_t)tag;
        return TRACK_BAD_TAG;
    }
    result = f_lseek(&file, (FSIZE_t)offset);
    if (result != FR_OK) {
        return record_error(result);
    }
    if (f_tell(&file) != offset) {
        return record_error(FR_INT_ERR);
    }
    return TRACK_OK;
}

TrackReadResult track_read(uint8_t *dst, size_t capacity, size_t *count)
{
    UINT got = 0;
    FRESULT result;
    if (count != NULL) {
        *count = 0;
    }
    if (!opened || dst == NULL || count == NULL || capacity == 0) {
        return record_error(FR_INVALID_PARAMETER);
    }
#if SIZE_MAX > UINT_MAX
    if (capacity > UINT_MAX) {
        return record_error(FR_INVALID_PARAMETER);
    }
#endif
    result = f_read(&file, dst, (UINT)capacity, &got);
    if (result != FR_OK) {
        return record_error(result);
    }
    if (got == 0) {
        return f_eof(&file) ? TRACK_EOF : record_error(FR_INT_ERR);
    }
    *count = got;
    return TRACK_OK;
}

TrackReadResult track_close(void)
{
    FRESULT result;
    if (!opened) {
        return TRACK_OK;
    }
    result = f_close(&file);
    opened = false;
    return result == FR_OK ? TRACK_OK : record_error(result);
}

uint32_t track_last_error(void)
{
    return last_error;
}
