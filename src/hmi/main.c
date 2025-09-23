#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/timers.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "lvgl.h"
#include "display.h"   // ton driver SSD1963 (display_init, display_set_backlight_percent)

static const char *TAG = "HMI";
static TimerHandle_t lvgl_tick_timer;

// Timer périodique qui incrémente l’horloge interne de LVGL (tous les 5 ms)
static void lv_tick_cb(TimerHandle_t) { lv_tick_inc(5); }


void app_main(void) {

    size_t psram_total = heap_caps_get_total_size(MALLOC_CAP_SPIRAM);
    size_t psram_free  = heap_caps_get_free_size (MALLOC_CAP_SPIRAM);
    ESP_LOGI("PSRAM", "Total=%u bytes, Free=%u bytes",
             (unsigned)psram_total, (unsigned)psram_free);

    ESP_LOGI(TAG, "Boot LVGL v9…");
    lv_init();

    // Démarrgite le timer de 'tick' LVGL
    lvgl_tick_timer = xTimerCreate("lv_tick", pdMS_TO_TICKS(5), pdTRUE, NULL, lv_tick_cb);
    xTimerStart(lvgl_tick_timer, 0);

    // Init de l’écran (SSD1963 i80 / 800x480 / RGB565)
    lv_display_t *disp = NULL;
    display_cfg_t cfg = {
        .hres = 800,
        .vres = 480,
        .buf_lines = 60    // 60 lignes par buffer LVGL (compromis RAM/latence)
    };
    esp_err_t r = display_init(&cfg, &disp);
    if (r != ESP_OK) {
        ESP_LOGE(TAG, "Display init failed (%d).", r);
        // On continue pour voir que le code tourne, mais l’affichage ne sortira pas.
    } else {
        // Allume le rétroéclairage (80%) — tu peux ajuster 0..100
        display_set_backlight_percent(80);
    }

    // ----------- UI minimale : un label centré avec un gros texte -----------
    // Note : pour une grosse police, active Montserrat 28/32/48 dans lv_conf.h (cf. section 3)
    lv_obj_t *label = lv_label_create(lv_screen_active());
    lv_label_set_text(label, "Hello world");
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(label);

    // Boucle principale LVGL (10 ms)
    while (1) {
        lv_timer_handler();
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}