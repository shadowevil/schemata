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

} // namespace

// The line a failure names should be the assertion's, not the helper's.
#define SAME(a, b)   same(__FILE__, __LINE__, (a), (b))
#define DIFFER(a, b) differ(__FILE__, __LINE__, (a), (b))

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
    // CASE has a shape this parser does not know. The fallback is the flat
    // token stream, which still sees through quoting and spacing -- it just
    // cannot see through a redundant bracket. Two spellings that differ only
    // by one then look like drift, which costs a rebuild and says so; the
    // alternative is a parser that half understands CASE and quietly gets it
    // wrong, which costs a wrong answer from verify_schema.
    SAME("CASE WHEN a THEN 1 ELSE 0 END = 1", "case when `a` then 1 else 0 end = 1");
    DIFFER("CASE WHEN a THEN 1 ELSE 0 END = 1", "(CASE WHEN a THEN 1 ELSE 0 END = 1)");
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
    CHECK_EQ(check_terms("CASE WHEN a THEN 1 END = 1 AND b > 0").size(), std::size_t{1});
    CHECK(check_terms("").empty());
}
