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
   - Send **File -> Transfer -> YMODEM -> Send...** and pick `SY-RTOS-MP3Player_v2.sfb` (1 KiB packets).
   - Or press **`i`** to print live RDP / WRP / USER / MPU / floor inspection.
   - Or press **`m`** to run the controlled, reset-recoverable **MPU fault exercise** (unprivileged read of `SE_RAM 0x20010000` -> `MemManage_Handler` -> clean system reset).
   - Or press **`a`** to abort waiting, or press Reset to boot the verified active application.
6. After upload completes, SBSFU reboots, authenticates the full candidate, commits the durable version floor before erasing internal flash, installs into `0x08040000..0x080FFFFF`, verifies the installed image, completes the floor, cleans up QSPI staging, and hands off cleanly to the SY-RTOS player at `0x08040400`.
7. Attempt to upload `SY-RTOS-MP3Player_v1.sfb` afterward to confirm downgrade rejection (`version reject`) before active-slot erase.
8. Reopen SerialBot (`serialbot-session-reopen`) once the Ymodem terminal is closed to observe normal `[mp3]`, `[fault]`, `[ui]`, and `[stack]` telemetry.

## 6. Verification Status

- **Verified on host & IAR:** All C host suites (`Storage`, `Decoder`, `Dma`, `Player`, `Diagnostics`, `Evidence`, `Ui`, `Boot` — 54 executables in both Debug and Release, including `sbsfu-handoff` and `sbsfu-flash-int` regressions and 8,280 byte-granular simulated power-cut boundaries), PowerShell guard/import/tooling negative-image suites, Node font partition tests, and IAR EWARM 9.1 builds (`Debug`, `Secure`, `SECoreBin`, `SBSFU`) with 0 errors and 0 warnings.
- **Verified on STM32F746G-Discovery hardware:**
  - Guarded SWD initial provisioning (`provision-secure.ps1` `v1`, `RDP=0xaa` Level 0, `IWDG=SW`, zero option-byte changes, QSPI fonts & persisted settings intact).
  - Full SBSFU secure boot chain (`SE_Init`, MPU isolation, QSPI durable version floor, ECDSA-P256 + SHA-256 verification and double-check) and reset-like privileged handoff to the relocated SY-RTOS MP3 player (`VTOR=0x08040400`, 216 MHz PLL, `qspi=0`, 287 SD tracks, live FLAC playback, DMA2D/VSYNC UI, zero UART faults).
  - Live UART Ymodem-1K signed upgrade (`v1 -> v2`) through external QSPI staging (`0x90800000`), complete-reception receipt, durable version floor commit (`floor=2 pending=0 ready=1`), internal active-slot installation, post-install verification, and automatic launch of `v2`.
  - Live anti-downgrade rejection (`v2 -> v1` rejected with `version reject` / `Fw version rejected (anti-rollback)` while leaving the active image untouched).
- **Optional remaining hardware exercises:** Physical mid-install power unplug test (host-verified across 8,280 byte boundaries) and interactive `'i'` / `'m'` UART demonstrations.
