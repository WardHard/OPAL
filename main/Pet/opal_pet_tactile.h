#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool contact;
    uint16_t x, y;               /* position in the visible 320px portrait */
    int16_t dx, dy;              /* source pixels from the initial touch */
    int16_t vx, vy;              /* source pixels per 33 ms */
    uint16_t held_ms, released_ms;
    int8_t style;
    uint8_t tick_ms;
} opal_pet_tactile_input_t;

typedef struct {
    int8_t gaze_x, gaze_y, head_x, head_y, hair_x, hair_velocity;
    int8_t brow;                 /* negative = focus, positive = raised */
    uint8_t close, smile, engagement;
} opal_pet_tactile_t;

void opal_pet_tactile_reset(opal_pet_tactile_t *state);
void opal_pet_tactile_step(opal_pet_tactile_t *state, const opal_pet_tactile_input_t *input);
unsigned opal_pet_tactile_model_size(void);
