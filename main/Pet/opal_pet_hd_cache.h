#pragma once

#include "opal_pet_hd.h"

enum { OPAL_PET_HD_SLOT_BYTES = OPAL_PET_HD_EMBEDDED_LIMIT };

typedef struct {
    const uint8_t *from_pixels;
    uint16_t first, end;
    uint8_t from_pose;
} opal_pet_hd_row_delta_t;

typedef struct {
    const opal_pet_hd_t *atlas;
    const uint8_t *pixels;
    unsigned pose;
    bool halfway;
    const opal_pet_hd_t *gaze_atlas;
    opal_pet_hd_row_delta_t row_delta;
} opal_pet_hd_view_t;

/* Only used for left/right/up/down orientations. Each slot group is in
 * left/right/up/down gaze order, with the already-present forward slot empty. */
static inline unsigned opal_pet_hd_cross_gaze_slot(unsigned pose, bool halfway, unsigned direction)
{
    return 2U + (halfway ? 0U : 16U) + (pose - OPAL_PET_HD_LOOK_LEFT) * 4U + direction;
}

bool opal_pet_hd_cache_init(void);
/* Prefetch a main-atlas pose in the spare slot during an armed gesture. Zero
 * lets the ordinary directional view warmer run. */
bool opal_pet_hd_cache_poll(bool visible, unsigned pose, bool progressive, bool hold_halfway,
                            unsigned next_pose);
bool opal_pet_hd_cache_presented(const opal_pet_hd_view_t *view);
bool opal_pet_hd_cache_drained(void);
unsigned opal_pet_hd_cache_pose_count(void);
unsigned opal_pet_hd_cache_patch_count(void);
bool opal_pet_hd_cache_interactions_ready(void);
opal_pet_hd_view_t opal_pet_hd_cache_view(void);
