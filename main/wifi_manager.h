#pragma once

#include <stdint.h>
#include <string>
#include <vector>
#include "esp_err.h"

namespace WifiManager {

struct NetworkConfig {
    std::string ssid;
    std::string password;   // Never returned in GET/export
    bool use_static_ip;
    std::string static_ip;
    std::string gateway;
    std::string netmask;
    std::string dns;
    std::string hostname;
    std::string ntp_server;
    std::string timezone;
};

struct ScannedNetwork {
    std::string ssid;
    int8_t rssi;
    uint8_t channel;
    bool encrypted;
};

struct WifiStatus {
    bool sta_connected;
    bool ap_active;
    std::string ssid;
    std::string ip;
    std::string ap_ip;
    std::string mac;
    std::string hostname;
    int8_t rssi;
    uint32_t reconnect_count;
};

esp_err_t init();
WifiStatus get_status();
NetworkConfig get_config_redacted(); // password field empty

// Scans nearby 2.4 GHz Wi-Fi networks
std::vector<ScannedNetwork> scan_networks();

// Validates & applies new Wi-Fi/network config; tests STA connection if SSID provided
esp_err_t apply_config(const NetworkConfig &cfg, bool keep_existing_password_if_empty, std::string &out_error);

// Updates only NTP/timezone/hostname without reconnecting Wi-Fi
esp_err_t update_time_and_host(const std::string &hostname, const std::string &ntp_server, const std::string &timezone);

esp_err_t factory_reset();

} // namespace WifiManager
