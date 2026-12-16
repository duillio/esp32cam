#include "wifi_manager.h"
#include "board_config.h"
#include "security_manager.h"
#include "led_manager.h"

#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "esp_log.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_mac.h"
#include "esp_sntp.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "mdns.h"
#include "lwip/sockets.h"
#include "lwip/inet.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

namespace WifiManager {

static const char *TAG = "wifi_mgr";
static const char *NVS_NS = "net_cfg";

static constexpr EventBits_t BIT_STA_CONNECTED = BIT0;
static constexpr EventBits_t BIT_STA_FAIL      = BIT1;

static esp_netif_t *s_sta_netif = nullptr;
static esp_netif_t *s_ap_netif  = nullptr;
static EventGroupHandle_t s_events = nullptr;
static SemaphoreHandle_t s_mutex = nullptr;

static NetworkConfig s_cfg = {};
static WifiStatus s_status = {};
static int s_retry_count = 0;
static bool s_mdns_started = false;
static bool s_sntp_started = false;
static volatile bool s_dns_running = false;
static TaskHandle_t s_dns_task = nullptr;

static std::string read_nvs_str(nvs_handle_t h, const char *key, const char *def_val) {
    size_t len = 0;
    if (nvs_get_str(h, key, nullptr, &len) == ESP_OK && len > 0 && len < 128) {
        std::string s(len - 1, '\0');
        if (nvs_get_str(h, key, &s[0], &len) == ESP_OK) {
            return s;
        }
    }
    return def_val ? std::string(def_val) : std::string();
}

static void load_config() {
    s_cfg = {};
    s_cfg.hostname   = APP_DEFAULT_HOSTNAME;
    s_cfg.ntp_server = DEFAULT_NTP_SERVER;
    s_cfg.timezone   = DEFAULT_TIMEZONE;
    s_cfg.netmask    = "255.255.255.0";
    s_cfg.dns        = "8.8.8.8";

    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        s_cfg.ssid       = read_nvs_str(h, "ssid", "");
        s_cfg.password   = read_nvs_str(h, "pass", "");
        uint8_t st = 0;
        if (nvs_get_u8(h, "static", &st) == ESP_OK) s_cfg.use_static_ip = (st != 0);
        s_cfg.static_ip  = read_nvs_str(h, "ip", "");
        s_cfg.gateway    = read_nvs_str(h, "gw", "");
        s_cfg.netmask    = read_nvs_str(h, "mask", "255.255.255.0");
        s_cfg.dns        = read_nvs_str(h, "dns", "8.8.8.8");
        s_cfg.hostname   = read_nvs_str(h, "host", APP_DEFAULT_HOSTNAME);
        s_cfg.ntp_server = read_nvs_str(h, "ntp", DEFAULT_NTP_SERVER);
        s_cfg.timezone   = read_nvs_str(h, "tz", DEFAULT_TIMEZONE);
        nvs_close(h);
    }
    if (s_cfg.hostname.empty()) s_cfg.hostname = APP_DEFAULT_HOSTNAME;
    if (s_cfg.ntp_server.empty()) s_cfg.ntp_server = DEFAULT_NTP_SERVER;
    if (s_cfg.timezone.empty()) s_cfg.timezone = DEFAULT_TIMEZONE;
}

static esp_err_t save_config(const NetworkConfig &cfg) {
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;

    nvs_set_str(h, "ssid", cfg.ssid.c_str());
    nvs_set_str(h, "pass", cfg.password.c_str());
    nvs_set_u8(h, "static", cfg.use_static_ip ? 1 : 0);
    nvs_set_str(h, "ip", cfg.static_ip.c_str());
    nvs_set_str(h, "gw", cfg.gateway.c_str());
    nvs_set_str(h, "mask", cfg.netmask.c_str());
    nvs_set_str(h, "dns", cfg.dns.c_str());
    nvs_set_str(h, "host", cfg.hostname.c_str());
    nvs_set_str(h, "ntp", cfg.ntp_server.c_str());
    nvs_set_str(h, "tz", cfg.timezone.c_str());
    err = nvs_commit(h);
    nvs_close(h);
    return err;
}

// Lightweight Captive Portal DNS responder (UDP port 53 -> 192.168.4.1)
static void captive_dns_task(void *) {
    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) {
        s_dns_running = false;
        s_dns_task = nullptr;
        vTaskDelete(nullptr);
        return;
    }

    struct sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(53);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);

    struct timeval tv = {.tv_sec = 1, .tv_usec = 0};
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    if (bind(sock, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) < 0) {
        close(sock);
        s_dns_running = false;
        s_dns_task = nullptr;
        vTaskDelete(nullptr);
        return;
    }

    uint8_t buf[512];
    uint8_t resp[540];
    uint32_t ap_ip_be = inet_addr(APP_AP_IP);

    ESP_LOGI(TAG, "Captive Portal DNS server started on UDP/53 -> %s", APP_AP_IP);

    while (s_dns_running) {
        struct sockaddr_in client = {};
        socklen_t clen = sizeof(client);
        int len = recvfrom(sock, buf, sizeof(buf), 0, reinterpret_cast<struct sockaddr *>(&client), &clen);
        if (len < 12 || len > 480) continue;

        memcpy(resp, buf, len);
        resp[2] = 0x81; // Standard query response, recursion available
        resp[3] = 0x80;
        resp[6] = 0x00;
        resp[7] = 0x01; // 1 answer
        resp[8] = 0x00;
        resp[9] = 0x00;
        resp[10] = 0x00;
        resp[11] = 0x00;

        // Append answer pointing to 192.168.4.1
        int pos = len;
        resp[pos++] = 0xC0; resp[pos++] = 0x0C; // Name pointer to offset 12
        resp[pos++] = 0x00; resp[pos++] = 0x01; // Type A
        resp[pos++] = 0x00; resp[pos++] = 0x01; // Class IN
        resp[pos++] = 0x00; resp[pos++] = 0x00; resp[pos++] = 0x00; resp[pos++] = 0x3C; // TTL 60s
        resp[pos++] = 0x00; resp[pos++] = 0x04; // RDLENGTH 4
        memcpy(&resp[pos], &ap_ip_be, 4);
        pos += 4;

        sendto(sock, resp, pos, 0, reinterpret_cast<struct sockaddr *>(&client), clen);
    }

    close(sock);
    ESP_LOGI(TAG, "Captive Portal DNS server stopped");
    s_dns_task = nullptr;
    vTaskDelete(nullptr);
}

static void start_captive_dns() {
    if (!s_dns_running) {
        s_dns_running = true;
        xTaskCreatePinnedToCore(captive_dns_task, "captive_dns", 4096, nullptr, 3, &s_dns_task, 0);
    }
}

static void stop_captive_dns() {
    s_dns_running = false;
}

static void start_mdns_service() {
    if (s_mdns_started) {
        mdns_hostname_set(s_cfg.hostname.c_str());
        return;
    }
    if (mdns_init() == ESP_OK) {
        mdns_hostname_set(s_cfg.hostname.c_str());
        mdns_instance_name_set(APP_NAME);
        mdns_service_add(APP_NAME, "_http", "_tcp", HTTP_SERVER_PORT, nullptr, 0);
        s_mdns_started = true;
        ESP_LOGI(TAG, "mDNS started: http://%s.local", s_cfg.hostname.c_str());
    } else {
        ESP_LOGW(TAG, "Failed to start mDNS");
    }
}

static void start_sntp_service() {
    setenv("TZ", s_cfg.timezone.c_str(), 1);
    tzset();
    if (!s_sntp_started) {
        esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
        esp_sntp_setservername(0, s_cfg.ntp_server.c_str());
        esp_sntp_init();
        s_sntp_started = true;
        ESP_LOGI(TAG, "SNTP initialized (server=%s, tz=%s)", s_cfg.ntp_server.c_str(), s_cfg.timezone.c_str());
    } else {
        esp_sntp_setservername(0, s_cfg.ntp_server.c_str());
        esp_sntp_restart();
    }
}

static void configure_softap() {
    wifi_config_t ap_cfg = {};
    snprintf(reinterpret_cast<char *>(ap_cfg.ap.ssid), sizeof(ap_cfg.ap.ssid), "%s", APP_AP_SSID);
    ap_cfg.ap.ssid_len = strlen(APP_AP_SSID);
    std::string ap_pass = SecurityManager::get_ap_setup_password();
    snprintf(reinterpret_cast<char *>(ap_cfg.ap.password), sizeof(ap_cfg.ap.password), "%s", ap_pass.c_str());
    ap_cfg.ap.channel = 6;
    ap_cfg.ap.max_connection = 4;
    ap_cfg.ap.authmode = WIFI_AUTH_WPA2_PSK;

    esp_wifi_set_config(WIFI_IF_AP, &ap_cfg);
    s_status.ap_active = true;
    s_status.ap_ip = APP_AP_IP;
    start_captive_dns();
    LedManager::set_status(LedManager::Status::WIFI_SETUP);
    ESP_LOGI(TAG, "Setup AP active: SSID=%s | URL=http://%s", APP_AP_SSID, APP_AP_IP);
}

static void apply_sta_ip_mode() {
    if (!s_sta_netif) return;
    esp_netif_set_hostname(s_sta_netif, s_cfg.hostname.c_str());

    if (s_cfg.use_static_ip && !s_cfg.static_ip.empty() && !s_cfg.gateway.empty()) {
        esp_netif_dhcpc_stop(s_sta_netif);
        esp_netif_ip_info_t ip_info = {};
        ip_info.ip.addr      = inet_addr(s_cfg.static_ip.c_str());
        ip_info.gw.addr      = inet_addr(s_cfg.gateway.c_str());
        ip_info.netmask.addr = inet_addr(s_cfg.netmask.empty() ? "255.255.255.0" : s_cfg.netmask.c_str());
        esp_netif_set_ip_info(s_sta_netif, &ip_info);

        if (!s_cfg.dns.empty()) {
            esp_netif_dns_info_t dns_info = {};
            dns_info.ip.u_addr.ip4.addr = inet_addr(s_cfg.dns.c_str());
            dns_info.ip.type = ESP_IPADDR_TYPE_V4;
            esp_netif_set_dns_info(s_sta_netif, ESP_NETIF_DNS_MAIN, &dns_info);
        }
        ESP_LOGI(TAG, "STA configured with static IP %s", s_cfg.static_ip.c_str());
    } else {
        esp_netif_dhcpc_start(s_sta_netif);
    }
}

static void disable_ap_delayed_task(void *) {
    vTaskDelay(pdMS_TO_TICKS(4000));
    if (s_status.sta_connected && s_status.ap_active) {
        stop_captive_dns();
        esp_wifi_set_mode(WIFI_MODE_STA);
        s_status.ap_active = false;
        ESP_LOGI(TAG, "Setup AP disabled after successful STA connection");
    }
    vTaskDelete(nullptr);
}

static void wifi_event_handler(void *, esp_event_base_t base, int32_t id, void *data) {
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        if (!s_cfg.ssid.empty()) {
            esp_wifi_connect();
        }
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        s_status.sta_connected = false;
        s_status.ip.clear();
        s_retry_count++;
        s_status.reconnect_count++;

        if (s_retry_count <= 8) {
            ESP_LOGW(TAG, "Wi-Fi disconnected (attempt %d/8), reconnecting...", s_retry_count);
            esp_wifi_connect();
        } else {
            xEventGroupSetBits(s_events, BIT_STA_FAIL);
            if (!s_status.ap_active) {
                ESP_LOGW(TAG, "Persistent Wi-Fi failure -> re-enabling setup AP (%s)", APP_AP_SSID);
                esp_wifi_set_mode(WIFI_MODE_APSTA);
                configure_softap();
            }
            // Keep retrying periodically in background
            vTaskDelay(pdMS_TO_TICKS(5000));
            esp_wifi_connect();
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        auto *ev = static_cast<ip_event_got_ip_t *>(data);
        char ip_buf[16];
        snprintf(ip_buf, sizeof(ip_buf), IPSTR, IP2STR(&ev->ip_info.ip));
        s_status.sta_connected = true;
        s_status.ip = ip_buf;
        s_status.ssid = s_cfg.ssid;
        s_status.hostname = s_cfg.hostname;
        s_retry_count = 0;

        xEventGroupClearBits(s_events, BIT_STA_FAIL);
        xEventGroupSetBits(s_events, BIT_STA_CONNECTED);

        ESP_LOGI(TAG, "Wi-Fi connected! SSID=%s | IP=%s | URL=http://%s | mDNS=http://%s.local",
                 s_cfg.ssid.c_str(), ip_buf, ip_buf, s_cfg.hostname.c_str());

        start_mdns_service();
        start_sntp_service();
        LedManager::set_status(LedManager::Status::OPERATIONAL);
    }
}

esp_err_t init() {
    s_mutex = xSemaphoreCreateMutex();
    s_events = xEventGroupCreate();
    load_config();

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    s_sta_netif = esp_netif_create_default_wifi_sta();
    s_ap_netif  = esp_netif_create_default_wifi_ap();

    wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init_cfg));

    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, nullptr, nullptr));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, nullptr, nullptr));

    uint8_t mac[6] = {};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    char mac_str[18];
    snprintf(mac_str, sizeof(mac_str), "%02X:%02X:%02X:%02X:%02X:%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    s_status.mac = mac_str;
    s_status.hostname = s_cfg.hostname;

    if (s_cfg.ssid.empty()) {
        ESP_LOGI(TAG, "No Wi-Fi credentials configured -> starting AP setup mode");
        ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));
        configure_softap();
        ESP_ERROR_CHECK(esp_wifi_start());
        esp_wifi_set_ps(WIFI_PS_NONE);
    } else {
        ESP_LOGI(TAG, "Connecting to configured Wi-Fi SSID: %s", s_cfg.ssid.c_str());
        LedManager::set_status(LedManager::Status::WIFI_SETUP);
        ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
        apply_sta_ip_mode();

        wifi_config_t sta_cfg = {};
        snprintf(reinterpret_cast<char *>(sta_cfg.sta.ssid), sizeof(sta_cfg.sta.ssid), "%s", s_cfg.ssid.c_str());
        snprintf(reinterpret_cast<char *>(sta_cfg.sta.password), sizeof(sta_cfg.sta.password), "%s", s_cfg.password.c_str());
        sta_cfg.sta.threshold.authmode = s_cfg.password.empty() ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA2_PSK;
        ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &sta_cfg));
        ESP_ERROR_CHECK(esp_wifi_start());
        esp_wifi_set_ps(WIFI_PS_NONE);

        // Wait up to 12 seconds for initial STA connection; fallback to APSTA if failed
        EventBits_t bits = xEventGroupWaitBits(s_events, BIT_STA_CONNECTED | BIT_STA_FAIL,
                                               pdFALSE, pdFALSE, pdMS_TO_TICKS(12000));
        if (!(bits & BIT_STA_CONNECTED)) {
            ESP_LOGW(TAG, "Initial STA connection timed out -> enabling setup AP fallback");
            esp_wifi_set_mode(WIFI_MODE_APSTA);
            configure_softap();
        }
    }

    return ESP_OK;
}

WifiStatus get_status() {
    WifiStatus st = s_status;
    if (st.sta_connected) {
        wifi_ap_record_t ap = {};
        if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
            st.rssi = ap.rssi;
        }
    } else {
        st.rssi = 0;
    }
    return st;
}

NetworkConfig get_config_redacted() {
    NetworkConfig c = s_cfg;
    c.password.clear(); // Never expose Wi-Fi password
    return c;
}

std::vector<ScannedNetwork> scan_networks() {
    std::vector<ScannedNetwork> results;
    if (!s_mutex || xSemaphoreTake(s_mutex, pdMS_TO_TICKS(5000)) != pdTRUE) {
        return results;
    }

    wifi_scan_config_t scan_cfg = {};
    scan_cfg.show_hidden = false;
    scan_cfg.scan_type = WIFI_SCAN_TYPE_ACTIVE;

    esp_err_t err = esp_wifi_scan_start(&scan_cfg, true);
    if (err == ESP_OK) {
        uint16_t count = 0;
        esp_wifi_scan_get_ap_num(&count);
        if (count > 24) count = 24;
        if (count > 0) {
            std::vector<wifi_ap_record_t> recs(count);
            if (esp_wifi_scan_get_ap_records(&count, recs.data()) == ESP_OK) {
                for (uint16_t i = 0; i < count; ++i) {
                    if (recs[i].ssid[0] == '\0') continue;
                    ScannedNetwork n;
                    n.ssid = reinterpret_cast<const char *>(recs[i].ssid);
                    n.rssi = recs[i].rssi;
                    n.channel = recs[i].primary;
                    n.encrypted = (recs[i].authmode != WIFI_AUTH_OPEN);
                    results.push_back(std::move(n));
                }
            }
        }
    } else {
        ESP_LOGW(TAG, "Wi-Fi scan failed: %s", esp_err_to_name(err));
    }

    xSemaphoreGive(s_mutex);
    return results;
}

esp_err_t apply_config(const NetworkConfig &cfg, bool keep_existing_password_if_empty, std::string &out_error) {
    if (cfg.ssid.empty() || cfg.ssid.size() > 32) {
        out_error = "Invalid SSID (1-32 chars required)";
        return ESP_ERR_INVALID_ARG;
    }

    NetworkConfig next = cfg;
    if (keep_existing_password_if_empty && next.password.empty() && next.ssid == s_cfg.ssid) {
        next.password = s_cfg.password;
    }
    if (next.hostname.empty()) next.hostname = APP_DEFAULT_HOSTNAME;
    if (next.ntp_server.empty()) next.ntp_server = DEFAULT_NTP_SERVER;
    if (next.timezone.empty()) next.timezone = DEFAULT_TIMEZONE;

    // Keep AP alive while validating new STA credentials
    esp_wifi_set_mode(WIFI_MODE_APSTA);
    esp_wifi_disconnect();

    NetworkConfig prev = s_cfg;
    s_cfg = next;
    apply_sta_ip_mode();

    wifi_config_t sta_cfg = {};
    snprintf(reinterpret_cast<char *>(sta_cfg.sta.ssid), sizeof(sta_cfg.sta.ssid), "%s", next.ssid.c_str());
    snprintf(reinterpret_cast<char *>(sta_cfg.sta.password), sizeof(sta_cfg.sta.password), "%s", next.password.c_str());
    sta_cfg.sta.threshold.authmode = next.password.empty() ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA2_PSK;

    s_retry_count = 0;
    xEventGroupClearBits(s_events, BIT_STA_CONNECTED | BIT_STA_FAIL);
    esp_wifi_set_config(WIFI_IF_STA, &sta_cfg);
    esp_wifi_connect();

    EventBits_t bits = xEventGroupWaitBits(s_events, BIT_STA_CONNECTED | BIT_STA_FAIL,
                                           pdFALSE, pdFALSE, pdMS_TO_TICKS(15000));
    if (bits & BIT_STA_CONNECTED) {
        save_config(s_cfg);
        if (s_status.ap_active) {
            xTaskCreatePinnedToCore(disable_ap_delayed_task, "ap_off", 2048, nullptr, 2, nullptr, 0);
        }
        return ESP_OK;
    }

    // Restore previous config if validation failed
    s_cfg = prev;
    out_error = "Failed to connect to Wi-Fi network (check SSID/password)";
    ESP_LOGW(TAG, "Wi-Fi credential validation failed for SSID: %s", next.ssid.c_str());
    return ESP_FAIL;
}

esp_err_t update_time_and_host(const std::string &hostname, const std::string &ntp_server, const std::string &timezone) {
    if (!hostname.empty()) s_cfg.hostname = hostname;
    if (!ntp_server.empty()) s_cfg.ntp_server = ntp_server;
    if (!timezone.empty()) s_cfg.timezone = timezone;
    save_config(s_cfg);
    s_status.hostname = s_cfg.hostname;
    if (s_sta_netif) esp_netif_set_hostname(s_sta_netif, s_cfg.hostname.c_str());
    start_mdns_service();
    start_sntp_service();
    return ESP_OK;
}

esp_err_t factory_reset() {
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        nvs_erase_all(h);
        nvs_commit(h);
        nvs_close(h);
    }
    return err;
}

} // namespace WifiManager
