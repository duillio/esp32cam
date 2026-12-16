#pragma once

#include <stdint.h>
#include <stddef.h>
#include <string>
#include <vector>
#include "esp_err.h"
#include "esp_camera.h"

namespace CameraManager {

struct CameraSettings {
    framesize_t framesize;       // Streaming framesize (default VGA)
    framesize_t photo_framesize; // Still photo framesize (default UXGA or QSXGA)
    int quality;                 // JPEG quality 4..63 (lower = higher quality)
    int brightness;              // -3..3 (OV5640) / -2..2
    int contrast;                // -3..3
    int saturation;              // -4..4
    int sharpness;               // -3..3
    int special_effect;          // 0..6
    int wb_mode;                 // 0..4
    bool awb;
    bool awb_gain;
    bool aec;                    // Auto exposure control
    bool aec2;                   // DSP AE
    int ae_level;                // -5..5
    int aec_value;               // 0..1200 (manual exposure)
    bool agc;                    // Auto gain control
    int agc_gain;                // 0..30 (manual gain)
    bool bpc;                    // Black pixel correction
    bool wpc;                    // White pixel correction
    bool lenc;                   // Lens correction
    bool hmirror;
    bool vflip;
    int xclk_mhz;                // 10..24 (default 20 MHz)
};

struct CameraStats {
    bool initialized;
    bool psram_available;
    bool is_ov5640;
    uint16_t sensor_pid;
    uint8_t sensor_ver;
    char sensor_name[24];
    float fps_current;
    float fps_avg;
    uint64_t frames_captured;
    uint64_t capture_errors;
    uint32_t recoveries;
    int active_stream_clients;
    int64_t last_frame_ms;
};

struct ResolutionInfo {
    const char *id;
    const char *label;
    framesize_t framesize;
    uint16_t width;
    uint16_t height;
    bool stream_supported;
    bool photo_supported;
};

esp_err_t init();
esp_err_t deinit();
esp_err_t reinit();

bool is_ready();
CameraSettings get_settings();
CameraStats get_stats();

// Applies settings to sensor and optionally persists to NVS (only writes if changed)
esp_err_t apply_settings(const CameraSettings &settings, bool persist = true);
esp_err_t apply_preset(const char *preset_name, bool persist = true);
esp_err_t restore_defaults(bool persist = true);

// Acquire a JPEG frame buffer for streaming or live capture (caller MUST call return_fb)
camera_fb_t *capture_frame();
void return_fb(camera_fb_t *fb);

// Captures a JPEG photo into a freshly allocated buffer (optionally using photo_framesize)
// Caller must free(*out_buf).
esp_err_t capture_photo_jpeg(uint8_t **out_buf, size_t *out_len, framesize_t *override_fs = nullptr);

// Stream client counter & FPS reporting
void stream_client_enter();
void stream_client_exit();
int get_stream_client_count();
void record_stream_frame(int64_t frame_duration_us);

// Dynamic capabilities & resolution helpers
const std::vector<ResolutionInfo> &get_resolutions();
bool framesize_from_name(const char *name, framesize_t &out_fs);
const char *framesize_to_name(framesize_t fs);
std::string get_capabilities_json();

// Captures a frame and analyzes D0..D7 GPIO integrity (stuck pins, pin-to-pin shorts, JPEG header)
std::string run_diagnostics_json();

// Triggers OV5640 autofocus cycle (if supported by module)
esp_err_t trigger_autofocus();

esp_err_t factory_reset();

} // namespace CameraManager
