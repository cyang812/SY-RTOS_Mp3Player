#include <assert.h>
#include <corecrt_io.h>
#include <limits.h>
#include <setjmp.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "os.h"
#include "status_report.h"

uint32_t SystemCoreClock = 216000000U;

static jmp_buf end_task;
static FILE *capture;
static unsigned int phase;
static unsigned int delays;
static bool io_failure;

static void __cdecl expected_io_fault(const wchar_t *expression, const wchar_t *function,
                                     const wchar_t *file, unsigned int line, uintptr_t reserved)
{
    (void)expression;
    (void)function;
    (void)file;
    (void)line;
    (void)reserved;
    if (!io_failure || phase != 1) {
        fputs("Unexpected CRT invalid parameter outside the closed-stdout case\n", stderr);
        abort();
    }
}

static PlayerDiagnostics playing(void)
{
    PlayerDiagnostics player = {PLAYER_PLAYING};
    player.sample_rate = 48000;
    player.input_channels = 2;
    player.min_bitrate = 128000;
    player.max_bitrate = 160000;
    player.decoded_frames = 7;
    player.played_frames = 6912;
    player.dma_sequence = 6;
    player.min_ring_bytes = 2048;
    player.max_refill_cycles = 3888000;
    player.max_copy_cycles = 144000;
    return player;
}

static ConsoleDiagnostics healthy_console(void)
{
    ConsoleDiagnostics console = {true, CONSOLE_FAULT_NONE, 0, 0, 0};
    return console;
}

static void format_checks(void)
{
    PlayerDiagnostics player = playing();
    ConsoleDiagnostics console = healthy_console();
    char text[768];
    unsigned char guarded[10];
    int length = status_format(text, sizeof text, &player, &console, SystemCoreClock);
    assert(length > 0 && (size_t)length < sizeof text);
    assert(strstr(text, "state=PLAYING") != NULL && strstr(text, "fs=48000") != NULL);
    assert(strstr(text, "decoded=7") != NULL && strstr(text, "played=6912") != NULL);
    assert(strstr(text, "refill_us=18000") != NULL && strstr(text, "copy_us=666") != NULL);
    assert(strstr(text, "ch=2 br=128000/160000") != NULL);
    assert(strstr(text, "clk=216000000 refill_cycles=3888000 copy_cycles=144000") != NULL);

    player.state = PLAYER_ERROR;
    player.first_error.code = PLAYER_ERROR_STORAGE;
    player.first_error.source = PLAYER_SOURCE_OPEN;
    player.first_error.detail = 4;
    player.last_error.code = PLAYER_ERROR_AUDIO;
    player.last_error.source = PLAYER_SOURCE_AUDIO_STOP;
    player.last_error.detail = -3;
    assert(status_format(text, sizeof text, &player, &console, SystemCoreClock) > 0);
    assert(strstr(text, "first=STORAGE/OPEN:4") != NULL);
    assert(strstr(text, "last=AUDIO/AUDIO_STOP:-3") != NULL);

    player.state = PLAYER_STOPPED;
    player.decoded_frames = UINT32_MAX;
    player.played_frames = UINT32_MAX;
    player.dma_sequence = UINT32_MAX;
    player.underruns = UINT32_MAX;
    player.storage_errors = UINT32_MAX;
    player.decoder_errors = UINT32_MAX;
    player.min_ring_bytes = UINT32_MAX;
    player.max_refill_cycles = UINT32_MAX;
    player.max_copy_cycles = UINT32_MAX;
    player.first_error.detail = INT32_MIN;
    player.last_error.detail = INT32_MAX;
    player.sd.stage = UINT32_MAX;
    player.sd.hal_error = UINT32_MAX;
    player.sd.os_error = UINT32_MAX;
    player.sd.abort_status = UINT32_MAX;
    player.audio.error_flags = UINT32_MAX;
    player.audio.hal_error = UINT32_MAX;
    player.audio.i2c_status = UINT32_MAX;
    player.audio.i2c_error = UINT32_MAX;
    console.fault = CONSOLE_FAULT_TRANSMIT;
    console.failures = UINT32_MAX;
    console.hal_status = UINT32_MAX;
    console.hal_error = UINT32_MAX;
    console.requested_bytes = UINT32_MAX;
    console.remaining_bytes = UINT32_MAX;
    console.elapsed_ms = UINT32_MAX;
    console.status_flags = UINT32_MAX;
    console.max_write_ms = UINT32_MAX;
    player.input_channels = UINT32_MAX;
    player.min_bitrate = UINT32_MAX;
    player.max_bitrate = UINT32_MAX;
    length = status_format(text, sizeof text, &player, &console, SystemCoreClock);
    assert(length > 0 && (size_t)length < sizeof text);
    assert(strstr(text, "decoded=4294967295") != NULL);
    assert(strstr(text, "refill_us=19884107") != NULL);
    assert(strstr(text, "OPEN:-2147483648") != NULL);
    assert(strstr(text, "uart_tx=4294967295/4294967295/4294967295/0xffffffff") != NULL);
    assert(strstr(text, "uart_max_ms=4294967295") != NULL);

    memset(guarded, 0xA5, sizeof guarded);
    length = status_format((char *)guarded, 8, &player, &console, SystemCoreClock);
    assert(length >= 8 && guarded[7] == 0 && guarded[8] == 0xA5 && guarded[9] == 0xA5);
    assert(status_format(text, sizeof text, &player, &console, 0) < 0);
    assert(status_format(text, sizeof text, &player, &console, 1) < 0);
    assert(status_format(NULL, sizeof text, &player, &console, SystemCoreClock) < 0);
    assert(status_format(text, sizeof text, NULL, &console, SystemCoreClock) < 0);
    player.state = (PlayerState)99;
    assert(status_format(text, sizeof text, &player, &console, SystemCoreClock) < 0);
    puts("PASS: bounded status, typed faults and overflow-safe integer timing");
}

void player_get_diagnostics(PlayerDiagnostics *out)
{
    *out = playing();
    if (phase == 1) {
        out->state = PLAYER_ERROR;
        out->first_error.code = PLAYER_ERROR_STORAGE;
        out->first_error.source = PLAYER_SOURCE_READ;
        out->first_error.detail = 1;
        if (io_failure) {
            assert(_close(_fileno(stdout)) == 0);
        }
    } else if (phase == 2) {
        out->state = PLAYER_STOPPED;
    }
}

void console_get_diagnostics(ConsoleDiagnostics *out)
{
    *out = healthy_console();
    if (io_failure && phase == 2) {
        out->fault = CONSOLE_FAULT_TRANSMIT;
        out->failures = 1;
    }
}

void os_delay_ms(uint32_t milliseconds)
{
    assert(milliseconds == 1000);
    delays++;
    phase++;
    if (io_failure && phase == 2) {
        assert(_dup2(_fileno(capture), _fileno(stdout)) == 0);
    }
    if (phase == 3) {
        longjmp(end_task, 1);
    }
}

static void reporter_check(bool fail_output)
{
    char text[4096];
    int saved;
    size_t count;
    _invalid_parameter_handler previous;
    io_failure = fail_output;
    phase = 0;
    delays = 0;
    assert(fflush(stdout) == 0);
    saved = _dup(_fileno(stdout));
    assert(saved >= 0);
    assert(tmpfile_s(&capture) == 0 && capture != NULL);
    assert(_dup2(_fileno(capture), _fileno(stdout)) == 0);
    previous = _set_thread_local_invalid_parameter_handler(expected_io_fault);
    if (setjmp(end_task) == 0) {
        status_report_task(NULL);
        assert(!"Reporter task returned");
    }
    assert(_dup2(saved, _fileno(stdout)) == 0);
    _set_thread_local_invalid_parameter_handler(previous);
    assert(_close(saved) == 0);
    clearerr(stdout);
    assert(delays == 3);
    assert(fseek(capture, 0, SEEK_SET) == 0);
    count = fread(text, 1, sizeof text - 1, capture);
    assert(!ferror(capture));
    text[count] = 0;
    assert(strstr(text, "state=PLAYING") != NULL);
    assert(strstr(text, "state=STOPPED") != NULL);
    if (!fail_output) {
        assert(strstr(text, "state=ERROR") != NULL);
        assert(strstr(text, "first=STORAGE/READ:1") != NULL);
    }
    assert(fclose(capture) == 0);
    printf("PASS: reporter periodic snapshots%s\n", fail_output ? " after output failure" : "");
}

int main(void)
{
    _set_error_mode(_OUT_TO_STDERR);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    assert(setvbuf(stdout, NULL, _IONBF, 0) == 0);
    format_checks();
    reporter_check(false);
    reporter_check(true);
    return 0;
}
