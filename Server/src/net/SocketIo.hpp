// Blocking socket helpers that never throw and never abort the process.
// Every failure is reported as a value so the caller can unwind via RAII.
#ifndef BYDA_SOCKET_IO_HPP
#define BYDA_SOCKET_IO_HPP

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>

#include "../../../Common/include/byda/Protocol.hpp"
#include "UniqueFd.hpp"

namespace byda {

enum class IoResult { Ok, Closed, Timeout, Cancelled, Error };

const char* toString(IoResult r) noexcept;

// Reads exactly n bytes unless the peer closes / times out / cancel is set.
IoResult recvExact(int fd, void* dst, std::size_t n, const std::atomic<bool>& cancel);

// Writes all n bytes, tolerating partial sends.
IoResult sendAll(int fd, const void* src, std::size_t n, const std::atomic<bool>& cancel);

IoResult recvHeader(int fd, FrameHeader& h, const std::atomic<bool>& cancel);
IoResult sendFrame(int fd, MsgType type, const void* payload, std::size_t len,
                   const std::atomic<bool>& cancel);

bool setRecvTimeout(int fd, int ms) noexcept;
bool setSendTimeout(int fd, int ms) noexcept;

} // namespace byda
#endif
