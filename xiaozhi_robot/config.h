#ifndef _BOARD_CONFIG_H_
#define _BOARD_CONFIG_H_

#include <driver/gpio.h>

// ============================================================================
// ESP32CAM — XiaoZhi AI Robot v1.0.0 (Hardware-Validated Pinout)
// Target: ESP32-S3-WROOM N16R8 (16 MB Flash + 8 MB Octal PSRAM)
//   - Display : 2.4" SPI TFT ST7789 (320x240 landscape, 20 MHz)
//   - Mic     : INMP441 I2S MEMS (GPIO 39, shared BCLK=1, WS=2)
//   - Speaker : MAX98357A I2S 3W (GPIO 38, shared BCLK=1, LRC=2)
//   - Camera  : OV5640 5MP DVP
//   - Note    : GPIO 14 intentionally unused
// ============================================================================

// Full-Duplex I2S0 requires matching input & output sample rates (16 kHz)
#define AUDIO_INPUT_SAMPLE_RATE  16000
#define AUDIO_OUTPUT_SAMPLE_RATE 16000

// Full-Duplex I2S0 (shared BCLK + WS between INMP441 and MAX98357A)
#define AUDIO_I2S_GPIO_BCLK      GPIO_NUM_1
#define AUDIO_I2S_GPIO_WS        GPIO_NUM_2
#define AUDIO_I2S_GPIO_DOUT      GPIO_NUM_38  // MAX98357A DIN
#define AUDIO_I2S_GPIO_DIN       GPIO_NUM_39  // INMP441 SD

// Onboard RGB LED & BOOT Button
#define BUILTIN_LED_GPIO         GPIO_NUM_48
#define BOOT_BUTTON_GPIO         GPIO_NUM_0
#define TOUCH_BUTTON_GPIO        GPIO_NUM_NC
#define VOLUME_UP_BUTTON_GPIO    GPIO_NUM_NC
#define VOLUME_DOWN_BUTTON_GPIO  GPIO_NUM_NC

// OV5640 Camera DVP Pins (unchanged)
#define CAMERA_PIN_D0            GPIO_NUM_11
#define CAMERA_PIN_D1            GPIO_NUM_9
#define CAMERA_PIN_D2            GPIO_NUM_8
#define CAMERA_PIN_D3            GPIO_NUM_10
#define CAMERA_PIN_D4            GPIO_NUM_12
#define CAMERA_PIN_D5            GPIO_NUM_18
#define CAMERA_PIN_D6            GPIO_NUM_17
#define CAMERA_PIN_D7            GPIO_NUM_16
#define CAMERA_PIN_XCLK          GPIO_NUM_15
#define CAMERA_PIN_PCLK          GPIO_NUM_13
#define CAMERA_PIN_VSYNC         GPIO_NUM_6
#define CAMERA_PIN_HREF          GPIO_NUM_7
#define CAMERA_PIN_SIOC          GPIO_NUM_5
#define CAMERA_PIN_SIOD          GPIO_NUM_4
#define CAMERA_PIN_PWDN          GPIO_NUM_NC
#define CAMERA_PIN_RESET         GPIO_NUM_NC
#define XCLK_FREQ_HZ             20000000

// 2.4" SPI TFT ST7789 (320x240 Landscape, 20 MHz, Backlight hardwired to 3V3)
#define DISPLAY_BACKLIGHT_PIN    GPIO_NUM_NC
#define DISPLAY_CS_PIN           GPIO_NUM_47
#define DISPLAY_RST_PIN          GPIO_NUM_40
#define DISPLAY_DC_PIN           GPIO_NUM_21
#define DISPLAY_MOSI_PIN         GPIO_NUM_41
#define DISPLAY_CLK_PIN          GPIO_NUM_42

#define LCD_TYPE_ST7789_SERIAL
#define DISPLAY_WIDTH            320
#define DISPLAY_HEIGHT           240
#define DISPLAY_SWAP_XY          true
#define DISPLAY_MIRROR_X         true
#define DISPLAY_MIRROR_Y         false
#define DISPLAY_INVERT_COLOR     false
#define DISPLAY_RGB_ORDER        LCD_RGB_ELEMENT_ORDER_RGB
#define DISPLAY_OFFSET_X         0
#define DISPLAY_OFFSET_Y         0
#define DISPLAY_BACKLIGHT_OUTPUT_INVERT false
#define DISPLAY_SPI_MODE         0

#endif // _BOARD_CONFIG_H_
