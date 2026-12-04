#include "display.h"

bool display_decode_touch(const uint8_t packet[5], DisplayTouch *touch)
{
    uint8_t count;
    uint8_t event;
    uint16_t raw_x;
    uint16_t raw_y;
    if (packet == NULL || touch == NULL) {
        return false;
    }
    touch->pressed = false;
    touch->x = 0;
    touch->y = 0;
    count = packet[0] & 0x0FU;
    /* FT5336 leaves TD_STATUS at 0xFF/0x0F after reset until the first touch. */
    if (count == 0x0FU) {
        return true;
    }
    if (count > 5U) {
        return false;
    }
    event = packet[1] >> 6;
    if (count == 0U || event == 1U || event == 3U) {
        return true;
    }
    raw_x = (uint16_t)(((uint16_t)(packet[1] & 0x0FU) << 8) | packet[2]);
    raw_y = (uint16_t)(((uint16_t)(packet[3] & 0x0FU) << 8) | packet[4]);
    if (raw_y >= DISPLAY_WIDTH || raw_x >= DISPLAY_HEIGHT) {
        return false;
    }
    /* Match the 180-degree display rotation so touch aligns with rendered pixels. */
    touch->x = (uint16_t)((DISPLAY_WIDTH - 1U) - raw_y);
    touch->y = (uint16_t)((DISPLAY_HEIGHT - 1U) - raw_x);
    touch->pressed = true;
    return true;
}
