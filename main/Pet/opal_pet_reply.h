#pragma once

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

enum {
    OPAL_PET_REPLY_MAX_CHARS = 14,
    OPAL_PET_REPLY_CAPACITY = OPAL_PET_REPLY_MAX_CHARS * 3 + 1,
};

typedef enum {
    OPAL_PET_REPLY_ORDINARY,
    OPAL_PET_REPLY_REPEATED,
    OPAL_PET_REPLY_RETURNED,
    OPAL_PET_REPLY_FIRST_HELLO,
    OPAL_PET_REPLY_CONTEXT_COUNT,
} opal_pet_reply_context_t;

typedef enum {
    OPAL_PET_REPLY_OTHER,
    OPAL_PET_REPLY_HEAD,
    OPAL_PET_REPLY_EYE,
    OPAL_PET_REPLY_CHEEK_LEFT,
    OPAL_PET_REPLY_CHEEK_RIGHT,
    OPAL_PET_REPLY_RIBBON,
    OPAL_PET_REPLY_SWIPE_LEFT,
    OPAL_PET_REPLY_SWIPE_RIGHT,
    OPAL_PET_REPLY_SWIPE_UP,
    OPAL_PET_REPLY_SWIPE_DOWN,
    OPAL_PET_REPLY_HOLD,
    OPAL_PET_REPLY_DOUBLE,
    OPAL_PET_REPLY_GESTURE_COUNT,
} opal_pet_reply_gesture_t;

opal_pet_reply_gesture_t opal_pet_reply_gesture(uint8_t action, bool positioned, uint16_t x, uint16_t y,
                                                int8_t dx, int8_t dy);
/* Seed zero requests a greedy diagnostic. Normal requests sample the model.
 * Returns UTF-8 bytes excluding the terminating NUL. */
size_t opal_pet_reply_generate_context(uint8_t gesture, uint8_t context, uint32_t seed,
                                      char output[OPAL_PET_REPLY_CAPACITY]);
size_t opal_pet_reply_generate(uint8_t action, uint32_t seed,
                              char output[OPAL_PET_REPLY_CAPACITY]);
size_t opal_pet_reply_model_size(void);
