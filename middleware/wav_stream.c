#include "wav_stream.h"
#include <string.h>
#include "player_config.h"

static bool resolve_wav_rate(uint32_t source_rate, uint32_t *output_rate, uint8_t *factor)
{
    switch (source_rate) {
    case 32000U:
    case 44100U:
    case 48000U:
        *output_rate = source_rate;
        *factor = 1U;
        return true;
    case 16000U:
    case 22050U:
    case 24000U:
        *output_rate = source_rate * 2U;
        *factor = 2U;
        return true;
    case 8000U:
    case 11025U:
    case 12000U:
        *output_rate = source_rate * 4U;
        *factor = 4U;
        return true;
    default:
        return false;
    }
}

static int16_t read_le16_sample(const uint8_t *src)
{
    uint16_t raw = (uint16_t)src[0] | (uint16_t)((uint16_t)src[1] << 8);
    return (int16_t)raw;
}

bool wav_stream_init(WavStream *stream, uint32_t source_rate, uint8_t channels)
{
    uint32_t output_rate = 0U;
    uint8_t factor = 0U;

    if (stream == NULL) {
        return false;
    }
    memset(stream, 0, sizeof *stream);
    if ((channels != 1U && channels != 2U) ||
        !resolve_wav_rate(source_rate, &output_rate, &factor)) {
        return false;
    }
    stream->source_rate = source_rate;
    stream->output_rate = output_rate;
    stream->channels = channels;
    stream->upsample_factor = factor;
    return true;
}

void wav_stream_reset(WavStream *stream)
{
    if (stream == NULL) {
        return;
    }
    stream->has_prev = false;
    stream->prev_left = 0;
    stream->prev_right = 0;
}

WavStreamResult wav_stream_decode(WavStream *stream, const uint8_t **input,
                                  size_t *bytes_left, bool eof,
                                  int16_t *pcm, size_t capacity_samples,
                                  WavPcmInfo *info)
{
    size_t frame_bytes;
    size_t needed_frames;
    size_t avail_frames;
    size_t take_frames;
    size_t consume_bytes;
    size_t out_samples;
    size_t total_samples;
    const uint8_t *src;
    int16_t *dst;
    size_t i;

    if (info != NULL) {
        memset(info, 0, sizeof *info);
    }
    if (stream == NULL || input == NULL || bytes_left == NULL ||
        pcm == NULL || info == NULL ||
        capacity_samples < (size_t)(PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS) ||
        (*input == NULL && *bytes_left != 0U) ||
        (stream->channels != 1U && stream->channels != 2U) ||
        (stream->upsample_factor != 1U && stream->upsample_factor != 2U &&
         stream->upsample_factor != 4U) ||
        stream->source_rate == 0U || stream->output_rate == 0U) {
        return WAV_STREAM_BAD_ARGUMENT;
    }

    frame_bytes = (size_t)stream->channels * 2U;
    needed_frames = (size_t)PLAYER_PCM_FRAMES / (size_t)stream->upsample_factor;
    avail_frames = *bytes_left / frame_bytes;

    if (avail_frames >= needed_frames) {
        take_frames = needed_frames;
        consume_bytes = take_frames * frame_bytes;
    } else if (!eof) {
        return WAV_STREAM_NEED_INPUT;
    } else if (avail_frames == 0U) {
        if (*bytes_left != 0U && *input != NULL) {
            *input += *bytes_left;
        }
        *bytes_left = 0U;
        return WAV_STREAM_END;
    } else {
        take_frames = avail_frames;
        consume_bytes = *bytes_left;
    }

    src = *input;
    dst = pcm;
    for (i = 0U; i < take_frames; ++i) {
        int16_t left_s = read_le16_sample(src);
        int16_t right_s = stream->channels == 2U ? read_le16_sample(src + 2U) : left_s;
        src += frame_bytes;

        if (!stream->has_prev) {
            stream->prev_left = left_s;
            stream->prev_right = right_s;
            stream->has_prev = true;
        }

        if (stream->upsample_factor == 1U) {
            dst[0] = left_s;
            dst[1] = right_s;
            dst += 2;
        } else if (stream->upsample_factor == 2U) {
            int32_t pl = stream->prev_left;
            int32_t pr = stream->prev_right;
            int32_t cl = left_s;
            int32_t cr = right_s;
            dst[0] = (int16_t)((pl + cl) >> 1);
            dst[1] = (int16_t)((pr + cr) >> 1);
            dst[2] = left_s;
            dst[3] = right_s;
            dst += 4;
        } else {
            int32_t pl = stream->prev_left;
            int32_t pr = stream->prev_right;
            int32_t cl = left_s;
            int32_t cr = right_s;
            dst[0] = (int16_t)((3 * pl + cl) >> 2);
            dst[1] = (int16_t)((3 * pr + cr) >> 2);
            dst[2] = (int16_t)((pl + cl) >> 1);
            dst[3] = (int16_t)((pr + cr) >> 1);
            dst[4] = (int16_t)((pl + 3 * cl) >> 2);
            dst[5] = (int16_t)((pr + 3 * cr) >> 2);
            dst[6] = left_s;
            dst[7] = right_s;
            dst += 8;
        }

        stream->prev_left = left_s;
        stream->prev_right = right_s;
    }

    out_samples = take_frames * (size_t)stream->upsample_factor * (size_t)PLAYER_PCM_CHANNELS;
    total_samples = (size_t)PLAYER_PCM_FRAMES * (size_t)PLAYER_PCM_CHANNELS;
    if (out_samples < total_samples) {
        memset(pcm + out_samples, 0, (total_samples - out_samples) * sizeof pcm[0]);
    }

    *input += consume_bytes;
    *bytes_left -= consume_bytes;

    info->sample_rate = stream->output_rate;
    info->source_sample_rate = stream->source_rate;
    info->frames = PLAYER_PCM_FRAMES;
    info->bitrate = stream->source_rate * (uint32_t)stream->channels * 16U;
    info->input_channels = stream->channels;
    return WAV_STREAM_FRAME_READY;
}
