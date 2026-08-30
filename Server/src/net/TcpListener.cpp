#include "TcpListener.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>

#include <array>
#include <cerrno>
#include <cstring>

#include "../util/Logger.hpp"

namespace byda {

bool TcpListener::listen(std::uint16_t port, int backlog) {
    UniqueFd s(::socket(AF_INET, SOCK_STREAM, 0));
    if (!s) {
        Logger::instance().error(std::string("socket(): ") + std::strerror(errno));
        return false;
    }

    int on = 1;
    ::setsockopt(s.get(), SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));

    sockaddr_in addr{};
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port        = htons(port);

    if (::bind(s.get(), reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        Logger::instance().error("bind(" + std::to_string(port) + "): " + std::strerror(errno));
        return false;
    }
    if (::listen(s.get(), backlog) != 0) {
        Logger::instance().error(std::string("listen(): ") + std::strerror(errno));
        return false;
    }
    _fd = std::move(s);
    return true;
}

UniqueFd TcpListener::accept(std::string& peerOut, int pollMs) {
    if (!_fd) return UniqueFd();

    pollfd pfd{};
    pfd.fd     = _fd.get();
    pfd.events = POLLIN;

    // Poll instead of a blocking accept so SIGTERM is noticed promptly.
    const int pr = ::poll(&pfd, 1, pollMs);
    if (pr <= 0) return UniqueFd();

    sockaddr_in peer{};
    socklen_t len = sizeof(peer);
    UniqueFd c(::accept(_fd.get(), reinterpret_cast<sockaddr*>(&peer), &len));
    if (!c) {
        if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR && errno != ECONNABORTED) {
            Logger::instance().warn(std::string("accept(): ") + std::strerror(errno));
        }
        return UniqueFd();
    }

    std::array<char, INET_ADDRSTRLEN> ip{};
    ::inet_ntop(AF_INET, &peer.sin_addr, ip.data(), ip.size());
    peerOut = std::string(ip.data()) + ":" + std::to_string(ntohs(peer.sin_port));

    int one = 1;
    ::setsockopt(c.get(), IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    return c;
}

void TcpListener::stop() noexcept {
    if (_fd) {
        ::shutdown(_fd.get(), SHUT_RDWR);
        _fd.reset();
    }
}

} // namespace byda
