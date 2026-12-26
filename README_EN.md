<div align="center">

# SY-RTOS Hi-Fi MP3 Player

**A zero-heap, integer-only, SBSFU-signed networked Hi-Fi audio player on STM32F746G-Discovery powered by [SY-RTOS](https://github.com/cyang812/SY-RTOS)**

[简体中文](README.md) · [English](README_EN.md)

[![MCU](https://img.shields.io/badge/MCU-STM32F746NG%20%7C%20216MHz-03234B?style=flat-square)](#architecture)
[![FPU](https://img.shields.io/badge/FPU-None%20%28Integer%20Only%29-2E7D32?style=flat-square)](#key-features)
[![Heap](https://img.shields.io/badge/C%20Heap-0%20B-2E7D32?style=flat-square)](#memory--stack-budget-v150-sec3)
[![Firmware](https://img.shields.io/badge/Firmware-v1.5.0--sec3%20%28SBSFU%29-1565C0?style=flat-square)](#sbsfu-secure-boot--lan-ota)
[![Host Tests](https://img.shields.io/badge/Host%20Tests-71%2F71%20Debug%20%26%20Release-43A047?style=flat-square)](#build-test--flash)

<br/>

<img src="docs/images/lvgl-tour.gif" alt="SY-RTOS MP3 Player On-Board LVGL UI Tour" width="600"/>

*Live 480×272 RGB565 LTDC framebuffer capture from STM32F746G-Discovery running `v1.5.0-sec3` (playing 水星记 — Guo Ding, FLAC 44.1 kHz)*

</div>

---

## Key Features

Built strictly with **no FPU (`--fpu=None`), zero C dynamic heap, and pure C11 integer/fixed-point math**, pushing the STM32F746G-Discovery peripherals to their limits (`v1.5.0-sec3`):

### 1. Multi-Format Hi-Fi Audio Decoding (Zero Heap, Fixed-Point)
All decoders share a `98,816 B` `.sdram` union and drive **SDMMC1 DMA → FatFs → 32 KiB ring → decoder → SAI2 DMA → WM8994** at `32 / 44.1 / 48 kHz` 16-bit stereo:

| Format | Coverage | Artwork / Metadata / Seek |
| :--- | :--- | :--- |
| **MP3** | MPEG-1/2/2.5 Layer III (8–48 kHz, mono/stereo, CBR/VBR, fixed-point Helix) | ID3v2/v1, APIC covers, Xing/VBRI/CBR seek |
| **FLAC** | RFC 9639 integer-only subset (44.1/48 kHz, 8/16/24-bit, CRC-8/16, blocks ≤ 4,608) | `PICTURE` art, Vorbis comments, frame seek |
| **M4A (ALAC / AAC-LC)** | Lossless ALAC (incl. 24-bit) & fixed-point Helix AAC-LC (mono/stereo) | `moov`/`meta`/`covr` art, sample seek |
| **APE** | Monkey's Audio lossless (integer-only) | Tags & seek |
| **WAV / WAV Ext** | 8/16/24/32-bit PCM, EXTENSIBLE, G.711 A-law/μ-law, IMA ADPCM (2×/4× upsampling below 32 kHz) | RIFF `ID3 ` tags, precise seek |
| **AIFF / AIFC** | 8/16/24/32-bit PCM (`NONE`/`sowt`), A-law/μ-law | Embedded `ID3 ` / `id3 ` art & tags |

### 2. Touch Hi-Fi UI, Ambient Bedside Clock & Music Alarm
- **4.3" LCD + DMA2D + VSYNC Tear-Guard:** Double RGB565 framebuffers (fixed 180° orientation), LTDC Layer 1 HUD overlay, inertial LVGL library (`All` / `Folders` / `Lists` / `Favs` + `# / A..Z` rail + format filter).
- **Embedded Artwork & Synced Lyrics:** JPEG (≤ 2048×2048) / PNG (≤ 672×672) covers (≤ 1.25 MiB) and UTF-8 `.lrc` lyrics (sidecar or embedded `USLT`), rendered with a QSPI XIP `CJK24` bilingual font.
- **Three Upper-Deck Curtains:**
  - `Vis`: 12-band peak-hold `Bars`, `Mirror`, 64-pt `Scope`, dual ballistic `VU` meters
  - `Audio`: WM8994 5-band hardware EQ (presets + draggable Hermite curve), balance, sleep timer, `HP` / `Spk` / `Both` routing
  - `Lyrics`: 3-line highlighted `.lrc` with tap-to-seek and sync nudge
- **Ambient Desk Mode & Music Alarm:** Full-screen corner clock while playing and rounded 7-segment bedside clock in standby, driven by a **`32.768 kHz` LSE RTC + `BKP0R/BKP1R` warm-reboot retention** with linear fade-in Music Alarm (`Snooze` +5 min, `Dismiss`, and auto-dismiss on remote `STOP`).
- **Hybrid Persistence & Physical Button:** `4 KiB` BKPSRAM (5 s checkpoints) + `8 KiB` QSPI dual-sector journal (volume, EQ, favorites, alarm, timezone); blue User button (`PI11`) handles play/pause, double-click next, and long-press backlight toggle.
- **USB Mass Storage Mode:** While stopped, exposes the microSD card on `CN13` (`USB_OTG_FS`) as a standard USB 2.0 MSC drive and automatically rescans on exit.

### 3. 100 Mbps Ethernet, Web Remote & Dual-Channel Console
- **Self-contained zero-heap IPv4 stack** (`LAN8742A` RMII): ARP / ICMP / UDP / DHCP (Opt 6/42 DNS & NTP) / mDNS (`http://mp3player.local/`) / TCP (5-slot dynamic pool) / HTTP / WebSocket.
- **5-Tab Embedded Web UI** (`13,134 B` gzipped in Flash):
  - **Now:** Transport, seek, volume/mute, EQ, route, screen toggle, playback mode
  - **Library:** Live search/filter/favorites + **SD space bar, drag-and-drop multi-file uploader, single-track delete & auto-rescan**
  - **Stream:** UDP `4010` toggle, Browser WebSocket Cast, HTTP/ICY Web Radio URL & presets
  - **Console:** Incremental browser CLI (`GET/POST /api/console`)
  - **System:** SNTP/manual clock & timezone, Music Alarm, **100M LAN drag-and-drop OTA**, live task stacks & counters
- **Dual-Channel Remote Console:** Raw **TCP `2323`** mirror console (Telnet IAC stripping, anti-zombie takeover, immediate `CLOSE_WAIT` release) alongside the Web Console.

### 4. Unified Three-Source LAN Audio Receiver (Phase 3)
| Source | Protocol / Port | Highlights |
| :--- | :--- | :--- |
| **PC Lossless Network DAC** | UDP `4010` (`SYNA` v1) | `32/44.1/48 kHz` 16-bit LE stereo, 64 KiB zero-extra-SDRAM jitter ring (PLC + ±1-frame drift control), paired with [lan_dac_sender.py](tools/net/lan_dac_sender.py) (`--tone` / `--file` / Windows `--loopback`) |
| **Browser WebSocket Cast** | `ws://mp3player.local/ws/audio` | RFC 6455, zero-install browser decode/resample & TCP `rx_window`-paced PCM streaming |
| **HTTP/ICY Web Radio** | Outbound HTTP/1.0 / `ICY 200` | Shared 5-slot TCP pool & DNS, exact `icy-metaint` `StreamTitle` demux, chunked, 301/302 redirects, 48 kHz WAV streaming, non-fatal rebuffer (`https://` rejected) |

**Arbitration priority:** `LAN OTA / USB MSC > Music Alarm (RINGING) > SD Upload/Delete > Explicit SD / WS / Radio (Last-Writer-Wins) > Auto UDP 4010`.

### 5. Browser SD Card Uploader & Track Management (Phase 4)
- Enables FatFs RW (`_FS_READONLY 0`, `_FS_MINIMIZE 0`) wired directly to existing DMA `sd_diskio_write_blocks()`, **reusing `track_reader.c`'s static `FATFS`/`FIL` (`0 B` extra file buffer)**.
- `POST /api/upload?path=...&rescan=1` streams to `.part` and commits atomically via `f_sync` + `f_close` + `f_rename`; disconnect (incl. abrupt `CLOSE_WAIT` FIN), size mismatch, or disk-full (`507`) unlinks `.part` and releases the exclusive SD lock immediately.
- Slices raw query strings directly from `hc->buf` to support **long UTF-8 CJK filenames** past the `128 B` general query limit; enforces 11-extension whitelist and blocks `..` traversal.
- `POST /api/sd/delete {"index":N}` deletes by library index and rescans; `GET /api/sd` lazily caches free/total MB without interrupting playback.

### 6. SBSFU Secure Boot & 100M LAN OTA
- ST X-CUBE-SBSFU 2.9.0 (`SECBOOT_ECCDSA_WITHOUT_ENCRYPT_SHA256`, `SFU_NO_SWAP`, `--fpu=None`), active app relocated to `VTOR = 0x08040400`.
- External QSPI staging (`0x90800000`) + completion receipt (`0x909FD000`) + dual-sector anti-rollback version floor (`0x909FE000`), strictly isolated from CJK fonts (`0..8 MiB`) and settings (`0x90FFE000`).
- **Measured 100 Mbps LAN OTA: `778,532 B` in `3.12 s` (`249.2 KB/s`)**; tampered or downgraded bundles are automatically rejected without erasing the active slot. See [docs/guides/sbsfu-uart-update.md](docs/guides/sbsfu-uart-update.md).

---

## Live On-Board LVGL Screenshots (480×272 RGB565)

Captured directly from the STM32F746G-Discovery LTDC framebuffer over ST-LINK SWD while playing **水星记 (Guo Ding, FLAC 44.1 kHz)**, showcasing the full local touch UI:

| Ambient · Full-Screen Song Display | Now Playing | Lyrics Curtain (3-Line Synced) |
| :---: | :---: | :---: |
| <img src="docs/images/lvgl-ambient-playing.png" alt="LVGL Full-Screen Song Display (Ambient Playing)" width="290"/> | <img src="docs/images/lvgl-now.png" alt="LVGL Now Playing" width="290"/> | <img src="docs/images/lvgl-lyrics.png" alt="LVGL Lyrics Curtain" width="290"/> |
| **Visualizer (Live Spectrum + VU)** | **Audio & 5-Band EQ** | **Ambient · Standby Clock / Alarm** |
| <img src="docs/images/lvgl-vis.png" alt="LVGL Visualizer Curtain" width="290"/> | <img src="docs/images/lvgl-audio.png" alt="LVGL Audio EQ Curtain" width="290"/> | <img src="docs/images/lvgl-ambient.png" alt="LVGL Ambient Clock" width="290"/> |
| **Library · All Tracks** | **Library · Formats** | **Library · Folders** |
| <img src="docs/images/lvgl-library.png" alt="LVGL Library All" width="290"/> | <img src="docs/images/lvgl-formats.png" alt="LVGL Library Formats" width="290"/> | <img src="docs/images/lvgl-folders.png" alt="LVGL Library Folders" width="290"/> |

| System Stats & Task Stacks |
| :---: |
| <img src="docs/images/lvgl-stats.png" alt="LVGL System Stats" width="360"/> |

<details>
<summary><b>Companion Web UI (Secondary Feature · Click to expand 5-tab screenshots & GIF)</b></summary>

<br/>

When connected to Ethernet, an embedded 5-tab Web UI (`13,134 B` gzipped in Flash) is also available at `http://mp3player.local/` for remote playback, SD card upload, LAN audio streaming, remote console, and 100M LAN OTA:

<div align="center">
<img src="docs/images/webui-tour.gif" alt="SY-RTOS MP3 Player Web UI Tour" width="640"/>
</div>

| Now Playing | Library & SD Uploader |
| :---: | :---: |
| <img src="docs/images/webui-now.png" alt="Web UI Now Playing" width="380"/> | <img src="docs/images/webui-library.png" alt="Web UI Library & SD Upload" width="380"/> |
| **Stream (UDP DAC / WS Cast / Radio)** | **Console (Remote CLI)** |
| <img src="docs/images/webui-stream.png" alt="Web UI Stream" width="380"/> | <img src="docs/images/webui-console.png" alt="Web UI Console" width="380"/> |

| System & OTA (Clock / Alarm / LAN OTA / Stacks) |
| :---: |
| <img src="docs/images/webui-system.png" alt="Web UI System & OTA" width="420"/> |

</details>

---

## Architecture

```mermaid
flowchart LR
    subgraph Storage["Storage & Network"]
        SD["microSD (SDMMC1 DMA)<br/>FAT32 RW / USB MSC"]
        QSPI["QSPI 16 MiB<br/>CJK24 Font · OTA Staging · Journal"]
        ETH["LAN8742A RMII 100M<br/>HTTP · WS · UDP 4010 · TCP 2323"]
    end

    subgraph RTOS["SY-RTOS (STM32F746NG @ 216 MHz, --fpu=None, 0 B Heap)"]
        RDR["player_reader_task (Prio 1)<br/>FatFs / Library Scan / Metadata"]
        AUD["player_audio_task (Prio 0)<br/>MP3/FLAC/M4A/APE/WAV/AIFF<br/>NET_PCM / NET_STREAM"]
        NET["status_report_task (Prio 2)<br/>IPv4 Stack · OTA · SD Upload · UART CLI"]
        UI["player_ui_task (Prio 3)<br/>LVGL · DMA2D · Ambient · Alarm"]
    end

    subgraph Output["Audio & Display"]
        DAC["SAI2 DMA → WM8994<br/>CN10 HP / CN11 Speaker"]
        LCD["LTDC Double FB + FT5336 Touch<br/>480×272 RGB565 (180°)"]
    end

    SD <--> RDR
    SD <-->|"sd_rw lock"| NET
    QSPI <--> UI
    QSPI <-->|"OTA staging"| NET
    ETH <--> NET
    RDR -->|"32 KiB ring"| AUD
    NET -->|"64 KiB .sdram jitter ring"| AUD
    AUD --> DAC
    UI --> LCD
    NET <--> UI
```

---

## Memory & Stack Budget (`v1.5.0-sec3`)

From `iar/Secure/List/SY-RTOS-MP3Player.map` and live `GET /api/stats`:

| Region / Task | Capacity | Used | Free | Notes |
| :--- | ---: | ---: | ---: | :--- |
| Active Flash (`A0 + P1`) | `785,408 B` | `777,505 B` | **`7,903 B`** | `.sfb = 778,532 B` (payload `777,508 B`) |
| Internal RAM (`P3`: DTCM + SRAM1) | `307,200 B` | `304,970 B` | **`2,230 B`** | `2,224 B` contiguous SRAM1 |
| Uncached `.dma` (`P2`, SRAM2) | `16,384 B` | `13,632 B` | **`2,752 B`** | ETH / SD / audio DMA buffers |
| External `.sdram` (`P5`) | `3,407,872 B` | `3,300,124 B` | **`107,748 B`** | Above `>= 102,400 B` gate |
| `status_report_task` stack | `16,384 B` | Static **`7,232 B`** | Live peak `3,448 B` | Exact (no `*?*`, no `Ls017` cycles) |
| `player_audio_task` stack | `16,384 B` | Static **`1,744 B`** | Live peak `1,448 B` | Decode & DMA refill |
| `player_reader_task` / `ui_task` / `msp` | `16K / 16K / 4K` | — | Live peak `1,208 / 6,968 / 680 B` | `ETH_IRQHandler` static `132 B` |

---

## Build, Test & Flash

### 1. Submodules
```powershell
git submodule update --init -- third_party\sy-rtos third_party\stm32cubef7 third_party\lvgl
git -C third_party\stm32cubef7 submodule update --init -- `
  Drivers\STM32F7xx_HAL_Driver Drivers\CMSIS\Device\ST\STM32F7xx `
  Drivers\BSP\STM32746G-Discovery Drivers\BSP\Components\Common `
  Drivers\BSP\Components\wm8994 Drivers\BSP\Components\n25q128a `
  Drivers\BSP\Components\rk043fn48h
```

### 2. Host Tests (MSVC C11 `/W4 /WX`, 71 executables)
```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite All -Configuration Debug
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite All -Configuration Release
```

### 3. IAR EWARM 9.1 Builds (Warnings-as-Errors)
```powershell
# Standalone Debug (dev only — overwrites SBSFU bootloader if flashed)
& "C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\iarbuild.exe" `
  "iar\SY-RTOS-MP3Player.ewp" -make Debug

# Signed Secure OTA Bundle (recommended)
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\sbsfu\build-secure.ps1 `
  -KeyPath .local\sbsfu-keys\dev_ecdsa_p256.pem `
  -AppVersion 1.5.0 -SecurityCounter 3 -InitialFloor 1 `
  -OutputDir iar\Secure\Signed\v1_5_0
```

### 4. LAN OTA, Streaming & Upload Quick Commands
```powershell
# 100M LAN OTA update (or drag .sfb into the Web UI System tab)
curl.exe --noproxy "*" --fail --data-binary "@iar\Secure\Signed\v1_5_0\SY-RTOS-MP3Player_v1.5.0-sec3.sfb" `
  http://mp3player.local/api/ota

# Stream PC audio to UDP 4010 (--tone / --file / Windows --loopback)
python tools\net\lan_dac_sender.py --host mp3player.local --loopback

# Upload a track to SD card and trigger auto-rescan
curl.exe --noproxy "*" --data-binary "@song.mp3" `
  "http://mp3player.local/api/upload?path=/upload/song.mp3&rescan=1"
```

---

## Documentation Index

- [SBSFU Secure Boot, Signing, LAN OTA & Live Hardware Verification](docs/guides/sbsfu-uart-update.md)
- [UI, DMA2D & Artwork Performance Invariants](docs/guides/ui-display-invariants.md)
- [Phase 2 Setup & Troubleshooting Guide](docs/guides/phase-two-player.md)
- [Documentation Index (`guides/` · `debugging/` · `superpowers/`)](docs/README.md) · [Future Proposals](docs/future-proposals.md)
- Design Specs & Plans:
  - [Phase 1: 100M Ethernet / Web Remote / LAN OTA](docs/superpowers/specs/2026-12-21-ethernet-lan-ota-design.md)
  - [Phase 2: Remote Console / LSE RTC / Ambient / Music Alarm](docs/superpowers/specs/2026-12-22-lan-console-rtc-alarm-design.md)
  - [Phase 3: Unified Three-Source LAN Audio Receiver](docs/superpowers/specs/2026-12-23-lan-audio-receiver-design.md)
  - [Phase 4: Browser SD Card Uploader & Track Management](docs/superpowers/specs/2026-12-26-browser-sd-uploader-design.md)

## Licensing

Retain all third-party notices. The Helix MP3 core uses its included RPSL/RCSL terms. Review obligations for all included components (SY-RTOS, STM32CubeF7, LVGL, FatFs, Helix MP3/AAC) before distributing firmware binaries.
