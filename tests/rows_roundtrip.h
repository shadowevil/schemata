#pragma once

// Reads and writes by table and column name, run identically against every
// engine.
//
// The SQL each engine is sent is pinned in test_rows.cpp; this is what the
// engines make of it -- the rows read and their types, the counts each write
// reports, the generated keys, and the refusals made before anything is sent.
// What the MySQL family alone does -- another schema, the info line an UPDATE
// is counted from, the index a prefix uses -- is in mysql_family_tests.h.

#include "harness.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <schemata/context/context.h>
#include <schemata/core/error.h>
#include <schemata/driver/driver.h>
#include <schemata/model/entity.h>
#include <schemata/query/query.h>
#include <schemata/query/rows.h>
#include <schemata/schema/manage.h>

namespace sch_test::rows_roundtrip {

/// A table the model holds, keyed by the engine.
struct RowItem {
    std::int64_t               id = 0;
    std::string                name;
    std::int64_t               qty   = 0;
    double                     price = 0;
    std::optional<std::string> note;
};

} // namespace sch_test::rows_roundtrip

template <>
struct schemata::Entity<sch_test::rows_roundtrip::RowItem> {
    static void describe(schemata::EntityBuilder<sch_test::rows_roundtrip::RowItem>& e) {
        e.table("rows_items");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, name).max_length(32);
        SCH_PROP(e, qty);
        SCH_PROP(e, price);
        SCH_PROP(e, note).max_length(64);
    }
};

namespace sch_test::rows_roundtrip {

using OpenFn = std::function<std::unique_ptr<schemata::driver::Connection>()>;
using schemata::Value;
namespace where = schemata::where;

inline const schemata::Model& model() {
    static const schemata::Model instance = [] {
        schemata::Model m;
        m.add<RowItem>();
        return m;
    }();
    return instance;
}

/// A key the engine generates, spelled as each engine spells one.
inline std::string auto_key(schemata::Dialect dialect) {
    return dialect == schemata::Dialect::sqlite ? "INTEGER PRIMARY KEY"
                                                : "BIGINT AUTO_INCREMENT PRIMARY KEY";
}

/// The model's table, holding five rows: ids 1 to 5, qty ten times the id,
/// a note on the even ones.
inline std::unique_ptr<schemata::driver::Connection> open_with_items(const OpenFn& open) {
    auto db = open();
    (void)schemata::ensure_schema(*db, model());
    for (std::int64_t id = 1; id <= 5; ++id) {
        const auto key = schemata::insert_row(
            *db, "rows_items", {"name", "qty", "price", "note"},
            {Value(std::format("item {}", id)), Value(id * 10),
             Value(static_cast<double>(id) / 2),
             id % 2 == 0 ? Value(std::format("note {}", id)) : Value()});
        CHECK(key == std::optional<std::int64_t>(id));
    }
    return db;
}

template <typename E, typename F>
std::string message_of(F&& body) {
    try {
        body();
    } catch (const E& e) {
        return e.what();
    }
    return {};
}

inline std::int64_t scalar(schemata::driver::Connection& db, std::string_view sql) {
    return schemata::rows_from_sql<std::int64_t>(db, sql).front();
}

/// The columns named, in their order, narrowed, sorted and paged.
inline void select_rows_reads_the_columns_named(const OpenFn& open) {
    auto db = open_with_items(open);

    schemata::ReadOptions by_qty;
    by_qty.order_by = {schemata::OrderBy::desc("qty")};
    const auto rows = schemata::select_rows(*db, "rows_items", {"name", "qty"},
                                            where::gt("qty", 20), by_qty);
    CHECK(rows.columns == std::vector<std::string>({"name", "qty"}));
    CHECK_EQ(rows.rows.size(), std::size_t{3});
    CHECK(rows.rows[0][0] == Value("item 5"));
    CHECK(rows.rows[0][1] == Value(std::int64_t{50}));
    CHECK(rows.rows[2][1] == Value(std::int64_t{30}));
    CHECK(rows.column_index("QTY") == std::optional<std::size_t>(1));
    CHECK(!rows.column_index("price").has_value());

    // A page: the second and third of five, by id.
    schemata::ReadOptions page;
    page.order_by = {schemata::OrderBy::asc("id")};
    page.limit    = 2;
    page.offset   = 1;
    const auto second = schemata::select_rows(*db, "rows_items", {"id"}, {}, page);
    CHECK_EQ(second.rows.size(), std::size_t{2});
    CHECK(second.rows[0][0] == Value(std::int64_t{2}));
    CHECK(second.rows[1][0] == Value(std::int64_t{3}));

    // An offset alone skips, and reads the rest.
    schemata::ReadOptions skip;
    skip.order_by = {schemata::OrderBy::asc("id")};
    skip.offset   = 3;
    const auto rest = schemata::select_rows(*db, "rows_items", {"id"}, {}, skip);
    CHECK_EQ(rest.rows.size(), std::size_t{2});
    CHECK(rest.rows[0][0] == Value(std::int64_t{4}));

    // A limit alone.
    schemata::ReadOptions one;
    one.order_by = {schemata::OrderBy::desc("id")};
    one.limit    = 1;
    const auto last = schemata::select_rows(*db, "rows_items", {"id", "note"}, {}, one);
    CHECK_EQ(last.rows.size(), std::size_t{1});
    CHECK(last.rows[0][0] == Value(std::int64_t{5}));
    CHECK(last.rows[0][1].is_null());
}

/// With a model holding the table: every column in the model's order, sorted
/// by the key, typed as the model types them.
inline void select_rows_with_a_model_reads_as_the_model_says(const OpenFn& open) {
    auto db = open_with_items(open);

    const auto all = schemata::select_rows(*db, model(), "rows_items", {});
    CHECK(all.columns ==
          std::vector<std::string>({"id", "name", "qty", "price", "note"}));
    CHECK_EQ(all.rows.size(), std::size_t{5});
    for (std::size_t i = 0; i < all.rows.size(); ++i) {
        CHECK(all.rows[i][0] == Value(static_cast<std::int64_t>(i + 1)));
    }
    CHECK(all.rows[1][3] == Value(1.0));
    CHECK(all.rows[1][4] == Value("note 2"));
    CHECK(all.rows[0][4].is_null());

    // Without a model there is no list to default to.
    const auto unnamed = message_of<schemata::query_build_error>(
        [&] { (void)schemata::select_rows(*db, "rows_items", {}); });
    CHECK(unnamed.find("names no columns") != std::string::npos);

    // A column the model does not map, anywhere in the call.
    CHECK_THROWS_AS(schemata::select_rows(*db, model(), "rows_items", {"nope"}),
                    schemata::query_build_error);
    CHECK_THROWS_AS(schemata::select_rows(*db, model(), "rows_items", {"id"},
                                          where::eq("nope", 1)),
                    schemata::query_build_error);
    schemata::ReadOptions by_nothing;
    by_nothing.order_by = {schemata::OrderBy::asc("nope")};
    CHECK_THROWS_AS(schemata::select_rows(*db, model(), "rows_items", {"id"}, {}, by_nothing),
                    schemata::query_build_error);

    // A column named twice, in any case.
    CHECK_THROWS_AS(schemata::select_rows(*db, "rows_items", {"id", "ID"}),
                    schemata::query_build_error);
}

/// Each condition, and the three ways to combine them.
inline void a_filter_combines_its_conditions(const OpenFn& open) {
    auto       db    = open_with_items(open);
    const auto count = [&](const schemata::RowFilter& filter) {
        return schemata::count_rows(*db, "rows_items", filter);
    };

    CHECK_EQ(count({}), std::int64_t{5});
    CHECK_EQ(count(where::all()), std::int64_t{5});
    CHECK_EQ(count(where::eq("qty", 30)), std::int64_t{1});
    CHECK_EQ(count(where::ne("qty", 30)), std::int64_t{4});
    CHECK_EQ(count(where::lt("qty", 30)), std::int64_t{2});
    CHECK_EQ(count(where::le("qty", 30)), std::int64_t{3});
    CHECK_EQ(count(where::ge("price", 2.0)), std::int64_t{2});
    CHECK_EQ(count(where::eq("name", "item 2")), std::int64_t{1});
    CHECK_EQ(count(where::in("qty", {10, 30, 99})), std::int64_t{2});
    CHECK_EQ(count(where::in("name", std::vector<std::string>{"item 1", "item 4"})),
             std::int64_t{2});
    CHECK_EQ(count(where::is_null("note")), std::int64_t{3});
    CHECK_EQ(count(where::is_not_null("note")), std::int64_t{2});
    CHECK_EQ(count(where::gt("qty", 10) && where::lt("qty", 50)), std::int64_t{3});
    CHECK_EQ(count(where::eq("qty", 10) || where::eq("qty", 50)), std::int64_t{2});
    CHECK_EQ(count((where::eq("qty", 10) || where::eq("qty", 50)) && where::is_null("note")),
             std::int64_t{2});
    CHECK_EQ(count(where::eq("qty", 10) || (where::eq("qty", 40) && where::is_null("note"))),
             std::int64_t{1});

    // No values: no row, and no SQL error. Negated, every row.
    CHECK_EQ(count(where::in("qty", std::vector<Value>{})), std::int64_t{0});
    CHECK_EQ(count(!where::in("qty", std::vector<Value>{})), std::int64_t{5});
    CHECK_EQ(count(!where::all()), std::int64_t{0});

    // SQL's third value: NOT (note = ...) is not true where note is NULL.
    CHECK_EQ(count(!where::eq("note", "note 2")), std::int64_t{1});

    // A comparison with NULL or NaN is refused as it is built.
    CHECK_THROWS_AS((void)where::eq("note", Value()), schemata::query_build_error);
    const std::vector<Value> with_null{Value(std::int64_t{1}), Value()};
    CHECK_THROWS_AS((void)where::in("qty", with_null), schemata::query_build_error);
    CHECK_THROWS_AS((void)where::lt("price", std::numeric_limits<double>::quiet_NaN()),
                    schemata::query_build_error);
}

/// A prefix is taken literally, its wildcards and the escape character too.
inline void starts_with_takes_its_prefix_literally(const OpenFn& open) {
    auto db = open();
    db->execute("CREATE TABLE codes (id INTEGER PRIMARY KEY, code VARCHAR(32))");
    const std::vector<std::string> codes{"50%off", "50xoff", "a_b", "axb", "a!b",
                                         "a!!b", "a\\b", "abc", "b"};
    for (std::size_t i = 0; i < codes.size(); ++i) {
        (void)schemata::insert_row(*db, "codes", {"id", "code"},
                                   {Value(static_cast<std::int64_t>(i + 1)), Value(codes[i])});
    }
    db->execute("INSERT INTO codes (id, code) VALUES (100, NULL)");

    const auto found = [&](std::string_view prefix) {
        schemata::ReadOptions by_id;
        by_id.order_by = {schemata::OrderBy::asc("id")};
        const auto rows = schemata::select_rows(*db, "codes", {"code"},
                                                where::starts_with("code", prefix), by_id);
        std::vector<std::string> out;
        for (const auto& row : rows.rows) {
            out.push_back(row[0].as_text());
        }
        return out;
    };

    CHECK(found("50%") == std::vector<std::string>({"50%off"}));
    CHECK(found("a_") == std::vector<std::string>({"a_b"}));
    CHECK(found("a!") == std::vector<std::string>({"a!b", "a!!b"}));
    CHECK(found("a!!") == std::vector<std::string>({"a!!b"}));
    CHECK(found("a\\") == std::vector<std::string>({"a\\b"}));
    CHECK(found("ab") == std::vector<std::string>({"abc"}));
    CHECK(found("zzz").empty());

    // An empty prefix matches every row that is not NULL.
    CHECK_EQ(found("").size(), codes.size());
    CHECK_EQ(schemata::count_rows(*db, "codes", !where::starts_with("code", "a")),
             std::int64_t{3});
}

/// COUNT and MAX, and MAX over nothing.
inline void count_and_max_read_one_value(const OpenFn& open) {
    auto db = open_with_items(open);

    CHECK_EQ(schemata::count_rows(*db, "rows_items"), std::int64_t{5});
    CHECK(schemata::max_of(*db, "rows_items", "qty") == Value(std::int64_t{50}));
    CHECK(schemata::max_of(*db, "rows_items", "qty", where::lt("qty", 35)) ==
          Value(std::int64_t{30}));
    CHECK(schemata::max_of(*db, "rows_items", "name") == Value("item 5"));
    CHECK(schemata::max_of(*db, model(), "rows_items", "price") == Value(2.5));

    // No row matched, and every row matched holding NULL: both NULL.
    CHECK(schemata::max_of(*db, "rows_items", "qty", where::gt("qty", 1000)).is_null());
    CHECK(schemata::max_of(*db, "rows_items", "note", where::is_null("note")).is_null());
    CHECK_EQ(schemata::count_rows(*db, "rows_items", where::gt("qty", 1000)), std::int64_t{0});
}

/// The generated key, where there is one: generated, written explicitly, and
/// none for a table without one.
inline void insert_row_returns_the_generated_key(const OpenFn& open) {
    auto       db      = open();
    const auto dialect = db->dialect();
    db->execute(std::format("CREATE TABLE gen (id {}, label VARCHAR(32))", auto_key(dialect)));
    db->execute("CREATE TABLE plain (code VARCHAR(16) PRIMARY KEY, label VARCHAR(32))");

    const auto first = schemata::insert_row(*db, "gen", {"label"}, {Value("a")});
    CHECK(first.has_value());
    const auto second = schemata::insert_row(*db, "gen", {"label"}, {Value("b")});
    CHECK(second == std::optional<std::int64_t>(*first + 1));

    // Written explicitly: that value, which is the row's key.
    CHECK(schemata::insert_row(*db, "gen", {"id", "label"}, {Value(std::int64_t{100}),
                                                             Value("c")}) ==
          std::optional<std::int64_t>(100));
    // Written as NULL: generated.
    CHECK(schemata::insert_row(*db, "gen", {"id", "label"}, {Value(), Value("d")}) ==
          std::optional<std::int64_t>(101));
    // A row of defaults.
    CHECK(schemata::insert_row(*db, "gen", {}, {}) == std::optional<std::int64_t>(102));
    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM gen WHERE label IS NULL"), std::int64_t{1});

    // No key to generate: nothing, though the row is there.
    CHECK(!schemata::insert_row(*db, "plain", {"code", "label"}, {Value("k1"), Value("x")})
               .has_value());
    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM plain"), std::int64_t{1});

    // The model's identity key, with no question to the engine.
    (void)schemata::ensure_schema(*db, model());
    CHECK(schemata::insert_row(*db, model(), "rows_items", {"name", "qty", "price"},
                               {Value("m"), Value(std::int64_t{1}), Value(1.5)}) ==
          std::optional<std::int64_t>(1));

    // Refused before anything is sent.
    CHECK_THROWS_AS(schemata::insert_row(*db, "plain", {"code", "label"}, {Value("k2")}),
                    schemata::query_build_error);
    CHECK_THROWS_AS(schemata::insert_row(*db, "plain", {"code", "CODE"},
                                         {Value("k2"), Value("k3")}),
                    schemata::query_build_error);
    CHECK_THROWS_AS(schemata::insert_row(*db, "gen", {"label"},
                                         {Value(std::numeric_limits<double>::infinity())}),
                    schemata::query_build_error);
    CHECK_THROWS_AS(schemata::insert_row(*db, model(), "rows_items", {"nope"}, {Value("x")}),
                    schemata::query_build_error);
    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM plain"), std::int64_t{1});

    // A constraint the engine enforces is the engine's error.
    CHECK_THROWS_AS(schemata::insert_row(*db, "plain", {"code"}, {Value("k1")}),
                    schemata::unique_violation);
}

/// An UPDATE counts the rows its filter matched, a row already holding the
/// values among them (the pilot's case).
inline void update_rows_counts_the_rows_matched(const OpenFn& open) {
    auto db = open();
    db->execute("CREATE TABLE pairs (a BIGINT, b BIGINT, v BIGINT, w VARCHAR(8))");
    for (std::int64_t i = 1; i <= 3; ++i) {
        (void)schemata::insert_row(*db, "pairs", {"a", "b", "v", "w"},
                                   {Value(i), Value(i * 10), Value(i), Value("x")});
    }

    const auto both = where::eq("a", 2) && where::eq("b", 20);
    // Already holding the values: matched, not changed.
    CHECK_EQ(schemata::update_rows(*db, "pairs", {{"v", Value(std::int64_t{2})}}, both),
             std::int64_t{1});
    // Changed.
    CHECK_EQ(schemata::update_rows(*db, "pairs",
                                   {{"v", Value(std::int64_t{7})}, {"w", Value("y")}}, both),
             std::int64_t{1});
    CHECK_EQ(scalar(*db, "SELECT v FROM pairs WHERE a = 2"), std::int64_t{7});
    // Nothing matched.
    CHECK_EQ(schemata::update_rows(*db, "pairs", {{"v", Value(std::int64_t{0})}},
                                   where::eq("a", 9)),
             std::int64_t{0});
    // Every row, one of them unchanged.
    CHECK_EQ(schemata::update_rows(*db, "pairs", {{"w", Value("y")}}, where::all()),
             std::int64_t{3});
    CHECK_EQ(schemata::update_rows(*db, "pairs", {{"w", Value("y")}}, where::all()),
             std::int64_t{3});

    // What an UPDATE did not write is counted as it was: another statement
    // after it reports its own.
    (void)schemata::insert_row(*db, "pairs", {"a"}, {Value(std::int64_t{4})});
    CHECK_EQ(db->matched_rows(), db->affected_rows());

    // Refused: nothing assigned, a column assigned twice.
    CHECK_THROWS_AS(schemata::update_rows(*db, "pairs", {}, where::all()),
                    schemata::query_build_error);
    CHECK_THROWS_AS(schemata::update_rows(*db, "pairs",
                                          {{"v", Value(std::int64_t{1})},
                                           {"V", Value(std::int64_t{2})}},
                                          where::all()),
                    schemata::query_build_error);
}

/// A DELETE counts the rows of its own table, not those a cascade takes.
inline void delete_rows_counts_its_own_table(const OpenFn& open) {
    auto db = open();
    db->execute("CREATE TABLE parents (id BIGINT PRIMARY KEY, name VARCHAR(8))");
    db->execute("CREATE TABLE children (id BIGINT PRIMARY KEY, parent_id BIGINT NOT NULL, "
                "FOREIGN KEY (parent_id) REFERENCES parents (id) ON DELETE CASCADE)");
    for (std::int64_t id = 1; id <= 3; ++id) {
        (void)schemata::insert_row(*db, "parents", {"id", "name"},
                                   {Value(id), Value(std::format("p{}", id))});
    }
    for (std::int64_t id = 1; id <= 4; ++id) {
        (void)schemata::insert_row(*db, "children", {"id", "parent_id"},
                                   {Value(id), Value(id <= 2 ? std::int64_t{1} : id - 1)});
    }

    // Parent 1 and its two children go; one row counted.
    CHECK_EQ(schemata::delete_rows(*db, "parents", where::eq("id", 1)), std::int64_t{1});
    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM children"), std::int64_t{2});
    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM parents"), std::int64_t{2});

    CHECK_EQ(schemata::delete_rows(*db, "parents", where::eq("id", 99)), std::int64_t{0});
    CHECK_EQ(schemata::delete_rows(*db, "children", where::in("id", {3, 4})), std::int64_t{2});
    CHECK_EQ(schemata::delete_rows(*db, "parents", where::all()), std::int64_t{2});
    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM parents"), std::int64_t{0});
}

/// `chat (id, sent_at, room)` holding `rows` rows: sent_at the id reversed,
/// so the oldest row is the highest id and an order on the key is not the
/// order on sent_at; room the id mod 3.
inline void fill_chat(schemata::driver::Connection& db, std::int64_t rows) {
    db.execute("CREATE TABLE chat (id BIGINT PRIMARY KEY, sent_at BIGINT NOT NULL, "
               "room BIGINT NOT NULL)");
    for (std::int64_t first = 1; first <= rows; first += 500) {
        std::string sql = "INSERT INTO chat (id, sent_at, room) VALUES ";
        for (std::int64_t id = first; id < first + 500 && id <= rows; ++id) {
            sql += std::format("{}({}, {}, {})", id == first ? "" : ", ", id, rows + 1 - id,
                               id % 3);
        }
        db.execute(sql);
    }
}

/// A limited delete purges in bounded batches: 10,000 expired rows at 1,000
/// a call is ten calls of 1,000, then 0, the oldest first, the rest untouched.
inline void a_limited_delete_purges_in_batches(const OpenFn& open) {
    using schemata::OrderBy;
    auto db = open();
    fill_chat(*db, 12000);
    // sent_at 1..12000; expired is sent_at <= 10000.
    const auto expired = where::le("sent_at", 10000);
    const schemata::DeleteLimit batch{1000, {OrderBy::asc("sent_at")}};

    for (int call = 1; call <= 10; ++call) {
        CHECK_EQ(schemata::delete_rows(*db, "chat", expired, batch), std::int64_t{1000});
        // The oldest went first: what is left of the expired starts after them.
        CHECK_EQ(scalar(*db, "SELECT MIN(sent_at) FROM chat"),
                 std::int64_t{call * 1000 + 1});
    }
    CHECK_EQ(schemata::delete_rows(*db, "chat", expired, batch), std::int64_t{0});
    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM chat"), std::int64_t{2000});
    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM chat WHERE sent_at <= 10000"), std::int64_t{0});
}

/// Descending and several-column orders, a limit beyond the matches,
/// where::all() with a limit, and the refusals.
inline void a_limited_delete_orders_and_refuses(const OpenFn& open) {
    using schemata::OrderBy;
    auto db = open();
    fill_chat(*db, 30);

    // Newest first: sent_at 30, 29, 28.
    CHECK_EQ(schemata::delete_rows(*db, "chat", where::all(), schemata::DeleteLimit{3, {OrderBy::desc("sent_at")}}),
             std::int64_t{3});
    CHECK_EQ(scalar(*db, "SELECT MAX(sent_at) FROM chat"), std::int64_t{27});
    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM chat"), std::int64_t{27});

    // Room 0 first, then the oldest within it: ids 30, 27 (sent_at 1, 4).
    CHECK_EQ(schemata::delete_rows(*db, "chat", where::all(), schemata::DeleteLimit{2, {OrderBy::asc("room"), OrderBy::asc("sent_at")}}),
             std::int64_t{2});
    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM chat WHERE id IN (30, 27)"), std::int64_t{0});
    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM chat WHERE id = 24"), std::int64_t{1});

    // More than match: the matches, then 0. No order: any rows, counted right.
    CHECK_EQ(schemata::delete_rows(*db, "chat", where::eq("room", 1), schemata::DeleteLimit{1000}), std::int64_t{9});
    CHECK_EQ(schemata::delete_rows(*db, "chat", where::eq("room", 1), schemata::DeleteLimit{1000}), std::int64_t{0});
    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM chat"), std::int64_t{16});

    const auto zero = message_of<schemata::query_build_error>(
        [&] { (void)schemata::delete_rows(*db, "chat", where::all(), schemata::DeleteLimit{0}); });
    CHECK(zero.find("limit of 0") != std::string::npos);
    CHECK_THROWS_AS(schemata::delete_rows(*db, "chat", schemata::RowFilter{}, schemata::DeleteLimit{5}),
                    schemata::query_build_error);
    CHECK_THROWS_AS(
        schemata::delete_rows(*db, model(), "rows_items", where::all(), schemata::DeleteLimit{5, {OrderBy::asc("nope")}}),
        schemata::query_build_error);
    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM chat"), std::int64_t{16});

    // Without a model, an order column the table lacks: the server names it;
    // SQLite, which would read "nope" as a string and so order by nothing, is
    // refused by the library from the table's own columns. Nothing deleted.
    const auto unknown_order = [&] {
        (void)schemata::delete_rows(*db, "chat", where::all(),
                                    schemata::DeleteLimit{5, {OrderBy::asc("nope")}});
    };
    if (db->dialect() == schemata::Dialect::sqlite) {
        CHECK(message_of<schemata::query_build_error>(unknown_order).find("'nope'") !=
              std::string::npos);
    } else {
        CHECK_THROWS_AS(unknown_order(), schemata::database_error);
    }
    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM chat"), std::int64_t{16});

    // The old overloads still take a braced target.
    CHECK_EQ(schemata::delete_rows(*db, "chat", where::eq("id", 1), {}), std::int64_t{0});

    // Every row, a few at a time.
    std::int64_t calls = 0;
    while (schemata::delete_rows(*db, "chat", where::all(), schemata::DeleteLimit{5}) > 0) {
        ++calls;
    }
    CHECK_EQ(calls, std::int64_t{4});
    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM chat"), std::int64_t{0});
}

/// With a model and no order, the key ascending; through a Context too.
inline void a_limited_delete_with_a_model_takes_the_key_order(const OpenFn& open) {
    auto db = open_with_items(open);
    CHECK_EQ(schemata::delete_rows(*db, model(), "rows_items", where::gt("qty", 0), schemata::DeleteLimit{2}),
             std::int64_t{2});
    CHECK_EQ(scalar(*db, "SELECT MIN(id) FROM rows_items"), std::int64_t{3});

    schemata::Context ctx(*db, model());
    CHECK_EQ(ctx.delete_rows("rows_items", where::all(), schemata::DeleteLimit{1, {schemata::OrderBy::desc("id")}}),
             std::int64_t{1});
    CHECK_EQ(scalar(*db, "SELECT MAX(id) FROM rows_items"), std::int64_t{4});
}

/// A write given no condition is refused, nothing sent; `where::all()` is
/// how to say every row.
inline void a_write_refuses_an_empty_filter(const OpenFn& open) {
    auto db = open_with_items(open);

    // A filter built up from a list that turned out empty.
    const std::vector<std::int64_t> ids;
    schemata::RowFilter             built;
    for (const auto id : ids) {
        built = built && where::eq("id", id);
    }
    CHECK(built.empty());
    CHECK((built && schemata::RowFilter{}).empty());
    CHECK((!built).empty());

    const auto refused = message_of<schemata::query_build_error>([&] {
        (void)schemata::update_rows(*db, "rows_items", {{"qty", Value(std::int64_t{0})}},
                                    built);
    });
    CHECK(refused.find("where::all()") != std::string::npos);
    CHECK_THROWS_AS(schemata::delete_rows(*db, "rows_items", built),
                    schemata::query_build_error);
    CHECK_THROWS_AS(schemata::delete_rows(*db, model(), "rows_items", {}),
                    schemata::query_build_error);
    CHECK_EQ(schemata::count_rows(*db, "rows_items", where::eq("qty", 0)), std::int64_t{0});
    CHECK_EQ(schemata::count_rows(*db, "rows_items"), std::int64_t{5});

    // A condition combined with nothing is that condition.
    CHECK_EQ(schemata::delete_rows(*db, "rows_items", built && where::eq("id", 5)),
             std::int64_t{1});
    CHECK_EQ(schemata::count_rows(*db, "rows_items"), std::int64_t{4});
}

/// A name no identifier can be, wherever the call takes one: the caller's
/// mistake, so a query_build_error, before anything is sent.
inline void a_name_no_identifier_can_be_is_refused(const OpenFn& open) {
    auto db = open_with_items(open);
    using schemata::query_build_error;

    CHECK_THROWS_AS(schemata::select_rows(*db, "", {"id"}), query_build_error);
    CHECK_THROWS_AS(schemata::select_rows(*db, std::string("rows\0items", 10), {"id"}),
                    query_build_error);
    CHECK_THROWS_AS(schemata::select_rows(*db, "rows_items", {""}), query_build_error);
    CHECK_THROWS_AS(schemata::select_rows(*db, "rows_items", {"id"}, where::eq("", 1)),
                    query_build_error);
    CHECK_THROWS_AS(schemata::count_rows(*db, "rows_items",
                                         where::is_null(std::string("n\0te", 4))),
                    query_build_error);
    schemata::ReadOptions by_nothing;
    by_nothing.order_by = {schemata::OrderBy::asc("")};
    CHECK_THROWS_AS(schemata::select_rows(*db, "rows_items", {"id"}, {}, by_nothing),
                    query_build_error);
    CHECK_THROWS_AS(schemata::max_of(*db, "rows_items", ""), query_build_error);
    CHECK_THROWS_AS(schemata::insert_row(*db, "rows_items", {""}, {Value("x")}),
                    query_build_error);
    CHECK_THROWS_AS(schemata::update_rows(*db, "rows_items", {{"", Value("x")}}, where::all()),
                    query_build_error);
    CHECK_THROWS_AS(schemata::delete_rows(*db, "rows_items", where::starts_with("", "x")),
                    query_build_error);

    // A target schema: on SQLite any at all, `main` included.
    if (db->dialect() == schemata::Dialect::sqlite) {
        schemata::ReadOptions in_main;
        in_main.schema = "main";
        CHECK_THROWS_AS(schemata::select_rows(*db, "rows_items", {"id"}, {}, in_main),
                        schemata::schema_error);
        schemata::TableTarget main_target;
        main_target.schema = "main";
        CHECK_THROWS_AS(schemata::delete_rows(*db, "rows_items", where::all(), main_target),
                        schemata::schema_error);
    }
    schemata::TableTarget nul_schema;
    nul_schema.schema = std::string("hb\0world", 8);
    CHECK_THROWS_AS(schemata::count_rows(*db, "rows_items", {}, nul_schema),
                    schemata::schema_error);
    CHECK_EQ(schemata::count_rows(*db, "rows_items"), std::int64_t{5});
}

/// One row at a time, read in place; stopped by the callback.
inline void for_each_row_reads_in_place_and_stops_when_told(const OpenFn& open) {
    auto db = open_with_items(open);

    schemata::ReadOptions by_id;
    by_id.order_by = {schemata::OrderBy::asc("id")};

    std::vector<std::string> names;
    std::int64_t             total = 0;
    const auto               read  = schemata::for_each_row(
        *db, "rows_items", {"id", "name", "qty", "note"}, {}, by_id,
        [&](const schemata::RowView& row) {
            CHECK_EQ(row.size(), std::size_t{4});
            names.emplace_back(row.get_text(1));
            total += row.get_int64(2);
            CHECK_EQ(row.is_null(3), row.get_int64(0) % 2 == 1);
            CHECK(row.get_value(0) == Value(row.get_int64(0)));
        });
    CHECK_EQ(read, std::int64_t{5});
    CHECK_EQ(names.size(), std::size_t{5});
    CHECK_EQ(names[4], std::string("item 5"));
    CHECK_EQ(total, std::int64_t{150});

    // False stops it: the row it stopped at is counted, none after it read.
    int        calls   = 0;
    const auto stopped = schemata::for_each_row(
        *db, "rows_items", {"id"}, where::gt("qty", 10), by_id,
        [&](const schemata::RowView& row) {
            ++calls;
            return row.get_int64(0) < 3;
        });
    CHECK_EQ(stopped, std::int64_t{2});
    CHECK_EQ(calls, 2);

    // Positions by name, found once; a position past the end is refused.
    (void)schemata::for_each_row(*db, model(), "rows_items", {}, where::eq("id", 2), by_id,
                                 [&](const schemata::RowView& row) {
                                     const auto price = row.column_index("PRICE");
                                     CHECK(price.has_value());
                                     CHECK(row.get_value(*price) == Value(1.0));
                                     CHECK_EQ(row.get_text(*row.column_index("note")),
                                              std::string_view("note 2"));
                                     CHECK_THROWS_AS((void)row.is_null(row.size()),
                                                     std::out_of_range);
                                     return true;
                                 });

    // The statement is back in the cache for the next call.
    schemata::driver::StatementCacheOptions cache;
    cache.max_statements = 8;
    db->set_statement_cache(cache);
    const auto count_ids = [&] {
        return schemata::for_each_row(*db, "rows_items", {"id"}, {}, by_id,
                                      [](const schemata::RowView&) {});
    };
    CHECK_EQ(count_ids(), std::int64_t{5});
    const auto kept = db->cached_statements();
    CHECK(kept >= std::size_t{1});
    CHECK_EQ(count_ids(), std::int64_t{5});
    CHECK_EQ(db->cached_statements(), kept);

    // An exception from the callback goes on out.
    CHECK_THROWS_AS(schemata::for_each_row(*db, "rows_items", {"id"}, {}, by_id,
                                           [](const schemata::RowView&) -> bool {
                                               throw std::runtime_error("stop");
                                           }),
                    std::runtime_error);
    CHECK_EQ(count_ids(), std::int64_t{5});
}

/// A text view is the row's own text: several held side by side are each
/// right, a number column's is its digits, and the next row's are the next
/// row's -- through a statement from the cache as from prepare().
inline void a_text_view_is_the_rows_own_text(const OpenFn& open) {
    auto db = open();
    db->execute("CREATE TABLE views (id BIGINT PRIMARY KEY, a TEXT, b VARCHAR(40), "
                "n BIGINT, x DOUBLE, bin BLOB)");
    const std::string long_text(3000, 'z');
    (void)schemata::insert_row(
        *db, "views", {"id", "a", "b", "n", "x", "bin"},
        {Value(std::int64_t{1}), Value("first a"), Value("first b"), Value(std::int64_t{-42}),
         Value(0.5), Value(schemata::Blob{std::byte{1}, std::byte{0}, std::byte{2}})});
    (void)schemata::insert_row(*db, "views", {"id", "a", "b", "n"},
                               {Value(std::int64_t{2}), Value(long_text), Value(""), Value()});

    for (const bool cached : {false, true}) {
        schemata::driver::StatementCacheOptions cache;
        cache.max_statements = cached ? 4 : 0;
        db->set_statement_cache(cache);

        auto stmt = db->prepare_cached("SELECT a, b, n, x, bin FROM views ORDER BY id");
        CHECK(stmt->step());
        const auto a = stmt->get_text_view(0);
        const auto b = stmt->get_text_view(1);
        const auto n = stmt->get_text_view(2);
        CHECK_EQ(a, std::string_view("first a"));
        CHECK_EQ(b, std::string_view("first b"));
        CHECK_EQ(n, std::string_view("-42"));
        // Read again, as anything, the views are as they were.
        CHECK_EQ(stmt->get_string(0), std::string("first a"));
        CHECK_EQ(stmt->get_int64(2), std::int64_t{-42});
        CHECK_EQ(a, std::string_view("first a"));
        CHECK_EQ(n, std::string_view("-42"));
        const auto bin = stmt->get_blob_view(4);
        CHECK_EQ(bin.size(), std::size_t{3});
        CHECK(bin[1] == std::byte{0} && bin[2] == std::byte{2});
        CHECK(stmt->cell_kind(0) == schemata::driver::CellKind::text);
        CHECK(stmt->cell_kind(2) == schemata::driver::CellKind::integer);
        CHECK(stmt->cell_kind(3) == schemata::driver::CellKind::real);
        CHECK(stmt->cell_kind(4) == schemata::driver::CellKind::blob);

        // The next row: its own text, a long one, an empty one, and NULLs.
        CHECK(stmt->step());
        CHECK_EQ(stmt->get_text_view(0), std::string_view(long_text));
        CHECK(stmt->get_text_view(1).empty());
        CHECK(!stmt->is_null(1));
        CHECK(stmt->get_text_view(2).empty());
        CHECK(stmt->is_null(2));
        CHECK(stmt->cell_kind(2) == schemata::driver::CellKind::null);
        CHECK(stmt->get_blob_view(4).empty());
        CHECK(!stmt->step());
    }
}

/// A view is as good after the column is read again as before: a number whose
/// text is longer than a small string's -- a 20-digit BIGINT, a DOUBLE of 19
/// digits -- read as a view twice in one row, and a BLOB read as bytes and
/// then as text, which SQLite terminates, in either order.
inline void a_view_outlives_a_second_read_of_its_column(const OpenFn& open) {
    auto db = open();
    db->execute("CREATE TABLE long_views (id BIGINT PRIMARY KEY, n BIGINT, x DOUBLE, "
                "bin BLOB)");
    const schemata::Blob bytes(40, std::byte{'q'});
    (void)schemata::insert_row(*db, "long_views", {"id", "n", "x", "bin"},
                               {Value(std::int64_t{1}),
                                Value(std::numeric_limits<std::int64_t>::min()),
                                Value(0.1 + 0.2), Value(bytes)});

    const std::string n_text = std::to_string(std::numeric_limits<std::int64_t>::min());
    for (const bool cached : {false, true}) {
        schemata::driver::StatementCacheOptions cache;
        cache.max_statements = cached ? 4 : 0;
        db->set_statement_cache(cache);

        auto stmt = db->prepare_cached("SELECT n, x, bin FROM long_views");
        CHECK(stmt->step());
        const auto n = stmt->get_text_view(0);
        const auto x = stmt->get_text_view(1);
        CHECK_EQ(n, std::string_view(n_text));
        // SQLite writes a REAL as text in fewer digits.
        CHECK(db->dialect() == schemata::Dialect::sqlite ||
              x == std::string_view("0.30000000000000004"));
        const std::string x_text(x);
        const auto        n_again = stmt->get_text_view(0);
        const auto        x_again = stmt->get_text_view(1);
        CHECK_EQ(n_again, n);
        CHECK_EQ(x_again, x);
        // The first views, as they were: not left pointing at a freed buffer.
        CHECK_EQ(n, std::string_view(n_text));
        CHECK_EQ(x, std::string_view(x_text));
        CHECK_EQ(stmt->get_string(0), n_text);
        CHECK_EQ(n, std::string_view(n_text));

        const auto blob = stmt->get_blob_view(2);
        const auto text = stmt->get_text_view(2);
        CHECK_EQ(blob.size(), bytes.size());
        CHECK_EQ(text, std::string_view(std::string(40, 'q')));
        CHECK(std::equal(blob.begin(), blob.end(), bytes.begin(), bytes.end()));
        CHECK_EQ(stmt->get_string(2), std::string(40, 'q'));
        CHECK(std::equal(blob.begin(), blob.end(), bytes.begin(), bytes.end()));
        // Read as text, it is still bytes: what the row held, not what the
        // read made of it.
        CHECK(stmt->cell_kind(2) == schemata::driver::CellKind::blob);
        CHECK(!stmt->is_null(2));
        CHECK(!stmt->step());
    }
}

/// The Context forwarders reach the same calls, with the Context's model.
inline void a_context_reads_and_writes_by_name(const OpenFn& open) {
    auto              db = open_with_items(open);
    schemata::Context ctx(*db, model());

    const auto all = ctx.select_rows("rows_items");
    CHECK_EQ(all.columns.size(), std::size_t{5});
    CHECK_EQ(all.rows.size(), std::size_t{5});
    CHECK_EQ(ctx.count_rows("rows_items", where::is_null("note")), std::int64_t{3});
    CHECK(ctx.max_of("rows_items", "id") == Value(std::int64_t{5}));
    const auto total = ctx.aggregate_rows("rows_items", {}, {schemata::RowAggregate::sum("qty")});
    CHECK_EQ(total.rows.size(), std::size_t{1});
    CHECK(total.rows.front().front() == Value(std::int64_t{150}));
    CHECK(ctx.insert_row("rows_items", {"name", "qty", "price"},
                         {Value("six"), Value(std::int64_t{60}), Value(3.0)}) ==
          std::optional<std::int64_t>(6));
    CHECK_EQ(ctx.update_rows("rows_items", {{"note", Value("n")}}, where::ge("id", 5)),
             std::int64_t{2});
    std::int64_t seen = 0;
    CHECK_EQ(ctx.for_each_row("rows_items", {"id"}, where::eq("note", "n"), {},
                              [&](const schemata::RowView&) { ++seen; }),
             std::int64_t{2});
    CHECK_EQ(seen, std::int64_t{2});
    CHECK_EQ(ctx.delete_rows("rows_items", where::eq("note", "n")), std::int64_t{2});
    CHECK_EQ(ctx.count_rows("rows_items"), std::int64_t{4});
}

/// `rows_sales`, a table no entity maps, built with `Model::add_table`.
inline const schemata::Model& sales_model() {
    static const schemata::Model instance = [] {
        const auto column = [](std::string name, schemata::ColumnType type, bool nullable,
                               int length) {
            schemata::Column c;
            c.name     = std::move(name);
            c.type     = type;
            c.nullable = nullable;
            if (length != 0) {
                c.max_length = length;
            }
            return c;
        };
        auto id        = column("id", schemata::ColumnType::int64, false, 0);
        id.primary_key = true;
        schemata::Table table;
        table.name    = "rows_sales";
        table.columns = {id,
                         column("region", schemata::ColumnType::text, false, 16),
                         column("shop", schemata::ColumnType::text, false, 16),
                         column("quantity", schemata::ColumnType::int32, false, 0),
                         column("price", schemata::ColumnType::real, false, 0),
                         column("label", schemata::ColumnType::text, true, 16)};
        schemata::Model m;
        m.add_table(std::move(table));
        return m;
    }();
    return instance;
}

/// `rows_sales` holding six rows, and the target naming the table's schema
/// outright where the engine takes one: on the MySQL family the connection's
/// own database, so the statement is schema-qualified; on SQLite, which
/// refuses a target schema, none.
inline std::unique_ptr<schemata::driver::Connection> open_with_sales(
    const OpenFn& open, schemata::TableTarget& target) {
    auto db = open();
    (void)schemata::ensure_schema(*db, sales_model());
    if (db->dialect() != schemata::Dialect::sqlite) {
        target.schema = schemata::rows_from_sql<std::string>(*db, "SELECT DATABASE()").front();
    }
    struct Sale {
        std::int64_t     id;
        const char*      region;
        const char*      shop;
        std::int64_t     quantity;
        double           price;
        const char*      label;
    };
    const Sale sales[] = {{1, "north", "a", 3, 1.5, "x"},   {2, "north", "a", 4, 2.0, nullptr},
                          {3, "north", "b", 5, 0.5, "z"},   {4, "south", "a", 7, 1.0, "p"},
                          {5, "south", "a", 10, 0.25, "q"}, {6, "south", "b", 100, 9.0, "r"}};
    for (const Sale& sale : sales) {
        (void)schemata::insert_row(
            *db, sales_model(), "rows_sales",
            {"id", "region", "shop", "quantity", "price", "label"},
            {Value(sale.id), Value(sale.region), Value(sale.shop), Value(sale.quantity),
             Value(sale.price), sale.label != nullptr ? Value(sale.label) : Value()},
            target);
    }
    return db;
}

/// SUM grouped by two columns, narrowed by a filter, on a schema-qualified
/// table: one row per group, the group columns then the sum, the sum an
/// int64, in the groups' order.
inline void aggregate_rows_sums_per_group(const OpenFn& open) {
    schemata::TableTarget target;
    auto                  db = open_with_sales(open, target);
    using schemata::RowAggregate;

    const auto set = schemata::aggregate_rows(*db, sales_model(), "rows_sales",
                                              {"region", "shop"},
                                              {RowAggregate::sum("quantity")},
                                              where::lt("quantity", 50), target);
    CHECK((set.columns == std::vector<std::string>{"region", "shop", "SUM(quantity)"}));
    // By hand: row 6 (100) is filtered out; north/a = 3 + 4, north/b = 5,
    // south/a = 7 + 10.
    const std::vector<std::vector<Value>> expected{
        {Value("north"), Value("a"), Value(std::int64_t{7})},
        {Value("north"), Value("b"), Value(std::int64_t{5})},
        {Value("south"), Value("a"), Value(std::int64_t{17})}};
    CHECK(set.rows == expected);
    for (const auto& row : set.rows) {
        CHECK(std::holds_alternative<std::int64_t>(row[2].storage()));
    }

    // Ungrouped: one row over the whole filtered set; a double's sum a double.
    const auto whole = schemata::aggregate_rows(
        *db, sales_model(), "rows_sales", {},
        {RowAggregate::sum("quantity"), RowAggregate::sum("price")}, where::lt("quantity", 50),
        target);
    CHECK_EQ(whole.rows.size(), std::size_t{1});
    CHECK((whole.rows.front() == std::vector<Value>{Value(std::int64_t{29}), Value(5.25)}));
}

/// MIN, MAX, COUNT(c) and COUNT(*), each typed from the model.
inline void aggregate_rows_reads_min_max_and_count(const OpenFn& open) {
    schemata::TableTarget target;
    auto                  db = open_with_sales(open, target);
    using schemata::RowAggregate;

    const auto set = schemata::aggregate_rows(
        *db, sales_model(), "rows_sales", {"region"},
        {RowAggregate::minimum("quantity"), RowAggregate::maximum("label"),
         RowAggregate::count("label"), RowAggregate::count_all()},
        where::lt("quantity", 50), target);
    CHECK((set.columns == std::vector<std::string>{"region", "MIN(quantity)", "MAX(label)",
                                                   "COUNT(label)", "COUNT(*)"}));
    const std::vector<std::vector<Value>> expected{
        {Value("north"), Value(std::int64_t{3}), Value("z"), Value(std::int64_t{2}),
         Value(std::int64_t{3})},
        {Value("south"), Value(std::int64_t{7}), Value("q"), Value(std::int64_t{2}),
         Value(std::int64_t{2})}};
    CHECK(set.rows == expected);
    CHECK_EQ(set.column_index("count(*)"), std::optional<std::size_t>(4));
}

/// No row matched: no row back, grouped or not, and not the engines' one row
/// of NULLs and zero for an ungrouped aggregate.
inline void aggregate_rows_over_nothing_is_no_rows(const OpenFn& open) {
    schemata::TableTarget target;
    auto                  db = open_with_sales(open, target);
    using schemata::RowAggregate;
    const auto none = where::gt("quantity", 1000);

    CHECK((schemata::aggregate_rows(*db, sales_model(), "rows_sales", {},
                                    {RowAggregate::sum("quantity"), RowAggregate::count_all()},
                                    none, target)
               .rows.empty()));
    CHECK(schemata::aggregate_rows(*db, sales_model(), "rows_sales", {"region"},
                                   {RowAggregate::sum("quantity")}, none, target)
              .rows.empty());
    (void)schemata::delete_rows(*db, sales_model(), "rows_sales", where::all(), target);
    CHECK(schemata::aggregate_rows(*db, sales_model(), "rows_sales", {},
                                   {RowAggregate::maximum("label")}, {}, target)
              .rows.empty());
}

/// Each refusal, a query_build_error naming what was wrong, before anything
/// is sent (test_rows.cpp proves nothing reaches the connection).
inline void aggregate_rows_refuses_before_sending(const OpenFn& open) {
    schemata::TableTarget target;
    auto                  db = open_with_sales(open, target);
    using schemata::RowAggregate;
    using schemata::query_build_error;
    const auto refused = [&](const std::vector<std::string>&  groups,
                             const std::vector<RowAggregate>& terms,
                             const schemata::RowFilter&       filter = {}) {
        return message_of<query_build_error>([&] {
            (void)schemata::aggregate_rows(*db, sales_model(), "rows_sales", groups, terms,
                                           filter, target);
        });
    };

    CHECK(refused({"nope"}, {RowAggregate::count_all()}).find("'nope'") != std::string::npos);
    CHECK(refused({"region"}, {RowAggregate::sum("nope")}).find("'nope'") != std::string::npos);
    CHECK(refused({}, {RowAggregate::count_all()}, where::eq("nope", 1)).find("'nope'") !=
          std::string::npos);
    CHECK(refused({"region"}, {RowAggregate::sum("label")}).find("not numeric") !=
          std::string::npos);
    CHECK((refused({"region"}, {RowAggregate{schemata::RowAggregateKind::sum, {}}})
               .find("naming no column") != std::string::npos));
    CHECK(!refused({}, {}).empty());
    CHECK((!refused({"region", "REGION"}, {RowAggregate::count_all()}).empty()));
    CHECK(!refused({""}, {RowAggregate::count_all()}).empty());
    CHECK(message_of<query_build_error>([&] {
              (void)schemata::aggregate_rows(*db, model(), "rows_sales", {"region"},
                                             {RowAggregate::count_all()}, {}, target);
          }).find("needs a model holding the table") != std::string::npos);
    CHECK_EQ(schemata::count_rows(*db, "rows_sales", {}, target), std::int64_t{6});
}

/// `rows_ledger`: a DECIMAL and a DATE column, both nullable.
inline const schemata::Model& ledger_model() {
    static const schemata::Model instance = [] {
        schemata::Column id;
        id.name        = "id";
        id.type        = schemata::ColumnType::int64;
        id.primary_key = true;
        schemata::Column grp;
        grp.name       = "grp";
        grp.type       = schemata::ColumnType::text;
        grp.max_length = 8;
        schemata::Column amount;
        amount.name      = "amount";
        amount.type      = schemata::ColumnType::decimal;
        amount.precision = 12;
        amount.scale     = 2;
        amount.nullable  = true;
        schemata::Column day;
        day.name     = "day";
        day.type     = schemata::ColumnType::date;
        day.nullable = true;
        schemata::Table table;
        table.name    = "rows_ledger";
        table.columns = {id, grp, amount, day};
        schemata::Model m;
        m.add_table(std::move(table));
        return m;
    }();
    return instance;
}

/// SUM of a DECIMAL; MIN and MAX of a DATE and a DECIMAL; a NULL aggregate
/// keeps its row, grouped or not.
inline void aggregate_rows_keeps_null_aggregates_and_reads_decimal_and_date(
    const OpenFn& open) {
    auto db = open();
    (void)schemata::ensure_schema(*db, ledger_model());
    const auto add = [&](std::int64_t id, const char* grp, Value amount, Value day) {
        (void)schemata::insert_row(*db, ledger_model(), "rows_ledger",
                                   {"id", "grp", "amount", "day"},
                                   {Value(id), Value(grp), std::move(amount), std::move(day)});
    };
    add(1, "a", Value(1.25), Value("2026-01-05"));
    add(2, "a", Value(2.5), Value("2026-03-01"));
    add(3, "b", Value(), Value());
    using schemata::RowAggregate;

    // Grouped: b's SUM is NULL, and its row is there.
    const auto sums = schemata::aggregate_rows(*db, ledger_model(), "rows_ledger", {"grp"},
                                               {RowAggregate::sum("amount")});
    const std::vector<std::vector<Value>> expected{{Value("a"), Value(3.75)},
                                                   {Value("b"), Value()}};
    CHECK(sums.rows == expected);

    // Ungrouped over rows all NULL: one row, its SUM a null Value, not dropped.
    const auto nulls = schemata::aggregate_rows(*db, ledger_model(), "rows_ledger", {},
                                                {RowAggregate::sum("amount")},
                                                where::eq("grp", "b"));
    CHECK_EQ(nulls.rows.size(), std::size_t{1});
    CHECK(nulls.rows.front().front().is_null());

    // MIN and MAX of a DATE (its text, as the model reads a date) and a DECIMAL.
    const auto range = schemata::aggregate_rows(
        *db, ledger_model(), "rows_ledger", {},
        {RowAggregate::minimum("day"), RowAggregate::maximum("day"),
         RowAggregate::minimum("amount"), RowAggregate::maximum("amount")},
        where::eq("grp", "a"));
    const std::vector<std::vector<Value>> bounds{
        {Value("2026-01-05"), Value("2026-03-01"), Value(1.25), Value(2.5)}};
    CHECK(range.rows == bounds);
}

} // namespace sch_test::rows_roundtrip
