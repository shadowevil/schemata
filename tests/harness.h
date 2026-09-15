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
//
// The cases run in a worker process the executable starts itself, so a test
// that crashes costs only that test. `--in-process` runs them in this process
// instead, which is what a debugger wants:
//
//     sch_tests --in-process sqlite

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

#if defined(_MSC_VER) && defined(_DEBUG)
#include <crtdbg.h>
#endif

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

/// Let a crash end the process instead of waiting on a dialog.
///
/// A debug build of the MSVC runtime answers a failed assertion -- including
/// the standard library's own checks, such as `front()` on an empty vector --
/// or `abort()` with a message box, and a run nobody is watching then waits
/// on it for ever. Reported to stderr instead, the process ends, and the
/// worker that was running it is replaced.
inline void report_crashes_without_dialogs() {
#ifdef _MSC_VER
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
#if defined(_MSC_VER) && defined(_DEBUG)
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
    _CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
#endif
}

/// Whether a case belongs to a run with this filter.
///
/// Suites named `harness_...` test the harness itself -- one of them crashes
/// on purpose -- so they run only when asked for by name.
inline bool selected(const Case& c, std::string_view filter) {
    return filter.empty() ? !c.suite.starts_with("harness_") : c.suite == filter;
}

struct Tally {
    int passed  = 0;
    int failed  = 0;
    int skipped = 0;
    int matched = 0;
};

/// Run the selected cases, starting at registry index `first`.
///
/// `progress`, when given, gets a line as each case starts and another as it
/// ends, flushed at once: a process that dies inside a case leaves behind a
/// record of which case that was.
inline Tally run_cases(std::string_view filter, std::size_t first, std::ostream* progress) {
    Tally tally;
    const auto& cases = registry();
    for (std::size_t index = first; index < cases.size(); ++index) {
        const Case& c = cases[index];
        if (!selected(c, filter)) {
            continue;
        }
        ++tally.matched;
        std::string label;
        label.append(c.suite).append(".").append(c.name);

        // Announce before running and flush immediately: when a test crashes
        // rather than fails, a block-buffered stdout would otherwise discard
        // every line and leave no trace of which one it was.
        std::printf("  ....  %s\r", label.c_str());
        std::fflush(stdout);
        if (progress != nullptr) {
            *progress << "start " << index << '\n' << std::flush;
        }

        char outcome = 'p';
        try {
            c.fn();
            ++tally.passed;
            std::printf("  pass  %s\n", label.c_str());
        } catch (const Skipped& s) {
            outcome = 's';
            ++tally.skipped;
            std::printf("  skip  %s (%s)\n", label.c_str(), s.reason.c_str());
        } catch (const Failure& f) {
            outcome = 'f';
            ++tally.failed;
            std::printf("  FAIL  %s\n        %s\n", label.c_str(), f.message.c_str());
        } catch (const std::exception& e) {
            outcome = 'f';
            ++tally.failed;
            std::printf("  FAIL  %s\n        unexpected exception: %s\n",
                        label.c_str(), e.what());
        } catch (...) {
            outcome = 'f';
            ++tally.failed;
            std::printf("  FAIL  %s\n        unexpected non-standard exception\n",
                        label.c_str());
        }
        std::fflush(stdout);
        if (progress != nullptr) {
            *progress << outcome << ' ' << index << '\n' << std::flush;
        }
    }
    if (progress != nullptr) {
        *progress << "done\n" << std::flush;
    }
    return tally;
}

/// Run the selected cases in worker processes, replacing one that crashes.
///
/// A test that crashes rather than fails -- indexing an empty result is
/// enough -- used to end the whole run, so one regression hid every later
/// result in the suite. A worker records each case as it starts and ends;
/// when it dies inside one, that case is reported as a crash and a new worker
/// carries on from the case after it.
inline Tally supervise(std::string_view filter) {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const std::string path =
        (std::filesystem::temp_directory_path() / ("sch_test_" + std::to_string(stamp) + ".progress"))
            .string();

    Tally total;
    std::size_t first = 0;
    for (;;) {
        std::error_code ignored;
        std::filesystem::remove(path, ignored);
        const int code = run_program(
            executable_path(),
            {"--worker", filter.empty() ? std::string("-") : std::string(filter),
             std::to_string(first), path});

        bool        done     = false;
        bool        inside   = false;
        std::size_t current  = 0;
        std::ifstream in(path);
        std::string   word;
        while (in >> word) {
            if (word == "done") {
                done = true;
                break;
            }
            std::size_t index = 0;
            if (!(in >> index)) {
                break;
            }
            if (word == "start") {
                inside  = true;
                current = index;
                ++total.matched;
                continue;
            }
            inside = false;
            if (word == "p") {
                ++total.passed;
            } else if (word == "s") {
                ++total.skipped;
            } else {
                ++total.failed;
            }
        }
        in.close();

        if (done) {
            break;
        }
        ++total.failed;
        if (!inside) {
            // Nothing to skip past, so another worker would die the same way.
            std::printf("  CRASH  the test process ended outside any test (exit code %d)\n",
                        code);
            break;
        }
        const Case& c = registry()[current];
        std::printf("  CRASH  %.*s.%.*s\n        the test process ended inside this test "
                    "(exit code %d); carrying on with the next\n",
                    static_cast<int>(c.suite.size()), c.suite.data(),
                    static_cast<int>(c.name.size()), c.name.data(), code);
        std::fflush(stdout);
        first = current + 1;
    }

    std::error_code ignored;
    std::filesystem::remove(path, ignored);
    return total;
}

inline int run(int argc, char** argv) {
    report_crashes_without_dialogs();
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
    if (argc > 4 && std::string_view(argv[1]) == "--worker") {
        const std::string_view filter =
            std::string_view(argv[2]) == "-" ? std::string_view{} : std::string_view(argv[2]);
        std::ofstream progress(argv[4]);
        (void)run_cases(filter, std::stoull(argv[3]), &progress);
        return 0;
    }

    const bool in_process = argc > 1 && std::string_view(argv[1]) == "--in-process";
    const int  filter_at  = in_process ? 2 : 1;
    const std::string_view filter = argc > filter_at ? argv[filter_at] : std::string_view{};

    const Tally tally = in_process ? run_cases(filter, 0, nullptr) : supervise(filter);
    const int passed  = tally.passed;
    const int failed  = tally.failed;
    const int skipped = tally.skipped;
    const int matched = tally.matched;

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
