#pragma once

// Multi-row inserts and upserts, run identically against every engine.
//
// The SQL each engine is sent is pinned in test_bulk.cpp; this is what the
// engines make of it -- the rows that land, the rows an upsert overwrites and
// leaves alone, the counts each engine reports, and a call that fails partway
// leaving nothing of itself behind.

#include "harness.h"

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
