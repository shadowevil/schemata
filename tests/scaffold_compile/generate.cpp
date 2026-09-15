// Scaffolds a schema whose columns are named after macros, for
// `compile_check.cpp` to compile.
//
// Run while the tests build, so what gets compiled is exactly what the
// scaffolder emits today. Its list is deliberately its own rather than the
// escaper's: a test that read the escaper's set could only prove that the
// names on it are escaped, and the defect was always a name that was not on
// it. These are the object-like macros of the headers the escaper claims to
// cover, each checked against MSVC with `<windows.h>` in the translation unit.
//
// Every column is a nullable integer. A macro that expands to nothing -- `FAR`
// does -- then leaves `std::optional<std::int64_t> {};`, which is the most
// distinctive of the ways this breaks.

#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <string>

#include <schemata/scaffold/emit.h>

namespace {

constexpr const char* names[] = {
    // <cstdio> and <cstdlib>
    "BUFSIZ", "EOF", "FILENAME_MAX", "FOPEN_MAX", "L_tmpnam", "TMP_MAX", "_IOFBF", "_IOLBF",
    "_IONBF", "SEEK_CUR", "SEEK_END", "SEEK_SET", "stderr", "stdin", "stdout", "EXIT_FAILURE",
    "EXIT_SUCCESS", "MB_CUR_MAX", "RAND_MAX", "NULL",

    // <cmath> and <ctime>
    "HUGE_VAL", "HUGE_VALF", "HUGE_VALL", "INFINITY", "NAN", "CLOCKS_PER_SEC",

    // <climits>
    "CHAR_BIT", "SCHAR_MIN", "SCHAR_MAX", "UCHAR_MAX", "CHAR_MIN", "CHAR_MAX", "MB_LEN_MAX",
    "SHRT_MIN", "SHRT_MAX", "USHRT_MAX", "INT_MIN", "INT_MAX", "UINT_MAX", "LONG_MIN",
    "LONG_MAX", "ULONG_MAX", "LLONG_MIN", "LLONG_MAX", "ULLONG_MAX",

    // <cstdint>
    "INT8_MIN", "INT16_MIN", "INT32_MIN", "INT64_MIN", "INT8_MAX", "INT16_MAX", "INT32_MAX",
    "INT64_MAX", "UINT8_MAX", "UINT16_MAX", "UINT32_MAX", "UINT64_MAX", "INT_LEAST8_MIN",
    "INT_LEAST16_MIN", "INT_LEAST32_MIN", "INT_LEAST64_MIN", "INT_LEAST8_MAX",
    "INT_LEAST16_MAX", "INT_LEAST32_MAX", "INT_LEAST64_MAX", "UINT_LEAST8_MAX",
    "UINT_LEAST16_MAX", "UINT_LEAST32_MAX", "UINT_LEAST64_MAX", "INT_FAST8_MIN",
    "INT_FAST16_MIN", "INT_FAST32_MIN", "INT_FAST64_MIN", "INT_FAST8_MAX", "INT_FAST16_MAX",
    "INT_FAST32_MAX", "INT_FAST64_MAX", "UINT_FAST8_MAX", "UINT_FAST16_MAX",
    "UINT_FAST32_MAX", "UINT_FAST64_MAX", "INTPTR_MIN", "INTPTR_MAX", "UINTPTR_MAX",
    "INTMAX_MIN", "INTMAX_MAX", "UINTMAX_MAX", "PTRDIFF_MIN", "PTRDIFF_MAX", "SIZE_MAX",
    "SIG_ATOMIC_MIN", "SIG_ATOMIC_MAX", "WCHAR_MIN", "WCHAR_MAX", "WINT_MIN", "WINT_MAX",

    // <cerrno>
    "errno", "E2BIG", "EACCES", "EADDRINUSE", "EADDRNOTAVAIL", "EAFNOSUPPORT", "EAGAIN",
    "EALREADY", "EBADF", "EBADMSG", "EBUSY", "ECANCELED", "ECHILD", "ECONNABORTED",
    "ECONNREFUSED", "ECONNRESET", "EDEADLK", "EDESTADDRREQ", "EDOM", "EEXIST", "EFAULT",
    "EFBIG", "EHOSTUNREACH", "EIDRM", "EILSEQ", "EINPROGRESS", "EINTR", "EINVAL", "EIO",
    "EISCONN", "EISDIR", "ELOOP", "EMFILE", "EMLINK", "EMSGSIZE", "ENAMETOOLONG", "ENETDOWN",
    "ENETRESET", "ENETUNREACH", "ENFILE", "ENOBUFS", "ENODATA", "ENODEV", "ENOENT",
    "ENOEXEC", "ENOLCK", "ENOLINK", "ENOMEM", "ENOMSG", "ENOPROTOOPT", "ENOSPC", "ENOSR",
    "ENOSTR", "ENOSYS", "ENOTCONN", "ENOTDIR", "ENOTEMPTY", "ENOTRECOVERABLE", "ENOTSOCK",
    "ENOTSUP", "ENOTTY", "ENXIO", "EOPNOTSUPP", "EOVERFLOW", "EOWNERDEAD", "EPERM", "EPIPE",
    "EPROTO", "EPROTONOSUPPORT", "EPROTOTYPE", "ERANGE", "EROFS", "ESPIPE", "ESRCH", "ETIME",
    "ETIMEDOUT", "ETXTBSY", "EWOULDBLOCK", "EXDEV",

    // <windows.h>, and the floating-point error codes MSVC's <math.h> adds
    "ABSOLUTE", "APIENTRY", "APIPRIVATE", "CALLBACK", "CDECL", "CONST", "DELETE", "DOMAIN",
    "ERROR", "FALSE", "FAR", "IGNORE", "IN", "INFINITE", "MAX_PATH", "NEAR", "NO_ERROR",
    "OPAQUE", "OPTIONAL", "OUT", "OVERFLOW", "PASCAL", "PLOSS", "RELATIVE", "SING", "STRICT",
    "TLOSS", "TRANSPARENT", "TRUE", "UNDERFLOW", "VOID", "WINAPI", "WINAPIV", "hyper",
    "interface", "small",

    // What CMake defines for every MSVC target, and the GCC and Clang
    // non-strict predefines.
    "WIN32", "i386", "linux", "unix",
};

/// `<windef.h>` defines these in lower case as well as upper, and a table
/// cannot hold both spellings: column names are case-insensitive on every
/// engine, so `FAR` and `far` in one table are one column declared twice and
/// the model rightly refuses it. They get a table of their own.
constexpr const char* lower_case_names[] = {"cdecl", "far", "near", "pascal"};

/// One table whose key is `id` and whose every other column is a nullable
/// integer named after one of `columns`.
template <typename Names>
schemata::SnapshotTable macro_table(const char* name, const Names& columns) {
    using namespace schemata;

    SnapshotTable table;
    table.name = name;

    SnapshotColumn id;
    id.name        = "id";
    id.type        = ColumnType::int64;
    id.primary_key = true;
    table.columns.push_back(id);

    for (const char* column_name : columns) {
        SnapshotColumn column;
        column.name     = column_name;
        column.type     = ColumnType::int64;
        column.nullable = true;
        table.columns.push_back(column);
    }
    return table;
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: sch_scaffold_probe <output-directory>\n");
        return 2;
    }

    using namespace schemata;

    SchemaSnapshot snapshot;
    snapshot.dialect = Dialect::sqlite;
    snapshot.tables.push_back(macro_table("macro_names", names));
    snapshot.tables.push_back(macro_table("calling_words", lower_case_names));

    scaffold::Options options;
    options.name_space = "probe";
    options.context    = "Macros";

    try {
        const auto                  files = scaffold::emit(snapshot, options);
        const std::filesystem::path out(argv[1]);
        std::filesystem::create_directories(out);
        for (const auto& file : files) {
            std::ofstream stream(out / file.path, std::ios::binary | std::ios::trunc);
            if (!stream) {
                std::fprintf(stderr, "sch_scaffold_probe: could not write %s\n",
                             (out / file.path).string().c_str());
                return 1;
            }
            stream << file.content;
        }
    } catch (const std::exception& e) {
        std::fprintf(stderr, "sch_scaffold_probe: %s\n", e.what());
        return 1;
    }
    return 0;
}
