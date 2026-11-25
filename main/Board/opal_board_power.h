#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#define OPAL_BOARD_POWER_DCDC3 3U /* VDD_PRG2, H8 pin 12 */
#define OPAL_BOARD_POWER_DCDC4 4U /* VDD_PRG3, H8 pin 11 */

typedef struct {
    bool enabled;
    uint16_t mv; /* PMIC voltage setpoint. Zero for an unrecognized selector. */
} opal_board_power_t;

/* Use from the board/application task. Init confirms both outputs off before
 * allowing an enable and can be retried after a communication failure. */
esp_err_t opal_board_power_init(void);
esp_err_t opal_board_power_disable_all(void);
bool opal_board_power_ready(void);
bool opal_board_power_mv_valid(unsigned channel, uint16_t mv);
esp_err_t opal_board_power_get(unsigned channel, opal_board_power_t *out);
/* With enabled=false, mv is ignored. Changing a live setpoint interrupts that rail. */
esp_err_t opal_board_power_set(unsigned channel, uint16_t mv, bool enabled);
