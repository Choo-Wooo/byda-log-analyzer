#pragma once
#include <cstddef>
namespace byda {

/// @brief Every way a log line can fail to parse.
enum class parse_error {
    ok = 0,
    empty_line,
    no_leading_bracket,   // HeadBraceLoss
    unclosed_bracket,    // OpenBraceLeak
    field_count_mismatch,
    no_module_tag,        // garbage octets
    bad_timestamp,
    bad_number,          // nodeUID[NONE], rfLane[X]
    out_of_range,         // spd[888888888888888888888.88]
    non_finite,
    line_too_long,
    count
};
inline constexpr std::size_t PARSE_ERROR_COUNT = static_cast<std::size_t>(parse_error::count);

inline const char* toString(parse_error e) noexcept {
    switch (e) {
        case parse_error::ok:                 return "Ok";
        case parse_error::empty_line:          return "EmptyLine";
        case parse_error::no_leading_bracket:   return "NoLeadingBracket";
        case parse_error::unclosed_bracket:    return "UnclosedBracket";
        case parse_error::field_count_mismatch: return "FieldCountMismatch";
        case parse_error::no_module_tag:        return "NoModuleTag";
        case parse_error::bad_timestamp:       return "BadTimestamp";
        case parse_error::bad_number:          return "BadNumber";
        case parse_error::out_of_range:         return "OutOfRange";
        case parse_error::non_finite:          return "NonFinite";
        case parse_error::line_too_long:        return "LineTooLong";
        default:                             return "Unknown";
    }
}

/// @brief Anomaly taxonomy persisted to SQLite (see design doc 9.4).
enum class anomaly_category { structure, numeric, range, encoding, oversize, unknown };

inline const char* toString(anomaly_category c) noexcept {
    switch (c) {
        case anomaly_category::structure: return "STRUCTURE";
        case anomaly_category::numeric:   return "NUMERIC";
        case anomaly_category::range:     return "RANGE";
        case anomaly_category::encoding:  return "ENCODING";
        case anomaly_category::oversize:  return "OVERSIZE";
        default:                         return "UNKNOWN";
    }
}

inline anomaly_category categorize(parse_error e) noexcept {
    switch (e) {
        case parse_error::no_leading_bracket:
        case parse_error::unclosed_bracket:
        case parse_error::field_count_mismatch:
        case parse_error::bad_timestamp:      return anomaly_category::structure;
        case parse_error::no_module_tag:       return anomaly_category::encoding;
        case parse_error::bad_number:         return anomaly_category::numeric;
        case parse_error::out_of_range:
        case parse_error::non_finite:         return anomaly_category::range;
        case parse_error::line_too_long:       return anomaly_category::oversize;
        default:                            return anomaly_category::unknown;
    }
}

} // namespace byda
