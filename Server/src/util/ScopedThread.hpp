/**
 * @file ScopedThread.hpp
 * @brief C++17 replacement for std::jthread (C++20 is not available on GCC 9.4).
 * Joins on destruction so a thread can never outlive the data it observes.
 *
 * join() alone is not enough for a shutdown path: an unconditional join blocks
 * forever if the thread is stuck in a blocking syscall. ScopedThread therefore
 * publishes a completion flag and offers joinFor(), so shutdown code can wait a
 * bounded time, confirm completion, and log/escalate when it does not happen.
 */
#pragma once
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>

namespace byda {

/// @brief Joining thread wrapper with a completion flag and a bounded joinFor().
class ScopedThread {
public:
    ScopedThread() noexcept = default;

    template <typename Fn>
    explicit ScopedThread(Fn&& fn)
        : _done(std::make_shared<std::atomic<bool>>(false)) {
        auto done = _done;
        _t = std::thread([f = std::forward<Fn>(fn), done]() mutable {
            // Marks completion on every exit path, including an escaping exception.
            struct Marker {
                std::shared_ptr<std::atomic<bool>> flag;
                ~Marker() { flag->store(true, std::memory_order_release); }
            } marker{done};
            f();
        });
    }

    ~ScopedThread() { join(); }

    ScopedThread(const ScopedThread&)            = delete;
    ScopedThread& operator=(const ScopedThread&) = delete;

    ScopedThread(ScopedThread&& o) noexcept : _t(std::move(o._t)), _done(std::move(o._done)) {}
    ScopedThread& operator=(ScopedThread&& o) noexcept {
        if (this != &o) {
            join();
            _t    = std::move(o._t);
            _done = std::move(o._done);
        }
        return *this;
    }

    bool joinable() const noexcept { return _t.joinable(); }

    /// @brief True once the thread body has returned (it may not be joined yet).
    bool finished() const noexcept {
        return !_done || _done->load(std::memory_order_acquire);
    }

    /**
     * @brief Waits at most timeoutMs for the body to finish. Joins and returns true only
     * when completion was observed; returns false without blocking on join().
     */
    /// @brief Waits a bounded time for the thread body to finish, then joins.
    /// @param timeoutMs maximum time to wait for completion
    /// @return true if completion was observed and the thread was joined
    bool joinFor(int timeoutMs) noexcept {
        if (!_t.joinable()) return true;
        constexpr int POLL_INTERVAL_MS = 5;
        int waited = 0;
        while (!finished() && waited < timeoutMs) {
            std::this_thread::sleep_for(std::chrono::milliseconds(POLL_INTERVAL_MS));
            waited += POLL_INTERVAL_MS;
        }
        if (!finished()) return false;
        join();
        return true;
    }

    /**
     * @brief std::thread::join() can throw (EDEADLK/ESRCH); a destructor must not, so the
     * exception is swallowed here on purpose - there is no recovery for it anyway.
     */
    void join() noexcept {
        if (!_t.joinable()) return;
        try {
            _t.join();
        } catch (...) {
            // nothing sensible to do during teardown
        }
    }

private:
    std::thread                       _t;
    std::shared_ptr<std::atomic<bool>> _done;
};

/**
 * @brief C++17 replacement for std::counting_semaphore, with a stop flag so a blocked
 * acquire() cannot outlive shutdown (guideline 12.x: every wait has an exit).
 */
class CountingSemaphore {
public:
    explicit CountingSemaphore(int initial) noexcept : _count(initial) {}

    /// @brief Returns false when the semaphore was stopped instead of acquired.
    bool acquire() {
        std::unique_lock<std::mutex> lk(_mu);
        _cv.wait(lk, [this] { return _count > 0 || _stopped; });
        if (_stopped) return false;
        --_count;
        return true;
    }
    bool tryAcquire() {
        std::lock_guard<std::mutex> lk(_mu);
        if (_stopped || _count <= 0) return false;
        --_count;
        return true;
    }
    void release() {
        {
            std::lock_guard<std::mutex> lk(_mu);
            ++_count;
        }
        _cv.notify_one();
    }
    void stop() {
        {
            std::lock_guard<std::mutex> lk(_mu);
            _stopped = true;
        }
        _cv.notify_all();
    }
    int available() const {
        std::lock_guard<std::mutex> lk(_mu);
        return _count;
    }

private:
    mutable std::mutex      _mu;
    std::condition_variable _cv;
    int                     _count;
    bool                    _stopped = false;
};

/// @brief Releases a semaphore slot on scope exit.
class SemaphoreGuard {
public:
    explicit SemaphoreGuard(CountingSemaphore& s) noexcept : _s(&s) {}
    ~SemaphoreGuard() { if (_s != nullptr) _s->release(); }
    SemaphoreGuard(const SemaphoreGuard&)            = delete;
    SemaphoreGuard& operator=(const SemaphoreGuard&) = delete;
private:
    CountingSemaphore* _s;
};

} // namespace byda
