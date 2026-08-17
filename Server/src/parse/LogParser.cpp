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
                 ParseError& err) noexcept {
    if (pos >= s.size() || s[pos] != '[') {
        err = (pos == 0) ? ParseError::NoLeadingBracket : ParseError::FieldCountMismatch;
        return false;
    }
    const std::size_t close = s.find(']', pos + 1);
    if (close == std::string_view::npos) {
        err = ParseError::UnclosedBracket;      // OpenBraceLeak
        return false;
    }
    out = s.substr(pos + 1, close - pos - 1);
    pos = close + 1;
    return true;
}

bool parseHour(std::string_view ts, int& hour, std::string_view& date,
               ParseError& err) noexcept {
    // Expected: YYYY-MM-DD_HH:MM:SS.ffffff  -> minimum length 19
    if (ts.size() < 19 || ts[4] != '-' || ts[7] != '-' || ts[10] != '_' || ts[13] != ':') {
        err = ParseError::BadTimestamp;
        return false;
    }
    const char* b = ts.data() + 11;
    int h = 0;
    // Integer from_chars is available on GCC 9.4 (float overload is not).
    const auto r = std::from_chars(b, b + 2, h);
    if (r.ec != std::errc{} || h < 0 || h > 23) {
        err = ParseError::BadTimestamp;
        return false;
    }
    hour = h;
    date = ts.substr(0, 10);
    return true;
}

} // namespace

std::optional<LogRecord> parseLine(std::string_view line, ParseError& err) noexcept {
    err = ParseError::Ok;

    if (line.empty()) { err = ParseError::EmptyLine; return std::nullopt; }

    // Whitespace-only lines are treated as empty rather than corrupt.
    bool onlyWs = true;
    for (const char c : line) {
        if (c != ' ' && c != '\t' && c != '\r') { onlyWs = false; break; }
    }
    if (onlyWs) { err = ParseError::EmptyLine; return std::nullopt; }

    if (line.front() != '[') { err = ParseError::NoLeadingBracket; return std::nullopt; }

    LogRecord rec;
    std::size_t pos = 0;
    std::string_view ts, pid, tid, seq;

    const bool hasTag = line.find("BYDA::") != std::string_view::npos;

    if (!readBracket(line, pos, ts,  err)) return std::nullopt;
    if (!readBracket(line, pos, pid, err)) { if (!hasTag) err = ParseError::NoModuleTag; return std::nullopt; }
    if (!readBracket(line, pos, tid, err)) { if (!hasTag) err = ParseError::NoModuleTag; return std::nullopt; }
    if (!readBracket(line, pos, seq, err)) { if (!hasTag) err = ParseError::NoModuleTag; return std::nullopt; }

    // pid/tid/seq must be pure integers. When a closing ']' is missing, find(']')
    // silently swallows the rest of the line (e.g. "1885246073 BYDA::X: rfLane[3"),
    // so this check is what actually detects the unclosed bracket.
    if (!allDigits(pid) || !allDigits(tid) || !allDigits(seq)) {
        err = ParseError::UnclosedBracket;
        return std::nullopt;
    }

    if (!parseHour(ts, rec.hour, rec.date, err)) return std::nullopt;
    rec.timestamp = ts;

    // " BYDA::Module: message"
    static constexpr std::string_view kTag = "BYDA::";
    const std::size_t tag = line.find(kTag, pos);
    if (tag == std::string_view::npos) { err = ParseError::NoModuleTag; return std::nullopt; }

    const std::size_t modStart = tag + kTag.size();
    std::size_t modEnd = modStart;
    while (modEnd < line.size() &&
           (std::isalnum(static_cast<unsigned char>(line[modEnd])) || line[modEnd] == '_')) {
        ++modEnd;
    }
    if (modEnd == modStart) { err = ParseError::NoModuleTag; return std::nullopt; }

    rec.module = line.substr(modStart, modEnd - modStart);
    rec.message = (modEnd < line.size()) ? line.substr(modEnd) : std::string_view{};
    return rec;
}

bool extractNumeric(std::string_view line, std::string_view key,
                    double& out, ParseError& err) noexcept {
    err = ParseError::Ok;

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
    if (close == std::string_view::npos) { err = ParseError::UnclosedBracket; return false; }

    const std::string_view token = line.substr(open + 1, close - open - 1);
    if (token.empty()) { err = ParseError::BadNumber; return false; }

    // strtod requires NUL termination; std::from_chars(double) needs GCC 11+.
    std::array<char, 64> tmp{};
    if (token.size() >= tmp.size()) { err = ParseError::BadNumber; return false; }
    std::memcpy(tmp.data(), token.data(), token.size());
    tmp[token.size()] = '\0';

    errno = 0;
    char* endp = nullptr;
    const double v = std::strtod(tmp.data(), &endp);

    if (endp == tmp.data())                { err = ParseError::BadNumber;  return false; }
    while (endp && *endp == ' ') ++endp;
    if (endp && *endp != '\0')             { err = ParseError::BadNumber;  return false; }
    if (errno == ERANGE)                   { err = ParseError::OutOfRange; return false; }
    if (!std::isfinite(v))                 { err = ParseError::NonFinite;  return false; }
    if (v < kSpdMin || v > kSpdMax)        { err = ParseError::OutOfRange; return false; }

    out = v;
    return true;
}

} // namespace byda
