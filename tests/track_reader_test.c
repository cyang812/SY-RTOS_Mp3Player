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

int main(void)
{
    large_artwork_is_skipped_not_buffered();
    short_reads_preserve_the_untagged_prefix();
    failures_are_not_eof();
    persistent_mount_reused_until_disk_error_or_unmount();
    xing_info_header_duration_and_nonlinear_toc_seek();
    vbri_header_duration_and_linear_seek();
    cbr_duration_excludes_id3v1_tag_and_seeks_linearly();
    unseekable_and_closed_streams_fail_safely();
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
