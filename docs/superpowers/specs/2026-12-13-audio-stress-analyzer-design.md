# Embedded Audio Stress Analyzer (PC Tool) — Design Specification

- **Date:** 2026-12-13
- **Status:** Approved
- **Target Location:** `tools/audio_stress/` + thin CLI entrypoint `tools/audio_stress_analyzer.py` + host unit tests `tests/audio_stress_test.py`

---

## 1. Intent & Why

Real-world audio files that trigger playback faults on embedded MCU players rarely fail because of a single parameter (e.g., high bitrate alone). As demonstrated in [2026-12-13-flac-24bit-metadata-deadline.md](../../postmortems/2026-12-13-flac-24bit-metadata-deadline.md), `Uu - 那女孩对我说 (完整版).flac` failed deterministically because **five stress dimensions compounded at once**: 48 kHz tight DMA refill budget (`17.33 ms`), 24-bit (25-bit mid-side) 64-bit LPC decode cost, 4,608-sample burst blocks (23 KiB frames), 1.58–1.88 Mbps bitrate shrinking 32 KiB ring runway to ~200 ms, and a 680 KB lossless PNG cover + `.lrc` sidecar.

This PC tool batch-scans any local music directory and produces a **generic, multi-dimensional embedded-player stress matrix** and **MCU resource tier rating (`T1`–`T5`)** for every track. Its purpose is to let a developer rapidly sift through hundreds or thousands of songs on a PC and curate targeted torture-test sets (terminal leaderboard, `.m3u8` test playlist, CSV/JSON report, and optional copied test folder with sidecar `.lrc` files) before copying media onto an SD card.

---

## 2. Goals, Non-Goals, and Anti-Goals

### Goals
- **Zero-dependency Python 3 standard library** implementation (verified on Windows Python 3.14; works cross-platform without `ffprobe`, `mutagen`, `Pillow`, or `pip install`).
- **Support all 6 firmware audio containers** (`MP3`, `WAV`, `AIFF`/`AIFC`, `FLAC`, `M4A` [AAC-LC / ALAC], `APE`) plus sidecar `.lrc`, embedded lyrics (`USLT`, `©lyr`, APEv2), and embedded album art (`JPEG` / `PNG`).
- **5-axis Stress Matrix (`0..100` per axis)** so every track's bottleneck is transparent instead of hidden behind one opaque number:
  1. `IO` — Streaming bandwidth, ring-buffer runway, and single-frame burst size
  2. `CPU` — Codec decode complexity, bit depth, sample-rate real-time deadline tightness, and block burst size
  3. `Art` — Album cover size, decode memory/CPU cost (PNG inflate vs baseline JPEG vs progressive JPEG), pixel dimensions, and MIME quirks
  4. `Lyr` — Sidecar + embedded lyrics size, line count, multi-timestamp density, and text encoding complexity
  5. `Edge` — Container edge-case traps (trailing non-audio garbage past EOF, missing seektable/Xing VBR header, huge leading metadata to skip, long/CJK paths)
- **Universal MCU Resource Tier (`T1`–`T5`)**: rates the minimum MCU class required to play a track smoothly (from low-end Cortex-M0+/M3 at `T1` up to `T4` extreme Cortex-M7 torture tests and `T5` beyond-MCU / incompatible Hi-Res or unsupported codecs).
- **Pluggable Device Profiles**: ships with two built-in profiles:
  - `stm32f746-disco` (default): mirrors the exact hard limits of this repository's firmware and emits `PASS` / `PASS*` (high-stress torture candidate) / `WARN` (visual/lyrics degraded, audio playable) / `FAIL` (audio rejected by firmware) with explicit reason codes.
  - `generic`: hardware-neutral scoring with no board-specific hard rejections, suitable for evaluating libraries across arbitrary embedded players.
  - Also supports loading a custom JSON profile via `--profile <path.json>`.
- **Actionable Outputs**:
  - Formatted terminal matrix leaderboard (sortable by total stress, any single axis, or tier, and filterable by format / tier / profile verdict)
  - `.m3u8` test playlist export (`--m3u8 <path>`, UTF-8 with relative or absolute paths, optional `--top N`, `--per-format K`, `--exclude-fail`)
  - Optional file export (`--copy-to <dir>`) copying the selected top tracks **together with their matching sidecar `.lrc` files** (preserving flat or relative layout, never overwriting silently unless `--overwrite`)
  - Optional machine-readable reports (`--json <path>`, `--csv <path>`).

### Non-Goals
- Full PCM audio decoding or audio quality / loudness / clipping analysis.
- Compiling or executing the firmware's C decoders on the host (explicitly rejected in favor of zero-dependency pure Python; host C testing remains in `tests\run-host.ps1`).
- Modifying, transcoding, or stripping tags/artwork from source audio files (tool is strictly read-only on the scanned library).

### Anti-Goals
- **False-positive "high stress" dominated by unplayable files:** A 192 kHz / 6-channel FLAC must be clearly separated (`T5` / `FAIL`) from a 48 kHz / 24-bit / 4608-block + 680 KB PNG track (`T4` / `PASS*`), so test curation does not waste SD card slots on tracks the board is expected to reject.
- **Silent crashes on malformed real-world media:** Truncated files, weird ID3 tags, mislabeled MIME types, huge padding blocks, or unreadable files must never crash a batch scan; they must produce a per-track `PARSE_WARN`/`PARSE_ERR` note and keep scanning.
- **Multi-minute scans on large lossless collections:** Default scanning of 1,000 tracks must complete in seconds, not minutes.

---

## 3. Approaches Considered

| Approach | Description | Trade-offs | Decision |
| --- | --- | --- | --- |
| **A. Two-Stage Analyzer** | **Stage 1:** Fast header/atom/artwork/lyrics/container pass across all tracks (reads only headers/tables, a few KiB per file) → computes full 5-axis matrix & T1–T5 tier in seconds.<br>**Stage 2:** Automatic deep frame scan on Top-K highest-stress candidates (`--deep-top 20`, configurable or `0` to disable) → walks audio frames to measure exact peak bitrate, worst-case frame size, **exact peak timestamp (`PeakAt`)** for targeted `seek` testing, and exact trailing-byte audit. | Slightly more code (~150–250 extra lines for FLAC/MP3/APE/M4A frame walkers), but delivers both fast full-library scanning and exact chorus peak timestamps on the tracks that matter most. | **Selected** |
| **B. Fast Header-Only Scan** | Only Stage 1 using container headers (`STREAMINFO`, `stsz`, Xing/VBRI). | Simplest and fastest, but misses true chorus peak bitrate when `max_frame_size == 0` or VBR MP3 lacks Xing/VBRI, and cannot report `PeakAt` seek timestamps. | Rejected |
| **C. Full-Library Frame Scan** | Walk every audio frame of every file in the directory. | Exact metrics on every track, but reads tens of GB on large lossless libraries (minutes instead of seconds). | Rejected |

---

## 4. Architecture & Module Breakdown

Package structure under `tools/`:

- `tools/audio_stress_analyzer.py` — Thin CLI script invoking `tools/audio_stress/cli.py` (supports `python tools\audio_stress_analyzer.py <dir> ...`).
- `tools/audio_stress/__init__.py`
- `tools/audio_stress/models.py` — Dataclasses for `AudioMetrics`, `ArtworkMetrics`, `LyricsMetrics`, `EdgeMetrics`, `StressMatrix`, `ProfileVerdict`, `TrackReport`, and `DeviceProfile`.
- `tools/audio_stress/image_probe.py` — Pure-stdlib JPEG (SOF0 baseline vs SOF2 progressive, dimensions, marker walk matching `track_metadata.c`) and PNG (`IHDR` dimensions, bit depth <= 8, color type, RGBA/inflate memory estimate) header inspection + magic-vs-MIME mismatch detection.
- `tools/audio_stress/lyrics_probe.py` — Sidecar `.lrc` discovery & parsing plus embedded lyrics (`USLT`, `©lyr`, APEv2 `LYRICS`/`UNSYNCED LYRICS`) analysis: byte size, line count, timestamp count, multi-timestamp-per-line count, encoding (`ascii`, `utf8-cjk`, `utf16-bom`, `latin1`), and invalid-encoding checks.
- `tools/audio_stress/parsers/` — Pure-stdlib binary parsers (one focused module per family):
  - `mp3.py` — ID3v2.2/2.3/2.4 (frames, APIC, USLT, DLI flags, syncsafe sizes, tag skip size), first MPEG frame sync & header, Xing/Info/VBRI header, ID3v1/TAG+/APEv2 trailing tag stripping, trailing non-audio blob detection, and Stage-2 MP3 frame walker (VBR min/max/peak bitrate, peak timestamp, frame count).
  - `flac.py` — `fLaC` magic, `STREAMINFO` (`min/max_block_size`, `min/max_frame_size`, `sample_rate`, `channels`, `bps`, `total_samples`), `SEEKTABLE` point count, `VORBIS_COMMENT`, `PICTURE` blocks, total leading metadata bytes (`first_frame_offset`), and Stage-2 FLAC frame-header walker (sync `0xFFF8/F9` + CRC-8 validation to find exact peak frame bytes, peak bitrate window, peak timestamp `peak_at_ms`, variable vs fixed blocking, and exact trailing non-FLAC bytes past `total_samples`).
  - `riff_aiff.py` — WAV (`RIFF`/`WAVE`: `fmt ` including `WAVE_FORMAT_EXTENSIBLE`, `data`, `LIST/INFO`, embedded `ID3 `) and AIFF/AIFC (`FORM`/`AIFF`/`AIFC`: `COMM` with 80-bit IEEE extended rate, `SSND`, embedded `ID3 `), plus trailing-chunk / audio-byte bounds.
  - `m4a.py` — MP4 box walker (`ftyp`, `moov`→`trak`/`mdia`/`minf`/`stbl` [`stsd` `mp4a`/`alac` cookie, `stsz`, `stts`, `stco`/`co64`], `udta`→`meta`→`ilst` [`©nam`, `©ART`, `©alb`, `©lyr`, `covr`], `mdat` position relative to `moov` [fast-start vs moov-at-end]). Since `stsz` holds every packet size in a compact table, even Stage 1 or Stage 2 computes exact max packet size, peak 1-second bitrate window, and `peak_at_ms` without reading `mdat`!
  - `ape.py` — `MAC ` descriptor/header (v3.97–v3.99+, compression level `c1000..c5000`, `blocks_per_frame`, `total_frames`, `sample_rate`, `channels`, `bps`, seektable entries for exact per-frame byte sizes → exact peak frame bytes & `peak_at_ms`), plus APEv2 footer/items (`Title`, `Artist`, `Album`, `Lyrics`, `Cover Art (Front)`).
- `tools/audio_stress/profiles.py` — Built-in `stm32f746-disco` and `generic` profiles + JSON custom profile loader.
- `tools/audio_stress/scoring.py` — 5-axis scoring formulas, composite score, `T1`–`T5` MCU tier classifier, and profile verdict engine (`PASS`, `PASS*`, `WARN`, `FAIL` + reason codes).
- `tools/audio_stress/export.py` — Terminal table renderer (Unicode-aware width alignment, ASCII-safe fallback), CSV/JSON writers, `.m3u8` generator, and test-folder file + sidecar `.lrc` copier.
- `tools/audio_stress/cli.py` — Argument parsing, recursive directory traversal, two-stage orchestration, summary statistics, and exit codes.

---

## 5. Scoring Matrix & MCU Tier Specification

### 5.1 Five-Axis Matrix (`0..100` each)

Each axis is bounded to `0..100` (integer), computed from **fixed, universal embedded-MCU baseline curves** so that `IO / CPU / Art / Lyr / Edge`, `Total`, and `T1`–`T5` remain directly comparable across devices regardless of which `--profile` is selected *(design call: profiles govern `ProfileVerdict` and `ring_capacity_bytes` for runway math, never shifting the universal T1–T5 ladder)*:

1. **`IO` (Streaming Bandwidth & Ring Runway):**
   - Effective bitrate (`peak_bps` if measured in Stage 2, else `max(avg_bps, frame_burst_bps)`): piecewise linear scale — `<=128 kbps → 10`, `320 kbps → 25`, `800 kbps → 45`, `1.2 Mbps → 65`, `1.6 Mbps → 82`, `>=2.3 Mbps → 100`.
   - Ring runway penalty (`profile.ring_capacity_bytes / (effective_bps / 8)`, default `32,768 B`): bonus stress up to `+20` as runway drops below `400 ms` (`<=150 ms → +20`).
   - Atomic single-frame burst ratio (`atomic_frame_bytes / profile.ring_capacity_bytes`): up to `+15` when one atomically-decoded frame exceeds `50%` of the ring (e.g., FLAC 23 KiB / 32 KiB = 72%, or M4A packet near `28 KiB`). Incremental-decode formats (`WAV`, `AIFF`, and `APE` — whose `ape_stream.c` decodes 1,152-sample slices with a 64 B input margin rather than buffering whole 73,728-sample seek frames) set `atomic_frame_bytes = 0` so container seek-frame size does not distort `IO`.
   - Clamped to `0..100`.

2. **`CPU` (Decode Complexity & Real-Time Deadline):**
   - Base codec + bit-depth complexity:
     - `WAV/AIFF PCM 8/16-bit`: `10`, `PCM 24/32-bit / A-law / u-law / IMA-ADPCM`: `20`
     - `MP3`: `25` (VBR `+5`)
     - `M4A AAC-LC`: `38`
     - `FLAC 8/16-bit`: `42`, `FLAC 24-bit`: `64` (reflects 64-bit LPC + 25-bit mid-side)
     - `M4A ALAC 8/16-bit`: `46`, `ALAC 20/24/32-bit`: `66`
     - `APE c1000`: `55`, `c2000`: `70`, `c3000`: `85`, `c4000+`: `100`
   - Sample-rate deadline modifier: `<=32 kHz → -5`, `44.1 kHz → 0`, `48 kHz → +10` (17.33 ms guard budget), `>48 kHz (88.2/96/192 kHz) → +35`.
   - Atomic decode block-size burst modifier (uses `atomic_decode_block_samples`: `max_block_size` for FLAC, `frame_length` for ALAC, `1024`/`960` for AAC, `1152` for MP3/WAV/AIFF/incremental-APE): `<=1152 → 0`, `2048..4096 → +6`, `4097..4608 → +12`, `>4608 → +25`.
   - Channel modifier: `>2 ch → +25`.
   - Clamped to `0..100`.

3. **`Art` (Album Picture Decode & Memory/I/O Cost):**
   - No embedded art → `0`.
   - File size score: `<50 KiB → 15`, `50–200 KiB → 30`, `200–500 KiB → 50`, `500–900 KiB → 70`, `900 KiB–1.25 MiB → 85`, `>1.25 MiB → 100`.
   - Format decode memory/CPU penalty:
     - `JPEG baseline`: `+0`
     - `PNG`: `+15` (LodePNG full inflate + RGBA buffer up to 3 MiB)
     - `JPEG progressive (SOF2)` or `PNG bit_depth > 8` or unknown format: `100` (incompatible with baseline MCU decoders).
   - Resolution penalty: `<=320 px → +0`, `321–640 px → +8`, `641–1024 px → +16`, `>1024 px → +22` (for PNG `>672 px` → `>=95`).
   - Clamped to `0..100`.

4. **`Lyr` (Lyrics & Metadata Complexity):**
   - No lyrics & ASCII-only basic tags → `0..10`.
   - Presence & source: sidecar `.lrc` (`+20`, extra file open/read on SD) and/or embedded `USLT`/`©lyr`/APEv2 (`+15`).
   - Size & expanded timestamped-entry density: scales with `bytes / 65536` and `expanded_lrc_entries / 256` (matching `lyrics.c`, where multi-timestamp lines expand into multiple `LyricLine` entries up to `LYRICS_MAX_LINES = 256`; exceeding `64 KiB` or `256` expanded entries → `95..100`).
   - Multi-timestamp lines (e.g., `[00:12.00][01:24.00]chorus`) & encoding complexity (UTF-8 CJK `+10`, UTF-16 BOM / ID3v2.4 DLI `+15`, invalid UTF-8 in `.lrc` `+20`).
   - Clamped to `0..100`.

5. **`Edge` (Container Hygiene & Boundary Traps):**
   - Trailing non-audio bytes past audio EOF (`>0 B` → `+35`, `>1 KiB` → `+45`).
   - Missing seek index (`FLAC` without `SEEKTABLE` `+20`, `VBR MP3` without Xing/VBRI `+25`, `M4A` with `moov` after `mdat` `+20`).
   - Large leading metadata before first audio frame (`>256 KiB` → `+15`, `>512 KiB` → `+25`, reflecting startup skip / double-read latency).
   - Metadata/tag quirks: mislabeled artwork MIME (`+15`), ID3v2 unsync/extended header (`+15`), ID3v2.2 or ID3v2-prefixed FLAC (`+25`).
   - Long or deep CJK UTF-8 path (`utf8_bytes > 120` → `+10`, `> 255` → `+25`).
   - Clamped to `0..100`.

### 5.2 Composite Score & Interaction Synergy

Because compound stress (like `high IO + high Art` or `high CPU + high IO`) is what triggers real deadlines, the composite `Total` (`0..100`) combines weighted axes **plus a small compound-synergy bonus**:

- Weighted base: `0.30 * IO + 0.30 * CPU + 0.20 * Art + 0.10 * Lyr + 0.10 * Edge`
- Compound synergy (max `+15`, clamped to `100`):
  - **Streaming × Cover stall risk:** `min(10, round((IO * Art) / 700))` when both `IO >= 55` and `Art >= 55` **and** `artwork.bytes <= 1,310,720` *(design call: oversized `>1.25 MiB` covers are rejected from header size before SD payload read, so they still score high `Art` / trigger `WARN`, without falsely inflating active streaming-stall synergy above real 680 KB PNG covers that actually read from SD and decode through LodePNG)*.
  - **Decode × Streaming real-time risk:** `min(5, round((IO * CPU) / 1400))` when both `IO >= 65` and `CPU >= 65`.

Example sanity check on `Uu - 那女孩对我说 (完整版).flac` (48 kHz, 24-bit, 1.88 Mbps peak, 4608 bs, 23 KiB max frame, 665 KiB 640×640 PNG, `.lrc` CJK):
- `IO ≈ 95`, `CPU ≈ 86`, `Art ≈ 93`, `Lyr ≈ 45`, `Edge ≈ 25`
- Weighted base `≈ 79.9` + Synergy `(+10 + 5)` = **`Total ≈ 95` → `T4` (`PASS*`)**, immediately surfacing at the very top of playable torture-test candidates!

### 5.3 Universal MCU Resource Tiers (`T1`–`T5`)

Determined by **both** peak single-axis resource requirements and composite score (worst requirement wins; `T5` is reserved for **audio playback** requiring beyond-MCU hardware so audio-playable tracks with oversized/progressive artwork remain distinguishable via `WARN`):

- **`T5` (Beyond-MCU / SoC-Class or Incompatible Audio):** Sample rate `> 48 kHz`, channels `> 2`, `APE c4000/c5000` or `version < 3970`, `FLAC atomic_decode_block_samples > 4608`, `ALAC frame_length > 4096`, unsupported WAV/AIFF/M4A sub-codec (e.g., IEEE float WAV, HE-AAC/AC-3), or unparseable audio header.
- **`T4` (Extreme Cortex-M7 / Torture-Test Tier):** Audio is MCU-playable, and `Total >= 72` **or** (`IO >= 80` and `CPU >= 75`) **or** (`IO >= 70` and `Art >= 70` and `artwork.bytes <= 1,310,720`) **or** `CPU >= 85` (e.g., 24-bit/48 kHz 4608-block FLAC with large PNG, or APE c3000 with cover).
- **`T3` (High-Performance MCU — Cortex-M7 + SDRAM):** `Total >= 50` or `CPU >= 60` or `IO >= 60` or `Art >= 60` (e.g., 24-bit lossless, APE c1000–c2000, large PNG/JPEG covers).
- **`T2` (Mid-Range MCU — Cortex-M4, 256 KiB SRAM):** `Total >= 28` or `CPU >= 35` or `IO >= 35` or `Art >= 25` (e.g., 16-bit FLAC/ALAC, AAC-LC, VBR MP3 with JPEG cover).
- **`T1` (Low-End MCU — Cortex-M0+/M3, 64–128 KiB RAM):** Below `T2` thresholds (simple CBR MP3 / 16-bit WAV, tiny or no cover, simple/no lyrics).

### 5.4 Built-In Profiles, Custom JSON Schema, and Verdict Precedence

#### Verdict Precedence (`FAIL` > `WARN` > `PASS*` > `PASS`) *(design call)*
- **`FAIL`**: Audio playback is rejected by the active profile (or audio header is unparseable).
- **`WARN`**: Audio plays cleanly, but one or more nonfatal metadata/artwork/lyrics limits or container warnings hit (a `T4` track with an oversized cover renders as `T4` + `WARN` with explicit reason e.g. `art:png>672px`; filtering `--tier T4` includes both `PASS*` and `WARN` torture tracks, while `--verdict PASS*` selects strictly clean full-stack torture tracks).
- **`PASS*`**: No `FAIL` and no `WARN`, and `Tier == T4` (highest-priority full-stack torture-test candidate).
- **`PASS`**: No `FAIL` and no `WARN`, and `Tier in {T1, T2, T3}`.

#### Built-In `stm32f746-disco` Profile (Faithful to `middleware/` C Firmware)
Verified directly against [player_config.h](../../config/player_config.h), [decoder_sdram.h](../../middleware/decoders/decoder_sdram.h), [track_metadata.h](../../middleware/track_metadata.h), [lyrics.h](../../middleware/lyrics.h), [id3_skip.c](../../middleware/id3_skip.c), [audio_format.c](../../middleware/decoders/audio_format.c), [track_reader.c](../../middleware/track_reader.c), and `middleware/decoders/*.c`:

- **`FAIL` (audio rejected or skipped by firmware):**
  - **Extension / Path:** `.aifc` extension is ignored by [audio_format.c](../../middleware/decoders/audio_format.c) (only `.mp3`, `.wav`, `.aif`, `.aiff`, `.flac`, `.m4a`, `.ape` are scanned — `.aifc` flagged `ext:unscanned` `FAIL` on `stm32f746-disco` while still scored universally); UTF-8 path `>= 1024 B` → `FAIL`.
  - **ID3v2 Tag Framing (`id3_skip.c`):** ID3v2.2 (`major == 2`) or invalid ID3 header on MP3/APE → `FAIL` (`id3:v2.2_unsupported`); ID3v2 tag prefixed before `fLaC` → `FAIL` (`flac:id3_prefix`).
  - **`MP3`**: unsupported layer/version, `channels not in {1,2}`, or `rate not in {8,11.025,12,16,22.05,24,32,44.1,48} kHz`.
  - **`WAV`**: `channels not in {1,2}`; 16-bit PCM accepts `{8,11.025,12,16,22.05,24,32,44.1,48} kHz`; extended WAV (PCM 8/24/32, A-law, u-law, IMA-ADPCM) requires `{44.1, 48} kHz`; IEEE float (`tag=3`) or other tags → `FAIL`.
  - **`AIFF` (`.aif`/`.aiff`, including `FORM/AIFC` payload)**: `channels not in {1,2}`, `rate not in {44.1, 48} kHz`, or unsupported compression/bit depth (`NONE`/`sowt` PCM 8/16/24/32, `alaw`, `ulaw` only).
  - **`FLAC`**: `channels not in {1,2}`, `rate not in {44.1, 48} kHz`, `bps not in {8, 16, 24}`, `max_block_size < 16` or `> 4608`, or measured `max_frame_bytes > 32768`.
  - **`M4A`**: `channels not in {1,2}`, codec not AAC-LC or ALAC; AAC-LC `rate not in {16,22.05,24,32,44.1,48} kHz` or 960-sample `frame_len_flag != 0`; ALAC `rate not in {32,44.1,48} kHz`, `bps not in {8,16,20,24,32}`, or `frame_length > 4096`; `max_packet_bytes > 28672`.
  - **`APE`**: `version < 3970`, `compression > 3000`, `channels not in {1,2}`, `rate not in {32,44.1,48} kHz`, or `bps not in {8,16,24}`.
- **`WARN` (audio plays, visuals/lyrics degraded):**
  - Cover `bytes > 1,310,720`, PNG `width/height > 672` or `bit_depth > 8`, JPEG `width/height > 2048` or progressive (`SOF2`), ID3v2 unsync/extended header flags (`0xC0`), non-lowercase FLAC `PICTURE` MIME (`"image/png"` / `"image/jpeg"` exact check in `track_metadata.c`), or unknown image magic.
  - Lyrics: `.lrc` not valid UTF-8, `bytes > 65,536`, expanded timestamped LRC entries `> 256`, any line `> 1024 B`, or `> 16` timestamps on one line.

#### Built-In `generic` Profile *(design call)*
- Uses `ring_capacity_bytes = 32768` as the baseline embedded ring size, emits `FAIL` only for unparseable/corrupt audio or `T5` beyond-MCU audio, emits `WARN` for universal embedded hazards (progressive JPEG, 16-bit PNG, cover `> 1.25 MiB`, invalid UTF-8 `.lrc`), and otherwise emits `PASS*` (`T4`) or `PASS` (`T1`–`T3`).

#### Custom JSON Profile Schema (`--profile <path.json>`) *(design call)*
- Partial-override JSON object supporting `"name"` and optional `"extends": "stm32f746-disco" | "generic"` (defaults to `"generic"`):
  ```json
  {
    "name": "my-cortex-m4",
    "extends": "generic",
    "ring_capacity_bytes": 16384,
    "max_path_bytes": 256,
    "artwork": { "max_bytes": 524288, "max_png_dim": 320, "max_jpeg_dim": 1024, "allow_progressive_jpeg": false },
    "lyrics": { "max_bytes": 32768, "max_lines": 256 },
    "codecs": {
      "flac": { "rates": [44100, 48000], "bps": [8, 16], "max_block_size": 4096, "max_frame_bytes": 16384 }
    }
  }
  ```
- Unknown top-level keys produce a clear CLI validation error; omitted fields inherit from `"extends"`.

---

## 6. Two-Stage Pipeline Order, CLI Interface & Outputs

### 6.1 Exact Two-Stage Pipeline Order *(design call)*

1. **Discover & Filter Formats:** Recursively collect supported audio files under `<paths...>` (applying `--format` filter up front so excluded formats are not even opened).
2. **Stage 1 (Fast Header/Matrix Pass):** For every collected file, read headers/tags/artwork-header/lyrics (for M4A `stsz` and APE seektable, extract `max_frame_bytes` as header metadata just like FLAC `STREAMINFO.max_frame_size`, deferring 1-second peak bitrate window & `peak_at_ms` to Stage 2 for cross-format symmetry). Score the initial 5-axis matrix, `Total`, `Tier`, and `ProfileVerdict`.
3. **Stage 2 (`--deep-top N`, default `20`; `0` disables; `-1` scans all):**
   - Candidate pool excludes `FAIL` tracks by default so unplayable Hi-Res `T5` files never starve playable `T4` candidates of deep scan slots (unless the user explicitly passed `--verdict FAIL` or `--tier T5`).
   - Select the Top-N candidates sorted by `--sort` (default `total`), run deep frame walkers (FLAC frame headers + CRC-8, MP3 frame headers, M4A `stsz`/`stts` 1 s peak window, APE seektable peak window, WAV/AIFF trailing-chunk check) to populate exact `peak_bps`, `max_frame_bytes`, `peak_at_ms`, and `trailing_bytes`.
   - **Re-score** (`IO`, `Edge`, `Total`, `Tier`, `ProfileVerdict`) for those Stage-2 tracks.
4. **Final Filter, Sort, Select & Export:** Apply `--tier`, `--verdict`, sort by `--sort`, apply `--per-format K` and/or `--top N`, then execute outputs in deterministic order:
   - If `--copy-to <dir>` is set, copy selected audio files + matching sidecar `.lrc` files first and record `src -> dst` mapping (under `--flat`, basename collisions deterministically append `_2`, `_3`, ... identically to both audio and `.lrc`).
   - Render terminal table, write `--csv` / `--json`, and write `--m3u8` (using copied destination paths when `--copy-to` is active!).

### 6.2 CLI Interface & Options

```text
python tools\audio_stress_analyzer.py <paths...> [options]
```

Key options:
- `--profile {stm32f746-disco,generic,<file.json>}` (default: `stm32f746-disco`)
- `--deep-top N` (default: `20`; `0` disables Stage 2; `-1` deep-scans all tracks)
- `--sort {total,io,cpu,art,lyr,edge,bitrate,cover}` (default: `total`)
- `--top N` (limit terminal display / export selection; default displays top `30`, exports all matched unless `--top` is set)
- `--per-format K` (optional balanced selection: pick up to `K` highest-stress tracks **per audio format** so your test set covers MP3, FLAC, M4A, APE, WAV, AIFF evenly!)
- `--tier T1,T2,T3,T4,T5` and `--verdict PASS,PASS*,WARN,FAIL` and `--format mp3,flac,...` filters
- `--m3u8 <file.m3u8>` + `--m3u8-paths {auto,relative,absolute}` (default `auto`: relative POSIX `/` paths when `--copy-to` is set or under the `.m3u8` directory—compatible with `middleware/playlist.c` on `0:/`—else absolute; includes `#EXTINF` comments with tier, matrix scores, and `PeakAt` seek hint)
- `--copy-to <dir>` (`--flat` or preserve relative tree, automatically copies matching sidecar `.lrc` files, deterministic `_2`/`_3` suffix on `--flat` collisions, supports `--dry-run` and `--overwrite`)
- `--csv <file.csv>` and `--json <file.json>` (full raw metrics + 5-axis scores + profile reasons)

---

## 7. Testing Strategy

Add a self-contained pure-Python unit test suite (`tests/audio_stress_test.py`) using `unittest` with synthetic in-memory/temp-dir binary fixtures covering:
- All 6 container parsers (`MP3` CBR/VBR+Xing+ID3v2.4+APIC+USLT+trailing blob, `WAV` PCM16/24/float-unsupported/RIFF-INFO/ID3, `AIFF`/`AIFC` `sowt`+IEEE80 rate, `FLAC` 16-bit vs 24-bit/48 kHz/4608bs + `PICTURE` + `VORBIS_COMMENT` + `SEEKTABLE` + Stage-2 peak timestamp & trailing blob, `M4A` AAC-LC & ALAC `stsz` peak + `covr` + `©lyr` + `moov`-after-`mdat`, `APE` c2000/c3000/c4000-fail + APEv2 cover/lyrics).
- Image probe (baseline JPEG, progressive SOF2 JPEG, 640×640 PNG, >672px PNG, 16-bit PNG, mislabeled MIME).
- Lyrics probe (sidecar `.lrc` with CJK & multi-timestamps, embedded `USLT`, >256-line / >64 KiB limit warning).
- Matrix scoring, synergy, `T1`–`T5` tier ordering (verifying a synthetic `Uu`-like 24-bit/48 kHz/4608bs/680 KB PNG FLAC ranks `T4` `PASS*` far above a simple 128k MP3 at `T1` `PASS`, and a 96 kHz FLAC ranks `T5` `FAIL`).
- CLI end-to-end: `--per-format`, `--m3u8`, `--csv`, `--json`, and `--copy-to` (verifying sidecar `.lrc` is copied alongside the audio file and malformed files do not abort batch runs).

---

## 8. Left to the Builder

- Exact internal helper function signatures within each parser module.
- Exact terminal column truncation / CJK double-width padding helper (e.g., `unicodedata.east_asian_width`) and ANSI color handling (auto-disable when redirected).
- Exact Stage-2 sampling stride or CRC-8 lookup table implementation details as long as peak frame size, peak 1-second bitrate window, `peak_at_ms`, and trailing bytes are accurately reported.
