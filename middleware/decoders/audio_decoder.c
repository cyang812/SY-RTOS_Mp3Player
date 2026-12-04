#include "audio_decoder.h"
#include <string.h>
#include "mp3_stream.h"
#include "wav_ext_stream.h"
#include "aiff_stream.h"
#include "flac_stream.h"
#include "m4a_stream.h"
#include "ape_stream.h"

static AudioFormat active_format;
static int last_error;

static AudioDecoderResult map_mp3_result(Mp3Result value)
{
    switch (value) {
    case MP3_OK:
        return AUDIO_DEC_OK;
    case MP3_FRAME_READY:
        return AUDIO_DEC_FRAME_READY;
    case MP3_FRAME_SKIPPED:
        return AUDIO_DEC_FRAME_SKIPPED;
    case MP3_NEED_INPUT:
        return AUDIO_DEC_NEED_INPUT;
    case MP3_UNSUPPORTED:
        return AUDIO_DEC_UNSUPPORTED;
    case MP3_CORRUPT:
        return AUDIO_DEC_CORRUPT;
    case MP3_NO_MEMORY:
        return AUDIO_DEC_NO_MEMORY;
    case MP3_BAD_ARGUMENT:
    default:
        return AUDIO_DEC_BAD_ARGUMENT;
    }
}

AudioDecoderResult audio_decoder_reset(AudioFormat format)
{
    AudioDecoderResult result;
    active_format = format;
    last_error = 0;
    switch (format) {
    case AUDIO_FORMAT_MP3:
        result = map_mp3_result(mp3_reset());
        last_error = mp3_last_error();
        return result;
    case AUDIO_FORMAT_WAV:
        result = wav_ext_reset();
        last_error = wav_ext_last_error();
        return result;
    case AUDIO_FORMAT_AIFF:
        result = aiff_reset();
        last_error = aiff_last_error();
        return result;
    case AUDIO_FORMAT_FLAC:
        result = flac_reset();
        last_error = flac_last_error();
        return result;
    case AUDIO_FORMAT_M4A:
        result = m4a_reset();
        last_error = m4a_last_error();
        return result;
    case AUDIO_FORMAT_APE:
        result = ape_reset();
        last_error = ape_last_error();
        return result;
    default:
        active_format = AUDIO_FORMAT_UNKNOWN;
        last_error = -10001;
        return AUDIO_DEC_UNSUPPORTED;
    }
}

void audio_decoder_set_flac_bounds(uint64_t total_samples, uint16_t max_block_size)
{
    flac_set_stream_bounds(total_samples, max_block_size);
}

AudioDecoderResult audio_decoder_prepare_seek(AudioFormat format, uint32_t sample_rate,
                                              uint8_t channels, uint8_t bps)
{
    AudioDecoderResult result;
    active_format = format;
    last_error = 0;
    switch (format) {
    case AUDIO_FORMAT_MP3:
        result = map_mp3_result(mp3_reset());
        last_error = mp3_last_error();
        return result;
    case AUDIO_FORMAT_FLAC:
        result = flac_prepare_seek(sample_rate, channels, bps);
        last_error = flac_last_error();
        return result;
    case AUDIO_FORMAT_M4A:
        result = m4a_reset();
        last_error = m4a_last_error();
        return result;
    case AUDIO_FORMAT_APE:
        result = ape_reset();
        last_error = ape_last_error();
        return result;
    default:
        last_error = -10001;
        return AUDIO_DEC_UNSUPPORTED;
    }
}

AudioDecoderResult audio_decoder_decode(uint8_t **input, size_t *bytes_left,
                                        int16_t *pcm, size_t pcm_capacity_samples,
                                        AudioPcmInfo *info)
{
    AudioDecoderResult result;
    if (info != NULL) {
        memset(info, 0, sizeof *info);
    }
    switch (active_format) {
    case AUDIO_FORMAT_MP3: {
        Mp3PcmInfo mp3_info;
        Mp3Result mp3_res = mp3_decode(input, bytes_left, pcm, pcm_capacity_samples, &mp3_info);
        last_error = mp3_last_error();
        result = map_mp3_result(mp3_res);
        if (result == AUDIO_DEC_FRAME_READY && info != NULL) {
            info->sample_rate = mp3_info.sample_rate;
            info->frames = mp3_info.frames;
            info->input_channels = mp3_info.input_channels;
            info->bitrate = mp3_info.bitrate;
        }
        return result;
    }
    case AUDIO_FORMAT_WAV:
        result = wav_ext_decode(input, bytes_left, pcm, pcm_capacity_samples, info);
        last_error = wav_ext_last_error();
        return result;
    case AUDIO_FORMAT_AIFF:
        result = aiff_decode(input, bytes_left, pcm, pcm_capacity_samples, info);
        last_error = aiff_last_error();
        return result;
    case AUDIO_FORMAT_FLAC:
        result = flac_decode(input, bytes_left, pcm, pcm_capacity_samples, info);
        last_error = flac_last_error();
        return result;
    case AUDIO_FORMAT_M4A:
        result = m4a_decode(input, bytes_left, pcm, pcm_capacity_samples, info);
        last_error = m4a_last_error();
        return result;
    case AUDIO_FORMAT_APE:
        result = ape_decode(input, bytes_left, pcm, pcm_capacity_samples, info);
        last_error = ape_last_error();
        return result;
    default:
        last_error = -10001;
        return AUDIO_DEC_UNSUPPORTED;
    }
}

AudioDecoderResult audio_decoder_finish(int16_t *pcm, size_t pcm_capacity_samples,
                                        AudioPcmInfo *info)
{
    AudioDecoderResult result;
    if (info != NULL) {
        memset(info, 0, sizeof *info);
    }
    switch (active_format) {
    case AUDIO_FORMAT_MP3:
        last_error = 0;
        return AUDIO_DEC_END;
    case AUDIO_FORMAT_WAV:
        result = wav_ext_finish(pcm, pcm_capacity_samples, info);
        last_error = wav_ext_last_error();
        return result;
    case AUDIO_FORMAT_AIFF:
        result = aiff_finish(pcm, pcm_capacity_samples, info);
        last_error = aiff_last_error();
        return result;
    case AUDIO_FORMAT_FLAC:
        result = flac_finish(pcm, pcm_capacity_samples, info);
        last_error = flac_last_error();
        return result;
    case AUDIO_FORMAT_M4A:
        result = m4a_finish(pcm, pcm_capacity_samples, info);
        last_error = m4a_last_error();
        return result;
    case AUDIO_FORMAT_APE:
        result = ape_finish(pcm, pcm_capacity_samples, info);
        last_error = ape_last_error();
        return result;
    default:
        last_error = -10001;
        return AUDIO_DEC_UNSUPPORTED;
    }
}

int audio_decoder_last_error(void)
{
    return last_error;
}
