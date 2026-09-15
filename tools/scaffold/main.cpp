// schemata scaffold -- reverse-engineers C++ entities from a live database.
//
// Reads the schema through the same reader the differ uses, so what is
// scaffolded and what is diffed can never disagree about what is there.

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <schemata/core/error.h>
#include <schemata/core/version.h>
#include <schemata/scaffold/emit.h>
#include <schemata/schema/snapshot.h>

#if defined(SCAFFOLD_HAS_SCH_SQLITE)
#include <schemata/sqlite.h>
#endif
#if defined(SCAFFOLD_HAS_SCH_MYSQL)
#include <schemata/mysql.h>
#endif
#if defined(SCAFFOLD_HAS_SCH_MARIADB)
#include <schemata/mariadb.h>
#endif

/// Whether this build delay-loads a database client, which is what the
/// Windows-only code below exists for. MSVC's linker is the one that does the
/// delay-loading, so that is the condition rather than the platform alone.
#if defined(_WIN32) && defined(_MSC_VER) &&                                                  \
    (defined(SCAFFOLD_HAS_SCH_MYSQL) || defined(SCAFFOLD_HAS_SCH_MARIADB))
#define SCAFFOLD_DELAY_LOADS_CLIENT 1
#endif

// Windows always, rather than only for the delay-load hook below: the
// arguments this tool is given have to be read from the wide command line,
// whatever it was built against.
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <shellapi.h>
#endif

#if defined(SCAFFOLD_DELAY_LOADS_CLIENT)
#include <delayimp.h>

namespace {

/// Every DLL this executable delay-loads, read from its own image.
///
/// Read rather than named, so the check asks for exactly the file the loader
/// will look for: the name is whatever the linked client's import library
/// said, which the build knows and this source does not.
[[nodiscard]] std::vector<std::string> delay_loaded_libraries() {
    std::vector<std::string> names;

    const auto* base = static_cast<const void*>(GetModuleHandleW(nullptr));
    const auto* dos  = static_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt   = static_cast<const IMAGE_NT_HEADERS*>(
        static_cast<const void*>(static_cast<const char*>(base) + dos->e_lfanew));

    const auto& directory = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT];
    if (directory.VirtualAddress == 0) {
        return names;
    }

    const auto* descriptor = static_cast<const IMAGE_DELAYLOAD_DESCRIPTOR*>(
        static_cast<const void*>(static_cast<const char*>(base) + directory.VirtualAddress));
    for (; descriptor->DllNameRVA != 0; ++descriptor) {
        names.emplace_back(static_cast<const char*>(base) + descriptor->DllNameRVA);
    }
    return names;
}

/// Load the database client before anything calls into it, or say which
/// library is missing.
///
/// The tool used to import the client at load time, so without libmysql.dll
/// on PATH it could not start at all -- no `--version`, no SQLite scaffold,
/// just 0xC0000135 and no output. It is delay-loaded now, which lets
/// everything that does not connect to a server run without it; this turns
/// the one case that does need it into a message rather than an unhandled
/// structured exception from inside the first client call.
[[nodiscard]] bool client_library_loads(const char* engine) {
    for (const auto& name : delay_loaded_libraries()) {
        if (LoadLibraryA(name.c_str()) == nullptr) {
            const unsigned long code = GetLastError();
            std::fprintf(stderr,
                         "schemata: connecting to %s needs the database client library '%s', "
                         "which could not be loaded (Windows error %lu). Put the directory "
                         "that holds it on PATH -- the client's lib or bin directory -- or copy "
                         "it beside schemata.exe.\n",
                         engine, name.c_str(), code);
            return false;
        }
    }
    return true;
}

/// The backstop for what the check above cannot see.
///
/// A library can load and still not be the client this tool was built
/// against -- a different client's DLL under the expected name -- and then a
/// function is missing rather than the file. Without a hook that surfaces as
/// an unhandled 0xC06D007F from somewhere inside the driver, with no message
/// at all. There is no sensible way to carry on from inside a call that has
/// no function to call, so this reports and exits.
FARPROC WINAPI delay_load_failed(unsigned reason, PDelayLoadInfo info) {
    if (reason == dliFailLoadLib) {
        std::fprintf(stderr,
                     "schemata: the database client library '%s' could not be loaded "
                     "(Windows error %lu). Put the directory that holds it on PATH, or copy it "
                     "beside schemata.exe.\n",
                     info->szDll, info->dwLastError);
    } else if (reason == dliFailGetProc) {
        std::fprintf(stderr,
                     "schemata: the database client library '%s' was loaded but does not "
                     "provide '%s'; it is not the client this tool was built against.\n",
                     info->szDll,
                     info->dlp.fImportByName ? info->dlp.szProcName : "a function it needs");
    } else {
        return nullptr;
    }
    std::exit(1);
}

} // namespace

// Global and unmangled: the delay-load helper looks for exactly this name.
const PfnDliHook __pfnDliFailureHook2 = delay_load_failed;
#endif

namespace {

/// The marker every generated file carries.
///
/// A file that does not start with it was written by a person, so the tool
/// refuses to overwrite it however the names collide.
constexpr std::string_view generated_marker = "// Generated by schemata scaffold";

/// The command line as UTF-8, whatever the console's code page is.
///
/// Windows hands a narrow `main` its arguments in the process's ANSI code
/// page, and a character that page has no room for arrives as a question
/// mark. `--out C:\models\caf<e-acute>` then wrote into a directory named with a
/// literal `?`, which is not even a legal file name -- the tool reported the
/// files it had written and the directory the operator asked for held nothing.
/// The wide command line is the one Windows really parsed, so it is the one
/// this reads.
[[nodiscard]] std::vector<std::string> arguments(int argc, char** argv) {
#if defined(_WIN32)
    int             count = 0;
    wchar_t** const wide  = CommandLineToArgvW(GetCommandLineW(), &count);
    if (wide == nullptr) {
        return {argv, argv + argc};  // nothing better to fall back to
    }

    std::vector<std::string> out;
    out.reserve(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i) {
        const int bytes =
            WideCharToMultiByte(CP_UTF8, 0, wide[i], -1, nullptr, 0, nullptr, nullptr);
        std::string text(bytes > 1 ? static_cast<std::size_t>(bytes - 1) : 0, '\0');
        if (bytes > 1) {
            WideCharToMultiByte(CP_UTF8, 0, wide[i], -1, text.data(), bytes, nullptr, nullptr);
        }
        out.push_back(std::move(text));
    }
    LocalFree(wide);
    return out;
#else
    return {argv, argv + argc};
#endif
}

/// A path from UTF-8 bytes.
///
/// `std::filesystem::path(std::string)` reads the bytes in the native narrow
/// encoding, which on Windows is the ANSI code page again -- so the UTF-8
/// argument above would be decoded as cp1252 and the directory created under
/// a name nobody typed. The u8 overload says what the bytes are, and the path
/// converts back to exactly the wide string Windows will use.
[[nodiscard]] std::filesystem::path path_from_utf8(std::string_view text) {
    return std::filesystem::path(std::u8string(text.begin(), text.end()));
}

/// A path as UTF-8 bytes, for printing and for SQLite.
[[nodiscard]] std::string utf8_of(const std::filesystem::path& path) {
    const auto bytes = path.u8string();
    return std::string(bytes.begin(), bytes.end());
}

/// Print a message from the library without prefixing it twice.
///
/// Every message the library raises already begins `schemata: `, and the CLI
/// prefixed its own on top, so a real failure read `schemata: schemata: cannot
/// open ...` while an argument error -- which the CLI writes itself -- read
/// correctly. Checking rather than stripping unconditionally, so a message
/// that arrives without the prefix still gets one.
void report(std::string_view message) {
    constexpr std::string_view prefix = "schemata: ";
    if (message.starts_with(prefix)) {
        std::fprintf(stderr, "%s\n", std::string(message).c_str());
    } else {
        std::fprintf(stderr, "schemata: %s\n", std::string(message).c_str());
    }
}

void usage() {
    std::printf("schemata %s\n\n", std::string(schemata::version()).c_str());
    std::printf("usage: schemata scaffold --from <connection> --out <dir> [options]\n\n");
    std::printf("connection:\n");
    std::printf("  sqlite:<path>\n");
    std::printf("  mysql://<user>@<host>[:<port>]/<database>\n");
    std::printf("  mariadb://<user>@<host>[:<port>]/<database>\n\n");
    std::printf("options:\n");
    std::printf("  --namespace <ns>   namespace for the entities (default: model)\n");
    std::printf("  --context <name>   context file and factory name (default: Schema)\n");
    std::printf("  --custom-hooks     emit an #include \"<Entity>.custom.inl\" hook\n");
    std::printf("  --dry-run          list what would be written, write nothing\n");
    std::printf("  --version          print the version and exit\n\n");
    std::printf("The password is read from SCHEMATA_PASSWORD. It is deliberately not a\n");
    std::printf("command-line option: arguments are visible to every process on the\n");
    std::printf("machine and are kept in shell history.\n");
}

/// Read an environment variable, or fall back.
///
/// `maybe_unused` because both callers sit inside the MySQL and MariaDB
/// branches: a build with neither client library compiles them out and
/// leaves this defined and uncalled, which Clang treats as an error under
/// -Werror. Guarding the definition with the same two macros would leave
/// the next caller to rediscover why it is conditional.
[[nodiscard, maybe_unused]] std::string env_or(const char* name,
                                               std::string fallback) {
    const char* value = std::getenv(name);
    return (value == nullptr || *value == '\0') ? std::move(fallback) : std::string(value);
}

/// Split `user@host:port/database` out of a server connection string.
struct ServerTarget {
    std::string   user;
    std::string   host = "localhost";
    std::uint16_t port = 0;
    std::string   database;
};

[[nodiscard]] std::optional<ServerTarget> parse_server(std::string_view rest) {
    ServerTarget target;

    const auto at = rest.find('@');
    if (at == std::string_view::npos) {
        return std::nullopt;
    }
    target.user = std::string(rest.substr(0, at));
    rest.remove_prefix(at + 1);

    const auto slash = rest.find('/');
    if (slash == std::string_view::npos) {
        return std::nullopt;
    }
    target.database = std::string(rest.substr(slash + 1));

    auto authority = rest.substr(0, slash);
    if (const auto colon = authority.find(':'); colon != std::string_view::npos) {
        const auto port_text = std::string(authority.substr(colon + 1));
        authority            = authority.substr(0, colon);
        try {
            target.port = static_cast<std::uint16_t>(std::stoi(port_text));
        } catch (const std::exception&) {
            return std::nullopt;
        }
    }
    if (!authority.empty()) {
        target.host = std::string(authority);
    }
    if (target.user.empty() || target.database.empty()) {
        return std::nullopt;
    }
    return target;
}

[[nodiscard]] std::unique_ptr<schemata::driver::Connection> open(std::string_view spec) {
    if (spec.starts_with("sqlite:")) {
#if defined(SCAFFOLD_HAS_SCH_SQLITE)
        auto path = std::string(spec.substr(7));

        // Said rather than created. Opening read-write made a mistyped path a
        // new empty database, and the tool then reported that the database
        // had no tables -- about a file it had created itself, a moment
        // earlier, next to the one that was meant.
        std::error_code ec;
        if (!std::filesystem::exists(path_from_utf8(path), ec)) {
            std::fprintf(stderr,
                         "schemata: there is no database at '%s'. The scaffold reads an "
                         "existing database; it does not create one.\n",
                         path.c_str());
            return nullptr;
        }

        schemata::SqliteOptions sqlite_options;
        // SQLite takes a file name as UTF-8 on every platform, which is what
        // the argument already is.
        sqlite_options.path = std::move(path);

        // A reader, and nothing else. Read-write left a -wal and a -shm file
        // beside the database and switched the journal mode of one whose
        // application had deliberately not -- a lasting change to a
        // production file, made by a tool that only wanted to look at it.
        sqlite_options.read_only = true;
        return schemata::sqlite(std::move(sqlite_options));
#else
        std::fprintf(stderr, "schemata: this build has no SQLite support\n");
        return nullptr;
#endif
    }

    for (const auto prefix : {"mysql://", "mariadb://"}) {
        if (!spec.starts_with(prefix)) {
            continue;
        }
        const auto target = parse_server(spec.substr(std::string_view(prefix).size()));
        if (!target) {
            std::fprintf(stderr,
                         "schemata: could not read '%s'; expected "
                         "<engine>://<user>@<host>[:<port>]/<database>\n",
                         std::string(spec).c_str());
            return nullptr;
        }

        [[maybe_unused]] const bool maria = std::string_view(prefix).starts_with("mariadb");

#if defined(SCAFFOLD_DELAY_LOADS_CLIENT)
        if (!client_library_loads(maria ? "MariaDB" : "MySQL")) {
            return nullptr;
        }
#endif

        // Both schemes go to the one MySQL-family archive this tool links.
        // It links one because two cannot share a binary -- their clients
        // export the same functions -- and one is enough, because the dialect
        // is read from the server rather than taken from the archive. The
        // scheme says what the user expects to find; the server says what is
        // there.
#if defined(SCAFFOLD_HAS_SCH_MYSQL) || defined(SCAFFOLD_HAS_SCH_MARIADB)
        schemata::MySqlOptions options;
        options.host     = target->host;
        options.port     = target->port == 0 ? 3306 : target->port;
        options.user     = target->user;
        options.password = env_or("SCHEMATA_PASSWORD", "");
        options.database = target->database;
#  if defined(SCAFFOLD_HAS_SCH_MYSQL)
        return schemata::mysql(std::move(options));
#  else
        return schemata::mariadb(std::move(options));
#  endif
#else
        std::fprintf(stderr, "schemata: this build has no MySQL or MariaDB support\n");
        return nullptr;
#endif
    }

    std::fprintf(stderr, "schemata: '%s' does not name a supported engine\n",
                 std::string(spec).c_str());
    return nullptr;
}

/// Say on stderr what the database holds that the scaffold leaves out.
///
/// The reader reads tables. A view is not one, and neither is a MariaDB
/// sequence, which the server lists among its tables; neither gets an entity.
/// Printing "scaffolded 7 table(s)" and nothing about the eighth object is how
/// a MariaDB system-versioned table once went missing from a scaffold without
/// a word, so everything left out is named.
void report_skipped_objects(schemata::driver::Connection& db) {
    const bool server = schemata::is_mysql_family(db.dialect());
    auto       stmt   = db.prepare(
        server ? "SELECT TABLE_NAME, TABLE_TYPE FROM information_schema.TABLES "
                         "WHERE TABLE_SCHEMA = DATABASE() "
                         "AND TABLE_TYPE NOT IN ('BASE TABLE', 'SYSTEM VERSIONED') "
                         "ORDER BY TABLE_NAME"
                       : "SELECT name, type FROM sqlite_master WHERE type = 'view' ORDER BY name");
    while (stmt->step()) {
        std::string kind = stmt->get_string(1);
        for (char& c : kind) {
            if (c >= 'A' && c <= 'Z') {
                c = static_cast<char>(c - 'A' + 'a');
            }
        }
        std::fprintf(stderr, "schemata: skipped %s '%s': only tables are scaffolded\n",
                     kind.c_str(), stmt->get_string(0).c_str());
    }
}

/// True when this path may be written: absent, or previously generated.
[[nodiscard]] bool safe_to_write(const std::filesystem::path& path) {
    std::ifstream existing(path);
    if (!existing) {
        return true;  // nothing there
    }
    std::string first;
    std::getline(existing, first);
    return first.starts_with(generated_marker);
}

} // namespace

int main(int argc, char** argv) {
    const auto                    command_line = arguments(argc, argv);
    std::vector<std::string_view> args(command_line.begin() +
                                           (command_line.empty() ? 0 : 1),
                                       command_line.end());

    if (!args.empty() && args.front() == "--version") {
        std::printf("%s\n", std::string(schemata::version()).c_str());
        return 0;
    }

    // `schemata scaffold ...` and `schemata ...` both work; the subcommand is
    // there so the tool can grow others without breaking the spelling.
    if (!args.empty() && args.front() == "scaffold") {
        args.erase(args.begin());
    }

    std::string             connection;
    std::filesystem::path   out;
    schemata::scaffold::Options options;
    bool                    dry_run = false;

    for (std::size_t i = 0; i < args.size(); ++i) {
        const auto next = [&](std::string_view flag) -> std::string_view {
            if (i + 1 >= args.size()) {
                std::fprintf(stderr, "schemata: %s needs a value\n", std::string(flag).c_str());
                std::exit(2);
            }
            return args[++i];
        };

        if (args[i] == "--from") {
            connection = std::string(next("--from"));
        } else if (args[i] == "--out") {
            out = path_from_utf8(next("--out"));
        } else if (args[i] == "--namespace") {
            options.name_space = std::string(next("--namespace"));
        } else if (args[i] == "--context") {
            options.context = std::string(next("--context"));
        } else if (args[i] == "--custom-hooks") {
            options.custom_hooks = true;
        } else if (args[i] == "--dry-run") {
            dry_run = true;
        } else if (args[i] == "--help" || args[i] == "-h") {
            usage();
            return 0;
        } else {
            std::fprintf(stderr, "schemata: unknown option '%s'\n",
                         std::string(args[i]).c_str());
            return 2;
        }
    }

    if (connection.empty() || (out.empty() && !dry_run)) {
        usage();
        return 2;
    }

    try {
        auto db = open(connection);
        if (!db) {
            return 1;
        }

        const auto snapshot = schemata::read_schema(*db);
        report_skipped_objects(*db);
        if (snapshot.tables.empty()) {
            std::fprintf(stderr, "schemata: the database has no tables to scaffold\n");
            return 1;
        }

        const auto files = schemata::scaffold::emit(snapshot, options);

        // On stderr, so a pipeline capturing the list of files still shows
        // what the scaffold could not map. Each of these is also a comment in
        // the generated source, next to where the thing would have been.
        for (const auto& left_out : schemata::scaffold::omissions(snapshot)) {
            std::fprintf(stderr, "schemata: not scaffolded: %s\n", left_out.c_str());
        }

        if (dry_run) {
            std::printf("would write %zu file(s) for %zu table(s):\n", files.size(),
                        snapshot.tables.size());
            for (const auto& f : files) {
                std::printf("  %s\n", f.path.c_str());
            }
            return 0;
        }

        std::error_code ec;
        std::filesystem::create_directories(out, ec);
        if (ec) {
            std::fprintf(stderr, "schemata: could not create '%s': %s\n",
                         utf8_of(out).c_str(), ec.message().c_str());
            return 1;
        }

        // Check every target before writing any of them, so a collision
        // leaves the directory as it was rather than half-rewritten.
        for (const auto& f : files) {
            if (!safe_to_write(out / f.path)) {
                std::fprintf(stderr,
                             "schemata: '%s' was not written by the scaffold; refusing to "
                             "overwrite it. Move it aside, or scaffold into another "
                             "directory.\n",
                             utf8_of(out / f.path).c_str());
                return 1;
            }
        }

        for (const auto& f : files) {
            const auto  path = out / f.path;
            std::ofstream file(path, std::ios::binary | std::ios::trunc);
            if (!file) {
                std::fprintf(stderr, "schemata: could not write '%s'\n",
                             utf8_of(path).c_str());
                return 1;
            }
            file << f.content;
            std::printf("  %s\n", utf8_of(path).c_str());
        }

        std::printf("\nscaffolded %zu table(s) into %s\n", snapshot.tables.size(),
                    utf8_of(out).c_str());
        return 0;
    } catch (const schemata::error& e) {
        report(e.what());
        return 1;
    }
}
