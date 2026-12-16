#include "camera_manager.h"
#include "board_config.h"
#include "led_manager.h"

#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "esp_camera_af.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_psram.h"
#include "esp_heap_caps.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "cJSON.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

namespace CameraManager {

static const char *TAG = "cam_mgr";
static const char *NVS_NS = "cam_cfg";

static SemaphoreHandle_t s_mutex = nullptr;
static CameraSettings s_cfg = {};
static CameraSettings s_saved_cfg = {};
static CameraStats s_stats = {};
static uint32_t s_consecutive_errors = 0;
static int64_t s_last_stream_ts_us = 0;
static std::vector<ResolutionInfo> s_resolutions;

static CameraSettings default_settings() {
    CameraSettings c = {};
    c.framesize       = FRAMESIZE_SVGA;   // 800x600 crisp default streaming
    c.photo_framesize = FRAMESIZE_UXGA;   // 1600x1200 default photo (up to QSXGA 5MP available)
    c.quality         = 10;               // Higher JPEG quality (lower = sharper)
    c.brightness      = 0;
    c.contrast        = 0;
    c.saturation      = 0;
    c.sharpness       = 1;
    c.special_effect  = 0;
    c.wb_mode         = 0;
    c.awb             = true;
    c.awb_gain        = true;
    c.aec             = true;
    c.aec2            = true;
    c.ae_level        = 0;
    c.aec_value       = 300;
    c.agc             = true;
    c.agc_gain        = 0;
    c.bpc             = true;
    c.wpc             = true;
    c.lenc            = true;
    c.hmirror         = false;
    c.vflip           = false;
    c.xclk_mhz        = CAM_DEFAULT_XCLK_HZ / 1000000;
    return c;
}

static void build_resolution_table(uint16_t pid) {
    bool is_5mp = (pid == OV5640_PID);
    s_resolutions = {
        {"QVGA",  "QVGA (320x240)",        FRAMESIZE_QVGA,  320,  240,  true,  true},
        {"VGA",   "VGA (640x480)",         FRAMESIZE_VGA,   640,  480,  true,  true},
        {"SVGA",  "SVGA (800x600)",        FRAMESIZE_SVGA,  800,  600,  true,  true},
        {"XGA",   "XGA (1024x768)",        FRAMESIZE_XGA,   1024, 768,  true,  true},
        {"HD",    "HD (1280x720)",         FRAMESIZE_HD,    1280, 720,  true,  true},
        {"SXGA",  "SXGA (1280x1024)",      FRAMESIZE_SXGA,  1280, 1024, true,  true},
        {"UXGA",  "UXGA (1600x1200)",      FRAMESIZE_UXGA,  1600, 1200, true,  true},
        {"FHD",   "Full HD (1920x1080)",   FRAMESIZE_FHD,   1920, 1080, false, is_5mp},
        {"QXGA",  "QXGA (2048x1536)",      FRAMESIZE_QXGA,  2048, 1536, false, is_5mp},
        {"QSXGA", "QSXGA / 5MP (2592x1944)", FRAMESIZE_QSXGA, 2592, 1944, false, is_5mp},
    };
}

static void load_from_nvs() {
    s_cfg = default_settings();
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        size_t sz = sizeof(CameraSettings);
        CameraSettings tmp = {};
        if (nvs_get_blob(h, "settings", &tmp, &sz) == ESP_OK && sz == sizeof(CameraSettings)) {
            if (tmp.xclk_mhz < 10 || tmp.xclk_mhz > 24) tmp.xclk_mhz = 20;
            if (tmp.quality < 4 || tmp.quality > 63) tmp.quality = 12;
            s_cfg = tmp;
        }
        nvs_close(h);
    }
    s_saved_cfg = s_cfg;
}

static void save_to_nvs_if_changed() {
    if (memcmp(&s_cfg, &s_saved_cfg, sizeof(CameraSettings)) == 0) {
        return; // Avoid redundant flash writes
    }
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        if (nvs_set_blob(h, "settings", &s_cfg, sizeof(CameraSettings)) == ESP_OK &&
            nvs_commit(h) == ESP_OK) {
            s_saved_cfg = s_cfg;
            ESP_LOGI(TAG, "Camera settings persisted to NVS");
        }
        nvs_close(h);
    }
}

static void apply_to_sensor_unlocked(const CameraSettings &c) {
    sensor_t *s = esp_camera_sensor_get();
    if (!s) return;

    if (s->set_framesize)      s->set_framesize(s, c.framesize);
    if (s->set_quality)        s->set_quality(s, c.quality);
    if (s->set_brightness)     s->set_brightness(s, c.brightness);
    if (s->set_contrast)       s->set_contrast(s, c.contrast);
    if (s->set_saturation)     s->set_saturation(s, c.saturation);
    if (s->set_sharpness)      s->set_sharpness(s, c.sharpness);
    if (s->set_special_effect) s->set_special_effect(s, c.special_effect);
    if (s->set_whitebal)       s->set_whitebal(s, c.awb ? 1 : 0);
    if (s->set_awb_gain)       s->set_awb_gain(s, c.awb_gain ? 1 : 0);
    if (s->set_wb_mode)        s->set_wb_mode(s, c.wb_mode);

    // Exposure: only write manual aec_value when AEC is disabled (prevents OV5640 AE fight/washout)
    if (s->set_exposure_ctrl)  s->set_exposure_ctrl(s, c.aec ? 1 : 0);
    if (s->set_aec2)           s->set_aec2(s, c.aec2 ? 1 : 0);
    if (s->set_ae_level)       s->set_ae_level(s, c.ae_level);
    if (!c.aec && s->set_aec_value) {
        s->set_aec_value(s, c.aec_value);
    }

    // Gain: only write manual agc_gain when AGC is disabled; cap gain ceiling to curb noise
    if (s->set_gain_ctrl)      s->set_gain_ctrl(s, c.agc ? 1 : 0);
    if (s->set_gainceiling)    s->set_gainceiling(s, GAINCEILING_8X);
    if (!c.agc && s->set_agc_gain) {
        s->set_agc_gain(s, c.agc_gain);
    }

    // OV5640 image pipeline enhancements: gamma, denoise, downsize, lens & pixel correction
    if (s->set_raw_gma)        s->set_raw_gma(s, 1);
    if (s->set_dcw)            s->set_dcw(s, 1);
    if (s->set_denoise)        s->set_denoise(s, 4);
    if (s->set_bpc)            s->set_bpc(s, c.bpc ? 1 : 0);
    if (s->set_wpc)            s->set_wpc(s, c.wpc ? 1 : 0);
    if (s->set_lenc)           s->set_lenc(s, c.lenc ? 1 : 0);
    if (s->set_hmirror)        s->set_hmirror(s, c.hmirror ? 1 : 0);
    if (s->set_vflip)          s->set_vflip(s, c.vflip ? 1 : 0);
}

static esp_err_t init_hardware_unlocked() {
    LedManager::set_status(LedManager::Status::CAMERA_INIT);

    bool psram_ok = esp_psram_is_initialized();
    size_t psram_size = psram_ok ? esp_psram_get_size() : 0;
    s_stats.psram_available = psram_ok;

    ESP_LOGI(TAG, "Initializing camera (PSRAM=%s, size=%u bytes, XCLK=%d MHz)",
             psram_ok ? "OK" : "NOT FOUND", (unsigned)psram_size, s_cfg.xclk_mhz);

    camera_config_t config = {};
    config.pin_pwdn     = CAM_PIN_PWDN;
    config.pin_reset    = CAM_PIN_RESET;
    config.pin_xclk     = CAM_PIN_XCLK;
    config.pin_sccb_sda = CAM_PIN_SIOD;
    config.pin_sccb_scl = CAM_PIN_SIOC;

    config.pin_d7       = CAM_PIN_Y9;
    config.pin_d6       = CAM_PIN_Y8;
    config.pin_d5       = CAM_PIN_Y7;
    config.pin_d4       = CAM_PIN_Y6;
    config.pin_d3       = CAM_PIN_Y5;
    config.pin_d2       = CAM_PIN_Y4;
    config.pin_d1       = CAM_PIN_Y3;
    config.pin_d0       = CAM_PIN_Y2;
    config.pin_vsync    = CAM_PIN_VSYNC;
    config.pin_href     = CAM_PIN_HREF;
    config.pin_pclk     = CAM_PIN_PCLK;

    config.xclk_freq_hz = s_cfg.xclk_mhz * 1000000;
    config.ledc_timer   = LEDC_TIMER_0;
    config.ledc_channel = LEDC_CHANNEL_0;

    config.pixel_format = PIXFORMAT_JPEG;
    // Allocate buffer capable of high-res still capture when PSRAM is available
    config.frame_size   = psram_ok ? FRAMESIZE_QSXGA : FRAMESIZE_SVGA;
    config.jpeg_quality = s_cfg.quality;
    config.fb_count     = psram_ok ? 2 : 1;
    config.fb_location  = psram_ok ? CAMERA_FB_IN_PSRAM : CAMERA_FB_IN_DRAM;
    config.grab_mode    = CAMERA_GRAB_LATEST;

    esp_err_t err = esp_camera_init(&config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_camera_init failed: %s (0x%x)", esp_err_to_name(err), err);
        s_stats.initialized = false;
        snprintf(s_stats.sensor_name, sizeof(s_stats.sensor_name), "NOT DETECTED");
        build_resolution_table(0);
        LedManager::set_status(LedManager::Status::ERROR);
        return err;
    }

    sensor_t *s = esp_camera_sensor_get();
    if (!s) {
        ESP_LOGE(TAG, "Camera sensor handle is null after init");
        esp_camera_deinit();
        s_stats.initialized = false;
        LedManager::set_status(LedManager::Status::ERROR);
        return ESP_FAIL;
    }

    s_stats.sensor_pid = s->id.PID;
    s_stats.sensor_ver = s->id.VER;
    s_stats.is_ov5640  = (s->id.PID == OV5640_PID);

    if (s_stats.is_ov5640) {
        snprintf(s_stats.sensor_name, sizeof(s_stats.sensor_name), "OV5640 (5MP)");
        ESP_LOGI(TAG, "OV5640 sensor validated! PID=0x%04X VER=0x%02X MIDH=0x%02X MIDL=0x%02X",
                 s->id.PID, s->id.VER, s->id.MIDH, s->id.MIDL);
    } else {
        snprintf(s_stats.sensor_name, sizeof(s_stats.sensor_name), "PID_0x%04X", s->id.PID);
        ESP_LOGW(TAG, "Unexpected camera sensor PID=0x%04X (expected OV5640 0x%04X)",
                 s->id.PID, OV5640_PID);
    }

    build_resolution_table(s->id.PID);

    // Apply user/default settings (which sets active streaming framesize)
    apply_to_sensor_unlocked(s_cfg);

    // Initialize OV5640 hardware Auto-Focus (VCM) if supported by this camera module
    if (esp_camera_af_is_supported(s)) {
        esp_camera_af_config_t af_cfg = {};
        af_cfg.mode = ESP_CAMERA_AF_MODE_AUTO;
        af_cfg.timeout_ms = 2500;
        if (esp_camera_af_init(s, &af_cfg) == ESP_OK) {
            esp_camera_af_trigger(s);
            ESP_LOGI(TAG, "OV5640 Auto-Focus (VCM) initialized and triggered");
        } else {
            ESP_LOGW(TAG, "OV5640 Auto-Focus init skipped/unsupported by lens module");
        }
    }

    // Warm-up capture test
    camera_fb_t *fb = esp_camera_fb_get();
    if (fb) {
        ESP_LOGI(TAG, "Initial test frame captured: %ux%u, %u bytes JPEG",
                 fb->width, fb->height, (unsigned)fb->len);
        esp_camera_fb_return(fb);
    } else {
        ESP_LOGW(TAG, "Initial warm-up frame returned null (sensor may still be stabilizing)");
    }

    s_stats.initialized = true;
    s_consecutive_errors = 0;
    return ESP_OK;
}

esp_err_t init() {
    if (!s_mutex) {
        s_mutex = xSemaphoreCreateMutex();
    }
    load_from_nvs();
    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(2000)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    esp_err_t err = init_hardware_unlocked();
    xSemaphoreGive(s_mutex);
    return err;
}

esp_err_t deinit() {
    if (!s_mutex) return ESP_OK;
    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(2000)) != pdTRUE) return ESP_ERR_TIMEOUT;
    if (s_stats.initialized) {
        esp_camera_deinit();
        s_stats.initialized = false;
    }
    xSemaphoreGive(s_mutex);
    return ESP_OK;
}

esp_err_t reinit() {
    if (!s_mutex) return ESP_ERR_INVALID_STATE;
    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(3000)) != pdTRUE) return ESP_ERR_TIMEOUT;
    if (s_stats.initialized) {
        esp_camera_deinit();
        s_stats.initialized = false;
    }
    vTaskDelay(pdMS_TO_TICKS(150));
    s_stats.recoveries++;
    esp_err_t err = init_hardware_unlocked();
    xSemaphoreGive(s_mutex);
    return err;
}

bool is_ready() {
    return s_stats.initialized;
}

CameraSettings get_settings() {
    CameraSettings c = s_cfg;
    if (s_mutex && xSemaphoreTake(s_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        c = s_cfg;
        xSemaphoreGive(s_mutex);
    }
    return c;
}

CameraStats get_stats() {
    CameraStats st = s_stats;
    if (s_mutex && xSemaphoreTake(s_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        st = s_stats;
        // Decay current FPS to 0 if no stream frame for >2s
        if (s_stats.active_stream_clients == 0 ||
            (esp_timer_get_time() - s_last_stream_ts_us) > 2000000LL) {
            st.fps_current = 0.0f;
        }
        xSemaphoreGive(s_mutex);
    }
    return st;
}

esp_err_t apply_settings(const CameraSettings &settings, bool persist) {
    if (!s_mutex || xSemaphoreTake(s_mutex, pdMS_TO_TICKS(1000)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    bool xclk_changed = (settings.xclk_mhz != s_cfg.xclk_mhz);
    s_cfg = settings;
    if (s_cfg.quality < 4) s_cfg.quality = 4;
    if (s_cfg.quality > 63) s_cfg.quality = 63;
    if (s_cfg.xclk_mhz < 10) s_cfg.xclk_mhz = 10;
    if (s_cfg.xclk_mhz > 24) s_cfg.xclk_mhz = 24;

    if (s_stats.initialized) {
        if (xclk_changed) {
            esp_camera_deinit();
            s_stats.initialized = false;
            vTaskDelay(pdMS_TO_TICKS(100));
            init_hardware_unlocked();
        } else {
            apply_to_sensor_unlocked(s_cfg);
        }
    }
    if (persist) {
        save_to_nvs_if_changed();
    }
    xSemaphoreGive(s_mutex);
    return ESP_OK;
}

esp_err_t apply_preset(const char *preset_name, bool persist) {
    if (!preset_name) return ESP_ERR_INVALID_ARG;
    CameraSettings c = get_settings();
    if (strcmp(preset_name, "performance") == 0) {
        c.framesize = FRAMESIZE_VGA;
        c.photo_framesize = FRAMESIZE_HD;
        c.quality = 18;
    } else if (strcmp(preset_name, "balanced") == 0) {
        c.framesize = FRAMESIZE_SVGA;
        c.photo_framesize = FRAMESIZE_UXGA;
        c.quality = 12;
    } else if (strcmp(preset_name, "high_quality") == 0) {
        c.framesize = FRAMESIZE_HD;
        c.photo_framesize = FRAMESIZE_QSXGA;
        c.quality = 8;
    } else {
        return ESP_ERR_INVALID_ARG;
    }
    return apply_settings(c, persist);
}

esp_err_t restore_defaults(bool persist) {
    return apply_settings(default_settings(), persist);
}

camera_fb_t *capture_frame() {
    if (!s_stats.initialized || !s_mutex) return nullptr;
    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(1000)) != pdTRUE) {
        return nullptr;
    }

    int64_t t0 = esp_timer_get_time();
    camera_fb_t *fb = esp_camera_fb_get();
    int64_t dt_us = esp_timer_get_time() - t0;

    if (!fb || fb->len == 0) {
        if (fb) esp_camera_fb_return(fb);
        s_stats.capture_errors++;
        s_consecutive_errors++;
        ESP_LOGW(TAG, "Frame capture failed (consecutive=%lu)", (unsigned long)s_consecutive_errors);
        if (s_consecutive_errors >= 5) {
            ESP_LOGW(TAG, "Triggering controlled camera recovery...");
            esp_camera_deinit();
            s_stats.initialized = false;
            vTaskDelay(pdMS_TO_TICKS(150));
            s_stats.recoveries++;
            init_hardware_unlocked();
        }
        xSemaphoreGive(s_mutex);
        return nullptr;
    }

    s_consecutive_errors = 0;
    s_stats.frames_captured++;
    s_stats.last_frame_ms = dt_us / 1000;
    xSemaphoreGive(s_mutex);
    return fb;
}

void return_fb(camera_fb_t *fb) {
    if (fb) {
        esp_camera_fb_return(fb);
    }
}

esp_err_t capture_photo_jpeg(uint8_t **out_buf, size_t *out_len, framesize_t *override_fs) {
    if (!out_buf || !out_len) return ESP_ERR_INVALID_ARG;
    *out_buf = nullptr;
    *out_len = 0;
    if (!s_stats.initialized || !s_mutex) return ESP_ERR_INVALID_STATE;

    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(2500)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }

    framesize_t target_fs = override_fs ? *override_fs : s_cfg.photo_framesize;
    bool switched = false;
    sensor_t *s = esp_camera_sensor_get();

    if (s && target_fs != s_cfg.framesize && s->set_framesize) {
        if (s->set_framesize(s, target_fs) == 0) {
            switched = true;
            // Drop 3 warm-up frames so OV5640 AEC/AWB and JPEG buffer settle cleanly
            for (int w = 0; w < 3; ++w) {
                camera_fb_t *warm = esp_camera_fb_get();
                if (warm) esp_camera_fb_return(warm);
                vTaskDelay(pdMS_TO_TICKS(50));
            }
        }
    }

    camera_fb_t *fb = esp_camera_fb_get();
    esp_err_t err = ESP_OK;

    if (!fb || fb->len == 0) {
        if (fb) esp_camera_fb_return(fb);
        s_stats.capture_errors++;
        err = ESP_FAIL;
    } else {
        uint8_t *copy = static_cast<uint8_t *>(heap_caps_malloc(fb->len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!copy) {
            copy = static_cast<uint8_t *>(malloc(fb->len));
        }
        if (!copy) {
            err = ESP_ERR_NO_MEM;
        } else {
            memcpy(copy, fb->buf, fb->len);
            *out_buf = copy;
            *out_len = fb->len;
            s_stats.frames_captured++;
        }
        esp_camera_fb_return(fb);
    }

    if (switched && s && s->set_framesize) {
        s->set_framesize(s, s_cfg.framesize);
    }

    xSemaphoreGive(s_mutex);
    return err;
}

void stream_client_enter() {
    if (s_mutex && xSemaphoreTake(s_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        s_stats.active_stream_clients++;
        LedManager::set_status(LedManager::Status::STREAMING);
        xSemaphoreGive(s_mutex);
    }
}

void stream_client_exit() {
    if (s_mutex && xSemaphoreTake(s_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        if (s_stats.active_stream_clients > 0) {
            s_stats.active_stream_clients--;
        }
        if (s_stats.active_stream_clients == 0) {
            LedManager::set_status(LedManager::Status::OPERATIONAL);
        }
        xSemaphoreGive(s_mutex);
    }
}

int get_stream_client_count() {
    return s_stats.active_stream_clients;
}

void record_stream_frame(int64_t frame_duration_us) {
    if (frame_duration_us <= 0) return;
    float fps = 1000000.0f / static_cast<float>(frame_duration_us);
    if (fps > 60.0f) fps = 60.0f;
    if (s_mutex && xSemaphoreTake(s_mutex, pdMS_TO_TICKS(20)) == pdTRUE) {
        s_stats.fps_current = fps;
        s_stats.fps_avg = (s_stats.fps_avg <= 0.1f) ? fps : (s_stats.fps_avg * 0.85f + fps * 0.15f);
        s_last_stream_ts_us = esp_timer_get_time();
        xSemaphoreGive(s_mutex);
    }
}

const std::vector<ResolutionInfo> &get_resolutions() {
    if (s_resolutions.empty()) {
        build_resolution_table(s_stats.sensor_pid);
    }
    return s_resolutions;
}

bool framesize_from_name(const char *name, framesize_t &out_fs) {
    if (!name) return false;
    for (const auto &r : get_resolutions()) {
        if (strcasecmp(r.id, name) == 0) {
            out_fs = r.framesize;
            return true;
        }
    }
    return false;
}

const char *framesize_to_name(framesize_t fs) {
    for (const auto &r : get_resolutions()) {
        if (r.framesize == fs) return r.id;
    }
    return "VGA";
}

std::string get_capabilities_json() {
    cJSON *root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "initialized", s_stats.initialized);
    cJSON_AddBoolToObject(root, "is_ov5640", s_stats.is_ov5640);
    cJSON_AddStringToObject(root, "sensor", s_stats.sensor_name);
    cJSON_AddNumberToObject(root, "pid", s_stats.sensor_pid);
    cJSON_AddBoolToObject(root, "psram", s_stats.psram_available);
    cJSON_AddNumberToObject(root, "max_stream_clients", MAX_STREAM_CLIENTS);

    cJSON *stream_res = cJSON_CreateArray();
    cJSON *photo_res = cJSON_CreateArray();
    for (const auto &r : get_resolutions()) {
        if (r.stream_supported) {
            cJSON *item = cJSON_CreateObject();
            cJSON_AddStringToObject(item, "id", r.id);
            cJSON_AddStringToObject(item, "label", r.label);
            cJSON_AddNumberToObject(item, "width", r.width);
            cJSON_AddNumberToObject(item, "height", r.height);
            cJSON_AddItemToArray(stream_res, item);
        }
        if (r.photo_supported) {
            cJSON *item = cJSON_CreateObject();
            cJSON_AddStringToObject(item, "id", r.id);
            cJSON_AddStringToObject(item, "label", r.label);
            cJSON_AddNumberToObject(item, "width", r.width);
            cJSON_AddNumberToObject(item, "height", r.height);
            cJSON_AddItemToArray(photo_res, item);
        }
    }
    cJSON_AddItemToObject(root, "stream_resolutions", stream_res);
    cJSON_AddItemToObject(root, "photo_resolutions", photo_res);

    sensor_t *s = esp_camera_sensor_get();
    cJSON *ctrls = cJSON_CreateObject();
    cJSON_AddBoolToObject(ctrls, "brightness", s && s->set_brightness != nullptr);
    cJSON_AddBoolToObject(ctrls, "contrast", s && s->set_contrast != nullptr);
    cJSON_AddBoolToObject(ctrls, "saturation", s && s->set_saturation != nullptr);
    cJSON_AddBoolToObject(ctrls, "sharpness", s && s->set_sharpness != nullptr);
    cJSON_AddBoolToObject(ctrls, "aec", s && s->set_exposure_ctrl != nullptr);
    cJSON_AddBoolToObject(ctrls, "aec2", s && s->set_aec2 != nullptr);
    cJSON_AddBoolToObject(ctrls, "ae_level", s && s->set_ae_level != nullptr);
    cJSON_AddBoolToObject(ctrls, "aec_value", s && s->set_aec_value != nullptr);
    cJSON_AddBoolToObject(ctrls, "agc", s && s->set_gain_ctrl != nullptr);
    cJSON_AddBoolToObject(ctrls, "agc_gain", s && s->set_agc_gain != nullptr);
    cJSON_AddBoolToObject(ctrls, "awb", s && s->set_whitebal != nullptr);
    cJSON_AddBoolToObject(ctrls, "wb_mode", s && s->set_wb_mode != nullptr);
    cJSON_AddBoolToObject(ctrls, "hmirror", s && s->set_hmirror != nullptr);
    cJSON_AddBoolToObject(ctrls, "vflip", s && s->set_vflip != nullptr);
    cJSON_AddBoolToObject(ctrls, "lenc", s && s->set_lenc != nullptr);
    cJSON_AddBoolToObject(ctrls, "special_effect", s && s->set_special_effect != nullptr);
    cJSON_AddBoolToObject(ctrls, "bpc", s && s->set_bpc != nullptr);
    cJSON_AddBoolToObject(ctrls, "wpc", s && s->set_wpc != nullptr);
    cJSON_AddItemToObject(root, "controls", ctrls);

    char *raw = cJSON_PrintUnformatted(root);
    std::string out = raw ? raw : "{}";
    if (raw) cJSON_free(raw);
    cJSON_Delete(root);
    return out;
}

std::string run_diagnostics_json() {
    struct DataPinMeta {
        const char *name;
        const char *func;
        int gpio;
    };
    static const DataPinMeta kPins[8] = {
        {"D0", "CAM_Y2", CAM_PIN_Y2},
        {"D1", "CAM_Y3", CAM_PIN_Y3},
        {"D2", "CAM_Y4", CAM_PIN_Y4},
        {"D3", "CAM_Y5", CAM_PIN_Y5},
        {"D4", "CAM_Y6", CAM_PIN_Y6},
        {"D5", "CAM_Y7", CAM_PIN_Y7},
        {"D6", "CAM_Y8", CAM_PIN_Y8},
        {"D7", "CAM_Y9", CAM_PIN_Y9},
    };

    cJSON *root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "camera_ready", s_stats.initialized);
    cJSON_AddStringToObject(root, "sensor", s_stats.sensor_name);
    cJSON_AddNumberToObject(root, "pid", s_stats.sensor_pid);

    if (!s_stats.initialized) {
        cJSON_AddStringToObject(root, "overall_status", "ERROR");
        cJSON_AddBoolToObject(root, "jpeg_valid", false);
        cJSON_AddStringToObject(root, "summary", "Camera nao inicializada. Verifique cabo FPC e pinos SIOD(4)/SIOC(5)/XCLK(15).");
        cJSON_AddItemToObject(root, "pins", cJSON_CreateArray());
        cJSON_AddItemToObject(root, "shorts", cJSON_CreateArray());
        char *raw = cJSON_PrintUnformatted(root);
        std::string out = raw ? raw : "{}";
        if (raw) cJSON_free(raw);
        cJSON_Delete(root);
        return out;
    }

    camera_fb_t *fb = capture_frame();
    if (!fb || fb->len < 32) {
        if (fb) return_fb(fb);
        cJSON_AddStringToObject(root, "overall_status", "ERROR");
        cJSON_AddBoolToObject(root, "jpeg_valid", false);
        cJSON_AddStringToObject(root, "summary", "Falha ao capturar frame para diagnostico. Verifique VSYNC(6)/HREF(7)/PCLK(13).");
        cJSON_AddItemToObject(root, "pins", cJSON_CreateArray());
        cJSON_AddItemToObject(root, "shorts", cJSON_CreateArray());
        char *raw = cJSON_PrintUnformatted(root);
        std::string out = raw ? raw : "{}";
        if (raw) cJSON_free(raw);
        cJSON_Delete(root);
        return out;
    }

    const uint8_t *buf = fb->buf;
    size_t len = fb->len;

    // Header hex preview (first 16 bytes)
    char hdr_hex[64] = {};
    size_t pos = 0;
    for (size_t i = 0; i < 16 && i < len; ++i) {
        pos += snprintf(hdr_hex + pos, sizeof(hdr_hex) - pos, "%s%02X", (i ? " " : ""), buf[i]);
    }
    cJSON_AddStringToObject(root, "jpeg_header_hex", hdr_hex);
    cJSON_AddNumberToObject(root, "frame_bytes", (double)len);

    // JPEG structural validation (SOI + JFIF/EXIF + EOI)
    bool has_soi = (buf[0] == 0xFF && buf[1] == 0xD8);
    bool has_eoi = (buf[len - 2] == 0xFF && buf[len - 1] == 0xD9);
    bool has_jfif = (len > 11 && buf[2] == 0xFF && buf[3] == 0xE0 &&
                     buf[6] == 'J' && buf[7] == 'F' && buf[8] == 'I' && buf[9] == 'F');
    bool has_exif = (len > 11 && buf[2] == 0xFF && buf[3] == 0xE1);
    bool jpeg_valid = has_soi && has_eoi && (has_jfif || has_exif);

    // Sample up to 32768 bytes evenly across the frame for fast bit statistics
    size_t step = (len > 32768) ? (len / 32768) : 1;
    uint32_t sample_count = 0;
    uint32_t ones[8] = {};
    uint32_t same_pair[8][8] = {};

    for (size_t idx = 0; idx < len; idx += step) {
        uint8_t v = buf[idx];
        sample_count++;
        for (int b = 0; b < 8; ++b) {
            uint8_t bit_b = (v >> b) & 1;
            ones[b] += bit_b;
            for (int c = b + 1; c < 8; ++c) {
                if (bit_b == ((v >> c) & 1)) {
                    same_pair[b][c]++;
                }
            }
        }
    }

    return_fb(fb);

    bool pin_shorted[8] = {};
    cJSON *shorts_arr = cJSON_CreateArray();
    std::string summary;

    for (int b = 0; b < 8; ++b) {
        for (int c = b + 1; c < 8; ++c) {
            float match_pct = (sample_count > 0) ? (100.0f * same_pair[b][c] / sample_count) : 0.0f;
            if (match_pct >= 99.5f) {
                pin_shorted[b] = true;
                pin_shorted[c] = true;
                cJSON *sh = cJSON_CreateObject();
                cJSON_AddStringToObject(sh, "pin_a", kPins[b].name);
                cJSON_AddStringToObject(sh, "func_a", kPins[b].func);
                cJSON_AddNumberToObject(sh, "gpio_a", kPins[b].gpio);
                cJSON_AddStringToObject(sh, "pin_b", kPins[c].name);
                cJSON_AddStringToObject(sh, "func_b", kPins[c].func);
                cJSON_AddNumberToObject(sh, "gpio_b", kPins[c].gpio);
                cJSON_AddNumberToObject(sh, "match_pct", match_pct);
                cJSON_AddItemToArray(shorts_arr, sh);
                char msg[128];
                snprintf(msg, sizeof(msg), "Curto detectado entre %s (GPIO %d) e %s (GPIO %d) [%.1f%% identicos]. ",
                         kPins[b].name, kPins[b].gpio, kPins[c].name, kPins[c].gpio, match_pct);
                summary += msg;
            }
        }
    }

    bool any_error = false;
    cJSON *pins_arr = cJSON_CreateArray();
    for (int b = 0; b < 8; ++b) {
        float pct = (sample_count > 0) ? (100.0f * ones[b] / sample_count) : 0.0f;
        const char *st = "OK";
        if (pct < 1.0f) {
            st = "STUCK_LOW";
            any_error = true;
            char msg[96];
            snprintf(msg, sizeof(msg), "%s (GPIO %d) travado em 0V/GND. ", kPins[b].name, kPins[b].gpio);
            summary += msg;
        } else if (pct > 99.0f) {
            st = "STUCK_HIGH";
            any_error = true;
            char msg[96];
            snprintf(msg, sizeof(msg), "%s (GPIO %d) travado em 3.3V. ", kPins[b].name, kPins[b].gpio);
            summary += msg;
        } else if (pin_shorted[b]) {
            st = "SHORT";
            any_error = true;
        }

        cJSON *p = cJSON_CreateObject();
        cJSON_AddStringToObject(p, "name", kPins[b].name);
        cJSON_AddStringToObject(p, "func", kPins[b].func);
        cJSON_AddNumberToObject(p, "gpio", kPins[b].gpio);
        cJSON_AddNumberToObject(p, "ones_pct", pct);
        cJSON_AddStringToObject(p, "status", st);
        cJSON_AddItemToArray(pins_arr, p);
    }

    if (!jpeg_valid && !any_error) {
        any_error = true;
        summary += "Cabecalho JPEG invalido/corrompido. Verifique cabo flat FPC ou reduza XCLK.";
    }
    if (!any_error) {
        summary = "Todos os 8 pinos DVP (D0..D7) e o cabecalho JPEG estao integros (sem curtos ou travamentos).";
    }

    cJSON_AddBoolToObject(root, "jpeg_valid", jpeg_valid);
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

esp_err_t trigger_autofocus() {
    if (!s_stats.initialized || !s_mutex) return ESP_ERR_INVALID_STATE;
    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(1500)) != pdTRUE) return ESP_ERR_TIMEOUT;
    sensor_t *s = esp_camera_sensor_get();
    esp_err_t err = ESP_ERR_NOT_SUPPORTED;
    if (s && esp_camera_af_is_supported(s)) {
        err = esp_camera_af_trigger(s);
        ESP_LOGI(TAG, "Autofocus trigger result: %s", esp_err_to_name(err));
    }
    xSemaphoreGive(s_mutex);
    return err;
}

esp_err_t factory_reset() {
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        nvs_erase_all(h);
        nvs_commit(h);
        nvs_close(h);
    }
    s_cfg = default_settings();
    s_saved_cfg = s_cfg;
    return err;
}

} // namespace CameraManager
