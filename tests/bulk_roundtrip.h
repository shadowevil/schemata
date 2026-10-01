#pragma once

// Multi-row inserts and upserts, run identically against every engine.
//
// The SQL each engine is sent is pinned in test_bulk.cpp; this is what the
// engines make of it -- the rows that land, the rows an upsert overwrites and
// leaves alone, the counts each engine reports, and a call that fails partway
// leaving nothing of itself behind.

#include "harness.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <schemata/context/context.h>
#include <schemata/core/error.h>
#include <schemata/driver/driver.h>
#include <schemata/model/entity.h>
#include <schemata/query/bulk.h>
#include <schemata/query/query.h>
#include <schemata/schema/manage.h>

namespace sch_test::bulk_roundtrip {

/// Keyed by the caller, with a second unique key beside it.
struct Item {
    std::int64_t               id = 0;
    std::string                code;
    std::string                name;
    std::int64_t               qty = 0;
    std::optional<std::string> note;
};

/// Keyed by the engine.
struct Logged {
    std::int64_t id = 0;
    std::string  label;
};

} // namespace sch_test::bulk_roundtrip

template <>
struct schemata::Entity<sch_test::bulk_roundtrip::Item> {
    static void describe(schemata::EntityBuilder<sch_test::bulk_roundtrip::Item>& e) {
        e.table("bulk_items");
        SCH_KEY(e, id);
        SCH_PROP(e, code).max_length(32).unique();
        SCH_PROP(e, name).max_length(64);
        SCH_PROP(e, qty);
        SCH_PROP(e, note).max_length(64);
    }
};

template <>
struct schemata::Entity<sch_test::bulk_roundtrip::Logged> {
    static void describe(schemata::EntityBuilder<sch_test::bulk_roundtrip::Logged>& e) {
        e.table("bulk_logged");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, label).max_length(32);
    }
};

namespace sch_test::bulk_roundtrip {

using OpenFn = std::function<std::unique_ptr<schemata::driver::Connection>()>;

inline const schemata::Model& model() {
    static const schemata::Model instance = [] {
        schemata::Model m;
        m.add<Item>().add<Logged>();
        return m;
    }();
    return instance;
}

inline std::unique_ptr<schemata::driver::Connection> open_with_schema(const OpenFn& open) {
    auto db = open();
    (void)schemata::ensure_schema(*db, model());
    return db;
}

inline Item item(std::int64_t id, std::string_view name, std::int64_t qty = 0) {
    Item out;
    out.id   = id;
    out.code = std::format("c{}", id);
    out.name = std::string(name);
    out.qty  = qty;
    return out;
}

inline std::vector<Item> items(std::int64_t first, std::int64_t last) {
    std::vector<Item> out;
    for (std::int64_t id = first; id <= last; ++id) {
        out.push_back(item(id, std::format("item {}", id), id * 10));
    }
    return out;
}

inline std::int64_t count(schemata::driver::Connection& db, std::string_view table) {
    return schemata::rows_from_sql<std::int64_t>(db, std::format("SELECT COUNT(*) FROM {}",
                                                                 table))
        .front();
}

inline std::optional<Item> find(schemata::driver::Connection& db, std::int64_t id) {
    return schemata::from<Item>(db, model()).where(schemata::col(&Item::id) == id).first();
}

/// The message of what `body` throws as `E`, or empty.
template <typename E, typename F>
std::string message_of(F&& body) {
    try {
        body();
    } catch (const E& e) {
        return e.what();
    }
    return {};
}

/// Twenty-five rows four to a statement: seven statements, every row there.
inline void insert_many_spans_several_statements(const OpenFn& open) {
    auto db = open_with_schema(open);

    auto rows       = items(1, 25);
    rows[3].note    = "fourth";
    schemata::BulkOptions options;
    options.max_rows_per_statement = 4;

    CHECK_EQ(schemata::insert_many(*db, model(), rows, options), std::int64_t{25});
    CHECK_EQ(count(*db, "bulk_items"), std::int64_t{25});

    const auto fourth = find(*db, 4);
    CHECK(fourth.has_value());
    CHECK_EQ(fourth->code, std::string("c4"));
    CHECK_EQ(fourth->qty, std::int64_t{40});
    CHECK(fourth->note == std::optional<std::string>("fourth"));
    CHECK(!find(*db, 25)->note.has_value());
}

/// A generated key is the engine's to fill, and is not read back.
inline void insert_many_leaves_generated_keys_to_the_engine(const OpenFn& open) {
    auto db = open_with_schema(open);

    std::vector<Logged> rows(5);
    for (std::size_t i = 0; i < rows.size(); ++i) {
        rows[i].label = std::format("row {}", i);
    }
    CHECK_EQ(schemata::insert_many(*db, model(), rows), std::int64_t{5});

    const auto ids = schemata::rows_from_sql<std::int64_t>(
        *db, "SELECT COUNT(DISTINCT id) FROM bulk_logged WHERE id > 0");
    CHECK_EQ(ids.front(), std::int64_t{5});
    for (const Logged& row : rows) {
        CHECK_EQ(row.id, std::int64_t{0});
    }
}

/// Seven columns of ten thousand rows: 70,000 parameters, past what one
/// statement may bind on every engine, so the limit cuts the statements.
inline void insert_rows_past_the_parameter_limit(const OpenFn& open) {
    auto db = open();
    db->execute("CREATE TABLE wide (a BIGINT PRIMARY KEY, b BIGINT, c BIGINT, d BIGINT, "
                "e BIGINT, f BIGINT, g BIGINT)");

    const std::vector<std::string> columns{"a", "b", "c", "d", "e", "f", "g"};
    std::vector<std::vector<schemata::Value>> rows;
    for (std::int64_t i = 0; i < 10000; ++i) {
        std::vector<schemata::Value> row;
        for (std::int64_t j = 0; j < 7; ++j) {
            row.emplace_back(i * 7 + j);
        }
        rows.push_back(std::move(row));
    }
    CHECK(rows.size() * columns.size() > db->max_parameters());

    CHECK_EQ(schemata::insert_rows(*db, "wide", columns, rows), std::int64_t{10000});
    CHECK_EQ(count(*db, "wide"), std::int64_t{10000});
    CHECK_EQ(schemata::rows_from_sql<std::int64_t>(*db, "SELECT g FROM wide WHERE a = 69993")
                 .front(),
             std::int64_t{69999});
}

/// New rows are inserted and rows already there overwritten, and each engine
/// counts that its own way.
inline void upsert_many_inserts_and_overwrites(const OpenFn& open) {
    auto db = open_with_schema(open);
    CHECK_EQ(schemata::insert_many(*db, model(), items(1, 3)), std::int64_t{3});

    std::vector<Item> rows{item(2, "second", 222), item(3, "third", 333), item(4, "fourth", 4),
                           item(5, "fifth", 5)};
    schemata::BulkOptions options;
    options.max_rows_per_statement = 3;
    const auto affected            = schemata::upsert_many(*db, model(), rows, options);

    // SQLite counts a row inserted or overwritten once; the MySQL family counts
    // an overwritten row twice.
    const bool mysql_family = schemata::is_mysql_family(db->dialect());
    CHECK_EQ(affected, mysql_family ? std::int64_t{2 * 2 + 2} : std::int64_t{4});

    CHECK_EQ(count(*db, "bulk_items"), std::int64_t{5});
    CHECK_EQ(find(*db, 1)->name, std::string("item 1"));
    CHECK_EQ(find(*db, 2)->name, std::string("second"));
    CHECK_EQ(find(*db, 3)->qty, std::int64_t{333});
    CHECK_EQ(find(*db, 5)->name, std::string("fifth"));

    // A row sent again unchanged: overwritten on SQLite, left alone -- and not
    // counted -- on the MySQL family.
    std::vector<Item> again{item(2, "second", 222)};
    CHECK_EQ(schemata::upsert_many(*db, model(), again),
             mysql_family ? std::int64_t{0} : std::int64_t{1});
}

/// Keyed on a generated key, an entity never saved is inserted with a key of
/// the engine's, and one already saved overwrites its row. A zero sent as a
/// zero would make the new ones one row with the key 0 -- on SQLite, and on
/// the MySQL family under NO_AUTO_VALUE_ON_ZERO, which is set here to show
/// the sql_mode does not matter.
inline void upsert_many_gives_new_entities_generated_keys(const OpenFn& open) {
    auto db = open_with_schema(open);
    if (schemata::is_mysql_family(db->dialect())) {
        db->execute("SET SESSION sql_mode = CONCAT_WS(',', NULLIF(@@sql_mode, ''), "
                    "'NO_AUTO_VALUE_ON_ZERO')");
    }

    std::vector<Logged> saved(1);
    saved[0].label = "saved";
    CHECK_EQ(schemata::insert_many(*db, model(), saved), std::int64_t{1});
    const auto existing =
        schemata::rows_from_sql<std::int64_t>(*db, "SELECT id FROM bulk_logged").front();
    CHECK(existing != 0);

    std::vector<Logged> rows(4);
    rows[0].label = "new a";
    rows[1].id    = existing;
    rows[1].label = "overwritten";
    rows[2].label = "new b";
    rows[3].label = "new c";
    (void)schemata::upsert_many(*db, model(), rows);

    CHECK_EQ(count(*db, "bulk_logged"), std::int64_t{4});
    CHECK_EQ(schemata::rows_from_sql<std::string>(
                 *db, std::format("SELECT label FROM bulk_logged WHERE id = {}", existing))
                 .front(),
             std::string("overwritten"));
    CHECK_EQ(schemata::rows_from_sql<std::int64_t>(
                 *db, std::format("SELECT COUNT(DISTINCT id) FROM bulk_logged WHERE id > 0 "
                                  "AND id <> {} AND label LIKE 'new %'",
                                  existing))
                 .front(),
             std::int64_t{3});

    // Not read back: the new entities still hold the zero they were sent with.
    CHECK_EQ(rows[0].id, std::int64_t{0});
    CHECK_EQ(rows[3].id, std::int64_t{0});
}

/// Only the columns named are overwritten.
inline void upsert_overwrites_only_the_update_columns(const OpenFn& open) {
    auto db = open_with_schema(open);
    CHECK_EQ(schemata::insert_many(*db, model(), items(1, 2)), std::int64_t{2});

    std::vector<Item> rows{item(1, "renamed", 999), item(3, "new", 3)};
    rows[0].note = "noted";
    schemata::BulkOptions options;
    options.update_columns = std::vector<std::string>{"name"};
    (void)schemata::upsert_many(*db, model(), rows, options);

    const auto first = find(*db, 1);
    CHECK_EQ(first->name, std::string("renamed"));
    CHECK_EQ(first->qty, std::int64_t{10});
    CHECK(!first->note.has_value());

    // A row inserted takes every column it was sent with.
    CHECK_EQ(find(*db, 3)->qty, std::int64_t{3});
}

/// An empty list of update columns leaves a row that is there as it is.
inline void upsert_with_no_update_columns_leaves_rows_alone(const OpenFn& open) {
    auto db = open_with_schema(open);
    CHECK_EQ(schemata::insert_many(*db, model(), items(1, 2)), std::int64_t{2});

    std::vector<Item> rows{item(1, "ignored", 999), item(2, "ignored", 999),
                           item(3, "new", 3)};
    schemata::BulkOptions options;
    options.update_columns = std::vector<std::string>{};
    options.max_rows_per_statement = 2;
    CHECK_EQ(schemata::upsert_many(*db, model(), rows, options), std::int64_t{1});

    CHECK_EQ(find(*db, 1)->name, std::string("item 1"));
    CHECK_EQ(find(*db, 2)->qty, std::int64_t{20});
    CHECK_EQ(find(*db, 3)->name, std::string("new"));
}

/// The table form, on a table no entity maps, keyed on a column named.
inline void upsert_rows_writes_a_table_the_model_does_not_hold(const OpenFn& open) {
    auto db = open();
    db->execute("CREATE TABLE kv (k VARCHAR(32) PRIMARY KEY, v BIGINT, w BIGINT)");

    using schemata::Value;
    const std::vector<std::string> columns{"k", "v", "w"};
    CHECK_EQ(schemata::insert_rows(
                 *db, "kv", columns,
                 {{Value("a"), Value(std::int64_t{1}), Value(std::int64_t{1})},
                  {Value("b"), Value(std::int64_t{2}), Value()}}),
             std::int64_t{2});

    schemata::BulkOptions options;
    options.key_columns    = {"k"};
    options.update_columns = std::vector<std::string>{"v"};
    (void)schemata::upsert_rows(
        *db, "kv", columns,
        {{Value("b"), Value(std::int64_t{20}), Value(std::int64_t{20})},
         {Value("c"), Value(std::int64_t{3}), Value(std::int64_t{3})}},
        options);

    CHECK_EQ(count(*db, "kv"), std::int64_t{3});
    CHECK_EQ(schemata::rows_from_sql<std::int64_t>(*db, "SELECT v FROM kv WHERE k = 'b'")
                 .front(),
             std::int64_t{20});
    CHECK_EQ(schemata::rows_from_sql<std::int64_t>(
                 *db, "SELECT COUNT(*) FROM kv WHERE k = 'b' AND w IS NULL")
                 .front(),
             std::int64_t{1});
}

/// A statement refused late in the call takes the statements before it back.
inline void a_failure_in_a_later_statement_writes_nothing(const OpenFn& open) {
    auto db = open_with_schema(open);

    auto rows = items(1, 10);
    rows[8]   = item(2, "a second row 2");  // the third statement collides
    schemata::BulkOptions options;
    options.max_rows_per_statement = 3;

    CHECK_THROWS_AS(schemata::insert_many(*db, model(), rows, options),
                    schemata::constraint_violation);
    CHECK_EQ(count(*db, "bulk_items"), std::int64_t{0});
    CHECK(!db->in_transaction());

    // And nothing is left in the way of the same rows done right.
    rows[8] = item(9, "item 9");
    CHECK_EQ(schemata::insert_many(*db, model(), rows, options), std::int64_t{10});
}

/// Inside an open transaction a call joins it: a failure takes back the call's
/// own rows and leaves the caller's; a rollback takes back the call's too.
inline void a_call_inside_a_transaction_joins_it(const OpenFn& open) {
    auto              db = open_with_schema(open);
    schemata::Context ctx(*db, model());

    schemata::BulkOptions options;
    options.max_rows_per_statement = 2;
    {
        auto scope = ctx.begin();
        CHECK_EQ(ctx.insert_many(items(100, 100)), std::int64_t{1});

        auto rows = items(1, 5);
        rows[4]   = item(100, "collides with the caller's row");
        CHECK_THROWS_AS(ctx.insert_many(rows, options), schemata::constraint_violation);

        // Still the caller's transaction, holding the caller's row alone.
        CHECK(db->in_transaction());
        CHECK_EQ(count(*db, "bulk_items"), std::int64_t{1});
        scope.commit();
    }
    CHECK_EQ(count(*db, "bulk_items"), std::int64_t{1});

    {
        auto scope = ctx.begin();
        CHECK_EQ(ctx.insert_many(items(1, 5), options), std::int64_t{5});
        CHECK_EQ(count(*db, "bulk_items"), std::int64_t{6});
        scope.rollback();
    }
    CHECK_EQ(count(*db, "bulk_items"), std::int64_t{1});
}

/// What is refused, refused before anything is sent.
inline void a_bad_call_is_refused_with_nothing_sent(const OpenFn& open) {
    auto db = open_with_schema(open);
    using schemata::Value;

    // No rows: not even the table is looked for.
    CHECK_EQ(schemata::insert_rows(*db, "no_such_table", {"a"}, {}), std::int64_t{0});
    CHECK_EQ(schemata::insert_many(*db, model(), std::vector<Item>{}), std::int64_t{0});

    // A row of the wrong width, named.
    const auto narrow = message_of<schemata::query_build_error>([&] {
        (void)schemata::insert_rows(*db, "bulk_items", {"id", "code"},
                                    {{Value(std::int64_t{1}), Value("c1")},
                                     {Value(std::int64_t{2})}});
    });
    CHECK(narrow.find("row 1") != std::string::npos);

    // A column named twice, in any case.
    CHECK_THROWS_AS(schemata::insert_rows(*db, "bulk_items", {"id", "ID"},
                                          {{Value(std::int64_t{1}), Value(std::int64_t{1})}}),
                    schemata::query_build_error);

    // A column the model does not map, where the model holds the table.
    CHECK_THROWS_AS(schemata::insert_rows(*db, model(), "bulk_items", {"id", "nope"},
                                          {{Value(std::int64_t{1}), Value(std::int64_t{1})}}),
                    schemata::query_build_error);

    // An upsert's options on an insert.
    schemata::BulkOptions keyed;
    keyed.key_columns = {"id"};
    CHECK_THROWS_AS(schemata::insert_many(*db, model(), items(1, 1), keyed),
                    schemata::query_build_error);

    // A key that is not written, and a key column to overwrite.
    schemata::BulkOptions unwritten;
    unwritten.key_columns = {"k"};
    CHECK_THROWS_AS(schemata::upsert_rows(*db, "bulk_items", {"id"},
                                          {{Value(std::int64_t{1})}}, unwritten),
                    schemata::query_build_error);
    schemata::BulkOptions overwrite_key;
    overwrite_key.update_columns = std::vector<std::string>{"id", "name"};
    CHECK_THROWS_AS(schemata::upsert_many(*db, model(), items(1, 1), overwrite_key),
                    schemata::query_build_error);

    // A name no identifier can be, table or column: the caller's mistake, so a
    // query_build_error, where quote_identifier() would call it the model's.
    const std::vector<std::vector<Value>> one{{Value(std::int64_t{1})}};
    CHECK_THROWS_AS(schemata::insert_rows(*db, "", {"id"}, one), schemata::query_build_error);
    CHECK_THROWS_AS(schemata::insert_rows(*db, "bulk_items", {""}, one),
                    schemata::query_build_error);
    CHECK_THROWS_AS(schemata::insert_rows(*db, std::string("bulk\0items", 10), {"id"}, one),
                    schemata::query_build_error);
    CHECK_THROWS_AS(schemata::upsert_rows(*db, "bulk_items", {std::string("i\0d", 3)}, one),
                    schemata::query_build_error);
    // Even with no rows to write: the name is wrong whatever is sent.
    CHECK_THROWS_AS(schemata::insert_rows(*db, "", {"id"}, {}), schemata::query_build_error);

    // A target schema no identifier can be is a schema_error, as the schema
    // calls' is, on every engine; on SQLite any target at all, `main`
    // included, since a connection is one database.
    schemata::BulkOptions nul_schema;
    nul_schema.schema = std::string("hb\0world", 8);
    CHECK_THROWS_AS(schemata::insert_rows(*db, "bulk_items", {"id"}, one, nul_schema),
                    schemata::schema_error);
    schemata::BulkOptions bound_to_nothing;
    bound_to_nothing.schema          = "world";
    bound_to_nothing.schema_bindings = {{"world", ""}};
    CHECK_THROWS_AS(schemata::insert_many(*db, model(), items(1, 1), bound_to_nothing),
                    schemata::schema_error);
    if (db->dialect() == schemata::Dialect::sqlite) {
        schemata::BulkOptions main_schema;
        main_schema.schema = "main";
        CHECK_THROWS_AS(schemata::insert_many(*db, model(), items(1, 1), main_schema),
                        schemata::schema_error);
    }

    // A table the model does not hold has no primary key to default to.
    CHECK_THROWS_AS(schemata::upsert_rows(*db, "bulk_items", {"id"},
                                          {{Value(std::int64_t{1})}}),
                    schemata::query_build_error);

    // A value no engine stores alike, in the last row.
    CHECK_THROWS_AS(
        schemata::insert_rows(*db, "bulk_items", {"id", "qty"},
                              {{Value(std::int64_t{1}), Value(1.0)},
                               {Value(std::int64_t{2}),
                                Value(std::numeric_limits<double>::infinity())}}),
        schemata::query_build_error);

    CHECK_EQ(count(*db, "bulk_items"), std::int64_t{0});
}

/// A two-column table the model does not hold, on a connection keeping up to
/// `kept` statements prepared. Created first: DDL empties the cache.
inline std::unique_ptr<schemata::driver::Connection> open_keeping(const OpenFn& open,
                                                                  std::size_t   kept) {
    auto db = open();
    db->execute("CREATE TABLE kp (id BIGINT PRIMARY KEY, v BIGINT)");
    schemata::driver::StatementCacheOptions cache;
    cache.max_statements = kept;
    db->set_statement_cache(cache);
    return db;
}

/// The next `rows` rows of `kp`, numbered on from the last this gave.
inline std::vector<std::vector<schemata::Value>> pairs(std::int64_t& next, std::size_t rows) {
    std::vector<std::vector<schemata::Value>> out;
    for (std::size_t i = 0; i < rows; ++i, ++next) {
        out.push_back({schemata::Value(next), schemata::Value(next * 2)});
    }
    return out;
}

/// The rows of `kp`, read without the statement cache, which the tests below
/// count the statements of.
inline std::int64_t kp_rows(schemata::driver::Connection& db) {
    auto stmt = db.prepare("SELECT COUNT(*) FROM kp");
    return stmt->step() ? stmt->get_int64(0) : -1;
}

/// A write is kept prepared by its shape from its first call, whatever its
/// row count: one row, a hundred, an upsert beside an insert, and a full
/// statement with them.
inline void a_bulk_write_is_kept_prepared_by_its_shape(const OpenFn& open) {
    auto         db   = open_keeping(open, 8);
    std::int64_t next = 1;
    const std::vector<std::string> columns{"id", "v"};

    for (int call = 0; call < 3; ++call) {
        CHECK_EQ(schemata::insert_rows(*db, "kp", columns, pairs(next, 1)), std::int64_t{1});
        CHECK_EQ(db->cached_statements(), std::size_t{1});
    }

    // The upsert is another text, kept beside it.
    schemata::BulkOptions by_id;
    by_id.key_columns = {"id"};
    for (int call = 0; call < 3; ++call) {
        (void)schemata::upsert_rows(
            *db, "kp", columns,
            {{schemata::Value(std::int64_t{1}), schemata::Value(std::int64_t{100 + call})}},
            by_id);
        CHECK_EQ(db->cached_statements(), std::size_t{2});
    }

    // A hundred rows a call: a third.
    for (int call = 0; call < 3; ++call) {
        CHECK_EQ(schemata::insert_rows(*db, "kp", columns, pairs(next, 100)),
                 std::int64_t{100});
        CHECK_EQ(db->cached_statements(), std::size_t{3});
    }

    // Two full statements of three rows: one text, kept once.
    schemata::BulkOptions threes;
    threes.max_rows_per_statement = 3;
    CHECK_EQ(schemata::insert_rows(*db, "kp", columns, pairs(next, 6), threes),
             std::int64_t{6});
    CHECK_EQ(db->cached_statements(), std::size_t{4});
    CHECK_EQ(kp_rows(*db), std::int64_t{3 + 300 + 6});
}

/// A caller whose row count varies does not fill the statement cache: no
/// more than `bulk_kept_shorts` statements cut short are kept, and no more
/// than half the cache -- none in a cache of one -- the least recently sent
/// closed for the newest. With places free in the cache they take those and
/// each other's; in a full one a count sent once takes no place at all.
inline void the_short_statements_kept_are_bounded(const OpenFn& open) {
    auto         db   = open_keeping(open, 64);
    std::int64_t next = 1;
    const std::vector<std::string> columns{"id", "v"};
    const auto send = [&](std::size_t rows) {
        CHECK_EQ(schemata::insert_rows(*db, "kp", columns, pairs(next, rows)),
                 static_cast<std::int64_t>(rows));
        return db->cached_statements();
    };
    const std::size_t most = schemata::detail::bulk_kept_shorts;
    CHECK_EQ(most, std::size_t{16});

    // One more kept for each new count, up to the bound and never past it.
    // On the servers, in a cache this large, a count past the bound is sent
    // as chunks: of sixteen rows and of the rows left over, which are
    // statements already kept, and from thirty-two rows on of thirty-two,
    // which is one more.
    const bool composed = schemata::is_mysql_family(db->dialect());
    for (std::size_t rows = 1; rows <= most; ++rows) {
        CHECK_EQ(send(rows), rows);
    }
    for (std::size_t rows = most + 1; rows <= 3 * most; ++rows) {
        CHECK_EQ(send(rows), most + (composed && rows >= 2 * most ? 1 : 0));
    }

    // Half the cache where that is fewer: six statements, three of them
    // short ones. Three statements of the caller's own are kept first, and
    // thirty row counts later they are all still there -- lent out again
    // together, nothing is left in the cache but the three short ones.
    schemata::driver::StatementCacheOptions cache;
    cache.max_statements = 6;
    db->set_statement_cache(cache);
    db->clear_statement_cache();
    const std::vector<std::string> own{"SELECT COUNT(*) FROM kp WHERE id > 0",
                                       "SELECT COUNT(*) FROM kp WHERE id > 1",
                                       "SELECT COUNT(*) FROM kp WHERE id > 2"};
    for (const auto& sql : own) {
        auto stmt = db->prepare_cached(sql);
        CHECK(stmt->step());
    }
    CHECK_EQ(db->cached_statements(), std::size_t{3});
    for (std::size_t rows = 1; rows <= 30; ++rows) {
        CHECK_EQ(send(rows), std::min<std::size_t>(3 + rows, 6));
    }
    {
        auto a = db->prepare_cached(own[0]);
        auto b = db->prepare_cached(own[1]);
        auto d = db->prepare_cached(own[2]);
        CHECK_EQ(db->cached_statements(), std::size_t{3});
    }
    CHECK_EQ(db->cached_statements(), std::size_t{6});

    // A cache of one keeps none of them: half of one is none, and the one
    // place is left to whatever else the caller runs.
    cache.max_statements = 1;
    db->set_statement_cache(cache);
    db->clear_statement_cache();
    CHECK_EQ(send(1), std::size_t{0});
    CHECK_EQ(send(1), std::size_t{0});
    CHECK_EQ(send(2), std::size_t{0});

    // A cache of two keeps one, replaced by the next, beside a full statement.
    cache.max_statements = 2;
    db->set_statement_cache(cache);
    CHECK_EQ(send(1), std::size_t{1});
    CHECK_EQ(send(2), std::size_t{1});
    CHECK_EQ(send(2), std::size_t{1});
    schemata::BulkOptions threes;
    threes.max_rows_per_statement = 3;
    CHECK_EQ(schemata::insert_rows(*db, "kp", columns, pairs(next, 6), threes),
             std::int64_t{6});
    CHECK_EQ(db->cached_statements(), std::size_t{2});
    CHECK_EQ(send(5), std::size_t{2});
    CHECK_EQ(send(7), std::size_t{2});

    // One turned off keeps none; the rows land all the same.
    cache.max_statements = 0;
    db->set_statement_cache(cache);
    CHECK_EQ(send(1), std::size_t{0});
    CHECK_EQ(send(2), std::size_t{0});
    CHECK_EQ(kp_rows(*db), next - 1);
}

/// A cache full of statements of the caller's own.
struct FullCache {
    std::unique_ptr<schemata::driver::Connection> db;
    std::vector<std::string>                      own;
    std::int64_t                                  next = 1;

    /// Empty the cache, size it to `capacity` and fill it with the caller's.
    void fill(std::size_t capacity) {
        schemata::driver::StatementCacheOptions cache;
        cache.max_statements = capacity;
        db->set_statement_cache(cache);
        db->clear_statement_cache();
        own.clear();
        for (std::size_t i = 0; i < capacity; ++i) {
            own.push_back(std::format("SELECT COUNT(*) FROM kp WHERE id > {}", i));
            auto stmt = db->prepare_cached(own.back());
            CHECK(stmt->step());
        }
        CHECK_EQ(db->cached_statements(), capacity);
    }

    /// Insert `rows` more rows in one call; the statements kept afterwards.
    std::size_t send(std::size_t rows) {
        CHECK_EQ(schemata::insert_rows(*db, "kp", {"id", "v"}, pairs(next, rows)),
                 static_cast<std::int64_t>(rows));
        return db->cached_statements();
    }

    /// How many of the caller's own the cache still holds: all lent out
    /// together, so that one prepared afresh pushes no other out. Giving them
    /// back makes them the most recently used, and pushes out any short
    /// statement that had taken the place of one.
    [[nodiscard]] std::size_t own_kept() const {
        const auto before = db->cached_statements();
        std::vector<schemata::driver::CachedStatement> lent;
        for (const auto& sql : own) {
            lent.push_back(db->prepare_cached(sql));
        }
        return before - db->cached_statements();
    }
};

inline FullCache open_full(const OpenFn& open, std::size_t capacity = 8) {
    FullCache out{open_keeping(open, capacity), {}};
    out.fill(capacity);
    return out;
}

/// In a full cache a place has to be earned by coming back: a shape is
/// prepared and closed on its own the first time, kept the second, at the
/// cost of the cache's least recently used statement, and there from then
/// on. One, two, three or four shapes repeating in a cache of eight each
/// take one place, and no more however often they run.
inline void a_repeated_write_earns_its_place_in_a_full_cache(const OpenFn& open) {
    const std::vector<std::size_t> shapes{1, 100, 7, 33};
    auto full = open_full(open);
    for (std::size_t repeating = 1; repeating <= shapes.size(); ++repeating) {
        full.fill(8);
        // The first round keeps nothing.
        for (std::size_t i = 0; i < repeating; ++i) {
            CHECK_EQ(full.send(shapes[i]), std::size_t{8});
        }
        CHECK_EQ(full.own_kept(), std::size_t{8});
        // The second keeps each, and the rounds after change nothing.
        for (int round = 2; round <= 5; ++round) {
            for (std::size_t i = 0; i < repeating; ++i) {
                CHECK_EQ(full.send(shapes[i]), std::size_t{8});
            }
        }
        CHECK_EQ(full.own_kept(), 8 - repeating);
    }
    CHECK_EQ(kp_rows(*full.db), full.next - 1);
}

/// A caller whose row count never repeats takes no statement's place in a
/// full cache, however many counts it sends: every one of the caller's own
/// is still there. A shape the cache has let go of since it was kept earns
/// its place again the same way, by coming back.
inline void a_write_that_never_repeats_displaces_nothing(const OpenFn& open) {
    auto full = open_full(open);
    for (std::size_t rows = 1; rows <= 30; ++rows) {
        CHECK_EQ(full.send(rows), std::size_t{8});
    }
    CHECK_EQ(full.own_kept(), std::size_t{8});

    // More counts than are remembered between two sendings of one: forgotten,
    // it is as if never sent.
    CHECK_EQ(full.send(400), std::size_t{8});
    for (std::size_t rows = 101; rows <= 100 + schemata::detail::bulk_remembered_shorts;
         ++rows) {
        (void)full.send(rows);
    }
    CHECK_EQ(full.send(400), std::size_t{8});
    CHECK_EQ(full.own_kept(), std::size_t{8});

    // Kept on its second sending in a row; pushed out when the caller's own
    // come back as the most recently used; then not kept, then kept again.
    CHECK_EQ(full.send(400), std::size_t{8});
    CHECK_EQ(full.own_kept(), std::size_t{7});
    CHECK_EQ(full.own_kept(), std::size_t{8});
    CHECK_EQ(full.send(400), std::size_t{8});
    CHECK_EQ(full.own_kept(), std::size_t{8});
    CHECK_EQ(full.send(400), std::size_t{8});
    CHECK_EQ(full.own_kept(), std::size_t{7});
    CHECK_EQ(kp_rows(*full.db), full.next - 1);
}

/// Full caches of one to four: none kept in a cache of one, one in a cache
/// of two or three, two in a cache of four. Past that a shape that comes
/// back takes the place of the least recently sent other, not a third place.
inline void a_small_full_cache_keeps_half_at_most(const OpenFn& open) {
    auto full = open_full(open, 1);
    for (std::size_t capacity = 1; capacity <= 4; ++capacity) {
        full.fill(capacity);
        // Three shapes, three rounds, the cache full throughout.
        for (int round = 0; round < 3; ++round) {
            for (const std::size_t rows : {std::size_t{2}, std::size_t{3}, std::size_t{4}}) {
                CHECK_EQ(full.send(rows), capacity);
            }
        }
        CHECK_EQ(full.own_kept(), capacity - capacity / 2);
    }
    CHECK_EQ(kp_rows(*full.db), full.next - 1);
}

/// How many partial statements are kept is the cache's option,
/// `max_partial_bulk_statements`: raised, as many row counts as it says are
/// kept at once; never more than half the cache whatever it says; lowered or
/// raised on a live connection, it holds from the next write; at zero none
/// is kept, and a full statement still is. One binding more than 4,096
/// parameters is not kept under any of them.
inline void the_partial_statements_kept_follow_the_option(const OpenFn& open) {
    auto db = open();
    db->execute("CREATE TABLE kp (id BIGINT PRIMARY KEY, v BIGINT)");
    std::int64_t next = 1;
    const std::vector<std::string> columns{"id", "v"};
    const auto set = [&](std::size_t statements, std::size_t partial) {
        schemata::driver::StatementCacheOptions cache;
        cache.max_statements              = statements;
        cache.max_partial_bulk_statements = partial;
        db->set_statement_cache(cache);
    };
    const auto send = [&](std::size_t rows, const schemata::BulkOptions& options = {}) {
        CHECK_EQ(schemata::insert_rows(*db, "kp", columns, pairs(next, rows), options),
                 static_cast<std::int64_t>(rows));
        return db->cached_statements();
    };

    // 128 in a cache of 256: ninety-nine row counts, ninety-nine kept, and
    // still there the second time round.
    set(256, 128);
    for (std::size_t rows = 1; rows <= 99; ++rows) {
        CHECK_EQ(send(rows), rows);
    }
    for (std::size_t rows = 1; rows <= 99; ++rows) {
        CHECK_EQ(send(rows), std::size_t{99});
    }

    // More than 4,096 parameters in one statement: not kept, whatever the
    // bound. (Where the engine binds fewer to a statement, there is no such
    // statement to send.)
    // On the servers it is sent as chunks, and the one of 2,048 rows is a
    // statement the cache did not have; the others it did.
    if (db->max_parameters() >= 4200) {
        schemata::BulkOptions whole;
        whole.max_rows_per_statement = 65535;
        CHECK_EQ(send(2100, whole),
                 std::size_t{99} + (schemata::is_mysql_family(db->dialect()) ? 1 : 0));
        set(256, 128);
        db->clear_statement_cache();
        for (std::size_t rows = 1; rows <= 99; ++rows) {
            CHECK_EQ(send(rows), rows);
        }
    }

    // 128 in a cache of 20: half the cache, ten.
    set(20, 128);
    CHECK_EQ(db->cached_statements(), std::size_t{20});
    for (std::size_t rows = 101; rows <= 110; ++rows) {
        CHECK_EQ(send(rows), std::size_t{10});
    }

    // Lowered on the live connection: four from the next write.
    set(20, 4);
    CHECK_EQ(db->cached_statements(), std::size_t{10});
    CHECK_EQ(send(111), std::size_t{4});
    CHECK_EQ(send(111), std::size_t{4});

    // Raised: more are kept from then on, up to the new bound.
    set(20, 8);
    for (std::size_t rows = 112; rows <= 115; ++rows) {
        CHECK_EQ(send(rows), 4 + (rows - 111));
    }
    CHECK_EQ(send(116), std::size_t{8});

    // Zero: none kept, the ones there closed; a full statement is kept as
    // any statement is.
    set(20, 0);
    CHECK_EQ(send(121), std::size_t{0});
    CHECK_EQ(send(121), std::size_t{0});
    schemata::BulkOptions threes;
    threes.max_rows_per_statement = 3;
    CHECK_EQ(send(6, threes), std::size_t{1});
    CHECK_EQ(kp_rows(*db), next - 1);
}

/// Every row count from one row to 255 writes its rows, in order and whole,
/// as an insert and as an upsert over them, where few row counts are kept
/// and the rest are sent however the engine sends them: on the servers, as
/// chunks. Checked row by row after every call.
inline void every_row_count_writes_its_rows(const OpenFn& open) {
    using schemata::Value;
    auto db = open();
    db->execute("CREATE TABLE rc (id BIGINT PRIMARY KEY, v BIGINT, s VARCHAR(40))");
    schemata::driver::StatementCacheOptions cache;
    cache.max_statements              = 64;
    cache.max_partial_bulk_statements = 4;
    db->set_statement_cache(cache);
    const std::vector<std::string> columns{"id", "v", "s"};
    schemata::BulkOptions          keyed;
    keyed.key_columns = {"id"};

    // What the rows of one call hold: told apart by the call and by the row.
    const auto text_of = [](std::int64_t id, std::int64_t call) {
        return std::format("row {} of call {}", id, call);
    };
    const auto wrong = [&](std::int64_t first, std::size_t count, std::int64_t call) {
        auto stmt = db->prepare("SELECT id, v, s FROM rc WHERE id >= ? AND id < ? ORDER BY id");
        stmt->bind(0, first);
        stmt->bind(1, first + static_cast<std::int64_t>(count));
        std::int64_t expect = first;
        std::int64_t bad    = 0;
        while (stmt->step()) {
            if (stmt->get_int64(0) != expect || stmt->get_int64(1) != expect * 1000 + call ||
                stmt->get_string(2) != text_of(expect, call)) {
                ++bad;
            }
            ++expect;
        }
        return bad + (first + static_cast<std::int64_t>(count) - expect);
    };

    std::int64_t next = 1;
    for (std::size_t count = 1; count <= 255; ++count) {
        const auto call = static_cast<std::int64_t>(count);
        const auto rows = [&](std::int64_t stamp) {
            std::vector<std::vector<Value>> out;
            for (std::size_t i = 0; i < count; ++i) {
                const auto id = next + static_cast<std::int64_t>(i);
                out.push_back({Value(id), Value(id * 1000 + stamp), Value(text_of(id, stamp))});
            }
            return out;
        };
        CHECK_EQ(schemata::insert_rows(*db, "rc", columns, rows(call)),
                 static_cast<std::int64_t>(count));
        CHECK_EQ(wrong(next, count, call), std::int64_t{0});
        // And the same rows again as an upsert that changes every one.
        (void)schemata::upsert_rows(*db, "rc", columns, rows(call + 1000), keyed);
        CHECK_EQ(wrong(next, count, call + 1000), std::int64_t{0});
        next += static_cast<std::int64_t>(count);
    }
    auto total = db->prepare("SELECT COUNT(*) FROM rc");
    CHECK(total->step());
    CHECK_EQ(total->get_int64(0), next - 1);
}

/// A call of several statements joins a transaction the server has open and
/// the connection did not begin -- one opened as raw SQL -- as it joins the
/// caller's own: under a savepoint, committing nothing. The caller's ROLLBACK
/// takes the call's rows with its own, and a failed call takes back its own
/// rows alone.
inline void a_call_joins_a_transaction_begun_as_raw_sql(const OpenFn& open) {
    auto db = open();
    db->execute("CREATE TABLE kp (id BIGINT PRIMARY KEY, v BIGINT)");
    std::int64_t next = 1;
    const std::vector<std::string> columns{"id", "v"};
    schemata::BulkOptions twos;
    twos.max_rows_per_statement = 2;

    db->execute("BEGIN");
    db->execute("INSERT INTO kp VALUES (1000, 0)");
    CHECK(!db->in_transaction());  // the connection's count knows nothing of it
    CHECK_EQ(schemata::insert_rows(*db, "kp", columns, pairs(next, 5), twos), std::int64_t{5});
    CHECK_EQ(kp_rows(*db), std::int64_t{6});
    db->execute("ROLLBACK");
    CHECK_EQ(kp_rows(*db), std::int64_t{0});

    // The third statement collides with the caller's row.
    db->execute("BEGIN");
    db->execute("INSERT INTO kp VALUES (1000, 0)");
    auto rows = pairs(next, 5);
    rows[4]   = {schemata::Value(std::int64_t{1000}), schemata::Value(std::int64_t{1})};
    CHECK_THROWS_AS(schemata::insert_rows(*db, "kp", columns, rows, twos),
                    schemata::constraint_violation);
    CHECK_EQ(kp_rows(*db), std::int64_t{1});
    db->execute("COMMIT");
    CHECK_EQ(kp_rows(*db), std::int64_t{1});

    // With none open, the call's transaction is its own, as it was.
    CHECK_EQ(schemata::insert_rows(*db, "kp", columns, pairs(next, 5), twos), std::int64_t{5});
    CHECK(!db->in_transaction());
    CHECK_EQ(kp_rows(*db), std::int64_t{6});
}

/// A kept statement the engine refuses is closed, not kept, and the call
/// fails as it did before: the same error, nothing of the call written, and
/// the same call done right afterwards goes through.
inline void a_kept_statement_that_fails_is_closed(const OpenFn& open) {
    auto         db   = open_keeping(open, 8);
    std::int64_t next = 1;
    const std::vector<std::string> columns{"id", "v"};

    CHECK_EQ(schemata::insert_rows(*db, "kp", columns, pairs(next, 1)), std::int64_t{1});
    CHECK_EQ(db->cached_statements(), std::size_t{1});
    std::int64_t again = 1;
    CHECK_THROWS_AS(schemata::insert_rows(*db, "kp", columns, pairs(again, 1)),
                    schemata::constraint_violation);
    CHECK_EQ(db->cached_statements(), std::size_t{0});
    CHECK(!db->in_transaction());
    CHECK_EQ(schemata::insert_rows(*db, "kp", columns, pairs(next, 1)), std::int64_t{1});
    CHECK_EQ(db->cached_statements(), std::size_t{1});

    // Three rows, kept, then one of the three colliding: none is written.
    CHECK_EQ(schemata::insert_rows(*db, "kp", columns, pairs(next, 3)), std::int64_t{3});
    CHECK_EQ(schemata::insert_rows(*db, "kp", columns, pairs(next, 3)), std::int64_t{3});
    CHECK_EQ(db->cached_statements(), std::size_t{2});
    auto rows = pairs(next, 3);
    rows[2]   = {schemata::Value(std::int64_t{1}), schemata::Value(std::int64_t{0})};
    CHECK_THROWS_AS(schemata::insert_rows(*db, "kp", columns, rows),
                    schemata::constraint_violation);
    CHECK_EQ(db->cached_statements(), std::size_t{1});
    CHECK_EQ(kp_rows(*db), std::int64_t{8});

    // Inside the caller's transaction the same, and the transaction is the
    // caller's still.
    db->begin();
    CHECK_THROWS_AS(schemata::insert_rows(*db, "kp", columns, rows),
                    schemata::constraint_violation);
    CHECK(db->in_transaction());
    rows[2] = {schemata::Value(next), schemata::Value(std::int64_t{0})};
    CHECK_EQ(schemata::insert_rows(*db, "kp", columns, rows), std::int64_t{3});
    CHECK_EQ(db->cached_statements(), std::size_t{2});
    db->rollback();
    CHECK_EQ(kp_rows(*db), std::int64_t{8});
}

/// The Context forwarders reach the same calls, with the Context's model.
inline void a_context_writes_many_rows(const OpenFn& open) {
    auto              db = open_with_schema(open);
    schemata::Context ctx(*db, model());

    CHECK_EQ(ctx.insert_many(items(1, 3)), std::int64_t{3});
    CHECK_EQ(ctx.upsert_many(std::vector<Item>{item(3, "three")}) > 0, true);

    using schemata::Value;
    schemata::BulkOptions options;
    options.update_columns = std::vector<std::string>{"qty"};
    (void)ctx.upsert_rows("bulk_items", {"id", "code", "name", "qty"},
                          {{Value(std::int64_t{1}), Value("c1"), Value("x"),
                            Value(std::int64_t{7})}},
                          options);
    CHECK_EQ(find(*db, 1)->qty, std::int64_t{7});
    CHECK_EQ(find(*db, 1)->name, std::string("item 1"));
    CHECK_EQ(find(*db, 3)->name, std::string("three"));

    CHECK_EQ(ctx.insert_rows("bulk_items", {"id", "code", "name", "qty"},
                             {{Value(std::int64_t{9}), Value("c9"), Value("nine"),
                               Value(std::int64_t{9})}}),
             std::int64_t{1});
    CHECK_EQ(count(*db, "bulk_items"), std::int64_t{4});
}

} // namespace sch_test::bulk_roundtrip
