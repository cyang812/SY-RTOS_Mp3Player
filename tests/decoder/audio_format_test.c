#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "audio_format.h"

int main(void)
{
    assert(audio_format_from_path("demo.mp3") == AUDIO_FORMAT_MP3);
    assert(audio_format_from_path("0:/Album/SONG.MP3") == AUDIO_FORMAT_MP3);
    assert(audio_format_from_path("0:/Album/track.wav") == AUDIO_FORMAT_WAV);
    assert(audio_format_from_path("0:/Album/TRACK.WaV") == AUDIO_FORMAT_WAV);
    assert(audio_format_from_path("0:/Album/track.aif") == AUDIO_FORMAT_AIFF);
    assert(audio_format_from_path("0:/Album/track.AIFF") == AUDIO_FORMAT_AIFF);
    assert(audio_format_from_path("0:/Album/\xE9\x9F\xB3\xE4\xB9\x90.flac") == AUDIO_FORMAT_FLAC);
    assert(audio_format_from_path("0:/Album/LOSS.FLAC") == AUDIO_FORMAT_FLAC);
    assert(audio_format_from_path("0:/Album/apple.m4a") == AUDIO_FORMAT_M4A);
    assert(audio_format_from_path("0:/Album/APPLE.M4A") == AUDIO_FORMAT_M4A);
    assert(audio_format_from_path("0:/Album/monkey.ape") == AUDIO_FORMAT_APE);
    assert(audio_format_from_path("0:/Album/MONKEY.APE") == AUDIO_FORMAT_APE);

    assert(audio_format_from_path("0:/dir.wav/noext") == AUDIO_FORMAT_UNKNOWN);
    assert(audio_format_from_path("0:/dir.mp3/readme.txt") == AUDIO_FORMAT_UNKNOWN);
    assert(audio_format_from_path("0:/Album/track.lrc") == AUDIO_FORMAT_UNKNOWN);
    assert(audio_format_from_path("0:/Album/track.ogg") == AUDIO_FORMAT_UNKNOWN);
    assert(audio_format_from_path("0:/Album/track.mp3.bak") == AUDIO_FORMAT_UNKNOWN);
    assert(audio_format_from_path("") == AUDIO_FORMAT_UNKNOWN);
    assert(audio_format_from_path(NULL) == AUDIO_FORMAT_UNKNOWN);

    assert(audio_format_supported_path("song.mp3"));
    assert(audio_format_supported_path("song.wav"));
    assert(audio_format_supported_path("song.aif"));
    assert(audio_format_supported_path("song.aiff"));
    assert(audio_format_supported_path("song.flac"));
    assert(audio_format_supported_path("song.m4a"));
    assert(audio_format_supported_path("song.ape"));
    assert(!audio_format_supported_path("song.txt"));
    assert(!audio_format_supported_path(NULL));

    assert(strcmp(audio_format_name(AUDIO_FORMAT_MP3), "MP3") == 0);
    assert(strcmp(audio_format_name(AUDIO_FORMAT_WAV), "WAV") == 0);
    assert(strcmp(audio_format_name(AUDIO_FORMAT_AIFF), "AIFF") == 0);
    assert(strcmp(audio_format_name(AUDIO_FORMAT_FLAC), "FLAC") == 0);
    assert(strcmp(audio_format_name(AUDIO_FORMAT_M4A), "M4A") == 0);
    assert(strcmp(audio_format_name(AUDIO_FORMAT_APE), "APE") == 0);
    assert(strcmp(audio_format_name(AUDIO_FORMAT_UNKNOWN), "UNKNOWN") == 0);

    puts("PASS: audio_format path detection and names");
    return 0;
}
