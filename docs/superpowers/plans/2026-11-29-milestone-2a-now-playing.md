# Milestone 2A (Part 1) — ID3 Metadata, Playback Modes, Touch Seeking & Multi-Line Lyrics Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Add ID3v2 Title/Artist/Album + embedded `USLT` lyrics, `Seq`/`Repeat All`/`Repeat One`/`Shuffle` modes, `Xing`/`Info`/`VBRI`/CBR duration + `< 10 ms` touch seeking, and a tap-to-expand 3-line highlighted `.lrc` lyrics curtain on `Now playing`.

**Architecture:** `track_metadata.c` decodes ID3v2.3/v2.4 `TIT2`/`TPE1`/`TALB` (`ISO-8859-1`, `UTF-16` BOM, `UTF-16BE`, `UTF-8`) and `USLT` `.lrc` fallback during its single tag pass. `track_reader.c` parses `Xing`/`Info`/`VBRI`/CBR stream duration and 100-point seek TOCs without extra startup seeks, while `audio_out_reprime()` and `player.c` perform epoch-synchronized in-place ring/DMA seeks (`PLAYER_COMMAND_SEEK`) across `PLAYING`, `PAUSED`, and post-reader-EOF `DRAINING` without resetting `generation`, `played_frames`, or decoded cover art. `player_ui.c` implements Layout A on `480×272` with `Seq`/`All`/`One`/`Shuf` modes, live-preview touch seeking, and a toggleable 3-line `.lrc` curtain.

**Tech Stack:** C11, IAR EWARM `9.x` (`--fpu=None`, zero C heap), `SY-RTOS`, LVGL 9 (`RGB565`), FatFs (`_FS_REENTRANT = 0`), Helix MP3, MSVC `/W4 /WX` host suites (`tests/run-host.ps1`).

**Spec:** `docs/superpowers/specs/2026-11-29-milestone-2a-now-playing-design.md`

## Global Constraints

- `FPU = None` (`--fpu=None`): integer / fixed-point math only (`uint32_t` / `uint64_t`), zero `float` or `double`.
- Zero C heap (`__ICFEDIT_size_heap__ = 0`) and `.sdram` usage must remain `<= 0x300000` (`TrackMetadata` adds `3 × 128 = 384 B` per slot = `768 B` total, leaving `704 B` spare in `.sdram`; all other new state lives in internal SRAM1 `.bss`).
- Preserve task priorities `audio (0) > reader (1) > status (2) > ui (3) > idle` and single-owner FatFs (`player_reader_task` only).
- `PlayerDiagnostics.played_frames`, `decoded_frames`, and `dma_sequence` remain strictly monotonic within a `generation` (required by `tools/phase2_check.py`); `consumed_frames` and `duration_ms` represent the seekable media timeline.
- Existing byte-count assertions in `tests/track_reader_test.c` (`large_artwork_is_skipped_not_buffered` `bytes_read == 14`) must remain intact by capturing the stream header opportunistically from `track_read()` (falling back to an on-demand probe only if `track_get_stream_info()` / `track_seek_ms()` is called before `track_read()`).
- All host suites (`Debug` & `Release`, `/W4 /WX`) and IAR `Debug` build (`0` errors, `0` warnings) must pass.

## Review Focus

1. **Seeking during the last `32 KiB` of a track or on a `< 32 KiB` track (`reader_eof == true`):** `read_track()` must hold `FIL` open at `TRACK_EOF` (waiting on `EVENT_STOP | EVENT_SEEK`) until `stop_requested` becomes `true`, so seeking backward near the end of a track rewinds the open file instead of failing on a closed reader.
2. **Seeking while `PLAYER_PAUSED`:** Dragging and releasing the seek slider while paused must seek the stream, re-prime `samples[0..1]` with `resume_now = false`, update `consumed_frames` (so `MM:SS` and `.lrc` lyrics update immediately on screen), and remain in `PLAYER_PAUSED` until `Resume` is tapped.
3. **Long UTF-16 / UTF-8 ID3 text frames (`> 127` UTF-8 bytes):** Truncating `TIT2`/`TPE1`/`TALB` into `char[128]` must cut on a complete UTF-8 codepoint boundary (`text_utf8_valid()` remains `true`) rather than leaving a torn multi-byte UTF-8 tail or dropping the entire tag on `TEXT_NO_SPACE`.
4. **Shuffle non-repetition & `Repeat One` manual `Next`/`Prev` escape:** Entering `Shuffle` while track `K` is selected places `K` at `shuffle_order[0]` so `K` is not immediately replayed on the next advance; wrapping a shuffle cycle avoids repeating the last track of the previous cycle (`count > 1`); and in `Repeat One`, natural EOF replays `selected` while manual `Next`/`Prev` moves to `selected +/- 1`.
5. **Rapid seek slider drags & release-outside (`lift_release`):** While `seek_slider` has `LV_STATE_PRESSED`, `update()` must not overwrite the slider knob position from `consumed_frames` and must preview dragged `MM:SS` without issuing SD seeks until `LV_EVENT_RELEASED`; a second `PLAYER_COMMAND_SEEK` while one is still `command_pending` supersedes the earlier target cleanly without `"Player busy"`.

---

### Task 1: ID3v2 Text Frames (`TIT2`, `TPE1`, `TALB`) & Embedded `USLT` `.lrc` Fallback

**Files:**
- Modify: `middleware/track_metadata.h`
- Modify: `middleware/track_metadata.c`
- Test: `tests/track_metadata_test.c`

**Interfaces:**
- Consumes: `text_utf16_to_utf8()`, `text_utf8_valid()` from `middleware/text_encoding.h`; `lyrics_parse()` from `middleware/lyrics.h`.
- Produces (`middleware/track_metadata.h`):
  ```c
  #define METADATA_TEXT_CAPACITY 128U
  /* Added inside TrackMetadata: */
  char title[METADATA_TEXT_CAPACITY];
  char artist[METADATA_TEXT_CAPACITY];
  char album[METADATA_TEXT_CAPACITY];
  ```

- [ ] **Step 1: Write failing tests in `tests/track_metadata_test.c`**

Add tests in `tests/track_metadata_test.c` verifying:
1. ID3v2.3 `UTF-16LE` with BOM (`FF FE`, matching the real 68-track library: e.g. `TIT2` = `"Missing"`, `TPE1` = `"小林香織"`, `TALB` = `"Golden Best"`) and `UTF-16BE` with BOM (`FE FF`) populate `metadata.title`, `metadata.artist`, and `metadata.album` as valid UTF-8.
2. ID3v2.4 `UTF-8` (`enc = 3`, including ID3v2.4 DLI flag `0x01`), `UTF-16BE` (`enc = 2`), and `ISO-8859-1` (`enc = 0`, including `0xE9` -> `"é"` `0xC3 0xA9`) decode accurately with trailing NUL/whitespace trimmed.
3. Overlong CJK UTF-16 / UTF-8 `TIT2` (`> 128` UTF-8 bytes, e.g. `60` CJK characters = `180` UTF-8 bytes) truncates cleanly at `<= 127` bytes with `text_utf8_valid(metadata.title, strlen(metadata.title)) == true` (Review Focus #3).
4. Embedded `USLT` (`UTF-16` BOM + `"eng"` + empty descriptor + `"[00:01.00]Embedded line\n[00:02.50]Second line\n"`) populates `metadata.lyrics_result == LYRICS_OK` when no sidecar `.lrc` file exists, whereas an existing sidecar `.lrc` file takes precedence over `USLT`, and unsynchronized plain-text `USLT` leaves `metadata.lyrics_result == LYRICS_EMPTY` without error.

- [ ] **Step 2: Run `track-metadata` host test to verify RED**

Run: `& .\tests\run-host.ps1 -Suite Storage -Case track-metadata -Configuration Debug`
Expected: FAIL (`title` / `artist` / `album` not members of `TrackMetadata`).

- [ ] **Step 3: Implement `TIT2`/`TPE1`/`TALB` and `USLT` parsing in `middleware/track_metadata.h` and `middleware/track_metadata.c`**

1. Add `#define METADATA_TEXT_CAPACITY 128U` and `char title[METADATA_TEXT_CAPACITY]; char artist[METADATA_TEXT_CAPACITY]; char album[METADATA_TEXT_CAPACITY];` to `TrackMetadata` in `middleware/track_metadata.h`.
2. In `middleware/track_metadata.c`:
   - Add a helper `decode_id3_text(const uint8_t *payload, uint32_t bytes, char *out, size_t capacity)` supporting encodings `0` (`ISO-8859-1` -> UTF-8), `1` (`UTF-16` with `FF FE` / `FE FF` BOM; default LE if BOM missing), `2` (`UTF-16BE`), and `3` (`UTF-8`), converting codepoint-by-codepoint (handling UTF-16 surrogate pairs via `text_utf16_to_utf8` on small chunks or direct codepoint encoding validated by `text_utf8_valid`) so output stops cleanly at the last complete codepoint fitting in `capacity - 1U`, replacing internal `\r`/`\n`/NUL separators with `' '` and trimming leading/trailing whitespace.
   - During the single ID3v2 loop in `id3_frames()` (renamed/generalized from `artwork()`), strip the 4-byte syncsafe DLI when `header[3] == 4 && (frame[9] & 0x01U) != 0U` (rejecting unsupported encryption/compression flags `(frame[9] & ~0x01U) != 0U` on individual frames without aborting other valid frames):
     - On `"TIT2"`, `"TPE1"`, `"TALB"`: if the target field is still empty (`target[0] == '\0'`), read up to `512U` bytes of the frame payload and decode into `metadata->title` / `artist` / `album`.
     - On `"USLT"`: if `metadata->lyrics_result == LYRICS_EMPTY` (because `metadata_load()` checks the `.lrc` sidecar first, or record `uslt_offset`/`uslt_length` and load after sidecar check if sidecar was absent), skip `1`-byte encoding + `3`-byte language + NUL-terminated descriptor (`1`-byte NUL for `enc` `0`/`3`, `2`-byte aligned `00 00` for `enc` `1`/`2`), decode the remaining body into `lyrics_input` (`sizeof lyrics_input`), and call `lyrics_parse()` (if `lyrics_parse` returns `LYRICS_INVALID` because plain unsynced prose has no `[mm:ss]` tags, reset `metadata->lyrics_result = LYRICS_EMPTY`).

- [ ] **Step 4: Run `track-metadata` (`Debug` & `Release`) and IAR build to verify GREEN**

Run:
- `& .\tests\run-host.ps1 -Suite Storage -Case track-metadata -Configuration Debug`
- `& .\tests\run-host.ps1 -Suite Storage -Case track-metadata -Configuration Release`
- `& 'C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\iarbuild.exe' .\iar\SY-RTOS-MP3Player.ewp -make Debug -log warnings`
Expected: PASS (`0` errors, `0` warnings).

- [ ] **Step 5: Commit Task 1**

```powershell
git add middleware/track_metadata.h middleware/track_metadata.c tests/track_metadata_test.c
git commit -m "feat(metadata): parse ID3v2 TIT2/TPE1/TALB text frames and USLT lyrics" -m "Co-authored-by: Copilot <223556219+Copilot@users.noreply.github.com>"
```

---

### Task 2: `Xing`/`Info`/`VBRI`/CBR Stream Duration & Byte-Offset Seeking in `track_reader`

**Files:**
- Modify: `middleware/track_reader.h`
- Modify: `middleware/track_reader.c`
- Test: `tests/track_reader_test.c`

**Interfaces:**
- Consumes: `id3_audio_offset()` from `middleware/id3_skip.h`.
- Produces (`middleware/track_reader.h`):
  ```c
  typedef struct {
      uint32_t sample_rate;
      uint32_t duration_ms;
      bool seekable;
  } TrackStreamInfo;

  void track_get_stream_info(TrackStreamInfo *info);
  TrackReadResult track_seek_ms(uint32_t target_ms, uint32_t *landed_ms);
  ```

- [ ] **Step 1: Write failing tests in `tests/track_reader_test.c`**

Keep all existing tests in `tests/track_reader_test.c` untouched (including `large_artwork_is_skipped_not_buffered` `bytes_read == 14`), and add:
1. **`Xing` / `Info` header with `total_frames` + `audio_bytes` + 100-entry TOC:** Construct a valid `44100` Hz stereo `320 kbps` MPEG-1 Layer III frame (`0xFF, 0xFB, 0xE0, 0x00`) after a 10-byte ID3v2 header, with `"Info"` at offset `4 + 32 = 36`, `flags = 0x07` (`frames = 1000` -> `duration_ms = 1000 * 1152 * 1000 / 44100 = 26122 ms`, `bytes = 40000`, `toc[i]` non-linear e.g. quadratic `(i * i * 256) / 10000`). Verify `track_get_stream_info()` reports `sample_rate == 44100`, `duration_ms == 26122`, `seekable == true`, and `track_seek_ms(13061U, &landed)` seeks to the interpolated non-linear TOC byte offset (`~25%` of `40000` + `audio_offset`, proving TOC interpolation is used rather than linear 50%!).
2. **`VBRI` header:** Construct a `48000` Hz stereo frame with `"VBRI"` at offset `4 + 32 = 36`, `bytes` at `+10`, `frames = 500` at `+14` (`duration_ms = 500 * 1152 * 1000 / 48000 = 12000 ms`), and verify `track_get_stream_info()` + linear `track_seek_ms(6000U, &landed)`.
3. **Pure CBR with trailing 128-byte ID3v1 `"TAG"`:** Construct a `128 kbps` `44100` Hz CBR stream (`16,000` audio bytes = `1000 ms` + `128`-byte `"TAG"` footer) and verify `duration_ms == 1000` (ID3v1 `"TAG"` excluded when probing or clamped cleanly) and `track_seek_ms(500U, &landed)` lands at `audio_offset + 8000`.
4. **Unseekable / dummy payload safety:** On tiny 4-byte or non-MP3 payloads (`{0xFF, 0xFB, 0x90, 0}` with `audio_bytes < 417` or `0` duration, or non-MPEG `"abcd"`), `track_open()` still returns `TRACK_OK`, `track_get_stream_info()` reports `seekable == false`, and `track_seek_ms()` returns `TRACK_IO_ERROR` (`FR_INVALID_PARAMETER`) when closed or `!seekable`.

- [ ] **Step 2: Run `track-reader` host test to verify RED**

Run: `& .\tests\run-host.ps1 -Suite Storage -Case track-reader -Configuration Debug`
Expected: FAIL (`TrackStreamInfo` / `track_get_stream_info` / `track_seek_ms` undeclared).

- [ ] **Step 3: Implement MPEG-1 Layer III `Xing`/`Info`/`VBRI`/CBR parser & `track_seek_ms()` in `middleware/track_reader.h` and `middleware/track_reader.c`**

1. Add `TrackStreamInfo`, `track_get_stream_info()`, and `track_seek_ms()` to `middleware/track_reader.h`.
2. In `middleware/track_reader.c`:
   - Maintain static stream state reset on `track_open()` / `track_close()`: `audio_offset`, `audio_bytes`, `stream_probed`, `probe_used`, `probe_buf[1536]`, `TrackStreamInfo stream_info`, `has_toc`, `xing_bytes`, `toc[100]`.
   - In `track_read()`: while `!stream_probed` and initial reads start from `audio_offset`, append copied bytes into `probe_buf` up to `target = min(sizeof probe_buf, file_size - audio_offset)`; once `probe_used == target`, parse `probe_buf` and set `stream_probed = true` (zero extra `f_read` calls!).
   - Provide `ensure_stream_probed()` called by `track_get_stream_info()` and `track_seek_ms()` when `opened && !stream_probed`: saves `FSIZE_t saved = f_tell(&file)`, reads `min(sizeof probe_buf, file_size - audio_offset)` from `audio_offset` (and if pure CBR without `Xing`/`VBRI` and `file_size >= audio_offset + 128U`, checks `file_size - 128U` for `"TAG"` to trim `128U` from `audio_bytes`), restores `f_lseek(&file, saved)`, and parses `probe_buf`.
   - Parser rules (MPEG-1 Layer III `44100`/`48000` Hz sync scan within `probe_used`):
     - Standard MPEG-1 Layer III bitrate table (`0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320` kbps) and sample-rate table (`44100, 48000, 32000` — accept `44100` and `48000` matching `mp3_stream.c`).
     - Side-info size: `((hdr[3] >> 6) & 3U) == 3U ? 17U : 32U` (mono vs stereo). Check `frame + 4 + side_info` for `"Xing"` or `"Info"`, else `frame + 36` for `"VBRI"`, else CBR `((uint64_t)audio_bytes * 8000ULL) / bitrate_bps`. Set `seekable = (duration_ms > 0U && audio_bytes > 0U)`.
   - Implement `track_seek_ms()` using `Q8` TOC interpolation (`pct_q8 = ((uint64_t)clamped_ms * 25600ULL) / duration_ms`) when `has_toc` is true and linear byte scaling otherwise, clamping `byte_offset` to `[audio_offset, audio_offset + audio_bytes]` and calling `f_lseek(&file, byte_offset)`.

- [ ] **Step 4: Run `Storage` host suite (`Debug` & `Release`) and IAR build to verify GREEN**

Run:
- `& .\tests\run-host.ps1 -Suite Storage -Configuration Debug`
- `& .\tests\run-host.ps1 -Suite Storage -Configuration Release`
- `& 'C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\iarbuild.exe' .\iar\SY-RTOS-MP3Player.ewp -make Debug -log warnings`
Expected: PASS (`0` errors, `0` warnings).

- [ ] **Step 5: Commit Task 2**

```powershell
git add middleware/track_reader.h middleware/track_reader.c tests/track_reader_test.c
git commit -m "feat(reader): parse Xing/Info/VBRI/CBR duration and support ms byte seeking" -m "Co-authored-by: Copilot <223556219+Copilot@users.noreply.github.com>"
```

---

### Task 3: `audio_out_reprime()` & In-Place `PLAYER_COMMAND_SEEK` Engine Synchronization

**Files:**
- Modify: `bsp/audio_out.h`
- Modify: `bsp/audio_out.c`
- Modify: `app/player.h`
- Modify: `app/player.c`
- Test: `tests/audio_out_test.c`
- Test: `tests/player_test.c`

**Interfaces:**
- Consumes: `TrackStreamInfo`, `track_get_stream_info()`, `track_seek_ms()` from `middleware/track_reader.h`.
- Produces:
  - `bsp/audio_out.h`:
    ```c
    AudioOutResult audio_out_reprime(const int16_t *first, const int16_t *second,
                                     size_t frames_per_half, bool resume_now);
    ```
  - `app/player.h`:
    ```c
    /* Added to PlayerCommand: */
    PLAYER_COMMAND_SEEK

    /* Added to PlayerDiagnostics: */
    uint32_t duration_ms;
    bool seekable;
    ```

- [ ] **Step 1: Write failing tests in `tests/audio_out_test.c` and `tests/player_test.c`**

1. In `tests/audio_out_test.c`:
   - Verify `audio_out_reprime(pcm_a, pcm_b, PLAYER_PCM_FRAMES, true)` while `running` resets `test_audio_dma.NDTR` to `PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS * 2U`, keeps `DMA_SxFCR_FEIE == 0`, performs **zero** `HAL_SAI_DeInit` or codec resets, and preserves monotonic `audio_out_progress().sequence`.
   - Verify `audio_out_reprime(pcm_a, pcm_b, PLAYER_PCM_FRAMES, false)` after `audio_out_pause()` leaves SAI muted / paused (`SAI_xCR1_DMAEN == 0`) so a subsequent `audio_out_resume()` resumes cleanly.
2. In `tests/player_test.c`:
   - Add fake `track_get_stream_info()` (`duration_ms = 6000U`, `sample_rate = 44100U`, `seekable = true`) and `track_seek_ms()` (`file_position = target_ms * file_length / 6000U`), plus `audio_out_reprime()` stub.
   - Add scenario `"seek-active"`: while `PLAYER_PLAYING` (and also after `read_track()` has already hit `TRACK_EOF` on a short `12`-byte file — Review Focus #1!), send two back-to-back `PLAYER_COMMAND_SEEK` requests (`4000U` superseded by `2000U` — Review Focus #5), verify both return `PLAYER_CONTROL_OK`, `metadata_calls == 1U` (no metadata reload!), `diagnostics.generation == 1U`, `diagnostics.played_frames` stays strictly monotonic, `diagnostics.consumed_frames` jumps to `2000 * 44100 / 1000` + subsequent played frames, and playback completes cleanly to `PLAYER_STOPPED`.
   - Add scenario `"seek-paused"` (Review Focus #2): pause at `sequence == 1`, issue `player_request(PLAYER_COMMAND_SEEK, NULL, 3000U)`, verify `diagnostics.state == PLAYER_PAUSED` and `diagnostics.consumed_frames == 3000U * 44100U / 1000U` while paused, then `PLAYER_COMMAND_RESUME` to completion.

- [ ] **Step 2: Run `audio-out` and `player` host tests to verify RED**

Run: `& .\tests\run-host.ps1 -Suite Dma -Case audio-out -Configuration Debug`
Expected: FAIL (`audio_out_reprime` undeclared).

- [ ] **Step 3: Implement `audio_out_reprime()` and `PLAYER_COMMAND_SEEK` in `bsp/audio_out.*` and `app/player.*`**

1. In `bsp/audio_out.h` / `bsp/audio_out.c`:
   - Implement `audio_out_reprime(first, second, frames_per_half, resume_now)` per Spec §5.3 (using `HAL_SAI_DMAStop` or direct `DMA2_Stream4` `CR` disable + `HAL_SAI_Transmit_DMA` / register restart so both real STM32 DMA2 hardware and `audio_out_test.c` stubs stay consistent: specifically, mute `SAI2` + clear `SAI_xCR1_DMAEN`, stop/re-arm DMA stream to `samples` at `HALF_SAMPLES * 2U` with `FEIE` cleared, copy `first` & `second` into `samples[0..1]`, set `ownership.last_committed = sequence`, and either unmute + set `SAI_xCR1_DMAEN` when `resume_now == true` or keep `paused = true, running = false` when `resume_now == false`).
2. In `app/player.h` / `app/player.c`:
   - Add `PLAYER_COMMAND_SEEK` to `PlayerCommand` (updating the `(unsigned int)command > PLAYER_COMMAND_SEEK` validation in `player_request()`), and add `uint32_t duration_ms; bool seekable;` to `PlayerDiagnostics`.
   - Allow `PLAYER_COMMAND_SEEK` when `(state == PLAYER_PLAYING || state == PLAYER_PAUSED || state == PLAYER_DRAINING) && diagnostics.seekable`, and allow `SEEK` to supersede a pending `SEEK` in `player_request()`.
   - Add `EVENT_SEEK = 1U << 5` in `app/player.c`.
   - In `read_track()`:
     - Publish `TrackStreamInfo` (`duration_ms`, `seekable`) after the first `track_read()` chunk (and on immediate `TRACK_EOF` if `0` bytes).
     - Handle `seek_pending` (`track_seek_ms` -> reset `ring` -> update `reader_epoch = current_seek_epoch` -> `os_event_set(&events, EVENT_DATA)`).
     - On `TRACK_EOF`, ensure `metadata_loaded` runs once, set `reader_eof = true`, signal `EVENT_DATA`, and loop on `await_events(EVENT_STOP | EVENT_SEEK, OS_WAIT_FOREVER)` until `stop_requested` (if `seek_pending`, clear `reader_eof`, seek, and resume reading `value = TRACK_OK`!).
   - In `play_track()` / `active_control()`:
     - Execute `PLAYER_COMMAND_SEEK` per Spec §5.3 (`audio_out_pause` if running -> set `seek_epoch` / `seek_target_ms` / `seek_pending` -> `mp3_reset` + `input_used = 0` -> wait for `reader_epoch == seek_epoch && (buffered >= PLAYER_PREFILL_BYTES || reader_eof)` while honoring `stop_requested` or a superseding `PLAY`/`STOP` -> decode `prime[0..1]` -> `audio_out_reprime(..., !was_paused)` -> set `consumed_frames = ((uint64_t)landed_ms * stream_rate) / 1000ULL` and restore `PLAYER_PAUSED` / `PLAYER_PLAYING` / `PLAYER_DRAINING`).

- [ ] **Step 4: Run `Dma`, `Player`, and `Diagnostics` host suites (`Debug` & `Release`) and IAR build to verify GREEN**

Run:
- `& .\tests\run-host.ps1 -Suite Dma -Configuration Debug`
- `& .\tests\run-host.ps1 -Suite Player -Configuration Debug`
- `& .\tests\run-host.ps1 -Suite Player -Configuration Release`
- `& 'C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\iarbuild.exe' .\iar\SY-RTOS-MP3Player.ewp -make Debug -log warnings`
Expected: PASS (`0` errors, `0` warnings).

- [ ] **Step 5: Commit Task 3**

```powershell
git add bsp/audio_out.h bsp/audio_out.c app/player.h app/player.c tests/audio_out_test.c tests/player_test.c
git commit -m "feat(player): add click-free in-place PLAYER_COMMAND_SEEK across play/pause/EOF" -m "Co-authored-by: Copilot <223556219+Copilot@users.noreply.github.com>"
```

---

### Task 4: Layout A `Now playing` UI — ID3 Tags, Modes (`Seq`/`All`/`One`/`Shuf`), Seek Slider & 3-Line Lyrics Curtain

**Files:**
- Modify: `middleware/boot_splash.h`
- Modify: `app/player_ui.c`
- Modify: `README.md`
- Modify: `docs/phase-two-player.md`
- Test: `tests/player_ui_test.c`

**Interfaces:**
- Consumes: `TrackMetadata.title/artist/album` (Task 1), `PLAYER_COMMAND_SEEK`, `PlayerDiagnostics.duration_ms/seekable` (Task 3).
- Produces: Unchanged `app/player_ui.h` public API; updated `BOOT_SPLASH_COVER_SIZE` (`96U`) in `middleware/boot_splash.h`.

- [ ] **Step 1: Write failing tests in `tests/player_ui_test.c`**

Extend `tests/player_ui_test.c` (updating existing `click("Previous")` calls to `click("Prev")` to match the 5-button transport row, setting `player.duration_ms = 180000U; player.seekable = true;` on `PLAYER_COMMAND_PLAY` in the test stub, and handling `PLAYER_COMMAND_SEEK` by updating `player.consumed_frames = ((uint64_t)value * player.sample_rate) / 1000ULL`):
1. **ID3 Title / Artist · Album & fallback:**
   - Set `metadata.title = "Missing"`, `metadata.artist = "小林香織"`, `metadata.album = "Golden Best"`, `metadata.lyrics` with 3 lines (`1000 ms` `"Line one"`, `2000 ms` `"Hello 中文"`, `3000 ms` `"Next line"`).
   - Verify `Now playing` renders `"Missing"` and `"小林香織 · Golden Best"`; when `title`/`artist`/`album` are cleared to `""`, verify fallback to filename (`"another.mp3"`) and folder (`"0:/Album"`).
2. **3-Line Highlighted Lyrics Curtain toggle:**
   - At `consumed_frames = 2 * 44100` (`2000 ms`), verify 1-line preview shows `"Hello 中文"` while `"Line one"` is hidden.
   - Click `"Lyrics"`: verify all 3 lines (`"Line one"`, `"Hello 中文"`, `"Next line"`) are simultaneously visible on `Now playing` while Seek & Transport controls remain visible; click `"Lyrics"` again to return to the cover card.
3. **Interactive Touch Seek Slider (Review Focus #5):**
   - Verify `"00:02"` and `"03:00"` timestamps render on `Now playing`.
   - Press `seek_slider` at ~25% and drag to ~50% while holding press: verify `PLAYER_COMMAND_SEEK` has **not** been sent yet while `LV_STATE_PRESSED`, and releasing sends exactly one `PLAYER_COMMAND_SEEK` (~`90000 ms`), updating `consumed_frames` and advancing active lyrics to `"Next line"`.
4. **Playback Modes (`Seq` -> `All` -> `One` -> `Shuf`, Review Focus #4):**
   - `Seq`: EOF on track `2` (`last` track) stays `STOPPED` without wrapping.
   - Click `"Seq"` -> `"All"`: EOF on track `2` wraps to track `0`, and manual `"Prev"` on track `0` wraps to track `2`.
   - Click `"All"` -> `"One"`: natural EOF on track `0` replays track `0`, whereas manual `"Next"` advances to track `1`.
   - Click `"One"` -> `"Shuf"`: verify 3 consecutive EOF advances visit all 3 library tracks `{0, 1, 2}` without repeating any track within the 3-track cycle!

- [ ] **Step 2: Run `player-ui` host test to verify RED**

Run: `& .\tests\run-host.ps1 -Suite Ui -Case player-ui -Configuration Debug`
Expected: FAIL (`"Lyrics"` / `"Seq"` buttons, `seek_slider`, and ID3 tag labels not yet implemented).

- [ ] **Step 3: Implement Layout A, Playback Modes, Seek Slider, and 3-Line Lyrics Curtain in `app/player_ui.c` (+ docs)**

1. Update `BOOT_SPLASH_COVER_SIZE` in `middleware/boot_splash.h` from `104U` to `96U` (and adjust center-pixel coordinate in `tests/display_startup_test.c` from `52U`/`60U` to `48U`/`56U`) so the `96×96` cover card renders at crisp `1:1` `LV_SCALE_NONE` inside Layout A's `y = 6..101` top card.
2. Implement Layout A in `app/player_ui.c` per Spec §5.4:
   - Header `lyrics_toggle` button (`"Lyrics"`, shown only on `now_view`).
   - Standard card (`cover` `96×96` at `(10, 6)`, `track_title` at `(116, 4)`, `track_artist` at `(116, 38)`, clickable `lyric_preview` at `(116, 72)`) vs `lyrics_curtain` (`460×100` at `(10, 4)`, clickable to collapse, holding `lyric_prev`, `lyric_curr`, `lyric_next` populated from `index - 1`, `index`, `index + 1` of `lyrics_current()`).
   - Seek row (`time_elapsed` at `(10, 114)`, `seek_slider` `0..1000` at `(66, 120)` `348×8` with drag-preview + `LV_EVENT_RELEASED` `PLAYER_COMMAND_SEEK`, `time_total` at `(420, 114)`).
   - Transport + Mode row (`"Prev"`, `"Play"`/`"Pause"`/`"Resume"`, `"Next"`, `"Stop"`, `"Seq"`/`"All"`/`"One"`/`"Shuf"`, `"Vol %lu"`) at `y = 150`, and bottom status/volume row (`playback_status` at `(10, 192)`, `volume_slider` at `(126, 199)` `338×6`).
   - Implement `PlayMode` (`Seq`, `All`, `One`, `Shuf`) with `xorshift32` Fisher-Yates `shuffle_order[LIBRARY_MAX_TRACKS]` per Spec §5.4.
3. Update `README.md` and `docs/phase-two-player.md` briefly to document ID3v2 `TIT2`/`TPE1`/`TALB` + `USLT`, playback modes (`Seq`/`All`/`One`/`Shuf`), touch seeking (`MM:SS / MM:SS`), and the 3-line lyrics toggle.

- [ ] **Step 4: Run full Debug & Release host suites, 68 real MP3 replay, IAR Debug build, and `phase2_check.py`**

Run:
- `& .\tests\run-host.ps1 -Suite All -Configuration Debug`
- `& .\tests\run-host.ps1 -Suite All -Configuration Release`
- Replay all 68 real MP3s in `C:\Users\cyang\Desktop\MP3` through `track-metadata.exe` + `player-ui.exe`
- `& 'C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\iarbuild.exe' .\iar\SY-RTOS-MP3Player.ewp -make Debug -log warnings`
- `python .\tools\phase2_check.py stack-layout --msp 0x2000FF00 .\iar\Debug\List\SY-RTOS-MP3Player.map`
Expected: All Debug & Release suites PASS (`24/24` executables), **68 / 68** real MP3s PASS, IAR Debug build succeeds (`0` errors, `0` warnings), `.sdram` fits cleanly, and `stack-layout` PASSes.

- [ ] **Step 5: Commit Task 4**

```powershell
git add middleware/boot_splash.h tests/display_startup_test.c app/player_ui.c tests/player_ui_test.c README.md docs/phase-two-player.md
git commit -m "feat(ui): add ID3 tags, repeat/shuffle modes, touch seek bar, and 3-line lyrics" -m "Co-authored-by: Copilot <223556219+Copilot@users.noreply.github.com>"
```
