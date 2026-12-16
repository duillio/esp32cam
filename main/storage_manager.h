#pragma once

#include <stdint.h>
#include <stddef.h>
#include <string>
#include <vector>
#include "esp_err.h"

namespace StorageManager {

struct PhotoEntry {
    std::string name;
    size_t size_bytes;
    int64_t mtime;
};

struct StorageInfo {
    bool mounted;
    uint64_t total_bytes;
    uint64_t used_bytes;
    uint64_t free_bytes;
    char card_name[16];
};

esp_err_t init();
void deinit();
bool is_mounted();
StorageInfo get_info();

// Saves JPEG bytes into /sdcard/photos with timestamped filename; outputs filename
esp_err_t save_photo(const uint8_t *data, size_t len, std::string &out_filename);

// Lists saved JPEG photos sorted newest-first
std::vector<PhotoEntry> list_photos();

// Validates filename and returns full path (/sdcard/photos/<name>)
bool resolve_photo_path(const char *filename, std::string &out_full_path);

// Deletes a photo (with path traversal protection)
esp_err_t delete_photo(const char *filename);

} // namespace StorageManager
