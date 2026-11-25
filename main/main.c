#include "opal_app.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static void application_task(void *argument)
{
    (void)argument;
    opal_app_run();
    vTaskDelete(NULL);
}

void app_main(void)
{
    BaseType_t result = xTaskCreatePinnedToCore(application_task, "opal_app", 8192, NULL, 4, NULL, 1);
    ESP_ERROR_CHECK(result == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
}
