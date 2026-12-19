# SBSFU Signed UART Update Design

Date: 2026-12-17
Status: Software implementation & host/IAR verification complete on 2026-12-18; on-board SWD provisioning and hardware acceptance await separate user confirmation
Target: STM32F746G-Discovery, IAR EWARM, native SY-RTOS player

The user requested continuation from this design in the original repository,
without repeating the requirements interview. The
[implementation preparation plan](../plans/2026-12-17-sbsfu-signed-uart-update.md)
records the source-acquisition gate and source-independent work. This request
does not authorize any board programming, reset, or protection changes.

## 1. Intent

Use the working music player to learn ST's Secure Boot and Secure Firmware
Update (SBSFU) architecture, including signed firmware, Secure Engine, and
STM32 hardware protections. The first milestone is a local UART update,
not network OTA. Networking must not obscure the boot-security exercise.

The user selected:

- SBSFU's STM32-security learning direction rather than MCUboot portability.
- One executable application plus temporary candidate staging.
- No A/B execution, saved old-image fallback, or automatic rollback.
- UART/Ymodem first; network delivery is deferred.
- Boot/update security first; the existing signed player is trusted after
  handoff. Persistent Secure Engine isolation during playback is deferred.
- Reject older signed versions; permit same-version recovery.
- Work in the original repository on a feature branch, not in a worktree.

The implementation details below are builder-owned choices within that
direction, not additional requirements attributed to the user. Changes
covered by section 13 still require a design decision.

## 2. Goals and Boundaries

### Goals

- Boot through genuine X-CUBE-SBSFU and its Secure Engine.
- Verify application authenticity and integrity before every launch.
- Receive a complete signed candidate, authenticate it before erasing the
  application, and install it into the single executable slot.
- Recover from an interrupted installation using the retained candidate or
  another authorized UART upload, without restoring an old application.
- Learn the F746's actual boot-stage protection mechanisms without losing
  normal SWD debugging access.
- Preserve music playback, display, fonts, settings, and existing RTOS/DMA
  invariants after the bootloader hands over.
- Make rejection, interrupted installation, and recovery observable.

### Non-goals and anti-goals

- No Ethernet/Wi-Fi stack, cloud service, remote discovery, or network OTA.
- No firmware encryption, key rotation, certificates, STSAFE, or KMS service.
- No bootloader self-update, partial application update, or asset update.
- No runtime SE services or isolation from a compromised privileged player.
- No irreversible RDP Level 2, automatic option-byte programming, or changes
  that silently remove debugger access.
- No custom cryptography or home-grown replacement for SBSFU's image format.
- Do not remove player features to make a partition fit.
- A bootable but unsigned fallback, a version floor reset on ordinary power
  loss, or a claim of production-grade secure boot in debug mode is failure.

## 3. Current Project and Integration Constraints

- [The linker](../../../iar/stm32f746ng.icf) currently gives the application
  the entire 1 MiB internal flash, starting at `0x08000000`.
- [The IAR project](../../../iar/SY-RTOS-MP3Player.ewp) sets
  `VECT_TAB_OFFSET=0x0` and uses the vendor startup and system sources.
- [Startup](../../../app/main.c) initializes the board, console, display,
  and then four SY-RTOS tasks. There is no integrated bootloader or network
  stack.
- [Board initialization](../../../bsp/board.c) replaces the early MPU map;
  [display initialization](../../../bsp/display.c) adds SDRAM/QSPI regions.
  SY-RTOS owns SVC/PendSV and starts privileged tasks. F7 Secure Engine
  isolation therefore cannot simply remain effective after handoff.
- The 16 MiB QSPI flash is not empty. The documented font is 8,115,924 bytes
  at offset zero. The last 8 KiB, offsets `0x00FFE000..0x00FFFFFF`, hold the
  [settings journal](../../../bsp/display.h).
- [FatFs](../../../middleware/fatfs/ffconf.h) is read-only and the player
  reader owns filesystem access. The first milestone must not change this.
- The existing December 13 IAR map reports 442,572 bytes of readonly code
  and 185,452 bytes of readonly data. These are sizing evidence, not proof
  that a newly linked secure application, its initialization data, and
  SBSFU metadata fit the proposed slot.
- [The current flash script](../../../.vscode/flash.ps1) programs the
  standalone application at the boot base. It must not be used unchanged
  against a provisioned secure configuration.

Keep the existing third-party submodules untouched. Preserve the integer-only,
no-FPU player and [display/DMA invariants](../../ui-display-invariants.md).

## 4. Approaches Considered

### A. SBSFU, one active slot plus external staging, no swap - selected direction

Use ST's signed-image tooling, SE, verification, and update state machine.
Adapt its external-flash/no-swap configuration to this board's QSPI.
In SBSFU terminology this is a **dual-slot configuration**: active and
download slots. It does not imply two executable images or rollback.

This best matches learning STM32-specific security while retaining a large
application slot. It requires a real board/toolchain/storage port; the
documented F7 example is not an already-verified F746G-Discovery port.

### B. MCUboot overwrite-only - not selected

Portable image signing, flash-map integration, and overwrite-based updates
would meet the basic authentication goal. This is less aligned with the
user's stated interest in ST Secure Engine and STM32 protections.

### C. SBSFU direct single-slot reception - not selected

ST's `1_Image` style maximizes internal-flash space but starts replacing
the application during reception. An invalid or interrupted transfer can
destroy the working player before full-image authentication. It does not
provide the chosen staging guarantee.

Swapping the previous application into the download slot, adding a scratch
swap region, and image-confirmation rollback are deliberately excluded.

## 5. SBSFU Baseline and Dependency Policy

Use an exact official X-CUBE-SBSFU release, with its version, archive hash,
licenses, included cryptographic dependency, and selected reference examples
recorded before porting. The design alone did not install or import a package;
the implementation baseline below records the subsequently authorized input.

Implementation baseline: the user supplied X-CUBE-SBSFU 2.9.0. Its exact
archive, licenses, and component revisions are recorded in
[the package pin](../../../config/sbsfu-package.json) and
[upstream provenance](../../../third_party/sbsfu/UPSTREAM.txt).
The selected F7 example is named `STM32F769I-Discovery/2_Images_OSC` in this
release. Configured, isolated copies of its SE and SBSFU projects build with
`--fpu=None`, signature-only clear images, no-swap, and warnings-as-errors.
These are non-deployable reference builds, not a completed F746 port.

ST's manuals describe IAR support, the `32F769IDISCOVERY` F7 examples, an
open-source-crypto `2_Images_OSC` variant, and external-flash `SFU_NO_SWAP`
examples. These provide starting points, not proof that their configurations
can be combined unchanged.

Before application integration, the builder must establish from the chosen
source release that:

- The F746/IAR/no-FPU port can build with its supported crypto backend.
- No-swap installation works with a clear, signed candidate in external
  flash, including interrupted-install restart.
- The native image/version fields and installation metadata support the
  policies in this design, or identify the small project-owned adaptation.

Prefer the F7 open-source-crypto reference when supported by that release.
Keep upstream provenance and modifications explicit; do not mix arbitrary
HAL, crypto, and SBSFU revisions. Project-owned port code must not patch the
existing CubeF7, SY-RTOS, or LVGL submodules. If the official package cannot
be obtained through an authorized download, report the blocker; do not
substitute an unofficial mirror or a custom bootloader.

The baseline feasibility work may adjust partition boundaries within the
constraints below. A missing native no-swap/signature-only path, insufficient
flash, or a need for substantial installer redesign requires revisiting this
design, not silently replacing its architecture.

## 6. Proposed Memory Layout

### Internal flash

| Range | Budget | Purpose |
| --- | --- | --- |
| `0x08000000..0x0803FFFF` | 256 KiB | SE, SBSFU, immutable configuration and verification key |
| `0x08040000..0x080FFFFF` | 768 KiB | One active signed application slot |

These are sector-aligned provisional budgets. Account for all bootloader/SE
code, initialization images, headers, native trailers, and any independently
erasable metadata before accepting the map. A mutable journal cannot share
an erase sector with supposedly immutable boot code.

Use ST's F7 `SFU_IMAGE_OFFSET=1024` convention. With the proposed slot base,
the application's vector table starts at `0x08040400`, not at the signed
header or at `0x08000000`. Linker placement and `VTOR` configuration must
agree. The exact maximum payload is the slot size minus all native overhead,
not an unconditional 768 KiB.

### QSPI offsets, not CPU addresses

| Range | Purpose |
| --- | --- |
| `0x00000000..0x007FFFFF` | Existing font partition; never erased by an update |
| `0x00800000..0x009FFFFF` | Reserved candidate and durable update/version metadata |
| `0x00A00000..0x00FFDFFF` | Unallocated by this milestone |
| `0x00FFE000..0x00FFFFFF` | Existing settings journal; never erased by an update |

The 2 MiB reservation is a budget, not the upload length limit. Define
disjoint candidate, native trailer, and redundant journal erase ranges inside
it. The candidate must fit the active slot after native format conversion.
Reject all cross-partition reads/writes and integer-overflowing lengths.

The implemented version-floor journal reserves the last two 4 KiB
subsectors of the update reservation: `0x009FE000` and `0x009FF000`.
This does not use or change the player's settings journal. Candidate and
native-trailer erase mapping still needs to be finalized by the F746 port.

Limit the font loader's capacity and font packaging checks to the font
partition so a malformed/grown asset cannot extend into update storage.
Do not expose candidate writes by widening the display settings-journal API.
Bootloader-owned QSPI access must work without LVGL, SDRAM, FatFs, or RTOS.

## 7. Image Authentication and Signing

Use SBSFU's ECDSA/SHA-256 signature-only scheme:
`SECBOOT_ECCDSA_WITHOUT_ENCRYPT_SHA256`, with the corresponding
`SFU_IMAGE_PROGRAMMING_TYPE=SFU_CLEAR_IMAGE` setting where required by the
selected release. Use its image-preparation tooling and native `.sfb`
format rather than inventing a wrapper.

The signing private key stays on the development host, outside tracked
files and generated artifacts intended for distribution. The bootloader
contains only the verification public key. Do not ship ST's sample signing
key as the project's trusted key; generated test keys are temporary and
must never become the deployed trust anchor.

Use a project/board-specific signing key and target configuration. Validate
the native authenticated header, signature-bound version and size, supported
image/slot identifier where available, hash, and payload bounds. Reject
invalid stack/reset-vector addresses before launching. The signing tool must
not reuse this target's key for unrelated board images; do not claim native
hardware-identity binding that the chosen SBSFU header does not supply.

Unauthenticated bytes may be downloaded into staging. Full-image signature
verification necessarily follows reception; the guarantee is **only
authorized, acceptable firmware is installed and executed**, not that invalid
bytes never arrive. Authenticate the complete candidate again after reset
before destructive installation; a stored "verified" flag is not proof.
Authenticate the installed image before every launch as well.

## 8. UART Operation and User Experience

- Use the existing ST-LINK virtual COM wiring at `115200 8N1`.
- Hold the board's blue User button during reset to enter bootloader
  update/recovery. Also enter recovery automatically when no acceptable
  active image or recoverable installation exists.
- Normal reset verifies the active application and launches the player;
  it does not wait indefinitely for an upload.
- Use ST's Ymodem receiver and an existing compatible PC client. Prefer
  reference behavior over adding a new Python serial-transfer implementation.
- During reception, bound the advertised length, packet count, timeouts,
  and flash ranges. Incomplete reception is never an install request.
- Quiesce text output while exchanging Ymodem frames; report the result
  afterward. Application UART telemetry and SerialBot must release ownership
  before a PC upload client takes the port.
- No new touch UI is required. Updates run with playback stopped because
  the player is not running. Logs distinguish receive, authenticate, version
  reject, install, installed-image verification, launch, and recovery.
- A user can abort or retry reception without erasing a valid active image.
  A reset remains the escape from recovery; every subsequent launch still
  goes through verification.

The bootloader is initially installed through an explicitly approved SWD
provisioning step. Subsequent application updates use UART. This is a local
secure-firmware-update milestone; network transport can reuse its acceptance
boundary in a separate design.

## 9. Installation, Version Policy, and Power Failure

Use the native no-swap installation path. Do not enable the
`ENABLE_IMAGE_STATE_HANDLING` image-confirmation/rollback feature. Retain
whatever native installation-recovery metadata is required; disabling
rollback must not disable interrupted-install recovery.

The conceptual flow is:

```text
receive candidate -> authenticate and check version
                  -> durably record accepted installation
                  -> overwrite active slot
                  -> verify installed image
                  -> durably finish installation -> launch
```

### Downgrade policy

Compare the authenticated candidate version with a persistent minimum
accepted version and any authenticated active version. A lower version is
rejected even with a correct signature. The same version is allowed for
authorized recovery/retransmission; use the native release's version
representation, not an unrelated semantic-version parser.

Advance the version floor only after complete candidate authentication,
but make it durable **before the first destructive active-slot erase**.
This intentionally commits to the authorized version without waiting for
the application to confirm success. A pending higher version must survive
the loss of the old active header and ordinary power cycles.

Prefer existing SBSFU metadata. If it does not preserve this property, add
the minimum project-owned redundant journal within the QSPI reservation.
Each generation must survive interrupted writes/erases with at least one
previous committed record retained. CRC/commit markers detect torn writes;
they are not cryptographic protection against a person rewriting QSPI.
If every required version record is invalid, report a recovery error rather
than silently accepting version zero. Initial floor provisioning is a
distinct SWD operation, not an uploader command that can reset the floor.

The [boot-local journal](../../../boot/sbsfu_version.h) uses one 40-byte,
little-endian record per subsector:

| Offset | Bytes | Field |
| --- | --- | --- |
| 0 | 4 | `SFV1` format magic |
| 4 | 4 | Generation |
| 8 | 2 | Native nonzero `uint16_t` minimum version |
| 10 | 2 | Pending installation (`0` or `1`, not image confirmation) |
| 12 | 4 | Complemented generation |
| 16 | 4 | IEEE CRC-32 of bytes 0..15 |
| 20 | 4 | Complemented CRC |
| 24 | 8 | `SFVCOM1` plus NUL commit marker |
| 32 | 8 | Initially erased; cleared to retire the previous record |

Acceptance writes/read-checks the replacement record, then retires the
previous record before reporting success. Same-version recovery finishes an
interrupted retirement before authorizing destructive work. IO failures
invalidate the in-RAM store until it is reopened. There is deliberately no
firmware API to initialize or reset the floor. The native installer still
needs to be connected to these acceptance/completion boundaries.

### Required outcomes

| Interruption or rejection | Outcome after stable power returns |
| --- | --- |
| Partial upload or failed authentication, before installation acceptance | Keep the current application and version floor unchanged |
| Lower signed version | Reject without active-slot erase or floor change |
| After accepted-installation commit, before or during erase/copy | Reauthenticate the retained candidate and finish/restart installation |
| After copy, before completion metadata | Verify and reconcile native state; never execute an unverified image |
| Missing/corrupt candidate and unusable active image | Remain in UART recovery; require a valid image at or above the durable floor |
| New image is correctly signed but crashes or hangs | No automatic rollback; use button/reset and an authorized recovery upload |

Restarting a complete copy from the retained candidate is acceptable;
byte-accurate transfer resume is not required. Once a higher installation is
accepted, the older active application is not an allowed fallback even if
its bytes happen to remain intact. Do not erase the only recovery candidate
while an incomplete installation still depends on it.

Protect boot/SE sectors from every application-update erase and program
operation. Repeated flash/metadata failures must become explicit recovery
errors, not an endless success-looking boot/install loop.

## 10. Protection Model and Application Handoff

### Default learning profile

Preserve SWD and RDP Level 0. No build, post-build, upload, or normal flash
task may change RDP, WRP, boot options, debug pins, or other option bytes
implicitly. RDP Level 2 is excluded, not merely disabled by default.
RDP Level 1 is also not a first-milestone provisioning action.

Use the F7 SBSFU MPU/privilege/SVC mechanisms while executing SE and boot
services. Provide documented inspection and a controlled, reset-recoverable
MPU-protection exercise. Inspect and explain the actual F746 WRP/RDP
configuration; an optional WRP experiment requires separate explicit
permission and a documented restoration path. Do not assume the F746 has
TrustZone, secure user memory, or every protection available on other F7s.

The default learning profile does not start IWDG. Verify the reference
configuration and require software-start watchdog option settings before
provisioning; do not inherit an unexpected permanently running watchdog.
Adding a supervised boot-plus-player watchdog is separate work. This
deviation from ST's hardened profile must be visible in logs/documentation.

### Handoff contract

After verification, deliberately hand over to the trusted application's
IAR reset vector in privileged Thread mode using MSP. Restore a documented
reset-like clock, interrupt, SysTick/HAL-timebase, cache, MPU, and peripheral
state; handle pending interrupts and cache maintenance before changing the
vector table and stack. Do not invoke the application by calling `main()`.

The secure application's startup must tolerate the bootloader's prior clock
initialization and configure its own clock/MPU/cache state consistently.
All application vectors remain application-owned after handoff, including
SY-RTOS SVC/PendSV/SysTick. No kernel changes, SVC multiplexing, retained SE
RAM, or runtime SE calls are required for this milestone.

The player remains privileged and may replace the boot MPU map. Its
cryptographic acceptance at boot is not proof of bug-free behavior. Runtime
isolation, DMA-mediated attacks from a compromised application, physical
debug attacks, external metadata rewriting, and fault-injection resistance
are outside this learning profile's security claim. Because SWD and
reprovisioning remain available, its anti-downgrade guarantee is for the
normal update path and power-failure model, not an irreversible hardware
monotonic counter or immutable production root of trust.

## 11. Build, Provisioning, and Existing Workflow

Keep the standalone `Debug` player workflow available. Add an explicitly
selected secure-application configuration and separate SE/SBSFU builds.
Share the player's relevant compilation options so the secure build does
not accidentally change decoder optimization, no-FPU behavior, or features.

The secure build must produce:

- Debug symbols for each boot component and the relocated application.
- A signed `.sfb` candidate for UART updates.
- A documented initial-provisioning artifact or artifact set containing
  SE/SBSFU, the trusted public key, and a correctly formatted signed active
  image, including its header/native metadata.
- Maps showing actual slot use and non-overlap; clear target, version,
  image-size, and verification-key identity in non-secret build output.

An application-only `.out` without its authenticated SBSFU header is not a
valid secure-provisioning artifact. Fail signing explicitly when the
configured key/tool is unavailable; do not silently produce an unsigned
"successful" secure build.

Keep normal UART updating separate from SWD provisioning. Add explicit
secure provisioning/update tasks, and guard the existing standalone
`flash.ps1` path against accidentally replacing an installed bootloader:
read-only detection/preflight or a clearly confirmed standalone conversion
is required. Do not silently repurpose the existing default task or rely on
a warning that continues destructive programming.

Do not erase QSPI fonts/settings or reset the version floor on ordinary
application flashing/updating. Destructive development reprovisioning and
conversion back to standalone are separately confirmed operations. No
board programming, resets, or option-byte changes are authorized by
approval of this design alone.

## 12. Verification and Acceptance

### Host/build evidence

- IAR builds SE/SBSFU and the complete relocated player without errors or
  warnings under the repository's applicable settings.
- Maps prove all internal-flash and QSPI partition constraints, vector
  placement, metadata erase separation, and unchanged RAM/DMA ownership.
- Focused checks reject unsigned, wrong-key, modified, truncated,
  overflowing/oversized, unsupported-header, and invalid-vector images.
- Version checks cover lower, equal, and higher authenticated versions;
  an unauthenticated header must never advance the floor.
- Fault injection at each metadata commit and active-slot erase/program
  boundary demonstrates recovery and floor preservation. Cover a reset
  after active-header destruction and after copy but before final commit.
- Interrupted uploads do not change the working application or floor.
  Corrupt version metadata never silently lowers the accepted version.
- Build/task checks distinguish standalone, secure provisioning, and UART
  update artifacts. The standalone flash guard must stop on a provisioned
  secure target without an explicitly confirmed conversion.
- QSPI boundary tests preserve the font and last two settings subsectors.
  Targeted existing player/board/display tests cover handoff-related changes;
  use existing runners rather than adding an unrelated test framework.

### On-board evidence, only after separate authorization

- Provision through SWD once, then update between distinguishable signed
  application versions through UART/Ymodem.
- Demonstrate signature and downgrade rejection before application erase.
- Interrupt reception and installation with reset/power loss, including
  internal-sector transitions, then verify correct recovery on stable power.
- Verify the version floor across full power cycles, not only BKPSRAM resets.
- Verify manual recovery from a signed but deliberately non-working test
  application; there must be no hidden old-image fallback.
- Confirm normal player startup, touch, Chinese fonts, artwork, SD playback,
  settings persistence, UART telemetry, and zero newly introduced faults or
  underruns in a representative playback regression.
- Read back protection settings and demonstrate retained SWD access.
  Label unperformed protection/power-cut cases as unverified, never passed.

The design is complete when approved. The feature is complete only when
these implementation and hardware outcomes have evidence; a successful
signature-tool invocation alone is not acceptance.

## 13. Builder-Owned Details and Escalation

The builder chooses the exact official package pin, supported crypto
backend configuration, project-owned port directory layout, native trailer
mapping, redundant journal record format, recovery log vocabulary, and
compatible host Ymodem client. Prefer upstream helpers and the smallest
adaptation that meets the required outcomes.

Do not reopen the selected UART-first, no-rollback, staged single-executable
architecture merely to match a convenient demo. Return for a design decision
if memory cannot fit without feature removal, the required SBSFU mode needs
a substantial custom installer, runtime kernel changes become necessary,
or a proposed protection would impair debug/recovery access.

After approval, produce the implementation plan before writing firmware.

## 14. Primary References

- [ST X-CUBE-SBSFU product page](https://www.st.com/en/embedded-software/x-cube-sbsfu.html).
- [UM2262, getting started with X-CUBE-SBSFU](https://www.st.com/resource/en/user_manual/um2262-getting-started-with-the-xcubesbsfu-stm32cube-expansion-package-stmicroelectronics.pdf),
  reviewed as Rev 12: section 5.2 and appendix A.2 for F7 protection;
  section 6 for tools/configurations; appendices B/C for slots; appendix D
  for cryptographic schemes; appendix J for image-validation rollback.
- [AN5056, X-CUBE-SBSFU integration guide](https://www.st.com/resource/en/application_note/an5056-integration-guide-for-the-xcubesbsfu-stm32cube-expansion-package-stmicroelectronics.pdf),
  reviewed as Rev 10: memory mapping and F7 image offset, external-flash
  no-swap variants, and application/SVC/MPU/watchdog integration constraints.
- [MCUboot design](https://docs.mcuboot.com/design.html) and
  [porting model](https://docs.mcuboot.com/PORTING.html), considered before
  the user clarified the STM32-specific learning goal.
