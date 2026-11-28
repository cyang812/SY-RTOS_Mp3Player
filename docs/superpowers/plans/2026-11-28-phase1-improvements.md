# Phase 1 Code & Architecture Improvements Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Deliver all five Phase 1 architecture and runtime improvements—non-blocking USART1 diagnostics, global Cortex-M7 D-Cache with ARMv7-M MPU coherency, persistent FatFs mount with $O(N)$ cycle-permuted library sorting, SD hot-swap/fault recovery, and `SY-RTOS` + `MSP` runtime stack watermarks—without violating audio real-time deadlines or zero-heap invariants.

**Architecture:** Extend `bsp/console.c` with the dual-mode mutex + event-flag interrupt TX pattern proven in `bsp/control_bus.c` plus lock-free emergency polling fallback for fatal UI asserts. Enable Cortex-M7 D-Cache in `bsp/board.c` behind a 7-region ARMv7-M MPU policy (`bsp/board.c` + `bsp/display.c`) that isolates `.dma` SRAM2 and the LTDC framebuffer as non-cacheable while making LVGL/decoder SDRAM write-back and QSPI font space write-through. Keep FatFs single-owner in `player_reader_task` while caching mount state, tearing down/resetting SD state on rescan, and adding a clean read-only stack-watermark API to `third_party/sy-rtos` reported via `[stack]` UART lines and checked by `tools/phase2_check.py`.

**Tech Stack:** C11, IAR Embedded Workbench for Arm (`9.32.1` / `IarBuild.exe`), `SY-RTOS`, STM32CubeF7 HAL/CMSIS (`STM32F746NGH6`), FatFs, Helix MP3, LVGL 9.2.2, MSVC (`cl /std:c11 /W4 /WX`) host test suites, Python 3.x standard library.

**Spec:** [2026-11-28-roadmap-and-phase1-design.md](../specs/2026-11-28-roadmap-and-phase1-design.md)

## Global Constraints

- **Target branch:** `feat/phase1-improvements` (do not commit to `main`; do not push or open a PR unless requested).
- **No FPU (`FPU = None`):** `SY-RTOS` saves/restores integer context (`R4–R11`, `PSP`) only. `SCB->CPACR` and `FPU->FPCCR` remain disabled.
- **Zero C heap:** `__ICFEDIT_size_heap__ = 0` in `iar/stm32f746ng.icf`; LVGL uses its fixed 4 MiB SDRAM pool (`0xC0080000`), and large media buffers reside in static `.sdram` (`0xC0500000–0xC07FFFFF`) or `.dma` (`0x2004C000–0x2004FFFF`).
- **Task priority hierarchy:** `audio` (`0`) > `reader` (`1`) > `status` (`2`) > `ui` (`3`) > `idle` (`UINT32_MAX`).
- **NVIC IRQ hierarchy:** SAI2 / audio DMA (`4U`) > SDMMC1 / SD DMA (`5U`) > I2C3 (`6U`) > USART1 (`7U`).
- **Single-owner FatFs:** Only `player_reader_task` performs FatFs operations (`_FS_REENTRANT = 0`).
- **Verification gates:** `& .\tests\run-host.ps1 -Suite All -Configuration Debug` and `Release` (`/W4 /WX`, zero warnings) and IAR `Debug` build (`0` errors, `0` warnings outside unmodified LVGL remarks) must pass. Hardware flashing, SD swap, and serial capture remain user-operated.

## Review Focus

1. **Fatal UI assertion while background `status` UART TX is in flight:** If `player_ui_assert_fault()` fires in `ui` (priority 3) while `status` (priority 2) is blocked in `os_event_wait()` holding the console mutex with `USART1` busy, `console_enter_emergency()` must disable `USART1_IRQn`, bypass the OS mutex, abort the in-flight transfer via `HAL_UART_AbortTransmit()`, and transmit `[ui-fatal]` via polling without deadlocking or failing with `HAL_BUSY`. (Pinned in Task 1.)
2. **Caller buffer safety and accurate `remaining_bytes` on UART TX timeout:** When `os_event_wait()` times out (`100U` ms) in task mode, `console.c` must snapshot `uart.TxXferCount` and `uart.Instance->ISR` *before* `HAL_UART_AbortTransmit(&uart)` zeroes `TxXferCount`, and must fall back to `HAL_UART_DeInit` + `HAL_UART_Init` if abort leaves `gState != HAL_UART_STATE_READY` so `USART1` never reads a popped caller stack buffer. (Pinned in Task 1.)
3. **DMA buffer boundary/alignment overflow and SDRAM framebuffer cacheability window:** `board_dma_buffer_coherent()` must reject `NULL`, `0`-byte, unaligned (`addr & 31 != 0`), `uintptr_t`-wrapping, or boundary-straddling (`0x2004FFE0` + `64`) spans and unconfigured MPU Region 3 when `CCR.DC == 1`; `display_init()` must preserve Region 3 (`.dma`) across re-init and enable Region 5 (`512 KB` non-cacheable framebuffer) *before* Region 4 (`8 MB` write-back SDRAM) so `0xC0000000` is never cached even momentarily. (Pinned in Task 2.)
4. **Stale persistent FatFs mount across disk faults or card swap:** `track_reader.c` must clear `mounted` whenever FatFs reports `FR_DISK_ERR`, `FR_NOT_READY`, `FR_INVALID_DRIVE`, or `FR_INT_ERR`, and `player_reader_task` must run `track_unmount()` then `sd_diskio_reset()` before `library_scan()` so reinserted media neither hits a latched `faulted` flag nor reads stale FAT state. (Pinned in Tasks 3 and 4.)
5. **Stack watermark queries before `os_init()`, full-stack exhaustion, and MSP live-frame safety:** `os_stack_count()` / `os_stack_usage()` must return `0` / `false` before `os_init()` or out of range, report `free_bytes = 0` (`used_bytes = stack_bytes`) without out-of-bounds reads if every word is overwritten, preserve `[MSP - 64, CSTACK$$Limit)` when painting `CSTACK`, and fail `phase2_check.py` if any `[stack]` entry has `< 25%` untouched headroom. (Pinned in Task 5.)

---

## File Structure

| Area | Files | Responsibility |
| --- | --- | --- |
| P1-1 Non-blocking UART | `bsp\console.h`, `bsp\console.c`, `bsp\stm32f7xx_it.h`, `bsp\stm32f7xx_it.c`, `app\main.c`, `app\player_ui.c`, `app\status_report.c`, `iar\stack_usage.suc` | Dual-mode polling/IRQ `USART1` TX driver, emergency fault transition, NVIC vector & IAR stack-graph wiring |
| P1-2 D-Cache & MPU | `bsp\board.h`, `bsp\board.c`, `bsp\display.c`, `bsp\audio_out.c`, `bsp\sd_diskio.c` | Early MPU Regions `0..3` + D-Cache enable, SDRAM/LTDC/QSPI Regions `4..6`, `.dma` coherency verification |
| P1-3 Library & FatFs mount | `middleware\track_reader.h`, `middleware\track_reader.c`, `middleware\library.c`, `app\player.c` | Persistent `f_mount` lifecycle, index insertion sort + in-place cycle permutation, 1-in-16 scan yield |
| P1-4 SD recovery | `bsp\sd_diskio.h`, `bsp\sd_diskio.c`, `app\player.c` | `sd_diskio_reset()` hardware/flag recovery wired ahead of rescan in `player_reader_task` |
| P1-5 Stack watermarks | `third_party\sy-rtos\kernel\os.h`, `third_party\sy-rtos\kernel\os.c`, `bsp\board.h`, `bsp\board.c`, `app\status_report.h`, `app\status_report.c`, `tools\phase2_check.py`, `README.md` | `0xA5A5A5A5` task/idle/MSP stack painting, read-only watermark API, `[stack]` telemetry, Phase 2 evidence checker |
| Host tests & runner | `tests\fakes\core_cm7.h`, `tests\fakes\stm32f7xx_hal.h`, `tests\console_test.c`, `tests\player_ui_test.c`, `tests\board_test.c`, `tests\display_startup_test.c`, `tests\audio_out_test.c`, `tests\sd_diskio_test.c`, `tests\track_reader_test.c`, `tests\library_test.c`, `tests\player_test.c`, `tests\os_stack_test.c`, `tests\status_report_test.c`, `tests\evidence_test.py`, `tests\run-host.ps1` | Focused MSVC `/W4 /WX` C11 unit tests and Python `unittest` suite |

---

### Task 1: Non-Blocking USART1 TX Diagnostics & Emergency Fallback (`P1-1`)

**Files:**
- Modify: `bsp\console.h`
- Modify: `bsp\console.c`
- Modify: `bsp\stm32f7xx_it.h`
- Modify: `bsp\stm32f7xx_it.c`
- Modify: `app\main.c`
- Modify: `app\player_ui.c`
- Modify: `app\status_report.c`
- Modify: `iar\stack_usage.suc`
- Test: `tests\console_test.c`, `tests\player_ui_test.c`, `tests\status_report_test.c`

**Interfaces:**
- Consumes: `os_mutex_init`, `os_mutex_lock`, `os_mutex_unlock`, `os_event_init`, `os_event_clear`, `os_event_wait`, `os_event_set_from_isr` from `third_party\sy-rtos\kernel\os.h`.
- Produces in `bsp\console.h`:
  - `CONSOLE_FAULT_OS` appended to `ConsoleFault` (and `"OS"` appended to `console_faults[]` in `app\status_report.c`).
  - `uint32_t os_error;` appended to `ConsoleDiagnostics`.
  - `bool console_enable_task_tx(void);` — initializes `OsMutex` + `OsEventFlags`, configures `USART1_IRQn` at priority `7U` / `0U`, clears pending IRQ, enables `USART1_IRQn`, and switches `console_write()` from `HAL_UART_Transmit` polling to `HAL_UART_Transmit_IT`. Idempotent once enabled; fails with `CONSOLE_FAULT_NOT_READY` if `!diagnostics.ready` or `CONSOLE_FAULT_CONTEXT` if `invalid_context()`.
  - `void console_enter_emergency(void);` — disables `USART1_IRQn`, clears `task_tx = false`, and if `diagnostics.ready && uart.gState != HAL_UART_STATE_READY`, calls `HAL_UART_AbortTransmit(&uart)` (falling back to `HAL_UART_DeInit` + `HAL_UART_Init` if still not ready) without acquiring `mutex`.
  - `void console_uart_irq(void);` — calls `HAL_UART_IRQHandler(&uart)` when `diagnostics.ready && task_tx`.

- [ ] **Step 1: Write failing tests in `tests\console_test.c`, `tests\player_ui_test.c`, and `tests\status_report_test.c`**

Add OS/NVIC fakes to `tests\console_test.c` (matching `tests\control_bus_test.c` style) and add scenario cases:
- `"task-tx"`: `console_init()` -> `console_enable_task_tx()` sets `USART1_IRQn` priority `7U`, uses `HAL_UART_Transmit_IT` (`HAL_UART_Transmit` count stays `0`), completes via `console_uart_irq()` -> `HAL_UART_TxCpltCallback`, locks/unlocks `OsMutex` with `150U` ms timeout, waits on `OsEventFlags` with `100U` ms timeout, updates `max_write_ms`.
- `"task-timeout-abort"`: `os_event_wait` returns `OS_TIMEOUT` while `uart.TxXferCount == 2` and `test_usart.ISR == UART_FLAG_TXE`; fake `HAL_UART_AbortTransmit` zeroes `handle->TxXferCount = 0` and restores `HAL_UART_STATE_READY`; assert `diagnostics.fault == CONSOLE_FAULT_TRANSMIT`, `diagnostics.hal_status == HAL_TIMEOUT`, `diagnostics.requested_bytes == 3`, `diagnostics.remaining_bytes == 2` (captured before abort!), `diagnostics.status_flags == UART_FLAG_TXE`, and a subsequent write succeeds cleanly.
- `"task-stuck-reinit"`: `HAL_UART_AbortTransmit` leaves `gState = HAL_UART_STATE_BUSY_TX`; assert `HAL_UART_DeInit` + `HAL_UART_Init` run so caller stack buffer cannot be read after return.
- `"emergency-mid-tx"`: simulate `locked = true` and `uart.gState = HAL_UART_STATE_BUSY_TX` (as when `status` task is preempted mid-TX); call `console_enter_emergency()`, then `__write(1, data, 3)`; assert `USART1_IRQn` disabled, `HAL_UART_AbortTransmit` called once, `os_mutex_lock` NOT called, and polling `HAL_UART_Transmit` succeeds with `3` bytes written.

In `tests\player_ui_test.c`, add `static uint32_t emergency_consoles; void console_enter_emergency(void) { emergency_consoles++; }` and assert `emergency_consoles == 1U` inside the `player_ui_assert_fault` test case. In `tests\status_report_test.c`, assert `CONSOLE_FAULT_OS` formats as `uart=OS/...`.

- [ ] **Step 2: Run targeted Diagnostics and Ui tests to verify RED**

Run: `& .\tests\run-host.ps1 -Suite Diagnostics ; & .\tests\run-host.ps1 -Suite Ui -Case player-ui`
Expected: FAIL with unresolved symbols `console_enable_task_tx`, `console_enter_emergency`, `console_uart_irq`, and `CONSOLE_FAULT_OS`.

- [ ] **Step 3: Implement task-mode IRQ TX, abort recovery, emergency fallback, vector wiring, and `.suc` rules**

- Implement `console_enable_task_tx()`, `console_enter_emergency()`, `console_uart_irq()`, `HAL_UART_TxCpltCallback()`, and `HAL_UART_ErrorCallback()` in `bsp\console.c` (`CONSOLE_LOCK_TIMEOUT_MS = 150U`, `CONSOLE_TX_TIMEOUT_MS = 100U`, `USART1_IRQn` priority `7U`). Capture `TxXferCount` and `Instance->ISR` prior to `HAL_UART_AbortTransmit(&uart)`.
- Declare and route `USART1_IRQHandler(void)` -> `console_uart_irq()` in `bsp\stm32f7xx_it.h` and `bsp\stm32f7xx_it.c`.
- Call `console_enable_task_tx()` in `app\main.c` after `os_init()` alongside `control_bus_enable_task_locking()`.
- Call `console_enter_emergency()` in `player_ui_assert_fault()` (`app\player_ui.c`) right after `audio_out_emergency_stop()`.
- Update `app\status_report.c` (`"OS"` in `console_faults[]`) and `iar\stack_usage.suc` (add `USART1_IRQHandler` to `call graph root [interrupt]` and `possible calls HAL_UART_IRQHandler : UART_TxISR_8BIT [stm32f7xx_hal_uart.o];`).

- [ ] **Step 4: Run host tests and IAR Debug build to verify GREEN**

Run:
```powershell
& .\tests\run-host.ps1 -Suite Diagnostics -Configuration Debug
& .\tests\run-host.ps1 -Suite Diagnostics -Configuration Release
& .\tests\run-host.ps1 -Suite Ui -Case player-ui -Configuration Debug
& 'C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\IarBuild.exe' '.\iar\SY-RTOS-MP3Player.ewp' -build Debug -log all
```
Expected: All host executables PASS in Debug/Release; IAR Debug build finishes with `0` errors and `0` warnings/stack-graph remarks in project code.

- [ ] **Step 5: Commit Task 1**

```powershell
git add bsp\console.h bsp\console.c bsp\stm32f7xx_it.h bsp\stm32f7xx_it.c app\main.c app\player_ui.c app\status_report.c iar\stack_usage.suc tests\console_test.c tests\player_ui_test.c tests\status_report_test.c
git commit -m "feat(console): switch USART1 diagnostics to non-blocking IRQ TX" -m "Co-authored-by: Copilot <223556219+Copilot@users.noreply.github.com>"
```

---

### Task 2: Global D-Cache Enablement & ARMv7-M MPU Coherency (`P1-2`)

**Files:**
- Modify: `bsp\board.h`
- Modify: `bsp\board.c`
- Modify: `bsp\display.c`
- Modify: `bsp\audio_out.c`
- Modify: `bsp\sd_diskio.c`
- Modify: `tests\fakes\core_cm7.h`
- Modify: `tests\fakes\stm32f7xx_hal.h`
- Create: `tests\board_test.c`
- Modify: `tests\display_startup_test.c`
- Modify: `tests\audio_out_test.c`
- Modify: `tests\sd_diskio_test.c`
- Modify: `tests\run-host.ps1`

**Interfaces:**
- Produces in `bsp\board.h`:
  - `#define BOARD_DMA_REGION_BASE 0x2004C000UL`
  - `#define BOARD_DMA_REGION_SIZE 0x00004000UL` (`16 KB` SRAM2 `.dma`)
  - `bool board_dma_buffer_coherent(const void *buffer, size_t size);` — returns `false` if `buffer == NULL || size == 0U`; if `(SCB->CCR & SCB_CCR_DC_Msk) == 0U`, returns `true`; when D-Cache is enabled, requires `.dma` MPU protection active (`(MPU->CTRL & MPU_CTRL_ENABLE_Msk) != 0U`), `((uintptr_t)buffer & 31U) == 0U`, `(uintptr_t)buffer >= BOARD_DMA_REGION_BASE`, and `size <= (BOARD_DMA_REGION_BASE + BOARD_DMA_REGION_SIZE) - (uintptr_t)buffer`.
- Internal & cross-driver behavior in `bsp\board.c`, `bsp\display.c`, `bsp\audio_out.c`, `bsp\sd_diskio.c`:
  - `board_init()` (`bsp\board.c`) configures ARMv7-M MPU Regions `0..3` (`0`: `0x60000000` `512MB` No Access XN; `1`: `0x80000000` `512MB` No Access XN; `2`: `0xC0000000` `256MB` No Access XN; `3`: `0x2004C000` `16KB` Full Access `TEX=1, C=0, B=0, S=1` Non-Cacheable XN), disables Regions `4..7`, calls `HAL_MPU_Enable(MPU_PRIVILEGED_DEFAULT)`, marks `.dma` MPU protection active, and then enables D-Cache (`SCB_EnableDCache()`, or `SCB_CleanInvalidateDCache()` if `CCR.DC` was already set).
  - `memory_policy()` in `bsp\display.c` configures Regions `0..3` identically (keeping Region 3 `.dma` enabled!) and disables Regions `4..6` without turning off MPU while D-Cache is active, then calls `HAL_MPU_Enable(MPU_PRIVILEGED_DEFAULT)`. After `memory_init()`, `display_init()` enables **Region 5 first** (`0xC0000000`, `512KB`, Full Access, `TEX=1, C=0, B=0, S=1` Non-Cacheable XN for LTDC framebuffer) followed by **Region 4** (`0xC0000000`, `8MB`, Full Access, `TEX=1, C=1, B=1, S=0` Write-Back Write-Allocate XN for SDRAM), and after `BSP_QSPI_EnableMemoryMappedMode()` enables **Region 6** (`0x90000000`, `16MB`, `MPU_REGION_PRIV_RO_URO`, `TEX=0, C=1, B=0, S=0` Write-Through Cacheable XN).
  - `audio_out_init()` replaces `(SCB->CCR & SCB_CCR_DC_Msk) != 0U` rejection with `!board_dma_buffer_coherent(samples, sizeof samples)` -> `AUDIO_OUT_INVALID`.
  - `disk_initialize()` replaces `(SCB->CCR & SCB_CCR_DC_Msk) != 0U` rejection with `!board_dma_buffer_coherent(bounce, sizeof bounce)` -> `diagnostics.stage = 5U; faulted = true; return STA_NOINIT;`.

- [ ] **Step 1: Write failing tests in `tests\board_test.c`, `tests\display_startup_test.c`, `tests\audio_out_test.c`, and `tests\sd_diskio_test.c`**

- Create `tests\board_test.c` and register `board` in `tests\run-host.ps1` (`Dma` suite, `/DTEST_BOARD=1`):
  - Assert `board_init()` disables FPU (`CPACR`, `FPCCR`), configures MPU Regions `0..3` and enables MPU *before* `SCB_EnableDCache()` sets `SCB->CCR |= SCB_CCR_DC_Msk`, and calls `SCB_CleanInvalidateDCache()` if `CCR.DC` was already set at warm boot.
  - Assert `board_dma_buffer_coherent()` with `CCR.DC = 1`: accepts `(void *)0x2004C000U, 16384U`; rejects `NULL`, `size = 0`, `(void *)0x2004BFE0U, 32U` (below `.dma`), `(void *)0x2004C004U, 32U` (unaligned), `(void *)0x2004FFE0U, 64U` (crosses `0x20050000`), `(void *)0x2004C000U, SIZE_MAX` (overflow), and rejects when `MPU->CTRL == 0U`.
- Update `tests\display_startup_test.c` (`normal_read()` recognizing `TypeExtField == MPU_TEX_LEVEL1 || region->IsCacheable == MPU_ACCESS_CACHEABLE`):
  - Assert Region 3 (`0x2004C000`, `16KB`, Non-Cacheable) stays enabled throughout `display_init()`.
  - Assert Region 5 (`0xC0000000`, `512KB`, Non-Cacheable) is enabled *before* Region 4 (`0xC0000000`, `8MB`, WBWA `C=1, B=1, TEX=1, S=0`), so `region_at(0xC0000000U)` is Non-Cacheable while `region_at(0xC0080000U)` and `region_at(0xC0500000U)` are WBWA Cacheable, and `region_at(0x90000000U)` is `MPU_REGION_PRIV_RO_URO` Write-Through (`TEX=0, C=1, B=0, S=0`).
- In `tests\audio_out_test.c` and `tests\sd_diskio_test.c`:
  - Provide controllable `board_dma_buffer_coherent()` test double; set `test_core.CCR = SCB_CCR_DC_Msk` and assert init succeeds when coherent (`true`) and fails (`AUDIO_OUT_INVALID` / `STA_NOINIT` with `stage == 5U`) when non-coherent (`false`).

- [ ] **Step 2: Run Dma, Storage (`sd-diskio`), and Ui (`display-startup`) tests to verify RED**

Run: `& .\tests\run-host.ps1 -Suite Dma -Case board ; & .\tests\run-host.ps1 -Suite Ui -Case display-startup`
Expected: FAIL with missing `board_dma_buffer_coherent` and updated MPU region expectations.

- [ ] **Step 3: Implement MPU region layout, D-Cache startup, and `.dma` coherency checks**

- Extend `tests\fakes\core_cm7.h` and `tests\fakes\stm32f7xx_hal.h` with `TEST_BOARD` fake hooks (`MPU->CTRL`, `SCB_EnableDCache`, `SCB_CleanInvalidateDCache`, `SCB_EnableICache`, `FPU`, `DWT`, `RCC`/`PWR`).
- Implement early MPU Regions `0..3`, `board_init()` D-Cache activation, and `board_dma_buffer_coherent()` in `bsp\board.c` / `bsp\board.h`.
- Update `memory_policy()` and `display_init()` in `bsp\display.c` to keep Region 3 active and configure Regions 5, 4, and 6 with exact `TEX/C/B/S` attributes.
- Update `bsp\audio_out.c` and `bsp\sd_diskio.c` to include `"board.h"` and validate `samples` / `bounce` via `board_dma_buffer_coherent()`.

- [ ] **Step 4: Run host tests and IAR Debug build to verify GREEN**

Run:
```powershell
& .\tests\run-host.ps1 -Suite Dma -Configuration Debug
& .\tests\run-host.ps1 -Suite Dma -Configuration Release
& .\tests\run-host.ps1 -Suite Storage -Case sd-diskio -Configuration Debug
& .\tests\run-host.ps1 -Suite Ui -Case display-startup -Configuration Debug
& 'C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\IarBuild.exe' '.\iar\SY-RTOS-MP3Player.ewp' -build Debug -log all
```
Expected: PASS in Debug/Release; IAR Debug build succeeds with `0` errors and `0` warnings.

- [ ] **Step 5: Commit Task 2**

```powershell
git add bsp\board.h bsp\board.c bsp\display.c bsp\audio_out.c bsp\sd_diskio.c tests\fakes\core_cm7.h tests\fakes\stm32f7xx_hal.h tests\board_test.c tests\display_startup_test.c tests\audio_out_test.c tests\sd_diskio_test.c tests\run-host.ps1
git commit -m "feat(bsp): enable Cortex-M7 D-Cache with MPU coherency regions" -m "Co-authored-by: Copilot <223556219+Copilot@users.noreply.github.com>"
```

---

### Task 3: Persistent FatFs Mount & Cycle-Permuted Library Scan (`P1-3`)

**Files:**
- Modify: `middleware\track_reader.h`
- Modify: `middleware\track_reader.c`
- Modify: `middleware\library.c`
- Modify: `app\player.c`
- Test: `tests\track_reader_test.c`, `tests\library_test.c`, `tests\player_test.c`

**Interfaces:**
- Produces in `middleware\track_reader.h`:
  - `TrackReadResult track_unmount(void);` — returns `TRACK_IO_ERROR` (`last_error = FR_LOCKED`) if `opened` is true; returns `TRACK_OK` immediately if `!mounted`; otherwise calls `f_mount(NULL, drive, 0)`, clears `mounted = false`, and returns `TRACK_OK` or `record_error(result)`.
  - Updated `track_mount(void)` — returns `TRACK_IO_ERROR` (`FR_LOCKED`) if `opened`; returns `TRACK_OK` without calling `f_mount` when `mounted` is already true; clears `mounted = false` in `record_error()` whenever FatFs returns `FR_DISK_ERR`, `FR_NOT_READY`, `FR_INVALID_DRIVE`, or `FR_INT_ERR`.
- Internal behavior in `middleware\library.c` and `app\player.c`:
  - `library_scan()` insertion-sorts `uint16_t order[LIBRARY_MAX_TRACKS]` using `compare_paths(index->paths[order[position - 1U]], index->paths[key_index]) > 0` (preserving discovery order on case-insensitive ties), then permutes `index->paths` in-place along permutation cycles using `sort_path` as a single `1024`-byte scratch buffer (invoking `yield(context)` per sorted item as before).
  - `scan_progress(void *context)` in `app\player.c` increments a scan-local `uint32_t` counter passed via `context` from `player_reader_task` and calls `os_delay_ms(1U)` only when `(++(*steps) & 15U) == 0U`.

- [ ] **Step 1: Write failing tests in `tests\track_reader_test.c`, `tests\library_test.c`, and `tests\player_test.c`**

- In `tests\track_reader_test.c`:
  - Update `f_mount` fake to count `mount_calls` / `unmount_calls` (`fs == NULL && option == 0`) and reset via `track_unmount()` inside `fixture()`.
  - Add `persistent_mount_reused_until_disk_error_or_unmount()`: open/close two tracks back-to-back and assert `mount_calls == 1`; assert `track_unmount()` while `opened` fails with `FR_LOCKED`; trigger `FR_DISK_ERR` on `track_read`, close, reopen, and assert `mount_calls == 2`; call `track_unmount()` after `track_close()` and assert `unmount_calls == 1` and next `track_open` increments `mount_calls == 3`.
- In `tests\library_test.c`:
  - Add reverse-sorted 256-track (`LIBRARY_MAX_TRACKS`) and case-folded tie (`"0:/Track.mp3"` before `"0:/track.MP3"`) test cases verifying exact alphabetical order, tie stability, and yield callback count.
- In `tests\player_test.c`:
  - Trigger `player_scan_library()` with a simulated 33-step scan invoking the `yield` callback 33 times and assert `os_delay_ms(1U)` is called exactly `2` times (`33 / 16 == 2`) while `library_snapshot.count` updates on every callback.

- [ ] **Step 2: Run Storage and Player tests to verify RED**

Run: `& .\tests\run-host.ps1 -Suite Storage -Case track-reader ; & .\tests\run-host.ps1 -Suite Player -Case player`
Expected: FAIL with missing `track_unmount` and unthrottled `os_delay_ms(1U)` count (`33` instead of `2`).

- [ ] **Step 3: Implement persistent mount, cycle-permuted index sort, and 1-in-16 scan yield**

- Update `middleware\track_reader.h` and `middleware\track_reader.c` with `mounted` state, `track_unmount()`, and disk-fault invalidation in `record_error()`.
- Update `middleware\library.c` to sort `uint16_t order[LIBRARY_MAX_TRACKS]` and apply cycle-leader in-place permutation using `sort_path` (`PLAYER_PATH_CAPACITY` bytes).
- Update `scan_progress()` and `player_reader_task()` in `app\player.c` to pass `uint32_t scan_steps = 0` via `context` and sleep every 16th callback.

- [ ] **Step 4: Run Storage and Player suites in Debug and Release to verify GREEN**

Run:
```powershell
& .\tests\run-host.ps1 -Suite Storage -Configuration Debug
& .\tests\run-host.ps1 -Suite Storage -Configuration Release
& .\tests\run-host.ps1 -Suite Player -Configuration Debug
& .\tests\run-host.ps1 -Suite Player -Configuration Release
```
Expected: PASS across all Storage and Player executables in Debug and Release.

- [ ] **Step 5: Commit Task 3**

```powershell
git add middleware\track_reader.h middleware\track_reader.c middleware\library.c app\player.c tests\track_reader_test.c tests\library_test.c tests\player_test.c
git commit -m "perf(library): cache FatFs mount and sort paths via index permutation" -m "Co-authored-by: Copilot <223556219+Copilot@users.noreply.github.com>"
```

---

### Task 4: SD Card Hot-Swap & Error Recovery (`P1-4`)

**Files:**
- Modify: `bsp\sd_diskio.h`
- Modify: `bsp\sd_diskio.c`
- Modify: `app\player.c`
- Test: `tests\sd_diskio_test.c`, `tests\player_test.c`

**Interfaces:**
- Produces in `bsp\sd_diskio.h`:
  - `uint32_t resets;` appended to `SdDiskDiagnostics`.
  - `void sd_diskio_reset(void);` — must only be called when no read transfer is active (`!transfer_pending`); disables and clears pending `DMA2_Stream3_IRQn` and `SDMMC1_IRQn`, clears `SDMMC_DCTRL_DMAEN | SDMMC_DCTRL_DTEN` and calls `HAL_SD_DeInit(&card)` / `HAL_DMA_DeInit(&receive_dma)` / `HAL_DMA_DeInit(&transmit_dma)` when initialized (zeroing `card`, `receive_dma`, `transmit_dma`, `card_info`), drains `completion` via `os_semaphore_take(&completion, 0U)`, sets `faulted = false`, `transfer_pending = false`, `transfer_failed = false`, `status = STA_NOINIT`, clears `diagnostics.stage/hal_error/os_error/abort_status`, and increments `diagnostics.resets`.
- Consumes in `app\player.c`:
  - In `player_reader_task()`, immediately before `library_scan(...)`, call `(void)track_unmount(); sd_diskio_reset();` so every library scan/rescan starts from a clean FatFs and SDMMC state without coupling `middleware\library.c` to BSP headers.

- [ ] **Step 1: Write failing tests in `tests\sd_diskio_test.c` and `tests\player_test.c`**

- In `tests\sd_diskio_test.c`:
  - Add `"hot-swap-recovery"` scenario: trigger `"command-error"` so `faulted == true` and `disk_initialize(0)` returns `STA_NOINIT`; simulate card absent (`GPIO_PIN_SET` on `PC13`), call `sd_diskio_reset()`, assert `disk_initialize(0)` returns `STA_NODISK | STA_NOINIT` without latching `faulted`; simulate card reinserted (`GPIO_PIN_RESET`), call `sd_diskio_reset()`, assert `disk_initialize(0) == 0`, `disk_read(0, data, 2, 1) == RES_OK`, and `diagnostics.resets == 2U && diagnostics.stage == 0U && diagnostics.hal_error == 0U`.
- In `tests\player_test.c`:
  - Track call sequence in `track_unmount()`, `sd_diskio_reset()`, and `library_scan()`; assert `player_scan_library()` invokes `track_unmount` -> `sd_diskio_reset` -> `library_scan` in exact order and recovers from a previous `PLAYER_ERROR` / `LIBRARY_ERROR` state into `LIBRARY_READY`.

- [ ] **Step 2: Run `sd-diskio` and `player` tests to verify RED**

Run: `& .\tests\run-host.ps1 -Suite Storage -Case sd-diskio ; & .\tests\run-host.ps1 -Suite Player -Case player`
Expected: FAIL with unresolved symbol `sd_diskio_reset` and `resets` member.

- [ ] **Step 3: Implement `sd_diskio_reset()` and wire rescan teardown in `player_reader_task()`**

- Implement `sd_diskio_reset()` in `bsp\sd_diskio.c` and declare it with `SdDiskDiagnostics.resets` in `bsp\sd_diskio.h`.
- Call `(void)track_unmount(); sd_diskio_reset();` before `library_scan()` in `player_reader_task()` (`app\player.c`).

- [ ] **Step 4: Run host tests and IAR Debug build to verify GREEN**

Run:
```powershell
& .\tests\run-host.ps1 -Suite Storage -Case sd-diskio -Configuration Debug
& .\tests\run-host.ps1 -Suite Storage -Case sd-diskio -Configuration Release
& .\tests\run-host.ps1 -Suite Player -Configuration Debug
& .\tests\run-host.ps1 -Suite Player -Configuration Release
& 'C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\IarBuild.exe' '.\iar\SY-RTOS-MP3Player.ewp' -build Debug -log all
```
Expected: PASS in Debug/Release; IAR Debug build succeeds with `0` errors and `0` warnings.

- [ ] **Step 5: Commit Task 4**

```powershell
git add bsp\sd_diskio.h bsp\sd_diskio.c app\player.c tests\sd_diskio_test.c tests\player_test.c
git commit -m "feat(sd): add SDMMC fault reset and hot-swap recovery on rescan" -m "Co-authored-by: Copilot <223556219+Copilot@users.noreply.github.com>"
```

---

### Task 5: Runtime Stack Watermark Telemetry & Phase 2 Evidence Checker (`P1-5`)

**Files:**
- Modify: `third_party\sy-rtos\kernel\os.h` (on submodule branch `feat/stack-watermarks`)
- Modify: `third_party\sy-rtos\kernel\os.c` (on submodule branch `feat/stack-watermarks`)
- Modify: `bsp\board.h`
- Modify: `bsp\board.c`
- Modify: `app\status_report.h`
- Modify: `app\status_report.c`
- Create: `tools\phase2_check.py`
- Modify: `tests\fakes\core_cm7.h`
- Create: `tests\os_stack_test.c`
- Modify: `tests\board_test.c`
- Modify: `tests\status_report_test.c`
- Modify: `tests\evidence_test.py`
- Modify: `tests\run-host.ps1`
- Modify: `README.md`

**Interfaces:**
- Produces in `third_party\sy-rtos\kernel\os.h`:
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
  - `initialize_task()` fills `stack[0 .. OS_TASK_STACK_WORDS - 1]` with `0xA5A5A5A5UL` before `initialize_stack()`.
  - `os_stack_count()` returns `0U` before `os_init()` (`os_idle_task.stack_base == NULL`), otherwise `os_task_count + 1U`.
  - `os_stack_usage(index, usage)` maps `0 .. os_task_count - 1` to `os_tasks[index]` and `os_task_count` to `&os_idle_task`, scanning upward from `stack_base[0]` while words equal `0xA5A5A5A5UL`.
- Produces in `bsp\board.h`:
  - `bool board_msp_stack_usage(uint32_t *used_bytes, uint32_t *total_bytes);` — paints `[CSTACK$$Base, (__get_MSP() & ~3U) - 64U)` with `0xA5A5A5A5UL` at entry to `board_init()` (`#ifdef __ICCARM__` via `#pragma section = "CSTACK"`, plus `#ifdef TEST_BOARD` `void board_test_configure_msp(uint32_t *words, size_t word_count, size_t active_top_bytes)` for host testing) and scans upward from `base` for untouched `0xA5A5A5A5UL` words.
- Produces in `app\status_report.h` / `app\status_report.c`:
  - `int status_format_stacks(char *buffer, size_t capacity);` — formats exact line:
    `[stack] audio=<used>/<total> reader=<used>/<total> status=<used>/<total> ui=<used>/<total> idle=<used>/<total> msp=<used>/<total>\r\n`
    lookup by task name (`audio`, `reader`, `status`, `ui`, `idle`) + `board_msp_stack_usage`, returning `-1` if any stack query fails, and printed once per second in `status_report_task` immediately after `[ui]`.
- Produces in `tools\phase2_check.py`:
  - Standalone Python CLI preserving `tools\phase1_check.py` untouched while supporting `media`, `run`, `stack-layout`, `stack`, `pcm`, and `extract` for the current 4-task + idle (`os_task_stacks` = `65536` / `0x10000`, `os_idle_stack` = `16384` / `0x4000`, `CSTACK` = `4096` / `0x1000`, `16384`-byte stack dumps) and requiring `[mp3]`, `[fault]`, `[ui]`, and `[stack]` snapshots in `check_run()` with `>= 25%` free margin (`free >= 4096` for `audio`/`reader`/`status`/`ui`/`idle`, `free >= 1024` for `msp`), non-decreasing stack `used` watermarks, and `ui` `fault=0` / `fatal_uart_err=0`.

- [ ] **Step 1: Write failing tests in `tests\os_stack_test.c`, `tests\board_test.c`, `tests\status_report_test.c`, and `tests\evidence_test.py`**

- Create `tests\os_stack_test.c` and register `os-stack` in `tests\run-host.ps1` (`Diagnostics` suite, `/DSTM32F746xx /DTEST_CORE_CONTEXT=1 /DTEST_OS_KERNEL=1 /DOS_MAX_TASKS=4U /DOS_TASK_STACK_WORDS=4096U`):
  - Before `os_init()`: assert `os_stack_count() == 0U` and `!os_stack_usage(0U, &usage)`.
  - After `os_init()` + 4 `os_create_task` calls: assert `os_stack_count() == 5U`; each task and `idle` reports `stack_bytes == 16384U`, `used_bytes == 64U` (initial 16-word frame), `free_bytes == 16320U`; `!os_stack_usage(5U, &usage)` and `!os_stack_usage(0U, NULL)`.
  - Overwrite low words down to `stack_base[0]` and assert `used_bytes == 16384U && free_bytes == 0U` without reading out of bounds.
- In `tests\board_test.c`: test `board_test_configure_msp` + `board_msp_stack_usage` preserving the top 64-byte live cushion (`4096` total -> `used == 64`, then simulated deeper frame -> exact `used_bytes`, and `0` free words -> `used == 4096`).
- In `tests\status_report_test.c`: stub `os_stack_count`, `os_stack_usage`, and `board_msp_stack_usage`; assert `status_format_stacks` and `status_report_task` emit `[stack] audio=512/16384 reader=2048/16384 status=1536/16384 ui=6144/16384 idle=256/16384 msp=768/4096` and return `-1` when a required stack is missing.
- In `tests\evidence_test.py`: keep all existing `phase1_check` tests intact and add `Phase2EvidenceTests` importing `phase2_check` to verify 5×16 KiB + 4 KiB `.map` layout, valid `[mp3]`+`[fault]`+`[ui]`+`[stack]` logs, rejection of `< 25%` free margin (`audio=12289/16384` or `msp=3073/4096`), rejection of decreasing stack watermarks, and rejection of nonzero `ui` `fault`.

- [ ] **Step 2: Run Diagnostics, Dma (`board`), and Evidence tests to verify RED**

Run: `& .\tests\run-host.ps1 -Suite Diagnostics ; & .\tests\run-host.ps1 -Suite Evidence`
Expected: FAIL with missing `os_stack_count` / `os_stack_usage`, missing `status_format_stacks`, and missing `phase2_check` module.

- [ ] **Step 3: Implement `SY-RTOS` stack watermarks, MSP paint/scan, `[stack]` UART reporting, `phase2_check.py`, and docs**

- Create branch `feat/stack-watermarks` in `third_party\sy-rtos` (`git -C third_party\sy-rtos checkout -b feat/stack-watermarks`) and implement `OsStackUsage`, `os_stack_count()`, and `os_stack_usage()` in `third_party\sy-rtos\kernel\os.h` and `os.c`.
- Add `TEST_OS_KERNEL` definitions in `tests\fakes\core_cm7.h` so `third_party\sy-rtos\kernel\os.c` compiles cleanly on MSVC `/W4 /WX`.
- Implement MSP painting in `board_init()` and `board_msp_stack_usage()` in `bsp\board.h` / `bsp\board.c`.
- Implement `status_format_stacks()` and emit `[stack]` in `app\status_report.h` / `app\status_report.c`.
- Create `tools\phase2_check.py` and update `README.md` with the `[stack]` telemetry format, D-Cache/MPU map summary, SD hot-swap rescan behavior, and `tools\phase2_check.py` usage.

- [ ] **Step 4: Run full host test gates (`All` Debug & Release) and both IAR Debug builds (`SY-RTOS` + `SY-RTOS-MP3Player`)**

Run:
```powershell
& .\tests\run-host.ps1 -Suite All -Configuration Debug
& .\tests\run-host.ps1 -Suite All -Configuration Release
& 'C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\IarBuild.exe' '.\third_party\sy-rtos\iar\SY-RTOS.ewp' -build Debug -log all
& 'C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\IarBuild.exe' '.\iar\SY-RTOS-MP3Player.ewp' -build Debug -log all
```
Expected: `PASS: All/Debug.` and `PASS: All/Release.` with zero compiler warnings; both `SY-RTOS.ewp` and `SY-RTOS-MP3Player.ewp` complete with `0` errors and `0` warnings (outside unmodified LVGL remarks).

- [ ] **Step 5: Commit `SY-RTOS` submodule and parent repository**

```powershell
git -C third_party\sy-rtos add kernel\os.h kernel\os.c
git -C third_party\sy-rtos commit -m "feat(kernel): add stack watermark painting and inspection API" -m "Co-authored-by: Copilot <223556219+Copilot@users.noreply.github.com>"
git add third_party\sy-rtos bsp\board.h bsp\board.c app\status_report.h app\status_report.c tools\phase2_check.py tests\fakes\core_cm7.h tests\os_stack_test.c tests\board_test.c tests\status_report_test.c tests\evidence_test.py tests\run-host.ps1 README.md
git commit -m "feat(diagnostics): report SY-RTOS and MSP stack watermarks with Phase 2 checker" -m "Co-authored-by: Copilot <223556219+Copilot@users.noreply.github.com>"
```

---

## Post-Implementation User Hardware Gate

After Tasks 1–5 pass all host (`Debug` / `Release`) and IAR `Debug` verification gates, hand off to the user for physical STM32F746G-DISCO validation (per Spec §4.3):

1. Flash `iar\Debug\Exe\SY-RTOS-MP3Player.out` and capture ST-LINK VCP (`115200 8N1`). Verify clean `[boot]`, `[mp3]`, `[fault]`, `[ui]`, and `[stack]` lines with `underrun=0` and responsive touch UI during UART output and cover art decoding.
2. Run a 10-minute `44.1 kHz` / `48 kHz` capture with cover/lyric track switches and validate with `python .\tools\phase2_check.py run <capture.log> --rate 44100 --seconds 600` and `python .\tools\phase2_check.py stack-layout .\iar\Debug\List\SY-RTOS-MP3Player.map --msp <boot_msp>` (`>= 25%` untouched headroom across all 5 stacks + `MSP`).
3. Remove and reinsert the microSD card while stopped (or after an induced read error) and press **Rescan** on the LCD to confirm clean recovery to `LIBRARY_READY`.

