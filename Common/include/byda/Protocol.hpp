/**
 * @file Protocol.hpp
 * @brief BYDA transfer protocol - shared by server and client.
 * C++17. No raw owning pointers, no new/delete.
 */
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

namespace byda {

inline constexpr std::uint32_t MAGIC       = 0x42594441u; // "BYDA"
inline constexpr std::size_t   HEADER_SIZE  = 16;
inline constexpr std::size_t   CHUNK_SIZE   = 64u * 1024u;
/// @brief Hard cap for a single frame payload. Protects against hostile/corrupt length fields.
inline constexpr std::uint64_t MAX_PAYLOAD  = 1u * 1024u * 1024u;

/// @brief Frame types exchanged between client and server.
enum class msg_type : std::uint16_t {
    upload_begin = 0x01,
    upload_chunk = 0x02,
    upload_end   = 0x03,
    progress    = 0x10,
    result_begin = 0x20,
    result_chunk = 0x21,
    result_end   = 0x22,
    error       = 0x7F,
};

/// @brief Fixed 16-byte frame header: magic, type, flags and payload length.
struct frame_header {
    std::uint32_t magic  = MAGIC;
    std::uint16_t type   = 0;
    std::uint16_t flags  = 0;
    std::uint64_t length = 0;
};

/// @brief ---- little-endian helpers (explicit, endian-safe on any host) ----
inline void putU16(unsigned char* p, std::uint16_t v) noexcept {
    p[0] = static_cast<unsigned char>(v & 0xFFu);
    p[1] = static_cast<unsigned char>((v >> 8) & 0xFFu);
}
inline void putU32(unsigned char* p, std::uint32_t v) noexcept {
    for (int i = 0; i < 4; ++i) p[i] = static_cast<unsigned char>((v >> (8 * i)) & 0xFFu);
}
inline void putU64(unsigned char* p, std::uint64_t v) noexcept {
    for (int i = 0; i < 8; ++i) p[i] = static_cast<unsigned char>((v >> (8 * i)) & 0xFFu);
}
inline std::uint16_t getU16(const unsigned char* p) noexcept {
    return static_cast<std::uint16_t>(p[0] | (p[1] << 8));
}
inline std::uint32_t getU32(const unsigned char* p) noexcept {
    std::uint32_t v = 0;
    for (int i = 0; i < 4; ++i) v |= static_cast<std::uint32_t>(p[i]) << (8 * i);
    return v;
}
inline std::uint64_t getU64(const unsigned char* p) noexcept {
    std::uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v |= static_cast<std::uint64_t>(p[i]) << (8 * i);
    return v;
}

/// @brief Serializes a frame header into its 16-byte wire form.
/// @param h   header to encode
/// @param out destination buffer, always fully written
inline void encodeHeader(const frame_header& h, std::array<unsigned char, HEADER_SIZE>& out) noexcept {
    putU32(out.data() + 0, h.magic);
    putU16(out.data() + 4, h.type);
    putU16(out.data() + 6, h.flags);
    putU64(out.data() + 8, h.length);
}

/// @brief Parses and validates a wire frame header.
/// @param in 16 readable bytes
/// @param h  output header, only meaningful when the call returns true
/// @return false for a bad magic or an implausible length (memory-bomb guard)
inline bool decodeHeader(const unsigned char* in, frame_header& h) noexcept {
    h.magic  = getU32(in + 0);
    h.type   = getU16(in + 4);
    h.flags  = getU16(in + 6);
    h.length = getU64(in + 8);
    return h.magic == MAGIC && h.length <= MAX_PAYLOAD;
}

inline const char* msgTypeName(std::uint16_t t) noexcept {
    switch (static_cast<msg_type>(t)) {
        case msg_type::upload_begin: return "UPLOAD_BEGIN";
        case msg_type::upload_chunk: return "UPLOAD_CHUNK";
        case msg_type::upload_end:   return "UPLOAD_END";
        case msg_type::progress:    return "PROGRESS";
        case msg_type::result_begin: return "RESULT_BEGIN";
        case msg_type::result_chunk: return "RESULT_CHUNK";
        case msg_type::result_end:   return "RESULT_END";
        case msg_type::error:       return "ERROR";
        default:                   return "UNKNOWN";
    }
}

} // namespace byda
