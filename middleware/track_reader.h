#ifndef TRACK_READER_H
#define TRACK_READER_H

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

/* Reader-task only. Close after failed opens too; close is idempotent. */
TrackReadResult track_mount(void);
TrackReadResult track_ensure_mounted(void);
TrackReadResult track_unmount(void);
void track_note_fs_error(uint32_t error);
TrackReadResult track_open(const char *path);
TrackReadResult track_read(uint8_t *dst, size_t capacity, size_t *count);
TrackReadResult track_close(void);
uint32_t track_last_error(void);

#endif
