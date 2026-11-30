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
    TRACK_IO_ERROR
} TrackReadResult;

typedef struct {
    uint32_t sample_rate;
    uint32_t duration_ms;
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

#endif
