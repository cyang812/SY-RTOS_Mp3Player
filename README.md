# SY-RTOS MP3 player

A STM32F746G-DISCO demonstration of the educational
[SY-RTOS](https://github.com/cyang812/SY-RTOS) kernel, using native kernel APIs,
IAR, fixed-point Helix, and no FPU.

**Status: Phase 1 complete and user-accepted on 2026-11-21.**
The user confirmed audible SD-card MP3 playback at 44.1 kHz and UART status
output on the board. All 13 host executables passed both optimization
configurations, and the IAR build passed with zero errors/warnings.
Long-run/profile coverage, runtime stack margins, and the one retained UART
timeout remain explicitly unverified follow-up work, not completed tests.
**Phase 2: provisional working checkpoint accepted on 2026-11-22.**
Touch Library/Now Playing screens,
recursive Unicode SD browsing, reusable playback controls, embedded artwork,
sample-synchronized UTF-8 lyrics, and a QSPI-backed bilingual font.
The user confirmed reset recovery and provisionally accepted the TRACE5
player as working. Remaining refinements and extended timing/runtime-stack
acceptance are follow-up work, not completed validation.
On 2026-11-23 the user reported several hours of stable playback. The visual
follow-up adds bounded larger JPEG covers; Chinese text requires the separate
QSPI font programming step, not another font renderer.
On 2026-11-24 the user confirmed correct Chinese text and embedded artwork
on the board after programming the font asset and updating the firmware.
See the [Phase 2 setup and validation guide](docs/phase-two-player.md).
See the [design](docs/superpowers/specs/2026-11-20-sy-rtos-mp3-player-design.md)
and [execution evidence](docs/superpowers/plans/2026-11-20-sd-mp3-playback.md),
plus the [UART plan](docs/superpowers/plans/2026-11-21-uart-diagnostics.md).

```text
SDMMC1 DMA -> FatFs reader -> compressed ring -> Helix -> SAI2 DMA -> WM8994
              reader task, priority 1          audio task, priority 0
diagnostic snapshots -> UART status task, priority 2 -> ST-LINK virtual COM
```

## Media and behavior

- One read-only FAT32 partition. Scan `.mp3`, `.wav`, `.aif`, `.aiff`, and
  `.flac` files recursively, including Unicode long filenames. The bounded
  library holds 256 tracks, 16 directory levels, and paths shorter than 1,024
  UTF-8 bytes; incomplete scans are visible.
- Supported audio formats (all fixed-point/integer-only, zero heap, 44.1/48 kHz,
  mono or stereo; output is 16-bit stereo with mono duplicated, no resampling):
  - **MP3** (`.mp3`): MPEG-1 Layer III, standard bitrate headers, CBR/VBR (Helix).
  - **WAV** (`.wav`): RIFF/WAVE PCM 8/16/24/32-bit, `WAVE_FORMAT_EXTENSIBLE`,
    G.711 A-law/μ-law, and Microsoft IMA ADPCM.
  - **AIFF / AIFC** (`.aif`, `.aiff`): FORM/AIFF & FORM/AIFC PCM 8/16/24/32-bit
    (big-endian `NONE` and little-endian `sowt`) and G.711 A-law/μ-law.
  - **FLAC** (`.flac`): RFC 9639 integer-only subset (8/16/24-bit, block size
    up to 4,608 samples, CONSTANT/VERBATIM/FIXED/LPC subframes, Rice/Rice2,
    independent/left-side/right-side/mid-side stereo, CRC-8/CRC-16 verified).
- Leading ID3v2.3/v2.4 tags are skipped by seeking, not buffered, and trailing
  ID3v1 tags are accepted. Embedded artwork is loaded from ID3v2 `APIC`
  (MP3, plus `id3 `/`ID3 ` chunks in WAV/AIFF) and FLAC `PICTURE` metadata
  blocks.
- Boot opens the library; tap a track to start. Touch controls provide
  pause/resume, stop, previous/next, and volume. Normal EOF advances to the next
  sorted track and stops at the end. Rescanning is allowed only while stopped.
  Valid short tracks are padded; EOF drains
  queued PCM plus one silent half to flush the SAI FIFO, then stops.
- Output uses the green CN10 headphone jack; initial codec volume is 40.
  A solid error LED indicates failure; completion leaves it off.
- JPEG/PNG embedded artwork and matching UTF-8 `.lrc` lyrics are optional.
  JPEG sources up to 2048x2048 use thumbnails no larger than 512x512;
  PNG sources remain limited to 512x512. Encoded pictures are capped at 256 KiB.
  Unsupported, missing, oversized, or damaged visuals do not stop valid audio.
  Seeking, shuffle, repeat, and SD hot-swap recovery are outside this phase.

## Dependencies

The Git links pin SY-RTOS main at
`a61c10dda022111ca0de19565f933ebcf5cc0646` and STM32CubeF7 v1.17.4 at
`e5939c26775f313f376b68c80c2a212a795a2993`. From this checkout:

```powershell
git submodule update --init -- third_party\sy-rtos third_party\stm32cubef7
git submodule update --init -- third_party\lvgl
git -C third_party\stm32cubef7 submodule update --init -- `
  Drivers\STM32F7xx_HAL_Driver Drivers\CMSIS\Device\ST\STM32F7xx `
  Drivers\BSP\STM32746G-Discovery Drivers\BSP\Components\Common `
  Drivers\BSP\Components\wm8994 Drivers\BSP\Components\n25q128a `
  Drivers\BSP\Components\rk043fn48h
```

Do not recursively fetch unrelated Cube components or use `--remote` to float
the pins. If Git HTTPS fails, add `-c http.proxy=http://localhost:10808`
immediately after `git` in each command; no global proxy setting is needed.

Helix is a documented [fixed-storage/IAR port](third_party/helix/UPSTREAM.txt)
of `f4430799e70a4fff44513e71bd4459411802b819`. The separate
[WM8994 component port](third_party/wm8994-port/UPSTREAM.txt) corrects the
pinned header's 8-bit register-read declaration. SDK submodules stay untouched.

## Build and host checks

Open [the IAR workspace](iar/SY-RTOS-MP3Player.eww), select Debug, and build.
The installed toolchain reports IAR Arm 9.32.1; adjust the executable path if
your installation differs:

```powershell
& 'C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\IarBuild.exe' `
  '.\iar\SY-RTOS-MP3Player.ewp' -build Debug -log all
& .\tests\run-host.ps1 -Suite All -Configuration Debug
& .\tests\run-host.ps1 -Suite All -Configuration Release
```

Host checks require Windows MSVC x64 and x86 C tools, located with `vswhere`.
The runner uses C11, `/W4 /WX`, `/Od` or `/O2`, and a separate legacy x86
Helix reference. Suites are `Storage`, `Decoder`, `Dma`, `Player`, `Diagnostics`,
or `All`, plus the `Ui` suite and optional `-Case NAME` selector.
Application/test code retains `/W4 /WX`; unmodified LVGL is built separately
with its MSVC `/W3` profile. All sources are interpreted as UTF-8.
The x64 display-startup model additionally disables C4312 for intentional
32-bit MCU memory-address casts; the target remains warnings-as-errors.
The player scenarios include a real-Helix window/resync regression. SD
command-error checks exercise the actual disk bridge with pinned HAL/device
types, replacing only CPU/MMIO and external HAL/OS operations.
Original short MP3 fixtures are generated under `tests\.build\Debug`, including
`fixture-44100-2-0-1.mp3` and `fixture-48000-1-1-1.mp3`; they contain synthetic
test signals, not music or ten-minute acceptance media.

Builds do not flash, reset, or connect a debugger to the board.
For end-of-track freezes or black-screen resets, see the
[boot/UI UART diagnostics](docs/phase-two-player.md#diagnosing-a-freeze-or-black-screen-after-reset).
The QSPI font survives MCU Reset; firmware independently initializes SDRAM
and protects unused external-memory windows before allowing CPU access.

## Download and first board test

1. Prepare a FAT32 card with supported MP3s in the root or subfolders.
   See the Phase 2 guide for optional artwork/lyrics and QSPI font provisioning.
   Use your own or appropriately licensed media. The generated fixtures above
   are very short synthetic signals, not listening/long-run acceptance media.
2. Connect headphones or a powered audio input to the green CN10 output.
   Insert the prepared card before starting the application.
3. Connect a data-capable USB cable to the board's **ST-LINK connector CN14**,
   not the application USB connectors. In Windows Device Manager, find the
   ST-LINK Virtual COM Port and note its COM number.
4. Open [the IAR workspace](iar/SY-RTOS-MP3Player.eww) and build Debug.
   Reload the workspace if it was already open while project files changed.
   The [debug configuration](iar/SY-RTOS-MP3Player.ewd) selects ST-LINK, SWD,
   the STM32F746 flash loader, and download verification; mass erase is off.
5. Open that COM port in a serial terminal: **115200 baud, 8 data bits,
   no parity, 1 stop bit, no flow control**. Keep the terminal open before Go
   to capture the boot banner.
6. In IAR, choose **Download and Debug**, then **Go** after it stops at `main`.
   IAR programs the built [ELF image](iar/Debug/Exe/SY-RTOS-MP3Player.out)
   directly; do not drag the `.out` file onto the ST-LINK USB drive.
   Remove playback breakpoints: halting/stepping while DMA runs can deliberately
   cause a missed deadline and is not a normal-playback test.
7. Wait for the library scan, then tap a track. A "CJK font missing" banner
   means the external font asset must be programmed; English UI remains visible.

Illustrative console output; the counters depend on the actual file:

```text
[boot] SY-RTOS MP3 player uart=115200 8N1 no-FPU
[mp3] state=PLAYING fs=48000 decoded=... played=... dma=... underrun=0 sd_err=0 dec_err=0 ring_min=... refill_us=... copy_us=...
[fault] first=NONE/NONE:0 last=NONE/NONE:0 sd=0/0x0/0/0 audio=0x0/0x0 i2c=0/0x0 uart=NONE/0/0/0x0
```

- During a sufficiently long track, `decoded`, `played`, and `dma` should
  increase. `decoded` counts MPEG frames; `played` counts output sample frames.
  Check normal pitch/tempo and stereo output, with mono audible on both channels.
- Normal playback requires `underrun=0`, `sd_err=0`, `dec_err=0`, and no retained
  first/last fault. At EOF, expect `state=STOPPED` and the error LED off.
- Failures show `state=ERROR`, a solid LED, and typed first/last faults, for
  example `STORAGE/OPEN:4` for a missing file. Prepare failure cases before
  startup; do not hot-remove the card for your first test.
- `refill_us` is full release-to-ready latency, not just decoder time:
  target at most 18 ms at 48 kHz or about 19.59 ms at 44.1 kHz.
  Printed microseconds round down; use the retained raw cycle count for exact
  timing acceptance.
- Raw fields are `sd=stage/hal_error/os_error/abort_status`,
  `audio=error_flags/hal_error`, `i2c=status/error`, and
  `uart=last_fault/failure_count/hal_status/hal_error`.
  The `[fault]` line is printed every reporting period, even when all fields
  indicate success. `first=NONE/NONE:0` and `last=NONE/NONE:0` mean no playback
  fault is recorded. UART failures are separate retained console history.

If the terminal is blank, first check CN14, the correct COM port, terminal
settings, and that IAR is running rather than stopped at `main`. Modified
boards may need their default VCP routing restored. An early startup failure
can light the LED before UART becomes available; inspect the retained board
startup error in the debugger, without invoking functions.

## Diagnostics and acceptance

`player_get_diagnostics()` is task-only. When the CPU is halted, inspect the
module-static state instead of invoking RTOS APIs from a stopped ISR.
Snapshots retain first/last typed errors, raw source detail, progress/counters,
ring low-water mark, `max_refill_cycles`, and `max_copy_cycles`.
Metadata, storage, decode, hardware, and deadline failures remain distinct.

USART1 uses PA9/PB7 and reports approximately once per second from priority 2.
Audio/reader tasks and IRQs never print. This is a single-writer console, not a
general thread-safe logger. UART errors remain sticky and are retried only on
later reports; they do not stop healthy playback. Polling calls reject ISR
context and all interrupt masks, preserving the HAL timeout's tick source.
Unexpected DLib termination latches board fault code 7 instead of executing
a debugger-dependent semihost trap.

I-Cache is enabled; D-Cache and FPU are disabled. The target uses internal
DTCM/SRAM only, fixed decoder storage, a 32 KiB compressed ring, and two
1,152-frame PCM halves. DMA storage is 13,312 bytes in dedicated SRAM2.
Four application stacks plus idle now total 80 KiB (16 KiB each); MSP remains
a separate 4 KiB allocation. LCD/metadata resources use non-cacheable SDRAM;
LVGL uses a fixed 4 MiB pool rather than the C heap. Fonts are read from QSPI.
IAR stack analysis is enabled using [explicit roots/callback sets](iar/stack_usage.suc).
Update those controls when changing peripheral modes or callbacks. Static C
chains are not measured PSP/interrupt headroom or an exception-nesting proof.
IAR 9.32 cannot fully analyze LVGL's dynamic callbacks and recursive rendering.
Known object/class recursion is bounded in the control file; analyzer limitations
remain visible remarks, not a complete GUI stack proof. The LVGL-only compiler
compatibility categories are also visible remarks. Application, kernel, and
driver warnings remain errors.
Host fakes do not emulate Cortex-M exceptions, peripheral timing, or acoustics.

Follow-up validation retained after user acceptance (not yet completed):

The [follow-up board guide](docs/phase-one-validation.md) supplies original
negative/EOF fixtures, exact UART-log/profile/PCM/stack checks and safe
user-operated debugger steps. The new diagnostics retain UART request/
remaining/elapsed/ISR failure context and raw timing/profile observations.
Their presence is not a UART fix or a completed physical acceptance run.
The Phase 1 checker/paint guide targets the old three-task image and its stack
sizes; use the separate Phase 2 guide for the current image.

- At least ten continuous minutes each of 48 kHz stereo CBR and 44.1 kHz mono
  VBR, plus short complementary rate/channel checks using lawful test media.
- Correct pitch/tempo, mono on both outputs, zero unexpected errors/underruns,
  and full release-to-ready latency at or below 75% of a half period
  (18 ms at 48 kHz; approximately 19.59 ms at 44.1 kHz).
- Real task/interrupt stack-margin evidence, clean EOF, and separately labeled
  absent-card/file, malformed/truncated/unsupported-media, and I/O/DMA failures.

No physical acceptance run has been performed by the assistant.

## Licensing

Retain all dependency notices. Helix's core uses the included RPSL/RCSL terms,
not an outer wrapper's Apache license. Review combined-work/source/deployment
obligations before distributing or deploying firmware. No overall application
or kernel license is selected here.
