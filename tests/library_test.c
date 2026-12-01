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
static bool fail_read;
static bool many_files;
static bool empty;

TrackReadResult track_mount(void)
{
    return TRACK_OK;
}

uint32_t track_last_error(void)
{
    return 0;
}

FRESULT f_opendir(DIR *directory, const TCHAR *path)
{
    DWORD id = 0;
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
        L"z.MP3", L"ignore.txt", L"Album", L"same.mp3",
        L"wave.wav", L"lossless.FLAC", L"studio.aiff"
    };
    static const TCHAR * const album[] = {L"nested", L"same.mp3", L"\x97F3\x4E50.mp3"};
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
    } else if (directory->obj.sclust == 0 && row < 7) {
        assert(wcscpy_s(info->fname, _countof(info->fname), root[row]) == 0);
        info->fattrib = row == 2 ? AM_DIR : 0;
    } else if (directory->obj.sclust == 1 && row < 3) {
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
    return FR_OK;
}

int main(void)
{
    assert(library_scan(&library, "0:", NULL, NULL) == LIBRARY_READY);
    assert(library.count == 8 && handles == 0);
    assert(strcmp(library.paths[0], "0:/Album/nested/a.mp3") == 0);
    assert(strcmp(library.paths[1], "0:/Album/same.mp3") == 0);
    assert(strcmp(library.paths[2], "0:/Album/\xE9\x9F\xB3\xE4\xB9\x90.mp3") == 0);
    assert(strcmp(library.paths[3], "0:/lossless.FLAC") == 0);
    assert(strcmp(library.paths[4], "0:/same.mp3") == 0);
    assert(strcmp(library.paths[5], "0:/studio.aiff") == 0);
    assert(strcmp(library.paths[6], "0:/wave.wav") == 0);
    assert(strcmp(library.paths[7], "0:/z.MP3") == 0);

    fail_read = true;
    assert(library_scan(&library, "0:", NULL, NULL) == LIBRARY_ERROR);
    assert(library.error == FR_DISK_ERR && handles == 0);
    fail_read = false;
    many_files = true;
    assert(library_scan(&library, "0:", NULL, NULL) == LIBRARY_LIMIT);
    assert(library.count == LIBRARY_MAX_TRACKS && handles == 0);
    many_files = false;
    empty = true;
    assert(library_scan(&library, "0:", NULL, NULL) == LIBRARY_EMPTY);
    assert(library.count == 0 && handles == 0);
    puts("PASS: recursive Unicode MP3 discovery, ordering, duplicate names, limits and cleanup");
    return 0;
}
