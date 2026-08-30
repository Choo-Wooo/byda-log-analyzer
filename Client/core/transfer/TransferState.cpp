#include "TransferState.hpp"

namespace byda {

const char* toString(phase p) noexcept {
    switch (p) {
        case phase::idle:        return "Idle";
        case phase::connecting:  return "Connecting";
        case phase::uploading:   return "Uploading";
        case phase::analyzing:   return "Analyzing";
        case phase::downloading: return "Downloading";
        case phase::done:        return "Done";
        case phase::failed:      return "Failed";
        default:                 return "Cancelled";
    }
}

void TransferState::log(const std::string& msg) {
    std::lock_guard<std::mutex> lk(_mu);
    _messages.push_back(msg);
    while (_messages.size() > MAX_LOG_LINES) _messages.pop_front();
}

std::vector<std::string> TransferState::snapshotLog() const {
    std::lock_guard<std::mutex> lk(_mu);
    return std::vector<std::string>(_messages.begin(), _messages.end());
}

std::string TransferState::lastError() const {
    std::lock_guard<std::mutex> lk(_mu);
    return _lastError;
}

void TransferState::setLastError(const std::string& e) {
    std::lock_guard<std::mutex> lk(_mu);
    _lastError = e;
}

void TransferState::reset() {
    _phase.store(phase::idle);
    _bytesSent.store(0);
    _bytesTotal.store(0);
    _csvReceived.store(0);
    _csvTotal.store(0);
    _serverLines.store(0);
    _serverAnomalies.store(0);
    _elapsedMs.store(0);
    _cancelRequested.store(false);
    std::lock_guard<std::mutex> lk(_mu);
    _messages.clear();
    _lastError.clear();
}

} // namespace byda
