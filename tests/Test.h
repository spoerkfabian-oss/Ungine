#pragma once
// Minimal self-registering test harness (no third-party dependency).
#include <cstdio>
#include <exception>
#include <string_view>
#include <vector>

namespace Test {

struct Case {
    const char* name;
    void (*fn)();
};

inline std::vector<Case>& Cases()
{
    static std::vector<Case> cases;
    return cases;
}

inline int& Failures()
{
    static int failures = 0;
    return failures;
}

// The case RunAll is executing (nullptr outside one): named by the crash report.
inline const char*& CurrentCase()
{
    static const char* current = nullptr;
    return current;
}

// Windows: unhandled exceptions print the current case and a symbolized stack (CrashReport.cpp).
void InstallCrashReport();

struct Registrar {
    Registrar(const char* name, void (*fn)()) { Cases().push_back({name, fn}); }
};

// Whether `name` contains one of the comma-separated texts of `filter`.
inline bool Wanted(std::string_view name, std::string_view filter)
{
    while (!filter.empty()) {
        const std::size_t      comma = filter.find(',');
        const std::string_view text  = filter.substr(0, comma);
        if (!text.empty() && name.find(text) != std::string_view::npos)
            return true;
        filter.remove_prefix(comma == std::string_view::npos ? filter.size() : comma + 1);
    }
    return false;
}

// Runs every case (or only those containing `filter`, see Wanted); returns the process exit code.
inline int RunAll(std::string_view filter = {})
{
    int failedCases = 0;
    for (const Case& c : Cases()) {
        if (!filter.empty() && !Wanted(c.name, filter))
            continue;
        const int before = Failures();
        CurrentCase()    = c.name;
        try {
            c.fn();
        } catch (const std::exception& e) {
            std::fprintf(stderr, "  unexpected exception: %s\n", e.what());
            ++Failures();
        }
        CurrentCase()   = nullptr;
        const bool ok = Failures() == before;
        failedCases += ok ? 0 : 1;
        std::printf("[%s] %s\n", ok ? " OK " : "FAIL", c.name);
        std::fflush(stdout); // piped stdout is fully buffered (Windows): a crash would lose the log
    }
    std::printf("%d case(s) failed\n", failedCases);
    std::fflush(stdout); // sanitizers may _exit() before stdio is flushed
    return failedCases == 0 ? 0 : 1;
}

} // namespace Test

#define TEST_CASE(name)                                            \
    static void name();                                            \
    static const ::Test::Registrar name##_registrar{#name, name}; \
    static void name()

#define CHECK(expr)                                                                           \
    do {                                                                                      \
        if (!(expr)) {                                                                        \
            std::fprintf(stderr, "  %s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #expr); \
            ++::Test::Failures();                                                             \
        }                                                                                     \
    } while (0)
