#include "TransferClient.hpp"

#include <array>
#include <chrono>
#include <cstring>
#include <fstream>
#include <random>
#include <thread>
#include <vector>

#include <byda/Protocol.hpp>
#include "../net/Socket.hpp"

namespace byda {
namespace {

io_result sendFrame(socket_t s, msg_type type, const void* payload, std::size_t len,
                   const std::atomic<bool>& cancel) {
    frame_header h;
    h.type   = static_cast<std::uint16_t>(type);
    h.length = static_cast<std::uint64_t>(len);

    std::array<unsigned char, HEADER_SIZE> hdr{};
    encodeHeader(h, hdr);

    const io_result r = sendAll(s, hdr.data(), hdr.size(), cancel);
    if (r != io_result::ok) return r;
    if (len == 0) return io_result::ok;
    return sendAll(s, payload, len, cancel);
}

io_result recvFrameHeader(socket_t s, frame_header& h, const std::atomic<bool>& cancel) {
    std::array<unsigned char, HEADER_SIZE> buf{};
    const io_result r = recvExact(s, buf.data(), buf.size(), cancel);
    if (r != io_result::ok) return r;
    return decodeHeader(buf.data(), h) ? io_result::ok : io_result::error;
}

std::string baseName(const std::string& p) {
    const std::size_t s = p.find_last_of("/\\");
    return (s == std::string::npos) ? p : p.substr(s + 1);
}

// Full jitter exponential backoff (AWS style): spreads reconnect storms instead
// of synchronising every client on the same retry instant.
int backoffDelayMs(int attempt, int baseMs, int maxMs) {
    if (baseMs <= 0) return 0;
    long long window = baseMs;
    for (int i = 1; i < attempt && window < maxMs; ++i) window *= 2;
    if (window > maxMs) window = maxMs;
    static thread_local std::mt19937 rng{std::random_device{}()};
    std::uniform_int_distribution<int> dist(baseMs / 2, static_cast<int>(window));
    return dist(rng);
}

constexpr std::size_t RESULT_RESERVE_CAP_BYTES = 4u * 1024u * 1024u;
constexpr int         CANCEL_POLL_SLICE_MS      = 50;
// PROGRESS carries u64 bytes + u64 lines; RESULT_BEGIN carries the u64 CSV size.
constexpr std::size_t PROGRESS_PAYLOAD_BYTES    = 16;
constexpr std::size_t RESULT_BEGIN_BYTES       = 8;

} // namespace

TransferClient::TransferClient() = default;

TransferClient::~TransferClient() {
    cancel();                                 // unblocks the worker's socket I/O
    if (_worker.joinable()) _worker.join();   // RAII: never leak a running thread
}

void TransferClient::publishSocket(socket_t s) noexcept {
    std::lock_guard<std::mutex> lk(_sockMu);
    _activeSocket = s;
}

void TransferClient::clearSocket() noexcept {
    std::lock_guard<std::mutex> lk(_sockMu);
    _activeSocket = BYDA_INVALID_SOCKET;
}

void TransferClient::cancel() noexcept {
    // Flag first, then shutdown: the I/O helpers re-check the flag as soon as the
    // syscall returns. Without the shutdown the worker would only notice after the
    // receive timeout (up to ioTimeoutMs), which is what made cancel feel dead.
    _state._cancelRequested.store(true, std::memory_order_release);
    std::lock_guard<std::mutex> lk(_sockMu);
    if (_activeSocket != BYDA_INVALID_SOCKET) shutdownSocket(_activeSocket);
}

std::string TransferClient::resultCsv() const {
    std::lock_guard<std::mutex> lk(_csvMu);
    return _csv;
}

std::size_t TransferClient::resultSize() const {
    std::lock_guard<std::mutex> lk(_csvMu);
    return _csv.size();
}

void TransferClient::wait() {
    if (_worker.joinable()) _worker.join();
}

bool TransferClient::start(const transfer_config& cfg) {
    if (_running.load(std::memory_order_acquire)) return false;
    if (_worker.joinable()) _worker.join();

    _state.reset();
    {
        std::lock_guard<std::mutex> lk(_csvMu);
        _csv.clear();
    }
    _running.store(true, std::memory_order_release);

    _worker = std::thread(&TransferClient::workerMain, this, cfg);
    return true;
}

bool TransferClient::saveResultTo(const std::string& path) const {
    std::lock_guard<std::mutex> lk(_csvMu);
    std::ofstream out(path, std::ios::binary);
    if (!out) return false;
    out.write(_csv.data(), static_cast<std::streamsize>(_csv.size()));
    return static_cast<bool>(out);
}

void TransferClient::workerMain(transfer_config cfg) {
    // Guarantees _running is cleared no matter how this function exits.
    struct RunGuard {
        std::atomic<bool>* flag;
        ~RunGuard() { flag->store(false, std::memory_order_release); }
    } guard{&_running};

    try {
        runTransfer(cfg);
    } catch (const std::exception& e) {
        // Thread entry point: an escaping exception would call std::terminate and
        // take the whole application down with it (guideline 24.4).
        _state.setLastError(std::string("internal error: ") + e.what());
        _state.log(std::string("ERROR: internal error: ") + e.what());
        _state._phase.store(phase::failed, std::memory_order_release);
    } catch (...) {
        _state.setLastError("internal error: unknown exception");
        _state.log("ERROR: internal error: unknown exception");
        _state._phase.store(phase::failed, std::memory_order_release);
    }
    clearSocket();
}

void TransferClient::runTransfer(const transfer_config& cfg) {
    const auto t0 = std::chrono::steady_clock::now();
    auto tick = [&] {
        _state._elapsedMs.store(static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - t0).count()), std::memory_order_relaxed);
    };
    auto markCancelled = [&](UniqueSocket& sk) {
        _state.log("Cancelled by user");
        sk.shutdownBoth();
        tick();
        // release: publishing the terminal phase must make every field written
        // above visible to the UI/CLI thread that observes the phase.
        _state._phase.store(phase::cancelled, std::memory_order_release);
    };
    auto fail = [&](const std::string& why) {
        // A cancel is implemented by shutting the socket down, so the very next I/O
        // call fails. Reporting that as Failed would blame the user's own cancel:
        // when the flag is set, the terminal state is Cancelled.
        if (_state._cancelRequested.load(std::memory_order_acquire)) {
            _state.log("Cancelled by user");
            tick();
            _state._phase.store(phase::cancelled, std::memory_order_release);
            return;
        }
        _state.setLastError(why);
        _state.log("ERROR: " + why);
        tick();
        _state._phase.store(phase::failed, std::memory_order_release);
    };

    NetStack net;
    if (!net.ok()) { fail("winsock init failed"); return; }

    std::ifstream fin(cfg.filePath, std::ios::binary | std::ios::ate);
    if (!fin) { fail("cannot open file: " + cfg.filePath); return; }
    const std::uint64_t fileSize = static_cast<std::uint64_t>(fin.tellg());
    fin.seekg(0, std::ios::beg);

    _state._bytesTotal.store(fileSize, std::memory_order_relaxed);
    _state._phase.store(phase::connecting, std::memory_order_release);

    const std::atomic<bool>& cancel = _state._cancelRequested;

    // ---- connect with bounded retries -------------------------------------------
    UniqueSocket sock;
    {
        std::string err;
        const int attempts = (cfg.connectAttempts > 0) ? cfg.connectAttempts : 1;
        for (int attempt = 1; attempt <= attempts; ++attempt) {
            if (cancel.load(std::memory_order_acquire)) { markCancelled(sock); return; }
            _state.log("Connecting to " + cfg.host + ":" + std::to_string(cfg.port) +
                       " (attempt " + std::to_string(attempt) + "/" + std::to_string(attempts) + ")");
            sock = connectTo(cfg.host, cfg.port, cfg.connectTimeoutMs, err, &cancel);
            if (sock) break;
            if (cancel.load(std::memory_order_acquire)) { markCancelled(sock); return; }
            if (attempt < attempts) {
                const int delay = backoffDelayMs(attempt, cfg.backoffBaseMs, cfg.backoffMaxMs);
                _state.log(err + " - retrying in " + std::to_string(delay) + "ms");
                // Sleep in slices so cancel stays responsive during the backoff.
                for (int slept = 0; slept < delay && !cancel.load(std::memory_order_acquire);
                     slept += CANCEL_POLL_SLICE_MS) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(CANCEL_POLL_SLICE_MS));
                }
            }
        }
        if (!sock) { fail(err); return; }
    }

    // From here on cancel() can reach the socket. The guard is declared after sock
    // so it runs first and never leaves a dangling descriptor published.
    publishSocket(sock.get());
    struct SocketPublication {
        TransferClient* owner;
        ~SocketPublication() { owner->clearSocket(); }
    } publication{this};

    setRecvTimeout(sock.get(), cfg.ioTimeoutMs);
    setSendTimeout(sock.get(), cfg.ioTimeoutMs);
    _state.log("Connected");

    // ---- UPLOAD_BEGIN ----
    {
        const std::string name = baseName(cfg.filePath);
        std::vector<char> payload(4 + name.size() + 8);
        putU32(reinterpret_cast<unsigned char*>(payload.data()),
               static_cast<std::uint32_t>(name.size()));
        std::memcpy(payload.data() + 4, name.data(), name.size());
        putU64(reinterpret_cast<unsigned char*>(payload.data()) + 4 + name.size(), fileSize);

        const io_result r =
            sendFrame(sock.get(), msg_type::upload_begin, payload.data(), payload.size(), cancel);
        if (r == io_result::cancelled) { markCancelled(sock); return; }
        if (r != io_result::ok) { fail("failed to send UPLOAD_BEGIN"); return; }
    }

    // ---- stream the file in 64 KB chunks ----
    _state._phase.store(phase::uploading, std::memory_order_release);
    std::vector<char> buf(CHUNK_SIZE);       // single allocation, reused for the whole transfer
    std::uint64_t sent = 0;

    while (sent < fileSize) {
        if (cancel.load(std::memory_order_acquire)) { markCancelled(sock); return; }
        fin.read(buf.data(), static_cast<std::streamsize>(buf.size()));
        const std::size_t n = static_cast<std::size_t>(fin.gcount());
        if (n == 0) break;

        const io_result sr = sendFrame(sock.get(), msg_type::upload_chunk, buf.data(), n, cancel);
        if (sr == io_result::cancelled) { markCancelled(sock); return; }
        if (sr != io_result::ok) {
            fail("connection lost during upload at " + std::to_string(sent) + " bytes (" +
                 toString(sr) + ")");
            return;
        }
        sent += n;
        _state._bytesSent.store(sent, std::memory_order_relaxed);
        tick();
    }

    {
        const io_result r = sendFrame(sock.get(), msg_type::upload_end, nullptr, 0, cancel);
        if (r == io_result::cancelled) { markCancelled(sock); return; }
        if (r != io_result::ok) { fail("failed to send UPLOAD_END"); return; }
    }
    _state.log("Upload complete: " + std::to_string(sent) + " bytes");
    _state._phase.store(phase::analyzing, std::memory_order_release);

    // ---- await result ----
    std::string csv;
    bool gotBegin = false;
    const auto analyzeStart = std::chrono::steady_clock::now();

    while (true) {
        if (cancel.load(std::memory_order_acquire)) { markCancelled(sock); return; }

        frame_header h;
        const io_result r = recvFrameHeader(sock.get(), h, cancel);
        if (r == io_result::cancelled) { markCancelled(sock); return; }
        if (r == io_result::timeout) {
            // Analysing 500 MB legitimately takes longer than one socket timeout.
            // A timeout here is "still working", not "dead": keep waiting until the
            // overall analysis deadline, then give up with a precise diagnosis.
            const auto waited = std::chrono::duration_cast<std::chrono::milliseconds>(
                                    std::chrono::steady_clock::now() - analyzeStart).count();
            if (waited >= cfg.analysisTimeoutMs) {
                fail("server did not produce a result within " +
                     std::to_string(cfg.analysisTimeoutMs) + "ms");
                return;
            }
            _state.log("Waiting for server result (" + std::to_string(waited) + "ms)");
            tick();
            continue;
        }
        if (r != io_result::ok) {
            fail(std::string("connection lost while waiting for result: ") + toString(r));
            return;
        }

        std::vector<char> payload(static_cast<std::size_t>(h.length));
        if (!payload.empty()) {
            const io_result br = recvExact(sock.get(), payload.data(), payload.size(), cancel);
            if (br == io_result::cancelled) { markCancelled(sock); return; }
            if (br != io_result::ok) { fail("connection lost reading frame body"); return; }
        }

        switch (static_cast<msg_type>(h.type)) {
            case msg_type::progress: {
                if (payload.size() >= PROGRESS_PAYLOAD_BYTES) {
                    const auto* p = reinterpret_cast<const unsigned char*>(payload.data());
                    _state._serverLines.store(getU64(p + 8), std::memory_order_relaxed);
                }
                break;
            }
            case msg_type::result_begin: {
                std::uint64_t declared = 0;
                if (payload.size() >= RESULT_BEGIN_BYTES) {
                    declared = getU64(reinterpret_cast<const unsigned char*>(payload.data()));
                }
                // The size comes from the network: never trust it for an allocation.
                if (declared > cfg.maxResultBytes) {
                    fail("server announced an implausible result size: " +
                         std::to_string(declared) + " bytes");
                    return;
                }
                _state._csvTotal.store(declared, std::memory_order_relaxed);
                csv.clear();
                csv.reserve(static_cast<std::size_t>(
                    declared < RESULT_RESERVE_CAP_BYTES ? declared : RESULT_RESERVE_CAP_BYTES));
                gotBegin = true;
                _state._phase.store(phase::downloading, std::memory_order_release);
                break;
            }
            case msg_type::result_chunk: {
                if (!gotBegin) { fail("RESULT_CHUNK before RESULT_BEGIN"); return; }
                if (csv.size() + payload.size() > cfg.maxResultBytes) {
                    fail("result exceeded " + std::to_string(cfg.maxResultBytes) + " bytes");
                    return;
                }
                csv.append(payload.data(), payload.size());
                _state._csvReceived.store(csv.size(), std::memory_order_relaxed);
                break;
            }
            case msg_type::result_end: {
                {
                    std::lock_guard<std::mutex> lk(_csvMu);
                    _csv = std::move(csv);
                }
                _state.log("Result received: " + std::to_string(resultSize()) + " bytes");
                tick();
                _state._phase.store(phase::done, std::memory_order_release);
                return;
            }
            case msg_type::error: {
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
