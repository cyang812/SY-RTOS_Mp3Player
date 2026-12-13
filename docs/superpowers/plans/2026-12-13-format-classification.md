# Audio Format Classification & Library Capacity Expansion Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Add first-class audio format classification (`Formats` tab with per-format counts and color-coded badges, full 6-format `Fmt: <X>` dock filter across all tabs, filter-aware folders/playlists, backward-compatible persistence, UART format/UI commands) and raise `LIBRARY_MAX_TRACKS` from `256` to `1,024` within the existing `256 KiB` `.sdram` budget.

**Architecture:** Replace `LibraryIndex`'s fixed `256 × 1024 B` path table with a `252 KiB` packed UTF-8 pool plus `1,024 × 4 B` offset table accessed via `static inline` helpers, cache per-format counts in `player.c`, move `playlist_list_folder()` scratch arrays off the task stack while adding format filtering, extend `PersistRecord` v1 in-place via `reserved1[0..1]` (`format_filter`, `queue_format_filter`) plus `PERSIST_QUEUE_FORMAT`, add the 5th `Formats` header tab and thread-safe UI browse bridge in `player_ui.c`, and expose `formats`, filtered `tracks`, and `ui` over UART in `uart_cmd.c`.

**Tech Stack:** C11 (`--fpu=None`, zero C heap), SY-RTOS, LVGL 9, FatFs, MSVC host tests (`/W4 /WX`), IAR EWARM 9.1 (`CCDiagWarnAreErr=1`), `mcu-debug-mcp` & `serialbot` MCP for live STM32F746G-DISCO verification.

**Spec:** [docs/superpowers/specs/2026-12-13-format-classification-design.md](../specs/2026-12-13-format-classification-design.md)

## Global Constraints

- Target hardware: STM32F746G-Discovery (`480×272` RGB565, fixed 180° rotation, Cortex-M7 `--fpu=None`, `__ICFEDIT_size_heap__ = 0`).
- External submodules (`third_party/lvgl`, `third_party/stm32cubef7`, `third_party/sy-rtos`) remain untouched.
- `.sdram` (`0xC04C0000..0xC07FFFFF`) free headroom remains `>= 100 KiB`; internal SRAM (`RAM_region`) keeps `>= 10 KiB` free; `player_ui_task` stack keeps `>= 25%` (`>= 4 KiB`) untouched watermark; `iar/stack_usage.suc` stays clean.
- DMA2D fast-path invariants in `docs/ui-display-invariants.md` remain intact; real-time audio deadlines (`underrun=0`, `dec_err=0`, `sd_err=0`) remain clean.
- `PersistRecord` stays `PERSIST_VERSION = 1U` and `2048 B` exact; existing BKPSRAM/QSPI v1 records with zeroed `reserved1` load cleanly as `(ALL, ALL)`.
- Existing UART `tracks [offset] [limit]` syntax and exact unfiltered reply format remain 100% backward-compatible.
- All host suites pass under MSVC `/W4 /WX` (`Debug` and `Release`); IAR EWARM 9.1 `Debug` builds with 0 errors and 0 warnings.

## Review Focus

1. **Packed path pool exhaustion before `1,024` tracks:** Long UTF-8 paths filling `LIBRARY_PATH_POOL_BYTES` (`252 KiB`) with `< 1,024` tracks must return `LIBRARY_LIMIT` (`FR_NOT_ENOUGH_CORE`), close all open FatFs `DIR` handles, and leave collected tracks sorted and safely readable via `library_track_path()`.
2. **Legacy v1 `PersistRecord` compatibility & out-of-range rejection:** Zeroed bytes at offsets `1968..1969` load as `format_filter = 0`, `queue_format_filter = 0`; raw records with `format_filter > 6`, `queue_format_filter > 6`, or `queue_kind > PERSIST_QUEUE_FORMAT` are rejected even when CRC-32 matches.
3. **Empty subfolder under active dock format filter vs deleted subfolder:** Filtering `Folders` to `FLAC` inside an MP3-only subfolder must stay in that subfolder showing `0 folders, 0 tracks` (preserving `↑ Up`) rather than auto-resetting to `"0:"`; only an unfiltered empty non-root folder auto-resets to `"0:"`.
4. **Rescan / cold-boot removal of all tracks in an opened format category:** When all tracks of `opened_format` disappear on rescan, `Formats` tab falls back cleanly to `opened_format = AUDIO_FORMAT_UNKNOWN` (overview); on cold-boot restore, a missing persisted `PERSIST_QUEUE_FORMAT` track falls back cleanly to `All` queue without invalid indices.
5. **Double-filter prevention & safe cross-task UART UI actions:** On `Formats` tab `filter_button` is disabled (displaying `Fmt: <opened_format>` or `Fmt: All`), and UART `ui` commands queued from `status_report_task` execute exclusively inside `player_ui_step()` on `player_ui_task` with bounds checks against scanning / out-of-range row indices.

## File Map

| File | Responsibility |
| --- | --- |
| `middleware/decoders/audio_format.h` | Add `AUDIO_FORMAT_COUNT` sentinel to `AudioFormat`. |
| `middleware/library.h`, `middleware/library.c` | Packed `252 KiB` path pool + `1,024` track offsets, `static inline` `library_track_path()` & `library_append_path()`, in-place offset sorting in `library_scan()`. |
| `middleware/playlist.h`, `middleware/playlist.c` | Off-stack folder scratch buffers, `library_track_path()` reads, `playlist_list_folder_filtered()`. |
| `app/player.h`, `app/player.c` | Cached `library_format_counts[]`, `player_library_format_counts()`, `player_list_folder_filtered()`, `library_track_path()` in `player_library_path()`. |
| `middleware/persist_store.h`, `middleware/persist_store.c` | `PERSIST_QUEUE_FORMAT`, `format_filter` & `queue_format_filter` at `PersistRecord` offsets `1968..1969`, validation & pack/unpack. |
| `app/ui_list_window.h`, `app/ui_list_window.c` | Full 6-format `UiFormatFilter` (`All/FLAC/M4A/MP3/WAV/APE/AIFF`), `UI_LIST_BROWSER_TABS = 5U`, `ui_list_filter_button_caption()`, `AudioFormat` conversions. |
| `app/player_ui.h`, `app/player_ui.c` | 5-tab header bar (`Formats`), 2-level `Formats` overview & drill-in, `Fmt: <X>` dock filter, filter-aware `Folders`/`Lists`, persistence save/restore, thread-safe `player_ui_request_action()` & `player_ui_get_browse_state()`. |
| `app/uart_cmd.c` | `formats`, backward-compatible filtered `tracks [format] [offset] [limit]`, `ui status|tab|format|filter|play`. |
| `tests/run-host.ps1` | Add `audio_format.c` to `player`, `player-real-decoder`, and `uart-cmd` test targets. |
| `tests/*_test.c` | Focused TDD tests covering all new behavior and the 5 Review Focus items. |
| `docs/phase-two-player.md` | Document new UART commands (`formats`, filtered `tracks`, `ui`) and `Formats` tab if command list exists there. |

---

### Task 1: Compact `LibraryIndex` (1,024 Tracks) & Filter-Aware `playlist_list_folder_filtered`

**Files:**
- Modify: `middleware/decoders/audio_format.h`
- Modify: `middleware/library.h`
- Modify: `middleware/library.c`
- Modify: `middleware/playlist.h`
- Modify: `middleware/playlist.c`
- Test: `tests/library_test.c`, `tests/playlist_test.c`

**Interfaces:**
- Consumes: `audio_format_from_path(const char *path)` (`middleware/decoders/audio_format.h`)
- Produces:
  - `AUDIO_FORMAT_COUNT` in `middleware/decoders/audio_format.h`
  - `#define LIBRARY_MAX_TRACKS 1024U`, `#define LIBRARY_PATH_POOL_BYTES (252U * 1024U)` in `middleware/library.h`
  - `static inline const char *library_track_path(const LibraryIndex *index, uint32_t row)` in `middleware/library.h`
  - `static inline bool library_append_path(LibraryIndex *index, const char *path)` in `middleware/library.h`
  - `void playlist_list_folder_filtered(const LibraryIndex *library, const char *folder, AudioFormat format_filter, uint32_t *total_subfolders, uint32_t subfolder_offset, PlaylistFolderEntry *subfolders, uint32_t subfolder_capacity, uint16_t *direct_tracks, uint32_t *direct_track_count, uint32_t direct_track_capacity)` in `middleware/playlist.h`

- [ ] **Step 1: Write failing tests in `tests/library_test.c` and `tests/playlist_test.c`**
  - Update `tests/library_test.c` to use `library_track_path(&library, idx)`, assert `LIBRARY_MAX_TRACKS == 1024U`, `sizeof(LibraryIndex) <= 262208U`, verify 1,024-track reverse sort (`%04u`), and add a **Review Focus #1** test where long ~512 B paths exhaust `LIBRARY_PATH_POOL_BYTES` before 1,024 tracks, asserting `LIBRARY_LIMIT`, `library.error == FR_NOT_ENOUGH_CORE`, `handles == 0`, `library.count > 0 && library.count < LIBRARY_MAX_TRACKS`, and sorted readable paths via `library_track_path()`.
  - Update `tests/playlist_test.c` to use `library_track_path()` and `library_append_path()`, and add `test_folder_format_filtering()` verifying `playlist_list_folder_filtered()` with `AUDIO_FORMAT_FLAC`, `AUDIO_FORMAT_M4A`, and `AUDIO_FORMAT_MP3` omits subfolders containing zero matching tracks and reports exact filtered subfolder `track_count` and direct tracks.

- [ ] **Step 2: Run targeted host tests to confirm RED**
  - Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Storage -Case library`
  - Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Storage -Case playlist`
  - Expected: FAIL (compile error: `library_track_path`, `library_append_path`, `playlist_list_folder_filtered` undefined).

- [ ] **Step 3: Implement `AUDIO_FORMAT_COUNT`, packed `LibraryIndex`, and `playlist_list_folder_filtered()`**
  - Add `AUDIO_FORMAT_COUNT` to `AudioFormat` in `middleware/decoders/audio_format.h`.
  - Update `middleware/library.h` with `LIBRARY_MAX_TRACKS 1024U`, `LIBRARY_PATH_POOL_BYTES (252U * 1024U)`, `pool_used`, `path_offsets[LIBRARY_MAX_TRACKS]`, `path_pool[LIBRARY_PATH_POOL_BYTES]`, and `static inline` `library_track_path()` / `library_append_path()`.
  - Update `middleware/library.c` so `library_scan()` appends via `library_append_path()` (setting `FR_NOT_ENOUGH_CORE` / `LIBRARY_LIMIT` on failure) and sorts `index->path_offsets[0..count-1]` in place without `sort_path` or a 1024-entry `order[]` (`playlist_scan()` uses `uint16_t playlist_order[PLAYLIST_MAX_COUNT]`).
  - Update `middleware/playlist.h` and `middleware/playlist.c`: read all library paths via `library_track_path()`, move `sub_rep`, `sub_counts`, `direct_indices` to file-scope `static` arrays in `playlist.c`, implement `playlist_list_folder_filtered()` skipping tracks whose `audio_format_from_path(p) != format_filter` when `format_filter != AUDIO_FORMAT_UNKNOWN`, and keep `playlist_list_folder()` as a thin wrapper passing `AUDIO_FORMAT_UNKNOWN`.

- [ ] **Step 4: Run `library` and `playlist` host tests to confirm GREEN**
  - Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Storage -Case library`
  - Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Storage -Case playlist`
  - Expected: PASS on both.

- [ ] **Step 5: Commit Task 1**
  - Commit `middleware/decoders/audio_format.h`, `middleware/library.h`, `middleware/library.c`, `middleware/playlist.h`, `middleware/playlist.c`, `tests/library_test.c`, `tests/playlist_test.c`.

---

### Task 2: Player Format Counts Cache & Filtered Folder API

**Files:**
- Modify: `app/player.h`
- Modify: `app/player.c`
- Modify: `tests/player_test.c`
- Modify: `tests/run-host.ps1`

**Interfaces:**
- Consumes: `AUDIO_FORMAT_COUNT`, `audio_format_from_path()`, `library_track_path()`, `library_append_path()`, `playlist_list_folder_filtered()`
- Produces:
  - `void player_library_format_counts(uint32_t counts[AUDIO_FORMAT_COUNT])` in `app/player.h`
  - `void player_list_folder_filtered(const char *folder, AudioFormat format_filter, uint32_t *total_subfolders, uint32_t subfolder_offset, PlaylistFolderEntry *subfolders, uint32_t subfolder_capacity, uint16_t *direct_tracks, uint32_t *direct_track_count, uint32_t direct_track_capacity)` in `app/player.h`

- [ ] **Step 1: Update `tests/player_test.c` stubs and add failing tests for format counts & filtered folder listing**
  - Update `tests/player_test.c`'s stub `library_scan()` to populate `index` via `library_append_path()` with mixed formats (`MP3`, `FLAC`, `M4A`, `WAV`).
  - Add assertions verifying `player_library_format_counts(counts)` returns exact per-format counts after scan (and zeroes when not ready/scanning) and `player_list_folder_filtered("0:", AUDIO_FORMAT_FLAC, ...)` returns only FLAC-containing subfolders and direct FLAC tracks.
  - Add `'middleware\decoders\audio_format.c'` to `player` and `player-real-decoder` `Sources` in `tests/run-host.ps1`.

- [ ] **Step 2: Run `player` host test to confirm RED**
  - Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Player -Case player`
  - Expected: FAIL (`player_library_format_counts`, `player_list_folder_filtered` undefined).

- [ ] **Step 3: Implement in `app/player.h` and `app/player.c`**
  - Include `"audio_format.h"` in `app/player.h`, declare `player_library_format_counts()` and `player_list_folder_filtered()`.
  - In `app/player.c`:
    - Update `player_library_path()` to use `library_track_path(&library_index, index)`.
    - Add `static uint32_t library_format_counts[AUDIO_FORMAT_COUNT];`, recompute it inside `execute_library_scan()` right after `library_scan()` finishes under `lock_shared()` (zeroed on `LIBRARY_SCANNING` / `LIBRARY_EMPTY` / `LIBRARY_ERROR`), and expose via `player_library_format_counts()`.
    - Implement `player_list_folder_filtered()` calling `playlist_list_folder_filtered()` under `lock_shared()`, and delegate `player_list_folder()` to it with `AUDIO_FORMAT_UNKNOWN`.

- [ ] **Step 4: Run `Player` suite to confirm GREEN**
  - Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Player`
  - Expected: PASS (`player` and `player-real-decoder`).

- [ ] **Step 5: Commit Task 2**
  - Commit `app/player.h`, `app/player.c`, `tests/player_test.c`, `tests/run-host.ps1`.

---

### Task 3: Backward-Compatible Format Filter & Queue Persistence

**Files:**
- Modify: `middleware/persist_store.h`
- Modify: `middleware/persist_store.c`
- Test: `tests/persist_store_test.c`

**Interfaces:**
- Consumes: existing `PersistRecord` v1 layout (`2048 B`, `reserved1` starting at offset `1968`)
- Produces:
  - `PERSIST_QUEUE_FORMAT = 4` in `PersistQueueKind`
  - `#define PERSIST_MAX_FORMAT_FILTER 6U`
  - `uint8_t format_filter;` (offset `1968`) and `uint8_t queue_format_filter;` (offset `1969`) in `PersistRecord` and `PersistState`

- [ ] **Step 1: Write failing persistence tests in `tests/persist_store_test.c` (covers Review Focus #2)**
  - Add `test_format_filter_persistence_and_legacy_v1()`:
    - Assert `(uint8_t)PERSIST_QUEUE_FORMAT == 4U`.
    - Round-trip every valid `format_filter` (`0..6`), `queue_format_filter` (`0..6`), and `queue_kind = PERSIST_QUEUE_FORMAT` across BKPSRAM and cold QSPI.
    - Construct a legacy v1 raw record with zeroed bytes `1968..1969` and valid CRC-32; assert `persist_load()` succeeds with `format_filter == 0U` and `queue_format_filter == 0U`.
    - Assert raw records with `format_filter == 7U`, `queue_format_filter == 7U`, or `queue_kind == 5U` (valid CRC-32) are rejected by `persist_load()`, and invalid `PersistState` is rejected by `persist_save()`.

- [ ] **Step 2: Run `persist-store` test to confirm RED**
  - Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Storage -Case persist-store`
  - Expected: FAIL (`PERSIST_QUEUE_FORMAT`, `format_filter`, `queue_format_filter` undefined).

- [ ] **Step 3: Implement in `middleware/persist_store.h` and `middleware/persist_store.c`**
  - Add `PERSIST_QUEUE_FORMAT = 4`, `#define PERSIST_MAX_FORMAT_FILTER 6U`, `format_filter` & `queue_format_filter` in `PersistRecord` (`reserved1[74]`) and `PersistState`.
  - Add `_Static_assert` checks for `format_filter == 1968U`, `queue_format_filter == 1969U`, `reserved1 == 1970U`, `sizeof(PersistRecord) == 2048U`.
  - Update `state_valid()`, `record_valid()`, `unpack_record()`, `pack_record()`, and `persist_defaults()` in `middleware/persist_store.c`.

- [ ] **Step 4: Run `persist-store` test to confirm GREEN**
  - Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Storage -Case persist-store`
  - Expected: PASS.

- [ ] **Step 5: Commit Task 3**
  - Commit `middleware/persist_store.h`, `middleware/persist_store.c`, `tests/persist_store_test.c`.

---

### Task 4: Complete 6-Format `UiFormatFilter` & 5-Tab `UiListWindow`

**Files:**
- Modify: `app/ui_list_window.h`
- Modify: `app/ui_list_window.c`
- Test: `tests/ui_list_window_test.c`

**Interfaces:**
- Consumes: `AudioFormat` (`middleware/decoders/audio_format.h`)
- Produces:
  - `#define UI_LIST_BROWSER_TABS 5U`
  - `UiFormatFilter` values: `ALL=0, FLAC=1, M4A=2, MP3=3, WAV=4, APE=5, AIFF=6, COUNT=7`
  - `int32_t saved_scroll_y[UI_LIST_BROWSER_TABS]` in `UiListWindow`
  - `const char *ui_list_filter_button_caption(UiFormatFilter filter)`
  - `AudioFormat ui_list_filter_to_audio_format(UiFormatFilter filter)`
  - `UiFormatFilter ui_list_filter_from_audio_format(AudioFormat format)`

- [ ] **Step 1: Write failing tests in `tests/ui_list_window_test.c`**
  - Assert `UI_LIST_BROWSER_TABS == 5U` and all 5 `saved_scroll_y[]` entries initialize to `0`.
  - Assert `UI_FORMAT_FILTER_COUNT == 7U`, captions (`"All"`, `"FLAC"`, `"M4A"`, `"MP3"`, `"WAV"`, `"APE"`, `"AIFF"`), button captions (`"Fmt: All"`, `"Fmt: FLAC"`, `"Fmt: M4A"`, `"Fmt: MP3"`, `"Fmt: WAV"`, `"Fmt: APE"`, `"Fmt: AIFF"`), case-insensitive path matching for `M4A` and `APE`, and round-trip `ui_list_filter_to_audio_format()` / `ui_list_filter_from_audio_format()`.
  - Also test `ui_list_compute_window()` on a 1,024-item list.

- [ ] **Step 2: Run `ui-list-window` test to confirm RED**
  - Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Ui -Case ui-list-window`
  - Expected: FAIL (`UI_FORMAT_FILTER_M4A`, `ui_list_filter_button_caption`, etc. undefined).

- [ ] **Step 3: Implement in `app/ui_list_window.h` and `app/ui_list_window.c`**
  - Update `UiFormatFilter`, `UI_LIST_BROWSER_TABS`, `saved_scroll_y[UI_LIST_BROWSER_TABS]`, `ui_list_format_matches()`, `ui_list_filter_caption()`, and add `ui_list_filter_button_caption()`, `ui_list_filter_to_audio_format()`, `ui_list_filter_from_audio_format()`.

- [ ] **Step 4: Run `ui-list-window` test to confirm GREEN**
  - Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Ui -Case ui-list-window`
  - Expected: PASS.

- [ ] **Step 5: Commit Task 4**
  - Commit `app/ui_list_window.h`, `app/ui_list_window.c`, `tests/ui_list_window_test.c`.

---

### Task 5: `Formats` Tab UI, Filter-Aware `Folders`/`Lists`, Persistence Restore & Cross-Task Browse Bridge

**Files:**
- Modify: `app/player_ui.h`
- Modify: `app/player_ui.c`
- Test: `tests/player_ui_test.c`

**Interfaces:**
- Consumes: `player_library_format_counts()`, `player_list_folder_filtered()`, `PERSIST_QUEUE_FORMAT`, `PersistState.format_filter`/`queue_format_filter`, `UiFormatFilter` helpers from Task 4
- Produces:
  - `PlayerUiActionKind` (`PLAYER_UI_ACTION_TAB`, `PLAYER_UI_ACTION_FORMAT`, `PLAYER_UI_ACTION_FILTER`, `PLAYER_UI_ACTION_PLAY_ROW`)
  - `PlayerUiBrowseState` (`screen`, `tab`, `opened_format`, `filter`, `total_items`, `queue_kind`, `queue_filter`, `queue_count`)
  - `bool player_ui_request_action(PlayerUiActionKind kind, uint32_t value)` in `app/player_ui.h`
  - `void player_ui_get_browse_state(PlayerUiBrowseState *snapshot)` in `app/player_ui.h`

- [ ] **Step 1: Update `tests/player_ui_test.c` stubs and add failing UI tests (covers Review Focus #3, #4, #5)**
  - Update `build_stub_library_index()` to use `static LibraryIndex` + `library_append_path()`, and add stubs for `player_library_format_counts()` and `player_list_folder_filtered()`.
  - Update existing header-bar overlap test (`lib_hdr[8]` including `"Formats"`) and existing `filter_button` test (`"Fmt: All"` cycling all 7 values including `M4A` and `APE`).
  - Add focused tests:
    - `Formats` tab overview shows only non-empty formats in lossless-first order (`FLAC` first when present) with accurate counts, color badge, and disabled `filter_button` (`Fmt: All`) (**Review Focus #5**).
    - Tapping `FLAC` row drills into `Format: FLAC | <N> tracks`, sets disabled `filter_button` to `Fmt: FLAC`, `↑ Up` and re-tapping `Formats` both return to overview, and tapping a track creates `PERSIST_QUEUE_FORMAT` queue persisted with `queue_format_filter = UI_FORMAT_FILTER_FLAC`.
    - Rescan removing all tracks of `opened_format` drops cleanly back to `Formats` overview (**Review Focus #4**).
    - `Folders` tab under `Fmt: FLAC` hides MP3-only subfolders, displays filtered subfolder track counts, and stays in an MP3-only subfolder showing `0 folders, 0 tracks` with `↑ Up` working instead of jumping to `"0:"` (**Review Focus #3**).
    - `Lists` tab overview under `Fmt: WAV` hides non-matching playlists and shows filtered track counts.
    - Cold-boot persistence restore reloads `PERSIST_QUEUE_FORMAT` (`active_tab == BROWSER_TAB_FORMATS`, `opened_format == FLAC`), reloads filtered `PERSIST_QUEUE_FOLDER` / `PERSIST_QUEUE_ALL`, and falls back to `All` when the persisted track is missing (**Review Focus #4**).
    - `player_ui_request_action()` + `player_ui_get_browse_state()` drive `Formats` tab, drill-in, filter change, and row activation safely, rejecting out-of-range row indices and scanning state (**Review Focus #5**).

- [ ] **Step 2: Run `player-ui` host test to confirm RED**
  - Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Ui -Case player-ui`
  - Expected: FAIL (`player_ui_request_action`, `"Formats"`, `"Fmt: All"` missing).

- [ ] **Step 3: Implement in `app/player_ui.h` and `app/player_ui.c`**
  - Declare `PlayerUiActionKind`, `PlayerUiBrowseState`, `player_ui_request_action()`, and `player_ui_get_browse_state()` in `app/player_ui.h`.
  - In `app/player_ui.c`:
    - Add `BROWSER_TAB_FORMATS = 1`, `ROW_KIND_FORMAT`, `tab_formats`, `opened_format`, `view_formats[]`, `view_format_counts[]`, `view_format_count`, `view_playlists[]`, `view_playlist_counts[]`, `active_queue_filter`.
    - Update header geometry (`All` 6/38, `Formats` 48/68, `Folders` 120/66, `Lists` 190/50, `Favs` 244/48, `Stats` 298/52, `USB` 354/46, `Now` 408/64) and visibility toggling in `show_screen()` / `update_tab_accents()`.
    - Share `format_badge_style(AudioFormat, ...)` between `bind_track_slot()` and `bind_format_slot()`, restoring `slot->badge` x-position cleanly between container (`x=342`) and track (`x=314`) bindings.
    - Implement `Formats` overview & drill-in in `rebuild_library()`, `bind_row_item_to_slot()`, `handle_container_item_click()`, `handle_track_item_click()`, `tab_event()`, `up_event()`, and `populate_az_index()`.
    - Update `filter_button` text (`ui_list_filter_button_caption`), disable on `BROWSER_TAB_FORMATS`, persist `persist_state.format_filter` on click, make `Folders` & `Lists` filter-aware (preserving `current_folder` when empty only due to an active filter), and update `sync_favorites_active_queue()` + startup persistence restore for `format_filter`, `queue_format_filter`, and `PERSIST_QUEUE_FORMAT`.
    - Implement critical-section-guarded `player_ui_request_action()` / `player_ui_get_browse_state()` processed inside `player_ui_step()` (including refreshing the browse snapshot after UI mutations).

- [ ] **Step 4: Run `player-ui` test to confirm GREEN**
  - Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Ui -Case player-ui`
  - Expected: PASS.

- [ ] **Step 5: Commit Task 5**
  - Commit `app/player_ui.h`, `app/player_ui.c`, `tests/player_ui_test.c`.

---

### Task 6: UART `formats`, Filtered `tracks`, and `ui` Commands + Full Host, IAR & Live Hardware Verification

**Files:**
- Modify: `app/uart_cmd.c`
- Modify: `tests/uart_cmd_test.c`
- Modify: `tests/run-host.ps1`
- Modify: `docs/phase-two-player.md` (if UART commands are listed there)

**Interfaces:**
- Consumes: `player_library_format_counts()`, `audio_format_from_path()`, `player_ui_request_action()`, `player_ui_get_browse_state()`
- Produces: UART verbs `formats`, `tracks [format] [offset] [limit]`, `ui status|tab|format|filter|play`

- [ ] **Step 1: Add failing tests in `tests/uart_cmd_test.c` and update `tests/run-host.ps1`**
  - Add `'middleware\decoders\audio_format.c'` to `uart-cmd` `Sources` in `tests/run-host.ps1`.
  - In `tests/uart_cmd_test.c`, add stubs for `player_library_format_counts()`, `player_ui_request_action()`, `player_ui_get_browse_state()`, add mixed tracks (`.mp3`, `.wav`, `.flac`, `.m4a`, `.ape`), and test:
    - `formats` emits 6 `[cmd] item format=...` lines in lossless-first order + `[cmd] ok formats status=... total=... flac=... ape=... wav=... aiff=... m4a=... mp3=...`.
    - Existing `tracks 1 2` still emits exact `[cmd] ok tracks status=2 total=... shown=2 offset=1\r\n` (no `format=` suffix).
    - `tracks flac`, `tracks mp3 0 2`, `tracks m4a 0 4` emit real library indices and `[cmd] ok tracks ... format=<fmt>\r\n`; bad args return `[cmd] err tracks reason=bad_args`.
    - `ui status`, `ui tab formats`, `ui format flac`, `ui filter m4a`, `ui play 0`, plus invalid subcommands/args return expected `ok`/`err` replies.

- [ ] **Step 2: Run `uart-cmd` host test to confirm RED**
  - Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite Diagnostics -Case uart-cmd`
  - Expected: FAIL (`formats` / `ui` unknown commands, `tracks flac` rejected as `bad_args`).

- [ ] **Step 3: Implement in `app/uart_cmd.c` and update directly related docs**
  - Implement `handle_formats()`, extend `handle_tracks()` for optional leading format token (`all|flac|m4a|mp3|wav|ape|aiff`), implement `handle_ui()` (`status|tab|format|filter|play`), and append `,formats,ui` to `help`.
  - Update `docs/phase-two-player.md` if it documents UART commands / library browsing.

- [ ] **Step 4: Run full host test suite (Debug & Release) and IAR EWARM 9.1 Debug build**
  - Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite All -Configuration Debug`
  - Run: `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\run-host.ps1 -Suite All -Configuration Release`
  - Run: `& "C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\iarbuild.exe" "iar\SY-RTOS-MP3Player.ewp" -make Debug`
  - Inspect `iar\Debug\List\SY-RTOS-MP3Player.map` to verify `.sdram` free headroom `>= 100 KiB` and internal SRAM free `>= 10 KiB`.

- [ ] **Step 5: Commit Task 6**
  - Commit `app/uart_cmd.c`, `tests/uart_cmd_test.c`, `tests/run-host.ps1`, and updated docs.

- [ ] **Step 6: Flash & Automated Live-Hardware Verification (`mcu-debug-mcp` + `serialbot` MCP)**
  - Flash via `.vscode\flash.ps1` (fallback approved for unattended run).
  - Verify via `mcu-debug-mcp`: `attach`, `load_symbols` (`iar\Debug\Exe\SY-RTOS-MP3Player.out`), `verify_flash`, `reset`, and live `read_variable` checks on `library_index.count`, `library_index.pool_used`, `active_tab`, `opened_format`, `list_win`, and `persist_state` (remembering DBGMCU_CR / active screen if sleeping).
  - Verify via `serialbot` MCP: `formats`, `tracks flac 0 16`, `ui tab formats`, `ui status`, `ui format flac`, `ui play 0` (confirming FLAC playback `state=PLAYING codec=flac underrun=0 dec_err=0 sd_err=0`), `ui filter flac` + `ui tab folders`, then hardware reset via `mcu-debug-mcp` and confirm persisted `Formats`/`FLAC` state & resume queue reload cleanly with zero faults and `ui` stack `>= 25%` free.
  - Run whole-branch code review (`code-review` subagent) before final summary.
