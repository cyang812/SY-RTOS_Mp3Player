#ifndef UI_GESTURE_H
#define UI_GESTURE_H

#include <stdbool.h>
#include <stdint.h>
#include "display.h"

typedef enum {
    UI_GESTURE_NONE = 0,
    UI_GESTURE_SWIPE_LEFT,
    UI_GESTURE_SWIPE_RIGHT,
    UI_GESTURE_SWIPE_UP,
    UI_GESTURE_SWIPE_DOWN,
    UI_GESTURE_LONG_PRESS
} UiGestureEvent;

typedef struct {
    bool active;
    bool dragging_edge_vol;
    bool long_press_sent;
    int16_t start_x, start_y;
    int16_t smooth_x, smooth_y;
    int16_t edge_anchor_y;
    uint32_t start_ms;
    uint8_t hw_gesture;
} UiGestureTracker;

typedef struct {
    UiGestureEvent event;
    int16_t start_x, start_y;
    int16_t smooth_x, smooth_y;
    int16_t edge_volume_delta; /* signed % step when dragging right edge (x >= 444) */
    bool consume_click;        /* true when swipe/edge-drag should suppress normal LVGL click */
} UiGestureOutput;

void ui_gesture_reset(UiGestureTracker *tracker);
void ui_gesture_update(UiGestureTracker *tracker, const DisplayTouch *raw,
                       uint32_t now_ms, bool allow_edge_volume,
                       UiGestureOutput *out);

#endif
