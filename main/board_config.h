#pragma once

// ============================================================================
// ESP32CAM — Hardware Pinout & Board Configuration
// Target: ESP32-S3-WROOM N16R8 (16 MB Flash, 8 MB Octal PSRAM) + OV5640 (5 MP)
//
// IMPORTANT:
// - Do NOT use AI-Thinker ESP32-CAM GPIO mapping.
// - GPIOs 35, 36, 37 are RESERVED for Octal SPI PSRAM and MUST NOT be used.
// - GPIOs 19, 20 are RESERVED for native USB-C D- / D+.
// ============================================================================

#include <stdint.h>

// Application identity
#define APP_NAME                "ESP32CAM"
#define APP_VERSION             "1.0.4"
#define APP_REPO_URL            "https://github.com/duillio/esp32cam"
#define APP_BOARD_NAME          "ESP32-S3-WROOM N16R8"
#define APP_DEFAULT_HOSTNAME    "esp32cam"
#define APP_AP_SSID             "ESP32CAM-SETUP"
#define APP_AP_IP               "192.168.4.1"

// ----------------------------------------------------------------------------
// Camera DVP 8-bit Interface (OV5640)
// ----------------------------------------------------------------------------
#define CAM_PIN_SIOD            4    // SCCB / I2C SDA
#define CAM_PIN_SIOC            5    // SCCB / I2C SCL
#define CAM_PIN_VSYNC           6
#define CAM_PIN_HREF            7
#define CAM_PIN_XCLK            15
#define CAM_PIN_PCLK            13

#define CAM_PIN_Y2              11   // D0
#define CAM_PIN_Y3              9    // D1
#define CAM_PIN_Y4              8    // D2
#define CAM_PIN_Y5              10   // D3
#define CAM_PIN_Y6              12   // D4
#define CAM_PIN_Y7              18   // D5
#define CAM_PIN_Y8              17   // D6
#define CAM_PIN_Y9              16   // D7

#define CAM_PIN_PWDN            (-1) // Not connected on board schematic
#define CAM_PIN_RESET           (-1) // Not connected on board schematic

#define CAM_DEFAULT_XCLK_HZ     20000000 // 20 MHz default (adjustable for diagnostics)
#define CAM_MIN_XCLK_HZ         10000000
#define CAM_MAX_XCLK_HZ         24000000

// ----------------------------------------------------------------------------
// microSD Slot (SDMMC 1-bit mode)
// ----------------------------------------------------------------------------
#define SD_PIN_DATA0            40
#define SD_PIN_CLK              39
#define SD_PIN_CMD              38
#define SD_MOUNT_POINT          "/sdcard"
#define SD_PHOTOS_DIR           "/sdcard/photos"

// ----------------------------------------------------------------------------
// Onboard WS2812 RGB Status LED
// ----------------------------------------------------------------------------
#define LED_RGB_GPIO            48
#define LED_RGB_COUNT           1

// ----------------------------------------------------------------------------
// Reserved GPIOs (documentation & compile-time safety guards)
// ----------------------------------------------------------------------------
#define USB_DM_GPIO             19
#define USB_DP_GPIO             20
#define PSRAM_RESERVED_GPIO_35  35
#define PSRAM_RESERVED_GPIO_36  36
#define PSRAM_RESERVED_GPIO_37  37

// Compile-time guards to prevent accidental PSRAM/USB pin conflicts
#define IS_PSRAM_RESERVED_PIN(p) ((p) == 35 || (p) == 36 || (p) == 37)
#define IS_USB_RESERVED_PIN(p)   ((p) == 19 || (p) == 20)

static_assert(!IS_PSRAM_RESERVED_PIN(CAM_PIN_SIOD) &&
              !IS_PSRAM_RESERVED_PIN(CAM_PIN_SIOC) &&
              !IS_PSRAM_RESERVED_PIN(CAM_PIN_VSYNC) &&
              !IS_PSRAM_RESERVED_PIN(CAM_PIN_HREF) &&
              !IS_PSRAM_RESERVED_PIN(CAM_PIN_XCLK) &&
              !IS_PSRAM_RESERVED_PIN(CAM_PIN_PCLK) &&
              !IS_PSRAM_RESERVED_PIN(CAM_PIN_Y2) &&
              !IS_PSRAM_RESERVED_PIN(CAM_PIN_Y3) &&
              !IS_PSRAM_RESERVED_PIN(CAM_PIN_Y4) &&
              !IS_PSRAM_RESERVED_PIN(CAM_PIN_Y5) &&
              !IS_PSRAM_RESERVED_PIN(CAM_PIN_Y6) &&
              !IS_PSRAM_RESERVED_PIN(CAM_PIN_Y7) &&
              !IS_PSRAM_RESERVED_PIN(CAM_PIN_Y8) &&
              !IS_PSRAM_RESERVED_PIN(CAM_PIN_Y9) &&
              !IS_PSRAM_RESERVED_PIN(SD_PIN_DATA0) &&
              !IS_PSRAM_RESERVED_PIN(SD_PIN_CLK) &&
              !IS_PSRAM_RESERVED_PIN(SD_PIN_CMD) &&
              !IS_PSRAM_RESERVED_PIN(LED_RGB_GPIO),
              "Pin conflict with Octal PSRAM reserved GPIOs 35/36/37!");

static_assert(!IS_USB_RESERVED_PIN(LED_RGB_GPIO) &&
              !IS_USB_RESERVED_PIN(SD_PIN_DATA0) &&
              !IS_USB_RESERVED_PIN(SD_PIN_CLK) &&
              !IS_USB_RESERVED_PIN(SD_PIN_CMD),
              "Pin conflict with USB D-/D+ GPIOs 19/20!");

// ----------------------------------------------------------------------------
// Server & Streaming Limits
// ----------------------------------------------------------------------------
#define HTTP_SERVER_PORT        80
#define MAX_STREAM_CLIENTS      2
#define DEFAULT_NTP_SERVER      "pool.ntp.org"
#define DEFAULT_TIMEZONE        "BRT3" // America/Sao_Paulo (UTC-3)
