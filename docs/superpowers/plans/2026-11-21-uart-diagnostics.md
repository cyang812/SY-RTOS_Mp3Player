# UART Diagnostics Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:executing-plans to implement this plan natively, task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking. Preserve the current model and existing feature branch; do not create a worktree or commit/publish without authorization.

**Goal:** Add observable, integer-only UART status and an IAR manual-download setup without printing on the audio deadline path.

**Architecture:** A checked UART1 console retargets IAR stdout. A priority-2 task formats existing diagnostic snapshots outside their mutex, prints once per second, and retains console failures. Audio and reader remain priorities 0/1.

**Tech Stack:** Existing IAR Arm 9.32.1, native SY-RTOS, pinned STM32CubeF7 UART HAL, ST-LINK/SWD/VCP, C11 host checks.

**Spec:** [Approved UART design](../specs/2026-11-21-uart-diagnostics-design.md).

**Status:** Complete and user-accepted as part of Phase 1 on 2026-11-21.
The user observed UART output and audible 44.1 kHz playback. The initial checkpoint is
`45f1d3fae218b24c20e694c9aceadc73528b5323`; this follow-up records the review fixes,
manual test handoff, and user acceptance. Broader physical validation and the retained UART timeout remain
follow-up work; milestone acceptance does not claim these checks passed.

## Global Constraints

- USART1, PA9/PB7 AF7, ST-LINK VCP, 115200 baud, 8-N-1, no flow control.
- No UART IRQ/DMA stream, semihosting, floating formatting, general heap, or kernel/dependency source edits.
- Polling UART calls run outside ISRs with PRIMASK, BASEPRI, and FAULTMASK clear; use a finite 100 ms write timeout.
- The single runtime stdout writer is the priority-2 reporter. One boot banner before `os_init` is permitted; never print after kernel initialization masks interrupts and before the scheduler starts.
- Keep existing audio/reader task bodies unchanged. Change task capacity consistently to 3; keep 2048 stack words, 32 KiB application-plus-idle stack allocation.
- Snapshot before formatting/printing; no output while the player mutex is held.
- UART initialization failure uses the startup fault path. Runtime UART failures are explicit and retained, but do not stop healthy audio.
- Do not flash, reset, attach a debugger, probe serial ports, commit, push, or publish.

## Review Focus

1. Stdio flush/null/unsupported handles must obey IAR's low-level contract, not report fake byte success. Pin in Task 1.
2. UART timeout, not-ready, masked-interrupt, and ISR writes must fail explicitly without an unbounded wait. Pin in Task 1.
3. Large counters/timing values, zero clocks, and truncated buffers must not overflow or print a successful-looking partial status. Pin in Task 2.
4. Playing/error/stopped snapshots and retained first/last faults must remain readable between periodic reports. Pin in Task 2.
5. Failed console output must remain separate from playback faults, and the reporter must keep yielding rather than busy-spinning or returning. Pin in Task 2.

---

## File Map

| Unit | Files |
| --- | --- |
| UART port/stdout hook | New `bsp\console.h`, `bsp\console.c` |
| Formatter/reporter | New `app\status_report.h`, `app\status_report.c` |
| Target integration | Modify `app\main.c`, `config\stm32f7xx_hal_conf.h`, `iar\SY-RTOS-MP3Player.ewp`, `iar\stack_usage.suc`; new `iar\SY-RTOS-MP3Player.ewd` |
| Focused checks | New `tests\console_test.c`, `tests\status_report_test.c`; modify existing host runner and minimal CPU/MMIO fakes |
| Handoff/evidence | Update `README.md`, existing playback task-budget/status notes, and this plan |

## Task 1: Checked UART Console and Manual Download Setup

**Interfaces produced in `bsp\console.h`:**

```c
typedef enum {
    CONSOLE_FAULT_NONE, CONSOLE_FAULT_INIT, CONSOLE_FAULT_NOT_READY,
    CONSOLE_FAULT_ARGUMENT, CONSOLE_FAULT_CONTEXT, CONSOLE_FAULT_TRANSMIT
} ConsoleFault;
typedef struct {
    bool ready;
    ConsoleFault fault;
    uint32_t failures, hal_status, hal_error;
} ConsoleDiagnostics;
bool console_init(void); /* startup-only */
bool console_write(const unsigned char *bytes, size_t count);
void console_get_diagnostics(ConsoleDiagnostics *snapshot);
```

IAR hook: `size_t __write(int handle, const unsigned char *bytes, size_t count)`.
Use the installed `LowLevelIOInterface.h` constants/prototype on target.
Completed stdout/stderr writes return `count`; flushes return 0; invalid
handles/failed writes return `_LLIO_ERROR`, with retained diagnostics.
Nonempty writes must fit `uint16_t`, have valid data, and occur in task/thread
context with interrupts enabled. UART failures capture both HAL status/error.

- [x] **Step 1: Write console tests with real pinned HAL types and external HAL/CPU fakes.**

  Cases: initialized transfer, stdout/stderr and flush routing, unsupported
  handle, null/oversized data, not-ready write, ISR/masked context rejection,
  timeout and HAL-error retention. The rejected/failing operations must not
  report a successful byte count. Add `Diagnostics` to the existing host runner.

- [x] **Step 2: Run the focused RED check.**

  `& .\tests\run-host.ps1 -Suite Diagnostics -Configuration Debug`
  Expected: missing console implementation/retarget behavior, not malformed tests.

- [x] **Step 3: Implement UART/stdout and target wiring.**

  Enable the UART HAL header/source; configure pins/clock and checked 115200
  TX polling. Retain the fault record; do not recursively print a write failure.
  Force `_PrintfSmall` using the IAR linker redirect, preserving FPU=None.
  Initialize after `board_init`, print one checked boot banner before `os_init`.
  Create the Debug ST-LINK/SWD `.ewd` with the existing upstream project's
  STM32F746 flash-loader settings, download verification enabled and mass erase
  disabled. Do not run a download command.

- [x] **Step 4: Verify console GREEN in both host configurations.**

  Run Diagnostics Debug and Release. Expected: all console cases pass under
  `/W4 /WX`, `/Od` and `/O2`.

- [x] **Step 5: Build and inspect the target checkpoint.**

  Run the existing IAR Debug build. Expected: zero errors/warnings, real stdout
  hook/small formatter linked, no heap/FP helpers/instructions. Update only
  verified stack-analysis targets, never suppress its diagnostics. Resolve the
  `.ewd` device/flash-loader files read-only; hardware setup is still untested.

## Task 2: Low-Priority Status Reporter and Test Handoff

**Consumes:** Task 1 console interfaces and existing
`void player_get_diagnostics(PlayerDiagnostics *snapshot)`.

**Produces in `app\status_report.h`:**

```c
int status_format(char *buffer, size_t capacity,
                  const PlayerDiagnostics *player,
                  const ConsoleDiagnostics *console, uint32_t core_clock_hz);
void status_report_task(void *argument);
```

The formatter follows bounded `snprintf` semantics: nonnegative required
length, negative invalid input/conversion failure. The task uses a fixed
512-byte buffer and prints only a complete result. Include human-readable
state, rate/progress/errors/ring minimum, integer refill/copy microseconds,
console failure count, and retained first/last and SD/audio raw faults.

- [x] **Step 1: Write formatter/task regressions before implementation.**

  Cases: playing, error and stopped snapshots; distinct first/last raw faults;
  3,888,000 cycles at 216 MHz formats as 18,000 us; UINT32_MAX counters and
  timing do not overflow; zero clock/invalid input returns an explicit error;
  a small buffer reports truncation rather than valid status.
  Execute the real reporter with controlled snapshots and captured stdout.
  Verify repeated 1000 ms waits, subsequent reports after a write failure,
  and no mutation/stopping of the player.

- [x] **Step 2: Run Diagnostics Debug and observe the reporter RED check.**

  Expected: missing formatter/task behavior while Task 1 console cases stay GREEN.

- [x] **Step 3: Implement reporter and three-task integration.**

  Snapshot, format, then `printf` from priority 2; retain formatting/printing
  failures without recursive error logging. Yield with `os_delay_ms(1000U)`.
  Register it after the audio/reader tasks; set every task-capacity override
  to `3U`. Keep idle/kernel behavior, stream ownership, FPU and DMA layout.
  Add the reporter's stack-analysis root and measured compiler callees.

- [x] **Step 4: Run complete host suites and the real IAR target.**

  `& .\tests\run-host.ps1 -Suite All -Configuration Debug`
  and Release; run the existing IAR Debug build.
  Expected: all assertions pass; zero target errors/warnings; small formatter,
  no heap or FP use, correct task/MSP allocation and unchanged aligned DMA
  regions/vector ownership. Inspect actual generated code/map, not settings alone.

- [x] **Step 5: Update the manual test instructions and evidence.**

  Document ST-LINK USB CN14, VCP 115200 8-N-1, IAR Download and Debug / Go,
  prepared FAT32 `demo.mp3`, green CN10 output, normal progress/zero errors,
  clean EOF/error states, and no halt/step during DMA.
  Keep ten-minute/timing/runtime-stack acceptance explicitly pending.
  Record tests/build/image evidence and intentional third-task budget changes.
  Retain the uncommitted ledger; no automatic commit or publish.

## Plan Self-Review

The two tasks cover UART/stdio, safe reporting, task capacity, download setup,
and the manual test handoff. Interfaces and ownership are consistent; all five
review classes have focused cases above. No dependency version change,
unrelated driver change, or physical action is required.

## Final Verification and Handoff

- The original console/formatter/task checks were observed RED before their
  implementations, then GREEN. One inherited-model read-only review found one
  Important issue and no Critical/Minor findings.
- **Masked context:** added BASEPRI/FAULTMASK initialization and write cases;
  they failed against the old guards, then passed after a shared guard rejects
  all interrupt masks. No rejected call reaches HAL or changes caller masks.
- **Standalone termination:** a stricter native instruction scan found DLib's
  `BKPT #0xab` termination trap. A focused missing-hook RED check and GREEN
  library-exit case pin board fault-stop code 7. The final image contains no
  such trap; both `__write` and `__exit` come from the project console.
- Final commands: `run-host.ps1 -Suite All -Configuration Debug` and Release,
  then the existing IAR Debug build. All 13 host executables pass each
  configuration, including nine console scenarios and the real reporter loop.
  IAR and strict stack analysis report zero errors/warnings and no LOAD fallback.
- Final image: 62,626 code bytes, 15,006 RO-data bytes, 130,587 RW-data bytes;
  `_PrintfSmall`, no FP instructions/software-FP/general heap helpers or
  semihost trap, unique original vector owners, 13,312 aligned DMA bytes wholly
  in SRAM2. Task/idle stacks total 32 KiB; MSP remains 4 KiB.
  Static C chains are 880 bytes audio, 648 bytes reader, and 736 bytes reporter;
  they are not measured runtime headroom or an exception-nesting proof.
- SHA256:
  `F263AC7BBA0DADBA3AE875267680FBAF2011840AEEC5F2AFAF946D7A2EF09D8D`.
- [README](../../../README.md#download-and-first-board-test) covers CN14/VCP,
  terminal settings, IAR download/Go, normal counters, errors/EOF, and timing.
  The software verification did not access hardware, serial ports, or a debugger,
  flash/reset the board, or publish changes. The coordinator created the initial
  checkpoint and moved UI work to a separate worktree. Subsequent user-owned
  board evidence is recorded below; commit preparation was later authorized.

### Rulings and Review Disposition

- Preserve the existing feature checkout and uncommitted evidence during the
  initial unborn-HEAD work. Cost: no commit-range record during that work;
  the later user-authorized checkpoint and this follow-up restore provenance.
- Use one runtime stdout writer and Normal DLib's direct-write path. Cost:
  additional writers need serialization; no full FILE-stream API is offered.
- Honor null-buffer IAR flushes, including handle -1, with zero output bytes.
- Print the checked boot banner before `os_init`, never during its masked
  startup interval. Cost: early clock/UART failures can precede console output.
- Reject IAR LOAD/option fallbacks despite exit zero; actual native options and
  map are the evidence. Cost if missed: an unsafe default-layout image.
- Reject any BASEPRI/FAULTMASK value, not just masks blocking TIM6. Cost:
  callers must leave all interrupt masks clear even when a weaker mask could
  permit the tick.
- Retain periodic snapshots rather than tracing every transition. Cost: brief
  states may be missed, but first/last faults and counters stay inspectable.
- Route unexpected DLib termination to fault-stop code 7. Cost: termination
  is fatal even with exit status zero; no debugger-dependent trap is executed.
- Keep physical VCP/download/playback/timing/stack acceptance open. Cost:
  target-only behavior still needs user-owned testing.
- Deferred Minor findings: none. No second reviewer was dispatched.

## User-Reported Board Check - 2026-11-21

- The user confirmed the COM port works and supplied repeated, readable status
  snapshots. UART output and periodic reporting are now physically observed by
  the user, not merely inferred from host tests.
- Reported state: `ERROR`, `fs=0`, no decoded/played frames or DMA progress,
  and `first=STORAGE/OPEN:4`, with no UART or peripheral error flags.
- FatFs result 4 is `FR_NO_FILE`. The reader mounts first, then opens the
  configured root `demo.mp3`; the user's media was under `mp3\xxx.mp3`.
  This is a filename/location mismatch, not a UART or decoder failure.
- Next check: copy a supported track to the card root as `demo.mp3`, reinsert
  the prepared card, and restart the board. No firmware rebuild is needed.
  The current firmware does not enumerate folders or retry a stopped track.
- Physical playback, long-run timing, and runtime-stack acceptance remain
  unperformed/unconfirmed. No assistant hardware action occurred.

### Follow-Up: Streaming Progress

- The user subsequently reported `PLAYING`, `fs=44100`, advancing decoder/DMA/
  played counters, and zero underrun, SD, decoder, first/last playback, and
  peripheral faults. The final supplied played count is 683,136 sample frames,
  approximately 15.49 seconds at 44.1 kHz.
- Maximum reported release-to-ready latency is 10,006 us, below the 19,591.84 us
  75-percent budget for a 1,152-frame half at 44.1 kHz. Maximum copy time is
  19 us; ring low-water mark is 31,723 bytes. These are observations from this
  short run, not ten-minute or worst-case acceptance.
- `uart=TRANSMIT/1/3/0x0` records one transmit failure with HAL status 3
  (`HAL_TIMEOUT`) and no UART error bits. The count stays at 1 across the
  supplied snapshots; successful writes do not clear the retained last fault.
  UART polling uses a 100 ms elapsed-time timeout, including preemption, but
  these snapshots alone do not establish why this particular timeout occurred.
- The user then explicitly confirmed audible playback. Pitch/channel checks,
  longer profile coverage, clean EOF, runtime stack margins, and the console
  timeout's cause remain unconfirmed. No assistant hardware action or firmware
  change was made in response to these logs.
- The `[fault]` label is an unconditional diagnostic line, not an alarm in
  itself. `first=NONE/NONE:0` and `last=NONE/NONE:0` confirm no retained playback
  fault; the UART timeout is separate console history.
- The user subsequently accepted Phase 1 as complete. This closes the playback
  and UART milestone without clearing the one console timeout or claiming
  unrun duration/profile/EOF/runtime-stack checks passed.
