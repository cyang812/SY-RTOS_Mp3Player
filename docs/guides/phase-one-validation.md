# Phase 1 Follow-Up Board Checks

The playback milestone is already user-accepted. These are the remaining
reliability checks before physical acceptance is closed, not claims that tests
ran. The software-only checkpoint does not close these outstanding checks.
The user operates IAR, the SD card, serial terminal and debugger. The assistant
only prepares software and checks returned evidence.

## 1. UART reproduction first

Build Debug in [IAR](../../iar/SY-RTOS-MP3Player.eww), reload project files if the
workspace was open during changes, then download/run it yourself. Keep the
CN14 ST-LINK VCP terminal at 115200 8-N-1 open before Go. Save a complete plain
UTF-8 capture beginning with the boot banner; do not halt during this run.

The added fields look like:

```text
[mp3] state=PLAYING fs=44100 ch=2 br=128000/128000 ... clk=216000000 refill_cycles=... copy_cycles=...
[fault] ... uart=TRANSMIT/1/3/0x0 uart_tx=REQUESTED/REMAINING/ELAPSED_MS/0xISR_FLAGS uart_max_ms=...
```

- `ch` is the latest decoded input channel count; `br` is the observed minimum/
  maximum frame bitrate in bits/second. This is not a complete file profile.
- `refill_cycles`/`copy_cycles` are retained maxima; `clk` supplies the actual
  core frequency for exact comparisons.
- `uart_tx` retains the latest failed call's request size, unsent byte count,
  elapsed HAL ticks and USART status register. Later successes do not erase it.
  `uart_max_ms` includes successful and failed calls.
- Status 3 is a transmit timeout; the initial diagnostic image deliberately
  keeps the original 100 ms polling timeout. It is not yet a UART correction.
  Elapsed time includes preemption. ISR flags alone do not prove a root cause.

The short diagnostic run revealed a successful 661 ms call during startup.
Source inspection found 622 ms of codec busy waits in priority-0 audio setup.
The current follow-up firmware now uses native RTOS sleeps for those waits
(rounded up one tick to preserve the hardware minimum), permitting the
reader/reporter to run. A reader failure during these sleeps is checked before
DMA starts. UART's timeout is still 100 ms; no error history is cleared.
Retest this new image before claiming the scheduling correction verified on
hardware. The old one-off timeout's exact interleaving was not captured.

First return the boot banner and first 30–60 seconds of complete status pairs,
especially any timeout line. Use the same track that produced the earlier
timeout, if available. Record whether you halted/reset during the capture.
We diagnose this before changing a timeout or UART architecture.

## 2. Local verification pack

Generate checked original short media and independent x86 PCM references:

```powershell
& .\tests\run-host.ps1 -Suite All -Configuration Debug
```

Use the already-approved process-only RemoteSigned setting when Windows blocks
the trusted runner; do not change user/machine policy. The Evidence suite also
runs Python standard-library tests; no packages are installed.
Outputs are under ignored `tests\.build\Debug`. Never commit personal music,
raw board captures or memory dumps.

Inspect a lawful candidate source file before copying it to the card root:

```powershell
python -B .\tools\phase1_check.py media 'D:\test-media\candidate.mp3'
```

This checks complete supported frame headers and records file identity,
channel/rate/bitrate variation. First-frame Xing/Info metadata is identified
separately. It does not validate every compressed coefficient or acoustic quality.
If it rejects your candidate, supply its error; do not treat it as tested media.

## 3. Normal profile matrix

Use a prepared FAT32 test card, root `demo.mp3`, and green CN10 audio output.
Keep originals safe. Power off before swapping ordinary test media.

| Run | Minimum evidence |
| --- | --- |
| 48 kHz stereo CBR | At least 10 uninterrupted minutes, normal pitch/tempo and both channels, complete zero-error log |
| 44.1 kHz mono VBR | At least 10 uninterrupted minutes, normal pitch/tempo, mono on both outputs, complete zero-error log |
| Complementary 44.1 kHz stereo / 48 kHz mono | Short pitch/channel checks with matching source profiles |

Record the inspection output/SHA256, actual firmware image SHA256, duration
observed by you and listening result. A log's sample count is not a substitute
for your uninterrupted wall-time/listening observation.

```powershell
python -B .\tools\phase1_check.py run .\capture-44100.log --rate 44100 --seconds 600
python -B .\tools\phase1_check.py run .\capture-48000.log --rate 48000 --seconds 600
```

The checker requires a boot-started capture, at least two complete status/fault
pairs, monotonic progress, and zero playback/storage/decoder/underrun/console
faults. A pasted final counter, partial line, reset, or insufficient sample
progress fails. Every fault line must include `uart_tx=0/0/0/0x0` and a valid
uint32 `uart_max_ms`; missing, truncated, malformed or nonzero transmit-failure
context fails. Successful elapsed maxima above 100 ms are permitted because
they include preemption. It does not assert listening or physical elapsed time.

At 216 MHz:

- 48 kHz refill maximum: **3,888,000 cycles** (18 ms).
- 44.1 kHz refill maximum: **4,231,836 cycles** (approximately 19.59184 ms).
- The general exact limit is `refill_cycles * Fs * 4 <= clk * 1152 * 3`.
  Printed microseconds round down, so use raw cycles for acceptance.

Do not use debugger-interrupted runs as normal zero-error timing evidence.

## 4. Separate EOF and failure tests

Restart for each test. These expected errors are separate from normal runs.
Replace root `demo.mp3` with the relevant original fixture:

| Case | Media/action | Expected result |
| --- | --- | --- |
| Missing file | No root `demo.mp3` | `ERROR`, `STORAGE/OPEN:4`, DMA never starts; already observed on the earlier image |
| Missing card | Start with no card | `ERROR`, normally `STORAGE/OPEN:3`; retain the actual SD stage/raw error |
| Empty | `accept-empty.mp3` | `ERROR`, first `EMPTY`, DMA never starts |
| Bad ID3 | `accept-bad-tag.mp3` | `ERROR`, `METADATA/TAG:2`, DMA never starts |
| Truncated | `accept-truncated.mp3` | `ERROR`, `TRUNCATED/DECODER`, DMA never starts |
| Unsupported rate | `accept-unsupported.mp3` | `ERROR`, `DECODER/DECODER:-10001`, DMA never starts |
| Mid-track rate change | `accept-rate-change.mp3` | `ERROR`, `DECODER/DECODER:-10001`; one decoded frame, no DMA start |
| Normal short EOF | `accept-eof.mp3` | `STOPPED`, no playback fault, 6 decoded MPEG frames / 6,912 played sample frames, no repeated tail |

The generated nonzero signal clips are very short synthetic test signals, not
music or ten-minute media. Keep audio volume modest for these checks.
The driver drains an additional silent half before stopping normally.

Two controlled failure cases remain user-operated:

- **Storage failure:** in a separately labeled read-only run using a spare test
  card, remove it while streaming if you choose to perform this physical case.
  The 32 KiB buffer can delay the error. Record a storage fault and quiet/stopped
  output, not repeated stale audio. Reinsert only for a fresh reset/run.
- **DMA deadline disruption:** in a separate debugger test, halt a playing
  target for at least 100 ms, then resume. Pending/missed DMA progress should
  produce a deadline/audio-refill error and safe quiet output. Do not include
  this run in long-run timing evidence.

For every case return complete status/fault pairs, the exact case/image identity,
whether sound stopped, and whether stale/tail audio replayed. Do not clear errors
to manufacture a success result.

## 5. Bit-exact target PCM

This is a separate debugger run, not a listening/timing run.

1. Copy generated `fixture-44100-2-0-1.mp3` to root `demo.mp3`.
2. Set a breakpoint at `audio_out_start`, before its DMA start. Run until that
   breakpoint; both PCM halves have already been primed.
3. Resolve file-static `samples` in [audio_out.c](../../bsp/audio_out.c) or the
   current linker map. Verify its full allocation is 9,216 bytes.
4. Use IAR **Debug > Memory > Save**, Intel-extended format, preserving actual
   addresses (no zero-start relocation). Save the entire allocation as HEX.
   The endpoint is inclusive: base + 9,215. Do not invoke a target function.
5. Extract exactly that address range, then compare all stereo PCM bytes:

```powershell
# Use the current map's samples base, not an address from an older image.
python -B .\tools\phase1_check.py extract .\pcm.hex --base 0x2004C000 --size 9216 --output .\pcm.bin
python -B .\tools\phase1_check.py pcm .\tests\.build\Debug\fixture-44100-2-0-1.mp3.pcm .\pcm.bin
```

The example base matches the current DMA layout but must be checked against
your current image. Extraction verifies HEX checksum, addresses, overlap, full
coverage and EOF before writing binary; missing bytes are never padded.
The reference is the original supported x86 Helix path, not the target port.
Incorrect-size or mismatching target dumps fail.

## 6. Runtime stack margins

Use a separate painted-stack/debugger run for each required workload; resetting
loses paint. No upstream kernel change is needed.

### Paint safely before the scheduler

1. Set a breakpoint on `os_start` before the first SVC launch. Run until it:
   all three task stacks and idle context must be initialized and no task run.
   Confirm task names/order are audio, reader, status in the current main.
2. Read the actual **MSP** register while halted; do not guess its value.
3. Generate ranges from the current map:

```powershell
# Replace the example MSP with the value read at this stopped startup point.
python -B .\tools\phase1_check.py stack-layout .\iar\Debug\List\SY-RTOS-MP3Player.map --msp 0x2000FF00
```

The output's `limit` and `paint_limit` are exclusive. It preserves the last
64 bytes of each task/idle stack and every live MSP byte, plus a 64-byte gap.
Abort if the actual register/ranges do not match this startup point.

4. Through IAR **Debug > Memory > Fill**, paint **only** each listed interval
   with 32-bit `0xA5A5A5A5`. Do not run target `memset` or paint running stacks.
   If using C-SPY `__fillMemory32`, its length is a count of 4-byte words,
   **not bytes**: `(paint_limit - base) / 4`. The operation is `"Copy"`.
5. Remove the startup breakpoint, then run the workload without halting until
   the measurement endpoint.

### Inspect without calling RTOS functions

At the endpoint halt once, record PC, IPSR, PSP, MSP, the current task name,
and each TCB's `saved_sp`, `stack_base`, `stack_size`.
For the active task use the actual PSP as well; `saved_sp` can be stale until
a context switch. Explain whether the halt occurred in thread or handler mode.
Verify pointers/boundaries lie inside the allocations.

Save each **full** task/idle allocation and the full MSP allocation through
Memory Save, keeping actual addresses, then extract as above using the map
bases and sizes. Use each layout entry's `preserved_bytes`:

```powershell
python -B .\tools\phase1_check.py stack .\audio-stack.bin --allocation 8192 --preserved 64
python -B .\tools\phase1_check.py stack .\reader-stack.bin --allocation 8192 --preserved 64
python -B .\tools\phase1_check.py stack .\status-stack.bin --allocation 8192 --preserved 64
python -B .\tools\phase1_check.py stack .\idle-stack.bin --allocation 8192 --preserved 64
# Use the preserved_bytes from the actual MSP layout, not the example below.
python -B .\tools\phase1_check.py stack .\msp-stack.bin --allocation 4096 --preserved 320
```

Acceptance requires intact bottom markers and at least **25% remaining**:
2 KiB of each 8 KiB task/idle stack and 1 KiB of the 4 KiB MSP.
Also retain actual pointer observations and static IAR C-chain/assembly evidence.
The basic integer context is 64 bytes, with possible alignment padding.
Nested exception frames and PendSV MSP PUSH/call overhead need separate
accounting; a surviving paint prefix is not an exhaustive overflow/nesting proof.
If margins/pointers fail, stop and investigate; do not declare them safe.

## Closing the follow-ups

Return the UART reproduction, profile inspection/logs/listening observations,
separate EOF/error results, target PCM comparison and stack/register evidence.
Each result is checked and recorded independently. Only after the four
follow-ups are supported will physical acceptance be closed; the software-only
checkpoint does not substitute for these results. Push/PR/main integration and
Phase 2 remain separate requests.

Debugger operation references:
[Memory Save](https://docs.iar.com/ewarm/9.7x/en/c-spy-debugging/memory-and-registers/reference-information-on-memory-and-registers/memory-save-dialog-box.html),
[32-bit fill word count](https://docs.iar.com/ewarm/9.7x/en/c-spy-debugging/c-spy-macros/reference-information-on-c-spy-system-macros/__fillmemory32.html).
