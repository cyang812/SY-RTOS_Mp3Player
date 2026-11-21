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

static ScriptTask tasks[2];
static void *scheduler;
static int current_task = -1;
static bool in_isr;
static bool mutex_locked;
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
static uint32_t starts;
static uint32_t stops;
static uint32_t refills;
static uint32_t refills_at_failure;
static uint32_t stop_sequence;
static uint32_t committed;
static uint32_t ticks;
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
    assert(current_task == 0 && !mutex_locked && !in_isr);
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

TrackReadResult track_open(const char *path)
{
    assert(current_task == 1 && !mutex_locked && strcmp(path, "demo.mp3") == 0);
    if (fail_open) {
        track_error = 4;
        return TRACK_NOT_FOUND;
    }
    if (bad_tag) {
        track_error = 3;
        return TRACK_BAD_TAG;
    }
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

#ifndef PLAYER_USE_HELIX
Mp3Result mp3_init(void)
{
    assert(current_task == 0 && !mutex_locked);
    return MP3_OK;
}

Mp3Result mp3_decode(uint8_t **input, size_t *left, int16_t *pcm,
                     size_t capacity, Mp3PcmInfo *info)
{
    size_t index;
    assert(current_task == 0 && !mutex_locked && capacity >= 2304);
    memset(info, 0, sizeof *info);
    if (*left < 4) {
        return MP3_NEED_INPUT;
    }
    if (fail_decode) {
        return MP3_CORRUPT;
    }
    if (skip_dma_during_decode && audio_running && !injected) {
        injected = true;
        pump_dma();
    }
    *input += 4;
    *left -= 4;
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
    if (fail_read_during_init) {
        during_audio_init = true;
        os_delay_ms(50U);
        during_audio_init = false;
    }
    return AUDIO_OUT_OK;
}

AudioOutResult audio_out_prime(const int16_t *first, const int16_t *second, size_t frames)
{
    assert(!mutex_locked && frames == 1152 && starts == 0);
#ifdef PLAYER_USE_HELIX
    assert(block_label(first) == 0 && block_label(second) == 0);
    halves[0] = 1;
    halves[1] = 2;
#else
    halves[0] = block_label(first);
    halves[1] = block_label(second);
#endif
    assert(halves[0] == 1);
    assert(halves[1] == (file_length >= 8 ? 2 : 0));
    return AUDIO_OUT_OK;
}

AudioOutResult audio_out_start(void)
{
    assert(!mutex_locked && halves[0] == 1 && starts == 0);
    if (fail_start) {
        return AUDIO_OUT_HW_ERROR;
    }
    starts++;
    audio_running = true;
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
    scheduler = ConvertThreadToFiber(NULL);
    assert(scheduler != NULL);
    tasks[0].entry = player_audio_task;
    tasks[1].entry = player_reader_task;
    for (index = 0; index < 2; ++index) {
        tasks[index].fiber = CreateFiber(0, run_task, &tasks[index]);
        assert(tasks[index].fiber != NULL);
    }
    for (step = 0; step < 10000; ++step) {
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
    if (strcmp(name, "short-read") == 0) {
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
    {
        size_t bytes = mp3_fixture(file_data + 4094, sizeof file_data - 4094,
                                   44100, 2, 128, false, 0);
        assert(bytes == 417);
        memcpy(file_data + 4094 + bytes, file_data + 4094, bytes);
        file_length = 4094 + 2 * bytes;
    }
#endif
    assert(player_init("demo.mp3"));
    execute();
    player_get_diagnostics(&diagnostics);
    assert(!opened);
    if (strcmp(name, "normal") == 0 || strcmp(name, "short-read") == 0 ||
        strcmp(name, "single-frame") == 0 || strcmp(name, "buffered-resync") == 0) {
        uint32_t expected = strcmp(name, "single-frame") == 0 ? 1U :
                            strcmp(name, "buffered-resync") == 0 ? 2U : 3U;
        assert(diagnostics.state == PLAYER_STOPPED && !led);
        assert(diagnostics.first_error.code == PLAYER_ERROR_NONE);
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
        "buffered-resync"
#else
        "normal", "short-read", "single-frame", "empty", "missing", "read-error",
        "truncated", "missed-dma", "decoder-error", "stop-error", "notify-error",
        "hardware-error", "bad-tag", "start-error", "init-read-error"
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
