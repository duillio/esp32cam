#pragma once

#include <stdint.h>
#include <stddef.h>
#include <string>
#include "esp_err.h"

namespace TftManager {

enum class Controller : uint8_t {
    ST7789  = 0,
    ILI9341 = 1,
};

enum class DisplayMode : uint8_t {
    LIVE_CAMERA = 0,
    LAST_PHOTO  = 1,
    SYSTEM_INFO = 2,
    WIFI_INFO   = 3,
    CLOCK       = 4,
    COLOR_BARS  = 5,
    BLACK       = 6,
    IDENTITY    = 7,
};

struct TftConfig {
    bool enabled;
    Controller controller;
    DisplayMode mode;
    uint16_t rotation;     // 0, 90, 180, 270 (default 90 = landscape 320x240)
    bool hmirror;
    bool vflip;
    bool invert_colors;
    bool bgr_order;        // false = RGB, true = BGR
    bool fill_screen;      // false = proportional fit, true = fill/crop
    uint8_t target_fps;    // 5, 10, 15, 20
    uint8_t spi_freq_mhz;  // 10, 20, 40
    bool auto_start;
};

struct TftMetrics {
    bool supported;        // true in TFT profile, false in Standard profile
    bool initialized;
    bool rendering;
    bool streaming_camera;
    uint16_t width;
    uint16_t height;
    float fps_current;
    float fps_avg;
    float fps_min;
    float fps_max;
    float decode_ms;
    float spi_ms;
    float render_ms;
    uint64_t frames_rendered;
    uint64_t frames_dropped;
    uint32_t comm_errors;
    size_t dma_free_bytes;
};

esp_err_t init();
void show_boot_screen();
void start_saved_mode();

bool is_supported();
bool is_initialized();
bool is_streaming_camera();

TftConfig get_config();
TftMetrics get_metrics();

esp_err_t apply_config(const TftConfig &cfg, bool persist = true);
esp_err_t set_enabled(bool enabled, bool persist = true);
esp_err_t set_mode(DisplayMode mode, bool persist = true);
esp_err_t start_camera_stream();
esp_err_t stop_camera_stream();
esp_err_t clear_screen();
esp_err_t reset_display();

// Runs a named diagnostic test (red, green, blue, white, black, color_bars, gradient,
// text, shapes, orientation, camera_render, fps_benchmark, spi_benchmark)
// Returns a JSON string with results.
std::string run_test_json(const char *test_name);

const char *controller_to_string(Controller c);
bool controller_from_string(const char *s, Controller &out);
const char *mode_to_string(DisplayMode m);
bool mode_from_string(const char *s, DisplayMode &out);

esp_err_t factory_reset();

} // namespace TftManager
