# SD-Card MP3 Playback Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking. Preserve the user's model preference; do not dispatch a differently modeled worker or reviewer.

**Goal:** Deliver the first working application: continuous SD-card MP3 playback on STM32F746G-DISCO using SY-RTOS and fixed-point Helix, without an FPU.

**Architecture:** A lower-priority reader owns FatFs and supplies a bounded compressed ring; a higher-priority audio task owns Helix and supplies stereo PCM to SAI2 DMA and WM8994. Native kernel primitives coordinate ownership and wakeups. Pinned upstream sources and project-owned integration keep kernel work distinct from the demonstration.

**Tech Stack:** C, installed IAR Arm 9.32.1 (installation directory labeled 9.1), STM32F746NGH6, SY-RTOS, STM32CubeF7 v1.17.4, FatFs, Helix fixed-point, SAI2/DMA, SDMMC1, WM8994; focused MSVC C checks off-board.

**Spec:** [Approved SY-RTOS MP3 Player Design](../specs/2026-11-20-sy-rtos-mp3-player-design.md). Read it with this plan.

**Status: Phase 1 complete and user-accepted on 2026-11-21.** The user confirmed audible 44.1 kHz SD-card playback and UART output, then explicitly accepted the milestone. With the [UART extension](2026-11-21-uart-diagnostics.md), all 13 host executables passed `/Od` and `/O2`, and the actual IAR firmware including stack analysis built with zero errors/warnings. Initial checkpoint `45f1d3f` is committed; this Phase 1 follow-up finalizes the UART review fixes, test instructions, and acceptance record. Ten-minute/profile coverage, runtime stack margins, physical EOF/error coverage, and the retained UART timeout remain unverified follow-up work.

## Global Constraints

- The first application milestone is SD-card MP3 playback alone. Display work must not hold that milestone hostage.
- Disable the FPU; do not extend the kernel's context switch to save FP state.
- Compile every applicable source with IAR `FPU = None`; avoid hard-float libraries and leave CPACR FP access disabled.
- Use the STM32F746G-DISCO / STM32F746NGH6 baseline, C, IAR Embedded Workbench for Arm, and ST-LINK/SWD.
- SY-RTOS follows `main` for deliberate updates but is pinned to an exact main-branch commit. Inspected starting point: `caf68a936b941932cd6c57e838a40e234da44a4e`.
- STM32CubeF7 baseline: `v1.17.4`, `e5939c26775f313f376b68c80c2a212a795a2993`. Initialize only the five Phase 1 nested dependencies listed in design section 5.
- Helix C-core baseline: `chmorgan/libhelix-mp3`, `f4430799e70a4fff44513e71bd4459411802b819`. Preserve its RPSL/RCSL notices and record the compiler/allocation port.
- The initial storage profile is one FAT32 partition; exFAT is outside Phase 1.
- The initial supported profile is MPEG-1 Layer III at 44.1 or 48 kHz, CBR or VBR, with mono or stereo input and 16-bit stereo output.
- Initially play `demo.mp3` in the card root automatically. Drain at EOF; no GUI, playlist, pause/resume, or next-track requirement in this phase.
- Original playback tasks retain priorities audio `0` and reader `1`. The approved UART extension adds reporter priority `2`: current `OS_MAX_TASKS=3U`, `OS_TASK_STACK_WORDS=2048U`, and 32,768 bytes including idle. The historical two-task checkpoint used 24,576 bytes.
- Provisional compressed ring: 32 KiB. PCM: two halves of 1,152 stereo sample frames, 9,216 bytes total. Final sizing requires evidence.
- Map 64 KiB DTCM, 240 KiB SRAM1, and 16 KiB SRAM2 without overlap. DMA buffers use explicitly mapped DMA-visible SRAM1/SRAM2 with 32-byte alignment.
- Enable I-Cache; initially leave D-Cache disabled. Phase 1 must not depend on external SDRAM.
- SVC, PendSV, and SysTick remain kernel-owned. Use a separate HAL timebase, proposed as TIM6.
- The reader owns filesystem calls. No decode, filesystem access, blocking RTOS calls, or logging output in ISRs.
- No general-purpose allocation belongs in the steady-state playback path.
- Require zero normal-playback underruns/faults/unexpected errors and measured release-to-ready latency at or below 75% of the refill window.
- Obtain stage agreement before coding. Flashing, reset, and physical debugging remain user-owned unless separately authorized.
- Work on feature branches; never commit directly to `main` or `master`. Commit/push/create a PR only when requested. An authorized commit must include `Co-authored-by: Copilot <223556219+Copilot@users.noreply.github.com>`.

## Review Focus

1. Coalesced, stale, or pending DMA completions: never overwrite the active half; detect a missed generation and stop safely. Pinned by Task 5.
2. Embedded artwork larger than the ring, truncated ID3 headers, and invalid synchsafe lengths: skip by a validated seek or report an error without allocating the tag. Pinned by Task 3.
3. Short SD reads, timeouts, and card removal: preserve valid short reads, surface failures, and never replay stale PCM. Pinned by Tasks 3 and 6.
4. Fragmented MP3 frames and bit-reservoir/input underflow: distinguish progress from starvation and corruption; bound retries. Pinned by Task 4.
5. EOF before any complete frame or while PCM remains queued, truncated final frames, or a mid-track rate change: reject empty media, drain valid audio exactly once, or report the unsupported/error condition. Pinned by Tasks 4 and 6.

---

## File Structure and Responsibilities

Paths are relative to the player repository unless marked **upstream**.
Player files below are planned; Task 1 modifies existing upstream files.
Current implementation state is recorded in Execution Evidence.

| Unit | Files |
| --- | --- |
| Upstream configuration only | **Upstream:** `kernel\os_config.h`, a short integration note in `docs\milestone-3.md`; temporary compile probe outside that repository |
| Reproducible target project | `.gitignore`, `.gitmodules`, `third_party\sy-rtos`, `third_party\stm32cubef7`, `iar\SY-RTOS-MP3Player.ewp`, `iar\SY-RTOS-MP3Player.eww`, `iar\stm32f746ng.icf` |
| Target startup/configuration | `app\main.c`, `bsp\board.h`, `bsp\board.c`, `bsp\stm32f7xx_it.c`, `bsp\hal_timebase.c`, `config\player_config.h`, `config\stm32f7xx_hal_conf.h` |
| Storage and buffering | `app\stream_buffer.h`, `app\stream_buffer.c`, `middleware\id3_skip.h`, `middleware\id3_skip.c`, `middleware\track_reader.h`, `middleware\track_reader.c`, `middleware\fatfs\ffconf.h`, `bsp\sd_diskio.c` |
| Decoder | Required C files and license notices under `third_party\helix`, `third_party\helix\UPSTREAM.txt`, `middleware\helix\helix_memory.c`, `middleware\mp3_stream.h`, `middleware\mp3_stream.c` |
| DMA audio | `bsp\audio_dma_state.h`, `bsp\audio_dma_state.c` for hardware-independent progress/ownership policy; `bsp\audio_out.h`, `bsp\audio_out.c` for SAI/DMA/WM8994 integration |
| Player coordination | `app\player.h`, `app\player.c`; final task wiring in `app\main.c`; short root `README.md` |
| Focused checks | `tests\run-host.ps1`, `tests\stream_buffer_test.c`, `tests\id3_skip_test.c`, `tests\track_reader_test.c`, `tests\helix_port_test.c`, `tests\mp3_stream_test.c`, `tests\audio_dma_state_test.c`, `tests\player_test.c`, minimal fakes under `tests\fakes` |

Use the existing project-owned modules rather than introducing a generic OSAL,
allocator framework, test framework, or queue library. Public headers define
only the interfaces below; helper functions and data remain file-local.

## Execution and Command Conventions

- User-directed execution override: use the existing `D:\repos\SY-RTOS`
  checkout on a new branch, not a new worktree. Task 1 uses
  `feat/app-config-overrides`; the checkout was clean before branching.
  Preserve unrelated user edits. Current player location is
  `D:\repos\SY-RTOS_Mp3Player`; it is now Git-initialized on
  `feat/sd-mp3-playback`, with user-authorized initial checkpoint `45f1d3f`.
- The handoff's `D:\repos\SY-RTOS` is an upstream checkout candidate, not an
  assumed editable working tree. Validate its remote and status, or obtain a
  clean authorized checkout from GitHub. Let `$KernelRoot` identify the
  approved upstream working directory.
- IAR was found at
  `C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\IarBuild.exe`.
  The compiler was also found in that installation. Do not infer missing tools
  from PATH alone.
- Visual C++ was located with `vswhere.exe`. Both `vcvars64.bat` and
  `vcvars32.bat` exist under
  `C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build`.
  Check again at execution time; do not silently substitute compilers or install tools.
- Run player commands at the active player root. Keep MSVC batch environment
  setup and compilation in the same `cmd.exe` process. Shell environment
  changes do not persist across separate tool calls.
- The focused host runner, introduced with Task 3's first tests, accepts
  `-Suite Storage|Decoder|Dma|Player|All` and
  `-Configuration Debug|Release`. It runs C assertion tests, maps optimization
  to `/Od` or `/O2`, uses `/std:c11 /W4 /WX`, and propagates compiler/test errors.
  Keep outputs in a named temporary test directory; clean only its named outputs.
- At each task checkpoint, record changed files and exact evidence, then
  continue the user-selected native/inline execution. Physical actions and
  publication retain their separate authorization gates. Do not automatically
  commit; an authorized commit uses the feature branch and trailer policy above.

## Task 1: Make Kernel Configuration Overridable Upstream

**Depends on:** Explicit authorization to execute this prerequisite.

**Files:** Modify the two upstream files in the map above. Create only a
temporary `sy-rtos-config-probe.c` and object file for focused compile checks.
Read upstream `AGENTS.md` before work; do not restore historical test suites.

**Interfaces:**
- Consumes: Current `OS_MAX_TASKS` and `OS_TASK_STACK_WORDS` configuration macros.
- Produces: The same macros, accepting command-line overrides while keeping
  defaults `10U` / `256U` and all existing validation. A merged `main` SHA is
  the dependency delivered to Task 2.

- [x] **Step 1: Write the temporary compile probe before changing the header.**

  Resolve the temporary path and create it with the normal editing tool:

  ```c
  #include "os_config.h"
  _Static_assert(OS_MAX_TASKS == EXPECTED_TASKS, "task override was lost");
  _Static_assert(OS_TASK_STACK_WORDS == EXPECTED_WORDS, "stack override was lost");
  ```

- [x] **Step 2: Prove the valid override currently fails.**

  Run the following in one PowerShell call after setting `$KernelRoot` to the
  actual approved upstream checkout:

  ```powershell
  $vc = 'C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat'
  $cmd = 'call "{0}" >nul && cd /d "{1}" && cl /nologo /std:c11 /W4 /WX /c /Ikernel /DEXPECTED_TASKS=2U /DEXPECTED_WORDS=2048U /DOS_MAX_TASKS=2U /DOS_TASK_STACK_WORDS=2048U "%TEMP%\sy-rtos-config-probe.c" /Fo"%TEMP%\sy-rtos-config-probe.obj"' -f $vc, $KernelRoot
  & $env:ComSpec /c $cmd
  ```

  Expected before the change: nonzero exit from redefinition/static assertions,
  not an unrelated missing-tool or include-path failure.

- [x] **Step 3: Guard the two existing defaults independently with `#ifndef`.**

  Keep existing positive-count and minimum/even-stack validation after the
  definitions. Do not change values, include guards, scheduling, or assembly.

- [x] **Step 4: Run the focused compile matrix.**

  Reuse the same compiler invocation, changing only definitions. Defaults
  `10U/256U`, overrides `2U/2048U`, and stack minimum `16U` must compile.
  Task count `0U`, stack `15U`, and stack `17U` must fail with the existing
  specific configuration diagnostic, not merely any compiler error.
  Set `EXPECTED_TASKS` / `EXPECTED_WORDS` to each valid case's intended values.

- [x] **Step 5: Build the unchanged upstream demo configuration in IAR.**

  ```powershell
  & 'C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\IarBuild.exe' "$KernelRoot\iar\SY-RTOS.ewp" -build Debug -log all
  ```

  Expected: zero errors/warnings with default settings. Add the short usage
  note, remove only the named temporary probe/object, and present evidence.

- [x] **Step 6: Obtain the upstream integration checkpoint.**

  Commit/push/PR/merge only when requested. Wait until the approved change is
  on upstream `main`; record its full SHA. Do not bypass this gate with an
  uncommitted submodule patch or an include-guard/preinclude trick.

## Task 2: Boot a Reproducible Integer-Only IAR/SY-RTOS Target

**Depends on:** Task 1's approved main-branch SHA and stage agreement.

**Files:** Reproducible target project and startup/configuration units in the map.

**Interfaces:**
- Consumes: `os_init`, `os_create_task`, `os_start`, and existing wait APIs;
  Task 1's build-definition contract.
- Produces: `bool board_init(void)` and
  `void board_fail_stop(uint32_t error_code)` in `bsp\board.h`.
  False initialization is recorded and handled explicitly by the caller.
  A buildable `.ewp` becomes the build entry point for all later tasks.

- [x] **Step 1: Establish the authorized feature branch and dependency pins.**

  If still not a Git repository, initialize on `feat/sd-mp3-playback` only
  after execution authorization. Add the kernel submodule with branch metadata
  `main`, check out Task 1's exact merged SHA, and verify it belongs to `main`.
  Add Cube, check out the exact approved tag/commit, and initialize only the
  selected nested components. Do not initialize unrelated middleware.
  Ignore generated IAR build outputs, not source/configuration.

- [x] **Step 2: Create the minimal project and link contract.**

  Select STM32F746NGH6 and IAR `FPU = None`; add the two global configuration
  definitions and `STM32F746xx` / `USE_HAL_DRIVER`.
  Compile one Cube startup and system source, one CMSIS header set from Cube,
  kernel `os.c` / `os_port_iar.s`, and project glue.
  Do not compile the kernel repository's `src\main.c`, its board demo,
  or either package's competing system-exception handlers.
  A first link calling the declared board functions must expose missing
  implementations; do not add success-returning stubs.

- [x] **Step 3: Implement board startup, timebase, and memory placement.**

  Use the pinned board's validated 216 MHz clock/power/Flash sequence.
  Supply TIM6-based HAL tick support; preserve kernel exception ownership.
  Enable I-Cache, leave D-Cache and FPU disabled, and avoid the known unsafe
  reset-time cache-clean path. Map all RAM banks and a separate aligned DMA
  section without overlapping general allocation.
  Read the upstream startup limitations before adapting startup behavior.

- [x] **Step 4: Wire a minimal two-task scheduler bring-up.**

  Configure clocks before `os_init`; create both tasks before `os_start`.
  Keep the masked initialization interval short. For this internal check only,
  one task can provide a delayed heartbeat and one can wait on a native event.
  Check task/object creation results and retain a startup fault indication
  that does not require `HAL_Delay` while interrupts are masked.

- [x] **Step 5: Build and inspect the actual target image.**

  ```powershell
  & 'C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\IarBuild.exe' '.\iar\SY-RTOS-MP3Player.ewp' -build Debug -log all
  ```

  Expected: zero errors/warnings; one definition of each vector handler;
  24,576 bytes of configured task/idle stacks at the original two-task checkpoint
  (now 32,768 with the approved UART extension); correctly bounded DMA section;
  integer exception frames and no enabled FPU path.
  A physical heartbeat/idle/WFI check is pending unless the user performs or
  authorizes it. Present the checkpoint; this is not the playback milestone.

## Task 3: Stream Validated SD-Card Input into a Bounded Ring

**Depends on:** Task 2 and stage agreement.

**Files:** Storage/buffering unit, its three focused tests, minimal FatFs fakes,
and `tests\run-host.ps1`.

**Interfaces:**

```c
/* app\stream_buffer.h: caller synchronizes shared access */
void stream_buffer_init(StreamBuffer *r, uint8_t *storage, size_t capacity);
size_t stream_buffer_write(StreamBuffer *r, const uint8_t *src, size_t count);
size_t stream_buffer_read(StreamBuffer *r, uint8_t *dst, size_t count);
size_t stream_buffer_used(const StreamBuffer *r);
size_t stream_buffer_free(const StreamBuffer *r);

/* middleware\id3_skip.h */
Id3SkipResult id3_audio_offset(const uint8_t *header, size_t available,
                             uint32_t file_size, uint32_t *offset);

/* middleware\track_reader.h: single reader-task ownership */
TrackReadResult track_open(const char *path);
TrackReadResult track_read(uint8_t *dst, size_t capacity, size_t *count);
TrackReadResult track_close(void);
```

Define `ID3_SKIP_OK`, `ID3_SKIP_NEED_MORE`, `ID3_SKIP_INVALID`, and
`ID3_SKIP_UNSUPPORTED`. Define `TRACK_OK`, `TRACK_EOF`, `TRACK_NO_MEDIA`,
`TRACK_NOT_FOUND`, `TRACK_BAD_TAG`, and `TRACK_IO_ERROR`.
A valid short read returns its actual count; `TRACK_EOF` means zero further
bytes. Errors return an explicit status with count zero and retained source
detail. Invalid internal ring preconditions are asserted, not silently ignored.

- [x] **Step 1: Write focused failing tests and the small C runner.**

  Cover ring wrap/partial transfers/backpressure; preserve unread bytes.
  Include this ID3 case, larger than the 32 KiB ring:

  ```c
  uint8_t h[10] = {'I','D','3',4,0,0,0,4,0,0};
  uint32_t offset = 0;
  assert(id3_audio_offset(h, 9, 100000, &offset) == ID3_SKIP_NEED_MORE);
  assert(id3_audio_offset(h, 10, 100000, &offset) == ID3_SKIP_OK);
  assert(offset == 65546);
  assert(id3_audio_offset(h, 10, 1000, &offset) == ID3_SKIP_INVALID);
  h[6] = 0x80;
  assert(id3_audio_offset(h, 10, 100000, &offset) == ID3_SKIP_INVALID);
  ```

  Also test no tag, a v2.4 footer, unsupported tag version, a short successful
  FatFs read followed by EOF, missing file, and a non-OK FatFs read result.
  Define only the FatFs fake operations needed by these tests.

- [x] **Step 2: Run the targeted failing checks.**

  `& .\tests\run-host.ps1 -Suite Storage -Configuration Debug`

  Expected initially: failures from missing ring/parser/reader behavior, not
  an absent compiler. The runner must set up MSVC and compile/run in one
  `cmd.exe` process and return nonzero for failed assertions.

- [x] **Step 3: Implement buffering, tag offset validation, and FatFs integration.**

  Use bounded caller-provided storage; ring operations return actual byte
  counts without overwriting unread data. Validate ID3v2.3/v2.4 synchsafe size,
  flags/footer, checked arithmetic, and file bounds; seek past a valid tag
  rather than reading its artwork into RAM.
  Keep FatFs owned by the reader task and use the pinned configuration names.
  Implement SDMMC1 disk I/O with checked, finite HAL timeouts; polling is
  acceptable initially. Any enabled SD DMA must obey the same DMA-memory
  constraints and post-start ISR rules.

- [x] **Step 4: Run both optimization variants and the IAR build.**

  ```powershell
  & .\tests\run-host.ps1 -Suite Storage -Configuration Debug
  & .\tests\run-host.ps1 -Suite Storage -Configuration Release
  & 'C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\IarBuild.exe' '.\iar\SY-RTOS-MP3Player.ewp' -build Debug -log all
  ```

  Expected: all Storage assertions pass; target builds cleanly.
  A user-owned board check must mount FAT32, open the configured file, and
  read through EOF with correct byte counts/content. Report that check as
  pending until actually performed. Present the checkpoint.

## Task 4: Decode Incremental MP3 with a Fixed-Memory IAR Helix Port

**Depends on:** Task 2; Task 3 supplies the input contract for integration.

**Files:** Decoder unit, two decoder tests, and an appropriately licensed small
reference fixture with its provenance. Update the IAR source list and runner.

**Interfaces:**

```c
/* middleware\mp3_stream.h; exactly one decoder instance */
typedef struct {
    uint32_t sample_rate;
    uint16_t frames;          /* per channel; output is always stereo */
    uint8_t input_channels;
} Mp3PcmInfo;
Mp3Result mp3_init(void);
Mp3Result mp3_reset(void);    /* only while stopped */
Mp3Result mp3_decode(uint8_t **input, size_t *bytes_left, int16_t *pcm,
                     size_t pcm_capacity_samples, Mp3PcmInfo *info);
```

Define `MP3_OK` for init/reset, then `MP3_FRAME_READY`, `MP3_FRAME_SKIPPED`, `MP3_NEED_INPUT`,
`MP3_UNSUPPORTED`, `MP3_CORRUPT`, `MP3_NO_MEMORY`, and `MP3_BAD_ARGUMENT`.
Pointer/byte-count changes report actual consumption on every result.
`MP3_FRAME_SKIPPED` may represent consumed bit-reservoir startup underflow;
it must not masquerade as either PCM output or a need to retry the same bytes.

- [x] **Step 1: Write failing port/stream checks before changing decoder code.**

  Include exact integer primitive answers:

  ```c
  assert(MULSHIFT32(0x40000000, 0x40000000) == 0x10000000);
  assert(MULSHIFT32(INT32_MIN, 1) == -1);
  assert(CLZ(0) == 32);
  assert(CLZ(1) == 31);
  ```

  Check fragmented frame input, distinct input/reservoir underflow progress,
  mono-to-stereo duplication, unsupported sample rate, invalid/truncated
  frames, and unchanged fixed-memory usage across repeated decoded frames.
  Acquire only licensed or original fixture media; record input identity and
  expected format/PCM comparison data. Do not skip fixture-dependent tests
  as though they passed.

- [x] **Step 2: Run the targeted failing checks.**

  `& .\tests\run-host.ps1 -Suite Decoder -Configuration Debug`

  Expected initially: missing port/adapter behavior. The inspected upstream
  compiler branches do not already provide the required IAR implementation.

- [x] **Step 3: Import and record the selected core, then implement the narrow port.**

  Retain license files and document the exact source SHA and changed files in
  `UPSTREAM.txt`. Keep DSP algorithms/tables unchanged.
  Add an explicit IAR-compatible integer primitive path; share scalar
  arithmetic with a named host-test path rather than impersonating GCC.
  Replace only the decoder allocation implementation with fixed private
  storage/arena; exclude the original allocator from the ported build.
  Do not globally replace the C runtime allocator.
  Keep a reference host build using the core's supported x86/MSVC path, with
  its environment established via `vcvars32.bat`.

- [x] **Step 4: Implement the wrapper's streaming and format contract.**

  Preserve incomplete compressed input, distinguish Helix error categories,
  and require progress on skipped frames. Bound resynchronization to 4,096
  skipped bytes before reporting corruption; expose the count.
  Check all size conversions into Helix's `int` API and output capacity.
  Expand mono backward into the stereo staging buffer without overwriting
  unread samples. Reject unsupported rates and mid-track rate changes.
  Check initialization failure before any DMA startup.

- [x] **Step 5: Validate both host variants and the target port.**

  Run Decoder Debug and Release suites, then the Task 2 IAR build.
  Compare the ported decode output with the unchanged-algorithm reference
  path for the same fixture, not merely nonzero PCM.
  Inspect emitted target code/library selection for FP use.
  Record target PCM comparison as pending until checked on the actual target.
  Present the checkpoint; a host decode is not headphone playback.

## Task 5: Refill SAI2 DMA Without Losing Buffer Ownership

**Depends on:** Task 2 and stage agreement. This task can use an integer tone;
it must not depend on decoder correctness.

**Files:** DMA audio unit, its focused test, and the IAR/runner source lists.

**Interfaces:**

```c
/* bsp\audio_dma_state.h */
typedef struct { uint32_t last_committed; } AudioDmaState;
typedef struct {
    uint32_t sequence;
    uint32_t remaining_frames; /* until next ownership boundary */
    uint8_t active_half;
    uint32_t error_flags;      /* zero means no retained driver error */
} AudioDmaSnapshot;
AudioDmaDecision audio_dma_claim(AudioDmaState *state,
    const AudioDmaSnapshot *snapshot, uint32_t guard_frames, uint8_t *half);
void audio_dma_commit(AudioDmaState *state, uint32_t sequence);

/* bsp\audio_out.h */
typedef void (*AudioOutNotify)(void *context); /* ISR notification only */
AudioOutResult audio_out_init(uint32_t rate, AudioOutNotify notify, void *context);
AudioOutResult audio_out_prime(const int16_t *first, const int16_t *second,
                               size_t frames_per_half);
AudioOutResult audio_out_start(void);
AudioDmaSnapshot audio_out_progress(void);
AudioOutResult audio_out_refill(uint32_t sequence, const int16_t *pcm,
                                size_t frames);
AudioOutResult audio_out_stop(void);
```

Define `AUDIO_DMA_NO_RELEASE`, `AUDIO_DMA_WRITABLE`, `AUDIO_DMA_MISSED`,
and `AUDIO_DMA_ERROR`;
and `AUDIO_OUT_OK`, `AUDIO_OUT_INVALID`, `AUDIO_OUT_HW_ERROR`,
`AUDIO_OUT_LATE`. Driver errors are retained and notify the audio task;
progress/error snapshots must be consistent.

- [x] **Step 1: Write failing ownership tests.**

  ```c
  AudioDmaState state = {0};
  AudioDmaSnapshot snapshot = {1, 500, 1, 0};
  uint8_t half = 255;
  assert(audio_dma_claim(&state, &snapshot, 100, &half) == AUDIO_DMA_WRITABLE);
  assert(half == 0);
  audio_dma_commit(&state, 1);
  snapshot.sequence = 3;
  assert(audio_dma_claim(&state, &snapshot, 100, &half) == AUDIO_DMA_MISSED);
  ```

  Also check duplicate notifications, active-half mismatch, insufficient
  remaining copy window, unsigned sequence rollover, and a snapshot carrying
  hardware error flags, which must return `AUDIO_DMA_ERROR`.
  A notification is not a counted work item.

- [x] **Step 2: Run `& .\tests\run-host.ps1 -Suite Dma -Configuration Debug`.**

  Expected initially: missing ownership behavior. Missing hardware is not a
  reason to skip the hardware-independent tests.

- [x] **Step 3: Implement progress policy and board audio glue.**

  Keep a monotonic completion sequence in the IRQ path. Report completion and
  hardware errors through the registered notifier only after kernel startup.
  Use the pinned SAI2/WM8994 board mappings and PLLI2S rate configuration.
  Propagate underlying clock, codec, SAI, and DMA failures; do not trust a
  helper that drops the `HAL_SAI_Transmit_DMA` return value.
  Make every byte/sample/frame conversion explicit.

- [x] **Step 4: Implement safe staging-to-DMA publication.**

  Prepare PCM before acquiring the write opportunity. Recheck hardware DMA
  position and generation immediately before the bounded copy.
  Use a conservative remaining-window guard exceeding the verified copy
  duration plus margin; keep any copy critical section short and restore the
  incoming masks. A pre-decode sequence snapshot is not a durable lease.
  If unsafe or stale, stop/mute and return `AUDIO_OUT_LATE` without writing the
  active half. Never decode or perform I/O in that critical section.

- [x] **Step 5: Run Dma Debug/Release and the IAR build; present the checkpoint.**

  Expected: all focused tests pass and clean target build.
  User-owned board evidence must establish circular transfer continuity,
  half/full callback order, copy-guard margin, error handling, and an optional
  uninterrupted integer tone. Physical evidence remains pending until run.
  Account for boundary-to-ISR delay in release timestamps, using hardware
  progress where necessary. Label an ISR-entry-to-ready measurement separately;
  it is not the full release-to-ready metric.
  The tone is not a substitute for Task 6's SD-card playback.

## Task 6: Integrate the Player and Record Real Playback Acceptance

**Depends on:** Tasks 3, 4, and 5, plus stage agreement.

**Files:** Player coordination unit, its focused tests/fakes, final task wiring,
short root README, and execution evidence in this plan.

**Interfaces:**

```c
/* app\player.h */
bool player_init(const char *path);
void player_reader_task(void *argument);
void player_audio_task(void *argument);
void player_get_diagnostics(PlayerDiagnostics *snapshot);
```

Define states `PLAYER_STARTING`, `PLAYER_PLAYING`, `PLAYER_DRAINING`,
`PLAYER_STOPPED`, and `PLAYER_ERROR`.
`PlayerDiagnostics` records state, first/last error and source, decoded frame
count, DMA progress, underruns, storage/decoder errors, minimum ring occupancy,
and maximum release-to-ready cycles. Snapshot shared values safely.
False `player_init` records its failure and prevents normal startup.

- [x] **Step 1: Write failing orchestration tests with thin scripted I/O/RTOS fakes.**

  Name cases `prefill_before_dma_start`, `eof_drains_last_half_once`,
  `short_read_preserves_audio`, `storage_failure_never_replays_pcm`,
  `empty_track_never_starts_dma`, `short_valid_track_is_padded_not_rejected`,
  `truncated_final_frame_reports_error`, and `missed_dma_stops_before_refill`.
  Assert start occurs exactly once after two primed halves, stop does not
  occur before the final valid half is consumed, failure prevents later
  unsafe refills, and state/error counters distinguish these outcomes.
  Empty/no-frame input is an error without DMA startup. A valid track shorter
  than two halves is padded with silence for priming and drains its valid
  samples normally; it is not rejected just for being short.
  Include the case where a DMA boundary occurs while a decoded frame is
  being staged. Fakes do not model or claim to validate kernel exception entry.

- [x] **Step 2: Run `& .\tests\run-host.ps1 -Suite Player -Configuration Debug`.**

  Expected initially: orchestration assertions fail against missing behavior.
  The scripted fake definitions belong in this task's test files, not the
  production driver interface or a new general-purpose RTOS model.

- [x] **Step 3: Implement the two tasks and explicit state transitions.**

  The reader alone opens/seeks/reads/closes the track and publishes bytes/EOF
  or errors. Keep SD reads outside the ring mutex.
  The audio task consumes bytes, decodes into staging, primes both halves,
  then services DMA releases. Keep decode and driver calls outside the ring
  mutex; treat event flags as wakeup hints and recheck actual state.
  Do not block indefinitely waiting for storage while DMA is active.
  Drain valid PCM before normal stop; on fatal errors mute/stop with retained
  diagnostics. Both task entry points remain alive by blocking, not returning.

- [x] **Step 4: Replace bring-up tasks and wire checked startup.**

  Call `player_init("demo.mp3")`, create reader/audio tasks at priorities 1/0,
  and start the kernel. Do not start DMA or call ISR-only kernel APIs before
  startup completes. Keep a single owner of each interrupt handler.
  Retain inspectable errors even if stopping the peripheral also fails.

- [x] **Step 5: Run all affected host checks and the target build.**

  Software commands, image inspection, and strict static stack analysis are
  complete. At user acceptance on 2026-11-21, actual PSP bounds and runtime
  interrupt/task headroom were retained as follow-up validation; no configured
  size is treated as measurement.

  ```powershell
  & .\tests\run-host.ps1 -Suite All -Configuration Debug
  & .\tests\run-host.ps1 -Suite All -Configuration Release
  & 'C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\IarBuild.exe' '.\iar\SY-RTOS-MP3Player.ewp' -build Debug -log all
  ```

  Expected: all assertions pass and zero target errors/warnings.
  Inspect the map, vector symbols, DMA section, no-heap decoder storage,
  integer port, and task/interrupt stack budgets.
  Use IAR stack analysis with the task/IRQ roots and real PSP bounds; do not
  invent a runtime stack watermark or add kernel instrumentation without approval.

Original Steps 6 and 7 remain unchecked follow-up validation, not blockers to
the explicitly user-accepted milestone. A short audible 44.1 kHz run and its
timing/progress logs are recorded below; the larger matrix is not claimed passed.

- [ ] **Follow-up validation (original Step 6): Obtain long-run/profile evidence.**

  Minimum long-run set: a 48 kHz stereo CBR MP3 and a 44.1 kHz mono VBR MP3,
  each played continuously for at least ten minutes. Include short checks
  of the complementary channel/rate combinations.
  Require normal pitch/tempo, mono on both outputs, zero underruns/faults/
  unexpected storage or decoder errors, and measured maximum release-to-ready
  latency `<= 0.75 * 1152 / Fs` seconds at the provisional half size.
  Record sample rates, file identities, actual half size, clock, duration,
  counters, map/stack evidence, and measured latency. If timing fails, tune
  measured buffering/sizing and repeat; do not disable the diagnostic.

- [ ] **Follow-up validation (original Step 7): Obtain separately labeled failure/EOF evidence.**

  Check absent SD card, missing `demo.mp3`, malformed/truncated media,
  unsupported format/rate, normal EOF with queued PCM, and controlled storage/
  DMA failure injection. Require a clear stopped/error state and no stale
  audio replay. Keep these expected-error counters separate from normal runs.
  Do not physically remove media, flash, reset, or manipulate hardware unless
  the user performs or explicitly authorizes that action.

- [x] **Step 8: Update status and hand over Phase 1 for acceptance.**

  Keep README short: goal, exact supported media/build entry point, dependency
  setup, current evidence status, and links to this plan/design.
  Record the actual commands and results below; leave every unrun hardware
  item open. Phase 1 is not complete until SD-card playback is physically
  verified and the user accepts it.
  Do not start album-art/LRC/LCD implementation; that milestone needs its
  separate detailed design.

## Execution Evidence

Planning-time checks: both source specs and the approved design were read;
upstream API/configuration/port and ST component/audio-clock sources were
inspected; IAR and MSVC installation paths were located.

### Task 1 Local Checkpoint - 2026-11-20

- The user selected native execution, then explicitly requested reuse of the
  existing SY-RTOS checkout on a new branch. No new worktree was created.
- Branch: `feat/app-config-overrides`; base/main remained
  `caf68a936b941932cd6c57e838a40e234da44a4e`.
- The only tracked upstream changes are guarded defaults in
  `kernel\os_config.h` and the usage note in `docs\milestone-3.md`.
- RED: the real-header `2U/2048U` compile probe failed with macro-redefinition
  diagnostics and both named static assertions; compiler exit `2`.
- GREEN: 18/18 MSVC configuration checks matched expectations under `/Od`
  and `/O2`: unchanged defaults, each independent override, both overrides,
  minimum valid stack, and rejection of zero tasks / zero / small / odd stacks.
- Baseline and post-change IAR Debug builds each passed with zero errors and
  zero warnings. The default linked image sizes remained unchanged.
- `git diff --check` passed. The temporary probe, object, and matrix runner
  were removed; logs and the execution ledger remain in the ignored
  plan-scoped workspace under the upstream checkout.
- No commit, push, PR, merge, flashing, reset, or hardware debugging was done
  during the initial local checkpoint. The later authorized publication is
  recorded below. Task 2 still requires the merged main SHA.

### Task 1 PR Checkpoint - 2026-11-20

- On resumption, the user authorized committing/pushing the feature branch
  and opening a PR, with review and merge left to the user.
- Commit: `292781d2f7b40fcf351fa66b456243f38314b062`,
  `feat: allow application task configuration overrides`.
- [SY-RTOS PR #8](https://github.com/cyang812/SY-RTOS/pull/8) was opened from
  `feat/app-config-overrides` to `main`, containing only the approved two files.
- Fresh pre-publication checks passed: 18/18 configuration compile expectations,
  IAR Debug zero errors/warnings, and `git diff --check`.
- GitHub reported no check entries; local validation must not be described as
  a GitHub CI result.
- The upstream working tree is clean and the temporary verification/body
  files were removed. The full logs and ledger remain in the ignored plan
  workspace.
- No merge or hardware action was performed. Upstream `main` remains
  `caf68a936b941932cd6c57e838a40e234da44a4e`; player ingestion waits for the
  user's PR review/merge and the resulting main SHA.

These compile/build results do not prove MP3 playback, target timing, or board
behavior. No host runtime synchronization suite or target disassembly was run
for this configuration-only change.

| Checkpoint | Current status | Evidence to record during execution |
| --- | --- | --- |
| Task 1: upstream override contract | Complete; user merged PR #8 | Main `a61c10d`; 18/18 compile checks and final clean IAR build |
| Task 2: target boot/build | Complete; user booted target | Real pinned submodules; clean IAR build; vectors, integer image, and RAM layout inspected; target runs player/UART tasks |
| Task 3: storage | Complete; SD input observed | Four Storage executables pass both variants; on-board track reading and missing-file reporting observed |
| Task 4: decoder | Complete; audible decode observed | Host PCM matches the x86 reference; user confirms 44.1 kHz playback; bit-exact target PCM comparison remains unrun |
| Task 5: audio DMA | Complete; on-board output observed | Policy/codec tests pass; advancing DMA, zero short-run underruns, 10,006 us refill and 19 us copy observed |
| Task 6: application | Complete; user-accepted 2026-11-21 | Audible SD-card MP3 plus UART; 15 lifecycle cases and all 13 host executables pass both variants; IAR/stack/image checks pass; broader physical validation deferred |

### User Acceptance - 2026-11-21

- The user confirmed audible playback and then stated:
  "ok, now, it's time to call the first phase completed."
- Accepted deliverable: pinned native SY-RTOS firmware streaming SD-card MP3
  through FatFs/Helix/SAI2/WM8994, with integer-only decoding and working
  low-priority UART status.
- The observed run is 44.1 kHz with advancing decoder/DMA/played counters,
  zero playback/storage/decoder/underrun faults, refill maximum 10,006 us
  (below the 19,591.84 us budget), copy maximum 19 us, and ring minimum
  31,723 bytes. The supplied log reaches approximately 15.49 seconds.
- One UART timeout remains recorded separately (`TRANSMIT/1/3/0x0`); its count
  did not increase in the supplied samples. Its exact cause is not established
  and acceptance does not erase or reclassify it as success.
- Ruling: honor explicit user acceptance as Phase 1 closure, retaining the
  unrun ten-minute/profile, pitch/channel, physical EOF/error, and runtime-stack
  matrix as follow-up validation. Cost: milestone closure is not exhaustive
  reliability/conformance evidence. No test result is invented.
- No additional commit, push, branch change, firmware change, or assistant
  hardware action accompanies this acceptance. Phase 2 remains separate work.

### Integrated Software Checkpoint - 2026-11-20

The following values record the original two-task image. The current UART
extension and three-task image have separate evidence in the linked UART plan.

- The user confirmed PR #8 merged. The player pins the resulting main commit
  `a61c10dda022111ca0de19565f933ebcf5cc0646`, not the original inspected SHA.
- Real SY-RTOS and Cube submodules and only the five required Cube components
  are initialized. The working SDK trees are unchanged; archive transport was
  retired after the user-provided per-command proxy restored Git access.
- The final startup uses only the actual audio/reader tasks at priorities 0/1.
  No bring-up loop or temporary component linker root remains.
- `tests\run-host.ps1 -Suite All -Configuration Debug` and the matching Release
  run pass. Storage uses real FatFs layouts; decoder results match an independent
  x86 reference; DMA tests pin generation/window limits and the codec I/O ABI.
  Player tests execute the real task bodies on two deterministic Windows fibers,
  with external I/O fakes, not a Cortex-M/kernel/peripheral simulation.
- Fifteen lifecycle scenarios cover normal/short/single-frame/empty input,
  missing file, read/truncation/decode errors, missed DMA, stop/notification/
  hardware failures, invalid metadata, DMA-start failure, and buffered resync.
  Metadata is not mislabeled as a FatFs failure, and start errors retain start
  provenance instead of appearing as initialization failures.
- Actual IAR firmware: zero errors and zero warnings; 57,816 code bytes,
  14,220 RO-data bytes, and 121,655 RW-data bytes at this checkpoint.
  Helix uses `-Oh --no_tbaa --fpu=None`; non-numerical portability cleanup
  preserves DSP calculations/tables and original notices.
- Final linked-image disassembly contains no FP instructions, and the map has
  no general-purpose allocator symbols. The DSP lookup tables match upstream.
- The map places PCM at `0x2004C000` (9,216 bytes) and SD bounce storage at
  `0x2004E400` (4,096 bytes), both 32-byte aligned and wholly inside SRAM2.
  Task/idle stacks total 24,576 bytes; MSP spans `0x2000F000..0x2000FFFF`.
  SVC/PendSV/SysTick have one kernel owner each; TIM6 has one HAL owner.
- Strict IAR stack analysis uses persisted task/IRQ/boot/diagnostic roots and
  explicit callback sets, without warning suppression. Maximum static C chains:
  audio 880 bytes, reader 648 bytes, individual IRQ 236 bytes. These exclude
  proof of assembly exception overhead/nesting and observed runtime PSP/MSP
  headroom; those remain physical acceptance items, not invented margins.
- [README](../../../README.md) records dependency setup, build/test commands,
  supported media, diagnostics, license caution, and the physical acceptance
  matrix. No flashing, reset, listening, timing, or runtime stack test occurred.

### Final Review Fix Pass

- One inherited-model, read-only review found no Critical issue and two
  correctness issues. The SD polling issue was re-graded from Minor to
  Important because silent command-error recovery violates the explicit
  observability/zero-error contract. Both are now verified fixes, not waivers.
- **Buffered input:** the real decoder consumed a 4,094-byte prefix from a full
  4,096-byte window, leaving 832 already-buffered bytes but no future reader
  notification. The lifecycle regression failed with a false storage timeout.
  Rechecking protected ring/EOF/error predicates before waiting makes the
  two-frame stream decode, drain, and stop normally.
- **CMD13 errors:** the real disk bridge previously returned success after a
  status-query CRC failure followed by transfer-ready. A focused test failed
  on `RES_OK`; checking each query's latched HAL error now stops, retains the
  raw failure, and leaves the caller's output unchanged. Ready and busy-then-
  ready cases still succeed. Real pinned SDK structures are used in these
  tests; no fake HAL structure layout stands in for the public boundary.
- Final `All` runs pass in Debug and Release: 4 Storage, 3 Decoder, 2 DMA, and
  2 Player executables per configuration, including all 15 player scenarios.
  The final target build and fresh linked-image inspection also pass.
  No re-reviewer was dispatched; the regressions verify the one fix pass.
- No deferred Minor finding remains. No application commit, push, remote,
  flashing, reset, or target execution was performed.

### Execution Rulings

- **Unborn application HEAD:** use exact task briefs, explicit RED/GREEN logs,
  and file/spec-based final review instead of inventing commit ranges or making
  an unauthorized initial commit. The ignored execution ledger is retained.
- **Transport recovery:** exact-commit archives were temporarily authorized,
  then retired in favor of real Git submodules once the supplied proxy worked.
  No global proxy setting or dependency-version change was needed.
- **Independent preparation:** pure ring/ID3 tests were prepared during
  dependency retrieval; their success never stood in for SD or boot evidence.
- **SD DMA instead of polling:** audio preemption can starve the SD FIFO.
  The bounded bridge costs a 4 KiB aligned bounce buffer and a native completion
  semaphore. A real unused TX handle accommodates the pinned HAL's RX-error
  callback; no write path or TX IRQ was added.
- **Explicit `MP3_OK`:** initialization/reset success is not a decoded frame;
  callers check the constructor result separately.
- **Isolated WM8994 port:** the pinned component header declares an 8-bit read
  of a 16-bit chip ID. A documented component copy corrects boundary types,
  preserving the SDK checkout and retained BSD notices.
- **EOF FIFO drain:** queue one additional silent half before stop because DMA
  release can precede physical FIFO output. Cost: at most one half-period of
  trailing silence, rather than lost final PCM.
- **One fresh review:** use an inherited same-model, read-only context for the
  substantial whole implementation; no differently modeled or per-task agents.
- **SD polling severity:** treat a lost CMD13 failure as Important, not polish.
  Cost: fail-stop on a recoverable command fault rather than silently counting
  a recovered fault as an error-free run.
- **Continuous native execution:** the selected execution skill continues
  software tasks without repeated approval prompts; physical/publication
  actions remain gated. Cost if misapplied: less intermediate user visibility.
- **Stack-analysis controls:** explicitly enumerate the linked callbacks and
  DMA-only unreachable FIFO/mute paths rather than suppressing linker errors.
  Cost: future callback/mode changes must update the controls; C-chain numbers
  are not runtime stack-margin evidence.

### Reviewer Limitations Disposed

Each item remains visible rather than becoming an implied hardware sign-off.

- **Physical sound/routing/clock/startup/FIFO drain:** accepted as unrun board
  gates, including the BSP-style startup sequence. Cost if wrong: no sound,
  incorrect pitch, or a startup/tail defect must still be found on hardware.
- **IRQ/bus/copy/75%-window/card-removal behavior:** require measured physical
  acceptance. Cost if wrong: timing faults despite passing host policy tests.
- **Real stack margins:** static C graphs now pass, but actual PSP/MSP and
  exception nesting still need board evidence. Cost if wrong: stack overflow.
- **Exhaustive vendor/CRC/metadata conformance and target PCM equality:** keep
  the bounded Phase 1 profile and original/reference host checks; target
  comparison and broader conformance remain unproved. Cost: an uncovered input
  may decode differently or report an error.
- **Silent EOF drain and fatal shutdown:** retain the approved bounded drain
  and immediate error-stop contracts. Cost: one trailing silent half; physical
  FIFO behavior is still checked separately.
- **GUI/artwork/LRC/controls/resampling/broader media:** defer to the separately
  approved later milestone. Cost: the eventual full demo is not delivered yet.
- **Fresh clone/commit provenance/redistribution approval:** local pins and clean
  SDKs are verified; the unborn app has no published clone/commit range or legal
  distribution approval. Cost: first publication needs user authorization and
  license review. The ledger/logs are retained until history can replace them.

The approved final demo remains SD-card MP3 playback plus embedded album art
and matching sidecar LRC display. Only the playback milestone is planned here.
