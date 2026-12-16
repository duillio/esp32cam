#include "frame_hub.h"
#include "camera_manager.h"

#include <string.h>
#include <atomic>
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "freertos/event_groups.h"

namespace FrameHub {

static const char *TAG = "frame_hub";
static constexpr size_t MAX_HUB_FRAME_BYTES = 512 * 1024; // 512 KB in PSRAM (handles up to UXGA JPEG)
static constexpr EventBits_t BIT_NEW_FRAME  = BIT0;
static constexpr EventBits_t BIT_ACTIVE     = BIT1;

static SemaphoreHandle_t s_mutex = nullptr;
static EventGroupHandle_t s_events = nullptr;

static uint8_t *s_frame_buf = nullptr;
static size_t s_frame_len = 0;
static uint16_t s_frame_w = 0;
static uint16_t s_frame_h = 0;
static int64_t s_frame_ts_us = 0;
static uint32_t s_frame_seq = 0;

static uint8_t *s_last_photo_buf = nullptr;
static size_t s_last_photo_len = 0;

static std::atomic<int> s_web_consumers{0};
static std::atomic<bool> s_tft_active{false};

static void capture_task(void *) {
    ESP_LOGI(TAG, "Central frame capture task started on Core 1");
    int64_t last_cap_us = esp_timer_get_time();

    while (true) {
        if (s_web_consumers <= 0 && !s_tft_active) {
            xEventGroupWaitBits(s_events, BIT_ACTIVE, pdFALSE, pdFALSE, pdMS_TO_TICKS(500));
            last_cap_us = esp_timer_get_time();
            continue;
        }

        if (!CameraManager::is_ready()) {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }

        camera_fb_t *fb = CameraManager::capture_frame();
        if (!fb) {
            vTaskDelay(pdMS_TO_TICKS(25));
            continue;
        }

        // Validate JPEG SOI marker before publishing to Web + TFT consumers
        bool valid_jpg = (fb->len >= 4 && fb->len <= MAX_HUB_FRAME_BYTES &&
                          fb->buf[0] == 0xFF && fb->buf[1] == 0xD8);

        if (valid_jpg && s_frame_buf) {
            if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
                memcpy(s_frame_buf, fb->buf, fb->len);
                s_frame_len   = fb->len;
                s_frame_w     = fb->width;
                s_frame_h     = fb->height;
                s_frame_ts_us = esp_timer_get_time();
                s_frame_seq++;
                xSemaphoreGive(s_mutex);
                xEventGroupSetBits(s_events, BIT_NEW_FRAME);
            }
            int64_t now_us = esp_timer_get_time();
            int64_t dt_us = now_us - last_cap_us;
            last_cap_us = now_us;
            if (dt_us > 0) {
                CameraManager::record_stream_frame(dt_us);
            }
        }

        CameraManager::return_fb(fb);
        vTaskDelay(pdMS_TO_TICKS(5)); // Yield for watchdog & Wi-Fi/SPI DMA
    }
}

esp_err_t init() {
    if (s_mutex) return ESP_OK;
    s_mutex  = xSemaphoreCreateMutex();
    s_events = xEventGroupCreate();

    s_frame_buf = static_cast<uint8_t *>(heap_caps_malloc(MAX_HUB_FRAME_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!s_frame_buf) {
        ESP_LOGE(TAG, "Failed to allocate %u byte frame hub buffer in PSRAM", (unsigned)MAX_HUB_FRAME_BYTES);
        return ESP_ERR_NO_MEM;
    }

    xTaskCreatePinnedToCore(capture_task, "frame_hub", 4096, nullptr, 5, nullptr, 1);
    ESP_LOGI(TAG, "Central FrameHub initialized (%u KB PSRAM shared buffer)", (unsigned)(MAX_HUB_FRAME_BYTES / 1024));
    return ESP_OK;
}

static void update_active_bit() {
    if (!s_events) return;
    if (s_web_consumers > 0 || s_tft_active) {
        xEventGroupSetBits(s_events, BIT_ACTIVE);
    } else {
        xEventGroupClearBits(s_events, BIT_ACTIVE);
    }
}

void web_consumer_enter() {
    s_web_consumers++;
    update_active_bit();
}

void web_consumer_exit() {
    if (s_web_consumers > 0) s_web_consumers--;
    update_active_bit();
}

void tft_consumer_set_active(bool active) {
    s_tft_active = active;
    update_active_bit();
}

bool is_capture_active() {
    return (s_web_consumers > 0) || s_tft_active;
}

bool wait_next_frame(uint32_t &last_seq,
                     uint8_t *dst_buf, size_t dst_cap,
                     size_t &out_len, uint16_t &out_width, uint16_t &out_height,
                     int64_t &out_ts_us, uint32_t timeout_ms) {
    if (!s_mutex || !s_events || !dst_buf || dst_cap == 0) return false;

    int64_t deadline_us = esp_timer_get_time() + static_cast<int64_t>(timeout_ms) * 1000LL;
    while (true) {
        if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(40)) == pdTRUE) {
            if (s_frame_seq != last_seq && s_frame_len > 0 && s_frame_len <= dst_cap) {
                memcpy(dst_buf, s_frame_buf, s_frame_len);
                out_len    = s_frame_len;
                out_width  = s_frame_w;
                out_height = s_frame_h;
                out_ts_us  = s_frame_ts_us;
                last_seq   = s_frame_seq;
                xSemaphoreGive(s_mutex);
                return true;
            }
            xSemaphoreGive(s_mutex);
        }

        int64_t rem_ms = (deadline_us - esp_timer_get_time()) / 1000LL;
        if (rem_ms <= 0) return false;
        xEventGroupWaitBits(s_events, BIT_NEW_FRAME, pdTRUE, pdFALSE,
                            pdMS_TO_TICKS(rem_ms > 40 ? 40 : (uint32_t)rem_ms));
    }
}

void store_last_photo(const uint8_t *jpg, size_t len) {
    if (!s_mutex || !jpg || len == 0 || len > MAX_HUB_FRAME_BYTES) return;
    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        if (!s_last_photo_buf) {
            s_last_photo_buf = static_cast<uint8_t *>(heap_caps_malloc(MAX_HUB_FRAME_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        }
        if (s_last_photo_buf) {
            memcpy(s_last_photo_buf, jpg, len);
            s_last_photo_len = len;
        }
        xSemaphoreGive(s_mutex);
    }
}

bool copy_last_photo(uint8_t *dst_buf, size_t dst_cap, size_t &out_len) {
    if (!s_mutex || !dst_buf) return false;
    bool ok = false;
    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        if (s_last_photo_buf && s_last_photo_len > 0 && s_last_photo_len <= dst_cap) {
            memcpy(dst_buf, s_last_photo_buf, s_last_photo_len);
            out_len = s_last_photo_len;
            ok = true;
        }
        xSemaphoreGive(s_mutex);
    }
    return ok;
}

bool has_last_photo() {
    return s_last_photo_buf != nullptr && s_last_photo_len > 0;
}

} // namespace FrameHub
