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

    const auto limit = max_identifier_length(d);
    if (name.size() > limit) {
        return std::format("identifier is {} bytes, limit is {}", name.size(), limit);
    }

    if (name.find('\0') != std::string_view::npos) {
        return "identifier contains a NUL byte";
    }

    for (const char c : name) {
        if (is_control(c)) {
            return "identifier contains a control character";
        }
    }

    // MySQL rejects trailing spaces outright. SQLite tolerates them, but a
    // name that differs from another only by invisible whitespace is a
    // defect wherever it appears, so the stricter rule applies everywhere.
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
