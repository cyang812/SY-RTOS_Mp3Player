# STM32F746G-Discovery SBSFU Signed UART Update Guide

This guide covers building, signing, initial SWD provisioning, UART/Ymodem updating,
protection inspection, and the controlled MPU exercise for the STM32F746G-Discovery
SY-RTOS MP3 Player using genuine ST X-CUBE-SBSFU 2.9.0 (`SECBOOT_ECCDSA_WITHOUT_ENCRYPT_SHA256`,
`SFU_CLEAR_IMAGE`, `SFU_NO_SWAP`, `--fpu=None`).

> **Security scope (learning profile):** Preserves SWD and RDP Level 0, does not start
> IWDG, and never modifies Option Bytes implicitly. It is an educational signed-boot
> profile, not a hardened production root of trust.

## Memory Map

### Internal Flash (`0x08000000..0x080FFFFF`, 1 MiB, 8 single-bank sectors)

| Address | Sectors | Size | Purpose |
| --- | --- | --- | --- |
| `0x08000000..0x0800FFFF` | 0..1 | 64 KiB | Vector table + Secure Engine (`SE_Core.bin` + ECDSA P-256 public key), MPU Region 7 `PRIV_RO` |
| `0x08010000..0x0803FFFF` | 2..4 | 192 KiB | SE Interface + SBSFU bootloader (`SBSFU.bin`), protected from update erases/writes |
| `0x08040000..0x080403FF` | 5 (head) | 1 KiB | Signed active firmware header (`SFU_IMAGE_OFFSET = 1024`), MPU Region 4 `PRIV_RW` |
| `0x08040400..0x080FFFFF` | 5..7 | 767 KiB | Relocated SY-RTOS MP3 Player (`VTOR = 0x08040400`, `Secure` IAR configuration) |

### External QSPI Flash (`0x00000000..0x00FFFFFF`, 16 MiB Micron N25Q128A / MT25QL128)

| QSPI Offset | Size | Purpose |
| --- | --- | --- |
| `0x00000000..0x007FFFFF` | 8 MiB | CJK24 font partition (`cjk24.bin`, 8,115,924 B); never erased by SBSFU |
| `0x00800000..0x008BFFFF` | 768 KiB | Signed `.sfb` candidate download staging (`SLOT_DWL_1`) |
| `0x008C0000..0x008C0FFF` | 4 KiB | Dedicated native no-swap trailer subsector |
| `0x009FD000..0x009FDFFF` | 4 KiB | Durable complete-reception receipt (`sbsfu_receipt`) |
| `0x009FE000..0x009FFFFF` | 2 × 4 KiB | Redundant persistent version-floor journal (`sbsfu_version`) |
| `0x00FFE000..0x00FFFFFF` | 8 KiB | Player settings journal; never erased by SBSFU |

## 1. Prerequisites & Source Import

Import the user's authorized official ST X-CUBE-SBSFU 2.9.0 ZIP into the git-ignored
cache (`third_party\sbsfu\upstream`):

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\sbsfu\import-package.ps1 `
  -ArchivePath "$env:USERPROFILE\Downloads\Compressed\x-cube-sbsfu-v2-9-0.zip"
```

## 2. Generate a Temporary Development Signing Key

Keep private keys outside tracked git files (`.local\sbsfu-keys\` is git-ignored).
ST's sample `ECCKEY1.txt` is explicitly blocked by `build-secure.ps1`:

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\sbsfu\generate-dev-key.ps1
```

## 3. Build & Sign Secure Bundles (Decoupled Semantic Version + Security Counter)

This project decouples the **human-readable semantic application version** (`-AppVersion MAJOR.MINOR.PATCH`,
each segment `0..65535`, embedded inside the signed payload as a 36-byte `AppVersionDescriptor` and surfaced in
the `[boot]` banner, UART `version` command, boot splash, and LVGL `Stats` view) from ST SBSFU's native
monotonic **anti-downgrade Security Counter** (`-SecurityCounter` / `-Version`, `uint16_t` `1..65535` stored in
`SE_FwRawHeaderTypeDef.FwVersion` and the QSPI durable floor).

- Bump `-AppVersion` on every release (e.g. `1.0.0 -> 1.0.1 -> 1.1.0 -> 2.0.0`).
- Bump `-SecurityCounter` whenever downgrade to older builds must be blocked permanently; compatible patch
  releases (e.g. `1.1.0` and `1.1.1`) may share the same `-SecurityCounter`.

```powershell
# Initial v1.0.0 provisioning bundle (security counter = 1, floor = 1)
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\sbsfu\build-secure.ps1 `
  -KeyPath .local\sbsfu-keys\dev_ecdsa_p256.pem -AppVersion 1.0.0 -SecurityCounter 1 -InitialFloor 1 -OutputDir iar\Secure\Signed\v1

# Signed v1.1.0 UART update candidate advancing security counter to 2
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\sbsfu\build-secure.ps1 `
  -KeyPath .local\sbsfu-keys\dev_ecdsa_p256.pem -AppVersion 1.1.0 -SecurityCounter 2 -InitialFloor 1 -OutputDir iar\Secure\Signed\v2

# Optional same-security-counter patch release (1.1.1 still at security counter 2)
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\sbsfu\build-secure.ps1 `
  -KeyPath .local\sbsfu-keys\dev_ecdsa_p256.pem -AppVersion 1.1.1 -SecurityCounter 2 -InitialFloor 1 -OutputDir iar\Secure\Signed\v1_1_1
```

Each run writes git-ignored `iar\sbsfu\generated\app_version_gen.h`, compiles `SECoreBin`, `SBSFU`, and
`SY-RTOS-MP3Player (Secure)` with `--fpu=None` and warnings-as-errors, verifies linker maps (including `.sdram`
headroom `>= 100 KiB` and `.dma` placement), signs `.sfb` via official `prepareimage.py`, builds the merged SWD
image + 40-byte floor record, runs independent ECDSA-P256 + SHA-256 + vector + embedded `AppVersionDescriptor`
verification, and writes a non-secret `manifest.json` (`appVersion` + `securityCounter`).

## 4. Initial SWD Provisioning (Only After Explicit User Authorization)

Preview first without touching the board:

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\sbsfu\provision-secure.ps1 `
  -BundleDir iar\Secure\Signed\v1 -ConfirmProvision -WhatIf
```

When explicitly authorized, run without `-WhatIf`:
- Performs read-only Option Byte preflight requiring `RDP = 0xAA` (Level 0) and `IWDG_SW = 1`.
- Programs `SBSFU_SY-RTOS-MP3Player_v1.bin` at `0x08000000` with verify.
- Erases ONLY QSPI metadata subsectors `0x909FD000..0x909FFFFF` (preserving fonts and settings)
  and programs `sbsfu_floor_v1.bin` at `0x909FE000` with verify and reset.

Standalone `.vscode\flash.ps1` fails closed by default (`STANDALONE_CONVERSION_REQUIRED`)
so an installed bootloader cannot be overwritten accidentally.

## 5. UART / Ymodem Update & Recovery

1. Release COM5 from SerialBot MCP (`serialbot-session-release`) or close any other terminal holding the port.
2. Open Tera Term (or ExtraPuTTY) on the ST-LINK Virtual COM Port at **115200 8N1, no flow control**.
3. Hold the board's blue User button (`B1`, `PI11`) and press Reset (`B2`) to enter SBSFU recovery/update mode.
4. Observe the `[SBSFU]` banner showing the learning profile, Option Bytes read-back, MPU map, and durable `floor=<N>`.
5. While waiting before a transfer:
   - Send **File -> Transfer -> YMODEM -> Send...** and pick `SY-RTOS-MP3Player_v1.1.0-sec2.sfb` (1 KiB packets).
   - Or press **`i`** to print live RDP / WRP / USER / MPU / floor inspection.
   - Or press **`m`** to run the controlled, reset-recoverable **MPU fault exercise** (unprivileged read of `SE_RAM 0x20010000` -> `MemManage_Handler` -> clean system reset).
   - Or press **`a`** to abort waiting, or press Reset to boot the verified active application.
6. After upload completes, SBSFU reboots, authenticates the full candidate, commits the durable version floor before erasing internal flash, installs into `0x08040000..0x080FFFFF`, verifies the installed image, completes the floor, cleans up QSPI staging, and hands off cleanly to the SY-RTOS player at `0x08040400`.
7. Attempt to upload `SY-RTOS-MP3Player_v1.0.0-sec1.sfb` afterward to confirm downgrade rejection (`version reject`) before active-slot erase.
8. Reopen SerialBot (`serialbot-session-reopen`) once the Ymodem terminal is closed to observe normal `[mp3]`, `[fault]`, `[ui]`, and `[stack]` telemetry.

### 5.1 100 Mbps LAN OTA Update & Web Remote (`v1.2.0+`, Zero Bootloader Changes)

Starting with `v1.2.0-sec3`, the player activates the onboard **10/100 Mbps RMII Ethernet (`LAN8742A`, `CN9`)** with DHCP (automatic `169.254.x.y` fallback), **mDNS (`http://mp3player.local/`)**, a self-contained Web Remote/Diagnostics dashboard, and streaming **SBSFU LAN OTA**:

1. Connect an Ethernet cable from `CN9` to your LAN router/switch. Check the assigned IP on the `Stats` screen or via UART command `net`.
2. Open `http://mp3player.local/` (or `http://<board-ip>/`) in a browser to control playback/EQ/volume/library, inspect live telemetry, or drag-and-drop a signed `.sfb` on the **System & OTA** tab — or upload directly from the command line:
   ```powershell
   curl.exe --fail --show-error --data-binary "@iar\Secure\Signed\v1_2_1\SY-RTOS-MP3Player_v1.2.1-sec3.sfb" http://mp3player.local/api/ota
   ```
3. Before touching QSPI, `net_ota` validates the 320-byte `SFU1` header, exact `Content-Length == FwSize + 1024`, and vector table (`400 Bad Request` on invalid files; `409 Conflict` while USB MSC is active).
4. Once validated, the player stops playback, switches the LCD to the Flash-font-only `ota_view` (quiescing QSPI XIP font reads and disabling touch input), erases `sbsfu_receipt`, streams the `.sfb` into `SLOT_DWL_1` (`0x00800000..0x008BFFFF`), ensures all remaining bytes through `0x008C0FFF` (trailer included) are `0xFF` for SBSFU `VerifySlot()`, commits the 80-byte receipt (`0x009FD000`), returns `HTTP 200 OK`, and triggers `NVIC_SystemReset()` after a 350 ms flush grace period.
5. On reboot, the unmodified SBSFU bootloader authenticates the ECDSA-P256 signature and SHA-256 hash inside `SECoreBin`, enforces the durable QSPI anti-downgrade floor (`0x009FE000..0x009FFFFF`, which remains strictly unreachable from application QSPI APIs), installs the verified image, and boots it automatically. If a tampered or downgraded `.sfb` is uploaded, SBSFU rejects it cleanly, clears the receipt, and boots back into the untouched active firmware.

## 6. Daily Development Workflow (Multi-Project Structure, Separate Flashing & Signing)

### Project & Build Configuration Map

There are **3 IAR projects** (4 build configurations total):

| IAR Project | Config | Link Address | Output | Purpose |
| --- | --- | --- | --- | --- |
| `iar\sbsfu\SECoreBin.ewp` | `Debug` | `0x08000000..0x0800FFFF` | `SE_Core.bin` | Isolated Secure Engine + ECDSA P-256 public key (`iar\sbsfu\generated\se_key.s`) |
| `iar\sbsfu\SBSFU.ewp` | `Debug` | `0x08000000..0x0803FFFF` | `SBSFU.bin` | Bootloader (automatically embeds `SE_Core.bin`) |
| `iar\SY-RTOS-MP3Player.ewp` | `Debug` | `0x08000000` | `SY-RTOS-MP3Player.out` | **Standalone App** (no bootloader, no signing; fastest day-to-day app debug) |
| `iar\SY-RTOS-MP3Player.ewp` | `Secure` | `0x08040400` | `SY-RTOS-MP3Player.bin` -> `.sfb` | **Relocated Secure App** (runs under SBSFU; must be signed with 1 KiB header at `0x08040000`) |

### Decision Matrix: What to Build & How to Flash

| What you are working on | Build command | Flash method (separate vs full) |
| --- | --- | --- |
| **Fast App iteration (UI / audio / RTOS, no bootloader needed)** | `.vscode\flash.ps1 -AllowStandaloneConversion` (or IAR `Debug`) | Flashes standalone App at `0x08000000`. Overwrites SBSFU until you run `provision-secure.ps1` again; QSPI fonts & settings are untouched. |
| **App update WITH bootloader kept (OTA path — recommended)** | `tools\sbsfu\build-secure.ps1 -KeyPath <pem> -AppVersion X.Y.Z -SecurityCounter N -OutputDir <dir>` | **LAN OTA (`v1.2.0+`):** drag `.sfb` in `http://mp3player.local/` or `curl --data-binary @<file>.sfb http://<ip>/api/ota` (auto-reboots into SBSFU). **UART recovery/initial OTA:** hold `B1 + Reset`, Ymodem-1K send `SY-RTOS-MP3Player_vX.Y.Z-secN.sfb`. Zero SWD required. |
| **App-only SWD flash WITH bootloader kept (same key, `N >= floor`)** | Same `build-secure.ps1` as above | Flash **only the signed `.sfb`** to `0x08040000` (sectors 5..7). Bootloader (`0x08000000..0x0803FFFF`) and QSPI stay untouched. Never flash raw unsigned `.bin` to `0x08040400`. |
| **Bootloader-only edit (`boot/sbsfu/*` or `boot/se_core/*`, same key)** | `build-secure.ps1` (or `SECoreBin` -> `SBSFU` in order) | Flash **only `iar\sbsfu\Debug\Exe\SBSFU.bin`** to `0x08000000` (sectors 0..4). Existing signed App in sectors 5..7 and QSPI stay untouched. |
| **Rotate signing key, reset QSPI floor, or convert standalone -> SBSFU** | `build-secure.ps1` with the new key / initial floor | Run `tools\sbsfu\provision-secure.ps1 -BundleDir <dir> -ConfirmProvision` (re-flashes `SBSFU + App` + QSPI floor together). |

#### Separate SWD Flash Commands (Bootloader-only / Signed-App-only)

```powershell
$cli = 'C:\Program Files\STMicroelectronics\STM32Cube\STM32CubeProgrammer\bin\STM32_Programmer_CLI.exe'

# 1) Flash ONLY signed App (.sfb) to Active Slot 0x08040000 (keeps existing Bootloader & QSPI; requires same key and secN >= QSPI floor)
& $cli -c port=SWD mode=UR -w iar\Secure\Signed\v2\SY-RTOS-MP3Player_v1.1.0-sec2.sfb 0x08040000 -v -rst

# 2) Flash ONLY Bootloader (SBSFU.bin, embeds SE_Core.bin) to 0x08000000 (keeps existing signed App in sectors 5..7 & QSPI; requires same key)
& $cli -c port=SWD mode=UR -w iar\sbsfu\Debug\Exe\SBSFU.bin 0x08000000 -v -rst
```

> **Note on SWD App-only flashing:** Writing `.sfb` directly to `0x08040000` via SWD skips SBSFU's installer, so the QSPI durable version floor is **not** incremented. Use UART/Ymodem to exercise floor advancement, or `provision-secure.ps1` to set a specific starting floor.

### How Signing (`sign`) Is Configured

You never edit keys, headers, or version macros manually — `tools\sbsfu\build-secure.ps1` wires everything end-to-end:

1. **Private key location (`-KeyPath`):**
   - Generate once with `tools\sbsfu\generate-dev-key.ps1` -> creates `.local\sbsfu-keys\dev_ecdsa_p256.pem` (git-ignored).
   - You may store your `.pem` anywhere **outside** tracked git files (e.g., `C:\keys\mp3_dev_p256.pem`) and pass `-KeyPath <path>`.
   - `build-secure.ps1` blocks ST's sample `ECCKEY1.txt` and refuses any private key tracked by Git.
2. **Automatic build & sign pipeline inside `build-secure.ps1`:**
   - Extracts **only the public key** from `-KeyPath` into git-ignored `iar\sbsfu\generated\se_key.s` -> compiled into `SECoreBin` -> linked into `SBSFU.bin`.
   - Writes git-ignored `iar\sbsfu\generated\app_version_gen.h` from `-AppVersion` and `-SecurityCounter` -> compiled into `SY-RTOS-MP3Player (Secure)`.
   - Signs `SY-RTOS-MP3Player.bin` with your private key via ST's `prepareimage.py` -> outputs `.sfb` (1 KiB signed header + payload) and `SBSFU_SY-RTOS-MP3Player_*.bin` (merged SWD provisioning image).
   - Independently verifies signature, SHA-256, vector table, map invariants, and embedded `AppVersionDescriptor` via `tools\sbsfu\verify-image.py`.
3. **Rule of thumb for version flags:**
   - `-AppVersion`: semantic `MAJOR.MINOR.PATCH` (bump every build/release, e.g. `1.1.0 -> 1.1.1 -> 1.2.0`).
   - `-SecurityCounter` (alias `-Version`): monotonic `1..65535` anti-downgrade counter. Keep the same value for compatible hotfix patches; increment by `+1` whenever older builds must be permanently blocked.
   - `-InitialFloor`: used only by initial SWD `provision-secure.ps1`; ignored during UART `.sfb` upgrades (the board enforces its own QSPI floor).
   - **Changing signing keys:** Because the public key is baked into `SECoreBin` inside `SBSFU.bin`, switching to a different `.pem` key requires re-provisioning Bootloader + App together via `provision-secure.ps1`.

## 7. Verification Status

- **Verified on host & IAR:** All C host suites (`Storage`, `Decoder`, `Dma`, `Player`, `Diagnostics`, `Evidence`, `Ui`, `Net`, `Boot` — 71 executables in Debug and Release, including `net-upload`, `net-pcm-ring`, `net-audio`, `net-dns`, `net-ws`, `net-radio`, `net-core`, `net-dhcp-mdns`, `net-sntp`, `net-tcp`, `net-console`, `net-http`, `net-ota` linked against real `boot/sbsfu_receipt.c`, `eth-net`, `net-service`, `rtc-clock`, `alarm-clock`, `sbsfu-handoff`, `sbsfu-flash-int`, and 8,280 byte-granular simulated power-cut boundaries), PowerShell guard/import/tooling negative-image suites (`sbsfu_tooling_test.ps1`, including 4-byte payload alignment enforcement), Node font/Web UI JS checks, Python sender syntax & protocol checks, and IAR EWARM 9.1 builds (`Debug`, `Secure`, `SECoreBin`, `SBSFU`) with 0 errors and 0 warnings (`v1.5.0-sec3` signed bundle verified via `verify-image.py`: `payload=777,508 B`, `.sfb=778,532 B`, Active Flash free `7,903 B`, SRAM1 free `2,224 B` / internal `P3` free `2,230 B`, `.dma` free `2,752 B`, `.sdram` free `107,748 B >= 102,400 B`, `status_report_task` exact static stack `7,232 B`, `player_audio_task` `1,744 B`, `ETH_IRQHandler` `132 B`).
- **Verified on STM32F746G-Discovery hardware:**
  - Guarded SWD initial provisioning (`provision-secure.ps1` `v1`, `RDP=0xaa` Level 0, `IWDG=SW`, zero option-byte changes, QSPI fonts & persisted settings intact).
  - Full SBSFU secure boot chain (`SE_Init`, MPU isolation, QSPI durable version floor, ECDSA-P256 + SHA-256 verification and double-check) and reset-like privileged handoff to the relocated SY-RTOS MP3 player (`VTOR=0x08040400`, 216 MHz PLL, `qspi=0`, 287 SD tracks, live FLAC playback, DMA2D/VSYNC UI, zero UART faults).
  - Live UART Ymodem-1K signed upgrade (`v1 -> v2`, and `v1.0.0-sec1 -> v1.2.0-sec3`) through external QSPI staging (`0x90800000`), complete-reception receipt, durable version floor commit, internal active-slot installation, post-install verification, and automatic launch.
  - Live 100 Mbps RMII Ethernet (`LAN8742A`, `CN9`), DHCP (`192.168.31.208`, `BOUND`, `100M`), mDNS (`ping mp3player.local`, 0% loss, 2 ms avg), gzip Web UI (`http://mp3player.local/`, Phase 1 6,874 B -> Phase 2 9,550 B / 9,728 B), REST remote control (`pause`/`resume`/`volume`/`eq`/`stop`/`play` from `STOPPED`/`seek`), and 30-request HTTP coexistence during 1,220 kbps FLAC playback (`underrun=0`, `decErr=0`, `sdErr=0`, `ethErr=0`; Phase 1 6.83 h continuous soak `rx=473,408`, `ethErr=0`).
  - Live **100 Mbps LAN OTA signed upgrades (`v1.2.0-sec3 -> v1.2.1-sec3 -> v1.3.0-sec3`)** with zero bootloader changes: `POST /api/ota` (`722,180 B` for `v1.3.0-sec3`) staged into QSPI + readback verified + tail swept + receipt committed in **3.17 s (~222.4 KB/s)** (`HTTP 200 REBOOT_PENDING`), followed by automatic reboot, unmodified SBSFU ECDSA-P256 + SHA-256 verification and installation, and re-bind on LAN running `fw=1.3.0 sec=3` with CJK fonts, 287-track library, favorites, and legacy Phase 1 `PersistRecord` settings (`vol=52`, `mode=shuffle`, `route=hp`, `eq=flat`) transparently preserved alongside Phase 2 clock/alarm defaults (`tz=+480`, alarm off `07:30 daily fav vol=55`).
  - Live negative LAN OTA security tests: malformed 4,096 B binary -> `HTTP 400 bad sfu magic` (no reboot), unaligned 4,097 B binary -> `HTTP 400 firmware size unaligned` (no reboot), genuine signed downgrade `v1.0.0-sec1.sfb` (`sec=1 < floor=3`) -> staged & rebooted -> rejected by SBSFU anti-rollback without touching active slot, returning to `v1.2.1 (s3)` in ~5 s, and 1-bit payload-tampered `v1.2.1-sec3.sfb` -> staged & rebooted -> rejected by SBSFU SHA-256 verification without touching active slot, returning to `v1.2.1 (s3)` in ~7 s with clean post-recovery FLAC playback.
  - Live **Phase 2 LAN Remote Console** (`v1.3.0-sec3`): raw TCP port `2323` (`[netcon] connected (mp3player)` greeting + mirror ring replay + live telemetry, `conClients=1`), Telnet IAC-prefixed command stripping (`version`, `time`, `alarm`, `status`), anti-zombie second-socket takeover evicting the stale client immediately, clean peer `FIN` / `CLOSE_WAIT` slot release (`conClients=0` within 150 ms), and Web Console `GET/POST /api/console` incremental cursor polling (`dropped=0`).
  - Live **Phase 2 Hardware LSE RTC, SNTP Auto-Time & Ambient Bedside Clock** (`v1.3.0-sec3`): onboard `32.768 kHz` LSE crystal (`rtc=LSE`) + automatic SNTP/DNS sync (`src=SNTP`, `sntp=SYNCED` via `203.107.6.88`, exact `UTC+8` wall clock), manual hold (`time set` -> `src=MANUAL`) and explicit `time sync` recovery, **warm-reboot `RTC->BKP0R`/`BKP1R` survival across live SBSFU LAN OTA** (`2026-12-23 19:10:00 -> 19:10:20`, `src=MANUAL`, `rtc=LSE`, `sntp=IDLE` immediately at `uptimeMs=3009`), and Ambient standby bedside 7-segment clock (`ui screen ambient` + `stop`).
  - Live **Phase 2 Persisted Fade-In Music Alarm** (`v1.3.0-sec3`): natural LSE RTC minute-tick trigger (`repeat=once` auto-disabled), smooth 15-second linear volume fade (`10 -> 55` and `10 -> 20`), `Snooze` (`SNOOZED` / `PAUSED`), `+301 s` Snooze re-ring with fresh fade-in, `Dismiss` (`IDLE` / `STOPPED` / pre-alarm `vol=52` restored), and remote Web UI `POST /api/control {"cmd":"stop"}` auto-dismissing a ringing alarm and restoring `vol=52` (`underrun=0`, `decErr=0`, `sdErr=0`, `ethErr=0`; live stacks `audio=1,424/16,384 B`, `reader=1,872/16,384 B`, `status=3,408/16,384 B`, `ui=8,512/16,384 B`, `msp=680/4,096 B`).
  - Live **Phase 3 Unified LAN Audio Receiver** (`v1.3.0-sec3 -> v1.4.0-sec3`, deployed via 100 Mbps LAN OTA in `3.66 s` / `207.7 KB/s` for `760,116 B`, online in `10 s`, zero bootloader changes, 5-tab Web UI `12,249 B / 12,288 B` gzip, `mp3player.local` mDNS OK):
    - **UDP `4010` (`SYNA` v1) Lossless PCM Network DAC (`tools/net/lan_dac_sender.py`):** 12-second cold-boot 48 kHz stereo PCM test (`1,637` packets) across multiple 1 s UART telemetry cycles (verifying `<= 96 B` anti-stall UART slicing & cold-boot `audio_out_init`-before-latch ordering): `mode=UDP`, `fillPct=9%..13%`, `lost=0`, `underrun=0`, `drift=0`, `ethErr=0`, clean `STOP` -> `IDLE`, and `POST /api/stream {"enabled":false}` -> `SYNR state=REJECTED` (sender exit `1`, zero PCM sent).
    - **Browser WebSocket Direct Cast (`ws://192.168.31.208/ws/audio`, RFC 6455):** `HTTP/1.1 101 Switching Protocols` + exact SHA-1/Base64 `Sec-WebSocket-Accept`, 8 s 48 kHz stereo masked PCM including unaligned `3 B + 5 B + 1400 B` continuation frames (`rem[4]` carry), mid-stream `PING -> PONG`, UDP `4010` `SYNA PING` rejected (`SYNR state=2`) while WS active, `fillPct=51%..59%`, `underrun=0`, `ethErr=0`, clean `{"cmd":"stop"}` -> `IDLE`, plus abrupt peer TCP `FIN` (`CLOSE_WAIT`) immediately released to `IDLE` within `350 ms`.
    - **Outbound HTTP/ICY Web Radio & Uncompressed LAN WAV (`net_radio` sharing the 5-slot `NetTcp` pool with Clark's RFC 1122 SWS & `3 × MSS` = `4,380 B` window):** `https://` rejected (`HTTP 400 https unsupported`); local HTTP/ICY 128 kbps MP3 (`icy-metaint: 8192`, `Phase3 Local FM` / `StreamTitle='Phase 3 Live Radio';`) -> `mode=RADIO`, `radioState=STREAMING`, `PAUSE` rejected (`HTTP 400`), `underrun=0`, `decErr=0`, `ethErr=0`; uncompressed 48 kHz stereo HTTP WAV (`192 KB/s`) -> `mode=RADIO`, `rate=48000`, `STREAMING`, `underrun=0`, `decErr=0`, `ethErr=0`.
    - **CLI, Source Arbitration & SD Bookmark Preservation:** TCP `2323` `version` (`fw=1.4.0 sec=3`), `netaudio`, `radio stop`; live LSE RTC Music Alarm preempted active UDP `4010` cleanly (`alarmState=RINGING`, `netAudio=IDLE`), rejected `radio_play` with `HTTP 409 alarm ringing`, dismissed cleanly restoring SNTP time (`rtc=LSE`, `sntp=SYNCED`), `vol=55`, `STOPPED`, and untouched SD resume track (`01 愛情有什麼道理 (Live).m4a`); cumulative post-suite `/api/stats`: `underrun=0`, `decErr=0`, `sdErr=0`, `ethErr=0`; live stack high-water marks `audio=1,448/16,384 B`, `reader=1,848/16,384 B`, `status=4,072/16,384 B`, `ui=6,968/16,384 B`, `msp=680/4,096 B`.
  - Live **Phase 4 Browser SD Card Uploader & Basic Track Management** (`v1.4.0-sec3 -> v1.5.0-sec3`, deployed via 100 Mbps LAN OTA in `3.12 s` / `249.2 KB/s` for `778,532 B`, online in `10 s`, zero bootloader/submodule edits, 5-tab Web UI `13,134 B / 14,336 B` gzip):
    - **SD Space & Negative Validation:** `GET /api/sd` reported `mounted=true`, `freeMb=2924`, `totalMb=7535`, `state="IDLE"`; `/../bad.mp3`, `/bad.exe`, and empty file all rejected with `HTTP 400`.
    - **Abrupt Disconnect Cleanup (`CLOSE_WAIT`):** Abrupt TCP `FIN` mid-upload after `1,024 / 20,000 B` immediately closed `CLOSE_WAIT`, unlinked `.part`, released the SD lock, and returned `state="IDLE"` in `< 800 ms`.
    - **Streaming Upload, CJK Long Filename & Live Playback:** ASCII `/upload/phase4_test.mp3&rescan=1` (`66,720 B`, `1.67 s` / `39.1 KB/s`) -> `HTTP 200`, auto-rescan `287 -> 288`; long UTF-8 CJK `/upload/测试上传_第四阶段_长中文文件名验证.mp3&rescan=1` (`176 B` raw query `> 128 B`, `66,720 B`, `1.49 s` / `43.6 KB/s`) -> `HTTP 200`, auto-rescan `288 -> 289`. Both tracks played live (`state=PLAYING`, `sr=44100`, `underrun=0`, `decErr=0`, `sdErr=0`, `ethErr=0`).
    - **Single-Track Delete & CLI:** `POST /api/sd/delete` removed CJK (`289 -> 288`) and ASCII (`288 -> 287`), restoring the exact original 287-track library; TCP `2323` `sd` reported `mounted=1 free=2924MB total=7535MB state=DONE rx=66720 total=66720`. Final `/api/stats`: `underrun=0`, `decErr=0`, `sdErr=0`, `ethErr=0`, `rtc=LSE`, `sntp=SYNCED`; live stack high-water marks `audio=1,448/16,384 B`, `reader=1,208/16,384 B`, `status=3,448/16,384 B`, `ui=6,968/16,384 B`, `msp=680/4,096 B`.
- **Optional manual exercises:**
  - Physical Ethernet cable unplug/replug hot-plug recovery check, physical mid-install power unplug test (host-verified across 8,280 byte boundaries), and interactive `'i'` / `'m'` UART demonstrations.

## 8. Flash Layout (Internal & External)

> **Key placement note:** The **ECDSA P-256 verification public key** lives in **Internal Flash** inside
> `SE_Core.bin` (`0x08000600..0x080006FF`, protected by MPU Region 7 `PRIV_RO`) — **not** in External QSPI.
> The **signing private key** never leaves the host (`.local\sbsfu-keys\dev_ecdsa_p256.pem`). External QSPI holds
> only fonts, Ymodem staging, durable SBSFU update metadata (receipt + anti-downgrade floor), and player settings.

### Internal & External Flash Partition Map (Low Address -> High Address)

```mermaid
flowchart TB
    subgraph INT["Internal Flash — 1 MiB (0x08000000..0x080FFFFF · 8 Sectors)"]
        INT_SE["0 .. 64 KiB · Sectors 0..1 (64 KiB)<br/>0x08000000..0x0800FFFF<br/>INTVECT + SE_Core.bin (CallGate, mbedTLS)<br/>ECDSA-P256 Public Key @ 0x08000600<br/>MPU R7 PRIV_RO · Never erased by OTA"]
        INT_SB["64 .. 256 KiB · Sectors 2..4 (192 KiB)<br/>0x08010000..0x0803FFFF<br/>SE_IF + SBSFU.bin Bootloader<br/>FSM, Ymodem, QSPI Staging, Floor Check<br/>MPU R3 FLASHEXE · Never erased by OTA"]
        INT_HDR["256 .. 257 KiB · Sector 5 Head (1 KiB)<br/>0x08040000..0x080403FF<br/>Signed Header: SFU1, Security Counter,<br/>SHA-256 FwTag, 64 B ECDSA Signature<br/>MPU R4 PRIV_RW · Non-Cacheable"]
        INT_APP["257 .. 1024 KiB · Sectors 5..7 (767 KiB)<br/>0x08040400..0x080FFFFF (VTOR = 0x08040400)<br/>SY-RTOS MP3 Player (Secure App, ~629 KiB)<br/>Signed 36 B SemVer (MAJOR.MINOR.PATCH)<br/>MPU R2 Non-Cacheable · Updated via OTA"]
        INT_SE ~~~ INT_SB ~~~ INT_HDR ~~~ INT_APP
    end

    subgraph EXT["External QSPI Flash — 16 MiB (0x00000000..0x00FFFFFF / CPU 0x90000000+)"]
        EXT_FONT["0 .. 8 MiB (8,192 KiB)<br/>0x00000000..0x007FFFFF<br/>CJK24 Font Pack (cjk24.bin, ~7.74 MiB)<br/>App XIP Read-Only · Untouched by SBSFU"]
        EXT_DWL["8 MiB .. 8 MiB + 768 KiB (768 KiB)<br/>0x00800000..0x008BFFFF (0x90800000)<br/>SLOT_DWL_1: Ymodem-1K .sfb Staging<br/>1 KiB Signed Header + App Payload"]
        EXT_TRL["+768 .. +772 KiB (4 KiB)<br/>0x008C0000..0x008C0FFF<br/>Native SFU_NO_SWAP Trailer (672 B)<br/>Power-Cut Install Resume State"]
        EXT_GAP1["Reserved / Unused (~1.23 MiB)<br/>0x008C1000..0x009FCFFF"]
        EXT_RCPT["~9.99 MiB (4 KiB)<br/>0x009FD000..0x009FDFFF<br/>Complete-Reception Receipt (sbsfu_receipt)<br/>80 B Durable Full-Upload Marker"]
        EXT_FLR["~9.99 .. 10 MiB (8 KiB = 2 x 4 KiB)<br/>0x009FE000..0x009FFFFF<br/>Persistent Version Floor (sbsfu_version)<br/>2-Sector Anti-Downgrade Security Counter"]
        EXT_GAP2["Reserved / Free (~5.99 MiB)<br/>0x00A00000..0x00FFDFFF"]
        EXT_SET["16 MiB - 8 KiB .. 16 MiB (8 KiB)<br/>0x00FFE000..0x00FFFFFF<br/>Player Settings Journal (persist_store)<br/>Volume / EQ / Favorites · Untouched by SBSFU"]
        EXT_FONT ~~~ EXT_DWL ~~~ EXT_TRL ~~~ EXT_GAP1 ~~~ EXT_RCPT ~~~ EXT_FLR ~~~ EXT_GAP2 ~~~ EXT_SET
    end

    classDef seStyle fill:#fde2e4,stroke:#c1121f,stroke-width:2px,color:#111827
    classDef sbStyle fill:#ffedd5,stroke:#c2410c,stroke-width:2px,color:#111827
    classDef appStyle fill:#dcfce7,stroke:#15803d,stroke-width:2px,color:#111827
    classDef otaStyle fill:#dbeafe,stroke:#1d4ed8,stroke-width:2px,color:#111827
    classDef dataStyle fill:#ede9fe,stroke:#6d28d9,stroke-width:2px,color:#111827
    classDef gapStyle fill:#f3f4f6,stroke:#9ca3af,stroke-dasharray:5 5,color:#4b5563

    class INT_SE seStyle
    class INT_SB sbStyle
    class INT_HDR,INT_APP appStyle
    class EXT_DWL,EXT_TRL,EXT_RCPT,EXT_FLR otaStyle
    class EXT_FONT,EXT_SET dataStyle
    class EXT_GAP1,EXT_GAP2 gapStyle
```

### Trust Anchor & No-Swap OTA Update Flow

```mermaid
flowchart LR
    HOST["Host PC (Offline)<br/>Private Key (.pem)<br/>build-secure.ps1 -> .sfb"]
    DWL["External QSPI<br/>SLOT_DWL_1 (0x90800000)<br/>+ Receipt (0x909FD000)"]
    SE["Internal SE_Core<br/>ECDSA Public Key (0x08000600)<br/>Verify Signature + SHA-256"]
    FLR["External QSPI Floor<br/>sbsfu_version (0x909FE000)<br/>Check & Commit Counter"]
    ACT["Internal Active Slot<br/>Header (0x08040000)<br/>+ App (0x08040400)"]

    HOST -- "UART Ymodem-1K or 100M LAN HTTP POST /api/ota" --> DWL
    DWL -- "Reboot & Authenticate" --> SE
    SE -- "Valid Signature + SHA-256" --> FLR
    FLR -- "Counter >= Floor · Commit BEFORE Erase" --> ACT

    classDef hostStyle fill:#f3f4f6,stroke:#374151,stroke-width:2px,color:#111827
    classDef otaStyle fill:#dbeafe,stroke:#1d4ed8,stroke-width:2px,color:#111827
    classDef seStyle fill:#fde2e4,stroke:#c1121f,stroke-width:2px,color:#111827
    classDef appStyle fill:#dcfce7,stroke:#15803d,stroke-width:2px,color:#111827

    class HOST hostStyle
    class DWL,FLR otaStyle
    class SE seStyle
    class ACT appStyle
```

### Quick Boundary Reference

| Flash | Region | Offset / Range | Address | Size | Owner / Mutability |
| --- | --- | --- | --- | --- | --- |
| **Internal** | `SE_Core.bin` + **ECDSA Public Key** | `0 .. 64 KiB` (Sec 0..1) | `0x08000000..0x0800FFFF` | 64 KiB | SE isolated (`PRIV_RO`), key @ `0x08000600` |
| **Internal** | `SE_IF` + `SBSFU.bin` | `64 .. 256 KiB` (Sec 2..4) | `0x08010000..0x0803FFFF` | 192 KiB | Bootloader, write-protected during OTA |
| **Internal** | Active Signed Header (`SFU1`) | `256 .. 257 KiB` (Sec 5) | `0x08040000..0x080403FF` | 1 KiB | Authenticated header (`PRIV_RW`, Non-Cacheable) |
| **Internal** | Relocated Player App (`Secure`) | `257 .. 1024 KiB` (Sec 5..7) | `0x08040400..0x080FFFFF` | 767 KiB | Active firmware (`VTOR = 0x08040400`, SemVer inside) |
| **External QSPI** | CJK24 Font Pack (`cjk24.bin`) | `0 .. 8 MiB` | `0x90000000..0x907FFFFF` | 8 MiB | Player read-only XIP; **never touched by SBSFU** |
| **External QSPI** | Download Staging (`SLOT_DWL_1`) | `8 MiB .. 8 MiB + 768 KiB` | `0x90800000..0x908BFFFF` | 768 KiB | SBSFU Ymodem incoming `.sfb` buffer |
| **External QSPI** | No-Swap Trailer | `+768 .. +772 KiB` | `0x908C0000..0x908C0FFF` | 4 KiB | SBSFU power-cut resume state (672 B) |
| **External QSPI** | Complete-Reception Receipt | `~9.99 MiB` | `0x909FD000..0x909FDFFF` | 4 KiB | SBSFU full-upload receipt (80 B) |
| **External QSPI** | Persistent Version Floor | `~9.99 .. 10 MiB` | `0x909FE000..0x909FFFFF` | 8 KiB | SBSFU 2-sector anti-downgrade counter |
| **External QSPI** | Player Settings Journal | `16 MiB - 8 KiB .. 16 MiB` | `0x90FFE000..0x90FFFFFF` | 8 KiB | Player `persist_store`; **never touched by SBSFU** |
