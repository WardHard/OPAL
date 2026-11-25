#include "opal_pet_appearance.h"

#include <limits.h>

#include "opal_pet_appearance_weights.inc"

enum {
    FEATURES = 32,
    HIDDEN1 = sizeof(appearance_b1) / sizeof(appearance_b1[0]),
    HIDDEN2 = sizeof(appearance_b2) / sizeof(appearance_b2[0]),
    FULL_ASSETS = 20, EYE_ASSETS = 10, MOUTH_ASSETS = 5,
    MAX_ELAPSED_MS = 2100,
};

static int clamp(int value, int lo, int hi)
{
    return value < lo ? lo : value > hi ? hi : value;
}

static int8_t time_ramp(int elapsed, int cut)
{
    return elapsed > cut ? (elapsed - cut) * INT8_MAX / (MAX_ELAPSED_MS - cut) : 0;
}

static int32_t dot(const int8_t *w, const int8_t *v, int n, int32_t b)
{
    for (int i = 0; i < n; ++i) {
        b += (int32_t)w[i] * v[i];
    }
    return b;
}

static int8_t activate(int32_t sum, int shift)
{
    return sum > 0 ? clamp((sum + (1 << (shift - 1))) >> shift, 0, INT8_MAX) : 0;
}

static uint8_t best_asset(const int8_t hidden[HIDDEN2], int offset, int count, uint8_t first)
{
    int32_t score = INT32_MIN;
    uint8_t asset = 0;
    for (int i = 0; i < count; ++i) {
        const int label = offset + i;
        const int32_t value = dot(appearance_w3[label], hidden, HIDDEN2, appearance_b3[label]);
        if (value > score) {
            asset = i ? first + i - 1 : 0;
            score = value;
        }
    }
    return asset;
}

static void appearance_encode(const opal_pet_appearance_input_t *input, int8_t h2[HIDDEN2])
{
    const int elapsed = clamp(input->elapsed_ms, 0, MAX_ELAPSED_MS);
    const int8_t speed = clamp(input->speed, 0, INT8_MAX);
    int8_t feature[FEATURES] = {
        0, 0, 0, 0, 0, 0,                               /* action */
        0, 0, 0, 0, 0, 0, 0, 0, 0,                      /* base motion pose */
        time_ramp(elapsed, 0), time_ramp(elapsed, 100), time_ramp(elapsed, 260),
        time_ramp(elapsed, 460), time_ramp(elapsed, 760), time_ramp(elapsed, 1150),
        clamp(input->effect, 0, 15) * INT8_MAX / 15, clamp(input->activity, 0, INT8_MAX),
        input->contact ? INT8_MAX : 0, input->tracking ? INT8_MAX : 0,
        clamp(input->gaze_x, -INT8_MAX, INT8_MAX), clamp(input->gaze_y, -INT8_MAX, INT8_MAX),
        clamp(input->head_x, -INT8_MAX, INT8_MAX), clamp(input->head_y, -INT8_MAX, INT8_MAX),
        clamp(input->hair_x, -INT8_MAX, INT8_MAX), clamp(input->style, -INT8_MAX, INT8_MAX), speed,
    };
    if (input->action > 0 && input->action <= 6) feature[input->action - 1] = INT8_MAX;
    if (input->base_pose < 9) feature[6 + input->base_pose] = INT8_MAX;
    int8_t h1[HIDDEN1];
    for (int i = 0; i < HIDDEN1; ++i) {
        h1[i] = activate(dot(appearance_w1[i], feature, FEATURES, appearance_b1[i]), 7);
    }
    for (int i = 0; i < HIDDEN2; ++i) {
        h2[i] = activate(dot(appearance_w2[i], h1, HIDDEN1, appearance_b2[i]), 6);
    }
}

opal_pet_appearance_t opal_pet_appearance_infer(const opal_pet_appearance_input_t *input)
{
    if (input == NULL) return (opal_pet_appearance_t){0};
    int8_t h2[HIDDEN2];
    appearance_encode(input, h2);
    return (opal_pet_appearance_t){
        .pose = best_asset(h2, 0, FULL_ASSETS, 13),
        .eye = best_asset(h2, FULL_ASSETS, EYE_ASSETS, 15),
        .mouth = best_asset(h2, FULL_ASSETS + EYE_ASSETS, MOUTH_ASSETS, 11),
    };
}

static int32_t appearance_score(const int8_t hidden[HIDDEN2], unsigned label)
{
    return dot(appearance_w3[label], hidden, HIDDEN2, appearance_b3[label]);
}

opal_pet_coin_decision_t opal_pet_coin_infer(const opal_pet_appearance_input_t *input)
{
    if (!input) return (opal_pet_coin_decision_t){0};
    int8_t hidden[HIDDEN2];
    appearance_encode(input, hidden);

    /* Read the learned score differences directly. Calibrate the offsets and
     * duration scale on button taps; no timer bits, parity or RNG choose a side. */
    const int32_t side = appearance_score(hidden, 5) - appearance_score(hidden, 16);
    const int32_t tempo = appearance_score(hidden, 6) - appearance_score(hidden, 25);
    const uint32_t level = (uint32_t)clamp(tempo + 15000, 0, 48000);
    return (opal_pet_coin_decision_t){
        .duration_ms = (uint16_t)(1000U + level * 9000U / 48000U),
        .heads = side >= 5200,
    };
}

size_t opal_pet_appearance_model_size(void)
{
    return sizeof(appearance_w1) + sizeof(appearance_b1) + sizeof(appearance_w2) +
           sizeof(appearance_b2) + sizeof(appearance_w3) + sizeof(appearance_b3);
}
