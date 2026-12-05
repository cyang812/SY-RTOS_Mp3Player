#include "display_dma2d.h"
#include "display.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "lvgl.h"
#include "src/draw/lv_draw_private.h"

#define DISPLAY_DMA2D_PREFERENCE_SCORE 80U

typedef struct {
    lv_draw_unit_t base_unit;
    lv_draw_task_t *task_act;
} DisplayDma2dUnit;

static DisplayDma2dUnit *registered_unit;

static bool area_intersect(lv_area_t *out, const lv_area_t *a, const lv_area_t *b)
{
    int32_t x1 = a->x1 > b->x1 ? a->x1 : b->x1;
    int32_t y1 = a->y1 > b->y1 ? a->y1 : b->y1;
    int32_t x2 = a->x2 < b->x2 ? a->x2 : b->x2;
    int32_t y2 = a->y2 < b->y2 ? a->y2 : b->y2;
    if (x1 > x2 || y1 > y2) {
        return false;
    }
    out->x1 = x1;
    out->y1 = y1;
    out->x2 = x2;
    out->y2 = y2;
    return true;
}

static bool area_meets_threshold(const lv_area_t *area)
{
    int32_t w = area->x2 - area->x1 + 1;
    int32_t h = area->y2 - area->y1 + 1;
    if (w <= 0 || h <= 0) {
        return false;
    }
    return ((uint64_t)(uint32_t)w * (uint64_t)(uint32_t)h) >= (uint64_t)DISPLAY_DMA2D_MIN_AREA_PX;
}

static uint16_t pack_rgb565(uint8_t r8, uint8_t g8, uint8_t b8)
{
    return (uint16_t)((((uint16_t)r8 & 0xF8U) << 8U) |
                      (((uint16_t)g8 & 0xFCU) << 3U) |
                      ((uint16_t)b8 >> 3U));
}

static void unpack_rgb565(uint16_t px, uint8_t *r8, uint8_t *g8, uint8_t *b8)
{
    uint32_t r5 = (px >> 11U) & 0x1FU;
    uint32_t g6 = (px >> 5U) & 0x3FU;
    uint32_t b5 = px & 0x1FU;
    *r8 = (uint8_t)((r5 << 3U) | (r5 >> 2U));
    *g8 = (uint8_t)((g6 << 2U) | (g6 >> 4U));
    *b8 = (uint8_t)((b5 << 3U) | (b5 >> 2U));
}

static uint16_t blend_rgb888_over_rgb565(uint8_t fg_r, uint8_t fg_g, uint8_t fg_b,
                                         uint8_t alpha, uint16_t bg_px)
{
    uint8_t bg_r;
    uint8_t bg_g;
    uint8_t bg_b;
    uint32_t inv_a;
    if (alpha == 0U) {
        return bg_px;
    }
    if (alpha >= 253U) {
        return pack_rgb565(fg_r, fg_g, fg_b);
    }
    unpack_rgb565(bg_px, &bg_r, &bg_g, &bg_b);
    inv_a = 255U - alpha;
    return pack_rgb565(
        (uint8_t)(((uint32_t)fg_r * alpha + (uint32_t)bg_r * inv_a + 127U) / 255U),
        (uint8_t)(((uint32_t)fg_g * alpha + (uint32_t)bg_g * inv_a + 127U) / 255U),
        (uint8_t)(((uint32_t)fg_b * alpha + (uint32_t)bg_b * inv_a + 127U) / 255U));
}

static void sw_fill_rgb565(uint16_t *dst, uint32_t dst_stride_px,
                           uint32_t width, uint32_t height,
                           uint8_t fg_r, uint8_t fg_g, uint8_t fg_b, uint8_t opa)
{
    uint32_t y;
    uint32_t x;
    if (opa <= (uint8_t)LV_OPA_MIN) {
        return;
    }
    if (opa >= (uint8_t)LV_OPA_MAX) {
        uint16_t px = pack_rgb565(fg_r, fg_g, fg_b);
        for (y = 0U; y < height; ++y) {
            uint16_t *row = dst + (size_t)y * dst_stride_px;
            for (x = 0U; x < width; ++x) {
                row[x] = px;
            }
        }
        return;
    }
    for (y = 0U; y < height; ++y) {
        uint16_t *row = dst + (size_t)y * dst_stride_px;
        for (x = 0U; x < width; ++x) {
            row[x] = blend_rgb888_over_rgb565(fg_r, fg_g, fg_b, opa, row[x]);
        }
    }
}

static void sw_blit_to_rgb565(uint16_t *dst, uint32_t dst_stride_px,
                              const void *src, uint32_t src_stride_px,
                              uint32_t src_format,
                              uint32_t width, uint32_t height, uint8_t opa)
{
    uint32_t y;
    uint32_t x;
    if (opa <= (uint8_t)LV_OPA_MIN) {
        return;
    }
    if (src_format == DISPLAY_DMA2D_FMT_RGB565) {
        for (y = 0U; y < height; ++y) {
            uint16_t *dst_row = dst + (size_t)y * dst_stride_px;
            const uint16_t *src_row = (const uint16_t *)src + (size_t)y * src_stride_px;
            if (opa >= (uint8_t)LV_OPA_MAX) {
                memcpy(dst_row, src_row, (size_t)width * sizeof(uint16_t));
            } else {
                for (x = 0U; x < width; ++x) {
                    uint8_t r8;
                    uint8_t g8;
                    uint8_t b8;
                    unpack_rgb565(src_row[x], &r8, &g8, &b8);
                    dst_row[x] = blend_rgb888_over_rgb565(r8, g8, b8, opa, dst_row[x]);
                }
            }
        }
        return;
    }
    for (y = 0U; y < height; ++y) {
        uint16_t *dst_row = dst + (size_t)y * dst_stride_px;
        const uint32_t *src_row = (const uint32_t *)src + (size_t)y * src_stride_px;
        for (x = 0U; x < width; ++x) {
            uint32_t argb = src_row[x];
            uint8_t pa = (uint8_t)((argb >> 24U) & 0xFFU);
            uint8_t r8 = (uint8_t)((argb >> 16U) & 0xFFU);
            uint8_t g8 = (uint8_t)((argb >> 8U) & 0xFFU);
            uint8_t b8 = (uint8_t)(argb & 0xFFU);
            uint8_t eff_a = (opa >= (uint8_t)LV_OPA_MAX)
                                ? pa
                                : (uint8_t)(((uint32_t)pa * opa + 127U) / 255U);
            dst_row[x] = blend_rgb888_over_rgb565(r8, g8, b8, eff_a, dst_row[x]);
        }
    }
}

static bool resolve_image_source(const lv_draw_image_dsc_t *dsc,
                                 const lv_area_t *task_area,
                                 const lv_area_t *clipped,
                                 const uint8_t **src_ptr_out,
                                 uint32_t *src_stride_px_out,
                                 uint32_t *src_format_out)
{
    const lv_image_dsc_t *img;
    lv_color_format_t cf;
    uint32_t bpp;
    uint32_t stride_bytes;
    int32_t origin_x;
    int32_t origin_y;
    int32_t src_x;
    int32_t src_y;
    int32_t w;
    int32_t h;
    size_t required_bytes;

    if (dsc->rotation != 0 || dsc->scale_x != LV_SCALE_NONE || dsc->scale_y != LV_SCALE_NONE ||
        dsc->skew_x != 0 || dsc->skew_y != 0 || dsc->bitmap_mask_src != NULL ||
        dsc->recolor_opa != (lv_opa_t)LV_OPA_TRANSP || dsc->tile != 0U ||
        dsc->blend_mode != LV_BLEND_MODE_NORMAL || dsc->clip_radius != 0 ||
        dsc->src == NULL) {
        return false;
    }
    if (lv_image_src_get_type(dsc->src) != LV_IMAGE_SRC_VARIABLE) {
        return false;
    }
#if !LV_BIG_ENDIAN_SYSTEM
    /* Check byte 0 first so 1-byte non-LVGL sources (e.g., "") never read past byte 0. */
    if (((const uint8_t *)dsc->src)[0] != (uint8_t)LV_IMAGE_HEADER_MAGIC) {
        return false;
    }
#endif
    img = (const lv_image_dsc_t *)dsc->src;
    if (img->header.magic != LV_IMAGE_HEADER_MAGIC ||
        img->data == NULL || img->header.w == 0U || img->header.h == 0U) {
        return false;
    }
    if ((img->header.flags & ((uint32_t)LV_IMAGE_FLAGS_COMPRESSED |
                              (uint32_t)LV_IMAGE_FLAGS_PREMULTIPLIED)) != 0U) {
        return false;
    }
    cf = (lv_color_format_t)img->header.cf;
    if (cf == LV_COLOR_FORMAT_RGB565) {
        bpp = 2U;
        if (src_format_out != NULL) {
            *src_format_out = DISPLAY_DMA2D_FMT_RGB565;
        }
    } else if (cf == LV_COLOR_FORMAT_ARGB8888) {
        bpp = 4U;
        if (src_format_out != NULL) {
            *src_format_out = DISPLAY_DMA2D_FMT_ARGB8888;
        }
    } else {
        return false;
    }

    stride_bytes = img->header.stride;
    if (stride_bytes == 0U) {
        stride_bytes = (uint32_t)img->header.w * bpp;
    }
    if ((stride_bytes % bpp) != 0U || stride_bytes < (uint32_t)img->header.w * bpp) {
        return false;
    }

    if (dsc->image_area.x2 >= dsc->image_area.x1 && dsc->image_area.y2 >= dsc->image_area.y1) {
        origin_x = dsc->image_area.x1;
        origin_y = dsc->image_area.y1;
    } else {
        origin_x = task_area->x1;
        origin_y = task_area->y1;
    }
    src_x = clipped->x1 - origin_x;
    src_y = clipped->y1 - origin_y;
    w = clipped->x2 - clipped->x1 + 1;
    h = clipped->y2 - clipped->y1 + 1;
    if (src_x < 0 || src_y < 0 || w <= 0 || h <= 0 ||
        (uint32_t)(src_x + w) > (uint32_t)img->header.w ||
        (uint32_t)(src_y + h) > (uint32_t)img->header.h) {
        return false;
    }
    required_bytes = (size_t)(src_y + h - 1) * (size_t)stride_bytes +
                     (size_t)(src_x + w) * (size_t)bpp;
    if (img->data_size != 0U && required_bytes > (size_t)img->data_size) {
        return false;
    }
    if (src_ptr_out != NULL) {
        *src_ptr_out = img->data + (size_t)src_y * (size_t)stride_bytes +
                       (size_t)src_x * (size_t)bpp;
    }
    if (src_stride_px_out != NULL) {
        *src_stride_px_out = stride_bytes / bpp;
    }
    return true;
}

static bool clip_task_to_layer(const lv_layer_t *layer, const lv_draw_task_t *task,
                               lv_area_t *clipped)
{
    lv_area_t step1;
    if (!area_intersect(&step1, &task->area, &task->clip_area)) {
        return false;
    }
    return area_intersect(clipped, &step1, &layer->buf_area);
}

static int32_t display_dma2d_evaluate(lv_draw_unit_t *draw_unit, lv_draw_task_t *task)
{
    const lv_draw_dsc_base_t *base;
    lv_area_t clipped;
    (void)draw_unit;

    if (task == NULL || task->draw_dsc == NULL) {
        return 0;
    }
    base = (const lv_draw_dsc_base_t *)task->draw_dsc;
    if (base->layer == NULL || base->layer->color_format != LV_COLOR_FORMAT_RGB565) {
        return 0;
    }
    if (!clip_task_to_layer(base->layer, task, &clipped) || !area_meets_threshold(&clipped)) {
        return 0;
    }

    if (task->type == LV_DRAW_TASK_TYPE_FILL) {
        const lv_draw_fill_dsc_t *dsc = (const lv_draw_fill_dsc_t *)task->draw_dsc;
        if (dsc->radius != 0 || dsc->grad.dir != LV_GRAD_DIR_NONE) {
            return 0;
        }
        if (task->preference_score > DISPLAY_DMA2D_PREFERENCE_SCORE) {
            task->preference_score = DISPLAY_DMA2D_PREFERENCE_SCORE;
            task->preferred_draw_unit_id = DISPLAY_DMA2D_DRAW_UNIT_ID;
        }
        return 1;
    }

    if (task->type == LV_DRAW_TASK_TYPE_IMAGE) {
        const lv_draw_image_dsc_t *dsc = (const lv_draw_image_dsc_t *)task->draw_dsc;
        if (!resolve_image_source(dsc, &task->area, &clipped, NULL, NULL, NULL)) {
            return 0;
        }
        if (task->preference_score > DISPLAY_DMA2D_PREFERENCE_SCORE) {
            task->preference_score = DISPLAY_DMA2D_PREFERENCE_SCORE;
            task->preferred_draw_unit_id = DISPLAY_DMA2D_DRAW_UNIT_ID;
        }
        return 1;
    }

    return 0;
}

static void execute_task(const lv_layer_t *layer, const lv_draw_task_t *task)
{
    lv_area_t clipped;
    uint32_t dst_stride_bytes;
    uint32_t dst_stride_px;
    int32_t dst_x;
    int32_t dst_y;
    uint32_t w;
    uint32_t h;
    uint16_t *dst_ptr;

    if (layer->draw_buf == NULL || layer->draw_buf->data == NULL) {
        return;
    }
    if (!clip_task_to_layer(layer, task, &clipped)) {
        return;
    }
    dst_stride_bytes = layer->draw_buf->header.stride;
    if (dst_stride_bytes == 0U) {
        int32_t buf_w = layer->buf_area.x2 - layer->buf_area.x1 + 1;
        if (buf_w <= 0) {
            return;
        }
        dst_stride_bytes = (uint32_t)buf_w * (uint32_t)sizeof(uint16_t);
    }
    if ((dst_stride_bytes & 1U) != 0U) {
        return;
    }
    dst_stride_px = dst_stride_bytes / (uint32_t)sizeof(uint16_t);
    dst_x = clipped.x1 - layer->buf_area.x1;
    dst_y = clipped.y1 - layer->buf_area.y1;
    w = (uint32_t)(clipped.x2 - clipped.x1 + 1);
    h = (uint32_t)(clipped.y2 - clipped.y1 + 1);
    if (dst_x < 0 || dst_y < 0 || w == 0U || h == 0U ||
        (uint32_t)dst_x + w > dst_stride_px) {
        return;
    }
    dst_ptr = (uint16_t *)(layer->draw_buf->data + (size_t)dst_y * (size_t)dst_stride_bytes) +
              (size_t)dst_x;

    if (task->type == LV_DRAW_TASK_TYPE_FILL) {
        const lv_draw_fill_dsc_t *dsc = (const lv_draw_fill_dsc_t *)task->draw_dsc;
        uint32_t argb;
        if (dsc->opa <= (lv_opa_t)LV_OPA_MIN) {
            return;
        }
        argb = ((uint32_t)dsc->opa << 24U) |
               ((uint32_t)dsc->color.red << 16U) |
               ((uint32_t)dsc->color.green << 8U) |
               (uint32_t)dsc->color.blue;
        if (!display_dma2d_fill_rgb565(dst_ptr, dst_stride_px, w, h, argb, dsc->opa)) {
            sw_fill_rgb565(dst_ptr, dst_stride_px, w, h,
                           dsc->color.red, dsc->color.green, dsc->color.blue, dsc->opa);
        }
        return;
    }

    if (task->type == LV_DRAW_TASK_TYPE_IMAGE) {
        const lv_draw_image_dsc_t *dsc = (const lv_draw_image_dsc_t *)task->draw_dsc;
        const uint8_t *src_ptr = NULL;
        uint32_t src_stride_px = 0U;
        uint32_t src_format = DISPLAY_DMA2D_FMT_RGB565;
        if (dsc->opa <= (lv_opa_t)LV_OPA_MIN) {
            return;
        }
        if (!resolve_image_source(dsc, &task->area, &clipped,
                                  &src_ptr, &src_stride_px, &src_format)) {
            return;
        }
        if (!display_dma2d_blit_to_rgb565(dst_ptr, dst_stride_px,
                                          src_ptr, src_stride_px,
                                          src_format, w, h, dsc->opa)) {
            sw_blit_to_rgb565(dst_ptr, dst_stride_px, src_ptr, src_stride_px,
                              src_format, w, h, dsc->opa);
        }
    }
}

static int32_t display_dma2d_dispatch(lv_draw_unit_t *draw_unit, lv_layer_t *layer)
{
    DisplayDma2dUnit *unit = (DisplayDma2dUnit *)draw_unit;
    lv_draw_task_t *task;
    if (unit == NULL || layer == NULL || unit->task_act != NULL) {
        return 0;
    }
    task = lv_draw_get_next_available_task(layer, NULL, DISPLAY_DMA2D_DRAW_UNIT_ID);
    if (task == NULL || task->preferred_draw_unit_id != DISPLAY_DMA2D_DRAW_UNIT_ID) {
        return LV_DRAW_UNIT_IDLE;
    }
    if (lv_draw_layer_alloc_buf(layer) == NULL) {
        return LV_DRAW_UNIT_IDLE;
    }

    task->state = LV_DRAW_TASK_STATE_IN_PROGRESS;
    unit->base_unit.target_layer = layer;
    unit->base_unit.clip_area = &task->clip_area;
    unit->task_act = task;

    execute_task(layer, task);

    task->state = LV_DRAW_TASK_STATE_READY;
    unit->task_act = NULL;
    lv_draw_dispatch_request();
    return 1;
}

static int32_t display_dma2d_delete(lv_draw_unit_t *draw_unit)
{
    if ((DisplayDma2dUnit *)draw_unit == registered_unit) {
        registered_unit = NULL;
    }
    return 0;
}

void display_dma2d_register_draw_unit(void)
{
    DisplayDma2dUnit *unit;
    if (registered_unit != NULL) {
        return;
    }
    unit = (DisplayDma2dUnit *)lv_draw_create_unit(sizeof(DisplayDma2dUnit));
    if (unit == NULL) {
        return;
    }
    unit->base_unit.evaluate_cb = display_dma2d_evaluate;
    unit->base_unit.dispatch_cb = display_dma2d_dispatch;
    unit->base_unit.delete_cb = display_dma2d_delete;
    unit->task_act = NULL;
    registered_unit = unit;
}
