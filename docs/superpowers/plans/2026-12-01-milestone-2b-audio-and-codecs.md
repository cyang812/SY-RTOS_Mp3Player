# Milestone 2B: WAV Playback, 32 kHz & MPEG-2/2.5 MP3, WM8994 EQ/Routing & Spectrum Visualizer Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Add uncompressed 16-bit WAV playback, native 32 kHz + MPEG-2/2.5 MP3 decoding (`8–48 kHz`), WM8994 hardware 5-band EQ + Mute + Headphone/Speaker/Both routing (persisted in `PersistRecord`), and a fixed-point 12-band real-time spectrum/VU visualizer on `Now playing`.

**Architecture:** `track_reader` detects and probes both MP3 (`MPEG-1`, `MPEG-2`, `MPEG-2.5` Layer III) and RIFF/WAVE (`WAVE_FORMAT_PCM` / `EXTENSIBLE` 16-bit mono/stereo `8–48 kHz`), clamping WAV reads strictly to the `data` chunk and aligning seeks to `block_align`. `mp3_stream` and `wav_stream` output `1152`-frame stereo `int16_t` blocks at `{32000, 44100, 48000}` Hz via `1×`/`2×`/`4×` integer linear interpolation; `audio_out` drives `32/44.1/48 kHz` SAI2 PLLI2S plus WM8994 `DAC1`/`DAC2` 5-band EQ, soft-mute, and Timeslot-0 speaker/headphone routing; `spectrum` computes 12-band fixed-point Goertzel + HF energy and L/R VU levels rendered in `player_ui`.

**Tech Stack:** C11, STM32CubeF7 HAL + WM8994 (`I2C3`, `SAI2_Block_A`), Helix fixed-point MP3, FatFs (`_FS_READONLY = 1`), LVGL 9 (`480×272` RGB565), MSVC `/W4 /WX` host suites, IAR EWARM `9.x` (`--fpu=None`).

**Spec:** `docs/superpowers/specs/2026-12-01-milestone-2b-audio-and-codecs-design.md`

## Global Constraints

- `--fpu=None`: integer/fixed-point (`int16_t`/`int32_t`/`int64_t`/`uint64_t`) math only — zero `float` or `double` anywhere in `bsp/`, `middleware/`, or `app/`.
- Zero C heap (`__ICFEDIT_size_heap__ = 0`) and **zero `.sdram` growth** (`"P5"` `.sdram` remains `0x2FFD40 / 0x300000`).
- Zero new indirect function pointers in target code (`TrackCodec` `enum` dispatch only, keeping `iar/stack_usage.suc` exact without indirect-call warnings).
- Task priority order (`audio 0 > reader 1 > status 2 > ui 3 > idle`) and single-owner FatFs (`player_reader_task`) unchanged.
- `PersistRecord` remains `2048 B` (`PERSIST_VERSION = 1U`), storing `eq_preset` (`0..3`) in `eq_preset` (formerly `reserved0`) and `output_route` (`0..2`) in `output_route` (formerly `reserved1[0]`), backward-compatible with zero-filled `reserved` bytes in existing records.
- All host suites (`tests/run-host.ps1 -Suite All` in `Debug` & `Release`, MSVC `/W4 /WX`) and IAR `Debug` build (`0` errors, `0` warnings) + `phase2_check.py stack-layout` must pass.

## Review Focus

1. **Trailing RIFF `LIST`/`ID3 ` chunks at EOF of `.wav` played as loud static (`track_reader.c` — Task 1):** Tagged WAV files frequently place `LIST`/`INFO` or `ID3 ` metadata *after* the `data` chunk; `track_read()` must clamp reads strictly at `audio_offset + audio_bytes` and return `TRACK_EOF` without reading trailing metadata bytes into the PCM stream.
2. **Unaligned WAV byte seek inverting L/R channels or MSB/LSB (`track_reader.c` — Task 1):** Seeking a 16-bit stereo WAV (`block_align = 4`) to an arbitrary byte offset swaps Left/Right or Little/Big bytes (turning music into full-scale white noise); `track_seek_ms()` must round `byte_offset` down to an exact multiple of `block_align`.
3. **MPEG-2.5 `4×` upsampling second-half loss on EOF (`mp3_stream.c` — Task 1):** One `576`-sample MPEG-2.5 frame (`8 / 11.025 / 12 kHz`) expands `4×` to `2304 = 2 × 1152` output frames; `mp3_decode()` must drain its buffered second `1152`-frame half even when `*bytes_left == 0` at stream EOF before returning `MP3_NEED_INPUT`.
4. **WM8994 Speaker silence (`Timeslot 1` trap) & volume-slider unmuting (`audio_out.c` — Task 2):** ST's `wm8994_SetOutputMode(OUTPUT_DEVICE_SPEAKER)` routes AIF1 **Timeslot 1** (`0x0002`) into `DAC2` (`0x604/0x605`) while `SAI2` transmits on **Timeslot 0** (`0x0001`), producing total silence on `CN11`; `audio_out` must write `0x0001` to `0x604/0x605` for Speaker/Both AND must keep `WM8994` muted if the user moves `volume_slider` while `user_muted == true`.
5. **Short `< 26 ms` WAV files & rapid MP3<->WAV track switches (`wav_stream.c`, `player.c` — Task 1 & Task 3):** A valid WAV shorter than `1152` output frames (`e.g. 200 frames` at `eof`) must zero-pad the remainder of `prime[0]` and play cleanly into `PLAYER_DRAINING` instead of failing with `PLAYER_ERROR_EMPTY`, and switching from a `44.1 kHz` MP3 to a `32 kHz` WAV must reset both `mp3_stream` and `wav_stream` state cleanly.

---

### Task 1: Multi-Rate MP3 (`32 kHz` + MPEG-2/2.5) & RIFF/WAVE Codec/Reader/Metadata Support

**Files:**
- Create: `middleware/wav_stream.h`
- Create: `middleware/wav_stream.c`
- Modify: `middleware/mp3_stream.h`
- Modify: `middleware/mp3_stream.c`
- Modify: `middleware/track_reader.h`
- Modify: `middleware/track_reader.c`
- Modify: `middleware/track_metadata.c`
- Modify: `middleware/library.c`
- Create: `tests/wav_stream_test.c`
- Modify: `tests/mp3_stream_test.c`
- Modify: `tests/track_reader_test.c`
- Modify: `tests/track_metadata_test.c`
- Modify: `tests/library_test.c`
- Modify: `tests/run-host.ps1`
- Modify: `iar/SY-RTOS-MP3Player.ewp`

**Interfaces:**
- Produces:
  - `middleware/track_reader.h`:
    ```c
    typedef enum {
        TRACK_CODEC_MP3 = 0,
        TRACK_CODEC_WAV = 1,
        TRACK_CODEC_UNSUPPORTED = 2
    } TrackCodec;

    typedef struct {
        TrackCodec codec;
        uint32_t sample_rate;        /* output DAC rate: 32000, 44100, or 48000 */
        uint32_t source_sample_rate; /* native file rate: 8000..48000 */
        uint32_t duration_ms;
        uint32_t bitrate_bps;
        uint16_t channels;           /* 1 or 2 for WAV (0 if unknown before MP3 decode) */
        uint16_t bits_per_sample;    /* 16 for WAV */
        uint16_t block_align;
        bool seekable;
    } TrackStreamInfo;
    ```
  - `middleware/mp3_stream.h`: add `uint32_t source_sample_rate;` to `Mp3PcmInfo`.
  - `middleware/wav_stream.h`:
    ```c
    typedef enum {
        WAV_STREAM_NEED_INPUT = 0,
        WAV_STREAM_FRAME_READY = 1,
        WAV_STREAM_END = 2,
        WAV_STREAM_BAD_ARGUMENT = 3
    } WavStreamResult;

    typedef struct {
        uint32_t sample_rate;        /* output DAC rate: 32000, 44100, or 48000 */
        uint32_t source_sample_rate; /* 8000..48000 */
        uint32_t frames;             /* always PLAYER_PCM_FRAMES (1152) on WAV_STREAM_FRAME_READY */
        uint32_t bitrate;            /* source_sample_rate * channels * 16 */
        uint8_t input_channels;      /* 1 or 2 */
    } WavPcmInfo;

    typedef struct {
        uint32_t source_rate;
        uint32_t output_rate;
        uint8_t channels;
        uint8_t upsample_factor;     /* 1, 2, or 4 */
        bool has_prev;
        int16_t prev_left;
        int16_t prev_right;
    } WavStream;

    bool wav_stream_init(WavStream *stream, uint32_t source_rate, uint8_t channels);
    void wav_stream_reset(WavStream *stream);
    WavStreamResult wav_stream_decode(WavStream *stream, const uint8_t **input,
                                      size_t *bytes_left, bool eof,
                                      int16_t *pcm, size_t capacity_samples,
                                      WavPcmInfo *info);
    ```

- [ ] **Step 1: Write failing tests across `wav_stream_test.c`, `mp3_stream_test.c`, `track_reader_test.c`, `track_metadata_test.c`, and `library_test.c`**

1. Create `tests/wav_stream_test.c` (added to `Decoder` suite in `tests/run-host.ps1`, and link `middleware/wav_stream.c` into `player`, `player-real-decoder`, and `iar/SY-RTOS-MP3Player.ewp`):
   - Test `44100`/`48000`/`32000` Hz `1×` mono & stereo 16-bit LE conversion (`1152` frames).
   - Test `22050 -> 44100` Hz `2×` and `11025 -> 44100` / `8000 -> 32000` Hz `4×` linear interpolation with cross-chunk continuity (`prev_left`/`prev_right`).
   - Test short `< 1152`-frame WAV at `eof == true` (`Review Focus #5`): emits one `WAV_STREAM_FRAME_READY` zero-padded to `1152` stereo frames, followed by `WAV_STREAM_END` on the next call.
2. Extend `tests/mp3_stream_test.c`:
   - Test MPEG-1 `32000` Hz (`1×` -> `sample_rate = 32000`, `source_sample_rate = 32000`, `1152` frames).
   - Test MPEG-2 `22050` / `24000` / `16000` Hz (`576` Helix samples -> `2×` upsampled `1152` stereo frames at `44100`/`48000`/`32000` Hz).
   - Test MPEG-2.5 `11025` / `8000` Hz (`576` Helix samples -> `4×` upsampled `2 × 1152` frames; verify second `1152`-frame half drains cleanly when `*bytes_left == 0` at EOF — `Review Focus #3`!).
   - Verify Layer I/II and mid-stream `source_sample_rate` changes still return `MP3_UNSUPPORTED`.
3. Extend `tests/track_reader_test.c`, `tests/track_metadata_test.c`, and `tests/library_test.c`:
   - `library_test.c`: verify `.wav` / `.WAV` files are indexed and sorted alongside `.mp3` while `.flac`/`.ogg` remain ignored.
   - `track_reader_test.c`: verify RIFF/WAVE parsing (`WAVE_FORMAT_PCM` + `WAVE_FORMAT_EXTENSIBLE` PCM, skipping `JUNK` + odd-sized `LIST` pad byte before `data`, clamping `track_read()` strictly at `data` end so trailing `LIST`/`ID3 ` bytes are never read — `Review Focus #1`, rounding `track_seek_ms()` to `block_align` — `Review Focus #2`, setting `TRACK_CODEC_UNSUPPORTED` on 24-bit / ADPCM / 96 kHz WAV, and probing MPEG-1 `32 kHz` + MPEG-2 `22.05 kHz` duration/seeking).
   - `track_metadata_test.c`: verify RIFF `LIST/INFO` (`INAM`, `IART`, `IPRD`) and embedded RIFF `ID3 ` chunk (`TIT2` + `APIC`) extraction on `.wav` files.

- [ ] **Step 2: Run host suites to verify RED**

Run: `& .\tests\run-host.ps1 -Suite Storage -Configuration Debug` and `& .\tests\run-host.ps1 -Suite Decoder -Configuration Debug`
Expected: FAIL (`wav_stream` / `TrackCodec` / `32 kHz` & MPEG-2/2.5 symbols/assertions failing).

- [ ] **Step 3: Implement `wav_stream`, multi-rate `mp3_stream`, RIFF/MPEG2 `track_reader`, WAV `track_metadata`, and `.wav` `library_scan`**

Implement Spec §3.1 across `middleware/wav_stream.*`, `middleware/mp3_stream.*`, `middleware/track_reader.*`, `middleware/track_metadata.c`, and `middleware/library.c` using pure integer math (`0` `float`/`double`, `0` heap, `0` `.sdram` growth). Note: extract `id3_frames_at(FIL *file, uint32_t base_offset, uint32_t limit_bytes, TrackMetadata *metadata)` in `middleware/track_metadata.c` so standard MP3 (`base_offset = 0`) and RIFF `ID3 ` chunks share one implementation.

- [ ] **Step 4: Run `Storage` & `Decoder` (`Debug` & `Release`) and IAR build to verify GREEN**

Run:
- `& .\tests\run-host.ps1 -Suite Storage -Configuration Debug`
- `& .\tests\run-host.ps1 -Suite Decoder -Configuration Debug`
- `& .\tests\run-host.ps1 -Suite Storage -Configuration Release`
- `& .\tests\run-host.ps1 -Suite Decoder -Configuration Release`
- `& 'C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\iarbuild.exe' .\iar\SY-RTOS-MP3Player.ewp -make Debug -log warnings`
Expected: PASS (`0` errors, `0` warnings, `.sdram == 0x2FFD40`).

- [ ] **Step 5: Commit Task 1**

```powershell
git add middleware/wav_stream.h middleware/wav_stream.c middleware/mp3_stream.h middleware/mp3_stream.c middleware/track_reader.h middleware/track_reader.c middleware/track_metadata.c middleware/library.c tests/wav_stream_test.c tests/mp3_stream_test.c tests/track_reader_test.c tests/track_metadata_test.c tests/library_test.c tests/run-host.ps1 iar/SY-RTOS-MP3Player.ewp
git commit -m "feat(codec): add 16-bit WAV streaming and 32 kHz + MPEG-2/2.5 MP3 support" -m "Co-authored-by: Copilot <223556219+Copilot@users.noreply.github.com>"
```

---

### Task 2: `32 kHz` SAI2 PLLI2S & WM8994 Hardware 5-Band EQ, Mute, and Output Routing

**Files:**
- Modify: `bsp/audio_out.h`
- Modify: `bsp/audio_out.c`
- Modify: `tests/audio_out_test.c`

**Interfaces:**
- Produces (`bsp/audio_out.h`):
  ```c
  typedef enum {
      AUDIO_EQ_FLAT = 0,
      AUDIO_EQ_BASS = 1,
      AUDIO_EQ_VOCAL = 2,
      AUDIO_EQ_ROCK = 3
  } AudioEqPreset;

  typedef enum {
      AUDIO_ROUTE_HEADPHONE = 0,
      AUDIO_ROUTE_SPEAKER = 1,
      AUDIO_ROUTE_BOTH = 2
  } AudioOutputRoute;

  AudioOutResult audio_out_set_eq(AudioEqPreset preset);
  AudioOutResult audio_out_set_route(AudioOutputRoute route);
  AudioOutResult audio_out_set_mute(bool muted);
  AudioEqPreset audio_out_get_eq(void);
  AudioOutputRoute audio_out_get_route(void);
  bool audio_out_is_muted(void);
  ```

- [ ] **Step 1: Write failing tests in `tests/audio_out_test.c`**

Extend `tests/audio_out_test.c` (capturing WM8994 register writes `[reg] = val` in the fake codec/control-bus harness):
1. Verify `audio_out_init(32000U, ...)` succeeds (`PLLI2SN = 344, PLLI2SQ = 7, PLLI2SDivQ = 1`, `sai.Init.AudioFrequency = 32000U`, `wm8994` sample-rate `32000U`), while `22050U` and `96000U` still return `AUDIO_OUT_INVALID`.
2. Verify `audio_out_set_eq(AUDIO_EQ_BASS / VOCAL / ROCK / FLAT)` works both before `audio_out_init` (cached and applied on `audio_out_init`) and live during playback, writing both `AIF1 DAC1 EQ` (`0x480`, `0x481`) and `AIF1 DAC2 EQ` (`0x498`, `0x499`) plus `-4.5 dB` digital headroom (`0x01B4`) on `0x610..0x613` when `preset != AUDIO_EQ_FLAT` (`0x01C0` when `AUDIO_EQ_FLAT`).
3. Verify `audio_out_set_route(AUDIO_ROUTE_SPEAKER)` and `AUDIO_ROUTE_BOTH` (`Review Focus #4`): confirm `0x604 == 0x0001` and `0x605 == 0x0001` (**AIF1 Timeslot 0 -> DAC2**, NOT `0x0002`!), `0x05 == 0x0C0C` (`SPEAKER`) / `0x0F0F` (`BOTH`) / `0x0303` (`HEADPHONE`), and `0x01`/`0x03` power registers match Spec §3.2.
4. Verify `audio_out_set_mute(true)` mutes `0x420`/`0x422` (`0x0200`), **keeps `0x420`/`0x422` muted when `audio_out_volume(80U)` or `audio_out_resume()` or a subsequent `audio_out_init()`/`audio_out_start()` runs** (`Review Focus #4`!), and unmutes cleanly on `audio_out_set_mute(false)` when `running && !paused && codec_volume > 0`.

- [ ] **Step 2: Run `audio-out` host test to verify RED**

Run: `& .\tests\run-host.ps1 -Suite Dma -Case audio-out -Configuration Debug`
Expected: FAIL (`audio_out_set_eq` / `32000U` undeclared or rejected).

- [ ] **Step 3: Implement `32 kHz` PLLI2S, WM8994 5-band EQ, Timeslot-0 Speaker/Both routing, and sticky `user_muted` in `bsp/audio_out.h` and `bsp/audio_out.c`**

Implement Spec §3.2 in `bsp/audio_out.h` and `bsp/audio_out.c`. Write helper functions `apply_codec_route()`, `apply_codec_eq()`, `apply_codec_volume_and_mute()` using `AUDIO_IO_Write(CODEC_ADDRESS, reg, val)` so all codec writes share identical error tracking (`io_failed` -> `AUDIO_OUT_ERROR_IO`). Note: when updating volume in `apply_codec_volume_and_mute()`, write PGA registers `0x1C`, `0x1D`, `0x26`, `0x27` directly (`convertedvol | 0x140`, clamping `> 0x3E` to `0x3F`) and gate `0x420`/`0x422` unmute strictly on `running && !paused && !user_muted && codec_volume > 0U`!

- [ ] **Step 4: Run `Dma` (`Debug` & `Release`) and IAR build to verify GREEN**

Run:
- `& .\tests\run-host.ps1 -Suite Dma -Configuration Debug`
- `& .\tests\run-host.ps1 -Suite Dma -Configuration Release`
- `& 'C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\iarbuild.exe' .\iar\SY-RTOS-MP3Player.ewp -make Debug -log warnings`
Expected: PASS (`0` errors, `0` warnings, `.sdram == 0x2FFD40`).

- [ ] **Step 5: Commit Task 2**

```powershell
git add bsp/audio_out.h bsp/audio_out.c tests/audio_out_test.c
git commit -m "feat(audio): add 32 kHz SAI2 clock and WM8994 hardware EQ, mute, and speaker routing" -m "Co-authored-by: Copilot <223556219+Copilot@users.noreply.github.com>"
```

---

### Task 3: Fixed-Point 12-Band Spectrum/VU Analyzer & Unified MP3/WAV Player Engine

**Files:**
- Create: `middleware/spectrum.h`
- Create: `middleware/spectrum.c`
- Modify: `app/player.h`
- Modify: `app/player.c`
- Create: `tests/spectrum_test.c`
- Modify: `tests/player_test.c`
- Modify: `tests/run-host.ps1`
- Modify: `iar/SY-RTOS-MP3Player.ewp`

**Interfaces:**
- Consumes: `TrackCodec`, `WavStream` (Task 1); `AudioEqPreset`, `AudioOutputRoute`, `audio_out_set_*` (Task 2).
- Produces:
  - `middleware/spectrum.h`:
    ```c
    #define SPECTRUM_BANDS 12U

    typedef struct {
        uint8_t bands[SPECTRUM_BANDS]; /* 0..100 */
        uint8_t vu_left;               /* 0..100 */
        uint8_t vu_right;              /* 0..100 */
        uint32_t sequence;
    } SpectrumSnapshot;

    void spectrum_reset(SpectrumSnapshot *out);
    void spectrum_analyze_block(const int16_t *interleaved_stereo, size_t frames,
                                uint32_t sample_rate, SpectrumSnapshot *out);
    ```
  - `app/player.h`:
    - Extend `PlayerCommand` with `PLAYER_COMMAND_EQ`, `PLAYER_COMMAND_ROUTE`, `PLAYER_COMMAND_MUTE`.
    - Extend `PlayerDiagnostics` with `TrackCodec codec; uint32_t source_sample_rate; AudioEqPreset eq_preset; AudioOutputRoute output_route; bool muted;`.
    - Add `void player_get_spectrum(SpectrumSnapshot *snapshot);`.

- [ ] **Step 1: Write failing tests in `tests/spectrum_test.c` and `tests/player_test.c`**

1. Create `tests/spectrum_test.c` (added to `Decoder` suite in `tests/run-host.ps1`, and link `middleware/spectrum.c` into `player`, `player-real-decoder`, `player-ui`, and `iar/SY-RTOS-MP3Player.ewp`):
   - Verify silence produces `bands[0..11] == 0`, `vu_left == 0`, `vu_right == 0`.
   - Synthesize integer sine/square tones at `100 Hz` (low bass), `1000 Hz` (mid), and `8000 Hz` (treble) across `32000`, `44100`, and `48000` Hz: assert low tone peaks in `bands[0..2]`, `1 kHz` peaks in `bands[5..7]`, `8 kHz` peaks in `bands[10..11]`, and left-only vs right-only signals drive `vu_left > 70, vu_right == 0` and vice versa!
2. Extend `tests/player_test.c`:
   - Add `"wav-playback"` scenario: play a `22050 Hz` mono 16-bit WAV (upsampled `2×` to `44100 Hz` DAC rate) and a short `200`-frame WAV (`Review Focus #5`), test `PLAYER_COMMAND_SEEK` + pre-unmute `start_ms` on WAV, then switch immediately to a `32000 Hz` MP3 (`Review Focus #5`), verifying `diagnostics.codec`, `diagnostics.sample_rate`, `diagnostics.source_sample_rate`, and non-zero `player_get_spectrum(&spec)` while playing (clearing to `0` on `PAUSE`, `STOP`, or `MUTE = 1`).
   - Add `"audio-controls"` scenario: test `PLAYER_COMMAND_EQ`, `PLAYER_COMMAND_ROUTE`, and `PLAYER_COMMAND_MUTE` both while `PLAYER_STOPPED` and live during `PLAYER_PLAYING`, verifying `diagnostics.eq_preset`, `diagnostics.output_route`, and `diagnostics.muted`.

- [ ] **Step 2: Run `spectrum` and `player` host tests to verify RED**

Run: `& .\tests\run-host.ps1 -Suite Decoder -Case spectrum -Configuration Debug` and `& .\tests\run-host.ps1 -Suite Player -Case player -Configuration Debug`
Expected: FAIL (`spectrum_analyze_block` / `PLAYER_COMMAND_EQ` / WAV path missing).

- [ ] **Step 3: Implement fixed-point `spectrum` and unified MP3/WAV + EQ/Route/Mute + spectrum publication in `app/player.c`**

1. Implement `middleware/spectrum.c` using pure `int32_t` / `int64_t` Q14 Goertzel resonators (`N = 256` strided `4:1` over `frames`) for bands `0..9` (`63 Hz .. 4.5 kHz`) + first/second-difference HF band energy for bands `10..11` (`6 kHz`, `12 kHz`) + L/R peak dB-like integer LUT (`__clz` / bit-scan or 32-step table, `0` `float`/`double`).
2. In `app/player.c`:
   - Propagate `TrackStreamInfo` (`codec`, `sample_rate`, `source_sample_rate`, `channels`, `bitrate_bps`) from `player_reader_task` on open; reject `TRACK_CODEC_UNSUPPORTED` cleanly with `record_error(PLAYER_ERROR_DECODER, PLAYER_SOURCE_DECODER, -10001)`.
   - Dispatch `next_pcm()` by `active_codec` (`TRACK_CODEC_WAV` -> `wav_stream_decode`, `TRACK_CODEC_MP3` -> `mp3_decode`), accepting `info.sample_rate` in `{32000U, 44100U, 48000U}`.
   - Compute `spectrum_analyze_block()` on primed/refilled active PCM blocks when `!diagnostics.muted`, publishing under `lock_shared()`, and reset `spectrum_snapshot` to `0` on `PAUSE`, `STOP`, `ERROR`, or `MUTE = 1`.
   - Handle `PLAYER_COMMAND_EQ`, `PLAYER_COMMAND_ROUTE`, and `PLAYER_COMMAND_MUTE` both in `player_audio_task`'s idle command handler (`PLAYER_STOPPED`/`PLAYER_ERROR`) AND inside `active_control()` during playback! Also allow `EQ`/`ROUTE`/`MUTE`/`VOLUME` to be handled without cancelling a pending `PLAY`/`SEEK` (or handle cleanly via `player_request`).

- [ ] **Step 4: Run `Decoder` & `Player` (`Debug` & `Release`) and IAR build to verify GREEN**

Run:
- `& .\tests\run-host.ps1 -Suite Decoder -Configuration Debug`
- `& .\tests\run-host.ps1 -Suite Player -Configuration Debug`
- `& .\tests\run-host.ps1 -Suite Decoder -Configuration Release`
- `& .\tests\run-host.ps1 -Suite Player -Configuration Release`
- `& 'C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\iarbuild.exe' .\iar\SY-RTOS-MP3Player.ewp -make Debug -log warnings`
Expected: PASS (`0` errors, `0` warnings, `.sdram == 0x2FFD40`).

- [ ] **Step 5: Commit Task 3**

```powershell
git add middleware/spectrum.h middleware/spectrum.c app/player.h app/player.c tests/spectrum_test.c tests/player_test.c tests/run-host.ps1 iar/SY-RTOS-MP3Player.ewp
git commit -m "feat(player): integrate WAV playback, audio EQ/route/mute commands, and Q15 spectrum analyzer" -m "Co-authored-by: Copilot <223556219+Copilot@users.noreply.github.com>"
```

---

### Task 4: `Now playing` Spectrum/VU Visualizer (`Vis`), `Audio` EQ/Out Curtain, `Mute` Button & Persistence

**Files:**
- Modify: `middleware/persist_store.h`
- Modify: `middleware/persist_store.c`
- Modify: `app/player_ui.c`
- Modify: `tests/persist_store_test.c`
- Modify: `tests/player_ui_test.c`
- Modify: `README.md`
- Modify: `docs/phase-two-player.md`

**Interfaces:**
- Consumes: `SpectrumSnapshot`, `player_get_spectrum()`, `PLAYER_COMMAND_EQ`, `PLAYER_COMMAND_ROUTE`, `PLAYER_COMMAND_MUTE` (Task 3).
- Produces:
  - `middleware/persist_store.h`: add `uint8_t eq_preset;` (`0..3`) and `uint8_t output_route;` (`0..2`) to `PersistState` and map them to `PersistRecord.eq_preset` (offset of former `reserved0`) and `PersistRecord.output_route` (offset of former `reserved1[0]`, shrinking `reserved1` from `84` to `83` bytes so `sizeof(PersistRecord) == 2048U` and `PERSIST_VERSION == 1U` remain unchanged!).

- [ ] **Step 1: Write failing tests in `tests/persist_store_test.c` and `tests/player_ui_test.c`**

1. Extend `tests/persist_store_test.c`:
   - Verify `eq_preset` (`0..3`) and `output_route` (`0..2`) round-trip across `persist_save` / `persist_load`, out-of-range values (`eq_preset > 3` or `output_route > 2`) are rejected by `record_valid`, and a legacy v1 record with `0` in those bytes loads cleanly as `AUDIO_EQ_FLAT` (`0`) + `AUDIO_ROUTE_HEADPHONE` (`0`).
2. Extend `tests/player_ui_test.c`:
   - Verify `Now playing` header shows `"Now playing"`, `"Fav"`, `"Vis"`, `"Audio"`, `"Lyrics"`, `"Library"` with zero widget overlap inside `480×272`, and mutual exclusion between `vis_curtain`, `audio_curtain`, and `lyrics_curtain` (opening `"Vis"` closes `"Lyrics"`, opening `"Audio"` closes `"Vis"`, opening `"Lyrics"` closes `"Audio"`).
   - Click `"Vis"` while playing with mock `player_get_spectrum()` returning active band/VU values: verify 12 spectrum bars + L/R VU bars animate (`height > 0`) and decay cleanly to `0` when paused/muted.
   - Click `"Audio"`: click `"Bass"` (`PLAYER_COMMAND_EQ` = `AUDIO_EQ_BASS`), click `"Spk"` (`PLAYER_COMMAND_ROUTE` = `AUDIO_ROUTE_SPEAKER`), verify persisted to QSPI and restored on cold boot!
   - Click `"Mute"` next to `volume_slider`: verify button caption changes to `"Muted"`, `PLAYER_COMMAND_MUTE` (`1`) is sent, and tapping `"Muted"` restores `"Mute"` (`0`).
   - Verify `.wav` tracks in `Library` (`All` / `Folders`) display and play cleanly.

- [ ] **Step 2: Run `persist-store` and `player-ui` host tests to verify RED**

Run: `& .\tests\run-host.ps1 -Suite Storage -Case persist-store -Configuration Debug` and `& .\tests\run-host.ps1 -Suite Ui -Case player-ui -Configuration Debug`
Expected: FAIL (`eq_preset` / `"Vis"` / `"Audio"` / `"Mute"` missing).

- [ ] **Step 3: Implement `PersistRecord` EQ/route fields and `Vis` + `Audio` + `Mute` UI in `middleware/persist_store.*` and `app/player_ui.c` (+ docs)**

Implement Spec §3.4 across `middleware/persist_store.h`, `middleware/persist_store.c`, `app/player_ui.c`, `README.md`, and `docs/phase-two-player.md`. Ensure `restore_boot_state()` restores saved `eq_preset` and `output_route` via `player_request` (with retry flag if `command_pending` just like `volume_restore_pending`). Render the 12 spectrum bars + peak-hold caps + L/R VU bars inside `vis_curtain` (`(10, 4, 460×100)`) using lightweight static `lv_obj_t *` rectangles updated only when `vis_curtain` is visible (zero overhead when hidden!).

- [ ] **Step 4: Run full `All` (`Debug` & `Release`), 68-MP3 corpus, IAR `Debug` build, and `stack-layout` check**

Run:
- `& .\tests\run-host.ps1 -Suite All -Configuration Debug`
- `& .\tests\run-host.ps1 -Suite All -Configuration Release`
- Replay all 68 real MP3s in `C:\Users\cyang\Desktop\MP3` through `track-metadata.exe` + `player-ui.exe`
- `& 'C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\iarbuild.exe' .\iar\SY-RTOS-MP3Player.ewp -make Debug -log warnings`
- `python .\tools\phase2_check.py stack-layout --msp 0x2000FF00 .\iar\Debug\List\SY-RTOS-MP3Player.map`
- `git diff --check`
Expected: PASS (`0` errors, `0` warnings, `.sdram == 0x2FFD40`, `stack-layout` PASS).

- [ ] **Step 5: Commit Task 4**

```powershell
git add middleware/persist_store.h middleware/persist_store.c app/player_ui.c tests/persist_store_test.c tests/player_ui_test.c README.md docs/phase-two-player.md
git commit -m "feat(ui): add 12-band spectrum/VU visualizer, WM8994 EQ/route curtain, and mute control" -m "Co-authored-by: Copilot <223556219+Copilot@users.noreply.github.com>"
```
