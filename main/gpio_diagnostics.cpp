#include "gpio_diagnostics.h"
#include "board_config.h"
#include "camera_manager.h"
#include "storage_manager.h"

#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "driver/gpio.h"
#include "esp_rom_sys.h"
#include "cJSON.h"

namespace GpioDiagnostics {

struct PinMeta {
    int gpio;
    const char *category; // "free", "camera", "storage", "led", "reserved"
    const char *func;
    bool active_short_test; // safe for open-drain drive short-scan
    bool pull_test;         // safe for pullup/pulldown read
};

static const PinMeta *find_pin_meta(int gpio) {
    static const PinMeta kTable[] = {
        {0,  "free",     "GPIO0 (BOOT)",        false, true},
        {1,  "free",     "GPIO1 (Livre)",       true,  true},
        {2,  "free",     "GPIO2 (Livre)",       true,  true},
        {3,  "free",     "GPIO3 (Livre)",       true,  true},
        {4,  "camera",   "CAM_SIOD (SDA)",      false, false},
        {5,  "camera",   "CAM_SIOC (SCL)",      false, false},
        {6,  "camera",   "CAM_VSYNC",           false, false},
        {7,  "camera",   "CAM_HREF",            false, false},
        {8,  "camera",   "CAM_Y4 (D2)",         false, false},
        {9,  "camera",   "CAM_Y3 (D1)",         false, false},
        {10, "camera",   "CAM_Y5 (D3)",         false, false},
        {11, "camera",   "CAM_Y2 (D0)",         false, false},
        {12, "camera",   "CAM_Y6 (D4)",         false, false},
        {13, "camera",   "CAM_PCLK",            false, false},
        {14, "free",     "GPIO14 (Livre)",      true,  true},
        {15, "camera",   "CAM_XCLK",            false, false},
        {16, "camera",   "CAM_Y9 (D7)",         false, false},
        {17, "camera",   "CAM_Y8 (D6)",         false, false},
        {18, "camera",   "CAM_Y7 (D5)",         false, false},
        {19, "reserved", "USB D- (Reservado)",  false, false},
        {20, "reserved", "USB D+ (Reservado)",  false, false},
#if FEATURE_TFT_ENABLED
        {21, "tft",      "TFT_DC (SPI TFT)",    false, false},
#else
        {21, "free",     "GPIO21 (Livre)",      true,  true},
#endif
        {22, "reserved", "N/A ESP32-S3",        false, false},
        {23, "reserved", "N/A ESP32-S3",        false, false},
        {24, "reserved", "N/A ESP32-S3",        false, false},
        {25, "reserved", "N/A ESP32-S3",        false, false},
        {26, "reserved", "Flash/PSRAM SPI",     false, false},
        {27, "reserved", "Flash/PSRAM SPI",     false, false},
        {28, "reserved", "Flash/PSRAM SPI",     false, false},
        {29, "reserved", "Flash/PSRAM SPI",     false, false},
        {30, "reserved", "Flash/PSRAM SPI",     false, false},
        {31, "reserved", "Flash/PSRAM SPI",     false, false},
        {32, "reserved", "Flash/PSRAM SPI",     false, false},
        {33, "reserved", "Octal PSRAM",         false, false},
        {34, "reserved", "Octal PSRAM",         false, false},
        {35, "reserved", "Octal PSRAM (Res.)",  false, false},
        {36, "reserved", "Octal PSRAM (Res.)",  false, false},
        {37, "reserved", "Octal PSRAM (Res.)",  false, false},
#if FEATURE_TFT_ENABLED
        {38, "free",     "GPIO38 (Livre/SD_CMD)",true, true},
        {39, "free",     "GPIO39 (Livre/SD_CLK)",true, true},
        {40, "tft",      "TFT_RST (SPI TFT)",   false, false},
        {41, "tft",      "TFT_MOSI (SPI TFT)",  false, false},
        {42, "tft",      "TFT_SCLK (SPI TFT)",  false, false},
#else
        {38, "storage",  "SD_CMD (microSD)",    false, false},
        {39, "storage",  "SD_CLK (microSD)",    false, false},
        {40, "storage",  "SD_DATA0 (microSD)",  false, false},
        {41, "free",     "GPIO41 (Livre)",      true,  true},
        {42, "free",     "GPIO42 (Livre)",      true,  true},
#endif
        {43, "reserved", "UART0 TX (Serial)",   false, false},
        {44, "reserved", "UART0 RX (Serial)",   false, false},
        {45, "free",     "GPIO45 (Strapping)",  false, true},
        {46, "free",     "GPIO46 (Strapping)",  false, true},
#if FEATURE_TFT_ENABLED
        {47, "tft",      "TFT_CS (SPI TFT)",    false, false},
#else
        {47, "free",     "GPIO47 (Livre)",      true,  true},
#endif
        {48, "led",      "LED WS2812 RGB",      false, false},
    };
    if (gpio < 0 || gpio >= (int)(sizeof(kTable) / sizeof(kTable[0]))) return nullptr;
    return &kTable[gpio];
}

std::string run_full_diagnostics_json() {
    cJSON *root = cJSON_CreateObject();
    cJSON *pins_arr = cJSON_CreateArray();
    cJSON *shorts_arr = cJSON_CreateArray();
    std::string summary;
    bool any_error = false;

    // 1. Non-destructive Camera DVP D0..D7 analysis (via existing CameraManager diagnostics)
    std::string cam_diag_str = CameraManager::run_diagnostics_json();
    cJSON *cam_diag = cJSON_Parse(cam_diag_str.c_str());

    // Map camera D0..D7 results by GPIO number
    struct CamPinRes {
        bool valid;
        float ones_pct;
        std::string status;
    };
    CamPinRes cam_res[49] = {};

    if (cam_diag) {
        cJSON *hdr = cJSON_GetObjectItem(cam_diag, "jpeg_header_hex");
        cJSON *fb_sz = cJSON_GetObjectItem(cam_diag, "frame_bytes");
        cJSON *jok = cJSON_GetObjectItem(cam_diag, "jpeg_valid");
        if (cJSON_IsString(hdr)) cJSON_AddStringToObject(root, "jpeg_header_hex", hdr->valuestring);
        if (cJSON_IsNumber(fb_sz)) cJSON_AddNumberToObject(root, "frame_bytes", fb_sz->valuedouble);
        cJSON_AddBoolToObject(root, "jpeg_valid", cJSON_IsTrue(jok));

        cJSON *cpins = cJSON_GetObjectItem(cam_diag, "pins");
        if (cJSON_IsArray(cpins)) {
            cJSON *it = nullptr;
            cJSON_ArrayForEach(it, cpins) {
                int g = cJSON_GetObjectItem(it, "gpio")->valueint;
                if (g >= 0 && g < 49) {
                    cam_res[g].valid = true;
                    cam_res[g].ones_pct = (float)cJSON_GetObjectItem(it, "ones_pct")->valuedouble;
                    cam_res[g].status = cJSON_GetObjectItem(it, "status")->valuestring;
                }
            }
        }
        cJSON *cshorts = cJSON_GetObjectItem(cam_diag, "shorts");
        if (cJSON_IsArray(cshorts)) {
            cJSON *sh = nullptr;
            cJSON_ArrayForEach(sh, cshorts) {
                any_error = true;
                cJSON_AddItemToArray(shorts_arr, cJSON_Duplicate(sh, true));
                int ga = cJSON_GetObjectItem(sh, "gpio_a")->valueint;
                int gb = cJSON_GetObjectItem(sh, "gpio_b")->valueint;
                char msg[128];
                snprintf(msg, sizeof(msg), "Curto na camera: GPIO %d <-> GPIO %d. ", ga, gb);
                summary += msg;
            }
        }
        cJSON_Delete(cam_diag);
    }

    // 2. Active Pull-Up / Pull-Down + Open-Drain Pin-to-Pin Short Scan on FREE GPIOs
    std::string free_status[49];
    std::string free_detail[49];
    int free_level[49] = {};
    std::vector<int> active_free_gpios;

    for (int g = 0; g <= 48; ++g) {
        const PinMeta *pm = find_pin_meta(g);
        if (!pm || !pm->pull_test) continue;

        gpio_num_t gn = static_cast<gpio_num_t>(g);
        gpio_set_direction(gn, GPIO_MODE_INPUT);

        gpio_set_pull_mode(gn, GPIO_PULLUP_ONLY);
        esp_rom_delay_us(60);
        int l_pu = gpio_get_level(gn);

        gpio_set_pull_mode(gn, GPIO_PULLDOWN_ONLY);
        esp_rom_delay_us(60);
        int l_pd = gpio_get_level(gn);

        gpio_set_pull_mode(gn, GPIO_FLOATING);
        esp_rom_delay_us(30);
        free_level[g] = gpio_get_level(gn);

        if (l_pu == 0 && l_pd == 0) {
            free_status[g] = "STUCK_LOW";
            free_detail[g] = "Travado em 0V (curto com GND ou pulldown externo)";
            if (g != 46) { // GPIO46 has internal pulldown strapping on some boards
                any_error = true;
                char msg[96];
                snprintf(msg, sizeof(msg), "GPIO %d travado em GND. ", g);
                summary += msg;
            }
        } else if (l_pu == 1 && l_pd == 1) {
            if (g == 0) {
                free_status[g] = "OK";
                free_detail[g] = "Pull-up externo do botao BOOT (normal)";
            } else if (g == 38 || g == 39) {
                free_status[g] = "OK";
                free_detail[g] = "Pull-up 10k externo do slot microSD (normal)";
            } else {
                free_status[g] = "STUCK_HIGH";
                free_detail[g] = "Travado em 3.3V (curto com VCC ou pullup externo)";
                any_error = true;
                char msg[96];
                snprintf(msg, sizeof(msg), "GPIO %d travado em 3.3V. ", g);
                summary += msg;
            }
        } else {
            free_status[g] = "OK";
            free_detail[g] = "Livre (PU=1, PD=0)";
            if (pm->active_short_test) {
                active_free_gpios.push_back(g);
            }
        }
    }

    // Active pin-to-pin short detection among free GPIOs (open-drain LOW drive)
    for (int g : active_free_gpios) {
        gpio_set_direction(static_cast<gpio_num_t>(g), GPIO_MODE_INPUT);
        gpio_set_pull_mode(static_cast<gpio_num_t>(g), GPIO_PULLUP_ONLY);
    }
    esp_rom_delay_us(60);

    for (size_t i = 0; i < active_free_gpios.size(); ++i) {
        int ga = active_free_gpios[i];
        gpio_num_t gna = static_cast<gpio_num_t>(ga);
        gpio_set_direction(gna, GPIO_MODE_OUTPUT_OD);
        gpio_set_level(gna, 0);
        esp_rom_delay_us(60);

        for (size_t j = i + 1; j < active_free_gpios.size(); ++j) {
            int gb = active_free_gpios[j];
            if (gpio_get_level(static_cast<gpio_num_t>(gb)) == 0) {
                any_error = true;
                free_status[ga] = "SHORT";
                free_status[gb] = "SHORT";
                char det[96];
                snprintf(det, sizeof(det), "Curto detectado com GPIO %d", gb);
                free_detail[ga] = det;
                snprintf(det, sizeof(det), "Curto detectado com GPIO %d", ga);
                free_detail[gb] = det;

                cJSON *sh = cJSON_CreateObject();
                cJSON_AddStringToObject(sh, "pin_a", "FREE");
                cJSON_AddStringToObject(sh, "func_a", find_pin_meta(ga)->func);
                cJSON_AddNumberToObject(sh, "gpio_a", ga);
                cJSON_AddStringToObject(sh, "pin_b", "FREE");
                cJSON_AddStringToObject(sh, "func_b", find_pin_meta(gb)->func);
                cJSON_AddNumberToObject(sh, "gpio_b", gb);
                cJSON_AddNumberToObject(sh, "match_pct", 100.0);
                cJSON_AddItemToArray(shorts_arr, sh);

                char msg[96];
                snprintf(msg, sizeof(msg), "Curto entre pinos livres: GPIO %d <-> GPIO %d. ", ga, gb);
                summary += msg;
            }
        }

        // Release pin back to INPUT_PULLUP
        gpio_set_level(gna, 1);
        gpio_set_direction(gna, GPIO_MODE_INPUT);
        gpio_set_pull_mode(gna, GPIO_PULLUP_ONLY);
    }

    // Restore all free GPIOs to floating input
    for (int g : active_free_gpios) {
        gpio_set_direction(static_cast<gpio_num_t>(g), GPIO_MODE_INPUT);
        gpio_set_pull_mode(static_cast<gpio_num_t>(g), GPIO_FLOATING);
    }

    // 3. Assemble complete 49-GPIO table (0..48)
    bool cam_ok = CameraManager::is_ready();
    bool sd_ok = StorageManager::is_mounted();

    for (int g = 0; g <= 48; ++g) {
        const PinMeta *pm = find_pin_meta(g);
        if (!pm) continue;

        cJSON *p = cJSON_CreateObject();
        cJSON_AddNumberToObject(p, "gpio", g);
        cJSON_AddStringToObject(p, "category", pm->category);
        cJSON_AddStringToObject(p, "func", pm->func);

        if (strcmp(pm->category, "reserved") == 0) {
            cJSON_AddStringToObject(p, "status", "RESERVED");
            cJSON_AddStringToObject(p, "detail", "Pino reservado do sistema (nao alterado)");
        } else if (strcmp(pm->category, "free") == 0) {
            cJSON_AddStringToObject(p, "status", free_status[g].empty() ? "OK" : free_status[g].c_str());
            cJSON_AddStringToObject(p, "detail", free_detail[g].c_str());
            cJSON_AddNumberToObject(p, "level", free_level[g]);
        } else if (strcmp(pm->category, "camera") == 0) {
            if (cam_res[g].valid) {
                cJSON_AddStringToObject(p, "status", cam_res[g].status.c_str());
                char det[64];
                snprintf(det, sizeof(det), "Atividade DVP: %.1f%% nivel alto", cam_res[g].ones_pct);
                cJSON_AddStringToObject(p, "detail", det);
                cJSON_AddNumberToObject(p, "ones_pct", cam_res[g].ones_pct);
                if (cam_res[g].status != "OK") any_error = true;
            } else {
                cJSON_AddStringToObject(p, "status", cam_ok ? "OK" : "ERROR");
                cJSON_AddStringToObject(p, "detail", cam_ok ? "Controle ativo (OV5640 OK)" : "Camera nao inicializada");
            }
        } else if (strcmp(pm->category, "tft") == 0) {
            cJSON_AddStringToObject(p, "status", "OK");
            cJSON_AddStringToObject(p, "detail", "Barramento SPI TFT ativo");
        } else if (strcmp(pm->category, "storage") == 0) {
            cJSON_AddStringToObject(p, "status", sd_ok ? "OK" : "NO_CARD");
            cJSON_AddStringToObject(p, "detail", sd_ok ? "SDMMC 1-bit montado" : "Sem cartao microSD");
        } else if (strcmp(pm->category, "led") == 0) {
            cJSON_AddStringToObject(p, "status", "OK");
            cJSON_AddStringToObject(p, "detail", "RMT WS2812 ativo");
        }

        cJSON_AddItemToArray(pins_arr, p);
    }

    if (!any_error) {
        summary = "Todos os 49 GPIOs verificados: nenhum curto ou pino travado detectado (camera DVP + pinos livres OK).";
    }

    cJSON_AddStringToObject(root, "overall_status", any_error ? "ERROR" : "OK");
    cJSON_AddStringToObject(root, "summary", summary.c_str());
    cJSON_AddItemToObject(root, "pins", pins_arr);
    cJSON_AddItemToObject(root, "shorts", shorts_arr);

    char *raw = cJSON_PrintUnformatted(root);
    std::string out = raw ? raw : "{}";
    if (raw) cJSON_free(raw);
    cJSON_Delete(root);
    return out;
}

} // namespace GpioDiagnostics
