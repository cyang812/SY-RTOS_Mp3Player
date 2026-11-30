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
#include "player.h"
#include "playlist.h"
#include "player_config.h"
#include "track_reader.h"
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
static ScanStep scan_sequence[8];
static size_t scan_sequence_count;
static unsigned int scans_requested;
static bool card_missing;
static bool sd_fault_latched;
static uint8_t file_data[PLAYER_RING_CAPACITY + 8192];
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
static bool metadata_waiting;
static bool metadata_saw_audio_running;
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
static uint32_t played[32];
static size_t played_count;
static int16_t halves[2];
static bool led;
static AudioDmaSnapshot dma_progress;
static AudioOutNotify notify;
static void *notify_context;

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

void os_delay_ms(uint32_t delay)
{
    OsEventFlags timer;
    uint32_t matched;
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

TrackReadResult track_open(const char *path)
{
    assert(current_task == 1 && !mutex_locked && strcmp(path, "demo.mp3") == 0);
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
    if (file_length != 0 && !force_unseekable) {
        info->sample_rate = 44100U;
        info->duration_ms = 6000U;
        info->seekable = true;
    }
}

TrackReadResult track_seek_ms(uint32_t target_ms, uint32_t *landed_ms)
{
    uint32_t clamped = target_ms > 6000U ? 6000U : target_ms;
    assert(current_task == 1 && opened && !mutex_locked && landed_ms != NULL);
    assert(file_length != 0 && !force_unseekable);
    seek_calls++;
    last_seek_target_ms = target_ms;
    if (!track_started_this_play) {
        assert(!audio_running && !audio_paused);
        prestart_seek_calls++;
        prestart_seek_this_play++;
    }
    file_position = (size_t)(((uint64_t)clamped * file_length) / 6000U);
    *landed_ms = clamped;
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
        uint32_t step;
        assert(yield != NULL);
        strcpy_s(index->paths[0], sizeof index->paths[0], "0:/Jazz/Blue.mp3");
        strcpy_s(index->paths[1], sizeof index->paths[1], "0:/Rock/Song.mp3");
        strcpy_s(index->paths[2], sizeof index->paths[2], "0:/root.mp3");
        for (step = 1U; step <= 33U; ++step) {
            PlayerLibrary snapshot;
            PlaylistFolderEntry subs[4];
            uint16_t direct[4];
            uint32_t total_subs = 99U;
            uint32_t direct_count = 99U;
            index->count = step;
            player_get_library(&snapshot);
            assert(snapshot.status == LIBRARY_SCANNING && snapshot.count == step - 1U);
            assert(player_playlist_count() == 0U);
            assert(player_find_track_by_hash(playlist_path_hash("0:/Jazz/Blue.mp3")) == -1);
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
    index->count = 1;
    memcpy(index->paths[0], "demo.mp3", 9);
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

void metadata_load(const char *path, TrackMetadata *metadata)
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
    size_t frame_bytes = (control_scenario == 11 || control_scenario == 19) ? 3072U : 4U;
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
    *input += frame_bytes;
    *left -= frame_bytes;
    frame_number++;
    for (index = 0; index < 2304; ++index) {
        pcm[index] = (int16_t)frame_number;
    }
    info->frames = 1152;
    info->sample_rate = 44100;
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
    for (index = 1; index < 2304; ++index) {
        assert(pcm[index] == pcm[0]);
    }
    return pcm[0];
}

AudioOutResult audio_out_init(uint32_t rate, AudioOutNotify callback, void *context)
{
    assert(!mutex_locked && rate == 44100 && callback != NULL);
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
    assert(block_label(first) == 0 && block_label(second) == 0);
    halves[0] = 1;
    halves[1] = 2;
#else
    halves[0] = block_label(first);
    halves[1] = block_label(second);
    if (prestart_seek_this_play == 0U) {
        assert(halves[0] == 1);
        assert(halves[1] == (file_length >= 8 ? 2 : 0));
    } else {
        assert((halves[0] == 0 && halves[1] == 0) ||
               (halves[0] == 1 && (halves[1] == 0 || halves[1] == 2)));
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
    assert(!mutex_locked && (halves[0] == 1 || prestart_seek_this_play > 0U) && !audio_running);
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
    assert(value <= 100 && !mutex_locked);
    volume = value;
    return AUDIO_OUT_OK;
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
                assert(playlist_scans == 1U && player_playlist_count() == 0U);
                assert(!player_playlist_info(0U, &info));
                assert(player_playlist_tracks(0U, tracks, 4U) == 0U);
                assert(player_find_track_by_hash(playlist_path_hash("demo.mp3")) == -1);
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
    if (control_scenario != 0) {
        assert(diagnostics.state == PLAYER_STOPPED && !led);
        assert(diagnostics.first_error.code == PLAYER_ERROR_NONE && diagnostics.underruns == 0);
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
                uint32_t total_subs = 0U;
                uint32_t direct_count = 0U;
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
        "buffered-resync", "helix-seek", "helix-start-offset"
#else
        "normal", "short-read", "single-frame", "empty", "missing", "read-error",
        "truncated", "missed-dma", "decoder-error", "stop-error", "notify-error",
        "hardware-error", "bad-tag", "start-error", "init-read-error",
        "pause-resume", "replay", "volume", "library", "scan-throttle",
        "rescan-recovery", "stop-replay", "switch-active", "stop-paused",
        "metadata-timeout-replay", "audio-before-metadata", "open-io-recovery",
        "seek-active", "seek-paused", "seek-paused-eof", "seek-paused-resume-mid-io",
        "play-start-offset", "play-start-eof", "play-start-supersede",
        "playlist-rescan-clear"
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
