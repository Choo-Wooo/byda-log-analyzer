#include "TransferState.hpp"

namespace byda {

const char* toString(Phase p) noexcept {
    switch (p) {
        case Phase::Idle:        return "Idle";
        case Phase::Connecting:  return "Connecting";
        case Phase::Uploading:   return "Uploading";
        case Phase::Analyzing:   return "Analyzing";
        case Phase::Downloading: return "Downloading";
        case Phase::Done:        return "Done";
        case Phase::Failed:      return "Failed";
        default:                 return "Cancelled";
    }
}

void TransferState::log(const std::string& msg) {
    std::lock_guard<std::mutex> lk(mu_);
    messages_.push_back(msg);
    while (messages_.size() > kMaxLogLines) messages_.pop_front();
}

std::vector<std::string> TransferState::snapshotLog() const {
    std::lock_guard<std::mutex> lk(mu_);
    return std::vector<std::string>(messages_.begin(), messages_.end());
}

std::string TransferState::lastError() const {
    std::lock_guard<std::mutex> lk(mu_);
    return lastError_;
}

void TransferState::setLastError(const std::string& e) {
    std::lock_guard<std::mutex> lk(mu_);
    lastError_ = e;
}

void TransferState::reset() {
    phase.store(Phase::Idle);
    bytesSent.store(0);
    bytesTotal.store(0);
    csvReceived.store(0);
    csvTotal.store(0);
    serverLines.store(0);
    serverAnomalies.store(0);
    elapsedMs.store(0);
    cancelRequested.store(false);
    std::lock_guard<std::mutex> lk(mu_);
    messages_.clear();
    lastError_.clear();
}

} // namespace byda
