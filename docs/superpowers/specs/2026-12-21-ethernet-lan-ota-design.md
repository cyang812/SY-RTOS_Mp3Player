# Phase 1 Design: STM32F746G-Discovery Ethernet, Web Remote & SBSFU LAN OTA

**Date:** 2026-12-21  
**Branch:** `feat/ethernet-lan-ota`  
**Scope:** Phase 1 of the 4-phase LAN roadmap (Ethernet foundation + mDNS + Web Remote & Live Diagnostics + SBSFU LAN OTA).  
**Follow-on phases (out of scope here, hooks reserved):**
- Phase 2: LAN Remote Console (`uart_cmd` + telemetry mirror) & SNTP Auto-Time / Hardware `RTC` Clock + Music Alarm
- Phase 3: LAN Audio Receiver (Network DAC — 100 Mbps UDP PCM streaming through WM8994 EQ + spectrum/VU)
- Phase 4: Browser SD Card Uploader (FatFs write while stopped + auto-rescan)

---

## 1. Intent & Why

The board recently enabled genuine ST X-CUBE-SBSFU 2.9.0 signed firmware updates over UART Ymodem (commit `4716586`), and the user wants to push the STM32F746G-Discovery hardware further by activating its unused **10/100 Mbps Ethernet (`LAN8742A` RMII, `CN9`)**.

Phase 1 delivers immediate, high-value network capabilities while directly exercising the SBSFU chain:
1. Build a lean, zero-heap Ethernet foundation ready to host Phases 2–4 without exhausting Flash or SRAM.
2. Enable **LAN OTA** (`POST /api/ota` & browser upload) that stages signed `.sfb` images into QSPI `SLOT_DWL_1` + `sbsfu_receipt` and reboots into the unmodified SBSFU bootloader for cryptographic ECDSA-P256 + SHA-256 verification and anti-downgrade enforcement.
3. Provide a self-contained **Web Remote Control & Live Diagnostics Dashboard** reachable at `http://mp3player.local/` and `http://<ip>/` from any phone or PC on the user's LAN.
4. Exercise **both** SBSFU update channels back-to-back on hardware: deploy Phase 1 (`v1.2.0-sec3`) via UART Ymodem, then deploy a follow-on signed build (`v1.2.1-sec3`) over 100 Mbps LAN OTA, plus verify live SBSFU rejection of an invalid/downgraded `.sfb`.

---

## 2. Goals, Non-Goals & Anti-Goals

### Goals
- Bring up `LAN8742A` 10/100 Mbps RMII Ethernet (`CN9`) with link hot-plug/unplug resilience (unplugged cable at boot never stalls startup or audio).
- Obtain an IPv4 address automatically via **DHCP** on the user's LAN, falling back cleanly to RFC 3927 link-local (`169.254.x.y`) if no DHCP server responds while retrying DHCP periodically.
- Support **ARP**, **ICMP Ping**, **UDP** (extensible port dispatcher for Phases 2–3), **mDNS** (`mp3player.local`), and a static-pool **TCP + HTTP/1.1** server.
- Serve a self-contained, gzip-compressed single-page **Web UI** (zero external CDN dependencies) for playback control, library browsing, EQ/route/volume/favorite management, live `Stats` diagnostics, and `.sfb` firmware upload.
- Stage signed `.sfb` images via **LAN OTA** (`POST /api/ota` + Web UI drag-and-drop, compatible with `curl --data-binary`) into QSPI `SLOT_DWL_1` (`0x00800000..0x008C0FFF`) and `sbsfu_receipt` (`0x009FD000`) with **zero bootloader changes**.
- Surface LAN link/IP status on the board's `Stats` screen, Library header, and UART (`net` command + `[net]` status line).
- Achieve 100% host unit-test coverage of the protocol stack, HTTP router, and LAN OTA state machine under MSVC `/W4 /WX` (`-Suite Net`).

### Non-Goals (Deferred to Phases 2–4)
- TLS/HTTPS or Internet-facing authentication (LAN-only home/lab use; cryptographic firmware authenticity is enforced by SBSFU ECDSA-P256).
- LAN remote console, SNTP/RTC clock, UDP PCM audio streaming, or FatFs SD card file uploads (Phases 2–4).
- Modifying the SBSFU bootloader (`boot/`) or `SECoreBin`, or modifying external submodules (`third_party/sy-rtos`, `third_party/stm32cubef7`, `third_party/lvgl`).

### Anti-Goals (Failure Modes Even If Features "Work")
- **Any audio underrun, deadline miss, or I2C/SD regression** caused by Ethernet IRQs, HTTP traffic, or link polling during FLAC/MP3/M4A/APE playback.
- **Any QSPI XIP fault** caused by erasing/writing QSPI `SLOT_DWL_1` while LVGL renders CJK24 glyphs from `0x90000000`.
- **Any application write to forbidden QSPI partitions**: CJK24 fonts (`0x00000000..0x007FFFFF`), SBSFU anti-downgrade floor (`0x009FE000..0x009FFFFF`), or settings journal (`0x00FFE000..0x00FFFFFF`) via the OTA path.
- **Any dynamic C heap usage** (`malloc`/`free` in libc) or violation of `.sdram` `>= 100 KiB` headroom, `--fpu=None`, or `CCDiagWarnAreErr=1`.
- **Bricking or corrupting the active slot** if a LAN OTA upload drops mid-stream, sends garbage, or uploads a downgraded/tampered `.sfb`.

---

## 3. Hardware & System Constraints

### Measured Resource Baseline (from `v1.1.1-sec2` Secure Map)
| Resource | Total / Limit | Current Used | Free Before Phase 1 | Phase 1 Budget |
| --- | --- | --- | --- | --- |
| Internal Flash (Secure Active Slot `0x08040400..0x080FFFFF`) | 767 KiB | 629.0 KiB | **~152.7 KiB** | **~28–36 KiB** (leaves `>115 KiB` for Phases 2–4) |
| Internal SRAM1 (`0x20010000..0x2004BFFF`) | 240 KiB | 225.6 KiB | **~14.4 KiB** | Recover **23.2 KiB** by moving `boot_vinyl_pixels` to transient `LV_MEM` → **37.6 KiB** free; Phase 1 uses **~18–20 KiB** (leaves `~18 KiB` free) |
| Uncached `.dma` SRAM2 (`0x2004C000..0x2004FFFF`) | 16 KiB | 13.0 KiB | **3.0 KiB** | **320 B** (4 RX + 4 TX `ETH_DMADescTypeDef`, 40 B each in CubeF7) |
| External `.sdram` (`0xC04C0000..0xC07FFFFF`) | 3,328 KiB | 3,203.3 KiB | **124.7 KiB** (`>= 100 KiB` gate) | **0 B** added |
| `LV_MEM` (`0xC0080000..0xC04BFFFF`) | 4,352 KiB | Transient | 4,352 KiB outside art decode | Transient 23.2 KiB during `SCREEN_BOOT` only; freed immediately when leaving boot splash (before any PNG decode) |

### Pinout & IRQ Verification (STM32F746G-Discovery `MB1191`)
- **ETH RMII (`LAN8742A`, PHY address `0`, `GPIO_AF11_ETH`):**
  - `PA1` (`RMII_REF_CLK`), `PA2` (`RMII_MDIO`), `PA7` (`RMII_CRS_DV`)
  - `PC1` (`RMII_MDC`), `PC4` (`RMII_RXD0`), `PC5` (`RMII_RXD1`)
  - `PG11` (`RMII_TX_EN`), `PG13` (`RMII_TXD0`), `PG14` (`RMII_TXD1`)
  - Verified zero pin conflicts with LTDC (`PE4, PG12, PI9/10/12/14/15, PJ*, PK*`), QSPI (`PB2/6, PD11..13, PE2`), SDMMC1 (`PC8..13, PD2`), SAI2 (`PI4..7`), I2C3 (`PH7/8`), USART1 (`PA9, PB7`), USB FS (`PA11/12`).
- **NVIC Priority Hierarchy (Preserved):**
  - `4`: Audio SAI2 / DMA2_Stream4 (highest audio real-time priority)
  - `5`: SDMMC1 / DMA2_Stream3/6
  - `6`: I2C3, USART1, USB OTG FS, **`ETH_IRQn`** (new)
  - `7`: LTDC / DMA2D
- **RTOS Task Model (Preserved, `third_party/sy-rtos` untouched):**
  - `audio` (prio 0) > `reader` (prio 1) > **`status` (prio 2, hosts UART + Ethernet + HTTP + LAN OTA)** > `ui` (prio 3) > `idle`.
  - No new RTOS task is created; `status_report_task` already has a 16 KiB stack (`used` stays well below 8 KiB).

---

## 4. Approaches Considered

| Approach | Summary | Flash / RAM | Pros | Cons |
| --- | --- | --- | --- | --- |
| **A (Selected): Custom Zero-Heap C11 Micro-Stack (`middleware/net/`)** | `bsp/eth_net.c` over CubeF7 `HAL_ETH` + hardware-independent ARP/IPv4/ICMP/UDP/DHCP/mDNS/TCP/HTTP/OTA in C11 | **~28–36 KiB Flash**, **~18–20 KiB RAM**, 0 heap | Matches `usb_msc_bot.c` architecture; 100% host-testable under MSVC `/W4 /WX`; direct TCP `RCV.WND` flow-control over QSPI OTA writes; leaves `>115 KiB` Flash for Phases 2–4 | Requires disciplined implementation & testing of TCP retransmit, dup-ACK, browser parallel sockets, and FIN/RST edge cases |
| **B: Ported lwIP (`NO_SYS=1`, static `memp`)** | Import upstream lwIP raw API in `third_party/lwip/` | ~55–75 KiB Flash, ~20–30 KiB RAM | Full RFC-compliant TCP (window scaling, SACK, OOO reassembly) | Consumes half of remaining Flash; strains SRAM1; heavy third-party integration and slower host-test loop |
| **C: Embedded single-file stack (e.g., Mongoose)** | Bundled TCP/IP + HTTP + STM32F7 driver | ~50–65 KiB Flash | Fast HTTP hookup | Relies on `malloc`/`free` (violates zero-heap invariant) and GPLv2 licensing |

**Decision:** Approach A was chosen by the user to preserve zero-heap predictability, full host testability, and generous Flash/RAM headroom for Phases 2–4.

---

## 5. Architecture & Module Design

```text
[LAN / Browser / curl]
         | (10/100M RMII, CN9)
         v
+--------------------------------------------------------+
| bsp/eth_net.c  (HAL_ETH + LAN8742A PHY + D-Cache sync) |
|   .dma: 4 RX + 4 TX descriptors (320 B)                |
|   SRAM1 (32B-aligned): 4 RX + 2 TX frames (9,216 B)    |
+---------------------------+----------------------------+
                            | frame poll + ETH_IRQn wakeup
                            v
+--------------------------------------------------------+
| middleware/net/ (Pure C11, zero heap, MSVC host-tested)|
|  net_core.c : Eth II, ARP(8), IPv4, ICMP Ping, UDP mux |
|  net_dhcp.c : DHCP client + 169.254.x.y fallback       |
|  net_mdns.c : UDP 5353 responder ("mp3player.local")   |
|  net_tcp.c  : 4 static sockets, RCV.WND back-pressure  |
|  net_http.c : HTTP/1.1 parser, REST router, gzip SPA   |
|  net_ota.c  : SFU1 pre-check, QSPI staging, receipt    |
+---------------------------+----------------------------+
                            | runs in status_report_task (prio 2)
        +-------------------+--------------------+
        v                                        v
[app/net_service.c]                     [bsp/display.c QSPI OTA API]
  - Bridges REST <-> player_request()     - Bounded ONLY to SLOT_DWL_1
  - Bridges UI-owned ops (next/prev/        (0x00800000..0x008C0FFF) &
    mode/fav) -> player_ui_task queue       receipt (0x009FD000..0x009FDFFF)
  - Exposes NetDiagnostics to UI & UART   - Mutex-guarded + requires UI OTA quiesce
```

### 5.1 Hardware Ethernet Driver (`bsp/eth_net.h`, `bsp/eth_net.c`)
- **HAL configuration:** Enable `HAL_ETH_MODULE_ENABLED` in `config/stm32f7xx_hal_conf.h` and add `stm32f7xx_hal_eth.c` to `iar/SY-RTOS-MP3Player.ewp` (`HAL` group, both `Debug` and `Secure` configs).
- **MAC address:** Locally administered, unicast, deterministic per MCU from STM32F7 96-bit UID (`0x1FF0F420`): `02:53:59:<b0>:<b1>:<b2>` (24-bit FNV-1a hash of the 12 UID bytes).
- **DMA & D-Cache coherence:**
  - `ETH_DMADescTypeDef rx_desc[4]` and `tx_desc[4]` placed in `.dma` (`0x2004C000..0x2004FFFF`, non-cacheable SRAM2, 320 B total).
  - `uint8_t rx_buf[4][1536]` and `uint8_t tx_buf[2][1536]` placed in SRAM1 with 32-byte alignment (`#pragma data_alignment = 32`).
  - Before `HAL_ETH_Transmit()`, call `SCB_CleanDCache_by_Addr()` on the 32-byte aligned TX buffer.
  - Before handing a freshly received RX buffer to `net_core`, call `SCB_InvalidateDCache_by_Addr()` on the 32-byte aligned RX buffer.
- **Multicast RX for mDNS (`224.0.0.251` -> MAC `01:00:5E:00:00:FB`):** Configure `ETH_MACFilterConfigTypeDef` with `PassAllMulticast = ENABLE` (or multicast hash filter matching `01:00:5E:00:00:FB`; `PassAllMulticast` is simplest and safe on a home LAN since `net_core` immediately drops non-matching destination IPs/ports).
- **PHY link management (`LAN8742A`):**
  - Poll PHY Basic Status Register (`BSR = 0x01`) + Special Control/Status Register (`SCSR = 0x1F`) every 500 ms (non-blocking, bounded MDIO timeout).
  - On link-down -> link-up transition: configure MAC speed (`10M`/`100M`) and duplex (`Full`/`Half`) from PHY auto-negotiation, start MAC/DMA, and notify `net_core` to trigger DHCP + gratuitous ARP.
  - On link-up -> link-down transition: stop MAC/DMA cleanly and notify `net_core` (closing active TCP sessions and resetting DHCP lease state).
  - Boot initialization (`eth_net_init()`) must succeed even with no cable plugged in; only a dead PHY MDIO failure sets a non-fatal `eth_fault` diagnostic so MP3 playback is never blocked.
- **Event-driven wakeup (`status_report_task`):**
  - `ETH_IRQHandler()` (`bsp/stm32f7xx_it.c`) calls `eth_net_irq()`, which runs `HAL_ETH_IRQHandler()` and signals a shared `OsEvent` bit (`STATUS_EVT_ETH_RX`) via `os_event_set_from_isr()`.
  - `console.c` gains an optional RX wakeup callback (or signals `STATUS_EVT_UART_RX` on the same event), replacing `console_wait_rx()`'s single-source wait in `status_report_task` so **both** UART RX and ETH RX wake `status_report_task` in `< 1 ms`, with a 10–25 ms periodic tick while Ethernet link is up (and 1000 ms telemetry cadence preserved).

### 5.2 Zero-Heap Network Stack (`middleware/net/`)
All modules under `middleware/net/` depend only on C11 headers and injected IO callbacks (no HAL/RTOS includes) so they compile identically under IAR EWARM (`--fpu=None`, `CCDiagWarnAreErr=1`) and MSVC (`/W4 /WX`).

- **`net_core.h/.c`:**
  - Ethernet II frame parser/builder, IPv4 checksums, 8-entry LRU ARP table (with 60 s expiry and 1-frame pending-ARP TX queue so first SYN/UDP packets aren't lost on cold ARP).
  - ICMP Echo Request -> Echo Reply (up to 1472 B payload).
  - UDP port dispatcher supporting up to 6 registered handlers (`68` DHCP, `5353` mDNS, plus 4 open slots reserved for Phase 2 SNTP/Console and Phase 3 UDP Audio).
- **`net_dhcp.h/.c`:**
  - RFC 2131 state machine (`IDLE -> SELECTING -> REQUESTING -> BOUND -> RENEWING -> REBINDING`) with random-ish XID seeded from UID + `os_time_ms()`.
  - Parses subnet mask (opt 1), router (opt 3), lease time (opt 51), server ID (opt 54), message type (opt 53).
  - Fallback: if no DHCP Offer after 3 retries (~9 s), probes and claims RFC 3927 link-local `169.254.<uid_b0>.<uid_b1>` (clamped to `1..254`) while retrying DHCP Discover every 30 s in the background.
- **`net_mdns.h/.c`:**
  - Listens on UDP port `5353` (`224.0.0.251`).
  - Responds with A-record (`TTL = 120 s`, cache-flush bit set) to QTYPE `A` (`1`) or `ANY` (`255`) queries for `mp3player.local` (case-insensitive DNS label match).
  - Sends 2 unsolicited announcement packets (1 s apart) whenever a new IPv4 address is bound.
- **`net_tcp.h/.c`:**
  - Static pool of `NET_TCP_MAX_CONNS = 4` connections on listening port `80`.
  - State machine: `CLOSED`, `SYN_RCVD`, `ESTABLISHED`, `FIN_WAIT_1`, `FIN_WAIT_2`, `CLOSE_WAIT`, `LAST_ACK`, `TIME_WAIT` (short 2 s reuse).
  - **In-order RX with dynamic window:** Accepts only `seq == rcv_nxt`; out-of-order segments are discarded and trigger an immediate duplicate ACK so the sender retransmits cleanly. Advertised `RCV.WND` queries the application handler (`http_conn_rx_window()`): `4096 B` during normal HTTP/OTA streaming, and **`0 B` (zero-window pause)** whenever a 4 KiB QSPI erase/program operation is pending, followed by an explicit window-update ACK once QSPI finishes.
  - **Single-flight TX per socket:** Each connection holds a compact TX state (`snd_nxt`, `snd_una`, current unacked segment buffer or reproducible generator offset for static assets like the gzipped Web UI) with 250 ms base RTO, exponential backoff up to 4 s, and max 5 retries before `RST`.
  - Idle timeout: `15 s` for normal HTTP sockets, `30 s` during active OTA upload.
- **`net_http.h/.c`:**
  - Parses request line (`METHOD`, `PATH`, `QUERY`), `Content-Length`, `Expect: 100-continue`, and `Connection` headers incrementally across TCP segments (header cap `1024 B`; returns `431` if exceeded).
  - Immediately replies `HTTP/1.1 100 Continue\r\n\r\n` when `Expect: 100-continue` is present on a valid `POST /api/ota` (critical for standard `curl --data-binary`).
  - Streams response headers + body in `<= 1400 B` chunks directly into `net_tcp` without allocating full-page RAM buffers.
  - Endpoints:
    - `GET /` — gzip-compressed SPA HTML/CSS/JS (`net_webui_asset.h`, generated from a readable source `tools/net/webui.html` by a small Python asset script `tools/net/pack_webui.py` so the UI stays maintainable!).
    - `GET /api/status` — JSON player + track + network state.
    - `GET /api/tracks` — paginated track listing (`fmt`, `fav`, `q`, `off`, `lim <= 32`).
    - `GET /api/stats` — JSON diagnostics mirror of `Stats` (`audio`, `sd`, `qspi`, `i2c`, `uart`, `gfx`, `stacks`, `eth`).
    - `POST /api/control` — compact JSON body (`{"cmd":"play","index":3,"ms":0}`, `pause`, `resume`, `stop`, `next`, `prev`, `seek`, `volume`, `mute`, `eq`, `eq_band`, `balance`, `route`, `mode`, `favorite`, `screen`, `rescan`).
    - `POST /api/ota` — raw binary `.sfb` body (`Content-Length` required).
    - `GET /api/ota/status` — JSON OTA state (`idle|staging|rebooting|error`, `received`, `total`, `reason`).

### 5.3 SBSFU LAN OTA Staging & QSPI XIP Safety (`middleware/net/net_ota.h/.c` + `bsp/display.c`)

#### Strict QSPI Partition Boundary Enforcement
Add three dedicated APIs in `bsp/display.h/.c` alongside the existing journal-only APIs:
- `display_qspi_ota_read(uint32_t offset, uint8_t *data, size_t bytes)`
- `display_qspi_ota_erase_4k(uint32_t offset)`
- `display_qspi_ota_write(uint32_t offset, const uint8_t *data, size_t bytes)`

These APIs enforce `qspi_ota_span_valid(offset, bytes)`:
- Allowed ONLY inside:
  1. `0x00800000 .. 0x008C0FFF` (`SLOT_DWL_1` 768 KiB + 4 KiB native trailer)
  2. `0x009FD000 .. 0x009FDFFF` (`sbsfu_receipt` 4 KiB)
- Explicitly rejected everywhere else — including `0x00000000..0x007FFFFF` (CJK24 fonts), `0x009FE000..0x009FFFFF` (`sbsfu_version` anti-downgrade floor), and `0x00FFE000..0x00FFFFFF` (settings journal).
- Both `display_qspi_*` (settings journal) and `display_qspi_ota_*` acquire an internal `OsMutex` (`qspi_mutex`). Furthermore, `display_qspi_ota_erase_4k` and `display_qspi_ota_write` require `display_qspi_ota_quiesced()` to be `true` (fail-closed guard against accidental concurrent XIP font access).

#### UI Quiesce Handshake (Eliminating QSPI XIP Concurrency)
1. When `POST /api/ota` receives a valid `Content-Length` (`1034 .. 786432`) and validates the first `1024 B` in RAM:
   - Check structural `SFU1` header fields identically to [sbsfu_update.c](file:///d:/repos/SY-RTOS_Mp3Player/boot/sbsfu_update.c) (`magic == "SFU1"`, `ProtocolVersion == 1`, `FwVersion >= 1`, `10 <= FwSize <= 785408`, `PartialFwOffset == 0`, `PartialFwSize == FwSize`, `PartialFwTag == FwTag`, `Reserved[44] == 0`), verify `Content-Length == FwSize + 1024`, verify `Content-Length <= 0x000C1000 - 672`, and verify the reset vector pair at offset `1024` (Wait: vector pair arrives at bytes `1024..1031`, so pre-check validates the 320-byte header on bytes `0..1023` AND validates the vector pair on bytes `1024..1031` before erasing QSPI!).
   - Reject with `409 Conflict` if USB MSC is active or another OTA is running; reject with `400 Bad Request` on any header/length/vector violation (zero QSPI writes occur).
2. Request `player_request(PLAYER_COMMAND_STOP, NULL, 0)` and set `ota_quiesce_requested = true` via `app/net_service.c`.
3. `player_ui_task` (Priority 3) observes `ota_quiesce_requested` outside `lv_timer_handler()`:
   - Skips any pending `persist_store` QSPI flushes.
   - Switches to a dedicated `ota_view` built **exclusively with built-in Flash Montserrat fonts** (`lv_font_montserrat_16` / `14` / `12`, zero CJK/QSPI glyphs), renders `"LAN OTA: Preparing..."`, and sets `ota_ui_quiesced = true` (which enables `display_qspi_ota_*`).
   - While `ota_quiesce_requested` is true, `player_ui_task` refreshes only `ota_view` (progress bar + `KB / KB`, percentage, status message) and ignores touch controls.
4. Once `player.state == PLAYER_STOPPED || PLAYER_ERROR` and `ota_ui_quiesced == true` (bounded 2 s wait; else abort with HTTP `503`):
   - **Step A:** Erase `sbsfu_receipt` (`0x009FD000`) and verify erased (`0xFF`) — guarantees any mid-upload power loss leaves no valid receipt.
   - **Step B:** Buffer incoming `.sfb` bytes in a static 4 KiB SRAM buffer. Whenever 4 KiB accumulates (or final partial block arrives):
     - Read target 4 KiB subsector in `SLOT_DWL_1`; if any byte != `0xFF`, execute 4 KiB subsector erase (`0x20`).
     - Program the 4 KiB block in 256 B pages and readback-verify.
     - Update progress percentage for `ota_view`.
   - **Step C (SBSFU `VerifySlot` guarantee):** Scan all remaining 4 KiB subsectors from the end of the written `.sfb` through `0x008C0FFF` (inclusive of the 4 KiB trailer subsector); erase any subsector that is not already `0xFF`. (After a prior clean SBSFU install, SBSFU has already erased `SLOT_DWL_1`, so this scan finishes in milliseconds while still guaranteeing zero `SFU_EXCPT_ADDITIONAL_CODE_ERR` faults even after an interrupted previous upload!)
   - **Step D:** Read back `0x00800000` (320 bytes), verify `HeaderSignature` (bytes `128..191`) matches the buffered header, then write the 80-byte receipt at `0x009FD000` in exact [sbsfu_receipt.c](file:///d:/repos/SY-RTOS_Mp3Player/boot/sbsfu_receipt.c) two-write order (`0..71` signature + `total_bytes` + `~total_bytes`, then `72..79` `'SFRCPT1\0'`) + readback verify.
   - **Step E:** Send `HTTP/1.1 200 OK` JSON (`{"ok":true,"bytes":...,"fwVersion":...,"rebooting":true}`), continue polling TCP for up to 350 ms until the client ACKs/FINs (so `curl` and browsers always receive a clean HTTP 200 instead of connection reset), update `ota_view` to `"Rebooting into SBSFU..."`, and invoke `NVIC_SystemReset()`.
5. **Failure/abort path:** On TCP disconnect, timeout, or QSPI IO error, leave `sbsfu_receipt` erased, release `ota_quiesce_requested`, ensure QSPI returns to memory-mapped XIP mode, and return `player_ui_task` to normal screens with active firmware untouched.

### 5.4 Application & UI Integration (`app/net_service.h/.c`, `app/player_ui.c`, `app/uart_cmd.c`, `app/status_report.c`)
- **SRAM1 Recovery (`app/player_ui.c`):** Allocate `boot_vinyl_pixels` (`23,232 B`) from `LV_MEM` via `lv_malloc()` inside `player_ui_init()`, and release it (`lv_image_set_src(boot_vinyl, NULL)` + `lv_free()`) as soon as `boot_view` hides after boot splash completes. This recovers 23.2 KiB of internal SRAM1 while keeping `LV_MEM` 100% free before any PNG artwork decode and keeping `.sdram` untouched at 124.7 KiB free.
- **Control Handoff:**
  - Direct playback commands (`play`, `pause`, `resume`, `stop`, `seek`, `volume`, `mute`, `eq`, `eq_band`, `balance`, `route`, `rescan`) call `player_request()` / `player_scan_library()` directly from `net_service.c` (same thread-safe path as `uart_cmd.c`).
  - UI-owned state commands (`next`, `prev`, `mode`, `favorite` toggle, `screen`) extend `player_ui_request_action()` (lock-free/mutex-guarded action slot already present in `player_ui.h`) so `PersistState`, active playback queue, and favorites stay strictly single-owned by `player_ui_task`.
- **UI Visibility:**
  - `stats_view`: show live LAN line (e.g. `LAN: 192.168.1.42 (100M) mp3player.local` or `LAN: No Link`) using existing Flash Montserrat font.
  - `library_view` header: compact LAN status badge/dot (`LAN` green when IP bound, dim when down; tapping or opening `Stats` shows full IP).
  - `ota_view`: dedicated ASCII-only Flash-font screen with title, progress bar, KB counter, and status text.
- **UART Diagnostics & Control (`app/uart_cmd.c`, `app/status_report.c`):**
  - Add `net` UART command printing link state, speed/duplex, MAC, IPv4, subnet, gateway, DHCP state, RX/TX frame/error counts, HTTP requests, and OTA status.
  - Emit a compact `[net]` status line in `status_report_task` (or append cleanly without breaking existing `AGENTS.md` fault-watch regexes — **verified**: existing fault regex matches `state=ERROR|dec_err=[1-9]|sd_err=[1-9]|underrun=[1-9]|...`, so `[net] link=1 speed=100 ip=192.168.x.y dhcp=BOUND rx=... tx=... err=0` is 100% compatible).
- **Web UI Features (`tools/net/webui.html` -> `middleware/net/net_webui_asset.h`):**
  - Dark Hi-Fi theme matching the board's UI, responsive for phone and desktop.
  - Three compact tabs: **Now Playing** (title/artist/album, progress scrub bar, Prev/Play-Pause/Next/Stop, Mode, Volume/Mute, 5-band EQ preset + custom sliders, HP/Spk/Both route, Favorite toggle), **Library** (format filter pills, Favorites toggle, search box, paginated track list with tap-to-play), **System & OTA** (live `Stats` cards, stack bars, firmware version + security counter, `.sfb` drag-and-drop uploader with live progress bar and reboot/reconnect polling).

---

## 6. Verification & Acceptance Strategy

### Host Tests (MSVC C11, `/W4 /WX`, new `-Suite Net` in `tests/run-host.ps1`)
1. `net-core`: Ethernet II framing, ARP request/reply/cache/pending-TX, IPv4 checksums, ICMP ping echo, UDP dispatch.
2. `net-dhcp-mdns`: Full DHCP `DISCOVER->OFFER->REQUEST->ACK` + renewal + timeout fallback to `169.254.x.y`; mDNS query matching (`mp3player.local`, case-insensitive) and A-record encoding.
3. `net-tcp`: 3-way handshake, in-order stream reassembly, out-of-order drop + dup-ACK, TX retransmit backoff, dynamic zero-window back-pressure + window update, 4 concurrent sockets + 5th RST, FIN/RST/timeout cleanup.
4. `net-http`: Incremental header parsing, `Expect: 100-continue`, REST routing (`/api/status`, `/api/tracks`, `/api/stats`, `/api/control`), JSON string escaping (UTF-8 CJK titles & quotes), gzip Web UI chunked serving.
5. `net-ota`: Structural `SFU1` header & vector checks, USB-MSC `409` rejection, QSPI span guard rejecting fonts/floor/settings, full streaming write + tail-erase (`VerifySlot` compatibility) + exact byte-for-byte verification against real `boot/sbsfu_receipt.c` (`sbsfu_receipt_match()`), mid-stream disconnect leaving receipt erased.
6. Regression: All existing host suites (`Storage`, `Decoder`, `Dma`, `Player`, `Diagnostics`, `Evidence`, `Ui`, `Boot`) pass in Debug and Release, including `player-ui` regression verifying `boot_vinyl_pixels` `LV_MEM` free before PNG decode and `ota_view` rendering.

### Target Builds & Linker Invariants (IAR EWARM 9.1, `--fpu=None`, `CCDiagWarnAreErr=1`)
- Both `Debug` and `Secure` configurations compile with 0 errors, 0 warnings.
- `tools/sbsfu/build-secure.ps1` produces signed `v1.2.0-sec3` and `v1.2.1-sec3` bundles passing `verify-image.py` (`.sdram` free `>= 100 KiB`, `.dma` placement, ECDSA-P256 + SHA-256 + embedded `AppVersionDescriptor`).
- Assign `-Ohs` (`CCOptLevel=3`, `CCOptLevelSlave=3`, `CCOptStrategy=2`, `CCAllowList` `11111110`) to `middleware/net/` and `bsp/eth_net.c` in `SY-RTOS-MP3Player.ewp` per `AGENTS.md`.

### On-Board Hardware Verification (STM32F746G-Discovery)
1. **UART SBSFU upgrade (`v1.1.1-sec2` -> `v1.2.0-sec3`):** Hold `B1 + Reset`, upload `SY-RTOS-MP3Player_v1.2.0-sec3.sfb` via Ymodem-1K, verify SBSFU install and clean boot (`fw=1.2.0 sec=3`).
2. **LAN bring-up & zero-glitch coexistence:** Connect Ethernet cable to user's LAN → confirm DHCP IP on `Stats` screen & UART `net`, `ping <ip>`, resolve `mp3player.local`, control playback/EQ/seek/library from browser while playing FLAC/MP3 with zero `underrun` / `dec_err` / `sd_err` / `fault`.
3. **LAN OTA upgrade (`v1.2.0-sec3` -> `v1.2.1-sec3`):** Upload `SY-RTOS-MP3Player_v1.2.1-sec3.sfb` via Web UI and/or `curl --data-binary` → verify `ota_view` progress, HTTP 200, automatic reboot, SBSFU ECDSA-P256 authentication & flash install, and automatic boot into `fw=1.2.1 sec=3` with fonts & persisted settings intact.
4. **Negative LAN OTA test:** Upload `SY-RTOS-MP3Player_v1.0.0-sec1.sfb` (downgrade) and a malformed file → verify malformed file is rejected immediately with HTTP 400 (no reboot) and `v1.0.0-sec1` is rejected by SBSFU on reboot (`version reject`), clearing receipt and booting untouched `v1.2.1-sec3`.

---

## 7. Left to the Builder

- Exact HTML/CSS/JS styling details and compact minification inside `tools/net/webui.html` (as long as the gzipped asset stays `<= 8 KiB` Flash and works offline in Chrome/Edge/Safari/mobile browsers).
- Internal helper decomposition and header boundaries inside `middleware/net/`.
- Exact JSON key formatting details for `/api/status`, `/api/tracks`, and `/api/stats` (as long as the bundled Web UI and host tests agree on one clean schema).
- Whether `eth_net.c` uses `ETH_MACFilterConfigTypeDef` `PassAllMulticast` or exact CRC hash filtering for mDNS `01:00:5E:00:00:FB`.
