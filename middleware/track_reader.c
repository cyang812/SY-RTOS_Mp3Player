#include "track_reader.h"
#include <stdbool.h>
#include <limits.h>
#include <string.h>
#include "ff.h"
#include "id3_skip.h"
#include "filesystem_path.h"
#include "player_config.h"

#if _FS_EXFAT != 0
#error "The Phase 1 track reader requires 32-bit FAT file sizes."
#endif

#define STREAM_PROBE_BYTES 1536U
#define XING_TOC_ENTRIES   100U

static const TCHAR drive[] = {'0', ':', 0};
static const uint16_t mpeg1_l3_kbps[16] = {
    0, 32, 40, 48, 56, 64, 80, 96,
    112, 128, 160, 192, 224, 256, 320, 0
};
static FATFS filesystem;
static FIL file;
static bool mounted;
static bool opened;
static uint32_t last_error;
static TCHAR native_path[PLAYER_PATH_CAPACITY];
static uint32_t track_file_size;
static uint32_t audio_offset;
static uint32_t audio_bytes;
static bool stream_probed;
static bool cbr_needs_tag_check;
static uint32_t probe_used;
static uint8_t probe_buf[STREAM_PROBE_BYTES];
static TrackStreamInfo stream_info;
static bool has_toc;
static uint32_t xing_bytes;
static uint8_t toc[XING_TOC_ENTRIES];
static uint32_t cbr_sample_rate;
static uint32_t cbr_bitrate_bps;
static uint32_t cbr_frame_pos;
static uint32_t cbr_frame_size;

#if _USE_LFN == 0 || _LFN_UNICODE == 0
#error "The library requires Unicode long filenames."
#endif

static uint32_t read_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) |
           ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) |
           (uint32_t)p[3];
}

static void reset_stream_state(void)
{
    track_file_size = 0;
    audio_offset = 0;
    audio_bytes = 0;
    stream_probed = true;
    cbr_needs_tag_check = false;
    probe_used = 0;
    memset(&stream_info, 0, sizeof stream_info);
    has_toc = false;
    xing_bytes = 0;
    memset(toc, 0, sizeof toc);
    cbr_sample_rate = 0;
    cbr_bitrate_bps = 0;
    cbr_frame_pos = 0;
    cbr_frame_size = 0;
}

static void finalize_cbr_duration(void)
{
    if (cbr_bitrate_bps == 0U || cbr_sample_rate == 0U ||
        audio_bytes <= cbr_frame_pos ||
        audio_bytes - cbr_frame_pos < cbr_frame_size) {
        memset(&stream_info, 0, sizeof stream_info);
        return;
    }
    stream_info.sample_rate = cbr_sample_rate;
    stream_info.duration_ms =
        (uint32_t)(((uint64_t)audio_bytes * 8000ULL) / cbr_bitrate_bps);
    stream_info.seekable =
        (stream_info.duration_ms > 0U && audio_bytes > 0U);
}

static void parse_probe_buffer(void)
{
    uint32_t pos;

    memset(&stream_info, 0, sizeof stream_info);
    has_toc = false;
    xing_bytes = 0;
    cbr_needs_tag_check = false;
    cbr_sample_rate = 0;
    cbr_bitrate_bps = 0;
    cbr_frame_pos = 0;
    cbr_frame_size = 0;

    for (pos = 0; pos + 4U <= probe_used; pos++) {
        const uint8_t *hdr = probe_buf + pos;
        uint32_t br_idx;
        uint32_t sr_idx;
        uint32_t bitrate_bps;
        uint32_t sample_rate;
        uint32_t padding;
        uint32_t frame_size;
        uint32_t hdr_len;
        uint32_t side_info;
        uint32_t xing_off;
        uint32_t vbri_off;

        if (hdr[0] != 0xFFU || (hdr[1] & 0xE0U) != 0xE0U) {
            continue;
        }
        if (((hdr[1] >> 3) & 3U) != 3U || ((hdr[1] >> 1) & 3U) != 1U) {
            continue;
        }
        hdr_len = ((hdr[1] & 0x01U) == 0U) ? 6U : 4U;
        if (probe_used - pos < hdr_len) {
            continue;
        }
        br_idx = ((uint32_t)hdr[2] >> 4) & 0x0FU;
        sr_idx = ((uint32_t)hdr[2] >> 2) & 0x03U;
        if (br_idx == 0U || br_idx == 15U || (sr_idx != 0U && sr_idx != 1U)) {
            continue;
        }
        bitrate_bps = (uint32_t)mpeg1_l3_kbps[br_idx] * 1000U;
        sample_rate = (sr_idx == 0U) ? 44100U : 48000U;
        padding = ((uint32_t)hdr[2] >> 1) & 1U;
        frame_size = (144U * bitrate_bps) / sample_rate + padding;
        if (audio_bytes <= pos || audio_bytes - pos < frame_size) {
            continue;
        }

        stream_info.sample_rate = sample_rate;
        side_info = (((hdr[3] >> 6) & 3U) == 3U) ? 17U : 32U;
        xing_off = pos + hdr_len + side_info;
        vbri_off = pos + hdr_len + 32U;

        if (xing_off + 8U <= probe_used &&
            (memcmp(probe_buf + xing_off, "Xing", 4) == 0 ||
             memcmp(probe_buf + xing_off, "Info", 4) == 0)) {
            uint32_t flags = read_be32(probe_buf + xing_off + 4U);
            uint32_t cursor = xing_off + 8U;
            uint32_t total_frames = 0;
            bool has_frames = false;

            xing_bytes = audio_bytes;
            if ((flags & 0x01U) != 0U && cursor + 4U <= probe_used) {
                total_frames = read_be32(probe_buf + cursor);
                cursor += 4U;
                has_frames = true;
            }
            if ((flags & 0x02U) != 0U && cursor + 4U <= probe_used) {
                uint32_t hdr_bytes = read_be32(probe_buf + cursor);
                cursor += 4U;
                if (hdr_bytes > 0U && hdr_bytes <= audio_bytes) {
                    xing_bytes = hdr_bytes;
                    audio_bytes = hdr_bytes;
                }
            }
            if ((flags & 0x04U) != 0U && cursor + XING_TOC_ENTRIES <= probe_used) {
                memcpy(toc, probe_buf + cursor, XING_TOC_ENTRIES);
                cursor += XING_TOC_ENTRIES;
                has_toc = true;
            }
            if (has_frames) {
                stream_info.duration_ms = (uint32_t)(
                    ((uint64_t)total_frames * 1152ULL * 1000ULL) / sample_rate);
                stream_info.seekable =
                    (stream_info.duration_ms > 0U && audio_bytes > 0U);
                if (!stream_info.seekable) {
                    has_toc = false;
                }
                return;
            }
            has_toc = false;
        } else if (vbri_off + 18U <= probe_used &&
                   memcmp(probe_buf + vbri_off, "VBRI", 4) == 0) {
            uint32_t vbri_bytes = read_be32(probe_buf + vbri_off + 10U);
            uint32_t total_frames = read_be32(probe_buf + vbri_off + 14U);

            if (vbri_bytes > 0U && vbri_bytes <= audio_bytes) {
                audio_bytes = vbri_bytes;
            }
            stream_info.duration_ms = (uint32_t)(
                ((uint64_t)total_frames * 1152ULL * 1000ULL) / sample_rate);
            stream_info.seekable =
                (stream_info.duration_ms > 0U && audio_bytes > 0U);
            return;
        }

        cbr_sample_rate = sample_rate;
        cbr_bitrate_bps = bitrate_bps;
        cbr_frame_pos = pos;
        cbr_frame_size = frame_size;
        if (track_file_size >= audio_offset + 128U) {
            uint32_t raw_bytes = track_file_size - audio_offset;
            if (raw_bytes <= probe_used) {
                if (memcmp(probe_buf + raw_bytes - 128U, "TAG", 3) == 0) {
                    audio_bytes = raw_bytes - 128U;
                }
            } else {
                cbr_needs_tag_check = true;
            }
        }
        finalize_cbr_duration();
        return;
    }
}

static FRESULT ensure_stream_probed(void)
{
    FSIZE_t saved;
    uint32_t raw_bytes;
    uint32_t target;
    FRESULT result;

    if (stream_probed) {
        return FR_OK;
    }
    saved = f_tell(&file);
    raw_bytes = track_file_size > audio_offset ? (track_file_size - audio_offset) : 0U;
    target = raw_bytes < STREAM_PROBE_BYTES ? raw_bytes : STREAM_PROBE_BYTES;

    if (probe_used < target) {
        FSIZE_t want = (FSIZE_t)(audio_offset + probe_used);
        if (saved != want) {
            result = f_lseek(&file, want);
            if (result != FR_OK) {
                return result;
            }
            if (f_tell(&file) != want) {
                return FR_INT_ERR;
            }
        }
        while (probe_used < target) {
            UINT got = 0;
            result = f_read(&file, probe_buf + probe_used,
                            (UINT)(target - probe_used), &got);
            if (result != FR_OK) {
                (void)f_lseek(&file, saved);
                return result;
            }
            if (got == 0U) {
                (void)f_lseek(&file, saved);
                return FR_INT_ERR;
            }
            probe_used += (uint32_t)got;
        }
        parse_probe_buffer();
    }

    if (cbr_needs_tag_check) {
        uint8_t tag[3];
        uint32_t tag_used = 0;
        FSIZE_t tag_pos = (FSIZE_t)(track_file_size - 128U);
        result = f_lseek(&file, tag_pos);
        if (result != FR_OK) {
            (void)f_lseek(&file, saved);
            return result;
        }
        if (f_tell(&file) != tag_pos) {
            (void)f_lseek(&file, saved);
            return FR_INT_ERR;
        }
        while (tag_used < sizeof tag) {
            UINT got = 0;
            result = f_read(&file, tag + tag_used,
                            (UINT)(sizeof tag - tag_used), &got);
            if (result != FR_OK) {
                (void)f_lseek(&file, saved);
                return result;
            }
            if (got == 0U) {
                (void)f_lseek(&file, saved);
                return FR_INT_ERR;
            }
            tag_used += (uint32_t)got;
        }
        if (memcmp(tag, "TAG", 3) == 0) {
            audio_bytes = raw_bytes - 128U;
        }
        finalize_cbr_duration();
        cbr_needs_tag_check = false;
    }

    if (f_tell(&file) != saved) {
        result = f_lseek(&file, saved);
        if (result != FR_OK) {
            return result;
        }
        if (f_tell(&file) != saved) {
            return FR_INT_ERR;
        }
    }
    stream_probed = true;
    return FR_OK;
}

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
    reset_stream_state();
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
    track_file_size = file_size;
    audio_offset = offset;
    audio_bytes = file_size > offset ? (file_size - offset) : 0U;
    if (audio_bytes > 0U) {
        stream_probed = false;
    }
    return TRACK_OK;
}

TrackReadResult track_read(uint8_t *dst, size_t capacity, size_t *count)
{
    FSIZE_t pos_before;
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
    pos_before = f_tell(&file);
    result = f_read(&file, dst, (UINT)capacity, &got);
    if (result != FR_OK) {
        return record_error(result);
    }
    if (got == 0) {
        return f_eof(&file) ? TRACK_EOF : record_error(FR_INT_ERR);
    }
    if (!stream_probed &&
        pos_before == (FSIZE_t)(audio_offset + probe_used)) {
        uint32_t raw_bytes = track_file_size > audio_offset
                                 ? (track_file_size - audio_offset)
                                 : 0U;
        uint32_t target = raw_bytes < STREAM_PROBE_BYTES ? raw_bytes
                                                         : STREAM_PROBE_BYTES;
        if (probe_used < target) {
            uint32_t remain = target - probe_used;
            uint32_t take = (uint32_t)got < remain ? (uint32_t)got : remain;
            memcpy(probe_buf + probe_used, dst, take);
            probe_used += take;
            if (probe_used == target) {
                parse_probe_buffer();
                if (!cbr_needs_tag_check) {
                    stream_probed = true;
                }
            }
        }
    }
    *count = got;
    return TRACK_OK;
}

void track_get_stream_info(TrackStreamInfo *info)
{
    if (info == NULL) {
        return;
    }
    if (!opened) {
        memset(info, 0, sizeof *info);
        return;
    }
    if (!stream_probed) {
        FRESULT result = ensure_stream_probed();
        if (result != FR_OK) {
            (void)record_error(result);
            memset(info, 0, sizeof *info);
            return;
        }
    }
    *info = stream_info;
}

TrackReadResult track_seek_ms(uint32_t target_ms, uint32_t *landed_ms)
{
    uint32_t clamped_ms;
    uint32_t byte_offset;
    uint32_t audio_end;
    FRESULT result;

    if (landed_ms != NULL) {
        *landed_ms = 0;
    }
    if (!opened) {
        return record_error(FR_INVALID_PARAMETER);
    }
    if (!stream_probed) {
        result = ensure_stream_probed();
        if (result != FR_OK) {
            return record_error(result);
        }
    }
    if (!stream_info.seekable || stream_info.duration_ms == 0U ||
        audio_bytes == 0U) {
        return record_error(FR_INVALID_PARAMETER);
    }

    clamped_ms = target_ms > stream_info.duration_ms ? stream_info.duration_ms
                                                     : target_ms;
    if (has_toc) {
        uint32_t pct_q8 = (uint32_t)(
            ((uint64_t)clamped_ms * 25600ULL) / stream_info.duration_ms);
        uint32_t idx = pct_q8 >> 8;
        uint32_t frac = pct_q8 & 0xFFU;
        int32_t fa = idx >= XING_TOC_ENTRIES ? 256 : (int32_t)toc[idx];
        int32_t fb = idx >= (XING_TOC_ENTRIES - 1U) ? 256
                                                    : (int32_t)toc[idx + 1U];
        int32_t fx_signed = (fa << 8) + (fb - fa) * (int32_t)frac;
        uint32_t fx_q8 = fx_signed < 0
                             ? 0U
                             : (fx_signed > 65536 ? 65536U
                                                  : (uint32_t)fx_signed);
        uint64_t rel = ((uint64_t)xing_bytes * (uint64_t)fx_q8) >> 16;
        if (rel > audio_bytes) {
            rel = audio_bytes;
        }
        byte_offset = audio_offset + (uint32_t)rel;
    } else {
        uint64_t rel = ((uint64_t)audio_bytes * (uint64_t)clamped_ms) /
                       stream_info.duration_ms;
        if (rel > audio_bytes) {
            rel = audio_bytes;
        }
        byte_offset = audio_offset + (uint32_t)rel;
    }

    audio_end = audio_offset + audio_bytes;
    if (byte_offset < audio_offset) {
        byte_offset = audio_offset;
    } else if (byte_offset > audio_end) {
        byte_offset = audio_end;
    }

    result = f_lseek(&file, (FSIZE_t)byte_offset);
    if (result != FR_OK) {
        return record_error(result);
    }
    if (f_tell(&file) != (FSIZE_t)byte_offset) {
        return record_error(FR_INT_ERR);
    }
    if (landed_ms != NULL) {
        *landed_ms = clamped_ms;
    }
    return TRACK_OK;
}

TrackReadResult track_close(void)
{
    FRESULT result;
    if (!opened) {
        reset_stream_state();
        return TRACK_OK;
    }
    result = f_close(&file);
    opened = false;
    reset_stream_state();
    return result == FR_OK ? TRACK_OK : record_error(result);
}

uint32_t track_last_error(void)
{
    return last_error;
}
