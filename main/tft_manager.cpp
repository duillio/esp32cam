#include "tft_manager.h"
#include "board_config.h"

#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <time.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "cJSON.h"

#if FEATURE_TFT_ENABLED
#include "tft_font5x7.h"
#include "frame_hub.h"
#include "camera_manager.h"
#include "system_monitor.h"
#include "wifi_manager.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "driver/spi_master.h"
#include "driver/gpio.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "jpeg_decoder.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#endif

namespace TftManager {

static const char *TAG = "tft_mgr";

const char *controller_to_string(Controller c) {
    return (c == Controller::ILI9341) ? "ILI9341" : "ST7789";
}

bool controller_from_string(const char *s, Controller &out) {
    if (!s) return false;
    if (strcasecmp(s, "ST7789") == 0)  { out = Controller::ST7789;  return true; }
    if (strcasecmp(s, "ILI9341") == 0) { out = Controller::ILI9341; return true; }
    return false;
}

const char *mode_to_string(DisplayMode m) {
    switch (m) {
        case DisplayMode::LIVE_CAMERA: return "live";
        case DisplayMode::LAST_PHOTO:  return "last_photo";
        case DisplayMode::SYSTEM_INFO: return "system_info";
        case DisplayMode::WIFI_INFO:   return "wifi_info";
        case DisplayMode::CLOCK:       return "clock";
        case DisplayMode::COLOR_BARS:  return "color_bars";
        case DisplayMode::BLACK:       return "black";
        case DisplayMode::IDENTITY:    return "identity";
        default:                       return "system_info";
    }
}

bool mode_from_string(const char *s, DisplayMode &out) {
    if (!s) return false;
    if (strcasecmp(s, "live") == 0)        { out = DisplayMode::LIVE_CAMERA; return true; }
    if (strcasecmp(s, "last_photo") == 0)  { out = DisplayMode::LAST_PHOTO;  return true; }
    if (strcasecmp(s, "system_info") == 0) { out = DisplayMode::SYSTEM_INFO; return true; }
    if (strcasecmp(s, "wifi_info") == 0)   { out = DisplayMode::WIFI_INFO;   return true; }
    if (strcasecmp(s, "clock") == 0)       { out = DisplayMode::CLOCK;       return true; }
    if (strcasecmp(s, "color_bars") == 0)  { out = DisplayMode::COLOR_BARS;  return true; }
    if (strcasecmp(s, "black") == 0)       { out = DisplayMode::BLACK;       return true; }
    if (strcasecmp(s, "identity") == 0)    { out = DisplayMode::IDENTITY;    return true; }
    return false;
}

#if !FEATURE_TFT_ENABLED
// ============================================================================
// Standard Profile Stub (microSD enabled, GPIO 40 owned by SDMMC)
// ============================================================================
esp_err_t init() {
    ESP_LOGI(TAG, "TFT disabled in Standard firmware profile (GPIO40 reserved for microSD)");
    return ESP_OK;
}
void show_boot_screen() {}
void start_saved_mode() {}
bool is_supported() { return false; }
bool is_initialized() { return false; }
bool is_streaming_camera() { return false; }
TftConfig get_config() {
    return {false, Controller::ST7789, DisplayMode::BLACK, 90, false, false, false, false, false, 15, 20, false};
}
TftMetrics get_metrics() {
    TftMetrics m = {};
    m.supported = false;
    m.dma_free_bytes = heap_caps_get_free_size(MALLOC_CAP_DMA);
    return m;
}
esp_err_t apply_config(const TftConfig &, bool) { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t set_enabled(bool, bool) { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t set_mode(DisplayMode, bool) { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t start_camera_stream() { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t stop_camera_stream() { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t clear_screen() { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t reset_display() { return ESP_ERR_NOT_SUPPORTED; }
std::string run_test_json(const char *) {
    return "{\"ok\":false,\"error\":\"TFT disabled in Standard firmware profile\"}";
}
esp_err_t factory_reset() { return ESP_OK; }

#else
// ============================================================================
// TFT Edition Full Implementation (ST7789 + ILI9341 over SPI2 + DMA)
// ============================================================================
static const char *NVS_NS = "tft_cfg";
static constexpr int DMA_STRIP_LINES = 40;
static constexpr size_t MAX_JPG_BUF  = 256 * 1024;
static constexpr size_t MAX_RGB_BUF  = 640 * 480 * 2; // Decoded RGB565 work buffer in PSRAM

static SemaphoreHandle_t s_mutex = nullptr;
static esp_lcd_panel_io_handle_t s_io = nullptr;
static esp_lcd_panel_handle_t s_panel = nullptr;
static bool s_bus_init = false;
static bool s_in_test_mode = false;
static bool s_boot_done = false;

static TftConfig s_cfg = {};
static TftConfig s_saved_cfg = {};
static TftMetrics s_metrics = {};

static uint16_t *s_fb = nullptr;           // 320x240 RGB565 framebuffer in PSRAM (big-endian bytes for SPI)
static uint16_t *s_dma_strip = nullptr;    // 320x40 DMA-capable transfer strip in internal RAM
static uint8_t  *s_jpg_buf = nullptr;      // Reusable JPEG receive buffer in PSRAM
static uint8_t  *s_dec_buf = nullptr;      // Reusable JPEG decode RGB565 buffer in PSRAM
static uint8_t  *s_tjpgd_work = nullptr;   // Reusable 3100-byte Tjpgd scratchpad

// Convert 24-bit RGB to byte-swapped big-endian RGB565 ready for SPI LCD transfer
static inline uint16_t rgb565_be(uint8_t r, uint8_t g, uint8_t b) {
    uint16_t c = ((uint16_t)(r & 0xF8) << 8) | ((uint16_t)(g & 0xFC) << 3) | (b >> 3);
    return (uint16_t)((c >> 8) | (c << 8));
}

static TftConfig default_config() {
    TftConfig c = {};
    c.enabled       = true;
    c.controller    = Controller::ILI9341; // 2.4" SPI TFT verified as ILI9341 (ST7789 selectable in Web UI)
    c.mode          = DisplayMode::SYSTEM_INFO;
    c.rotation      = 90;    // Landscape 320x240 default
    c.hmirror       = false;
    c.vflip         = false;
    c.invert_colors = false;
    c.bgr_order     = true;  // ILI9341 standard color order is BGR
    c.fill_screen   = false; // Proportional fit default
    c.target_fps    = 15;
    c.spi_freq_mhz  = 10;    // 10 MHz safe default for dual-breadboard jumpers (20/40 MHz selectable)
    c.auto_start    = true;
    return c;
}

static void load_from_nvs() {
    s_cfg = default_config();
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        size_t sz = sizeof(TftConfig);
        TftConfig tmp = {};
        if (nvs_get_blob(h, "cfg3", &tmp, &sz) == ESP_OK && sz == sizeof(TftConfig)) {
            if (tmp.spi_freq_mhz != 10 && tmp.spi_freq_mhz != 20 && tmp.spi_freq_mhz != 40) tmp.spi_freq_mhz = 20;
            if (tmp.target_fps < 5 || tmp.target_fps > 20) tmp.target_fps = 15;
            if (tmp.rotation != 0 && tmp.rotation != 90 && tmp.rotation != 180 && tmp.rotation != 270) tmp.rotation = 90;
            s_cfg = tmp;
        }
        nvs_close(h);
    }
    s_saved_cfg = s_cfg;
}

static void save_to_nvs_if_changed() {
    if (memcmp(&s_cfg, &s_saved_cfg, sizeof(TftConfig)) == 0) return;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        if (nvs_set_blob(h, "cfg3", &s_cfg, sizeof(TftConfig)) == ESP_OK && nvs_commit(h) == ESP_OK) {
            s_saved_cfg = s_cfg;
            ESP_LOGI(TAG, "TFT settings persisted to NVS");
        }
        nvs_close(h);
    }
}

static uint16_t cur_width() {
    return (s_cfg.rotation == 90 || s_cfg.rotation == 270) ? TFT_HEIGHT_NATIVE : TFT_WIDTH_NATIVE;
}

static uint16_t cur_height() {
    return (s_cfg.rotation == 90 || s_cfg.rotation == 270) ? TFT_WIDTH_NATIVE : TFT_HEIGHT_NATIVE;
}

// ============================================================================
// Low-level Panel Init (ST7789 via esp_lcd + ILI9341 native SPI IO)
// ============================================================================
static void ili9341_apply_madctl() {
    if (!s_io) return;
    // MADCTL bits: MY=0x80, MX=0x40, MV=0x20, BGR=0x08
    uint8_t mad = s_cfg.bgr_order ? 0x08 : 0x00;
    bool mx = s_cfg.hmirror;
    bool my = s_cfg.vflip;
    switch (s_cfg.rotation) {
        case 0:   mad |= (mx ? 0x00 : 0x40) | (my ? 0x80 : 0x00); break;
        case 90:  mad |= 0x20 | (mx ? 0x40 : 0x00) | (my ? 0x80 : 0x00); break;
        case 180: mad |= (mx ? 0x40 : 0x00) | (my ? 0x00 : 0x80); break;
        case 270: mad |= 0x20 | (mx ? 0x00 : 0x40) | (my ? 0x00 : 0x80); break;
        default:  mad |= 0x20; break;
    }
    esp_lcd_panel_io_tx_param(s_io, 0x36, &mad, 1);
    esp_lcd_panel_io_tx_param(s_io, s_cfg.invert_colors ? 0x21 : 0x20, nullptr, 0);
}

static esp_err_t init_ili9341_unlocked() {
    gpio_reset_pin(static_cast<gpio_num_t>(TFT_PIN_RST));
    gpio_config_t rst_cfg = {};
    rst_cfg.pin_bit_mask = (1ULL << TFT_PIN_RST);
    rst_cfg.mode = GPIO_MODE_OUTPUT;
    gpio_config(&rst_cfg);
    gpio_set_level(static_cast<gpio_num_t>(TFT_PIN_RST), 1);
    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(static_cast<gpio_num_t>(TFT_PIN_RST), 0);
    vTaskDelay(pdMS_TO_TICKS(25));
    gpio_set_level(static_cast<gpio_num_t>(TFT_PIN_RST), 1);
    vTaskDelay(pdMS_TO_TICKS(150));

    esp_lcd_panel_io_tx_param(s_io, 0x01, nullptr, 0); // SWRESET
    vTaskDelay(pdMS_TO_TICKS(150));

    // Full datasheet ILI9341 initialization sequence (power, VCOM, frame rate, gamma)
    struct InitCmd { uint8_t cmd; uint8_t data[15]; uint8_t len; };
    static const InitCmd kInitSeq[] = {
        {0xEF, {0x03, 0x80, 0x02}, 3},
        {0xCF, {0x00, 0xC1, 0x30}, 3},
        {0xED, {0x64, 0x03, 0x12, 0x81}, 4},
        {0xE8, {0x85, 0x00, 0x78}, 3},
        {0xCB, {0x39, 0x2C, 0x00, 0x34, 0x02}, 5},
        {0xF7, {0x20}, 1},
        {0xEA, {0x00, 0x00}, 2},
        {0xC0, {0x23}, 1},       // Power control VRH[5:0]
        {0xC1, {0x10}, 1},       // Power control SAP[2:0];BT[3:0]
        {0xC5, {0x3E, 0x28}, 2}, // VCM control
        {0xC7, {0x86}, 1},       // VCM control 2
        {0x3A, {0x55}, 1},       // Pixel Format: 16-bit RGB565
        {0xB1, {0x00, 0x18}, 2}, // Frame Rate Control (79 Hz)
        {0xB6, {0x08, 0x82, 0x27}, 3}, // Display Function Control
        {0xF2, {0x00}, 1},       // 3Gamma Function Disable
        {0x26, {0x01}, 1},       // Gamma curve selected
        {0xE0, {0x0F, 0x31, 0x2B, 0x0C, 0x0E, 0x08, 0x4E, 0xF1, 0x37, 0x07, 0x10, 0x03, 0x0E, 0x09, 0x00}, 15},
        {0xE1, {0x00, 0x0E, 0x14, 0x03, 0x11, 0x07, 0x31, 0xC1, 0x48, 0x08, 0x0F, 0x0C, 0x31, 0x36, 0x0F}, 15},
    };
    for (const auto &c : kInitSeq) {
        esp_lcd_panel_io_tx_param(s_io, c.cmd, c.data, c.len);
    }

    ili9341_apply_madctl();
    esp_lcd_panel_io_tx_param(s_io, 0x11, nullptr, 0); // SLPOUT
    vTaskDelay(pdMS_TO_TICKS(120));
    esp_lcd_panel_io_tx_param(s_io, 0x29, nullptr, 0); // DISPON
    vTaskDelay(pdMS_TO_TICKS(30));
    return ESP_OK;
}

static void apply_st7789_orientation_unlocked() {
    if (!s_panel) return;
    bool swap_xy = (s_cfg.rotation == 90 || s_cfg.rotation == 270);
    bool mx = false, my = false;
    switch (s_cfg.rotation) {
        case 0:   mx = false; my = false; break;
        case 90:  mx = true;  my = false; break;
        case 180: mx = true;  my = true;  break;
        case 270: mx = false; my = true;  break;
        default:  mx = true;  my = false; break;
    }
    if (s_cfg.hmirror) mx = !mx;
    if (s_cfg.vflip)   my = !my;

    esp_lcd_panel_swap_xy(s_panel, swap_xy);
    esp_lcd_panel_mirror(s_panel, mx, my);
    esp_lcd_panel_invert_color(s_panel, s_cfg.invert_colors);
}

static void deinit_hardware_unlocked() {
    if (s_panel) {
        esp_lcd_panel_del(s_panel);
        s_panel = nullptr;
    }
    if (s_io) {
        esp_lcd_panel_io_del(s_io);
        s_io = nullptr;
    }
    if (s_bus_init) {
        spi_bus_free(SPI2_HOST);
        s_bus_init = false;
    }
    s_metrics.initialized = false;
}

static esp_err_t init_hardware_unlocked() {
    deinit_hardware_unlocked();

    spi_bus_config_t buscfg = {};
    buscfg.sclk_io_num     = TFT_PIN_SCLK;
    buscfg.mosi_io_num     = TFT_PIN_MOSI;
    buscfg.miso_io_num     = TFT_PIN_MISO;
    buscfg.quadwp_io_num   = -1;
    buscfg.quadhd_io_num   = -1;
    buscfg.max_transfer_sz = TFT_HEIGHT_NATIVE * DMA_STRIP_LINES * sizeof(uint16_t) + 16;

    esp_err_t err = spi_bus_initialize(SPI2_HOST, &buscfg, SPI_DMA_CH_AUTO);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "SPI2 bus init failed: %s", esp_err_to_name(err));
        s_metrics.comm_errors++;
        return err;
    }
    s_bus_init = true;

    esp_lcd_panel_io_spi_config_t io_cfg = {};
    io_cfg.dc_gpio_num       = static_cast<gpio_num_t>(TFT_PIN_DC);
    io_cfg.cs_gpio_num       = static_cast<gpio_num_t>(TFT_PIN_CS);
    io_cfg.pclk_hz           = static_cast<uint32_t>(s_cfg.spi_freq_mhz) * 1000000U;
    io_cfg.lcd_cmd_bits      = 8;
    io_cfg.lcd_param_bits    = 8;
    io_cfg.spi_mode          = 0;
    io_cfg.trans_queue_depth = 1; // Synchronous per-strip DMA prevents s_dma_strip overwrite race

    err = esp_lcd_new_panel_io_spi(SPI2_HOST, &io_cfg, &s_io);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_lcd_new_panel_io_spi failed: %s", esp_err_to_name(err));
        deinit_hardware_unlocked();
        s_metrics.comm_errors++;
        return err;
    }

    if (s_cfg.controller == Controller::ST7789) {
        esp_lcd_panel_dev_config_t panel_cfg = {};
        panel_cfg.reset_gpio_num = static_cast<gpio_num_t>(TFT_PIN_RST);
        panel_cfg.rgb_ele_order  = s_cfg.bgr_order ? LCD_RGB_ELEMENT_ORDER_BGR : LCD_RGB_ELEMENT_ORDER_RGB;
        panel_cfg.bits_per_pixel = 16;

        err = esp_lcd_new_panel_st7789(s_io, &panel_cfg, &s_panel);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "esp_lcd_new_panel_st7789 failed: %s", esp_err_to_name(err));
            deinit_hardware_unlocked();
            s_metrics.comm_errors++;
            return err;
        }
        esp_lcd_panel_reset(s_panel);
        esp_lcd_panel_init(s_panel);
        apply_st7789_orientation_unlocked();
        esp_lcd_panel_disp_on_off(s_panel, true);
    } else {
        err = init_ili9341_unlocked();
        if (err != ESP_OK) {
            deinit_hardware_unlocked();
            s_metrics.comm_errors++;
            return err;
        }
    }

    s_metrics.initialized = true;
    s_metrics.width  = cur_width();
    s_metrics.height = cur_height();
    ESP_LOGI(TAG, "TFT driver initialized: %s | SPI=%u MHz | %ux%u | CS=%d RST=%d DC=%d MOSI=%d SCLK=%d (MISO=NC)",
             controller_to_string(s_cfg.controller), s_cfg.spi_freq_mhz,
             s_metrics.width, s_metrics.height,
             TFT_PIN_CS, TFT_PIN_RST, TFT_PIN_DC, TFT_PIN_MOSI, TFT_PIN_SCLK);
    return ESP_OK;
}

// ============================================================================
// Framebuffer Flush via SPI DMA Strips
// ============================================================================
static esp_err_t flush_framebuffer_unlocked() {
    if (!s_metrics.initialized || !s_fb || !s_dma_strip) return ESP_ERR_INVALID_STATE;

    const uint16_t w = cur_width();
    const uint16_t h = cur_height();
    int64_t t0 = esp_timer_get_time();
    esp_err_t err = ESP_OK;

    if (s_cfg.controller == Controller::ST7789 && s_panel) {
        for (uint16_t y = 0; y < h; y += DMA_STRIP_LINES) {
            uint16_t lines = (y + DMA_STRIP_LINES <= h) ? DMA_STRIP_LINES : (h - y);
            size_t bytes = static_cast<size_t>(w) * lines * sizeof(uint16_t);
            memcpy(s_dma_strip, s_fb + static_cast<size_t>(y) * w, bytes);
            err = esp_lcd_panel_draw_bitmap(s_panel, 0, y, w, y + lines, s_dma_strip);
            if (err != ESP_OK) break;
        }
    } else if (s_io) {
        // ILI9341: set explicit CASET/RASET + RAMWR (0x2C) per 40-line DMA strip for rock-solid sync
        uint8_t caset[4] = {0, 0, (uint8_t)((w - 1) >> 8), (uint8_t)((w - 1) & 0xFF)};
        for (uint16_t y = 0; y < h; y += DMA_STRIP_LINES) {
            uint16_t lines = (y + DMA_STRIP_LINES <= h) ? DMA_STRIP_LINES : (h - y);
            uint16_t y_end = y + lines - 1;
            uint8_t raset[4] = {(uint8_t)(y >> 8), (uint8_t)(y & 0xFF),
                                (uint8_t)(y_end >> 8), (uint8_t)(y_end & 0xFF)};
            size_t bytes = static_cast<size_t>(w) * lines * sizeof(uint16_t);
            memcpy(s_dma_strip, s_fb + static_cast<size_t>(y) * w, bytes);
            esp_lcd_panel_io_tx_param(s_io, 0x2A, caset, 4);
            esp_lcd_panel_io_tx_param(s_io, 0x2B, raset, 4);
            err = esp_lcd_panel_io_tx_color(s_io, 0x2C, s_dma_strip, bytes);
            if (err != ESP_OK) break;
        }
    }

    float spi_ms = static_cast<float>(esp_timer_get_time() - t0) / 1000.0f;
    s_metrics.spi_ms = spi_ms;
    if (err != ESP_OK) s_metrics.comm_errors++;
    return err;
}

// ============================================================================
// Lightweight 2D Graphics Primitives on PSRAM Framebuffer
// ============================================================================
static void fb_clear(uint16_t color) {
    if (!s_fb) return;
    size_t n = static_cast<size_t>(cur_width()) * cur_height();
    for (size_t i = 0; i < n; ++i) s_fb[i] = color;
}

static void fb_pixel(int x, int y, uint16_t color) {
    int w = cur_width(), h = cur_height();
    if (x < 0 || y < 0 || x >= w || y >= h) return;
    s_fb[y * w + x] = color;
}

static void fb_fill_rect(int x, int y, int rw, int rh, uint16_t color) {
    int w = cur_width(), h = cur_height();
    if (x < 0) { rw += x; x = 0; }
    if (y < 0) { rh += y; y = 0; }
    if (x + rw > w) rw = w - x;
    if (y + rh > h) rh = h - y;
    if (rw <= 0 || rh <= 0) return;
    for (int row = y; row < y + rh; ++row) {
        uint16_t *dst = s_fb + row * w + x;
        for (int col = 0; col < rw; ++col) dst[col] = color;
    }
}

static void fb_draw_rect(int x, int y, int rw, int rh, uint16_t color) {
    fb_fill_rect(x, y, rw, 1, color);
    fb_fill_rect(x, y + rh - 1, rw, 1, color);
    fb_fill_rect(x, y, 1, rh, color);
    fb_fill_rect(x + rw - 1, y, 1, rh, color);
}

static void fb_draw_circle(int cx, int cy, int r, uint16_t color) {
    int x = r, y = 0, err = 1 - x;
    while (x >= y) {
        fb_pixel(cx + x, cy + y, color); fb_pixel(cx + y, cy + x, color);
        fb_pixel(cx - y, cy + x, color); fb_pixel(cx - x, cy + y, color);
        fb_pixel(cx - x, cy - y, color); fb_pixel(cx - y, cy - x, color);
        fb_pixel(cx + y, cy - x, color); fb_pixel(cx + x, cy - y, color);
        y++;
        if (err < 0) err += 2 * y + 1;
        else { x--; err += 2 * (y - x + 1); }
    }
}

static void fb_draw_char(int x, int y, char c, uint16_t fg, int scale) {
    if (c < 0x20 || c > 0x7E) c = '?';
    const uint8_t *glyph = kFont5x7[c - 0x20];
    for (int col = 0; col < 5; ++col) {
        uint8_t bits = glyph[col];
        for (int row = 0; row < 7; ++row) {
            if (bits & (1 << row)) {
                fb_fill_rect(x + col * scale, y + row * scale, scale, scale, fg);
            }
        }
    }
}

static void fb_draw_text(int x, int y, const char *txt, uint16_t fg, int scale = 1) {
    if (!txt) return;
    int cx = x;
    while (*txt) {
        fb_draw_char(cx, y, *txt++, fg, scale);
        cx += 6 * scale;
    }
}

// ============================================================================
// JPEG Decode & Scale to TFT Framebuffer (RGB565)
// ============================================================================
static esp_err_t decode_and_blit_jpeg_unlocked(uint8_t *jpg, size_t jpg_len) {
    if (!jpg || jpg_len < 4 || !s_dec_buf || !s_fb) return ESP_ERR_INVALID_ARG;

    int64_t t0 = esp_timer_get_time();

    esp_jpeg_image_cfg_t info_cfg = {};
    info_cfg.indata = jpg;
    info_cfg.indata_size = jpg_len;
    esp_jpeg_image_output_t img_info = {};
    if (esp_jpeg_get_image_info(&info_cfg, &img_info) != ESP_OK || img_info.width == 0 || img_info.height == 0) {
        return ESP_FAIL;
    }

    // Select optimal Tjpgd hardware scale factor so decoded buffer is compact & fast
    esp_jpeg_image_scale_t scale = JPEG_IMAGE_SCALE_0;
    if (img_info.width > 1280)      scale = JPEG_IMAGE_SCALE_1_4;
    else if (img_info.width > 640)  scale = JPEG_IMAGE_SCALE_1_4;
    else if (img_info.width > 320)  scale = JPEG_IMAGE_SCALE_1_2;

    esp_jpeg_image_cfg_t dec_cfg = {};
    dec_cfg.indata      = jpg;
    dec_cfg.indata_size = jpg_len;
    dec_cfg.outbuf      = s_dec_buf;
    dec_cfg.outbuf_size = MAX_RGB_BUF;
    dec_cfg.out_format  = JPEG_IMAGE_FORMAT_RGB565;
    dec_cfg.out_scale   = scale;
    dec_cfg.flags.swap_color_bytes = 1; // Big-endian RGB565 ready for SPI DMA!
    dec_cfg.advanced.working_buffer      = s_tjpgd_work;
    dec_cfg.advanced.working_buffer_size = 3100;

    esp_jpeg_image_output_t out_img = {};
    esp_err_t err = esp_jpeg_decode(&dec_cfg, &out_img);
    s_metrics.decode_ms = static_cast<float>(esp_timer_get_time() - t0) / 1000.0f;
    if (err != ESP_OK || out_img.width == 0 || out_img.height == 0) {
        return ESP_FAIL;
    }

    const int dst_w = cur_width();
    const int dst_h = cur_height();
    const int src_w = out_img.width;
    const int src_h = out_img.height;
    const uint16_t *src = reinterpret_cast<const uint16_t *>(s_dec_buf);

    if (src_w == dst_w && src_h == dst_h) {
        // Fast path: 1:1 copy (e.g. QVGA 320x240 or VGA 1:2 -> 320x240)
        memcpy(s_fb, src, static_cast<size_t>(dst_w) * dst_h * sizeof(uint16_t));
    } else {
        // Proportional Fit (letterbox) or Fill (center-crop) nearest-neighbor scale
        float sx = static_cast<float>(src_w) / dst_w;
        float sy = static_cast<float>(src_h) / dst_h;
        float sc = s_cfg.fill_screen ? (sx < sy ? sx : sy) : (sx > sy ? sx : sy);

        int draw_w = static_cast<int>(src_w / sc);
        int draw_h = static_cast<int>(src_h / sc);
        int ox = (dst_w - draw_w) / 2;
        int oy = (dst_h - draw_h) / 2;

        if (!s_cfg.fill_screen) {
            fb_clear(0x0000);
        }

        int y0 = oy < 0 ? 0 : oy;
        int y1 = (oy + draw_h) > dst_h ? dst_h : (oy + draw_h);
        int x0 = ox < 0 ? 0 : ox;
        int x1 = (ox + draw_w) > dst_w ? dst_w : (ox + draw_w);

        for (int dy = y0; dy < y1; ++dy) {
            int sy_i = static_cast<int>((dy - oy) * sc);
            if (sy_i < 0) sy_i = 0;
            if (sy_i >= src_h) sy_i = src_h - 1;
            const uint16_t *srow = src + sy_i * src_w;
            uint16_t *drow = s_fb + dy * dst_w;
            for (int dx = x0; dx < x1; ++dx) {
                int sx_i = static_cast<int>((dx - ox) * sc);
                if (sx_i < 0) sx_i = 0;
                if (sx_i >= src_w) sx_i = src_w - 1;
                drow[dx] = srow[sx_i];
            }
        }
    }
    return ESP_OK;
}

// ============================================================================
// UI Screens (Boot, System Info, Wi-Fi Info, Clock, Color Bars, Identity)
// ============================================================================
static void draw_header_bar(const char *title) {
    uint16_t bg_hdr = rgb565_be(18, 28, 48);
    uint16_t accent = rgb565_be(59, 130, 246);
    uint16_t white  = rgb565_be(230, 237, 247);
    fb_fill_rect(0, 0, cur_width(), 28, bg_hdr);
    fb_fill_rect(0, 28, cur_width(), 2, accent);
    fb_draw_text(10, 7, title, white, 2);
}

static void render_color_bars_unlocked() {
    static const uint8_t bars[8][3] = {
        {255,255,255}, {255,255,0}, {0,255,255}, {0,255,0},
        {255,0,255},   {255,0,0},   {0,0,255},   {0,0,0}
    };
    int w = cur_width(), h = cur_height();
    int bw = w / 8;
    for (int i = 0; i < 8; ++i) {
        int x = i * bw;
        int rw = (i == 7) ? (w - x) : bw;
        fb_fill_rect(x, 0, rw, h, rgb565_be(bars[i][0], bars[i][1], bars[i][2]));
    }
}

static void render_system_info_unlocked() {
    auto sys  = SystemMonitor::get_metrics();
    auto cam  = CameraManager::get_stats();
    auto wifi = WifiManager::get_status();

    fb_clear(rgb565_be(11, 15, 23));
    draw_header_bar("ESP32CAM SYSTEM");

    uint16_t c_lbl = rgb565_be(139, 155, 180);
    uint16_t c_val = rgb565_be(230, 237, 247);
    uint16_t c_ok  = rgb565_be(52, 211, 153);

    char line[64];
    int y = 40;
    snprintf(line, sizeof(line), "FW: v%s (%s)", APP_VERSION, APP_VARIANT_ID);
    fb_draw_text(10, y, line, c_ok, 1); y += 16;

    snprintf(line, sizeof(line), "CPU: %s %luMHz  Temp: %.1fC", sys.chip_model, (unsigned long)sys.cpu_freq_mhz, sys.temperature_c);
    fb_draw_text(10, y, line, c_val, 1); y += 16;

    snprintf(line, sizeof(line), "RAM: %uKB / %uKB  DMA: %uKB",
             (unsigned)(sys.heap_free_bytes / 1024), (unsigned)(sys.heap_total_bytes / 1024),
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_DMA) / 1024));
    fb_draw_text(10, y, line, c_val, 1); y += 16;

    snprintf(line, sizeof(line), "PSRAM: %uKB / %uKB",
             (unsigned)(sys.psram_free_bytes / 1024), (unsigned)(sys.psram_total_bytes / 1024));
    fb_draw_text(10, y, line, c_val, 1); y += 16;

    snprintf(line, sizeof(line), "CAM: %s (%s)", cam.sensor_name, cam.initialized ? "OK" : "ERR");
    fb_draw_text(10, y, line, cam.initialized ? c_ok : rgb565_be(248, 113, 113), 1); y += 16;

    snprintf(line, sizeof(line), "TFT: %s %uMHz (%ux%u)",
             controller_to_string(s_cfg.controller), s_cfg.spi_freq_mhz, cur_width(), cur_height());
    fb_draw_text(10, y, line, c_val, 1); y += 16;

    snprintf(line, sizeof(line), "WiFi: %s (%ddBm)", wifi.sta_connected ? wifi.ip.c_str() : APP_AP_IP, wifi.rssi);
    fb_draw_text(10, y, line, c_val, 1); y += 16;

    snprintf(line, sizeof(line), "Uptime: %llus  WebFPS: %.1f", (unsigned long long)sys.uptime_sec, cam.fps_current);
    fb_draw_text(10, y, line, c_lbl, 1);
}

static void render_wifi_info_unlocked() {
    auto wifi = WifiManager::get_status();
    fb_clear(rgb565_be(11, 15, 23));
    draw_header_bar("ESP32CAM WI-FI");

    uint16_t c_val = rgb565_be(230, 237, 247);
    uint16_t c_ok  = rgb565_be(52, 211, 153);
    uint16_t c_acc = rgb565_be(147, 197, 253);

    char line[64];
    int y = 44;
    snprintf(line, sizeof(line), "Status: %s", wifi.sta_connected ? "CONECTADO" : "MODO AP");
    fb_draw_text(10, y, line, c_ok, 2); y += 26;

    snprintf(line, sizeof(line), "SSID: %s", wifi.sta_connected ? wifi.ssid.c_str() : APP_AP_SSID);
    fb_draw_text(10, y, line, c_val, 1); y += 18;

    snprintf(line, sizeof(line), "IP:   http://%s", wifi.sta_connected ? wifi.ip.c_str() : APP_AP_IP);
    fb_draw_text(10, y, line, c_acc, 1); y += 18;

    snprintf(line, sizeof(line), "mDNS: http://%s.local", wifi.hostname.c_str());
    fb_draw_text(10, y, line, c_acc, 1); y += 18;

    snprintf(line, sizeof(line), "MAC:  %s", wifi.mac.c_str());
    fb_draw_text(10, y, line, c_val, 1); y += 18;

    snprintf(line, sizeof(line), "RSSI: %d dBm", wifi.rssi);
    fb_draw_text(10, y, line, c_val, 1);
}

static void render_clock_unlocked() {
    fb_clear(rgb565_be(11, 15, 23));
    draw_header_bar("ESP32CAM CLOCK");

    time_t now = time(nullptr);
    struct tm t = {};
    localtime_r(&now, &t);

    char tbuf[16];
    char dbuf[32];
    if (t.tm_year >= (2024 - 1900)) {
        snprintf(tbuf, sizeof(tbuf), "%02d:%02d:%02d", t.tm_hour, t.tm_min, t.tm_sec);
        snprintf(dbuf, sizeof(dbuf), "%02d/%02d/%04d", t.tm_mday, t.tm_mon + 1, t.tm_year + 1900);
    } else {
        uint64_t up = SystemMonitor::get_metrics().uptime_sec;
        snprintf(tbuf, sizeof(tbuf), "%02llu:%02llu:%02llu",
                 (unsigned long long)((up / 3600) % 24),
                 (unsigned long long)((up / 60) % 60),
                 (unsigned long long)(up % 60));
        snprintf(dbuf, sizeof(dbuf), "Aguardando NTP...");
    }

    int tw = strlen(tbuf) * 18;
    int tx = (cur_width() - tw) / 2;
    if (tx < 4) tx = 4;
    fb_draw_text(tx, cur_height() / 2 - 18, tbuf, rgb565_be(59, 130, 246), 3);
    fb_draw_text(16, cur_height() / 2 + 24, dbuf, rgb565_be(148, 163, 184), 2);
}

static void render_identity_unlocked() {
    auto wifi = WifiManager::get_status();
    fb_clear(rgb565_be(11, 15, 23));
    fb_draw_rect(6, 6, cur_width() - 12, cur_height() - 12, rgb565_be(59, 130, 246));

    fb_draw_text(24, 34, "ESP32CAM", rgb565_be(59, 130, 246), 3);
    fb_draw_text(24, 68, "v" APP_VERSION " TFT Edition", rgb565_be(52, 211, 153), 2);
    fb_draw_text(24, 102, "ESP32-S3 N16R8 + OV5640 5MP", rgb565_be(230, 237, 247), 1);

    char url[64];
    snprintf(url, sizeof(url), "http://%s", wifi.sta_connected ? wifi.ip.c_str() : APP_AP_IP);
    fb_draw_text(24, 130, url, rgb565_be(147, 197, 253), 2);
    fb_draw_text(24, 162, "http://esp32cam.local", rgb565_be(148, 163, 184), 1);
}

// ============================================================================
// Dedicated TFT Render FreeRTOS Task (Core 0/1, independent of browser)
// ============================================================================
static void tft_render_task(void *) {
    ESP_LOGI(TAG, "TFT render task started");
    uint32_t last_seq = 0;
    int64_t last_render_us = esp_timer_get_time();
    int64_t last_ui_refresh_us = 0;
    DisplayMode last_rendered_mode = static_cast<DisplayMode>(255);

    while (true) {
        if (!s_boot_done || s_in_test_mode || !s_metrics.initialized) {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }

        TftConfig cfg = get_config();
        if (!cfg.enabled) {
            s_metrics.rendering = false;
            s_metrics.streaming_camera = false;
            FrameHub::tft_consumer_set_active(false);
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        }

        if (cfg.mode == DisplayMode::LIVE_CAMERA) {
            FrameHub::tft_consumer_set_active(true);
            s_metrics.streaming_camera = true;
            s_metrics.rendering = true;

            int64_t target_period_us = 1000000LL / (cfg.target_fps > 0 ? cfg.target_fps : 15);
            int64_t now_us = esp_timer_get_time();
            int64_t wait_us = target_period_us - (now_us - last_render_us);
            if (wait_us > 2000) {
                vTaskDelay(pdMS_TO_TICKS(static_cast<uint32_t>(wait_us / 1000)));
            }

            size_t jpg_len = 0;
            uint16_t fw = 0, fh = 0;
            int64_t fts = 0;
            uint32_t prev_seq = last_seq;

            if (FrameHub::wait_next_frame(last_seq, s_jpg_buf, MAX_JPG_BUF, jpg_len, fw, fh, fts, 120)) {
                if (prev_seq > 0 && last_seq > prev_seq + 1) {
                    s_metrics.frames_dropped += (last_seq - prev_seq - 1);
                }

                int64_t t_start = esp_timer_get_time();
                if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(200)) == pdTRUE) {
                    if (decode_and_blit_jpeg_unlocked(s_jpg_buf, jpg_len) == ESP_OK) {
                        flush_framebuffer_unlocked();
                        s_metrics.frames_rendered++;
                    }
                    xSemaphoreGive(s_mutex);
                }
                int64_t t_end = esp_timer_get_time();
                s_metrics.render_ms = static_cast<float>(t_end - t_start) / 1000.0f;

                int64_t dt_us = t_end - last_render_us;
                last_render_us = t_end;
                if (dt_us > 0) {
                    float fps = 1000000.0f / static_cast<float>(dt_us);
                    if (fps > 60.0f) fps = 60.0f;
                    s_metrics.fps_current = fps;
                    s_metrics.fps_avg = (s_metrics.fps_avg <= 0.1f) ? fps : (s_metrics.fps_avg * 0.85f + fps * 0.15f);
                    if (s_metrics.fps_min == 0.0f || fps < s_metrics.fps_min) s_metrics.fps_min = fps;
                    if (fps > s_metrics.fps_max) s_metrics.fps_max = fps;
                }
            } else {
                vTaskDelay(pdMS_TO_TICKS(15));
            }
            last_rendered_mode = DisplayMode::LIVE_CAMERA;
        } else {
            FrameHub::tft_consumer_set_active(false);
            s_metrics.streaming_camera = false;
            s_metrics.fps_current = 0.0f;

            int64_t now_us = esp_timer_get_time();
            bool need_redraw = (cfg.mode != last_rendered_mode) ||
                               ((cfg.mode == DisplayMode::SYSTEM_INFO ||
                                 cfg.mode == DisplayMode::WIFI_INFO) &&
                                (now_us - last_ui_refresh_us >= 3000000LL)) ||
                               (cfg.mode == DisplayMode::CLOCK &&
                                (now_us - last_ui_refresh_us >= 1000000LL));

            if (need_redraw) {
                if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(300)) == pdTRUE) {
                    s_metrics.rendering = true;
                    switch (cfg.mode) {
                        case DisplayMode::LAST_PHOTO: {
                            size_t plen = 0;
                            if (FrameHub::copy_last_photo(s_jpg_buf, MAX_JPG_BUF, plen)) {
                                decode_and_blit_jpeg_unlocked(s_jpg_buf, plen);
                            } else {
                                fb_clear(rgb565_be(11, 15, 23));
                                draw_header_bar("ULTIMA FOTO");
                                fb_draw_text(20, 100, "Nenhuma foto capturada ainda", rgb565_be(148, 163, 184), 1);
                            }
                            break;
                        }
                        case DisplayMode::SYSTEM_INFO: render_system_info_unlocked(); break;
                        case DisplayMode::WIFI_INFO:   render_wifi_info_unlocked();   break;
                        case DisplayMode::CLOCK:       render_clock_unlocked();       break;
                        case DisplayMode::COLOR_BARS:  render_color_bars_unlocked();  break;
                        case DisplayMode::BLACK:       fb_clear(0x0000);              break;
                        case DisplayMode::IDENTITY:    render_identity_unlocked();    break;
                        default: break;
                    }
                    flush_framebuffer_unlocked();
                    xSemaphoreGive(s_mutex);
                }
                last_rendered_mode = cfg.mode;
                last_ui_refresh_us = now_us;
            }
            vTaskDelay(pdMS_TO_TICKS(100));
        }
    }
}

// ============================================================================
// Public API
// ============================================================================
esp_err_t init() {
    if (!s_mutex) s_mutex = xSemaphoreCreateMutex();
    s_metrics.supported = true;
    load_from_nvs();

    s_fb = static_cast<uint16_t *>(heap_caps_malloc(TFT_HEIGHT_NATIVE * TFT_WIDTH_NATIVE * sizeof(uint16_t),
                                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    s_dma_strip = static_cast<uint16_t *>(heap_caps_malloc(TFT_HEIGHT_NATIVE * DMA_STRIP_LINES * sizeof(uint16_t),
                                                           MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
    s_jpg_buf = static_cast<uint8_t *>(heap_caps_malloc(MAX_JPG_BUF, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    s_dec_buf = static_cast<uint8_t *>(heap_caps_malloc(MAX_RGB_BUF, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    s_tjpgd_work = static_cast<uint8_t *>(heap_caps_malloc(3100, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));

    if (!s_fb || !s_dma_strip || !s_jpg_buf || !s_dec_buf || !s_tjpgd_work) {
        ESP_LOGE(TAG, "Failed to allocate TFT buffers (PSRAM/DMA)");
        return ESP_ERR_NO_MEM;
    }

    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(2000)) != pdTRUE) return ESP_ERR_TIMEOUT;
    esp_err_t err = init_hardware_unlocked();
    xSemaphoreGive(s_mutex);

    if (err == ESP_OK) {
        xTaskCreatePinnedToCore(tft_render_task, "tft_render", 6144, nullptr, 4, nullptr, 0);
    }
    return err;
}

void show_boot_screen() {
    if (!s_metrics.initialized || !s_mutex) return;
    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(500)) != pdTRUE) return;

    auto sys  = SystemMonitor::get_metrics();
    auto cam  = CameraManager::get_stats();
    auto wifi = WifiManager::get_status();

    fb_clear(rgb565_be(11, 15, 23));
    draw_header_bar("ESP32CAM v" APP_VERSION);

    uint16_t c_val = rgb565_be(230, 237, 247);
    uint16_t c_ok  = rgb565_be(52, 211, 153);
    uint16_t c_err = rgb565_be(248, 113, 113);

    char line[64];
    int y = 40;
    fb_draw_text(10, y, "Board: " APP_BOARD_NAME, c_val, 1); y += 16;

    snprintf(line, sizeof(line), "PSRAM: %u MB (%s)",
             (unsigned)(sys.psram_total_bytes / (1024 * 1024)),
             sys.psram_total_bytes > 0 ? "OK" : "ERR");
    fb_draw_text(10, y, line, sys.psram_total_bytes > 0 ? c_ok : c_err, 1); y += 16;

    snprintf(line, sizeof(line), "Camera: %s (%s)", cam.sensor_name, cam.initialized ? "OK" : "ERR");
    fb_draw_text(10, y, line, cam.initialized ? c_ok : c_err, 1); y += 16;

    snprintf(line, sizeof(line), "Wi-Fi: %s", wifi.sta_connected ? wifi.ssid.c_str() : APP_AP_SSID);
    fb_draw_text(10, y, line, c_val, 1); y += 16;

    snprintf(line, sizeof(line), "IP:    http://%s", wifi.sta_connected ? wifi.ip.c_str() : APP_AP_IP);
    fb_draw_text(10, y, line, rgb565_be(147, 197, 253), 1); y += 16;

    snprintf(line, sizeof(line), "TFT:   %s @ %uMHz (OK)",
             controller_to_string(s_cfg.controller), s_cfg.spi_freq_mhz);
    fb_draw_text(10, y, line, c_ok, 1);

    flush_framebuffer_unlocked();
    xSemaphoreGive(s_mutex);
}

void start_saved_mode() {
    s_boot_done = true;
}

bool is_supported() { return true; }
bool is_initialized() { return s_metrics.initialized; }
bool is_streaming_camera() { return s_metrics.streaming_camera; }

TftConfig get_config() {
    TftConfig c = s_cfg;
    if (s_mutex && xSemaphoreTake(s_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        c = s_cfg;
        xSemaphoreGive(s_mutex);
    }
    return c;
}

TftMetrics get_metrics() {
    TftMetrics m = s_metrics;
    m.dma_free_bytes = heap_caps_get_free_size(MALLOC_CAP_DMA);
    m.width  = cur_width();
    m.height = cur_height();
    return m;
}

esp_err_t apply_config(const TftConfig &cfg, bool persist) {
    if (!s_mutex || xSemaphoreTake(s_mutex, pdMS_TO_TICKS(1500)) != pdTRUE) return ESP_ERR_TIMEOUT;

    bool need_reinit = (cfg.controller != s_cfg.controller) ||
                       (cfg.spi_freq_mhz != s_cfg.spi_freq_mhz) ||
                       (cfg.bgr_order != s_cfg.bgr_order);
    s_cfg = cfg;
    if (s_cfg.spi_freq_mhz != 10 && s_cfg.spi_freq_mhz != 20 && s_cfg.spi_freq_mhz != 40) s_cfg.spi_freq_mhz = 20;
    if (s_cfg.target_fps < 5) s_cfg.target_fps = 5;
    if (s_cfg.target_fps > 20) s_cfg.target_fps = 20;
    if (s_cfg.rotation != 0 && s_cfg.rotation != 90 && s_cfg.rotation != 180 && s_cfg.rotation != 270) s_cfg.rotation = 90;

    esp_err_t err = ESP_OK;
    if (need_reinit || !s_metrics.initialized) {
        err = init_hardware_unlocked();
    } else {
        if (s_cfg.controller == Controller::ST7789) apply_st7789_orientation_unlocked();
        else ili9341_apply_madctl();
    }
    s_metrics.width  = cur_width();
    s_metrics.height = cur_height();

    if (persist) save_to_nvs_if_changed();
    xSemaphoreGive(s_mutex);
    return err;
}

esp_err_t set_enabled(bool enabled, bool persist) {
    TftConfig c = get_config();
    c.enabled = enabled;
    esp_err_t err = apply_config(c, persist);
    if (!enabled) clear_screen();
    return err;
}

esp_err_t set_mode(DisplayMode mode, bool persist) {
    TftConfig c = get_config();
    c.mode = mode;
    if (mode != DisplayMode::BLACK) c.enabled = true;
    return apply_config(c, persist);
}

esp_err_t start_camera_stream() {
    return set_mode(DisplayMode::LIVE_CAMERA, true);
}

esp_err_t stop_camera_stream() {
    TftConfig c = get_config();
    if (c.mode == DisplayMode::LIVE_CAMERA) {
        c.mode = DisplayMode::SYSTEM_INFO;
        return apply_config(c, true);
    }
    return ESP_OK;
}

esp_err_t clear_screen() {
    if (!s_mutex || !s_metrics.initialized) return ESP_ERR_INVALID_STATE;
    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(500)) != pdTRUE) return ESP_ERR_TIMEOUT;
    fb_clear(0x0000);
    esp_err_t err = flush_framebuffer_unlocked();
    xSemaphoreGive(s_mutex);
    return err;
}

esp_err_t reset_display() {
    if (!s_mutex || xSemaphoreTake(s_mutex, pdMS_TO_TICKS(1500)) != pdTRUE) return ESP_ERR_TIMEOUT;
    esp_err_t err = init_hardware_unlocked();
    xSemaphoreGive(s_mutex);
    if (err == ESP_OK) show_boot_screen();
    return err;
}

std::string run_test_json(const char *test_name) {
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "test", test_name ? test_name : "");
    cJSON_AddBoolToObject(root, "miso_connected", false);
    cJSON_AddStringToObject(root, "note",
        "MISO nao conectado: inicializacao SPI concluida; confirme visualmente o resultado na tela TFT.");

    if (!test_name || !s_metrics.initialized || !s_mutex) {
        cJSON_AddBoolToObject(root, "ok", false);
        cJSON_AddStringToObject(root, "error", "TFT nao inicializado ou teste invalido");
        char *raw = cJSON_PrintUnformatted(root);
        std::string out = raw ? raw : "{}";
        if (raw) cJSON_free(raw);
        cJSON_Delete(root);
        return out;
    }

    s_in_test_mode = true;
    vTaskDelay(pdMS_TO_TICKS(60));

    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(1500)) != pdTRUE) {
        s_in_test_mode = false;
        cJSON_AddBoolToObject(root, "ok", false);
        cJSON_AddStringToObject(root, "error", "Timeout ao obter mutex do TFT");
        char *raw = cJSON_PrintUnformatted(root);
        std::string out = raw ? raw : "{}";
        if (raw) cJSON_free(raw);
        cJSON_Delete(root);
        return out;
    }

    int w = cur_width(), h = cur_height();
    int64_t t0 = esp_timer_get_time();
    bool ok = true;
    std::string detail;

    if (strcasecmp(test_name, "red") == 0) {
        fb_clear(rgb565_be(255, 0, 0)); flush_framebuffer_unlocked();
        detail = "Tela vermelha solida enviada";
    } else if (strcasecmp(test_name, "green") == 0) {
        fb_clear(rgb565_be(0, 255, 0)); flush_framebuffer_unlocked();
        detail = "Tela verde solida enviada";
    } else if (strcasecmp(test_name, "blue") == 0) {
        fb_clear(rgb565_be(0, 0, 255)); flush_framebuffer_unlocked();
        detail = "Tela azul solida enviada";
    } else if (strcasecmp(test_name, "white") == 0) {
        fb_clear(rgb565_be(255, 255, 255)); flush_framebuffer_unlocked();
        detail = "Tela branca solida enviada";
    } else if (strcasecmp(test_name, "black") == 0) {
        fb_clear(0x0000); flush_framebuffer_unlocked();
        detail = "Tela preta (pixels limpos)";
    } else if (strcasecmp(test_name, "color_bars") == 0) {
        render_color_bars_unlocked(); flush_framebuffer_unlocked();
        detail = "8 barras de cores SMPTE enviadas";
    } else if (strcasecmp(test_name, "gradient") == 0) {
        for (int y = 0; y < h; ++y) {
            uint8_t g = (uint8_t)((y * 255) / (h - 1));
            for (int x = 0; x < w; ++x) {
                uint8_t r = (uint8_t)((x * 255) / (w - 1));
                uint8_t b = (uint8_t)(255 - r);
                s_fb[y * w + x] = rgb565_be(r, g, b);
            }
        }
        flush_framebuffer_unlocked();
        detail = "Gradiente RGB completo enviado";
    } else if (strcasecmp(test_name, "text") == 0) {
        fb_clear(rgb565_be(11, 15, 23));
        draw_header_bar("TESTE DE TEXTO");
        fb_draw_text(10, 44, "Fonte 1x: ESP32CAM v1.1.0", rgb565_be(230, 237, 247), 1);
        fb_draw_text(10, 68, "Fonte 2x: OV5640", rgb565_be(52, 211, 153), 2);
        fb_draw_text(10, 102, "3x: OK!", rgb565_be(59, 130, 246), 3);
        flush_framebuffer_unlocked();
        detail = "Teste de fontes 1x/2x/3x enviado";
    } else if (strcasecmp(test_name, "shapes") == 0) {
        fb_clear(rgb565_be(11, 15, 23));
        fb_draw_rect(8, 8, w - 16, h - 16, rgb565_be(255, 255, 255));
        fb_fill_rect(24, 30, 70, 50, rgb565_be(239, 68, 68));
        fb_fill_rect(110, 30, 70, 50, rgb565_be(16, 185, 129));
        fb_fill_rect(196, 30, 70, 50, rgb565_be(59, 130, 246));
        fb_draw_circle(w / 2, h / 2 + 30, 45, rgb565_be(245, 158, 11));
        fb_draw_circle(w / 2, h / 2 + 30, 25, rgb565_be(168, 85, 247));
        flush_framebuffer_unlocked();
        detail = "Formas geometricas (retangulos e circulos) enviadas";
    } else if (strcasecmp(test_name, "orientation") == 0) {
        fb_clear(rgb565_be(11, 15, 23));
        fb_draw_rect(2, 2, w - 4, h - 4, rgb565_be(52, 211, 153));
        fb_draw_text(10, 10, "TOP-LEFT", rgb565_be(255, 255, 0), 2);
        char dim[32];
        snprintf(dim, sizeof(dim), "ROT %u deg (%dx%d)", s_cfg.rotation, w, h);
        fb_draw_text(10, h / 2 - 8, dim, rgb565_be(230, 237, 247), 2);
        fb_draw_text(w - 110, h - 22, "BOT-RIGHT", rgb565_be(59, 130, 246), 1);
        flush_framebuffer_unlocked();
        detail = dim;
    } else if (strcasecmp(test_name, "camera_render") == 0) {
        camera_fb_t *fb = CameraManager::capture_frame();
        if (fb) {
            ok = (decode_and_blit_jpeg_unlocked(fb->buf, fb->len) == ESP_OK);
            CameraManager::return_fb(fb);
            if (ok) flush_framebuffer_unlocked();
            char buf[96];
            snprintf(buf, sizeof(buf), "Decode=%.1fms SPI=%.1fms", s_metrics.decode_ms, s_metrics.spi_ms);
            detail = buf;
        } else {
            ok = false;
            detail = "Falha ao capturar frame da OV5640";
        }
    } else if (strcasecmp(test_name, "spi_benchmark") == 0) {
        const int frames = 20;
        int64_t b0 = esp_timer_get_time();
        for (int i = 0; i < frames; ++i) {
            fb_clear((i & 1) ? rgb565_be(20, 40, 80) : rgb565_be(80, 20, 40));
            flush_framebuffer_unlocked();
        }
        float elapsed_s = static_cast<float>(esp_timer_get_time() - b0) / 1000000.0f;
        float fps = frames / (elapsed_s > 0.001f ? elapsed_s : 0.001f);
        float mbps = (static_cast<float>(frames) * w * h * 2.0f * 8.0f) / (elapsed_s * 1000000.0f);
        cJSON_AddNumberToObject(root, "spi_fps", fps);
        cJSON_AddNumberToObject(root, "spi_mbps", mbps);
        char buf[96];
        snprintf(buf, sizeof(buf), "%d frames SPI DMA em %.2fs -> %.1f FPS (%.2f Mbps @ %u MHz)",
                 frames, elapsed_s, fps, mbps, s_cfg.spi_freq_mhz);
        detail = buf;
    } else if (strcasecmp(test_name, "fps_benchmark") == 0) {
        const int frames = 15;
        int ok_cnt = 0;
        int64_t b0 = esp_timer_get_time();
        for (int i = 0; i < frames; ++i) {
            camera_fb_t *fb = CameraManager::capture_frame();
            if (!fb) continue;
            bool dec_ok = (decode_and_blit_jpeg_unlocked(fb->buf, fb->len) == ESP_OK);
            CameraManager::return_fb(fb);
            if (dec_ok) {
                flush_framebuffer_unlocked();
                ok_cnt++;
            }
        }
        float elapsed_s = static_cast<float>(esp_timer_get_time() - b0) / 1000000.0f;
        float fps = ok_cnt / (elapsed_s > 0.001f ? elapsed_s : 0.001f);
        cJSON_AddNumberToObject(root, "camera_tft_fps", fps);
        char buf[96];
        snprintf(buf, sizeof(buf), "%d/%d frames OV5640->JPEG->TFT em %.2fs -> %.1f FPS",
                 ok_cnt, frames, elapsed_s, fps);
        detail = buf;
    } else {
        ok = false;
        detail = "Teste desconhecido";
    }

    float total_ms = static_cast<float>(esp_timer_get_time() - t0) / 1000.0f;
    xSemaphoreGive(s_mutex);
    s_in_test_mode = false;

    ESP_LOGI(TAG, "[TFT TEST] %s -> %s (%.1f ms): %s", test_name, ok ? "OK" : "FAIL", total_ms, detail.c_str());

    cJSON_AddBoolToObject(root, "ok", ok);
    cJSON_AddNumberToObject(root, "elapsed_ms", total_ms);
    cJSON_AddNumberToObject(root, "decode_ms", s_metrics.decode_ms);
    cJSON_AddNumberToObject(root, "spi_ms", s_metrics.spi_ms);
    cJSON_AddStringToObject(root, "detail", detail.c_str());

    char *raw = cJSON_PrintUnformatted(root);
    std::string out = raw ? raw : "{}";
    if (raw) cJSON_free(raw);
    cJSON_Delete(root);
    return out;
}

esp_err_t factory_reset() {
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        nvs_erase_all(h);
        nvs_commit(h);
        nvs_close(h);
    }
    s_cfg = default_config();
    s_saved_cfg = s_cfg;
    return err;
}
#endif // FEATURE_TFT_ENABLED

} // namespace TftManager
