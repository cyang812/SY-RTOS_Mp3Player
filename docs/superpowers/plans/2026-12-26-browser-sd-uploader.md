# Phase 4 Implementation Plan — Browser SD Card Uploader & Basic Track Management

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Enable FatFs write mode (reusing existing `sd_diskio_write_blocks()` DMA), add atomic streaming browser uploads (`POST /api/upload?path=...`), single-track delete (`POST /api/sd/delete`), cached SD free-space reporting (`GET /api/sd`), auto-rescan, and a Library-tab Upload card on STM32F746G-Discovery (`v1.5.0-sec3`), deployed and verified live via 100 Mbps LAN OTA.

**Architecture:** Zero C heap, pure integer (`--fpu=None`), zero `boot/` or `third_party/*` edits. Reuses `track_reader.c`'s existing static `FATFS`/`FIL` behind an exclusive `player_sd_rw_begin()`/`end()` lock (stopping playback & parking `player_reader_task`), streams raw binary uploads via `net_http.c` (slicing long UTF-8 CJK query strings directly from `hc->buf` with 0 B extra `.sdram`), and writes atomically to `<path>.part` before `f_sync` + `f_close` + `f_rename`.

**Tech Stack:** C11, SY-RTOS, FatFs R0.12c (`_LFN_UNICODE 1`, `_STRF_ENCODE 3`), IAR EWARM 9.1 (`CCDiagWarnAreErr=1`, `--require_prototypes`, `--fpu=None`), MSVC C11 host tests (`/W4 /WX`), Python `pack_webui.py`, Node `--check`, ST SBSFU `build-secure.ps1` + `verify-image.py`.

**Spec:** `docs/superpowers/specs/2026-12-26-browser-sd-uploader-design.md`

---

### Task 1: Enable FatFs RW, Wire `disk_write()`, & Early Flash Gate

**Files:**
- Modify: `middleware/fatfs/ffconf.h`
- Modify: `bsp/sd_diskio.c`
- Modify: `tests/sd_diskio_test.c` (verify `disk_write()` forwards to `sd_diskio_write_blocks()`)

- [ ] **Step 1:** Update `middleware/fatfs/ffconf.h`: `_FS_READONLY 0`, `_FS_MINIMIZE 0` (keep `_FS_NORTC 1`, `_USE_LFN 1`, `_LFN_UNICODE 1`, `_STRF_ENCODE 3`).
- [ ] **Step 2:** Wire `disk_write(BYTE drive, const BYTE *buffer, DWORD sector, UINT count)` in `bsp/sd_diskio.c` to validate `drive == 0U` and call `sd_diskio_write_blocks((uint32_t)sector, (uint32_t)count, buffer)` (return `RES_OK` on `true`, `RES_ERROR` on `false`; non-zero drive returns `RES_PARERR`).
- [ ] **Step 3:** Verify `tests/sd_diskio_test.c` covers `disk_write()` success/error/bad-drive cases (run `tests\run-host.ps1 -Suite Storage -Case sd-diskio` Debug & Release).
- [ ] **Step 4 (Early Flash Gate):** Build IAR `Debug` AND `Secure` (`iarbuild.exe` / `build-secure.ps1`) and record exact `ff.o` + Active Flash free (`P1`) delta from `iar/Secure/List/SY-RTOS-MP3Player.map`. If Active Flash free dips below `12,000 B`, switch the `FatFs` group in `iar/SY-RTOS-MP3Player.ewp` to `-Ohz` (`CCOptStrategy=1`) and re-measure.
- [ ] **Step 5:** Commit `feat(fatfs,sd): enable FatFs read-write mode and wire disk_write to DMA`.

---

### Task 2: `track_reader` UTF-16 Write Helpers & `player` Exclusive SD RW Lock

**Files:**
- Modify: `middleware/track_reader.h`
- Modify: `middleware/track_reader.c`
- Modify: `app/player.h`
- Modify: `app/player.c`
- Modify: `tests/track_reader_test.c`
- Modify: `tests/player_test.c`

**Interfaces:**
- Produces in `middleware/track_reader.h`:
  - `bool track_sd_get_space(uint64_t *free_bytes, uint64_t *total_bytes);`
  - `TrackReadResult track_sd_mkdir(const char *path);`
  - `TrackReadResult track_sd_open_write(const char *path);`
  - `TrackReadResult track_sd_write(const uint8_t *data, size_t len, size_t *written);`
  - `TrackReadResult track_sd_close_write(bool sync);`
  - `TrackReadResult track_sd_unlink(const char *path);`
  - `TrackReadResult track_sd_rename(const char *old_path, const char *new_path);`
- Produces in `app/player.h`:
  - `bool player_sd_rw_begin(uint32_t timeout_ms);`
  - `void player_sd_rw_end(void);`
  - `bool player_sd_rw_active(void);`

- [ ] **Step 1:** Add failing tests in `tests/track_reader_test.c` (UTF-16 encode on all `track_sd_*` calls, `opened` stays `false` on failed `f_open`, `track_sd_close_write` always calls `f_close` even if `f_sync` fails, `mkdir` `FR_EXIST -> TRACK_OK`, `unlink` `FR_NO_FILE -> TRACK_NOT_FOUND`, `rename` overwrites target) and `tests/player_test.c` (`player_sd_rw_begin()` sets `stop_requested` even while `PLAY`/`SEEK`/`PAUSE` is pending, waits for `!reader_active && library_snapshot.status != LIBRARY_SCANNING && !scan_pending && !usb_session_busy_locked() && !net_pcm_active && !net_stream_active && !command_pending && (STOPPED|ERROR)`, rejects `PLAY`/`NET_PCM`/`NET_STREAM`/`USB_MSC`/`player_scan_library` with `PLAYER_CONTROL_BUSY` while active, and `player_sd_rw_end()` releases cleanly).
- [ ] **Step 2:** Implement `track_sd_*` reusing existing static `filesystem` + `file` (UTF-16 `TCHAR` via `filesystem_path_encode()` and `static const TCHAR drive[]`) and `player_sd_rw_*` in `app/player.h/.c`.
- [ ] **Step 3:** Run `Storage/track-reader` and `Player` (Debug & Release, 0 warnings).
- [ ] **Step 4:** Commit `feat(player,sd): add UTF-16 FatFs write helpers and exclusive SD RW lock`.

---

### Task 3: Zero-Heap Upload State Machine (`middleware/net/net_upload.h/.c`)

**Files:**
- Create: `middleware/net/net_upload.h`
- Create: `middleware/net/net_upload.c`
- Create: `tests/net_upload_test.c`
- Modify: `tests/run-host.ps1` (add `net-upload` to `Net` suite)

**Interfaces:**
- `NetUploadState` (`NET_UPLOAD_IDLE`, `NET_UPLOAD_RECEIVING`, `NET_UPLOAD_DONE`, `NET_UPLOAD_ERROR`).
- `NetUploadIo` (`begin`, `write`, `commit`, `abort`, `get_space`, `delete_path`).
- `bool net_upload_validate_path(const char *raw_query, size_t raw_query_len, char *fat_path_out, size_t fat_cap, char *disp_path_out, size_t disp_cap, char *part_path_out, size_t part_cap, bool *rescan_out, char *err_out, size_t err_cap);`
- `net_upload_init`, `net_upload_begin`, `net_upload_write`, `net_upload_finish`, `net_upload_abort`, `net_upload_state`, `net_upload_state_name`, `net_upload_get_status`.
- Keeps `sizeof(NetUpload) <= 560U` in SRAM1 BSS (`0 B` `.sdram`, `0 B` heap).

- [ ] **Step 1:** Create failing `tests/net_upload_test.c` covering:
  - **[Review Focus #1]** Raw query UTF-8 CJK filename decoding (e.g. 20+ URL-encoded Chinese chars > 128 B!), literal `+` preserved, malformed `%` rejected, `%00` rejected, `..` / `\` / `:` / `*?\"<>|` / trailing `.` or `' '` / depth > 2 rejected, extension whitelist case-insensitive (`.mp3`/`.wav`/`.aif`/`.aiff`/`.flac`/`.m4a`/`.ape`/`.lrc`/`.jpg`/`.jpeg`/`.png`), `.exe`/`.bin` rejected, `&rescan=1` parsed, `0:/...` internal path + `/...` display path + `<path>.part` bounds check.
  - Size limits (`0 -> 400`, `> 512 MiB -> 413`), free-space margin (`507`), streaming chunks, atomic `commit` on exact `content_length`, size mismatch `400` + `abort`, I/O error -> `500` + `abort`, idempotent `abort` deleting `.part`, overwrite safety (failed upload does not touch existing file).
- [ ] **Step 2:** Implement `middleware/net/net_upload.h/.c`.
- [ ] **Step 3:** Run `Net/net-upload` (Debug & Release, 0 warnings).
- [ ] **Step 4:** Commit `feat(net): add zero-heap streaming SD upload state machine`.

---

### Task 4: HTTP Streaming `/api/upload`, `/api/sd`, `/api/sd/delete` Routes (`net_http`)

**Files:**
- Modify: `middleware/net/net_http.h`
- Modify: `middleware/net/net_http.c`
- Modify: `tests/net_http_test.c`

**Interfaces:**
- Keeps `NET_HTTP_MAX_CONNS == 4U` and `NET_HTTP_QUERY_MAX == 128U` unchanged (`0 B` extra query buffer across `conns[]`!).
- Adds `NET_HTTP_CONN_RECV_UPLOAD`, `NET_HTTP_ROUTE_SD_GET`, `NET_HTTP_ROUTE_SD_DELETE`.
- Appends optional NULL-safe `NetHttpAppOps` callbacks: `build_sd_json`, `handle_sd_delete`, `upload_begin(ctx, raw_query, raw_query_len, content_length, err_msg, err_cap)`, `upload_write`, `upload_finish`, `upload_abort`.
- Slices raw query directly out of `hc->buf` for `POST /api/upload` (reusing `local_tail` stack buffer in `dispatch_request()` — zero extra `1024 B` stack buffer!).
- **[Review Focus #2]** Mutual exclusion: `POST /api/upload` returns `409` while `ota_conn != NULL`; `POST /api/ota` and `GET /ws/audio` return `409` while `upload_conn != NULL`; `Expect: 100-continue` supported on `/api/upload`; disconnect aborts `upload_abort()` once (acyclic, detaches `upload_conn = NULL` before invoking callback!).

- [ ] **Step 1:** Add failing tests to `tests/net_http_test.c` (`POST /api/upload` with > 200 B URL-encoded CJK query, `Expect: 100-continue`, streamed body, abort on disconnect, `409` vs `/api/ota` and `/ws/audio`, `GET /api/sd`, `POST /api/sd/delete`, `405`/`501`).
- [ ] **Step 2:** Implement in `middleware/net/net_http.h/.c`.
- [ ] **Step 3:** Run `Net` suite (Debug & Release, 0 warnings).
- [ ] **Step 4:** Commit `feat(net): add streaming /api/upload, /api/sd, and /api/sd/delete HTTP routes`.

---

### Task 5: Application Wiring (`net_service`, `uart_cmd`) & Library-Tab Web UI

**Files:**
- Modify: `app/net_service.h`
- Modify: `app/net_service.c`
- Modify: `app/uart_cmd.c`
- Modify: `tools/net/pack_webui.py` (`MAX_GZIP_BYTES = 14336`)
- Modify: `tools/net/webui.html`
- Regenerate: `middleware/net/net_webui_asset.h`
- Modify: `tests/net_service_test.c`
- Modify: `tests/uart_cmd_test.c`
- Modify: `tests/net_http_test.c` (bump gzip limit `<= 14336U`)
- Modify: `tests/run-host.ps1` (add `net_upload.c` to `net-service`, stub `player_sd_rw_*` / `track_sd_*` in host mocks)

**Details:**
- Wire `NetUpload s_upload` (SRAM1 BSS) + `NetUploadIo` calling `track_sd_*` inside `app/net_service.c`.
- **[Review Focus #3]** Validate path/ext/size + check `OTA`/`USB`/`Alarm RINGING` `409` guards BEFORE calling `stop_all_net_audio(false)` and `player_sd_rw_begin()`!
- Cache `free_bytes`/`total_bytes` in `net_service.c` (refreshed lazily when invalid, invalidated on upload commit or delete — never runs synchronous FAT32 scan on every `GET /api/sd` poll!).
- `POST /api/sd/delete {"index":N}` resolves path via `player_library_path()`, acquires `player_sd_rw_begin()`, unlinks, invalidates space cache, calls `player_sd_rw_end()`, calls `player_scan_library()`.
- Return `409` on `http_handle_control()` (playback/rescan), `http_handle_stream()`, `net_service_radio_play()`, and `ws_audio_accept()` while `sd_rw_active` / `upload_conn != NULL`.
- Add UART CLI `sd` command in `app/uart_cmd.c`.
- Add compact **SD Card Upload** card + per-row delete `×` inside the **Library** tab of `tools/net/webui.html` (sequential multi-file drag-and-drop queue, `/` or `/upload` folder selector, progress bar, free/total readout, auto-`rescan` after batch completes); keep gzip `<= 14,336 B`, verify `node --check` on raw & packed JS.

- [ ] **Step 1:** Add failing tests in `tests/net_service_test.c` (end-to-end upload/delete/space cache, invalid `400` does NOT stop active playback, `409` during OTA/USB/Alarm, `409` blocking WS/Radio/control during upload) and `tests/uart_cmd_test.c` (`sd` command).
- [ ] **Step 2:** Implement `app/net_service.h/.c`, `app/uart_cmd.c`, `tools/net/pack_webui.py`, `tools/net/webui.html`, regenerate `middleware/net/net_webui_asset.h`, bump gzip assert in `tests/net_http_test.c`, update `tests/run-host.ps1`.
- [ ] **Step 3:** Run `Diagnostics`, `Net`, `Player`, `Ui` (Debug & Release, 0 warnings) + `pack_webui.py` + `node --check` raw & packed JS.
- [ ] **Step 4:** Commit `feat(app,webui): wire SD upload, track delete, free space API, and Library upload UI`.

---

### Task 6: IAR Wiring, Stack Analysis, Signed `v1.5.0-sec3.sfb`, Final Review & Live 100M LAN OTA Verification

**Files:**
- Modify: `iar/SY-RTOS-MP3Player.ewp` (add `middleware\net\net_upload.c` to `Net` group)
- Modify: `iar/stack_usage.suc` (new `net_http` / `net_upload` / `track_sd_*` edges)
- Modify: `docs/sbsfu-uart-update.md`

- [ ] **Step 1:** Wire `net_upload.c` into `iar/SY-RTOS-MP3Player.ewp` and update `iar/stack_usage.suc` (**0 errors, 0 warnings**, exact `status_report_task` stack).
- [ ] **Step 2:** Run full host test suite (`All` Debug & Release, 0 repo warnings) + IAR `Debug` + signed `Secure` `v1.5.0-sec3.sfb` (`verify-image.py` **PASS**, `.sdram` free `>= 102,400 B`, record exact Flash/SRAM1/`.dma`/`.sdram`/stack numbers).
- [ ] **Step 3:** Commit IAR wiring: `build(iar): wire Phase 4 net_upload module and stack analysis`.
- [ ] **Step 4:** Run Final Whole-Branch Review (`cdcb265..HEAD`, `Model: "pro"`) + single fix wave if needed.
- [ ] **Step 5:** Deploy `v1.5.0-sec3.sfb` live to `192.168.31.208` via 100M LAN OTA (`v1.4.0-sec3 -> v1.5.0-sec3`), verify `GET /api/sd`, upload a real MP3 (and a Chinese-named MP3!), auto-rescan, **play uploaded MP3 live**, verify negative checks (`/../bad.mp3 -> 400`, `.exe -> 400`, aborted partial upload cleans up `.part`), delete uploaded test tracks and verify library returns to exact original track count with `underrun=0, decErr=0, sdErr=0, ethErr=0`!
- [ ] **Step 6:** Record `.map` + live verification evidence in `docs/sbsfu-uart-update.md`, commit, clean up SDD workspace, and finish via `finishing-a-development-branch`.
