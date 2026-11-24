#include "ui_artwork.h"
#include <string.h>
#include "src/libs/lodepng/lodepng.h"
#include "src/libs/tjpgd/tjpgd.h"

typedef struct {
    const uint8_t *data;
    size_t bytes;
    size_t position;
    lv_draw_buf_t *output;
    uint8_t sample_shift;
} JpegInput;

#ifdef __ICCARM__
#pragma location = ".sdram"
__no_init
#endif
static uint8_t jpeg_workspace[6144];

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

lv_draw_buf_t *ui_artwork_decode(const TrackMetadata *metadata, uint32_t *error)
{
    lv_draw_buf_t *output = NULL;
    uint32_t maximum = metadata->picture_format == METADATA_JPEG ?
                       METADATA_JPEG_MAX_SIZE : METADATA_IMAGE_MAX_SIZE;
    *error = 0;
    if (metadata->picture_result != METADATA_READY || metadata->picture_width == 0 ||
        metadata->picture_height == 0 || metadata->picture_width > maximum ||
        metadata->picture_height > maximum ||
        metadata->picture_bytes > METADATA_PICTURE_CAPACITY) {
        *error = 1;
        return NULL;
    }
    if (metadata->picture_format == METADATA_PNG) {
        LodePNGState state;
        unsigned int width = 0, height = 0;
        unsigned char *decoded = NULL;
        lodepng_state_init(&state);
        state.info_raw.colortype = LCT_RGBA;
        state.info_raw.bitdepth = 8;
        state.decoder.zlibsettings.max_output_size =
            ((size_t)metadata->picture_width * 4U + 16U) * metadata->picture_height + 65536U;
        *error = lodepng_decode(&decoded, &width, &height, &state,
                                metadata->picture, metadata->picture_bytes);
        lodepng_state_cleanup(&state);
        /* The pinned LVGL LodePNG port returns a draw buffer, not raw pixel memory. */
        output = (lv_draw_buf_t *)decoded;
        if (*error == 0 && output != NULL &&
            width == metadata->picture_width && height == metadata->picture_height) {
            uint32_t y;
            for (y = 0; y < height; ++y) {
                uint32_t x;
                uint8_t *row = output->data + y * output->header.stride;
                for (x = 0; x < width; ++x) {
                    uint8_t red = row[x * 4U];
                    row[x * 4U] = row[x * 4U + 2U];
                    row[x * 4U + 2U] = red;
                }
            }
            return output;
        }
        if (*error == 0) {
            *error = 1;
        }
    } else if (metadata->picture_format == METADATA_JPEG) {
        JDEC decoder;
        JpegInput input = {metadata->picture, metadata->picture_bytes, 0, NULL, 0};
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
                if (result == JDR_OK) {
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
    return NULL;
}
