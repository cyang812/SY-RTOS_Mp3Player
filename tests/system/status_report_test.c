#include <assert.h>
#include <limits.h>
#include <setjmp.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "board.h"
#include "os.h"
#include "status_report.h"
#include "control_bus.h"
#include "display.h"
#include "net_service.h"
#include "player_ui.h"
#include "uart_cmd.h"

uint32_t SystemCoreClock = 216000000U;

static jmp_buf end_task;
static char captured[8192];
static size_t captured_bytes;
static char phase_writes[4][768];
static size_t phase_write_lengths[4];
static unsigned int phase_write_count;
static unsigned int total_write_calls;
static char partial_line[768];
static size_t partial_line_len;
static uint32_t last_write_net_polls;
static bool expect_net_poll_before_write;
static size_t max_chunk_write_len;
static size_t min_line_write_len;
static unsigned int chunk_slice_calls;
static unsigned int inter_chunk_net_polls;
static bool post_final_slice_checked;
static unsigned int target_phases = 3U;
static unsigned int phase;
static unsigned int delays;
static uint32_t fake_now_ms;
static uint32_t cmd_reset_calls;
static uint32_t cmd_poll_calls;
static uint32_t net_poll_calls;
static uint32_t last_net_poll_ms;
static bool fake_fast_poll;
static bool force_net_fail;
static bool wake_mid_period;
static bool io_failure;
static bool force_msp_fail;
static OsStackUsage fake_stacks[5];
static uint32_t fake_stack_count;
static uint32_t stack_usage_calls;
static bool fake_msp_ok;
static uint32_t fake_msp_used;
static uint32_t fake_msp_total;

static void reset_fake_stacks(void)
{
    /* Deliberately ordered differently from output to verify name-based lookup. */
    static const OsStackUsage defaults[5] = {
        {"ui", 16384U, 6144U, 10240U},
        {"status", 16384U, 1536U, 14848U},
        {"reader", 16384U, 2048U, 14336U},
        {"audio", 16384U, 512U, 15872U},
        {"idle", 16384U, 256U, 16128U},
    };
    memcpy(fake_stacks, defaults, sizeof defaults);
    fake_stack_count = 5U;
    stack_usage_calls = 0U;
    fake_msp_ok = true;
    fake_msp_used = 768U;
    fake_msp_total = 4096U;
}

uint32_t os_stack_count(void)
{
    return fake_stack_count;
}

bool os_stack_usage(uint32_t index, OsStackUsage *usage)
{
    stack_usage_calls++;
    if (usage == NULL || index >= fake_stack_count) {
        return false;
    }
    *usage = fake_stacks[index];
    return true;
}

bool board_msp_stack_usage(uint32_t *used_bytes, uint32_t *total_bytes)
{
    if (!fake_msp_ok || used_bytes == NULL || total_bytes == NULL) {
        return false;
    }
    *used_bytes = fake_msp_used;
    *total_bytes = fake_msp_total;
    return true;
}

bool console_write(const unsigned char *bytes, size_t count)
{
    assert(bytes != NULL);
    assert(count > 0U && count < 768U);
    if (fake_fast_poll) {
        assert(count <= 96U);
        if (expect_net_poll_before_write) {
            assert(net_poll_calls > last_write_net_polls);
            inter_chunk_net_polls += (net_poll_calls - last_write_net_polls);
        }
        chunk_slice_calls++;
        if (count > max_chunk_write_len) {
            max_chunk_write_len = count;
        }
        last_write_net_polls = net_poll_calls;
        assert(partial_line_len + count < sizeof partial_line);
        memcpy(partial_line + partial_line_len, bytes, count);
        partial_line_len += count;
        partial_line[partial_line_len] = '\0';
        total_write_calls++;
        if (io_failure && phase == 1U) {
            return false;
        }
        assert(captured_bytes + count < sizeof captured);
        memcpy(captured + captured_bytes, bytes, count);
        captured_bytes += count;
        captured[captured_bytes] = '\0';
        if (partial_line_len >= 2U &&
            partial_line[partial_line_len - 2U] == '\r' &&
            partial_line[partial_line_len - 1U] == '\n') {
            assert(phase_write_count < 4U);
            if (partial_line_len < min_line_write_len) {
                min_line_write_len = partial_line_len;
            }
            memcpy(phase_writes[phase_write_count], partial_line, partial_line_len + 1U);
            phase_write_lengths[phase_write_count] = partial_line_len;
            phase_write_count++;
            partial_line_len = 0U;
            partial_line[0] = '\0';
        }
        expect_net_poll_before_write = true;
        return true;
    }
    assert(count > 1U && bytes[count - 2U] == '\r' && bytes[count - 1U] == '\n');
    assert(phase_write_count < 4U);
    memcpy(phase_writes[phase_write_count], bytes, count);
    phase_writes[phase_write_count][count] = '\0';
    phase_write_lengths[phase_write_count] = count;
    phase_write_count++;
    total_write_calls++;
    if (io_failure && phase == 1U) {
        return false;
    }
    assert(captured_bytes + count < sizeof captured);
    memcpy(captured + captured_bytes, bytes, count);
    captured_bytes += count;
    captured[captured_bytes] = '\0';
    return true;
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

    player.state = PLAYER_PAUSED;
    assert(status_format(text, sizeof text, &player, &console, SystemCoreClock) > 0);
    assert(strstr(text, "state=PAUSED") != NULL);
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

    console.fault = CONSOLE_FAULT_OS;
    console.failures = 3;
    console.hal_status = 0;
    console.hal_error = 0;
    length = status_format(text, sizeof text, &player, &console, SystemCoreClock);
    assert(length > 0 && (size_t)length < sizeof text);
    assert(strstr(text, "uart=OS/3/0/0x0") != NULL);
    console.fault = (ConsoleFault)99;
    assert(status_format(text, sizeof text, &player, &console, SystemCoreClock) < 0);
    console.fault = CONSOLE_FAULT_TRANSMIT;

    memset(guarded, 0xA5, sizeof guarded);
    length = status_format((char *)guarded, 8, &player, &console, SystemCoreClock);
    assert(length >= 8 && guarded[7] == 0 && guarded[8] == 0xA5 && guarded[9] == 0xA5);
    assert(status_format(text, sizeof text, &player, &console, 0) < 0);
    assert(status_format(text, sizeof text, &player, &console, 1) < 0);
    assert(status_format(NULL, sizeof text, &player, &console, SystemCoreClock) < 0);
    assert(status_format(text, sizeof text, NULL, &console, SystemCoreClock) < 0);
    player.state = (PlayerState)99;
    assert(status_format(text, sizeof text, &player, &console, SystemCoreClock) < 0);

    reset_fake_stacks();
    length = status_format_stacks(text, sizeof text);
    assert(length > 0 && (size_t)length < sizeof text);
    assert(stack_usage_calls == 5U);
    assert(strcmp(text,
        "[stack] audio=512/16384 reader=2048/16384 status=1536/16384 "
        "ui=6144/16384 idle=256/16384 msp=768/4096\r\n") == 0);
    assert(status_format_stacks(NULL, sizeof text) < 0);
    assert(status_format_stacks(text, 0) < 0);
    memset(guarded, 0xA5, sizeof guarded);
    length = status_format_stacks((char *)guarded, 8);
    assert(length >= 8 && guarded[7] == 0 && guarded[8] == 0xA5 && guarded[9] == 0xA5);

    fake_stacks[0].name = "other";
    assert(status_format_stacks(text, sizeof text) < 0);
    reset_fake_stacks();
    fake_stack_count = 0U;
    assert(status_format_stacks(text, sizeof text) < 0);
    reset_fake_stacks();
    fake_msp_ok = false;
    assert(status_format_stacks(text, sizeof text) < 0);
    reset_fake_stacks();
    puts("PASS: bounded status, typed faults and overflow-safe integer timing");
}

void player_get_diagnostics(PlayerDiagnostics *out)
{
    *out = playing();
    out->generation = 7;
    out->command_pending = phase == 1;
    if (phase == 1) {
        out->state = PLAYER_ERROR;
        out->first_error.code = PLAYER_ERROR_STORAGE;
        out->first_error.source = PLAYER_SOURCE_READ;
        out->first_error.detail = 1;
    } else if (phase == 2) {
        out->state = PLAYER_STOPPED;
        out->completed = true;
    }
}

void player_get_library(PlayerLibrary *out)
{
    PlayerLibrary value = {LIBRARY_READY, 3, 0, 7};
    *out = value;
}

void player_ui_get_diagnostics(PlayerUiDiagnostics *out)
{
    memset(out, 0, sizeof *out);
    out->frames = 42;
    out->avg_frame_ms = 4U;
    out->max_frame_ms = 9U;
    out->dma2d_ops = 128U;
    out->vsync_waits = 60U;
    if (phase == 1) {
        out->fault = 2;
        out->assert_file = "fixture-ui.c";
        out->assert_line = 123;
    }
}

void display_get_diagnostics(DisplayDiagnostics *out)
{
    memset(out, 0, sizeof *out);
    if (phase == 1) {
        out->touch_errors = 9;
        out->touch_identity = 0x11U;
    }
}

void control_bus_get_diagnostics(ControlBusDiagnostics *out)
{
    memset(out, 0, sizeof *out);
    if (force_msp_fail || (phase == 1 && !io_failure)) {
        fake_msp_ok = false;
    } else {
        fake_msp_ok = true;
    }
    if (phase == 1) {
        out->fault = CONTROL_BUS_IO;
        out->failures = 9;
        out->hal_status = 3;
        out->hal_error = 0x20;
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

uint32_t os_time_ms(void)
{
    return fake_now_ms;
}

void uart_cmd_reset(void)
{
    cmd_reset_calls++;
}

bool uart_cmd_poll(void)
{
    cmd_poll_calls++;
    return false;
}

void net_service_poll(uint32_t now_ms)
{
    net_poll_calls++;
    last_net_poll_ms = now_ms;
}

bool net_service_active_fast_poll(void)
{
    return fake_fast_poll;
}

int net_service_format_status(char *buf, size_t cap)
{
    if (force_net_fail || buf == NULL || cap == 0U) {
        return -1;
    }
    return snprintf(buf, cap,
        "[net] link=%u speed=100 ip=192.168.1.42 dhcp=BOUND rx=10 tx=5 http=2 ota=IDLE err=0\r\n",
        fake_fast_poll ? 1U : 0U);
}

static void finish_report_period(void)
{
    assert(phase_write_count == 4U);
    assert(phase_write_lengths[0] > 1U && phase_write_lengths[1] > 1U &&
           phase_write_lengths[2] > 1U && phase_write_lengths[3] > 1U);
    assert(strncmp(phase_writes[0], "[mp3] ", 6) == 0 ||
           strncmp(phase_writes[0], "[console] status format failed count=", 37) == 0);
    if (strncmp(phase_writes[0], "[mp3] ", 6) == 0) {
        assert(strstr(phase_writes[0], "\r\n[fault] ") != NULL);
    }
    assert(strncmp(phase_writes[1], "[ui] ", 5) == 0 ||
           strncmp(phase_writes[1], "[console] ui format failed count=", 33) == 0);
    assert(strncmp(phase_writes[2], "[stack] ", 8) == 0 ||
           strncmp(phase_writes[2], "[console] stack format failed count=", 36) == 0);
    assert(strncmp(phase_writes[3], "[net] ", 6) == 0 ||
           strncmp(phase_writes[3], "[console] net format failed count=", 34) == 0);
    phase_write_count = 0U;
    delays++;
    phase++;
    if (phase == target_phases) {
        longjmp(end_task, 1);
    }
}

static uint32_t fast_loop_polls;

bool console_wait_rx(uint32_t timeout_ms)
{
    static uint32_t fast_elapsed;
    if (fake_fast_poll) {
        assert(timeout_ms <= 5U);
        if (fast_loop_polls == 0U) {
            /* Final slice (single-slice [net] line) polled before the wait loop's own poll. */
            assert(net_poll_calls == chunk_slice_calls + 1U);
            inter_chunk_net_polls += (net_poll_calls - last_write_net_polls - 1U);
            post_final_slice_checked = true;
        }
        fast_loop_polls++;
        fake_now_ms += timeout_ms;
        fast_elapsed += timeout_ms;
        if (fast_elapsed >= 1000U) {
            fast_elapsed = 0U;
            finish_report_period();
            return false;
        }
        return false;
    }
    if (wake_mid_period && phase == 0U && timeout_ms == 1000U) {
        fake_now_ms += 250U;
        return true;
    }
    if (wake_mid_period && phase == 0U) {
        assert(timeout_ms == 750U);
    } else {
        assert(timeout_ms == 1000U);
    }
    fake_now_ms += timeout_ms;
    finish_report_period();
    return false;
}

void os_delay_ms(uint32_t milliseconds)
{
    fake_now_ms += milliseconds;
    finish_report_period();
}

static void reporter_check(bool fail_output)
{
    reset_fake_stacks();
    io_failure = fail_output;
    force_msp_fail = false;
    target_phases = 3U;
    phase = 0U;
    delays = 0U;
    fake_now_ms = 0U;
    cmd_reset_calls = 0U;
    cmd_poll_calls = 0U;
    net_poll_calls = 0U;
    last_net_poll_ms = 0U;
    fake_fast_poll = false;
    force_net_fail = false;
    wake_mid_period = !fail_output;
    phase_write_count = 0U;
    total_write_calls = 0U;
    captured_bytes = 0U;
    captured[0] = '\0';
    if (setjmp(end_task) == 0) {
        status_report_task(NULL);
        assert(!"Reporter task returned");
    }
    assert(delays == 3U && total_write_calls == 12U);
    assert(cmd_reset_calls == 1U);
    assert(cmd_poll_calls == (fail_output ? 3U : 4U));
    assert(net_poll_calls == (fail_output ? 3U : 4U));
    assert(strstr(captured, "[net] link=0 speed=100 ip=192.168.1.42 dhcp=BOUND rx=10 tx=5 http=2 ota=IDLE err=0\r\n") != NULL);
    assert(strstr(captured, "state=PLAYING") != NULL);
    assert(strstr(captured, "state=STOPPED") != NULL);
    assert(strstr(captured, "[ui] gen=7 pending=0") != NULL);
    assert(strstr(captured, "pending=0 completed=1") != NULL);
    assert(strstr(captured, "frames=42 fault=0") != NULL);
    assert(strstr(captured, "frame_ms=4/9 dma2d=128 vsync=60") != NULL);
    assert(strstr(captured, "lib_tracks=3 lib_err=0") != NULL);
    assert(strstr(captured,
        "[stack] audio=512/16384 reader=2048/16384 status=1536/16384 "
        "ui=6144/16384 idle=256/16384 msp=768/4096\r\n") != NULL);
    if (!fail_output) {
        assert(strstr(captured, "state=ERROR") != NULL);
        assert(strstr(captured, "first=STORAGE/READ:1") != NULL);
        assert(strstr(captured, "[ui] gen=7 pending=1") != NULL);
        assert(strstr(captured, "frames=42 fault=2") != NULL);
        assert(strstr(captured, "assert=fixture-ui.c:123") != NULL);
        assert(strstr(captured, "touch_err=9") != NULL);
        assert(strstr(captured, "touch_id=0x11") != NULL);
        assert(strstr(captured, "bus=5/9/3/0x20/0") != NULL);
        assert(strstr(captured, "[console] stack format failed count=1\r\n") != NULL);
    } else {
        assert(strstr(captured, "state=ERROR") == NULL);
        assert(strstr(captured, "uart=TRANSMIT/1/0/0x0") != NULL);
    }
    printf("PASS: reporter periodic snapshots%s\n", fail_output ? " after output failure" : "");
}

static void fallback_and_write_failure_count_check(void)
{
    reset_fake_stacks();
    io_failure = false;
    force_msp_fail = true;
    force_net_fail = true;
    fake_fast_poll = false;
    SystemCoreClock = 0U;
    target_phases = 1U;
    phase = 0U;
    delays = 0U;
    fake_now_ms = 0U;
    net_poll_calls = 0U;
    wake_mid_period = false;
    phase_write_count = 0U;
    total_write_calls = 0U;
    captured_bytes = 0U;
    captured[0] = '\0';
    if (setjmp(end_task) == 0) {
        status_report_task(NULL);
        assert(!"Reporter task returned");
    }
    SystemCoreClock = 216000000U;
    force_msp_fail = false;
    force_net_fail = false;
    assert(delays == 1U && total_write_calls == 4U);
    assert(strstr(captured, "[console] status format failed count=6\r\n") != NULL);
    assert(strstr(captured, "[ui] gen=7 pending=0") != NULL);
    assert(strstr(captured, "[console] stack format failed count=7\r\n") != NULL);
    assert(strstr(captured, "[console] net format failed count=8\r\n") != NULL);
}

static void fast_poll_check(void)
{
    PlayerDiagnostics player = playing();
    ConsoleDiagnostics console = healthy_console();
    char expected_status[768];
    int expected_len;

    reset_fake_stacks();
    io_failure = false;
    force_msp_fail = false;
    force_net_fail = false;
    fake_fast_poll = true;
    target_phases = 1U;
    phase = 0U;
    delays = 0U;
    fake_now_ms = 0U;
    cmd_poll_calls = 0U;
    net_poll_calls = 0U;
    last_net_poll_ms = 0U;
    last_write_net_polls = 0U;
    expect_net_poll_before_write = false;
    partial_line_len = 0U;
    partial_line[0] = '\0';
    max_chunk_write_len = 0U;
    min_line_write_len = SIZE_MAX;
    chunk_slice_calls = 0U;
    inter_chunk_net_polls = 0U;
    post_final_slice_checked = false;
    fast_loop_polls = 0U;
    wake_mid_period = false;
    phase_write_count = 0U;
    total_write_calls = 0U;
    captured_bytes = 0U;
    captured[0] = '\0';
    expected_len = status_format(expected_status, sizeof expected_status,
                                 &player, &console, SystemCoreClock);
    assert(expected_len >= 320 && (size_t)expected_len < sizeof expected_status);
    if (setjmp(end_task) == 0) {
        status_report_task(NULL);
        assert(!"Reporter task returned");
    }
    fake_fast_poll = false;
    assert(delays == 1U && fast_loop_polls == 200U);
    assert(post_final_slice_checked);
    assert(min_line_write_len <= 96U);
    assert(net_poll_calls == 200U + chunk_slice_calls);
    assert(inter_chunk_net_polls == chunk_slice_calls);
    assert(last_net_poll_ms == 995U);
    assert(max_chunk_write_len == 96U);
    assert(chunk_slice_calls > 4U);
    assert(strncmp(captured, expected_status, (size_t)expected_len) == 0);
    assert(strstr(captured, "[net] link=1 speed=100 ip=192.168.1.42") != NULL);
    puts("PASS: 5ms fast poll and <=96B chunked telemetry with net_service_poll after every slice");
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
    fallback_and_write_failure_count_check();
    fast_poll_check();
    return 0;
}
