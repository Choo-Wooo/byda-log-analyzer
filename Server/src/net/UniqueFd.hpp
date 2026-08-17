// RAII owner for a POSIX file descriptor.
// Guarantees the socket is closed on every exit path (return, throw, cancel),
// which is what makes the "release all resources on network failure" requirement hold.
#ifndef BYDA_UNIQUE_FD_HPP
#define BYDA_UNIQUE_FD_HPP

#include <unistd.h>
#include <utility>

namespace byda {

class UniqueFd {
public:
    UniqueFd() noexcept = default;
    explicit UniqueFd(int fd) noexcept : fd_(fd) {}
    ~UniqueFd() { reset(); }

    UniqueFd(const UniqueFd&)            = delete;
    UniqueFd& operator=(const UniqueFd&) = delete;

    UniqueFd(UniqueFd&& o) noexcept : fd_(o.release()) {}
    UniqueFd& operator=(UniqueFd&& o) noexcept {
        if (this != &o) reset(o.release());
        return *this;
    }

    int  get()     const noexcept { return fd_; }
    bool valid()   const noexcept { return fd_ >= 0; }
    explicit operator bool() const noexcept { return valid(); }

    int release() noexcept { const int t = fd_; fd_ = -1; return t; }

    void reset(int fd = -1) noexcept {
        if (fd_ >= 0 && fd_ != fd) ::close(fd_);
        fd_ = fd;
    }

private:
    int fd_ = -1;
};

} // namespace byda
#endif
