# Phase 2 player setup and validation

The software adds a usable STM32F746G-DISCO touch player. Software tests and
target builds do not replace listening, touch, timing, and runtime-stack checks.
The assistant does not connect COM/ST-LINK, program flash/QSPI, reset the board,
or operate the SD card.

**Status: provisional working checkpoint accepted by the user on 2026-11-22.**
Reset recovery was confirmed with TRACE4, and the user accepted TRACE5 as
basically working before further refinements. This does not close the
extended timing, runtime-stack, and profile acceptance checks below.
The user reported several hours of stable playback on 2026-11-23. Follow-up
software checks cover larger JPEG thumbnails. On 2026-11-24 the user confirmed
that embedded artwork and Chinese text display correctly on the board after
the firmware update and separate QSPI font programming.

## Experience

- Boot scans a read-only FAT32 card for `.mp3` and `.wav` tracks plus UTF-8
  `.m3u`/`.m3u8` playlists (case-insensitive extensions; up to 32 playlists and
  1,024 playlist track entries, supporting UTF-8 BOM, `#EXTM3U`/`#EXTINF`
  comments, and relative/`./`/`../`/root/`0:/` paths).
- Supported audio streams include MPEG-1 (`32`/`44.1`/`48 kHz`), MPEG-2
  (`16`/`22.05`/`24 kHz`), and MPEG-2.5 (`8`/`11.025`/`12 kHz`) Layer III MP3
  plus uncompressed 16-bit PCM `.wav` (`8–48 kHz` mono/stereo, RIFF `LIST/INFO`
  and embedded `ID3 ` metadata), rendered as 16-bit stereo at `32`/`44.1`/`48 kHz`.
- `Music library` provides five top tabs (`All`, `Formats`, `Folders`, `Lists`,
  `Favs`), a bottom `Fmt: <All|FLAC|M4A|MP3|WAV|APE|AIFF>` dock filter (filtering
  tracks, subfolders, and playlists across `All`/`Folders`/`Lists`/`Favs` and
  persisting across reboots), plus a bottom `Up` button for stepping out of
  format categories, subfolders, or opened playlists. Track rows show the
  filename, format badge, and `Fav`/`Fav*` button using a recycled 12-slot
  inertial list window with right-edge A–Z quick-jump rail.
- Starting a track from `All`, a folder, a playlist, or `Favs` snapshots that
  context as the active playback queue (`uint16_t` library indices). `Prev`,
  `Next`, and EOF transitions (`Seq`, `All`, `One`, `Shuf`) iterate within that
  active queue, and unfavoriting tracks while playing from `Favs` keeps current
  audio playing cleanly while clamping or disabling `Prev`/`Next` if the queue empties.
- Tap a track to open Now Playing. Pause/Resume preserves the buffered decoder
  session. Touch controls provide `Prev`, `Play`/`Pause`/`Resume`, `Next`,
  `Stop`, playback mode (`Seq`, `All`, `One`, `Shuf`), interactive touch seeking
  (`MM:SS / MM:SS` from `Xing`/`Info`/`VBRI`/CBR or RIFF duration with live drag
  preview and single in-place seek on release), volume `0-100`, a `Mute`/`Muted`
  toggle, a `Fav`/`Fav *` header toggle, and three mutually exclusive upper-deck
  curtains (`Vis` 12-band fixed-point Q14 Goertzel spectrum + L/R VU meters,
  `Audio` WM8994 5-band hardware EQ `Flat`/`Bass`/`Vocal`/`Rock` + `HP`/`Spk`/`Both`
  output routing, and `Lyrics` 3-line highlighted `.lrc` curtain). EQ preset,
  output route, and LCD auto-sleep timeout (`60s` default, `30s`, or `Off`)
  persist in `PersistRecord` alongside volume, playback mode, and favorites.
- Onboard User button (`PI11`) gestures support tactile eyes-free operation:
  short press toggles `Play`/`Pause`/`Resume` (working even while the backlight
  is off), double press advances to `Next`, and long press (`>= 600 ms`) toggles
  the `PK3` LCD backlight on/off. Idle touch auto-sleep turns off `PK3` while
  keeping LTDC scanout and FT5336 touch polling active; waking by touch consumes
  the wake gesture through finger release so underlying buttons or sliders are
  never accidentally triggered.
- From the `Music library` header, `Stats` opens a live `4 Hz` diagnostics screen
  reporting codec/sample-rate, `refill` latency (`µs`), `ring` low-water bytes,
  `SD`/`QSPI`/`I2C`/`UART`/fault health, and all six painted stack high-water
  marks (`audio`, `reader`, `status`, `ui`, `idle`, `msp`), plus `"Sleep: 60s/30s/Off"`
  and instant `"Off"` backlight controls. While playback is stopped (or in error
  state), `USB` enters USB 2.0 Mass Storage card reader mode on `CN13` (`USB_OTG_FS`
  `PA11`/`PA12` only with `vbus_sensing_enable = DISABLE`, leaving `PA9` `USART1_TX`
  ST-LINK VCP uninterrupted, and servicing raw `sd_diskio` `READ_10`/`WRITE_10`
  sectors exclusively on `player_reader_task` while FatFs stays `_FS_READONLY = 1`);
  tapping `Exit USB` / `Exit USB & Rescan` stops USB and automatically rescans
  the card back into `Music library`.
- Favorites (up to 208 tracks by 64-bit FNV-1a case-folded path hash), volume,
  playback mode, active queue identity, and last-played track/position persist
  across MCU resets (`4 KiB` word-aligned `BKPSRAM` at `0x40024000`, updated
  every `5 s` of playback) and full USB power-off (ping-pong `4 KiB` JEDEC QSPI
  subsectors at `0x00FFE000` and `0x00FFF000`, committed outside
  `lv_timer_handler()` on Favorite toggle, track switch, `PlayMode` change,
  `Pause`, or `Stop`). On boot, if the last-played track resolves in the library,
  `Now playing` opens pre-loaded (`Stopped` at the saved `MM:SS / MM:SS`
  timestamp, scrubbable before playback) so tapping `Play` seeks before unmuting
  WM8994; `Stop` resets the saved position to `00:00`.
- Touch release preserves the last valid pointer position, so lifting a finger
  after adjusting volume or seeking does not snap the slider to zero.
  The user confirmed this fix on the board on 2026-11-23.
- EOF behavior follows the active mode within the active queue: `Seq` advances
  in queue order and stops after the last entry, `All` wraps at both ends, `One`
  replays the current track on natural EOF (while manual `Prev`/`Next` still
  steps to neighboring queue entries), and `Shuf` plays non-repeating
  Fisher-Yates cycles across `0..active_queue_count - 1`. A playback error
  remains visible; bad tracks are not silently skipped.
- Rescan requires stopped/error state. No card hot-swap recovery during active
  playback is claimed.
- Unsupported audio profiles (such as Layer I/II MP3, ADPCM/float WAV, or
  changing the sample rate inside one stream) remain explicitly rejected.

The library has explicit limits: 1,024 tracks (packed into a 252 KiB UTF-8 path
pool inside `.sdram`), 16 open directory levels, and 1,023 UTF-8 path bytes plus
NUL. A limit or filesystem error is displayed as an incomplete scan, not a
successful complete library.

## Bilingual fonts

The pinned source is Noto Sans CJK SC Regular, revision
`f8d157532fbfaeda587e826d4cd5b21a49186f7c`. The offline renderer is
`lv_font_conv@1.5.3`; no FreeType/vector font engine runs on the MCU.
See [font provenance](../../third_party/fonts/UPSTREAM.txt) and
[font configuration](../../config/fonts.json).

The generated SY player CJK 24 asset contains 28,072 glyphs at nominal
24 px / 4 bpp. Its actual line height is 46 and baseline is 14; the screens
accommodate those metrics. It includes Latin, common Han/Extension A,
Chinese punctuation and full-width forms available in the source font.
It does not promise every Unicode character. Unavailable characters use a
visible question-mark glyph. The font covers text display, not menu-language
selection or Chinese keyboard input.

UI text is UTF-8. The pinned FatFs Unicode LFN interface is UTF-16; the
filesystem owner performs checked conversions, including surrogate pairs.
Malformed encodings and truncated paths are not silently accepted.

### Chinese text appears as rectangles

If the Library status says **CJK font missing**, the player is using its
Latin-only fallback because the external font asset is absent, invalid, or
unavailable. This is different from an unsupported character in a loaded
font, which uses the visible question-mark glyph.

An ordinary IAR application download does not install the CJK asset.
Program and verify the generated `tools\fonts\.build\cjk24.bin` separately
using the QSPI steps below. No font regeneration is needed when the verified
asset already covers the filenames. If the banner remains after verified
programming, retain the boot and UI UART reports to distinguish QSPI
initialization/mapping from font-header or payload validation failures.

### Generate the asset

Use installed Node.js and npm:

```powershell
Set-Location .\tools\fonts
npm ci --ignore-scripts --no-audit --no-fund
npm run build
```

The script downloads the exact pinned source and OFL notice, verifies its Git
blob hash, rasterizes the selected repertoire, checks required Latin/Chinese
glyphs, and produces `.build\cjk24.bin` with adjacent `cjk24.json`.
For this environment's optional proxy, set `HTTPS_PROXY=http://localhost:10808`
only in that process; do not change global Git/network settings.

The current asset is 8,115,924 bytes, SHA256
`87ae4fefc8bae1eb88d888c7eb5600dac0b769f39bed6e0dbbbf0f3e2deb42f4`.
Both the packager and the firmware's font-memory interface limit fonts to
the first 8 MiB of QSPI (`0x00000000..0x007FFFFF`, memory-mapped at
`0x90000000..0x907FFFFF`). The existing asset fits without regeneration.
Offsets `0x00800000..0x009FFFFF` are reserved for the planned SBSFU candidate
and update/version metadata; the settings journal remains at
`0x00FFE000..0x00FFFFFF`. These bounds do not change the 16 MiB MPU mapping
or expose update storage through the display's journal-only write API.
Redistribute its JSON copyright report and the
[SIL Open Font License](../../third_party/fonts/LICENSE) alongside the binary.
The source font is cached under the ignored `.build` directory.

### User-operated QSPI programming

The baseline is the board's 16 MiB Micron QSPI flash, N25Q128A or compatible
MT25QL128. The user's MB1191 C01 board has MT25QL128 and was successfully
programmed with the `N25Q128A_STM32F746G-DISCO` external loader.
Check the actual flash part before choosing a loader; W25Q128 variants need
their matching Winbond loader and firmware configuration.

1. Stop normal playback/debugging and coordinate exclusive ST-LINK ownership.
2. In STM32CubeProgrammer, select SWD and the matching STM32F746G-DISCO
   N25Q128A external loader supplied by that installation.
3. Program `cjk24.bin` at **0x90000000**, then verify the programmed bytes.
   This is an explicit user action, not part of normal builds.
   Limit any erase to the font partition; never mass-erase QSPI or erase the
   reserved update area or settings journal as part of font programming.
4. Download the normal IAR `.out` to internal flash and start it. Internal
   firmware and font QSPI data are separate; do not assume IAR's internal-flash
   loader programs this asset.

Firmware verifies the font header, payload CRC, sorted Unicode records,
geometry, and every glyph's byte range before use. An absent/corrupt asset or
QSPI initialization failure leaves an explicit CJK warning and Latin boot/UI
font rather than pretending Chinese rendering succeeded.

## Track visuals

The filesystem owner reads metadata before streaming starts. The GUI never
performs FatFs reads while rendering a glyph or artwork.

- Embedded ID3v2.3/v2.4 APIC JPEG/PNG pictures are considered, preferring a
  supported front cover, with format detected from payload magic bytes across
  common `image/jpeg`, `image/jpg`, and `image/png` MIME strings (plus ID3v2.4
  Data Length Indicator frames). Maximum encoded picture size is 1,280 KiB
  (`1.25 MiB`) and maximum source dimensions are 2048x2048 for JPEG and 672x672
  for PNG.
  JPEG is baseline 8-bit; progressive JPEG is unavailable.
  Larger JPEGs and PNGs (>512 px) are sampled at power-of-two intervals,
  retaining an image no larger than 512x512. Odd final rows/columns are retained when sampled, and the resulting
  dimensions determine the fit into the 96x96 cover area.
  The pinned decoder remains unchanged with its native scaling disabled;
  this bounds image memory, not JPEG decoding time.
  The pinned JPEG decoder expects conventional luminance/chroma Huffman tables.
  PNG depth above 8 bits is unavailable. Unsynchronized/extended/grouped/
  compressed/encrypted tag-frame variants can make artwork unavailable while
  normal audio-tag skipping remains governed by the playback reader.
- ID3v2.3/v2.4 `TIT2`, `TPE1`, and `TALB` text frames (`ISO-8859-1`, `UTF-16`
  with BOM, `UTF-16BE`, and `UTF-8`, including ID3v2.4 Data Length Indicator
  frames) are decoded during the single tag walk to display `Title` and
  `Artist · Album` on Now Playing, falling back to the filename and parent
  folder when tags are empty or absent.
- A sidecar uses the same directory and basename: for example `track.mp3` and
  `track.lrc`. When no sidecar `.lrc` file exists, embedded ID3v2 `USLT`
  synchronized `.lrc` text is parsed as a fallback (unsynchronized plain-prose
  `USLT` leaves lyrics empty without error). LRC must be valid UTF-8 (optional
  BOM), at most 64 KiB, with at most 256 timestamps, 16 timestamps per line,
  and 1,024 lyric-text bytes per line.
- Supports minutes/seconds, optional 1-3 fractional digits, and a signed
  `[offset:milliseconds]` line. Lyric selection uses the 64-bit consumed-audio
  sample clock (updated on touch seek), so paused audio does not advance on a
  wall-clock timer. Tapping `Lyrics` in the header or tapping the 1-line lyric
  preview expands a 3-line curtain showing `previous`, highlighted `current`,
  and `next` lines; tapping `Lyrics` or the curtain collapses back to the cover card.
- Missing/unsupported/damaged visuals display unavailable/limited/error states;
  they do not convert valid audio into a successful-looking silent failure.
  Structurally invalid audio/ID3 input still follows the typed playback error path.

## Resources and invariants

Audio/reader/UART/UI priorities are 0/1/2/3. FatFs is single-owner and
non-reentrant. A bounded command slot rejects busy/invalid requests explicitly.
Touch and WM8994 share I2C3 through a priority-inheriting task mutex and bounded
5 ms transfers; IRQ and interrupt-masked caller contexts are rejected.
Before scheduling, transfers use the HAL polling API. Runtime transfers use
I2C3 event/error interrupts at NVIC priority 6 and OS completion events, so
audio-task preemption cannot starve per-byte service. Audio DMA priority 4
and SD priority 5 remain unchanged.
Expired transfers are explicitly failed and aborted with a bounded wait.
If abort does not quiesce the controller, IRQs are disabled and the I2C
peripheral is reset/reinitialized before the caller's buffer is released.
Failure history is retained; a failed operation is never reported as success.
Touch startup waits at least 200 ms after panel enable before register access,
then makes up to three chip-ID checks before selecting polling mode. This
preserves the reset/power-up Trsi timing and ID checks in the
[pinned ST FT5336 driver](https://github.com/STMicroelectronics/stm32-ft5336/blob/8edacf0e2195deceec0c1644ebaadc05fea62b93/ft5336.c).
Successful I2C acknowledgment alone does not mean the controller is ready.
Unsupported chip IDs and bus errors remain explicit startup failures.

I-Cache stays on, D-Cache and FPU stay off, and the C heap stays zero.
Audio/SD DMA buffers remain in aligned SRAM2. SDRAM is HCLK/3 with conservative
timings. Unused external-memory windows are no-access/execute-never. The
8 MiB SDRAM window becomes normal/non-cacheable only after controller and
refresh initialization; the 16 MiB QSPI window becomes normal,
non-cacheable and read-only only after successful memory mapping.
The unused NOR/SRAM FMC Bank1 is disabled on every initialization: it is
enabled by hardware reset and can block graphics traffic through speculative
accesses. These protections follow ST's
[Cortex-M7 recommendations in AN4861](https://www.st.com/content/st_com/en/technical-documents/an4861-introduction-to-lcdtft-display-controller-ltdc-on-stm32-mcus-stmicroelectronics_asset/chunk-008-topic-an4861-special-recommendations-for-cortex-m7-stm32f7-h7.html).
The IAR Debug project optimizes the JPEG codec separately, like Helix, so its
constant color-conversion coefficients are folded into integer operations
rather than generating per-pixel soft-double calls. Dependency sources stay
unmodified; application debug optimization is unchanged.

- RGB565 framebuffer: 0xC0000000, 480x272.
- Fixed LVGL pool: 0xC0080000-0xC04FFFFF, 4.5 MiB, no expansion.
- No-init metadata/library/draw storage: 0xC0500000-0xC07FFFFF.
- Four application stacks plus idle: 5 x 16 KiB = 80 KiB. MSP: 4 KiB.

IAR 9.32 reports a known, incomplete GUI chain exceeding 6 KiB. Its analyzer
cannot fully model all LVGL callback targets or recursive renderer/callee
combinations. Object/class recursion controls are retained; Ls016/Ls027 remain
visible remarks. This is **not a complete GUI stack or interrupt-nesting proof**.
The larger stacks are headroom, not measured margins. Specific unmodified
LVGL compiler portability diagnostics are visible remarks in its group;
application/HAL/kernel remain warnings-as-errors.

## Software and board checks

```powershell
& .\tests\run-host.ps1 -Suite All -Configuration Debug
& .\tests\run-host.ps1 -Suite All -Configuration Release
& .\tests\run-host.ps1 -Suite Ui -Case player-ui
& .\tests\.build\Debug\font-pack.exe .\tools\fonts\.build\cjk24.bin
& .\tests\.build\Debug\player-ui.exe .\tools\fonts\.build\cjk24.bin
```

Host application/tests use MSVC `/W4 /WX`; unmodified LVGL uses its separate
`/W3` build profile. The complete host suite has 32 executables plus eight
Python evidence checks. The real LVGL headless test covers 4-tab library
browsing (`All`, `Folders`, `Lists`, `Favs`), `Up` navigation, row and header
`Fav` toggles, context-scoped queues, pre-loaded boot resume, `BKPSRAM`/QSPI
persistence, `PI11` physical button gestures (short/double/long press and pocket
control), `PK3` idle auto-sleep and wake-touch consumption, live `Stats`
diagnostics and stack watermarks, `USB` card reader UI lifecycle, touch
selection, pause/resume, EOF advance, next/previous, stop,
volume drag/release for both no-touch and explicit lift packets, sample-driven
lyrics, unchanged-state redraw behavior, PNG/JPEG color decoding and corruption,
font rendering, and UART context from a fatal UI assertion after emergency
audio stop. The display-startup test executes the real initializer with a
reset-state peripheral/speculative-access model, including unavailable QSPI
and preserved SDRAM HAL errors. This model is not physical-board acceptance.
Its x64 build disables only C4312 for intentional 32-bit MCU memory-address
casts; the target build remains warnings-as-errors.

Playback regressions cover active stop/replacement, paused stop, and reader
completion after a metadata opening timeout. A register-level test runs the
actual audio startup and WM8994 driver: zero volume stays muted across track
changes before DMA starts, while a failed startup mute retains I2C diagnostics
and prevents DMA startup.

### Reproduce missing artwork on the host

Build the two focused checks, then replay a local affected MP3:

```powershell
& .\tests\run-host.ps1 -Suite Storage -Case track-metadata
& .\tests\run-host.ps1 -Suite Ui -Case player-ui
& .\tests\.build\Debug\track-metadata.exe 'C:\path\affected.mp3' `
  '.\tests\.build\Debug\cover-metadata.bin'
& .\tests\.build\Debug\player-ui.exe '.\tools\fonts\.build\cjk24.bin' `
  '.\tests\.build\Debug\cover-preview.bmp' '.\tests\.build\Debug\cover-metadata.bin'
```

The first executable runs the real metadata loader and requires usable
embedded artwork, printing its result, format, dimensions, size, and filesystem
error. The optional output is a private host-test metadata snapshot; regenerate
it after rebuilding, and never program it onto the board.
The second replays that picture through the actual decoder, cover widget and
framebuffer, checking the decoded image budget and 96x96 fit. Player, touch
and lyrics inputs remain synthetic, so this is not physical-board acceptance.
The regression fixtures include 640x640 and odd-sized baseline JPEGs with
restart markers; no music or real album artwork is committed.

### Diagnosing a freeze or black screen after Reset

The font binary resides in QSPI flash at 0x90000000, not SRAM or SDRAM.
MCU Reset does not erase it. SDRAM drawing buffers and the GUI pool are
reinitialized on boot; do not reprogram the font merely because the panel is
black. Firmware initialization must work without a debugger or external
loader having prepared the memory controllers.

#### Verify which firmware is running

Parallel checkouts can contain different binaries with the same filename.
IAR downloads the active project's image, not necessarily the image from the
current VS Code worktree. Open this worktree's
[IAR workspace](../../iar/SY-RTOS-MP3Player.eww), check the full download path, and
confirm **`fw=UI-VISUALS-TRACE7` in the first UART boot line**.
Use the newly built `SY-RTOS-MP3Player.out` from this checkout.
Previously saved TRACE6 images are older checkpoints, not the larger-cover
follow-up.

An unchanged old banner without this marker does not establish that the new
firmware is running. A code-8 stop means display initialization returned
failure, before font validation or playback. The next display-stage/bus
report is needed to locate that failure in the correct image.

The UART at 115200/8N1 now reports:

- `[boot] display begin`, followed by `display=ready/failed`, display stage,
  HAL status, QSPI status, observed `touch_id` and shared-bus status. Stages 1/2/3 identify
  I2C/SDRAM initialization, LTDC/clock setup, and touch-controller setup.
  QSPI failure alone is nonfatal and selects the Latin fallback font.
- `[ui]` once per second: track generation, pending-command and completion
  flags, UI frame count, font/image/assertion status, library count/error,
  touch error count, last initialization chip ID, QSPI status and shared I2C status. `bus` fields are
  fault/failures/HAL-status/HAL-error/OS-error.
  `bus_isr` retains peripheral flags at failure, `bus_abort` is the last
  abort status, and `bus_reset` reports controller resets/last reset status.
- `[ui-fatal] file=... line=...` before a fatal UI halt, after audio DMA is
  emergency-stopped.

Compare consecutive reports around EOF. Continuing `[mp3]` reports with a
stationary UI frame count indicate a nonprogressing UI task. Increasing UI
frames with increasing touch/bus errors point to the I2C/touch path instead.
If all reports stop, a CPU fault, blocked higher-priority task, fatal stop
or debugger halt still needs on-board inspection.

In an active IAR debugging session, Reset can halt the core; resume execution
or test standalone before treating a black screen as a failed boot. Keep
the UART capture from before the failure and from the following reset.
The correct-image reset trace (`stage=3`, clean bus status) isolated an
acknowledged touch-ID read before the FT5336 was ready. The missing 200 ms
startup wait and bounded ID checks were reproduced and corrected in the
real initializer's peripheral test. A ready boot should report
`touch_id=0x51`; the user confirmed reset startup with TRACE4.

The remaining TRACE4 end-of-song log showed increasing UI frames, thousands
of touch/I2C failures with `HAL_I2C_ERROR_TIMEOUT` (0x20), and
`AUDIO/AUDIO_STOP:2` after otherwise valid completion. The UI was running,
but the shared bus failed; failed codec mute correctly prevented auto-next.
The old 5 ms polling transaction could be preempted by audio work lasting
over 10 ms, and the HAL polling timeout did not explicitly finish the bus
transaction. The runtime interrupt/event path and bounded cleanup are covered
by regressions for preemption, early completion, IRQ errors, abort and
late-buffer-write prevention. The user provisionally accepted TRACE5 as
working; remaining refinements and extended board checks stay open.

User-operated acceptance must still verify:

1. Nested Chinese/English names, duplicate basenames, empty/missing media,
   visible scan limits/errors, and correct touch orientation/selection.
2. Repeated pause/resume/stop/switching and both sample-rate families between
   tracks, with no stale PCM replay, resets, unexpected faults or underruns.
   Also test reset-button and standalone power-cycle startup without
   reprogramming QSPI, retaining the new boot/UI UART reports.
3. Volume operation, library scrolling while audio plays, optional artwork,
   synchronized Chinese/English lyrics, and missing/corrupt font/visual states.
4. At least ten-minute normal profiles and the existing exact 75%-of-half
   release-to-ready threshold. Keep debugger-interrupted error tests separate.
5. Actual task/idle/MSP stack painting, pointer/range observations and interrupt
   nesting. Paint only unused storage before scheduling; preserve initial/live
   frames. Use the current map and 16 KiB slots, not the old Phase 1 ranges.
   Require at least 25% remaining (4 KiB per task/idle, 1 KiB MSP) and intact
   boundaries, then investigate/repeat any failure.

The old Phase 1 evidence checker intentionally expects its three-task image.
Do not label its rejection of the new stack layout as a successful Phase 2
stack check, or treat a host fake/build as physical-board acceptance.
