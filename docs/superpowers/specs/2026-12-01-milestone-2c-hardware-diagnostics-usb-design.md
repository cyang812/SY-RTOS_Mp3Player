# Milestone 2C — User Button (`PI11`), Screen Auto-Sleep, On-Screen Diagnostics & USB Card Reader Design

- **Date:** 2026-12-01
- **Branch:** `feat/milestone-2a-part2`
- **Parent Roadmap:** `docs/superpowers/specs/2026-11-28-roadmap-and-phase1-design.md` (§3 Milestone 2C, items `#10–#12`)
- **Target:** STM32F746G-DISCO (`480×272` RGB565 LTDC, `SY-RTOS`, LVGL 9, `FPU = None`, zero C heap, `_FS_READONLY = 1`)

---

## 1. Intent & Scope

Milestone 2C completes all remaining Phase 2 roadmap items (`#10–#12`):
1. **#10 Physical User Button (`PI11`) & Screen Auto-Dim / Sleep (`PK3`):**
   - Eyes-free tactile playback & display control via the blue onboard User push-button (`PI11`: short press = `Play/Pause/Resume`, double press = `Next`, long press = `Screen On/Off`).
   - Configurable idle touch timeout (`60 s` default, `30 s`, or `Off`, persisted in `PersistRecord`) turning off LCD backlight (`GPIOK PIN 3`) during long listening sessions while waking instantly on touch (consuming the wake touch until finger release so waking never triggers an unintended button click or seek).
2. **#11 On-Screen System Diagnostics / Health View (`Stats`):**
   - Live `4 Hz` on-screen telemetry view displaying codec/DMA/ring/refill timing (`µs`), fault & bus health (`SDMMC1`, `QSPI`, `I2C3`, `USART1`), and all 6 runtime stack watermarks (`audio`, `reader`, `status`, `ui`, `idle`, `msp`) directly on the LCD without requiring a serial cable.
3. **#12 USB Card Reader Mode — Device MSC on `CN13` (`USB_OTG_FS`):**
   - Exposes the onboard microSD card to a host PC as a standard high-compatibility USB 2.0 Mass Storage Device (`BOT` + Transparent SCSI `0x08/0x06/0x50`) when playback is stopped, allowing drag-and-drop MP3/WAV/playlist management without removing the microSD card while keeping FatFs strictly read-only (`_FS_READONLY = 1`) during player operation and preserving `PA9` (`USART1_TX` ST-LINK VCP) live throughout.

---

## 2. Hardware, Pin & RTOS Constraints

- **No FPU (`--fpu=None`), zero C heap, zero `.sdram` growth (`0x2FFD40 / 0x300000`), zero extra RTOS tasks:**
  - All new state resides in `RAM_region` (`SRAM1` + `60 KiB` `DTCM`); SDMMC DMA transfers reuse `sd_diskio`'s existing `4,096 B` `.dma` `bounce` buffer in `SRAM2` (`0x2004E400`).
- **Pin & Peripheral Non-Interference:**
  - **`PI11` (`KEY_BUTTON_PIN`):** Active-HIGH (`GPIO_MODE_INPUT, GPIO_NOPULL`, external pull-down on MB1191). Note `GPIOI` clock is already enabled in `board_init()`.
  - **`PK3` (`LCD_BL_CTRL`):** Active-HIGH push-pull output (`GPIO_PIN_SET` = backlight ON, `GPIO_PIN_RESET` = backlight OFF). LTDC scanout and FT5336 touch polling remain active so wake-on-touch is instantaneous (`0 ms` re-init).
  - **`CN13` (`USB_OTG_FS`) vs `PA9` (`USART1_TX`):** On STM32F746G-DISCO, `PA9` is wired to ST-LINK `VCP_TX` (`USART1_TX`). `usb_msc_device` configures **only `PA11` (`OTG_FS_DM`) and `PA12` (`OTG_FS_DP`)** as `GPIO_AF10_OTG_FS`, sets `hpcd.Init.vbus_sensing_enable = DISABLE` (forcing B-session valid via `GOTGCTL_BVALOEN | GOTGCTL_BVALOVAL`), and leaves `PA9`/`PA10` untouched so `115200 8N1` UART diagnostics continue uninterrupted!
  - **`48 MHz` USB Clock:** `board_init()` already configures `HSE = 25 MHz, PLLM = 25, PLLN = 432, PLLQ = 9` -> exact `48.000 MHz` `PLL48CLK` (`RCC_CLK48SOURCE_PLL`).
- **NVIC Priority & `iar/stack_usage.suc` Discipline:**
  - `DMA2_Stream6_IRQn` (SDMMC1 TX DMA) at priority `5U` (matching `DMA2_Stream3_IRQn` and `SDMMC1_IRQn`).
  - `OTG_FS_IRQn` at priority `6U` (below `SAI2` `4U` and `SDMMC1` `5U`), with `USE_HAL_PCD_REGISTER_CALLBACKS = 0U` so `HAL_PCD` uses direct `__weak` callbacks (`0` indirect function pointers).
  - `iar/stack_usage.suc` adds `SD_DMATransmitCplt [stm32f7xx_hal_sd.o]` to `possible calls HAL_DMA_IRQHandler` and `DMA2_Stream6_IRQHandler, OTG_FS_IRQHandler` to `call graph root [interrupt]`.
- **Single-Owner Storage Invariant:**
  - `player_reader_task` remains the sole caller of FatFs AND `sd_diskio_*` block I/O. `OTG_FS_IRQHandler` never touches `SDMMC1`; it stages `64 B` USB packets in a `4,096 B` (`8`-sector) RAM buffer and signals `player_reader_task` (`EVENT_USB`) to perform `sd_diskio_read_blocks()` / `sd_diskio_write_blocks()` in task context.

---

## 3. Component Design

### 3.1 Board Button, Backlight & Raw SDMMC Block Write (`bsp/board.*`, `bsp/display.*`, `bsp/sd_diskio.*`)

- **`bsp/board.h` / `bsp/board.c`:**
  - Configure `GPIOI, GPIO_PIN_11` (`GPIO_MODE_INPUT, GPIO_NOPULL`) in `board_init()`.
  - `bool board_user_button_pressed(void);` returns `HAL_GPIO_ReadPin(GPIOI, GPIO_PIN_11) == GPIO_PIN_SET`.
- **`bsp/display.h` / `bsp/display.c`:**
  - `void display_set_backlight(bool on);` writes `HAL_GPIO_WritePin(GPIOK, GPIO_PIN_3, on ? GPIO_PIN_SET : GPIO_PIN_RESET)` when `ready` and updates `backlight_on`.
  - `bool display_backlight_enabled(void);` returns `backlight_on` (`true` after `display_init()`).
- **`bsp/sd_diskio.h` / `bsp/sd_diskio.c`:**
  - Keep FatFs `disk_write()` returning `RES_WRPRT` unconditionally so FatFs can never mutate the card.
  - Add raw block APIs for `player_reader_task`'s USB MSC loop:
    - `bool sd_diskio_media_info(uint32_t *block_count, uint16_t *block_bytes);`
    - `bool sd_diskio_read_blocks(uint32_t lba, uint32_t count, uint8_t *dst);`
    - `bool sd_diskio_write_blocks(uint32_t lba, uint32_t count, const uint8_t *src);`
    - `void sd_diskio_tx_dma_irq(void);` (`DMA2_Stream6_IRQHandler` in `bsp/stm32f7xx_it.c`) + `HAL_SD_TxCpltCallback()` completing `completion` semaphore, followed by polling `HAL_SD_GetCardState(&card) == HAL_SD_CARD_TRANSFER` (`1 ms` sleep slices up to `3,000 ms` write timeout).

### 3.2 Pure USB Enumeration + BOT/SCSI Engine & `OTG_FS` PCD Driver (`middleware/usb_msc_bot.*`, `bsp/usb_msc_device.*`)

- **`middleware/usb_msc_bot.h` / `middleware/usb_msc_bot.c` (100% HAL-free, host-testable):**
  - Handles USB 2.0 Standard Setup packets (`GET_DESCRIPTOR` Device/Config/Strings/DeviceQualifier-STALL, `SET_ADDRESS`, `SET_CONFIGURATION`, `GET_CONFIGURATION`, `GET_STATUS`, `SET_INTERFACE`, `GET_INTERFACE`, `CLEAR_FEATURE(ENDPOINT_HALT)`) and MSC Class requests (`GET_MAX_LUN = 0xFE` -> `0x00`, `BOT_MASS_STORAGE_RESET = 0xFF`).
  - Enforces USB MSC BOT specification (`CBW` `31 B` `'USBC'` -> Data-In / Data-Out / None -> `CSW` `13 B` `'USBS'`), including `dCBWDataTransferLength == 0` vs SCSI length mismatch (`CSW_PHASE_ERROR = 2`, wedging Bulk IN/OUT until `BOT_MASS_STORAGE_RESET`!).
  - Implements Transparent SCSI commands: `TEST_UNIT_READY (0x00)`, `REQUEST_SENSE (0x03)`, `INQUIRY (0x12)` (standard + `EVPD` `0x00`/`0x80`), `MODE_SENSE_6 (0x1A)`, `MODE_SENSE_10 (0x5A)`, `START_STOP_UNIT (0x1B)` (tracking host `LoEj` eject), `PREVENT_ALLOW_MEDIUM_REMOVAL (0x1E)`, `READ_FORMAT_CAPACITIES (0x23)`, `READ_CAPACITY_10 (0x25)`, `READ_10 (0x28)`, `WRITE_10 (0x2A)`, `VERIFY_10 (0x2F)`, and `SYNCHRONIZE_CACHE_10 (0x35)`. Unsupported opcodes set Sense `ILLEGAL_REQUEST / INVALID_COMMAND_OPERATION_CODE` (`05/20/00`) and fail cleanly with `CSW_CMD_FAILED` (`1`).
  - Stages multi-sector `READ_10` / `WRITE_10` in chunks of up to `USB_MSC_BUF_SECTORS = 8` (`4,096 B`), emitting explicit `USB_BOT_DISK_READ` / `USB_BOT_DISK_WRITE` work requests for `player_reader_task` to execute and complete via `usb_bot_complete_disk_io(&bot, ok)`.
- **`bsp/usb_msc_device.h` / `bsp/usb_msc_device.c`:**
  - Configures `RCC_PERIPHCLK_CLK48` (`RCC_CLK48SOURCE_PLL`), `PA11`/`PA12` (`GPIO_AF10_OTG_FS`), `__HAL_RCC_USB_OTG_FS_CLK_ENABLE()`, `PCD_HandleTypeDef` (`dev_endpoints = 4`, `speed = PCD_SPEED_FULL`, `phy_itface = PCD_PHY_EMBEDDED`, `vbus_sensing_enable = DISABLE`), FIFO sizes (`RX = 0x80`, `TX0 = 0x40`, `TX1 = 0x80` = `320` words), and `OTG_FS_IRQn` (`priority 6U`).
  - Bridges `HAL_PCD_*Callback` events to `UsbBotContext`, signaling `player_reader_task` via `UsbMscNotify` (`os_event_set_from_isr`) whenever `usb_bot_has_pending_disk_io()` becomes true.
  - `usb_msc_device_stop()` calls `HAL_PCD_Stop()`, disables `OTG_FS_IRQn`, calls `HAL_PCD_DeInit()`, and clocks down `__HAL_RCC_USB_OTG_FS_CLK_DISABLE()`.

### 3.3 `PLAYER_COMMAND_USB_MSC` Lifecycle in `app/player.*`

- Extends `PlayerCommand` with `PLAYER_COMMAND_USB_MSC` (`value = 1` start card reader, `value = 0` stop card reader):
  - `value = 1` is accepted only when `diagnostics.state == PLAYER_STOPPED || diagnostics.state == PLAYER_ERROR` and `library_snapshot.status != LIBRARY_SCANNING`. While `usb_msc.active == true`, `PLAYER_COMMAND_PLAY` and `player_scan_library()` return `PLAYER_CONTROL_BUSY`.
  - `player_reader_task` unmounts FatFs (`track_unmount()`), resets SDMMC (`sd_diskio_reset()`), queries `sd_diskio_media_info()`, starts `usb_msc_device_start()`, services `READ_10`/`WRITE_10` block transfers on `EVENT_USB`, and when `PLAYER_COMMAND_USB_MSC` (`0`) arrives: stops USB (`usb_msc_device_stop()`), resets SDMMC (`sd_diskio_reset()`), and **immediately executes a full `library_scan()` + `playlist_scan()`** (incrementing `library_snapshot.generation`) so newly dragged-and-dropped songs/playlists appear automatically!

### 3.4 UI Layout: `PI11` Gestures, Auto-Sleep, `Stats` View & `USB` Card Reader View (`app/player_ui.c`)

- **`PersistRecord` (`middleware/persist_store.*`, `2048 B`, `PERSIST_VERSION = 1U`):**
  - Uses `reserved1[0]` (`offset 1961`) for `screen_timeout_sec` (`0` = default `60 s` for backward compatibility with zero-filled records! Encoding: `0 -> 60 s`, `1 -> 30 s`, `2 -> Off`, shrinking `reserved1` from `83` to `82` bytes).
- **`Music library` Root Header (`y = 0..35`, `480 px`):**
  - `tab_all` (`"All"`, `(8, 2)`, `54×30`)
  - `tab_folders` (`"Folders"`, `(66, 2)`, `78×30`)
  - `tab_playlists` (`"Lists"`, `(148, 2)`, `62×30`)
  - `tab_favs` (`"Favs"`, `(214, 2)`, `62×30`)
  - `stats_button` (`"Stats"`, `(280, 2)`, `62×30`)
  - `usb_button` (`"USB"`, `(346, 2)`, `54×30`, enabled when stopped/error & not scanning)
  - `navigation` (`"Now"`, `(404, 2)`, `68×30`)
- **`stats_view` (`480×236` at `y = 36..271`):**
  - Header switches to `screen_title` (`"System stats"`), `"Sleep: 60s"` (`(198, 2, 96×30)` cycling `60s -> 30s -> Off`), `"Off"` (`(298, 2, 72×30)` `"Screen off"` instant backlight off), and `"Back"` (`(380, 2, 92×30)` returning to `Music library`).
  - Body displays 2 telemetry summary labels (`Audio/Codec/Ring/Refill µs` and `SD/QSPI/I2C/UART/Fault`) + 6 stack watermark rows (`audio`, `reader`, `status`, `ui`, `idle`, `msp` with `used/total` bytes and `lv_bar` usage meters), refreshed every `250 ms`.
- **`usb_view` (`480×236` at `y = 36..271`):**
  - Header shows `screen_title` (`"USB card reader"`) and `"Exit USB"` (`(364, 2, 108×30)`).
  - Body shows live connection banner (`"Waiting for USB host on CN13..."` / `"Connected to PC — Ready"` / `"Host Ejected — Safe to Unplug"` / `"No microSD card detected"`), card capacity (`MiB`), live `Read: X KB | Write: Y KB | Err: Z` counters, and a large centered `"Exit USB & Rescan"` button (`(130, 178, 220×40)`).
