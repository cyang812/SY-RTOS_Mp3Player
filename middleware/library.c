#include "library.h"
#include <stdbool.h>
#include <string.h>
#include "filesystem_path.h"
#include "track_reader.h"

static DIR directories[LIBRARY_MAX_DEPTH];
static size_t prefixes[LIBRARY_MAX_DEPTH];
static TCHAR native_path[PLAYER_PATH_CAPACITY];
static FILINFO entry;
static char name[PLAYER_PATH_CAPACITY];
static char path[PLAYER_PATH_CAPACITY];
static char sort_path[PLAYER_PATH_CAPACITY];
static uint16_t order[LIBRARY_MAX_TRACKS];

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

static bool is_mp3(const char *filename)
{
    size_t length = strlen(filename);
    return length >= 4 && filename[length - 4] == '.' &&
           fold((unsigned char)filename[length - 3]) == 'm' &&
           fold((unsigned char)filename[length - 2]) == 'p' &&
           filename[length - 1] == '3';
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
        } else if (is_mp3(name)) {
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
