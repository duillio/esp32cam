# Compress web UI assets into build directory before embedding into firmware
set(WEB_SRC_DIR "${CMAKE_CURRENT_LIST_DIR}/../web")
set(WEB_GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/web_gz")
file(MAKE_DIRECTORY "${WEB_GEN_DIR}")

find_package(Python3 REQUIRED COMPONENTS Interpreter)
execute_process(
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/../scripts/compress_web.py"
            "${WEB_SRC_DIR}" "${WEB_GEN_DIR}"
    RESULT_VARIABLE WEB_COMPRESS_RES
)
if(NOT WEB_COMPRESS_RES EQUAL 0)
    message(FATAL_ERROR "Failed to gzip web assets from ${WEB_SRC_DIR}")
endif()

idf_component_register(
    SRCS
        "main.cpp"
        "log_manager.cpp"
        "led_manager.cpp"
        "security_manager.cpp"
        "camera_manager.cpp"
        "frame_hub.cpp"
        "tft_manager.cpp"
        "gpio_diagnostics.cpp"
        "storage_manager.cpp"
        "wifi_manager.cpp"
        "system_monitor.cpp"
        "ota_manager.cpp"
        "web_server.cpp"
        "api_server.cpp"
    INCLUDE_DIRS
        "."
    EMBED_FILES
        "${WEB_GEN_DIR}/index.html.gz"
        "${WEB_GEN_DIR}/style.css.gz"
        "${WEB_GEN_DIR}/app.js.gz"
    REQUIRES
        nvs_flash
        spi_flash
        esp_http_server
        esp_wifi
        esp_netif
        esp_event
        esp_timer
        esp_psram
        esp_driver_sdmmc
        esp_driver_spi
        esp_driver_tsens
        esp_lcd
        fatfs
        app_update
        mbedtls
        espressif__cjson
        espressif__esp32-camera
        espressif__esp_jpeg
        espressif__mdns
        espressif__led_strip
)
