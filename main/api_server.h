#pragma once

#include "esp_http_server.h"

namespace ApiServer {

void register_endpoints(httpd_handle_t server);

} // namespace ApiServer
