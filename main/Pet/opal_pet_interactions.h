#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    OPAL_REGION_NONE,
    OPAL_REGION_CROWN,
    OPAL_REGION_EYE,
    OPAL_REGION_LEFT_CHEEK,
    OPAL_REGION_RIGHT_CHEEK,
    OPAL_REGION_RIBBON,
    OPAL_REGION_SIDE_HAIR,
    OPAL_REGION_CHIN,
    OPAL_REGION_SHOULDER,
    OPAL_REGION_COUNT,
} opal_pet_region_t;

typedef enum {
    OPAL_INTERACTION_NONE,
    OPAL_INTERACTION_CROWN_SMILE,
    OPAL_INTERACTION_EYE_AVOID,
    OPAL_INTERACTION_LEFT_SHY,
    OPAL_INTERACTION_RIGHT_PUFF,
    OPAL_INTERACTION_NOD,
    OPAL_INTERACTION_TILT,
    OPAL_INTERACTION_RIBBON_LOOK,
    OPAL_INTERACTION_WAVE,
    OPAL_INTERACTION_HEART,
    OPAL_INTERACTION_FIST,
    OPAL_INTERACTION_POINT,
    OPAL_INTERACTION_CLAP,
    OPAL_INTERACTION_UP,
    OPAL_INTERACTION_DOWN,
    OPAL_INTERACTION_THUMB,
    OPAL_INTERACTION_REACH,
    OPAL_INTERACTION_YAWN,
    OPAL_INTERACTION_COUNT,
} opal_pet_interaction_t;

/* Press origin in the unscaled 320×320 portrait. Preserve unclipped coordinates.
 * The existing projected eye hit check supplies eye_hit for the visible iris. */
opal_pet_region_t opal_pet_region_at(int x, int y, bool eye_hit);

/* Accept the legacy recognizer's OPAL_PET_* result. Travel and path are screen
 * pixels. Up/down result labels select live view directions without taking
 * ownership of the existing continuous gesture. */
opal_pet_interaction_t opal_pet_interaction_select(unsigned gesture, opal_pet_region_t region,
                                                     int dx, int dy, uint32_t path);
