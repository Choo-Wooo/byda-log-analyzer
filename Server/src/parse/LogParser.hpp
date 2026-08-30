#pragma once
#include <optional>
#include <string_view>
#include "ParseError.hpp"

namespace byda {

/// @brief All views point into the caller's line buffer. Never outlives it.
struct log_record {
    std::string_view timestamp;   // 2026-06-19_22:00:00.045000
    std::string_view date;        // 2026-06-19
    std::string_view module;      // RadarTrackNodeState
    std::string_view message;
    int hour = -1;                // 0..23
};

/// @brief Domain bounds for spd[...] (see design doc 3.6).
inline constexpr double SPD_MIN = -1.0e9;
inline constexpr double SPD_MAX =  1.0e9;

/// @brief Never throws. Returns nullopt and sets err on any malformed input.
/// @brief Parses one log line. Never throws, never allocates for the happy path.
/// @param line raw line without its trailing newline
/// @param err  set to the specific failure reason when parsing fails
/// @return the record (views into @p line) or std::nullopt
std::optional<log_record> parseLine(std::string_view line, parse_error& err) noexcept;

/// @brief Extracts the numeric value of key[...] (e.g. "spd"). Range/format checked.
/// @brief Extracts the numeric value of key[...] from a line.
/// @param line line to scan
/// @param key  field name, matched only on an identifier boundary
/// @param out  parsed value on success
/// @param err  parse_error::ok when the key is simply absent, otherwise the reason
/// @return true when a valid, in-range value was extracted
bool extractNumeric(std::string_view line, std::string_view key,
                    double& out, parse_error& err) noexcept;

} // namespace byda
