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

#define AMBIENT_BACKDROP_MAX_PIXELS (UI_AMBIENT_BACKDROP_W * UI_AMBIENT_BACKDROP_H)

#ifdef __ICCARM__
#pragma location = ".sdram"
__no_init
#endif
static uint8_t jpeg_workspace[6144];
#ifdef __ICCARM__
#pragma location = ".sdram"
__no_init
#endif
static uint8_t ambient_rgb_scratch[AMBIENT_BACKDROP_MAX_PIXELS * 3U];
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

static uint32_t isqrt32(uint32_t value)
{
    uint32_t bit = 1U << 30;
    uint32_t result = 0U;
    while (bit > value) {
        bit >>= 2;
    }
    while (bit != 0U) {
        if (value >= result + bit) {
            value -= result + bit;
            result = (result >> 1) + bit;
        } else {
            result >>= 1;
        }
        bit >>= 2;
    }
    return result;
}

static uint32_t pack_rgb(uint32_t r, uint32_t g, uint32_t b)
{
    if (r > 255U) r = 255U;
    if (g > 255U) g = 255U;
    if (b > 255U) b = 255U;
    return (r << 16) | (g << 8) | b;
}

static uint32_t mix_rgb(uint32_t base_hex, uint32_t target_hex, uint32_t weight256)
{
    uint32_t inv = 256U - weight256;
    uint32_t r = (((base_hex >> 16) & 0xFFU) * inv + ((target_hex >> 16) & 0xFFU) * weight256) >> 8;
    uint32_t g = (((base_hex >> 8) & 0xFFU) * inv + ((target_hex >> 8) & 0xFFU) * weight256) >> 8;
    uint32_t b = ((base_hex & 0xFFU) * inv + (target_hex & 0xFFU) * weight256) >> 8;
    return pack_rgb(r, g, b);
}

void ui_artwork_default_palette(UiArtworkPalette *out)
{
    if (out == NULL) {
        return;
    }
    out->accent = 0x36DCC8U;
    out->accent_deep = 0x168A96U;
    out->accent_glow = 0x86F6E8U;
    out->on_accent = 0x061A20U;
    out->surface_tint = 0x142636U;
    out->surface_deep = 0x0C1622U;
    out->border_tint = 0x264B62U;
    out->valid = false;
}

void ui_artwork_extract_palette(const lv_draw_buf_t *buf, UiArtworkPalette *out)
{
    uint32_t bin_weight[12];
    uint32_t bin_r[12];
    uint32_t bin_g[12];
    uint32_t bin_b[12];
    uint32_t w;
    uint32_t h;
    uint32_t step_x;
    uint32_t step_y;
    uint32_t x;
    uint32_t y;
    uint32_t best_bin = 0U;
    uint32_t best_weight = 0U;
    uint32_t i;

    if (out == NULL) {
        return;
    }
    ui_artwork_default_palette(out);
    if (buf == NULL || buf->data == NULL ||
        buf->header.w == 0U || buf->header.h == 0U ||
        buf->header.cf != LV_COLOR_FORMAT_ARGB8888) {
        return;
    }

    memset(bin_weight, 0, sizeof bin_weight);
    memset(bin_r, 0, sizeof bin_r);
    memset(bin_g, 0, sizeof bin_g);
    memset(bin_b, 0, sizeof bin_b);

    w = buf->header.w;
    h = buf->header.h;
    step_x = w > 32U ? (w / 32U) : 1U;
    step_y = h > 32U ? (h / 32U) : 1U;

    for (y = 0U; y < h; y += step_y) {
        const uint8_t *row = buf->data + (size_t)y * buf->header.stride;
        for (x = 0U; x < w; x += step_x) {
            const uint8_t *px = row + (size_t)x * 4U;
            uint32_t b = px[0];
            uint32_t g = px[1];
            uint32_t r = px[2];
            uint32_t a = px[3];
            uint32_t max_c;
            uint32_t min_c;
            uint32_t delta;
            uint32_t sat;
            int32_t hue;
            uint32_t bin;
            uint32_t weight;

            if (a < 128U) {
                continue;
            }
            max_c = r > g ? (r > b ? r : b) : (g > b ? g : b);
            min_c = r < g ? (r < b ? r : b) : (g < b ? g : b);
            delta = max_c - min_c;
            if (max_c < 36U || (max_c > 246U && delta < 16U) || delta == 0U) {
                continue;
            }
            sat = (delta * 255U) / max_c;
            if (sat < 36U) {
                continue;
            }
            if (max_c == r) {
                hue = (((int32_t)g - (int32_t)b) * 60) / (int32_t)delta;
                if (hue < 0) {
                    hue += 360;
                }
            } else if (max_c == g) {
                hue = 120 + (((int32_t)b - (int32_t)r) * 60) / (int32_t)delta;
            } else {
                hue = 240 + (((int32_t)r - (int32_t)g) * 60) / (int32_t)delta;
            }
            bin = (uint32_t)((hue + 15) / 30) % 12U;
            weight = (sat * sat) / 64U + 1U;
            if (max_c < 64U) {
                weight = (weight + 1U) / 2U;
            }
            bin_weight[bin] += weight;
            bin_r[bin] += r * weight;
            bin_g[bin] += g * weight;
            bin_b[bin] += b * weight;
        }
    }

    for (i = 0U; i < 12U; ++i) {
        if (bin_weight[i] > best_weight) {
            best_weight = bin_weight[i];
            best_bin = i;
        }
    }
    if (best_weight == 0U) {
        return;
    }

    {
        uint32_t ar = bin_r[best_bin] / best_weight;
        uint32_t ag = bin_g[best_bin] / best_weight;
        uint32_t ab = bin_b[best_bin] / best_weight;
        uint32_t max_c = ar > ag ? (ar > ab ? ar : ab) : (ag > ab ? ag : ab);
        uint32_t min_c = ar < ag ? (ar < ab ? ar : ab) : (ag < ab ? ag : ab);
        uint32_t luma;
        uint32_t accent;

        /* Normalize dark dominant hues so accents always shine on obsidian dark. */
        if (max_c > 0U && max_c < 224U) {
            uint32_t scale = (224U * 256U) / max_c;
            ar = (ar * scale) >> 8;
            ag = (ag * scale) >> 8;
            ab = (ab * scale) >> 8;
            if (ar > 255U) ar = 255U;
            if (ag > 255U) ag = 255U;
            if (ab > 255U) ab = 255U;
        }
        /* Keep chroma crisp without clipping into muddy grays. */
        max_c = ar > ag ? (ar > ab ? ar : ab) : (ag > ab ? ag : ab);
        min_c = ar < ag ? (ar < ab ? ar : ab) : (ag < ab ? ag : ab);
        if (max_c > min_c && (max_c - min_c) < 96U) {
            uint32_t mid = (max_c + min_c) / 2U;
            int32_t dr = ((int32_t)ar - (int32_t)mid) * 5 / 4;
            int32_t dg = ((int32_t)ag - (int32_t)mid) * 5 / 4;
            int32_t db = ((int32_t)ab - (int32_t)mid) * 5 / 4;
            int32_t nr = (int32_t)mid + dr;
            int32_t ng = (int32_t)mid + dg;
            int32_t nb = (int32_t)mid + db;
            ar = nr < 0 ? 0U : (nr > 255 ? 255U : (uint32_t)nr);
            ag = ng < 0 ? 0U : (ng > 255 ? 255U : (uint32_t)ng);
            ab = nb < 0 ? 0U : (nb > 255 ? 255U : (uint32_t)nb);
        }

        accent = pack_rgb(ar, ag, ab);
        luma = (ar * 77U + ag * 150U + ab * 29U) >> 8;
        /* Lift deep cobalt/violet hues whose pure RGB luma sits low on dark screens. */
        if (luma < 118U) {
            uint32_t lift = ((118U - luma) * 2U);
            if (lift > 110U) lift = 110U;
            accent = mix_rgb(accent, 0xEDF4FFU, lift);
            ar = (accent >> 16) & 0xFFU;
            ag = (accent >> 8) & 0xFFU;
            ab = accent & 0xFFU;
            luma = (ar * 77U + ag * 150U + ab * 29U) >> 8;
        }

        out->accent = accent;
        out->accent_deep = mix_rgb(accent, 0x08101AU, 96U);
        out->accent_glow = mix_rgb(accent, 0xFFFFFFU, 96U);
        out->on_accent = luma >= 148U ? 0x071119U : 0xF5F8FCU;
        out->surface_tint = mix_rgb(0x111A26U, accent, 54U);
        out->surface_deep = mix_rgb(0x090F17U, accent, 20U);
        out->border_tint = mix_rgb(0x223347U, accent, 96U);
        out->valid = true;
    }
}

void ui_artwork_lerp_palette(const UiArtworkPalette *from, const UiArtworkPalette *to,
                             uint32_t t256, UiArtworkPalette *out)
{
    uint32_t ease;
    if (out == NULL) {
        return;
    }
    if (from == NULL && to == NULL) {
        ui_artwork_default_palette(out);
        return;
    }
    if (from == NULL || t256 >= 256U) {
        *out = *to;
        return;
    }
    if (to == NULL || t256 == 0U) {
        *out = *from;
        return;
    }
    /* Fixed-point cubic smoothstep: 3*t^2 - 2*t^3 on [0..256]. */
    ease = (t256 * t256 * (768U - 2U * t256) + 32768U) >> 16;
    out->accent = mix_rgb(from->accent, to->accent, ease);
    out->accent_deep = mix_rgb(from->accent_deep, to->accent_deep, ease);
    out->accent_glow = mix_rgb(from->accent_glow, to->accent_glow, ease);
    out->on_accent = mix_rgb(from->on_accent, to->on_accent, ease);
    out->surface_tint = mix_rgb(from->surface_tint, to->surface_tint, ease);
    out->surface_deep = mix_rgb(from->surface_deep, to->surface_deep, ease);
    out->border_tint = mix_rgb(from->border_tint, to->border_tint, ease);
    out->valid = ease >= 128U ? to->valid : from->valid;
}

void ui_artwork_apply_rounded_mask(lv_draw_buf_t *buf, uint32_t radius_px)
{
    uint32_t w;
    uint32_t h;
    uint32_t max_r;
    uint32_t r;
    uint32_t r4;
    uint32_t inner4;
    uint32_t outer4;
    uint32_t y;

    if (buf == NULL || buf->data == NULL ||
        buf->header.cf != LV_COLOR_FORMAT_ARGB8888 ||
        buf->header.w < 16U || buf->header.h < 16U ||
        radius_px < 2U) {
        return;
    }

    w = buf->header.w;
    h = buf->header.h;
    max_r = (w < h ? w : h) / 4U;
    r = radius_px > max_r ? max_r : radius_px;
    if (r < 2U) {
        return;
    }

    r4 = r * 4U;
    inner4 = r4 - 2U;
    outer4 = r4 + 2U;

    for (y = 0U; y < r; ++y) {
        uint32_t dy4 = r4 - (y * 4U + 2U);
        uint32_t dy4_sq = dy4 * dy4;
        uint8_t *top_row = buf->data + (size_t)y * buf->header.stride;
        uint8_t *bot_row = buf->data + (size_t)(h - 1U - y) * buf->header.stride;
        uint32_t x;
        for (x = 0U; x < r; ++x) {
            uint32_t dx4 = r4 - (x * 4U + 2U);
            uint32_t dist4 = isqrt32(dx4 * dx4 + dy4_sq);
            uint32_t cov;
            if (dist4 <= inner4) {
                break;
            }
            cov = dist4 >= outer4 ? 0U : ((outer4 - dist4) * 255U) / 4U;
            {
                uint8_t *tl = top_row + (size_t)x * 4U;
                uint8_t *tr = top_row + (size_t)(w - 1U - x) * 4U;
                uint8_t *bl = bot_row + (size_t)x * 4U;
                uint8_t *br = bot_row + (size_t)(w - 1U - x) * 4U;
                tl[3] = (uint8_t)(((uint32_t)tl[3] * cov) / 255U);
                tr[3] = (uint8_t)(((uint32_t)tr[3] * cov) / 255U);
                bl[3] = (uint8_t)(((uint32_t)bl[3] * cov) / 255U);
                br[3] = (uint8_t)(((uint32_t)br[3] * cov) / 255U);
            }
        }
    }
}

bool ui_artwork_make_ambient_backdrop(const lv_draw_buf_t *src, uint16_t *dst_rgb565,
                                      uint32_t dst_w, uint32_t dst_h)
{
    uint32_t src_w;
    uint32_t src_h;
    uint32_t dy;

    if (src == NULL || src->data == NULL || dst_rgb565 == NULL ||
        src->header.cf != LV_COLOR_FORMAT_ARGB8888 ||
        src->header.w == 0U || src->header.h == 0U ||
        src->header.stride < src->header.w * 4U ||
        dst_w == 0U || dst_h == 0U ||
        dst_w > AMBIENT_BACKDROP_MAX_PIXELS ||
        dst_h > AMBIENT_BACKDROP_MAX_PIXELS ||
        (uint64_t)dst_w * (uint64_t)dst_h > AMBIENT_BACKDROP_MAX_PIXELS) {
        return false;
    }

    src_w = src->header.w;
    src_h = src->header.h;

    for (dy = 0U; dy < dst_h; ++dy) {
        uint32_t sy0 = (uint32_t)(((uint64_t)dy * src_h) / dst_h);
        uint32_t sy1 = (uint32_t)(((uint64_t)(dy + 1U) * src_h) / dst_h);
        uint32_t dx;
        if (sy1 <= sy0) {
            sy1 = sy0 + 1U;
        }
        if (sy1 > src_h) {
            sy1 = src_h;
        }
        for (dx = 0U; dx < dst_w; ++dx) {
            uint32_t sx0 = (uint32_t)(((uint64_t)dx * src_w) / dst_w);
            uint32_t sx1 = (uint32_t)(((uint64_t)(dx + 1U) * src_w) / dst_w);
            uint32_t sum_r = 0U;
            uint32_t sum_g = 0U;
            uint32_t sum_b = 0U;
            uint32_t count = 0U;
            uint32_t sy;
            uint8_t *out_px;
            if (sx1 <= sx0) {
                sx1 = sx0 + 1U;
            }
            if (sx1 > src_w) {
                sx1 = src_w;
            }
            for (sy = sy0; sy < sy1; ++sy) {
                const uint8_t *row = src->data + (size_t)sy * src->header.stride;
                uint32_t sx;
                for (sx = sx0; sx < sx1; ++sx) {
                    /* LVGL ARGB8888 little-endian byte order: B, G, R, A. */
                    const uint8_t *px = row + (size_t)sx * 4U;
                    uint32_t a = px[3];
                    if (a == 255U) {
                        sum_b += px[0];
                        sum_g += px[1];
                        sum_r += px[2];
                    } else if (a > 0U) {
                        sum_b += ((uint32_t)px[0] * a) / 255U;
                        sum_g += ((uint32_t)px[1] * a) / 255U;
                        sum_r += ((uint32_t)px[2] * a) / 255U;
                    }
                    count++;
                }
            }
            out_px = ambient_rgb_scratch + ((size_t)dy * dst_w + dx) * 3U;
            if (count > 0U) {
                out_px[0] = (uint8_t)(((sum_r / count) * 72U) >> 8);
                out_px[1] = (uint8_t)(((sum_g / count) * 72U) >> 8);
                out_px[2] = (uint8_t)(((sum_b / count) * 72U) >> 8);
            } else {
                out_px[0] = 0U;
                out_px[1] = 0U;
                out_px[2] = 0U;
            }
        }
    }

    for (dy = 0U; dy < dst_h; ++dy) {
        uint32_t dx;
        for (dx = 0U; dx < dst_w; ++dx) {
            uint32_t acc_r = 0U;
            uint32_t acc_g = 0U;
            uint32_t acc_b = 0U;
            int32_t ky;
            for (ky = -1; ky <= 1; ++ky) {
                int32_t ny = (int32_t)dy + ky;
                int32_t kx;
                if (ny < 0) {
                    ny = 0;
                } else if ((uint32_t)ny >= dst_h) {
                    ny = (int32_t)(dst_h - 1U);
                }
                for (kx = -1; kx <= 1; ++kx) {
                    int32_t nx = (int32_t)dx + kx;
                    const uint8_t *tap;
                    if (nx < 0) {
                        nx = 0;
                    } else if ((uint32_t)nx >= dst_w) {
                        nx = (int32_t)(dst_w - 1U);
                    }
                    tap = ambient_rgb_scratch +
                          ((size_t)(uint32_t)ny * dst_w + (uint32_t)nx) * 3U;
                    acc_r += tap[0];
                    acc_g += tap[1];
                    acc_b += tap[2];
                }
            }
            {
                uint32_t r = acc_r / 9U;
                uint32_t g = acc_g / 9U;
                uint32_t b = acc_b / 9U;
                dst_rgb565[(size_t)dy * dst_w + dx] =
                    (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
            }
        }
    }

    return true;
}

bool ui_artwork_upscale_backdrop(const uint16_t *src_rgb565, uint32_t src_w, uint32_t src_h,
                                 uint16_t *dst_rgb565, uint32_t dst_stride_px,
                                 uint32_t dst_w, uint32_t dst_h,
                                 uint32_t bg_hex, uint8_t opa)
{
    uint32_t bg_r;
    uint32_t bg_g;
    uint32_t bg_b;
    uint32_t inv_a;
    uint32_t dy;

    if (src_rgb565 == NULL || dst_rgb565 == NULL ||
        src_w == 0U || src_h == 0U || dst_w == 0U || dst_h == 0U ||
        dst_stride_px < dst_w) {
        return false;
    }

    bg_r = (bg_hex >> 16) & 0xFFU;
    bg_g = (bg_hex >> 8) & 0xFFU;
    bg_b = bg_hex & 0xFFU;
    inv_a = 255U - (uint32_t)opa;

    for (dy = 0U; dy < dst_h; ++dy) {
        uint32_t sy_q8 = (src_h > 1U && dst_h > 1U)
                             ? (uint32_t)(((uint64_t)dy * (uint64_t)(src_h - 1U) * 256ULL) /
                                          (uint64_t)(dst_h - 1U))
                             : 0U;
        uint32_t sy0 = sy_q8 >> 8;
        uint32_t sy1 = (sy0 + 1U < src_h) ? (sy0 + 1U) : (src_h - 1U);
        uint32_t fy = sy_q8 & 0xFFU;
        uint32_t ify = 256U - fy;
        const uint16_t *row0 = src_rgb565 + (size_t)sy0 * src_w;
        const uint16_t *row1 = src_rgb565 + (size_t)sy1 * src_w;
        uint16_t *dst_row = dst_rgb565 + (size_t)dy * dst_stride_px;
        uint32_t dx;

        for (dx = 0U; dx < dst_w; ++dx) {
            uint32_t sx_q8 = (src_w > 1U && dst_w > 1U)
                                 ? (uint32_t)(((uint64_t)dx * (uint64_t)(src_w - 1U) * 256ULL) /
                                              (uint64_t)(dst_w - 1U))
                                 : 0U;
            uint32_t sx0 = sx_q8 >> 8;
            uint32_t sx1 = (sx0 + 1U < src_w) ? (sx0 + 1U) : (src_w - 1U);
            uint32_t fx = sx_q8 & 0xFFU;
            uint32_t ifx = 256U - fx;
            uint16_t p00 = row0[sx0];
            uint16_t p10 = row0[sx1];
            uint16_t p01 = row1[sx0];
            uint16_t p11 = row1[sx1];
            uint32_t w00 = (ifx * ify) >> 8;
            uint32_t w10 = (fx * ify) >> 8;
            uint32_t w01 = (ifx * fy) >> 8;
            uint32_t w11 = 256U - w00 - w10 - w01;
            uint32_t r = ((((p00 >> 11) & 0x1FU) * w00 +
                           ((p10 >> 11) & 0x1FU) * w10 +
                           ((p01 >> 11) & 0x1FU) * w01 +
                           ((p11 >> 11) & 0x1FU) * w11) >> 5) & 0xFFU;
            uint32_t g = ((((p00 >> 5) & 0x3FU) * w00 +
                           ((p10 >> 5) & 0x3FU) * w10 +
                           ((p01 >> 5) & 0x3FU) * w01 +
                           ((p11 >> 5) & 0x3FU) * w11) >> 6) & 0xFFU;
            uint32_t b = (((p00 & 0x1FU) * w00 +
                           (p10 & 0x1FU) * w10 +
                           (p01 & 0x1FU) * w01 +
                           (p11 & 0x1FU) * w11) >> 5) & 0xFFU;
            r = (r * (uint32_t)opa + bg_r * inv_a + 127U) / 255U;
            g = (g * (uint32_t)opa + bg_g * inv_a + 127U) / 255U;
            b = (b * (uint32_t)opa + bg_b * inv_a + 127U) / 255U;
            dst_row[dx] = (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
        }
    }
    return true;
}

lv_draw_buf_t *ui_artwork_downscale_cover(const lv_draw_buf_t *src, uint32_t max_side)
{
    uint32_t src_w;
    uint32_t src_h;
    uint32_t longest;
    uint32_t dst_w;
    uint32_t dst_h;
    lv_draw_buf_t *out;
    uint32_t dy;

    if (src == NULL || src->data == NULL ||
        src->header.cf != LV_COLOR_FORMAT_ARGB8888 ||
        src->header.w == 0U || src->header.h == 0U ||
        src->header.stride < src->header.w * 4U ||
        max_side == 0U) {
        return NULL;
    }

    src_w = src->header.w;
    src_h = src->header.h;
    longest = src_w > src_h ? src_w : src_h;
    if (longest <= max_side) {
        dst_w = src_w;
        dst_h = src_h;
    } else if (src_w >= src_h) {
        dst_w = max_side;
        dst_h = (uint32_t)(((uint64_t)src_h * max_side + (src_w / 2U)) / src_w);
        if (dst_h == 0U) {
            dst_h = 1U;
        }
    } else {
        dst_h = max_side;
        dst_w = (uint32_t)(((uint64_t)src_w * max_side + (src_h / 2U)) / src_h);
        if (dst_w == 0U) {
            dst_w = 1U;
        }
    }

    out = lv_draw_buf_create(dst_w, dst_h, LV_COLOR_FORMAT_ARGB8888, LV_STRIDE_AUTO);
    if (out == NULL) {
        return NULL;
    }

    if (dst_w == src_w && dst_h == src_h) {
        for (dy = 0U; dy < dst_h; ++dy) {
            memcpy(out->data + (size_t)dy * out->header.stride,
                   src->data + (size_t)dy * src->header.stride,
                   (size_t)dst_w * 4U);
        }
        return out;
    }

    for (dy = 0U; dy < dst_h; ++dy) {
        uint32_t sy0 = (uint32_t)(((uint64_t)dy * src_h) / dst_h);
        uint32_t sy1 = (uint32_t)(((uint64_t)(dy + 1U) * src_h) / dst_h);
        uint8_t *dst_row = out->data + (size_t)dy * out->header.stride;
        uint32_t dx;
        if (sy1 <= sy0) {
            sy1 = sy0 + 1U;
        }
        if (sy1 > src_h) {
            sy1 = src_h;
        }
        for (dx = 0U; dx < dst_w; ++dx) {
            uint32_t sx0 = (uint32_t)(((uint64_t)dx * src_w) / dst_w);
            uint32_t sx1 = (uint32_t)(((uint64_t)(dx + 1U) * src_w) / dst_w);
            uint32_t sum_b = 0U;
            uint32_t sum_g = 0U;
            uint32_t sum_r = 0U;
            uint32_t sum_a = 0U;
            uint32_t count = 0U;
            uint32_t sy;
            uint8_t *dst_px = dst_row + (size_t)dx * 4U;
            if (sx1 <= sx0) {
                sx1 = sx0 + 1U;
            }
            if (sx1 > src_w) {
                sx1 = src_w;
            }
            for (sy = sy0; sy < sy1; ++sy) {
                const uint8_t *srow = src->data + (size_t)sy * src->header.stride;
                uint32_t sx;
                for (sx = sx0; sx < sx1; ++sx) {
                    const uint8_t *spx = srow + (size_t)sx * 4U;
                    sum_b += spx[0];
                    sum_g += spx[1];
                    sum_r += spx[2];
                    sum_a += spx[3];
                    count++;
                }
            }
            if (count > 0U) {
                dst_px[0] = (uint8_t)(sum_b / count);
                dst_px[1] = (uint8_t)(sum_g / count);
                dst_px[2] = (uint8_t)(sum_r / count);
                dst_px[3] = (uint8_t)(sum_a / count);
            } else {
                dst_px[0] = 0U;
                dst_px[1] = 0U;
                dst_px[2] = 0U;
                dst_px[3] = 255U;
            }
        }
    }

    return out;
}
