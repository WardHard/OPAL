#pragma once

#include <stdbool.h>
#include <stdint.h>

#define OPAL_FREE_PIN_COUNT 8U

typedef enum {
    OPAL_PIN_FREE = 0,
    OPAL_PIN_I2C,
    OPAL_PIN_INPUT,
    OPAL_PIN_OUTPUT,
    OPAL_PIN_PWM,
    OPAL_PIN_UART,
    OPAL_PIN_DAP,
} opal_pin_owner_t;

/* Public pin numbers are FREE1..FREE8, never raw ESP GPIO numbers. */
bool opal_pin_valid(unsigned pin);
bool opal_pin_blocked(unsigned pin, bool tf_in_use);
bool opal_pin_can_gpio(unsigned pin, bool tf_in_use, const uint8_t owners[OPAL_FREE_PIN_COUNT]);
bool opal_pin_can_i2c(unsigned sda, unsigned scl, bool tf_in_use,
                      const uint8_t owners[OPAL_FREE_PIN_COUNT]);
