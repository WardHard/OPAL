#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Return an OPH2 mouth overlay ID, where zero means the original mouth.
 * Action is 0–6, pose 0–8, effect 0–15, and signed features use [-127, 127].
 * The renderer applies this output only to compatible base poses. */
uint8_t opal_pet_face_infer(uint8_t action, uint8_t pose, uint8_t effect, bool contact,
                            int8_t gaze_x, int8_t gaze_y, int8_t hair_x, int8_t style);

size_t opal_pet_face_model_size(void);
