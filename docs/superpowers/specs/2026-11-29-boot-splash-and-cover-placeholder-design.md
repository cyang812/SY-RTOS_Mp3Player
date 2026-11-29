# Boot Splash Animation & Default Album Placeholder Design

- **Date:** 2026-11-29
- **Branch:** `feat/phase1-improvements`
- **Target:** STM32F746G-DISCO (`480×272` RGB565 LTDC, `SY-RTOS`, LVGL 9, `FPU = None`, zero C heap)

## 1. Intent & Why

Two UX polish gaps remain on hardware:
1. **Now Playing cover placeholder:** Songs without embedded artwork — and songs whose artwork is still decoding in the background — currently show an empty square with `"No artwork"` or `"Loading..."` text underneath. Replacing both states with a permanent, attractive Cyan-Teal Vinyl Disc graphic eliminates visual clutter and makes track switching feel seamless.
2. **Power-on / reset black screen:** On reset, `display_init()` currently zeroes the framebuffer, turns on the LCD backlight immediately, waits `200 ms` for FT5336 touch startup, and then `player_ui_init()` spends `~3.1 s` computing an unoptimized bit-by-bit CRC-32 over the QSPI CJK font pack before rendering Frame 1 — leaving the screen black for `~3.2 s`. Painting an immediate boot splash before backlight enable, optimizing font CRC verification, and running a smooth `60 FPS` boot intro eliminates the black screen completely.

## 2. Goals, Non-Goals, and Anti-Goals

- **Goals:**
  - Display a crisp, anti-aliased **Cyan-Teal Vinyl Disc** (`104×104` rounded card) on Now Playing whenever no decoded track cover is bound (idle, opening, background cover decode, missing/unsupported/corrupt cover), with **no** `"No artwork"` / `"Loading..."` / `"Cover error"` text label.
  - Eliminate the power-on black screen from the very first millisecond the LCD backlight turns on (`display_init()`), followed by a smooth `62.5 Hz` (`16 ms`) LVGL boot animation featuring the spinning Cyan-Teal Vinyl Disc, expanding cyan pulse ring, **`SY-RTOS`** / **`DIGITAL AUDIO PLAYER`** typography, and smooth cyan-teal progress bar.
  - Reduce `font_pack_open()` QSPI verification latency from `~3.1 s` to `< 50 ms` without weakening CRC-32 validation.
- **Non-Goals:**
  - Audio jingles during boot, user-configurable themes, or loading boot assets from the SD card.
- **Anti-Goals:**
  - Any floating-point math (`FPU = None` invariant), any C heap usage (`__ICFEDIT_size_heap__ = 0`), any `.sdram` growth beyond the remaining `1,472` bytes, any reduction of LVGL's `4.5 MiB` cover decode pool, or leaving background animations ticking after the boot overlay closes.

## 3. Hardware & Architectural Constraints

- **CPU / FPU:** Cortex-M7 @ `216 MHz`, `FPU = None` (integer / fixed-point math only).
- **Memory:** `~610 KiB` free internal Flash (`P1`), `~62 KiB` free internal SRAM1, `1,472 B` free `.sdram`, `4.5 MiB` LVGL pool reserved for `<= 1.25 MiB` / `672×672` cover decoding. Static visual assets must reside in Flash (`.rodata`) or small stack/SRAM buffers, never pinning blocks inside the LVGL pool.
- **Priorities & Single-Owner FatFs:** `audio (0) > reader (1) > status (2) > ui (3) > idle`; `player_ui_task` never touches FatFs directly and yields cleanly every frame.

## 4. Approaches Considered

1. **Selected — Pre-Painted Framebuffer Splash + Integer/Const Vinyl Assets + Fast Nibble-Table Font CRC:**
   - Paint Frame 0 directly into the `480×272` RGB565 framebuffer (`0xC0000000`) *before* asserting `LCD_DISP` (`PI12`) and `LCD_BL_CTRL` (`PK3`) in `display_init()`.
   - Optimize `font_pack.c` (`-Ohs` in IAR Debug + `16`-entry nibble CRC-32 lookup table, `64 B` `.rodata`) so QSPI font validation completes in `~30 ms`.
   - Render the `104×104` Now Playing Vinyl placeholder from Flash `const` RGB565 pixel data (`~21.6 KiB` `.rodata`, `0 B` SDRAM/LVGL heap) and animate the boot vinyl sheen rotation + pulse ring + progress bar at `62.5 Hz` inside an LVGL boot overlay until both `1,200 ms` intro duration has elapsed and `library.status != LIBRARY_SCANNING`, then hide the overlay so zero timers/flushes run while idle.
2. **Rejected — Embedded PNGs Decoded into LVGL Heap + Software Image Rotation:**
   - Leaves a `~250 ms` black flash before LVGL starts, burns CPU rotating `ARGB8888` bitmaps in software, and permanently fragments LVGL's `4.5 MiB` TLSF pool.
3. **Rejected — Pure LVGL Concentric Arc/Ring Widgets:**
   - Cannot render before `os_start()` (still flashes black during `display_init()`) and lacks smooth diagonal vinyl sheen and anti-aliased micro-grooves.

## 5. Confirmed Design Details

- **Now Playing Cover Placeholder (`app/player_ui.c`, `app/ui_artwork.*` / `app/ui_icons.*`):**
  - Remove `cover_status` widget and all `"No artwork"`, `"Loading..."`, `"Cover limited"`, and `"Cover error"` strings (`diagnostics.image_error` continues to be recorded for `[ui]` UART telemetry).
  - Expand `cover` widget in the left column of `now_view` to `104×104` at `(10, 10)` (`y = 10..113`, cleanly above `lyric_label` at `y = 125` and left of `track_title` at `x = 122`).
  - Default state (`player_ui_init()` and `clear_visuals()`, as well as failed/unsupported cover fallback) binds `cover` to the static `const lv_image_dsc_t` Cyan-Teal Vinyl Disc card (`104×104` RGB565: rounded `#162A3A -> #0D1823` card frame, `#244457` border, dark grooved disc with diagonal `#58DBCA` sheen, `#58DBCA -> #176B72` center label, `#101B27` spindle hole) at `1:1` scale (`LV_SCALE_NONE`).
  - When `bind_cover()` finishes decoding a real track cover, `cover` swaps seamlessly to `cover_descriptor` scaled to `104×104`.
- **Zero-Black-Screen Boot Splash & Animation (`bsp/display.c`, `middleware/font_pack.c`, `app/player_ui.c`):**
  - **Pre-backlight Frame 0 (`bsp/display.c`):** Replace `memset(0xC0000000U, 0, ...)` before `HAL_GPIO_WritePin(GPIOI, GPIO_PIN_12, SET)` / `GPIOK_PIN_3` with `display_boot_splash()` painting the dark radial `#172C3F -> #101B27 -> #0B131C` background, centered static vinyl disc, crisp bitmap **`SY-RTOS`** + **`DIGITAL AUDIO PLAYER`** title, and initial `8%` progress bar track directly into `0xC0000000U`.
  - **Fast QSPI Font CRC (`middleware/font_pack.c`, `iar/SY-RTOS-MP3Player.ewp`):** Replace the bit-by-bit inner loop in `checksum()` with a `16`-entry nibble CRC-32 table (`0xEDB88320` polynomial, identical CRC output) and enable Debug `-Ohs` optimization on `font_pack.c` (matching `tjpgd.c`, `lodepng.c`, and `ui_artwork.c`).
  - **LVGL `62.5 Hz` Boot Overlay (`app/player_ui.c`):** Full-screen `480×272` `boot_view` sits atop `root` at startup with matching radial dark background, animated spinning vinyl disc (integer-rendered rotating diagonal sheen into a compact SRAM RGB565 buffer or pre-computed sheen LUT — zero `float`), expanding `#58DBCA` pulse ring, **`SY-RTOS`** (`lv_font_montserrat_24`, letter-spaced) + **`DIGITAL AUDIO PLAYER`** (`lv_font_montserrat_16`, `#7DA2BA`), and a `200×6` `#176B72 -> #58DBCA` progress bar.
  - **Clean Exit & Zero Idle Redraw:** `boot_view` advances smoothly over `1,200 ms` (holding at `92%` only if `library.status == LIBRARY_SCANNING` takes longer), then hides (`LV_OBJ_FLAG_HIDDEN`) once `lv_tick_get() >= 1200U && library.status != LIBRARY_SCANNING`, leaving zero running animations when `library_view` is idle.
