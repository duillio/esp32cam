#pragma once

#include <stdint.h>
#include <stddef.h>
#include <string>

namespace SystemMonitor {

struct SystemMetrics {
    char chip_model[24];
    int chip_cores;
    int chip_revision;
    uint32_t cpu_freq_mhz;
    uint32_t flash_size_bytes;
    size_t heap_total_bytes;
    size_t heap_free_bytes;
    size_t heap_min_free_bytes;
    size_t psram_total_bytes;
    size_t psram_free_bytes;
    size_t psram_min_free_bytes;
    bool temp_supported;
    float temperature_c;
    uint64_t uptime_sec;
    std::string fw_version;
    std::string idf_version;
};

void init();
SystemMetrics get_metrics();

} // namespace SystemMonitor
