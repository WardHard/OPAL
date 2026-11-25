#include "opal_pet_face.h"

#include <limits.h>

#include "opal_pet_face_weights.inc"

enum {
    ACTIONS = 6, POSES = 9, INPUTS = 21, MOUTHS = 6,
    HIDDEN = sizeof(face_b1) / sizeof(face_b1[0]),
};

static int32_t dot(const int8_t *weight, const int8_t *values, int n, int32_t sum)
{
    for (int i = 0; i < n; ++i) {
        sum += (int32_t)weight[i] * values[i];
    }
    return sum;
}

static int signed_feature(int8_t value)
{
    return value < -INT8_MAX ? -INT8_MAX : value;
}

static int magnitude(int8_t value)
{
    const int bounded = signed_feature(value);
    return bounded < 0 ? -bounded : bounded;
}

uint8_t opal_pet_face_infer(uint8_t action, uint8_t pose, uint8_t effect, bool contact,
                            int8_t gaze_x, int8_t gaze_y, int8_t hair_x, int8_t style)
{
    const int intensity = effect > 15 ? 15 : effect;
    int8_t input[INPUTS] = {
        0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0,
        intensity * INT8_MAX / 15, contact ? INT8_MAX : 0,
        magnitude(gaze_x), signed_feature(gaze_y), magnitude(hair_x), signed_feature(style),
    };
    if (action > 0 && action <= ACTIONS) input[action - 1] = INT8_MAX;
    if (pose < POSES) input[ACTIONS + pose] = INT8_MAX;
    int8_t hidden[HIDDEN];
    for (int i = 0; i < HIDDEN; ++i) {
        const int32_t total = dot(face_w1[i], input, INPUTS, face_b1[i]);
        const int32_t rounded = total > 0 ? (total + 64) >> 7 : 0;
        hidden[i] = rounded > INT8_MAX ? INT8_MAX : rounded;
    }
    int choice = 0;
    int32_t score = INT32_MIN;
    for (int i = 0; i < MOUTHS; ++i) {
        const int32_t logit = dot(face_w2[i], hidden, HIDDEN, face_b2[i]);
        if (logit > score) {
            choice = i;
            score = logit;
        }
    }
    const uint8_t overlay[] = {0, 6, 7, 8, 9, 10};
    return overlay[choice];
}

size_t opal_pet_face_model_size(void)
{
    return sizeof(face_w1) + sizeof(face_b1) + sizeof(face_w2) + sizeof(face_b2);
}
