# UI & UX Enhancement Roadmap — STM32F746G-DISCO Hardware & LVGL 9 Ceiling

- **Date:** 2026-12-04
- **Status:** Draft Roadmap & Architecture Specification
- **Target Hardware:** STM32F746G-DISCO (`STM32F746NGH6` @ 216 MHz, `RK043FN48H` 480×272 RGB565 LTDC, `FT5336` capacitive touch, 8 MiB SDRAM, 16 MiB QSPI, `PI11` button, `PK3` backlight)
- **Software Baseline:** `SY-RTOS` (prios `0..3`), `LVGL 9` (`LV_USE_FLOAT 0`, `LV_COLOR_DEPTH 16`), `FPU = None`, zero C heap (`__ICFEDIT_size_heap__ = 0`), host MSVC `/W4 /WX` + IAR 9.32.1

---

## 1. Purpose & Gap Summary

The current UI ([app/player_ui.c](../../../app/player_ui.c), [app/ui_artwork.c](../../../app/ui_artwork.c), [bsp/display.c](../../../bsp/display.c), [bsp/display_touch.c](../../../bsp/display_touch.c)) delivers the Dynamic Album-Art Hi-Fi Dark theme with palette morphing, bilingual QSPI CJK text, 4-tab browsing, `Vis`/`Audio`/`Lyrics` curtains, `Stats`, and `USB` mode. However, both the STM32F746 display silicon and LVGL 9's feature set are only partially utilized:

| Layer | Current Baseline | Untapped Hardware / LVGL 9 Capability |
| --- | --- | --- |
| **Pixel Blit & Blend** | CPU `memcpy` in `display_flush()` (`bsp/display.c`); `HAL_DMA2D_MODULE_ENABLED` is off in `config/stm32f7xx_hal_conf.h`. | **DMA2D (Chrom-ART Accelerator)** for hardware rectangle fill, copy, alpha blending, and `ARGB8888 → RGB565` conversion with `DMA2D_IRQn` completion. |
| **Scanout & Sync** | Single framebuffer at `0xC0000000` (255 KiB) + `LTDC->CPSR` busy-spin guard (`65536` iterations) + single 56-line partial buffer. | **Double-buffering inside existing 512 KiB MPU Region 5** (`0xC0000000` & `0xC003FC00`) + `LTDC_IRQn` vertical-blanking reload (`HAL_LTDC_Reload`), plus **LTDC Layer 1** hardware overlay. |
| **Touch Input** | Single-point `0x02..0x06` read in `display_touch()`; no swipe/velocity handling. | Burst-read `FT5336` `0x01..0x0E` (hardware `GEST_ID`, touch count, weight/pressure, 2nd finger) + LVGL swipe/gesture & long-press interactions. |
| **Motion & Navigation** | Instant `LV_OBJ_FLAG_HIDDEN` swaps for screens/curtains; `LV_ANIM_OFF` on sliders/bars; 8-item paged `Back`/`More` buttons. | `lv_anim` eased transitions, animated curtains, **inertial scrollable library list** + A–Z quick-jump, swipe-to-skip/navigate, smooth LTDC dim-before-sleep. |
| **Visual Widgets** | `LV_USE_ARC`, `LINE`, `CANVAS`, `SCALE`, `CHART`, `TILEVIEW`, `FLEX` all `0` in `config/lv_conf.h`. | **Full-screen Ambient/Desk Mode**, multi-mode `Vis` (spectrum + waveform/oscilloscope + analog VU), **interactive 5-band EQ curve**, **radial/arc controls**, and hardware-accelerated rotating vinyl / cover transitions. |

---

## 2. System & Real-Time Invariants (Non-Negotiable)

Every enhancement across all three phases must preserve the platform contracts established in [docs/superpowers/specs/2026-11-28-roadmap-and-phase1-design.md](2026-11-28-roadmap-and-phase1-design.md):

1. **Audio & Storage Deadlines First:**
   - Task priorities remain `audio (0) > reader (1) > status (2) > ui (3) > idle (UINT32_MAX)`.
   - Any new graphics interrupts (`DMA2D_IRQn`, `LTDC_IRQn`) **must** sit at NVIC priority `7U` or `8U` — strictly lower priority (higher number) than `SAI2`/`DMA2_Stream4` (`4U`), `SDMMC1`/`DMA2_Stream3`/`6` (`5U`), and `I2C3` (`6U`).
   - Waiting on DMA2D or LTDC VSYNC in `player_ui_task` **must yield** via `SY-RTOS` `OsEventFlags` / `os_event_wait()` (`os_event_set_from_isr()` in ISR), never spin in a busy loop.
2. **Integer-Only (`FPU = None`, `LV_USE_FLOAT = 0`) & Zero C Heap:**
   - `__ICFEDIT_size_heap__ = 0`; all animation math, bezier/easing curves, waveform/EQ curves, and color blends use integer / fixed-point (`Q8`/`Q10`/`Q14`/`Q15`) arithmetic.
3. **SDRAM, MPU & D-Cache Coherency:**
   - **MPU Region 5 (`0xC0000000..0xC007FFFF`, 512 KiB):** Non-cacheable (`TEX=1, C=0, B=0, S=1`, XN).
     - `FB0`: `0xC0000000 .. 0xC003FBFF` (`480 × 272 × 2 = 261,120 B`).
     - `FB1`: `0xC003FC00 .. 0xC007F7FF` (`480 × 272 × 2 = 261,120 B`).
     - Remaining in Region 5: `2,048 B` (`0xC007F800..0xC007FFFF`). Both full RGB565 framebuffers fit with **zero reduction** to `LV_MEM_SIZE` or `.sdram`.
   - **MPU Region 4 (`0xC0000000..0xC07FFFFF`, 8 MiB, overridden by Region 5):** Write-Back, Write-Allocate Cacheable.
     - `LV_MEM_ADR = 0xC0080000`, `LV_MEM_SIZE = 4352 KiB` (`0xC0080000..0xC04BFFFF`).
     - `.sdram` (`0xC04C0000..0xC07FFFFF`, `3328 KiB`): currently `~166 KiB` free headroom after FLAC, metadata, library, artwork workspace, and `draw_pixels`.
     - **D-Cache Rule for DMA2D:** Because LVGL draw buffers (`draw_pixels`, `LV_MEM` image/layer buffers) live in cacheable Region 4, every DMA2D read from Region 4 **must** be 32-byte aligned (`LV_DRAW_BUF_ALIGN 32`) and preceded by `SCB_CleanDCache_by_Addr()`, and any DMA2D write into Region 4 **must** be followed by `SCB_InvalidateDCache_by_Addr()`. DMA2D writes into Region 5 (`FB0`/`FB1`) require no cache maintenance because Region 5 is non-cacheable.
   - **FMC Bandwidth Protection:** SDRAM runs at `HCLK/3` (`72 MHz`, 16-bit bus) shared by LTDC scanout, CPU/LVGL, DMA2D, FLAC/metadata buffers, and artwork decoding. Keep total sustained SDRAM bandwidth bounded (avoid continuous 60 Hz full-screen software alpha redraws over SDRAM; use partial dirty rectangles + DMA2D bursts).
4. **Static Analysis & Toolchain Gates:**
   - `player_ui_task` stack remains `16 KiB` with `>= 25%` untouched watermark headroom verified via `[stack]` UART telemetry and `tools/phase2_check.py`.
   - `iar/stack_usage.suc` must register `DMA2D_IRQHandler` and `LTDC_IRQHandler` under `call graph root [interrupt]` plus any new callback targets.
   - `third_party/lvgl` and `third_party/stm32cubef7` submodules remain unmodified; all hardware glue lives in `bsp/`, `config/`, and `app/`.
   - Host `tests/run-host.ps1 -Suite All` (`Debug` and `Release`, MSVC `/W4 /WX`) and IAR `Debug` build (`0` errors/warnings outside unmodified LVGL remarks) remain mandatory gates.

---

## 3. Staged Architecture & Sequencing

The work splits into three sequential phases. Phase 1 establishes tear-free, CPU-offloaded rendering so Phases 2 and 3 achieve true 60 Hz fluidity on hardware rather than stalling the Cortex-M7 or tearing during animations.

```text
[Phase 1: HW Graphics Foundation]  ->  [Phase 2: Fluid Motion & Touch UX]  ->  [Phase 3: LVGL 9 Visual Showcase]
  DMA2D + LTDC Double-Buffer             Eased Transitions & Curtains           Ambient Full-Cover Mode
  VSYNC IRQ + Burst FT5336               Inertial List + Quick-Jump             Multi-Mode Vis (Wave / Analog VU)
  LTDC Layer-1 Overlay / Soft-Dim        Swipe Gestures & Long-Press            Interactive EQ Curve & Arc Controls
```

---

## 4. Phase 1 — Hardware Graphics Foundation (`bsp/display.*`, `bsp/display_touch.c`, `bsp/stm32f7xx_it.c`)

### 4.1 Tear-Free LTDC Double-Buffering & VSYNC Reload
- **Framebuffer Layout (inside existing 512 KiB MPU Region 5):**
  - `FB_ADDR[0] = 0xC0000000U`, `FB_ADDR[1] = 0xC003FC00U` (`480 × 272 × 2` bytes each).
  - On `display_init()`, render boot splash into `FB_ADDR[0]`, clone or render to `FB_ADDR[1]`, and point LTDC Layer 0 (`CFBAR`) to `FB_ADDR[0]`.
- **Two Flush Strategies (choose during Phase 1 implementation):**
  - **Option A (Recommended — Partial Render + Dual Shadowed Framebuffers):** Keep LVGL in `LV_DISPLAY_RENDER_MODE_PARTIAL` (preserving `draw_pixels` size and fast dirty-rect rendering), maintain an active back-buffer index (`back_fb = 1 - front_fb`), copy the dirty rectangle(s) to `back_fb` via DMA2D, and on `lv_display_flush_is_last(disp)` issue `HAL_LTDC_SetAddress_NoReload(..., back_fb, 0)` + `HAL_LTDC_Reload(&lcd, LTDC_RELOAD_VERTICAL_BLANKING)` while syncing the prior front buffer via DMA2D before the next frame's first dirty rect.
    - *Pro:* Zero increase to `.sdram` (`draw_pixels` stays `480 × 56 × 2 = 52.5 KiB`); small dirty updates stay sub-millisecond.
    - *Con:* When switching buffers, dirty areas from the previous frame must match; solved cleanly by either tracking a rolling dirty union rect to sync `front -> back` via DMA2D before drawing, OR using `LV_DISPLAY_RENDER_MODE_DIRECT` directly into `FB0`/`FB1`!
  - **Option B (`LV_DISPLAY_RENDER_MODE_DIRECT` in `FB0` + `FB1`):** Point LVGL directly at `FB0` and `FB1` (`buf_size = 261,120 B`) so LVGL itself tracks dirty rectangles across both buffers, eliminating `draw_pixels` (`52.5 KiB` saved in `.sdram`!).
    - *Caution:* Since `FB0`/`FB1` sit in non-cacheable MPU Region 5, CPU-side LVGL software blending/text rendering directly into non-cacheable SDRAM is slower than rendering into cacheable `draw_pixels` and blasting via DMA2D! **Benchmarking Option A vs Option B on hardware** (measuring frame render cycles in `player_ui_task` and `[stack]`/`refill_us`) should be the first check of Phase 1.
- **VSYNC Synchronization via `LTDC_IRQn`:**
  - Enable `LTDC_IRQn` at NVIC priority `8U`.
  - `HAL_LTDC_ReloadEventCallback()` sets `DISP_EVT_VSYNC` via `os_event_set_from_isr()`.
  - Replaces the `while (guard != 0U)` `LTDC->CPSR` spin in `display_flush()` (`bsp/display.c#L339-L345`), letting `player_ui_task` yield cleanly to `idle` (`WFI`) while waiting for vertical blanking.

### 4.2 DMA2D (Chrom-ART Accelerator) Integration
- **HAL & Build Setup:**
  - Enable `#define HAL_DMA2D_MODULE_ENABLED` and `#include "stm32f7xx_hal_dma2d.h"` in `config/stm32f7xx_hal_conf.h`.
  - Add `stm32f7xx_hal_dma2d.c` to `iar/SY-RTOS-MP3Player.ewp` and `DMA2D_IRQHandler` to `bsp/stm32f7xx_it.c` + `iar/stack_usage.suc` (NVIC priority `7U`).
- **Accelerator Capabilities to Expose in `bsp/display.c` & LVGL 9 Draw Unit:**
  1. **DMA2D Async Flush Blit (`R2M` / `M2M`):** Replace row-by-row CPU `memcpy` in `display_flush()` with `DMA2D` Memory-to-Memory (`M2M`, `OOR = DISPLAY_WIDTH - rect_w`). Clean `draw_pixels` D-Cache (`SCB_CleanDCache_by_Addr`) once before starting DMA2D, yield on `DISP_EVT_DMA2D_DONE` in task context (`os_event_wait`), and call `lv_display_flush_ready()` upon completion (or wait on `flush_wait_cb` so LVGL overlaps CPU rendering of the next band with DMA2D transfer of the previous band when double-buffered!).
  2. **LVGL 9 Custom STM32 DMA2D Draw Unit (`bsp/display_dma2d.c`):** Because LVGL 9 dispatches draw tasks (`LV_DRAW_TASK_TYPE_FILL`, `LV_DRAW_TASK_TYPE_IMAGE`) to registered `lv_draw_unit_t` backends before falling back to SW:
     - **Solid Fill (`DMA2D_R2M`):** Offloads background clears, bar tracks, glass panel fills, and spectrum bar rectangles to DMA2D.
     - **Image / Artwork Blit & Blend (`DMA2D_M2M_PFC` & `DMA2D_M2M_BLEND`):** Converts decoded `ARGB8888` album covers (`cover_descriptor` / `ui_artwork_decode()`) and alpha-blended overlays directly to `RGB565` in hardware — **eliminating per-pixel CPU ARGB8888→RGB565 blending** when animating or sliding views over artwork!
  3. **Cache Coherency & Host Parity:**
     - Align all DMA2D source/destination sub-rectangles cleanly; if an LVGL buffer slice is not 32-byte aligned at start/end, clean the full bounding cache lines `(addr & ~31U)` through `((end + 31U) & ~31U)`.
     - Under `TEST_DISPLAY` / host builds (`tests/run-host.ps1`), preserve pure C software fallback models so `display-startup` and `player-ui` continue running on Windows MSVC `/W4 /WX` with zero HAL stubs broken.

### 4.3 LTDC Layer 1 Hardware Overlay & Smooth Fade-to-Sleep
- **Hardware Layer 1 (`LTDC_Layer2` in CMSIS / index `1` in `HAL_LTDC_ConfigLayer`):**
  - Can be enabled on demand as a compact **alpha-blended hardware HUD/toast strip** (e.g., `480×36` top/bottom notification pill or volume HUD = `34,560 B` / `33.75 KiB` RGB565 in `.sdram` or a dedicated static slice) OR used as a `1×1` / `16×16` scaled / solid-color **hardware fade curtain** (`Alpha = 0..255` stepped in `HAL_LTDC_SetAlpha`) to smoothly dim the screen over `300 ms` before `display_set_backlight(false)` cuts `PK3`!
  - *Note on `PK3` (`LCD_BL_CTRL`):* `GPIOK` pin `3` on STM32F746G-DISCO is a discrete enable pin without a hardware `TIM` PWM alternate function; dimming via LTDC hardware color/alpha attenuation (e.g., ramping Layer 0 constant alpha `255 → 48` against black background color `0x000000` before cutting `PK3`) achieves a smooth visual fade-out/fade-in with **zero CPU pixel work** and zero hardware wiring changes!

### 4.4 Expanded FT5336 Touch Driver (`bsp/display_touch.c`, `bsp/display.c`)
- Upgrade `display_touch()` I2C burst from 5 bytes (`0x02..0x06`) to **14 bytes (`0x01..0x0E`)** in one existing `control_bus_read()` transaction (keeps the 5 ms I2C3 mutex budget intact):
  - `0x01` (`GEST_ID`): FT5336 hardware gesture (`0x10` Move Up, `0x14` Move Right, `0x18` Move Down, `0x1C` Move Left, `0x48` Zoom In, `0x49` Zoom Out).
  - `0x02` (`TD_STATUS`): active touch point count (`0..2`, treating `0x0F` as reset-idle).
  - `0x03..0x06`: Point 1 `X/Y` + event flag (`Put Down`, `Put Up`, `Contact`).
  - `0x07` (`TOUCH1_WEIGHT`), `0x09..0x0C`: optional Point 2 `X/Y` (enabling two-finger gestures such as pinch/double-finger tap if desired, while keeping `DisplayTouch` backward-compatible for `tests/display_touch_test.c`).
- Add software touch smoothing & swipe velocity tracker in `player_ui.c` (`dx`, `dy`, `dt_ms` from press to release) so fast flicks work reliably even if FT5336 `GEST_ID` is `0x00` on short swipes.

---

## 5. Phase 2 — Fluid Motion, Gestures & Navigation UX (`app/player_ui.c`, `config/lv_conf.h`)

### 5.1 Animated Screen & Curtain Transitions
- **Screen Transitions (`Library ↔ Now Playing ↔ Stats ↔ USB`):**
  - Replace instant `show_screen()` `HIDDEN` swaps with horizontal slide + cross-fade (`lv_anim_t` on `x` and `opa` over `220 ms`, `lv_anim_path_ease_out`), keeping header controls synchronized smoothly.
  - Guard rapid double-taps during a transition by snapping or retargeting the active animation cleanly without orphan timers.
- **Upper-Deck Curtains (`Vis` / `Audio` / `Lyrics`):**
  - Replace instant toggle (`apply_curtains()` in `app/player_ui.c#L958-L998`) with a smooth `180 ms` vertical slide / cross-fade between `hero_card` and the active curtain (`vis_curtain`, `audio_curtain`, `lyrics_curtain`).
- **Smooth Micro-Animations (`LV_ANIM_ON`):**
  - Enable subtle `LV_ANIM_ON` (`120 ms`) on `volume_slider` (when changed via UART or `SleepTimer`), `stack_bars` in `Stats`, and `seek_slider` snap-back, while keeping drag preview instant (`LV_ANIM_OFF`) under the user's finger.
  - Add tactile press-scale / glow feedback on hero transport buttons (`play_button`, `previous_button`, `next_button`).

### 5.2 Touch Gestures & One-Handed Ergonomics
- **Now Playing Gestures:**
  - **Horizontal swipe on `hero_card`:** Swipe Left → `Next` track; Swipe Right → `Prev` track (with horizontal cover slide-out / slide-in preview).
  - **Vertical swipe on `hero_card` / upper deck:** Swipe Down → pull open `Lyrics` (or cycle curtains); Swipe Up → collapse active curtain back to `hero_card`.
  - **Right-edge vertical drag (optional toggle or dedicated zone):** Smooth volume adjustment without needing to hit the narrow 6 px slider track.
  - **Tap on Cover Art (`96×96`):** Toggle **Phase 3 Ambient / Full-Cover Mode** (or expand artwork preview).
- **Seek & Volume Hitbox Ergonomics:**
  - Currently `seek_slider` (`352×6`) and `volume_slider` (`200×6`) are only `6 px` tall (`app/player_ui.c#L4569, #L4654`). Keep the sleek `6 px` visual track, but expand LVGL extended click area (`lv_obj_set_ext_click_area(slider, 14)`) so `34 px` vertical touch targets register reliably on fingers without visual clutter.
- **Transient Toast / HUD Pill:**
  - Replace static text-only `notice` warnings with an auto-dismissing top/bottom glass pill (`"Shuffle: On"`, `"Sleep: 30m"`, `"Added to Favs"`) animated via `lv_anim` (or LTDC Layer 1 overlay).

### 5.3 Inertial Library Scrolling & Fast Discovery (`Music library`)
- **Replace 8-Row Discrete Paging with Virtualized / Smooth Scrollable List (or Hybrid Swipe Pages):**
  - *Constraint check:* Rendering 256 full LVGL row objects at once would bloat `LV_MEM` and slow style/layout passes (`iar/stack_usage.suc` depth & `lv_refr` traversal).
  - *Recommended Architecture — Recycled Windowed Scroller (12–14 visible/buffer row slots):*
    - Keep `track_list` scrollable with LVGL inertial momentum (`LV_SCROLLBAR_MODE_ACTIVE`), backed by a small **pool of ~12 reusable row widgets** whose positions/contents recycle dynamically as `scroll_y` moves through `0 .. item_count - 1` (or smooth swipeable pages with an animated page indicator).
    - Preserves bounded LVGL RAM (`< 40 KiB` objects regardless of 256 tracks) and strict `stack_usage.suc` tree depth (`<= 6`) while delivering smartphone-grade inertial scrolling!
- **Quick-Jump Index Rail & Format Filter:**
  - Add a slim right-edge **A–Z / position scrubber rail** inside `track_list` (tap/drag to jump immediately across up to 256 tracks without 32 page taps).
  - Add a compact filter cycle chip (`All` / `FLAC` / `MP3` / `WAV` / `AIFF`) or sort toggle in the `lib_dock` so large mixed libraries can be narrowed in 1 tap.
- **Persistent Scroll & Tab Memory:**
  - Remember the last opened folder/tab/scroll offset when switching back from `Now playing` (already mostly kept in statics; extend to preserve smooth scroll position).

---

## 6. Phase 3 — LVGL 9 Visual Showcase (`app/player_ui.c`, `app/ui_artwork.c`, `config/lv_conf.h`)

Enable selective LVGL 9 modules in `config/lv_conf.h`:
- `LV_USE_ARC 1`, `LV_USE_LINE 1`, `LV_USE_SCALE 1` (minimal flash/RAM cost; check `iar/stack_usage.suc` after enabling!).
- Evaluate `LV_USE_CANVAS 1` only if needed for custom pixel-level waveform/blur; prefer `lv_line` / `lv_arc` / `lv_obj` primitives or DMA2D-backed draw buffers to avoid allocating large duplicate RGBA buffers.

### 6.1 Full-Screen Ambient / Desk Showcase Mode
- **Trigger:** Tap cover art on `Now playing` (or optional `"Ambient"` idle option alongside `60s / 30s / Off` screen timeout when USB-powered).
- **Layout (`480×272`, zero chrome clutter):**
  - **Left (`200×200` at `(20, 36)`):** Large crisp album cover (sourced directly from `ui_artwork_decode()`, which already retains up to `512×512` thumbnails!) with DMA2D-accelerated rounded-corner mask + ambient colored drop glow — OR a large spinning vinyl disc (`180×180`) when no artwork is embedded.
  - **Right (`240 px` wide):** Oversized Track Title (`CJK 24` / `Montserrat 24`), Artist/Album, codec pill (`FLAC 24b/48k`), prominent current + next **synced lyric lines**, and a slim bottom progress bar (`lv_arc` ring around cover or full-width 3 px accent bar).
  - **Auto-Hiding Controls:** Any tap shows subtle translucent `Prev / Play-Pause / Next / Exit` overlay pills for `3 s`, then fades back to pure ambient display.

### 6.2 Multi-Mode Visualizer (`Vis` Curtain + Ambient Visualizer)
Currently [middleware/spectrum.c](../../../middleware/spectrum.c) outputs 12-band Q14 Goertzel levels (`bands[0..11]`) and stereo `vu_left`/`vu_right`. Extend `spectrum.c` (pure integer, `< 30 µs` overhead) to also publish a lightweight **64-sample decimated mono waveform** (`int8_t wave[64]`) and add **tap-cycle modes** inside `vis_curtain`:
1. **Bars + Peak Hold (Current, enhanced):** DMA2D-accelerated bars with color-temperature gradient + smooth peak caps.
2. **Mirrored / Symmetrical Bars:** Center-axis mirrored Hi-Fi bars matching the dynamic album palette.
3. **Live Oscilloscope (`LV_USE_LINE`):** 64-point real-time audio waveform rendered with `lv_line` (`2 px` glowing accent stroke) over subtle grid lines.
4. **Dual Analog VU Meters (`LV_USE_ARC` + `LV_USE_LINE`):** Classic warm-amber/accent dB scale arcs (`-20 dB .. +3 dB`) with ballistically damped stereo needles (`L` and `R`).

### 6.3 Interactive 5-Band EQ Curve & Radial Audio Controls (`Audio` Curtain)
- **Visual Frequency-Response Curve (`LV_USE_LINE` + Touch Nodes):**
  - Alongside or toggling cleanly with the 5 band buttons in `audio_curtain`, draw a continuous 5-node EQ spline/polyline (`80 Hz`, `250 Hz`, `1 kHz`, `4 kHz`, `12 kHz`, `-12..+12 dB`) with draggable vertical nodes or tap-to-boost bands, visually reflecting both hardware presets (`Flat`/`Bass`/`Vocal`/`Rock`) and `Custom` edits in real time.
- **Arc Progress / Volume Ring Option (`LV_USE_ARC`):**
  - Subtle `lv_arc` progress ring around the cover thumbnail (or boot/ambient cover) and crisp `lv_arc` dB rings for `Balance` / `Volume` feedback.

### 6.4 Smooth Vinyl Turntable & Artwork Polish
- **Smooth Rotation via `lv_image_set_rotation()` (or DMA2D):**
  - Instead of re-rasterizing `boot_splash_render_vinyl()` on CPU every `60 ms` (`player_ui.c`), pre-render the static vinyl disc once into a `RGB565`/`ARGB8888` buffer and rotate via LVGL `lv_image_set_rotation()` (integer `0..3600` tenth-degrees) at 30–60 Hz for silky-smooth turntable motion with minimal CPU load!
- **Artwork Cross-Fade & Subtle Backdrop Tint:**
  - When changing tracks, cross-fade the new cover image (`opa 0 → 255` over `200 ms`) synchronized with the existing `PALETTE_MORPH_MS` (`200 ms`) theme morph.
  - Optional subtle blurred/downsampled `32×18` ambient color wash extracted from cover art into a small RGB565 background texture (scaled up cleanly with bilinear/LVGL image stretch) behind `Now playing` / Ambient mode.

---

## 7. Memory, Performance & Verification Budget

### 7.1 Target Memory Impact (`iar/stm32f746ng.icf` & `config/lv_conf.h`)
| Resource | Current | Planned Delta | Headroom / Constraint |
| --- | --- | --- | --- |
| **MPU Region 5 (`0xC0000000`)** | `255 KiB` (1 FB) / `512 KiB` | `+255 KiB` (FB1 = `510 KiB` total) | `2 KiB` spare inside Region 5; **0 B** taken from LVGL or `.sdram`. |
| **`.sdram` (`0xC04C0000..0xC07FFFFF`)** | `~3,162 KiB` used / `3,328 KiB` (`~166 KiB` free) | `0 B` to `-52.5 KiB` (if `DIRECT` mode) or `+33.75 KiB` (optional Layer 1 HUD) | Must keep `>= 100 KiB` `.sdram` headroom. |
| **LVGL Pool (`0xC0080000`, `4352 KiB`)** | Artwork decode peak `~2–3 MiB` (`LodePNG`) | `+40–80 KiB` widgets/line/arc objects | Ensure PNG decode still clears `LODEPNG_MAX_ALLOC` (`3 MiB`). |
| **Internal RAM (`RAM_region` / stacks)** | `5 × 16 KiB` task stacks + `4 KiB` MSP | Small DMA2D/LTDC state structs (`< 512 B`) | `ui` stack must remain `>= 25%` (`>= 4 KiB`) free. |

### 7.2 Telemetry & Acceptance Criteria (Per Phase)
1. **Real-Time Audio Safety (Every Phase):**
   - `underrun=0`, `dec_err=0`, `sd_err=0` during continuous FLAC (`48 kHz 24-bit`) and MP3 (`44.1/48 kHz`) playback while scrubbing, switching screens, opening curtains, and spinning Ambient/Vis modes at `60 Hz`.
   - `max_refill_cycles` remains well inside the `24.0 ms` (`48 kHz`) / `26.1 ms` (`44.1 kHz`) audio deadline; `ui` and `msp` stack watermarks keep `>= 25%` free margin (`[stack]` UART check + `tools/phase2_check.py`).
2. **Hardware Render Telemetry (Phase 1+):**
   - Add UI frame-time & DMA2D stats to `PlayerUiDiagnostics` / `Stats` screen (`avg_frame_ms`, `max_frame_ms`, `dma2d_ops`, `vsync_waits`) so hardware smoothness gains are measurable, not subjective.
3. **Automated Host & IAR Gates (Every Phase):**
   - `& .\tests\run-host.ps1 -Suite All -Configuration Debug` and `Release` pass with `/W4 /WX`.
   - `IarBuild.exe .\iar\SY-RTOS-MP3Player.ewp -build Debug -log all` completes with `0` errors and `0` warnings (outside unmodified LVGL remarks) and clean stack-usage analysis (`iar/stack_usage.suc`).
   - Host `player-ui` headless test verifies new gestures, scroll windowing, visualizer modes, EQ curve interactions, and Ambient mode without regressions to existing `4-tab` browsing, `PK3` wake-touch swallowing, or `PI11` pocket controls.
