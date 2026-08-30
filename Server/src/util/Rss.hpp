/**
 * @file Rss.hpp
 * @brief Reads the process peak RSS from /proc so the 50 MB budget can be reported.
 */
#pragma once
#include <cstdint>
#include <fstream>
#include <string>

namespace byda {

inline std::uint64_t peakRssKb() {
    std::ifstream in("/proc/self/status");
    std::string key;
    while (in >> key) {
        if (key == "VmHWM:") {
            std::uint64_t v = 0;
            if (in >> v) return v;
            return 0;
        }
        std::getline(in, key);
    }
    return 0;
}

} // namespace byda
