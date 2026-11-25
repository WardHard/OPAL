#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

/* Invoke only on the existing OPAL application task. No function draws to LCD. */
esp_err_t opal_photo_enter(void);
bool opal_photo_tick(int64_t now);
/* Full-screen 460x460 RGB565, high byte first, borrowed until tick or leave. */
const uint8_t *opal_photo_frame(void);
bool opal_photo_ready(void);
bool opal_photo_calibrating(void);
void opal_photo_recenter(void);
void opal_photo_leave(void);
