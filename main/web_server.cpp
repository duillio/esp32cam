#include "web_server.h"
#include "api_server.h"
#include "board_config.h"
#include "camera_manager.h"
#include "security_manager.h"
#include "wifi_manager.h"

#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

// Embedded gzipped web assets (generated at build time from ../web/)
extern const uint8_t index_html_gz_start[] asm("_binary_index_html_gz_start");
extern const uint8_t index_html_gz_end[]   asm("_binary_index_html_gz_end");
extern const uint8_t style_css_gz_start[]  asm("_binary_style_css_gz_start");
extern const uint8_t style_css_gz_end[]    asm("_binary_style_css_gz_end");
extern const uint8_t app_js_gz_start[]     asm("_binary_app_js_gz_start");
extern const uint8_t app_js_gz_end[]       asm("_binary_app_js_gz_end");

namespace WebServer {

static const char *TAG = "web_srv";
static httpd_handle_t s_server = nullptr;

static void add_security_headers(httpd_req_t *req) {
    httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
    httpd_resp_set_hdr(req, "X-Frame-Options", "SAMEORIGIN");
    httpd_resp_set_hdr(req, "Referrer-Policy", "same-origin");
}

static esp_err_t send_embedded_gz(httpd_req_t *req, const uint8_t *start, const uint8_t *end,
                                  const char *content_type, bool cacheable) {
    add_security_headers(req);
    httpd_resp_set_type(req, content_type);
    httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
    if (cacheable) {
        httpd_resp_set_hdr(req, "Cache-Control", "public, max-age=3600");
    } else {
        httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    }
    size_t len = static_cast<size_t>(end - start);
    return httpd_resp_send(req, reinterpret_cast<const char *>(start), len);
}

static esp_err_t index_handler(httpd_req_t *req) {
    return send_embedded_gz(req, index_html_gz_start, index_html_gz_end, "text/html; charset=utf-8", false);
}

static esp_err_t style_handler(httpd_req_t *req) {
    return send_embedded_gz(req, style_css_gz_start, style_css_gz_end, "text/css; charset=utf-8", true);
}

static esp_err_t app_js_handler(httpd_req_t *req) {
    return send_embedded_gz(req, app_js_gz_start, app_js_gz_end, "application/javascript; charset=utf-8", true);
}

static esp_err_t captive_redirect_handler(httpd_req_t *req) {
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "http://" APP_AP_IP "/");
    return httpd_resp_send(req, nullptr, 0);
}

// ============================================================================
// Asynchronous Non-Blocking MJPEG Streaming (/stream)
// ============================================================================
static constexpr const char *STREAM_CONTENT_TYPE = "multipart/x-mixed-replace;boundary=esp32camframe";
static constexpr const char *STREAM_BOUNDARY     = "\r\n--esp32camframe\r\n";
static constexpr const char *STREAM_PART_FMT     = "Content-Type: image/jpeg\r\nContent-Length: %u\r\nX-Timestamp: %lld\r\n\r\n";

static void mjpeg_stream_task(void *arg) {
    httpd_req_t *req = static_cast<httpd_req_t *>(arg);
    CameraManager::stream_client_enter();
    ESP_LOGI(TAG, "MJPEG stream client connected (active=%d)", CameraManager::get_stream_client_count());

    httpd_resp_set_type(req, STREAM_CONTENT_TYPE);
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache, no-store, must-revalidate");
    httpd_resp_set_hdr(req, "Pragma", "no-cache");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");

    char part_hdr[128];
    int64_t last_frame_us = esp_timer_get_time();

    while (s_server != nullptr) {
        camera_fb_t *fb = CameraManager::capture_frame();
        if (!fb) {
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }

        int64_t now_us = esp_timer_get_time();
        int hlen = snprintf(part_hdr, sizeof(part_hdr), STREAM_PART_FMT,
                            (unsigned)fb->len, (long long)(now_us / 1000));

        esp_err_t res = httpd_resp_send_chunk(req, STREAM_BOUNDARY, strlen(STREAM_BOUNDARY));
        if (res == ESP_OK) {
            res = httpd_resp_send_chunk(req, part_hdr, hlen);
        }
        if (res == ESP_OK) {
            res = httpd_resp_send_chunk(req, reinterpret_cast<const char *>(fb->buf), fb->len);
        }

        CameraManager::return_fb(fb);

        if (res != ESP_OK) {
            break; // Client disconnected
        }

        int64_t dt_us = now_us - last_frame_us;
        last_frame_us = now_us;
        if (dt_us > 0) {
            CameraManager::record_stream_frame(dt_us);
        }

        // Yield briefly to feed watchdog and keep Wi-Fi / API responsive
        vTaskDelay(pdMS_TO_TICKS(5));
    }

    httpd_resp_send_chunk(req, nullptr, 0);
    httpd_req_async_handler_complete(req);
    CameraManager::stream_client_exit();
    ESP_LOGI(TAG, "MJPEG stream client disconnected (active=%d)", CameraManager::get_stream_client_count());
    vTaskDelete(nullptr);
}

static esp_err_t stream_handler(httpd_req_t *req) {
    auto auth = SecurityManager::authenticate_request(req);
    if (!auth.authenticated) {
        httpd_resp_set_status(req, "401 Unauthorized");
        httpd_resp_set_hdr(req, "WWW-Authenticate", "Basic realm=\"ESP32CAM\"");
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"error\":\"Authentication required\"}");
    }

    if (!CameraManager::is_ready()) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"error\":\"Camera not initialized\"}");
    }

    if (CameraManager::get_stream_client_count() >= MAX_STREAM_CLIENTS) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"error\":\"Maximum concurrent stream clients reached\"}");
    }

    httpd_req_t *async_req = nullptr;
    esp_err_t err = httpd_req_async_handler_begin(req, &async_req);
    if (err != ESP_OK) {
        httpd_resp_set_status(req, "500 Internal Server Error");
        return httpd_resp_sendstr(req, "{\"error\":\"Failed to start async stream\"}");
    }

    BaseType_t ok = xTaskCreatePinnedToCore(mjpeg_stream_task, "mjpeg_stream", 6144, async_req, 4, nullptr, 1);
    if (ok != pdPASS) {
        httpd_req_async_handler_complete(async_req);
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t start() {
    if (s_server) return ESP_OK;

    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port      = HTTP_SERVER_PORT;
    config.max_uri_handlers = 36;
    config.max_open_sockets = 10;
    config.stack_size       = 8192;
    config.lru_purge_enable = true;
    config.recv_wait_timeout = 10;
    config.send_wait_timeout = 10;
    config.uri_match_fn     = httpd_uri_match_wildcard;

    esp_err_t err = httpd_start(&s_server, &config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to start HTTP server: %s", esp_err_to_name(err));
        return err;
    }

    // Static web UI routes
    const httpd_uri_t ui_routes[] = {
        {"/",                   HTTP_GET, index_handler,            nullptr},
        {"/index.html",         HTTP_GET, index_handler,            nullptr},
        {"/style.css",          HTTP_GET, style_handler,            nullptr},
        {"/app.js",             HTTP_GET, app_js_handler,           nullptr},
        {"/stream",             HTTP_GET, stream_handler,           nullptr},
        // Captive portal probe endpoints
        {"/generate_204",       HTTP_GET, captive_redirect_handler, nullptr},
        {"/hotspot-detect.html",HTTP_GET, captive_redirect_handler, nullptr},
        {"/ncsi.txt",           HTTP_GET, captive_redirect_handler, nullptr},
        {"/connecttest.txt",    HTTP_GET, captive_redirect_handler, nullptr},
    };
    for (const auto &r : ui_routes) {
        httpd_register_uri_handler(s_server, &r);
    }

    // Register all REST API & /capture endpoints
    ApiServer::register_endpoints(s_server);

    ESP_LOGI(TAG, "HTTP server started on port %d (async MJPEG + REST API + embedded UI)", HTTP_SERVER_PORT);
    return ESP_OK;
}

void stop() {
    if (s_server) {
        httpd_stop(s_server);
        s_server = nullptr;
    }
}

bool is_running() {
    return s_server != nullptr;
}

httpd_handle_t get_handle() {
    return s_server;
}

} // namespace WebServer
