#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

typedef struct {
    /* The host retains the shared pins while enabled, even after card removal. */
    bool enabled;
    bool card_online;
    bool mounted;
    bool root_count_complete;
    esp_err_t last_error;
    uint64_t capacity_bytes;
    uint32_t root_entries;
    char name[8];
} opal_tf_status_t;

/* Application task only. Acquire FREE6..8 and TF power before enabling.
 * A supported physical card can be online without a supported FAT volume.
 * Disable before releasing power and the pin reservation. */
esp_err_t opal_tf_enable(void);
esp_err_t opal_tf_disable(void);
bool opal_tf_poll(int64_t now);
void opal_tf_get_status(opal_tf_status_t *out);
