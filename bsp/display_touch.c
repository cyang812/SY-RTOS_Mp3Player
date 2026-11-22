#include "display.h"

bool display_decode_touch(const uint8_t packet[5], DisplayTouch *touch)
{
    uint16_t raw_x;
    uint16_t raw_y;
    if (packet == NULL || touch == NULL) {
        return false;
    }
    touch->pressed = false;
    touch->x = 0;
    touch->y = 0;
    if ((packet[0] & 0x0FU) > 5) {
        return false;
    }
    if ((packet[0] & 0x0FU) == 0 || (packet[1] >> 6) == 1) {
        return true;
    }
    raw_x = (uint16_t)(((uint16_t)(packet[1] & 0x0FU) << 8) | packet[2]);
    raw_y = (uint16_t)(((uint16_t)(packet[3] & 0x0FU) << 8) | packet[4]);
    if (raw_y >= DISPLAY_WIDTH || raw_x >= DISPLAY_HEIGHT) {
        return false;
    }
    touch->x = raw_y;
    touch->y = raw_x;
    touch->pressed = true;
    return true;
}
