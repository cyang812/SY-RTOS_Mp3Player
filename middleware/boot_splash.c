#include "boot_splash.h"
#include <stddef.h>

/* Quarter-wave sine table in Q10 (0..1024) for 0..90 degrees; zero FPU usage. */
static const int16_t sin_q10[91] = {
       0,   18,   36,   54,   71,   89,  107,  125,  143,  160,
     178,  195,  213,  230,  248,  265,  282,  299,  316,  333,
     350,  367,  384,  400,  416,  433,  449,  465,  481,  496,
     512,  527,  543,  558,  573,  587,  602,  616,  630,  644,
     658,  672,  685,  698,  711,  724,  737,  749,  761,  773,
     784,  796,  807,  818,  828,  839,  849,  859,  868,  878,
     887,  896,  904,  912,  920,  928,  935,  943,  949,  956,
     962,  968,  974,  979,  984,  989,  994,  998, 1002, 1005,
    1008, 1011, 1014, 1016, 1018, 1020, 1022, 1023, 1023, 1024,
    1024
};

typedef struct {
    char ch;
    uint8_t rows[7];
} SplashGlyph;

/* Crisp 5x7 uppercase glyphs covering "SY-RTOS" and "DIGITAL AUDIO PLAYER". */
static const SplashGlyph splash_font[] = {
    {' ', {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},
    {'-', {0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00}},
    {'A', {0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}},
    {'D', {0x1E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1E}},
    {'E', {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F}},
    {'G', {0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F}},
    {'I', {0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E}},
    {'L', {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F}},
    {'O', {0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}},
    {'P', {0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10}},
    {'R', {0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11}},
    {'S', {0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E}},
    {'T', {0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04}},
    {'U', {0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}},
    {'Y', {0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04}}
};

static uint16_t pack_rgb565(uint32_t r, uint32_t g, uint32_t b)
{
    if (r > 255U) r = 255U;
    if (g > 255U) g = 255U;
    if (b > 255U) b = 255U;
    return (uint16_t)(((r >> 3U) << 11U) | ((g >> 2U) << 5U) | (b >> 3U));
}

static void blend_rgb(uint32_t *r, uint32_t *g, uint32_t *b,
                      uint32_t tr, uint32_t tg, uint32_t tb, uint32_t alpha256)
{
    uint32_t inv;
    if (alpha256 == 0U) {
        return;
    }
    if (alpha256 >= 256U) {
        *r = tr;
        *g = tg;
        *b = tb;
        return;
    }
    inv = 256U - alpha256;
    *r = (*r * inv + tr * alpha256 + 128U) >> 8U;
    *g = (*g * inv + tg * alpha256 + 128U) >> 8U;
    *b = (*b * inv + tb * alpha256 + 128U) >> 8U;
}

static uint32_t isqrt32(uint32_t value)
{
    uint32_t root = 0U;
    uint32_t bit = UINT32_C(1) << 30U;
    while (bit > value) {
        bit >>= 2U;
    }
    while (bit != 0U) {
        if (value >= root + bit) {
            value -= root + bit;
            root = (root >> 1U) + bit;
        } else {
            root >>= 1U;
        }
        bit >>= 2U;
    }
    return root;
}

static int32_t fast_sin_q10(uint32_t deg)
{
    uint32_t a = deg % 360U;
    if (a <= 90U) return sin_q10[a];
    if (a <= 180U) return sin_q10[180U - a];
    if (a <= 270U) return -sin_q10[a - 180U];
    return -sin_q10[360U - a];
}

static int32_t fast_cos_q10(uint32_t deg)
{
    return fast_sin_q10(deg + 90U);
}

/* Smooth 4-subpixel edge coverage (0..256) for radius_q4 (16x pixel units). */
static uint32_t edge_alpha_q4(uint32_t dist_q4, uint32_t radius_q4)
{
    if (dist_q4 + 8U <= radius_q4) {
        return 256U;
    }
    if (dist_q4 >= radius_q4 + 8U) {
        return 0U;
    }
    return ((radius_q4 + 8U - dist_q4) * 256U) / 16U;
}

/* Rounded-square signed distance in Q4 (16x subpixels) for centered box of half_q4 and corner_q4. */
static uint32_t rounded_box_dist_q4(int32_t abs_dx_q4, int32_t abs_dy_q4,
                                    int32_t inner_q4, uint32_t corner_q4)
{
    int32_t qx = abs_dx_q4 - inner_q4;
    int32_t qy = abs_dy_q4 - inner_q4;
    if (qx <= 0 && qy <= 0) {
        int32_t m = qx > qy ? qx : qy;
        int32_t inside = (int32_t)corner_q4 + m;
        return inside > 0 ? (uint32_t)(corner_q4 - (uint32_t)(-m)) : 0U;
    }
    {
        uint32_t ux = qx > 0 ? (uint32_t)qx : 0U;
        uint32_t uy = qy > 0 ? (uint32_t)qy : 0U;
        return isqrt32(ux * ux + uy * uy);
    }
}

static void backdrop_rgb_at(int32_t dx, int32_t dy, uint32_t *r, uint32_t *g, uint32_t *b)
{
    /* Radial glow centered at (width/2, 86): #172C3F -> #101B27 -> #0B131C. */
    uint32_t d2 = (uint32_t)(dx * dx + dy * dy);
    if (d2 < 14400U) {
        uint32_t t = (d2 * 256U) / 14400U;
        *r = (23U * (256U - t) + 16U * t) >> 8U;
        *g = (44U * (256U - t) + 27U * t) >> 8U;
        *b = (63U * (256U - t) + 39U * t) >> 8U;
    } else if (d2 < 62500U) {
        uint32_t t = ((d2 - 14400U) * 256U) / (62500U - 14400U);
        *r = (16U * (256U - t) + 11U * t) >> 8U;
        *g = (27U * (256U - t) + 19U * t) >> 8U;
        *b = (39U * (256U - t) + 28U * t) >> 8U;
    } else {
        *r = 11U;
        *g = 19U;
        *b = 28U;
    }
}

static void render_vinyl_strided(uint16_t *pixels, uint32_t size, uint32_t stride,
                                 uint32_t angle_deg, bool card_frame)
{
    int32_t ca;
    int32_t sa;
    int32_t center_2x;
    uint32_t disc_r_q4;
    uint32_t label_r_q4;
    uint32_t spindle_r_q4;
    uint32_t g1_q4, g2_q4, g3_q4;
    uint32_t y;

    if (pixels == NULL || size < 16U || stride < size) {
        return;
    }
    ca = fast_cos_q10(angle_deg);
    sa = fast_sin_q10(angle_deg);
    center_2x = (int32_t)(size - 1U);
    disc_r_q4 = (size * (card_frame ? 42U : 41U) * 16U) / 104U;
    label_r_q4 = (size * 15U * 16U) / 104U;
    spindle_r_q4 = (size * 7U * 8U) / 104U; /* ~3.5 px at 104x104 */
    g1_q4 = (disc_r_q4 * 84U) / 100U;
    g2_q4 = (disc_r_q4 * 69U) / 100U;
    g3_q4 = (disc_r_q4 * 54U) / 100U;

    for (y = 0U; y < size; ++y) {
        uint32_t x;
        int32_t dy_q4 = ((int32_t)(2U * y) - center_2x) * 8;
        for (x = 0U; x < size; ++x) {
            int32_t dx_q4 = ((int32_t)(2U * x) - center_2x) * 8;
            uint32_t dist_q4 = isqrt32((uint32_t)(dx_q4 * dx_q4 + dy_q4 * dy_q4));
            uint32_t r = 16U, g = 27U, b = 39U; /* #101B27 Now Playing bg */

            if (card_frame) {
                int32_t half_q4 = (int32_t)(size * 8U) - 8;
                uint32_t corner_q4 = 10U * 16U;
                int32_t inner_q4 = half_q4 - (int32_t)corner_q4;
                int32_t adx = dx_q4 < 0 ? -dx_q4 : dx_q4;
                int32_t ady = dy_q4 < 0 ? -dy_q4 : dy_q4;
                uint32_t box_d = rounded_box_dist_q4(adx, ady, inner_q4, corner_q4);
                uint32_t outer_cov = edge_alpha_q4(box_d, corner_q4);
                if (outer_cov != 0U) {
                    uint32_t diag = ((x + y) * 256U) / (2U * size);
                    uint32_t cr = (22U * (256U - diag) + 13U * diag) >> 8U;
                    uint32_t cg = (42U * (256U - diag) + 24U * diag) >> 8U;
                    uint32_t cb = (58U * (256U - diag) + 35U * diag) >> 8U;
                    /* 1-px #244457 card border */
                    if (box_d + 20U >= corner_q4) {
                        uint32_t ba = box_d >= corner_q4 ? 256U : ((box_d + 20U - corner_q4) * 256U) / 20U;
                        blend_rgb(&cr, &cg, &cb, 36U, 68U, 87U, ba);
                    }
                    blend_rgb(&r, &g, &b, cr, cg, cb, outer_cov);
                }
            } else {
                r = 16U;
                g = 27U;
                b = 39U;
                backdrop_rgb_at(dx_q4 / 16, dy_q4 / 16, &r, &g, &b);
            }

            /* Vinyl disc body + rim + sheen + concentric grooves */
            {
                uint32_t disc_cov = edge_alpha_q4(dist_q4, disc_r_q4);
                if (disc_cov != 0U) {
                    uint32_t rad_t = dist_q4 < disc_r_q4 ? (dist_q4 * 256U) / disc_r_q4 : 256U;
                    uint32_t dr = (34U * (256U - rad_t) + 14U * rad_t) >> 8U;
                    uint32_t dg = (51U * (256U - rad_t) + 22U * rad_t) >> 8U;
                    uint32_t db = (68U * (256U - rad_t) + 32U * rad_t) >> 8U;

                    /* Rotating dual-lobe specular sheen in Q10 */
                    if (dist_q4 > label_r_q4 && dist_q4 + 12U < disc_r_q4) {
                        int32_t u = (dx_q4 * ca + dy_q4 * sa) >> 10;
                        int32_t v = (-dx_q4 * sa + dy_q4 * ca) >> 10;
                        uint32_t au = (uint32_t)(u < 0 ? -u : u);
                        uint32_t av = (uint32_t)(v < 0 ? -v : v);
                        if (au > av * 2U && au > 0U) {
                            uint32_t fan = ((au - av * 2U) * 256U) / au;
                            uint32_t inten = (fan * fan) >> 8U;
                            if (u >= 0) {
                                blend_rgb(&dr, &dg, &db, 88U, 219U, 202U, (inten * 88U) >> 8U);
                            } else {
                                blend_rgb(&dr, &dg, &db, 210U, 245U, 255U, (inten * 54U) >> 8U);
                            }
                        }
                    }

                    /* Three subtle concentric groove highlights */
                    {
                        uint32_t d1 = dist_q4 > g1_q4 ? dist_q4 - g1_q4 : g1_q4 - dist_q4;
                        uint32_t d2 = dist_q4 > g2_q4 ? dist_q4 - g2_q4 : g2_q4 - dist_q4;
                        uint32_t d3 = dist_q4 > g3_q4 ? dist_q4 - g3_q4 : g3_q4 - dist_q4;
                        uint32_t dmin = d1 < d2 ? d1 : d2;
                        if (d3 < dmin) dmin = d3;
                        if (dmin < 12U) {
                            uint32_t ga = ((12U - dmin) * 46U) / 12U;
                            blend_rgb(&dr, &dg, &db, 160U, 224U, 234U, ga);
                        }
                    }

                    /* Outer #2E4D62 rim */
                    if (dist_q4 + 22U >= disc_r_q4) {
                        uint32_t ra = dist_q4 >= disc_r_q4 ? 256U : ((dist_q4 + 22U - disc_r_q4) * 256U) / 22U;
                        blend_rgb(&dr, &dg, &db, 46U, 77U, 98U, ra);
                    }

                    /* Center label (#58DBCA -> #176B72 diagonal gradient) with dark ring */
                    {
                        uint32_t lcov = edge_alpha_q4(dist_q4, label_r_q4 + 14U);
                        if (lcov != 0U) {
                            blend_rgb(&dr, &dg, &db, 13U, 24U, 35U, lcov);
                        }
                        lcov = edge_alpha_q4(dist_q4, label_r_q4);
                        if (lcov != 0U) {
                            int32_t span = (int32_t)label_r_q4 * 2;
                            int32_t pos = dx_q4 + dy_q4 + (int32_t)label_r_q4 * 2;
                            uint32_t lt = pos <= 0 ? 0U : (pos >= span * 2 ? 256U : (uint32_t)((pos * 256) / (span * 2)));
                            uint32_t lr = (88U * (256U - lt) + 23U * lt) >> 8U;
                            uint32_t lg = (219U * (256U - lt) + 107U * lt) >> 8U;
                            uint32_t lb = (202U * (256U - lt) + 114U * lt) >> 8U;
                            blend_rgb(&dr, &dg, &db, lr, lg, lb, lcov);
                        }
                    }

                    /* Spindle hole (#101B27 = 16, 27, 39) */
                    {
                        uint32_t scov = edge_alpha_q4(dist_q4, spindle_r_q4);
                        if (scov != 0U) {
                            blend_rgb(&dr, &dg, &db, 16U, 27U, 39U, scov);
                        }
                    }

                    blend_rgb(&r, &g, &b, dr, dg, db, disc_cov);
                }
            }

            pixels[y * stride + x] = pack_rgb565(r, g, b);
        }
    }
}

void boot_splash_render_vinyl(uint16_t *pixels, uint32_t size,
                              uint32_t angle_deg, bool card_frame)
{
    render_vinyl_strided(pixels, size, size, angle_deg, card_frame);
}

static const uint8_t *find_glyph_rows(char ch)
{
    size_t i;
    for (i = 0U; i < sizeof splash_font / sizeof splash_font[0]; ++i) {
        if (splash_font[i].ch == ch) {
            return splash_font[i].rows;
        }
    }
    return splash_font[0].rows;
}

static void draw_text_centered(uint16_t *fb, uint32_t width, uint32_t height,
                               uint32_t top_y, const char *text, uint32_t scale,
                               uint32_t spacing_px, uint16_t color)
{
    size_t len = 0U;
    uint32_t glyph_w = 5U * scale;
    uint32_t total_w;
    uint32_t cursor_x;
    size_t i;

    while (text[len] != '\0') {
        ++len;
    }
    if (len == 0U || scale == 0U) {
        return;
    }
    total_w = (uint32_t)len * glyph_w + (uint32_t)(len - 1U) * spacing_px;
    cursor_x = width > total_w ? (width - total_w) / 2U : 0U;

    for (i = 0U; i < len; ++i) {
        const uint8_t *rows = find_glyph_rows(text[i]);
        uint32_t row;
        for (row = 0U; row < 7U; ++row) {
            uint8_t bits = rows[row];
            uint32_t col;
            for (col = 0U; col < 5U; ++col) {
                if ((bits & (1U << (4U - col))) != 0U) {
                    uint32_t sy;
                    for (sy = 0U; sy < scale; ++sy) {
                        uint32_t py = top_y + row * scale + sy;
                        if (py < height) {
                            uint32_t sx;
                            for (sx = 0U; sx < scale; ++sx) {
                                uint32_t px = cursor_x + col * scale + sx;
                                if (px < width) {
                                    fb[py * width + px] = color;
                                }
                            }
                        }
                    }
                }
            }
        }
        cursor_x += glyph_w + spacing_px;
    }
}

void boot_splash_render_screen(uint16_t *framebuffer, uint32_t width, uint32_t height)
{
    uint32_t cx;
    uint32_t cy = 86U;
    uint32_t vx0;
    uint32_t vy0;
    uint32_t y;

    if (framebuffer == NULL || width < BOOT_SPLASH_VINYL_SIZE || height < 220U) {
        return;
    }
    cx = width / 2U;

    for (y = 0U; y < height; ++y) {
        uint32_t x;
        int32_t dy = (int32_t)y - (int32_t)cy;
        for (x = 0U; x < width; ++x) {
            int32_t dx = (int32_t)x - (int32_t)cx;
            uint32_t r, g, b;
            backdrop_rgb_at(dx, dy, &r, &g, &b);
            framebuffer[y * width + x] = pack_rgb565(r, g, b);
        }
    }

    vx0 = cx - BOOT_SPLASH_VINYL_SIZE / 2U;
    vy0 = cy - BOOT_SPLASH_VINYL_SIZE / 2U;
    render_vinyl_strided(framebuffer + vy0 * width + vx0,
                         BOOT_SPLASH_VINYL_SIZE, width, 0U, false);

    draw_text_centered(framebuffer, width, height, 142U, "SY-RTOS",
                       3U, 6U, pack_rgb565(255U, 255U, 255U));
    draw_text_centered(framebuffer, width, height, 174U, "DIGITAL AUDIO PLAYER",
                       1U, 3U, pack_rgb565(125U, 162U, 186U));

    /* 200x6 rounded progress bar at y = 204..209 with 8% initial cyan-teal fill */
    {
        uint32_t bar_w = 200U;
        uint32_t bar_h = 6U;
        uint32_t bar_x = cx - bar_w / 2U;
        uint32_t bar_y = 204U;
        uint32_t fill_w = 16U;
        uint16_t track_col = pack_rgb565(26U, 45U, 63U);
        for (y = 0U; y < bar_h; ++y) {
            uint32_t x;
            for (x = 0U; x < bar_w; ++x) {
                if ((y == 0U || y == bar_h - 1U) && (x == 0U || x == bar_w - 1U)) {
                    continue;
                }
                if (x < fill_w) {
                    uint32_t t = (x * 256U) / fill_w;
                    uint32_t r = (23U * (256U - t) + 88U * t) >> 8U;
                    uint32_t g = (107U * (256U - t) + 219U * t) >> 8U;
                    uint32_t b = (114U * (256U - t) + 202U * t) >> 8U;
                    framebuffer[(bar_y + y) * width + (bar_x + x)] = pack_rgb565(r, g, b);
                } else {
                    framebuffer[(bar_y + y) * width + (bar_x + x)] = track_col;
                }
            }
        }
    }
}
