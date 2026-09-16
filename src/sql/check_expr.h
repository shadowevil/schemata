#pragma once

// Internal. Not installed and not part of the public interface.

#include <string>
#include <string_view>

namespace schemata::detail {

/// A CHECK expression reduced to the one spelling it is compared by.
///
/// No engine keeps the expression it was given. MySQL and MariaDB both store
/// the parse tree printed back out: the identifiers come back in the server's
/// own quotes, the keywords come back in the server's own case, every string
/// literal grows a `_utf8mb4` introducer in front of it, and the operators
/// come back fully parenthesised. SQLite keeps the text verbatim, which means
/// it keeps whatever spacing and quoting a hand-written migration used. So
/// `level >= 1` is stored three ways by three engines and none of them is the
/// way it was written.
///
/// Comparing that text is therefore hopeless, and comparing it badly is worse
/// than not comparing it: a differ that reads back a constraint it cannot
/// recognise proposes to add one that is already there, and on SQLite adding
/// a CHECK means rebuilding the table. Every run. So the expression is parsed
/// and printed again in one canonical form -- identifiers unquoted and
/// uppercased, keywords uppercased, introducers dropped, and every operator
/// parenthesised whether it needed it or not -- and the two canonical forms
/// are what get compared.
///
/// **What it does not do is understand SQL.** An expression it cannot parse
/// falls back to the flat token stream, parentheses and all. That direction
/// is the safe one: two spellings of the same thing may then look different,
/// which costs a rebuild that was not needed and says so out loud. The other
/// direction -- two different rules looking the same -- would be a silent
/// wrong answer from `verify_schema`, and this never takes it.
[[nodiscard]] std::string normalise_check(std::string_view expression);

} // namespace schemata::detail
