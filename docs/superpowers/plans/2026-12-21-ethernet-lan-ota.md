# Phase 1: STM32F746G-Discovery Ethernet, Web Remote & SBSFU LAN OTA Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Enable 10/100 Mbps RMII Ethernet (`LAN8742A`, `CN9`) on STM32F746G-Discovery with a zero-heap C11 TCP/IP + DHCP + mDNS (`mp3player.local`) + HTTP/1.1 stack serving a self-contained Web Remote/Diagnostics dashboard and streaming SBSFU LAN OTA (`POST /api/ota`), then verify both UART Ymodem and LAN OTA SBSFU updates on hardware.

**Architecture:** `bsp/eth_net.c` wraps CubeF7 `HAL_ETH` with 320 B of non-cacheable DMA descriptors in `.dma` and 32-byte aligned D-Cache-managed RX/TX frames in SRAM1, waking `status_report_task` (Priority 2) via `ETH_IRQHandler` + `console_signal_external_rx_from_isr()`. Hardware-independent C11 modules under `middleware/net/` implement ARP/IPv4/ICMP/UDP, DHCP (with `169.254.x.y` fallback), mDNS, a 4-connection zero-heap TCP engine with dynamic `RCV.WND` flow control, an HTTP/1.1 REST/gzip SPA router, and a streaming LAN OTA stager writing to QSPI `SLOT_DWL_1` + `sbsfu_receipt` behind a strict QSPI partition/UI-quiesce guard in `bsp/display.c` and `app/player_ui.c`.

**Tech Stack:** C11 (`--fpu=None`, IAR EWARM 9.1 `CCDiagWarnAreErr=1`, MSVC `/W4 /WX`), STM32CubeF7 `HAL_ETH`, SY-RTOS (4 tasks untouched), LVGL 9, Python 3 (Web UI asset packer & SBSFU verifier), PowerShell host test runner (`tests/run-host.ps1`).

**Spec:** `docs/superpowers/specs/2026-12-21-ethernet-lan-ota-design.md`

## Global Constraints

- **Zero C heap:** No `malloc`/`calloc`/`realloc`/`free` from libc anywhere in `bsp/`, `middleware/net/`, or `app/net_service.c` (only `LV_MEM` via `lv_malloc`/`lv_free` in `app/player_ui.c` for transient `boot_vinyl_pixels`, freed before any PNG artwork decode).
- **Integer-only / strict warnings:** `--fpu=None`, no floating point, `CCDiagWarnAreErr=1` and `--require_prototypes` in IAR, `/W4 /WX` in MSVC C11 host tests.
- **External submodules & bootloader untouched:** Do not edit `boot/`, `third_party/sy-rtos`, `third_party/stm32cubef7`, or `third_party/lvgl`.
- **Memory map invariants:** Secure active Flash (`0x08040400..0x080FFFFF`, 767 KiB) stays within budget (`<= 675 KiB` total); `.dma` (`0x2004C000..0x2004FFFF`, 16 KiB) holds ETH descriptors (`320 B`); `.sdram` (`0xC04C0000..0xC07FFFFF`) free headroom remains `>= 102,400 B` (verified by `verify-image.py`); `boot_vinyl_pixels` (`23,232 B`) moves from static SRAM1 to transient `LV_MEM`.
- **QSPI security & XIP boundaries:** Application OTA APIs may ONLY erase/write `0x00800000..0x008C0FFF` (`SLOT_DWL_1` + trailer) and `0x009FD000..0x009FDFFF` (`sbsfu_receipt`), MUST refuse writes unless UI OTA quiesce (`ota_view`, Flash Montserrat fonts only) is active, and MUST NEVER touch `0x00000000..0x007FFFFF` (CJK24 fonts), `0x009FE000..0x009FFFFF` (`sbsfu_version` floor), or `0x00FFE000..0x00FFFFFF` (settings journal).
- **Real-time audio isolation:** `ETH_IRQn` NVIC priority is `6` (below Audio DMA `4` and SD `5`); Ethernet/HTTP/OTA service runs in `status_report_task` (Priority `2`, below `audio` `0` and `reader` `1`).
- **IAR rules:** Every `.c` file in the same `.ewp` group has a distinct basename; assign `-Ohs` (`CCOptLevel=3`, `CCOptLevelSlave=3`, `CCOptStrategy=2`, `CCAllowList` version `1` state `11111110`) to `middleware/net/` and `bsp/eth_net.c`.

## Review Focus

- **Browser parallel socket burst & stale `TIME_WAIT` exhaustion:** Opening `/` triggers simultaneous sockets for HTML, `/api/status`, `/api/tracks`, and favicon; opening a 5th socket while 4 are active must cleanly recycle an expired `TIME_WAIT` slot or send `RST` without leaking or wedging the pool (pinned in Task 3).
- **`curl --data-binary` `Expect: 100-continue` + split headers/body + dirty QSPI tail:** `curl` sends `Expect: 100-continue` and waits for `HTTP/1.1 100 Continue` before streaming body chunks; stale non-`0xFF` bytes left past `FwSize + 1024` in `SLOT_DWL_1` or trailer `0x008C0000` must be scanned and erased before receipt commit so SBSFU `VerifySlot()` never fails with `SFU_EXCPT_ADDITIONAL_CODE_ERR` (pinned in Tasks 4 & 5).
- **UTF-8 CJK titles and JSON-breaking characters in library paths/tags:** Quotes `"`, backslashes `\`, and control bytes (`< 0x20`) in track titles/artists/paths must be JSON-escaped while preserving multi-byte UTF-8 CJK bytes verbatim (pinned in Task 4).
- **QSPI XIP concurrency & forbidden-partition write attempts:** Calling `display_qspi_ota_erase_4k`/`write` before `display_qspi_set_ota_quiesced(true)` or targeting fonts (`0x00000000`), version floor (`0x009FE000`), or settings (`0x00FFE000`) must return `false` without issuing any QSPI command (pinned in Task 6).
- **Unplugged Ethernet cable at boot & mid-OTA disconnect/link-drop:** Booting without link must succeed cleanly (`eth_net_init()` returns `true`, link stays down until plugged); dropping link or TCP mid-OTA must abort without writing `sbsfu_receipt`, restore QSPI XIP and normal UI, and leave active firmware untouched (pinned in Tasks 2, 5, 7).

---

### Task 1: Zero-Heap Ethernet II, ARP, IPv4, ICMP & UDP Core

**Files:**
- Create: `middleware/net/net_core.h`
- Create: `middleware/net/net_core.c`
- Test: `tests/net_core_test.c`
- Modify: `tests/run-host.ps1` (add `'Net'` to `$Suite` ValidateSet, `$parts` in `All`, and `elseif ($Suite -eq 'Net')` block)

**Interfaces:**
- Consumes: C11 std headers only.
- Produces (`middleware/net/net_core.h`):
  - Constants: `NET_ETH_MTU = 1500U`, `NET_FRAME_MAX = 1518U`, `NET_ARP_CACHE_SIZE = 8U`, `NET_UDP_MAX_HANDLERS = 6U`, `NET_IP_PROTO_ICMP = 1U`, `NET_IP_PROTO_TCP = 6U`, `NET_IP_PROTO_UDP = 17U`.
  - Types: `NetTxFrameFn`, `NetUdpHandlerFn`, `NetTcpHandlerFn`, `NetCoreConfig`, `NetCoreStats`, `NetCore`.
  - Functions:
    - `uint16_t net_be16(const uint8_t *p);` / `void net_put_be16(uint8_t *p, uint16_t v);`
    - `uint32_t net_be32(const uint8_t *p);` / `void net_put_be32(uint8_t *p, uint32_t v);`
    - `uint32_t net_checksum_add(uint32_t acc, const uint8_t *data, size_t len);` / `uint16_t net_checksum_finish(uint32_t acc);`
    - `uint16_t net_ipv4_checksum(const uint8_t *hdr, size_t len);`
    - `uint16_t net_transport_checksum(uint32_t src_ip, uint32_t dst_ip, uint8_t proto, const uint8_t *seg, size_t len);`
    - `void net_core_init(NetCore *core, const uint8_t mac[6], NetTxFrameFn tx_fn, void *tx_ctx);`
    - `void net_core_set_link(NetCore *core, bool up);`
    - `void net_core_set_ipv4(NetCore *core, uint32_t ip, uint32_t mask, uint32_t gw);`
    - `bool net_core_register_udp(NetCore *core, uint16_t port, NetUdpHandlerFn fn, void *ctx);`
    - `void net_core_set_tcp_handler(NetCore *core, NetTcpHandlerFn fn, void *ctx);`
    - `void net_core_rx_frame(NetCore *core, const uint8_t *frame, size_t len, uint32_t now_ms);`
    - `bool net_core_send_ip(NetCore *core, uint32_t dst_ip, uint8_t proto, const uint8_t *payload, size_t len, uint32_t now_ms);`
    - `bool net_core_send_udp(NetCore *core, uint32_t dst_ip, uint16_t src_port, uint16_t dst_port, const uint8_t *payload, size_t len, uint32_t now_ms);`
    - `bool net_core_send_arp_probe(NetCore *core, uint32_t target_ip);`
    - `bool net_core_send_arp_announce(NetCore *core);`
    - `void net_core_tick(NetCore *core, uint32_t now_ms);`

- [ ] **Step 1: Add `Net` suite entry in `tests/run-host.ps1` and write failing `tests/net_core_test.c`**

Write `tests/net_core_test.c` asserting:
1. ARP request for our IPv4 emits an ARP reply with our MAC and caches the sender's MAC/IP.
2. ICMP Echo Request (64 B payload, valid checksum) produces an ICMP Echo Reply with matching ID/seq/payload and valid IPv4 + ICMP checksums; bad IPv4 header checksum is dropped and increments `rx_bad_csum`.
3. Cold-ARP `net_core_send_udp()` to an unknown LAN host sends an ARP Request, queues the 1 pending packet, and automatically transmits it once the ARP Reply arrives; traffic to an off-subnet IP resolves the gateway MAC instead of destination MAC.
4. Multicast UDP (`224.0.0.251:5353`) maps directly to Ethernet MAC `01:00:5E:00:00:FB` without ARP, and broadcast UDP (`255.255.255.255`) maps to `FF:FF:FF:FF:FF:FF`.
5. Incoming UDP on a registered port invokes the handler with `src_ip`, `src_port`, `dst_ip`, payload; incoming TCP (`proto=6`) invokes the TCP handler; `net_core_set_link(core, false)` clears ARP cache and drops pending TX cleanly.

Update `tests/run-host.ps1` to include `'Net'` in `[ValidateSet(...)]`, add `'Net'` to `$parts` in `$Suite -eq 'All'`, and add the `Net` suite branch with `net-core` (and `/I"{0}\middleware\net"` in compiler include flags).

- [ ] **Step 2: Run test to verify it fails**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net -Case net-core`
Expected: FAIL (missing `middleware/net/net_core.h` / `net_core.c`).

- [ ] **Step 3: Implement `middleware/net/net_core.h` and `middleware/net/net_core.c`**

Implement all interfaces above with static fixed-size storage inside `NetCore` (no libc heap, single `uint8_t tx_scratch[NET_FRAME_MAX]` + 1-slot `pending_tx` for cold ARP, 8-entry ARP cache with 60,000 ms expiry, IPv4 fragment rejection `MF || frag_off != 0`, strict bounds checking on every packet offset).

- [ ] **Step 4: Run test to verify it passes**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net -Case net-core`
Expected: `PASS: Net/Debug (1 executables).`

- [ ] **Step 5: Commit**

```powershell
git add middleware/net/net_core.h middleware/net/net_core.c tests/net_core_test.c tests/run-host.ps1
git commit -m "feat(net): add zero-heap Ethernet, ARP, IPv4, ICMP, and UDP core"
```

---

### Task 2: DHCP Client (with `169.254.x.y` Fallback) & mDNS (`mp3player.local`)

**Files:**
- Create: `middleware/net/net_dhcp.h`
- Create: `middleware/net/net_dhcp.c`
- Create: `middleware/net/net_mdns.h`
- Create: `middleware/net/net_mdns.c`
- Test: `tests/net_dhcp_mdns_test.c`
- Modify: `tests/run-host.ps1` (register `net-dhcp-mdns` in `Net` suite)

**Interfaces:**
- Consumes: `net_core_*` (`net_core_register_udp`, `net_core_send_udp`, `net_core_set_ipv4`, `net_core_send_arp_probe`, `net_core_send_arp_announce`).
- Produces (`middleware/net/net_dhcp.h`, `middleware/net/net_mdns.h`):
  - `typedef enum { NET_DHCP_IDLE, NET_DHCP_SELECTING, NET_DHCP_REQUESTING, NET_DHCP_BOUND, NET_DHCP_RENEWING, NET_DHCP_LINKLOCAL } NetDhcpState;`
  - `typedef void (*NetIpChangedFn)(void *ctx, uint32_t ip, uint32_t mask, uint32_t gw, NetDhcpState state);`
  - `void net_dhcp_init(NetDhcp *dhcp, NetCore *core, uint32_t seed, NetIpChangedFn on_change, void *ctx);`
  - `void net_dhcp_on_link(NetDhcp *dhcp, bool up, uint32_t now_ms);`
  - `void net_dhcp_tick(NetDhcp *dhcp, uint32_t now_ms);`
  - `NetDhcpState net_dhcp_state(const NetDhcp *dhcp);`
  - `void net_mdns_init(NetMdns *mdns, NetCore *core, const char *hostname);` (default `"mp3player"`, responds to `"mp3player.local"`)
  - `void net_mdns_announce(NetMdns *mdns, uint32_t now_ms);`
  - `void net_mdns_tick(NetMdns *mdns, uint32_t now_ms);`

- [ ] **Step 1: Write failing `tests/net_dhcp_mdns_test.c` and register in `tests/run-host.ps1`**

Assert:
1. `net_dhcp_on_link(dhcp, true, 0)` transmits a valid DHCP `DISCOVER` (UDP `68 -> 67`, magic cookie `0x63825363`, option 53=1, client MAC).
2. Feeding a matching `OFFER` (`192.168.1.42`, mask `255.255.255.0`, gw `192.168.1.1`, lease `3600 s`) emits a DHCP `REQUEST` (option 50 requested IP, option 54 server ID); feeding `ACK` transitions to `NET_DHCP_BOUND`, updates `core->ip`, fires `on_change`, and triggers gratuitous ARP.
3. Advancing `now_ms` past `lease / 2` (`T1`) emits a unicast `REQUEST` renewal; link-down resets cleanly to `NET_DHCP_IDLE` and clears IP to `0` (Review Focus #5).
4. With no DHCP responses after 3 `DISCOVER` retries (~9 s), state transitions to `NET_DHCP_LINKLOCAL`, sends an ARP probe, binds `169.254.<b0>.<b1>` (both octets in `1..254`), and still emits a background `DISCOVER` 30 s later so a late DHCP server can upgrade it to `NET_DHCP_BOUND`.
5. `net_mdns` ignores non-matching hosts, responds to a standard DNS query for `MP3Player.LOCAL` (`QTYPE=A` and `QTYPE=ANY`, case-insensitive) on `224.0.0.251:5353` with an A-record carrying `core->ip` and `TTL=120`, and `net_mdns_announce()` sends two unsolicited announcements 1 s apart.

- [ ] **Step 2: Run test to verify it fails**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net -Case net-dhcp-mdns`
Expected: FAIL (missing `net_dhcp.h` / `net_mdns.h`).

- [ ] **Step 3: Implement `net_dhcp.h/.c` and `net_mdns.h/.c`**

Implement RFC 2131 DHCP client (fixed 300-byte BOOTP+options packet, no heap, XID derived from `seed ^ now_ms`, retry intervals 3 s × 3 -> link-local fallback with 30 s background discover) and mDNS responder on UDP port `5353` (label parser rejecting compression loops / out-of-bounds lengths).

- [ ] **Step 4: Run test to verify it passes**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net -Case net-dhcp-mdns`
Expected: `PASS: Net/Debug (1 executables).`

- [ ] **Step 5: Commit**

```powershell
git add middleware/net/net_dhcp.h middleware/net/net_dhcp.c middleware/net/net_mdns.h middleware/net/net_mdns.c tests/net_dhcp_mdns_test.c tests/run-host.ps1
git commit -m "feat(net): add DHCP client with link-local fallback and mDNS responder"
```

---

### Task 3: Static-Pool Zero-Heap TCP Engine with Flow Control

**Files:**
- Create: `middleware/net/net_tcp.h`
- Create: `middleware/net/net_tcp.c`
- Test: `tests/net_tcp_test.c`
- Modify: `tests/run-host.ps1` (register `net-tcp` in `Net` suite)

**Interfaces:**
- Consumes: `net_core_send_ip`, `net_core_set_tcp_handler`, `net_transport_checksum`.
- Produces (`middleware/net/net_tcp.h`):
  - Constants: `NET_TCP_MAX_CONNS = 4U`, `NET_TCP_MSS = 1460U`, `NET_TCP_TX_BUF_SIZE = 1460U`, `NET_TCP_IDLE_TIMEOUT_MS = 15000U`, `NET_TCP_OTA_TIMEOUT_MS = 30000U`, `NET_TCP_TIME_WAIT_MS = 2000U`.
  - Structs: `NetTcpCallbacks` (`bool (*on_accept)(void *app_ctx, NetTcpConn *c)`, `void (*on_rx)(void *app_ctx, NetTcpConn *c, const uint8_t *data, size_t len)`, `void (*on_tx_ready)(void *app_ctx, NetTcpConn *c)`, `uint16_t (*rx_window)(void *app_ctx, const NetTcpConn *c)`, `void (*on_close)(void *app_ctx, NetTcpConn *c, bool aborted)`), `NetTcpConn` (opaque handle with `void *user_ctx` and `uint32_t idle_timeout_ms`), `NetTcp`.
  - Functions:
    - `void net_tcp_init(NetTcp *tcp, NetCore *core, uint16_t listen_port, const NetTcpCallbacks *cbs, void *app_ctx);`
    - `bool net_tcp_can_send(const NetTcpConn *conn);`
    - `bool net_tcp_send(NetTcp *tcp, NetTcpConn *conn, const uint8_t *data, size_t len, uint32_t now_ms);`
    - `void net_tcp_close(NetTcp *tcp, NetTcpConn *conn, uint32_t now_ms);`
    - `void net_tcp_abort(NetTcp *tcp, NetTcpConn *conn);`
    - `void net_tcp_send_window_update(NetTcp *tcp, NetTcpConn *conn, uint32_t now_ms);`
    - `void net_tcp_on_link(NetTcp *tcp, bool up);`
    - `void net_tcp_tick(NetTcp *tcp, uint32_t now_ms);`

- [ ] **Step 1: Write failing `tests/net_tcp_test.c` and register in `tests/run-host.ps1`**

Assert:
1. 3-way handshake (`SYN` -> `SYN+ACK` with `MSS=1460` option -> `ACK`) invokes `on_accept`, delivers in-order payload via `on_rx`, and ACKs with `rx_window()` value.
2. Out-of-order segment (`seq > rcv_nxt`) is NOT delivered to `on_rx` and emits an immediate duplicate ACK for `rcv_nxt`; subsequent retransmitted in-order segment delivers cleanly.
3. Dynamic zero-window back-pressure: when `rx_window()` returns `0`, ACK advertises `wnd = 0`; when `rx_window()` later returns `4096` and `net_tcp_send_window_update()` is called, an explicit ACK with `wnd = 4096` is transmitted.
4. Single-flight TX retransmit: `net_tcp_send()` buffers the unacked segment (`<= 1460 B`), retransmits after 250 ms RTO with exponential backoff (`250, 500, 1000, 2000, 4000 ms`), invokes `on_tx_ready` once ACKed, and aborts (`RST` + `on_close(aborted=true)`) after 5 failed retries.
5. **Review Focus #1 (parallel browser connections & `TIME_WAIT` recycling):** Open 4 concurrent sockets simultaneously -> all 4 establish; a 5th `SYN` while all 4 are `ESTABLISHED` gets immediate `RST` without disturbing the 4 active sockets; close socket 0 into `TIME_WAIT` -> a new `SYN` immediately reclaims the oldest `TIME_WAIT` slot (or reclaims after 2 s), and idle sockets close cleanly after `idle_timeout_ms`.
6. Graceful `FIN` in both directions (client-initiated `CLOSE_WAIT -> LAST_ACK` and server-initiated `FIN_WAIT_1 -> FIN_WAIT_2 -> TIME_WAIT`), plus `net_tcp_on_link(tcp, false)` aborts all sockets cleanly.

- [ ] **Step 2: Run test to verify it fails**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net -Case net-tcp`
Expected: FAIL (missing `net_tcp.h` / `net_tcp.c`).

- [ ] **Step 3: Implement `middleware/net/net_tcp.h` and `middleware/net/net_tcp.c`**

Implement 4-slot static TCP engine using wrap-safe 32-bit sequence comparisons (`(int32_t)(a - b)`), single-flight per-connection TX buffer (`4 * 1460 = 5,840 B`), dynamic `rx_window()` callback on every outgoing ACK/SYN-ACK, and `TIME_WAIT` slot reclamation on new `SYN` when no `CLOSED` slot is free.

- [ ] **Step 4: Run test to verify it passes**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net -Case net-tcp`
Expected: `PASS: Net/Debug (1 executables).`

- [ ] **Step 5: Commit**

```powershell
git add middleware/net/net_tcp.h middleware/net/net_tcp.c tests/net_tcp_test.c tests/run-host.ps1
git commit -m "feat(net): add static-pool zero-heap TCP engine with window back-pressure"
```

---

### Task 4: Streaming HTTP/1.1 Server, JSON Router & Gzipped Web UI Asset

**Files:**
- Create: `tools/net/webui.html`
- Create: `tools/net/pack_webui.py`
- Create: `middleware/net/net_webui_asset.h` (generated by `pack_webui.py`)
- Create: `middleware/net/net_http.h`
- Create: `middleware/net/net_http.c`
- Test: `tests/net_http_test.c`
- Modify: `tests/run-host.ps1` (register `net-http` in `Net` suite)

**Interfaces:**
- Consumes: `net_tcp_*`.
- Produces (`middleware/net/net_http.h`):
  - `typedef struct { ... } NetHttpAppOps;` callbacks:
    - `size_t (*build_status_json)(void *ctx, char *out, size_t cap);`
    - `size_t (*build_tracks_json)(void *ctx, const char *query, char *out, size_t cap);`
    - `size_t (*build_stats_json)(void *ctx, char *out, size_t cap);`
    - `size_t (*build_ota_status_json)(void *ctx, char *out, size_t cap);`
    - `int (*handle_control)(void *ctx, const char *body, size_t body_len, char *resp_json, size_t resp_cap);` (returns HTTP status code e.g. `200`, `400`, `409`)
    - `int (*ota_begin)(void *ctx, uint32_t content_length, char *err_msg, size_t err_cap);`
    - `int (*ota_write)(void *ctx, const uint8_t *data, size_t len, char *err_msg, size_t err_cap);`
    - `int (*ota_finish)(void *ctx, char *resp_json, size_t resp_cap);`
    - `void (*ota_abort)(void *ctx);`
    - `bool (*ota_busy_window_zero)(void *ctx);`
  - Functions:
    - `void net_http_init(NetHttp *http, NetTcp *tcp, const NetHttpAppOps *ops, void *app_ctx);`
    - `const NetTcpCallbacks *net_http_tcp_callbacks(void);`
    - `void net_http_set_webui_asset(NetHttp *http, const uint8_t *gzip_data, size_t gzip_len);`
    - `size_t net_http_json_escape(char *dst, size_t dst_cap, const char *src);`
    - `bool net_http_query_param(const char *query, const char *key, char *out, size_t cap);`
    - `bool net_http_json_get_str(const char *json, const char *key, char *out, size_t cap);`
    - `bool net_http_json_get_int(const char *json, const char *key, int32_t *out);`
    - `const NetHttpStats *net_http_stats(const NetHttp *http);`

- [ ] **Step 1: Build readable SPA source `tools/net/webui.html` + packer `tools/net/pack_webui.py` and generate `middleware/net/net_webui_asset.h`**

Create `tools/net/webui.html` implementing the dark Hi-Fi 3-tab mobile+desktop SPA (Now Playing with scrub/volume/5-band EQ/route/mode/fav, Library with format filter/favs/search/pagination, System & OTA with live Stats cards + stack bars + `.sfb` drag-and-drop uploader + reboot reconnect polling, zero external CDN dependencies).
Create `tools/net/pack_webui.py` that minifies whitespace safely, gzips at level 9, verifies output `<= 8192 B`, and writes `middleware/net/net_webui_asset.h` (`net_webui_html_gz[]` + `NET_WEBUI_HTML_GZ_LEN`).
Run: `python tools/net/pack_webui.py`
Expected: Generates `middleware/net/net_webui_asset.h` with gzip size `<= 8192 B`.

- [ ] **Step 2: Write failing `tests/net_http_test.c` and register in `tests/run-host.ps1`**

Assert:
1. `GET /` streams HTTP 200 with `Content-Encoding: gzip`, `Content-Type: text/html; charset=utf-8`, exact `Content-Length`, and multi-chunk payload matching `net_webui_html_gz` across TCP segments.
2. `GET /api/status`, `GET /api/tracks?fmt=flac&fav=1&q=test&off=0&lim=16`, `GET /api/stats`, `GET /api/ota/status` return HTTP 200 `application/json` with callback output; unknown path returns HTTP 404.
3. `POST /api/control` with split TCP header+body delivers full body (`{"cmd":"volume","value":65}`) to `handle_control` and returns its HTTP status/JSON.
4. **Review Focus #2 (`Expect: 100-continue` + split streaming `POST /api/ota`):** Send `POST /api/ota` header split across two TCP packets with `Expect: 100-continue` and `Content-Length: 4096` -> assert server immediately replies `HTTP/1.1 100 Continue\r\n\r\n`, then streams all body chunks to `ota_write`, calls `ota_finish`, and returns HTTP 200 JSON; aborting TCP mid-body invokes `ota_abort`; missing `Content-Length` returns HTTP 411; oversized headers (`> 1024 B`) return HTTP 431.
5. **Review Focus #3 (UTF-8 CJK + JSON escaping):** `net_http_json_escape()` preserves UTF-8 CJK bytes (`"周杰伦 - 晴天"`) verbatim while escaping `"`, `\`, `\r`, `\n`, `\t`, and `< 0x20` control chars without overflowing small buffers or splitting a multi-byte escape sequence.

- [ ] **Step 3: Run test to verify it fails**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net -Case net-http`
Expected: FAIL (missing `net_http.h` / `net_http.c`).

- [ ] **Step 4: Implement `middleware/net/net_http.h` and `middleware/net/net_http.c`**

Implement per-connection static HTTP parser/streamer (`4` connection contexts matching `NET_TCP_MAX_CONNS`, `1024 B` header buffer, `4096 B` shared JSON response scratch serialized per active responder, direct streaming from Flash `const uint8_t *` for `GET /`, `rx_window` returning `0` while `ota_busy_window_zero()` is true, `Connection: close` cleanly closing after response completion).

- [ ] **Step 5: Run test to verify it passes**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net -Case net-http`
Expected: `PASS: Net/Debug (1 executables).`

- [ ] **Step 6: Commit**

```powershell
git add tools/net/webui.html tools/net/pack_webui.py middleware/net/net_webui_asset.h middleware/net/net_http.h middleware/net/net_http.c tests/net_http_test.c tests/run-host.ps1
git commit -m "feat(net): add streaming HTTP/1.1 server, JSON router, and gzip Web UI"
```

---

### Task 5: SBSFU LAN OTA Staging State Machine

**Files:**
- Create: `middleware/net/net_ota.h`
- Create: `middleware/net/net_ota.c`
- Test: `tests/net_ota_test.c`
- Modify: `tests/run-host.ps1` (register `net-ota` in `Net` suite, compiling alongside real `boot/sbsfu_receipt.c` to prove binary compatibility!)

**Interfaces:**
- Consumes: `boot/sbsfu_layout.h` (`SBSFU_DOWNLOAD_QSPI_OFFSET = 0x00800000`, `SBSFU_DOWNLOAD_BYTES = 0x000C1000`, `SBSFU_IMAGE_OFFSET = 1024`, `SBSFU_PAYLOAD_MAX = 785408`, `SBSFU_NATIVE_TRAILER_BYTES = 672`, `SBSFU_SRAM_BASE`, `SBSFU_SRAM_STACK_LIMIT`, `SBSFU_VECTOR_BASE`), `boot/sbsfu_receipt.h` (`SBSFU_RECEIPT_QSPI_OFFSET = 0x009FD000`, `SBSFU_RECEIPT_RECORD_BYTES = 80`).
- Produces (`middleware/net/net_ota.h`):
  - `typedef enum { NET_OTA_IDLE, NET_OTA_HEADER, NET_OTA_STAGING, NET_OTA_REBOOT_PENDING, NET_OTA_ERROR } NetOtaState;`
  - `typedef struct { bool (*read)(void *ctx, uint32_t off, uint8_t *dst, size_t len); bool (*erase_4k)(void *ctx, uint32_t off); bool (*write)(void *ctx, uint32_t off, const uint8_t *src, size_t len); bool (*request_quiesce)(void *ctx); bool (*is_quiesced)(void *ctx); void (*release_quiesce)(void *ctx); bool (*is_usb_msc_active)(void *ctx); void (*on_progress)(void *ctx, uint32_t received, uint32_t total, const char *status); void (*reboot)(void *ctx); } NetOtaIo;`
  - `void net_ota_init(NetOta *ota, const NetOtaIo *io, void *io_ctx);`
  - `int net_ota_begin(NetOta *ota, uint32_t total_bytes, char *err_out, size_t err_cap);`
  - `int net_ota_write(NetOta *ota, const uint8_t *data, size_t len, char *err_out, size_t err_cap);`
  - `int net_ota_finish(NetOta *ota, uint32_t now_ms, char *resp_json, size_t resp_cap);`
  - `void net_ota_abort(NetOta *ota);`
  - `void net_ota_tick(NetOta *ota, uint32_t now_ms);` (fires `io->reboot()` 350 ms after `net_ota_finish` so HTTP 200 FIN/ACK finishes flushing)
  - `void net_ota_get_status(const NetOta *ota, NetOtaStatus *out);`

- [ ] **Step 1: Write failing `tests/net_ota_test.c` and register in `tests/run-host.ps1`**

Link `tests/net_ota_test.c` with `middleware/net/net_ota.c` and real `boot/sbsfu_receipt.c` (`/I"{0}\boot"`). Assert:
1. Valid `.sfb` (320 B `SFU1` header + 704 B `0xFF` pad + valid vector table + 12 KiB payload) streamed in irregular chunk sizes (e.g. 137 B, 1460 B, 512 B):
   - Stages every byte verbatim at `0x00800000`.
   - Calls real `sbsfu_receipt_match()` on the simulated QSPI image and asserts `SBSFU_RECEIPT_OK`!
   - Returns HTTP 200 JSON with `fwVersion` and `bytes`; `net_ota_tick(now + 350)` invokes `reboot()`.
2. **Review Focus #2 (dirty QSPI tail compatibility with SBSFU `VerifySlot()`):** Pre-fill `SLOT_DWL_1` and trailer `0x008C0000..0x008C0FFF` with `0xA5` garbage before upload -> after `net_ota_finish()`, assert EVERY byte from `0x00800000 + total_bytes` through `0x008C0FFF` is `0xFF`!
3. Invalid inputs rejected BEFORE touching QSPI (`erase_count == 0`, `write_count == 0`): USB MSC active (`409`), bad magic / bad `ProtocolVersion` / `FwVersion == 0` / `FwSize` mismatch with `Content-Length` / non-zero `Reserved` / invalid SP or non-Thumb PC vector (`400`), oversized `Content-Length > 0x000C1000 - 672` (`413`).
4. **Review Focus #5 (mid-transfer abort):** After writing 8 KiB, call `net_ota_abort()` -> assert `sbsfu_receipt_match()` returns `SBSFU_RECEIPT_MISSING`, `release_quiesce()` was called, and a subsequent clean upload succeeds.
5. Quiesce timeout (`is_quiesced()` stays false) returns HTTP `503` without erasing QSPI.

- [ ] **Step 2: Run test to verify it fails**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net -Case net-ota`
Expected: FAIL (missing `net_ota.h` / `net_ota.c`).

- [ ] **Step 3: Implement `middleware/net/net_ota.h` and `middleware/net/net_ota.c`**

Implement structural `SFU1` + vector pre-validation in RAM over the first 1032 bytes (`header` + initial SP/PC), quiesce wait (polling up to 2000 ms via bounded yields/ticks or immediate check), receipt-clear-first (`0x009FD000`), 4 KiB sector buffer with skip-if-already-`0xFF` erase optimization + readback verify, tail-sector `0xFF` sweep through `0x008C0FFF`, two-phase 80-byte receipt commit (`0..71` then `72..79` `'SFRCPT1\0'`) + readback verify, and 350 ms deferred reboot.

- [ ] **Step 4: Run test to verify it passes**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net -Case net-ota`
Expected: `PASS: Net/Debug (1 executables).`

- [ ] **Step 5: Commit**

```powershell
git add middleware/net/net_ota.h middleware/net/net_ota.c tests/net_ota_test.c tests/run-host.ps1
git commit -m "feat(net): add SBSFU LAN OTA QSPI staging state machine"
```

---

### Task 6: Bounded QSPI OTA Partition API & Quiesce Guard in `bsp/display.c`

**Files:**
- Modify: `bsp/display.h`
- Modify: `bsp/display.c`
- Modify: `tests/display_startup_test.c`

**Interfaces:**
- Consumes: `OsMutex` (`os_mutex_init/lock/unlock` initialized in `display_enable_task_sync()`), existing `enter_qspi_indirect` / `leave_qspi_indirect` / `qspi_write_enable` / `qspi_wait_wip_clear` in `bsp/display.c`.
- Produces (`bsp/display.h`):
  - Constants: `DISPLAY_QSPI_OTA_DWL_BASE = 0x00800000U`, `DISPLAY_QSPI_OTA_DWL_BYTES = 0x000C1000U`, `DISPLAY_QSPI_OTA_RECEIPT_BASE = 0x009FD000U`, `DISPLAY_QSPI_OTA_RECEIPT_BYTES = 0x00001000U`.
  - Functions:
    - `void display_qspi_set_ota_quiesced(bool quiesced);`
    - `bool display_qspi_ota_quiesced(void);`
    - `bool display_qspi_ota_read(uint32_t offset, uint8_t *data, size_t bytes);`
    - `bool display_qspi_ota_erase_4k(uint32_t offset);`
    - `bool display_qspi_ota_write(uint32_t offset, const uint8_t *data, size_t bytes);`

- [ ] **Step 1: Add failing QSPI OTA boundary & quiesce tests to `tests/display_startup_test.c`**

Extend `tests/display_startup_test.c` (Review Focus #4):
1. While `display_qspi_ota_quiesced() == false`, `display_qspi_ota_read/erase_4k/write` at `0x00800000` and `0x009FD000` all return `false` with zero QSPI commands issued.
2. After `display_qspi_set_ota_quiesced(true)`, operations inside `0x00800000..0x008C0FFF` and `0x009FD000..0x009FDFFF` succeed, restore QSPI memory-mapped mode afterward, and verify written bytes on readback.
3. Operations targeting forbidden zones — CJK fonts (`0x00000000`, `0x007FF000`), gap (`0x008C1000`), SBSFU anti-downgrade floor (`0x009FE000`, `0x009FF000`), settings journal (`0x00FFE000`), or spanning across boundaries (`0x008C0F00 + 512`) — ALL return `false` with zero QSPI commands issued.

- [ ] **Step 2: Run test to verify it fails**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Ui -Case display-startup`
Expected: FAIL (unresolved `display_qspi_ota_*`).

- [ ] **Step 3: Implement `display_qspi_ota_*` and `qspi_mutex` in `bsp/display.h` and `bsp/display.c`**

Initialize `qspi_mutex` inside `display_enable_task_sync()`, guard all `display_qspi_*` and `display_qspi_ota_*` calls with `qspi_mutex` when task sync is enabled, enforce `qspi_ota_span_valid()` + `ota_quiesced` check before `enter_qspi_indirect()`, and reuse the existing JEDEC read/erase/page-program helpers.

- [ ] **Step 4: Run test to verify it passes**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Ui -Case display-startup`
Expected: `PASS: Ui/Debug (1 executables).`

- [ ] **Step 5: Commit**

```powershell
git add bsp/display.h bsp/display.c tests/display_startup_test.c
git commit -m "feat(bsp): add quiesce-guarded bounded QSPI OTA staging API"
```

---

### Task 7: STM32F746G-DISCO Ethernet RMII Driver & Shared Event Wakeup

**Files:**
- Create: `bsp/eth_net.h`
- Create: `bsp/eth_net.c`
- Modify: `bsp/console.h`
- Modify: `bsp/console.c`
- Modify: `bsp/stm32f7xx_it.c`
- Modify: `config/stm32f7xx_hal_conf.h` (uncomment/add `#define HAL_ETH_MODULE_ENABLED` and `#include "stm32f7xx_hal_eth.h"`)
- Test: `tests/eth_net_test.c`
- Modify: `tests/console_test.c`
- Modify: `tests/run-host.ps1` (register `eth-net` in `Net` suite)

**Interfaces:**
- Consumes: CubeF7 `HAL_ETH` (`HAL_ETH_Init`, `HAL_ETH_Start_IT`, `HAL_ETH_Stop_IT`, `HAL_ETH_ReadData`, `HAL_ETH_Transmit`, `HAL_ETH_ReadPHYRegister`, `HAL_ETH_IRQHandler`), `console_signal_external_rx_from_isr()`.
- Produces (`bsp/eth_net.h`, `bsp/console.h`):
  - `void console_signal_external_rx_from_isr(void);`
  - `typedef struct { bool ready; bool link_up; uint32_t speed_mbps; bool full_duplex; uint32_t hal_status; uint32_t hal_error; uint32_t phy_id; uint32_t rx_frames; uint32_t tx_frames; uint32_t rx_drops; uint32_t tx_errors; uint32_t irq_count; } EthNetDiagnostics;`
  - `bool eth_net_init(void);` (non-blocking even if cable unplugged; returns `false` only on hardware/HAL init failure)
  - `bool eth_net_enable_task_sync(void);` (enables `ETH_IRQn` at priority `6U`)
  - `void eth_net_get_mac(uint8_t mac[6]);`
  - `bool eth_net_poll_link(bool *changed_out);` (polls `LAN8742A` BSR/SCSR, starts/stops MAC on transitions)
  - `size_t eth_net_rx_frame(uint8_t *dst, size_t cap);` (drains 1 received frame with D-Cache invalidate and recycles RX buffer)
  - `bool eth_net_tx_frame(const uint8_t *frame, size_t len);` (copies to 32-byte aligned TX slot, cleans D-Cache, transmits via `HAL_ETH_Transmit`)
  - `void eth_net_irq(void);` (invoked by `ETH_IRQHandler` in `bsp/stm32f7xx_it.c`)
  - `void eth_net_get_diagnostics(EthNetDiagnostics *out);`

- [ ] **Step 1: Add failing `console_signal_external_rx_from_isr` test in `tests/console_test.c` and failing `tests/eth_net_test.c`**

In `tests/console_test.c`: assert `console_signal_external_rx_from_isr()` wakes `console_wait_rx()` immediately without touching `rx_ring`.
In `tests/eth_net_test.c` (with `#define TEST_ETH_NET 1` using `tests/fakes/` HAL ETH stubs):
1. `eth_net_init()` derives deterministic unicast locally-administered MAC `02:53:59:xx:xx:xx` from `UID_BASE` and succeeds when `LAN8742A` reports link-down (Review Focus #5).
2. `eth_net_poll_link()` detects link-down -> link-up (`100M Full`), configures MAC speed/duplex, sets `PassAllMulticast`, and starts DMA; link-up -> link-down stops DMA cleanly.
3. `eth_net_tx_frame()` cleans D-Cache before `HAL_ETH_Transmit()`; `eth_net_rx_frame()` invalidates D-Cache before copying out and returns the buffer to the static 4-slot RX pool; `eth_net_irq()` invokes `console_signal_external_rx_from_isr()`.

- [ ] **Step 2: Run tests to verify they fail**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Diagnostics -Case console; powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net -Case eth-net`
Expected: FAIL.

- [ ] **Step 3: Implement `bsp/console.h/.c`, `config/stm32f7xx_hal_conf.h`, `bsp/stm32f7xx_it.c`, and `bsp/eth_net.h/.c`**

- In `bsp/console.c`: add `EVENT_EXT_WAKE = 2U`, wait on `EVENT_RX | EVENT_EXT_WAKE` in `console_wait_rx()`, add `console_signal_external_rx_from_isr()`.
- In `bsp/eth_net.c`: configure RMII GPIO (`PA1/2/7`, `PC1/4/5`, `PG11/13/14`, `GPIO_AF11_ETH`, `GPIO_SPEED_FREQ_VERY_HIGH`), place `rx_desc[4]` / `tx_desc[4]` in `#pragma location = ".dma"`, align `rx_buf[4][1536]` / `tx_buf[2][1536]` to 32 bytes, implement CubeF7 `HAL_ETH_RxAllocateCallback` / `HAL_ETH_RxLinkCallback` over the static 4-slot pool, enable `ETH_IRQn` at priority `6U`, wire `ETH_IRQHandler()` in `bsp/stm32f7xx_it.c`.

- [ ] **Step 4: Run tests to verify they pass**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Diagnostics -Case console; powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net -Case eth-net`
Expected: PASS on both.

- [ ] **Step 5: Commit**

```powershell
git add bsp/eth_net.h bsp/eth_net.c bsp/console.h bsp/console.c bsp/stm32f7xx_it.c config/stm32f7xx_hal_conf.h tests/eth_net_test.c tests/console_test.c tests/run-host.ps1
git commit -m "feat(bsp): add STM32F746 LAN8742A RMII driver and shared RX event wakeup"
```

---

### Task 8: UI Integration — SRAM1 `boot_vinyl` Recovery, `ota_view`, LAN Status & Remote Actions

**Files:**
- Modify: `app/player_ui.h`
- Modify: `app/player_ui.c`
- Modify: `tests/player_ui_test.c`

**Interfaces:**
- Consumes: `display_qspi_set_ota_quiesced()`.
- Produces (`app/player_ui.h`):
  - Extend `PlayerUiScreenId` with `PLAYER_UI_SCREEN_OTA`.
  - Extend `PlayerUiActionKind` with `PLAYER_UI_ACTION_NEXT`, `PLAYER_UI_ACTION_PREV`, `PLAYER_UI_ACTION_PLAY_MODE`, `PLAYER_UI_ACTION_TOGGLE_FAV`, `PLAYER_UI_ACTION_SCREEN`.
  - `typedef struct { bool active; uint8_t percent; uint32_t received_bytes; uint32_t total_bytes; char status[48]; } PlayerUiOtaState;`
  - `typedef struct { bool link_up; uint32_t speed_mbps; char ip[20]; char state[16]; } PlayerUiNetSummary;`
  - `typedef struct { uint8_t play_mode; bool is_favorite; int32_t track_index; char title[128]; char artist[128]; char album[128]; } PlayerUiTrackSummary;`
  - Functions:
    - `void player_ui_set_ota_state(const PlayerUiOtaState *state);`
    - `bool player_ui_is_ota_quiesced(void);`
    - `void player_ui_set_net_summary(const PlayerUiNetSummary *summary);`
    - `void player_ui_get_track_summary(PlayerUiTrackSummary *out);`
    - `bool player_ui_is_track_favorite(uint64_t path_hash);`

- [ ] **Step 1: Add failing UI regressions in `tests/player_ui_test.c`**

Assert:
1. `boot_vinyl_pixels` is allocated from `LV_MEM` during `player_ui_init()` and freed as soon as `boot_view` hides (verify `lv_mem_monitor` free bytes return to baseline before PNG artwork decode).
2. Calling `player_ui_set_ota_state({active=true, percent=42, ...})` switches `player_ui_step()` to `PLAYER_UI_SCREEN_OTA` (using Flash Montserrat fonts only, zero QSPI font glyph lookups while active!), calls `display_qspi_set_ota_quiesced(true)`, and returns `player_ui_is_ota_quiesced() == true`; clearing `active=false` restores `display_qspi_set_ota_quiesced(false)` and exits `ota_view`.
3. `player_ui_set_net_summary()` surfaces IP/link in `stats_view` and Library header badge; `PLAYER_UI_ACTION_NEXT/PREV/PLAY_MODE/TOGGLE_FAV` execute cleanly through `player_ui_step()`.

- [ ] **Step 2: Run test to verify it fails**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Ui -Case player-ui`
Expected: FAIL.

- [ ] **Step 3: Implement UI changes in `app/player_ui.h` and `app/player_ui.c`**

- Move `boot_vinyl_pixels` to `static BootVinylBuf *boot_vinyl_pixels;` allocated via `lv_malloc(sizeof(BootVinylBuf))` in `player_ui_init()` and freed (`lv_image_set_src(boot_vinyl, NULL); lv_free(boot_vinyl_pixels); boot_vinyl_pixels = NULL;`) when `boot_view` hides (and in cleanup).
- Create `ota_view` with solid `UI_BG_DEEP` background (`LV_GRAD_DIR_NONE`), `lv_font_montserrat_20` title `"LAN Firmware Update"`, `lv_bar` progress bar, and `lv_font_montserrat_14` status/bytes label. While `ota_requested` is active, skip `persist_store` QSPI writes and CJK rendering, render only `ota_view`, and maintain `display_qspi_set_ota_quiesced(true)`.
- Show LAN IP/link in `stats_view` (`stats_gfx_label` / dedicated LAN line) and compact `LAN` status dot in `library_view` header; publish thread-safe `PlayerUiTrackSummary` and `fav_hashes` snapshot for `net_service`.

- [ ] **Step 4: Run test to verify it passes**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Ui -Case player-ui`
Expected: `PASS: Ui/Debug (1 executables).`

- [ ] **Step 5: Commit**

```powershell
git add app/player_ui.h app/player_ui.c tests/player_ui_test.c
git commit -m "feat(ui): recover boot_vinyl SRAM1, add Flash-font ota_view and LAN status"
```

---

### Task 9: Application Network Service, UART `net` Command & `status_report_task` Integration

**Files:**
- Create: `app/net_service.h`
- Create: `app/net_service.c`
- Modify: `app/status_report.c`
- Modify: `app/uart_cmd.c`
- Modify: `app/main.c`
- Modify: `tests/status_report_test.c`
- Modify: `tests/uart_cmd_test.c`
- Modify: `tests/run-host.ps1` (update `status-report` / `uart-cmd` if needed + add `net-service` host test `tests/net_service_test.c`)

**Interfaces:**
- Consumes: `eth_net_*`, `net_core_*`, `net_dhcp_*`, `net_mdns_*`, `net_tcp_*`, `net_http_*`, `net_ota_*`, `display_qspi_ota_*`, `player_*`, `player_ui_*`, `app_version_*`.
- Produces (`app/net_service.h`):
  - `typedef struct { bool eth_ready; bool link_up; uint32_t speed_mbps; uint32_t ip; uint32_t mask; uint32_t gw; uint8_t mac[6]; const char *dhcp_state; const char *ota_state; uint32_t rx_frames; uint32_t tx_frames; uint32_t eth_errors; uint32_t http_requests; } NetServiceDiagnostics;`
  - `bool net_service_init(void);` (called in `main.c` before `os_start()`, non-fatal if cable unplugged)
  - `bool net_service_enable_task_sync(void);`
  - `void net_service_poll(uint32_t now_ms);` (called in `status_report_task` wake loop — drains RX frames, ticks DHCP/mDNS/TCP/OTA, polls PHY link every 500 ms, pushes `PlayerUiNetSummary` to UI on change)
  - `bool net_service_active_fast_poll(void);` (returns `true` when link is up so `status_report_task` uses 20 ms max wait slice instead of 1000 ms)
  - `void net_service_get_diagnostics(NetServiceDiagnostics *out);`
  - `int net_service_format_status(char *buf, size_t cap);` (formats `[net] link=... speed=... ip=... dhcp=... rx=... tx=... http=... ota=... err=...\r\n`)

- [ ] **Step 1: Update `tests/status_report_test.c`, `tests/uart_cmd_test.c`, and write failing `tests/net_service_test.c`**

- `tests/status_report_test.c`: expand `phase_writes[4]`, stub `net_service_poll` / `net_service_format_status` / `net_service_active_fast_poll`, assert `[net]` line is emitted every second and `net_service_poll()` runs on wakeups.
- `tests/uart_cmd_test.c`: add `net` command test asserting `[cmd] ok net link=1 speed=100 ip=192.168.1.42 ...`.
- `tests/net_service_test.c`: test REST JSON builders (`/api/status`, `/api/tracks` with format+fav+substring filter, `/api/stats`) and `POST /api/control` dispatching to both `player_request()` and `player_ui_request_action()`.

- [ ] **Step 2: Run tests to verify they fail**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Diagnostics; powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net -Case net-service`
Expected: FAIL.

- [ ] **Step 3: Implement `app/net_service.h/.c` and wire into `app/status_report.c`, `app/uart_cmd.c`, and `app/main.c`**

- In `app/main.c`: call `net_service_init()` after `display_init()` (log `[boot] eth=...` non-fatally) and `net_service_enable_task_sync()` after `os_init()`.
- In `app/status_report.c`: call `net_service_poll(os_time_ms())` in the inner wakeup loop (wait `min(remaining, net_service_active_fast_poll() ? 20U : remaining)` inside `console_wait_rx()`) and emit the `[net]` line alongside `[mp3]`/`[fault]`/`[ui]`/`[stack]`.
- In `app/uart_cmd.c`: add `net` command handler using `net_service_get_diagnostics()`.
- In `app/net_service.c`: wire all `NetHttpAppOps` + `NetOtaIo` (calling `display_qspi_ota_*`, `player_request(PLAYER_COMMAND_STOP, ...)`, `player_ui_set_ota_state()`, and `NVIC_SystemReset()` on target).

- [ ] **Step 4: Run tests to verify they pass**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Diagnostics; powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net`
Expected: PASS on all Diagnostics and Net executables.

- [ ] **Step 5: Commit**

```powershell
git add app/net_service.h app/net_service.c app/status_report.c app/uart_cmd.c app/main.c tests/net_service_test.c tests/status_report_test.c tests/uart_cmd_test.c tests/run-host.ps1
git commit -m "feat(app): integrate LAN service, Web API bridge, and UART net diagnostics"
```

---

### Task 10: IAR Project Wiring, Full Verification, Signed Builds & Live SBSFU Dual-Path Hardware Test

**Files:**
- Modify: `iar/SY-RTOS-MP3Player.ewp` (add `stm32f7xx_hal_eth.c` in `HAL`, `bsp/eth_net.c` in `Board`, `app/net_service.c` in `Application`, new `Net` group with `middleware/net/*.c`, add `$PROJ_DIR$\..\middleware\net` include path, apply `-Ohs` per `AGENTS.md` to `Net` group and `eth_net.c`)
- Modify: `iar/stack_usage.suc` (add `ETH_IRQHandler` interrupt root and ETH/net indirect callback annotations)
- Modify: `docs/sbsfu-uart-update.md` (document LAN OTA usage alongside UART Ymodem and record Phase 1 verification results)

- [ ] **Step 1: Update `iar/SY-RTOS-MP3Player.ewp` and `iar/stack_usage.suc`**

Add all new source files, include path `$PROJ_DIR$\..\middleware\net`, `-Ohs` (`CCAllowList` `11111110`, `CCOptLevel=3`, `CCOptLevelSlave=3`, `CCOptStrategy=2`) on `Net` group and `eth_net.c` in `Debug` (and check `Secure` config inherits/applies matching settings), and register `ETH_IRQHandler` + net/HAL_ETH callbacks in `iar/stack_usage.suc`.

- [ ] **Step 2: Run full host test suite in Debug and Release**

Run:
```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite All -Configuration Debug
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite All -Configuration Release
```
Expected: `PASS: All/Debug.` and `PASS: All/Release.` (all suites including `Net` and `Boot`, 0 errors, 0 warnings).

- [ ] **Step 3: Build IAR `Debug` and signed `Secure` bundles (`v1.2.0-sec3` and `v1.2.1-sec3`)**

Run:
```powershell
& "C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\iarbuild.exe" "iar\SY-RTOS-MP3Player.ewp" -make Debug
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\sbsfu\build-secure.ps1 -KeyPath .local\sbsfu-keys\dev_ecdsa_p256.pem -AppVersion 1.2.0 -SecurityCounter 3 -InitialFloor 1 -OutputDir iar\Secure\Signed\v1_2_0
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\sbsfu\build-secure.ps1 -KeyPath .local\sbsfu-keys\dev_ecdsa_p256.pem -AppVersion 1.2.1 -SecurityCounter 3 -InitialFloor 1 -OutputDir iar\Secure\Signed\v1_2_1
```
Expected: 0 errors, 0 warnings, `PASS: maps verified (sdram_free >= 102400 B)`, `PASS: Secure SBSFU bundle built and cryptographically verified`, and inspect `iar\Secure\List\SY-RTOS-MP3Player.map` to confirm Flash `<= 675 KiB`, SRAM1 headroom `>= 10 KiB`, `.dma` fits `0x2004C000..0x2004FFFF`.

- [ ] **Step 4: Commit code & verify clean git state before hardware test**

```powershell
git add iar/SY-RTOS-MP3Player.ewp iar/stack_usage.suc
git commit -m "build(iar): wire Ethernet RMII and zero-heap LAN OTA stack"
```

- [ ] **Step 5: Live STM32F746G-Discovery Dual-SBSFU Hardware Verification (with user at board)**

1. **UART Ymodem SBSFU Upgrade (`-> v1.2.0-sec3`):** Hold `B1 + Reset`, upload `iar\Secure\Signed\v1_2_0\SY-RTOS-MP3Player_v1.2.0-sec3.sfb` via Ymodem-1K, verify SBSFU ECDSA-P256 authentication, floor advance (`floor=3`), and boot banner `fw=1.2.0 sec=3`.
2. **LAN Bring-Up & Coexistence:** Plug Ethernet cable into LAN -> confirm DHCP IP via `Stats` screen and UART `net`, `ping <ip>`, open `http://mp3player.local/` (or `http://<ip>/`), play FLAC/MP3 while browsing/controlling via Web UI -> verify zero `underrun`, `dec_err`, `sd_err`, or `fault` on UART.
3. **100 Mbps LAN OTA Upgrade (`v1.2.0-sec3 -> v1.2.1-sec3`):** Upload `iar\Secure\Signed\v1_2_1\SY-RTOS-MP3Player_v1.2.1-sec3.sfb` via Web UI or `curl --data-binary @iar\Secure\Signed\v1_2_1\SY-RTOS-MP3Player_v1.2.1-sec3.sfb http://<ip>/api/ota` -> verify `ota_view` progress, HTTP 200, automatic reboot, SBSFU install, and boot banner `fw=1.2.1 sec=3` with CJK fonts & persisted settings intact.
4. **Negative LAN OTA Tests:** Upload a corrupt non-SFU file (expect HTTP 400, no reboot) and `iar\Secure\Signed\v1\SY-RTOS-MP3Player_v1.0.0-sec1.sfb` (expect SBSFU `version reject`, automatic receipt cleanup, and clean boot back into untouched `v1.2.1-sec3`).
5. Update `docs/sbsfu-uart-update.md` with LAN OTA instructions and recorded hardware results, and commit.
