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
  `.flac` files plus UTF-8 `.m3u`/`.m3u8` playlists recursively, including
  Unicode long filenames. The bounded library holds 256 tracks, 16 directory
  levels, paths shorter than 1,024 UTF-8 bytes, and up to 32 playlists (1,024
  total playlist track entries, supporting UTF-8 BOM, `#EXTM3U`/`#EXTINF`
  comments, and relative/`../`/root/drive paths); incomplete scans are visible.
- Supported audio formats (pure C11 integer/fixed-point, zero dynamic heap, no
  FPU):
  - **MP3**: MPEG-1 (`32`/`44.1`/`48 kHz`), MPEG-2 (`16`/`22.05`/`24 kHz`), and
    MPEG-2.5 (`8`/`11.025`/`12 kHz`) Layer III (mono/stereo, CBR/VBR) with
    Xing/VBRI/CBR seek support.
  - **WAV**: 16-bit PCM (`8–48 kHz`, mono/stereo, seekable with `2x`/`4x`
    upsampling for sub-`32 kHz` rates) plus extended RIFF/WAVE (`44.1`/`48 kHz`
    8/24/32-bit PCM, `WAVE_FORMAT_EXTENSIBLE`, G.711 A-law/μ-law, and
    Microsoft IMA ADPCM).
  - **AIFF / AIFC**: `44.1`/`48 kHz` mono/stereo 8/16/24/32-bit PCM (`NONE`
    big-endian, `sowt` little-endian) and G.711 A-law/μ-law, with embedded
    `ID3 `/`id3 ` metadata/artwork support.
  - **FLAC**: RFC 9639 integer-only subset (`44.1`/`48 kHz`, mono/stereo,
    8/16/24-bit, block size up to `4,608` samples, CRC-8/CRC-16 verified) with
    embedded `PICTURE` cover art support.
  Output is 16-bit stereo at `32`/`44.1`/`48 kHz`; mid-stream rate changes
  remain rejected.
- Leading ID3v2.3/v2.4 artwork is validated and skipped by seeking, not buffered;
  `TIT2` (Title), `TPE1` (Artist), and `TALB` (Album) text frames (`ISO-8859-1`,
  `UTF-16` BOM, `UTF-16BE`, `UTF-8`) populate `Now playing` (`Title` and
  `Artist · Album`, falling back to filename and parent folder when absent).
  A trailing ID3v1 tag is accepted and excluded from CBR byte-seek bounds.
- `Music library` provides four top tabs — `All` (flat sorted tracks), `Folders`
  (zero-I/O hierarchical directory tree with `Up` navigation), `Lists` (`.m3u` /
  `.m3u8` playlists), and `Favs` (up to 208 favorited tracks keyed by 64-bit
  FNV-1a case-folded path hash) — backed by a 12-slot recycled inertial scroller
  (`LV_OBJ_FLAG_SCROLL_MOMENTUM`), a right-edge `# / A..Z` quick-jump rail, a
  format filter (`All`/`FLAC`/`MP3`/`WAV`/`AIFF`), one-tap `Fav`/`Fav*`
  buttons (plus 600 ms long-press row favorite), and a `Fav`/`Fav *` header
  toggle on `Now playing`. Starting a track from any tab snapshots that context
  (`All`, folder, playlist, or favorites) as the active playback queue for
  `Prev`, `Next`, `Seq` sequential, `All` repeat-all, `One` repeat-one, and
  `Shuf` non-repeating Fisher-Yates shuffle.
- Non-volatile hybrid persistence (`4 KiB` word-aligned `BKPSRAM` at `0x40024000`
  for `5 s` live playback checkpoints across MCU resets plus wear-leveled JEDEC
  QSPI subsectors at `0x00FFE000` and `0x00FFF000` committed on Favorite toggle,
  track change, `PlayMode` change, `Pause`, and `Stop`) restores volume, playback
  mode, favorites, and active queue on boot. When the saved track is present on
  the card, boot pre-loads it onto `Now playing` (`Stopped` at the saved
  `MM:SS / MM:SS` timestamp, seeking before unmuting WM8994 when `Play` is
  tapped; `Stop` resets the saved position to `00:00`, while fresh boot or a
  changed card opens `Music library`). Touch controls on `Now playing` provide
  volume `0-100`, a one-tap `Mute`/`Muted` toggle, an interactive touch seek bar
  (`MM:SS` elapsed / `MM:SS` total from `Xing`/`Info`/`VBRI`/CBR or RIFF headers
  with drag preview and in-place release seek), radial cover progress arc,
  LVGL-rotated fallback vinyl, album-tinted ambient backdrop with cover
  cross-fade, gesture navigation (upper-deck horizontal swipe Next/Prev,
  vertical swipe curtain cycling/collapse, and right-edge vertical volume drag
  with LTDC Layer 1 HUD strip and toast pills), and three mutually exclusive
  upper-deck curtains:
  - `Vis`: tap to cycle 4 fixed-point modes — 12-band peak-hold `Bars`,
    `Mirror` spectrum, 64-point `Scope` oscilloscope, and dual ballistic
    `VU` needle meters.
  - `Audio`: WM8994 5-band hardware EQ (`Flat`/`Bass`/`Vocal`/`Rock`/`Custom`)
    with toggleable band-step buttons and draggable monotone cubic Hermite `Curve` editor,
    radial volume/balance arcs, sleep timer, and `HP`/`Spk`/`Both` routing.
  - `Lyrics`: 3-line highlighted `.lrc` view with tap-to-seek and sync nudge.
  Tapping the `96×96` cover on `Now playing` — or enabling `"Sleep: Amb"` for
  30 s idle auto-entry while playing — opens full-screen **Ambient Desk Mode**
  (`480×272`, hiding the header) with a stretched ambient backdrop, `200×200`
  cover (or lazily allocated `180×180` spinning vinyl in `LV_MEM`, freed before
  any artwork decode) + `208×208` progress ring, oversized title/artist, codec
  pill, synced current/next lyrics, a full-width `3 px` bottom progress bar,
  swipe Next/Prev/Up-to-exit, and a `3000 ms` auto-hiding `Prev / Play-Pause /
  Next / Exit` overlay on tap. EQ preset/custom bands, balance, output route,
  and LCD auto-sleep mode (`60s` default, `30s`, `Off`, or `Amb`) persist in
  `PersistRecord` alongside volume and favorites.
- The onboard blue User push-button (`PI11`) provides eyes-free playback and
  screen control: a short press toggles `Play`/`Pause`/`Resume` (including pocket
  control while the screen backlight is off), a double press advances to `Next`,
  and a long press (`>= 600 ms`) toggles the `PK3` LCD backlight on/off. Auto-sleep
  uses a `300 ms` LTDC Layer 0 alpha dim-out (`255 -> 48`) before turning off the
  backlight (`180 ms` fade-in on wake); touching mid-dim cancels sleep, and
  waking from sleep swallows that touch through finger release so waking never
  triggers an unintended UI click or slider jump.
- Two additional `Music library` header actions open `Stats` and `USB`:
  `Stats` displays live `4 Hz` codec/sample-rate, `refill` latency (`µs`),
  `ring` low-water bytes, underruns, `SD`/`QSPI`/`I2C`/`UART`/fault counters,
  live graphics telemetry (`GFX: avg/max ms | DMA2D | VSYNC`), and all six stack
  high-water marks (`audio`, `reader`, `status`, `ui`, `idle`, `msp`) on screen
  alongside `"Sleep: 60s/30s/Off/Amb"` and instant `"Off"` controls.
  `USB` (available while stopped or in error state) exposes the microSD card on
  `CN13` (`USB_OTG_FS` `PA11`/`PA12`, `vbus_sensing_enable = DISABLE` so `PA9`
  `USART1_TX` ST-LINK VCP stays live) as a standard USB 2.0 Mass Storage Device
  (`BOT` + Transparent SCSI) serviced by `player_reader_task`, while keeping
  FatFs strictly read-only (`_FS_READONLY = 1`); tapping `Exit USB` stops `OTG_FS`
  and automatically rescans the library and playlists.
  Rescanning is allowed while stopped or in
  an error state: pressing **Rescan** unmounts FatFs and resets the SDMMC/DMA
  driver (`sd_diskio_reset()`), recovering cleanly from an absent card, microSD
  hot-swap while stopped, or prior SD read faults into `LIBRARY_READY`.
  Valid short tracks are padded; EOF drains
  queued PCM plus one silent half to flush the SAI FIFO, then stops or advances
  according to the active playback mode.
- Output defaults to the green CN10 headphone jack (`HP`, switchable live to
  `Spk` CN11 or `Both`); initial codec volume is 40.
  A solid error LED indicates failure; completion leaves it off.
- JPEG/PNG embedded artwork and synchronized UTF-8 `.lrc` lyrics (from a matching
  sidecar `.lrc` file or embedded ID3v2 `USLT` / RIFF `ID3 ` fallback) are optional.
  JPEG sources up to 2048x2048 and PNG sources up to 672x672 retain thumbnails
  no larger than 512x512; image format is detected from payload magic bytes
  across common `image/jpeg`, `image/jpg`, and `image/png` APIC tags.
  Encoded pictures are capped at 1,280 KiB (`1.25 MiB`).
  Unsupported, missing, oversized, or damaged visuals do not stop valid audio.
  Removing the card during active playback still fails fast to `ERROR` until
  a stopped **Rescan**.

## Dependencies

The Git links pin SY-RTOS (`main`) at
`18c438b00810628ab39be9a121c411a6d5e16328` and STM32CubeF7 v1.17.4 at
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

### Standalone flashing safety

The [standalone flash script](.vscode/flash.ps1), used by the existing
`Build + Flash + Reset` VS Code task, now refuses by default before building
or accessing ST-LINK. A standalone image can overwrite a future SE/SBSFU
boot chain; this guard does not guess whether the board is provisioned.
An intentional standalone conversion requires `-AllowStandaloneConversion`
and PowerShell's high-impact confirmation. Preview it without building,
connecting, programming, or resetting:

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .vscode\flash.ps1 `
  -AllowStandaloneConversion -WhatIf
```

Only remove `-WhatIf` after separately authorizing that board operation.
Build-only commands above are unchanged. Test the guard without a board:

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\standalone_flash_test.ps1
```

## Signed UART updates (host & IAR complete; hardware provisioning awaits authorization)

The [SBSFU design](docs/superpowers/specs/2026-12-17-sbsfu-signed-uart-update-design.md),
[implementation record](docs/superpowers/plans/2026-12-17-sbsfu-signed-uart-update.md),
and [usage guide](docs/sbsfu-uart-update.md) implement ST X-CUBE-SBSFU 2.9.0
(`SECBOOT_ECCDSA_WITHOUT_ENCRYPT_SHA256`, `SFU_CLEAR_IMAGE`, `SFU_NO_SWAP`,
`--fpu=None`) with UART/Ymodem reception, external QSPI staging, a persistent
anti-downgrade floor journal, and a relocated `Secure` player configuration
(`VTOR = 0x08040400`).

Import the authorized official X-CUBE-SBSFU 2.9.0 ZIP locally, generate a
git-ignored development key, and build/sign a verified bundle:

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\sbsfu\import-package.ps1 `
  -ArchivePath "$env:USERPROFILE\Downloads\Compressed\x-cube-sbsfu-v2-9-0.zip"
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\sbsfu\generate-dev-key.ps1
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\sbsfu\build-secure.ps1 `
  -KeyPath .local\sbsfu-keys\dev_ecdsa_p256.pem -Version 1 -InitialFloor 1
```

Run the boot, package, guard, and end-to-end signing/negative-image checks
without touching the board:

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Boot
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\sbsfu_package_test.ps1
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\standalone_flash_test.ps1
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\sbsfu_tooling_test.ps1
```

Initial SWD provisioning (`tools\sbsfu\provision-secure.ps1`) fails closed by
default, requires `-ConfirmProvision`, performs read-only `RDP=L0`/`IWDG_SW`
preflight, and has not been run on hardware yet. Do not commit private keys or
use ST's sample `ECCKEY1.txt` as a trust anchor.

## Download and first board test

These instructions are for standalone `Debug` only. Do not use IAR's direct
application download on an SBSFU-provisioned target. Secure provisioning and
UART update artifacts are not implemented yet; see the
[SBSFU preparation plan](docs/superpowers/plans/2026-12-17-sbsfu-signed-uart-update.md).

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
[boot] SY-RTOS MP3 player uart=115200 8N1 no-FPU fw=UI-VISUALS-TRACE7
[mp3] state=PLAYING fs=48000 ch=2 br=128000/160000 decoded=... played=... dma=... underrun=0 sd_err=0 dec_err=0 ring_min=... refill_us=... copy_us=... clk=216000000 refill_cycles=... copy_cycles=...
[fault] first=NONE/NONE:0 last=NONE/NONE:0 sd=0/0x0/0/0 audio=0x0/0x0 i2c=0/0x0 uart=NONE/0/0/0x0 uart_tx=0/0/0/0x0 uart_max_ms=...
[ui] gen=1 pending=0 completed=0 frames=... fault=0 font=0 image=0 assert=-:0 fatal_uart_err=0 lib_status=1 lib_tracks=... lib_err=0 display=3/0 touch_err=0 touch_id=0x51 qspi=0 bus=0/0/0/0x0/0 bus_isr=0x0 bus_abort=0 bus_reset=0/0
[stack] audio=512/16384 reader=2048/16384 status=1536/16384 ui=6144/16384 idle=256/16384 msp=768/4096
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
Audio/reader tasks and IRQs never print. Pre-scheduler boot banners use bounded
polling; after `os_init()`, `console_enable_task_tx()` switches `USART1` to
full-duplex interrupt TX/RX (`USART1_IRQn` priority 7) serialized by an OS mutex
and event flags so UART output yields CPU time to the LVGL UI task while
incoming RX bytes are captured in a 256-byte ISR ring buffer. Between periodic
1 s status snapshots, `status_report_task` wakes immediately on RX activity to
execute line-based control commands (`ping`, `help`, `status`, `tracks`,
`playlists`, `play`, `pause`, `resume`, `stop`, `seek`, `vol`, `mute`, `eq`,
`route`, `rescan`, `screen`, `usb`), replying with `[cmd] ok ...` / `[cmd] err ...`
lines without adding an extra RTOS task. Use `tools\uart_test.py` (`monitor`,
`send`, or `smoke`) on the PC to drive the board over UART RX while monitoring
UART TX telemetry simultaneously. Fatal UI
assertions invoke `console_enter_emergency()` to disable `USART1_IRQn` and
`RXNEIE`, abort
any in-flight transfer without deadlocking on the mutex, and transmit
`[ui-fatal]` via polling. UART errors remain sticky (`NONE`, `INIT`, `NOT_READY`,
`ARGUMENT`, `CONTEXT`, `TRANSMIT`, `OS`) and do not stop healthy playback.
Unexpected DLib termination latches board fault code 7 instead of executing
a debugger-dependent semihost trap.

I-Cache and Cortex-M7 D-Cache are enabled; FPU remains disabled (`FPU = None`)
and the C heap remains zero. A 7-region ARMv7-M MPU policy enforces DMA and
display coherency before D-Cache activation:
- Regions `0..2`: `0x60000000` (`512 MB`), `0x80000000` (`512 MB`), and
  `0xC0000000` (`256 MB`) No Access + XN guards against speculative external reads.
- Region `3`: `0x2004C000` (`16 KB` SRAM2 `.dma`) Full Access, Non-Cacheable
  (`TEX=1, C=0, B=0, S=1`, XN) for `audio_out` PCM halves and `sd_diskio` bounce.
- Region `4`: `0xC0000000` (`8 MB` SDRAM) Full Access, Write-Back Write-Allocate
  (`TEX=1, C=1, B=1, S=0`, XN) for the fixed `4,352 KiB` LVGL pool (`0xC0080000..0xC04BFFFF`) and
  `.sdram` metadata/library/draw storage (`0xC04C0000..0xC07FFFFF`), including
  the 32-byte-aligned LTDC Layer 1 HUD overlay buffer (`480×36` RGB565,
  `33.75 KiB`, flushed via `display_dcache_clean_range()` before
  `display_hud_show()`).
- Region `5`: `0xC0000000` (`512 KB`) Full Access, Non-Cacheable
  (`TEX=1, C=0, B=0, S=1`, XN), enabled before Region 4 to override
  `0xC0000000..0xC007FFFF` for the LTDC double RGB565 framebuffers (`FB0`/`FB1`,
  `510 KiB` + `2 KiB` spare, with VSync shadow-register swap, optional
  `DISPLAY_RENDER_MODE_DIRECT=1`, and DMA2D hardware fill/blit draw-unit
  acceleration).
- Region `6`: `0x90000000` (`16 MB` QSPI) Read-Only, Write-Through Cacheable
  (`TEX=0, C=1, B=0, S=0`, XN) for the memory-mapped CJK font asset
  (`0x00000000..0x007BD773`), with the top `8 KiB` (`0x00FFE000..0x00FFFFFF`)
  reserved for the wear-leveled JEDEC persistence journal (`MPU_REGION_NUMBER6`
  is temporarily disabled outside `lv_timer_handler()` during indirect journal I/O).

Four application stacks (`audio`, `reader`, `status`, `ui`) plus `idle` total
80 KiB (16 KiB each), painted with `0xA5A5A5A5` at task creation and inspected
through `SY-RTOS` `os_stack_count()` / `os_stack_usage()`. `MSP` (`CSTACK`,
4 KiB) is painted at `board_init()` entry up to `(MSP & ~3) - 64` and reported
alongside task high-water marks in `[stack]` once per second.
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
user-operated debugger steps. `tools\phase1_check.py` remains untouched for
historical three-task Phase 1 artifacts; validate current firmware captures,
5x16 KiB + 4 KiB `.map` layouts, and raw stack dumps with `tools\phase2_check.py`:

```powershell
python .\tools\phase2_check.py run <capture.log> --rate 44100 --seconds 600
python .\tools\phase2_check.py stack-layout .\iar\Debug\List\SY-RTOS-MP3Player.map --msp <boot_msp>
python .\tools\phase2_check.py stack <raw_stack.bin> --allocation 16384 --preserved 64
```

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
