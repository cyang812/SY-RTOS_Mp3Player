#include "mp3_stream.h"
#include <stdbool.h>
#include <limits.h>
#include <string.h>
#include "mp3dec.h"
#include "player_config.h"

static HMP3Decoder decoder;
static uint32_t active_source_rate;
static uint32_t consecutive_junk;
static uint32_t total_skipped;
static uint32_t decoded_frames;
static bool trailing_tag_seen;
static bool has_prev;
static int16_t prev_left;
static int16_t prev_right;
static bool pending_half;
static Mp3PcmInfo pending_info;
static int16_t pending_src[288 * 2];
static int last_error;

static Mp3Result failure(Mp3Result result, int detail)
{
    last_error = detail;
    return result;
}

static bool resolve_mpeg_rate(int version, int samprate, uint32_t *out_rate,
                              uint8_t *upsample_factor, int *samples_per_ch)
{
    if (version == MPEG1) {
        if (samprate == 32000 || samprate == 44100 || samprate == 48000) {
            *out_rate = (uint32_t)samprate;
            *upsample_factor = 1U;
            *samples_per_ch = 1152;
            return true;
        }
        return false;
    }
    if (version == MPEG2) {
        if (samprate == 16000 || samprate == 22050 || samprate == 24000) {
            *out_rate = (uint32_t)samprate * 2U;
            *upsample_factor = 2U;
            *samples_per_ch = 576;
            return true;
        }
        return false;
    }
    if (version == MPEG25) {
        if (samprate == 8000 || samprate == 11025 || samprate == 12000) {
            *out_rate = (uint32_t)samprate * 4U;
            *upsample_factor = 4U;
            *samples_per_ch = 576;
            return true;
        }
        return false;
    }
    return false;
}

static void upsample_2x_576_inplace(int16_t *pcm)
{
    int16_t last_l = pcm[575 * 2];
    int16_t last_r = pcm[575 * 2 + 1];
    int i;

    for (i = 575; i >= 1; --i) {
        int32_t pl = pcm[(i - 1) * 2];
        int32_t pr = pcm[(i - 1) * 2 + 1];
        int32_t cl = pcm[i * 2];
        int32_t cr = pcm[i * 2 + 1];
        pcm[i * 4 + 0] = (int16_t)((pl + cl) >> 1);
        pcm[i * 4 + 1] = (int16_t)((pr + cr) >> 1);
        pcm[i * 4 + 2] = (int16_t)cl;
        pcm[i * 4 + 3] = (int16_t)cr;
    }
    {
        int32_t cl = pcm[0];
        int32_t cr = pcm[1];
        int32_t pl = has_prev ? (int32_t)prev_left : cl;
        int32_t pr = has_prev ? (int32_t)prev_right : cr;
        pcm[0] = (int16_t)((pl + cl) >> 1);
        pcm[1] = (int16_t)((pr + cr) >> 1);
        pcm[2] = (int16_t)cl;
        pcm[3] = (int16_t)cr;
    }
    prev_left = last_l;
    prev_right = last_r;
    has_prev = true;
}

static void upsample_4x_288_inplace(int16_t *pcm)
{
    int16_t last_l = pcm[287 * 2];
    int16_t last_r = pcm[287 * 2 + 1];
    int i;

    for (i = 287; i >= 1; --i) {
        int32_t pl = pcm[(i - 1) * 2];
        int32_t pr = pcm[(i - 1) * 2 + 1];
        int32_t cl = pcm[i * 2];
        int32_t cr = pcm[i * 2 + 1];
        pcm[i * 8 + 0] = (int16_t)((3 * pl + cl) >> 2);
        pcm[i * 8 + 1] = (int16_t)((3 * pr + cr) >> 2);
        pcm[i * 8 + 2] = (int16_t)((pl + cl) >> 1);
        pcm[i * 8 + 3] = (int16_t)((pr + cr) >> 1);
        pcm[i * 8 + 4] = (int16_t)((pl + 3 * cl) >> 2);
        pcm[i * 8 + 5] = (int16_t)((pr + 3 * cr) >> 2);
        pcm[i * 8 + 6] = (int16_t)cl;
        pcm[i * 8 + 7] = (int16_t)cr;
    }
    {
        int32_t cl = pcm[0];
        int32_t cr = pcm[1];
        int32_t pl = has_prev ? (int32_t)prev_left : cl;
        int32_t pr = has_prev ? (int32_t)prev_right : cr;
        pcm[0] = (int16_t)((3 * pl + cl) >> 2);
        pcm[1] = (int16_t)((3 * pr + cr) >> 2);
        pcm[2] = (int16_t)((pl + cl) >> 1);
        pcm[3] = (int16_t)((pr + cr) >> 1);
        pcm[4] = (int16_t)((pl + 3 * cl) >> 2);
        pcm[5] = (int16_t)((pr + 3 * cr) >> 2);
        pcm[6] = (int16_t)cl;
        pcm[7] = (int16_t)cr;
    }
    prev_left = last_l;
    prev_right = last_r;
    has_prev = true;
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
    active_source_rate = 0;
    consecutive_junk = 0;
    total_skipped = 0;
    decoded_frames = 0;
    trailing_tag_seen = false;
    has_prev = false;
    prev_left = 0;
    prev_right = 0;
    pending_half = false;
    memset(&pending_info, 0, sizeof pending_info);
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
    uint32_t out_rate = 0;
    uint8_t upsample_factor = 0;
    int expected_samps = 0;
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
    if (pending_half) {
        memcpy(pcm, pending_src, sizeof pending_src);
        upsample_4x_288_inplace(pcm);
        *info = pending_info;
        pending_half = false;
        decoded_frames++;
        return MP3_FRAME_READY;
    }
    if (*bytes_left < 4) {
        return failure(MP3_NEED_INPUT, ERR_MP3_INDATA_UNDERFLOW);
    }
    if (decoded_frames != 0 && trailing_tag_seen) {
        *input += *bytes_left;
        *bytes_left = 0;
        return MP3_FRAME_SKIPPED;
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
    if (decoded_frames != 0 && !trailing_tag_seen &&
        *bytes_left >= 8 && memcmp(*input, "APETAGEX", 8) == 0) {
        *input += *bytes_left;
        *bytes_left = 0;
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
    if (((current[1] >> 3) & 3U) == 1U ||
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
    if (frame.layer != 3 || frame.bitrate <= 0 ||
        !resolve_mpeg_rate(frame.version, frame.samprate,
                           &out_rate, &upsample_factor, &expected_samps) ||
        (active_source_rate != 0 && active_source_rate != (uint32_t)frame.samprate)) {
        return failure(MP3_UNSUPPORTED, -10001);
    }
    frame_size = ((frame.version == MPEG1 ? 144U : 72U) *
                  (uint32_t)frame.bitrate) / (uint32_t)frame.samprate +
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
    if (!resolve_mpeg_rate(frame.version, frame.samprate,
                           &out_rate, &upsample_factor, &expected_samps) ||
        (frame.nChans != 1 && frame.nChans != 2) ||
        frame.outputSamps != expected_samps * frame.nChans ||
        frame.bitsPerSample != 16) {
        return failure(MP3_CORRUPT, -10003);
    }
    if (frame.nChans == 1) {
        for (index = expected_samps; index > 0; --index) {
            int16_t s = pcm[index - 1];
            pcm[(index - 1) * 2 + 1] = s;
            pcm[(index - 1) * 2] = s;
        }
    }
    active_source_rate = (uint32_t)frame.samprate;
    info->sample_rate = out_rate;
    info->source_sample_rate = active_source_rate;
    info->frames = 1152;
    info->input_channels = (uint8_t)frame.nChans;
    info->bitrate = (uint32_t)frame.bitrate;
    if (upsample_factor == 1U) {
        prev_left = pcm[1151 * 2];
        prev_right = pcm[1151 * 2 + 1];
        has_prev = true;
    } else if (upsample_factor == 2U) {
        upsample_2x_576_inplace(pcm);
    } else {
        memcpy(pending_src, pcm + 288 * 2, sizeof pending_src);
        upsample_4x_288_inplace(pcm);
        pending_info = *info;
        pending_half = true;
    }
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
