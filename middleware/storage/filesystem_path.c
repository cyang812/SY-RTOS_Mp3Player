#include "filesystem_path.h"
#include "player_config.h"

static uint16_t workspace[PLAYER_PATH_CAPACITY];

TextResult filesystem_path_encode(const char *source, TCHAR *destination, size_t capacity)
{
    size_t index;
    TextResult result;
    if (destination == NULL || capacity == 0 || capacity > PLAYER_PATH_CAPACITY) {
        return TEXT_INVALID_ARGUMENT;
    }
    result = text_utf8_to_utf16(source, workspace, capacity);
    if (result != TEXT_OK) {
        destination[0] = 0;
        return result;
    }
    for (index = 0; ; ++index) {
        destination[index] = (TCHAR)workspace[index];
        if (workspace[index] == 0) {
            break;
        }
    }
    return TEXT_OK;
}

TextResult filesystem_path_decode(const TCHAR *source, char *destination, size_t capacity)
{
    size_t index;
    if (source == NULL) {
        return TEXT_INVALID_ARGUMENT;
    }
    for (index = 0; index < PLAYER_PATH_CAPACITY; ++index) {
        workspace[index] = (uint16_t)source[index];
        if (workspace[index] == 0) {
            return text_utf16_to_utf8(workspace, destination, capacity);
        }
    }
    return TEXT_NO_SPACE;
}
