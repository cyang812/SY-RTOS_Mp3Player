# Embedded Audio Stress Analyzer Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Build a zero-dependency PC Python CLI (`tools/audio_stress_analyzer.py`) that batch-scans audio libraries (`MP3`, `WAV`, `AIFF`, `FLAC`, `M4A`, `APE`), computes a 5-axis embedded-player stress matrix (`IO`, `CPU`, `Art`, `Lyr`, `Edge`) and universal `T1`–`T5` MCU resource tier, evaluates pluggable device profiles (`stm32f746-disco`, `generic`, or custom JSON), runs Stage-2 deep frame profiling on Top-K candidates, and exports terminal rankings, `.m3u8` playlists, CSV/JSON reports, and copied test sets with sidecar `.lrc` files.

**Architecture:** Pure Python 3 standard-library package under `tools/audio_stress/` organized by single-responsibility modules: shared dataclasses (`models.py`), pluggable profile loader (`profiles.py`), media probes (`image_probe.py`, `lyrics_probe.py`), universal scoring & verdict engine (`scoring.py`), per-container binary parsers (`parsers/{flac,mp3,riff_aiff,m4a,ape}.py`), exporters (`export.py`), and two-stage CLI orchestrator (`cli.py` + `tools/audio_stress_analyzer.py`). Verified via `unittest` (`tests/audio_stress_test.py`) using synthetic binary fixtures.

**Tech Stack:** Python 3.10+ standard library only (`struct`, `pathlib`, `dataclasses`, `argparse`, `json`, `csv`, `shutil`, `unicodedata`, `unittest`), Windows PowerShell verified on Python 3.14.7.

**Spec:** [2026-12-13-audio-stress-analyzer-design.md](../specs/2026-12-13-audio-stress-analyzer-design.md)

## Global Constraints

- Pure Python 3 standard library only — zero third-party packages (`no mutagen`, `no Pillow`, `no ffprobe`, `no pip install`).
- Strictly read-only on scanned source libraries; never modify, transcode, or strip source audio/lyrics files.
- Never modify external submodules (`third_party/lvgl`, `third_party/stm32cubef7`, `third_party/sy-rtos`).
- All 6 audio container families supported: `MP3`, `WAV`, `AIFF` (`.aif`/`.aiff` + `.aifc` scored universally, flagged `ext:unscanned` `FAIL` on `stm32f746-disco`), `FLAC`, `M4A` (AAC-LC & ALAC), `APE`.
- Universal 5-axis matrix (`0..100` integer each) and `T1`–`T5` MCU tiers use fixed baseline curves; profiles govern `ProfileVerdict` (`FAIL > WARN > PASS* > PASS`) and `ring_capacity_bytes` for runway calculation.
- Run tests via `python -m unittest discover -s tests -p "audio_stress_test.py" -v` (zero failures).

## Review Focus

- Zero-byte, truncated, or unreadable files inside a scanned folder must emit a per-track `FAIL` (`parse_error`) without aborting the batch scan (pinned in Task 7).
- Windows `gbk`/`cp936` stdout encoding with CJK filenames or wide characters must render without `UnicodeEncodeError` (pinned in Task 6).
- `--copy-to --flat` basename collisions across subdirectories must deterministically append `_2`, `_3`, ... identically to both audio file and matching sidecar `.lrc` without overwriting or cross-linking lyrics (pinned in Task 6).
- Malformed container box/chunk/tag sizes (`size == 0`, `size > file_size`, MP4 64-bit `largesize`, odd RIFF/AIFF pad at EOF) must terminate cleanly without infinite loops or excessive allocation (pinned in Tasks 3, 4, and 5).
- Sidecar `.lrc` with UTF-8 BOM, CRLF endings, `[offset:±ms]`, or non-UTF-8 GBK bytes must be probed without `UnicodeDecodeError` and flag `lyr:invalid_utf8` `WARN` on `stm32f746-disco` (pinned in Task 1).

## File Structure

- Create: `tools/audio_stress/__init__.py` — Package exports and version constant.
- Create: `tools/audio_stress/models.py` — Dataclasses (`AudioMetrics`, `ArtworkMetrics`, `LyricsMetrics`, `EdgeMetrics`, `StressMatrix`, `ProfileVerdict`, `TrackReport`, `DeviceProfile`) and constants (`SUPPORTED_EXTENSIONS`, `TIER_ORDER`, `VERDICT_ORDER`).
- Create: `tools/audio_stress/profiles.py` — Built-in `stm32f746-disco` and `generic` `DeviceProfile` builders + `load_profile(spec: str) -> DeviceProfile` supporting partial JSON overrides via `"extends"`.
- Create: `tools/audio_stress/image_probe.py` — `probe_image(data: bytes, declared_mime: str = "") -> ArtworkMetrics` for JPEG (SOF0 baseline / SOF2 progressive) and PNG (`IHDR`, bit depth, dimensions, MIME mismatch).
- Create: `tools/audio_stress/lyrics_probe.py` — `probe_lyrics_bytes(raw: bytes, source: str) -> LyricsMetrics` and `probe_sidecar_lrc(audio_path: Path) -> LyricsMetrics | None`.
- Create: `tools/audio_stress/scoring.py` — `score_track(report: TrackReport, profile: DeviceProfile) -> TrackReport` implementing 5-axis scoring, compound synergy, `T1`–`T5` tiering, and profile verdicts.
- Create: `tools/audio_stress/parsers/__init__.py` — Format dispatch (`parse_stage1(path: Path) -> TrackReport`, `run_stage2(report: TrackReport) -> TrackReport`).
- Create: `tools/audio_stress/parsers/flac.py` — Stage-1 FLAC metadata parser + Stage-2 CRC-8 frame header walker (`peak_bps`, `max_frame_bytes`, `peak_at_ms`, `trailing_bytes`).
- Create: `tools/audio_stress/parsers/mp3.py` — Stage-1 ID3v2/Xing/VBRI/APEv2/ID3v1 parser + Stage-2 MPEG frame walker.
- Create: `tools/audio_stress/parsers/riff_aiff.py` — Stage-1 WAV (`RIFF`/`WAVE`) & AIFF/AIFC (`FORM`) parser + Stage-2 trailing-byte check.
- Create: `tools/audio_stress/parsers/m4a.py` — Stage-1 MP4 box/atom (`stsd`/`stsz`/`stts`/`udta`/`ilst`) parser + Stage-2 1-second `stsz` peak window & `peak_at_ms`.
- Create: `tools/audio_stress/parsers/ape.py` — Stage-1 MAC v3.97–3.99 + APEv2 parser + Stage-2 seektable peak frame & `peak_at_ms`.
- Create: `tools/audio_stress/export.py` — Terminal table renderer (CJK width-aware, encoding-safe), CSV/JSON writers, `.m3u8` generator, and `--copy-to` + sidecar `.lrc` copier.
- Create: `tools/audio_stress/cli.py` — Argument parsing, recursive discovery, Stage-1 → Stage-2 → re-score → filter/sort/select → export orchestration.
- Create: `tools/audio_stress_analyzer.py` — Thin executable CLI entrypoint delegating to `audio_stress.cli.main()`.
- Create: `tests/audio_stress_test.py` — Self-contained `unittest` suite covering all modules and end-to-end CLI workflows.

---

### Task 1: Core Models, Device Profiles, Image Probe & Lyrics Probe

**Files:**
- Create: `tools/audio_stress/__init__.py`
- Create: `tools/audio_stress/models.py`
- Create: `tools/audio_stress/profiles.py`
- Create: `tools/audio_stress/image_probe.py`
- Create: `tools/audio_stress/lyrics_probe.py`
- Test: `tests/audio_stress_test.py`

**Interfaces:**
- Consumes: Python 3 stdlib only.
- Produces:
  - `models.py`: dataclasses `AudioMetrics`, `ArtworkMetrics`, `LyricsMetrics`, `EdgeMetrics`, `StressMatrix`, `ProfileVerdict`, `TrackReport`, `DeviceProfile`; constants `SUPPORTED_EXTENSIONS = {".mp3", ".wav", ".aif", ".aiff", ".aifc", ".flac", ".m4a", ".ape"}`, `TIER_ORDER = ("T1", "T2", "T3", "T4", "T5")`, `VERDICT_ORDER = ("PASS", "PASS*", "WARN", "FAIL")`.
  - `profiles.py`: `load_profile(name_or_path: str) -> DeviceProfile` (`"stm32f746-disco"`, `"generic"`, or path to JSON with optional `"extends"`), raising `ValueError` on unknown top-level keys.
  - `image_probe.py`: `probe_image(data: bytes, declared_mime: str = "", total_bytes: int | None = None) -> ArtworkMetrics` (supports probing header prefix while recording full `total_bytes` so oversized images don't need full RAM copies).
  - `lyrics_probe.py`: `probe_lyrics_bytes(raw: bytes, source: str, encoding_hint: str = "utf8") -> LyricsMetrics`, `probe_sidecar_lrc(audio_path: Path) -> LyricsMetrics | None`, `merge_lyrics(sidecar: LyricsMetrics | None, embedded: LyricsMetrics | None) -> LyricsMetrics`.

- [ ] **Step 1: Write failing tests in `tests/audio_stress_test.py`**

```python
import json, tempfile, unittest
from pathlib import Path
import sys
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))

from audio_stress.profiles import load_profile
from audio_stress.image_probe import probe_image
from audio_stress.lyrics_probe import probe_lyrics_bytes, probe_sidecar_lrc


class Task1FoundationTests(unittest.TestCase):
    def test_profiles_builtin_and_custom_extends(self):
        f746 = load_profile("stm32f746-disco")
        self.assertEqual(f746.ring_capacity_bytes, 32768)
        self.assertEqual(f746.artwork["max_bytes"], 1310720)
        self.assertEqual(f746.artwork["max_png_dim"], 672)
        self.assertEqual(f746.artwork["max_jpeg_dim"], 2048)
        self.assertEqual(f746.lyrics["max_bytes"], 65536)
        self.assertEqual(f746.lyrics["max_lines"], 256)
        self.assertEqual(f746.codecs["flac"]["max_block_size"], 4608)
        self.assertEqual(f746.codecs["alac"]["bps"], [8, 16, 20, 24, 32])

        gen = load_profile("generic")
        self.assertEqual(gen.name, "generic")
        self.assertEqual(gen.ring_capacity_bytes, 32768)

        with tempfile.TemporaryDirectory() as td:
            p = Path(td) / "m4.json"
            p.write_text(json.dumps({
                "name": "my-m4", "extends": "stm32f746-disco",
                "ring_capacity_bytes": 16384,
                "artwork": {"max_png_dim": 320}
            }), encoding="utf-8")
            custom = load_profile(str(p))
            self.assertEqual(custom.ring_capacity_bytes, 16384)
            self.assertEqual(custom.artwork["max_png_dim"], 320)
            self.assertEqual(custom.artwork["max_jpeg_dim"], 2048)

            bad = Path(td) / "bad.json"
            bad.write_text(json.dumps({"unknown_key": 1}), encoding="utf-8")
            with self.assertRaises(ValueError):
                load_profile(str(bad))

    def test_image_probe_png_jpeg_progressive_and_mime_mismatch(self):
        # 640x640 8-bit PNG header with mislabeled MIME "image/jpeg"
        png = (b"\x89PNG\r\n\x1a\n" + b"\x00\x00\x00\x0dIHDR" +
               (640).to_bytes(4, "big") + (640).to_bytes(4, "big") +
               bytes([8, 6, 0, 0, 0]) + b"\x00\x00\x00\x00")
        m = probe_image(png, declared_mime="image/jpeg", total_bytes=680706)
        self.assertEqual((m.format, m.width, m.height, m.bit_depth, m.bytes), ("png", 640, 640, 8, 680706))
        self.assertTrue(m.mime_mismatch)

        # 16-bit PNG
        png16 = png[:24] + bytes([16]) + png[25:]
        m16 = probe_image(png16, declared_mime="image/png")
        self.assertEqual(m16.bit_depth, 16)

        # Baseline SOF0 JPEG (800x600) vs Progressive SOF2 JPEG
        jpg_base = b"\xff\xd8\xff\xc0\x00\x0b\x08" + (600).to_bytes(2, "big") + (800).to_bytes(2, "big") + b"\x03\x01\x11\x00\xff\xd9"
        mb = probe_image(jpg_base, declared_mime="image/jpeg")
        self.assertEqual((mb.format, mb.width, mb.height, mb.progressive), ("jpeg", 800, 600, False))

        jpg_prog = b"\xff\xd8\xff\xc2\x00\x0b\x08" + (600).to_bytes(2, "big") + (800).to_bytes(2, "big") + b"\x03\x01\x11\x00\xff\xd9"
        mp = probe_image(jpg_prog, declared_mime="image/jpeg")
        self.assertTrue(mp.progressive)

    def test_lyrics_probe_bom_crlf_multitimestamp_limits_and_gbk(self):
        # UTF-8 BOM + CRLF + [offset:+150] + CJK + multi-timestamp line
        raw = "\ufeff[offset:+150]\r\n[00:01.00][01:02.50]那女孩对我说\r\n[00:05.00]Hello\r\n".encode("utf-8")
        lm = probe_lyrics_bytes(raw, source="sidecar")
        self.assertTrue(lm.valid_utf8 and lm.has_cjk and lm.has_sidecar)
        self.assertEqual(lm.expanded_entries, 3)
        self.assertEqual(lm.multi_timestamp_lines, 1)
        self.assertEqual(lm.max_timestamps_per_line, 2)

        # Review Focus #5: non-UTF-8 GBK .lrc must not raise UnicodeDecodeError
        with tempfile.TemporaryDirectory() as td:
            audio = Path(td) / "song.flac"
            audio.write_bytes(b"")
            (Path(td) / "song.lrc").write_bytes("[00:01.00]中文歌词\r\n".encode("gbk"))
            sidecar = probe_sidecar_lrc(audio)
            self.assertIsNotNone(sidecar)
            self.assertFalse(sidecar.valid_utf8)

        # >16 timestamps on one line and >1024 B line detection
        many_ts = ("".join(f"[00:{i:02d}.00]" for i in range(17)) + "x\n").encode("utf-8")
        lm_ts = probe_lyrics_bytes(many_ts, source="sidecar")
        self.assertEqual(lm_ts.max_timestamps_per_line, 17)
        long_line = (b"[00:01.00]" + b"a" * 1030 + b"\n")
        self.assertGreater(probe_lyrics_bytes(long_line, source="sidecar").max_line_bytes, 1024)
```

- [ ] **Step 2: Run test to verify it fails**

Run: `python -m unittest tests.audio_stress_test.Task1FoundationTests -v`
Expected: FAIL (`ModuleNotFoundError: No module named 'audio_stress'`)

- [ ] **Step 3: Implement `models.py`, `profiles.py`, `image_probe.py`, `lyrics_probe.py`, and `__init__.py`**

Implement each file under `tools/audio_stress/` with the exact signatures from Interfaces and all `stm32f746-disco` / `generic` / custom JSON limits from Spec Section 5.4:
- `models.py`: include `AudioMetrics.atomic_decode_block_samples` and `AudioMetrics.atomic_frame_bytes` separately from `container_frame_samples` / `max_frame_bytes` (so APE incremental decode uses `atomic_decode_block_samples=1152`, `atomic_frame_bytes=0`). Include `TrackReport.parse_error: str = ""` and `TrackReport.stage2_done: bool = False`.
- `image_probe.py`: mirror [track_metadata.c](../../../middleware/track_metadata.c) `image_dimensions()` JPEG marker loop (skip `0x01`, `0xD0..0xD8`, detect `0xC0`/`0xC2`, stop on `0xD9`/`0xDA`) and PNG `IHDR` check; detect `mime_mismatch` when `declared_mime` conflicts with sniffed magic (`"png"` vs `"jpeg"`), and track `flac_mime_non_canonical` when a FLAC `PICTURE` MIME is not exact lowercase `"image/png"` or `"image/jpeg"`.
- `lyrics_probe.py`: mirror [lyrics.c](../../../middleware/lyrics.c) UTF-8 check, UTF-8 BOM strip, `[offset:...]` skip, CRLF split, per-line byte length, and `[mm:ss(.fff)]` timestamp counting (expanding multi-timestamp lines into `expanded_entries`).

- [ ] **Step 4: Run test to verify it passes**

Run: `python -m unittest tests.audio_stress_test.Task1FoundationTests -v`
Expected: PASS (3 tests)

- [ ] **Step 5: Commit**

```bash
git add tools/audio_stress/__init__.py tools/audio_stress/models.py tools/audio_stress/profiles.py tools/audio_stress/image_probe.py tools/audio_stress/lyrics_probe.py tests/audio_stress_test.py
git commit -m "feat(tools): add audio stress analyzer models, profiles, image and lyrics probes"
```

---

### Task 2: Five-Axis Stress Matrix, Synergy, `T1`–`T5` MCU Tiering & Profile Verdict Engine

**Files:**
- Create: `tools/audio_stress/scoring.py`
- Modify: `tests/audio_stress_test.py`

**Interfaces:**
- Consumes: `models.py` (`TrackReport`, `DeviceProfile`, `StressMatrix`, `ProfileVerdict`), `profiles.py` (`load_profile`).
- Produces:
  - `scoring.py`: `score_track(report: TrackReport, profile: DeviceProfile) -> TrackReport` (populates `report.matrix` and `report.verdict` in place and returns `report`).

- [ ] **Step 1: Write failing tests in `tests/audio_stress_test.py`**

Add `Task2ScoringTests`:
- `test_uu_24bit_flac_ranks_t4_pass_star_above_mp3_t1`:
  - Synthetic `Uu`-like `TrackReport` (`flac`, 48000 Hz, 2 ch, 24-bit, `avg_bps=1575804`, `peak_bps=1882333`, `atomic_decode_block_samples=4608`, `atomic_frame_bytes=23010`, `max_frame_bytes=23010`, PNG 680,706 B `640×640` 8-bit, sidecar UTF-8 CJK `.lrc` 60 lines) under `stm32f746-disco` → assert `matrix.io >= 90`, `matrix.cpu >= 82`, `matrix.art >= 90`, `matrix.total >= 88`, `matrix.tier == "T4"`, `verdict.status == "PASS*"`.
  - Simple 128 kbps 44.1 kHz CBR MP3 without art/lyrics → assert `matrix.tier == "T1"`, `verdict.status == "PASS"`, `matrix.total <= 25`.
- `test_ape_incremental_decode_c2000_is_t3_c3000_is_t4_c4000_is_t5_fail`:
  - `APE v3990 c2000` 44.1 kHz 16-bit (`atomic_decode_block_samples=1152`, `atomic_frame_bytes=0`, `avg_bps=900000`) → assert `matrix.tier == "T3"`, `verdict.status == "PASS"`.
  - `APE v3990 c3000` → `matrix.cpu == 85`, `matrix.tier == "T4"`, `verdict.status == "PASS*"`.
  - `APE v3990 c4000` → `matrix.tier == "T5"`, `verdict.status == "FAIL"`, `"ape:compression>3000"` in reasons.
- `test_verdict_precedence_and_oversized_cover_synergy`:
  - `T4` playable 24-bit/48 kHz FLAC with `1,400,000 B` cover (`>1,310,720 B`) → assert `verdict.status == "WARN"` (precedence `FAIL > WARN > PASS* > PASS`), `"art:bytes>limit"` in reasons, `matrix.synergy_io_art == 0` (no SD-stall synergy for covers rejected from header before payload read).
  - Same track at `96000 Hz` → `matrix.tier == "T5"`, `verdict.status == "FAIL"` (`FAIL` overrides `WARN`).
- `test_generic_vs_custom_profile_universal_tier_invariance`:
  - A 32 kHz 16-bit FLAC scores identical `matrix` (`tier == "T2"`) under both `stm32f746-disco` and `generic`, while `stm32f746-disco` emits `FAIL` (`flac:rate`) and `generic` emits `PASS`.

- [ ] **Step 2: Run test to verify it fails**

Run: `python -m unittest tests.audio_stress_test.Task2ScoringTests -v`
Expected: FAIL (`ModuleNotFoundError: No module named 'audio_stress.scoring'`)

- [ ] **Step 3: Implement `score_track(report: TrackReport, profile: DeviceProfile) -> TrackReport` in `tools/audio_stress/scoring.py`**

Implement the exact formulas from Spec Sections 5.1–5.4: piecewise linear `IO` bitrate curve + ring runway bonus + `atomic_frame_bytes` burst bonus; `CPU` codec base + rate/atomic-block/channel modifiers; `Art` size + PNG/progressive/resolution scores; `Lyr` source + bytes/expanded-entries/multi-ts/encoding scores; `Edge` trailing-bytes/seek-index/leading-meta/tag-quirks/path-length scores; weighted base + `synergy_io_art` (only when `artwork.bytes <= 1310720`) + `synergy_io_cpu`; `T1`–`T5` classifier; and `FAIL > WARN > PASS* > PASS` profile verdict evaluation against `profile`.

- [ ] **Step 4: Run test to verify it passes**

Run: `python -m unittest tests.audio_stress_test.Task2ScoringTests -v`
Expected: PASS (4 tests)

- [ ] **Step 5: Commit**

```bash
git add tools/audio_stress/scoring.py tests/audio_stress_test.py
git commit -m "feat(tools): add 5-axis stress matrix scoring, T1-T5 tiering, and profile verdicts"
```

---

### Task 3: FLAC & MP3 Parsers (Stage-1 Header/Metadata + Stage-2 Deep Frame Walkers)

**Files:**
- Create: `tools/audio_stress/parsers/__init__.py`
- Create: `tools/audio_stress/parsers/flac.py`
- Create: `tools/audio_stress/parsers/mp3.py`
- Modify: `tests/audio_stress_test.py`

**Interfaces:**
- Consumes: `models.py`, `image_probe.py` (`probe_image`), `lyrics_probe.py` (`probe_lyrics_bytes`, `probe_sidecar_lrc`, `merge_lyrics`).
- Produces:
  - `parsers/flac.py`: `parse_flac_stage1(path: Path) -> TrackReport`, `scan_flac_stage2(report: TrackReport) -> TrackReport`.
  - `parsers/mp3.py`: `parse_mp3_stage1(path: Path) -> TrackReport`, `scan_mp3_stage2(report: TrackReport) -> TrackReport`.
  - `parsers/__init__.py`: `parse_stage1(path: Path) -> TrackReport`, `run_stage2(report: TrackReport) -> TrackReport` (initially wired for `.flac` and `.mp3`, extended in Tasks 4–5).

- [ ] **Step 1: Write failing tests in `tests/audio_stress_test.py`**

Add `Task3FlacMp3ParserTests` with synthetic binary fixtures written to `TemporaryDirectory`:
- `test_flac_stage1_and_stage2_peak_timestamp_and_trailing_blob`:
  - Build a valid 48 kHz 24-bit stereo FLAC (`max_block_size=4608`, `total_samples=9216`, `SEEKTABLE` with 1 point, `VORBIS_COMMENT`, `PICTURE` with 640×640 PNG `declared_mime="image/png"`, 2 valid CRC-8 FLAC frames where Frame 1 is padded larger than Frame 0, plus 1,500 B trailing non-FLAC garbage after Frame 1).
  - Stage 1: assert `sample_rate==48000`, `bits_per_sample==24`, `atomic_decode_block_samples==4608`, `artwork.format=="png"`, `artwork.width==640`, `edge.has_seek_index==True`, `edge.leading_metadata_bytes > 42`.
  - Stage 2: assert `report.stage2_done==True`, `audio.peak_bps > audio.avg_bps`, `audio.peak_at_ms == 96`, `edge.trailing_bytes == 1500`.
- `test_flac_id3_prefix_and_corrupt_block_bounds`:
  - Review Focus #4: ID3v2-prefixed FLAC sets `edge.id3_before_flac = True`; a FLAC with `block_len > file_size` terminates cleanly with `parse_error` and no hang/OOM.
- `test_mp3_stage1_and_stage2_id3v24_vbr_xing_apic_uslt_and_trailing`:
  - Build an MP3 with ID3v2.4 header (DLI `APIC` baseline JPEG, `USLT` synced lyric `[00:02.00]Line\n`), 3 valid MPEG-1 Layer III frames (128 kbps → 320 kbps → 128 kbps, with Xing header in frame 0), ID3v1 `"TAG"` footer, plus 600 B trailing garbage.
  - Stage 1: assert `sample_rate==44100`, `channels==2`, `is_vbr==True`, `edge.has_seek_index==True`, `artwork.format=="jpeg"`, `lyrics.has_embedded==True`.
  - Stage 2: assert `peak_bps >= 320000`, `peak_at_ms >= 26`, `edge.trailing_bytes == 600`.
- `test_mp3_id3v22_and_unsync_flag`:
  - ID3v2.2 header sets `edge.id3_version == 2`; ID3v2.3 with unsync flag (`0x80`) sets `edge.id3_unsync_or_ext = True`.

- [ ] **Step 2: Run test to verify it fails**

Run: `python -m unittest tests.audio_stress_test.Task3FlacMp3ParserTests -v`
Expected: FAIL (`ModuleNotFoundError: No module named 'audio_stress.parsers'`)

- [ ] **Step 3: Implement `parsers/flac.py`, `parsers/mp3.py`, and `parsers/__init__.py`**

- `flac.py`: parse `fLaC` (or detect leading `ID3`), walk metadata blocks with strict `pos + block_len <= file_size` guards, read `STREAMINFO` (including `max_frame_size`), `SEEKTABLE`, `VORBIS_COMMENT`, and `PICTURE` (read only first 4 KiB of image payload into `probe_image(..., total_bytes=data_len)` so huge covers don't allocate megabytes!). In Stage 2, scan chunked bytes from `first_frame_offset` for `0xFF 0xF8`/`0xF9` headers whose CRC-8 matches, `sample_rate`/`channels`/`bps` match `STREAMINFO`, and frame/sample number advances monotonically; measure per-frame bytes, 1-second sliding peak bitrate window + `peak_at_ms`, and bytes remaining after `frame_end >= total_samples` as `trailing_bytes`.
- `mp3.py`: parse ID3v2.2/2.3/2.4 header (flagging `v2.2` and unsync/ext `0xC0`), decode `APIC`/`USLT` frames (with ID3v2.4 DLI unwrap), strip trailing `ID3v1`/`TAG+`/`APEv2` (and parse APEv2 tags/cover/lyrics if present), locate first valid MPEG-1/2/2.5 Layer III frame + Xing/Info/VBRI header. In Stage 2, walk MPEG frames by computed frame length to measure exact `min/max/peak_bps`, `peak_at_ms`, and trailing non-MPEG bytes before trailing tags.

- [ ] **Step 4: Run test to verify it passes**

Run: `python -m unittest tests.audio_stress_test.Task3FlacMp3ParserTests -v`
Expected: PASS (4 tests)

- [ ] **Step 5: Commit**

```bash
git add tools/audio_stress/parsers/__init__.py tools/audio_stress/parsers/flac.py tools/audio_stress/parsers/mp3.py tests/audio_stress_test.py
git commit -m "feat(tools): add FLAC and MP3 Stage-1/Stage-2 binary parsers"
```

---

### Task 4: WAV & AIFF/AIFC Parsers (Stage-1 + Stage-2 Trailing Audit)

**Files:**
- Create: `tools/audio_stress/parsers/riff_aiff.py`
- Modify: `tools/audio_stress/parsers/__init__.py`
- Modify: `tests/audio_stress_test.py`

**Interfaces:**
- Consumes: `models.py`, `image_probe.py`, `lyrics_probe.py`, `parsers/mp3.py` (reuse ID3v2 block parser helper `parse_id3v2_region(fp, base_offset, limit_bytes)` for embedded `"ID3 "`/`"id3 "` chunks in WAV and AIFF!).
- Produces:
  - `parsers/riff_aiff.py`: `parse_wav_stage1(path: Path) -> TrackReport`, `parse_aiff_stage1(path: Path) -> TrackReport`, `scan_riff_aiff_stage2(report: TrackReport) -> TrackReport`.

- [ ] **Step 1: Write failing tests in `tests/audio_stress_test.py`**

Add `Task4WavAiffParserTests`:
- `test_wav_pcm24_extensible_id3_and_ieee_float_rejection`:
  - Build a 48 kHz 24-bit stereo `WAVE_FORMAT_EXTENSIBLE` WAV with `LIST/INFO`, embedded `"ID3 "` chunk containing PNG `APIC`, and 512 B trailing junk past the RIFF declared size. Assert `codec=="wav_pcm24"`, `sample_rate==48000`, `bits_per_sample==24`, `artwork.format=="png"`, `verdict.status=="PASS"` (after `score_track`), and Stage 2 reports `edge.trailing_bytes == 512`.
  - Build an IEEE float (`format_tag=3`) 48 kHz WAV → assert `codec=="wav_float"`, `score_track` emits `T5` `FAIL`.
- `test_aiff_aifc_ieee80_rate_and_aifc_extension`:
  - Build an `.aiff` file with `FORM/AIFC`, `COMM` 80-bit IEEE extended `48000 Hz`, 24-bit stereo `sowt`, `SSND`, and odd-length trailing chunk at EOF (Review Focus #4: must not loop or fail on odd pad at EOF). Assert `sample_rate==48000`, `bits_per_sample==24`, `score_track` emits `PASS`.
  - Rename/write same bytes to `.aifc` → assert `stm32f746-disco` flags `FAIL` (`ext:unscanned`) while `generic` scores normally.

- [ ] **Step 2: Run test to verify it fails**

Run: `python -m unittest tests.audio_stress_test.Task4WavAiffParserTests -v`
Expected: FAIL (`ModuleNotFoundError: No module named 'audio_stress.parsers.riff_aiff'`)

- [ ] **Step 3: Implement `parsers/riff_aiff.py` and register `.wav`/`.aif`/`.aiff`/`.aifc` in `parsers/__init__.py`**

Parse `RIFF/WAVE` chunks (`fmt `, `WAVE_FORMAT_EXTENSIBLE` subformat GUID, `data`, `LIST/INFO`, `ID3 `/`id3 `) and `FORM/AIFF|AIFC` chunks (`COMM` with 80-bit IEEE extended rate decoder, `SSND`, `ID3 `/`id3 `), enforcing strict chunk-size bounds and safe odd-byte padding (`pos + size + pad <= file_size`). Export `parse_id3v2_region` from `parsers/mp3.py` so embedded ID3 parsing stays DRY.

- [ ] **Step 4: Run test to verify it passes**

Run: `python -m unittest tests.audio_stress_test.Task4WavAiffParserTests -v`
Expected: PASS (2 tests)

- [ ] **Step 5: Commit**

```bash
git add tools/audio_stress/parsers/mp3.py tools/audio_stress/parsers/riff_aiff.py tools/audio_stress/parsers/__init__.py tests/audio_stress_test.py
git commit -m "feat(tools): add WAV and AIFF/AIFC parsers with embedded ID3 support"
```

---

### Task 5: M4A (AAC-LC / ALAC) & APE Parsers (Stage-1 + Stage-2 Peak Walkers)

**Files:**
- Create: `tools/audio_stress/parsers/m4a.py`
- Create: `tools/audio_stress/parsers/ape.py`
- Modify: `tools/audio_stress/parsers/__init__.py`
- Modify: `tests/audio_stress_test.py`

**Interfaces:**
- Consumes: `models.py`, `image_probe.py`, `lyrics_probe.py`, `parsers/mp3.py` (reuse APEv2 tag parser helper `parse_apev2_footer(fp, file_size)` for both MP3 and APE!).
- Produces:
  - `parsers/m4a.py`: `parse_m4a_stage1(path: Path) -> TrackReport`, `scan_m4a_stage2(report: TrackReport) -> TrackReport`.
  - `parsers/ape.py`: `parse_ape_stage1(path: Path) -> TrackReport`, `scan_ape_stage2(report: TrackReport) -> TrackReport`.

- [ ] **Step 1: Write failing tests in `tests/audio_stress_test.py`**

Add `Task5M4aApeParserTests`:
- `test_m4a_alac_and_aac_stsz_peak_moov_after_mdat_and_960_aac_fail`:
  - Build a synthetic `.m4a` with `ftyp`, `mdat` BEFORE `moov` (`moov_after_mdat=True`), ALAC `stsd` magic cookie (48 kHz, 2 ch, 24-bit, `frame_length=4096`), `stts` + `stsz` (12 packets where packet 8 spikes to `22,000 B`), `udta/meta/ilst` with PNG `covr` and `©lyr`.
  - Stage 1: assert `codec=="alac"`, `sample_rate==48000`, `bits_per_sample==24`, `atomic_decode_block_samples==4096`, `atomic_frame_bytes==22000`, `edge.moov_after_mdat==True`, `artwork.format=="png"`, `lyrics.has_embedded==True`.
  - Stage 2: assert `peak_bps > avg_bps`, `peak_at_ms > 0`.
  - Build an AAC-LC `.m4a` with AudioSpecificConfig `frame_len_flag=1` (960 samples) → assert `audio.aac_frame_len == 960` and `score_track(..., f746)` emits `FAIL` (`m4a:aac_960`).
  - Review Focus #4: build an `.m4a` with a box having `size == 0` and another having `size == 1` (`largesize > file_size`) → terminates cleanly without infinite loop or crash.
- `test_ape_v3990_seektable_peak_and_apev2_cover_lyrics`:
  - Build a synthetic `.ape` (MAC v3.99, `compression=3000`, `blocks_per_frame=73728`, `total_frames=3`, 44.1 kHz, 16-bit stereo, 3-entry seektable where frame 1 is largest, plus APEv2 footer with `Cover Art (Front)` JPEG and `Lyrics`).
  - Stage 1: assert `codec=="ape"`, `ape_version==3990`, `ape_compression==3000`, `atomic_decode_block_samples==1152`, `atomic_frame_bytes==0`, `artwork.format=="jpeg"`, `lyrics.has_embedded==True`.
  - Stage 2: assert `peak_bps > 0`, `peak_at_ms == int(73728 * 1000 / 44100)`.

- [ ] **Step 2: Run test to verify it fails**

Run: `python -m unittest tests.audio_stress_test.Task5M4aApeParserTests -v`
Expected: FAIL (`ModuleNotFoundError: No module named 'audio_stress.parsers.m4a'`)

- [ ] **Step 3: Implement `parsers/m4a.py`, `parsers/ape.py`, and register `.m4a`/`.ape` in `parsers/__init__.py`**

- `m4a.py`: safe MP4 box iterator handling `size == 0` (to container end), `size == 1` (64-bit `largesize`), and rejecting `size < 8` or `end > container_end`; parse `stsd` (`mp4a` → `esds` AudioSpecificConfig object type / sample rate / channels / `frame_len_flag`, `alac` → 24-byte magic cookie), `stts`, `stsz` (`max_packet_bytes` in Stage 1; exact 1-second sliding bitrate peak & `peak_at_ms` in Stage 2), `udta/meta/ilst` (`covr`, `©lyr`, text tags), and `moov` vs `mdat` offset order.
- `ape.py`: parse MAC `v3.98+` descriptor+header and `v3.97` header (`version`, `compression`, `blocks_per_frame`, `final_frame_blocks`, `total_frames`, `bps`, `channels`, `sample_rate`, seektable), set `atomic_decode_block_samples = 1152` and `atomic_frame_bytes = 0`, parse APEv2 footer via shared `parse_apev2_footer`, and compute per-frame peak bitrate & `peak_at_ms` from seektable deltas in Stage 2.

- [ ] **Step 4: Run test to verify it passes**

Run: `python -m unittest tests.audio_stress_test.Task5M4aApeParserTests -v`
Expected: PASS (2 tests)

- [ ] **Step 5: Commit**

```bash
git add tools/audio_stress/parsers/mp3.py tools/audio_stress/parsers/m4a.py tools/audio_stress/parsers/ape.py tools/audio_stress/parsers/__init__.py tests/audio_stress_test.py
git commit -m "feat(tools): add M4A (AAC-LC/ALAC) and APE parsers with Stage-2 peak walkers"
```

---

### Task 6: Exporters (Terminal Matrix Table, CSV, JSON, `.m3u8`, and `--copy-to` + Sidecar `.lrc`)

**Files:**
- Create: `tools/audio_stress/export.py`
- Modify: `tests/audio_stress_test.py`

**Interfaces:**
- Consumes: `models.py` (`TrackReport`).
- Produces:
  - `export.py`:
    - `format_table(reports: list[TrackReport], limit: int = 30, stream_encoding: str = "utf-8") -> str`
    - `write_csv(reports: list[TrackReport], path: Path) -> None`
    - `write_json(reports: list[TrackReport], path: Path, profile_name: str) -> None`
    - `copy_selected_tracks(reports: list[TrackReport], dest_dir: Path, root_dir: Path | None, flat: bool = False, overwrite: bool = False, dry_run: bool = False) -> dict[Path, Path]` (returns `src_audio -> dst_audio` map, copying matching `.lrc` sidecars alongside!)
    - `write_m3u8(reports: list[TrackReport], path: Path, path_mode: str = "auto", copied_map: dict[Path, Path] | None = None) -> None`

- [ ] **Step 1: Write failing tests in `tests/audio_stress_test.py`**

Add `Task6ExportTests`:
- `test_table_renders_cjk_and_gbk_encoding_safely`:
  - Review Focus #2: `format_table` with CJK + emoji/unencodable char (`"Uu - 那女孩对我说 \u2605.flac"`) under `stream_encoding="gbk"` produces aligned text whose `.encode("gbk")` succeeds without `UnicodeEncodeError`, and includes `T4`, `PASS*`, `IO/CPU/Art/Lyr/Edge`, and `PeakAt`.
- `test_copy_to_flat_collision_renames_audio_and_lrc_together_and_m3u8_uses_copied_posix_paths`:
  - Review Focus #3: two folders `AlbumA/01.flac` (+ `01.lrc` containing `"A"`) and `AlbumB/01.flac` (+ `01.lrc` containing `"B"`) copied with `flat=True` into `dest/`.
  - Assert `dest/01.flac` + `dest/01.lrc` (`"A"`) and `dest/01_2.flac` + `dest/01_2.lrc` (`"B"`) both exist with intact pairings.
  - Call `write_m3u8(reports, dest / "torture.m3u8", path_mode="auto", copied_map=copied)` → assert `.m3u8` starts with `#EXTM3U`, contains `#EXTINF:` lines with tier/matrix/PeakAt hints, and references `01.flac` and `01_2.flac` using `/` separators (zero backslashes!).
- `test_csv_and_json_export_roundtrip`:
  - Verify `write_csv` and `write_json` write valid UTF-8 with all 5 matrix axes, `total`, `tier`, `verdict`, `reasons`, `peak_at_ms`, and raw metrics.

- [ ] **Step 2: Run test to verify it fails**

Run: `python -m unittest tests.audio_stress_test.Task6ExportTests -v`
Expected: FAIL (`ModuleNotFoundError: No module named 'audio_stress.export'`)

- [ ] **Step 3: Implement `tools/audio_stress/export.py`**

Implement `format_table` (using `unicodedata.east_asian_width` for CJK column padding and `text.encode(stream_encoding, errors="replace").decode(stream_encoding)` safety), `write_csv`, `write_json`, `copy_selected_tracks` (preserving relative layout or `--flat` with synchronized `_2`/`_3` collision suffix on audio + sidecar `.lrc`, respecting `overwrite` and `dry_run`), and `write_m3u8` (UTF-8, `#EXTM3U`, `#EXTINF`, POSIX `/` relative paths when `path_mode="relative"` or `path_mode="auto"` with copied/same-root targets).

- [ ] **Step 4: Run test to verify it passes**

Run: `python -m unittest tests.audio_stress_test.Task6ExportTests -v`
Expected: PASS (3 tests)

- [ ] **Step 5: Commit**

```bash
git add tools/audio_stress/export.py tests/audio_stress_test.py
git commit -m "feat(tools): add stress matrix table, CSV/JSON, M3U8, and sidecar copy exporters"
```

---

### Task 7: Two-Stage CLI Orchestrator, Entrypoint & End-to-End Tests

**Files:**
- Create: `tools/audio_stress/cli.py`
- Create: `tools/audio_stress_analyzer.py`
- Modify: `tests/audio_stress_test.py`

**Interfaces:**
- Consumes: `models.py`, `profiles.py`, `parsers/__init__.py` (`parse_stage1`, `run_stage2`), `scoring.py` (`score_track`), `export.py`.
- Produces:
  - `cli.py`: `analyze_paths(paths: list[Path], profile: DeviceProfile, formats: set[str] | None, deep_top: int, sort_key: str, tiers: set[str] | None, verdicts: set[str] | None, per_format: int | None, top: int | None) -> tuple[list[TrackReport], list[TrackReport]]` (returns `(all_scanned_reports, selected_reports)`), and `main(argv: list[str] | None = None) -> int`.
  - `tools/audio_stress_analyzer.py`: runnable CLI entrypoint (`python tools\audio_stress_analyzer.py <paths...> [options]`).

- [ ] **Step 1: Write failing tests in `tests/audio_stress_test.py`**

Add `Task7CliEndToEndTests`:
- `test_two_stage_excludes_fail_from_deep_top_rescores_and_exports_all`:
  - Create a temp library containing: (a) synthetic `Uu`-like 24-bit/48 kHz/4608bs FLAC + 640×640 PNG + `.lrc`, (b) 96 kHz `T5`/`FAIL` FLAC, (c) simple 128k MP3, (d) `APE c3000`, and (e) **Review Focus #1**: a 0-byte `broken.flac` + a 12-byte truncated `corrupt.mp3`.
  - Run `main([lib_dir, "--deep-top", "1", "--per-format", "2", "--copy-to", out_dir, "--m3u8", m3u8_path, "--json", json_path, "--csv", csv_path])` → assert exit code `0`, `broken.flac` and `corrupt.mp3` appear with `FAIL` (`parse_error`) without crashing the scan, the 96 kHz `T5`/`FAIL` track did **not** steal the single `--deep-top 1` slot from the playable `Uu`-like `T4` FLAC (`stage2_done == True`, `peak_at_ms` populated on `Uu`-like FLAC!), and `--copy-to` + `.m3u8` + `.json` + `.csv` all succeeded.
- `test_cli_subprocess_entrypoint_and_dry_run`:
  - Invoke `python tools/audio_stress_analyzer.py <lib_dir> --verdict PASS* --copy-to <out_dir> --dry-run` via `subprocess.run` → assert returncode `0`, output includes `T4` and `PASS*`, and `<out_dir>` was NOT written under `--dry-run`.

- [ ] **Step 2: Run test to verify it fails**

Run: `python -m unittest tests.audio_stress_test.Task7CliEndToEndTests -v`
Expected: FAIL (`ModuleNotFoundError: No module named 'audio_stress.cli'`)

- [ ] **Step 3: Implement `tools/audio_stress/cli.py` and `tools/audio_stress_analyzer.py`**

Implement the exact 4-step pipeline from Spec Section 6.1:
1. Recursive discovery applying `--format` up front (sorted deterministically by path; ignores unreadable/missing entries gracefully via `parse_error`).
2. Stage-1 `parse_stage1()` + `score_track()` across all discovered tracks.
3. Stage-2 `--deep-top N` selection excluding `FAIL` unless user explicitly filtered for `FAIL` or `T5`; run `run_stage2()` + re-score with `score_track()`.
4. Final filter (`--tier`, `--verdict`), sort (`--sort`), select (`--per-format K`, `--top N`), print summary + formatted table, and run `--copy-to` → `--m3u8` / `--csv` / `--json`.

- [ ] **Step 4: Run full unit test suite & smoke-test CLI**

Run: `python -m unittest discover -s tests -p "audio_stress_test.py" -v`
Expected: PASS (all tests across Tasks 1–7, 0 failures)

- [ ] **Step 5: Commit**

```bash
git add tools/audio_stress/cli.py tools/audio_stress_analyzer.py tests/audio_stress_test.py
git commit -m "feat(tools): add two-stage CLI orchestrator and audio_stress_analyzer entrypoint"
```

---

## Plan Self-Review Notes

- **Spec coverage:** All 6 containers (MP3, WAV, AIFF/AIFC, FLAC, M4A AAC-LC/ALAC, APE), image probe (baseline/progressive JPEG, PNG IHDR/bit-depth/MIME mismatch), lyrics probe (`.lrc` + `USLT`/`©lyr`/APEv2, BOM/CRLF/UTF-8/expanded lines), 5-axis matrix + synergy + `T1`–`T5`, `stm32f746-disco` + `generic` + custom JSON `extends`, 2-stage `--deep-top` pipeline excluding `FAIL` by default, and all outputs (table, CSV, JSON, `.m3u8`, `--copy-to` with sidecar `.lrc` & `--flat` collision suffix) are mapped to Tasks 1–7.
- **Review Focus coverage:** All 5 high-likelihood real-world failure modes have explicit assertions pinned in Tasks 1, 3, 4, 5, 6, and 7.
- **Type & name consistency:** `TrackReport`, `DeviceProfile`, `probe_image`, `probe_lyrics_bytes`, `probe_sidecar_lrc`, `score_track`, `parse_stage1`, `run_stage2`, `format_table`, `copy_selected_tracks`, `write_m3u8`, `analyze_paths`, and `main` match identically across every task's Consumes/Produces blocks.
