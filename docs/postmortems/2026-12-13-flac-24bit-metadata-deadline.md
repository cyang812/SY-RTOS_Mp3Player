# Postmortem: 24-bit/48 kHz FLAC Playback Failure (`Uu - 那女孩对我说 (完整版).flac`)

- **Date:** 2026-12-13
- **Branch:** `fix/flac-24bit-metadata-deadline`
- **Target Hardware:** STM32F746G-Discovery (Cortex-M7 @ 216 MHz, `--fpu=None`, SY-RTOS, IAR EWARM 9.1)
- **Affected Track:** `0:/Uu - 那女孩对我说 (完整版).flac` (library index `75`)
- **Severity:** Reproducible 100% playback abort (`state=ERROR`) within 264 ms from start and within 72 ms on initial seek

---

## 1. Executive Summary

Playing `0:/Uu - 那女孩对我说 (完整版).flac` consistently failed with `state=ERROR` and `underrun=1`, even though both SD I/O (`sd_err=0`) and FLAC bitstream decoding (`dec_err=0`) reported zero errors.

Systematic live-hardware debugging (SerialBot UART telemetry + `mcu-debug` SWD RAM inspection + `iarbuild` command-line audit + `ielfdumparm` disassembly) uncovered **three independent, compounding root causes**:

1. **Synchronous metadata/cover I/O starved the 32 KiB compressed ring (`DEADLINE/READ:1`)**: [read_track](../../app/player.c) blocked `player_reader_task` inside [metadata_load](../../middleware/track_metadata.c) to read a 680,706 B embedded PNG cover + `.lrc` sidecar while SAI DMA was actively draining the 32 KiB ring at ~136–240 KB/s.
2. **Missing `CCAllowList` + `-Ohz` in IAR `.ewp` crippled FLAC decode throughput**: The `Decoders` group in [SY-RTOS-MP3Player.ewp](../../iar/SY-RTOS-MP3Player.ewp) omitted `CCAllowList` and used `CCOptStrategy=1` (`-Ohz`), causing IAR EWARM 9.1 to pass all seven `--no_*` optimization-disabling flags (`--no_cse --no_unroll --no_inline --no_code_motion --no_tbaa --no_clustering --no_scheduling`). Quiet 24-bit intro frames already consumed `14.59 ms` out of the `17.33 ms` 48 kHz real-time refill budget.
3. **Initial seek cleared `stream_frame_fill_target` (`DEADLINE/AUDIO_REFILL:0x80000000`)**: [flac_prepare_seek](../../middleware/decoders/flac_stream.c) reset `stream_frame_fill_target = 0` when `STREAMINFO` had not yet been parsed, causing 4,608-sample 24-bit frames (~16–23 KiB each) to be speculatively decoded and discarded 3–4 times per DMA refill.

All three root causes were fixed, covered with TDD host regression tests, and verified on live STM32F746G-Discovery hardware with zero faults across full playback, chorus seeks (up to 1.88 Mbps), natural EOF auto-advance, and post-reset reboot audits.

---

## 2. Why This Specific Song Failed (Not Just "High Bitrate")

High bitrate alone did not break playback. This track sits at the intersection of **five simultaneous stress attributes** that ordinary MP3 and 16-bit/44.1 kHz FLAC tracks rarely combine, causing all three latent firmware defects to trigger together:

| Attribute | Typical MP3 / 16-bit FLAC | `Uu - 那女孩对我说 (完整版).flac` | Impact on Firmware |
| --- | --- | --- | --- |
| **Bitrate** | MP3: 16–40 KB/s (800–2,000 ms in 32 KiB ring)<br>16-bit FLAC: ~100 KB/s (~320 ms) | **Avg 1.576 Mbps (~197 KB/s)**, intro 1.09–1.31 Mbps, **chorus peak 1.88 Mbps (~235 KB/s)** | Shrinks 32 KiB compressed ring runway to **~135–264 ms** |
| **Embedded artwork + lyrics** | Small 30–150 KB JPEG (~30–100 ms SD read) | **680,706 B (665 KiB) 640×640 PNG** + sidecar `.lrc` | Blocking SD read (167+ 4 KiB bounce-buffer DMA transfers + 2× `f_open`/`f_close`) far exceeded the ~200–264 ms ring runway |
| **Bit depth** | 16-bit (`eff_bps <= 17` → 32-bit fast LPC path) | **24-bit** (side channel `25-bit` → forced 64-bit LPC path) | Triggered out-of-line `asr64()` → `__aeabi_llsr` calls 9,216×/frame when unoptimized |
| **Sample rate** | 44.1 kHz (`26.12 ms` DMA half, **`18.87 ms`** guard budget) | **48 kHz** (`24.00 ms` DMA half, **`17.33 ms`** guard budget) | Tightens [audio_out_refill](../../bsp/audio_out.c) deadline by `1.54 ms` |
| **Block & frame size** | 1,152–4,096 samples, ~6–12 KiB/frame | **`max_block_size = 4608`** (`4 × 1152`), `max_frame_size = 23,010 B` | One burst decode of 9,216 samples must fit inside a single `17.33 ms` refill window; `fill_target = 0` after seek multiplied decode work 3–4× |

### Detailed Breakdown of the Five Compounding Factors

1. **High bitrate (1.58 Mbps average / 1.88 Mbps chorus peak) collapsed the 32 KiB ring's buffering runway:**
   - The shared compressed ring (`PLAYER_RING_CAPACITY = 32,768 B` in [player_config.h](../../config/player_config.h)) holds **800–2,000 ms** of 128–320 kbps MP3 (16–40 KB/s) and **~320 ms** of typical 16-bit/44.1 kHz FLAC (~800 kbps ≈ 100 KB/s).
   - At 1.09–1.31 Mbps in the intro (136–164 KB/s) and up to 1.88 Mbps in the chorus (235 KB/s), compounded by `stream_frame_fill_target = 23,010 B` requiring 23 KiB in `frame_buf` before starting the next frame, the 32 KiB ring could only sustain audio for **~200–264 ms** if `player_reader_task` stopped refilling it.

2. **Large 680,706 B lossless PNG cover (640×640) + sidecar `.lrc` blocked `player_reader_task` past that runway:**
   - Commit `f535da3` moved [load_current_metadata](../../app/player.c) into `read_track()`'s `if (space == 0)` branch so audio would start immediately after prefill. Most tracks only embed 30–150 KB JPEGs that read in ~30–100 ms, so the 32 KiB ring masked the blocking I/O.
   - Reading a **680,706 B** PNG through [sd_diskio.c](../../bsp/sd_diskio.c)'s 4 KiB bounce buffer (`SD_BOUNCE_BLOCKS = 8`) required **167+ sequential SD DMA transfers** (each polling `HAL_SD_GetCardState()`) plus two `f_open`/`f_close` directory lookups (`.lrc` and `.flac`). The synchronous stall greatly exceeded 264 ms, deterministically triggering `DEADLINE/READ:1` at `pos_ms=264`.

3. **24-bit depth (25-bit mid-side channel) forced the 64-bit LPC decode path:**
   - In [flac_stream.c](../../middleware/decoders/flac_stream.c), 16-bit FLAC (`eff_bps <= 17`, `order <= 12`, `qlp_prec <= 12`) takes the **32-bit integer fast LPC path**.
   - 24-bit FLAC (up to 25-bit on stereo mid-side side subframes) must take the **64-bit LPC path**. Because [SY-RTOS-MP3Player.ewp](../../iar/SY-RTOS-MP3Player.ewp) lacked `CCAllowList`, IAR compiled `flac_stream.c` with all 7 high-level optimizations disabled (`--no_inline`, `--no_unroll`, `--no_cse`, etc.), turning every sample's `asr64()` and bitstream read into nested out-of-line function calls (`BL asr64` → `BL ?Subroutine4` → `BL __aeabi_llsr` → `BL ?Subroutine4` and `BL br_read_bits` → `BL br_read_bits_le24` → `BL br_fill`).

4. **48 kHz sample rate narrowed the hard real-time refill deadline:**
   - [audio_out.c](../../bsp/audio_out.c) uses a fixed `PLAYER_PCM_FRAMES = 1152` half-buffer and reserves `REFILL_GUARD_FRAMES = 320` frames (`1152 / 4 + 32`).
   - At 44.1 kHz, the writable window is `(1152 - 320) / 44100 = 18.87 ms`; at **48 kHz**, it shrinks to **`(1152 - 320) / 48000 = 17.33 ms`**.
   - Before the fix, even quiet intro frames took `14.59 ms`—barely under `17.33 ms`, leaving almost no headroom for higher-density chorus frames.

5. **4,608-sample blocks (`max_block_size = 4608`) + 23 KiB frames concentrated work into single bursts and amplified the seek bug 3–4×:**
   - Because `4608 = 4 × 1152`, three out of four DMA refills only pop cached samples from `pcm_queue` (`~230 us`), while every fourth refill must decode all `4608 × 2 = 9,216` 24-bit samples inside a single `17.33 ms` deadline.
   - On an initial seek (`play 75 60000`), `flac_prepare_seek()` cleared `stream_frame_fill_target = 0`. Since `next_pcm()` feeds `DECODER_INPUT_CAPACITY = 4,608 B` per loop, a 16–22 KiB chorus frame triggered `try_decode_frame()` at `4.6 KiB`, `9.2 KiB`, `13.8 KiB`, and `18.4 KiB`—wasting 3–4 partial decodes inside one DMA refill and immediately tripping `AUDIO_OUT_ERROR_LATE`.

### Counterfactual Summary
- **High bitrate alone (without a large cover):** Intro would start playing, but chorus frames or initial seeks would still fail with `DEADLINE/AUDIO_REFILL` due to 24-bit + 48 kHz + 4608 blocks + missing `CCAllowList` / cleared fill target.
- **Large 680 KB cover alone (on a low-bitrate MP3):** Playback would succeed because 32 KiB of MP3 holds 800–2,000 ms—long enough to hide the blocking SD cover read.
- **All five attributes combined:** Deterministically exposed all three defects at once; fixing all three protects every high-bitrate lossless + large-cover track in the library.

---

## 3. Diagnostic Evidence Captured Before Fixing

### 3.1 Reproduction 1 — `play 75` (from `0 ms`)

UART telemetry (100% deterministic across repeated runs):

```text
[cmd] ok status state=ERROR gen=14 pending=0 completed=0 vol=56 mute=0 eq=flat route=hp pos_ms=264 dur_ms=280555 seekable=1 codec=flac fs=48000 lib=2/287 screen=1 usb=0
[mp3] state=ERROR fs=48000 ch=2 br=1089000/1314750 decoded=12 played=12672 dma=11 underrun=1 sd_err=0 dec_err=0 ring_min=0 refill_us=14533 copy_us=14 clk=216000000 refill_cycles=3139204 copy_cycles=3033
[fault] first=DEADLINE/READ:1 last=DEADLINE/READ:1 sd=0/0x0/0/0 audio=0x0/0x0
```

Live SWD RAM inspection (`mcu-debug`, `verify_flash: matched=True`, 621,876 B):

- `track_path`: `"0:/Uu - 那女孩对我说 (完整版).flac"`
- `active_stream_info`: `codec=TRACK_CODEC_FLAC`, `sample_rate=48000`, `duration_ms=280555`, `bitrate_bps=1575804`, `channels=2`, `bits_per_sample=24`, `max_block_size=4608`, `total_samples=13466652`
- `ring`: `capacity=32768`, `used=0`, `read_index=22528`, `write_index=22528`
- `pcm_count = 0`, `input_used = 0`, `frame_used = 12355`, `stream_frame_fill_target = 23010`
- **`metadata_ready = false`, `metadata_slot = 0`**, yet the inactive slot **`track_metadata[1]`** already contained:
  - `picture_result = METADATA_READY`
  - `picture_format = METADATA_PNG`
  - `picture_bytes = 680706` (`640×640`)
  - `lyrics_result = LYRICS_OK`

**Timeline proof:**
1. 3 FLAC blocks (`3 × 4608 = 13824 = 12 × 1152` samples) decoded cleanly (`decoded=12`, `played=12672` = `11 × 1152` = `264 ms`).
2. As soon as `ring` first reached `space == 0`, `player_reader_task` entered [load_current_metadata](../../app/player.c) and blocked reading `.lrc` + 680,706 B PNG into `track_metadata[1]`.
3. At `dma=11` (`264 ms`), `player_audio_task` needed Block 3, drained `ring` to `0` (`frame_used=12355 < stream_frame_fill_target=23010`), hit `progress.remaining_frames <= REFILL_GUARD`, recorded `PLAYER_ERROR_DEADLINE / PLAYER_SOURCE_READ / OS_TIMEOUT (1)`, and set `stop_requested = true`.
4. When [metadata_load](../../middleware/track_metadata.c) eventually returned after finishing `track_metadata[1]`, `stop_requested` was already `true`, leaving `metadata_ready = false`.

### 3.2 Reproduction 2 — `play 75 60000` (initial seek into chorus)

UART telemetry:

```text
[cmd] ok status state=ERROR gen=15 pending=0 completed=0 pos_ms=60072 dur_ms=280555 seekable=1 codec=flac fs=48000
[mp3] state=ERROR fs=48000 ch=2 br=1387500/1404166 decoded=5 played=3456 dma=3 underrun=1 sd_err=0 dec_err=0 ring_min=14336 refill_us=230 copy_us=13 clk=216000000 refill_cycles=49859 copy_cycles=2972
[fault] first=DEADLINE/AUDIO_REFILL:-2147483648 last=DEADLINE/AUDIO_REFILL:-2147483648 sd=0/0x0/0/0 audio=0x80000000/0x0
```

**Proof of Root Causes #2 and #3:**
- `ring_min = 14336` confirmed SD supply was **not** starved.
- `dma=1, 2` popped buffered samples from `pcm_queue` (`refill_us=230`). On `dma=3`, `pcm_count` reached `0` and `next_pcm()` had to decode the next 4,608-sample frame.
- Because `did_initial_seek` invoked `flac_prepare_seek()` before `STREAMINFO` was seen, `stream_frame_fill_target` was `0`, causing `try_decode_frame()` to run repeatedly as each 4,608 B chunk arrived (`4.6 KiB`, `9.2 KiB`, `13.8 KiB`, `18.4 KiB`).
- When `audio_out_refill()` was called after decoding finished (`decoded=5`), `audio_dma_claim()` rejected the refill (`remaining_frames <= 320`, i.e., `> 17.33 ms` elapsed) and latched `AUDIO_OUT_ERROR_LATE` (`0x80000000` = `-2147483648`).

### 3.3 Compiler & Disassembly Audit (`iarbuild -log all` + `ielfdumparm`)

Actual `iccarm.exe` invocation for `flac_stream.c` before the fix:

```text
iccarm.exe ...\flac_stream.c -o ...\Obj\Decoders
  --no_cse --no_unroll --no_inline --no_code_motion --no_tbaa --no_clustering --no_scheduling
  ... --cpu=Cortex-M7 --fpu=None --debug ... -Ohz
```

Disassembly of `iar\Debug\Obj\Decoders\flac_stream.o` confirmed:
- `br_fill`, `br_read_bits_le24`, `br_read_bits`, and `asr64` were all out-of-line `BL` calls.
- `br_fill` reloaded `br->bit_buf`, `br->bit_count`, and `br->byte_pos` from memory on every byte.
- `asr64` branched on sign and executed `BL ?Subroutine4` → `BL __aeabi_llsr` → `BL ?Subroutine4` for negative 64-bit sums on every 24-bit LPC sample.

---

## 4. Root Causes & Implemented Fixes

### Fix 1 — Cooperative Metadata Loading with Audio Ring Pumping
- **[middleware/track_metadata.h](../../middleware/track_metadata.h) & [middleware/track_metadata.c](../../middleware/track_metadata.c):**
  - Added `typedef bool (*MetadataYield)(void *context);` and `bool metadata_load_ex(const char *path, TrackMetadata *metadata, MetadataYield yield, void *context);` while keeping `metadata_load()` as a backwards-compatible wrapper passing `NULL, NULL`.
  - Sliced [read_at](../../middleware/track_metadata.c) into `METADATA_YIELD_CHUNK = 4096U` bytes (matching `SD_BOUNCE_BLOCKS * 512` in [sd_diskio.c](../../bsp/sd_diskio.c)) and invoked the yield callback before opening files and between every 4 KiB read slice.
  - On `yield()` returning `false`, set `metadata_aborted`, unwound cleanly without recording a false filesystem error (`track_note_fs_error`), and guaranteed `f_close()` on all open `FIL` handles.
- **[app/player.c](../../app/player.c):**
  - Added `pump_audio_during_metadata()` passed to `metadata_load_ex()` when `read_track()` enters `space == 0`.
  - Between every 4 KiB metadata slice, `player_reader_task` checks `stop_requested` (aborting metadata load within ~2 ms on track switch/stop), services `seek_pending` (resetting `pump->eof = false`), and refills `ring` from the already-open audio `FIL` handle (safe under single-threaded FatFs with `_FS_READONLY=1`, `_FS_TINY=0` in [ffconf.h](../../middleware/fatfs/ffconf.h)).
  - Preserves the `audio-before-metadata` instant track-switch startup contract.

### Fix 2 — Enable Full `-Ohs` in IAR `.ewp` & Optimize 24-bit FLAC Hot Loops
- **[iar/SY-RTOS-MP3Player.ewp](../../iar/SY-RTOS-MP3Player.ewp):**
  - Added `<option><name>CCAllowList</name><version>1</version><state>11111110</state></option>` and changed `CCOptStrategy` from `1` (`-Ohz`) to `2` (`-Ohs`) on the `Decoders` group in `Debug`.
  - Verified all seven `--no_*` flags disappeared from `iccarm.exe` for `flac_stream.c`, `br_fill` inlined and 4× unrolled, and zero pointer-aliasing casts exist in `middleware/decoders/`.
- **[middleware/decoders/flac_stream.c](../../middleware/decoders/flac_stream.c):**
  - Replaced branchy 64-bit `asr64()` with portable, branchless `asr64_to_s32(int64_t value, unsigned int shift)` (`(int32_t)(uint32_t)((uint64_t)value >> shift)`, mathematically exact for two's-complement 64-bit inputs and `0 <= shift < 32`, covering all valid FLAC `qlp_shift` `0..15` and 24→16 scaling shift `8`), using unsigned addition in the 64-bit LPC loop to avoid signed-overflow UB on corrupt inputs.
  - Replaced per-sample `% FLAC_PCM_QUEUE_CAPACITY` (5,760, non-power-of-2) in `try_decode_frame()` and `emit_queued_frame()` with incremental wraparound.
- **[AGENTS.md](../../AGENTS.md):**
  - Documented the exact IAR `.ewp` `-Ohs` override requirement (`CCAllowList` v1 `11111110` + `CCOptStrategy=2`) so future decoder/hot-loop overrides do not silently disable optimizations.

### Fix 3 — Preserve `stream_frame_fill_target` Across Seek / Boot-Resume
- **[middleware/decoders/flac_stream.c](../../middleware/decoders/flac_stream.c):**
  - Added `default_frame_fill_target(uint16_t max_bs, uint8_t bps, uint32_t max_frame_size)`: returns `0` for `max_bs < 2048`, clamps known `max_frame_size` to `24576`, and defaults to `24576` for 24-bit / `16384` for <=16-bit when `max_frame_size == 0`.
  - Populated `stream_frame_fill_target` in both `flac_set_stream_bounds()` and `flac_prepare_seek()` when `!streaminfo_seen` so post-seek `FLAC_STATE_FRAMES` buffers a complete frame before invoking `try_decode_frame()`. EOF short frames remain unaffected because `flac_finish()` ignores `stream_frame_fill_target`.

---

## 5. Verification Evidence

### 5.1 Host Unit Tests (MSVC C11, `/W4 /WX`)
- New TDD regression cases (confirmed **RED** before fix, **GREEN** after fix):
  - [tests/track_metadata_test.c](../../tests/track_metadata_test.c): `test_metadata_load_ex_yield_and_abort()` — 680,706 B FLAC PNG yields `>= 165` times (every 4 KiB); returning `false` on call 5 aborts with `read_bytes < 32768`, `handles == 0`, `noted_fs_errors == 0`.
  - [tests/flac_stream_test.c](../../tests/flac_stream_test.c): `test_24bit_lpc_and_seek_fill_target()` — 24-bit 48 kHz mid-side LPC with negative 64-bit sums & `qlp_shift=8`, plus post-`flac_prepare_seek` fill-target buffering assertion.
  - [tests/player_test.c](../../tests/player_test.c): `metadata-ring-pump` (16-slice metadata load consuming >32 KiB audio completes with `underruns=0`, `min_ring_bytes > 0`, `metadata_ready`) and `metadata-abort-switch` (mid-load `PLAY` aborts slice loop early and plays generation 2 cleanly).
- Full suite: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite All` → **`PASS: All/Debug.`** (all 7 suites, 46 executables).

### 5.2 On-Board Hardware Verification (STM32F746G-Discovery)
- **Build & Memory Map:** IAR `Debug` build 0 errors / 0 warnings; Flash `628,024 B` (`420.5 KiB` free), SRAM1 `14.4 KiB` free, `.sdram` `124.7 KiB` free (`>= 100 KiB` invariant preserved).
- **SWD Flash & Symbol Check:** `verify_flash` `matched=True` (`628,024 B`); live RAM confirmed `metadata_ready=true`, `metadata_slot=1`, `track_metadata[1].picture_bytes=680706` (`METADATA_READY`), `lyrics_result=LYRICS_OK`, `stream_frame_fill_target=24576`; probe detached (`busy: false`).
- **Before vs. After Live Hardware Telemetry on Track `75`:**

| Scenario / Metric | Before Fix | After Fix |
| --- | --- | --- |
| `play 75` (0 ms start) | `state=ERROR` at `pos_ms=264` (`DEADLINE/READ:1`, `ring_min=0`) | **`state=PLAYING`** past `pos_ms=29112`, `ring_min=18944 B`, `underrun=0` |
| `play 75 60000` (initial seek to chorus) | `state=ERROR` at `pos_ms=60072`, `dma=3` (`DEADLINE/AUDIO_REFILL:0x80000000`) | **`state=PLAYING`** past `pos_ms=104280`, `ring_min=9728 B`, `underrun=0` |
| Peak `refill_us` (vs. `17,333 us` 48 kHz budget) | `14,588 us` (1.31 Mbps intro) / `>17,333 us` (1.40+ Mbps chorus) | **`9,811 us`** (1.54 Mbps) / **`10,508 us`** (1.88 Mbps chorus — **~40% headroom**) |
| Live seeks (`60000`, `150000`, `276000` → EOF) | Unreachable | Seamless seeks, natural EOF completion & auto-advance to `gen=2` |
| Reader stack watermark | `1624 / 16384` | `1672 / 16384` (+48 B) |
| UI DMA2D fast path during 680 KB PNG cover | N/A (`metadata_ready=false`) | `dma2d=4115 vsync=1258` (~3.27 ops/frame), `fault=0`, `image=0` |
| Post-reset zero-fault UART audit (`serialbot-log-query`) | Repeated `DEADLINE` faults | **`matches: 0`** (across 40,547 + 5,953 audited rx entries) |

---

## 6. Durable Invariants & Prevention

1. **Never block `player_reader_task` on unbounded secondary file I/O while SAI DMA is running.** Any background SD read on `player_reader_task` (metadata, artwork, sidecar files) must either run before DMA start or yield at `<= 4 KiB` boundaries to pump `ring`, service `seek_pending`, and honor `stop_requested`.
2. **Always pair `CCOptLevel=3` with `CCAllowList` (`version=1`, `state=11111110`) and `CCOptStrategy=2` (`-Ohs`) in [SY-RTOS-MP3Player.ewp](../../iar/SY-RTOS-MP3Player.ewp)** for speed-critical decoder or pixel-loop overrides, and verify emitted `iccarm.exe` flags with `iarbuild -log all` (confirming absence of `--no_inline`, `--no_unroll`, `--no_cse`, etc.).
3. **Preserve decoder frame-buffering thresholds across seek/boot-resume paths** whenever a stream container bypasses initial header parsing (`flac_prepare_seek` before `STREAMINFO`).
