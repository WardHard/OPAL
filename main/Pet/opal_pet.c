#include "opal_pet.h"

#include <limits.h>
#include <stdlib.h>

#include "pet_touch_weights.inc"
#include "opal_pet_circle_weights.inc"
#include "opal_pet_motion.h"

enum {
    TAP_WAIT_US = 300000,
    HOLD_SAMPLE_US = 650000,
    BLINK_WAIT_US = 4200000,
    BLINK_CLOSED_US = 140000,
    FRAME_MS = 33,
    MIN_MOTION_MS = 280,
    MAX_MOTION_MS = 2100,
    HIDDEN = 16,
};

size_t opal_pet_model_size(void)
{
    return sizeof(pet_touch_w1) + sizeof(pet_touch_b1) +
           sizeof(pet_touch_w2) + sizeof(pet_touch_b2) +
           sizeof(opal_pet_circle_weights) + sizeof(opal_pet_circle_bias);
}

opal_pet_action_t opal_pet_infer(const int8_t input[OPAL_PET_FEATURES])
{
    uint8_t hidden[HIDDEN];
    for (int unit = 0; unit < HIDDEN; ++unit) {
        int32_t value = pet_touch_b1[unit];
        for (int feature = 0; feature < OPAL_PET_FEATURES; ++feature)
            value += (int32_t)pet_touch_w1[unit][feature] * input[feature];
        if (value > 0) value = (value + (1 << (PET_TOUCH_HIDDEN_SHIFT - 1))) >> PET_TOUCH_HIDDEN_SHIFT;
        hidden[unit] = value <= 0 ? 0 : value > INT8_MAX ? INT8_MAX : value;
    }
    int best_class = OPAL_PET_NONE;
    int32_t best_score = INT32_MIN;
    for (int label = 0; label < OPAL_PET_ACTION_COUNT; ++label) {
        int32_t value = pet_touch_b2[label];
        for (int unit = 0; unit < HIDDEN; ++unit)
            value += (int32_t)pet_touch_w2[label][unit] * hidden[unit];
        if (value > best_score) {
            best_score = value;
            best_class = label;
        }
    }
    return (opal_pet_action_t)best_class;
}

static int bearing(int dx, int dy)
{
    if (2 * abs(dy) < abs(dx)) return dx > 0 ? 0 : 4;
    if (2 * abs(dx) < abs(dy)) return dy > 0 ? 2 : 6;
    return dx >= 0 ? (dy >= 0 ? 1 : 7) : (dy >= 0 ? 3 : 5);
}

static void bounds(opal_pet_trace_t *t, uint16_t x, uint16_t y)
{
    if (t->min_x > x) t->min_x = x;
    if (t->min_y > y) t->min_y = y;
    if (t->max_x < x) t->max_x = x;
    if (t->max_y < y) t->max_y = y;
}

static void start(opal_pet_trace_t *t, int64_t now, uint16_t x, uint16_t y)
{
    if (!t->strokes) {
        *t = (opal_pet_trace_t){.started_us = now, .first_x = x, .first_y = y,
                              .min_x = x, .min_y = y, .max_x = x, .max_y = y};
    } else {
        t->gap_ms = (now - t->ended_us) / 1000;
        bounds(t, x, y);
    }
    ++t->strokes;
    t->turn_x = t->last_x = x;
    t->turn_y = t->last_y = y;
    t->bearing = -1;
    t->down = true;
    t->deadline_us = 0;
}

static void motion(opal_pet_trace_t *t, uint16_t x, uint16_t y)
{
    const int distance = abs(x - t->last_x) + abs(y - t->last_y);
    if (distance < 3) return;
    t->path += distance;
    t->signed_area2 += (t->last_x - t->first_x) * (y - t->first_y) -
                       (t->last_y - t->first_y) * (x - t->first_x);
    t->last_x = x;
    t->last_y = y;
    bounds(t, x, y);
    const int dx = x - t->turn_x, dy = y - t->turn_y;
    if (abs(dx) + abs(dy) < 8) return;
    const int next = bearing(dx, dy);
    if (t->bearing >= 0) {
        int delta = (next - t->bearing + 8) & 7;
        if (delta > 4) delta -= 8;
        if (t->turning < 1024) {
            t->turning += abs(delta);
            t->winding += delta;
        }
    }
    t->bearing = next;
    t->turn_x = x;
    t->turn_y = y;
}

static int8_t scaled(int value, int range)
{
    if (value <= -range) return -INT8_MAX;
    if (value >= range) return INT8_MAX;
    return value * INT8_MAX / range;
}

/* Shape of one contact, independent of clockwise or counterclockwise winding. */
static bool circle_features(const opal_pet_trace_t *t, int ms, int8_t feature[OPAL_PET_CIRCLE_FEATURES])
{
    const int width = t->max_x - t->min_x, height = t->max_y - t->min_y;
    const int major = width > height ? width : height;
    const int minor = width > height ? height : width;
    const int area2 = abs(t->signed_area2);
    if (t->strokes != 1 || minor < 10 || minor * 4 < major || area2 < (width * height + 7) / 8)
        return false;
    const int gap = abs(t->last_x - t->first_x) + abs(t->last_y - t->first_y);
    const int turn = abs(t->winding);
    feature[0] = scaled(minor, 80);
    feature[1] = scaled(minor, major);
    feature[2] = scaled(gap, width + height);
    feature[3] = scaled(area2, 2 * width * height);
    feature[4] = scaled(turn, 10);
    feature[5] = scaled(turn, t->turning ? t->turning : 1);
    feature[6] = scaled(t->path, 4 * (width + height));
    feature[7] = scaled(ms, 1800);
    return true;
}

static bool circle_recognize(const opal_pet_trace_t *t, int ms)
{
    int8_t feature[OPAL_PET_CIRCLE_FEATURES];
    if (!circle_features(t, ms, feature)) return false;
    int32_t score = opal_pet_circle_bias;
    for (unsigned i = 0; i < OPAL_PET_CIRCLE_FEATURES; ++i)
        score += opal_pet_circle_weights[i] * feature[i];
    return score >= 0;
}

static opal_pet_action_t recognize(opal_pet_t *pet, int64_t now)
{
    const opal_pet_trace_t *t = &pet->trace;
    const int64_t elapsed = (now - t->started_us) / 1000;
    const int ms = elapsed > 10000 ? 10000 : elapsed > 0 ? (int)elapsed : 1;
    const int dx = t->last_x - t->first_x, dy = t->last_y - t->first_y;
    const int8_t input[OPAL_PET_FEATURES] = {
        scaled(ms, 1400),
        (t->strokes - 1) * 64,
        scaled(t->max_x - t->min_x, 160), scaled(t->max_y - t->min_y, 160),
        scaled(dx, 160), scaled(dy, 160),
        scaled(t->path, 420), scaled(t->path, 2 * ms),
        scaled(abs(dx) + abs(dy), t->path ? t->path : 1),
        scaled(t->turning, 16), scaled(abs(t->winding), 8), scaled(t->gap_ms, 400),
    };
    opal_pet_action_t action = opal_pet_infer(input);
    if (circle_recognize(t, ms)) action = OPAL_PET_CIRCLE;
    else if (action == OPAL_PET_CIRCLE) action = OPAL_PET_NONE;
    if (action == OPAL_PET_HOLD && t->path > 19) return OPAL_PET_NONE;
    if (action != OPAL_PET_NONE) {
        pet->captured = (opal_pet_input_style_t){
            .x = input[4], .y = input[5], .speed = input[7], .duration = input[0], .valid = true,
        };
    }
    return action;
}

opal_pet_action_t opal_pet_sample(opal_pet_t *pet, int64_t now, bool down,
                                 bool pressed, uint16_t x, uint16_t y)
{
    if (!pet->visible) return OPAL_PET_NONE;
    opal_pet_trace_t *t = &pet->trace;
    opal_pet_action_t result = OPAL_PET_NONE;
    if (t->deadline_us &&
        (now >= t->deadline_us || (pressed && abs(x - t->last_x) + abs(y - t->last_y) > 64))) {
        result = recognize(pet, t->ended_us);
        *t = (opal_pet_trace_t){0};
    }
    if (pressed && down && !t->down) start(t, now, x, y);
    if (!t->down) return result;
    if (down) {
        motion(t, x, y);
        if (t->strokes == 1 && now - t->started_us >= HOLD_SAMPLE_US && t->path <= 12 &&
            recognize(pet, now) == OPAL_PET_HOLD) {
            *t = (opal_pet_trace_t){0};
            return OPAL_PET_HOLD;
        }
        /* A malformed or permanently held contact cannot grow state forever. */
        if (now - t->started_us >= 10000000) *t = (opal_pet_trace_t){0};
        return result;
    }
    t->down = false;
    t->ended_us = now;
    if (t->strokes == 1 && t->path <= 19 && now - t->started_us <= 245000) {
        t->deadline_us = now + TAP_WAIT_US;
        return result;
    }
    result = recognize(pet, now);
    *t = (opal_pet_trace_t){0};
    return result;
}

void opal_pet_set_visible(opal_pet_t *pet, bool visible, int64_t now)
{
    if (pet->visible == visible) return;
    *pet = (opal_pet_t){.visible = visible, .next_blink_us = visible ? now + BLINK_WAIT_US : 0};
}

void opal_pet_play(opal_pet_t *pet, opal_pet_action_t action, int64_t now)
{
    if (!pet->visible || action <= OPAL_PET_NONE || action >= OPAL_PET_ACTION_COUNT) return;
    pet->action = action;
    pet->clip_started_us = now;
    pet->last_tick = UINT16_MAX;
    pet->closed = false;
    pet->clip_style = pet->captured.valid ? pet->captured :
        (opal_pet_input_style_t){.x = 35, .y = -14, .speed = 60, .duration = 32};
    pet->captured.valid = false;
    uint32_t seed = (uint32_t)now;
    seed ^= seed >> 16;
    seed *= UINT32_C(0x7feb352d);
    seed ^= seed >> 15;
    pet->variation = (int)(seed % 255) - 127;
}

opal_pet_visual_t opal_pet_visual(opal_pet_t *pet, int64_t now)
{
    if (!pet->visible) return (opal_pet_visual_t){0};
    if (pet->action != OPAL_PET_NONE) {
        const int64_t elapsed = (now - pet->clip_started_us) / 1000;
        const uint16_t tick = elapsed > 0 ? (elapsed < MAX_MOTION_MS ? elapsed / FRAME_MS * FRAME_MS : MAX_MOTION_MS) : 0;
        if (tick == pet->last_tick) return pet->last_visual;
        if (tick < MAX_MOTION_MS) {
            const opal_pet_input_style_t input = pet->clip_style;
            const opal_pet_motion_output_t motion = opal_pet_motion_infer(pet->action, tick,
                input.x, input.y, input.speed, pet->variation, input.duration);
            if (tick < MIN_MOTION_MS || motion.activity > 16) {
                pet->last_tick = tick;
                pet->last_visual = (opal_pet_visual_t){
                    .pose = motion.pose, .action = pet->action, .effect = motion.effect,
                    .activity = motion.activity,
                    .dx = motion.dx, .dy = motion.dy, .scale = motion.scale,
                };
                return pet->last_visual;
            }
        }
        pet->action = OPAL_PET_NONE;
        pet->next_blink_us = now + BLINK_WAIT_US;
    }
    if (now >= pet->next_blink_us) {
        pet->closed = !pet->closed;
        pet->next_blink_us = now + (pet->closed ? BLINK_CLOSED_US : BLINK_WAIT_US);
    }
    return (opal_pet_visual_t){.pose = pet->closed ? 1 : 0};
}

const char *opal_pet_action_name(opal_pet_action_t action)
{
    static const char *const names[] = {"unknown", "tap", "double-tap", "hold", "stroke", "flick", "circle"};
    return action >= OPAL_PET_NONE && action < OPAL_PET_ACTION_COUNT ? names[action] : names[0];
}
