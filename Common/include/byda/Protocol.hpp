// BYDA transfer protocol - shared by server and client.
// C++17. No raw owning pointers, no new/delete.
#ifndef BYDA_PROTOCOL_HPP
#define BYDA_PROTOCOL_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

namespace byda {

inline constexpr std::uint32_t kMagic       = 0x42594441u; // "BYDA"
inline constexpr std::size_t   kHeaderSize  = 16;
inline constexpr std::size_t   kChunkSize   = 64u * 1024u;
// Hard cap for a single frame payload. Protects against hostile/corrupt length fields.
inline constexpr std::uint64_t kMaxPayload  = 1u * 1024u * 1024u;

enum class MsgType : std::uint16_t {
    UploadBegin = 0x01,
    UploadChunk = 0x02,
    UploadEnd   = 0x03,
    Progress    = 0x10,
    ResultBegin = 0x20,
    ResultChunk = 0x21,
    ResultEnd   = 0x22,
    Error       = 0x7F,
};

struct FrameHeader {
    std::uint32_t magic  = kMagic;
    std::uint16_t type   = 0;
    std::uint16_t flags  = 0;
    std::uint64_t length = 0;
};

// ---- little-endian helpers (explicit, endian-safe on any host) ----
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

inline void encodeHeader(const FrameHeader& h, std::array<unsigned char, kHeaderSize>& out) noexcept {
    putU32(out.data() + 0, h.magic);
    putU16(out.data() + 4, h.type);
    putU16(out.data() + 6, h.flags);
    putU64(out.data() + 8, h.length);
}

inline bool decodeHeader(const unsigned char* in, FrameHeader& h) noexcept {
    h.magic  = getU32(in + 0);
    h.type   = getU16(in + 4);
    h.flags  = getU16(in + 6);
    h.length = getU64(in + 8);
    return h.magic == kMagic && h.length <= kMaxPayload;
}

inline const char* msgTypeName(std::uint16_t t) noexcept {
    switch (static_cast<MsgType>(t)) {
        case MsgType::UploadBegin: return "UPLOAD_BEGIN";
        case MsgType::UploadChunk: return "UPLOAD_CHUNK";
        case MsgType::UploadEnd:   return "UPLOAD_END";
        case MsgType::Progress:    return "PROGRESS";
        case MsgType::ResultBegin: return "RESULT_BEGIN";
        case MsgType::ResultChunk: return "RESULT_CHUNK";
        case MsgType::ResultEnd:   return "RESULT_END";
        case MsgType::Error:       return "ERROR";
        default:                   return "UNKNOWN";
    }
}

} // namespace byda
#endif
