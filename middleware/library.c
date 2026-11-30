#include "library.h"
#include "playlist.h"
#include <stdbool.h>
#include <string.h>
#include "filesystem_path.h"
#include "track_reader.h"

#define PLAYLIST_PATH_POOL_BYTES 8192U

static DIR directories[LIBRARY_MAX_DEPTH];
static size_t prefixes[LIBRARY_MAX_DEPTH];
static TCHAR native_path[PLAYER_PATH_CAPACITY];
static FILINFO entry;
static char name[PLAYER_PATH_CAPACITY];
static char path[PLAYER_PATH_CAPACITY];
static char sort_path[PLAYER_PATH_CAPACITY];
static uint16_t order[LIBRARY_MAX_TRACKS];
static char playlist_path_pool[PLAYLIST_PATH_POOL_BYTES];
static uint16_t playlist_path_offsets[PLAYLIST_MAX_COUNT];
static FIL playlist_file;
static char playlist_chunk[PLAYLIST_LINE_CAPACITY];
static PlaylistParser playlist_parser;

static unsigned char fold(unsigned char character)
{
    return character >= 'A' && character <= 'Z' ? (unsigned char)(character + 'a' - 'A') : character;
}

static int compare_paths(const char *left, const char *right)
{
    while (*left != '\0' && fold((unsigned char)*left) == fold((unsigned char)*right)) {
        left++;
        right++;
    }
    return (int)fold((unsigned char)*left) - (int)fold((unsigned char)*right);
}

static bool is_supported_audio(const char *filename)
{
    size_t length = strlen(filename);
    if (length < 4U || filename[length - 4U] != '.') {
        return false;
    }
    if (fold((unsigned char)filename[length - 3U]) == 'm' &&
        fold((unsigned char)filename[length - 2U]) == 'p' &&
        filename[length - 1U] == '3') {
        return true;
    }
    if (fold((unsigned char)filename[length - 3U]) == 'w' &&
        fold((unsigned char)filename[length - 2U]) == 'a' &&
        fold((unsigned char)filename[length - 1U]) == 'v') {
        return true;
    }
    return false;
}

LibraryStatus library_scan(LibraryIndex *index, const char *root,
                           void (*yield)(void *), void *context)
{
    unsigned int depth = 0;
    unsigned int opened = 0;
    FRESULT result;
    uint32_t row;
    if (index == NULL) {
        return LIBRARY_ERROR;
    }
    memset(index, 0, sizeof *index);
    index->status = LIBRARY_SCANNING;
    if (root == NULL || strlen(root) >= sizeof path ||
        filesystem_path_encode(root, native_path, PLAYER_PATH_CAPACITY) != TEXT_OK) {
        index->error = FR_INVALID_NAME;
        index->status = LIBRARY_ERROR;
        return index->status;
    }
    if (track_mount() != TRACK_OK) {
        index->error = track_last_error();
        index->status = LIBRARY_ERROR;
        return index->status;
    }
    memcpy(path, root, strlen(root) + 1U);
    prefixes[0] = strlen(path);
    result = f_opendir(&directories[0], native_path);
    if (result != FR_OK) {
        track_note_fs_error((uint32_t)result);
        index->error = (uint32_t)result;
        index->status = LIBRARY_ERROR;
        return index->status;
    }
    opened = 1;
    while (opened != 0) {
        size_t name_length;
        result = f_readdir(&directories[depth], &entry);
        if (result != FR_OK) {
            track_note_fs_error((uint32_t)result);
            index->error = (uint32_t)result;
            index->status = LIBRARY_ERROR;
            break;
        }
        if (entry.fname[0] == 0) {
            result = f_closedir(&directories[depth]);
            opened--;
            if (result != FR_OK) {
                track_note_fs_error((uint32_t)result);
                index->error = (uint32_t)result;
                index->status = LIBRARY_ERROR;
                break;
            }
            if (opened == 0) {
                break;
            }
            depth--;
            path[prefixes[depth]] = '\0';
            continue;
        }
        if (filesystem_path_decode(entry.fname, name, sizeof name) != TEXT_OK) {
            index->error = FR_INVALID_NAME;
            index->status = LIBRARY_ERROR;
            break;
        }
        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
            continue;
        }
        name_length = strlen(name);
        path[prefixes[depth]] = '\0';
        if (name_length + 2U > sizeof path - prefixes[depth]) {
            index->error = FR_INVALID_NAME;
            index->status = LIBRARY_LIMIT;
            break;
        }
        path[prefixes[depth]] = '/';
        memcpy(path + prefixes[depth] + 1U, name, name_length + 1U);
        if ((entry.fattrib & AM_DIR) != 0) {
            if (opened == LIBRARY_MAX_DEPTH) {
                index->error = FR_NOT_ENOUGH_CORE;
                index->status = LIBRARY_LIMIT;
                break;
            }
            if (filesystem_path_encode(path, native_path, PLAYER_PATH_CAPACITY) != TEXT_OK) {
                index->error = FR_INVALID_NAME;
                index->status = LIBRARY_LIMIT;
                break;
            }
            result = f_opendir(&directories[depth + 1U], native_path);
            if (result != FR_OK) {
                track_note_fs_error((uint32_t)result);
                index->error = (uint32_t)result;
                index->status = LIBRARY_ERROR;
                break;
            }
            depth++;
            opened++;
            prefixes[depth] = strlen(path);
        } else if (is_supported_audio(name)) {
            if (index->count == LIBRARY_MAX_TRACKS) {
                index->error = FR_NOT_ENOUGH_CORE;
                index->status = LIBRARY_LIMIT;
                break;
            }
            memcpy(index->paths[index->count++], path, strlen(path) + 1U);
        }
        if (yield != NULL) {
            yield(context);
        }
    }
    while (opened != 0) {
        result = f_closedir(&directories[opened - 1U]);
        opened--;
        if (result != FR_OK) {
            track_note_fs_error((uint32_t)result);
            index->error = (uint32_t)result;
            index->status = LIBRARY_ERROR;
        }
    }
    if (index->count != 0) {
        order[0] = 0;
    }
    for (row = 1; row < index->count; ++row) {
        uint32_t position = row;
        uint16_t key_index = (uint16_t)row;
        while (position != 0 &&
               compare_paths(index->paths[order[position - 1U]], index->paths[key_index]) > 0) {
            order[position] = order[position - 1U];
            position--;
        }
        order[position] = key_index;
        if (yield != NULL) {
            yield(context);
        }
    }
    for (row = 0; row < index->count; ++row) {
        uint32_t current;
        if (order[row] == (uint16_t)row) {
            continue;
        }
        memcpy(sort_path, index->paths[row], sizeof sort_path);
        current = row;
        for (;;) {
            uint32_t source = order[current];
            order[current] = (uint16_t)current;
            if (source == row) {
                memcpy(index->paths[current], sort_path, sizeof sort_path);
                break;
            }
            memcpy(index->paths[current], index->paths[source], sizeof sort_path);
            current = source;
        }
    }
    if (index->status == LIBRARY_SCANNING) {
        index->status = index->count == 0 ? LIBRARY_EMPTY : LIBRARY_READY;
    }
    return index->status;
}

void playlist_scan(PlaylistCatalog *catalog, const LibraryIndex *library,
                   const char *root, void (*yield)(void *), void *context)
{
    unsigned int depth = 0U;
    unsigned int opened = 0U;
    uint32_t discovered = 0U;
    size_t pool_used = 0U;
    bool walk_error = false;
    FRESULT result;
    uint32_t row;

    if (catalog == NULL) {
        return;
    }
    memset(catalog, 0, sizeof *catalog);
    if (library == NULL || root == NULL || strlen(root) >= sizeof path ||
        filesystem_path_encode(root, native_path, PLAYER_PATH_CAPACITY) != TEXT_OK) {
        return;
    }
    if (track_mount() != TRACK_OK) {
        return;
    }

    memcpy(path, root, strlen(root) + 1U);
    prefixes[0] = strlen(path);
    result = f_opendir(&directories[0], native_path);
    if (result != FR_OK) {
        track_note_fs_error((uint32_t)result);
        return;
    }
    opened = 1U;

    while (opened != 0U) {
        size_t name_length;
        result = f_readdir(&directories[depth], &entry);
        if (result != FR_OK) {
            track_note_fs_error((uint32_t)result);
            walk_error = true;
            break;
        }
        if (entry.fname[0] == 0) {
            result = f_closedir(&directories[depth]);
            opened--;
            if (result != FR_OK) {
                track_note_fs_error((uint32_t)result);
                walk_error = true;
                break;
            }
            if (opened == 0U) {
                break;
            }
            depth--;
            path[prefixes[depth]] = '\0';
            continue;
        }
        if (filesystem_path_decode(entry.fname, name, sizeof name) != TEXT_OK) {
            continue;
        }
        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
            continue;
        }
        name_length = strlen(name);
        path[prefixes[depth]] = '\0';
        if (name_length + 2U > sizeof path - prefixes[depth]) {
            continue;
        }
        path[prefixes[depth]] = '/';
        memcpy(path + prefixes[depth] + 1U, name, name_length + 1U);
        if ((entry.fattrib & AM_DIR) != 0) {
            if (opened < LIBRARY_MAX_DEPTH &&
                filesystem_path_encode(path, native_path, PLAYER_PATH_CAPACITY) == TEXT_OK) {
                result = f_opendir(&directories[depth + 1U], native_path);
                if (result != FR_OK) {
                    track_note_fs_error((uint32_t)result);
                    walk_error = true;
                    break;
                }
                depth++;
                opened++;
                prefixes[depth] = strlen(path);
            }
        } else if (playlist_is_playlist_file(name)) {
            size_t path_bytes = strlen(path) + 1U;
            if (discovered == PLAYLIST_MAX_COUNT) {
                break;
            }
            if (path_bytes > PLAYLIST_PATH_POOL_BYTES - pool_used) {
                continue;
            }
            playlist_path_offsets[discovered++] = (uint16_t)pool_used;
            memcpy(playlist_path_pool + pool_used, path, path_bytes);
            pool_used += path_bytes;
        }
        if (yield != NULL) {
            yield(context);
        }
    }

    while (opened != 0U) {
        result = f_closedir(&directories[opened - 1U]);
        opened--;
        if (result != FR_OK) {
            track_note_fs_error((uint32_t)result);
            walk_error = true;
        }
    }

    if (walk_error || discovered == 0U) {
        return;
    }

    order[0] = 0U;
    for (row = 1U; row < discovered; ++row) {
        uint32_t position = row;
        uint16_t key_index = (uint16_t)row;
        const char *key_path = playlist_path_pool + playlist_path_offsets[key_index];
        while (position != 0U &&
               compare_paths(playlist_path_pool + playlist_path_offsets[order[position - 1U]],
                             key_path) > 0) {
            order[position] = order[position - 1U];
            position--;
        }
        order[position] = key_index;
        if (yield != NULL) {
            yield(context);
        }
    }

    catalog->count = discovered;
    for (row = 0U; row < discovered; ++row) {
        const char *pl_path = playlist_path_pool + playlist_path_offsets[order[row]];
        PlaylistInfo *info = &catalog->items[row];

        playlist_extract_name(pl_path, info->name, sizeof info->name);
        info->path_hash = playlist_path_hash(pl_path);
        info->start = (uint16_t)catalog->entry_count;
        info->count = 0U;

        if (!playlist_parent_folder(pl_path, path, sizeof path)) {
            continue;
        }
        if (filesystem_path_encode(pl_path, native_path, PLAYER_PATH_CAPACITY) != TEXT_OK) {
            continue;
        }
        result = f_open(&playlist_file, native_path, FA_READ);
        if (result != FR_OK) {
            track_note_fs_error((uint32_t)result);
            continue;
        }
        playlist_parser_init(&playlist_parser);
        for (;;) {
            UINT got = 0U;
            result = f_read(&playlist_file, playlist_chunk, sizeof playlist_chunk, &got);
            if (result != FR_OK) {
                track_note_fs_error((uint32_t)result);
                catalog->entry_count = info->start;
                info->count = 0U;
                break;
            }
            if (got == 0U) {
                playlist_parse_finish(&playlist_parser, catalog, row, library, path);
                break;
            }
            playlist_parse_chunk(&playlist_parser, catalog, row, library, path,
                                 playlist_chunk, (size_t)got);
            if (yield != NULL) {
                yield(context);
            }
        }
        result = f_close(&playlist_file);
        if (result != FR_OK) {
            track_note_fs_error((uint32_t)result);
        }
    }
}
