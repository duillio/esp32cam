#include "log_manager.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

namespace LogManager {

static constexpr size_t LOG_RING_LINES = 160;
static constexpr size_t LOG_LINE_MAX   = 192;

static char s_ring[LOG_RING_LINES][LOG_LINE_MAX];
static size_t s_head = 0;
static size_t s_count = 0;
static SemaphoreHandle_t s_mutex = nullptr;
static vprintf_like_t s_orig_vprintf = nullptr;

static int custom_vprintf(const char *fmt, va_list args) {
    va_list copy;
    va_copy(copy, args);
    int ret = s_orig_vprintf ? s_orig_vprintf(fmt, args) : vprintf(fmt, args);

    if (s_mutex && xSemaphoreTake(s_mutex, pdMS_TO_TICKS(5)) == pdTRUE) {
        char buf[LOG_LINE_MAX];
        int n = vsnprintf(buf, sizeof(buf), fmt, copy);
        if (n > 0) {
            // Trim trailing newlines
            size_t len = strlen(buf);
            while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r')) {
                buf[--len] = '\0';
            }
            if (len > 0) {
                if (len >= LOG_LINE_MAX) len = LOG_LINE_MAX - 1;
                memcpy(s_ring[s_head], buf, len);
                s_ring[s_head][len] = '\0';
                s_head = (s_head + 1) % LOG_RING_LINES;
                if (s_count < LOG_RING_LINES) {
                    s_count++;
                }
            }
        }
        xSemaphoreGive(s_mutex);
    }
    va_end(copy);
    return ret;
}

void init() {
    if (!s_mutex) {
        s_mutex = xSemaphoreCreateMutex();
    }
    s_orig_vprintf = esp_log_set_vprintf(custom_vprintf);
}

static bool matches_level(const char *line, const char *level_filter) {
    if (!level_filter || strcmp(level_filter, "ALL") == 0 || level_filter[0] == '\0') {
        return true;
    }
    char prefix = line[0];
    if (strcmp(level_filter, "ERROR") == 0) return prefix == 'E';
    if (strcmp(level_filter, "WARN") == 0)  return prefix == 'W' || prefix == 'E';
    if (strcmp(level_filter, "INFO") == 0)  return prefix == 'I' || prefix == 'W' || prefix == 'E';
    if (strcmp(level_filter, "DEBUG") == 0) return true;
    return true;
}

std::string get_logs(const char *level_filter, size_t max_lines) {
    std::string out;
    if (!s_mutex || xSemaphoreTake(s_mutex, pdMS_TO_TICKS(100)) != pdTRUE) {
        return out;
    }
    size_t start = (s_count == LOG_RING_LINES) ? s_head : 0;
    std::vector<const char *> matched;
    matched.reserve(s_count);

    for (size_t i = 0; i < s_count; ++i) {
        size_t idx = (start + i) % LOG_RING_LINES;
        if (matches_level(s_ring[idx], level_filter)) {
            matched.push_back(s_ring[idx]);
        }
    }

    size_t begin = matched.size() > max_lines ? matched.size() - max_lines : 0;
    for (size_t i = begin; i < matched.size(); ++i) {
        out.append(matched[i]);
        out.push_back('\n');
    }
    xSemaphoreGive(s_mutex);
    return out;
}

void clear() {
    if (s_mutex && xSemaphoreTake(s_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        s_head = 0;
        s_count = 0;
        xSemaphoreGive(s_mutex);
    }
}

} // namespace LogManager
