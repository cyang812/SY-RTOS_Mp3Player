# Boot Splash Animation & Default Album Placeholder Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Eliminate the power-on black screen with an instant pre-backlight splash + smooth `62.5 Hz` LVGL spinning-vinyl boot intro, optimize QSPI CJK font CRC startup (`~3.1 s -> ~30 ms`), and replace all `"No artwork"` / `"Loading..."` states on Now Playing with a crisp `104×104` Cyan-Teal Vinyl Disc placeholder.

**Architecture:** A pure-integer, LVGL-independent `middleware/boot_splash` module renders both the `480×272` RGB565 Frame-0 boot splash (called by `display_init()` before enabling the LCD backlight) and anti-aliased `RGB565` Cyan-Teal Vinyl Disc frames at arbitrary rotation angles. `font_pack_open()` switches from bit-by-bit CRC-32 to a `16`-entry nibble table (`-Ohs`), while `app/player_ui.c` drives a `1,200 ms` `62.5 Hz` LVGL boot overlay (`boot_view`) that dismisses cleanly once SD scanning finishes and binds a permanent `104×104` Vinyl placeholder whenever no decoded track cover is active.

**Tech Stack:** C11, IAR EWARM `9.x` (`--fpu=None`, zero C heap), LVGL 9 (`RGB565` display, partial render strips), STM32F746G-DISCO LTDC/SDRAM/QSPI, MSVC `/W4 /WX` host test suites (`tests/run-host.ps1`).

**Spec:** `docs/superpowers/specs/2026-11-29-boot-splash-and-cover-placeholder-design.md`

## Global Constraints

- `FPU = None` (`--fpu=None`): zero `float` / `double` literals, types, or math calls anywhere in production code.
- Zero C heap (`__ICFEDIT_size_heap__ = 0`) and zero new `.sdram` arrays (`1,472 B` spare in `.sdram`); static pixel buffers live in internal SRAM1 (`> 120 KiB` free) or `.rodata` Flash (`> 600 KiB` free), never pinning blocks inside LVGL's `4.5 MiB` cover decode pool.
- Preserve task priorities `audio (0) > reader (1) > status (2) > ui (3) > idle` and single-owner FatFs (`player_reader_task`).
- Exact boot typography: **`SY-RTOS`** primary title and **`DIGITAL AUDIO PLAYER`** subtitle.
- Remove `cover_status` and all `"No artwork"`, `"Loading..."`, `"Cover limited"`, and `"Cover error"` UI labels while keeping `diagnostics.image_error` intact for `[ui]` UART reporting.
- Host suites (`tests/run-host.ps1 -Suite All -Configuration Debug` and `Release`) and `IarBuild.exe .\iar\SY-RTOS-MP3Player.ewp -make Debug -log warnings` must pass with `0` errors and `0` warnings.

## Review Focus

1. **Cover scale reset on track switch / fallback:** After displaying a scaled real cover (e.g., `320×320` at scale `83`), switching to a track with `METADATA_NONE`, `METADATA_LIMIT`, corrupt cover, or mid-decode switch must reset `lv_image_set_scale(cover, LV_SCALE_NONE)` when rebinding `&default_cover_descriptor` so the `104×104` vinyl placeholder never shrinks, and must never pass `&default_cover_descriptor` to `lv_draw_buf_destroy()`.
2. **Slow SD library scan exceeding `1,200 ms`:** If `library.status == LIBRARY_SCANNING` lasts longer than `1,200 ms`, `boot_view` must hold at `92%` and keep animating smoothly rather than cutting early to an unfinished library view, then hide as soon as `library.status != LIBRARY_SCANNING`.
3. **Empty or faulted SD card at boot (`LIBRARY_EMPTY` / `LIBRARY_ERROR`):** Because `library.status != LIBRARY_SCANNING` is true for `LIBRARY_IDLE`, `LIBRARY_READY`, `LIBRARY_EMPTY`, `LIBRARY_LIMIT`, and `LIBRARY_ERROR`, `boot_view` must still exit cleanly at `1,200 ms` into `Music library` so `Rescan` remains reachable.
4. **Zero idle redraws after boot dismisses:** Once `boot_view` hides (`boot_active == false`), `player_ui_step()` on an idle `Music library` screen must produce `0` `display_flush()` calls across subsequent frames.
5. **Pre-backlight ordering & failed-SDRAM safety in `display_init()`:** `boot_splash_render_screen()` must execute only after `memory_init()` and SDRAM MPU regions `4` & `5` succeed, and strictly *before* `HAL_GPIO_WritePin(GPIOI, GPIO_PIN_12, GPIO_PIN_SET)` / `GPIOK_PIN_3`.

---

### Task 1: Fast Nibble-Table Font CRC & Pre-Backlight `480×272` Boot Splash

**Files:**
- Create: `middleware/boot_splash.h`
- Create: `middleware/boot_splash.c`
- Modify: `middleware/font_pack.c:15-26`
- Modify: `bsp/display.c:235-250`
- Modify: `iar/SY-RTOS-MP3Player.ewp:210-235`
- Modify: `tests/run-host.ps1:67-73`
- Test: `tests/font_pack_test.c`
- Test: `tests/display_startup_test.c`

**Interfaces:**
- Consumes: `DISPLAY_WIDTH` (`480U`), `DISPLAY_HEIGHT` (`272U`) from `bsp/display.h`.
- Produces (`middleware/boot_splash.h`):
  ```c
  #ifndef BOOT_SPLASH_H
  #define BOOT_SPLASH_H

  #include <stdbool.h>
  #include <stdint.h>

  #define BOOT_SPLASH_COVER_SIZE 104U
  #define BOOT_SPLASH_VINYL_SIZE 88U

  void boot_splash_render_vinyl(uint16_t *pixels, uint32_t size,
                                uint32_t angle_deg, bool card_frame);
  void boot_splash_render_screen(uint16_t *framebuffer, uint32_t width, uint32_t height);

  #endif
  ```

- [ ] **Step 1: Write failing tests in `tests/font_pack_test.c` and `tests/display_startup_test.c`**

In `tests/font_pack_test.c`, add multi-offset single-bit corruption checks (header byte `16`, record byte `33`, last glyph byte `57`) and an unaligned-length fixture check verifying `font_pack_open()` still matches the exact IEEE 802.3 CRC-32 (`0xEDB88320`).

In `tests/display_startup_test.c` (include `"boot_splash.h"`):
1. Record a boolean `splash_present_before_backlight` inside `HAL_GPIO_WritePin()` when `port == GPIOI && pins == GPIO_PIN_12`:
   ```c
   const uint16_t *fb = (const uint16_t *)0xC0000000U;
   /* Backdrop at (0,0) is dark navy (non-zero), vinyl center label around (240,86) is cyan-teal,
    * title band around y=150..185 has bright white/slate glyph pixels, and progress bar at y=206 has non-zero track. */
   splash_present_before_backlight =
       fb[0] != 0U &&
       fb[86U * DISPLAY_WIDTH + 240U] != fb[0] &&
       fb[206U * DISPLAY_WIDTH + 240U] != fb[0];
   ```
2. Assert `splash_present_before_backlight` after every successful `display_init()`, and also unit-test `boot_splash_render_vinyl()` directly for both `(104U, 45U, true)` and `(88U, 0U, false)` vs `(88U, 90U, false)` (verifying pure `#101B27` RGB565 `0x10C4` outer corners when `card_frame == true`, cyan-teal center label, dark spindle hole at center, and distinct sheen pixels between `0°` and `90°`).

Wire `'middleware\boot_splash.c'` into `display-startup` and `player-ui` `Sources` in `tests/run-host.ps1`.

- [ ] **Step 2: Run `font-pack` and `display-startup` host tests to verify RED**

Run: `& .\tests\run-host.ps1 -Suite Ui -Case display-startup -Configuration Debug`
Expected: FAIL (`boot_splash.h` / `boot_splash_render_*` missing).

- [ ] **Step 3: Implement `middleware/font_pack.c`, `middleware/boot_splash.h`, `middleware/boot_splash.c`, `bsp/display.c`, and `iar/SY-RTOS-MP3Player.ewp`**

1. In `middleware/font_pack.c`, replace the 8-iteration inner bit loop in `checksum()` with the `16`-entry IEEE 802.3 nibble table (`static const uint32_t crc_nibble[16] = { 0x00000000U, 0x1DB71064U, 0x3B6E20C8U, 0x26D930ACU, 0x76DC4190U, 0x6B6B51F4U, 0x4DB26158U, 0x5005713CU, 0xEDB88320U, 0xF00F9344U, 0xD6D6A3E8U, 0xCB61B38CU, 0x9B64C2B0U, 0x86D3D2D4U, 0xA00AE278U, 0xBDBDF21CU };`), processing low nibble then high nibble per byte.
2. Create `middleware/boot_splash.h` and `middleware/boot_splash.c` using integer-only math (`int32_t` / `uint32_t`, quarter-wave `int16_t` `sin_q10[91]` table, `rgb565(r, g, b)` helper, `4×` distance anti-aliasing on disc/ring/rounded-card edges):
   - `boot_splash_render_vinyl(pixels, size, angle_deg, card_frame)`:
     - When `card_frame` is `true`: outer background `#101B27`, rounded card (`radius = 10`, inset `1 px` border `#244457`, diagonal `#162A3A -> #0D1823` card fill), grooved vinyl disc (`r = size * 40 / 104`) with `#2E4D62` rim, smooth angular `#58DBCA` / white双-lobe sheen rotated by `angle_deg`, three subtle concentric groove rings, `#58DBCA -> #176B72` center label (`r = size * 14 / 104`), and `#101B27` spindle hole (`r = 3`).
     - When `card_frame` is `false`: outer background matches the radial boot backdrop around center `(240, 86)` (`#172C3F -> #101B27`), subtle cyan halo ring at outer edge, and the same anti-aliased spinning vinyl disc rotated by `angle_deg`.
   - `boot_splash_render_screen(framebuffer, width, height)` (`480×272`):
     - Radial `#172C3F -> #101B27 -> #0B131C` gradient centered at `(width / 2, 86)`.
     - Blits `boot_splash_render_vinyl` (`88×88`, `angle_deg = 25U`, `card_frame = false`) centered at `(width / 2 - 44, 42)`.
     - Renders crisp `5×7` bitmap glyphs scaled `3×` (`15×21`, letter-spaced) for **`SY-RTOS`** in `#FFFFFF` at `y = 144` and scaled `1×` (`5×7` or `6×9` crisp uppercase) for **`DIGITAL AUDIO PLAYER`** in `#7DA2BA` at `y = 176`.
     - Renders a `200×6` rounded progress bar at `(width / 2 - 100, 204)` with `#1A2D3F` track and initial `16 px` (`8%`) `#176B72 -> #58DBCA` fill.
3. In `bsp/display.c`, `#include "boot_splash.h"` and replace `memset((void *)0xC0000000U, 0, DISPLAY_WIDTH * DISPLAY_HEIGHT * sizeof(uint16_t));` (line 236, before `HAL_LTDC_ConfigLayer` and `HAL_GPIO_WritePin(GPIOI, GPIO_PIN_12, GPIO_PIN_SET)`) with `boot_splash_render_screen((uint16_t *)0xC0000000U, DISPLAY_WIDTH, DISPLAY_HEIGHT);`.
4. In `iar/SY-RTOS-MP3Player.ewp`, add `$PROJ_DIR$\..\middleware\boot_splash.c` under `Player UI and metadata` with Debug `-Ohs` (`CCOptLevel=3`, `CCOptStrategy=1`), and add the same Debug `-Ohs` block to `$PROJ_DIR$\..\middleware\font_pack.c`.

- [ ] **Step 4: Run `font-pack`, `display-startup`, and IAR build to verify GREEN**

Run:
- `& .\tests\run-host.ps1 -Suite Ui -Case font-pack -Configuration Debug`
- `& .\tests\run-host.ps1 -Suite Ui -Case display-startup -Configuration Debug`
- `& 'C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\iarbuild.exe' .\iar\SY-RTOS-MP3Player.ewp -make Debug -log warnings`
Expected: PASS (`0` errors, `0` warnings).

- [ ] **Step 5: Commit Task 1**

```powershell
git add middleware/boot_splash.h middleware/boot_splash.c middleware/font_pack.c bsp/display.c iar/SY-RTOS-MP3Player.ewp tests/run-host.ps1 tests/font_pack_test.c tests/display_startup_test.c
git commit -m "feat(boot): add pre-backlight vinyl splash and fast nibble-table font CRC" -m "Co-authored-by: Copilot <223556219+Copilot@users.noreply.github.com>"
```

---

### Task 2: LVGL `62.5 Hz` Boot Intro Overlay & `104×104` Default Vinyl Cover Placeholder

**Files:**
- Modify: `app/player_ui.c`
- Test: `tests/player_ui_test.c`

**Interfaces:**
- Consumes: `BOOT_SPLASH_COVER_SIZE` (`104U`), `BOOT_SPLASH_VINYL_SIZE` (`88U`), `boot_splash_render_vinyl()` from `middleware/boot_splash.h`.
- Produces: Unchanged `app/player_ui.h` public API (`player_ui_init`, `player_ui_step`, `player_ui_task`, `player_ui_get_diagnostics`).

- [ ] **Step 1: Write failing tests in `tests/player_ui_test.c`**

Update `tests/player_ui_test.c` to assert all new behaviors and Review Focus edge cases:
1. **Boot animation active at startup + holds if scanning + clean idle exit:**
   - Set `library.status = LIBRARY_SCANNING;` before `player_ui_init()`.
   - Run `advance(4)` (`200 ms`): assert `find_label(lv_screen_active(), "DIGITAL AUDIO PLAYER", true) != NULL` and `find_label(lv_screen_active(), "SY-RTOS", true) != NULL`, and verify `flush_count` increases across steps as the vinyl spins.
   - Run `advance(24)` (`+1,200 ms` -> `1,400 ms` total while still `LIBRARY_SCANNING`): assert `find_label(lv_screen_active(), "DIGITAL AUDIO PLAYER", true) != NULL` (Review Focus #2: holds smoothly until scan completes).
   - Transition `library.status = LIBRARY_READY;`, run `advance(2)`: assert `find_label(lv_screen_active(), "DIGITAL AUDIO PLAYER", true) == NULL` (boot overlay hidden) and `find_label(lv_screen_active(), "\xE4\xB8\xAD\xE6\x96\x87.mp3", true) != NULL`.
   - Run `advance(10)` and assert `flush_count == previous_flushes` (Review Focus #4: zero idle redraws after boot dismisses).
2. **`104×104` Vinyl placeholder & zero status labels (`cover_render_check` + fallback checks):**
   - Update `cover_render_check()` expected bounding size from `96U` (`> 94U .. <= 96U`) to `BOOT_SPLASH_COVER_SIZE` (`> 101U * LV_SCALE_NONE` and `<= 104U * LV_SCALE_NONE`).
   - Assert `label(lv_screen_active(), "No artwork") == NULL`, `label(lv_screen_active(), "Loading...") == NULL`, `label(lv_screen_active(), "Cover limited") == NULL`, and `label(lv_screen_active(), "Cover error") == NULL` both during the `80 ms` pre-cover window (`click("中文.mp3")` before `advance(3)`) and after cover decode.
   - During the `80 ms` pre-cover window right after `click("中文.mp3")`, assert `lv_image_get_src(cover)` is non-NULL, `w == 104 && h == 104`, and `lv_image_get_scale_x(cover) == LV_SCALE_NONE`.
   - After `cover_render_check()` binds the real `640×640 -> 320×320` cover (`scale < LV_SCALE_NONE`), simulate switching to a track with `metadata.picture_result = METADATA_NONE`: assert `lv_image_get_src(cover)->header.w == 104`, `lv_image_get_scale_x(cover) == LV_SCALE_NONE` (Review Focus #1: scale reset!), and no `"No artwork"` label exists; restore `metadata.picture_result = METADATA_READY` for subsequent checks.

- [ ] **Step 2: Run `player-ui` host test to verify RED**

Run: `& .\tests\run-host.ps1 -Suite Ui -Case player-ui -Configuration Debug`
Expected: FAIL (`"DIGITAL AUDIO PLAYER"` boot overlay missing, `"No artwork"` still present, cover still `96×96`).

- [ ] **Step 3: Implement `boot_view` animation and `104×104` default Vinyl placeholder in `app/player_ui.c`**

1. **Static SRAM1 descriptors & buffers (`0 B` `.sdram`, `0 B` LVGL heap):**
   - `static uint16_t default_cover_pixels[BOOT_SPLASH_COVER_SIZE * BOOT_SPLASH_COVER_SIZE];`
   - `static lv_image_dsc_t default_cover_descriptor;`
   - `static uint16_t boot_vinyl_pixels[BOOT_SPLASH_VINYL_SIZE * BOOT_SPLASH_VINYL_SIZE];`
   - `static lv_image_dsc_t boot_vinyl_descriptor;`
   - `static lv_obj_t *boot_view, *boot_pulse, *boot_vinyl, *boot_bar;`
   - `static uint32_t boot_started_ms; static uint32_t last_boot_angle = UINT32_MAX; static bool boot_active;`
2. **Default Cover Placeholder (`bind_default_cover()`):**
   - Helper `bind_default_cover(void)` sets `lv_image_set_src(cover, &default_cover_descriptor); lv_obj_set_size(cover, BOOT_SPLASH_COVER_SIZE, BOOT_SPLASH_COVER_SIZE); lv_image_set_inner_align(cover, LV_IMAGE_ALIGN_CENTER); lv_image_set_scale(cover, LV_SCALE_NONE);`.
   - Remove `cover_status` completely.
   - Call `bind_default_cover()` in `player_ui_init()`, `clear_visuals()` (destroying `cover_pixels` only when `cover_pixels != NULL`), and the `else` fallback of `bind_cover()`.
   - In `bind_cover()`, scale decoded real covers to `BOOT_SPLASH_COVER_SIZE` (`104U * LV_SCALE_NONE / max(w, h)`).
   - Position `cover` at `(10, 10)` (`104×104`) and shift `track_title`, `track_folder`, and `playback_status` to `x = 122, width = 346`.
3. **Boot Overlay (`boot_view`, `BOOT_DURATION_MS = 1200U`):**
   - Create `boot_view` (`480×272` at `(0, 0)`, `#101B27` bg, `#172C3F` radial/borderless clean styling, non-scrollable, topmost child of `root`):
     - `boot_pulse`: centered circular `lv_obj_t` around `(240, 86)` (`bg_opa = 0`, `border_width = 2`, `border_color = 0x58DBCA`, `radius = LV_RADIUS_CIRCLE`).
     - `boot_vinyl`: `lv_image_create(boot_view)` (`88×88` at `(196, 42)`) bound to `&boot_vinyl_descriptor`.
     - Title label `"SY-RTOS"` (`&lv_font_montserrat_24`, `#FFFFFF`, `letter_space = 4`, centered at `y = 138`) and subtitle `"DIGITAL AUDIO PLAYER"` (`&lv_font_montserrat_16`, `#7DA2BA`, `letter_space = 2`, centered at `y = 170`).
     - `boot_bar`: `lv_bar_create(boot_view)` (`200×6` at `(140, 204)`, range `0..100`, `#1A2D3F` main bg, `#58DBCA` indicator bg with `#176B72` grad_color `LV_GRAD_DIR_HOR`).
   - In `update()`, when `boot_active`:
     - Compute `elapsed = lv_tick_get() - boot_started_ms`.
     - If `elapsed >= BOOT_DURATION_MS && library.status != LIBRARY_SCANNING`: set `boot_active = false; lv_obj_add_flag(boot_view, LV_OBJ_FLAG_HIDDEN);` (zero further invalidations).
     - Otherwise:
       - `angle = ((elapsed * 180U) / 1000U) % 360U`; if `angle != last_boot_angle`, call `boot_splash_render_vinyl(boot_vinyl_pixels, BOOT_SPLASH_VINYL_SIZE, angle, false)`, update `last_boot_angle = angle`, and `lv_obj_invalidate(boot_vinyl)`.
       - Update `boot_pulse` diameter (`88U .. 114U`) and border opa (`180U -> 0U`) over an `800 ms` modulo cycle (`phase = elapsed % 800U`).
       - Set `boot_bar` value to `elapsed < BOOT_DURATION_MS ? 8U + (elapsed * 84U) / BOOT_DURATION_MS : 92U` (or `100U` if `library.status != LIBRARY_SCANNING` near completion).

- [ ] **Step 4: Run full Debug & Release host suites, 68 real MP3 replay, IAR Debug build, and `phase2_check.py`**

Run:
- `& .\tests\run-host.ps1 -Suite All -Configuration Debug`
- `& .\tests\run-host.ps1 -Suite All -Configuration Release`
- `& 'C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\iarbuild.exe' .\iar\SY-RTOS-MP3Player.ewp -make Debug -log warnings`
- `python .\tools\phase2_check.py stack-layout --msp 0x2000FF00 .\iar\Debug\List\SY-RTOS-MP3Player.map`
Expected: All Debug & Release suites PASS (`0` warnings/errors), IAR build succeeds with `0` errors / `0` warnings, and `stack-layout` PASSes with `task` max call chain well within `16,384 B`.

- [ ] **Step 5: Commit Task 2**

```powershell
git add app/player_ui.c tests/player_ui_test.c
git commit -m "feat(ui): add 60Hz vinyl boot animation and 104x104 vinyl cover placeholder" -m "Co-authored-by: Copilot <223556219+Copilot@users.noreply.github.com>"
```
