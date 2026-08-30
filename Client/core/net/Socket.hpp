/**
 * @file Socket.hpp
 * @brief One socket abstraction for Winsock and POSIX, both RAII-owned.
 */
#pragma once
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

/// @brief Initializes Winsock once per process; no-op elsewhere.
class NetStack {
public:
    NetStack();
    ~NetStack();
    NetStack(const NetStack&)            = delete;
    NetStack& operator=(const NetStack&) = delete;
    bool ok() const noexcept { return _ok; }
private:
    bool _ok = true;
};

/// @brief Move-only owner of a platform socket handle.
class UniqueSocket {
public:
    UniqueSocket() noexcept = default;
    explicit UniqueSocket(socket_t s) noexcept : _s(s) {}
    ~UniqueSocket() { reset(); }

    UniqueSocket(const UniqueSocket&)            = delete;
    UniqueSocket& operator=(const UniqueSocket&) = delete;

    UniqueSocket(UniqueSocket&& o) noexcept : _s(o.release()) {}
    UniqueSocket& operator=(UniqueSocket&& o) noexcept {
        if (this != &o) reset(o.release());
        return *this;
    }

    socket_t get() const noexcept { return _s; }
    bool valid() const noexcept { return _s != BYDA_INVALID_SOCKET; }
    explicit operator bool() const noexcept { return valid(); }

    socket_t release() noexcept { const socket_t t = _s; _s = BYDA_INVALID_SOCKET; return t; }
    void reset(socket_t s = BYDA_INVALID_SOCKET) noexcept;
    void shutdownBoth() noexcept;

private:
    socket_t _s = BYDA_INVALID_SOCKET;
};

/// @brief Outcome of a blocking socket operation; failures are values, never exceptions.
enum class io_result { ok, closed, timeout, cancelled, error };
const char* toString(io_result r) noexcept;

/**
 * @brief Half-closes a socket owned somewhere else. This is what makes cancellation
 * work: a peer thread blocked in recv()/send() returns immediately instead of
 * waiting out SO_RCVTIMEO (guideline 13.4).
 */
void shutdownSocket(socket_t s) noexcept;

/**
 * @brief Non-blocking connect + bounded wait, so timeoutMs is actually honoured (a
 * blocking ::connect() ignores SO_RCVTIMEO and can hang for the kernel's own
 * SYN retry budget, ~2 minutes). Aborts early when *cancel becomes true.
 */
/// @param host   host name or dotted address
/// @param port   TCP port
/// @param timeoutMs maximum time to spend on the connect attempt
/// @param errOut human readable reason when the returned socket is invalid
/// @param cancel optional flag polled while waiting; may be nullptr
/// @return a connected socket, or an invalid one on timeout/cancel/failure
UniqueSocket connectTo(const std::string& host, std::uint16_t port, int timeoutMs,
                       std::string& errOut, const std::atomic<bool>* cancel = nullptr);

bool setRecvTimeout(socket_t s, int ms) noexcept;
bool setSendTimeout(socket_t s, int ms) noexcept;

io_result recvExact(socket_t s, void* dst, std::size_t n, const std::atomic<bool>& cancel);
io_result sendAll(socket_t s, const void* src, std::size_t n, const std::atomic<bool>& cancel);

} // namespace byda
