/**
 * @file UniqueFd.hpp
 * @brief RAII owner for a POSIX file descriptor.
 * Guarantees the socket is closed on every exit path (return, throw, cancel),
 * which is what makes the "release all resources on network failure" requirement hold.
 */
#pragma once
#include <unistd.h>
#include <utility>

namespace byda {

/// @brief Move-only owner of a POSIX file descriptor.
class UniqueFd {
public:
    UniqueFd() noexcept = default;
    explicit UniqueFd(int fd) noexcept : _fd(fd) {}
    ~UniqueFd() { reset(); }

    UniqueFd(const UniqueFd&)            = delete;
    UniqueFd& operator=(const UniqueFd&) = delete;

    UniqueFd(UniqueFd&& o) noexcept : _fd(o.release()) {}
    UniqueFd& operator=(UniqueFd&& o) noexcept {
        if (this != &o) reset(o.release());
        return *this;
    }

    int  get()     const noexcept { return _fd; }
    bool valid()   const noexcept { return _fd >= 0; }
    explicit operator bool() const noexcept { return valid(); }

    int release() noexcept { const int t = _fd; _fd = -1; return t; }

    void reset(int fd = -1) noexcept {
        if (_fd >= 0 && _fd != fd) ::close(_fd);
        _fd = fd;
    }

private:
    int _fd = -1;
};

} // namespace byda
