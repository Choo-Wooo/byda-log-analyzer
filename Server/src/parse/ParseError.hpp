#ifndef BYDA_PARSE_ERROR_HPP
#define BYDA_PARSE_ERROR_HPP
#include <cstddef>
namespace byda {

enum class ParseError {
    Ok = 0,
    EmptyLine,
    NoLeadingBracket,   // HeadBraceLoss
    UnclosedBracket,    // OpenBraceLeak
    FieldCountMismatch,
    NoModuleTag,        // garbage octets
    BadTimestamp,
    BadNumber,          // nodeUID[NONE], rfLane[X]
    OutOfRange,         // spd[888888888888888888888.88]
    NonFinite,
    LineTooLong,
    Count
};
inline constexpr std::size_t kParseErrorCount = static_cast<std::size_t>(ParseError::Count);

inline const char* toString(ParseError e) noexcept {
    switch (e) {
        case ParseError::Ok:                 return "Ok";
        case ParseError::EmptyLine:          return "EmptyLine";
        case ParseError::NoLeadingBracket:   return "NoLeadingBracket";
        case ParseError::UnclosedBracket:    return "UnclosedBracket";
        case ParseError::FieldCountMismatch: return "FieldCountMismatch";
        case ParseError::NoModuleTag:        return "NoModuleTag";
        case ParseError::BadTimestamp:       return "BadTimestamp";
        case ParseError::BadNumber:          return "BadNumber";
        case ParseError::OutOfRange:         return "OutOfRange";
        case ParseError::NonFinite:          return "NonFinite";
        case ParseError::LineTooLong:        return "LineTooLong";
        default:                             return "Unknown";
    }
}

// Anomaly taxonomy persisted to SQLite (see design doc 9.4).
enum class AnomalyCategory { Structure, Numeric, Range, Encoding, Oversize, Unknown };

inline const char* toString(AnomalyCategory c) noexcept {
    switch (c) {
        case AnomalyCategory::Structure: return "STRUCTURE";
        case AnomalyCategory::Numeric:   return "NUMERIC";
        case AnomalyCategory::Range:     return "RANGE";
        case AnomalyCategory::Encoding:  return "ENCODING";
        case AnomalyCategory::Oversize:  return "OVERSIZE";
        default:                         return "UNKNOWN";
    }
}

inline AnomalyCategory categorize(ParseError e) noexcept {
    switch (e) {
        case ParseError::NoLeadingBracket:
        case ParseError::UnclosedBracket:
        case ParseError::FieldCountMismatch:
        case ParseError::BadTimestamp:      return AnomalyCategory::Structure;
        case ParseError::NoModuleTag:       return AnomalyCategory::Encoding;
        case ParseError::BadNumber:         return AnomalyCategory::Numeric;
        case ParseError::OutOfRange:
        case ParseError::NonFinite:         return AnomalyCategory::Range;
        case ParseError::LineTooLong:       return AnomalyCategory::Oversize;
        default:                            return AnomalyCategory::Unknown;
    }
}

} // namespace byda
#endif
