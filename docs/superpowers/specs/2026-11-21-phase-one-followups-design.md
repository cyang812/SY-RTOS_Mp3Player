# Phase 1 Follow-Up Verification Design

Date: 2026-11-21
Status: Approved; diagnostic firmware/local tools software-verified, user-operated board evidence pending

## Intent

Close the four explicitly deferred items before the later PR to main:
UART timeout diagnosis, long-run/profile validation, physical EOF/error
validation, and runtime stack margins. The accepted playback milestone stays
accepted; this work supplies the missing reliability evidence.
Do not start Phase 2 in this session.

## Approaches

- **User-operated board - selected:** the assistant prepares software, fixtures,
  analysis and instructions; the user operates IAR, flash/reset, the SD card,
  debugger and listening tests, then supplies logs/measurements.
- **Assistant-operated board - not selected:** would need separate device-bound
  permission and coordination over COM/ST-LINK ownership. It still could not
  replace the user's listening confirmation.

Keep native execution and the current model. Work on the existing
`feat/sd-mp3-playback` branch from published checkpoint `1cd4bb1`.

## Diagnostic Changes

- Preserve native SY-RTOS, fixed-point decoding, FPU=None, no heap, the existing
  task priorities, and the aligned DMA layout. Do not patch dependency checkouts.
- Capture UART failure context before it is lost: requested/remaining bytes,
  elapsed HAL ticks, and UART status flags, alongside retained status/error and
  failure counts. Capture bounded timing summaries without recursive logging.
- Retain the existing 100 ms polling behavior for the initial diagnostic run.
  Diagnose from actual evidence before choosing a correction; do not hide the
  fault by clearing history or blindly increasing the timeout. If evidence
  requires a different UART IRQ/DMA architecture, approve that change separately.
- Expose decoder-observed input channels/bitrate and raw maximum refill/copy
  cycles plus core clock, so file profiles and timing are not inferred solely
  from audible output or rounded microseconds. Bitrate ranges are observations,
  not a complete CBR/VBR declaration for files with encoder metadata frames.
- Use bounded integer-only reporting. A fixed 768-byte status buffer is the
  proposed budget for added evidence; maximum-value and truncation tests must
  prove the full output fits. No dynamic strings or allocation.
- Provide host-side evidence checks and original negative-test fixtures using
  existing MPEG fixture code. No new encoder/test-framework package.

## Board Verification

Use prepared read-only FAT32 media with root `demo.mp3`. Identify each source
file/profile and firmware image; never commit the user's music.

### Normal profiles and target PCM

- At least ten continuous minutes of 48 kHz stereo CBR and 44.1 kHz mono VBR,
  plus short complementary rate/channel cases. Verify the source profile using
  source-file metadata/header inspection, not only an average bitrate.
- Require correct pitch/tempo, mono on both outputs, and zero unexpected
  playback, SD, decoder, underrun and console errors after the UART correction.
- Check full release-to-ready against 75% of the 1,152-frame half window:
  18 ms at 48 kHz; approximately 19.59184 ms at 44.1 kHz. At 216 MHz, compare
  raw cycles to 3,888,000 and 4,231,836 respectively, avoiding rounded output.
- Record duration, sample/rate/channel/profile, progress, low-water marks and
  timing maxima. Ten-minute sample counts are at least 28,800,000 at 48 kHz
  and 26,460,000 at 44.1 kHz; also record uninterrupted wall-time observation.
- Close the earlier target-PCM comparison using an original known-answer
  fixture: halt before DMA starts, save the two primed PCM halves, and compare
  with the existing independent x86 reference. Never halt a normal long run.

### Physical errors and EOF

- Separately exercise missing card/file, empty media, malformed ID3, truncated
  MP3, unsupported profile, normal EOF, and controlled storage/DMA failure.
- Original generated fixtures cover malformed/truncated/unsupported cases.
  Use a short valid file for EOF, confirming stopped state and no tail replay.
- The user controls physical card removal and any debugger-based DMA disruption
  only in separately labeled failure tests. No production fault-injection
  switch or automatic hardware manipulation is added by default.
- Record the expected typed fault, progress/start behavior, safe silence/stop,
  and absence of stale playback. Expected-error runs are not normal zero-error
  timing evidence.

### Runtime stacks

- The kernel has private static stacks and no watermark API. Use debugger-
  assisted painting/inspection rather than silently changing the pinned kernel.
- Generate/verify ranges from the current linker map. Preserve the 64-byte
  initial task/idle context; paint only unused stack storage before `os_start`.
  For MSP, use its actual stopped register value and never overwrite live frames.
- Record untouched low-address paint prefixes, actual PSP/MSP observations,
  allocations, and IAR static call chains/assembly frame accounting together.
  Paint evidence alone is not an exhaustive stack-pointer/nesting proof.
- Proposed minimum remaining margin: 25% of each allocation, or 2 KiB for each
  8 KiB task/idle stack and 1 KiB for the 4 KiB MSP. Also require intact boundary
  markers. If a check fails, investigate and repeat rather than inventing margins.
- Do not call RTOS APIs from a halted ISR, paint active runtime stacks, or use
  debugger-interrupted runs as normal timing evidence.

## Completion and Boundaries

- Observe focused RED/GREEN regressions for introduced/fixed behavior, then run
  affected/full host checks and the actual IAR build/stack/image checks.
  Preserve no-FP/no-heap/no-semihost behavior and vector/DMA ownership.
- Close an item only after its required evidence is supplied and checked. A
  test procedure, a host fake, or a short successful run is not a completed
  physical acceptance case. UART reproduction/correction may require a second run.
- Keep raw/private evidence in the session workspace. Commit code, tests,
  instructions and sanitized summaries, not music, credentials or personal paths.
- The user subsequently authorized a software-only checkpoint commit after
  fixing/retesting the final review finding. It does not close any pending
  physical acceptance item or authorize hardware operations.
- After all four items are verified, create the acceptance-closing feature-branch commit
  with the required co-author trailer. Do not push, open/merge the PR, or start
  Phase 2 without a separate request.
- The assistant does not open COM/ST-LINK, flash/reset, manipulate the board,
  or modify the upstream kernel under the selected workflow.
