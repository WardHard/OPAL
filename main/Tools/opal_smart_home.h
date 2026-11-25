#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool connected, light_valid, light_on, temp_valid, pending, failed;
    int16_t temp_deci_c;
} opal_smart_home_view_t;

typedef struct {
    int64_t seen_us, requested_us;
    uint16_t last_id, pending_id;
    uint8_t flags;
    int16_t temp_deci_c;
    bool failed;
} opal_smart_home_t;

opal_smart_home_view_t opal_smart_home_view(opal_smart_home_t *state, int64_t now_us);
bool opal_smart_home_ingest(opal_smart_home_t *state, const char *diag_line, int64_t now_us);
bool opal_smart_home_request(opal_smart_home_t *state, bool toggle_light, int64_t now_us,
                             uint16_t *id, uint8_t *set);
