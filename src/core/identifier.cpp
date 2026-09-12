#include <schemata/core/identifier.h>

#include <format>
#include <stdexcept>

namespace schemata {
namespace {

[[nodiscard]] bool is_control(char c) noexcept {
    const auto u = static_cast<unsigned char>(c);
    return u < 0x20 || u == 0x7F;
}

} // namespace

std::string quote_identifier(std::string_view name, Dialect d) {
    if (name.empty()) {
        throw std::invalid_argument("schemata: empty SQL identifier");
    }
    if (name.find('\0') != std::string_view::npos) {
        throw std::invalid_argument(
            std::format("schemata: SQL identifier contains a NUL byte: '{}'", name));
    }

    const char delim = identifier_delimiter(d);

    std::string out;
    // One delimiter each end, plus room for a few doubled delimiters before
    // the string has to grow again.
    out.reserve(name.size() + 4);

    out.push_back(delim);
    for (const char c : name) {
        // Doubling the delimiter is the complete escape in both families.
        if (c == delim) {
            out.push_back(delim);
        }
        out.push_back(c);
    }
    out.push_back(delim);

    return out;
}

std::optional<std::string> identifier_problem(std::string_view name, Dialect d) {
    if (name.empty()) {
        return "identifier is empty";
    }

    // Counted the way the servers count. MySQL and MariaDB cap an identifier
    // at 64 *characters*, so measuring bytes refused names both engines
    // accept -- a 64-character name of two-byte characters is 128 bytes and
    // perfectly legal, and scaffolding a database containing one produced a
    // model that ensure_schema then would not apply.
    //
    // Continuation bytes are the ones that do not start a character, so
    // skipping them counts characters without decoding anything. Invalid
    // UTF-8 cannot make this over-count: a stray continuation byte is skipped
    // and a truncated sequence still starts exactly one character.
    const auto limit      = max_identifier_length(d);
    std::size_t characters = 0;
    for (const unsigned char c : name) {
        characters += (c & 0xC0) != 0x80 ? 1 : 0;
    }
    if (characters > limit) {
        return std::format("identifier is {} characters, limit is {}", characters, limit);
    }

    if (name.find('\0') != std::string_view::npos) {
        return "identifier contains a NUL byte";
    }

    // A character outside the Basic Multilingual Plane -- an emoji, most
    // often -- can be stored in a utf8mb4 column perfectly well, but these
    // servers describe their own schema in utf8mb3: information_schema and
    // SHOW CREATE TABLE both render it as a question mark. So the name can be
    // created and then never read back, and the differ compares what the
    // model says against a '?' forever, proposing a change that cannot settle
    // it. MariaDB refuses such an identifier outright anyway (error 1300).
    //
    // Refusing here turns a permanently red deploy gate into one message. It
    // is only the *metadata* that cannot carry these: stored values are
    // untouched by this, and round-trip byte for byte.
    if (is_mysql_family(d)) {
        for (const unsigned char c : name) {
            if (c >= 0xF0) {
                return "identifier contains a character outside the Basic Multilingual "
                       "Plane, which MySQL and MariaDB cannot describe in their own "
                       "schema metadata even though they can store it in a column";
            }
        }
    }

    for (const char c : name) {
        if (is_control(c)) {
            return "identifier contains a control character";
        }
    }

    // MySQL rejects trailing spaces outright. SQLite tolerates them, but a
    // name that differs from another only by invisible whitespace is a
    // defect wherever it appears, so the stricter rule applies everywhere.
    //
    // Only trailing, and that asymmetry is the engines' rather than an
    // oversight: a leading space is legal in a quoted identifier on both
    // families, so refusing it would reject a name the servers accept. Odd
    // is not the same as wrong.
    if (name.back() == ' ') {
        return "identifier ends with a space";
    }

    return std::nullopt;
}

std::optional<std::string> collation_problem(std::string_view name) {
    if (name.empty()) {
        return "collation name is empty";
    }

    // Not a length rule and not a spelling rule: this is the whole of the
    // defence. A collation goes into DDL unquoted because there is no
    // quoting that both families accept, so anything that is not a bare word
    // is refused rather than escaped.
    for (const char c : name) {
        const bool word = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                          (c >= '0' && c <= '9') || c == '_';
        if (!word) {
            return std::format("collation name '{}' is not a bare word; "
                               "letters, digits and underscores only",
                               name);
        }
    }

    return std::nullopt;
}

} // namespace schemata
