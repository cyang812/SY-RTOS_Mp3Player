# Phase 3 Design: LAN Audio Receiver (UDP PCM Network DAC, Browser WebSocket Cast & HTTP/ICY Radio)

**Date:** 2026-12-23  
**Branch:** `feat/lan-audio-receiver` (forked from `main` `5089189`)  
**Scope:** Phase 3 (Option C — unified three-source Network Audio) on the STM32F746G-Discovery SY-RTOS MP3 Player:
1. **UDP PCM Network DAC (Port `4010`):** Ultra-low-latency lossless `32 / 44.1 / 48 kHz` 16-bit stereo PCM receiver + companion PC sender (`tools/net/lan_dac_sender.py` supporting Windows WASAPI Loopback global system audio, FFmpeg/WAV files, and zero-dep test tone).
2. **Browser WebSocket Direct Cast (`ws://mp3player.local/ws/audio`):** Zero-install phone/PC browser audio casting (any audio file decoded in browser via Web Audio API and streamed over plain `ws://` into the same PCM jitter ring).
3. **Standalone HTTP/ICY Network Radio & LAN Stream Pull (`http://host[:port]/path`):** Outbound TCP client + shared DNS + Icecast/Shoutcast `ICY` metadata parser feeding `MP3` / `WAV` streams directly into the player's existing `32 KiB` compressed ring and decoders.

**Out of scope (deferred to Phase 4 / non-goals):**
- Phase 4: Browser SD Card Uploader (FatFs write while stopped + auto-rescan).
- HTTPS/TLS (`https://`) radio streams (mbedTLS TLS client exceeds remaining Flash/SRAM1 budget).
- AirPlay / RAOP / DLNA / Bluetooth / multi-room clock sync (PTP).
- Modifying `boot/` (SBSFU bootloader remains untouched) or any `third_party/*` submodule.

---

## 1. Intent & Why

Phase 1 delivered 100 Mbps RMII Ethernet, Web Remote, and 3-second SBSFU LAN OTA (`PR #18`); Phase 2 added a cable-free dual-channel LAN Console, hardware LSE RTC + SNTP, Ambient bedside clock, and Music Alarm (`PR #19`). Phase 3 turns the STM32F746G-Discovery into a **full Hi-Fi Network DAC & standalone LAN streamer** that squeezes maximum value out of its 100 Mbps Ethernet MAC, `WM8994` DAC (hardware volume, 5-band EQ, stereo balance, headphone/speaker routing), and 480x272 LCD spectrum analyzer:

1. **PC External Network Sound Card:** Stream lossless Windows system audio (music apps, browser, games) or FFmpeg/WAV files at ~1.54 Mbps (1.5% of 100M Ethernet) with ~60–80 ms latency, live metadata, and zero audible clock drift.
2. **Zero-Install Mobile/Desktop Browser Cast:** Open `http://mp3player.local/` on any phone or PC, select any local song (MP3/FLAC/M4A/OGG/WAV), and cast it directly to the board's `WM8994` over plain `ws://` without installing apps or writing to the SD card.
3. **Standalone HTTP/ICY Radio & LAN Streams:** Play plain-`http://` Icecast/Shoutcast web radios or local NAS/Navidrome/Jellyfin HTTP streams independently with live ICY `StreamTitle` display even after closing the browser or PC.

---

## 2. Goals, Non-Goals & Anti-Goals

### Goals
- Support **all three Network Audio sources** (`UDP 4010`, `ws://.../ws/audio`, `http://...` ICY Radio) through two clean zero-extra-RAM playback modes in `app/player.c` (`PLAYER_COMMAND_NET_PCM` and `PLAYER_COMMAND_NET_STREAM`).
- Reuse **100% of existing audio hardware & visual pipeline**: `WM8994` volume/mute/5-band EQ/balance/route (`32 / 44.1 / 48 kHz` 16-bit stereo PCM), 16-band FFT spectrum analyzer, and Now Playing / Ambient displays.
- Keep **`.sdram` delta near `0 B`** (preserving `>= 102,400 B` `verify-image.py` gate) and **`.dma` delta at `0 B`** by reusing the idle `98,816 B` `decoder_sdram` union (`65,536 B` PCM jitter ring) for UDP/WebSocket audio and reusing `player.c`'s idle `32,768 B` `encoded` `StreamBuffer` for HTTP/ICY radio.
- Keep **active Flash growth `<= ~30 KiB`** (leaving `>= 32 KiB` free for Phase 4) and **SRAM1 growth `<= ~2.5 KiB`** (leaving `>= 2.5 KiB` free) by reusing existing `NetTcp`'s `5`-slot connection pool (zero extra `NetTcpConn` structs) and extracting a single shared `net_dns` module for both SNTP and Radio.
- Preserve the user's SD playback resume bookmark (`persist_state.last_*`, `queue_kind`, `volume`) across Network Audio sessions without unnecessary QSPI wear.
- Ship a ready-to-run companion PC sender (`tools/net/lan_dac_sender.py`) with `--tone`, `--file`, and `--loopback` (Windows WASAPI Loopback).
- Achieve 100% MSVC `/W4 /WX` host unit-test coverage (`Debug` & `Release`), 0-error/0-warning IAR `Debug` & signed `Secure` `v1.4.0-sec3` builds, and live STM32F746G-Discovery verification deployed over **100 Mbps LAN OTA**.

### Non-Goals
- Playing `https://` streams (rejected cleanly with clear user-facing error `"https unsupported"` / `"https redirect unsupported"`).
- Decoding streaming container formats requiring random file seeking (`M4A/ALAC`, `APE`, or `FLAC` over HTTP radio — HTTP/ICY radio supports sequential `MP3` and `PCM WAV`; browser WebSocket Cast already handles `FLAC`/`M4A`/`OGG`/`Opus` by decoding in the browser!).
- Persisting custom radio station lists to QSPI Flash (built-in demo presets + Web UI `localStorage` + custom URL input keep `PersistRecord` untouched at `PERSIST_VERSION = 1`).
- Simultaneous mixing of SD + Network audio (mutually exclusive sources).

### Anti-Goals (Failure Modes Even If Features "Work")
- **Any audio click/pop or runaway drift** during long UDP/WS sessions (must use smooth fade PLC on starvation and gentle ±1-frame adaptive drift tracking).
- **Any SD card playback regression** (`MP3`/`WAV`/`AIFF`/`FLAC`/`M4A`/`APE`, seeking, lyrics, artwork, playlists, favorites).
- **Any Network Audio surviving into USB MSC or LAN OTA** (both MUST immediately stop and reject UDP/WS/Radio audio so QSPI staging and USB MSC have exclusive, clean state).
- **Any Network Audio blocking Music Alarms** (an alarm firing MUST preempt Network Audio and play cleanly).
- **Violating `.sdram >= 102,400 B`, exhausting SRAM1, overflowing `status_report_task` (16 KiB) / `player_audio_task` (16 KiB) stacks, or introducing C heap / FPU / compiler warnings (`CCDiagWarnAreErr=1`).**

---

## 3. Resource Baseline & Budget

### Measured Baseline on `main` (`5089189`, `v1.3.0-sec3` Secure Map)

| Resource | Total / Limit | Used on `main` | Free Before Phase 3 | Phase 3 Budget |
| --- | ---: | ---: | ---: | ---: |
| Active Flash (`0x08040400..0x080FFFFF`) | `785,408 B` | `721,153 B` (+3 pad) | **`64,255 B` (62.7 KiB)** | **`~26–30 KiB`** (leaves `~34–38 KiB` for Phase 4) |
| Internal RAM `P3` (DTCM + SRAM1) | `307,200 B` | `302,014 B` | **`5,186 B` (`5,180 B` SRAM1)** | **`~2.0–2.5 KiB`** (leaves `~2.6–3.1 KiB` free) |
| Uncached `.dma` SRAM2 | `16,384 B` | `13,632 B` | **`2,752 B`** | **`0 B`** |
| External `.sdram` (`0xC04C0000..0xC07FFFFF`) | `3,407,872 B` | `3,299,768 B` | **`108,104 B`** (`>= 102,400 B` gate) | **`<= 512 B`** (`NetWsParser` + ops in `NetHttp`; stays `~107.7 KiB`, `>5.3 KiB` above gate!) |
| `status_report_task` stack | `16,384 B` | `7,040 B` static (`3,408 B` live) | **`>9 KiB` static** | **`< 1.5 KiB`** added |
| `player_audio_task` stack | `16,384 B` | `1,720 B` static (`1,424 B` live) | **`>14 KiB` static** | **`< 0.5 KiB`** added |
| `NetCore` UDP handler slots | `6` | `4` (`68`, `5353`, `49152`, `49153`) | **`2`** | **`2`** (`4010` UDP Audio + `49154` Radio DNS, or `1` if DNS port `49153` is shared via `net_dns`!) |
| `NetTcp` connection pool | `5` | `4` HTTP + `1` Console | **Shared `5`-slot pool** | **`0` new slots** (WS reuses 1 HTTP slot; Radio reuses 1 pool slot) |

---

## 4. Approaches Considered & Selected

- **Approach A (UDP PCM DAC + Outbound HTTP/ICY Pull):** Covers PC global audio + standalone plain-`http://` web radio, ~22–26 KiB Flash, but phone/PC browsers cannot push local files directly without an external tool.
- **Approach B (UDP PCM DAC + Browser WebSocket Direct Cast):** Covers PC global audio + zero-install phone/PC local file casting over plain `ws://`, smallest footprint (~14–17 KiB Flash), but board cannot play standalone radio URLs independently.
- **Approach C (Selected by user — Unified UDP PCM + Browser WebSocket Cast + Outbound HTTP/ICY Pull):** Delivers all three workflows while staying safely inside Flash/SRAM1/`.sdram` ceilings by sharing one `64 KiB` PCM jitter buffer (inside idle `decoder_sdram`) across UDP + WebSocket, sharing `player.c`'s idle `32 KiB` `StreamBuffer` + existing decoders for HTTP/ICY Radio, sharing `net_dns` across SNTP + Radio, and sharing `NetTcp`'s `5`-slot connection pool with zero extra `NetTcpConn` allocations.

---

## 5. Architecture & Module Design

```text
  [PC WASAPI / FFmpeg] --UDP :4010--> net_audio.c ---+
                                                      |---> net_pcm_ring.c (64 KiB in decoder_sdram union)
  [Phone/PC Browser]   --WS /ws/audio--> net_ws.c ----+           |
                                                                  v
                                                        player_audio_task (PLAYER_COMMAND_NET_PCM)
                                                                  |
  [HTTP/ICY Server] <--TCP client--> net_radio.c ----+            +--> audio_out (WM8994 EQ/Vol/Route)
                           |                         |            +--> spectrum (16-band FFT -> LCD)
                      net_dns.c (shared w/ SNTP)     |
                                                     v
                                          player.c encoded[32 KiB] -> mp3_stream / wav_stream
                                                     (PLAYER_COMMAND_NET_STREAM)
```

### 5.1 Shared Zero-Heap DNS Module (`middleware/net/net_dns.h`, `middleware/net/net_dns.c`)
- Extract the proven RFC 1035 domain encoder and bounded (`<= 16` pointer hops, `<= 128` labels, overflow-safe subtraction bounds) A-record reply parser from `middleware/net/net_sntp.c` into `middleware/net/net_dns.h/.c`:
  - `size_t net_dns_build_query(uint8_t *out, size_t cap, uint16_t tx_id, const char *hostname);`
  - `bool net_dns_parse_first_a(const uint8_t *pkt, size_t len, uint16_t expected_id, uint32_t *ip_out);`
  - `bool net_dns_parse_ipv4_literal(const char *str, uint32_t *ip_out);` (strict dotted-quad parser, rejects leading zeros / trailing junk — also reusable by `net_radio.c`!).
- `net_sntp.c` switches to calling `net_dns_build_query` and `net_dns_parse_first_a` with zero behavior change (all existing `net_sntp_test.c` tests stay green!).
- UDP port allocation: `net_sntp` keeps `NET_DNS_CLIENT_PORT = 49153U`; `net_radio` registers `NET_RADIO_DNS_PORT = 49154U` (or `net_audio` uses `4010U` and `net_radio` uses `49154U`, using `6/6` of `NET_UDP_MAX_HANDLERS = 6U`, `0 B` growth in `NetCore`!).

### 5.2 Unified Zero-Extra-RAM PCM Jitter Buffer (`middleware/decoders/decoder_sdram.h`, `middleware/net_pcm_ring.h/.c`)
- In `middleware/decoders/decoder_sdram.h`, add a union member to `DecoderSdramScratch`:
  ```c
  struct {
      int16_t pcm_ring[NET_PCM_RING_FRAMES * PLAYER_PCM_CHANNELS]; /* 16384 * 2 * 2 B = 65,536 B */
  } net_pcm;
  ```
  - `_Static_assert(sizeof(decoder_sdram.net_pcm) <= sizeof(decoder_sdram))` — **`0 B` growth in `sizeof(DecoderSdramScratch)`** (`98,816 B` unchanged!).
- Pure-C11 `middleware/net_pcm_ring.h/.c` (host-testable, zero HAL):
  - Capacity: `NET_PCM_RING_FRAMES = 16384U` stereo 16-bit frames (`341 ms` @ 48 kHz, `371 ms` @ 44.1 kHz, `512 ms` @ 32 kHz).
  - Concurrency: single producer (`status_report_task`) / single consumer (`player_audio_task`), synchronized with brief PRIMASK critical sections around `head`/`tail`/metadata reads & writes (`memcpy` runs on disjoint ring segments before advancing `head`/`tail`).
  - **Prefill threshold:** `target_frames` configurable per source (`~80 ms` = `3,840` frames @ 48 kHz for UDP; `~120 ms` = `5,760` frames @ 48 kHz for WebSocket). `net_pcm_ring_ready()` becomes `true` once `used >= target_frames`.
  - **Adaptive Clock-Drift Compensation (integer-only, click-free):**
    - On each `1152`-frame DMA block read (`net_pcm_ring_read_block(ring, dst, 1152, &underrun, &drift_step)`):
      - If `drift_enabled` (true for UDP where sender runs on PC clock; false for WebSocket where TCP `rx_window` naturally locks sender to STM32 clock!):
        - High-water (`used > target_frames + target_frames * 3 / 4`): consume `1153` frames from ring and blend the last two frames `(a + b) / 2` into output frame `1151` (drops 1 frame smoothly -> `-868 ppm` max pull).
        - Low-water (`used < target_frames / 2` and `used >= 1152`): consume `1151` frames from ring and linearly interpolate 1 extra frame in the middle (adds 1 frame smoothly -> `+868 ppm` max pull).
        - Hysteresis keeps drift adjustments inactive inside `[target/2, target*7/4]` so bit-exact PCM passes untouched during normal operation!
  - **Packet-Loss Concealment (PLC) on brief underrun:**
    - If `used < needed`: copy available frames, smoothly ramp the remaining tail to `0` over up to `32` samples (linear fade-out), fill remainder with silence, set `was_starved = true`, increment `underrun_blocks`, and apply a `32`-sample linear fade-in when audio resumes — **zero harsh clicks or pops**.
  - **Overflow protection:** If incoming write exceeds free space (e.g. burst on UDP), drop oldest unread frames cleanly (`overrun_frames += dropped`) so latency never spirals upward.

### 5.3 UDP PCM Network DAC Receiver (`middleware/net/net_audio.h`, `middleware/net/net_audio.c`)
- Pure C11, zero heap, registers UDP port `NET_AUDIO_UDP_PORT = 4010U` on `NetCore`.
- **Wire Protocol (`SYNA` v1, 16-byte header, little-endian):**
  - Bytes `0..3`: magic `'S','Y','N','A'`
  - Byte `4`: `version = 1U`
  - Byte `5`: `kind`:
    - `1` (`NET_AUDIO_PKT_PCM`): payload is `4 * N` bytes of interleaved 16-bit LE stereo PCM (`1 <= N <= 352`, max payload `1,408 B`, total UDP `<= 1,424 B`).
    - `2` (`NET_AUDIO_PKT_META`): payload is up to `255 B` of NUL-delimited UTF-8 `title\0artist\0source\0` (sanitized to valid printable UTF-8, NUL-terminated).
    - `3` (`NET_AUDIO_PKT_STOP`): graceful stop from active sender IP/port.
    - `4` (`NET_AUDIO_PKT_PING`): probe/status request -> replies via `net_core_send_udp()` with a 16-byte `'S','Y','N','R'` packet containing `{magic[4]="SYNR", version=1, state, fill_pct, reserved, active_rate(u32 LE), seq_echo(u32 LE)}` so `lan_dac_sender.py` can verify connectivity and display live buffer fill!
  - Bytes `6..7`: `flags` (`uint16_t LE`, reserved `0`).
  - Bytes `8..11`: `seq` (`uint32_t LE`, monotonic sequence per sender; detects lost/reordered packets via unsigned delta; gaps `1..4` packets inject `gap * last_pkt_frames` zero/PLC frames up to 1,408 frames so timing stays locked, while large jumps `> 4` resync `expected_seq`).
  - Bytes `12..15`: `sample_rate` (`uint32_t LE`, must be `32000`, `44100`, or `48000`).
- **Sender Lock & Idle Timeout:**
  - Accepts packets when `enabled && !suppressed` (suppressed during USB MSC / LAN OTA).
  - Locks onto first active `(src_ip, src_port)` until either `NET_AUDIO_PKT_STOP` arrives or `NET_AUDIO_IDLE_TIMEOUT_MS = 2500U` elapses without PCM packets (then invokes `on_stop` callback cleanly).
  - If a rate change occurs mid-stream from the active sender, cleanly restarts PCM playback at the new rate.
  - Exposes diagnostics (`packets_rx`, `packets_lost`, `overruns`, `active_rate`, `sender_ip`, `title`, `artist`, `source`).

### 5.4 Browser WebSocket Direct Audio Cast (`middleware/net/net_ws.h/.c`, `middleware/net/net_http.h/.c`)
- **Zero extra `NetHttpConn` / `NetTcpConn` slots:**
  - Add `NET_HTTP_CONN_WS_AUDIO` state to `NetHttpConn` (mirroring `NET_HTTP_CONN_RECV_OTA`!).
  - When `GET /ws/audio` arrives with `Upgrade: websocket` and `Sec-WebSocket-Key: <key>` (case-insensitive header matching):
    - If `ota_conn != NULL` or `ops.ws_audio_accept == NULL` or `!ops.ws_audio_accept(app_ctx, &err_code)`: return `409 Conflict` / `503 Service Unavailable` cleanly.
    - If an older WebSocket audio connection is already active (`http->ws_conn != NULL`): cleanly close/evict the old `ws_conn` (anti-zombie browser-tab takeover!).
    - Compute RFC 6455 `Sec-WebSocket-Accept = Base64(SHA1(key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"))` using a tiny self-contained integer-only SHA-1 + Base64 helper inside `middleware/net/net_ws.c` (~85 lines, zero heap, zero mbedTLS dependency!), respond `HTTP/1.1 101 Switching Protocols`, set `tcp_conn->idle_timeout_ms = 0U` (or `15000U` with browser keepalive / `60000U` so paused browser tab doesn't drop prematurely; **Builder call: `60000U`**, and browser sends lightweight WS ping/text keepalive while paused!), and transition `hc->state = NET_HTTP_CONN_WS_AUDIO`.
- **RFC 6455 Incremental Frame Decoder (`middleware/net/net_ws.h/.c`):**
  - Handles arbitrary TCP segment splits across 2–14 byte frame headers, 4-byte client masking key (`MASK=1` mandatory per RFC 6455), and arbitrary payload lengths (`<= 65536 B`).
  - **Binary frames (`opcode 0x2`, plus `0x0` continuations):** Unmasks bytes in-place in small `256 B` chunks on stack, preserves 0..3 leftover alignment bytes across frames (`rem[4]`) so every write to `net_pcm_ring` is 4-byte stereo-frame aligned!
  - **Text frames (`opcode 0x1`, max 256 B):** JSON config `{"rate":48000,"title":"...","artist":"..."}` (starts/configures `PLAYER_COMMAND_NET_PCM` with `drift_enabled = false`, `target = 120 ms`) or `{"cmd":"stop"}`.
  - **Control frames:** `PING (0x9)` -> replies with unmasked `PONG (0xA)` carrying echoed payload (`<= 125 B`); `CLOSE (0x8)` -> sends `CLOSE` frame and closes TCP slot; `PONG (0xA)` -> ignored.
  - **Hardware-paced TCP Backpressure:** `http_rx_window()` for `NET_HTTP_CONN_WS_AUDIO` returns `min(NET_TCP_MSS, ops.ws_audio_rx_window(app_ctx))` (which reports `net_pcm_ring_free_bytes()`, clamped to `0` when `< 1024 B` free, plus sends a `net_tcp_send_window_update()` from `net_service_poll()` as soon as free space recovers `>= 4096 B`!). This paces browser `ws.send()` directly to the STM32's hardware `WM8994` DAC clock with zero buffer overflow and zero clock drift!

### 5.5 Outbound TCP Client (`middleware/net/net_tcp.h/.c`) & HTTP/ICY Radio (`middleware/net/net_radio.h/.c`)
- **Outbound TCP extension in `middleware/net/net_tcp.h/.c`:**
  - Add `NET_TCP_SYN_SENT` to `NetTcpState` and `#define NET_TCP_CLIENT_LISTENER 0xFFU`.
  - Store `NetTcpCallbacks client_cbs; void *client_app_ctx; uint16_t next_ephemeral_port;` (only ~26 B on `NetTcp`!).
  - In `on_tcp_segment()`: call `find_conn(tcp, src_ip, src_port, dst_port)` **before** `find_listener_idx(tcp, dst_port)` so packets belonging to an outbound client connection route cleanly to `conn` without matching any local listener port!
  - Add `NetTcpConn *net_tcp_connect(NetTcp *tcp, uint32_t remote_ip, uint16_t remote_port, uint32_t idle_timeout_ms, const NetTcpCallbacks *cbs, void *app_ctx, uint32_t now_ms);`:
    - Allocates a free (or `TIME_WAIT`) slot from the existing `NET_TCP_MAX_CONNS = 5U` pool (`0 B` extra `NetTcpConn` RAM!), assigns ephemeral `local_port` in `49152..65535`, initializes `SYN` (`tx_has_syn = true`, `state = NET_TCP_SYN_SENT`), transmits `SYN` with `MSS` option, retries on RTO up to `NET_TCP_MAX_RETRIES`, and transitions `SYN_SENT -> ESTABLISHED` on matching `SYN|ACK` (sending `ACK` and calling `cbs->on_accept(app_ctx, conn)`).
    - Keeps listener 0 (HTTP) `max_conns = 4U` when no outbound client is active (preserving all existing 4-slot HTTP tests!), and dynamically caps inbound HTTP to **`3U` active slots while an outbound client (`NET_TCP_CLIENT_LISTENER`) is open** (`3 HTTP + 1 Console + 1 Radio = 5U`, guaranteeing Console takeover can never starve Radio and HTTP can never starve Console!).
    - In `net_radio.c`, if `net_tcp_connect()` returns `NULL` because short-lived `Connection: close` HTTP slots are momentarily full (e.g., right after `POST /api/stream` with an IPv4 literal URL), `net_radio` stays in `NET_RADIO_CONNECTING` retrying `net_tcp_connect()` every `50 ms` for up to `1,000 ms` before reporting `"tcp pool busy"`!
- **HTTP/ICY Stream Pull Engine (`middleware/net/net_radio.h`, `middleware/net/net_radio.c`):**
  - Pure C11, zero heap (`~1.0 KiB` struct in SRAM1: parsed URL host/path/port, `hdr_buf[512]`, `icy_meta_buf[256]`, `title[128]`, `station[96]`, `last_err[48]`, state machine).
  - States: `NET_RADIO_IDLE`, `NET_RADIO_DNS`, `NET_RADIO_CONNECTING`, `NET_RADIO_HTTP_HDR`, `NET_RADIO_STREAMING`, `NET_RADIO_ERROR`.
  - **URL parser:** Accepts `http://<host>[:<port>][/<path>]` (max 255 chars; default port `80`, default path `"/"`). Rejects `https://`, empty host, port `0` / `> 65535`, whitespace/CR/LF injection (prevents HTTP header injection!).
  - **DNS resolution:** If `<host>` is an IPv4 literal (`net_dns_parse_ipv4_literal`), connects immediately; otherwise queries DHCP Option `6` `dns_ip` (fallback `223.5.5.5` / `1.1.1.1` if DHCP DNS missing) over UDP port `49154U` using `net_dns_build_query()` / `net_dns_parse_first_a()` (`2500 ms` timeout, 2 retries).
  - **HTTP/1.0 + ICY Request & Response Parser:**
    - Sends `GET <path> HTTP/1.0\r\nHost: <host>[:<port>]\r\nUser-Agent: SY-RTOS-MP3Player/1.4\r\nIcy-MetaData: 1\r\nConnection: close\r\n\r\n`.
    - Accepts `HTTP/1.0 200`, `HTTP/1.1 200`, and `ICY 200`.
    - Handles `301`/`302`/`303`/`307`/`308` redirects (up to `2` hops, strictly `http://` only — `https://` redirect transitions to `NET_RADIO_ERROR` with `"https redirect unsupported"`!).
    - Parses headers case-insensitively: `icy-metaint`, `icy-name`, `icy-br`, `content-type`, `transfer-encoding: chunked`, `location`.
    - Codec selection: `audio/mpeg` / `audio/mp3` -> `TRACK_CODEC_MP3`; `audio/wav` / `audio/x-wav` / `audio/wave` -> `TRACK_CODEC_WAV` (parses minimal RIFF/WAVE header in first bytes to extract `sample_rate` & `channels`, rejecting non-PCM/unsupported rates); unknown/`application/octet-stream` -> sniffs `RIFF` vs MP3 (`0xFF 0xE0` / `ID3`); explicitly unsupported (`audio/aac`, `audio/aacp`, `audio/ogg`, `text/html`) -> `NET_RADIO_ERROR` with `"unsupported stream type"`.
  - **Inline Chunked Decoder + ICY Metadata Demuxer:**
    - Optional HTTP/1.1 chunked-transfer unwrapper (`hex-size\r\n<bytes>\r\n`, bounded safely).
    - Inline `icy_metaint` byte counter: forwards exact audio bytes to `ops.stream_push(ctx, data, len)`, strips `1 + L * 16` metadata bytes without ever forwarding them to the audio decoder, parses `StreamTitle='...';` (handling escaped/embedded single quotes up to `';`), and invokes `ops.on_meta(ctx, title, station)`.
  - **TCP Flow Control Backpressure:** `radio_rx_window()` returns `min(NET_TCP_MSS, ops.stream_free(ctx))` and `net_radio_poll()` sends `net_tcp_send_window_update()` when paused at window `0` and `stream_free() >= 4096U`!
  - **Disconnect & Timeout:** `10,000 ms` connect/header/stream stall timeout -> closes TCP, signals `ops.stream_eof(ctx, true)`, sets `NET_RADIO_ERROR` with descriptive message.

### 5.6 Player Integration (`app/player.h`, `app/player.c`)
- Add two new `PlayerCommand` values (at the end of the enum, preserving existing values):
  - `PLAYER_COMMAND_NET_PCM` (`value = sample_rate` in `{32000, 44100, 48000}`; `path` carries optional display label `"UDP"` / `"WS"`).
  - `PLAYER_COMMAND_NET_STREAM` (`value = packed (codec << 24) | (channels << 20) | sample_rate` — e.g., `TRACK_CODEC_MP3` with `0` rate auto-probed, or `TRACK_CODEC_WAV` with probed `rate` & `channels`).
- Add small thread-safe streaming APIs in `app/player.h`:
  - `typedef enum { PLAYER_AUDIO_SOURCE_SD = 0, PLAYER_AUDIO_SOURCE_NET_PCM = 1, PLAYER_AUDIO_SOURCE_NET_STREAM = 2 } PlayerAudioSource;` (exposed in `PlayerDiagnostics.audio_source` so UI & REST know cleanly; avoids `PLAYER_SOURCE_*` collision with `PlayerSource`!).
  - `NetPcmRing *player_net_pcm_ring(void);` (returns pointer to `NetPcmRing` backed by `decoder_sdram.net_pcm.pcm_ring`, valid while `PLAYER_AUDIO_SOURCE_NET_PCM` is starting/playing!).
  - `size_t player_net_stream_free(void);`
  - `size_t player_net_stream_push(const uint8_t *data, size_t len);` (writes to existing `ring`, signals `EVENT_DATA`).
  - `void player_net_stream_eof(bool error);` (sets `reader_eof`/`reader_error`, signals `EVENT_DATA`).
- **Exclusive Ownership of `decoder_sdram` and `ring`:**
  - `PLAYER_COMMAND_NET_PCM` sets `reader_active = false`, `diagnostics.audio_source = PLAYER_AUDIO_SOURCE_NET_PCM`, `diagnostics.seekable = false`, `diagnostics.duration_ms = 0`, resets `net_pcm_ring` (pointing at `decoder_sdram.net_pcm.pcm_ring`), waits for `net_pcm_ring_ready()` (or stop/cancel/timeout `5000 ms`), primes 2 half-buffers, starts `audio_out`, and services DMA half-buffer refills + `publish_spectrum_block()` + `service_audio_controls()` cleanly until stopped!
  - `PLAYER_COMMAND_NET_STREAM` sets `reader_active = false`, `diagnostics.audio_source = PLAYER_AUDIO_SOURCE_NET_STREAM`, `diagnostics.seekable = false`, `diagnostics.duration_ms = 0`, resets `ring` (`encoded[32 KiB]`), and enters the existing `play_track()` decode pipeline (skipping `track_reader_open` and pre-filling from `player_net_stream_push()` with `PLAYER_PREFILL_BYTES = 8192U`)!
  - `PLAYER_COMMAND_PLAY` (SD track), `PLAYER_COMMAND_STOP`, and `PLAYER_COMMAND_USB_MSC` cleanly terminate any active Network Audio session before touching SD or `decoder_sdram`!
  - Pause/Resume: allowed cleanly for `PLAYER_AUDIO_SOURCE_NET_PCM` (WebSocket Cast pauses via TCP window = 0; UDP drops incoming packets while paused or resumes cleanly) and rejected/stopped gracefully for live radio (`PAUSE` stops or pauses cleanly; **Builder call:** `PAUSE` on live `NET_STREAM` returns `PLAYER_CONTROL_INVALID` or acts as `STOP` — let `PAUSE` work on `NET_PCM` and return `PLAYER_CONTROL_INVALID` on `NET_STREAM` since live HTTP radio cannot pause indefinitely, while `STOP` always works!).
- **Fast Ethernet Poll & Anti-Stall UART Chunking (Builder Call — solves 67 ms UART TX vs 29 ms ETH RX ring conflict):**
  - `net_service_active_fast_poll()` returns `true` whenever `net_audio`, `ws_audio`, or `net_radio` is active (already wakes in `< 1 ms` on `ETH_IRQHandler -> console_notify_ext()`, with `wait_ms = 5 ms` loop cap for crisp timeout/window-update ticks).
  - Because `status_report_task` owns both periodic 1 s UART telemetry (~770 B = ~67 ms blocking at 115200 8N1) and `net_service_poll()`, while `bsp/eth_net.c` holds `ETH_RX_DESC_CNT = 4U` (~29.3 ms burst capacity at 48 kHz UDP `7.33 ms/pkt`), `app/status_report.c`'s `emit_or_fallback()` MUST split outgoing telemetry into **`<= 96 B` chunks (`8.3 ms` max UART TX per chunk)** whenever `net_service_active_fast_poll()` is true, invoking `net_service_poll(os_time_ms())` between chunks! Because `status_report_task` is the sole normal-mode console writer, UART1, TCP `2323`, and Web `/api/console` still receive unbroken 1 s telemetry lines (`0 B` extra RAM, zero `bsp/console.c` regressions, **3.5x safety margin** inside the 29.3 ms ETH RX ring).

### 5.6.1 `NET_STREAM` Initial Resync & Non-Fatal Rebuffering (Builder Call)
- **Live mid-frame MP3 join:** On `PLAYER_COMMAND_NET_STREAM` with `TRACK_CODEC_MP3`, `player.c` initializes `net_stream_resyncing = true` so `next_pcm()` skips leading partial/garbage bytes (including `MP3_UNSUPPORTED`/`MP3_CORRUPT`) up to `16,384 B` until the first valid MPEG-1 Layer III frame locks at `32/44.1/48 kHz` (reusing the existing seek-resync path), then sets `net_stream_resyncing = false`.
- **Transient network jitter rebuffering:** While `active_source == PLAYER_AUDIO_SOURCE_NET_STREAM` and `ring` drains before `reader_eof`/`reader_error`, `next_pcm()` returns a non-fatal `PCM_REBUFFER` instead of aborting after 17 ms with `PLAYER_ERROR_DEADLINE`. `play_track()` increments `diagnostics.underruns++` (leaving `first_error` untouched), ramps the half-buffer tail smoothly to silence, feeds zero PCM on subsequent DMA halves while waiting for `stream_buffer_used(&ring) >= PLAYER_PREFILL_BYTES (8192U)` (or `reader_eof`/`reader_error`/`stop_requested`), and resumes decoding with a 32-sample fade-in. `net_radio`'s `10,000 ms` stall timeout bounds prolonged WAN outages cleanly. Mid-stream sample-rate changes or unexpected TCP disconnects stop cleanly into `NET_RADIO_ERROR` (no silent infinite auto-reconnect loop).

### 5.6.2 Source Priority, Preemption & Lifecycle Matrix (Builder Call)
- **Boot default:** `net_audio` auto-accept (`enabled`) defaults to **`true`** at boot (plug-and-play LAN DAC).
- **Strict priority order (highest -> lowest):**
  1. **LAN OTA & USB MSC:** Active OTA or active USB MSC (`usb_msc.active == true`) immediately stops and rejects all UDP/WS/Radio streams (`HTTP 409`, WS `503`/close, UDP ignored, Radio aborted). `PLAYER_COMMAND_USB_MSC=1` keeps its existing `player.c` requirement that playback be `STOPPED`/`ERROR` first (UI/CLI stop playback before entering USB MSC, identical to SD mode).
  2. **Music Alarm:** An alarm firing preempts any active SD, UDP, WS, or Radio playback (stopping `net_service` audio cleanly before starting the alarm track). Dismissing the alarm returns to `STOPPED` with the SD resume bookmark intact.
  3. **Explicit user transport (Last-Writer-Wins):**
     - Starting an **SD track** (`PLAYER_COMMAND_PLAY`) stops any active UDP/WS/Radio cleanly.
     - Starting **HTTP Radio** (`radio play` / `POST /api/stream`) stops any active SD/UDP/WS cleanly; while Radio is active, incoming UDP `4010` packets are ignored so background PC noise cannot hijack the radio.
     - Opening **Browser WebSocket Cast** (`ws://.../ws/audio`) stops any active SD/UDP/Radio (and evicts any older WS audio tab); while WS Cast is active, incoming UDP `4010` packets are ignored.
     - Incoming **UDP `4010` PCM** (when `enabled == true` and not in OTA/USB/Alarm/WS/Radio) automatically claims an idle `STOPPED` player OR preempts local SD playback (preserving SD resume state!).
- **Post-stop behavior:** When UDP hits its `2,500 ms` idle timeout (or receives `STOP`), or WS closes, or Radio stops/errors, the player returns cleanly to `STOPPED` with the user's prior SD resume bookmark intact (never auto-resumes SD).

### 5.7 UI, CLI, REST & Web UI (`app/player_ui.h/.c`, `app/uart_cmd.c`, `app/net_service.h/.c`, `tools/net/webui.html`)
- **UI (`app/player_ui.h/.c`):**
  - Thread-safe `PlayerUiNetAudioSummary` pushed from `net_service`: `{ uint8_t mode; /* 0=IDLE,1=UDP,2=WS,3=RADIO */ uint32_t sample_rate; uint8_t fill_pct; char title[96]; char subtitle[64]; char badge[8]; }`.
  - When `player.audio_source != PLAYER_AUDIO_SOURCE_SD` (`NET_PCM` or `NET_STREAM`):
    - Snapshot & preserve the user's SD resume state (`persist_state.last_*`, `selected`, `active_queue_pos`) identically to `AlarmResumeSnapshot` so Network Audio **never** overwrites SD bookmarks or triggers QSPI flash writes!
    - Render live title, subtitle (`"LAN DAC · UDP 48kHz"` / `"Web Cast · 48kHz"` / `"HTTP Radio · <station>"`), codec badge (`"UDP"` / `"WS"` / `"ICY"`), and live 16-band spectrum on **Now Playing** and **Ambient** screens; disable Seek slider & Fav button while in Network Audio mode; allow Stop / Volume / Mute / EQ / Route / Balance normally!
    - When a **Music Alarm** triggers while Network Audio is playing, `player_ui` stops Network Audio (via `net_service_stop_audio()` or `PLAYER_COMMAND_PLAY` preemption) and plays the alarm track normally!
    - When **USB MSC** or **LAN OTA** begins, `net_service` immediately stops and suppresses all UDP/WS/Radio sessions!
- **CLI (`app/uart_cmd.c`):**
  - `netaudio` — prints `[cmd] ok netaudio mode=<IDLE|UDP|WS|RADIO> en=<0|1> rate=<hz> fill=<pct> pkts=<n> lost=<n> underrun=<n> title=<...>`
  - `netaudio on` / `netaudio off` / `netaudio stop`
  - `radio play <http://url>` / `radio stop`
- **HTTP REST (`middleware/net/net_http.h/.c`, `app/net_service.c`):**
  - `GET /api/stream` -> `{"mode":"IDLE|UDP|WS|RADIO","enabled":true,"rate":48000,"fillPct":52,"pkts":1234,"lost":0,"underrun":0,"drift":0,"title":"...","artist":"...","source":"...","radioState":"IDLE|DNS|CONNECTING|STREAMING|ERROR","radioUrl":"...","radioStation":"...","radioErr":""}`
  - `POST /api/stream` -> `{"action":"stop"}` | `{"enabled":true|false}` | `{"action":"radio_play","url":"http://..."}` (returns `409` during OTA or USB MSC, `400` on invalid URL / `https://`).
  - `GET /ws/audio` -> RFC 6455 WebSocket upgrade (`101 Switching Protocols`).
  - `GET /api/status` adds `"netAudio":"IDLE|UDP|WS|RADIO"`.
- **Web UI (`tools/net/webui.html`, `MAX_GZIP_BYTES = 12288` = 12 KiB):**
  - 5 responsive compact tabs: **Now** | **Library** | **Stream** | **Console** | **System**.
  - **Stream tab:**
    1. **Live Status Bar:** Mode badge (`IDLE`/`UDP DAC`/`Web Cast`/`HTTP Radio`), sample rate, jitter buffer progress bar, packet/loss counter, Auto-Accept toggle, and **Stop** button.
    2. **Browser Cast (`ws://`):** Local audio file picker (`<input type="file" accept="audio/*">`), decodes with `AudioContext` (resampling to `48000 Hz` stereo via `OfflineAudioContext` if source rate isn't `32/44.1/48 kHz`!), streams 16-bit LE PCM chunks over `ws://mp3player.local/ws/audio` paced by `ws.bufferedAmount`, with Play / Pause / Stop / Seek timeline and elapsed time!
    3. **HTTP / ICY Radio:** URL input (`http://...`) + Play / Stop + one-click built-in plain-`http://` demo presets (`SomaFM Groove Salad`, `SomaFM Drone Zone`, `SomaFM Def Con`) + live ICY station/title/error display!
    4. **PC System Audio Tip:** Displays `python tools/net/lan_dac_sender.py --loopback` one-liner pointing at the board's current IP / `mp3player.local:4010`.

### 5.8 Companion PC Sender (`tools/net/lan_dac_sender.py`)
- Cross-platform Python 3 tool (standard library only for `--tone` and `--file *.wav`, optional `ffmpeg` subprocess for any compressed file/URL, optional `pyaudiowpatch` / `soundcard` for Windows WASAPI Loopback global system audio!).
- Sends `SYNA` v1 `PING` handshake first to verify reachability & board readiness, sends `META` packet (`title`, `artist`, `source`), streams paced `352`-frame (`1,408 B` PCM, `7.33 ms` @ 48 kHz) UDP packets with monotonic `seq`, and sends graceful `STOP` on `Ctrl-C` / EOF!

---

## 6. Build, Stack & Verification Plan

### Build & Static Analysis
- Wire new `.c` files into `iar/SY-RTOS-MP3Player.ewp` (`Debug` and `Secure`, distinct basenames, `-Ohs` on `Net` group):
  - `Net` group: `middleware/net/net_dns.c`, `middleware/net/net_audio.c`, `middleware/net/net_ws.c`, `middleware/net/net_radio.c`.
  - `Player` / `Audio` group: `middleware/net_pcm_ring.c`.
- Update `iar/stack_usage.suc` with every new indirect call edge (`net_audio`, `net_ws`, `net_radio`, outbound `net_tcp` client callbacks, `/api/stream`) so `Debug` and `Secure` link with **0 errors, 0 warnings** and exact `status_report_task` stack (`< 16,384 B`).
- Verify signed `v1.4.0-sec3.sfb` via `tools/sbsfu/build-secure.ps1` + `verify-image.py`: 4-byte aligned payload, `.sdram` free `>= 102,400 B`, Active Flash & SRAM1 comfortably within budget.

### Host Unit Tests (MSVC C11 `/W4 /WX`, Debug & Release)
- `net_dns_test.c` (or shared in `net_sntp_test.c`): query encoding, compressed A-record decoding, cyclic pointer loop guard (`<= 16` hops), strict IPv4 literal parser.
- `net_pcm_ring_test.c`: wraparound, prefill threshold, overrun drop-oldest, PLC fade-out/fade-in on underrun, adaptive ±1-frame drift insertion/drop + hysteresis deadband, zero-extra-SDRAM `_Static_assert`.
- `net_audio_test.c`: `SYNA` v1 `PCM`/`META`/`STOP`/`PING->SYNR`, sequence loss PLC injection, rate change restart, sender lock & `2500 ms` idle timeout, `enabled=false` & OTA/USB suppression.
- `net_ws_test.c`: RFC 6455 SHA-1 + Base64 `Sec-WebSocket-Accept` known-answer vector (`dGhlIHNhbXBsZSBub25jZQ==` -> `s3pPLMBiTxaQ9kYGzzhZRbK+xOo=`), masked frames split across arbitrary TCP chunks, unaligned binary frame tail carry (`rem[4]`), text JSON config, `PING->PONG`, `CLOSE`, takeover, backpressure `rx_window`.
- `net_tcp_test.c`: outbound `net_tcp_connect()` (`SYN -> SYN|ACK -> ACK -> ESTABLISHED`), RTO retransmit, peer `RST`, server-listener + outbound-client coexistence in the `5`-slot pool, `rx_window` flow control & `net_tcp_send_window_update()`.
- `net_radio_test.c`: URL validation (reject `https://` & CRLF injection), DNS -> TCP connect -> HTTP/1.0 + `ICY 200 OK`, `301`/`302` redirect (and `https://` redirect rejection), chunked transfer decoding, `icy-metaint` exact byte-boundary demuxing + `StreamTitle` extraction, WAV header sniff, TCP `rx_window` backpressure, stall timeout.
- `player_test.c`, `player_ui_test.c`, `net_http_test.c`, `net_service_test.c`, `uart_cmd_test.c`: `PLAYER_COMMAND_NET_PCM` & `PLAYER_COMMAND_NET_STREAM` lifecycle, SD bookmark preservation across Network Audio, Alarm preemption, USB MSC / LAN OTA immediate shutdown & `409` rejection, CLI `netaudio`/`radio`, REST `/api/stream` & `/ws/audio`.

### Live STM32F746G-Discovery Hardware Verification (Deployed via 100 Mbps LAN OTA!)
1. Deploy signed `v1.4.0-sec3.sfb` onto the live `v1.3.0-sec3` board (`http://mp3player.local/api/ota`) -> verify `fw=1.4.0 sec=3` with all prior settings/RTC/favorites intact.
2. **UDP PCM Network DAC live check:** Run `tools/net/lan_dac_sender.py --host 192.168.31.208 --tone 440 --duration 15` (and 44.1 kHz test) -> verify `SYNR` ping, `mode=UDP`, `rate=48000`, `fillPct` steady around target, live LCD spectrum + WM8994 volume/EQ control, `underrun=0`, `ethErr=0`, clean `STOP` & idle return, and SD bookmark preserved.
3. **Browser WebSocket Cast live check:** Connect Python RFC 6455 WebSocket client to `ws://192.168.31.208/ws/audio`, send metadata JSON + 10 s of 48 kHz PCM (verifying TCP `rx_window` pacing!), confirm `mode=WS`, `underrun=0`, `ethErr=0`, clean close.
4. **HTTP/ICY Radio live check:** Serve a real local HTTP/ICY MP3 stream (with `icy-metaint: 8192` + `StreamTitle='Phase3 Live Test';`) from the host PC on the LAN (`http://<pc-ip>:18080/live.mp3`), trigger `POST /api/stream {"action":"radio_play","url":"..."}` -> verify `mode=RADIO`, `radioState=STREAMING`, live ICY title displayed, `underrun=0`, `decErr=0`, `ethErr=0`, clean `stop`! Also verify `https://` URL rejected cleanly (`400`) and live Alarm preemption during UDP/Radio playback!

---

## 7. Left to the Builder
- Exact CSS/HTML compression layout of the 5th **Stream** tab in `tools/net/webui.html` (within `<= 12,288 B` gzip target) and exact LCD coordinates of the Network Audio badge/subtitle reusing existing Now Playing / Ambient labels.
- Exact `iar/stack_usage.suc` entries for any `-Ohs`-inlined callbacks observed during IAR `Secure` linking.
- Exact built-in plain-`http://` demo radio preset URLs in `webui.html` (verify they are plain `http://` MP3 streams, editable by the user in the URL box).
