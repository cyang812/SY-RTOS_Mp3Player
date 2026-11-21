# UART Status and Manual Download Design

Date: 2026-11-21
Status: Approved, implemented, and user-accepted with Phase 1 on 2026-11-21; broader physical validation remains follow-up

## Intent

Make first-board testing observable through UART without putting console work
on the audio deadline path. Provide a ready IAR manual-download configuration
and clear listening/status checks. This extends the existing
[playback design](2026-11-20-sy-rtos-mp3-player-design.md); it does not constitute
physical playback acceptance.

## Approaches

- **Dedicated low-priority reporter - selected by the user:** separate snapshot
  and printing ownership; the reader and audio task do not print. Costs a third
  application task and an additional 8 KiB stack under the uniform kernel
  stack configuration.
- **Print from the reader - not selected:** retains two tasks, but couples
  console latency and lifecycle to storage work.
- **Debugger/LED only - not selected:** no new code, but no UART visibility and
  stopped-debugger inspection cannot measure uninterrupted playback.

## UART and Reporting

- Use the board's USART1 ST-LINK virtual COM connection, TX PA9 / RX PB7,
  AF7, 115200 baud, 8 data bits, no parity, one stop bit, no flow control.
  This is the proposed default for the board's standard VCP routing.
- Provide IAR `printf` retargeting to the UART, using an integer-only formatter.
  The single runtime stdout writer is the reporter. No semihosting, floating
  formatting, general heap allocation, or new OS adapter.
- The reporter runs at priority 2, below audio 0 and reader 1, and prints an
  immediate first snapshot followed by approximately one snapshot per second.
  Use the existing task-only diagnostics API; release its mutex before printing.
- Report state, sample rate, decoded/played progress, DMA sequence, underruns,
  storage/decoder errors, ring low-water mark, and maximum refill/copy timing.
  Include retained first/last faults and underlying SD/audio errors when present.
  Timing conversion uses integer arithmetic and the actual core clock.
- Periodic snapshots are not a trace of every short state transition. Retained
  errors survive between snapshots; silence at EOF is not an error.
- Use bounded polling transmission from this lowest-priority task. UART work
  remains preemptible; no UART ISR or DMA stream is needed. Reject ISR context
  and nonzero PRIMASK, BASEPRI, or FAULTMASK so TIM6 can advance HAL timeouts.
- Initialize UART after board clocks but before kernel initialization. A failed
  UART initialization uses the existing explicit startup-fault/LED path.
  Runtime transmission failures return an error through the stdio hook and
  retain separate console diagnostics; they do not stop healthy audio. Retry
  only on the next bounded reporting period, never spin indefinitely.
- Override DLib termination to use the existing board fault-stop path, code 7,
  rather than a semihost trap. Terminating firmware is an unexpected fault even
  when the library exit status is zero.

Illustrative output shape, not measured values:

```text
[mp3] state=PLAYING fs=44100 decoded=... played=... dma=...
      underrun=0 sd_err=0 dec_err=0 ring_min=...
      refill_us=... copy_us=...
[fault] first=ERROR/SOURCE:DETAIL last=ERROR/SOURCE:DETAIL sd=... audio=... i2c=... uart=...
```

## Integration and Download

- Change the application task-capacity override from 2 to 3 consistently.
  Keep 2048 words per task; application plus idle stacks total 32 KiB.
  Upstream kernel sources and all dependency pins remain unchanged.
- Enable the UART HAL module/source and update the IAR stack-analysis roots
  and any verified indirect stdio callees. Do not suppress analysis warnings.
- Add a project-owned IAR ST-LINK/SWD debugger configuration using the existing
  upstream project's STM32F746 flash-loader settings as prior art. Verify
  downloaded contents, do not enable a whole-device mass-erase default.
- The current `.out` is an ELF firmware image used directly by IAR, not a file
  to drag onto the ST-LINK USB disk. No BIN export is needed for this workflow.
- Update the README with the ST-LINK USB connection, terminal setup, IAR
  Download and Debug / Go workflow, and supported SD-card media.

## Verification and Boundaries

- Test reporting from controlled diagnostic snapshots, including typed errors
  and integer timing boundaries, and UART write/error behavior.
- Preserve and rerun existing host suites; build the real IAR target with zero
  warnings/errors. Inspect formatter/library selection, absence of FP/software
  FP and heap symbols, stack analysis, vector ownership, and DMA placement.
- Physical acceptance remains user-owned: listen using lawful media, run each
  long-run profile for ten minutes, require zero unexpected faults/underruns
  and full release-to-ready latency within the existing 75% target.
  Halting/stepping while DMA runs is not a normal-playback test.
- No flashing, reset, debugger connection, serial-port probing, application
  commit, push, or publication is authorized by this software change.
- No UART commands, playback controls, UI, artwork/LRC, decoder changes, or
  unrelated cleanup are part of this work.

## Implementation Evidence

- Nine console cases and the bounded formatter/reporter checks pass in Debug
  and Release; all 13 host executables pass both configurations.
- The final review's interrupt-mask gap is fixed with observed RED/GREEN
  initialization/write regressions. The native machine-code check also exposed
  and eliminated DLib's default termination semihost trap.
- Actual IAR build and strict stack analysis: zero errors and warnings.
  Final code is integer-only, uses `_PrintfSmall` and project-owned low-level
  hooks, has no general heap/semihost helpers or trap, and retains the aligned
  13,312-byte SRAM2 DMA layout and original vector owners.
- [Manual download/test instructions](../../../README.md#download-and-first-board-test)
  are provided. The user confirmed on-board UART output and audible 44.1 kHz
  playback. No assistant hardware action occurred; extended profile/duration,
  EOF/error coverage, and runtime-stack measurements remain follow-up.
