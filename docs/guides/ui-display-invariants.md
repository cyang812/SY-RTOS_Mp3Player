# UI, Display & DMA2D Performance Invariants

Hardware target: STM32F746G-Discovery (`480x272` RK043FN48H @ `9.6 MHz` pixel clock = `59.3 Hz` / `16.86 ms` VSYNC, Cortex-M7 D-Cache on SRAM1 & SDRAM `0xC0080000..0xC07FFFFF`, non-cacheable `FB0`/`FB1` in MPU Region 5 `0xC0000000..0xC007FFFF`).

## 1. Keep LVGL Drawing on the DMA2D Fast Path

[display_dma2d.c](../../bsp/display_dma2d.c) accelerates only:
- **Fills (`DMA2D_R2M`):** `radius == 0`, `grad.dir == LV_GRAD_DIR_NONE`, area `>= 128 px`.
- **Images (`DMA2D_M2M` / `DMA2D_M2M_BLEND`):** `scale_x == scale_y == LV_SCALE_NONE`, `rotation == 0`, `clip_radius == 0`, `LV_COLOR_FORMAT_RGB565` or `LV_COLOR_FORMAT_ARGB8888`.

Rules for [player_ui.c](../../app/player_ui.c) and [ui_artwork.c](../../app/ui_artwork.c):
- Give full-screen view containers (`library_view`, `now_view`, `stats_view`, `usb_view`, `ambient_view`) solid fills (`LV_GRAD_DIR_NONE`), including inside `apply_dynamic_palette()`.
- Pre-upscale blurred backdrops once into 1:1 `RGB565` buffers (`LV_OPA_COVER`, `scale == LV_SCALE_NONE`, `antialias = false`) via `ui_artwork_upscale_backdrop()`.
- Pre-downscale decoded covers once into 1:1 `ARGB8888` thumbnails (`96x96` Now Playing, lazy `200x200` Ambient) via `ui_artwork_downscale_cover()` and bake rounded corners directly into the alpha channel with `ui_artwork_apply_rounded_mask()` while keeping `radius = 0` and `clip_corner = false` on the image widget.
- Animate screen and curtain transitions with opaque position slides (`LV_OPA_COVER`) and use thin borders instead of large software box-shadows (`shadow_width`).
- Disable runtime antialiasing (`lv_image_set_antialias(..., false)`) on pre-antialiased rotating vinyl sprites.

**Checkable gate:** On live hardware `Now playing` with embedded art, `[ui]` `dma2d` advances `>= 3` ops/frame (`0` DMA2D errors). `~1.0` op/frame means only `prev_dirty` sync ran and LVGL fell back to CPU software rendering.

## 2. Avoid Cooperative Decode Yield Starvation

In [artwork_yield](../../app/player_ui.c) (`UiArtworkYield` callback passed to `ui_artwork_decode()`):
- Schedule the next UI refresh deadline **after** `lv_timer_handler()` returns (`artwork_yield_next_ms = os_time_ms() + 64U`).
- Recording the timestamp *before* `lv_timer_handler()` breaks whenever a VSYNC-waiting frame exceeds the yield interval: every subsequent `check_yield()` immediately re-triggers a full render + VSYNC wait and starves PNG/JPEG decoding to `>20 s`.

**Checkable gate:** Slow-flush regression check in [player_ui_test.c](../../tests/player_ui_test.c) (`mock_flush_stall_ms = 55U`) bounds mid-decode flushes to `<= 3`, and real FLAC/M4A cover decode on hardware completes in `<= 2 s`.

## 3. Keep UI/Display Hot Paths Optimized in IAR Debug

Project-level `Debug` in [SY-RTOS-MP3Player.ewp](../../iar/SY-RTOS-MP3Player.ewp) compiles at `-On` (`CCOptLevel=0`).
- Assign per-group / per-file `-Oh` (`CCOptLevel=3`, `CCOptLevelSlave=3`, `CCOptStrategy=1`) to pixel loops, LVGL, display drivers, and hot UI code (`Helix`, `Decoders`, `LVGL`, `ui_artwork.c`, `boot_splash.c`, `font_pack.c`, `display.c`, `display_dma2d.c`, `player_ui.c`, `ui_gesture.c`, `ui_list_window.c`, `ui_vis_eq.c`).
- Leaving `LVGL` or `display.c` at `-On` adds ~20–30 ms/frame and ~68 KB Flash.

## 4. Align Frame Pacing & 180° Flush to LTDC VSYNC

- Keep `LV_DEF_REFR_PERIOD` in [lv_conf.h](../../config/lv_conf.h) slightly below the `16.86 ms` hardware VSYNC period (`14 ms`) to prevent integer-millisecond beat skips against `59.3 Hz`.
- In `player_ui_task()`, when a step waited for LTDC VSYNC (`vsync_waits` incremented), resume immediately if `frame_ms >= 14 ms` (or sleep only `14 - frame_ms` when early) so active frames retain the full `16.86 ms` VSYNC budget; when idle, sleep `lv_timer_handler()`'s returned wait time clamped to `1..14 ms`.
- Keep the 180°-rotated reversal loop in `display_flush_ex()` ([display.c](../../bsp/display.c)) writing 32-bit aligned pixel pairs into uncached `FB0`/`FB1` to halve FMC transactions.

## 5. Preserve `LV_MEM` vs `.sdram` Headroom

- Keep `.sdram` (`0xC04C0000..0xC07FFFFF`) free headroom `>= 100 KiB` (verify in `iar/Debug/List/SY-RTOS-MP3Player.map`).
- Place transient/pre-scaled artwork caches (`now_backdrop_buf`, `cover_thumb_pixels`, lazy Ambient buffers) in `LV_MEM` (`4,352 KiB`), and release **all** UI artwork caches before calling `ui_artwork_decode()` and when leaving `SCREEN_AMBIENT` so `LODEPNG_MAX_ALLOC` (`3 MiB`) retains the full pool.

## 6. LTDC, DMA2D & Touch Hardware Register Traps

- **LTDC Layer 1 (`ARGB4444` HUD):** Configure `LTDC_BLENDING_FACTOR1_PAxCA` and `LTDC_BLENDING_FACTOR2_PAxCA` so per-pixel alpha applies; `CA` alone renders opaque boxes.
- **DMA2D IT disable:** Clear interrupt-enable bits in `DMA2D->CR` without writing `DMA2D_CR_START` via read-modify-write.
- **VSYNC reload serialization:** Disable `LTDC_IT_RR`, clear `LTDC_FLAG_RR`, and clear `DISP_EVT_VSYNC` atomically under `PRIMASK` around `HAL_LTDC_Reload(LTDC_RELOAD_VERTICAL_BLANKING)`.
- **FT5336 raw `GEST_ID`:** Mask raw chip `GEST_ID` at the `player_ui.c` `touch_read()` boundary unless transposed+180° hardware gesture axes are explicitly bench-verified.
- **List `↑ Up` button:** Keep `↑ Up` enabled in flat list views whenever `scroll_y > 0` (scroll-to-top), and disable only at `scroll_y == 0` when no parent folder/playlist exists.
