#ifndef TEXT_ENCODING_H
#define TEXT_ENCODING_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    TEXT_OK,
    TEXT_INVALID_ENCODING,
    TEXT_NO_SPACE,
    TEXT_INVALID_ARGUMENT
} TextResult;

TextResult text_utf8_to_utf16(const char *source, uint16_t *destination, size_t capacity);
TextResult text_utf16_to_utf8(const uint16_t *source, char *destination, size_t capacity);
bool text_utf8_valid(const char *source, size_t bytes);

#endif
