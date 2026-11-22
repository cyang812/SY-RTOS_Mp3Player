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
    packet[1] = 0;
    packet[3] = 2;
    assert(!display_decode_touch(packet, &touch) && !touch.pressed);
    packet[0] = 6;
    assert(!display_decode_touch(packet, &touch));
    puts("PASS: touch orientation, release, malformed count and panel bounds");
    return 0;
}
