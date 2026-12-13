#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>
#include "ff.h"
#include "library.h"
#include "track_reader.h"

static LibraryIndex library;
static unsigned int handles;
static bool fail_open;
static bool fail_read;
static bool fail_close;
static bool many_files;
static bool pool_overflow;
static bool reverse_max_tracks;
static bool case_ties;
static bool empty;
static uint32_t noted_fs_errors;
static uint32_t last_noted_fs_error;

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

FRESULT f_opendir(DIR *directory, const TCHAR *path)
{
    DWORD id = 0;
    if (fail_open) {
        return FR_DISK_ERR;
    }
    if (wcscmp(path, L"0:/Album") == 0) {
        id = 1;
    } else if (wcscmp(path, L"0:/Album/nested") == 0) {
        id = 2;
    } else {
        assert(wcscmp(path, L"0:") == 0);
    }
    memset(directory, 0, sizeof *directory);
    directory->obj.sclust = id;
    handles++;
    return FR_OK;
}

FRESULT f_readdir(DIR *directory, FILINFO *info)
{
    static const TCHAR * const root[] = {
        L"z.MP3", L"drum.WAV", L"lossless.flac", L"Album", L"same.mp3", L"skip.ogg",
        L"studio.AIFF", L"apple.m4a", L"monkey.APE"
    };
    static const TCHAR * const album[] = {L"nested", L"same.mp3", L"chime.wav", L"\x97F3\x4E50.mp3"};
    unsigned int row = (unsigned int)directory->dptr++;
    memset(info, 0, sizeof *info);
    if (fail_read && directory->obj.sclust == 1) {
        return FR_DISK_ERR;
    }
    if (empty) {
        return FR_OK;
    }
    if (many_files) {
        if (row < LIBRARY_MAX_TRACKS + 1) {
            assert(swprintf_s(info->fname, _countof(info->fname), L"track%u.mp3", row) > 0);
        }
    } else if (pool_overflow) {
        if (row < LIBRARY_MAX_TRACKS) {
            size_t k;
            /* 180 CJK characters (540 UTF-8 bytes each) exhaust 252 KiB pool well before 1024 tracks. */
            assert(swprintf_s(info->fname, _countof(info->fname), L"f_%04u_",
                              (unsigned int)(LIBRARY_MAX_TRACKS - 1U - row)) > 0);
            for (k = 0U; k < 180U; ++k) {
                info->fname[7U + k] = (TCHAR)0x97F3U;
            }
            assert(wcscpy_s(info->fname + 187U, _countof(info->fname) - 187U, L".flac") == 0);
        }
    } else if (reverse_max_tracks) {
        if (row < LIBRARY_MAX_TRACKS) {
            assert(swprintf_s(info->fname, _countof(info->fname), L"track_%04u.mp3",
                              (unsigned int)(LIBRARY_MAX_TRACKS - 1U - row)) > 0);
        }
    } else if (case_ties) {
        static const TCHAR * const ties[] = {
            L"c.mp3", L"Track.mp3", L"a.wav", L"track.MP3", L"b.WAV"
        };
        if (row < _countof(ties)) {
            assert(wcscpy_s(info->fname, _countof(info->fname), ties[row]) == 0);
        }
    } else if (directory->obj.sclust == 0 && row < _countof(root)) {
        assert(wcscpy_s(info->fname, _countof(info->fname), root[row]) == 0);
        info->fattrib = row == 3 ? AM_DIR : 0;
    } else if (directory->obj.sclust == 1 && row < _countof(album)) {
        assert(wcscpy_s(info->fname, _countof(info->fname), album[row]) == 0);
        info->fattrib = row == 0 ? AM_DIR : 0;
    } else if (directory->obj.sclust == 2 && row == 0) {
        assert(wcscpy_s(info->fname, _countof(info->fname), L"a.mp3") == 0);
    }
    return FR_OK;
}

FRESULT f_closedir(DIR *directory)
{
    (void)directory;
    assert(handles != 0);
    handles--;
    return fail_close ? FR_DISK_ERR : FR_OK;
}

FRESULT f_open(FIL *file, const TCHAR *path, BYTE mode)
{
    (void)file;
    (void)path;
    (void)mode;
    return FR_NO_FILE;
}

FRESULT f_read(FIL *file, void *destination, UINT requested, UINT *actual)
{
    (void)file;
    (void)destination;
    (void)requested;
    *actual = 0;
    return FR_OK;
}

FRESULT f_close(FIL *file)
{
    (void)file;
    return FR_OK;
}

int main(void)
{
    assert(LIBRARY_MAX_TRACKS == 1024U);
    assert(sizeof(LibraryIndex) <= 262208U);
    assert(library_track_path(NULL, 0U) == NULL);

    assert(library_scan(&library, "0:", NULL, NULL) == LIBRARY_READY);
    assert(library.count == 11 && handles == 0 && noted_fs_errors == 0);
    assert(strcmp(library_track_path(&library, 0U), "0:/Album/chime.wav") == 0);
    assert(strcmp(library_track_path(&library, 1U), "0:/Album/nested/a.mp3") == 0);
    assert(strcmp(library_track_path(&library, 2U), "0:/Album/same.mp3") == 0);
    assert(strcmp(library_track_path(&library, 3U), "0:/Album/\xE9\x9F\xB3\xE4\xB9\x90.mp3") == 0);
    assert(strcmp(library_track_path(&library, 4U), "0:/apple.m4a") == 0);
    assert(strcmp(library_track_path(&library, 5U), "0:/drum.WAV") == 0);
    assert(strcmp(library_track_path(&library, 6U), "0:/lossless.flac") == 0);
    assert(strcmp(library_track_path(&library, 7U), "0:/monkey.APE") == 0);
    assert(strcmp(library_track_path(&library, 8U), "0:/same.mp3") == 0);
    assert(strcmp(library_track_path(&library, 9U), "0:/studio.AIFF") == 0);
    assert(strcmp(library_track_path(&library, 10U), "0:/z.MP3") == 0);
    assert(library_track_path(&library, 11U) == NULL);

    fail_read = true;
    noted_fs_errors = 0;
    last_noted_fs_error = 0;
    assert(library_scan(&library, "0:", NULL, NULL) == LIBRARY_ERROR);
    assert(library.error == FR_DISK_ERR && handles == 0);
    assert(noted_fs_errors == 1U && last_noted_fs_error == FR_DISK_ERR);
    fail_read = false;

    fail_open = true;
    noted_fs_errors = 0;
    last_noted_fs_error = 0;
    assert(library_scan(&library, "0:", NULL, NULL) == LIBRARY_ERROR);
    assert(library.error == FR_DISK_ERR && handles == 0);
    assert(noted_fs_errors == 1U && last_noted_fs_error == FR_DISK_ERR);
    fail_open = false;

    fail_close = true;
    noted_fs_errors = 0;
    last_noted_fs_error = 0;
    assert(library_scan(&library, "0:", NULL, NULL) == LIBRARY_ERROR);
    assert(library.error == FR_DISK_ERR && handles == 0);
    assert(noted_fs_errors >= 1U && last_noted_fs_error == FR_DISK_ERR);
    fail_close = false;

    noted_fs_errors = 0;
    many_files = true;
    assert(library_scan(&library, "0:", NULL, NULL) == LIBRARY_LIMIT);
    assert(library.count == LIBRARY_MAX_TRACKS && library.error == FR_NOT_ENOUGH_CORE && handles == 0);
    many_files = false;

    /* Review Focus #1: packed path pool exhaustion before LIBRARY_MAX_TRACKS closes handles and stays sorted. */
    pool_overflow = true;
    {
        uint32_t index;
        assert(library_scan(&library, "0:", NULL, NULL) == LIBRARY_LIMIT);
        assert(library.error == FR_NOT_ENOUGH_CORE && handles == 0);
        assert(library.count > 0U && library.count < LIBRARY_MAX_TRACKS);
        assert(library.pool_used <= LIBRARY_PATH_POOL_BYTES);
        for (index = 0U; index < library.count; ++index) {
            const char *cur = library_track_path(&library, index);
            assert(cur != NULL);
            if (index > 0U) {
                assert(strcmp(library_track_path(&library, index - 1U), cur) < 0);
            }
        }
    }
    pool_overflow = false;

    reverse_max_tracks = true;
    {
        uint32_t yields = 0;
        uint32_t index;
        assert(library_scan(&library, "0:", count_yields, &yields) == LIBRARY_READY);
        assert(library.count == LIBRARY_MAX_TRACKS && handles == 0);
        assert(yields == 2U * LIBRARY_MAX_TRACKS - 1U);
        for (index = 0; index < LIBRARY_MAX_TRACKS; ++index) {
            char expected[32];
            assert(snprintf(expected, sizeof expected, "0:/track_%04u.mp3",
                            (unsigned int)index) > 0);
            assert(strcmp(library_track_path(&library, index), expected) == 0);
        }
    }
    reverse_max_tracks = false;
    case_ties = true;
    {
        uint32_t yields = 0;
        assert(library_scan(&library, "0:", count_yields, &yields) == LIBRARY_READY);
        assert(library.count == 5U && handles == 0 && yields == 9U);
        assert(strcmp(library_track_path(&library, 0U), "0:/a.wav") == 0);
        assert(strcmp(library_track_path(&library, 1U), "0:/b.WAV") == 0);
        assert(strcmp(library_track_path(&library, 2U), "0:/c.mp3") == 0);
        assert(strcmp(library_track_path(&library, 3U), "0:/Track.mp3") == 0);
        assert(strcmp(library_track_path(&library, 4U), "0:/track.MP3") == 0);
    }
    case_ties = false;
    empty = true;
    assert(library_scan(&library, "0:", NULL, NULL) == LIBRARY_EMPTY);
    assert(library.count == 0 && handles == 0);
    puts("PASS: recursive Unicode MP3 discovery, ordering, duplicate names, limits and cleanup");
    return 0;
}
