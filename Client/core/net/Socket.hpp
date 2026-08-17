// One socket abstraction for Winsock and POSIX, both RAII-owned.
#ifndef BYDA_CLIENT_SOCKET_HPP
#define BYDA_CLIENT_SOCKET_HPP

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <winsock2.h>
#  include <ws2tcpip.h>
   using socket_t = SOCKET;
#  define BYDA_INVALID_SOCKET INVALID_SOCKET
#else
#  include <netdb.h>
#  include <netinet/in.h>
#  include <netinet/tcp.h>
#  include <sys/socket.h>
#  include <unistd.h>
   using socket_t = int;
#  define BYDA_INVALID_SOCKET (-1)
#endif

namespace byda {

// Initializes Winsock once per process; no-op elsewhere.
class NetStack {
public:
    NetStack();
    ~NetStack();
    NetStack(const NetStack&)            = delete;
    NetStack& operator=(const NetStack&) = delete;
    bool ok() const noexcept { return ok_; }
private:
    bool ok_ = true;
};

class UniqueSocket {
public:
    UniqueSocket() noexcept = default;
    explicit UniqueSocket(socket_t s) noexcept : s_(s) {}
    ~UniqueSocket() { reset(); }

    UniqueSocket(const UniqueSocket&)            = delete;
    UniqueSocket& operator=(const UniqueSocket&) = delete;

    UniqueSocket(UniqueSocket&& o) noexcept : s_(o.release()) {}
    UniqueSocket& operator=(UniqueSocket&& o) noexcept {
        if (this != &o) reset(o.release());
        return *this;
    }

    socket_t get() const noexcept { return s_; }
    bool valid() const noexcept { return s_ != BYDA_INVALID_SOCKET; }
    explicit operator bool() const noexcept { return valid(); }

    socket_t release() noexcept { const socket_t t = s_; s_ = BYDA_INVALID_SOCKET; return t; }
    void reset(socket_t s = BYDA_INVALID_SOCKET) noexcept;
    void shutdownBoth() noexcept;

private:
    socket_t s_ = BYDA_INVALID_SOCKET;
};

enum class IoResult { Ok, Closed, Timeout, Cancelled, Error };
const char* toString(IoResult r) noexcept;

UniqueSocket connectTo(const std::string& host, std::uint16_t port, int timeoutMs,
                       std::string& errOut);

bool setRecvTimeout(socket_t s, int ms) noexcept;
bool setSendTimeout(socket_t s, int ms) noexcept;

IoResult recvExact(socket_t s, void* dst, std::size_t n, const std::atomic<bool>& cancel);
IoResult sendAll(socket_t s, const void* src, std::size_t n, const std::atomic<bool>& cancel);

} // namespace byda
#endif
