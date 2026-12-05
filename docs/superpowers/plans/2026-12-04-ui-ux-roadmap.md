# UI & UX Enhancement Roadmap Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Deliver all three phases of the STM32F746G-DISCO UI & UX Enhancement Roadmap — tear-free DMA2D/LTDC double-buffered hardware graphics with Layer 1 HUD and 14-byte FT5336 touch, fluid animated transitions with gestures and a recycled inertial library scroller, and LVGL 9 visual showcases (Ambient Desk Mode, 4-mode Visualizer, interactive 5-band EQ curve, and hardware-rotated vinyl) — without violating audio real-time deadlines or zero-heap invariants.

**Architecture:** Phase 1 builds a hardware-accelerated display pipeline in `bsp\display.*` and a new LVGL 9 custom DMA2D draw unit (`bsp\display_dma2d.*`) using Option A (cacheable partial `draw_pixels` blitted by DMA2D into dual non-cacheable `FB0`/`FB1` framebuffers in MPU Region 5 with rolling dirty-union sync, yielding on `OsEventFlags` for `DMA2D_IRQn`/`LTDC_IRQn` VSYNC, plus a compile-time `DISPLAY_RENDER_MODE_DIRECT` benchmark switch, Layer 0 alpha fade-to-sleep, and an on-demand `480×36` LTDC Layer 1 HUD in `.sdram`). Phase 2 extracts pure-integer gesture tracking (`app\ui_gesture.*`) and 12-slot recycled list windowing (`app\ui_list_window.*`) so `app\player_ui.c` gains eased screen/curtain animations, swipes, generous slider hitboxes, toast pills, and 256-track inertial scrolling with A–Z quick-jump and format filtering. Phase 3 enables `LV_USE_ARC`/`LINE`/`SCALE`, adds 64-sample mono waveform capture in `middleware\spectrum.c`, extracts pure-integer visualizer/EQ math (`app\ui_vis_eq.*`) and `32×18` ambient backdrop generation (`app\ui_artwork.c`), and wires the 4-mode visualizer, interactive EQ curve, smooth `lv_image_set_rotation()` vinyl, and full-screen Ambient Desk Mode into `app\player_ui.c`.

**Tech Stack:** C11, IAR Embedded Workbench for Arm (`9.32.1` / `IarBuild.exe`), `SY-RTOS`, STM32CubeF7 HAL/CMSIS (`STM32F746NGH6`, `LTDC`, `DMA2D`, `FT5336`), LVGL `9.2.2` (`LV_USE_FLOAT 0`, `LV_COLOR_DEPTH 16`), MSVC (`cl /std:c11 /W4 /WX`) host test suites, Python 3.x (`tools\phase2_check.py`).

**Spec:** [2026-12-04-ui-ux-roadmap-design.md](../specs/2026-12-04-ui-ux-roadmap-design.md)

## Global Constraints

- **Git workflow:** Develop on a dedicated feature branch (e.g. `feat/ui-ux-roadmap`); never commit work directly to `main` or `master`.
- **Task priority hierarchy:** `audio (0) > reader (1) > status (2) > ui (3) > idle (UINT32_MAX)`.
- **NVIC IRQ priority hierarchy:** `SAI2` / `DMA2_Stream4` (`4U`) > `SDMMC1` / `DMA2_Stream3` / `DMA2_Stream6` (`5U`) > `I2C3` (`6U`) > `USART1` (`7U`) / `DMA2D_IRQn` (`7U`) / `LTDC_IRQn` (`8U`).
- **Yielding waits only:** Waiting on DMA2D completion or LTDC VSYNC in `player_ui_task` must yield via `SY-RTOS` `OsEventFlags` (`os_event_wait` / `os_event_set_from_isr`), never busy-spin in task mode.
- **Integer-only & zero C heap:** `FPU = None`, `LV_USE_FLOAT = 0`, `__ICFEDIT_size_heap__ = 0`; all animation, easing, waveform, VU needle, EQ curve, and color-blend math uses integer / fixed-point (`Q8`/`Q10`/`Q14`/`Q15`) arithmetic.
- **SDRAM & MPU layout:**
  - MPU Region 5 (`0xC0000000..0xC007FFFF`, `512 KiB`, non-cacheable `TEX=1, C=0, B=0, S=1, XN`): `FB0 = 0xC0000000U` (`261,120 B`), `FB1 = 0xC003FC00U` (`261,120 B`), `2,048 B` spare (`0xC007F800..0xC007FFFF`).
  - MPU Region 4 (`0xC0000000..0xC07FFFFF`, `8 MiB`, Write-Back Write-Allocate, overridden by Region 5): `LV_MEM_ADR = 0xC0080000` (`4352 KiB`), `.sdram = 0xC04C0000..0xC07FFFFF` (`3328 KiB`, must retain `>= 100 KiB` free headroom after adding the `33.75 KiB` Layer 1 HUD buffer).
  - **D-Cache rule for DMA2D:** Every DMA2D read from Region 4 cleans bounding 32-byte lines (`addr & ~31U` through `(end + 31U) & ~31U`) via `SCB_CleanDCache_by_Addr()`. Every DMA2D write into Region 4 cleans boundary/spanning 32-byte lines before starting DMA2D and invalidates the full bounding span after completion. Region 5 (`FB0`/`FB1`) requires no cache maintenance.
- **FMC bandwidth bound:** Keep LTDC Layer 1 disabled (`__HAL_LTDC_LAYER_DISABLE`) whenever no hardware HUD/toast is visible; hide outgoing screens/curtains immediately during transitions instead of compositing two full-screen semi-transparent layers simultaneously.
- **Unmodified submodules:** `third_party\lvgl` and `third_party\stm32cubef7` remain completely unmodified.
- **Stack & static analysis gates:** `player_ui_task` stack stays `16 KiB` with `>= 25%` (`>= 4 KiB`) untouched watermark headroom verified via `[stack]` UART telemetry and `tools\phase2_check.py`. `iar\stack_usage.suc` registers `DMA2D_IRQHandler`, `LTDC_IRQHandler`, `HAL_DMA2D_IRQHandler` callbacks, and all new LVGL draw/anim/widget callbacks with object tree depth `<= 6`.
- **Mandatory build/test gates:** `& .\tests\run-host.ps1 -Suite All -Configuration Debug` and `Release` (`/W4 /WX`, zero warnings) and `& 'C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\IarBuild.exe' '.\iar\SY-RTOS-MP3Player.ewp' -build Debug -log all` (`0` errors, `0` warnings outside unmodified LVGL remarks).

## Review Focus

1. **D-Cache partial-line corruption on unaligned DMA2D sub-rectangles in cacheable Region 4:** An LVGL draw buffer sub-rect whose start/end address is not 32-byte aligned shares cache lines with neighboring pixels; DMA2D must clean bounding 32-byte lines before every Region 4 read *and* before every Region 4 write, then invalidate the bounding span after a Region 4 write, while skipping cache ops entirely for non-cacheable Region 5 (`0xC0000000..0xC007FFFF`). (Pinned in Task 3.)
2. **Double-buffer dirty-rect ghosting and VSYNC/DMA2D timeout deadlock:** Under Option A (`PARTIAL` + dual `FB0`/`FB1`), flushing disjoint dirty rectangles on consecutive frames must sync the previous frame's dirty union from `front_fb` to `back_fb` before writing the new frame's rects; if `DMA2D_IRQn` or `LTDC_IRQn` ever times out (`50 ms`), the driver must abort hardware cleanly, increment error/timeout counters, and fall back to software copy rather than hanging `player_ui_task`. (Pinned in Tasks 2 and 3.)
3. **Mid-dim touch cancellation vs. post-sleep wake-touch swallowing:** Touching the screen during the `300 ms` Layer 0 alpha fade-out (`255 -> 48`) must cancel the dim ramp, restore `alpha = 255`, keep `PK3` high, and reset idle time; touching *after* `PK3` turns off must turn backlight on, swallow the touch until lift (preventing accidental clicks), and smoothly fade `alpha` back up. (Pinned in Task 4.)
4. **Recycled 12-slot library scroller bounds across 256 tracks, empty filters, and rescans:** Switching tabs, cycling format filters to a filter with `0` matching tracks, scrubbing A–Z when the target letter is absent, or rescanning mid-scroll must clamp `scroll_y`, hide unused row slots, and keep every slot's `RowItem` binding consistent with the tapped track. (Pinned in Task 7.)
5. **`LV_MEM` / `.sdram` exhaustion on Ambient vinyl-to-PNG transitions and `PersistRecord` compatibility:** Entering Ambient mode without embedded artwork must allocate the `180×180` vinyl buffer lazily in `LV_MEM` (consuming `0 B` of `.sdram`) and destroy it *before* calling `ui_artwork_decode()` on the next track so `LODEPNG_MAX_ALLOC` (`3 MiB`) stays unobstructed; `PersistRecord` must stay `2048 B` with unchanged field offsets while accepting `PERSIST_SCREEN_TIMEOUT_AMBIENT (3U)` and rejecting `>= 4U`. (Pinned in Task 11.)

---

## File Structure

| Phase | Files | Responsibility |
| --- | --- | --- |
| P1 Touch | `bsp\display.h`, `bsp\display_touch.c`, `bsp\display.c`, `tests\display_touch_test.c`, `tests\display_startup_test.c`, `tests\player_ui_test.c` | 14-byte `FT5336` `0x01..0x0E` single-burst read, hardware `GEST_ID`, touch count, weight, and 2nd finger while preserving `display_decode_touch(packet[5])` |
| P1 LTDC | `bsp\display.h`, `bsp\display.c`, `bsp\stm32f7xx_it.h`, `bsp\stm32f7xx_it.c`, `config\stm32f7xx_hal_conf.h`, `app\main.c`, `iar\stack_usage.suc`, `tests\fakes\core_cm7.h`, `tests\fakes\stm32f7xx_hal.h`, `tests\display_startup_test.c` | `FB0`/`FB1` double-buffering in Region 5, `LTDC_IRQn` prio `8U` VSYNC reload via `OsEventFlags`, rolling dirty-union sync + `DISPLAY_RENDER_MODE_DIRECT` benchmark hook, Layer 0 alpha fade, and on-demand `480×36` Layer 1 HUD in `.sdram` |
| P1 DMA2D | `config\stm32f7xx_hal_conf.h`, `bsp\display.h`, `bsp\display.c`, `bsp\display_dma2d.h`, `bsp\display_dma2d.c`, `bsp\stm32f7xx_it.h`, `bsp\stm32f7xx_it.c`, `iar\SY-RTOS-MP3Player.ewp`, `iar\stack_usage.suc`, `tests\display_dma2d_test.c`, `tests\run-host.ps1` | `DMA2D_IRQn` prio `7U` async M2M/R2M/PFC/BLEND engine with 32-byte D-Cache maintenance and custom LVGL 9 `lv_draw_unit_t` (`DRAW_UNIT_ID_DMA2D`) + pure-C host model |
| P1 Telemetry & Fade | `app\player_ui.h`, `app\player_ui.c`, `app\status_report.c`, `tests\player_ui_test.c`, `tests\status_report_test.c`, `tests\evidence_test.py` | Render timing (`avg_frame_ms`, `max_frame_ms`, `dma2d_ops`, `vsync_waits`) in `PlayerUiDiagnostics` / `Stats` / `[ui]` UART, `300 ms` LTDC dim-before-sleep, `display_flush_ex` + `lv_display_flush_is_last()` wiring |
| P2 Gestures | `app\ui_gesture.h`, `app\ui_gesture.c`, `iar\SY-RTOS-MP3Player.ewp`, `tests\ui_gesture_test.c`, `tests\run-host.ps1` | Pure-integer touch EMA smoothing, swipe velocity & `GEST_ID` recognition, right-edge volume drag, and long-press tracking |
| P2 Motion & UX | `app\player_ui.c`, `iar\stack_usage.suc`, `tests\player_ui_test.c` | Eased 220 ms screen & 180 ms curtain transitions, `LV_ANIM_ON` micro-animations, press-scale transport buttons, expanded `34 px` slider hitboxes, swipe/drag bindings, animated Toast HUD pill (mirrored to Layer 1 HUD when enabled) |
| P2 Library Scroller | `app\ui_list_window.h`, `app\ui_list_window.c`, `app\player_ui.c`, `iar\SY-RTOS-MP3Player.ewp`, `tests\ui_list_window_test.c`, `tests\player_ui_test.c`, `tests\run-host.ps1` | 12-slot recycled inertial scroller for up to 256 items, A–Z quick-jump scrubber rail, `All`/`FLAC`/`MP3`/`WAV`/`AIFF` format filter, long-press fav toggle, per-tab scroll persistence |
| P3 DSP & Backdrop | `config\lv_conf.h`, `middleware\spectrum.h`, `middleware\spectrum.c`, `app\ui_artwork.h`, `app\ui_artwork.c`, `app\ui_vis_eq.h`, `app\ui_vis_eq.c`, `iar\SY-RTOS-MP3Player.ewp`, `iar\stack_usage.suc`, `tests\spectrum_test.c`, `tests\ui_vis_eq_test.c`, `tests\run-host.ps1` | Enable `LV_USE_ARC`/`LINE`/`SCALE`, add 64-sample `wave[64]` in `SpectrumSnapshot`, `32×18` blurred ambient backdrop generator, and pure-integer oscilloscope / analog VU needle / 5-band EQ curve math |
| P3 Vis & EQ | `app\player_ui.c`, `iar\stack_usage.suc`, `tests\player_ui_test.c` | 4-mode tap-cycle `Vis` curtain (Bars+Peaks, Mirrored Bars, Live Oscilloscope, Dual Analog VU) and interactive 5-node EQ frequency curve + `lv_arc` radial Balance/Volume feedback in `Audio` curtain |
| P3 Vinyl & Backdrop | `app\player_ui.c`, `tests\player_ui_test.c` | Pre-rendered static vinyl rotated via `lv_image_set_rotation()`, 200 ms cover cross-fade synced with `PALETTE_MORPH_MS`, stretched `32×18` ambient backdrop, and cover progress `lv_arc` |
| P3 Ambient & Gate | `middleware\persist_store.h`, `middleware\persist_store.c`, `app\player_ui.c`, `iar\stack_usage.suc`, `tests\persist_store_test.c`, `tests\player_ui_test.c`, `README.md` | Full-screen `480×272` Ambient Desk Showcase Mode (`200×200` cover or lazy `180×180` `LV_MEM` vinyl, 24 px title, synced lyrics, 3 s auto-hiding overlay controls, `"Sleep: Amb"` idle mode) and final full-suite + IAR `.map` budget gate |

---

## Phase 1 — Hardware Graphics Foundation

### Task 1: Expanded FT5336 14-Byte Touch Burst & Backward-Compatible Decoder

**Files:**
- Modify: `bsp\display.h`
- Modify: `bsp\display_touch.c`
- Modify: `bsp\display.c`
- Modify: `tests\display_touch_test.c`
- Modify: `tests\display_startup_test.c`
- Modify: `tests\player_ui_test.c`

**Interfaces:**
- Consumes: `control_bus_read(0x70U, 0x01U, CONTROL_BUS_REG8, packet, 14U)` in `bsp\control_bus.h`.
- Produces in `bsp\display.h`:
  - `DisplayTouch` extended with backward-compatible fields after `pressed`:
    ```c
    #define DISPLAY_GESTURE_NONE      0x00U
    #define DISPLAY_GESTURE_MOVE_UP   0x10U
    #define DISPLAY_GESTURE_MOVE_RIGHT 0x14U
    #define DISPLAY_GESTURE_MOVE_DOWN 0x18U
    #define DISPLAY_GESTURE_MOVE_LEFT 0x1CU
    #define DISPLAY_GESTURE_ZOOM_IN   0x48U
    #define DISPLAY_GESTURE_ZOOM_OUT  0x49U

    typedef struct {
        uint16_t x;
        uint16_t y;
        bool pressed;
        uint8_t gesture;
        uint8_t point_count;
        uint8_t weight;
        uint16_t x2;
        uint16_t y2;
        bool pressed2;
    } DisplayTouch;
    ```
  - `bool display_decode_touch(const uint8_t packet[5], DisplayTouch *touch);` (preserved: zeroes all extended fields and sets `point_count = pressed ? 1U : 0U`).
  - `bool display_decode_touch_ex(const uint8_t packet[14], DisplayTouch *touch);` — decodes FT5336 burst `0x01..0x0E`: `packet[0]` (`GEST_ID`), `packet[1]` (`TD_STATUS`, treating `0x0F` as reset-idle with `pressed=false, gesture=0`), `packet[2..5]` (Point 1 `XH/XL/YH/YL` transposed `x=raw_y, y=raw_x`), `packet[6]` (`TOUCH1_WEIGHT`), `packet[8..11]` (Point 2 `XH/XL/YH/YL` when `point_count >= 2U`, rejecting out-of-panel `raw_y >= 480 || raw_x >= 272`).

- [ ] **Step 1: Write failing unit tests in `tests\display_touch_test.c` and `tests\display_startup_test.c`**

In `tests\display_touch_test.c`, keep all existing 5-byte `display_decode_touch()` assertions and add:
```c
    {
        /* 14-byte burst 0x01..0x0E: MOVE_LEFT gesture, 2 active points, weight 42. */
        uint8_t burst[14] = {
            DISPLAY_GESTURE_MOVE_LEFT, 0x02U,
            0x80U, 100U, 0x00U, 200U, 42U, 0x00U,
            0x80U, 150U, 0x01U, 0x2CU, 30U, 0x00U /* raw_x=150, raw_y=300 */
        };
        assert(display_decode_touch_ex(burst, &touch));
        assert(touch.pressed && touch.x == 200U && touch.y == 100U);
        assert(touch.gesture == DISPLAY_GESTURE_MOVE_LEFT);
        assert(touch.point_count == 2U && touch.weight == 42U);
        assert(touch.pressed2 && touch.x2 == 300U && touch.y2 == 150U);

        /* Power-on 0xFF/0x0F reset state returns idle with zeroed gesture/points. */
        memset(burst, 0xFF, sizeof burst);
        assert(display_decode_touch_ex(burst, &touch));
        assert(!touch.pressed && !touch.pressed2 && touch.point_count == 0U &&
               touch.gesture == DISPLAY_GESTURE_NONE);

        /* Point 2 lift event (event == 1) leaves Point 1 pressed and Point 2 released. */
        memset(burst, 0, sizeof burst);
        burst[1] = 0x02U;
        burst[2] = 0x80U; burst[3] = 50U; burst[4] = 0x00U; burst[5] = 120U;
        burst[8] = 0x40U; burst[9] = 60U; burst[10] = 0x00U; burst[11] = 180U;
        assert(display_decode_touch_ex(burst, &touch));
        assert(touch.pressed && !touch.pressed2 && touch.point_count == 2U);

        /* Out-of-bounds Point 2 fails decode cleanly. */
        burst[8] = 0x80U; burst[10] = 0x02U; /* raw_y = 692 >= 480 */
        assert(!display_decode_touch_ex(burst, &touch) && !touch.pressed && !touch.pressed2);
    }
```
In `tests\display_startup_test.c`, update the fake `control_bus_read` touch handler so register `0x01U` with `length == 14U` serves a 14-byte burst (returning `GEST_ID = 0x14U`, `x = 48`, `y = 32`, `weight = 25`), and assert `display_touch(&touch)` reads `0x01U` / `14` bytes in a single transaction and populates `touch.gesture == DISPLAY_GESTURE_MOVE_RIGHT` and `touch.weight == 25U`.

- [ ] **Step 2: Run targeted touch and display-startup tests to verify RED**

Run: `& .\tests\run-host.ps1 -Suite Ui -Case display-touch ; & .\tests\run-host.ps1 -Suite Ui -Case display-startup`
Expected: FAIL with undeclared `display_decode_touch_ex`, `DISPLAY_GESTURE_MOVE_LEFT`, and missing `DisplayTouch` fields.

- [ ] **Step 3: Implement `display_decode_touch_ex()` and 14-byte `display_touch()` burst**

- Extend `DisplayTouch` and add `DISPLAY_GESTURE_*` constants + `display_decode_touch_ex` prototype in `bsp\display.h`.
- Implement `display_decode_touch_ex(const uint8_t packet[14], DisplayTouch *touch)` in `bsp\display_touch.c`, sharing a static `decode_point(const uint8_t raw[4], uint16_t *x, uint16_t *y, bool *pressed)` helper with `display_decode_touch()`. Zero the entire `*touch` struct at entry. Note FT5336 register map: `0x01` = `GEST_ID`, `0x02` = `TD_STATUS`, `0x03..0x06` = P1, `0x07` = P1 weight, `0x08` = P1 misc, `0x09..0x0C` = P2, `0x0D` = P2 weight, `0x0E` = P2 misc.
- Update `display_touch()` in `bsp\display.c` to burst-read `uint8_t packet[14]` from `0x01U` in one `control_bus_read(0x70U, 0x01U, CONTROL_BUS_REG8, packet, sizeof packet)` call and pass it to `display_decode_touch_ex()`.
- Update `display_touch()` stub in `tests\player_ui_test.c` to build a 14-byte packet (passing `input.gesture`, `input.weight`, and optional `x2`/`y2`/`pressed2`) through `display_decode_touch_ex()`.

- [ ] **Step 4: Run targeted Ui tests and IAR Debug build to verify GREEN**

Run:
```powershell
& .\tests\run-host.ps1 -Suite Ui -Case display-touch -Configuration Debug
& .\tests\run-host.ps1 -Suite Ui -Case display-startup -Configuration Debug
& .\tests\run-host.ps1 -Suite Ui -Case player-ui -Configuration Debug
& 'C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\IarBuild.exe' '.\iar\SY-RTOS-MP3Player.ewp' -build Debug -log all
```
Expected: All three host tests PASS; IAR Debug build reports `0` errors and `0` project warnings.

- [ ] **Step 5: Commit**

```bash
git add bsp/display.h bsp/display_touch.c bsp/display.c tests/display_touch_test.c tests/display_startup_test.c tests/player_ui_test.c
git commit -m "bsp(touch): upgrade FT5336 driver to 14-byte gesture and dual-point burst"
```

---

### Task 2: LTDC Double-Buffering (`FB0`/`FB1`), VSYNC IRQ Reload, Layer 0 Alpha Fade & Layer 1 HUD Overlay

**Files:**
- Modify: `bsp\display.h`
- Modify: `bsp\display.c`
- Modify: `bsp\stm32f7xx_it.h`
- Modify: `bsp\stm32f7xx_it.c`
- Modify: `config\stm32f7xx_hal_conf.h`
- Modify: `app\main.c`
- Modify: `iar\stack_usage.suc`
- Modify: `tests\fakes\core_cm7.h`
- Modify: `tests\fakes\stm32f7xx_hal.h`
- Modify: `tests\display_startup_test.c`
- Modify: `tests\player_ui_test.c`

**Interfaces:**
- Consumes: `os_event_init`, `os_event_clear`, `os_event_wait`, `os_event_set_from_isr` from `third_party\sy-rtos\kernel\os.h`; `HAL_LTDC_SetAddress_NoReload`, `HAL_LTDC_SetAlpha_NoReload`, `HAL_LTDC_ConfigLayer_NoReload`, `HAL_LTDC_Reload`, `HAL_LTDC_IRQHandler`, `HAL_LTDC_ReloadEventCallback` from `stm32f7xx_hal_ltdc.h`.
- Produces in `bsp\display.h`:
  - Constants:
    - `DISPLAY_FB0_ADDR 0xC0000000U`
    - `DISPLAY_FB1_ADDR 0xC003FC00U`
    - `DISPLAY_FB_BYTES (DISPLAY_WIDTH * DISPLAY_HEIGHT * 2U)` (`261120U`)
    - `DISPLAY_HUD_WIDTH 480U`, `DISPLAY_HUD_HEIGHT 36U` (`34560U` bytes RGB565 in `.sdram`)
    - `#ifndef DISPLAY_RENDER_MODE_DIRECT` / `#define DISPLAY_RENDER_MODE_DIRECT 0` (Option A default; flip to `1` for hardware Option B `DIRECT` benchmark comparison)
  - Extended `DisplayDiagnostics`: append `uint32_t dma2d_ops;`, `uint32_t dma2d_errors;`, `uint32_t vsync_waits;`, `uint32_t vsync_timeouts;`, `uint32_t active_fb;`, `uint8_t layer0_alpha;`, `bool hud_visible;`.
  - Functions:
    - `bool display_enable_task_sync(void);` — initializes `OsEventFlags`, configures `LTDC_IRQn` at priority `8U` / `0U`, clears pending IRQ, enables `LTDC_IRQn`, and switches VSYNC waits from immediate/poll fallback to yielding `os_event_wait(..., 50U)`. Idempotent once enabled; fails if `!ready`.
    - `void display_ltdc_irq(void);` — invokes `HAL_LTDC_IRQHandler(&lcd)` when initialized.
    - `bool display_flush_ex(int32_t x1, int32_t y1, int32_t x2, int32_t y2, const uint16_t *pixels, bool is_last);` — Option A partial flush into `back_fb` with rolling `prev_dirty` sync from `front_fb -> back_fb` on first rect of each frame, flipping `front_fb` via `HAL_LTDC_SetAddress_NoReload` + `HAL_LTDC_Reload(&lcd, LTDC_RELOAD_VERTICAL_BLANKING)` + yielding VSYNC wait when `is_last == true`. `display_flush(...)` forwards to `display_flush_ex(..., true)`.
    - `uint16_t *display_framebuffer(uint32_t index);` and `bool display_present_framebuffer(uint32_t index);` — exposes `FB0`/`FB1` and VSYNC-synced flip for the `DISPLAY_RENDER_MODE_DIRECT` A/B benchmark path.
    - `bool display_set_alpha(uint8_t alpha);` — sets Layer 0 constant alpha (`0..255`) via `HAL_LTDC_SetAlpha_NoReload(&lcd, alpha, 0U)` + `HAL_LTDC_Reload(&lcd, LTDC_RELOAD_VERTICAL_BLANKING)` against black background (`0x000000`).
    - `uint16_t *display_hud_buffer(void);` — returns pointer to the 32-byte-aligned `480×36` RGB565 static `.sdram` HUD buffer.
    - `bool display_hud_show(uint16_t y_pos, uint8_t alpha);` — validates `y_pos + DISPLAY_HUD_HEIGHT <= DISPLAY_HEIGHT`, cleans D-Cache over `hud_fb`, configures LTDC Layer 1 (`index = 1U`) via `HAL_LTDC_ConfigLayer_NoReload` + `HAL_LTDC_Reload(..., LTDC_RELOAD_VERTICAL_BLANKING)`.
    - `void display_hud_hide(void);` — disables LTDC Layer 1 (`__HAL_LTDC_LAYER_DISABLE(&lcd, 1U)`) on VSYNC reload so it consumes zero FMC bandwidth while hidden.

- [ ] **Step 1: Write failing tests in `tests\display_startup_test.c`**

Extend `tests\fakes\core_cm7.h` / `tests\fakes\stm32f7xx_hal.h` (under `TEST_DISPLAY`) with `SCB_CleanDCache_by_Addr`, `SCB_CleanInvalidateDCache_by_Addr`, `SCB_InvalidateDCache_by_Addr`, `LTDC_IRQn` NVIC stubs, and OS event-flag fakes matching `tests\console_test.c`, then add scenarios to `tests\display_startup_test.c`:
- **Dual-FB init & MPU Region 5 coverage:** Assert `display_init()` renders identical boot splash pixels into both `FB0` (`0xC0000000U`) and `FB1` (`0xC003FC00U`), points LTDC Layer 0 at `FB0`, and both `FB0` and `FB1` (through `0xC007F7FFU`) lie inside non-cacheable MPU Region 5.
- **Rolling dirty-union sync & tear-free flip (Review Focus #2):** Call `display_enable_task_sync()` (assert `LTDC_IRQn` configured at priority `8U`, never reading `LTDC->CPSR` spin loop). Flush Frame 1 dirty rect `A = (0, 0, 15, 7)` (`is_last = true`) -> assert written into `FB1`, `HAL_LTDC_SetAddress_NoReload` called with `0xC003FC00U`, `HAL_LTDC_Reload(..., LTDC_RELOAD_VERTICAL_BLANKING)` triggered, `display_ltdc_irq()` fires `HAL_LTDC_ReloadEventCallback` -> `os_event_set_from_isr`, `diagnostics.vsync_waits == 1U`, `diagnostics.active_fb == 1U`. Flush Frame 2 disjoint rect `B = (20, 10, 35, 17)` (`is_last = true`) -> assert `FB0` now contains BOTH Frame 1's rect `A` (synced from `FB1`) AND Frame 2's rect `B`, and `active_fb == 0U`.
- **VSYNC timeout safety (Review Focus #2):** Simulate `os_event_wait` returning `OS_TIMEOUT`; assert `display_flush_ex(..., true)` returns cleanly without hanging, increments `diagnostics.vsync_timeouts`, and leaves subsequent flushes operational.
- **Layer 0 alpha & Layer 1 HUD lifecycle:** Assert `display_set_alpha(48U)` calls `HAL_LTDC_SetAlpha_NoReload(..., 48U, 0U)` + VSYNC reload and sets `diagnostics.layer0_alpha == 48U`; assert `display_hud_show(8U, 220U)` cleans D-Cache for `display_hud_buffer()`, configures LTDC Layer 1 window `(0..480, 8..44)`, sets `diagnostics.hud_visible == true`; assert `display_hud_show(250U, 220U)` fails bounds check (`250 + 36 > 272`); assert `display_hud_hide()` disables Layer 1 and clears `diagnostics.hud_visible`.

- [ ] **Step 2: Run `display-startup` host test to verify RED**

Run: `& .\tests\run-host.ps1 -Suite Ui -Case display-startup -Configuration Debug`
Expected: FAIL with undeclared `display_enable_task_sync`, `display_flush_ex`, `display_set_alpha`, `display_hud_show`, `display_hud_hide`, and `DISPLAY_FB1_ADDR`.

- [ ] **Step 3: Implement LTDC double-buffering, VSYNC IRQ sync, Layer 0 alpha, and Layer 1 HUD**

- Update `config\stm32f7xx_hal_conf.h` (`#define USE_HAL_LTDC_REGISTER_CALLBACKS 0U`), `bsp\display.h`, and `bsp\display.c`:
  - Place `static uint16_t hud_fb[DISPLAY_HUD_WIDTH * DISPLAY_HUD_HEIGHT];` in `.sdram` with 32-byte alignment (`#ifdef __ICCARM__` `#pragma location = ".sdram"` `__no_init` `_Alignas(32)` `#endif`).
  - Implement `display_enable_task_sync()` with `OsEventFlags` (`DISP_EVT_VSYNC = 1U << 0`, `DISP_EVT_DMA2D_DONE = 1U << 1`, `DISP_EVT_DMA2D_ERR = 1U << 2`), `HAL_NVIC_SetPriority(LTDC_IRQn, 8U, 0U)`, `HAL_NVIC_ClearPendingIRQ(LTDC_IRQn)`, `HAL_NVIC_EnableIRQ(LTDC_IRQn)`.
  - Implement `HAL_LTDC_ReloadEventCallback(LTDC_HandleTypeDef *hltdc)` calling `os_event_set_from_isr(&sync_events, DISP_EVT_VSYNC)`.
  - Remove the `while (guard != 0U)` `LTDC->CPSR` busy-spin from `display_flush_ex()`. Track `front_fb` / `back_fb`, `prev_dirty` / `curr_dirty` rectangles, and `frame_started`. Copy `prev_dirty` from `front_fb -> back_fb` via a helper `copy_rect_rgb565()` (CPU `memcpy` in Task 2, swapped to DMA2D in Task 3), copy incoming `pixels` to `back_fb`, and on `is_last` invoke `HAL_LTDC_SetAddress_NoReload` + `HAL_LTDC_Reload(..., LTDC_RELOAD_VERTICAL_BLANKING)` + `wait_vsync()`.
  - Implement `display_framebuffer()`, `display_present_framebuffer()`, `display_set_alpha()`, `display_hud_buffer()`, `display_hud_show()`, and `display_hud_hide()`.
- Wire `LTDC_IRQHandler(void)` -> `display_ltdc_irq()` in `bsp\stm32f7xx_it.h` and `bsp\stm32f7xx_it.c`.
- Call `display_enable_task_sync()` in `app\main.c` right after `console_enable_task_tx()` and `control_bus_enable_task_locking()`.
- Add `LTDC_IRQHandler` to `call graph root [interrupt]` in `iar\stack_usage.suc`.
- Add stubs for `display_flush_ex`, `display_set_alpha`, `display_hud_buffer`, `display_hud_show`, `display_hud_hide`, `display_framebuffer`, `display_present_framebuffer` in `tests\player_ui_test.c`.

- [ ] **Step 4: Run host tests and IAR Debug build to verify GREEN**

Run:
```powershell
& .\tests\run-host.ps1 -Suite Ui -Case display-startup -Configuration Debug
& .\tests\run-host.ps1 -Suite Ui -Case display-startup -Configuration Release
& .\tests\run-host.ps1 -Suite Ui -Case player-ui -Configuration Debug
& 'C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\IarBuild.exe' '.\iar\SY-RTOS-MP3Player.ewp' -build Debug -log all
```
Expected: All host tests PASS in Debug & Release; IAR Debug build succeeds with `0` errors and `0` project warnings.

- [ ] **Step 5: Commit**

```bash
git add bsp/display.h bsp/display.c bsp/stm32f7xx_it.h bsp/stm32f7xx_it.c config/stm32f7xx_hal_conf.h app/main.c iar/stack_usage.suc tests/fakes/core_cm7.h tests/fakes/stm32f7xx_hal.h tests/display_startup_test.c tests/player_ui_test.c
git commit -m "bsp(display): add LTDC double buffering, VSYNC IRQ reload, alpha fade, and Layer 1 HUD"
```

---

### Task 3: DMA2D (Chrom-ART) Hardware Blit Engine & LVGL 9 Custom DMA2D Draw Unit

**Files:**
- Modify: `config\stm32f7xx_hal_conf.h`
- Modify: `bsp\display.h`
- Modify: `bsp\display.c`
- Create: `bsp\display_dma2d.h`
- Create: `bsp\display_dma2d.c`
- Modify: `bsp\stm32f7xx_it.h`
- Modify: `bsp\stm32f7xx_it.c`
- Modify: `iar\SY-RTOS-MP3Player.ewp`
- Modify: `iar\stack_usage.suc`
- Modify: `tests\fakes\core_cm7.h`
- Modify: `tests\fakes\stm32f7xx_hal.h`
- Modify: `tests\display_startup_test.c`
- Create: `tests\display_dma2d_test.c`
- Modify: `tests\run-host.ps1`

**Interfaces:**
- Consumes: `HAL_DMA2D_Init`, `HAL_DMA2D_ConfigLayer`, `HAL_DMA2D_Start_IT`, `HAL_DMA2D_BlendingStart_IT`, `HAL_DMA2D_Abort`, `HAL_DMA2D_IRQHandler` from `stm32f7xx_hal_dma2d.h`; `lv_draw_create_unit`, `lv_draw_get_next_available_task`, `lv_draw_dispatch_request` from `third_party\lvgl\src\draw\lv_draw_private.h`.
- Produces in `bsp\display.h`:
  - `#define DISPLAY_DMA2D_FMT_RGB565 0U`
  - `#define DISPLAY_DMA2D_FMT_ARGB8888 1U`
  - `void display_dma2d_irq(void);`
  - `void display_dcache_clean_range(const void *addr, size_t bytes);` — no-op for non-cacheable Region 5 (`0xC0000000..0xC007FFFF`) or when D-Cache is off; otherwise cleans `[addr & ~31U, (end + 31U) & ~31U)` via `SCB_CleanDCache_by_Addr()`.
  - `void display_dcache_invalidate_range(void *addr, size_t bytes);` — no-op for Region 5; otherwise invalidates `[addr & ~31U, (end + 31U) & ~31U)` via `SCB_InvalidateDCache_by_Addr()`.
  - `bool display_dma2d_fill_rgb565(uint16_t *dst, uint32_t dst_stride_px, uint32_t width, uint32_t height, uint32_t argb8888_color, uint8_t opa);` — opaque (`opa >= 253U`) uses `DMA2D_R2M`; translucent uses `DMA2D_M2M_BLEND` with solid alpha; handles Region 4 clean-before / invalidate-after automatically.
  - `bool display_dma2d_blit_to_rgb565(uint16_t *dst, uint32_t dst_stride_px, const void *src, uint32_t src_stride_px, uint32_t src_format, uint32_t width, uint32_t height, uint8_t opa);` — `src_format` supports `DISPLAY_DMA2D_FMT_RGB565` (`M2M` or `M2M_BLEND`) and `DISPLAY_DMA2D_FMT_ARGB8888` (`M2M_PFC` or `M2M_BLEND` combining per-pixel alpha with `opa`). Yields on `DISP_EVT_DMA2D_DONE | DISP_EVT_DMA2D_ERR` (`50 ms` timeout) in task mode, polls in pre-RTOS boot, increments `diagnostics.dma2d_ops`, and on error/timeout aborts DMA2D, increments `diagnostics.dma2d_errors`, and returns `false` so callers fall back cleanly to SW.
- Produces in `bsp\display_dma2d.h`:
  - `#define DISPLAY_DMA2D_DRAW_UNIT_ID 2U`
  - `#define DISPLAY_DMA2D_MIN_AREA_PX 64U` (tiny fills/blits stay on CPU to avoid DMA2D setup overhead)
  - `void display_dma2d_register_draw_unit(void);` — registers custom `lv_draw_unit_t` (`evaluate_cb`, `dispatch_cb`, `preference_score = 80`) accelerating:
    1. `LV_DRAW_TASK_TYPE_FILL` when target layer is `LV_COLOR_FORMAT_RGB565`, `radius == 0`, `grad.dir == LV_GRAD_DIR_NONE`, clipped area `>= 64 px`.
    2. `LV_DRAW_TASK_TYPE_IMAGE` when target layer is `LV_COLOR_FORMAT_RGB565`, `rotation == 0`, `scale_x == LV_SCALE_NONE`, `scale_y == LV_SCALE_NONE`, `skew_x == 0`, `skew_y == 0`, `bitmap_mask_src == NULL`, `recolor_opa == LV_OPA_TRANSP`, `src` is a memory `lv_image_dsc_t` in `LV_COLOR_FORMAT_RGB565` or `LV_COLOR_FORMAT_ARGB8888`, clipped area `>= 64 px`.
    - Because `LV_USE_OS == LV_OS_NONE`, `dispatch_cb` completes the DMA2D transfer (yielding via `SY-RTOS` inside `display_dma2d_*`), sets `task->state = LV_DRAW_TASK_STATE_READY`, and calls `lv_draw_dispatch_request()`. If `display_dma2d_*` returns `false`, runs a pure-C software fallback or hands off cleanly without leaving the task stuck.

- [ ] **Step 1: Write failing unit tests in `tests\display_dma2d_test.c` and `tests\display_startup_test.c`**

Create `tests\display_dma2d_test.c` and register `display-dma2d` in `tests\run-host.ps1` (`Ui` suite, linking `bsp\display_dma2d.c` + LVGL lib) testing:
- **D-Cache alignment & Region 4 vs Region 5 rules (Review Focus #1):** Mock `display_dcache_clean_range` / `display_dcache_invalidate_range` and verify that an unaligned sub-rectangle `(x=3, y=1, w=17, h=5)` inside a Region 4 buffer (`0xC0100000`) cleans 32-byte-aligned bounding lines BEFORE DMA2D write and invalidates AFTER completion, whereas a Region 5 address (`0xC0000040`) emits `0` cache-maintenance calls.
- **LVGL 9 Draw Unit evaluation & dispatch:**
  - Verify `evaluate_cb` sets `preference_score = 80` and `preferred_draw_unit_id = DISPLAY_DMA2D_DRAW_UNIT_ID` for unrounded opaque/translucent solid fills (`>= 64 px`) and untransformed `RGB565` / `ARGB8888` images, while leaving rounded fills (`radius > 0`), gradients (`grad.dir != NONE`), rotated/scaled images, and tiny fills (`4×4 = 16 px`) at score `100` for `SW`.
  - Dispatch real LVGL fill (`0x36DCC8`, opaque and `opa = 128`) and `ARGB8888` image (`0x80FF4020`) draw tasks against a `64×32` `RGB565` `lv_draw_buf_t` and verify exact RGB565 pixel output matches the reference blend within `<= 1` LSB per channel, `task->state == LV_DRAW_TASK_STATE_READY`, and `dma2d_ops` incremented.
- **DMA2D hardware error / timeout fallback (Review Focus #2):** In `tests\display_startup_test.c`, add `DMA2D_TypeDef test_dma2d` fake + `HAL_DMA2D_*` stubs verifying `DMA2D_IRQn` is enabled at priority `7U` in `display_enable_task_sync()`, `display_flush_ex()` uses `display_dma2d_blit_to_rgb565()` for both `prev_dirty` sync and `draw_pixels -> back_fb` copy, `DMA2D_IRQHandler` -> `display_dma2d_irq()` invokes `dma2d.XferCpltCallback` setting `DISP_EVT_DMA2D_DONE`, and injecting `DISP_EVT_DMA2D_ERR` or `OS_TIMEOUT` calls `HAL_DMA2D_Abort()`, increments `diagnostics.dma2d_errors`, and falls back to CPU `memcpy` so framebuffer pixels are still correct.

- [ ] **Step 2: Run `display-dma2d` and `display-startup` host tests to verify RED**

Run: `& .\tests\run-host.ps1 -Suite Ui -Case display-dma2d -Configuration Debug ; & .\tests\run-host.ps1 -Suite Ui -Case display-startup -Configuration Debug`
Expected: FAIL with missing `display_dma2d.h`, `display_dma2d_fill_rgb565`, and `display_dma2d_blit_to_rgb565`.

- [ ] **Step 3: Implement DMA2D HAL driver in `bsp\display.c` and LVGL 9 draw unit in `bsp\display_dma2d.{h,c}`**

- Enable `#define HAL_DMA2D_MODULE_ENABLED`, `#define USE_HAL_DMA2D_REGISTER_CALLBACKS 0U`, and `#include "stm32f7xx_hal_dma2d.h"` in `config\stm32f7xx_hal_conf.h`.
- Add `stm32f7xx_hal_dma2d.c` and `bsp\display_dma2d.c` to `iar\SY-RTOS-MP3Player.ewp`.
- Implement `display_dcache_clean_range()`, `display_dcache_invalidate_range()`, `display_dma2d_fill_rgb565()`, `display_dma2d_blit_to_rgb565()`, `display_dma2d_irq()`, `dma2d_xfer_cplt()`, and `dma2d_xfer_error()` in `bsp\display.c` (`__HAL_RCC_DMA2D_CLK_ENABLE()` in `display_init()`, `DMA2D_IRQn` prio `7U` in `display_enable_task_sync()`, `dma2d.XferCpltCallback = dma2d_xfer_cplt`, `dma2d.XferErrorCallback = dma2d_xfer_error`).
  - **Cache-line safety sequence for Region 4 destination:** Clean `[dst_line_start & ~31U, (dst_line_end + 31U) & ~31U)` *before* starting DMA2D (preserving adjacent pixels sharing edge cache lines), run DMA2D, then invalidate the same bounding span *after* DMA2D completes!
  - Wire `display_flush_ex()` to call `display_dma2d_blit_to_rgb565()` with CPU `memcpy` fallback on failure.
- Implement `bsp\display_dma2d.h` and `bsp\display_dma2d.c` (with pure-C RGB565/ARGB8888 blend fallback when `#ifdef TEST_DISPLAY` or when `display_dma2d_*` returns `false`, and clipping against `t->clip_area` & `layer->buf_area` cleanly).
- Wire `DMA2D_IRQHandler(void)` -> `display_dma2d_irq()` in `bsp\stm32f7xx_it.h` and `bsp\stm32f7xx_it.c`.
- Update `iar\stack_usage.suc`:
  - Add `DMA2D_IRQHandler` to `call graph root [interrupt]`.
  - Add `possible calls HAL_DMA2D_IRQHandler : dma2d_xfer_cplt [display.o], dma2d_xfer_error [display.o];`.
  - Add `possible calls` / dispatch entries for `display_dma2d_evaluate` and `display_dma2d_dispatch` if IAR flags indirect draw-unit function pointers.

- [ ] **Step 4: Run host tests and IAR Debug build to verify GREEN**

Run:
```powershell
& .\tests\run-host.ps1 -Suite Ui -Case display-dma2d -Configuration Debug
& .\tests\run-host.ps1 -Suite Ui -Case display-dma2d -Configuration Release
& .\tests\run-host.ps1 -Suite Ui -Case display-startup -Configuration Debug
& 'C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\IarBuild.exe' '.\iar\SY-RTOS-MP3Player.ewp' -build Debug -log all
```
Expected: Both host suites PASS in Debug & Release; IAR Debug build passes with `0` errors and `0` stack-usage warnings.

- [ ] **Step 5: Commit**

```bash
git add config/stm32f7xx_hal_conf.h bsp/display.h bsp/display.c bsp/display_dma2d.h bsp/display_dma2d.c bsp/stm32f7xx_it.h bsp/stm32f7xx_it.c iar/SY-RTOS-MP3Player.ewp iar/stack_usage.suc tests/fakes/core_cm7.h tests/fakes/stm32f7xx_hal.h tests/display_startup_test.c tests/display_dma2d_test.c tests/run-host.ps1
git commit -m "bsp(dma2d): integrate Chrom-ART accelerator and LVGL 9 DMA2D draw unit"
```

---

### Task 4: Phase 1 UI Integration — Render Telemetry (`Stats` & UART), Smooth LTDC Dim-Before-Sleep & Option A/B Hook

**Files:**
- Modify: `app\player_ui.h`
- Modify: `app\player_ui.c`
- Modify: `app\status_report.c`
- Modify: `tests\player_ui_test.c`
- Modify: `tests\status_report_test.c`
- Modify: `tests\evidence_test.py`
- Modify: `tests\run-host.ps1`

**Interfaces:**
- Consumes: `display_flush_ex`, `display_set_alpha`, `display_framebuffer`, `display_present_framebuffer`, `display_get_diagnostics` from `bsp\display.h`; `display_dma2d_register_draw_unit` from `bsp\display_dma2d.h`; `lv_display_flush_is_last` from `lvgl.h`.
- Produces in `app\player_ui.h`:
  - Extended `PlayerUiDiagnostics`: append `uint32_t avg_frame_ms;`, `uint32_t max_frame_ms;`, `uint32_t dma2d_ops;`, `uint32_t vsync_waits;`.
- Produces in `app\player_ui.c`:
  - Registers `display_dma2d_register_draw_unit()` inside `player_ui_init()` right after `lv_init()`.
  - `flush()` calls `display_flush_ex(area->x1, area->y1, area->x2, area->y2, (const uint16_t *)pixels, lv_display_flush_is_last(display))` (and under `#if DISPLAY_RENDER_MODE_DIRECT`, binds `display_framebuffer(0)` / `display_framebuffer(1)` in `LV_DISPLAY_RENDER_MODE_DIRECT` and calls `display_present_framebuffer()` on `is_last`).
  - Rolling integer EWMA `avg_frame_ms` (or `sum_frame_ms / frame_samples` reset every 64 frames) and peak `max_frame_ms` measured around `lv_timer_handler()` + `update()` in `player_ui_step()`, plus syncing `dma2d_ops` and `vsync_waits` from `display_get_diagnostics()`.
  - Adds `stats_gfx_label` (`y = 66, h = 24`) to `stats_view` (`"GFX: avg %lums max %lums | DMA2D:%lu VSYNC:%lu"`) with stack rows compacted cleanly to `y = 94 + i * 22` (`h = 18`, bottom `y = 222 < 234`).
  - Smooth `300 ms` LTDC Layer 0 fade-to-sleep (`alpha 255 -> 48`) on idle screen timeout and sleep-timer stop before calling `display_set_backlight(false)`, plus `180 ms` wake fade-in (`48 -> 255`) after `display_set_backlight(true)`. Manual `"Off"` button turns backlight off immediately. Any touch during the `300 ms` dim ramp cancels dimming immediately and restores `alpha = 255`.
- Produces in `app\status_report.c`:
  - Appends `frame_ms=%" PRIu32 "/%" PRIu32 " dma2d=%" PRIu32 " vsync=%" PRIu32` to the `[ui]` UART line (compatible with `tools\phase2_check.py`).

- [ ] **Step 1: Write failing tests in `tests\player_ui_test.c` and `tests\evidence_test.py`**

- In `tests\player_ui_test.c`:
  - Track `mock_layer0_alpha`, `mock_alpha_writes`, and `mock_flush_is_last_count` in the display stubs.
  - Update `stats_view` layout check (`assert_areas_inside_and_disjoint` count `24U -> 25U`) and assert `stats_gfx_label` renders `"GFX: avg "` and `"DMA2D:"` / `"VSYNC:"`.
  - **Mid-dim touch cancellation & wake-touch swallowing (Review Focus #3):** Set `Sleep: 30s`, advance `30,150 ms` (midway through the `300 ms` fade-out) -> assert `display_backlight_enabled() == true` AND `mock_layer0_alpha < 255U && mock_layer0_alpha >= 48U`. Inject a touch at `t = 30,150 ms` -> assert dim cancels immediately, `mock_layer0_alpha == 255U`, and advancing `500 ms` keeps backlight ON! Then let `30,350 ms` elapse untouched -> assert `mock_layer0_alpha` reached `48U`, `display_backlight_enabled() == false`; wake touch turns backlight ON, swallows the touch until lift, and ramps `mock_layer0_alpha` smoothly back to `255U` over `180 ms`.
  - Assert `player_ui_get_diagnostics(&ui)` reports non-zero `frames`, `vsync_waits`, and bounded `avg_frame_ms <= max_frame_ms`.
- In `tests\evidence_test.py`, add a `[ui]` line sample containing `frame_ms=4/9 dma2d=128 vsync=60` and assert `phase2_check.check_run()` accepts it cleanly.

- [ ] **Step 2: Run `player-ui` and `Evidence` tests to verify RED**

Run: `& .\tests\run-host.ps1 -Suite Ui -Case player-ui -Configuration Debug`
Expected: FAIL on missing `stats_gfx_label` text, `PlayerUiDiagnostics` fields, and `mock_layer0_alpha` fade-out behavior.

- [ ] **Step 3: Implement Phase 1 UI wiring, render telemetry, and smooth LTDC dim-before-sleep**

- Add `bsp\display_dma2d.c` to the `player-ui` sources in `tests\run-host.ps1`, and provide pure-C `display_dma2d_fill_rgb565()` / `display_dma2d_blit_to_rgb565()` stubs in `tests\player_ui_test.c` (matching `display_dma2d_test.c`) so `player-ui` exercises the real LVGL 9 DMA2D draw unit without linking `bsp\display.c`.
- Update `app\player_ui.h`, `app\player_ui.c`, and `app\status_report.c` as specified in Interfaces.
- In `player_ui_task()`, pace the loop using actual elapsed frame time (`frame_ms < 16U ? 16U - frame_ms : 2U` when no VSYNC wait occurred, or `2U` minimum yield after a VSYNC-paced frame so `idle` always runs and audio/reader are never starved).

- [ ] **Step 4: Run full Phase 1 verification gate (Host All Debug+Release + IAR Debug)**

Run:
```powershell
& .\tests\run-host.ps1 -Suite All -Configuration Debug
& .\tests\run-host.ps1 -Suite All -Configuration Release
& 'C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\IarBuild.exe' '.\iar\SY-RTOS-MP3Player.ewp' -build Debug -log all
```
Expected: `PASS: All/Debug.`, `PASS: All/Release.`, and IAR Debug build `0` errors / `0` project warnings. Verify in `iar\Debug\List\SY-RTOS-MP3Player.map` that `.sdram` still has `>= 100 KiB` free headroom.

- [ ] **Step 5: Commit**

```bash
git add app/player_ui.h app/player_ui.c app/status_report.c tests/player_ui_test.c tests/status_report_test.c tests/evidence_test.py tests/run-host.ps1
git commit -m "ui(phase1): wire DMA2D draw unit, render telemetry, and smooth LTDC dim-before-sleep"
```

---

## Phase 2 — Fluid Motion, Gestures & Navigation UX

### Task 5: Pure-Integer Touch Smoothing & Gesture / Velocity Tracker (`app\ui_gesture.{h,c}`)

**Files:**
- Create: `app\ui_gesture.h`
- Create: `app\ui_gesture.c`
- Modify: `iar\SY-RTOS-MP3Player.ewp`
- Create: `tests\ui_gesture_test.c`
- Modify: `tests\run-host.ps1`

**Interfaces:**
- Consumes: `DisplayTouch` and `DISPLAY_GESTURE_*` from `bsp\display.h`.
- Produces in `app\ui_gesture.h`:
  ```c
  typedef enum {
      UI_GESTURE_NONE = 0,
      UI_GESTURE_SWIPE_LEFT,
      UI_GESTURE_SWIPE_RIGHT,
      UI_GESTURE_SWIPE_UP,
      UI_GESTURE_SWIPE_DOWN,
      UI_GESTURE_LONG_PRESS
  } UiGestureEvent;

  typedef struct {
      bool active;
      bool dragging_edge_vol;
      bool long_press_sent;
      int16_t start_x, start_y;
      int16_t smooth_x, smooth_y;
      int16_t edge_anchor_y;
      uint32_t start_ms;
      uint8_t hw_gesture;
  } UiGestureTracker;

  typedef struct {
      UiGestureEvent event;
      int16_t start_x, start_y;
      int16_t smooth_x, smooth_y;
      int16_t edge_volume_delta; /* signed % step when dragging right edge (x >= 444) */
      bool consume_click;        /* true when swipe/edge-drag should suppress normal LVGL click */
  } UiGestureOutput;

  void ui_gesture_reset(UiGestureTracker *tracker);
  void ui_gesture_update(UiGestureTracker *tracker, const DisplayTouch *raw,
                         uint32_t now_ms, bool allow_edge_volume,
                         UiGestureOutput *out);
  ```
- Exact thresholds (all integer):
  - 2-sample EMA smoothing while active: if `|raw->x - smooth_x| + |raw->y - smooth_y| < 24`, `smooth = (smooth + raw) / 2`; otherwise snap directly to `raw`.
  - Right-edge vertical volume drag: starts when `allow_edge_volume && raw->x >= 444 && raw->y >= 44 && raw->y <= 220` and `|dy| >= 8 && |dy| > |dx| * 2`; emits `edge_volume_delta = (edge_anchor_y - smooth_y) / 2` (clamped to `[-100, 100]`, updating `edge_anchor_y` by `delta * 2`) with `consume_click = true`.
  - Long-press: while pressed `now_ms - start_ms >= 600U` with `|dx| <= 12 && |dy| <= 12`, emits `UI_GESTURE_LONG_PRESS` once (`long_press_sent = true`).
  - Release swipe: if not edge-dragging and not `long_press_sent`:
    - Horizontal: `(|dx| >= 48 && |dx| > |dy| * 2 && (dt_ms <= 450U || |dx| >= 96))` or `hw_gesture == DISPLAY_GESTURE_MOVE_LEFT/RIGHT` -> `UI_GESTURE_SWIPE_LEFT` / `UI_GESTURE_SWIPE_RIGHT` with `consume_click = true`.
    - Vertical: `(|dy| >= 40 && |dy| > |dx| * 2 && (dt_ms <= 450U || |dy| >= 80))` or `hw_gesture == DISPLAY_GESTURE_MOVE_UP/DOWN` -> `UI_GESTURE_SWIPE_UP` / `UI_GESTURE_SWIPE_DOWN` with `consume_click = true`.

- [ ] **Step 1: Write failing unit tests in `tests\ui_gesture_test.c`**

Register `ui-gesture` in `tests\run-host.ps1` (`Ui` suite) and assert:
- Fast horizontal swipe left (`x: 320 -> 240`, `dt = 180 ms`) emits `UI_GESTURE_SWIPE_LEFT` with `consume_click == true`; swipe right (`x: 120 -> 210`, `dt = 200 ms`) emits `UI_GESTURE_SWIPE_RIGHT`.
- Vertical swipe down (`y: 50 -> 110`, `dt = 160 ms`) emits `UI_GESTURE_SWIPE_DOWN`; swipe up (`y: 120 -> 60`, `dt = 160 ms`) emits `UI_GESTURE_SWIPE_UP`.
- Diagonal drag (`dx = 60, dy = 50`) and slow short drift (`dx = 50, dt = 800 ms`) emit `UI_GESTURE_NONE`.
- Hardware `FT5336` `DISPLAY_GESTURE_MOVE_LEFT` emits `UI_GESTURE_SWIPE_LEFT` even on a short `28 px` flick.
- Right-edge drag (`x = 460`, `y: 160 -> 140`) emits `edge_volume_delta == +10` and `consume_click == true` without firing a swipe on release; disabled when `allow_edge_volume == false`.
- Stationary hold for `600 ms` emits `UI_GESTURE_LONG_PRESS` exactly once; small 4 px jitter smooths via EMA without canceling long-press.

- [ ] **Step 2: Run `ui-gesture` test to verify RED**

Run: `& .\tests\run-host.ps1 -Suite Ui -Case ui-gesture -Configuration Debug`
Expected: FAIL with missing `ui_gesture.h` / `ui_gesture.c`.

- [ ] **Step 3: Implement `app\ui_gesture.h` and `app\ui_gesture.c` and register in `.ewp`**

Implement `ui_gesture_reset()` and `ui_gesture_update()` in pure C11 (zero float, zero heap) and add `app\ui_gesture.c` to `iar\SY-RTOS-MP3Player.ewp`.

- [ ] **Step 4: Run `ui-gesture` host test (Debug & Release) and IAR Debug build to verify GREEN**

Run:
```powershell
& .\tests\run-host.ps1 -Suite Ui -Case ui-gesture -Configuration Debug
& .\tests\run-host.ps1 -Suite Ui -Case ui-gesture -Configuration Release
& 'C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\IarBuild.exe' '.\iar\SY-RTOS-MP3Player.ewp' -build Debug -log all
```
Expected: PASS in Debug & Release; IAR Debug build `0` errors / `0` project warnings.

- [ ] **Step 5: Commit**

```bash
git add app/ui_gesture.h app/ui_gesture.c iar/SY-RTOS-MP3Player.ewp tests/ui_gesture_test.c tests/run-host.ps1
git commit -m "ui(gesture): add integer touch smoother, swipe velocity tracker, and edge-volume detector"
```

---

### Task 6: Animated Screen & Curtain Transitions, Micro-Animations, Gestures, Hitboxes & Toast HUD Pill

**Files:**
- Modify: `app\player_ui.c`
- Modify: `iar\stack_usage.suc`
- Modify: `tests\player_ui_test.c`
- Modify: `tests\run-host.ps1`

**Interfaces:**
- Consumes: `UiGestureTracker`, `ui_gesture_reset`, `ui_gesture_update` from `app\ui_gesture.h`; `display_hud_buffer`, `display_hud_show`, `display_hud_hide` from `bsp\display.h`.
- Produces inside `app\player_ui.c`:
  - `show_screen(ActiveScreen screen)`: hides outgoing screen immediately (preventing double-screen SDRAM overdraw and stale hit-testing), cancels any active screen animation via `lv_anim_delete(target, NULL)`, and animates the incoming screen horizontally (`x: ±120 -> 0`, `opa: 0 -> 255`, `220 ms`, `lv_anim_path_ease_out`; direction `+120` when advancing `Library -> Now -> Stats/USB`, `-120` when returning). During initial `player_ui_init()` / `boot_active`, snaps directly (`x = 0, opa = 255`).
  - `apply_curtains()`: hides outgoing hero/curtain immediately, cancels prior curtain anims, and animates incoming curtain (`y: -20 -> 4`, `opa: 0 -> 255`, `180 ms`, `lv_anim_path_ease_out`) or restores `hero_card` (`y: -16 -> 4`, `opa: 0 -> 255`, `180 ms`).
  - Micro-animations:
    - `lv_obj_set_style_anim_duration(volume_slider, 120, 0)`, `lv_obj_set_style_anim_duration(seek_slider, 120, 0)`, and `lv_obj_set_style_anim_duration(stack_bars[i], 120, 0)`.
    - Non-drag `volume_slider` updates and `stack_bars` updates use `LV_ANIM_ON`; active finger drag previews stay `LV_ANIM_OFF`.
    - `seek_slider` snap-back on unseekable/rejected seek uses `LV_ANIM_ON`.
    - Tactile press feedback on `play_button`, `previous_button`, `next_button`: `lv_obj_set_style_transform_scale(btn, 243, LV_STATE_PRESSED)` + accent glow shadow (`shadow_width = 14`, `shadow_opa = 180` in `LV_STATE_PRESSED`).
  - Extended hitboxes: `lv_obj_set_ext_click_area(seek_slider, 14)` and `lv_obj_set_ext_click_area(volume_slider, 14)` (`6 + 2×14 = 34 px` vertical touch target).
  - Gesture bindings in `touch_read()` / `player_ui_step()`:
    - On `SCREEN_NOW`, horizontal swipe starting inside `hero_card` (`y ∈ [42..152]`): Swipe Left → `Next` track (plus horizontal cover slide-in animation `x: +48 -> 18`, `180 ms`), Swipe Right → `Prev` track (`x: -30 -> 18`, `180 ms`).
    - On `SCREEN_NOW` upper deck (`y ∈ [42..152]`): Swipe Down → open `CURTAIN_LYRICS` (or cycle `Lyrics -> Vis -> Audio`), Swipe Up → collapse active curtain to `CURTAIN_NONE`.
    - On `SCREEN_NOW` right edge (`x >= 444`, `y ∈ [44..220]`): vertical drag smoothly adjusts volume (`PLAYER_COMMAND_VOLUME`) and shows toast `"Vol XX%"`.
  - Transient Toast HUD Pill & LTDC Layer 1 Hardware Strip:
    - `static void show_toast(const char *message, int32_t level_0_100, uint32_t duration_ms)`: animates an auto-dismissing top LVGL glass pill (`toast_pill`, centered at `(110, 42)`, `260×28`, `160 ms` fade/slide in, auto-hide after `duration_ms = 1800 ms`) displaying UTF-8/CJK status text (`"Shuffle: On"`, `"Sleep: 30m"`, `"Added to Favs"`, `"Vol 65%"`, control errors — while keeping `playback_status` warning text for backward compatibility). When `level_0_100 >= 0` (e.g. right-edge volume drag) and `display_hud_buffer() != NULL`, fills a sleek dark-glass bar + accent level meter into the `480×36` RGB565 `display_hud_buffer()` via `display_dma2d_fill_rgb565()` (no duplicate font engine) and presents LTDC Layer 1 with `display_hud_show(4U, 224U)`, calling `display_hud_hide()` immediately on expiry so Layer 1 uses zero FMC bandwidth while idle.

- [ ] **Step 1: Write failing tests in `tests\player_ui_test.c`**

Add `app\ui_gesture.c` to `player-ui` sources in `tests\run-host.ps1` and add assertions in `tests\player_ui_test.c`:
- **Animated screen & curtain transitions + rapid double-tap:** Click `"Now"`, advance `60 ms` -> assert `now_view` is visible with `lv_obj_get_x(now_view) > 0`; advance `220 ms` -> assert `lv_obj_get_x(now_view) == 0` and `opa == LV_OPA_COVER`. Rapidly click `"Vis"` then `"Audio"` within `50 ms` -> assert `vis_curtain` hidden, `audio_curtain` visible, and after `200 ms` settles cleanly at `y == 4` with zero active stale anims.
- **Now Playing swipe gestures & right-edge volume drag:**
  - Simulate horizontal drag on `hero_card` (`(320, 90) -> (210, 90)` over `150 ms`) -> assert track advances to `Next`; reverse drag (`(120, 90) -> (240, 90)`) -> assert `Prev`.
  - Simulate vertical drag down on `hero_card` (`(240, 60) -> (240, 120)` over `150 ms`) -> assert `lyrics_curtain` opens; vertical drag up (`(240, 120) -> (240, 60)`) -> assert curtain collapses back to `hero_card`.
  - Simulate right-edge vertical drag (`(456, 170) -> (456, 130)` over `150 ms`) -> assert volume increased by `+20` without triggering seek/play buttons.
- **Expanded slider hitbox:** Tap `10 px` above `seek_slider` centerline (`y = 116` in `now_view`, i.e. screen `y = 154`) and drag horizontally -> assert seek registers (`seek_calls` increments!).
- **Toast HUD pill:** Toggle favorite / cycle mode -> assert `toast_pill` becomes visible with expected caption (`"Added to Favs"` / `"Repeat All"` / `"Shuffle: On"`), and automatically hides after `2000 ms`.

- [ ] **Step 2: Run `player-ui` test to verify RED**

Run: `& .\tests\run-host.ps1 -Suite Ui -Case player-ui -Configuration Debug`
Expected: FAIL on missing animations, swipe navigation, expanded hitbox seek, and toast pill visibility.

- [ ] **Step 3: Implement animations, gestures, hitboxes, and Toast HUD pill in `app\player_ui.c`**

- Implement `anim_set_x`, `anim_set_y`, `anim_set_opa`, and `toast_hide_anim_ready` static callbacks (and declare them in `iar\stack_usage.suc` under `possible calls anim_timer [lv_anim.o]` if IAR static stack analysis reports indirect `lv_anim_t` exec/completed/path callbacks!).
- Wire `UiGestureTracker` inside `touch_read()` (after wake-touch swallow check so waking touches never trigger swipes!) and dispatch pending gesture events inside `player_ui_step()`.
- Update `show_screen()`, `apply_curtains()`, transport button styles, `seek_slider` / `volume_slider` `ext_click_area(14)`, `LV_ANIM_ON` micro-animations, and `show_toast()`.

- [ ] **Step 4: Run `player-ui` (Debug & Release) and IAR Debug build to verify GREEN**

Run:
```powershell
& .\tests\run-host.ps1 -Suite Ui -Case player-ui -Configuration Debug
& .\tests\run-host.ps1 -Suite Ui -Case player-ui -Configuration Release
& 'C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\IarBuild.exe' '.\iar\SY-RTOS-MP3Player.ewp' -build Debug -log all
```
Expected: `player-ui` PASS in Debug & Release (zero regressions to existing tests); IAR Debug build `0` errors / `0` stack-usage warnings.

- [ ] **Step 5: Commit**

```bash
git add app/player_ui.c iar/stack_usage.suc tests/player_ui_test.c tests/run-host.ps1
git commit -m "ui(motion): add eased transitions, swipe gestures, extended hitboxes, and toast HUD pill"
```

---

### Task 7: Recycled Windowed Inertial Library Scroller, A–Z Quick-Jump Rail & Format Filter

**Files:**
- Create: `app\ui_list_window.h`
- Create: `app\ui_list_window.c`
- Modify: `app\player_ui.c`
- Modify: `iar\SY-RTOS-MP3Player.ewp`
- Create: `tests\ui_list_window_test.c`
- Modify: `tests\player_ui_test.c`
- Modify: `tests\run-host.ps1`

**Interfaces:**
- Consumes: `audio_format_from_path` from `middleware\decoders\audio_format.h`; `LIBRARY_MAX_TRACKS` from `middleware\library.h`.
- Produces in `app\ui_list_window.h`:
  ```c
  #define UI_LIST_POOL_SLOTS 12U
  #define UI_LIST_ROW_PITCH  54U
  #define UI_LIST_ROW_HEIGHT 48U
  #define UI_LIST_VIEWPORT_H 160U

  typedef enum {
      UI_FORMAT_FILTER_ALL = 0,
      UI_FORMAT_FILTER_FLAC,
      UI_FORMAT_FILTER_MP3,
      UI_FORMAT_FILTER_WAV,
      UI_FORMAT_FILTER_AIFF,
      UI_FORMAT_FILTER_COUNT
  } UiFormatFilter;

  typedef struct {
      uint32_t total_items;
      uint32_t first_item;
      uint32_t visible_count;
      int32_t scroll_y;
      int32_t saved_scroll_y[4]; /* indexed by BrowserTab */
      UiFormatFilter filter;
  } UiListWindow;

  void ui_list_window_init(UiListWindow *win);
  bool ui_list_format_matches(UiFormatFilter filter, const char *path);
  const char *ui_list_filter_caption(UiFormatFilter filter);
  int32_t ui_list_content_height(uint32_t total_items);
  int32_t ui_list_clamp_scroll(uint32_t total_items, int32_t scroll_y);
  void ui_list_compute_window(UiListWindow *win, uint32_t total_items, int32_t scroll_y);
  uint32_t ui_list_az_jump_index(int32_t rail_y, int32_t rail_height,
                                 uint32_t total_items, const uint8_t *first_chars);
  ```
- Exact `ui_list_az_jump_index()` behavior:
  - Maps `rail_y` (`0 .. rail_height - 1`) to 27 buckets: `0` = `'#'` (non-ASCII-letter), `1..26` = `'A'..'Z'`.
  - Scans `first_chars[0..total_items-1]` (uppercase ASCII initial or `0` for non-letter) for the first item `>= target_bucket`; if none is `>= target_bucket`, clamps to `total_items - 1`. When `first_chars == NULL` (e.g. non-alphabetical playlist), maps `rail_y` proportionally to `(rail_y * (total_items - 1)) / (rail_height - 1)`.
- Exact `player_ui.c` library layout:
  - `track_list` (`x=8, y=23, w=438, h=168`, `LV_SCROLLBAR_MODE_ACTIVE`, inertial `LV_DIR_VER` scrolling) contains ONE inner `list_spacer` (`w=428, h=ui_list_content_height(total_items)`) and a fixed pool of `UI_LIST_POOL_SLOTS (12)` pre-created reusable row containers (keeping tree depth `<= 5`, strictly below `iar/stack_usage.suc` cap of `6`, and `< 40 KiB` LVGL RAM even for `256` tracks!).
  - Slim right-edge A–Z scrubber rail (`az_rail`, `x=448, y=23, w=24, h=168`) accepts tap and vertical drag, calling `lv_obj_scroll_to_y(track_list, target_idx * UI_LIST_ROW_PITCH, LV_ANIM_OFF)` and flashing the active letter pill (`"M"`).
  - `lib_dock` (`y=195..229`): `Up` (`x=14, w=58`), `Rescan` (`x=76, w=82`), `Filter` cycle button (`x=162, w=88`, `"All"` / `"FLAC"` / `"MP3"` / `"WAV"` / `"AIFF"`), compact position label (`x=254, w=90`, `"1-4 / 256"`), plus compact scroll step buttons `<` (`x=348, w=52`) / `>` (`x=404, w=58`) for 1-tap page jumping alongside inertial drag!
  - Long-press on any track row toggles favorite and pops `"Added to Favs"` / `"Removed from Favs"` toast.
  - Per-tab `saved_scroll_y[active_tab]` is stored whenever scrolling or switching to `Now playing` and restored on return to `Library`.

- [ ] **Step 1: Write failing tests in `tests\ui_list_window_test.c` and `tests\player_ui_test.c`**

Create `tests\ui_list_window_test.c` (registered in `tests\run-host.ps1` `Ui` suite) asserting (Review Focus #4):
- `256`-item list: scrolling to `scroll_y = 0`, `scroll_y = 5400` (item `100`), and `scroll_y = 99999` (clamps cleanly to last page) always produces `visible_count <= 12U` and `first_item + visible_count <= 256U`.
- `0`-item list (empty library or empty format filter): `scroll_y` clamps to `0`, `visible_count == 0U`, `ui_list_content_height(0) == UI_LIST_VIEWPORT_H`.
- Format filter matching: `UI_FORMAT_FILTER_FLAC` matches `"0:/a.flac"` / `"0:/A.FLAC"` and rejects `.mp3`/`.wav`/`.aiff`; `UI_FORMAT_FILTER_ALL` matches all.
- A–Z jump index: given sorted initials `{'A','A','B','M','Z'}`: jumping to `'B'` returns `2`, jumping to absent `'G'` returns `3` (`'M'`), jumping to `'#'` returns `0`, jumping past `'Z'` returns `4`.
- In `tests\player_ui_test.c`, add assertions for:
  - Switching `Filter` button `All -> FLAC -> MP3 -> WAV -> AIFF -> All` filters visible tracks accurately (`WAV` shows only `chime.wav`; `FLAC` shows `0` tracks cleanly with zero crash!).
  - Scrolling a 20-track stub library (`stub_track_count = 20`) recycles the 12 pooled slots cleanly, tapping the 18th track plays index `17` (not a stale slot binding!), and returning from `Now playing` to `Library` restores the saved scroll offset.
  - Dragging `az_rail` jumps `track_list` scroll position to the matching track.

- [ ] **Step 2: Run `ui-list-window` and `player-ui` tests to verify RED**

Run: `& .\tests\run-host.ps1 -Suite Ui -Case ui-list-window -Configuration Debug ; & .\tests\run-host.ps1 -Suite Ui -Case player-ui -Configuration Debug`
Expected: FAIL with missing `ui_list_window.h` / `ui_list_window.c` and missing filter/rail widgets.

- [ ] **Step 3: Implement `app\ui_list_window.{h,c}` and wire the recycled scroller into `app\player_ui.c`**

- Implement `app\ui_list_window.h` and `app\ui_list_window.c`, add `app\ui_list_window.c` and `middleware\decoders\audio_format.c` to `player-ui` in `tests\run-host.ps1`, and add `app\ui_list_window.c` to `iar\SY-RTOS-MP3Player.ewp`.
- Replace `lv_obj_clean(track_list)` per-page recreation in `app\player_ui.c` with a 12-slot pre-allocated pool inside `list_spacer`, updated on `LV_EVENT_SCROLL` (`sync_list_window()`) and `rebuild_library()`. Keep all existing 4-tab (`All`, `Folders`, `Playlists`, `Favs`) semantics, `Up` / `Rescan`, and queue building identical.
- Wire `az_rail` touch/drag handler, `filter_button` cycle handler, long-press favorite toggle, and per-tab scroll persistence.

- [ ] **Step 4: Run full Phase 2 verification gate (Host All Debug+Release + IAR Debug)**

Run:
```powershell
& .\tests\run-host.ps1 -Suite All -Configuration Debug
& .\tests\run-host.ps1 -Suite All -Configuration Release
& 'C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\IarBuild.exe' '.\iar\SY-RTOS-MP3Player.ewp' -build Debug -log all
```
Expected: `PASS: All/Debug.`, `PASS: All/Release.`, and IAR Debug build `0` errors / `0` stack-usage warnings.

- [ ] **Step 5: Commit**

```bash
git add app/ui_list_window.h app/ui_list_window.c app/player_ui.c iar/SY-RTOS-MP3Player.ewp tests/ui_list_window_test.c tests/player_ui_test.c tests/run-host.ps1
git commit -m "ui(library): add 12-slot recycled inertial scroller, A-Z jump rail, and format filter"
```

---

## Phase 3 — LVGL 9 Visual Showcase

### Task 8: Waveform Capture in `spectrum.c`, Ambient Backdrop Generator in `ui_artwork.c`, Pure-Integer Vis/EQ Math (`ui_vis_eq.c`) & LVGL 9 Widget Enablement

**Files:**
- Modify: `config\lv_conf.h`
- Modify: `middleware\spectrum.h`
- Modify: `middleware\spectrum.c`
- Modify: `app\ui_artwork.h`
- Modify: `app\ui_artwork.c`
- Create: `app\ui_vis_eq.h`
- Create: `app\ui_vis_eq.c`
- Modify: `iar\SY-RTOS-MP3Player.ewp`
- Modify: `iar\stack_usage.suc`
- Modify: `tests\spectrum_test.c`
- Create: `tests\ui_vis_eq_test.c`
- Modify: `tests\run-host.ps1`

**Interfaces:**
- Consumes: `lv_draw_buf_t`, `lv_point_precise_t` from `lvgl.h`; `AUDIO_EQ_BANDS`, `AUDIO_EQ_MIN_DB`, `AUDIO_EQ_MAX_DB` from `middleware\audio_eq.h`.
- Produces in `config\lv_conf.h`:
  - `#define LV_USE_ARC 1`
  - `#define LV_USE_LINE 1`
  - `#define LV_USE_SCALE 1`
  - (`LV_USE_CANVAS` remains `0`.)
- Produces in `middleware\spectrum.h`:
  - `#define SPECTRUM_WAVE_SAMPLES 64U`
  - `int8_t wave[SPECTRUM_WAVE_SAMPLES];` appended to `SpectrumSnapshot` (`-100..+100` decimated mono waveform; zeroed on reset/silence/error; `< 10 µs` integer loop in `spectrum_analyze_block()`).
- Produces in `app\ui_artwork.h`:
  - `#define UI_AMBIENT_BACKDROP_W 32U`
  - `#define UI_AMBIENT_BACKDROP_H 18U`
  - `bool ui_artwork_make_ambient_backdrop(const lv_draw_buf_t *src, uint16_t *dst_rgb565, uint32_t dst_w, uint32_t dst_h);` — integer box-downsample of `ARGB8888` cover into `dst_w × dst_h` (`32×18 = 1,152 B`), dimmed to `72/256` (~28%) luminance for readable foreground text, followed by a 1-pass `3×3` integer box blur (`sum / 9`), packed to `RGB565`.
- Produces in `app\ui_vis_eq.h`:
  - `void ui_vis_map_waveform(const int8_t wave[SPECTRUM_WAVE_SAMPLES], int32_t x0, int32_t y_mid, int32_t width, int32_t half_amp, lv_point_precise_t out_pts[SPECTRUM_WAVE_SAMPLES]);`
  - `uint8_t ui_vu_ballistic_step(uint8_t current_level, uint8_t target_level);` — fast attack (`+45%` of delta, min `+1`), damped analog release (`-18%` of delta, min `-2`).
  - `void ui_vu_needle_endpoint(int32_t pivot_x, int32_t pivot_y, int32_t radius_px, uint8_t level_0_100, int32_t *tip_x, int32_t *tip_y);` — maps `0..100` (`-20 dB .. +3 dB`) to sweep angle `-50° .. +50°` around vertical using integer Q10 sine/cosine table.
  - `void ui_eq_build_curve_points(const int8_t bands_db[AUDIO_EQ_BANDS], int32_t x0, int32_t y_mid, int32_t width, int32_t half_h, lv_point_precise_t out_pts[17]);` — generates a smooth 17-point piecewise Catmull-Rom / quadratic-interpolated polyline (5 control nodes + 3 sub-segments per span, pure integer) clamped to `[-12..+12 dB]`.
  - `int8_t ui_eq_y_to_db(int32_t y, int32_t y_mid, int32_t half_h);` — maps finger `y` inside the EQ curve box to `-12..+12 dB` snapped to `3 dB` steps.

- [ ] **Step 1: Write failing unit tests in `tests\spectrum_test.c` and `tests\ui_vis_eq_test.c`**

- In `tests\spectrum_test.c`:
  - Verify `spectrum_reset()` zeroes all `64` `wave[]` samples.
  - Feed a `48 kHz` `1 kHz` sine at full-scale (`amp = 24000`, `1152` frames) -> assert `wave[]` oscillates both positive (`>= +50`) and negative (`<= -50`), stays within `[-100, +100]`, and silence zeroes `wave[]`.
- Create `tests\ui_vis_eq_test.c` (registered in `tests\run-host.ps1` `Ui` suite) asserting:
  - `ui_vis_map_waveform()` maps `wave[0] = 0`, `wave[16] = +100`, `wave[48] = -100` to exact `(x, y_mid)`, `(x, y_mid - half_amp)`, and `(x, y_mid + half_amp)` endpoints.
  - `ui_vu_ballistic_step()` rises faster than it falls and converges cleanly to `0` and `100`.
  - `ui_vu_needle_endpoint()` points left at `level = 0` (`tip_x < pivot_x`), straight up at `level = 50` (`tip_x == pivot_x, tip_y == pivot_y - radius_px`), and symmetrically right at `level = 100` (`tip_x > pivot_x`).
  - `ui_eq_build_curve_points()` places all 5 nodes at exact dB heights for `{+12, 0, -12, +6, -6}` with smooth monotonic midpoints and zero overshoot outside `[y_mid - half_h, y_mid + half_h]`; `ui_eq_y_to_db()` snaps cleanly to `3 dB` steps clamped to `[-12, +12]`.
  - `ui_artwork_make_ambient_backdrop()` converts a solid `ARGB8888` red (`0xFFFF0000`) `64×64` draw buffer into a dimmed dark-red `32×18` `RGB565` buffer with non-zero R and near-zero G/B, rejecting `NULL` or `0` dimensions.

- [ ] **Step 2: Run `spectrum` and `ui-vis-eq` tests to verify RED**

Run: `& .\tests\run-host.ps1 -Suite Decoder -Case spectrum -Configuration Debug ; & .\tests\run-host.ps1 -Suite Ui -Case ui-vis-eq -Configuration Debug`
Expected: FAIL with missing `SPECTRUM_WAVE_SAMPLES`, `wave`, `ui_vis_eq.h`, and `ui_artwork_make_ambient_backdrop`.

- [ ] **Step 3: Implement waveform capture, backdrop blur, `ui_vis_eq.{h,c}`, and enable `ARC`/`LINE`/`SCALE`**

- Enable `LV_USE_ARC 1`, `LV_USE_LINE 1`, `LV_USE_SCALE 1` in `config\lv_conf.h`.
- Extend `middleware\spectrum.h` / `middleware\spectrum.c` to decimate 64 mono samples (`stride = frames / SPECTRUM_WAVE_SAMPLES`, or clamped linear index when `frames < 64U`) into `out->wave[0..63]` inside `spectrum_analyze_block()` (skipping DC/FIR overhead; simple `(L + R) >> 1` scaled by `* 100 / 32768`, clamped to `[-100, 100]`).
- Implement `ui_artwork_make_ambient_backdrop()` in `app\ui_artwork.c` and `app\ui_vis_eq.{h,c}`, adding `app\ui_vis_eq.c` to `iar\SY-RTOS-MP3Player.ewp` and `player-ui` in `tests\run-host.ps1`.
- Inspect IAR stack-usage output after enabling `lv_arc.c`, `lv_line.c`, `lv_scale.c` and add any required `iar\stack_usage.suc` rules.

- [ ] **Step 4: Run host tests and IAR Debug build to verify GREEN**

Run:
```powershell
& .\tests\run-host.ps1 -Suite Decoder -Case spectrum -Configuration Debug
& .\tests\run-host.ps1 -Suite Decoder -Case spectrum -Configuration Release
& .\tests\run-host.ps1 -Suite Ui -Case ui-vis-eq -Configuration Debug
& .\tests\run-host.ps1 -Suite Ui -Case ui-vis-eq -Configuration Release
& 'C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\IarBuild.exe' '.\iar\SY-RTOS-MP3Player.ewp' -build Debug -log all
```
Expected: PASS in Debug & Release; IAR Debug build `0` errors / `0` stack-usage warnings.

- [ ] **Step 5: Commit**

```bash
git add config/lv_conf.h middleware/spectrum.h middleware/spectrum.c app/ui_artwork.h app/ui_artwork.c app/ui_vis_eq.h app/ui_vis_eq.c iar/SY-RTOS-MP3Player.ewp iar/stack_usage.suc tests/spectrum_test.c tests/ui_vis_eq_test.c tests/run-host.ps1
git commit -m "ui(phase3): enable LVGL arc/line/scale, add spectrum waveform, ambient backdrop, and vis/EQ math"
```

---

### Task 9: Multi-Mode Visualizer (`Vis` Curtain) & Interactive 5-Band EQ Curve + Radial Arc Controls (`Audio` Curtain)

**Files:**
- Modify: `app\player_ui.c`
- Modify: `iar\stack_usage.suc`
- Modify: `tests\player_ui_test.c`

**Interfaces:**
- Consumes: `SPECTRUM_WAVE_SAMPLES`, `SpectrumSnapshot.wave` from `middleware\spectrum.h`; `ui_vis_map_waveform`, `ui_vu_ballistic_step`, `ui_vu_needle_endpoint`, `ui_eq_build_curve_points`, `ui_eq_y_to_db` from `app\ui_vis_eq.h`; `audio_eq_preset_bands` from `middleware\audio_eq.h`.
- Produces inside `app\player_ui.c`:
  - **4-Mode `Vis` Curtain (`VisMode` enum):**
    1. `VIS_MODE_BARS` (default): enhanced 12-band bars + peak hold + stereo VU bars.
    2. `VIS_MODE_MIRRORED`: center-axis (`y = 44`) symmetrical Hi-Fi bars expanding both up and down with dynamic album palette colors.
    3. `VIS_MODE_OSCILLOSCOPE`: `lv_line` (`vis_wave_line`, 64 `lv_point_precise_t` points, `2 px` rounded stroke in `active_palette.accent_glow`) over subtle center & quartile grid lines.
    4. `VIS_MODE_ANALOG_VU`: two classic warm-amber/accent `lv_arc` dB scale arcs (`-20 dB .. +3 dB`, `220°..320°`) with `lv_line` stereo needles (`L` centered at `x=118, y=94`, `R` centered at `x=346, y=94`, `r=62 px`) driven by `ui_vu_ballistic_step()` + `ui_vu_needle_endpoint()`.
    - Tapping inside `vis_curtain` cycles `Bars -> Mirror -> Scope -> VU -> Bars` and updates a subtle top-right mode badge (`"Bars"` / `"Mirror"` / `"Scope"` / `"VU"`); tapping the header `Vis` button or swiping up closes `vis_curtain`.
  - **Interactive 5-Band EQ Curve & Radial Arc Controls (`Audio` Curtain):**
    - Compact Row 2 (`y=40, h=28`) with zero overlap inside `464×110`: `HP` (`x=40, w=44`), `Spk` (`x=88, w=46`), `Both` (`x=138, w=52`), `sleep_timer_button` (`x=194, w=100`), `"Curve"`/`"Bands"` toggle button (`x=298, w=56`), compact `26×26` `lv_arc` radial volume feedback ring (`vol_arc`, `0..100%`, non-interactive, at `x=358, y=41`, keeping `now_view`'s `vol_objs` 3-widget disjoint layout test unchanged), and `codec_info_label` (`x=388, y=45, w=68`).
    - Default view (`Bands`) keeps `eq_band_buttons[0..4]` (`x=152..456, y=74`) and upgrades the Balance zone (`x=44..108, y=74`) with a `28×28` `lv_arc` radial gauge (`bal_arc`, `-12..+12 dB`, `LV_ARC_MODE_SYMMETRICAL` at `x=44, y=74`) alongside `balance_label` (`x=74, w=34`).
    - `"Curve"` view hides the bottom 5-band buttons and shows `eq_curve_panel` (`x=152, y=70, w=304, h=36`) containing `lv_line` (`eq_curve_line`, 17-point spline from `ui_eq_build_curve_points()`), zero-dB reference line, and 5 draggable/tappable node dots (`80 Hz`, `250 Hz`, `1 kHz`, `4 kHz`, `12 kHz`) that map vertical touch drag via `ui_eq_y_to_db()`, immediately sending `PLAYER_COMMAND_EQ_BAND` and syncing presets (`Flat`/`Bass`/`Vocal`/`Rock`/`Cust`) in real time!

- [ ] **Step 1: Write failing tests in `tests\player_ui_test.c`**

Add assertions in `tests\player_ui_test.c`:
- Open `Vis` curtain, tap inside `vis_curtain` 4 times while feeding mock `SpectrumSnapshot` (`bands`, `vu_left=80`, `vu_right=40`, `wave` sine):
  - Assert mode badge transitions `"Bars"` -> `"Mirror"` -> `"Scope"` -> `"VU"` -> `"Bars"`.
  - In `Scope` mode, assert `vis_wave_line` is visible and renders non-flat oscilloscope pixels.
  - In `VU` mode, assert dual analog VU arcs and needle lines are visible and update as `vu_left`/`vu_right` change.
  - Tap header `"Vis"` button -> assert `vis_curtain` closes cleanly and `hero_card` returns.
- Open `Audio` curtain, click `"Curve"` toggle:
  - Assert `eq_curve_panel` is visible and reflects `Rock` preset when `"Rock"` is clicked.
  - Press and drag node `0` (`80 Hz`) upward inside `eq_curve_panel` -> assert `PLAYER_COMMAND_EQ_BAND` fires for band `0` with positive gain (`+6..+12 dB`) and switches active preset to `Cust`.
  - Click `"Bands"` toggle -> assert 5-band buttons return with updated `"80:+..."` caption.

- [ ] **Step 2: Run `player-ui` test to verify RED**

Run: `& .\tests\run-host.ps1 -Suite Ui -Case player-ui -Configuration Debug`
Expected: FAIL on missing mode badge, oscilloscope/VU widgets, and `"Curve"` EQ view.

- [ ] **Step 3: Implement multi-mode `Vis` curtain and interactive EQ curve + radial arcs in `app\player_ui.c`**

- Implement the 4 `Vis` sub-views cleanly inside `vis_curtain` (keeping child nesting depth `<= 4`), updating only the active sub-view in `refresh_visualizer()` and syncing dynamic palette colors in `apply_dynamic_palette()`.
- Implement `eq_curve_panel` + `eq_curve_touch_event` + `bal_arc` inside `audio_curtain`, keeping `audio_curtain` layout strictly non-overlapping (`464×110`).
- Update `iar\stack_usage.suc` if any new LVGL `arc`/`line` draw or event callbacks require entries.

- [ ] **Step 4: Run `player-ui` (Debug & Release) and IAR Debug build to verify GREEN**

Run:
```powershell
& .\tests\run-host.ps1 -Suite Ui -Case player-ui -Configuration Debug
& .\tests\run-host.ps1 -Suite Ui -Case player-ui -Configuration Release
& 'C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\IarBuild.exe' '.\iar\SY-RTOS-MP3Player.ewp' -build Debug -log all
```
Expected: `player-ui` PASS in Debug & Release; IAR Debug build `0` errors / `0` stack-usage warnings.

- [ ] **Step 5: Commit**

```bash
git add app/player_ui.c iar/stack_usage.suc tests/player_ui_test.c
git commit -m "ui(showcase): add 4-mode visualizer and interactive 5-band EQ curve with radial arcs"
```

---

### Task 10: Smooth Hardware-Rotated Vinyl Turntable, Cover Cross-Fade & Subtle Ambient Backdrop

**Files:**
- Modify: `app\player_ui.c`
- Modify: `tests\player_ui_test.c`

**Interfaces:**
- Consumes: `ui_artwork_make_ambient_backdrop`, `UI_AMBIENT_BACKDROP_W`, `UI_AMBIENT_BACKDROP_H` from `app\ui_artwork.h`; `lv_image_set_pivot`, `lv_image_set_rotation`, `lv_image_set_scale_x`, `lv_image_set_scale_y`, `lv_image_set_antialias` from `lvgl.h`.
- Produces inside `app\player_ui.c`:
  - Pre-renders static vinyl discs ONCE during `player_ui_init()`:
    - `boot_splash_render_vinyl(boot_vinyl_pixels, BOOT_SPLASH_VINYL_SIZE, 0U, false)` with `lv_image_set_pivot(boot_vinyl, 44, 44)`.
    - `boot_splash_render_vinyl(default_cover_pixels, BOOT_SPLASH_COVER_SIZE, 0U, false)` (circular vinyl disc without rectangular corners so rotation stays circular inside rounded `cover_glow`) with `lv_image_set_pivot(cover, 48, 48)`.
  - `update_boot_overlay()` and `update()` (when `cover_pixels == NULL && playing`) step integer tenth-degree angle (`0..3599`) at `30–60 Hz` via `lv_image_set_rotation()` instead of calling `boot_splash_render_vinyl()` every frame. When a real embedded cover is bound (`bind_cover()`), reset `lv_image_set_rotation(cover, 0)` cleanly!
  - **Cover Cross-Fade (`200 ms`):** On `bind_cover()` (or `bind_default_cover()` on track change), animate `lv_obj_set_style_image_opa(cover, 0 -> 255)` over `PALETTE_MORPH_MS` (`200 ms`, `lv_anim_path_ease_out`), synchronized with `transition_dynamic_palette()`.
  - **Subtle Ambient Backdrop (`32×18` RGB565 = `1,152 B` static):** On `bind_cover()`, generate `ambient_backdrop_pixels[32 * 18]` via `ui_artwork_make_ambient_backdrop()` and bind `now_backdrop_img` (behind `now_view` children, scaled to `480×234` with antialias enabled, `opa = 140`, hidden when no cover artwork is bound).
  - **Cover Progress Arc (`lv_arc`):** Thin `2 px` non-interactive `lv_arc` (`cover_progress_arc`, `104×104` around `cover_glow` at `(14, 7)`, `LV_OBJ_FLAG_CLICKABLE` removed so tapping `cover` still registers cleanly, `0..1000` permille) mirroring playback progress smoothly alongside `seek_slider`.

- [ ] **Step 1: Write failing tests in `tests\player_ui_test.c`**

Add assertions in `tests\player_ui_test.c`:
- **Smooth vinyl rotation without CPU re-rasterization:** During boot and during no-artwork playback on `Now playing`, advance `300 ms` -> assert `lv_image_get_rotation(boot_vinyl) > 0` (during boot) and `lv_image_get_rotation(cover) > 0` (during playing fallback vinyl), and when binding an embedded PNG cover -> assert `lv_image_get_rotation(cover) == 0`.
- **Cover cross-fade & ambient backdrop:** Immediately after `bind_cover()`, assert `cover` image opacity animates from `< 255` to `255` over `200 ms`, `now_backdrop_img` becomes visible with non-zero tinted RGB565 pixels, and switching to a no-artwork track hides `now_backdrop_img` cleanly.
- **Cover progress arc:** While playing at `50%` track duration, assert `cover_progress_arc` value equals `500` (`±5`).

- [ ] **Step 2: Run `player-ui` test to verify RED**

Run: `& .\tests\run-host.ps1 -Suite Ui -Case player-ui -Configuration Debug`
Expected: FAIL because `lv_image_get_rotation(cover)` stays `0` and backdrop/progress arc do not exist yet.

- [ ] **Step 3: Implement rotated vinyl, cover cross-fade, ambient backdrop, and cover progress arc in `app\player_ui.c`**

- Update `player_ui_init()`, `update_boot_overlay()`, `update()`, `bind_cover()`, `bind_default_cover()`, and `refresh_live_status()` as specified in Interfaces.
- Keep `cover_render_check()` compatibility: ensure after advancing `250 ms` post-bind, `cover` reaches full `LV_OPA_COVER` (`255`) so pixel assertions match identically.

- [ ] **Step 4: Run `player-ui` (Debug & Release) and IAR Debug build to verify GREEN**

Run:
```powershell
& .\tests\run-host.ps1 -Suite Ui -Case player-ui -Configuration Debug
& .\tests\run-host.ps1 -Suite Ui -Case player-ui -Configuration Release
& 'C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\IarBuild.exe' '.\iar\SY-RTOS-MP3Player.ewp' -build Debug -log all
```
Expected: `player-ui` PASS in Debug & Release; IAR Debug build `0` errors / `0` project warnings.

- [ ] **Step 5: Commit**

```bash
git add app/player_ui.c tests/player_ui_test.c
git commit -m "ui(polish): switch vinyl to LVGL rotation, add cover cross-fade, ambient backdrop, and progress arc"
```

---

### Task 11: Full-Screen Ambient / Desk Showcase Mode & Final Whole-Roadmap Verification

**Files:**
- Modify: `middleware\persist_store.h`
- Modify: `middleware\persist_store.c`
- Modify: `app\player_ui.c`
- Modify: `iar\stack_usage.suc`
- Modify: `tests\persist_store_test.c`
- Modify: `tests\player_ui_test.c`
- Modify: `README.md`

**Interfaces:**
- Consumes: `ui_artwork_make_ambient_backdrop`, `boot_splash_render_vinyl`, `lv_draw_buf_create`, `lv_draw_buf_destroy`, `lv_image_set_rotation`, `lv_arc`, `lv_bar`, `lv_anim`.
- Produces in `middleware\persist_store.h`:
  - `PERSIST_SCREEN_TIMEOUT_AMBIENT = 3` appended to `PersistScreenTimeout` (`PERSIST_MAX_SCREEN_TIMEOUT_MODE` bumped from `2U` to `3U` in `middleware\persist_store.c`; `PersistRecord` remains `2048 B` with identical field offsets).
- Produces in `app\player_ui.c`:
  - `SCREEN_AMBIENT` added to `ActiveScreen`.
  - **Entry triggers:**
    1. Tapping `cover` (`96×96`) on `SCREEN_NOW` enters `SCREEN_AMBIENT`.
    2. When `persist_state.screen_timeout_mode == PERSIST_SCREEN_TIMEOUT_AMBIENT` (`"Sleep: Amb"` in `Stats` header cycle `60s -> 30s -> Off -> Amb -> 60s`), `30 s` of idle time while `PLAYER_PLAYING` enters `SCREEN_AMBIENT` instead of turning backlight off.
  - **Layout (`480×272`, hides `header_bar`):**
    - Stretched `32×18` ambient backdrop behind `ambient_view` (`opa = 180`).
    - Left (`200×200` at `(20, 36)`): crisp scaled `cover_pixels` (up to `512×512` source) with ambient colored glow + `lv_arc` progress ring (`208×208` at `(16, 32)`), OR lazily allocated `180×180` `RGB565` `ambient_vinyl_buf` (`lv_draw_buf_create(180, 180, LV_COLOR_FORMAT_RGB565, LV_STRIDE_AUTO)` in `LV_MEM`, taking `0 B` of `.sdram`) rendered once via `boot_splash_render_vinyl()` and rotated smoothly via `lv_image_set_rotation()`.
    - **Memory-safety invariant (Review Focus #5):** Whenever leaving `SCREEN_AMBIENT` OR *before* calling `ui_artwork_decode()` in `bind_cover()`, destroy `ambient_vinyl_buf` (`lv_draw_buf_destroy` + reset pointer to `NULL`) so `LODEPNG_MAX_ALLOC` (`3 MiB`) never competes with the `64.8 KiB` vinyl buffer.
    - Right (`x = 232, w = 236`): Oversized Track Title (`24 px` / `text_font`), Artist · Album, codec pill (`FLAC 24b/48k` / `MP3 44.1k`), prominent current + next synced lyric lines, and full-width bottom `3 px` accent progress bar (`y = 269, w = 480`).
    - **Auto-hiding overlay controls (`3000 ms`):** Tapping anywhere on `ambient_view` reveals translucent `Prev / Play-Pause / Next / Exit` pills (`ambient_controls`, centered bottom `y = 216, h = 40`) with `160 ms` fade-in and auto-fades out (`220 ms`) after `3000 ms` of inactivity; tapping `Exit` or swiping up returns smoothly to `SCREEN_NOW` and restores `header_bar`.

- [ ] **Step 1: Write failing tests in `tests\persist_store_test.c` and `tests\player_ui_test.c`**

- In `tests\persist_store_test.c` (Review Focus #5):
  - Assert `PERSIST_SCREEN_TIMEOUT_AMBIENT (3U)` persists and reloads cleanly across BKPSRAM & QSPI, while invalid value `4U` is rejected and defaults cleanly.
- In `tests\player_ui_test.c`:
  - Update existing `"Sleep: Off"` cycle test (`Sleep: 30s -> Sleep: Off -> Sleep: Amb -> Sleep: 60s`).
  - **Ambient Desk Mode trigger, layout, auto-hiding controls & vinyl-to-PNG safety (Review Focus #5):**
    - On `Now playing` with no artwork, tap `cover` (`96×96`) -> assert `header_bar` hidden, `ambient_view` visible, `ambient_vinyl_buf` active and rotating (`lv_image_get_rotation > 0`), title/artist/codec/lyrics visible.
    - Tap `ambient_view` -> assert `Prev / Play-Pause / Next / Exit` overlay pills appear; advance `3300 ms` -> assert overlay pills auto-hide cleanly.
    - Switch to a track with embedded PNG cover while in `SCREEN_AMBIENT` -> assert `ambient_vinyl_buf` is freed prior to decode, `diagnostics.image_error == 0`, and `200×200` cover renders cleanly with `lv_image_get_rotation == 0`.
    - Tap `ambient_view` then click `"Exit"` -> assert `SCREEN_NOW` and `header_bar` return cleanly.
    - Select `"Sleep: Amb"` in `Stats`, return to `Now playing` while playing, advance `30,500 ms` -> assert enters `SCREEN_AMBIENT` with `display_backlight_enabled() == true`!

- [ ] **Step 2: Run `persist-store` and `player-ui` tests to verify RED**

Run: `& .\tests\run-host.ps1 -Suite Storage -Case persist-store -Configuration Debug ; & .\tests\run-host.ps1 -Suite Ui -Case player-ui -Configuration Debug`
Expected: FAIL with undeclared `PERSIST_SCREEN_TIMEOUT_AMBIENT` and missing `SCREEN_AMBIENT` UI.

- [ ] **Step 3: Implement `PERSIST_SCREEN_TIMEOUT_AMBIENT`, `SCREEN_AMBIENT`, and update `README.md`**

- Update `middleware\persist_store.h` and `middleware\persist_store.c`.
- Implement `SCREEN_AMBIENT` widgets, lazy `180×180` `LV_MEM` vinyl allocation/teardown (including teardown at top of `bind_cover()`), `3000 ms` auto-hiding overlay controls, cover tap trigger, and `"Sleep: Amb"` idle transition in `app\player_ui.c`.
- Update `iar\stack_usage.suc` if needed and document the new hardware graphics pipeline, gestures, inertial library, multi-mode visualizer, EQ curve, and Ambient Desk Mode concisely in `README.md`.

- [ ] **Step 4: Run complete final verification gate (Host All Debug+Release, IAR Debug + `.map` budget audit)**

Run:
```powershell
& .\tests\run-host.ps1 -Suite All -Configuration Debug
& .\tests\run-host.ps1 -Suite All -Configuration Release
& 'C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\IarBuild.exe' '.\iar\SY-RTOS-MP3Player.ewp' -build Debug -log all
```
Inspect `iar\Debug\List\SY-RTOS-MP3Player.map` to verify:
- `__ICFEDIT_size_heap__ = 0` (`HEAP` = `0 B`).
- `.sdram` used bytes leaves `>= 100 KiB` (`>= 102,400 B`) free inside `0xC04C0000..0xC07FFFFF` (`3,328 KiB`).
- IAR static stack usage analysis passes with `0` errors and `0` warnings outside unmodified LVGL remarks.
- Record hardware bench checklist for user-operated board verification: `underrun=0`, `dec_err=0`, `sd_err=0`, `ui`/`msp` stack headroom `>= 25%` (`tools\phase2_check.py`), and Option A vs Option B (`DISPLAY_RENDER_MODE_DIRECT=1`) `frame_ms`/`dma2d`/`vsync` comparison on target silicon.

- [ ] **Step 5: Commit**

```bash
git add middleware/persist_store.h middleware/persist_store.c app/player_ui.c iar/stack_usage.suc tests/persist_store_test.c tests/player_ui_test.c README.md
git commit -m "ui(ambient): add full-screen Ambient Desk Mode and complete UI/UX roadmap"
```
