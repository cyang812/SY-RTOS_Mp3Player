#ifndef TRACK_READER_H
#define TRACK_READER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    TRACK_OK,
    TRACK_EOF,
    TRACK_NO_MEDIA,
    TRACK_NOT_FOUND,
    TRACK_BAD_TAG,
    TRACK_IO_ERROR,
    TRACK_NO_SPACE
} TrackReadResult;

typedef enum {
    TRACK_CODEC_MP3 = 0,
    TRACK_CODEC_WAV = 1,
    TRACK_CODEC_UNSUPPORTED = 2,
    TRACK_CODEC_WAV_EXT = 3,
    TRACK_CODEC_AIFF = 4,
    TRACK_CODEC_FLAC = 5,
    TRACK_CODEC_M4A = 6,
    TRACK_CODEC_APE = 7
} TrackCodec;

typedef struct {
    TrackCodec codec;
    uint32_t sample_rate;        /* output DAC rate: 32000, 44100, or 48000 */
    uint32_t source_sample_rate; /* native file rate: 8000..48000 */
    uint32_t duration_ms;
    uint32_t bitrate_bps;
    uint16_t channels;           /* 1 or 2 for WAV (0 if unknown before MP3 decode) */
    uint16_t bits_per_sample;    /* 16 for WAV */
    uint16_t block_align;
    uint16_t max_block_size;     /* FLAC STREAMINFO max block size (0 if N/A) */
    uint64_t total_samples;      /* FLAC STREAMINFO total samples (0 if unknown/N/A) */
    bool seekable;
} TrackStreamInfo;

/* Reader-task only. Close after failed opens too; close is idempotent. */
TrackReadResult track_mount(void);
TrackReadResult track_ensure_mounted(void);
TrackReadResult track_unmount(void);
void track_note_fs_error(uint32_t error);
TrackReadResult track_open(const char *path);
TrackReadResult track_read(uint8_t *dst, size_t capacity, size_t *count);
void track_get_stream_info(TrackStreamInfo *info);
TrackReadResult track_seek_ms(uint32_t target_ms, uint32_t *landed_ms);
TrackReadResult track_close(void);
uint32_t track_last_error(void);

/* Exclusive SD RW owner only (hold player_sd_rw_begin()). */
bool track_sd_get_space(uint64_t *free_bytes, uint64_t *total_bytes);
TrackReadResult track_sd_mkdir(const char *path);
TrackReadResult track_sd_open_write(const char *path);
TrackReadResult track_sd_write(const uint8_t *data, size_t len, size_t *written);
TrackReadResult track_sd_close_write(bool sync);
TrackReadResult track_sd_unlink(const char *path);
TrackReadResult track_sd_rename(const char *old_path, const char *new_path);

#endif
