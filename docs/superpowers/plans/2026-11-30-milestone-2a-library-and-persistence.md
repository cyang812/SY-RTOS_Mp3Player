# Milestone 2A (Part 2) — Folder Browsing, `.m3u`/`.m3u8` Playlists, Favorites & Last-Played Resume Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Complete Milestone 2A (`#5`) with a 4-tab Library Browser (`All` | `Folders` | `Lists` | `Favs`), `.m3u`/`.m3u8` playlist indexing, context-scoped playback queues, and hybrid `BKPSRAM` + QSPI non-volatile Favorites & pre-loaded Last-Played resume.

**Architecture:** `middleware/playlist` computes 64-bit FNV-1a case-folded path hashes, indexes `.m3u`/`.m3u8` files during `player_reader_task`'s scan pass, and derives zero-I/O folder trees directly from `LibraryIndex`. `bsp/display` exposes word-aligned `BKPSRAM` (`0x40024000`) and `MPU_REGION_NUMBER6`-guarded JEDEC QSPI (`0x00FFE000`/`0x00FFF000`) primitives consumed by `middleware/persist_store`'s CRC-32 ping-pong journal. `app/player` supports pre-unmute `start_ms` seeks on `PLAYER_COMMAND_PLAY`, and `app/player_ui` drives the 4-tab browser, active-context queue, `Fav` toggles, and boot pre-load onto `Now playing`.

**Tech Stack:** C11, IAR EWARM `9.x` (`--fpu=None`, zero C heap), `SY-RTOS`, STM32F746G-DISCO (`BKPSRAM` + `QUADSPI` + FatFs `_FS_READONLY = 1`), LVGL 9, MSVC `/W4 /WX` host suites (`tests/run-host.ps1`).

**Spec:** `docs/superpowers/specs/2026-11-30-milestone-2a-library-and-persistence-design.md`

## Global Constraints

- `FPU = None` (`--fpu=None`): integer math only (`uint32_t` / `uint64_t`), zero `float` or `double`.
- Zero C heap (`__ICFEDIT_size_heap__ = 0`) and **zero `.sdram` growth** (`0x2FFD40 / 0x300000`, `704 B` spare untouched); all new state resides in internal `SRAM1` / `DTCM` `.bss`.
- `_FS_READONLY = 1` and single-owner FatFs (`player_reader_task` exclusively owns FatFs; `player_ui_task` exclusively owns `0x90000000` QSPI font reads and `display_qspi_*` journal calls outside `lv_timer_handler()`).
- `BKPSRAM` (`0x40024000..0x40024FFF`) sits in Cortex-M7 `Device` memory: every read/write must use 32-bit aligned `volatile uint32_t *` word loops (`0` byte/unaligned accesses).
- QSPI journal lives in the top two `4 KiB` subsectors (`0x00FFE000` and `0x00FFF000`, safely above `7.74 MiB` `cjk24.bin`) using universal 1-line 24-bit JEDEC opcodes (`0x06`, `0x20`, `0x02`, `0x05`, `0x03`) with `MPU_REGION_NUMBER6` disabled whenever `QUADSPI` leaves Memory-Mapped Mode.
- All host suites (`Debug` & `Release`, `/W4 /WX`) and IAR `Debug` build (`0` errors, `0` warnings) must pass.

## Review Focus

1. **QSPI `MPU_REGION_NUMBER6` & Memory-Mapped recovery on error:** `display_qspi_read()`, `display_qspi_erase_4k()`, and `display_qspi_write()` must disable `MPU_REGION_NUMBER6` (`__DSB(); __ISB();`) *before* calling `HAL_QSPI_Abort()` + `CLEAR_BIT(QUADSPI->CCR, QUADSPI_CCR_FMODE)`, and must always attempt `BSP_QSPI_EnableMemoryMappedMode()` + re-enable `MPU_REGION_NUMBER6` on exit (even if an erase/program command times out) so Cortex-M7 speculative reads never stall AHB and CJK glyph rendering stays mapped.
2. **Strict 32-bit aligned `BKPSRAM` access:** `display_bkpsram_read_words()` / `display_bkpsram_write_words()` must reject out-of-range offsets (`offset_bytes + word_count * 4 > 4096` or `(offset_bytes & 3) != 0`) and access `0x40024000` exclusively via `volatile uint32_t *` words so Cortex-M7 never faults on `Device` memory.
3. **`.m3u` / `.m3u8` path edge cases:** Handle UTF-8 BOM (`EF BB BF`), `\r\n` / `\n` / `\r`, `#EXTM3U` / `#EXTINF` comments, Windows `\` separators, `./` and `../` parent segments, root `/Music/a.mp3`, full `0:/Music/a.mp3`, and safely skip `..` above `0:`, `http://` URLs, or missing tracks without failing the playlist.
4. **Pre-loaded resume & `Stop` vs `Pause` semantics:** On boot with a valid `last_track_hash`, open `Now playing` (`Stopped`) showing cached Title/Artist, `MM:SS / MM:SS`, and `seek_slider` (scrubbing `seek_slider` while pre-loaded updates `resume_position_ms`; tapping `Play` passes `resume_position_ms` in `PLAYER_COMMAND_PLAY`; tapping a different Library track clears `preloaded_resume`; tapping `Stop` resets saved `last_position_ms = 0` while `Pause` saves `elapsed_ms`).
5. **Unfavoriting while playing from `Favs` queue:** Removing the currently playing track (or all tracks) from `Favs` must keep current audio playing cleanly while updating/clamping `active_queue` so subsequent `Prev`/`Next`/EOF transitions never index out of bounds.

---

### Task 1: `.m3u` / `.m3u8` Playlist Scanner, Path Hash & Zero-I/O Folder Tree Model

**Files:**
- Create: `middleware/playlist.h`
- Create: `middleware/playlist.c`
- Modify: `iar/SY-RTOS-MP3Player.ewp`
- Modify: `tests/run-host.ps1`
- Create: `tests/playlist_test.c`

**Interfaces:**
- Consumes: `LibraryIndex`, `LIBRARY_MAX_TRACKS`, `LIBRARY_MAX_DEPTH` from `middleware/library.h`; `filesystem_path_encode()`, `filesystem_path_decode()` from `middleware/filesystem_path.h`; `track_mount()`, `track_last_error()`, `track_note_fs_error()` from `middleware/track_reader.h`.
- Produces (`middleware/playlist.h`):
  ```c
  #ifndef PLAYLIST_H
  #define PLAYLIST_H

  #include <stdbool.h>
  #include <stddef.h>
  #include <stdint.h>
  #include "library.h"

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

  typedef struct {
      char name[PLAYLIST_NAME_CAPACITY];
      char path[PLAYER_PATH_CAPACITY];
      uint16_t track_count;
  } PlaylistFolderEntry;

  uint64_t playlist_path_hash(const char *path);
  int32_t playlist_find_track_by_hash(const LibraryIndex *library, uint64_t path_hash);
  void playlist_scan(PlaylistCatalog *catalog, const LibraryIndex *library,
                     const char *root, void (*yield)(void *), void *context);
  void playlist_list_folder(const LibraryIndex *library, const char *folder,
                            uint32_t *total_subfolders, uint32_t subfolder_offset,
                            PlaylistFolderEntry *subfolders, uint32_t subfolder_capacity,
                            uint16_t *direct_tracks, uint32_t *direct_track_count,
                            uint32_t direct_track_capacity);
  bool playlist_parent_folder(const char *folder, char *parent, size_t capacity);

  #endif
  ```

- [ ] **Step 1: Write failing tests in `tests/playlist_test.c` and register `playlist` in `tests/run-host.ps1`**

Add `@{ Name = 'playlist'; Sources = @('tests\playlist_test.c', 'middleware\playlist.c', 'middleware\text_encoding.c', 'middleware\filesystem_path.c') }` to `$storageTests` in `tests/run-host.ps1` (and add `'middleware\playlist.c'` to `player` / `player-real-decoder` / `player-ui` `Sources`).

In `tests/playlist_test.c`, test:
1. `playlist_path_hash()` case-insensitivity and `\` -> `/` normalization (`"0:/Jazz/Missing.MP3"` == `"0:\\jazz\\missing.mp3"` != `0ULL`), plus `playlist_find_track_by_hash()`.
2. `playlist_scan()` over fake FatFs directories containing nested `.m3u` and `.m3u8` files with UTF-8 BOM (`EF BB BF`), `#EXTM3U` / `#EXTINF` comments, `\r\n` and `\r` line endings, Unicode CJK paths, relative sibling (`song.mp3`), child (`Sub\\track.mp3`), `./` and `../Jazz/Missing.mp3` segments, root-relative (`/Pop/hit.mp3`), full `0:/...`, duplicate/custom playlist order preserved, and safe skipping of `../../escape.mp3`, `http://stream/live.mp3`, and nonexistent MP3s (Review Focus #3).
3. `playlist_list_folder()` and `playlist_parent_folder()` on `"0:"`, `"0:/Jazz"`, and `"0:/Jazz/Fusion Live"` verifying deduplicated sorted immediate subfolders, accurate recursive `track_count` per subfolder, sorted `direct_tracks`, paged `subfolder_offset`/`subfolder_capacity` slicing, and `playlist_parent_folder("0:", ...)` returning `false` while `"0:/Jazz/Fusion"` -> `"0:/Jazz"` -> `"0:"`.

- [ ] **Step 2: Run `playlist` host test to verify RED**

Run: `& .\tests\run-host.ps1 -Suite Storage -Case playlist -Configuration Debug`
Expected: FAIL (`playlist.h` / `playlist.c` missing).

- [ ] **Step 3: Implement `middleware/playlist.h`, `middleware/playlist.c`, and add `playlist.c` to `iar/SY-RTOS-MP3Player.ewp`**

Implement FNV-1a hashing (`0xCBF29CE484222325ULL`, `0x100000001B3ULL`), recursive `.m3u`/`.m3u8` discovery (`LIBRARY_MAX_DEPTH`), case-folded playlist sorting (`name` = filename without `.m3u`/`.m3u8` extension, truncated cleanly on UTF-8 boundary into `PLAYLIST_NAME_CAPACITY`), chunked `512 B` line reader (handling lines longer than `512 B` by discarding overflow until newline without corrupting the next line!), canonical `0:/...` path resolver, binary search against sorted `library->paths`, and zero-I/O `playlist_list_folder()` / `playlist_parent_folder()`. Add `$PROJ_DIR$\..\middleware\playlist.c` to `Player UI and metadata` in `iar/SY-RTOS-MP3Player.ewp`.

- [ ] **Step 4: Run `Storage` host suite (`Debug` & `Release`) and IAR build to verify GREEN**

Run:
- `& .\tests\run-host.ps1 -Suite Storage -Case playlist -Configuration Debug`
- `& .\tests\run-host.ps1 -Suite Storage -Case playlist -Configuration Release`
- `& 'C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\iarbuild.exe' .\iar\SY-RTOS-MP3Player.ewp -make Debug -log warnings`
Expected: PASS (`0` errors, `0` warnings; `.sdram` unchanged at `0x2FFD40`).

- [ ] **Step 5: Commit Task 1**

```powershell
git add middleware/playlist.h middleware/playlist.c iar/SY-RTOS-MP3Player.ewp tests/run-host.ps1 tests/playlist_test.c
git commit -m "feat(library): add .m3u/.m3u8 playlist scanner and in-memory folder tree model" -m "Co-authored-by: Copilot <223556219+Copilot@users.noreply.github.com>"
```

---

### Task 2: `BKPSRAM` + JEDEC QSPI Storage Primitives & `persist_store` Journal

**Files:**
- Create: `middleware/persist_store.h`
- Create: `middleware/persist_store.c`
- Modify: `bsp/display.h`
- Modify: `bsp/display.c`
- Modify: `tests/fakes/stm32f7xx_hal.h`
- Modify: `iar/SY-RTOS-MP3Player.ewp`
- Modify: `tests/run-host.ps1`
- Modify: `tests/display_startup_test.c`
- Create: `tests/persist_store_test.c`

**Interfaces:**
- Produces (`bsp/display.h`):
  ```c
  #define DISPLAY_QSPI_JOURNAL_BASE 0x00FFE000U
  #define DISPLAY_QSPI_JOURNAL_BYTES 0x00002000U

  bool display_bkpsram_read_words(uint32_t offset_bytes, uint32_t *words, size_t word_count);
  bool display_bkpsram_write_words(uint32_t offset_bytes, const uint32_t *words, size_t word_count);
  bool display_qspi_read(uint32_t offset, uint8_t *data, size_t bytes);
  bool display_qspi_erase_4k(uint32_t offset);
  bool display_qspi_write(uint32_t offset, const uint8_t *data, size_t bytes);
  ```
- Produces (`middleware/persist_store.h`):
  ```c
  #ifndef PERSIST_STORE_H
  #define PERSIST_STORE_H

  #include <stdbool.h>
  #include <stddef.h>
  #include <stdint.h>

  #define PERSIST_MAGIC UINT32_C(0x53505953)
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
      uint8_t volume;
      uint8_t play_mode;
      uint32_t sequence;
      uint8_t queue_kind;
      uint8_t reserved0;
      uint16_t fav_count;
      uint64_t last_track_hash;
      uint64_t queue_hash;
      uint32_t last_position_ms;
      uint32_t last_duration_ms;
      char last_title[128];
      char last_artist[128];
      uint64_t fav_hashes[PERSIST_MAX_FAVORITES];
      uint8_t reserved1[84];
      uint32_t crc32;
  } PersistRecord;

  typedef struct {
      uint8_t volume;
      uint8_t play_mode;
      uint8_t queue_kind;
      uint16_t fav_count;
      uint32_t sequence;
      uint64_t last_track_hash;
      uint64_t queue_hash;
      uint32_t last_position_ms;
      uint32_t last_duration_ms;
      char last_title[128];
      char last_artist[128];
      uint64_t fav_hashes[PERSIST_MAX_FAVORITES];
  } PersistState;

  void persist_defaults(PersistState *state);
  bool persist_load(PersistState *state);
  bool persist_save(PersistState *state, bool flush_flash);
  bool persist_is_favorite(const PersistState *state, uint64_t track_hash);
  bool persist_toggle_favorite(PersistState *state, uint64_t track_hash, bool *now_favorite);

  #endif
  ```

- [ ] **Step 1: Write failing tests in `tests/persist_store_test.c` and `tests/display_startup_test.c`**

Register `@{ Name = 'persist-store'; Sources = @('tests\persist_store_test.c', 'middleware\persist_store.c', 'middleware\text_encoding.c') }` in `$storageTests` (and add `'middleware\persist_store.c'` to `player-ui` `Sources`) in `tests/run-host.ps1`.

1. In `tests/persist_store_test.c`, test:
   - `_Static_assert(sizeof(PersistRecord) == 2048U, ...)` and clean defaults on blank (`0xFF` QSPI / `0x00` `BKPSRAM`) media (`volume == 40`, `play_mode == 0`, `fav_count == 0`).
   - `BKPSRAM`-only saves (`flush_flash = false`) alternate slots `0` (`offset 0`) and `1` (`offset 2048`) using 32-bit word calls (`word_count == 512`) without touching QSPI; when `BKPSRAM` has higher `sequence` than QSPI (warm reset), `persist_load()` selects `BKPSRAM`; when `BKPSRAM` is wiped (simulated USB power-off), `persist_load()` recovers the latest QSPI slot!
   - QSPI 4-slot append + ping-pong subsector erase (`0x00FFE000` slots `0, 1`, `0x00FFF000` slots `2, 3`): verify slot `1` in an already-erased subsector writes with **zero** `display_qspi_erase_4k` calls, rolling to the other subsector erases only the inactive subsector, and a simulated mid-write power loss (partial/corrupted newest slot) falls back cleanly to the previous valid CRC-32 slot!
   - `persist_toggle_favorite()` add, duplicate prevention, middle-item removal compaction, `PERSIST_MAX_FAVORITES` (`208`) cap rejection, and `0ULL` hash rejection.
2. In `tests/display_startup_test.c` (Review Focus #1 & #2):
   - Stub `QUADSPI` / `HAL_QSPI_*` / `BKPSRAM_BASE` in `TEST_DISPLAY` (`tests/fakes/stm32f7xx_hal.h` + `tests/display_startup_test.c`).
   - Assert `display_bkpsram_write_words()` / `display_bkpsram_read_words()` round-trip `512` words cleanly and reject unaligned offsets (`offset_bytes = 2`) or out-of-bounds spans (`> 4096 B`).
   - Assert `display_qspi_erase_4k(0x00FFE000U)`, `display_qspi_write(0x00FFE000U, ...)`, and `display_qspi_read(0x00FFE000U, ...)`:
     - Reject offsets `< 0x00FFE000U` (never allowing writes into the `0x00000000..0x007FFFFF` font region!),
     - Disable `MPU_REGION_NUMBER6` (`!normal_read(0x90000000U)`) *before* `HAL_QSPI_Abort()` / `CLEAR_BIT(CCR, FMODE)` and issue JEDEC 1-line commands (`0x06`, `0x20`, `0x02`, `0x05`, `0x03`),
     - Re-enable `BSP_QSPI_EnableMemoryMappedMode()` and `MPU_REGION_NUMBER6` (`normal_read(0x90000000U)`) afterward — including when a `HAL_QSPI_Command` fails mid-operation!

- [ ] **Step 2: Run `persist-store` and `display-startup` host tests to verify RED**

Run: `& .\tests\run-host.ps1 -Suite Storage -Case persist-store -Configuration Debug`
Expected: FAIL (`persist_store.h` / `persist_store.c` missing).

- [ ] **Step 3: Implement `bsp/display.*` storage primitives and `middleware/persist_store.*`**

1. In `bsp/display.c`:
   - Enable `BKPSRAM` in `display_init()` (`__HAL_RCC_PWR_CLK_ENABLE(); HAL_PWR_EnableBkUpAccess(); __HAL_RCC_BKPSRAM_CLK_ENABLE();`, tracking `bkpsram_ready = true`).
   - Implement `display_bkpsram_read_words()` and `display_bkpsram_write_words()` using `volatile uint32_t *` word loops over `BKPSRAM_BASE` (`0x40024000U`).
   - Implement `enter_qspi_indirect()` / `leave_qspi_indirect()` around `QSPIHandle`: disable `MPU_REGION_NUMBER6` (`__DSB(); __ISB();`), call `HAL_QSPI_Abort(&QSPIHandle)`, `CLEAR_BIT(QSPIHandle.Instance->CCR, QUADSPI_CCR_FMODE)`; run 1-line 24-bit JEDEC `0x03` (`READ`), `0x06` (`WREN`) + `0x20` (`4KB ERASE`) + `0x05` (`RDSR` `WIP == 0` poll up to `800 ms`), and `256 B` page-chunked `0x06` + `0x02` (`PAGE PROG`) + `0x05` poll; always call `leave_qspi_indirect()` (`BSP_QSPI_EnableMemoryMappedMode()` + `allow_memory(MPU_REGION_NUMBER6, ...)` if `font_mapped` was active). Enforce `[DISPLAY_QSPI_JOURNAL_BASE, DISPLAY_QSPI_JOURNAL_BASE + DISPLAY_QSPI_JOURNAL_BYTES)` bounds on all QSPI journal operations.
2. Create `middleware/persist_store.h` and `middleware/persist_store.c` (using the same 16-entry IEEE `0xEDB88320` nibble CRC-32 table as `font_pack.c`, zero `float`, zero heap, 4-byte aligned `static PersistRecord scratch`), and add `$PROJ_DIR$\..\middleware\persist_store.c` to `iar/SY-RTOS-MP3Player.ewp`.

- [ ] **Step 4: Run `persist-store`, `display-startup` (`Debug` & `Release`), and IAR build to verify GREEN**

Run:
- `& .\tests\run-host.ps1 -Suite Storage -Case persist-store -Configuration Debug`
- `& .\tests\run-host.ps1 -Suite Ui -Case display-startup -Configuration Debug`
- `& .\tests\run-host.ps1 -Suite Storage -Case persist-store -Configuration Release`
- `& .\tests\run-host.ps1 -Suite Ui -Case display-startup -Configuration Release`
- `& 'C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\iarbuild.exe' .\iar\SY-RTOS-MP3Player.ewp -make Debug -log warnings`
Expected: PASS (`0` errors, `0` warnings; `.sdram` unchanged at `0x2FFD40`).

- [ ] **Step 5: Commit Task 2**

```powershell
git add bsp/display.h bsp/display.c middleware/persist_store.h middleware/persist_store.c iar/SY-RTOS-MP3Player.ewp tests/fakes/stm32f7xx_hal.h tests/run-host.ps1 tests/display_startup_test.c tests/persist_store_test.c
git commit -m "feat(persist): add hybrid BKPSRAM and MPU-safe JEDEC QSPI state journal" -m "Co-authored-by: Copilot <223556219+Copilot@users.noreply.github.com>"
```

---

### Task 3: Pre-Unmute `PLAYER_COMMAND_PLAY` Resume Offset & Playlist Scan Publication

**Files:**
- Modify: `app/player.h`
- Modify: `app/player.c`
- Test: `tests/player_test.c`

**Interfaces:**
- Consumes: `PlaylistCatalog`, `PlaylistInfo`, `PlaylistFolderEntry`, `playlist_scan()`, `playlist_list_folder()`, `playlist_find_track_by_hash()` from `middleware/playlist.h`.
- Produces (`app/player.h`):
  ```c
  /* player_request(PLAYER_COMMAND_PLAY, path, start_ms): value is initial seek offset in ms (0 = start of file). */
  int32_t player_find_track_by_hash(uint64_t path_hash);
  void player_list_folder(const char *folder,
                          uint32_t *total_subfolders, uint32_t subfolder_offset,
                          PlaylistFolderEntry *subfolders, uint32_t subfolder_capacity,
                          uint16_t *direct_tracks, uint32_t *direct_track_count,
                          uint32_t direct_track_capacity);
  uint32_t player_playlist_count(void);
  bool player_playlist_info(uint32_t index, PlaylistInfo *info);
  uint32_t player_playlist_tracks(uint32_t index, uint16_t *tracks, uint32_t capacity);
  ```

- [ ] **Step 1: Write failing tests in `tests/player_test.c`**

Extend `tests/player_test.c`:
1. Stub `playlist_scan()` in `tests/player_test.c` populating 1 playlist (`"Chill"`, 1 entry `0`) when `library_index.status == LIBRARY_READY`, and assert `player_playlist_count() == 1U`, `player_playlist_info(0, &info)`, and `player_playlist_tracks(0, tracks, 4)` in the `"library"` scenario (while returning `0` while `LIBRARY_SCANNING`!).
2. Add scenario `"play-start-offset"`: call `player_request(PLAYER_COMMAND_PLAY, "demo.mp3", 4000U)` (and test superseding `player_request(PLAYER_COMMAND_PLAY, "demo.mp3", 2000U)` before start), verify `track_seek_ms(2000U, ...)` executes **before** `audio_out_start()` (`starts == 0` when `track_seek_ms` runs!), `reprimes == 0U` (no post-start reprime needed!), `diagnostics.consumed_frames` starts at `2000 * 44100 / 1000` before advancing by played frames, and if `!seekable`, `PLAYER_COMMAND_PLAY` with `start_ms > 0` gracefully plays from `0` without error.

- [ ] **Step 2: Run `player` host test to verify RED**

Run: `& .\tests\run-host.ps1 -Suite Player -Case player -Configuration Debug`
Expected: FAIL (`player_playlist_count` undeclared / `start_ms` ignored).

- [ ] **Step 3: Implement playlist catalog accessors and pre-unmute `initial_seek_ms` in `app/player.h` and `app/player.c`**

1. Add `static PlaylistCatalog playlist_catalog;` (in `.bss`, NOT `.sdram`) in `app/player.c`. In `player_reader_task`'s `scan` branch: reset `playlist_catalog` before scan, call `playlist_scan(&playlist_catalog, &library_index, "0:", scan_progress, &scan_steps)` when `library_index.status == LIBRARY_READY || library_index.status == LIBRARY_LIMIT` (before publishing `library_snapshot.status` under `lock_shared()`), and implement mutex-protected `player_find_track_by_hash()`, `player_list_folder()`, `player_playlist_count()`, `player_playlist_info()`, and `player_playlist_tracks()` (returning `-1` / `0` / `false` while `library_snapshot.status == LIBRARY_SCANNING`).
2. Store `initial_seek_ms = value` when accepting `PLAYER_COMMAND_PLAY`. In `play_track()`, after the initial prefill wait completes (and first `next_pcm` or `track_get_stream_info` confirms `diagnostics.seekable`), if `initial_seek_ms > 0U && diagnostics.seekable`: run the same epoch seek handoff with `player_reader_task` (`++seek_epoch`, `seek_target_ms = initial_seek_ms`, `seek_pending = true`, reset `ring` + `mp3_reset()`, wait for `reader_epoch == expected_epoch && (buffered >= PLAYER_PREFILL_BYTES || eof)`) **before** decoding `prime[0..1]` and calling `audio_out_init()` / `audio_out_prime()` / `audio_out_start()`, setting `diagnostics.consumed_frames = ((uint64_t)landed_ms * stream_rate) / 1000ULL` (and padding `prime[0..1]` with `0` into `PLAYER_DRAINING` if `initial_seek_ms` lands right at `PCM_END`, without recording `PLAYER_ERROR_EMPTY`!).

- [ ] **Step 4: Run `Player` (`Debug` & `Release`) and IAR build to verify GREEN**

Run:
- `& .\tests\run-host.ps1 -Suite Player -Configuration Debug`
- `& .\tests\run-host.ps1 -Suite Player -Configuration Release`
- `& 'C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\iarbuild.exe' .\iar\SY-RTOS-MP3Player.ewp -make Debug -log warnings`
Expected: PASS (`0` errors, `0` warnings; `.sdram` unchanged at `0x2FFD40`).

- [ ] **Step 5: Commit Task 3**

```powershell
git add app/player.h app/player.c tests/player_test.c
git commit -m "feat(player): add pre-unmute start_ms resume seek and playlist scan accessors" -m "Co-authored-by: Copilot <223556219+Copilot@users.noreply.github.com>"
```

---

### Task 4: 4-Tab Library Browser (`All` | `Folders` | `Lists` | `Favs`), Active Queue, `Fav` Controls & Boot Resume UI

**Files:**
- Modify: `app/player_ui.c`
- Modify: `tests/player_ui_test.c`
- Modify: `README.md`
- Modify: `docs/phase-two-player.md`

**Interfaces:**
- Consumes: `playlist.h` (Task 1), `persist_store.h` (Task 2), `player_find_track_by_hash`, `player_list_folder`, `player_playlist_*`, and `player_request(PLAYER_COMMAND_PLAY, path, start_ms)` (Task 3).
- Produces: Unchanged `app/player_ui.h` public API.

- [ ] **Step 1: Write failing tests in `tests/player_ui_test.c`**

Extend `tests/player_ui_test.c` (providing RAM-backed stubs for `display_bkpsram_*` and `display_qspi_*` + `player_playlist_*` with 1 playlist `"Chill Mix"` containing `[2, 0]` i.e. `z.mp3` then `中文.mp3`, and capturing `last_play_start_ms` on `PLAYER_COMMAND_PLAY`):
1. **Boot Pre-Load Resume (`Review Focus #4`):**
   - Pre-seed a valid `PersistState` before `player_ui_init()` (`volume = 65`, `play_mode = PLAY_MODE_REPEAT_ALL`, `last_track_hash = playlist_path_hash(paths[1])`, `last_position_ms = 90000U`, `last_duration_ms = 180000U`, `last_title = "Saved Song"`, `last_artist = "Saved Artist"`, 1 favorite `paths[2]`).
   - Verify that once `library.status = LIBRARY_READY` and `boot_view` dismisses, UI opens directly onto **`Now playing`** (`Stopped` state) displaying `"Saved Song"`, `"Saved Artist"`, `"01:30"`, `"03:00"`, `"Vol 65"`, and `"All"`.
   - Scrub `seek_slider` while still in pre-loaded `Stopped` state to ~`00:45` (assert `PLAYER_COMMAND_SEEK` is NOT sent while `STOPPED`, and `"00:45"` updates), then click `"Play"`: assert `PLAYER_COMMAND_PLAY` is sent for `paths[1]` with `last_play_start_ms` ~`45000U`!
   - Verify clicking `"Stop"` resets saved `last_position_ms` in persisted state to `0U` (while `"Pause"` commits non-zero `elapsed_ms` to QSPI).
2. **4-Tab Browser (`All` | `Folders` | `Lists` | `Favs`) + Active-Context Queue (`Review Focus #5`):**
   - Switch to `"Library"`: verify top tabs `"All"`, `"Folders"`, `"Lists"`, `"Favs"` are visible (`"Fav"` / `"Lyrics"` header buttons hidden on Library).
   - Click `"Folders"`: verify subfolder rows `"Album"` and `"Music"` + root file `"z.mp3"` appear; drill into `"Album"` -> verify `"another.mp3"` appears (`1` track queue: in `"All"` mode, EOF wraps `"another.mp3"` to itself rather than playing `"z.mp3"`!), and click `"Up"` to return to `"0:"`.
   - Click `"Lists"` -> drill into `"Chill Mix"` -> tap `"z.mp3"`: verify `"Next"` advances to `"中文.mp3"` (playlist order `[2, 0]`, NOT library index order!).
   - Toggle `"Fav"` on `"Now playing"` header (and on a Library track row), switch to `"Favs"` tab, start playback from `"Favs"`, then unfavorite all tracks while playing (`Review Focus #5`): verify playback continues cleanly without crashing and `"Prev"`/`"Next"` disable safely when the queue empties; finally click `"All"` tab to return to the full 3-track library for remaining checks.

- [ ] **Step 2: Run `player-ui` host test to verify RED**

Run: `& .\tests\run-host.ps1 -Suite Ui -Case player-ui -Configuration Debug`
Expected: FAIL (`"Folders"` / `"Lists"` / `"Favs"` / `"Up"` / `"Fav"` widgets & boot resume not yet implemented).

- [ ] **Step 3: Implement 4-tab browser, active queue, `Fav` buttons, and hybrid persistence in `app/player_ui.c` (+ docs)**

Implement Spec §5.4 cleanly in `app/player_ui.c` using `player_list_folder()`, `player_find_track_by_hash()`, `player_playlist_*()`, and `persist_*()` (zero `256 KiB` path copies in UI!). Update `README.md` and `docs/phase-two-player.md` to document `All`/`Folders`/`Lists`/`Favs` browsing, `.m3u`/`.m3u8` playlists, non-volatile Favorites, and power-on Last-Played resume.

- [ ] **Step 4: Run full Debug & Release host suites, 68 real MP3 replay, IAR Debug build, and `phase2_check.py`**

Run:
- `& .\tests\run-host.ps1 -Suite All -Configuration Debug`
- `& .\tests\run-host.ps1 -Suite All -Configuration Release`
- Replay all 68 real MP3s in `C:\Users\cyang\Desktop\MP3` through `track-metadata.exe` + `player-ui.exe`
- `& 'C:\Program Files\IAR Systems\Embedded Workbench 9.1\common\bin\iarbuild.exe' .\iar\SY-RTOS-MP3Player.ewp -make Debug -log warnings`
- `python .\tools\phase2_check.py stack-layout --msp 0x2000FF00 .\iar\Debug\List\SY-RTOS-MP3Player.map`
- `git diff --check`
Expected: All Debug & Release suites PASS (`26/26` executables per configuration), **68 / 68** real MP3s PASS, IAR Debug build succeeds (`0` errors, `0` warnings), `.sdram` stays at `0x2FFD40` (`0 B` growth), and `stack-layout` PASSes.

- [ ] **Step 5: Commit Task 4**

```powershell
git add app/player_ui.c tests/player_ui_test.c README.md docs/phase-two-player.md
git commit -m "feat(ui): add folder/playlist/favorites browser, scoped queues, and boot resume" -m "Co-authored-by: Copilot <223556219+Copilot@users.noreply.github.com>"
```
