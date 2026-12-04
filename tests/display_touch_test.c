#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "display.h"

int main(void)
{
    DisplayTouch touch;
    uint8_t packet[] = {1, 0, 100, 0, 200};
    memset(&touch, 0xA5, sizeof touch);
    assert(display_decode_touch(packet, &touch));
    assert(touch.pressed &&
           touch.x == (DISPLAY_WIDTH - 1U - 200U) &&
           touch.y == (DISPLAY_HEIGHT - 1U - 100U) &&
           touch.point_count == 1U &&
           touch.gesture == DISPLAY_GESTURE_NONE &&
           touch.weight == 0U &&
           touch.x2 == 0U && touch.y2 == 0U && !touch.pressed2);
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
               touch.y == (DISPLAY_HEIGHT - 1U) &&
               touch.point_count == 1U);
        assert(display_decode_touch(bottom_right_phys, &touch));
        assert(touch.pressed && touch.x == 0U && touch.y == 0U && touch.point_count == 1U);
    }
    packet[0] = 0;
    assert(display_decode_touch(packet, &touch) && !touch.pressed && touch.point_count == 0U);
    packet[0] = 1;
    packet[1] = 0x40;
    assert(display_decode_touch(packet, &touch) && !touch.pressed && touch.point_count == 0U);
    packet[1] = 0xC0;
    assert(display_decode_touch(packet, &touch) && !touch.pressed && touch.point_count == 0U);
    packet[1] = 0;
    packet[3] = 2;
    assert(!display_decode_touch(packet, &touch) && !touch.pressed);
    packet[0] = 6;
    assert(!display_decode_touch(packet, &touch));
    {
        uint8_t power_on[5] = {0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU};
        assert(display_decode_touch(power_on, &touch) && !touch.pressed && touch.point_count == 0U);
        power_on[0] = 0x0FU;
        assert(display_decode_touch(power_on, &touch) && !touch.pressed && touch.point_count == 0U);
    }
    assert(!display_decode_touch(NULL, &touch) && !touch.pressed);
    assert(!display_decode_touch(packet, NULL));

    {
        /* 14-byte burst 0x01..0x0E: MOVE_LEFT gesture, 2 active points, weight 42. */
        uint8_t burst[14] = {
            DISPLAY_GESTURE_MOVE_LEFT, 0x02U,
            0x80U, 100U, 0x00U, 200U, 42U, 0x00U,
            0x80U, 150U, 0x01U, 0x2CU, 30U, 0x00U /* raw_x=150, raw_y=300 */
        };
        assert(display_decode_touch_ex(burst, &touch));
        assert(touch.pressed &&
               touch.x == (DISPLAY_WIDTH - 1U - 200U) &&
               touch.y == (DISPLAY_HEIGHT - 1U - 100U));
        assert(touch.gesture == DISPLAY_GESTURE_MOVE_LEFT);
        assert(touch.point_count == 2U && touch.weight == 42U);
        assert(touch.pressed2 &&
               touch.x2 == (DISPLAY_WIDTH - 1U - 300U) &&
               touch.y2 == (DISPLAY_HEIGHT - 1U - 150U));

        /* Power-on 0xFF/0x0F reset state returns idle with zeroed gesture/points. */
        memset(burst, 0xFF, sizeof burst);
        assert(display_decode_touch_ex(burst, &touch));
        assert(!touch.pressed && !touch.pressed2 && touch.point_count == 0U &&
               touch.gesture == DISPLAY_GESTURE_NONE && touch.weight == 0U);

        /* Idle count == 0 preserves GEST_ID with no active touches or weight. */
        memset(burst, 0, sizeof burst);
        burst[0] = DISPLAY_GESTURE_MOVE_UP;
        burst[6] = 77U;
        assert(display_decode_touch_ex(burst, &touch));
        assert(!touch.pressed && !touch.pressed2 && touch.point_count == 0U &&
               touch.gesture == DISPLAY_GESTURE_MOVE_UP && touch.weight == 0U);

        /* Point 2 lift event (event == 1) leaves Point 1 pressed and Point 2 released. */
        memset(burst, 0, sizeof burst);
        burst[1] = 0x02U;
        burst[2] = 0x80U; burst[3] = 50U; burst[4] = 0x00U; burst[5] = 120U;
        burst[6] = 18U;
        burst[8] = 0x40U; burst[9] = 60U; burst[10] = 0x00U; burst[11] = 180U;
        assert(display_decode_touch_ex(burst, &touch));
        assert(touch.pressed &&
               touch.x == (DISPLAY_WIDTH - 1U - 120U) &&
               touch.y == (DISPLAY_HEIGHT - 1U - 50U) &&
               touch.weight == 18U &&
               !touch.pressed2 && touch.point_count == 2U);

        /* Out-of-bounds Point 2 (raw_y = 692 >= 480) fails decode cleanly. */
        burst[8] = 0x80U; burst[10] = 0x02U;
        assert(!display_decode_touch_ex(burst, &touch) && !touch.pressed && !touch.pressed2 &&
               touch.point_count == 0U && touch.gesture == DISPLAY_GESTURE_NONE);

        /* Out-of-bounds Point 2 (raw_x = 272 >= 272) fails decode cleanly. */
        burst[8] = 0x81U; burst[9] = 0x10U; burst[10] = 0x00U; burst[11] = 180U;
        assert(!display_decode_touch_ex(burst, &touch) && !touch.pressed && !touch.pressed2);

        /* Malformed touch count (> 5) and NULL pointers fail decode cleanly. */
        memset(burst, 0, sizeof burst);
        burst[1] = 0x06U;
        assert(!display_decode_touch_ex(burst, &touch) && !touch.pressed && !touch.pressed2);
        assert(!display_decode_touch_ex(NULL, &touch) && !touch.pressed && !touch.pressed2);
        assert(!display_decode_touch_ex(burst, NULL));
    }

    puts("PASS: touch orientation, 14-byte burst, release, power-on idle, malformed count and panel bounds");
    return 0;
}
