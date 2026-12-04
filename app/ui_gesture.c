#include "ui_gesture.h"
#include <string.h>

enum {
    UI_GESTURE_EMA_SNAP_DIST = 24,
    UI_GESTURE_EDGE_MIN_X = 444,
    UI_GESTURE_EDGE_MIN_Y = 44,
    UI_GESTURE_EDGE_MAX_Y = 220,
    UI_GESTURE_EDGE_START_DY = 8,
    UI_GESTURE_EDGE_PX_PER_STEP = 2,
    UI_GESTURE_EDGE_MAX_DELTA = 100,
    UI_GESTURE_LONG_PRESS_MAX_DRIFT = 12,
    UI_GESTURE_SWIPE_HORIZ_MIN = 48,
    UI_GESTURE_SWIPE_HORIZ_SLOW_MIN = 96,
    UI_GESTURE_SWIPE_VERT_MIN = 40,
    UI_GESTURE_SWIPE_VERT_SLOW_MIN = 80
};

#define UI_GESTURE_LONG_PRESS_MS 600U
#define UI_GESTURE_SWIPE_FAST_MS 450U

static int32_t abs32(int32_t value)
{
    return (value < 0) ? -value : value;
}

static int16_t clamp_coord(uint16_t value)
{
    return (value > 32767U) ? 32767 : (int16_t)value;
}

/*
 * Map raw FT5336 GEST_ID codes directly to UI swipe directions.
 * Software (dx, dy, dt_ms) evaluation runs first in logical 180-deg-rotated
 * screen coordinates so physical swipes meeting software thresholds always win;
 * verify GEST_ID axis polarity on hardware if short flicks rely on the panel detector.
 */
static UiGestureEvent map_hw_gesture(uint8_t gesture)
{
    switch (gesture) {
    case DISPLAY_GESTURE_MOVE_LEFT:
        return UI_GESTURE_SWIPE_LEFT;
    case DISPLAY_GESTURE_MOVE_RIGHT:
        return UI_GESTURE_SWIPE_RIGHT;
    case DISPLAY_GESTURE_MOVE_UP:
        return UI_GESTURE_SWIPE_UP;
    case DISPLAY_GESTURE_MOVE_DOWN:
        return UI_GESTURE_SWIPE_DOWN;
    default:
        return UI_GESTURE_NONE;
    }
}

void ui_gesture_reset(UiGestureTracker *tracker)
{
    if (tracker == NULL) {
        return;
    }
    memset(tracker, 0, sizeof *tracker);
}

void ui_gesture_update(UiGestureTracker *tracker, const DisplayTouch *raw,
                       uint32_t now_ms, bool allow_edge_volume,
                       UiGestureOutput *out)
{
    bool pressed;
    uint8_t raw_gesture;

    if (out != NULL) {
        memset(out, 0, sizeof *out);
    }
    if (tracker == NULL || out == NULL) {
        return;
    }

    pressed = (raw != NULL) && raw->pressed;
    raw_gesture = (raw != NULL) ? raw->gesture : DISPLAY_GESTURE_NONE;

    if (!tracker->active) {
        int16_t raw_x;
        int16_t raw_y;
        if (!pressed) {
            return;
        }
        raw_x = clamp_coord(raw->x);
        raw_y = clamp_coord(raw->y);
        tracker->active = true;
        tracker->dragging_edge_vol = false;
        tracker->long_press_sent = false;
        tracker->start_x = raw_x;
        tracker->start_y = raw_y;
        tracker->smooth_x = raw_x;
        tracker->smooth_y = raw_y;
        tracker->edge_anchor_y = raw_y;
        tracker->start_ms = now_ms;
        tracker->hw_gesture = raw_gesture;
        out->start_x = tracker->start_x;
        out->start_y = tracker->start_y;
        out->smooth_x = tracker->smooth_x;
        out->smooth_y = tracker->smooth_y;
        return;
    }

    if (pressed) {
        int16_t raw_x = clamp_coord(raw->x);
        int16_t raw_y = clamp_coord(raw->y);
        int32_t step_dist = abs32((int32_t)raw_x - (int32_t)tracker->smooth_x) +
                            abs32((int32_t)raw_y - (int32_t)tracker->smooth_y);
        int32_t dx;
        int32_t dy;
        int32_t abs_dx;
        int32_t abs_dy;
        uint32_t dt_ms;

        if (raw_gesture != DISPLAY_GESTURE_NONE) {
            tracker->hw_gesture = raw_gesture;
        }

        if (step_dist < UI_GESTURE_EMA_SNAP_DIST) {
            tracker->smooth_x = (int16_t)(((int32_t)tracker->smooth_x + (int32_t)raw_x) / 2);
            tracker->smooth_y = (int16_t)(((int32_t)tracker->smooth_y + (int32_t)raw_y) / 2);
        } else {
            tracker->smooth_x = raw_x;
            tracker->smooth_y = raw_y;
        }

        out->start_x = tracker->start_x;
        out->start_y = tracker->start_y;
        out->smooth_x = tracker->smooth_x;
        out->smooth_y = tracker->smooth_y;

        dx = (int32_t)tracker->smooth_x - (int32_t)tracker->start_x;
        dy = (int32_t)tracker->smooth_y - (int32_t)tracker->start_y;
        abs_dx = abs32(dx);
        abs_dy = abs32(dy);

        if (!tracker->dragging_edge_vol &&
            !tracker->long_press_sent &&
            allow_edge_volume &&
            tracker->start_x >= UI_GESTURE_EDGE_MIN_X &&
            tracker->start_y >= UI_GESTURE_EDGE_MIN_Y &&
            tracker->start_y <= UI_GESTURE_EDGE_MAX_Y &&
            abs_dy >= UI_GESTURE_EDGE_START_DY &&
            abs_dy > (abs_dx * 2)) {
            tracker->dragging_edge_vol = true;
        }

        if (tracker->dragging_edge_vol) {
            if (allow_edge_volume) {
                int32_t delta = ((int32_t)tracker->edge_anchor_y - (int32_t)tracker->smooth_y) /
                                UI_GESTURE_EDGE_PX_PER_STEP;
                if (delta > UI_GESTURE_EDGE_MAX_DELTA) {
                    delta = UI_GESTURE_EDGE_MAX_DELTA;
                } else if (delta < -UI_GESTURE_EDGE_MAX_DELTA) {
                    delta = -UI_GESTURE_EDGE_MAX_DELTA;
                }
                tracker->edge_anchor_y = (int16_t)((int32_t)tracker->edge_anchor_y -
                                                   (delta * UI_GESTURE_EDGE_PX_PER_STEP));
                out->edge_volume_delta = (int16_t)delta;
            }
            out->consume_click = true;
            return;
        }

        dt_ms = now_ms - tracker->start_ms;
        if (!tracker->long_press_sent &&
            dt_ms >= UI_GESTURE_LONG_PRESS_MS &&
            abs_dx <= UI_GESTURE_LONG_PRESS_MAX_DRIFT &&
            abs_dy <= UI_GESTURE_LONG_PRESS_MAX_DRIFT) {
            tracker->long_press_sent = true;
            out->event = UI_GESTURE_LONG_PRESS;
        }
        return;
    }

    {
        int16_t start_x = tracker->start_x;
        int16_t start_y = tracker->start_y;
        int16_t smooth_x = tracker->smooth_x;
        int16_t smooth_y = tracker->smooth_y;
        bool dragging_edge_vol = tracker->dragging_edge_vol;
        bool long_press_sent = tracker->long_press_sent;
        uint32_t dt_ms = now_ms - tracker->start_ms;
        uint8_t hw_gesture = (raw_gesture != DISPLAY_GESTURE_NONE) ? raw_gesture : tracker->hw_gesture;

        ui_gesture_reset(tracker);

        out->start_x = start_x;
        out->start_y = start_y;
        out->smooth_x = smooth_x;
        out->smooth_y = smooth_y;

        if (dragging_edge_vol) {
            out->consume_click = true;
            return;
        }
        if (long_press_sent) {
            return;
        }

        {
            int32_t dx = (int32_t)smooth_x - (int32_t)start_x;
            int32_t dy = (int32_t)smooth_y - (int32_t)start_y;
            int32_t abs_dx = abs32(dx);
            int32_t abs_dy = abs32(dy);

            if (abs_dx >= UI_GESTURE_SWIPE_HORIZ_MIN &&
                abs_dx > (abs_dy * 2) &&
                (dt_ms <= UI_GESTURE_SWIPE_FAST_MS || abs_dx >= UI_GESTURE_SWIPE_HORIZ_SLOW_MIN)) {
                out->event = (dx < 0) ? UI_GESTURE_SWIPE_LEFT : UI_GESTURE_SWIPE_RIGHT;
                out->consume_click = true;
            } else if (abs_dy >= UI_GESTURE_SWIPE_VERT_MIN &&
                       abs_dy > (abs_dx * 2) &&
                       (dt_ms <= UI_GESTURE_SWIPE_FAST_MS || abs_dy >= UI_GESTURE_SWIPE_VERT_SLOW_MIN)) {
                out->event = (dy < 0) ? UI_GESTURE_SWIPE_UP : UI_GESTURE_SWIPE_DOWN;
                out->consume_click = true;
            } else {
                UiGestureEvent hw_event = map_hw_gesture(hw_gesture);
                if (hw_event != UI_GESTURE_NONE) {
                    out->event = hw_event;
                    out->consume_click = true;
                }
            }
        }
    }
}
