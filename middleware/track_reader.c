#include "track_reader.h"
#include <stdbool.h>
#include <limits.h>
#include <string.h>
#include "ff.h"
#include "id3_skip.h"
#include "filesystem_path.h"
#include "player_config.h"
#include "m4a_stream.h"
#include "ape_stream.h"

#if _FS_EXFAT != 0
#error "The Phase 1 track reader requires 32-bit FAT file sizes."
#endif

#define STREAM_PROBE_BYTES   1536U
#define XING_TOC_ENTRIES     100U
#define FLAC_SEEK_POINTS_MAX 64U
#define M4A_STSZ_CACHE_SIZE  16U
#define APE_SEEK_CACHE_SIZE  16U

typedef struct {
    uint64_t sample;
    uint32_t offset;
} FlacSeekPoint;

typedef struct {
    bool active;
    uint8_t config_pkt[APE_CONFIG_PKT_SIZE];
    bool emit_config;
    uint8_t config_pos;
    uint16_t version;
    uint16_t compression;
    uint32_t blocks_per_frame;
    uint32_t final_frame_blocks;
    uint32_t total_frames;
    uint32_t seektable_off;
    uint32_t seektable_count;
    uint32_t seek_base;
    uint32_t first_frame_off;
    uint32_t data_end;
    uint32_t cur_frame;
    uint8_t frame_hdr[APE_FRAME_HDR_SIZE];
    uint8_t frame_hdr_pos;
    uint32_t frame_file_pos;
    uint32_t frame_file_end;
    uint32_t frame_pad_bytes;
    uint32_t seek_cache_base;
    uint32_t seek_cache_count;
    uint32_t seek_cache[APE_SEEK_CACHE_SIZE];
} ApeReaderState;

typedef struct {
    bool active;
    uint8_t config_pkt[M4A_CONFIG_PKT_SIZE];
    bool emit_config;
    uint8_t config_pos;
    uint32_t timescale;
    uint64_t duration_ticks;
    uint32_t stts_off;
    uint32_t stts_count;
    uint32_t stsc_off;
    uint32_t stsc_count;
    uint32_t stsz_off;
    uint32_t stsz_fixed_size;
    uint32_t sample_count;
    uint32_t stco_off;
    uint32_t stco_count;
    bool stco_is_64;
    uint32_t cur_sample;
    uint32_t cur_chunk;
    uint32_t sample_in_chunk;
    uint32_t stsc_idx;
    uint32_t stsc_spc;
    uint32_t stsc_next_chunk;
    uint32_t cur_file_pos;
    uint8_t pkt_hdr[M4A_PACKET_HDR_SIZE];
    uint8_t pkt_hdr_pos;
    uint32_t pkt_remaining;
    uint32_t stsz_cache_base;
    uint32_t stsz_cache_count;
    uint32_t stsz_cache[M4A_STSZ_CACHE_SIZE];
} M4aReaderState;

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
static uint32_t mp3_audio_end;
static bool stream_probed;
static bool cbr_needs_tag_check;
static uint32_t probe_used;
static union {
    uint8_t bytes[STREAM_PROBE_BYTES];
    TCHAR path[STREAM_PROBE_BYTES / sizeof(TCHAR)];
} probe_storage;
#define probe_buf (probe_storage.bytes)
static TrackStreamInfo stream_info;
static bool has_toc;
static uint32_t xing_bytes;
static uint8_t toc[XING_TOC_ENTRIES];
static uint32_t cbr_sample_rate;
static uint32_t cbr_bitrate_bps;
static uint32_t cbr_frame_pos;
static uint32_t cbr_frame_size;
static uint16_t cbr_channels;
static uint32_t flac_first_frame_offset;
static uint64_t flac_total_samples;
static FlacSeekPoint flac_seek_points[FLAC_SEEK_POINTS_MAX];
static uint32_t flac_seek_count;
static M4aReaderState m4a_state;
static ApeReaderState ape_state;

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

static uint64_t read_be64(const uint8_t *p)
{
    return ((uint64_t)read_be32(p) << 32) | (uint64_t)read_be32(p + 4U);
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

static FRESULT ape_strip_trailing_tags(uint32_t file_size, uint32_t min_offset, uint32_t *out_end);

static uint32_t strip_trailing_tags_in_buf(const uint8_t *buf, uint32_t len)
{
    uint32_t end = len;
    unsigned int pass;

    for (pass = 0U; pass < 4U; ++pass) {
        uint32_t prev = end;
        if (end >= 128U && memcmp(buf + end - 128U, "TAG", 3) == 0) {
            end -= 128U;
            if (end >= 227U && memcmp(buf + end - 227U, "TAG+", 4) == 0) {
                end -= 227U;
            }
        }
        if (end >= 32U && memcmp(buf + end - 32U, "APETAGEX", 8) == 0) {
            uint32_t ver = read_le32(buf + end - 24U);
            uint32_t tag_size = read_le32(buf + end - 20U);
            uint32_t flags = read_le32(buf + end - 12U);
            if ((ver == 1000U || ver == 2000U) && tag_size >= 32U && tag_size <= end) {
                uint32_t total = tag_size;
                if ((flags & (1UL << 31)) != 0U && total <= end - 32U) {
                    total += 32U;
                }
                end -= total;
            }
        }
        if (end == prev) {
            break;
        }
    }
    return end;
}

static void reset_stream_state(void)
{
    is_wav = false;
    track_file_size = 0;
    audio_offset = 0;
    audio_bytes = 0;
    mp3_audio_end = 0;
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
    flac_first_frame_offset = 0;
    flac_total_samples = 0;
    flac_seek_count = 0;
    memset(&m4a_state, 0, sizeof m4a_state);
    memset(&ape_state, 0, sizeof ape_state);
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
    mp3_audio_end = 0;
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
                if (hdr_bytes >= frame_size && hdr_bytes <= audio_bytes - pos) {
                    xing_bytes = hdr_bytes;
                    audio_bytes = hdr_bytes;
                    mp3_audio_end = audio_offset + pos + hdr_bytes;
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
                if (mp3_audio_end == 0U && track_file_size > audio_offset) {
                    uint32_t raw_bytes = track_file_size - audio_offset;
                    if (raw_bytes <= probe_used) {
                        uint32_t trimmed = strip_trailing_tags_in_buf(probe_buf, raw_bytes);
                        audio_bytes = trimmed;
                        if (xing_bytes > trimmed) {
                            xing_bytes = trimmed;
                        }
                        mp3_audio_end = audio_offset + trimmed;
                    } else {
                        cbr_needs_tag_check = true;
                    }
                }
                return;
            }
            has_toc = false;
        } else if (vbri_off + 18U <= probe_used &&
                   memcmp(probe_buf + vbri_off, "VBRI", 4) == 0) {
            uint32_t vbri_bytes = read_be32(probe_buf + vbri_off + 10U);
            uint32_t total_frames = read_be32(probe_buf + vbri_off + 14U);

            if (vbri_bytes >= frame_size && vbri_bytes <= audio_bytes - pos) {
                audio_bytes = vbri_bytes;
                mp3_audio_end = audio_offset + pos + vbri_bytes;
            } else if (track_file_size > audio_offset) {
                uint32_t raw_bytes = track_file_size - audio_offset;
                if (raw_bytes <= probe_used) {
                    uint32_t trimmed = strip_trailing_tags_in_buf(probe_buf, raw_bytes);
                    audio_bytes = trimmed;
                    mp3_audio_end = audio_offset + trimmed;
                } else {
                    cbr_needs_tag_check = true;
                }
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
        if (track_file_size > audio_offset) {
            uint32_t raw_bytes = track_file_size - audio_offset;
            if (raw_bytes <= probe_used) {
                uint32_t trimmed = strip_trailing_tags_in_buf(probe_buf, raw_bytes);
                audio_bytes = trimmed;
                mp3_audio_end = audio_offset + trimmed;
            } else if (raw_bytes >= 32U) {
                cbr_needs_tag_check = true;
            } else {
                mp3_audio_end = track_file_size;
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
        uint32_t end = track_file_size;
        result = ape_strip_trailing_tags(track_file_size, audio_offset, &end);
        if (result != FR_OK) {
            (void)f_lseek(&file, saved);
            return result;
        }
        mp3_audio_end = end;
        audio_bytes = end > audio_offset ? (end - audio_offset) : 0U;
        if (cbr_bitrate_bps != 0U) {
            finalize_cbr_duration();
        } else {
            if (xing_bytes > audio_bytes) {
                xing_bytes = audio_bytes;
            }
            if (stream_info.duration_ms > 0U && audio_bytes > 0U) {
                stream_info.bitrate_bps = (uint32_t)(
                    ((uint64_t)audio_bytes * 8000ULL) / stream_info.duration_ms);
            }
            stream_info.seekable =
                (stream_info.duration_ms > 0U && audio_bytes > 0U);
        }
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
                bool is_last = (meta[0] & 0x80U) != 0U;
                uint32_t cursor = 42U;
                bool meta_valid = true;

                flac_first_frame_offset = 0U;
                flac_total_samples = total_samples;
                flac_seek_count = 0U;

                while (!is_last) {
                    uint8_t bh[4];
                    uint8_t btype;
                    uint32_t blen;
                    if (cursor > file_size || file_size - cursor < 4U) {
                        meta_valid = false;
                        break;
                    }
                    result = read_exact_at(cursor, bh, sizeof bh);
                    if (result != FR_OK) {
                        return record_error(result);
                    }
                    is_last = (bh[0] & 0x80U) != 0U;
                    btype = (uint8_t)(bh[0] & 0x7FU);
                    blen = ((uint32_t)bh[1] << 16) | ((uint32_t)bh[2] << 8) | (uint32_t)bh[3];
                    cursor += 4U;
                    if (btype == 127U || blen > file_size - cursor) {
                        meta_valid = false;
                        break;
                    }
                    if (btype == 3U && blen >= 18U && (blen % 18U) == 0U && flac_seek_count == 0U) {
                        uint32_t total_pts = blen / 18U;
                        uint32_t stride = (total_pts + FLAC_SEEK_POINTS_MAX - 1U) / FLAC_SEEK_POINTS_MAX;
                        uint32_t idx;
                        if (stride == 0U) {
                            stride = 1U;
                        }
                        for (idx = 0U; idx < total_pts && flac_seek_count < FLAC_SEEK_POINTS_MAX; idx += stride) {
                            uint8_t sp[18];
                            uint64_t sp_sample;
                            uint64_t sp_off;
                            uint16_t sp_n;
                            result = read_exact_at(cursor + idx * 18U, sp, sizeof sp);
                            if (result != FR_OK) {
                                return record_error(result);
                            }
                            sp_sample = read_be64(sp);
                            sp_off = read_be64(sp + 8U);
                            sp_n = read_be16(sp + 16U);
                            if (sp_sample == UINT64_MAX || sp_n == 0U || sp_off > (uint64_t)file_size) {
                                continue;
                            }
                            if (flac_seek_count > 0U &&
                                (sp_sample <= flac_seek_points[flac_seek_count - 1U].sample ||
                                 (uint32_t)sp_off < flac_seek_points[flac_seek_count - 1U].offset)) {
                                continue;
                            }
                            flac_seek_points[flac_seek_count].sample = sp_sample;
                            flac_seek_points[flac_seek_count].offset = (uint32_t)sp_off;
                            flac_seek_count++;
                        }
                    }
                    cursor += blen;
                }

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
                stream_info.max_block_size = max_block;
                stream_info.total_samples = total_samples;
                stream_info.duration_ms = total_samples > 0U ?
                    (uint32_t)((total_samples * 1000ULL) / (uint64_t)rate) : 0U;
                stream_info.bitrate_bps = stream_info.duration_ms > 0U ?
                    (uint32_t)(((uint64_t)file_size * 8000ULL) / (uint64_t)stream_info.duration_ms) :
                    (rate * (uint32_t)channels * (uint32_t)bits);
                if (meta_valid && is_last && cursor < file_size &&
                    total_samples > 0ULL && stream_info.duration_ms > 0U) {
                    flac_first_frame_offset = cursor;
                    stream_info.seekable = true;
                } else {
                    flac_first_frame_offset = 0U;
                    flac_seek_count = 0U;
                    stream_info.seekable = false;
                }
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

static const uint32_t m4a_aac_rates[13] = {
    96000U, 88200U, 64000U, 48000U, 44100U, 32000U,
    24000U, 22050U, 16000U, 12000U, 11025U, 8000U, 7350U
};

static void write_be32_buf(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static FRESULT mp4_read_box(uint32_t cursor, uint32_t end,
                            uint8_t type[4], uint32_t *payload_pos,
                            uint32_t *payload_len, uint32_t *next_pos,
                            bool *valid)
{
    uint8_t hdr[8];
    uint32_t size32;
    FRESULT res;

    *valid = false;
    if (cursor > end || end - cursor < 8U) {
        return FR_OK;
    }
    res = read_exact_at(cursor, hdr, sizeof hdr);
    if (res != FR_OK) {
        return res;
    }
    size32 = read_be32(hdr);
    memcpy(type, hdr + 4U, 4U);
    if (size32 == 0U) {
        *payload_pos = cursor + 8U;
        *payload_len = end - *payload_pos;
        *next_pos = end;
        *valid = true;
        return FR_OK;
    }
    if (size32 == 1U) {
        uint8_t ext[8];
        uint64_t size64;
        if (end - cursor < 16U) {
            return FR_OK;
        }
        res = read_exact_at(cursor + 8U, ext, sizeof ext);
        if (res != FR_OK) {
            return res;
        }
        size64 = read_be64(ext);
        if (size64 < 16ULL || size64 > (uint64_t)(end - cursor)) {
            return FR_OK;
        }
        *payload_pos = cursor + 16U;
        *payload_len = (uint32_t)(size64 - 16ULL);
        *next_pos = cursor + (uint32_t)size64;
        *valid = true;
        return FR_OK;
    }
    if (size32 < 8U || size32 > end - cursor) {
        return FR_OK;
    }
    *payload_pos = cursor + 8U;
    *payload_len = size32 - 8U;
    *next_pos = cursor + size32;
    *valid = true;
    return FR_OK;
}

static bool mp4_read_descr_len(const uint8_t *buf, uint32_t len,
                               uint32_t *pos, uint32_t *out_len)
{
    uint32_t val = 0U;
    uint32_t count = 0U;
    while (*pos < len && count < 4U) {
        uint8_t b = buf[(*pos)++];
        val = (val << 7) | (uint32_t)(b & 0x7FU);
        count++;
        if ((b & 0x80U) == 0U) {
            *out_len = val;
            return true;
        }
    }
    return false;
}

static bool mp4_parse_esds(const uint8_t *buf, uint32_t len,
                           uint32_t *out_rate, uint8_t *out_chans,
                           uint32_t *out_bitrate)
{
    uint32_t pos = 4U; /* skip FullBox version + flags */
    if (len < 12U) {
        return false;
    }
    while (pos < len) {
        uint8_t tag = buf[pos++];
        uint32_t dlen = 0U;
        if (!mp4_read_descr_len(buf, len, &pos, &dlen) || dlen > len - pos) {
            return false;
        }
        if (tag == 0x03U) {
            /* ES_DescrTag */
            uint32_t es_end = pos + dlen;
            uint8_t flags;
            if (dlen < 3U) {
                return false;
            }
            pos += 2U; /* ES_ID */
            flags = buf[pos++];
            if ((flags & 0x80U) != 0U) {
                if (es_end - pos < 2U) {
                    return false;
                }
                pos += 2U;
            }
            if ((flags & 0x40U) != 0U) {
                uint8_t ulen;
                if (es_end - pos < 1U) {
                    return false;
                }
                ulen = buf[pos++];
                if (es_end - pos < (uint32_t)ulen) {
                    return false;
                }
                pos += ulen;
            }
            if ((flags & 0x20U) != 0U) {
                if (es_end - pos < 2U) {
                    return false;
                }
                pos += 2U;
            }
            len = es_end;
        } else if (tag == 0x04U) {
            /* DecoderConfigDescrTag */
            uint32_t dc_end = pos + dlen;
            uint8_t oti;
            uint32_t max_br;
            uint32_t avg_br;
            if (dlen < 13U) {
                return false;
            }
            oti = buf[pos];
            if (oti != 0x40U && oti != 0x67U) {
                return false;
            }
            max_br = read_be32(buf + pos + 5U);
            avg_br = read_be32(buf + pos + 9U);
            *out_bitrate = avg_br != 0U ? avg_br : max_br;
            pos += 13U;
            len = dc_end;
        } else if (tag == 0x05U) {
            /* DecSpecificInfoTag: AudioSpecificConfig */
            uint8_t aot;
            uint8_t sr_idx;
            uint32_t rate;
            uint8_t chan_cfg;
            uint8_t frame_len_flag;
            if (dlen < 2U) {
                return false;
            }
            aot = (uint8_t)((buf[pos] >> 3) & 0x1FU);
            if (aot != 2U) {
                return false;
            }
            sr_idx = (uint8_t)(((buf[pos] & 0x07U) << 1) | (buf[pos + 1U] >> 7));
            if (sr_idx == 15U) {
                if (dlen < 5U) {
                    return false;
                }
                rate = (((uint32_t)(buf[pos + 1U] & 0x7FU)) << 17) |
                       ((uint32_t)buf[pos + 2U] << 9) |
                       ((uint32_t)buf[pos + 3U] << 1) |
                       ((uint32_t)buf[pos + 4U] >> 7);
                chan_cfg = (uint8_t)((buf[pos + 4U] >> 3) & 0x0FU);
                frame_len_flag = (uint8_t)((buf[pos + 4U] >> 2) & 0x01U);
            } else if (sr_idx < 13U) {
                rate = m4a_aac_rates[sr_idx];
                chan_cfg = (uint8_t)((buf[pos + 1U] >> 3) & 0x0FU);
                frame_len_flag = (uint8_t)((buf[pos + 1U] >> 2) & 0x01U);
            } else {
                return false;
            }
            if ((chan_cfg != 1U && chan_cfg != 2U) || frame_len_flag != 0U) {
                return false;
            }
            if (rate != 16000U && rate != 22050U && rate != 24000U &&
                rate != 32000U && rate != 44100U && rate != 48000U) {
                return false;
            }
            *out_rate = rate;
            *out_chans = chan_cfg;
            return true;
        } else {
            pos += dlen;
        }
    }
    return false;
}

static FRESULT m4a_read_sample_size(uint32_t sample_idx, uint32_t *out_size)
{
    uint32_t batch;
    uint8_t raw[M4A_STSZ_CACHE_SIZE * 4U];
    uint32_t i;
    FRESULT res;

    if (m4a_state.stsz_fixed_size != 0U) {
        *out_size = m4a_state.stsz_fixed_size;
        return FR_OK;
    }
    if (sample_idx >= m4a_state.stsz_cache_base &&
        sample_idx < m4a_state.stsz_cache_base + m4a_state.stsz_cache_count) {
        *out_size = m4a_state.stsz_cache[sample_idx - m4a_state.stsz_cache_base];
        return FR_OK;
    }
    batch = m4a_state.sample_count - sample_idx;
    if (batch > M4A_STSZ_CACHE_SIZE) {
        batch = M4A_STSZ_CACHE_SIZE;
    }
    res = read_exact_at(m4a_state.stsz_off + sample_idx * 4U, raw, batch * 4U);
    if (res != FR_OK) {
        return res;
    }
    m4a_state.stsz_cache_base = sample_idx;
    m4a_state.stsz_cache_count = batch;
    for (i = 0U; i < batch; ++i) {
        m4a_state.stsz_cache[i] = read_be32(raw + i * 4U);
    }
    *out_size = m4a_state.stsz_cache[0];
    return FR_OK;
}

static FRESULT m4a_read_chunk_offset(uint32_t chunk_1based, uint32_t *out_off, bool *valid)
{
    FRESULT res;
    *valid = false;
    if (chunk_1based == 0U || chunk_1based > m4a_state.stco_count) {
        return FR_OK;
    }
    if (!m4a_state.stco_is_64) {
        uint8_t raw[4];
        uint32_t off;
        res = read_exact_at(m4a_state.stco_off + (chunk_1based - 1U) * 4U, raw, 4U);
        if (res != FR_OK) {
            return res;
        }
        off = read_be32(raw);
        if (off > track_file_size) {
            return FR_OK;
        }
        *out_off = off;
        *valid = true;
        return FR_OK;
    } else {
        uint8_t raw[8];
        uint64_t off64;
        res = read_exact_at(m4a_state.stco_off + (chunk_1based - 1U) * 8U, raw, 8U);
        if (res != FR_OK) {
            return res;
        }
        off64 = read_be64(raw);
        if (off64 > (uint64_t)track_file_size) {
            return FR_OK;
        }
        *out_off = (uint32_t)off64;
        *valid = true;
        return FR_OK;
    }
}

static FRESULT m4a_load_stsc_entry(uint32_t idx, uint32_t *first_chunk,
                                   uint32_t *spc, uint32_t *next_chunk)
{
    uint8_t raw[12];
    FRESULT res;

    res = read_exact_at(m4a_state.stsc_off + idx * 12U, raw, 12U);
    if (res != FR_OK) {
        return res;
    }
    *first_chunk = read_be32(raw);
    *spc = read_be32(raw + 4U);
    if (idx + 1U < m4a_state.stsc_count) {
        uint8_t next_raw[4];
        res = read_exact_at(m4a_state.stsc_off + (idx + 1U) * 12U, next_raw, 4U);
        if (res != FR_OK) {
            return res;
        }
        *next_chunk = read_be32(next_raw);
    } else {
        *next_chunk = UINT32_MAX;
    }
    return FR_OK;
}

static FRESULT m4a_position_to_sample(uint32_t target_sample, bool *valid)
{
    uint64_t rem = target_sample;
    uint32_t idx;
    FRESULT res;

    *valid = false;
    m4a_state.pkt_hdr_pos = 0U;
    m4a_state.pkt_remaining = 0U;
    m4a_state.stsz_cache_count = 0U;

    if (target_sample >= m4a_state.sample_count) {
        m4a_state.cur_sample = m4a_state.sample_count;
        m4a_state.emit_config = false;
        m4a_state.config_pos = M4A_CONFIG_PKT_SIZE;
        *valid = true;
        return FR_OK;
    }

    for (idx = 0U; idx < m4a_state.stsc_count; ++idx) {
        uint32_t first_chunk = 0U;
        uint32_t spc = 0U;
        uint32_t next_chunk = UINT32_MAX;
        uint32_t chunks_in_run;
        uint64_t samples_in_run;

        res = m4a_load_stsc_entry(idx, &first_chunk, &spc, &next_chunk);
        if (res != FR_OK) {
            return res;
        }
        if (first_chunk == 0U || spc == 0U) {
            return FR_OK;
        }
        if (idx + 1U < m4a_state.stsc_count) {
            if (next_chunk < first_chunk) {
                return FR_OK;
            }
            chunks_in_run = next_chunk - first_chunk;
        } else {
            if (first_chunk > m4a_state.stco_count) {
                return FR_OK;
            }
            chunks_in_run = m4a_state.stco_count - first_chunk + 1U;
        }
        samples_in_run = (uint64_t)chunks_in_run * (uint64_t)spc;
        if (rem < samples_in_run) {
            uint32_t chunk = first_chunk + (uint32_t)(rem / (uint64_t)spc);
            uint32_t in_chunk = (uint32_t)(rem % (uint64_t)spc);
            uint32_t file_pos = 0U;
            bool chunk_ok = false;
            uint32_t k;

            res = m4a_read_chunk_offset(chunk, &file_pos, &chunk_ok);
            if (res != FR_OK) {
                return res;
            }
            if (!chunk_ok) {
                return FR_OK;
            }
            for (k = 0U; k < in_chunk; ++k) {
                uint32_t sz = 0U;
                res = m4a_read_sample_size(target_sample - in_chunk + k, &sz);
                if (res != FR_OK) {
                    return res;
                }
                if (sz > track_file_size - file_pos) {
                    return FR_OK;
                }
                file_pos += sz;
            }

            m4a_state.cur_sample = target_sample;
            m4a_state.cur_chunk = chunk;
            m4a_state.sample_in_chunk = in_chunk;
            m4a_state.stsc_idx = idx;
            m4a_state.stsc_spc = spc;
            m4a_state.stsc_next_chunk = next_chunk;
            m4a_state.cur_file_pos = file_pos;
            m4a_state.emit_config = true;
            m4a_state.config_pos = 0U;
            *valid = true;
            return FR_OK;
        }
        rem -= samples_in_run;
    }
    return FR_OK;
}

static TrackReadResult open_m4a_container(uint32_t file_size)
{
    uint32_t cursor = 0U;
    bool found_track = false;
    FRESULT res;

    is_wav = false;
    stream_probed = true;
    track_file_size = file_size;
    memset(&m4a_state, 0, sizeof m4a_state);

    while (cursor < file_size && !found_track) {
        uint8_t top_type[4];
        uint32_t top_pos = 0U, top_len = 0U, top_next = 0U;
        bool top_ok = false;

        res = mp4_read_box(cursor, file_size, top_type, &top_pos, &top_len, &top_next, &top_ok);
        if (res != FR_OK) {
            return record_error(res);
        }
        if (!top_ok) {
            break;
        }
        if (memcmp(top_type, "moov", 4) == 0) {
            uint32_t moov_cur = top_pos;
            uint32_t moov_end = top_pos + top_len;

            while (moov_cur < moov_end && !found_track) {
                uint8_t mtype[4];
                uint32_t mpos = 0U, mlen = 0U, mnext = 0U;
                bool mok = false;

                res = mp4_read_box(moov_cur, moov_end, mtype, &mpos, &mlen, &mnext, &mok);
                if (res != FR_OK) {
                    return record_error(res);
                }
                if (!mok) {
                    break;
                }
                if (memcmp(mtype, "trak", 4) == 0) {
                    uint32_t tcur = mpos;
                    uint32_t tend = mpos + mlen;

                    while (tcur < tend && !found_track) {
                        uint8_t ttype[4];
                        uint32_t tpos = 0U, tlen = 0U, tnext = 0U;
                        bool tok = false;

                        res = mp4_read_box(tcur, tend, ttype, &tpos, &tlen, &tnext, &tok);
                        if (res != FR_OK) {
                            return record_error(res);
                        }
                        if (!tok) {
                            break;
                        }
                        if (memcmp(ttype, "mdia", 4) == 0) {
                            uint32_t mdcur = tpos;
                            uint32_t mdend = tpos + tlen;
                            bool is_sound = false;
                            uint32_t timescale = 0U;
                            uint64_t mdhd_duration = 0ULL;
                            uint32_t stbl_pos = 0U;
                            uint32_t stbl_len = 0U;

                            while (mdcur < mdend) {
                                uint8_t mdtype[4];
                                uint32_t mdpos = 0U, mdlen = 0U, mdnext = 0U;
                                bool mdok = false;

                                res = mp4_read_box(mdcur, mdend, mdtype, &mdpos, &mdlen, &mdnext, &mdok);
                                if (res != FR_OK) {
                                    return record_error(res);
                                }
                                if (!mdok) {
                                    break;
                                }
                                if (memcmp(mdtype, "hdlr", 4) == 0 && mdlen >= 12U) {
                                    uint8_t hbuf[12];
                                    res = read_exact_at(mdpos, hbuf, sizeof hbuf);
                                    if (res != FR_OK) {
                                        return record_error(res);
                                    }
                                    if (memcmp(hbuf + 8U, "soun", 4) == 0) {
                                        is_sound = true;
                                    }
                                } else if (memcmp(mdtype, "mdhd", 4) == 0 && mdlen >= 20U) {
                                    uint8_t mbuf[32];
                                    uint32_t rlen = mdlen < sizeof mbuf ? mdlen : (uint32_t)sizeof mbuf;
                                    res = read_exact_at(mdpos, mbuf, rlen);
                                    if (res != FR_OK) {
                                        return record_error(res);
                                    }
                                    if (mbuf[0] == 0U && rlen >= 20U) {
                                        timescale = read_be32(mbuf + 12U);
                                        mdhd_duration = (uint64_t)read_be32(mbuf + 16U);
                                    } else if (mbuf[0] == 1U && rlen >= 32U) {
                                        timescale = read_be32(mbuf + 20U);
                                        mdhd_duration = read_be64(mbuf + 24U);
                                    }
                                } else if (memcmp(mdtype, "minf", 4) == 0) {
                                    uint32_t icur = mdpos;
                                    uint32_t iend = mdpos + mdlen;
                                    while (icur < iend) {
                                        uint8_t itype[4];
                                        uint32_t ipos = 0U, ilen = 0U, inext = 0U;
                                        bool iok = false;
                                        res = mp4_read_box(icur, iend, itype, &ipos, &ilen, &inext, &iok);
                                        if (res != FR_OK) {
                                            return record_error(res);
                                        }
                                        if (!iok) {
                                            break;
                                        }
                                        if (memcmp(itype, "stbl", 4) == 0) {
                                            stbl_pos = ipos;
                                            stbl_len = ilen;
                                            break;
                                        }
                                        icur = inext;
                                    }
                                }
                                mdcur = mdnext;
                            }

                            if (is_sound && stbl_len > 0U && timescale > 0U) {
                                uint32_t scur = stbl_pos;
                                uint32_t send = stbl_pos + stbl_len;
                                uint8_t m4a_codec = M4A_CODEC_NONE;
                                uint8_t m4a_chans = 0U;
                                uint8_t m4a_bps = 16U;
                                uint32_t m4a_src_rate = 0U;
                                uint32_t m4a_out_rate = 0U;
                                uint32_t m4a_bitrate = 0U;
                                uint8_t m4a_cookie[24];
                                uint8_t m4a_cookie_len = 0U;
                                uint32_t stts_off = 0U, stts_count = 0U;
                                uint32_t stsc_off = 0U, stsc_count = 0U;
                                uint32_t stsz_off = 0U, stsz_fixed = 0U, sample_count = 0U;
                                uint32_t stco_off = 0U, stco_count = 0U;
                                bool stco_is_64 = false;
                                bool tables_ok = true;

                                memset(m4a_cookie, 0, sizeof m4a_cookie);

                                while (scur < send) {
                                    uint8_t stype[4];
                                    uint32_t spos = 0U, slen = 0U, snext = 0U;
                                    bool sok = false;
                                    res = mp4_read_box(scur, send, stype, &spos, &slen, &snext, &sok);
                                    if (res != FR_OK) {
                                        return record_error(res);
                                    }
                                    if (!sok) {
                                        tables_ok = false;
                                        break;
                                    }
                                    if (memcmp(stype, "stsd", 4) == 0 && slen >= 16U) {
                                        uint8_t shdr[8];
                                        uint32_t ecount;
                                        res = read_exact_at(spos, shdr, 8U);
                                        if (res != FR_OK) {
                                            return record_error(res);
                                        }
                                        ecount = read_be32(shdr + 4U);
                                        if (ecount >= 1U) {
                                            uint8_t etype[4];
                                            uint32_t epos = 0U, elen = 0U, enext = 0U;
                                            bool eok = false;
                                            res = mp4_read_box(spos + 8U, spos + slen, etype,
                                                               &epos, &elen, &enext, &eok);
                                            if (res != FR_OK) {
                                                return record_error(res);
                                            }
                                            if (eok && elen >= 28U) {
                                                uint8_t ase[28];
                                                uint16_t ase_ver;
                                                uint32_t child_cur;
                                                uint32_t child_end = epos + elen;
                                                res = read_exact_at(epos, ase, sizeof ase);
                                                if (res != FR_OK) {
                                                    return record_error(res);
                                                }
                                                ase_ver = read_be16(ase + 8U);
                                                child_cur = epos + 28U;
                                                if (ase_ver == 1U && elen >= 44U) {
                                                    child_cur = epos + 44U;
                                                } else if (ase_ver == 2U && elen >= 64U) {
                                                    child_cur = epos + 64U;
                                                }
                                                if (memcmp(etype, "alac", 4) == 0) {
                                                    while (child_cur < child_end) {
                                                        uint8_t ctype[4];
                                                        uint32_t cpos = 0U, clen = 0U, cnext = 0U;
                                                        bool cok = false;
                                                        res = mp4_read_box(child_cur, child_end, ctype,
                                                                           &cpos, &clen, &cnext, &cok);
                                                        if (res != FR_OK) {
                                                            return record_error(res);
                                                        }
                                                        if (!cok) {
                                                            break;
                                                        }
                                                        if (memcmp(ctype, "alac", 4) == 0 && clen >= 24U) {
                                                            uint8_t cbuf[28];
                                                            uint32_t rlen = clen >= 28U ? 28U : 24U;
                                                            const uint8_t *cfg;
                                                            uint32_t frame_len;
                                                            uint8_t compat_ver;
                                                            uint8_t bps;
                                                            uint8_t chans;
                                                            uint32_t rate;
                                                            res = read_exact_at(cpos, cbuf, rlen);
                                                            if (res != FR_OK) {
                                                                return record_error(res);
                                                            }
                                                            cfg = (rlen >= 28U && read_be32(cbuf) == 0U)
                                                                  ? (cbuf + 4U) : cbuf;
                                                            frame_len = read_be32(cfg);
                                                            compat_ver = cfg[4];
                                                            bps = cfg[5];
                                                            chans = cfg[9];
                                                            rate = read_be32(cfg + 20U);
                                                            if (compat_ver == 0U &&
                                                                frame_len >= 1U && frame_len <= 4096U &&
                                                                (bps == 8U || bps == 16U || bps == 20U ||
                                                                 bps == 24U || bps == 32U) &&
                                                                (chans == 1U || chans == 2U) &&
                                                                (rate == 32000U || rate == 44100U || rate == 48000U)) {
                                                                m4a_codec = M4A_CODEC_ALAC;
                                                                m4a_chans = chans;
                                                                m4a_bps = bps;
                                                                m4a_src_rate = rate;
                                                                m4a_out_rate = rate;
                                                                m4a_bitrate = read_be32(cfg + 16U);
                                                                memcpy(m4a_cookie, cfg, 24U);
                                                                m4a_cookie_len = 24U;
                                                            }
                                                            break;
                                                        }
                                                        child_cur = cnext;
                                                    }
                                                } else if (memcmp(etype, "mp4a", 4) == 0) {
                                                    while (child_cur < child_end) {
                                                        uint8_t ctype[4];
                                                        uint32_t cpos = 0U, clen = 0U, cnext = 0U;
                                                        bool cok = false;
                                                        res = mp4_read_box(child_cur, child_end, ctype,
                                                                           &cpos, &clen, &cnext, &cok);
                                                        if (res != FR_OK) {
                                                            return record_error(res);
                                                        }
                                                        if (!cok) {
                                                            break;
                                                        }
                                                        if (memcmp(ctype, "esds", 4) == 0 && clen >= 12U) {
                                                            uint8_t esds_buf[128];
                                                            uint32_t rlen = clen < sizeof esds_buf ? clen : (uint32_t)sizeof esds_buf;
                                                            uint32_t aac_rate = 0U;
                                                            uint8_t aac_chans = 0U;
                                                            uint32_t aac_br = 0U;
                                                            res = read_exact_at(cpos, esds_buf, rlen);
                                                            if (res != FR_OK) {
                                                                return record_error(res);
                                                            }
                                                            if (mp4_parse_esds(esds_buf, rlen,
                                                                               &aac_rate, &aac_chans, &aac_br)) {
                                                                uint32_t out_r = map_output_rate(aac_rate);
                                                                if (out_r != 0U) {
                                                                    m4a_codec = M4A_CODEC_AAC_LC;
                                                                    m4a_chans = aac_chans;
                                                                    m4a_bps = 16U;
                                                                    m4a_src_rate = aac_rate;
                                                                    m4a_out_rate = out_r;
                                                                    m4a_bitrate = aac_br;
                                                                    m4a_cookie_len = 0U;
                                                                }
                                                            }
                                                            break;
                                                        }
                                                        child_cur = cnext;
                                                    }
                                                }
                                            }
                                        }
                                    } else if (memcmp(stype, "stts", 4) == 0 && slen >= 8U) {
                                        uint8_t hdr[8];
                                        res = read_exact_at(spos, hdr, 8U);
                                        if (res != FR_OK) {
                                            return record_error(res);
                                        }
                                        stts_count = read_be32(hdr + 4U);
                                        if ((uint64_t)stts_count * 8ULL > (uint64_t)(slen - 8U)) {
                                            tables_ok = false;
                                        } else {
                                            stts_off = spos + 8U;
                                        }
                                    } else if (memcmp(stype, "stsc", 4) == 0 && slen >= 8U) {
                                        uint8_t hdr[8];
                                        res = read_exact_at(spos, hdr, 8U);
                                        if (res != FR_OK) {
                                            return record_error(res);
                                        }
                                        stsc_count = read_be32(hdr + 4U);
                                        if ((uint64_t)stsc_count * 12ULL > (uint64_t)(slen - 8U)) {
                                            tables_ok = false;
                                        } else {
                                            stsc_off = spos + 8U;
                                        }
                                    } else if (memcmp(stype, "stsz", 4) == 0 && slen >= 12U) {
                                        uint8_t hdr[12];
                                        res = read_exact_at(spos, hdr, 12U);
                                        if (res != FR_OK) {
                                            return record_error(res);
                                        }
                                        stsz_fixed = read_be32(hdr + 4U);
                                        sample_count = read_be32(hdr + 8U);
                                        if (stsz_fixed == 0U) {
                                            if ((uint64_t)sample_count * 4ULL > (uint64_t)(slen - 12U)) {
                                                tables_ok = false;
                                            } else {
                                                stsz_off = spos + 12U;
                                            }
                                        }
                                    } else if (memcmp(stype, "stco", 4) == 0 && slen >= 8U) {
                                        uint8_t hdr[8];
                                        res = read_exact_at(spos, hdr, 8U);
                                        if (res != FR_OK) {
                                            return record_error(res);
                                        }
                                        stco_count = read_be32(hdr + 4U);
                                        if ((uint64_t)stco_count * 4ULL > (uint64_t)(slen - 8U)) {
                                            tables_ok = false;
                                        } else {
                                            stco_off = spos + 8U;
                                            stco_is_64 = false;
                                        }
                                    } else if (memcmp(stype, "co64", 4) == 0 && slen >= 8U) {
                                        uint8_t hdr[8];
                                        res = read_exact_at(spos, hdr, 8U);
                                        if (res != FR_OK) {
                                            return record_error(res);
                                        }
                                        stco_count = read_be32(hdr + 4U);
                                        if ((uint64_t)stco_count * 8ULL > (uint64_t)(slen - 8U)) {
                                            tables_ok = false;
                                        } else {
                                            stco_off = spos + 8U;
                                            stco_is_64 = true;
                                        }
                                    }
                                    scur = snext;
                                }

                                if (tables_ok &&
                                    m4a_codec != M4A_CODEC_NONE &&
                                    sample_count > 0U &&
                                    stts_count > 0U &&
                                    stsc_count > 0U &&
                                    stco_count > 0U) {
                                    uint64_t duration_ticks = mdhd_duration;
                                    bool pos_ok = false;

                                    if (duration_ticks == 0ULL) {
                                        uint32_t ti = 0U;
                                        while (ti < stts_count) {
                                            uint8_t tbuf[128];
                                            uint32_t batch = stts_count - ti;
                                            uint32_t k;
                                            if (batch > 16U) {
                                                batch = 16U;
                                            }
                                            res = read_exact_at(stts_off + ti * 8U, tbuf, batch * 8U);
                                            if (res != FR_OK) {
                                                return record_error(res);
                                            }
                                            for (k = 0U; k < batch; ++k) {
                                                uint32_t cnt = read_be32(tbuf + k * 8U);
                                                uint32_t delta = read_be32(tbuf + k * 8U + 4U);
                                                duration_ticks += (uint64_t)cnt * (uint64_t)delta;
                                            }
                                            ti += batch;
                                        }
                                    }

                                    m4a_state.timescale = timescale;
                                    m4a_state.duration_ticks = duration_ticks;
                                    m4a_state.stts_off = stts_off;
                                    m4a_state.stts_count = stts_count;
                                    m4a_state.stsc_off = stsc_off;
                                    m4a_state.stsc_count = stsc_count;
                                    m4a_state.stsz_off = stsz_off;
                                    m4a_state.stsz_fixed_size = stsz_fixed;
                                    m4a_state.sample_count = sample_count;
                                    m4a_state.stco_off = stco_off;
                                    m4a_state.stco_count = stco_count;
                                    m4a_state.stco_is_64 = stco_is_64;

                                    res = m4a_position_to_sample(0U, &pos_ok);
                                    if (res != FR_OK) {
                                        return record_error(res);
                                    }
                                    if (pos_ok) {
                                        uint32_t duration_ms = duration_ticks > 0ULL ?
                                            (uint32_t)((duration_ticks * 1000ULL) / (uint64_t)timescale) : 0U;
                                        if (m4a_bitrate == 0U && duration_ms > 0U) {
                                            m4a_bitrate = (uint32_t)(((uint64_t)file_size * 8000ULL) / (uint64_t)duration_ms);
                                        }

                                        memcpy(m4a_state.config_pkt, M4A_CONFIG_MAGIC, 4U);
                                        m4a_state.config_pkt[4] = m4a_codec;
                                        m4a_state.config_pkt[5] = m4a_chans;
                                        m4a_state.config_pkt[6] = m4a_bps;
                                        m4a_state.config_pkt[7] = m4a_cookie_len;
                                        write_be32_buf(m4a_state.config_pkt + 8U, m4a_src_rate);
                                        write_be32_buf(m4a_state.config_pkt + 12U, m4a_bitrate);
                                        memcpy(m4a_state.config_pkt + 16U, m4a_cookie, 24U);
                                        m4a_state.active = true;

                                        audio_offset = 0U;
                                        audio_bytes = file_size;
                                        stream_info.codec = TRACK_CODEC_M4A;
                                        stream_info.sample_rate = m4a_out_rate;
                                        stream_info.source_sample_rate = m4a_src_rate;
                                        stream_info.channels = m4a_chans;
                                        stream_info.bits_per_sample = m4a_bps;
                                        stream_info.duration_ms = duration_ms;
                                        stream_info.bitrate_bps = m4a_bitrate;
                                        stream_info.seekable = duration_ms > 0U;
                                        found_track = true;
                                        return TRACK_OK;
                                    }
                                }
                            }
                        }
                        tcur = tnext;
                    }
                }
                moov_cur = mnext;
            }
        }
        cursor = top_next;
    }

    res = f_lseek(&file, (FSIZE_t)file_size);
    if (res != FR_OK) {
        return record_error(res);
    }
    audio_offset = file_size;
    audio_bytes = 0U;
    memset(&stream_info, 0, sizeof stream_info);
    memset(&m4a_state, 0, sizeof m4a_state);
    stream_info.codec = TRACK_CODEC_UNSUPPORTED;
    return TRACK_OK;
}

static TrackReadResult m4a_read_stream(uint8_t *dst, size_t capacity, size_t *count)
{
    size_t written = 0U;
    FRESULT res;

    while (written < capacity) {
        if (m4a_state.emit_config) {
            size_t avail = M4A_CONFIG_PKT_SIZE - m4a_state.config_pos;
            size_t take = capacity - written;
            if (take > avail) {
                take = avail;
            }
            memcpy(dst + written, m4a_state.config_pkt + m4a_state.config_pos, take);
            m4a_state.config_pos = (uint8_t)(m4a_state.config_pos + take);
            written += take;
            if (m4a_state.config_pos >= M4A_CONFIG_PKT_SIZE) {
                m4a_state.emit_config = false;
            }
            continue;
        }
        if (m4a_state.pkt_remaining > 0U) {
            if (m4a_state.pkt_hdr_pos < M4A_PACKET_HDR_SIZE) {
                size_t avail = M4A_PACKET_HDR_SIZE - m4a_state.pkt_hdr_pos;
                size_t take = capacity - written;
                if (take > avail) {
                    take = avail;
                }
                memcpy(dst + written, m4a_state.pkt_hdr + m4a_state.pkt_hdr_pos, take);
                m4a_state.pkt_hdr_pos = (uint8_t)(m4a_state.pkt_hdr_pos + take);
                written += take;
                continue;
            }
            {
                size_t take = capacity - written;
                if (take > (size_t)m4a_state.pkt_remaining) {
                    take = (size_t)m4a_state.pkt_remaining;
                }
                res = read_exact_at(m4a_state.cur_file_pos, dst + written, (uint32_t)take);
                if (res != FR_OK) {
                    return record_error(res);
                }
                m4a_state.cur_file_pos += (uint32_t)take;
                m4a_state.pkt_remaining -= (uint32_t)take;
                written += take;
                continue;
            }
        }

        /* Start the next sample packet */
        while (m4a_state.cur_sample < m4a_state.sample_count) {
            uint32_t sample_size = 0U;

            if (m4a_state.sample_in_chunk == 0U) {
                bool chunk_ok = false;
                res = m4a_read_chunk_offset(m4a_state.cur_chunk, &m4a_state.cur_file_pos, &chunk_ok);
                if (res != FR_OK) {
                    return record_error(res);
                }
                if (!chunk_ok) {
                    m4a_state.cur_sample = m4a_state.sample_count;
                    break;
                }
            }

            res = m4a_read_sample_size(m4a_state.cur_sample, &sample_size);
            if (res != FR_OK) {
                return record_error(res);
            }

            m4a_state.cur_sample++;
            m4a_state.sample_in_chunk++;
            if (m4a_state.sample_in_chunk >= m4a_state.stsc_spc) {
                m4a_state.sample_in_chunk = 0U;
                m4a_state.cur_chunk++;
                while (m4a_state.stsc_idx + 1U < m4a_state.stsc_count &&
                       m4a_state.cur_chunk >= m4a_state.stsc_next_chunk) {
                    uint32_t first_chunk = 0U;
                    m4a_state.stsc_idx++;
                    res = m4a_load_stsc_entry(m4a_state.stsc_idx, &first_chunk,
                                              &m4a_state.stsc_spc, &m4a_state.stsc_next_chunk);
                    if (res != FR_OK) {
                        return record_error(res);
                    }
                    if (m4a_state.stsc_spc == 0U) {
                        m4a_state.cur_sample = m4a_state.sample_count;
                        break;
                    }
                }
            }

            if (sample_size == 0U) {
                continue;
            }
            if (sample_size > track_file_size - m4a_state.cur_file_pos) {
                m4a_state.cur_sample = m4a_state.sample_count;
                break;
            }

            memcpy(m4a_state.pkt_hdr, M4A_PACKET_MAGIC, 4U);
            write_be32_buf(m4a_state.pkt_hdr + 4U, sample_size);
            m4a_state.pkt_hdr_pos = 0U;
            m4a_state.pkt_remaining = sample_size;
            break;
        }

        if (m4a_state.pkt_remaining == 0U) {
            break;
        }
    }

    if (written == 0U) {
        return TRACK_EOF;
    }
    *count = written;
    return TRACK_OK;
}

static TrackReadResult m4a_seek_ms(uint32_t target_ms, uint32_t *landed_ms)
{
    uint32_t clamped_ms = target_ms > stream_info.duration_ms ? stream_info.duration_ms : target_ms;
    uint64_t target_tick;
    uint64_t acc_ticks = 0ULL;
    uint64_t acc_samples = 0ULL;
    uint32_t ti = 0U;
    bool pos_ok = false;
    FRESULT res;

    if (!m4a_state.active || m4a_state.timescale == 0U) {
        return record_error(FR_INVALID_PARAMETER);
    }
    if (clamped_ms == 0U) {
        res = m4a_position_to_sample(0U, &pos_ok);
        if (res != FR_OK) {
            return record_error(res);
        }
        if (!pos_ok) {
            return record_error(FR_INT_ERR);
        }
        if (landed_ms != NULL) {
            *landed_ms = 0U;
        }
        return TRACK_OK;
    }
    if (target_ms >= stream_info.duration_ms) {
        res = m4a_position_to_sample(m4a_state.sample_count, &pos_ok);
        if (res != FR_OK) {
            return record_error(res);
        }
        if (landed_ms != NULL) {
            *landed_ms = stream_info.duration_ms;
        }
        return TRACK_OK;
    }

    target_tick = ((uint64_t)clamped_ms * (uint64_t)m4a_state.timescale) / 1000ULL;
    while (ti < m4a_state.stts_count) {
        uint8_t tbuf[128];
        uint32_t batch = m4a_state.stts_count - ti;
        uint32_t k;
        bool found = false;
        if (batch > 16U) {
            batch = 16U;
        }
        res = read_exact_at(m4a_state.stts_off + ti * 8U, tbuf, batch * 8U);
        if (res != FR_OK) {
            return record_error(res);
        }
        for (k = 0U; k < batch; ++k) {
            uint32_t cnt = read_be32(tbuf + k * 8U);
            uint32_t delta = read_be32(tbuf + k * 8U + 4U);
            uint64_t run_ticks = (uint64_t)cnt * (uint64_t)delta;
            if (delta != 0U && target_tick < acc_ticks + run_ticks) {
                uint64_t in_run = (target_tick - acc_ticks) / (uint64_t)delta;
                acc_samples += in_run;
                acc_ticks += in_run * (uint64_t)delta;
                found = true;
                break;
            }
            acc_samples += (uint64_t)cnt;
            acc_ticks += run_ticks;
        }
        if (found) {
            break;
        }
        ti += batch;
    }

    if (acc_samples > (uint64_t)m4a_state.sample_count) {
        acc_samples = (uint64_t)m4a_state.sample_count;
    }
    res = m4a_position_to_sample((uint32_t)acc_samples, &pos_ok);
    if (res != FR_OK) {
        return record_error(res);
    }
    if (!pos_ok) {
        return record_error(FR_INT_ERR);
    }
    if (landed_ms != NULL) {
        *landed_ms = (uint32_t)((acc_ticks * 1000ULL) / (uint64_t)m4a_state.timescale);
    }
    return TRACK_OK;
}

static void write_le16(uint8_t *dst, uint16_t v)
{
    dst[0] = (uint8_t)(v & 0xFFU);
    dst[1] = (uint8_t)((v >> 8) & 0xFFU);
}

static void write_le32(uint8_t *dst, uint32_t v)
{
    dst[0] = (uint8_t)(v & 0xFFU);
    dst[1] = (uint8_t)((v >> 8) & 0xFFU);
    dst[2] = (uint8_t)((v >> 16) & 0xFFU);
    dst[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static FRESULT ape_read_seek_entry(uint32_t frame_idx, uint32_t *out_offset)
{
    uint32_t count;
    uint8_t buf[APE_SEEK_CACHE_SIZE * 4U];
    uint32_t i;
    FRESULT res;

    if (frame_idx >= ape_state.seektable_count) {
        return FR_INVALID_PARAMETER;
    }
    if (frame_idx >= ape_state.seek_cache_base &&
        frame_idx < ape_state.seek_cache_base + ape_state.seek_cache_count) {
        *out_offset = ape_state.seek_cache[frame_idx - ape_state.seek_cache_base];
        return FR_OK;
    }

    count = ape_state.seektable_count - frame_idx;
    if (count > APE_SEEK_CACHE_SIZE) {
        count = APE_SEEK_CACHE_SIZE;
    }
    res = read_exact_at(ape_state.seektable_off + frame_idx * 4U, buf, count * 4U);
    if (res != FR_OK) {
        return res;
    }
    ape_state.seek_cache_base = frame_idx;
    ape_state.seek_cache_count = count;
    for (i = 0U; i < count; ++i) {
        ape_state.seek_cache[i] = read_le32(buf + i * 4U);
    }
    *out_offset = ape_state.seek_cache[0];
    return FR_OK;
}

static FRESULT ape_strip_trailing_tags(uint32_t file_size, uint32_t min_offset, uint32_t *out_end)
{
    uint32_t end = file_size;
    uint8_t buf[32];
    FRESULT res;
    unsigned int pass;

    for (pass = 0U; pass < 4U; ++pass) {
        uint32_t prev = end;
        if (end >= min_offset + 128U) {
            res = read_exact_at(end - 128U, buf, 3U);
            if (res != FR_OK) {
                return res;
            }
            if (memcmp(buf, "TAG", 3) == 0) {
                end -= 128U;
                if (end >= min_offset + 227U) {
                    res = read_exact_at(end - 227U, buf, 4U);
                    if (res != FR_OK) {
                        return res;
                    }
                    if (memcmp(buf, "TAG+", 4) == 0) {
                        end -= 227U;
                    }
                }
            }
        }
        if (end >= min_offset + 32U) {
            res = read_exact_at(end - 32U, buf, 32U);
            if (res != FR_OK) {
                return res;
            }
            if (memcmp(buf, "APETAGEX", 8) == 0) {
                uint32_t ver = read_le32(buf + 8U);
                uint32_t tag_size = read_le32(buf + 12U);
                uint32_t flags = read_le32(buf + 20U);
                if ((ver == 1000U || ver == 2000U) && tag_size >= 32U && tag_size <= end) {
                    uint32_t total = tag_size;
                    if ((flags & (1UL << 31)) != 0U && total <= end - 32U) {
                        total += 32U;
                    }
                    if (end - total >= min_offset) {
                        end -= total;
                    }
                }
            }
        }
        if (end >= min_offset + 15U) {
            res = read_exact_at(end - 15U, buf, 15U);
            if (res != FR_OK) {
                return res;
            }
            if (memcmp(buf + 6U, "LYRICS200", 9) == 0) {
                uint32_t lyr_size = 0U;
                bool valid_digits = true;
                unsigned int d;
                for (d = 0U; d < 6U; ++d) {
                    if (buf[d] < '0' || buf[d] > '9') {
                        valid_digits = false;
                        break;
                    }
                    lyr_size = lyr_size * 10U + (uint32_t)(buf[d] - '0');
                }
                if (valid_digits && lyr_size >= 11U && lyr_size <= end - min_offset - 15U) {
                    uint32_t total = lyr_size + 15U;
                    res = read_exact_at(end - total, buf, 11U);
                    if (res != FR_OK) {
                        return res;
                    }
                    if (memcmp(buf, "LYRICSBEGIN", 11) == 0) {
                        end -= total;
                    }
                }
            }
        }
        if (end >= min_offset + 20U) {
            res = read_exact_at(end - 10U, buf, 10U);
            if (res != FR_OK) {
                return res;
            }
            if (memcmp(buf, "3DI", 3) == 0 && buf[3] == 4U && buf[4] == 0U &&
                (buf[5] & 0x10U) != 0U &&
                buf[6] < 0x80U && buf[7] < 0x80U && buf[8] < 0x80U && buf[9] < 0x80U) {
                uint32_t body = ((uint32_t)buf[6] << 21) | ((uint32_t)buf[7] << 14) |
                                ((uint32_t)buf[8] << 7) | (uint32_t)buf[9];
                if (body <= end - min_offset - 20U) {
                    uint32_t total = body + 20U;
                    res = read_exact_at(end - total, buf, 3U);
                    if (res != FR_OK) {
                        return res;
                    }
                    if (memcmp(buf, "ID3", 3) == 0) {
                        end -= total;
                    }
                }
            }
        }
        if (end == prev) {
            break;
        }
    }
    *out_end = end;
    return FR_OK;
}

static FRESULT ape_prepare_frame(uint32_t frame_idx, bool *ok)
{
    uint32_t raw_start_rel = 0U;
    uint32_t raw_start;
    uint32_t raw_end;
    uint32_t skip;
    uint32_t aligned_start;
    uint32_t aligned_end;
    uint32_t file_end;
    uint32_t blocks;
    FRESULT res;

    *ok = false;
    ape_state.cur_frame = frame_idx;
    ape_state.frame_hdr_pos = APE_FRAME_HDR_SIZE;
    ape_state.frame_file_pos = 0U;
    ape_state.frame_file_end = 0U;
    ape_state.frame_pad_bytes = 0U;

    if (frame_idx >= ape_state.total_frames) {
        *ok = true;
        return FR_OK;
    }

    res = ape_read_seek_entry(frame_idx, &raw_start_rel);
    if (res != FR_OK) {
        return res;
    }
    if (raw_start_rel > track_file_size - ape_state.seek_base) {
        return FR_OK;
    }
    raw_start = ape_state.seek_base + raw_start_rel;
    if (raw_start < ape_state.first_frame_off || raw_start >= ape_state.data_end) {
        return FR_OK;
    }

    if (frame_idx + 1U < ape_state.total_frames) {
        uint32_t next_rel = 0U;
        res = ape_read_seek_entry(frame_idx + 1U, &next_rel);
        if (res != FR_OK) {
            return res;
        }
        if (next_rel > track_file_size - ape_state.seek_base) {
            raw_end = ape_state.data_end;
        } else {
            raw_end = ape_state.seek_base + next_rel;
            if (raw_end > ape_state.data_end) {
                raw_end = ape_state.data_end;
            }
        }
        blocks = ape_state.blocks_per_frame;
    } else {
        raw_end = ape_state.data_end;
        blocks = ape_state.final_frame_blocks;
    }

    if (raw_end <= raw_start) {
        return FR_OK;
    }

    skip = (raw_start - ape_state.first_frame_off) & 3U;
    aligned_start = raw_start - skip;
    aligned_end = ape_state.first_frame_off +
                  (((raw_end - ape_state.first_frame_off) + 3U) & ~3U);
    if (aligned_end <= aligned_start) {
        return FR_OK;
    }

    file_end = aligned_end <= track_file_size ? aligned_end : track_file_size;
    if (frame_idx + 1U == ape_state.total_frames && file_end > ape_state.data_end) {
        file_end = ape_state.data_end;
    }
    if (file_end < aligned_start) {
        return FR_OK;
    }

    res = f_lseek(&file, (FSIZE_t)aligned_start);
    if (res != FR_OK) {
        return res;
    }

    memcpy(ape_state.frame_hdr, APE_FRAME_MAGIC, 4);
    write_le32(ape_state.frame_hdr + 4U, blocks);
    write_le32(ape_state.frame_hdr + 8U, aligned_end - aligned_start);
    write_le32(ape_state.frame_hdr + 12U, skip);
    ape_state.frame_hdr_pos = 0U;
    ape_state.frame_file_pos = aligned_start;
    ape_state.frame_file_end = file_end;
    ape_state.frame_pad_bytes = aligned_end - file_end;
    *ok = true;
    return FR_OK;
}

static TrackReadResult open_ape_container(uint32_t ape_base, uint32_t file_size)
{
    uint8_t desc[52];
    uint8_t hdr[24];
    uint16_t version;
    uint16_t comp;
    uint16_t format_flags;
    uint16_t channels;
    uint16_t bps;
    uint32_t sample_rate;
    uint32_t blocks_per_frame;
    uint32_t final_frame_blocks;
    uint32_t total_frames;
    uint32_t seektable_off;
    uint32_t seektable_count;
    uint32_t expected_first;
    uint32_t seek0 = 0U;
    uint32_t seek_base;
    uint32_t first_frame_off;
    uint32_t data_end;
    uint32_t frame_data_bytes = 0U;
    uint32_t frame_data_bytes_hi = 0U;
    uint32_t term_bytes = 0U;
    uint64_t total_samples;
    uint32_t duration_ms;
    uint32_t bitrate_bps;
    bool ok = false;
    FRESULT res;

    track_file_size = file_size;
    stream_probed = true;
    stream_info.codec = TRACK_CODEC_UNSUPPORTED;
    stream_info.seekable = false;

    if (file_size < ape_base + 32U) {
        return TRACK_OK;
    }
    res = read_exact_at(ape_base, desc, 32U);
    if (res != FR_OK) {
        return record_error(res);
    }
    if (memcmp(desc, "MAC ", 4) != 0) {
        return TRACK_OK;
    }

    version = read_le16(desc + 4U);
    if (version < APE_MIN_VERSION) {
        return TRACK_OK;
    }

    if (version >= 3980U) {
        uint32_t desc_bytes;
        uint32_t hdr_bytes;
        uint32_t seektable_bytes;
        uint32_t wav_hdr_bytes;

        if (file_size < ape_base + 52U) {
            return TRACK_OK;
        }
        res = read_exact_at(ape_base + 32U, desc + 32U, 20U);
        if (res != FR_OK) {
            return record_error(res);
        }
        desc_bytes = read_le32(desc + 8U);
        hdr_bytes = read_le32(desc + 12U);
        seektable_bytes = read_le32(desc + 16U);
        wav_hdr_bytes = read_le32(desc + 20U);
        frame_data_bytes = read_le32(desc + 24U);
        frame_data_bytes_hi = read_le32(desc + 28U);
        term_bytes = read_le32(desc + 32U);

        if (desc_bytes < 52U || hdr_bytes < 24U ||
            desc_bytes > file_size - ape_base ||
            hdr_bytes > file_size - ape_base - desc_bytes) {
            return TRACK_OK;
        }
        res = read_exact_at(ape_base + desc_bytes, hdr, 24U);
        if (res != FR_OK) {
            return record_error(res);
        }
        comp = read_le16(hdr + 0U);
        format_flags = read_le16(hdr + 2U);
        blocks_per_frame = read_le32(hdr + 4U);
        final_frame_blocks = read_le32(hdr + 8U);
        total_frames = read_le32(hdr + 12U);
        bps = read_le16(hdr + 16U);
        channels = read_le16(hdr + 18U);
        sample_rate = read_le32(hdr + 20U);

        seektable_off = ape_base + desc_bytes + hdr_bytes;
        seektable_count = seektable_bytes / 4U;
        if (seektable_bytes > file_size - seektable_off) {
            return TRACK_OK;
        }
        expected_first = desc_bytes + hdr_bytes + seektable_bytes + wav_hdr_bytes;
        (void)format_flags;
    } else {
        uint32_t wav_hdr_bytes;
        uint32_t cursor = ape_base + 32U;

        comp = read_le16(desc + 6U);
        format_flags = read_le16(desc + 8U);
        channels = read_le16(desc + 10U);
        sample_rate = read_le32(desc + 12U);
        wav_hdr_bytes = read_le32(desc + 16U);
        term_bytes = read_le32(desc + 20U);
        total_frames = read_le32(desc + 24U);
        final_frame_blocks = read_le32(desc + 28U);

        if ((format_flags & 0x0001U) != 0U) {
            bps = 8U;
        } else if ((format_flags & 0x0008U) != 0U) {
            bps = 24U;
        } else {
            bps = 16U;
        }
        blocks_per_frame = 73728U;

        if ((format_flags & 0x0004U) != 0U) {
            if (cursor + 4U > file_size) {
                return TRACK_OK;
            }
            cursor += 4U;
        }
        if ((format_flags & 0x0010U) != 0U) {
            uint8_t sbuf[4];
            if (cursor + 4U > file_size) {
                return TRACK_OK;
            }
            res = read_exact_at(cursor, sbuf, 4U);
            if (res != FR_OK) {
                return record_error(res);
            }
            seektable_count = read_le32(sbuf);
            cursor += 4U;
        } else {
            seektable_count = total_frames;
        }
        if ((format_flags & 0x0020U) == 0U) {
            if (wav_hdr_bytes > file_size - cursor) {
                return TRACK_OK;
            }
            cursor += wav_hdr_bytes;
        }
        seektable_off = cursor;
        if (seektable_count > (file_size - seektable_off) / 4U) {
            return TRACK_OK;
        }
        expected_first = (seektable_off - ape_base) + seektable_count * 4U;
    }

    if ((comp != APE_COMP_FAST && comp != APE_COMP_NORMAL && comp != APE_COMP_HIGH) ||
        (channels != 1U && channels != 2U) ||
        (bps != 8U && bps != 16U && bps != 24U) ||
        (sample_rate != 32000U && sample_rate != 44100U && sample_rate != 48000U) ||
        total_frames == 0U || blocks_per_frame == 0U ||
        final_frame_blocks == 0U || final_frame_blocks > blocks_per_frame ||
        seektable_count < total_frames) {
        return TRACK_OK;
    }

    ape_state.version = version;
    ape_state.compression = comp;
    ape_state.blocks_per_frame = blocks_per_frame;
    ape_state.final_frame_blocks = final_frame_blocks;
    ape_state.total_frames = total_frames;
    ape_state.seektable_off = seektable_off;
    ape_state.seektable_count = seektable_count;
    ape_state.seek_cache_base = 0U;
    ape_state.seek_cache_count = 0U;

    res = ape_read_seek_entry(0U, &seek0);
    if (res != FR_OK) {
        return record_error(res);
    }

    if (seek0 == expected_first && ape_base + seek0 < file_size) {
        seek_base = ape_base;
    } else if (ape_base > 0U && seek0 == ape_base + expected_first && seek0 < file_size) {
        seek_base = 0U;
    } else if (seek0 <= file_size - ape_base && ape_base + seek0 < file_size) {
        seek_base = ape_base;
    } else {
        return TRACK_OK;
    }

    first_frame_off = seek_base + seek0;
    if (version >= 3980U && frame_data_bytes_hi == 0U && frame_data_bytes > 0U &&
        frame_data_bytes <= file_size - first_frame_off) {
        data_end = first_frame_off + frame_data_bytes;
    } else {
        res = ape_strip_trailing_tags(file_size, first_frame_off, &data_end);
        if (res != FR_OK) {
            return record_error(res);
        }
        if (term_bytes > 0U && data_end > first_frame_off + term_bytes) {
            data_end -= term_bytes;
        }
    }
    if (data_end <= first_frame_off) {
        return TRACK_OK;
    }

    total_samples = (uint64_t)(total_frames - 1U) * (uint64_t)blocks_per_frame +
                    (uint64_t)final_frame_blocks;
    duration_ms = (uint32_t)((total_samples * 1000ULL) / (uint64_t)sample_rate);
    if (duration_ms == 0U && total_samples > 0ULL) {
        duration_ms = 1U;
    }
    bitrate_bps = duration_ms > 0U
                      ? (uint32_t)(((uint64_t)(data_end - first_frame_off) * 8000ULL) /
                                   (uint64_t)duration_ms)
                      : 0U;

    ape_state.seek_base = seek_base;
    ape_state.first_frame_off = first_frame_off;
    ape_state.data_end = data_end;
    memcpy(ape_state.config_pkt, APE_CONFIG_MAGIC, 4);
    write_le16(ape_state.config_pkt + 4U, version);
    write_le16(ape_state.config_pkt + 6U, comp);
    write_le16(ape_state.config_pkt + 8U, channels);
    write_le16(ape_state.config_pkt + 10U, bps);
    write_le32(ape_state.config_pkt + 12U, sample_rate);
    write_le32(ape_state.config_pkt + 16U, bitrate_bps);
    ape_state.emit_config = true;
    ape_state.config_pos = 0U;

    res = ape_prepare_frame(0U, &ok);
    if (res != FR_OK) {
        return record_error(res);
    }
    if (!ok) {
        return TRACK_OK;
    }

    ape_state.active = true;
    audio_offset = first_frame_off;
    audio_bytes = data_end - first_frame_off;
    stream_info.codec = TRACK_CODEC_APE;
    stream_info.sample_rate = sample_rate;
    stream_info.source_sample_rate = sample_rate;
    stream_info.duration_ms = duration_ms;
    stream_info.bitrate_bps = bitrate_bps;
    stream_info.channels = channels;
    stream_info.bits_per_sample = bps;
    stream_info.block_align = (uint16_t)((bps / 8U) * channels);
    stream_info.seekable = duration_ms > 0U;
    return TRACK_OK;
}

static TrackReadResult ape_read_stream(uint8_t *dst, size_t capacity, size_t *count)
{
    size_t written = 0U;

    while (written < capacity) {
        if (ape_state.emit_config) {
            size_t avail = APE_CONFIG_PKT_SIZE - ape_state.config_pos;
            size_t take = capacity - written;
            if (take > avail) {
                take = avail;
            }
            memcpy(dst + written, ape_state.config_pkt + ape_state.config_pos, take);
            written += take;
            ape_state.config_pos = (uint8_t)(ape_state.config_pos + take);
            if (ape_state.config_pos >= APE_CONFIG_PKT_SIZE) {
                ape_state.emit_config = false;
            }
            continue;
        }

        if (ape_state.cur_frame >= ape_state.total_frames) {
            break;
        }

        if (ape_state.frame_hdr_pos < APE_FRAME_HDR_SIZE) {
            size_t avail = APE_FRAME_HDR_SIZE - ape_state.frame_hdr_pos;
            size_t take = capacity - written;
            if (take > avail) {
                take = avail;
            }
            memcpy(dst + written, ape_state.frame_hdr + ape_state.frame_hdr_pos, take);
            written += take;
            ape_state.frame_hdr_pos = (uint8_t)(ape_state.frame_hdr_pos + take);
            continue;
        }

        if (ape_state.frame_file_pos < ape_state.frame_file_end) {
            uint32_t remain = ape_state.frame_file_end - ape_state.frame_file_pos;
            UINT want = (capacity - written) < remain ? (UINT)(capacity - written) : (UINT)remain;
            UINT got = 0U;
            FRESULT res;

            if (f_tell(&file) != (FSIZE_t)ape_state.frame_file_pos) {
                res = f_lseek(&file, (FSIZE_t)ape_state.frame_file_pos);
                if (res != FR_OK) {
                    return record_error(res);
                }
            }
            res = f_read(&file, dst + written, want, &got);
            if (res != FR_OK) {
                return record_error(res);
            }
            if (got == 0U) {
                return record_error(FR_INT_ERR);
            }
            written += got;
            ape_state.frame_file_pos += (uint32_t)got;
            continue;
        }

        if (ape_state.frame_pad_bytes > 0U) {
            size_t take = capacity - written;
            if (take > ape_state.frame_pad_bytes) {
                take = ape_state.frame_pad_bytes;
            }
            memset(dst + written, 0, take);
            written += take;
            ape_state.frame_pad_bytes -= (uint32_t)take;
            continue;
        }

        {
            bool ok = false;
            FRESULT res = ape_prepare_frame(ape_state.cur_frame + 1U, &ok);
            if (res != FR_OK) {
                return record_error(res);
            }
            if (!ok) {
                ape_state.cur_frame = ape_state.total_frames;
                break;
            }
        }
    }

    if (written == 0U) {
        return TRACK_EOF;
    }
    *count = written;
    return TRACK_OK;
}

static TrackReadResult ape_seek_ms(uint32_t target_ms, uint32_t *landed_ms)
{
    uint32_t clamped_ms = target_ms > stream_info.duration_ms ? stream_info.duration_ms : target_ms;
    uint32_t frame_idx;
    bool ok = false;
    FRESULT res;

    if (!ape_state.active || ape_state.blocks_per_frame == 0U ||
        stream_info.source_sample_rate == 0U) {
        return record_error(FR_INVALID_PARAMETER);
    }

    ape_state.emit_config = true;
    ape_state.config_pos = 0U;

    if (target_ms >= stream_info.duration_ms) {
        ape_state.cur_frame = ape_state.total_frames;
        ape_state.frame_hdr_pos = APE_FRAME_HDR_SIZE;
        ape_state.frame_file_pos = 0U;
        ape_state.frame_file_end = 0U;
        ape_state.frame_pad_bytes = 0U;
        if (landed_ms != NULL) {
            *landed_ms = stream_info.duration_ms;
        }
        return TRACK_OK;
    }

    if (clamped_ms == 0U) {
        frame_idx = 0U;
    } else {
        uint64_t target_sample = ((uint64_t)clamped_ms *
                                  (uint64_t)stream_info.source_sample_rate) / 1000ULL;
        uint64_t idx64 = target_sample / (uint64_t)ape_state.blocks_per_frame;
        frame_idx = idx64 >= (uint64_t)ape_state.total_frames
                        ? (ape_state.total_frames - 1U)
                        : (uint32_t)idx64;
    }

    res = ape_prepare_frame(frame_idx, &ok);
    if (res != FR_OK) {
        return record_error(res);
    }
    if (!ok) {
        return record_error(FR_INT_ERR);
    }
    if (landed_ms != NULL) {
        uint64_t landed_sample = (uint64_t)frame_idx * (uint64_t)ape_state.blocks_per_frame;
        *landed_ms = (uint32_t)((landed_sample * 1000ULL) /
                                (uint64_t)stream_info.source_sample_rate);
    }
    return TRACK_OK;
}

static bool path_ends_with_ape(const char *path)
{
    size_t len = strlen(path);
    if (len < 4U) {
        return false;
    }
    return path[len - 4U] == '.' &&
           (path[len - 3U] == 'a' || path[len - 3U] == 'A') &&
           (path[len - 2U] == 'p' || path[len - 2U] == 'P') &&
           (path[len - 1U] == 'e' || path[len - 1U] == 'E');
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
    if (used >= 8U && memcmp(header + 4U, "ftyp", 4) == 0) {
        return open_m4a_container(file_size);
    }
    if (used >= 4U && memcmp(header, "MAC ", 4) == 0) {
        return open_ape_container(0U, file_size);
    }
    tag = id3_audio_offset(header, used <= 10U ? used : 10U, file_size, &offset);
    if (tag != ID3_SKIP_OK) {
        last_error = (uint32_t)tag;
        return TRACK_BAD_TAG;
    }
    if (offset > 0U && offset + 4U <= file_size && path_ends_with_ape(path)) {
        uint8_t magic[4];
        result = read_exact_at(offset, magic, 4U);
        if (result != FR_OK) {
            return record_error(result);
        }
        if (memcmp(magic, "MAC ", 4) == 0) {
            return open_ape_container(offset, file_size);
        }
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
    if (m4a_state.active) {
        return m4a_read_stream(dst, capacity, count);
    }
    if (ape_state.active) {
        return ape_read_stream(dst, capacity, count);
    }
    pos_before = f_tell(&file);
    request_len = (UINT)capacity;
    if (is_wav || mp3_audio_end != 0U) {
        uint32_t data_end = is_wav ? (audio_offset + audio_bytes) : mp3_audio_end;
        uint32_t remain_data;
        if (pos_before >= (FSIZE_t)data_end) {
            return TRACK_EOF;
        }
        remain_data = data_end - (uint32_t)pos_before;
        if (request_len > (UINT)remain_data) {
            request_len = (UINT)remain_data;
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
    if (!is_wav && mp3_audio_end != 0U &&
        pos_before + (FSIZE_t)got > (FSIZE_t)mp3_audio_end) {
        if (pos_before >= (FSIZE_t)mp3_audio_end) {
            return TRACK_EOF;
        }
        got = (UINT)(mp3_audio_end - (uint32_t)pos_before);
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
    if (stream_info.codec == TRACK_CODEC_M4A) {
        return m4a_seek_ms(target_ms, landed_ms);
    }
    if (stream_info.codec == TRACK_CODEC_APE) {
        return ape_seek_ms(target_ms, landed_ms);
    }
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
    if (stream_info.codec == TRACK_CODEC_FLAC) {
        uint32_t frame_bytes;
        uint32_t resolved_ms = clamped_ms;
        if (flac_first_frame_offset == 0U || flac_first_frame_offset >= track_file_size ||
            flac_total_samples == 0ULL || stream_info.source_sample_rate == 0U) {
            return record_error(FR_INVALID_PARAMETER);
        }
        frame_bytes = track_file_size - flac_first_frame_offset;
        if (clamped_ms == 0U) {
            byte_offset = flac_first_frame_offset;
            resolved_ms = 0U;
        } else if (target_ms >= stream_info.duration_ms) {
            byte_offset = track_file_size;
            resolved_ms = stream_info.duration_ms;
        } else {
            uint64_t target_sample = ((uint64_t)clamped_ms *
                                      (uint64_t)stream_info.source_sample_rate) / 1000ULL;
            uint64_t s0 = 0ULL;
            uint64_t o0 = 0ULL;
            uint64_t s1 = flac_total_samples;
            uint64_t o1 = (uint64_t)frame_bytes;
            bool has_s0 = false;
            uint32_t i;

            if (target_sample > flac_total_samples) {
                target_sample = flac_total_samples;
            }
            for (i = 0U; i < flac_seek_count; i++) {
                uint64_t sp_s = flac_seek_points[i].sample;
                uint64_t sp_o = (uint64_t)flac_seek_points[i].offset;
                if (sp_s >= flac_total_samples || sp_o >= (uint64_t)frame_bytes) {
                    continue;
                }
                if (sp_s <= target_sample) {
                    s0 = sp_s;
                    o0 = sp_o;
                    has_s0 = true;
                } else {
                    s1 = sp_s;
                    o1 = sp_o;
                    break;
                }
            }
            if (has_s0 &&
                (target_sample - s0) <= (uint64_t)stream_info.source_sample_rate / 2U) {
                byte_offset = flac_first_frame_offset + (uint32_t)o0;
                resolved_ms = (uint32_t)(
                    (s0 * 1000ULL) / (uint64_t)stream_info.source_sample_rate);
            } else if (s1 > s0 && o1 >= o0) {
                uint64_t rel = o0 + ((o1 - o0) * (target_sample - s0)) / (s1 - s0);
                if (rel > (uint64_t)frame_bytes) {
                    rel = (uint64_t)frame_bytes;
                }
                byte_offset = flac_first_frame_offset + (uint32_t)rel;
            } else {
                byte_offset = flac_first_frame_offset + (uint32_t)o0;
            }
        }
        if (byte_offset < flac_first_frame_offset) {
            byte_offset = flac_first_frame_offset;
        } else if (byte_offset > track_file_size) {
            byte_offset = track_file_size;
        }
        result = f_lseek(&file, (FSIZE_t)byte_offset);
        if (result != FR_OK) {
            return record_error(result);
        }
        if (f_tell(&file) != (FSIZE_t)byte_offset) {
            return record_error(FR_INT_ERR);
        }
        if (landed_ms != NULL) {
            *landed_ms = resolved_ms;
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

    audio_end = mp3_audio_end != 0U ? mp3_audio_end : (audio_offset + audio_bytes);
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

bool track_sd_get_space(uint64_t *free_bytes, uint64_t *total_bytes)
{
    FATFS *fs = NULL;
    DWORD fre_clust = 0U;
    FRESULT result;
    uint64_t cluster_bytes;

    if (free_bytes == NULL || total_bytes == NULL) {
        return false;
    }
    *free_bytes = 0ULL;
    *total_bytes = 0ULL;
    last_error = 0U;
    if (track_ensure_mounted() != TRACK_OK) {
        return false;
    }
    result = f_getfree(drive, &fre_clust, &fs);
    if (result != FR_OK) {
        (void)record_error(result);
        return false;
    }
    if (fs == NULL || fs->n_fatent <= 2U || fs->csize == 0U) {
        (void)record_error(FR_INT_ERR);
        return false;
    }
    cluster_bytes = (uint64_t)fs->csize * 512ULL;
    *total_bytes = (uint64_t)(fs->n_fatent - 2U) * cluster_bytes;
    *free_bytes = (uint64_t)fre_clust * cluster_bytes;
    return true;
}

TrackReadResult track_sd_mkdir(const char *path)
{
    FRESULT result;

    if (path == NULL || path[0] == '\0') {
        return record_error(FR_INVALID_PARAMETER);
    }
    if (opened) {
        return record_error(FR_LOCKED);
    }
    last_error = 0U;
    if (filesystem_path_encode(path, native_path, PLAYER_PATH_CAPACITY) != TEXT_OK) {
        return record_error(FR_INVALID_NAME);
    }
    if (track_ensure_mounted() != TRACK_OK) {
        return record_error((FRESULT)last_error);
    }
    result = f_mkdir(native_path);
    if (result == FR_OK || result == FR_EXIST) {
        return TRACK_OK;
    }
    return record_error(result);
}

TrackReadResult track_sd_open_write(const char *path)
{
    FRESULT result;

    if (path == NULL || path[0] == '\0') {
        return record_error(FR_INVALID_PARAMETER);
    }
    if (opened) {
        return record_error(FR_LOCKED);
    }
    reset_stream_state();
    last_error = 0U;
    if (filesystem_path_encode(path, native_path, PLAYER_PATH_CAPACITY) != TEXT_OK) {
        return record_error(FR_INVALID_NAME);
    }
    if (track_ensure_mounted() != TRACK_OK) {
        return record_error((FRESULT)last_error);
    }
    result = f_open(&file, native_path, FA_CREATE_ALWAYS | FA_WRITE);
    if (result != FR_OK) {
        return record_error(result);
    }
    opened = true;
    return TRACK_OK;
}

TrackReadResult track_sd_write(const uint8_t *data, size_t len, size_t *written)
{
    size_t total = 0U;

    if (written != NULL) {
        *written = 0U;
    }
    if (!opened) {
        return record_error(FR_INVALID_OBJECT);
    }
    if (len == 0U) {
        last_error = 0U;
        return TRACK_OK;
    }
    if (data == NULL) {
        return record_error(FR_INVALID_PARAMETER);
    }
    last_error = 0U;
    while (total < len) {
        size_t remaining = len - total;
#if SIZE_MAX > UINT_MAX
        UINT chunk = remaining > (size_t)UINT_MAX ? UINT_MAX : (UINT)remaining;
#else
        UINT chunk = (UINT)remaining;
#endif
        UINT bw = 0U;
        FRESULT result = f_write(&file, data + total, chunk, &bw);
        if (bw <= chunk) {
            total += (size_t)bw;
        }
        if (written != NULL) {
            *written = total;
        }
        if (result != FR_OK) {
            return record_error(result);
        }
        if (bw != chunk) {
            (void)record_error(FR_DENIED);
            return TRACK_NO_SPACE;
        }
    }
    return TRACK_OK;
}

TrackReadResult track_sd_close_write(bool sync)
{
    FRESULT sync_result = FR_OK;
    FRESULT close_result;

    if (!opened) {
        return TRACK_OK;
    }
    last_error = 0U;
    if (sync) {
        sync_result = f_sync(&file);
    }
    close_result = f_close(&file);
    opened = false;
    reset_stream_state();
    if (sync_result != FR_OK) {
        return record_error(sync_result);
    }
    if (close_result != FR_OK) {
        return record_error(close_result);
    }
    return TRACK_OK;
}

TrackReadResult track_sd_unlink(const char *path)
{
    FRESULT result;

    if (path == NULL || path[0] == '\0') {
        return record_error(FR_INVALID_PARAMETER);
    }
    if (opened) {
        return record_error(FR_LOCKED);
    }
    last_error = 0U;
    if (filesystem_path_encode(path, native_path, PLAYER_PATH_CAPACITY) != TEXT_OK) {
        return record_error(FR_INVALID_NAME);
    }
    if (track_ensure_mounted() != TRACK_OK) {
        return record_error((FRESULT)last_error);
    }
    result = f_unlink(native_path);
    return result == FR_OK ? TRACK_OK : record_error(result);
}

TrackReadResult track_sd_rename(const char *old_path, const char *new_path)
{
    FRESULT result;

    if (old_path == NULL || new_path == NULL ||
        old_path[0] == '\0' || new_path[0] == '\0') {
        return record_error(FR_INVALID_PARAMETER);
    }
    if (opened) {
        return record_error(FR_LOCKED);
    }
    last_error = 0U;
    if (filesystem_path_encode(old_path, native_path, PLAYER_PATH_CAPACITY) != TEXT_OK) {
        return record_error(FR_INVALID_NAME);
    }
    if (filesystem_path_encode(new_path, probe_storage.path,
                               STREAM_PROBE_BYTES / sizeof(TCHAR)) != TEXT_OK) {
        return record_error(FR_INVALID_NAME);
    }
    if (track_ensure_mounted() != TRACK_OK) {
        return record_error((FRESULT)last_error);
    }
    if (strcmp(old_path, new_path) == 0) {
        return TRACK_OK;
    }
    result = f_rename(native_path, probe_storage.path);
    if (result == FR_OK) {
        return TRACK_OK;
    }
    if (result == FR_EXIST) {
        result = f_unlink(probe_storage.path);
        if (result != FR_OK && result != FR_NO_FILE) {
            return record_error(result);
        }
        result = f_rename(native_path, probe_storage.path);
        if (result == FR_OK) {
            return TRACK_OK;
        }
    }
    return record_error(result);
}
