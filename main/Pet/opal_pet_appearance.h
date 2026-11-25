#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint8_t action, base_pose, effect, activity, speed;
    uint16_t elapsed_ms;
    bool contact, tracking;
    int8_t gaze_x, gaze_y, head_x, head_y, hair_x, style;
} opal_pet_appearance_input_t;

typedef struct {
    uint8_t pose, eye, mouth;
} opal_pet_appearance_t;

/* Nonzero values reference the expanded atlas. Zero keeps the base selection. */
opal_pet_appearance_t opal_pet_appearance_infer(const opal_pet_appearance_input_t *input);
typedef struct {
    uint16_t duration_ms;
    bool heads;
} opal_pet_coin_decision_t;

/* A bounded readout of the trained appearance network's scores for a real tap.
 * Uses the same representation as appearance_infer and no entropy input. */
opal_pet_coin_decision_t opal_pet_coin_infer(const opal_pet_appearance_input_t *input);
size_t opal_pet_appearance_model_size(void);
