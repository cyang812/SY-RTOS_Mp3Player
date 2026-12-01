#include "lyrics.h"
#include <stdbool.h>
#include <string.h>
#include "text_encoding.h"

static bool number(const char *line, size_t end, size_t *position, uint32_t *value)
{
    size_t first = *position;
    *value = 0;
    while (*position < end && line[*position] >= '0' && line[*position] <= '9') {
        uint32_t digit = (uint32_t)(line[(*position)++] - '0');
        if (*value > (UINT32_MAX - digit) / 10U) {
            return false;
        }
        *value = *value * 10U + digit;
    }
    return *position != first;
}

static bool timestamp(const char *line, size_t end, size_t *position, uint32_t *milliseconds)
{
    uint32_t minutes;
    uint32_t seconds;
    uint32_t fraction = 0;
    unsigned int decimals = 0;
    uint64_t total;
    (*position)++;
    if (!number(line, end, position, &minutes) || *position >= end || line[(*position)++] != ':' ||
        !number(line, end, position, &seconds) || seconds >= 60U) {
        return false;
    }
    if (*position < end && line[*position] == '.') {
        (*position)++;
        while (*position < end && line[*position] >= '0' && line[*position] <= '9') {
            fraction = fraction * 10U + (uint32_t)(line[(*position)++] - '0');
            if (++decimals > 3) {
                return false;
            }
        }
        if (decimals == 0) {
            return false;
        }
    }
    if (*position >= end || line[(*position)++] != ']') {
        return false;
    }
    fraction *= decimals == 1 ? 100U : decimals == 2 ? 10U : 1U;
    total = (uint64_t)minutes * 60000U + (uint64_t)seconds * 1000U + (uint64_t)fraction;
    if (total > UINT32_MAX) {
        return false;
    }
    *milliseconds = (uint32_t)total;
    return true;
}

static bool offset_line(const char *line, size_t end, int32_t *offset)
{
    size_t position = 8;
    bool negative = false;
    uint32_t magnitude;
    if (position < end && (line[position] == '-' || line[position] == '+')) {
        negative = line[position++] == '-';
    }
    if (!number(line, end, &position, &magnitude) || position + 1U != end || line[position] != ']' ||
        magnitude > (negative ? UINT32_C(2147483648) : INT32_MAX)) {
        return false;
    }
    *offset = (int32_t)(negative ? -(int64_t)magnitude : (int64_t)magnitude);
    return true;
}

LyricsResult lyrics_parse(const char *source, size_t bytes, Lyrics *lyrics)
{
    size_t first = 0;
    size_t position;
    size_t written = 0;
    int32_t offset = 0;
    uint32_t row;
    if (source == NULL || lyrics == NULL) {
        return LYRICS_INVALID;
    }
    memset(lyrics, 0, sizeof *lyrics);
    if (bytes > LYRICS_MAX_BYTES) {
        return LYRICS_LIMIT;
    }
    if (!text_utf8_valid(source, bytes)) {
        return LYRICS_INVALID;
    }
    if (bytes >= 3 && memcmp(source, "\xEF\xBB\xBF", 3) == 0) {
        first = 3;
    }
    position = first;
    while (position < bytes) {
        size_t start = position;
        size_t end;
        while (position < bytes && source[position] != '\n') {
            position++;
        }
        end = position;
        if (end > start && source[end - 1U] == '\r') {
            end--;
        }
        if (end - start >= 8 && memcmp(source + start, "[offset:", 8) == 0 &&
            !offset_line(source + start, end - start, &offset)) {
            return LYRICS_INVALID;
        }
        if (position < bytes) {
            position++;
        }
    }
    position = first;
    while (position < bytes) {
        size_t start = position;
        size_t end;
        size_t cursor = 0;
        size_t length;
        uint32_t stamps[16];
        unsigned int count = 0;
        unsigned int index;
        while (position < bytes && source[position] != '\n') {
            position++;
        }
        end = position;
        if (end > start && source[end - 1U] == '\r') {
            end--;
        }
        if (position < bytes) {
            position++;
        }
        length = end - start;
        while (cursor + 1U < length && source[start + cursor] == '[' &&
               source[start + cursor + 1U] >= '0' && source[start + cursor + 1U] <= '9') {
            if (count == 16) {
                return LYRICS_LIMIT;
            }
            if (!timestamp(source + start, length, &cursor, &stamps[count++])) {
                return LYRICS_INVALID;
            }
        }
        if (count == 0) {
            continue;
        }
        length -= cursor;
        if (length > 1024U || length + 1U > sizeof lyrics->text - written ||
            count > LYRICS_MAX_LINES - lyrics->count) {
            return LYRICS_LIMIT;
        }
        memcpy(lyrics->text + written, source + start + cursor, length);
        lyrics->text[written + length] = '\0';
        for (index = 0; index < count; ++index) {
            int64_t adjusted = (int64_t)stamps[index] + offset;
            if (adjusted > UINT32_MAX) {
                return LYRICS_INVALID;
            }
            lyrics->lines[lyrics->count].milliseconds = adjusted < 0 ? 0U : (uint32_t)adjusted;
            lyrics->lines[lyrics->count++].offset = (uint32_t)written;
        }
        written += length + 1U;
    }
    for (row = 1; row < lyrics->count; ++row) {
        LyricLine line = lyrics->lines[row];
        uint32_t target = row;
        while (target != 0 && lyrics->lines[target - 1U].milliseconds > line.milliseconds) {
            lyrics->lines[target] = lyrics->lines[target - 1U];
            target--;
        }
        lyrics->lines[target] = line;
    }
    return lyrics->count == 0 ? LYRICS_EMPTY : LYRICS_OK;
}

int32_t lyrics_current_with_offset(const Lyrics *lyrics, uint64_t sample_frames,
                                   uint32_t sample_rate, int32_t offset_ms)
{
    uint32_t low = 0;
    uint32_t high;
    uint64_t milliseconds;
    if (lyrics == NULL || sample_rate == 0 || lyrics->count == 0) {
        return -1;
    }
    milliseconds = sample_frames / sample_rate * 1000U +
                   sample_frames % sample_rate * 1000U / sample_rate;
    if (offset_ms >= 0) {
        uint64_t delta = (uint64_t)(uint32_t)offset_ms;
        milliseconds = (UINT64_MAX - milliseconds < delta) ? UINT64_MAX : milliseconds + delta;
    } else {
        uint64_t delta = (uint64_t)(-(int64_t)offset_ms);
        if (milliseconds < delta) {
            return -1;
        }
        milliseconds -= delta;
    }
    high = lyrics->count;
    while (low < high) {
        uint32_t middle = low + (high - low) / 2U;
        if (lyrics->lines[middle].milliseconds <= milliseconds) {
            low = middle + 1U;
        } else {
            high = middle;
        }
    }
    return low == 0 ? -1 : (int32_t)(low - 1U);
}

int32_t lyrics_current(const Lyrics *lyrics, uint64_t sample_frames, uint32_t sample_rate)
{
    return lyrics_current_with_offset(lyrics, sample_frames, sample_rate, 0);
}

bool lyrics_line_time_ms(const Lyrics *lyrics, int32_t index,
                         int32_t offset_ms, uint32_t *time_ms)
{
    int64_t adjusted;
    if (lyrics == NULL || time_ms == NULL || index < 0 || (uint32_t)index >= lyrics->count) {
        return false;
    }
    adjusted = (int64_t)lyrics->lines[index].milliseconds - (int64_t)offset_ms;
    if (adjusted < 0) {
        adjusted = 0;
    } else if (adjusted > (int64_t)UINT32_MAX) {
        adjusted = (int64_t)UINT32_MAX;
    }
    *time_ms = (uint32_t)adjusted;
    return true;
}
