#ifndef DISPLAY_H
#define DISPLAY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define DISPLAY_WIDTH 480U
#define DISPLAY_HEIGHT 272U
#define DISPLAY_FB0_ADDR 0xC0000000U
#define DISPLAY_FB1_ADDR 0xC003FC00U
#define DISPLAY_FB_BYTES (DISPLAY_WIDTH * DISPLAY_HEIGHT * 2U)
#define DISPLAY_HUD_WIDTH 480U
#define DISPLAY_HUD_HEIGHT 36U
#define DISPLAY_DMA2D_FMT_RGB565   0U
#define DISPLAY_DMA2D_FMT_ARGB8888 1U
#ifndef DISPLAY_RENDER_MODE_DIRECT
#define DISPLAY_RENDER_MODE_DIRECT 0
#endif
#define DISPLAY_QSPI_FONT_BYTES        0x00800000U
#define DISPLAY_QSPI_OTA_DWL_BASE      0x00800000U
#define DISPLAY_QSPI_OTA_DWL_BYTES     0x000C1000U
#define DISPLAY_QSPI_OTA_RECEIPT_BASE  0x009FD000U
#define DISPLAY_QSPI_OTA_RECEIPT_BYTES 0x00001000U
#define DISPLAY_QSPI_JOURNAL_BASE      0x00FFE000U
#define DISPLAY_QSPI_JOURNAL_BYTES     0x00002000U

#define DISPLAY_GESTURE_NONE       0x00U
#define DISPLAY_GESTURE_MOVE_UP    0x10U
#define DISPLAY_GESTURE_MOVE_RIGHT 0x14U
#define DISPLAY_GESTURE_MOVE_DOWN  0x18U
#define DISPLAY_GESTURE_MOVE_LEFT  0x1CU
#define DISPLAY_GESTURE_ZOOM_IN    0x48U
#define DISPLAY_GESTURE_ZOOM_OUT   0x49U

typedef struct {
    uint16_t x;
    uint16_t y;
    bool pressed;
    uint8_t gesture;
    uint8_t point_count;
    uint8_t weight;
    uint16_t x2;
    uint16_t y2;
    bool pressed2;
} DisplayTouch;

typedef struct {
    uint32_t stage;
    uint32_t hal_status;
    uint32_t touch_errors;
    uint32_t qspi_error;
    uint32_t touch_identity;
    uint32_t dma2d_ops;
    uint32_t dma2d_errors;
    uint32_t vsync_waits;
    uint32_t vsync_timeouts;
    uint32_t active_fb;
    uint8_t layer0_alpha;
    bool hud_visible;
} DisplayDiagnostics;

bool display_init(void);
bool display_enable_task_sync(void);
void display_ltdc_irq(void);
void display_dma2d_irq(void);
void display_dcache_clean_range(const void *addr, size_t bytes);
void display_dcache_invalidate_range(void *addr, size_t bytes);
bool display_dma2d_fill_rgb565(uint16_t *dst, uint32_t dst_stride_px,
                               uint32_t width, uint32_t height,
                               uint32_t argb8888_color, uint8_t opa);
bool display_dma2d_blit_to_rgb565(uint16_t *dst, uint32_t dst_stride_px,
                                  const void *src, uint32_t src_stride_px,
                                  uint32_t src_format,
                                  uint32_t width, uint32_t height, uint8_t opa);
void display_set_backlight(bool on);
bool display_backlight_enabled(void);
bool display_flush(int32_t x1, int32_t y1, int32_t x2, int32_t y2, const uint16_t *pixels);
bool display_flush_ex(int32_t x1, int32_t y1, int32_t x2, int32_t y2,
                      const uint16_t *pixels, bool is_last);
uint16_t *display_framebuffer(uint32_t index);
bool display_present_framebuffer(uint32_t index);
bool display_set_alpha(uint8_t alpha);
uint16_t *display_hud_buffer(void);
bool display_hud_show(uint16_t y_pos, uint8_t alpha);
void display_hud_hide(void);
bool display_touch(DisplayTouch *touch);
bool display_decode_touch(const uint8_t packet[5], DisplayTouch *touch);
bool display_decode_touch_ex(const uint8_t packet[14], DisplayTouch *touch);
const uint8_t *display_font_memory(size_t *capacity);
bool display_bkpsram_read_words(uint32_t offset_bytes, uint32_t *words, size_t word_count);
bool display_bkpsram_write_words(uint32_t offset_bytes, const uint32_t *words, size_t word_count);
bool display_qspi_read(uint32_t offset, uint8_t *data, size_t bytes);
bool display_qspi_erase_4k(uint32_t offset);
bool display_qspi_write(uint32_t offset, const uint8_t *data, size_t bytes);
void display_qspi_set_ota_quiesced(bool quiesced);
bool display_qspi_ota_quiesced(void);
bool display_qspi_ota_read(uint32_t offset, uint8_t *data, size_t bytes);
bool display_qspi_ota_erase_4k(uint32_t offset);
bool display_qspi_ota_write(uint32_t offset, const uint8_t *data, size_t bytes);
void display_get_diagnostics(DisplayDiagnostics *snapshot);

#endif
