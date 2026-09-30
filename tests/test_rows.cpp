// Reads and writes by name without a database: the SQL each engine is sent,
// how a filter lowers, how a prefix is escaped, and what a filter refuses as
// it is built.
//
// What the engines make of it is in rows_roundtrip.h.

#include "harness.h"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <vector>

#include <schemata/core/error.h>
#include <schemata/driver/driver.h>
#include <schemata/query/rows.h>

using namespace schemata;

namespace {

std::string filter(const RowFilter& f, Dialect dialect = Dialect::mysql) {
    return detail::filter_sql(f, dialect).text;
}

std::size_t params(const RowFilter& f) {
    return detail::filter_sql(f, Dialect::mysql).params.size();
}

} // namespace

TEST(core, a_row_filter_lowers_each_condition) {
    CHECK_EQ(filter(where::eq("a", 1)), std::string("`a` = ?"));
    CHECK_EQ(filter(where::ne("a", 1)), std::string("`a` <> ?"));
    CHECK_EQ(filter(where::lt("a", 1)), std::string("`a` < ?"));
    CHECK_EQ(filter(where::le("a", 1)), std::string("`a` <= ?"));
    CHECK_EQ(filter(where::gt("a", 1)), std::string("`a` > ?"));
    CHECK_EQ(filter(where::ge("a", 1), Dialect::sqlite), std::string(R"("a" >= ?)"));
    CHECK_EQ(filter(where::in("a", {1, 2, 3})), std::string("`a` IN (?, ?, ?)"));
    CHECK_EQ(filter(where::is_null("a")), std::string("`a` IS NULL"));
    CHECK_EQ(filter(where::is_not_null("a")), std::string("`a` IS NOT NULL"));
    CHECK_EQ(filter(where::starts_with("a", "x")), std::string("`a` LIKE ? ESCAPE '!'"));
    CHECK_EQ(filter(where::starts_with("a", "x"), Dialect::sqlite),
             std::string(R"("a" LIKE ? ESCAPE '!')"));

    // Every value bound, none in the text.
    CHECK_EQ(params(where::eq("a", "O'Brien")), std::size_t{1});
    CHECK_EQ(params(where::in("a", {"x", "y"})), std::size_t{2});
    CHECK(detail::filter_sql(where::eq("a", "O'Brien"), Dialect::mysql).params[0] ==
          Value("O'Brien"));

    // A name is quoted, whatever it holds.
    CHECK_EQ(filter(where::eq("we`ird", 1)), std::string("`we``ird` = ?"));
}

TEST(core, a_row_filter_values_take_their_own_types) {
    const auto value = [](const RowFilter& f) {
        return detail::filter_sql(f, Dialect::mysql).params.at(0);
    };
    CHECK(value(where::eq("a", 5)) == Value(std::int64_t{5}));
    CHECK(value(where::eq("a", 5U)) == Value(std::int64_t{5}));
    CHECK(value(where::eq("a", std::numeric_limits<std::uint64_t>::max())) ==
          Value(std::numeric_limits<std::uint64_t>::max()));
    CHECK(value(where::eq("a", 2.5F)) == Value(2.5));
    CHECK(value(where::eq("a", true)) == Value(true));
    CHECK(value(where::eq("a", std::string("s"))) == Value("s"));
    CHECK(value(where::eq("a", Value(std::int64_t{7}))) == Value(std::int64_t{7}));
    // Infinity is a bound like any other; only NaN and NULL are refused.
    CHECK(value(where::lt("a", std::numeric_limits<double>::infinity())) ==
          Value(std::numeric_limits<double>::infinity()));
}

TEST(core, a_row_filter_combines_with_the_precedence_it_says) {
    const auto a = where::eq("a", 1);
    const auto b = where::eq("b", 2);
    const auto c = where::eq("c", 3);

    CHECK_EQ(filter(a && b), std::string("`a` = ? AND `b` = ?"));
    CHECK_EQ(filter(a || b), std::string("`a` = ? OR `b` = ?"));
    CHECK_EQ(filter((a || b) && c), std::string("(`a` = ? OR `b` = ?) AND `c` = ?"));
    CHECK_EQ(filter(a || (b && c)), std::string("`a` = ? OR `b` = ? AND `c` = ?"));
    CHECK_EQ(filter(a && (b && c)), std::string("`a` = ? AND `b` = ? AND `c` = ?"));
    // NOT always takes its operand in parentheses, so HIGH_NOT_PRECEDENCE
    // cannot read `NOT a = ?` as `(NOT a) = ?`.
    CHECK_EQ(filter(!a), std::string("NOT (`a` = ?)"));
    CHECK_EQ(filter(!(a || b)), std::string("NOT (`a` = ? OR `b` = ?)"));
    CHECK_EQ(filter(!!a), std::string("NOT (NOT (`a` = ?))"));
    CHECK_EQ(params((a || b) && c), std::size_t{3});
}

// `IN ()` is a syntax error on every engine: an empty list is the constant it
// means, and negated, its opposite.
TEST(core, an_empty_in_list_matches_no_row) {
    const auto none = where::in("a", std::vector<Value>{});
    CHECK_EQ(filter(none), std::string("1 = 0"));
    CHECK_EQ(filter(!none), std::string("NOT (1 = 0)"));
    CHECK_EQ(filter(none || where::eq("b", 1)), std::string("1 = 0 OR `b` = ?"));
    CHECK_EQ(params(none), std::size_t{0});
    // The column is still checked.
    CHECK_THROWS_AS((void)detail::filter_sql(where::in("", std::vector<Value>{}),
                                             Dialect::mysql),
                    query_build_error);
}

TEST(core, an_empty_filter_and_all_are_told_apart) {
    const RowFilter nothing;
    CHECK(nothing.empty());
    CHECK(filter(nothing).empty());
    CHECK(filter(where::all()).empty());
    CHECK(!where::all().empty());

    // Empty is the identity for both; all for AND.
    const auto a = where::eq("a", 1);
    CHECK_EQ(filter(nothing && a), std::string("`a` = ?"));
    CHECK_EQ(filter(a || nothing), std::string("`a` = ?"));
    CHECK((nothing && nothing).empty());
    CHECK((!nothing).empty());
    CHECK_EQ(filter(where::all() && a), std::string("`a` = ?"));
    CHECK_EQ(filter(a && where::all()), std::string("`a` = ?"));
    CHECK(filter(a || where::all()).empty());
    CHECK(!(a || where::all()).empty());
    CHECK_EQ(filter(!where::all()), std::string("1 = 0"));
    CHECK(filter(!!where::all()).empty());
    CHECK(!(nothing && where::all()).empty());
}

TEST(core, a_row_filter_refuses_what_matches_nothing_by_accident) {
    CHECK_THROWS_AS((void)where::eq("a", Value()), query_build_error);
    CHECK_THROWS_AS((void)where::ne("a", Value(nullptr)), query_build_error);
    CHECK_THROWS_AS((void)where::gt("a", std::numeric_limits<double>::quiet_NaN()),
                    query_build_error);
    CHECK_THROWS_AS((void)where::in("a", std::vector<Value>{Value(std::int64_t{1}), Value()}),
                    query_build_error);

    // A name no identifier can be, when the filter is lowered.
    CHECK_THROWS_AS((void)detail::filter_sql(where::eq("", 1), Dialect::mysql),
                    query_build_error);
    CHECK_THROWS_AS(
        (void)detail::filter_sql(where::is_null(std::string("a\0b", 3)), Dialect::sqlite),
        query_build_error);
}

// Each of the escape, `%` and `_` is escaped by the escape; a backslash is an
// ordinary character, which is why the escape is not one.
TEST(core, a_prefix_is_escaped_for_like) {
    CHECK_EQ(detail::like_escape, '!');
    CHECK_EQ(detail::like_prefix("abc"), std::string("abc%"));
    CHECK_EQ(detail::like_prefix(""), std::string("%"));
    CHECK_EQ(detail::like_prefix("50%"), std::string("50!%%"));
    CHECK_EQ(detail::like_prefix("a_b"), std::string("a!_b%"));
    CHECK_EQ(detail::like_prefix("a!b"), std::string("a!!b%"));
    CHECK_EQ(detail::like_prefix("%_!"), std::string("!%!_!!%"));
    CHECK_EQ(detail::like_prefix("a\\b"), std::string("a\\b%"));
    CHECK_EQ(detail::like_prefix("it's"), std::string("it's%"));

    const auto bound = detail::filter_sql(where::starts_with("a", "5_%"), Dialect::mariadb);
    CHECK(bound.params.at(0) == Value("5!_!%%"));
}

TEST(core, a_read_by_name_is_one_select) {
    CHECK_EQ(detail::select_rows_sql(Dialect::mysql, "", "t", {"a", "b"}, {}, {}, std::nullopt,
                                     0)
                 .text,
             std::string("SELECT `a`, `b` FROM `t`"));

    const auto sql = detail::select_rows_sql(
        Dialect::mysql, "hb_world", "items", {"id", "name"},
        where::eq("owner", 7) && where::starts_with("name", "Sw"),
        {OrderBy::desc("level"), OrderBy::asc("id")}, 10, 20);
    CHECK_EQ(sql.text, std::string("SELECT `id`, `name` FROM `hb_world`.`items` WHERE "
                                   "`owner` = ? AND `name` LIKE ? ESCAPE '!' ORDER BY "
                                   "`level` DESC, `id` ASC LIMIT ? OFFSET ?"));
    CHECK_EQ(sql.params.size(), std::size_t{4});
    CHECK(sql.params[2] == Value(std::int64_t{10}));
    CHECK(sql.params[3] == Value(std::int64_t{20}));

    // An offset alone: each engine's own "no limit".
    const auto sqlite = detail::select_rows_sql(Dialect::sqlite, "", "t", {"a"}, where::all(),
                                                {}, std::nullopt, 5);
    CHECK_EQ(sqlite.text, std::string(R"(SELECT "a" FROM "t" LIMIT ? OFFSET ?)"));
    CHECK(sqlite.params[0] == Value(std::int64_t{-1}));
    const auto mariadb = detail::select_rows_sql(Dialect::mariadb, "", "t", {"a"}, {}, {},
                                                 std::nullopt, 5);
    CHECK(mariadb.params[0] == Value(std::numeric_limits<std::uint64_t>::max()));

    // A limit alone, and one past what a signed 64-bit number holds.
    const auto huge = detail::select_rows_sql(Dialect::sqlite, "", "t", {"a"}, {}, {},
                                              std::numeric_limits<std::size_t>::max(), 0);
    CHECK_EQ(huge.text, std::string(R"(SELECT "a" FROM "t" LIMIT ?)"));
    CHECK(huge.params[0] == Value(std::numeric_limits<std::int64_t>::max()));
}

TEST(core, the_other_reads_and_writes_by_name_are_one_statement_each) {
    const auto a = where::eq("a", 1) && where::eq("b", 2);

    CHECK_EQ(detail::count_rows_sql(Dialect::mysql, "s", "t", a).text,
             std::string("SELECT COUNT(*) FROM `s`.`t` WHERE `a` = ? AND `b` = ?"));
    CHECK_EQ(detail::count_rows_sql(Dialect::sqlite, "", "t", {}).text,
             std::string(R"(SELECT COUNT(*) FROM "t")"));
    CHECK_EQ(detail::max_of_sql(Dialect::mysql, "", "t", "v", where::gt("v", 0)).text,
             std::string("SELECT MAX(`v`) FROM `t` WHERE `v` > ?"));

    const auto update = detail::update_rows_sql(
        Dialect::mariadb, "s", "t", {{"v", Value(std::int64_t{5})}, {"w", Value("x")}}, a);
    CHECK_EQ(update.text,
             std::string("UPDATE `s`.`t` SET `v` = ?, `w` = ? WHERE `a` = ? AND `b` = ?"));
    CHECK_EQ(update.params.size(), std::size_t{4});
    CHECK(update.params[0] == Value(std::int64_t{5}));
    CHECK(update.params[2] == Value(std::int64_t{1}));
    CHECK_EQ(detail::update_rows_sql(Dialect::sqlite, "", "t", {{"v", Value()}}, where::all())
                 .text,
             std::string(R"(UPDATE "t" SET "v" = ?)"));

    CHECK_EQ(detail::delete_rows_sql(Dialect::mysql, "s", "t", where::in("id", {1, 2})).text,
             std::string("DELETE FROM `s`.`t` WHERE `id` IN (?, ?)"));
    CHECK_EQ(detail::delete_rows_sql(Dialect::sqlite, "", "t", where::all()).text,
             std::string(R"(DELETE FROM "t")"));

    CHECK_EQ(detail::insert_row_sql(Dialect::mysql, "s", "t", {"a", "b"}),
             std::string("INSERT INTO `s`.`t` (`a`, `b`) VALUES (?, ?)"));
    CHECK_EQ(detail::insert_row_sql(Dialect::sqlite, "", "t", {}),
             std::string(R"(INSERT INTO "t" DEFAULT VALUES)"));
    CHECK_EQ(detail::insert_row_sql(Dialect::mariadb, "", "t", {}),
             std::string("INSERT INTO `t` () VALUES ()"));
}

TEST(core, only_an_update_is_read_for_the_rows_it_matched) {
    CHECK(driver::is_update("UPDATE t SET a = 1"));
    CHECK(driver::is_update("  /* c */ update t SET a = 1"));
    CHECK(!driver::is_update("INSERT INTO t VALUES (1)"));
    CHECK(!driver::is_update("WITH x AS (SELECT 1) UPDATE t SET a = 1"));
    CHECK(!driver::is_update("SELECT 'UPDATE'"));
}

TEST(core, a_row_set_finds_a_column_by_name) {
    RowSet rows;
    rows.columns = {"id", "Name"};
    CHECK(rows.column_index("name") == std::optional<std::size_t>(1));
    CHECK(rows.column_index("ID") == std::optional<std::size_t>(0));
    CHECK(!rows.column_index("nam").has_value());
}
