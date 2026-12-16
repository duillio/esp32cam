#pragma once

#include <stdint.h>
#include "esp_err.h"

namespace LedManager {

enum class Status {
    OFF,
    WIFI_SETUP,     // Blue blinking
    CAMERA_INIT,    // Yellow blinking
    OPERATIONAL,    // Green solid
    STREAMING,      // Purple solid
    ERROR,          // Red blinking
    OTA_UPDATE,     // White solid
    MANUAL          // Custom RGB color
};

struct State {
    bool enabled;
    Status status;
    uint8_t r;
    uint8_t g;
    uint8_t b;
    uint8_t brightness; // 0..100
};

esp_err_t init();
void set_status(Status status);
void set_enabled(bool enabled, bool persist = true);
void set_manual_color(uint8_t r, uint8_t g, uint8_t b, uint8_t brightness = 30);
void clear_manual();
State get_state();
const char *status_to_string(Status status);

} // namespace LedManager
