// Splits a byte stream into lines without allocating per line.
// Completed lines are handed to the callback as std::string_view (zero copy).
#ifndef BYDA_LINE_SPLITTER_HPP
#define BYDA_LINE_SPLITTER_HPP

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>

namespace byda {

class LineSplitter {
public:
    static constexpr std::size_t kMaxLine = 8u * 1024u;

    // fn(std::string_view line, bool truncated)
    template <typename Fn>
    void feed(std::string_view chunk, Fn&& fn) {
        while (!chunk.empty()) {
            const std::size_t nl = chunk.find('\n');
            if (nl == std::string_view::npos) {
                appendCarry(chunk, std::forward<Fn>(fn));
                return;
            }
            std::string_view line = chunk.substr(0, nl);
            chunk.remove_prefix(nl + 1);

            if (carry_.empty()) {
                emit(trimCr(line), false, std::forward<Fn>(fn));
            } else {
                // Line straddled a chunk boundary: complete it from carry_.
                if (!overflow_ && carry_.size() + line.size() <= kMaxLine) {
                    carry_.append(line.data(), line.size());
                    emit(trimCr(std::string_view(carry_)), false, std::forward<Fn>(fn));
                } else {
                    emit(trimCr(std::string_view(carry_)), true, std::forward<Fn>(fn));
                }
                carry_.clear();
                overflow_ = false;
            }
        }
    }

    template <typename Fn>
    void flush(Fn&& fn) {
        if (!carry_.empty()) {
            emit(trimCr(std::string_view(carry_)), overflow_, std::forward<Fn>(fn));
            carry_.clear();
            overflow_ = false;
        }
    }

private:
    static std::string_view trimCr(std::string_view s) noexcept {
        if (!s.empty() && s.back() == '\r') s.remove_suffix(1);
        return s;
    }

    template <typename Fn>
    void emit(std::string_view line, bool truncated, Fn&& fn) {
        fn(line, truncated);
    }

    template <typename Fn>
    void appendCarry(std::string_view chunk, Fn&&) {
        if (overflow_) return;                       // already poisoned; drop until next '\n'
        if (carry_.size() + chunk.size() > kMaxLine) {
            // Runaway line with no newline: keep a bounded prefix, mark overflow.
            const std::size_t room = (kMaxLine > carry_.size()) ? (kMaxLine - carry_.size()) : 0;
            carry_.append(chunk.data(), room);
            overflow_ = true;
            return;
        }
        carry_.append(chunk.data(), chunk.size());
    }

    std::string carry_;
    bool        overflow_ = false;
};

} // namespace byda
#endif
