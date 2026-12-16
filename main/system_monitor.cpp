#include "system_monitor.h"
#include "board_config.h"

#include <stdio.h>
#include "esp_log.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_psram.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_idf_version.h"
#include "esp_clk_tree.h"
#include "driver/temperature_sensor.h"

namespace SystemMonitor {

static const char *TAG = "sys_mon";
static temperature_sensor_handle_t s_temp_sensor = nullptr;
static bool s_temp_ok = false;

void init() {
    temperature_sensor_config_t cfg = TEMPERATURE_SENSOR_CONFIG_DEFAULT(10, 80);
    if (temperature_sensor_install(&cfg, &s_temp_sensor) == ESP_OK &&
        temperature_sensor_enable(s_temp_sensor) == ESP_OK) {
        s_temp_ok = true;
        ESP_LOGI(TAG, "Internal ESP32-S3 temperature sensor enabled");
    } else {
        s_temp_ok = false;
        ESP_LOGW(TAG, "Internal temperature sensor unavailable");
    }
}

SystemMetrics get_metrics() {
    SystemMetrics m = {};
    esp_chip_info_t chip = {};
    esp_chip_info(&chip);

    switch (chip.model) {
        case CHIP_ESP32S3: snprintf(m.chip_model, sizeof(m.chip_model), "ESP32-S3"); break;
        case CHIP_ESP32:   snprintf(m.chip_model, sizeof(m.chip_model), "ESP32"); break;
        case CHIP_ESP32S2: snprintf(m.chip_model, sizeof(m.chip_model), "ESP32-S2"); break;
        case CHIP_ESP32C3: snprintf(m.chip_model, sizeof(m.chip_model), "ESP32-C3"); break;
        default:           snprintf(m.chip_model, sizeof(m.chip_model), "ESP32-Unknown"); break;
    }
    m.chip_cores = chip.cores;
    m.chip_revision = chip.revision;

    uint32_t cpu_hz = 240000000;
    esp_clk_tree_src_get_freq_hz(SOC_MOD_CLK_CPU, ESP_CLK_TREE_SRC_FREQ_PRECISION_APPROX, &cpu_hz);
    m.cpu_freq_mhz = cpu_hz / 1000000;

    uint32_t flash_sz = 0;
    if (esp_flash_get_size(nullptr, &flash_sz) == ESP_OK) {
        m.flash_size_bytes = flash_sz;
    }

    m.heap_total_bytes    = heap_caps_get_total_size(MALLOC_CAP_INTERNAL);
    m.heap_free_bytes     = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    m.heap_min_free_bytes = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);

    if (esp_psram_is_initialized()) {
        m.psram_total_bytes    = esp_psram_get_size();
        m.psram_free_bytes     = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
        m.psram_min_free_bytes = heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM);
    }

    m.temp_supported = s_temp_ok;
    if (s_temp_ok && s_temp_sensor) {
        float t = 0.0f;
        if (temperature_sensor_get_celsius(s_temp_sensor, &t) == ESP_OK) {
            m.temperature_c = t;
        }
    }

    m.uptime_sec  = static_cast<uint64_t>(esp_timer_get_time() / 1000000ULL);
    m.fw_version  = APP_VERSION;
    m.idf_version = esp_get_idf_version();
    return m;
}

} // namespace SystemMonitor
