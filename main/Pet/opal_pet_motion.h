#pragma once

#include <stddef.h>
#include <stdint.h>

typedef enum {
    OPAL_PET_POSE_NEUTRAL,
    OPAL_PET_POSE_CLOSED,
    OPAL_PET_POSE_HAPPY,
    OPAL_PET_POSE_CURIOUS,
    OPAL_PET_POSE_WAVE_LOW,
    OPAL_PET_POSE_WAVE_UP,
    OPAL_PET_POSE_WAVE_OUT,
    OPAL_PET_POSE_SOOTHE_HALF,
    OPAL_PET_POSE_SOOTHE_CLOSED,
    OPAL_PET_POSES,
} opal_pet_motion_pose_t;

typedef struct {
    uint8_t pose;
    uint8_t effect;
    int8_t dx, dy, scale;
    uint8_t activity;
} opal_pet_motion_output_t;

/* Action IDs 1..6 follow opal_pet_action_t. Direction and style accept signed
 * [-127, 127], speed and contact duration use [0, 127]. Elapsed time is ms.
 * Activity 16 or lower is the export's settling threshold. */
opal_pet_motion_output_t opal_pet_motion_infer(uint8_t action, uint16_t elapsed_ms,
                                               int8_t direction_x, int8_t direction_y,
                                               uint8_t speed, int8_t style,
                                               uint8_t contact_duration);

size_t opal_pet_motion_model_size(void);
