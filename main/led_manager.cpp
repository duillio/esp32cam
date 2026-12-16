#include "led_manager.h"
#include "board_config.h"

#include "esp_log.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "led_strip.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

namespace LedManager {

static const char *TAG = "led_mgr";
static const char *NVS_NS = "led_cfg";

static led_strip_handle_t s_strip = nullptr;
static SemaphoreHandle_t s_mutex = nullptr;
static State s_state = {true, Status::CAMERA_INIT, 0, 0, 0, 25};
static Status s_auto_status = Status::CAMERA_INIT;

static void apply_rgb(uint8_t r, uint8_t g, uint8_t b, uint8_t brightness_pct) {
    if (!s_strip) return;
    if (brightness_pct > 100) brightness_pct = 100;
    uint8_t sr = (uint8_t)((uint16_t)r * brightness_pct / 100);
    uint8_t sg = (uint8_t)((uint16_t)g * brightness_pct / 100);
    uint8_t sb = (uint8_t)((uint16_t)b * brightness_pct / 100);
    led_strip_set_pixel(s_strip, 0, sr, sg, sb);
    led_strip_refresh(s_strip);
}

static void led_task(void *) {
    bool blink_on = true;
    while (true) {
        State st;
        if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
            st = s_state;
            xSemaphoreGive(s_mutex);
        } else {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }

        if (!st.enabled || st.status == Status::OFF) {
            apply_rgb(0, 0, 0, 0);
            vTaskDelay(pdMS_TO_TICKS(300));
            continue;
        }

        uint8_t r = 0, g = 0, b = 0;
        uint32_t delay_ms = 500;

        switch (st.status) {
            case Status::WIFI_SETUP:
                // Blue blinking
                if (blink_on) { r = 0; g = 80; b = 255; }
                delay_ms = 400;
                break;
            case Status::CAMERA_INIT:
                // Yellow blinking
                if (blink_on) { r = 255; g = 180; b = 0; }
                delay_ms = 300;
                break;
            case Status::OPERATIONAL:
                // Green solid
                r = 0; g = 220; b = 60;
                delay_ms = 500;
                break;
            case Status::STREAMING:
                // Purple solid
                r = 160; g = 32; b = 255;
                delay_ms = 500;
                break;
            case Status::ERROR:
                // Red fast blink
                if (blink_on) { r = 255; g = 0; b = 0; }
                delay_ms = 200;
                break;
            case Status::OTA_UPDATE:
                // White solid
                r = 255; g = 255; b = 255;
                delay_ms = 400;
                break;
            case Status::MANUAL:
                r = st.r; g = st.g; b = st.b;
                delay_ms = 400;
                break;
            default:
                break;
        }

        apply_rgb(r, g, b, st.brightness);
        blink_on = !blink_on;
        vTaskDelay(pdMS_TO_TICKS(delay_ms));
    }
}

esp_err_t init() {
    s_mutex = xSemaphoreCreateMutex();

    // Load persisted enabled flag
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        uint8_t en = 1;
        uint8_t br = 25;
        if (nvs_get_u8(h, "enabled", &en) == ESP_OK) s_state.enabled = (en != 0);
        if (nvs_get_u8(h, "bright", &br) == ESP_OK && br <= 100) s_state.brightness = br;
        nvs_close(h);
    }

    led_strip_config_t strip_cfg = {};
    strip_cfg.strip_gpio_num = LED_RGB_GPIO;
    strip_cfg.max_leds = LED_RGB_COUNT;
    strip_cfg.led_model = LED_MODEL_WS2812;
    strip_cfg.color_component_format = LED_STRIP_COLOR_COMPONENT_FMT_GRB;
    strip_cfg.flags.invert_out = false;

    led_strip_rmt_config_t rmt_cfg = {};
    rmt_cfg.clk_src = RMT_CLK_SRC_DEFAULT;
    rmt_cfg.resolution_hz = 10 * 1000 * 1000; // 10 MHz
    rmt_cfg.flags.with_dma = false;

    esp_err_t err = led_strip_new_rmt_device(&strip_cfg, &rmt_cfg, &s_strip);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to initialize WS2812 LED on GPIO %d: %s", LED_RGB_GPIO, esp_err_to_name(err));
        return err;
    }

    led_strip_clear(s_strip);
    xTaskCreatePinnedToCore(led_task, "led_task", 3072, nullptr, 2, nullptr, 0);
    ESP_LOGI(TAG, "WS2812 RGB LED initialized on GPIO %d (enabled=%s)", LED_RGB_GPIO, s_state.enabled ? "true" : "false");
    return ESP_OK;
}

void set_status(Status status) {
    if (!s_mutex) return;
    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
        s_auto_status = status;
        if (s_state.status != Status::MANUAL || status == Status::OTA_UPDATE || status == Status::ERROR) {
            s_state.status = status;
        }
        xSemaphoreGive(s_mutex);
    }
}

void set_enabled(bool enabled, bool persist) {
    if (!s_mutex) return;
    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
        s_state.enabled = enabled;
        xSemaphoreGive(s_mutex);
    }
    if (persist) {
        nvs_handle_t h;
        if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
            nvs_set_u8(h, "enabled", enabled ? 1 : 0);
            nvs_commit(h);
            nvs_close(h);
        }
    }
}

void set_manual_color(uint8_t r, uint8_t g, uint8_t b, uint8_t brightness) {
    if (!s_mutex) return;
    if (brightness > 100) brightness = 100;
    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
        s_state.status = Status::MANUAL;
        s_state.r = r;
        s_state.g = g;
        s_state.b = b;
        s_state.brightness = brightness;
        xSemaphoreGive(s_mutex);
    }
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "bright", brightness);
        nvs_commit(h);
        nvs_close(h);
    }
}

void clear_manual() {
    if (!s_mutex) return;
    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
        s_state.status = s_auto_status;
        xSemaphoreGive(s_mutex);
    }
}

State get_state() {
    State st = s_state;
    if (s_mutex && xSemaphoreTake(s_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
        st = s_state;
        xSemaphoreGive(s_mutex);
    }
    return st;
}

const char *status_to_string(Status status) {
    switch (status) {
        case Status::OFF:         return "off";
        case Status::WIFI_SETUP:  return "wifi_setup";
        case Status::CAMERA_INIT: return "camera_init";
        case Status::OPERATIONAL: return "operational";
        case Status::STREAMING:   return "streaming";
        case Status::ERROR:       return "error";
        case Status::OTA_UPDATE:  return "ota_update";
        case Status::MANUAL:      return "manual";
        default:                  return "unknown";
    }
}

} // namespace LedManager
