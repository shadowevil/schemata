#pragma once

#include <optional>
#include <string>
#include <string_view>

#include <schemata/sql/dialect.h>

namespace schemata {

/// Identifier handling.
///
/// SQL has no way to parameterise a table or column name: bound parameters
/// are values only. Identifiers are therefore the one place where text
/// reaches the server as syntax rather than as data, which makes them the
/// real injection surface in any mapping library.
///
/// Schemata closes that surface structurally rather than by filtering. Every
/// identifier is quoted on emit by the functions below, and every one
/// originates in the model -- with one exception, named: `insert_rows()` and
/// `upsert_rows()` in `<schemata/query/bulk.h>`, and their `Context`
/// forwarders, take a table and column names from the caller. Those are
/// quoted by the same `quote_identifier()`, and an empty one or one holding a
/// NUL is refused there as the caller's mistake (`query_build_error`) before
/// it gets here. No other public API accepts a caller-supplied identifier.

/// Quote an identifier for the given dialect.
///
/// Escaping is by delimiter doubling, which is the complete and standard
/// escape in both families: a backtick inside a MySQL identifier becomes
/// two backticks, a double quote inside a SQLite identifier becomes two
/// double quotes. The result is therefore safe for any input that is a
/// valid C++ string without an embedded NUL.
///
/// \throws std::invalid_argument if \p name is empty or contains a NUL.
///         Both indicate a defect in the model rather than bad user input,
///         so they are programmer errors and are reported as such.
[[nodiscard]] std::string quote_identifier(std::string_view name, Dialect d);

/// Check an identifier against the dialect's own rules.
///
/// Distinct from quoting: quoting makes an identifier *safe*, this makes it
/// *legal*. A name that passes quoting may still be rejected by the server
/// for being too long or ending in a space, and it is better to catch that
/// while building the model than at migration time.
///
/// What it deliberately does **not** do is demand a tidy name. A table called
/// `ev"il; DROP TABLE item; --` passes, and should: it is a name the servers
/// accept, delimiter doubling quotes it correctly, and the row it protects
/// survives. Refusing it would be filtering, and filtering is the weaker of
/// the two ways to close this surface -- it has to anticipate every hostile
/// spelling, where quoting has to be right once.
///
/// That is why this is more permissive than `collation_problem` just below,
/// which demands a bare word for the opposite reason: a collation name cannot
/// be portably quoted at all, so there is nothing there to be right once.
/// The two rules differ because the two surfaces differ, not by oversight.
///
/// \returns nothing if the identifier is acceptable, otherwise a short
///          description of the problem.
[[nodiscard]] std::optional<std::string> identifier_problem(std::string_view name,
                                                            Dialect          d);

/// Check a collation name against what can safely be emitted.
///
/// A collation is the second thing that reaches the server as syntax rather
/// than as data, and unlike an identifier it cannot be portably quoted: MySQL
/// accepts a bare word or a string literal, SQLite accepts only a bare word.
/// So the surface is closed the same way, structurally rather than by
/// escaping -- a collation name is a bare word of letters, digits and
/// underscores, and anything else is refused before it can be written.
///
/// Every real collation on all three engines is already such a word:
/// `utf8mb4_0900_ai_ci`, `utf8mb4_uca1400_ai_ci`, `NOCASE`, `BINARY`, `RTRIM`.
///
/// Stricter than `identifier_problem` above, and for a reason that does not
/// apply there: an identifier can be quoted, so its rule only has to be about
/// what the server will accept. This one has no quoting to fall back on, so
/// the rule is the whole defence. A name nobody would write is refused here
/// and permitted there, which is the asymmetry working rather than failing.
///
/// \returns nothing if the name is acceptable, otherwise a short description
///          of the problem.
[[nodiscard]] std::optional<std::string> collation_problem(std::string_view name);

/// Longest identifier the dialect accepts, in characters.
///
/// MySQL and MariaDB cap identifiers at 64 characters -- characters, not
/// bytes, so a name of 64 two-byte characters is 128 bytes and still legal.
/// SQLite imposes no limit of its own beyond the statement length limit, so
/// Schemata applies the MySQL cap everywhere by default: a model that stays
/// portable is worth more than a few extra characters in a column name.
[[nodiscard]] constexpr std::size_t max_identifier_length(Dialect) noexcept {
    return 64;
}

/// A name this library made up, shortened where it would not fit.
///
/// Generated names join a prefix, a table and a column or two -- `FK_`, the
/// table, the table it references, the column -- and nothing stops that
/// passing the limit `identifier_problem` holds every name to. A real schema
/// reached 65 characters with one foreign key. The library then refused a name
/// it had invented itself, and the only way past was to name the constraint by
/// hand.
///
/// A name that fits comes back unchanged, so nothing that could ever have been
/// applied is renamed. One that does not keeps as much of its start as fits
/// beside an underscore and eight hex digits of the whole name's hash: two long
/// names that share a start still come out different, and one long name comes
/// out the same every time, which is what a differ comparing names needs.
/// Shortened by characters, never through the middle of one.
[[nodiscard]] std::string generated_identifier(std::string name, Dialect d);

} // namespace schemata
