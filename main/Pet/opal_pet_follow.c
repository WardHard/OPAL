#include "opal_pet_follow.h"

#include <limits.h>

#include "opal_pet_follow_weights.inc"

enum {
    FEATURE_COUNT = 16,
    HIDDEN_COUNT = 32,
    STATE_COUNT = 6,
    CENTER = 230,
    PANEL_MAX = 459,
    NOMINAL_MS = 24,
    DELTA_SCALE = 4064,
};

static int limit(int value, int minimum, int maximum)
{
    return value < minimum ? minimum : value > maximum ? maximum : value;
}

static int32_t affine(const int8_t *weight, const int8_t *data, int count, int32_t bias)
{
    for (int i = 0; i < count; ++i) {
        bias += (int32_t)weight[i] * data[i];
    }
    return bias;
}

static int8_t activate(int32_t value, int shift)
{
    if (value <= 0) return 0;
    return limit((value + (1 << (shift - 1))) >> shift, 0, INT8_MAX);
}

static int decode_delta(int32_t value, int scale)
{
    const int32_t scaled = value * scale;
    const int rounding = scaled < 0 ? -DELTA_SCALE / 2 : DELTA_SCALE / 2;
    return (scaled + rounding) / DELTA_SCALE;
}

void opal_pet_follow_reset(opal_pet_follow_t *state)
{
    if (state != NULL) *state = (opal_pet_follow_t){0};
}

void opal_pet_follow_step(opal_pet_follow_t *state, bool down, uint16_t x, uint16_t y, uint16_t dt_ms)
{
    static const int8_t change_scale[STATE_COUNT] = {127, 127, 64, 64, 100, 64};
    if (state == NULL || dt_ms == 0) return;
    const int ms = limit(dt_ms, 16, 36);
    const int finger_x = limit(x, 0, PANEL_MAX);
    const int finger_y = limit(y, 0, PANEL_MAX);
    const int target_x = down ? (finger_x - CENTER) * INT8_MAX / CENTER : 0;
    const int target_y = down ? (finger_y - CENTER) * INT8_MAX / CENTER : 0;
    const int dx = down && state->was_down ? finger_x - state->last_x : 0;
    const int dy = down && state->was_down ? finger_y - state->last_y : 0;
    const int speed_divisor = 48 * ms;
    const int8_t feature[FEATURE_COUNT] = {
        target_x, target_y,
        limit(dx * INT8_MAX * NOMINAL_MS / speed_divisor, -INT8_MAX, INT8_MAX),
        limit(dy * INT8_MAX * NOMINAL_MS / speed_divisor, -INT8_MAX, INT8_MAX),
        (target_x - state->gaze_x) / 2, (target_y - state->gaze_y) / 2,
        (target_x - state->head_x) / 2, (target_y - state->head_y) / 2,
        state->gaze_x, state->gaze_y, state->head_x, state->head_y,
        state->hair_x, state->hair_velocity, ms * INT8_MAX / 48, down ? INT8_MAX : 0,
    };
    int8_t h1[HIDDEN_COUNT], h2[HIDDEN_COUNT], next[STATE_COUNT];
    for (int i = 0; i < HIDDEN_COUNT; ++i) {
        h1[i] = activate(affine(follow_w1[i], feature, FEATURE_COUNT, follow_b1[i]), 7);
    }
    for (int i = 0; i < HIDDEN_COUNT; ++i) {
        h2[i] = activate(affine(follow_w2[i], h1, HIDDEN_COUNT, follow_b2[i]), 6);
    }
    bool near_center = !down;
    for (int i = 0; i < STATE_COUNT; ++i) {
        const int change = decode_delta(affine(follow_w3[i], h2, HIDDEN_COUNT, follow_b3[i]), change_scale[i]);
        next[i] = limit(feature[8 + i] + change, -INT8_MAX, INT8_MAX);
        near_center = near_center && next[i] >= -3 && next[i] <= 3;
    }
    if (near_center) {
        opal_pet_follow_reset(state);
        return;
    }
    *state = (opal_pet_follow_t){
        .gaze_x = next[0], .gaze_y = next[1], .head_x = next[2], .head_y = next[3],
        .hair_x = next[4], .hair_velocity = next[5],
        .last_x = finger_x, .last_y = finger_y, .was_down = down,
    };
}

size_t opal_pet_follow_model_size(void)
{
    return sizeof(follow_w1) + sizeof(follow_b1) + sizeof(follow_w2) +
           sizeof(follow_b2) + sizeof(follow_w3) + sizeof(follow_b3);
}
