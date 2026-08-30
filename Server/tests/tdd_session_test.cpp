// Protocol / session level tests over a real loopback socket. They cover the
// paths that only appear at runtime: happy path, hostile frames, idle timeout,
// and cancellation of a session blocked in recv().
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <chrono>
#include <functional>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <byda/Protocol.hpp>
#include "../src/net/Session.hpp"
#include "../src/parse/LineSplitter.hpp"
#include "../src/net/TcpListener.hpp"
#include "../src/net/UniqueFd.hpp"
#include "../src/util/Logger.hpp"
#include "TestSupport.hpp"

namespace {

constexpr std::uint16_t TEST_PORT_BASE = 19400;
constexpr int           SHORT_IO_TIMEOUT_MS = 700;

std::uint16_t nextPort() {
    static std::atomic<std::uint16_t> port{TEST_PORT_BASE};
    return port.fetch_add(1);
}

// Minimal client side of the protocol, written directly on a socket so the test
// does not depend on the client library.
class RawClient {
public:
    explicit RawClient(std::uint16_t port) {
        _fd = byda::UniqueFd(::socket(AF_INET, SOCK_STREAM, 0));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port   = htons(port);
        ::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
        _connected = ::connect(_fd.get(), reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0;
    }

    bool connected() const noexcept { return _connected; }
    int  fd() const noexcept { return _fd.get(); }

    bool sendFrame(byda::msg_type type, const std::string& payload) {
        byda::frame_header h;
        h.type   = static_cast<std::uint16_t>(type);
        h.length = payload.size();
        std::array<unsigned char, byda::HEADER_SIZE> hdr{};
        byda::encodeHeader(h, hdr);
        if (!sendAll(hdr.data(), hdr.size())) return false;
        return payload.empty() || sendAll(payload.data(), payload.size());
    }

    bool sendUploadBegin(const std::string& name, std::uint64_t total) {
        std::string payload(4 + name.size() + 8, '\0');
        byda::putU32(reinterpret_cast<unsigned char*>(&payload[0]),
                     static_cast<std::uint32_t>(name.size()));
        std::memcpy(&payload[4], name.data(), name.size());
        byda::putU64(reinterpret_cast<unsigned char*>(&payload[0]) + 4 + name.size(), total);
        return sendFrame(byda::msg_type::upload_begin, payload);
    }

    bool recvFrame(byda::frame_header& h, std::string& payload) {
        std::array<unsigned char, byda::HEADER_SIZE> hdr{};
        if (!recvAll(hdr.data(), hdr.size())) return false;
        if (!byda::decodeHeader(hdr.data(), h)) return false;
        payload.assign(static_cast<std::size_t>(h.length), '\0');
        return payload.empty() || recvAll(&payload[0], payload.size());
    }

private:
    bool sendAll(const void* p, std::size_t n) {
        const auto* c = static_cast<const unsigned char*>(p);
        std::size_t sent = 0;
        while (sent < n) {
            const ssize_t r = ::send(_fd.get(), c + sent, n - sent, MSG_NOSIGNAL);
            if (r <= 0) return false;
            sent += static_cast<std::size_t>(r);
        }
        return true;
    }
    bool recvAll(void* p, std::size_t n) {
        auto* c = static_cast<unsigned char*>(p);
        std::size_t got = 0;
        while (got < n) {
            const ssize_t r = ::recv(_fd.get(), c + got, n - got, 0);
            if (r <= 0) return false;
            got += static_cast<std::size_t>(r);
        }
        return true;
    }

    byda::UniqueFd _fd;
    bool           _connected = false;
};

// Accepts exactly one connection and runs a Session on it, like the real server.
class OneShotServer {
public:
    explicit OneShotServer(int ioTimeoutMs = 5000) : _port(nextPort()) {
        _listening = _listener.listen(_port);
        _cfg.ioTimeoutMs  = ioTimeoutMs;
        _cfg.sendProgress = false;
        _thread = std::thread([this] { acceptLoop(); });
    }

    ~OneShotServer() {
        _shuttingDown.store(true, std::memory_order_release);
        _listener.stop();
        if (auto s = _session.lock()) s->requestCancel();
        if (_thread.joinable()) _thread.join();
    }

    std::uint16_t port() const noexcept { return _port; }
    bool listening() const noexcept { return _listening; }

    bool sessionStarted() const noexcept { return _started.load(std::memory_order_acquire); }
    bool sessionFinished() const noexcept { return _finished.load(std::memory_order_acquire); }

    void cancelSession() {
        if (auto s = _session.lock()) s->requestCancel();
    }

private:
    void acceptLoop() {
        while (!_shuttingDown.load(std::memory_order_acquire)) {
            std::string peer;
            byda::UniqueFd fd = _listener.accept(peer, 100);
            if (!fd) continue;
            auto session = std::make_shared<byda::Session>(std::move(fd), peer, _cfg, nullptr,
                                                           _shuttingDown);
            _session = session;
            _started.store(true, std::memory_order_release);
            session->run();
            _finished.store(true, std::memory_order_release);
            return;
        }
    }

    std::uint16_t             _port;
    bool                      _listening = false;
    byda::TcpListener         _listener;
    byda::session_config       _cfg;
    std::atomic<bool>         _shuttingDown{false};
    std::atomic<bool>         _started{false};
    std::atomic<bool>         _finished{false};
    std::weak_ptr<byda::Session> _session;
    std::thread               _thread;
};

std::string sampleLog() {
    std::string s;
    for (int i = 0; i < 100; ++i) {
        s += "[2026-06-19_22:00:00.000000][7710][30482][1885246073] BYDA::M: spd[" +
             std::to_string(100 + i) + ".0]\n";
    }
    s += "garbage line without structure\n";
    s += std::string(byda::LineSplitter::MAX_LINE + 50, 'Z') + "\n";   // OVERSIZE
    return s;
}

bool waitFor(const std::function<bool()>& pred, int timeoutMs) {
    int waited = 0;
    while (waited < timeoutMs) {
        if (pred()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        waited += 10;
    }
    return pred();
}

} // namespace

BYDA_TEST(TDD_sessionDeliversResultForValidUpload) {
    OneShotServer server;
    byda_test::expect(server.listening(), "test server listens");

    RawClient client(server.port());
    byda_test::expect(client.connected(), "client connects");

    const std::string data = sampleLog();
    byda_test::expect(client.sendUploadBegin("test.log", data.size()), "UPLOAD_BEGIN sent");
    byda_test::expect(client.sendFrame(byda::msg_type::upload_chunk, data), "chunk sent");
    byda_test::expect(client.sendFrame(byda::msg_type::upload_end, std::string()), "UPLOAD_END sent");

    std::string csv;
    bool sawBegin = false, sawEnd = false;
    while (!sawEnd) {
        byda::frame_header h;
        std::string payload;
        if (!client.recvFrame(h, payload)) break;
        switch (static_cast<byda::msg_type>(h.type)) {
            case byda::msg_type::result_begin: sawBegin = true; break;
            case byda::msg_type::result_chunk: csv += payload; break;
            case byda::msg_type::result_end:   sawEnd = true; break;
            default: break;
        }
    }
    byda_test::expect(sawBegin && sawEnd, "RESULT_BEGIN/END received");
    byda_test::expect(csv.find("total_lines,102") != std::string::npos, "all lines counted");
    byda_test::expect(csv.find("truncated_lines,1") != std::string::npos, "oversize line reported");
    byda_test::expect(csv.find("OVERSIZE") != std::string::npos, "OVERSIZE anomaly emitted");
}

BYDA_TEST(TDD_sessionRejectsUnexpectedFrameWithErrorReply) {
    OneShotServer server;
    RawClient client(server.port());
    byda_test::expect(client.connected(), "client connects");

    // A well-formed frame in the wrong place must produce an ERROR, not a hang.
    byda_test::expect(client.sendFrame(byda::msg_type::result_chunk, "nonsense"), "bad frame sent");

    byda::frame_header h;
    std::string payload;
    const bool got = client.recvFrame(h, payload);
    byda_test::expect(got, "server replies");
    byda_test::expect(got && h.type == static_cast<std::uint16_t>(byda::msg_type::error),
                      "reply is an ERROR frame");
    if (got && payload.size() >= 4) {
        const std::uint32_t code =
            byda::getU32(reinterpret_cast<const unsigned char*>(payload.data()));
        byda_test::expectEq(code, 400u, "error code is 400");
    }
}

BYDA_TEST(TDD_sessionSurvivesClientDisappearingMidUpload) {
    OneShotServer server;
    {
        RawClient client(server.port());
        byda_test::expect(client.connected(), "client connects");
        client.sendUploadBegin("partial.log", 1000000);
        client.sendFrame(byda::msg_type::upload_chunk, std::string(1000, 'x'));
        // client destructor closes the socket mid-transfer
    }
    byda_test::expect(waitFor([&] { return server.sessionFinished(); }, 3000),
                      "session unwinds when the peer vanishes");
}

BYDA_TEST(TDD_sessionCancelUnblocksRecvImmediately) {
    // The regression that mattered most: cancel used to be a flag nobody could see
    // until SO_RCVTIMEO expired.
    OneShotServer server(60000);                 // 60 s I/O timeout
    RawClient client(server.port());
    byda_test::expect(client.connected(), "client connects");
    client.sendUploadBegin("silent.log", 1000000000ull);

    byda_test::expect(waitFor([&] { return server.sessionStarted(); }, 2000), "session started");
    std::this_thread::sleep_for(std::chrono::milliseconds(100));   // session is now in recv()

    const auto t0 = std::chrono::steady_clock::now();
    server.cancelSession();
    const bool finished = waitFor([&] { return server.sessionFinished(); }, 3000);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - t0).count();

    byda_test::expect(finished, "cancelled session finishes");
    byda_test::expect(ms < 1000, "cancel wakes blocking recv in well under the I/O timeout");
}

BYDA_TEST(TDD_sessionIdleTimeoutIsReportedToClient) {
    OneShotServer server(SHORT_IO_TIMEOUT_MS);
    RawClient client(server.port());
    byda_test::expect(client.connected(), "client connects");
    client.sendUploadBegin("stalled.log", 1000000);
    // Then go silent: the server must give up after its I/O timeout and say why.

    byda::frame_header h;
    std::string payload;
    const bool got = client.recvFrame(h, payload);
    byda_test::expect(got && h.type == static_cast<std::uint16_t>(byda::msg_type::error),
                      "stalled upload is answered with ERROR");
    if (got && payload.size() >= 4) {
        const std::uint32_t code =
            byda::getU32(reinterpret_cast<const unsigned char*>(payload.data()));
        byda_test::expectEq(code, 408u, "idle timeout uses code 408");
    }
}

int main() {
    byda::logger_config quiet;                     // keep test output readable
    quiet.toStderr = false;
    quiet.async    = false;
    byda::Logger::instance().initialize(quiet);
    const int rc = byda_test::runAll("session");
    byda::Logger::instance().shutdown();
    return rc;
}
