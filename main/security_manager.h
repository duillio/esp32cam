#pragma once

#include <string>
#include "esp_err.h"
#include "esp_http_server.h"

namespace SecurityManager {

struct AuthResult {
    bool authenticated;
    bool via_basic_auth;
    std::string csrf_token;
};

esp_err_t init();

// Returns the device-unique setup password ONLY for AP Wi-Fi WPA2 setup (never exposed over HTTP)
std::string get_ap_setup_password();

// True if the user has not yet changed the initial generated admin password
bool is_default_password();

// Verifies password against salted SHA-256 hash stored in NVS
bool verify_password(const char *password);

// Changes admin password (validates min length >= 8), stores new salt+hash in NVS, invalidates sessions
esp_err_t change_password(const char *new_password);

// Creates a new authenticated session; outputs session_token and csrf_token
bool create_session(std::string &session_token, std::string &csrf_token);
void invalidate_session(const char *session_token);
void invalidate_all_sessions();

// Authenticates an incoming HTTP request (Cookie session, Bearer token, query token, or HTTP Basic Auth)
AuthResult authenticate_request(httpd_req_t *req);

// Validates CSRF token for state-changing requests (skipped if authenticated via HTTP Basic Auth)
bool validate_csrf(httpd_req_t *req, const AuthResult &auth);

// Simple sliding-window rate limiter for auth / admin endpoints
bool check_rate_limit(bool is_auth_endpoint);

// Path traversal guard for gallery filenames
bool is_safe_filename(const char *name);

// Factory reset security NVS namespace
esp_err_t factory_reset();

} // namespace SecurityManager
