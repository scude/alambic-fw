/**************************************************************************************
 * Affichage SSD1963 (800x480, RGB565) sur ESP32-S3 en bus parallèle i80 + LVGL
 * ------------------------------------------------------------------------------------
 * Ce fichier montre :
 *  - La config des GPIOs (16 bits de data + signaux i80 : WR, RD, CS, DC/RS, RST, BL)
 *  - L’initialisation du backlight (PWM via LEDC) et un setter de luminosité (%)
 *  - La séquence d’init du contrôleur SSD1963 (PLL, pclk, timings H/V, format pixel)
 *  - L’intégration LVGL (création du display, buffers DMA, callback de flush)
 *  - Un test simple de remplissage plein écran
 *
 * Vocabulaire rapide :
 *  - i80 (aussi appelé “8080 parallel interface”) : bus parallèle avec /WR, /RD, DC/RS
 *    * DC/RS = 0 => écriture d’une commande
 *    * DC/RS = 1 => écriture de paramètres/données
 *  - RGB565 : 16 bits par pixel (5 bits R, 6 bits G, 5 bits B)
 *
 * À adapter :
 *  - Les numéros de PIN_* selon ton câblage réel (voir le pinout du module 7")
 *  - Les timings (HSW, HBP, HFP, VSW, VBP, VFP) pour la stabilité/synchronisation
 *  - La fréquence pclk (io_cfg.pclk_hz) et le triplet 0xE6 (write_cmd 0xE6) côté SSD1963
 *
 *************************************************************************************/

#include "display.h"                 // ton header local (struct display_cfg_t, prototypes…)
#include "esp_log.h"
#include "esp_err.h"
#include "esp_check.h"               // fournit ESP_RETURN_ON_FALSE / ESP_GOTO_ON_FALSE / etc.
#include "driver/gpio.h"
#include "driver/ledc.h"             // PWM (LEDC) pour le rétroéclairage
#include "esp_lcd_panel_io.h"        // couche IO pour bus i80
#include "esp_lcd_panel_interface.h" // types de panel/IO
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"           // heap_caps_malloc (DMA/internal)
#include <string.h>

static const char *TAG = "SSD1963_PORT";

/* ========= PINS À ADAPTER =========
 * NOTE : Les pins ci-dessous sont des EXEMPLES. Adapte selon ta nappe/PCB.
 *         - DC (=RS) : sélectionne cmd (0) vs data (1)
 *         - WR : front actif pour échantillonner les data vers le LCD
 *         - RD : requis par le bus i80, mais on ne lit généralement pas : le laisser HIGH
 *         - CS : chip select (actif bas)
 *         - RST : reset matériel du contrôleur SSD1963 (actif bas)
 *         - BL : commande rétroéclairage. Ici piloté en PWM via LEDC (ESP32-S3)
 */
// -------- Bus DATA 16 bits --------
// Chaque "PIN_LCD_Dx" correspond à DBx sur le LCD.
// Ce mapping correspond exactement au câblage que tu as fait sur l’ESP32-S3.
#define PIN_LCD_D0    14   // DB0
#define PIN_LCD_D1    13   // DB1
#define PIN_LCD_D2    12   // DB2
#define PIN_LCD_D3    11   // DB3
#define PIN_LCD_D4    10   // DB4
#define PIN_LCD_D5    9    // DB5
#define PIN_LCD_D6    8    // DB6
#define PIN_LCD_D7    18   // DB7
#define PIN_LCD_D8    17   // DB8
#define PIN_LCD_D9    7    // DB9
#define PIN_LCD_D10   6    // DB10
#define PIN_LCD_D11   5    // DB11
#define PIN_LCD_D12   4    // DB12
#define PIN_LCD_D13   42   // DB13
#define PIN_LCD_D14   41   // DB14
#define PIN_LCD_D15   40   // DB15

// -------- Signaux de contrôle --------
#define PIN_LCD_WR    20   // WR : "Write strobe" -> impulsion pour écrire les données
#define PIN_LCD_RD    -1   // RD : "Read strobe" -> pas câblé (toujours inactif, HIGH)
#define PIN_LCD_CS    48   // CS : "Chip Select" -> actif quand à 0
#define PIN_LCD_DC    19   // RS/DC : Register Select / Data Command
                           //         0 = commande, 1 = données
#define PIN_LCD_RST   21   // RESET : reset matériel du SSD1963 (actif bas)
#define PIN_LCD_BL    2    // Backlight : contrôle du rétroéclairage (ON/OFF ou PWM possible)

/* Handles globaux :
 *  - s_i80_bus : instance du bus i80 créé via esp_lcd_new_i80_bus()
 *  - s_io      : instance IO “i80” pour envoyer cmd/params/couleurs
 *  - s_disp    : handle LVGL du “display”
 */
static esp_lcd_i80_bus_handle_t   s_i80_bus = NULL;
static esp_lcd_panel_io_handle_t  s_io      = NULL;
static lv_display_t              * s_disp    = NULL;

/* ================================ Helpers bas niveau ================================
 * Ces 3 petites fonctions encapsulent l’envoi “style i80” via l’API esp_lcd :
 *   - write_cmd()   : envoie un octet de commande (DC=0)
 *   - write_param() : envoie des paramètres consécutifs (DC=1)
 *   - write_color() : envoie un flux de pixels (typiquement après cmd 0x2C "Memory Write")
 *
 * NB : l’API esp_lcd gère pour nous l’état du signal DC en fonction du type (cmd/param/color).
 *      Le paramètre “cmd” passé à esp_lcd_panel_io_tx_param() est ignoré quand on envoie
 *      des “params” (c’est DC=1 qui compte), mais on lui passe souvent 0x00 par convention.
 * ===================================================================================*/
static inline void write_cmd(uint8_t cmd) {
    if (!s_io) return;
    (void) esp_lcd_panel_io_tx_param(s_io, cmd, NULL, 0);
}

static inline void write_param(const void *data, size_t len) {
    if (!s_io || !data || !len) return;
    (void) esp_lcd_panel_io_tx_param(s_io, 0x00 /*ignored*/, data, len);
}

static inline void write_color(const void *data, size_t len_bytes) {
    if (!s_io || !data || !len_bytes) return;
    (void) esp_lcd_panel_io_tx_color(s_io, 0x2C /* Memory Write */, data, len_bytes);
}

/* ================================ Backlight (rétroéclairage) ================================
 * Deux cas :
 *   - ESP32-S3 : on configure un PWM (LEDC) à ~20 kHz pour éviter le scintillement audible.
 *                On démarre à ~80% puis on offre un setter 0..100% (display_set_backlight_percent).
 *   - Autres cibles : simple ON/OFF via GPIO (pas de PWM ici).
 * ===========================================================================================*/
static void backlight_init(void) {
#if CONFIG_IDF_TARGET_ESP32S3
    // 1) Timer LEDC à 20 kHz, résolution 10 bits (0..1023)
    ledc_timer_config_t tcfg = {
        .speed_mode       = LEDC_LOW_SPEED_MODE,
        .duty_resolution  = LEDC_TIMER_10_BIT,
        .timer_num        = LEDC_TIMER_0,
        .freq_hz          = 20000,
        .clk_cfg          = LEDC_AUTO_CLK
    };
    ledc_timer_config(&tcfg);

    // 2) Canal LEDC sur la broche BL
    ledc_channel_config_t ccfg = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel    = LEDC_CHANNEL_0,
        .timer_sel  = LEDC_TIMER_0,
        .gpio_num   = PIN_LCD_BL,
        .duty       = 0,  // démarre éteint (sécurité)
        .hpoint     = 0
    };
    ledc_channel_config(&ccfg);

    // 3) Allume ~80% par défaut (ajuste si trop fort/faible)
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, 820);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
#else
    // Fallback : sortie digitale simple
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << PIN_LCD_BL,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = 0,
        .pull_down_en = 0,
        .intr_type = GPIO_INTR_DISABLE
    };
    gpio_config(&io);
    gpio_set_level(PIN_LCD_BL, 1); // ON
#endif
}

/* Setter de luminosité en % (0..100). N’agit que si PWM configuré (ESP32-S3).
 * Conversion simple : % -> duty 10 bits.
 */
void display_set_backlight_percent(int percent) {
#if CONFIG_IDF_TARGET_ESP32S3
    if (percent < 0)   percent = 0;
    if (percent > 100) percent = 100;
    int duty = (percent * 1023) / 100;
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, duty);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
#else
    (void)percent; // pas de PWM ici
#endif
}

/* ======================== Séquence d’initialisation du SSD1963 =========================
 * Objectif : configurer le contrôleur pour :
 *   - Résolution 800 (H) x 480 (V)
 *   - Format pixels 16bpp (RGB565)
 *   - Timings de synchro (HSW/HBP/HFP, VSW/VBP/VFP)
 *   - Horloges (PLL interne SSD1963 et pclk LSHIFT)
 *
 * Étapes classiques :
 *   1) Reset matériel (broche RST), puis “Soft reset” (cmd 0x01)
 *   2) Configuration PLL (cmd 0xE2 / 0xE0) -> nécessaire pour générer pclk stable
 *   3) Config pclk (0xE6) : définit le LSHIFT, à ajuster selon ton panneau
 *   4) Mode LCD + dimensions (0xB0)
 *   5) Timings horizontaux (0xB4) et verticaux (0xB6) -> à affiner !
 *   6) Format pixel (0x3A = 0x55 -> 16bpp)
 *   7) Fenêtre par défaut sur tout l’écran (0x2A/0x2B)
 *   8) ON (0x29)
 * ======================================================================================*/
static void ssd1963_init_sequence(int hres, int vres) {
    // 0) Reset matériel : RST=0 puis 1 (si la broche est câblée)
    if (PIN_LCD_RST >= 0) {
        gpio_config_t rst = {
            .pin_bit_mask = 1ULL << PIN_LCD_RST,
            .mode = GPIO_MODE_OUTPUT,
            .pull_up_en = 0,
            .pull_down_en = 0,
            .intr_type = GPIO_INTR_DISABLE
        };
        gpio_config(&rst);
        gpio_set_level(PIN_LCD_RST, 0);
        vTaskDelay(pdMS_TO_TICKS(20));
        gpio_set_level(PIN_LCD_RST, 1);
        vTaskDelay(pdMS_TO_TICKS(120));
    }

    // 1) Soft reset
    write_cmd(0x01);
    vTaskDelay(pdMS_TO_TICKS(10));

    // 2) PLL : valeurs d’exemple. À ajuster selon la doc et la qualité du signal.
    write_cmd(0xE2); uint8_t pll1[3] = {0x1D, 0x02, 0x04}; write_param(pll1, 3); // mul/div
    write_cmd(0xE0); uint8_t pll_start = 0x01; write_param(&pll_start, 1);       // PLL start
    vTaskDelay(pdMS_TO_TICKS(10));
    write_cmd(0xE0); uint8_t pll_lock = 0x03; write_param(&pll_lock, 1);         // PLL lock
    vTaskDelay(pdMS_TO_TICKS(10));

    // 3) Pixel clock (LSHIFT) : triplet à calibrer pour avoir une image stable (pas de neige/déchirure)
    write_cmd(0xE6); uint8_t pclk[3] = {0x04, 0x93, 0xE0}; write_param(pclk, 3);

    // 4) Mode LCD : TFT, 16bpp, dimensions hres-1 / vres-1
    write_cmd(0xB0); uint8_t lcd_mode[7] = {
        0x20, 0x00,  // TFT, Hsync+Vsync+DE actif (selon schéma de ton panneau)
        (uint8_t)((hres-1)>>8), (uint8_t)((hres-1)&0xFF),
        (uint8_t)((vres-1)>>8), (uint8_t)((vres-1)&0xFF),
        0x00
    }; write_param(lcd_mode, 7);

    // 5) Timings horizontaux (HSW/HBP/HFP) — valeurs “placeholders” à affiner
    //    HSW: largeur d’impulsion HSYNC
    //    HBP: back porch (après HSW, avant zone visible)
    //    HFP: front porch (après zone visible, avant HSW suivant)
    uint16_t hsw=1+20, hbp=46, hfp=210;
    write_cmd(0xB4);
    uint8_t hsync[7] = {
        (uint8_t)((hsw-1)>>8), (uint8_t)((hsw-1)&0xFF),
        (uint8_t)(hbp>>8),     (uint8_t)(hbp&0xFF),
        (uint8_t)(hfp>>8),     (uint8_t)(hfp&0xFF),
        0x00
    }; write_param(hsync, 7);

    // 6) Timings verticaux (VSW/VBP/VFP) — idem, à affiner
    uint16_t vsw=1+10, vbp=23, vfp=22;
    write_cmd(0xB6);
    uint8_t vsync[7] = {
        (uint8_t)((vsw-1)>>8), (uint8_t)((vsw-1)&0xFF),
        (uint8_t)(vbp>>8),     (uint8_t)(vbp&0xFF),
        (uint8_t)(vfp>>8),     (uint8_t)(vfp&0xFF),
        0x00
    }; write_param(vsync, 7);

    // 7) Format pixel 16bpp (RGB565)
    write_cmd(0x3A); uint8_t pf = 0x55; write_param(&pf, 1);

    // 8) Fenêtre par défaut = plein écran
    write_cmd(0x2A); uint8_t col[4] = {0x00,0x00,(uint8_t)((hres-1)>>8),(uint8_t)((hres-1)&0xFF)}; write_param(col,4);
    write_cmd(0x2B); uint8_t row[4] = {0x00,0x00,(uint8_t)((vres-1)>>8),(uint8_t)((vres-1)&0xFF)}; write_param(row,4);

    // 9) ON
    write_cmd(0x29);
}

/* ======================== Callback LVGL : flush d’une zone =========================
 * LVGL dessine dans des buffers en RAM, puis demande au driver d’envoyer une zone
 * rectangulaire (x1..x2, y1..y2) vers l’écran. Ici on :
 *   - fixe la fenêtre (0x2A/0x2B) à cette zone,
 *   - envoie les pixels (RGB565) via write_color(),
 *   - signale à LVGL que le flush est fini (lv_display_flush_ready).
 * NB : LVGL nous donne le pointeur “px_map” (RGB565) et on calcule la taille en octets.
 * ==================================================================================*/
static void lvgl_flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map) {
    if (!s_io) { lv_display_flush_ready(disp); return; }

    int32_t x1 = area->x1, y1 = area->y1;
    int32_t x2 = area->x2, y2 = area->y2;

    // fenêtre (col/row)
    uint8_t col[4] = { (uint8_t)(x1>>8), (uint8_t)x1, (uint8_t)(x2>>8), (uint8_t)x2 };
    uint8_t row[4] = { (uint8_t)(y1>>8), (uint8_t)y1, (uint8_t)(y2>>8), (uint8_t)y2 };

    write_cmd(0x2A); write_param(col, 4);
    write_cmd(0x2B); write_param(row, 4);

    // envoi du bloc de pixels RGB565
    size_t len_bytes = (size_t)((x2 - x1 + 1) * (y2 - y1 + 1) * 2);
    write_color(px_map, len_bytes);

    // on rend la main à LVGL
    lv_display_flush_ready(disp);
}

/* ======================== Test simple : remplissage plein écran ====================
 * Remplit l’écran d’une couleur (RGB565). On écrit ligne par ligne pour limiter la RAM.
 * Utile pour vérifier :
 *   - que l’initialisation i80/SSD1963 fonctionne
 *   - que l’orientation/timings sont OK (une couleur pleine nette = bon signe)
 * ==================================================================================*/
void display_test_fill(uint16_t color565) {
#if CONFIG_IDF_TARGET_ESP32S3
    if (!s_io) return;

    // tampon d’une ligne (800 pixels * 2 octets)
    uint16_t line[800];
    for (int i = 0; i < 800; i++) line[i] = color565;

    // fenêtre plein écran
    uint8_t col[4] = {0x00,0x00, (uint8_t)((800-1)>>8), (uint8_t)((800-1)&0xFF)};
    uint8_t row[4] = {0x00,0x00, (uint8_t)((480-1)>>8), (uint8_t)((480-1)&0xFF)};
    write_cmd(0x2A); write_param(col, 4);
    write_cmd(0x2B); write_param(row, 4);

    // écriture des 480 lignes
    write_cmd(0x2C);
    for (int y = 0; y < 480; y++) {
        write_color(line, sizeof(line));
    }
#else
    (void)color565;
#endif
}

/* ============================ Initialisation principale ============================
 * display_init() effectue :
 *   - Init backlight (PWM si S3)
 *   - Création du bus i80 (esp_lcd_new_i80_bus) en 16 bits
 *   - Création de l’IO i80 (esp_lcd_new_panel_io_i80) : CS, pclk (WR), profondeur de queue
 *   - Séquence d’init du SSD1963 (ssd1963_init_sequence)
 *   - Intégration LVGL :
 *        * lv_display_create(hres, vres)
 *        * allocation de 2 buffers DMA internes (double buffering) pour accélérer le flush
 *        * configuration du format (RGB565) et callback de flush
 *
 * Paramètres :
 *   - cfg->hres / cfg->vres : résolution
 *   - cfg->buf_lines : nombre de lignes par buffer LVGL (compromis RAM/latence). Par défaut 40.
 *
 * Retour :
 *   - ESP_OK si tout va bien. Sinon un code d’erreur (no mem, not supported, etc.)
 * ==================================================================================*/
esp_err_t display_init(const display_cfg_t *cfg, lv_display_t **out_disp) {
#if CONFIG_IDF_TARGET_ESP32S3
    // Validation des paramètres de base
    ESP_RETURN_ON_FALSE(cfg && cfg->hres > 0 && cfg->vres > 0, ESP_ERR_INVALID_ARG, TAG, "bad cfg");

    // 1) Rétroéclairage
    backlight_init();

    // 2) Bus i80 : on indique DC, WR, source d’horloge, 16 GPIO data, largeur 16 bits
    //    max_transfer_bytes : taille max d’un transfert DMA (on prévoit “hres * 2 * buf_lines”)
    esp_lcd_i80_bus_config_t bus_cfg = {
        .dc_gpio_num = PIN_LCD_DC,
        .wr_gpio_num = PIN_LCD_WR,             // WR cadencé à pclk_hz côté IO
        .clk_src = LCD_CLK_SRC_DEFAULT,
        .data_gpio_nums = {
            PIN_LCD_D0, PIN_LCD_D1, PIN_LCD_D2, PIN_LCD_D3,
            PIN_LCD_D4, PIN_LCD_D5, PIN_LCD_D6, PIN_LCD_D7,
            PIN_LCD_D8, PIN_LCD_D9, PIN_LCD_D10, PIN_LCD_D11,
            PIN_LCD_D12, PIN_LCD_D13, PIN_LCD_D14, PIN_LCD_D15
        },
        .bus_width = 16,
        .max_transfer_bytes = cfg->hres * 2 * (cfg->buf_lines > 0 ? cfg->buf_lines : 40),
    };
    ESP_ERROR_CHECK(esp_lcd_new_i80_bus(&bus_cfg, &s_i80_bus));

    // 3) IO i80 : définit CS, fréquence pclk (vitesse des transferts), tailles de commandes
    //    - pclk_hz = 10 MHz pour démarrer (monter progressivement si stable)
    //    - lcd_cmd_bits / lcd_param_bits = 8 (cmd 8 bits, data/param aussi émis en 8 bits par l’IO)
    //      Le “16 bits pixel” est géré au niveau write_color (len en octets = nbPixels*2).
    esp_lcd_panel_io_i80_config_t io_cfg = {
        .cs_gpio_num = PIN_LCD_CS,
        .pclk_hz = 10 * 1000 * 1000,     // 10 MHz pour commencer ; on pourra monter (12–20 MHz)
        .trans_queue_depth = 10,         // nombre de transactions en file (DMA)
        .lcd_cmd_bits = 8,               // SSD1963 : commandes sur 8 bits
        .lcd_param_bits = 8,             // paramètres sur 8 bits
        .dc_levels = {                   // niveaux logiques pour DC suivant le type de transfert
            .dc_idle_level = 0,
            .dc_cmd_level  = 0,          // commande => DC=0
            .dc_dummy_level= 0,
            .dc_data_level = 1,          // data/param => DC=1
        },
        .on_color_trans_done = NULL,     // callback optionnel à la fin d’un transfert couleur
        .user_ctx = NULL,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_i80(s_i80_bus, &io_cfg, &s_io));

    // 4) Init du SSD1963 (horloges, timings, format, on)
    ssd1963_init_sequence(cfg->hres, cfg->vres);

    // 5) LVGL : création du “display” et buffers de rendu (double buffer DMA)
    s_disp = lv_display_create(cfg->hres, cfg->vres);
    int lines = cfg->buf_lines > 0 ? cfg->buf_lines : 40; // + de lignes = + RAM mais - d’appels flush
    size_t buf_bytes = (size_t)cfg->hres * lines * 2;     // 2 octets/pixel (RGB565)

    // Astuce : MALLOC_CAP_DMA|INTERNAL pour des transferts DMA rapides/stables
    void *buf1 = heap_caps_malloc(buf_bytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    void *buf2 = heap_caps_malloc(buf_bytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!buf1 || !buf2) {
        ESP_LOGE(TAG, "No mem for LVGL draw buffers");
        if (buf1) free(buf1);
        if (buf2) free(buf2);
        return ESP_ERR_NO_MEM;
    }

    lv_display_set_draw_buffers(s_disp, buf1, buf2);
    lv_display_set_render_mode(s_disp, LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_color_format(s_disp, LV_COLOR_FORMAT_RGB565);
    lv_display_set_flush_cb(s_disp, lvgl_flush_cb);

    if (out_disp) *out_disp = s_disp;
    ESP_LOGI(TAG, "SSD1963 ready (800x480, 16-bit, i80).");
    return ESP_OK;

#else
    // Pour d’autres cibles que l’ESP32-S3 : on compile, mais on n’initialise pas l’écran
    ESP_LOGW(TAG, "SSD1963 en i80 nécessite l’ESP32-S3. Compilation ok mais écran non initialisé.");
    (void)cfg; (void)out_disp;
    return ESP_ERR_NOT_SUPPORTED;
#endif
}