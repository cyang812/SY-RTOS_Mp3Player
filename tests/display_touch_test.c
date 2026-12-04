#include <assert.h>
#include <stdio.h>
#include "display.h"

int main(void)
{
    DisplayTouch touch;
    uint8_t packet[] = {1, 0, 100, 0, 200};
    assert(display_decode_touch(packet, &touch));
    assert(touch.pressed &&
           touch.x == (DISPLAY_WIDTH - 1U - 200U) &&
           touch.y == (DISPLAY_HEIGHT - 1U - 100U));
    {
        uint8_t top_left_phys[5] = {1, 0, 0, 0, 0};
        uint8_t bottom_right_phys[5] = {
            1,
            (uint8_t)((DISPLAY_HEIGHT - 1U) >> 8), (uint8_t)((DISPLAY_HEIGHT - 1U) & 0xFFU),
            (uint8_t)((DISPLAY_WIDTH - 1U) >> 8), (uint8_t)((DISPLAY_WIDTH - 1U) & 0xFFU)
        };
        assert(display_decode_touch(top_left_phys, &touch));
        assert(touch.pressed &&
               touch.x == (DISPLAY_WIDTH - 1U) &&
               touch.y == (DISPLAY_HEIGHT - 1U));
        assert(display_decode_touch(bottom_right_phys, &touch));
        assert(touch.pressed && touch.x == 0U && touch.y == 0U);
    }
    packet[0] = 0;
    assert(display_decode_touch(packet, &touch) && !touch.pressed);
    packet[0] = 1;
    packet[1] = 0x40;
    assert(display_decode_touch(packet, &touch) && !touch.pressed);
    packet[1] = 0xC0;
    assert(display_decode_touch(packet, &touch) && !touch.pressed);
    packet[1] = 0;
    packet[3] = 2;
    assert(!display_decode_touch(packet, &touch) && !touch.pressed);
    packet[0] = 6;
    assert(!display_decode_touch(packet, &touch));
    {
        uint8_t power_on[5] = {0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU};
        assert(display_decode_touch(power_on, &touch) && !touch.pressed);
        power_on[0] = 0x0FU;
        assert(display_decode_touch(power_on, &touch) && !touch.pressed);
    }
    puts("PASS: touch orientation, release, power-on idle, malformed count and panel bounds");
    return 0;
}
