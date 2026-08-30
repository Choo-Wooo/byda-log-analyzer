/**
 * @file SessionRegistry.hpp
 * @brief Keeps a weak handle to every live session so shutdown can actively cancel them.
 * Weak, not shared: the registry must never extend a session's lifetime, it only
 * needs the ability to poke one that still exists.
 */
#pragma once
#include <algorithm>
#include <cstddef>
#include <memory>
#include <mutex>
#include <vector>

#include "Session.hpp"

namespace byda {

/// @brief Thread-safe registry of live sessions used to cancel them on shutdown.
class SessionRegistry {
public:
    void add(const std::shared_ptr<Session>& s) {
        std::lock_guard<std::mutex> lk(_mu);
        pruneLocked();
        _sessions.push_back(s);
    }

    /// @brief Cancels every session that is still alive; returns how many were poked.
    std::size_t cancelAll() noexcept {
        std::vector<std::shared_ptr<Session>> alive;
        {
            std::lock_guard<std::mutex> lk(_mu);
            alive.reserve(_sessions.size());
            for (const auto& w : _sessions) {
                if (auto s = w.lock()) alive.push_back(std::move(s));
            }
        }
        for (const auto& s : alive) s->requestCancel();
        return alive.size();
    }

    std::size_t liveCount() const {
        std::lock_guard<std::mutex> lk(_mu);
        std::size_t n = 0;
        for (const auto& w : _sessions) {
            if (!w.expired()) ++n;
        }
        return n;
    }

private:
    void pruneLocked() {
        _sessions.erase(std::remove_if(_sessions.begin(), _sessions.end(),
                                       [](const std::weak_ptr<Session>& w) { return w.expired(); }),
                        _sessions.end());
    }

    mutable std::mutex                     _mu;
    std::vector<std::weak_ptr<Session>>    _sessions;
};

} // namespace byda
