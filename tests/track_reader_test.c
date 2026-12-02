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
    riff_wave_pcm_extensible_padding_eof_clamp_and_seek();
    mpeg1_32khz_and_mpeg2_22khz_probe_and_seek();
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
