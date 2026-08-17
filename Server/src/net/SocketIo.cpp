#include "SocketIo.hpp"

#include <sys/socket.h>
#include <sys/types.h>
#include <sys/time.h>

#include <cerrno>
#include <cstring>

namespace byda {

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
bool setTimeout(int fd, int optname, int ms) noexcept {
    struct timeval tv{};
    tv.tv_sec  = ms / 1000;
    tv.tv_usec = (ms % 1000) * 1000;
    return ::setsockopt(fd, SOL_SOCKET, optname, &tv, sizeof(tv)) == 0;
}
} // namespace

bool setRecvTimeout(int fd, int ms) noexcept { return setTimeout(fd, SO_RCVTIMEO, ms); }
bool setSendTimeout(int fd, int ms) noexcept { return setTimeout(fd, SO_SNDTIMEO, ms); }

IoResult recvExact(int fd, void* dst, std::size_t n, const std::atomic<bool>& cancel) {
    auto* p = static_cast<unsigned char*>(dst);
    std::size_t got = 0;
    while (got < n) {
        if (cancel.load(std::memory_order_relaxed)) return IoResult::Cancelled;
        const ssize_t r = ::recv(fd, p + got, n - got, 0);
        if (r > 0) { got += static_cast<std::size_t>(r); continue; }
        if (r == 0) return IoResult::Closed;                       // peer shut down
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) return IoResult::Timeout;
        return IoResult::Error;                                     // ECONNRESET etc.
    }
    return IoResult::Ok;
}

IoResult sendAll(int fd, const void* src, std::size_t n, const std::atomic<bool>& cancel) {
    const auto* p = static_cast<const unsigned char*>(src);
    std::size_t sent = 0;
    while (sent < n) {
        if (cancel.load(std::memory_order_relaxed)) return IoResult::Cancelled;
        // MSG_NOSIGNAL: never raise SIGPIPE, report EPIPE instead.
        const ssize_t r = ::send(fd, p + sent, n - sent, MSG_NOSIGNAL);
        if (r > 0) { sent += static_cast<std::size_t>(r); continue; }
        if (r < 0 && errno == EINTR) continue;
        if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return IoResult::Timeout;
        return IoResult::Error;
    }
    return IoResult::Ok;
}

IoResult recvHeader(int fd, FrameHeader& h, const std::atomic<bool>& cancel) {
    std::array<unsigned char, kHeaderSize> buf{};
    const IoResult r = recvExact(fd, buf.data(), buf.size(), cancel);
    if (r != IoResult::Ok) return r;
    // Rejects bad magic and absurd lengths -> protects against memory-bomb payloads.
    return decodeHeader(buf.data(), h) ? IoResult::Ok : IoResult::Error;
}

IoResult sendFrame(int fd, MsgType type, const void* payload, std::size_t len,
                   const std::atomic<bool>& cancel) {
    FrameHeader h;
    h.type   = static_cast<std::uint16_t>(type);
    h.length = static_cast<std::uint64_t>(len);

    std::array<unsigned char, kHeaderSize> hdr{};
    encodeHeader(h, hdr);

    const IoResult r = sendAll(fd, hdr.data(), hdr.size(), cancel);
    if (r != IoResult::Ok) return r;
    if (len == 0) return IoResult::Ok;
    return sendAll(fd, payload, len, cancel);
}

} // namespace byda
