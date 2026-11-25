#include "photo_imu.h"

#include <string.h>
#include "bmi270.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "opal_board_imu.h"

enum { CONFIG_CHUNK = 46, BUS_TIMEOUT_MS = 15 };
static const char *TAG = "photo_imu";
static const uint8_t accel = BMI2_ACCEL;
static struct bmi2_dev imu;
static bool configured;
static bool enabled;

static BMI2_INTF_RETURN_TYPE read_register(uint8_t reg, uint8_t *data, uint32_t len,
                                         void *context)
{
    const esp_err_t ret = i2c_master_transmit_receive(context, &reg, 1, data, len, BUS_TIMEOUT_MS);
    return ret == ESP_OK ? BMI2_INTF_RET_SUCCESS : BMI2_E_COM_FAIL;
}

static BMI2_INTF_RETURN_TYPE write_register(uint8_t reg, const uint8_t *data, uint32_t len,
                                          void *context)
{
    uint8_t bytes[CONFIG_CHUNK + 1];
    if (len > CONFIG_CHUNK) return BMI2_E_COM_FAIL;
    bytes[0] = reg;
    memcpy(bytes + 1, data, len);
    const esp_err_t ret = i2c_master_transmit(context, bytes, len + 1, BUS_TIMEOUT_MS);
    return ret == ESP_OK ? BMI2_INTF_RET_SUCCESS : BMI2_E_COM_FAIL;
}

static void sensor_delay(uint32_t us, void *context)
{
    (void)context;
    if (us < 1000) esp_rom_delay_us(us);
    else vTaskDelay(pdMS_TO_TICKS((us + 999) / 1000) + 1);
}

static int8_t configure_accelerometer(void)
{
    struct bmi2_sens_config config = {.type = BMI2_ACCEL};
    int8_t ret = bmi270_get_sensor_config(&config, 1, &imu);
    if (ret != BMI2_OK) return ret;
    config.cfg.acc.odr = BMI2_ACC_ODR_100HZ;
    config.cfg.acc.range = BMI2_ACC_RANGE_2G;
    config.cfg.acc.bwp = BMI2_ACC_NORMAL_AVG4;
    config.cfg.acc.filter_perf = BMI2_PERF_OPT_MODE;
    return bmi270_set_sensor_config(&config, 1, &imu);
}

esp_err_t photo_imu_init(void)
{
    const i2c_master_dev_handle_t device = opal_board_imu_device();
    if (!device) return ESP_ERR_NOT_FOUND;
    if (imu.intf_ptr != device) photo_imu_recover();
    if (enabled) return ESP_OK;
    int8_t ret = BMI2_OK;
    if (!configured) {
        imu = (struct bmi2_dev) {
            .intf = BMI2_I2C_INTF,
            .read = read_register,
            .write = write_register,
            .delay_us = sensor_delay,
            .intf_ptr = device,
            .read_write_len = CONFIG_CHUNK,
        };
        ret = bmi270_init(&imu);
        if (ret == BMI2_OK) ret = configure_accelerometer();
    }
    if (ret == BMI2_OK) ret = bmi270_sensor_enable(&accel, 1, &imu);
    configured = enabled = ret == BMI2_OK;
    if (!enabled) {
        ESP_LOGW(TAG, "BMI270 initialization status %d", ret);
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "Using board BMI270 (100 Hz, ±2g)");
    return ESP_OK;
}

esp_err_t photo_imu_read_gravity(photo_gravity_t *gravity)
{
    if (!gravity) return ESP_ERR_INVALID_ARG;
    if (!enabled) return ESP_ERR_INVALID_STATE;
    struct bmi2_sens_data data = {0};
    if (bmi2_get_sensor_data(&data, &imu) != BMI2_OK) return ESP_FAIL;
    const float units = 1.0f / 16384.0f;
    *gravity = (photo_gravity_t){data.acc.x * units, data.acc.y * units, data.acc.z * units};
    return ESP_OK;
}

void photo_imu_idle(void)
{
    if (!enabled) return;
    if (bmi270_sensor_disable(&accel, 1, &imu) != BMI2_OK) configured = false;
    enabled = false;
}

void photo_imu_recover(void)
{
    configured = enabled = false;
}
