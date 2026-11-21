#include "player.h"
#include <assert.h>
#include <stddef.h>
#include <string.h>
#include "board.h"
#include "mp3_stream.h"
#include "os.h"
#include "player_config.h"
#include "stream_buffer.h"
#include "track_reader.h"

#define EVENT_DATA  1U
#define EVENT_SPACE 2U
#define EVENT_DMA   4U
#define EVENT_STOP  8U
#define EVENT_PARK  UINT32_C(0x80000000)
#define REFILL_GUARD (PLAYER_PCM_FRAMES / 4U + 32U)

typedef enum { PCM_READY, PCM_END, PCM_FAILED } PcmResult;

static OsMutex shared;
static OsEventFlags events;
static StreamBuffer ring;
static uint8_t encoded[PLAYER_RING_CAPACITY];
static uint8_t read_buffer[PLAYER_STORAGE_CHUNK];
static uint8_t input[PLAYER_INPUT_CAPACITY];
static int16_t prime[2][PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS];
static int16_t staging[PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS];
static char track_path[64];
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

static BOARD_NORETURN void park(void)
{
    for (;;) {
        require_os(await_events(EVENT_PARK, OS_WAIT_FOREVER));
    }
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

static BOARD_NORETURN void finish_player(void)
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
    refresh_audio_statistics();
    lock_shared();
    failed = diagnostics.first_error.code != PLAYER_ERROR_NONE;
    diagnostics.state = failed ? PLAYER_ERROR : PLAYER_STOPPED;
    unlock_shared();
    board_led_set(failed);
    park();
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
    if (path != NULL) {
        while (length < sizeof track_path && path[length] != '\0') {
            length++;
        }
    }
    if (path == NULL || length == 0 || length == sizeof track_path) {
        record_locked(PLAYER_ERROR_ARGUMENT, PLAYER_SOURCE_CONFIG, -1);
        diagnostics.state = PLAYER_ERROR;
        return false;
    }
    memcpy(track_path, path, length + 1U);
    stream_buffer_init(&ring, encoded, sizeof encoded);
    value = os_mutex_init(&shared, OS_MUTEX_NORMAL);
    if (value == OS_SUCCESS) {
        value = os_event_init(&events, 0);
    }
    if (value != OS_SUCCESS) {
        record_locked(PLAYER_ERROR_OS, PLAYER_SOURCE_OS, (int32_t)value);
        diagnostics.state = PLAYER_ERROR;
        return false;
    }
    initialized = true;
    return true;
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

void player_reader_task(void *argument)
{
    TrackReadResult value;
    TrackReadResult closed;
    bool stop;
    (void)argument;
    lock_shared();
    stop = stop_requested;
    unlock_shared();
    if (stop) {
        park();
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
    park();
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
        Mp3Result value;
        Mp3PcmInfo info;
        if (active) {
            AudioDmaSnapshot progress = audio_out_progress();
            if (!progress_valid(&progress, expected)) {
                return PCM_FAILED;
            }
        }
        lock_shared();
        error = reader_error;
        taken = stream_buffer_read(&ring, input + input_used, sizeof input - input_used);
        eof = reader_eof && stream_buffer_used(&ring) == 0;
        if (active && !reader_eof && stream_buffer_used(&ring) < diagnostics.min_ring_bytes) {
            diagnostics.min_ring_bytes = (uint32_t)stream_buffer_used(&ring);
        }
        unlock_shared();
        if (error) {
            return PCM_FAILED;
        }
        input_used += taken;
        if (taken != 0) {
            require_os(os_event_set(&events, EVENT_SPACE));
        }
        if (input_used == 0 && eof) {
            return PCM_END;
        }
        cursor = input;
        remaining = input_used;
        value = mp3_decode(&cursor, &remaining, pcm,
                            PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS, &info);
        consumed = input_used - remaining;
        if (consumed != 0) {
            memmove(input, cursor, remaining);
        }
        input_used = remaining;
        if (value == MP3_FRAME_READY) {
            if (info.frames != PLAYER_PCM_FRAMES ||
                (info.input_channels != 1 && info.input_channels != 2) ||
                info.bitrate == 0 ||
                (info.sample_rate != 44100U && info.sample_rate != 48000U) ||
                (stream_rate != 0 && stream_rate != info.sample_rate)) {
                record_error(PLAYER_ERROR_DECODER, PLAYER_SOURCE_DECODER, -10003);
                return PCM_FAILED;
            }
            stream_rate = info.sample_rate;
            lock_shared();
            diagnostics.sample_rate = stream_rate;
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
        if (value == MP3_FRAME_SKIPPED && consumed != 0) {
            continue;
        }
        if (value != MP3_NEED_INPUT) {
            record_error(PLAYER_ERROR_DECODER, PLAYER_SOURCE_DECODER, mp3_last_error());
            return PCM_FAILED;
        }
        if (eof) {
            if (input_used == 0) {
                return PCM_END;
            }
            record_error(PLAYER_ERROR_TRUNCATED, PLAYER_SOURCE_DECODER, mp3_last_error());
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
            (void)await_events(EVENT_DATA | EVENT_DMA, timeout);
        } else if (await_events(EVENT_DATA, 10000U) == OS_TIMEOUT) {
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

void player_audio_task(void *argument)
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
    PcmResult pcm;
    (void)argument;
    if (mp3_init() != MP3_OK) {
        record_error(PLAYER_ERROR_DECODER, PLAYER_SOURCE_DECODER, mp3_last_error());
        finish_player();
    }
    for (;;) {
        size_t buffered;
        bool eof;
        bool error;
        lock_shared();
        buffered = stream_buffer_used(&ring);
        eof = reader_eof;
        error = reader_error;
        unlock_shared();
        if (error) {
            finish_player();
        }
        if (buffered >= PLAYER_PREFILL_BYTES || eof) {
            break;
        }
        if (await_events(EVENT_DATA, 10000U) == OS_TIMEOUT) {
            record_error(PLAYER_ERROR_STORAGE, PLAYER_SOURCE_OPEN, OS_TIMEOUT);
            finish_player();
        }
    }
    pcm = next_pcm(prime[0], false, 0);
    if (pcm == PCM_END) {
        record_error(PLAYER_ERROR_EMPTY, PLAYER_SOURCE_DECODER, 0);
    }
    if (pcm != PCM_READY) {
        finish_player();
    }
    pcm = next_pcm(prime[1], false, 0);
    if (pcm == PCM_FAILED) {
        finish_player();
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
        }
        output_source = PLAYER_SOURCE_AUDIO_START;
        output = audio_out_start();
    }
    if (output != AUDIO_OUT_OK) {
        record_error(PLAYER_ERROR_AUDIO, output_source, (int32_t)output);
        finish_player();
    }
    lock_shared();
    diagnostics.state = exhausted ? PLAYER_DRAINING : PLAYER_PLAYING;
    unlock_shared();
    last_dma_tick = os_time_ms();
    dma_timeout = (PLAYER_PCM_FRAMES * 1500U + stream_rate - 1U) / stream_rate;
    for (;;) {
        AudioDmaSnapshot progress;
        bool error;
        uint32_t elapsed = os_time_ms() - last_dma_tick;
        uint8_t half;
        if (elapsed < dma_timeout) {
            (void)await_events(EVENT_DATA | EVENT_DMA, dma_timeout - elapsed);
        }
        lock_shared();
        error = reader_error;
        unlock_shared();
        if (error) {
            finish_player();
        }
        progress = audio_out_progress();
        if (isr_error != 0) {
            record_error(PLAYER_ERROR_OS, PLAYER_SOURCE_OS, (int32_t)isr_error);
            finish_player();
        }
        if (progress.error_flags != 0 ||
            (progress.sequence != handled && progress.sequence - handled != 1U)) {
            (void)progress_valid(&progress, handled + 1U);
            finish_player();
        }
        if (progress.sequence == handled) {
            if (os_time_ms() - last_dma_tick >= dma_timeout) {
                record_error(PLAYER_ERROR_DEADLINE, PLAYER_SOURCE_AUDIO_REFILL, OS_TIMEOUT);
                finish_player();
            }
            continue;
        }
        last_dma_tick = os_time_ms();
        half = (uint8_t)((progress.sequence - 1U) & 1U);
        lock_shared();
        diagnostics.dma_sequence = progress.sequence;
        if (valid[half]) {
            diagnostics.played_frames += PLAYER_PCM_FRAMES;
        }
        unlock_shared();
        valid[half] = false;
        if (drain_target_set && progress.sequence == drain_target) {
            finish_player();
        }
        if (!exhausted) {
            pcm = next_pcm(staging, true, progress.sequence);
            if (pcm == PCM_FAILED) {
                finish_player();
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
            }
        }
        output = audio_out_refill(progress.sequence, staging, PLAYER_PCM_FRAMES);
        if (output != AUDIO_OUT_OK) {
            record_error(output == AUDIO_OUT_LATE ? PLAYER_ERROR_DEADLINE : PLAYER_ERROR_AUDIO,
                         PLAYER_SOURCE_AUDIO_REFILL, (int32_t)output);
            finish_player();
        }
        handled = progress.sequence;
        refresh_audio_statistics();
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
