#include "ota_manager.h"
#include "led_manager.h"

#include <string.h>
#include <stdio.h>
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_app_format.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace OtaManager {

static const char *TAG = "ota_mgr";

void mark_boot_valid() {
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t state;
    if (running && esp_ota_get_state_partition(running, &state) == ESP_OK) {
        if (state == ESP_OTA_IMG_PENDING_VERIFY) {
            if (esp_ota_mark_app_valid_cancel_rollback() == ESP_OK) {
                ESP_LOGI(TAG, "OTA image verified and marked valid (rollback cancelled)");
            }
        }
    }
}

std::string get_running_partition() {
    const esp_partition_t *p = esp_ota_get_running_partition();
    return p ? std::string(p->label) : std::string("unknown");
}

static void reboot_task(void *) {
    vTaskDelay(pdMS_TO_TICKS(1500));
    esp_restart();
}

esp_err_t handle_upload(httpd_req_t *req, std::string &out_message) {
    if (!req || req->content_len <= 0) {
        out_message = "Empty firmware payload";
        return ESP_ERR_INVALID_ARG;
    }

    const esp_partition_t *update_part = esp_ota_get_next_update_partition(nullptr);
    if (!update_part) {
        out_message = "No available OTA partition";
        return ESP_ERR_NOT_FOUND;
    }

    if (static_cast<size_t>(req->content_len) > update_part->size) {
        out_message = "Firmware exceeds OTA partition size";
        return ESP_ERR_INVALID_SIZE;
    }

    LedManager::set_status(LedManager::Status::OTA_UPDATE);
    ESP_LOGI(TAG, "Starting OTA update -> partition %s (%d bytes)", update_part->label, req->content_len);

    esp_ota_handle_t ota_handle = 0;
    esp_err_t err = esp_ota_begin(update_part, OTA_WITH_SEQUENTIAL_WRITES, &ota_handle);
    if (err != ESP_OK) {
        out_message = std::string("esp_ota_begin failed: ") + esp_err_to_name(err);
        LedManager::set_status(LedManager::Status::ERROR);
        return err;
    }

    uint8_t *buf = static_cast<uint8_t *>(malloc(4096));
    if (!buf) {
        esp_ota_abort(ota_handle);
        out_message = "Out of memory";
        LedManager::set_status(LedManager::Status::ERROR);
        return ESP_ERR_NO_MEM;
    }

    int remaining = req->content_len;
    bool header_checked = false;
    size_t total_written = 0;

    while (remaining > 0) {
        int to_read = remaining > 4096 ? 4096 : remaining;
        int r = httpd_req_recv(req, reinterpret_cast<char *>(buf), to_read);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) {
            continue;
        }
        if (r <= 0) {
            free(buf);
            esp_ota_abort(ota_handle);
            out_message = "Connection interrupted during OTA upload";
            LedManager::set_status(LedManager::Status::ERROR);
            return ESP_FAIL;
        }

        if (!header_checked) {
            header_checked = true;
            if (r < (int)(sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t) + sizeof(esp_app_desc_t)) ||
                buf[0] != ESP_IMAGE_HEADER_MAGIC) {
                free(buf);
                esp_ota_abort(ota_handle);
                out_message = "Invalid ESP32 firmware image header";
                LedManager::set_status(LedManager::Status::ERROR);
                return ESP_ERR_INVALID_ARG;
            }
            const auto *app_desc = reinterpret_cast<const esp_app_desc_t *>(
                buf + sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t));
            if (app_desc->magic_word != ESP_APP_DESC_MAGIC_WORD) {
                free(buf);
                esp_ota_abort(ota_handle);
                out_message = "Invalid ESP-IDF app descriptor";
                LedManager::set_status(LedManager::Status::ERROR);
                return ESP_ERR_INVALID_ARG;
            }
            ESP_LOGI(TAG, "OTA image validated: project=%s version=%s",
                     app_desc->project_name, app_desc->version);
        }

        err = esp_ota_write(ota_handle, buf, r);
        if (err != ESP_OK) {
            free(buf);
            esp_ota_abort(ota_handle);
            out_message = std::string("esp_ota_write failed: ") + esp_err_to_name(err);
            LedManager::set_status(LedManager::Status::ERROR);
            return err;
        }

        total_written += r;
        remaining -= r;
    }

    free(buf);

    err = esp_ota_end(ota_handle);
    if (err != ESP_OK) {
        out_message = std::string("OTA image validation failed: ") + esp_err_to_name(err);
        LedManager::set_status(LedManager::Status::ERROR);
        return err;
    }

    err = esp_ota_set_boot_partition(update_part);
    if (err != ESP_OK) {
        out_message = std::string("Failed to set boot partition: ") + esp_err_to_name(err);
        LedManager::set_status(LedManager::Status::ERROR);
        return err;
    }

    ESP_LOGI(TAG, "OTA update succeeded (%u bytes written). Rebooting...", (unsigned)total_written);
    out_message = "OTA update successful. Device is rebooting...";
    xTaskCreatePinnedToCore(reboot_task, "ota_reboot", 2048, nullptr, 5, nullptr, 0);
    return ESP_OK;
}

} // namespace OtaManager
