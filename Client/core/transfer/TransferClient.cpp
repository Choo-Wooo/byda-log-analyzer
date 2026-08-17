#include "TransferClient.hpp"

#include <array>
#include <chrono>
#include <cstring>
#include <fstream>
#include <vector>

#include "../../../Common/include/byda/Protocol.hpp"
#include "../net/Socket.hpp"

namespace byda {
namespace {

IoResult sendFrame(socket_t s, MsgType type, const void* payload, std::size_t len,
                   const std::atomic<bool>& cancel) {
    FrameHeader h;
    h.type   = static_cast<std::uint16_t>(type);
    h.length = static_cast<std::uint64_t>(len);

    std::array<unsigned char, kHeaderSize> hdr{};
    encodeHeader(h, hdr);

    const IoResult r = sendAll(s, hdr.data(), hdr.size(), cancel);
    if (r != IoResult::Ok) return r;
    if (len == 0) return IoResult::Ok;
    return sendAll(s, payload, len, cancel);
}

IoResult recvFrameHeader(socket_t s, FrameHeader& h, const std::atomic<bool>& cancel) {
    std::array<unsigned char, kHeaderSize> buf{};
    const IoResult r = recvExact(s, buf.data(), buf.size(), cancel);
    if (r != IoResult::Ok) return r;
    return decodeHeader(buf.data(), h) ? IoResult::Ok : IoResult::Error;
}

std::string baseName(const std::string& p) {
    const std::size_t s = p.find_last_of("/\\");
    return (s == std::string::npos) ? p : p.substr(s + 1);
}

} // namespace

TransferClient::TransferClient() = default;

TransferClient::~TransferClient() {
    cancel();
    if (worker_.joinable()) worker_.join();   // RAII: never leak a running thread
}

void TransferClient::cancel() noexcept {
    state_.cancelRequested.store(true, std::memory_order_relaxed);
}

void TransferClient::wait() {
    if (worker_.joinable()) worker_.join();
}

bool TransferClient::start(const TransferConfig& cfg) {
    if (running_.load(std::memory_order_acquire)) return false;
    if (worker_.joinable()) worker_.join();

    state_.reset();
    csv_.clear();
    running_.store(true, std::memory_order_release);

    worker_ = std::thread(&TransferClient::workerMain, this, cfg);
    return true;
}

bool TransferClient::saveResultTo(const std::string& path) const {
    std::ofstream out(path, std::ios::binary);
    if (!out) return false;
    out.write(csv_.data(), static_cast<std::streamsize>(csv_.size()));
    return static_cast<bool>(out);
}

void TransferClient::workerMain(TransferConfig cfg) {
    // Guarantees running_ is cleared no matter how this function exits.
    struct RunGuard {
        std::atomic<bool>* flag;
        ~RunGuard() { flag->store(false, std::memory_order_release); }
    } guard{&running_};

    const auto t0 = std::chrono::steady_clock::now();
    auto tick = [&] {
        state_.elapsedMs.store(static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - t0).count()));
    };
    auto markCancelled = [&](UniqueSocket& sk) {
        state_.phase.store(Phase::Cancelled);
        state_.log("Cancelled by user");
        sk.shutdownBoth();
        tick();
    };
    auto fail = [&](const std::string& why) {
        state_.setLastError(why);
        state_.log("ERROR: " + why);
        state_.phase.store(Phase::Failed);
        tick();
    };

    NetStack net;
    if (!net.ok()) { fail("winsock init failed"); return; }

    std::ifstream fin(cfg.filePath, std::ios::binary | std::ios::ate);
    if (!fin) { fail("cannot open file: " + cfg.filePath); return; }
    const std::uint64_t fileSize = static_cast<std::uint64_t>(fin.tellg());
    fin.seekg(0, std::ios::beg);

    state_.bytesTotal.store(fileSize);
    state_.phase.store(Phase::Connecting);
    state_.log("Connecting to " + cfg.host + ":" + std::to_string(cfg.port));

    std::string err;
    UniqueSocket sock = connectTo(cfg.host, cfg.port, cfg.connectTimeoutMs, err);
    if (!sock) { fail(err); return; }

    setRecvTimeout(sock.get(), cfg.ioTimeoutMs);
    setSendTimeout(sock.get(), cfg.ioTimeoutMs);
    state_.log("Connected");

    const std::atomic<bool>& cancel = state_.cancelRequested;

    // ---- UPLOAD_BEGIN ----
    {
        const std::string name = baseName(cfg.filePath);
        std::vector<char> payload(4 + name.size() + 8);
        putU32(reinterpret_cast<unsigned char*>(payload.data()),
               static_cast<std::uint32_t>(name.size()));
        std::memcpy(payload.data() + 4, name.data(), name.size());
        putU64(reinterpret_cast<unsigned char*>(payload.data()) + 4 + name.size(), fileSize);

        if (sendFrame(sock.get(), MsgType::UploadBegin, payload.data(), payload.size(), cancel) !=
            IoResult::Ok) {
            fail("failed to send UPLOAD_BEGIN");
            return;
        }
    }

    // ---- stream the file in 64 KB chunks ----
    state_.phase.store(Phase::Uploading);
    std::vector<char> buf(kChunkSize);       // single allocation, reused for the whole transfer
    std::uint64_t sent = 0;

    while (sent < fileSize) {
        if (cancel.load(std::memory_order_relaxed)) { markCancelled(sock); return; }
        fin.read(buf.data(), static_cast<std::streamsize>(buf.size()));
        const std::size_t n = static_cast<std::size_t>(fin.gcount());
        if (n == 0) break;

        const IoResult sr = sendFrame(sock.get(), MsgType::UploadChunk, buf.data(), n, cancel);
        if (sr == IoResult::Cancelled) { markCancelled(sock); return; }
        if (sr != IoResult::Ok) {
            fail("connection lost during upload at " + std::to_string(sent) + " bytes");
            return;
        }
        sent += n;
        state_.bytesSent.store(sent, std::memory_order_relaxed);
        tick();

        // Drain any PROGRESS frames the server pushed back (non-blocking peek would
        // complicate this; the server throttles them to ~1/s so this stays cheap).
    }

    if (sendFrame(sock.get(), MsgType::UploadEnd, nullptr, 0, cancel) != IoResult::Ok) {
        fail("failed to send UPLOAD_END");
        return;
    }
    state_.log("Upload complete: " + std::to_string(sent) + " bytes");
    state_.phase.store(Phase::Analyzing);

    // ---- await result ----
    std::string csv;
    bool gotBegin = false;

    while (true) {
        if (cancel.load(std::memory_order_relaxed)) { markCancelled(sock); return; }

        FrameHeader h;
        const IoResult r = recvFrameHeader(sock.get(), h, cancel);
        if (r == IoResult::Cancelled) { markCancelled(sock); return; }
        if (r != IoResult::Ok) { fail(std::string("connection lost while waiting for result: ") + toString(r)); return; }

        std::vector<char> payload(static_cast<std::size_t>(h.length));
        if (!payload.empty()) {
            const IoResult br = recvExact(sock.get(), payload.data(), payload.size(), cancel);
            if (br == IoResult::Cancelled) { markCancelled(sock); return; }
            if (br != IoResult::Ok) { fail("connection lost reading frame body"); return; }
        }

        switch (static_cast<MsgType>(h.type)) {
            case MsgType::Progress: {
                if (payload.size() >= 16) {
                    const auto* p = reinterpret_cast<const unsigned char*>(payload.data());
                    state_.serverLines.store(getU64(p + 8), std::memory_order_relaxed);
                }
                break;
            }
            case MsgType::ResultBegin: {
                if (payload.size() >= 8) {
                    state_.csvTotal.store(
                        getU64(reinterpret_cast<const unsigned char*>(payload.data())));
                }
                csv.clear();
                csv.reserve(static_cast<std::size_t>(state_.csvTotal.load()));
                gotBegin = true;
                state_.phase.store(Phase::Downloading);
                break;
            }
            case MsgType::ResultChunk: {
                if (!gotBegin) { fail("RESULT_CHUNK before RESULT_BEGIN"); return; }
                csv.append(payload.data(), payload.size());
                state_.csvReceived.store(csv.size(), std::memory_order_relaxed);
                break;
            }
            case MsgType::ResultEnd: {
                csv_ = std::move(csv);
                state_.phase.store(Phase::Done);
                state_.log("Result received: " + std::to_string(csv_.size()) + " bytes");
                tick();
                return;
            }
            case MsgType::Error: {
                std::string msg;
                if (payload.size() > 4) msg.assign(payload.data() + 4, payload.size() - 4);
                fail("server error: " + msg);
                return;
            }
            default:
                fail(std::string("unexpected frame: ") + msgTypeName(h.type));
                return;
        }
        tick();
    }
}

} // namespace byda
