# Phase 4 Design — Browser SD Card Uploader & Basic Track Management (`v1.5.0-sec3`)

**Date:** 2026-12-26  
**Target:** STM32F746G-Discovery (`SY-RTOS`, `--fpu=None`, integer-only, zero C heap, unmodified ST SBSFU `boot/`)  
**Base:** `main` (`cdcb265`, `v1.4.0-sec3`)  
**Status:** Draft (pending Builder Check & user approval)

---

## 1. Intent & Why

Phase 3 added three LAN audio sources (`UDP 4010`, `WebSocket /ws/audio`, `HTTP/ICY Radio`). Phase 4 closes the loop on the local SD card library: let the user **drag-and-drop audio files (plus sidecar `.lrc` lyrics / cover art) directly from any browser on the LAN onto the SD card**, **delete single tracks**, **check SD free space**, and **automatically rescan the library** — all without unplugging the microSD card or plugging in USB.

## 2. Goals, Non-Goals & Anti-Goals

### Goals
- **Browser multi-file streaming upload** (`POST /api/upload?path=...`, raw binary body + exact `Content-Length`) reusing `/api/ota`'s zero-buffering streaming HTTP architecture (handles multi-tens-of-MB FLAC/WAV/M4A files with **0 B** whole-file buffering).
- **Atomic writes & failure cleanup:** Write to `<dir>/<name>.part` first, then `f_sync()` + `f_close()` + `f_rename()` onto the final path on clean completion. On abort, disconnect, link drop, size mismatch, or I/O error, close and `f_unlink()` the `.part` file so half-written songs never pollute the library.
- **Target directory selection:** Upload to `/` (root) or `/upload` (auto-created via `f_mkdir("/upload")` when missing) or a validated single-level safe subdirectory.
- **Single-track deletion:** `POST /api/sd/delete {"index":N}` deletes the track at library index `N` (resolved server-side from the current library index — safer than accepting an arbitrary raw path from the browser) and triggers auto-rescan.
- **SD free/total space reporting:** `GET /api/sd` reports `mounted`, `freeBytes` (or `freeMb`), `totalBytes` (or `totalMb`), and upload state (`IDLE`/`UPLOADING`/`ERROR`, `received`, `total`, `path`, `err`).
- **Auto-rescan after batch upload / delete:** Trigger library rescan cleanly once upload completes (or once at the end of a multi-file browser batch via `POST /api/control {"cmd":"rescan"}` when uploading multiple files so we don't rescan mid-batch).
- **Strict SD exclusivity & preemption:** Before writing or deleting, stop active playback (SD or Network Audio) and park `player_reader_task` cleanly so FatFs is never accessed concurrently by two tasks. Reject uploads/deletes with `HTTP 409 Conflict` while `USB MSC`, `LAN OTA`, or `Alarm RINGING` is active.
- **Zero C heap, pure integer (`--fpu=None`), zero `third_party/*` or `boot/` edits.**

### Non-Goals
- No `multipart/form-data` parser (browsers send raw `File` directly via `fetch(..., { method: "POST", body: file })`).
- No arbitrary folder creation UI, rename UI, move UI, or recursive folder delete (Option A scope).
- No background upload while simultaneously playing audio from SD (FatFs + SDMMC1 DMA are single-owner).
- No FTP/SMB/WebDAV server.

### Anti-Goals
- Never corrupt the SD card FAT filesystem through concurrent FatFs calls or leaving open `FIL` handles across errors/link drops.
- Never allow path traversal (`..`, backslashes, drive prefixes, control chars, unsupported extensions).
- Never regress `.sdram` free below `102,400 B` (current headroom is `5,376 B` above the gate) or blow Active Flash (`26,319 B` free on `main`).
- Never modify `boot/` or any `third_party/*` submodule.

## 3. Hard Resource Budgets (`main` = `cdcb265`)

| Region | Free on `main` (`v1.4.0-sec3`) | Phase 4 Budget | Target Remaining |
| --- | ---: | ---: | ---: |
| Active Flash (`A0+P1`, 785,408 B) | `26,319 B` | `~15–20 KiB` (FatFs RW + `net_upload` + HTTP + Web UI gz) | **`>= 6,000 B`** |
| SRAM1 (`P3`, 245,760 B) | `2,764 B` | `~520–600 B` (`NetUpload` state w/ final+part paths; reuse `track_reader.c` static `FIL file`) | **`>= 2,150 B`** |
| `.dma` SRAM2 (`P2`, 16,384 B) | `2,752 B` | `0 B` | `2,752 B` |
| `.sdram` (`P5`, 3,407,872 B) | `107,776 B` (`>= 102,400 B` gate) | `~60 B` (`NetHttpAppOps` ptrs + `upload_conn` + per-conn fields in `s_http`) | **`>= 107,600 B`** |
| `status_report_task` stack | `7,112 / 16,384 B` exact | `<= +1,024 B` (reuse `net_http.c` `local_tail`!) | `<= 8,136 / 16,384 B` |
| Web UI gzip (`tools/net/pack_webui.py`) | `12,249 / 12,288 B` | bump limit to `14,336 B` (`+2 KiB` Flash) | `<= 14,336 B` |

> **Early Flash Gate (Task 1):** Flip FatFs RW (`_FS_READONLY 0`, `_FS_MINIMIZE 0`) and wire `disk_write()` first, then measure exact IAR `Secure` `.map` Flash delta before building the rest of Phase 4. `ff.c` currently compiles at default `-On`; switching `FatFs` group to `-Ohz` (`CCOptStrategy=1`) is available if Active Flash headroom gets tight. `unicode.c` (`ccsbcs.c` CP437) is already linked in `.ewp`, so **zero `third_party/` changes** are needed.

## 4. Approaches Considered

1. **Approach 1 (Selected): Streaming raw-binary `POST /api/upload?path=...` reusing `/api/ota` pattern + `track_reader.c` static `FIL` reuse.**
   - Mirrors the proven `/api/ota` streaming path in `net_http.c`, zero whole-file RAM buffering, zero new `FIL`/`FATFS` buffers, atomic `.part` -> `f_rename`, clean `HTTP 409` arbitration.
2. **Approach 2: `multipart/form-data` upload.**
   - Rejected: adds streaming boundary-parser state machine complexity and Flash cost for zero advantage over browser `fetch(..., { body: file })`.
3. **Approach 3: Raw TCP / FTP server.**
   - Rejected: not usable directly from a browser, needs extra TCP listener slot and protocol state machine.

## 5. Architecture & Module Design

### 5.1 FatFs RW & SD DMA Write (`middleware/fatfs/ffconf.h`, `bsp/sd_diskio.c`)
- `middleware/fatfs/ffconf.h`:
  - Change `_FS_READONLY` from `1` to `0`.
  - Change `_FS_MINIMIZE` from `1` to `0` (enables `f_getfree`, `f_unlink`, `f_mkdir`, `f_rename`, `f_write`, `f_sync`).
  - Keep `_FS_NORTC 1` initially to save Flash (or optional `_FS_NORTC 0` only if free Flash stays comfortably `> 8 KiB`; default decision: **keep `_FS_NORTC 1`** for minimum Flash delta).
  - Keep `_FS_LOCK 0`, `_FS_REENTRANT 0`, `_USE_LFN 1`, `_LFN_UNICODE 1`, `_STRF_ENCODE 3` (matches existing UTF-8 paths).
- `bsp/sd_diskio.c`:
  - Wire `disk_write(BYTE drive, const BYTE *buffer, DWORD sector, UINT count)` to validate `drive == 0U` and call the existing DMA-backed `sd_diskio_write_blocks((uint32_t)sector, (uint32_t)count, buffer)` (returning `RES_OK` on `true`, `RES_ERROR` on `false`).
  - `disk_ioctl(CTRL_SYNC)` already returns `RES_OK` because `sd_diskio_write_blocks()` blocks on the completion semaphore until DMA finishes.

### 5.2 Exclusive SD Access & `track_reader` Write Helpers (`middleware/track_reader.h/.c`, `app/player.h/.c`)
- **Single-owner guarantee:** Reuse `static FATFS filesystem;` and `static FIL file;` inside `middleware/track_reader.c` (**0 B** extra `FIL`/`FATFS` RAM).
- **UTF-16 `TCHAR` encoding (Builder Check fix):** Because `_LFN_UNICODE 1` and `_STRF_ENCODE 3` are set in `ffconf.h`, ALL `track_sd_*` calls MUST encode UTF-8 paths with `filesystem_path_encode()` and use `static const TCHAR drive[]` (`"0:"`) — never raw `const char *`! Keep `static bool opened;` strict: never set `opened = true` on failed `f_open()`, and always call `f_close(&file)` + clear `opened = false` in `track_sd_close_write()` even if `f_sync()` fails.
- Add narrow FatFs RW helpers to `middleware/track_reader.h/.c` (all callable only while the caller holds exclusive SD ownership):
  - `bool track_sd_get_space(uint64_t *free_bytes, uint64_t *total_bytes);` (`f_getfree(drive, &fre_clust, &fs)`)
  - `TrackReadResult track_sd_mkdir(const char *path);` (`f_mkdir`, treats `FR_EXIST` as `TRACK_OK`)
  - `TrackReadResult track_sd_open_write(const char *path);` (`f_open(&file, encoded, FA_CREATE_ALWAYS | FA_WRITE)`)
  - `TrackReadResult track_sd_write(const uint8_t *data, size_t len, size_t *written);` (`f_write(&file, ...)`)
  - `TrackReadResult track_sd_close_write(bool sync);` (optional `f_sync(&file)` then `f_close(&file)`, always clearing `opened`)
  - `TrackReadResult track_sd_unlink(const char *path);` (`f_unlink`, treats `FR_NO_FILE` as `TRACK_NOT_FOUND`)
  - `TrackReadResult track_sd_rename(const char *old_path, const char *new_path);` (`f_unlink(new_path)` if overwriting + `f_rename(old_path, new_path)`)
- **SD exclusivity lock in `app/player.h/.c` (Builder Check fix):**
  - Add `bool player_sd_rw_begin(uint32_t timeout_ms);` / `void player_sd_rw_end(void);` / `bool player_sd_rw_active(void);`:
    - Rejects (`false`) if `usb_session_busy_locked()` is true or `timeout_ms` expires.
    - Sets `stop_requested = true` directly under `shared` mutex (NOT `player_request(PLAYER_COMMAND_STOP)`, which returns `BUSY` if `PLAY`/`SEEK`/`PAUSE` is pending!), wakes `player_audio_task`, and waits (bounded `timeout_ms`) until ALL of: `!reader_active`, `library_snapshot.status != LIBRARY_SCANNING`, `!scan_pending`, `!usb_session_busy_locked()`, `!net_pcm_active`, `!net_stream_active`, `!command_pending`, and `(diagnostics.state == PLAYER_STOPPED || diagnostics.state == PLAYER_ERROR)` (protecting the shared `middleware/filesystem_path.c` `workspace[]`!).
    - Latches `sd_rw_active = true` under `shared`. While `sd_rw_active == true`, `player_request(PLAYER_COMMAND_PLAY | PLAYER_COMMAND_NET_PCM | PLAYER_COMMAND_NET_STREAM | PLAYER_COMMAND_USB_MSC)` AND `player_scan_library()` ALL return `PLAYER_CONTROL_BUSY`!
    - `player_sd_rw_end()` clears `sd_rw_active = false` and wakes `player_reader_task` / `player_audio_task`.
  - Note: `status_report_task` (prio 2) is lower priority than `player_audio_task` (0) and `player_reader_task` (1), so waking them lets them finish and unblock cleanly with zero priority inversion deadlock.
  - **Cached SD space (Builder Check fix):** Cache `free_bytes`/`total_bytes` in `net_service.c` (invalidated after upload commit or delete, and refreshed lazily on `GET /api/sd` only when invalid or explicitly requested) so repeated `GET /api/sd` polling never triggers a synchronous FAT32 table scan inside `status_report_task`!

### 5.3 Zero-Heap Upload State Machine (`middleware/net/net_upload.h/.c`)
- Small, pure-C, host-testable module (`NetUpload` struct `<= 520 B` in SRAM1 BSS holding `final_path[192]` + `part_path[197]` + `err[64]` + state/counters, **0 B** `.sdram`, **0 B** heap).
- Decoupled via `NetUploadIo` callback table (`begin`, `write`, `commit`, `abort`, `get_space`, `delete_path`), matching `net_ota.h`!
- **Path & extension validation (`net_upload_validate_path` — Builder Check fix):**
  - Decodes **raw query bytes** directly (NOT via `net_http_query_param()`, which turns `+` into space and silently truncates `%00` / ignores malformed `%`!).
  - Rejects malformed `%` escapes, `%00`, keeps literal `+` intact in filenames.
  - Normalizes to `0:/...` internally (matching `library_index` in `app/player.c`) and exposes clean `/...` in JSON responses.
  - Rejects empty path, length `>= 192 B` (matching `FIL` path limits), control chars (`< 0x20`, `0x7F`), backslashes `\`, `:` (drive injection), `*`, `?`, `"`, `<`, `>`, `|`, trailing `.` or ` ` on any component, `.` or `..` segments, and depth `> 2` directories.
  - Strict case-insensitive extension whitelist:
    - Audio: `.mp3`, `.wav`, `.aif`, `.aiff`, `.flac`, `.m4a`, `.ape`
    - Sidecar: `.lrc`, `.jpg`, `.jpeg`, `.png`
  - Rejects `content_length == 0U` (`400 empty file`) or `content_length > 512 MiB` (`413 file too large`).
  - Computes atomic temp path `<dir>/<stem_or_name>.part` (keeping length bounded inside the path buffer; if appending `.part` would overflow, reject with `400 path too long`).
- **Write flow:**
  - `net_upload_begin(u, raw_path, content_length, &err)`: validates path & size, checks free space if available (with small safety margin e.g. `64 KiB`), ensures parent dir (for `/upload/...`), opens `.part` file (`409` if already uploading, `507` if insufficient space, `400` if invalid path/ext, `500` on I/O error).
  - `net_upload_write(u, data, len, &err)`: streams chunk to `.part`, checks `received + len <= content_length`, updates `bytes_written`. On I/O error, calls `abort` (closes & unlinks `.part`) and transitions to `NET_UPLOAD_ERROR`.
  - `net_upload_finish(u, &err)`: requires `received == content_length`; calls `commit(part_path, final_path)` (`f_sync` + `f_close` + `f_unlink(final)` + `f_rename(part, final)`). Returns `200` on success, `400` on size mismatch (and aborts `.part`), `500` on I/O error.
  - `net_upload_abort(u)`: idempotent — if active, closes & unlinks `.part`, releases SD lock, transitions to `NET_UPLOAD_IDLE` or `ERROR`.
- **Overwrite & delete rules:**
  - Uploading to an existing filename overwrites it atomically after the full `.part` upload completes (if upload fails halfway, the old file stays untouched!).
  - Deleting via `POST /api/sd/delete {"index":N}` resolves `path` from the library snapshot, calls `player_sd_rw_begin()`, calls `track_sd_unlink(path)`, calls `player_sd_rw_end()`, and requests library rescan.

### 5.4 HTTP Routes (`middleware/net/net_http.h/.c`)
- Reuse the exact same streaming `NET_HTTP_CONN_RECV_OTA` pattern! Add `NET_HTTP_CONN_RECV_UPLOAD` (or generalize streaming upload slot so `ota_conn` and `upload_conn` are mutually exclusive — keeping `NET_HTTP_MAX_CONNS == 4U` unchanged!).
- New `NetHttpRoute` values: `NET_HTTP_ROUTE_SD_GET`, `NET_HTTP_ROUTE_SD_DELETE`.
- New optional NULL-safe `NetHttpAppOps` callbacks:
  - `size_t (*build_sd_json)(void *ctx, char *out, size_t cap);` (`GET /api/sd`)
  - `int (*handle_sd_delete)(void *ctx, const char *body, size_t body_len, char *resp_json, size_t resp_cap);` (`POST /api/sd/delete`)
  - `int (*upload_begin)(void *ctx, const char *query, uint32_t content_length, char *err_msg, size_t err_cap);` (`POST /api/upload?path=...`)
  - `int (*upload_write)(void *ctx, const uint8_t *data, size_t len, char *err_msg, size_t err_cap);`
  - `int (*upload_finish)(void *ctx, char *resp_json, size_t resp_cap);`
  - `void (*upload_abort)(void *ctx);`
- **Full UTF-8 CJK upload query handling (Builder Check fix):** Keep `NET_HTTP_QUERY_MAX == 128U` unchanged (saving `1,536 B` of `.sdram`!). For `POST /api/upload`, slice the raw query string directly out of `hc->buf` (up to `NET_HTTP_MAX_HDR_LEN = 1024U`, supporting long URL-encoded Chinese filenames at **0 B** extra RAM!) and reuse the existing `local_tail` stack buffer in `dispatch_request()` (zero extra `1024 B` stack buffer).
- Return `409 Conflict` immediately on `POST /api/upload` if OTA is active (and vice versa: return `409` on `POST /api/ota` if SD upload is active!).
- Respect `Expect: 100-continue` for `POST /api/upload` (same helper as `/api/ota` — curl and browsers work seamlessly).
- **Important TCP note:** During SD write DMA (`~10–50 ms` per write burst), keep `net_http` `upload_write()` bounded and rely on TCP `rx_window` / `sd_diskio` `os_delay_ms` yielding. Set `tcp_conn->idle_timeout_ms = NET_TCP_OTA_TIMEOUT_MS` (`30000U`).
- **Pre-flight anti-recursion note:** Just like `ota_abort` / `ws_audio_close`, keep `upload_abort()` free of calls back into `net_http` to avoid IAR `Error[Ls017]` recursion cycles.

### 5.5 Application Wiring & Priority Arbitration (`app/net_service.h/.c`, `app/uart_cmd.c`)
- Priority update: `LAN OTA / USB MSC > SD Upload/Delete > Music Alarm > Explicit SD/WS/Radio > Auto UDP 4010` (if an Alarm is currently `RINGING`, reject `POST /api/upload` & `POST /api/sd/delete` with `409 alarm ringing` — do NOT interrupt a ringing alarm!).
- **Validate path/ext/size BEFORE stopping playback:** `upload_begin()` runs `net_upload_validate_path()` and checks `OTA`/`USB`/`Alarm` `409` guards BEFORE calling `stop_all_net_audio(false)` and `player_sd_rw_begin()`, so invalid `400`/`413` requests never kill active playback!
- **Reject conflicting HTTP/WS/Radio requests while `upload_conn != NULL` / `sd_rw_active`:** `handle_ws_upgrade()`, `http_handle_control()` (playback/rescan), `http_handle_stream()`, and `net_service_radio_play()` return `409 Conflict` while an SD upload/delete is in progress.
- **Delete path resolution:** `POST /api/sd/delete {"index":N}` resolves `0:/...` via existing `player_library_path(index, s_path_scratch, sizeof s_path_scratch)`, acquires `player_sd_rw_begin()`, calls `track_sd_unlink()`, invalidates cached SD space, calls `player_sd_rw_end()`, and calls `player_scan_library()`.
- Update `GET /api/sd`:
  ```json
  {"mounted":true,"freeMb":14200,"totalMb":15100,"state":"IDLE","received":0,"total":0,"path":"","err":""}
  ```
- Update `POST /api/upload?path=/upload/song.mp3`:
  - Response on success: `200 {"ok":true,"path":"/upload/song.mp3","bytes":1234567}`
  - Client can pass `&rescan=1` (or call `POST /api/control {"cmd":"rescan"}` once after the last file in a multi-file batch).
- Update `POST /api/sd/delete`:
  - Request: `{"index":12}`
  - Response on success: `200 {"ok":true,"deleted":true,"index":12}` (triggers library rescan cleanly).
- Add UART CLI `sd` (prints free/total MB + upload state) in `app/uart_cmd.c` (tiny, ~10 lines).

### 5.6 Web UI (`tools/net/webui.html`, `tools/net/pack_webui.py`)
- Bump `MAX_GZIP_BYTES` from `12288` to `14336` in `tools/net/pack_webui.py` (and matching assert in `tests/net_http_test.c`).
- Keep **5 tabs** (no 6th tab!): enhance the existing **Library** tab with:
  - Compact **SD Card Upload** card: free/total space readout (`GET /api/sd`), target folder selector (`/` or `/upload`), drag-and-drop / multi-file picker (`accept=".mp3,.wav,.aif,.aiff,.flac,.m4a,.ape,.lrc,.jpg,.jpeg,.png"`), **Upload** button with sequential queue, live per-file progress bar + byte count, error readout, and automatic `POST /api/control {"cmd":"rescan"}` when the batch finishes.
  - Per-row delete button (`×`) in the track list with `confirm("Delete this track?")` -> `POST /api/sd/delete {"index":N}` -> refresh list after rescan.
  - Regenerate `middleware/net/net_webui_asset.h` and verify `node --check` on both raw and packed JS.

## 6. Build, Verification & Live Hardware Plan

### Host Tests (MSVC C11 `/W4 /WX`, Debug & Release)
- `tests/net_upload_test.c`: URL decoding, path traversal / invalid char / extension whitelist rejection, `.part` temp path bounds, free-space `507` rejection, streaming write, atomic commit (`f_sync` + `f_close` + `f_rename`), abort/error/size-mismatch `.part` cleanup, overwrite safety (old file preserved on failed upload).
- `tests/net_http_test.c`: `POST /api/upload?path=...` (with `Expect: 100-continue`, chunked TCP body, abort on disconnect, mutual exclusion `409` vs `/api/ota`), `GET /api/sd`, `POST /api/sd/delete`, bumped gzip bound `<= 14336U`.
- `tests/net_service_test.c`: full upload + delete + `409` suppression during OTA/USB/Alarm + UDP/WS/Radio teardown before upload + `GET /api/sd` JSON escaping.
- `tests/player_test.c`: `player_sd_rw_begin()` / `end()` stops playback cleanly, blocks `PLAY`/`USB_MSC` with `PLAYER_CONTROL_BUSY` while active, times out cleanly when `usb_msc_active`.
- Full `tests/run-host.ps1 -Suite All` (Debug & Release, 0 repo warnings).

### IAR & SBSFU Build
- Add `middleware/net/net_upload.c` to `Net` group (`-Ohs`) in `iar/SY-RTOS-MP3Player.ewp`.
- Update `iar/stack_usage.suc` for new `net_http` / `net_upload` / `track_reader` / `net_service` edges (**0 errors, 0 warnings**, exact `status_report_task` stack).
- Build signed `v1.5.0-sec3.sfb` (`verify-image.py` **PASS**, `.sdram` free `>= 102,400 B`, record exact Active Flash / SRAM1 remaining!).

### Live STM32F746G-Discovery Verification (via 100M LAN OTA `v1.4.0-sec3 -> v1.5.0-sec3`)
1. Deploy signed `v1.5.0-sec3.sfb` over 100M LAN OTA -> verify `fw=1.5.0 sec=3`, LSE RTC, SNTP, settings & existing 287 tracks intact.
2. `GET /api/sd` -> verify valid SD free/total MB and `state="IDLE"`.
3. Upload a real test MP3 file (`curl --data-binary @test.mp3 "http://192.168.31.208/api/upload?path=/upload/phase4_test.mp3"`) -> verify `HTTP 200`, auto-rescan picks up the new track in `GET /api/tracks`, **play it live** (`underrun=0, decErr=0, sdErr=0, ethErr=0`)!
4. Negative checks: path traversal (`path=/../bad.mp3`) -> `400`, disallowed extension (`path=/bad.exe`) -> `400`, aborted partial upload -> `.part` cleaned up (not left in library).
5. Delete the test track via `POST /api/sd/delete {"index":N}` -> verify `HTTP 200`, auto-rescan removes it from `GET /api/tracks`, library returns to original 287 tracks!
6. Record exact `.map` and live results in `docs/sbsfu-uart-update.md`.

## 7. Left to the Builder
- Exact CSS/HTML layout of the Upload card and delete button inside the Library tab (`<= 14,336 B` gzip).
- Whether `ff.c` compiles with `-Ohz` (optimize for size) in `iar/SY-RTOS-MP3Player.ewp` if Active Flash headroom dips below `6,000 B`.
- Exact `iar/stack_usage.suc` entries for `net_upload` / `track_sd_*` callbacks.
