#pragma once
#include "../src/core/TraceSession.h"

// Minimal dependency-free test harness (no network, no third-party framework).

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <random>
#include <string>
#include <vector>

namespace cyntest {

// For the files of a test: a folder that no other process has (the same test may run from two builds at the same
// time), deleted at the end.
inline const std::filesystem::path& tempFolder() {
    struct Folder {
        std::filesystem::path path =
            std::filesystem::temp_directory_path() / ("cynebyr_test_" + std::to_string(std::random_device{}()));
        Folder() { std::filesystem::create_directories(path); }
        ~Folder() {
            std::error_code ignored;
            std::filesystem::remove_all(path, ignored);
        }
        Folder(const Folder&) = delete;
        Folder& operator=(const Folder&) = delete;
    };
    static const Folder folder;
    return folder.path;
}

struct TestCase {
    const char* name;
    std::function<void()> fn;
};

inline std::vector<TestCase>& registry() {
    static std::vector<TestCase> tests;
    return tests;
}

inline int& failures() {
    static int count = 0;
    return count;
}

inline int& checks() {
    static int count = 0;
    return count;
}

struct Registrar {
    Registrar(const char* name, std::function<void()> fn) { registry().push_back({name, std::move(fn)}); }
};

// Indirection so constant conditions do not trigger "conditional expression is constant".
inline bool truth(bool v) { return v; }

inline void reportFailure(const char* file, int line, const std::string& what) {
    ++failures();
    std::fprintf(stderr, "  FAILED %s:%d: %s\n", file, line, what.c_str());
}

inline int runAll(const char* suite) {
    cynebyr::app::TraceSession traceSession;
    CYN_TRACE_SCOPE("CyNebyr.TestSuite");
    std::printf("[%s] running %zu test cases\n", suite, registry().size());
    int failedCases = 0;
    for (const TestCase& t : registry()) {
        const int before = failures();
        std::printf("  - %s\n", t.name);
        std::fflush(stdout);
        t.fn();
        if (failures() != before) {
            ++failedCases;
            std::printf("    -> FAILED\n");
        }
    }
    std::printf("[%s] %d checks, %d failures, %d/%zu cases failed\n", suite, checks(), failures(), failedCases,
                registry().size());
    return failures() == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}

} // namespace cyntest

#define CYN_CONCAT_IMPL(a, b) a##b
#define CYN_CONCAT(a, b) CYN_CONCAT_IMPL(a, b)
#define TEST_CASE(name)                                                                                          \
    static void CYN_CONCAT(cyn_test_fn_, __LINE__)();                                                            \
    static const cyntest::Registrar CYN_CONCAT(cyn_test_reg_, __LINE__)(name, &CYN_CONCAT(cyn_test_fn_, __LINE__)); \
    static void CYN_CONCAT(cyn_test_fn_, __LINE__)()

#define CHECK(cond)                                                                                              \
    do {                                                                                                         \
        ++cyntest::checks();                                                                                     \
        if (!cyntest::truth(static_cast<bool>(cond))) {                                                                                           \
            cyntest::reportFailure(__FILE__, __LINE__, #cond);                                                   \
        }                                                                                                        \
    } while (0)

#define CHECK_MSG(cond, msg)                                                                                     \
    do {                                                                                                         \
        ++cyntest::checks();                                                                                     \
        if (!cyntest::truth(static_cast<bool>(cond))) {                                                                                           \
            cyntest::reportFailure(__FILE__, __LINE__, std::string(#cond) + " :: " + (msg));                     \
        }                                                                                                        \
    } while (0)

#define CHECK_NEAR(a, b, eps)                                                                                    \
    do {                                                                                                         \
        ++cyntest::checks();                                                                                     \
        const double cyn_a_ = static_cast<double>(a);                                                            \
        const double cyn_b_ = static_cast<double>(b);                                                            \
        if (!(std::fabs(cyn_a_ - cyn_b_) <= static_cast<double>(eps))) {                                         \
            cyntest::reportFailure(__FILE__, __LINE__,                                                           \
                                   std::string(#a " ~= " #b "  (") + std::to_string(cyn_a_) + " vs " +           \
                                       std::to_string(cyn_b_) + ")");                                            \
        }                                                                                                        \
    } while (0)

#define CYN_TEST_MAIN(suite)                                                                                     \
    int main() { return cyntest::runAll(suite); }
