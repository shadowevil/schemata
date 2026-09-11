#include "harness.h"

#include <schemata/core/identifier.h>

#include <stdexcept>
#include <string>

using namespace schemata;

// ---------------------------------------------------------------------------
// Quoting
//
// Identifiers are the only place text reaches the server as syntax rather
// than as data (D8), so these are the tests that matter most in the core.
// ---------------------------------------------------------------------------

TEST(core, quote_uses_backtick_for_mysql_family) {
    CHECK_EQ(quote_identifier("users", Dialect::mysql), std::string("`users`"));
    CHECK_EQ(quote_identifier("users", Dialect::mariadb), std::string("`users`"));
}

TEST(core, quote_uses_double_quote_for_sqlite) {
    CHECK_EQ(quote_identifier("users", Dialect::sqlite), std::string("\"users\""));
}

TEST(core, quote_doubles_an_embedded_delimiter) {
    // The whole safety argument rests on this: a delimiter inside the name
    // must be doubled, not stripped or escaped with a backslash, because
    // doubling is what both engines actually parse.
    CHECK_EQ(quote_identifier("we`ird", Dialect::mysql), std::string("`we``ird`"));
    CHECK_EQ(quote_identifier("we\"ird", Dialect::sqlite), std::string("\"we\"\"ird\""));
}

TEST(core, quote_leaves_the_other_dialects_delimiter_alone) {
    // A double quote is not special inside a backtick-quoted identifier, and
    // doubling it there would corrupt the name.
    CHECK_EQ(quote_identifier("we\"ird", Dialect::mysql), std::string("`we\"ird`"));
    CHECK_EQ(quote_identifier("we`ird", Dialect::sqlite), std::string("\"we`ird\""));
}

TEST(core, quote_neutralises_an_injection_attempt) {
    // Not a supported input path -- identifiers come from the model, never
    // from user input -- but the property is worth pinning: after quoting,
    // the payload is one identifier and cannot terminate the statement.
    const auto quoted = quote_identifier("users`; DROP TABLE users; --", Dialect::mysql);
    CHECK_EQ(quoted, std::string("`users``; DROP TABLE users; --`"));
}

TEST(core, quote_rejects_empty) {
    CHECK_THROWS_AS(quote_identifier("", Dialect::sqlite), std::invalid_argument);
}

TEST(core, quote_rejects_embedded_nul) {
    using namespace std::string_view_literals;
    CHECK_THROWS_AS(quote_identifier("a\0b"sv, Dialect::mysql), std::invalid_argument);
}

TEST(core, quote_preserves_unicode) {
    // Quoting is byte-oriented; multi-byte UTF-8 must pass through intact.
    CHECK_EQ(quote_identifier("caf\xC3\xA9", Dialect::sqlite),
             std::string("\"caf\xC3\xA9\""));
}

// ---------------------------------------------------------------------------
// Validation
//
// Distinct from quoting: quoting makes an identifier safe, validation makes
// it legal.
// ---------------------------------------------------------------------------

TEST(core, ordinary_identifiers_are_valid) {
    CHECK(!identifier_problem("users", Dialect::mysql).has_value());
    CHECK(!identifier_problem("created_at", Dialect::sqlite).has_value());
    CHECK(!identifier_problem("IX_users_email", Dialect::mariadb).has_value());
}

TEST(core, empty_identifier_is_a_problem) {
    CHECK(identifier_problem("", Dialect::sqlite).has_value());
}

TEST(core, overlong_identifier_is_a_problem) {
    const std::string long_name(65, 'a');
    CHECK(identifier_problem(long_name, Dialect::mysql).has_value());

    const std::string at_limit(64, 'a');
    CHECK(!identifier_problem(at_limit, Dialect::mysql).has_value());
}

TEST(core, sqlite_shares_the_mysql_length_limit) {
    // SQLite imposes no limit of its own, but a model that stays portable is
    // worth more than a few extra characters in a column name.
    const std::string long_name(65, 'a');
    CHECK(identifier_problem(long_name, Dialect::sqlite).has_value());
}

TEST(core, trailing_space_is_a_problem) {
    // MySQL rejects these outright. SQLite tolerates them, but a name that
    // differs from another only by invisible whitespace is a defect anywhere.
    CHECK(identifier_problem("users ", Dialect::mysql).has_value());
    CHECK(identifier_problem("users ", Dialect::sqlite).has_value());
}

TEST(core, leading_space_is_allowed_but_odd) {
    // Only the trailing case is rejected, matching MySQL's actual rule.
    CHECK(!identifier_problem(" users", Dialect::mysql).has_value());
}

TEST(core, control_characters_are_a_problem) {
    CHECK(identifier_problem("us\ters", Dialect::mysql).has_value());
    CHECK(identifier_problem("us\ners", Dialect::sqlite).has_value());
}

TEST(core, nul_is_a_problem) {
    using namespace std::string_view_literals;
    CHECK(identifier_problem("a\0b"sv, Dialect::mysql).has_value());
}
