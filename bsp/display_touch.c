#include "display.h"
#include <string.h>

static bool decode_point(const uint8_t raw[4], uint16_t *x, uint16_t *y, bool *pressed)
{
    uint8_t event;
    uint16_t raw_x;
    uint16_t raw_y;
    *x = 0U;
    *y = 0U;
    *pressed = false;
    event = raw[0] >> 6;
    if (event == 1U || event == 3U) {
        return true;
    }
    raw_x = (uint16_t)(((uint16_t)(raw[0] & 0x0FU) << 8) | raw[1]);
    raw_y = (uint16_t)(((uint16_t)(raw[2] & 0x0FU) << 8) | raw[3]);
    if (raw_y >= DISPLAY_WIDTH || raw_x >= DISPLAY_HEIGHT) {
        return false;
    }
    /* Match the 180-degree display rotation so touch aligns with rendered pixels. */
    *x = (uint16_t)((DISPLAY_WIDTH - 1U) - raw_y);
    *y = (uint16_t)((DISPLAY_HEIGHT - 1U) - raw_x);
    *pressed = true;
    return true;
}

bool display_decode_touch(const uint8_t packet[5], DisplayTouch *touch)
{
    uint8_t count;
    if (touch != NULL) {
        memset(touch, 0, sizeof *touch);
    }
    if (packet == NULL || touch == NULL) {
        return false;
    }
    count = packet[0] & 0x0FU;
    /* FT5336 leaves TD_STATUS at 0xFF/0x0F after reset until the first touch. */
    if (count == 0x0FU) {
        return true;
    }
    if (count > 5U) {
        return false;
    }
    if (count == 0U) {
        return true;
    }
    if (!decode_point(&packet[1], &touch->x, &touch->y, &touch->pressed)) {
        return false;
    }
    touch->point_count = touch->pressed ? 1U : 0U;
    return true;
}

bool display_decode_touch_ex(const uint8_t packet[14], DisplayTouch *touch)
{
    uint8_t count;
    uint16_t x1 = 0U;
    uint16_t y1 = 0U;
    bool pressed1 = false;
    uint16_t x2 = 0U;
    uint16_t y2 = 0U;
    bool pressed2 = false;
    if (touch != NULL) {
        memset(touch, 0, sizeof *touch);
    }
    if (packet == NULL || touch == NULL) {
        return false;
    }
    count = packet[1] & 0x0FU;
    /* FT5336 leaves TD_STATUS at 0xFF/0x0F after reset until the first touch. */
    if (count == 0x0FU) {
        return true;
    }
    if (count > 5U) {
        return false;
    }
    if (count >= 1U && !decode_point(&packet[2], &x1, &y1, &pressed1)) {
        return false;
    }
    if (count >= 2U && !decode_point(&packet[8], &x2, &y2, &pressed2)) {
        return false;
    }
    touch->x = x1;
    touch->y = y1;
    touch->pressed = pressed1;
    touch->gesture = packet[0];
    touch->point_count = count;
    touch->weight = pressed1 ? packet[6] : 0U;
    touch->x2 = x2;
    touch->y2 = y2;
    touch->pressed2 = pressed2;
    return true;
}
