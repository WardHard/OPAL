#include "opal_pet_idle.h"

#include <limits.h>

#include "opal_pet_idle_weights.inc"

enum { INPUTS = 16, HIDDEN = 16, CLASSES = 4, SCALE = 4064 };

static int8_t scaled(uint32_t value, unsigned maximum)
{
    return (value > maximum ? maximum : value) * INT8_MAX / maximum;
}

static int32_t dot(const int8_t *w, const int8_t *data, int n, int32_t b)
{
    for (int i = 0; i < n; ++i) b += (int32_t)w[i] * data[i];
    return b;
}

static unsigned duration(int32_t score, unsigned low, unsigned span)
{
    const unsigned bounded = score < 0 ? 0 : score > SCALE ? SCALE : (unsigned)score;
    return low + (bounded * span + SCALE / 2) / SCALE;
}

opal_pet_idle_output_t opal_pet_idle_infer(const opal_pet_idle_input_t *input)
{
    if (!input) return (opal_pet_idle_output_t){0};
    int8_t feature[INPUTS] = {
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        input->first ? INT8_MAX : 0, scaled(input->waited_ms, 16000),
        scaled(input->inactive_ms, 30000), scaled(input->page_seconds, 60),
        input->style == INT8_MIN ? -INT8_MAX : input->style,
        input->accent == INT8_MIN ? -INT8_MAX : input->accent,
    };
    if (input->last_human > 0 && input->last_human <= 6)
        feature[input->last_human - 1] = INT8_MAX;
    if (input->last_idle > 0 && input->last_idle <= CLASSES)
        feature[6 + input->last_idle - 1] = INT8_MAX;
    int8_t hidden[HIDDEN];
    for (int i = 0; i < HIDDEN; ++i) {
        const int32_t value = dot(idle_w1[i], feature, INPUTS, idle_b1[i]);
        const int32_t rounded = value > 0 ? (value + 64) >> 7 : 0;
        hidden[i] = rounded > INT8_MAX ? INT8_MAX : rounded;
    }
    uint8_t action = OPAL_PET_IDLE_BLINK;
    int32_t max_score = INT32_MIN;
    for (int i = 0; i < CLASSES; ++i) {
        const int32_t score = dot(idle_w2[i], hidden, HIDDEN, idle_b2[i]);
        if (score > max_score) { max_score = score; action = i + 1; }
    }
    return (opal_pet_idle_output_t){
        .interval_ms = duration(dot(idle_w2[4], hidden, HIDDEN, idle_b2[4]),
                                input->first ? 4000 : 3000, input->first ? 4000 : 13000),
        .dwell_ms = duration(dot(idle_w2[5], hidden, HIDDEN, idle_b2[5]), 90, 810),
        .action = action,
    };
}

size_t opal_pet_idle_model_size(void)
{
    return sizeof(idle_w1) + sizeof(idle_b1) + sizeof(idle_w2) + sizeof(idle_b2);
}
