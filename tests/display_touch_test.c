#include <assert.h>
#include <stdio.h>
#include "display.h"

int main(void)
{
    DisplayTouch touch;
    uint8_t packet[] = {1, 0, 100, 0, 200};
    assert(display_decode_touch(packet, &touch));
    assert(touch.pressed && touch.x == 200 && touch.y == 100);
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
