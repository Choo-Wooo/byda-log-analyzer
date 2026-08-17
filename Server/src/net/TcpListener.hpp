#ifndef BYDA_TCP_LISTENER_HPP
#define BYDA_TCP_LISTENER_HPP

#include <cstdint>
#include <string>

#include "UniqueFd.hpp"

namespace byda {

class TcpListener {
public:
    bool listen(std::uint16_t port, int backlog = 16);

    // Returns an invalid fd on shutdown or a recoverable error.
    UniqueFd accept(std::string& peerOut, int pollMs = 500);

    void stop() noexcept;   // wakes accept() up
    bool valid() const noexcept { return fd_.valid(); }

private:
    UniqueFd fd_;
};

} // namespace byda
#endif
