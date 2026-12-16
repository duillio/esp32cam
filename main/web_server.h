#pragma once

#include "esp_err.h"
#include "esp_http_server.h"

namespace WebServer {

esp_err_t start();
void stop();
bool is_running();
httpd_handle_t get_handle();

} // namespace WebServer
