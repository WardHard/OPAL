#pragma once

#include "driver/i2c_master.h"

/* Borrow the board's BMI270 device handle on the application task. */
i2c_master_dev_handle_t opal_board_imu_device(void);
