#ifndef AUDIO_FORMAT_H
#define AUDIO_FORMAT_H

#include <stdbool.h>

typedef enum {
    AUDIO_FORMAT_UNKNOWN = 0,
    AUDIO_FORMAT_MP3,
    AUDIO_FORMAT_WAV,
    AUDIO_FORMAT_AIFF,
    AUDIO_FORMAT_FLAC,
    AUDIO_FORMAT_M4A,
    AUDIO_FORMAT_APE,
    AUDIO_FORMAT_COUNT
} AudioFormat;

AudioFormat audio_format_from_path(const char *path);
bool audio_format_supported_path(const char *path);
const char *audio_format_name(AudioFormat format);

#endif
