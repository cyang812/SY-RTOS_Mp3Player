# SBSFU Signed UART Update Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Prepare the existing player for the selected SBSFU update layout without changing its standalone boot behavior or programming the board.

**Architecture:** Keep genuine ST SBSFU and its native signed-image/no-swap installer as the required boot-chain foundation. First protect the existing QSPI assets using source-independent changes; native porting and application relocation are gated on inspecting an authorized, pinned official package.

**Tech Stack:** STM32F746G-Discovery, native SY-RTOS, IAR EWARM 9.1, MSVC C11 host tests, Node's existing test runner.

**Spec:** [SBSFU signed UART update design](../specs/2026-12-17-sbsfu-signed-uart-update-design.md).

## Global Constraints

- Stay in `D:\repos\SY-RTOS_Mp3Player` on `feat/sbsfu-signed-uart-update`; no worktree or model change.
- Preserve `.mcp.json`, existing submodule contents, standalone `Debug`, `--fpu=None`, RTOS/MPU/DMA ownership, and all player features.
- UART/Ymodem first, external QSPI staging, one executable application, no swap or rollback.
- Use ST's native signed format and crypto; no unofficial mirror, replacement bootloader, or invented installer.
- Font offsets: `0x00000000..0x007FFFFF`; update reservation: `0x00800000..0x009FFFFF`; settings: `0x00FFE000..0x00FFFFFF`.
- No flashing, erasing, resetting, protection/option-byte changes, or production-key provisioning without separate permission.
- This plan authorizes preparation, not a claim that the boot chain or hardware acceptance is complete.

## Review Focus

- A font exactly `8,388,608` bytes must fit; one additional byte must fail packaging before producing an asset.
- The runtime font capacity must stop at `0x00800000` after startup and after QSPI error recovery.
- Existing settings APIs must reject update-region and overflowing accesses without issuing flash commands.
- Existing `8,115,924`-byte CJK data must remain valid; no asset regeneration or board programming is necessary.
- Missing official source must block native integration explicitly, not silently select a different bootloader or relocate the working application.

---

### Task 1: Isolate the QSPI font partition

**Files:**
- Modify: `bsp/display.h`, `bsp/display.c`
- Modify: `tools/fonts/font-pack.mjs`
- Test: `tests/display_startup_test.c`, `tests/font_pack_test.c`, `tools/fonts/font-pack.test.mjs`
- Document: `docs/phase-two-player.md`

**Interfaces:**
- Preserve `const uint8_t *display_font_memory(size_t *capacity)`; mapped capacity becomes `0x00800000U`, unmapped capacity remains zero.
- Preserve `encodePack(font)` and the existing binary format; reject assets above the font partition with an explicit error.
- Preserve the journal-only access policy of `display_qspi_read`, `display_qspi_write`, and `display_qspi_erase_4k`.

- [x] **Step 1:** Add packaging tests accepting exactly 8 MiB and rejecting 8 MiB + 1 byte. Update runtime capacity assertions to 8 MiB and add update-region/overflow access cases to the existing display storage test.
- [x] **Step 2:** Run `node --test tools\fonts\font-pack.test.mjs` and `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Ui -Case display-startup`; confirm failures are the old 16 MiB behavior.
- [x] **Step 3:** Add `DISPLAY_QSPI_FONT_BYTES` to the display interface, use it for the mapped font capacity, and enforce the same 8 MiB packaging limit. Keep the 16 MiB MPU mapping, font format, settings journal, and flash drivers unchanged.
- [x] **Step 4:** Rerun the focused checks, run the existing font-pack host test against the cached CJK asset, and build IAR `Debug` with zero errors/warnings.
- [x] **Step 5:** Document partition boundaries and report only verified host/build outcomes. Leave changes on the existing feature branch; do not make a hardware operation part of validation.

Verification on 2026-12-17: Node 4/4 passed; `Ui/Debug` and `Ui/Release`
cases `display-startup` and `font-pack` passed. The existing 8,115,924-byte
`cjk24.bin` passed the host loader and matched the documented SHA-256.
IAR `-make Debug` passed with zero errors and zero warnings. No board
operation was performed. These results validate preparation only, not SBSFU.

### Task 2: Establish the genuine SBSFU baseline

**Inputs:** The user-supplied official `x-cube-sbsfu-v2-9-0.zip`, received on 2026-12-17.

**Current evidence:** Release 2.9.0, 757,236,227 bytes, SHA-256
`cb9ae12ccf61529defda24d82fef6f9439521e90fe139db9bb88a3180abf6960`.
Package provenance and reference paths are pinned in
`config/sbsfu-package.json` and `third_party/sbsfu/UPSTREAM.txt`.
The F7 reference is named `STM32F769I-Discovery` in this release.

- [x] **Step 1:** Obtain the official archive through the user's authorized ST download or a supplied local path. Do not circumvent download/export controls or use a mirror.
- [x] **Step 2:** Record actual release, SHA-256, license notices, included crypto revision, and selected F7/IAR and external-flash/no-swap references before importing anything.
- [x] **Step 3:** Verify the source supports `SECBOOT_ECCDSA_WITHOUT_ENCRYPT_SHA256`, `SFU_CLEAR_IMAGE`, retained-candidate no-swap recovery, the native version representation, no-FPU IAR builds, and a learning profile without implicit option-byte writes or IWDG start. Native recovery gaps and required corrections are recorded below; recovery conformance is not claimed.
- [x] **Step 4:** Build the selected baseline without flashing. Use actual maps to establish SE/SBSFU capacity and native header/trailer overhead before moving the application vector. Final F746/player placement remains part of native integration.
- [x] **Step 5:** Extend this plan with exact upstream interfaces only after those checks pass. Escalate an unsupported mode or insufficient capacity rather than substituting an architecture.

## Gated continuation

The following additional source-independent task can run while Task 2 waits
for an official archive.

### Task 3: Fail-closed standalone flashing

**Files:**
- Track and modify: `.vscode/flash.ps1`
- Modify: `.gitignore`, `README.md`
- Test: `tests/standalone_flash_test.ps1`

**Interfaces:**
- Keep the existing default task and standalone `Debug` build/program/verify/reset command.
- Require the explicit `-AllowStandaloneConversion` switch before any tool or board operation.
- Use PowerShell `ShouldProcess` with high confirmation impact for the destructive conversion. `-WhatIf` must return before building or connecting.

- [x] **Step 1:** Add script execution tests for default refusal, safe `-WhatIf`, and noninteractive refusal without confirmation. Run only a copy in an empty temporary repository so even the old script cannot reach its build/flash path.
- [x] **Step 2:** Observe the missing conversion guard fail the test, then add the opt-in/confirmation gate before the existing tool checks.
- [x] **Step 3:** Rerun the script tests, check PowerShell parsing and tracked-file scope, and document the intentionally gated standalone workflow. Do not execute the live flash script against the real project.

Verification on 2026-12-17: all three isolated script cases passed;
PowerShell parsing and `git diff --check` passed. Only `.vscode/flash.ps1`
became visible for version control; other local VS Code configuration
remains ignored. The default task is intentionally fail-closed, not a
read-only detection of the board's actual boot state. No live build/flash
script was invoked against the real project.

### Task 4: Reproducible pinned source import

**Files:** `config/sbsfu-package.json`, `tools/sbsfu/import-package.ps1`,
`tests/sbsfu_package_test.ps1`, `third_party/sbsfu/UPSTREAM.txt`.

**Interface:** `import-package.ps1 -ArchivePath <official ZIP>` verifies the
recorded SHA-256, imports only selected source/license trees into the ignored
`third_party\sbsfu\upstream` cache, and never executes package code. A second
run verifies existing bytes rather than overwriting local modifications.

- [x] Add and run failing fixtures for wrong hash, exact source/license import, unchanged cache reuse, modified cache refusal, and archive traversal.
- [x] Implement the importer with complete preflight before writes; reject duplicate destinations, unsafe paths, and changed existing files.
- [x] Pass the fixtures and verify the actual supplied archive/cache before using it for the reference IAR build.

The Windows case-collision fixture also passes. The real archive/cache check
verified 1,694 selected files with zero modifications or replacement writes.

## Native continuation gate

The F7 OSC Secure Engine and SBSFU reference now build with actual
`--fpu=None`, signature-only clear images, no-swap, and warnings-as-errors.
Both builds report zero errors/warnings. Disabled WRP/RDP/DAP/IWDG are
explicit compiler messages in the generated learning-profile fixture;
automatic option-byte development mode is off. This is not a F746 port
or an on-board result.

The native no-swap path needs project-owned corrections: reauthenticate the
complete retained candidate before resuming; preserve it on any failed copy;
do not overwrite copy errors with cleanup success; verify the installed
image before candidate cleanup. Its native version is `uint16_t`.

### Task 5: Durable accepted-version floor

**Files:** `boot/sbsfu_version.h`, `boot/sbsfu_version.c`,
`tests/sbsfu_version_test.c`, `tests/run-host.ps1`.

**Interfaces:**
- `sbsfu_version_open(SbsfuVersionStore *, const SbsfuVersionIo *)`
- `sbsfu_version_check(const SbsfuVersionStore *, uint16_t version)`
- `sbsfu_version_accept(SbsfuVersionStore *, uint16_t authenticated_version)`
- `sbsfu_version_complete(SbsfuVersionStore *)`
- Return `SbsfuVersionResult`; IO supplies `read`, `erase`, `write`, and
  `context`, using QSPI offsets, not CPU addresses.

Use the two 4 KiB sectors at `0x009FE000` and `0x009FF000`. Each holds a
40-byte little-endian record: magic, generation, 16-bit minimum version,
16-bit pending flag, complemented generation, CRC-32 and complement,
8-byte commit marker, and 8-byte obsolete marker. Program the body and
commit separately; read back the new record, then invalidate the old
record before reporting acceptance. Never erase the current record to
prepare its replacement. A stable corrupted newest record must not cause
fallback to an obsolete lower floor. Pending means accepted installation,
not application confirmation or rollback.

- [x] Add failing `Storage/sbsfu-version` cases for missing/corrupt metadata,
  lower/equal/higher versions, acceptance/reopen/completion, latest-record
  corruption, generation wrap/conflicts, and flash IO errors.
- [x] Fault-inject partial erase/body/commit/obsolete writes, including a
  full operation followed immediately by power loss. Reopen from flash at
  every interruption and prove the last accepted floor never decreases.
- [x] Implement the minimal heap-free store; expose no initialization/reset
  operation to firmware. Only call acceptance after native complete-image
  authentication and before active-slot erase.
- [x] Pass Debug/Release host checks and no-FPU IAR compilation before
  integrating it with the native installer and F746 flash port.

Debug and Release each pass 8,280 byte-granular simulated power-cut
boundaries plus policy/corruption/IO cases. A separate failing regression
caught interrupted old-record retirement followed by same-version resume;
that recovery path is now covered and fixed. Strict IAR Cortex-M7
`--fpu=None` compilation passes with zero errors/warnings (1,162 code and
64 readonly-data bytes). These are host/compile outcomes, not physical
power-cut tests, and the journal is not yet wired into native installation.

### Task 6: Connect native acceptance and recovery

**Files:** project-owned derivatives `boot/sfu_fwimg_common.c` and
`boot/sfu_fwimg_no_swap.c` from the pinned F7 OSC `SBSFU/App` sources;
the F746 boot platform owns the single `SbsfuVersionStore` and its IO.
Keep upstream cache files unchanged and retain ST license notices.

**Native interfaces to preserve:**
- `SFU_ErrorStatus SFU_IMG_CheckFwVersion(uint32_t ActiveSlot, uint16_t CurrentVersion, uint16_t CandidateVersion)`
- `SFU_ErrorStatus SFU_IMG_TriggerImageInstallation(uint32_t DwlSlot)`
- `SFU_ErrorStatus SFU_IMG_TriggerResumeInstallation(uint32_t ActiveSlot, uint32_t DwlSlot)`
- `SFU_ErrorStatus SFU_IMG_LaunchActiveImg(uint32_t SlotNumber)`

- [x] Add host installer-boundary regressions: failed header/payload
  authentication and invalid bounds never commit the floor or erase active;
  floor IO failure prevents active erase; copy failure preserves the
  candidate and its error; resume authenticates again; successful cleanup
  follows installed verification and floor completion, never precedes them.
- [x] Make native version checks require an opened floor and reject below
  both that floor and any authenticated active version. Replace the
  `CurrentVersion == 0` / `SFU_FW_VERSION_INIT_NUM` recovery special cases
  without adding a way to initialize the floor through UART.
- [x] Connect complete-candidate authentication to `sbsfu_version_accept`
  before active erase in both first-install and resume paths. Exclude only
  the native 672-byte trailer from resume's additional-code blank check.
  Remove cleanup on copy errors and error-result overwrites.
- [x] Before launch, retain the native `FLOW_CTRL_LOCK_SERVICE` check and
  require full active authentication, acceptable version, and valid MSP/
  Thumb reset-vector bounds. Reuse the native boot-only
  `SB_SYSCALL_LAUNCH_APP` privileged Thread/MSP transition; do not retain
  SE services or modify/multiplex SY-RTOS exception handlers.
- [x] Protect a valid pending-install recovery candidate from loader erase.
  If it is corrupt/missing, keep the durable floor and allow recovery only
  at or above it. Expose repeated hardware failures as recovery errors,
  not reset/retry success loops.
- [x] Pass targeted host and IAR checks together with the F746 flash/QSPI/
  UART/clock/handoff port before selecting a secure application build.

### Task 7: STM32F746G-Discovery SECoreBin & SBSFU Platform Port

- [x] Add F746 shared linker scripts (`boot/linker/mapping_sbsfu.icf`,
  `mapping_fwimg.icf`, `mapping_export.h`, `secorebin_f746.icf`,
  `sbsfu_f746.icf`) for 1 MiB 8-sector flash and 320 KiB SRAM (`SE_RAM`
  `0x20010000..0x20013FFF`, `SB_RAM` `0x20014000..0x2004BFEF`).
- [x] Implement standalone indirect QSPI driver (`boot/sbsfu_qspi.c`) at
  36 MHz (`ClockPrescaler = 5`) with strict partition guards protecting
  fonts (`0x00000000..0x007FFFFF`) and settings (`0x00FFE000..0x00FFFFFF`),
  plus `Boot/sbsfu-qspi` host regression.
- [x] Implement F746 `boot/se_core/` and `boot/sbsfu/` targets (USART1
  `PA9`/`PB7`, LD1 `PI1`, B1 `PI11`, F746 MPU map, read-only learning
  profile option-byte inspection requiring `OB_IWDG_SW`, controlled `'m'`
  MPU fault exercise, and full reset-like privileged handoff in
  `SFU_LL_PrepareForAppLaunch`).
- [x] Create and build `iar/sbsfu/SECoreBin.ewp` and `iar/sbsfu/SBSFU.ewp`
  (`STM32F746NG`, `--fpu=None`, warnings-as-errors): 0 errors, 0 warnings.

### Task 8: Relocated Secure Player & Handoff Hardening

- [x] Harden `bsp/board.c` (`board_init`) to switch clocks back to HSI via
  `HAL_RCC_DeInit()` if entered with PLL active, verified by `Dma/board`.
- [x] Add `iar/stm32f746ng_secure.icf` (`VTOR = 0x08040400`, 767 KiB max
  payload) and clone all 15 `Debug` optimization/compile nodes into the
  explicit `Secure` configuration in `iar/SY-RTOS-MP3Player.ewp`.
- [x] Build both standalone `Debug` and relocated `Secure` (0 errors,
  0 warnings): payload = 628,408 / 785,408 B (157,000 B headroom),
  `.dma` unchanged at `0x2004C000..0x2004F400`, `.sdram` headroom =
  127,712 B (`>= 100 KiB`).

### Task 9: Signing, Verification & Fail-Closed Provisioning Tooling

- [x] Add `tools/sbsfu/generate-dev-key.ps1`, `build-secure.ps1`,
  `verify-image.py`, `provision-secure.ps1`, `docs/sbsfu-uart-update.md`,
  and `tests/sbsfu_tooling_test.ps1`.
- [x] End-to-end host verification passed: blocks missing/tracked/ST sample
  keys, signs real `.sfb` + merged SWD provisioning `.bin` + 40 B floor
  record, rejects 8 negative image classes (wrong key, unsigned, tampered
  payload, tampered version, truncated, invalid vectors, oversized, `SFU2`),
  and verifies `provision-secure.ps1` fails closed without confirmation.

### Pending (Only After Separate User Confirmation)

- [ ] Initial SWD provisioning (`provision-secure.ps1`) and live board
  UART/Ymodem v1 -> v2 upgrade, downgrade rejection, power-cut recovery,
  MPU fault exercise, and full audio/UI playback regression.
