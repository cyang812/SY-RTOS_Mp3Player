#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>
#include "ff.h"
#include "library.h"
#include "playlist.h"
#include "text_encoding.h"
#include "track_reader.h"

typedef struct {
    const wchar_t *dir;
    const wchar_t *name;
    BYTE attr;
} FakeEntry;

typedef struct {
    const wchar_t *path;
    const char *content;
    size_t size;
} FakeFile;

static LibraryIndex library;
static PlaylistCatalog catalog;
static FATFS filesystem;
static unsigned int open_dir_handles;
static unsigned int open_file_handles;
static uint32_t noted_fs_errors;
static uint32_t last_noted_fs_error;
static size_t max_read_chunk;
static bool fail_playlist_open;
static bool fail_playlist_read;
static size_t fail_chill_after_offset;
static bool many_playlists;
static bool pool_overflow_playlists;
static bool many_entries;

/* 1 ASCII 'A' + 21 x 3-byte UTF-8 '汉' (\xE6\xB1\x89) = 64 bytes (> 63 max content bytes) */
#define LONG_CJK_STEM \
    "A" \
    "\xE6\xB1\x89\xE6\xB1\x89\xE6\xB1\x89\xE6\xB1\x89\xE6\xB1\x89" \
    "\xE6\xB1\x89\xE6\xB1\x89\xE6\xB1\x89\xE6\xB1\x89\xE6\xB1\x89" \
    "\xE6\xB1\x89\xE6\xB1\x89\xE6\xB1\x89\xE6\xB1\x89\xE6\xB1\x89" \
    "\xE6\xB1\x89\xE6\xB1\x89\xE6\xB1\x89\xE6\xB1\x89\xE6\xB1\x89" \
    "\xE6\xB1\x89"

#define LONG_CJK_STEM_EXPECTED \
    "A" \
    "\xE6\xB1\x89\xE6\xB1\x89\xE6\xB1\x89\xE6\xB1\x89\xE6\xB1\x89" \
    "\xE6\xB1\x89\xE6\xB1\x89\xE6\xB1\x89\xE6\xB1\x89\xE6\xB1\x89" \
    "\xE6\xB1\x89\xE6\xB1\x89\xE6\xB1\x89\xE6\xB1\x89\xE6\xB1\x89" \
    "\xE6\xB1\x89\xE6\xB1\x89\xE6\xB1\x89\xE6\xB1\x89\xE6\xB1\x89"

#define LONG_CJK_PLAYLIST_W \
    L"0:/Lists/A" \
    L"\x6C49\x6C49\x6C49\x6C49\x6C49\x6C49\x6C49\x6C49\x6C49\x6C49" \
    L"\x6C49\x6C49\x6C49\x6C49\x6C49\x6C49\x6C49\x6C49\x6C49\x6C49" \
    L"\x6C49.m3u8"

#define LONG_CJK_NAME_W \
    L"A" \
    L"\x6C49\x6C49\x6C49\x6C49\x6C49\x6C49\x6C49\x6C49\x6C49\x6C49" \
    L"\x6C49\x6C49\x6C49\x6C49\x6C49\x6C49\x6C49\x6C49\x6C49\x6C49" \
    L"\x6C49.m3u8"

static char chill_m3u8_buf[2048];
static size_t chill_m3u8_len;
static char huge_entries_buf[16384];
static size_t huge_entries_len;

static const char z_root_m3u[] =
    "#EXTM3U\r"
    "../escape.mp3\r"
    "root_song.mp3\r"
    "Jazz\\Sub\\track.mp3\r";

static const char setlist_m3u[] =
    "# Jazz setlist\n"
    "./Fusion Live/solos.mp3\n"
    "Sub\\track.mp3\n"
    "Blue.mp3";

static const char long_cjk_m3u8[] =
    "\xEF\xBB\xBF/Pop/hit.mp3\r\n";

static const FakeEntry fs_entries[] = {
    { L"0:", L"z_root.M3U", 0 },
    { L"0:", L"escape.mp3", 0 },
    { L"0:", L"Lists", AM_DIR },
    { L"0:", L"Pop", AM_DIR },
    { L"0:", L"Jazz", AM_DIR },
    { L"0:", L"\x534E\x8BED", AM_DIR },
    { L"0:", L"root_song.mp3", 0 },

    { L"0:/Lists", L"chill.m3u8", 0 },
    { L"0:/Lists", LONG_CJK_NAME_W, 0 },
    { L"0:/Lists", L"notes.txt", 0 },

    { L"0:/Pop", L"hit.mp3", 0 },

    { L"0:/Jazz", L"Missing.mp3", 0 },
    { L"0:/Jazz", L"setlist.m3u", 0 },
    { L"0:/Jazz", L"Sub", AM_DIR },
    { L"0:/Jazz", L"Fusion Live", AM_DIR },
    { L"0:/Jazz", L"Blue.mp3", 0 },

    { L"0:/Jazz/Sub", L"track.mp3", 0 },

    { L"0:/Jazz/Fusion Live", L"solos.mp3", 0 },
    { L"0:/Jazz/Fusion Live", L"improvisation.mp3", 0 },

    { L"0:/\x534E\x8BED", L"\x591C\x66F2.mp3", 0 }
};

static const wchar_t * const dir_table[] = {
    L"0:",
    L"0:/Lists",
    L"0:/Pop",
    L"0:/Jazz",
    L"0:/Jazz/Sub",
    L"0:/Jazz/Fusion Live",
    L"0:/\x534E\x8BED"
};

static void count_yields(void *context)
{
    uint32_t *counter = context;
    (*counter)++;
}

TrackReadResult track_mount(void)
{
    return TRACK_OK;
}

uint32_t track_last_error(void)
{
    return 0;
}

void track_note_fs_error(uint32_t error)
{
    noted_fs_errors++;
    last_noted_fs_error = error;
}

FRESULT f_mount(FATFS *fs, const TCHAR *path, BYTE opt)
{
    (void)fs;
    (void)path;
    (void)opt;
    return FR_OK;
}

FRESULT f_opendir(DIR *directory, const TCHAR *path)
{
    size_t i;
    memset(directory, 0, sizeof *directory);
    if (many_playlists || pool_overflow_playlists || many_entries) {
        assert(wcscmp(path, L"0:") == 0);
        directory->obj.sclust = 0;
        open_dir_handles++;
        return FR_OK;
    }
    for (i = 0; i < _countof(dir_table); ++i) {
        if (wcscmp(path, dir_table[i]) == 0) {
            directory->obj.sclust = (DWORD)(i + 1U);
            open_dir_handles++;
            return FR_OK;
        }
    }
    return FR_NO_PATH;
}

FRESULT f_readdir(DIR *directory, FILINFO *info)
{
    memset(info, 0, sizeof *info);
    if (many_playlists) {
        unsigned int row = (unsigned int)directory->dptr++;
        if (row == 0U) {
            assert(wcscpy_s(info->fname, _countof(info->fname), L"song.mp3") == 0);
        } else if (row <= PLAYLIST_MAX_COUNT + 5U) {
            assert(swprintf_s(info->fname, _countof(info->fname), L"list_%02u.m3u",
                              (unsigned int)(PLAYLIST_MAX_COUNT + 5U - row)) > 0);
        }
        return FR_OK;
    }
    if (pool_overflow_playlists) {
        unsigned int row = (unsigned int)directory->dptr++;
        if (row == 0U) {
            assert(wcscpy_s(info->fname, _countof(info->fname), L"song.mp3") == 0);
        } else if (row <= 12U) {
            size_t k;
            assert(swprintf_s(info->fname, _countof(info->fname), L"p%02u_", row - 1U) == 4);
            for (k = 0U; k < 240U; ++k) {
                info->fname[4U + k] = L'\x6C49';
            }
            assert(wcscpy_s(info->fname + 244U, _countof(info->fname) - 244U, L".m3u") == 0);
        } else if (row == 13U) {
            assert(wcscpy_s(info->fname, _countof(info->fname), L"z_short.m3u") == 0);
        }
        return FR_OK;
    }
    if (many_entries) {
        unsigned int row = (unsigned int)directory->dptr++;
        if (row == 0U) {
            assert(wcscpy_s(info->fname, _countof(info->fname), L"song.mp3") == 0);
        } else if (row == 1U) {
            assert(wcscpy_s(info->fname, _countof(info->fname), L"huge.m3u8") == 0);
        }
        return FR_OK;
    }
    assert(directory->obj.sclust >= 1U && directory->obj.sclust <= _countof(dir_table));
    {
        const wchar_t *dir_name = dir_table[directory->obj.sclust - 1U];
        unsigned int target = (unsigned int)directory->dptr++;
        unsigned int seen = 0U;
        size_t i;
        for (i = 0; i < _countof(fs_entries); ++i) {
            if (wcscmp(fs_entries[i].dir, dir_name) == 0) {
                if (seen == target) {
                    assert(wcscpy_s(info->fname, _countof(info->fname), fs_entries[i].name) == 0);
                    info->fattrib = fs_entries[i].attr;
                    break;
                }
                seen++;
            }
        }
    }
    return FR_OK;
}

FRESULT f_closedir(DIR *directory)
{
    (void)directory;
    assert(open_dir_handles != 0U);
    open_dir_handles--;
    return FR_OK;
}

FRESULT f_open(FIL *file, const TCHAR *path, BYTE mode)
{
    assert(mode == FA_READ);
    if (fail_playlist_open) {
        return FR_DISK_ERR;
    }
    memset(file, 0, sizeof *file);
    file->obj.fs = &filesystem;
    if (many_playlists || pool_overflow_playlists) {
        file->obj.sclust = 100U;
        file->obj.objsize = 9U;
        open_file_handles++;
        return FR_OK;
    }
    if (many_entries && wcscmp(path, L"0:/huge.m3u8") == 0) {
        file->obj.sclust = 101U;
        file->obj.objsize = (FSIZE_t)huge_entries_len;
        open_file_handles++;
        return FR_OK;
    }
    if (wcscmp(path, L"0:/Lists/chill.m3u8") == 0) {
        file->obj.sclust = 1U;
        file->obj.objsize = (FSIZE_t)chill_m3u8_len;
    } else if (wcscmp(path, L"0:/z_root.M3U") == 0) {
        file->obj.sclust = 2U;
        file->obj.objsize = (FSIZE_t)(sizeof z_root_m3u - 1U);
    } else if (wcscmp(path, L"0:/Jazz/setlist.m3u") == 0) {
        file->obj.sclust = 3U;
        file->obj.objsize = (FSIZE_t)(sizeof setlist_m3u - 1U);
    } else if (wcscmp(path, LONG_CJK_PLAYLIST_W) == 0) {
        file->obj.sclust = 4U;
        file->obj.objsize = (FSIZE_t)(sizeof long_cjk_m3u8 - 1U);
    } else {
        return FR_NO_FILE;
    }
    open_file_handles++;
    return FR_OK;
}

FRESULT f_read(FIL *file, void *destination, UINT requested, UINT *actual)
{
    const char *src = NULL;
    size_t remaining;
    *actual = 0U;
    if (fail_playlist_read) {
        return FR_DISK_ERR;
    }
    if (fail_chill_after_offset != 0U && file->obj.sclust == 1U &&
        file->fptr >= (FSIZE_t)fail_chill_after_offset) {
        return FR_DISK_ERR;
    }
    switch (file->obj.sclust) {
    case 1U: src = chill_m3u8_buf; break;
    case 2U: src = z_root_m3u; break;
    case 3U: src = setlist_m3u; break;
    case 4U: src = long_cjk_m3u8; break;
    case 100U: src = "song.mp3\n"; break;
    case 101U: src = huge_entries_buf; break;
    default: return FR_INT_ERR;
    }
    remaining = (size_t)(file->obj.objsize - file->fptr);
    if (remaining > (size_t)requested) {
        remaining = (size_t)requested;
    }
    if (max_read_chunk != 0U && remaining > max_read_chunk) {
        remaining = max_read_chunk;
    }
    if (remaining != 0U) {
        memcpy(destination, src + file->fptr, remaining);
        file->fptr += (FSIZE_t)remaining;
    }
    *actual = (UINT)remaining;
    return FR_OK;
}

FRESULT f_close(FIL *file)
{
    assert(open_file_handles != 0U);
    open_file_handles--;
    file->obj.fs = NULL;
    return FR_OK;
}

static void build_chill_m3u8(void)
{
    char overlong_comment[600];
    char overlong_path[600];
    int written;
    memset(overlong_comment, 'x', sizeof overlong_comment - 1U);
    overlong_comment[0] = '#';
    overlong_comment[sizeof overlong_comment - 1U] = '\0';

    memset(overlong_path, 'a', sizeof overlong_path - 5U);
    memcpy(overlong_path + sizeof overlong_path - 5U, ".mp3", 5U);

    written = snprintf(
        chill_m3u8_buf, sizeof chill_m3u8_buf,
        "\xEF\xBB\xBF#EXTM3U\r\n"
        "%s\r\n"
        "#EXTINF:215,Jazz - Missing\r\n"
        "  ../Jazz/Missing.mp3 \t \r\n"
        "%s\r\n"
        "./SubList/../../Pop/hit.mp3\r\n"
        "../../escape.mp3\r\n"
        "http://stream/live.mp3\r\n"
        "https://example.org/stream.mp3\r\n"
        "../Jazz/NonExistent.mp3\r\n"
        "/Pop/hit.mp3\r\n"
        "0:\\jazz\\BLUE.MP3\r\n"
        "../\xE5\x8D\x8E\xE8\xAF\xAD/\xE5\xA4\x9C\xE6\x9B\xB2.mp3\r\n",
        overlong_comment, overlong_path);
    assert(written > 0 && (size_t)written < sizeof chill_m3u8_buf);
    chill_m3u8_len = (size_t)written;
}

static uint16_t must_find_track(const char *target)
{
    uint32_t i;
    for (i = 0; i < library.count; ++i) {
        const char *p = library_track_path(&library, i);
        if (p != NULL && strcmp(p, target) == 0) {
            return (uint16_t)i;
        }
    }
    assert(!"track missing from scanned library");
    return 0U;
}

static void test_hashing_and_lookup(void)
{
    uint64_t h1 = playlist_path_hash("0:/Jazz/Missing.MP3");
    uint64_t h2 = playlist_path_hash("0:\\jazz\\missing.mp3");
    uint64_t hcjk1 = playlist_path_hash("0:/\xE5\x8D\x8E\xE8\xAF\xAD/\xE5\xA4\x9C\xE6\x9B\xB2.mp3");
    uint64_t hcjk2 = playlist_path_hash("0:\\\xE5\x8D\x8E\xE8\xAF\xAD\\\xE5\xA4\x9C\xE6\x9B\xB2.MP3");
    uint32_t i;

    assert(h1 != 0ULL);
    assert(h1 == h2);
    assert(hcjk1 != 0ULL && hcjk1 == hcjk2 && hcjk1 != h1);
    assert(playlist_path_hash(NULL) == 0ULL);
    assert(playlist_path_hash("") == 0ULL);
    assert(playlist_path_hash("0:") != 0ULL);

    /* Known 64-bit FNV-1a check on "0:/pop/hit.mp3" */
    {
        const char *canon = "0:/pop/hit.mp3";
        uint64_t expected = UINT64_C(0xCBF29CE484222325);
        size_t k;
        for (k = 0; canon[k] != '\0'; ++k) {
            expected ^= (uint64_t)(unsigned char)canon[k];
            expected *= UINT64_C(0x100000001B3);
        }
        assert(playlist_path_hash("0:\\Pop\\HIT.MP3") == expected);
    }

    for (i = 0; i < library.count; ++i) {
        uint64_t h = playlist_path_hash(library_track_path(&library, i));
        assert(playlist_find_track_by_hash(&library, h) == (int32_t)i);
    }
    assert(playlist_find_track_by_hash(&library, h2) ==
           (int32_t)must_find_track("0:/Jazz/Missing.mp3"));
    assert(playlist_find_track_by_hash(&library, 0ULL) == -1);
    assert(playlist_find_track_by_hash(&library, UINT64_C(0xDEADBEEFCAFEBABE)) == -1);
    assert(playlist_find_track_by_hash(NULL, h1) == -1);
}

static void verify_scanned_catalog(void)
{
    uint16_t idx_blue = must_find_track("0:/Jazz/Blue.mp3");
    uint16_t idx_missing = must_find_track("0:/Jazz/Missing.mp3");
    uint16_t idx_solos = must_find_track("0:/Jazz/Fusion Live/solos.mp3");
    uint16_t idx_sub_track = must_find_track("0:/Jazz/Sub/track.mp3");
    uint16_t idx_hit = must_find_track("0:/Pop/hit.mp3");
    uint16_t idx_root_song = must_find_track("0:/root_song.mp3");
    uint16_t idx_cjk = must_find_track("0:/\xE5\x8D\x8E\xE8\xAF\xAD/\xE5\xA4\x9C\xE6\x9B\xB2.mp3");

    /* Sorted case-folded by full path:
     * [0] 0:/Jazz/setlist.m3u
     * [1] 0:/Lists/A汉...m3u8
     * [2] 0:/Lists/chill.m3u8
     * [3] 0:/z_root.M3U
     */
    assert(catalog.count == 4U);
    assert(open_dir_handles == 0U && open_file_handles == 0U);

    assert(strcmp(catalog.items[0].name, "setlist") == 0);
    assert(catalog.items[0].path_hash == playlist_path_hash("0:/Jazz/setlist.m3u"));
    assert(catalog.items[0].count == 3U);
    assert(catalog.entries[catalog.items[0].start + 0U] == idx_solos);
    assert(catalog.entries[catalog.items[0].start + 1U] == idx_sub_track);
    assert(catalog.entries[catalog.items[0].start + 2U] == idx_blue);

    assert(strlen(catalog.items[1].name) == 61U);
    assert(text_utf8_valid(catalog.items[1].name, strlen(catalog.items[1].name)));
    assert(strcmp(catalog.items[1].name, LONG_CJK_STEM_EXPECTED) == 0);
    assert(catalog.items[1].count == 1U);
    assert(catalog.entries[catalog.items[1].start] == idx_hit);

    assert(strcmp(catalog.items[2].name, "chill") == 0);
    assert(catalog.items[2].path_hash == playlist_path_hash("0:/Lists/chill.m3u8"));
    assert(catalog.items[2].count == 5U);
    assert(catalog.entries[catalog.items[2].start + 0U] == idx_missing);
    assert(catalog.entries[catalog.items[2].start + 1U] == idx_hit);
    assert(catalog.entries[catalog.items[2].start + 2U] == idx_hit);
    assert(catalog.entries[catalog.items[2].start + 3U] == idx_blue);
    assert(catalog.entries[catalog.items[2].start + 4U] == idx_cjk);

    assert(strcmp(catalog.items[3].name, "z_root") == 0);
    assert(catalog.items[3].path_hash == playlist_path_hash("0:/z_root.M3U"));
    assert(catalog.items[3].count == 2U);
    assert(catalog.entries[catalog.items[3].start + 0U] == idx_root_song);
    assert(catalog.entries[catalog.items[3].start + 1U] == idx_sub_track);

    assert(catalog.entry_count == 11U);
}

static void test_playlist_scan(void)
{
    uint32_t yields = 0U;
    size_t i;

    build_chill_m3u8();

    /* Normal 512 B reads */
    max_read_chunk = 0U;
    playlist_scan(&catalog, &library, "0:", count_yields, &yields);
    assert(yields > 0U && noted_fs_errors == 0U);
    verify_scanned_catalog();

    /* Tiny 7-byte fragmented reads splitting BOM, \r\n, CJK sequences, and >512B lines */
    max_read_chunk = 7U;
    playlist_scan(&catalog, &library, "0:", NULL, NULL);
    max_read_chunk = 0U;
    verify_scanned_catalog();

    /* Error handling on playlist file open/read */
    fail_playlist_open = true;
    noted_fs_errors = 0U;
    playlist_scan(&catalog, &library, "0:", NULL, NULL);
    assert(open_dir_handles == 0U && open_file_handles == 0U && noted_fs_errors == 4U);
    fail_playlist_open = false;

    fail_playlist_read = true;
    noted_fs_errors = 0U;
    playlist_scan(&catalog, &library, "0:", NULL, NULL);
    assert(open_dir_handles == 0U && open_file_handles == 0U && noted_fs_errors == 4U);
    fail_playlist_read = false;
    noted_fs_errors = 0U;

    /* Mid-file f_read error rolls back partial entries from the unreadable playlist */
    fail_chill_after_offset = 1024U;
    noted_fs_errors = 0U;
    playlist_scan(&catalog, &library, "0:", NULL, NULL);
    fail_chill_after_offset = 0U;
    assert(open_dir_handles == 0U && open_file_handles == 0U && noted_fs_errors == 1U);
    assert(catalog.count == 4U);
    assert(catalog.items[0].count == 3U);
    assert(catalog.items[1].count == 1U);
    assert(strcmp(catalog.items[2].name, "chill") == 0);
    assert(catalog.items[2].count == 0U);
    assert(strcmp(catalog.items[3].name, "z_root") == 0);
    assert(catalog.items[3].start == catalog.items[2].start);
    assert(catalog.items[3].count == 2U);
    assert(catalog.entry_count == 6U);
    noted_fs_errors = 0U;

    /* Overlong playlist path overflowing pool skips with continue so shorter subsequent playlists fit */
    pool_overflow_playlists = true;
    {
        LibraryIndex small_lib;
        assert(library_scan(&small_lib, "0:", NULL, NULL) == LIBRARY_READY);
        assert(small_lib.count == 1U);
        playlist_scan(&catalog, &small_lib, "0:", NULL, NULL);
        assert(catalog.count == 12U);
        assert(strcmp(catalog.items[11].name, "z_short") == 0);
        assert(catalog.items[11].count == 1U);
        assert(catalog.entry_count == 12U);
        assert(open_dir_handles == 0U && open_file_handles == 0U);
    }
    pool_overflow_playlists = false;

    /* PLAYLIST_MAX_COUNT cap */
    many_playlists = true;
    {
        LibraryIndex small_lib;
        assert(library_scan(&small_lib, "0:", NULL, NULL) == LIBRARY_READY);
        assert(small_lib.count == 1U);
        playlist_scan(&catalog, &small_lib, "0:", NULL, NULL);
        assert(catalog.count == PLAYLIST_MAX_COUNT);
        assert(catalog.entry_count == PLAYLIST_MAX_COUNT);
        assert(open_dir_handles == 0U && open_file_handles == 0U);
    }
    many_playlists = false;

    /* PLAYLIST_MAX_ENTRIES cap */
    huge_entries_len = 0U;
    for (i = 0; i < PLAYLIST_MAX_ENTRIES + 20U; ++i) {
        memcpy(huge_entries_buf + huge_entries_len, "song.mp3\n", 9U);
        huge_entries_len += 9U;
    }
    many_entries = true;
    {
        LibraryIndex small_lib;
        assert(library_scan(&small_lib, "0:", NULL, NULL) == LIBRARY_READY);
        playlist_scan(&catalog, &small_lib, "0:", NULL, NULL);
        assert(catalog.count == 1U);
        assert(catalog.entry_count == PLAYLIST_MAX_ENTRIES);
        assert(catalog.items[0].count == PLAYLIST_MAX_ENTRIES);
        assert(open_dir_handles == 0U && open_file_handles == 0U);
    }
    many_entries = false;
}

static void test_folder_tree_and_parent(void)
{
    PlaylistFolderEntry folders[4];
    uint16_t direct[16];
    uint32_t total_folders = 99U;
    uint32_t direct_count = 99U;
    char parent[PLAYER_PATH_CAPACITY];

    /* Root "0:" */
    playlist_list_folder(&library, "0:", &total_folders, 0U, folders, 4U,
                         direct, &direct_count, 16U);
    assert(total_folders == 3U);
    assert(strcmp(folders[0].name, "Jazz") == 0);
    assert(strcmp(folders[0].path, "0:/Jazz") == 0);
    assert(folders[0].track_count == 5U);
    assert(strcmp(folders[1].name, "Pop") == 0);
    assert(strcmp(folders[1].path, "0:/Pop") == 0);
    assert(folders[1].track_count == 1U);
    assert(strcmp(folders[2].name, "\xE5\x8D\x8E\xE8\xAF\xAD") == 0);
    assert(strcmp(folders[2].path, "0:/\xE5\x8D\x8E\xE8\xAF\xAD") == 0);
    assert(folders[2].track_count == 1U);
    assert(direct_count == 2U);
    assert(direct[0] == must_find_track("0:/escape.mp3"));
    assert(direct[1] == must_find_track("0:/root_song.mp3"));

    /* Paged subfolder slicing on "0:" */
    memset(folders, 0, sizeof folders);
    playlist_list_folder(&library, "0:", &total_folders, 1U, folders, 1U,
                         NULL, &direct_count, 0U);
    assert(total_folders == 3U && direct_count == 2U);
    assert(strcmp(folders[0].name, "Pop") == 0);
    assert(folders[1].name[0] == '\0');

    memset(folders, 0, sizeof folders);
    playlist_list_folder(&library, "0:", &total_folders, 2U, folders, 2U,
                         NULL, NULL, 0U);
    assert(total_folders == 3U);
    assert(strcmp(folders[0].name, "\xE5\x8D\x8E\xE8\xAF\xAD") == 0);
    assert(folders[1].name[0] == '\0');

    /* "0:/Jazz" */
    playlist_list_folder(&library, "0:/Jazz", &total_folders, 0U, folders, 4U,
                         direct, &direct_count, 16U);
    assert(total_folders == 2U);
    assert(strcmp(folders[0].name, "Fusion Live") == 0);
    assert(strcmp(folders[0].path, "0:/Jazz/Fusion Live") == 0);
    assert(folders[0].track_count == 2U);
    assert(strcmp(folders[1].name, "Sub") == 0);
    assert(strcmp(folders[1].path, "0:/Jazz/Sub") == 0);
    assert(folders[1].track_count == 1U);
    assert(direct_count == 2U);
    assert(direct[0] == must_find_track("0:/Jazz/Blue.mp3"));
    assert(direct[1] == must_find_track("0:/Jazz/Missing.mp3"));

    /* "0:/Jazz/Fusion Live" */
    playlist_list_folder(&library, "0:/Jazz/Fusion Live", &total_folders, 0U, folders, 4U,
                         direct, &direct_count, 16U);
    assert(total_folders == 0U);
    assert(direct_count == 2U);
    assert(direct[0] == must_find_track("0:/Jazz/Fusion Live/improvisation.mp3"));
    assert(direct[1] == must_find_track("0:/Jazz/Fusion Live/solos.mp3"));

    /* Prefix boundary & hyphenated folder sorting ("Beta" before "Beta-2", no "Jazz-Club" leak) */
    {
        static LibraryIndex synthetic;
        memset(&synthetic, 0, sizeof synthetic);
        synthetic.status = LIBRARY_READY;
        assert(library_append_path(&synthetic, "0:/Jazz-Club/night.mp3"));
        assert(library_append_path(&synthetic, "0:/Jazz/Beta-2/song.mp3"));
        assert(library_append_path(&synthetic, "0:/Jazz/Beta/a.mp3"));
        assert(library_append_path(&synthetic, "0:/Jazz/Beta/b.mp3"));
        playlist_list_folder(&synthetic, "0:/Jazz", &total_folders, 0U, folders, 4U,
                             direct, &direct_count, 16U);
        assert(total_folders == 2U && direct_count == 0U);
        assert(strcmp(folders[0].name, "Beta") == 0 && folders[0].track_count == 2U);
        assert(strcmp(folders[1].name, "Beta-2") == 0 && folders[1].track_count == 1U);
    }

    /* Format-filtered folder listing omits non-matching subfolders and reports filtered counts. */
    {
        static LibraryIndex mixed;
        memset(&mixed, 0, sizeof mixed);
        mixed.status = LIBRARY_READY;
        assert(library_append_path(&mixed, "0:/Lossless/a.flac"));
        assert(library_append_path(&mixed, "0:/Lossless/sub/b.flac"));
        assert(library_append_path(&mixed, "0:/Lossless/c.mp3"));
        assert(library_append_path(&mixed, "0:/Mp3Only/x.mp3"));
        assert(library_append_path(&mixed, "0:/Apple/y.m4a"));
        assert(library_append_path(&mixed, "0:/root.flac"));
        assert(library_append_path(&mixed, "0:/root.mp3"));

        playlist_list_folder_filtered(&mixed, "0:", AUDIO_FORMAT_FLAC,
                                      &total_folders, 0U, folders, 4U,
                                      direct, &direct_count, 16U);
        assert(total_folders == 1U);
        assert(strcmp(folders[0].name, "Lossless") == 0 && folders[0].track_count == 2U);
        assert(direct_count == 1U && direct[0] == 5U);

        playlist_list_folder_filtered(&mixed, "0:/Mp3Only", AUDIO_FORMAT_FLAC,
                                      &total_folders, 0U, folders, 4U,
                                      direct, &direct_count, 16U);
        assert(total_folders == 0U && direct_count == 0U);

        playlist_list_folder_filtered(&mixed, "0:", AUDIO_FORMAT_M4A,
                                      &total_folders, 0U, folders, 4U,
                                      direct, &direct_count, 16U);
        assert(total_folders == 1U);
        assert(strcmp(folders[0].name, "Apple") == 0 && folders[0].track_count == 1U);
        assert(direct_count == 0U);

        playlist_list_folder_filtered(&mixed, "0:", AUDIO_FORMAT_UNKNOWN,
                                      &total_folders, 0U, folders, 4U,
                                      direct, &direct_count, 16U);
        assert(total_folders == 3U && direct_count == 2U);
    }

    /* playlist_parent_folder() including out-of-place, root boundary, and in-place */
    assert(!playlist_parent_folder("0:", parent, sizeof parent));
    assert(!playlist_parent_folder("0:/", parent, sizeof parent));
    assert(!playlist_parent_folder(NULL, parent, sizeof parent));
    assert(!playlist_parent_folder("0:/Jazz", NULL, sizeof parent));
    assert(!playlist_parent_folder("0:/Jazz/Fusion", parent, 7U));

    assert(playlist_parent_folder("0:/Jazz/Fusion", parent, sizeof parent));
    assert(strcmp(parent, "0:/Jazz") == 0);
    assert(playlist_parent_folder(parent, parent, sizeof parent));
    assert(strcmp(parent, "0:") == 0);
    assert(!playlist_parent_folder(parent, parent, sizeof parent));
    assert(strcmp(parent, "0:") == 0);
}

int main(void)
{
    assert(library_scan(&library, "0:", NULL, NULL) == LIBRARY_READY);
    assert(library.count == 9U && open_dir_handles == 0U && noted_fs_errors == 0U);

    test_hashing_and_lookup();
    test_playlist_scan();
    test_folder_tree_and_parent();

    puts("PASS: playlist FNV-1a path hashing, .m3u/.m3u8 scan, and zero-I/O folder model");
    return 0;
}
