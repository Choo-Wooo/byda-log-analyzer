/**
 * @file Fingerprint.hpp
 * @brief Normalizes a corrupt line into a stable pattern and hashes it (FNV-1a 64).
 * Purpose: collapse thousands of repetitions of the same defect into one DB row.
 */
#pragma once
#include <cctype>
#include <cstdint>
#include <string>
#include <string_view>

namespace byda {

inline constexpr std::size_t SAMPLE_MAX_LEN = 200;

/// @brief 2026-06-19_22:05:00.123456 -> <TS> ; digits -> <N> ; long hex -> <HEX>
inline std::string normalizeForFingerprint(std::string_view line) {
    std::string out;
    out.reserve(line.size() < 256 ? line.size() : 256);

    std::size_t i = 0;
    const std::size_t n = line.size();
    while (i < n) {
        const unsigned char c = static_cast<unsigned char>(line[i]);

        if (std::isdigit(c)) {
            // Try timestamp: YYYY-MM-DD_HH:MM:SS
            bool isTs = false;
            if (i + 18 < n) {
                isTs = std::isdigit(static_cast<unsigned char>(line[i + 1])) &&
                       std::isdigit(static_cast<unsigned char>(line[i + 2])) &&
                       std::isdigit(static_cast<unsigned char>(line[i + 3])) &&
                       line[i + 4] == '-' && line[i + 7] == '-' &&
                       line[i + 10] == '_' && line[i + 13] == ':' && line[i + 16] == ':';
            }
            if (isTs) {
                std::size_t j = i + 19;
                if (j < n && line[j] == '.') {
                    ++j;
                    while (j < n && std::isdigit(static_cast<unsigned char>(line[j]))) ++j;
                }
                out += "<TS>";
                i = j;
                continue;
            }
            std::size_t j = i;
            bool hex = false;
            while (j < n && (std::isdigit(static_cast<unsigned char>(line[j])) ||
                             std::isxdigit(static_cast<unsigned char>(line[j])))) {
                if (!std::isdigit(static_cast<unsigned char>(line[j]))) hex = true;
                ++j;
            }
            if (j < n && line[j] == '.') {
                ++j;
                while (j < n && std::isdigit(static_cast<unsigned char>(line[j]))) ++j;
            }
            out += (hex && (j - i) >= 8) ? "<HEX>" : "<N>";
            i = j;
            continue;
        }

        if (c == ' ' || c == '\t') {
            if (!out.empty() && out.back() != ' ') out += ' ';
            ++i;
            continue;
        }
        out += static_cast<char>(c);
        ++i;
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    if (out.size() > SAMPLE_MAX_LEN) out.resize(SAMPLE_MAX_LEN);
    return out;
}

inline std::uint64_t fnv1a64(std::string_view s) noexcept {
    std::uint64_t h = 1469598103934665603ull;
    for (const char c : s) {
        h ^= static_cast<std::uint64_t>(static_cast<unsigned char>(c));
        h *= 1099511628211ull;
    }
    return h;
}

inline std::string toHex64(std::uint64_t v) {
    static constexpr char DIGITS[] = "0123456789abcdef";
    std::string s(16, '0');
    for (int i = 15; i >= 0; --i) { s[static_cast<std::size_t>(i)] = DIGITS[v & 0xFull]; v >>= 4; }
    return s;
}

inline std::string fingerprintOf(std::string_view line) {
    return toHex64(fnv1a64(normalizeForFingerprint(line)));
}

/// @brief Bounded, printable sample of the offending line for human inspection.
inline std::string makeSample(std::string_view line, bool& truncated) {
    truncated = line.size() > SAMPLE_MAX_LEN;
    std::string s(line.substr(0, SAMPLE_MAX_LEN));
    for (char& c : s) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (u < 0x20 || u == 0x7F) c = '.';
    }
    return s;
}

} // namespace byda
