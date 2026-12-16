#include "api_server.h"
#include "board_config.h"
#include "camera_manager.h"
#include "frame_hub.h"
#include "tft_manager.h"
#include "gpio_diagnostics.h"
#include "storage_manager.h"
#include "wifi_manager.h"
#include "system_monitor.h"
#include "security_manager.h"
#include "ota_manager.h"
#include "led_manager.h"
#include "log_manager.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include "esp_log.h"
#include "esp_system.h"
#include "cJSON.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace ApiServer {

static const char *TAG = "api_srv";

// ----------------------------------------------------------------------------
// JSON & HTTP Helpers
// ----------------------------------------------------------------------------
static esp_err_t send_json(httpd_req_t *req, const char *status, cJSON *root) {
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
    char *str = cJSON_PrintUnformatted(root);
    esp_err_t err = httpd_resp_sendstr(req, str ? str : "{}");
    if (str) cJSON_free(str);
    cJSON_Delete(root);
    return err;
}

static esp_err_t send_error(httpd_req_t *req, const char *status, const char *msg) {
    cJSON *root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "ok", false);
    cJSON_AddStringToObject(root, "error", msg);
    return send_json(req, status, root);
}

static bool require_auth(httpd_req_t *req, SecurityManager::AuthResult &auth, bool require_csrf) {
    auth = SecurityManager::authenticate_request(req);
    if (!auth.authenticated) {
        httpd_resp_set_hdr(req, "WWW-Authenticate", "Basic realm=\"ESP32CAM\"");
        send_error(req, "401 Unauthorized", "Authentication required");
        return false;
    }
    if (require_csrf && !SecurityManager::validate_csrf(req, auth)) {
        send_error(req, "403 Forbidden", "Invalid or missing CSRF token");
        return false;
    }
    return true;
}

static cJSON *read_json_body(httpd_req_t *req, size_t max_len = 8192) {
    if (req->content_len <= 0 || static_cast<size_t>(req->content_len) > max_len) {
        return nullptr;
    }
    std::string body(req->content_len, '\0');
    int received = 0;
    while (received < req->content_len) {
        int r = httpd_req_recv(req, &body[received], req->content_len - received);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (r <= 0) return nullptr;
        received += r;
    }
    return cJSON_Parse(body.c_str());
}

static bool get_query_param(httpd_req_t *req, const char *key, char *out, size_t out_len) {
    size_t qlen = httpd_req_get_url_query_len(req);
    if (qlen == 0 || qlen >= 512) return false;
    char qbuf[512] = {};
    if (httpd_req_get_url_query_str(req, qbuf, sizeof(qbuf)) != ESP_OK) return false;
    return httpd_query_key_value(qbuf, key, out, out_len) == ESP_OK;
}

static void url_decode_inplace(char *s) {
    char *dst = s;
    while (*s) {
        if (*s == '%' && s[1] && s[2]) {
            char hex[3] = {s[1], s[2], '\0'};
            *dst++ = static_cast<char>(strtol(hex, nullptr, 16));
            s += 3;
        } else if (*s == '+') {
            *dst++ = ' ';
            s++;
        } else {
            *dst++ = *s++;
        }
    }
    *dst = '\0';
}

static cJSON *camera_settings_to_json(const CameraManager::CameraSettings &c) {
    cJSON *j = cJSON_CreateObject();
    cJSON_AddStringToObject(j, "framesize", CameraManager::framesize_to_name(c.framesize));
    cJSON_AddStringToObject(j, "photo_framesize", CameraManager::framesize_to_name(c.photo_framesize));
    cJSON_AddNumberToObject(j, "quality", c.quality);
    cJSON_AddNumberToObject(j, "brightness", c.brightness);
    cJSON_AddNumberToObject(j, "contrast", c.contrast);
    cJSON_AddNumberToObject(j, "saturation", c.saturation);
    cJSON_AddNumberToObject(j, "sharpness", c.sharpness);
    cJSON_AddNumberToObject(j, "special_effect", c.special_effect);
    cJSON_AddNumberToObject(j, "wb_mode", c.wb_mode);
    cJSON_AddBoolToObject(j, "awb", c.awb);
    cJSON_AddBoolToObject(j, "awb_gain", c.awb_gain);
    cJSON_AddBoolToObject(j, "aec", c.aec);
    cJSON_AddBoolToObject(j, "aec2", c.aec2);
    cJSON_AddNumberToObject(j, "ae_level", c.ae_level);
    cJSON_AddNumberToObject(j, "aec_value", c.aec_value);
    cJSON_AddBoolToObject(j, "agc", c.agc);
    cJSON_AddNumberToObject(j, "agc_gain", c.agc_gain);
    cJSON_AddBoolToObject(j, "bpc", c.bpc);
    cJSON_AddBoolToObject(j, "wpc", c.wpc);
    cJSON_AddBoolToObject(j, "lenc", c.lenc);
    cJSON_AddBoolToObject(j, "hmirror", c.hmirror);
    cJSON_AddBoolToObject(j, "vflip", c.vflip);
    cJSON_AddNumberToObject(j, "xclk_mhz", c.xclk_mhz);
    return j;
}

static void patch_camera_settings_from_json(CameraManager::CameraSettings &c, cJSON *j) {
    auto get_int = [&](const char *k, int &dst, int lo, int hi) {
        cJSON *v = cJSON_GetObjectItem(j, k);
        if (cJSON_IsNumber(v)) {
            int val = v->valueint;
            if (val < lo) val = lo;
            if (val > hi) val = hi;
            dst = val;
        }
    };
    auto get_bool = [&](const char *k, bool &dst) {
        cJSON *v = cJSON_GetObjectItem(j, k);
        if (cJSON_IsBool(v)) dst = cJSON_IsTrue(v);
        else if (cJSON_IsNumber(v)) dst = (v->valueint != 0);
    };

    cJSON *fs = cJSON_GetObjectItem(j, "framesize");
    if (cJSON_IsString(fs)) {
        framesize_t parsed;
        if (CameraManager::framesize_from_name(fs->valuestring, parsed)) {
            c.framesize = parsed;
        }
    }
    cJSON *pfs = cJSON_GetObjectItem(j, "photo_framesize");
    if (cJSON_IsString(pfs)) {
        framesize_t parsed;
        if (CameraManager::framesize_from_name(pfs->valuestring, parsed)) {
            c.photo_framesize = parsed;
        }
    }

    get_int("quality",        c.quality,        4, 63);
    get_int("brightness",     c.brightness,    -3,  3);
    get_int("contrast",       c.contrast,      -3,  3);
    get_int("saturation",     c.saturation,    -4,  4);
    get_int("sharpness",      c.sharpness,     -3,  3);
    get_int("special_effect", c.special_effect, 0,  6);
    get_int("wb_mode",        c.wb_mode,        0,  4);
    get_int("ae_level",       c.ae_level,      -5,  5);
    get_int("aec_value",      c.aec_value,      0, 1200);
    get_int("agc_gain",       c.agc_gain,       0, 30);
    get_int("xclk_mhz",       c.xclk_mhz,      10, 24);

    get_bool("awb",      c.awb);
    get_bool("awb_gain", c.awb_gain);
    get_bool("aec",      c.aec);
    get_bool("aec2",     c.aec2);
    get_bool("agc",      c.agc);
    get_bool("bpc",      c.bpc);
    get_bool("wpc",      c.wpc);
    get_bool("lenc",     c.lenc);
    get_bool("hmirror",  c.hmirror);
    get_bool("vflip",    c.vflip);
}

// ----------------------------------------------------------------------------
// Auth Endpoints
// ----------------------------------------------------------------------------
static esp_err_t post_auth_login(httpd_req_t *req) {
    if (!SecurityManager::check_rate_limit(true)) {
        return send_error(req, "429 Too Many Requests", "Too many login attempts; wait 1 minute");
    }
    cJSON *body = read_json_body(req, 512);
    if (!body) return send_error(req, "400 Bad Request", "Invalid JSON body");

    cJSON *pwd = cJSON_GetObjectItem(body, "password");
    if (!cJSON_IsString(pwd) || !SecurityManager::verify_password(pwd->valuestring)) {
        cJSON_Delete(body);
        return send_error(req, "401 Unauthorized", "Invalid credentials");
    }
    cJSON_Delete(body);

    std::string tok, csrf;
    if (!SecurityManager::create_session(tok, csrf)) {
        return send_error(req, "500 Internal Server Error", "Failed to create session");
    }

    char cookie_hdr[160];
    snprintf(cookie_hdr, sizeof(cookie_hdr),
             "esp32cam_session=%s; Path=/; HttpOnly; SameSite=Strict", tok.c_str());
    httpd_resp_set_hdr(req, "Set-Cookie", cookie_hdr);

    cJSON *resp = cJSON_CreateObject();
    cJSON_AddBoolToObject(resp, "ok", true);
    cJSON_AddStringToObject(resp, "csrf_token", csrf.c_str());
    cJSON_AddBoolToObject(resp, "is_default_password", SecurityManager::is_default_password());
    return send_json(req, "200 OK", resp);
}

static esp_err_t post_auth_logout(httpd_req_t *req) {
    SecurityManager::AuthResult auth;
    if (!require_auth(req, auth, true)) return ESP_OK;

    char cookie[512] = {};
    if (httpd_req_get_hdr_value_str(req, "Cookie", cookie, sizeof(cookie)) == ESP_OK) {
        const char *p = strstr(cookie, "esp32cam_session=");
        if (p) {
            char tok[65] = {};
            strncpy(tok, p + strlen("esp32cam_session="), 64);
            char *semi = strchr(tok, ';');
            if (semi) *semi = '\0';
            SecurityManager::invalidate_session(tok);
        }
    }
    httpd_resp_set_hdr(req, "Set-Cookie", "esp32cam_session=deleted; Path=/; Max-Age=0; HttpOnly; SameSite=Strict");
    cJSON *resp = cJSON_CreateObject();
    cJSON_AddBoolToObject(resp, "ok", true);
    return send_json(req, "200 OK", resp);
}

static esp_err_t post_auth_password(httpd_req_t *req) {
    SecurityManager::AuthResult auth;
    if (!require_auth(req, auth, true)) return ESP_OK;
    if (!SecurityManager::check_rate_limit(true)) {
        return send_error(req, "429 Too Many Requests", "Rate limit exceeded");
    }
    cJSON *body = read_json_body(req, 512);
    if (!body) return send_error(req, "400 Bad Request", "Invalid JSON");

    cJSON *cur = cJSON_GetObjectItem(body, "current_password");
    cJSON *nxt = cJSON_GetObjectItem(body, "new_password");
    if (!cJSON_IsString(cur) || !cJSON_IsString(nxt)) {
        cJSON_Delete(body);
        return send_error(req, "400 Bad Request", "Missing current_password or new_password");
    }
    if (!SecurityManager::verify_password(cur->valuestring)) {
        cJSON_Delete(body);
        return send_error(req, "403 Forbidden", "Current password is incorrect");
    }
    esp_err_t err = SecurityManager::change_password(nxt->valuestring);
    cJSON_Delete(body);
    if (err != ESP_OK) {
        return send_error(req, "400 Bad Request", "New password must be 8-64 characters");
    }

    cJSON *resp = cJSON_CreateObject();
    cJSON_AddBoolToObject(resp, "ok", true);
    cJSON_AddStringToObject(resp, "message", "Password updated. Please sign in again.");
    return send_json(req, "200 OK", resp);
}

// ----------------------------------------------------------------------------
// Capture Endpoint (GET /capture)
// ----------------------------------------------------------------------------
static esp_err_t get_capture(httpd_req_t *req) {
    SecurityManager::AuthResult auth;
    if (!require_auth(req, auth, false)) return ESP_OK;

    if (!CameraManager::is_ready()) {
        return send_error(req, "503 Service Unavailable", "Camera not initialized");
    }

    char res_param[32] = {};
    framesize_t override_fs;
    framesize_t *override_ptr = nullptr;
    if (get_query_param(req, "res", res_param, sizeof(res_param))) {
        if (CameraManager::framesize_from_name(res_param, override_fs)) {
            override_ptr = &override_fs;
        }
    }

    uint8_t *jpg = nullptr;
    size_t len = 0;
    esp_err_t err = CameraManager::capture_photo_jpeg(&jpg, &len, override_ptr);
    if (err != ESP_OK || !jpg) {
        return send_error(req, "500 Internal Server Error", "Failed to capture JPEG frame");
    }

    FrameHub::store_last_photo(jpg, len);

    httpd_resp_set_type(req, "image/jpeg");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    char dl[8] = {};
    if (get_query_param(req, "download", dl, sizeof(dl)) && strcmp(dl, "1") == 0) {
        httpd_resp_set_hdr(req, "Content-Disposition", "attachment; filename=\"esp32cam_capture.jpg\"");
    }
    esp_err_t send_err = httpd_resp_send(req, reinterpret_cast<const char *>(jpg), len);
    free(jpg);
    return send_err;
}

// ----------------------------------------------------------------------------
// Status & System Endpoints
// ----------------------------------------------------------------------------
static esp_err_t get_api_status(httpd_req_t *req) {
    auto auth = SecurityManager::authenticate_request(req);
    auto wifi = WifiManager::get_status();
    auto cam  = CameraManager::get_stats();
    auto led  = LedManager::get_state();

    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "app", APP_NAME);
    cJSON_AddStringToObject(root, "version", APP_VERSION);
    cJSON_AddStringToObject(root, "variant", APP_VARIANT_ID);
    cJSON_AddStringToObject(root, "variant_name", APP_VARIANT_NAME);
    cJSON_AddBoolToObject(root, "tft_supported", TftManager::is_supported());
    cJSON_AddBoolToObject(root, "tft_streaming", TftManager::is_streaming_camera());
    cJSON_AddBoolToObject(root, "authenticated", auth.authenticated);
    cJSON_AddBoolToObject(root, "ap_active", wifi.ap_active);
    cJSON_AddBoolToObject(root, "sta_connected", wifi.sta_connected);
    cJSON_AddStringToObject(root, "hostname", wifi.hostname.c_str());
    cJSON_AddBoolToObject(root, "is_default_password", SecurityManager::is_default_password());

    if (auth.authenticated) {
        if (!auth.csrf_token.empty()) {
            cJSON_AddStringToObject(root, "csrf_token", auth.csrf_token.c_str());
        }
        cJSON_AddBoolToObject(root, "camera_ready", cam.initialized);
        cJSON_AddStringToObject(root, "sensor", cam.sensor_name);
        cJSON_AddNumberToObject(root, "fps", cam.fps_current);
        cJSON_AddNumberToObject(root, "stream_clients", cam.active_stream_clients);
        cJSON_AddStringToObject(root, "ip", wifi.ip.c_str());
        cJSON_AddNumberToObject(root, "rssi", wifi.rssi);
        cJSON_AddBoolToObject(root, "sd_mounted", StorageManager::is_mounted());
        cJSON_AddBoolToObject(root, "led_enabled", led.enabled);
        cJSON_AddStringToObject(root, "led_status", LedManager::status_to_string(led.status));
    }
    return send_json(req, "200 OK", root);
}

static esp_err_t get_api_system(httpd_req_t *req) {
    SecurityManager::AuthResult auth;
    if (!require_auth(req, auth, false)) return ESP_OK;

    auto sys  = SystemMonitor::get_metrics();
    auto cam  = CameraManager::get_stats();
    auto wifi = WifiManager::get_status();
    auto net  = WifiManager::get_config_redacted();
    auto sd   = StorageManager::get_info();
    auto led  = LedManager::get_state();
    auto tftm = TftManager::get_metrics();
    auto tftc = TftManager::get_config();

    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "app", APP_NAME);
    cJSON_AddStringToObject(root, "variant", APP_VARIANT_ID);
    cJSON_AddStringToObject(root, "variant_name", APP_VARIANT_NAME);
    cJSON_AddStringToObject(root, "board", APP_BOARD_NAME);
    cJSON_AddStringToObject(root, "repo_url", APP_REPO_URL);
    cJSON_AddStringToObject(root, "fw_version", sys.fw_version.c_str());
    cJSON_AddStringToObject(root, "idf_version", sys.idf_version.c_str());
    cJSON_AddStringToObject(root, "ota_partition", OtaManager::get_running_partition().c_str());

    cJSON *cpu = cJSON_CreateObject();
    cJSON_AddStringToObject(cpu, "model", sys.chip_model);
    cJSON_AddNumberToObject(cpu, "cores", sys.chip_cores);
    cJSON_AddNumberToObject(cpu, "revision", sys.chip_revision);
    cJSON_AddNumberToObject(cpu, "freq_mhz", sys.cpu_freq_mhz);
    cJSON_AddBoolToObject(cpu, "temp_supported", sys.temp_supported);
    cJSON_AddNumberToObject(cpu, "temp_c", sys.temperature_c);
    cJSON_AddNumberToObject(cpu, "uptime_sec", (double)sys.uptime_sec);
    cJSON_AddItemToObject(root, "cpu", cpu);

    cJSON *mem = cJSON_CreateObject();
    cJSON_AddNumberToObject(mem, "flash_total", (double)sys.flash_size_bytes);
    cJSON_AddNumberToObject(mem, "heap_total", (double)sys.heap_total_bytes);
    cJSON_AddNumberToObject(mem, "heap_free", (double)sys.heap_free_bytes);
    cJSON_AddNumberToObject(mem, "heap_min_free", (double)sys.heap_min_free_bytes);
    cJSON_AddNumberToObject(mem, "psram_total", (double)sys.psram_total_bytes);
    cJSON_AddNumberToObject(mem, "psram_free", (double)sys.psram_free_bytes);
    cJSON_AddNumberToObject(mem, "psram_min_free", (double)sys.psram_min_free_bytes);
    cJSON_AddItemToObject(root, "memory", mem);

    cJSON *jc = cJSON_CreateObject();
    cJSON_AddBoolToObject(jc, "initialized", cam.initialized);
    cJSON_AddBoolToObject(jc, "is_ov5640", cam.is_ov5640);
    cJSON_AddStringToObject(jc, "sensor", cam.sensor_name);
    cJSON_AddNumberToObject(jc, "pid", cam.sensor_pid);
    cJSON_AddNumberToObject(jc, "fps_current", cam.fps_current);
    cJSON_AddNumberToObject(jc, "fps_avg", cam.fps_avg);
    cJSON_AddNumberToObject(jc, "frames_captured", (double)cam.frames_captured);
    cJSON_AddNumberToObject(jc, "capture_errors", (double)cam.capture_errors);
    cJSON_AddNumberToObject(jc, "recoveries", cam.recoveries);
    cJSON_AddNumberToObject(jc, "stream_clients", cam.active_stream_clients);
    cJSON_AddNumberToObject(jc, "last_frame_ms", (double)cam.last_frame_ms);
    cJSON_AddItemToObject(root, "camera", jc);

    cJSON *jw = cJSON_CreateObject();
    cJSON_AddBoolToObject(jw, "sta_connected", wifi.sta_connected);
    cJSON_AddBoolToObject(jw, "ap_active", wifi.ap_active);
    cJSON_AddStringToObject(jw, "ssid", wifi.ssid.c_str());
    cJSON_AddStringToObject(jw, "ip", wifi.ip.c_str());
    cJSON_AddStringToObject(jw, "ap_ip", wifi.ap_ip.c_str());
    cJSON_AddStringToObject(jw, "mac", wifi.mac.c_str());
    cJSON_AddStringToObject(jw, "hostname", wifi.hostname.c_str());
    cJSON_AddNumberToObject(jw, "rssi", wifi.rssi);
    cJSON_AddNumberToObject(jw, "reconnects", wifi.reconnect_count);
    cJSON_AddBoolToObject(jw, "use_static_ip", net.use_static_ip);
    cJSON_AddStringToObject(jw, "static_ip", net.static_ip.c_str());
    cJSON_AddStringToObject(jw, "gateway", net.gateway.c_str());
    cJSON_AddStringToObject(jw, "netmask", net.netmask.c_str());
    cJSON_AddStringToObject(jw, "dns", net.dns.c_str());
    cJSON_AddStringToObject(jw, "ntp_server", net.ntp_server.c_str());
    cJSON_AddStringToObject(jw, "timezone", net.timezone.c_str());
    cJSON_AddItemToObject(root, "network", jw);

    cJSON *jsd = cJSON_CreateObject();
    cJSON_AddBoolToObject(jsd, "mounted", sd.mounted);
    cJSON_AddStringToObject(jsd, "card_name", sd.card_name);
    cJSON_AddNumberToObject(jsd, "total_bytes", (double)sd.total_bytes);
    cJSON_AddNumberToObject(jsd, "used_bytes", (double)sd.used_bytes);
    cJSON_AddNumberToObject(jsd, "free_bytes", (double)sd.free_bytes);
    cJSON_AddItemToObject(root, "storage", jsd);

    cJSON *jled = cJSON_CreateObject();
    cJSON_AddBoolToObject(jled, "enabled", led.enabled);
    cJSON_AddStringToObject(jled, "status", LedManager::status_to_string(led.status));
    cJSON_AddNumberToObject(jled, "r", led.r);
    cJSON_AddNumberToObject(jled, "g", led.g);
    cJSON_AddNumberToObject(jled, "b", led.b);
    cJSON_AddNumberToObject(jled, "brightness", led.brightness);
    cJSON_AddItemToObject(root, "led", jled);

    cJSON *jtft = cJSON_CreateObject();
    cJSON_AddBoolToObject(jtft, "supported", tftm.supported);
    cJSON_AddBoolToObject(jtft, "initialized", tftm.initialized);
    cJSON_AddBoolToObject(jtft, "enabled", tftc.enabled);
    cJSON_AddBoolToObject(jtft, "rendering", tftm.rendering);
    cJSON_AddBoolToObject(jtft, "streaming_camera", tftm.streaming_camera);
    cJSON_AddStringToObject(jtft, "controller", TftManager::controller_to_string(tftc.controller));
    cJSON_AddStringToObject(jtft, "mode", TftManager::mode_to_string(tftc.mode));
    cJSON_AddNumberToObject(jtft, "spi_freq_mhz", tftc.spi_freq_mhz);
    cJSON_AddNumberToObject(jtft, "width", tftm.width);
    cJSON_AddNumberToObject(jtft, "height", tftm.height);
    cJSON_AddNumberToObject(jtft, "fps_current", tftm.fps_current);
    cJSON_AddNumberToObject(jtft, "fps_avg", tftm.fps_avg);
    cJSON_AddNumberToObject(jtft, "fps_min", tftm.fps_min);
    cJSON_AddNumberToObject(jtft, "fps_max", tftm.fps_max);
    cJSON_AddNumberToObject(jtft, "decode_ms", tftm.decode_ms);
    cJSON_AddNumberToObject(jtft, "spi_ms", tftm.spi_ms);
    cJSON_AddNumberToObject(jtft, "render_ms", tftm.render_ms);
    cJSON_AddNumberToObject(jtft, "frames_rendered", (double)tftm.frames_rendered);
    cJSON_AddNumberToObject(jtft, "frames_dropped", (double)tftm.frames_dropped);
    cJSON_AddNumberToObject(jtft, "comm_errors", tftm.comm_errors);
    cJSON_AddNumberToObject(jtft, "dma_free_bytes", (double)tftm.dma_free_bytes);
    cJSON_AddItemToObject(root, "tft", jtft);

    return send_json(req, "200 OK", root);
}

// ----------------------------------------------------------------------------
// Camera Endpoints
// ----------------------------------------------------------------------------
static esp_err_t get_api_camera(httpd_req_t *req) {
    SecurityManager::AuthResult auth;
    if (!require_auth(req, auth, false)) return ESP_OK;
    return send_json(req, "200 OK", camera_settings_to_json(CameraManager::get_settings()));
}

static esp_err_t patch_api_camera(httpd_req_t *req) {
    SecurityManager::AuthResult auth;
    if (!require_auth(req, auth, true)) return ESP_OK;

    cJSON *body = read_json_body(req, 2048);
    if (!body) return send_error(req, "400 Bad Request", "Invalid JSON body");

    cJSON *restore = cJSON_GetObjectItem(body, "restore_defaults");
    cJSON *preset  = cJSON_GetObjectItem(body, "preset");

    if (cJSON_IsBool(restore) && cJSON_IsTrue(restore)) {
        CameraManager::restore_defaults(true);
    } else if (cJSON_IsString(preset)) {
        if (CameraManager::apply_preset(preset->valuestring, true) != ESP_OK) {
            cJSON_Delete(body);
            return send_error(req, "400 Bad Request", "Unknown preset (use performance, balanced, high_quality)");
        }
    } else {
        auto cfg = CameraManager::get_settings();
        patch_camera_settings_from_json(cfg, body);
        bool persist = true;
        cJSON *p = cJSON_GetObjectItem(body, "persist");
        if (cJSON_IsBool(p)) persist = cJSON_IsTrue(p);
        CameraManager::apply_settings(cfg, persist);
    }

    cJSON_Delete(body);
    return send_json(req, "200 OK", camera_settings_to_json(CameraManager::get_settings()));
}

static esp_err_t get_api_camera_capabilities(httpd_req_t *req) {
    SecurityManager::AuthResult auth;
    if (!require_auth(req, auth, false)) return ESP_OK;
    std::string json = CameraManager::get_capabilities_json();
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, json.c_str());
}

static esp_err_t get_api_camera_diagnostics(httpd_req_t *req) {
    SecurityManager::AuthResult auth;
    if (!require_auth(req, auth, false)) return ESP_OK;
    std::string json = CameraManager::run_diagnostics_json();
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, json.c_str());
}

static esp_err_t get_api_gpio_diagnostics(httpd_req_t *req) {
    SecurityManager::AuthResult auth;
    if (!require_auth(req, auth, false)) return ESP_OK;
    std::string json = GpioDiagnostics::run_full_diagnostics_json();
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, json.c_str());
}

// ----------------------------------------------------------------------------
// Wi-Fi Endpoints
// ----------------------------------------------------------------------------
static esp_err_t post_api_camera_autofocus(httpd_req_t *req) {
    SecurityManager::AuthResult auth;
    if (!require_auth(req, auth, true)) return ESP_OK;
    esp_err_t err = CameraManager::trigger_autofocus();
    cJSON *resp = cJSON_CreateObject();
    cJSON_AddBoolToObject(resp, "ok", err == ESP_OK);
    cJSON_AddStringToObject(resp, "message",
        err == ESP_OK ? "Autofoco acionado" : "Modulo de lente sem suporte a autofoco VCM");
    return send_json(req, err == ESP_OK ? "200 OK" : "200 OK", resp);
}

static esp_err_t get_api_wifi_scan(httpd_req_t *req) {
    SecurityManager::AuthResult auth;
    if (!require_auth(req, auth, false)) return ESP_OK;

    auto nets = WifiManager::scan_networks();
    cJSON *root = cJSON_CreateObject();
    cJSON *arr = cJSON_CreateArray();
    for (const auto &n : nets) {
        cJSON *item = cJSON_CreateObject();
        cJSON_AddStringToObject(item, "ssid", n.ssid.c_str());
        cJSON_AddNumberToObject(item, "rssi", n.rssi);
        cJSON_AddNumberToObject(item, "channel", n.channel);
        cJSON_AddBoolToObject(item, "encrypted", n.encrypted);
        cJSON_AddItemToArray(arr, item);
    }
    cJSON_AddItemToObject(root, "networks", arr);
    return send_json(req, "200 OK", root);
}

static esp_err_t post_api_wifi_config(httpd_req_t *req) {
    SecurityManager::AuthResult auth;
    if (!require_auth(req, auth, true)) return ESP_OK;
    if (!SecurityManager::check_rate_limit(false)) {
        return send_error(req, "429 Too Many Requests", "Rate limit exceeded");
    }

    cJSON *body = read_json_body(req, 2048);
    if (!body) return send_error(req, "400 Bad Request", "Invalid JSON body");

    auto get_str = [&](const char *k) -> std::string {
        cJSON *v = cJSON_GetObjectItem(body, k);
        return cJSON_IsString(v) ? std::string(v->valuestring) : std::string();
    };

    std::string ssid = get_str("ssid");
    std::string hostname = get_str("hostname");
    std::string ntp = get_str("ntp_server");
    std::string tz = get_str("timezone");

    if (ssid.empty()) {
        // Only updating hostname / NTP / timezone
        WifiManager::update_time_and_host(hostname, ntp, tz);
        cJSON_Delete(body);
        cJSON *resp = cJSON_CreateObject();
        cJSON_AddBoolToObject(resp, "ok", true);
        cJSON_AddStringToObject(resp, "message", "Hostname & NTP settings updated");
        return send_json(req, "200 OK", resp);
    }

    WifiManager::NetworkConfig cfg = WifiManager::get_config_redacted();
    cfg.ssid = ssid;
    cfg.password = get_str("password");
    cJSON *st = cJSON_GetObjectItem(body, "use_static_ip");
    if (cJSON_IsBool(st)) cfg.use_static_ip = cJSON_IsTrue(st);
    if (!get_str("static_ip").empty()) cfg.static_ip = get_str("static_ip");
    if (!get_str("gateway").empty())   cfg.gateway   = get_str("gateway");
    if (!get_str("netmask").empty())   cfg.netmask   = get_str("netmask");
    if (!get_str("dns").empty())       cfg.dns       = get_str("dns");
    if (!hostname.empty())             cfg.hostname  = hostname;
    if (!ntp.empty())                  cfg.ntp_server = ntp;
    if (!tz.empty())                   cfg.timezone  = tz;
    cJSON_Delete(body);

    std::string err_msg;
    esp_err_t err = WifiManager::apply_config(cfg, true, err_msg);
    if (err != ESP_OK) {
        return send_error(req, "400 Bad Request", err_msg.c_str());
    }

    auto wst = WifiManager::get_status();
    cJSON *resp = cJSON_CreateObject();
    cJSON_AddBoolToObject(resp, "ok", true);
    cJSON_AddStringToObject(resp, "ip", wst.ip.c_str());
    cJSON_AddStringToObject(resp, "hostname", wst.hostname.c_str());
    cJSON_AddStringToObject(resp, "message", "Wi-Fi connected and saved");
    return send_json(req, "200 OK", resp);
}

// ----------------------------------------------------------------------------
// Gallery Endpoints
// ----------------------------------------------------------------------------
static esp_err_t get_api_gallery(httpd_req_t *req) {
    SecurityManager::AuthResult auth;
    if (!require_auth(req, auth, false)) return ESP_OK;

    auto info = StorageManager::get_info();
    auto files = StorageManager::list_photos();

    cJSON *root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "mounted", info.mounted);
    cJSON_AddNumberToObject(root, "total_bytes", (double)info.total_bytes);
    cJSON_AddNumberToObject(root, "used_bytes", (double)info.used_bytes);
    cJSON_AddNumberToObject(root, "free_bytes", (double)info.free_bytes);

    cJSON *arr = cJSON_CreateArray();
    for (const auto &f : files) {
        cJSON *item = cJSON_CreateObject();
        cJSON_AddStringToObject(item, "name", f.name.c_str());
        cJSON_AddNumberToObject(item, "size", (double)f.size_bytes);
        cJSON_AddNumberToObject(item, "mtime", (double)f.mtime);
        std::string url = std::string("/api/gallery/download?file=") + f.name;
        cJSON_AddStringToObject(item, "url", url.c_str());
        cJSON_AddItemToArray(arr, item);
    }
    cJSON_AddItemToObject(root, "photos", arr);
    return send_json(req, "200 OK", root);
}

static esp_err_t post_api_gallery_capture(httpd_req_t *req) {
    SecurityManager::AuthResult auth;
    if (!require_auth(req, auth, true)) return ESP_OK;

    if (!CameraManager::is_ready()) {
        return send_error(req, "503 Service Unavailable", "Camera not initialized");
    }

    if (!StorageManager::is_mounted()) {
        cJSON *resp = cJSON_CreateObject();
        cJSON_AddBoolToObject(resp, "ok", false);
        cJSON_AddBoolToObject(resp, "mounted", false);
        cJSON_AddStringToObject(resp, "fallback_url", "/capture?download=1");
        cJSON_AddStringToObject(resp, "message", "No microSD detected; use browser download fallback");
        return send_json(req, "200 OK", resp);
    }

    uint8_t *jpg = nullptr;
    size_t len = 0;
    esp_err_t err = CameraManager::capture_photo_jpeg(&jpg, &len, nullptr);
    if (err != ESP_OK || !jpg) {
        return send_error(req, "500 Internal Server Error", "Failed to capture photo");
    }

    std::string fname;
    FrameHub::store_last_photo(jpg, len);
    err = StorageManager::save_photo(jpg, len, fname);
    free(jpg);
    if (err != ESP_OK) {
        return send_error(req, "500 Internal Server Error", "Failed to save photo to microSD");
    }

    cJSON *resp = cJSON_CreateObject();
    cJSON_AddBoolToObject(resp, "ok", true);
    cJSON_AddBoolToObject(resp, "mounted", true);
    cJSON_AddStringToObject(resp, "name", fname.c_str());
    cJSON_AddNumberToObject(resp, "size", (double)len);
    std::string url = std::string("/api/gallery/download?file=") + fname;
    cJSON_AddStringToObject(resp, "url", url.c_str());
    return send_json(req, "201 Created", resp);
}

static esp_err_t get_api_gallery_download(httpd_req_t *req) {
    SecurityManager::AuthResult auth;
    if (!require_auth(req, auth, false)) return ESP_OK;

    char fname[128] = {};
    if (!get_query_param(req, "file", fname, sizeof(fname))) {
        return send_error(req, "400 Bad Request", "Missing file query parameter");
    }
    url_decode_inplace(fname);

    std::string full_path;
    if (!StorageManager::resolve_photo_path(fname, full_path)) {
        return send_error(req, "400 Bad Request", "Invalid filename");
    }

    FILE *f = fopen(full_path.c_str(), "rb");
    if (!f) {
        return send_error(req, "404 Not Found", "Photo not found");
    }

    httpd_resp_set_type(req, "image/jpeg");
    char dl[8] = {};
    if (get_query_param(req, "download", dl, sizeof(dl)) && strcmp(dl, "1") == 0) {
        char disp[160];
        snprintf(disp, sizeof(disp), "attachment; filename=\"%s\"", fname);
        httpd_resp_set_hdr(req, "Content-Disposition", disp);
    } else {
        httpd_resp_set_hdr(req, "Cache-Control", "private, max-age=300");
    }

    char *buf = static_cast<char *>(malloc(4096));
    if (!buf) {
        fclose(f);
        return send_error(req, "500 Internal Server Error", "Out of memory");
    }

    size_t n = 0;
    esp_err_t err = ESP_OK;
    while ((n = fread(buf, 1, 4096, f)) > 0) {
        err = httpd_resp_send_chunk(req, buf, n);
        if (err != ESP_OK) break;
    }
    free(buf);
    fclose(f);
    httpd_resp_send_chunk(req, nullptr, 0);
    return err;
}

static esp_err_t delete_api_gallery(httpd_req_t *req) {
    SecurityManager::AuthResult auth;
    if (!require_auth(req, auth, true)) return ESP_OK;

    char fname[128] = {};
    if (!get_query_param(req, "file", fname, sizeof(fname))) {
        return send_error(req, "400 Bad Request", "Missing file parameter");
    }
    url_decode_inplace(fname);

    esp_err_t err = StorageManager::delete_photo(fname);
    if (err == ESP_ERR_INVALID_ARG) {
        return send_error(req, "400 Bad Request", "Invalid filename");
    }
    if (err != ESP_OK) {
        return send_error(req, "404 Not Found", "Photo not found");
    }

    cJSON *resp = cJSON_CreateObject();
    cJSON_AddBoolToObject(resp, "ok", true);
    cJSON_AddStringToObject(resp, "deleted", fname);
    return send_json(req, "200 OK", resp);
}

// ----------------------------------------------------------------------------
// Logs, Admin, Config Export/Import, OTA, LED Endpoints
// ----------------------------------------------------------------------------
static esp_err_t get_api_logs(httpd_req_t *req) {
    SecurityManager::AuthResult auth;
    if (!require_auth(req, auth, false)) return ESP_OK;

    char level[16] = "ALL";
    char limit_s[16] = "120";
    get_query_param(req, "level", level, sizeof(level));
    get_query_param(req, "limit", limit_s, sizeof(limit_s));
    int limit = atoi(limit_s);
    if (limit <= 0 || limit > 200) limit = 120;

    std::string logs = LogManager::get_logs(level, static_cast<size_t>(limit));
    cJSON *resp = cJSON_CreateObject();
    cJSON_AddStringToObject(resp, "level", level);
    cJSON_AddStringToObject(resp, "logs", logs.c_str());
    return send_json(req, "200 OK", resp);
}

static void delayed_reboot_task(void *) {
    vTaskDelay(pdMS_TO_TICKS(1000));
    esp_restart();
}

static esp_err_t post_api_reboot(httpd_req_t *req) {
    SecurityManager::AuthResult auth;
    if (!require_auth(req, auth, true)) return ESP_OK;
    if (!SecurityManager::check_rate_limit(false)) {
        return send_error(req, "429 Too Many Requests", "Rate limit exceeded");
    }

    ESP_LOGW(TAG, "Reboot requested via REST API");
    cJSON *resp = cJSON_CreateObject();
    cJSON_AddBoolToObject(resp, "ok", true);
    cJSON_AddStringToObject(resp, "message", "Device rebooting...");
    send_json(req, "200 OK", resp);
    xTaskCreatePinnedToCore(delayed_reboot_task, "reboot", 2048, nullptr, 5, nullptr, 0);
    return ESP_OK;
}

static esp_err_t post_api_reset(httpd_req_t *req) {
    SecurityManager::AuthResult auth;
    if (!require_auth(req, auth, true)) return ESP_OK;
    if (!SecurityManager::check_rate_limit(false)) {
        return send_error(req, "429 Too Many Requests", "Rate limit exceeded");
    }

    ESP_LOGW(TAG, "Factory reset requested via REST API");
    CameraManager::factory_reset();
    TftManager::factory_reset();
    WifiManager::factory_reset();
    SecurityManager::factory_reset();

    cJSON *resp = cJSON_CreateObject();
    cJSON_AddBoolToObject(resp, "ok", true);
    cJSON_AddStringToObject(resp, "message", "Factory defaults restored. Device rebooting...");
    send_json(req, "200 OK", resp);
    xTaskCreatePinnedToCore(delayed_reboot_task, "reset_reboot", 2048, nullptr, 5, nullptr, 0);
    return ESP_OK;
}

static esp_err_t post_api_ota(httpd_req_t *req) {
    SecurityManager::AuthResult auth;
    if (!require_auth(req, auth, true)) return ESP_OK;
    if (!SecurityManager::check_rate_limit(false)) {
        return send_error(req, "429 Too Many Requests", "Rate limit exceeded");
    }

    std::string msg;
    esp_err_t err = OtaManager::handle_upload(req, msg);
    if (err != ESP_OK) {
        return send_error(req, "400 Bad Request", msg.c_str());
    }

    cJSON *resp = cJSON_CreateObject();
    cJSON_AddBoolToObject(resp, "ok", true);
    cJSON_AddStringToObject(resp, "message", msg.c_str());
    return send_json(req, "200 OK", resp);
}

static esp_err_t post_api_led(httpd_req_t *req) {
    SecurityManager::AuthResult auth;
    if (!require_auth(req, auth, true)) return ESP_OK;

    cJSON *body = read_json_body(req, 512);
    if (!body) return send_error(req, "400 Bad Request", "Invalid JSON");

    cJSON *en = cJSON_GetObjectItem(body, "enabled");
    if (cJSON_IsBool(en)) {
        LedManager::set_enabled(cJSON_IsTrue(en), true);
    }

    cJSON *mode = cJSON_GetObjectItem(body, "mode");
    if (cJSON_IsString(mode) && strcmp(mode->valuestring, "auto") == 0) {
        LedManager::clear_manual();
    } else if (cJSON_IsString(mode) && strcmp(mode->valuestring, "manual") == 0) {
        int r = 0, g = 255, b = 128, br = 25;
        cJSON *jr = cJSON_GetObjectItem(body, "r");
        cJSON *jg = cJSON_GetObjectItem(body, "g");
        cJSON *jb = cJSON_GetObjectItem(body, "b");
        cJSON *jbr = cJSON_GetObjectItem(body, "brightness");
        if (cJSON_IsNumber(jr))  r  = jr->valueint & 0xFF;
        if (cJSON_IsNumber(jg))  g  = jg->valueint & 0xFF;
        if (cJSON_IsNumber(jb))  b  = jb->valueint & 0xFF;
        if (cJSON_IsNumber(jbr)) br = jbr->valueint;
        LedManager::set_manual_color(r, g, b, br);
    }
    cJSON_Delete(body);

    auto st = LedManager::get_state();
    cJSON *resp = cJSON_CreateObject();
    cJSON_AddBoolToObject(resp, "ok", true);
    cJSON_AddBoolToObject(resp, "enabled", st.enabled);
    cJSON_AddStringToObject(resp, "status", LedManager::status_to_string(st.status));
    return send_json(req, "200 OK", resp);
}

static esp_err_t get_api_config_export(httpd_req_t *req) {
    SecurityManager::AuthResult auth;
    if (!require_auth(req, auth, false)) return ESP_OK;

    auto net = WifiManager::get_config_redacted();
    auto led = LedManager::get_state();

    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "app", APP_NAME);
    cJSON_AddStringToObject(root, "version", APP_VERSION);
    cJSON_AddStringToObject(root, "variant", APP_VARIANT_ID);
    cJSON_AddStringToObject(root, "variant_name", APP_VARIANT_NAME);
    cJSON_AddBoolToObject(root, "tft_supported", TftManager::is_supported());
    cJSON_AddBoolToObject(root, "tft_streaming", TftManager::is_streaming_camera());
    cJSON_AddItemToObject(root, "camera", camera_settings_to_json(CameraManager::get_settings()));

    cJSON *jn = cJSON_CreateObject();
    // Credentials strictly omitted!
    cJSON_AddStringToObject(jn, "hostname", net.hostname.c_str());
    cJSON_AddStringToObject(jn, "ntp_server", net.ntp_server.c_str());
    cJSON_AddStringToObject(jn, "timezone", net.timezone.c_str());
    cJSON_AddBoolToObject(jn, "use_static_ip", net.use_static_ip);
    cJSON_AddStringToObject(jn, "static_ip", net.static_ip.c_str());
    cJSON_AddStringToObject(jn, "gateway", net.gateway.c_str());
    cJSON_AddStringToObject(jn, "netmask", net.netmask.c_str());
    cJSON_AddStringToObject(jn, "dns", net.dns.c_str());
    cJSON_AddItemToObject(root, "network", jn);

    cJSON *jl = cJSON_CreateObject();
    cJSON_AddBoolToObject(jl, "enabled", led.enabled);
    cJSON_AddItemToObject(root, "led", jl);

    httpd_resp_set_hdr(req, "Content-Disposition", "attachment; filename=\"esp32cam-config.json\"");
    return send_json(req, "200 OK", root);
}

static esp_err_t post_api_config_import(httpd_req_t *req) {
    SecurityManager::AuthResult auth;
    if (!require_auth(req, auth, true)) return ESP_OK;
    if (!SecurityManager::check_rate_limit(false)) {
        return send_error(req, "429 Too Many Requests", "Rate limit exceeded");
    }

    cJSON *body = read_json_body(req, 4096);
    if (!body) return send_error(req, "400 Bad Request", "Invalid JSON");

    cJSON *jcam = cJSON_GetObjectItem(body, "camera");
    if (cJSON_IsObject(jcam)) {
        auto cfg = CameraManager::get_settings();
        patch_camera_settings_from_json(cfg, jcam);
        CameraManager::apply_settings(cfg, true);
    }

    cJSON *jnet = cJSON_GetObjectItem(body, "network");
    if (cJSON_IsObject(jnet)) {
        cJSON *h = cJSON_GetObjectItem(jnet, "hostname");
        cJSON *n = cJSON_GetObjectItem(jnet, "ntp_server");
        cJSON *t = cJSON_GetObjectItem(jnet, "timezone");
        WifiManager::update_time_and_host(
            cJSON_IsString(h) ? h->valuestring : "",
            cJSON_IsString(n) ? n->valuestring : "",
            cJSON_IsString(t) ? t->valuestring : ""
        );
    }

    cJSON *jled = cJSON_GetObjectItem(body, "led");
    if (cJSON_IsObject(jled)) {
        cJSON *en = cJSON_GetObjectItem(jled, "enabled");
        if (cJSON_IsBool(en)) LedManager::set_enabled(cJSON_IsTrue(en), true);
    }

    cJSON_Delete(body);
    cJSON *resp = cJSON_CreateObject();
    cJSON_AddBoolToObject(resp, "ok", true);
    cJSON_AddStringToObject(resp, "message", "Configuration imported successfully");
    return send_json(req, "200 OK", resp);
}

// ----------------------------------------------------------------------------
// TFT Display Endpoints (v1.1.0)
// ----------------------------------------------------------------------------
static cJSON *tft_config_to_json(const TftManager::TftConfig &c) {
    cJSON *j = cJSON_CreateObject();
    cJSON_AddBoolToObject(j, "supported", TftManager::is_supported());
    cJSON_AddBoolToObject(j, "enabled", c.enabled);
    cJSON_AddStringToObject(j, "controller", TftManager::controller_to_string(c.controller));
    cJSON_AddStringToObject(j, "mode", TftManager::mode_to_string(c.mode));
    cJSON_AddNumberToObject(j, "rotation", c.rotation);
    cJSON_AddBoolToObject(j, "hmirror", c.hmirror);
    cJSON_AddBoolToObject(j, "vflip", c.vflip);
    cJSON_AddBoolToObject(j, "invert_colors", c.invert_colors);
    cJSON_AddBoolToObject(j, "bgr_order", c.bgr_order);
    cJSON_AddBoolToObject(j, "fill_screen", c.fill_screen);
    cJSON_AddNumberToObject(j, "target_fps", c.target_fps);
    cJSON_AddNumberToObject(j, "spi_freq_mhz", c.spi_freq_mhz);
    cJSON_AddBoolToObject(j, "auto_start", c.auto_start);
    return j;
}

static esp_err_t get_api_tft_status(httpd_req_t *req) {
    SecurityManager::AuthResult auth;
    if (!require_auth(req, auth, false)) return ESP_OK;
    auto c = TftManager::get_config();
    auto m = TftManager::get_metrics();
    cJSON *j = tft_config_to_json(c);
    cJSON_AddBoolToObject(j, "initialized", m.initialized);
    cJSON_AddBoolToObject(j, "rendering", m.rendering);
    cJSON_AddBoolToObject(j, "streaming_camera", m.streaming_camera);
    cJSON_AddNumberToObject(j, "width", m.width);
    cJSON_AddNumberToObject(j, "height", m.height);
    cJSON_AddNumberToObject(j, "fps_current", m.fps_current);
    cJSON_AddBoolToObject(j, "miso_connected", false);
    return send_json(req, "200 OK", j);
}

static esp_err_t get_api_tft_metrics(httpd_req_t *req) {
    SecurityManager::AuthResult auth;
    if (!require_auth(req, auth, false)) return ESP_OK;
    auto m = TftManager::get_metrics();
    auto c = TftManager::get_config();
    cJSON *j = cJSON_CreateObject();
    cJSON_AddBoolToObject(j, "supported", m.supported);
    cJSON_AddBoolToObject(j, "initialized", m.initialized);
    cJSON_AddBoolToObject(j, "rendering", m.rendering);
    cJSON_AddBoolToObject(j, "streaming_camera", m.streaming_camera);
    cJSON_AddStringToObject(j, "controller", TftManager::controller_to_string(c.controller));
    cJSON_AddNumberToObject(j, "spi_freq_mhz", c.spi_freq_mhz);
    cJSON_AddNumberToObject(j, "width", m.width);
    cJSON_AddNumberToObject(j, "height", m.height);
    cJSON_AddNumberToObject(j, "fps_current", m.fps_current);
    cJSON_AddNumberToObject(j, "fps_avg", m.fps_avg);
    cJSON_AddNumberToObject(j, "fps_min", m.fps_min);
    cJSON_AddNumberToObject(j, "fps_max", m.fps_max);
    cJSON_AddNumberToObject(j, "decode_ms", m.decode_ms);
    cJSON_AddNumberToObject(j, "spi_ms", m.spi_ms);
    cJSON_AddNumberToObject(j, "render_ms", m.render_ms);
    cJSON_AddNumberToObject(j, "frames_rendered", (double)m.frames_rendered);
    cJSON_AddNumberToObject(j, "frames_dropped", (double)m.frames_dropped);
    cJSON_AddNumberToObject(j, "comm_errors", m.comm_errors);
    cJSON_AddNumberToObject(j, "dma_free_bytes", (double)m.dma_free_bytes);
    return send_json(req, "200 OK", j);
}

static esp_err_t post_api_tft_enable(httpd_req_t *req) {
    SecurityManager::AuthResult auth;
    if (!require_auth(req, auth, true)) return ESP_OK;
    if (!TftManager::is_supported()) return send_error(req, "400 Bad Request", "TFT disabled in Standard profile");
    TftManager::set_enabled(true, true);
    return send_json(req, "200 OK", tft_config_to_json(TftManager::get_config()));
}

static esp_err_t post_api_tft_disable(httpd_req_t *req) {
    SecurityManager::AuthResult auth;
    if (!require_auth(req, auth, true)) return ESP_OK;
    if (!TftManager::is_supported()) return send_error(req, "400 Bad Request", "TFT disabled in Standard profile");
    TftManager::set_enabled(false, true);
    return send_json(req, "200 OK", tft_config_to_json(TftManager::get_config()));
}

static esp_err_t post_api_tft_stream_start(httpd_req_t *req) {
    SecurityManager::AuthResult auth;
    if (!require_auth(req, auth, true)) return ESP_OK;
    if (!TftManager::is_supported()) return send_error(req, "400 Bad Request", "TFT disabled in Standard profile");
    TftManager::start_camera_stream();
    return send_json(req, "200 OK", tft_config_to_json(TftManager::get_config()));
}

static esp_err_t post_api_tft_stream_stop(httpd_req_t *req) {
    SecurityManager::AuthResult auth;
    if (!require_auth(req, auth, true)) return ESP_OK;
    if (!TftManager::is_supported()) return send_error(req, "400 Bad Request", "TFT disabled in Standard profile");
    TftManager::stop_camera_stream();
    return send_json(req, "200 OK", tft_config_to_json(TftManager::get_config()));
}

static esp_err_t get_api_tft_config(httpd_req_t *req) {
    SecurityManager::AuthResult auth;
    if (!require_auth(req, auth, false)) return ESP_OK;
    return send_json(req, "200 OK", tft_config_to_json(TftManager::get_config()));
}

static esp_err_t post_api_tft_config(httpd_req_t *req) {
    SecurityManager::AuthResult auth;
    if (!require_auth(req, auth, true)) return ESP_OK;
    if (!TftManager::is_supported()) return send_error(req, "400 Bad Request", "TFT disabled in Standard profile");
    cJSON *body = read_json_body(req, 1024);
    if (!body) return send_error(req, "400 Bad Request", "Invalid JSON");

    auto cfg = TftManager::get_config();
    auto get_b = [&](const char *k, bool &dst) {
        cJSON *v = cJSON_GetObjectItem(body, k);
        if (cJSON_IsBool(v)) dst = cJSON_IsTrue(v);
    };
    get_b("enabled", cfg.enabled);
    get_b("hmirror", cfg.hmirror);
    get_b("vflip", cfg.vflip);
    get_b("invert_colors", cfg.invert_colors);
    get_b("bgr_order", cfg.bgr_order);
    get_b("fill_screen", cfg.fill_screen);
    get_b("auto_start", cfg.auto_start);

    cJSON *rot = cJSON_GetObjectItem(body, "rotation");
    if (cJSON_IsNumber(rot)) cfg.rotation = (uint16_t)rot->valueint;
    cJSON *fps = cJSON_GetObjectItem(body, "target_fps");
    if (cJSON_IsNumber(fps)) cfg.target_fps = (uint8_t)fps->valueint;
    cJSON *spi = cJSON_GetObjectItem(body, "spi_freq_mhz");
    if (cJSON_IsNumber(spi)) cfg.spi_freq_mhz = (uint8_t)spi->valueint;

    cJSON *ctrl = cJSON_GetObjectItem(body, "controller");
    if (cJSON_IsString(ctrl)) TftManager::controller_from_string(ctrl->valuestring, cfg.controller);
    cJSON *mode = cJSON_GetObjectItem(body, "mode");
    if (cJSON_IsString(mode)) TftManager::mode_from_string(mode->valuestring, cfg.mode);

    cJSON_Delete(body);
    TftManager::apply_config(cfg, true);
    return send_json(req, "200 OK", tft_config_to_json(TftManager::get_config()));
}

static esp_err_t post_api_tft_mode(httpd_req_t *req) {
    SecurityManager::AuthResult auth;
    if (!require_auth(req, auth, true)) return ESP_OK;
    if (!TftManager::is_supported()) return send_error(req, "400 Bad Request", "TFT disabled in Standard profile");
    cJSON *body = read_json_body(req, 512);
    if (!body) return send_error(req, "400 Bad Request", "Invalid JSON");
    cJSON *m = cJSON_GetObjectItem(body, "mode");
    TftManager::DisplayMode parsed;
    if (!cJSON_IsString(m) || !TftManager::mode_from_string(m->valuestring, parsed)) {
        cJSON_Delete(body);
        return send_error(req, "400 Bad Request", "Invalid display mode");
    }
    cJSON_Delete(body);
    TftManager::set_mode(parsed, true);
    return send_json(req, "200 OK", tft_config_to_json(TftManager::get_config()));
}

static esp_err_t post_api_tft_test(httpd_req_t *req) {
    SecurityManager::AuthResult auth;
    if (!require_auth(req, auth, true)) return ESP_OK;
    if (!TftManager::is_supported()) return send_error(req, "400 Bad Request", "TFT disabled in Standard profile");
    cJSON *body = read_json_body(req, 512);
    if (!body) return send_error(req, "400 Bad Request", "Invalid JSON");
    cJSON *t = cJSON_GetObjectItem(body, "test");
    if (!cJSON_IsString(t)) {
        cJSON_Delete(body);
        return send_error(req, "400 Bad Request", "Missing test name");
    }
    std::string test_name = t->valuestring;
    cJSON_Delete(body);

    std::string res = TftManager::run_test_json(test_name.c_str());
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, res.c_str());
}

static esp_err_t post_api_tft_reset(httpd_req_t *req) {
    SecurityManager::AuthResult auth;
    if (!require_auth(req, auth, true)) return ESP_OK;
    if (!TftManager::is_supported()) return send_error(req, "400 Bad Request", "TFT disabled in Standard profile");
    esp_err_t err = TftManager::reset_display();
    cJSON *resp = cJSON_CreateObject();
    cJSON_AddBoolToObject(resp, "ok", err == ESP_OK);
    cJSON_AddStringToObject(resp, "message", err == ESP_OK ? "TFT reinitialized" : "TFT reset failed");
    return send_json(req, err == ESP_OK ? "200 OK" : "500 Internal Server Error", resp);
}

void register_endpoints(httpd_handle_t server) {
    const httpd_uri_t routes[] = {
        {"/capture",                 HTTP_GET,    get_capture,                 nullptr},
        {"/api/auth/login",          HTTP_POST,   post_auth_login,             nullptr},
        {"/api/auth/logout",         HTTP_POST,   post_auth_logout,            nullptr},
        {"/api/auth/password",       HTTP_POST,   post_auth_password,          nullptr},
        {"/api/status",              HTTP_GET,    get_api_status,              nullptr},
        {"/api/system",              HTTP_GET,    get_api_system,              nullptr},
        {"/api/camera",              HTTP_GET,    get_api_camera,              nullptr},
        {"/api/camera",              HTTP_PATCH,  patch_api_camera,            nullptr},
        {"/api/camera/capabilities", HTTP_GET,    get_api_camera_capabilities, nullptr},
        {"/api/camera/diagnostics",  HTTP_GET,    get_api_camera_diagnostics,  nullptr},
        {"/api/gpio/diagnostics",    HTTP_GET,    get_api_gpio_diagnostics,    nullptr},
        {"/api/camera/autofocus",    HTTP_POST,   post_api_camera_autofocus,   nullptr},
        {"/api/wifi/scan",           HTTP_GET,    get_api_wifi_scan,           nullptr},
        {"/api/wifi/config",         HTTP_POST,   post_api_wifi_config,        nullptr},
        {"/api/gallery",             HTTP_GET,    get_api_gallery,             nullptr},
        {"/api/gallery/capture",     HTTP_POST,   post_api_gallery_capture,    nullptr},
        {"/api/gallery/download",    HTTP_GET,    get_api_gallery_download,    nullptr},
        {"/api/gallery",             HTTP_DELETE, delete_api_gallery,          nullptr},
        {"/api/logs",                HTTP_GET,    get_api_logs,                nullptr},
        {"/api/reboot",              HTTP_POST,   post_api_reboot,             nullptr},
        {"/api/reset",               HTTP_POST,   post_api_reset,              nullptr},
        {"/api/ota",                 HTTP_POST,   post_api_ota,                nullptr},
        {"/api/led",                 HTTP_POST,   post_api_led,                nullptr},
        {"/api/config/export",       HTTP_GET,    get_api_config_export,       nullptr},
        {"/api/config/import",       HTTP_POST,   post_api_config_import,      nullptr},
        {"/api/tft/status",          HTTP_GET,    get_api_tft_status,          nullptr},
        {"/api/tft/enable",          HTTP_POST,   post_api_tft_enable,         nullptr},
        {"/api/tft/disable",         HTTP_POST,   post_api_tft_disable,        nullptr},
        {"/api/tft/stream/start",    HTTP_POST,   post_api_tft_stream_start,   nullptr},
        {"/api/tft/stream/stop",     HTTP_POST,   post_api_tft_stream_stop,    nullptr},
        {"/api/tft/config",          HTTP_GET,    get_api_tft_config,          nullptr},
        {"/api/tft/config",          HTTP_POST,   post_api_tft_config,         nullptr},
        {"/api/tft/mode",            HTTP_POST,   post_api_tft_mode,           nullptr},
        {"/api/tft/test",            HTTP_POST,   post_api_tft_test,           nullptr},
        {"/api/tft/reset",           HTTP_POST,   post_api_tft_reset,          nullptr},
        {"/api/tft/metrics",         HTTP_GET,    get_api_tft_metrics,         nullptr},
    };
    for (const auto &r : routes) {
        httpd_register_uri_handler(server, &r);
    }
    ESP_LOGI(TAG, "Registered %u REST API endpoints", (unsigned)(sizeof(routes) / sizeof(routes[0])));
}

} // namespace ApiServer
