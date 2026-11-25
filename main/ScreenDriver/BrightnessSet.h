#ifndef BRIGHTNESS_SET_H
#define BRIGHTNESS_SET_H

#include <stdio.h>
#include <stdint.h>
#include "esp_err.h"
#include "esp_lcd_panel_io.h"

#define LCD_OPCODE_WRITE_CMD           (0x02ULL)

void brightness_bind_panel_io(esp_lcd_panel_io_handle_t handle);
esp_err_t set_screen_brightness(uint8_t brig);

#endif
