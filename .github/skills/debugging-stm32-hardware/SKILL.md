---
name: debugging-stm32-hardware
description: Use when flashing, debugging, inspecting live RAM or faults, monitoring UART telemetry, or running unattended hardware verification and reboot-persistence tests on the STM32F746G-Discovery board.
---

# Debugging & Verifying on STM32F746G-Discovery

## Overview

Combine **`serialbot` MCP** (live UART commands, telemetry, fault audits) with **`mcu-debug-mcp`** (ELF-verified flash readback, symbolic C variable reads, fault capture) in short, isolated SWD sessions so real-time audio and unattended runs stay reliable.

**Target profile:** `profile_id = "stm32f746ng-disco"` | **ELF:** `D:\repos\SY-RTOS_Mp3Player\iar\Debug\Exe\SY-RTOS-MP3Player.out` | **UART:** `COM5` (`115200 8N1`, reuse existing open SerialBot session e.g. `s1`).

## Standard On-Board Verification Loop

Execute these phases in order; confirm each completion criterion before moving on.

1. **Discover & baseline (read-only)**
   - Run `serialbot-session-list` and `mcu-debug-list_probes` to obtain `<uart_sid>` and `<probe_id>`.
   - Send `status` (`73 74 61 74 75 73 0D 0A`) via `serialbot-io-send_and_expect` (`pattern: "\\[cmd\\] ok status[^\\r\\n]*\\r\\n"`).
   - **Done when:** Open UART session and probe ID are known and no stale probe lease is active.

2. **Flash & wait for boot scan**
   - Release any `mcu-debug` lease before flashing (`detach`).
   - **Interactive:** `mcu-debug-plan_flash` → operator CLI approval → `mcu-debug-flash`.
   - **Unattended (user stepped away):** run `.vscode\flash.ps1` (builds, flashes, verifies, resets via `STM32_Programmer_CLI.exe`).
   - Wait until SD scanning finishes and the 1,200 ms boot splash clears: poll `status` until `lib=2/` (or `lib=3/`/`lib=4/`) and `ui status` shows `screen!=boot`.
   - **Done when:** Firmware is running and `lib_status` is no longer `0` (idle) or `1` (scanning).

3. **Verify ELF & inspect symbols (`mcu-debug-mcp` short session)**
   - If audio is playing and a clean soak follows, `stop` playback over UART first; halting the core during active SAI DMA causes an expected `underrun=1`.
   - Run sequentially:
     1. `mcu-debug-attach` (`attach_mode: "attach_and_halt"`, `exit_policy: "resume"` — `preserve_execution` is unsupported on this adapter).
     2. `mcu-debug-load_symbols` (`SY-RTOS-MP3Player.out`).
     3. `mcu-debug-verify_flash` — confirm `matched=True`.
     4. Inspect **narrow subfields** with `mcu-debug-read_variable` (e.g., `library_index.count`, `library_index.pool_used`, `persist_state.queue_kind`, `active_tab`, `opened_format`, `list_win`) or `mcu-debug-capture_fault` if diagnosing a crash.
     5. Always `mcu-debug-detach` (`exit_policy: "resume"`) immediately after inspection; do not leave the probe attached across long UART runs.
   - **Done when:** `verify_flash` reports `matched=True`, target variables are recorded, and `list_probes` shows `busy: false`.

4. **Drive UART tests & reboot-persistence check**
   - Send every `serialbot-io-send_and_expect` **strictly sequentially** (parallel calls with matching regexes collide on the same `seq`). Use hex ending in `0D 0A` and anchor patterns on the reply line (`\[cmd\] ok <verb>[^\r\n]*\r\n`).
   - Available test verbs: `status`, `formats`, `tracks [fmt] [off] [lim]`, `ui status|tab|format|filter|play`, `play`, `pause`, `resume`, `stop`, `seek`, `vol`, `screen on|off`.
   - **Hardware reset:** ensure `mcu-debug` is detached, then run:
     ```powershell
     & "C:\Program Files\STMicroelectronics\STM32Cube\STM32CubeProgrammer\bin\STM32_Programmer_CLI.exe" -c port=SWD -rst
     ```
     Wait ~5 s (until `lib=2/` or `4/` and `screen!=boot`), then verify restored `status` and `ui status`.
   - **Done when:** Every exercised command returns expected `[cmd] ok ...` and post-reset state matches persisted settings.

5. **Zero-fault UART audit (after final reset & detach)**
   - Place `serialbot-log-mark` (`label: "audit-start"`) **after** the final SWD detach/reset so halt-induced underruns are excluded.
   - Run the target workload, then audit with `serialbot-log-query` (`after_marker: "audit-start"`, `max_bytes: 4096`):
     ```text
     state=ERROR|dec_err=[1-9]|sd_err=[1-9]|underrun=[1-9]|first=[^N]|first=N[^O]|frames=[0-9]+ fault=[1-9]|assert=[^-]|fatal_uart_err=[1-9]
     ```
   - Confirm liveness (`[mp3]`/`[ui]`/`[stack]` present, `ui` stack `>= 25%` free, `dma2d` advancing).
   - **Done when:** Fault query returns `matches: 0` with live telemetry confirmed.

## Hardware & MCP Pitfalls (Verified Workarounds)

| Symptom / Trap | Cause | Workaround |
| --- | --- | --- |
| `mcu-debug-reset` fails with `Rcmd: 05` or 10 s timeout; running `halt` times out | `ST-LINK_gdbserver` rejects `monitor reset halt` and stalls `-exec-interrupt` during SY-RTOS `__WFI()` | Always attach with `attach_and_halt`, detach immediately after reading, and reset via `STM32_Programmer_CLI.exe -c port=SWD -rst` |
| `ST-LINK_gdbserver` reads garbage Device ID (code 18) while idle | SY-RTOS `idle_entry` runs `__WFI()` with `DBGMCU_CR.DBG_SLEEP=0` | Wake screen (`screen on`) or write `0xE0042004=1` before attaching |
| `mcu-debug-read_memory(0x40024000)` returns `side_effect_blocked` | BKPSRAM falls inside unannotated MMIO address range | Read SRAM1 `persist_state` / `scratch` via `read_variable` or `read_memory`; if raw BKPSRAM is required, detach and use `STM32_Programmer_CLI -c port=SWD mode=HotPlug -r32 0x40024000 <bytes>` |
| `read_variable` truncates large structs (`library_index`, `persist_state`) | Server caps expansion at `max_variable_children = 64` | Query specific subfields (`library_index.count`, `persist_state.sequence`) instead of the whole struct |
| `serialbot-io-read` overflows tool output (~60 KiB JSON for 4 KiB text) | USB CDC delivers 1–8 byte chunks per JSON entry | Prefer `send_and_expect` and `log-query` with `pattern` and `max_bytes <= 2048..4096`; if offloaded, join `entries[].data` where `kind == "rx"` with Python |
| Parallel `send_and_expect` calls return duplicate responses | Concurrent waiters match the first reply matching the regex | Serialize UART commands one at a time or pass the previous call's returned `cursor` |
| `underrun=1` appears in session audit | Halting CPU via SWD during audio playback starves SAI DMA | Stop playback before `attach_and_halt`, and start the zero-fault `log-mark` window after `detach(resume)` + reset |
