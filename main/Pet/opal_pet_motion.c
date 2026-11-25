#include "opal_pet_motion.h"

#include <limits.h>

#include "opal_pet_motion_weights.inc"

enum {
    HIDDEN = 32,
    FEATURES = 18,
    ACTIONS = 6,
    MAX_TIME_MS = 2100,
    OUTPUT_SCALE = 4064,
};

size_t opal_pet_motion_model_size(void)
{
    return sizeof(motion_w1) + sizeof(motion_b1) + sizeof(motion_w2) +
           sizeof(motion_b2) + sizeof(motion_w3) + sizeof(motion_b3);
}

static int limit(int value, int low, int high)
{
    return value < low ? low : value > high ? high : value;
}

static int16_t time_ramp(int elapsed_ms, int cut_ms)
{
    if (elapsed_ms <= cut_ms) return 0;
    return (elapsed_ms - cut_ms) * INT8_MAX / (MAX_TIME_MS - cut_ms);
}

static int8_t activate(int32_t value, int shift)
{
    if (value <= 0) return 0;
    return limit((value + (1 << (shift - 1))) >> shift, 0, INT8_MAX);
}

static int32_t dot(const int8_t *a, const int8_t *b, int n, int32_t bias)
{
    for (int i = 0; i < n; ++i) {
        bias += (int32_t)a[i] * b[i];
    }
    return bias;
}

static int32_t output_value(const int8_t hidden[HIDDEN], int i)
{
    return dot(motion_w3[i], hidden, HIDDEN, motion_b3[i]);
}

static int decode(int32_t value, int low, int high)
{
    const int span = -low > high ? -low : high;
    const int32_t weighted = value * span;
    const int32_t rounded = weighted < 0 ? weighted - OUTPUT_SCALE / 2 : weighted + OUTPUT_SCALE / 2;
    return limit(rounded / OUTPUT_SCALE, low, high);
}

opal_pet_motion_output_t opal_pet_motion_infer(uint8_t action, uint16_t elapsed_ms,
                                               int8_t direction_x, int8_t direction_y,
                                               uint8_t speed, int8_t style,
                                               uint8_t contact_duration)
{
    if (action == 0 || action > ACTIONS) return (opal_pet_motion_output_t){0};
    const int elapsed = limit(elapsed_ms, 0, MAX_TIME_MS);
    int8_t input[FEATURES] = {
        0, 0, 0, 0, 0, 0, time_ramp(elapsed, 0),
        time_ramp(elapsed, 100), time_ramp(elapsed, 250), time_ramp(elapsed, 450),
        time_ramp(elapsed, 700), time_ramp(elapsed, 1000), time_ramp(elapsed, 1350),
        limit(direction_x, -INT8_MAX, INT8_MAX), limit(direction_y, -INT8_MAX, INT8_MAX),
        limit(speed, 0, INT8_MAX), limit(style, -INT8_MAX, INT8_MAX), limit(contact_duration, 0, INT8_MAX),
    };
    input[action - 1] = INT8_MAX;
    int8_t h1[HIDDEN], h2[HIDDEN];
    for (int i = 0; i < HIDDEN; ++i) {
        h1[i] = activate(dot(motion_w1[i], input, FEATURES, motion_b1[i]), 7);
    }
    for (int i = 0; i < HIDDEN; ++i) {
        h2[i] = activate(dot(motion_w2[i], h1, HIDDEN, motion_b2[i]), 6);
    }
    uint8_t pose = OPAL_PET_POSE_NEUTRAL;
    int32_t pose_score = INT32_MIN;
    for (int i = 0; i < OPAL_PET_POSES; ++i) {
        const int32_t score = output_value(h2, i);
        if (score > pose_score) {
            pose_score = score;
            pose = i;
        }
    }
    return (opal_pet_motion_output_t){
        .pose = pose,
        .dx = decode(output_value(h2, OPAL_PET_POSES + 0), -24, 24),
        .dy = decode(output_value(h2, OPAL_PET_POSES + 1), -24, 24),
        .scale = decode(output_value(h2, OPAL_PET_POSES + 2), -12, 12),
        .effect = decode(output_value(h2, OPAL_PET_POSES + 3), 0, 15),
        .activity = decode(output_value(h2, OPAL_PET_POSES + 4), 0, 127),
    };
}
