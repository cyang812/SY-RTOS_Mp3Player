# Milestone 2A (Part 2) — Folder Browsing, `.m3u`/`.m3u8` Playlists, Favorites & Last-Played Resume Design

- **Date:** 2026-11-30
- **Branch:** `feat/milestone-2a-part2` (branched from `main` at `48821b6`)
- **Parent Roadmap:** `docs/superpowers/specs/2026-11-28-roadmap-and-phase1-design.md` (§3 Milestone 2A, item `#5`)
- **Target:** STM32F746G-DISCO (`480×272` RGB565 LTDC, `SY-RTOS`, LVGL 9, `FPU = None`, zero C heap, `_FS_READONLY = 1`)

---

## 1. Intent & Why

Milestone 2A Part 1 (`#4`) delivered ID3v2 tags, `Seq`/`All`/`One`/`Shuf` playback modes, `Xing`/`Info`/`VBRI`/CBR duration + touch seeking, and 3-line `.lrc` lyrics. Three library & continuity gaps remain to complete Milestone 2A (`#5`):
1. **Flat 256-track list only:** Users with multi-album SD cards cannot browse hierarchically by folder or play curated `.m3u` / `.m3u8` playlists.
2. **No Favorites:** Users cannot bookmark favorite tracks from either `Music library` or `Now playing` and play just their favorites.
3. **State lost on reset / power-off:** Rebooting or unplugging USB resets volume (`40`), playback mode (`Seq`), favorite tracks, and the last-played track/timestamp while FatFs intentionally keeps the microSD card strictly read-only (`_FS_READONLY = 1`).

---

## 2. Goals, Non-Goals, and Anti-Goals

### Goals
- **4-Mode Library Browser (`All` | `Folders` | `Playlists` | `Favs`):**
  - Top filter tabs in `Music library` keep the full `464 px` track-list width for CJK/English titles.
  - **`All`:** Flat sorted track list (`0..count-1`) with per-row `Fav` toggle buttons.
  - **`Folders`:** Zero-I/O hierarchical directory tree derived in-memory from `library_index.paths` (`0:` root -> nested subfolders + direct tracks, with `‹ Up` navigation).
  - **`Playlists`:** UTF-8 `.m3u` and `.m3u8` playlists discovered and parsed during `library_scan()` (supporting `#EXTM3U`/`#EXTINF` comments, UTF-8 BOM, `/` and `\` separators, relative paths, `../` parent segments, root-relative `/...`, and `0:/...` paths) with drill-down into ordered playlist tracks.
  - **`Favs`:** Instant view of all favorited tracks present in the current library, toggleable from both `Music library` rows and a `Fav` header button on `Now playing`.
- **Context-Scoped Playback Queue (`queueScope = active-context`):**
  - Starting playback from `All`, a `Folder`, a `Playlist`, or `Favs` snapshots that view's ordered track list as the active playback queue (`uint16_t queue_tracks[LIBRARY_MAX_TRACKS]`), and `Prev` / `Next` / `Repeat All` / `Repeat One` / `Shuffle` iterate cleanly within that active queue.
- **Hybrid `BKPSRAM` + QSPI Non-Volatile Persistence & Pre-Loaded Resume (`bootResume = preload-ready`):**
  - Persist Favorites (up to `200` tracks by 64-bit FNV-1a case-folded path hash so Favorites survive adding/removing other files on the SD card), Last-Played track + timestamp + duration + cached display strings, Volume, PlayMode, and active queue identity across both **MCU Reset** (`4 KiB` `BKPSRAM` at `0x40024000`, `0 µs` word-aligned RAM updates every `5 s` of playback) and **full USB power-off** (wear-leveled ping-pong `4 KiB` QSPI flash subsectors at `0x00FFE000` & `0x00FFF000`, safely above `7.74 MiB` `cjk24.bin`, committed on Favorite toggle, track change, Pause, or Stop).
  - On boot, once `library_scan()` completes, restore Volume + PlayMode + Favorites + active queue and pre-load the last-played track on `Now playing` (`Stopped` state at the saved `MM:SS / MM:SS` position, ready to tap `Play` with zero surprise power-on audio; tapping `Play` passes `start_ms` in `player_request(PLAYER_COMMAND_PLAY, path, start_ms)` so `play_track()` seeks *before* unmuting WM8994).

### Non-Goals
- Writing `.m3u8` files back to the microSD card (`_FS_READONLY = 1` remains strictly enforced).
- Recursive "Play all subfolders" button (tapping a subfolder drills into it; tapping a track inside a folder plays all direct tracks in that folder).

### Anti-Goals
- Any floating-point instructions (`--fpu=None`), any C heap (`__ICFEDIT_size_heap__ = 0`), any `.sdram` growth beyond the remaining `704 B` (`0x2FFD40 / 0x300000`), unaligned accesses to `BKPSRAM` (`0x40024000` is Cortex-M7 `Device` memory where unaligned `LDR`/`STR` faults!), or leaving `MPU_REGION_NUMBER6` (`0x90000000` Cacheable) enabled while `QUADSPI` temporarily exits Memory-Mapped Mode.

---

## 3. Hardware & Memory Constraints

- **`.sdram` (`0xC0500000..0xC07FFFFF`):** Keep at **`0 B` growth** (`704 B` spare untouched). All new playlist/browser/persistence structures reside in internal `SRAM1` (`.bss`, `~88 KiB` free across `SRAM1` + `DTCM`):
  - `PlaylistCatalog` (`32` playlists × `96 B` name/path/offset/count + `1,024` `uint16_t` track indices + `512 B` line scratch) = `~5.6 KiB` in `.bss`.
  - `PlayerPersistStore` working shadow (`2,048 B`, 4-byte aligned) + active queue (`256 × 2 B = 512 B`) + browser row descriptors = `~3.2 KiB` in `.bss`.
- **Cortex-M7 `BKPSRAM` (`0x40024000..0x40024FFF`, `4 KiB`):**
  - Enabled in `display_init()` / `board_init()` via `__HAL_RCC_PWR_CLK_ENABLE(); HAL_PWR_EnableBkUpAccess(); __HAL_RCC_BKPSRAM_CLK_ENABLE();`.
  - Located in the `0x40000000` Peripheral (`Device`) memory window: **all reads and writes MUST use aligned `volatile uint32_t *` 32-bit word loops**, never `memcpy` or byte/halfword pointers.
  - Divided into two `2,048 B` ping-pong slots (`0x40024000` and `0x40024800`).
- **QSPI Flash (`0x00FFE000` & `0x00FFF000`, top `8 KiB` of `16 MiB` flash):**
  - `cjk24.bin` occupies `0x00000000..0x007BD773` (`7.74 MiB`). Using the top two `4 KiB` subsectors (`0x00FFE000` and `0x00FFF000`) leaves `> 8 MiB` clearance above the font pack.
  - **Cross-chip JEDEC SPI command compatibility (`N25Q128A`, C01 `MT25QL128`, and `W25Q128JV`):**
    - Board C01 uses Micron `MT25QL128` where `0x12` differs from `N25Q128A`'s `EXT_QUAD_IN_FAST_PROG_CMD`. Therefore, `bsp/display.c` implements `display_storage_read()` / `display_storage_write_sector()` using universal 1-line JEDEC 24-bit commands (`0x06` `WRITE_ENABLE`, `0x20` `4KB_SUBSECTOR_ERASE`, `0x02` `PAGE_PROGRAM` `<= 256 B`, `0x05` `READ_STATUS_REG` polling `WIP == 0`, and `0x03` `READ_DATA`).
  - **MPU & Memory-Mapped Mode safety (`player_ui_task` sole caller):**
    - Only `player_ui_task` reads `0x90000000` (for LVGL CJK glyphs) and only `player_ui_task` calls `display_storage_*` (outside `lv_timer_handler()`).
    - Before exiting QSPI Memory-Mapped Mode: disable `MPU_REGION_NUMBER6` (`__DSB(); __ISB();`) so `MPU_REGION_NUMBER1` (`NO_ACCESS`) blocks speculative Cortex-M7 AHB prefetches to `0x90000000`; call `HAL_QSPI_Abort()` and explicitly `CLEAR_BIT(QUADSPI->CCR, QUADSPI_CCR_FMODE)`.
    - After indirect JEDEC read/erase/program completes: call `BSP_QSPI_EnableMemoryMappedMode()`, then re-enable `MPU_REGION_NUMBER6` (`__DSB(); __ISB();`). If QSPI was unavailable at boot (`!font_mapped` and `qspi_error != QSPI_OK`), QSPI storage calls return `false` gracefully while `BKPSRAM` continues working.

---

## 4. Approaches Considered

1. **Selected — In-Memory Folder/Playlist Index + Hybrid `BKPSRAM` & QSPI Journal:**
   - Zero SD I/O during UI browsing (`0 ms` folder transitions), `.m3u`/`.m3u8` indexed once per `library_scan()` in `player_reader_task`, `0 µs` `BKPSRAM` live timestamp updates across MCU resets, and low-wear JEDEC QSPI commits on discrete user events surviving full power-off.
2. **Rejected — On-Demand FatFs `f_opendir` / `.m3u8` Reads + QSPI-Only Commits:**
   - Couples UI navigation latency to SDMMC reads during active audio streaming and wears QSPI flash if saving playback timestamps periodically.
3. **Rejected — `BKPSRAM`-Only Persistence:**
   - Loses all Favorites and Last-Played state whenever USB power is unplugged (no `VBAT` battery on STM32F746G-DISCO).

---

## 5. Detailed Component Design

### 5.1 `.m3u` / `.m3u8` Playlist Discovery & In-Memory Folder/Queue Model (`middleware/playlist.h`, `middleware/playlist.c`)

- **`PlaylistCatalog` (`middleware/playlist.h`):**
  ```c
  #define PLAYLIST_MAX_COUNT 32U
  #define PLAYLIST_MAX_ENTRIES 1024U
  #define PLAYLIST_NAME_CAPACITY 64U

  typedef struct {
      char name[PLAYLIST_NAME_CAPACITY];
      uint64_t path_hash;
      uint16_t start;
      uint16_t count;
  } PlaylistInfo;

  typedef struct {
      uint32_t count;
      uint32_t entry_count;
      PlaylistInfo items[PLAYLIST_MAX_COUNT];
      uint16_t entries[PLAYLIST_MAX_ENTRIES];
  } PlaylistCatalog;
  ```
- **Path Hash (`playlist_path_hash(const char *path)`):**
  - 64-bit FNV-1a (`offset_basis = 0xCBF29CE484222325ULL`, `prime = 0x100000001B3ULL`) over ASCII-lowercased bytes with `\` normalized to `/`, returning `1ULL` if the raw hash is `0ULL` so `0ULL` unambiguously means "none".
- **Scan & Parse (`playlist_scan(PlaylistCatalog *catalog, const LibraryIndex *library, const char *root, void (*yield)(void *), void *context)`):**
  - Runs in `player_reader_task` right after `library_scan()` succeeds (`LIBRARY_READY` or `LIBRARY_LIMIT`) while FatFs is already mounted (and clears `catalog` on empty/error scan).
  - Walks `root` (`"0:"`, up to `LIBRARY_MAX_DEPTH = 16`) collecting `.m3u` and `.m3u8` paths (up to `PLAYLIST_MAX_COUNT = 32`, sorted case-insensitively), then parses each playlist file in `512 B` chunks:
    - Strips leading UTF-8 BOM (`EF BB BF`) on line 1, splits on `\r` / `\n`, trims ASCII spaces/tabs, ignores blank lines and `#` comments (`#EXTM3U`, `#EXTINF`, etc.).
    - Resolves each entry path against the playlist's parent directory (`0:/Lists/chill.m3u8` + `../Jazz/Missing.mp3` -> `0:/Jazz/Missing.mp3`; `/Jazz/Missing.mp3` -> `0:/Jazz/Missing.mp3`; `0:/Jazz/Missing.mp3` -> `0:/Jazz/Missing.mp3`; rejects `..` above `0:` or `scheme://` URLs).
    - Binary-searches `library->paths[0..library->count - 1]` using the same case-folded comparator as `library_scan()`; appends matched `uint16_t` track index to `catalog->entries` (up to `PLAYLIST_MAX_ENTRIES`).
- **Pure Folder Tree Helper (`playlist_list_folder()`):**
  - Given `const LibraryIndex *library` and `const char *folder` (e.g. `"0:"` or `"0:/Jazz"`):
    - Enumerates immediate child subfolders (deduplicated in sorted order, returning child folder display name, full path, and recursive track count) and direct child track indices (`uint16_t`) in `folder` with zero FatFs calls.
- **`player.h` / `player.c` Read-Only Accessors:**
  - `uint32_t player_playlist_count(void);`
  - `bool player_playlist_info(uint32_t index, PlaylistInfo *info);`
  - `uint32_t player_playlist_tracks(uint32_t index, uint16_t *tracks, uint32_t capacity);`

### 5.2 Non-Volatile State Store (`middleware/persist_store.h`, `middleware/persist_store.c`, `bsp/display.h`, `bsp/display.c`)

- **`PersistRecord` (`2,048 B` exact, 4-byte aligned, little-endian):**
  ```c
  #define PERSIST_MAGIC UINT32_C(0x53505953) /* "SYPS" */
  #define PERSIST_VERSION 1U
  #define PERSIST_RECORD_BYTES 2048U
  #define PERSIST_MAX_FAVORITES 208U

  typedef enum {
      PERSIST_QUEUE_ALL = 0,
      PERSIST_QUEUE_FOLDER = 1,
      PERSIST_QUEUE_PLAYLIST = 2,
      PERSIST_QUEUE_FAVORITES = 3
  } PersistQueueKind;

  typedef struct {
      uint32_t magic;
      uint16_t version;
      uint8_t volume;          /* 0..100 */
      uint8_t play_mode;       /* 0..3 (Seq/All/One/Shuf) */
      uint32_t sequence;       /* monotonic generation */
      uint8_t queue_kind;      /* PersistQueueKind */
      uint8_t reserved0;
      uint16_t fav_count;      /* 0..PERSIST_MAX_FAVORITES */
      uint64_t last_track_hash;
      uint64_t queue_hash;     /* folder path hash or playlist path hash */
      uint32_t last_position_ms;
      uint32_t last_duration_ms;
      char last_title[128];
      char last_artist[128];
      uint64_t fav_hashes[PERSIST_MAX_FAVORITES];
      uint8_t reserved1[84];
      uint32_t crc32;          /* IEEE 802.3 CRC-32 over bytes [0..2043] */
  } PersistRecord;
  _Static_assert(sizeof(PersistRecord) == PERSIST_RECORD_BYTES, "PersistRecord must be 2048 bytes");
  ```
- **Storage Backend Interface (`PersistBackend` — injectable for deterministic host tests):**
  - **BKPSRAM slots `0..1`:** `0x40024000` (`slot 0`) and `0x40024800` (`slot 1`), accessed strictly via `volatile uint32_t *` word loops (`512` words per slot). Writes alternate `(sequence & 1U)` so the previous valid slot is untouched if reset occurs mid-write.
  - **QSPI slots `0..3` (`0x00FFE000` subsector A: slots `0, 1`; `0x00FFF000` subsector B: slots `2, 3`):**
    - Each `4 KiB` subsector holds two `2,048 B` slots.
    - `persist_save(&state, bool flush_flash)`:
      - Always increments `sequence`, computes `crc32`, and writes the next `BKPSRAM` ping-pong slot (`~5 µs`).
      - When `flush_flash == true` (Favorite toggled, track changed, Pause, Stop, or mode changed while stopped): if the active QSPI subsector's second `2,048 B` slot is still erased (`0xFFFFFFFF`), programs slot `1` directly (`8 × 256 B` JEDEC `0x02` page programs = `~3 ms`, **no sector erase needed**); otherwise erases the *other* `4 KiB` subsector (`0x20` subsector erase) and programs its slot `0` — guaranteeing at least one intact QSPI subsector survives power loss at any microsecond!
  - **Boot Load (`persist_load()`):**
    - Reads both `BKPSRAM` slots and all 4 QSPI slots, validates `magic == PERSIST_MAGIC`, `version == PERSIST_VERSION`, `volume <= 100`, `play_mode <= 3`, `queue_kind <= 3`, `fav_count <= PERSIST_MAX_FAVORITES`, valid NUL-terminated UTF-8 in `last_title`/`last_artist`, and `crc32`, then selects the valid record with the maximum `sequence` (`int32_t` wrap-safe comparison, or `sequence` maximum). If none is valid, initializes clean defaults (`volume = 40`, `play_mode = Seq`, `fav_count = 0`).

### 5.3 Pre-Unmute Resume Offset in `PLAYER_COMMAND_PLAY` (`app/player.h`, `app/player.c`)

- Extend `player_request(PLAYER_COMMAND_PLAY, path, start_ms)`:
  - `value` (`0` for normal starts, `> 0` for Last-Played resume) is stored as `initial_seek_ms` when accepting `PLAYER_COMMAND_PLAY`.
  - In `play_track()`, after the initial `PLAYER_PREFILL_BYTES` / `eof` wait completes (so `track_reader` has probed `Xing`/`Info`/`VBRI`/CBR), if `initial_seek_ms > 0 && diagnostics.seekable`:
    - Issue an internal pre-start seek on `seek_epoch` (identical to `perform_seek`'s reader handoff, **before** `audio_out_init` / `audio_out_prime` / `audio_out_start` unmute WM8994), decode `prime[0..1]` from the sought file offset, set `diagnostics.consumed_frames = ((uint64_t)landed_ms * stream_rate) / 1000ULL`, and start DMA/SAI directly at `landed_ms` with zero `00:00` audio blip! If `!diagnostics.seekable`, start from `0` gracefully.

### 5.4 Layout A Top-Tabs Browser, Active Queue & `Fav` Controls (`app/player_ui.c`)

- **Root Header (`y = 0..35`):**
  - **When `library_view` is visible:**
    - Hide `screen_title`, `fav_button`, and `lyrics_toggle`; show 4 compact mode tab buttons on the left + `Now` on the right:
      - `tab_all` (`"All"`, `(8, 2)`, `62×30`)
      - `tab_folders` (`"Folders"`, `(74, 2)`, `84×30`)
      - `tab_playlists` (`"Lists"`, `(162, 2)`, `72×30`)
      - `tab_favs` (`"Favs"`, `(238, 2)`, `72×30`)
      - Active tab styled with `#58DBCA` / `#1F3B4D` highlight; `navigation` (`"Now"`, `(374, 2)`, `98×30`) on the right.
  - **When `now_view` is visible:**
    - Hide the 4 library tabs; show `screen_title` (`"Now playing"`, `(12, 4)`, `186×28`), `fav_button` (`"Fav"` / `"Fav *"`, `(204, 2)`, `72×30`, highlighted `#1F3B4D` / `#58DBCA` when current track is favorited), `lyrics_toggle` (`"Lyrics"`, `(282, 2)`, `84×30`), and `navigation` (`"Library"`, `(374, 2)`, `98×30`).
- **Library List & Bottom Bar (`library_view`, `480×236` at `y = 36..271`):**
  - `library_status` (`(12, 2)`, `456×22`): shows context summary, e.g. `"68 tracks"` in `All`, `"0:/Jazz | 2 folders, 12 tracks"` in `Folders`, `"Playlists | 3 lists"` or `"Chill Mix | 15 tracks"` in `Lists`, and `"Favorites | 5 tracks"` in `Favs` (retaining `"CJK font missing | "` and scan/error suffixes).
  - `track_list` (`(8, 26)`, `464×166`, `PAGE_TRACKS = 8` virtual paged rows):
    - **Folder / Playlist container rows:** `442×56` button (`#1C374C` slate-teal) with `[Folder] Name  (N)` or `[List] Name  (N)`; tapping drills in (`page = 0`).
    - **Track rows:** `386×56` track button at `x = 0` + `52×56` `"Fav"` / `"Fav*"` toggle button at `x = 390` (`#1F3B4D` / `#58DBCA` when favorited) so any visible song can be favorited/unfavorited in one tap without starting playback!
  - **Bottom Bar (`y = 200`, `h = 30`):**
    - `up_button` (`"Up"`, `(8, 200)`, `62×30`, enabled inside subfolders or inside an opened playlist)
    - `rescan` (`"Rescan"`, `(76, 200)`, `84×30`)
    - `previous_page` (`"Back"`, `(170, 200)`, `72×30`)
    - `page_text` (`"1 / 9"`, `(248, 204)`, `88×24`, centered)
    - `next_page` (`"More"`, `(342, 200)`, `72×30`)
- **Active Context Queue & Pre-Loaded Boot State:**
  - `active_queue[LIBRARY_MAX_TRACKS]` (`uint16_t` library indices) + `active_queue_count` + `active_queue_pos`:
    - Populated from the active view (`All`, current `Folder`'s direct tracks, current `Playlist`'s entries, or current `Favorites` tracks) whenever a user taps a track row in `library_view`.
    - `Prev`, `Next`, EOF auto-advance, and `Shuffle` (`shuffle_order` permutes `0..active_queue_count - 1`!) operate on `active_queue`.
    - If the user unfavorites all tracks while playing from `Favs`, the currently playing song continues cleanly; if `active_queue` becomes empty, `Prev`/`Next` disable gracefully without crashing.
  - **Pre-loaded resume on boot (Builder calls noted):**
    - When boot `library_scan()` finishes (`boot_restored == false` and `library.status != LIBRARY_SCANNING`):
      - Apply saved `volume` and `play_mode`, rebuild matching `active_queue` + matching browser tab/folder/playlist state (falling back to `All` if saved folder/playlist/favs is missing), and look up `last_track_hash` in `library_index`.
      - If found: set `selected`, `current_path`, `preloaded_resume = true`, `resume_position_ms = saved.last_position_ms`, `resume_duration_ms = saved.last_duration_ms`, and cached `resume_title` / `resume_artist`, and switch to **`Now playing`** (`show_now(true)`) so `Play` is 1-tap away once `boot_view` dismisses (`seek_slider` can also be scrubbed before tapping `Play` to adjust `resume_position_ms`). When no saved track is found (fresh boot or card changed), stay on **`Music library`** (`show_now(false)`).
      - Tapping `Play` calls `player_request(PLAYER_COMMAND_PLAY, current_path, resume_position_ms)` and clears `preloaded_resume = false`.
  - **Persistence Triggers & `Stop` vs `Pause` Semantics (Builder call noted):**
    - **`Pause` / live `5,000 ms` `BKPSRAM` checkpoint:** Saves current mid-track `elapsed_ms` (`Pause` flushes QSPI; `5,000 ms` checkpoint writes `BKPSRAM` only for zero flash wear).
    - **`Stop`:** Resets `last_position_ms = 0` (`00:00`) while keeping `last_track_hash` selected and flushes QSPI so `Stop` -> `Play` (or `Stop` -> power-cycle -> `Play`) cleanly restarts the track from `00:00`.
    - **Favorite toggled, manual/EOF track switch (`last_position_ms = 0`), or `PlayMode` changed:** Flushes `BKPSRAM` + QSPI immediately (`flush_flash = true`); volume slider release writes `BKPSRAM` immediately and piggybacks on the next QSPI flush.

---

## 6. Verification & Acceptance Criteria

1. **Host Suites (`Debug` & `Release`, `/W4 /WX`):**
   - `playlist`: `.m3u` / `.m3u8` UTF-8 BOM, `#EXTM3U`/`#EXTINF`, `\r\n`, relative/`./`/`../`/root/absolute path resolution, `..` root-escape rejection, missing-track skipping, FNV-1a case-folding, and zero-I/O folder-tree listing.
   - `persist-store`: `PersistRecord` `2048 B` layout, CRC-32 corruption rejection, `BKPSRAM` 32-bit word-only access (verifying zero byte/unaligned accesses!), QSPI subsector append + ping-pong erase failover across simulated mid-write power loss, and highest-`sequence` selection between `BKPSRAM` and QSPI.
   - `display-startup`: `display_storage_read()` / `display_storage_write_sector()` temporarily disable `MPU_REGION_NUMBER6` before exiting Memory-Mapped Mode (`FMODE = 0`), issue JEDEC `0x06`/`0x20`/`0x02`/`0x05`/`0x03`, and restore Memory-Mapped Mode + `MPU_REGION_NUMBER6` without speculative bus stalls.
   - `player`: `player_request(PLAYER_COMMAND_PLAY, path, start_ms)` seeks to `start_ms` before `audio_out_start()` unmutes, plus playlist scan publication.
   - `player-ui`: `All` / `Folders` (`Up` + drill-down) / `Lists` / `Favs` tabs, row & header `Fav` toggling, context-scoped `Prev`/`Next`/`Repeat`/`Shuffle` within a Folder/Playlist/Favorites queue, and boot Last-Played pre-load + `Play` from saved timestamp.
2. **Target IAR Build:** `IarBuild.exe .\iar\SY-RTOS-MP3Player.ewp -make Debug -log warnings` succeeds with `0` errors and `0` warnings; `.sdram` stays at `0x2FFD40` (`0 B` growth) and `phase2_check.py stack-layout` passes.
