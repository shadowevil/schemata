#pragma once

// A deliberately tiny test harness.
//
// Schemata has no third-party dependencies, and adding one to run its own
// tests would be a strange place to start. This is roughly ninety lines and
// covers what the suite actually needs: registration, assertions, exception
// checks, and a skip path for tests that need a database that is not
// configured.
//
// Tests are grouped by suite. The executable takes an optional suite name so
// CTest can register each one separately:
//
//     sch_tests            run everything
//     sch_tests sqlite     run only the sqlite suite

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <string>
#include <string_view>
#include <vector>

#ifndef _WIN32
#include <spawn.h>
#include <sys/wait.h>

extern char** environ;
#endif

namespace sch_test {

/// Thrown by SKIP() to abandon a test without failing it.
struct Skipped {
    std::string reason;
};

struct Case {
    std::string_view suite;
    std::string_view name;
    void (*fn)();
};

inline std::vector<Case>& registry() {
    static std::vector<Case> cases;
    return cases;
}

struct Registrar {
    Registrar(std::string_view suite, std::string_view name, void (*fn)()) {
        registry().push_back({suite, name, fn});
    }
};

/// Raised by the CHECK macros. Carries an already-formatted message.
struct Failure {
    std::string message;
};

inline void fail(const char* file, int line, const std::string& detail) {
    throw Failure{std::string(file) + ":" + std::to_string(line) + ": " + detail};
}

/// A body a test runs in a separate process of this same executable.
///
/// Some faults only exist between processes -- two of them racing for one
/// database file is the one that needed this -- and threads in one process
/// share enough state to hide them. Rather than build a second executable,
/// a test re-runs this one with `--child <name>` and whatever arguments it
/// wants, and the process exits with the body's return code.
struct ChildBody {
    std::string_view name;
    int (*fn)(int argc, char** argv);
};

inline std::vector<ChildBody>& child_bodies() {
    static std::vector<ChildBody> bodies;
    return bodies;
}

struct ChildRegistrar {
    ChildRegistrar(std::string_view name, int (*fn)(int argc, char** argv)) {
        child_bodies().push_back({name, fn});
    }
};

/// The path this executable was started by, for re-running it.
inline std::string& executable_path() {
    static std::string path;
    return path;
}

/// Run a program with these arguments and wait for it.
///
/// \returns its exit code, or -1 when it could not be started or did not
///          exit normally.
/// Safe to call from several threads at once, and the programs then run at
/// once too -- which a test of processes racing each other depends on.
inline int run_program(const std::string& program, const std::vector<std::string>& arguments) {
    std::fflush(stdout);
#ifdef _WIN32
    std::string command = "\"" + program + "\"";
    for (const auto& argument : arguments) {
        command += " \"" + argument + "\"";
    }
    // cmd.exe strips the first and last quote of a command that holds more
    // than two, so the whole line is wrapped once more to survive that.
    command = "\"" + command + "\"";
    return std::system(command.c_str());
#else
    // Not std::system. On macOS it serialises: children launched from eight
    // threads ran one after another, each waiting for the last to exit, so
    // the concurrent-ensure_schema test took three minutes there and raced
    // nothing. A spawn and a wait on that one pid serialise nothing.
    std::vector<std::string> owned{program};
    owned.insert(owned.end(), arguments.begin(), arguments.end());
    std::vector<char*> argv;
    for (auto& argument : owned) {
        argv.push_back(argument.data());
    }
    argv.push_back(nullptr);

    pid_t pid = 0;
    if (posix_spawnp(&pid, argv[0], nullptr, nullptr, argv.data(), environ) != 0) {
        return -1;
    }
    int status = 0;
    while (waitpid(pid, &status, 0) == -1) {
        if (errno != EINTR) {
            return -1;
        }
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
#endif
}

/// Run a registered child body in a new process and wait for it.
///
/// \returns zero when the child succeeded. Anything else is a failure, and
///          what it means beyond that is up to the body.
inline int run_child(std::string_view name, const std::vector<std::string>& arguments) {
    std::vector<std::string> all{"--child", std::string(name)};
    all.insert(all.end(), arguments.begin(), arguments.end());
    return run_program(executable_path(), all);
}

inline int run(int argc, char** argv) {
    if (argc > 0 && argv[0] != nullptr) {
        executable_path() = argv[0];
    }
    if (argc > 2 && std::string_view(argv[1]) == "--child") {
        for (const auto& body : child_bodies()) {
            if (body.name == argv[2]) {
                return body.fn(argc - 3, argv + 3);
            }
        }
        std::printf("no child body named '%s'\n", argv[2]);
        return 2;
    }

    const std::string_view filter = argc > 1 ? argv[1] : std::string_view{};

    int passed = 0;
    int failed = 0;
    int skipped = 0;
    int matched = 0;

    for (const auto& c : registry()) {
        if (!filter.empty() && c.suite != filter) {
            continue;
        }
        ++matched;
        std::string label;
        label.append(c.suite).append(".").append(c.name);

        // Announce before running and flush immediately: when a test crashes
        // rather than fails, a block-buffered stdout would otherwise discard
        // every line and leave no trace of which one it was.
        std::printf("  ....  %s\r", label.c_str());
        std::fflush(stdout);

        try {
            c.fn();
            ++passed;
            std::printf("  pass  %s\n", label.c_str());
        } catch (const Skipped& s) {
            ++skipped;
            std::printf("  skip  %s (%s)\n", label.c_str(), s.reason.c_str());
        } catch (const Failure& f) {
            ++failed;
            std::printf("  FAIL  %s\n        %s\n", label.c_str(), f.message.c_str());
        } catch (const std::exception& e) {
            ++failed;
            std::printf("  FAIL  %s\n        unexpected exception: %s\n",
                        label.c_str(), e.what());
        } catch (...) {
            ++failed;
            std::printf("  FAIL  %s\n        unexpected non-standard exception\n",
                        label.c_str());
        }
    }

    std::printf("\n%d passed, %d failed, %d skipped\n", passed, failed, skipped);

    if (matched == 0 && !filter.empty()) {
        // A suite that matches nothing is a registration that rotted, not
        // a suite that is clean. Reporting it green is how a whole file's
        // worth of tests goes unrun without anyone noticing.
        std::printf("no tests in suite '%.*s'\n", static_cast<int>(filter.size()),
                    filter.data());
        return 1;
    }

    if (failed > 0) {
        return 1;
    }
    // CTest treats 77 as "skipped" when SKIP_RETURN_CODE says so. A suite
    // that ran nothing but skips reports that rather than a hollow pass.
    if (passed == 0 && skipped > 0) {
        return 77;
    }
    return 0;
}

} // namespace sch_test

// ---------------------------------------------------------------------------
// Macros
// ---------------------------------------------------------------------------

#define SCH_CAT_(a, b) a##b
#define SCH_CAT(a, b)  SCH_CAT_(a, b)

/// Define a test in a suite. The suite name is a bare token, not a string.
#define TEST(suite, name)                                                      \
    static void SCH_CAT(sch_test_fn_, __LINE__)();                             \
    static ::sch_test::Registrar SCH_CAT(sch_test_reg_, __LINE__){             \
        #suite, #name, &SCH_CAT(sch_test_fn_, __LINE__)};                      \
    static void SCH_CAT(sch_test_fn_, __LINE__)()

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            ::sch_test::fail(__FILE__, __LINE__, "CHECK failed: " #cond);       \
        }                                                                      \
    } while (0)

/// Compare within a single full-expression.
///
/// Binding the operands to references first would dangle: an accessor such
/// as Value::as_text() returns a reference into a temporary, and that
/// temporary dies at the end of the declaration rather than living until the
/// comparison. Evaluating both sides inside the `if` keeps every temporary
/// alive across the comparison, and still evaluates each operand once.
#define CHECK_EQ(a, b)                                                         \
    do {                                                                       \
        if (!((a) == (b))) {                                                   \
            ::sch_test::fail(__FILE__, __LINE__,                               \
                             "CHECK_EQ failed: " #a " == " #b);                \
        }                                                                      \
    } while (0)

/// Assert that an expression throws a specific exception type.
#define CHECK_THROWS_AS(expr, type)                                            \
    do {                                                                       \
        bool sch_threw_ = false;                                               \
        try {                                                                  \
            (void)(expr);                                                      \
        } catch (const type&) {                                                \
            sch_threw_ = true;                                                 \
        } catch (...) {                                                        \
            ::sch_test::fail(__FILE__, __LINE__,                               \
                             "expected " #type " from " #expr                  \
                             ", got a different exception");                   \
        }                                                                      \
        if (!sch_threw_) {                                                     \
            ::sch_test::fail(__FILE__, __LINE__,                               \
                             "expected " #type " from " #expr ", got none");   \
        }                                                                      \
    } while (0)

#define CHECK_NOTHROW(expr)                                                    \
    do {                                                                       \
        try {                                                                  \
            (void)(expr);                                                      \
        } catch (const std::exception& sch_e_) {                               \
            ::sch_test::fail(__FILE__, __LINE__,                               \
                             std::string("unexpected exception from " #expr    \
                                         ": ") +                               \
                                 sch_e_.what());                               \
        }                                                                      \
    } while (0)

/// Abandon the test without failing it.
#define SKIP(reason) throw ::sch_test::Skipped{(reason)}
