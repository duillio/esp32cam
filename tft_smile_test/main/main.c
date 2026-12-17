/**
 * ESP32CAM — TFT Smile Test v1.0.0
 *
 * Independent, ultra-lightweight diagnostic firmware to validate physical
 * operation of the 2.4" SPI TFT display (ST7789, 240x320 -> 320x240 landscape)
 * connected to an ESP32-S3-WROOM N16R8.
 *
 * Strictly initializes ONLY the SPI bus + ST7789 esp_lcd driver and renders
 * a single static frame (black background, ~150x150 yellow smiling emoji,
 * and centered white compile-time date "17/12/2026").
 */

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/spi_master.h"
#include "esp_chip_info.h"
#include "esp_err.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_log.h"
#include "esp_psram.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

// ============================================================================
// Firmware Metadata & Fixed Compile-Time Date
// ============================================================================
#define FW_NAME             "TFT Smile Test"
#define FW_VERSION          "v1.0.0"
#define DISPLAY_DATE_STR    "17/12/2026"

// ============================================================================
// Mandatory Hardware Pinout (ESP32-S3-WROOM N16R8 -> 2.4" SPI TFT ST7789)
// ============================================================================
#define TFT_SPI_HOST        SPI2_HOST
#define TFT_PIN_CS          47
#define TFT_PIN_RST         40
#define TFT_PIN_DC          21
#define TFT_PIN_MOSI        41
#define TFT_PIN_SCLK        42
#define TFT_PIN_MISO        (-1)    // Not connected (unidirectional SPI write)

#define TFT_SPI_FREQ_HZ     (20 * 1000 * 1000) // 20 MHz initial SPI clock

#define TFT_NATIVE_W        240
#define TFT_NATIVE_H        320
#define TFT_WIDTH           320     // Landscape width
#define TFT_HEIGHT          240     // Landscape height
#define TFT_DMA_STRIP_LINES 40

static const char *TAG = "tft_smile";

// ============================================================================
// Color Helper (24-bit RGB -> Big-Endian RGB565 for SPI ST7789)
// ============================================================================
static inline uint16_t rgb565_be(uint8_t r, uint8_t g, uint8_t b)
{
    uint16_t c = ((uint16_t)(r & 0xF8) << 8) | ((uint16_t)(g & 0xFC) << 3) | (b >> 3);
    return (uint16_t)((c >> 8) | (c << 8));
}

// ============================================================================
// Minimal Built-in 5x7 Bitmap Font (Digits '0'-'9' and '/')
// 5 column bytes per glyph, LSB = top pixel
// ============================================================================
static const uint8_t *get_glyph_5x7(char ch)
{
    static const uint8_t kSlash[5] = {0x20, 0x10, 0x08, 0x04, 0x02}; // '/'
    static const uint8_t kDigits[10][5] = {
        {0x3E, 0x51, 0x49, 0x45, 0x3E}, // '0'
        {0x00, 0x42, 0x7F, 0x40, 0x00}, // '1'
        {0x42, 0x61, 0x51, 0x49, 0x46}, // '2'
        {0x21, 0x41, 0x45, 0x4B, 0x31}, // '3'
        {0x18, 0x14, 0x12, 0x7F, 0x10}, // '4'
        {0x27, 0x45, 0x45, 0x45, 0x39}, // '5'
        {0x3C, 0x4A, 0x49, 0x49, 0x30}, // '6'
        {0x01, 0x71, 0x09, 0x05, 0x03}, // '7'
        {0x36, 0x49, 0x49, 0x49, 0x36}, // '8'
        {0x06, 0x49, 0x49, 0x29, 0x1E}, // '9'
    };

    if (ch >= '0' && ch <= '9') {
        return kDigits[ch - '0'];
    }
    if (ch == '/') {
        return kSlash;
    }
    return NULL;
}

// ============================================================================
// 2D Drawing Primitives on 320x240 RGB565 Framebuffer
// ============================================================================
static void fb_fill_rect(uint16_t *fb, int x, int y, int w, int h, uint16_t color)
{
    for (int dy = 0; dy < h; ++dy) {
        int py = y + dy;
        if ((unsigned)py >= TFT_HEIGHT) continue;
        uint16_t *row = &fb[py * TFT_WIDTH];
        for (int dx = 0; dx < w; ++dx) {
            int px = x + dx;
            if ((unsigned)px < TFT_WIDTH) {
                row[px] = color;
            }
        }
    }
}

static void fb_fill_circle(uint16_t *fb, int cx, int cy, int r, uint16_t color)
{
    int r2 = r * r;
    for (int dy = -r; dy <= r; ++dy) {
        int py = cy + dy;
        if ((unsigned)py >= TFT_HEIGHT) continue;
        int dy2 = dy * dy;
        uint16_t *row = &fb[py * TFT_WIDTH];
        for (int dx = -r; dx <= r; ++dx) {
            if (dx * dx + dy2 <= r2) {
                int px = cx + dx;
                if ((unsigned)px < TFT_WIDTH) {
                    row[px] = color;
                }
            }
        }
    }
}

static void fb_fill_ellipse(uint16_t *fb, int cx, int cy, int rx, int ry, uint16_t color)
{
    float inv_rx2 = 1.0f / (float)(rx * rx);
    float inv_ry2 = 1.0f / (float)(ry * ry);
    for (int dy = -ry; dy <= ry; ++dy) {
        int py = cy + dy;
        if ((unsigned)py >= TFT_HEIGHT) continue;
        float ny = (float)(dy * dy) * inv_ry2;
        uint16_t *row = &fb[py * TFT_WIDTH];
        for (int dx = -rx; dx <= rx; ++dx) {
            float nx = (float)(dx * dx) * inv_rx2;
            if (nx + ny <= 1.0f) {
                int px = cx + dx;
                if ((unsigned)px < TFT_WIDTH) {
                    row[px] = color;
                }
            }
        }
    }
}

static void fb_draw_smile_arc(uint16_t *fb, int cx, int cy, float radius,
                              float thickness, float start_deg, float end_deg,
                              uint16_t color)
{
    const float half_t = thickness * 0.5f;
    const float r_inner = radius - half_t;
    const float r_outer = radius + half_t;
    const float r_inner2 = r_inner * r_inner;
    const float r_outer2 = r_outer * r_outer;
    const float deg_to_rad = 3.14159265f / 180.0f;
    const float start_rad = start_deg * deg_to_rad;
    const float end_rad = end_deg * deg_to_rad;

    int bound = (int)ceilf(r_outer) + 1;
    for (int dy = 0; dy <= bound; ++dy) {
        int py = cy + dy;
        if ((unsigned)py >= TFT_HEIGHT) continue;
        uint16_t *row = &fb[py * TFT_WIDTH];
        for (int dx = -bound; dx <= bound; ++dx) {
            float d2 = (float)(dx * dx + dy * dy);
            if (d2 >= r_inner2 && d2 <= r_outer2) {
                float angle = atan2f((float)dy, (float)dx);
                if (angle >= start_rad && angle <= end_rad) {
                    int px = cx + dx;
                    if ((unsigned)px < TFT_WIDTH) {
                        row[px] = color;
                    }
                }
            }
        }
    }

    int cap_r = (int)lroundf(half_t);
    int x1 = cx + (int)lroundf(radius * cosf(start_rad));
    int y1 = cy + (int)lroundf(radius * sinf(start_rad));
    int x2 = cx + (int)lroundf(radius * cosf(end_rad));
    int y2 = cy + (int)lroundf(radius * sinf(end_rad));
    fb_fill_circle(fb, x1, y1, cap_r, color);
    fb_fill_circle(fb, x2, y2, cap_r, color);
}

static void fb_draw_text_centered(uint16_t *fb, int y, const char *text,
                                  int scale, uint16_t color)
{
    size_t len = strlen(text);
    if (len == 0) return;

    int char_w = 5 * scale;
    int gap = scale;
    int total_w = (int)len * (char_w + gap) - gap;
    int x = (TFT_WIDTH - total_w) / 2;

    for (size_t i = 0; i < len; ++i) {
        const uint8_t *glyph = get_glyph_5x7(text[i]);
        if (glyph) {
            for (int col = 0; col < 5; ++col) {
                uint8_t bits = glyph[col];
                for (int row = 0; row < 7; ++row) {
                    if (bits & (1U << row)) {
                        fb_fill_rect(fb, x + col * scale, y + row * scale,
                                     scale, scale, color);
                    }
                }
            }
        }
        x += char_w + gap;
    }
}

// ============================================================================
// Scene Rendering (Emoji + Date)
// ============================================================================
static void render_emoji(uint16_t *fb)
{
    const uint16_t c_yellow = rgb565_be(255, 224, 0);
    const uint16_t c_black  = rgb565_be(0, 0, 0);

    const int cx = TFT_WIDTH / 2; // 160
    const int cy = 92;            // ~150x150 px centered above date
    const int radius = 75;

    fb_fill_circle(fb, cx, cy, radius, c_yellow);
    fb_fill_ellipse(fb, cx - 26, cy - 18, 9, 13, c_black);
    fb_fill_ellipse(fb, cx + 26, cy - 18, 9, 13, c_black);
    fb_draw_smile_arc(fb, cx, cy + 4, 44.0f, 9.0f, 25.0f, 155.0f, c_black);
}

static void render_date(uint16_t *fb)
{
    const uint16_t c_white = rgb565_be(255, 255, 255);
    fb_draw_text_centered(fb, 186, DISPLAY_DATE_STR, 4, c_white);
}

// ============================================================================
// Main Entry Point
// ============================================================================
void app_main(void)
{
    ESP_LOGI(TAG, "============================================================");
    ESP_LOGI(TAG, "ESP32CAM - %s %s", FW_NAME, FW_VERSION);
    ESP_LOGI(TAG, "Firmware independente de diagnostico do display TFT ST7789");
    ESP_LOGI(TAG, "============================================================");

    // 1. ESP32-S3 Hardware Identification
    esp_chip_info_t chip_info;
    esp_chip_info(&chip_info);
    uint32_t flash_size = 0;
    esp_flash_get_size(NULL, &flash_size);
    size_t psram_size = esp_psram_is_initialized() ? esp_psram_get_size() : 0;

    ESP_LOGI(TAG, "[1/8] Chip: ESP32-S3 (cores=%d, rev=v%d.%d) | Flash=%lu MB | PSRAM=%u MB",
             chip_info.cores,
             chip_info.revision / 100, chip_info.revision % 100,
             (unsigned long)(flash_size / (1024 * 1024)),
             (unsigned)(psram_size / (1024 * 1024)));
    ESP_LOGI(TAG, "[2/8] Firmware: %s %s (compilacao fixa: %s)", FW_NAME, FW_VERSION, DISPLAY_DATE_STR);
    ESP_LOGI(TAG, "[3/8] GPIOs TFT: CS=%d, RESET=%d, DC=%d, MOSI=%d, SCK=%d, MISO=NAO CONECTADO, LED=3V3",
             TFT_PIN_CS, TFT_PIN_RST, TFT_PIN_DC, TFT_PIN_MOSI, TFT_PIN_SCLK);

    // 2. Initialize SPI2 Bus
    ESP_LOGI(TAG, "[4/8] Inicializando barramento SPI2 (DMA auto)...");
    spi_bus_config_t buscfg = {
        .sclk_io_num = TFT_PIN_SCLK,
        .mosi_io_num = TFT_PIN_MOSI,
        .miso_io_num = TFT_PIN_MISO,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = TFT_WIDTH * TFT_DMA_STRIP_LINES * sizeof(uint16_t) + 16,
    };
    esp_err_t err = spi_bus_initialize(TFT_SPI_HOST, &buscfg, SPI_DMA_CH_AUTO);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Falha ao inicializar barramento SPI2: %s", esp_err_to_name(err));
        return;
    }
    ESP_LOGI(TAG, "      Barramento SPI2 inicializado com sucesso.");

    // 3. Initialize esp_lcd SPI IO + ST7789 Panel Driver
    ESP_LOGI(TAG, "[5/8] Inicializando driver esp_lcd ST7789 (SPI=%u MHz, nativa=%dx%d, horizontal=%dx%d)...",
             (unsigned)(TFT_SPI_FREQ_HZ / 1000000U),
             TFT_NATIVE_W, TFT_NATIVE_H, TFT_WIDTH, TFT_HEIGHT);

    esp_lcd_panel_io_handle_t io_handle = NULL;
    esp_lcd_panel_io_spi_config_t io_cfg = {
        .dc_gpio_num = TFT_PIN_DC,
        .cs_gpio_num = TFT_PIN_CS,
        .pclk_hz = TFT_SPI_FREQ_HZ,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .spi_mode = 0,
        .trans_queue_depth = 1,
    };
    err = esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)TFT_SPI_HOST, &io_cfg, &io_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Falha em esp_lcd_new_panel_io_spi: %s", esp_err_to_name(err));
        return;
    }

    vTaskDelay(pdMS_TO_TICKS(150));

    esp_lcd_panel_handle_t panel_handle = NULL;
    esp_lcd_panel_dev_config_t panel_cfg = {
        .reset_gpio_num = TFT_PIN_RST,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
    };
    err = esp_lcd_new_panel_st7789(io_handle, &panel_cfg, &panel_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Falha em esp_lcd_new_panel_st7789: %s", esp_err_to_name(err));
        return;
    }

    ESP_ERROR_CHECK(esp_lcd_panel_reset(panel_handle));
    vTaskDelay(pdMS_TO_TICKS(150));
    ESP_ERROR_CHECK(esp_lcd_panel_init(panel_handle));
    vTaskDelay(pdMS_TO_TICKS(120));

    ESP_ERROR_CHECK(esp_lcd_panel_swap_xy(panel_handle, true));
    ESP_ERROR_CHECK(esp_lcd_panel_mirror(panel_handle, true, false));
    ESP_ERROR_CHECK(esp_lcd_panel_invert_color(panel_handle, false));
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel_handle, true));
    vTaskDelay(pdMS_TO_TICKS(50));
    ESP_LOGI(TAG, "      Driver ST7789 configurado (320x240 horizontal, %u MHz).",
             (unsigned)(TFT_SPI_FREQ_HZ / 1000000U));

    // 4. Allocate Framebuffer & DMA Strip Buffer
    const size_t fb_bytes = (size_t)TFT_WIDTH * TFT_HEIGHT * sizeof(uint16_t);
    uint16_t *fb = (uint16_t *)heap_caps_calloc(1, fb_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!fb) {
        fb = (uint16_t *)heap_caps_calloc(1, fb_bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    const size_t strip_bytes = (size_t)TFT_WIDTH * TFT_DMA_STRIP_LINES * sizeof(uint16_t);
    uint16_t *dma_strip = (uint16_t *)heap_caps_malloc(strip_bytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);

    if (!fb || !dma_strip) {
        ESP_LOGE(TAG, "Falha ao alocar buffers de video (fb=%p, dma_strip=%p)", fb, dma_strip);
        free(fb);
        free(dma_strip);
        return;
    }

    // 5. Render Emoji & Date
    ESP_LOGI(TAG, "[6/8] Renderizando fundo preto e emoji sorridente amarelo (~150x150 px)...");
    render_emoji(fb);

    ESP_LOGI(TAG, "[7/8] Renderizando data fixa branca centralizada: %s...", DISPLAY_DATE_STR);
    render_date(fb);

    // 6. Single-pass Flush to ST7789 via SPI DMA Strips
    for (int y = 0; y < TFT_HEIGHT; y += TFT_DMA_STRIP_LINES) {
        int lines = (y + TFT_DMA_STRIP_LINES <= TFT_HEIGHT) ? TFT_DMA_STRIP_LINES : (TFT_HEIGHT - y);
        size_t chunk_bytes = (size_t)TFT_WIDTH * (size_t)lines * sizeof(uint16_t);
        memcpy(dma_strip, &fb[y * TFT_WIDTH], chunk_bytes);
        err = esp_lcd_panel_draw_bitmap(panel_handle, 0, y, TFT_WIDTH, y + lines, dma_strip);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Erro ao enviar faixa y=%d..%d via SPI: %s", y, y + lines, esp_err_to_name(err));
            break;
        }
    }

    free(dma_strip);
    free(fb);

    ESP_LOGI(TAG, "[8/8] Inicializacao finalizada. Quadro estatico enviado ao display.");
    ESP_LOGW(TAG, "AVISO: O pino SDO/MISO nao esta conectado; nao e possivel confirmar");
    ESP_LOGW(TAG, "       automaticamente o funcionamento fisico do display via software.");
    ESP_LOGW(TAG, "       Verifique visualmente se o emoji amarelo e a data %s aparecem.", DISPLAY_DATE_STR);

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(60000));
    }
}
