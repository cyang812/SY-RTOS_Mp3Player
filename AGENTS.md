# SY-RTOS MP3 Player — Agent Guide

Hardware target: STM32F746G-Discovery running SY-RTOS (`--fpu=None`, integer-only, zero C heap in decoders). See [docs/README.md](./docs/README.md) for active guides, memory/MPU maps ([docs/guides/sbsfu-uart-update.md](./docs/guides/sbsfu-uart-update.md)), UI/DMA2D invariants, and design specs.

## Build & Flash to Board

- **Build only (IAR EWARM 9.1, warnings-as-errors `CCDiagWarnAreErr=1`):**
  ```powershell
  & "C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\iarbuild.exe" "iar\SY-RTOS-MP3Player.ewp" -make Debug
  ```
- **Build + Flash + Verify + Reset (ST-LINK SWD):**
  ```powershell
  powershell.exe -NoProfile -ExecutionPolicy Bypass -File .vscode\flash.ps1
  ```
  Matches the default VS Code task `Build + Flash + Reset` in [.vscode/tasks.json](./.vscode/tasks.json); outputs `iar\Debug\Exe\SY-RTOS-MP3Player.out`.
- **IAR object-name rule:** Every `.c` file in the same `<group>` of [iar/SY-RTOS-MP3Player.ewp](./iar/SY-RTOS-MP3Player.ewp) compiles into one flat `Obj\<Group>\` directory. Give source files in the same group distinct basenames (e.g., `aac_*.c` in `third_party/helix-aac/`) to avoid Ninja `-w dupbuild=err` failures.
- **IAR Debug optimization rule:** Project-level `Debug` defaults to `-On` (`CCOptLevel=0`); assign `-Ohs` (`CCAllowList` version `1` state `11111110`, `CCOptLevel=3`, `CCOptLevelSlave=3`, `CCOptStrategy=2`) to any new speed-critical decoder or hot loop group/file in [iar/SY-RTOS-MP3Player.ewp](./iar/SY-RTOS-MP3Player.ewp) (`CCOptStrategy=1` is `-Ohz`, and omitting `CCAllowList` passes `--no_cse --no_unroll --no_inline --no_code_motion --no_tbaa --no_clustering --no_scheduling`).

## Monitoring & Controlling UART

ST-LINK Virtual COM Port (`COM5` on this host, `115200 8N1`) emits `[mp3]`, `[fault]`, `[ui]`, and `[stack]` telemetry every ~1 s and accepts `\r\n`-terminated commands (`status`, `version`, `formats`, `tracks [fmt] [off] [lim]`, `ui status|tab|format|filter|play`, `play <idx> [ms]`, `pause`, `resume`, `stop`, `seek <ms>`, `vol <0-100>`, `screen on|off`; full list in [app/uart_cmd.c](./app/uart_cmd.c)).

### Method 1: SerialBot MCP (preferred when running)

Check `serialbot-session-list` / `serialbot-port-list` first. Reuse an already-open session (e.g., `s1` on `COM5`); direct serial opens fail with `Access is denied` while SerialBot holds the port.

- **Sending commands:** Pass `hex` ending in `0D 0A` (e.g., `73 74 61 74 75 73 0D 0A` for `status\r\n`) or literal CRLF bytes rather than escaped `\r\n` text.
- **Watching for faults (`serialbot-io-wait_for`):** Uses Rust regex (no lookarounds) and returns the input `cursor` unchanged on timeout. Advance the cursor between 60 s windows with `serialbot-io-send_and_expect` (`status`) or `serialbot-log-mark`, subtracting ~50 from the previous cursor so patterns split across USB CDC chunks still match:
  ```text
  state=ERROR|dec_err=[1-9]|sd_err=[1-9]|underrun=[1-9]|first=[^N]|first=N[^O]|frames=[0-9]+ fault=[1-9]|assert=[^-]|fatal_uart_err=[1-9]
  ```
- **Long soak audits:** Bracket the run with `serialbot-log-mark` (`start` / `end`) and audit zero-match totals with `serialbot-log-query` (`after_marker`).

### Method 2: Direct Serial Port (when SerialBot MCP is offline or released)

If SerialBot holds `COM5` and a direct tool needs it, release the port with `serialbot-session-release` first and restore it afterward with `serialbot-session-reopen`.

- **Automated harness:** Use [tools/uart_test.py](./tools/uart_test.py) for scripted playback, seek, and telemetry checks.
- **Quick PowerShell capture:**
  ```powershell
  $p = New-Object System.IO.Ports.SerialPort 'COM5', 115200, 'None', 8, 'One'
  $p.ReadTimeout = 500; $p.NewLine = "`n"; $p.Open()
  try {
      $p.DiscardInBuffer(); $p.Write("status`r`n")
      $dl = (Get-Date).AddSeconds(3)
      while ((Get-Date) -lt $dl) { try { $p.ReadLine() } catch [TimeoutException] {} }
  } finally { $p.Close() }
  ```

## Git Proxy & Branch Workflow

- **GitHub network proxy (`127.0.0.1:10808`):** Use the local HTTP proxy when direct GitHub access times out during `push`, `pull`, or `fetch`:
  ```powershell
  git -c http.proxy=http://127.0.0.1:10808 fetch origin
  git -c http.proxy=http://127.0.0.1:10808 pull --ff-only
  git -c http.proxy=http://127.0.0.1:10808 push origin <branch>
  ```
- **Branches:** Create and commit on feature branches; keep `main` clean.
- **External submodules:** Keep `third_party/lvgl`, `third_party/stm32cubef7`, and `third_party/sy-rtos` untouched. Implement adaptations and fixes inside repository-owned code (`app/`, `bsp/`, `middleware/`, `config/`).

## Host Tests & Hardware Gotchas

- **Host test runner (MSVC C11, `/W4 /WX`):**
  ```powershell
  powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite All
  ```
  Single-suite / single-case iteration: `-Suite <Storage|Decoder|Dma|Player|Diagnostics|Evidence|Ui> [-Case <name>]`.
- **Host stack size:** `TrackMetadata` exceeds 1 MiB (Windows default thread stack); declare `TrackMetadata` variables `static` in host tests to avoid `0xC00000FD` stack overflow under `/Od`.
- **Decoder memory & real SD media:** FLAC, M4A (AAC-LC/ALAC), and APE share the 98,816 B `.sdram` union in [middleware/decoders/decoder_sdram.h](./middleware/decoders/decoder_sdram.h). Real SD files frequently contain appended non-audio blobs past MP3/FLAC audio ends; keep container/sample-count EOF bounds enforced in [middleware/track_reader.c](./middleware/track_reader.c) and [middleware/decoders/flac_stream.c](./middleware/decoders/flac_stream.c).
- **Fixed 180° orientation:** Display flush, LTDC `CPSR` tear-guard scanlines, pre-LVGL boot splash, and FT5336 touch coordinates are rotated 180° in [bsp/display.c](./bsp/display.c) and [bsp/display_touch.c](./bsp/display_touch.c).
- **UI, DMA2D & artwork performance invariants:** Read [docs/guides/ui-display-invariants.md](./docs/guides/ui-display-invariants.md) before changing LVGL screens/transitions, DMA2D/LTDC layers, VSYNC pacing, artwork decoding/yields, or `LV_MEM`/`.sdram` UI caches.
- **Live SWD debugging & on-board verification:** Prefer `mcu-debug-mcp` (`stm32f746ng-disco`, ELF `iar\Debug\Exe\SY-RTOS-MP3Player.out`) + `serialbot` MCP using the repository skill [.github/skills/debugging-stm32-hardware/SKILL.md](./.github/skills/debugging-stm32-hardware/SKILL.md) when flashing, verifying ELF/RAM symbols, diagnosing live faults, or running unattended reboot-persistence checks. For direct raw reads (e.g., BKPSRAM `0x40024000` or when `mcu-debug` is offline), fall back to `STM32_Programmer_CLI.exe -c port=SWD mode=HotPlug -r32 <addr> <bytes>` after detaching. Remember SRAM1/SDRAM are D-Cached on Cortex-M7, whereas `.dma` (`0x2004C000..0x2004FFFF`) is non-cacheable.
