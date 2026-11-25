#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

/* Main/Tools task only. Caller owns all four pads before requesting start. */
esp_err_t opal_dap_board_start(void);
esp_err_t opal_dap_board_stop(void);
bool opal_dap_board_safe(void);
const char *opal_dap_board_status(void);

/* Only the UART1 worker may execute these CMSIS-DAP profile hooks. */
void opal_dap_swd_connect(void);
void opal_dap_swd_disconnect(void);
void opal_dap_swd_clock(uint32_t level);
void opal_dap_swd_write(uint32_t level);
uint32_t opal_dap_swd_clock_input(void);
uint32_t opal_dap_swd_read(void);
void opal_dap_swd_direction(bool output);
