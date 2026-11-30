# Milestone 2A (Part 1) — ID3 Metadata, Playback Modes, Touch Seeking & Multi-Line Lyrics Design

- **Date:** 2026-11-29
- **Branch:** `feat/milestone-2a` (branched from `main` at `f535da3`)
- **Parent Roadmap:** `docs/superpowers/specs/2026-11-28-roadmap-and-phase1-design.md` (§3 Milestone 2A, items `#1–#4`)
- **Target:** STM32F746G-DISCO (`480×272` RGB565 LTDC, `SY-RTOS`, LVGL 9, `FPU = None`, zero C heap)

---

## 1. Intent & Why

With Phase 1 architecture, D-Cache/MPU coherency, DMA reliability, and boot/placeholder polish complete on `main`, the player still behaves like a minimal file player on `Now playing`:
1. Track identity shows raw `filename.mp3` and `0:/Folder` paths even though real MP3 libraries carry UTF-16/UTF-8 `ID3v2` `TIT2` (Title), `TPE1` (Artist), and `TALB` (Album) tags.
2. Playback only runs sequentially to the end of the library (`Sequential`), lacking `Repeat All`, `Repeat One`, and `Shuffle`.
3. `Now playing` shows elapsed `MM:SS` only, with no total track duration (`MM:SS / MM:SS`) and no way to scrub/seek within a track.
4. Synchronized `.lrc` lyrics only show a single line, with no surrounding lyric context (previous / highlighted current / next lines) and no embedded `ID3v2` `USLT` fallback when sidecar `.lrc` files are absent.

This milestone delivers items `#1–#4` of Milestone 2A in a cohesive `Now playing` + playback-engine upgrade while keeping `#5` (Folder tree browser, `.m3u8` playlists & non-volatile Favorites) cleanly scoped for Milestone 2A Part 2.

---

## 2. Goals, Non-Goals, and Anti-Goals

### Goals
- **ID3v2 Text Metadata (`#1`):** Parse ID3v2.3 and ID3v2.4 `TIT2`, `TPE1`, and `TALB` text frames across encodings `0` (`ISO-8859-1`), `1` (`UTF-16` with BOM), `2` (`UTF-16BE`), and `3` (`UTF-8`), plus embedded `USLT` `.lrc` lyrics when no `.lrc` sidecar file exists. Display `TIT2` and `TPE1 · TALB` on `Now playing` with graceful fallback to filename and folder path when tags are empty/absent.
- **Playback Modes (`#2`):** Support `Sequential`, `Repeat All`, `Repeat One`, and `Shuffle` (non-repeating Fisher-Yates cycle over `library.count`) via a `Now playing` mode button.
- **Duration & Touch Seeking (`#3`):** Parse `Xing` / `Info` / `VBRI` headers (total frames, stream bytes, 100-point TOC) with first-frame CBR + ID3v1-trimmed byte-size fallback in `track_open()`, expose `duration_ms` in `PlayerDiagnostics`, render `MM:SS / MM:SS` with an interactive LVGL seek slider, and execute click-free `< 10 ms` in-place seeks (`PLAYER_COMMAND_SEEK`) while `PLAYING`, `PAUSED`, or `DRAINING`.
- **Tap-to-Expand 3-Line `.lrc` Lyrics Curtain (`#4`):** Preserve the uncluttered cover-art `Now playing` card (cover + Title + Artist·Album + 1-line active lyric + permanent Seek slider + permanent Volume slider) and allow tapping `Lyrics` in the header or tapping the lyric preview to toggle the top card into a 3-line highlighted karaoke view (`previous`, bright `#58DBCA` `current`, `next`).

### Non-Goals
- Reading `ID3v2` tags for all 256 files during `library_scan()` (`Music library` keeps fast `< 100 ms` filename/folder directory listing).
- Directory-tree navigation, `.m3u` / `.m3u8` playlists, or persistent flash/BKPSRAM state (`Milestone 2A Part 2`).
- MPEG-2/2.5 (`22.05/24 kHz`), `32 kHz`, or `.wav` codecs (`Milestone 2B`).

### Anti-Goals
- Any floating-point arithmetic (`--fpu=None`), any C heap (`__ICFEDIT_size_heap__ = 0`), overflowing `.sdram` (`0xC0500000..0xC07FFFFF`, currently `1,472 B` free), shrinking LVGL's `4.5 MiB` cover decode pool, resetting `[mp3]` monotonic counters (`played_frames`, `decoded_frames`, `dma_sequence`) on seek (which would break `tools/phase2_check.py`), or tearing down `WM8994` / `PLLI2S` / `HAL_SAI_Init` on seek.

---

## 3. Constraints & Memory Budget

- **CPU / RTOS:** Cortex-M7 @ `216 MHz`, `FPU = None`, `audio (0) > reader (1) > status (2) > ui (3) > idle`, single-owner FatFs (`player_reader_task`).
- **Memory placement:**
  - `.sdram` has `1,472 B` spare (`0x2FFA40 / 0x300000`). Adding `char title[128]`, `char artist[128]`, and `char album[128]` (`384 B` per `TrackMetadata`, `768 B` across `track_metadata[2]`) leaves `704 B` spare in `.sdram`. All other new state (`TrackSeekIndex` `~128 B`, `shuffle_order[256]` `512 B`, UI widget pointers `~64 B`) lives in internal SRAM1 (`.bss`, `~86 KiB` free).
- **Telemetry compatibility:** `PlayerDiagnostics.played_frames`, `decoded_frames`, and `dma_sequence` remain strictly cumulative per track `generation`; `PlayerDiagnostics.consumed_frames` tracks the media timeline position (updated on seek and incremented per played DMA half) and `PlayerDiagnostics.duration_ms` reports total track duration.

---

## 4. Approaches Considered (Duration & Seeking Architecture)

1. **Selected — `track_reader` `Xing`/`Info`/`VBRI`/CBR Seek Index + In-Place Epoch Ring Flush:**
   - Parse `Xing`/`Info`/`VBRI` (`total_frames`, `audio_bytes`, `toc[100]`) + CBR fallback in `track_open()`. Keep `read_track()` alive across `TRACK_EOF` (waiting on `EVENT_STOP | EVENT_SEEK` before `track_close()`) so seeks near EOF or on `< 32 KiB` tracks still have an open `FIL`. On `PLAYER_COMMAND_SEEK`, `player_audio_task` pauses SAI2 at register level, increments `seek_epoch`, flushes `ring` + `mp3_reset()`, wakes `player_reader_task` to `f_lseek` without reloading `TrackMetadata` or invalidating decoded cover art, updates `consumed_frames`, re-primes `audio_out` (`DMA2_Stream4` reset to sample `0` of `samples[0]` while keeping `dma_sequence` monotonic), and resumes if previously playing.
2. **Rejected — Full `play_track` Stop/Restart from Byte Offset:**
   - Re-runs `HAL_SAI_DeInit` / `PLLI2S` / `audio_out_init` on every seek and either increments `generation` (re-reading `1.25 MiB` APIC cover art and flickering the UI) or requires invasive special cases across `finish_player()`.
3. **Rejected — UI-Side Bitrate Estimate Without Header Parsing:**
   - Drifts by `20–40%` on VBR MP3s and reports `00:00` total duration until frames decode.

---

## 5. Detailed Component Design

### 5.1 ID3v2 Text Frames & Embedded `USLT` Lyrics (`middleware/track_metadata.h`, `middleware/track_metadata.c`)

- **Struct additions to `TrackMetadata`:**
  ```c
  #define METADATA_TEXT_CAPACITY 128U
  char title[METADATA_TEXT_CAPACITY];
  char artist[METADATA_TEXT_CAPACITY];
  char album[METADATA_TEXT_CAPACITY];
  ```
- **Frame parsing during the single ID3v2 walk in `metadata_load()`:**
  - Support uncompressed, unencrypted ID3v2.3 and ID3v2.4 frames, stripping the 4-byte syncsafe Data Length Indicator when ID3v2.4 flag `0x01` is set (matching `APIC`).
  - **Text frames (`TIT2`, `TPE1`, `TALB`):** First non-empty occurrence wins. Decode payload after the 1-byte encoding tag (`enc = payload[0]`):
    - `0` (`ISO-8859-1`): map `0x01..0x7F` directly and `0x80..0xFF` to 2-byte UTF-8 (`U+0080..U+00FF`).
    - `1` (`UTF-16` with BOM): detect `FF FE` (LE) or `FE FF` (BE; default LE if BOM omitted), assemble `uint16_t` units, and convert via `text_utf16_to_utf8()` (truncating cleanly at the last complete UTF-8 codepoint within `127` bytes instead of failing on long tags).
    - `2` (`UTF-16BE` without BOM): assemble big-endian `uint16_t` units and convert via `text_utf16_to_utf8()` with clean UTF-8 boundary truncation.
    - `3` (`UTF-8`): copy up to `127` bytes truncated at a valid UTF-8 codepoint boundary (`text_utf8_valid()`).
    - Strip trailing NULs, `\r`, `\n`, and ASCII spaces; replace internal `\r` / `\n` / NUL separator (multi-string ID3v2.4) with `' / '` or `' '`.
  - **Embedded lyrics fallback (`USLT`):**
    - Sidecar `.lrc` file on SD remains primary (loaded first or checked first). If sidecar `.lrc` is absent (`LYRICS_EMPTY`), parse the first `USLT` frame (`1`-byte encoding + `3`-byte language + NUL-terminated content descriptor + lyric text) decoded into `lyrics_input` (`64 KiB` `.sdram` scratch already owned by `track_metadata.c`) and pass to `lyrics_parse()`. If `USLT` contains plain unsynchronized text with zero `[mm:ss]` timestamps, `lyrics_parse()` returns `LYRICS_EMPTY` gracefully without faulting.

### 5.2 Duration, `Xing`/`Info`/`VBRI`/CBR Header & Byte Seeking (`middleware/track_reader.h`, `middleware/track_reader.c`)

- **Stream seek metadata (`TrackStreamInfo`):**
  ```c
  typedef struct {
      uint32_t sample_rate;
      uint32_t duration_ms;
      bool seekable;
  } TrackStreamInfo;

  void track_get_stream_info(TrackStreamInfo *info);
  TrackReadResult track_seek_ms(uint32_t target_ms, uint32_t *landed_ms);
  ```
- **Header inspection inside `track_open()` (zero extra file opens):**
  1. Determine `audio_offset` via `id3_audio_offset()` as today.
  2. Determine `audio_end`: if `file_size >= audio_offset + 128U`, read the last 3 bytes at `file_size - 128U` (or check lazily/upfront); if `"TAG"`, `audio_end = file_size - 128U`, else `audio_end = file_size`. `audio_bytes = audio_end > audio_offset ? audio_end - audio_offset : 0U`.
  3. Read up to `1,536 B` starting at `audio_offset` into a local/static scratch buffer to locate the first valid MPEG-1 Layer III (`44100` or `48000` Hz) frame sync within `PLAYER_RESYNC_LIMIT` non-destructively, then `f_lseek(&file, audio_offset)` back so `track_read()` byte offsets remain identical to Phase 1.
  4. **Duration & seek table calculation (integer `uint64_t` math, zero float):**
     - Check side-information end offset (`32` bytes after 4-byte header for stereo MPEG-1, `17` bytes for mono) for `"Xing"` or `"Info"`:
       - Read `flags = big32(...)`. If `flags & 0x01`, `total_frames = big32(...)`. If `flags & 0x02`, `xing_bytes = big32(...)` (use if `<= audio_bytes` and `> 0`). If `flags & 0x04`, copy `toc[100]` and set `has_toc = true`.
       - `duration_ms = (uint32_t)(((uint64_t)total_frames * 1152ULL * 1000ULL) / sample_rate)`.
     - Else check offset `4 + 32` (`36` bytes after frame start) for `"VBRI"` (Fraunhofer header):
       - `vbri_bytes = big32(frame + 46)`, `total_frames = big32(frame + 50)`, `duration_ms = (uint32_t)(((uint64_t)total_frames * 1152ULL * 1000ULL) / sample_rate)` (with optional VBRI TOC or linear byte fallback).
     - Else (pure CBR without `Xing`/`Info`/`VBRI`):
       - `duration_ms = (uint32_t)(((uint64_t)audio_bytes * 8000ULL) / bitrate_bps)`.
     - If no valid MPEG-1 Layer III `44.1/48 kHz` header is found in the initial window (e.g., unit-test dummy payload `"abcdef"` or corrupt file), `duration_ms = 0`, `seekable = false`, and `track_open()` still returns `TRACK_OK` so existing decoder/empty/corrupt error classification in `player.c` works identically!
- **`track_seek_ms(target_ms, &landed_ms)`:**
  - Requires `opened && seekable && duration_ms > 0`. Clamp `target_ms` to `duration_ms`.
  - If `has_toc` (`Xing`/`Info` 100-point TOC, standard interpolation in `Q8` integer math):
    - Compute `pct_q8 = ((uint64_t)clamped_ms * 25600ULL) / duration_ms` (`0 .. 25600`, representing `0.00 .. 100.00%` in `1/256`ths).
    - `idx = pct_q8 >> 8` (`0..100`), `frac = pct_q8 & 0xFFU`.
    - `fa = idx >= 100U ? 256U : toc[idx]`, `fb = idx >= 99U ? 256U : toc[idx + 1U]`.
    - `fx_q8 = (fa << 8) + (fb - fa) * frac` (`0 .. 65536`).
    - `byte_offset = audio_offset + (uint32_t)(((uint64_t)xing_bytes * fx_q8) >> 16)`.
  - Else (linear byte interpolation):
    - `byte_offset = audio_offset + (uint32_t)(((uint64_t)audio_bytes * clamped_ms) / duration_ms)`.
  - Clamp `byte_offset` into `[audio_offset, audio_end]`, `f_lseek(&file, byte_offset)`, set `*landed_ms = clamped_ms`, and return `TRACK_OK`.

### 5.3 In-Place Seek Synchronization (`bsp/audio_out.h`, `bsp/audio_out.c`, `app/player.h`, `app/player.c`)

- **`audio_out_reprime()` (`bsp/audio_out.h`, `bsp/audio_out.c`):**
  - Add `AudioOutResult audio_out_reprime(const int16_t *first, const int16_t *second, size_t frames_per_half, bool resume_now);`
  - Valid when `sai_ready && codec_ready && (running || paused)` and `diagnostics.error_flags == 0`:
    1. Under `__disable_irq()` / `DMA2_Stream4_IRQn` disabled: mute `SAI2` (`SET_BIT(CR2, SAI_xCR2_MUTE)`), clear `SAI_xCR1_DMAEN`, disable `DMA2_Stream4` (`CLEAR_BIT(dma.Instance->CR, DMA_SxCR_EN)` with bounded wait until `EN == 0`), clear DMA2 Stream 4 flags (`HTIF4 | TCIF4 | TEIF4 | DMEIF4 | FEIF4`), reset `dma.Instance->NDTR = HALF_SAMPLES * 2U`, `memcpy` `samples[0]` and `samples[1]`, set `ownership.last_committed = sequence` (preserving monotonic `sequence`!), clear `SAI_FLAG_OVRUDR`, and re-enable `DMA2_Stream4` (`HTIE | TCIE | TEIE | DMEIE | EN`, keeping `FEIE = 0`).
    2. If `resume_now` is `true`: set `paused = false; running = true; release_cycles = DWT->CYCCNT; SET_BIT(sai.Instance->CR1, SAI_xCR1_DMAEN); CLEAR_BIT(sai.Instance->CR2, SAI_xCR2_MUTE);`.
    3. If `resume_now` is `false`: set `paused = true; running = false; pause_cycles = DWT->CYCCNT;` (stays cleanly paused at the new PCM buffer!).
- **`PlayerCommand` & `PlayerDiagnostics` (`app/player.h`, `app/player.c`):**
  - Add `PLAYER_COMMAND_SEEK` to `PlayerCommand` (`value` = `target_ms`).
  - Add `uint32_t duration_ms;` and `bool seekable;` to `PlayerDiagnostics`.
  - In `player_request()`:
    - Allow `PLAYER_COMMAND_SEEK` when `diagnostics.state` is `PLAYER_PLAYING`, `PLAYER_PAUSED`, or `PLAYER_DRAINING` and `diagnostics.seekable` is `true` (reject with `PLAYER_CONTROL_INVALID` otherwise).
    - Allow a new `PLAYER_COMMAND_SEEK` to supersede an already-pending `PLAYER_COMMAND_SEEK` (just like `PLAY` supersedes pending `PLAY`), so rapid taps never return `"Player busy"`.
  - **Reader task EOF hold & seek loop (`read_track()` in `app/player.c`):**
    - Right after `track_open()`, call `track_get_stream_info(&stream_info)` and publish `diagnostics.duration_ms` and `diagnostics.seekable` under `lock_shared()`.
    - Track `static uint32_t seek_epoch`, `static uint32_t reader_epoch`, `static uint32_t seek_target_ms`, and `static bool seek_pending`.
    - Whenever `seek_pending` is observed in `read_track()`:
      - Call `track_seek_ms(target_ms, &landed_ms)`. On I/O failure, call `reader_failed(PLAYER_SOURCE_READ, track_last_error())` and exit.
      - Under `lock_shared()`: clear `seek_pending = false`, `reader_eof = false`, `stream_buffer_init(&ring, encoded, sizeof encoded)`, set `reader_epoch = current_seek_epoch`, `seek_landed_ms = landed_ms`, and signal `EVENT_DATA`.
    - When `track_read()` returns `TRACK_EOF`:
      - Run `load_current_metadata()` once if `!metadata_loaded`.
      - Set `reader_eof = true` and signal `EVENT_DATA`.
      - Wait in `await_events(EVENT_STOP | EVENT_SEEK, OS_WAIT_FOREVER)` until either `stop_requested` becomes `true` (then break and `track_close()`) or `seek_pending` becomes `true` (then loop back and seek the open file!).
  - **Audio task execution of `PLAYER_COMMAND_SEEK` (`play_track()` in `app/player.c`):**
    - In `active_control(handled)`: accept `PLAYER_COMMAND_SEEK` both while `PLAYER_PAUSED` and at a clean `audio_out_progress().sequence == handled` point while `PLAYER_PLAYING` / `PLAYER_DRAINING`:
      1. Remember `was_paused = (state == PLAYER_PAUSED)`. If `!was_paused`, call `audio_out_pause()` so DMA stops consuming old audio immediately without underrunning during SD seek!
      2. Under `lock_shared()`: increment `seek_epoch`, set `seek_target_ms = value`, `seek_pending = true`, `reader_eof = false`, clear `ring`, and wake reader with `os_event_set(&events, EVENT_SEEK | EVENT_SPACE)`.
      3. Reset local decoder buffer: `input_used = 0; mp3_reset(); drain_target_set = false; exhausted = false;`.
      4. Wait (`10000U` ms timeout, checking `stop_requested` / `reader_error` / superseding `PLAY` or `STOP`) until `reader_epoch == seek_epoch && (stream_buffer_used(&ring) >= PLAYER_PREFILL_BYTES || reader_eof)`.
      5. Decode `prime[0]` and `prime[1]` via `next_pcm(..., false, 0)` (padding with `0` if seeking straight to the very end of the file where `PCM_END` occurs!).
      6. Call `audio_out_reprime(prime[0], prime[1], PLAYER_PCM_FRAMES, !was_paused)`, set `handled = audio_out_progress().sequence`, `valid[0] = pcm0_ready`, `valid[1] = pcm1_ready`, update `consumed_frames = ((uint64_t)landed_ms * stream_rate) / 1000ULL`, set `diagnostics.state = was_paused ? PLAYER_PAUSED : (exhausted ? PLAYER_DRAINING : PLAYER_PLAYING)`, and update `last_dma_tick = os_time_ms()`.

### 5.4 Playback Modes & Layout A `Now playing` UI (`app/player_ui.c`)

- **Playback Modes (`PlayMode`):**
  - `PLAY_MODE_SEQUENTIAL` (`"Seq"`), `PLAY_MODE_REPEAT_ALL` (`"All"`), `PLAY_MODE_REPEAT_ONE` (`"One"`), `PLAY_MODE_SHUFFLE` (`"Shuf"`).
  - Deterministic PRNG (`xorshift32` seeded from `(lv_tick_get() ^ (library.count << 16) ^ 0x9E3779B9U) | 1U`) builds `uint16_t shuffle_order[LIBRARY_MAX_TRACKS]` via Fisher-Yates.
  - When entering `PLAY_MODE_SHUFFLE` (or when `library.generation` / `library.count` changes), build a fresh permutation and swap the currently `selected` track into `shuffle_order[0]` (`shuffle_pos = 0`) so the current track is never repeated until all other `count - 1` tracks play; on wrapping past `count - 1` at EOF, re-shuffle and ensure `shuffle_order[0] != last_played` when `count > 1`.
  - **EOF auto-advance:**
    - `Seq`: `selected + 1 < count` -> `start_track(selected + 1)`, else stay `STOPPED`.
    - `All`: `count > 0` -> `start_track((selected + 1) % count)`.
    - `One`: `selected >= 0` -> `start_track((uint32_t)selected)`.
    - `Shuf`: advance `shuffle_pos`; if `shuffle_pos >= count`, reshuffle and set `shuffle_pos = 0`; `start_track(shuffle_order[shuffle_pos])`.
  - **Manual `Previous` / `Next` buttons:**
    - Enabled whenever `library.count > 0 && selected >= 0` in `All` / `Shuf` (and `count > 1` or wraps to self if `count == 1`), or standard bounds (`selected > 0` / `selected + 1 < count`) in `Seq` and `One`.
    - `One` behaves like `Seq` on manual `Previous` / `Next` so the user is never trapped on one song when clicking `Next`.
- **Layout A Geometry on `480×272` (`root` header `y = 0..35`, `now_view` `480×236` at `y = 36..271`):**
  - **Root Header (`y = 0..35`):**
    - `screen_title` (`"Now playing"` / `"Music library"`): `(12, 4)`, `240×28`.
    - `lyrics_toggle` button (`"Lyrics"`, visible only when `now_view` is shown): `(282, 2)`, `84×30` (highlighted `#1F3B4D` / `#58DBCA` when 3-line curtain is open).
    - `navigation` button (`"Library"` / `"Now"`): `(374, 2)`, `98×30`.
  - **Top Card Area (`y = 4..112` inside `now_view`, toggled between Standard Card and 3-Line Lyrics Curtain):**
    - **Standard Card (`lyrics_expanded == false`):**
      - `cover`: `100×100` at `(10, 6)` (`BOOT_SPLASH_COVER_SIZE` or `100×100` — keep `BOOT_SPLASH_COVER_SIZE = 104` or `96`? Keeping `cover` at `96×96` at `(10, 6)` leaves `y = 6..101`, giving `34 px` breathing room above the Seek bar!). Let's pin `cover` widget display size to `96×96` at `(10, 6)` (scaled cleanly from `default_cover_descriptor` `104×104` or rendered natively at `96×96` with `BOOT_SPLASH_COVER_SIZE = 96U` so `1:1` `LV_SCALE_NONE` stays razor-sharp!).
      - `track_title` (`24 px` CJK font, `#FFFFFF`, `LV_LABEL_LONG_SCROLL_CIRCULAR` at `62 px/s`): `(116, 4)`, `352×34` — displays `metadata->title` when non-empty, else filename from `current_path`.
      - `track_artist` (`24 px` CJK font, `#9BB8CD`, `LV_LABEL_LONG_SCROLL_CIRCULAR` at `62 px/s`): `(116, 38)`, `352×34` — displays `"Artist · Album"` (`TPE1` + `TALB`), or whichever is non-empty, else folder from `current_path`.
      - `lyric_preview` (`24 px` CJK font, `#58DBCA`, clickable to open 3-line curtain): `(116, 72)`, `352×34` — displays active `.lrc` line, or `"No lyrics"` / status notice.
    - **3-Line Lyrics Curtain (`lyrics_expanded == true`, `460×100` container at `(10, 4)`, `#132231` rounded card; tapping anywhere on it returns to Standard Card):**
      - `lyric_prev` (`24 px` CJK, `#67849B`, centered/clipped): `(8, 2)`, `444×30`
      - `lyric_curr` (`24 px` CJK, `#58DBCA`, `LV_LABEL_LONG_SCROLL_CIRCULAR` at `62 px/s`, centered): `(8, 34)`, `444×32`
      - `lyric_next` (`24 px` CJK, `#67849B`, centered/clipped): `(8, 68)`, `444×30`
  - **Seek Row (`y = 112..138` inside `now_view`):**
    - `time_elapsed` (`16 px` Montserrat, `#D6E2EC`): `(10, 114)`, `52×20` (`"01:24"`, or `"Opn"`/`"Pause"` state badge in header/notice when needed — keep state word in `screen_title` e.g. `"Now playing · Paused"` or compact status label so `"Paused"` / `"Stopped"` / `"Error"` / `"Opening"` text remains visible for both users and UI tests!).
    - `seek_slider` (`lv_slider`, range `0..1000` permille or `0..duration_ms`): `(66, 120)`, `348×8` (`#1E3246` track, `#58DBCA` indicator + knob; disabled when `!player.seekable || player.duration_ms == 0`). While `LV_STATE_PRESSED`, `time_elapsed` previews the dragged timestamp without sending `SEEK`; `LV_EVENT_RELEASED` sends `player_request(PLAYER_COMMAND_SEEK, NULL, target_ms)` (with `lift_release` guard matching `volume_slider`).
    - `time_total` (`16 px` Montserrat, `#9BB8CD`): `(420, 114)`, `50×20` (`"04:12"` or `"--:--"` when `duration_ms == 0`).
  - **Transport + Mode + Volume Row (`y = 148..230` inside `now_view`):**
    - `previous_button` (`"Prev"`): `(10, 150)`, `62×34`
    - `play_button` (`"Play"` / `"Pause"` / `"Resume"`): `(78, 150)`, `92×34`
    - `next_button` (`"Next"`): `(176, 150)`, `62×34`
    - `stop_button` (`"Stop"`): `(244, 150)`, `62×34`
    - `mode_button` (`"Seq"` / `"All"` / `"One"` / `"Shuf"`): `(312, 150)`, `64×34` (`#1F3B4D` bg, `#58DBCA` text when non-`Seq`)
    - `playback_status` + `volume_text` (`16 px` Montserrat): keep `"Playing"` / `"Paused"` / `"Stopped"` / `"Opening"` / `"Error"` + `"Vol 40"` cleanly visible! Specifically: place `volume_text` (`"Vol 40"`) at `(382, 157)`, `88×22`, and show playback state in `screen_title` (`"Now playing"` + `playback_status` badge at `(10, 192)`, `110×22` alongside `volume_slider` at `(126, 199)`, `338×6` — so `y = 192..214 <= 236` fits with zero overlap and keeps both `playback_status` (`"Playing"`, `"Paused"`, `"Stopped"`, notices) and a `338 px` permanent `volume_slider` always on screen!).

---

## 6. Verification & Acceptance Criteria

1. **Host Test Suites (`Debug` & `Release`, `/W4 /WX`):**
   - `track-metadata`: ID3v2.3 & ID3v2.4 `TIT2`/`TPE1`/`TALB` across `ISO-8859-1`, `UTF-16LE`, `UTF-16BE`, `UTF-8`, long-tag UTF-8 boundary truncation, ID3v2.4 DLI `0x01`, and embedded `USLT` `.lrc` fallback vs sidecar `.lrc` precedence.
   - `track-reader`: `Xing`, `Info`, `VBRI`, and pure CBR duration + TOC/linear `track_seek_ms()` accuracy, trailing ID3v1 `"TAG"` exclusion, and graceful `seekable = false` fallback on tagless/dummy streams.
   - `audio-out`: `audio_out_reprime()` while `PLAYING` and `PAUSED` resets `DMA2_Stream4` `NDTR` cleanly without `HAL_SAI_DeInit` or codec I2C resets while keeping `sequence` monotonic.
   - `player`: `PLAYER_COMMAND_SEEK` during `PLAYING`, `PAUSED`, and post-reader-EOF `DRAINING` updates `consumed_frames` without resetting `played_frames`/`decoded_frames`/`generation` or reloading `metadata_load()`.
   - `player-ui`: ID3 Title & `Artist · Album` rendering + filename/folder fallback, `Seq`/`All`/`One`/`Shuf` cycling (non-repeating shuffle cycle + manual `Next`/`Prev` behavior), interactive `seek_slider` drag preview + release `SEEK`, and 1-line <-> 3-line `.lrc` curtain toggle; plus all **68 real MP3s** replayed cleanly.
2. **Firmware Build:** `IarBuild.exe .\iar\SY-RTOS-MP3Player.ewp -make Debug -log warnings` succeeds with `0` errors and `0` warnings; `.sdram`, `SRAM1`, Flash, and static call-chain budgets pass `tools/phase2_check.py stack-layout`.
