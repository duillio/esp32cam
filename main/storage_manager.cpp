#include "storage_manager.h"
#include "board_config.h"
#include "security_manager.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>
#include <time.h>
#include <algorithm>
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "driver/sdmmc_host.h"
#include "sdmmc_cmd.h"
#include "ff.h"

namespace StorageManager {

static const char *TAG = "sd_mgr";
static sdmmc_card_t *s_card = nullptr;
static bool s_mounted = false;
static uint32_t s_seq_counter = 1;

esp_err_t init() {
#if !FEATURE_SDMMC_ENABLED
    ESP_LOGI(TAG, "microSD disabled in %s profile (GPIO%d assigned to TFT_RST)", APP_VARIANT_NAME, TFT_PIN_RST);
    s_mounted = false;
    s_card = nullptr;
    return ESP_OK;
#else
    ESP_LOGI(TAG, "Mounting microSD (SDMMC 1-bit: CLK=%d, CMD=%d, D0=%d)",
             SD_PIN_CLK, SD_PIN_CMD, SD_PIN_DATA0);

    esp_vfs_fat_sdmmc_mount_config_t mount_cfg = {};
    mount_cfg.format_if_mount_failed = false;
    mount_cfg.max_files = 6;
    mount_cfg.allocation_unit_size = 16 * 1024;

    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.max_freq_khz = SDMMC_FREQ_DEFAULT; // 20 MHz for stability

    sdmmc_slot_config_t slot_cfg = SDMMC_SLOT_CONFIG_DEFAULT();
    slot_cfg.width = 1; // 1-bit SDMMC mode
    slot_cfg.clk = static_cast<gpio_num_t>(SD_PIN_CLK);
    slot_cfg.cmd = static_cast<gpio_num_t>(SD_PIN_CMD);
    slot_cfg.d0  = static_cast<gpio_num_t>(SD_PIN_DATA0);
    slot_cfg.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;

    esp_err_t err = esp_vfs_fat_sdmmc_mount(SD_MOUNT_POINT, &host, &slot_cfg, &mount_cfg, &s_card);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "microSD not mounted (%s). Gallery will operate in browser-download fallback mode.",
                 esp_err_to_name(err));
        s_mounted = false;
        s_card = nullptr;
        return err;
    }

    s_mounted = true;

    // Ensure photos directory exists
    struct stat st = {};
    if (stat(SD_PHOTOS_DIR, &st) != 0) {
        mkdir(SD_PHOTOS_DIR, 0755);
    }

    StorageInfo info = get_info();
    ESP_LOGI(TAG, "microSD mounted: %s | Total: %llu MB | Free: %llu MB",
             info.card_name,
             (unsigned long long)(info.total_bytes / (1024ULL * 1024ULL)),
             (unsigned long long)(info.free_bytes / (1024ULL * 1024ULL)));
    return ESP_OK;
#endif
}

void deinit() {
    if (s_mounted) {
        esp_vfs_fat_sdcard_unmount(SD_MOUNT_POINT, s_card);
        s_mounted = false;
        s_card = nullptr;
    }
}

bool is_mounted() {
    return s_mounted;
}

StorageInfo get_info() {
    StorageInfo info = {};
    info.mounted = s_mounted;
    if (!s_mounted) return info;

    if (s_card) {
        snprintf(info.card_name, sizeof(info.card_name), "%.15s", s_card->cid.name);
    }

    FATFS *fs = nullptr;
    DWORD free_clusters = 0;
    if (f_getfree("0:", &free_clusters, &fs) == FR_OK && fs != nullptr) {
        uint64_t total_sectors = (uint64_t)(fs->n_fatent - 2) * fs->csize;
        uint64_t free_sectors  = (uint64_t)free_clusters * fs->csize;
        uint64_t sector_size   = 512;
        info.total_bytes = total_sectors * sector_size;
        info.free_bytes  = free_sectors * sector_size;
        info.used_bytes  = (info.total_bytes >= info.free_bytes) ? (info.total_bytes - info.free_bytes) : 0;
    }
    return info;
}

esp_err_t save_photo(const uint8_t *data, size_t len, std::string &out_filename) {
    if (!s_mounted) return ESP_ERR_INVALID_STATE;
    if (!data || len == 0) return ESP_ERR_INVALID_ARG;

    char fname[64];
    time_t now = time(nullptr);
    struct tm tm_info = {};
    localtime_r(&now, &tm_info);

    if (tm_info.tm_year >= (2024 - 1900)) {
        snprintf(fname, sizeof(fname), "IMG_%04d%02d%02d_%02d%02d%02d.jpg",
                 tm_info.tm_year + 1900, tm_info.tm_mon + 1, tm_info.tm_mday,
                 tm_info.tm_hour, tm_info.tm_min, tm_info.tm_sec);
    } else {
        snprintf(fname, sizeof(fname), "IMG_%06lu.jpg", (unsigned long)(s_seq_counter++));
    }

    std::string full_path = std::string(SD_PHOTOS_DIR) + "/" + fname;
    // Avoid collision if two photos taken within same second
    struct stat st = {};
    if (stat(full_path.c_str(), &st) == 0) {
        snprintf(fname, sizeof(fname), "IMG_%04d%02d%02d_%02d%02d%02d_%lu.jpg",
                 tm_info.tm_year + 1900, tm_info.tm_mon + 1, tm_info.tm_mday,
                 tm_info.tm_hour, tm_info.tm_min, tm_info.tm_sec,
                 (unsigned long)(s_seq_counter++));
        full_path = std::string(SD_PHOTOS_DIR) + "/" + fname;
    }

    FILE *f = fopen(full_path.c_str(), "wb");
    if (!f) {
        ESP_LOGE(TAG, "Failed to open %s for writing", full_path.c_str());
        return ESP_FAIL;
    }
    size_t written = fwrite(data, 1, len, f);
    fclose(f);

    if (written != len) {
        unlink(full_path.c_str());
        ESP_LOGE(TAG, "Short write on %s (%u/%u bytes)", full_path.c_str(), (unsigned)written, (unsigned)len);
        return ESP_FAIL;
    }

    out_filename = fname;
    ESP_LOGI(TAG, "Saved photo %s (%u bytes)", fname, (unsigned)len);
    return ESP_OK;
}

std::vector<PhotoEntry> list_photos() {
    std::vector<PhotoEntry> list;
    if (!s_mounted) return list;

    DIR *dir = opendir(SD_PHOTOS_DIR);
    if (!dir) return list;

    struct dirent *ent = nullptr;
    while ((ent = readdir(dir)) != nullptr) {
        if (!SecurityManager::is_safe_filename(ent->d_name)) continue;
        std::string full = std::string(SD_PHOTOS_DIR) + "/" + ent->d_name;
        struct stat st = {};
        if (stat(full.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
            PhotoEntry pe;
            pe.name = ent->d_name;
            pe.size_bytes = static_cast<size_t>(st.st_size);
            pe.mtime = static_cast<int64_t>(st.st_mtime);
            list.push_back(std::move(pe));
        }
    }
    closedir(dir);

    std::sort(list.begin(), list.end(), [](const PhotoEntry &a, const PhotoEntry &b) {
        if (a.mtime != b.mtime) return a.mtime > b.mtime;
        return a.name > b.name;
    });
    return list;
}

bool resolve_photo_path(const char *filename, std::string &out_full_path) {
    if (!s_mounted || !SecurityManager::is_safe_filename(filename)) return false;
    out_full_path = std::string(SD_PHOTOS_DIR) + "/" + filename;
    return true;
}

esp_err_t delete_photo(const char *filename) {
    std::string full;
    if (!resolve_photo_path(filename, full)) return ESP_ERR_INVALID_ARG;
    if (unlink(full.c_str()) != 0) return ESP_ERR_NOT_FOUND;
    ESP_LOGI(TAG, "Deleted photo %s", filename);
    return ESP_OK;
}

} // namespace StorageManager
