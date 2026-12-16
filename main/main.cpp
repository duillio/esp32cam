#include "board_config.h"
#include "log_manager.h"
#include "led_manager.h"
#include "security_manager.h"
#include "camera_manager.h"
#include "frame_hub.h"
#include "tft_manager.h"
#include "storage_manager.h"
#include "wifi_manager.h"
#include "system_monitor.h"
#include "ota_manager.h"
#include "web_server.h"

#include <stdio.h>
#include "esp_log.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "esp32cam";

static void print_boot_summary() {
    auto sys  = SystemMonitor::get_metrics();
    auto cam  = CameraManager::get_stats();
    auto sd   = StorageManager::get_info();
    auto wifi = WifiManager::get_status();

    ESP_LOGI(TAG, "============================================================");
    ESP_LOGI(TAG, "  %s Firmware v%s (%s)", APP_NAME, APP_VERSION, APP_BOARD_NAME);
    ESP_LOGI(TAG, "============================================================");
    ESP_LOGI(TAG, "  Chip        : %s (%d cores, rev %d) @ %lu MHz",
             sys.chip_model, sys.chip_cores, sys.chip_revision, (unsigned long)sys.cpu_freq_mhz);
    ESP_LOGI(TAG, "  Flash       : %lu MB (Partition: %s)",
             (unsigned long)(sys.flash_size_bytes / (1024 * 1024)),
             OtaManager::get_running_partition().c_str());
    ESP_LOGI(TAG, "  PSRAM       : %u MB (Free: %u KB)",
             (unsigned)(sys.psram_total_bytes / (1024 * 1024)),
             (unsigned)(sys.psram_free_bytes / 1024));
    ESP_LOGI(TAG, "  Internal RAM: Free %u KB / %u KB",
             (unsigned)(sys.heap_free_bytes / 1024),
             (unsigned)(sys.heap_total_bytes / 1024));
    ESP_LOGI(TAG, "  Camera Pins : SDA=%d SCL=%d VSYNC=%d HREF=%d XCLK=%d PCLK=%d",
             CAM_PIN_SIOD, CAM_PIN_SIOC, CAM_PIN_VSYNC, CAM_PIN_HREF, CAM_PIN_XCLK, CAM_PIN_PCLK);
    ESP_LOGI(TAG, "  Camera Data : Y2=%d Y3=%d Y4=%d Y5=%d Y6=%d Y7=%d Y8=%d Y9=%d",
             CAM_PIN_Y2, CAM_PIN_Y3, CAM_PIN_Y4, CAM_PIN_Y5,
             CAM_PIN_Y6, CAM_PIN_Y7, CAM_PIN_Y8, CAM_PIN_Y9);
    ESP_LOGI(TAG, "  Camera      : %s | Sensor: %s (PID=0x%04X)",
             cam.initialized ? "OK" : "FAILED", cam.sensor_name, cam.sensor_pid);
    ESP_LOGI(TAG, "  microSD     : %s (CLK=%d CMD=%d D0=%d)",
             sd.mounted ? "MOUNTED" : (FEATURE_SDMMC_ENABLED ? "NOT PRESENT" : "DISABLED (TFT PROFILE)"),
             SD_PIN_CLK, SD_PIN_CMD, SD_PIN_DATA0);
    ESP_LOGI(TAG, "  TFT Display : %s (CS=%d RST=%d DC=%d MOSI=%d SCLK=%d)",
             TftManager::is_initialized() ? "READY" : (FEATURE_TFT_ENABLED ? "FAILED" : "DISABLED (STANDARD)"),
             TFT_PIN_CS, TFT_PIN_RST, TFT_PIN_DC, TFT_PIN_MOSI, TFT_PIN_SCLK);
    ESP_LOGI(TAG, "  LED WS2812  : GPIO %d", LED_RGB_GPIO);
    ESP_LOGI(TAG, "  Wi-Fi STA   : %s | SSID: %s | IP: %s",
             wifi.sta_connected ? "CONNECTED" : "DISCONNECTED",
             wifi.ssid.empty() ? "(none)" : wifi.ssid.c_str(),
             wifi.ip.empty() ? "-" : wifi.ip.c_str());
    ESP_LOGI(TAG, "  Wi-Fi AP    : %s | SSID: %s | IP: %s",
             wifi.ap_active ? "ACTIVE" : "INACTIVE", APP_AP_SSID, APP_AP_IP);
    ESP_LOGI(TAG, "  Hostname    : %s (http://%s.local)", wifi.hostname.c_str(), wifi.hostname.c_str());
    ESP_LOGI(TAG, "  Web UI      : %s",
             wifi.sta_connected ? (std::string("http://") + wifi.ip).c_str()
                                : ("http://" APP_AP_IP));
    ESP_LOGI(TAG, "  HTTP Server : %s (port %d)", WebServer::is_running() ? "RUNNING" : "STOPPED", HTTP_SERVER_PORT);
    ESP_LOGI(TAG, "============================================================");
}

extern "C" void app_main(void) {
    // 1. Initialize NVS
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    // 2. Ring-buffer log capture & system telemetry
    LogManager::init();
    SystemMonitor::init();

    // 3. Status LED (WS2812 on GPIO 48)
    LedManager::init();

    // 4. Security manager (per-device initial password, salted SHA-256, sessions, CSRF)
    SecurityManager::init();

    // 5. OV5640 Camera initialization (PSRAM + JPEG + 20 MHz XCLK)
    CameraManager::init();

    // 5b. Central FrameHub (single capture shared between Web MJPEG & TFT)
    FrameHub::init();

    // 5c. TFT SPI Display (Profile TFT only; GPIO40 exclusive with microSD)
    TftManager::init();
    TftManager::show_boot_screen();

    // 6. microSD 1-bit SDMMC storage (Profile Standard only)
    StorageManager::init();

    // 7. Wi-Fi (STA or ESP32CAM-SETUP Captive Portal AP + mDNS + SNTP)
    WifiManager::init();

    // 8. HTTP Server (embedded gzipped UI + Port 81 MJPEG /stream + REST API)
    WebServer::start();

    // 9. Confirm OTA boot health (cancel automatic rollback if running new OTA image)
    OtaManager::mark_boot_valid();

    // 10. Update TFT boot screen with IP & transition to saved display mode
    TftManager::show_boot_screen();
    vTaskDelay(pdMS_TO_TICKS(1800));
    TftManager::start_saved_mode();

    // 11. Print structured boot report over Serial (115200 bps)
    print_boot_summary();
}
