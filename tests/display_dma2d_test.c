#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "board.h"
#include "display.h"
#include "display_dma2d.h"
#include "lvgl.h"
#include "player_ui.h"
#include "src/draw/lv_draw_private.h"
#include "src/core/lv_global.h"

#define TEST_BUF_W 64U
#define TEST_BUF_H 32U
#define REGION5_BASE UINT32_C(0xC0000000)
#define REGION5_END  UINT32_C(0xC0080000)

typedef enum {
    OP_NONE = 0,
    OP_CLEAN,
    OP_DMA2D_WRITE,
    OP_INVALIDATE
} TraceKind;

typedef struct {
    TraceKind kind;
    uintptr_t aligned_addr;
    size_t aligned_bytes;
} TraceEntry;

static TraceEntry trace_log[32];
static size_t trace_count;
static uint32_t mock_dcache_clean_calls;
static uint32_t mock_dcache_inv_calls;
static uint32_t mock_dma2d_ops;
static uint32_t mock_fill_calls;
static uint32_t mock_blit_calls;
static bool force_dma2d_fail;
static uint16_t *last_dst;
static uint32_t last_dst_stride_px;
static const void *last_src;
static uint32_t last_src_stride_px;
static uint32_t last_src_format;
static uint32_t last_w;
static uint32_t last_h;
static uint32_t last_argb;
static uint8_t last_opa;

BOARD_NORETURN void player_ui_assert_at(const char *file, uint32_t line)
{
    fprintf(stderr, "LVGL ASSERT FAILED at %s:%u\n", file != NULL ? file : "?", (unsigned)line);
    abort();
}

void *lodepng_malloc(size_t size);
void *lodepng_realloc(void *ptr, size_t new_size);
void lodepng_free(void *ptr);

void *lodepng_malloc(size_t size)
{
    return malloc(size);
}

void *lodepng_realloc(void *ptr, size_t new_size)
{
    return realloc(ptr, new_size);
}

void lodepng_free(void *ptr)
{
    free(ptr);
}

static void reset_mocks(void)
{
    memset(trace_log, 0, sizeof trace_log);
    trace_count = 0U;
    mock_dcache_clean_calls = 0U;
    mock_dcache_inv_calls = 0U;
    mock_dma2d_ops = 0U;
    mock_fill_calls = 0U;
    mock_blit_calls = 0U;
    force_dma2d_fail = false;
    last_dst = NULL;
    last_dst_stride_px = 0U;
    last_src = NULL;
    last_src_stride_px = 0U;
    last_src_format = 0U;
    last_w = 0U;
    last_h = 0U;
    last_argb = 0U;
    last_opa = 0U;
}

static void trace_push(TraceKind kind, uintptr_t addr, size_t bytes)
{
    if (trace_count < sizeof trace_log / sizeof trace_log[0]) {
        trace_log[trace_count].kind = kind;
        trace_log[trace_count].aligned_addr = addr;
        trace_log[trace_count].aligned_bytes = bytes;
        trace_count++;
    }
}

static bool addr_in_region5(uintptr_t start, size_t bytes)
{
    return start >= (uintptr_t)REGION5_BASE &&
           start < (uintptr_t)REGION5_END &&
           bytes <= (size_t)((uintptr_t)REGION5_END - start);
}

void display_dcache_clean_range(const void *addr, size_t bytes)
{
    uintptr_t start;
    uintptr_t end;
    uintptr_t aligned_start;
    uintptr_t aligned_end;
    if (addr == NULL || bytes == 0U) {
        return;
    }
    start = (uintptr_t)addr;
    if (addr_in_region5(start, bytes)) {
        return;
    }
    aligned_start = start & ~(uintptr_t)31U;
    end = start + bytes;
    aligned_end = (end + 31U) & ~(uintptr_t)31U;
    mock_dcache_clean_calls++;
    trace_push(OP_CLEAN, aligned_start, (size_t)(aligned_end - aligned_start));
}

void display_dcache_invalidate_range(void *addr, size_t bytes)
{
    uintptr_t start;
    uintptr_t end;
    uintptr_t aligned_start;
    uintptr_t aligned_end;
    if (addr == NULL || bytes == 0U) {
        return;
    }
    start = (uintptr_t)addr;
    if (addr_in_region5(start, bytes)) {
        return;
    }
    aligned_start = start & ~(uintptr_t)31U;
    end = start + bytes;
    aligned_end = (end + 31U) & ~(uintptr_t)31U;
    mock_dcache_inv_calls++;
    trace_push(OP_INVALIDATE, aligned_start, (size_t)(aligned_end - aligned_start));
}

static uint16_t ref_pack_rgb565(uint8_t r8, uint8_t g8, uint8_t b8)
{
    return (uint16_t)((((uint16_t)r8 & 0xF8U) << 8U) |
                      (((uint16_t)g8 & 0xFCU) << 3U) |
                      ((uint16_t)b8 >> 3U));
}

static void ref_unpack_rgb565(uint16_t px, uint8_t *r8, uint8_t *g8, uint8_t *b8)
{
    uint32_t r5 = (px >> 11U) & 0x1FU;
    uint32_t g6 = (px >> 5U) & 0x3FU;
    uint32_t b5 = px & 0x1FU;
    *r8 = (uint8_t)((r5 << 3U) | (r5 >> 2U));
    *g8 = (uint8_t)((g6 << 2U) | (g6 >> 4U));
    *b8 = (uint8_t)((b5 << 3U) | (b5 >> 2U));
}

static uint16_t ref_blend_rgb888_over_rgb565(uint8_t fg_r, uint8_t fg_g, uint8_t fg_b,
                                             uint8_t alpha, uint16_t bg_px)
{
    uint8_t bg_r;
    uint8_t bg_g;
    uint8_t bg_b;
    uint32_t inv_a;
    uint8_t out_r;
    uint8_t out_g;
    uint8_t out_b;
    if (alpha == 0U) {
        return bg_px;
    }
    if (alpha >= 253U) {
        return ref_pack_rgb565(fg_r, fg_g, fg_b);
    }
    ref_unpack_rgb565(bg_px, &bg_r, &bg_g, &bg_b);
    inv_a = 255U - alpha;
    out_r = (uint8_t)(((uint32_t)fg_r * alpha + (uint32_t)bg_r * inv_a + 127U) / 255U);
    out_g = (uint8_t)(((uint32_t)fg_g * alpha + (uint32_t)bg_g * inv_a + 127U) / 255U);
    out_b = (uint8_t)(((uint32_t)fg_b * alpha + (uint32_t)bg_b * inv_a + 127U) / 255U);
    return ref_pack_rgb565(out_r, out_g, out_b);
}

static void assert_rgb565_close(uint16_t actual, uint16_t expected)
{
    int32_t ar = (int32_t)((actual >> 11U) & 0x1FU);
    int32_t ag = (int32_t)((actual >> 5U) & 0x3FU);
    int32_t ab = (int32_t)(actual & 0x1FU);
    int32_t er = (int32_t)((expected >> 11U) & 0x1FU);
    int32_t eg = (int32_t)((expected >> 5U) & 0x3FU);
    int32_t eb = (int32_t)(expected & 0x1FU);
    assert(abs(ar - er) <= 1);
    assert(abs(ag - eg) <= 1);
    assert(abs(ab - eb) <= 1);
}

bool display_dma2d_fill_rgb565(uint16_t *dst, uint32_t dst_stride_px,
                               uint32_t width, uint32_t height,
                               uint32_t argb8888_color, uint8_t opa)
{
    size_t dst_span_bytes;
    uint32_t y;
    uint32_t x;
    uint8_t fg_r = (uint8_t)((argb8888_color >> 16U) & 0xFFU);
    uint8_t fg_g = (uint8_t)((argb8888_color >> 8U) & 0xFFU);
    uint8_t fg_b = (uint8_t)(argb8888_color & 0xFFU);

    mock_fill_calls++;
    last_dst = dst;
    last_dst_stride_px = dst_stride_px;
    last_w = width;
    last_h = height;
    last_argb = argb8888_color;
    last_opa = opa;

    if (dst == NULL || width == 0U || height == 0U || dst_stride_px < width) {
        return false;
    }
    if (force_dma2d_fail) {
        return false;
    }

    dst_span_bytes = ((size_t)(height - 1U) * (size_t)dst_stride_px + (size_t)width) * sizeof(uint16_t);
    display_dcache_clean_range(dst, dst_span_bytes);
    trace_push(OP_DMA2D_WRITE, (uintptr_t)dst, dst_span_bytes);

    for (y = 0U; y < height; ++y) {
        uint16_t *row = dst + (size_t)y * dst_stride_px;
        for (x = 0U; x < width; ++x) {
            row[x] = ref_blend_rgb888_over_rgb565(fg_r, fg_g, fg_b, opa, row[x]);
        }
    }

    display_dcache_invalidate_range(dst, dst_span_bytes);
    mock_dma2d_ops++;
    return true;
}

bool display_dma2d_blit_to_rgb565(uint16_t *dst, uint32_t dst_stride_px,
                                  const void *src, uint32_t src_stride_px,
                                  uint32_t src_format,
                                  uint32_t width, uint32_t height, uint8_t opa)
{
    size_t src_bpp;
    size_t src_span_bytes;
    size_t dst_span_bytes;
    uint32_t y;
    uint32_t x;

    mock_blit_calls++;
    last_dst = dst;
    last_dst_stride_px = dst_stride_px;
    last_src = src;
    last_src_stride_px = src_stride_px;
    last_src_format = src_format;
    last_w = width;
    last_h = height;
    last_opa = opa;

    if (dst == NULL || src == NULL || width == 0U || height == 0U ||
        dst_stride_px < width || src_stride_px < width) {
        return false;
    }
    if (src_format != DISPLAY_DMA2D_FMT_RGB565 && src_format != DISPLAY_DMA2D_FMT_ARGB8888) {
        return false;
    }
    if (force_dma2d_fail) {
        return false;
    }

    src_bpp = (src_format == DISPLAY_DMA2D_FMT_ARGB8888) ? 4U : 2U;
    src_span_bytes = ((size_t)(height - 1U) * (size_t)src_stride_px + (size_t)width) * src_bpp;
    dst_span_bytes = ((size_t)(height - 1U) * (size_t)dst_stride_px + (size_t)width) * sizeof(uint16_t);
    display_dcache_clean_range(src, src_span_bytes);
    display_dcache_clean_range(dst, dst_span_bytes);
    trace_push(OP_DMA2D_WRITE, (uintptr_t)dst, dst_span_bytes);

    for (y = 0U; y < height; ++y) {
        uint16_t *dst_row = dst + (size_t)y * dst_stride_px;
        if (src_format == DISPLAY_DMA2D_FMT_RGB565) {
            const uint16_t *src_row = (const uint16_t *)src + (size_t)y * src_stride_px;
            for (x = 0U; x < width; ++x) {
                if (opa >= 253U) {
                    dst_row[x] = src_row[x];
                } else {
                    uint8_t r8;
                    uint8_t g8;
                    uint8_t b8;
                    ref_unpack_rgb565(src_row[x], &r8, &g8, &b8);
                    dst_row[x] = ref_blend_rgb888_over_rgb565(r8, g8, b8, opa, dst_row[x]);
                }
            }
        } else {
            const uint32_t *src_row = (const uint32_t *)src + (size_t)y * src_stride_px;
            for (x = 0U; x < width; ++x) {
                uint32_t argb = src_row[x];
                uint8_t pa = (uint8_t)((argb >> 24U) & 0xFFU);
                uint8_t r8 = (uint8_t)((argb >> 16U) & 0xFFU);
                uint8_t g8 = (uint8_t)((argb >> 8U) & 0xFFU);
                uint8_t b8 = (uint8_t)(argb & 0xFFU);
                uint8_t eff_a = (opa >= 253U) ? pa : (uint8_t)(((uint32_t)pa * opa + 127U) / 255U);
                dst_row[x] = ref_blend_rgb888_over_rgb565(r8, g8, b8, eff_a, dst_row[x]);
            }
        }
    }

    display_dcache_invalidate_range(dst, dst_span_bytes);
    mock_dma2d_ops++;
    return true;
}

static void init_layer_on_buffer(lv_layer_t *layer, lv_draw_buf_t *draw_buf,
                                 uint16_t *pixels, uint32_t w, uint32_t h,
                                 lv_color_format_t cf)
{
    memset(layer, 0, sizeof *layer);
    memset(draw_buf, 0, sizeof *draw_buf);
    lv_draw_buf_init(draw_buf, w, h, cf, w * 2U, pixels, w * h * 2U);
    layer->draw_buf = draw_buf;
    layer->buf_area.x1 = 0;
    layer->buf_area.y1 = 0;
    layer->buf_area.x2 = (int32_t)w - 1;
    layer->buf_area.y2 = (int32_t)h - 1;
    layer->_clip_area = layer->buf_area;
    layer->phy_clip_area = layer->buf_area;
    layer->color_format = cf;
}

static lv_draw_unit_t *find_dma2d_unit(void)
{
    lv_draw_unit_t *u = LV_GLOBAL_DEFAULT()->draw_info.unit_head;
    while (u != NULL) {
        if (u->delete_cb != NULL) {
            return u;
        }
        u = u->next;
    }
    return NULL;
}

static void evaluate_all_units(lv_draw_task_t *task)
{
    lv_draw_unit_t *u = LV_GLOBAL_DEFAULT()->draw_info.unit_head;
    task->preference_score = 100U;
    task->preferred_draw_unit_id = 0U;
    while (u != NULL) {
        if (u->evaluate_cb != NULL) {
            u->evaluate_cb(u, task);
        }
        u = u->next;
    }
}

static void test_registration_lifecycle(void)
{
    lv_init();
    assert(lv_draw_get_unit_count() == 1U);
    display_dma2d_register_draw_unit();
    assert(lv_draw_get_unit_count() == 2U);
    /* Idempotent double-call must not add a duplicate unit. */
    display_dma2d_register_draw_unit();
    assert(lv_draw_get_unit_count() == 2U);

    /* lv_deinit() invokes delete_cb and resets the static registration guard. */
    lv_deinit();
    lv_init();
    assert(lv_draw_get_unit_count() == 1U);
    display_dma2d_register_draw_unit();
    assert(lv_draw_get_unit_count() == 2U);
    assert(find_dma2d_unit() != NULL);
    lv_deinit();
}

static void test_evaluate_rules(void)
{
    static uint16_t buf_pixels[TEST_BUF_W * TEST_BUF_H];
    static uint16_t img565_pixels[16 * 8];
    static uint32_t img8888_pixels[16 * 8];
    static uint8_t mask_pixels[16 * 8];
    lv_draw_buf_t draw_buf;
    lv_layer_t layer;
    lv_draw_task_t task;
    lv_draw_fill_dsc_t fill_dsc;
    lv_draw_image_dsc_t img_dsc;
    lv_image_dsc_t img565;
    lv_image_dsc_t img8888;
    lv_image_dsc_t mask_img;

    lv_init();
    display_dma2d_register_draw_unit();
    init_layer_on_buffer(&layer, &draw_buf, buf_pixels, TEST_BUF_W, TEST_BUF_H,
                         LV_COLOR_FORMAT_RGB565);

    /* 1. Unrounded opaque fill >= 64 px -> score 80, DMA2D id. */
    memset(&task, 0, sizeof task);
    lv_draw_fill_dsc_init(&fill_dsc);
    fill_dsc.base.layer = &layer;
    fill_dsc.color = lv_color_hex(0x36DCC8U);
    fill_dsc.opa = LV_OPA_COVER;
    task.type = LV_DRAW_TASK_TYPE_FILL;
    task.area.x1 = 0; task.area.y1 = 0; task.area.x2 = 15; task.area.y2 = 7;
    task.clip_area = layer.buf_area;
    task.draw_dsc = &fill_dsc;
    evaluate_all_units(&task);
    assert(task.preference_score == 80U &&
           task.preferred_draw_unit_id == DISPLAY_DMA2D_DRAW_UNIT_ID);

    /* 2. Translucent unrounded fill >= 64 px -> score 80, DMA2D id. */
    fill_dsc.opa = 128U;
    evaluate_all_units(&task);
    assert(task.preference_score == 80U &&
           task.preferred_draw_unit_id == DISPLAY_DMA2D_DRAW_UNIT_ID);

    /* 3. Exact 64 px boundary (8x8) -> score 80, DMA2D id. */
    task.area.x1 = 0; task.area.y1 = 0; task.area.x2 = 7; task.area.y2 = 7;
    evaluate_all_units(&task);
    assert(task.preference_score == 80U &&
           task.preferred_draw_unit_id == DISPLAY_DMA2D_DRAW_UNIT_ID);

    /* 4. Tiny fill (4x4 = 16 px < 64) -> stays on SW (score 100, id 1). */
    task.area.x1 = 0; task.area.y1 = 0; task.area.x2 = 3; task.area.y2 = 3;
    evaluate_all_units(&task);
    assert(task.preference_score == 100U && task.preferred_draw_unit_id == 1U);

    /* 5. Large area clipped down to 4x4 (16 px < 64) -> stays on SW. */
    task.area.x1 = 0; task.area.y1 = 0; task.area.x2 = 31; task.area.y2 = 31;
    task.clip_area.x1 = 0; task.clip_area.y1 = 0; task.clip_area.x2 = 3; task.clip_area.y2 = 3;
    evaluate_all_units(&task);
    assert(task.preference_score == 100U && task.preferred_draw_unit_id == 1U);
    task.clip_area = layer.buf_area;

    /* 6. Rounded fill (radius > 0) -> stays on SW. */
    fill_dsc.radius = 4;
    evaluate_all_units(&task);
    assert(task.preference_score == 100U && task.preferred_draw_unit_id == 1U);
    fill_dsc.radius = 0;

    /* 7. Gradient fill (grad.dir != NONE) -> stays on SW. */
    fill_dsc.grad.dir = LV_GRAD_DIR_VER;
    evaluate_all_units(&task);
    assert(task.preference_score == 100U && task.preferred_draw_unit_id == 1U);
    fill_dsc.grad.dir = LV_GRAD_DIR_NONE;

    /* 8. Non-RGB565 target layer -> stays on SW. */
    layer.color_format = LV_COLOR_FORMAT_ARGB8888;
    evaluate_all_units(&task);
    assert(task.preference_score == 100U && task.preferred_draw_unit_id == 1U);
    layer.color_format = LV_COLOR_FORMAT_RGB565;

    /* Image descriptors. */
    memset(&img565, 0, sizeof img565);
    img565.header.magic = LV_IMAGE_HEADER_MAGIC;
    img565.header.cf = LV_COLOR_FORMAT_RGB565;
    img565.header.w = 16U;
    img565.header.h = 8U;
    img565.header.stride = 16U * 2U;
    img565.data_size = sizeof img565_pixels;
    img565.data = (const uint8_t *)img565_pixels;

    memset(&img8888, 0, sizeof img8888);
    img8888.header.magic = LV_IMAGE_HEADER_MAGIC;
    img8888.header.cf = LV_COLOR_FORMAT_ARGB8888;
    img8888.header.w = 16U;
    img8888.header.h = 8U;
    img8888.header.stride = 16U * 4U;
    img8888.data_size = sizeof img8888_pixels;
    img8888.data = (const uint8_t *)img8888_pixels;

    memset(&mask_img, 0, sizeof mask_img);
    mask_img.header.magic = LV_IMAGE_HEADER_MAGIC;
    mask_img.header.cf = LV_COLOR_FORMAT_A8;
    mask_img.header.w = 16U;
    mask_img.header.h = 8U;
    mask_img.data = mask_pixels;

    /* 9. Untransformed RGB565 & ARGB8888 images -> score 80, DMA2D id. */
    memset(&task, 0, sizeof task);
    lv_draw_image_dsc_init(&img_dsc);
    img_dsc.base.layer = &layer;
    img_dsc.src = &img565;
    img_dsc.header = img565.header;
    task.type = LV_DRAW_TASK_TYPE_IMAGE;
    task.area.x1 = 4; task.area.y1 = 4; task.area.x2 = 19; task.area.y2 = 11;
    task.clip_area = layer.buf_area;
    task.draw_dsc = &img_dsc;
    evaluate_all_units(&task);
    assert(task.preference_score == 80U &&
           task.preferred_draw_unit_id == DISPLAY_DMA2D_DRAW_UNIT_ID);

    img_dsc.src = &img8888;
    img_dsc.header = img8888.header;
    evaluate_all_units(&task);
    assert(task.preference_score == 80U &&
           task.preferred_draw_unit_id == DISPLAY_DMA2D_DRAW_UNIT_ID);

    /* 10. Transformed / masked / recolored / tiled / non-normal images -> stay on SW. */
    img_dsc.rotation = 450;
    evaluate_all_units(&task);
    assert(task.preference_score == 100U && task.preferred_draw_unit_id == 1U);
    img_dsc.rotation = 0;

    img_dsc.scale_x = 128;
    evaluate_all_units(&task);
    assert(task.preference_score == 100U && task.preferred_draw_unit_id == 1U);
    img_dsc.scale_x = LV_SCALE_NONE;

    img_dsc.scale_y = 512;
    evaluate_all_units(&task);
    assert(task.preference_score == 100U && task.preferred_draw_unit_id == 1U);
    img_dsc.scale_y = LV_SCALE_NONE;

    img_dsc.skew_x = 10;
    evaluate_all_units(&task);
    assert(task.preference_score == 100U &&
           task.preferred_draw_unit_id != DISPLAY_DMA2D_DRAW_UNIT_ID);
    img_dsc.skew_x = 0;

    img_dsc.skew_y = 10;
    evaluate_all_units(&task);
    assert(task.preference_score == 100U &&
           task.preferred_draw_unit_id != DISPLAY_DMA2D_DRAW_UNIT_ID);
    img_dsc.skew_y = 0;

    img_dsc.bitmap_mask_src = &mask_img;
    evaluate_all_units(&task);
    assert(task.preference_score == 100U && task.preferred_draw_unit_id == 1U);
    img_dsc.bitmap_mask_src = NULL;

    img_dsc.recolor_opa = LV_OPA_50;
    evaluate_all_units(&task);
    assert(task.preference_score == 100U && task.preferred_draw_unit_id == 1U);
    img_dsc.recolor_opa = LV_OPA_TRANSP;

    img_dsc.tile = 1U;
    evaluate_all_units(&task);
    assert(task.preference_score == 100U && task.preferred_draw_unit_id == 1U);
    img_dsc.tile = 0U;

    img_dsc.blend_mode = LV_BLEND_MODE_ADDITIVE;
    evaluate_all_units(&task);
    assert(task.preference_score == 100U && task.preferred_draw_unit_id == 1U);
    img_dsc.blend_mode = LV_BLEND_MODE_NORMAL;

    img8888.header.cf = LV_COLOR_FORMAT_RGB888;
    img_dsc.header = img8888.header;
    evaluate_all_units(&task);
    assert(task.preference_score == 100U && task.preferred_draw_unit_id == 1U);

    /* 11. Non-LVGL variable pointers (bad magic < 0x20 or empty string "") -> stay on SW. */
    {
        lv_image_dsc_t bad_magic = img565;
        static const uint8_t custom_blob[32] = { 0x01U, LV_COLOR_FORMAT_RGB565, 0U, 0U };
        bad_magic.header.magic = 0x10U;
        assert(lv_image_src_get_type(&bad_magic) == LV_IMAGE_SRC_VARIABLE);
        img_dsc.src = &bad_magic;
        img_dsc.header = img565.header;
        evaluate_all_units(&task);
        assert(task.preference_score == 100U && task.preferred_draw_unit_id == 1U);

        assert(lv_image_src_get_type("") == LV_IMAGE_SRC_VARIABLE);
        img_dsc.src = "";
        img_dsc.header = img565.header;
        evaluate_all_units(&task);
        assert(task.preference_score == 100U && task.preferred_draw_unit_id == 1U);

        assert(lv_image_src_get_type(custom_blob) == LV_IMAGE_SRC_VARIABLE);
        img_dsc.src = custom_blob;
        img_dsc.header = img565.header;
        evaluate_all_units(&task);
        assert(task.preference_score == 100U && task.preferred_draw_unit_id == 1U);
    }

    lv_deinit();
}

static void dispatch_single_task(lv_layer_t *layer, lv_draw_task_t *task)
{
    lv_draw_unit_t *dma2d_unit = find_dma2d_unit();
    assert(dma2d_unit != NULL);
    task->next = NULL;
    task->state = LV_DRAW_TASK_STATE_QUEUED;
    task->_real_area = task->area;
    layer->draw_task_head = task;
    evaluate_all_units(task);
    assert(task->preference_score == 80U &&
           task->preferred_draw_unit_id == DISPLAY_DMA2D_DRAW_UNIT_ID);
    assert(dma2d_unit->dispatch_cb(dma2d_unit, layer) == 1);
    assert(task->state == LV_DRAW_TASK_STATE_READY);
    layer->draw_task_head = NULL;
}

static void test_dispatch_pixels_and_fallback(void)
{
    static uint16_t buf_pixels[TEST_BUF_W * TEST_BUF_H];
    static uint32_t img8888_pixels[16 * 8];
    static uint16_t img565_pixels[16 * 8];
    lv_display_t *disp;
    lv_draw_buf_t draw_buf;
    lv_layer_t layer;
    lv_draw_task_t task;
    lv_draw_fill_dsc_t fill_dsc;
    lv_draw_image_dsc_t img_dsc;
    lv_image_dsc_t img8888;
    lv_image_dsc_t img565;
    uint32_t x;
    uint32_t y;
    const uint16_t bg_px = 0x1082U;
    const uint16_t expected_fill_opaque = ref_pack_rgb565(0x36U, 0xDCU, 0xC8U);
    const uint16_t expected_fill_alpha =
        ref_blend_rgb888_over_rgb565(0x36U, 0xDCU, 0xC8U, 128U, bg_px);
    const uint16_t expected_argb_blend =
        ref_blend_rgb888_over_rgb565(0xFFU, 0x40U, 0x20U, 0x80U, bg_px);
    const uint16_t expected_argb_combined =
        ref_blend_rgb888_over_rgb565(0xFFU, 0x40U, 0x20U,
                                     (uint8_t)(((uint32_t)0x80U * 128U + 127U) / 255U),
                                     bg_px);

    lv_init();
    disp = lv_display_create(480, 272);
    assert(disp != NULL);
    display_dma2d_register_draw_unit();
    init_layer_on_buffer(&layer, &draw_buf, buf_pixels, TEST_BUF_W, TEST_BUF_H,
                         LV_COLOR_FORMAT_RGB565);

    for (x = 0U; x < 16U * 8U; ++x) {
        img8888_pixels[x] = UINT32_C(0x80FF4020);
        img565_pixels[x] = (uint16_t)(0x4000U + x);
    }

    /* 1. Opaque fill 0x36DCC8 via DMA2D. */
    reset_mocks();
    for (x = 0U; x < TEST_BUF_W * TEST_BUF_H; ++x) {
        buf_pixels[x] = bg_px;
    }
    memset(&task, 0, sizeof task);
    lv_draw_fill_dsc_init(&fill_dsc);
    fill_dsc.base.layer = &layer;
    fill_dsc.color = lv_color_hex(0x36DCC8U);
    fill_dsc.opa = LV_OPA_COVER;
    task.type = LV_DRAW_TASK_TYPE_FILL;
    task.area.x1 = 4; task.area.y1 = 3; task.area.x2 = 19; task.area.y2 = 10;
    task.clip_area = layer.buf_area;
    task.draw_dsc = &fill_dsc;
    dispatch_single_task(&layer, &task);
    assert(mock_dma2d_ops == 1U && mock_fill_calls == 1U && last_opa == 255U);
    for (y = 0U; y < TEST_BUF_H; ++y) {
        for (x = 0U; x < TEST_BUF_W; ++x) {
            bool inside = x >= 4U && x <= 19U && y >= 3U && y <= 10U;
            assert(buf_pixels[y * TEST_BUF_W + x] == (inside ? expected_fill_opaque : bg_px));
        }
    }

    /* 2. Translucent fill (0x36DCC8, opa = 128) via DMA2D. */
    reset_mocks();
    for (x = 0U; x < TEST_BUF_W * TEST_BUF_H; ++x) {
        buf_pixels[x] = bg_px;
    }
    fill_dsc.opa = 128U;
    dispatch_single_task(&layer, &task);
    assert(mock_dma2d_ops == 1U && mock_fill_calls == 1U && last_opa == 128U);
    for (y = 0U; y < TEST_BUF_H; ++y) {
        for (x = 0U; x < TEST_BUF_W; ++x) {
            bool inside = x >= 4U && x <= 19U && y >= 3U && y <= 10U;
            if (inside) {
                assert_rgb565_close(buf_pixels[y * TEST_BUF_W + x], expected_fill_alpha);
            } else {
                assert(buf_pixels[y * TEST_BUF_W + x] == bg_px);
            }
        }
    }

    /* 3. ARGB8888 image (0x80FF4020) via DMA2D. */
    memset(&img8888, 0, sizeof img8888);
    img8888.header.magic = LV_IMAGE_HEADER_MAGIC;
    img8888.header.cf = LV_COLOR_FORMAT_ARGB8888;
    img8888.header.w = 16U;
    img8888.header.h = 8U;
    img8888.header.stride = 16U * 4U;
    img8888.data_size = sizeof img8888_pixels;
    img8888.data = (const uint8_t *)img8888_pixels;

    reset_mocks();
    for (x = 0U; x < TEST_BUF_W * TEST_BUF_H; ++x) {
        buf_pixels[x] = bg_px;
    }
    memset(&task, 0, sizeof task);
    lv_draw_image_dsc_init(&img_dsc);
    img_dsc.base.layer = &layer;
    img_dsc.src = &img8888;
    img_dsc.header = img8888.header;
    img_dsc.opa = LV_OPA_COVER;
    task.type = LV_DRAW_TASK_TYPE_IMAGE;
    task.area.x1 = 10; task.area.y1 = 6; task.area.x2 = 25; task.area.y2 = 13;
    task.clip_area = layer.buf_area;
    task.draw_dsc = &img_dsc;
    dispatch_single_task(&layer, &task);
    assert(mock_dma2d_ops == 1U && mock_blit_calls == 1U &&
           last_src_format == DISPLAY_DMA2D_FMT_ARGB8888);
    for (y = 0U; y < TEST_BUF_H; ++y) {
        for (x = 0U; x < TEST_BUF_W; ++x) {
            bool inside = x >= 10U && x <= 25U && y >= 6U && y <= 13U;
            if (inside) {
                assert_rgb565_close(buf_pixels[y * TEST_BUF_W + x], expected_argb_blend);
            } else {
                assert(buf_pixels[y * TEST_BUF_W + x] == bg_px);
            }
        }
    }

    /* 4. SW fallback when display_dma2d_* returns false (translucent fill + ARGB8888 + clipped RGB565). */
    reset_mocks();
    force_dma2d_fail = true;
    for (x = 0U; x < TEST_BUF_W * TEST_BUF_H; ++x) {
        buf_pixels[x] = bg_px;
    }
    fill_dsc.opa = 128U;
    task.type = LV_DRAW_TASK_TYPE_FILL;
    task.area.x1 = 2; task.area.y1 = 2; task.area.x2 = 17; task.area.y2 = 9;
    task.clip_area = layer.buf_area;
    task.draw_dsc = &fill_dsc;
    dispatch_single_task(&layer, &task);
    assert(mock_dma2d_ops == 0U && mock_fill_calls == 1U);
    for (y = 2U; y <= 9U; ++y) {
        for (x = 2U; x <= 17U; ++x) {
            assert_rgb565_close(buf_pixels[y * TEST_BUF_W + x], expected_fill_alpha);
        }
    }
    assert(buf_pixels[0] == bg_px);

    /* ARGB8888 SW fallback with combined opa = 128. */
    for (x = 0U; x < TEST_BUF_W * TEST_BUF_H; ++x) {
        buf_pixels[x] = bg_px;
    }
    img_dsc.opa = 128U;
    task.type = LV_DRAW_TASK_TYPE_IMAGE;
    task.area.x1 = 8; task.area.y1 = 4; task.area.x2 = 23; task.area.y2 = 11;
    task.clip_area = layer.buf_area;
    task.draw_dsc = &img_dsc;
    dispatch_single_task(&layer, &task);
    assert(mock_dma2d_ops == 0U && mock_blit_calls == 1U);
    for (y = 4U; y <= 11U; ++y) {
        for (x = 8U; x <= 23U; ++x) {
            assert_rgb565_close(buf_pixels[y * TEST_BUF_W + x], expected_argb_combined);
        }
    }

    /* Clipped RGB565 image SW fallback (sub-rect x=12..23, y=6..11 of 16x8 image at (8,4)). */
    memset(&img565, 0, sizeof img565);
    img565.header.magic = LV_IMAGE_HEADER_MAGIC;
    img565.header.cf = LV_COLOR_FORMAT_RGB565;
    img565.header.w = 16U;
    img565.header.h = 8U;
    img565.header.stride = 16U * 2U;
    img565.data_size = sizeof img565_pixels;
    img565.data = (const uint8_t *)img565_pixels;
    for (x = 0U; x < TEST_BUF_W * TEST_BUF_H; ++x) {
        buf_pixels[x] = bg_px;
    }
    img_dsc.src = &img565;
    img_dsc.header = img565.header;
    img_dsc.opa = LV_OPA_COVER;
    task.area.x1 = 8; task.area.y1 = 4; task.area.x2 = 23; task.area.y2 = 11;
    task.clip_area.x1 = 12; task.clip_area.y1 = 6; task.clip_area.x2 = 23; task.clip_area.y2 = 11;
    dispatch_single_task(&layer, &task);
    for (y = 0U; y < TEST_BUF_H; ++y) {
        for (x = 0U; x < TEST_BUF_W; ++x) {
            bool inside = x >= 12U && x <= 23U && y >= 6U && y <= 11U;
            uint16_t expected = inside ? img565_pixels[(y - 4U) * 16U + (x - 8U)] : bg_px;
            assert(buf_pixels[y * TEST_BUF_W + x] == expected);
        }
    }

    lv_deinit();
}

static void test_dcache_region4_vs_region5_subrect(void)
{
    void *sdram = VirtualAlloc((void *)(uintptr_t)REGION5_BASE, 8U * 1024U * 1024U,
                               MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    uint16_t *region4_buf = (uint16_t *)(uintptr_t)UINT32_C(0xC0100000);
    uint16_t *region5_buf = (uint16_t *)(uintptr_t)UINT32_C(0xC0000040);
    lv_display_t *disp;
    lv_draw_buf_t draw_buf;
    lv_layer_t layer;
    lv_draw_task_t task;
    lv_draw_fill_dsc_t fill_dsc;
    uint32_t i;

    assert(sdram == (void *)(uintptr_t)REGION5_BASE);
    lv_init();
    disp = lv_display_create(480, 272);
    assert(disp != NULL);
    display_dma2d_register_draw_unit();

    /* Region 4 (0xC0100000): unaligned sub-rect (x=3, y=1, w=17, h=5) = 85 px >= 64. */
    for (i = 0U; i < TEST_BUF_W * TEST_BUF_H; ++i) {
        region4_buf[i] = 0x2222U;
    }
    init_layer_on_buffer(&layer, &draw_buf, region4_buf, TEST_BUF_W, TEST_BUF_H,
                         LV_COLOR_FORMAT_RGB565);
    reset_mocks();
    memset(&task, 0, sizeof task);
    lv_draw_fill_dsc_init(&fill_dsc);
    fill_dsc.base.layer = &layer;
    fill_dsc.color = lv_color_hex(0x36DCC8U);
    fill_dsc.opa = LV_OPA_COVER;
    task.type = LV_DRAW_TASK_TYPE_FILL;
    task.area.x1 = 3; task.area.y1 = 1; task.area.x2 = 19; task.area.y2 = 5;
    task.clip_area = layer.buf_area;
    task.draw_dsc = &fill_dsc;
    dispatch_single_task(&layer, &task);

    /* Expected unaligned dst: 0xC0100000 + (1*64 + 3)*2 = 0xC0100086, span = (4*64 + 17)*2 = 546 B.
     * 32-byte aligned bounding span: [0xC0100080, 0xC01002C0) = 576 B. */
    assert(last_dst == (uint16_t *)(uintptr_t)UINT32_C(0xC0100086));
    assert(last_dst_stride_px == TEST_BUF_W && last_w == 17U && last_h == 5U);
    assert(mock_dcache_clean_calls == 1U && mock_dcache_inv_calls == 1U);
    assert(trace_count == 3U);
    assert(trace_log[0].kind == OP_CLEAN &&
           trace_log[0].aligned_addr == UINT32_C(0xC0100080) &&
           trace_log[0].aligned_bytes == 576U);
    assert(trace_log[1].kind == OP_DMA2D_WRITE);
    assert(trace_log[2].kind == OP_INVALIDATE &&
           trace_log[2].aligned_addr == UINT32_C(0xC0100080) &&
           trace_log[2].aligned_bytes == 576U);
    assert(region4_buf[1U * TEST_BUF_W + 2U] == 0x2222U);
    assert(region4_buf[1U * TEST_BUF_W + 3U] == ref_pack_rgb565(0x36U, 0xDCU, 0xC8U));
    assert(region4_buf[1U * TEST_BUF_W + 20U] == 0x2222U);

    /* Region 5 (0xC0000040): unaligned sub-rect emits 0 cache-maintenance calls. */
    for (i = 0U; i < TEST_BUF_W * TEST_BUF_H; ++i) {
        region5_buf[i] = 0x3333U;
    }
    init_layer_on_buffer(&layer, &draw_buf, region5_buf, TEST_BUF_W, TEST_BUF_H,
                         LV_COLOR_FORMAT_RGB565);
    reset_mocks();
    dispatch_single_task(&layer, &task);
    assert(last_dst == (uint16_t *)(uintptr_t)UINT32_C(0xC00000C6));
    assert(mock_dcache_clean_calls == 0U && mock_dcache_inv_calls == 0U);
    assert(trace_count == 1U && trace_log[0].kind == OP_DMA2D_WRITE);
    assert(region5_buf[1U * TEST_BUF_W + 3U] == ref_pack_rgb565(0x36U, 0xDCU, 0xC8U));

    lv_deinit();
    assert(VirtualFree(sdram, 0, MEM_RELEASE));
}

int main(void)
{
    test_registration_lifecycle();
    test_evaluate_rules();
    test_dispatch_pixels_and_fallback();
    test_dcache_region4_vs_region5_subrect();
    puts("PASS: DMA2D LVGL 9 draw unit evaluation, pixel blending, SW fallback, and Region 4/5 cache rules");
    return 0;
}
