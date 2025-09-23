#include "display.h"
#include "esp_log.h"
#include "esp_err.h"

static const char *TAG = "GT911_TOUCH";

esp_err_t touch_init(int i2c_port, int sda_gpio, int scl_gpio, int int_gpio, int rst_gpio, lv_indev_t **out_indev) {
    ESP_LOGW(TAG, "GT911: stub pour l’instant. On branchera l’I2C + LVGL input après que l’écran affiche.");
    if (out_indev) *out_indev = NULL;
    return ESP_OK;
}