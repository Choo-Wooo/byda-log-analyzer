/**
 * @file TestSupport.hpp
 * @brief Minimal TDD harness: no external framework, so tests build anywhere the project
 * builds. Test functions are named TDD_<behaviour> and registered here.
 */
#pragma once
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

namespace byda_test {

/// @brief One registered test: its name and its body.
struct test_case {
    std::string           name;
    std::function<void()> fn;
};

inline std::vector<test_case>& registry() {
    static std::vector<test_case> cases;
    return cases;
}

inline int& failureCount() {
    static int failures = 0;
    return failures;
}

inline void expect(bool cond, const char* what) {
    if (!cond) {
        std::fprintf(stderr, "  FAIL: %s\n", what);
        ++failureCount();
    }
}

template <typename A, typename B>
void expectEq(const A& got, const B& want, const char* what) {
    if (!(got == want)) {
        std::fprintf(stderr, "  FAIL: %s\n", what);
        ++failureCount();
    }
}

/// @brief Static registrar that adds a test to the suite at load time.
struct Registrar {
    Registrar(const char* name, std::function<void()> fn) {
        registry().push_back(test_case{name, std::move(fn)});
    }
};

inline int runAll(const char* suite) {
    std::fprintf(stderr, "== %s: %zu test(s)\n", suite, registry().size());
    for (const test_case& t : registry()) {
        const int before = failureCount();
        t.fn();
        std::fprintf(stderr, "%s %s\n", (failureCount() == before) ? "[ ok ]" : "[FAIL]",
                     t.name.c_str());
    }
    if (failureCount() == 0) {
        std::fprintf(stderr, "== %s: all tests passed\n", suite);
        return 0;
    }
    std::fprintf(stderr, "== %s: %d check(s) failed\n", suite, failureCount());
    return 1;
}

} // namespace byda_test

// Declares and registers a test in one line.
#define BYDA_TEST(name)                                                        \
    static void name();                                                        \
    static byda_test::Registrar name##_registrar(#name, name);                 \
    static void name()

