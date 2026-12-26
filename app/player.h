#ifndef PLAYER_H
#define PLAYER_H

#include <stdbool.h>
#include <stdint.h>
#include "audio_format.h"
#include "audio_out.h"
#include "sd_diskio.h"
#include "library.h"
#include "net_pcm_ring.h"
#include "playlist.h"
#include "spectrum.h"
#include "track_metadata.h"
#include "track_reader.h"
#include "usb_msc_device.h"

typedef enum {
    PLAYER_STARTING,
    PLAYER_PLAYING,
    PLAYER_DRAINING,
    PLAYER_STOPPED,
    PLAYER_ERROR,
    PLAYER_PAUSED
} PlayerState;

typedef enum {
    PLAYER_AUDIO_SOURCE_SD = 0,
    PLAYER_AUDIO_SOURCE_NET_PCM = 1,
    PLAYER_AUDIO_SOURCE_NET_STREAM = 2
} PlayerAudioSource;

typedef enum {
    PLAYER_COMMAND_PLAY,
    PLAYER_COMMAND_PAUSE,
    PLAYER_COMMAND_RESUME,
    PLAYER_COMMAND_STOP,
    PLAYER_COMMAND_VOLUME,
    PLAYER_COMMAND_SEEK,
    PLAYER_COMMAND_EQ,
    PLAYER_COMMAND_EQ_BAND,
    PLAYER_COMMAND_BALANCE,
    PLAYER_COMMAND_ROUTE,
    PLAYER_COMMAND_MUTE,
    PLAYER_COMMAND_USB_MSC,
    PLAYER_COMMAND_NET_PCM,
    PLAYER_COMMAND_NET_STREAM
} PlayerCommand;

/* Pack PLAYER_COMMAND_NET_STREAM value: codec [31:24], channels [23:20], sample_rate [19:0]. */
#define PLAYER_NET_STREAM_PARAM(codec, channels, rate) \
    ((((uint32_t)(codec) & 0xFFU) << 24) | \
     (((uint32_t)(channels) & 0x0FU) << 20) | \
     ((uint32_t)(rate) & 0xFFFFFU))
#define PLAYER_NET_STREAM_CODEC(param)    ((TrackCodec)(((uint32_t)(param) >> 24) & 0xFFU))
#define PLAYER_NET_STREAM_CHANNELS(param) ((uint8_t)(((uint32_t)(param) >> 20) & 0x0FU))
#define PLAYER_NET_STREAM_RATE(param)     ((uint32_t)((uint32_t)(param) & 0xFFFFFU))

typedef enum {
    PLAYER_CONTROL_OK,
    PLAYER_CONTROL_BUSY,
    PLAYER_CONTROL_INVALID
} PlayerControlResult;

typedef enum {
    PLAYER_ERROR_NONE,
    PLAYER_ERROR_ARGUMENT,
    PLAYER_ERROR_OS,
    PLAYER_ERROR_STORAGE,
    PLAYER_ERROR_DECODER,
    PLAYER_ERROR_EMPTY,
    PLAYER_ERROR_TRUNCATED,
    PLAYER_ERROR_AUDIO,
    PLAYER_ERROR_DEADLINE,
    PLAYER_ERROR_METADATA
} PlayerError;

typedef enum {
    PLAYER_SOURCE_NONE,
    PLAYER_SOURCE_CONFIG,
    PLAYER_SOURCE_OS,
    PLAYER_SOURCE_OPEN,
    PLAYER_SOURCE_READ,
    PLAYER_SOURCE_CLOSE,
    PLAYER_SOURCE_DECODER,
    PLAYER_SOURCE_AUDIO_INIT,
    PLAYER_SOURCE_AUDIO_START,
    PLAYER_SOURCE_AUDIO_REFILL,
    PLAYER_SOURCE_AUDIO_STOP,
    PLAYER_SOURCE_TAG
} PlayerSource;

typedef struct {
    PlayerError code;
    PlayerSource source;
    int32_t detail;
} PlayerFault;

typedef struct {
    PlayerState state;
    PlayerFault first_error;
    PlayerFault last_error;
    uint32_t decoded_frames;
    uint32_t played_frames;
    uint32_t dma_sequence;
    uint32_t underruns;
    uint32_t storage_errors;
    uint32_t decoder_errors;
    uint32_t min_ring_bytes;
    uint32_t max_refill_cycles;
    uint32_t max_copy_cycles;
    uint32_t sample_rate;
    uint32_t input_channels;
    uint32_t min_bitrate;
    uint32_t max_bitrate;
    uint32_t isr_error;
    AudioOutDiagnostics audio;
    SdDiskDiagnostics sd;
    uint32_t generation;
    uint32_t volume;
    bool completed;
    bool command_pending;
    PlayerFault previous_error;
    uint64_t consumed_frames;
    uint32_t duration_ms;
    bool seekable;
    bool seeking;
    TrackCodec codec;
    uint32_t source_sample_rate;
    AudioEqPreset eq_preset;
    int8_t custom_eq_bands[AUDIO_EQ_BANDS];
    int8_t stereo_balance;
    AudioOutputRoute output_route;
    bool muted;
    UsbMscStatus usb_msc;
    uint64_t track_path_hash;
    PlayerAudioSource audio_source;
} PlayerDiagnostics;

typedef struct {
    LibraryStatus status;
    uint32_t count;
    uint32_t error;
    uint32_t generation;
} PlayerLibrary;

/* Startup-only: initialize once before os_start; the path is copied. */
bool player_init(const char *path);
/* Task-only; accepted commands are asynchronous; PLAY and SEEK supersede matching pending requests.
 * player_request(PLAYER_COMMAND_PLAY, path, start_ms): value is initial seek offset in ms (0 = start of file). */
PlayerControlResult player_request(PlayerCommand command, const char *path, uint32_t value);
PlayerControlResult player_scan_library(void);
void player_get_library(PlayerLibrary *snapshot);
void player_library_format_counts(uint32_t counts[AUDIO_FORMAT_COUNT]);
bool player_library_path(uint32_t index, char *path, size_t capacity);
int32_t player_find_track_by_hash(uint64_t path_hash);
void player_list_folder_filtered(const char *folder, AudioFormat format_filter,
                                 uint32_t *total_subfolders, uint32_t subfolder_offset,
                                 PlaylistFolderEntry *subfolders, uint32_t subfolder_capacity,
                                 uint16_t *direct_tracks, uint32_t *direct_track_count,
                                 uint32_t direct_track_capacity);
void player_list_folder(const char *folder,
                        uint32_t *total_subfolders, uint32_t subfolder_offset,
                        PlaylistFolderEntry *subfolders, uint32_t subfolder_capacity,
                        uint16_t *direct_tracks, uint32_t *direct_track_count,
                        uint32_t direct_track_capacity);
uint32_t player_playlist_count(void);
bool player_playlist_info(uint32_t index, PlaylistInfo *info);
uint32_t player_playlist_tracks(uint32_t index, uint16_t *tracks, uint32_t capacity);
/* Borrowed metadata; the UI clears image references before accepting a new track. */
const TrackMetadata *player_get_metadata(void);
void player_reader_task(void *argument);
void player_audio_task(void *argument);
/* Task-only snapshot; inspect the retained state directly when the CPU is halted. */
void player_get_diagnostics(PlayerDiagnostics *snapshot);
void player_get_spectrum(SpectrumSnapshot *snapshot);

/* Gated NET_PCM APIs (safe while SD decoders own decoder_sdram). */
NetPcmRing *player_net_pcm_ring(void);
bool player_net_pcm_configure(uint32_t target_frames, bool drift_enabled);
uint32_t player_net_pcm_write(const int16_t *pcm, uint32_t frames);
void player_net_pcm_write_silence(uint32_t frames);
uint32_t player_net_pcm_free_frames(void);
uint8_t player_net_pcm_fill_pct(void);
void player_net_pcm_get_stats(NetPcmRingStats *out);

/* Gated NET_STREAM APIs (safe while SD reader owns the encoded ring). */
size_t player_net_stream_free(void);
size_t player_net_stream_push(const uint8_t *data, size_t len);
void player_net_stream_eof(bool error);

/* Exclusive SD RW access (stops playback and parks player_reader_task). */
bool player_sd_rw_begin(uint32_t timeout_ms);
/* Non-destructive acquire: succeeds only if already idle/parked, never stops playback. */
bool player_sd_rw_try_begin(void);
void player_sd_rw_end(void);
bool player_sd_rw_active(void);

#endif
