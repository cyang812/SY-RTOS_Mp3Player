# SY-RTOS MP3 Player — Phase 1 Improvements & Phase 2 Feature Roadmap

Date: 2026-11-28  
Status: Draft pending user approval  
Target branch (Phase 1): `feat/phase1-improvements` (branched from `main` at `7d9dbd7`)  
Target platform: STM32F746G-DISCO (`STM32F746NGH6`, IAR Arm 9.32.1, `FPU = None`, zero C heap)

---

## 1. Intent and Sequencing

Both **Phase 1 (Code & Architecture Improvements)** and **Phase 2 (New Features)** are accepted requirements to be recorded in the repository and delivered one phase at a time.

- **Phase 1 (immediate implementation target)** resolves the core runtime bottlenecks, hardware-recovery gaps, and stack-margin observability limitations in the existing player while preserving all real-time audio deadlines and zero-heap invariants.
- **Phase 2 (recorded backlog)** captures all 12 new player, codec, UI, and board-hardware features so each sub-milestone can be planned and built cleanly on top of the Phase 1 baseline.

### Global Invariants Preserved Across Both Phases

- **No FPU (`FPU = None`):** `SY-RTOS` saves/restores integer context (`R4–R11`, `PSP`) only. `SCB->CPACR` and `FPU->FPCCR` remain disabled.
- **Zero C heap:** `__ICFEDIT_size_heap__ = 0` in `iar/stm32f746ng.icf`; LVGL uses its fixed 4 MiB SDRAM pool (`0xC0080000`), and large media buffers reside in static `.sdram` (`0xC0500000–0xC07FFFFF`) or `.dma` (`0x2004C000–0x2004FFFF`).
- **Task priority hierarchy:** `audio` (0) > `reader` (1) > `status` (2) > `ui` (3) > `idle` (`UINT32_MAX`).
- **Single-owner FatFs:** Only `player_reader_task` performs FatFs operations (`_FS_REENTRANT = 0`).
- **Host & IAR verification gates:** All host test suites (`tests/run-host.ps1 -Suite All` in `Debug` and `Release`, `/W4 /WX`) and the IAR Debug build (`0` errors/warnings outside unmodified LVGL remarks) must pass before hardware validation. Flashing/debugging on hardware remains user-operated.

---

## 2. Phase 1 — Code & Architecture Improvements (Design Spec)

### 2.1 Approaches Selected by User

1. **UI & Artwork Speedup — Option B (D-Cache + MPU Coherency):** Enable Cortex-M7 D-Cache globally in `board_init()` while configuring explicit ARMv7-M MPU non-cacheable regions for `.dma` (`SRAM2`) and the LTDC framebuffer (`0xC0000000`), and replacing the blanket D-Cache-off guards in `audio_out.c` / `sd_diskio.c` with `.dma`-range verification.
2. **Runtime Stack Watermarks — Option B (Upstream-Ready `SY-RTOS` Extension):** Extend `SY-RTOS` (`third_party/sy-rtos`) with stack pattern painting and a read-only stack-usage inspection API, plus `CSTACK` (`MSP`) painting and `[stack]` UART reporting + updated `tools/phase2_check.py`.

---

### 2.2 P1-1: Non-Blocking USART1 TX Diagnostics

**Problem:** `console_write()` in `bsp/console.c` calls blocking `HAL_UART_Transmit(..., 100U)`. At `115200 8N1`, printing ~450–600 bytes/s in priority-2 `status_report_task` stalls priority-3 `player_ui_task` for ~40–55 ms every second.

**Design:**
- Follow the dual-mode pattern already proven in `bsp/control_bus.c`:
  - **Pre-scheduler / emergency mode (before `console_enable_task_tx()`, or if `console_write()` is ever called via `player_ui_assert_fault()` after emergency audio stop):** Wait/poll with `HAL_UART_Transmit(&uart, ..., 100U)` as today. Note: `player_ui_assert_fault()` runs from task context (`player_ui_task`) with interrupts enabled; if `task_tx` is enabled, it may either use polling after disabling task mode or acquire the bus safely—define a dedicated `console_write_emergency()` or flush/disable task-TX mode in `player_ui_assert_fault()` so fatal `[ui-fatal]` messages never deadlock waiting on an OS mutex or IRQ.
  - **Task mode (enabled in `main.c` via `bool console_enable_task_tx(void)` after `os_init()`):**
    - Protect TX serialization with an `OsMutex` (`BUS_TIMEOUT_MS`-style bounded lock, e.g., `150U` ms) and synchronize completion via an `OsEventFlags` flag set by `HAL_UART_TxCpltCallback` / `HAL_UART_ErrorCallback` / `HAL_UART_AbortCpltCallback` from `USART1_IRQHandler` (`console_uart_irq()`).
    - `status_report_task` yields during UART wire transmission, freeing CPU cycles for `player_ui_task` and `idle`.
    - Retain `115200 8N1` baud rate for ST-LINK VCP compatibility.
- **IRQ priority:** Enable `USART1_IRQn` at NVIC priority `7U` (below audio DMA `4U`, SD `5U`, I2C3 `6U`).
- **Timeout & Abort Recovery:** If `os_event_wait()` times out (`100U` ms) or HAL fails, disable `USART1_IRQn` or run `HAL_UART_AbortTransmit_IT(&uart)` with bounded wait (falling back to `HAL_UART_DeInit` + `HAL_UART_Init` if needed so `uart` never accesses a stale caller buffer), record `ConsoleDiagnostics` (`CONSOLE_FAULT_TRANSMIT`, `failures`, `hal_status`, `hal_error`, `requested_bytes`, `remaining_bytes`, `elapsed_ms`, `status_flags`), and return `false` without halting playback.
- **Files:** `bsp/console.h`, `bsp/console.c`, `bsp/stm32f7xx_it.c`, `app/main.c`, `app/player_ui.c` (`player_ui_assert_fault`), `iar/stack_usage.suc`, `tests/console_test.c`.

---

### 2.3 P1-2: Global D-Cache Enablement & MPU Coherency Policy

**Problem:** D-Cache is globally disabled (`board.c`), slowing down Helix decoding, Tjpgd JPEG decoding, LodePNG PNG decoding, LVGL software rendering, and FatFs/library operations.

**ARMv7-M MPU Region Map (STM32F746, 8 regions `0..7`):**
Higher region numbers override lower overlapping regions. All base addresses below are naturally aligned to their sizes:

| Region | Base Address | Size | Attributes | Purpose |
| --- | --- | --- | --- | --- |
| 0 | `0x60000000` | 512 MB | No Access, XN | Block speculative reads on unused FMC NOR/PSRAM |
| 1 | `0x80000000` | 512 MB | No Access, XN | Block speculative reads on unmapped QSPI space |
| 2 | `0xC0000000` | 256 MB | No Access, XN | Block speculative reads on unmapped SDRAM space |
| 3 | `0x2004C000` | 16 KB | Full Access, `TEX=1, C=0, B=0, S=1` (Non-Cacheable), XN | `.dma` SRAM2 (`audio_out` `samples`, `sd_diskio` `bounce`) |
| 4 | `0xC0000000` | 8 MB | Full Access, `TEX=1, C=1, B=1, S=0` (Write-Back, Write-Allocate), XN | Entire 8 MiB SDRAM (LVGL pool + `.sdram` buffers); enabled in `display_init()` after SDRAM init |
| 5 | `0xC0000000` | 512 KB | Full Access, `TEX=1, C=0, B=0, S=1` (Non-Cacheable), XN | Overrides `0xC0000000..0xC007FFFF` for LTDC RGB565 framebuffer (`480×272×2` = 261,120 B) |
| 6 | `0x90000000` | 16 MB | Priv/User RO, `TEX=0, C=1, B=0, S=0` (Write-Through Cacheable), XN | QSPI memory-mapped font asset (`cjk24.bin`); enabled in `display_init()` after QSPI init |

**Initialization & Coherency Rules:**
- **In `board_init()` (`bsp/board.c`):**
  1. Configure MPU Regions `0..3` and enable MPU (`MPU_PRIVILEGED_DEFAULT`) **before** enabling D-Cache, so `.dma` SRAM2 (`0x2004C000`) and uninitialized external windows are protected immediately.
  2. Call `SCB_InvalidateDCache()` (or `SCB_EnableDCache()` — CMSIS `SCB_EnableDCache()` invalidates the entire D-Cache before setting `CCR.DC`), then enable `SCB_EnableICache()`.
  3. On host/unit-test builds or if D-Cache was somehow left enabled across warm reset, clean/disable or preserve safely as required by Cortex-M7 errata/recommendations.
- **In `display_init()` (`bsp/display.c`):**
  - Keep Regions `0..3` active (especially Region 3 `0x2004C000` Non-Cacheable!) when updating MPU regions for SDRAM (Regions 4 & 5) and QSPI (Region 6). Because `display_init()` runs before `os_start()` and before any DMA starts, disabling/re-enabling MPU briefly inside `display_init()` is safe provided `SCB_CleanInvalidateDCache()` is avoided unless D-Cache is turned off, OR even cleaner: keep `HAL_MPU_Enable(MPU_PRIVILEGED_DEFAULT)` active and configure Regions 4, 5, 6 individually with `__DSB(); __ISB();` (just as `allow_memory()` already does!).
- **DMA Driver Checks (`bsp/audio_out.c`, `bsp/sd_diskio.c`):**
  - Replace `if ((SCB->CCR & SCB_CCR_DC_Msk) != 0U)` rejection with a `.dma` bounds check when D-Cache is active: verify `(uintptr_t)samples` and `(uintptr_t)bounce` (plus their byte spans) fall completely within `[0x2004C000, 0x20050000)` and are 32-byte aligned, **and** verify MPU Region 3 is configured as expected (or enforce via `board_dma_region_ready()` / linker placement check). On host tests (`TEST_AUDIO_OUTPUT` / `sd_diskio_test.c`), keep a clean injectable/macro address or host flag so host stack/static addresses pass while out-of-range D-Cache failures remain tested.
- **Files:** `bsp/board.h`, `bsp/board.c`, `bsp/display.c`, `bsp/audio_out.c`, `bsp/sd_diskio.c`, `tests/audio_out_test.c`, `tests/sd_diskio_test.c`, `tests/display_startup_test.c`.

---

### 2.4 P1-3: Library Scan Optimization & Persistent FatFs Mount

**Problem:**
1. `library_scan()` insertion-sorts by `memcpy`ing 1024-byte `paths` buffers and yields (`os_delay_ms(1U)`) on every directory entry and sort iteration, adding ~0.5–1 s of artificial sleep latency.
2. `metadata_load()` and `track_open()` call `track_mount()` (`f_mount(..., 1)`) on every track switch, re-reading the FAT32 boot sector redundantly.

**Design:**
- **Persistent mount (`middleware/track_reader.h`, `middleware/track_reader.c`):**
  - Track `static bool mounted` in `track_reader.c`. `track_mount()` becomes a fast no-op when `mounted == true` (unless `opened` check fails? Note: `metadata_load` opens its own local `FIL` while `track_reader`'s `file` is closed, so `track_mount()` returning `TRACK_OK` when already mounted works cleanly for both).
  - Add `TrackReadResult track_unmount(void)` which calls `f_mount(NULL, drive, 0)` and clears `mounted = false` (rejected with `FR_LOCKED` if `opened` is true).
  - If `f_open` / `f_opendir` / `f_readdir` encounters a media/disk error (`FR_DISK_ERR`, `FR_NOT_READY`), mark `mounted = false` so a subsequent rescan remounts cleanly.
- **Fast index-sorted `library_scan()` (`middleware/library.c`):**
  - Sort a local `uint16_t order[LIBRARY_MAX_TRACKS]` array with insertion sort comparing `index->paths[order[j]]`, then permute `index->paths` in-place via cycles using a single `1024`-byte temporary buffer (`O(N)` moves instead of `O(N^2)` 1 KiB copies).
  - In `scan_progress()` (`app/player.c`), yield with `os_delay_ms(1U)` only every 16 calls (`(++steps & 15U) == 0U`) so UI remains responsive without sleeping on every file.
- **Files:** `middleware/track_reader.h`, `middleware/track_reader.c`, `middleware/library.c`, `app/player.c`, `tests/library_test.c`, `tests/track_reader_test.c`.

---

### 2.5 P1-4: SD Card Hot-Swap & Error Recovery

**Problem:** `bsp/sd_diskio.c` sets `faulted = true` permanently on any error; removing/reinserting an SD card cannot recover without resetting the MCU.

**Design:**
- Add `void sd_diskio_reset(void)` in `bsp/sd_diskio.h` / `bsp/sd_diskio.c`:
  - Must only be called when no transfer is pending (outside active playback; e.g., when `library_scan()` runs in `STOPPED`/`ERROR` state).
  - Safely disables `DMA2_Stream3_IRQn` / `SDMMC1_IRQn`, aborts/deinitializes `card` (`HAL_SD_DeInit`) and `receive_dma`/`transmit_dma` (`HAL_DMA_DeInit`) if previously initialized, drains `completion` semaphore, resets `faulted = false`, `transfer_pending = false`, `transfer_failed = false`, `status = STA_NOINIT`, and clears `diagnostics.stage/hal_error/os_error/abort_status` (optionally incrementing a `resets` counter in `SdDiskDiagnostics`).
- Wire `track_unmount()` + `sd_diskio_reset()` at the start of `library_scan()` (or inside `player_reader_task` right before `library_scan()` in `app/player.c`, so `library.c` stays decoupled from BSP `sd_diskio.h`!). Putting `track_unmount()` + `sd_diskio_reset()` in `player_reader_task` (just before `library_scan()`) keeps `middleware/library.c` pure FatFs/middleware and allows `Rescan` in `player_ui.c` to recover from absent-card (`STA_NODISK`), card swap, or prior SD faults.
- Keep `disk_read()` fail-fast during active playback (`faulted = true` remains latched until explicit `sd_diskio_reset()`).
- **Files:** `bsp/sd_diskio.h`, `bsp/sd_diskio.c`, `app/player.c`, `tests/sd_diskio_test.c`, `tests/player_test.c`.

---

### 2.6 P1-5: Runtime Stack Watermark Telemetry & Phase 2 Evidence Checker

**Problem:** Static stack analysis in IAR cannot prove LVGL's dynamic callback depth, and `tools/phase1_check.py` is hardcoded to the old 3-task 8 KiB map.

**Design:**
- **`SY-RTOS` kernel extension (`third_party/sy-rtos/kernel/os.h`, `third_party/sy-rtos/kernel/os.c`):**
  - Add a read-only stack-watermark struct & API:
    ```c
    typedef struct {
        const char *name;
        uint32_t stack_bytes;
        uint32_t used_bytes;
        uint32_t free_bytes;
    } OsStackUsage;

    uint32_t os_stack_count(void);
    bool os_stack_usage(uint32_t index, OsStackUsage *usage);
    ```
  - In `initialize_task()`, fill all `stack[0 .. stack_size - 1]` words with `0xA5A5A5A5UL` **before** calling `initialize_stack()`.
  - `os_stack_count()` returns `os_task_count + 1U` (all created tasks + idle). `os_stack_usage(index, &usage)` maps `0 .. os_task_count - 1` to `os_tasks[index]` and `os_task_count` to `&os_idle_task`, scanning from `task->stack_base` upward while words equal `0xA5A5A5A5UL` to report `free_bytes`, `used_bytes`, `stack_bytes`, and `name` (valid before or after `os_start()`).
  - Note: Keep this change clean and upstream-compatible so it can be submitted as a PR to `cyang812/SY-RTOS`.
- **Application & MSP integration (`bsp/board.c`, `app/status_report.c`):**
  - Provide a small `board_msp_stack_usage(uint32_t *used_bytes, uint32_t *total_bytes)` helper using IAR `CSTACK$$Base` / `CSTACK$$Limit` (painting `[CSTACK$$Base .. current_MSP - 64)` at early `board_init()` before `os_start()`).
  - In `status_report_task`, emit a `[stack]` UART line once per second (or every 5 s to keep UART volume low — emit every 1 s alongside `[ui]` for deterministic diagnostics):
    `[stack] audio=<used>/<total> reader=<used>/<total> status=<used>/<total> ui=<used>/<total> idle=<used>/<total> msp=<used>/<total>`
- **Evidence tooling (`tools/phase2_check.py`, `tests/evidence_test.py`):**
  - Add `tools/phase2_check.py` (or update/extend without breaking `phase1_check.py` existing unit tests) to validate the current 4-task + idle (5 × 16 KiB) + 4 KiB MSP `.map` layout and `[stack]` lines requiring at least 25% free margin (`>= 4096` bytes per task/idle, `>= 1024` bytes MSP).
- **Files:** `third_party/sy-rtos/kernel/os.h`, `third_party/sy-rtos/kernel/os.c`, `bsp/board.h`, `bsp/board.c`, `app/status_report.c`, `tools/phase2_check.py`, `tests/status_report_test.c`, `tests/evidence_test.py`.

---

## 3. Phase 2 — Feature Backlog (All 12 Features Recorded)

Each Phase 2 feature will be planned and implemented sequentially in follow-up branches after Phase 1 is verified.

### Milestone 2A — Core Playback & UI Experience

1. **ID3v2 Text Metadata Display (`TIT2`, `TPE1`, `TALB`)**
   - Extend `middleware/track_metadata.c` to parse ID3v2.3/v2.4 `TIT2` (title), `TPE1` (artist), and `TALB` (album) text frames (supporting ISO-8859-1, UTF-16LE/BE with BOM, and UTF-8 via `text_encoding.c`), falling back to filename/folder when tags are absent. Display with the QSPI CJK font in `Now playing` (and optionally Library rows).
2. **Repeat & Shuffle Playback Modes**
   - Add `Sequential`, `Repeat All`, `Repeat One`, and `Shuffle` (deterministic seeded permutation over `library.count` without repeating tracks before completing the cycle). Expose a mode toggle button in `Now playing` and enforce non-wrapping vs. wrapping EOF behavior cleanly in `player_ui.c`.
3. **Track Duration, Progress Bar & Touch Seeking**
   - Parse `Xing` / `Info` / `VBRI` headers at track open (for VBR total frames and seek TOC) or compute CBR duration from `(file_size - audio_offset) * 8 / bitrate`. Display `MM:SS / MM:SS` and an interactive LVGL seek slider sending `PLAYER_COMMAND_SEEK` (target milliseconds -> byte offset -> `f_lseek` -> flush ring -> `mp3_reset()` -> update `consumed_frames` for lyric sync).
4. **Multi-Line / Highlighted `.lrc` Lyrics View**
   - Extend `player_ui.c` to render a 3-line lyric window (previous, highlighted active line, next) from the already-parsed `Lyrics` array in `TrackMetadata`, with optional manual lyric timing nudge (`+/-500 ms`) if desired.
5. **Folder Browsing, `.m3u` / `.m3u8` Playlists & Favorites**
   - Upgrade the flat 256-track browser to support directory-tree navigation on the SD card, UTF-8 `.m3u` / `.m3u8` playlist parsing, and persistent Favorites / Last-Played resume (using Backup SRAM `BKPSRAM` or dedicated QSPI sector so FatFs can remain `_FS_READONLY = 1`).

### Milestone 2B — Audio & Codec Expansion

6. **WAV (Uncompressed 16-bit PCM) Playback**
   - Add a RIFF/WAVE parser (16-bit PCM, 44.1 / 48 kHz, mono/stereo) behind a small codec abstraction alongside `mp3_stream.c`, bypassing Helix and feeding `staging` PCM frames directly to `audio_out`.
7. **32 kHz & MPEG-2/2.5 MP3 Support**
   - Extend `audio_out.c` PLLI2S clock table for `32000` Hz and relax `mp3_stream.c` to accept MPEG-1 32 kHz and MPEG-2/2.5 Layer III (`22050` / `24000` Hz via integer 2× upsampling to `44100` / `48000` Hz, keeping `FPU = None`).
8. **WM8994 Hardware EQ, Mute & Output Routing**
   - Expose WM8994's hardware 5-band parametric EQ presets (`Flat`, `Bass`, `Vocal`, `Rock`), quick `Mute` toggle, and `Headphone` (`CN10`) vs. `Speaker` (`OUTPUT_DEVICE_SPEAKER` / `OUTPUT_DEVICE_BOTH`) selection via `I2C3`.
9. **Fixed-Point Real-Time Spectrum Analyzer / VU Meter**
   - Compute peak/RMS levels and an 8–12 band integer-only (Q15/Q31, no FPU) Goertzel or FFT spectrum from decoded `int16_t` PCM frames in `staging`, published lock-free/mutex-safe to `player_ui.c` for an animated `Now playing` visualizer.

### Milestone 2C — Board Hardware, Diagnostics & Connectivity

10. **Physical User Button (`PI11`) & Screen Auto-Dim / Sleep**
    - Poll/debounce onboard User Button `PI11` (short press = Play/Pause, double press = Next, long press = Screen On/Off) and add an idle touch timeout controlling LCD backlight (`GPIOK PIN 3`) to save power and reduce heat during long listening sessions.
11. **On-Screen System Diagnostics / Health View**
    - Add a dedicated Stats modal/screen displaying live `PlayerDiagnostics` (`fs`, `br`, `ring_min`, `max_refill_cycles`, `underruns`, `sd_err`, `dec_err`), `ControlBusDiagnostics`, and `[stack]` watermarks directly on the LCD.
12. **USB OTG Playback (Host MSC) or Card Reader Mode (Device MSC)**
    - Enable STM32 USB OTG (`CN12` / `CN13`) to either browse/play MP3s from a USB flash drive (`_VOLUMES = 2` in FatFs) or expose the onboard microSD card as a USB Mass Storage device for drag-and-drop music loading (mutually exclusive with active playback).

---

## 4. Phase 1 Acceptance Criteria

1. **Host verification:** `& .\tests\run-host.ps1 -Suite All -Configuration Debug` and `Release` pass with zero warnings (`/W4 /WX`), including new/updated tests for non-blocking `console`, D-Cache/MPU `.dma` + SDRAM/QSPI coherency, `library_scan` index sorting, `sd_diskio_reset` hot-swap recovery, `SY-RTOS` `os_stack_usage`, and `phase2_check.py`.
2. **IAR Arm build:** `IarBuild.exe .\iar\SY-RTOS-MP3Player.ewp -build Debug -log all` completes with 0 errors and 0 warnings (outside unmodified LVGL remarks).
3. **User-operated hardware validation:**
   - Boot banner + `[mp3]`, `[fault]`, `[ui]`, and `[stack]` UART lines print cleanly at 115200 baud with `underrun=0` and smooth LVGL touch/UI responsiveness during UART output and cover decoding.
   - All 5 stacks + `MSP` report `>= 25%` untouched headroom during 10-minute 44.1/48 kHz playback and cover/lyric switching.
   - Removing/reinserting the microSD card and pressing **Rescan** recovers cleanly into `LIBRARY_READY`.

