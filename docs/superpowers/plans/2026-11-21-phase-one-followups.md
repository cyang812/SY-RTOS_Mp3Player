# Phase 1 Follow-Up Verification Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:executing-plans natively. Steps use checkbox (`- [ ]`) tracking. The user approved this design and proceeding after plan self-review, without another planning approval. Preserve the current model and feature checkout.

**Goal:** Supply and check the missing UART, profile/timing, physical failure/EOF, PCM, and runtime-stack evidence before the final follow-up commit.

**Architecture:** Extend existing diagnostics without changing playback ownership or the initial UART timeout. Local standard-library tools inspect media, UART logs and debugger dumps; the user alone operates the board. Correct the UART only after reproducing and diagnosing its failure.

**Tech Stack:** Existing C/IAR/SY-RTOS/CubeF7, MSVC host tests, Python standard library for local evidence checks, original MPEG fixtures.

**Spec:** [Approved follow-up design](../specs/2026-11-21-phase-one-followups-design.md).

**Status:** Diagnostic firmware and local verification pack are implemented.
Native and IAR software evidence is recorded below. The final review's
incomplete-UART-evidence defect is fixed RED/GREEN; fresh Evidence Debug/Release
runs pass the fixture executable and all eight Python tests. The user approved
the software-only checkpoint specified below. Task 3 still waits for
user-operated board acceptance. Phase 2/PR/push remain outside this session's
scope.

## Global Constraints

- Keep `feat/sd-mp3-playback`, starting at `1cd4bb1`; no kernel/submodule edits, model change, FPU, heap, semihosting, UART IRQ/DMA, or Phase 2 work.
- Preserve audio/reader/reporter priorities 0/1/2 and SRAM2 DMA placement.
- Initial diagnostic firmware keeps the 100 ms UART polling timeout. Retain failure history; no speculative timeout increase or fault clearing.
- Status remains integer-only in a fixed 768-byte buffer, with no UART work in audio/reader tasks or IRQs.
- Board/IAR/SD/COM actions are user-operated. No assistant flashing, reset, debugger connection, media manipulation, or serial-port access.
- Complete follow-ups only with supplied evidence, never from a prepared procedure or a host fake.
- The final acceptance-closing commit follows verified software and physical results. The user subsequently authorized a software-only checkpoint after fixing/retesting the review finding; that checkpoint does not close Task 3. No automatic push, PR/merge, or Phase 2.

## Review Focus

1. UART timeout context must survive later successful writes, including tick wrap and partial progress. Pin in Task 1.
2. Channel/bitrate evidence must come from decoded frames, not a guessed file profile or stale skipped-frame info. Pin in Task 1.
3. Maximal new status fields must fit 768 bytes; truncation and timing overflow must not resemble success. Pin in Task 1.
4. Evidence checkers must reject short/failed/reset runs, incorrect media profiles, truncated dumps, and timing one cycle over the limit. Pin in Task 2.
5. Stack painting must preserve initial/live frames; unchanged paint alone must not be called exhaustive runtime proof. Pin range validation in Task 2 and require user register/dump evidence in Task 3.

---

## File Map

| Work | Files |
| --- | --- |
| Runtime evidence | `bsp\console.c/h`, `middleware\mp3_stream.c/h`, `app\player.c/h`, `app\status_report.c` |
| Focused regressions | Existing `tests\console_test.c`, `tests\mp3_stream_test.c`, `tests\player_test.c`, `tests\status_report_test.c` |
| Verification pack | New `tools\phase1_check.py`, `tests\evidence_test.py`, `tests\acceptance_fixture.c`; existing `tests\run-host.ps1`, `tests\mp3_fixture.c/h` |
| User procedure/results | New `docs\phase-one-validation.md`; update README and this plan |

## Task 1: Diagnostic Firmware

**Interfaces:**

- Extend `ConsoleDiagnostics` with `uint32_t requested_bytes, remaining_bytes,
  elapsed_ms, status_flags, max_write_ms`. The first four describe the latest
  failed transmit; successes update only the maximum elapsed time. Preserve
  existing fault/status/error/count fields and guarded snapshots.
- Extend `Mp3PcmInfo` with `uint32_t bitrate` in bits/second. Set it from the
  actual Helix frame info only on `MP3_FRAME_READY`; other results stay zeroed.
- Extend `PlayerDiagnostics` with `uint32_t input_channels, min_bitrate,
  max_bitrate`. Publish actual frame observations under the existing mutex.
- Keep `status_format` signature. Add `ch`, `br=min/max`, `clk`, raw
  `refill_cycles`/`copy_cycles`, failed `uart_tx=requested/remaining/ms/flags`,
  and `uart_max_ms`. Retain original readable errors and microseconds.

- [x] Write focused tests first: timeout captures request/remaining/elapsed/ISR,
  subsequent success preserves the failure and updates max time, unsigned tick
  wrap is correct; real 128/160 kbps and mono/stereo frames publish observations;
  skipped frames do not masquerade as observed PCM; complete maximal status is
  under 768 bytes and includes exact raw cycle/clock fields.
- [x] Run Debug host runners covering Diagnostics/Decoder/Player.
  Expected RED: missing diagnostic fields/behavior, not broken existing tests.
- [x] Implement the new evidence only. Sample HAL tick before/after transmit,
  capture `TxXferCount` and `USART.ISR` on failure in one protected diagnostic
  update. No recursively printed errors or changed timeout. Keep incomplete
  frame handling, decoder DSP and driver ownership unchanged.
- [x] Run affected suites in Debug/Release and the actual IAR Debug build.
  Expected GREEN, zero target errors/warnings/LOAD fallback; verify small
  formatter, stack analysis, no FP/heap/semihosting, original vectors/DMA.
- [x] Record the diagnostic image SHA256 and give the user its new output
  shape. This is readiness for reproduction, not a fixed UART claim.

## Task 2: Local Verification Pack

**Interfaces produced in `tools\phase1_check.py`:**

```python
inspect_media(data: bytes) -> dict
check_run(text: str, rate: int, seconds: int) -> dict
stack_layout(map_text: str, msp: int) -> list[dict]
check_stack(data: bytes, allocation: int, preserved: int = 0) -> dict
compare_pcm(reference: bytes, actual: bytes) -> None
extract_memory(hex_text: str, start: int, size: int) -> bytes
```

Expected bad/missing evidence raises `ValueError` with a specific reason;
CLI prints the failure and exits nonzero. No silent defaults or hardware access.

- `media FILE`: inspect all MPEG-1 Layer III headers, supported rate/channels,
  complete frame lengths, leading ID3 bounds/trailing ID3v1, bitrate range and
  optional first-frame Xing/Info indication. Output SHA256/size/frame/duration
  identity. Identify observed bitrate variation; do not assume the first encoder
  metadata frame proves CBR/VBR. Reject unsupported/truncated/invalid streams.
- `run LOG --rate 44100|48000 --seconds 600`: require a complete boot-started
  capture, both status/fault lines per snapshot, monotonic progress, positive
  clock/profile values, zero normal-run errors including UART, sufficient
  sample/time progress and exact 75% raw-cycle bound. Do not invent listening
  or wall-time observations from the log.
- `stack-layout MAP --msp ADDRESS`: validate actual map allocations (three
  8 KiB tasks, 8 KiB idle, 4 KiB MSP). List unused paint intervals, excluding
  64-byte initial task contexts and all memory at/above actual boot MSP plus a
  64-byte safety gap below it. Fail if MSP is out of bounds.
- `stack DUMP --allocation BYTES --preserved BYTES`: require a full raw binary
  dump, 32-bit paint `0xA5A5A5A5`, intact bottom boundary and at least 25%
  untouched prefix. Report observed used/headroom; not an overflow/nesting proof.
- `pcm REFERENCE ACTUAL`: require two stereo halves (9,216 raw little-endian
  bytes), compare every byte, fail on differences or incorrect sizes.
- `extract HEX --base ADDRESS --size BYTES --output BIN`: IAR Memory Save
  produces Intel HEX rather than raw binary. Validate record checksums, address
  coverage, overlap and EOF before extracting exactly the requested interval.
  Missing or corrupt data must fail, not be padded as unused stack.

- [x] Write a few standard-library unittest cases for valid/rejected media,
  a literal exact-limit/one-cycle-over log, short/reset/UART-error logs, invalid
  map/MSP ranges, 25% stack boundary/truncated dumps and changed PCM bytes.
  Add `Evidence` to the existing runner/`All`, using local `python`.
- [x] Observe Evidence RED against missing checker behavior, then implement
  the focused functions/CLI; no new Python package or test framework.
- [x] Generate original short EOF, empty, bad-ID3, truncated, unsupported-rate,
  and rate-change files under ignored test build output. Verify the generated
  fixtures with real ID3/decoder code. Extend the existing x86 reference clip
  test to save only its first two expanded stereo halves as raw `.pcm` alongside
  the six-frame fixture; preserve all existing known-answer fingerprints.
- [x] Run Evidence and affected Decoder suites; verify Debug/Release outputs
  and expected nonzero checker exits. Run the full matrix after changes.
- [x] Write the concise user test table, safe paint/register/dump procedure and
  commands in `docs\phase-one-validation.md`; link from README. Use source/map
  names, never fixed stale addresses or debugger invocation from this assistant.

## Task 3: User Evidence, Root-Cause Fix and Final Commit

**Depends on:** Tasks 1 and 2. **Consumes:** user-supplied logs, lawful-media
identities, listening/duration observations, and separate debugger dumps.

- [ ] User runs a clean startup/playing/EOF capture with diagnostic firmware
  and sends the UART timeout context (or a complete failure-free reproduction).
  Compare request size/wire time, elapsed ticks, remaining data and flags before
  choosing a correction. State uncertainty if it does not reproduce.
- [ ] If a UART defect is identified, write its minimal failing regression,
  apply the root fix and rerun affected/full host and IAR/image checks. Changes
  requiring IRQ/DMA architecture or hardware actions need separate approval.
  User verifies no recurrence on the corrected long runs.
- [ ] User provides two ten-minute profiles, complementary channel/rate checks,
  media inspection output, full logs and normal-pitch/mono/stereo observations.
  Check raw timing against `refill_cycles * Fs * 4 <= clk * 1152 * 3`.
- [ ] User performs separately labeled negative/EOF/controlled I/O/DMA tests,
  known-answer pre-DMA PCM capture, and frame-preserving stack-paint/register/
  full-dump measurements. Validate returned artifacts and record exact limits.
  Never mix debugger-stopped tests into uninterrupted timing evidence.
- [x] One bounded final review of newly added code against this plan, preserving
  the current model. One Important finding: missing/malformed `uart_tx` and
  `uart_max_ms` could pass the complete-capture gate. No second reviewer.
- [ ] Record actual supplied evidence and status. Only then stage reviewed
  product/tests/docs, run fresh precommit checks and create the requested
  feature-branch commit with the Copilot trailer. No push/PR/Phase 2.

## Plan Self-Review

All four follow-ups have concrete evidence paths. Runtime fields/consumer types
are consistent; no kernel API, allocation or production fault-injection path is
introduced. Exact output/threshold/dump shapes are checked, not proxies.
Task 3 necessarily waits for user-owned board evidence; software readiness
does not close it. The user explicitly waived another plan-approval prompt.

## Review Fix and Software-Only Checkpoint

The user selected fixing/retesting the checker and committing the software
checkpoint now, without push or treating pending physical evidence as complete.
Reuse the existing zero-fault-field checks and uint32 parser rather than adding
a separate UART schema or changing firmware.

**Files:** `tools\phase1_check.py`, `tests\evidence_test.py`, this plan, the
approved spec, and `docs\phase-one-validation.md`. Record raw checks and the
approval in the ignored local ledger, not in committed evidence files.

**Interface:** `check_run(text: str, rate: int, seconds: int) -> dict` remains
unchanged. Every fault snapshot must include `uart_tx=0/0/0/0x0` for a normal
zero-fault run and `uart_max_ms` in `0..4294967295`; otherwise raise `ValueError`.
Elapsed maxima above 100 ms remain valid because they include preemption.

- [x] Add `test_run_requires_complete_uart_evidence` in `tests\evidence_test.py`.
  A literal valid 600-second capture must pass; missing/truncated/malformed
  UART fields, nonzero failure context, and negative/overflowed elapsed maxima
  must fail. Zero, 661, and 4294967295 elapsed maxima remain valid.
- [x] Run `python -B .\tests\evidence_test.py EvidenceTests.test_run_requires_complete_uart_evidence`.
  Observe RED from accepted invalid evidence, not setup/import errors.
- [x] Require the two UART fields in `check_run` before accepting a snapshot,
  using the existing zero-fault tuple and `_number`.
- [x] Run the complete Python evidence suite through
  `.\tests\run-host.ps1 -Suite Evidence -Configuration Debug` and `Release`.
  Require all evidence tests and the original fixture executable to pass;
  retain recorded native/IAR evidence for unchanged firmware.
- [x] Update the guide/status with the exact validation and pending board
  boundary, run `git diff --check`, stage only reviewed product/tests/docs,
  and commit a software checkpoint with the required co-author trailer.

Self-review: the amendment implements the existing complete-capture requirement
without changing public types, firmware, hardware ownership or acceptance
thresholds. The single regression pins the missing UART-tail validation.

Review fix evidence: all ten invalid UART-tail subcases failed before the fix
(`ValueError` not raised), then the complete eight-test Python suite and original
fixture executable passed through both Evidence runner configurations. The
supplied short capture still passes 25 seconds and rejects 600 seconds; its
661-ms successful UART maximum remains accepted. The unchanged firmware retains
its earlier 14-executable/IAR evidence; this fix did not rebuild or retest the
target. No second software review or hardware operation was performed.

## Software Checkpoint

- UART failure context, sticky history/tick wrap, real frame bitrate, player
  aggregation, and complete 768-byte raw/profile output were observed RED,
  then GREEN. The initial UART timeout remains 100 ms; it is not claimed fixed.
- Seven evidence tests cover complete media/profile parsing, exact-cycle run
  thresholds, reset/short/fault captures, map/live-frame ranges, full stack
  dumps/margins, PCM bytes, and checksummed/address-complete Intel HEX dumps.
  Invalid ID3 revision/address-overflow cases are rejected.
- The runner's initial wrongly nested Python block was caught by a real failing
  Python-process probe: RED falsely succeeded, GREEN propagates the failure.
  The final full matrix demonstrably runs all seven Python tests, not just C.
- All 14 native executables and seven Python tests pass both optimization
  configurations. The independent x86 PCM fingerprints are unchanged; raw
  first-two-half references are exactly 9,216 bytes. Original negative/EOF
  media are generated under ignored test build output.
- Actual IAR Debug/strict stack build: zero errors/warnings/LOAD fallbacks;
  62,830 code bytes, 15,098 RO-data bytes, 130,875 RW-data bytes.
  Integer-only/no-heap/no-semihost code, small formatter, original vector/
  low-level owners and 13,312 aligned SRAM2 DMA bytes are verified.
- Diagnostic image SHA256:
  `DA2B79805E5EE3EFE205B2411AFBA16F05EC804076EA0D28EDC4883A568D28FA`.
  Static C chains are 904 bytes audio, 648 bytes reader, 792 bytes reporter;
  these are not runtime margins.
- [Board procedure](../../phase-one-validation.md) and local CLI probes are
  ready. Any example MSP used by the host probe is explicitly not a measured
  board register. No board, COM/ST-LINK, flash/reset, kernel, or remote action
  was performed. This pre-review checkpoint remained uncommitted; the later
  user-authorized software-only checkpoint does not close Task 3 evidence.

## Board Reproduction and Startup Correction

- User capture: 26 complete snapshots, 26.096 seconds of 44.1 kHz stereo/
  observed 320 kbps progress, normal sound, no debugger interruption, zero
  playback/SD/decoder/underrun/UART faults. The local checker passes a 25-second
  threshold and rejects 600 seconds. It is not a long-run profile result.
- Exact maxima: refill 2,207,142 cycles (10,218.250 us), copy 4,309 cycles
  (19.949 us), ring minimum 31,723 bytes. UART's longest successful call elapsed
  661 ms including preemption; the old one-off timeout did not recur here.
- The priority-0 cold codec initialization used 50+300+15+257 ms of HAL busy
  waits. This is a concrete thread-starvation path exceeding UART's elapsed
  timeout, consistent with the measured long call. It does not prove the lost
  instruction interleaving of the historical timeout.
- Corrected the project-owned callback in `bsp\codec_delay.c` to sleep natively
  with one-tick minimum-duration rounding and explicit context/range faults.
  UART's timeout/architecture is unchanged; no error is suppressed.
- Added the directly coupled pre-DMA reader-error check: storage failures
  published while codec initialization yields must prevent DMA start.
  Both the callback and startup interleaving were observed RED, then GREEN.
- All 14 native executables plus seven Python tests pass both configurations,
  including 16 player scenarios. IAR/stack analysis remains zero errors/warnings.
  The new native-sleep image still requires the user-operated retest and the
  remaining profile/EOF/error/PCM/stack matrix before acceptance is closed.
- Native-sleep image SHA256:
  `C0DF266E672B13512157DDF28747BE2E35D84661D8BC47708774524788369E89`.
  IAR code/RO/RW sizes are 62,898 / 15,098 / 130,875 bytes. The final image
  inspection verifies `AUDIO_IO_Delay` from the cooperative callback module,
  no FP/heap/semihosting, fixed vector/low-level owners and unchanged SRAM2 DMA.
  The one inherited-model read-only review is complete; no re-review was launched.
