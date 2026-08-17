#include "Socket.hpp"

#include <cerrno>
#include <cstring>
#include <string>

#ifndef _WIN32
#  include <sys/time.h>
#endif

namespace byda {

NetStack::NetStack() {
#ifdef _WIN32
    WSADATA d{};
    ok_ = (::WSAStartup(MAKEWORD(2, 2), &d) == 0);
#endif
}
NetStack::~NetStack() {
#ifdef _WIN32
    if (ok_) ::WSACleanup();
#endif
}

void UniqueSocket::reset(socket_t s) noexcept {
    if (s_ != BYDA_INVALID_SOCKET && s_ != s) {
#ifdef _WIN32
        ::closesocket(s_);
#else
        ::close(s_);
#endif
    }
    s_ = s;
}

void UniqueSocket::shutdownBoth() noexcept {
    if (s_ == BYDA_INVALID_SOCKET) return;
#ifdef _WIN32
    ::shutdown(s_, SD_BOTH);
#else
    ::shutdown(s_, SHUT_RDWR);
#endif
}

const char* toString(IoResult r) noexcept {
    switch (r) {
        case IoResult::Ok:        return "Ok";
        case IoResult::Closed:    return "Closed";
        case IoResult::Timeout:   return "Timeout";
        case IoResult::Cancelled: return "Cancelled";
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

UniqueSocket connectTo(const std::string& host, std::uint16_t port, int timeoutMs,
                       std::string& errOut) {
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

    for (addrinfo* ai = rawList; ai != nullptr; ai = ai->ai_next) {
        UniqueSocket s(::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol));
        if (!s) continue;

        setRecvTimeout(s.get(), timeoutMs);
        setSendTimeout(s.get(), timeoutMs);

        if (::connect(s.get(), ai->ai_addr, static_cast<int>(ai->ai_addrlen)) == 0) {
            int one = 1;
            ::setsockopt(s.get(), IPPROTO_TCP, TCP_NODELAY,
                         reinterpret_cast<const char*>(&one), sizeof(one));
            return s;
        }
    }
    errOut = "connect failed: " + host + ":" + portStr;
    return UniqueSocket();
}

IoResult recvExact(socket_t s, void* dst, std::size_t n, const std::atomic<bool>& cancel) {
    auto* p = static_cast<unsigned char*>(dst);
    std::size_t got = 0;
    while (got < n) {
        if (cancel.load(std::memory_order_relaxed)) return IoResult::Cancelled;
#ifdef _WIN32
        const int r = ::recv(s, reinterpret_cast<char*>(p + got), static_cast<int>(n - got), 0);
#else
        const ssize_t r = ::recv(s, p + got, n - got, 0);
#endif
        if (r > 0) { got += static_cast<std::size_t>(r); continue; }
        if (r == 0) return IoResult::Closed;
        if (interrupted()) continue;
        if (wouldBlock()) return IoResult::Timeout;
        return IoResult::Error;
    }
    return IoResult::Ok;
}

IoResult sendAll(socket_t s, const void* src, std::size_t n, const std::atomic<bool>& cancel) {
    const auto* p = static_cast<const unsigned char*>(src);
    std::size_t sent = 0;
    while (sent < n) {
        if (cancel.load(std::memory_order_relaxed)) return IoResult::Cancelled;
#ifdef _WIN32
        const int r = ::send(s, reinterpret_cast<const char*>(p + sent),
                             static_cast<int>(n - sent), 0);
#else
        const ssize_t r = ::send(s, p + sent, n - sent, MSG_NOSIGNAL);
#endif
        if (r > 0) { sent += static_cast<std::size_t>(r); continue; }
        if (interrupted()) continue;
        if (wouldBlock()) return IoResult::Timeout;
        return IoResult::Error;
    }
    return IoResult::Ok;
}

} // namespace byda
