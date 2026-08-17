#ifndef BYDA_LOG_PARSER_HPP
#define BYDA_LOG_PARSER_HPP

#include <optional>
#include <string_view>
#include "ParseError.hpp"

namespace byda {

// All views point into the caller's line buffer. Never outlives it.
struct LogRecord {
    std::string_view timestamp;   // 2026-06-19_22:00:00.045000
    std::string_view date;        // 2026-06-19
    std::string_view module;      // RadarTrackNodeState
    std::string_view message;
    int hour = -1;                // 0..23
};

// Domain bounds for spd[...] (see design doc 3.6).
inline constexpr double kSpdMin = -1.0e9;
inline constexpr double kSpdMax =  1.0e9;

// Never throws. Returns nullopt and sets err on any malformed input.
std::optional<LogRecord> parseLine(std::string_view line, ParseError& err) noexcept;

// Extracts the numeric value of key[...] (e.g. "spd"). Range/format checked.
bool extractNumeric(std::string_view line, std::string_view key,
                    double& out, ParseError& err) noexcept;

} // namespace byda
#endif
