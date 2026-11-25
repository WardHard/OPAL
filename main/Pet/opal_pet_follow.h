#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    int8_t gaze_x, gaze_y, head_x, head_y, hair_x, hair_velocity;
    uint16_t last_x, last_y;
    bool was_down;
} opal_pet_follow_t;

void opal_pet_follow_reset(opal_pet_follow_t *state);

/* Supply screen coordinates on a 460 x 460 panel. Positive gaze and head
 * values point right or down. Hair X is a horizontal shear relative to the
 * head, and its sign describes the shear direction. Positive is right.
 * Elapsed time is in milliseconds, with 20–33 ms the intended cadence.
 * On release the model continues taking steps toward neutral. */
void opal_pet_follow_step(opal_pet_follow_t *state, bool down, uint16_t x, uint16_t y, uint16_t dt_ms);

size_t opal_pet_follow_model_size(void);
