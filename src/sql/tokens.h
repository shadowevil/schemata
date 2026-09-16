#pragma once

// Internal. Not installed and not part of the public interface.

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace schemata::detail {

/// Uppercase the ASCII letters and nothing else.
///
/// Deliberately not std::toupper, which follows the host program's global C
/// locale -- something a library has no control over. Under tr_TR on glibc
/// it leaves 'i' alone, so a SQLite column declared `int` would stop
/// matching "INT", fall through the affinity rules to NUMERIC, and produce a
/// destructive rebuild proposal for a database that is perfectly correct.
/// Every keyword compared here is ASCII, so nothing else is wanted.
[[nodiscard]] std::string upper(std::string_view text);

/// ASCII whitespace, for the same locale reason as `upper`.
[[nodiscard]] constexpr bool is_space(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

/// One token of a statement an engine stored.
///
/// `pragma_table_info` reports a column's name, declared type, nullability,
/// default and key position, and nothing more. Everything else a table says --
/// a CHECK, DEFERRABLE, AUTOINCREMENT, WITHOUT ROWID -- is only in the
/// `CREATE TABLE` text SQLite keeps verbatim, so that text is read. As tokens,
/// not searched: the search for the library's own CHECK built its needle from
/// the raw column name, which the statement quotes, and ran over string
/// literals, which can say anything. Here a literal is one token whatever it
/// holds, a quoted identifier arrives unquoted, and comments are gone.
///
/// The three engines' quoting is all accepted -- `"a"`, `` `a` `` and `[a]` --
/// so the same tokeniser reads a CHECK expression back off a server as reads
/// one out of a SQLite `CREATE TABLE`.
struct SqlToken {
    enum class Kind {
        word,        ///< a keyword or a bare identifier
        identifier,  ///< a quoted identifier, its quotes removed
        string,      ///< a string literal, its quotes removed
        blob,        ///< a blob literal, `x'...'`
        number,
        symbol,      ///< punctuation or an operator
    };

    Kind        kind = Kind::symbol;
    std::string text;

    /// Where the token lies in the statement, so that a clause can be quoted
    /// back exactly as it was written.
    std::size_t begin = 0;
    std::size_t end   = 0;
};

[[nodiscard]] std::vector<SqlToken> tokenize(std::string_view sql);

[[nodiscard]] bool is_keyword(const SqlToken& token, std::string_view keyword);
[[nodiscard]] bool is_symbol(const SqlToken& token, std::string_view symbol);

/// The token closing the parenthesis at `open`, or the end when nothing does.
[[nodiscard]] std::size_t closing(const std::vector<SqlToken>& tokens, std::size_t open);

} // namespace schemata::detail
