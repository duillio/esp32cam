#pragma once

#include <string>
#include "esp_err.h"
#include "esp_http_server.h"

namespace OtaManager {

// Marks current running OTA image as valid (cancels automatic rollback)
void mark_boot_valid();

// Returns currently running OTA partition label (e.g. "ota_0")
std::string get_running_partition();

// Streams uploaded .bin firmware from HTTP POST request to next OTA partition
esp_err_t handle_upload(httpd_req_t *req, std::string &out_message);

} // namespace OtaManager
