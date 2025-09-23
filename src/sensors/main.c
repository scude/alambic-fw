// src/sensors_main.c
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"

static const char *TAG = "SENSORS";

void app_main(void) {
    ESP_LOGI(TAG, "Sensors node booted (no LVGL).");
    // TODO: init I2C, UART inter-ESP, sondes, etc.
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}