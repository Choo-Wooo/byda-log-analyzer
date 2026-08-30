/**
 * @file LineSplitter.hpp
 * @brief Splits a byte stream into lines without allocating per line.
 * Completed lines are handed to the callback as std::string_view (zero copy).
 *
 * Guarantees that matter to the caller:
 *  * every emitted line carries its exact byte offset in the original stream,
 *    including the bytes eaten by '\n' / "\r\n" and by over-long-line truncation;
 *  * a line longer than MAX_LINE is emitted with truncated == true so the caller
 *    can report it as an OVERSIZE anomaly instead of silently accepting a prefix.
 */
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

namespace byda {

/// @brief One completed line handed to the caller.
struct split_line {
    std::string_view text;              // view into _carry or into the caller's chunk
    bool             truncated = false; // line exceeded MAX_LINE and was cut
    std::uint64_t    offset    = 0;     // byte offset of the first byte of the line
};

/// @brief Splits a byte stream into lines with exact offsets and truncation reporting.
class LineSplitter {
public:
    static constexpr std::size_t MAX_LINE = 8u * 1024u;

    /// @brief fn(const split_line&)
    template <typename Fn>
    void feed(std::string_view chunk, Fn&& fn) {
        while (!chunk.empty()) {
            const std::size_t nl = chunk.find('\n');
            if (nl == std::string_view::npos) {
                appendCarry(chunk);
                _streamPos += chunk.size();
                return;
            }

            const std::string_view line = chunk.substr(0, nl);
            const std::size_t consumed  = nl + 1;

            if (_carry.empty() && !_overflow) {
                // Whole line arrived inside this chunk: zero copy.
                if (line.size() > MAX_LINE) {
                    emit(trimCr(line.substr(0, MAX_LINE)), true, _streamPos, fn);
                } else {
                    emit(trimCr(line), false, _streamPos, fn);
                }
            } else {
                // Line straddled a chunk boundary: complete it from _carry.
                if (!_overflow && _carry.size() + line.size() <= MAX_LINE) {
                    _carry.append(line.data(), line.size());
                    emit(trimCr(std::string_view(_carry)), false, _lineStart, fn);
                } else {
                    emit(trimCr(std::string_view(_carry)), true, _lineStart, fn);
                }
                _carry.clear();
                _overflow = false;
            }

            _streamPos += consumed;
            chunk.remove_prefix(consumed);
            _lineStart = _streamPos;
        }
    }

    template <typename Fn>
    void flush(Fn&& fn) {
        if (!_carry.empty()) {
            emit(trimCr(std::string_view(_carry)), _overflow, _lineStart, fn);
            _carry.clear();
            _overflow = false;
        }
    }

    /// @brief Bytes consumed so far; lets the caller cross-check its own accounting.
    std::uint64_t streamOffset() const noexcept { return _streamPos; }

private:
    static std::string_view trimCr(std::string_view s) noexcept {
        if (!s.empty() && s.back() == '\r') s.remove_suffix(1);
        return s;
    }

    template <typename Fn>
    void emit(std::string_view text, bool truncated, std::uint64_t offset, Fn& fn) {
        split_line l;
        l.text      = text;
        l.truncated = truncated;
        l.offset    = offset;
        fn(l);
    }

    void appendCarry(std::string_view chunk) {
        if (_carry.empty() && !_overflow) _lineStart = _streamPos;
        if (_overflow) return;                       // already poisoned; drop until next '\n'
        if (_carry.size() + chunk.size() > MAX_LINE) {
            // Runaway line with no newline: keep a bounded prefix, mark overflow.
            const std::size_t room = (MAX_LINE > _carry.size()) ? (MAX_LINE - _carry.size()) : 0;
            _carry.append(chunk.data(), room);
            _overflow = true;
            return;
        }
        _carry.append(chunk.data(), chunk.size());
    }

    std::string   _carry;
    bool          _overflow  = false;
    std::uint64_t _streamPos = 0;   // absolute offset of the next unconsumed byte
    std::uint64_t _lineStart = 0;   // absolute offset of the line currently in _carry
};

} // namespace byda
