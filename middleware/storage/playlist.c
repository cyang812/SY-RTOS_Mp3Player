#include "playlist.h"
#include <string.h>
#include "text_encoding.h"

#define FNV1A_64_OFFSET UINT64_C(0xCBF29CE484222325)
#define FNV1A_64_PRIME  UINT64_C(0x100000001B3)

static unsigned char fold_ascii(unsigned char ch)
{
    return (ch >= 'A' && ch <= 'Z') ? (unsigned char)(ch + ('a' - 'A')) : ch;
}

static bool is_sep(char ch)
{
    return ch == '/' || ch == '\\';
}

static unsigned char norm_path_byte(unsigned char ch)
{
    if (ch == '\\') {
        return '/';
    }
    return fold_ascii(ch);
}

static int compare_folded(const char *left, const char *right)
{
    while (*left != '\0' && fold_ascii((unsigned char)*left) == fold_ascii((unsigned char)*right)) {
        left++;
        right++;
    }
    return (int)fold_ascii((unsigned char)*left) - (int)fold_ascii((unsigned char)*right);
}

static int compare_segment_folded(const char *left, size_t left_len,
                                  const char *right, size_t right_len)
{
    size_t i = 0U;
    while (i < left_len && i < right_len) {
        unsigned char fl = fold_ascii((unsigned char)left[i]);
        unsigned char fr = fold_ascii((unsigned char)right[i]);
        if (fl != fr) {
            return (int)fl - (int)fr;
        }
        i++;
    }
    if (left_len < right_len) {
        return -1;
    }
    if (left_len > right_len) {
        return 1;
    }
    return 0;
}

static void copy_utf8_truncated(char *dst, size_t capacity, const char *src, size_t src_len)
{
    size_t pos = 0U;
    size_t max_len;
    if (dst == NULL || capacity == 0U) {
        return;
    }
    if (src == NULL) {
        dst[0] = '\0';
        return;
    }
    max_len = capacity - 1U;
    if (src_len <= max_len && text_utf8_valid(src, src_len)) {
        if (src_len != 0U) {
            memcpy(dst, src, src_len);
        }
        dst[src_len] = '\0';
        return;
    }
    while (pos < src_len && pos < max_len) {
        unsigned char lead = (unsigned char)src[pos];
        size_t char_len = lead < 0x80U ? 1U :
                          (lead >= 0xC2U && lead <= 0xDFU) ? 2U :
                          (lead >= 0xE0U && lead <= 0xEFU) ? 3U :
                          (lead >= 0xF0U && lead <= 0xF4U) ? 4U : 0U;
        if (char_len == 0U || pos + char_len > src_len || pos + char_len > max_len ||
            !text_utf8_valid(src + pos, char_len)) {
            break;
        }
        pos += char_len;
    }
    if (pos != 0U) {
        memcpy(dst, src, pos);
    }
    dst[pos] = '\0';
}

uint64_t playlist_path_hash(const char *path)
{
    uint64_t hash = FNV1A_64_OFFSET;
    if (path == NULL || path[0] == '\0') {
        return 0ULL;
    }
    while (*path != '\0') {
        unsigned char ch = norm_path_byte((unsigned char)*path++);
        hash ^= (uint64_t)ch;
        hash *= FNV1A_64_PRIME;
    }
    return hash == 0ULL ? 1ULL : hash;
}

int32_t playlist_find_track_by_hash(const LibraryIndex *library, uint64_t path_hash)
{
    uint32_t limit;
    uint32_t i;
    if (library == NULL || path_hash == 0ULL) {
        return -1;
    }
    limit = library->count <= LIBRARY_MAX_TRACKS ? library->count : LIBRARY_MAX_TRACKS;
    for (i = 0U; i < limit; ++i) {
        const char *p = library_track_path(library, i);
        if (p != NULL && playlist_path_hash(p) == path_hash) {
            return (int32_t)i;
        }
    }
    return -1;
}

bool playlist_is_playlist_file(const char *filename)
{
    size_t length;
    if (filename == NULL) {
        return false;
    }
    length = strlen(filename);
    if (length >= 4U && filename[length - 4U] == '.' &&
        fold_ascii((unsigned char)filename[length - 3U]) == 'm' &&
        filename[length - 2U] == '3' &&
        fold_ascii((unsigned char)filename[length - 1U]) == 'u') {
        return true;
    }
    if (length >= 5U && filename[length - 5U] == '.' &&
        fold_ascii((unsigned char)filename[length - 4U]) == 'm' &&
        filename[length - 3U] == '3' &&
        fold_ascii((unsigned char)filename[length - 2U]) == 'u' &&
        filename[length - 1U] == '8') {
        return true;
    }
    return false;
}

void playlist_extract_name(const char *path, char *name, size_t capacity)
{
    const char *base;
    size_t len;
    size_t i;
    if (name == NULL || capacity == 0U) {
        return;
    }
    if (path == NULL) {
        name[0] = '\0';
        return;
    }
    base = path;
    for (i = 0U; path[i] != '\0'; ++i) {
        if (is_sep(path[i])) {
            base = path + i + 1U;
        }
    }
    len = strlen(base);
    if (len > 5U && base[len - 5U] == '.' &&
        fold_ascii((unsigned char)base[len - 4U]) == 'm' &&
        base[len - 3U] == '3' &&
        fold_ascii((unsigned char)base[len - 2U]) == 'u' &&
        base[len - 1U] == '8') {
        len -= 5U;
    } else if (len > 4U && base[len - 4U] == '.' &&
               fold_ascii((unsigned char)base[len - 3U]) == 'm' &&
               base[len - 2U] == '3' &&
               fold_ascii((unsigned char)base[len - 1U]) == 'u') {
        len -= 4U;
    }
    copy_utf8_truncated(name, capacity, base, len);
}

bool playlist_resolve_entry(const char *playlist_dir, const char *entry,
                            size_t entry_bytes, char *resolved, size_t capacity)
{
    size_t start = 0U;
    size_t end = entry_bytes;
    size_t dir_len;
    size_t out_len = 0U;
    size_t pos = 0U;
    size_t i;
    bool has_colon = false;

    if (playlist_dir == NULL || entry == NULL || resolved == NULL || capacity < 4U) {
        return false;
    }
    if (playlist_dir[0] == '\0' || playlist_dir[1] != ':' ||
        (playlist_dir[2] != '\0' && !is_sep(playlist_dir[2]))) {
        return false;
    }

    while (start < end && (entry[start] == ' ' || entry[start] == '\t')) {
        start++;
    }
    while (end > start && (entry[end - 1U] == ' ' || entry[end - 1U] == '\t')) {
        end--;
    }
    entry += start;
    entry_bytes = end - start;

    if (entry_bytes == 0U || entry[0] == '#' || is_sep(entry[entry_bytes - 1U]) ||
        !text_utf8_valid(entry, entry_bytes)) {
        return false;
    }

    for (i = 0U; i < entry_bytes; ++i) {
        if (entry[i] == ':') {
            has_colon = true;
            break;
        }
    }

    if (has_colon) {
        if (entry_bytes < 4U ||
            fold_ascii((unsigned char)entry[0]) != fold_ascii((unsigned char)playlist_dir[0]) ||
            entry[1] != ':' || !is_sep(entry[2])) {
            return false;
        }
        for (i = 3U; i < entry_bytes; ++i) {
            if (entry[i] == ':') {
                return false;
            }
        }
        resolved[0] = playlist_dir[0];
        resolved[1] = ':';
        resolved[2] = '\0';
        out_len = 2U;
        pos = 3U;
    } else if (is_sep(entry[0])) {
        if (entry_bytes >= 2U && is_sep(entry[1])) {
            return false;
        }
        resolved[0] = playlist_dir[0];
        resolved[1] = ':';
        resolved[2] = '\0';
        out_len = 2U;
        pos = 1U;
    } else {
        dir_len = strlen(playlist_dir);
        while (dir_len > 2U && is_sep(playlist_dir[dir_len - 1U])) {
            dir_len--;
        }
        if (dir_len + 1U > capacity) {
            return false;
        }
        for (i = 0U; i < dir_len; ++i) {
            resolved[i] = playlist_dir[i] == '\\' ? '/' : playlist_dir[i];
        }
        resolved[dir_len] = '\0';
        out_len = dir_len;
        pos = 0U;
    }

    while (pos < entry_bytes) {
        size_t seg_end = pos;
        size_t seg_len;
        while (seg_end < entry_bytes && !is_sep(entry[seg_end])) {
            seg_end++;
        }
        seg_len = seg_end - pos;
        if (seg_len == 0U) {
            pos = seg_end + 1U;
            continue;
        }
        if (seg_len == 1U && entry[pos] == '.') {
            if (seg_end == entry_bytes) {
                return false;
            }
        } else if (seg_len == 2U && entry[pos] == '.' && entry[pos + 1U] == '.') {
            size_t slash;
            if (seg_end == entry_bytes || out_len <= 2U) {
                return false;
            }
            slash = out_len;
            while (slash > 2U && resolved[slash - 1U] != '/') {
                slash--;
            }
            if (slash <= 2U) {
                return false;
            }
            out_len = slash - 1U;
            resolved[out_len] = '\0';
        } else {
            if (out_len + 1U + seg_len + 1U > capacity) {
                return false;
            }
            resolved[out_len++] = '/';
            memcpy(resolved + out_len, entry + pos, seg_len);
            out_len += seg_len;
            resolved[out_len] = '\0';
        }
        pos = seg_end < entry_bytes ? seg_end + 1U : entry_bytes;
    }

    return out_len > 2U;
}

static int32_t find_library_track(const LibraryIndex *library, const char *canonical_path)
{
    uint32_t count;
    uint32_t low = 0U;
    uint32_t high;
    if (library == NULL || canonical_path == NULL) {
        return -1;
    }
    count = library->count <= LIBRARY_MAX_TRACKS ? library->count : LIBRARY_MAX_TRACKS;
    high = count;
    while (low < high) {
        uint32_t mid = low + (high - low) / 2U;
        const char *mid_path = library_track_path(library, mid);
        if (mid_path == NULL || compare_folded(mid_path, canonical_path) < 0) {
            low = mid + 1U;
        } else {
            high = mid;
        }
    }
    {
        const char *low_path = library_track_path(library, low);
        if (low >= count || low_path == NULL || compare_folded(low_path, canonical_path) != 0) {
            return -1;
        }
    }
    for (high = low; high < count; ++high) {
        const char *cand = library_track_path(library, high);
        if (cand == NULL || compare_folded(cand, canonical_path) != 0) {
            break;
        }
        if (strcmp(cand, canonical_path) == 0) {
            return (int32_t)high;
        }
    }
    return (int32_t)low;
}

static void consume_line(PlaylistParser *parser, PlaylistCatalog *catalog,
                         uint32_t playlist_index, const LibraryIndex *library,
                         const char *playlist_dir)
{
    const char *raw = parser->line;
    size_t len = parser->length;
    bool was_first = parser->first_line;
    bool was_overflow = parser->overflow;

    parser->first_line = false;
    parser->overflow = false;
    parser->length = 0U;

    if (was_overflow || catalog == NULL || playlist_index >= PLAYLIST_MAX_COUNT) {
        return;
    }
    if (was_first && len >= 3U && memcmp(raw, "\xEF\xBB\xBF", 3U) == 0) {
        raw += 3U;
        len -= 3U;
    }
    if (!playlist_resolve_entry(playlist_dir, raw, len,
                                parser->resolved, sizeof parser->resolved)) {
        return;
    }
    {
        int32_t track = find_library_track(library, parser->resolved);
        if (track >= 0 && catalog->entry_count < PLAYLIST_MAX_ENTRIES) {
            catalog->entries[catalog->entry_count++] = (uint16_t)track;
            catalog->items[playlist_index].count++;
        }
    }
}

void playlist_parser_init(PlaylistParser *parser)
{
    if (parser == NULL) {
        return;
    }
    parser->length = 0U;
    parser->first_line = true;
    parser->overflow = false;
    parser->skip_lf = false;
}

void playlist_parse_chunk(PlaylistParser *parser, PlaylistCatalog *catalog,
                          uint32_t playlist_index, const LibraryIndex *library,
                          const char *playlist_dir, const char *chunk, size_t bytes)
{
    size_t i;
    if (parser == NULL || chunk == NULL) {
        return;
    }
    for (i = 0U; i < bytes; ++i) {
        char ch = chunk[i];
        if (parser->skip_lf) {
            parser->skip_lf = false;
            if (ch == '\n') {
                continue;
            }
        }
        if (ch == '\r') {
            consume_line(parser, catalog, playlist_index, library, playlist_dir);
            parser->skip_lf = true;
        } else if (ch == '\n') {
            consume_line(parser, catalog, playlist_index, library, playlist_dir);
        } else if (!parser->overflow) {
            if (parser->length < PLAYLIST_LINE_CAPACITY) {
                parser->line[parser->length++] = ch;
            } else {
                parser->overflow = true;
            }
        }
    }
}

void playlist_parse_finish(PlaylistParser *parser, PlaylistCatalog *catalog,
                           uint32_t playlist_index, const LibraryIndex *library,
                           const char *playlist_dir)
{
    if (parser == NULL) {
        return;
    }
    parser->skip_lf = false;
    if (parser->length > 0U || parser->overflow) {
        consume_line(parser, catalog, playlist_index, library, playlist_dir);
    }
}

static bool has_folder_prefix(const char *track_path, const char *folder, size_t folder_len)
{
    size_t i;
    for (i = 0U; i < folder_len; ++i) {
        if (track_path[i] == '\0' ||
            norm_path_byte((unsigned char)track_path[i]) != norm_path_byte((unsigned char)folder[i])) {
            return false;
        }
    }
    return is_sep(track_path[folder_len]);
}

static size_t segment_length(const char *rel)
{
    size_t len = 0U;
    while (rel[len] != '\0' && !is_sep(rel[len])) {
        len++;
    }
    return len;
}

/* Serialized under player.c's library_mutex on target; keeps 6 KiB off the UI stack. */
static uint16_t folder_sub_rep[LIBRARY_MAX_TRACKS];
static uint16_t folder_sub_counts[LIBRARY_MAX_TRACKS];
static uint16_t folder_direct_indices[LIBRARY_MAX_TRACKS];

void playlist_list_folder_filtered(const LibraryIndex *library, const char *folder,
                                   AudioFormat format_filter,
                                   uint32_t *total_subfolders, uint32_t subfolder_offset,
                                   PlaylistFolderEntry *subfolders, uint32_t subfolder_capacity,
                                   uint16_t *direct_tracks, uint32_t *direct_track_count,
                                   uint32_t direct_track_capacity)
{
    uint32_t unique_subs = 0U;
    uint32_t direct_total = 0U;
    uint32_t limit;
    size_t folder_len;
    uint32_t i;

    if (total_subfolders != NULL) {
        *total_subfolders = 0U;
    }
    if (direct_track_count != NULL) {
        *direct_track_count = 0U;
    }
    if (library == NULL || folder == NULL) {
        return;
    }

    folder_len = strlen(folder);
    while (folder_len > 0U && is_sep(folder[folder_len - 1U])) {
        folder_len--;
    }
    if (folder_len == 0U) {
        return;
    }

    limit = library->count <= LIBRARY_MAX_TRACKS ? library->count : LIBRARY_MAX_TRACKS;
    for (i = 0U; i < limit; ++i) {
        const char *p = library_track_path(library, i);
        const char *rel;
        size_t seg_len;

        if (p == NULL) {
            continue;
        }
        if (format_filter != AUDIO_FORMAT_UNKNOWN &&
            audio_format_from_path(p) != format_filter) {
            continue;
        }
        if (!has_folder_prefix(p, folder, folder_len)) {
            continue;
        }
        rel = p + folder_len + 1U;
        if (rel[0] == '\0') {
            continue;
        }
        seg_len = segment_length(rel);
        if (rel[seg_len] == '\0') {
            uint32_t pos = direct_total;
            while (pos > 0U) {
                const char *prev_path = library_track_path(library, folder_direct_indices[pos - 1U]);
                if (prev_path == NULL || compare_folded(prev_path + folder_len + 1U, rel) <= 0) {
                    break;
                }
                folder_direct_indices[pos] = folder_direct_indices[pos - 1U];
                pos--;
            }
            folder_direct_indices[pos] = (uint16_t)i;
            direct_total++;
        } else if (seg_len > 0U) {
            uint32_t low = 0U;
            uint32_t high = unique_subs;
            while (low < high) {
                uint32_t mid = low + (high - low) / 2U;
                const char *mid_path = library_track_path(library, folder_sub_rep[mid]);
                const char *mid_seg = mid_path + folder_len + 1U;
                size_t mid_len = segment_length(mid_seg);
                int cmp = compare_segment_folded(mid_seg, mid_len, rel, seg_len);
                if (cmp < 0) {
                    low = mid + 1U;
                } else {
                    high = mid;
                }
            }
            if (low < unique_subs) {
                const char *found_path = library_track_path(library, folder_sub_rep[low]);
                const char *found_seg = found_path + folder_len + 1U;
                size_t found_len = segment_length(found_seg);
                if (compare_segment_folded(found_seg, found_len, rel, seg_len) == 0) {
                    folder_sub_counts[low]++;
                    continue;
                }
            }
            if (unique_subs < LIBRARY_MAX_TRACKS) {
                uint32_t move = unique_subs;
                while (move > low) {
                    folder_sub_rep[move] = folder_sub_rep[move - 1U];
                    folder_sub_counts[move] = folder_sub_counts[move - 1U];
                    move--;
                }
                folder_sub_rep[low] = (uint16_t)i;
                folder_sub_counts[low] = 1U;
                unique_subs++;
            }
        }
    }

    if (total_subfolders != NULL) {
        *total_subfolders = unique_subs;
    }
    if (direct_track_count != NULL) {
        *direct_track_count = direct_total;
    }
    if (direct_tracks != NULL && direct_track_capacity > 0U) {
        uint32_t copy_tracks = direct_total < direct_track_capacity ? direct_total : direct_track_capacity;
        for (i = 0U; i < copy_tracks; ++i) {
            direct_tracks[i] = folder_direct_indices[i];
        }
    }
    if (subfolders != NULL && subfolder_capacity > 0U && subfolder_offset < unique_subs) {
        uint32_t avail = unique_subs - subfolder_offset;
        uint32_t copy_subs = avail < subfolder_capacity ? avail : subfolder_capacity;
        for (i = 0U; i < copy_subs; ++i) {
            const char *rep_path = library_track_path(library, folder_sub_rep[subfolder_offset + i]);
            const char *seg = rep_path + folder_len + 1U;
            size_t seg_len = segment_length(seg);
            size_t full_len = folder_len + 1U + seg_len;
            size_t k;

            copy_utf8_truncated(subfolders[i].name, sizeof subfolders[i].name, seg, seg_len);
            if (full_len >= sizeof subfolders[i].path) {
                full_len = sizeof subfolders[i].path - 1U;
            }
            for (k = 0U; k < full_len; ++k) {
                subfolders[i].path[k] = rep_path[k] == '\\' ? '/' : rep_path[k];
            }
            subfolders[i].path[full_len] = '\0';
            subfolders[i].track_count = folder_sub_counts[subfolder_offset + i];
        }
    }
}

void playlist_list_folder(const LibraryIndex *library, const char *folder,
                          uint32_t *total_subfolders, uint32_t subfolder_offset,
                          PlaylistFolderEntry *subfolders, uint32_t subfolder_capacity,
                          uint16_t *direct_tracks, uint32_t *direct_track_count,
                          uint32_t direct_track_capacity)
{
    playlist_list_folder_filtered(library, folder, AUDIO_FORMAT_UNKNOWN,
                                  total_subfolders, subfolder_offset,
                                  subfolders, subfolder_capacity,
                                  direct_tracks, direct_track_count,
                                  direct_track_capacity);
}

bool playlist_parent_folder(const char *folder, char *parent, size_t capacity)
{
    size_t len;
    size_t slash;
    size_t i;
    if (folder == NULL || parent == NULL || capacity == 0U) {
        return false;
    }
    len = strlen(folder);
    while (len > 0U && is_sep(folder[len - 1U])) {
        len--;
    }
    if (len <= 2U) {
        if (parent != folder) {
            parent[0] = '\0';
        }
        return false;
    }
    slash = len;
    while (slash > 0U && !is_sep(folder[slash - 1U])) {
        slash--;
    }
    if (folder[1] != ':' || slash < 3U) {
        if (parent != folder) {
            parent[0] = '\0';
        }
        return false;
    }
    slash--;
    if (slash + 1U > capacity) {
        if (parent != folder) {
            parent[0] = '\0';
        }
        return false;
    }
    for (i = 0U; i < slash; ++i) {
        parent[i] = folder[i] == '\\' ? '/' : folder[i];
    }
    parent[slash] = '\0';
    return true;
}
