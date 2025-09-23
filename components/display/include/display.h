#pragma once
#include "esp_err.h"
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int hres;         // 800
    int vres;         // 480
    int buf_lines;    // nb de lignes par buffer (ex: 40~80)
} display_cfg_t;

/* Initialise le contrôleur SSD1963 via bus i80 et enregistre un display LVGL.
   - Sur ESP32-S3: crée bus + IO + séquence d'init + flush_cb
   - Sur autre cible: retourne ESP_ERR_NOT_SUPPORTED (compilera quand même)
*/
esp_err_t display_init(const display_cfg_t *cfg, lv_display_t **out_disp);

/* (Stub pour l’instant) Initialise GT911 et connecte un input LVGL */
esp_err_t touch_init(int i2c_port, int sda_gpio, int scl_gpio, int int_gpio, int rst_gpio, lv_indev_t **out_indev);

#ifdef __cplusplus
}
#endif