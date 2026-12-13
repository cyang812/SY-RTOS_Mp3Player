#include "player.h"
#include <assert.h>
#include <stddef.h>
#include <string.h>
#include "audio_decoder.h"
#include "board.h"
#include "mp3_stream.h"
#include "os.h"
#include "player_config.h"
#include "stream_buffer.h"
#include "track_reader.h"
#include "text_encoding.h"
#include "wav_stream.h"

#define EVENT_DATA  1U
#define EVENT_SPACE 2U
#define EVENT_DMA   4U
#define EVENT_STOP  8U
#define EVENT_CONTROL 16U
#define EVENT_START 32U
#define EVENT_SCAN 64U
#define EVENT_SEEK 128U
#define EVENT_USB 256U
#define REFILL_GUARD (PLAYER_PCM_FRAMES / 4U + 32U)
#define WAV_BLOCK_BYTES (PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS * sizeof(int16_t))
#define DECODER_INPUT_CAPACITY \
    (WAV_BLOCK_BYTES > PLAYER_INPUT_CAPACITY ? WAV_BLOCK_BYTES : PLAYER_INPUT_CAPACITY)

typedef enum { PCM_READY, PCM_END, PCM_FAILED, PCM_CANCELLED } PcmResult;

typedef struct {
    bool valid[2];
    bool exhausted;
    bool drain_target_set;
    uint32_t drain_target;
    uint32_t handled;
    uint32_t last_dma_tick;
} PlaybackRuntime;

static OsMutex shared;
static OsEventFlags events;
static StreamBuffer ring;
static uint8_t encoded[PLAYER_RING_CAPACITY];
static uint8_t read_buffer[PLAYER_STORAGE_CHUNK];
static uint8_t input[DECODER_INPUT_CAPACITY];
static int16_t prime[2][PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS];
static char track_path[PLAYER_PATH_CAPACITY];
static char requested_path[PLAYER_PATH_CAPACITY];
static PlayerCommand requested_command;
static uint32_t requested_value;
static bool command_pending;
static bool volume_pending;
static uint32_t requested_volume;
static bool eq_pending;
static AudioEqPreset requested_eq;
static bool custom_eq_pending;
static int8_t requested_custom_eq[AUDIO_EQ_BANDS];
static bool balance_pending;
static int8_t requested_balance;
static bool route_pending;
static AudioOutputRoute requested_route;
static bool mute_pending;
static bool requested_mute;
static bool reader_active;
static PlayerState resume_state;
static bool scan_pending;
static bool usb_active;
static bool usb_start_pending;
static bool usb_stop_pending;
static PlayerLibrary library_snapshot;
static uint32_t library_format_counts[AUDIO_FORMAT_COUNT];
static PlaylistCatalog playlist_catalog;
static bool metadata_ready;
static unsigned int metadata_slot;
#ifdef __ICCARM__
#pragma location = ".sdram"
__no_init
#endif
static LibraryIndex library_index;
#ifdef __ICCARM__
#pragma location = ".sdram"
__no_init
#endif
static TrackMetadata track_metadata[2];
static size_t input_used;
static uint32_t stream_rate;
static TrackStreamInfo probed_stream_info;
static TrackStreamInfo active_stream_info;
static TrackCodec active_codec;
static WavStream wav_decoder;
static SpectrumSnapshot spectrum_state;
static uint32_t initial_seek_ms;
static bool initialized;
static bool reader_eof;
static bool reader_error;
static bool stop_requested;
static bool audio_attempted;
static uint32_t seek_epoch;
static uint32_t reader_epoch;
static uint32_t seek_target_ms;
static uint32_t seek_landed_ms;
static uint32_t seek_resync_bytes;
static bool seek_pending;
static bool synced_since_seek;
static volatile uint32_t isr_error;
static volatile uint32_t fatal_stop_result;
static volatile PlayerDiagnostics diagnostics;

static void require_os(OsResult value)
{
    if (value != OS_SUCCESS) {
        isr_error = (uint32_t)value;
        fatal_stop_result = (uint32_t)audio_out_stop();
        board_fail_stop(0x400U + (uint32_t)value);
    }
}

static void lock_shared(void)
{
    require_os(os_mutex_lock(&shared, OS_WAIT_FOREVER));
}

static void unlock_shared(void)
{
    require_os(os_mutex_unlock(&shared));
}

static void record_locked(PlayerError code, PlayerSource source, int32_t detail)
{
    PlayerFault fault;
    fault.code = code;
    fault.source = source;
    fault.detail = detail;
    if (diagnostics.first_error.code == PLAYER_ERROR_NONE) {
        diagnostics.first_error = fault;
    }
    diagnostics.last_error = fault;
}

static void record_error(PlayerError code, PlayerSource source, int32_t detail)
{
    lock_shared();
    record_locked(code, source, detail);
    if (code == PLAYER_ERROR_DEADLINE) {
        diagnostics.underruns++;
    }
    if (code == PLAYER_ERROR_DECODER || code == PLAYER_ERROR_TRUNCATED) {
        diagnostics.decoder_errors++;
    }
    unlock_shared();
}

static OsResult await_events(uint32_t mask, uint32_t timeout)
{
    uint32_t matched;
    OsResult value = os_event_wait(&events, mask, OS_EVENT_ANY, true, timeout, &matched);
    if (value != OS_SUCCESS && value != OS_TIMEOUT) {
        require_os(value);
    }
    return value;
}

static bool valid_output_rate(uint32_t rate)
{
    return rate == 32000U || rate == 44100U || rate == 48000U;
}

static bool has_audio_controls_locked(void)
{
    return volume_pending || eq_pending || custom_eq_pending ||
           balance_pending || route_pending || mute_pending;
}

static bool usb_session_busy_locked(void)
{
    return usb_active || usb_start_pending || usb_stop_pending;
}

static void refresh_command_pending_locked(void)
{
    diagnostics.command_pending = command_pending || has_audio_controls_locked();
}

static bool service_audio_controls(void)
{
    for (;;) {
        bool do_vol = false;
        uint32_t vol_val = 0U;
        bool do_eq = false;
        AudioEqPreset eq_val = AUDIO_EQ_FLAT;
        bool do_custom_eq = false;
        int8_t custom_eq_val[AUDIO_EQ_BANDS];
        bool do_balance = false;
        int8_t balance_val = 0;
        bool do_route = false;
        AudioOutputRoute route_val = AUDIO_ROUTE_HEADPHONE;
        bool do_mute = false;
        bool mute_val = false;
        AudioOutResult result = AUDIO_OUT_OK;

        lock_shared();
        if (volume_pending) {
            do_vol = true;
            vol_val = requested_volume;
            volume_pending = false;
        } else if (eq_pending) {
            do_eq = true;
            eq_val = requested_eq;
            eq_pending = false;
        } else if (custom_eq_pending) {
            do_custom_eq = true;
            memcpy(custom_eq_val, requested_custom_eq, sizeof custom_eq_val);
            custom_eq_pending = false;
        } else if (balance_pending) {
            do_balance = true;
            balance_val = requested_balance;
            balance_pending = false;
        } else if (route_pending) {
            do_route = true;
            route_val = requested_route;
            route_pending = false;
        } else if (mute_pending) {
            do_mute = true;
            mute_val = requested_mute;
            mute_pending = false;
        }
        refresh_command_pending_locked();
        unlock_shared();

        if (!do_vol && !do_eq && !do_custom_eq && !do_balance && !do_route && !do_mute) {
            return true;
        }
        if (do_vol) {
            result = audio_out_volume(vol_val);
            if (result == AUDIO_OUT_OK) {
                lock_shared();
                diagnostics.volume = vol_val;
                unlock_shared();
            }
        } else if (do_eq) {
            result = audio_out_set_eq(eq_val);
            if (result == AUDIO_OUT_OK) {
                lock_shared();
                diagnostics.eq_preset = eq_val;
                unlock_shared();
            }
        } else if (do_custom_eq) {
            result = audio_out_set_custom_eq(custom_eq_val);
            if (result == AUDIO_OUT_OK) {
                size_t band;
                lock_shared();
                for (band = 0U; band < AUDIO_EQ_BANDS; ++band) {
                    diagnostics.custom_eq_bands[band] = custom_eq_val[band];
                }
                unlock_shared();
            }
        } else if (do_balance) {
            result = audio_out_set_balance(balance_val);
            if (result == AUDIO_OUT_OK) {
                lock_shared();
                diagnostics.stereo_balance = balance_val;
                unlock_shared();
            }
        } else if (do_route) {
            result = audio_out_set_route(route_val);
            if (result == AUDIO_OUT_OK) {
                lock_shared();
                diagnostics.output_route = route_val;
                unlock_shared();
            }
        } else {
            result = audio_out_set_mute(mute_val);
            if (result == AUDIO_OUT_OK) {
                lock_shared();
                diagnostics.muted = mute_val;
                if (mute_val) {
                    spectrum_reset(&spectrum_state);
                }
                unlock_shared();
            }
        }
        if (result != AUDIO_OUT_OK) {
            record_error(PLAYER_ERROR_AUDIO, PLAYER_SOURCE_AUDIO_START, (int32_t)result);
            return false;
        }
    }
}

static void publish_spectrum_block(const int16_t *pcm, SpectrumSnapshot *local_spec)
{
    bool muted;
    lock_shared();
    muted = diagnostics.muted;
    unlock_shared();
    if (muted) {
        return;
    }
    spectrum_analyze_block(pcm, PLAYER_PCM_FRAMES, stream_rate, local_spec);
    lock_shared();
    if (!diagnostics.muted && diagnostics.state != PLAYER_PAUSED && !stop_requested) {
        local_spec->sequence = spectrum_state.sequence + 1U;
        spectrum_state = *local_spec;
    }
    unlock_shared();
}

static void refresh_audio_statistics(void)
{
    AudioOutDiagnostics value;
    audio_out_get_diagnostics(&value);
    lock_shared();
    diagnostics.max_refill_cycles = value.max_refill_cycles;
    diagnostics.max_copy_cycles = value.max_copy_cycles;
    unlock_shared();
}

static void finish_player(void)
{
    bool failed;
    lock_shared();
    stop_requested = true;
    unlock_shared();
    require_os(os_event_set(&events, EVENT_STOP | EVENT_SPACE | EVENT_DATA));
    if (audio_attempted) {
        AudioOutResult stopped = audio_out_stop();
        if (stopped != AUDIO_OUT_OK) {
            record_error(PLAYER_ERROR_AUDIO, PLAYER_SOURCE_AUDIO_STOP, (int32_t)stopped);
        }
    }
    for (;;) {
        bool active;
        lock_shared();
        active = reader_active;
        unlock_shared();
        if (!active) {
            break;
        }
        if (await_events(EVENT_DATA, 10000U) == OS_TIMEOUT) {
            require_os(OS_TIMEOUT);
        }
    }
    refresh_audio_statistics();
    lock_shared();
    diagnostics.seeking = false;
    spectrum_reset(&spectrum_state);
    failed = diagnostics.first_error.code != PLAYER_ERROR_NONE;
    diagnostics.state = failed ? PLAYER_ERROR : PLAYER_STOPPED;
    unlock_shared();
    board_led_set(failed);
}

bool player_init(const char *path)
{
    PlayerDiagnostics initial = {PLAYER_STARTING};
    size_t length = 0;
    OsResult value;
    assert(!initialized);
    diagnostics = initial;
    diagnostics.state = PLAYER_STARTING;
    diagnostics.min_ring_bytes = PLAYER_RING_CAPACITY;
    diagnostics.volume = 40U;
    diagnostics.eq_preset = AUDIO_EQ_FLAT;
    diagnostics.output_route = AUDIO_ROUTE_HEADPHONE;
    diagnostics.muted = false;
    volume_pending = false;
    eq_pending = false;
    custom_eq_pending = false;
    memset(requested_custom_eq, 0, sizeof requested_custom_eq);
    balance_pending = false;
    requested_balance = 0;
    route_pending = false;
    mute_pending = false;
    usb_active = false;
    usb_start_pending = false;
    usb_stop_pending = false;
    memset(&probed_stream_info, 0, sizeof probed_stream_info);
    active_codec = TRACK_CODEC_MP3;
    wav_stream_reset(&wav_decoder);
    spectrum_reset(&spectrum_state);
    if (path != NULL) {
        while (length < sizeof track_path && path[length] != '\0') {
            length++;
        }
    }
    if (path != NULL && (length == 0 || length == sizeof track_path || !text_utf8_valid(path, length))) {
        record_locked(PLAYER_ERROR_ARGUMENT, PLAYER_SOURCE_CONFIG, -1);
        diagnostics.state = PLAYER_ERROR;
        return false;
    }
    if (path != NULL) {
        memcpy(requested_path, path, length + 1U);
        requested_command = PLAYER_COMMAND_PLAY;
        requested_value = 0U;
        command_pending = true;
        diagnostics.command_pending = true;
    } else {
        requested_value = 0U;
        diagnostics.state = PLAYER_STOPPED;
    }
    initial_seek_ms = 0U;
    stream_buffer_init(&ring, encoded, sizeof encoded);
    value = os_mutex_init(&shared, OS_MUTEX_NORMAL);
    if (value == OS_SUCCESS) {
        value = os_event_init(&events, command_pending ? EVENT_CONTROL : 0U);
    }
    if (value != OS_SUCCESS) {
        record_locked(PLAYER_ERROR_OS, PLAYER_SOURCE_OS, (int32_t)value);
        diagnostics.state = PLAYER_ERROR;
        return false;
    }
    initialized = true;
    return true;
}

PlayerControlResult player_request(PlayerCommand command, const char *path, uint32_t value)
{
    size_t length = 0;
    PlayerControlResult result = PLAYER_CONTROL_OK;
    bool is_audio_ctrl;
    bool supersedes;
    uint32_t signal_mask = 0U;
    if (!initialized || (unsigned int)command > (unsigned int)PLAYER_COMMAND_USB_MSC) {
        return PLAYER_CONTROL_INVALID;
    }
    if (command == PLAYER_COMMAND_PLAY) {
        if (path == NULL) {
            return PLAYER_CONTROL_INVALID;
        }
        while (length < sizeof requested_path && path[length] != '\0') {
            length++;
        }
        if (length == 0 || length == sizeof requested_path || !text_utf8_valid(path, length)) {
            return PLAYER_CONTROL_INVALID;
        }
    } else if (command == PLAYER_COMMAND_VOLUME && value > 100U) {
        return PLAYER_CONTROL_INVALID;
    } else if (command == PLAYER_COMMAND_EQ && value > (uint32_t)AUDIO_EQ_CUSTOM) {
        return PLAYER_CONTROL_INVALID;
    } else if (command == PLAYER_COMMAND_EQ_BAND &&
               ((value >> 8U) >= AUDIO_EQ_BANDS || (value & 0xFFU) > 24U)) {
        return PLAYER_CONTROL_INVALID;
    } else if (command == PLAYER_COMMAND_BALANCE && value > 24U) {
        return PLAYER_CONTROL_INVALID;
    } else if (command == PLAYER_COMMAND_ROUTE && value > (uint32_t)AUDIO_ROUTE_BOTH) {
        return PLAYER_CONTROL_INVALID;
    } else if (command == PLAYER_COMMAND_MUTE && value > 1U) {
        return PLAYER_CONTROL_INVALID;
    } else if (command == PLAYER_COMMAND_USB_MSC && value > 1U) {
        return PLAYER_CONTROL_INVALID;
    }
    is_audio_ctrl = (command == PLAYER_COMMAND_VOLUME ||
                     command == PLAYER_COMMAND_EQ ||
                     command == PLAYER_COMMAND_EQ_BAND ||
                     command == PLAYER_COMMAND_BALANCE ||
                     command == PLAYER_COMMAND_ROUTE ||
                     command == PLAYER_COMMAND_MUTE);
    lock_shared();
    supersedes = (requested_command == PLAYER_COMMAND_PLAY && command == PLAYER_COMMAND_PLAY) ||
                 (requested_command == PLAYER_COMMAND_SEEK && command == PLAYER_COMMAND_SEEK);
    if (command == PLAYER_COMMAND_USB_MSC) {
        if (value == 0U) {
            if (usb_active || usb_start_pending) {
                usb_stop_pending = true;
                signal_mask = EVENT_USB;
            }
        } else if (diagnostics.state != PLAYER_STOPPED &&
                   diagnostics.state != PLAYER_ERROR) {
            result = PLAYER_CONTROL_INVALID;
        } else if (library_snapshot.status == LIBRARY_SCANNING || scan_pending ||
                   reader_active || command_pending || usb_stop_pending) {
            result = PLAYER_CONTROL_BUSY;
        } else if (!usb_active) {
            UsbMscStatus initial_usb = {0};
            initial_usb.active = true;
            usb_start_pending = true;
            usb_active = true;
            diagnostics.usb_msc = initial_usb;
            signal_mask = EVENT_USB;
        }
    } else if (library_snapshot.status == LIBRARY_SCANNING || scan_pending) {
        result = PLAYER_CONTROL_BUSY;
    } else if (is_audio_ctrl) {
        if (command == PLAYER_COMMAND_VOLUME) {
            requested_volume = value;
            volume_pending = true;
        } else if (command == PLAYER_COMMAND_EQ) {
            requested_eq = (AudioEqPreset)value;
            eq_pending = true;
        } else if (command == PLAYER_COMMAND_EQ_BAND) {
            uint32_t band = (value >> 8U);
            int8_t gain = (int8_t)((int32_t)(value & 0xFFU) - 12);
            if (!custom_eq_pending) {
                size_t i;
                for (i = 0U; i < AUDIO_EQ_BANDS; ++i) {
                    requested_custom_eq[i] = diagnostics.custom_eq_bands[i];
                }
            }
            requested_custom_eq[band] = gain;
            custom_eq_pending = true;
        } else if (command == PLAYER_COMMAND_BALANCE) {
            requested_balance = (int8_t)((int32_t)value - 12);
            balance_pending = true;
        } else if (command == PLAYER_COMMAND_ROUTE) {
            requested_route = (AudioOutputRoute)value;
            route_pending = true;
        } else {
            requested_mute = (value != 0U);
            mute_pending = true;
        }
        refresh_command_pending_locked();
        signal_mask = EVENT_CONTROL | EVENT_DATA | EVENT_SPACE;
    } else if ((command == PLAYER_COMMAND_PAUSE &&
         diagnostics.state != PLAYER_PLAYING && diagnostics.state != PLAYER_DRAINING) ||
        (command == PLAYER_COMMAND_RESUME && diagnostics.state != PLAYER_PAUSED) ||
        (command == PLAYER_COMMAND_SEEK &&
         ((diagnostics.state != PLAYER_PLAYING &&
           diagnostics.state != PLAYER_PAUSED &&
           diagnostics.state != PLAYER_DRAINING) ||
          !diagnostics.seekable))) {
        result = PLAYER_CONTROL_INVALID;
    } else if (usb_session_busy_locked() || (command_pending && !supersedes)) {
        result = PLAYER_CONTROL_BUSY;
    } else {
        requested_command = command;
        requested_value = value;
        if (command == PLAYER_COMMAND_PLAY) {
            memcpy(requested_path, path, length + 1U);
        }
        command_pending = true;
        refresh_command_pending_locked();
        if ((command == PLAYER_COMMAND_PLAY || command == PLAYER_COMMAND_STOP) &&
            reader_active) {
            stop_requested = true;
        }
        if (command == PLAYER_COMMAND_STOP && diagnostics.state != PLAYER_STOPPED) {
            stop_requested = true;
        }
        signal_mask = EVENT_CONTROL | EVENT_DATA | EVENT_SPACE;
    }
    unlock_shared();
    if (result == PLAYER_CONTROL_OK && signal_mask != 0U) {
        require_os(os_event_set(&events, signal_mask));
    }
    return result;
}

PlayerControlResult player_scan_library(void)
{
    PlayerControlResult result = PLAYER_CONTROL_OK;
    if (!initialized) {
        return PLAYER_CONTROL_INVALID;
    }
    lock_shared();
    if (command_pending || has_audio_controls_locked() || reader_active || scan_pending ||
        library_snapshot.status == LIBRARY_SCANNING || usb_session_busy_locked() ||
        (diagnostics.state != PLAYER_STOPPED && diagnostics.state != PLAYER_ERROR)) {
        result = PLAYER_CONTROL_BUSY;
    } else {
        scan_pending = true;
        library_snapshot.status = LIBRARY_SCANNING;
        library_snapshot.count = 0;
        library_snapshot.error = 0;
        library_snapshot.generation++;
    }
    unlock_shared();
    if (result == PLAYER_CONTROL_OK) {
        require_os(os_event_set(&events, EVENT_SCAN));
    }
    return result;
}

void player_get_library(PlayerLibrary *snapshot)
{
    assert(snapshot != NULL);
    lock_shared();
    *snapshot = library_snapshot;
    unlock_shared();
}

static bool library_ready_locked(void)
{
    return library_snapshot.status == LIBRARY_READY ||
           library_snapshot.status == LIBRARY_LIMIT;
}

void player_library_format_counts(uint32_t counts[AUDIO_FORMAT_COUNT])
{
    if (counts == NULL) {
        return;
    }
    memset(counts, 0, AUDIO_FORMAT_COUNT * sizeof counts[0]);
    if (!initialized) {
        return;
    }
    lock_shared();
    if (library_ready_locked()) {
        memcpy(counts, library_format_counts, sizeof library_format_counts);
    }
    unlock_shared();
}

bool player_library_path(uint32_t index, char *path, size_t capacity)
{
    bool available = false;
    if (path == NULL || capacity == 0) {
        return false;
    }
    lock_shared();
    if (library_snapshot.status != LIBRARY_SCANNING && index < library_snapshot.count) {
        const char *src = library_track_path(&library_index, index);
        if (src != NULL) {
            size_t len = strlen(src);
            if (len < capacity) {
                memcpy(path, src, len + 1U);
                available = true;
            }
        }
    }
    unlock_shared();
    return available;
}

int32_t player_find_track_by_hash(uint64_t path_hash)
{
    int32_t result = -1;
    if (!initialized || path_hash == 0ULL) {
        return -1;
    }
    lock_shared();
    if (library_ready_locked()) {
        result = playlist_find_track_by_hash(&library_index, path_hash);
    }
    unlock_shared();
    return result;
}

void player_list_folder_filtered(const char *folder, AudioFormat format_filter,
                                 uint32_t *total_subfolders, uint32_t subfolder_offset,
                                 PlaylistFolderEntry *subfolders, uint32_t subfolder_capacity,
                                 uint16_t *direct_tracks, uint32_t *direct_track_count,
                                 uint32_t direct_track_capacity)
{
    if (total_subfolders != NULL) {
        *total_subfolders = 0U;
    }
    if (direct_track_count != NULL) {
        *direct_track_count = 0U;
    }
    if (!initialized || folder == NULL) {
        return;
    }
    lock_shared();
    if (library_ready_locked()) {
        playlist_list_folder_filtered(&library_index, folder, format_filter,
                                      total_subfolders, subfolder_offset,
                                      subfolders, subfolder_capacity,
                                      direct_tracks, direct_track_count,
                                      direct_track_capacity);
    }
    unlock_shared();
}

void player_list_folder(const char *folder,
                        uint32_t *total_subfolders, uint32_t subfolder_offset,
                        PlaylistFolderEntry *subfolders, uint32_t subfolder_capacity,
                        uint16_t *direct_tracks, uint32_t *direct_track_count,
                        uint32_t direct_track_capacity)
{
    player_list_folder_filtered(folder, AUDIO_FORMAT_UNKNOWN,
                                total_subfolders, subfolder_offset,
                                subfolders, subfolder_capacity,
                                direct_tracks, direct_track_count,
                                direct_track_capacity);
}

uint32_t player_playlist_count(void)
{
    uint32_t count = 0U;
    if (!initialized) {
        return 0U;
    }
    lock_shared();
    if (library_ready_locked()) {
        count = playlist_catalog.count;
    }
    unlock_shared();
    return count;
}

bool player_playlist_info(uint32_t index, PlaylistInfo *info)
{
    bool available = false;
    if (info != NULL) {
        memset(info, 0, sizeof *info);
    }
    if (!initialized || info == NULL) {
        return false;
    }
    lock_shared();
    if (library_ready_locked() &&
        index < playlist_catalog.count &&
        index < PLAYLIST_MAX_COUNT) {
        *info = playlist_catalog.items[index];
        available = true;
    }
    unlock_shared();
    return available;
}

uint32_t player_playlist_tracks(uint32_t index, uint16_t *tracks, uint32_t capacity)
{
    uint32_t copied = 0U;
    if (!initialized || tracks == NULL || capacity == 0U) {
        return 0U;
    }
    lock_shared();
    if (library_ready_locked() &&
        index < playlist_catalog.count &&
        index < PLAYLIST_MAX_COUNT) {
        const PlaylistInfo *item = &playlist_catalog.items[index];
        uint32_t entry_limit = playlist_catalog.entry_count <= PLAYLIST_MAX_ENTRIES ?
                               playlist_catalog.entry_count : PLAYLIST_MAX_ENTRIES;
        if (item->start < entry_limit) {
            uint32_t avail = item->count;
            if (avail > entry_limit - item->start) {
                avail = entry_limit - item->start;
            }
            copied = avail < capacity ? avail : capacity;
            if (copied > 0U) {
                memcpy(tracks, &playlist_catalog.entries[item->start],
                       copied * sizeof tracks[0]);
            }
        }
    }
    unlock_shared();
    return copied;
}

const TrackMetadata *player_get_metadata(void)
{
    const TrackMetadata *result;
    lock_shared();
    result = metadata_ready ? &track_metadata[metadata_slot] : NULL;
    unlock_shared();
    return result;
}

static void scan_progress(void *context)
{
    uint32_t *steps = context;
    lock_shared();
    library_snapshot.count = library_index.count;
    unlock_shared();
    if (steps != NULL && (++(*steps) & 15U) == 0U) {
        os_delay_ms(1U);
    }
}

static void reader_failed(PlayerSource source, uint32_t detail)
{
    lock_shared();
    reader_error = true;
    if (source == PLAYER_SOURCE_TAG) {
        diagnostics.decoder_errors++;
        record_locked(PLAYER_ERROR_METADATA, source, (int32_t)detail);
    } else {
        diagnostics.storage_errors++;
        record_locked(PLAYER_ERROR_STORAGE, source, (int32_t)detail);
    }
    unlock_shared();
    require_os(os_event_set(&events, EVENT_DATA));
}

typedef struct {
    bool *stream_info_published;
    bool eof;
    bool failed;
} MetadataPumpState;

static bool publish_stream_info(bool *published);
static bool service_pending_seek(void);

static bool pump_audio_during_metadata(void *context)
{
    MetadataPumpState *pump = context;
    size_t pumped = 0U;

    if (pump == NULL) {
        return true;
    }
    while (pumped < PLAYER_RING_CAPACITY) {
        size_t space;
        size_t count = 0U;
        size_t written;
        bool stop;
        bool had_seek;
        bool retry_seek;
        TrackReadResult value;

        lock_shared();
        had_seek = seek_pending;
        unlock_shared();
        if (had_seek) {
            if (!service_pending_seek()) {
                lock_shared();
                pump->failed = reader_error;
                unlock_shared();
                return false;
            }
            pump->eof = false;
        }
        lock_shared();
        stop = stop_requested;
        space = stream_buffer_free(&ring);
        unlock_shared();
        if (stop) {
            return false;
        }
        if (pump->eof || space == 0U) {
            return true;
        }
        if (space > sizeof read_buffer) {
            space = sizeof read_buffer;
        }
        value = track_read(read_buffer, space, &count);
        if (value == TRACK_EOF) {
            if (!publish_stream_info(pump->stream_info_published)) {
                pump->failed = true;
                return false;
            }
            lock_shared();
            stop = stop_requested;
            retry_seek = seek_pending;
            if (!stop && !retry_seek && !reader_error) {
                reader_eof = true;
            }
            unlock_shared();
            if (stop || reader_error) {
                pump->failed = reader_error;
                return false;
            }
            if (retry_seek) {
                continue;
            }
            require_os(os_event_set(&events, EVENT_DATA));
            pump->eof = true;
            return true;
        }
        if (value != TRACK_OK) {
            reader_failed(PLAYER_SOURCE_READ, track_last_error());
            pump->failed = true;
            return false;
        }
        if (count == 0U || count > space) {
            reader_failed(PLAYER_SOURCE_READ, UINT32_MAX);
            pump->failed = true;
            return false;
        }
        if (!publish_stream_info(pump->stream_info_published)) {
            pump->failed = true;
            return false;
        }
        lock_shared();
        stop = stop_requested;
        retry_seek = seek_pending;
        written = (!stop && !retry_seek) ? stream_buffer_write(&ring, read_buffer, count) : count;
        unlock_shared();
        if (stop) {
            return false;
        }
        if (retry_seek) {
            continue;
        }
        if (written != count) {
            reader_failed(PLAYER_SOURCE_READ, UINT32_MAX);
            pump->failed = true;
            return false;
        }
        pumped += count;
        require_os(os_event_set(&events, EVENT_DATA));
    }
    return true;
}

static bool load_current_metadata(MetadataPumpState *pump)
{
    unsigned int slot;
    bool stop;
    bool loaded;
    lock_shared();
    stop = stop_requested;
    slot = metadata_slot ^ 1U;
    unlock_shared();
    if (stop) {
        return false;
    }
    loaded = metadata_load_ex(track_path, &track_metadata[slot],
                              pump != NULL ? pump_audio_during_metadata : NULL, pump);
    lock_shared();
    stop = stop_requested;
    if (loaded && !stop) {
        metadata_slot = slot;
        metadata_ready = true;
    }
    unlock_shared();
    return loaded && !stop;
}

static bool publish_stream_info(bool *published)
{
    TrackStreamInfo info;
    if (*published) {
        return true;
    }
    track_get_stream_info(&info);
    *published = true;
    if (info.codec == TRACK_CODEC_UNSUPPORTED) {
        lock_shared();
        reader_error = true;
        diagnostics.decoder_errors++;
        record_locked(PLAYER_ERROR_DECODER, PLAYER_SOURCE_DECODER, -10001);
        unlock_shared();
        require_os(os_event_set(&events, EVENT_DATA));
        return false;
    }
    lock_shared();
    probed_stream_info = info;
    diagnostics.codec = info.codec;
    if (info.source_sample_rate != 0U) {
        diagnostics.source_sample_rate = info.source_sample_rate;
    }
    diagnostics.duration_ms = info.duration_ms;
    diagnostics.seekable = info.seekable;
    unlock_shared();
    return true;
}

static bool service_pending_seek(void)
{
    for (;;) {
        uint32_t target_ms;
        uint32_t epoch;
        uint32_t landed_ms = 0;
        bool pending;
        bool stop;
        TrackReadResult seek_result;

        lock_shared();
        stop = stop_requested;
        pending = seek_pending;
        target_ms = seek_target_ms;
        epoch = seek_epoch;
        unlock_shared();
        if (stop || !pending) {
            return !stop;
        }
        seek_result = track_seek_ms(target_ms, &landed_ms);
        if (seek_result != TRACK_OK) {
            reader_failed(PLAYER_SOURCE_READ, track_last_error());
            return false;
        }
        lock_shared();
        stop = stop_requested;
        if (!stop && seek_epoch == epoch) {
            stream_buffer_init(&ring, encoded, sizeof encoded);
            reader_eof = false;
            seek_pending = false;
            seek_landed_ms = landed_ms;
            reader_epoch = epoch;
            unlock_shared();
            require_os(os_event_set(&events, EVENT_DATA));
            return true;
        }
        unlock_shared();
        if (stop) {
            return false;
        }
    }
}

static void read_track(void)
{
    TrackReadResult value;
    TrackReadResult closed;
    bool metadata_loaded = false;
    bool stream_info_published = false;
    bool stop;
    lock_shared();
    stop = stop_requested;
    unlock_shared();
    if (stop) {
        return;
    }
    value = track_open(track_path);
    if (value != TRACK_OK && value != TRACK_BAD_TAG && value != TRACK_NOT_FOUND) {
        lock_shared();
        stop = stop_requested;
        unlock_shared();
        if (!stop) {
            (void)track_close();
            (void)track_unmount();
            sd_diskio_reset();
            value = track_open(track_path);
        }
    }
    if (value != TRACK_OK) {
        reader_failed(value == TRACK_BAD_TAG ? PLAYER_SOURCE_TAG : PLAYER_SOURCE_OPEN,
                      track_last_error());
    }
    while (value == TRACK_OK) {
        size_t space;
        size_t count = 0;
        size_t written;
        bool retry_seek;
        if (!service_pending_seek()) {
            break;
        }
        lock_shared();
        stop = stop_requested;
        space = stream_buffer_free(&ring);
        unlock_shared();
        if (stop) {
            break;
        }
        if (space == 0) {
            /* Stream ring is full and audio task is primed; load metadata cooperatively while keeping ring full. */
            if (!metadata_loaded) {
                MetadataPumpState pump = { &stream_info_published, false, false };
                metadata_loaded = true;
                if (!load_current_metadata(&pump) || pump.failed) {
                    break;
                }
                if (pump.eof) {
                    for (;;) {
                        lock_shared();
                        stop = stop_requested;
                        retry_seek = seek_pending;
                        unlock_shared();
                        if (stop || retry_seek) {
                            break;
                        }
                        require_os(await_events(EVENT_STOP | EVENT_SEEK, OS_WAIT_FOREVER));
                    }
                    if (stop) {
                        break;
                    }
                    if (!service_pending_seek()) {
                        break;
                    }
                }
                continue;
            }
            require_os(await_events(EVENT_SPACE | EVENT_STOP | EVENT_SEEK, OS_WAIT_FOREVER));
            continue;
        }
        if (space > sizeof read_buffer) {
            space = sizeof read_buffer;
        }
        value = track_read(read_buffer, space, &count);
        if (value == TRACK_EOF) {
            if (!publish_stream_info(&stream_info_published)) {
                break;
            }
            if (!metadata_loaded && !reader_error) {
                metadata_loaded = true;
                if (!load_current_metadata(NULL)) {
                    break;
                }
            }
            lock_shared();
            stop = stop_requested;
            retry_seek = seek_pending;
            if (!stop && !retry_seek && !reader_error) {
                reader_eof = true;
            }
            unlock_shared();
            if (stop || reader_error) {
                break;
            }
            if (retry_seek) {
                value = TRACK_OK;
                continue;
            }
            require_os(os_event_set(&events, EVENT_DATA));
            for (;;) {
                lock_shared();
                stop = stop_requested;
                retry_seek = seek_pending;
                unlock_shared();
                if (stop || retry_seek) {
                    break;
                }
                require_os(await_events(EVENT_STOP | EVENT_SEEK, OS_WAIT_FOREVER));
            }
            if (stop) {
                break;
            }
            if (!service_pending_seek()) {
                break;
            }
            value = TRACK_OK;
            continue;
        }
        if (value != TRACK_OK) {
            reader_failed(PLAYER_SOURCE_READ, track_last_error());
            break;
        }
        if (count == 0 || count > space) {
            value = TRACK_IO_ERROR;
            reader_failed(PLAYER_SOURCE_READ, UINT32_MAX);
            break;
        }
        if (!publish_stream_info(&stream_info_published)) {
            break;
        }
        lock_shared();
        stop = stop_requested;
        retry_seek = seek_pending;
        written = (!stop && !retry_seek) ? stream_buffer_write(&ring, read_buffer, count) : count;
        unlock_shared();
        if (stop) {
            break;
        }
        if (retry_seek) {
            continue;
        }
        if (written != count) {
            reader_failed(PLAYER_SOURCE_READ, UINT32_MAX);
            break;
        }
        require_os(os_event_set(&events, EVENT_DATA));
    }
    closed = track_close();
    if (closed != TRACK_OK) {
        reader_failed(PLAYER_SOURCE_CLOSE, track_last_error());
    }
    lock_shared();
    if (reader_error) {
        reader_eof = false;
    }
    unlock_shared();
    require_os(os_event_set(&events, EVENT_DATA));
}

static void usb_notification(void *context)
{
    OsEventFlags *target = context;
    OsResult value = os_event_set_from_isr(target, EVENT_USB);
    if (value != OS_SUCCESS) {
        isr_error = (uint32_t)value;
    }
}

static void execute_library_scan(void)
{
    uint32_t scan_steps = 0;
    uint32_t format_counts[AUDIO_FORMAT_COUNT];
    uint32_t i;

    memset(format_counts, 0, sizeof format_counts);
    memset(&playlist_catalog, 0, sizeof playlist_catalog);
    (void)track_unmount();
    sd_diskio_reset();
    (void)library_scan(&library_index, "0:", scan_progress, &scan_steps);
    if (library_index.status == LIBRARY_READY ||
        library_index.status == LIBRARY_LIMIT) {
        uint32_t limit = library_index.count <= LIBRARY_MAX_TRACKS ?
                         library_index.count : LIBRARY_MAX_TRACKS;
        for (i = 0U; i < limit; ++i) {
            const char *p = library_track_path(&library_index, i);
            AudioFormat fmt = audio_format_from_path(p);
            if ((unsigned int)fmt < (unsigned int)AUDIO_FORMAT_COUNT) {
                format_counts[fmt]++;
            }
        }
        playlist_scan(&playlist_catalog, &library_index, "0:",
                      scan_progress, &scan_steps);
    }
    lock_shared();
    memcpy(library_format_counts, format_counts, sizeof library_format_counts);
    library_snapshot.status = library_index.status;
    library_snapshot.count = library_index.count;
    library_snapshot.error = library_index.error;
    unlock_shared();
}

static void service_usb_msc(void)
{
    UsbMscStatus cleared_usb = {0};
    uint32_t blocks = 0U;
    uint16_t sector_bytes = 0U;
    bool stop_now;
    bool media_ok;

    lock_shared();
    stop_now = usb_stop_pending;
    unlock_shared();

    if (!stop_now) {
        (void)track_unmount();
        sd_diskio_reset();
        media_ok = sd_diskio_media_info(&blocks, &sector_bytes) &&
                   sector_bytes == USB_MSC_SECTOR_BYTES &&
                   blocks > 0U;
        if (!usb_msc_device_start(media_ok ? blocks : 0U, media_ok,
                                  usb_notification, &events)) {
            lock_shared();
            usb_active = false;
            usb_stop_pending = false;
            diagnostics.usb_msc = cleared_usb;
            diagnostics.storage_errors++;
            record_locked(PLAYER_ERROR_STORAGE, PLAYER_SOURCE_OPEN, -1);
            diagnostics.state = PLAYER_ERROR;
            unlock_shared();
            board_led_set(true);
            return;
        }
        {
            UsbMscStatus st;
            usb_msc_device_get_status(&st);
            st.active = true;
            lock_shared();
            if (usb_active) {
                diagnostics.usb_msc = st;
            }
            unlock_shared();
        }
        for (;;) {
            UsbBotDiskOp op = USB_BOT_DISK_NONE;
            uint32_t lba = 0U;
            uint32_t sectors = 0U;
            uint8_t *buf = NULL;
            while (usb_msc_device_pending_io(&op, &lba, &sectors, &buf)) {
                bool ok = false;
                if (buf != NULL && sectors > 0U) {
                    if (op == USB_BOT_DISK_READ) {
                        ok = sd_diskio_read_blocks(lba, sectors, buf);
                    } else if (op == USB_BOT_DISK_WRITE) {
                        ok = sd_diskio_write_blocks(lba, sectors, buf);
                    }
                }
                usb_msc_device_complete_io(ok);
            }
            {
                UsbMscStatus st;
                usb_msc_device_get_status(&st);
                st.active = true;
                lock_shared();
                stop_now = usb_stop_pending;
                if (usb_active && !stop_now) {
                    diagnostics.usb_msc = st;
                }
                unlock_shared();
            }
            if (stop_now) {
                break;
            }
            (void)await_events(EVENT_USB, 100U);
        }
        usb_msc_device_stop();
    }

    lock_shared();
    usb_active = false;
    usb_stop_pending = false;
    diagnostics.usb_msc = cleared_usb;
    scan_pending = false;
    library_snapshot.status = LIBRARY_SCANNING;
    library_snapshot.count = 0;
    library_snapshot.error = 0;
    library_snapshot.generation++;
    unlock_shared();

    execute_library_scan();
}

void player_reader_task(void *argument)
{
    (void)argument;
    for (;;) {
        bool usb;
        bool scan;
        bool active;
        require_os(await_events(EVENT_START | EVENT_SCAN | EVENT_USB, OS_WAIT_FOREVER));
        lock_shared();
        usb = usb_start_pending;
        if (usb) {
            usb_start_pending = false;
        }
        scan = !usb && scan_pending;
        if (scan) {
            scan_pending = false;
        }
        active = !usb && !scan && reader_active;
        unlock_shared();
        if (usb) {
            service_usb_msc();
            continue;
        }
        if (scan) {
            execute_library_scan();
            continue;
        }
        if (!active) {
            continue;
        }
        read_track();
        lock_shared();
        reader_active = false;
        unlock_shared();
        require_os(os_event_set(&events, EVENT_DATA));
    }
}

static bool progress_valid(const AudioDmaSnapshot *value, uint32_t expected)
{
    uint32_t signal_error = isr_error;
    if (signal_error != 0) {
        record_error(PLAYER_ERROR_OS, PLAYER_SOURCE_OS, (int32_t)signal_error);
        return false;
    }
    if (value->error_flags != 0 || value->sequence != expected) {
        PlayerError error = value->error_flags != 0 &&
                            (value->error_flags & AUDIO_OUT_ERROR_LATE) == 0 ?
                            PLAYER_ERROR_AUDIO : PLAYER_ERROR_DEADLINE;
        record_error(error, PLAYER_SOURCE_AUDIO_REFILL, (int32_t)value->error_flags);
        return false;
    }
    return true;
}

static AudioFormat codec_to_decoder_format(TrackCodec codec)
{
    switch (codec) {
    case TRACK_CODEC_WAV_EXT:
        return AUDIO_FORMAT_WAV;
    case TRACK_CODEC_AIFF:
        return AUDIO_FORMAT_AIFF;
    case TRACK_CODEC_FLAC:
        return AUDIO_FORMAT_FLAC;
    case TRACK_CODEC_M4A:
        return AUDIO_FORMAT_M4A;
    case TRACK_CODEC_APE:
        return AUDIO_FORMAT_APE;
    default:
        return AUDIO_FORMAT_UNKNOWN;
    }
}

static bool reset_decoder_for_seek(void)
{
    AudioFormat ext_format = codec_to_decoder_format(active_codec);
    if (active_codec == TRACK_CODEC_WAV) {
        wav_stream_reset(&wav_decoder);
        return true;
    }
    if (ext_format != AUDIO_FORMAT_UNKNOWN) {
        if (ext_format == AUDIO_FORMAT_FLAC) {
            audio_decoder_set_flac_bounds(active_stream_info.total_samples,
                                          active_stream_info.max_block_size);
        }
        if (audio_decoder_prepare_seek(ext_format,
                                       active_stream_info.source_sample_rate,
                                       (uint8_t)active_stream_info.channels,
                                       (uint8_t)active_stream_info.bits_per_sample) != AUDIO_DEC_OK) {
            record_error(PLAYER_ERROR_DECODER, PLAYER_SOURCE_DECODER,
                         audio_decoder_last_error());
            return false;
        }
        return true;
    }
    if (mp3_reset() != MP3_OK) {
        record_error(PLAYER_ERROR_DECODER, PLAYER_SOURCE_DECODER, mp3_last_error());
        return false;
    }
    return true;
}

static PcmResult next_pcm(int16_t *pcm, bool active, uint32_t expected)
{
    AudioFormat ext_format = codec_to_decoder_format(active_codec);
    size_t input_limit = (active_codec == TRACK_CODEC_WAV || ext_format != AUDIO_FORMAT_UNKNOWN) ?
                         DECODER_INPUT_CAPACITY : PLAYER_INPUT_CAPACITY;
    for (;;) {
        size_t taken;
        size_t remaining;
        size_t consumed;
        uint8_t *cursor;
        bool eof;
        bool error;
        bool retry;
        bool stop;
        if (active) {
            AudioDmaSnapshot progress = audio_out_progress();
            if (!progress_valid(&progress, expected)) {
                return PCM_FAILED;
            }
        }
        lock_shared();
        stop = stop_requested;
        error = reader_error;
        taken = stream_buffer_read(&ring, input + input_used, input_limit - input_used);
        eof = reader_eof && stream_buffer_used(&ring) == 0;
        if (active && !reader_eof && stream_buffer_used(&ring) < diagnostics.min_ring_bytes) {
            diagnostics.min_ring_bytes = (uint32_t)stream_buffer_used(&ring);
        }
        unlock_shared();
        if (stop) {
            return PCM_CANCELLED;
        }
        if (error) {
            return PCM_FAILED;
        }
        input_used += taken;
        if (taken != 0) {
            require_os(os_event_set(&events, EVENT_SPACE));
        }
        if (active_codec == TRACK_CODEC_WAV) {
            const uint8_t *wav_cursor;
            WavPcmInfo wav_info;
            WavStreamResult wav_value;
            if (input_used == 0U && eof) {
                return PCM_END;
            }
            wav_cursor = input;
            remaining = input_used;
            wav_value = wav_stream_decode(&wav_decoder, &wav_cursor, &remaining, eof,
                                          pcm, PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS,
                                          &wav_info);
            consumed = input_used - remaining;
            if (consumed != 0U) {
                memmove(input, wav_cursor, remaining);
            }
            input_used = remaining;
            if (wav_value == WAV_STREAM_FRAME_READY) {
                if (wav_info.frames != PLAYER_PCM_FRAMES ||
                    (wav_info.input_channels != 1U && wav_info.input_channels != 2U) ||
                    wav_info.bitrate == 0U ||
                    !valid_output_rate(wav_info.sample_rate) ||
                    (stream_rate != 0U && stream_rate != wav_info.sample_rate)) {
                    record_error(PLAYER_ERROR_DECODER, PLAYER_SOURCE_DECODER, -10003);
                    return PCM_FAILED;
                }
                stream_rate = wav_info.sample_rate;
                synced_since_seek = true;
                lock_shared();
                diagnostics.codec = TRACK_CODEC_WAV;
                diagnostics.sample_rate = stream_rate;
                diagnostics.source_sample_rate = wav_info.source_sample_rate != 0U ?
                                                 wav_info.source_sample_rate : stream_rate;
                diagnostics.input_channels = wav_info.input_channels;
                if (diagnostics.min_bitrate == 0U || wav_info.bitrate < diagnostics.min_bitrate) {
                    diagnostics.min_bitrate = wav_info.bitrate;
                }
                if (wav_info.bitrate > diagnostics.max_bitrate) {
                    diagnostics.max_bitrate = wav_info.bitrate;
                }
                diagnostics.decoded_frames++;
                unlock_shared();
                return PCM_READY;
            }
            if (wav_value == WAV_STREAM_END) {
                input_used = 0U;
                return PCM_END;
            }
            if (wav_value != WAV_STREAM_NEED_INPUT) {
                record_error(PLAYER_ERROR_DECODER, PLAYER_SOURCE_DECODER, -10003);
                return PCM_FAILED;
            }
        } else if (ext_format != AUDIO_FORMAT_UNKNOWN) {
            AudioDecoderResult value;
            AudioPcmInfo info;
            cursor = input;
            remaining = input_used;
            value = audio_decoder_decode(&cursor, &remaining, pcm,
                                         PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS, &info);
            consumed = input_used - remaining;
            if (consumed != 0U) {
                memmove(input, cursor, remaining);
            }
            input_used = remaining;
            if (value == AUDIO_DEC_FRAME_READY) {
                if (info.frames != PLAYER_PCM_FRAMES ||
                    (info.input_channels != 1U && info.input_channels != 2U) ||
                    !valid_output_rate(info.sample_rate) ||
                    (stream_rate != 0U && stream_rate != info.sample_rate)) {
                    record_error(PLAYER_ERROR_DECODER, PLAYER_SOURCE_DECODER, -10003);
                    return PCM_FAILED;
                }
                stream_rate = info.sample_rate;
                synced_since_seek = true;
                lock_shared();
                diagnostics.codec = active_codec;
                diagnostics.sample_rate = stream_rate;
                diagnostics.source_sample_rate = active_stream_info.source_sample_rate != 0U ?
                                                 active_stream_info.source_sample_rate : stream_rate;
                diagnostics.input_channels = info.input_channels;
                if (info.bitrate != 0U) {
                    if (diagnostics.min_bitrate == 0U || info.bitrate < diagnostics.min_bitrate) {
                        diagnostics.min_bitrate = info.bitrate;
                    }
                    if (info.bitrate > diagnostics.max_bitrate) {
                        diagnostics.max_bitrate = info.bitrate;
                    }
                }
                diagnostics.decoded_frames++;
                unlock_shared();
                return PCM_READY;
            }
            if (value == AUDIO_DEC_END) {
                input_used = 0U;
                return PCM_END;
            }
            if (value == AUDIO_DEC_FRAME_SKIPPED && consumed != 0U) {
                continue;
            }
            if (value == AUDIO_DEC_TRUNCATED) {
                record_error(PLAYER_ERROR_TRUNCATED, PLAYER_SOURCE_DECODER,
                             audio_decoder_last_error());
                return PCM_FAILED;
            }
            if (value != AUDIO_DEC_NEED_INPUT) {
                record_error(PLAYER_ERROR_DECODER, PLAYER_SOURCE_DECODER,
                             audio_decoder_last_error());
                return PCM_FAILED;
            }
            if (eof) {
                if (consumed != 0U && input_used != 0U) {
                    continue;
                }
                value = audio_decoder_finish(pcm, PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS, &info);
                if (value == AUDIO_DEC_FRAME_READY) {
                    if (info.frames == 0U || info.frames > PLAYER_PCM_FRAMES ||
                        (info.input_channels != 1U && info.input_channels != 2U) ||
                        !valid_output_rate(info.sample_rate) ||
                        (stream_rate != 0U && stream_rate != info.sample_rate)) {
                        record_error(PLAYER_ERROR_DECODER, PLAYER_SOURCE_DECODER, -10003);
                        return PCM_FAILED;
                    }
                    if (info.frames < PLAYER_PCM_FRAMES) {
                        memset(pcm + (size_t)info.frames * PLAYER_PCM_CHANNELS, 0,
                               (size_t)(PLAYER_PCM_FRAMES - info.frames) *
                               PLAYER_PCM_CHANNELS * sizeof *pcm);
                    }
                    stream_rate = info.sample_rate;
                    synced_since_seek = true;
                    lock_shared();
                    diagnostics.codec = active_codec;
                    diagnostics.sample_rate = stream_rate;
                    diagnostics.source_sample_rate = active_stream_info.source_sample_rate != 0U ?
                                                     active_stream_info.source_sample_rate : stream_rate;
                    diagnostics.input_channels = info.input_channels;
                    if (info.bitrate != 0U) {
                        if (diagnostics.min_bitrate == 0U || info.bitrate < diagnostics.min_bitrate) {
                            diagnostics.min_bitrate = info.bitrate;
                        }
                        if (info.bitrate > diagnostics.max_bitrate) {
                            diagnostics.max_bitrate = info.bitrate;
                        }
                    }
                    diagnostics.decoded_frames++;
                    unlock_shared();
                    return PCM_READY;
                }
                if (value == AUDIO_DEC_END) {
                    input_used = 0U;
                    return PCM_END;
                }
                if (value == AUDIO_DEC_TRUNCATED) {
                    record_error(PLAYER_ERROR_TRUNCATED, PLAYER_SOURCE_DECODER,
                                 audio_decoder_last_error());
                    return PCM_FAILED;
                }
                record_error(PLAYER_ERROR_DECODER, PLAYER_SOURCE_DECODER,
                             audio_decoder_last_error());
                return PCM_FAILED;
            }
        } else {
            Mp3Result value;
            Mp3PcmInfo info;
            cursor = input;
            remaining = input_used;
            value = mp3_decode(&cursor, &remaining, pcm,
                                PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS, &info);
            if (seek_epoch != 0U && !synced_since_seek &&
                (value == MP3_UNSUPPORTED || value == MP3_CORRUPT) &&
                input_used > 0U && seek_resync_bytes < 4096U) {
                size_t step = 1U;
                if (value == MP3_UNSUPPORTED && (size_t)(cursor - input) < input_used) {
                    step = (size_t)(cursor - input) + 1U;
                } else {
                    while (step < input_used && input[step - 1U] != 0xFFU) {
                        step++;
                    }
                }
                if (seek_resync_bytes + step <= 4096U) {
                    memmove(input, input + step, input_used - step);
                    input_used -= step;
                    seek_resync_bytes += (uint32_t)step;
                    if (value == MP3_CORRUPT && mp3_reset() != MP3_OK) {
                        record_error(PLAYER_ERROR_DECODER, PLAYER_SOURCE_DECODER, mp3_last_error());
                        return PCM_FAILED;
                    }
                    continue;
                }
            }
            consumed = input_used - remaining;
            if (consumed != 0U) {
                memmove(input, cursor, remaining);
            }
            input_used = remaining;
            if (value == MP3_FRAME_READY) {
                if (info.frames != PLAYER_PCM_FRAMES ||
                    (info.input_channels != 1 && info.input_channels != 2) ||
                    info.bitrate == 0 ||
                    !valid_output_rate(info.sample_rate) ||
                    (stream_rate != 0 && stream_rate != info.sample_rate)) {
                    record_error(PLAYER_ERROR_DECODER, PLAYER_SOURCE_DECODER, -10003);
                    return PCM_FAILED;
                }
                stream_rate = info.sample_rate;
                synced_since_seek = true;
                lock_shared();
                diagnostics.codec = TRACK_CODEC_MP3;
                diagnostics.sample_rate = stream_rate;
                diagnostics.source_sample_rate = info.source_sample_rate != 0U ?
                                                 info.source_sample_rate : stream_rate;
                diagnostics.input_channels = info.input_channels;
                if (diagnostics.min_bitrate == 0 || info.bitrate < diagnostics.min_bitrate) {
                    diagnostics.min_bitrate = info.bitrate;
                }
                if (info.bitrate > diagnostics.max_bitrate) {
                    diagnostics.max_bitrate = info.bitrate;
                }
                diagnostics.decoded_frames++;
                unlock_shared();
                return PCM_READY;
            }
            if (value == MP3_FRAME_SKIPPED && consumed != 0U) {
                continue;
            }
            if (value != MP3_NEED_INPUT) {
                record_error(PLAYER_ERROR_DECODER, PLAYER_SOURCE_DECODER, mp3_last_error());
                return PCM_FAILED;
            }
            if (eof) {
                if (input_used == 0 || (seek_epoch != 0U && !synced_since_seek)) {
                    input_used = 0;
                    return PCM_END;
                }
                record_error(PLAYER_ERROR_TRUNCATED, PLAYER_SOURCE_DECODER, mp3_last_error());
                return PCM_FAILED;
            }
        }
        if (input_used == input_limit) {
            record_error(PLAYER_ERROR_DECODER, PLAYER_SOURCE_DECODER, -10003);
            return PCM_FAILED;
        }
        lock_shared();
        retry = stream_buffer_used(&ring) != 0 || reader_eof || reader_error;
        unlock_shared();
        if (retry) {
            continue;
        }
        if (active) {
            AudioDmaSnapshot progress = audio_out_progress();
            uint32_t timeout;
            if (!progress_valid(&progress, expected)) {
                return PCM_FAILED;
            }
            if (progress.remaining_frames <= REFILL_GUARD) {
                record_error(PLAYER_ERROR_DEADLINE, PLAYER_SOURCE_READ, OS_TIMEOUT);
                return PCM_FAILED;
            }
            timeout = (progress.remaining_frames - REFILL_GUARD) * 1000U / stream_rate;
            if (timeout == 0) {
                timeout = 1;
            }
            (void)await_events(EVENT_DATA | EVENT_DMA | EVENT_CONTROL, timeout);
        } else if (await_events(EVENT_DATA | EVENT_CONTROL, 10000U) == OS_TIMEOUT) {
            record_error(PLAYER_ERROR_STORAGE, PLAYER_SOURCE_READ, OS_TIMEOUT);
            return PCM_FAILED;
        }
    }
}

static void audio_notification(void *context)
{
    OsEventFlags *target = context;
    OsResult value = os_event_set_from_isr(target, EVENT_DMA);
    if (value != OS_SUCCESS) {
        isr_error = (uint32_t)value;
    }
}

static bool perform_seek(PlaybackRuntime *rt, uint32_t initial_target_ms,
                         PlayerState state, SpectrumSnapshot *local_spec)
{
    bool was_paused = (state == PLAYER_PAUSED);
    uint32_t target_ms = initial_target_ms;
    uint32_t landed_ms = 0;
    PcmResult pcm0;
    PcmResult pcm1 = PCM_END;
    AudioOutResult output;
    PlayerState post_state;

    if (!was_paused) {
        output = audio_out_pause();
        if (output != AUDIO_OUT_OK) {
            record_error(PLAYER_ERROR_AUDIO, PLAYER_SOURCE_AUDIO_START, (int32_t)output);
            return false;
        }
    }

    for (;;) {
        uint32_t expected_epoch;
        bool superseded = false;

        lock_shared();
        expected_epoch = ++seek_epoch;
        seek_target_ms = target_ms;
        seek_pending = true;
        reader_eof = false;
        stream_buffer_init(&ring, encoded, sizeof encoded);
        unlock_shared();
        require_os(os_event_set(&events, EVENT_SEEK | EVENT_SPACE));

        input_used = 0;
        synced_since_seek = false;
        seek_resync_bytes = 0;
        if (!reset_decoder_for_seek()) {
            return false;
        }

        for (;;) {
            size_t buffered;
            bool eof;
            bool error;
            bool stop;
            bool epoch_ready;

            lock_shared();
            stop = stop_requested ||
                   (command_pending &&
                    (requested_command == PLAYER_COMMAND_PLAY ||
                     requested_command == PLAYER_COMMAND_STOP));
            error = reader_error;
            if (!stop && !error &&
                command_pending && requested_command == PLAYER_COMMAND_SEEK) {
                target_ms = requested_value;
                command_pending = false;
                refresh_command_pending_locked();
                superseded = true;
            }
            epoch_ready = !seek_pending && (reader_epoch == expected_epoch);
            buffered = stream_buffer_used(&ring);
            eof = reader_eof;
            landed_ms = seek_landed_ms;
            unlock_shared();

            if (stop || error) {
                return false;
            }
            if (superseded) {
                break;
            }
            if (epoch_ready && (buffered >= PLAYER_PREFILL_BYTES || eof)) {
                break;
            }
            if (await_events(EVENT_DATA | EVENT_CONTROL, 10000U) == OS_TIMEOUT) {
                record_error(PLAYER_ERROR_STORAGE, PLAYER_SOURCE_READ, OS_TIMEOUT);
                return false;
            }
        }
        if (!superseded) {
            break;
        }
    }

    pcm0 = next_pcm(prime[0], false, 0);
    if (pcm0 == PCM_FAILED || pcm0 == PCM_CANCELLED) {
        return false;
    }
    if (pcm0 == PCM_END) {
        memset(prime[0], 0, sizeof prime[0]);
        memset(prime[1], 0, sizeof prime[1]);
        rt->valid[0] = false;
        rt->valid[1] = false;
        rt->exhausted = true;
    } else {
        pcm1 = next_pcm(prime[1], false, 0);
        if (pcm1 == PCM_FAILED || pcm1 == PCM_CANCELLED) {
            return false;
        }
        rt->valid[0] = true;
        rt->valid[1] = (pcm1 == PCM_READY);
        rt->exhausted = (pcm1 == PCM_END);
        if (rt->exhausted) {
            memset(prime[1], 0, sizeof prime[1]);
        }
    }

    {
        bool failed;
        lock_shared();
        failed = reader_error || stop_requested;
        unlock_shared();
        if (failed) {
            return false;
        }
    }

    output = audio_out_reprime(prime[0], prime[1], PLAYER_PCM_FRAMES, !was_paused);
    if (output != AUDIO_OUT_OK) {
        record_error(PLAYER_ERROR_AUDIO, PLAYER_SOURCE_AUDIO_START, (int32_t)output);
        return false;
    }

    rt->handled = audio_out_progress().sequence;
    if (!rt->valid[0] && !rt->valid[1]) {
        rt->drain_target = rt->handled + 1U;
        rt->drain_target_set = true;
    } else {
        rt->drain_target = 0;
        rt->drain_target_set = false;
    }
    rt->last_dma_tick = os_time_ms();

    post_state = rt->exhausted ? PLAYER_DRAINING : PLAYER_PLAYING;
    if (was_paused) {
        resume_state = post_state;
    }
    lock_shared();
    diagnostics.seeking = false;
    diagnostics.dma_sequence = rt->handled;
    diagnostics.consumed_frames = ((uint64_t)landed_ms * (uint64_t)stream_rate) / 1000ULL;
    diagnostics.state = was_paused ? PLAYER_PAUSED : post_state;
    if (was_paused || !rt->valid[0]) {
        spectrum_reset(&spectrum_state);
    }
    unlock_shared();
    if (!was_paused && rt->valid[0]) {
        publish_spectrum_block(prime[0], local_spec);
    }
    return true;
}

static bool active_control(PlaybackRuntime *rt, SpectrumSnapshot *local_spec)
{
    PlayerCommand command = PLAYER_COMMAND_PLAY;
    uint32_t value = 0;
    bool pending_transport;
    bool pending_audio;
    bool was_muted;
    bool now_muted;
    bool stop;
    PlayerState state;
    AudioOutResult result = AUDIO_OUT_OK;
    lock_shared();
    stop = stop_requested;
    state = diagnostics.state;
    was_muted = diagnostics.muted;
    pending_transport = command_pending;
    pending_audio = has_audio_controls_locked();
    if (pending_transport) {
        command = requested_command;
        value = requested_value;
    }
    unlock_shared();
    if (stop || (pending_transport &&
                 (command == PLAYER_COMMAND_PLAY || command == PLAYER_COMMAND_STOP))) {
        return false;
    }
    if ((!pending_transport && !pending_audio) ||
        (state != PLAYER_PAUSED && audio_out_progress().sequence != rt->handled)) {
        return true;
    }
    if (pending_audio) {
        if (!service_audio_controls()) {
            return false;
        }
        lock_shared();
        now_muted = diagnostics.muted;
        unlock_shared();
        if (was_muted && !now_muted && state != PLAYER_PAUSED) {
            uint8_t active_half = (uint8_t)(audio_out_progress().sequence & 1U);
            if (rt->valid[active_half]) {
                publish_spectrum_block(prime[active_half], local_spec);
            }
        }
    }
    if (!pending_transport) {
        return true;
    }
    lock_shared();
    if (!command_pending) {
        unlock_shared();
        return true;
    }
    command = requested_command;
    value = requested_value;
    if (command == PLAYER_COMMAND_PLAY || command == PLAYER_COMMAND_STOP) {
        unlock_shared();
        return false;
    }
    command_pending = false;
    refresh_command_pending_locked();
    diagnostics.seeking = (command == PLAYER_COMMAND_SEEK);
    unlock_shared();
    if (command == PLAYER_COMMAND_SEEK) {
        return perform_seek(rt, value, state, local_spec);
    }
    if (command == PLAYER_COMMAND_PAUSE) {
        result = audio_out_pause();
        if (result == AUDIO_OUT_OK) {
            resume_state = state;
            lock_shared();
            diagnostics.state = PLAYER_PAUSED;
            spectrum_reset(&spectrum_state);
            unlock_shared();
        }
    } else if (command == PLAYER_COMMAND_RESUME) {
        result = audio_out_resume();
        if (result == AUDIO_OUT_OK) {
            uint8_t active_half = (uint8_t)(audio_out_progress().sequence & 1U);
            lock_shared();
            diagnostics.state = resume_state;
            unlock_shared();
            if (rt->valid[active_half]) {
                publish_spectrum_block(prime[active_half], local_spec);
            }
        }
    }
    if (result != AUDIO_OUT_OK) {
        record_error(PLAYER_ERROR_AUDIO, PLAYER_SOURCE_AUDIO_START, (int32_t)result);
        return false;
    }
    return true;
}

static void play_track(void)
{
    PlaybackRuntime rt = {{true, false}, false, false, 0, 0, 0};
    SpectrumSnapshot local_spec;
    TrackStreamInfo stream_info;
    uint32_t dma_timeout;
    uint32_t start_seek_ms = 0;
    uint32_t landed_ms = 0;
    uint32_t fallback_rate = 0;
    bool seekable = false;
    bool did_initial_seek = false;
    AudioOutResult output;
    PlayerSource output_source = PLAYER_SOURCE_AUDIO_INIT;
    PcmResult pcm;

    spectrum_reset(&local_spec);
    wav_stream_reset(&wav_decoder);
    if (mp3_reset() != MP3_OK) {
        record_error(PLAYER_ERROR_DECODER, PLAYER_SOURCE_DECODER, mp3_last_error());
        finish_player();
        return;
    }
    for (;;) {
        size_t buffered;
        bool eof;
        bool error;
        bool stop;
        lock_shared();
        buffered = stream_buffer_used(&ring);
        eof = reader_eof;
        error = reader_error;
        stop = stop_requested ||
               (command_pending &&
                (requested_command == PLAYER_COMMAND_PLAY ||
                 requested_command == PLAYER_COMMAND_STOP));
        seekable = diagnostics.seekable;
        start_seek_ms = initial_seek_ms;
        stream_info = probed_stream_info;
        fallback_rate = probed_stream_info.sample_rate;
        unlock_shared();
        if (error || stop) {
            finish_player();
            return;
        }
        if (buffered >= PLAYER_PREFILL_BYTES || eof) {
            break;
        }
        if (await_events(EVENT_DATA | EVENT_CONTROL, 10000U) == OS_TIMEOUT) {
            record_error(PLAYER_ERROR_STORAGE, PLAYER_SOURCE_OPEN, OS_TIMEOUT);
            finish_player();
            return;
        }
    }
    active_stream_info = stream_info;
    active_codec = stream_info.codec;
    if (active_codec == TRACK_CODEC_UNSUPPORTED) {
        record_error(PLAYER_ERROR_DECODER, PLAYER_SOURCE_DECODER, -10001);
        finish_player();
        return;
    }
    if (active_codec == TRACK_CODEC_WAV &&
        !wav_stream_init(&wav_decoder, stream_info.source_sample_rate,
                         (uint8_t)stream_info.channels)) {
        record_error(PLAYER_ERROR_DECODER, PLAYER_SOURCE_DECODER, -10001);
        finish_player();
        return;
    }
    if (codec_to_decoder_format(active_codec) != AUDIO_FORMAT_UNKNOWN &&
        audio_decoder_reset(codec_to_decoder_format(active_codec)) != AUDIO_DEC_OK) {
        record_error(PLAYER_ERROR_DECODER, PLAYER_SOURCE_DECODER, audio_decoder_last_error());
        finish_player();
        return;
    }
    if (start_seek_ms > 0U && seekable) {
        uint32_t expected_epoch;
        lock_shared();
        expected_epoch = ++seek_epoch;
        seek_target_ms = start_seek_ms;
        seek_pending = true;
        reader_eof = false;
        stream_buffer_init(&ring, encoded, sizeof encoded);
        unlock_shared();
        require_os(os_event_set(&events, EVENT_SEEK | EVENT_SPACE));

        input_used = 0;
        synced_since_seek = false;
        seek_resync_bytes = 0;
        if (!reset_decoder_for_seek()) {
            finish_player();
            return;
        }
        for (;;) {
            size_t buffered;
            bool eof;
            bool error;
            bool stop;
            bool epoch_ready;
            lock_shared();
            stop = stop_requested ||
                   (command_pending &&
                    (requested_command == PLAYER_COMMAND_PLAY ||
                     requested_command == PLAYER_COMMAND_STOP));
            error = reader_error;
            epoch_ready = !seek_pending && (reader_epoch == expected_epoch);
            buffered = stream_buffer_used(&ring);
            eof = reader_eof;
            landed_ms = seek_landed_ms;
            unlock_shared();
            if (error || stop) {
                finish_player();
                return;
            }
            if (epoch_ready && (buffered >= PLAYER_PREFILL_BYTES || eof)) {
                break;
            }
            if (await_events(EVENT_DATA | EVENT_CONTROL, 10000U) == OS_TIMEOUT) {
                record_error(PLAYER_ERROR_STORAGE, PLAYER_SOURCE_READ, OS_TIMEOUT);
                finish_player();
                return;
            }
        }
        did_initial_seek = true;
    }
    pcm = next_pcm(prime[0], false, 0);
    if (!did_initial_seek) {
        if (pcm == PCM_END) {
            record_error(PLAYER_ERROR_EMPTY, PLAYER_SOURCE_DECODER, 0);
        }
        if (pcm != PCM_READY) {
            finish_player();
            return;
        }
    } else if (pcm == PCM_FAILED || pcm == PCM_CANCELLED) {
        finish_player();
        return;
    }
    if (did_initial_seek && pcm == PCM_END) {
        if (stream_rate == 0U) {
            if (!valid_output_rate(fallback_rate)) {
                record_error(PLAYER_ERROR_DECODER, PLAYER_SOURCE_DECODER, -10003);
                finish_player();
                return;
            }
            stream_rate = fallback_rate;
        }
        memset(prime[0], 0, sizeof prime[0]);
        memset(prime[1], 0, sizeof prime[1]);
        rt.valid[0] = false;
        rt.valid[1] = false;
        rt.exhausted = true;
        rt.drain_target = 1U;
        rt.drain_target_set = true;
    } else {
        pcm = next_pcm(prime[1], false, 0);
        if (pcm == PCM_FAILED || pcm == PCM_CANCELLED) {
            finish_player();
            return;
        }
        rt.valid[0] = true;
        rt.valid[1] = pcm == PCM_READY;
        rt.exhausted = pcm == PCM_END;
        if (rt.exhausted) {
            memset(prime[1], 0, sizeof prime[1]);
        }
    }
    if (did_initial_seek) {
        lock_shared();
        diagnostics.codec = active_codec;
        diagnostics.sample_rate = stream_rate;
        if (diagnostics.source_sample_rate == 0U) {
            diagnostics.source_sample_rate = stream_info.source_sample_rate != 0U ?
                                             stream_info.source_sample_rate : stream_rate;
        }
        diagnostics.consumed_frames = ((uint64_t)landed_ms * (uint64_t)stream_rate) / 1000ULL;
        unlock_shared();
    }
    if (!service_audio_controls()) {
        finish_player();
        return;
    }
    audio_attempted = true;
    output = audio_out_init(stream_rate, audio_notification, &events);
    if (output == AUDIO_OUT_OK) {
        output = audio_out_prime(prime[0], prime[1], PLAYER_PCM_FRAMES);
    }
    if (output == AUDIO_OUT_OK) {
        bool failed;
        lock_shared();
        failed = reader_error || stop_requested;
        unlock_shared();
        if (failed) {
            finish_player();
            return;
        }
        output_source = PLAYER_SOURCE_AUDIO_START;
        output = audio_out_start();
    }
    if (output != AUDIO_OUT_OK) {
        record_error(PLAYER_ERROR_AUDIO, output_source, (int32_t)output);
        finish_player();
        return;
    }
    lock_shared();
    diagnostics.state = rt.exhausted ? PLAYER_DRAINING : PLAYER_PLAYING;
    unlock_shared();
    if (rt.valid[0]) {
        publish_spectrum_block(prime[0], &local_spec);
    }
    rt.last_dma_tick = os_time_ms();
    dma_timeout = (PLAYER_PCM_FRAMES * 1500U + stream_rate - 1U) / stream_rate;
    for (;;) {
        AudioDmaSnapshot progress;
        bool error;
        bool paused;
        bool pending;
        uint32_t elapsed;
        uint8_t half;
        if (!active_control(&rt, &local_spec)) {
            finish_player();
            return;
        }
        lock_shared();
        paused = diagnostics.state == PLAYER_PAUSED;
        pending = command_pending || has_audio_controls_locked() || stop_requested;
        unlock_shared();
        if (paused) {
            if (!pending) {
                require_os(await_events(EVENT_CONTROL | EVENT_DATA, OS_WAIT_FOREVER));
            }
            rt.last_dma_tick = os_time_ms();
            continue;
        }
        elapsed = os_time_ms() - rt.last_dma_tick;
        if (!(pending && audio_out_progress().sequence == rt.handled) &&
            elapsed < dma_timeout) {
            (void)await_events(EVENT_DATA | EVENT_DMA | EVENT_CONTROL, dma_timeout - elapsed);
        }
        lock_shared();
        error = reader_error;
        unlock_shared();
        if (error) {
            finish_player();
            return;
        }
        progress = audio_out_progress();
        if (isr_error != 0) {
            record_error(PLAYER_ERROR_OS, PLAYER_SOURCE_OS, (int32_t)isr_error);
            finish_player();
            return;
        }
        if (progress.error_flags != 0 ||
            (progress.sequence != rt.handled && progress.sequence - rt.handled != 1U)) {
            (void)progress_valid(&progress, rt.handled + 1U);
            finish_player();
            return;
        }
        if (progress.sequence == rt.handled) {
            if (os_time_ms() - rt.last_dma_tick >= dma_timeout) {
                record_error(PLAYER_ERROR_DEADLINE, PLAYER_SOURCE_AUDIO_REFILL, OS_TIMEOUT);
                finish_player();
                return;
            }
            continue;
        }
        rt.last_dma_tick = os_time_ms();
        half = (uint8_t)((progress.sequence - 1U) & 1U);
        lock_shared();
        diagnostics.dma_sequence = progress.sequence;
        if (rt.valid[half]) {
            diagnostics.played_frames += PLAYER_PCM_FRAMES;
            diagnostics.consumed_frames += PLAYER_PCM_FRAMES;
        }
        unlock_shared();
        rt.valid[half] = false;
        if (rt.drain_target_set && progress.sequence == rt.drain_target) {
            bool seek_queued;
            lock_shared();
            seek_queued = command_pending && requested_command == PLAYER_COMMAND_SEEK;
            if (!seek_queued) {
                diagnostics.completed = true;
            }
            unlock_shared();
            if (seek_queued) {
                rt.handled = progress.sequence;
                continue;
            }
            finish_player();
            return;
        }
        if (!rt.exhausted) {
            pcm = next_pcm(prime[half], true, progress.sequence);
            if (pcm == PCM_FAILED || pcm == PCM_CANCELLED) {
                finish_player();
                return;
            }
            rt.exhausted = pcm == PCM_END;
            rt.valid[half] = pcm == PCM_READY;
        }
        if (rt.exhausted && !rt.valid[half]) {
            memset(prime[half], 0, sizeof prime[half]);
        }
        if (rt.exhausted) {
            lock_shared();
            diagnostics.state = PLAYER_DRAINING;
            unlock_shared();
            if (!rt.valid[0] && !rt.valid[1] && !rt.drain_target_set) {
                rt.drain_target = progress.sequence + 1U;
                rt.drain_target_set = true;
            }
        }
        {
            AudioDmaSnapshot current = audio_out_progress();
            if (!progress_valid(&current, progress.sequence)) {
                finish_player();
                return;
            }
        }
        output = audio_out_refill(progress.sequence, prime[half], PLAYER_PCM_FRAMES);
        if (output != AUDIO_OUT_OK) {
            record_error(output == AUDIO_OUT_LATE ? PLAYER_ERROR_DEADLINE : PLAYER_ERROR_AUDIO,
                         PLAYER_SOURCE_AUDIO_REFILL, (int32_t)output);
            finish_player();
            return;
        }
        rt.handled = progress.sequence;
        {
            uint8_t active_half = (uint8_t)(progress.sequence & 1U);
            if (rt.valid[active_half]) {
                publish_spectrum_block(prime[active_half], &local_spec);
            } else {
                lock_shared();
                spectrum_reset(&spectrum_state);
                unlock_shared();
            }
        }
        refresh_audio_statistics();
    }
}

void player_audio_task(void *argument)
{
    (void)argument;
    for (;;) {
        PlayerCommand command;
        uint32_t value;
        bool pending;
        lock_shared();
        pending = command_pending || has_audio_controls_locked();
        unlock_shared();
        if (!pending) {
            require_os(await_events(EVENT_CONTROL, OS_WAIT_FOREVER));
        }
        (void)service_audio_controls();
        lock_shared();
        if (!command_pending) {
            unlock_shared();
            continue;
        }
        command = requested_command;
        value = requested_value;
        command_pending = false;
        refresh_command_pending_locked();
        if (command == PLAYER_COMMAND_PLAY) {
            uint32_t generation = diagnostics.generation + 1U;
            uint32_t volume = diagnostics.volume;
            AudioEqPreset eq_preset = diagnostics.eq_preset;
            int8_t stereo_balance = diagnostics.stereo_balance;
            AudioOutputRoute output_route = diagnostics.output_route;
            bool muted = diagnostics.muted;
            size_t band;
            PlayerFault previous = diagnostics.first_error.code != PLAYER_ERROR_NONE ?
                                   diagnostics.last_error : diagnostics.previous_error;
            PlayerDiagnostics initial = {PLAYER_STARTING};
            initial.generation = generation;
            initial.volume = volume;
            initial.eq_preset = eq_preset;
            for (band = 0U; band < AUDIO_EQ_BANDS; ++band) {
                initial.custom_eq_bands[band] = diagnostics.custom_eq_bands[band];
            }
            initial.stereo_balance = stereo_balance;
            initial.output_route = output_route;
            initial.muted = muted;
            initial.previous_error = previous;
            initial.min_ring_bytes = PLAYER_RING_CAPACITY;
            initial.command_pending = has_audio_controls_locked();
            initial.track_path_hash = playlist_path_hash(requested_path);
            diagnostics = initial;
            memcpy(track_path, requested_path, strlen(requested_path) + 1U);
            input_used = 0;
            stream_rate = 0;
            memset(&probed_stream_info, 0, sizeof probed_stream_info);
            active_codec = TRACK_CODEC_MP3;
            spectrum_reset(&spectrum_state);
            initial_seek_ms = value;
            reader_eof = false;
            reader_error = false;
            stop_requested = false;
            audio_attempted = false;
            seek_epoch = 0;
            reader_epoch = 0;
            seek_target_ms = 0;
            seek_landed_ms = 0;
            seek_resync_bytes = 0;
            seek_pending = false;
            synced_since_seek = false;
            isr_error = 0;
            reader_active = true;
            metadata_ready = false;
            stream_buffer_init(&ring, encoded, sizeof encoded);
        } else if (command == PLAYER_COMMAND_STOP) {
            diagnostics.completed = false;
        }
        unlock_shared();
        if (command == PLAYER_COMMAND_PLAY) {
            board_led_set(false);
            require_os(os_event_set(&events, EVENT_START));
            play_track();
        }
    }
}

void player_get_diagnostics(PlayerDiagnostics *out)
{
    AudioOutDiagnostics audio;
    SdDiskDiagnostics sd;
    UsbMscStatus usb;
    assert(out != NULL);
    audio_out_get_diagnostics(&audio);
    sd_diskio_get_diagnostics(&sd);
    usb_msc_device_get_status(&usb);
    if (initialized) {
        lock_shared();
    }
    if (usb_active && usb.active) {
        usb.active = true;
        diagnostics.usb_msc = usb;
    }
    *out = diagnostics;
    out->isr_error = isr_error;
    out->audio = audio;
    out->sd = sd;
    if (usb_active) {
        out->usb_msc.active = true;
    }
    if (initialized) {
        unlock_shared();
    }
}

void player_get_spectrum(SpectrumSnapshot *snapshot)
{
    assert(snapshot != NULL);
    if (initialized) {
        lock_shared();
    }
    *snapshot = spectrum_state;
    if (initialized) {
        unlock_shared();
    }
}
