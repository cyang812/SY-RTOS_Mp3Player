#include "mp3_stream.h"
#include <stdbool.h>
#include <limits.h>
#include <string.h>
#include "mp3dec.h"
#include "player_config.h"

static HMP3Decoder decoder;
static uint32_t active_rate;
static uint32_t consecutive_junk;
static uint32_t total_skipped;
static uint32_t decoded_frames;
static bool trailing_tag_seen;
static int last_error;

static Mp3Result failure(Mp3Result result, int detail)
{
    last_error = detail;
    return result;
}

static bool discard_junk(uint8_t **input, size_t *left, size_t count)
{
    uint32_t budget = PLAYER_RESYNC_LIMIT - consecutive_junk;
    size_t take = count > budget ? budget : count;
    *input += take;
    *left -= take;
    consecutive_junk += (uint32_t)take;
    total_skipped += (uint32_t)take;
    return take == count;
}

Mp3Result mp3_init(void)
{
    if (decoder != NULL) {
        return MP3_OK;
    }
    decoder = MP3InitDecoder();
    if (decoder == NULL) {
        return failure(MP3_NO_MEMORY, ERR_MP3_OUT_OF_MEMORY);
    }
    active_rate = 0;
    consecutive_junk = 0;
    total_skipped = 0;
    decoded_frames = 0;
    trailing_tag_seen = false;
    last_error = 0;
    return MP3_OK;
}

Mp3Result mp3_reset(void)
{
    if (decoder != NULL) {
        MP3FreeDecoder(decoder);
        decoder = NULL;
    }
    return mp3_init();
}

Mp3Result mp3_decode(uint8_t **input, size_t *bytes_left, int16_t *pcm,
                     size_t capacity, Mp3PcmInfo *info)
{
    MP3FrameInfo frame;
    uint8_t *current;
    size_t frame_size;
    size_t consumed;
    int remaining;
    int result;
    int sync;
    int index;

    if (input == NULL || bytes_left == NULL || pcm == NULL || info == NULL ||
        decoder == NULL || capacity < 2304U ||
        (*input == NULL && *bytes_left != 0) || *bytes_left > INT_MAX) {
        return failure(MP3_BAD_ARGUMENT, -10000);
    }
    memset(info, 0, sizeof *info);
    last_error = 0;
    if (*bytes_left < 4) {
        return failure(MP3_NEED_INPUT, ERR_MP3_INDATA_UNDERFLOW);
    }
    if (decoded_frames != 0 && !trailing_tag_seen &&
        memcmp(*input, "TAG", 3) == 0) {
        if (*bytes_left < 128) {
            return failure(MP3_NEED_INPUT, ERR_MP3_INDATA_UNDERFLOW);
        }
        *input += 128;
        *bytes_left -= 128;
        trailing_tag_seen = true;
        return MP3_FRAME_SKIPPED;
    }
    sync = MP3FindSyncWord(*input, (int)*bytes_left);
    if (sync < 0) {
        if (!discard_junk(input, bytes_left, *bytes_left - 3U)) {
            return failure(MP3_CORRUPT, -10002);
        }
        return MP3_FRAME_SKIPPED;
    }
    if (!discard_junk(input, bytes_left, (size_t)sync)) {
        return failure(MP3_CORRUPT, -10002);
    }
    if (*bytes_left < 4) {
        return failure(MP3_NEED_INPUT, ERR_MP3_INDATA_UNDERFLOW);
    }
    current = *input;
    if (((current[1] >> 3) & 3U) != 3U ||
        ((current[1] >> 1) & 3U) != 1U || (current[2] >> 4) == 0U) {
        return failure(MP3_UNSUPPORTED, -10001);
    }
    if ((current[1] & 1U) == 0 && *bytes_left < 6) {
        return failure(MP3_NEED_INPUT, ERR_MP3_INDATA_UNDERFLOW);
    }
    result = MP3GetNextFrameInfo(decoder, &frame, current);
    if (result != ERR_MP3_NONE) {
        if (!discard_junk(input, bytes_left, 1)) {
            return failure(MP3_CORRUPT, -10002);
        }
        return failure(MP3_FRAME_SKIPPED, result);
    }
    if (frame.version != MPEG1 || frame.layer != 3 ||
        (frame.samprate != 44100 && frame.samprate != 48000) ||
        frame.bitrate <= 0 ||
        (active_rate != 0 && active_rate != (uint32_t)frame.samprate)) {
        return failure(MP3_UNSUPPORTED, -10001);
    }
    frame_size = 144U * (uint32_t)frame.bitrate / (uint32_t)frame.samprate +
                 ((current[2] >> 1) & 1U);
    if (*bytes_left < frame_size) {
        return failure(MP3_NEED_INPUT, ERR_MP3_INDATA_UNDERFLOW);
    }
    remaining = (int)frame_size;
    result = MP3Decode(decoder, &current, &remaining, pcm, 0);
    if (remaining < 0 || (size_t)remaining > frame_size) {
        return failure(MP3_CORRUPT, -10003);
    }
    consumed = frame_size - (size_t)remaining;
    if (current != *input + consumed) {
        return failure(MP3_CORRUPT, -10003);
    }
    *input = current;
    *bytes_left -= consumed;
    last_error = result;
    if (result == ERR_MP3_MAINDATA_UNDERFLOW && consumed != 0) {
        total_skipped += (uint32_t)consumed;
        return MP3_FRAME_SKIPPED;
    }
    if (result != ERR_MP3_NONE || consumed != frame_size) {
        return failure(MP3_CORRUPT, result != 0 ? result : -10003);
    }
    MP3GetLastFrameInfo(decoder, &frame);
    if ((frame.nChans != 1 && frame.nChans != 2) ||
        frame.outputSamps != 1152 * frame.nChans || frame.bitsPerSample != 16) {
        return failure(MP3_CORRUPT, -10003);
    }
    if (frame.nChans == 1) {
        for (index = 1152; index > 0; --index) {
            pcm[(index - 1) * 2 + 1] = pcm[index - 1];
            pcm[(index - 1) * 2] = pcm[index - 1];
        }
    }
    active_rate = (uint32_t)frame.samprate;
    info->sample_rate = active_rate;
    info->frames = 1152;
    info->input_channels = (uint8_t)frame.nChans;
    info->bitrate = (uint32_t)frame.bitrate;
    consecutive_junk = 0;
    decoded_frames++;
    return MP3_FRAME_READY;
}

int mp3_last_error(void)
{
    return last_error;
}

uint32_t mp3_skipped_bytes(void)
{
    return total_skipped;
}
