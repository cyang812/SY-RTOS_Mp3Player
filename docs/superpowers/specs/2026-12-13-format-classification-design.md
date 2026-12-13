# Audio Format Classification & Library Capacity Expansion Design

**Date:** 2026-12-13
**Branch:** `feat/format-classification`
**Target Hardware:** STM32F746G-Discovery (`480x272` RGB565 LTDC, 180° fixed orientation, Cortex-M7 `--fpu=None`, zero C heap, 8 MiB SDRAM, 16 MiB QSPI)

---

## 1. Intent & Why

Users with mixed-format microSD libraries (MP3, M4A, FLAC, WAV, APE, AIFF) currently struggle to locate FLAC (and other lossless/specific-format) tracks in the flat library list.

Inspection of `main` (`e62748c`) revealed four concrete gaps behind this problem:

1. **Undiscoverable and incomplete format filter:** `app/player_ui.c` already has a bottom-dock cycle button (`filter_button`), but its default label is just `"All"` (indistinguishable from the top-left `"All"` tab), it shows no per-format track counts or category overview, and `UiFormatFilter` (`app/ui_list_window.h`) omits `M4A` and `APE` even though `middleware/decoders/audio_format.c` supports all six formats and the board's SD card contains `.m4a` tracks.
2. **Unfiltered containers and unpersisted filter state:** In `Folders` and `Lists`, container rows ignore the active format filter (displaying empty folders/playlists and unfiltered counts), and the format filter / format-filtered playback queue is lost on reboot.
3. **256-track library cap reached on live hardware:** Live board telemetry reports `lib=4/256` (`LIBRARY_LIMIT`), truncating larger SD libraries before all files (including FLAC files) may be indexed.
4. **No UART format query or UI browse inspection:** `app/uart_cmd.c` (`tracks`) cannot filter or summarize tracks by format, and provides no thread-safe way to verify UI format navigation on hardware without physical touch input.

---

## 2. Goals, Non-Goals & Anti-Goals

### Goals
- Provide a first-class **`Formats`** top-level library tab listing present audio formats with per-format counts and color-coded badges (lossless formats first, so `FLAC` is always first when present), drilling into the format's track list and creating a format-scoped playback queue.
- Complete `UiFormatFilter` across all six supported formats (`All`, `FLAC`, `M4A`, `MP3`, `WAV`, `APE`, `AIFF`) and relabel the bottom-dock filter clearly (`Fmt: All`, `Fmt: FLAC`, ...).
- Make `Folders` and `Lists` overview containers respect the active dock format filter (omitting containers with zero matching tracks and displaying filtered counts).
- Persist both the UI dock format filter and the active playback queue's format filter across reboots without breaking existing `PersistRecord` v1 records in BKPSRAM/QSPI.
- Raise `LIBRARY_MAX_TRACKS` from `256` to `1024` using a packed path pool in `LibraryIndex` without reducing `.sdram` headroom below `100 KiB` or increasing `player_ui_task` stack usage.
- Add UART `formats`, filtered `tracks <fmt> [offset] [limit]`, and thread-safe `ui` browse/filter commands for automated live-hardware verification over `serialbot` MCP alongside `mcu-debug` MCP symbol/memory/flash verification.

### Non-Goals
- Multi-format boolean combinations (e.g., `FLAC + WAV` simultaneously).
- Distinguishing `AAC-LC` vs `ALAC` inside `.m4a` during library scan (library indexing remains filename-only to avoid opening up to 1,024 files on SD scan).
- Modifying external submodules (`third_party/lvgl`, `third_party/stm32cubef7`, `third_party/sy-rtos`).

### Anti-Goals
- Dropping `.sdram` free headroom below `100 KiB` (`docs/ui-display-invariants.md`), exhausting internal SRAM, or dropping any task stack below `25%` untouched headroom.
- Breaking DMA2D fast-path rules, introducing audio underruns/decoder errors, or breaking existing `PersistRecord` v1 compatibility or existing UART `tracks [offset] [limit]` reply formatting.
- Confusing "double-filtering" inside the `Formats` tab (dock filter conflicting with an already-opened format category).

---

## 3. System Constraints & Memory Budgets

Baseline measured from `iar/Debug/List/SY-RTOS-MP3Player.map` and live board telemetry:

| Region / Resource | Baseline | Constraint | Design Impact |
| --- | --- | --- | --- |
| `.sdram` (`0xC04C0000..0xC07FFFFF`) | `124.7 KiB` free (`library_index` = `256.0 KiB`) | `>= 100 KiB` free | Packed `LibraryIndex` = `256.02 KiB` (`+4 B` delta; `~124.7 KiB` free preserved) |
| Internal SRAM (`0x20010000..0x2004BFFF`) | `24.6 KiB` free | Keep healthy headroom (`>= 10 KiB`) | `-1.5 KiB` freed in `library.c`, `+5.25 KiB` in `player_ui.c`, `+6.0 KiB` static folder scratch in `playlist.c` → `~14.9 KiB` free |
| `player_ui_task` stack (`16 KiB`) | `8,376 B` peak (`48.9%` free) | `>= 25%` (`>= 4 KiB`) free; `iar/stack_usage.suc` clean | Moving `playlist_list_folder` scratch off stack saves `1.5 KiB` stack |
| `LV_MEM` (`4,352 KiB`) | 12-slot recycled list pool | Preserve `>= 3 MiB` for `LodePNG` artwork | Only 1 new header button (`tab_formats`); format rows reuse existing 12 `ListRowSlot` widgets |
| Toolchain & Tests | MSVC C11 `/W4 /WX`; IAR EWARM 9.1 `CCDiagWarnAreErr=1` | Zero warnings/errors; `-Oh` preserved on hot UI files | Update host tests and verify both Debug/Release host builds + IAR Debug build |
| Unattended Hardware Verification | `mcu-debug-mcp` `plan_flash` requires manual CLI approval | User steps away after design approval | Flash via `.vscode/flash.ps1` (`STM32_Programmer_CLI.exe`), then verify flash/symbols/variables/reset via `mcu-debug-mcp` and run UART checks via `serialbot` MCP |

---

## 4. Approaches Considered

| Approach | Summary | Trade-offs | Decision |
| --- | --- | --- | --- |
| **Option A: `Formats` Tab + Enhanced Dock Filter** | Add a 5th top-bar tab (`Formats`) showing a 2-level category list (present formats with color badges & track counts → filtered track list) plus upgrade the bottom-dock `filter_button` (`Fmt: <X>`) to all 6 formats with filter-aware `Folders`/`Lists`. | Header buttons tighten slightly to fit 5 tabs on `480 px`, but full `168 px` track-list height is preserved and all present formats + counts are visible immediately. | **Selected by user** |
| **Option B: Always-Visible Format Chip Bar** | Add a permanent horizontal row of format pills (`All \| FLAC \| M4A \| ...`) above `track_list`. | 1-tap FLAC filtering from any tab, but steals `~28 px` from the `168 px` list viewport on a `480×272` screen, reducing visible rows or cramping touch targets. | Rejected |
| **Option C: Bottom-Dock Format Picker Popup** | Keep 4 tabs and turn the bottom-dock button into a trigger for a modal format-picker card with counts. | Minimal header/viewport change, but hides format classification behind an extra popup step rather than offering a first-class category view. | Rejected |

---

## 5. Detailed Design

### 5.1 Audio Format Enumeration (`middleware/decoders/audio_format.h`)

Add `AUDIO_FORMAT_COUNT` as the final sentinel value of `AudioFormat`:

```c
typedef enum {
    AUDIO_FORMAT_UNKNOWN = 0,
    AUDIO_FORMAT_MP3,
    AUDIO_FORMAT_WAV,
    AUDIO_FORMAT_AIFF,
    AUDIO_FORMAT_FLAC,
    AUDIO_FORMAT_M4A,
    AUDIO_FORMAT_APE,
    AUDIO_FORMAT_COUNT
} AudioFormat;
```

Existing `audio_format_from_path()`, `audio_format_supported_path()`, and `audio_format_name()` remain unchanged (handling `AUDIO_FORMAT_COUNT` in the `default` case of `audio_format_name()`).

### 5.2 Compact `LibraryIndex` & 1,024-Track Capacity (`middleware/library.h`, `middleware/library.c`, `middleware/playlist.h`, `middleware/playlist.c`, `app/player.h`, `app/player.c`)

Replace the fixed `char paths[256][1024]` table (`256 KiB`) with a packed NUL-terminated UTF-8 pool in the exact same `256 KiB` `.sdram` footprint:

```c
#define LIBRARY_MAX_TRACKS      1024U
#define LIBRARY_PATH_POOL_BYTES (252U * 1024U)

typedef struct {
    LibraryStatus status;
    uint32_t count;
    uint32_t error;
    uint32_t pool_used;
    uint32_t path_offsets[LIBRARY_MAX_TRACKS];
    char path_pool[LIBRARY_PATH_POOL_BYTES];
} LibraryIndex;
```

- **Helpers in `library.h`:**
  - `const char *library_track_path(const LibraryIndex *index, uint32_t row);` — bounds-checks `index`, `row < index->count`, and `offset < index->pool_used`, returning `&index->path_pool[offset]` (or `NULL`).
  - `bool library_append_path(LibraryIndex *index, const char *path);` — validates `path != NULL`, `len < PLAYER_PATH_CAPACITY`, `index->count < LIBRARY_MAX_TRACKS`, and `index->pool_used + len + 1U <= LIBRARY_PATH_POOL_BYTES`; copies into `path_pool` and records `path_offsets[index->count++]`.
- **Scanning & sorting (`library.c`):**
  - `library_scan()` calls `library_append_path()`. Reaching either `LIBRARY_MAX_TRACKS` or `LIBRARY_PATH_POOL_BYTES` sets `error = FR_NOT_ENOUGH_CORE`, `status = LIBRARY_LIMIT`, and cleanly closes open directories.
  - Sorting insertion-sorts `index->path_offsets[0..count-1]` in place using `compare_paths()` against `index->path_pool`, eliminating `static char sort_path[PLAYER_PATH_CAPACITY]` (`1,024 B`) and reducing `order[]` to `PLAYLIST_MAX_COUNT` (`64 B`) for `playlist_scan()`.
  - Every `yield` behavior during directory walk and insertion sort is preserved.
- **Filter-aware folder listing (`playlist.h` / `playlist.c`):**
  - Move `playlist_list_folder` scratch buffers (`sub_rep[LIBRARY_MAX_TRACKS]`, `sub_counts[LIBRARY_MAX_TRACKS]`, `direct_indices[LIBRARY_MAX_TRACKS]`, `6 KiB` total) from stack locals to file-scope `static` arrays. All firmware calls run serialized under `player.c`'s `lock_shared()`, and host tests are single-threaded.
  - Add:
    ```c
    void playlist_list_folder_filtered(const LibraryIndex *library, const char *folder,
                                       AudioFormat format_filter,
                                       uint32_t *total_subfolders, uint32_t subfolder_offset,
                                       PlaylistFolderEntry *subfolders, uint32_t subfolder_capacity,
                                       uint16_t *direct_tracks, uint32_t *direct_track_count,
                                       uint32_t direct_track_capacity);
    ```
    When `format_filter != AUDIO_FORMAT_UNKNOWN`, tracks whose `audio_format_from_path(p) != format_filter` are skipped before grouping direct tracks and subfolders, so empty subfolders are omitted and `subfolders[i].track_count` reflects matching tracks only.
  - Keep `playlist_list_folder(...)` delegating to `playlist_list_folder_filtered(..., AUDIO_FORMAT_UNKNOWN, ...)` for backward compatibility.
  - Update `playlist.c` (`playlist_find_track_by_hash`, `playlist_resolve_entry` matching, `playlist_list_folder_filtered`) to read paths via `library_track_path()`.
- **Player library API (`player.h` / `player.c`):**
  - `player_library_path()` reads via `library_track_path(&library_index, index)`.
  - Cache `uint32_t library_format_counts[AUDIO_FORMAT_COUNT]` whenever `library_scan()` completes (cleared on scan start / empty / error).
  - Expose:
    - `void player_library_format_counts(uint32_t counts[AUDIO_FORMAT_COUNT]);` (copies cached counts under `lock_shared()`, zeroed when not ready).
    - `void player_list_folder_filtered(const char *folder, AudioFormat format_filter, ...);` (existing `player_list_folder()` delegates with `AUDIO_FORMAT_UNKNOWN`).

### 5.3 Format Filter & Window State (`app/ui_list_window.h`, `app/ui_list_window.c`)

Expand `UiFormatFilter` to cover all six supported audio formats, keeping `ALL = 0` and `FLAC = 1` first for fastest cycling:

```c
#define UI_LIST_BROWSER_TABS 5U

typedef enum {
    UI_FORMAT_FILTER_ALL = 0,
    UI_FORMAT_FILTER_FLAC,
    UI_FORMAT_FILTER_M4A,
    UI_FORMAT_FILTER_MP3,
    UI_FORMAT_FILTER_WAV,
    UI_FORMAT_FILTER_APE,
    UI_FORMAT_FILTER_AIFF,
    UI_FORMAT_FILTER_COUNT
} UiFormatFilter;
```

- Expand `UiListWindow.saved_scroll_y` from `[4]` to `[UI_LIST_BROWSER_TABS]` (`[5]`).
- Keep `ui_list_filter_caption(filter)` returning `"All"`, `"FLAC"`, `"M4A"`, `"MP3"`, `"WAV"`, `"APE"`, `"AIFF"` (used in status bar and toasts).
- Add:
  - `const char *ui_list_filter_button_caption(UiFormatFilter filter);` → `"Fmt: All"`, `"Fmt: FLAC"`, `"Fmt: M4A"`, `"Fmt: MP3"`, `"Fmt: WAV"`, `"Fmt: APE"`, `"Fmt: AIFF"`.
  - `AudioFormat ui_list_filter_to_audio_format(UiFormatFilter filter);`
  - `UiFormatFilter ui_list_filter_from_audio_format(AudioFormat format);`
  - `bool ui_list_format_matches(UiFormatFilter filter, const char *path);` updated for `M4A` and `APE`.

### 5.4 Library UI — `Formats` Tab, Layout & Interaction (`app/player_ui.c`)

#### Header Bar Layout (`480x38`, `y = 5`, `h = 28`)

```text
+-----------------------------------------------------------------------------+
| [All] [Formats] [Folders] [Lists] [Favs]  [Stats] [USB]   [Now]             |
| x=6   x=48      x=120     x=190   x=244   x=298   x=354   x=408             |
| w=38  w=68      w=66      w=50    w=48    w=52    w=46    w=64              |
+-----------------------------------------------------------------------------+
```

- `tab_all`, `tab_formats`, `tab_folders`, `tab_playlists`, `tab_favs`, `stats_button`, `usb_button` use `&lv_font_montserrat_12`, `radius = 14`, `pad_hor = 2`; `navigation` (`"Now"`) remains `&lv_font_montserrat_14` at `x = 408, w = 64`.
- All 8 widgets sit strictly inside `6..471` with `>= 4 px` separation and zero overlap (verified by `player_ui_test.c` bounding-box assertions).
- `BrowserTab` enum order: `BROWSER_TAB_ALL = 0`, `BROWSER_TAB_FORMATS = 1`, `BROWSER_TAB_FOLDERS = 2`, `BROWSER_TAB_PLAYLISTS = 3`, `BROWSER_TAB_FAVS = 4`.

#### `Formats` Tab Behavior (2-Level Category Browser)

- **State:** `AudioFormat opened_format` (`AUDIO_FORMAT_UNKNOWN` = category overview; specific format = drilled-in track list), plus `AudioFormat view_formats[AUDIO_FORMAT_COUNT]`, `uint32_t view_format_counts[AUDIO_FORMAT_COUNT]`, `uint32_t view_format_count`.
- **Category Overview (`opened_format == AUDIO_FORMAT_UNKNOWN`):**
  - Canonical display order puts lossless formats first so `FLAC` is always row 0 when present:
    `{ AUDIO_FORMAT_FLAC, AUDIO_FORMAT_APE, AUDIO_FORMAT_WAV, AUDIO_FORMAT_AIFF, AUDIO_FORMAT_M4A, AUDIO_FORMAT_MP3 }`.
  - Queries `player_library_format_counts()` and populates `view_formats[]` with only formats having `count > 0`.
  - Each row (`ROW_KIND_FORMAT`) reuses the existing 12-slot `ListRowSlot` pool (`422x48` full-width container card, `fav_btn` hidden, `chevron` visible):
    - Left color rail (`slot->rail`, `3x28`) and `slot->badge` (positioned cleanly before `slot->chevron`, e.g. at `x = 342, y = 14, w = 46, h = 20` on `422 px` container cards, restored to `x = 314` on `368 px` track cards) use the format's color palette (`FLAC` purple, `APE` rose, `WAV` emerald, `AIFF` gold, `M4A` blue, `MP3` cyan).
    - Title text: `"[Format] FLAC  (18)"` (consistent with `"[Folder] Name  (N)"` and `"[List] Name  (N)"`).
  - Status text: `"Formats | <M> formats, <N> tracks"`.
  - Clicking a format row sets `opened_format = view_formats[item_index]`, resets `list_win.saved_scroll_y[BROWSER_TAB_FORMATS] = 0`, and rebuilds the library view.
- **Drilled-in Format View (`opened_format != AUDIO_FORMAT_UNKNOWN`):**
  - Populates `view_tracks[]` with all library tracks where `audio_format_from_path(path) == opened_format` (preserving sorted order, enabling the A–Z quick-jump rail).
  - If a rescan removes all tracks of `opened_format`, automatically falls back to `opened_format = AUDIO_FORMAT_UNKNOWN` (overview).
  - Status text: `"Format: <NAME> | <N> tracks"`.
  - `↑ Up` returns immediately to `Formats` overview (`opened_format = AUDIO_FORMAT_UNKNOWN`), matching `Folders` and `Lists`.
  - Tapping the `Formats` header tab while already drilled in also returns to `Formats` overview, matching `Folders` and `Lists`.
  - Clicking a track plays it and populates `active_queue` from `view_tracks[0..view_track_count-1]` with `active_queue_kind = PERSIST_QUEUE_FORMAT`, `active_queue_hash = 0ULL`, and `active_queue_filter = ui_list_filter_from_audio_format(opened_format)`.

#### Bottom-Dock `filter_button` & Cross-Tab Consistency

- Caption uses `ui_list_filter_button_caption(...)` (`"Fmt: All"`, `"Fmt: FLAC"`, ..., `"Fmt: AIFF"`).
- **On `All`, `Folders`, `Lists`, `Favs`:**
  - Enabled whenever not scanning; accented when `list_win.filter != UI_FORMAT_FILTER_ALL`.
  - Clicking cycles `All → FLAC → M4A → MP3 → WAV → APE → AIFF → All`, resets `saved_scroll_y[active_tab] = 0`, updates `persist_state.format_filter`, marks `persist_dirty_bkp = true; persist_dirty_flash = true;`, rebuilds the list, and shows toast `"Filter: <caption >"`.
- **On `Formats` tab:**
  - Disabled to avoid confusing double-filtering. Displays `Fmt: <opened_format>` (accented) when drilled into a format, or `Fmt: All` (unaccented) on overview.
- **Filter-aware `Folders` tab:**
  - Uses `player_list_folder_filtered(current_folder, ui_list_filter_to_audio_format(list_win.filter), ...)`.
  - When `list_win.filter == UI_FORMAT_FILTER_ALL`, an empty non-root folder still auto-resets to `"0:"` (e.g., deleted folder after rescan). When a format filter is active, stay in `current_folder` displaying `0 folders, 0 tracks` so the user can change the filter or tap `↑ Up` predictably.
  - Status text appends the active filter when filtered, e.g. `"0:/Music [FLAC] | 2 folders, 5 tracks"`.
- **Filter-aware `Lists` tab:**
  - On playlist overview when `list_win.filter != UI_FORMAT_FILTER_ALL`, compute filtered counts into `view_playlists[PLAYLIST_MAX_COUNT]` and `view_playlist_counts[PLAYLIST_MAX_COUNT]`, displaying only playlists with `>= 1` matching track and their filtered count. Clicking opens the real playlist index `view_playlists[row_idx]`.
  - Status text appends the active filter when filtered, e.g. `"Playlists [FLAC] | 1 lists"` or `"Chill Mix [FLAC] | 3 tracks"`.
- **Filter-aware `Favs` tab:**
  - Status text appends the active filter when filtered, e.g. `"Favorites [FLAC] | 4 tracks"`.

### 5.5 Backward-Compatible Persistence (`middleware/persist_store.h`, `middleware/persist_store.c`, `app/player_ui.c`)

Extend `PersistQueueKind` and allocate two zero-default bytes from `PersistRecord.reserved1` (keeping `PERSIST_VERSION = 1U` and `sizeof(PersistRecord) == 2048`):

```c
typedef enum {
    PERSIST_QUEUE_ALL = 0,
    PERSIST_QUEUE_FOLDER = 1,
    PERSIST_QUEUE_PLAYLIST = 2,
    PERSIST_QUEUE_FAVORITES = 3,
    PERSIST_QUEUE_FORMAT = 4
} PersistQueueKind;
```

In `PersistRecord`:
- Offset `1968`: `uint8_t format_filter;` (`0..6`, UI dock filter; `0 = ALL`)
- Offset `1969`: `uint8_t queue_format_filter;` (`0..6`, active playback queue format filter; `0 = ALL`)
- Offset `1970`: `uint8_t reserved1[74];`

Add `_Static_assert` checks for `offsetof(PersistRecord, format_filter) == 1968U`, `offsetof(PersistRecord, queue_format_filter) == 1969U`, and `offsetof(PersistRecord, reserved1) == 1970U`. Existing v1 records on hardware have `0x00` at offsets `1968..1969`, so they deserialize cleanly as `(ALL, ALL)` with valid CRC32.

**Save & Restore rules in `app/player_ui.c`:**
- Maintain `static UiFormatFilter active_queue_filter;` alongside `active_queue_kind`.
- Whenever `handle_track_item_click()` builds `active_queue`, set `active_queue_filter` (from `opened_format` in `BROWSER_TAB_FORMATS`, or from `list_win.filter` in other tabs) and store `persist_state.queue_format_filter = (uint8_t)active_queue_filter`, `persist_state.queue_kind = (uint8_t)active_queue_kind`.
- `sync_favorites_active_queue()` filters the rebuilt favorites queue by `active_queue_filter` so unfavoriting/favoriting tracks while playing a format-filtered favorites queue preserves the queue filter.
- On startup restore after library scan completes:
  1. Restore `list_win.filter = (UiFormatFilter)persist_state.format_filter`.
  2. Restore `UiFormatFilter qf = (UiFormatFilter)persist_state.queue_format_filter`.
  3. Rebuild `active_queue` by `persist_state.queue_kind`:
     - `PERSIST_QUEUE_FORMAT` (with `qf != UI_FORMAT_FILTER_ALL`): collect all tracks matching `qf`; if `count > 0`, set `active_tab = BROWSER_TAB_FORMATS`, `opened_format = ui_list_filter_to_audio_format(qf)`, `active_queue_kind = PERSIST_QUEUE_FORMAT`, `active_queue_filter = qf`.
     - `PERSIST_QUEUE_FAVORITES`: collect favorites, filter by `qf`; if `count > 0`, set `active_tab = BROWSER_TAB_FAVS`, `active_queue_filter = qf`.
     - `PERSIST_QUEUE_PLAYLIST`: load playlist matching `queue_hash`, filter by `qf`; if `count > 0`, set `active_tab = BROWSER_TAB_PLAYLISTS`, open playlist, `active_queue_filter = qf`.
     - `PERSIST_QUEUE_FOLDER`: locate folder matching `queue_hash`, call `player_list_folder_filtered(..., ui_list_filter_to_audio_format(qf), ...)`; if `count > 0`, set `active_tab = BROWSER_TAB_FOLDERS`, `active_queue_filter = qf`.
     - `PERSIST_QUEUE_ALL`: if `qf != UI_FORMAT_FILTER_ALL`, collect all tracks matching `qf`; if `count > 0`, set `active_tab = BROWSER_TAB_ALL`, `active_queue_filter = qf`.
  4. If the restored queue is empty or does not contain `persist_state.last_track_hash` (except `PERSIST_QUEUE_FAVORITES`, matching existing behavior), fall back cleanly to `BROWSER_TAB_ALL` with unfiltered `All` queue (`active_queue_filter = UI_FORMAT_FILTER_ALL`).

### 5.6 UART Commands & Thread-Safe UI Control (`app/uart_cmd.c`, `app/player_ui.h`, `app/player_ui.c`)

1. **`formats`**:
   - Emits `[cmd] item format=<name> count=<n>\r\n` for each of the 6 formats in canonical lossless-first order (`flac`, `ape`, `wav`, `aiff`, `m4a`, `mp3`), followed by:
     `[cmd] ok formats status=<u> total=<N> flac=<n> ape=<n> wav=<n> aiff=<n> m4a=<n> mp3=<n>\r\n`
2. **`tracks [format] [offset] [limit]`**:
   - Backward-compatible: `tracks`, `tracks <offset>`, and `tracks <offset> <limit>` keep exact existing behavior and exact reply string `[cmd] ok tracks status=%u total=%u shown=%u offset=%u\r\n`.
   - When the first token is a format name (`all|flac|m4a|mp3|wav|ape|aiff`), iterates `0..library.count-1`, selects tracks matching that format (applying `offset` and `limit` over matching tracks while printing each track's real library `index=<lib_idx>` so `play <lib_idx>` works directly), and replies:
     `[cmd] ok tracks status=%u total=%u shown=%u offset=%u format=%s\r\n` (where `total` is the count of matching tracks).
3. **`ui <subcmd>`** (thread-safe bridge between `status_report_task` and `player_ui_task`):
   - `ui status` → `[cmd] ok ui screen=<lib|now|stats|usb|ambient|boot> tab=<all|formats|folders|lists|favs> opened_fmt=<none|flac|...> filter=<all|flac|...> items=<N> queue_kind=<all|folder|playlist|favs|format> queue_fmt=<all|flac|...> queue_len=<N>\r\n`
   - `ui tab <all|formats|folders|lists|favs>` → queues a UI browse action to switch to Library and select that tab.
   - `ui format <all|flac|m4a|mp3|wav|ape|aiff>` → queues a UI browse action to switch to Library `Formats` tab and open that format (`all` opens category overview).
   - `ui filter <all|flac|m4a|mp3|wav|ape|aiff>` → queues a UI browse action to set `list_win.filter`, persist it, and rebuild the active view.
   - `ui play <row_idx>` → queues a UI browse action to activate row `row_idx` in the currently displayed list view (allowing full end-to-end unattended testing of tapping a format row or playing a track from the `Formats` queue without touching the screen!).
   - Cross-task synchronization: `player_ui.h` declares `player_ui_request_action(...)` and `player_ui_get_browse_state(...)`. Pending command and browse snapshot are exchanged under `os_enter_critical()` / `os_exit_critical()` (guarded cleanly for host builds), consumed inside `player_ui_step()` on the LVGL thread.
   - `help` appends `,formats,ui` after `usb`.

---

## 6. Left to the Builder

- Exact placement of `track_format_badge()` / shared `format_badge_style(AudioFormat)` helper inside `app/player_ui.c`.
- Exact internal helper names for `player_ui_request_action` / `PlayerUiBrowseState`.
- Updating existing host test fixtures (`tests/library_test.c`, `tests/playlist_test.c`, `tests/persist_store_test.c`, `tests/ui_list_window_test.c`, `tests/player_ui_test.c`, `tests/uart_cmd_test.c`) to use `library_append_path()` / `library_track_path()` and cover all new behavior and edge cases.
- Updating `docs/phase-two-player.md` or directly related docs if UART command tables list available commands.

---

## 7. Verification Plan

1. **Host Unit & Headless UI Tests (MSVC C11 `/W4 /WX`, Debug & Release):**
   - `tests/run-host.ps1 -Suite All -Configuration Debug` and `Release`.
   - New focused test coverage:
     - `library_test`: packed pool up to `1,024` tracks, pool-exhaustion `LIBRARY_LIMIT`, sorted order via `library_track_path()`.
     - `playlist_test`: `playlist_list_folder_filtered()` omits non-matching subfolders and reports filtered subfolder track counts.
     - `persist_store_test`: `PERSIST_QUEUE_FORMAT`, `format_filter` & `queue_format_filter` round-trip, out-of-range rejection, and v1 backward-compatibility (zeroed `reserved1`).
     - `ui_list_window_test`: all 7 `UiFormatFilter` values (`All/FLAC/M4A/MP3/WAV/APE/AIFF`), `ui_list_filter_button_caption()`, `AudioFormat` conversion round-trips, `saved_scroll_y[5]`.
     - `player_ui_test`: 8-button Library header zero-overlap check, `Formats` tab category order (FLAC first) & counts, drill-in + `↑ Up` + tab re-tap pop-to-overview, playing from `Formats -> FLAC` builds `PERSIST_QUEUE_FORMAT` queue, dock `Fmt: ...` disabled on `Formats` tab and working across `All`/`Folders`/`Lists`/`Favs` (with filtered subfolders & playlists), cold-boot persistence restore of `PERSIST_QUEUE_FORMAT` and filtered folder/all queues, and `player_ui_request_action()` bridge.
     - `uart_cmd_test`: `formats`, unfiltered & filtered `tracks`, and `ui` subcommands.
2. **IAR EWARM 9.1 Firmware Build & Map Check:**
   - Zero errors/warnings (`CCDiagWarnAreErr=1`), clean `stack_usage.suc`.
   - Verify `iar/Debug/List/SY-RTOS-MP3Player.map`: `.sdram` free headroom `>= 100 KiB`, internal SRAM healthy.
3. **Live Hardware Verification (`mcu-debug-mcp` + `serialbot` MCP):**
   - Flash firmware via `.vscode/flash.ps1` (fallback approved for unattended run).
   - Attach with `mcu-debug-mcp`, `load_symbols` (`SY-RTOS-MP3Player.out`), `verify_flash` (exact ELF match), and `reset` + resume cleanly.
   - Via `serialbot` MCP: verify `formats` reports real SD format breakdown and `lib_tracks > 256` (if SD has >256 tracks); verify `tracks flac 0 16` returns real FLAC tracks; exercise `ui tab formats`, `ui format flac`, `ui status`, `ui play 0`, `ui filter flac`, and `ui tab folders`; verify via `mcu-debug-mcp` `read_variable` that `library_index`, `active_tab`, `opened_format`, `list_win`, and `persist_state` match expected values on hardware.
   - Trigger hardware reset via `mcu-debug-mcp` and confirm persisted `Formats`/`FLAC` state and resume queue reload cleanly after reboot.
   - Monitor `[mp3]`, `[fault]`, `[ui]`, `[stack]` telemetry over `serialbot` for zero faults (`underrun=0`, `dec_err=0`, `sd_err=0`, `fault=0`, `dma2d` advancing, `ui` stack `>= 25%` free).
