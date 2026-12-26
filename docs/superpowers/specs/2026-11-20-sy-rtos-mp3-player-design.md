# SY-RTOS MP3 Player Design

Date: 2026-11-20
Status: Approved on 2026-11-20; Phase 1 completed and user-accepted on 2026-11-21
Scope: Overall demo goal, implementation-ready Phase 1 boundaries, and a later display milestone

Phase 1 acceptance: the user confirmed audible 44.1 kHz SD-card playback and
UART output, then explicitly called the first phase complete. Host/IAR checks
pass. Long-run/profile coverage, runtime stack margins, and the one retained
UART timeout remain follow-up validation, not claims of completed tests.
See the linked implementation plan for evidence.
The separately approved [UART extension](2026-11-21-uart-diagnostics-design.md)
adds a priority-2 status reporter; the current stack/task budget below includes it.

## 1. Intent

Build a practical demonstration of the educational SY-RTOS kernel, not a
production multimedia platform or a cross-RTOS portability framework.
The application should make useful concurrent work possible: streaming music
from an SD card while meeting audio DMA deadlines.

The finished demo plays an SD-card MP3 and displays its embedded album picture
and lyrics from a matching `.lrc` file. The first application milestone is
SD-card MP3 playback alone. Display work must not hold that milestone hostage.

This design reconciles the original architecture draft (`spec.md`, removed in git history)
and the hardware-specific handoff (`mp3-player-requirements.md`, removed in git history).
Those documents are historical inputs. This approved design is authoritative
where they disagree about the board, dependencies, scope, or milestones.

## 2. Confirmed Decisions

- Use the STM32F746G-DISCO / STM32F746NGH6 baseline, C, IAR Embedded Workbench
  for Arm, and ST-LINK/SWD from the specific handoff and upstream kernel.
- Demonstrate SY-RTOS in a standalone player repository.
- Obtain SY-RTOS from <https://github.com/cyang812/SY-RTOS>, following `main`
  for deliberate updates while pinning an exact commit in the player.
- Use the official STM32CubeF7 package rather than independently matching
  every ST component.
- Use Helix fixed-point MP3 decoding. Do not substitute minimp3.
- Disable the FPU; do not extend the kernel's context switch to save FP state.
- Make SD-card MP3 playback the first application milestone. Tone generation
  and flash-embedded samples are optional bring-up checks, not app milestones.
- Later, obtain album art from inside the MP3 and lyrics from a matching
  external `.lrc` file.
- Plan a minimal upstream kernel configuration change, preserving current
  defaults and validation. This is approval to plan that work, not to change
  the kernel during the present design discussion.

## 3. Goals, Non-Goals, and Failure Conditions

### Phase 1 goals

- Read a real MP3 from microSD through SDMMC1 and FatFs.
- Decode incrementally with Helix and play through SAI2, DMA, and WM8994.
- Keep storage latency out of the audio deadline path through buffering and
  separate task ownership.
- Make failures, underruns, and resource usage inspectable.
- Keep third-party provenance and builds reproducible.

### Non-goals

- GUI, artwork extraction, or lyrics display in Phase 1.
- WAV, network audio, recording, an equalizer, resampling, or a full music library.
- CMSIS-RTOS2 conformance, FreeRTOS/RT-Thread support, or new kernel message
  queues merely to satisfy the older generic architecture.
- Support for STM32F469I or an additional board in this implementation.
- Demonstrating every synchronization primitive through artificial tasks.
- Automatic flashing, reset, or hardware debugging without explicit permission.

Hearing occasional music is not sufficient. Repeated audio, silent error
recovery, DMA ownership races, unbounded allocations, or an unexplained dirty
dependency checkout would make the demonstration unsuccessful.

## 4. Approaches

### A. Pinned STM32CubeF7 package - selected by the user

Use one pinned ST package and initialize only its required component
submodules. This preserves the package's component-version relationships and
provides HAL, CMSIS, board support, the codec driver, and FatFs.
The trade-off is a larger source checkout, not a requirement to build all of it.

### B. Individual ST component submodules - not selected

Independently pin HAL, CMSIS, the Discovery BSP, WM8994, and FatFs.
This makes each dependency explicit and can reduce checkout size, but moves
version coordination and more project configuration into this demonstration.

The recommendation is A because playback and educational clarity matter more
than minimizing the dependency checkout.

Native SY-RTOS APIs are the approved application interface. The old
CMSIS-RTOS2-first approach would require an adapter and services not currently
present in the kernel, expanding the project before basic playback succeeds.
HAL-facing drivers should still isolate hardware details from application code.

## 5. Dependency and Source Policy

| Component | Selected baseline | Integration |
| --- | --- | --- |
| SY-RTOS | Merged `main`: `a61c10dda022111ca0de19565f933ebcf5cc0646` | Git submodule; includes the approved configuration prerequisite from PR #8 |
| STM32CubeF7 | `v1.17.4`, `e5939c26775f313f376b68c80c2a212a795a2993` | Git submodule, with component revisions supplied by that tag |
| Helix C core | `chmorgan/libhelix-mp3`, `f4430799e70a4fff44513e71bd4459411802b819` | Vendored required C core with provenance, license notices, and explicit IAR/allocation port changes |

Helix vendoring is an engineering choice approved with this design, not an
original user constraint.
It permits a small, visible compiler/allocation port without an unrecorded edit
inside a submodule. Do not import ESP-IDF packaging or RISC-V assembly.
Keep the decoding algorithm unchanged.

The inspected Helix core is governed by its RealNetworks RPSL/RCSL notices;
an Apache license on an outer packaging repository does not relicense it.
Preserve and review the actual core's license terms before redistribution.
If this source cannot be integrated within those terms, stop and surface the
issue rather than silently selecting another decoder.

For Phase 1, initialize these nested Cube dependencies at the package's pinned
revisions:

- `Drivers/STM32F7xx_HAL_Driver`
- `Drivers/CMSIS/Device/ST/STM32F7xx`
- `Drivers/BSP/STM32746G-Discovery`
- `Drivers/BSP/Components/Common`
- `Drivers/BSP/Components/wm8994`

In the inspected tag, FatFs is supplied directly under
`Middlewares/Third_Party/FatFs`; do not assume the newer package layout.
CMSIS Core headers are also supplied by the package.
Do not recursively fetch unrelated middleware or compile bundled FreeRTOS.

Record dependency revisions and local Helix port changes in the repository.
Normal builds use pinned revisions, never a floating remote branch.
Dependency upgrades are explicit changes followed by the affected checks.

### User-approved temporary archive bootstrap

On 2026-11-20, Git HTTPS connections timed out while the authenticated GitHub
API and official archive host remained reachable. The user approved temporary
exact-commit archive snapshots for the same repositories and component pins.
Record provenance in `config\dependencies.json`; do not claim that Git
submodules were initialized. Keep these snapshots out of application commits.
Submodule finalization and recursive-clone acceptance remain open until Git
transport is restored. This does not authorize different library versions,
off-site mirrors, or patches to the imported RTOS/HAL.

The user subsequently supplied a working Git proxy. The archive bootstrap was
retired before building firmware; implementation returns to real Git
submodules at the same approved revisions. Git links and the vendored ports'
`UPSTREAM.txt` records are authoritative; no archive-provenance configuration
is used by the build.

## 6. Kernel Configuration Prerequisite

The inspected `os.h` includes its adjacent `os_config.h`, which unconditionally
defines task count and stack size. An application include directory alone
cannot replace that configuration.

Plan a separate upstream change so `OS_MAX_TASKS` and `OS_TASK_STACK_WORDS`
can be supplied by build definitions. Preserve the existing values when no
override is supplied, along with the positive-task-count and minimum/even-stack
validation. No scheduler, synchronization, FPU, or public task API redesign
belongs in this prerequisite.

Make that change on a feature branch in SY-RTOS, validate default and overridden
configurations, merge through the normal upstream workflow, and then pin the
player to the resulting `main` commit. Do not leave a locally patched kernel
submodule as the integration mechanism.

Apply the same definitions consistently to the kernel and application builds.
The original playback checkpoint used two application tasks and 24,576 bytes
including idle. The approved UART extension uses `OS_MAX_TASKS=3U` with 2,048
words per stack: `(3 + 1) * 2048 * 4 = 32,768` bytes including idle.
Stack sizing remains subject to physical runtime evidence.

## 7. Phase 1 Behavior and Architecture

### Approved Phase 1 behavior

Start one configured MP3 file, initially `demo.mp3` in the SD-card root.
Drain queued PCM and stop cleanly at EOF. Track browsing, pause/resume, and
next-track controls are not prerequisites for this first playback milestone.
The initial storage profile is one FAT32 partition; exFAT is outside
Phase 1.

The initial supported profile is MPEG-1 Layer III at 44.1 or 48 kHz,
CBR or VBR, with mono or stereo input and 16-bit stereo output.
Duplicate mono samples to both output channels; do not resample.
Reject unsupported formats or rate changes explicitly.
These are Phase 1 scope bounds, not claims about all MP3 files.

Skip bounded, validated leading ID3 tags before frame decoding, including tags
containing large cover images. Do not load an entire artwork tag into an audio
buffer or interpret its contents as compressed audio.

```text
SD card -> FatFs reader -> compressed ring -> Helix/audio task
                                                   |
                                                   v
                                            PCM ping/pong
                                                   |
                                                   v
                                            SAI2 DMA -> WM8994

DMA IRQ -> short completion/progress notification -> audio task
```

| Execution context | Ownership and work | Priority |
| --- | --- | --- |
| Audio task | Decoder state, playback state, PCM preparation, DMA refill deadlines | 0 |
| Reader task | All FatFs/file access and compressed-data production | 1 |
| UART status task | Existing diagnostic snapshots, bounded integer formatting/output outside locks | 2 |
| Kernel idle | Existing idle behavior when application tasks block | Kernel-owned |

Use native event flags for wakeups and existing mutexes for bounded shared-ring
state/copies. Never hold a mutex across a filesystem read or MP3 decode.
Waiters recheck the protected ring condition after waking; a flag is not a
payload queue. Do not copy PCM blocks through a kernel queue.

The reader is the sole filesystem owner, so FatFs reentrancy is unnecessary
initially. Use the actual pinned FatFs version's configuration names.
Blocking/polling SD reads are acceptable inside this lower-priority task if
they remain preemptible and meet measured buffering requirements.
SD DMA can be added if needed; it is not required merely for symmetry with
audio DMA.

Prefill the compressed input and both PCM halves before starting playback.
After DMA starts, the audio task must not wait indefinitely for filesystem
work. Define explicit startup, playing, draining, stopped, and error states.
Tasks do not return when a track ends.

### DMA ownership and ISR contract

Use circular ping/pong audio DMA. Only a released, inactive half may be
refilled. Decode into a staging area where necessary instead of exposing an
incomplete frame to DMA.

Event bits coalesce: repeated half-transfer interrupts are not counted by
setting a bit repeatedly. Track monotonic DMA progress/generations as well as
wakeup flags so missed deadlines and stale completion notifications are
detectable. If both halves have advanced, do not blindly refill both.
Never conceal an overrun by writing into a DMA-owned half.

On starvation or a missed deadline, record the fault and transition through a
safe mute/stop/re-prime path. Silence is allowed only as an explicit reported
safety action, not as evidence of successful uninterrupted playback.

ISRs only acknowledge hardware, record bounded progress/error information, and
use the kernel's supported ISR signaling calls after the kernel has started.
Check their results. Decode, filesystem calls, logging output, and future GUI
work stay out of handlers.

## 8. Hardware, Clock, and Memory Constraints

- Compile every applicable source with IAR `FPU = None`; avoid hard-float
  libraries and leave CPACR FP access disabled. Validate the Helix integer
  source path and generated code, not just the project setting.
- Use one Cube startup/vector table and one system source. Compile the kernel
  core/port, not the SY-RTOS repository's demo application or vendored CMSIS.
  SVC, PendSV, and SysTick remain kernel-owned.
- Use a separate HAL timebase, proposed as TIM6. HAL delays/timeouts must not
  compete with kernel SysTick or rely on a tick stopped by `os_init()`.
- Configure the system clock before `os_init()`. Keep the interrupt-masked
  interval between `os_init()` and `os_start()` short and free of blocking HAL
  initialization. Initialize peripherals before that interval or in a task.
- Target the board's validated 216 MHz configuration, including its required
  power/Flash settings. Use the pinned board's SAI2 audio-clock configuration:
  the inspected BSP uses PLLI2S for the 44.1/48 kHz families. Do not copy the
  earlier handoff's PLLSAI assumption without verification.
- Reuse ST board/codec support through project-owned glue, checking underlying
  HAL/DMA errors. A vendor helper's success return is not sufficient if it
  discards an underlying HAL status. Make buffer-size units explicit at each
  BSP/HAL boundary.
- Enable I-Cache; initially leave D-Cache disabled. Do not unconditionally call
  the D-Cache disable/clean routine against uninitialized cache state.
- Map the full 320 KiB internal RAM without overlapping regions: 64 KiB DTCM,
  240 KiB SRAM1, and 16 KiB SRAM2. Explicitly place DMA buffers in a verified
  DMA-visible SRAM1/SRAM2 section, with 32-byte alignment.
- Phase 1 must not depend on external SDRAM. Introduce a complete cache/MPU
  policy before any later D-Cache enablement.

Use static audio/ring buffers and one fixed, bounded decoder-memory arena or
equivalent static decoder storage. The inspected Helix allocation file uses
`malloc`; an allocator port is real work, not an existing static-init feature.
No general-purpose allocation belongs in the steady-state playback path.
Initialization failure must be observable and must prevent DMA startup.

Provisional sizing inputs are a 32 KiB compressed ring and two PCM halves of
1,152 stereo sample frames each: 9,216 PCM bytes total.
Also budget decoder storage, contiguous decode staging, file/disk buffers,
driver state, stacks, and the main/interrupt stack from the linker map.
These are starting values, not measured final sizes.

For a half containing `N` sample frames at `Fs`, the refill window is `N/Fs`.
At the provisional sizes it is approximately 26.1 ms at 44.1 kHz or 24 ms at
48 kHz. Target measured release-to-ready latency at or below 75% of that
window, including scheduling and handoff, not just decoder execution.
Tune buffering from actual measurements; do not claim a worst-case timing
proof from a short successful listening test.

## 9. Error Handling and Observability

Retain an inspectable player state, first/last error with its source, decoded
frame count, DMA progress, underrun/deadline-miss count, SD/decoder error
counts, ring low-water mark, and maximum refill latency.
Provide a simple LED indication and debugger-visible diagnostics without
requiring the display.

Distinguish EOF, temporary input shortage, malformed/truncated media,
unsupported format, missing card/file, peripheral failure, and allocation
failure. Handle Helix bit-reservoir/input underflow according to its contract;
do not treat every negative decode result identically or retry forever.
Any resynchronization has a bounded policy and observable error accounting.

Fatal playback errors mute/stop safely and leave a diagnosable state.
Do not substitute successful-looking playback, silently loop stale PCM,
ignore API statuses, or busy-spin inside an error task.

## 10. Phase 1 Acceptance and Evidence

On 2026-11-21, the user explicitly accepted Phase 1 after successful on-board
SD-card playback and UART observation. The implementation and software evidence
persist. The original validation matrix below is retained for follow-up;
unrun physical cases are not marked passed or used to block this user-approved
milestone closure.

Original validation matrix:

1. Reproduce the pinned dependency checkout and IAR build with zero errors
   and warnings. Confirm vector ownership, memory placement, stack budget,
   integer-only decoder selection, and absence of FP context use.
2. Exercise focused off-board checks for ring wrapping/backpressure,
   fragmented input/ID3 skipping, EOF/truncation/error propagation, and
   coalesced or stale DMA notifications. Check any Helix arithmetic/allocator
   port with known-answer cases; listening alone does not validate it.
3. On the board, play representative valid SD-card MP3s for at least ten
   continuous minutes at each supported sample rate. Include mono/stereo
   and CBR/VBR coverage across the test set. Require normal pitch/tempo,
   zero underruns, zero faults, and no unexpected decoder/storage errors.
4. Record maximum release-to-ready latency against the 75% refill-window
   target, plus RAM and stack evidence. Adjust the provisional sizes if
   necessary rather than declaring success from configuration values.
5. Demonstrate clean EOF and explicit handling of absent media, missing file,
   malformed input, and unsupported format. Distinguish an injected-error
   test from the zero-error normal-playback run.

Hardware checks remain user-owned unless separately authorized. Record build,
off-board, and physical-board evidence separately; an agent build does not
prove headphone output or physical ISR behavior.
Use user-provided or appropriately licensed test media.

## 11. Later Milestone: Album Picture and Lyrics

After Phase 1 acceptance, add the onboard display without disrupting audio:

- Extract album art from the MP3's embedded picture metadata, not a required
  sidecar image.
- Read a matching `.lrc` file from the same directory and associate it with
  the MP3 basename.
- Propose timestamp-synchronized lyric highlighting/scrolling, driven by
  consumed audio sample frames rather than an unrelated wall-clock timer.
- Keep one UI owner; make metadata/image/LRC access subordinate to audio
  refill needs through the existing storage owner.
- Missing artwork or lyrics is a visible metadata-unavailable condition,
  not a reason to stop otherwise valid audio.

The exact UI layout, LVGL version or simpler renderer, artwork format/size
bounds, LRC dialect/encoding, fonts, and framebuffer/SDRAM policy require
their own later design approval. Do not invent those requirements or install
GUI dependencies during Phase 1. The final goal is agreed; those presentation
details are intentionally outside the current implementation plan.

## 12. Repository Organization and Tracking

Proposed organization; create product directories only during implementation:

```text
app\           Player state, audio/reader tasks, diagnostics
bsp\           Board setup, audio/SD glue, IRQs, HAL timebase
middleware\    Helix and FatFs integration/configuration
config\        Application settings
iar\           IAR project and linker configuration
third_party\   SY-RTOS/Cube submodules and the recorded Helix core
docs\superpowers\specs\   Approved designs
docs\superpowers\plans\   Implementation plans and execution evidence
```

The design began in a documentation-only workspace. Following execution
approval, the player was initialized on `feat/sd-mp3-playback`. The user's
coordinating chat created initial checkpoint `45f1d3f`; the Phase 1 follow-up
records UART safety fixes, testing instructions, and acceptance. Real pinned
dependencies, source, tests, and the IAR project now exist. The user confirmed
on-board playback and UART; the assistant did not operate the hardware.
Use a feature branch before committing, never `main` or `master`.

The [Phase 1 implementation plan](../plans/2026-11-20-sd-mp3-playback.md)
tracks the upstream configuration prerequisite, dependency/project setup,
SD/audio bring-up, integrated playback, and measured acceptance.
The two original specs point here as superseded planning inputs.
Bring-up checks are internal tasks, not replacement app outcomes.
Implementation has not been authorized by design approval alone.
Get stage agreement before coding and keep hardware actions separately gated.

## 13. Source Evidence

- [SY-RTOS API at the inspected main revision](https://github.com/cyang812/SY-RTOS/blob/caf68a936b941932cd6c57e838a40e234da44a4e/kernel/os.h)
- [Current kernel configuration](https://github.com/cyang812/SY-RTOS/blob/caf68a936b941932cd6c57e838a40e234da44a4e/kernel/os_config.h)
- [Kernel startup and tick handling](https://github.com/cyang812/SY-RTOS/blob/caf68a936b941932cd6c57e838a40e234da44a4e/kernel/os.c)
- [Integer-only IAR context switch](https://github.com/cyang812/SY-RTOS/blob/caf68a936b941932cd6c57e838a40e234da44a4e/kernel/os_port_iar.s)
- [STM32CubeF7 v1.17.4](https://github.com/STMicroelectronics/STM32CubeF7/tree/v1.17.4)
- [Pinned ST component declarations](https://github.com/STMicroelectronics/STM32CubeF7/blob/v1.17.4/.gitmodules)
- [Discovery audio BSP and PLLI2S setup](https://github.com/STMicroelectronics/32f746gdiscovery-bsp/blob/b639a332a6cbe6884b3d8701d8ca90595c512388/stm32746g_discovery_audio.c)
- [Helix core license](https://github.com/chmorgan/libhelix-mp3/blob/f4430799e70a4fff44513e71bd4459411802b819/LICENSE.txt)
- [Helix compiler-specific arithmetic](https://github.com/chmorgan/libhelix-mp3/blob/f4430799e70a4fff44513e71bd4459411802b819/real/assembly.h)
- [Helix allocation integration point](https://github.com/chmorgan/libhelix-mp3/blob/f4430799e70a4fff44513e71bd4459411802b819/real/buffers.c)
