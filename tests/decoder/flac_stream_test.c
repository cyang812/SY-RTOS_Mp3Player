#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "flac_stream.h"
#include "player_config.h"

typedef struct {
    uint8_t *data;
    size_t capacity;
    size_t byte_pos;
    uint8_t cur;
    unsigned int bits_in_cur;
} BitWriter;

static void bw_init(BitWriter *bw, uint8_t *data, size_t capacity)
{
    bw->data = data;
    bw->capacity = capacity;
    bw->byte_pos = 0;
    bw->cur = 0;
    bw->bits_in_cur = 0;
}

static void bw_write_bits(BitWriter *bw, uint32_t value, unsigned int count)
{
    while (count > 0U) {
        unsigned int bit = (value >> (count - 1U)) & 1U;
        bw->cur = (uint8_t)(((unsigned int)bw->cur << 1) | bit);
        bw->bits_in_cur++;
        if (bw->bits_in_cur == 8U) {
            assert(bw->byte_pos < bw->capacity);
            bw->data[bw->byte_pos++] = bw->cur;
            bw->cur = 0;
            bw->bits_in_cur = 0;
        }
        count--;
    }
}

static void bw_write_signed(BitWriter *bw, int32_t value, unsigned int count)
{
    uint32_t mask = count == 32U ? UINT32_MAX : ((UINT32_C(1) << count) - 1U);
    bw_write_bits(bw, (uint32_t)value & mask, count);
}

static void bw_align_zero(BitWriter *bw)
{
    if (bw->bits_in_cur > 0U) {
        bw_write_bits(bw, 0U, 8U - bw->bits_in_cur);
    }
}

static uint8_t calc_crc8(const uint8_t *data, size_t length)
{
    uint8_t crc = 0;
    size_t i;
    for (i = 0; i < length; ++i) {
        unsigned int b;
        crc ^= data[i];
        for (b = 0; b < 8U; ++b) {
            crc = (crc & 0x80U) != 0U ?
                  (uint8_t)(((unsigned int)crc << 1) ^ 0x07U) :
                  (uint8_t)((unsigned int)crc << 1);
        }
    }
    return crc;
}

static uint16_t calc_crc16(const uint8_t *data, size_t length)
{
    uint16_t crc = 0;
    size_t i;
    for (i = 0; i < length; ++i) {
        unsigned int b;
        crc ^= (uint16_t)((uint16_t)data[i] << 8);
        for (b = 0; b < 8U; ++b) {
            crc = (crc & 0x8000U) != 0U ?
                  (uint16_t)(((unsigned int)crc << 1) ^ 0x8005U) :
                  (uint16_t)((unsigned int)crc << 1);
        }
    }
    return crc;
}

static void write_streaminfo(BitWriter *bw, bool is_last, uint16_t block_size,
                             uint32_t rate, uint8_t channels, uint8_t bps,
                             uint64_t total_samples)
{
    unsigned int i;
    bw_write_bits(bw, 'f', 8);
    bw_write_bits(bw, 'L', 8);
    bw_write_bits(bw, 'a', 8);
    bw_write_bits(bw, 'C', 8);
    bw_write_bits(bw, is_last ? 0x80U : 0x00U, 8);
    bw_write_bits(bw, 34U, 24);
    bw_write_bits(bw, block_size, 16);
    bw_write_bits(bw, block_size, 16);
    bw_write_bits(bw, 0U, 24);
    bw_write_bits(bw, 0U, 24);
    bw_write_bits(bw, rate, 20);
    bw_write_bits(bw, (uint32_t)(channels - 1U), 3);
    bw_write_bits(bw, (uint32_t)(bps - 1U), 5);
    bw_write_bits(bw, (uint32_t)(total_samples >> 32), 4);
    bw_write_bits(bw, (uint32_t)(total_samples & 0xFFFFFFFFU), 32);
    for (i = 0; i < 16U; ++i) {
        bw_write_bits(bw, 0U, 8);
    }
}

static void bw_write_rice_residual(BitWriter *bw, const int32_t *res, size_t count,
                                   unsigned int param)
{
    size_t i;
    bw_write_bits(bw, 0U, 2); /* Rice */
    bw_write_bits(bw, 0U, 4); /* partition order 0 */
    bw_write_bits(bw, param, 4);
    for (i = 0; i < count; ++i) {
        uint32_t u = res[i] >= 0 ? ((uint32_t)res[i] << 1) : ((uint32_t)(-res[i] - 1) << 1) | 1U;
        uint32_t q = u >> param;
        uint32_t r = u & ((UINT32_C(1) << param) - 1U);
        while (q > 0U) {
            bw_write_bits(bw, 0U, 1);
            q--;
        }
        bw_write_bits(bw, 1U, 1);
        if (param > 0U) {
            bw_write_bits(bw, r, param);
        }
    }
}

static size_t decode_all(const uint8_t *data, size_t size, size_t step,
                         int16_t *out_pcm, size_t max_frames,
                         AudioPcmInfo *last_info, AudioDecoderResult *final_res)
{
    uint8_t window[512];
    size_t pos = 0;
    size_t used = 0;
    size_t frames_out = 0;
    int16_t block[PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS];
    AudioPcmInfo info;
    assert(flac_reset() == AUDIO_DEC_OK);
    for (;;) {
        uint8_t *cursor;
        size_t rem;
        AudioDecoderResult r;
        if (used < sizeof window && pos < size) {
            size_t want = step < (sizeof window - used) ? step : (sizeof window - used);
            if (want > size - pos) {
                want = size - pos;
            }
            memcpy(window + used, data + pos, want);
            pos += want;
            used += want;
        }
        cursor = window;
        rem = used;
        r = flac_decode(&cursor, &rem, block, PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS, &info);
        if (rem != used) {
            memmove(window, cursor, rem);
            used = rem;
        }
        if (r == AUDIO_DEC_FRAME_READY) {
            assert(info.frames == PLAYER_PCM_FRAMES);
            assert(frames_out + PLAYER_PCM_FRAMES <= max_frames);
            memcpy(out_pcm + frames_out * 2U, block, sizeof block);
            frames_out += PLAYER_PCM_FRAMES;
            *last_info = info;
            continue;
        }
        if (r == AUDIO_DEC_END) {
            *final_res = AUDIO_DEC_END;
            return frames_out;
        }
        if (r == AUDIO_DEC_NEED_INPUT) {
            if (pos < size) {
                continue;
            }
            for (;;) {
                r = flac_finish(block, PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS, &info);
                if (r == AUDIO_DEC_FRAME_READY) {
                    assert(frames_out + PLAYER_PCM_FRAMES <= max_frames);
                    memcpy(out_pcm + frames_out * 2U, block, sizeof block);
                    frames_out += PLAYER_PCM_FRAMES;
                    *last_info = info;
                    continue;
                }
                *final_res = r;
                return frames_out;
            }
        }
        *final_res = r;
        return frames_out;
    }
}

static void test_constant_and_fixed_mono(void)
{
    static uint8_t stream[4096];
    static int16_t out[PLAYER_PCM_FRAMES * 2U];
    BitWriter bw;
    size_t frame_start;
    int32_t expected[192];
    int32_t residuals[192];
    size_t i;
    AudioPcmInfo info;
    AudioDecoderResult res;
    size_t total;

    bw_init(&bw, stream, sizeof stream);
    /* STREAMINFO (not last) + PADDING (last) */
    write_streaminfo(&bw, false, 192U, 44100U, 1U, 16U, 384U);
    bw_write_bits(&bw, 0x81U, 8); /* last + PADDING */
    bw_write_bits(&bw, 4U, 24);
    bw_write_bits(&bw, 0U, 32);

    /* Frame 0: CONSTANT (192 samples of 1234) */
    frame_start = bw.byte_pos;
    bw_write_bits(&bw, 0xFFF8U, 16);
    bw_write_bits(&bw, 0x19U, 8); /* bs=1 (192), sr=9 (44.1k) */
    bw_write_bits(&bw, 0x08U, 8); /* ch=0 (mono), ss=4 (16-bit), res=0 */
    bw_write_bits(&bw, 0U, 8);    /* frame_num = 0 */
    bw_write_bits(&bw, calc_crc8(stream + frame_start, bw.byte_pos - frame_start), 8);
    bw_write_bits(&bw, 0x00U, 8); /* CONSTANT, no wasted */
    bw_write_signed(&bw, 1234, 16);
    bw_align_zero(&bw);
    bw_write_bits(&bw, calc_crc16(stream + frame_start, bw.byte_pos - frame_start), 16);

    /* Frame 1: FIXED order 2 (linear ramp + small residual) */
    for (i = 0; i < 192U; ++i) {
        expected[i] = (int32_t)(i * 10U) - 500 + (int32_t)(i & 3U);
    }
    for (i = 2; i < 192U; ++i) {
        residuals[i - 2U] = expected[i] - (2 * expected[i - 1U] - expected[i - 2U]);
    }
    frame_start = bw.byte_pos;
    bw_write_bits(&bw, 0xFFF8U, 16);
    bw_write_bits(&bw, 0x19U, 8);
    bw_write_bits(&bw, 0x08U, 8);
    bw_write_bits(&bw, 1U, 8); /* frame_num = 1 */
    bw_write_bits(&bw, calc_crc8(stream + frame_start, bw.byte_pos - frame_start), 8);
    bw_write_bits(&bw, (uint32_t)((8U + 2U) << 1), 8); /* FIXED order 2 */
    bw_write_signed(&bw, expected[0], 16);
    bw_write_signed(&bw, expected[1], 16);
    bw_write_rice_residual(&bw, residuals, 190U, 2U);
    bw_align_zero(&bw);
    bw_write_bits(&bw, calc_crc16(stream + frame_start, bw.byte_pos - frame_start), 16);

    total = decode_all(stream, bw.byte_pos, 1U, out, PLAYER_PCM_FRAMES, &info, &res);
    assert(res == AUDIO_DEC_END && total == PLAYER_PCM_FRAMES);
    assert(info.sample_rate == 44100U && info.input_channels == 1U);
    for (i = 0; i < 192U; ++i) {
        assert(out[i * 2U + 0U] == 1234 && out[i * 2U + 1U] == 1234);
    }
    for (i = 0; i < 192U; ++i) {
        assert(out[(192U + i) * 2U + 0U] == expected[i]);
        assert(out[(192U + i) * 2U + 1U] == expected[i]);
    }
    for (i = 384U; i < PLAYER_PCM_FRAMES; ++i) {
        assert(out[i * 2U + 0U] == 0 && out[i * 2U + 1U] == 0);
    }
}

static void test_lpc_and_midside_stereo(void)
{
    static uint8_t stream[4096];
    static int16_t out[PLAYER_PCM_FRAMES * 2U];
    BitWriter bw;
    size_t frame_start;
    int32_t left[16];
    int32_t right[16];
    int32_t mid[16];
    int32_t side[16];
    int32_t lpc_res[16];
    size_t i;
    AudioPcmInfo info;
    AudioDecoderResult res;

    for (i = 0; i < 16U; ++i) {
        left[i] = (int32_t)(i * 100U) - 500;
        right[i] = (int32_t)(-(int32_t)(i * 50U)) + 300;
        mid[i] = (left[i] + right[i]) >> 1;
        side[i] = left[i] - right[i];
    }
    /* LPC order 1 on mid: coeff = 1 (shift 0) => pred[i] = mid[i-1] */
    for (i = 1; i < 16U; ++i) {
        lpc_res[i - 1U] = mid[i] - mid[i - 1U];
    }

    bw_init(&bw, stream, sizeof stream);
    write_streaminfo(&bw, true, 16U, 48000U, 2U, 16U, 16U);

    frame_start = bw.byte_pos;
    bw_write_bits(&bw, 0xFFF8U, 16);
    bw_write_bits(&bw, 0x6AU, 8); /* bs=6 (8-bit custom), sr=10 (48k) */
    bw_write_bits(&bw, 0xA8U, 8); /* ch=10 (mid-side), ss=4 (16-bit), res=0 */
    bw_write_bits(&bw, 0U, 8);    /* frame_num = 0 */
    bw_write_bits(&bw, 15U, 8);   /* block_size = 15 + 1 = 16 */
    bw_write_bits(&bw, calc_crc8(stream + frame_start, bw.byte_pos - frame_start), 8);

    /* Subframe 0 (mid, 16-bit): LPC order 1 */
    bw_write_bits(&bw, (uint32_t)(32U << 1), 8); /* LPC order 1, no wasted */
    bw_write_signed(&bw, mid[0], 16);
    bw_write_bits(&bw, 3U, 4); /* qlp_prec = 4 bits */
    bw_write_signed(&bw, 0, 5); /* qlp_shift = 0 */
    bw_write_signed(&bw, 1, 4); /* coeff[0] = 1 */
    bw_write_rice_residual(&bw, lpc_res, 15U, 4U);

    /* Subframe 1 (side, 17-bit!): VERBATIM */
    bw_write_bits(&bw, (uint32_t)(1U << 1), 8); /* VERBATIM, no wasted */
    for (i = 0; i < 16U; ++i) {
        bw_write_signed(&bw, side[i], 17);
    }

    bw_align_zero(&bw);
    bw_write_bits(&bw, calc_crc16(stream + frame_start, bw.byte_pos - frame_start), 16);

    assert(decode_all(stream, bw.byte_pos, 3U, out, PLAYER_PCM_FRAMES, &info, &res) == PLAYER_PCM_FRAMES);
    assert(res == AUDIO_DEC_END && info.sample_rate == 48000U && info.input_channels == 2U);
    for (i = 0; i < 16U; ++i) {
        assert(out[i * 2U + 0U] == left[i]);
        assert(out[i * 2U + 1U] == right[i]);
    }
}

static void test_errors(void)
{
    uint8_t bad[128];
    static int16_t out[PLAYER_PCM_FRAMES * 2U];
    BitWriter bw;
    AudioPcmInfo info;
    AudioDecoderResult res;

    /* Bad magic */
    memcpy(bad, "NOPE", 4);
    decode_all(bad, 4, 4, out, PLAYER_PCM_FRAMES, &info, &res);
    assert(res == AUDIO_DEC_CORRUPT && flac_last_error() == -40002);

    /* Unsupported sample rate (96 kHz) */
    bw_init(&bw, bad, sizeof bad);
    write_streaminfo(&bw, true, 192U, 96000U, 2U, 16U, 192U);
    decode_all(bad, bw.byte_pos, 64, out, PLAYER_PCM_FRAMES, &info, &res);
    assert(res == AUDIO_DEC_UNSUPPORTED && flac_last_error() == -40001);

    /* Truncated frame at EOF */
    bw_init(&bw, bad, sizeof bad);
    write_streaminfo(&bw, true, 192U, 44100U, 1U, 16U, 192U);
    bw_write_bits(&bw, 0xFFF8U, 16);
    bw_write_bits(&bw, 0x19U, 8);
    decode_all(bad, bw.byte_pos, 64, out, PLAYER_PCM_FRAMES, &info, &res);
    assert(res == AUDIO_DEC_TRUNCATED && flac_last_error() == -40003);

    /* Bad CRC-8 */
    bw_init(&bw, bad, sizeof bad);
    write_streaminfo(&bw, true, 192U, 44100U, 1U, 16U, 192U);
    bw_write_bits(&bw, 0xFFF8U, 16);
    bw_write_bits(&bw, 0x19U, 8);
    bw_write_bits(&bw, 0x08U, 8);
    bw_write_bits(&bw, 0U, 8);
    bw_write_bits(&bw, 0xFFU, 8); /* wrong CRC-8 */
    decode_all(bad, bw.byte_pos, 64, out, PLAYER_PCM_FRAMES, &info, &res);
    assert(res == AUDIO_DEC_CORRUPT && flac_last_error() == -40002);

    assert(flac_decode(NULL, NULL, out, PLAYER_PCM_FRAMES * 2U, &info) == AUDIO_DEC_BAD_ARGUMENT);
}

static size_t write_const_frame(BitWriter *bw, uint8_t *stream, uint32_t frame_num, int16_t value)
{
    size_t frame_start = bw->byte_pos;
    bw_write_bits(bw, 0xFFF8U, 16);
    bw_write_bits(bw, 0x19U, 8); /* bs=1 (192), sr=9 (44.1k) */
    bw_write_bits(bw, 0x08U, 8); /* ch=0 (mono), ss=4 (16-bit), res=0 */
    bw_write_bits(bw, frame_num, 8);
    bw_write_bits(bw, calc_crc8(stream + frame_start, bw->byte_pos - frame_start), 8);
    bw_write_bits(bw, 0x00U, 8); /* CONSTANT, no wasted */
    bw_write_signed(bw, value, 16);
    bw_align_zero(bw);
    bw_write_bits(bw, calc_crc16(stream + frame_start, bw->byte_pos - frame_start), 16);
    return frame_start;
}

static size_t decode_after_seek(const uint8_t *data, size_t size, size_t step,
                                uint32_t rate, uint8_t ch, uint8_t bps, bool reset_first,
                                int16_t *out_pcm, size_t max_frames,
                                AudioPcmInfo *last_info, AudioDecoderResult *final_res)
{
    uint8_t window[256];
    size_t pos = 0;
    size_t used = 0;
    size_t frames_out = 0;
    int16_t block[PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS];
    AudioPcmInfo info;
    if (reset_first) {
        assert(flac_reset() == AUDIO_DEC_OK);
    }
    assert(flac_prepare_seek(rate, ch, bps) == AUDIO_DEC_OK);
    for (;;) {
        uint8_t *cursor;
        size_t rem;
        AudioDecoderResult r;
        if (used < sizeof window && pos < size) {
            size_t want = step < (sizeof window - used) ? step : (sizeof window - used);
            if (want > size - pos) {
                want = size - pos;
            }
            memcpy(window + used, data + pos, want);
            pos += want;
            used += want;
        }
        cursor = window;
        rem = used;
        r = flac_decode(&cursor, &rem, block, PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS, &info);
        if (rem != used) {
            memmove(window, cursor, rem);
            used = rem;
        }
        if (r == AUDIO_DEC_FRAME_READY) {
            assert(info.frames == PLAYER_PCM_FRAMES);
            assert(frames_out + PLAYER_PCM_FRAMES <= max_frames);
            memcpy(out_pcm + frames_out * 2U, block, sizeof block);
            frames_out += PLAYER_PCM_FRAMES;
            *last_info = info;
            continue;
        }
        if (r == AUDIO_DEC_END) {
            *final_res = AUDIO_DEC_END;
            return frames_out;
        }
        if (r == AUDIO_DEC_NEED_INPUT) {
            if (pos < size) {
                continue;
            }
            for (;;) {
                r = flac_finish(block, PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS, &info);
                if (r == AUDIO_DEC_FRAME_READY) {
                    assert(frames_out + PLAYER_PCM_FRAMES <= max_frames);
                    memcpy(out_pcm + frames_out * 2U, block, sizeof block);
                    frames_out += PLAYER_PCM_FRAMES;
                    *last_info = info;
                    continue;
                }
                *final_res = r;
                return frames_out;
            }
        }
        *final_res = r;
        return frames_out;
    }
}

static void test_seek_resync_and_boot_resume(void)
{
    static uint8_t stream[4096];
    static uint8_t seek_buf[4096];
    static int16_t out[PLAYER_PCM_FRAMES * 2U];
    BitWriter bw;
    size_t f0, f1, f2, end_pos;
    size_t i;
    AudioPcmInfo info;
    AudioDecoderResult res;
    size_t total;

    bw_init(&bw, stream, sizeof stream);
    write_streaminfo(&bw, true, 192U, 44100U, 1U, 16U, 576U);
    f0 = write_const_frame(&bw, stream, 0U, 1111);
    f1 = write_const_frame(&bw, stream, 1U, 2222);
    f2 = write_const_frame(&bw, stream, 2U, 3333);
    end_pos = bw.byte_pos;
    assert(f1 > f0 && f2 > f1);

    /* 1. Live seek after initial decode: feed false 0xFF 0xF8 sync bytes + mid-frame tail + frame 2 */
    total = decode_all(stream, end_pos, 32U, out, PLAYER_PCM_FRAMES, &info, &res);
    assert(res == AUDIO_DEC_END && total == PLAYER_PCM_FRAMES);
    {
        const uint8_t noise[] = {0x12U, 0xFFU, 0xF8U, 0x19U, 0x08U, 0x00U, 0x00U, 0xFFU, 0xF9U, 0xAAU};
        size_t tail_len = end_pos - f2;
        memcpy(seek_buf, noise, sizeof noise);
        memcpy(seek_buf + sizeof noise, stream + f2, tail_len);
        total = decode_after_seek(seek_buf, sizeof noise + tail_len, 7U,
                                  44100U, 1U, 16U, false,
                                  out, PLAYER_PCM_FRAMES, &info, &res);
        assert(res == AUDIO_DEC_END && total == PLAYER_PCM_FRAMES);
        assert(info.sample_rate == 44100U && info.input_channels == 1U);
        for (i = 0; i < 192U; ++i) {
            assert(out[i * 2U] == 3333 && out[i * 2U + 1U] == 3333);
        }
    }

    /* 2. Boot-resume seek before STREAMINFO is ever seen: start mid-frame inside frame 0 -> resync to frame 1 & 2 */
    total = decode_after_seek(stream + f0 + 3U, end_pos - (f0 + 3U), 11U,
                              44100U, 1U, 16U, true,
                              out, PLAYER_PCM_FRAMES, &info, &res);
    assert(res == AUDIO_DEC_END && total == PLAYER_PCM_FRAMES);
    assert(info.sample_rate == 44100U && info.input_channels == 1U);
    for (i = 0; i < 192U; ++i) {
        assert(out[i * 2U] == 2222 && out[i * 2U + 1U] == 2222);
    }
    for (i = 192U; i < 384U; ++i) {
        assert(out[i * 2U] == 3333 && out[i * 2U + 1U] == 3333);
    }

    /* 3. Seek into tail of final frame / EOF finishes cleanly with AUDIO_DEC_END */
    total = decode_after_seek(stream + f2 + 3U, end_pos - (f2 + 3U), 16U,
                              44100U, 1U, 16U, true,
                              out, PLAYER_PCM_FRAMES, &info, &res);
    assert(res == AUDIO_DEC_END && total == 0U);
}

static void test_trailing_blob_after_total_samples(void)
{
    static uint8_t stream[4096];
    static int16_t out[PLAYER_PCM_FRAMES * 2U];
    BitWriter bw;
    size_t f0, f1, audio_end, i;
    AudioPcmInfo info;
    AudioDecoderResult res;
    size_t total;

    /* 2 frames: 192 + 100 = 292 samples (partial final block), followed by 2048 B non-FLAC blob */
    bw_init(&bw, stream, sizeof stream);
    write_streaminfo(&bw, true, 192U, 44100U, 1U, 16U, 292U);
    f0 = write_const_frame(&bw, stream, 0U, 1234);
    f1 = bw.byte_pos;
    bw_write_bits(&bw, 0xFFF8U, 16);
    bw_write_bits(&bw, 0x69U, 8); /* bs=6 (8-bit custom), sr=9 (44.1k) */
    bw_write_bits(&bw, 0x08U, 8); /* ch=0 (mono), ss=4 (16-bit), res=0 */
    bw_write_bits(&bw, 1U, 8);    /* frame_num = 1 */
    bw_write_bits(&bw, 99U, 8);   /* block_size = 99 + 1 = 100 */
    bw_write_bits(&bw, calc_crc8(stream + f1, bw.byte_pos - f1), 8);
    bw_write_bits(&bw, 0x00U, 8); /* CONSTANT */
    bw_write_signed(&bw, 4321, 16);
    bw_align_zero(&bw);
    bw_write_bits(&bw, calc_crc16(stream + f1, bw.byte_pos - f1), 16);
    audio_end = bw.byte_pos;
    assert(f1 > f0 && audio_end + 2048U <= sizeof stream);

    /* Append proprietary non-FLAC trailing blob (matching real SD FLAC files) */
    memset(stream + audio_end, 0x5AU, 2048U);
    stream[audio_end + 0U] = 0xFDU;
    stream[audio_end + 1U] = 0x0EU;
    stream[audio_end + 2U] = 0x15U;
    stream[audio_end + 3U] = 0xFAU;

    /* 1. Sequential decode must finish cleanly at total_samples and ignore trailing blob */
    total = decode_all(stream, audio_end + 2048U, 37U, out, PLAYER_PCM_FRAMES, &info, &res);
    assert(res == AUDIO_DEC_END && total == PLAYER_PCM_FRAMES);
    for (i = 0U; i < 192U; ++i) {
        assert(out[i * 2U] == 1234 && out[i * 2U + 1U] == 1234);
    }
    for (i = 192U; i < 292U; ++i) {
        assert(out[i * 2U] == 4321 && out[i * 2U + 1U] == 4321);
    }
    for (i = 292U; i < PLAYER_PCM_FRAMES; ++i) {
        assert(out[i * 2U] == 0 && out[i * 2U + 1U] == 0);
    }

    /* 2. Mid-track seek landing on final frame followed by trailing blob also finishes cleanly */
    total = decode_after_seek(stream + f1, (audio_end + 2048U) - f1, 29U,
                              44100U, 1U, 16U, false,
                              out, PLAYER_PCM_FRAMES, &info, &res);
    assert(res == AUDIO_DEC_END && total == PLAYER_PCM_FRAMES);
    for (i = 0U; i < 100U; ++i) {
        assert(out[i * 2U] == 4321 && out[i * 2U + 1U] == 4321);
    }

    /* 2b. Boot-resume seek before STREAMINFO (with bounds from track_reader) ignores trailing blob */
    assert(flac_reset() == AUDIO_DEC_OK);
    flac_set_stream_bounds(292U, 192U);
    total = decode_after_seek(stream + f1, (audio_end + 2048U) - f1, 29U,
                              44100U, 1U, 16U, false,
                              out, PLAYER_PCM_FRAMES, &info, &res);
    assert(res == AUDIO_DEC_END && total == PLAYER_PCM_FRAMES);
    for (i = 0U; i < 100U; ++i) {
        assert(out[i * 2U] == 4321 && out[i * 2U + 1U] == 4321);
    }

    /* 3. Corrupt garbage BEFORE total_samples is reached must still fail with AUDIO_DEC_CORRUPT */
    stream[f1] = 0xFDU;
    stream[f1 + 1U] = 0x0EU;
    decode_all(stream, audio_end, 37U, out, PLAYER_PCM_FRAMES, &info, &res);
    assert(res == AUDIO_DEC_CORRUPT && flac_last_error() == -40002);
}

static void test_24bit_lpc_and_seek_fill_target(void)
{
    static uint8_t stream[8192];
    static int16_t out[PLAYER_PCM_FRAMES * 2U];
    BitWriter bw;
    size_t frame_start;
    int32_t left24[32];
    int32_t right24[32];
    int32_t mid24[32];
    int32_t side24[32];
    int32_t lpc_res[32];
    const int32_t coeffs[4] = { 300, -100, 75, -19 }; /* sum = 256 (>> 8) */
    size_t i;
    AudioPcmInfo info;
    AudioDecoderResult res;

    /* 1. 24-bit 48 kHz mid-side LPC (order 4, qlp_prec 13, qlp_shift 8) with negative 64-bit sums */
    for (i = 0U; i < 32U; ++i) {
        int32_t l = -4000000 + (int32_t)i * 250000 - ((i & 1U) != 0U ? 30000 : -15000);
        int32_t r =  3200000 - (int32_t)i * 210000 + ((i & 2U) != 0U ? 12345 : -23456);
        left24[i] = l;
        right24[i] = r;
        mid24[i] = (l + r) >= 0 ? ((l + r) >> 1) : -((-(l + r) + 1) >> 1);
        side24[i] = l - r;
    }
    for (i = 4U; i < 32U; ++i) {
        int64_t sum = (int64_t)coeffs[0] * mid24[i - 1U] +
                      (int64_t)coeffs[1] * mid24[i - 2U] +
                      (int64_t)coeffs[2] * mid24[i - 3U] +
                      (int64_t)coeffs[3] * mid24[i - 4U];
        int32_t pred = (int32_t)(uint32_t)((uint64_t)sum >> 8U);
        lpc_res[i - 4U] = mid24[i] - pred;
    }

    bw_init(&bw, stream, sizeof stream);
    write_streaminfo(&bw, true, 32U, 48000U, 2U, 24U, 32U);
    frame_start = bw.byte_pos;
    bw_write_bits(&bw, 0xFFF8U, 16);
    bw_write_bits(&bw, 0x6AU, 8); /* bs=6 (8-bit custom), sr=10 (48k) */
    bw_write_bits(&bw, 0xACU, 8); /* ch=10 (mid-side), ss=6 (24-bit), res=0 */
    bw_write_bits(&bw, 0U, 8);    /* frame_num = 0 */
    bw_write_bits(&bw, 31U, 8);   /* block_size = 32 */
    bw_write_bits(&bw, calc_crc8(stream + frame_start, bw.byte_pos - frame_start), 8);

    /* Subframe 0 (mid, 24-bit): LPC order 4, qlp_prec 13 (stored 12), qlp_shift 8 */
    bw_write_bits(&bw, (uint32_t)((32U + 3U) << 1), 8);
    for (i = 0U; i < 4U; ++i) {
        bw_write_signed(&bw, mid24[i], 24);
    }
    bw_write_bits(&bw, 12U, 4); /* qlp_prec = 13 bits */
    bw_write_signed(&bw, 8, 5); /* qlp_shift = 8 */
    for (i = 0U; i < 4U; ++i) {
        bw_write_signed(&bw, coeffs[i], 13);
    }
    bw_write_rice_residual(&bw, lpc_res, 28U, 14U);

    /* Subframe 1 (side, 25-bit): VERBATIM */
    bw_write_bits(&bw, (uint32_t)(1U << 1), 8);
    for (i = 0U; i < 32U; ++i) {
        bw_write_signed(&bw, side24[i], 25);
    }
    bw_align_zero(&bw);
    bw_write_bits(&bw, calc_crc16(stream + frame_start, bw.byte_pos - frame_start), 16);

    assert(decode_all(stream, bw.byte_pos, 17U, out, PLAYER_PCM_FRAMES, &info, &res) == PLAYER_PCM_FRAMES);
    assert(res == AUDIO_DEC_END && info.sample_rate == 48000U && info.input_channels == 2U);
    for (i = 0U; i < 32U; ++i) {
        int16_t exp_l = (int16_t)(int32_t)(uint32_t)((uint64_t)(int64_t)left24[i] >> 8U);
        int16_t exp_r = (int16_t)(int32_t)(uint32_t)((uint64_t)(int64_t)right24[i] >> 8U);
        assert(out[i * 2U + 0U] == exp_l && out[i * 2U + 1U] == exp_r);
    }

    /* 2. Boot-resume seek on 4608-sample 24-bit FLAC must retain fill target after resync
     *    so partial chunks in FLAC_STATE_FRAMES do not trigger repeated speculative decodes. */
    {
        static int16_t pcm_blk[PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS];
        uint8_t tiny_bad[32];
        uint8_t *cur;
        size_t left;
        AudioDecoderResult r;
        int frames_seen = 0;

        /* Build one valid 4608-sample 24-bit 48 kHz CONSTANT frame for resync -> FLAC_STATE_FRAMES */
        bw_init(&bw, stream, sizeof stream);
        frame_start = bw.byte_pos;
        bw_write_bits(&bw, 0xFFF8U, 16);
        bw_write_bits(&bw, 0x5AU, 8); /* bs=5 (576 << 3 = 4608), sr=10 (48k) */
        bw_write_bits(&bw, 0x1CU, 8); /* ch=1 (stereo indep), ss=6 (24-bit), res=0 */
        bw_write_bits(&bw, 0U, 8);    /* frame_num = 0 */
        bw_write_bits(&bw, calc_crc8(stream + frame_start, bw.byte_pos - frame_start), 8);
        bw_write_bits(&bw, 0x00U, 8); /* ch0 CONSTANT */
        bw_write_signed(&bw, 0x123400, 24);
        bw_write_bits(&bw, 0x00U, 8); /* ch1 CONSTANT */
        bw_write_signed(&bw, -0x010000, 24);
        bw_align_zero(&bw);
        bw_write_bits(&bw, calc_crc16(stream + frame_start, bw.byte_pos - frame_start), 16);

        assert(flac_reset() == AUDIO_DEC_OK);
        flac_set_stream_bounds(9216ULL, 4608U);
        assert(flac_prepare_seek(48000U, 2U, 24U) == AUDIO_DEC_OK);

        cur = stream;
        left = bw.byte_pos;
        while (frames_seen < 4) {
            r = flac_decode(&cur, &left, pcm_blk, PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS, &info);
            assert(r == AUDIO_DEC_FRAME_READY);
            assert(pcm_blk[0] == 0x1234 && pcm_blk[1] == -0x0100);
            frames_seen++;
        }
        /* Now in FLAC_STATE_FRAMES with pcm_count == 0; feed a small 32-byte invalid chunk.
         * With stream_frame_fill_target populated (24576 B), flac_decode must buffer it and
         * return AUDIO_DEC_NEED_INPUT instead of immediately attempting try_decode_frame(). */
        memset(tiny_bad, 0xFFU, sizeof tiny_bad);
        tiny_bad[0] = 0xFFU;
        tiny_bad[1] = 0xF8U;
        tiny_bad[2] = 0x00U; /* invalid bs_code == 0 */
        cur = tiny_bad;
        left = sizeof tiny_bad;
        r = flac_decode(&cur, &left, pcm_blk, PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS, &info);
        assert(r == AUDIO_DEC_NEED_INPUT && left == 0U);
        /* At EOF, flac_finish() ignores fill target and rejects the corrupt trailing data. */
        r = flac_finish(pcm_blk, PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS, &info);
        assert(r == AUDIO_DEC_CORRUPT);
    }
}

int main(void)
{
    test_constant_and_fixed_mono();
    test_lpc_and_midside_stereo();
    test_errors();
    test_seek_resync_and_boot_resume();
    test_trailing_blob_after_total_samples();
    test_24bit_lpc_and_seek_fill_target();
    puts("PASS: FLAC STREAMINFO, CONSTANT, FIXED, LPC, VERBATIM, mid-side, CRC-8/16, seek/resync, 24-bit, and errors");
    return 0;
}
