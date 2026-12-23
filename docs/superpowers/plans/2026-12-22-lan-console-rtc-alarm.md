# Phase 2: LAN Remote Console, SNTP/RTC Clock & Music Alarm Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Add a cable-free dual-channel LAN Remote Console (raw TCP `2323` + Web Console), automatic SNTP/DNS time sync backed by the STM32F746 hardware LSE/LSI RTC, an Ambient playing/standby bedside clock, and a persisted fade-in music alarm — deployed and verified over 100 Mbps LAN OTA with zero bootloader changes.

**Architecture:** Tap `bsp/console.c` into a non-blocking 4 KiB SRAM1 ring buffer shared by a new `middleware/net/net_console.c` (served via multi-listener `NetTcp` port `2323`) and `/api/console` in `net_http.c`. Pair a hardware `bsp/rtc_clock.c` (32.768 kHz LSE + LSI fallback + `RTC->BKP0R` warm-reboot survival) with `middleware/net/net_sntp.c` (DHCP Opt 6/42 + embedded UDP DNS A-record + RFC 4330 SNTP cascade) and a pure-C11 `middleware/alarm_clock.c` owned by `player_ui_task` alongside backward-compatible `PersistRecord` storage.

**Tech Stack:** C11 (`--fpu=None`, integer-only, zero C heap, `CCDiagWarnAreErr=1`), IAR EWARM 9.1 (`Debug` & `Secure`), STM32CubeF7 HAL (`HAL_RTC`), LVGL 9.x (`DMA2D`/VSYNC), MSVC C11 `/W4 /WX` host tests, Python `pack_webui.py`, ST SBSFU 2.9.0 (`boot/` untouched).

**Spec:** [docs/superpowers/specs/2026-12-22-lan-console-rtc-alarm-design.md](../specs/2026-12-22-lan-console-rtc-alarm-design.md)

## Global Constraints

- Hardware target: STM32F746G-Discovery (`--fpu=None`, integer-only, zero `malloc`/`free` in `bsp/`, `middleware/`, `app/`).
- Do not modify `boot/` or any `third_party/*` submodule (`third_party/lvgl`, `third_party/stm32cubef7`, `third_party/sy-rtos`).
- Preserve `CCDiagWarnAreErr=1`, `--require_prototypes`, MSVC `/W4 /WX`, unique `.c` basenames per IAR `<group>`, and `-Ohs` (`CCAllowList` `11111110`, `CCOptLevel=3`, `CCOptLevelSlave=3`, `CCOptStrategy=2`) on `Net` group.
- Memory gates: `.sdram` free headroom `>= 102,400 B` (keep Phase 2 `.sdram` delta at `0 B`), `.dma` delta `0 B`, SRAM1 growth `<= ~7 KiB` (4 KiB console mirror MUST live in SRAM1 so pre-SDRAM `[boot]` banners are captured), Active Flash growth `<= ~20 KiB`, gzipped Web UI `<= 9.5 KiB`.
- `PersistRecord` must remain `PERSIST_VERSION = 1`, `sizeof(PersistRecord) == 2048U`, naturally aligned with zero implicit padding, and 100% backward-compatible with all-zero legacy `reserved1[74]` bytes.
- Never block `console_write()`, audio, SD, or LVGL UI on slow/stalled TCP peers, missing LSE crystal, or unreachable WAN/DNS/NTP servers; never trigger music alarms while USB MSC or LAN OTA is active.

## Review Focus

1. **Half-open zombie TCP Console socket after client sleep/drop:** A fresh `SYN` on port `2323` while the single Console slot is occupied must cleanly abort (`RST`) the stale session (`takeover_on_full = true`) and immediately serve the new client rather than staying permanently busy. *(Pinned in Task 2 `net_tcp_test.c` & `net_console_test.c`)*
2. **Telnet/PuTTY IAC control bytes (`0xFF 0xFB..0xFE xx`, `0xFF 0xFA ... 0xFF 0xF0`) prepended to commands:** Must be stripped transparently by `net_console` before `uart_cmd_process_line()` sees the line so `telnet mp3player.local 2323` executes commands cleanly. *(Pinned in Task 2 `net_console_test.c`)*
3. **Malformed or cyclic DNS compression pointers (`0xC0 0x0C` self-loop, truncated answer) in UDP port 53 replies:** Must fail boundedly (`<= 16` hops, no OOB read) without stalling `status_report_task`, advancing smoothly to the next SNTP fallback server. *(Pinned in Task 3 `net_sntp_test.c`)*
4. **Leap-day, year-end, and negative-TZ date/weekday rollovers (`2024-02-29`, `2026-12-31 23:30 UTC @ +8h`, `2026-01-01 01:00 UTC @ -5h`):** Must compute exact local date and weekday (`0=Sun..6=Sat`) so `weekdays` alarms fire accurately on Mon–Fri. *(Pinned in Task 4 `rtc_clock_test.c` & Task 5 `alarm_clock_test.c`)*
5. **Legacy Phase 1 persisted settings record (`reserved1[74] == 0`) & alarm suppression during USB MSC/LAN OTA:** Legacy flash records must unpack cleanly with defaults (`tz=+480`, alarm disabled `07:30 daily fav vol=55`, `ntp_server_ip=0`) preserving all favorites, and USB MSC or active LAN OTA must immediately suppress/silence any alarm without touching playback/QSPI. *(Pinned in Task 5 `persist_store_test.c` & `alarm_clock_test.c`, Task 7 `player_ui_test.c`)*

---

## File Map

| Module / Responsibility | Files |
| --- | --- |
| Console 4 KiB SRAM1 log mirror | `bsp/console.h`, `bsp/console.c`, `tests/console_test.c` |
| Multi-listener TCP + Raw TCP `2323` Console | `middleware/net/net_tcp.h/.c`, `middleware/net/net_console.h/.c`, `tests/net_tcp_test.c`, `tests/net_console_test.c` |
| DHCP Opt 6/42 + UDP DNS/SNTP client | `middleware/net/net_dhcp.h/.c`, `middleware/net/net_sntp.h/.c`, `tests/net_dhcp_mdns_test.c`, `tests/net_sntp_test.c` |
| STM32F746 Hardware RTC BSP + pure-C11 calendar | `middleware/calendar_time.h/.c`, `bsp/rtc_clock.h/.c`, `config/stm32f7xx_hal_conf.h`, `tests/fakes/stm32f7xx_hal.h`, `tests/rtc_clock_test.c` |
| Backward-compatible persistence + Alarm state machine | `middleware/persist_store.h/.c`, `middleware/alarm_clock.h/.c`, `tests/persist_store_test.c`, `tests/alarm_clock_test.c` |
| HTTP `/api/console`, `/api/time`, `/api/alarm` + Web UI | `middleware/net/net_http.h/.c`, `tools/net/webui.html`, `middleware/net/net_webui_asset.h`, `tests/net_http_test.c` |
| Ambient Clock (corner + 7-seg standby) & Alarm UI | `app/player_ui.h/.c`, `tests/player_ui_test.c` |
| App wiring (`main.c`, `uart_cmd.c`, `net_service.c`) | `app/main.c`, `app/uart_cmd.c`, `app/net_service.h/.c`, `tests/uart_cmd_test.c`, `tests/net_service_test.c` |
| IAR build, stack analysis & live hardware docs | `iar/SY-RTOS-MP3Player.ewp`, `iar/stack_usage.suc`, `tests/run-host.ps1`, `docs/sbsfu-uart-update.md` |

---

### Task 1: Non-Blocking 4 KiB Console Log Mirror

**Files:**
- Modify: `bsp/console.h`
- Modify: `bsp/console.c`
- Modify: `tests/console_test.c`

**Interfaces:**
- Consumes: existing `console_write(const unsigned char *bytes, size_t count)` in `bsp/console.c`.
- Produces (in `bsp/console.h`):
  - `#define CONSOLE_MIRROR_CAPACITY 4096U`
  - `uint32_t console_mirror_head_seq(void);`
  - `size_t console_mirror_read(uint32_t *cursor, uint8_t *dst, size_t cap, uint32_t *dropped_out);`
  - `void console_mirror_reset(void);`

- [ ] **Step 1: Add failing mirror ring tests in `tests/console_test.c`**

Add tests exercising:
1. `console_mirror_reset()` followed by pre-`console_enable_task_tx()` `console_write()` captures early `[boot]` bytes into the mirror ring; `console_mirror_head_seq()` matches total bytes written and `console_mirror_read(&cur, buf, sizeof buf, &dropped)` returns exact bytes with `dropped == 0`.
2. Writing `6000` bytes (exceeding `CONSOLE_MIRROR_CAPACITY = 4096`) wraps cleanly: reading from `cursor = 0` snaps `cursor` forward, sets `dropped == 6000 - 4096`, and returns the newest `4096` bytes verbatim without corrupting boundaries.
3. Transient UART TX failure (mock `HAL_UART_Transmit` returning `HAL_ERROR`) still mirrors the attempted bytes and leaves `console_write()` returning `false` as before.
4. `cursor == head` returns `0` with `dropped == 0`; `cap == 0` or `NULL` cursor/dst returns `0` safely without mutating state.

- [ ] **Step 2: Run console test to verify RED**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Diagnostics -Case console`
Expected: FAIL (compile error: undeclared `console_mirror_*`).

- [ ] **Step 3: Implement 4 KiB SRAM1 non-blocking mirror ring in `bsp/console.h` and `bsp/console.c`**

- Declare `#define CONSOLE_MIRROR_CAPACITY 4096U`, `console_mirror_head_seq`, `console_mirror_read`, `console_mirror_reset` in `bsp/console.h`.
- In `bsp/console.c`: add `static uint8_t mirror_ring[CONSOLE_MIRROR_CAPACITY];`, `static volatile uint32_t mirror_write_seq;`, `static volatile uint32_t mirror_stored;`.
- Add helper `mirror_append(const uint8_t *bytes, size_t count)` guarded by `__disable_irq()` / `__set_PRIMASK(mask)`: copies in at most two `memcpy` segments modulo `4096` (if `count >= 4096`, advances `mirror_write_seq += (uint32_t)count`, copies only the last `4096` bytes, sets `mirror_stored = 4096`).
- Call `mirror_append(bytes, count)` inside `console_write()` after argument/context/ready checks and before locking/UART TX so mirroring never blocks and captures even failed-UART lines.
- Implement `console_mirror_read()`: under PRIMASK lock, compute `head = mirror_write_seq`, `stored = mirror_stored`, `tail = head - stored`; using unsigned wrap-safe arithmetic (`uint32_t lag = head - *cursor`), if `lag > stored`, set `dropped = lag - stored`, `*cursor = tail`, `lag = stored`; copy `n = min(cap, lag)` bytes across wrap boundary, advance `*cursor += (uint32_t)n`, release PRIMASK, write `*dropped_out` if non-NULL, return `n`.

- [ ] **Step 4: Run console test (Debug & Release) to verify GREEN**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Diagnostics -Case console -Configuration Debug; powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Diagnostics -Case console -Configuration Release`
Expected: PASS in both configurations with 0 warnings.

- [ ] **Step 5: Commit**

```powershell
git add bsp/console.h bsp/console.c tests/console_test.c
git commit -m "feat(bsp): add non-blocking 4 KiB SRAM1 console log mirror ring"
```

---

### Task 2: Multi-Listener TCP & Raw TCP `2323` LAN Console Engine

**Files:**
- Modify: `middleware/net/net_tcp.h`
- Modify: `middleware/net/net_tcp.c`
- Create: `middleware/net/net_console.h`
- Create: `middleware/net/net_console.c`
- Modify: `tests/net_tcp_test.c`
- Create: `tests/net_console_test.c`
- Modify: `tests/run-host.ps1` (add `net-console` to `Net` suite)

**Interfaces:**
- Consumes: `NetCore`, `NetTcp`, `NetTcpCallbacks`.
- Produces in `middleware/net/net_tcp.h`:
  - `#define NET_TCP_MAX_CONNS 5U`
  - `#define NET_TCP_MAX_LISTENERS 2U`
  - `bool net_tcp_add_listener(NetTcp *tcp, uint16_t port, uint8_t max_conns, uint32_t idle_timeout_ms, bool takeover_on_full, const NetTcpCallbacks *cbs, void *app_ctx);`
  - `void net_tcp_close_listener_conns(NetTcp *tcp, uint16_t port, uint32_t now_ms);`
  - Existing `net_tcp_init(tcp, core, listen_port, cbs, app_ctx)` preserved unchanged (registers listener 0 with `max_conns = 4U`, `idle_timeout_ms = NET_TCP_IDLE_TIMEOUT_MS`, `takeover_on_full = false`).
- Produces in `middleware/net/net_console.h`:
  - `#define NET_CONSOLE_PORT 2323U`
  - `#define NET_CONSOLE_LINE_MAX 256U`
  - `#define NET_CONSOLE_REPLAY_BYTES 2048U`
  - `typedef struct { uint32_t (*mirror_head_seq)(void *ctx); size_t (*mirror_read)(void *ctx, uint32_t *cursor, uint8_t *dst, size_t cap, uint32_t *dropped_out); void (*exec_line)(void *ctx, const char *line); } NetConsoleOps;`
  - `void net_console_init(NetConsole *con, NetTcp *tcp, const NetConsoleOps *ops, void *ops_ctx);`
  - `const NetTcpCallbacks *net_console_tcp_callbacks(void);`
  - `void net_console_poll(NetConsole *con, uint32_t now_ms);`
  - `void net_console_set_ota_active(NetConsole *con, bool active, uint32_t now_ms);`
  - `uint32_t net_console_client_count(const NetConsole *con);`

- [ ] **Step 1: Add failing multi-listener & takeover tests to `tests/net_tcp_test.c` and create `tests/net_console_test.c` + wire `net-console` in `tests/run-host.ps1`**

In `tests/net_tcp_test.c`, add tests verifying:
1. Two listeners (`80` with `max_conns=4`, `2323` with `max_conns=1, idle_timeout_ms=0, takeover_on_full=true`) route `SYN`/data/close to independent callback sets; 4 active port-`80` connections still allow a port-`2323` connection (total 5) and a 5th port-`80` `SYN` gets `RST` without disturbing port `2323`.
2. Port `2323` connection with `idle_timeout_ms == 0` survives `60,000 ms` of idle ticks without closing.
3. **[Review Focus #1]** When port `2323` already has 1 active connection (simulating a sleeping/half-open peer) and a new `SYN` arrives from another client IP/port, `net_tcp` aborts the old connection (`RST` + `on_close(aborted=true)`) and completes handshake with the new client.
4. `net_tcp_close_listener_conns(tcp, 2323, now_ms)` closes only port-`2323` connections while leaving port-`80` connections intact.

In `tests/net_console_test.c`, add tests verifying:
1. Connect on port `2323` sends greeting `"[netcon] connected (mp3player)\r\n"` + replays up to `NET_CONSOLE_REPLAY_BYTES` (`2048 B`) from the mock mirror ring, then streams newly appended mirror lines via `net_console_poll()` and `on_tx_ready`.
2. Mirror overflow emits `"[netcon] dropped <N> bytes\r\n"` before resuming live data.
3. **[Review Focus #2]** Telnet IAC sequences (`0xFF 0xFB 0x01`, `0xFF 0xFD 0x1F`, `0xFF 0xFA 0x18 0x00 0xFF 0xF0`) mixed before/inside `"status\r\n"` are stripped cleanly so `exec_line` receives exact `"status"`.
4. Backspace (`0x08`/`0x7F`), CRLF/LF endings, empty lines (ignored), and >255-byte overflow lines (flushed to next `\n` without invoking `exec_line` with garbage).
5. `net_console_set_ota_active(con, true, now_ms)` closes the active TCP console session and rejects new connects until `false`; zombie reconnect takeover via new `SYN` resets `rx_len`/IAC state cleanly and replays fresh ring tail.

- [ ] **Step 2: Run `net-tcp` and `net-console` tests to verify RED**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net -Case net-tcp; powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net -Case net-console`
Expected: FAIL (missing `net_tcp_add_listener` / `net_console.c`).

- [ ] **Step 3: Implement multi-listener `NetTcp` (`net_tcp.h/.c`) and `NetConsole` (`net_console.h/.c`)**

- In `net_tcp.h/.c`: store `NetTcpListener listeners[NET_TCP_MAX_LISTENERS]` and `uint8_t listener_idx` on `NetTcpConn`. Dispatch all callbacks via `tcp->listeners[conn->listener_idx]`. Skip idle-timeout check when `conn->idle_timeout_ms == 0U`. On `SYN` for a matching listener: count active non-CLOSED/non-TIME_WAIT connections for that listener; if `count >= listener->max_conns` and `listener->takeover_on_full`, abort the oldest connection for that listener (sending `RST` + calling `on_close(..., true)`) before allocating the slot. Implement `net_tcp_close_listener_conns()`.
- In `net_console.h/.c`: keep all state in `NetConsole` (zero heap, ~1.5 KiB struct: `tx_buf[1024]`, `rx_line[256]`, `cursor`, `iac_state`, `rx_overflow`, `greeting_pending`, `ota_paused`, `conn`). Implement Telnet IAC state machine (`IAC_NORMAL`, `IAC_CMD`, `IAC_OPT`, `IAC_SB`, `IAC_SB_IAC`), non-blocking `pump_tx()` called from `on_accept`, `on_tx_ready`, and `net_console_poll()`.

- [ ] **Step 4: Run `net-tcp`, `net-console`, and `net-http` tests (Debug & Release) to verify GREEN**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net -Configuration Debug; powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net -Configuration Release`
Expected: PASS (all existing + new `Net` tests green, 0 warnings).

- [ ] **Step 5: Commit**

```powershell
git add middleware/net/net_tcp.h middleware/net/net_tcp.c middleware/net/net_console.h middleware/net/net_console.c tests/net_tcp_test.c tests/net_console_test.c tests/run-host.ps1
git commit -m "feat(net): add multi-listener TCP and raw port-2323 LAN console"
```

---

### Task 3: DHCP Options 6 & 42 + Zero-Heap UDP DNS & SNTP Client

**Files:**
- Modify: `middleware/net/net_dhcp.h`
- Modify: `middleware/net/net_dhcp.c`
- Create: `middleware/net/net_sntp.h`
- Create: `middleware/net/net_sntp.c`
- Modify: `tests/net_dhcp_mdns_test.c`
- Create: `tests/net_sntp_test.c`
- Modify: `tests/run-host.ps1` (add `net-sntp` to `Net` suite)

**Interfaces:**
- Consumes: `NetCore` (`net_core_register_udp`, `net_core_send_udp`, `net_be16/32`, `net_put_be16/32`).
- Produces in `middleware/net/net_dhcp.h`:
  - `uint32_t net_dhcp_dns_ip(const NetDhcp *dhcp);`
  - `uint32_t net_dhcp_ntp_ip(const NetDhcp *dhcp);`
- Produces in `middleware/net/net_sntp.h`:
  - `#define NET_SNTP_CLIENT_PORT 49152U`
  - `#define NET_DNS_CLIENT_PORT  49153U`
  - `#define NET_SNTP_SERVER_PORT 123U`
  - `#define NET_DNS_SERVER_PORT  53U`
  - `typedef enum { NET_SNTP_IDLE = 0, NET_SNTP_DNS_QUERY, NET_SNTP_QUERYING, NET_SNTP_SYNCED, NET_SNTP_BACKOFF } NetSntpState;`
  - `typedef void (*NetSntpSyncFn)(void *ctx, uint32_t utc_epoch, uint32_t server_ip);`
  - `void net_sntp_init(NetSntp *sntp, NetCore *core, uint32_t seed, NetSntpSyncFn on_sync, void *ctx);`
  - `void net_sntp_set_servers(NetSntp *sntp, uint32_t custom_ntp_ip, uint32_t dhcp_ntp_ip, uint32_t dhcp_dns_ip);`
  - `void net_sntp_set_manual_hold(NetSntp *sntp, bool hold);`
  - `void net_sntp_on_network(NetSntp *sntp, bool bound, bool link_up, uint32_t now_ms);`
  - `void net_sntp_request_sync(NetSntp *sntp, uint32_t now_ms);` (explicit user sync: clears `manual_hold` and starts cascade immediately if network is usable)
  - `void net_sntp_tick(NetSntp *sntp, uint32_t now_ms);`
  - `NetSntpState net_sntp_state(const NetSntp *sntp);`
  - `const char *net_sntp_state_name(NetSntpState state);`
  - `uint32_t net_sntp_last_server_ip(const NetSntp *sntp);`

- [ ] **Step 1: Add failing Option 6/42 tests to `tests/net_dhcp_mdns_test.c` and create `tests/net_sntp_test.c` + wire `net-sntp` in `tests/run-host.ps1`**

In `tests/net_dhcp_mdns_test.c`, add assertions that:
1. Outgoing `DHCP_OPT_PARAM_LIST` includes options `1, 3, 6, 42`.
2. DHCP ACK carrying Option `6` (8 bytes: two DNS IPs) and Option `42` (4 bytes: NTP IP) stores the first IPv4 of each (`net_dhcp_dns_ip()`, `net_dhcp_ntp_ip()`), ignores malformed lengths (`opt_len < 4` or `opt_len % 4 != 0`), and clears both to `0` on link-down.

In `tests/net_sntp_test.c`, add tests verifying:
1. Full 6-tier cascade order: custom static NTP IP -> DHCP Option `42` NTP IP -> DNS lookup `"ntp.aliyun.com"` via `dhcp_dns_ip` -> DNS lookup `"pool.ntp.org"` via `dhcp_dns_ip` -> direct `203.107.6.88` -> direct `162.159.200.1` -> `NET_SNTP_BACKOFF` (`15 min` retry).
2. Valid RFC 4330 SNTP v4 reply (`mode=4, stratum=2`, matching 64-bit `Originate Timestamp` nonce, `tx_frac >= 0x80000000` rounds up by 1 s) invokes `on_sync(utc_epoch, server_ip)`, transitions to `NET_SNTP_SYNCED`, and triggers automatic resync at `+6 hours` (`21,600,000 ms`).
3. Invalid SNTP replies (wrong `originate_ts` nonce, `stratum == 0` Kiss-o'-Death, `mode != 4`, `len < 48`, timestamp before 2024-01-01) are ignored cleanly.
4. Valid DNS A-record response with compressed name pointer (`0xC0 0x0C`) extracts IPv4 and immediately sends SNTP query to that resolved IP.
5. **[Review Focus #3]** Malformed DNS replies (cyclic self-pointing compression pointer `0xC0 0x0C` at offset `12`, pointer past end of packet, `RCODE != 0`, truncated RR) do not infinite-loop or read OOB, and allow timeout/advance to the next cascade entry.
6. `net_sntp_set_manual_hold(sntp, true)` cancels any in-flight query and suppresses automatic DHCP-bind/backoff/6-hour syncs until `net_sntp_request_sync()` explicitly clears the hold.

- [ ] **Step 2: Run `net-dhcp-mdns` and `net-sntp` to verify RED**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net -Case net-dhcp-mdns; powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net -Case net-sntp`
Expected: FAIL.

- [ ] **Step 3: Implement DHCP Option 6/42 parsing and `middleware/net/net_sntp.h/.c`**

- In `net_dhcp.h/.c`: add `dns_ip`, `ntp_ip`, Option `42` in `DHCP_OPT_PARAM_LIST`, parse Option `6` and Option `42` in `parse_options()`, clear on link down / `start_selecting()`.
- In `net_sntp.h/.c`: implement DNS A-record encoder/decoder (with `max_hops = 16U` pointer guard and strict bounds checks), SNTP v4 request/reply validator (`NTP_EPOCH_DELTA = 2208988800U`, `MIN_VALID_UNIX = 1704067200U`), 6-tier candidate machine (`2500 ms` timeout, 1 retry per step), `15 min` backoff, `6 hour` resync, and `manual_hold` flag.

- [ ] **Step 4: Run `Net` suite (Debug & Release) to verify GREEN**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net -Configuration Debug; powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net -Configuration Release`
Expected: PASS (0 warnings).

- [ ] **Step 5: Commit**

```powershell
git add middleware/net/net_dhcp.h middleware/net/net_dhcp.c middleware/net/net_sntp.h middleware/net/net_sntp.c tests/net_dhcp_mdns_test.c tests/net_sntp_test.c tests/run-host.ps1
git commit -m "feat(net): parse DHCP DNS/NTP options and add zero-heap UDP DNS/SNTP client"
```

---

### Task 4: STM32F746 Hardware RTC BSP & Pure-Integer Calendar Math

**Files:**
- Modify: `config/stm32f7xx_hal_conf.h` (enable `HAL_RTC_MODULE_ENABLED` and include `stm32f7xx_hal_rtc.h`)
- Create: `middleware/calendar_time.h` (pure C11 zero-HAL Gregorian `2000..2099` math, shared by `rtc_clock.c`, `uart_cmd.c`, `net_service.c`, and host tests)
- Create: `middleware/calendar_time.c`
- Create: `bsp/rtc_clock.h`
- Create: `bsp/rtc_clock.c`
- Modify: `tests/fakes/stm32f7xx_hal.h` (add `#ifdef TEST_RTC_CLOCK` HAL RTC/PWR/RCC fakes)
- Create: `tests/rtc_clock_test.c`
- Modify: `tests/run-host.ps1` (add `rtc-clock` to `Diagnostics` suite, compiling `tests\rtc_clock_test.c`, `bsp\rtc_clock.c`, `middleware\calendar_time.c`)

**Interfaces:**
- Consumes: STM32CubeF7 `HAL_RTC_*`, `HAL_PWR_EnableBkUpAccess()`, `RCC->BDCR`, `RTC->BKP0R`/`BKP1R`.
- Produces in `middleware/calendar_time.h`:
  - `#define RTC_CLOCK_TZ_MIN_OFFSET (-720)`
  - `#define RTC_CLOCK_TZ_MAX_OFFSET (840)`
  - `#define RTC_CLOCK_DEFAULT_TZ_MIN (480)` (`UTC+8`)
  - `typedef struct { uint16_t year; uint8_t month; uint8_t day; uint8_t hour; uint8_t minute; uint8_t second; uint8_t weekday; /* 0=Sun..6=Sat */ } RtcDateTime;`
  - `bool calendar_utc_to_datetime(uint32_t utc_epoch, RtcDateTime *out);`
  - `bool calendar_datetime_to_utc(const RtcDateTime *dt, uint32_t *utc_epoch_out);`
  - `bool calendar_utc_to_local(uint32_t utc_epoch, int16_t tz_offset_min, RtcDateTime *out);`
  - `bool calendar_local_to_utc(const RtcDateTime *local_dt, int16_t tz_offset_min, uint32_t *utc_epoch_out);`
  - `const char *calendar_weekday_short(uint8_t weekday);` (`"Sun"`..`"Sat"`)
- Produces in `bsp/rtc_clock.h` (includes `calendar_time.h`):
  - `typedef enum { RTC_OSC_NONE = 0, RTC_OSC_LSE = 1, RTC_OSC_LSI = 2 } RtcOscSource;`
  - `typedef enum { RTC_TIME_SRC_NONE = 0, RTC_TIME_SRC_SNTP = 1, RTC_TIME_SRC_MANUAL = 2 } RtcTimeSource;`
  - `typedef struct { bool ready; bool valid; RtcOscSource osc; RtcTimeSource time_source; uint32_t set_count; uint32_t hal_status; } RtcClockDiagnostics;`
  - `bool rtc_clock_init(void);`
  - `bool rtc_clock_is_valid(void);`
  - `bool rtc_clock_set_utc(uint32_t utc_epoch, RtcTimeSource src);`
  - `bool rtc_clock_get_utc(uint32_t *utc_epoch_out);`
  - `void rtc_clock_get_diagnostics(RtcClockDiagnostics *out);`
  - `const char *rtc_clock_osc_name(RtcOscSource osc);`
  - `const char *rtc_clock_source_name(RtcTimeSource src);`

- [ ] **Step 1: Create failing `tests/rtc_clock_test.c` and register `rtc-clock` in `tests/run-host.ps1` + HAL stubs in `tests/fakes/stm32f7xx_hal.h`**

Tests in `tests/rtc_clock_test.c`:
1. **[Review Focus #4]** Pure calendar/epoch math exactness: `2000-01-01 00:00:00` (Sat `6`, epoch `946684800`), `2024-02-29 23:59:59` (Thu `4`, leap day), `2026-12-22 12:15:00` (Tue `2`), `2099-12-31 23:59:59` (Thu `4`), round-trip `calendar_utc_to_datetime` <-> `calendar_datetime_to_utc`, invalid dates rejected (`2025-02-29`, `month=13`, `hour=24`, `year=1999`, `year=2100`).
2. **[Review Focus #4]** Local timezone rollovers: `2026-12-31 23:30:00 UTC` at `+480` (`UTC+8`) -> `2027-01-01 07:30:00` Fri (`5`); `2026-01-01 01:00:00 UTC` at `-300` (`UTC-5`) -> `2025-12-31 20:00:00` Wed (`3`); half-hour TZ `+330` (`UTC+5:30`); out-of-range TZ (`-721`, `+841`) rejected.
3. Cold boot LSE init success (`osc == RTC_OSC_LSE`, `valid == false`), then `rtc_clock_set_utc(..., RTC_TIME_SRC_SNTP)` writes `BKP0R == 0x53595231U` and `BKP1R == RTC_TIME_SRC_SNTP`, and `rtc_clock_get_utc()` reads back exact epoch (verifying fake `HAL_RTC_GetTime()` is always followed by `HAL_RTC_GetDate()`!).
4. Warm reboot path: re-calling `rtc_clock_init()` when `BKP0R == 0x53595231U` and `RCC_BDCR_RTCEN` is set does NOT reset calendar registers, preserves `valid == true` and `time_source == RTC_TIME_SRC_MANUAL`.
5. Cold boot LSE timeout fallback: fake LSE never becomes ready -> automatically falls back to LSI (`osc == RTC_OSC_LSI`, `ready == true`) without hanging.

- [ ] **Step 2: Run `rtc-clock` test to verify RED**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Diagnostics -Case rtc-clock`
Expected: FAIL (missing `bsp/rtc_clock.c` / `middleware/calendar_time.c`).

- [ ] **Step 3: Enable `HAL_RTC_MODULE_ENABLED` in `config/stm32f7xx_hal_conf.h` and implement `middleware/calendar_time.h/.c` + `bsp/rtc_clock.h/.c`**

- Implement pure integer Gregorian civil-from-days / days-from-civil (`2000..2099`) in `middleware/calendar_time.h/.c` with zero HAL dependencies.
- Implement `bsp/rtc_clock.h/.c`: `HAL_RTC_Init()` with LSE (`127, 255`, 500 ms `HAL_GetTick()` wait) -> LSI fallback (`127, 249`, 100 ms wait), warm-reboot detection via `RTC->BKP0R == 0x53595231U` and `(RCC->BDCR & RCC_BDCR_RTCEN) != 0U`, PRIMASK-serialized `HAL_RTC_GetTime()` + `HAL_RTC_GetDate()` (binary format `RTC_FORMAT_BIN`, `RTC_HOURFORMAT_24`), and `RTC->BKP1R` storage of `RtcTimeSource`.
- Note on `HAL_RTC` `WeekDay`: CubeF7 `RTC_DateTypeDef.WeekDay` uses `1=Mon..7=Sun`; convert cleanly to/from `RtcDateTime.weekday` (`0=Sun..6=Sat`).

- [ ] **Step 4: Run `rtc-clock` test (Debug & Release) to verify GREEN**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Diagnostics -Case rtc-clock -Configuration Debug; powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Diagnostics -Case rtc-clock -Configuration Release`
Expected: PASS (0 warnings).

- [ ] **Step 5: Commit**

```powershell
git add config/stm32f7xx_hal_conf.h middleware/calendar_time.h middleware/calendar_time.c bsp/rtc_clock.h bsp/rtc_clock.c tests/fakes/stm32f7xx_hal.h tests/rtc_clock_test.c tests/run-host.ps1
git commit -m "feat(bsp): add STM32F746 hardware RTC driver with LSE/LSI fallback and integer calendar"
```

---

### Task 5: Backward-Compatible `PersistRecord` Extensions & Music Alarm State Machine

**Files:**
- Modify: `middleware/persist_store.h`
- Modify: `middleware/persist_store.c`
- Modify: `tests/persist_store_test.c`
- Create: `middleware/alarm_clock.h`
- Create: `middleware/alarm_clock.c`
- Create: `tests/alarm_clock_test.c`
- Modify: `tests/run-host.ps1` (add `alarm-clock` to `Storage` suite)

**Interfaces:**
- Consumes: `RtcDateTime` (from `bsp/rtc_clock.h`, or self-contained hour/minute/weekday/year/month/day fields passed to `alarm_clock_tick` so `alarm_clock` has zero HAL dependency).
- Produces in `middleware/persist_store.h`:
  - `#define PERSIST_DEFAULT_TZ_MIN 480`
  - `#define PERSIST_MIN_TZ_MIN (-720)`
  - `#define PERSIST_MAX_TZ_MIN 840`
  - `#define PERSIST_TIME_FLAG_TZ_VALID 0x01U`
  - `#define PERSIST_DEFAULT_ALARM_HOUR 7U`
  - `#define PERSIST_DEFAULT_ALARM_MINUTE 30U`
  - `#define PERSIST_DEFAULT_ALARM_VOLUME 55U`
  - `#define PERSIST_MIN_ALARM_VOLUME 10U`
  - Naturally-aligned `PersistRecord` fields at offset `1970..1985` + `reserved1[58]` at `1986` (`sizeof == 2048U`, zero implicit padding), plus corresponding fields in `PersistState` (`tz_offset_min`, `ntp_server_ip`, `alarm_enabled`, `alarm_hour`, `alarm_minute`, `alarm_repeat`, `alarm_source`, `alarm_volume`, `alarm_track_index`).
- Produces in `middleware/alarm_clock.h`:
  - `typedef enum { ALARM_REPEAT_ONCE = 0, ALARM_REPEAT_DAILY = 1, ALARM_REPEAT_WEEKDAYS = 2 } AlarmRepeat;`
  - `typedef enum { ALARM_SOURCE_FAVORITES = 0, ALARM_SOURCE_LAST_TRACK = 1, ALARM_SOURCE_TRACK_INDEX = 2 } AlarmSource;`
  - `typedef enum { ALARM_STATE_IDLE = 0, ALARM_STATE_RINGING = 1, ALARM_STATE_SNOOZED = 2 } AlarmState;`
  - `typedef enum { ALARM_ACTION_NONE = 0, ALARM_ACTION_TRIGGER, ALARM_ACTION_RESUME_OR_PLAY, ALARM_ACTION_SET_VOLUME, ALARM_ACTION_REPLAY, ALARM_ACTION_PAUSE, ALARM_ACTION_STOP } AlarmActionKind;`
  - `typedef struct { bool enabled; uint8_t hour; uint8_t minute; uint8_t repeat; uint8_t source; uint8_t volume; uint16_t track_index; } AlarmConfig;`
  - `typedef struct { AlarmActionKind kind; uint8_t volume; bool restore_audio; bool restore_muted; bool persist_config; } AlarmAction;`
  - `void alarm_clock_init(AlarmClock *alarm, const AlarmConfig *cfg);`
  - `bool alarm_clock_set_config(AlarmClock *alarm, const AlarmConfig *cfg);`
  - `bool alarm_clock_config_valid(const AlarmConfig *cfg);`
  - `AlarmAction alarm_clock_tick(AlarmClock *alarm, uint32_t elapsed_ms, uint32_t utc_epoch, uint16_t local_year, uint8_t local_month, uint8_t local_day, uint8_t local_hour, uint8_t local_minute, uint8_t local_weekday, bool rtc_valid, bool suppressed, uint8_t current_volume, bool current_muted);`
  - `AlarmAction alarm_clock_on_track_end(AlarmClock *alarm);`
  - `AlarmAction alarm_clock_snooze(AlarmClock *alarm, uint32_t utc_epoch);`
  - `AlarmAction alarm_clock_dismiss(AlarmClock *alarm);`
  - `AlarmAction alarm_clock_on_manual_transport(AlarmClock *alarm, bool stopping);`
  - `void alarm_clock_on_manual_volume(AlarmClock *alarm);`
  - `AlarmState alarm_clock_state(const AlarmClock *alarm);`
  - `const char *alarm_clock_state_name(AlarmState state);`
  - `const char *alarm_clock_repeat_name(uint8_t repeat);`
  - `const char *alarm_clock_source_name(uint8_t source);`

- [ ] **Step 1: Add failing persistence backward-compat tests in `tests/persist_store_test.c` and create `tests/alarm_clock_test.c` + wire `alarm-clock` in `tests/run-host.ps1`**

In `tests/persist_store_test.c`:
1. **[Review Focus #5]** Construct a genuine legacy Phase 1 `PersistRecord` with bytes `1970..2043` all `0x00` and valid CRC32; verify `persist_load()` succeeds, preserves favorites/volume, and unpacks defaults: `tz_offset_min == 480`, `alarm_enabled == 0`, `alarm_hour == 7`, `alarm_minute == 30`, `alarm_repeat == 1` (`daily`), `alarm_source == 0` (`fav`), `alarm_volume == 55`, `ntp_server_ip == 0`.
2. Explicit `tz_offset_min == 0` (`UTC+0`) saves with `PERSIST_TIME_FLAG_TZ_VALID` and loads back as `0` (NOT overwritten to `+480`!).
3. Round-trip save/load of custom TZ (`-300`), `ntp_server_ip` (`0xCB6B0658`), alarm enabled `06:45 weekdays index=42 vol=70`; reject invalid `tz_offset_min` (`841`), `alarm_hour` (`24`), `alarm_minute` (`60`), `alarm_repeat` (`3`), `alarm_source` (`3`), `alarm_volume` (`101` or `1..9`), nonzero `alarm_reserved`.

In `tests/alarm_clock_test.c`:
1. Matches exact `HH:MM` once per minute (repeated ticks in same minute do NOT re-trigger after dismiss).
2. `ALARM_REPEAT_ONCE` sets `persist_config = true` and `enabled = false` on trigger; `ALARM_REPEAT_WEEKDAYS` fires Mon–Fri (`weekday 1..5`) and skips Sat (`6`) & Sun (`0`); `ALARM_REPEAT_DAILY` fires every day.
3. 15-second linear fade-in: starts at `min(10, target_vol)`, emits ascending `ALARM_ACTION_SET_VOLUME` steps reaching `target_vol` at `15,000 ms`, never exceeds `target_vol`, and restores `pre_alarm_volume` / `pre_alarm_muted` on `Dismiss` or `30 min` (`1,800,000 ms`) auto-stop.
4. `alarm_clock_on_track_end()` returns `ALARM_ACTION_REPLAY` while `RINGING` and `ALARM_ACTION_NONE` otherwise.
5. `alarm_clock_snooze()` emits `ALARM_ACTION_PAUSE`, enters `SNOOZED`, and after `+300 s` emits `ALARM_ACTION_RESUME_OR_PLAY` with a fresh 15 s fade-in.
6. Manual transport while `RINGING`/`SNOOZED` dismisses alarm (`stopping=true` restores pre-alarm audio; `stopping=false` cancels fade without stopping playback); `alarm_clock_on_manual_volume()` cancels fade and skips volume restore on dismiss.
7. **[Review Focus #5]** `suppressed == true` (USB MSC / LAN OTA) prevents trigger when `IDLE` and immediately stops & restores audio if already `RINGING`.

- [ ] **Step 2: Run `persist-store` and `alarm-clock` tests to verify RED**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Storage -Case persist-store; powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Storage -Case alarm-clock`
Expected: FAIL.

- [ ] **Step 3: Update `middleware/persist_store.h/.c` and implement `middleware/alarm_clock.h/.c`**

- Add the exact naturally-aligned fields & `_Static_assert`s from Spec §5.6 in `persist_store.h/.c`, updating `persist_defaults()`, `state_valid()`, `record_valid()`, `unpack_record()`, `pack_record()`.
- Implement `middleware/alarm_clock.h/.c` with `minute_key = ((uint32_t)year << 20) | ((uint32_t)month << 16) | ((uint32_t)day << 11) | ((uint32_t)hour << 6) | (uint32_t)minute` (unique, monotonic, zero overflow for `2000..2099`).

- [ ] **Step 4: Run `Storage` suite (Debug & Release) to verify GREEN**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Storage -Configuration Debug; powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Storage -Configuration Release`
Expected: PASS (0 warnings).

- [ ] **Step 5: Commit**

```powershell
git add middleware/persist_store.h middleware/persist_store.c middleware/alarm_clock.h middleware/alarm_clock.c tests/persist_store_test.c tests/alarm_clock_test.c tests/run-host.ps1
git commit -m "feat(middleware): extend PersistRecord for clock/alarm and add alarm state machine"
```

---

### Task 6: HTTP `/api/console`, `/api/time`, `/api/alarm` Routes & Updated Web UI

**Files:**
- Modify: `middleware/net/net_http.h`
- Modify: `middleware/net/net_http.c`
- Modify: `tools/net/webui.html`
- Regenerate: `middleware/net/net_webui_asset.h` (via `tools/net/pack_webui.py`)
- Modify: `tests/net_http_test.c`

**Interfaces:**
- Consumes: `NetTcp` (listener 0, `max_conns = 4U`, so `NET_HTTP_MAX_CONNS` stays `4U` — do NOT expand `NetHttp.conns[]` to 5!).
- Produces in `middleware/net/net_http.h`:
  - Explicit `#define NET_HTTP_MAX_CONNS 4U` (decoupled from `NET_TCP_MAX_CONNS = 5U` so `NetHttp` keeps 0 B extra `.sdram` growth!).
  - New `NetHttpAppOps` optional callbacks (NULL-safe -> 404/501 if unset so older mocks don't break):
    - `size_t (*build_console_json)(void *ctx, const char *query, char *out, size_t cap);`
    - `int (*handle_console)(void *ctx, const char *body, size_t body_len, char *resp_json, size_t resp_cap);`
    - `size_t (*build_time_json)(void *ctx, char *out, size_t cap);`
    - `int (*handle_time)(void *ctx, const char *body, size_t body_len, char *resp_json, size_t resp_cap);`
    - `size_t (*build_alarm_json)(void *ctx, char *out, size_t cap);`
    - `int (*handle_alarm)(void *ctx, const char *body, size_t body_len, char *resp_json, size_t resp_cap);`
  - New `NetHttpRoute` enum values for `GET/POST /api/console`, `GET/POST /api/time`, `GET/POST /api/alarm`.

- [ ] **Step 1: Add failing HTTP route tests to `tests/net_http_test.c`**

Verify:
1. `GET /api/console?since=120` invokes `build_console_json` with query `"since=120"` and returns `200 application/json`.
2. `POST /api/console` with `{"cmd":"status"}` invokes `handle_console` and returns its status + JSON body.
3. `GET /api/time`, `POST /api/time`, `GET /api/alarm`, `POST /api/alarm` dispatch to their respective `NetHttpAppOps` callbacks, enforce `json_scratch` single-owner queuing (`WAIT_TX_BUF`), and return `405 Method Not Allowed` for wrong HTTP verbs.
4. `NET_HTTP_MAX_CONNS == 4U` static check passes even with `NET_TCP_MAX_CONNS == 5U`.

- [ ] **Step 2: Run `net-http` test to verify RED**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net -Case net-http`
Expected: FAIL.

- [ ] **Step 3: Implement new HTTP routes (`net_http.h/.c`), update `tools/net/webui.html`, and pack `middleware/net/net_webui_asset.h`**

- Update `net_http.h/.c`: set `NET_HTTP_MAX_CONNS 4U`, add the 6 `NetHttpAppOps` fields and 6 `NetHttpRoute` cases, handle NULL callback safely (`501`).
- Update `tools/net/webui.html`:
  - Expand tabs to 4 (`Now Playing`, `Library`, `Console`, `System & OTA`).
  - **Console tab:** dark monospace log `<pre id="clog">` (polled every `1000 ms` via `/api/console?since=...` ONLY while Console tab is active, auto-scroll, capped to 200 lines), Pause/Clear buttons, quick-command chips (`status`, `net`, `time`, `alarm`, `version`), text input + Send + Up/Down history.
  - **System & OTA tab:** add **Clock & Music Alarm** card (live local clock + date + RTC/SNTP pill, TZ `<select>`, **Sync NTP** button, Alarm enabled checkbox, `HH:MM` time input, Repeat/Source/Track/Volume inputs, **Save Alarm**, and live **Snooze / Dismiss** buttons when `alarmState` is `RINGING`/`SNOOZED`).
  - Keep `webui.html` clean, zero external CDN dependencies, valid JS.
- Run `python tools\net\pack_webui.py tools\net\webui.html middleware\net\net_webui_asset.h` and verify gzip output `<= 9,728 B` (`<= 9.5 KiB`).

- [ ] **Step 4: Run `net-http` test (Debug & Release) to verify GREEN**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net -Case net-http -Configuration Debug; powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net -Case net-http -Configuration Release`
Expected: PASS (0 warnings).

- [ ] **Step 5: Commit**

```powershell
git add middleware/net/net_http.h middleware/net/net_http.c tools/net/webui.html middleware/net/net_webui_asset.h tests/net_http_test.c
git commit -m "feat(net): add HTTP console/time/alarm endpoints and Web UI console & alarm views"
```

---

### Task 7: Ambient Clock UI & Music Alarm Integration in `player_ui`

**Files:**
- Modify: `app/player_ui.h`
- Modify: `app/player_ui.c`
- Modify: `tests/player_ui_test.c`
- Modify: `tests/run-host.ps1` (add `middleware\alarm_clock.c` to `player-ui` test sources)

**Interfaces:**
- Consumes: `middleware/alarm_clock.h`, `middleware/persist_store.h`, `middleware/sleep_timer.h`.
- Produces in `app/player_ui.h`:
  - New `PlayerUiActionKind` entries: `PLAYER_UI_ACTION_ALARM_SNOOZE`, `PLAYER_UI_ACTION_ALARM_DISMISS`.
  - `typedef struct { bool valid; uint32_t utc_epoch; uint16_t year; uint8_t month; uint8_t day; uint8_t hour; uint8_t minute; uint8_t second; uint8_t weekday; int16_t tz_offset_min; char sntp_state[12]; } PlayerUiClockSummary;`
  - `typedef struct { bool enabled; uint8_t hour; uint8_t minute; uint8_t repeat; uint8_t source; uint8_t volume; uint16_t track_index; uint8_t state; /* AlarmState */ int16_t tz_offset_min; uint32_t ntp_server_ip; } PlayerUiAlarmSnapshot;`
  - `void player_ui_set_clock_summary(const PlayerUiClockSummary *summary);`
  - `void player_ui_get_alarm_snapshot(PlayerUiAlarmSnapshot *out);`
  - `bool player_ui_set_alarm_config(const AlarmConfig *cfg);` (thread-safe pending update consumed & persisted by `player_ui_step()`)
  - `bool player_ui_set_time_prefs(bool set_tz, int16_t tz_offset_min, bool set_ntp, uint32_t ntp_server_ip);` (thread-safe pending update consumed & persisted by `player_ui_step()`)

- [ ] **Step 1: Add failing Ambient clock & Music Alarm UI tests to `tests/player_ui_test.c` and add `middleware\alarm_clock.c` to `player-ui` in `tests/run-host.ps1`**

Tests in `tests/player_ui_test.c`:
1. Entering `SCREEN_AMBIENT` while `PLAYING` with valid clock shows compact top-right corner clock (`"20:15"`) and keeps vinyl/lyrics visible; standby 7-segment clock group stays hidden.
2. Entering `SCREEN_AMBIENT` while `STOPPED` with valid clock hides vinyl/lyrics and reveals the rounded-capsule 7-segment bedside clock (`HH:MM`), date/weekday (`"2026-12-22  Tue"`), and alarm pill; tapping exits cleanly back to `SCREEN_LIBRARY`.
3. In `PERSIST_SCREEN_TIMEOUT_AMBIENT`, 30 s idle while `STOPPED` with valid clock transitions automatically to `SCREEN_AMBIENT`.
4. Setting alarm via `player_ui_set_alarm_config()` persists to `PersistState`, triggers at matching minute: wakes backlight, unmutes while preserving `output_route`, starts playback from configured/fallback track (`favorites -> last_track -> track 0`) without mutating persisted `queue_kind`, cancels any active `sleep_timer`, ramps volume from `10` -> target over 15 s without overwriting `persist_state.volume`, displays Alarm Banner, loops on EOF, pauses on `PLAYER_UI_ACTION_ALARM_SNOOZE` (and resumes/plays + re-fades at `+300 s`), and stops + restores pre-alarm volume/mute on `PLAYER_UI_ACTION_ALARM_DISMISS`.
5. **[Review Focus #5]** Active OTA (`ota_view`) or USB MSC suppresses alarm trigger and hides the Alarm Banner cleanly.

- [ ] **Step 2: Run `player-ui` test to verify RED**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Ui -Case player-ui`
Expected: FAIL.

- [ ] **Step 3: Implement Ambient clock widgets, Alarm Banner, and `AlarmClock` integration in `app/player_ui.h/.c`**

- Add thread-safe snapshot/pending-config globals guarded by `ui_crit_enter/exit`.
- Build `ambient_clock_corner` (`&lv_font_montserrat_14`, right-aligned top-right on `ambient_view`) and `ambient_standby_group` (`4 × 7` rounded `lv_obj` capsules + `2` colon dots + date/weekday label + alarm pill + LAN hint + bottom hint, 0 B extra Flash font data, colored with `active_palette.accent_glow`).
- Build `alarm_banner` on `root` (`432×64`, `ALARM HH:MM` + title + `Snooze` + `Dismiss` glass buttons, hidden unless ringing and not in `SCREEN_OTA`/`SCREEN_USB`).
- Integrate `alarm_clock_tick()`, `alarm_clock_on_track_end()`, `alarm_clock_on_manual_transport()`, and `alarm_clock_on_manual_volume()` cleanly in `player_ui_step()` and transport/volume handlers.

- [ ] **Step 4: Run `Ui` suite (Debug & Release) to verify GREEN**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Ui -Case player-ui -Configuration Debug; powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Ui -Case player-ui -Configuration Release`
Expected: PASS (0 warnings).

- [ ] **Step 5: Commit**

```powershell
git add app/player_ui.h app/player_ui.c tests/player_ui_test.c tests/run-host.ps1
git commit -m "feat(ui): add Ambient playing/standby 7-segment clock and music alarm banner"
```

---

### Task 8: Application Wiring (`main.c`, `uart_cmd.c`, `net_service.c`)

**Files:**
- Modify: `app/main.c`
- Modify: `app/uart_cmd.c`
- Modify: `app/net_service.h`
- Modify: `app/net_service.c`
- Modify: `tests/uart_cmd_test.c`
- Modify: `tests/net_service_test.c`
- Modify: `tests/run-host.ps1` (add `middleware\calendar_time.c` to `uart-cmd` and `net-service`, plus `middleware\net\net_console.c`, `middleware\net\net_sntp.c` to `net-service`, and `middleware\calendar_time.c` to `player-ui` if `calendar_weekday_short` is used)

**Interfaces:**
- Consumes: `bsp/console.h` (`console_mirror_*`), `bsp/rtc_clock.h`, `middleware/net/net_console.h`, `middleware/net/net_sntp.h`, `app/player_ui.h` (`player_ui_set_clock_summary`, `player_ui_get_alarm_snapshot`, `player_ui_set_alarm_config`, `player_ui_set_time_prefs`), `app/uart_cmd.h` (`uart_cmd_process_line`).
- Produces in `app/net_service.h`:
  - `void net_service_request_time_sync(void);`
  - `void net_service_on_manual_time_set(void);`
  - Extend `NetServiceDiagnostics` with `uint32_t console_clients; const char *sntp_state; uint32_t ntp_server_ip;`.

- [ ] **Step 1: Add failing CLI tests to `tests/uart_cmd_test.c` and integration tests to `tests/net_service_test.c` + update `tests/run-host.ps1`**

In `tests/uart_cmd_test.c`:
1. `time` prints `[cmd] ok time valid=... utc=... local=... tz=... src=... rtc=... sntp=...`.
2. `time set 2026-12-22 20:15:00` converts local -> UTC via current TZ, calls `rtc_clock_set_utc(..., RTC_TIME_SRC_MANUAL)`, and notifies `net_service_on_manual_time_set()`; malformed date/time returns `[cmd] err time reason=bad_args`.
3. `time tz +8`, `time tz -5`, `time tz +5:30`, `time tz 0` update persisted TZ via `player_ui_set_time_prefs()`.
4. `time sync` and `time sync 203.107.6.88` / `time sync auto` persist custom NTP IP (when specified) and call `net_service_request_time_sync()`.
5. `alarm`, `alarm set 07:30 daily fav 55`, `alarm set 06:15 weekdays 12 60`, `alarm on`, `alarm off`, `alarm snooze`, `alarm dismiss`, and `ui screen ambient` all dispatch cleanly and reject bad arguments.

In `tests/net_service_test.c`:
1. Full end-to-end TCP port `2323` connection receives mirrored log output, executes `"version\r\n"` -> `uart_cmd_process_line("version")`, and pauses/closes cleanly during OTA staging.
2. `GET /api/console?since=0` and `POST /api/console` (`{"cmd":"status"}`) return JSON-escaped ring output and captured command reply; `POST /api/console` returns `409` during active OTA.
3. DHCP `BOUND` with Option 6/42 drives `net_sntp`, valid SNTP reply updates `rtc_clock_set_utc()`, and `net_service_poll()` pushes updated `PlayerUiClockSummary` to `player_ui_set_clock_summary()`.
4. `GET/POST /api/time` and `GET/POST /api/alarm` round-trip cleanly (including `{"action":"snooze"}` / `{"action":"dismiss"}`), and `/api/status` & `/api/stats` include new clock/alarm/rtc/sntp/conClients fields.

- [ ] **Step 2: Run `uart-cmd` and `net-service` tests to verify RED**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Diagnostics -Case uart-cmd; powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net -Case net-service`
Expected: FAIL.

- [ ] **Step 3: Implement wiring in `app/main.c`, `app/uart_cmd.c`, and `app/net_service.h/.c`**

- `app/main.c`: call `rtc_clock_init()` after `display_init()` (non-fatal) and print `[boot] rtc=%s valid=%u\r\n`.
- `app/uart_cmd.c`: add `time`, `alarm`, and `ui screen <lib|now|stats|ambient>` handlers (pure integer parsers, zero `strtol` locale quirks).
- `app/net_service.h/.c`:
  - Place `NetConsole s_console;` and `NetSntp s_sntp;` cleanly in SRAM1 (keeping `.sdram` delta `0 B`!).
  - Register listener 1 on `s_tcp` for `NET_CONSOLE_PORT (2323)` with `max_conns = 1U`, `idle_timeout_ms = 0U`, `takeover_on_full = true`.
  - Initialize `s_sntp` respecting `rtc_clock`'s persisted `RTC_TIME_SRC_MANUAL` on warm boot; feed `custom_ntp_ip` from `player_ui_get_alarm_snapshot()` and `dhcp_ntp_ip`/`dhcp_dns_ip` from `s_dhcp`; poll `s_console` and `s_sntp` inside `net_service_poll()`; notify `net_console_set_ota_active()` on OTA quiesce/abort/finish; push `PlayerUiClockSummary` to UI whenever second/valid/alarm changes.
  - Implement `http_build_console_json`, `http_handle_console`, `http_build_time_json`, `http_handle_time`, `http_build_alarm_json`, `http_handle_alarm`, and extend `http_build_status_json` & `http_build_stats_json`.

- [ ] **Step 4: Run `Diagnostics`, `Net`, and `Ui` suites (Debug & Release) to verify GREEN**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Diagnostics -Configuration Debug; powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net -Configuration Debug; powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net -Configuration Release`
Expected: PASS (0 warnings).

- [ ] **Step 5: Commit**

```powershell
git add app/main.c app/uart_cmd.c app/net_service.h app/net_service.c tests/uart_cmd_test.c tests/net_service_test.c tests/run-host.ps1
git commit -m "feat(app): wire LAN console, SNTP/RTC clock, and alarm CLI/REST endpoints"
```

---

### Task 9: IAR Project Wiring, Stack Analysis, Full Verification & Live 100M LAN OTA Hardware Test

**Files:**
- Modify: `iar/SY-RTOS-MP3Player.ewp`
- Modify: `iar/stack_usage.suc`
- Modify: `docs/sbsfu-uart-update.md`

**Interfaces:**
- Consumes: all Phase 2 source modules from Tasks 1–8.
- Produces: zero-warning IAR `Debug` & `Secure` builds, verified `iar/Secure/Signed/v1_3_0/SY-RTOS-MP3Player_v1.3.0-sec3.sfb`, updated hardware verification record.

- [ ] **Step 1: Wire new source files into `iar/SY-RTOS-MP3Player.ewp` and update `iar/stack_usage.suc`**

- In `iar/SY-RTOS-MP3Player.ewp`:
  - `HAL` group: add `stm32f7xx_hal_rtc.c` and `stm32f7xx_hal_rtc_ex.c`.
  - `Board` group: add `bsp\rtc_clock.c`.
  - `Player UI and metadata` group: add `middleware\alarm_clock.c` and `middleware\calendar_time.c`.
  - `Net` group (already configured with `-Ohs` in both `Debug` and `Secure`): add `middleware\net\net_console.c` and `middleware\net\net_sntp.c`.
- In `iar/stack_usage.suc`: add exact `possible calls` entries for:
  - `net_core_rx_frame` -> `sntp_udp_rx [net_sntp.o]`, `dns_udp_rx [net_sntp.o]`
  - `net_tcp.o` dispatchers -> `console_on_accept`, `console_on_rx`, `console_on_tx_ready`, `console_rx_window`, `console_on_close` (`[net_console.o]`)
  - `net_console.o` ops -> `console_mirror_head_cb`, `console_mirror_read_cb`, `console_exec_line_cb` (`[net_service.o]`)
  - `net_sntp.o` -> `on_sntp_sync [net_service.o]`
  - `execute_json_route [net_http.o]` -> `http_build_console_json`, `http_handle_console`, `http_build_time_json`, `http_handle_time`, `http_build_alarm_json`, `http_handle_alarm` (`[net_service.o]`)
  - Confirm `max recursion depth execute_json_route [net_http.o] : 4` remains exact (since `NET_HTTP_MAX_CONNS == 4U`).

- [ ] **Step 2: Run full host test suite (`All` Debug & Release) and IAR `Debug` + signed `Secure` `v1.3.0-sec3` build**

Run:
1. `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite All -Configuration Debug`
2. `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite All -Configuration Release`
3. `& "C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\iarbuild.exe" "iar\SY-RTOS-MP3Player.ewp" -make Debug`
4. `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\sbsfu\build-secure.ps1 -KeyPath .local\sbsfu-keys\dev_ecdsa_p256.pem -AppVersion 1.3.0 -SecurityCounter 3 -InitialFloor 1 -OutputDir iar\Secure\Signed\v1_3_0`

Expected:
- All host suites PASS in Debug & Release (0 repo warnings).
- IAR `Debug`, `SECoreBin`, `SBSFU`, `Secure`: 0 errors, 0 warnings (zero unknown indirect-call warnings from `stack_usage.suc`).
- `verify-image.py`: PASS (`payload % 4 == 0`, `.sdram` free `>= 102,400 B`), verify exact Flash/SRAM1/stack numbers from `iar/Secure/List/SY-RTOS-MP3Player.map`.

- [ ] **Step 3: Commit IAR wiring before hardware verification**

```powershell
git add iar/SY-RTOS-MP3Player.ewp iar/stack_usage.suc
git commit -m "build(iar): wire Phase 2 RTC, LAN console, SNTP, and alarm modules"
```

- [ ] **Step 4: Live STM32F746G-Discovery Verification via 100 Mbps LAN OTA (`v1.2.1-sec3 -> v1.3.0-sec3`)**

1. Deploy `iar\Secure\Signed\v1_3_0\SY-RTOS-MP3Player_v1.3.0-sec3.sfb` over 100 Mbps LAN OTA (`curl.exe --noproxy "*" --data-binary "@..." http://mp3player.local/api/ota`) -> verify `HTTP 200 REBOOT_PENDING`, automatic reboot, and boot into `fw=1.3.0 sec=3` with existing favorites/settings preserved.
2. **LAN Console cable-free check:** Open raw TCP socket to `mp3player.local:2323`, verify `[netcon] connected` + `[boot]`/telemetry mirror stream, send Telnet-IAC-prefixed `version`, `time`, `alarm`, `status`, test zombie reconnect takeover from a second TCP socket, and test `GET/POST /api/console`.
3. **SNTP + LSE Hardware RTC check:** Verify `GET /api/time` and `time` CLI report `valid=1`, `rtc=LSE`, `src=SNTP`, accurate `UTC+8` wall clock within ~1 s of PC time; verify `time set` activates `MANUAL` hold and `time sync` re-syncs SNTP; verify warm OTA/reboot preserves RTC time.
4. **Ambient Clock & Live Music Alarm check:** Enter Ambient while stopped (`ui screen ambient` + `stop`) to verify bedside 7-segment clock; schedule an alarm 2 minutes ahead via `POST /api/alarm` (`vol=55`), wait for real RTC trigger -> verify backlight wakes, audio fades in cleanly (`underrun=0`, `decErr=0`, `sdErr=0`, `ethErr=0`), verify `Snooze` pauses & re-rings, and verify `Dismiss` stops playback and restores pre-alarm volume.

- [ ] **Step 5: Record live Phase 2 verification results in `docs/sbsfu-uart-update.md` and commit**

```powershell
git add docs/sbsfu-uart-update.md
git commit -m "docs(sbsfu): record live STM32F746G-Discovery Phase 2 verification"
```
