#include "opal_pin_policy.h"

bool opal_pin_valid(unsigned pin)
{
    return pin >= 1U && pin <= OPAL_FREE_PIN_COUNT;
}

bool opal_pin_blocked(unsigned pin, bool tf_in_use)
{
    /* Only manual 1-bit SDMMC operation owns FREE6..8. */
    return !opal_pin_valid(pin) || (tf_in_use && pin >= 6U);
}

bool opal_pin_can_gpio(unsigned pin, bool tf_in_use, const uint8_t owners[OPAL_FREE_PIN_COUNT])
{
    if (!owners || opal_pin_blocked(pin, tf_in_use)) return false;
    const uint8_t owner = owners[pin - 1U];
    return owner == OPAL_PIN_FREE || owner == OPAL_PIN_INPUT ||
           owner == OPAL_PIN_OUTPUT || owner == OPAL_PIN_PWM;
}

bool opal_pin_can_i2c(unsigned sda, unsigned scl, bool tf_in_use,
                      const uint8_t owners[OPAL_FREE_PIN_COUNT])
{
    if (!owners || sda == scl || opal_pin_blocked(sda, tf_in_use) || opal_pin_blocked(scl, tf_in_use)) {
        return false;
    }
    /* Existing I2C pins may be reused when replacing that same bus. */
    return (owners[sda - 1U] == OPAL_PIN_FREE || owners[sda - 1U] == OPAL_PIN_I2C) &&
           (owners[scl - 1U] == OPAL_PIN_FREE || owners[scl - 1U] == OPAL_PIN_I2C);
}
