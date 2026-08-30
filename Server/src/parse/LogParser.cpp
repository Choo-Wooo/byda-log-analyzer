#include "LogParser.hpp"

#include <array>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace byda {
namespace {

// Reads a "[...]" field starting at pos. Returns false if the bracket pair is broken.
bool allDigits(std::string_view s) noexcept {
    if (s.empty()) return false;
    for (const char c : s) {
        if (!std::isdigit(static_cast<unsigned char>(c))) return false;
    }
    return true;
}

bool readBracket(std::string_view s, std::size_t& pos, std::string_view& out,
                 parse_error& err) noexcept {
    if (pos >= s.size() || s[pos] != '[') {
        err = (pos == 0) ? parse_error::no_leading_bracket : parse_error::field_count_mismatch;
        return false;
    }
    const std::size_t close = s.find(']', pos + 1);
    if (close == std::string_view::npos) {
        err = parse_error::unclosed_bracket;      // OpenBraceLeak
        return false;
    }
    out = s.substr(pos + 1, close - pos - 1);
    pos = close + 1;
    return true;
}

// Reads a fixed-width 2-digit field and range-checks it. A timestamp whose
// minute or second field is garbage is a corrupt line, even if the hour parses.
bool read2Digits(std::string_view ts, std::size_t at, int lo, int hi, int& out) noexcept {
    if (at + 2 > ts.size()) return false;
    if (!std::isdigit(static_cast<unsigned char>(ts[at])) ||
        !std::isdigit(static_cast<unsigned char>(ts[at + 1]))) {
        return false;
    }
    int v = 0;
    // Integer from_chars is available on GCC 9.4 (float overload is not).
    const auto r = std::from_chars(ts.data() + at, ts.data() + at + 2, v);
    if (r.ec != std::errc{} || v < lo || v > hi) return false;
    out = v;
    return true;
}

bool parseHour(std::string_view ts, int& hour, std::string_view& date,
               parse_error& err) noexcept {
    // Expected: YYYY-MM-DD_HH:MM:SS.ffffff  -> minimum length 19
    constexpr std::size_t TS_MIN_LEN = 19;
    constexpr std::size_t OFF_HOUR = 11, OFF_MIN = 14, OFF_SEC = 17;
    constexpr int MAX_HOUR = 23, MAX_MINUTE = 59, MAX_SECOND = 60;  // 60 == leap second

    if (ts.size() < TS_MIN_LEN || ts[4] != '-' || ts[7] != '-' || ts[10] != '_' ||
        ts[13] != ':' || ts[16] != ':') {
        err = parse_error::bad_timestamp;
        return false;
    }
    int h = 0, mi = 0, sec = 0, mon = 0, day = 0;
    if (!read2Digits(ts, 5, 1, 12, mon) || !read2Digits(ts, 8, 1, 31, day) ||
        !read2Digits(ts, OFF_HOUR, 0, MAX_HOUR, h) ||
        !read2Digits(ts, OFF_MIN,  0, MAX_MINUTE, mi) ||
        !read2Digits(ts, OFF_SEC,  0, MAX_SECOND, sec)) {
        err = parse_error::bad_timestamp;
        return false;
    }
    hour = h;
    date = ts.substr(0, 10);
    return true;
}

// Accepts only [+-]?digits[.digits][(e|E)[+-]digits] - the shape this log uses.
bool isPlainDecimal(std::string_view s) noexcept {
    std::size_t i = 0;
    if (i < s.size() && (s[i] == '+' || s[i] == '-')) ++i;
    std::size_t digits = 0;
    while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) { ++i; ++digits; }
    if (i < s.size() && s[i] == '.') {
        ++i;
        while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) { ++i; ++digits; }
    }
    if (digits == 0) return false;
    if (i < s.size() && (s[i] == 'e' || s[i] == 'E')) {
        ++i;
        if (i < s.size() && (s[i] == '+' || s[i] == '-')) ++i;
        std::size_t expDigits = 0;
        while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) { ++i; ++expDigits; }
        if (expDigits == 0) return false;
    }
    return i == s.size();
}

} // namespace

std::optional<log_record> parseLine(std::string_view line, parse_error& err) noexcept {
    err = parse_error::ok;

    if (line.empty()) { err = parse_error::empty_line; return std::nullopt; }

    // Whitespace-only lines are treated as empty rather than corrupt.
    bool onlyWs = true;
    for (const char c : line) {
        if (c != ' ' && c != '\t' && c != '\r') { onlyWs = false; break; }
    }
    if (onlyWs) { err = parse_error::empty_line; return std::nullopt; }

    if (line.front() != '[') { err = parse_error::no_leading_bracket; return std::nullopt; }

    log_record rec;
    std::size_t pos = 0;
    std::string_view ts, pid, tid, seq;

    const bool hasTag = line.find("BYDA::") != std::string_view::npos;

    if (!readBracket(line, pos, ts,  err)) return std::nullopt;
    if (!readBracket(line, pos, pid, err)) { if (!hasTag) err = parse_error::no_module_tag; return std::nullopt; }
    if (!readBracket(line, pos, tid, err)) { if (!hasTag) err = parse_error::no_module_tag; return std::nullopt; }
    if (!readBracket(line, pos, seq, err)) { if (!hasTag) err = parse_error::no_module_tag; return std::nullopt; }

    // pid/tid/seq must be pure integers. When a closing ']' is missing, find(']')
    // silently swallows the rest of the line (e.g. "1885246073 BYDA::X: rfLane[3"),
    // so this check is what actually detects the unclosed bracket.
    if (!allDigits(pid) || !allDigits(tid) || !allDigits(seq)) {
        err = parse_error::unclosed_bracket;
        return std::nullopt;
    }

    if (!parseHour(ts, rec.hour, rec.date, err)) return std::nullopt;
    rec.timestamp = ts;

    // " BYDA::Module: message"
    static constexpr std::string_view TAG = "BYDA::";
    const std::size_t tag = line.find(TAG, pos);
    if (tag == std::string_view::npos) { err = parse_error::no_module_tag; return std::nullopt; }

    const std::size_t modStart = tag + TAG.size();
    std::size_t modEnd = modStart;
    while (modEnd < line.size() &&
           (std::isalnum(static_cast<unsigned char>(line[modEnd])) || line[modEnd] == '_')) {
        ++modEnd;
    }
    if (modEnd == modStart) { err = parse_error::no_module_tag; return std::nullopt; }

    rec.module = line.substr(modStart, modEnd - modStart);
    rec.message = (modEnd < line.size()) ? line.substr(modEnd) : std::string_view{};
    return rec;
}

bool extractNumeric(std::string_view line, std::string_view key,
                    double& out, parse_error& err) noexcept {
    err = parse_error::ok;

    // Find "key[" ensuring it is not a suffix of a longer identifier.
    std::size_t at = 0;
    std::size_t open = std::string_view::npos;
    while (true) {
        const std::size_t f = line.find(key, at);
        if (f == std::string_view::npos) return false;
        const std::size_t after = f + key.size();
        if (after < line.size() && line[after] == '[') {
            const bool boundaryOk =
                (f == 0) || !(std::isalnum(static_cast<unsigned char>(line[f - 1])) ||
                              line[f - 1] == '_');
            if (boundaryOk) { open = after; break; }
        }
        at = f + 1;
    }
    if (open == std::string_view::npos) return false;

    const std::size_t close = line.find(']', open + 1);
    if (close == std::string_view::npos) { err = parse_error::unclosed_bracket; return false; }

    const std::string_view token = line.substr(open + 1, close - open - 1);
    if (token.empty()) { err = parse_error::bad_number; return false; }

    // strtod is far more permissive than this log format: it accepts "0x1A",
    // "inf", "nan", and leading whitespace. Screen the token first so those are
    // reported as BadNumber instead of silently becoming a measurement.
    if (!isPlainDecimal(token)) { err = parse_error::bad_number; return false; }

    // strtod requires NUL termination; std::from_chars(double) needs GCC 11+.
    std::array<char, 64> tmp{};
    if (token.size() >= tmp.size()) { err = parse_error::bad_number; return false; }
    std::memcpy(tmp.data(), token.data(), token.size());
    tmp[token.size()] = '\0';

    errno = 0;
    char* endp = nullptr;
    const double v = std::strtod(tmp.data(), &endp);

    if (endp == tmp.data())                { err = parse_error::bad_number;  return false; }
    if (endp && *endp != '\0')             { err = parse_error::bad_number;  return false; }
    // ERANGE covers two very different cases: overflow (|v| == HUGE_VAL, a real
    // out-of-range reading) and underflow (a denormal rounded towards zero, which
    // is a perfectly usable measurement). Only the first one is an anomaly.
    if (errno == ERANGE && std::abs(v) > 1.0) { err = parse_error::out_of_range; return false; }
    if (!std::isfinite(v))                 { err = parse_error::non_finite;  return false; }
    if (v < SPD_MIN || v > SPD_MAX)        { err = parse_error::out_of_range; return false; }

    out = v;
    return true;
}

} // namespace byda
