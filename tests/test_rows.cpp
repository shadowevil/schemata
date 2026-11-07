// Reads and writes by name without a database: the SQL each engine is sent,
// how a filter lowers, how a prefix is escaped, and what a filter refuses as
// it is built.
//
// What the engines make of it is in rows_roundtrip.h.

#include "harness.h"

#include <algorithm>
#include <barrier>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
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

/// Rows of text, two columns wide, read through the default views: nothing
/// here says `get_text_view()` or `get_blob_view()` for itself.
class TextRows final : public driver::Statement {
public:
    explicit TextRows(std::vector<std::vector<std::string>> rows) : rows_(std::move(rows)) {}

    void               bind_null(int) override {}
    void               bind(int, bool) override {}
    void               bind(int, std::int64_t) override {}
    void               bind(int, std::uint64_t) override {}
    void               bind(int, double) override {}
    void               bind(int, std::string_view) override {}
    void               bind(int, std::span<const std::byte>) override {}
    [[nodiscard]] int  parameter_count() const override { return 0; }
    [[nodiscard]] bool step() override { return ++at_ < rows_.size(); }
    void               reset() override { at_ = npos; }

    [[nodiscard]] int column_count() const override { return 2; }
    [[nodiscard]] std::string column_name(int index) const override {
        return index == 0 ? "a" : "b";
    }
    [[nodiscard]] bool         is_null(int) const override { return false; }
    [[nodiscard]] bool         get_bool(int) const override { return false; }
    [[nodiscard]] std::int64_t get_int64(int) const override { return 0; }
    [[nodiscard]] double       get_double(int) const override { return 0; }
    [[nodiscard]] std::string  get_string(int index) const override {
        return rows_.at(at_).at(static_cast<std::size_t>(index));
    }
    [[nodiscard]] std::vector<std::byte> get_blob(int index) const override {
        const auto text = get_string(index);
        const auto* data = reinterpret_cast<const std::byte*>(text.data());
        return {data, data + text.size()};
    }

private:
    static constexpr std::size_t npos = static_cast<std::size_t>(-1);

    std::vector<std::vector<std::string>> rows_;
    std::size_t                           at_ = npos;
};

/// A connection with no engine behind it, whose every statement is `TextRows`
/// over `rows`: enough for a read by name to run end to end.
class TextConnection final : public driver::Connection {
public:
    [[nodiscard]] Dialect     dialect() const noexcept override { return Dialect::sqlite; }
    [[nodiscard]] std::string server_version() const override { return "fake"; }
    [[nodiscard]] std::unique_ptr<driver::Statement> prepare(std::string_view sql) override {
        prepared.emplace_back(sql);
        return std::make_unique<TextRows>(rows);
    }
    void                       execute(std::string_view) override {}
    [[nodiscard]] std::int64_t affected_rows() const override { return 0; }
    [[nodiscard]] std::int64_t last_insert_id() const override { return 0; }
    void                       savepoint(std::string_view) override {}
    void                       release_savepoint(std::string_view) override {}
    void                       rollback_to(std::string_view) override {}
    [[nodiscard]] bool         is_alive() override { return true; }

    std::vector<std::vector<std::string>> rows;
    std::vector<std::string>              prepared;

protected:
    void do_begin() override {}
    void do_commit() override {}
    void do_rollback() override {}
};

std::vector<std::string> read_by_free_function;

/// A free function, passed to `for_each_row()` by its name.
bool note_first_column(const RowView& row) {
    read_by_free_function.emplace_back(row.get_text(0));
    return true;
}

void note_every_column(const RowView& row) {
    for (std::size_t i = 0; i < row.size(); ++i) {
        read_by_free_function.emplace_back(row.get_text(i));
    }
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

    const std::vector<OrderBy> oldest{OrderBy::asc("at"), OrderBy::desc("id")};
    const auto limited_mysql = detail::delete_rows_sql(Dialect::mysql, "s", "t",
                                                       where::lt("at", 9), oldest, 1000, {});
    CHECK_EQ(limited_mysql.text,
             std::string("DELETE FROM `s`.`t` WHERE `at` < ? ORDER BY `at` ASC, `id` DESC "
                         "LIMIT ?"));
    CHECK_EQ(limited_mysql.params.size(), std::size_t{2});
    CHECK(limited_mysql.params[1] == Value(std::int64_t{1000}));
    CHECK_EQ(detail::delete_rows_sql(Dialect::sqlite, "", "t", where::lt("at", 9), oldest, 5,
                                     {"rowid"})
                 .text,
             std::string(R"(DELETE FROM "t" WHERE "rowid" IN (SELECT "rowid" FROM "t" WHERE )"
                         R"("at" < ? ORDER BY "at" ASC, "id" DESC LIMIT ?))"));
    CHECK_EQ(detail::delete_rows_sql(Dialect::sqlite, "", "t", where::all(), {}, 5, {"a", "b"})
                 .text,
             std::string(R"(DELETE FROM "t" WHERE ("a", "b") IN (SELECT "a", "b" FROM "t" )"
                         R"(LIMIT ?))"));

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

// The default views, for a driver that has none of its own: each lives as long
// as the row, a view of a later column does not move one of an earlier -- the
// slots are sized to the columns at once -- and reading a column again leaves
// its view as it was. Strings past the small-string buffer, so a move or a
// reassignment would free what a view points at.
TEST(core, a_default_view_lives_as_long_as_its_row) {
    const std::string first(64, 'a');
    const std::string second(80, 'b');
    const std::string third(96, 'c');
    TextRows          rows({{first, second}, {third, first}});

    CHECK(rows.step());
    const auto b = rows.get_text_view(1);
    const auto a = rows.get_text_view(0);
    CHECK_EQ(b, std::string_view(second));
    CHECK_EQ(a, std::string_view(first));
    // Read again, as a view and as a copy, the views are as they were.
    CHECK_EQ(rows.get_text_view(1), std::string_view(second));
    CHECK_EQ(rows.get_string(0), first);
    CHECK_EQ(b, std::string_view(second));
    CHECK_EQ(a, std::string_view(first));
    CHECK_EQ(a.data(), rows.get_text_view(0).data());

    const auto bytes_b = rows.get_blob_view(1);
    const auto bytes_a = rows.get_blob_view(0);
    CHECK_EQ(rows.get_blob_view(1).data(), bytes_b.data());
    CHECK_EQ(bytes_a.size(), first.size());
    CHECK_EQ(bytes_b.size(), second.size());
    CHECK(bytes_b[0] == std::byte{'b'});

    // The next row's own.
    CHECK(rows.step());
    CHECK_EQ(rows.get_text_view(0), std::string_view(third));
    CHECK_EQ(rows.get_text_view(1), std::string_view(first));

    // An index outside the columns is refused, not read past the end.
    CHECK_THROWS_AS((void)rows.get_text_view(-1), std::out_of_range);
    CHECK_THROWS_AS((void)rows.get_text_view(2), std::out_of_range);
    CHECK_THROWS_AS((void)rows.get_blob_view(-1), std::out_of_range);
}

// A function named as itself -- a function type, which has no object to point
// at -- reads rows as a lambda does, returning bool or nothing.
TEST(core, for_each_row_takes_a_function_by_its_name) {
    TextConnection db;
    db.rows = {{"x1", "y1"}, {"x2", "y2"}, {"x3", "y3"}};

    read_by_free_function.clear();
    CHECK_EQ(for_each_row(db, "t", {"a", "b"}, {}, {}, note_first_column), std::int64_t{3});
    CHECK_EQ(read_by_free_function.size(), std::size_t{3});
    CHECK_EQ(read_by_free_function[2], std::string("x3"));

    read_by_free_function.clear();
    CHECK_EQ(for_each_row(db, "t", {"a", "b"}, {}, {}, &note_every_column), std::int64_t{3});
    CHECK_EQ(read_by_free_function.size(), std::size_t{6});
    CHECK_EQ(read_by_free_function[5], std::string("y3"));
}

// A filter built up in a loop is one node of N operands, not a tree N deep:
// written as SQL, walked for its columns and freed without recursing N deep.
TEST(core, a_filter_built_in_a_loop_is_one_node) {
    constexpr int terms = 200000;
    {
        RowFilter any;
        for (int i = 0; i < terms; ++i) {
            any = any || where::eq("id", i);
        }
        CHECK(any.node()->op == detail::RowFilterOp::or_);
        CHECK_EQ(any.node()->operand_count, static_cast<std::size_t>(terms));
        const auto sql = detail::filter_sql(any, Dialect::mysql);
        CHECK_EQ(sql.params.size(), static_cast<std::size_t>(terms));
        CHECK(sql.text.starts_with("`id` = ? OR `id` = ? OR "));
        CHECK(sql.params.back() == Value(std::int64_t{terms - 1}));

        RowFilter every;
        for (int i = 0; i < terms; ++i) {
            every = every && where::ne("id", i);
        }
        CHECK_EQ(every.node()->operand_count, static_cast<std::size_t>(terms));
        CHECK_EQ(detail::filter_sql(every, Dialect::sqlite).params.size(),
                 static_cast<std::size_t>(terms));
    }

    // Two filters built from one share nothing they can see: each is its own.
    const auto a    = where::eq("a", 1);
    const auto ab   = a || where::eq("b", 2);
    const auto abc  = ab || where::eq("c", 3);
    const auto abd  = ab || where::eq("d", 4);
    const auto abcd = abc || abd;
    CHECK_EQ(filter(ab), std::string("`a` = ? OR `b` = ?"));
    CHECK_EQ(filter(abc), std::string("`a` = ? OR `b` = ? OR `c` = ?"));
    CHECK_EQ(filter(abd), std::string("`a` = ? OR `b` = ? OR `d` = ?"));
    CHECK_EQ(filter(abcd), std::string("`a` = ? OR `b` = ? OR `c` = ? OR `a` = ? OR `b` = ? "
                                       "OR `d` = ?"));
    CHECK_EQ(filter(abc || abc), std::string("`a` = ? OR `b` = ? OR `c` = ? OR `a` = ? OR "
                                             "`b` = ? OR `c` = ?"));
    CHECK_EQ(filter(abc), std::string("`a` = ? OR `b` = ? OR `c` = ?"));
    // Merged on the right as well, and an operator between them still nests.
    CHECK_EQ(filter(a || (ab && abc)), std::string("`a` = ? OR (`a` = ? OR `b` = ?) AND "
                                                   "(`a` = ? OR `b` = ? OR `c` = ?)"));
    CHECK_EQ(filter(!abc && a),
             std::string("NOT (`a` = ? OR `b` = ? OR `c` = ?) AND `a` = ?"));
}

// A filter combined with an operator node built from itself does not come to
// hold itself: every node is freed once the filters that named it are gone.
TEST(core, a_filter_built_from_itself_is_freed) {
    const auto freed = [](auto build) {
        std::weak_ptr<const detail::RowFilterNode> left;
        std::weak_ptr<const detail::RowFilterNode> built;
        {
            const auto a = where::eq("a", 1) || where::eq("b", 2);
            left         = a.node();
            const auto f = build(a);
            built        = f.node();
            CHECK(!filter(f).empty());
        }
        return left.expired() && built.expired();
    };
    CHECK(freed([](const RowFilter& a) { return a || !a; }));
    CHECK(freed([](const RowFilter& a) { return a || (a && where::eq("z", 3)); }));
    CHECK(freed([](const RowFilter& recent) {
        return recent || (!recent && where::eq("c", 3));
    }));
    CHECK(freed([](const RowFilter& a) { return a || where::eq("c", 3); }));
    // Found however deep it is held.
    CHECK(freed([](const RowFilter& a) {
        return a || (where::eq("z", 3) && (where::eq("y", 4) || !!!a));
    }));
    CHECK_EQ(filter(where::eq("a", 1) || !where::eq("a", 1)),
             std::string("`a` = ? OR NOT (`a` = ?)"));

    // A filter kept from the start of a loop keeps what the loop appended; a
    // node built over it holds only that filter's own operands.
    std::weak_ptr<const detail::RowFilterNode> appended;
    RowFilter                                  negated;
    {
        const RowFilter early = where::eq("id", 0) || where::eq("id", 1);
        {
            RowFilter grown = early;
            for (int i = 2; i < 100; ++i) {
                const auto term = where::eq("id", i);
                appended        = term.node();
                grown           = grown || term;
            }
            CHECK(grown.node()->operands == early.node()->operands);
        }
        CHECK(!appended.expired());
        negated = !early;
    }
    CHECK(appended.expired());
    CHECK_EQ(filter(negated), std::string("NOT (`id` = ? OR `id` = ?)"));

    // A list owns what was appended past its node's count, and the search
    // walks it: two filters each appended into the other's list, in either
    // order, make no cycle.
    for (const bool or_first : {true, false}) {
        std::vector<std::weak_ptr<const detail::RowFilterNode>> nodes;
        {
            const RowFilter n1 = where::eq("a", 1) || where::eq("b", 2);
            const RowFilter p  = where::eq("x", 1) && where::eq("y", 2);
            RowFilter       r;
            RowFilter       q;
            if (or_first) {
                r = n1 || p;
                q = p && !n1;
            } else {
                q = p && !n1;
                r = n1 || p;
            }
            nodes = {n1.node(), p.node(), r.node(), q.node()};
            CHECK_EQ(filter(r), std::string("`a` = ? OR `b` = ? OR `x` = ? AND `y` = ?"));
            CHECK_EQ(filter(q),
                     std::string("`x` = ? AND `y` = ? AND NOT (`a` = ? OR `b` = ?)"));
        }
        CHECK(std::ranges::all_of(nodes, [](const auto& node) { return node.expired(); }));
    }
}

// The same two appends, raced from two threads: each search and the append it
// allows are one step, so neither can miss the edge the other adds.
TEST(core, filters_appended_into_each_other_across_threads_are_freed) {
    constexpr std::size_t  rounds = 2000;
    std::vector<RowFilter> n1(rounds);
    std::vector<RowFilter> p(rounds);
    std::vector<RowFilter> r(rounds);
    std::vector<RowFilter> q(rounds);

    std::vector<std::weak_ptr<const detail::RowFilterNode>> nodes;
    for (std::size_t i = 0; i < rounds; ++i) {
        const auto n = static_cast<std::int64_t>(i);
        n1[i]        = where::eq("a", n) || where::eq("b", n);
        p[i]         = where::eq("x", n) && where::eq("y", n);
        nodes.push_back(n1[i].node());
        nodes.push_back(p[i].node());
    }
    std::barrier sync(2);
    std::thread  other([&] {
        for (std::size_t i = 0; i < rounds; ++i) {
            sync.arrive_and_wait();
            q[i] = p[i] && !n1[i];
        }
    });
    for (std::size_t i = 0; i < rounds; ++i) {
        sync.arrive_and_wait();
        r[i] = n1[i] || p[i];
    }
    other.join();
    for (std::size_t i = 0; i < rounds; ++i) {
        nodes.push_back(r[i].node());
        nodes.push_back(q[i].node());
    }
    CHECK_EQ(filter(r.back()), std::string("`a` = ? OR `b` = ? OR `x` = ? AND `y` = ?"));
    CHECK_EQ(filter(q.back()),
             std::string("`x` = ? AND `y` = ? AND NOT (`a` = ? OR `b` = ?)"));
    n1.clear();
    p.clear();
    r.clear();
    q.clear();
    CHECK(std::ranges::all_of(nodes, [](const auto& node) { return node.expired(); }));
}

// A loop adding an operator node each time -- an AND of two, a NOT -- appends
// it in place as it does a leaf: one node, over the list the loop's first
// filter began, so the loop is linear. Past the search's bound it copies, and
// the filter is the same.
TEST(core, a_loop_adding_operator_nodes_appends_in_place) {
    constexpr int terms = 50000;
    // What each loop builds is freed with it: the first filter, the last,
    // and an operator node the loop added.
    std::vector<std::weak_ptr<const detail::RowFilterNode>> built;
    {
        const RowFilter first = where::eq("a", -1) || where::eq("b", -1);
        RowFilter       any   = first;
        const auto*     list  = any.node()->operands.get();
        for (int i = 0; i < terms; ++i) {
            const RowFilter both = where::eq("a", i) && where::eq("b", i);
            built.push_back(both.node());
            any = any || both;
        }
        CHECK(any.node()->op == detail::RowFilterOp::or_);
        CHECK_EQ(any.node()->operand_count, static_cast<std::size_t>(terms + 2));
        CHECK(any.node()->operands.get() == list);
        CHECK_EQ(params(any), static_cast<std::size_t>(2 * terms + 2));
        built.push_back(first.node());
        built.push_back(any.node());

        const RowFilter start = where::ne("id", -1) && where::ne("id", -2);
        RowFilter       every = start;
        list                  = every.node()->operands.get();
        for (int i = 0; i < terms; ++i) {
            const RowFilter negated = !where::eq("id", i);
            built.push_back(negated.node());
            every = every && negated;
        }
        CHECK(every.node()->op == detail::RowFilterOp::and_);
        CHECK_EQ(every.node()->operand_count, static_cast<std::size_t>(terms + 2));
        CHECK(every.node()->operands.get() == list);
        CHECK(filter(every).ends_with(" AND NOT (`id` = ?)"));
        built.push_back(start.node());
        built.push_back(every.node());
    }
    CHECK(std::ranges::all_of(built, [](const auto& node) { return node.expired(); }));

    // Seventy NOTs deep: more than the search looks at, so copied.
    RowFilter deep = where::eq("d", 1);
    for (int i = 0; i < 70; ++i) {
        deep = !deep;
    }
    const RowFilter base = where::eq("a", 1) || where::eq("b", 2);
    const RowFilter both = base || deep;
    CHECK(both.node()->operands.get() != base.node()->operands.get());
    CHECK_EQ(both.node()->operand_count, std::size_t{3});
    CHECK_EQ(params(both), std::size_t{3});
}

// A statement binding more than the connection takes is refused as it is
// built, naming both numbers, and nothing is prepared.
TEST(core, a_read_binding_past_the_parameter_limit_is_refused) {
    TextConnection db;
    std::vector<std::int64_t> ids(1000);
    for (std::size_t i = 0; i < ids.size(); ++i) {
        ids[i] = static_cast<std::int64_t>(i);
    }
    try {
        (void)select_rows(db, "t", {"a"}, where::in("a", ids));
        CHECK(false);
    } catch (const query_build_error& e) {
        const std::string what = e.what();
        CHECK(what.find("1000") != std::string::npos);
        CHECK(what.find("999") != std::string::npos);
    }
    CHECK_THROWS_AS((void)count_rows(db, "t", where::in("a", ids)), query_build_error);
    CHECK_THROWS_AS((void)delete_rows(db, "t", where::in("a", ids)), query_build_error);
    CHECK(db.prepared.empty());

    // At the limit it goes.
    ids.resize(999);
    (void)select_rows(db, "t", {"a"}, where::in("a", ids));
    CHECK_EQ(db.prepared.size(), std::size_t{1});
}

TEST(core, aggregate_rows_sql_groups_orders_and_binds) {
    const std::vector<RowAggregate> terms{RowAggregate::sum("q"), RowAggregate::count_all(),
                                          RowAggregate::minimum("p"),
                                          RowAggregate::maximum("p"), RowAggregate::count("p")};
    const auto sql = detail::aggregate_rows_sql(Dialect::mysql, "hb", "t", {"a", "b"}, terms,
                                                where::eq("c", "O'Brien"));
    CHECK_EQ(sql.text,
             std::string("SELECT `a`, `b`, SUM(`q`), COUNT(*), MIN(`p`), MAX(`p`), COUNT(`p`) "
                         "FROM `hb`.`t` WHERE `c` = ? GROUP BY `a`, `b` ORDER BY `a` ASC, "
                         "`b` ASC"));
    CHECK_EQ(sql.params.size(), std::size_t{1});

    // Ungrouped: a trailing COUNT(*) tells the engines' row over nothing apart.
    CHECK_EQ(detail::aggregate_rows_sql(Dialect::sqlite, "", "t", {}, {RowAggregate::sum("q")}, {})
                 .text,
             std::string(R"(SELECT SUM("q"), COUNT(*) FROM "t")"));
}

TEST(core, aggregate_rows_refuses_before_any_sql_is_sent) {
    Column id;
    id.name        = "id";
    id.type        = ColumnType::int64;
    id.primary_key = true;
    Column name;
    name.name       = "name";
    name.type       = ColumnType::text;
    name.max_length = 8;
    Column flag;
    flag.name = "flag";
    flag.type = ColumnType::boolean;
    Table table;
    table.name    = "t";
    table.columns = {id, name, flag};
    Model model;
    model.add_table(std::move(table));

    TextConnection db;
    const auto refuses = [&](const std::vector<std::string>&  groups,
                             const std::vector<RowAggregate>& terms,
                             const RowFilter& filter = {}, std::string_view on = "t") {
        CHECK_THROWS_AS((void)aggregate_rows(db, model, on, groups, terms, filter),
                        query_build_error);
    };
    refuses({"nope"}, {RowAggregate::count_all()});                     // unknown group column
    refuses({}, {RowAggregate::maximum("nope")});                       // unknown aggregate column
    refuses({}, {RowAggregate::count_all()}, where::eq("nope", 1));     // unknown filter column
    refuses({"id"}, {RowAggregate::sum("name")});                       // SUM of text
    refuses({"id"}, {RowAggregate::sum("flag")});                       // SUM of a boolean
    refuses({}, {RowAggregate{RowAggregateKind::min, {}}});             // MIN of nothing
    refuses({}, {});                                                    // nothing to read
    refuses({"id", "ID"}, {});                                          // a group named twice
    refuses({"id"}, {RowAggregate::count_all()}, {}, "other");          // the model has no table
    refuses({"id"}, {RowAggregate::count_all()}, {}, "");               // no name at all
    CHECK(db.prepared.empty());
}
