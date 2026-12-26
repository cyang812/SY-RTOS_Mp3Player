#include <assert.h>
#include <limits.h>
#include <process.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "os.h"
#include "board.h"
#include "mp3_stream.h"
#include "decoder_sdram.h"
#include "player.h"
#include "playlist.h"
#include "player_config.h"
#include "track_reader.h"
#include "usb_msc_device.h"
#ifdef PLAYER_USE_HELIX
#include "mp3_fixture.h"
#endif

/* Two cooperative stacks exercise the real task bodies, not Cortex-M exceptions. */
typedef struct {
    void *fiber;
    OsTaskEntry entry;
    OsEventFlags *events;
    uint32_t mask;
    uint32_t timeout;
    bool waiting;
    bool expired;
} ScriptTask;

typedef enum {
    SCAN_STEP_UNMOUNT = 1,
    SCAN_STEP_SD_RESET = 2,
    SCAN_STEP_LIBRARY_SCAN = 3
} ScanStep;

static ScriptTask tasks[2];
static void *scheduler;
static int current_task = -1;
static bool in_isr;
static bool mutex_locked;
static ScanStep scan_sequence[16];
static size_t scan_sequence_count;
static unsigned int scans_requested;
static bool card_missing;
static bool sd_fault_latched;
static uint8_t file_data[PLAYER_RING_CAPACITY * 2U + 8192U];
static size_t file_length;
static size_t file_position;
static size_t read_chunk = SIZE_MAX;
static bool opened;
static bool fail_open;
static bool fail_read_after_start;
static bool fail_decode;
static bool skip_dma_during_decode;
static bool notification_failure;
static bool fail_stop;
static bool hardware_failure;
static bool bad_tag;
static bool fail_start;
static bool fail_read_during_init;
static bool during_audio_init;
static uint32_t track_error;
#ifndef PLAYER_USE_HELIX
static uint32_t frame_number;
#endif
static bool injected;
static bool reader_failed;
static bool audio_running;
static bool audio_paused;
static bool pause_requested;
static bool resumed;
static bool seek_requested;
static bool seek_verified;
static bool replay_requested;
static int control_scenario;
static uint32_t paused_decoded;
static uint32_t paused_played;
static uint32_t volume;
static bool terminal_command_sent;
static uint32_t metadata_calls;
static uint32_t metadata_slices_completed;
static uint32_t metadata_yield_calls;
static bool metadata_aborted_early;
static bool metadata_waiting;
static bool metadata_saw_audio_running;
static uint32_t audio_inits;
static uint32_t starts;
static uint32_t reprimes;
static uint32_t seek_calls;
static uint32_t prestart_seek_calls;
static uint32_t prestart_seek_this_play;
static uint32_t last_seek_target_ms;
static uint32_t playlist_scans;
static bool track_started_this_play;
static bool force_unseekable;
static uint32_t stops;
static uint32_t refills;
static uint32_t refills_at_failure;
static uint32_t stop_sequence;
static uint32_t committed;
static uint32_t ticks;
static uint32_t delay_1ms_calls;
static uint32_t played[64];
static size_t played_count;
static int16_t halves[2];
static bool led;
static AudioDmaSnapshot dma_progress;
static AudioOutNotify notify;
static void *notify_context;
static char opened_path[PLAYER_PATH_CAPACITY];
static TrackStreamInfo mock_stream_info;
static uint32_t last_init_rate;
static AudioEqPreset current_eq = AUDIO_EQ_FLAT;
static AudioOutputRoute current_route = AUDIO_ROUTE_HEADPHONE;
static bool current_muted;
static uint32_t eq_calls;
static uint32_t route_calls;
static uint32_t mute_calls;
static unsigned int multi_stage;
static uint8_t mock_sd_sectors[16 * USB_MSC_SECTOR_BYTES];
static uint8_t mock_usb_io_buf[USB_MSC_BUF_BYTES];
static UsbMscStatus mock_usb_status;
static UsbMscNotify usb_notify;
static void *usb_notify_context;
static UsbBotDiskOp mock_usb_pending_op;
static uint32_t mock_usb_pending_lba;
static uint32_t mock_usb_pending_sectors;
static bool mock_usb_io_in_flight;
static uint32_t usb_starts;
static uint32_t usb_stops;
static uint32_t usb_complete_ok_calls;
static uint32_t sd_media_info_calls;
static uint32_t sd_read_calls;
static uint32_t sd_write_calls;
static uint32_t track_open_calls;
static uint32_t net_starve_start_seq;
static uint32_t net_starve_underruns;
static uint32_t net_resume_seq;
static uint32_t net_zero_blocks;
static uint32_t net_nonzero_blocks;
static bool net_phase_eof_sent;
static uint8_t net_stream_payload[16384];
static size_t net_stream_payload_len;
static uint8_t net_big_payload[24576];
static size_t net_big_payload_len;
static uint32_t net_big_push_offset;
static uint32_t net_mp3_resync_calls;
static bool usb_added_track;
static bool sd_rw_pumping;

static void write_le16(uint8_t *dst, int16_t sample)
{
    uint16_t raw = (uint16_t)sample;
    dst[0] = (uint8_t)(raw & 0xFFU);
    dst[1] = (uint8_t)(raw >> 8);
}

static void build_wav_pcm(uint32_t source_rate, uint16_t channels,
                          uint32_t frames, uint32_t tone_hz)
{
    uint32_t out_rate = (source_rate == 22050U) ? 44100U : source_rate;
    uint16_t block_align = (uint16_t)(channels * 2U);
    size_t total_bytes = (size_t)frames * (size_t)block_align;
    uint32_t i;

    assert(total_bytes <= sizeof file_data);
    for (i = 0U; i < frames; ++i) {
        uint32_t phase = (uint32_t)((((uint64_t)i * (uint64_t)tone_hz) << 16) /
                                    (uint64_t)source_rate) & 0xFFFFU;
        int16_t val = (phase < 0x8000U) ? (int16_t)20000 : (int16_t)-20000;
        write_le16(file_data + (size_t)i * block_align, val);
        if (channels == 2U) {
            write_le16(file_data + (size_t)i * block_align + 2U, val);
        }
    }
    file_length = total_bytes;
    memset(&mock_stream_info, 0, sizeof mock_stream_info);
    mock_stream_info.codec = TRACK_CODEC_WAV;
    mock_stream_info.sample_rate = out_rate;
    mock_stream_info.source_sample_rate = source_rate;
    mock_stream_info.channels = channels;
    mock_stream_info.bits_per_sample = 16U;
    mock_stream_info.block_align = block_align;
    mock_stream_info.bitrate_bps = source_rate * (uint32_t)channels * 16U;
    mock_stream_info.duration_ms =
        (uint32_t)(((uint64_t)frames * 1000ULL) / (uint64_t)source_rate);
    mock_stream_info.seekable =
        (mock_stream_info.duration_ms > 0U && total_bytes > 0U);
}

static uint8_t test_flac_crc8(const uint8_t *data, size_t len)
{
    uint8_t crc = 0U;
    size_t i;
    for (i = 0U; i < len; ++i) {
        unsigned int b;
        crc ^= data[i];
        for (b = 0U; b < 8U; ++b) {
            crc = (crc & 0x80U) != 0U ?
                  (uint8_t)(((unsigned int)crc << 1) ^ 0x07U) :
                  (uint8_t)((unsigned int)crc << 1);
        }
    }
    return crc;
}

static uint16_t test_flac_crc16(const uint8_t *data, size_t len)
{
    uint16_t crc = 0U;
    size_t i;
    for (i = 0U; i < len; ++i) {
        unsigned int b;
        crc ^= (uint16_t)((uint16_t)data[i] << 8);
        for (b = 0U; b < 8U; ++b) {
            crc = (crc & 0x8000U) != 0U ?
                  (uint16_t)(((unsigned int)crc << 1) ^ 0x8005U) :
                  (uint16_t)((unsigned int)crc << 1);
        }
    }
    return crc;
}

static void build_flac_fixture(void)
{
    /* 12 frames x 192 samples = 2304 samples (2 full 1152-frame DMA blocks) at 44.1 kHz mono 16-bit */
    size_t p = 0U;
    uint32_t f;
    memset(file_data, 0, sizeof file_data);
    memcpy(file_data + p, "fLaC", 4U); p += 4U;
    file_data[p++] = 0x80U; /* last block, STREAMINFO */
    file_data[p++] = 0U; file_data[p++] = 0U; file_data[p++] = 34U;
    file_data[p++] = 0U; file_data[p++] = 192U; /* min block 192 */
    file_data[p++] = 0U; file_data[p++] = 192U; /* max block 192 */
    p += 6U; /* min/max frame size = 0 */
    /* rate=44100 (0x0AC44), ch=1 (0), bps=16 (15), total=2304 (0x900) */
    file_data[p++] = 0x0AU;
    file_data[p++] = 0xC4U;
    file_data[p++] = 0x40U;
    file_data[p++] = 0xF0U;
    file_data[p++] = 0U; file_data[p++] = 0U; file_data[p++] = 0x09U; file_data[p++] = 0x00U;
    p += 16U; /* MD5 zeros */
    for (f = 0U; f < 12U; ++f) {
        size_t start = p;
        uint8_t crc8;
        uint16_t crc16;
        file_data[p++] = 0xFFU;
        file_data[p++] = 0xF8U;
        file_data[p++] = 0x19U; /* bs=1 (192), sr=9 (44.1 kHz) */
        file_data[p++] = 0x08U; /* mono, 16-bit */
        file_data[p++] = (uint8_t)f;
        crc8 = test_flac_crc8(file_data + start, p - start);
        file_data[p++] = crc8;
        file_data[p++] = 0x00U; /* CONSTANT subframe */
        file_data[p++] = 0x12U;
        file_data[p++] = 0x34U;
        crc16 = test_flac_crc16(file_data + start, p - start);
        file_data[p++] = (uint8_t)(crc16 >> 8);
        file_data[p++] = (uint8_t)(crc16 & 0xFFU);
    }
    file_length = p;
    memset(&mock_stream_info, 0, sizeof mock_stream_info);
    mock_stream_info.codec = TRACK_CODEC_FLAC;
    mock_stream_info.sample_rate = 44100U;
    mock_stream_info.source_sample_rate = 44100U;
    mock_stream_info.channels = 1U;
    mock_stream_info.bits_per_sample = 16U;
    mock_stream_info.duration_ms = 52U;
    mock_stream_info.seekable = true;
}

static void build_seekable_flac_fixture(void)
{
    /* 18 frames x 192 samples = 3456 samples (3 full 1152-frame DMA blocks) at 44.1 kHz mono 16-bit */
    size_t p = 0U;
    uint32_t f;
    memset(file_data, 0, sizeof file_data);
    memcpy(file_data + p, "fLaC", 4U); p += 4U;
    file_data[p++] = 0x80U;
    file_data[p++] = 0U; file_data[p++] = 0U; file_data[p++] = 34U;
    file_data[p++] = 0U; file_data[p++] = 192U;
    file_data[p++] = 0U; file_data[p++] = 192U;
    p += 6U;
    file_data[p++] = 0x0AU;
    file_data[p++] = 0xC4U;
    file_data[p++] = 0x40U;
    file_data[p++] = 0xF0U;
    file_data[p++] = 0U; file_data[p++] = 0U; file_data[p++] = 0x0DU; file_data[p++] = 0x80U;
    p += 16U;
    for (f = 0U; f < 18U; ++f) {
        size_t start = p;
        uint8_t crc8;
        uint16_t crc16;
        file_data[p++] = 0xFFU;
        file_data[p++] = 0xF8U;
        file_data[p++] = 0x19U;
        file_data[p++] = 0x08U;
        file_data[p++] = (uint8_t)f;
        crc8 = test_flac_crc8(file_data + start, p - start);
        file_data[p++] = crc8;
        file_data[p++] = 0x00U;
        file_data[p++] = 0x12U;
        file_data[p++] = 0x34U;
        crc16 = test_flac_crc16(file_data + start, p - start);
        file_data[p++] = (uint8_t)(crc16 >> 8);
        file_data[p++] = (uint8_t)(crc16 & 0xFFU);
    }
    file_length = p;
    memset(&mock_stream_info, 0, sizeof mock_stream_info);
    mock_stream_info.codec = TRACK_CODEC_FLAC;
    mock_stream_info.sample_rate = 44100U;
    mock_stream_info.source_sample_rate = 44100U;
    mock_stream_info.channels = 1U;
    mock_stream_info.bits_per_sample = 16U;
    mock_stream_info.duration_ms = 78U;
    mock_stream_info.seekable = true;
}

static void put_be32_pt(uint8_t *dst, uint32_t v)
{
    dst[0] = (uint8_t)(v >> 24);
    dst[1] = (uint8_t)((v >> 16) & 0xFFU);
    dst[2] = (uint8_t)((v >> 8) & 0xFFU);
    dst[3] = (uint8_t)(v & 0xFFU);
}

static void put_le16_pt(uint8_t *dst, uint16_t v)
{
    dst[0] = (uint8_t)(v & 0xFFU);
    dst[1] = (uint8_t)(v >> 8);
}

static void put_le32_pt(uint8_t *dst, uint32_t v)
{
    dst[0] = (uint8_t)(v & 0xFFU);
    dst[1] = (uint8_t)((v >> 8) & 0xFFU);
    dst[2] = (uint8_t)((v >> 16) & 0xFFU);
    dst[3] = (uint8_t)(v >> 24);
}

static void build_seekable_m4a_fixture(uint32_t start_pkt)
{
    /* 3 ALAC verbatim mono packets x 1024 samples = 3072 samples (not a multiple of 1152 -> partial finish tail) */
    uint32_t pkt_idx;
    size_t p = 0U;
    memset(file_data, 0, sizeof file_data);
    memcpy(file_data + p, "SYMC", 4U);
    file_data[p + 4U] = 2U;  /* M4A_CODEC_ALAC */
    file_data[p + 5U] = 1U;  /* mono */
    file_data[p + 6U] = 16U; /* 16-bit */
    file_data[p + 7U] = 24U; /* alac cookie length */
    put_be32_pt(file_data + p + 8U, 44100U);
    put_be32_pt(file_data + p + 12U, 705600U);
    put_be32_pt(file_data + p + 16U, 1024U); /* frame_length */
    file_data[p + 20U] = 0U;
    file_data[p + 21U] = 16U;
    file_data[p + 22U] = 40U;
    file_data[p + 23U] = 10U;
    file_data[p + 24U] = 14U;
    file_data[p + 25U] = 1U;
    file_data[p + 27U] = 255U;
    put_be32_pt(file_data + p + 28U, 16384U);
    put_be32_pt(file_data + p + 32U, 705600U);
    put_be32_pt(file_data + p + 36U, 44100U);
    p += 40U;

    for (pkt_idx = start_pkt; pkt_idx < 3U; ++pkt_idx) {
        uint8_t *payload;
        size_t bit_pos = 0U;
        uint32_t s;
        size_t payload_len;
        /* Emit 23-bit SCE verbatim header + 1024x16-bit 0x1234 + 3-bit END (7). */
        memcpy(file_data + p, "SYM4", 4U);
        payload = file_data + p + 8U;
        /* Bits 0..21 are 0, bit 22 = 1 (verbatim) => byte 2 bit 1 (0x02). */
        payload[2] = 0x02U;
        bit_pos = 23U;
        for (s = 0U; s < 1024U; ++s) {
            uint16_t val = 0x1234U;
            unsigned int b;
            for (b = 0U; b < 16U; ++b) {
                if ((val & (uint16_t)(1U << (15U - b))) != 0U) {
                    payload[bit_pos >> 3] |= (uint8_t)(1U << (7U - (bit_pos & 7U)));
                }
                bit_pos++;
            }
        }
        /* 3-bit ID_END = 7 */
        for (s = 0U; s < 3U; ++s) {
            payload[bit_pos >> 3] |= (uint8_t)(1U << (7U - (bit_pos & 7U)));
            bit_pos++;
        }
        payload_len = (bit_pos + 7U) >> 3;
        put_be32_pt(file_data + p + 4U, (uint32_t)payload_len);
        p += 8U + payload_len;
    }
    file_length = p;
    memset(&mock_stream_info, 0, sizeof mock_stream_info);
    mock_stream_info.codec = TRACK_CODEC_M4A;
    mock_stream_info.sample_rate = 44100U;
    mock_stream_info.source_sample_rate = 44100U;
    mock_stream_info.channels = 1U;
    mock_stream_info.bits_per_sample = 16U;
    mock_stream_info.bitrate_bps = 705600U;
    mock_stream_info.duration_ms = 69U;
    mock_stream_info.seekable = true;
}

static void build_seekable_ape_fixture(uint32_t start_frame)
{
    /* 2x1152 + final 500 blocks = 2804 samples (exercises partial final block in ape_finish) */
    uint32_t f;
    size_t p = 0U;
    memset(file_data, 0, sizeof file_data);
    memcpy(file_data + p, "SYAC", 4U);
    put_le16_pt(file_data + p + 4U, 3990U);
    put_le16_pt(file_data + p + 6U, 1000U);
    put_le16_pt(file_data + p + 8U, 2U);
    put_le16_pt(file_data + p + 10U, 16U);
    put_le32_pt(file_data + p + 12U, 44100U);
    put_le32_pt(file_data + p + 16U, 700000U);
    p += 20U;
    for (f = start_frame; f < 3U; ++f) {
        uint32_t nblocks = (f == 2U) ? 500U : 1152U;
        memcpy(file_data + p, "SYAP", 4U);
        put_le32_pt(file_data + p + 4U, nblocks);
        put_le32_pt(file_data + p + 8U, 8U);
        put_le32_pt(file_data + p + 12U, 0U);
        put_le32_pt(file_data + p + 16U, 0x80000000U);
        put_le32_pt(file_data + p + 20U, 3U); /* STEREO_SILENCE */
        p += 24U;
    }
    file_length = p;
    memset(&mock_stream_info, 0, sizeof mock_stream_info);
    mock_stream_info.codec = TRACK_CODEC_APE;
    mock_stream_info.sample_rate = 44100U;
    mock_stream_info.source_sample_rate = 44100U;
    mock_stream_info.channels = 2U;
    mock_stream_info.bits_per_sample = 16U;
    mock_stream_info.bitrate_bps = 700000U;
    mock_stream_info.duration_ms = 63U;
    mock_stream_info.seekable = true;
}

static void build_aiff_fixture(void)
{
    /* 200 frames of 48 kHz mono 16-bit AIFF (exercises audio_decoder_finish partial final block) */
    size_t p = 0U;
    uint32_t i;
    uint32_t ssnd_size = 8U + 200U * 2U;
    uint32_t form_size = 4U + 8U + 18U + 8U + ssnd_size;
    memset(file_data, 0, sizeof file_data);
    memcpy(file_data + p, "FORM", 4U); p += 4U;
    file_data[p++] = (uint8_t)(form_size >> 24);
    file_data[p++] = (uint8_t)(form_size >> 16);
    file_data[p++] = (uint8_t)(form_size >> 8);
    file_data[p++] = (uint8_t)(form_size & 0xFFU);
    memcpy(file_data + p, "AIFFCOMM", 8U); p += 8U;
    file_data[p + 3U] = 18U; p += 4U;
    file_data[p + 1U] = 1U; p += 2U; /* 1 ch */
    file_data[p + 3U] = 200U; p += 4U; /* 200 frames */
    file_data[p + 1U] = 16U; p += 2U; /* 16-bit */
    file_data[p++] = 0x40U; file_data[p++] = 0x0EU;
    file_data[p++] = 0xBBU; file_data[p++] = 0x80U;
    p += 6U;
    memcpy(file_data + p, "SSND", 4U); p += 4U;
    file_data[p++] = (uint8_t)(ssnd_size >> 24);
    file_data[p++] = (uint8_t)(ssnd_size >> 16);
    file_data[p++] = (uint8_t)(ssnd_size >> 8);
    file_data[p++] = (uint8_t)(ssnd_size & 0xFFU);
    p += 8U; /* offset=0, blockSize=0 */
    for (i = 0U; i < 200U; ++i) {
        file_data[p++] = 0x20U;
        file_data[p++] = 0x00U;
    }
    file_length = p;
    memset(&mock_stream_info, 0, sizeof mock_stream_info);
    mock_stream_info.codec = TRACK_CODEC_AIFF;
    mock_stream_info.sample_rate = 48000U;
    mock_stream_info.source_sample_rate = 48000U;
    mock_stream_info.channels = 1U;
    mock_stream_info.bits_per_sample = 16U;
    mock_stream_info.duration_ms = 4U;
    mock_stream_info.seekable = false;
}

static void build_wav24_fixture(void)
{
    /* 200 frames of 44.1 kHz mono 24-bit PCM WAV via wav_ext_stream */
    size_t p = 0U;
    uint32_t i;
    uint32_t data_bytes = 200U * 3U;
    uint32_t riff_size = 36U + data_bytes;
    memset(file_data, 0, sizeof file_data);
    memcpy(file_data + p, "RIFF", 4U); p += 4U;
    file_data[p++] = (uint8_t)(riff_size & 0xFFU);
    file_data[p++] = (uint8_t)(riff_size >> 8);
    file_data[p++] = (uint8_t)(riff_size >> 16);
    file_data[p++] = (uint8_t)(riff_size >> 24);
    memcpy(file_data + p, "WAVEfmt ", 8U); p += 8U;
    file_data[p] = 16U; p += 4U;
    write_le16(file_data + p, 1U); p += 2U; /* PCM */
    write_le16(file_data + p, 1U); p += 2U; /* mono */
    file_data[p++] = 0x44U; file_data[p++] = 0xACU; file_data[p++] = 0U; file_data[p++] = 0U;
    file_data[p++] = 0xCCU; file_data[p++] = 0x04U; file_data[p++] = 0x02U; file_data[p++] = 0U;
    write_le16(file_data + p, 3U); p += 2U; /* block_align = 3 */
    write_le16(file_data + p, 24U); p += 2U; /* 24-bit */
    memcpy(file_data + p, "data", 4U); p += 4U;
    file_data[p++] = (uint8_t)(data_bytes & 0xFFU);
    file_data[p++] = (uint8_t)(data_bytes >> 8);
    file_data[p++] = (uint8_t)(data_bytes >> 16);
    file_data[p++] = (uint8_t)(data_bytes >> 24);
    for (i = 0U; i < 200U; ++i) {
        file_data[p++] = 0x00U;
        file_data[p++] = 0x34U;
        file_data[p++] = 0x12U;
    }
    file_length = p;
    memset(&mock_stream_info, 0, sizeof mock_stream_info);
    mock_stream_info.codec = TRACK_CODEC_WAV_EXT;
    mock_stream_info.sample_rate = 44100U;
    mock_stream_info.source_sample_rate = 44100U;
    mock_stream_info.channels = 1U;
    mock_stream_info.bits_per_sample = 24U;
    mock_stream_info.duration_ms = 4U;
    mock_stream_info.seekable = false;
}

static bool spectrum_all_zero(const SpectrumSnapshot *spec)
{
    size_t i;
    if (spec->vu_left != 0U || spec->vu_right != 0U) {
        return false;
    }
    for (i = 0U; i < SPECTRUM_BANDS; ++i) {
        if (spec->bands[i] != 0U) {
            return false;
        }
    }
    return true;
}

static bool spectrum_has_signal(const SpectrumSnapshot *spec)
{
    size_t i;
    uint8_t max_band = 0U;
    for (i = 0U; i < SPECTRUM_BANDS; ++i) {
        if (spec->bands[i] > max_band) {
            max_band = spec->bands[i];
        }
    }
    return spec->vu_left > 70U && spec->vu_right > 70U &&
           max_band > 70U && spec->sequence > 0U;
}

static void pump_dma(void)
{
    uint8_t half;
    assert(audio_running);
    if (hardware_failure) {
        dma_progress.error_flags = AUDIO_OUT_ERROR_IO;
        audio_running = false;
        in_isr = true;
        notify(notify_context);
        in_isr = false;
        return;
    }
    dma_progress.sequence++;
    ticks += 26;
    dma_progress.active_half = (uint8_t)(dma_progress.sequence & 1U);
    dma_progress.remaining_frames = PLAYER_PCM_FRAMES;
    if (dma_progress.sequence - committed > 1) {
        dma_progress.error_flags = AUDIO_OUT_ERROR_LATE;
        audio_running = false;
    } else {
        half = (uint8_t)((dma_progress.sequence - 1U) & 1U);
        if (halves[half] != 0) {
            assert(played_count < sizeof played / sizeof played[0]);
            played[played_count++] = (uint32_t)halves[half];
        }
    }
    in_isr = true;
    notify(notify_context);
    in_isr = false;
}

OsResult os_mutex_init(OsMutex *mutex, OsMutexType type)
{
    memset(mutex, 0, sizeof *mutex);
    mutex->type = type;
    return OS_SUCCESS;
}

uint32_t os_time_ms(void)
{
    return ticks;
}

static bool ready(const ScriptTask *task);

static void sd_rw_pump_step(void)
{
    unsigned int index;
    ticks += 1U;
    if (ready(&tasks[0])) {
        current_task = 0;
        SwitchToFiber(tasks[0].fiber);
    } else if (ready(&tasks[1])) {
        current_task = 1;
        SwitchToFiber(tasks[1].fiber);
    } else if (audio_running) {
        current_task = -1;
        pump_dma();
    } else {
        for (index = 0; index < 2; ++index) {
            if (tasks[index].timeout != OS_WAIT_FOREVER) {
                tasks[index].expired = true;
            }
        }
    }
    current_task = -1;
}

void os_delay_ms(uint32_t delay)
{
    OsEventFlags timer;
    uint32_t matched;
    if (current_task == -1 && sd_rw_pumping && delay == 1U) {
        assert(!mutex_locked && !in_isr);
        delay_1ms_calls++;
        sd_rw_pump_step();
        return;
    }
    assert(current_task >= 0 && current_task < 2 && !mutex_locked && !in_isr);
    if (delay == 1U) {
        delay_1ms_calls++;
    }
    assert(os_event_init(&timer, 0) == OS_SUCCESS);
    assert(os_event_wait(&timer, 1U, OS_EVENT_ANY, true, delay, &matched) == OS_TIMEOUT);
}

OsResult os_mutex_lock(OsMutex *mutex, uint32_t timeout)
{
    (void)mutex;
    (void)timeout;
    assert(!mutex_locked && !in_isr);
    mutex_locked = true;
    return OS_SUCCESS;
}

OsResult os_mutex_unlock(OsMutex *mutex)
{
    (void)mutex;
    assert(mutex_locked);
    mutex_locked = false;
    return OS_SUCCESS;
}

OsResult os_event_init(OsEventFlags *events, uint32_t initial)
{
    memset(events, 0, sizeof *events);
    events->bits = initial;
    return OS_SUCCESS;
}

OsResult os_event_set(OsEventFlags *events, uint32_t mask)
{
    assert(!in_isr && !mutex_locked && mask != 0);
    events->bits |= mask;
    if (current_task == 1 && tasks[0].waiting &&
        (tasks[0].events->bits & tasks[0].mask) != 0) {
        SwitchToFiber(scheduler);
    }
    return OS_SUCCESS;
}

OsResult os_event_set_from_isr(OsEventFlags *events, uint32_t mask)
{
    assert(in_isr && mask != 0);
    if (notification_failure) {
        return OS_INVALID;
    }
    events->bits |= mask;
    return OS_SUCCESS;
}

OsResult os_event_wait(OsEventFlags *events, uint32_t mask, OsEventMode mode,
                       bool clear, uint32_t timeout, uint32_t *matched)
{
    ScriptTask *task;
    assert(current_task >= 0 && current_task < 2 && !mutex_locked && !in_isr);
    assert(mode == OS_EVENT_ANY && mask != 0);
    task = &tasks[current_task];
    for (;;) {
        *matched = events->bits & mask;
        if (*matched != 0) {
            if (clear) {
                events->bits &= ~*matched;
            }
            task->waiting = false;
            return OS_SUCCESS;
        }
        if (task->expired) {
            task->expired = false;
            task->waiting = false;
            return OS_TIMEOUT;
        }
        task->events = events;
        task->mask = mask;
        task->timeout = timeout;
        task->waiting = true;
        SwitchToFiber(scheduler);
    }
}

void board_led_set(bool on)
{
    led = on;
}

void board_fail_stop(uint32_t error)
{
    fprintf(stderr, "Unexpected fatal OS failure: %u\n", (unsigned int)error);
    abort();
}

TrackReadResult track_unmount(void)
{
    assert(current_task == 1 && !mutex_locked && !opened);
    assert(scan_sequence_count < sizeof scan_sequence / sizeof scan_sequence[0]);
    scan_sequence[scan_sequence_count++] = SCAN_STEP_UNMOUNT;
    return TRACK_OK;
}

void sd_diskio_reset(void)
{
    assert(current_task == 1 && !mutex_locked && !opened);
    assert(scan_sequence_count < sizeof scan_sequence / sizeof scan_sequence[0]);
    scan_sequence[scan_sequence_count++] = SCAN_STEP_SD_RESET;
    sd_fault_latched = false;
}

bool sd_diskio_media_info(uint32_t *block_count, uint16_t *block_bytes)
{
    assert(current_task == 1 && !mutex_locked && !opened);
    assert(block_count != NULL && block_bytes != NULL);
    sd_media_info_calls++;
    if (card_missing || sd_fault_latched) {
        return false;
    }
    *block_count = 32768U;
    *block_bytes = USB_MSC_SECTOR_BYTES;
    return true;
}

bool sd_diskio_read_blocks(uint32_t lba, uint32_t count, uint8_t *dst)
{
    assert(current_task == 1 && !mutex_locked && !opened && !in_isr);
    assert(mock_usb_status.active && dst != NULL && count > 0U);
    assert(lba < 16U && count <= 16U - lba);
    memcpy(dst, mock_sd_sectors + lba * USB_MSC_SECTOR_BYTES,
           count * USB_MSC_SECTOR_BYTES);
    sd_read_calls++;
    return true;
}

bool sd_diskio_write_blocks(uint32_t lba, uint32_t count, const uint8_t *src)
{
    assert(current_task == 1 && !mutex_locked && !opened && !in_isr);
    assert(mock_usb_status.active && src != NULL && count > 0U);
    assert(lba < 16U && count <= 16U - lba);
    memcpy(mock_sd_sectors + lba * USB_MSC_SECTOR_BYTES, src,
           count * USB_MSC_SECTOR_BYTES);
    sd_write_calls++;
    return true;
}

bool usb_msc_device_start(uint32_t block_count, bool media_present,
                          UsbMscNotify callback, void *context)
{
    assert(current_task == 1 && !mutex_locked && !opened && callback != NULL);
    assert(!mock_usb_status.active && sd_media_info_calls > 0U);
    memset(&mock_usb_status, 0, sizeof mock_usb_status);
    mock_usb_status.active = true;
    mock_usb_status.configured = true;
    mock_usb_status.media_present = media_present;
    mock_usb_status.block_count = block_count;
    usb_notify = callback;
    usb_notify_context = context;
    mock_usb_pending_op = USB_BOT_DISK_NONE;
    mock_usb_io_in_flight = false;
    usb_starts++;
    return true;
}

void usb_msc_device_stop(void)
{
    assert(current_task == 1 && !mutex_locked && !opened);
    assert(mock_usb_status.active && !mock_usb_io_in_flight);
    mock_usb_status.active = false;
    mock_usb_status.configured = false;
    mock_usb_pending_op = USB_BOT_DISK_NONE;
    usb_notify = NULL;
    usb_notify_context = NULL;
    usb_stops++;
}

bool usb_msc_device_pending_io(UsbBotDiskOp *op, uint32_t *lba,
                               uint32_t *sectors, uint8_t **buffer)
{
    assert(current_task == 1 && !mutex_locked && !in_isr);
    if (!mock_usb_status.active || mock_usb_io_in_flight ||
        mock_usb_pending_op == USB_BOT_DISK_NONE) {
        return false;
    }
    *op = mock_usb_pending_op;
    *lba = mock_usb_pending_lba;
    *sectors = mock_usb_pending_sectors;
    *buffer = mock_usb_io_buf;
    mock_usb_io_in_flight = true;
    return true;
}

void usb_msc_device_complete_io(bool ok)
{
    assert(current_task == 1 && !mutex_locked && !in_isr);
    assert(mock_usb_status.active && mock_usb_io_in_flight && ok);
    if (mock_usb_pending_op == USB_BOT_DISK_READ) {
        mock_usb_status.read_sectors += mock_usb_pending_sectors;
    } else if (mock_usb_pending_op == USB_BOT_DISK_WRITE) {
        mock_usb_status.write_sectors += mock_usb_pending_sectors;
    }
    mock_usb_pending_op = USB_BOT_DISK_NONE;
    mock_usb_io_in_flight = false;
    usb_complete_ok_calls++;
}

void usb_msc_device_get_status(UsbMscStatus *status)
{
    assert(status != NULL && !mutex_locked);
    *status = mock_usb_status;
}

static void fill_stereo_square_pcm(int16_t *dst, uint32_t frames,
                                   uint32_t rate, uint32_t tone_hz)
{
    uint32_t i;
    for (i = 0U; i < frames; ++i) {
        uint32_t phase = (uint32_t)((((uint64_t)i * (uint64_t)tone_hz) << 16) /
                                    (uint64_t)rate) & 0xFFFFU;
        int16_t val = (phase < 0x8000U) ? (int16_t)20000 : (int16_t)-20000;
        dst[(size_t)i * 2U] = val;
        dst[(size_t)i * 2U + 1U] = val;
    }
}

static void build_net_mp3_stream_payload(void)
{
    size_t pos = 0U;
    size_t i;
    /* 120 bytes of mid-frame junk (no false sync that would call mp3_reset). */
    for (i = 0U; i < 120U; ++i) {
        net_stream_payload[pos++] = (uint8_t)(0x55U + (i & 0x0FU));
    }
#ifdef PLAYER_USE_HELIX
    {
        uint8_t frame[512];
        size_t fbytes = mp3_fixture(frame, sizeof frame, 44100U, 2U, 128U, true, 0U);
        assert(fbytes == 417U);
        while (pos + fbytes <= sizeof net_stream_payload) {
            memcpy(net_stream_payload + pos, frame, fbytes);
            pos += fbytes;
        }
    }
#else
    /* 120B garbage + valid 417-byte sync frames filling 16 KiB (matching real Helix). */
    while (pos + 417U <= sizeof net_stream_payload) {
        size_t start = pos;
        net_stream_payload[pos++] = 0xFFU;
        net_stream_payload[pos++] = 0xFBU;
        net_stream_payload[pos++] = 0x90U;
        net_stream_payload[pos++] = 0x64U;
        memset(net_stream_payload + pos, 0x00U, 413U);
        pos = start + 417U;
    }
#endif
    net_stream_payload_len = pos;
}

static void build_net_mp3_big_junk_payload(size_t junk_bytes)
{
    size_t pos = 0U;
    assert(junk_bytes <= sizeof net_big_payload);
    memset(net_big_payload, 0x55U, junk_bytes);
    pos = junk_bytes;
#ifdef PLAYER_USE_HELIX
    {
        uint8_t frame[512];
        size_t fbytes = mp3_fixture(frame, sizeof frame, 44100U, 2U, 128U, true, 0U);
        assert(fbytes == 417U);
        while (pos + fbytes <= sizeof net_big_payload) {
            memcpy(net_big_payload + pos, frame, fbytes);
            pos += fbytes;
        }
    }
#else
    while (pos + 417U <= sizeof net_big_payload) {
        size_t start = pos;
        net_big_payload[pos++] = 0xFFU;
        net_big_payload[pos++] = 0xFBU;
        net_big_payload[pos++] = 0x90U;
        net_big_payload[pos++] = 0x64U;
        memset(net_big_payload + pos, 0x00U, 413U);
        pos = start + 417U;
    }
#endif
    net_big_payload_len = pos;
    net_big_push_offset = 0U;
}

static void build_net_wav_mono16k_payload(void)
{
    size_t frames = 4096U;
    uint32_t i;
    assert(frames * 2U <= sizeof net_big_payload);
    for (i = 0U; i < frames; ++i) {
        uint32_t phase = (uint32_t)((((uint64_t)i * 1000ULL) << 16) / 16000ULL) & 0xFFFFU;
        int16_t val = (phase < 0x8000U) ? (int16_t)20000 : (int16_t)-20000;
        write_le16(net_big_payload + (size_t)i * 2U, val);
    }
    net_big_payload_len = frames * 2U;
    net_big_push_offset = 0U;
}

static void build_net_wav_stream_payload(void)
{
    size_t frames = sizeof net_stream_payload / 4U;
    int16_t pcm_buf[256 * 2];
    size_t done = 0U;
    while (done < frames) {
        uint32_t take = (frames - done > 256U) ? 256U : (uint32_t)(frames - done);
        uint32_t i;
        fill_stereo_square_pcm(pcm_buf, take, 44100U, 1000U);
        for (i = 0U; i < take; ++i) {
            write_le16(net_stream_payload + (done + i) * 4U, pcm_buf[i * 2U]);
            write_le16(net_stream_payload + (done + i) * 4U + 2U, pcm_buf[i * 2U + 1U]);
        }
        done += take;
    }
    net_stream_payload_len = frames * 4U;
}

TrackReadResult track_open(const char *path)
{
    track_open_calls++;
    assert(current_task == 1 && !mutex_locked && path != NULL && path[0] != '\0');
    if (control_scenario < 22 && strcmp(path, "unsupported.wav") != 0) {
        assert(strcmp(path, "demo.mp3") == 0);
    }
    strcpy_s(opened_path, sizeof opened_path, path);
    if (fail_open) {
        track_error = 4;
        return TRACK_NOT_FOUND;
    }
    if (sd_fault_latched) {
        opened = true; /* Simulate f_open succeeding and header f_read hitting FR_DISK_ERR. */
        track_error = 1;
        return TRACK_IO_ERROR;
    }
    if (bad_tag) {
        track_error = 3;
        return TRACK_BAD_TAG;
    }
    if (strcmp(path, "tone22k.wav") == 0) {
        build_wav_pcm(22050U, 1U, 3000U, 1000U);
    } else if (strcmp(path, "short200.wav") == 0) {
        build_wav_pcm(48000U, 2U, 200U, 1000U);
    } else if (strcmp(path, "stereo48k.wav") == 0) {
        build_wav_pcm(48000U, 2U, 3500U, 8000U);
    } else if (strcmp(path, "test.flac") == 0) {
        build_flac_fixture();
    } else if (strcmp(path, "seek.flac") == 0) {
        build_seekable_flac_fixture();
    } else if (strcmp(path, "seek.m4a") == 0) {
        build_seekable_m4a_fixture(0U);
    } else if (strcmp(path, "seek.ape") == 0) {
        build_seekable_ape_fixture(0U);
    } else if (strcmp(path, "test.aiff") == 0) {
        build_aiff_fixture();
    } else if (strcmp(path, "pcm24.wav") == 0) {
        build_wav24_fixture();
    } else if (strcmp(path, "unsupported.wav") == 0) {
        file_length = 64U;
        memset(&mock_stream_info, 0, sizeof mock_stream_info);
        mock_stream_info.codec = TRACK_CODEC_UNSUPPORTED;
    } else if (strcmp(path, "added_over_usb.mp3") == 0) {
        memset(&mock_stream_info, 0, sizeof mock_stream_info);
        mock_stream_info.codec = TRACK_CODEC_MP3;
        mock_stream_info.sample_rate = 44100U;
        mock_stream_info.source_sample_rate = 44100U;
        mock_stream_info.duration_ms = 6000U;
        mock_stream_info.seekable = true;
    } else if (strcmp(path, "demo32k.mp3") == 0) {
        memset(&mock_stream_info, 0, sizeof mock_stream_info);
        mock_stream_info.codec = TRACK_CODEC_MP3;
        mock_stream_info.sample_rate = 32000U;
#ifdef PLAYER_USE_HELIX
        {
            size_t f;
            size_t bytes = mp3_fixture(file_data, sizeof file_data, 32000U, 2U, 128U, true, 0U);
            assert(bytes == 576U);
            for (f = 1U; f < 4U; ++f) {
                memcpy(file_data + f * bytes, file_data, bytes);
            }
            file_length = 4U * bytes;
            mock_stream_info.source_sample_rate = 32000U;
        }
#else
        file_length = 12U;
        mock_stream_info.source_sample_rate = 16000U;
#endif
        mock_stream_info.channels = 2U;
        mock_stream_info.bitrate_bps = 128000U;
        mock_stream_info.duration_ms = 144U;
        mock_stream_info.seekable = true;
    }
    file_position = 0;
    track_started_this_play = false;
    prestart_seek_this_play = 0U;
    opened = true;
    return TRACK_OK;
}

TrackReadResult track_read(uint8_t *destination, size_t capacity, size_t *count)
{
    size_t take = file_length - file_position;
    assert(current_task == 1 && opened && !mutex_locked);
    *count = 0;
    if ((fail_read_after_start && starts != 0 && dma_progress.sequence >= 1) ||
        (fail_read_during_init && during_audio_init)) {
        reader_failed = true;
        refills_at_failure = refills;
        track_error = 1;
        return TRACK_IO_ERROR;
    }
    if (take > capacity) {
        take = capacity;
    }
    if (take > read_chunk) {
        take = read_chunk;
    }
    if (take == 0) {
        return TRACK_EOF;
    }
    memcpy(destination, file_data + file_position, take);
    file_position += take;
    *count = take;
    return TRACK_OK;
}

void track_get_stream_info(TrackStreamInfo *info)
{
    assert(current_task == 1 && opened && !mutex_locked && info != NULL);
    memset(info, 0, sizeof *info);
    if (strcmp(opened_path, "demo.mp3") != 0) {
        *info = mock_stream_info;
        return;
    }
    if (file_length != 0 && !force_unseekable) {
        info->codec = TRACK_CODEC_MP3;
        info->sample_rate = 44100U;
        info->source_sample_rate = 44100U;
        info->duration_ms = 6000U;
        info->seekable = true;
    }
}

TrackReadResult track_seek_ms(uint32_t target_ms, uint32_t *landed_ms)
{
    uint32_t duration_ms = (strcmp(opened_path, "demo.mp3") != 0) ?
                           mock_stream_info.duration_ms : 6000U;
    uint32_t clamped = target_ms > duration_ms ? duration_ms : target_ms;
    assert(current_task == 1 && opened && !mutex_locked && landed_ms != NULL);
    assert(file_length != 0 && !force_unseekable);
    seek_calls++;
    last_seek_target_ms = target_ms;
    if (!track_started_this_play) {
        assert(!audio_running && !audio_paused);
        prestart_seek_calls++;
        prestart_seek_this_play++;
    }
    if (strcmp(opened_path, "demo.mp3") != 0 &&
        mock_stream_info.codec == TRACK_CODEC_WAV) {
        uint64_t total_frames = file_length / mock_stream_info.block_align;
        uint64_t target_frame = (target_ms >= duration_ms) ? total_frames :
            ((uint64_t)clamped * (uint64_t)mock_stream_info.source_sample_rate) / 1000ULL;
        if (target_frame > total_frames) {
            target_frame = total_frames;
        }
        file_position = (size_t)(target_frame * (uint64_t)mock_stream_info.block_align);
        *landed_ms = (uint32_t)((target_frame * 1000ULL) /
                                (uint64_t)mock_stream_info.source_sample_rate);
    } else if (strcmp(opened_path, "demo.mp3") != 0 &&
               mock_stream_info.codec == TRACK_CODEC_FLAC) {
        size_t first_frame = 42U;
        size_t frame_bytes = file_length > first_frame ? (file_length - first_frame) : 0U;
        size_t rel = (size_t)(((uint64_t)clamped * frame_bytes) / duration_ms);
        if (clamped > 0U && clamped < duration_ms && rel + 3U < frame_bytes) {
            rel += 3U; /* intentionally land mid-frame to exercise FLAC resync */
        }
        file_position = first_frame + rel;
        *landed_ms = clamped;
    } else if (strcmp(opened_path, "demo.mp3") != 0 &&
               mock_stream_info.codec == TRACK_CODEC_M4A) {
        uint32_t pkt_idx = clamped / 26U;
        if (pkt_idx > 2U) {
            pkt_idx = 2U;
        }
        build_seekable_m4a_fixture(pkt_idx);
        file_position = 0U;
        *landed_ms = pkt_idx * 26U;
    } else if (strcmp(opened_path, "demo.mp3") != 0 &&
               mock_stream_info.codec == TRACK_CODEC_APE) {
        uint32_t frame_idx = clamped / 26U;
        if (frame_idx > 2U) {
            frame_idx = 2U;
        }
        build_seekable_ape_fixture(frame_idx);
        file_position = 0U;
        *landed_ms = frame_idx * 26U;
    } else {
        file_position = (size_t)(((uint64_t)clamped * file_length) / duration_ms);
        *landed_ms = clamped;
    }
    return TRACK_OK;
}

TrackReadResult track_close(void)
{
    assert(current_task == 1 && !mutex_locked);
    opened = false;
    return TRACK_OK;
}

uint32_t track_last_error(void)
{
    return track_error;
}

LibraryStatus library_scan(LibraryIndex *index, const char *root,
                           void (*yield)(void *), void *context)
{
    assert(current_task == 1 && strcmp(root, "0:") == 0 && !mutex_locked);
    assert(scan_sequence_count < sizeof scan_sequence / sizeof scan_sequence[0]);
    scan_sequence[scan_sequence_count++] = SCAN_STEP_LIBRARY_SCAN;
    memset(index, 0, sizeof *index);
    if (sd_fault_latched || card_missing) {
        sd_fault_latched = true;
        index->status = LIBRARY_ERROR;
        index->error = 3U;
        return index->status;
    }
    if (control_scenario == 9) {
        static const char *const seeded[3] = {
            "0:/Jazz/Blue.mp3",
            "0:/Rock/Song.flac",
            "0:/root.m4a"
        };
        uint32_t step;
        assert(yield != NULL);
        for (step = 1U; step <= 33U; ++step) {
            PlayerLibrary snapshot;
            PlaylistFolderEntry subs[4];
            uint16_t direct[4];
            uint32_t counts[AUDIO_FORMAT_COUNT];
            uint32_t total_subs = 99U;
            uint32_t direct_count = 99U;
            assert(library_append_path(index, step <= 3U ? seeded[step - 1U] : ""));
            player_get_library(&snapshot);
            assert(snapshot.status == LIBRARY_SCANNING && snapshot.count == step - 1U);
            assert(player_scan_library() == PLAYER_CONTROL_BUSY);
            assert(player_request(PLAYER_COMMAND_USB_MSC, NULL, 1U) == PLAYER_CONTROL_BUSY);
            assert(player_playlist_count() == 0U);
            assert(player_find_track_by_hash(playlist_path_hash("0:/Jazz/Blue.mp3")) == -1);
            player_library_format_counts(counts);
            assert(counts[AUDIO_FORMAT_MP3] == 0U && counts[AUDIO_FORMAT_FLAC] == 0U);
            player_list_folder("0:", &total_subs, 0U, subs, 4U, direct, &direct_count, 4U);
            assert(total_subs == 0U && direct_count == 0U);
            yield(context);
            player_get_library(&snapshot);
            assert(snapshot.status == LIBRARY_SCANNING && snapshot.count == step);
        }
        index->status = LIBRARY_READY;
        return index->status;
    }
    index->status = LIBRARY_READY;
    assert(library_append_path(index, "demo.mp3"));
    if (usb_added_track) {
        assert(library_append_path(index, "added_over_usb.mp3"));
    }
    if (yield != NULL) {
        yield(context);
    }
    return index->status;
}

void playlist_scan(PlaylistCatalog *catalog, const LibraryIndex *library,
                   const char *root, void (*yield)(void *), void *context)
{
    PlaylistInfo info;
    uint16_t tracks[4];
    (void)yield;
    (void)context;
    assert(current_task == 1 && catalog != NULL && library != NULL &&
           strcmp(root, "0:") == 0 && !mutex_locked);
    assert(library->status == LIBRARY_READY || library->status == LIBRARY_LIMIT);
    playlist_scans++;
    memset(catalog, 0, sizeof *catalog);
    if (library->status == LIBRARY_READY && library->count > 0U) {
        catalog->count = 1U;
        catalog->entry_count = 1U;
        memcpy(catalog->items[0].name, "Chill", 6U);
        catalog->items[0].path_hash = playlist_path_hash("0:/Chill.m3u8");
        catalog->items[0].start = 0U;
        catalog->items[0].count = 1U;
        catalog->entries[0] = 0U;
    }
    assert(player_playlist_count() == 0U);
    assert(!player_playlist_info(0U, &info));
    assert(player_playlist_tracks(0U, tracks, 4U) == 0U);
}

bool metadata_load_ex(const char *path, TrackMetadata *metadata,
                      MetadataYield yield, void *context)
{
    assert(current_task == 1 && path != NULL && !mutex_locked);
    metadata_calls++;
    if (audio_running) {
        metadata_saw_audio_running = true;
    }
    if (control_scenario == 8 && metadata_calls == 1) {
        metadata_waiting = true;
        os_delay_ms(10001U);
        metadata_waiting = false;
    }
    memset(metadata, 0, sizeof *metadata);
    metadata->lyrics_result = LYRICS_EMPTY;
    if ((control_scenario == 28 || (control_scenario == 29 && metadata_calls == 1U)) &&
        audio_running) {
        unsigned int slice;
        for (slice = 0U; slice < 16U; ++slice) {
            if (control_scenario == 29 && slice == 3U && !terminal_command_sent) {
                assert(player_request(PLAYER_COMMAND_PLAY, "demo.mp3", 0U) == PLAYER_CONTROL_OK);
                terminal_command_sent = true;
            }
            if (audio_running) {
                pump_dma();
                SwitchToFiber(scheduler);
            }
            if (yield != NULL) {
                metadata_yield_calls++;
                if (!yield(context)) {
                    metadata_aborted_early = true;
                    return false;
                }
            }
            metadata_slices_completed++;
        }
    }
    return true;
}

void metadata_load(const char *path, TrackMetadata *metadata)
{
    (void)metadata_load_ex(path, metadata, NULL, NULL);
}

#ifndef PLAYER_USE_HELIX
Mp3Result mp3_init(void)
{
    assert(current_task == 0 && !mutex_locked);
    return MP3_OK;
}

Mp3Result mp3_reset(void)
{
    frame_number = 0;
    return mp3_init();
}

Mp3Result mp3_decode(uint8_t **input, size_t *left, int16_t *pcm,
                     size_t capacity, Mp3PcmInfo *info)
{
    size_t frame_bytes = (control_scenario == 11 || control_scenario == 19 ||
                          control_scenario == 28 || control_scenario == 29) ? 3072U :
                          (control_scenario == 31 || control_scenario == 33 ||
                           control_scenario == 34 || control_scenario == 35) ? 417U : 4U;
    size_t index;
    assert(current_task == 0 && !mutex_locked && capacity >= 2304);
    memset(info, 0, sizeof *info);
    if (*left < frame_bytes) {
        return MP3_NEED_INPUT;
    }
    if (fail_decode) {
        return MP3_CORRUPT;
    }
    if (skip_dma_during_decode && audio_running && !injected) {
        injected = true;
        pump_dma();
    }
    if ((control_scenario == 31 || control_scenario == 33 ||
         control_scenario == 34 || control_scenario == 35) && (*input)[0] != 0xFFU) {
        net_mp3_resync_calls++;
        return MP3_UNSUPPORTED;
    }
    if ((control_scenario == 31 || control_scenario == 33 ||
         control_scenario == 34 || control_scenario == 35) &&
        ((*input)[1] != 0xFBU || (*input)[2] != 0x90U || (*input)[3] != 0x64U)) {
        net_mp3_resync_calls++;
        return MP3_CORRUPT;
    }
    *input += frame_bytes;
    *left -= frame_bytes;
    frame_number++;
    if (strcmp(opened_path, "demo32k.mp3") == 0) {
        for (index = 0; index < PLAYER_PCM_FRAMES; ++index) {
            uint32_t phase = (uint32_t)((((uint64_t)index * 1000ULL) << 16) / 32000ULL) & 0xFFFFU;
            int16_t val = (phase < 0x8000U) ? (int16_t)20000 : (int16_t)-20000;
            pcm[index * 2U + 0U] = val;
            pcm[index * 2U + 1U] = val;
        }
        info->frames = 1152;
        info->sample_rate = 32000U;
        info->source_sample_rate = 16000U;
        info->input_channels = 2;
        info->bitrate = 64000U;
        return MP3_FRAME_READY;
    }
    for (index = 0; index < 2304; ++index) {
        pcm[index] = (int16_t)frame_number;
    }
    info->frames = 1152;
    info->sample_rate = 44100;
    info->source_sample_rate = 44100;
    info->input_channels = 2;
    info->bitrate = frame_number == 2 ? 160000U : 128000U;
    return MP3_FRAME_READY;
}

int mp3_last_error(void)
{
    return -6;
}
#endif

static int16_t block_label(const int16_t *pcm)
{
    size_t index;
    if (control_scenario == 22 || control_scenario == 23 || control_scenario == 25 ||
        control_scenario == 26 || control_scenario == 27 ||
        control_scenario >= 30 && control_scenario <= 35) {
        for (index = 0; index < 2304; ++index) {
            if (pcm[index] != 0) {
                return 1;
            }
        }
        return 0;
    }
    for (index = 1; index < 2304; ++index) {
        assert(pcm[index] == pcm[0]);
    }
    return pcm[0];
}

AudioOutResult audio_out_init(uint32_t rate, AudioOutNotify callback, void *context)
{
    assert(!mutex_locked && callback != NULL);
    if (control_scenario == 22 || control_scenario == 23 || control_scenario == 25 ||
        control_scenario == 26 || control_scenario == 27 ||
        control_scenario >= 30 && control_scenario <= 35) {
        assert(rate == 32000U || rate == 44100U || rate == 48000U);
    } else {
        assert(rate == 44100U);
    }
    last_init_rate = rate;
    audio_inits++;
    notify = callback;
    notify_context = context;
    memset(&dma_progress, 0, sizeof dma_progress);
    committed = 0;
    if (fail_read_during_init) {
        during_audio_init = true;
        os_delay_ms(50U);
        during_audio_init = false;
    }
    return AUDIO_OUT_OK;
}

AudioOutResult audio_out_prime(const int16_t *first, const int16_t *second, size_t frames)
{
    assert(!mutex_locked && frames == 1152 && !audio_running);
#ifdef PLAYER_USE_HELIX
    if (control_scenario == 22 || control_scenario == 23 || control_scenario == 25 ||
        control_scenario == 26 || control_scenario == 27 ||
        control_scenario >= 30 && control_scenario <= 35) {
        halves[0] = block_label(first);
        halves[1] = block_label(second);
    } else {
        assert(block_label(first) == 0 && block_label(second) == 0);
        halves[0] = 1;
        halves[1] = 2;
    }
#else
    halves[0] = block_label(first);
    halves[1] = block_label(second);
    if (control_scenario == 25) {
        if (strcmp(opened_path, "test.flac") == 0) {
            assert(first[0] == 0x1234 && first[1] == 0x1234 && second[0] == 0x1234);
        } else if (strcmp(opened_path, "test.aiff") == 0) {
            assert(first[0] == 0x2000 && first[1] == 0x2000 && second[0] == 0);
        } else if (strcmp(opened_path, "pcm24.wav") == 0) {
            assert(first[0] == 0x1234 && first[1] == 0x1234 && second[0] == 0);
        }
    } else if (control_scenario == 26) {
        assert(first[0] == 0x1234 && first[1] == 0x1234);
    } else if (control_scenario == 27) {
        if (strcmp(opened_path, "seek.m4a") == 0) {
            assert(first[0] == 0x1234 && first[1] == 0x1234);
        } else if (strcmp(opened_path, "seek.ape") == 0) {
            assert(first[0] == 0 && first[1] == 0);
        }
    } else if (control_scenario != 22 && control_scenario != 23 &&
               control_scenario < 30) {
        if (prestart_seek_this_play == 0U) {
            assert(halves[0] == 1);
            assert(halves[1] == (file_length >= 8 ? 2 : 0));
        } else {
            assert((halves[0] == 0 && halves[1] == 0) ||
                   (halves[0] == 1 && (halves[1] == 0 || halves[1] == 2)));
        }
    }
#endif
    return AUDIO_OUT_OK;
}

AudioOutResult audio_out_reprime(const int16_t *first, const int16_t *second,
                                 size_t frames, bool resume_now)
{
    assert(!mutex_locked && frames == 1152 && first != NULL && second != NULL);
    assert(audio_running || audio_paused);
    reprimes++;
    if ((dma_progress.sequence & 1U) != 0U) {
        dma_progress.sequence++;
    }
    dma_progress.active_half = 0;
    dma_progress.remaining_frames = PLAYER_PCM_FRAMES;
    committed = dma_progress.sequence;
#ifdef PLAYER_USE_HELIX
    (void)block_label(first);
    (void)block_label(second);
    halves[0] = 1;
    halves[1] = 2;
#else
    halves[0] = block_label(first);
    halves[1] = block_label(second);
#endif
    audio_running = resume_now;
    audio_paused = !resume_now;
    return AUDIO_OUT_OK;
}

AudioOutResult audio_out_start(void)
{
    assert(!mutex_locked &&
           (halves[0] == 1 || prestart_seek_this_play > 0U ||
            ((control_scenario == 25 || control_scenario == 26) && halves[0] != 0) ||
            control_scenario == 27 || control_scenario >= 30) &&
           !audio_running);
    if (fail_start) {
        return AUDIO_OUT_HW_ERROR;
    }
    starts++;
    track_started_this_play = true;
    audio_running = true;
    return AUDIO_OUT_OK;
}

AudioOutResult audio_out_pause(void)
{
    assert(audio_running && !mutex_locked);
    audio_running = false;
    audio_paused = true;
    return AUDIO_OUT_OK;
}

AudioOutResult audio_out_resume(void)
{
    assert(audio_paused && !mutex_locked);
    audio_paused = false;
    audio_running = true;
    return AUDIO_OUT_OK;
}

AudioOutResult audio_out_volume(uint32_t value)
{
    assert(current_task == 0 && value <= 100 && !mutex_locked);
    volume = value;
    return AUDIO_OUT_OK;
}

AudioOutResult audio_out_set_eq(AudioEqPreset preset)
{
    assert(current_task == 0 && !mutex_locked &&
           (unsigned int)preset <= (unsigned int)AUDIO_EQ_CUSTOM);
    current_eq = preset;
    eq_calls++;
    return AUDIO_OUT_OK;
}

AudioOutResult audio_out_set_custom_eq(const int8_t bands[AUDIO_EQ_BANDS])
{
    uint32_t i;
    assert(current_task == 0 && !mutex_locked && bands != NULL);
    for (i = 0U; i < AUDIO_EQ_BANDS; ++i) {
        assert(bands[i] >= AUDIO_EQ_MIN_DB && bands[i] <= AUDIO_EQ_MAX_DB);
    }
    return AUDIO_OUT_OK;
}

AudioOutResult audio_out_set_balance(int8_t balance_db)
{
    assert(current_task == 0 && !mutex_locked && balance_db >= -12 && balance_db <= 12);
    return AUDIO_OUT_OK;
}

int8_t audio_out_get_balance(void)
{
    return 0;
}

AudioOutResult audio_out_set_route(AudioOutputRoute route)
{
    assert(current_task == 0 && !mutex_locked &&
           (unsigned int)route <= (unsigned int)AUDIO_ROUTE_BOTH);
    current_route = route;
    route_calls++;
    return AUDIO_OUT_OK;
}

AudioOutResult audio_out_set_mute(bool muted)
{
    assert(current_task == 0 && !mutex_locked);
    current_muted = muted;
    mute_calls++;
    return AUDIO_OUT_OK;
}

AudioEqPreset audio_out_get_eq(void)
{
    return current_eq;
}

AudioOutputRoute audio_out_get_route(void)
{
    return current_route;
}

bool audio_out_is_muted(void)
{
    return current_muted;
}

AudioDmaSnapshot audio_out_progress(void)
{
    return dma_progress;
}

AudioOutResult audio_out_refill(uint32_t sequence, const int16_t *pcm, size_t frames)
{
    uint8_t half = (uint8_t)((sequence - 1U) & 1U);
    assert(!mutex_locked && frames == 1152);
    assert(!reader_failed);
    assert(audio_running && sequence == dma_progress.sequence && sequence - committed == 1);
    assert(half != dma_progress.active_half && dma_progress.error_flags == 0);
    halves[half] = block_label(pcm);
    if (halves[half] == 0) {
        net_zero_blocks++;
    } else {
        net_nonzero_blocks++;
    }
    committed = sequence;
    refills++;
    return AUDIO_OUT_OK;
}

AudioOutResult audio_out_stop(void)
{
    assert(!mutex_locked);
    stops++;
    stop_sequence = dma_progress.sequence;
    audio_running = false;
    audio_paused = false;
    return fail_stop ? AUDIO_OUT_HW_ERROR : AUDIO_OUT_OK;
}

void audio_out_get_diagnostics(AudioOutDiagnostics *out)
{
    memset(out, 0, sizeof *out);
    out->error_flags = dma_progress.error_flags;
    out->completed_frames = dma_progress.sequence * PLAYER_PCM_FRAMES;
}

void sd_diskio_get_diagnostics(SdDiskDiagnostics *out)
{
    memset(out, 0, sizeof *out);
}

static VOID WINAPI run_task(void *context)
{
    ScriptTask *task = context;
    task->entry(NULL);
    assert(!"An application task returned");
}

static bool ready(const ScriptTask *task)
{
    return !task->waiting || task->expired ||
           (task->events->bits & task->mask) != 0;
}

static void execute(void)
{
    unsigned int step;
    unsigned int index;
    uint32_t prev_played = 0;
    uint32_t prev_decoded = 0;
    uint32_t prev_dma_seq = 0;
    uint32_t prev_gen = 0;
    scheduler = ConvertThreadToFiber(NULL);
    assert(scheduler != NULL);
    tasks[0].entry = player_audio_task;
    tasks[1].entry = player_reader_task;
    for (index = 0; index < 2; ++index) {
        tasks[index].fiber = CreateFiber(0, run_task, &tasks[index]);
        assert(tasks[index].fiber != NULL);
    }
    for (step = 0; step < 10000; ++step) {
        PlayerDiagnostics snapshot;
        current_task = -1;
        player_get_diagnostics(&snapshot);
        if (snapshot.generation == prev_gen && snapshot.generation != 0) {
            assert(snapshot.played_frames >= prev_played);
            assert(snapshot.decoded_frames >= prev_decoded);
            assert(snapshot.dma_sequence >= prev_dma_seq);
        }
        prev_gen = snapshot.generation;
        prev_played = snapshot.played_frames;
        prev_decoded = snapshot.decoded_frames;
        prev_dma_seq = snapshot.dma_sequence;
        if (control_scenario == 4 && !replay_requested) {
            PlayerLibrary library;
            PlaylistInfo info;
            uint16_t tracks[4] = {99U, 99U, 99U, 99U};
            char path[64];
            player_get_library(&library);
            if (library.status == LIBRARY_READY) {
                assert(library.count == 1 && player_library_path(0, path, sizeof path));
                assert(playlist_scans == 1U && player_playlist_count() == 1U);
                assert(player_playlist_info(0U, &info) &&
                       strcmp(info.name, "Chill") == 0 &&
                       info.path_hash == playlist_path_hash("0:/Chill.m3u8") &&
                       info.start == 0U && info.count == 1U);
                assert(!player_playlist_info(1U, &info) && !player_playlist_info(0U, NULL));
                assert(player_playlist_tracks(0U, tracks, 4U) == 1U && tracks[0] == 0U);
                assert(player_playlist_tracks(1U, tracks, 4U) == 0U &&
                       player_playlist_tracks(0U, NULL, 0U) == 0U);
                assert(player_find_track_by_hash(playlist_path_hash("demo.mp3")) == 0);
                assert(player_find_track_by_hash(playlist_path_hash("DEMO.MP3")) == 0);
                assert(player_find_track_by_hash(playlist_path_hash("missing.mp3")) == -1);
                assert(player_find_track_by_hash(0ULL) == -1);
                assert(player_request(PLAYER_COMMAND_PLAY, path, 0) == PLAYER_CONTROL_OK);
                replay_requested = true;
            }
        }
        if (control_scenario == 21) {
            PlayerLibrary library;
            PlaylistInfo info;
            PlaylistFolderEntry subs[4];
            uint16_t tracks[4];
            uint32_t total_subs = 99U;
            uint32_t direct_count = 99U;
            player_get_library(&library);
            if (scans_requested == 0 && library.status == LIBRARY_READY) {
                assert(player_playlist_count() == 1U);
                card_missing = true;
                assert(player_scan_library() == PLAYER_CONTROL_OK);
                assert(player_playlist_count() == 0U);
                scans_requested = 1;
            } else if (scans_requested == 1 && library.status == LIBRARY_ERROR && !replay_requested) {
                uint32_t counts[AUDIO_FORMAT_COUNT];
                assert(playlist_scans == 1U && player_playlist_count() == 0U);
                assert(!player_playlist_info(0U, &info));
                assert(player_playlist_tracks(0U, tracks, 4U) == 0U);
                assert(player_find_track_by_hash(playlist_path_hash("demo.mp3")) == -1);
                player_library_format_counts(counts);
                assert(counts[AUDIO_FORMAT_MP3] == 0U && counts[AUDIO_FORMAT_FLAC] == 0U);
                player_list_folder("0:", &total_subs, 0U, subs, 4U, tracks, &direct_count, 4U);
                assert(total_subs == 0U && direct_count == 0U);
                replay_requested = true;
            }
        }
        if (control_scenario == 10) {
            PlayerLibrary library;
            char path[64];
            player_get_library(&library);
            if (snapshot.state == PLAYER_ERROR && scans_requested == 0) {
                assert(player_scan_library() == PLAYER_CONTROL_OK);
                scans_requested = 1;
            } else if (scans_requested == 1 && library.status == LIBRARY_ERROR) {
                assert(snapshot.state == PLAYER_ERROR &&
                       library.error == 3U &&
                       library.generation == 1U);
                assert(playlist_scans == 0U && player_playlist_count() == 0U);
                assert(player_find_track_by_hash(playlist_path_hash("demo.mp3")) == -1);
                card_missing = false;
                fail_open = false;
                assert(player_scan_library() == PLAYER_CONTROL_OK);
                scans_requested = 2;
            } else if (scans_requested == 2 && library.status == LIBRARY_READY && !replay_requested) {
                assert(snapshot.state == PLAYER_ERROR);
                assert(library.count == 1U && library.error == 0U && library.generation == 2U);
                assert(playlist_scans == 1U && player_playlist_count() == 1U);
                assert(player_library_path(0, path, sizeof path));
                assert(player_request(PLAYER_COMMAND_PLAY, path, 0) == PLAYER_CONTROL_OK);
                replay_requested = true;
            }
        }
        if (control_scenario == 8 && snapshot.state == PLAYER_ERROR && !replay_requested) {
            assert(!metadata_waiting);
            assert(player_request(PLAYER_COMMAND_PLAY, "demo.mp3", 0) == PLAYER_CONTROL_OK);
            replay_requested = true;
        }
        if ((control_scenario == 5 || control_scenario == 6) &&
            dma_progress.sequence == 1 && !terminal_command_sent) {
            assert(player_request(control_scenario == 5 ? PLAYER_COMMAND_STOP : PLAYER_COMMAND_PLAY,
                                   control_scenario == 6 ? "demo.mp3" : NULL, 0) == PLAYER_CONTROL_OK);
            terminal_command_sent = true;
        } else if (control_scenario == 5 && snapshot.state == PLAYER_STOPPED &&
                   !snapshot.command_pending && !replay_requested) {
            assert(player_request(PLAYER_COMMAND_PLAY, "demo.mp3", 0) == PLAYER_CONTROL_OK);
            replay_requested = true;
        } else if (control_scenario == 7 && dma_progress.sequence == 1 && !pause_requested) {
            assert(player_request(PLAYER_COMMAND_PAUSE, NULL, 0) == PLAYER_CONTROL_OK);
            pause_requested = true;
        } else if (control_scenario == 7 && snapshot.state == PLAYER_PAUSED && !terminal_command_sent) {
            assert(player_request(PLAYER_COMMAND_STOP, NULL, 0) == PLAYER_CONTROL_OK);
            terminal_command_sent = true;
        }
        if (control_scenario == 1 && dma_progress.sequence == 1 && !pause_requested) {
            assert(player_request(PLAYER_COMMAND_PAUSE, NULL, 0) == PLAYER_CONTROL_OK);
            assert(player_request(PLAYER_COMMAND_STOP, NULL, 0) == PLAYER_CONTROL_BUSY);
            pause_requested = true;
        } else if (control_scenario == 1 && snapshot.state == PLAYER_PAUSED && !resumed) {
            paused_decoded = snapshot.decoded_frames;
            paused_played = snapshot.played_frames;
            ticks += 5000;
            player_get_diagnostics(&snapshot);
            assert(snapshot.decoded_frames == paused_decoded && snapshot.played_frames == paused_played);
            assert(player_request(PLAYER_COMMAND_RESUME, NULL, 0) == PLAYER_CONTROL_OK);
            resumed = true;
        } else if (control_scenario == 2 && snapshot.state == PLAYER_STOPPED &&
                   starts == 1 && !replay_requested) {
            assert(player_request(PLAYER_COMMAND_PLAY, "demo.mp3", 0) == PLAYER_CONTROL_OK);
            replay_requested = true;
        } else if (control_scenario == 3 && audio_running && volume != 67) {
            assert(player_request(PLAYER_COMMAND_VOLUME, NULL, 67) == PLAYER_CONTROL_OK);
        } else if (control_scenario == 12 && snapshot.state == PLAYER_PLAYING &&
                   dma_progress.sequence == 1 && !seek_requested) {
            /* Short 12B file already hit TRACK_EOF in reader; back-to-back seeks coalesce. */
            assert(opened && metadata_calls == 1U);
            assert(snapshot.duration_ms == 6000U && snapshot.seekable);
            assert(player_request(PLAYER_COMMAND_SEEK, NULL, 4000U) == PLAYER_CONTROL_OK);
            assert(player_request(PLAYER_COMMAND_SEEK, NULL, 2000U) == PLAYER_CONTROL_OK);
            seek_requested = true;
        } else if (control_scenario == 15 && snapshot.state == PLAYER_PLAYING &&
                   dma_progress.sequence == 1 && !seek_requested) {
            assert(player_request(PLAYER_COMMAND_SEEK, NULL, 2050U) == PLAYER_CONTROL_OK);
            seek_requested = true;
        } else if (control_scenario == 12 && seek_requested && !snapshot.command_pending &&
                   reprimes == 1U && !seek_verified) {
            assert(snapshot.state == PLAYER_PLAYING && snapshot.generation == 1U);
            assert(snapshot.consumed_frames == (2000ULL * 44100ULL) / 1000ULL);
            seek_verified = true;
        } else if ((control_scenario == 13 || control_scenario == 14 || control_scenario == 16) &&
                   dma_progress.sequence == 1 && !pause_requested) {
            assert(player_request(PLAYER_COMMAND_PAUSE, NULL, 0) == PLAYER_CONTROL_OK);
            pause_requested = true;
        } else if ((control_scenario == 13 || control_scenario == 14 || control_scenario == 16) &&
                   snapshot.state == PLAYER_PAUSED && !seek_requested) {
            uint32_t target = control_scenario == 14 ? 6000U : 3000U;
            assert(player_request(PLAYER_COMMAND_SEEK, NULL, target) == PLAYER_CONTROL_OK);
            seek_requested = true;
        } else if (control_scenario == 16 &&
                   seek_requested && !snapshot.command_pending &&
                   reprimes == 0U && !resumed) {
            /* Enqueue RESUME while perform_seek() is blocked waiting on reader I/O;
             * perform_seek() clears EVENT_CONTROL, which must not strand RESUME in PAUSED. */
            assert(snapshot.seeking);
            assert(player_request(PLAYER_COMMAND_RESUME, NULL, 0) == PLAYER_CONTROL_OK);
            resumed = true;
        } else if ((control_scenario == 13 || control_scenario == 14) &&
                   seek_requested && !snapshot.command_pending &&
                   reprimes == 1U && !resumed) {
            uint64_t expected_consumed = control_scenario == 13 ?
                (3000ULL * 44100ULL) / 1000ULL : (6000ULL * 44100ULL) / 1000ULL;
            assert(snapshot.state == PLAYER_PAUSED && !audio_running && audio_paused);
            assert(snapshot.consumed_frames == expected_consumed);
            ticks += 5000;
            player_get_diagnostics(&snapshot);
            assert(snapshot.state == PLAYER_PAUSED && snapshot.consumed_frames == expected_consumed);
            assert(player_request(PLAYER_COMMAND_RESUME, NULL, 0) == PLAYER_CONTROL_OK);
            resumed = true;
        } else if (control_scenario == 17 && snapshot.state == PLAYER_PLAYING &&
                   dma_progress.sequence == 0U && !seek_verified) {
            assert(starts == 1U && reprimes == 0U &&
                   seek_calls == 1U && prestart_seek_calls == 1U &&
                   last_seek_target_ms == 2000U);
            assert(snapshot.played_frames == 0U);
            assert(snapshot.consumed_frames == (2000ULL * 44100ULL) / 1000ULL);
            seek_verified = true;
        } else if (control_scenario == 17 && seek_verified &&
                   snapshot.state == PLAYER_STOPPED && !snapshot.command_pending &&
                   !replay_requested) {
            assert(snapshot.completed && starts == 1U && reprimes == 0U && stops == 1U);
            assert(played_count == 2U && played[0] == 1U && played[1] == 2U);
            assert(snapshot.played_frames == 2U * 1152U && snapshot.decoded_frames == 2U);
            assert(snapshot.consumed_frames == (2000ULL * 44100ULL) / 1000ULL + 2ULL * 1152ULL);
            force_unseekable = true;
            assert(player_request(PLAYER_COMMAND_PLAY, "demo.mp3", 3000U) == PLAYER_CONTROL_OK);
            replay_requested = true;
        } else if (control_scenario == 18 && snapshot.state == PLAYER_DRAINING &&
                   dma_progress.sequence == 0U && !seek_verified) {
            assert(starts == 1U && reprimes == 0U &&
                   seek_calls == 1U && prestart_seek_calls == 1U &&
                   last_seek_target_ms == 7000U);
            assert(snapshot.consumed_frames == (6000ULL * 44100ULL) / 1000ULL);
            seek_verified = true;
        } else if (control_scenario == 19 && seek_calls == 1U && starts == 0U &&
                   !terminal_command_sent) {
            assert(snapshot.state == PLAYER_STARTING);
            assert(player_request(PLAYER_COMMAND_PLAY, "demo.mp3", 4000U) == PLAYER_CONTROL_OK);
            terminal_command_sent = true;
        } else if (control_scenario == 19 && terminal_command_sent &&
                   snapshot.state == PLAYER_STOPPED && !snapshot.command_pending &&
                   !replay_requested) {
            assert(snapshot.completed && snapshot.generation == 2U);
            assert(starts == 1U && stops == 1U && reprimes == 0U);
            assert(seek_calls == 2U && prestart_seek_calls == 2U && last_seek_target_ms == 4000U);
            assert(played_count == 2U && played[0] == 1U && played[1] == 2U);
            assert(snapshot.consumed_frames == (4000ULL * 44100ULL) / 1000ULL + 2ULL * 1152ULL);
            assert(player_request(PLAYER_COMMAND_PLAY, "demo.mp3", 3000U) == PLAYER_CONTROL_OK);
            replay_requested = true;
        } else if (control_scenario == 19 && replay_requested && seek_calls == 3U &&
                   starts == 1U && !pause_requested) {
            assert(snapshot.state == PLAYER_STARTING);
            assert(player_request(PLAYER_COMMAND_STOP, NULL, 0) == PLAYER_CONTROL_OK);
            pause_requested = true;
        } else if (control_scenario == 22) {
            SpectrumSnapshot spec;
            player_get_spectrum(&spec);
            if (multi_stage == 0U && snapshot.state == PLAYER_PLAYING &&
                dma_progress.sequence == 1U) {
                /* 22050 Hz mono WAV upsampled 2x to 44100 Hz after 20 ms pre-unmute seek. */
                assert(last_init_rate == 44100U && prestart_seek_this_play == 1U);
                assert(snapshot.codec == TRACK_CODEC_WAV);
                assert(snapshot.sample_rate == 44100U && snapshot.source_sample_rate == 22050U);
                assert(snapshot.input_channels == 1U && snapshot.min_bitrate == 22050U * 16U);
                assert(spectrum_has_signal(&spec));
                assert(player_request(PLAYER_COMMAND_SEEK, NULL, 10U) == PLAYER_CONTROL_OK);
                multi_stage = 1U;
            } else if (multi_stage == 1U && !snapshot.command_pending && reprimes == 1U) {
                assert(snapshot.state == PLAYER_PLAYING);
                assert(spectrum_has_signal(&spec));
                assert(player_request(PLAYER_COMMAND_PAUSE, NULL, 0U) == PLAYER_CONTROL_OK);
                multi_stage = 2U;
            } else if (multi_stage == 2U && snapshot.state == PLAYER_PAUSED) {
                assert(spectrum_all_zero(&spec));
                assert(player_request(PLAYER_COMMAND_RESUME, NULL, 0U) == PLAYER_CONTROL_OK);
                multi_stage = 3U;
            } else if (multi_stage == 3U && snapshot.state == PLAYER_PLAYING &&
                       dma_progress.sequence >= 3U) {
                assert(spectrum_has_signal(&spec));
                assert(player_request(PLAYER_COMMAND_MUTE, NULL, 1U) == PLAYER_CONTROL_OK);
                multi_stage = 4U;
            } else if (multi_stage == 4U && snapshot.muted && !snapshot.command_pending) {
                assert(current_muted && spectrum_all_zero(&spec));
                assert(player_request(PLAYER_COMMAND_MUTE, NULL, 0U) == PLAYER_CONTROL_OK);
                assert(player_request(PLAYER_COMMAND_STOP, NULL, 0U) == PLAYER_CONTROL_OK);
                multi_stage = 5U;
            } else if (multi_stage == 5U && snapshot.state == PLAYER_STOPPED &&
                       !snapshot.command_pending) {
                assert(!snapshot.muted && !current_muted && spectrum_all_zero(&spec));
                /* Short 200-frame (< 1152) 48 kHz WAV plays cleanly without PLAYER_ERROR_EMPTY. */
                assert(player_request(PLAYER_COMMAND_PLAY, "short200.wav", 0U) == PLAYER_CONTROL_OK);
                multi_stage = 6U;
            } else if (multi_stage == 6U && snapshot.generation == 2U &&
                       snapshot.state == PLAYER_DRAINING && dma_progress.sequence == 0U) {
                size_t b;
                uint8_t peak_band = 0U;
                for (b = 0U; b < SPECTRUM_BANDS; ++b) {
                    if (spec.bands[b] > peak_band) {
                        peak_band = spec.bands[b];
                    }
                }
                assert(last_init_rate == 48000U);
                assert(snapshot.codec == TRACK_CODEC_WAV);
                assert(snapshot.sample_rate == 48000U && snapshot.source_sample_rate == 48000U);
                assert(snapshot.input_channels == 2U && snapshot.decoded_frames == 1U);
                assert(spec.vu_left > 70U && spec.vu_right > 70U &&
                       peak_band > 40U && spec.sequence > 0U);
                multi_stage = 7U;
            } else if (multi_stage == 7U && snapshot.generation == 2U &&
                       snapshot.state == PLAYER_STOPPED && !snapshot.command_pending) {
                assert(snapshot.completed && snapshot.played_frames == 1152U);
                assert(spectrum_all_zero(&spec));
                /* Play 48 kHz stereo WAV (4608B blocks) then switch live to 32 kHz MP3. */
                assert(player_request(PLAYER_COMMAND_PLAY, "stereo48k.wav", 0U) == PLAYER_CONTROL_OK);
                multi_stage = 8U;
            } else if (multi_stage == 8U && snapshot.generation == 3U &&
                       snapshot.state == PLAYER_PLAYING && dma_progress.sequence == 1U) {
                assert(last_init_rate == 48000U && snapshot.codec == TRACK_CODEC_WAV);
                assert(snapshot.sample_rate == 48000U && snapshot.source_sample_rate == 48000U);
                assert(spectrum_has_signal(&spec));
                assert(player_request(PLAYER_COMMAND_PLAY, "demo32k.mp3", 0U) == PLAYER_CONTROL_OK);
                multi_stage = 9U;
            } else if (multi_stage == 9U && snapshot.generation == 4U &&
                       snapshot.state == PLAYER_PLAYING && dma_progress.sequence == 1U) {
                assert(last_init_rate == 32000U && snapshot.codec == TRACK_CODEC_MP3);
                assert(snapshot.sample_rate == 32000U);
#ifdef PLAYER_USE_HELIX
                assert(snapshot.source_sample_rate == 32000U);
#else
                assert(snapshot.source_sample_rate == 16000U);
                assert(spectrum_has_signal(&spec));
#endif
                multi_stage = 10U;
            }
        } else if (control_scenario == 23) {
            SpectrumSnapshot spec;
            player_get_spectrum(&spec);
            if (multi_stage == 0U && snapshot.state == PLAYER_STOPPED &&
                !snapshot.command_pending) {
                assert(snapshot.eq_preset == AUDIO_EQ_BASS && current_eq == AUDIO_EQ_BASS);
                assert(snapshot.output_route == AUDIO_ROUTE_SPEAKER &&
                       current_route == AUDIO_ROUTE_SPEAKER);
                assert(snapshot.muted && current_muted);
                /* Queue PLAY and VOLUME together; EQ/ROUTE/MUTE/VOLUME must persist across PLAY. */
                assert(player_request(PLAYER_COMMAND_PLAY, "tone22k.wav", 0U) == PLAYER_CONTROL_OK);
                assert(player_request(PLAYER_COMMAND_VOLUME, NULL, 72U) == PLAYER_CONTROL_OK);
                multi_stage = 1U;
            } else if (multi_stage == 1U && snapshot.state == PLAYER_PLAYING &&
                       dma_progress.sequence == 1U && !snapshot.command_pending) {
                assert(snapshot.volume == 72U && volume == 72U);
                assert(snapshot.eq_preset == AUDIO_EQ_BASS);
                assert(snapshot.output_route == AUDIO_ROUTE_SPEAKER);
                assert(snapshot.muted && spectrum_all_zero(&spec));
                /* Live unmute + EQ + Route updates during active playback. */
                assert(player_request(PLAYER_COMMAND_MUTE, NULL, 0U) == PLAYER_CONTROL_OK);
                assert(player_request(PLAYER_COMMAND_EQ, NULL, AUDIO_EQ_ROCK) == PLAYER_CONTROL_OK);
                assert(player_request(PLAYER_COMMAND_ROUTE, NULL, AUDIO_ROUTE_BOTH) ==
                       PLAYER_CONTROL_OK);
                multi_stage = 2U;
            } else if (multi_stage == 2U && !snapshot.muted &&
                       snapshot.eq_preset == AUDIO_EQ_ROCK &&
                       snapshot.output_route == AUDIO_ROUTE_BOTH &&
                       dma_progress.sequence >= 2U) {
                assert(!current_muted && current_eq == AUDIO_EQ_ROCK &&
                       current_route == AUDIO_ROUTE_BOTH);
                assert(spectrum_has_signal(&spec));
                assert(player_request(PLAYER_COMMAND_PAUSE, NULL, 0U) == PLAYER_CONTROL_OK);
                multi_stage = 3U;
            } else if (multi_stage == 3U && snapshot.state == PLAYER_PAUSED) {
                assert(spectrum_all_zero(&spec));
                assert(player_request(PLAYER_COMMAND_EQ, NULL, AUDIO_EQ_VOCAL) ==
                       PLAYER_CONTROL_OK);
                multi_stage = 4U;
            } else if (multi_stage == 4U && snapshot.state == PLAYER_PAUSED &&
                       snapshot.eq_preset == AUDIO_EQ_VOCAL && !snapshot.command_pending) {
                assert(current_eq == AUDIO_EQ_VOCAL);
                assert(player_request(PLAYER_COMMAND_RESUME, NULL, 0U) == PLAYER_CONTROL_OK);
                multi_stage = 5U;
            }
        } else if (control_scenario == 24) {
            PlayerLibrary library;
            char path[64];
            size_t b;
            player_get_library(&library);
            if (multi_stage == 0U && library.status == LIBRARY_READY) {
                assert(library.count == 1U && library.generation == 1U && playlist_scans == 1U);
                assert(!snapshot.usb_msc.active);
                assert(player_request(PLAYER_COMMAND_USB_MSC, NULL, 1U) == PLAYER_CONTROL_OK);
                player_get_diagnostics(&snapshot);
                assert(snapshot.usb_msc.active);
                assert(player_request(PLAYER_COMMAND_PLAY, "demo.mp3", 0U) == PLAYER_CONTROL_BUSY);
                assert(player_scan_library() == PLAYER_CONTROL_BUSY);
                multi_stage = 1U;
            } else if (multi_stage == 1U && usb_starts == 1U) {
                assert(scan_sequence_count == 5U);
                assert(snapshot.usb_msc.active && snapshot.usb_msc.configured);
                assert(snapshot.usb_msc.media_present && snapshot.usb_msc.block_count == 32768U);
                assert(player_request(PLAYER_COMMAND_PLAY, "demo.mp3", 0U) == PLAYER_CONTROL_BUSY);
                assert(player_scan_library() == PLAYER_CONTROL_BUSY);
                assert(player_request(PLAYER_COMMAND_STOP, NULL, 0U) == PLAYER_CONTROL_BUSY);
                assert(player_request(PLAYER_COMMAND_USB_MSC, NULL, 1U) == PLAYER_CONTROL_OK);
                assert(usb_starts == 1U && usb_notify != NULL);
                for (b = 0U; b < 2U * USB_MSC_SECTOR_BYTES; ++b) {
                    mock_usb_io_buf[b] = (uint8_t)((b * 7U + 0x3CU) & 0xFFU);
                }
                mock_usb_pending_op = USB_BOT_DISK_WRITE;
                mock_usb_pending_lba = 4U;
                mock_usb_pending_sectors = 2U;
                in_isr = true;
                usb_notify(usb_notify_context);
                in_isr = false;
                multi_stage = 2U;
            } else if (multi_stage == 2U && usb_complete_ok_calls == 1U) {
                assert(sd_write_calls == 1U && sd_read_calls == 0U);
                assert(snapshot.usb_msc.write_sectors == 2U && snapshot.usb_msc.read_sectors == 0U);
                memset(mock_usb_io_buf, 0, sizeof mock_usb_io_buf);
                mock_usb_pending_op = USB_BOT_DISK_READ;
                mock_usb_pending_lba = 4U;
                mock_usb_pending_sectors = 2U;
                in_isr = true;
                usb_notify(usb_notify_context);
                in_isr = false;
                multi_stage = 3U;
            } else if (multi_stage == 3U && usb_complete_ok_calls == 2U) {
                assert(sd_read_calls == 1U && sd_write_calls == 1U);
                assert(snapshot.usb_msc.read_sectors == 2U && snapshot.usb_msc.write_sectors == 2U);
                for (b = 0U; b < 2U * USB_MSC_SECTOR_BYTES; ++b) {
                    assert(mock_usb_io_buf[b] == (uint8_t)((b * 7U + 0x3CU) & 0xFFU));
                }
                mock_usb_status.ejected = true;
                player_get_diagnostics(&snapshot);
                assert(snapshot.usb_msc.active && snapshot.usb_msc.ejected);
                usb_added_track = true;
                assert(player_request(PLAYER_COMMAND_USB_MSC, NULL, 0U) == PLAYER_CONTROL_OK);
                multi_stage = 4U;
            } else if (multi_stage == 4U && !snapshot.usb_msc.active &&
                       library.status == LIBRARY_READY) {
                assert(usb_stops == 1U);
                assert(!snapshot.usb_msc.configured && !snapshot.usb_msc.ejected);
                assert(snapshot.usb_msc.read_sectors == 0U && snapshot.usb_msc.write_sectors == 0U);
                assert(library.generation == 2U && library.count == 2U && playlist_scans == 2U);
                assert(player_library_path(1U, path, sizeof path) &&
                       strcmp(path, "added_over_usb.mp3") == 0);
                assert(player_find_track_by_hash(playlist_path_hash("added_over_usb.mp3")) == 1);
                assert(player_request(PLAYER_COMMAND_PLAY, path, 0U) == PLAYER_CONTROL_OK);
                multi_stage = 5U;
            } else if (multi_stage == 5U && snapshot.state == PLAYER_PLAYING &&
                       dma_progress.sequence == 1U) {
                assert(player_request(PLAYER_COMMAND_USB_MSC, NULL, 1U) == PLAYER_CONTROL_INVALID);
                assert(player_request(PLAYER_COMMAND_PAUSE, NULL, 0U) == PLAYER_CONTROL_OK);
                multi_stage = 6U;
            } else if (multi_stage == 6U && snapshot.state == PLAYER_PAUSED) {
                assert(player_request(PLAYER_COMMAND_USB_MSC, NULL, 1U) == PLAYER_CONTROL_INVALID);
                assert(player_request(PLAYER_COMMAND_RESUME, NULL, 0U) == PLAYER_CONTROL_OK);
                multi_stage = 7U;
            }
        } else if (control_scenario == 25) {
            if (multi_stage == 0U && snapshot.generation == 1U &&
                snapshot.state == PLAYER_STOPPED && !snapshot.command_pending) {
                assert(snapshot.completed && snapshot.codec == TRACK_CODEC_FLAC);
                assert(snapshot.sample_rate == 44100U && snapshot.played_frames == 2304U);
                assert(snapshot.first_error.code == PLAYER_ERROR_NONE);
                assert(player_request(PLAYER_COMMAND_PLAY, "test.aiff", 0U) == PLAYER_CONTROL_OK);
                multi_stage = 1U;
            } else if (multi_stage == 1U && snapshot.generation == 2U &&
                       snapshot.state == PLAYER_STOPPED && !snapshot.command_pending) {
                assert(snapshot.completed && snapshot.codec == TRACK_CODEC_AIFF);
                assert(snapshot.sample_rate == 48000U && snapshot.played_frames == 1152U);
                assert(snapshot.first_error.code == PLAYER_ERROR_NONE);
                assert(player_request(PLAYER_COMMAND_PLAY, "pcm24.wav", 0U) == PLAYER_CONTROL_OK);
                multi_stage = 2U;
            } else if (multi_stage == 2U && snapshot.generation == 3U &&
                       snapshot.state == PLAYER_STOPPED && !snapshot.command_pending) {
                assert(snapshot.completed && snapshot.codec == TRACK_CODEC_WAV_EXT);
                assert(snapshot.sample_rate == 44100U && snapshot.played_frames == 1152U);
                assert(snapshot.first_error.code == PLAYER_ERROR_NONE);
                multi_stage = 3U;
            }
        } else if (control_scenario == 26) {
            if (multi_stage == 0U && snapshot.state == PLAYER_PLAYING &&
                snapshot.played_frames >= 1152U && !seek_requested) {
                assert(snapshot.codec == TRACK_CODEC_FLAC && snapshot.seekable);
                assert(player_request(PLAYER_COMMAND_SEEK, NULL, 26U) == PLAYER_CONTROL_OK);
                seek_requested = true;
                multi_stage = 1U;
            } else if (multi_stage == 1U && snapshot.generation == 1U &&
                       snapshot.state == PLAYER_STOPPED && !snapshot.command_pending) {
                assert(snapshot.completed && snapshot.codec == TRACK_CODEC_FLAC);
                assert(snapshot.first_error.code == PLAYER_ERROR_NONE);
                assert(seek_calls == 1U && reprimes == 1U);
                /* Second generation: initial boot-resume seek before STREAMINFO is decoded */
                assert(player_request(PLAYER_COMMAND_PLAY, "seek.flac", 26U) == PLAYER_CONTROL_OK);
                multi_stage = 2U;
            } else if (multi_stage == 2U && snapshot.generation == 2U &&
                       snapshot.state == PLAYER_STOPPED && !snapshot.command_pending) {
                assert(snapshot.completed && snapshot.codec == TRACK_CODEC_FLAC);
                assert(snapshot.first_error.code == PLAYER_ERROR_NONE);
                assert(seek_calls == 2U && prestart_seek_calls == 1U);
                multi_stage = 3U;
            }
        } else if (control_scenario == 27) {
            if (multi_stage == 0U && snapshot.state == PLAYER_PLAYING &&
                snapshot.played_frames >= 1152U && !seek_requested) {
                assert(snapshot.codec == TRACK_CODEC_M4A && snapshot.seekable);
                assert(player_request(PLAYER_COMMAND_SEEK, NULL, 26U) == PLAYER_CONTROL_OK);
                seek_requested = true;
                multi_stage = 1U;
            } else if (multi_stage == 1U && snapshot.generation == 1U &&
                       snapshot.state == PLAYER_STOPPED && !snapshot.command_pending) {
                assert(snapshot.completed && snapshot.codec == TRACK_CODEC_M4A);
                assert(snapshot.first_error.code == PLAYER_ERROR_NONE);
                assert(seek_calls == 1U && reprimes == 1U);
                seek_requested = false;
                assert(player_request(PLAYER_COMMAND_PLAY, "seek.ape", 0U) == PLAYER_CONTROL_OK);
                multi_stage = 2U;
            } else if (multi_stage == 2U && snapshot.generation == 2U &&
                       snapshot.state == PLAYER_PLAYING &&
                       snapshot.played_frames >= 1152U && !seek_requested) {
                assert(snapshot.codec == TRACK_CODEC_APE && snapshot.seekable);
                assert(player_request(PLAYER_COMMAND_SEEK, NULL, 26U) == PLAYER_CONTROL_OK);
                seek_requested = true;
                multi_stage = 3U;
            } else if (multi_stage == 3U && snapshot.generation == 2U &&
                       snapshot.state == PLAYER_STOPPED && !snapshot.command_pending) {
                assert(snapshot.completed && snapshot.codec == TRACK_CODEC_APE);
                assert(snapshot.first_error.code == PLAYER_ERROR_NONE);
                assert(seek_calls == 2U && reprimes == 2U);
                /* Boot-resume initial seek on APE before playback starts */
                assert(player_request(PLAYER_COMMAND_PLAY, "seek.ape", 26U) == PLAYER_CONTROL_OK);
                multi_stage = 4U;
            } else if (multi_stage == 4U && snapshot.generation == 3U &&
                       snapshot.state == PLAYER_STOPPED && !snapshot.command_pending) {
                assert(snapshot.completed && snapshot.codec == TRACK_CODEC_APE);
                assert(snapshot.first_error.code == PLAYER_ERROR_NONE);
                assert(seek_calls == 3U && prestart_seek_calls == 1U);
                multi_stage = 5U;
            }
        } else if (control_scenario == 30) {
            SpectrumSnapshot spec;
            NetPcmRingStats rstats;
            int16_t sq[1152 * 2];
            player_get_spectrum(&spec);
            if (multi_stage == 0U && player_net_pcm_ring() != NULL) {
                /* audio_out_init() must complete BEFORE net_pcm_active latches. */
                assert(audio_inits == 1U && last_init_rate == 48000U);
                assert(track_open_calls == 0U);
                assert(player_net_pcm_free_frames() == NET_PCM_RING_FRAMES);
                assert(player_request(PLAYER_COMMAND_SEEK, NULL, 100U) == PLAYER_CONTROL_INVALID);
                fill_stereo_square_pcm(sq, 1152U, 48000U, 1000U);
                assert(player_net_pcm_write(sq, 1152U) == 1152U);
                assert(player_net_pcm_write(sq, 1152U) == 1152U);
                assert(player_net_pcm_write(sq, 1152U) == 1152U);
                assert(player_net_pcm_write(sq, 1152U) == 1152U);
                assert(net_pcm_ring_is_ready(player_net_pcm_ring()));
                assert(player_net_pcm_fill_pct() > 0U);
                player_net_pcm_get_stats(&rstats);
                assert(rstats.target_frames == 2304U && rstats.ready);
                multi_stage = 1U;
            } else if (multi_stage == 1U && snapshot.state == PLAYER_PLAYING &&
                       dma_progress.sequence == 1U) {
                assert(track_open_calls == 0U && last_init_rate == 48000U);
                assert(snapshot.audio_source == PLAYER_AUDIO_SOURCE_NET_PCM);
                assert(!snapshot.seekable && snapshot.first_error.code == PLAYER_ERROR_NONE);
                assert(spectrum_has_signal(&spec));
                assert(player_request(PLAYER_COMMAND_SEEK, NULL, 100U) == PLAYER_CONTROL_INVALID);
                assert(player_request(PLAYER_COMMAND_USB_MSC, NULL, 1U) == PLAYER_CONTROL_INVALID);
                assert(player_request(PLAYER_COMMAND_VOLUME, NULL, 55U) == PLAYER_CONTROL_OK);
                assert(player_request(PLAYER_COMMAND_EQ, NULL, AUDIO_EQ_BASS) == PLAYER_CONTROL_OK);
                assert(player_request(PLAYER_COMMAND_ROUTE, NULL, AUDIO_ROUTE_SPEAKER) == PLAYER_CONTROL_OK);
                assert(player_request(PLAYER_COMMAND_MUTE, NULL, 1U) == PLAYER_CONTROL_OK);
                multi_stage = 2U;
            } else if (multi_stage == 2U && snapshot.muted && snapshot.volume == 55U &&
                       snapshot.eq_preset == AUDIO_EQ_BASS &&
                       snapshot.output_route == AUDIO_ROUTE_SPEAKER &&
                       !snapshot.command_pending) {
                assert(volume == 55U && current_eq == AUDIO_EQ_BASS &&
                       current_route == AUDIO_ROUTE_SPEAKER && current_muted);
                assert(player_request(PLAYER_COMMAND_MUTE, NULL, 0U) == PLAYER_CONTROL_OK);
                assert(player_request(PLAYER_COMMAND_PAUSE, NULL, 0U) == PLAYER_CONTROL_OK);
                multi_stage = 3U;
            } else if (multi_stage == 3U && snapshot.state == PLAYER_PAUSED &&
                       !snapshot.command_pending) {
                assert(spectrum_all_zero(&spec));
                assert(player_request(PLAYER_COMMAND_RESUME, NULL, 0U) == PLAYER_CONTROL_OK);
                multi_stage = 4U;
            } else if (multi_stage == 4U && snapshot.state == PLAYER_PLAYING &&
                       snapshot.underruns >= 3U) {
                /* Starved ring fed PLC silence without aborting to PLAYER_ERROR. */
                assert(snapshot.first_error.code == PLAYER_ERROR_NONE);
                assert(track_open_calls == 0U);
                assert(player_request(PLAYER_COMMAND_STOP, NULL, 0U) == PLAYER_CONTROL_OK);
                multi_stage = 5U;
            } else if (multi_stage == 5U && snapshot.state == PLAYER_STOPPED &&
                       !snapshot.command_pending) {
                assert(snapshot.audio_source == PLAYER_AUDIO_SOURCE_SD);
                assert(player_net_pcm_ring() == NULL);
                assert(player_net_pcm_free_frames() == 0U);
                assert(player_net_pcm_configure(2304U, false));
                assert(player_request(PLAYER_COMMAND_NET_PCM, "WS", 44100U) == PLAYER_CONTROL_OK);
                multi_stage = 6U;
            } else if (multi_stage == 6U && snapshot.generation == 2U &&
                       player_net_pcm_ring() != NULL) {
                assert(audio_inits == 2U && last_init_rate == 44100U);
                fill_stereo_square_pcm(sq, 1152U, 44100U, 1000U);
                assert(player_net_pcm_write(sq, 1152U) == 1152U);
                assert(player_net_pcm_write(sq, 1152U) == 1152U);
                assert(player_net_pcm_write(sq, 1152U) == 1152U);
                multi_stage = 7U;
            } else if (multi_stage == 7U && snapshot.generation == 2U &&
                       snapshot.state == PLAYER_PLAYING && dma_progress.sequence == 1U) {
                assert(last_init_rate == 44100U);
                /* Rate-change preemption from 44.1 kHz to 48 kHz NET_PCM without BUSY. */
                assert(player_net_pcm_configure(2304U, true));
                assert(player_request(PLAYER_COMMAND_NET_PCM, "UDP", 48000U) == PLAYER_CONTROL_OK);
                multi_stage = 8U;
            } else if (multi_stage == 8U && snapshot.generation == 3U &&
                       player_net_pcm_ring() != NULL) {
                assert(audio_inits == 3U && last_init_rate == 48000U);
                fill_stereo_square_pcm(sq, 1152U, 48000U, 1000U);
                assert(player_net_pcm_write(sq, 1152U) == 1152U);
                assert(player_net_pcm_write(sq, 1152U) == 1152U);
                assert(player_net_pcm_write(sq, 1152U) == 1152U);
                multi_stage = 9U;
            } else if (multi_stage == 9U && snapshot.generation == 3U &&
                       snapshot.state == PLAYER_PLAYING && dma_progress.sequence == 1U) {
                assert(last_init_rate == 48000U && track_open_calls == 0U);
                /* Preempt NET_PCM directly with SD playback. */
                assert(player_request(PLAYER_COMMAND_PLAY, "stereo48k.wav", 0U) == PLAYER_CONTROL_OK);
                multi_stage = 10U;
            } else if (multi_stage == 10U && snapshot.generation == 4U &&
                       snapshot.state == PLAYER_STOPPED && !snapshot.command_pending) {
                assert(track_open_calls == 1U && snapshot.completed);
                assert(snapshot.audio_source == PLAYER_AUDIO_SOURCE_SD);
                assert(snapshot.first_error.code == PLAYER_ERROR_NONE);
                multi_stage = 11U;
            }
        } else if (control_scenario == 31) {
            if (multi_stage == 0U && player_net_stream_free() > 0U) {
                /* 120B garbage + 10 frames (417B each) = 4290B >= 4096B prefill;
                 * drains completely after ~8 DMA ticks so starvation is exercised well within 16 ticks. */
                size_t push = 120U + 10U * 417U;
                assert(push <= net_stream_payload_len);
                assert(track_open_calls == 0U);
                assert(player_net_stream_push(net_stream_payload, push) == push);
                multi_stage = 1U;
            } else if (multi_stage == 1U && snapshot.state == PLAYER_PLAYING &&
                       dma_progress.sequence >= 1U) {
                assert(track_open_calls == 0U);
                assert(snapshot.audio_source == PLAYER_AUDIO_SOURCE_NET_STREAM);
                assert(snapshot.first_error.code == PLAYER_ERROR_NONE);
#ifdef PLAYER_USE_HELIX
                assert(mp3_skipped_bytes() >= 120U);
#else
                assert(net_mp3_resync_calls >= 120U);
#endif
                assert(player_request(PLAYER_COMMAND_PAUSE, NULL, 0U) == PLAYER_CONTROL_INVALID);
                assert(player_request(PLAYER_COMMAND_RESUME, NULL, 0U) == PLAYER_CONTROL_INVALID);
                assert(player_request(PLAYER_COMMAND_SEEK, NULL, 500U) == PLAYER_CONTROL_INVALID);
                assert(player_request(PLAYER_COMMAND_USB_MSC, NULL, 1U) == PLAYER_CONTROL_INVALID);
                net_starve_start_seq = dma_progress.sequence;
                net_starve_underruns = snapshot.underruns;
                net_zero_blocks = 0U;
                multi_stage = 2U;
            } else if (multi_stage == 2U &&
                       dma_progress.sequence >= net_starve_start_seq + 16U) {
                /* Starved > 400 ms (16 * 26 ms = 416 ms >> 17 ms DMA window). */
                assert(snapshot.state == PLAYER_PLAYING);
                assert(snapshot.first_error.code == PLAYER_ERROR_NONE);
                assert(snapshot.underruns > net_starve_underruns);
                assert(net_zero_blocks > 0U);
                {
                    size_t avail = net_stream_payload_len - 120U;
                    size_t push = avail < 8192U ? avail : 8192U;
                    assert(player_net_stream_push(net_stream_payload + 120U, push) == push);
                    net_nonzero_blocks = 0U;
                    net_resume_seq = dma_progress.sequence;
                }
                multi_stage = 3U;
            } else if (multi_stage == 3U &&
                       dma_progress.sequence >= net_resume_seq + 4U) {
                assert(snapshot.state == PLAYER_PLAYING);
                assert(snapshot.first_error.code == PLAYER_ERROR_NONE);
                assert(net_nonzero_blocks > 0U);
                player_net_stream_eof(false);
                multi_stage = 4U;
            } else if (multi_stage == 4U && snapshot.state == PLAYER_STOPPED &&
                       !snapshot.command_pending) {
                assert(snapshot.audio_source == PLAYER_AUDIO_SOURCE_SD);
                assert(snapshot.first_error.code == PLAYER_ERROR_NONE);
                assert(player_net_stream_free() == 0U);
                assert(player_request(PLAYER_COMMAND_NET_STREAM, "ICY",
                                      PLAYER_NET_STREAM_PARAM(TRACK_CODEC_MP3, 0U, 0U)) == PLAYER_CONTROL_OK);
                multi_stage = 5U;
            } else if (multi_stage == 5U && snapshot.generation == 2U &&
                       player_net_stream_free() > 0U) {
                size_t push = net_stream_payload_len < 6144U ? net_stream_payload_len : 6144U;
                assert(player_net_stream_push(net_stream_payload, push) == push);
                multi_stage = 6U;
            } else if (multi_stage == 6U && snapshot.generation == 2U &&
                       snapshot.state == PLAYER_PLAYING && dma_progress.sequence >= 1U) {
                assert(player_request(PLAYER_COMMAND_STOP, NULL, 0U) == PLAYER_CONTROL_OK);
                multi_stage = 7U;
            } else if (multi_stage == 7U && snapshot.generation == 2U &&
                       snapshot.state == PLAYER_STOPPED && !snapshot.command_pending) {
                assert(snapshot.first_error.code == PLAYER_ERROR_NONE);
                assert(player_request(PLAYER_COMMAND_NET_STREAM, "ICY",
                                      PLAYER_NET_STREAM_PARAM(TRACK_CODEC_MP3, 0U, 0U)) == PLAYER_CONTROL_OK);
                multi_stage = 8U;
            } else if (multi_stage == 8U && snapshot.generation == 3U &&
                       player_net_stream_free() > 0U) {
                size_t push = net_stream_payload_len < 6144U ? net_stream_payload_len : 6144U;
                assert(player_net_stream_push(net_stream_payload, push) == push);
                multi_stage = 9U;
            } else if (multi_stage == 9U && snapshot.generation == 3U &&
                       snapshot.state == PLAYER_PLAYING && dma_progress.sequence >= 1U) {
                player_net_stream_eof(true);
                multi_stage = 10U;
            } else if (multi_stage == 10U && snapshot.generation == 3U &&
                       snapshot.state == PLAYER_STOPPED && !snapshot.command_pending) {
                assert(snapshot.first_error.code == PLAYER_ERROR_NONE);
                assert(snapshot.audio_source == PLAYER_AUDIO_SOURCE_SD);
                assert(track_open_calls == 0U);
                multi_stage = 11U;
            }
        } else if (control_scenario == 32) {
            SpectrumSnapshot spec;
            player_get_spectrum(&spec);
            if (multi_stage == 0U && player_net_stream_free() > 0U) {
                size_t free_bytes = player_net_stream_free();
                assert(track_open_calls == 0U);
                assert((free_bytes % 4U) == 0U);
                /* Task 6 WAV alignment: odd 5-byte push stores only 4 bytes (1 stereo frame). */
                assert(player_net_stream_push(net_stream_payload, 5U) == 4U);
                assert(player_net_stream_push(net_stream_payload + 4U, 9216U) == 9216U);
                multi_stage = 1U;
            } else if (multi_stage == 1U && snapshot.state == PLAYER_PLAYING &&
                       dma_progress.sequence >= 1U) {
                assert(track_open_calls == 0U && last_init_rate == 44100U);
                assert(snapshot.audio_source == PLAYER_AUDIO_SOURCE_NET_STREAM);
                assert(snapshot.codec == TRACK_CODEC_WAV);
                assert(spectrum_has_signal(&spec));
                assert(player_request(PLAYER_COMMAND_USB_MSC, NULL, 1U) == PLAYER_CONTROL_INVALID);
                net_starve_start_seq = dma_progress.sequence;
                net_starve_underruns = snapshot.underruns;
                net_zero_blocks = 0U;
                multi_stage = 2U;
            } else if (multi_stage == 2U &&
                       dma_progress.sequence >= net_starve_start_seq + 8U) {
                /* WAV ring drained -> non-fatal PCM_REBUFFER with silence. */
                assert(snapshot.state == PLAYER_PLAYING);
                assert(snapshot.first_error.code == PLAYER_ERROR_NONE);
                assert(snapshot.underruns > net_starve_underruns);
                assert(net_zero_blocks > 0U);
                assert(player_net_stream_push(net_stream_payload, 9216U) == 9216U);
                net_nonzero_blocks = 0U;
                net_resume_seq = dma_progress.sequence;
                multi_stage = 3U;
            } else if (multi_stage == 3U &&
                       dma_progress.sequence >= net_resume_seq + 3U) {
                assert(snapshot.state == PLAYER_PLAYING);
                assert(snapshot.first_error.code == PLAYER_ERROR_NONE);
                assert(net_nonzero_blocks > 0U);
                assert(!net_phase_eof_sent);
                player_net_stream_eof(false);
                net_phase_eof_sent = true;
                multi_stage = 4U;
            } else if (multi_stage == 4U && snapshot.state == PLAYER_STOPPED &&
                       !snapshot.command_pending) {
                assert(snapshot.audio_source == PLAYER_AUDIO_SOURCE_SD);
                assert(snapshot.first_error.code == PLAYER_ERROR_NONE);
                assert(track_open_calls == 0U);
                /* Phase B: mono 16000 Hz WAV upsampled 2x to 32000 Hz. */
                build_net_wav_mono16k_payload();
                assert(player_request(PLAYER_COMMAND_NET_STREAM, "ICY",
                                      PLAYER_NET_STREAM_PARAM(TRACK_CODEC_WAV, 1U, 16000U)) == PLAYER_CONTROL_OK);
                multi_stage = 5U;
            } else if (multi_stage == 5U && snapshot.generation == 2U &&
                       player_net_stream_free() > 0U) {
                size_t free_bytes = player_net_stream_free();
                assert((free_bytes % 2U) == 0U);
                assert(player_net_stream_push(net_big_payload, 3U) == 2U);
                assert(player_net_stream_push(net_big_payload + 2U, 6144U) == 6144U);
                multi_stage = 6U;
            } else if (multi_stage == 6U && snapshot.generation == 2U &&
                       snapshot.state == PLAYER_PLAYING && dma_progress.sequence >= 1U) {
                assert(track_open_calls == 0U && last_init_rate == 32000U);
                assert(snapshot.codec == TRACK_CODEC_WAV);
                assert(snapshot.source_sample_rate == 16000U);
                assert(snapshot.input_channels == 1U);
                assert(snapshot.first_error.code == PLAYER_ERROR_NONE);
                player_net_stream_eof(false);
                multi_stage = 7U;
            } else if (multi_stage == 7U && snapshot.generation == 2U &&
                       snapshot.state == PLAYER_STOPPED && !snapshot.command_pending) {
                assert(snapshot.audio_source == PLAYER_AUDIO_SOURCE_SD);
                assert(snapshot.first_error.code == PLAYER_ERROR_NONE);
                assert(track_open_calls == 0U);
                /* USB MSC succeeds only once stopped. */
                assert(player_request(PLAYER_COMMAND_USB_MSC, NULL, 1U) == PLAYER_CONTROL_OK);
                assert(player_request(PLAYER_COMMAND_USB_MSC, NULL, 0U) == PLAYER_CONTROL_OK);
                multi_stage = 8U;
            } else if (multi_stage == 8U && !snapshot.usb_msc.active) {
                multi_stage = 9U;
            }
        } else if (control_scenario == 33) {
            /* > 16,384 B (20,480 B, well under 36 KiB) leading junk must fail with PLAYER_ERROR_DECODER. */
            if (net_big_push_offset < net_big_payload_len && player_net_stream_free() > 0U &&
                snapshot.state != PLAYER_ERROR) {
                size_t avail = player_net_stream_free();
                size_t rem = net_big_payload_len - net_big_push_offset;
                size_t take = avail < rem ? avail : rem;
                assert(player_net_stream_push(net_big_payload + net_big_push_offset, take) == take);
                net_big_push_offset += (uint32_t)take;
            }
        } else if (control_scenario == 34) {
            /* 6,000 B leading junk followed by valid MP3 frames must lock without dropping frame 0. */
            if (net_big_push_offset < net_big_payload_len && player_net_stream_free() > 0U) {
                size_t avail = player_net_stream_free();
                size_t rem = net_big_payload_len - net_big_push_offset;
                size_t take = avail < rem ? avail : rem;
                assert(player_net_stream_push(net_big_payload + net_big_push_offset, take) == take);
                net_big_push_offset += (uint32_t)take;
                if (net_big_push_offset == net_big_payload_len) {
                    player_net_stream_eof(false);
                }
            }
            if (multi_stage == 0U && snapshot.state == PLAYER_PLAYING &&
                dma_progress.sequence >= 1U) {
                assert(track_open_calls == 0U);
                assert(snapshot.first_error.code == PLAYER_ERROR_NONE);
                assert(snapshot.audio_source == PLAYER_AUDIO_SOURCE_NET_STREAM);
#ifdef PLAYER_USE_HELIX
                /* 4,096 B skipped before mp3_reset(), then 1,904 B skipped before frame 0 sync. */
                assert(mp3_skipped_bytes() == 1904U);
#else
                assert(net_mp3_resync_calls == 6000U);
#endif
                multi_stage = 1U;
            }
        } else if (control_scenario == 35) {
            /* eof(false) called while in PCM_REBUFFER with < 8,192 B remaining drains cleanly. */
            if (multi_stage == 0U && player_net_stream_free() > 0U) {
                size_t push = 120U + 10U * 417U;
                assert(player_net_stream_push(net_stream_payload, push) == push);
                multi_stage = 1U;
            } else if (multi_stage == 1U && snapshot.state == PLAYER_PLAYING &&
                       dma_progress.sequence >= 1U) {
                net_starve_start_seq = dma_progress.sequence;
                net_starve_underruns = snapshot.underruns;
                net_zero_blocks = 0U;
                multi_stage = 2U;
            } else if (multi_stage == 2U &&
                       dma_progress.sequence >= net_starve_start_seq + 14U) {
                /* Confirmed in PCM_REBUFFER; push 2 frames (< 8,192 B) and immediately call eof(false). */
                size_t tail_bytes = 2U * 417U;
                assert(snapshot.state == PLAYER_PLAYING);
                assert(snapshot.underruns > net_starve_underruns);
                assert(net_zero_blocks > 0U);
                net_nonzero_blocks = 0U;
                assert(player_net_stream_push(net_stream_payload + 120U, tail_bytes) == tail_bytes);
                player_net_stream_eof(false);
                multi_stage = 3U;
            } else if (multi_stage == 3U && snapshot.state == PLAYER_STOPPED &&
                       !snapshot.command_pending) {
                assert(snapshot.first_error.code == PLAYER_ERROR_NONE);
                assert(snapshot.audio_source == PLAYER_AUDIO_SOURCE_SD);
                assert(net_nonzero_blocks > 0U);
                multi_stage = 4U;
            }
        } else if (control_scenario == 37) {
            PlayerLibrary library;
            player_get_library(&library);
            if (multi_stage == 0U && snapshot.state == PLAYER_STOPPED &&
                !snapshot.command_pending) {
                assert(!player_sd_rw_active());
                assert(player_sd_rw_try_begin());
                assert(player_sd_rw_active());
                assert(!player_sd_rw_try_begin());
                player_sd_rw_end();
                assert(!player_sd_rw_active());
                assert(player_sd_rw_begin(0U));
                assert(player_sd_rw_active());
                assert(!player_sd_rw_begin(0U));
                assert(player_request(PLAYER_COMMAND_PLAY, "demo.mp3", 0U) == PLAYER_CONTROL_BUSY);
                assert(player_request(PLAYER_COMMAND_NET_PCM, "UDP", 48000U) == PLAYER_CONTROL_BUSY);
                assert(player_request(PLAYER_COMMAND_NET_STREAM, "ICY",
                                      PLAYER_NET_STREAM_PARAM(TRACK_CODEC_MP3, 0U, 0U)) == PLAYER_CONTROL_BUSY);
                assert(player_request(PLAYER_COMMAND_USB_MSC, NULL, 1U) == PLAYER_CONTROL_BUSY);
                assert(player_scan_library() == PLAYER_CONTROL_BUSY);
                player_sd_rw_end();
                assert(!player_sd_rw_active());
                assert(player_request(PLAYER_COMMAND_PLAY, "demo.mp3", 0U) == PLAYER_CONTROL_OK);
                multi_stage = 1U;
            } else if (multi_stage == 1U && snapshot.state == PLAYER_PLAYING &&
                       dma_progress.sequence >= 1U) {
                assert(!player_sd_rw_try_begin());
                assert(!player_sd_rw_active());
                assert(player_request(PLAYER_COMMAND_PAUSE, NULL, 0U) == PLAYER_CONTROL_OK);
                assert(!player_sd_rw_try_begin());
                assert(!player_sd_rw_active());
                player_get_diagnostics(&snapshot);
                assert(snapshot.state == PLAYER_PLAYING && snapshot.command_pending);
                sd_rw_pumping = true;
                assert(player_sd_rw_begin(500U));
                sd_rw_pumping = false;
                player_get_diagnostics(&snapshot);
                assert(player_sd_rw_active());
                assert(snapshot.state == PLAYER_STOPPED && !snapshot.command_pending);
                assert(player_request(PLAYER_COMMAND_PLAY, "demo.mp3", 0U) == PLAYER_CONTROL_BUSY);
                assert(player_request(PLAYER_COMMAND_NET_PCM, "UDP", 48000U) == PLAYER_CONTROL_BUSY);
                assert(player_request(PLAYER_COMMAND_NET_STREAM, "ICY",
                                      PLAYER_NET_STREAM_PARAM(TRACK_CODEC_MP3, 0U, 0U)) == PLAYER_CONTROL_BUSY);
                assert(player_request(PLAYER_COMMAND_USB_MSC, NULL, 1U) == PLAYER_CONTROL_BUSY);
                assert(player_scan_library() == PLAYER_CONTROL_BUSY);
                player_sd_rw_end();
                assert(!player_sd_rw_active());
                assert(player_request(PLAYER_COMMAND_PLAY, "demo.mp3", 0U) == PLAYER_CONTROL_OK);
                multi_stage = 2U;
            } else if (multi_stage == 2U && snapshot.generation == 2U &&
                       snapshot.state == PLAYER_PLAYING && dma_progress.sequence >= 1U) {
                assert(snapshot.seekable);
                assert(player_request(PLAYER_COMMAND_SEEK, NULL, 10U) == PLAYER_CONTROL_OK);
                assert(!player_sd_rw_try_begin());
                assert(!player_sd_rw_active());
                player_get_diagnostics(&snapshot);
                assert(snapshot.state == PLAYER_PLAYING && snapshot.command_pending);
                sd_rw_pumping = true;
                assert(player_sd_rw_begin(500U));
                sd_rw_pumping = false;
                player_get_diagnostics(&snapshot);
                assert(player_sd_rw_active());
                assert(snapshot.state == PLAYER_STOPPED && !snapshot.command_pending);
                player_sd_rw_end();
                assert(player_request(PLAYER_COMMAND_PLAY, "demo.mp3", 0U) == PLAYER_CONTROL_OK);
                sd_rw_pumping = true;
                assert(player_sd_rw_begin(500U));
                sd_rw_pumping = false;
                player_get_diagnostics(&snapshot);
                assert(player_sd_rw_active());
                assert(snapshot.state == PLAYER_STOPPED && !snapshot.command_pending);
                player_sd_rw_end();
                assert(player_request(PLAYER_COMMAND_USB_MSC, NULL, 1U) == PLAYER_CONTROL_OK);
                multi_stage = 3U;
            } else if (multi_stage == 3U && usb_starts == 1U) {
                uint32_t prev_delays = delay_1ms_calls;
                assert(!player_sd_rw_try_begin());
                assert(!player_sd_rw_active());
                assert(!player_sd_rw_begin(100U));
                assert(delay_1ms_calls == prev_delays);
                assert(!player_sd_rw_active());
                assert(player_request(PLAYER_COMMAND_USB_MSC, NULL, 0U) == PLAYER_CONTROL_OK);
                multi_stage = 4U;
            } else if (multi_stage == 4U && !snapshot.usb_msc.active &&
                       library.status == LIBRARY_READY) {
                assert(player_scan_library() == PLAYER_CONTROL_OK);
                assert(!player_sd_rw_try_begin());
                assert(!player_sd_rw_active());
                sd_rw_pumping = true;
                assert(!player_sd_rw_begin(5U));
                sd_rw_pumping = false;
                assert(!player_sd_rw_active());
                multi_stage = 5U;
            } else if (multi_stage == 5U && library.status == LIBRARY_READY &&
                       library.generation >= 2U) {
                assert(player_sd_rw_try_begin());
                player_sd_rw_end();
                assert(player_sd_rw_begin(0U));
                player_sd_rw_end();
                multi_stage = 6U;
            }
        }
        if (ready(&tasks[0])) {
            current_task = 0;
        } else if (ready(&tasks[1])) {
            current_task = 1;
        } else if (audio_running) {
            current_task = -1;
            pump_dma();
            continue;
        } else {
            bool expired = false;
            for (index = 0; index < 2; ++index) {
                if (tasks[index].timeout != OS_WAIT_FOREVER) {
                    ticks += tasks[index].timeout;
                    tasks[index].expired = true;
                    expired = true;
                }
            }
            if (!expired) {
                break;
            }
            continue;
        }
        SwitchToFiber(tasks[current_task].fiber);
    }
    assert(step < 10000 && !mutex_locked);
    current_task = -1;
}

static void scenario(const char *name)
{
    PlayerDiagnostics diagnostics;
    size_t index;
    file_length = 12;
    if (strcmp(name, "pause-resume") == 0) {
        control_scenario = 1;
    } else if (strcmp(name, "replay") == 0) {
        control_scenario = 2;
    } else if (strcmp(name, "volume") == 0) {
        control_scenario = 3;
    } else if (strcmp(name, "library") == 0) {
        control_scenario = 4;
    } else if (strcmp(name, "scan-throttle") == 0) {
        control_scenario = 9;
    } else if (strcmp(name, "rescan-recovery") == 0) {
        control_scenario = 10;
        fail_open = true;
        card_missing = true;
        sd_fault_latched = true;
    } else if (strcmp(name, "stop-replay") == 0) {
        control_scenario = 5;
    } else if (strcmp(name, "switch-active") == 0) {
        control_scenario = 6;
    } else if (strcmp(name, "stop-paused") == 0) {
        control_scenario = 7;
    } else if (strcmp(name, "metadata-timeout-replay") == 0) {
        control_scenario = 8;
    } else if (strcmp(name, "audio-before-metadata") == 0) {
        control_scenario = 11;
        file_length = 3U * 3072U;
    } else if (strcmp(name, "seek-active") == 0) {
        control_scenario = 12;
    } else if (strcmp(name, "seek-paused") == 0) {
        control_scenario = 13;
        file_length = 24;
    } else if (strcmp(name, "seek-paused-eof") == 0) {
        control_scenario = 14;
    } else if (strcmp(name, "seek-paused-resume-mid-io") == 0) {
        control_scenario = 16;
        file_length = 24;
    } else if (strcmp(name, "helix-seek") == 0) {
        control_scenario = 15;
    } else if (strcmp(name, "play-start-offset") == 0) {
        control_scenario = 17;
    } else if (strcmp(name, "play-start-eof") == 0) {
        control_scenario = 18;
    } else if (strcmp(name, "play-start-supersede") == 0) {
        control_scenario = 19;
        file_length = 6U * 3072U;
        read_chunk = 2048U;
    } else if (strcmp(name, "helix-start-offset") == 0) {
        control_scenario = 20;
    } else if (strcmp(name, "playlist-rescan-clear") == 0) {
        control_scenario = 21;
    } else if (strcmp(name, "wav-playback") == 0) {
        control_scenario = 22;
    } else if (strcmp(name, "audio-controls") == 0) {
        control_scenario = 23;
    } else if (strcmp(name, "usb-card-reader") == 0) {
        control_scenario = 24;
    } else if (strcmp(name, "multiformat-playback") == 0) {
        control_scenario = 25;
    } else if (strcmp(name, "flac-seek") == 0) {
        control_scenario = 26;
    } else if (strcmp(name, "m4a-ape-playback-seek") == 0) {
        control_scenario = 27;
    } else if (strcmp(name, "metadata-ring-pump") == 0) {
        control_scenario = 28;
        file_length = 20U * 3072U;
    } else if (strcmp(name, "metadata-abort-switch") == 0) {
        control_scenario = 29;
        file_length = 20U * 3072U;
    } else if (strcmp(name, "net-pcm") == 0) {
        control_scenario = 30;
    } else if (strcmp(name, "net-stream-mp3") == 0) {
        control_scenario = 31;
        build_net_mp3_stream_payload();
    } else if (strcmp(name, "net-stream-wav") == 0) {
        control_scenario = 32;
        build_net_wav_stream_payload();
    } else if (strcmp(name, "net-stream-mp3-junk-limit") == 0) {
        control_scenario = 33;
        build_net_mp3_big_junk_payload(20480U);
    } else if (strcmp(name, "net-stream-mp3-resync6k") == 0) {
        control_scenario = 34;
        build_net_mp3_big_junk_payload(6000U);
    } else if (strcmp(name, "net-stream-mp3-eof-rebuffer") == 0) {
        control_scenario = 35;
        build_net_mp3_stream_payload();
    } else if (strcmp(name, "stop-superseded") == 0) {
        control_scenario = 36;
    } else if (strcmp(name, "sd-rw-lock") == 0) {
        control_scenario = 37;
    } else if (strcmp(name, "sd-rw-cancel-init") == 0) {
        control_scenario = 38;
    } else if (strcmp(name, "open-io-recovery") == 0) {
        sd_fault_latched = true;
    } else if (strcmp(name, "short-read") == 0) {
        read_chunk = 2;
    } else if (strcmp(name, "single-frame") == 0) {
        file_length = 4;
    } else if (strcmp(name, "empty") == 0) {
        file_length = 0;
    } else if (strcmp(name, "missing") == 0) {
        fail_open = true;
    } else if (strcmp(name, "read-error") == 0) {
        file_length = sizeof file_data;
        fail_read_after_start = true;
    } else if (strcmp(name, "truncated") == 0) {
        file_length = 13;
    } else if (strcmp(name, "missed-dma") == 0) {
        file_length = 40;
        skip_dma_during_decode = true;
    } else if (strcmp(name, "decoder-error") == 0) {
        fail_decode = true;
    } else if (strcmp(name, "stop-error") == 0) {
        fail_stop = true;
    } else if (strcmp(name, "notify-error") == 0) {
        notification_failure = true;
    } else if (strcmp(name, "hardware-error") == 0) {
        hardware_failure = true;
    } else if (strcmp(name, "bad-tag") == 0) {
        bad_tag = true;
    } else if (strcmp(name, "start-error") == 0) {
        fail_start = true;
    } else if (strcmp(name, "init-read-error") == 0) {
        file_length = sizeof file_data;
        fail_read_during_init = true;
    }
    memset(file_data, 0x55, sizeof file_data);
#ifdef PLAYER_USE_HELIX
    if (control_scenario == 15 || control_scenario == 20) {
        size_t f;
        size_t bytes = mp3_fixture(file_data, sizeof file_data, 44100, 2, 128, false, 0);
        assert(bytes == 417);
        for (f = 1; f < 6; ++f) {
            memcpy(file_data + f * bytes, file_data, bytes);
        }
        file_length = 6 * bytes;
        /* Inject false sync words inside mid-frame 2 (seek at 2050 ms lands at byte 854). */
        file_data[860] = 0xFFU;
        file_data[861] = 0xE4U;
        file_data[870] = 0xFFU;
        file_data[871] = 0xFBU;
        file_data[872] = 0x90U;
        file_data[873] = 0x00U;
    } else {
        size_t bytes = mp3_fixture(file_data + 4094, sizeof file_data - 4094,
                                   44100, 2, 128, false, 0);
        assert(bytes == 417);
        memcpy(file_data + 4094 + bytes, file_data + 4094, bytes);
        file_length = 4094 + 2 * bytes;
    }
#endif
    if (strcmp(name, "audio-before-metadata") == 0) {
        /* Rapid PLAY supersedes pending PLAY before scheduler starts, then audio starts before metadata_load. */
        assert(player_init(NULL));
        assert(player_request(PLAYER_COMMAND_PLAY, "skipped.mp3", 0) == PLAYER_CONTROL_OK);
        assert(player_request(PLAYER_COMMAND_PLAY, "demo.mp3", 0) == PLAYER_CONTROL_OK);
    } else if (control_scenario == 17) {
        assert(player_init(NULL));
        assert(player_request(PLAYER_COMMAND_PLAY, "demo.mp3", 4000U) == PLAYER_CONTROL_OK);
        assert(player_request(PLAYER_COMMAND_PLAY, "demo.mp3", 2000U) == PLAYER_CONTROL_OK);
    } else if (control_scenario == 18) {
        assert(player_init(NULL));
        assert(player_request(PLAYER_COMMAND_PLAY, "demo.mp3", 7000U) == PLAYER_CONTROL_OK);
    } else if (control_scenario == 19) {
        assert(player_init(NULL));
        assert(player_request(PLAYER_COMMAND_PLAY, "demo.mp3", 3000U) == PLAYER_CONTROL_OK);
    } else if (control_scenario == 20) {
        assert(player_init(NULL));
        assert(player_request(PLAYER_COMMAND_PLAY, "demo.mp3", 2050U) == PLAYER_CONTROL_OK);
    } else if (control_scenario == 22) {
        assert(player_init(NULL));
        assert(player_request(PLAYER_COMMAND_PLAY, "tone22k.wav", 20U) == PLAYER_CONTROL_OK);
    } else if (control_scenario == 23) {
        assert(player_init(NULL));
        assert(player_request((PlayerCommand)99, NULL, 0U) == PLAYER_CONTROL_INVALID);
        assert(player_request(PLAYER_COMMAND_EQ, NULL, 5U) == PLAYER_CONTROL_INVALID);
        assert(player_request(PLAYER_COMMAND_ROUTE, NULL, 3U) == PLAYER_CONTROL_INVALID);
        assert(player_request(PLAYER_COMMAND_MUTE, NULL, 2U) == PLAYER_CONTROL_INVALID);
        assert(player_request(PLAYER_COMMAND_EQ, NULL, AUDIO_EQ_BASS) == PLAYER_CONTROL_OK);
        assert(player_request(PLAYER_COMMAND_ROUTE, NULL, AUDIO_ROUTE_SPEAKER) ==
               PLAYER_CONTROL_OK);
        assert(player_request(PLAYER_COMMAND_MUTE, NULL, 1U) == PLAYER_CONTROL_OK);
    } else if (control_scenario == 24) {
        assert(player_init(NULL));
        assert(player_request(PLAYER_COMMAND_USB_MSC, NULL, 2U) == PLAYER_CONTROL_INVALID);
        assert(player_request(PLAYER_COMMAND_USB_MSC, NULL, 0U) == PLAYER_CONTROL_OK);
        assert(player_scan_library() == PLAYER_CONTROL_OK);
        assert(player_request(PLAYER_COMMAND_USB_MSC, NULL, 1U) == PLAYER_CONTROL_BUSY);
    } else if (control_scenario == 25) {
        assert(player_init("test.flac"));
    } else if (control_scenario == 26) {
        assert(player_init("seek.flac"));
    } else if (control_scenario == 27) {
        assert(player_init("seek.m4a"));
    } else if (control_scenario == 30) {
        int16_t dummy[4] = {0};
        NetPcmRingStats stats;
        assert(player_init(NULL));
        assert(player_net_pcm_ring() == NULL);
        assert(player_net_pcm_free_frames() == 0U);
        assert(player_net_pcm_fill_pct() == 0U);
        assert(player_net_pcm_write(dummy, 2U) == 0U);
        player_net_pcm_get_stats(&stats);
        assert(stats.target_frames == 0U && stats.used_frames == 0U);
        assert(player_request(PLAYER_COMMAND_NET_PCM, "UDP", 16000U) == PLAYER_CONTROL_INVALID);
        assert(player_net_pcm_configure(2304U, true));
        assert(player_request(PLAYER_COMMAND_STOP, NULL, 0U) == PLAYER_CONTROL_OK);
        assert(player_request(PLAYER_COMMAND_NET_PCM, "UDP", 48000U) == PLAYER_CONTROL_OK);
    } else if (control_scenario == 31) {
        assert(player_init(NULL));
        assert(player_net_stream_free() == 0U);
        assert(player_net_stream_push(net_stream_payload, 100U) == 0U);
        assert(player_request(PLAYER_COMMAND_NET_STREAM, "ICY",
                              PLAYER_NET_STREAM_PARAM(TRACK_CODEC_FLAC, 2U, 44100U)) == PLAYER_CONTROL_INVALID);
        assert(player_request(PLAYER_COMMAND_STOP, NULL, 0U) == PLAYER_CONTROL_OK);
        assert(player_request(PLAYER_COMMAND_NET_STREAM, "ICY",
                              PLAYER_NET_STREAM_PARAM(TRACK_CODEC_MP3, 0U, 0U)) == PLAYER_CONTROL_OK);
    } else if (control_scenario == 32) {
        assert(player_init(NULL));
        assert(player_request(PLAYER_COMMAND_NET_STREAM, "ICY",
                              PLAYER_NET_STREAM_PARAM(TRACK_CODEC_WAV, 0U, 44100U)) == PLAYER_CONTROL_INVALID);
        assert(player_request(PLAYER_COMMAND_NET_STREAM, "ICY",
                              PLAYER_NET_STREAM_PARAM(TRACK_CODEC_WAV, 3U, 44100U)) == PLAYER_CONTROL_INVALID);
        assert(player_request(PLAYER_COMMAND_NET_STREAM, "ICY",
                              PLAYER_NET_STREAM_PARAM(TRACK_CODEC_WAV, 2U, 16001U)) == PLAYER_CONTROL_INVALID);
        assert(player_request(PLAYER_COMMAND_NET_STREAM, "ICY",
                              PLAYER_NET_STREAM_PARAM(TRACK_CODEC_WAV, 2U, 44100U)) == PLAYER_CONTROL_OK);
    } else if (control_scenario == 33 || control_scenario == 34 || control_scenario == 35) {
        assert(player_init(NULL));
        assert(player_request(PLAYER_COMMAND_NET_STREAM, "ICY",
                              PLAYER_NET_STREAM_PARAM(TRACK_CODEC_MP3, 0U, 0U)) == PLAYER_CONTROL_OK);
    } else if (control_scenario == 36) {
        assert(player_init(NULL));
        assert(player_request(PLAYER_COMMAND_STOP, NULL, 0U) == PLAYER_CONTROL_OK);
        assert(player_request(PLAYER_COMMAND_PLAY, "demo.mp3", 0U) == PLAYER_CONTROL_OK);
        assert(player_request(PLAYER_COMMAND_STOP, NULL, 0U) == PLAYER_CONTROL_BUSY);
    } else if (control_scenario == 37) {
        assert(player_init(NULL));
    } else if (control_scenario == 38) {
        assert(player_init("demo.mp3"));
        player_get_diagnostics(&diagnostics);
        assert(diagnostics.state == PLAYER_STARTING && diagnostics.command_pending);
        assert(player_sd_rw_begin(0U));
        assert(player_sd_rw_active());
        player_get_diagnostics(&diagnostics);
        assert(diagnostics.state == PLAYER_STOPPED && !diagnostics.command_pending);
        player_sd_rw_end();
        assert(!player_sd_rw_active());
    } else if (strcmp(name, "unsupported-wav") == 0) {
        assert(player_init("unsupported.wav"));
    } else {
        assert(player_init(control_scenario == 4 || control_scenario == 9 || control_scenario == 21 ?
                           NULL : "demo.mp3"));
    }
    if (control_scenario == 4 || control_scenario == 9 || control_scenario == 21) {
        PlaylistInfo info;
        PlaylistFolderEntry subs[4];
        uint16_t tracks[4];
        uint32_t total_subs = 99U;
        uint32_t direct_count = 99U;
        assert(player_playlist_count() == 0U);
        assert(!player_playlist_info(0U, &info));
        assert(player_playlist_tracks(0U, tracks, 4U) == 0U);
        assert(player_find_track_by_hash(playlist_path_hash("demo.mp3")) == -1);
        assert(player_scan_library() == PLAYER_CONTROL_OK);
        assert(player_playlist_count() == 0U);
        assert(!player_playlist_info(0U, &info));
        assert(player_playlist_tracks(0U, tracks, 4U) == 0U);
        assert(player_find_track_by_hash(playlist_path_hash("demo.mp3")) == -1);
        player_list_folder("0:", &total_subs, 0U, subs, 4U, tracks, &direct_count, 4U);
        assert(total_subs == 0U && direct_count == 0U);
        assert(player_request(PLAYER_COMMAND_PLAY, "demo.mp3", 0) == PLAYER_CONTROL_BUSY);
    } else if (control_scenario == 12) {
        /* Reject seek before playback is active / seekable. */
        assert(player_request(PLAYER_COMMAND_SEEK, NULL, 1000U) == PLAYER_CONTROL_INVALID);
    }
    execute();
    player_get_diagnostics(&diagnostics);
    assert(!opened);
    if (control_scenario == 33) {
        assert(diagnostics.state == PLAYER_ERROR && led);
        assert(diagnostics.first_error.code == PLAYER_ERROR_DECODER);
        assert(diagnostics.first_error.source == PLAYER_SOURCE_DECODER);
#ifdef PLAYER_USE_HELIX
        assert(diagnostics.first_error.detail == -10002);
#endif
        assert(diagnostics.audio_source == PLAYER_AUDIO_SOURCE_SD);
        assert(starts == 0U && track_open_calls == 0U);
        assert(net_big_push_offset <= net_big_payload_len);
    } else if (control_scenario != 0) {
        assert(diagnostics.state == PLAYER_STOPPED && !led);
        assert(diagnostics.first_error.code == PLAYER_ERROR_NONE);
        if (control_scenario < 30 || control_scenario == 34) {
            assert(diagnostics.underruns == 0);
        }
        assert(!diagnostics.command_pending && !diagnostics.seeking);
        if (control_scenario == 9) {
            static const ScanStep expected_steps[] = {
                SCAN_STEP_UNMOUNT, SCAN_STEP_SD_RESET, SCAN_STEP_LIBRARY_SCAN
            };
            PlayerLibrary library;
            player_get_library(&library);
            assert(scan_sequence_count == 3U &&
                   memcmp(scan_sequence, expected_steps, sizeof expected_steps) == 0);
            if (delay_1ms_calls != 2U) {
                fprintf(stderr, "Expected 2 scan os_delay_ms(1U) calls, got %u\n",
                        (unsigned int)delay_1ms_calls);
            }
            assert(delay_1ms_calls == 2U && ticks == 2U);
            assert(library.status == LIBRARY_READY && library.count == 33U);
            assert(playlist_scans == 1U && player_playlist_count() == 1U);
            {
                PlaylistFolderEntry subs[4];
                uint16_t direct[4] = {99U, 99U, 99U, 99U};
                uint32_t counts[AUDIO_FORMAT_COUNT];
                uint32_t total_subs = 0U;
                uint32_t direct_count = 0U;
                player_library_format_counts(counts);
                assert(counts[AUDIO_FORMAT_MP3] == 1U);
                assert(counts[AUDIO_FORMAT_FLAC] == 1U);
                assert(counts[AUDIO_FORMAT_M4A] == 1U);
                assert(counts[AUDIO_FORMAT_WAV] == 0U &&
                       counts[AUDIO_FORMAT_AIFF] == 0U &&
                       counts[AUDIO_FORMAT_APE] == 0U);
                assert(player_find_track_by_hash(playlist_path_hash("0:/jazz/blue.mp3")) == 0);
                player_list_folder("0:", &total_subs, 0U, subs, 4U, direct, &direct_count, 4U);
                assert(total_subs == 2U && direct_count == 1U && direct[0] == 2U);
                assert(strcmp(subs[0].name, "Jazz") == 0 &&
                       strcmp(subs[0].path, "0:/Jazz") == 0 &&
                       subs[0].track_count == 1U);
                assert(strcmp(subs[1].name, "Rock") == 0 &&
                       strcmp(subs[1].path, "0:/Rock") == 0 &&
                       subs[1].track_count == 1U);
                player_list_folder("0:/Jazz", &total_subs, 0U, subs, 4U, direct, &direct_count, 4U);
                assert(total_subs == 0U && direct_count == 1U && direct[0] == 0U);
                player_list_folder_filtered("0:", AUDIO_FORMAT_FLAC,
                                            &total_subs, 0U, subs, 4U, direct, &direct_count, 4U);
                assert(total_subs == 1U && direct_count == 0U);
                assert(strcmp(subs[0].name, "Rock") == 0 && subs[0].track_count == 1U);
                player_list_folder_filtered("0:", AUDIO_FORMAT_M4A,
                                            &total_subs, 0U, subs, 4U, direct, &direct_count, 4U);
                assert(total_subs == 0U && direct_count == 1U && direct[0] == 2U);
            }
            assert(starts == 0 && stops == 0 && played_count == 0);
        } else if (control_scenario == 10) {
            static const ScanStep expected_steps[] = {
                SCAN_STEP_UNMOUNT, SCAN_STEP_SD_RESET, SCAN_STEP_LIBRARY_SCAN,
                SCAN_STEP_UNMOUNT, SCAN_STEP_SD_RESET, SCAN_STEP_LIBRARY_SCAN
            };
            PlayerLibrary library;
            player_get_library(&library);
            assert(scan_sequence_count == 6U &&
                   memcmp(scan_sequence, expected_steps, sizeof expected_steps) == 0);
            assert(library.status == LIBRARY_READY && library.count == 1U &&
                   library.error == 0U && library.generation == 2U);
            assert(replay_requested && starts == 1 && stops == 1 && played_count == 3);
            assert(played[0] == 1 && played[1] == 2 && played[2] == 3);
            assert(diagnostics.generation == 2U &&
                   diagnostics.previous_error.code == PLAYER_ERROR_STORAGE &&
                   player_get_metadata() != NULL);
        } else if (control_scenario == 8) {
            assert(replay_requested && metadata_calls == 2 && starts == 1 && stops == 1 && played_count == 3);
            assert(diagnostics.generation == 2 && diagnostics.previous_error.code == PLAYER_ERROR_STORAGE);
        } else if (control_scenario == 11) {
            assert(metadata_saw_audio_running && metadata_calls == 1U);
            assert(starts == 1U && stops == 1U && diagnostics.first_error.code == PLAYER_ERROR_NONE);
        } else if (control_scenario == 12) {
            static const uint32_t expected[] = {1, 1, 2};
            assert(seek_requested && seek_verified && diagnostics.completed);
            assert(diagnostics.generation == 1U && metadata_calls == 1U && seek_calls == 1U);
            assert(starts == 1U && reprimes == 1U && stops == 1U);
            assert(played_count == 3U && memcmp(played, expected, sizeof expected) == 0);
            assert(diagnostics.played_frames == 3U * 1152U && diagnostics.decoded_frames == 5U);
            assert(diagnostics.consumed_frames == (2000ULL * 44100ULL) / 1000ULL + 2ULL * 1152ULL);
            assert(player_request(PLAYER_COMMAND_SEEK, NULL, 1000U) == PLAYER_CONTROL_INVALID);
        } else if (control_scenario == 13 || control_scenario == 16) {
            static const uint32_t expected[] = {1, 1, 2, 3};
            assert(pause_requested && seek_requested && resumed && diagnostics.completed);
            assert(diagnostics.generation == 1U && metadata_calls == 1U && seek_calls == 1U);
            assert(starts == 1U && reprimes == 1U && stops == 1U);
            assert(played_count == 4U && memcmp(played, expected, sizeof expected) == 0);
            assert(diagnostics.played_frames == 4U * 1152U);
            assert(diagnostics.consumed_frames == (3000ULL * 44100ULL) / 1000ULL + 3ULL * 1152ULL);
        } else if (control_scenario == 14) {
            assert(pause_requested && seek_requested && resumed && diagnostics.completed);
            assert(diagnostics.generation == 1U && metadata_calls == 1U && seek_calls == 1U);
            assert(starts == 1U && reprimes == 1U && stops == 1U);
            assert(played_count == 1U && played[0] == 1U);
            assert(diagnostics.played_frames == 1152U);
            assert(diagnostics.consumed_frames == (6000ULL * 44100ULL) / 1000ULL);
        } else if (control_scenario == 15) {
            assert(seek_requested && diagnostics.completed);
            assert(diagnostics.generation == 1U && metadata_calls == 1U && seek_calls == 1U);
            assert(starts == 1U && reprimes == 1U && stops == 1U);
            assert(diagnostics.played_frames == 4U * 1152U);
            assert(diagnostics.consumed_frames == (2050ULL * 44100ULL) / 1000ULL + 3ULL * 1152ULL);
        } else if (control_scenario == 17) {
            static const uint32_t expected[] = {1, 2, 1, 2, 3};
            assert(seek_verified && replay_requested && diagnostics.completed);
            assert(diagnostics.generation == 2U && seek_calls == 1U && prestart_seek_calls == 1U);
            assert(starts == 2U && reprimes == 0U && stops == 2U);
            assert(played_count == 5U && memcmp(played, expected, sizeof expected) == 0);
            assert(diagnostics.played_frames == 3U * 1152U && diagnostics.decoded_frames == 3U);
            assert(diagnostics.consumed_frames == 3ULL * 1152ULL && !diagnostics.seekable);
        } else if (control_scenario == 18) {
            assert(seek_verified && diagnostics.completed);
            assert(diagnostics.generation == 1U && seek_calls == 1U && prestart_seek_calls == 1U);
            assert(starts == 1U && reprimes == 0U && stops == 1U);
            assert(played_count == 0U && diagnostics.played_frames == 0U && diagnostics.decoded_frames == 0U);
            assert(diagnostics.sample_rate == 44100U);
            assert(diagnostics.consumed_frames == (6000ULL * 44100ULL) / 1000ULL);
        } else if (control_scenario == 19) {
            assert(terminal_command_sent && replay_requested && pause_requested);
            assert(!diagnostics.completed && diagnostics.generation == 3U);
            assert(starts == 1U && reprimes == 0U && stops == 1U);
            assert(seek_calls == 3U && prestart_seek_calls == 3U && played_count == 2U);
        } else if (control_scenario == 20) {
            assert(diagnostics.completed && diagnostics.generation == 1U && metadata_calls == 1U);
            assert(seek_calls == 1U && prestart_seek_calls == 1U);
            assert(starts == 1U && reprimes == 0U && stops == 1U);
            assert(diagnostics.decoded_frames == 3U && diagnostics.played_frames == 3U * 1152U);
            assert(diagnostics.consumed_frames == (2050ULL * 44100ULL) / 1000ULL + 3ULL * 1152ULL);
        } else if (control_scenario == 21) {
            static const ScanStep expected_steps[] = {
                SCAN_STEP_UNMOUNT, SCAN_STEP_SD_RESET, SCAN_STEP_LIBRARY_SCAN,
                SCAN_STEP_UNMOUNT, SCAN_STEP_SD_RESET, SCAN_STEP_LIBRARY_SCAN
            };
            assert(replay_requested && scans_requested == 1U);
            assert(scan_sequence_count == 6U &&
                   memcmp(scan_sequence, expected_steps, sizeof expected_steps) == 0);
            assert(starts == 0U && stops == 0U && played_count == 0U);
        } else if (control_scenario == 22) {
            SpectrumSnapshot spec;
            player_get_spectrum(&spec);
            assert(multi_stage == 10U && diagnostics.completed && diagnostics.generation == 4U);
            assert(starts == 4U && stops == 4U && reprimes == 1U);
            assert(spectrum_all_zero(&spec));
        } else if (control_scenario == 23) {
            SpectrumSnapshot spec;
            player_get_spectrum(&spec);
            assert(multi_stage == 5U && diagnostics.completed && diagnostics.generation == 1U);
            assert(diagnostics.eq_preset == AUDIO_EQ_VOCAL && current_eq == AUDIO_EQ_VOCAL);
            assert(diagnostics.output_route == AUDIO_ROUTE_BOTH &&
                   current_route == AUDIO_ROUTE_BOTH);
            assert(!diagnostics.muted && !current_muted && diagnostics.volume == 72U);
            assert(eq_calls == 3U && route_calls == 2U && mute_calls == 2U);
            assert(spectrum_all_zero(&spec));
        } else if (control_scenario == 24) {
            static const ScanStep expected_steps[] = {
                SCAN_STEP_UNMOUNT, SCAN_STEP_SD_RESET, SCAN_STEP_LIBRARY_SCAN,
                SCAN_STEP_UNMOUNT, SCAN_STEP_SD_RESET,
                SCAN_STEP_UNMOUNT, SCAN_STEP_SD_RESET, SCAN_STEP_LIBRARY_SCAN
            };
            assert(multi_stage == 7U && diagnostics.completed && diagnostics.generation == 1U);
            assert(!diagnostics.usb_msc.active && usb_starts == 1U && usb_stops == 1U);
            assert(sd_write_calls == 1U && sd_read_calls == 1U && usb_complete_ok_calls == 2U);
            assert(scan_sequence_count == 8U &&
                   memcmp(scan_sequence, expected_steps, sizeof expected_steps) == 0);
            assert(starts == 1U && stops == 1U && played_count == 3U);
            assert(played[0] == 1U && played[1] == 2U && played[2] == 3U);
        } else if (control_scenario == 25) {
            assert(multi_stage == 3U && diagnostics.completed && diagnostics.generation == 3U);
            assert(diagnostics.codec == TRACK_CODEC_WAV_EXT && diagnostics.sample_rate == 44100U);
            assert(starts == 3U && stops == 3U);
        } else if (control_scenario == 26) {
            assert(multi_stage == 3U && diagnostics.completed && diagnostics.generation == 2U);
            assert(diagnostics.codec == TRACK_CODEC_FLAC && diagnostics.sample_rate == 44100U);
            assert(seek_calls == 2U && prestart_seek_calls == 1U && reprimes == 1U);
            assert(starts == 2U && stops == 2U);
        } else if (control_scenario == 27) {
            assert(multi_stage == 5U && diagnostics.completed && diagnostics.generation == 3U);
            assert(diagnostics.codec == TRACK_CODEC_APE && diagnostics.sample_rate == 44100U);
            assert(seek_calls == 3U && prestart_seek_calls == 1U && reprimes == 2U);
            assert(starts == 3U && stops == 3U);
        } else if (control_scenario == 28) {
            assert(metadata_saw_audio_running && metadata_calls == 1U);
            assert(metadata_yield_calls == 16U && metadata_slices_completed == 16U);
            assert(!metadata_aborted_early && player_get_metadata() != NULL);
            assert(diagnostics.completed && diagnostics.first_error.code == PLAYER_ERROR_NONE);
            assert(diagnostics.underruns == 0U && diagnostics.min_ring_bytes > 0U);
            assert(played_count == 20U && starts == 1U && stops == 1U);
        } else if (control_scenario == 29) {
            assert(metadata_saw_audio_running && metadata_aborted_early);
            assert(metadata_slices_completed < 6U && metadata_calls == 2U);
            assert(terminal_command_sent && diagnostics.generation == 2U);
            assert(diagnostics.completed && diagnostics.first_error.code == PLAYER_ERROR_NONE);
            assert(player_get_metadata() != NULL && starts == 2U && stops == 2U);
        } else if (control_scenario == 30) {
            assert(multi_stage == 11U && diagnostics.generation == 4U);
            assert(diagnostics.audio_source == PLAYER_AUDIO_SOURCE_SD);
            assert(diagnostics.first_error.code == PLAYER_ERROR_NONE);
            assert(track_open_calls == 1U);
        } else if (control_scenario == 31) {
            assert(multi_stage == 11U && diagnostics.generation == 3U);
            assert(diagnostics.audio_source == PLAYER_AUDIO_SOURCE_SD);
            assert(diagnostics.first_error.code == PLAYER_ERROR_NONE);
            assert(track_open_calls == 0U);
        } else if (control_scenario == 32) {
            assert(multi_stage == 9U && diagnostics.generation == 2U);
            assert(diagnostics.audio_source == PLAYER_AUDIO_SOURCE_SD);
            assert(diagnostics.first_error.code == PLAYER_ERROR_NONE);
            assert(track_open_calls == 0U);
        } else if (control_scenario == 34) {
            assert(multi_stage == 1U && diagnostics.generation == 1U);
            assert(diagnostics.audio_source == PLAYER_AUDIO_SOURCE_SD);
            assert(diagnostics.first_error.code == PLAYER_ERROR_NONE);
            assert(track_open_calls == 0U);
            assert(diagnostics.decoded_frames >= 2U);
        } else if (control_scenario == 35) {
            assert(multi_stage == 4U && diagnostics.generation == 1U);
            assert(diagnostics.audio_source == PLAYER_AUDIO_SOURCE_SD);
            assert(diagnostics.first_error.code == PLAYER_ERROR_NONE);
            assert(track_open_calls == 0U);
        } else if (control_scenario == 36) {
            static const uint32_t expected[] = {1, 2, 3};
            assert(diagnostics.completed && diagnostics.generation == 1U);
            assert(diagnostics.audio_source == PLAYER_AUDIO_SOURCE_SD);
            assert(starts == 1U && stops == 1U && played_count == 3U);
            assert(memcmp(played, expected, sizeof expected) == 0);
        } else if (control_scenario == 37) {
            assert(multi_stage == 6U && !player_sd_rw_active());
            assert(diagnostics.state == PLAYER_STOPPED);
            assert(diagnostics.first_error.code == PLAYER_ERROR_NONE);
            assert(starts == 2U && stops == 2U && usb_starts == 1U && usb_stops == 1U);
        } else if (control_scenario == 38) {
            assert(!player_sd_rw_active());
            assert(diagnostics.state == PLAYER_STOPPED && !diagnostics.command_pending);
            assert(diagnostics.first_error.code == PLAYER_ERROR_NONE);
            assert(starts == 0U && stops == 0U && track_open_calls == 0U);
        } else if (control_scenario == 5 || control_scenario == 6) {
            static const uint32_t expected[] = {1, 1, 2, 3};
            assert(terminal_command_sent && starts == 2 && stops == 2 && played_count == 4);
            assert(memcmp(played, expected, sizeof expected) == 0);
            assert(diagnostics.consumed_frames == 3456);
        } else if (control_scenario == 7) {
            assert(terminal_command_sent && starts == 1 && stops == 1 && played_count == 1);
            assert(diagnostics.consumed_frames == 1152 && !diagnostics.completed);
        } else if (control_scenario == 2) {
            static const uint32_t expected[] = {1, 2, 3, 1, 2, 3};
            assert(replay_requested && starts == 2 && stops == 2);
            assert(diagnostics.generation == 2 && diagnostics.completed);
            assert(played_count == 6 && memcmp(played, expected, sizeof expected) == 0);
        } else {
            assert(starts == 1 && stops == 1 && played_count == 3);
            assert(played[0] == 1 && played[1] == 2 && played[2] == 3);
            if (control_scenario == 1) {
                assert(pause_requested && resumed && paused_played == 1152);
            } else if (control_scenario == 3) {
                assert(volume == 67 && diagnostics.volume == 67);
            } else {
                static const ScanStep expected_steps[] = {
                    SCAN_STEP_UNMOUNT, SCAN_STEP_SD_RESET, SCAN_STEP_LIBRARY_SCAN
                };
                assert(scan_sequence_count == 3U &&
                       memcmp(scan_sequence, expected_steps, sizeof expected_steps) == 0);
                assert(replay_requested && player_get_metadata() != NULL);
            }
        }
    } else if (strcmp(name, "normal") == 0 || strcmp(name, "short-read") == 0 ||
        strcmp(name, "single-frame") == 0 || strcmp(name, "buffered-resync") == 0 ||
        strcmp(name, "open-io-recovery") == 0) {
        uint32_t expected = strcmp(name, "single-frame") == 0 ? 1U :
                            strcmp(name, "buffered-resync") == 0 ? 2U : 3U;
        assert(diagnostics.state == PLAYER_STOPPED && !led);
        assert(diagnostics.first_error.code == PLAYER_ERROR_NONE);
        if (strcmp(name, "open-io-recovery") == 0) {
            static const ScanStep expected_steps[] = {
                SCAN_STEP_UNMOUNT, SCAN_STEP_SD_RESET
            };
            assert(scan_sequence_count == 2U &&
                   memcmp(scan_sequence, expected_steps, sizeof expected_steps) == 0);
        }
        assert(starts == 1 && stops == 1 && played_count == expected);
        assert(stop_sequence == expected + 1U);
        assert(diagnostics.played_frames == expected * 1152U);
        assert(diagnostics.decoded_frames == expected);
        assert(diagnostics.input_channels == 2 && diagnostics.min_bitrate == 128000);
        assert(diagnostics.max_bitrate ==
               (strcmp(name, "buffered-resync") == 0 || expected == 1 ? 128000U : 160000U));
        for (index = 0; index < played_count; ++index) {
            assert(played[index] == index + 1);
        }
    } else {
        assert(diagnostics.state == PLAYER_ERROR && led);
        assert(diagnostics.first_error.code != PLAYER_ERROR_NONE);
        if (strcmp(name, "empty") == 0 || strcmp(name, "missing") == 0 ||
            strcmp(name, "decoder-error") == 0) {
            assert(starts == 0);
        }
        if (strcmp(name, "read-error") == 0) {
            assert(reader_failed && starts == 1 && refills == refills_at_failure);
            assert(diagnostics.first_error.code == PLAYER_ERROR_STORAGE);
        }
        if (strcmp(name, "missed-dma") == 0) {
            assert(injected && diagnostics.underruns != 0);
        }
        if (strcmp(name, "truncated") == 0) {
            assert(diagnostics.first_error.code == PLAYER_ERROR_TRUNCATED);
        }
        if (strcmp(name, "stop-error") == 0) {
            assert(diagnostics.last_error.source == PLAYER_SOURCE_AUDIO_STOP);
        }
        if (strcmp(name, "hardware-error") == 0) {
            assert(diagnostics.first_error.code == PLAYER_ERROR_AUDIO);
            assert(diagnostics.underruns == 0);
        }
        if (strcmp(name, "bad-tag") == 0) {
            assert(starts == 0 && diagnostics.first_error.code == PLAYER_ERROR_METADATA);
            assert(diagnostics.first_error.source == PLAYER_SOURCE_TAG);
        }
        if (strcmp(name, "start-error") == 0) {
            assert(starts == 0 && stops == 1);
            assert(diagnostics.first_error.source == PLAYER_SOURCE_AUDIO_START);
        }
        if (strcmp(name, "init-read-error") == 0) {
            assert(reader_failed && starts == 0 && stops == 1 && refills == 0);
            assert(diagnostics.first_error.code == PLAYER_ERROR_STORAGE);
            assert(diagnostics.first_error.source == PLAYER_SOURCE_READ);
        }
        if (strcmp(name, "unsupported-wav") == 0) {
            assert(starts == 0U && stops == 0U);
            assert(diagnostics.first_error.code == PLAYER_ERROR_DECODER);
            assert(diagnostics.first_error.source == PLAYER_SOURCE_DECODER);
            assert(diagnostics.first_error.detail == -10001);
        }
    }
    DeleteFiber(tasks[0].fiber);
    DeleteFiber(tasks[1].fiber);
    assert(ConvertFiberToThread());
    printf("PASS: player %s\n", name);
}

int main(int argc, char **argv)
{
    static const char *cases[] = {
#ifdef PLAYER_USE_HELIX
        "buffered-resync", "helix-seek", "helix-start-offset", "wav-playback",
        "net-stream-mp3", "net-stream-mp3-junk-limit", "net-stream-mp3-resync6k",
        "net-stream-mp3-eof-rebuffer"
#else
        "normal", "short-read", "single-frame", "empty", "missing", "read-error",
        "truncated", "missed-dma", "decoder-error", "stop-error", "notify-error",
        "hardware-error", "bad-tag", "start-error", "init-read-error",
        "pause-resume", "replay", "volume", "library", "scan-throttle",
        "rescan-recovery", "stop-replay", "switch-active", "stop-paused",
        "metadata-timeout-replay", "audio-before-metadata", "open-io-recovery",
        "seek-active", "seek-paused", "seek-paused-eof", "seek-paused-resume-mid-io",
        "play-start-offset", "play-start-eof", "play-start-supersede",
        "playlist-rescan-clear", "unsupported-wav", "wav-playback", "audio-controls",
        "usb-card-reader", "multiformat-playback", "flac-seek", "m4a-ape-playback-seek",
        "metadata-ring-pump", "metadata-abort-switch",
        "net-pcm", "net-stream-mp3", "net-stream-wav",
        "net-stream-mp3-junk-limit", "net-stream-mp3-resync6k",
        "net-stream-mp3-eof-rebuffer", "stop-superseded", "sd-rw-lock", "sd-rw-cancel-init"
#endif
    };
    size_t index;
    bool failed = false;
    _set_error_mode(_OUT_TO_STDERR);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    if (argc == 2) {
        scenario(argv[1]);
        return 0;
    }
    for (index = 0; index < sizeof cases / sizeof cases[0]; ++index) {
        intptr_t code = _spawnl(_P_WAIT, argv[0], argv[0], cases[index], (char *)NULL);
        if (code != 0) {
            fprintf(stderr, "FAIL: player %s (exit %lld)\n", cases[index], (long long)code);
            failed = true;
        }
    }
    return failed ? 1 : 0;
}
