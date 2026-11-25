#pragma once

#include <stdint.h>
#include "esp_err.h"

/* Board-private access to the existing I2C0 PMIC device. */
esp_err_t opal_board_pmic_verify(void);
esp_err_t opal_board_pmic_read(uint8_t reg, uint8_t *value);
esp_err_t opal_board_pmic_write(uint8_t reg, uint8_t value);
