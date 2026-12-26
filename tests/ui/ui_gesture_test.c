#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "ui_gesture.h"

static DisplayTouch make_touch(uint16_t x, uint16_t y, bool pressed, uint8_t gesture)
{
    DisplayTouch touch;
    memset(&touch, 0, sizeof touch);
    touch.x = x;
    touch.y = y;
    touch.pressed = pressed;
    touch.gesture = gesture;
    touch.point_count = pressed ? 1U : 0U;
    return touch;
}

static void test_null_and_idle_guards(void)
{
    UiGestureTracker tracker;
    UiGestureOutput out;
    DisplayTouch pressed = make_touch(200U, 100U, true, DISPLAY_GESTURE_NONE);
    DisplayTouch idle_with_hw = make_touch(0U, 0U, false, DISPLAY_GESTURE_MOVE_LEFT);

    ui_gesture_reset(NULL);
    memset(&tracker, 0xA5, sizeof tracker);
    ui_gesture_reset(&tracker);
    assert(!tracker.active && !tracker.dragging_edge_vol && !tracker.long_press_sent);

    memset(&out, 0xA5, sizeof out);
    ui_gesture_update(NULL, &pressed, 10U, true, &out);
    assert(out.event == UI_GESTURE_NONE && !out.consume_click && out.edge_volume_delta == 0);

    ui_gesture_update(&tracker, &pressed, 10U, true, NULL);
    assert(!tracker.active);

    /* NULL raw while idle is a clean no-op. */
    memset(&out, 0xA5, sizeof out);
    ui_gesture_update(&tracker, NULL, 20U, true, &out);
    assert(!tracker.active && out.event == UI_GESTURE_NONE && !out.consume_click);

    /* Idle release packet carrying stale hw gesture must not emit a swipe. */
    ui_gesture_update(&tracker, &idle_with_hw, 30U, true, &out);
    assert(!tracker.active && out.event == UI_GESTURE_NONE && !out.consume_click);

    /* NULL raw while active acts as release. */
    ui_gesture_update(&tracker, &pressed, 40U, true, &out);
    assert(tracker.active);
    ui_gesture_update(&tracker, NULL, 100U, true, &out);
    assert(!tracker.active && out.event == UI_GESTURE_NONE && !out.consume_click);
}

static void test_horizontal_swipes(void)
{
    UiGestureTracker tracker;
    UiGestureOutput out;
    DisplayTouch t;

    ui_gesture_reset(&tracker);

    /* Fast horizontal swipe left: x 320 -> 240, dt = 180 ms. */
    t = make_touch(320U, 100U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 1000U, true, &out);
    assert(out.event == UI_GESTURE_NONE && !out.consume_click);
    t = make_touch(240U, 102U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 1150U, true, &out);
    assert(out.event == UI_GESTURE_NONE && out.smooth_x == 240);
    t = make_touch(0U, 0U, false, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 1180U, true, &out);
    assert(out.event == UI_GESTURE_SWIPE_LEFT && out.consume_click);
    assert(out.start_x == 320 && out.smooth_x == 240);
    assert(!tracker.active);

    /* Fast horizontal swipe right: x 120 -> 210, dt = 200 ms. */
    t = make_touch(120U, 90U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 2000U, true, &out);
    t = make_touch(210U, 95U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 2180U, true, &out);
    t = make_touch(0U, 0U, false, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 2200U, true, &out);
    assert(out.event == UI_GESTURE_SWIPE_RIGHT && out.consume_click);

    /* Exact fast horizontal boundary: |dx| == 48, dt == 450 ms succeeds. */
    t = make_touch(100U, 100U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 3000U, true, &out);
    t = make_touch(148U, 100U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 3400U, true, &out);
    t = make_touch(0U, 0U, false, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 3450U, true, &out);
    assert(out.event == UI_GESTURE_SWIPE_RIGHT && out.consume_click);

    /* Just below minimum displacement: |dx| == 47, dt == 100 ms fails. */
    t = make_touch(100U, 100U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 4000U, true, &out);
    t = make_touch(147U, 100U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 4080U, true, &out);
    t = make_touch(0U, 0U, false, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 4100U, true, &out);
    assert(out.event == UI_GESTURE_NONE && !out.consume_click);

    /* Slow long horizontal swipe: |dx| == 96, dt == 800 ms succeeds. */
    t = make_touch(100U, 100U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 5000U, true, &out);
    t = make_touch(196U, 100U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 5400U, true, &out);
    t = make_touch(0U, 0U, false, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 5800U, true, &out);
    assert(out.event == UI_GESTURE_SWIPE_RIGHT && out.consume_click);
}

static void test_vertical_swipes(void)
{
    UiGestureTracker tracker;
    UiGestureOutput out;
    DisplayTouch t;

    ui_gesture_reset(&tracker);

    /* Vertical swipe down: y 50 -> 110, dt = 160 ms. */
    t = make_touch(240U, 50U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 100U, true, &out);
    t = make_touch(244U, 110U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 240U, true, &out);
    t = make_touch(0U, 0U, false, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 260U, true, &out);
    assert(out.event == UI_GESTURE_SWIPE_DOWN && out.consume_click);

    /* Vertical swipe up: y 120 -> 60, dt = 160 ms. */
    t = make_touch(240U, 120U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 500U, true, &out);
    t = make_touch(238U, 60U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 640U, true, &out);
    t = make_touch(0U, 0U, false, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 660U, true, &out);
    assert(out.event == UI_GESTURE_SWIPE_UP && out.consume_click);

    /* Exact fast vertical boundary: |dy| == 40, dt == 450 ms succeeds. */
    t = make_touch(200U, 100U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 1000U, true, &out);
    t = make_touch(200U, 140U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 1400U, true, &out);
    t = make_touch(0U, 0U, false, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 1450U, true, &out);
    assert(out.event == UI_GESTURE_SWIPE_DOWN && out.consume_click);

    /* Slow long vertical swipe: |dy| == 80, dt == 800 ms succeeds. */
    t = make_touch(200U, 180U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 2000U, true, &out);
    t = make_touch(200U, 100U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 2400U, true, &out);
    t = make_touch(0U, 0U, false, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 2800U, true, &out);
    assert(out.event == UI_GESTURE_SWIPE_UP && out.consume_click);
}

static void test_rejected_diagonal_and_slow_drift(void)
{
    UiGestureTracker tracker;
    UiGestureOutput out;
    DisplayTouch t;

    ui_gesture_reset(&tracker);

    /* Diagonal drag: dx = 60, dy = 50 -> UI_GESTURE_NONE. */
    t = make_touch(100U, 100U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 100U, true, &out);
    t = make_touch(160U, 150U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 220U, true, &out);
    t = make_touch(0U, 0U, false, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 250U, true, &out);
    assert(out.event == UI_GESTURE_NONE && !out.consume_click);

    /* Exact 2:1 ratio (|dx| == |dy| * 2) is rejected since > is required. */
    t = make_touch(100U, 100U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 500U, true, &out);
    t = make_touch(160U, 130U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 600U, true, &out);
    t = make_touch(0U, 0U, false, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 650U, true, &out);
    assert(out.event == UI_GESTURE_NONE && !out.consume_click);

    /* Slow short horizontal drift: dx = 50, dt = 800 ms -> UI_GESTURE_NONE. */
    t = make_touch(100U, 100U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 1000U, true, &out);
    t = make_touch(150U, 100U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 1500U, true, &out);
    t = make_touch(0U, 0U, false, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 1800U, true, &out);
    assert(out.event == UI_GESTURE_NONE && !out.consume_click);

    /* Slow short vertical drift: dy = 45, dt = 800 ms -> UI_GESTURE_NONE. */
    t = make_touch(200U, 100U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 2000U, true, &out);
    t = make_touch(200U, 145U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 2500U, true, &out);
    t = make_touch(0U, 0U, false, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 2800U, true, &out);
    assert(out.event == UI_GESTURE_NONE && !out.consume_click);
}

static void test_hardware_gesture_and_software_precedence(void)
{
    UiGestureTracker tracker;
    UiGestureOutput out;
    DisplayTouch t;

    ui_gesture_reset(&tracker);

    /* Hardware FT5336 MOVE_LEFT emits SWIPE_LEFT even on a short 28 px flick. */
    t = make_touch(200U, 100U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 100U, true, &out);
    t = make_touch(172U, 100U, true, DISPLAY_GESTURE_MOVE_LEFT);
    ui_gesture_update(&tracker, &t, 150U, true, &out);
    t = make_touch(0U, 0U, false, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 170U, true, &out);
    assert(out.event == UI_GESTURE_SWIPE_LEFT && out.consume_click);

    /* Hardware gesture arriving on the release packet maps all 4 directions. */
    {
        const uint8_t hw_codes[4] = {
            DISPLAY_GESTURE_MOVE_LEFT,
            DISPLAY_GESTURE_MOVE_RIGHT,
            DISPLAY_GESTURE_MOVE_UP,
            DISPLAY_GESTURE_MOVE_DOWN
        };
        const UiGestureEvent expected[4] = {
            UI_GESTURE_SWIPE_LEFT,
            UI_GESTURE_SWIPE_RIGHT,
            UI_GESTURE_SWIPE_UP,
            UI_GESTURE_SWIPE_DOWN
        };
        for (size_t i = 0; i < 4U; ++i) {
            uint32_t base = (uint32_t)(1000U + i * 500U);
            t = make_touch(200U, 120U, true, DISPLAY_GESTURE_NONE);
            ui_gesture_update(&tracker, &t, base, true, &out);
            t = make_touch(0U, 0U, false, hw_codes[i]);
            ui_gesture_update(&tracker, &t, base + 80U, true, &out);
            assert(out.event == expected[i] && out.consume_click);
        }
    }

    /* Hardware ZOOM_IN/ZOOM_OUT on short tap does not synthesize a swipe. */
    t = make_touch(200U, 120U, true, DISPLAY_GESTURE_ZOOM_IN);
    ui_gesture_update(&tracker, &t, 4000U, true, &out);
    t = make_touch(0U, 0U, false, DISPLAY_GESTURE_ZOOM_OUT);
    ui_gesture_update(&tracker, &t, 4080U, true, &out);
    assert(out.event == UI_GESTURE_NONE && !out.consume_click);

    /* Software displacement takes precedence over conflicting hw_gesture (Ruling 6). */
    t = make_touch(120U, 100U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 5000U, true, &out);
    t = make_touch(210U, 100U, true, DISPLAY_GESTURE_MOVE_LEFT);
    ui_gesture_update(&tracker, &t, 5150U, true, &out);
    t = make_touch(0U, 0U, false, DISPLAY_GESTURE_MOVE_LEFT);
    ui_gesture_update(&tracker, &t, 5180U, true, &out);
    assert(out.event == UI_GESTURE_SWIPE_RIGHT && out.consume_click);

    t = make_touch(240U, 50U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 6000U, true, &out);
    t = make_touch(240U, 110U, true, DISPLAY_GESTURE_MOVE_LEFT);
    ui_gesture_update(&tracker, &t, 6140U, true, &out);
    t = make_touch(0U, 0U, false, DISPLAY_GESTURE_MOVE_UP);
    ui_gesture_update(&tracker, &t, 6160U, true, &out);
    assert(out.event == UI_GESTURE_SWIPE_DOWN && out.consume_click);
}

static void test_ema_smoothing_and_snap(void)
{
    UiGestureTracker tracker;
    UiGestureOutput out;
    DisplayTouch t;

    ui_gesture_reset(&tracker);

    t = make_touch(100U, 100U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 0U, true, &out);
    assert(out.smooth_x == 100 && out.smooth_y == 100);

    /* Manhattan distance 23 (< 24): EMA average. */
    t = make_touch(111U, 112U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 16U, true, &out);
    assert(out.smooth_x == 105 && out.smooth_y == 106);

    /* Manhattan distance 24 (>= 24): snap directly to raw. */
    t = make_touch(117U, 118U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 32U, true, &out);
    assert(out.smooth_x == 117 && out.smooth_y == 118);

    t = make_touch(0U, 0U, false, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 50U, true, &out);
}

static void test_right_edge_volume_drag(void)
{
    UiGestureTracker tracker;
    UiGestureOutput out;
    DisplayTouch t;
    int32_t total_delta = 0;

    ui_gesture_reset(&tracker);

    /* Right-edge drag (x = 460, y: 160 -> 140) settles to total delta +10 with consume_click. */
    t = make_touch(460U, 160U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 100U, true, &out);
    assert(!out.consume_click && out.edge_volume_delta == 0);

    for (uint32_t step = 0; step < 6U; ++step) {
        t = make_touch(460U, 140U, true, DISPLAY_GESTURE_NONE);
        ui_gesture_update(&tracker, &t, 120U + step * 16U, true, &out);
        assert(out.event == UI_GESTURE_NONE);
        assert(out.consume_click);
        total_delta += out.edge_volume_delta;
    }
    assert(total_delta == 10);

    /* Holding inside edge drag past 600 ms must not fire long-press. */
    t = make_touch(460U, 152U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 900U, true, &out);
    assert(out.event == UI_GESTURE_NONE && out.consume_click);

    /* Releasing edge drag (even with hw gesture) suppresses swipe and consumes click. */
    t = make_touch(0U, 0U, false, DISPLAY_GESTURE_MOVE_UP);
    ui_gesture_update(&tracker, &t, 920U, true, &out);
    assert(out.event == UI_GESTURE_NONE && out.consume_click && out.edge_volume_delta == 0);

    /* Large single-step drag downward (y: 100 -> 140) emits -20 and suppresses vertical swipe. */
    t = make_touch(460U, 100U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 2000U, true, &out);
    t = make_touch(460U, 140U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 2060U, true, &out);
    assert(out.edge_volume_delta == -20 && out.consume_click && out.event == UI_GESTURE_NONE);
    t = make_touch(0U, 0U, false, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 2100U, true, &out);
    assert(out.event == UI_GESTURE_NONE && out.consume_click);

    /* Clamping delta to [-100, 100] with remainder preserved in edge_anchor_y. */
    t = make_touch(460U, 220U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 3000U, true, &out);
    t = make_touch(460U, 0U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 3020U, true, &out);
    assert(out.edge_volume_delta == 100 && out.consume_click);
    t = make_touch(460U, 0U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 3040U, true, &out);
    assert(out.edge_volume_delta == 10 && out.consume_click);
    t = make_touch(0U, 0U, false, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 3060U, true, &out);
    assert(out.event == UI_GESTURE_NONE && out.consume_click);

    t = make_touch(460U, 44U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 3200U, true, &out);
    t = make_touch(460U, 270U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 3220U, true, &out);
    assert(out.edge_volume_delta == -100 && out.consume_click);
    t = make_touch(460U, 270U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 3240U, true, &out);
    assert(out.edge_volume_delta == -13 && out.consume_click);
    t = make_touch(0U, 0U, false, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 3260U, true, &out);
    assert(out.event == UI_GESTURE_NONE && out.consume_click);

    /* Disabled when allow_edge_volume == false. */
    t = make_touch(460U, 160U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 4000U, false, &out);
    for (uint32_t step = 0; step < 5U; ++step) {
        t = make_touch(460U, 140U, true, DISPLAY_GESTURE_NONE);
        ui_gesture_update(&tracker, &t, 4020U + step * 16U, false, &out);
        assert(out.edge_volume_delta == 0 && !out.consume_click);
    }
    t = make_touch(0U, 0U, false, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 4120U, false, &out);
    assert(out.event == UI_GESTURE_NONE && !out.consume_click);

    /* Outside zone boundaries (x = 443, y = 43, y = 221) does not enter edge volume drag. */
    {
        const uint16_t outside_x[3] = {443U, 444U, 444U};
        const uint16_t outside_y[3] = {160U, 43U, 221U};
        for (size_t i = 0; i < 3U; ++i) {
            uint32_t base = (uint32_t)(5000U + i * 500U);
            t = make_touch(outside_x[i], outside_y[i], true, DISPLAY_GESTURE_NONE);
            ui_gesture_update(&tracker, &t, base, true, &out);
            t = make_touch(outside_x[i], (uint16_t)(outside_y[i] - 20U), true, DISPLAY_GESTURE_NONE);
            ui_gesture_update(&tracker, &t, base + 40U, true, &out);
            assert(out.edge_volume_delta == 0 && !out.consume_click);
            t = make_touch(0U, 0U, false, DISPLAY_GESTURE_NONE);
            ui_gesture_update(&tracker, &t, base + 80U, true, &out);
        }
    }

    /* Exact inclusive zone boundary (x = 444, y = 44) works. */
    t = make_touch(444U, 44U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 7000U, true, &out);
    t = make_touch(444U, 84U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 7040U, true, &out);
    assert(out.edge_volume_delta == -20 && out.consume_click);
    t = make_touch(0U, 0U, false, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 7080U, true, &out);
    assert(out.event == UI_GESTURE_NONE && out.consume_click);
}

static void test_long_press_and_jitter(void)
{
    UiGestureTracker tracker;
    UiGestureOutput out;
    DisplayTouch t;
    int long_press_count = 0;

    ui_gesture_reset(&tracker);

    /* Stationary hold with +/- 4 px jitter smooths via EMA and fires LONG_PRESS once at 600 ms. */
    t = make_touch(200U, 120U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 1000U, true, &out);
    assert(out.event == UI_GESTURE_NONE);

    t = make_touch(204U, 116U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 1200U, true, &out);
    assert(out.smooth_x == 202 && out.smooth_y == 118);
    assert(out.event == UI_GESTURE_NONE);

    t = make_touch(196U, 124U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 1599U, true, &out);
    assert(out.smooth_x == 199 && out.smooth_y == 121);
    assert(out.event == UI_GESTURE_NONE);

    t = make_touch(204U, 116U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 1600U, true, &out);
    if (out.event == UI_GESTURE_LONG_PRESS) {
        ++long_press_count;
    }

    t = make_touch(200U, 120U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 1800U, true, &out);
    if (out.event == UI_GESTURE_LONG_PRESS) {
        ++long_press_count;
    }
    assert(long_press_count == 1);

    /* Sliding after long-press must not fire a swipe on release. */
    t = make_touch(100U, 120U, true, DISPLAY_GESTURE_MOVE_LEFT);
    ui_gesture_update(&tracker, &t, 1900U, true, &out);
    assert(out.event == UI_GESTURE_NONE);
    t = make_touch(0U, 0U, false, DISPLAY_GESTURE_MOVE_LEFT);
    ui_gesture_update(&tracker, &t, 1950U, true, &out);
    assert(out.event == UI_GESTURE_NONE);

    /* Drift > 12 px prevents long-press. */
    t = make_touch(200U, 120U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 3000U, true, &out);
    t = make_touch(230U, 120U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 3700U, true, &out);
    assert(out.event == UI_GESTURE_NONE);
    t = make_touch(0U, 0U, false, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 3800U, true, &out);
}

static void test_timestamp_wraparound(void)
{
    UiGestureTracker tracker;
    UiGestureOutput out;
    DisplayTouch t;

    ui_gesture_reset(&tracker);

    /* Swipe across UINT32_MAX rollover (dt = 192 ms). */
    t = make_touch(320U, 100U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 0xFFFFFF80U, true, &out);
    t = make_touch(240U, 100U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 0x00000020U, true, &out);
    t = make_touch(0U, 0U, false, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 0x00000040U, true, &out);
    assert(out.event == UI_GESTURE_SWIPE_LEFT && out.consume_click);

    /* Long-press across UINT32_MAX rollover (dt = 600 ms). */
    t = make_touch(200U, 120U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 0xFFFFFE00U, true, &out);
    t = make_touch(200U, 120U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 0x00000057U, true, &out);
    assert(out.event == UI_GESTURE_NONE);
    t = make_touch(200U, 120U, true, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 0x00000058U, true, &out);
    assert(out.event == UI_GESTURE_LONG_PRESS);
    t = make_touch(0U, 0U, false, DISPLAY_GESTURE_NONE);
    ui_gesture_update(&tracker, &t, 0x00000080U, true, &out);
}

int main(void)
{
    test_null_and_idle_guards();
    test_horizontal_swipes();
    test_vertical_swipes();
    test_rejected_diagonal_and_slow_drift();
    test_hardware_gesture_and_software_precedence();
    test_ema_smoothing_and_snap();
    test_right_edge_volume_drag();
    test_long_press_and_jitter();
    test_timestamp_wraparound();
    puts("PASS: touch smoothing, swipe velocity, hardware fallback, edge volume, long-press and wraparound");
    return 0;
}
