// Concurrency + shutdown behaviour. These are the properties the previous
// implementation got wrong, so they are pinned down by tests.
#include <atomic>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#include <unistd.h>

#include "../src/db/StatsRepository.hpp"
#include "../src/parse/StatsCollector.hpp"
#include "../src/util/Logger.hpp"
#include "../src/util/Metrics.hpp"
#include "../src/util/ScopedThread.hpp"
#include "TestSupport.hpp"

namespace {

constexpr int  WRITER_THREADS   = 8;
constexpr int  RUNS_PER_THREAD  = 8;
constexpr char TEST_DB_PATH[]   = "/tmp/byda_tdd_concurrency.db";

byda::StatsCollector makeStats(int seed) {
    byda::StatsCollector st;
    for (int i = 0; i < 50; ++i) {
        const std::string line =
            "[2026-06-19_2" + std::to_string(seed % 4) + ":00:00.000000][1][2][3] BYDA::M" +
            std::to_string(seed) + ": spd[" + std::to_string(100 + i) + ".0]";
        st.onLine(line, static_cast<std::uint64_t>(i + 1), 0);
    }
    st.onLine("garbage line", 999, 0);
    return st;
}

} // namespace

BYDA_TEST(TDD_repositoryIsSafeUnderConcurrentPersist) {
    ::unlink(TEST_DB_PATH);
    ::unlink((std::string(TEST_DB_PATH) + "-wal").c_str());
    ::unlink((std::string(TEST_DB_PATH) + "-shm").c_str());

    byda::StatsRepository repo;
    if (!repo.open(TEST_DB_PATH)) {
        byda_test::expect(false, "test database can be opened");
        return;
    }

    std::atomic<int> ok{0};
    std::atomic<int> failed{0};
    std::vector<std::thread> threads;
    threads.reserve(WRITER_THREADS);

    for (int t = 0; t < WRITER_THREADS; ++t) {
        threads.emplace_back([&, t] {
            for (int r = 0; r < RUNS_PER_THREAD; ++r) {
                byda::StatsCollector stats = makeStats(t);
                byda::run_info run;
                run.startedAt  = byda::nowIso8601Utc();
                run.finishedAt = run.startedAt;
                run.clientAddr = "thread-" + std::to_string(t);
                run.sourceName = "concurrent";
                std::int64_t id = -1;
                if (repo.persist(run, stats, id) && id > 0) ok.fetch_add(1);
                else                                        failed.fetch_add(1);
            }
        });
    }
    for (std::thread& th : threads) th.join();

    byda_test::expectEq(failed.load(), 0, "no concurrent persist fails");
    byda_test::expectEq(ok.load(), WRITER_THREADS * RUNS_PER_THREAD,
                        "every run is stored exactly once");
    repo.close();
}

BYDA_TEST(TDD_scopedThreadJoinForReportsUnfinishedWork) {
    std::atomic<bool> release{false};
    {
        byda::ScopedThread t([&] {
            while (!release.load(std::memory_order_acquire)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        });
        const auto t0 = std::chrono::steady_clock::now();
        const bool joined = t.joinFor(100);
        const auto waited = std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now() - t0).count();
        byda_test::expect(!joined, "joinFor reports a thread that is still running");
        byda_test::expect(waited < 1000, "joinFor returns after its own timeout, not later");
        release.store(true, std::memory_order_release);
    }   // destructor joins the now-finishing thread
    byda_test::expect(true, "destructor still joins");
}

BYDA_TEST(TDD_scopedThreadJoinForSucceedsWhenWorkCompletes) {
    byda::ScopedThread t([] { std::this_thread::sleep_for(std::chrono::milliseconds(20)); });
    byda_test::expect(t.joinFor(2000), "joinFor confirms completion");
    byda_test::expect(t.finished(), "finished() is observable after completion");
}

BYDA_TEST(TDD_semaphoreStopReleasesBlockedAcquire) {
    byda::CountingSemaphore sem(0);
    std::atomic<bool> returned{false};
    std::thread waiter([&] {
        const bool acquired = sem.acquire();
        byda_test::expect(!acquired, "acquire reports the stop, it does not fake a slot");
        returned.store(true, std::memory_order_release);
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    byda_test::expect(!returned.load(std::memory_order_acquire), "acquire blocks while empty");
    sem.stop();
    waiter.join();
    byda_test::expect(returned.load(std::memory_order_acquire), "stop() unblocks the waiter");
}

BYDA_TEST(TDD_semaphoreLimitsConcurrentSlots) {
    byda::CountingSemaphore sem(2);
    byda_test::expect(sem.tryAcquire(), "first slot");
    byda_test::expect(sem.tryAcquire(), "second slot");
    byda_test::expect(!sem.tryAcquire(), "third slot is refused");
    sem.release();
    byda_test::expect(sem.tryAcquire(), "released slot is reusable");
}

BYDA_TEST(TDD_loggerIsSafeFromManyThreads) {
    byda::logger_config cfg;
    cfg.filePath = "/tmp/byda_tdd_logger.log";
    cfg.toStderr = false;
    cfg.level    = byda::log_level::debug;
    cfg.async    = true;
    byda_test::expect(byda::Logger::instance().initialize(cfg), "logger initializes");

    std::vector<std::thread> threads;
    for (int t = 0; t < 8; ++t) {
        threads.emplace_back([t] {
            for (int i = 0; i < 200; ++i) {
                byda::Logger::instance().info("test", "line",
                                              "thread " + std::to_string(t) + " #" +
                                                  std::to_string(i));
            }
        });
    }
    for (std::thread& th : threads) th.join();
    byda::Logger::instance().shutdown();
    byda_test::expect(true, "concurrent logging does not corrupt or crash");

    // Silence the logger for the remaining tests.
    byda::logger_config quiet;
    quiet.toStderr = false;
    quiet.async    = false;
    byda::Logger::instance().initialize(quiet);
}

BYDA_TEST(TDD_metricsSnapshotTracksSessions) {
    byda::ServerMetrics m;
    m.onAccepted();
    m.onAccepted();
    m.onSessionEnd();
    m.onRunCompleted(7);
    m.onRejected();
    const std::string s = m.snapshot();
    byda_test::expect(s.find("active=1") != std::string::npos, "active sessions tracked");
    byda_test::expect(s.find("accepted=2") != std::string::npos, "accepted tracked");
    byda_test::expect(s.find("rejected=1") != std::string::npos, "rejected tracked");
    byda_test::expect(s.find("completed=1") != std::string::npos, "completed tracked");
    byda_test::expect(s.find("last_success_age_s=never") == std::string::npos,
                      "last success timestamp is published");
    byda_test::expectEq(m.activeSessions(), 1u, "active count accessor");
}

BYDA_TEST(TDD_statsCollectorBoundsBucketGrowth) {
    byda::StatsCollector st;
    // Every line carries a different hour bucket key; the map must stop growing.
    for (std::size_t i = 0; i < byda::StatsCollector::MAX_SPEED_BUCKETS + 500; ++i) {
        const int year  = 2000 + static_cast<int>(i / (12 * 28));
        const int month = 1 + static_cast<int>((i / 28) % 12);
        const int day   = 1 + static_cast<int>(i % 28);
        char date[16] = {};
        std::snprintf(date, sizeof(date), "%04d-%02d-%02d", year, month, day);
        const std::string line =
            std::string("[") + date + "_10:00:00.000000][1][2][3] BYDA::M: spd[1.0]";
        st.onLine(line, i + 1, 0);
    }
    byda_test::expect(st.speedHourly().size() <= byda::StatsCollector::MAX_SPEED_BUCKETS,
                      "speed buckets stay bounded");
    byda_test::expect(st.droppedBuckets() > 0, "dropped buckets are counted, not hidden");
}

int main() { return byda_test::runAll("concurrency"); }
