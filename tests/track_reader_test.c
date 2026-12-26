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
static FRESULT getfree_result;
static FRESULT mkdir_result;
static FRESULT write_result;
static FRESULT sync_result;
static FRESULT unlink_result;
static FRESULT rename_result;
static FRESULT rename_first_result;
static bool expect_chinese_path;
static uint32_t getfree_calls;
static uint32_t mkdir_calls;
static uint32_t open_write_calls;
static uint32_t write_calls;
static uint32_t sync_calls;
static uint32_t close_calls;
static uint32_t unlink_calls;
static uint32_t rename_calls;
static DWORD mock_free_clusters;
static FATFS mock_fs_info;
static UINT max_write;
static uint8_t written_data[256];
static size_t written_len;
static TCHAR last_mkdir_path[128];
static TCHAR last_open_path[128];
static TCHAR last_unlink_path[128];
static TCHAR last_rename_old[128];
static TCHAR last_rename_new[128];
static BYTE last_open_mode;
static char sd_op_log[64];
static size_t sd_op_log_len;

static void log_sd_op(char op)
{
    if (sd_op_log_len + 1U < sizeof sd_op_log) {
        sd_op_log[sd_op_log_len++] = op;
        sd_op_log[sd_op_log_len] = '\0';
    }
}

static void copy_tchar_str(TCHAR *dst, size_t cap, const TCHAR *src)
{
    size_t i = 0U;
    assert(src != NULL);
    while (i + 1U < cap && src[i] != 0) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = 0;
}

static void fixture(const uint8_t *data, size_t size)
{
    contents = data;
    length = size;
    max_read = UINT_MAX;
    max_write = UINT_MAX;
    bytes_read = 0;
    written_len = 0;
    memset(written_data, 0, sizeof written_data);
    memset(last_mkdir_path, 0, sizeof last_mkdir_path);
    memset(last_open_path, 0, sizeof last_open_path);
    memset(last_unlink_path, 0, sizeof last_unlink_path);
    memset(last_rename_old, 0, sizeof last_rename_old);
    memset(last_rename_new, 0, sizeof last_rename_new);
    last_open_mode = 0;
    sd_op_log_len = 0;
    sd_op_log[0] = '\0';
    mount_result = FR_OK;
    open_result = FR_OK;
    read_result = FR_OK;
    seek_result = FR_OK;
    close_result = FR_OK;
    getfree_result = FR_OK;
    mkdir_result = FR_OK;
    write_result = FR_OK;
    sync_result = FR_OK;
    unlink_result = FR_OK;
    rename_result = FR_OK;
    rename_first_result = FR_OK;
    mock_free_clusters = 0U;
    memset(&mock_fs_info, 0, sizeof mock_fs_info);
    mock_fs_info.csize = 64U;
    mock_fs_info.n_fatent = 1002U;
    getfree_calls = 0;
    mkdir_calls = 0;
    open_write_calls = 0;
    write_calls = 0;
    sync_calls = 0;
    close_calls = 0;
    unlink_calls = 0;
    rename_calls = 0;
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
    assert(path != NULL);
    assert(mode == FA_READ || mode == (FA_CREATE_ALWAYS | FA_WRITE));
    last_open_mode = mode;
    copy_tchar_str(last_open_path, sizeof last_open_path / sizeof last_open_path[0], path);
    if (mode == (FA_CREATE_ALWAYS | FA_WRITE)) {
        open_write_calls++;
        log_sd_op('O');
    } else if (expect_chinese_path) {
        assert((uint32_t)path[0] == 0x97F3U && (uint32_t)path[1] == 0x4E50U);
        assert(path[2] == '.' && path[3] == 'm');
    }
    if (open_result != FR_OK) {
        return open_result;
    }
    memset(file, 0, sizeof *file);
    file->obj.fs = mounted;
    file->obj.objsize = (mode == FA_READ) ? (FSIZE_t)length : 0U;
    return FR_OK;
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
    close_calls++;
    log_sd_op('C');
    file->obj.fs = NULL;
    return close_result;
}

FRESULT f_getfree(const TCHAR *path, DWORD *nclst, FATFS **fatfs)
{
    assert(path != NULL && path[0] == '0' && path[1] == ':' && path[2] == 0);
    assert(nclst != NULL && fatfs != NULL);
    getfree_calls++;
    if (getfree_result != FR_OK) {
        return getfree_result;
    }
    *nclst = mock_free_clusters;
    *fatfs = &mock_fs_info;
    return FR_OK;
}

FRESULT f_mkdir(const TCHAR *path)
{
    mkdir_calls++;
    copy_tchar_str(last_mkdir_path, sizeof last_mkdir_path / sizeof last_mkdir_path[0], path);
    log_sd_op('M');
    return mkdir_result;
}

FRESULT f_write(FIL *file, const void *data, UINT requested, UINT *actual)
{
    UINT take = requested;
    (void)file;
    assert(data != NULL && actual != NULL);
    write_calls++;
    log_sd_op('W');
    *actual = 0U;
    if (write_result != FR_OK) {
        return write_result;
    }
    if (take > max_write) {
        take = max_write;
    }
    if (written_len + (size_t)take <= sizeof written_data) {
        memcpy(written_data + written_len, data, take);
    }
    written_len += (size_t)take;
    file->fptr += (FSIZE_t)take;
    *actual = take;
    return FR_OK;
}

FRESULT f_sync(FIL *file)
{
    (void)file;
    sync_calls++;
    log_sd_op('S');
    return sync_result;
}

FRESULT f_unlink(const TCHAR *path)
{
    unlink_calls++;
    copy_tchar_str(last_unlink_path, sizeof last_unlink_path / sizeof last_unlink_path[0], path);
    log_sd_op('U');
    return unlink_result;
}

FRESULT f_rename(const TCHAR *old_path, const TCHAR *new_path)
{
    rename_calls++;
    copy_tchar_str(last_rename_old, sizeof last_rename_old / sizeof last_rename_old[0], old_path);
    copy_tchar_str(last_rename_new, sizeof last_rename_new / sizeof last_rename_new[0], new_path);
    log_sd_op('R');
    if (rename_calls == 1U && rename_first_result != FR_OK) {
        return rename_first_result;
    }
    return rename_result;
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

static void write_be32(uint8_t *dst, uint32_t value)
{
    dst[0] = (uint8_t)(value >> 24);
    dst[1] = (uint8_t)(value >> 16);
    dst[2] = (uint8_t)(value >> 8);
    dst[3] = (uint8_t)value;
}

static void xing_info_header_duration_and_nonlinear_toc_seek(void)
{
    static uint8_t data[40010];
    static uint8_t chunk[2048];
    const uint8_t id3[] = {'I', 'D', '3', 4, 0, 0, 0, 0, 0, 0};
    const uint8_t marker_25pct[] = {0xDE, 0xAD, 0xBE, 0xEF};
    const uint8_t marker_interp[] = {0xCA, 0xFE, 0xBA, 0xBE};
    uint8_t probe[4];
    size_t count = 0;
    uint32_t landed = 0;
    TrackStreamInfo info;
    uint32_t i;

    memset(data, 0, sizeof data);
    memcpy(data, id3, sizeof id3);
    /* 44100 Hz stereo 320 kbps MPEG-1 Layer III frame at audio_offset = 10 */
    data[10] = 0xFFU;
    data[11] = 0xFBU;
    data[12] = 0xE0U;
    data[13] = 0x00U;
    /* "Info" at 10 + 4 + 32 = 46 */
    memcpy(data + 46, "Info", 4);
    write_be32(data + 50, 0x07U);
    write_be32(data + 54, 1000U);
    write_be32(data + 58, 40000U);
    for (i = 0; i < 100U; i++) {
        data[62U + i] = (uint8_t)((i * i * 256U) / 10000U);
    }
    memcpy(data + 10010, marker_25pct, sizeof marker_25pct);
    memcpy(data + 10166, marker_interp, sizeof marker_interp);

    /* Opportunistic probe via track_read: zero extra f_read calls */
    fixture(data, sizeof data);
    assert(track_open("xing.mp3") == TRACK_OK);
    assert(bytes_read == 10);
    assert(track_read(chunk, sizeof chunk, &count) == TRACK_OK);
    assert(count == sizeof chunk && bytes_read == 10 + sizeof chunk);
    track_get_stream_info(&info);
    assert(bytes_read == 10 + sizeof chunk);
    assert(info.sample_rate == 44100U);
    assert(info.duration_ms == 26122U);
    assert(info.seekable);

    /* 50% time (13061 ms) -> toc[50] = 64 -> 25% of 40000 = 10000 (+ 10 = 10010) */
    assert(track_seek_ms(13061U, &landed) == TRACK_OK);
    assert(landed == 13061U);
    assert(track_read(probe, sizeof probe, &count) == TRACK_OK);
    assert(count == 4 && memcmp(probe, marker_25pct, 4) == 0);

    /* Mid-bucket Q8 interpolation: 13192 ms -> idx=50, frac=128 -> 10 + 10156 = 10166 */
    assert(track_seek_ms(13192U, &landed) == TRACK_OK);
    assert(landed == 13192U);
    assert(track_read(probe, sizeof probe, &count) == TRACK_OK);
    assert(count == 4 && memcmp(probe, marker_interp, 4) == 0);

    /* Target beyond duration clamps to duration_ms and EOF */
    assert(track_seek_ms(50000U, &landed) == TRACK_OK);
    assert(landed == 26122U);
    assert(track_read(probe, sizeof probe, &count) == TRACK_EOF);
    assert(track_close() == TRACK_OK);

    /* Seek before probe completes triggers ensure_stream_probed() safely */
    /* Also verify mono ("Xing" at 4 + 17 = 21) */
    memset(data + 14, 0, 200);
    data[13] = 0xC0U;
    memcpy(data + 31, "Xing", 4);
    write_be32(data + 35, 0x07U);
    write_be32(data + 39, 1000U);
    write_be32(data + 43, 40000U);
    for (i = 0; i < 100U; i++) {
        data[47U + i] = (uint8_t)((i * i * 256U) / 10000U);
    }
    fixture(data, sizeof data);
    assert(track_open("xing_mono.mp3") == TRACK_OK);
    assert(track_read(chunk, 32, &count) == TRACK_OK && count == 32);
    assert(track_seek_ms(13061U, &landed) == TRACK_OK && landed == 13061U);
    assert(track_read(probe, sizeof probe, &count) == TRACK_OK);
    assert(count == 4 && memcmp(probe, marker_25pct, 4) == 0);
    track_get_stream_info(&info);
    assert(info.sample_rate == 44100U && info.duration_ms == 26122U && info.seekable);
    assert(track_close() == TRACK_OK);

    /* CRC-protected MPEG-1 frame (0xFF 0xFA -> 2-byte CRC after 4-byte header) shifts Xing by +2 bytes. */
    memset(data + 14, 0, 200);
    data[11] = 0xFAU;
    data[12] = 0xE0U;
    data[13] = 0x00U;
    memcpy(data + 10U + 6U + 32U, "Xing", 4);
    write_be32(data + 10U + 6U + 36U, 0x03U);
    write_be32(data + 10U + 6U + 40U, 1000U);
    write_be32(data + 10U + 6U + 44U, 40000U);
    fixture(data, sizeof data);
    assert(track_open("xing_crc.mp3") == TRACK_OK);
    track_get_stream_info(&info);
    assert(info.sample_rate == 44100U && info.duration_ms == 26122U && info.seekable);
    assert(track_close() == TRACK_OK);
}

static void vbri_header_duration_and_linear_seek(void)
{
    static uint8_t data[24000];
    const uint8_t hdr[] = {0xFFU, 0xFBU, 0x94U, 0x00U};
    const uint8_t marker[] = {0x11, 0x22, 0x33, 0x44};
    uint8_t probe[4];
    size_t count = 0;
    uint32_t landed = 0;
    TrackStreamInfo info;

    memset(data, 0, sizeof data);
    /* 48000 Hz stereo 128 kbps MPEG-1 Layer III frame at offset 0 */
    memcpy(data, hdr, sizeof hdr);
    /* "VBRI" at offset 4 + 32 = 36 */
    memcpy(data + 36, "VBRI", 4);
    write_be32(data + 46, 24000U);
    write_be32(data + 50, 500U);
    memcpy(data + 12000, marker, sizeof marker);

    fixture(data, sizeof data);
    assert(track_open("vbri.mp3") == TRACK_OK);
    /* On-demand probe before first track_read preserves file read cursor at 0 */
    track_get_stream_info(&info);
    assert(info.sample_rate == 48000U);
    assert(info.duration_ms == 12000U);
    assert(info.seekable);
    assert(track_read(probe, sizeof probe, &count) == TRACK_OK);
    assert(count == 4 && memcmp(probe, hdr, 4) == 0);

    assert(track_seek_ms(6000U, &landed) == TRACK_OK);
    assert(landed == 6000U);
    assert(track_read(probe, sizeof probe, &count) == TRACK_OK);
    assert(count == 4 && memcmp(probe, marker, 4) == 0);
    assert(track_close() == TRACK_OK);
}

static void cbr_duration_excludes_id3v1_tag_and_seeks_linearly(void)
{
    static uint8_t data[16158];
    static uint8_t chunk[2048];
    const uint8_t id3[] = {'I', 'D', '3', 4, 0, 0, 0, 0, 0, 20};
    const uint8_t hdr[] = {0xFFU, 0xFBU, 0x90U, 0x00U};
    const uint8_t marker[] = {0x55, 0x66, 0x77, 0x88};
    uint8_t probe[4];
    size_t count = 0;
    uint32_t landed = 0;
    TrackStreamInfo info;

    memset(data, 0, sizeof data);
    /* audio_offset = 10 + 20 = 30; 16000 audio bytes + 128-byte ID3v1 "TAG" */
    memcpy(data, id3, sizeof id3);
    memcpy(data + 30, hdr, sizeof hdr);
    memcpy(data + 30 + 8000, marker, sizeof marker);
    memcpy(data + 30 + 16000, "TAG", 3);

    fixture(data, sizeof data);
    assert(track_open("cbr.mp3") == TRACK_OK);
    track_get_stream_info(&info);
    assert(info.sample_rate == 44100U);
    assert(info.duration_ms == 1000U);
    assert(info.seekable);

    assert(track_seek_ms(500U, &landed) == TRACK_OK);
    assert(landed == 500U);
    assert(track_read(probe, sizeof probe, &count) == TRACK_OK);
    assert(count == 4 && memcmp(probe, marker, 4) == 0);
    assert(track_close() == TRACK_OK);

    /* Also verify ID3v1 "TAG" is still excluded when track_read(2048) runs first */
    fixture(data, sizeof data);
    assert(track_open("cbr.mp3") == TRACK_OK);
    assert(track_read(chunk, sizeof chunk, &count) == TRACK_OK);
    assert(count == sizeof chunk && bytes_read == 10 + sizeof chunk);
    track_get_stream_info(&info);
    assert(info.sample_rate == 44100U);
    assert(info.duration_ms == 1000U);
    assert(info.seekable);
    assert(track_close() == TRACK_OK);
}

static void unseekable_and_closed_streams_fail_safely(void)
{
    static uint8_t short_frame[200];
    static uint8_t non_mpeg[512];
    const uint8_t tiny[] = {0xFFU, 0xFBU, 0x90U, 0x00U};
    uint32_t landed = 99U;
    TrackStreamInfo info;

    /* Closed state */
    fixture(tiny, sizeof tiny);
    track_get_stream_info(&info);
    assert(!info.seekable && info.duration_ms == 0U && info.sample_rate == 0U);
    assert(track_seek_ms(0U, &landed) == TRACK_IO_ERROR);
    assert(landed == 0U && track_last_error() == FR_INVALID_PARAMETER);

    /* Tiny 4-byte payload (< 417-byte frame size, 0 ms duration) */
    assert(track_open("tiny.mp3") == TRACK_OK);
    track_get_stream_info(&info);
    assert(!info.seekable && info.duration_ms == 0U);
    assert(track_seek_ms(0U, &landed) == TRACK_IO_ERROR);
    assert(track_last_error() == FR_INVALID_PARAMETER);
    assert(track_close() == TRACK_OK);

    /* Truncated single frame (200 bytes < 417-byte frame size) */
    memset(short_frame, 0, sizeof short_frame);
    memcpy(short_frame, tiny, sizeof tiny);
    fixture(short_frame, sizeof short_frame);
    assert(track_open("truncated.mp3") == TRACK_OK);
    track_get_stream_info(&info);
    assert(!info.seekable && info.duration_ms == 0U);
    assert(track_seek_ms(10U, &landed) == TRACK_IO_ERROR);
    assert(track_last_error() == FR_INVALID_PARAMETER);
    assert(track_close() == TRACK_OK);

    /* Non-MPEG payload ("abcd...") */
    memset(non_mpeg, 'a', sizeof non_mpeg);
    memcpy(non_mpeg, "abcd", 4);
    fixture(non_mpeg, sizeof non_mpeg);
    assert(track_open("junk.mp3") == TRACK_OK);
    track_get_stream_info(&info);
    assert(!info.seekable && info.duration_ms == 0U && info.sample_rate == 0U);
    assert(track_seek_ms(100U, &landed) == TRACK_IO_ERROR);
    assert(track_last_error() == FR_INVALID_PARAMETER);
    assert(track_close() == TRACK_OK);
}

static void write_le16(uint8_t *dst, uint16_t value)
{
    dst[0] = (uint8_t)(value & 0xFFU);
    dst[1] = (uint8_t)(value >> 8);
}

static void write_le32(uint8_t *dst, uint32_t value)
{
    dst[0] = (uint8_t)(value & 0xFFU);
    dst[1] = (uint8_t)((value >> 8) & 0xFFU);
    dst[2] = (uint8_t)((value >> 16) & 0xFFU);
    dst[3] = (uint8_t)((value >> 24) & 0xFFU);
}

static void riff_wave_pcm_extensible_padding_eof_clamp_and_seek(void)
{
    static uint8_t wav[40000];
    static uint8_t chunk[2048];
    static const uint8_t pcm_guid[16] = {
        0x01U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x10U, 0x00U,
        0x80U, 0x00U, 0x00U, 0xAAU, 0x00U, 0x38U, 0x9BU, 0x71U
    };
    const uint8_t frame_marker[] = {0x34U, 0x12U, 0x78U, 0x56U};
    uint8_t probe[4];
    size_t pos;
    size_t data_offset;
    size_t total_read;
    size_t count = 0U;
    uint32_t landed = 0U;
    TrackStreamInfo info;

    /* 1. WAVE_FORMAT_PCM (22050 Hz stereo 16-bit -> 44100 Hz DAC), JUNK + odd LIST before data,
     *    trailing LIST + ID3 after data (Review Focus #1 & #2). */
    memset(wav, 0xEE, sizeof wav);
    memcpy(wav, "RIFF", 4U);
    memcpy(wav + 8U, "WAVE", 4U);
    pos = 12U;

    /* JUNK chunk (6 bytes) */
    memcpy(wav + pos, "JUNK", 4U);
    write_le32(wav + pos + 4U, 6U);
    memset(wav + pos + 8U, 0, 6U);
    pos += 8U + 6U;

    /* fmt chunk (16 bytes: PCM, stereo, 22050 Hz, block_align=4, 16-bit) */
    memcpy(wav + pos, "fmt ", 4U);
    write_le32(wav + pos + 4U, 16U);
    write_le16(wav + pos + 8U, 1U);
    write_le16(wav + pos + 10U, 2U);
    write_le32(wav + pos + 12U, 22050U);
    write_le32(wav + pos + 16U, 22050U * 4U);
    write_le16(wav + pos + 20U, 4U);
    write_le16(wav + pos + 22U, 16U);
    pos += 8U + 16U;

    /* Odd-sized LIST chunk (13 bytes + 1 word-alignment pad byte) before data */
    memcpy(wav + pos, "LIST", 4U);
    write_le32(wav + pos + 4U, 13U);
    memcpy(wav + pos + 8U, "INFOINAM\x01\x00\x00\x00X", 13U);
    wav[pos + 8U + 13U] = 0U; /* pad byte */
    pos += 8U + 13U + 1U;

    /* data chunk: 8820 stereo frames = 35280 bytes = 400 ms */
    memcpy(wav + pos, "data", 4U);
    write_le32(wav + pos + 4U, 35280U);
    data_offset = pos + 8U;
    memset(wav + data_offset, 0x11, 35280U);
    /* Frame for 133 ms: (133 * 22050) / 1000 = 2932 -> byte offset 2932 * 4 = 11728 */
    memcpy(wav + data_offset + 2932U * 4U, frame_marker, sizeof frame_marker);
    pos = data_offset + 35280U;

    /* Trailing LIST + ID3 metadata chunks filled with 0xAA/0xBB (must NEVER be read as PCM!) */
    memcpy(wav + pos, "LIST", 4U);
    write_le32(wav + pos + 4U, 24U);
    memset(wav + pos + 8U, 0xAA, 24U);
    pos += 8U + 24U;
    memcpy(wav + pos, "ID3 ", 4U);
    write_le32(wav + pos + 4U, 40U);
    memset(wav + pos + 8U, 0xBB, 40U);
    pos += 8U + 40U;
    write_le32(wav + 4U, (uint32_t)(pos - 8U));

    fixture(wav, pos);
    assert(track_open("clip.wav") == TRACK_OK);
    track_get_stream_info(&info);
    assert(info.codec == TRACK_CODEC_WAV);
    assert(info.sample_rate == 44100U && info.source_sample_rate == 22050U);
    assert(info.channels == 2U && info.bits_per_sample == 16U && info.block_align == 4U);
    assert(info.bitrate_bps == 22050U * 2U * 16U);
    assert(info.duration_ms == 400U && info.seekable);

    /* Review Focus #1: track_read clamps strictly to data chunk end */
    total_read = 0U;
    while (track_read(chunk, sizeof chunk, &count) == TRACK_OK) {
        size_t k;
        assert(count > 0U);
        for (k = 0U; k < count; ++k) {
            assert(chunk[k] != 0xAAU && chunk[k] != 0xBBU);
        }
        total_read += count;
    }
    assert(total_read == 35280U);
    assert(track_read(chunk, sizeof chunk, &count) == TRACK_EOF && count == 0U);

    /* Review Focus #2: track_seek_ms snaps to exact block_align boundary */
    assert(track_seek_ms(133U, &landed) == TRACK_OK);
    assert(landed == (uint32_t)((2932ULL * 1000ULL) / 22050ULL));
    assert(track_read(probe, sizeof probe, &count) == TRACK_OK);
    assert(count == 4U && memcmp(probe, frame_marker, 4U) == 0);

    assert(track_seek_ms(9999U, &landed) == TRACK_OK);
    assert(landed == 400U);
    assert(track_read(probe, sizeof probe, &count) == TRACK_EOF && count == 0U);
    assert(track_close() == TRACK_OK);

    /* 2. WAVE_FORMAT_EXTENSIBLE (0xFFFE, 40-byte fmt, 16000 Hz mono -> 32000 Hz DAC) + unaligned tail byte */
    memset(wav, 0, 8192U);
    memcpy(wav, "RIFF", 4U);
    memcpy(wav + 8U, "WAVE", 4U);
    pos = 12U;
    memcpy(wav + pos, "fmt ", 4U);
    write_le32(wav + pos + 4U, 40U);
    write_le16(wav + pos + 8U, 0xFFFEU);
    write_le16(wav + pos + 10U, 1U);
    write_le32(wav + pos + 12U, 16000U);
    write_le32(wav + pos + 16U, 32000U);
    write_le16(wav + pos + 20U, 2U);
    write_le16(wav + pos + 22U, 16U);
    write_le16(wav + pos + 24U, 22U);
    write_le16(wav + pos + 26U, 16U);
    write_le32(wav + pos + 28U, 4U);
    memcpy(wav + pos + 32U, pcm_guid, 16U);
    pos += 8U + 40U;
    memcpy(wav + pos, "data", 4U);
    write_le32(wav + pos + 4U, 3201U); /* odd unaligned byte must be rounded down to 3200 (block_align=2) */
    pos += 8U + 3201U + 1U;
    write_le32(wav + 4U, (uint32_t)(pos - 8U));

    fixture(wav, pos);
    assert(track_open("ext.wav") == TRACK_OK);
    track_get_stream_info(&info);
    assert(info.codec == TRACK_CODEC_WAV);
    assert(info.sample_rate == 32000U && info.source_sample_rate == 16000U);
    assert(info.channels == 1U && info.bits_per_sample == 16U && info.block_align == 2U);
    assert(info.duration_ms == 100U && info.seekable);
    total_read = 0U;
    while (track_read(chunk, sizeof chunk, &count) == TRACK_OK) {
        total_read += count;
    }
    assert(total_read == 3200U);
    assert(track_close() == TRACK_OK);

    /* 3. Unsupported WAV profiles: 24-bit PCM, ADPCM (tag=2), 96 kHz, float extensible, missing data */
    /* 24-bit PCM */
    write_le16(wav + 12U + 8U, 1U);
    write_le32(wav + 12U + 4U, 16U);
    write_le16(wav + 12U + 10U, 2U);
    write_le32(wav + 12U + 12U, 44100U);
    write_le16(wav + 12U + 20U, 6U);
    write_le16(wav + 12U + 22U, 24U);
    memcpy(wav + 36U, "data", 4U);
    write_le32(wav + 40U, 600U);
    fixture(wav, 644U);
    assert(track_open("pcm24.wav") == TRACK_OK);
    track_get_stream_info(&info);
    assert(info.codec == TRACK_CODEC_WAV_EXT && !info.seekable);
    assert(info.sample_rate == 44100U && info.channels == 2U && info.bits_per_sample == 24U);
    assert(track_read(probe, sizeof probe, &count) == TRACK_OK && count == 4U &&
           memcmp(probe, "RIFF", 4) == 0);
    assert(track_close() == TRACK_OK);

    /* FLAC STREAMINFO probe (44.1 kHz stereo 16-bit, 44100 samples = 1000 ms) */
    {
        uint8_t flac[42];
        memset(flac, 0, sizeof flac);
        memcpy(flac, "fLaC", 4);
        flac[4] = 0x80U; /* last metadata block, type 0 (STREAMINFO) */
        flac[5] = 0U; flac[6] = 0U; flac[7] = 34U;
        flac[8] = 0x04U; flac[9] = 0x80U; /* min block 1152 */
        flac[10] = 0x04U; flac[11] = 0x80U; /* max block 1152 */
        /* sample_rate=44100 (0x0AC44), ch=2 (1), bps=16 (15), total=44100 */
        flac[18] = 0x0AU;
        flac[19] = 0xC4U;
        flac[20] = (uint8_t)((0x4U << 4) | (1U << 1) | 0U);
        flac[21] = (uint8_t)((15U << 4) | 0U);
        flac[22] = 0U; flac[23] = 0U; flac[24] = 0xACU; flac[25] = 0x44U;
        fixture(flac, sizeof flac);
        assert(track_open("lossless.flac") == TRACK_OK);
        track_get_stream_info(&info);
        assert(info.codec == TRACK_CODEC_FLAC && !info.seekable);
        assert(info.sample_rate == 44100U && info.channels == 2U &&
               info.bits_per_sample == 16U && info.duration_ms == 1000U);
        assert(track_read(probe, sizeof probe, &count) == TRACK_OK && count == 4U &&
               memcmp(probe, "fLaC", 4) == 0);
        assert(track_close() == TRACK_OK);
    }

    /* AIFF COMM probe (48 kHz mono 16-bit, 48000 frames = 1000 ms) */
    {
        uint8_t aiff[38];
        memset(aiff, 0, sizeof aiff);
        memcpy(aiff, "FORM", 4);
        aiff[7] = 30U;
        memcpy(aiff + 8, "AIFFCOMM", 8);
        aiff[19] = 18U;
        aiff[21] = 1U; /* 1 ch */
        aiff[24] = 0xBBU; aiff[25] = 0x80U; /* 48000 frames */
        aiff[27] = 16U; /* 16-bit */
        /* 48000.0 in 80-bit IEEE 754 extended: exp=16398 (0x400E), mant=0xBB80000000000000 */
        aiff[28] = 0x40U; aiff[29] = 0x0EU;
        aiff[30] = 0xBBU; aiff[31] = 0x80U;
        fixture(aiff, sizeof aiff);
        assert(track_open("studio.aiff") == TRACK_OK);
        track_get_stream_info(&info);
        assert(info.codec == TRACK_CODEC_AIFF && !info.seekable);
        assert(info.sample_rate == 48000U && info.channels == 1U &&
               info.bits_per_sample == 16U && info.duration_ms == 1000U);
        assert(track_read(probe, sizeof probe, &count) == TRACK_OK && count == 4U &&
               memcmp(probe, "FORM", 4) == 0);
        assert(track_close() == TRACK_OK);
    }

    /* ADPCM (wFormatTag = 2) */
    write_le16(wav + 12U + 8U, 2U);
    write_le16(wav + 12U + 20U, 4U);
    write_le16(wav + 12U + 22U, 16U);
    fixture(wav, 644U);
    assert(track_open("adpcm.wav") == TRACK_OK);
    track_get_stream_info(&info);
    assert(info.codec == TRACK_CODEC_UNSUPPORTED && !info.seekable);
    assert(track_close() == TRACK_OK);

    /* 96 kHz PCM */
    write_le16(wav + 12U + 8U, 1U);
    write_le32(wav + 12U + 12U, 96000U);
    fixture(wav, 644U);
    assert(track_open("96k.wav") == TRACK_OK);
    track_get_stream_info(&info);
    assert(info.codec == TRACK_CODEC_UNSUPPORTED && !info.seekable);
    assert(track_close() == TRACK_OK);
}

static void mpeg1_32khz_and_mpeg2_22khz_probe_and_seek(void)
{
    static uint8_t data[24000];
    const uint8_t marker[] = {0x99U, 0x88U, 0x77U, 0x66U};
    uint8_t probe[4];
    size_t count = 0U;
    uint32_t landed = 0U;
    TrackStreamInfo info;
    uint32_t i;

    /* 1. MPEG-1 32000 Hz stereo 128 kbps CBR (0xFF 0xFB 0x98 0x00): 16000 bytes = 1000 ms */
    memset(data, 0, sizeof data);
    data[0] = 0xFFU;
    data[1] = 0xFBU;
    data[2] = 0x98U; /* br_idx=9 (128k), sr_idx=2 (32000 Hz) */
    data[3] = 0x00U;
    memcpy(data + 8000U, marker, sizeof marker);
    fixture(data, 16000U);
    assert(track_open("m1_32k.mp3") == TRACK_OK);
    track_get_stream_info(&info);
    assert(info.codec == TRACK_CODEC_MP3);
    assert(info.sample_rate == 32000U && info.source_sample_rate == 32000U);
    assert(info.bitrate_bps == 128000U && info.duration_ms == 1000U && info.seekable);
    assert(track_seek_ms(500U, &landed) == TRACK_OK && landed == 500U);
    assert(track_read(probe, sizeof probe, &count) == TRACK_OK);
    assert(count == 4U && memcmp(probe, marker, 4U) == 0);
    assert(track_close() == TRACK_OK);

    /* 2. MPEG-2 22050 Hz stereo 64 kbps Xing VBR (0xFF 0xF3 0x80 0x00):
     *    side-info = 17 B -> "Xing" at 4 + 17 = 21; 1000 * 576 * 1000 / 22050 = 26122 ms */
    memset(data, 0, sizeof data);
    data[0] = 0xFFU;
    data[1] = 0xF3U; /* MPEG-2 Layer III, no CRC */
    data[2] = 0x80U; /* br_idx=8 (64k), sr_idx=0 (22050 Hz) */
    data[3] = 0x00U;
    memcpy(data + 21U, "Xing", 4U);
    write_be32(data + 25U, 0x07U);
    write_be32(data + 29U, 1000U);
    write_be32(data + 33U, 20000U);
    for (i = 0U; i < 100U; ++i) {
        data[37U + i] = (uint8_t)((i * i * 256U) / 10000U);
    }
    memcpy(data + 5000U, marker, sizeof marker);
    fixture(data, 20000U);
    assert(track_open("m2_22k.mp3") == TRACK_OK);
    track_get_stream_info(&info);
    assert(info.codec == TRACK_CODEC_MP3);
    assert(info.sample_rate == 44100U && info.source_sample_rate == 22050U);
    assert(info.duration_ms == 26122U && info.seekable);
    assert(track_seek_ms(13061U, &landed) == TRACK_OK && landed == 13061U);
    assert(track_read(probe, sizeof probe, &count) == TRACK_OK);
    assert(count == 4U && memcmp(probe, marker, 4U) == 0);
    assert(track_close() == TRACK_OK);

    /* 3. MPEG-2.5 11025 Hz mono 32 kbps CBR (0xFF 0xE3 0x40 0xC0): 8000 bytes = 2000 ms */
    memset(data, 0, sizeof data);
    data[0] = 0xFFU;
    data[1] = 0xE3U; /* MPEG-2.5 Layer III, no CRC */
    data[2] = 0x40U; /* br_idx=4 (32k), sr_idx=0 (11025 Hz) */
    data[3] = 0xC0U; /* mono */
    fixture(data, 8000U);
    assert(track_open("m25_11k.mp3") == TRACK_OK);
    track_get_stream_info(&info);
    assert(info.codec == TRACK_CODEC_MP3);
    assert(info.sample_rate == 44100U && info.source_sample_rate == 11025U);
    assert(info.bitrate_bps == 32000U && info.duration_ms == 2000U && info.seekable);
    assert(track_close() == TRACK_OK);
}

static void write_be64(uint8_t *p, uint64_t value)
{
    write_be32(p, (uint32_t)(value >> 32));
    write_be32(p + 4U, (uint32_t)(value & 0xFFFFFFFFU));
}

static void flac_seektable_and_linear_seek(void)
{
    static uint8_t data[2048];
    uint8_t probe[4];
    size_t count = 0U;
    uint32_t landed = 0U;
    TrackStreamInfo info;
    uint32_t first_frame;

    /* 1. FLAC with STREAMINFO + SEEKTABLE (3 points + 1 placeholder) + 1000 bytes of frame data.
     *    44100 Hz, 2 ch, 16-bit, 441000 samples (10000 ms). */
    memset(data, 0, sizeof data);
    memcpy(data, "fLaC", 4U);
    data[4] = 0x00U; /* STREAMINFO, not last */
    data[5] = 0U; data[6] = 0U; data[7] = 34U;
    data[8] = 0x04U; data[9] = 0x80U;
    data[10] = 0x04U; data[11] = 0x80U;
    data[18] = 0x0AU;
    data[19] = 0xC4U;
    data[20] = (uint8_t)((0x4U << 4) | (1U << 1));
    data[21] = (uint8_t)(15U << 4);
    write_be32(data + 22U, 441000U);

    /* SEEKTABLE block (type 3, last, 4 * 18 = 72 bytes) at offset 42..118 */
    data[42] = 0x83U;
    data[43] = 0U; data[44] = 0U; data[45] = 72U;
    /* sp0: sample 0 -> offset 0 */
    write_be64(data + 46U, 0ULL);
    write_be64(data + 54U, 0ULL);
    data[62] = 0x10U; data[63] = 0x00U;
    /* sp1: sample 132300 (3000 ms) -> offset 200 */
    write_be64(data + 64U, 132300ULL);
    write_be64(data + 72U, 200ULL);
    data[80] = 0x10U; data[81] = 0x00U;
    /* sp2: sample 352800 (8000 ms) -> offset 800 */
    write_be64(data + 82U, 352800ULL);
    write_be64(data + 90U, 800ULL);
    data[98] = 0x10U; data[99] = 0x00U;
    /* sp3: placeholder */
    write_be64(data + 100U, UINT64_MAX);
    write_be64(data + 108U, 0ULL);
    data[116] = 0U; data[117] = 0U;

    first_frame = 118U;
    memcpy(data + first_frame + 0U, "FR00", 4U);
    memcpy(data + first_frame + 200U, "SP3S", 4U);
    memcpy(data + first_frame + 500U, "MID5", 4U);
    memcpy(data + first_frame + 800U, "SP8S", 4U);

    fixture(data, first_frame + 1000U);
    assert(track_open("seekable.flac") == TRACK_OK);
    track_get_stream_info(&info);
    assert(info.codec == TRACK_CODEC_FLAC && info.seekable);
    assert(info.duration_ms == 10000U);
    /* Initial stream read still begins at "fLaC" */
    assert(track_read(probe, sizeof probe, &count) == TRACK_OK && count == 4U &&
           memcmp(probe, "fLaC", 4U) == 0);
    /* Seek to 0 -> first frame offset */
    assert(track_seek_ms(0U, &landed) == TRACK_OK && landed == 0U);
    assert(track_read(probe, sizeof probe, &count) == TRACK_OK && count == 4U &&
           memcmp(probe, "FR00", 4U) == 0);
    /* Seek near 3000 ms (3200 ms is within 500 ms of sp1) -> snaps to sp1 (offset 200, landed 3000 ms) */
    assert(track_seek_ms(3200U, &landed) == TRACK_OK && landed == 3000U);
    assert(track_read(probe, sizeof probe, &count) == TRACK_OK && count == 4U &&
           memcmp(probe, "SP3S", 4U) == 0);
    /* Seek midway between sp1 (3000ms, off 200) and sp2 (8000ms, off 800): 5500ms -> off 500 */
    assert(track_seek_ms(5500U, &landed) == TRACK_OK && landed == 5500U);
    assert(track_read(probe, sizeof probe, &count) == TRACK_OK && count == 4U &&
           memcmp(probe, "MID5", 4U) == 0);
    /* Seek >= duration clamps to EOF */
    assert(track_seek_ms(20000U, &landed) == TRACK_OK && landed == 10000U);
    assert(track_read(probe, sizeof probe, &count) == TRACK_EOF && count == 0U);
    assert(track_close() == TRACK_OK);

    /* 2. FLAC without SEEKTABLE falls back to linear interpolation across frame bytes */
    memset(data, 0, sizeof data);
    memcpy(data, "fLaC", 4U);
    data[4] = 0x80U; /* STREAMINFO last */
    data[5] = 0U; data[6] = 0U; data[7] = 34U;
    data[8] = 0x04U; data[9] = 0x80U;
    data[10] = 0x04U; data[11] = 0x80U;
    data[18] = 0x0AU;
    data[19] = 0xC4U;
    data[20] = (uint8_t)((0x4U << 4) | (1U << 1));
    data[21] = (uint8_t)(15U << 4);
    write_be32(data + 22U, 441000U);
    memcpy(data + 42U + 500U, "LIN5", 4U);
    fixture(data, 42U + 1000U);
    assert(track_open("linear.flac") == TRACK_OK);
    track_get_stream_info(&info);
    assert(info.codec == TRACK_CODEC_FLAC && info.seekable);
    assert(track_seek_ms(5000U, &landed) == TRACK_OK && landed == 5000U);
    assert(track_read(probe, sizeof probe, &count) == TRACK_OK && count == 4U &&
           memcmp(probe, "LIN5", 4U) == 0);
    assert(track_close() == TRACK_OK);
}

static size_t mp4_box_open(uint8_t *buf, size_t pos, const char type[4])
{
    write_be32(buf + pos, 0U);
    memcpy(buf + pos + 4U, type, 4U);
    return pos + 8U;
}

static void mp4_box_close(uint8_t *buf, size_t start, size_t end)
{
    write_be32(buf + start, (uint32_t)(end - start));
}

static void m4a_alac_and_aac_probe_stream_and_seek(void)
{
    static uint8_t buf[2048];
    uint8_t out[512];
    size_t pos;
    size_t p_ftyp, p_moov, p_trak, p_mdia, p_minf, p_stbl, p_stsd, p_alac_e, p_alac_c;
    size_t p_stts, p_stsc, p_stsz, p_stco, p_mdat;
    size_t stco_patch;
    uint32_t mdat_payload;
    TrackStreamInfo info;
    uint32_t landed = 0U;
    size_t total_read;
    size_t n;

    /* 1. M4A ALAC (moov before mdat): 44100 Hz stereo 16-bit, 4 samples x 4096 frames,
     *    2 chunks x 2 samples/chunk, distinct 6-byte payloads "PKT000".."PKT333". */
    memset(buf, 0, sizeof buf);
    pos = 0U;
    p_ftyp = pos; pos = mp4_box_open(buf, pos, "ftyp");
    memcpy(buf + pos, "M4A \x00\x00\x00\x00M4A isom", 16U); pos += 16U;
    mp4_box_close(buf, p_ftyp, pos);

    p_moov = pos; pos = mp4_box_open(buf, pos, "moov");
    p_trak = pos; pos = mp4_box_open(buf, pos, "trak");
    p_mdia = pos; pos = mp4_box_open(buf, pos, "mdia");
    {
        size_t p_mdhd = pos; pos = mp4_box_open(buf, pos, "mdhd");
        pos += 12U; /* ver/flags + ctime + mtime */
        write_be32(buf + pos, 44100U); pos += 4U; /* timescale */
        write_be32(buf + pos, 16384U); pos += 4U; /* duration = 4 * 4096 */
        pos += 4U; /* lang + quality */
        mp4_box_close(buf, p_mdhd, pos);
    }
    {
        size_t p_hdlr = pos; pos = mp4_box_open(buf, pos, "hdlr");
        pos += 8U;
        memcpy(buf + pos, "soun", 4U); pos += 4U;
        pos += 12U;
        mp4_box_close(buf, p_hdlr, pos);
    }
    p_minf = pos; pos = mp4_box_open(buf, pos, "minf");
    p_stbl = pos; pos = mp4_box_open(buf, pos, "stbl");

    /* stsd -> alac entry -> alac child (28 bytes: 4 ver/flags + 24 cookie) */
    p_stsd = pos; pos = mp4_box_open(buf, pos, "stsd");
    write_be32(buf + pos, 0U); pos += 4U;
    write_be32(buf + pos, 1U); pos += 4U;
    p_alac_e = pos; pos = mp4_box_open(buf, pos, "alac");
    pos += 28U; /* AudioSampleEntry v0 */
    p_alac_c = pos; pos = mp4_box_open(buf, pos, "alac");
    write_be32(buf + pos, 0U); pos += 4U; /* ver/flags */
    write_be32(buf + pos, 4096U); pos += 4U; /* frameLength */
    buf[pos++] = 0U; /* compatibleVersion */
    buf[pos++] = 16U; /* bitDepth */
    buf[pos++] = 40U; buf[pos++] = 10U; buf[pos++] = 14U; /* pb, mb, kb */
    buf[pos++] = 2U; /* channels */
    pos += 2U; /* maxRun */
    write_be32(buf + pos, 4096U); pos += 4U; /* maxFrameBytes */
    write_be32(buf + pos, 705600U); pos += 4U; /* avgBitRate */
    write_be32(buf + pos, 44100U); pos += 4U; /* sampleRate */
    mp4_box_close(buf, p_alac_c, pos);
    mp4_box_close(buf, p_alac_e, pos);
    mp4_box_close(buf, p_stsd, pos);

    /* stts: 4 samples, delta 4096 */
    p_stts = pos; pos = mp4_box_open(buf, pos, "stts");
    write_be32(buf + pos, 0U); pos += 4U;
    write_be32(buf + pos, 1U); pos += 4U;
    write_be32(buf + pos, 4U); pos += 4U;
    write_be32(buf + pos, 4096U); pos += 4U;
    mp4_box_close(buf, p_stts, pos);

    /* stsc: 1 entry, first_chunk=1, spc=2 */
    p_stsc = pos; pos = mp4_box_open(buf, pos, "stsc");
    write_be32(buf + pos, 0U); pos += 4U;
    write_be32(buf + pos, 1U); pos += 4U;
    write_be32(buf + pos, 1U); pos += 4U;
    write_be32(buf + pos, 2U); pos += 4U;
    write_be32(buf + pos, 1U); pos += 4U;
    mp4_box_close(buf, p_stsc, pos);

    /* stsz: variable sizes 6, 7, 8, 5 */
    p_stsz = pos; pos = mp4_box_open(buf, pos, "stsz");
    write_be32(buf + pos, 0U); pos += 4U;
    write_be32(buf + pos, 0U); pos += 4U;
    write_be32(buf + pos, 4U); pos += 4U;
    write_be32(buf + pos, 6U); pos += 4U;
    write_be32(buf + pos, 7U); pos += 4U;
    write_be32(buf + pos, 8U); pos += 4U;
    write_be32(buf + pos, 5U); pos += 4U;
    mp4_box_close(buf, p_stsz, pos);

    /* stco: 2 chunks (patched after mdat position is known) */
    p_stco = pos; pos = mp4_box_open(buf, pos, "stco");
    write_be32(buf + pos, 0U); pos += 4U;
    write_be32(buf + pos, 2U); pos += 4U;
    stco_patch = pos;
    pos += 8U;
    mp4_box_close(buf, p_stco, pos);

    mp4_box_close(buf, p_stbl, pos);
    mp4_box_close(buf, p_minf, pos);
    mp4_box_close(buf, p_mdia, pos);
    mp4_box_close(buf, p_trak, pos);
    mp4_box_close(buf, p_moov, pos);

    p_mdat = pos; pos = mp4_box_open(buf, pos, "mdat");
    mdat_payload = (uint32_t)pos;
    memcpy(buf + pos, "PKT000", 6U); pos += 6U;
    memcpy(buf + pos, "PKT1111", 7U); pos += 7U;
    /* Add 4 bytes gap between chunk 1 and chunk 2 to prove stco chunk 2 is used */
    memcpy(buf + pos, "XXXX", 4U); pos += 4U;
    write_be32(buf + stco_patch, mdat_payload);
    write_be32(buf + stco_patch + 4U, (uint32_t)pos);
    memcpy(buf + pos, "PKT22222", 8U); pos += 8U;
    memcpy(buf + pos, "PKT33", 5U); pos += 5U;
    mp4_box_close(buf, p_mdat, pos);

    fixture(buf, pos);
    assert(track_open("lossless.m4a") == TRACK_OK);
    track_get_stream_info(&info);
    assert(info.codec == TRACK_CODEC_M4A && info.seekable);
    assert(info.sample_rate == 44100U && info.source_sample_rate == 44100U);
    assert(info.channels == 2U && info.bits_per_sample == 16U);
    assert(info.duration_ms == (uint32_t)((16384ULL * 1000ULL) / 44100ULL));

    /* Fragmented 13-byte reads stream SYMC(40) + 4 x (SYM4(8) + payload) = 40 + 32 + 26 = 98 bytes */
    total_read = 0U;
    for (;;) {
        TrackReadResult r = track_read(out + total_read, 13U, &n);
        if (r == TRACK_EOF) {
            break;
        }
        assert(r == TRACK_OK && n > 0U);
        total_read += n;
    }
    assert(total_read == 98U);
    assert(memcmp(out, "SYMC", 4U) == 0 && out[4] == 2U && out[5] == 2U && out[6] == 16U && out[7] == 24U);
    assert(memcmp(out + 40U, "SYM4", 4U) == 0 && memcmp(out + 48U, "PKT000", 6U) == 0);
    assert(memcmp(out + 54U, "SYM4", 4U) == 0 && memcmp(out + 62U, "PKT1111", 7U) == 0);
    assert(memcmp(out + 69U, "SYM4", 4U) == 0 && memcmp(out + 77U, "PKT22222", 8U) == 0);
    assert(memcmp(out + 85U, "SYM4", 4U) == 0 && memcmp(out + 93U, "PKT33", 5U) == 0);

    /* Seek to ~280 ms -> sample 3 (3 * 4096 / 44100 = 278 ms, second sample of chunk 2!) */
    assert(track_seek_ms(280U, &landed) == TRACK_OK);
    assert(landed == (uint32_t)((12288ULL * 1000ULL) / 44100ULL));
    total_read = 0U;
    for (;;) {
        TrackReadResult r = track_read(out + total_read, 64U, &n);
        if (r == TRACK_EOF) {
            break;
        }
        assert(r == TRACK_OK && n > 0U);
        total_read += n;
    }
    /* Re-emits SYMC(40) + SYM4(8) + "PKT33"(5) = 53 bytes */
    assert(total_read == 53U);
    assert(memcmp(out, "SYMC", 4U) == 0);
    assert(memcmp(out + 40U, "SYM4", 4U) == 0 && memcmp(out + 48U, "PKT33", 5U) == 0);

    /* Seek >= duration clamps to EOF */
    assert(track_seek_ms(5000U, &landed) == TRACK_OK && landed == info.duration_ms);
    assert(track_read(out, sizeof out, &n) == TRACK_EOF && n == 0U);
    assert(track_close() == TRACK_OK);

    /* 2. M4A AAC-LC (moov AFTER mdat, co64, 22050 Hz mono -> 44100 Hz output, constant stsz) */
    memset(buf, 0, sizeof buf);
    pos = 0U;
    p_ftyp = pos; pos = mp4_box_open(buf, pos, "ftyp");
    memcpy(buf + pos, "M4A \x00\x00\x00\x00isom", 12U); pos += 12U;
    mp4_box_close(buf, p_ftyp, pos);

    p_mdat = pos; pos = mp4_box_open(buf, pos, "mdat");
    mdat_payload = (uint32_t)pos;
    memcpy(buf + pos, "AAC0AAC1", 8U); pos += 8U;
    mp4_box_close(buf, p_mdat, pos);

    p_moov = pos; pos = mp4_box_open(buf, pos, "moov");
    p_trak = pos; pos = mp4_box_open(buf, pos, "trak");
    p_mdia = pos; pos = mp4_box_open(buf, pos, "mdia");
    {
        size_t p_mdhd = pos; pos = mp4_box_open(buf, pos, "mdhd");
        pos += 12U;
        write_be32(buf + pos, 22050U); pos += 4U;
        write_be32(buf + pos, 0U); pos += 4U; /* force stts duration sum */
        pos += 4U;
        mp4_box_close(buf, p_mdhd, pos);
    }
    {
        size_t p_hdlr = pos; pos = mp4_box_open(buf, pos, "hdlr");
        pos += 8U;
        memcpy(buf + pos, "soun", 4U); pos += 4U;
        pos += 12U;
        mp4_box_close(buf, p_hdlr, pos);
    }
    p_minf = pos; pos = mp4_box_open(buf, pos, "minf");
    p_stbl = pos; pos = mp4_box_open(buf, pos, "stbl");

    /* stsd -> mp4a -> esds (AAC-LC: aot=2, sr_idx=7 (22050 Hz), ch=1 -> 0x13 0x88) */
    p_stsd = pos; pos = mp4_box_open(buf, pos, "stsd");
    write_be32(buf + pos, 0U); pos += 4U;
    write_be32(buf + pos, 1U); pos += 4U;
    {
        size_t p_mp4a = pos; pos = mp4_box_open(buf, pos, "mp4a");
        pos += 28U;
        {
            size_t p_esds = pos; pos = mp4_box_open(buf, pos, "esds");
            static const uint8_t esds[] = {
                0, 0, 0, 0, /* FullBox ver/flags */
                0x03, 22, 0x00, 0x01, 0x00, /* ES_DescrTag (3 + 2 + 13 + 4 = 22) */
                0x04, 17, 0x40, 0x15, 0, 0, 0,
                0x00, 0x01, 0xF4, 0x00, /* maxBitrate 128000 */
                0x00, 0x00, 0xFA, 0x00, /* avgBitrate 64000 */
                0x05, 2, 0x13, 0x88     /* AAC-LC, 22050 Hz (idx 7), mono (ch 1) */
            };
            memcpy(buf + pos, esds, sizeof esds); pos += sizeof esds;
            mp4_box_close(buf, p_esds, pos);
        }
        mp4_box_close(buf, p_mp4a, pos);
    }
    mp4_box_close(buf, p_stsd, pos);

    p_stts = pos; pos = mp4_box_open(buf, pos, "stts");
    write_be32(buf + pos, 0U); pos += 4U;
    write_be32(buf + pos, 1U); pos += 4U;
    write_be32(buf + pos, 2U); pos += 4U;
    write_be32(buf + pos, 1024U); pos += 4U;
    mp4_box_close(buf, p_stts, pos);

    p_stsc = pos; pos = mp4_box_open(buf, pos, "stsc");
    write_be32(buf + pos, 0U); pos += 4U;
    write_be32(buf + pos, 1U); pos += 4U;
    write_be32(buf + pos, 1U); pos += 4U;
    write_be32(buf + pos, 2U); pos += 4U;
    write_be32(buf + pos, 1U); pos += 4U;
    mp4_box_close(buf, p_stsc, pos);

    /* stsz with fixed sample_size = 4 */
    p_stsz = pos; pos = mp4_box_open(buf, pos, "stsz");
    write_be32(buf + pos, 0U); pos += 4U;
    write_be32(buf + pos, 4U); pos += 4U;
    write_be32(buf + pos, 2U); pos += 4U;
    mp4_box_close(buf, p_stsz, pos);

    /* co64 chunk offset */
    p_stco = pos; pos = mp4_box_open(buf, pos, "co64");
    write_be32(buf + pos, 0U); pos += 4U;
    write_be32(buf + pos, 1U); pos += 4U;
    write_be64(buf + pos, (uint64_t)mdat_payload); pos += 8U;
    mp4_box_close(buf, p_stco, pos);

    mp4_box_close(buf, p_stbl, pos);
    mp4_box_close(buf, p_minf, pos);
    mp4_box_close(buf, p_mdia, pos);
    mp4_box_close(buf, p_trak, pos);
    mp4_box_close(buf, p_moov, pos);

    fixture(buf, pos);
    assert(track_open("podcast.m4a") == TRACK_OK);
    track_get_stream_info(&info);
    assert(info.codec == TRACK_CODEC_M4A && info.seekable);
    assert(info.source_sample_rate == 22050U && info.sample_rate == 44100U);
    assert(info.channels == 1U && info.bitrate_bps == 64000U);
    assert(track_seek_ms(50U, &landed) == TRACK_OK);
    assert(landed == (uint32_t)((1024ULL * 1000ULL) / 22050ULL));
    total_read = 0U;
    for (;;) {
        TrackReadResult r = track_read(out + total_read, 64U, &n);
        if (r == TRACK_EOF) {
            break;
        }
        assert(r == TRACK_OK && n > 0U);
        total_read += n;
    }
    assert(total_read == 52U);
    assert(memcmp(out, "SYMC", 4U) == 0 && out[4] == 1U && out[5] == 1U);
    assert(memcmp(out + 40U, "SYM4", 4U) == 0 && memcmp(out + 48U, "AAC1", 4U) == 0);
    assert(track_close() == TRACK_OK);

    /* 3. Unsupported HE-AAC (aot = 5 -> first byte 0x2B) -> TRACK_CODEC_UNSUPPORTED */
    {
        size_t i;
        for (i = 0U; i + 2U <= pos; ++i) {
            if (buf[i] == 0x13U && buf[i + 1U] == 0x88U) {
                buf[i] = 0x2BU;
                break;
            }
        }
        fixture(buf, pos);
        assert(track_open("heaac.m4a") == TRACK_OK);
        track_get_stream_info(&info);
        assert(info.codec == TRACK_CODEC_UNSUPPORTED && !info.seekable);
        assert(track_close() == TRACK_OK);
    }
}

static void write_le16_t(uint8_t *dst, uint16_t v)
{
    dst[0] = (uint8_t)(v & 0xFFU);
    dst[1] = (uint8_t)((v >> 8) & 0xFFU);
}

static void write_le32_t(uint8_t *dst, uint32_t v)
{
    dst[0] = (uint8_t)(v & 0xFFU);
    dst[1] = (uint8_t)((v >> 8) & 0xFFU);
    dst[2] = (uint8_t)((v >> 16) & 0xFFU);
    dst[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static void ape_container_stream_seek_and_reject(void)
{
    uint8_t buf[512];
    uint8_t out[256];
    TrackStreamInfo info;
    size_t n = 0U;
    size_t total_read = 0U;
    uint32_t landed = 0U;
    uint32_t first_frame = 52U + 24U + 12U; /* desc(52) + hdr(24) + 3*4 seektable = 88 */

    /* 1. APE v3.99 c2000 (3 frames: frame 0 at 88, frame 1 at 93 (skip=1), frame 2 at 102 (skip=2)) */
    memset(buf, 0, sizeof buf);
    memcpy(buf, "MAC ", 4U);
    write_le16_t(buf + 4U, 3990U);
    write_le32_t(buf + 8U, 52U);   /* nDescriptorBytes */
    write_le32_t(buf + 12U, 24U);  /* nHeaderBytes */
    write_le32_t(buf + 16U, 12U);  /* nSeekTableBytes (3 frames) */
    write_le32_t(buf + 20U, 0U);   /* nHeaderDataBytes */
    write_le32_t(buf + 24U, 22U);  /* nAPEFrameDataBytes (88..110) */
    write_le32_t(buf + 28U, 0U);
    write_le32_t(buf + 32U, 0U);

    write_le16_t(buf + 52U, 2000U);   /* c2000 Normal */
    write_le16_t(buf + 54U, 0U);      /* format flags */
    write_le32_t(buf + 56U, 73728U);  /* blocks_per_frame */
    write_le32_t(buf + 60U, 10000U);  /* final_frame_blocks */
    write_le32_t(buf + 64U, 3U);      /* total_frames */
    write_le16_t(buf + 68U, 16U);     /* bps */
    write_le16_t(buf + 70U, 2U);      /* channels */
    write_le32_t(buf + 72U, 44100U);  /* sample_rate */

    write_le32_t(buf + 76U, first_frame);        /* frame 0: 88 */
    write_le32_t(buf + 80U, first_frame + 5U);   /* frame 1: 93 (skip 1) */
    write_le32_t(buf + 84U, first_frame + 14U);  /* frame 2: 102 (skip 2) */

    for (size_t i = 0U; i < 22U; ++i) {
        buf[first_frame + i] = (uint8_t)(0x30U + i);
    }

    fixture(buf, first_frame + 22U);
    assert(track_open("lossless.ape") == TRACK_OK);
    track_get_stream_info(&info);
    assert(info.codec == TRACK_CODEC_APE && info.seekable);
    assert(info.sample_rate == 44100U && info.channels == 2U && info.bits_per_sample == 16U);
    assert(info.duration_ms == (uint32_t)(((73728ULL * 2ULL + 10000ULL) * 1000ULL) / 44100ULL));

    /* Seek to frame 1 (~2000 ms -> frame 1 starts at 73728/44100 = 1671 ms). */
    assert(track_seek_ms(2000U, &landed) == TRACK_OK);
    assert(landed == (uint32_t)((73728ULL * 1000ULL) / 44100ULL));

    total_read = 0U;
    for (;;) {
        TrackReadResult r = track_read(out + total_read, 19U, &n);
        if (r == TRACK_EOF) {
            break;
        }
        assert(r == TRACK_OK && n > 0U);
        total_read += n;
    }
    /* SYAC(20) + SYAP_f1(16) + f1_aligned(12: offsets 92..104) + SYAP_f2(16) + f2_aligned(12: offsets 100..110 + 2 pad) = 76 */
    assert(total_read == 76U);
    assert(memcmp(out, "SYAC", 4U) == 0);
    assert(memcmp(out + 20U, "SYAP", 4U) == 0);
    /* Frame 1: blocks=73728, aligned_len=12, skip=1 */
    assert(out[24] == (uint8_t)(73728U & 0xFFU));
    assert(out[28] == 12U && out[32] == 1U);
    assert(out[36] == buf[first_frame + 4U]);
    /* Frame 2: blocks=10000, aligned_len=12, skip=2, last 2 bytes zero-padded */
    assert(memcmp(out + 48U, "SYAP", 4U) == 0);
    assert(out[56] == 12U && out[60] == 2U);
    assert(out[74] == 0U && out[75] == 0U);
    assert(track_close() == TRACK_OK);

    /* 2. Reject c4000 (Extra High) cleanly as TRACK_CODEC_UNSUPPORTED */
    write_le16_t(buf + 52U, 4000U);
    fixture(buf, first_frame + 22U);
    assert(track_open("extrahigh.ape") == TRACK_OK);
    track_get_stream_info(&info);
    assert(info.codec == TRACK_CODEC_UNSUPPORTED && !info.seekable);
    assert(track_close() == TRACK_OK);

    /* 3. APE v3.97 (legacy 32-byte header + CREATE_WAV_HEADER flag 0x20) + trailing APEv2 tag */
    memset(buf, 0, sizeof buf);
    memcpy(buf, "MAC ", 4U);
    write_le16_t(buf + 4U, 3970U);
    write_le16_t(buf + 6U, 3000U);   /* c3000 High */
    write_le16_t(buf + 8U, 0x0020U); /* CREATE_WAV_HEADER */
    write_le16_t(buf + 10U, 2U);     /* channels */
    write_le32_t(buf + 12U, 48000U); /* sample_rate */
    write_le32_t(buf + 16U, 44U);    /* wav header bytes (ignored due to 0x20) */
    write_le32_t(buf + 20U, 0U);     /* term bytes */
    write_le32_t(buf + 24U, 1U);     /* total_frames */
    write_le32_t(buf + 28U, 48000U); /* final_frame_blocks = 1.0 s */
    write_le32_t(buf + 32U, 36U);    /* seektable[0] = 36 */
    memcpy(buf + 36U, "\x11\x22\x33\x44\x55\x66\x77\x88", 8U);
    /* Append minimal 32-byte APEv2 footer right at offset 44 so audio ends at 44 */
    memcpy(buf + 44U, "APETAGEX", 8U);
    write_le32_t(buf + 52U, 2000U);
    write_le32_t(buf + 56U, 32U);
    write_le32_t(buf + 60U, 0U);
    write_le32_t(buf + 64U, 0U);

    fixture(buf, 76U);
    assert(track_open("old397.ape") == TRACK_OK);
    track_get_stream_info(&info);
    assert(info.codec == TRACK_CODEC_APE && info.seekable);
    assert(info.sample_rate == 48000U && info.duration_ms == 1000U);
    total_read = 0U;
    for (;;) {
        TrackReadResult r = track_read(out + total_read, 64U, &n);
        if (r == TRACK_EOF) {
            break;
        }
        assert(r == TRACK_OK && n > 0U);
        total_read += n;
    }
    /* SYAC(20) + SYAP(16) + 8 payload bytes = 44 (APEv2 footer excluded!) */
    assert(total_read == 44U);
    assert(memcmp(out + 36U, "\x11\x22\x33\x44\x55\x66\x77\x88", 8U) == 0);
    assert(track_close() == TRACK_OK);
}

static void mp3_read_stops_before_trailing_tags_and_blobs(void)
{
    static uint8_t data[24000];
    static uint8_t chunk[2048];
    const uint8_t id3[] = {'I', 'D', '3', 4, 0, 0, 0, 0, 0, 0};
    const uint8_t hdr[] = {0xFFU, 0xFBU, 0xE0U, 0x00U};
    TrackStreamInfo info;
    size_t count = 0U;
    size_t total_read = 0U;
    uint32_t landed = 0U;

    /* 1. Xing/Info MP3 with 128-byte ID3v1 "TAG" + 8000-byte proprietary blob after audio_bytes */
    memset(data, 0x55, sizeof data);
    memcpy(data, id3, sizeof id3);
    memcpy(data + 10U, hdr, sizeof hdr);
    memset(data + 14U, 0, 120U);
    memcpy(data + 46U, "Info", 4U);
    write_be32(data + 50U, 0x03U);
    write_be32(data + 54U, 100U);
    write_be32(data + 58U, 10000U);
    /* Place ID3v1 TAG + false sync word 0xFF 0xF3 right after audio end (10 + 10000) */
    memcpy(data + 10010U, "TAG", 3U);
    data[10200U] = 0xFFU;
    data[10201U] = 0xF3U;
    data[10202U] = 0xDAU;
    data[10203U] = 0x4AU;

    fixture(data, 18138U);
    assert(track_open("xing_trailing_blob.mp3") == TRACK_OK);
    for (;;) {
        TrackReadResult r = track_read(chunk, sizeof chunk, &count);
        if (r == TRACK_EOF) {
            break;
        }
        assert(r == TRACK_OK && count > 0U);
        total_read += count;
    }
    assert(total_read == 10000U);
    assert(track_seek_ms(99999U, &landed) == TRACK_OK);
    assert(track_read(chunk, sizeof chunk, &count) == TRACK_EOF);
    assert(track_close() == TRACK_OK);

    /* 2. CBR MP3 (no Xing/VBRI) with trailing APEv2 + ID3v1 "TAG": both excluded from duration and reads */
    memset(data, 0x22, sizeof data);
    memcpy(data, id3, sizeof id3);
    memcpy(data + 10U, "\xFF\xFB\x90\x00", 4U); /* 44100 Hz 128 kbps CBR */
    /* Audio: 16000 bytes [10..16010), APEv2: 64 bytes (32B header + 32B footer) [16010..16074), ID3v1: 128 bytes [16074..16202) */
    memset(data + 16010U, 0, 64U);
    memcpy(data + 16010U, "APETAGEX", 8U);
    write_le32(data + 16018U, 2000U);
    write_le32(data + 16022U, 32U);
    write_le32(data + 16030U, (1UL << 31) | (1UL << 29));
    memcpy(data + 16042U, "APETAGEX", 8U);
    write_le32(data + 16050U, 2000U);
    write_le32(data + 16054U, 32U);
    write_le32(data + 16062U, (1UL << 31));
    memset(data + 16074U, 0, 128U);
    memcpy(data + 16074U, "TAG", 3U);

    fixture(data, 16202U);
    assert(track_open("cbr_ape_id3v1.mp3") == TRACK_OK);
    track_get_stream_info(&info);
    assert(info.codec == TRACK_CODEC_MP3 && info.sample_rate == 44100U && info.duration_ms == 1000U);
    total_read = 0U;
    for (;;) {
        TrackReadResult r = track_read(chunk, sizeof chunk, &count);
        if (r == TRACK_EOF) {
            break;
        }
        assert(r == TRACK_OK && count > 0U);
        total_read += count;
    }
    assert(total_read == 16000U);
    assert(track_close() == TRACK_OK);

    /* 3. Small Xing/Info MP3 (< STREAM_PROBE_BYTES) followed by trailing blob clamps first read */
    memset(data, 0x33, 2000U);
    memcpy(data, hdr, sizeof hdr);
    memset(data + 4U, 0, 120U);
    memcpy(data + 36U, "Info", 4U);
    write_be32(data + 40U, 0x03U);
    write_be32(data + 44U, 1U);
    write_be32(data + 48U, 1044U);
    memcpy(data + 1044U, "TAG", 3U);

    fixture(data, 1600U);
    assert(track_open("small_xing_trailing.mp3") == TRACK_OK);
    total_read = 0U;
    for (;;) {
        TrackReadResult r = track_read(chunk, sizeof chunk, &count);
        if (r == TRACK_EOF) {
            break;
        }
        assert(r == TRACK_OK && count > 0U);
        total_read += count;
    }
    assert(total_read == 1044U);
    assert(track_close() == TRACK_OK);
}

static void assert_tchar_eq(const TCHAR *actual, const uint16_t *expected)
{
    size_t i = 0U;
    for (;;) {
        assert((uint16_t)actual[i] == expected[i]);
        if (expected[i] == 0U) {
            break;
        }
        i++;
    }
}

static void sd_write_helpers_utf16_and_error_paths(void)
{
    static const uint16_t utf16_dir[] = {'0', ':', '/', 0x6B4CU, 0x66F2U, 0};
    static const uint16_t utf16_part[] = {
        '0', ':', '/', 0x6B4CU, 0x66F2U, '/', 0x97F3U, 0x4E50U, '.', 'm', 'p', '3', '.', 'p', 'a', 'r', 't', 0
    };
    static const uint16_t utf16_final[] = {
        '0', ':', '/', 0x6B4CU, 0x66F2U, '/', 0x97F3U, 0x4E50U, '.', 'm', 'p', '3', 0
    };
    const uint8_t payload[] = {1U, 2U, 3U, 4U, 5U, 6U};
    uint64_t free_bytes = 99ULL;
    uint64_t total_bytes = 99ULL;
    size_t written = 99U;

    /* get_space: NULL guard, success math, and error path. */
    fixture(payload, sizeof payload);
    mock_free_clusters = 250U;
    mock_fs_info.csize = 64U;
    mock_fs_info.n_fatent = 1002U;
    assert(!track_sd_get_space(NULL, &total_bytes));
    assert(!track_sd_get_space(&free_bytes, NULL));
    assert(track_sd_get_space(&free_bytes, &total_bytes));
    assert(free_bytes == 250ULL * 64ULL * 512ULL);
    assert(total_bytes == 1000ULL * 64ULL * 512ULL);
    assert(getfree_calls == 1U && mount_calls == 1U);

    getfree_result = FR_DISK_ERR;
    assert(!track_sd_get_space(&free_bytes, &total_bytes));
    assert(free_bytes == 0ULL && total_bytes == 0ULL);
    assert(track_last_error() == (uint32_t)FR_DISK_ERR);
    getfree_result = FR_OK;
    mock_fs_info.n_fatent = 2U;
    assert(!track_sd_get_space(&free_bytes, &total_bytes));

    /* mkdir: UTF-16 encoding and FR_EXIST -> TRACK_OK. */
    fixture(payload, sizeof payload);
    mkdir_result = FR_EXIST;
    assert(track_sd_mkdir("0:/\xE6\xAD\x8C\xE6\x9B\xB2") == TRACK_OK);
    assert_tchar_eq(last_mkdir_path, utf16_dir);
    mkdir_result = FR_DENIED;
    assert(track_sd_mkdir("0:/\xE6\xAD\x8C\xE6\x9B\xB2") == TRACK_IO_ERROR);
    assert(track_last_error() == (uint32_t)FR_DENIED);

    /* open_write failure must keep opened=false so subsequent open_write can succeed. */
    fixture(payload, sizeof payload);
    open_result = FR_DENIED;
    assert(track_sd_open_write("0:/\xE6\xAD\x8C\xE6\x9B\xB2/\xE9\x9F\xB3\xE4\xB9\x90.mp3.part") == TRACK_IO_ERROR);
    assert_tchar_eq(last_open_path, utf16_part);
    assert(last_open_mode == (FA_CREATE_ALWAYS | FA_WRITE));
    assert(track_sd_write(payload, sizeof payload, &written) == TRACK_IO_ERROR && written == 0U);
    assert(track_sd_close_write(true) == TRACK_OK && close_calls == 0U);
    assert(strcmp(sd_op_log, "O") == 0);

    sd_op_log_len = 0U;
    sd_op_log[0] = '\0';
    open_result = FR_OK;
    assert(track_sd_open_write("0:/\xE6\xAD\x8C\xE6\x9B\xB2/\xE9\x9F\xB3\xE4\xB9\x90.mp3.part") == TRACK_OK);
    assert(track_sd_open_write("0:/other.mp3.part") == TRACK_IO_ERROR);
    assert(track_last_error() == (uint32_t)FR_LOCKED);
    assert(track_sd_write(payload, sizeof payload, &written) == TRACK_OK);
    assert(written == sizeof payload && written_len == sizeof payload);
    assert(memcmp(written_data, payload, sizeof payload) == 0);
    assert(track_sd_close_write(true) == TRACK_OK);
    assert(strcmp(sd_op_log, "OWSC") == 0);
    /* close_write is idempotent. */
    assert(track_sd_close_write(true) == TRACK_OK && close_calls == 1U);

    /* close_write must still call f_close and clear opened when f_sync fails. */
    fixture(payload, sizeof payload);
    assert(track_sd_open_write("0:/syncfail.part") == TRACK_OK);
    sync_result = FR_DISK_ERR;
    close_result = FR_INVALID_OBJECT;
    assert(track_sd_close_write(true) == TRACK_IO_ERROR);
    assert(track_last_error() == (uint32_t)FR_DISK_ERR);
    assert(sync_calls == 1U && close_calls == 1U);
    sync_result = FR_OK;
    close_result = FR_OK;
    assert(track_sd_open_write("0:/after_syncfail.part") == TRACK_OK);
    assert(track_sd_close_write(false) == TRACK_OK);
    assert(sync_calls == 1U && close_calls == 2U);

    /* short write indicates disk full / IO error. */
    fixture(payload, sizeof payload);
    max_write = 3U;
    assert(track_sd_open_write("0:/short.part") == TRACK_OK);
    assert(track_sd_write(payload, sizeof payload, &written) == TRACK_IO_ERROR);
    assert(written == 3U && track_last_error() == (uint32_t)FR_DENIED);
    assert(track_sd_close_write(false) == TRACK_OK);

    /* unlink: UTF-16 encoding and FR_NO_FILE -> TRACK_NOT_FOUND. */
    fixture(payload, sizeof payload);
    unlink_result = FR_NO_FILE;
    assert(track_sd_unlink("0:/\xE6\xAD\x8C\xE6\x9B\xB2/\xE9\x9F\xB3\xE4\xB9\x90.mp3") == TRACK_NOT_FOUND);
    assert_tchar_eq(last_unlink_path, utf16_final);

    /* rename: two distinct UTF-16 buffers, overwrite via FR_EXIST -> unlink + rename. */
    fixture(payload, sizeof payload);
    assert(track_sd_rename("0:/\xE6\xAD\x8C\xE6\x9B\xB2/\xE9\x9F\xB3\xE4\xB9\x90.mp3.part",
                           "0:/\xE6\xAD\x8C\xE6\x9B\xB2/\xE9\x9F\xB3\xE4\xB9\x90.mp3") == TRACK_OK);
    assert_tchar_eq(last_rename_old, utf16_part);
    assert_tchar_eq(last_rename_new, utf16_final);
    assert(rename_calls == 1U && unlink_calls == 0U);

    fixture(payload, sizeof payload);
    rename_first_result = FR_EXIST;
    rename_result = FR_OK;
    unlink_result = FR_OK;
    assert(track_sd_rename("0:/\xE6\xAD\x8C\xE6\x9B\xB2/\xE9\x9F\xB3\xE4\xB9\x90.mp3.part",
                           "0:/\xE6\xAD\x8C\xE6\x9B\xB2/\xE9\x9F\xB3\xE4\xB9\x90.mp3") == TRACK_OK);
    assert(strcmp(sd_op_log, "RUR") == 0);
    assert_tchar_eq(last_unlink_path, utf16_final);
    assert_tchar_eq(last_rename_old, utf16_part);
    assert_tchar_eq(last_rename_new, utf16_final);
}

int main(void)
{
    large_artwork_is_skipped_not_buffered();
    short_reads_preserve_the_untagged_prefix();
    failures_are_not_eof();
    persistent_mount_reused_until_disk_error_or_unmount();
    xing_info_header_duration_and_nonlinear_toc_seek();
    vbri_header_duration_and_linear_seek();
    cbr_duration_excludes_id3v1_tag_and_seeks_linearly();
    mp3_read_stops_before_trailing_tags_and_blobs();
    unseekable_and_closed_streams_fail_safely();
    riff_wave_pcm_extensible_padding_eof_clamp_and_seek();
    mpeg1_32khz_and_mpeg2_22khz_probe_and_seek();
    flac_seektable_and_linear_seek();
    m4a_alac_and_aac_probe_stream_and_seek();
    ape_container_stream_seek_and_reject();
    {
        const uint8_t data[] = {0xFF, 0xFB, 0x90, 0};
        fixture(data, sizeof data);
        expect_chinese_path = true;
        assert(track_open("\xE9\x9F\xB3\xE4\xB9\x90.mp3") == TRACK_OK);
        assert(track_close() == TRACK_OK);
    }
    sd_write_helpers_utf16_and_error_paths();
    puts("PASS: track reader seek, fragmented reads, EOF, and errors");
    return 0;
}
