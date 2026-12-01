#include "player.h"
#include <assert.h>
#include <stddef.h>
#include <string.h>
#include "audio_decoder.h"
#include "audio_format.h"
#include "board.h"
#include "os.h"
#include "player_config.h"
#include "stream_buffer.h"
#include "track_reader.h"
#include "text_encoding.h"

#define EVENT_DATA  1U
#define EVENT_SPACE 2U
#define EVENT_DMA   4U
#define EVENT_STOP  8U
#define EVENT_CONTROL 16U
#define EVENT_START 32U
#define EVENT_SCAN 64U
#define REFILL_GUARD (PLAYER_PCM_FRAMES / 4U + 32U)

typedef enum { PCM_READY, PCM_END, PCM_FAILED, PCM_CANCELLED } PcmResult;

static OsMutex shared;
static OsEventFlags events;
static StreamBuffer ring;
static uint8_t encoded[PLAYER_RING_CAPACITY];
static uint8_t read_buffer[PLAYER_STORAGE_CHUNK];
static uint8_t input[PLAYER_INPUT_CAPACITY];
static int16_t prime[2][PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS];
static int16_t staging[PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS];
static char track_path[PLAYER_PATH_CAPACITY];
static char requested_path[PLAYER_PATH_CAPACITY];
static PlayerCommand requested_command;
static uint32_t requested_value;
static bool command_pending;
static bool reader_active;
static PlayerState resume_state;
static bool scan_pending;
static PlayerLibrary library_snapshot;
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
static bool initialized;
static bool reader_eof;
static bool reader_error;
static bool stop_requested;
static bool audio_attempted;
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
        command_pending = true;
        diagnostics.command_pending = true;
    } else {
        diagnostics.state = PLAYER_STOPPED;
    }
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
    if (!initialized || (unsigned int)command > PLAYER_COMMAND_VOLUME) {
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
    }
    lock_shared();
    if (command_pending || library_snapshot.status == LIBRARY_SCANNING) {
        result = PLAYER_CONTROL_BUSY;
    } else if ((command == PLAYER_COMMAND_PAUSE &&
                diagnostics.state != PLAYER_PLAYING && diagnostics.state != PLAYER_DRAINING) ||
               (command == PLAYER_COMMAND_RESUME && diagnostics.state != PLAYER_PAUSED)) {
        result = PLAYER_CONTROL_INVALID;
    } else {
        requested_command = command;
        requested_value = value;
        if (command == PLAYER_COMMAND_PLAY) {
            memcpy(requested_path, path, length + 1U);
        }
        command_pending = true;
        diagnostics.command_pending = true;
        if ((command == PLAYER_COMMAND_PLAY || command == PLAYER_COMMAND_STOP) &&
            reader_active) {
            stop_requested = true;
        }
        if (command == PLAYER_COMMAND_STOP && diagnostics.state != PLAYER_STOPPED) {
            stop_requested = true;
        }
    }
    unlock_shared();
    if (result == PLAYER_CONTROL_OK) {
        require_os(os_event_set(&events, EVENT_CONTROL | EVENT_DATA | EVENT_SPACE));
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
    if (command_pending || reader_active || scan_pending ||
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

bool player_library_path(uint32_t index, char *path, size_t capacity)
{
    bool available = false;
    if (path == NULL || capacity == 0) {
        return false;
    }
    lock_shared();
    if (library_snapshot.status != LIBRARY_SCANNING && index < library_snapshot.count &&
        strlen(library_index.paths[index]) < capacity) {
        memcpy(path, library_index.paths[index], strlen(library_index.paths[index]) + 1U);
        available = true;
    }
    unlock_shared();
    return available;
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
    (void)context;
    lock_shared();
    library_snapshot.count = library_index.count;
    unlock_shared();
    os_delay_ms(1U);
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

static void read_track(void)
{
    TrackReadResult value;
    TrackReadResult closed;
    bool stop;
    lock_shared();
    stop = stop_requested;
    unlock_shared();
    if (stop) {
        return;
    }
    {
        unsigned int slot = metadata_slot ^ 1U;
        metadata_load(track_path, &track_metadata[slot]);
        lock_shared();
        metadata_slot = slot;
        metadata_ready = true;
        stop = stop_requested;
        unlock_shared();
        if (stop) {
            return;
        }
    }
    value = track_open(track_path);
    if (value != TRACK_OK) {
        reader_failed(value == TRACK_BAD_TAG ? PLAYER_SOURCE_TAG : PLAYER_SOURCE_OPEN,
                      track_last_error());
    }
    while (value == TRACK_OK) {
        size_t space;
        size_t count = 0;
        size_t written;
        lock_shared();
        stop = stop_requested;
        space = stream_buffer_free(&ring);
        unlock_shared();
        if (stop) {
            break;
        }
        if (space == 0) {
            require_os(await_events(EVENT_SPACE | EVENT_STOP, OS_WAIT_FOREVER));
            continue;
        }
        if (space > sizeof read_buffer) {
            space = sizeof read_buffer;
        }
        value = track_read(read_buffer, space, &count);
        if (value == TRACK_EOF) {
            break;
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
        lock_shared();
        written = stream_buffer_write(&ring, read_buffer, count);
        unlock_shared();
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
    reader_eof = value == TRACK_EOF && !reader_error;
    unlock_shared();
    require_os(os_event_set(&events, EVENT_DATA));
}

void player_reader_task(void *argument)
{
    (void)argument;
    for (;;) {
        bool scan;
        require_os(await_events(EVENT_START | EVENT_SCAN, OS_WAIT_FOREVER));
        lock_shared();
        scan = scan_pending;
        scan_pending = false;
        unlock_shared();
        if (scan) {
            (void)library_scan(&library_index, "0:", scan_progress, NULL);
            lock_shared();
            library_snapshot.status = library_index.status;
            library_snapshot.count = library_index.count;
            library_snapshot.error = library_index.error;
            unlock_shared();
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

static PcmResult record_decoded_frame(const AudioPcmInfo *info)
{
    if (info->frames != PLAYER_PCM_FRAMES ||
        (info->input_channels != 1 && info->input_channels != 2) ||
        info->bitrate == 0 ||
        (info->sample_rate != 44100U && info->sample_rate != 48000U) ||
        (stream_rate != 0 && stream_rate != info->sample_rate)) {
        record_error(PLAYER_ERROR_DECODER, PLAYER_SOURCE_DECODER, -10003);
        return PCM_FAILED;
    }
    stream_rate = info->sample_rate;
    lock_shared();
    diagnostics.sample_rate = stream_rate;
    diagnostics.input_channels = info->input_channels;
    if (diagnostics.min_bitrate == 0 || info->bitrate < diagnostics.min_bitrate) {
        diagnostics.min_bitrate = info->bitrate;
    }
    if (info->bitrate > diagnostics.max_bitrate) {
        diagnostics.max_bitrate = info->bitrate;
    }
    diagnostics.decoded_frames++;
    unlock_shared();
    return PCM_READY;
}

static PcmResult finish_decoder_eof(int16_t *pcm)
{
    AudioPcmInfo info;
    AudioDecoderResult finished = audio_decoder_finish(
        pcm, PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS, &info);
    if (finished == AUDIO_DEC_FRAME_READY) {
        return record_decoded_frame(&info);
    }
    if (finished == AUDIO_DEC_END) {
        return PCM_END;
    }
    if (finished == AUDIO_DEC_TRUNCATED) {
        record_error(PLAYER_ERROR_TRUNCATED, PLAYER_SOURCE_DECODER,
                     audio_decoder_last_error());
    } else {
        record_error(PLAYER_ERROR_DECODER, PLAYER_SOURCE_DECODER,
                     audio_decoder_last_error());
    }
    return PCM_FAILED;
}

static PcmResult next_pcm(int16_t *pcm, bool active, uint32_t expected)
{
    for (;;) {
        size_t taken;
        size_t remaining;
        size_t consumed;
        uint8_t *cursor;
        bool eof;
        bool error;
        bool retry;
        bool stop;
        AudioDecoderResult value;
        AudioPcmInfo info;
        if (active) {
            AudioDmaSnapshot progress = audio_out_progress();
            if (!progress_valid(&progress, expected)) {
                return PCM_FAILED;
            }
        }
        lock_shared();
        stop = stop_requested;
        error = reader_error;
        taken = stream_buffer_read(&ring, input + input_used, sizeof input - input_used);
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
        if (input_used == 0 && eof) {
            return finish_decoder_eof(pcm);
        }
        cursor = input;
        remaining = input_used;
        value = audio_decoder_decode(&cursor, &remaining, pcm,
                                     PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS, &info);
        consumed = input_used - remaining;
        if (consumed != 0) {
            memmove(input, cursor, remaining);
        }
        input_used = remaining;
        if (value == AUDIO_DEC_FRAME_READY) {
            return record_decoded_frame(&info);
        }
        if (value == AUDIO_DEC_END) {
            return PCM_END;
        }
        if (value == AUDIO_DEC_FRAME_SKIPPED && consumed != 0) {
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
            if (input_used == 0) {
                return finish_decoder_eof(pcm);
            }
            record_error(PLAYER_ERROR_TRUNCATED, PLAYER_SOURCE_DECODER,
                         audio_decoder_last_error());
            return PCM_FAILED;
        }
        if (input_used == sizeof input) {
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

static bool active_control(uint32_t handled)
{
    PlayerCommand command = PLAYER_COMMAND_PLAY;
    uint32_t value = 0;
    bool pending;
    bool stop;
    PlayerState state;
    AudioOutResult result;
    lock_shared();
    stop = stop_requested;
    state = diagnostics.state;
    pending = command_pending;
    if (pending) {
        command = requested_command;
        value = requested_value;
    }
    unlock_shared();
    if (stop || (pending && (command == PLAYER_COMMAND_PLAY || command == PLAYER_COMMAND_STOP))) {
        return false;
    }
    if (!pending || (state != PLAYER_PAUSED && audio_out_progress().sequence != handled)) {
        return true;
    }
    lock_shared();
    command_pending = false;
    diagnostics.command_pending = false;
    unlock_shared();
    if (command == PLAYER_COMMAND_PAUSE) {
        result = audio_out_pause();
        if (result == AUDIO_OUT_OK) {
            resume_state = state;
            lock_shared();
            diagnostics.state = PLAYER_PAUSED;
            unlock_shared();
        }
    } else if (command == PLAYER_COMMAND_RESUME) {
        result = audio_out_resume();
        if (result == AUDIO_OUT_OK) {
            lock_shared();
            diagnostics.state = resume_state;
            unlock_shared();
        }
    } else {
        result = audio_out_volume(value);
        if (result == AUDIO_OUT_OK) {
            lock_shared();
            diagnostics.volume = value;
            unlock_shared();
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
    bool valid[2] = {true, false};
    bool exhausted = false;
    bool drain_target_set = false;
    uint32_t drain_target = 0;
    uint32_t handled = 0;
    uint32_t last_dma_tick;
    uint32_t dma_timeout;
    AudioOutResult output;
    PlayerSource output_source = PLAYER_SOURCE_AUDIO_INIT;
    AudioFormat format = audio_format_from_path(track_path);
    PcmResult pcm;
    lock_shared();
    diagnostics.format = format;
    unlock_shared();
    if (audio_decoder_reset(format) != AUDIO_DEC_OK) {
        record_error(PLAYER_ERROR_DECODER, PLAYER_SOURCE_DECODER, audio_decoder_last_error());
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
        stop = stop_requested;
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
    pcm = next_pcm(prime[0], false, 0);
    if (pcm == PCM_END) {
        record_error(PLAYER_ERROR_EMPTY, PLAYER_SOURCE_DECODER, 0);
    }
    if (pcm != PCM_READY) {
        finish_player();
        return;
    }
    pcm = next_pcm(prime[1], false, 0);
    if (pcm == PCM_FAILED || pcm == PCM_CANCELLED) {
        finish_player();
        return;
    }
    valid[1] = pcm == PCM_READY;
    exhausted = pcm == PCM_END;
    if (exhausted) {
        memset(prime[1], 0, sizeof prime[1]);
    }
    audio_attempted = true;
    output = audio_out_init(stream_rate, audio_notification, &events);
    if (output == AUDIO_OUT_OK) {
        output = audio_out_prime(prime[0], prime[1], PLAYER_PCM_FRAMES);
    }
    if (output == AUDIO_OUT_OK) {
        bool failed;
        lock_shared();
        failed = reader_error;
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
    diagnostics.state = exhausted ? PLAYER_DRAINING : PLAYER_PLAYING;
    unlock_shared();
    last_dma_tick = os_time_ms();
    dma_timeout = (PLAYER_PCM_FRAMES * 1500U + stream_rate - 1U) / stream_rate;
    for (;;) {
        AudioDmaSnapshot progress;
        bool error;
        bool paused;
        uint32_t elapsed;
        uint8_t half;
        if (!active_control(handled)) {
            finish_player();
            return;
        }
        lock_shared();
        paused = diagnostics.state == PLAYER_PAUSED;
        unlock_shared();
        if (paused) {
            require_os(await_events(EVENT_CONTROL | EVENT_DATA, OS_WAIT_FOREVER));
            last_dma_tick = os_time_ms();
            continue;
        }
        elapsed = os_time_ms() - last_dma_tick;
        if (elapsed < dma_timeout) {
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
            (progress.sequence != handled && progress.sequence - handled != 1U)) {
            (void)progress_valid(&progress, handled + 1U);
            finish_player();
            return;
        }
        if (progress.sequence == handled) {
            if (os_time_ms() - last_dma_tick >= dma_timeout) {
                record_error(PLAYER_ERROR_DEADLINE, PLAYER_SOURCE_AUDIO_REFILL, OS_TIMEOUT);
                finish_player();
                return;
            }
            continue;
        }
        last_dma_tick = os_time_ms();
        half = (uint8_t)((progress.sequence - 1U) & 1U);
        lock_shared();
        diagnostics.dma_sequence = progress.sequence;
        if (valid[half]) {
            diagnostics.played_frames += PLAYER_PCM_FRAMES;
            diagnostics.consumed_frames += PLAYER_PCM_FRAMES;
        }
        unlock_shared();
        valid[half] = false;
        if (drain_target_set && progress.sequence == drain_target) {
            lock_shared();
            diagnostics.completed = true;
            unlock_shared();
            finish_player();
            return;
        }
        if (!exhausted) {
            pcm = next_pcm(staging, true, progress.sequence);
            if (pcm == PCM_FAILED || pcm == PCM_CANCELLED) {
                finish_player();
                return;
            }
            exhausted = pcm == PCM_END;
            valid[half] = pcm == PCM_READY;
        }
        if (exhausted) {
            memset(staging, 0, sizeof staging);
            lock_shared();
            diagnostics.state = PLAYER_DRAINING;
            unlock_shared();
            if (!valid[0] && !valid[1] && !drain_target_set) {
                drain_target = progress.sequence + 1U;
                drain_target_set = true;
            }
        }
        {
            AudioDmaSnapshot current = audio_out_progress();
            if (!progress_valid(&current, progress.sequence)) {
                finish_player();
                return;
            }
        }
        output = audio_out_refill(progress.sequence, staging, PLAYER_PCM_FRAMES);
        if (output != AUDIO_OUT_OK) {
            record_error(output == AUDIO_OUT_LATE ? PLAYER_ERROR_DEADLINE : PLAYER_ERROR_AUDIO,
                         PLAYER_SOURCE_AUDIO_REFILL, (int32_t)output);
            finish_player();
            return;
        }
        handled = progress.sequence;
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
        pending = command_pending;
        unlock_shared();
        if (!pending) {
            require_os(await_events(EVENT_CONTROL, OS_WAIT_FOREVER));
        }
        lock_shared();
        if (!command_pending) {
            unlock_shared();
            continue;
        }
        command = requested_command;
        value = requested_value;
        command_pending = false;
        diagnostics.command_pending = false;
        if (command == PLAYER_COMMAND_PLAY) {
            uint32_t generation = diagnostics.generation + 1U;
            uint32_t volume = diagnostics.volume;
            PlayerFault previous = diagnostics.first_error.code != PLAYER_ERROR_NONE ?
                                   diagnostics.last_error : diagnostics.previous_error;
            PlayerDiagnostics initial = {PLAYER_STARTING};
            initial.generation = generation;
            initial.volume = volume;
            initial.previous_error = previous;
            initial.min_ring_bytes = PLAYER_RING_CAPACITY;
            diagnostics = initial;
            memcpy(track_path, requested_path, strlen(requested_path) + 1U);
            input_used = 0;
            stream_rate = 0;
            reader_eof = false;
            reader_error = false;
            stop_requested = false;
            audio_attempted = false;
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
        } else if (command == PLAYER_COMMAND_VOLUME) {
            AudioOutResult result = audio_out_volume(value);
            if (result != AUDIO_OUT_OK) {
                record_error(PLAYER_ERROR_AUDIO, PLAYER_SOURCE_AUDIO_START, (int32_t)result);
            } else {
                lock_shared();
                diagnostics.volume = value;
                unlock_shared();
            }
        }
    }
}

void player_get_diagnostics(PlayerDiagnostics *out)
{
    AudioOutDiagnostics audio;
    SdDiskDiagnostics sd;
    assert(out != NULL);
    audio_out_get_diagnostics(&audio);
    sd_diskio_get_diagnostics(&sd);
    if (initialized) {
        lock_shared();
    }
    *out = diagnostics;
    out->isr_error = isr_error;
    out->audio = audio;
    out->sd = sd;
    if (initialized) {
        unlock_shared();
    }
}
