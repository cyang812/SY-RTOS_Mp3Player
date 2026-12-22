# Phase 2 Design: LAN Remote Console, SNTP/Hardware RTC Clock & Music Alarm

**Date:** 2026-12-22  
**Branch:** `feat/lan-console-rtc-alarm` (forked from `main` `3719eaf`)  
**Scope:** Phase 2 of the STM32F746G-Discovery LAN roadmap:
1. **LAN Remote Console** (cable-free USB UART replacement: shared non-blocking 4 KiB log mirror + raw TCP port `2323` + Web UI Console tab).
2. **SNTP Auto-Time + Hardware RTC Clock + Ambient Bedside Clock & Music Alarm** (`32.768 kHz` LSE RTC with LSI fallback, DHCP Option 6/42 + UDP DNS/SNTP client, Ambient playing clock corner & standby large clock, persisted fade-in music alarm).

**Out of scope (deferred to Phases 3–4):**
- Phase 3: LAN Audio Receiver (Network DAC — 100 Mbps UDP PCM streaming).
- Phase 4: Browser SD Card Uploader (FatFs write while stopped + auto-rescan).

---

## 1. Intent & Why

Phase 1 brought up 100 Mbps RMII Ethernet (`LAN8742A`), DHCP, mDNS (`mp3player.local`), Web Remote, and 3-second SBSFU LAN OTA (`PR #18`). Two high-value pieces remain to make the board truly untethered and useful all day on a desk or bedside table:

1. **Eliminate the USB serial cable for daily operation & debugging:** Today, inspecting `[boot]`, `[mp3]`, `[fault]`, `[ui]`, `[stack]`, and `[net]` logs or running `uart_cmd` commands requires a tethered ST-LINK USB cable (`COM5`). Mirroring all `console_write()` output over LAN — via both a raw TCP stream (`mp3player.local:2323`, directly compatible with `SerialBot`, `nc`, `PuTTY`, and `telnet`) and a zero-install Web UI Console tab — lets the board sit anywhere on the LAN with only power + Ethernet.
2. **Activate the unused hardware RTC & 32.768 kHz crystal (`X3`) as an auto-synced Ambient clock & music alarm:** Because the board is now always on the LAN, it can acquire accurate wall-clock time automatically via SNTP on boot, keep time across software/OTA reboots using the STM32F746 hardware RTC, display a clean clock in **Ambient mode** (compact corner clock while playing; large bedside clock when idle/stopped), and wake the user gently with a fade-in music alarm from their SD library or favorites.

---

## 2. Goals, Non-Goals & Anti-Goals

### Goals
- Mirror **100% of `console_write()` output** (including early `[boot]` lines emitted before `display_init()` / `os_start()`, periodic `[mp3]/[fault]/[ui]/[stack]/[net]` telemetry, and `[cmd]` replies) into a non-blocking 4 KiB circular buffer in SRAM1.
- Serve a **raw TCP Remote Console** on port `2323` (`mp3player.local:2323`) supporting real-time log streaming, initial ring replay on connect, Telnet IAC byte stripping, and line-based `uart_cmd` execution, **plus** a browser **Console tab** (`/api/console`) sharing the same mirror buffer.
- Activate STM32F746 hardware **`RTC`** clocked by the onboard `32.768 kHz` **LSE crystal (`X3`, `PC14/PC15`)** with automatic non-blocking **LSI fallback**, preserving calendar time across software resets and SBSFU OTA reboots via `RTC->BKP0R` sentinel.
- Acquire UTC time automatically on Ethernet DHCP bind via zero-heap **UDP SNTP (RFC 4330)** + **tiny UDP DNS A-record resolver**, honoring custom NTP IP -> DHCP Option 42 NTP IP -> DNS (`ntp.aliyun.com` / `pool.ntp.org` via DHCP Option 6) -> built-in public IPv4 fallbacks (`203.107.6.88`, `162.159.200.1`), with 6-hour periodic resync and manual `time set` / `time tz` / `time sync`.
- Display the clock primarily in **Ambient mode**: compact `HH:MM` + alarm indicator in the top-right while playing, and a large VFD/OLED-style rounded-capsule 7-segment bedside clock + date + alarm status when stopped/idle in Ambient (zero extra Flash bitmap fonts).
- Provide a persisted **Music Alarm** (`once` / `daily` / `weekdays`, source `favorites` / `last_track` / `track_index`, 15-second linear volume fade-in from `10` to target volume, auto backlight wake, Snooze +5 min, Dismiss), configurable via CLI (`alarm ...`) and Web UI (**System & OTA** tab).
- Store timezone, alarm, and custom NTP IP inside the existing 74-byte `PersistRecord.reserved1` area with **100% backward compatibility** (`PERSIST_VERSION = 1`, zero migration loss of existing favorites/EQ/volume).
- Achieve full host unit-test coverage under MSVC `/W4 /WX` (`Debug` & `Release`) and verify end-to-end on live STM32F746G-Discovery hardware deployed via **100 Mbps LAN OTA** (`v1.2.1-sec3 -> v1.3.0-sec3`).

### Non-Goals
- Authentication/TLS on TCP `2323` or HTTP (home/lab LAN only; SBSFU ECDSA-P256 still guards firmware authenticity).
- Full POSIX TZ/DST rule databases (fixed signed minute offset `-720..+840`, default `+480` = `UTC+8`).
- Full DNS client features (TCP DNS, IPv6 AAAA, CNAME chasing beyond single-packet A-record responses, multi-question queries).
- Clock widgets on Library / Now Playing / Stats screens (per user preference, clock lives primarily in Ambient + Web UI + CLI).
- Modifying `boot/` (SBSFU bootloader remains untouched) or any `third_party/*` submodule.

### Anti-Goals (Failure Modes Even If Features "Work")
- **Any blocking or fault in `console_write()` / physical UART** when a TCP Console client stalls, drops silently, or never connects.
- **Any audio underrun, SD error, or UI frame drop** caused by TCP Console streaming, SNTP/DNS polls, or Ambient clock redraws.
- **Any browser HTTP starvation by Console** (or Console locked out forever by a zombie half-open TCP session).
- **Any boot stall** if LSE crystal fails to start or WAN/DNS/NTP is unreachable offline.
- **Any alarm firing during USB MSC or LAN OTA** (could interrupt QSPI staging or SD access).
- **Violating `.sdram` `>= 100 KiB` headroom**, exhausting SRAM1, exceeding `status_report_task` 16 KiB stack, or introducing C heap / FPU / compiler warnings (`CCDiagWarnAreErr=1`).

---

## 3. Hardware & Resource Constraints

### Measured Baseline on `main` (`3719eaf`, `v1.2.1-sec3` Secure Map)

| Resource | Total / Limit | Used on `main` | Free Before Phase 2 | Phase 2 Budget |
| --- | --- | --- | --- | --- |
| Active Flash (`0x08040400..0x080FFFFF`) | 785,408 B | 686,392 B | **99,016 B (96.7 KiB)** | **~15–20 KiB** (leaves `~77–82 KiB` for Phases 3–4) |
| Internal RAM (DTCM + SRAM1) | 307,200 B | 293,992 B | **13,208 B (12.9 KiB)** | **~6.8 KiB** (4 KiB console mirror + 1.5 KiB 5th TCP slot + ~1.3 KiB SNTP/Console/RTC/Alarm; leaves `~6.4 KiB` free) |
| Uncached `.dma` SRAM2 | 16,384 B | 13,632 B | **2,752 B** | **0 B** |
| External `.sdram` (`0xC04C0000..0xC07FFFFF`) | 3,407,872 B | 3,299,744 B | **108,128 B** (`>= 102,400 B` gate) | **0 B** (preserves full 108,128 B headroom) |
| `status_report_task` stack | 16,384 B | 3,336 B live (4,688 B static) | **>11 KiB** | **< 1 KiB** added |

### STM32F746G-Discovery (`MB1191`) Hardware Notes
- **LSE crystal (`X3`, 32.768 kHz):** Fitted on `PC14-OSC32_IN` / `PC15-OSC32_OUT`; zero conflict with SDMMC1 (`PC8..13`), ETH (`PC1/4/5`), LTDC, SAI2, QSPI, I2C3, USART1, or USB FS.
- **VBAT domain (`SB12`):** Tied to `3V3` with no coin cell by default. Backup SRAM and `RTC` survive software resets (`NVIC_SystemReset()`) and SBSFU OTA reboots cleanly while powered, and resync automatically via SNTP ~1 s after cold power-on when Ethernet links up.
- **Backup Domain enablement:** `bsp/display.c` already enables `PWR` clock and `HAL_PWR_EnableBkUpAccess()`. `rtc_clock_init()` will also explicitly call `__HAL_RCC_PWR_CLK_ENABLE()` and `HAL_PWR_EnableBkUpAccess()` so it is self-contained regardless of call order in `main.c`.
- **UART1 (`PA9/PB7`):** `HwFlowCtl = UART_HWCONTROL_NONE`, so physical UART TX completes normally even with no USB host connected to ST-LINK VCP.

---

## 4. Approaches Considered & Selected

### 4.1 LAN Remote Console
- **Approach A (Selected): Dual-Channel — Raw TCP Port `2323` + Web Console Tab (`/api/console`), backed by ONE 4 KiB `console.c` Ring Mirror.**
  - Works natively with `SerialBot` TCP endpoints, `nc mp3player.local 2323`, `PuTTY`, `telnet`, and automated Python scripts (zero polling delay, full serial-cable replacement), **and** gives zero-install browser access on phones/PCs.
- **Approach B (Rejected): Web Console only (HTTP polling).**
  - Cannot connect from `SerialBot`, `nc`, or terminal tooling; does not replace USB serial workflows.
- **Approach C (Rejected): Raw TCP `2323` only.**
  - Requires installing a terminal client on phones/tablets just to check logs or run a quick command.

### 4.2 Time Synchronization & Clock
- **Approach 1 (Selected): Hardware `RTC` (LSE 32.768 kHz + LSI fallback) + Zero-Heap UDP SNTP + Tiny UDP DNS Resolver (with DHCP Option 6/42 & Built-in Public IP Fallbacks).**
  - Plug-and-play automatic sync on any home/office LAN; survives offline stretches and OTA reboots via LSE hardware RTC.
- **Approach 2 (Rejected): Browser-pushed time only (`POST /api/time`).**
  - Requires manually opening a browser after every cold power-up; fails the automatic bedside clock use case.

### 4.3 Ambient Standby Large Clock Rendering
- **Selected (Builder Call): Rounded-Capsule 7-Segment LVGL Clock Widget (4 digits × 7 bars + 2 colon dots).**
  - `LV_FONT_MONTSERRAT_48` is disabled in `config/lv_conf.h` and would consume ~30 KiB Flash. A rounded-capsule 7-segment widget uses **0 B extra Flash font data**, renders crisp anti-aliased capsules accelerated by DMA2D solid fills, and tints dynamically with `active_palette.accent` to match the Hi-Fi aesthetic.

### 4.4 Delivery Granularity
- **Selected:** Single Phase 2 feature branch (`feat/lan-console-rtc-alarm`) and PR delivering both independent subsystems together, verified in one live LAN OTA release (`v1.3.0-sec3`).

---

## 5. Architecture & Module Design

```text
                        [console_write() — UART + 4 KiB SRAM1 Mirror Ring]
                             |                                    |
                     USART1 (115200)                   console_mirror_read()
                                                         /               \
  [TCP :2323 (SerialBot/nc/telnet)]  <->  net_console.c                   net_http.c (/api/console)
                                               |                                  |
                                               +---> uart_cmd_process_line() <----+
                                                              |
  [UDP :123 SNTP / :53 DNS] <-> net_sntp.c ---> bsp/rtc_clock.c (STM32F7 LSE/LSI RTC)
                                                      |
                                             middleware/alarm_clock.c  <-->  persist_store.c
                                                      |
                                         app/net_service.c (status_report_task)
                                                      | (lock-guarded snapshot & action queue)
                                         app/player_ui.c (Ambient Clock + Alarm Banner)
```

### 5.1 Non-Blocking Console Log Mirror (`bsp/console.h`, `bsp/console.c`)
- **Ring storage:** `static uint8_t mirror_ring[4096]` in internal SRAM1 (available before `display_init()` / SDRAM init so `[boot]` banners are captured from line 1), guarded by a brief `__disable_irq()` critical section (bounded `memcpy` of `<= 768 B`, zero blocking).
- **Sequence cursor:** `static volatile uint32_t mirror_write_seq` (total bytes ever appended, wraps naturally modulo $2^{32}$; valid readable window is `[mirror_write_seq - mirror_stored, mirror_write_seq)` where `mirror_stored <= 4096`).
- **Write hook:** Inside `console_write()`, append bytes to `mirror_ring` **before** UART TX (and even if UART TX encounters a transient fault, mirroring still records the bytes and never modifies `console_write()`'s return value or fault counters).
- **Public API:**
  - `uint32_t console_mirror_head_seq(void);`
  - `size_t console_mirror_read(uint32_t *cursor, uint8_t *dst, size_t cap, uint32_t *dropped_out);`
    - If `*cursor` lags behind `head - stored`, snaps `*cursor` forward to `head - stored` and reports the skipped byte count in `*dropped_out`.
    - Copies up to `min(cap, head - *cursor)` bytes into `dst`, advances `*cursor`, and returns bytes copied.
- **No-echo guarantee:** `console_mirror_read` is purely passive; `console_write()` never triggers network I/O directly (draining happens strictly inside `net_service_poll()` on `status_report_task`).

### 5.2 Multi-Listener Zero-Heap TCP (`middleware/net/net_tcp.h`, `middleware/net/net_tcp.c`)
- **Backward-compatible multi-listener extension:**
  - Add `#define NET_TCP_MAX_LISTENERS 2U` and increase `#define NET_TCP_MAX_CONNS 5U`.
  - Each `NetTcpListener` holds `{ uint16_t port; uint8_t max_conns; uint32_t default_idle_timeout_ms; NetTcpCallbacks cbs; void *app_ctx; bool active; }`.
  - `net_tcp_init(tcp, core, listen_port, cbs, app_ctx)` registers listener slot 0 (`port = listen_port`, `max_conns = 4U`, `default_idle_timeout_ms = NET_TCP_IDLE_TIMEOUT_MS`) so all existing callers and unit tests keep working unchanged.
  - Add `bool net_tcp_add_listener(NetTcp *tcp, uint16_t port, uint8_t max_conns, uint32_t idle_timeout_ms, const NetTcpCallbacks *cbs, void *app_ctx);`.
  - Each `NetTcpConn` stores `uint8_t listener_idx` so every callback (`on_accept`, `on_rx`, `on_tx_ready`, `rx_window`, `on_close`) dispatches through `tcp->listeners[conn->listener_idx]`.
  - **Per-listener connection quota & `idle_timeout_ms == 0`:**
    - On incoming `SYN`, match `dst_port` against active listeners; count active non-CLOSED/non-TIME_WAIT connections belonging to that listener against `listener->max_conns` (HTTP = 4, Console = 1, total pool = 5 — neither service can ever starve the other!).
    - When `conn->idle_timeout_ms == 0U`, `net_tcp_tick()` skips the idle-close timeout (used by Console port `2323` so long-running `SerialBot`/`nc` monitoring sessions stay open indefinitely).
    - **Console session takeover (anti-zombie half-open protection):** Because `max_conns = 1` on port `2323`, if a new `SYN` arrives for port `2323` while an older Console connection is active, `net_tcp` invokes a listener-level policy or `on_accept` takeover: specifically, add an optional `bool takeover_on_full` flag on `NetTcpListener` (false for HTTP, **true for Console**): when Console is at `max_conns` and a new `SYN` arrives, `net_tcp` cleanly sends `RST` / aborts the old Console connection (invoking its `on_close(..., true)`), freeing the slot immediately for the incoming client. That prevents a sleeping PC's dead TCP socket from ever locking out reconnects!
    - Also allow `net_tcp_close_listener_conns(NetTcp *tcp, uint16_t port)` so LAN OTA can gracefully close the active Console connection before entering QSPI staging.

### 5.3 LAN Remote Console Engine (`middleware/net/net_console.h`, `middleware/net/net_console.c`)
- Pure C11 zero-heap module (`#include "net_tcp.h"` only — 100% host-testable!).
- **Injected callbacks (`NetConsoleOps`):**
  - `uint32_t (*mirror_head_seq)(void *ctx);`
  - `size_t (*mirror_read)(void *ctx, uint32_t *cursor, uint8_t *dst, size_t cap, uint32_t *dropped_out);`
  - `void (*exec_line)(void *ctx, const char *line);`
- **TCP `2323` Lifecycle:**
  - On `on_accept`: initializes `cursor` to replay up to `NET_CONSOLE_REPLAY_BYTES` (`2048 B` or full available 4 KiB) from the mirror ring, queues a one-line greeting (`"[netcon] connected (mp3player)\r\n"`) followed by ring replay + live stream.
  - On `net_console_poll(now_ms)` and `on_tx_ready`: whenever a client is connected, `!paused_for_ota`, and `net_tcp_can_send(conn)`, reads up to `1024 B` from `mirror_read(&cursor, tx_buf, ...)` (if `dropped > 0`, prefixes `"[netcon] dropped N bytes\r\n"`) and transmits via `net_tcp_send()`.
  - On `on_rx`: parses incoming bytes through a small **Telnet IAC state machine** (strips `0xFF` 2-byte/3-byte commands and `IAC SB ... IAC SE` subnegotiations, converts `0xFF 0xFF` to literal `0xFF` or ignores non-ASCII control noise), ignores `\r` and `NUL`, supports backspace (`0x08`/`0x7F`), and on `\n` invokes `ops.exec_line(ctx, rx_line)`. Lines exceeding 255 chars are discarded up to the next `\n` with a `[cmd] err - reason=line_too_long\r\n` reply via `console_write()`.
  - **OTA pause:** `net_console_set_ota_active(con, active)`: when OTA enters `STAGING`, aborts/closes active TCP console session and rejects new port `2323` accepts until OTA returns to `IDLE`/`ERROR`.
- **Web Console (`/api/console`):**
  - `GET /api/console?since=<seq>`: Reads up to `2048 B` from `console_mirror_read()` (if `since` omitted or `0`, snaps to `head - min(avail, 2048)` so initial page open shows recent history including `[boot]` if still in ring). Returns JSON: `{"seq":<new_cursor>,"dropped":<n>,"text":"<json-escaped>"}`.
  - `POST /api/console`: Body `{"cmd":"..."}` (max 255 chars, rejected with `409` during active OTA). Records `before_seq = console_mirror_head_seq()`, runs `uart_cmd_process_line(cmd)`, reads newly produced bytes `[before_seq, after_seq)` up to `2048 B`, and returns `{"ok":true,"seq":<after_seq>,"output":"<json-escaped>"}`.

### 5.4 Hardware RTC BSP (`bsp/rtc_clock.h`, `bsp/rtc_clock.c`)
- **HAL enablement:** Add `#define HAL_RTC_MODULE_ENABLED` + `#include "stm32f7xx_hal_rtc.h"` in `config/stm32f7xx_hal_conf.h`; add `stm32f7xx_hal_rtc.c` and `stm32f7xx_hal_rtc_ex.c` to `iar/SY-RTOS-MP3Player.ewp` (`HAL` group, `Debug` & `Secure`).
- **Oscillator initialization (non-blocking, bounded):**
  - Enable `PWR` clock + `HAL_PWR_EnableBkUpAccess()`.
  - Check `RTC->BKP0R == RTC_CLOCK_BKP_MAGIC` (`0x53595231U`) and `(RCC->BDCR & RCC_BDCR_RTCEN) != 0U`.
  - **Warm reboot path (sentinel present & RTC running):** Re-attach `RTC_HandleTypeDef` without resetting `RCC_BDCR` or calendar registers; restore `clock_valid = true`, `osc_source` (from `RCC->BDCR.RTCSEL`), and `time_source` (from `RTC->BKP1R`).
  - **Cold boot path:** Attempt LSE startup (`__HAL_RCC_LSE_CONFIG(RCC_LSE_ON)`, wait up to `500 ms` using `HAL_GetTick()`). If LSE ready, select `RCC_RTCCLKSOURCE_LSE` (`AsynchPrediv=127`, `SynchPrediv=255`). Otherwise fall back to LSI (`__HAL_RCC_LSI_ENABLE()`, wait up to `100 ms`, select `RCC_RTCCLKSOURCE_LSI`, `AsynchPrediv=127`, `SynchPrediv=249`). Enable RTC clock, call `HAL_RTC_Init()`, leave `clock_valid = false` until SNTP or manual `time set` sets UTC.
- **Calendar <-> Epoch Math (pure integer C11, host-tested!):**
  - Exact Gregorian UTC conversion for `2000-01-01 00:00:00` .. `2099-12-31 23:59:59` (`uint32_t` Unix epoch seconds `946684800..4102444799`), including leap years and weekday (`0=Sun..6=Sat` via `(days + 4) % 7`).
  - Hardware RTC always stores **UTC** (never shifts hardware registers when timezone changes!). Local time is computed cleanly as `utc_epoch + (int64_t)tz_offset_min * 60` clamped to `2000..2099`.
  - When `HAL_RTC_GetTime()` is called, always follow immediately with `HAL_RTC_GetDate()` (STM32F7 shadow-register unlock requirement!).
- **Thread safety:** Guard RTC register reads/writes with a brief critical section (`__disable_irq()` or `rtc_mutex` — note `HAL_RTC_GetTime`/`GetDate` takes < 5 µs, so a critical section or calling only from `status_report_task` + cached snapshot is completely safe; `rtc_clock_get_utc()` can safely be called from any task using a PRIMASK-guarded shadow read or mutex). **Builder call:** keep `rtc_clock_set_utc()` and `rtc_clock_get_utc()` callable from task context serialized by PRIMASK (RTC register reads/writes take microseconds; no I2C/SPI involved).

### 5.5 DHCP Options 6 & 42 + Zero-Heap UDP DNS & SNTP (`middleware/net/net_dhcp.h/.c`, `middleware/net/net_sntp.h/.c`)
- **`net_dhcp.h/.c` additions:**
  - Add `DHCP_OPT_DNS_SERVER = 6U` and `DHCP_OPT_NTP_SERVER = 42U` to `DHCP_OPT_PARAM_LIST` (`{1, 3, 6, 42}`) and parse both in `parse_options()` (taking first 4-byte IPv4 entry when `opt_len >= 4U && (opt_len % 4U) == 0U`).
  - Store `uint32_t dns_ip` and `uint32_t ntp_ip` on `NetDhcp`, reset to `0` on link down / `SELECTING`, expose `net_dhcp_dns_ip()` and `net_dhcp_ntp_ip()`.
- **`net_sntp.h/.c` (Pure C11, zero heap, 2 UDP slots from `NetCore`'s 4 free slots):**
  - Registers UDP port `49152` (SNTP client) and UDP port `49153` (DNS client) on `NetCore`.
  - **Built-in server cascade:**
    1. Custom static NTP IPv4 (from `persist_state.ntp_server_ip`, if non-zero),
    2. DHCP Option `42` `ntp_ip` (if non-zero),
    3. DNS A-record lookup of `"ntp.aliyun.com"` via DHCP Option `6` `dns_ip`,
    4. DNS A-record lookup of `"pool.ntp.org"` via DHCP Option `6` `dns_ip`,
    5. Direct IPv4 fallback `203.107.6.88` (Aliyun NTP),
    6. Direct IPv4 fallback `162.159.200.1` (Cloudflare NTP).
  - **Tiny UDP DNS A-record client (embedded in `net_sntp.c`):**
    - Sends standard RFC 1035 recursive query (`RD=1`, `QDCOUNT=1`, `QTYPE=A`, `QCLASS=IN`) with matching 16-bit transaction ID.
    - Parses response header (`QR=1`, `RCODE=0`, `ANCOUNT >= 1`), skips question section safely with bounds/compression-pointer checks (max 16 pointer hops to prevent loops), scans answers for `TYPE=1, CLASS=1, RDLENGTH=4`, and returns the first non-zero IPv4 address.
  - **SNTP v4 (RFC 4330) client:**
    - Sends 48-byte request (`LI=0, VN=4, Mode=3` -> byte `0 = 0x23`) with a unique 64-bit `Transmit Timestamp` nonce (`tx_sec`, `tx_frac`) derived from `now_ms ^ seed`.
    - Validates reply: `len >= 48`, `(pkt[0] & 0x07) == 4` (Server), `stratum = pkt[1]` in `1..15`, `Originate Timestamp` bytes `24..31` match our `tx_nonce` verbatim, and `Transmit Timestamp` seconds (`bytes 40..43`) `>= 2208988800U + 1704067200U` (`>= 2024-01-01 UTC`).
    - Rounds to nearest second (`if (tx_frac >= 0x80000000U) unix_sec++`) and calls injected `on_sync(ctx, unix_sec, server_ip)`.
  - **Timing & Retry Policy:**
    - Starts sync immediately on DHCP `BOUND` (not on link-local `169.254.x.y` unless a custom on-subnet static NTP IP is set), **unless** `rtc_clock` is in `RTC_TIME_SRC_MANUAL` hold (see below).
    - **Manual-time hold (Builder Call):** Calling `time set` or `POST /api/time {"epoch":...}` sets `RTC_TIME_SRC_MANUAL` (persisted across warm reboots in `RTC->BKP1R`), cancels any in-flight DNS/SNTP request, and pauses automatic SNTP overrides (including `BACKOFF`, 6-hour periodic resync, and post-warm-reboot DHCP `BOUND`) until the user explicitly runs `time sync` / `POST /api/time {"sync":true}` or cold power-cycles the board.
    - Per-candidate timeout: `2,500 ms` (1 retry per candidate before advancing down the cascade).
    - If full cascade fails (e.g., isolated LAN with no Internet), enters `NET_SNTP_BACKOFF` and retries every `15 minutes` (or immediately on manual `time sync`).
    - Once synced (`NET_SNTP_SYNCED`), re-syncs automatically every `6 hours` (`21,600,000 ms`).

### 5.6 Music Alarm State Machine & Persistence (`middleware/alarm_clock.h/.c`, `middleware/persist_store.h/.c`)
- **`PersistRecord` layout inside existing `reserved1[74]` (offset `1970`, `PERSIST_VERSION = 1` unchanged — Builder Call: naturally aligned, zero implicit padding on IAR ARM & MSVC):**
  ```c
  /* Offset 1970..1985 (16 bytes carved from reserved1[74], zero implicit padding): */
  int16_t  tz_offset_min;       /* @1970: signed minutes (-720..+840); used when (time_flags & 1) */
  uint32_t ntp_server_ip;       /* @1972: 0 = auto; host byte order IPv4 (4-byte aligned!) */
  uint16_t alarm_track_index;   /* @1976: 0..65535 when alarm_source == 2 */
  uint8_t  time_flags;          /* @1978: bit 0: tz_offset_valid (0 -> default +480 UTC+8) */
  uint8_t  alarm_enabled;       /* @1979: 0 or 1 */
  uint8_t  alarm_hour;          /* @1980: 0..23 */
  uint8_t  alarm_minute;        /* @1981: 0..59 */
  uint8_t  alarm_repeat;        /* @1982: 0=once, 1=daily, 2=weekdays */
  uint8_t  alarm_source;        /* @1983: 0=favorites, 1=last_track, 2=track_index */
  uint8_t  alarm_volume;        /* @1984: 0 -> default 55; else 10..100 */
  uint8_t  alarm_reserved;      /* @1985: must be 0 */
  uint8_t  reserved1[58];       /* @1986..2043: remaining zero-padded reserved bytes */
  ```
  - **Compile-time checks (`_Static_assert`):** `sizeof(PersistRecord) == 2048U`, `offsetof(PersistRecord, tz_offset_min) == 1970U`, `offsetof(PersistRecord, ntp_server_ip) == 1972U`, `offsetof(PersistRecord, alarm_track_index) == 1976U`, `offsetof(PersistRecord, reserved1) == 1986U`, `offsetof(PersistRecord, crc32) == 2044U`.
  - **Backward compatibility:** Existing QSPI/BKPSRAM records have all zeros at `1970..1985`. `unpack_record()` detects `(time_flags & 1U) == 0` -> sets `state->tz_offset_min = 480` (`UTC+8`), and when `alarm_volume == 0` -> defaults `alarm_volume = 55`, `alarm_hour = 7`, `alarm_minute = 30` (with `alarm_enabled = 0`), `alarm_repeat = ALARM_REPEAT_DAILY`, `alarm_source = ALARM_SOURCE_FAVORITES`. Validation rejects out-of-range values cleanly (`tz < -720 || tz > 840`, `hour > 23`, `minute > 59`, `repeat > 2`, `source > 2`, `volume > 100`, `alarm_reserved != 0`).
- **`middleware/alarm_clock.h/.c` (Pure C11, host-tested!):**
  - Constants: `ALARM_FADE_START_VOL = 10U`, `ALARM_FADE_MS = 15000U`, `ALARM_SNOOZE_S = 300U` (5 min), `ALARM_AUTO_STOP_MS = 1800000U` (30 min).
  - States: `ALARM_STATE_IDLE`, `ALARM_STATE_RINGING`, `ALARM_STATE_SNOOZED`.
  - **Audio, source, snooze & interaction policy (Builder Calls):**
    - **Output route & mute:** Preserves the user's current `output_route` (since STM32F746G-DISCO users commonly plug powered speakers or headphones into `CN10` `AUDIO_ROUTE_HEADPHONE`, forcing `SPEAKER` would silence `CN10`), and **forcibly unmutes** if muted when the alarm rings.
    - **Non-destructive volume/mute snapshot:** Mirrors `sleep_timer.c`: saves `pre_alarm_volume` and `pre_alarm_muted` on trigger, ramps live player volume from `min(10, target_vol)` to `target_vol` over 15 s without mutating `persist_state.volume`, cancels any active `sleep_timer`, and restores `pre_alarm_volume` & `pre_alarm_muted` on `Dismiss` or 30-minute auto-stop (unless the user manually adjusted volume during ringing).
    - **Preemption & EOF looping:** If audio is already playing at the alarm minute, the alarm preempts playback with the alarm track + fade-in + banner so the alarm is unmistakable. While `ALARM_RINGING`, `alarm_clock_on_track_end()` emits `ALARM_ACTION_REPLAY` so the alarm track loops until Snoozed, Dismissed, or 30-minute auto-stop (independent of `play_mode`).
    - **Source resolution & fallback cascade:** `favorites` picks a random favorite hash present in the current SD library (seeded from `utc_epoch ^ now_ms`); if the configured source (`favorites`, `last_track`, or `track_index`) is empty or missing on the SD card, cascades `configured -> last_track -> track 0` without mutating the user's persisted `queue_kind`/`active_queue`. If the SD library has 0 tracks, wakes backlight and displays the Alarm Banner silently (no audio fault).
    - **Snooze & manual controls:** `alarm_clock_snooze(alarm, utc_now)` transitions `RINGING -> SNOOZED` (`snooze_until_utc = utc_now + 300U`) and emits `ALARM_ACTION_PAUSE`. When Snooze expires, emits `ALARM_ACTION_RESUME_OR_PLAY` (UI issues `PLAYER_COMMAND_RESUME` if still `PLAYER_PAUSED` on the alarm track, otherwise fresh `PLAYER_COMMAND_PLAY` from `0 ms`) with a fresh 15 s volume fade-in. Any manual user transport command (`STOP`/`PAUSE`/`PLAY`/`NEXT`/`PREV` via touch, CLI, or Web UI) while `RINGING` or `SNOOZED` auto-dismisses the alarm (clearing the banner & restoring pre-alarm volume if stopped, or cancelling fade if continuing playback); any manual volume adjustment cancels the fade ramp immediately so user control always wins.
  - Inputs to `alarm_clock_tick(alarm, now_ms, elapsed_ms, local_dt, utc_epoch, rtc_valid, suppressed, &action)`:
    - `suppressed = usb_msc_active || ota_active` (if suppressed while ringing, immediately silences alarm and restores audio state without triggering playback).
    - Matching check: when `IDLE && config.enabled && rtc_valid && !suppressed`: matches `local_dt.hour == config.hour && local_dt.minute == config.minute` AND weekday filter (`weekdays` -> `Mon..Fri` i.e. `weekday >= 1 && weekday <= 5`) AND `minute_key != last_fired_minute_key`.
    - When `SNOOZED`: fires again when `rtc_valid && utc_epoch >= snooze_until_utc` (if `!suppressed`).
    - On trigger: sets `state = ALARM_STATE_RINGING`, records `last_fired_minute_key`, clears `config.enabled = false` if `repeat == ALARM_REPEAT_ONCE` (sets `config_dirty = true` so UI persists it), emits `ALARM_ACTION_TRIGGER` with `initial_volume = min(10, target_vol)`.
    - While `RINGING`: ramps volume linearly from `10` to `config.volume` over `15,000 ms`, emitting `ALARM_ACTION_SET_VOLUME` on each integer step; after `30 min` auto-dismisses (`ALARM_ACTION_STOP` with pre-alarm audio restore).
    - `alarm_clock_dismiss(alarm)`: `RINGING/SNOOZED -> IDLE`, returns `ALARM_ACTION_STOP` with pre-alarm audio restore.

### 5.7 Ambient Clock UI & Alarm Banner (`app/player_ui.h`, `app/player_ui.c`)
- **Thread-safe Clock/Alarm Snapshot (`player_ui_set_clock_summary`):**
  - `net_service_poll()` pushes a small `PlayerUiClockSummary` (`bool valid; uint16_t year; uint8_t month, day, hour, minute, second, weekday; int16_t tz_offset_min; bool alarm_enabled; uint8_t alarm_hour, alarm_minute, alarm_repeat; bool alarm_ringing; bool alarm_snoozed; char sntp_state[12];`) via `ui_crit_enter/exit` once per second (or immediately on config/state change).
- **Ambient Playing Mode (`player.state == PLAYER_PLAYING || PLAYER_STARTING || PLAYER_DRAINING`):**
  - Keeps existing circular spinning vinyl cover, title, artist, codec pill, track time, and lyrics completely untouched.
  - Adds a compact top-right corner label (`ambient_clock_corner`, `pos (312, 8)`, `size (156, 20)`, `&lv_font_montserrat_14`, right-aligned): shows `"20:15"` (or `"AL 07:30 · 20:15"` when alarm enabled; hidden when `!clock.valid`).
- **Ambient Standby / Bedside Clock Mode (`player.state == PLAYER_STOPPED || PLAYER_PAUSED || PLAYER_ERROR` AND `clock.valid`):**
  - Hides the vinyl/cover/lyrics widgets (`ambient_cover_glow`, `ambient_progress_arc`, `ambient_cover`, `ambient_title`, `ambient_artist`, `ambient_codec_pill`, `ambient_time_label`, `ambient_lyric_curr`, `ambient_lyric_next`, `ambient_progress_bar`, `ambient_clock_corner`) and reveals `ambient_standby_group`:
    - **Rounded-capsule 7-segment `HH:MM`** centered at `y = 66` (`4 digits × 7 rounded lv_obj segments + 2 blinking/steady colon dots`, each digit `~56×96 px`, segment thickness `10 px`, radius `5 px`, active color `active_palette.accent_glow`, inactive dim ghost segments `0x162231` at low opacity for authentic Hi-Fi VFD look!).
    - **Date & Weekday** centered at `y = 178`: `"2026-12-22  Tue"` (`&lv_font_montserrat_16`, `UI_TEXT_SECONDARY`).
    - **Alarm Pill** centered at `y = 208`: `"Alarm 07:30 · Daily"` (warm gold tint when enabled, or `"Alarm Off"` muted; shows `"Snoozed · +5m"` when snoozed, `&lv_font_montserrat_14`).
    - **Top-right LAN hint** (`ambient_standby_lan`, `y = 10`, `&lv_font_montserrat_12`, muted) showing `"LAN 192.168.31.208"` when linked.
    - **Subtle bottom hint** (`y = 246`, `&lv_font_montserrat_12`, muted): `"Tap to open library"`.
  - **Auto-entry:** In `player_ui.c` (`PERSIST_SCREEN_TIMEOUT_AMBIENT`), allow entering `SCREEN_AMBIENT` after `AMBIENT_TIMEOUT_MS` (30 s) whenever `player.state == PLAYER_PLAYING || clock_summary.valid` (so stopped player transitions into the Bedside Clock automatically!).
  - **Tap behavior in Standby Clock:** Single tap exits cleanly back to `SCREEN_LIBRARY` (or shows `ambient_controls` if playing, preserving existing playing Ambient behavior).
- **Alarm Ringing Overlay (`alarm_banner` on `root`):**
  - Compact glass card (`pos (24, 46)`, `size (432, 64)`) shown whenever `alarm_ringing == true` and `active_screen != SCREEN_OTA && active_screen != SCREEN_USB`.
  - Displays `"ALARM 07:30"` + current track title on left, and two large touch targets on right: **[Snooze]** (`+5m`) and **[Dismiss]** (`Stop`).
- **Alarm Execution Ownership:**
  - `player_ui_task` owns `persist_state`, `AlarmClock`, library track resolution (choosing favorite / last / index track), backlight wake (`display_set_backlight(true)`), and `player_request(PLAYER_COMMAND_PLAY / VOLUME / PAUSE / STOP)` — preserving the single-owner UI/persist architecture!
  - `net_service` / `uart_cmd` read current alarm config/state via thread-safe `player_ui_get_alarm_snapshot()` and send updates/snooze/dismiss via `player_ui_set_alarm_config()` / `player_ui_request_action()`!

### 5.8 CLI (`app/uart_cmd.c`) & HTTP/Web UI (`middleware/net/net_http.c`, `app/net_service.c`, `tools/net/webui.html`)
- **CLI commands (all work identically over UART, TCP `2323`, and Web Console):**
  - `time` — print validity, UTC ISO-8601, local ISO-8601, TZ offset, time source (`NONE`/`SNTP`/`MANUAL`), RTC oscillator (`LSE`/`LSI`), SNTP state & server IP.
  - `time set <YYYY-MM-DD> <HH:MM:SS>` — parse local calendar time, convert to UTC using current `tz_offset_min`, call `rtc_clock_set_utc(..., RTC_TIME_SRC_MANUAL)`.
  - `time tz <+H|-H|+H:MM|-H:MM|minutes>` — set & persist `tz_offset_min` (`-720..+840`).
  - `time sync [auto|<ipv4>]` — optionally update persisted `ntp_server_ip` (`0` for `auto`) and trigger immediate SNTP sync.
  - `alarm` — print enabled, `HH:MM`, repeat, source, track index, volume, state (`IDLE`/`RINGING`/`SNOOZED`).
  - `alarm set <HH:MM> [once|daily|weekdays] [fav|last|<idx>] [vol]` — update & persist alarm config (also enables alarm).
  - `alarm on` / `alarm off` / `alarm snooze` / `alarm dismiss`.
  - `ui screen <lib|now|stats|ambient>` — switch active screen (lets Ambient clock mode be exercised/verified directly from CLI & tests).
- **HTTP REST additions (`net_http.c` & `net_service.c`):**
  - `GET /api/console?since=<seq>` -> `{"seq":N,"dropped":D,"text":"..."}`
  - `POST /api/console` (`{"cmd":"..."}`) -> `{"ok":true,"seq":N,"output":"..."}`
  - `GET /api/time` -> `{"valid":true,"utc":"...","local":"...","hhmm":"20:15","date":"2026-12-22","wday":2,"tzMin":480,"rtc":"LSE","src":"SNTP","sntp":"SYNCED","ntpIp":"203.107.6.88","customNtpIp":""}`
  - `POST /api/time` -> accepts any combination of `tzMin`, `epoch` (UTC seconds), `ntpIp` (`""` or IPv4), `sync: true` -> `{"ok":true}`
  - `GET /api/alarm` -> `{"enabled":true,"hour":7,"minute":30,"repeat":"daily","source":"fav","index":0,"volume":55,"state":"IDLE"}`
  - `POST /api/alarm` -> either `{"action":"snooze"|"dismiss"}` OR config fields (`enabled`, `hour`, `minute`, `repeat`, `source`, `index`, `volume`) -> `{"ok":true}`
  - Extend `GET /api/status` with `"clock":"20:15","clockValid":true,"alarmEnabled":true,"alarmTime":"07:30","alarmState":"IDLE"` and `GET /api/stats` with `"rtc":"LSE","sntp":"SYNCED","conClients":1`.
- **Web UI (`tools/net/webui.html`, packed via `tools/net/pack_webui.py`):**
  - 4 tabs: **Now Playing** | **Library** | **Console** | **System & OTA** (target gzipped asset `<= 9.5 KiB`, ~2.5 KiB over Phase 1's 6.87 KiB).
  - **Console tab:** Monospace live log viewer (1 s incremental poll via `GET /api/console?since=<seq>` while Console tab is open, capped DOM lines to 200 to stay smooth on mobile), Pause/Resume, Clear, quick-command chips (`status`, `net`, `time`, `alarm`, `version`), command input with Enter-to-send & Up/Down history.
  - **System & OTA tab:** Adds **Clock & Music Alarm** card above Diagnostics/OTA (displays live local `HH:MM:SS` + date + RTC/SNTP badge, TZ dropdown (`UTC-8..UTC+12` including `UTC+8`), **Sync NTP** button, Alarm enable switch, `HH:MM` time input, Repeat/Source/Track/Volume controls, **Save Alarm**, and live **Snooze / Dismiss** buttons whenever `alarmState` is `RINGING` or `SNOOZED`).

---

## 6. Build, Stack & Verification Plan

### Build & Static Analysis
- Add `stm32f7xx_hal_rtc.c` and `stm32f7xx_hal_rtc_ex.c` (`HAL` group), `bsp/rtc_clock.c` (`Board` group), `middleware/alarm_clock.c` (`Player UI and metadata` or `Application` group), `middleware/net/net_console.c` and `middleware/net/net_sntp.c` (`Net` group, `-Ohs`) to `iar/SY-RTOS-MP3Player.ewp` (both `Debug` and `Secure`).
- Update `iar/stack_usage.suc` with any new indirect call edges (`net_console`, `net_sntp`, `net_http` new routes) so IAR linker produces zero unknown indirect-call warnings and exact static stacks.
- Verify `Debug`, `SECoreBin`, `SBSFU`, and `Secure` compile with **0 errors, 0 warnings** (`--fpu=None`, `CCDiagWarnAreErr=1`), `.sdram` free `>= 102,400 B`, and signed `.sfb` passes `verify-image.py` (4-byte aligned).

### Host Unit Tests (MSVC C11 `/W4 /WX`, Debug & Release)
- `console_test.c`: Mirror ring wraparound, `dropped` counter, cursor snapping, non-blocking guarantee, early boot capture.
- `net_tcp_test.c`: Dual-listener routing (`80` + `2323`), per-listener quota isolation, `idle_timeout_ms == 0`, Console `takeover_on_full` anti-zombie reconnect.
- `net_console_test.c` (new, `Net` suite): Replay on connect, live streaming, dropped notice, Telnet IAC stripping (`WILL/WONT/DO/DONT/SB..SE`), CRLF/backspace/overflow line parsing, OTA pause/close.
- `net_dhcp_mdns_test.c`: DHCP Option 6 (`dns_ip`) and Option 42 (`ntp_ip`) parsing & reset on link-down.
- `net_sntp_test.c` (new, `Net` suite): DNS query encoding & compressed-label A-record decoding (incl. pointer-loop protection), SNTP v4 packet build/validation (mode/stratum/nonce/epoch rounding), full fallback cascade (custom -> Opt 42 -> DNS -> public IPs -> backoff), 6 h resync.
- `rtc_clock_test.c` (new, `Diagnostics` or `Net` suite): UTC <-> calendar <-> local time conversions (leap years 2000/2024/2028/2099, weekday, negative/positive/half-hour TZ offsets), warm-boot `BKP0R` sentinel preservation, LSE->LSI fallback.
- `alarm_clock_test.c` (new, `Storage` or `Ui` suite): Trigger once per minute, `once`/`daily`/`weekdays` filtering, 15 s linear volume fade-in, Snooze (+5 m), Dismiss, 30 m auto-stop, USB MSC/OTA suppression.
- `persist_store_test.c`: Backward-compatible unpack of legacy all-zero `reserved1[74]` records (defaults to `UTC+8`, alarm off, vol 55), round-trip save/load of TZ/alarm/custom NTP IP, invalid value rejection.
- `net_http_test.c`, `net_service_test.c`, `uart_cmd_test.c`, `player_ui_test.c`: New REST routes (`/api/console`, `/api/time`, `/api/alarm`), CLI commands (`time`, `alarm`, `ui screen ambient`), Ambient playing corner clock & standby 7-segment bedside clock switching, Alarm ringing banner Snooze/Dismiss.

### Live STM32F746G-Discovery Verification (Deployed via 100 Mbps LAN OTA!)
1. Build signed `v1.3.0-sec3.sfb` and deploy directly over **100 Mbps LAN OTA** onto the running `v1.2.1-sec3` board (`curl --data-binary @... http://mp3player.local/api/ota`).
2. **LAN Console cable-free test:** Connect via raw TCP (`mp3player.local:2323`), verify boot/ring replay + live 1 s `[mp3]/[ui]/[stack]/[net]` stream, send `version` (`1.3.0 sec=3`), `time`, `alarm`, `status`, verify zombie reconnect takeover works cleanly, and verify Web UI Console tab (`GET/POST /api/console`).
3. **SNTP + Hardware RTC test:** Verify `time` reports `valid=1`, `src=SNTP`, `rtc=LSE`, accurate `UTC+8` wall clock within ~1 s of PC time; verify warm software reboot (or LAN OTA re-flash) preserves RTC time immediately before SNTP resyncs.
4. **Ambient Clock + Live Music Alarm test:** Switch to Ambient while stopped (`ui screen ambient` + `stop`) and confirm large bedside clock renders cleanly; set an alarm 2 minutes ahead via `POST /api/alarm` (or Web UI), wait for real RTC trigger -> verify backlight wakes, audio starts playing with smooth fade-in (`underrun=0`, `ethErr=0`), verify `Snooze` pauses & re-rings, and verify `Dismiss` stops cleanly.

---

## 7. Left to the Builder
- Exact pixel coordinates/margins of the 7-segment digit bars inside `ambient_standby_group` (within `480×272` non-overlapping with date/alarm/LAN labels) and exact CSS styling of the new Web UI Console tab & Clock/Alarm card (within the `<= 9.5 KiB` gzip target).
- Exact `iar/stack_usage.suc` entries for any `-Ohs`-inlined callbacks discovered during IAR `Secure` linking.
- Whether `net_sntp` DNS helper stays static inside `middleware/net/net_sntp.c` or in a small helper `net_dns.c` (keeping it self-contained in `net_sntp.c` is simplest unless Phase 3/4 needs DNS too).
