#include <schemata/scaffold/emit.h>
#include <schemata/core/identifier.h>
#include <schemata/core/error.h>
#include <schemata/sql/ddl.h>

#include <algorithm>
#include <format>
#include <map>
#include <set>
#include <string_view>

namespace schemata::scaffold {
namespace {

/// `text` on a single line, for a `//` comment.
///
/// A comment does not care about quotes, but it ends at the first
/// newline -- so a name carrying one would close the comment and leave
/// the rest of itself as code. Escaping is wrong here (a comment holding
/// the two characters backslash-n reads as noise); folding every control
/// byte to a space keeps the line intact and the name legible.
[[nodiscard]] std::string comment_text(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (const unsigned char c : text) {
        out += (c < 0x20 || c == 0x7F) ? ' ' : static_cast<char>(c);
    }
    return out;
}

/// `text` as the body of a C++ string literal.
///
/// Everything the emitter writes into generated source comes from a database
/// it did not write, and a name is only a name to the server -- it may hold a
/// quote, a backslash, a newline, anything. Verbatim, a quote ends the
/// literal and whatever follows is compiled as code; a backslash is quieter
/// and worse, turning a name into a different one that still compiles and
/// still maps a column, just not the column it came from.
///
/// Control bytes go out as three-digit octal rather than a hex escape, which
/// in C++ consumes as many hex digits as happen to follow it and would
/// swallow the next character of the name.
[[nodiscard]] std::string cpp_literal(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (const unsigned char c : text) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20 || c == 0x7F) {
                    // Exactly three digits, so the character after the escape
                    // cannot be absorbed into it.
                    out += std::format("\\{:03o}", c);
                } else {
                    // Anything else, every byte of a UTF-8 sequence included,
                    // is already what it should be.
                    out += static_cast<char>(c);
                }
        }
    }
    return out;
}


/// Every C++20 keyword, plus the alternative operator spellings.
///
/// A column called `class` or `operator` is perfectly legal in a database
/// and cannot be a member name, so the set has to be complete rather than
/// the handful one thinks of first.
const std::set<std::string_view>& keywords() {
    static const std::set<std::string_view> all{
        "alignas",   "alignof",  "and",      "and_eq",     "asm",        "auto",
        "bitand",    "bitor",    "bool",     "break",      "case",       "catch",
        "char",      "char8_t",  "char16_t", "char32_t",   "class",      "compl",
        "concept",   "const",    "consteval","constexpr",  "constinit",  "const_cast",
        "continue",  "co_await", "co_return","co_yield",   "decltype",   "default",
        "delete",    "do",       "double",   "dynamic_cast","else",      "enum",
        "explicit",  "export",   "extern",   "false",      "float",      "for",
        "friend",    "goto",     "if",       "inline",     "int",        "long",
        "mutable",   "namespace","new",      "noexcept",   "not",        "not_eq",
        "nullptr",   "operator", "or",       "or_eq",      "private",    "protected",
        "public",    "register", "reinterpret_cast",       "requires",   "return",
        "short",     "signed",   "sizeof",   "static",     "static_assert",
        "static_cast","struct",  "switch",   "template",   "this",       "thread_local",
        "throw",     "true",     "try",      "typedef",    "typeid",     "typename",
        "union",     "unsigned", "using",    "virtual",    "void",       "volatile",
        "wchar_t",   "while",    "xor",      "xor_eq",
    };
    return all;
}

/// Object-like macros a generated header is likely to be compiled next to.
///
/// A keyword is a fact about C++ and the set above is complete. This one
/// cannot be: a macro is whatever the consumer's own headers defined, and a
/// column named `NULL` is uncompilable in every translation unit that has
/// included anything at all. The list is therefore what is known to collide
/// in practice rather than a claim to be exhaustive.
///
/// What it does claim, it covers: every object-like macro of the standard
/// headers named below, because the generated header includes `<string>` and
/// `<cstdint>` and those bring the rest in behind them. It used to stop at
/// the handful one thinks of first -- `errno` and `EOF` but not `EDOM`,
/// `SEEK_SET` but not `INT_MAX` -- and a column named after any of the others
/// produced a header that compiled nowhere, with no consumer header involved.
/// `tests/scaffold_compile` compiles a scaffold of every name here beside
/// `<windows.h>`, so the next omission is a build break in this project
/// rather than in somebody else's.
///
/// Only *object-like* macros are here. A function-like one expands only when
/// the next token is `(`, so `std::string assert{};` is a perfectly good
/// member and suffixing it would be noise.
///
/// The same list on every platform, deliberately. `min`, `max`, `interface`
/// and `small` are only macros where `<windows.h>` reached the translation
/// unit first, and `unix` only where the compiler is in its non-strict mode
/// -- but a header whose member names depend on where it was generated is a
/// header that cannot be checked in, and the whole point of scaffolding is
/// to check the result in.
const std::set<std::string_view>& macros() {
    static const std::set<std::string_view> all{
        // <cstdio>, <cstdlib>, <cmath> and <ctime>.
        "BUFSIZ",          "CLOCKS_PER_SEC",  "EOF",             "EXIT_FAILURE",
        "EXIT_SUCCESS",    "FILENAME_MAX",    "FOPEN_MAX",       "HUGE_VAL",
        "HUGE_VALF",       "HUGE_VALL",       "INFINITY",        "L_tmpnam",
        "MB_CUR_MAX",      "NAN",             "NDEBUG",          "NULL",
        "RAND_MAX",        "SEEK_CUR",        "SEEK_END",        "SEEK_SET",
        "TMP_MAX",         "_IOFBF",          "_IOLBF",          "_IONBF",
        "stderr",          "stdin",           "stdout",

        // <climits>.
        "CHAR_BIT",        "CHAR_MAX",        "CHAR_MIN",        "INT_MAX",
        "INT_MIN",         "LLONG_MAX",       "LLONG_MIN",       "LONG_MAX",
        "LONG_MIN",        "MB_LEN_MAX",      "SCHAR_MAX",       "SCHAR_MIN",
        "SHRT_MAX",        "SHRT_MIN",        "UCHAR_MAX",       "UINT_MAX",
        "ULLONG_MAX",      "ULONG_MAX",       "USHRT_MAX",

        // <cstdint>, less the function-like INTn_C family.
        "INT8_MAX",        "INT8_MIN",        "INT16_MAX",       "INT16_MIN",
        "INT32_MAX",       "INT32_MIN",       "INT64_MAX",       "INT64_MIN",
        "INT_FAST8_MAX",   "INT_FAST8_MIN",   "INT_FAST16_MAX",  "INT_FAST16_MIN",
        "INT_FAST32_MAX",  "INT_FAST32_MIN",  "INT_FAST64_MAX",  "INT_FAST64_MIN",
        "INT_LEAST8_MAX",  "INT_LEAST8_MIN",  "INT_LEAST16_MAX", "INT_LEAST16_MIN",
        "INT_LEAST32_MAX", "INT_LEAST32_MIN", "INT_LEAST64_MAX", "INT_LEAST64_MIN",
        "INTMAX_MAX",      "INTMAX_MIN",      "INTPTR_MAX",      "INTPTR_MIN",
        "PTRDIFF_MAX",     "PTRDIFF_MIN",     "SIG_ATOMIC_MAX",  "SIG_ATOMIC_MIN",
        "SIZE_MAX",        "UINT8_MAX",       "UINT16_MAX",      "UINT32_MAX",
        "UINT64_MAX",      "UINT_FAST8_MAX",  "UINT_FAST16_MAX", "UINT_FAST32_MAX",
        "UINT_FAST64_MAX", "UINT_LEAST8_MAX", "UINT_LEAST16_MAX", "UINT_LEAST32_MAX",
        "UINT_LEAST64_MAX", "UINTMAX_MAX",    "UINTPTR_MAX",     "WCHAR_MAX",
        "WCHAR_MIN",       "WINT_MAX",        "WINT_MIN",

        // <cerrno>.
        "E2BIG",           "EACCES",          "EADDRINUSE",      "EADDRNOTAVAIL",
        "EAFNOSUPPORT",    "EAGAIN",          "EALREADY",        "EBADF",
        "EBADMSG",         "EBUSY",           "ECANCELED",       "ECHILD",
        "ECONNABORTED",    "ECONNREFUSED",    "ECONNRESET",      "EDEADLK",
        "EDESTADDRREQ",    "EDOM",            "EEXIST",          "EFAULT",
        "EFBIG",           "EHOSTUNREACH",    "EIDRM",           "EILSEQ",
        "EINPROGRESS",     "EINTR",           "EINVAL",          "EIO",
        "EISCONN",         "EISDIR",          "ELOOP",           "EMFILE",
        "EMLINK",          "EMSGSIZE",        "ENAMETOOLONG",    "ENETDOWN",
        "ENETRESET",       "ENETUNREACH",     "ENFILE",          "ENOBUFS",
        "ENODATA",         "ENODEV",          "ENOENT",          "ENOEXEC",
        "ENOLCK",          "ENOLINK",         "ENOMEM",          "ENOMSG",
        "ENOPROTOOPT",     "ENOSPC",          "ENOSR",           "ENOSTR",
        "ENOSYS",          "ENOTCONN",        "ENOTDIR",         "ENOTEMPTY",
        "ENOTRECOVERABLE", "ENOTSOCK",        "ENOTSUP",         "ENOTTY",
        "ENXIO",           "EOPNOTSUPP",      "EOVERFLOW",       "EOWNERDEAD",
        "EPERM",           "EPIPE",           "EPROTO",          "EPROTONOSUPPORT",
        "EPROTOTYPE",      "ERANGE",          "EROFS",           "ESPIPE",
        "ESRCH",           "ETIME",           "ETIMEDOUT",       "ETXTBSY",
        "EWOULDBLOCK",     "EXDEV",           "errno",

        // <windows.h>, which a great many Windows translation units include
        // before anything of their own -- and the floating-point error codes
        // MSVC's <math.h> defines outside strict mode. Both cases of the
        // calling-convention words, because <windef.h> defines both.
        "ABSOLUTE",        "APIENTRY",        "APIPRIVATE",      "CALLBACK",
        "CDECL",           "CONST",           "DELETE",          "DOMAIN",
        "ERROR",           "FALSE",           "FAR",             "IGNORE",
        "IN",              "INFINITE",        "MAX_PATH",        "NEAR",
        "NO_ERROR",        "OPAQUE",          "OPTIONAL",        "OUT",
        "OVERFLOW",        "PASCAL",          "PLOSS",           "RELATIVE",
        "SING",            "STRICT",          "TLOSS",           "TRANSPARENT",
        "TRUE",            "UNDERFLOW",       "VOID",            "WINAPI",
        "WINAPIV",         "cdecl",           "far",             "hyper",
        "interface",       "max",             "min",             "near",
        "pascal",          "small",

        // What CMake defines on every MSVC target, and what GCC and Clang
        // define unless asked for strict conformance -- which CMake does not
        // ask for by default.
        "WIN32",           "i386",            "linux",           "unix",
    };
    return all;
}

/// Whether a name cannot stand as an identifier where the generated code
/// puts it.
[[nodiscard]] bool is_reserved(const std::string& name) {
    return keywords().contains(name) || macros().contains(name);
}

/// One code point, and how many bytes it took.
///
/// Deliberately permissive, and deliberately not `scan_utf8` from
/// `core/identifier.cpp`. That one answers "is this a legal identifier",
/// where the only useful reply to a malformed byte is to refuse. This one
/// answers "what shall I call this in C++", where refusing is not on offer:
/// something has to come out, and it has to be the same something every time.
/// A byte that begins no valid sequence is read as the single code point of
/// that value, which keeps the mapping total and deterministic.
struct CodePoint {
    char32_t    value = 0;
    std::size_t bytes = 1;
};

[[nodiscard]] CodePoint read_code_point(std::string_view text, std::size_t at) {
    const auto byte = static_cast<unsigned char>(text[at]);
    if (byte < 0x80) {
        return {byte, 1};
    }

    std::size_t length = 0;
    char32_t    value  = 0;
    if ((byte & 0xE0) == 0xC0) {
        length = 2;
        value  = byte & 0x1FU;
    } else if ((byte & 0xF0) == 0xE0) {
        length = 3;
        value  = byte & 0x0FU;
    } else if ((byte & 0xF8) == 0xF0) {
        length = 4;
        value  = byte & 0x07U;
    } else {
        return {byte, 1};  // a continuation byte or 0xF8+, standing alone
    }

    if (at + length > text.size()) {
        return {byte, 1};
    }
    for (std::size_t i = 1; i < length; ++i) {
        const auto next = static_cast<unsigned char>(text[at + i]);
        if ((next & 0xC0) != 0x80) {
            return {byte, 1};
        }
        value = (value << 6) | (next & 0x3FU);
    }
    return {value, length};
}

/// A code point C++ has no letter for, written so that two different ones are
/// never the same text.
///
/// Every non-ASCII byte used to become a single `_`, which threw away
/// everything that told two names apart: the six bytes of a two-character CJK
/// name became `______`, and so did the next one. The collision guard then
/// refused the schema -- correctly, on the evidence it had -- so a Japanese,
/// Chinese, Korean, Russian, Greek, Hebrew, Arabic or Thai schema with two
/// same-length non-ASCII columns in one table could not be scaffolded at all.
/// The guard's message blamed the schema for a property of the mangling.
///
/// Six hex digits always, so the escape is self-delimiting and needs no
/// separator. That is not cosmetic: any separator would be an underscore, and
/// an escape beside a real underscore in the name would produce `__`, which
/// is reserved to the implementation everywhere in C++.
[[nodiscard]] std::string escape_code_point(char32_t value, char prefix) {
    static constexpr char digits[] = "0123456789ABCDEF";

    std::string out(1, prefix);
    for (int shift = 20; shift >= 0; shift -= 4) {
        out += digits[(static_cast<std::uint32_t>(value) >> shift) & 0xFU];
    }
    return out;
}

[[nodiscard]] bool is_identifier_char(char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
           c == '_';
}

[[nodiscard]] char lower(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

[[nodiscard]] char upper(char c) noexcept {
    return (c >= 'a' && c <= 'z') ? static_cast<char>(c - 'a' + 'A') : c;
}

[[nodiscard]] bool ends_with(std::string_view text, std::string_view suffix) {
    return text.size() > suffix.size() && text.ends_with(suffix);
}

/// A rough English singular. Documented as rough in the header.
[[nodiscard]] std::string singular(std::string_view name) {
    if (ends_with(name, "ies")) {
        return std::string(name.substr(0, name.size() - 3)) + "y";
    }
    for (const auto suffix : {"sses", "shes", "ches", "xes", "zes"}) {
        if (ends_with(name, suffix)) {
            return std::string(name.substr(0, name.size() - 2));
        }
    }
    // "status" and "address" are not plurals; "ss" never pluralises to "s".
    if (ends_with(name, "ss") || ends_with(name, "us")) {
        return std::string(name);
    }
    if (ends_with(name, "s")) {
        return std::string(name.substr(0, name.size() - 1));
    }
    return std::string(name);
}

/// `blog_posts` -> `BlogPosts`. Separators are dropped.
///
/// A code point with no ASCII letter is spelled out rather than dropped. It
/// used to be skipped along with the separators, so a table named entirely in
/// one script produced the empty string and fell back to `Entity` -- and the
/// next such table produced `Entity` too, so both wanted the same file and
/// the scaffold refused the schema.
[[nodiscard]] std::string pascal_case(std::string_view name) {
    std::string out;
    bool        capitalise = true;
    for (std::size_t at = 0; at < name.size();) {
        const auto point = read_code_point(name, at);
        at += point.bytes;

        if (point.value >= 0x80) {
            out += escape_code_point(point.value, 'U');
            capitalise = true;  // whatever follows starts a new word
            continue;
        }

        const char c = static_cast<char>(point.value);
        if (!is_identifier_char(c) || c == '_') {
            capitalise = true;
            continue;
        }
        out += capitalise ? upper(c) : lower(c);
        capitalise = false;
    }
    return out;
}

/// `name` with its ASCII letters folded to lower case. Defined below, beside
/// the file-name guard it was written for.
[[nodiscard]] std::string folded(std::string_view name);

/// What the scaffold will write for one snapshot.
///
/// The snapshot says what the database holds; this says what the generated
/// code says about it, which is not the same thing. A SQLite column is mapped
/// by what it was declared as rather than by its affinity, and a mapping that
/// would otherwise look like a mistake carries a comment saying why it is not
/// one.
struct Plan {
    /// The tables to generate, each column typed as it will be mapped.
    SchemaSnapshot snapshot;

    /// Comment lines above each member, by table and then by column.
    std::vector<std::vector<std::vector<std::string>>> member_notes;
};

[[nodiscard]] Plan plan_scaffold(const SchemaSnapshot& source) {
    Plan plan;
    plan.snapshot = source;
    plan.member_notes.resize(plan.snapshot.tables.size());

    const auto dialect = source.dialect;
    for (std::size_t t = 0; t < plan.snapshot.tables.size(); ++t) {
        auto& table = plan.snapshot.tables[t];
        auto& notes = plan.member_notes[t];
        notes.resize(table.columns.size());

        for (std::size_t c = 0; c < table.columns.size(); ++c) {
            auto&      column = table.columns[c];
            const auto name   = comment_text(column.name);

            // The affinity decides how SQLite stores a value, not what the
            // application meant. Mapped by it, DATETIME, DATE and BOOLEAN all
            // became doubles, and '2019-03-18 14:45:10' read back as 2019.
            const auto type = declared_column_type(column, dialect);
            if (type != column.type) {
                const bool untyped = column.type == ColumnType::blob;
                column.type        = type;
                if (type != ColumnType::decimal) {
                    // What the reader took for DECIMAL's digits. SQLite
                    // compares none of it for any other type, and a scale
                    // on a timestamp is a model validate() refuses.
                    column.precision.reset();
                    column.scale.reset();
                }

                // Text is the only type that holds everything such a column
                // can, and even so it is not what the column holds: a stored
                // integer reads as its digits and goes back as text.
                if (untyped || folded(column.declared_type) == "any") {
                    notes[c].push_back(std::format(
                        "'{}' {}, so SQLite stores whatever is written to it as it was", name,
                        untyped ? "has no declared type" : "is declared ANY"));
                    notes[c].push_back("written. Mapped as text: a stored number reads back as "
                                       "its digits, and is written back as text.");
                }
            }

            if (is_mysql_family(dialect) && column.type == ColumnType::boolean &&
                folded(column.declared_type).starts_with("tinyint(1)")) {
                notes[c].push_back(std::format(
                    "'{}' is TINYINT(1), which holds any number from -128 to 127. Read into", name));
                notes[c].push_back(
                    "a bool, a row holding anything but 0 or 1 is refused rather than read as true.");
            }
        }
    }
    return plan;
}

/// The struct's members, each value-initialised.
///
/// The braces are not decoration. `std::int64_t id;` leaves the field
/// indeterminate, and so does `schemata::timestamp t;` -- chrono's duration
/// has a defaulted default constructor, so its representation is
/// uninitialised too. An entity is a plain struct a caller declares on the
/// stack, so reading one before assigning it has to be safe.
void append_members(std::string& out, const SnapshotTable& table,
                    const std::vector<std::vector<std::string>>& notes) {
    for (std::size_t i = 0; i < table.columns.size(); ++i) {
        const auto& column = table.columns[i];
        for (const auto& line : notes[i]) {
            out += std::format("    // {}\n", line);
        }
        out += std::format("    {} {}{{}};\n", cpp_type(column), identifier(column.name));
    }
}

/// True when a single-column unique index covers this column.
///
/// Uniqueness is not a column property in a live schema: both engines report
/// it as an index, which is also how the DDL emitter writes it. Reading it
/// back the same way is what keeps a scaffolded model from drifting against
/// the database it was scaffolded from.
/// Whether a single-column unique index on `column` is one `.unique()` would
/// reproduce exactly -- name included.
///
/// `.unique()` renders as an index named by convention, so saying it about an
/// index the database named something else loses the name and asks for a
/// different index. Diffed back against the very schema it was read from,
/// that is a create and a drop, both destructive, so ensure_schema refuses
/// the lot and verify_schema never goes clean. Real schemas name their unique
/// constraints; this was found against two.
[[nodiscard]] bool column_is_unique(const SnapshotTable& table, std::string_view column) {
    for (const auto& index : table.indexes) {
        if (index.unique && !index.primary && index.columns.size() == 1 &&
            index.columns.front() == column) {
            return index.name == implicit_unique_index_name(table.name, column);
        }
    }
    return false;
}

/// The collation worth writing down for a column, or empty.
///
/// A column that merely inherits its table's default is not making a claim,
/// and reproducing it explicitly would turn a handful of deliberate columns
/// into hundreds of lines -- each one then demanding a per-dialect mapping
/// nobody asked for. A column that deviates from its table's default is the
/// opposite: someone chose that, on purpose, and it is exactly the value a
/// later ALTER would destroy without saying so.
///
/// On SQLite there is no table default, so any collation at all is a
/// deviation.
[[nodiscard]] std::string deliberate_collation(const SnapshotTable&  table,
                                               const SnapshotColumn& column) {
    if (column.collation.empty() || column.collation == table.collation) {
        return {};
    }
    // SQLite accepts `n INT COLLATE NOCASE` and stores it, so a foreign schema
    // can hand back a collation on a column that is not text. Scaffolding it
    // would emit a model that Schemata's own `validate()` immediately refuses,
    // which is a worse outcome than losing a clause that does nothing.
    if (column.type != ColumnType::text) {
        return {};
    }
    return column.collation;
}

/// The chained calls that describe one column.
[[nodiscard]] std::string column_options(const SnapshotTable&  table,
                                         const SnapshotColumn& column) {
    std::string out;
    if (column.identity) {
        out += ".identity()";
    }

    // Before max_length, because one_of() decides the type and the length
    // follows from the values rather than from anything declared.
    if (!column.allowed.empty()) {
        std::string values;
        for (const auto& value : column.allowed) {
            if (!values.empty()) {
                values += ", ";
            }
            values += std::format("\"{}\"", cpp_literal(value));
        }
        out += std::format(".one_of({{{}}})", values);
    } else if (column.max_length) {
        out += std::format(".max_length({})", *column.max_length);
        if (column.fixed_length) {
            out += ".fixed_length()";
        }
    }

    if (column.type == ColumnType::decimal) {
        // Both parts, always. A bare DECIMAL means (10,0), so emitting only
        // one of them would scaffold a different column from the one read.
        out += std::format(".decimal({}, {})",
                           column.precision.value_or(default_decimal_precision),
                           column.scale.value_or(0));
    } else if (column.type == ColumnType::timestamp && column.precision &&
               *column.precision != default_timestamp_precision) {
        out += std::format(".precision({})", *column.precision);
    }

    if (column.on_update_now) {
        out += ".on_update_now()";
    }

    // Aliased by the engine's own name for it, because that is the only name
    // the database can offer. Rename it to something that means what it is
    // for -- "binary", "ci" -- and the mappings below follow.
    if (const auto collation = deliberate_collation(table, column); !collation.empty()) {
        out += std::format(".collation(\"{}\")", cpp_literal(collation));
    }

    if (column_is_unique(table, column.name)) {
        out += ".unique()";
    }
    if (column.default_sql) {
        // A default is schema rather than a value, so it goes out as it
        // came in -- escaped only so the literal survives it, which for a
        // long time was the one place in this file that did.
        out += std::format(".default_sql(\"{}\")", cpp_literal(*column.default_sql));
    }
    return out;
}

[[nodiscard]] std::string action_name(ReferentialAction action) {
    switch (action) {
        case ReferentialAction::cascade:     return "cascade";
        case ReferentialAction::set_null:    return "set_null";
        case ReferentialAction::set_default: return "set_default";
        case ReferentialAction::restrict_:   return "restrict_";
        case ReferentialAction::no_action:   break;
    }
    return "no_action";
}

/// True when this table exists only to join two others.
///
/// The signal is a primary key made of exactly two columns, each of which is
/// a single-column foreign key. That is the shape of a join table and
/// nothing else, so it is worth calling out even though the model layer has
/// no many-to-many declaration to emit for it yet.
[[nodiscard]] bool looks_like_a_join_table(const SnapshotTable& table) {
    std::vector<std::string> key;
    for (const auto& column : table.columns) {
        if (column.primary_key) {
            key.push_back(column.name);
        }
    }
    if (key.size() != 2) {
        return false;
    }
    int covered = 0;
    for (const auto& name : key) {
        for (const auto& fk : table.foreign_keys) {
            if (fk.columns.size() == 1 && fk.columns.front() == name) {
                ++covered;
                break;
            }
        }
    }
    return covered == 2;
}

/// Refuse a snapshot that cannot be generated into distinct C++.
///
/// Three ways two things become one. Column names differing only in
/// characters an identifier cannot hold collapse to the same member, so
/// `a.b`, `a b` and `a-b` all become `a_b` and the struct does not compile.
/// Tables that singularise alike produce two files with the same path, so
/// writing them loses one and the context header includes, declares and
/// registers the survivor twice -- and since a repeated `add<T>()` is a
/// documented no-op, one table ends up silently unmapped even after the
/// build is fixed by hand. The context's own name can collide with an entity
/// the same way.
///
/// "The same path" is the filesystem's judgement, not the string's.
/// `OrderItem.h` and `Orderitem.h` are two names and one file on Windows and
/// on macOS, which is where this runs, so paths are compared with their case
/// folded. Two distinct C++ identifiers are no defence when the second file
/// overwrites the first.
///
/// Refusing beats disambiguating. A generated `a_b_2` would compile and map
/// the wrong column just as quietly as the collision did; a caller who is
/// told which two names collided can rename one, and only they know which.
/// Everything `Model::validate()` would say about a name, said here instead.
///
/// The scaffolder's whole job is to turn a database into a model, and it was
/// reporting success on databases whose model the rest of the library
/// refuses. The failure landed at run time in the consumer's program, a
/// compile and a link away from the thing that caused it, with nothing
/// pointing back at the schema.
///
/// Every one of these is a legal database object. That is the point: the
/// engines permit more than Schemata can model portably, and the honest place
/// to say so is when reading, not when running.
void check_name(std::vector<std::string>& problems, std::string_view what,
                std::string_view name, Dialect dialect) {
    if (const auto problem = identifier_problem(name, dialect)) {
        problems.push_back(std::format("{} '{}': {}", what, name, *problem));
    }
}

/// `name` with its ASCII letters folded to lower case, for comparing the
/// file names the scaffold writes as a case-insensitive filesystem would.
///
/// ASCII alone is enough, and not an approximation: every generated file is
/// named after an entity or the context, `entity_name` spells any code point
/// above U+007F out in hex digits, and a context name that is not a plain
/// ASCII identifier is refused before it is used.
[[nodiscard]] std::string folded(std::string_view name) {
    std::string out;
    out.reserve(name.size());
    for (const char c : name) {
        out += lower(c);
    }
    return out;
}

/// Whether `text` is a plain C++ identifier that is free to use as one.
[[nodiscard]] bool is_usable_identifier(std::string_view text) {
    if (text.empty()) {
        return false;
    }
    if (text.front() >= '0' && text.front() <= '9') {
        return false;
    }
    for (const char c : text) {
        if (!is_identifier_char(c)) {
            return false;
        }
    }
    return !is_reserved(std::string(text));
}

/// Check the two names that did not come from the database.
///
/// Every name read from a schema is escaped on the way into the generated
/// source. `context` and `name_space` are not read from a schema -- they come
/// from the caller, which for the CLI means an argument, which for a pipeline
/// means whatever is in a CI variable. They were written through verbatim.
///
/// That is worse than mangling. `--namespace "x{}int*pwned=nullptr;namespace_y"`
/// produced a header that closed the namespace, declared a global and opened
/// another one, and the tool reported success. It is the operator's own
/// argument, so it is a footgun rather than a privilege boundary -- right up
/// to the moment the argument comes from somewhere the operator did not type.
///
/// Refused rather than rewritten, because both names are load-bearing: the
/// context name is also the file name and the model factory's name, and a
/// caller who asked for one thing and silently got another cannot include the
/// result.
///
/// Being an identifier is not quite enough for a namespace segment. The
/// generated struct headers name `std::int64_t` and `schemata::Blob` from
/// inside the namespace they open, so a segment called `std` or `schemata`
/// captures those lookups -- `app::std` made `std::int64_t` mean
/// `app::std::int64_t`, and a bare `schemata` redeclared the library's own
/// `Entity` -- and nothing generated compiled. Those two names are refused;
/// qualifying every reference from the root instead would make each generated
/// line longer to guard against a namespace nobody should want.
void guard_option_names(const Options& options, std::vector<std::string>& problems) {
    if (!is_usable_identifier(options.context)) {
        problems.push_back(std::format(
            "the context name '{}' is not a C++ identifier; it names the generated "
            "context file, its type and its model factory, so it must be a plain "
            "identifier that is not a keyword or a common macro",
            options.context));
    }

    // Empty is global scope, which is a real choice and stays available.
    if (options.name_space.empty()) {
        return;
    }

    // `a::b` is legitimate and already worked, so the rule is a list of
    // identifiers rather than a single one. A leading or trailing `::` would
    // produce `namespace ::a {`, which is not a namespace definition at all.
    std::size_t      at    = 0;
    bool             valid = true;
    std::string_view captures;  // the first segment named std or schemata
    while (at <= options.name_space.size()) {
        const auto end = options.name_space.find("::", at);
        const auto part =
            std::string_view(options.name_space)
                .substr(at, end == std::string::npos ? std::string::npos : end - at);
        if (!is_usable_identifier(part)) {
            valid = false;
            break;
        }
        if (captures.empty() && (part == "std" || part == "schemata")) {
            captures = part;
        }
        if (end == std::string::npos) {
            break;
        }
        at = end + 2;
    }

    if (!valid) {
        problems.push_back(std::format(
            "the namespace '{}' is not a namespace name; it must be one identifier, or "
            "several joined by '::', each a plain identifier that is not a keyword or a "
            "common macro. Leave it empty to generate at global scope",
            options.name_space));
    } else if (!captures.empty()) {
        problems.push_back(std::format(
            "the namespace '{}' has a segment named '{}'. The generated headers name std:: "
            "and schemata:: from inside the namespace they open, so a namespace of that "
            "name would capture those names and nothing generated would compile. Choose "
            "another name",
            options.name_space, captures));
    }
}

void guard_generatable(const SchemaSnapshot& snapshot, const Options& options) {
    std::vector<std::string> problems;
    const auto               dialect = snapshot.dialect;

    guard_option_names(options, problems);

    // Folded entity name -> the first table to generate it, and its spelling.
    std::map<std::string, std::pair<std::string, std::string>> entities;
    const auto context_file = folded(options.context);
    for (const auto& table : snapshot.tables) {
        check_name(problems, "table", table.name, dialect);
        for (const auto& column : table.columns) {
            check_name(problems,
                       std::format("column '{}' of table", column.name).c_str(),
                       column.name, dialect);
        }
        for (const auto& index : table.indexes) {
            check_name(problems, "index", index.name, dialect);
        }
        for (const auto& fk : table.foreign_keys) {
            if (!fk.name.empty()) {
                check_name(problems, "foreign key", fk.name, dialect);
            }
        }

        // A collation is read from the database and written into the
        // generated source twice -- the entity's `.collation()` and the
        // factory's `m.collation()` -- and `Collations::add` holds it to a
        // rule of its own. It was the one such string nothing here checked, so
        // `my-coll` scaffolded into a factory that throws the first time it is
        // called. Only the collations that will actually be emitted: one on a
        // column that is not text, or equal to its table's default, is
        // dropped rather than written, and is not this scaffold's business.
        //
        // The bare-word rule is also what closes the literal: nothing that
        // passes it can carry a quote, a backslash or a newline.
        for (const auto& column : table.columns) {
            const auto collation = deliberate_collation(table, column);
            if (collation.empty()) {
                continue;
            }
            if (const auto problem = collation_problem(collation)) {
                problems.push_back(std::format("collation of column '{}.{}': {}", table.name,
                                               column.name, *problem));
            }
        }

        // An enumeration's values are part of its type, so they reach the DDL
        // as syntax and the same rules apply to them as to a name.
        for (const auto& column : table.columns) {
            for (const auto& value : column.allowed) {
                if (value.find('\'') != std::string::npos ||
                    value.find('\\') != std::string::npos) {
                    problems.push_back(std::format(
                        "column '{}.{}' allows the value '{}', which holds a quote or a "
                        "backslash; the engines escape those differently, so the column "
                        "would accept different values on each",
                        table.name, column.name, value));
                }
                if (is_mysql_family(dialect) &&
                    std::any_of(value.begin(), value.end(),
                                [](unsigned char c) { return c >= 0xF0; })) {
                    problems.push_back(std::format(
                        "column '{}.{}' allows the value '{}', which holds a character "
                        "outside the Basic Multilingual Plane; these servers describe an "
                        "enumeration in utf8mb3 and read it back as a question mark",
                        table.name, column.name, value));
                }
            }
        }

        const auto name = entity_name(table.name);
        const auto file = folded(name);

        const auto [seen, fresh] = entities.emplace(file, std::pair{table.name, name});
        if (!fresh) {
            const auto& [first_table, first_name] = seen->second;
            if (first_name == name) {
                problems.push_back(std::format(
                    "tables '{}' and '{}' both generate the entity '{}', so both would be "
                    "written to '{}.h' and only one would survive",
                    first_table, table.name, name, name));
            } else {
                problems.push_back(std::format(
                    "tables '{}' and '{}' generate the entities '{}' and '{}', which differ "
                    "only in case; '{}.h' and '{}.h' are one file on a case-insensitive "
                    "filesystem -- Windows and macOS by default -- so only one would survive",
                    first_table, table.name, first_name, name, first_name, name));
            }
        }
        if (name == options.context) {
            problems.push_back(std::format(
                "table '{}' generates the entity '{}', which is also the context name; "
                "pass --context to name the context something else",
                table.name, name));
        } else if (file == context_file) {
            problems.push_back(std::format(
                "table '{}' generates the entity '{}' and the context is named '{}'; the two "
                "differ only in case, so '{}.h' and '{}.h' are one file on a "
                "case-insensitive filesystem. Pass --context to name the context something "
                "else",
                table.name, name, options.context, name, options.context));
        }

        std::map<std::string, std::string> members;  // member -> first column
        for (const auto& column : table.columns) {
            const auto member = identifier(column.name);

            const auto [first, unique] = members.emplace(member, column.name);
            if (!unique) {
                problems.push_back(std::format(
                    "columns '{}' and '{}' of table '{}' both generate the member '{}'",
                    first->second, column.name, table.name, member));
            }
        }
    }

    if (problems.empty()) {
        return;
    }

    std::string detail = std::format(
        "schemata: this schema cannot be scaffolded into a model Schemata can use; {} "
        "problem(s):\n",
        problems.size());
    for (const auto& problem : problems) {
        detail += std::format("  - {}\n", problem);
    }
    throw schema_error(detail);
}

} // namespace

std::string identifier(std::string_view name) {
    std::string out;
    for (std::size_t at = 0; at < name.size();) {
        const auto point = read_code_point(name, at);
        at += point.bytes;

        // ASCII punctuation keeps the underscore it has always had: a column
        // named `user-name` should read as `user_name`, and spelling the
        // hyphen out would make every ordinary name worse to fix a problem
        // ASCII never had. Two names that differ only there still collide,
        // and the collision guard still says so.
        if (point.value < 0x80) {
            const char c = static_cast<char>(point.value);
            out += is_identifier_char(c) ? c : '_';
        } else {
            out += escape_code_point(point.value, 'u');
        }
    }
    if (out.empty()) {
        return "field_";
    }
    if (out.front() >= '0' && out.front() <= '9') {
        out.insert(out.begin(), '_');
    }
    if (is_reserved(out)) {
        out += '_';
    }
    return out;
}

std::string entity_name(std::string_view table) {
    auto name = pascal_case(singular(table));
    if (name.empty()) {
        return "Entity";
    }
    if (name.front() >= '0' && name.front() <= '9') {
        name.insert(name.begin(), '_');
    }
    if (is_reserved(name)) {
        name += '_';
    }
    return name;
}

std::string cpp_type(const SnapshotColumn& column) {
    std::string base;
    switch (column.type) {
        case ColumnType::boolean:   base = "bool"; break;
        case ColumnType::int8:      base = "std::int8_t"; break;
        case ColumnType::int16:     base = "std::int16_t"; break;
        case ColumnType::int32:     base = "std::int32_t"; break;
        case ColumnType::int64:     base = "std::int64_t"; break;
        case ColumnType::uint8:     base = "std::uint8_t"; break;
        case ColumnType::uint16:    base = "std::uint16_t"; break;
        case ColumnType::uint32:    base = "std::uint32_t"; break;
        case ColumnType::uint64:    base = "std::uint64_t"; break;
        case ColumnType::real32:    base = "float"; break;
        case ColumnType::real:      base = "double"; break;
        case ColumnType::decimal:
            // A double, because C++ has no decimal type and the column
            // builder carries the precision separately. `validate()` refuses
            // a precision a double cannot round-trip, so this is exact for
            // every DECIMAL it will accept.
            base = "double";
            break;
        case ColumnType::text:      base = "std::string"; break;
        case ColumnType::blob:      base = "schemata::Blob"; break;
        case ColumnType::timestamp: base = "schemata::timestamp"; break;
        case ColumnType::date:      base = "schemata::date"; break;
    }
    return column.nullable ? std::format("std::optional<{}>", base) : base;
}

std::vector<GeneratedFile> emit(const SchemaSnapshot& source, const Options& options) {
    const auto  plan     = plan_scaffold(source);
    const auto& snapshot = plan.snapshot;

    // Before anything is generated, so a caller is told what collides rather
    // than handed source that does not compile -- or worse, source that does.
    guard_generatable(snapshot, options);

    std::vector<GeneratedFile> files;

    const std::string ns    = options.name_space;
    const std::string open  = ns.empty() ? "" : std::format("namespace {} {{\n\n", ns);
    const std::string close = ns.empty() ? "" : std::format("\n}} // namespace {}\n", ns);

    /// `ns::Name`, or just `Name` at global scope.
    const auto qualified = [&ns](std::string_view name) {
        return ns.empty() ? std::string(name) : std::format("{}::{}", ns, name);
    };

    // -- one header per entity --------------------------------------------

    for (std::size_t t = 0; t < snapshot.tables.size(); ++t) {
        const auto& table = snapshot.tables[t];
        const auto  name  = entity_name(table.name);

        std::string out;
        out += std::format("// Generated by schemata scaffold from table '{}'.\n",
                           comment_text(table.name));
        out += "// Re-running the scaffold overwrites this file.\n\n";
        out += "#pragma once\n\n";
        out += "#include <cstdint>\n#include <optional>\n#include <string>\n"
               "#include <vector>\n\n";
        out += "#include <schemata/core/types.h>\n\n";
        out += open;

        if (looks_like_a_join_table(table)) {
            out += "/// A join table: its primary key is exactly two foreign keys.\n"
                   "/// Schemata has no many-to-many declaration yet, so this is mapped\n"
                   "/// as an ordinary entity with two relationships.\n";
        }

        out += std::format("struct {} {{\n", name);
        append_members(out, table, plan.member_notes[t]);

        if (options.custom_hooks) {
            out += std::format("\n    // Hand-written members go in this file; the\n"
                               "    // scaffold never touches it.\n"
                               "#include \"{}.custom.inl\"\n",
                               name);
        }
        out += "};\n";
        out += close;

        files.push_back({std::format("{}.h", name), std::move(out)});
    }

    // -- the context header -----------------------------------------------

    std::string ctx;
    ctx += "// Generated by schemata scaffold.\n";
    ctx += "//\n";
    ctx += "// Every describe() lives here rather than beside its struct, because\n";
    ctx += "// belongs_to<Parent> needs Parent to be a complete type and two entities\n";
    ctx += "// that reference each other cannot both include the other.\n";
    ctx += "//\n";
    ctx += "// Re-running the scaffold overwrites this file.\n\n";
    ctx += "#pragma once\n\n";
    ctx += "#include <schemata/model/entity.h>\n#include <schemata/model/model.h>\n\n";

    for (const auto& table : snapshot.tables) {
        ctx += std::format("#include \"{}.h\"\n", entity_name(table.name));
    }
    ctx += "\n";

    for (const auto& table : snapshot.tables) {
        const auto name = entity_name(table.name);
        const auto full = qualified(name);

        ctx += "template <>\n";
        ctx += std::format("struct schemata::Entity<{}> {{\n", full);
        ctx += std::format("    static void describe(schemata::EntityBuilder<{}>& e) {{\n",
                           full);
        ctx += std::format("        e.table(\"{}\");\n", cpp_literal(table.name));

        for (const auto& column : table.columns) {
            const auto member  = identifier(column.name);
            const auto call    = column.primary_key ? "key" : "prop";
            const auto options_text = column_options(table, column);

            // The macro form requires the member name to match the column
            // name exactly. When sanitising changed it, the explicit call is
            // the only correct spelling.
            if (member == column.name) {
                ctx += std::format("        SCH_{}(e, {}){};\n",
                                   column.primary_key ? "KEY" : "PROP", member,
                                   options_text);
            } else {
                ctx += std::format("        e.{}(\"{}\", &{}::{}){};\n", call,
                                   cpp_literal(column.name), full, member, options_text);
            }
        }

        // Explicit indexes, skipping the ones that back a constraint and the
        // ones unique() already implies.
        for (const auto& index : table.indexes) {
            if (index.primary || index.constraint_backed) {
                continue;
            }
            if (index.unique && index.columns.size() == 1 &&
                index.name == implicit_unique_index_name(table.name, index.columns.front())) {
                continue;  // exactly what .unique() on the column renders
            }
            ctx += "        e.index({";
            for (std::size_t i = 0; i < index.columns.size(); ++i) {
                ctx += i == 0 ? "\"" : ", \"";
                ctx += cpp_literal(index.columns[i]);
                ctx += "\"";
            }
            ctx += std::format("}}, {}, \"{}\");\n", index.unique ? "true" : "false",
                               cpp_literal(index.name));
        }

        for (const auto& fk : table.foreign_keys) {
            if (fk.columns.size() != 1) {
                ctx += std::format(
                    "        // Composite foreign key '{}' is not expressible yet; "
                    "declare it by hand.\n",
                    comment_text(fk.name));
                continue;
            }
            const auto parent = qualified(entity_name(fk.referenced_table));
            ctx += std::format("        e.belongs_to<{}>(&{}::{})\n", parent, full,
                               identifier(fk.columns.front()));
            ctx += std::format("            .on_delete(schemata::ReferentialAction::{})\n",
                               action_name(fk.on_delete));
            ctx += std::format("            .on_update(schemata::ReferentialAction::{})\n",
                               action_name(fk.on_update));
            ctx += std::format("            .constraint_name(\"{}\");\n",
                               cpp_literal(fk.name));
        }

        ctx += "    }\n};\n\n";
    }

    ctx += std::format("/// Every scaffolded entity, registered.\n"
                       "inline schemata::Model make_{}_model() {{\n"
                       "    schemata::Model m;\n",
                       [&] {
                           std::string lowered;
                           for (const char c : options.context) {
                               lowered += lower(c);
                           }
                           return lowered;
                       }());
    for (const auto& table : snapshot.tables) {
        ctx += std::format("    m.add<{}>();\n", qualified(entity_name(table.name)));
    }

    // -- the collations this schema actually uses ---------------------------
    //
    // One line per collation, for the engine it was read from, and a
    // commented one for each of the other two. That gap is the point: what a
    // collation means on another engine depends on what is in the column, so
    // it is a claim only the person who owns the data can make. `validate()`
    // names each missing mapping rather than falling back to a default.
    std::vector<std::string> collations;
    for (const auto& table : snapshot.tables) {
        for (const auto& column : table.columns) {
            const auto collation = deliberate_collation(table, column);
            if (collation.empty() ||
                std::find(collations.begin(), collations.end(), collation) !=
                    collations.end()) {
                continue;
            }
            collations.push_back(collation);
        }
    }

    if (!collations.empty()) {
        ctx += std::format(
            "\n    // Collations, read from {0}. Each of these columns asked for\n"
            "    // something other than its table's default, which means somebody\n"
            "    // chose it on purpose.\n"
            "    //\n"
            "    // The other dialects are deliberately left commented out. Whether\n"
            "    // one engine's collation matches another's depends on what is in\n"
            "    // the column -- SQLite's NOCASE folds the 26 ASCII letters and\n"
            "    // nothing else, so it behaves like an accent-insensitive collation\n"
            "    // for ASCII names and does not for anything else. Schemata will not\n"
            "    // guess; validate() names every mapping still missing when you go\n"
            "    // to use another engine.\n",
            to_string(snapshot.dialect));

        // Escaped like every other string that came from the database, though
        // guard_generatable has already refused any collation that would need
        // it. That guard is a rule about collations; this is a rule about
        // literals, and it should not take the other to keep the source whole.
        for (const auto& collation : collations) {
            ctx += std::format("    m.collation(\"{0}\", schemata::Dialect::{1}, \"{0}\");\n",
                               cpp_literal(collation), to_string(snapshot.dialect));
        }
        for (const Dialect other : {Dialect::sqlite, Dialect::mysql, Dialect::mariadb}) {
            if (other == snapshot.dialect) {
                continue;
            }
            for (const auto& collation : collations) {
                ctx += std::format(
                    "    // m.collation(\"{0}\", schemata::Dialect::{1}, \"?\");\n",
                    cpp_literal(collation), to_string(other));
            }
        }
    }

    ctx += "    return m;\n}\n";

    files.push_back({std::format("{}.h", options.context), std::move(ctx)});
    return files;
}

} // namespace schemata::scaffold
