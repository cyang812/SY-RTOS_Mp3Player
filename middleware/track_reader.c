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
static const uint16_t mpeg2_l3_kbps[16] = {
    0, 8, 16, 24, 32, 40, 48, 56,
    64, 80, 96, 112, 128, 144, 160, 0
};
static const uint8_t wav_pcm_guid[16] = {
    0x01U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x10U, 0x00U,
    0x80U, 0x00U, 0x00U, 0xAAU, 0x00U, 0x38U, 0x9BU, 0x71U
};
static FATFS filesystem;
static FIL file;
static bool mounted;
static bool opened;
static bool is_wav;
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
static uint16_t cbr_channels;

#if _USE_LFN == 0 || _LFN_UNICODE == 0
#error "The library requires Unicode long filenames."
#endif

static uint16_t read_be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t read_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) |
           ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) |
           (uint32_t)p[3];
}

static uint16_t read_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | (uint16_t)((uint16_t)p[1] << 8));
}

static uint32_t read_le32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint32_t map_output_rate(uint32_t src_rate)
{
    switch (src_rate) {
    case 32000U:
    case 44100U:
    case 48000U:
        return src_rate;
    case 16000U:
    case 22050U:
    case 24000U:
        return src_rate * 2U;
    case 8000U:
    case 11025U:
    case 12000U:
        return src_rate * 4U;
    default:
        return 0U;
    }
}

static uint32_t resolve_mpeg_source_rate(uint32_t ver_bits, uint32_t sr_idx)
{
    if (sr_idx >= 3U) {
        return 0U;
    }
    if (ver_bits == 3U) {
        return sr_idx == 0U ? 44100U : (sr_idx == 1U ? 48000U : 32000U);
    }
    if (ver_bits == 2U) {
        return sr_idx == 0U ? 22050U : (sr_idx == 1U ? 24000U : 16000U);
    }
    if (ver_bits == 0U) {
        return sr_idx == 0U ? 11025U : (sr_idx == 1U ? 12000U : 8000U);
    }
    return 0U;
}

static void reset_stream_state(void)
{
    is_wav = false;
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
    cbr_channels = 0;
}

static void finalize_cbr_duration(void)
{
    if (cbr_bitrate_bps == 0U || cbr_sample_rate == 0U ||
        audio_bytes <= cbr_frame_pos ||
        audio_bytes - cbr_frame_pos < cbr_frame_size) {
        memset(&stream_info, 0, sizeof stream_info);
        return;
    }
    stream_info.codec = TRACK_CODEC_MP3;
    stream_info.sample_rate = map_output_rate(cbr_sample_rate);
    stream_info.source_sample_rate = cbr_sample_rate;
    stream_info.bitrate_bps = cbr_bitrate_bps;
    stream_info.channels = cbr_channels;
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
    cbr_channels = 0;

    for (pos = 0; pos + 4U <= probe_used; pos++) {
        const uint8_t *hdr = probe_buf + pos;
        uint32_t ver_bits;
        bool is_mpeg1;
        uint32_t br_idx;
        uint32_t sr_idx;
        uint32_t bitrate_bps;
        uint32_t src_rate;
        uint32_t out_rate;
        uint32_t samples_per_frame;
        uint32_t channels;
        uint32_t padding;
        uint32_t frame_size;
        uint32_t hdr_len;
        uint32_t side_info;
        uint32_t xing_off;
        uint32_t vbri_off;

        if (hdr[0] != 0xFFU || (hdr[1] & 0xE0U) != 0xE0U) {
            continue;
        }
        ver_bits = ((uint32_t)hdr[1] >> 3) & 3U;
        if (ver_bits == 1U || (((uint32_t)hdr[1] >> 1) & 3U) != 1U) {
            continue;
        }
        is_mpeg1 = (ver_bits == 3U);
        hdr_len = ((hdr[1] & 0x01U) == 0U) ? 6U : 4U;
        if (probe_used - pos < hdr_len) {
            continue;
        }
        br_idx = ((uint32_t)hdr[2] >> 4) & 0x0FU;
        sr_idx = ((uint32_t)hdr[2] >> 2) & 0x03U;
        src_rate = resolve_mpeg_source_rate(ver_bits, sr_idx);
        if (br_idx == 0U || br_idx == 15U || src_rate == 0U) {
            continue;
        }
        out_rate = map_output_rate(src_rate);
        bitrate_bps = (uint32_t)(is_mpeg1 ? mpeg1_l3_kbps[br_idx]
                                          : mpeg2_l3_kbps[br_idx]) * 1000U;
        samples_per_frame = is_mpeg1 ? 1152U : 576U;
        padding = ((uint32_t)hdr[2] >> 1) & 1U;
        frame_size = ((is_mpeg1 ? 144U : 72U) * bitrate_bps) / src_rate + padding;
        if (audio_bytes <= pos || audio_bytes - pos < frame_size) {
            continue;
        }

        channels = (((hdr[3] >> 6) & 3U) == 3U) ? 1U : 2U;
        stream_info.codec = TRACK_CODEC_MP3;
        stream_info.sample_rate = out_rate;
        stream_info.source_sample_rate = src_rate;
        stream_info.bitrate_bps = bitrate_bps;
        stream_info.channels = (uint16_t)channels;
        side_info = is_mpeg1 ? (channels == 1U ? 17U : 32U)
                             : (channels == 1U ? 9U : 17U);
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
                    ((uint64_t)total_frames * (uint64_t)samples_per_frame * 1000ULL) / src_rate);
                if (stream_info.duration_ms > 0U) {
                    stream_info.bitrate_bps = (uint32_t)(
                        ((uint64_t)audio_bytes * 8000ULL) / stream_info.duration_ms);
                }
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
                ((uint64_t)total_frames * (uint64_t)samples_per_frame * 1000ULL) / src_rate);
            if (stream_info.duration_ms > 0U) {
                stream_info.bitrate_bps = (uint32_t)(
                    ((uint64_t)audio_bytes * 8000ULL) / stream_info.duration_ms);
            }
            stream_info.seekable =
                (stream_info.duration_ms > 0U && audio_bytes > 0U);
            return;
        }

        cbr_sample_rate = src_rate;
        cbr_bitrate_bps = bitrate_bps;
        cbr_frame_pos = pos;
        cbr_frame_size = frame_size;
        cbr_channels = (uint16_t)channels;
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

static FRESULT read_exact_at(uint32_t offset, uint8_t *dst, uint32_t bytes)
{
    FRESULT result;
    uint32_t used = 0U;

    if (f_tell(&file) != (FSIZE_t)offset) {
        result = f_lseek(&file, (FSIZE_t)offset);
        if (result != FR_OK) {
            return result;
        }
        if (f_tell(&file) != (FSIZE_t)offset) {
            return FR_INT_ERR;
        }
    }
    while (used < bytes) {
        UINT got = 0U;
        result = f_read(&file, dst + used, (UINT)(bytes - used), &got);
        if (result != FR_OK) {
            return result;
        }
        if (got == 0U) {
            return FR_INT_ERR;
        }
        used += (uint32_t)got;
    }
    return FR_OK;
}

static bool parse_ieee80_rate(const uint8_t bytes[10], uint32_t *rate_out)
{
    uint16_t exp_word = read_be16(bytes);
    uint64_t mantissa = ((uint64_t)read_be32(bytes + 2U) << 32) |
                        (uint64_t)read_be32(bytes + 6U);
    int32_t exp;
    uint64_t rate;

    if ((exp_word & 0x8000U) != 0U || mantissa == 0U) {
        return false;
    }
    exp = (int32_t)(exp_word & 0x7FFFU) - 16383;
    if (exp < 0 || exp > 30) {
        return false;
    }
    rate = mantissa >> (63 - exp);
    if (rate == 0U || rate > UINT32_MAX) {
        return false;
    }
    *rate_out = (uint32_t)rate;
    return true;
}

static TrackReadResult open_wav_container(uint32_t file_size)
{
    uint32_t cursor = 12U;
    bool seen_fmt = false;
    bool fmt_valid = false;
    bool fmt_ext = false;
    uint16_t fmt_channels = 0U;
    uint32_t fmt_src_rate = 0U;
    uint32_t fmt_out_rate = 0U;
    uint16_t fmt_block_align = 0U;
    uint16_t fmt_bits = 0U;
    uint32_t fmt_byte_rate = 0U;
    uint16_t fmt_tag = 0U;
    uint16_t fmt_adpcm_spb = 0U;
    FRESULT result;

    is_wav = true;
    stream_probed = true;
    track_file_size = file_size;

    if (file_size >= 44U) {
        while (cursor <= file_size && file_size - cursor >= 8U) {
            uint8_t chunk_hdr[8];
            uint32_t chunk_size;
            uint32_t payload_pos;
            uint32_t avail;
            uint32_t pad;

            result = read_exact_at(cursor, chunk_hdr, sizeof chunk_hdr);
            if (result != FR_OK) {
                return record_error(result);
            }
            chunk_size = read_le32(chunk_hdr + 4U);
            payload_pos = cursor + 8U;
            avail = file_size - payload_pos;

            if (memcmp(chunk_hdr, "fmt ", 4) == 0) {
                uint8_t fmt_buf[40];
                uint32_t fmt_len = chunk_size >= 40U ? 40U : (chunk_size >= 20U ? 20U : 16U);
                uint16_t format_tag;
                uint16_t sub_tag;
                uint16_t bits_per_sample;
                bool tag_ok;
                bool ext_ok = false;

                if (seen_fmt || chunk_size < 16U || chunk_size > avail) {
                    fmt_valid = false;
                    break;
                }
                seen_fmt = true;
                result = read_exact_at(payload_pos, fmt_buf, fmt_len);
                if (result != FR_OK) {
                    return record_error(result);
                }
                format_tag = read_le16(fmt_buf + 0U);
                fmt_channels = read_le16(fmt_buf + 2U);
                fmt_src_rate = read_le32(fmt_buf + 4U);
                fmt_byte_rate = read_le32(fmt_buf + 8U);
                fmt_block_align = read_le16(fmt_buf + 12U);
                bits_per_sample = read_le16(fmt_buf + 14U);
                fmt_out_rate = map_output_rate(fmt_src_rate);
                fmt_bits = bits_per_sample;
                fmt_tag = format_tag;

                sub_tag = format_tag;
                if (format_tag == 0xFFFEU && chunk_size >= 40U) {
                    uint16_t cb_size = read_le16(fmt_buf + 16U);
                    if (cb_size >= 22U &&
                        memcmp(fmt_buf + 26U, wav_pcm_guid + 2U, 14U) == 0) {
                        sub_tag = read_le16(fmt_buf + 24U);
                    } else {
                        sub_tag = 0U;
                    }
                }

                tag_ok = (sub_tag == 1U);
                if (format_tag == 0xFFFEU && tag_ok && chunk_size >= 40U) {
                    uint16_t valid_bits = read_le16(fmt_buf + 18U);
                    tag_ok = (valid_bits == 0U || valid_bits == bits_per_sample);
                }

                if (tag_ok &&
                    (fmt_channels == 1U || fmt_channels == 2U) &&
                    bits_per_sample == 16U &&
                    fmt_block_align == (uint16_t)(fmt_channels * 2U) &&
                    fmt_out_rate != 0U) {
                    fmt_valid = true;
                    fmt_ext = false;
                } else if ((fmt_channels == 1U || fmt_channels == 2U) &&
                           (fmt_src_rate == 44100U || fmt_src_rate == 48000U)) {
                    if (sub_tag == 1U &&
                        (bits_per_sample == 8U || bits_per_sample == 24U || bits_per_sample == 32U) &&
                        fmt_block_align == (uint16_t)(fmt_channels * (bits_per_sample / 8U))) {
                        ext_ok = true;
                    } else if ((sub_tag == 6U || sub_tag == 7U) &&
                               bits_per_sample == 8U &&
                               fmt_block_align == fmt_channels) {
                        ext_ok = true;
                    } else if (format_tag == 0x0011U && bits_per_sample == 4U &&
                               fmt_block_align >= (uint16_t)(4U * fmt_channels)) {
                        uint16_t data_bytes = (uint16_t)(fmt_block_align - 4U * fmt_channels);
                        if ((data_bytes % (4U * fmt_channels)) == 0U) {
                            fmt_adpcm_spb = (uint16_t)(1U + (data_bytes * 2U) / fmt_channels);
                            if (fmt_len >= 20U) {
                                uint16_t cb_size = read_le16(fmt_buf + 16U);
                                if (cb_size >= 2U) {
                                    uint16_t spb = read_le16(fmt_buf + 18U);
                                    if (spb > 0U && spb <= fmt_adpcm_spb) {
                                        fmt_adpcm_spb = spb;
                                    }
                                }
                            }
                            ext_ok = true;
                        }
                    }
                    if (!ext_ok) {
                        fmt_valid = false;
                        break;
                    }
                    fmt_valid = true;
                    fmt_ext = true;
                } else {
                    fmt_valid = false;
                    break;
                }
            } else if (memcmp(chunk_hdr, "data", 4) == 0) {
                uint32_t usable;
                uint32_t total_frames;

                if (!fmt_valid) {
                    break;
                }
                if (fmt_ext) {
                    usable = chunk_size < avail ? chunk_size : avail;
                    result = f_lseek(&file, (FSIZE_t)0U);
                    if (result != FR_OK) {
                        return record_error(result);
                    }
                    if (f_tell(&file) != (FSIZE_t)0U) {
                        return record_error(FR_INT_ERR);
                    }
                    is_wav = false;
                    audio_offset = 0U;
                    audio_bytes = file_size;
                    stream_info.codec = TRACK_CODEC_WAV_EXT;
                    stream_info.sample_rate = fmt_src_rate;
                    stream_info.source_sample_rate = fmt_src_rate;
                    stream_info.channels = fmt_channels;
                    stream_info.bits_per_sample = fmt_bits;
                    stream_info.block_align = fmt_block_align;
                    if (fmt_tag == 0x0011U && fmt_adpcm_spb > 0U && fmt_block_align > 0U) {
                        uint32_t blocks = usable / (uint32_t)fmt_block_align;
                        total_frames = blocks * (uint32_t)fmt_adpcm_spb;
                        stream_info.bitrate_bps = fmt_byte_rate != 0U ?
                            fmt_byte_rate * 8U : fmt_src_rate * (uint32_t)fmt_channels * 4U;
                    } else {
                        total_frames = fmt_block_align > 0U ? usable / (uint32_t)fmt_block_align : 0U;
                        stream_info.bitrate_bps = fmt_src_rate * (uint32_t)fmt_channels * (uint32_t)fmt_bits;
                    }
                    stream_info.duration_ms = total_frames > 0U ?
                        (uint32_t)(((uint64_t)total_frames * 1000ULL) / (uint64_t)fmt_src_rate) : 0U;
                    stream_info.seekable = false;
                    return TRACK_OK;
                }

                usable = chunk_size < avail ? chunk_size : avail;
                usable -= usable % (uint32_t)fmt_block_align;

                result = f_lseek(&file, (FSIZE_t)payload_pos);
                if (result != FR_OK) {
                    return record_error(result);
                }
                if (f_tell(&file) != (FSIZE_t)payload_pos) {
                    return record_error(FR_INT_ERR);
                }

                audio_offset = payload_pos;
                audio_bytes = usable;
                total_frames = usable / (uint32_t)fmt_block_align;
                stream_info.codec = TRACK_CODEC_WAV;
                stream_info.sample_rate = fmt_out_rate;
                stream_info.source_sample_rate = fmt_src_rate;
                stream_info.channels = fmt_channels;
                stream_info.bits_per_sample = 16U;
                stream_info.block_align = fmt_block_align;
                stream_info.bitrate_bps = fmt_src_rate * (uint32_t)fmt_channels * 16U;
                stream_info.duration_ms = (uint32_t)(
                    ((uint64_t)total_frames * 1000ULL) / (uint64_t)fmt_src_rate);
                stream_info.seekable =
                    (stream_info.duration_ms > 0U && usable > 0U);
                return TRACK_OK;
            }

            if (chunk_size > avail) {
                break;
            }
            pad = chunk_size & 1U;
            if (pad > avail - chunk_size) {
                break;
            }
            cursor = payload_pos + chunk_size + pad;
        }
    }

    result = f_lseek(&file, (FSIZE_t)file_size);
    if (result != FR_OK) {
        return record_error(result);
    }
    if (f_tell(&file) != (FSIZE_t)file_size) {
        return record_error(FR_INT_ERR);
    }
    audio_offset = file_size;
    audio_bytes = 0U;
    memset(&stream_info, 0, sizeof stream_info);
    stream_info.codec = TRACK_CODEC_UNSUPPORTED;
    return TRACK_OK;
}

static TrackReadResult open_aiff_container(uint32_t file_size, bool is_aifc)
{
    uint32_t cursor = 12U;
    bool comm_ok = false;
    uint16_t channels = 0U;
    uint32_t num_frames = 0U;
    uint16_t bits = 0U;
    uint32_t rate = 0U;
    FRESULT result;

    is_wav = false;
    stream_probed = true;
    track_file_size = file_size;

    while (cursor <= file_size && file_size - cursor >= 8U) {
        uint8_t chunk_hdr[8];
        uint32_t chunk_size;
        uint32_t payload_pos;
        uint32_t avail;
        uint32_t pad;

        result = read_exact_at(cursor, chunk_hdr, sizeof chunk_hdr);
        if (result != FR_OK) {
            return record_error(result);
        }
        chunk_size = read_be32(chunk_hdr + 4U);
        payload_pos = cursor + 8U;
        avail = file_size - payload_pos;

        if (memcmp(chunk_hdr, "COMM", 4) == 0) {
            uint8_t comm[22];
            uint32_t min_len = is_aifc ? 22U : 18U;
            bool codec_ok = true;

            if (chunk_size < min_len || chunk_size > avail) {
                break;
            }
            result = read_exact_at(payload_pos, comm, min_len);
            if (result != FR_OK) {
                return record_error(result);
            }
            channels = read_be16(comm + 0U);
            num_frames = read_be32(comm + 2U);
            bits = read_be16(comm + 6U);
            if (!parse_ieee80_rate(comm + 8U, &rate)) {
                break;
            }
            if (is_aifc) {
                if (memcmp(comm + 18U, "NONE", 4) == 0 || memcmp(comm + 18U, "sowt", 4) == 0) {
                    codec_ok = (bits == 8U || bits == 16U || bits == 24U || bits == 32U);
                } else if (memcmp(comm + 18U, "alaw", 4) == 0 || memcmp(comm + 18U, "ALAW", 4) == 0 ||
                           memcmp(comm + 18U, "ulaw", 4) == 0 || memcmp(comm + 18U, "ULAW", 4) == 0) {
                    codec_ok = (bits == 8U || bits == 16U);
                } else {
                    codec_ok = false;
                }
            } else {
                codec_ok = (bits == 8U || bits == 16U || bits == 24U || bits == 32U);
            }
            if ((channels != 1U && channels != 2U) ||
                (rate != 44100U && rate != 48000U) ||
                !codec_ok) {
                break;
            }
            comm_ok = true;
            break;
        }
        if (chunk_size > avail) {
            break;
        }
        pad = chunk_size & 1U;
        if (pad > avail - chunk_size) {
            break;
        }
        cursor = payload_pos + chunk_size + pad;
    }

    if (comm_ok) {
        result = f_lseek(&file, (FSIZE_t)0U);
        if (result != FR_OK) {
            return record_error(result);
        }
        if (f_tell(&file) != (FSIZE_t)0U) {
            return record_error(FR_INT_ERR);
        }
        audio_offset = 0U;
        audio_bytes = file_size;
        stream_info.codec = TRACK_CODEC_AIFF;
        stream_info.sample_rate = rate;
        stream_info.source_sample_rate = rate;
        stream_info.channels = channels;
        stream_info.bits_per_sample = bits;
        stream_info.bitrate_bps = rate * (uint32_t)channels * (uint32_t)bits;
        stream_info.duration_ms = num_frames > 0U ?
            (uint32_t)(((uint64_t)num_frames * 1000ULL) / (uint64_t)rate) : 0U;
        stream_info.seekable = false;
        return TRACK_OK;
    }

    result = f_lseek(&file, (FSIZE_t)file_size);
    if (result != FR_OK) {
        return record_error(result);
    }
    audio_offset = file_size;
    audio_bytes = 0U;
    memset(&stream_info, 0, sizeof stream_info);
    stream_info.codec = TRACK_CODEC_UNSUPPORTED;
    return TRACK_OK;
}

static TrackReadResult open_flac_container(uint32_t file_size)
{
    uint8_t meta[38];
    FRESULT result;
    uint32_t block_len;
    uint16_t max_block;
    uint32_t rate;
    uint16_t channels;
    uint16_t bits;
    uint64_t total_samples;

    is_wav = false;
    stream_probed = true;
    track_file_size = file_size;

    if (file_size >= 42U) {
        result = read_exact_at(4U, meta, sizeof meta);
        if (result != FR_OK) {
            return record_error(result);
        }
        block_len = ((uint32_t)meta[1] << 16) | ((uint32_t)meta[2] << 8) | (uint32_t)meta[3];
        if ((meta[0] & 0x7FU) == 0U && block_len == 34U) {
            const uint8_t *si = meta + 4U;
            max_block = read_be16(si + 2U);
            rate = ((uint32_t)si[10] << 12) | ((uint32_t)si[11] << 4) | ((uint32_t)si[12] >> 4);
            channels = (uint16_t)(((si[12] >> 1) & 0x07U) + 1U);
            bits = (uint16_t)((((uint16_t)(si[12] & 0x01U) << 4) | ((uint16_t)si[13] >> 4)) + 1U);
            total_samples = ((uint64_t)(si[13] & 0x0FU) << 32) | (uint64_t)read_be32(si + 14U);

            if ((rate == 44100U || rate == 48000U) &&
                (channels == 1U || channels == 2U) &&
                (bits == 8U || bits == 16U || bits == 24U) &&
                max_block >= 16U && max_block <= 4608U) {
                result = f_lseek(&file, (FSIZE_t)0U);
                if (result != FR_OK) {
                    return record_error(result);
                }
                if (f_tell(&file) != (FSIZE_t)0U) {
                    return record_error(FR_INT_ERR);
                }
                audio_offset = 0U;
                audio_bytes = file_size;
                stream_info.codec = TRACK_CODEC_FLAC;
                stream_info.sample_rate = rate;
                stream_info.source_sample_rate = rate;
                stream_info.channels = channels;
                stream_info.bits_per_sample = bits;
                stream_info.duration_ms = total_samples > 0U ?
                    (uint32_t)((total_samples * 1000ULL) / (uint64_t)rate) : 0U;
                stream_info.bitrate_bps = stream_info.duration_ms > 0U ?
                    (uint32_t)(((uint64_t)file_size * 8000ULL) / (uint64_t)stream_info.duration_ms) :
                    (rate * (uint32_t)channels * (uint32_t)bits);
                stream_info.seekable = false;
                return TRACK_OK;
            }
        }
    }

    result = f_lseek(&file, (FSIZE_t)file_size);
    if (result != FR_OK) {
        return record_error(result);
    }
    audio_offset = file_size;
    audio_bytes = 0U;
    memset(&stream_info, 0, sizeof stream_info);
    stream_info.codec = TRACK_CODEC_UNSUPPORTED;
    return TRACK_OK;
}

TrackReadResult track_open(const char *path)
{
    uint8_t header[12];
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
    needed = file_size < 10U ? (UINT)file_size : 10U;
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
    if (file_size >= 12U && used == 10U &&
        (memcmp(header, "RIFF", 4) == 0 || memcmp(header, "FORM", 4) == 0)) {
        while (used < 12U) {
            UINT got = 0;
            result = f_read(&file, header + used, 12U - used, &got);
            if (result != FR_OK) {
                return record_error(result);
            }
            if (got == 0) {
                return record_error(FR_INT_ERR);
            }
            used += got;
        }
        if (memcmp(header, "RIFF", 4) == 0 && memcmp(header + 8U, "WAVE", 4) == 0) {
            return open_wav_container(file_size);
        }
        if (memcmp(header, "FORM", 4) == 0 &&
            (memcmp(header + 8U, "AIFF", 4) == 0 || memcmp(header + 8U, "AIFC", 4) == 0)) {
            return open_aiff_container(file_size, memcmp(header + 8U, "AIFC", 4) == 0);
        }
    }
    if (used >= 4U && memcmp(header, "fLaC", 4) == 0) {
        return open_flac_container(file_size);
    }
    tag = id3_audio_offset(header, used <= 10U ? used : 10U, file_size, &offset);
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
    UINT request_len;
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
    request_len = (UINT)capacity;
    if (is_wav) {
        uint32_t data_end = audio_offset + audio_bytes;
        uint32_t remain_wav;
        if (pos_before >= (FSIZE_t)data_end) {
            return TRACK_EOF;
        }
        remain_wav = data_end - (uint32_t)pos_before;
        if (request_len > (UINT)remain_wav) {
            request_len = (UINT)remain_wav;
        }
    }
    result = f_read(&file, dst, request_len, &got);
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
    if (stream_info.codec == TRACK_CODEC_WAV) {
        uint64_t total_frames;
        uint64_t target_frame;
        if (stream_info.block_align == 0U || stream_info.source_sample_rate == 0U) {
            return record_error(FR_INVALID_PARAMETER);
        }
        total_frames = (uint64_t)(audio_bytes / (uint32_t)stream_info.block_align);
        if (target_ms >= stream_info.duration_ms) {
            target_frame = total_frames;
        } else {
            target_frame = ((uint64_t)clamped_ms *
                            (uint64_t)stream_info.source_sample_rate) / 1000ULL;
            if (target_frame > total_frames) {
                target_frame = total_frames;
            }
        }
        byte_offset = audio_offset +
                      (uint32_t)(target_frame * (uint64_t)stream_info.block_align);
        result = f_lseek(&file, (FSIZE_t)byte_offset);
        if (result != FR_OK) {
            return record_error(result);
        }
        if (f_tell(&file) != (FSIZE_t)byte_offset) {
            return record_error(FR_INT_ERR);
        }
        if (landed_ms != NULL) {
            *landed_ms = (uint32_t)(
                (target_frame * 1000ULL) / (uint64_t)stream_info.source_sample_rate);
        }
        return TRACK_OK;
    }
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
