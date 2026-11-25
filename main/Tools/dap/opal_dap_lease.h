#pragma once

#include "opal_pin_policy.h"

enum { OPAL_DAP_TX = 1, OPAL_DAP_RX = 2, OPAL_DAP_SWCLK = 3, OPAL_DAP_SWDIO = 4 };

typedef struct { bool claimed; } opal_dap_lease_t;

/* Run both functions on the same owner task/lock as all other pin tools.
 * Acquire before configuring UART1. Release only after UART1 and SWD have
 * been shut down and all affected pads have been returned to inputs. */
bool opal_dap_lease_take(opal_dap_lease_t *lease, uint8_t owners[OPAL_FREE_PIN_COUNT], bool tf_in_use);
bool opal_dap_lease_release(opal_dap_lease_t *lease, uint8_t owners[OPAL_FREE_PIN_COUNT]);
