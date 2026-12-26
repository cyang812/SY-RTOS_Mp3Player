#include "text_encoding.h"
#include <string.h>

static bool next_utf8(const char *source, size_t bytes, size_t *position, uint32_t *value)
{
    uint32_t code;
    uint32_t minimum;
    unsigned int remaining;
    uint8_t first;
    if (*position >= bytes) {
        return false;
    }
    first = (uint8_t)source[(*position)++];
    if (first < 0x80U) {
        *value = first;
        return first != 0;
    }
    if (first >= 0xC2U && first <= 0xDFU) {
        code = first & 0x1FU;
        minimum = 0x80U;
        remaining = 1;
    } else if (first >= 0xE0U && first <= 0xEFU) {
        code = first & 0x0FU;
        minimum = 0x800U;
        remaining = 2;
    } else if (first >= 0xF0U && first <= 0xF4U) {
        code = first & 0x07U;
        minimum = 0x10000U;
        remaining = 3;
    } else {
        return false;
    }
    if (remaining > bytes - *position) {
        return false;
    }
    while (remaining-- != 0) {
        uint8_t continuation = (uint8_t)source[(*position)++];
        if ((continuation & 0xC0U) != 0x80U) {
            return false;
        }
        code = (code << 6) | (continuation & 0x3FU);
    }
    if (code < minimum || code > 0x10FFFFU || (code >= 0xD800U && code <= 0xDFFFU)) {
        return false;
    }
    *value = code;
    return true;
}

bool text_utf8_valid(const char *source, size_t bytes)
{
    size_t position = 0;
    uint32_t value;
    if (source == NULL) {
        return false;
    }
    while (position < bytes) {
        if (!next_utf8(source, bytes, &position, &value)) {
            return false;
        }
    }
    return true;
}

TextResult text_utf8_to_utf16(const char *source, uint16_t *destination, size_t capacity)
{
    size_t bytes;
    size_t position = 0;
    size_t needed = 1;
    size_t written = 0;
    uint32_t value;
    if (source == NULL || destination == NULL || capacity == 0) {
        return TEXT_INVALID_ARGUMENT;
    }
    destination[0] = 0;
    bytes = strlen(source);
    while (position < bytes) {
        if (!next_utf8(source, bytes, &position, &value)) {
            return TEXT_INVALID_ENCODING;
        }
        needed += value > 0xFFFFU ? 2U : 1U;
    }
    if (needed > capacity) {
        return TEXT_NO_SPACE;
    }
    position = 0;
    while (position < bytes) {
        (void)next_utf8(source, bytes, &position, &value);
        if (value > 0xFFFFU) {
            value -= 0x10000U;
            destination[written++] = (uint16_t)(0xD800U | (value >> 10));
            destination[written++] = (uint16_t)(0xDC00U | (value & 0x3FFU));
        } else {
            destination[written++] = (uint16_t)value;
        }
    }
    destination[written] = 0;
    return TEXT_OK;
}

static bool next_utf16(const uint16_t *source, size_t *position, uint32_t *value)
{
    uint32_t first = source[(*position)++];
    if (first >= 0xD800U && first <= 0xDBFFU) {
        uint32_t second = source[(*position)++];
        if (second < 0xDC00U || second > 0xDFFFU) {
            return false;
        }
        *value = 0x10000U + ((first - 0xD800U) << 10) + second - 0xDC00U;
    } else {
        if (first >= 0xDC00U && first <= 0xDFFFU) {
            return false;
        }
        *value = first;
    }
    return true;
}

TextResult text_utf16_to_utf8(const uint16_t *source, char *destination, size_t capacity)
{
    size_t position = 0;
    size_t needed = 1;
    size_t written = 0;
    uint32_t value;
    if (source == NULL || destination == NULL || capacity == 0) {
        return TEXT_INVALID_ARGUMENT;
    }
    destination[0] = '\0';
    while (source[position] != 0) {
        if (!next_utf16(source, &position, &value)) {
            return TEXT_INVALID_ENCODING;
        }
        needed += value < 0x80U ? 1U : value < 0x800U ? 2U : value < 0x10000U ? 3U : 4U;
    }
    if (needed > capacity) {
        return TEXT_NO_SPACE;
    }
    position = 0;
    while (source[position] != 0) {
        (void)next_utf16(source, &position, &value);
        if (value < 0x80U) {
            destination[written++] = (char)value;
        } else if (value < 0x800U) {
            destination[written++] = (char)(0xC0U | (value >> 6));
            destination[written++] = (char)(0x80U | (value & 0x3FU));
        } else if (value < 0x10000U) {
            destination[written++] = (char)(0xE0U | (value >> 12));
            destination[written++] = (char)(0x80U | ((value >> 6) & 0x3FU));
            destination[written++] = (char)(0x80U | (value & 0x3FU));
        } else {
            destination[written++] = (char)(0xF0U | (value >> 18));
            destination[written++] = (char)(0x80U | ((value >> 12) & 0x3FU));
            destination[written++] = (char)(0x80U | ((value >> 6) & 0x3FU));
            destination[written++] = (char)(0x80U | (value & 0x3FU));
        }
    }
    destination[written] = '\0';
    return TEXT_OK;
}
