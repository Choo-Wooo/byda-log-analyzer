#pragma once
#include <cstdint>
#include <string>

#include "UniqueFd.hpp"

namespace byda {

/// @brief RAII listening socket whose accept() can be woken by stop().
class TcpListener {
public:
    bool listen(std::uint16_t port, int backlog = 16);

    /// @brief Returns an invalid fd on shutdown or a recoverable error.
    UniqueFd accept(std::string& peerOut, int pollMs = 500);

    void stop() noexcept;   // wakes accept() up
    bool valid() const noexcept { return _fd.valid(); }

private:
    UniqueFd _fd;
};

} // namespace byda
