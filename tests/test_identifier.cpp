#include "harness.h"

#include <schemata/core/identifier.h>
#include <schemata/sql/dialect.h>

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

// ---------------------------------------------------------------------------
// Server versions
//
// Both families put the numbers first and then whatever they like. A gate
// that mis-parses one silently applies the wrong rule to the wrong server,
// so the real strings both of them report are pinned here.
// ---------------------------------------------------------------------------

TEST(core, a_mysql_version_parses) {
    const auto v = parse_server_version("8.4.0");
    CHECK(v.known());
    CHECK_EQ(v.major, 8);
    CHECK_EQ(v.minor, 4);
    CHECK_EQ(v.patch, 0);
}

TEST(core, a_suffix_after_the_numbers_is_ignored) {
    CHECK(parse_server_version("5.7.44-log") == (ServerVersion{5, 7, 44}));
    CHECK(parse_server_version("10.11.6-MariaDB") == (ServerVersion{10, 11, 6}));
    CHECK(parse_server_version("12.3.1-MariaDB-log") == (ServerVersion{12, 3, 1}));
    CHECK(parse_server_version("8.0.36-0ubuntu0.22.04.1") == (ServerVersion{8, 0, 36}));
}

TEST(core, a_short_version_fills_in_zeroes) {
    CHECK(parse_server_version("11") == (ServerVersion{11, 0, 0}));
    CHECK(parse_server_version("11.4") == (ServerVersion{11, 4, 0}));
}

TEST(core, a_version_that_says_nothing_is_unknown_rather_than_zero) {
    // A server that will not say what it is must not be gated on a guess,
    // and "unknown" has to be distinguishable from "version 0".
    CHECK(!parse_server_version("").known());
    CHECK(!parse_server_version("MariaDB").known());
    CHECK(!parse_server_version("-8.4.0").known());
}

TEST(core, versions_order_by_number_not_by_text) {
    // The whole point: "10.11.6" is newer than "8.4.0", which string
    // comparison gets backwards.
    CHECK(parse_server_version("10.11.6") > parse_server_version("8.4.0"));
    CHECK(parse_server_version("8.0.13") > parse_server_version("8.0.12"));
    CHECK(!(parse_server_version("8.0.2") > parse_server_version("8.0.12")));
}

TEST(core, an_absurd_version_number_saturates_rather_than_wrapping) {
    // Wrapping would compare as older than everything and gate the wrong way.
    CHECK(parse_server_version("999999999999.0.0").major > 0);
}

TEST(core, the_identifier_limit_counts_characters_not_bytes) {
    // MySQL and MariaDB cap an identifier at 64 characters. Measuring bytes
    // refused names both servers accept -- and worse, scaffolding a database
    // that contained one produced a model ensure_schema would then not apply.
    const std::string ascii(64, 'a');
    CHECK(!identifier_problem(ascii, Dialect::mysql).has_value());
    CHECK(identifier_problem(ascii + "a", Dialect::mysql).has_value());

    // 64 two-byte characters: 128 bytes, and legal.
    std::string wide;
    for (int i = 0; i < 64; ++i) {
        wide += "\u00e9";  // e-acute, two bytes in UTF-8
    }
    CHECK_EQ(wide.size(), std::size_t{128});
    CHECK(!identifier_problem(wide, Dialect::mysql).has_value());
    CHECK(!identifier_problem(wide, Dialect::sqlite).has_value());

    // 65 of them is one too many, by characters.
    CHECK(identifier_problem(wide + "\u00e9", Dialect::mysql).has_value());

    // Four-byte characters count as one each too -- on SQLite, which can
    // describe them. The MySQL family refuses them for an unrelated reason:
    // their schema metadata is utf8mb3 and renders one as a question mark, so
    // such a name could be created and then never read back.
    std::string wider;
    for (int i = 0; i < 64; ++i) {
        wider += "\U0001F600";
    }
    CHECK_EQ(wider.size(), std::size_t{256});
    CHECK(!identifier_problem(wider, Dialect::sqlite).has_value());

    const auto refused = identifier_problem(wider, Dialect::mysql);
    CHECK(refused.has_value());
    if (refused) {
        // Refused for what it holds, not for how long it is.
        CHECK(refused->find("Basic Multilingual Plane") != std::string::npos);
    }
}

TEST(core, an_identifier_that_is_not_utf8_is_refused) {
    // The counting walk skipped continuation bytes without ever asking
    // whether the sequence made sense, so an ill-formed name sailed through
    // validation -- and then MySQL took the CREATE, dropped the offending
    // byte, and stored a shorter name.
    //
    // The model asks for one name, the database has another, and the diff
    // proposes adding one and dropping the other forever. Both are
    // destructive, so ensure_schema refuses the whole diff from then on and
    // the schema cannot be healed at all.
    const std::string B = std::string(1, static_cast<char>(0xE9));

    // "caf" + a lone latin-1 byte: what a name read from a cp1252 file looks
    // like, which is how this reaches a real program on this platform.
    for (const auto d : {Dialect::sqlite, Dialect::mysql, Dialect::mariadb}) {
        const auto problem = identifier_problem("caf" + B, d);
        CHECK(problem.has_value());
        if (problem) {
            CHECK(problem->find("not valid UTF-8") != std::string::npos);
        }
    }

    const auto refused = [](std::string bytes) {
        return identifier_problem(bytes, Dialect::mysql).has_value();
    };

    // A continuation byte with nothing to continue.
    CHECK(refused(std::string(1, static_cast<char>(0x80))));
    CHECK(refused("a" + std::string(1, static_cast<char>(0xBF))));

    // A sequence that runs off the end -- what substr() through the middle of
    // a character leaves behind.
    CHECK(refused(std::string("\xC3", 1)));
    CHECK(refused(std::string("\xE4\xB8", 2)));
    CHECK(refused(std::string("\xF0\x9F\x98", 3)));

    // A lead byte followed by something that is not a continuation.
    CHECK(refused(std::string("\xC3\x41", 2)));

    // Overlong: U+002F spelled in two bytes, the classic way a "/" gets past
    // something that only looks for the one-byte form.
    CHECK(refused(std::string("\xC0\xAF", 2)));
    CHECK(refused(std::string("\xE0\x80\xAF", 3)));

    // A surrogate half, which UTF-8 has no encoding for.
    CHECK(refused(std::string("\xED\xA0\x80", 3)));

    // Past the last code point Unicode defines.
    CHECK(refused(std::string("\xF5\x80\x80\x80", 4)));
    CHECK(refused(std::string("\xFF", 1)));
    CHECK(refused(std::string("\xFE", 1)));

    // And none of this touches names that are genuinely UTF-8.
    CHECK(!identifier_problem("plain", Dialect::mysql).has_value());
    CHECK(!identifier_problem("café", Dialect::mysql).has_value());
    CHECK(!identifier_problem("中文列", Dialect::mysql).has_value());
    CHECK(!identifier_problem("naı̈ve", Dialect::mysql).has_value());
    CHECK(!identifier_problem("\U0001F600", Dialect::sqlite).has_value());
}

TEST(core, an_invalid_byte_is_reported_as_invalid_rather_than_as_a_length) {
    // Order matters for the message. A byte string that is not UTF-8 has no
    // character count worth quoting, and quoting one describes a problem the
    // reader does not have -- they would go and shorten a name whose length
    // was never the issue.
    const auto problem = identifier_problem(std::string(200, static_cast<char>(0xFF)),
                                            Dialect::mysql);
    CHECK(problem.has_value());
    if (problem) {
        CHECK(problem->find("not valid UTF-8") != std::string::npos);
        CHECK(problem->find("limit is") == std::string::npos);
    }

    // A name that is valid and merely too long still says so.
    const auto too_long = identifier_problem(std::string(65, 'a'), Dialect::mysql);
    CHECK(too_long.has_value());
    if (too_long) {
        CHECK(too_long->find("limit is 64") != std::string::npos);
    }
}

// ---------------------------------------------------------------------------
// Generated names
// ---------------------------------------------------------------------------

TEST(core, a_generated_name_that_fits_is_left_alone) {
    const std::string sixty_four(64, 'a');
    CHECK_EQ(generated_identifier(sixty_four, Dialect::mysql), sixty_four);
    CHECK_EQ(generated_identifier("FK_orders_users_user_id", Dialect::sqlite),
             std::string("FK_orders_users_user_id"));
}

TEST(core, a_generated_name_that_does_not_fit_is_shortened_to_fit) {
    // The name a real schema produced, one character over.
    const std::string long_name =
        "FK_status_effect_damage_modifiers_status_effects_status_effect_id";
    CHECK_EQ(long_name.size(), std::size_t{65});

    const auto shortened = generated_identifier(long_name, Dialect::sqlite);
    CHECK_EQ(shortened.size(), std::size_t{64});
    CHECK(!identifier_problem(shortened, Dialect::mysql).has_value());
    CHECK(shortened.starts_with("FK_status_effect_damage_modifiers_status_effects_"));

    // The same every time, or a differ comparing names would see a new one on
    // every run.
    CHECK_EQ(generated_identifier(long_name, Dialect::sqlite), shortened);
}

TEST(core, two_long_generated_names_that_share_a_start_stay_apart) {
    const std::string stem(70, 'x');
    CHECK(generated_identifier(stem + "_one", Dialect::mysql) !=
          generated_identifier(stem + "_two", Dialect::mysql));
}

TEST(core, a_generated_name_is_shortened_between_characters) {
    // Counted and cut by character: 70 two-byte characters come back as 64
    // characters, every one of them whole.
    std::string wide;
    for (int i = 0; i < 70; ++i) {
        wide += "\xC3\xA9";  // e with an acute accent
    }
    const auto shortened = generated_identifier(wide, Dialect::mysql);
    CHECK(!identifier_problem(shortened, Dialect::mysql).has_value());
    CHECK(shortened.size() < wide.size());
}
