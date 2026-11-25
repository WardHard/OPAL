#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* DAP_ProcessCommand of the reviewed SWD-only profile. Use one owner task,
 * after DAP_Setup, and send every request through this adapter. */
typedef uint32_t (*opal_dap_raw_dispatch_t)(const uint8_t *request, uint8_t *response);

typedef struct {
    opal_dap_raw_dispatch_t raw;
    bool swd_open;
    bool configured;
} opal_dap_checked_t;

void opal_dap_checked_init(opal_dap_checked_t *state, opal_dap_raw_dispatch_t raw);
bool opal_dap_checked_dispatch(void *context, const uint8_t *request, size_t request_size,
                               uint8_t *response, size_t response_capacity, size_t *response_size);
