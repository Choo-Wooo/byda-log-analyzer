/**
 * @file SocketIo.hpp
 * @brief Blocking socket helpers that never throw and never abort the process.
 * Every failure is reported as a value so the caller can unwind via RAII.
 */
#pragma once
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>

#include <byda/Protocol.hpp>
#include "UniqueFd.hpp"

namespace byda {

/// @brief Outcome of a blocking socket operation; failures are values, never exceptions.
enum class io_result { ok, closed, timeout, cancelled, error };

const char* toString(io_result r) noexcept;

/// @brief Reads exactly n bytes unless the peer closes / times out / cancel is set.
io_result recvExact(int fd, void* dst, std::size_t n, const std::atomic<bool>& cancel);

/// @brief Writes all n bytes, tolerating partial sends.
io_result sendAll(int fd, const void* src, std::size_t n, const std::atomic<bool>& cancel);

io_result recvHeader(int fd, frame_header& h, const std::atomic<bool>& cancel);
io_result sendFrame(int fd, msg_type type, const void* payload, std::size_t len,
                   const std::atomic<bool>& cancel);

bool setRecvTimeout(int fd, int ms) noexcept;
bool setSendTimeout(int fd, int ms) noexcept;

} // namespace byda
