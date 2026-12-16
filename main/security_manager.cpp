#include "security_manager.h"
#include "board_config.h"

#include <string.h>
#include <stdio.h>
#include <ctype.h>
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_mac.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "psa/crypto.h"
#include "mbedtls/base64.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

namespace SecurityManager {

static const char *TAG = "sec_mgr";
static const char *NVS_NS = "sec_cfg";

static constexpr size_t MAX_SESSIONS = 6;
static constexpr int64_t SESSION_TTL_US = 12LL * 3600LL * 1000000LL; // 12 hours

struct Session {
    bool active;
    char token[65];
    char csrf[33];
    int64_t expires_at_us;
};

static Session s_sessions[MAX_SESSIONS] = {};
static SemaphoreHandle_t s_mutex = nullptr;
static uint8_t s_salt[16] = {};
static uint8_t s_hash[32] = {};
static bool s_is_default_pwd = true;
static std::string s_ap_password;

// Rate limiter state (per-minute window)
static int64_t s_auth_window_start = 0;
static int s_auth_count = 0;
static int64_t s_admin_window_start = 0;
static int s_admin_count = 0;

static void bytes_to_hex(const uint8_t *in, size_t len, char *out) {
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < len; ++i) {
        out[i * 2]     = hex[(in[i] >> 4) & 0xF];
        out[i * 2 + 1] = hex[in[i] & 0xF];
    }
    out[len * 2] = '\0';
}

static bool constant_time_eq(const uint8_t *a, const uint8_t *b, size_t len) {
    uint8_t diff = 0;
    for (size_t i = 0; i < len; ++i) {
        diff |= (a[i] ^ b[i]);
    }
    return diff == 0;
}

static void sha256_parts(const uint8_t *a, size_t alen, const uint8_t *b, size_t blen, uint8_t out_hash[32]) {
    psa_hash_operation_t op = PSA_HASH_OPERATION_INIT;
    psa_hash_setup(&op, PSA_ALG_SHA_256);
    if (a && alen > 0) psa_hash_update(&op, a, alen);
    if (b && blen > 0) psa_hash_update(&op, b, blen);
    size_t out_len = 0;
    psa_hash_finish(&op, out_hash, 32, &out_len);
}

static void compute_salted_hash(const uint8_t *salt, size_t salt_len, const char *password, uint8_t out_hash[32]) {
    // Iterated SHA-256 (1000 rounds) for lightweight embedded key stretching
    uint8_t buf[32] = {};
    sha256_parts(salt, salt_len, reinterpret_cast<const uint8_t *>(password), strlen(password), buf);
    for (int i = 0; i < 1000; ++i) {
        sha256_parts(buf, sizeof(buf), salt, salt_len, buf);
    }
    memcpy(out_hash, buf, 32);
}

static std::string derive_device_initial_password() {
    // Per-device unique 12-char alphanumeric password derived from eFuse MAC + domain salt
    uint8_t mac[6] = {};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    uint8_t digest[32] = {};
    static const char *domain = "ESP32CAM-INIT-PWD-V1";
    sha256_parts(reinterpret_cast<const uint8_t *>(domain), strlen(domain), mac, sizeof(mac), digest);

    static const char alphabet[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789"; // unambiguous chars
    char pwd[13];
    for (int i = 0; i < 12; ++i) {
        pwd[i] = alphabet[digest[i] % (sizeof(alphabet) - 1)];
    }
    pwd[12] = '\0';
    return std::string(pwd);
}

esp_err_t init() {
    if (!s_mutex) {
        s_mutex = xSemaphoreCreateMutex();
    }

    s_ap_password = derive_device_initial_password();

    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to open NVS security namespace: %s", esp_err_to_name(err));
        return err;
    }

    size_t salt_len = sizeof(s_salt);
    size_t hash_len = sizeof(s_hash);
    if (nvs_get_blob(h, "salt", s_salt, &salt_len) == ESP_OK &&
        nvs_get_blob(h, "hash", s_hash, &hash_len) == ESP_OK &&
        salt_len == sizeof(s_salt) && hash_len == sizeof(s_hash)) {
        uint8_t def = 0;
        if (nvs_get_u8(h, "is_def", &def) == ESP_OK) {
            s_is_default_pwd = (def != 0);
        } else {
            s_is_default_pwd = false;
        }
        nvs_close(h);
        ESP_LOGI(TAG, "Security initialized (admin password configured in NVS)");
        if (s_is_default_pwd) {
            ESP_LOGW(TAG, "Default initial password still active -> User: admin | Pass: %s", s_ap_password.c_str());
        }
        return ESP_OK;
    }

    // First boot: initialize with device-unique password
    esp_fill_random(s_salt, sizeof(s_salt));
    compute_salted_hash(s_salt, sizeof(s_salt), s_ap_password.c_str(), s_hash);
    s_is_default_pwd = true;

    nvs_set_blob(h, "salt", s_salt, sizeof(s_salt));
    nvs_set_blob(h, "hash", s_hash, sizeof(s_hash));
    nvs_set_u8(h, "is_def", 1);
    nvs_commit(h);
    nvs_close(h);

    ESP_LOGW(TAG, "============================================================");
    ESP_LOGW(TAG, "FIRST BOOT / INITIAL SETUP CREDENTIALS (DEVICE-UNIQUE):");
    ESP_LOGW(TAG, "  Admin User    : admin");
    ESP_LOGW(TAG, "  Initial Pass  : %s", s_ap_password.c_str());
    ESP_LOGW(TAG, "  AP Setup Pass : %s", s_ap_password.c_str());
    ESP_LOGW(TAG, "Please change the admin password after first login.");
    ESP_LOGW(TAG, "============================================================");
    return ESP_OK;
}

std::string get_ap_setup_password() {
    return s_ap_password;
}

bool is_default_password() {
    return s_is_default_pwd;
}

bool verify_password(const char *password) {
    if (!password || password[0] == '\0') return false;
    uint8_t candidate[32];
    compute_salted_hash(s_salt, sizeof(s_salt), password, candidate);
    return constant_time_eq(candidate, s_hash, sizeof(s_hash));
}

esp_err_t change_password(const char *new_password) {
    if (!new_password || strlen(new_password) < 8 || strlen(new_password) > 64) {
        return ESP_ERR_INVALID_ARG;
    }
    uint8_t new_salt[16];
    uint8_t new_hash[32];
    esp_fill_random(new_salt, sizeof(new_salt));
    compute_salted_hash(new_salt, sizeof(new_salt), new_password, new_hash);

    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;

    nvs_set_blob(h, "salt", new_salt, sizeof(new_salt));
    nvs_set_blob(h, "hash", new_hash, sizeof(new_hash));
    nvs_set_u8(h, "is_def", 0);
    err = nvs_commit(h);
    nvs_close(h);

    if (err == ESP_OK) {
        if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
            memcpy(s_salt, new_salt, sizeof(s_salt));
            memcpy(s_hash, new_hash, sizeof(s_hash));
            s_is_default_pwd = false;
            xSemaphoreGive(s_mutex);
        }
        invalidate_all_sessions();
        ESP_LOGI(TAG, "Admin password updated successfully");
    }
    return err;
}

bool create_session(std::string &session_token, std::string &csrf_token) {
    if (!s_mutex || xSemaphoreTake(s_mutex, pdMS_TO_TICKS(100)) != pdTRUE) return false;
    int64_t now = esp_timer_get_time();

    // Find free or oldest slot
    size_t slot = 0;
    int64_t oldest = INT64_MAX;
    for (size_t i = 0; i < MAX_SESSIONS; ++i) {
        if (!s_sessions[i].active || s_sessions[i].expires_at_us < now) {
            slot = i;
            break;
        }
        if (s_sessions[i].expires_at_us < oldest) {
            oldest = s_sessions[i].expires_at_us;
            slot = i;
        }
    }

    uint8_t raw_tok[32];
    uint8_t raw_csrf[16];
    esp_fill_random(raw_tok, sizeof(raw_tok));
    esp_fill_random(raw_csrf, sizeof(raw_csrf));

    s_sessions[slot].active = true;
    bytes_to_hex(raw_tok, sizeof(raw_tok), s_sessions[slot].token);
    bytes_to_hex(raw_csrf, sizeof(raw_csrf), s_sessions[slot].csrf);
    s_sessions[slot].expires_at_us = now + SESSION_TTL_US;

    session_token = s_sessions[slot].token;
    csrf_token = s_sessions[slot].csrf;
    xSemaphoreGive(s_mutex);
    return true;
}

void invalidate_session(const char *session_token) {
    if (!session_token || !s_mutex) return;
    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        for (size_t i = 0; i < MAX_SESSIONS; ++i) {
            if (s_sessions[i].active && strcmp(s_sessions[i].token, session_token) == 0) {
                memset(&s_sessions[i], 0, sizeof(Session));
            }
        }
        xSemaphoreGive(s_mutex);
    }
}

void invalidate_all_sessions() {
    if (!s_mutex) return;
    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        memset(s_sessions, 0, sizeof(s_sessions));
        xSemaphoreGive(s_mutex);
    }
}

static bool lookup_session(const char *token, std::string &out_csrf) {
    if (!token || strlen(token) != 64 || !s_mutex) return false;
    bool ok = false;
    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
        int64_t now = esp_timer_get_time();
        for (size_t i = 0; i < MAX_SESSIONS; ++i) {
            if (s_sessions[i].active && s_sessions[i].expires_at_us > now) {
                if (constant_time_eq(reinterpret_cast<const uint8_t *>(s_sessions[i].token),
                                     reinterpret_cast<const uint8_t *>(token), 64)) {
                    s_sessions[i].expires_at_us = now + SESSION_TTL_US; // sliding expiration
                    out_csrf = s_sessions[i].csrf;
                    ok = true;
                    break;
                }
            }
        }
        xSemaphoreGive(s_mutex);
    }
    return ok;
}

AuthResult authenticate_request(httpd_req_t *req) {
    AuthResult res = {false, false, ""};
    if (!req) return res;

    // 1. Check Authorization header (Basic or Bearer)
    size_t auth_len = httpd_req_get_hdr_value_len(req, "Authorization");
    if (auth_len > 0 && auth_len < 256) {
        char auth_hdr[256] = {};
        if (httpd_req_get_hdr_value_str(req, "Authorization", auth_hdr, sizeof(auth_hdr)) == ESP_OK) {
            if (strncmp(auth_hdr, "Bearer ", 7) == 0) {
                if (lookup_session(auth_hdr + 7, res.csrf_token)) {
                    res.authenticated = true;
                    res.via_basic_auth = false;
                    return res;
                }
            } else if (strncmp(auth_hdr, "Basic ", 6) == 0) {
                unsigned char decoded[192] = {};
                size_t out_len = 0;
                if (mbedtls_base64_decode(decoded, sizeof(decoded) - 1, &out_len,
                                          reinterpret_cast<const unsigned char *>(auth_hdr + 6),
                                          strlen(auth_hdr + 6)) == 0) {
                    decoded[out_len] = '\0';
                    char *colon = strchr(reinterpret_cast<char *>(decoded), ':');
                    if (colon) {
                        *colon = '\0';
                        const char *user = reinterpret_cast<const char *>(decoded);
                        const char *pass = colon + 1;
                        if (strcmp(user, "admin") == 0 && verify_password(pass)) {
                            res.authenticated = true;
                            res.via_basic_auth = true;
                            return res;
                        }
                    }
                }
            }
        }
    }

    // 2. Check Cookie: esp32cam_session=<64-hex>
    size_t cookie_len = httpd_req_get_hdr_value_len(req, "Cookie");
    if (cookie_len > 0 && cookie_len < 512) {
        char cookie[512] = {};
        if (httpd_req_get_hdr_value_str(req, "Cookie", cookie, sizeof(cookie)) == ESP_OK) {
            const char *p = strstr(cookie, "esp32cam_session=");
            if (p) {
                p += strlen("esp32cam_session=");
                char tok[65] = {};
                size_t i = 0;
                while (i < 64 && p[i] && p[i] != ';' && p[i] != ' ') {
                    tok[i] = p[i];
                    ++i;
                }
                tok[i] = '\0';
                if (lookup_session(tok, res.csrf_token)) {
                    res.authenticated = true;
                    res.via_basic_auth = false;
                    return res;
                }
            }
        }
    }

    // 3. Check query string ?token=<64-hex> (convenient for media tags if cookies unavailable)
    size_t qlen = httpd_req_get_url_query_len(req);
    if (qlen > 0 && qlen < 256) {
        char query[256] = {};
        char tok[65] = {};
        if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK &&
            httpd_query_key_value(query, "token", tok, sizeof(tok)) == ESP_OK) {
            if (lookup_session(tok, res.csrf_token)) {
                res.authenticated = true;
                res.via_basic_auth = false;
                return res;
            }
        }
    }

    return res;
}

bool validate_csrf(httpd_req_t *req, const AuthResult &auth) {
    if (!auth.authenticated) return false;
    if (auth.via_basic_auth) return true; // Non-browser API clients using Basic Auth
    if (auth.csrf_token.empty()) return false;

    char hdr[64] = {};
    if (httpd_req_get_hdr_value_str(req, "X-CSRF-Token", hdr, sizeof(hdr)) != ESP_OK) {
        return false;
    }
    if (strlen(hdr) != auth.csrf_token.size()) return false;
    return constant_time_eq(reinterpret_cast<const uint8_t *>(hdr),
                            reinterpret_cast<const uint8_t *>(auth.csrf_token.c_str()),
                            auth.csrf_token.size());
}

bool check_rate_limit(bool is_auth_endpoint) {
    int64_t now = esp_timer_get_time();
    constexpr int64_t WINDOW_US = 60LL * 1000000LL;
    if (is_auth_endpoint) {
        if (now - s_auth_window_start > WINDOW_US) {
            s_auth_window_start = now;
            s_auth_count = 0;
        }
        return (++s_auth_count) <= 15; // max 15 login attempts / min
    } else {
        if (now - s_admin_window_start > WINDOW_US) {
            s_admin_window_start = now;
            s_admin_count = 0;
        }
        return (++s_admin_count) <= 60; // max 60 admin mutations / min
    }
}

bool is_safe_filename(const char *name) {
    if (!name || name[0] == '\0') return false;
    size_t len = strlen(name);
    if (len > 96) return false;
    if (name[0] == '.') return false;
    if (strstr(name, "..") != nullptr) return false;
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = static_cast<unsigned char>(name[i]);
        if (c == '/' || c == '\\' || c == ':' || c < 0x20 || c >= 0x7F) return false;
        if (!(isalnum(c) || c == '_' || c == '-' || c == '.')) return false;
    }
    // Must end with .jpg or .jpeg (case-insensitive)
    const char *dot = strrchr(name, '.');
    if (!dot) return false;
    if (strcasecmp(dot, ".jpg") != 0 && strcasecmp(dot, ".jpeg") != 0) return false;
    return true;
}

esp_err_t factory_reset() {
    invalidate_all_sessions();
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        nvs_erase_all(h);
        nvs_commit(h);
        nvs_close(h);
    }
    return err;
}

} // namespace SecurityManager
