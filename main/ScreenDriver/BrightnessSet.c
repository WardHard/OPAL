#include <stdio.h>
#include "BrightnessSet.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_lcd_panel_ops.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "brightness";
static esp_lcd_panel_io_handle_t io_handle_global;

void brightness_bind_panel_io(esp_lcd_panel_io_handle_t handle)
{
    io_handle_global = handle;
}

esp_err_t set_screen_brightness(uint8_t brig)
{
    if (io_handle_global == NULL) {
        ESP_LOGE(TAG, "Panel IO handle is not ready");
        return ESP_ERR_INVALID_STATE;
    }

    ESP_LOGD(TAG, "Setting brightness: 0x%02X (%d%%)", brig, (brig * 100) / 255);
    uint32_t full_cmd = 0;
    full_cmd = (LCD_OPCODE_WRITE_CMD << 24) | (0x51 << 8);

    esp_err_t ret = esp_lcd_panel_io_tx_param(io_handle_global, full_cmd, &brig, 1);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to set brightness: %s", esp_err_to_name(ret));
    }
    return ret;
}
