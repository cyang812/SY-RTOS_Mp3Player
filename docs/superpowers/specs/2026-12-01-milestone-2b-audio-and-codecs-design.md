# Milestone 2B — WAV Playback, 32 kHz & MPEG-2/2.5 MP3, WM8994 EQ/Routing & Spectrum Visualizer Design

- **Date:** 2026-12-01
- **Branch:** `feat/milestone-2a-part2`
- **Parent Roadmap:** `docs/superpowers/specs/2026-11-28-roadmap-and-phase1-design.md` (§3 Milestone 2B, items `#6–#9`)
- **Target:** STM32F746G-DISCO (`480×272` RGB565 LTDC, `SY-RTOS`, LVGL 9, `FPU = None`, zero C heap, `_FS_READONLY = 1`)

---

## 1. Intent & Scope

Milestone 2B expands the audio engine, codec support, hardware codec controls, and visual feedback on top of Milestone 2A:
1. **#6 Uncompressed WAV (`16-bit PCM`) Playback:** Discover `.wav` files alongside `.mp3`, parse `RIFF`/`WAVE` headers (`fmt `, `data`, optional `LIST`/`INFO` & `ID3 ` chunks), support sample-accurate duration and touch seeking, and stream PCM frames directly to `audio_out` without Helix overhead.
2. **#7 `32 kHz` & MPEG-2 / MPEG-2.5 Layer III MP3 Support:** Add native `32,000 Hz` SAI2/PLLI2S clocking in `audio_out` and extend `mp3_stream` + `track_reader` to decode MPEG-1 `32 kHz`, MPEG-2 (`16 / 22.05 / 24 kHz`), and MPEG-2.5 (`8 / 11.025 / 12 kHz`) Layer III streams via click-free integer `2×`/`4×` linear interpolation onto `{32000, 44100, 48000}` Hz.
3. **#8 WM8994 Hardware 5-Band EQ, Mute & Output Routing:** Program WM8994's hardware 5-band parametric EQ (`Flat`, `Bass`, `Vocal`, `Rock`) on both `AIF1 DAC1` and `AIF1 DAC2` with digital headroom anti-clipping, expose 1-tap `Mute` and `Headphone` (`CN10`) / `Speaker` (`CN11`) / `Both` routing via `I2C3`, and persist `EQ` + `Route` in `PersistRecord`.
4. **#9 Fixed-Point Real-Time Spectrum Analyzer & Stereo VU Meter:** Compute stereo L/R peak VU and a 12-band logarithmic spectrum from decoded `int16_t` PCM frames in `player_audio_task` using pure fixed-point (`Q15`, `--fpu=None`) math, rendered at `60 Hz` in a toggleable `Vis` curtain on `Now playing`.

---

## 2. Hardware & RTOS Constraints

- **No FPU (`--fpu=None`):** All upsampling, RIFF duration/seek math, dB/EQ register tables, and 12-band spectrum filtering use pure `int16_t`/`int32_t`/`int64_t` integer arithmetic (`0` `float`/`double`).
- **Zero C heap & `.sdram` cap:** `__ICFEDIT_size_heap__ = 0`; `.sdram` remains unchanged at `0x2FFD40 / 0x300000` (`0 B` growth). New small state structures reside in `RAM_region` (`SRAM1` + `60 KiB` `DTCM`).
- **Zero indirect codec vtables:** Dispatch between MP3 and WAV via explicit `TrackCodec` `enum` switches so `iar/stack_usage.suc` requires no indirect-call overrides and IAR static stack bounds remain exact.
- **Audio deadline budget:** `1152` frames at `48 kHz` = `24.0 ms` per half-buffer. Fixed-point 12-band spectrum analysis processes a stride-decimated window (`256` mono samples per `1152`-frame block) in `< 60 µs` on Cortex-M7 at `216 MHz`.

---

## 3. Component Design

### 3.1 Multi-Rate MP3 (`#7`) & RIFF/WAVE PCM (`#6`)

- **Library Discovery (`middleware/library.c`):**
  - `library_scan()` accepts case-insensitive `.mp3` and `.wav` files. Existing folder browsing, `.m3u`/`.m3u8` playlists, and FNV-1a Favorites work transparently across both extensions.
- **Output Sample Rates (`bsp/audio_out.c`):**
  - `audio_out_init()` accepts `{32000U, 44100U, 48000U}`:
    - `44100 Hz`: `PLLI2SN = 429, PLLI2SQ = 2, PLLI2SDivQ = 19` (`11.289 MHz` MCLK).
    - `32000 Hz` & `48000 Hz`: `PLLI2SN = 344, PLLI2SQ = 7, PLLI2SDivQ = 1` (`49.143 MHz` SAI clock; `HAL_SAI_Init` selects `MCKDIV` for `32 kHz` or `48 kHz`, matching `BSP_AUDIO_OUT_ClockConfig` and `wm8994_Init` `0x210 = 0x0063` for `32 kHz`).
- **MPEG-1 `32 kHz` & MPEG-2 / MPEG-2.5 Layer III (`middleware/mp3_stream.h`, `middleware/mp3_stream.c`, `middleware/track_reader.c`):**
  - Supported source rates (`frame.layer == 3`):
    - `MPEG1` (`1152` samples/frame, `frame_size = 144 * bitrate / sr + pad`, side-info `17`/`32` B): `32000`, `44100`, `48000` Hz (`1×` output).
    - `MPEG2` (`576` samples/frame, `frame_size = 72 * bitrate / sr + pad`, side-info `9`/`17` B): `16000 -> 32000` Hz, `22050 -> 44100` Hz, `24000 -> 48000` Hz (`2×` integer linear interpolation: `576 × 2 = 1152` output stereo frames per MP3 frame, maintaining `prev_l`/`prev_r` across frame boundaries for C0 continuity).
    - `MPEG25` (`576` samples/frame, `frame_size = 72 * bitrate / sr + pad`, side-info `9`/`17` B): `8000 -> 32000` Hz, `11025 -> 44100` Hz, `12000 -> 48000` Hz (`4×` integer linear interpolation: `576 × 4 = 2304 = 2 × 1152` stereo frames; emits first `1152` frames immediately and buffers second `1152` frames in `mp3_stream` to return on the next `mp3_decode()` call before consuming input).
  - `Mp3PcmInfo` adds `uint32_t source_sample_rate` while `sample_rate` reports the output DAC rate (`32000`/`44100`/`48000` Hz). Rejects mid-stream source sample-rate changes (`MP3_UNSUPPORTED`).
  - `track_reader.c` extends `parse_probe_buffer()` with MPEG-2/2.5 bitrate table (`{0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0}` kbps), sample-rate table, `576` vs `1152` samples/frame `Xing`/`Info`/`VBRI` duration math, and `9`/`17`-byte MPEG-2/2.5 side-info offsets.
- **RIFF/WAVE Parser & PCM Streamer (`middleware/wav_stream.h`, `middleware/wav_stream.c`, `middleware/track_reader.c`, `middleware/track_metadata.c`):**
  - `track_open()` detects `RIFF....WAVE` header (`12 B`) and scans chunks (`fmt `, `data`, skipping unknown/`JUNK`/`LIST`/`fact`/`bext`/`ID3 ` chunks with RIFF word-alignment pad byte `chunk_size & 1U`):
    - Accepts `wFormatTag == 1` (`WAVE_FORMAT_PCM`) or `0xFFFE` (`WAVE_FORMAT_EXTENSIBLE` with `SubFormat` GUID prefix `00000001-0000-0010-8000-00AA00389B71`), `channels` in `{1, 2}`, `bits_per_sample == 16` (`block_align == channels * 2`), and `sample_rate` in `{8000, 11025, 12000, 16000, 22050, 24000, 32000, 44100, 48000}`. Unsupported WAV formats set `stream_info.codec = TRACK_CODEC_UNSUPPORTED` so `player` reports `PLAYER_ERROR_DECODER` cleanly without feeding garbage to Helix.
    - Clamps `audio_bytes` strictly to `min(data_chunk_size, file_size - data_offset)` aligned down to `block_align`, and clamps `track_read()` at `audio_offset + audio_bytes` (`TRACK_EOF`) so trailing `LIST` / `ID3 ` metadata chunks at EOF are never streamed as loud white noise!
    - Exact `duration_ms = (total_pcm_frames * 1000ULL) / source_sample_rate`; `track_seek_ms()` snaps `byte_offset` to an exact `block_align` frame boundary so L/R channels or 16-bit byte order never invert on seek!
  - `wav_stream.c` converts `16-bit LE` mono/stereo source frames into `1152`-frame (`PLAYER_PCM_FRAMES`) stereo `int16_t` blocks at `{32000, 44100, 48000}` Hz (`1×`, `2×`, or `4×` linear interpolation; zero-pads final partial block at `eof` so very short `< 26 ms` sound-effect WAVs play cleanly instead of failing with `PLAYER_ERROR_EMPTY`!).
  - `metadata_load()` parses RIFF `LIST`(`INFO` -> `INAM` title, `IART` artist, `IPRD` album) and any embedded `ID3 ` / `id3 ` RIFF chunk (reusing `id3_frames_at()`) in addition to `.lrc` sidecars.

### 3.2 WM8994 Hardware 5-Band EQ, Mute & Output Routing (`#8`, `bsp/audio_out.h`, `bsp/audio_out.c`)

- **Types & Functions:**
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
  ```
- **WM8994 Register Programming (I2C3 `0x34`):**
  - **Output Routing (using 2-slot stereo `SAI_SLOTACTIVE_0 | SAI_SLOTACTIVE_2` = AIF1 Timeslot 0):**
    - Always runs `wm8994_Init(..., OUTPUT_DEVICE_HEADPHONE, ...)` on cold codec bring-up so the `HPOUT1` DC servo (`0x110 = 0x8100`) calibrates click-free, then applies the active route:
      - `AUDIO_ROUTE_HEADPHONE`: `R0x05 = 0x0303` (`AIF1DAC1` + `DAC1` on, `DAC2` off), `R0x601 = 0x0001`, `R0x602 = 0x0001` (Timeslot 0 -> `DAC1`), `R0x604 = 0x0000`, `R0x605 = 0x0000`, `R0x01 = 0x0303` (`SPKOUT` off, `HPOUT1` on), `R0x03 = 0x0030`.
      - `AUDIO_ROUTE_SPEAKER`: `R0x05 = 0x030C` (`AIF1DAC1` + `DAC2` on, `DAC1` off), `R0x601 = 0x0000`, `R0x602 = 0x0000`, `R0x604 = 0x0001`, `R0x605 = 0x0001` (**Timeslot 0 -> `DAC2`**, fixing ST BSP's Timeslot-1-only speaker bug!), `R0x01 = 0x3003` (`SPKOUT` on, `HPOUT1` off), `R0x03 = 0x0300`.
      - `AUDIO_ROUTE_BOTH`: `R0x05 = 0x030F` (`AIF1DAC1` + `DAC1` + `DAC2` on), `R0x601 = 0x0001`, `R0x602 = 0x0001`, `R0x604 = 0x0001`, `R0x605 = 0x0001`, `R0x01 = 0x3303`, `R0x03 = 0x0330`.
  - **5-Band Hardware EQ (`AIF1 DAC1 EQ` `R0x480..0x481`, upstream of both `DAC1` & `DAC2` Timeslot-0 mixers):**
    - Gain encoding: `code = 12 + dB` (`0..24` for `-12..+12 dB`), `R_gains1 = (b1 << 11) | (b2 << 6) | (b3 << 1) | ena`, `R_gains2 = (b4 << 11) | (b5 << 6)`:
      - `Flat`: `(0, 0, 0, 0, 0 dB)`, `ena = 0` (`0x6318`, `0x6300`), DAC digital volume `0x610..0x613 = 0x01C0` (`0 dB`).
      - `Bass`: `(+5, +3, 0, 0, +1 dB)`, `ena = 1` (`0x8BD9`, `0x6340`), DAC digital volume `0x610..0x613 = 0x01B4` (`-4.5 dB` headroom to prevent clipping).
      - `Vocal`: `(-2, +1, +4, +3, 0 dB)`, `ena = 1` (`0x5361`, `0x7B00`), DAC digital volume `0x610..0x613 = 0x01B4`.
      - `Rock`: `(+4, +1, -2, +2, +4 dB)`, `ena = 1` (`0x8355`, `0x7400`), DAC digital volume `0x610..0x613 = 0x01B4`.
  - **Explicit `user_muted` Latch:**
    - `audio_out` caches `user_muted`, `eq_preset`, and `output_route` across stopped/idle states and track switches. Adjusting `audio_out_volume()` while `user_muted == true` updates `codec_volume` (and PGA gain registers `0x1C/0x1D/0x26/0x27` without calling `wm8994_SetMute(AUDIO_MUTE_OFF)`!) so changing volume while muted never accidentally unmutes audio unless the user taps `Mute` again; when `running && !paused && !user_muted && codec_volume > 0`, `AIF1 DAC` soft-mute (`0x420`/`0x422`) is unmuted.

### 3.3 Fixed-Point 12-Band Spectrum & Stereo VU Analyzer (`#9`, `middleware/spectrum.h`, `middleware/spectrum.c`)

- **`SpectrumSnapshot`:**
  ```c
  #define SPECTRUM_BANDS 12U

  typedef struct {
      uint8_t bands[SPECTRUM_BANDS]; /* 0..100 scaled height */
      uint8_t vu_left;               /* 0..100 */
      uint8_t vu_right;              /* 0..100 */
      uint32_t sequence;
  } SpectrumSnapshot;
  ```
- **Integer-Only Algorithm (`--fpu=None`):**
  - On each decoded/refilled `1152`-frame stereo `int16_t` block in `player_audio_task`:
    - Computes L and R peak/mean-abs levels (`vu_left`, `vu_right` mapped via fast integer piecewise/log2 lookup table onto `0..100`).
    - Runs 12 fixed-point `Q14` second-order Goertzel resonators over `N = 256` mono-summed `(L + R) >> 1` samples (strided `4:1` across `1024` frames -> effective `fs_eff = sample_rate / 4`, i.e., `8 / 11.025 / 12 kHz`, giving sharp frequency resolution down to `63 Hz` for bands `{63, 100, 160, 250, 400, 630, 1000, 1600, 2500, 3500, 4500, 5500}` Hz, plus a high-band first-difference HF energy estimator for Bands 10–11 above `fs_eff / 2` covering `6–16 kHz`!).
    - Applies ballistic attack/decay smoothing (`fast attack`, `-6/frame` decay) in `player_ui.c` (+ peak-hold indicators) and clears cleanly to `0` when `Paused`, `Stopped`, or `Muted`.

### 3.4 UI Layout & Persistence (`app/player_ui.c`, `middleware/persist_store.*`)

- **Backward-Compatible `PersistRecord` (`PERSIST_VERSION = 1U`, `2048 B` unchanged):**
  - Uses existing `reserved0` for `eq_preset` (`0..3`, existing saved records have `0` = `AUDIO_EQ_FLAT`) and `reserved1[0]` for `output_route` (`0..2`, existing saved records have `0` = `AUDIO_ROUTE_HEADPHONE`), reducing `reserved1` to `83 B` with zero size or version bump! (`muted` intentionally starts `false` on cold/warm boot.)
- **`Now playing` `480×272` Layout:**
  - **Root Header (`y = 0..35`):**
    - `screen_title` (`"Now playing"`, `(8, 6)`, `118×24`, `montserrat_16`)
    - `fav_button` (`"Fav"` / `"Fav *"`, `(128, 2)`, `58×30`)
    - `vis_button` (`"Vis"`, `(190, 2)`, `50×30`, toggles `vis_curtain`)
    - `audio_button` (`"Audio"`, `(244, 2)`, `60×30`, toggles `audio_curtain`)
    - `lyrics_toggle` (`"Lyrics"`, `(308, 2)`, `68×30`, toggles `lyrics_curtain`)
    - `navigation` (`"Library"`, `(380, 2)`, `92×30`)
    - `vis_curtain`, `audio_curtain`, and `lyrics_curtain` share the `(10, 4, 460×100)` upper deck and are mutually exclusive (`vis_curtain` renders 12 cyan/teal vertical bars + peak-hold ticks + L/R horizontal VU meters; `audio_curtain` renders 4 EQ preset buttons `Flat`/`Bass`/`Vocal`/`Rock` on row 1 and 3 Route buttons `HP`/`Spk`/`Both` + codec rate badge on row 2).
  - **Volume & Mute Row (`y = 188..220`):**
    - `playback_status` (`(10, 192)`, `110×22`)
    - `volume_slider` (`(126, 199)`, `278×6`)
    - `mute_button` (`"Mute"` / `"Muted"`, `(412, 187)`, `58×30`, accented when muted).
