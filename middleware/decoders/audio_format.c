#include "audio_format.h"
#include <stddef.h>
#include <string.h>

static unsigned char fold_ascii(unsigned char character)
{
    return character >= 'A' && character <= 'Z' ?
           (unsigned char)(character + 'a' - 'A') : character;
}

static bool extension_equals(const char *extension, const char *target)
{
    while (*extension != '\0' && *target != '\0') {
        if (fold_ascii((unsigned char)*extension) != (unsigned char)*target) {
            return false;
        }
        extension++;
        target++;
    }
    return *extension == '\0' && *target == '\0';
}

AudioFormat audio_format_from_path(const char *path)
{
    const char *extension;
    const char *separator;
    const char *backslash;
    if (path == NULL) {
        return AUDIO_FORMAT_UNKNOWN;
    }
    extension = strrchr(path, '.');
    if (extension == NULL) {
        return AUDIO_FORMAT_UNKNOWN;
    }
    separator = strrchr(path, '/');
    backslash = strrchr(path, '\\');
    if (backslash != NULL && (separator == NULL || backslash > separator)) {
        separator = backslash;
    }
    if (separator != NULL && extension < separator) {
        return AUDIO_FORMAT_UNKNOWN;
    }
    if (extension_equals(extension, ".mp3")) {
        return AUDIO_FORMAT_MP3;
    }
    if (extension_equals(extension, ".wav")) {
        return AUDIO_FORMAT_WAV;
    }
    if (extension_equals(extension, ".aif") || extension_equals(extension, ".aiff")) {
        return AUDIO_FORMAT_AIFF;
    }
    if (extension_equals(extension, ".flac")) {
        return AUDIO_FORMAT_FLAC;
    }
    if (extension_equals(extension, ".m4a")) {
        return AUDIO_FORMAT_M4A;
    }
    if (extension_equals(extension, ".ape")) {
        return AUDIO_FORMAT_APE;
    }
    return AUDIO_FORMAT_UNKNOWN;
}

bool audio_format_supported_path(const char *path)
{
    return audio_format_from_path(path) != AUDIO_FORMAT_UNKNOWN;
}

const char *audio_format_name(AudioFormat format)
{
    switch (format) {
    case AUDIO_FORMAT_MP3:
        return "MP3";
    case AUDIO_FORMAT_WAV:
        return "WAV";
    case AUDIO_FORMAT_AIFF:
        return "AIFF";
    case AUDIO_FORMAT_FLAC:
        return "FLAC";
    case AUDIO_FORMAT_M4A:
        return "M4A";
    case AUDIO_FORMAT_APE:
        return "APE";
    default:
        return "UNKNOWN";
    }
}
