#include "status_report.h"
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include "board.h"
#include "os.h"
#include "system_stm32f7xx.h"
#include "control_bus.h"
#include "display.h"
#include "net_service.h"
#include "player_ui.h"
#include "uart_cmd.h"

static volatile uint32_t report_failures;

static const char *name(unsigned int value, const char *const *names, size_t count)
{
    return value < count ? names[value] : NULL;
}

int status_format(char *buffer, size_t capacity, const PlayerDiagnostics *player,
                  const ConsoleDiagnostics *console, uint32_t core_clock_hz)
{
    static const char *const states[] = {"STARTING", "PLAYING", "DRAINING", "STOPPED", "ERROR", "PAUSED"};
    static const char *const errors[] = {
        "NONE", "ARGUMENT", "OS", "STORAGE", "DECODER", "EMPTY", "TRUNCATED",
        "AUDIO", "DEADLINE", "METADATA"
    };
    static const char *const sources[] = {
        "NONE", "CONFIG", "OS", "OPEN", "READ", "CLOSE", "DECODER",
        "AUDIO_INIT", "AUDIO_START", "AUDIO_REFILL", "AUDIO_STOP", "TAG"
    };
    static const char *const console_faults[] = {
        "NONE", "INIT", "NOT_READY", "ARGUMENT", "CONTEXT", "TRANSMIT", "OS"
    };
    const char *state;
    const char *first_error;
    const char *last_error;
    const char *first_source;
    const char *last_source;
    const char *uart_fault;
    uint64_t refill_us;
    uint64_t copy_us;
    if (buffer == NULL || capacity == 0 || player == NULL || console == NULL ||
        core_clock_hz == 0) {
        return -1;
    }
    state = name((unsigned int)player->state, states, sizeof states / sizeof states[0]);
    first_error = name((unsigned int)player->first_error.code, errors, sizeof errors / sizeof errors[0]);
    last_error = name((unsigned int)player->last_error.code, errors, sizeof errors / sizeof errors[0]);
    first_source = name((unsigned int)player->first_error.source, sources, sizeof sources / sizeof sources[0]);
    last_source = name((unsigned int)player->last_error.source, sources, sizeof sources / sizeof sources[0]);
    uart_fault = name((unsigned int)console->fault, console_faults,
                      sizeof console_faults / sizeof console_faults[0]);
    if (state == NULL || first_error == NULL || last_error == NULL ||
        first_source == NULL || last_source == NULL || uart_fault == NULL) {
        return -1;
    }
    refill_us = (uint64_t)player->max_refill_cycles * 1000000U / core_clock_hz;
    copy_us = (uint64_t)player->max_copy_cycles * 1000000U / core_clock_hz;
    if (refill_us > UINT32_MAX || copy_us > UINT32_MAX) {
        return -1;
    }
    return snprintf(buffer, capacity,
        "[mp3] state=%s fs=%" PRIu32 " ch=%" PRIu32 " br=%" PRIu32 "/%" PRIu32
        " decoded=%" PRIu32 " played=%" PRIu32
        " dma=%" PRIu32 " underrun=%" PRIu32 " sd_err=%" PRIu32 " dec_err=%" PRIu32
        " ring_min=%" PRIu32 " refill_us=%" PRIu32 " copy_us=%" PRIu32
        " clk=%" PRIu32 " refill_cycles=%" PRIu32 " copy_cycles=%" PRIu32 "\r\n"
        "[fault] first=%s/%s:%" PRId32 " last=%s/%s:%" PRId32
        " sd=%" PRIu32 "/0x%" PRIx32 "/%" PRIu32 "/%" PRIu32
        " audio=0x%" PRIx32 "/0x%" PRIx32 " i2c=%" PRIu32 "/0x%" PRIx32
        " uart=%s/%" PRIu32 "/%" PRIu32 "/0x%" PRIx32
        " uart_tx=%" PRIu32 "/%" PRIu32 "/%" PRIu32 "/0x%" PRIx32
        " uart_max_ms=%" PRIu32 "\r\n",
        state, player->sample_rate, player->input_channels,
        player->min_bitrate, player->max_bitrate, player->decoded_frames, player->played_frames,
        player->dma_sequence, player->underruns, player->storage_errors, player->decoder_errors,
        player->min_ring_bytes, (uint32_t)refill_us, (uint32_t)copy_us,
        core_clock_hz, player->max_refill_cycles, player->max_copy_cycles,
        first_error, first_source, player->first_error.detail,
        last_error, last_source, player->last_error.detail,
        player->sd.stage, player->sd.hal_error, player->sd.os_error, player->sd.abort_status,
        player->audio.error_flags, player->audio.hal_error,
        player->audio.i2c_status, player->audio.i2c_error,
        uart_fault, console->failures, console->hal_status, console->hal_error,
        console->requested_bytes, console->remaining_bytes, console->elapsed_ms,
        console->status_flags, console->max_write_ms);
}

int status_format_stacks(char *buffer, size_t capacity)
{
    static const char *const required_names[5] = {
        "audio", "reader", "status", "ui", "idle"
    };
    OsStackUsage stacks[5];
    bool found[5] = {false, false, false, false, false};
    uint32_t found_count = 0U;
    uint32_t msp_used = 0U;
    uint32_t msp_total = 0U;
    uint32_t count;
    uint32_t index;

    if (buffer == NULL || capacity == 0U) {
        return -1;
    }
    count = os_stack_count();
    if (count < 5U) {
        return -1;
    }
    for (index = 0U; index < count; ++index) {
        OsStackUsage usage;
        size_t slot;
        if (!os_stack_usage(index, &usage)) {
            return -1;
        }
        if (usage.name == NULL) {
            continue;
        }
        for (slot = 0U; slot < 5U; ++slot) {
            if (!found[slot] && strcmp(usage.name, required_names[slot]) == 0) {
                if (usage.stack_bytes == 0U || usage.used_bytes > usage.stack_bytes ||
                    usage.free_bytes != usage.stack_bytes - usage.used_bytes) {
                    return -1;
                }
                stacks[slot] = usage;
                found[slot] = true;
                found_count++;
                break;
            }
        }
    }
    if (found_count != 5U) {
        return -1;
    }
    if (!board_msp_stack_usage(&msp_used, &msp_total) ||
        msp_total == 0U || msp_used > msp_total) {
        return -1;
    }
    return snprintf(buffer, capacity,
        "[stack] audio=%" PRIu32 "/%" PRIu32
        " reader=%" PRIu32 "/%" PRIu32
        " status=%" PRIu32 "/%" PRIu32
        " ui=%" PRIu32 "/%" PRIu32
        " idle=%" PRIu32 "/%" PRIu32
        " msp=%" PRIu32 "/%" PRIu32 "\r\n",
        stacks[0].used_bytes, stacks[0].stack_bytes,
        stacks[1].used_bytes, stacks[1].stack_bytes,
        stacks[2].used_bytes, stacks[2].stack_bytes,
        stacks[3].used_bytes, stacks[3].stack_bytes,
        stacks[4].used_bytes, stacks[4].stack_bytes,
        msp_used, msp_total);
}

#define STATUS_FAST_POLL_CHUNK_BYTES 96U
#define STATUS_FAST_POLL_WAIT_MS     5U

static void emit_or_fallback(char *buffer, size_t capacity, int length, const char *label)
{
    size_t total;
    if (length < 0 || (size_t)length >= capacity) {
        report_failures++;
        length = snprintf(buffer, capacity,
                          "[console] %s format failed count=%" PRIu32 "\r\n",
                          label, report_failures);
    }
    if (length <= 0 || (size_t)length >= capacity) {
        report_failures++;
        return;
    }
    total = (size_t)length;
    if (net_service_active_fast_poll() && total > STATUS_FAST_POLL_CHUNK_BYTES) {
        size_t offset = 0U;
        while (offset < total) {
            size_t chunk = total - offset;
            if (chunk > STATUS_FAST_POLL_CHUNK_BYTES) {
                chunk = STATUS_FAST_POLL_CHUNK_BYTES;
            }
            if (!console_write((const unsigned char *)buffer + offset, chunk)) {
                report_failures++;
                return;
            }
            offset += chunk;
            if (offset < total) {
                net_service_poll(os_time_ms());
            }
        }
        return;
    }
    if (!console_write((const unsigned char *)buffer, total)) {
        report_failures++;
    }
}

void status_report_task(void *argument)
{
    static char buffer[768];
    PlayerDiagnostics player;
    ConsoleDiagnostics console;
    PlayerUiDiagnostics ui;
    PlayerLibrary library;
    DisplayDiagnostics display;
    ControlBusDiagnostics bus;
    (void)argument;
    uart_cmd_reset();
    for (;;) {
        int length;
        uint32_t period_start;
        player_get_diagnostics(&player);
        console_get_diagnostics(&console);
        length = status_format(buffer, sizeof buffer, &player, &console, SystemCoreClock);
        emit_or_fallback(buffer, sizeof buffer, length, "status");

        player_ui_get_diagnostics(&ui);
        player_get_library(&library);
        display_get_diagnostics(&display);
        control_bus_get_diagnostics(&bus);
        length = snprintf(buffer, sizeof buffer,
            "[ui] gen=%" PRIu32 " pending=%u completed=%u frames=%" PRIu32 " fault=%" PRIu32
            " font=%" PRIu32 " image=%" PRIu32 " assert=%s:%" PRIu32
            " fatal_uart_err=%" PRIu32 " lib_status=%u lib_tracks=%" PRIu32 " lib_err=%" PRIu32
            " display=%" PRIu32 "/%" PRIu32 " touch_err=%" PRIu32 " touch_id=0x%02" PRIx32 " qspi=%" PRIu32
            " bus=%u/%" PRIu32 "/%" PRIu32 "/0x%" PRIx32 "/%" PRIu32
            " bus_isr=0x%" PRIx32 " bus_abort=%" PRIu32 " bus_reset=%" PRIu32 "/%" PRIu32
            " frame_ms=%" PRIu32 "/%" PRIu32 " dma2d=%" PRIu32 " vsync=%" PRIu32 "\r\n",
            player.generation, player.command_pending ? 1U : 0U, player.completed ? 1U : 0U,
            ui.frames, ui.fault,
            ui.font_result, ui.image_error, ui.assert_file != NULL ? ui.assert_file : "-", ui.assert_line,
            ui.fatal_uart_errors, (unsigned int)library.status, library.count, library.error,
            display.stage, display.hal_status, display.touch_errors, display.touch_identity,
            display.qspi_error,
            (unsigned int)bus.fault, bus.failures, bus.hal_status, bus.hal_error, bus.os_error,
            bus.status_flags, bus.abort_status, bus.recoveries, bus.recovery_status,
            ui.avg_frame_ms, ui.max_frame_ms, ui.dma2d_ops, ui.vsync_waits);
        emit_or_fallback(buffer, sizeof buffer, length, "ui");

        length = status_format_stacks(buffer, sizeof buffer);
        emit_or_fallback(buffer, sizeof buffer, length, "stack");

        length = net_service_format_status(buffer, sizeof buffer);
        emit_or_fallback(buffer, sizeof buffer, length, "net");

        period_start = os_time_ms();
        for (;;) {
            uint32_t elapsed;
            uint32_t remaining;
            uint32_t wait_ms;
            uint32_t wait_start;
            net_service_poll(os_time_ms());
            (void)uart_cmd_poll();
            elapsed = os_time_ms() - period_start;
            if (elapsed >= 1000U) {
                break;
            }
            remaining = 1000U - elapsed;
            wait_ms = (net_service_active_fast_poll() && remaining > STATUS_FAST_POLL_WAIT_MS)
                          ? STATUS_FAST_POLL_WAIT_MS
                          : remaining;
            wait_start = os_time_ms();
            if (!console_wait_rx(wait_ms)) {
                uint32_t now_after = os_time_ms();
                elapsed = now_after - period_start;
                if (elapsed >= 1000U) {
                    break;
                }
                if (!net_service_active_fast_poll()) {
                    os_delay_ms(1000U - elapsed);
                    break;
                }
                if (now_after == wait_start) {
                    os_delay_ms(wait_ms);
                }
            }
        }
    }
}
