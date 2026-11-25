#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool contact;
    uint8_t action;               /* opal_pet_action_t, 0 through 6 */
    int8_t target_x, target_y;    /* centered on screen, positive right/down */
    int8_t velocity_x, velocity_y;
    int8_t style;
    uint8_t accent;               /* 0 through 127, stable for a visit */
    uint16_t idle_ms, page_seconds;
    uint8_t tick_ms;              /* actual elapsed time, ideally ~33 ms */
    bool eye_contact;             /* hit on the presented portrait */
} opal_pet_live_input_t;

typedef struct {
    int8_t gaze_x, gaze_y, head_x, head_y, hair_x, hair_velocity;
    uint8_t display_openness;
    uint8_t openness, smile;       /* 127 = fully open / strongest smile */
    int8_t hidden[48];
    uint16_t phase_ms[3], period_ms[3];
    uint32_t phase_seed;
    uint16_t blink_elapsed_ms, eye_elapsed_ms, touch_clear_ms;
    uint16_t eye_held_ms;
    uint8_t aperture_feedback;
    bool blink_in_progress, touch_was_down, lid_reopening;
} opal_pet_live_t;

void opal_pet_live_reset(opal_pet_live_t *state);
void opal_pet_live_step(opal_pet_live_t *state, const opal_pet_live_input_t *input);
unsigned opal_pet_live_model_size(void);
