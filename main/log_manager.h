#pragma once

#include <stddef.h>
#include <string>

namespace LogManager {
    void init();
    // Returns recent log lines as a single string (filtered by optional level: "ALL","INFO","WARN","ERROR","DEBUG")
    std::string get_logs(const char *level_filter = "ALL", size_t max_lines = 120);
    void clear();
}
