#include "Socket.hpp"

#include <cerrno>
#include <cstring>
#include <string>

#ifndef _WIN32
#  include <fcntl.h>
#  include <poll.h>
#  include <sys/time.h>
#endif

#include <chrono>
#include <thread>

namespace byda {

NetStack::NetStack() {
#ifdef _WIN32
    WSADATA d{};
    _ok = (::WSAStartup(MAKEWORD(2, 2), &d) == 0);
#endif
}
NetStack::~NetStack() {
#ifdef _WIN32
    if (_ok) ::WSACleanup();
#endif
}

void UniqueSocket::reset(socket_t s) noexcept {
    if (_s != BYDA_INVALID_SOCKET && _s != s) {
#ifdef _WIN32
        ::closesocket(_s);
#else
        ::close(_s);
#endif
    }
    _s = s;
}

void shutdownSocket(socket_t s) noexcept {
    if (s == BYDA_INVALID_SOCKET) return;
#ifdef _WIN32
    ::shutdown(s, SD_BOTH);
#else
    ::shutdown(s, SHUT_RDWR);
#endif
}

void UniqueSocket::shutdownBoth() noexcept { shutdownSocket(_s); }

const char* toString(io_result r) noexcept {
    switch (r) {
        case io_result::ok:        return "Ok";
        case io_result::closed:    return "Closed";
        case io_result::timeout:   return "Timeout";
        case io_result::cancelled: return "Cancelled";
        default:                  return "Error";
    }
}

namespace {

bool setTimeout(socket_t s, int optname, int ms) noexcept {
#ifdef _WIN32
    DWORD tv = static_cast<DWORD>(ms);
    return ::setsockopt(s, SOL_SOCKET, optname, reinterpret_cast<const char*>(&tv), sizeof(tv)) == 0;
#else
    struct timeval tv{};
    tv.tv_sec  = ms / 1000;
    tv.tv_usec = (ms % 1000) * 1000;
    return ::setsockopt(s, SOL_SOCKET, optname, &tv, sizeof(tv)) == 0;
#endif
}

bool wouldBlock() noexcept {
#ifdef _WIN32
    const int e = ::WSAGetLastError();
    return e == WSAEWOULDBLOCK || e == WSAETIMEDOUT;
#else
    return errno == EAGAIN || errno == EWOULDBLOCK;
#endif
}

bool interrupted() noexcept {
#ifdef _WIN32
    return false;
#else
    return errno == EINTR;
#endif
}

} // namespace

bool setRecvTimeout(socket_t s, int ms) noexcept { return setTimeout(s, SO_RCVTIMEO, ms); }
bool setSendTimeout(socket_t s, int ms) noexcept { return setTimeout(s, SO_SNDTIMEO, ms); }

// --- non-blocking connect helpers ------------------------------------------------
namespace {

constexpr int CONNECT_POLL_SLICE_MS = 100;   // cancellation granularity

bool setNonBlocking(socket_t s, bool on) noexcept {
#ifdef _WIN32
    u_long mode = on ? 1u : 0u;
    return ::ioctlsocket(s, FIONBIO, &mode) == 0;
#else
    const int flags = ::fcntl(s, F_GETFL, 0);
    if (flags < 0) return false;
    const int wanted = on ? (flags | O_NONBLOCK) : (flags & ~O_NONBLOCK);
    return ::fcntl(s, F_SETFL, wanted) == 0;
#endif
}

bool connectPending() noexcept {
#ifdef _WIN32
    return ::WSAGetLastError() == WSAEWOULDBLOCK;
#else
    return errno == EINPROGRESS || errno == EINTR;
#endif
}

// Waits for the socket to become writable. Returns 1 = writable, 0 = timeout,
// -1 = cancelled.
int waitWritable(socket_t s, int timeoutMs, const std::atomic<bool>* cancel) noexcept {
    int waited = 0;
    while (waited < timeoutMs) {
        if (cancel != nullptr && cancel->load(std::memory_order_acquire)) return -1;
        const int slice = (timeoutMs - waited < CONNECT_POLL_SLICE_MS)
                              ? (timeoutMs - waited) : CONNECT_POLL_SLICE_MS;
#ifdef _WIN32
        fd_set wfds;
        FD_ZERO(&wfds);
        FD_SET(s, &wfds);
        timeval tv{};
        tv.tv_sec  = slice / 1000;
        tv.tv_usec = (slice % 1000) * 1000;
        const int r = ::select(0, nullptr, &wfds, nullptr, &tv);
#else
        pollfd pfd{};
        pfd.fd     = s;
        pfd.events = POLLOUT;
        const int r = ::poll(&pfd, 1, slice);
#endif
        if (r > 0) return 1;
        if (r < 0 && !interrupted()) return 0;
        waited += slice;
    }
    return 0;
}

bool socketError(socket_t s, int& errOut) noexcept {
    errOut = 0;
#ifdef _WIN32
    int len = static_cast<int>(sizeof(errOut));
    return ::getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&errOut), &len) == 0;
#else
    socklen_t len = sizeof(errOut);
    return ::getsockopt(s, SOL_SOCKET, SO_ERROR, &errOut, &len) == 0;
#endif
}

} // namespace

UniqueSocket connectTo(const std::string& host, std::uint16_t port, int timeoutMs,
                       std::string& errOut, const std::atomic<bool>* cancel) {
    addrinfo hints{};
    hints.ai_family   = AF_INET;
    hints.ai_socktype = SOCK_STREAM;

    addrinfo* rawList = nullptr;
    const std::string portStr = std::to_string(port);
    const int rc = ::getaddrinfo(host.c_str(), portStr.c_str(), &hints, &rawList);
    if (rc != 0 || rawList == nullptr) {
        errOut = "resolve failed: " + host;
        return UniqueSocket();
    }
    // getaddrinfo allocates internally; freeaddrinfo is its matching release.
    struct AddrInfoGuard {
        addrinfo* p;
        ~AddrInfoGuard() { if (p != nullptr) ::freeaddrinfo(p); }
    } guard{rawList};

    bool timedOut  = false;
    bool cancelled = false;

    for (addrinfo* ai = rawList; ai != nullptr; ai = ai->ai_next) {
        if (cancel != nullptr && cancel->load(std::memory_order_acquire)) { cancelled = true; break; }

        UniqueSocket s(::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol));
        if (!s) continue;
        if (!setNonBlocking(s.get(), true)) continue;

        bool connected = false;
        if (::connect(s.get(), ai->ai_addr, static_cast<int>(ai->ai_addrlen)) == 0) {
            connected = true;
        } else if (connectPending()) {
            const int w = waitWritable(s.get(), timeoutMs, cancel);
            if (w < 0) { cancelled = true; break; }
            if (w == 0) { timedOut = true; continue; }
            int soErr = 0;
            connected = socketError(s.get(), soErr) && soErr == 0;
        }
        if (!connected) continue;

        // Back to blocking mode: the rest of the client relies on SO_RCVTIMEO.
        if (!setNonBlocking(s.get(), false)) continue;
        setRecvTimeout(s.get(), timeoutMs);
        setSendTimeout(s.get(), timeoutMs);

        int one = 1;
        ::setsockopt(s.get(), IPPROTO_TCP, TCP_NODELAY,
                     reinterpret_cast<const char*>(&one), sizeof(one));
        return s;
    }

    if (cancelled)      errOut = "connect cancelled";
    else if (timedOut)  errOut = "connect timed out after " + std::to_string(timeoutMs) +
                                 "ms: " + host + ":" + portStr;
    else                errOut = "connect failed: " + host + ":" + portStr;
    return UniqueSocket();
}

io_result recvExact(socket_t s, void* dst, std::size_t n, const std::atomic<bool>& cancel) {
    auto* p = static_cast<unsigned char*>(dst);
    std::size_t got = 0;
    while (got < n) {
        if (cancel.load(std::memory_order_relaxed)) return io_result::cancelled;
#ifdef _WIN32
        const int r = ::recv(s, reinterpret_cast<char*>(p + got), static_cast<int>(n - got), 0);
#else
        const ssize_t r = ::recv(s, p + got, n - got, 0);
#endif
        if (r > 0) { got += static_cast<std::size_t>(r); continue; }
        if (r == 0) return io_result::closed;
        if (interrupted()) continue;
        if (wouldBlock()) return io_result::timeout;
        return io_result::error;
    }
    return io_result::ok;
}

io_result sendAll(socket_t s, const void* src, std::size_t n, const std::atomic<bool>& cancel) {
    const auto* p = static_cast<const unsigned char*>(src);
    std::size_t sent = 0;
    while (sent < n) {
        if (cancel.load(std::memory_order_relaxed)) return io_result::cancelled;
#ifdef _WIN32
        const int r = ::send(s, reinterpret_cast<const char*>(p + sent),
                             static_cast<int>(n - sent), 0);
#else
        const ssize_t r = ::send(s, p + sent, n - sent, MSG_NOSIGNAL);
#endif
        if (r > 0) { sent += static_cast<std::size_t>(r); continue; }
        if (interrupted()) continue;
        if (wouldBlock()) return io_result::timeout;
        return io_result::error;
    }
    return io_result::ok;
}

} // namespace byda
