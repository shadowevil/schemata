#pragma once

#include <string_view>

namespace schemata {

/// The SQL dialects Schemata emits.
///
/// MySQL and MariaDB share a client API and the bulk of their syntax, but
/// they diverge enough in DDL and feature availability to be tracked
/// separately. The dialect a connection reports is determined at runtime
/// from the server version string, not from which archive you linked.
enum class Dialect {
    sqlite,
    mysql,
    mariadb,
};

[[nodiscard]] constexpr std::string_view to_string(Dialect d) noexcept {
    switch (d) {
        case Dialect::sqlite:  return "sqlite";
        case Dialect::mysql:   return "mysql";
        case Dialect::mariadb: return "mariadb";
    }
    return "unknown";
}

/// True when the dialect uses the MySQL family's syntax and client API.
[[nodiscard]] constexpr bool is_mysql_family(Dialect d) noexcept {
    return d == Dialect::mysql || d == Dialect::mariadb;
}

/// The character that delimits a quoted identifier in this dialect.
///
/// MySQL and MariaDB use a backtick; SQLite uses a double quote. SQLite
/// also accepts backticks and square brackets for compatibility, but emits
/// the standard form.
[[nodiscard]] constexpr char identifier_delimiter(Dialect d) noexcept {
    return is_mysql_family(d) ? '`' : '"';
}

} // namespace schemata
