# Milestone 2C: User Button (`PI11`), Screen Auto-Sleep, On-Screen Diagnostics & USB Card Reader Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Deliver onboard `PI11` button controls + `PK3` LCD backlight auto-sleep, a live on-screen system/stack diagnostics screen (`Stats`), and USB 2.0 Mass Storage Card Reader Mode (`Device MSC` on `CN13` `USB_OTG_FS`) while preserving `_FS_READONLY = 1` for player operation and keeping `PA9` (`USART1_TX` ST-LINK VCP) active.

**Architecture:** `bsp/board` and `bsp/display` expose `PI11` button input and `PK3` backlight control, while `bsp/sd_diskio` adds raw DMA block read/write (`DMA2_Stream6` TX + `4 KiB` `.dma` `bounce`) without opening FatFs writes. `middleware/usb_msc_bot` implements a pure, HAL-free USB Chapter-9 + Bulk-Only Transport (`BOT`) + Transparent SCSI state machine bridged to `USB_OTG_FS` (`HAL_PCD`) by `bsp/usb_msc_device`, with all SDMMC block I/O executed in `player_reader_task` (`app/player`) and auto-rescanning the library upon USB exit.

**Tech Stack:** C11, STM32CubeF7 HAL (`HAL_PCD` / `LL_USB` / `HAL_SD` / `DMA2_Stream6`), `SY-RTOS`, LVGL 9 (`480×272` RGB565), MSVC `/W4 /WX` host suites, IAR EWARM `9.x` (`--fpu=None`).

**Spec:** `docs/superpowers/specs/2026-12-01-milestone-2c-hardware-diagnostics-usb-design.md`

## Global Constraints

- `--fpu=None`: integer math only (`0` `float` or `double`).
- Zero C heap (`__ICFEDIT_size_heap__ = 0`), **zero `.sdram` growth** (`"P5"` `.sdram` stays `0x2FFD40 / 0x300000`), and zero new indirect function pointers (`USE_HAL_PCD_REGISTER_CALLBACKS = 0U`; `iar/stack_usage.suc` updated with `SD_DMATransmitCplt`, `DMA2_Stream6_IRQHandler`, and `OTG_FS_IRQHandler`).
- `PA9` (`USART1_TX` ST-LINK VCP) must NEVER be reconfigured by USB (`vbus_sensing_enable = DISABLE`; only `PA11` and `PA12` use `GPIO_AF10_OTG_FS`).
- FatFs `_FS_READONLY = 1` and `disk_write() -> RES_WRPRT` remain strictly enforced; `player_reader_task` is the sole caller of `sd_diskio_read_blocks()` / `sd_diskio_write_blocks()` (never `OTG_FS_IRQHandler`!).
- `PersistRecord` remains `2048 B` (`PERSIST_VERSION = 1U`), storing `screen_timeout_mode` (`0 = 60s`, `1 = 30s`, `2 = Off`) at byte `1961` (`reserved1[0]`), backward-compatible with zero-filled legacy records.
- All host suites (`Debug` & `Release`, `/W4 /WX`), `68/68` real MP3 replay, IAR `Debug` build (`0` errors, `0` warnings), and `phase2_check.py stack-layout` must pass.

## Review Focus

1. **Wake-on-touch accidentally clicking UI controls (`player_ui.c` — Task 4):** Tapping a sleeping dark screen (`!display_backlight_enabled()`) must turn the backlight on and swallow that touch gesture until finger release (`!raw.pressed`) so waking never triggers a hidden button click or slider jump.
2. **USB `OTG_FS` hijacking `PA9` (`USART1_TX`) or stalling ISR on SDMMC (`usb_msc_device.c`, `player.c` — Task 2 & Task 3):** `usb_msc_device_start()` must leave `PA9`/`PA10` untouched (`vbus_sensing_enable = DISABLE`), and `OTG_FS_IRQHandler` must never call `sd_diskio_*` directly—all sector reads/writes execute in `player_reader_task`!
3. **Multi-sector `READ_10` / `WRITE_10` > `4 KiB` & LBA overflow (`usb_msc_bot.c` — Task 2):** Windows/Linux routinely issue `64 KiB` (`128`-sector) `READ_10` / `WRITE_10` commands; `usb_msc_bot` must stream them seamlessly in `8`-sector (`4,096 B`) chunks and reject `lba >= block_count` or `count > block_count - lba` with SCSI `LOGICAL_BLOCK_ADDRESS_OUT_OF_RANGE` (`05/21/00`) without overflowing `uint32_t`.
4. **SDMMC write card-programming busy state & sticky idle flags (`sd_diskio.c` — Task 1):** After `HAL_SD_TxCpltCallback` fires (`DATAEND`), the microSD card remains in `HAL_SD_CARD_PROGRAMMING` (`7`) until flash programming completes; `sd_diskio_write_blocks()` must poll `HAL_SD_GetCardState(&card) == HAL_SD_CARD_TRANSFER` (`1 ms` slices up to `3,000 ms`) before starting the next chunk or returning!
5. **Playing music while USB Card Reader owns SDMMC, or stale library after USB write (`player.c` — Task 3):** Entering USB Card Reader must reject `PLAYER_COMMAND_PLAY` / `player_scan_library()` with `PLAYER_CONTROL_BUSY` until exited, and exiting USB Card Reader must stop USB, reset `sd_diskio`, and automatically run `library_scan()` + `playlist_scan()` so newly copied files appear immediately.

---

### Task 1: `PI11` User Button, `PK3` Backlight Control & `DMA2_Stream6` SDMMC Block Write Primitives

**Files:**
- Modify: `bsp/board.h`
- Modify: `bsp/board.c`
- Modify: `bsp/display.h`
- Modify: `bsp/display.c`
- Modify: `bsp/sd_diskio.h`
- Modify: `bsp/sd_diskio.c`
- Modify: `bsp/stm32f7xx_it.h`
- Modify: `bsp/stm32f7xx_it.c`
- Modify: `iar/stack_usage.suc`
- Modify: `tests/board_test.c`
- Modify: `tests/display_startup_test.c`
- Modify: `tests/sd_diskio_test.c`

**Interfaces:**
- Produces:
  - `bsp/board.h`: `bool board_user_button_pressed(void);`
  - `bsp/display.h`: `void display_set_backlight(bool on);`, `bool display_backlight_enabled(void);`
  - `bsp/sd_diskio.h`:
    ```c
    bool sd_diskio_media_info(uint32_t *block_count, uint16_t *block_bytes);
    bool sd_diskio_read_blocks(uint32_t lba, uint32_t count, uint8_t *dst);
    bool sd_diskio_write_blocks(uint32_t lba, uint32_t count, const uint8_t *src);
    void sd_diskio_tx_dma_irq(void);
    ```
  - `bsp/stm32f7xx_it.h` / `bsp/stm32f7xx_it.c`: `void DMA2_Stream6_IRQHandler(void);` calling `sd_diskio_tx_dma_irq()`.

- [ ] **Step 1: Write failing tests in `tests/board_test.c`, `tests/display_startup_test.c`, and `tests/sd_diskio_test.c`**

1. `tests/board_test.c`: verify `board_init()` configures `GPIOI, GPIO_PIN_11` (`GPIO_MODE_INPUT`, `GPIO_NOPULL`) and `board_user_button_pressed()` tracks `GPIOI->IDR` bit `11`.
2. `tests/display_startup_test.c`: verify `display_backlight_enabled()` is `true` (`GPIOK PIN 3` HIGH) after `display_init()`, `display_set_backlight(false)` drives `GPIOK PIN 3` LOW (`display_backlight_enabled() == false`), and `display_set_backlight(true)` restores `GPIOK PIN 3` HIGH.
3. `tests/sd_diskio_test.c`:
   - Verify FatFs `disk_write(0, ...)` STILL returns `RES_WRPRT`!
   - Verify `sd_diskio_media_info(&blocks, &sector_bytes)` auto-initializes SDMMC and returns `LogBlockNbr` & `512U`.
   - Verify `sd_diskio_write_blocks()` splits a `10`-sector write into `8 + 2` sectors through `.dma` `bounce` via `HAL_SD_WriteBlocks_DMA` (`DMA2_Stream6_IRQn`), waits across `HAL_SD_CARD_PROGRAMMING -> HAL_SD_CARD_TRANSFER` (`Review Focus #4`), rejects out-of-range LBAs without overflow, and `sd_diskio_read_blocks()` reads the written sectors back identically!

- [ ] **Step 2: Run `board`, `display-startup`, and `sd-diskio` host tests to verify RED**

Run:
- `& .\tests\run-host.ps1 -Suite Dma -Case board -Configuration Debug`
- `& .\tests\run-host.ps1 -Suite Ui -Case display-startup -Configuration Debug`
- `& .\tests\run-host.ps1 -Suite Storage -Case sd-diskio -Configuration Debug`
Expected: FAIL (missing `board_user_button_pressed`, `display_set_backlight`, `sd_diskio_write_blocks`).

- [ ] **Step 3: Implement `PI11`, `PK3` backlight, and `sd_diskio_write_blocks` (`DMA2_Stream6`) + `iar/stack_usage.suc`**

Implement Spec §3.1 in `bsp/board.*`, `bsp/display.*`, `bsp/sd_diskio.*`, `bsp/stm32f7xx_it.*`, and add `SD_DMATransmitCplt [stm32f7xx_hal_sd.o]` + `DMA2_Stream6_IRQHandler` in `iar/stack_usage.suc`. Ensure `sd_diskio_reset()` disables `DMA2_Stream6_IRQn` alongside `DMA2_Stream3_IRQn` and `SDMMC1_IRQn`, and `fail_transfer()` aborts `transmit_dma` if `HAL_DMA_STATE_BUSY`.

- [ ] **Step 4: Run `Storage`, `Dma`, `Ui` (`Debug` & `Release`) and IAR build to verify GREEN**

Run:
- `& .\tests\run-host.ps1 -Suite Storage -Case sd-diskio -Configuration Debug`
- `& .\tests\run-host.ps1 -Suite Dma -Case board -Configuration Debug`
- `& .\tests\run-host.ps1 -Suite Ui -Case display-startup -Configuration Debug`
- `& .\tests\run-host.ps1 -Suite Storage -Case sd-diskio -Configuration Release`
- `& 'C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\iarbuild.exe' .\iar\SY-RTOS-MP3Player.ewp -make Debug -log warnings`
- `python .\tools\phase2_check.py stack-layout --msp 0x2000FF00 .\iar\Debug\List\SY-RTOS-MP3Player.map`
Expected: PASS (`0` errors, `0` warnings, `.sdram == 0x2FFD40`).

- [ ] **Step 5: Commit Task 1**

```powershell
git add bsp/board.h bsp/board.c bsp/display.h bsp/display.c bsp/sd_diskio.h bsp/sd_diskio.c bsp/stm32f7xx_it.h bsp/stm32f7xx_it.c iar/stack_usage.suc tests/board_test.c tests/display_startup_test.c tests/sd_diskio_test.c
git commit -m "feat(bsp): add PI11 button, PK3 backlight toggle, and DMA2_Stream6 SD block writes" -m "Co-authored-by: Copilot <223556219+Copilot@users.noreply.github.com>"
```

---

### Task 2: Pure USB 2.0 BOT/SCSI Engine & `USB_OTG_FS` (`CN13`) `HAL_PCD` Device Driver

**Files:**
- Create: `middleware/usb_msc_bot.h`
- Create: `middleware/usb_msc_bot.c`
- Create: `bsp/usb_msc_device.h`
- Create: `bsp/usb_msc_device.c`
- Modify: `bsp/stm32f7xx_it.h`
- Modify: `bsp/stm32f7xx_it.c`
- Modify: `config/stm32f7xx_hal_conf.h`
- Modify: `iar/SY-RTOS-MP3Player.ewp`
- Modify: `iar/stack_usage.suc`
- Create: `tests/usb_msc_test.c`
- Create: `tests/usb_msc_device_test.c`
- Modify: `tests/run-host.ps1`

**Interfaces:**
- Produces:
  - `middleware/usb_msc_bot.h`:
    ```c
    #define USB_MSC_SECTOR_BYTES 512U
    #define USB_MSC_BUF_SECTORS  8U
    #define USB_MSC_BUF_BYTES    (USB_MSC_SECTOR_BYTES * USB_MSC_BUF_SECTORS)
    #define USB_MSC_EP0_MPS      64U
    #define USB_MSC_BULK_MPS     64U

    typedef enum {
        USB_BOT_DISK_NONE = 0,
        USB_BOT_DISK_READ = 1,
        USB_BOT_DISK_WRITE = 2
    } UsbBotDiskOp;

    typedef struct {
        bool configured;
        bool media_present;
        bool ejected;
        uint32_t block_count;
        uint32_t read_sectors;
        uint32_t write_sectors;
        uint32_t io_errors;
        /* Internal BOT/SCSI state, sense KCQ, EP0/EP1 staging, and 4 KiB sector buffer */
        ...
    } UsbBotDevice;
    ```
    plus pure transport callbacks/step APIs (`usb_bot_init`, `usb_bot_set_media`, `usb_bot_on_bus_reset`, `usb_bot_on_setup`, `usb_bot_on_ep_in_sent`, `usb_bot_on_ep_out_received`, `usb_bot_pending_disk_op`, `usb_bot_complete_disk_op`).
  - `bsp/usb_msc_device.h`:
    ```c
    typedef struct {
        bool active;
        bool configured;
        bool ejected;
        bool media_present;
        uint32_t block_count;
        uint32_t read_sectors;
        uint32_t write_sectors;
        uint32_t io_errors;
    } UsbMscStatus;

    typedef void (*UsbMscNotify)(void *context);

    bool usb_msc_device_start(uint32_t block_count, bool media_present,
                              UsbMscNotify notify, void *context);
    void usb_msc_device_stop(void);
    bool usb_msc_device_pending_io(UsbBotDiskOp *op, uint32_t *lba,
                                   uint32_t *sectors, uint8_t **buffer);
    void usb_msc_device_complete_io(bool ok);
    void usb_msc_device_get_status(UsbMscStatus *status);
    void usb_msc_device_irq(void);
    ```

- [ ] **Step 1: Write failing tests in `tests/usb_msc_test.c` and `tests/usb_msc_device_test.c`**

1. Create `tests/usb_msc_test.c` (added to `Storage` suite in `tests/run-host.ps1`):
   - Test full USB Chapter-9 enumeration (`GET_DESCRIPTOR` Device/Config/Strings `0..3`/DeviceQualifier STALL, `SET_ADDRESS`, `SET_CONFIGURATION(1)`, `GET_MAX_LUN -> 0x00`).
   - Test SCSI discovery (`INQUIRY` standard + `EVPD` `0x00`/`0x80`, `TEST_UNIT_READY` ready vs no-media `02/3A/00`, `READ_FORMAT_CAPACITIES`, `READ_CAPACITY_10`, `MODE_SENSE_6` & `MODE_SENSE_10`).
   - Test `16`-sector (`8,192 B` > `4 KiB` buffer!) `WRITE_10` followed by `16`-sector `READ_10` streamed across `64 B` FS Bulk packets and `2 × 8`-sector disk ops (`Review Focus #3`), verifying byte-for-byte RAM disk integrity and `read_sectors == 16, write_sectors == 16`!
   - Test LBA overflow (`lba = block_count`, `lba = UINT32_MAX, count = 2` -> `05/21/00` `CSW_CMD_FAILED`, `Review Focus #3`), BOT Phase Error + `CLEAR_FEATURE(HALT)` wedge + `BOT_MASS_STORAGE_RESET` recovery, and `START_STOP_UNIT` (`LoEj=1, Start=0` -> `ejected == true`).
2. Create `tests/usb_msc_device_test.c` (added to `Dma` suite in `tests/run-host.ps1` with fake `HAL_PCD` / GPIO / RCC):
   - Assert `usb_msc_device_start()` configures **only `GPIOA` `GPIO_PIN_11 | GPIO_PIN_12`** (`GPIO_PIN_9` `USART1_TX` and `GPIO_PIN_10` NEVER passed to `HAL_GPIO_Init`! `Review Focus #2`), sets `hpcd.Init.vbus_sensing_enable == DISABLE`, configures FIFOs (`0x80 + 0x40 + 0x80 == 0x140`), enables `OTG_FS_IRQn` at priority `6U`, invokes `notify` when `READ_10`/`WRITE_10` stages a disk op (never calling `sd_diskio` in ISR!), and `usb_msc_device_stop()` cleanly stops/deinits PCD and disables `OTG_FS_IRQn`.

- [ ] **Step 2: Run `usb-msc` and `usb-msc-device` host tests to verify RED**

Run: `& .\tests\run-host.ps1 -Suite Storage -Case usb-msc -Configuration Debug` and `& .\tests\run-host.ps1 -Suite Dma -Case usb-msc-device -Configuration Debug`
Expected: FAIL (files/symbols missing).

- [ ] **Step 3: Implement `middleware/usb_msc_bot.*` and `bsp/usb_msc_device.*` (+ `HAL_PCD` build wiring & `iar/stack_usage.suc`)**

Implement Spec §3.2 across `middleware/usb_msc_bot.*`, `bsp/usb_msc_device.*`, `bsp/stm32f7xx_it.*` (`OTG_FS_IRQHandler`), `config/stm32f7xx_hal_conf.h` (`HAL_PCD_MODULE_ENABLED`, `USE_HAL_PCD_REGISTER_CALLBACKS = 0U`), `iar/SY-RTOS-MP3Player.ewp` (`stm32f7xx_hal_pcd.c`, `stm32f7xx_hal_pcd_ex.c`, `stm32f7xx_ll_usb.c`, `usb_msc_bot.c`, `usb_msc_device.c`), and `iar/stack_usage.suc` (`OTG_FS_IRQHandler` interrupt root + `possible calls` for `usb_msc_device`'s `notify` callback once wired in Task 3 — initialize `possible calls` cleanly!).

- [ ] **Step 4: Run `Storage` & `Dma` (`Debug` & `Release`) and IAR build to verify GREEN**

Run:
- `& .\tests\run-host.ps1 -Suite Storage -Case usb-msc -Configuration Debug`
- `& .\tests\run-host.ps1 -Suite Dma -Case usb-msc-device -Configuration Debug`
- `& .\tests\run-host.ps1 -Suite Storage -Case usb-msc -Configuration Release`
- `& .\tests\run-host.ps1 -Suite Dma -Case usb-msc-device -Configuration Release`
- `& 'C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\iarbuild.exe' .\iar\SY-RTOS-MP3Player.ewp -make Debug -log warnings`
- `python .\tools\phase2_check.py stack-layout --msp 0x2000FF00 .\iar\Debug\List\SY-RTOS-MP3Player.map`
Expected: PASS (`0` errors, `0` warnings, `.sdram == 0x2FFD40`).

- [ ] **Step 5: Commit Task 2**

```powershell
git add middleware/usb_msc_bot.h middleware/usb_msc_bot.c bsp/usb_msc_device.h bsp/usb_msc_device.c bsp/stm32f7xx_it.h bsp/stm32f7xx_it.c config/stm32f7xx_hal_conf.h iar/SY-RTOS-MP3Player.ewp iar/stack_usage.suc tests/usb_msc_test.c tests/usb_msc_device_test.c tests/run-host.ps1
git commit -m "feat(usb): add USB 2.0 BOT/SCSI engine and PA9-safe OTG_FS HAL_PCD driver" -m "Co-authored-by: Copilot <223556219+Copilot@users.noreply.github.com>"
```

---

### Task 3: Single-Owner `PLAYER_COMMAND_USB_MSC` Session & Auto-Rescan in `app/player.*`

**Files:**
- Modify: `app/player.h`
- Modify: `app/player.c`
- Modify: `iar/stack_usage.suc`
- Modify: `tests/player_test.c`

**Interfaces:**
- Consumes: `sd_diskio_media_info`, `sd_diskio_read_blocks`, `sd_diskio_write_blocks` (Task 1); `UsbMscStatus`, `usb_msc_device_*` (Task 2).
- Produces (`app/player.h`):
  - Add `PLAYER_COMMAND_USB_MSC` to `PlayerCommand` (`value = 1` start, `value = 0` stop).
  - Add `UsbMscStatus usb_msc;` to `PlayerDiagnostics`.

- [ ] **Step 1: Write failing tests in `tests/player_test.c`**

Extend `tests/player_test.c` (stubbing `sd_diskio_media_info/read_blocks/write_blocks` and `usb_msc_device_*`):
1. Verify `player_request(PLAYER_COMMAND_USB_MSC, NULL, 1U)` returns `PLAYER_CONTROL_INVALID` while `PLAYER_PLAYING` / `PLAYER_PAUSED` (and `value > 1U` returns `PLAYER_CONTROL_INVALID`), and returns `PLAYER_CONTROL_BUSY` while `LIBRARY_SCANNING`.
2. Add `"usb-card-reader"` scenario (`Review Focus #2 & #5`):
   - While `PLAYER_STOPPED` (`library.count == 1` initially): call `player_request(PLAYER_COMMAND_USB_MSC, NULL, 1U)`.
   - Verify `track_unmount()` + `sd_diskio_reset()` + `usb_msc_device_start()` run in `player_reader_task`, `diagnostics.usb_msc.active == true`, and `player_request(PLAYER_COMMAND_PLAY, ...)` + `player_scan_library()` return `PLAYER_CONTROL_BUSY` while `usb_msc.active`!
   - Simulate one `USB_BOT_DISK_WRITE` (`2` sectors) and one `USB_BOT_DISK_READ` (`2` sectors) signaled via `UsbMscNotify`, verifying `sd_diskio_write_blocks` and `sd_diskio_read_blocks` execute inside `player_reader_task` and `usb_msc_device_complete_io(true)` is called!
   - Add a second track (`"added_over_usb.mp3"`) to the simulated SD directory, then call `player_request(PLAYER_COMMAND_USB_MSC, NULL, 0U)`: verify `usb_msc_device_stop()` + `sd_diskio_reset()` + automatic `library_scan()` + `playlist_scan()` run, `diagnostics.usb_msc.active == false`, `library.generation` increments, and `library.count == 2` without needing a separate `player_scan_library()` call!

- [ ] **Step 2: Run `player` host test to verify RED**

Run: `& .\tests\run-host.ps1 -Suite Player -Case player -Configuration Debug`
Expected: FAIL (`PLAYER_COMMAND_USB_MSC` / `usb_msc` missing).

- [ ] **Step 3: Implement `PLAYER_COMMAND_USB_MSC` in `app/player.h`, `app/player.c`, and `iar/stack_usage.suc`**

Implement Spec §3.3 cleanly in `app/player.h` and `app/player.c` (`EVENT_USB`), adding `possible calls` in `iar/stack_usage.suc` for `usb_notification [player.o]` called from `usb_msc_device.o`. Refresh `diagnostics.usb_msc` in `player_get_diagnostics()` when `usb_msc_active` so UI sees live `configured` / `ejected` / `read_sectors` / `write_sectors` counters without extra commands!

- [ ] **Step 4: Run `Player` (`Debug` & `Release`) and IAR build to verify GREEN**

Run:
- `& .\tests\run-host.ps1 -Suite Player -Configuration Debug`
- `& .\tests\run-host.ps1 -Suite Player -Configuration Release`
- `& 'C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\iarbuild.exe' .\iar\SY-RTOS-MP3Player.ewp -make Debug -log warnings`
- `python .\tools\phase2_check.py stack-layout --msp 0x2000FF00 .\iar\Debug\List\SY-RTOS-MP3Player.map`
Expected: PASS (`0` errors, `0` warnings, `.sdram == 0x2FFD40`).

- [ ] **Step 5: Commit Task 3**

```powershell
git add app/player.h app/player.c iar/stack_usage.suc tests/player_test.c
git commit -m "feat(player): add single-owner USB MSC card reader mode with auto-rescan on exit" -m "Co-authored-by: Copilot <223556219+Copilot@users.noreply.github.com>"
```

---

### Task 4: `PI11` Button Gestures, Screen Auto-Sleep, `Stats` Diagnostics View & `USB` Card Reader UI

**Files:**
- Modify: `middleware/persist_store.h`
- Modify: `middleware/persist_store.c`
- Modify: `app/player_ui.c`
- Modify: `tests/persist_store_test.c`
- Modify: `tests/player_ui_test.c`
- Modify: `README.md`
- Modify: `docs/phase-two-player.md`

**Interfaces:**
- Consumes: `board_user_button_pressed()`, `display_set_backlight()`, `display_backlight_enabled()` (Task 1); `PLAYER_COMMAND_USB_MSC`, `PlayerDiagnostics.usb_msc` (Task 3); `os_stack_count()`, `os_stack_usage()`, `board_msp_stack_usage()`, `control_bus_get_diagnostics()`, `console_get_diagnostics()`.
- Produces:
  - `middleware/persist_store.h`: add `uint8_t screen_timeout_mode;` (`0 = 60s`, `1 = 30s`, `2 = Off`) at `PersistRecord` byte `1961` (`reserved1[0]`, shrinking `reserved1` to `82` bytes; `sizeof(PersistRecord) == 2048U`, `PERSIST_VERSION == 1U`).

- [ ] **Step 1: Write failing tests in `tests/persist_store_test.c` and `tests/player_ui_test.c`**

1. `tests/persist_store_test.c`: verify `screen_timeout_mode` (`0..2`) round-trips, `> 2` is rejected by `record_valid()`, and zero-filled v1 records load as `0` (`60s`).
2. `tests/player_ui_test.c`:
   - **`PI11` Physical Button Gestures (`#10`):**
     - Simulate short press (`2` pressed steps + release + `7` idle steps > `280 ms` double-click window): verify toggles `Play -> Pause -> Resume`, even when screen backlight is OFF!
     - Simulate double press (`2` short presses separated by `2` steps `< 280 ms`): verify advances to `Next` track!
     - Simulate long press (`14` pressed steps `>= 600 ms`): verify toggles `display_backlight_enabled()` `true -> false` (and a second long press toggles `false -> true`) without triggering Play/Pause on release!
   - **Idle Auto-Sleep & Wake-on-Touch Consumption (`#10`, `Review Focus #1`):**
     - Open `"Stats"` from `Music library` header -> cycle `"Sleep: 60s"` -> `"Sleep: 30s"` (persisted to QSPI!), advance `> 30,000 ms` with no touch -> verify `display_backlight_enabled() == false`!
     - Place touch coordinates directly on `"Stop"` button while screen is asleep (`pressed = true`, advance, `pressed = false`, advance): verify `display_backlight_enabled() == true` AND **`player.state` is STILL `PLAYER_PLAYING` (`"Stop"` was NOT clicked by the wake touch!)**; then tap `"Stop"` a second time while awake -> now stops!
   - **On-Screen System Diagnostics (`#11`):**
     - Open `"Stats"`: verify live audio/timing labels (`refill`, `ring`), bus/storage summary (`QSPI`, `I2C`, `SD`), and all 6 stack watermark rows (`audio`, `reader`, `status`, `ui`, `idle`, `msp`) render cleanly within `480×272`, and `"Back"` returns to `Music library`.
   - **USB Card Reader UI (`#12`):**
     - Tap `"USB"` on `Music library` while stopped: verify `PLAYER_COMMAND_USB_MSC` (`1U`) is sent, `usb_view` displays capacity (`MiB`) and live `Read`/`Write` counters + `"Host Ejected"` state, and tapping `"Exit USB"` sends `PLAYER_COMMAND_USB_MSC` (`0U`) and returns cleanly to `Music library` once rescan finishes!

- [ ] **Step 2: Run `persist-store` and `player-ui` host tests to verify RED**

Run: `& .\tests\run-host.ps1 -Suite Storage -Case persist-store -Configuration Debug` and `& .\tests\run-host.ps1 -Suite Ui -Case player-ui -Configuration Debug`
Expected: FAIL (`screen_timeout_mode` / `"Stats"` / `"USB"` / `PI11` gestures missing).

- [ ] **Step 3: Implement `PI11` gestures, auto-sleep + wake-touch swallow, `Stats` view, and `USB` card reader UI (+ docs)**

Implement Spec §3.4 across `middleware/persist_store.*`, `app/player_ui.c`, `README.md`, and `docs/phase-two-player.md`. Ensure `Music library` header buttons (`All`, `Folders`, `Lists`, `Favs`, `Stats`, `USB`, `Now`) are completely disjoint inside `480×36`.

- [ ] **Step 4: Run full `All` (`Debug` & `Release`), 68-MP3 corpus, IAR `Debug` build, and `stack-layout` check**

Run:
- `& .\tests\run-host.ps1 -Suite All -Configuration Debug`
- `& .\tests\run-host.ps1 -Suite All -Configuration Release`
- Replay all 68 real MP3s in `C:\Users\cyang\Desktop\MP3` through `track-metadata.exe` + `player-ui.exe` (`cjk24.bin`)
- `& 'C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\iarbuild.exe' .\iar\SY-RTOS-MP3Player.ewp -make Debug -log warnings`
- `python .\tools\phase2_check.py stack-layout --msp 0x2000FF00 .\iar\Debug\List\SY-RTOS-MP3Player.map`
- `git diff --check`
Expected: PASS (`0` errors, `0` warnings, `.sdram == 0x2FFD40`, `stack-layout` PASS).

- [ ] **Step 5: Commit Task 4**

```powershell
git add middleware/persist_store.h middleware/persist_store.c app/player_ui.c tests/persist_store_test.c tests/player_ui_test.c README.md docs/phase-two-player.md
git commit -m "feat(ui): add PI11 button gestures, auto-sleep, Stats diagnostics view, and USB card reader UI" -m "Co-authored-by: Copilot <223556219+Copilot@users.noreply.github.com>"
```
