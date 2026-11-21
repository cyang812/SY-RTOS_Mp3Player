# SY-RTOS MP3 player

A STM32F746G-DISCO demonstration of the educational
[SY-RTOS](https://github.com/cyang812/SY-RTOS) kernel, using native kernel APIs,
IAR, fixed-point Helix, and no FPU.

**Status:** the complete playback pipeline builds and passes host checks.
Physical playback, timing/stack measurements, and user acceptance remain open.
See the [design](docs/superpowers/specs/2026-11-20-sy-rtos-mp3-player-design.md)
and [execution evidence](docs/superpowers/plans/2026-11-20-sd-mp3-playback.md).

```text
SDMMC1 DMA -> FatFs reader -> compressed ring -> Helix -> SAI2 DMA -> WM8994
              reader task, priority 1          audio task, priority 0
```

## Media and behavior

- One FAT32 partition, read-only, with `demo.mp3` in the card root; 8.3 names.
- MPEG-1 Layer III, standard bitrate headers, 44.1/48 kHz, mono/stereo, CBR/VBR.
  Output is 16-bit stereo; mono is duplicated. No resampling or rate changes.
- Leading ID3v2.3/v2.4 artwork is validated and skipped by seeking, not buffered.
  A trailing ID3v1 tag is accepted.
- Playback starts automatically. Valid short tracks are padded; EOF drains
  queued PCM plus one silent half to flush the SAI FIFO, then stops.
- Output uses the green CN10 headphone jack; initial codec volume is 40.
  A solid error LED indicates failure; completion leaves it off.
- No GUI, playback controls, playlists, artwork rendering, or LRC display yet.

## Dependencies

The Git links pin SY-RTOS main at
`a61c10dda022111ca0de19565f933ebcf5cc0646` and STM32CubeF7 v1.17.4 at
`e5939c26775f313f376b68c80c2a212a795a2993`. From this checkout:

```powershell
git submodule update --init -- third_party\sy-rtos third_party\stm32cubef7
git -C third_party\stm32cubef7 submodule update --init -- `
  Drivers\STM32F7xx_HAL_Driver Drivers\CMSIS\Device\ST\STM32F7xx `
  Drivers\BSP\STM32746G-Discovery Drivers\BSP\Components\Common `
  Drivers\BSP\Components\wm8994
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
Helix reference. Suites are `Storage`, `Decoder`, `Dma`, `Player`, or `All`.
The 15 player scenarios include a real-Helix window/resync regression. SD
command-error checks exercise the actual disk bridge with pinned HAL/device
types, replacing only CPU/MMIO and external HAL/OS operations.
Original short MP3 fixtures are generated under `tests\.build\Debug`, including
`fixture-44100-2-0-1.mp3` and `fixture-48000-1-1-1.mp3`; they contain synthetic
test signals, not music or ten-minute acceptance media.

Builds do not flash, reset, or connect a debugger to the board.

## Diagnostics and acceptance

`player_get_diagnostics()` is task-only. When the CPU is halted, inspect the
module-static state instead of invoking RTOS APIs from a stopped ISR.
Snapshots retain first/last typed errors, raw source detail, progress/counters,
ring low-water mark, `max_refill_cycles`, and `max_copy_cycles`.
Metadata, storage, decode, hardware, and deadline failures remain distinct.

I-Cache is enabled; D-Cache and FPU are disabled. The target uses internal
DTCM/SRAM only, fixed decoder storage, a 32 KiB compressed ring, and two
1,152-frame PCM halves. DMA storage is 13,312 bytes in dedicated SRAM2.
IAR stack analysis is enabled using [explicit roots/callback sets](iar/stack_usage.suc).
Update those controls when changing peripheral modes or callbacks. Static C
chains are not measured PSP/interrupt headroom or an exception-nesting proof.
Host fakes do not emulate Cortex-M exceptions, peripheral timing, or acoustics.

User-owned board acceptance still requires:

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
