# Phase 3: LAN Audio Receiver (UDP PCM DAC, WebSocket Cast & HTTP/ICY Radio) Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Turn the STM32F746G-Discovery into a unified three-source Hi-Fi Network Audio Receiver — UDP port `4010` lossless PCM Network DAC (with PC WASAPI Loopback/FFmpeg/tone sender), zero-install browser WebSocket Direct Cast (`ws://mp3player.local/ws/audio`), and standalone outbound HTTP/ICY Web Radio (`http://host[:port]/path`) — reusing existing WM8994 hardware controls, LCD 16-band spectrum, and idle audio buffers with zero bootloader changes.

**Architecture:** Extract a shared RFC 1035 `net_dns` helper for SNTP and Radio; reuse `65,536 B` inside the idle `98,816 B` `decoder_sdram` union (`net_pcm_ring`) for both UDP `4010` (`net_audio`) and RFC 6455 WebSocket (`net_ws` inside existing `NetHttpConn`); add outbound `NET_TCP_SYN_SENT` client support to the existing `5`-slot `NetTcp` pool for `net_radio` (HTTP/1.0 + ICY demuxer feeding `player.c`'s existing `32 KiB` `encoded` ring); add `PLAYER_COMMAND_NET_PCM` and `PLAYER_COMMAND_NET_STREAM` in `app/player.c` plus `<= 96 B` anti-stall UART telemetry chunking in `app/status_report.c`.

**Tech Stack:** C11 (`--fpu=None`, integer-only, zero C heap, `CCDiagWarnAreErr=1`, `--require_prototypes`), IAR EWARM 9.1 (`Debug` & `Secure`), STM32F746G-Discovery (`WM8994` + `SAI2` DMA + `LAN8742A` 100M RMII), LVGL 9.x, MSVC C11 `/W4 /WX` host tests, Python 3 (`pack_webui.py`, `lan_dac_sender.py`), ST SBSFU 2.9.0 (`boot/` untouched).

**Spec:** [docs/superpowers/specs/2026-12-23-lan-audio-receiver-design.md](../specs/2026-12-23-lan-audio-receiver-design.md)

## Global Constraints

- Hardware target: STM32F746G-Discovery (`--fpu=None`, integer-only, zero `malloc`/`free` in `bsp/`, `middleware/`, `app/`).
- Do not modify `boot/` or any `third_party/*` submodule (`third_party/lvgl`, `third_party/stm32cubef7`, `third_party/sy-rtos`).
- Preserve `CCDiagWarnAreErr=1`, `--require_prototypes`, MSVC `/W4 /WX`, unique `.c` basenames per IAR `<group>`, and `-Ohs` (`CCAllowList` `11111110`, `CCOptLevel=3`, `CCOptLevelSlave=3`, `CCOptStrategy=2`) on the `Net` group.
- Memory & stack gates (from `main` `5089189` baseline: Active Flash free `64,255 B`, SRAM1 free `5,180 B`, `.dma` free `2,752 B`, `.sdram` free `108,104 B`):
  - `.sdram` free headroom `>= 102,400 B` (`verify-image.py` gate; Phase 3 `.sdram` delta `<= 512 B` for `NetWsParser` + ops in `NetHttp`, saving internal SRAM1; `sizeof(DecoderSdramScratch)` unchanged at `98,816 B`).
  - `.dma` delta `0 B` (`2,752 B` free).
  - `NetTcp` stays at `NET_TCP_MAX_CONNS = 5U` (`0` new `NetTcpConn` slots); `NetCore` stays at `NET_UDP_MAX_HANDLERS = 6U` (`0 B` growth).
  - SRAM1 growth `<= ~2.5 KiB`, Active Flash growth `<= ~30 KiB`, gzipped Web UI `<= 12,288 B` (`12 KiB`).
  - `PersistRecord` remains completely untouched (`PERSIST_VERSION = 1`, `sizeof == 2048U`).
- Priority order (strict): `LAN OTA / USB MSC > Music Alarm > Explicit SD / WS Cast / HTTP Radio > Auto-accept UDP 4010`.
- Supported hardware PCM rates: `32000`, `44100`, `48000` Hz, 16-bit LE stereo interleaved (`PLAYER_PCM_FRAMES = 1152U`, `PLAYER_PCM_CHANNELS = 2U`).

## Review Focus

1. **1 s UART telemetry (~67 ms at 115200 8N1) overflowing the 4-descriptor (~29 ms) Ethernet RX ring during 48 kHz UDP PCM streaming:** `app/status_report.c` MUST slice telemetry writes into `<= 96 B` (`8.3 ms`) chunks when `net_service_active_fast_poll()` is true, polling `net_service_poll()` between slices without splitting or corrupting log semantics. *(Pinned in Task 7 `status_report_test.c`)*
2. **Unaligned and multi-segment masked RFC 6455 WebSocket binary frames (`payload_len % 4 != 0`, 4-byte mask split across TCP segments, `opcode 0x0` continuations):** `net_ws.c` MUST preserve 0..3 leftover tail bytes across chunks/frames (`rem[4]`) so L/R stereo 16-bit alignment is never inverted and zero samples are dropped. *(Pinned in Task 5 `net_ws_test.c`)*
3. **Exact `icy-metaint` metadata boundary straddling TCP segments + `https://` redirect on `301`/`302`/`307`/`308`:** `net_radio.c` MUST strip `1 + L * 16` metadata bytes with zero byte leakage into the MP3 decoder, extract `StreamTitle`, and cleanly reject `https://` URLs/redirects. *(Pinned in Task 6 `net_radio_test.c`)*
4. **Live HTTP/ICY MP3 mid-frame join & transient `>250 ms` TCP RTO jitter:** `app/player.c` MUST skip leading partial-frame garbage (`<= 16,384 B`) until valid MP3 frame lock and enter non-fatal `PCM_REBUFFER` silence-fade hold instead of aborting to `PLAYER_ERROR` after 17 ms. *(Pinned in Task 7 `player_test.c`)*
5. **Multi-source arbitration & SD bookmark integrity (UDP arriving during WS/Radio, Alarm firing during UDP/Radio, OTA/USB MSC entering during active stream):** UDP MUST NOT hijack active WS/Radio; Alarm/OTA/USB MSC MUST immediately stop Network Audio; SD `persist_state.last_*` MUST remain untouched across Network Audio sessions. *(Pinned in Task 8 `player_ui_test.c` & Task 9 `net_service_test.c`)*

---

## File Map

| Module / Responsibility | Files |
| --- | --- |
| Shared RFC 1035 DNS helper | `middleware/net/net_dns.h`, `middleware/net/net_dns.c`, `middleware/net/net_sntp.c`, `tests/net_dns_test.c` |
| Zero-extra-RAM 64 KiB PCM jitter ring | `middleware/decoders/decoder_sdram.h`, `middleware/net_pcm_ring.h`, `middleware/net_pcm_ring.c`, `tests/net_pcm_ring_test.c` |
| UDP `4010` (`SYNA` v1) PCM DAC receiver | `middleware/net/net_audio.h`, `middleware/net/net_audio.c`, `tests/net_audio_test.c` |
| Outbound TCP client (`SYN_SENT`) + 5-slot dynamic cap | `middleware/net/net_tcp.h`, `middleware/net/net_tcp.c`, `tests/net_tcp_test.c` |
| RFC 6455 WebSocket audio + HTTP `/ws/audio` & `/api/stream` | `middleware/net/net_ws.h`, `middleware/net/net_ws.c`, `middleware/net/net_http.h`, `middleware/net/net_http.c`, `tests/net_ws_test.c`, `tests/net_http_test.c` |
| Outbound HTTP/ICY radio & LAN stream pull | `middleware/net/net_radio.h`, `middleware/net/net_radio.c`, `tests/net_radio_test.c` |
| Dual Network Audio player modes + anti-stall UART chunking | `app/player.h`, `app/player.c`, `app/status_report.c`, `tests/player_test.c`, `tests/status_report_test.c` |
| LCD Network Audio UI, Web UI Stream tab & PC sender | `app/player_ui.h`, `app/player_ui.c`, `tools/net/pack_webui.py`, `tools/net/webui.html`, `middleware/net/net_webui_asset.h`, `tools/net/lan_dac_sender.py`, `tests/player_ui_test.c` |
| App wiring (`net_service`, `uart_cmd`) & source arbitration | `app/net_service.h`, `app/net_service.c`, `app/uart_cmd.c`, `tests/net_service_test.c`, `tests/uart_cmd_test.c` |
| IAR build, stack analysis, signed `v1.4.0-sec3` & live board test | `iar/SY-RTOS-MP3Player.ewp`, `iar/stack_usage.suc`, `tests/run-host.ps1`, `docs/sbsfu-uart-update.md` |

---

### Task 1: Shared Zero-Heap DNS Module (`net_dns`) & `net_sntp` Refactor

**Files:**
- Create: `middleware/net/net_dns.h`
- Create: `middleware/net/net_dns.c`
- Modify: `middleware/net/net_sntp.c`
- Create: `tests/net_dns_test.c`
- Modify: `tests/run-host.ps1` (add `net-dns` case to `Net`; add `middleware\net\net_dns.c` to `net-sntp` and `net-service`)

**Interfaces:**
- Consumes: `net_core.h` (`net_be16`, `net_be32`, `net_put_be16`, `net_put_be32`).
- Produces in `middleware/net/net_dns.h`:
  - `#define NET_DNS_SERVER_PORT 53U`
  - `#define NET_DNS_HDR_LEN 12U`
  - `#define NET_DNS_QUERY_MAX_LEN 288U`
  - `size_t net_dns_build_query(uint8_t *out, size_t cap, uint16_t tx_id, const char *hostname);`
  - `bool net_dns_parse_first_a(const uint8_t *pkt, size_t len, uint16_t expected_id, uint32_t *ip_out);`
  - `bool net_dns_parse_ipv4_literal(const char *str, uint32_t *ip_out);`

- [ ] **Step 1: Create failing `tests/net_dns_test.c` and register `net-dns` (and `net_dns.c` in `net-sntp`/`net-service`) in `tests/run-host.ps1`**

Tests in `tests/net_dns_test.c`:
1. `net_dns_build_query()` encodes `"ntp.aliyun.com"` and `"ice1.somafm.com"` with `RD=1, QDCOUNT=1, QTYPE=A (1), QCLASS=IN (1)`; rejects empty host, leading/trailing/double dots, label > 63 bytes, hostname > 253 bytes, or insufficient `cap`.
2. `net_dns_parse_first_a()` extracts first valid non-zero/non-broadcast IPv4 A record across CNAME + compressed name pointer (`0xC0 0x0C`), rejects mismatched `tx_id`, `QR=0`, `RCODE!=0`, `TC=1`, `0.0.0.0`, `255.255.255.255`.
3. Bounded malformed/cyclic pointer rejection: self-loop `0xC0 0x0C`, 2-node cycle, pointer into 12-byte header (`0xC0 0x00`), truncated 1-byte pointer (`0xC0` at EOF), pointer past EOF, reserved label bits `0x40`/`0x80`, and truncated RR `RDLENGTH`.
4. `net_dns_parse_ipv4_literal()` accepts `"0.0.0.0"` (returns `0`), `"192.168.31.208"`, `"203.107.6.88"`; rejects `"01.2.3.4"` (leading zero), `"256.1.1.1"`, `"1.2.3"`, `"1.2.3.4:80"`, `""`, trailing spaces.

- [ ] **Step 2: Run `net-dns` test to verify RED**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net -Case net-dns`
Expected: FAIL (`net_dns.c` / `net_dns.h` missing).

- [ ] **Step 3: Implement `middleware/net/net_dns.h/.c` and refactor `middleware/net/net_sntp.c` to call `net_dns_*`**

- Move the RFC 1035 encoder and bounded A-record parser cleanly from `net_sntp.c` into `net_dns.c`, adding `net_dns_parse_ipv4_literal()` and supporting hostnames up to `253` bytes (`NET_DNS_QUERY_MAX_LEN = 288U`, while `net_sntp.c` can keep a `64 B` stack buffer for its fixed short domains).
- Remove duplicate static DNS encoder/parser from `net_sntp.c` and call `net_dns_build_query()` / `net_dns_parse_first_a()`.

- [ ] **Step 4: Run `Net` suite (Debug & Release) to verify GREEN**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net -Configuration Debug; powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net -Configuration Release`
Expected: PASS (10/10 `Net` executables in Debug & Release, 0 warnings).

- [ ] **Step 5: Commit**

```powershell
git add middleware/net/net_dns.h middleware/net/net_dns.c middleware/net/net_sntp.c tests/net_dns_test.c tests/run-host.ps1
git commit -m "refactor(net): extract shared zero-heap RFC 1035 DNS helper for SNTP and radio"
```

---

### Task 2: Zero-Extra-RAM 64 KiB PCM Jitter Ring (`decoder_sdram` + `net_pcm_ring`)

**Files:**
- Modify: `middleware/decoders/decoder_sdram.h`
- Create: `middleware/net_pcm_ring.h`
- Create: `middleware/net_pcm_ring.c`
- Create: `tests/net_pcm_ring_test.c`
- Modify: `tests/run-host.ps1` (add `net-pcm-ring` to `Net` suite)

**Interfaces:**
- Consumes: `player_config.h` (`PLAYER_PCM_FRAMES = 1152U`, `PLAYER_PCM_CHANNELS = 2U`).
- Produces in `middleware/decoders/decoder_sdram.h`:
  - `#define NET_PCM_RING_FRAMES 16384U`
  - `struct { int16_t pcm_ring[NET_PCM_RING_FRAMES * PLAYER_PCM_CHANNELS]; } net_pcm;` inside `DecoderSdramScratch` union (`0 B` size increase over `98,816 B`).
- Produces in `middleware/net_pcm_ring.h`:
  - `typedef struct { uint32_t overruns; uint32_t underruns; int32_t drift_samples; uint32_t used_frames; uint32_t target_frames; bool ready; } NetPcmRingStats;`
  - `void net_pcm_ring_init(NetPcmRing *ring, int16_t *storage, uint32_t capacity_frames, uint32_t target_frames, bool drift_enabled);`
  - `void net_pcm_ring_reset(NetPcmRing *ring);`
  - `uint32_t net_pcm_ring_write(NetPcmRing *ring, const int16_t *pcm, uint32_t frames);` (returns frames written; drops oldest on overflow and increments `overruns`)
  - `uint32_t net_pcm_ring_write_silence(NetPcmRing *ring, uint32_t frames);`
  - `uint32_t net_pcm_ring_used_frames(const NetPcmRing *ring);`
  - `uint32_t net_pcm_ring_free_frames(const NetPcmRing *ring);`
  - `uint8_t net_pcm_ring_fill_pct(const NetPcmRing *ring);`
  - `bool net_pcm_ring_is_ready(const NetPcmRing *ring);`
  - `bool net_pcm_ring_read_block(NetPcmRing *ring, int16_t *dst, uint32_t frames, bool *underrun_out, int8_t *drift_out);`
  - `void net_pcm_ring_get_stats(const NetPcmRing *ring, NetPcmRingStats *out);`

- [ ] **Step 1: Create failing `tests/net_pcm_ring_test.c` and register `net-pcm-ring` in `tests/run-host.ps1`**

Tests in `tests/net_pcm_ring_test.c`:
1. `_Static_assert(sizeof(decoder_sdram.net_pcm) <= sizeof(decoder_sdram))` and `sizeof(decoder_sdram) == 98816U` (zero `.sdram` growth).
2. Prefill gate: `net_pcm_ring_is_ready()` stays `false` until `used_frames >= target_frames` (`3840` frames), then latches `true`; bit-exact stereo PCM passes verbatim across ring wraparound when `used_frames` stays inside deadband `[target/2, target*7/4]`.
3. Overrun drops oldest unread frames cleanly (keeping newest audio, incrementing `overruns`, keeping `used_frames == capacity_frames`).
4. Underrun PLC: reading `1152` frames when only `200` frames are buffered sets `*underrun_out = true`, increments `underruns`, smoothly ramps tail toward `0` over up to 32 samples, fills remainder with `0`, and applies a 32-sample linear fade-in on the next populated read (no step jump from `0` to `20000`).
5. Adaptive clock drift (`drift_enabled = true`): high-water (`used > target * 7 / 4`) consumes `1153` frames with `*drift_out = -1` (blending last pair); low-water (`used < target / 2 && used >= 1152`) consumes `1151` frames with `*drift_out = +1` (interpolating midpoint); with `drift_enabled = false`, consumes exact `1152` frames (`*drift_out = 0`) at all fill levels.

- [ ] **Step 2: Run `net-pcm-ring` test to verify RED**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net -Case net-pcm-ring`
Expected: FAIL.

- [ ] **Step 3: Update `middleware/decoders/decoder_sdram.h` and implement `middleware/net_pcm_ring.h/.c`**

- Guard `head`/`tail` updates with portable PRIMASK helper (`__get_PRIMASK`/`__disable_irq`/`__set_PRIMASK` under `__ICCARM__`, no-op critical section on single-threaded host build, matching `bsp/audio_dma_state.c` / `bsp/console.c` portability patterns — no HAL include needed in `net_pcm_ring.c`!).
- Implement disjoint-segment circular copy, `32`-sample linear fade-out/fade-in PLC (`last_l`/`last_r` tracking), and ±1-frame integer drift adjustment.

- [ ] **Step 4: Run `net-pcm-ring` & `Decoder` tests (Debug & Release) to verify GREEN**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net -Case net-pcm-ring -Configuration Debug; powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net -Case net-pcm-ring -Configuration Release`
Expected: PASS (0 warnings).

- [ ] **Step 5: Commit**

```powershell
git add middleware/decoders/decoder_sdram.h middleware/net_pcm_ring.h middleware/net_pcm_ring.c tests/net_pcm_ring_test.c tests/run-host.ps1
git commit -m "feat(audio): add zero-extra-SDRAM 64 KiB PCM jitter ring with PLC and drift control"
```

---

### Task 3: UDP Port `4010` (`SYNA` v1) Network DAC Receiver

**Files:**
- Create: `middleware/net/net_audio.h`
- Create: `middleware/net/net_audio.c`
- Create: `tests/net_audio_test.c`
- Modify: `tests/run-host.ps1` (add `net-audio` to `Net` suite)

**Interfaces:**
- Consumes: `NetCore` (`net_core_register_udp`, `net_core_send_udp`).
- Produces in `middleware/net/net_audio.h`:
  - `#define NET_AUDIO_UDP_PORT 4010U`
  - `#define NET_AUDIO_HDR_LEN 16U`
  - `#define NET_AUDIO_MAX_PKT_FRAMES 352U`
  - `#define NET_AUDIO_IDLE_TIMEOUT_MS 2500U`
  - `typedef enum { NET_AUDIO_PKT_PCM = 1, NET_AUDIO_PKT_META = 2, NET_AUDIO_PKT_STOP = 3, NET_AUDIO_PKT_PING = 4 } NetAudioPktKind;`
  - `typedef struct { bool (*on_start)(void *ctx, uint32_t sample_rate, uint32_t sender_ip); void (*on_pcm)(void *ctx, const int16_t *pcm, uint32_t frames); void (*on_silence)(void *ctx, uint32_t frames); void (*on_meta)(void *ctx, const char *title, const char *artist, const char *source); void (*on_stop)(void *ctx); uint8_t (*get_fill_pct)(void *ctx); } NetAudioOps;`
  - `void net_audio_init(NetAudio *aud, NetCore *core, const NetAudioOps *ops, void *ops_ctx);`
  - `void net_audio_set_enabled(NetAudio *aud, bool enabled);` (defaults to `true` in `net_audio_init()`)
  - `void net_audio_set_suppressed(NetAudio *aud, bool suppressed);` (stops active session cleanly when `true`)
  - `void net_audio_stop(NetAudio *aud);`
  - `void net_audio_tick(NetAudio *aud, uint32_t now_ms);`
  - `bool net_audio_is_active(const NetAudio *aud);`
  - `uint32_t net_audio_sample_rate(const NetAudio *aud);`
  - `void net_audio_get_stats(const NetAudio *aud, NetAudioStats *out);`

- [ ] **Step 1: Create failing `tests/net_audio_test.c` and register `net-audio` in `tests/run-host.ps1`**

Tests in `tests/net_audio_test.c`:
1. Valid `SYNA` v1 `PCM` packet (`48000 Hz`, `352` stereo frames = `1408 B`) locks sender `(src_ip, src_port)`, invokes `on_start(48000, ip)` + `on_pcm(..., 352)`, rejects bad magic, bad version, unsupported rate (`96000`), unaligned payload (`len % 4 != 0`), or `> 352` frames.
2. Sequence gap handling: `seq 1 -> seq 4` (2 lost packets) increments `packets_lost += 2` and invokes `on_silence(2 * 352)` before `on_pcm`; large jump `seq 4 -> seq 20` resyncs without flooding silence; duplicate/old packet dropped cleanly.
3. `META` packet parses NUL-separated `title\0artist\0source\0` (truncating/sanitizing control chars and missing NUL safely) and invokes `on_meta()`; `PING` replies via `net_core_send_udp()` with exact 16-byte `SYNR` packet echoing `seq`, `active_rate`, and `fill_pct`.
4. Sender lock ignores PCM from a different IP/port while active; `STOP` from active sender (or `2500 ms` idle tick timeout) calls `on_stop()` and unlocks; rate change from active sender (`48000 -> 44100`) cleanly restarts via `on_start(44100, ip)`.
5. `net_audio_set_enabled(false)` or `net_audio_set_suppressed(true)` stops an active session and rejects incoming `PCM` (while `PING` still replies with idle/rejected status byte).

- [ ] **Step 2: Run `net-audio` test to verify RED**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net -Case net-audio`
Expected: FAIL.

- [ ] **Step 3: Implement `middleware/net/net_audio.h/.c`**

- Register UDP port `NET_AUDIO_UDP_PORT (4010U)` in `net_audio_init()`, default `enabled = true`.
- Unpack little-endian 16-bit PCM safely (on ARM Cortex-M7 & x86 little-endian, validate alignment or copy into aligned `int16_t pcm_tmp[NET_AUDIO_MAX_PKT_FRAMES * 2U]` on stack/struct — wait: keeping a `1,408 B` aligned buffer inside `NetAudio` would cost SRAM1, whereas copying in `128`-frame `512 B` stack chunks keeps stack tiny and SRAM1 footprint `~320 B`!).

- [ ] **Step 4: Run `Net` suite (Debug & Release) to verify GREEN**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net -Case net-audio -Configuration Debug; powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net -Case net-audio -Configuration Release`
Expected: PASS (0 warnings).

- [ ] **Step 5: Commit**

```powershell
git add middleware/net/net_audio.h middleware/net/net_audio.c tests/net_audio_test.c tests/run-host.ps1
git commit -m "feat(net): add UDP port-4010 SYNA v1 PCM network DAC receiver"
```

---

### Task 4: Outbound TCP Client (`net_tcp_connect`) & Dynamic 5-Slot Pool Sharing

**Files:**
- Modify: `middleware/net/net_tcp.h`
- Modify: `middleware/net/net_tcp.c`
- Modify: `tests/net_tcp_test.c`

**Interfaces:**
- Consumes: `NetCore`.
- Produces in `middleware/net/net_tcp.h`:
  - `NET_TCP_SYN_SENT` in `NetTcpState` enum.
  - `#define NET_TCP_CLIENT_LISTENER 0xFFU`
  - `NetTcpConn *net_tcp_connect(NetTcp *tcp, uint32_t remote_ip, uint16_t remote_port, uint32_t idle_timeout_ms, const NetTcpCallbacks *cbs, void *app_ctx, uint32_t now_ms);`
  - Keeps `NET_TCP_MAX_CONNS = 5U` unchanged (`0` new `NetTcpConn` slots).

- [ ] **Step 1: Add failing outbound TCP client tests to `tests/net_tcp_test.c`**

Tests to add in `tests/net_tcp_test.c`:
1. `net_tcp_connect()` allocates ephemeral port in `49152..65535`, sends `SYN` with MSS option, retransmits `SYN` on RTO timeout, completes `SYN|ACK -> ACK -> ESTABLISHED`, invokes `cbs->on_accept()`, sends HTTP GET payload, receives data chunks with `rx_window()` flow control + `net_tcp_send_window_update()`, and handles peer `FIN` -> `CLOSE_WAIT` -> `net_tcp_close()` -> `LAST_ACK` -> `CLOSED`.
2. Outbound `SYN_SENT` receiving `RST` or exhausting `NET_TCP_MAX_RETRIES` calls `cbs->on_close(..., aborted=true)` and frees the slot cleanly.
3. Coexistence inside the `5`-slot pool: with 1 Console (`2323`, `takeover_on_full=true`) + 1 outbound Client active, inbound HTTP listener dynamically caps at `3` concurrent slots (4th HTTP `SYN` gets `RST` without starving Console or Client), Console takeover evicts only the old Console slot (never touching Client!), and once Client closes, HTTP immediately regains `4` concurrent slots.

- [ ] **Step 2: Run `net-tcp` test to verify RED**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net -Case net-tcp`
Expected: FAIL (`net_tcp_connect` / `NET_TCP_SYN_SENT` missing).

- [ ] **Step 3: Implement outbound TCP client & dynamic HTTP slot cap in `middleware/net/net_tcp.h/.c`**

- Reorder `on_tcp_segment()` to run `find_conn()` before `find_listener_idx()`.
- Dispatch callbacks for `conn->listener_idx == NET_TCP_CLIENT_LISTENER` via `tcp->client_cbs` / `tcp->client_app_ctx`.
- Handle `NET_TCP_SYN_SENT` `SYN|ACK` (validating `ack == conn->snd_una + 1U`), `RST`, and RTO retransmission (`TCP_FLAG_SYN` without `ACK`!).
- In `handle_syn()`: when any active connection has `listener_idx == NET_TCP_CLIENT_LISTENER`, cap non-takeover listener 0's effective `max_conns` to `min(l->max_conns, NET_TCP_MAX_CONNS - 2U)` (`3U`).

- [ ] **Step 4: Run `Net` suite (Debug & Release) to verify GREEN**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net -Configuration Debug; powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net -Configuration Release`
Expected: PASS (0 warnings; all existing 4-slot HTTP tests remain green!).

- [ ] **Step 5: Commit**

```powershell
git add middleware/net/net_tcp.h middleware/net/net_tcp.c tests/net_tcp_test.c
git commit -m "feat(net): add outbound TCP SYN_SENT client sharing the 5-slot pool"
```

---

### Task 5: RFC 6455 WebSocket Audio Sink (`net_ws`) & HTTP `/ws/audio` + `/api/stream` Routes

**Files:**
- Create: `middleware/net/net_ws.h`
- Create: `middleware/net/net_ws.c`
- Modify: `middleware/net/net_http.h`
- Modify: `middleware/net/net_http.c`
- Create: `tests/net_ws_test.c`
- Modify: `tests/net_http_test.c`
- Modify: `tests/run-host.ps1` (add `net-ws` to `Net`; add `middleware\net\net_ws.c` to `net-http` and `net-service`)

**Interfaces:**
- Consumes: `NetTcp`, `NetHttp`.
- Produces in `middleware/net/net_ws.h`:
  - `#define NET_WS_ACCEPT_LEN 29U` (`28` Base64 chars + NUL)
  - `bool net_ws_compute_accept(const char *client_key, char out[NET_WS_ACCEPT_LEN]);`
  - `typedef struct { void (*on_text)(void *ctx, const char *text, size_t len); void (*on_binary_pcm)(void *ctx, const int16_t *pcm, uint32_t frames); void (*on_ping)(void *ctx, const uint8_t *payload, size_t len); void (*on_close)(void *ctx, uint16_t code); } NetWsCallbacks;`
  - `void net_ws_init(NetWsParser *ws);`
  - `bool net_ws_feed(NetWsParser *ws, const uint8_t *data, size_t len, const NetWsCallbacks *cbs, void *ctx);` (returns `false` on protocol error: unmasked client frame, reserved opcode, control frame > 125 B, or text frame > 256 B)
  - `size_t net_ws_build_frame(uint8_t *out, size_t cap, uint8_t opcode, const uint8_t *payload, size_t len);` (server -> client unmasked `PONG`/`CLOSE`/`TEXT` frame)
- Produces in `middleware/net/net_http.h`:
  - `NET_HTTP_CONN_WS_AUDIO` state and `NET_HTTP_ROUTE_STREAM_GET` / `NET_HTTP_ROUTE_STREAM_POST`.
  - New optional `NetHttpAppOps` callbacks (NULL-safe):
    - `size_t (*build_stream_json)(void *ctx, char *out, size_t cap);`
    - `int (*handle_stream)(void *ctx, const char *body, size_t body_len, char *resp_json, size_t resp_cap);`
    - `bool (*ws_audio_accept)(void *ctx, int *http_status_out);`
    - `void (*ws_audio_text)(void *ctx, const char *text, size_t len);`
    - `void (*ws_audio_pcm)(void *ctx, const int16_t *pcm, uint32_t frames);`
    - `uint16_t (*ws_audio_rx_window)(void *ctx);`
    - `void (*ws_audio_close)(void *ctx);`
  - `void net_http_close_ws_audio(NetHttp *http, uint32_t now_ms);`
  - `void net_http_ws_audio_wake_window(NetHttp *http, uint32_t now_ms);` (sends TCP window update if WS audio slot is open and window recovered)

- [ ] **Step 1: Create failing `tests/net_ws_test.c`, add `/ws/audio` & `/api/stream` tests to `tests/net_http_test.c`, and update `tests/run-host.ps1`**

Tests in `tests/net_ws_test.c`:
1. RFC 6455 §1.3 known-answer vector: `net_ws_compute_accept("dGhlIHNhbXBsZSBub25jZQ==")` == `"s3pPLMBiTxaQ9kYGzzhZRbK+xOo="`.
2. **[Review Focus #2]** Masked binary frame (`opcode 0x2`) with `16-bit` extended length (`126`), split 1–7 bytes at a time across header/mask/payload AND unaligned payload lengths (`3 B` + `5 B` + `4 B` = 3 exact stereo frames across `opcode 0x2` + `opcode 0x0` continuation) reconstructs exact unmasked `int16_t` stereo samples via `rem[4]` with zero phase inversion or dropped bytes.
3. Text frame (`opcode 0x1`) delivers exact NUL-terminated JSON string; `PING (0x9)` invokes `on_ping`; `CLOSE (0x8)` parses close code; unmasked client frame (`MASK=0`) or fragmented control frame or >256 B text frame returns `false`.

Tests in `tests/net_http_test.c`:
1. `GET /ws/audio` with `Upgrade: websocket` + `Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==` returns `HTTP/1.1 101 Switching Protocols` with `Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=`, transitions `hc->state = NET_HTTP_CONN_WS_AUDIO`, dispatches masked text + binary PCM frames, replies `PONG` to `PING`, advertises `ws_audio_rx_window()` backpressure, and evicts an older WS client when a 2nd browser tab upgrades `/ws/audio`.
2. `GET /ws/audio` during active OTA (or `ws_audio_accept` returning `false` with `409`) returns `409` without upgrading; `GET/POST /api/stream` dispatch cleanly (`405` wrong verb, `501` NULL callback).

- [ ] **Step 2: Run `net-ws` and `net-http` tests to verify RED**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net -Case net-ws; powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net -Case net-http`
Expected: FAIL.

- [ ] **Step 3: Implement `middleware/net/net_ws.h/.c` and extend `middleware/net/net_http.h/.c`**

- Implement compact self-contained integer-only SHA-1 (RFC 3174) + Base64 + RFC 6455 incremental parser in `net_ws.c` (using a `256 B` stack unmask scratch and `rem[4]` carry inside `NetWsParser`, `~300 B` struct).
- Wire `ws_conn` + `NetWsParser ws_parser` on `NetHttp` (single active WS audio stream reusing 1 existing `NetHttpConn` slot; keep `NET_HTTP_MAX_CONNS == 4U`!). Set `tcp_conn->idle_timeout_ms = 60000U` on upgrade.
- Keep `NetWsParser ws_parser;` (`<= 300 B`, `text_buf[256]` + state) inside `NetHttp` (`.sdram` free stays `~107.8 KiB >> 102.4 KiB` gate while saving ~300 B of tighter internal SRAM1!).

- [ ] **Step 4: Run `Net` suite (Debug & Release) to verify GREEN**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net -Configuration Debug; powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net -Configuration Release`
Expected: PASS (0 warnings).

- [ ] **Step 5: Commit**

```powershell
git add middleware/net/net_ws.h middleware/net/net_ws.c middleware/net/net_http.h middleware/net/net_http.c tests/net_ws_test.c tests/net_http_test.c tests/run-host.ps1
git commit -m "feat(net): add RFC 6455 WebSocket audio sink and HTTP /ws/audio + /api/stream routes"
```

---

### Task 6: Outbound HTTP/ICY Stream Pull Engine (`net_radio`)

**Files:**
- Create: `middleware/net/net_radio.h`
- Create: `middleware/net/net_radio.c`
- Create: `tests/net_radio_test.c`
- Modify: `tests/run-host.ps1` (add `net-radio` to `Net` suite)

**Interfaces:**
- Consumes: `NetCore`, `NetTcp` (`net_tcp_connect`, `net_tcp_send`, `net_tcp_close`, `net_tcp_abort`, `net_tcp_send_window_update`), `net_dns.h` (`net_dns_build_query`, `net_dns_parse_first_a`, `net_dns_parse_ipv4_literal`).
- Produces in `middleware/net/net_radio.h`:
  - `#define NET_RADIO_DNS_PORT 49154U`
  - `#define NET_RADIO_URL_MAX 256U`
  - `#define NET_RADIO_TITLE_MAX 128U`
  - `#define NET_RADIO_STATION_MAX 96U`
  - `typedef enum { NET_RADIO_IDLE = 0, NET_RADIO_DNS, NET_RADIO_CONNECTING, NET_RADIO_HTTP_HDR, NET_RADIO_STREAMING, NET_RADIO_ERROR } NetRadioState;`
  - `typedef enum { NET_RADIO_CODEC_NONE = 0, NET_RADIO_CODEC_MP3 = 1, NET_RADIO_CODEC_WAV = 2 } NetRadioCodec;`
  - `typedef struct { bool (*on_stream_start)(void *ctx, NetRadioCodec codec, uint32_t sample_rate, uint8_t channels, const char *station); size_t (*stream_free)(void *ctx); size_t (*stream_push)(void *ctx, const uint8_t *data, size_t len); void (*stream_eof)(void *ctx, bool error); void (*on_meta)(void *ctx, const char *title, const char *station); } NetRadioOps;`
  - `void net_radio_init(NetRadio *radio, NetCore *core, NetTcp *tcp, uint32_t seed, const NetRadioOps *ops, void *ops_ctx);`
  - `void net_radio_set_dns(NetRadio *radio, uint32_t dhcp_dns_ip);`
  - `bool net_radio_start(NetRadio *radio, const char *url, uint32_t now_ms, char *err_out, size_t err_cap);`
  - `void net_radio_stop(NetRadio *radio, uint32_t now_ms);`
  - `void net_radio_poll(NetRadio *radio, uint32_t now_ms);`
  - `NetRadioState net_radio_state(const NetRadio *radio);`
  - `const char *net_radio_state_name(NetRadioState state);`
  - `void net_radio_get_info(const NetRadio *radio, NetRadioInfo *out);`

- [ ] **Step 1: Create failing `tests/net_radio_test.c` and register `net-radio` in `tests/run-host.ps1`**

Tests in `tests/net_radio_test.c`:
1. URL parser: accepts `"http://192.168.1.5:8000/live.mp3"`, `"http://ice1.somafm.com/groovesalad-128-mp3"`, default port `80` / path `"/"`; rejects `"https://..."` (`"https unsupported"`), CR/LF injection, empty host, port `0` / `70000`.
2. DNS -> outbound TCP -> `ICY 200 OK` + `icy-name: Groove Salad` + `icy-metaint: 16` + `content-type: audio/mpeg`:
   - **[Review Focus #3]** Feed stream split awkwardly across TCP segments RIGHT INSIDE the `icy-metaint` boundary and inside the length byte + metadata payload (`StreamTitle='Artist - Track Name';StreamUrl='';`); assert pushed audio bytes contain ZERO metadata bytes (100% pure MP3 payload!) and `on_meta` receives exact `"Artist - Track Name"` + `"Groove Salad"`.
3. **[Review Focus #3]** Redirect handling: `HTTP/1.1 302 Found` with `Location: http://192.168.1.6:8000/stream.mp3` cleanly follows and plays; `302` to `Location: https://...` fails cleanly into `NET_RADIO_ERROR` (`"https redirect unsupported"`); > 2 redirects rejected (`"too many redirects"`).
4. Chunked transfer encoding (`Transfer-Encoding: chunked`) unwraps multi-chunk body cleanly; `audio/wav` parses 44-byte RIFF/WAVE header (48000 Hz stereo 16-bit PCM) and forwards raw PCM bytes; unsupported `audio/aacp` / `text/html` fails cleanly (`"unsupported stream type"`).
5. Backpressure & retry: when `stream_free()` drops to `0`, `rx_window()` returns `0`, then once `stream_free() >= 4096U`, `net_radio_poll()` emits TCP window update; if `net_tcp_connect()` initially returns `NULL` (all 5 slots briefly full), `net_radio_poll()` retries every `50 ms` and connects once a slot opens; `10,000 ms` stall timeout closes connection and invokes `stream_eof(true)`.

- [ ] **Step 2: Run `net-radio` test to verify RED**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net -Case net-radio`
Expected: FAIL.

- [ ] **Step 3: Implement `middleware/net/net_radio.h/.c`**

- Register UDP `NET_RADIO_DNS_PORT (49154U)` on `NetCore` for DNS replies; fallback DNS `223.5.5.5` / `1.1.1.1` if DHCP DNS is `0`.
- Implement clean byte-wise state machines for HTTP response headers, chunked framing, RIFF/WAVE 44-byte header sniff, and `icy-metaint` metadata demuxing (all bounded, zero heap, `~1.0 KiB` `NetRadio` struct in SRAM1).

- [ ] **Step 4: Run `Net` suite (Debug & Release) to verify GREEN**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net -Configuration Debug; powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net -Configuration Release`
Expected: PASS (0 warnings).

- [ ] **Step 5: Commit**

```powershell
git add middleware/net/net_radio.h middleware/net/net_radio.c tests/net_radio_test.c tests/run-host.ps1
git commit -m "feat(net): add outbound HTTP/ICY radio and LAN stream pull engine"
```

---

### Task 7: Player Dual Network Audio Modes (`player.h/.c`) & Anti-Stall UART Chunking (`status_report.c`)

**Files:**
- Modify: `app/player.h`
- Modify: `app/player.c`
- Modify: `app/status_report.c`
- Modify: `tests/player_test.c`
- Modify: `tests/status_report_test.c`
- Modify: `tests/run-host.ps1` (add `middleware\net_pcm_ring.c` to `player` and `player-real-decoder` in `Player` suite)

**Interfaces:**
- Consumes: `middleware/net_pcm_ring.h`, `middleware/decoders/decoder_sdram.h`, `app/net_service.h` (`net_service_poll`, `net_service_active_fast_poll`).
- Produces in `app/player.h`:
  - `typedef enum { PLAYER_AUDIO_SOURCE_SD = 0, PLAYER_AUDIO_SOURCE_NET_PCM = 1, PLAYER_AUDIO_SOURCE_NET_STREAM = 2 } PlayerAudioSource;`
  - New `PlayerCommand` values at end: `PLAYER_COMMAND_NET_PCM`, `PLAYER_COMMAND_NET_STREAM`.
  - `PlayerAudioSource audio_source;` field in `PlayerDiagnostics`.
  - Helper macros/packers for `PLAYER_COMMAND_NET_STREAM` `value`: `PLAYER_NET_STREAM_PARAM(codec, channels, rate)`.
  - `NetPcmRing *player_net_pcm_ring(void);`
  - `bool player_net_pcm_configure(uint32_t target_frames, bool drift_enabled);`
  - `size_t player_net_stream_free(void);`
  - `size_t player_net_stream_push(const uint8_t *data, size_t len);`
  - `void player_net_stream_eof(bool error);`

- [ ] **Step 1: Add failing `NET_PCM` / `NET_STREAM` tests in `tests/player_test.c` and anti-stall chunking tests in `tests/status_report_test.c` + update `tests/run-host.ps1`**

Tests in `tests/player_test.c`:
1. `PLAYER_COMMAND_NET_PCM` (`48000 Hz`): verifies `reader_active == false` (zero SD opens!), waits for `net_pcm_ring_is_ready()`, primes and starts `audio_out` at `48000 Hz`, services DMA refills + spectrum + `PAUSE`/`RESUME` + `VOLUME`/`EQ`/`ROUTE`/`MUTE`, handles transient ring starvation via PLC without aborting to `PLAYER_ERROR`, and stops cleanly on `PLAYER_COMMAND_STOP` or preemption by `PLAYER_COMMAND_PLAY` (SD).
2. **[Review Focus #4]** `PLAYER_COMMAND_NET_STREAM` (`TRACK_CODEC_MP3`): push 120 bytes of mid-frame garbage followed by valid MP3 frames via `player_net_stream_push()`, verify initial resync skips garbage without fatal error and locks playback; then starve `ring` for 400 ms (> 17 ms DMA window!) while `audio_out` DMA ticks keep firing -> verify `player.c` enters non-fatal `PCM_REBUFFER` (increments `underruns`, feeds silence, keeps `first_error == PLAYER_ERROR_NONE`), then resumes cleanly once `8,192 B` are pushed again! Also verify `PAUSE` on `NET_STREAM` returns `PLAYER_CONTROL_INVALID`, `STOP` exits cleanly, and `player_net_stream_eof(false)` drains cleanly.
3. `PLAYER_COMMAND_NET_STREAM` (`TRACK_CODEC_WAV`, `44100 Hz`, 2 ch) plays pushed PCM bytes cleanly without SD access; `PLAYER_COMMAND_USB_MSC = 1` still requires `PLAYER_STOPPED`/`PLAYER_ERROR`.

Tests in `tests/status_report_test.c`:
1. **[Review Focus #1]** When `net_service_active_fast_poll()` returns `true`, emitting a `320 B` telemetry line calls `console_write()` in `<= 96 B` slices and invokes `net_service_poll()` between slices, while concatenated console output remains byte-for-byte identical to the unbroken line; when `net_service_active_fast_poll()` is `false`, writes whole lines in a single call as before.

- [ ] **Step 2: Run `Player` and `Diagnostics/status-report` tests to verify RED**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Player -Case player; powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Diagnostics -Case status-report`
Expected: FAIL.

- [ ] **Step 3: Implement `PLAYER_COMMAND_NET_PCM` & `PLAYER_COMMAND_NET_STREAM` in `app/player.h/.c` and `<= 96 B` anti-stall chunking in `app/status_report.c`**

- In `app/player.c`:
  - Back `static NetPcmRing net_pcm_ring;` by `decoder_sdram.net_pcm.pcm_ring` (`NET_PCM_RING_FRAMES = 16384U`).
  - Add `play_net_pcm()` loop reusing `service_audio_controls()`, `audio_out_init/prime/start/refill/pause/resume/stop`, `publish_spectrum_block()`, and `refresh_audio_statistics()`.
  - Extend `play_track()` / `next_pcm()` for `PLAYER_AUDIO_SOURCE_NET_STREAM`: skip `track_reader_open` (set `reader_active = false`), enable `net_stream_resyncing` (`<= 16,384 B`) for MP3, and handle `PCM_REBUFFER` with smooth 32-sample silence fade + `8,192 B` rebuffer threshold.
- In `app/status_report.c`:
  - Update `emit_or_fallback()` to slice into `<= 96 B` chunks with `net_service_poll(os_time_ms())` between chunks whenever `net_service_active_fast_poll()` is `true`; cap fast-poll wait to `5 ms` when streaming.

- [ ] **Step 4: Run `Player` (`player` + `player-real-decoder`) and `Diagnostics` suites (Debug & Release) to verify GREEN**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Player -Configuration Debug; powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Player -Configuration Release; powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Diagnostics -Configuration Debug`
Expected: PASS (0 warnings).

- [ ] **Step 5: Commit**

```powershell
git add app/player.h app/player.c app/status_report.c tests/player_test.c tests/status_report_test.c tests/run-host.ps1
git commit -m "feat(player): add NET_PCM and NET_STREAM playback modes with anti-stall UART chunking"
```

---

### Task 8: LCD Network Audio UI (`player_ui`), Web UI 5th Stream Tab & PC Sender (`lan_dac_sender.py`)

**Files:**
- Modify: `app/player_ui.h`
- Modify: `app/player_ui.c`
- Modify: `tools/net/pack_webui.py` (`MAX_GZIP_BYTES = 12288`)
- Modify: `tools/net/webui.html`
- Regenerate: `middleware/net/net_webui_asset.h`
- Create: `tools/net/lan_dac_sender.py`
- Modify: `tests/player_ui_test.c`
- Modify: `tests/net_http_test.c` (bump gzip length assert `<= 12288U`)

**Interfaces:**
- Consumes: `app/player.h` (`PlayerAudioSource`, `PlayerDiagnostics.audio_source`), `app/net_service.h` (`net_service_stop_audio()` — declared in `app/net_service.h` or callback; wait: avoid circular dependency by having `player_ui.c` emit `PLAYER_COMMAND_STOP` / `PLAYER_COMMAND_PLAY` AND expose `player_ui_get_net_audio_guard()` OR call `void net_service_stop_audio(void);` — check: `player_ui.c` already has zero `#include "net_service.h"`! Better yet: **`player_ui.c` does NOT need `#include "net_service.h"`!** When an Alarm triggers or user plays an SD track, `player_ui` calls `player_request(PLAYER_COMMAND_PLAY, ...)` which changes `player.audio_source` back to `PLAYER_AUDIO_SOURCE_SD` and bumps `player.generation`, AND `net_service_poll()` immediately detects `audio_source == PLAYER_AUDIO_SOURCE_SD` or `alarm_state == RINGING` and closes/stops any active UDP/WS/Radio session cleanly! Zero circular dependencies!).
- Produces in `app/player_ui.h`:
  - `typedef enum { PLAYER_UI_NET_AUDIO_IDLE = 0, PLAYER_UI_NET_AUDIO_UDP = 1, PLAYER_UI_NET_AUDIO_WS = 2, PLAYER_UI_NET_AUDIO_RADIO = 3 } PlayerUiNetAudioMode;`
  - `typedef struct { uint8_t mode; uint32_t sample_rate; uint8_t fill_pct; char title[96]; char subtitle[64]; char badge[8]; } PlayerUiNetAudioSummary;`
  - `void player_ui_set_net_audio_summary(const PlayerUiNetAudioSummary *summary);`

- [ ] **Step 1: Add failing Network Audio UI tests to `tests/player_ui_test.c` and bump gzip assert in `tests/net_http_test.c`**

Tests in `tests/player_ui_test.c`:
1. **[Review Focus #5]** When `player.audio_source` transitions from `SD` (playing track 1 @ `45000 ms`) to `NET_PCM` (`mode = UDP`, `"LAN DAC · UDP 48kHz"`, title `"Spotify - Track"`, badge `"UDP"`): Now Playing & Ambient display live Network Audio title, subtitle, and `"UDP"` badge; Seek slider and Fav button are disabled/no-op; `persist_state.last_track_hash` / `last_position_ms` / `last_title` remain completely untouched with zero extra QSPI writes/erases; when `audio_source` returns to `SD` / `STOPPED`, the SD resume bookmark is still intact (`45000 ms`).
2. `NET_STREAM` (`mode = RADIO`, live ICY title update) updates title cleanly on Now Playing and Ambient without allocating new LVGL objects or touching QSPI.
3. **[Review Focus #5]** When a Music Alarm triggers while `player.audio_source == PLAYER_AUDIO_SOURCE_NET_PCM`, the alarm preempts cleanly, starts the alarm track with fade-in, shows `alarm_banner`, and on Dismiss restores pre-alarm volume and SD resume bookmark cleanly.

- [ ] **Step 2: Run `player-ui` test to verify RED**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Ui -Case player-ui`
Expected: FAIL.

- [ ] **Step 3: Implement Network Audio UI in `app/player_ui.h/.c`, update `tools/net/webui.html` + `pack_webui.py` + `net_webui_asset.h`, and create `tools/net/lan_dac_sender.py`**

- Read `docs/ui-display-invariants.md` before editing `app/player_ui.c`!
- In `app/player_ui.h/.c`: add `player_ui_set_net_audio_summary()` (PRIMASK/crit-guarded), suppress `persist_state.last_*` writes & 5 s checkpoints while `player.audio_source != PLAYER_AUDIO_SOURCE_SD`, update Now Playing & Ambient title/artist/codec pill cleanly when in Network Audio mode, guard Seek slider & Fav button.
- In `tools/net/pack_webui.py`: bump `MAX_GZIP_BYTES = 12288`.
- In `tools/net/webui.html`: expand to 5 compact responsive tabs (`Now`, `Library`, `Stream`, `Console`, `System`); build the **Stream** tab (Live status bar + Auto-accept toggle + Stop button; **Browser Cast (`ws://`)** file picker using `AudioContext` + `OfflineAudioContext` resampling to `48000 Hz` stereo + `ws.bufferedAmount`-paced 16-bit LE PCM streaming with Play/Pause/Seek/Stop; **HTTP/ICY Radio** URL input + Play/Stop + 3 built-in plain-`http://` SomaFM presets + live station/title/error; PC sender one-liner tip). Run `pack_webui.py` (confirm `<= 12,288 B`) and `node --check` on both raw and packed JS!
- Create `tools/net/lan_dac_sender.py` supporting `--host`, `--port` (`4010`), `--rate` (`48000`/`44100`/`32000`), `--tone <hz>` (`--duration <s>`), `--file <path>` (native `.wav` or `ffmpeg`), `--loopback` (Windows WASAPI via `pyaudiowpatch`/`soundcard` with helpful install message if missing), `SYNA` v1 `PING`/`META`/`PCM`/`STOP`. Verify `python -m py_compile tools\net\lan_dac_sender.py`.

- [ ] **Step 4: Run `Ui/player-ui` and `Net/net-http` tests (Debug & Release) to verify GREEN**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Ui -Case player-ui -Configuration Debug; powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Ui -Case player-ui -Configuration Release; powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net -Case net-http -Configuration Debug`
Expected: PASS (0 warnings, Web UI gzip `<= 12,288 B`, `node --check` rc=0, `py_compile` rc=0).

- [ ] **Step 5: Commit**

```powershell
git add app/player_ui.h app/player_ui.c tools/net/pack_webui.py tools/net/webui.html middleware/net/net_webui_asset.h tools/net/lan_dac_sender.py tests/player_ui_test.c tests/net_http_test.c
git commit -m "feat(ui,webui): add Network Audio LCD mode, Web UI Stream/Cast/Radio tab, and PC sender"
```

---

### Task 9: Application Wiring (`net_service`, `uart_cmd`) & Source Arbitration

**Files:**
- Modify: `app/net_service.h`
- Modify: `app/net_service.c`
- Modify: `app/uart_cmd.c`
- Modify: `tests/net_service_test.c`
- Modify: `tests/uart_cmd_test.c`
- Modify: `tests/run-host.ps1` (add `middleware\net\net_audio.c`, `middleware\net\net_radio.c`, `middleware\net_pcm_ring.c` to `net-service` — `net_dns.c` and `net_ws.c` were already added in Tasks 1 & 5)

**Interfaces:**
- Consumes: `net_audio.h`, `net_ws.h`, `net_radio.h`, `net_pcm_ring.h`, `app/player.h` (`PLAYER_COMMAND_NET_PCM`, `PLAYER_COMMAND_NET_STREAM`, `player_net_pcm_*`, `player_net_stream_*`), `app/player_ui.h` (`player_ui_set_net_audio_summary`, `player_ui_get_alarm_snapshot`).
- Produces in `app/net_service.h`:
  - `typedef struct { uint8_t mode; bool enabled; uint32_t sample_rate; uint8_t fill_pct; uint32_t packets_rx; uint32_t packets_lost; uint32_t underruns; int32_t drift_samples; uint8_t radio_state; char title[96]; char artist[64]; char source[32]; char radio_url[256]; char radio_station[96]; char radio_err[48]; } NetServiceAudioStatus;`
  - `void net_service_get_audio_status(NetServiceAudioStatus *out);`
  - `void net_service_set_audio_enabled(bool enabled);`
  - `void net_service_stop_audio(void);`
  - `bool net_service_radio_play(const char *url, char *err_out, size_t err_cap);`

- [ ] **Step 1: Add failing CLI tests to `tests/uart_cmd_test.c` and end-to-end arbitration/streaming tests to `tests/net_service_test.c` + update `tests/run-host.ps1`**

Tests in `tests/uart_cmd_test.c`:
1. `netaudio` prints `[cmd] ok netaudio mode=... en=... rate=... fill=... pkts=... lost=... underrun=... title=...`.
2. `netaudio on`, `netaudio off`, `netaudio stop` call `net_service_set_audio_enabled()` / `net_service_stop_audio()`.
3. `radio play http://192.168.1.5:8000/live.mp3` calls `net_service_radio_play()`, `radio play https://bad` prints `[cmd] err radio ...`, `radio stop` calls `net_service_stop_audio()`.

Tests in `tests/net_service_test.c`:
1. Full UDP `4010` end-to-end: `SYNA` `PING -> SYNR`, `META`, `PCM` triggers `PLAYER_COMMAND_NET_PCM`, writes into `player_net_pcm_ring()`, pushes `PlayerUiNetAudioSummary`, reports `GET /api/stream` & `GET /api/status` `"netAudio":"UDP"`, and `STOP` / `2500 ms` timeout stops cleanly.
2. Full WebSocket `GET /ws/audio` end-to-end: upgrades `101`, text JSON `{"rate":48000,"title":"Web Song"}` + masked binary PCM frames write into `player_net_pcm_ring()` with `drift_enabled=false` and TCP `rx_window` backpressure, and `net_service_poll()` calls `net_http_ws_audio_wake_window()` when space frees.
3. Full HTTP/ICY Radio end-to-end: `POST /api/stream {"action":"radio_play","url":"http://192.168.1.9:8000/live.mp3"}` connects outbound TCP, parses `ICY 200 OK` + `icy-metaint`, triggers `PLAYER_COMMAND_NET_STREAM`, pushes demuxed MP3 bytes to `player_net_stream_push()`, updates live title on `PlayerUiNetAudioSummary`.
4. **[Review Focus #5]** Arbitration & suppression:
   - While WS Cast or HTTP Radio is active, incoming UDP `4010` PCM is ignored (does NOT hijack WS/Radio!).
   - Starting Radio stops active UDP or WS; starting WS stops active UDP or Radio; external SD `PLAY` (`audio_source == SD`) or Alarm `RINGING` stops active UDP/WS/Radio cleanly!
   - Entering LAN OTA or USB MSC immediately stops active UDP/WS/Radio and returns `409` on `POST /api/stream` & `GET /ws/audio`.

- [ ] **Step 2: Run `uart-cmd` and `net-service` tests to verify RED**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Diagnostics -Case uart-cmd; powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net -Case net-service`
Expected: FAIL.

- [ ] **Step 3: Implement wiring in `app/net_service.h/.c` and CLI handlers in `app/uart_cmd.c`**

- Place `static NetAudio s_audio;` and `static NetRadio s_radio;` in default BSS (SRAM1, NOT `.sdram`!).
- Wire all `NetAudioOps`, `NetRadioOps`, and `NetHttpAppOps` stream/WS callbacks cleanly inside `app/net_service.c`, enforcing the exact Spec §5.6.2 priority hierarchy on every poll and event.
- Keep `net_service_active_fast_poll()` returning `true` whenever `s_audio` active, `ws_audio_active`, or `s_radio` non-IDLE/non-ERROR.
- Add `netaudio` and `radio` command handlers (and update `help`) in `app/uart_cmd.c`.

- [ ] **Step 4: Run `Diagnostics`, `Net`, `Player`, and `Ui` suites (Debug & Release) to verify GREEN**

Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Diagnostics -Configuration Debug; powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net -Configuration Debug; powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Net -Configuration Release; powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Player -Configuration Debug`
Expected: PASS (0 warnings).

- [ ] **Step 5: Commit**

```powershell
git add app/net_service.h app/net_service.c app/uart_cmd.c tests/net_service_test.c tests/uart_cmd_test.c tests/run-host.ps1
git commit -m "feat(app): wire UDP DAC, WebSocket cast, HTTP/ICY radio, and CLI/REST controls"
```

---

### Task 10: IAR Wiring, Stack Analysis, Full Verification, Signed `v1.4.0-sec3` & Live 100M LAN OTA Hardware Test

**Files:**
- Modify: `iar/SY-RTOS-MP3Player.ewp`
- Modify: `iar/stack_usage.suc`
- Modify: `docs/sbsfu-uart-update.md`

**Interfaces:**
- Consumes: all Phase 3 modules from Tasks 1–9.
- Produces: zero-warning IAR `Debug`, `SECoreBin`, `SBSFU`, and `Secure` builds, verified `iar/Secure/Signed/v1_4_0/SY-RTOS-MP3Player_v1.4.0-sec3.sfb`, live STM32F746G-Discovery verification evidence.

- [ ] **Step 1: Wire Phase 3 sources into `iar/SY-RTOS-MP3Player.ewp` and update `iar/stack_usage.suc`**

- In `iar/SY-RTOS-MP3Player.ewp` (`Net` group, already `-Ohs` in both `Debug` and `Secure`, all distinct basenames):
  - Add `middleware\net\net_dns.c`, `middleware\net\net_audio.c`, `middleware\net\net_ws.c`, `middleware\net\net_radio.c`, `middleware\net_pcm_ring.c`.
- In `iar/stack_usage.suc`: add exact `possible calls` entries for:
  - `net_core_rx_frame` -> UDP handlers `audio_udp_rx [net_audio.o]`, `radio_dns_udp_rx [net_radio.o]`
  - `net_tcp.o` client/listener dispatchers -> `radio_tcp_* [net_radio.o]`
  - `net_audio.o` ops -> `net_service.o` audio callbacks
  - `net_ws.o` callbacks -> `net_http.o` WS dispatchers -> `net_service.o` `ws_audio_*` callbacks
  - `net_radio.o` ops -> `net_service.o` radio callbacks
  - `execute_json_route` / `run_post_json_route [net_http.o]` -> `http_build_stream_json`, `http_handle_stream` (`[net_service.o]`)
  - Watch for any `-Ohs` inlining (`Ls026`) or static recursion cycle (`Ls017`, e.g., `radio_stop` / `ws_close` — break cleanly just like `net_console_resume()` if needed!) and resolve to **0 errors, 0 warnings** with exact `status_report_task` stack!

- [ ] **Step 2: Run full host test suite (`All` Debug & Release) and IAR `Debug` + signed `Secure` `v1.4.0-sec3` build**

Run:
1. `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite All -Configuration Debug`
2. `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite All -Configuration Release`
3. `& "C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\iarbuild.exe" "iar\SY-RTOS-MP3Player.ewp" -make Debug`
4. `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\sbsfu\build-secure.ps1 -KeyPath .local\sbsfu-keys\dev_ecdsa_p256.pem -AppVersion 1.4.0 -SecurityCounter 3 -InitialFloor 1 -OutputDir iar\Secure\Signed\v1_4_0`

Expected:
- All host suites PASS in Debug & Release (70 executables each, 0 repo warnings).
- IAR `Debug`, `SECoreBin`, `SBSFU`, `Secure`: 0 errors, 0 warnings.
- `verify-image.py`: PASS (`payload % 4 == 0`, `.sdram` free `>= 102,400 B`), exact Active Flash / SRAM1 / `.dma` / `.sdram` / stack numbers captured from `iar/Secure/List/SY-RTOS-MP3Player.map`.

- [ ] **Step 3: Commit IAR wiring before live hardware verification**

```powershell
git add iar/SY-RTOS-MP3Player.ewp iar/stack_usage.suc
git commit -m "build(iar): wire Phase 3 UDP DAC, WebSocket cast, DNS, and HTTP/ICY radio modules"
```

- [ ] **Step 4: Live STM32F746G-Discovery Verification via 100 Mbps LAN OTA (`v1.3.0-sec3 -> v1.4.0-sec3`)**

1. Deploy `iar\Secure\Signed\v1_4_0\SY-RTOS-MP3Player_v1.4.0-sec3.sfb` over 100 Mbps LAN OTA (`curl.exe --noproxy "*" --data-binary "@..." http://mp3player.local/api/ota`) -> verify `HTTP 200 REBOOT_PENDING`, automatic reboot, `fw=1.4.0 sec=3`, LSE RTC + settings/favorites preserved.
2. **UDP `4010` Network DAC check:** Run `python tools\net\lan_dac_sender.py --host 192.168.31.208 --tone 440 --rate 48000 --duration 12` -> verify `SYNR` ping, `GET /api/stream` reports `mode="UDP"`, `rate=48000`, `lost=0`, `underrun=0` across multiple 1 s UART telemetry cycles (proving anti-stall chunking works!), `ethErr=0`, clean `STOP`, and SD bookmark preserved.
3. **Browser WebSocket Cast (`ws://`) check:** Connect Python RFC 6455 client to `ws://192.168.31.208/ws/audio`, send JSON `{"rate":48000,"title":"WS Live Test"}` + 8 s of masked 48 kHz PCM (including unaligned chunk splits) -> verify `mode="WS"`, TCP `rx_window` pacing, `underrun=0`, `ethErr=0`, clean close.
4. **HTTP/ICY Radio check:** Start a local Python HTTP/ICY MP3 server on the host PC (`icy-metaint: 8192`, `icy-name: Local ICY Test`, `StreamTitle='Phase 3 Live Radio';`), trigger `POST /api/stream {"action":"radio_play","url":"http://<host-ip>:18080/live.mp3"}` -> verify `mode="RADIO"`, `radioState="STREAMING"`, live ICY title `"Phase 3 Live Radio"`, `underrun=0`, `decErr=0`, `ethErr=0`, clean `stop`; verify `https://` URL rejected with `400`; verify Music Alarm preempts active UDP/Radio cleanly; leave board cleanly stopped with real SNTP time and alarm off!

- [ ] **Step 5: Record Phase 3 build/map/hardware verification results in `docs/sbsfu-uart-update.md` and commit**

```powershell
git add docs/sbsfu-uart-update.md
git commit -m "docs(sbsfu): record live STM32F746G-Discovery Phase 3 verification"
```
