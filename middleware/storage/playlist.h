#ifndef PLAYLIST_H
#define PLAYLIST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "audio_format.h"
#include "library.h"

#define PLAYLIST_MAX_COUNT 32U
#define PLAYLIST_MAX_ENTRIES 1024U
#define PLAYLIST_NAME_CAPACITY 64U
#define PLAYLIST_LINE_CAPACITY 512U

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

typedef struct {
    char line[PLAYLIST_LINE_CAPACITY + 1U];
    char resolved[PLAYER_PATH_CAPACITY];
    size_t length;
    bool first_line;
    bool overflow;
    bool skip_lf;
} PlaylistParser;

uint64_t playlist_path_hash(const char *path);
int32_t playlist_find_track_by_hash(const LibraryIndex *library, uint64_t path_hash);
void playlist_scan(PlaylistCatalog *catalog, const LibraryIndex *library,
                   const char *root, void (*yield)(void *), void *context);
void playlist_list_folder_filtered(const LibraryIndex *library, const char *folder,
                                   AudioFormat format_filter,
                                   uint32_t *total_subfolders, uint32_t subfolder_offset,
                                   PlaylistFolderEntry *subfolders, uint32_t subfolder_capacity,
                                   uint16_t *direct_tracks, uint32_t *direct_track_count,
                                   uint32_t direct_track_capacity);
void playlist_list_folder(const LibraryIndex *library, const char *folder,
                          uint32_t *total_subfolders, uint32_t subfolder_offset,
                          PlaylistFolderEntry *subfolders, uint32_t subfolder_capacity,
                          uint16_t *direct_tracks, uint32_t *direct_track_count,
                          uint32_t direct_track_capacity);
bool playlist_parent_folder(const char *folder, char *parent, size_t capacity);

bool playlist_is_playlist_file(const char *filename);
void playlist_extract_name(const char *path, char *name, size_t capacity);
bool playlist_resolve_entry(const char *playlist_dir, const char *entry,
                            size_t entry_bytes, char *resolved, size_t capacity);
void playlist_parser_init(PlaylistParser *parser);
void playlist_parse_chunk(PlaylistParser *parser, PlaylistCatalog *catalog,
                          uint32_t playlist_index, const LibraryIndex *library,
                          const char *playlist_dir, const char *chunk, size_t bytes);
void playlist_parse_finish(PlaylistParser *parser, PlaylistCatalog *catalog,
                           uint32_t playlist_index, const LibraryIndex *library,
                           const char *playlist_dir);

#endif
