#pragma once

#include "esp_err.h"
#include "photo_tilt.h"

esp_err_t photo_imu_init(void);
esp_err_t photo_imu_read_gravity(photo_gravity_t *gravity);
void photo_imu_idle(void);
void photo_imu_recover(void);
