#include "ui_artwork.h"
#include <string.h>
#include "src/libs/lodepng/lodepng.h"
#include "src/libs/tjpgd/tjpgd.h"

typedef struct {
    const uint8_t *data;
    size_t bytes;
    size_t position;
    lv_draw_buf_t *output;
    uint32_t mcu_count;
    uint8_t sample_shift;
} JpegInput;

#ifdef __ICCARM__
#pragma location = ".sdram"
__no_init
#endif
static uint8_t jpeg_workspace[6144];
static void *png_front_runway;
static size_t png_scan_reserve;
static UiArtworkYield active_yield;
static void *active_yield_context;
static bool decode_cancelled;

#ifdef __ICCARM__
#pragma optimize=no_inline
#endif
static bool check_yield(void)
{
    if (decode_cancelled) {
        return false;
    }
    if (active_yield != NULL && png_front_runway == NULL) {
        if (!active_yield(active_yield_context)) {
            decode_cancelled = true;
            return false;
        }
    }
    return true;
}

void *lodepng_malloc(size_t size);
void *lodepng_realloc(void *ptr, size_t new_size);
void lodepng_free(void *ptr);

void *lodepng_malloc(size_t size)
{
    if (!check_yield() || size > LODEPNG_MAX_ALLOC) {
        return NULL;
    }
    return lv_malloc(size);
}

void *lodepng_realloc(void *ptr, size_t new_size)
{
    if (!check_yield() || new_size > LODEPNG_MAX_ALLOC) {
        return NULL;
    }
    return lv_realloc(ptr, new_size);
}

void lodepng_free(void *ptr)
{
    lv_free(ptr);
    (void)check_yield();
}

static unsigned png_zlib(unsigned char **out, size_t *outsize,
                         const unsigned char *in, size_t insize,
                         const LodePNGDecompressSettings *settings)
{
    LodePNGDecompressSettings local = *settings;
    void *small_bin;
    void *fence;
    unsigned result;
    if (png_front_runway != NULL) {
        lv_free(png_front_runway);
        png_front_runway = NULL;
    }
    small_bin = lv_malloc(65536U);
    fence = lv_malloc(64U);
    *out = lv_malloc(png_scan_reserve);
    if (small_bin != NULL) {
        lv_free(small_bin);
    }
    local.custom_zlib = NULL;
    result = lodepng_zlib_decompress(out, outsize, in, insize, &local);
    if (fence != NULL) {
        lv_free(fence);
    }
    return result;
}

static size_t jpeg_read(JDEC *decoder, uint8_t *data, size_t bytes)
{
    JpegInput *input = decoder->device;
    if (bytes > input->bytes - input->position) {
        bytes = input->bytes - input->position;
    }
    if (data != NULL) {
        memcpy(data, input->data + input->position, bytes);
    }
    input->position += bytes;
    return bytes;
}

static int jpeg_output(JDEC *decoder, void *pixels, JRECT *area)
{
    JpegInput *input = decoder->device;
    const uint8_t *source = pixels;
    uint32_t sample_mask = (1U << input->sample_shift) - 1U;
    uint32_t y;
    if (area->right >= decoder->width || area->bottom >= decoder->height ||
        area->left > area->right || area->top > area->bottom) {
        return 0;
    }
    if ((++input->mcu_count & 15U) == 0U && !check_yield()) {
        return 0;
    }
    for (y = area->top; y <= area->bottom; ++y) {
        uint32_t x;
        for (x = area->left; x <= area->right; ++x) {
            if (((x | y) & sample_mask) == 0) {
                uint8_t *destination = input->output->data +
                    (y >> input->sample_shift) * input->output->header.stride +
                    (x >> input->sample_shift) * 4U;
                /* The pinned Tjpgd port emits BGR888, matching LVGL's byte order. */
                destination[0] = source[0];
                destination[1] = source[1];
                destination[2] = source[2];
                destination[3] = 255;
            }
            source += 3;
        }
    }
    return 1;
}

lv_draw_buf_t *ui_artwork_decode(const TrackMetadata *metadata, uint32_t *error,
                                 UiArtworkYield yield, void *context)
{
    lv_draw_buf_t *output = NULL;
    uint32_t maximum = metadata->picture_format == METADATA_JPEG ?
                       METADATA_JPEG_MAX_SIZE : METADATA_PNG_MAX_SIZE;
    *error = 0;
    if (metadata->picture_result != METADATA_READY || metadata->picture_width == 0 ||
        metadata->picture_height == 0 || metadata->picture_width > maximum ||
        metadata->picture_height > maximum ||
        metadata->picture_bytes > METADATA_PICTURE_CAPACITY) {
        *error = 1;
        return NULL;
    }
    active_yield = yield;
    active_yield_context = context;
    decode_cancelled = false;
    if (metadata->picture_format == METADATA_PNG) {
        LodePNGState state;
        unsigned int width = 0, height = 0;
        unsigned char *decoded = NULL;
        /* Pin IDAT at the top of the LVGL pool so scanlines and decoded buffers keep a single contiguous region. */
        {
            size_t raw_bytes = ((size_t)metadata->picture_width * 4U + 1U) * metadata->picture_height;
            size_t idat_need = (size_t)metadata->picture_bytes + 131072U;
            size_t target = LV_MEM_SIZE > idat_need + 262144U ?
                            LV_MEM_SIZE - idat_need - 262144U : 0U;
            size_t min_runway;
            png_scan_reserve = raw_bytes + (raw_bytes >> 1U) + 65536U;
            min_runway = png_scan_reserve > 1048576U ? png_scan_reserve : 1048576U;
            png_front_runway = NULL;
            while (target >= min_runway) {
                void *idat_probe;
                png_front_runway = lv_malloc(target);
                if (png_front_runway != NULL) {
                    idat_probe = lv_malloc(idat_need);
                    if (idat_probe != NULL) {
                        lv_free(idat_probe);
                        break;
                    }
                    lv_free(png_front_runway);
                    png_front_runway = NULL;
                }
                target -= 65536U;
            }
        }
        lodepng_state_init(&state);
        state.info_raw.colortype = LCT_RGBA;
        state.info_raw.bitdepth = 8;
        state.decoder.zlibsettings.custom_zlib = png_zlib;
        state.decoder.zlibsettings.max_output_size =
            ((size_t)metadata->picture_width * 4U + 16U) * metadata->picture_height + 65536U;
        *error = lodepng_decode(&decoded, &width, &height, &state,
                                metadata->picture, metadata->picture_bytes);
        lodepng_state_cleanup(&state);
        if (png_front_runway != NULL) {
            lv_free(png_front_runway);
            png_front_runway = NULL;
        }
        /* The pinned LVGL LodePNG port returns a draw buffer, not raw pixel memory. */
        output = (lv_draw_buf_t *)decoded;
        if (!decode_cancelled && *error == 0 && output != NULL &&
            width == metadata->picture_width && height == metadata->picture_height) {
            uint32_t step = 1U;
            uint32_t y;
            while ((width + step - 1U) / step > METADATA_IMAGE_MAX_SIZE ||
                   (height + step - 1U) / step > METADATA_IMAGE_MAX_SIZE) {
                step <<= 1;
            }
            if (step == 1U) {
                for (y = 0; y < height; ++y) {
                    uint32_t x;
                    uint8_t *row = output->data + y * output->header.stride;
                    for (x = 0; x < width; ++x) {
                        uint8_t red = row[x * 4U];
                        row[x * 4U] = row[x * 4U + 2U];
                        row[x * 4U + 2U] = red;
                    }
                    if ((y & 31U) == 31U && !check_yield()) {
                        break;
                    }
                }
                if (!decode_cancelled) {
                    active_yield = NULL;
                    active_yield_context = NULL;
                    return output;
                }
            } else {
                uint32_t sampled_w = (width + step - 1U) / step;
                uint32_t sampled_h = (height + step - 1U) / step;
                lv_draw_buf_t *sampled = lv_draw_buf_create(sampled_w, sampled_h,
                                                            LV_COLOR_FORMAT_ARGB8888, LV_STRIDE_AUTO);
                if (sampled == NULL) {
                    *error = 83U;
                    lv_draw_buf_destroy(output);
                    active_yield = NULL;
                    active_yield_context = NULL;
                    return NULL;
                }
                for (y = 0; y < sampled_h; ++y) {
                    uint32_t x;
                    const uint8_t *src_row = output->data + (size_t)(y * step) * output->header.stride;
                    uint8_t *dst_row = sampled->data + (size_t)y * sampled->header.stride;
                    for (x = 0; x < sampled_w; ++x) {
                        const uint8_t *src = src_row + (size_t)(x * step) * 4U;
                        uint8_t *dst = dst_row + (size_t)x * 4U;
                        dst[0] = src[2];
                        dst[1] = src[1];
                        dst[2] = src[0];
                        dst[3] = src[3];
                    }
                    if ((y & 31U) == 31U && !check_yield()) {
                        break;
                    }
                }
                lv_draw_buf_destroy(output);
                output = NULL;
                if (!decode_cancelled) {
                    active_yield = NULL;
                    active_yield_context = NULL;
                    return sampled;
                }
                lv_draw_buf_destroy(sampled);
            }
        }
        if (*error == 0) {
            *error = 1;
        }
    } else if (metadata->picture_format == METADATA_JPEG) {
        JDEC decoder;
        JpegInput input = {metadata->picture, metadata->picture_bytes, 0, NULL, 0, 0};
        JRESULT result = jd_prepare(&decoder, jpeg_read, jpeg_workspace, sizeof jpeg_workspace, &input);
        if (result == JDR_OK && decoder.width == metadata->picture_width &&
            decoder.height == metadata->picture_height) {
            uint32_t step = 1;
            uint32_t width;
            uint32_t height;
            /* Sample MCU output because scaling is disabled in the pinned decoder. */
            while ((decoder.width + step - 1U) / step > METADATA_IMAGE_MAX_SIZE ||
                   (decoder.height + step - 1U) / step > METADATA_IMAGE_MAX_SIZE) {
                step <<= 1;
                input.sample_shift++;
            }
            width = (decoder.width + step - 1U) / step;
            height = (decoder.height + step - 1U) / step;
            output = lv_draw_buf_create(width, height, LV_COLOR_FORMAT_ARGB8888, LV_STRIDE_AUTO);
            if (output != NULL) {
                input.output = output;
                result = jd_decomp(&decoder, jpeg_output, 0);
                if (result == JDR_OK && !decode_cancelled) {
                    active_yield = NULL;
                    active_yield_context = NULL;
                    return output;
                }
            } else {
                result = JDR_MEM1;
            }
        }
        *error = result == JDR_OK ? 1U : (uint32_t)result;
    } else {
        *error = 1;
    }
    if (output != NULL) {
        lv_draw_buf_destroy(output);
    }
    if (decode_cancelled) {
        *error = 0;
    }
    active_yield = NULL;
    active_yield_context = NULL;
    return NULL;
}
