#include "opal_dap_lease.h"

bool opal_dap_lease_take(opal_dap_lease_t *lease, uint8_t owners[OPAL_FREE_PIN_COUNT], bool tf_in_use)
{
    if (!lease || !owners || lease->claimed) return false;
    for (unsigned pin = OPAL_DAP_TX; pin <= OPAL_DAP_SWDIO; ++pin) {
        if (opal_pin_blocked(pin, tf_in_use) || owners[pin - 1U] != OPAL_PIN_FREE) return false;
    }
    for (unsigned pin = OPAL_DAP_TX; pin <= OPAL_DAP_SWDIO; ++pin) owners[pin - 1U] = OPAL_PIN_DAP;
    lease->claimed = true;
    return true;
}

bool opal_dap_lease_release(opal_dap_lease_t *lease, uint8_t owners[OPAL_FREE_PIN_COUNT])
{
    if (!lease || !owners || !lease->claimed) return false;
    for (unsigned pin = OPAL_DAP_TX; pin <= OPAL_DAP_SWDIO; ++pin) {
        if (owners[pin - 1U] != OPAL_PIN_DAP) return false;
    }
    for (unsigned pin = OPAL_DAP_TX; pin <= OPAL_DAP_SWDIO; ++pin) owners[pin - 1U] = OPAL_PIN_FREE;
    lease->claimed = false;
    return true;
}
