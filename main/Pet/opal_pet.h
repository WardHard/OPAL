#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    OPAL_PET_NONE,
    OPAL_PET_TAP,
    OPAL_PET_DOUBLE_TAP,
    OPAL_PET_HOLD,
    OPAL_PET_STROKE,
    OPAL_PET_FLICK,
    OPAL_PET_CIRCLE,
    OPAL_PET_ACTION_COUNT,
} opal_pet_action_t;

typedef struct {
    uint8_t pose, action, effect, activity;
    int8_t dx, dy, scale;
} opal_pet_visual_t;

typedef struct {
    int64_t started_us, ended_us, deadline_us;
    uint32_t path;
    int32_t signed_area2;
    uint16_t first_x, first_y, last_x, last_y;
    uint16_t min_x, min_y, max_x, max_y, turn_x, turn_y;
    uint16_t gap_ms, turning;
    int16_t winding;
    uint8_t strokes;
    int8_t bearing;
    bool down;
} opal_pet_trace_t;

typedef struct {
    int8_t x, y;
    uint8_t speed, duration;
    bool valid;
} opal_pet_input_style_t;

typedef struct {
    opal_pet_trace_t trace;
    int64_t clip_started_us, next_blink_us;
    opal_pet_action_t action;
    opal_pet_input_style_t captured, clip_style;
    opal_pet_visual_t last_visual;
    uint16_t last_tick;
    int8_t variation;
    bool closed, visible;
} opal_pet_t;

/* Touch samples are consumed only on the pet view and retained only until a
 * gesture completes. The result is a display action, never a hardware command. */
opal_pet_action_t opal_pet_sample(opal_pet_t *pet, int64_t now_us, bool down,
                                 bool pressed_in_view, uint16_t x, uint16_t y);
void opal_pet_set_visible(opal_pet_t *pet, bool visible, int64_t now_us);
/* Other local model callers can request a clip through this same interface. */
void opal_pet_play(opal_pet_t *pet, opal_pet_action_t action, int64_t now_us);
opal_pet_visual_t opal_pet_visual(opal_pet_t *pet, int64_t now_us);
const char *opal_pet_action_name(opal_pet_action_t action);

enum { OPAL_PET_FEATURES = 12 };
opal_pet_action_t opal_pet_infer(const int8_t features[OPAL_PET_FEATURES]);
size_t opal_pet_model_size(void);
