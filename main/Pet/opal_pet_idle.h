#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    OPAL_PET_IDLE_NONE,
    OPAL_PET_IDLE_BLINK,
    OPAL_PET_IDLE_PEEK,
    OPAL_PET_IDLE_DROWSY,
    OPAL_PET_IDLE_SMILE,
} opal_pet_idle_action_t;

typedef struct {
    uint32_t waited_ms, inactive_ms;
    uint16_t page_seconds;
    uint8_t last_human, last_idle;
    int8_t style, accent;
    bool first;
} opal_pet_idle_input_t;

typedef struct {
    uint16_t interval_ms, dwell_ms;
    uint8_t action;
} opal_pet_idle_output_t;

opal_pet_idle_output_t opal_pet_idle_infer(const opal_pet_idle_input_t *input);
size_t opal_pet_idle_model_size(void);
