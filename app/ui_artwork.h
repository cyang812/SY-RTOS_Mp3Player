#ifndef UI_ARTWORK_H
#define UI_ARTWORK_H

#include <stdbool.h>
#include <stdint.h>
#include "lvgl.h"
#include "track_metadata.h"

typedef bool (*UiArtworkYield)(void *context);

typedef struct {
    uint32_t accent;        /* Vibrant primary accent (0xRRGGBB) */
    uint32_t accent_deep;   /* Deeper gradient companion (0xRRGGBB) */
    uint32_t accent_glow;   /* Bright specular highlight (0xRRGGBB) */
    uint32_t on_accent;     /* High-contrast text/icon color over accent */
    uint32_t surface_tint;  /* Ambient dark tint for hero card top */
    uint32_t surface_deep;  /* Deep ambient tint for hero/backdrop */
    uint32_t border_tint;   /* Tinted subtle glass border */
    bool valid;
} UiArtworkPalette;

#define UI_AMBIENT_BACKDROP_W 32U
#define UI_AMBIENT_BACKDROP_H 18U

lv_draw_buf_t *ui_artwork_decode(const TrackMetadata *metadata, uint32_t *error,
                                 UiArtworkYield yield, void *context);

void ui_artwork_default_palette(UiArtworkPalette *out);
void ui_artwork_extract_palette(const lv_draw_buf_t *buf, UiArtworkPalette *out);
void ui_artwork_lerp_palette(const UiArtworkPalette *from, const UiArtworkPalette *to,
                             uint32_t t256, UiArtworkPalette *out);
void ui_artwork_apply_rounded_mask(lv_draw_buf_t *buf, uint32_t radius_px);
bool ui_artwork_make_ambient_backdrop(const lv_draw_buf_t *src, uint16_t *dst_rgb565,
                                      uint32_t dst_w, uint32_t dst_h);
bool ui_artwork_upscale_backdrop(const uint16_t *src_rgb565, uint32_t src_w, uint32_t src_h,
                                 uint16_t *dst_rgb565, uint32_t dst_stride_px,
                                 uint32_t dst_w, uint32_t dst_h,
                                 uint32_t bg_hex, uint8_t opa);
lv_draw_buf_t *ui_artwork_downscale_cover(const lv_draw_buf_t *src, uint32_t max_side);

#endif
