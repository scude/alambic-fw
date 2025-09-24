// main.c — SSD1963 (ESP-IDF, ESP32-S3, i80 16-bit)
// - Backlight OFF during init, first clear BLACK, then fade-in
// - Forces 16-bit pixel interface + RGB address mode
// - Color cycle: RED → GREEN → BLUE → WHITE → BLACK (1s each)
// - Manual per-line fills (no draw_bitmap coalescing)
// - Draws "HELLO WORLD" centered (5x7 bitmap font, scale 3) with black outline

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_err.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_interface.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_ssd1963.h"

static const char *TAG = "SSD1963_MINI";

#define LCD_H_RES 800
#define LCD_V_RES 480

// ---------------- Pinout ----------------
#define PIN_LCD_DC    19   // RS (D/C)
#define PIN_LCD_WR    20   // WR strobe
#define PIN_LCD_RST   21   // RESET
#define PIN_LCD_CS    48   // CS
#define PIN_LCD_BL     2   // Backlight (PWM)

// Data bus D0..D15 (order matters!)
static const int s_data_gpios[16] = {
    /* D0  */ 14, /* D1  */ 13, /* D2  */ 12, /* D3  */ 11,
    /* D4  */ 10, /* D5  */  9, /* D6  */  8, /* D7  */ 18,
    /* D8  */ 17, /* D9  */  7, /* D10 */  6, /* D11 */  5,
    /* D12 */  4, /* D13 */ 42, /* D14 */ 41, /* D15 */ 40
};

// ---------------- Bus / timing ----------------
#define I80_WR_HZ           10000000  // 10 MHz safe start

// Backlight PWM (LEDC)
#define BL_LEDC_TIMER       LEDC_TIMER_0
#define BL_LEDC_CHANNEL     LEDC_CHANNEL_0
#define BL_LEDC_RES         LEDC_TIMER_10_BIT
#define BL_FREQ_HZ          20000
#define BL_DUTY_0_1000(v)   ((((1U << 10) - 1) * (v)) / 1000U)

// If colors swapped, flip this or set BGR bit in address mode.
#define SWAP_COLOR_BYTES    true

// ---------------- SSD1963 commands (subset) ----------------
#define CMD_SET_COLUMN      0x2A
#define CMD_SET_PAGE        0x2B
#define CMD_WRITE_MEMORY    0x2C
#define CMD_SET_ADDR_MODE   0x36  // RGB/BGR + mirroring/rotation
#define CMD_SET_PIX_IF      0xF0  // Pixel data interface width

// ---------------- Helpers ----------------
static inline uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b) {
    return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
}

static void backlight_pwm_init(void)
{
    ledc_timer_config_t tcfg = {
        .speed_mode       = LEDC_LOW_SPEED_MODE,
        .duty_resolution  = BL_LEDC_RES,
        .timer_num        = BL_LEDC_TIMER,
        .freq_hz          = BL_FREQ_HZ,
        .clk_cfg          = LEDC_AUTO_CLK
    };
    ESP_ERROR_CHECK(ledc_timer_config(&tcfg));

    ledc_channel_config_t ccfg = {
        .gpio_num       = PIN_LCD_BL,
        .speed_mode     = LEDC_LOW_SPEED_MODE,
        .channel        = BL_LEDC_CHANNEL,
        .timer_sel      = BL_LEDC_TIMER,
        .duty           = 0,      // start OFF
        .hpoint         = 0,
        .intr_type      = LEDC_INTR_DISABLE
    };
    ESP_ERROR_CHECK(ledc_channel_config(&ccfg));
}

static void backlight_set_permille(uint16_t duty_permille)
{
    uint32_t duty = BL_DUTY_0_1000(duty_permille);
    ESP_ERROR_CHECK(ledc_set_duty(LEDC_LOW_SPEED_MODE, BL_LEDC_CHANNEL, duty));
    ESP_ERROR_CHECK(ledc_update_duty(LEDC_LOW_SPEED_MODE, BL_LEDC_CHANNEL));
}

static void backlight_fade_in(uint16_t target_permille, uint16_t ms_total)
{
    const int steps = 16;
    for (int i = 1; i <= steps; ++i) {
        uint16_t p = (uint16_t)((target_permille * i) / steps);
        backlight_set_permille(p);
        vTaskDelay(pdMS_TO_TICKS(ms_total / steps));
    }
}

static inline esp_err_t io_tx_param(esp_lcd_panel_io_handle_t io, uint8_t cmd, const void *params, size_t nbytes)
{
    return esp_lcd_panel_io_tx_param(io, cmd, params, nbytes);
}

static inline esp_err_t io_tx_color(esp_lcd_panel_io_handle_t io, const void *color, size_t nbytes)
{
    return esp_lcd_panel_io_tx_color(io, CMD_WRITE_MEMORY, color, nbytes);
}

static void ssd1963_set_window(esp_lcd_panel_io_handle_t io, uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1)
{
    uint8_t col[4] = { x0 >> 8, x0 & 0xFF, x1 >> 8, x1 & 0xFF };
    uint8_t row[4] = { y0 >> 8, y0 & 0xFF, y1 >> 8, y1 & 0xFF };
    ESP_ERROR_CHECK(io_tx_param(io, CMD_SET_COLUMN, col, sizeof(col)));
    ESP_ERROR_CHECK(io_tx_param(io, CMD_SET_PAGE,   row, sizeof(row)));
}

// Fill entire screen with one color (per-line writes; tightly bounded tx size)
static void fill_screen_per_line(esp_lcd_panel_io_handle_t io, uint16_t color565)
{
    static uint16_t *line = NULL;
    if (!line) {
        line = heap_caps_malloc(LCD_H_RES * sizeof(uint16_t), MALLOC_CAP_DMA);
        if (!line) { ESP_LOGE("FILL", "No DMA line buffer"); return; }
    }
    for (int x = 0; x < LCD_H_RES; ++x) line[x] = color565;

    for (int y = 0; y < LCD_V_RES; ++y) {
        ssd1963_set_window(io, 0, y, LCD_H_RES - 1, y);
        ESP_ERROR_CHECK(io_tx_color(io, line, LCD_H_RES * sizeof(uint16_t)));
    }
}

// ---------- 5x7 Font (only what we need for "HELLO WORLD" + space) ----------
// 5x7 font (MSB -> col4, LSB -> col0), A–Z + ' ' + '=' + ':'
static const uint8_t font5x7[][7] = {
    // SPACE (0)
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00}, // ' '
    // A
    {0x0E,0x11,0x11,0x1F,0x11,0x11,0x11}, // 'A'
    // B
    {0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E}, // 'B'
    // C
    {0x0E,0x11,0x10,0x10,0x10,0x11,0x0E}, // 'C'
    // D
    {0x1E,0x11,0x11,0x11,0x11,0x11,0x1E}, // 'D'
    // E
    {0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F}, // 'E'
    // F
    {0x1F,0x10,0x10,0x1E,0x10,0x10,0x10}, // 'F'
    // G
    {0x0E,0x11,0x10,0x17,0x11,0x11,0x0F}, // 'G'
    // H
    {0x11,0x11,0x11,0x1F,0x11,0x11,0x11}, // 'H'
    // I
    {0x0E,0x04,0x04,0x04,0x04,0x04,0x0E}, // 'I'
    // J
    {0x07,0x02,0x02,0x02,0x12,0x12,0x0C}, // 'J'
    // K
    {0x11,0x12,0x14,0x18,0x14,0x12,0x11}, // 'K'
    // L
    {0x10,0x10,0x10,0x10,0x10,0x10,0x1F}, // 'L'
    // M
    {0x11,0x1B,0x15,0x15,0x11,0x11,0x11}, // 'M'
    // N
    {0x11,0x19,0x15,0x13,0x11,0x11,0x11}, // 'N'
    // O
    {0x0E,0x11,0x11,0x11,0x11,0x11,0x0E}, // 'O'
    // P
    {0x1E,0x11,0x11,0x1E,0x10,0x10,0x10}, // 'P'
    // Q
    {0x0E,0x11,0x11,0x11,0x15,0x12,0x0D}, // 'Q'
    // R
    {0x1E,0x11,0x11,0x1E,0x14,0x12,0x11}, // 'R'
    // S
    {0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E}, // 'S'
    // T
    {0x1F,0x04,0x04,0x04,0x04,0x04,0x04}, // 'T'
    // U
    {0x11,0x11,0x11,0x11,0x11,0x11,0x0E}, // 'U'
    // V
    {0x11,0x11,0x11,0x11,0x11,0x0A,0x04}, // 'V'
    // W
    {0x11,0x11,0x11,0x15,0x15,0x15,0x0A}, // 'W'
    // X
    {0x11,0x11,0x0A,0x04,0x0A,0x11,0x11}, // 'X'
    // Y
    {0x11,0x11,0x11,0x0A,0x04,0x04,0x04}, // 'Y'
    // Z
    {0x1F,0x01,0x02,0x04,0x08,0x10,0x1F}, // 'Z'
    // '='
    {0x00,0x1F,0x00,0x1F,0x00,0x00,0x00}, // '='
    // ':'
    {0x00,0x04,0x00,0x00,0x00,0x04,0x00}, // ':'
};


typedef enum { GLYPH_SPACE=0, GLYPH_D, GLYPH_E, GLYPH_H, GLYPH_L, GLYPH_O, GLYPH_R, GLYPH_W } glyph_id_t;

static const uint8_t* glyph_for_char(char c)
{
    switch (c) {
        case ' ': return font5x7[0];
        case 'A': return font5x7[1];
        case 'B': return font5x7[2];
        case 'C': return font5x7[3];
        case 'D': return font5x7[4];
        case 'E': return font5x7[5];
        case 'F': return font5x7[6];
        case 'G': return font5x7[7];
        case 'H': return font5x7[8];
        case 'I': return font5x7[9];
        case 'J': return font5x7[10];
        case 'K': return font5x7[11];
        case 'L': return font5x7[12];
        case 'M': return font5x7[13];
        case 'N': return font5x7[14];
        case 'O': return font5x7[15];
        case 'P': return font5x7[16];
        case 'Q': return font5x7[17];
        case 'R': return font5x7[18];
        case 'S': return font5x7[19];
        case 'T': return font5x7[20];
        case 'U': return font5x7[21];
        case 'V': return font5x7[22];
        case 'W': return font5x7[23];
        case 'X': return font5x7[24];
        case 'Y': return font5x7[25];
        case 'Z': return font5x7[26];
        case '=': return font5x7[27];
        case ':': return font5x7[28];
        default:  return font5x7[0]; // space
    }
}


// Draw filled rectangle (w*h) in one shot (small blocks, e.g., 3x3)
static void fill_rect(esp_lcd_panel_io_handle_t io, int x, int y, int w, int h, uint16_t color565)
{
    if (x < 0 || y < 0 || x >= LCD_H_RES || y >= LCD_V_RES) return;
    if (x + w > LCD_H_RES) w = LCD_H_RES - x;
    if (y + h > LCD_V_RES) h = LCD_V_RES - y;
    if (w <= 0 || h <= 0) return;

    ssd1963_set_window(io, (uint16_t)x, (uint16_t)y, (uint16_t)(x + w - 1), (uint16_t)(y + h - 1));

    size_t px = (size_t)w * (size_t)h;
    static uint16_t buf[16*16]; // up to 16x16 block buffer
    // If requested block > 16x16, send in bands (not needed here with small scale).
    int bw = (w > 16) ? 16 : w;
    int bh = (h > 16) ? 16 : h;

    for (size_t i = 0; i < (size_t)bw * (size_t)bh; ++i) buf[i] = color565;

    if (w <= 16 && h <= 16) {
        ESP_ERROR_CHECK(io_tx_color(io, buf, px * sizeof(uint16_t)));
    } else {
        // Fallback (rare in our usage): send row by row
        for (int yy = 0; yy < h; ++yy) {
            ssd1963_set_window(io, (uint16_t)x, (uint16_t)(y + yy), (uint16_t)(x + w - 1), (uint16_t)(y + yy));
            for (int i = 0; i < w; ++i) buf[i] = color565;
            ESP_ERROR_CHECK(io_tx_color(io, buf, w * sizeof(uint16_t)));
        }
    }
}

// Draw one 5x7 glyph scaled by 'scale' (flipped horizontally fixed)
static void draw_glyph_5x7(esp_lcd_panel_io_handle_t io, int x, int y,
                           const uint8_t *glyph, int scale, uint16_t color565)
{
    const int bw = 5, bh = 7;
    for (int row = 0; row < bh; ++row) {
        uint8_t bits = glyph[row];
        for (int col = 0; col < bw; ++col) {
            // bit test stays the same...
            if (bits & (1 << col)) {
                // ...but we draw at the mirrored X position:
                int draw_col = (bw - 1 - col);
                fill_rect(io, x + draw_col * scale, y + row * scale, scale, scale, color565);
            }
        }
    }
}

// Outline pass: uses the fixed draw_glyph_5x7 under the hood
static void draw_glyph_outline_5x7(esp_lcd_panel_io_handle_t io, int x, int y,
                                   const uint8_t *glyph, int scale, uint16_t outline)
{
    static const int off[8][2] = { {-1,0},{1,0},{0,-1},{0,1},{-1,-1},{1,-1},{-1,1},{1,1} };
    for (int k = 0; k < 8; ++k) {
        int ox = x + off[k][0];
        int oy = y + off[k][1];
        draw_glyph_5x7(io, ox, oy, glyph, scale, outline);
    }
}


// Draw text centered on screen
static void draw_text_centered(esp_lcd_panel_io_handle_t io, const char *txt, int scale, uint16_t fg, uint16_t outline)
{
    int len = (int)strlen(txt);
    const int gw = 5, gh = 7, spacing = 1;
    int char_w = gw*scale + spacing*scale;
    int char_h = gh*scale;

    int text_w = len * char_w - spacing*scale; // no trailing spacing
    int text_h = char_h;
    int x0 = (LCD_H_RES - text_w) / 2;
    int y0 = (LCD_V_RES - text_h) / 2;

    for (int i = 0; i < len; ++i) {
        const uint8_t *g = glyph_for_char(txt[i]);
        int x = x0 + i * char_w;
        int y = y0;
        // Outline then foreground
        draw_glyph_outline_5x7(io, x, y, g, scale, outline);
        draw_glyph_5x7(io, x, y, g, scale, fg);
    }
}

void app_main(void)
{
    ESP_LOGI(TAG, "Boot");

    // Init PWM for backlight and keep it OFF during all init
    backlight_pwm_init();
    backlight_set_permille(0); // OFF

    // --- Create i80 bus (16-bit) ---
    esp_lcd_i80_bus_handle_t i80_bus = NULL;
    esp_lcd_i80_bus_config_t bus_cfg = {
        .clk_src = LCD_CLK_SRC_DEFAULT,
        .dc_gpio_num = PIN_LCD_DC,
        .wr_gpio_num = PIN_LCD_WR,
        .data_gpio_nums = {
            s_data_gpios[0],  s_data_gpios[1],  s_data_gpios[2],  s_data_gpios[3],
            s_data_gpios[4],  s_data_gpios[5],  s_data_gpios[6],  s_data_gpios[7],
            s_data_gpios[8],  s_data_gpios[9],  s_data_gpios[10], s_data_gpios[11],
            s_data_gpios[12], s_data_gpios[13], s_data_gpios[14], s_data_gpios[15],
        },
        .bus_width = 16,
        .max_transfer_bytes = 65536,  // big headroom; we still write per-line
    };
    ESP_ERROR_CHECK(esp_lcd_new_i80_bus(&bus_cfg, &i80_bus));

    // --- Panel IO over i80 ---
    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_panel_io_i80_config_t io_cfg = {
        .cs_gpio_num = PIN_LCD_CS,
        .pclk_hz = I80_WR_HZ,
        .trans_queue_depth = 10,
        .dc_levels = {
            .dc_idle_level  = 0,
            .dc_cmd_level   = 0,  // LOW = command
            .dc_data_level  = 1,  // HIGH = data
        },
        .lcd_cmd_bits = 8,       // SSD1963 command opcodes are 8-bit
        .lcd_param_bits = 8,
        .flags = {
            .swap_color_bytes = SWAP_COLOR_BYTES,
        },
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_i80(i80_bus, &io_cfg, &io));

    // --- SSD1963 driver config ---
    const esp_lcd_panel_ssd1963_config_t vcfg = {
        .lcd_width         = LCD_H_RES,
        .lcd_height        = LCD_V_RES,
        .mcu_bit_interface = 16,     // i80 16-bit
    };

    esp_lcd_panel_dev_config_t panel_cfg = {
        .reset_gpio_num = PIN_LCD_RST,
        .color_space    = ESP_LCD_COLOR_SPACE_RGB,
        .bits_per_pixel = 16,
        .vendor_config  = (void*)&vcfg,
    };

    // --- Create + init panel (while backlight is OFF) ---
    esp_lcd_panel_handle_t panel = NULL;
    ESP_ERROR_CHECK(esp_lcd_new_panel_ssd1963(io, &panel_cfg, &panel));
    ESP_ERROR_CHECK(esp_lcd_panel_reset(panel));
    ESP_ERROR_CHECK(esp_lcd_panel_init(panel));

    // Ensure the panel output is OFF before first clear to avoid flash
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel, false));

    // Force 16-bit pixel interface + address mode (RGB, no mirror)
    { uint8_t if16 = 0x03; ESP_ERROR_CHECK(io_tx_param(io, CMD_SET_PIX_IF,   &if16, 1)); } // 16-bit
    { uint8_t am   = 0x00; ESP_ERROR_CHECK(io_tx_param(io, CMD_SET_ADDR_MODE, &am,   1)); } // RGB

    // First clear to BLACK while backlight is OFF
    fill_screen_per_line(io, rgb565(0,0,0));

    // Now turn panel ON and fade-in backlight
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel, true));
    backlight_fade_in(/*target*/700, /*ms_total*/250);

    // --- Color cycle: RED → GREEN → BLUE → WHITE → BLACK ---
    const uint16_t colors[] = {
        rgb565(255, 0,   0),  // RED
        rgb565(0,   255, 0),  // GREEN
        rgb565(0,   0,   255),// BLUE
        rgb565(255, 255, 255),// WHITE
        rgb565(0,   0,   0)   // BLACK
    };
    const int n_colors = sizeof(colors)/sizeof(colors[0]);

    // Text settings
    const char *msg = "TEUBE B=====D";
    const int scale = 3;
    const uint16_t txt_fg = rgb565(255,255,255); // white text
    const uint16_t txt_outline = rgb565(0,0,0);  // black outline

    int idx = 0;
    while (1) {
        uint16_t c = colors[idx];
        const char* name =
            (idx==0) ? "RED" :
            (idx==1) ? "GREEN" :
            (idx==2) ? "BLUE" :
            (idx==3) ? "WHITE" : "BLACK";
        ESP_LOGI(TAG, "Fill %s + draw text", name);

        // Fill background
        fill_screen_per_line(io, c);
        // Draw centered "HELLO WORLD"
        draw_text_centered(io, msg, scale, txt_fg, txt_outline);

        vTaskDelay(pdMS_TO_TICKS(1000));
        idx = (idx + 1) % n_colors;
    }
}
