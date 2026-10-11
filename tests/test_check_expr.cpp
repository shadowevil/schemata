#include "harness.h"

#include <string>
#include <string_view>
#include <vector>

#include "sql/check_expr.h"

using schemata::detail::check_terms;
using schemata::detail::normalise_check;

// ---------------------------------------------------------------------------
// The CHECK normaliser
//
// The one place in this library that reads SQL rather than writing it, and
// the whole of the argument that a model may declare a CHECK at all. If two
// spellings of one rule do not land on the same string here, `ensure_schema`
// proposes to add a constraint the table already has -- which on SQLite means
// rebuilding the table, on every run, for ever.
//
// So these tests are mostly pairs: something a model would write, beside what
// an engine hands back when asked what it stored.
// ---------------------------------------------------------------------------

namespace {

/// Both spellings reduce to the same thing.
void same(const char* file, int line, std::string_view a, std::string_view b) {
    const auto left  = normalise_check(a);
    const auto right = normalise_check(b);
    if (left != right) {
        sch_test::fail(file, line,
                       std::string(a) + " -> " + left + ", but " + std::string(b) +
                           " -> " + right);
    }
}

/// And these two do not, which is the half that keeps the other half honest.
void differ(const char* file, int line, std::string_view a, std::string_view b) {
    const auto left  = normalise_check(a);
    const auto right = normalise_check(b);
    if (left == right) {
        sch_test::fail(file, line,
                       std::string(a) + " and " + std::string(b) + " both -> " + left);
    }
}

/// What a model writes and what a server's catalog holds for it reduce to the
/// same thing, read as that server reads SQL: a backslash in a literal is an
/// escape. MySQL's clause has the catalog's own layer of escapes taken off
/// first, as the reader takes it off.
void same_on_server(const char* file, int line, std::string_view model,
                    std::string_view catalog, bool mysql) {
    const auto clause = mysql ? schemata::detail::mysql_check_clause(catalog)
                              : std::string(catalog);
    const auto left   = normalise_check(model, true, true);
    const auto right  = normalise_check(clause, true, true);
    if (left != right) {
        sch_test::fail(file, line,
                       std::string(model) + " -> " + left + ", but " + std::string(catalog) +
                           " -> " + right);
    }
}

/// Two rules a server keeps apart, read as it reads them.
void differ_on_servers(const char* file, int line, std::string_view a, std::string_view b) {
    const auto left  = normalise_check(a, true, true);
    const auto right = normalise_check(b, true, true);
    if (left == right) {
        sch_test::fail(file, line,
                       std::string(a) + " and " + std::string(b) + " both -> " + left);
    }
}

} // namespace

// The line a failure names should be the assertion's, not the helper's.
#define SAME(a, b)   same(__FILE__, __LINE__, (a), (b))
#define DIFFER(a, b) differ(__FILE__, __LINE__, (a), (b))
#define SAME_ON_MYSQL(model, catalog) \
    same_on_server(__FILE__, __LINE__, (model), (catalog), true)
#define SAME_ON_MARIADB(model, catalog) \
    same_on_server(__FILE__, __LINE__, (model), (catalog), false)
#define DIFFER_ON_SERVERS(a, b)         differ_on_servers(__FILE__, __LINE__, (a), (b))

TEST(core, check_ignores_spacing_and_case) {
    SAME("level >= 1", "LEVEL>=1");
    SAME("a AND b", "a   and   b");
}

TEST(core, check_ignores_how_an_identifier_is_quoted) {
    // The three engines quote three ways, and a table adopted from a
    // hand-written migration quotes however that migration felt like.
    SAME("level >= 1", "\"level\" >= 1");
    SAME("level >= 1", "`level` >= 1");
    SAME("level >= 1", "[level] >= 1");
}

TEST(core, check_ignores_parentheses_that_change_nothing) {
    // What MySQL does to every expression it is given: print the parse tree
    // back out with every operator in brackets.
    SAME("level >= 1", "(level >= 1)");
    SAME("a > 0 AND b > 0", "((a > 0) and (b > 0))");
    SAME("a > 0 AND b > 0 AND c > 0", "(((a > 0) and (b > 0)) and (c > 0))");
}

TEST(core, check_keeps_parentheses_that_change_everything) {
    // The other direction, and the one that must not be lost: these are two
    // different rules and a differ that called them equal would attest a
    // database that does not enforce what the model says.
    DIFFER("(a OR b) AND c", "a OR (b AND c)");
    DIFFER("a - b - c", "a - (b - c)");
}

TEST(core, check_ignores_a_charset_introducer) {
    // MySQL stores `status in (_utf8mb4'live')`. The introducer names the
    // server's charset, not anything the model asked for.
    SAME("status IN ('live', 'held')", "`status` in (_utf8mb4'live',_utf8mb4'held')");

    // And what CHECK_CLAUSE really hands back on MySQL 8.4: the same, with
    // every quote behind a backslash, which the reader takes off first.
    SAME_ON_MYSQL("status IN ('live', 'held')",
                  R"((`status` in (_utf8mb4\'live\',_utf8mb4\'held\')))");
}

TEST(core, check_keeps_the_binary_introducer) {
    // `_binary` makes the literal a byte string and the comparison a byte
    // comparison: another rule than the plain literal's on a case-insensitive
    // column. Both servers keep it as written, so it is kept on both sides.
    DIFFER("x <> _binary'a'", "x <> 'a'");
    DIFFER_ON_SERVERS("x <> _binary'a'", "x <> 'a'");
    SAME_ON_MYSQL("x <> _binary'a'", R"((`x` <> _binary\'a\'))");
    SAME_ON_MARIADB("x <> _binary 'a'", "`x` <> _binary'a'");
    SAME_ON_MARIADB("x IN (_binary'a', 'b')", "`x` in (_binary'a','b')");
}

// The pilot's R37. MySQL 8.4 keeps `display_id IS NULL OR display_id <> ''`
// as the CHECK_CLAUSE below: the printed expression, escaped once more. Read
// raw, `_utf8mb4\'\'` never matched the model's rule, so verify_schema()
// reported it for ever and ensure_schema() added it again, to be refused as a
// duplicate name (3822) after the statements before it had committed.
TEST(core, check_reads_a_string_literal_as_mysql_catalogs_it) {
    SAME_ON_MYSQL("display_id IS NULL OR display_id <> ''",
                  R"(((`display_id` is null) or (`display_id` <> _utf8mb4\'\')))");
    SAME_ON_MYSQL("x IN ('a', 'b')", R"((`x` in (_utf8mb4\'a\',_utf8mb4\'b\')))");

    // A quote the model doubles, which the server prints behind a backslash
    // and the catalog escapes again.
    SAME_ON_MYSQL("x <> 'it''s'", R"((`x` <> _utf8mb4\'it\\\'s\'))");

    // A backslash in the value: the model writes it escaped, as MySQL reads
    // SQL, the server prints it so, and the catalog doubles both.
    SAME_ON_MYSQL(R"(x <> 'a\\b')", R"((`x` <> _utf8mb4\'a\\\\b\'))");

    // A newline in the value, printed as an escape.
    SAME_ON_MYSQL(R"(x <> 'l1\nl2')", R"((`x` <> _utf8mb4\'l1\\nl2\'))");
}

TEST(core, check_reads_a_string_literal_as_mariadb_catalogs_it) {
    // MariaDB's CHECK_CLAUSE is the printed expression, with the literal in
    // the server's own escapes and no layer around it.
    SAME_ON_MARIADB("x <> ''", "`x` <> ''");
    SAME_ON_MARIADB("x IN ('a', 'b')", "`x` in ('a','b')");
    SAME_ON_MARIADB("x <> 'it''s'", R"(`x` <> 'it\'s')");
    SAME_ON_MARIADB(R"(x <> 'a\\b')", R"(`x` <> 'a\\b')");

    // Which the MySQL layer is not taken off, having none.
    CHECK_EQ(schemata::detail::mysql_check_clause(R"(`x` <> 'it\'s')"),
             std::string(R"(`x` <> 'it\'s')"));
}

TEST(core, check_keeps_apart_literals_the_escapes_make_different) {
    // One backslash in the value, and two.
    DIFFER_ON_SERVERS(R"(x <> 'a\\b')", R"(x <> 'a\\\\b')");
    // `\b` is a backspace to the server's lexer, not a backslash and a `b`.
    DIFFER_ON_SERVERS(R"(x <> 'a\b')", R"(x <> 'a\\b')");
    // A literal holding a quote is not two literals.
    DIFFER_ON_SERVERS("x IN ('a'', ''b')", "x IN ('a', 'b')");
    // And without the server's escapes, a backslash is only a backslash.
    DIFFER(R"(x <> 'a\\b')", R"(x <> 'a\b')");
}

TEST(core, check_keeps_the_case_of_a_string_literal) {
    // A string literal is data. Folding it would make two different rules
    // about two different values look like one rule.
    DIFFER("status = 'live'", "status = 'LIVE'");
}

TEST(core, check_reads_the_operators_that_have_two_spellings) {
    SAME("a <> b", "a != b");
    SAME("a = b", "a == b");
}

TEST(core, check_reads_the_word_operators) {
    SAME("x IS NOT NULL", "X IS NOT NULL");
    SAME("x BETWEEN 1 AND 10", "(x between 1 and 10)");
    SAME("x NOT IN (1, 2)", "`x` not in (1,2)");
    SAME("name LIKE 'a%'", "(`name` like 'a%')");
    DIFFER("x IS NULL", "x IS NOT NULL");
    DIFFER("x IN (1, 2)", "x NOT IN (1, 2)");
}

TEST(core, check_binds_and_tighter_than_or) {
    // Precedence has to be right or the canonical form of an unparenthesised
    // expression is the wrong tree, and then it stops matching the server's
    // fully parenthesised one.
    SAME("a OR b AND c", "a OR (b AND c)");
    DIFFER("a OR b AND c", "(a OR b) AND c");
}

TEST(core, check_binds_comparison_tighter_than_not) {
    SAME("NOT a = 1", "NOT (a = 1)");
}

TEST(core, check_reads_arithmetic_precedence) {
    SAME("a + b * c", "a + (b * c)");
    DIFFER("a + b * c", "(a + b) * c");
}

TEST(core, check_reads_a_function_call) {
    SAME("length(name) > 0", "LENGTH(`name`)>0");
    DIFFER("length(name) > 0", "length(other) > 0");
}

TEST(core, check_reads_a_qualified_column) {
    SAME("account.level >= 1", "`account`.`level` >= 1");
}

TEST(core, check_falls_back_rather_than_guessing) {
    // A cast has a shape this parser does not know. The fallback is the flat
    // token stream, which still sees through quoting and spacing -- it just
    // cannot see through a redundant bracket. Two spellings that differ only
    // by one then look like drift, which costs a rebuild and says so; the
    // alternative is a parser that half understands a cast and quietly gets
    // it wrong, which costs a wrong answer from verify_schema.
    SAME("CAST(a AS CHAR) = '1'", "cast(`a` as char) = '1'");
    DIFFER("CAST(a AS CHAR) = '1'", "(CAST(a AS CHAR) = '1')");
}

TEST(core, check_reads_case) {
    SAME("CASE WHEN a > 1 THEN 1 ELSE 0 END = 1",
         "((case when (`a` > 1) then 1 else 0 end) = 1)");
    SAME("CASE a WHEN 1 THEN 'x' END = 'x'", "(case `a` when 1 then 'x' end) = 'x'");
    DIFFER("CASE WHEN a > 1 THEN 1 ELSE 0 END = 1", "CASE WHEN a > 1 THEN 0 ELSE 1 END = 1");
    DIFFER("CASE WHEN a THEN 1 END = 1", "CASE WHEN a THEN 1 ELSE 0 END = 1");
}

// The shapes the servers print a rule back in that mean exactly what the
// model wrote (SCH-0033). Each was taken for a CHECK redefined under its name,
// and replaced, a table copy, on every run.

TEST(core, check_folds_not_into_a_comparison) {
    SAME_ON_MYSQL("NOT (a > 5)", "(`a` <= 5)");
    SAME_ON_MARIADB("NOT (a > 5)", "`a` <= 5");
    SAME("NOT a = 5", "a <> 5");
    SAME("NOT (a <> 5)", "a = 5");
    SAME("NOT (a < 5)", "a >= 5");
    SAME("NOT (a >= 5)", "a < 5");
    SAME("NOT (a <= 5)", "a > 5");
    SAME("NOT (s IS NULL)", "s IS NOT NULL");
    SAME("NOT (s IS NOT NULL)", "s IS NULL");
    DIFFER("NOT (a > 5)", "a < 5");
    DIFFER("NOT (a AND b)", "NOT a AND NOT b");
}

TEST(core, check_reads_a_negated_operator_as_the_not_of_it) {
    SAME_ON_MYSQL("s NOT LIKE 'x%'", R"((not((`s` like _utf8mb4'x%'))))");
    SAME_ON_MARIADB("s NOT LIKE 'x%'", "`s`  not like 'x%'");
    SAME("a NOT IN (1, 2)", "NOT (a IN (1, 2))");
    SAME("a NOT BETWEEN 1 AND 5", "NOT (a BETWEEN 1 AND 5)");
    DIFFER("a NOT IN (1, 2)", "a IN (1, 2)");
}

TEST(core, check_reads_the_servers_operator_spellings) {
    SAME_ON_MYSQL("a > 0 && a < 100", "((`a` > 0) and (`a` < 100))");
    SAME_ON_MYSQL("MOD(a, 2) = 0 OR a % 3 = 0", "(((`a` % 2) = 0) or ((`a` % 3) = 0))");
    SAME_ON_MARIADB("MOD(a, 2) = 0 OR a % 3 = 0", "`a` MOD 2 = 0 or `a` MOD 3 = 0");
    SAME_ON_MYSQL("s REGEXP '^[a-z]+$'", R"(regexp_like(`s`,_utf8mb4'^[a-z]+$'))");
    SAME_ON_MARIADB("upper(s) <> 'Q'", "ucase(`s`) <> 'Q'");
    SAME_ON_MARIADB("lower(s) <> 'q'", "lcase(`s`) <> 'q'");
    SAME_ON_MARIADB("TRUE AND a <> FALSE", "1 and `a` <> 0");
    SAME_ON_MYSQL("d >= DATE '2020-01-01'", R"((`d` >= DATE'2020-01-01'))");
    DIFFER("a DIV 2 = 1", "a / 2 = 1");
    DIFFER("MOD(a, 2) = 0", "MOD(a, 3) = 0");
    DIFFER("upper(s) <> 'Q'", "lower(s) <> 'Q'");
}

TEST(core, check_reads_a_synonym_only_as_a_function) {
    // A column may be called `lcase`; only a call is the function.
    DIFFER_ON_SERVERS("lcase > 0", "lower > 0");
    DIFFER_ON_SERVERS("ucase <> 'Q'", "upper <> 'Q'");
    SAME_ON_MARIADB("lcase(s) <> 'q'", "lcase(`s`) <> 'q'");
}

TEST(core, check_reads_mod_as_the_remainder_on_the_mysql_family_alone) {
    // On SQLite `mod()` is `fmod`, which takes the remainder of reals too,
    // and `MOD` is no operator.
    DIFFER("MOD(a, 2) = 0", "a % 2 = 0");
    DIFFER("regexp_like(s, 'x')", "s REGEXP 'x'");
    DIFFER("lcase(s) <> 'q'", "lower(s) <> 'q'");
    SAME_ON_MYSQL("MOD(a, 2) = 0", "((`a` % 2) = 0)");
    SAME_ON_MARIADB("a % 2 = 0", "`a` MOD 2 = 0");
}

TEST(core, check_keeps_a_truth_value_after_is) {
    // On SQLite `2 IS TRUE` holds and `2 IS 1` does not.
    DIFFER("x IS TRUE", "x IS 1");
    DIFFER("x IS NOT FALSE", "x IS NOT 0");
    SAME("x IS TRUE", "x is true");
    SAME("x = TRUE", "x = 1");
}

TEST(core, check_normalises_nothing_out_of_nothing) {
    CHECK_EQ(normalise_check(""), std::string());
    CHECK_EQ(normalise_check("   "), std::string());
}

TEST(core, check_survives_an_expression_that_does_not_parse) {
    // Unbalanced, which `validate()` refuses before it can get here. It still
    // must not read off the end of the token stream.
    CHECK_NOTHROW(normalise_check("a > (1"));
    CHECK_NOTHROW(normalise_check("a >"));
    CHECK_NOTHROW(normalise_check(")"));
    CHECK_NOTHROW(normalise_check("a BETWEEN 1"));
    CHECK_NOTHROW(normalise_check("'unterminated"));
}

// ---------------------------------------------------------------------------
// Terms
//
// A row fails a CHECK when the expression is false and passes when it is true
// or NULL. Under three-valued logic `a AND b` is false exactly when one of the
// two is, so one CHECK of `a AND b` and two CHECKs of `a` and `b` refuse the
// same rows. These are what the differ compares.
// ---------------------------------------------------------------------------

TEST(core, check_terms_split_a_conjunction_however_it_is_bracketed) {
    const std::vector<std::string> both{normalise_check("x >= 0"), normalise_check("x <= 10")};
    CHECK(check_terms("x >= 0 AND x <= 10") == both);
    CHECK(check_terms("((`x` >= 0) and (`x` <= 10))") == both);
}

TEST(core, check_terms_flatten_a_chain_whichever_way_it_associates) {
    const auto left  = check_terms("(a > 0 AND b > 0) AND c > 0");
    const auto right = check_terms("a > 0 AND (b > 0 AND c > 0)");
    CHECK_EQ(left.size(), std::size_t{3});
    CHECK(left == right);
}

TEST(core, check_terms_leave_everything_but_and_whole) {
    // OR does not distribute over separate constraints: `CHECK (a) CHECK (b)`
    // is not `CHECK (a OR b)`. Neither does a negation, and the AND inside a
    // BETWEEN is not a conjunction at all.
    CHECK_EQ(check_terms("a OR b AND c").size(), std::size_t{1});
    CHECK_EQ(check_terms("NOT (a AND b)").size(), std::size_t{1});
    CHECK_EQ(check_terms("x BETWEEN 1 AND 10").size(), std::size_t{1});
    CHECK_EQ(check_terms("(a AND b) = 1").size(), std::size_t{1});
}

TEST(core, check_terms_of_something_that_does_not_parse_are_the_whole_of_it) {
    CHECK_EQ(check_terms("CAST(a AS CHAR) = '1' AND b > 0").size(), std::size_t{1});
    CHECK(check_terms("").empty());
}
