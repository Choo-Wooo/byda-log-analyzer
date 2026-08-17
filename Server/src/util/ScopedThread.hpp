// C++17 replacement for std::jthread (C++20 is not available on GCC 9.4).
// Joins on destruction so a thread can never outlive the data it observes.
#ifndef BYDA_SCOPED_THREAD_HPP
#define BYDA_SCOPED_THREAD_HPP

#include <condition_variable>
#include <mutex>
#include <thread>
#include <utility>

namespace byda {

class ScopedThread {
public:
    ScopedThread() noexcept = default;

    template <typename Fn, typename... Args>
    explicit ScopedThread(Fn&& fn, Args&&... args)
        : t_(std::forward<Fn>(fn), std::forward<Args>(args)...) {}

    ~ScopedThread() { join(); }

    ScopedThread(const ScopedThread&)            = delete;
    ScopedThread& operator=(const ScopedThread&) = delete;

    ScopedThread(ScopedThread&& o) noexcept : t_(std::move(o.t_)) {}
    ScopedThread& operator=(ScopedThread&& o) noexcept {
        if (this != &o) { join(); t_ = std::move(o.t_); }
        return *this;
    }

    bool joinable() const noexcept { return t_.joinable(); }
    void join() noexcept { if (t_.joinable()) t_.join(); }

private:
    std::thread t_;
};

// C++17 replacement for std::counting_semaphore.
class CountingSemaphore {
public:
    explicit CountingSemaphore(int initial) noexcept : count_(initial) {}

    void acquire() {
        std::unique_lock<std::mutex> lk(mu_);
        cv_.wait(lk, [this] { return count_ > 0; });
        --count_;
    }
    bool tryAcquire() {
        std::lock_guard<std::mutex> lk(mu_);
        if (count_ <= 0) return false;
        --count_;
        return true;
    }
    void release() {
        {
            std::lock_guard<std::mutex> lk(mu_);
            ++count_;
        }
        cv_.notify_one();
    }

private:
    std::mutex              mu_;
    std::condition_variable cv_;
    int                     count_;
};

// Releases a semaphore slot on scope exit.
class SemaphoreGuard {
public:
    explicit SemaphoreGuard(CountingSemaphore& s) noexcept : s_(&s) {}
    ~SemaphoreGuard() { if (s_ != nullptr) s_->release(); }
    SemaphoreGuard(const SemaphoreGuard&)            = delete;
    SemaphoreGuard& operator=(const SemaphoreGuard&) = delete;
private:
    CountingSemaphore* s_;
};

} // namespace byda
#endif
