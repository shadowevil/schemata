#pragma once

// Joins by table and column name (SCH-0051), run identically against every
// engine, in the connection's default schema. The schema-targeted half --
// two schemas from a session on information_schema -- is the MySQL family's,
// in mysql_family_tests.h; SQLite refuses a target schema, pinned here.
//
// The fixture is join_roundtrip.h's: characters and character_friends both
// have `id` and `name`, so the collision case is the fixture's own.

#include "harness.h"
#include "join_roundtrip.h"

#include <cstdint>
#include <exception>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <schemata/core/error.h>
#include <schemata/driver/driver.h>
#include <schemata/query/rows.h>

namespace sch_test::rows_join_roundtrip {

using join_roundtrip::OpenFn;
namespace where = schemata::where;
using schemata::JoinSide;
using schemata::OrderBy;
using schemata::Value;

/// character_friends JOIN characters ON other_character_id = id, reading the
/// friend row's id and the friend's id and name.
inline schemata::JoinSpec friends_join(schemata::JoinKind kind = schemata::JoinKind::inner) {
    schemata::JoinSpec join;
    join.left.table  = "character_friends";
    join.left.columns = {"id", "other_character_id", "name"};
    join.right.table  = "characters";
    join.right.columns = {"id", "name"};
    join.kind          = kind;
    join.on            = {{"other_character_id", "id"}};
    return join;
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

// ---------------------------------------------------------------------------

/// The acceptance case: 50 friends with names in one statement, by name, the
/// layout by side, and the same shape lent its cached statement again.
inline void a_join_by_name_reads_fifty_friends_with_names(const OpenFn& open) {
    auto db = open();
    join_roundtrip::seed_friends(*db);
    schemata::driver::StatementCacheOptions cache;
    cache.max_statements = 16;
    db->set_statement_cache(cache);

    schemata::JoinReadOptions by_name;
    by_name.order_by = {OrderBy::asc("characters.name")};
    const auto rows  = schemata::select_rows(
        *db, friends_join(), where::eq("character_friends.character_id", 1), by_name);
    CHECK_EQ(rows.rows.size(), std::size_t{50});
    CHECK_EQ(rows.columns.size(), std::size_t{5});
    CHECK_EQ(rows.columns[0], std::string("character_friends.id"));
    CHECK_EQ(rows.columns[3], std::string("characters.id"));
    CHECK_EQ(rows.columns[4], std::string("characters.name"));
    CHECK_EQ(rows.right_begin, std::size_t{3});
    CHECK_EQ(rows.left_alias, std::string("character_friends"));
    CHECK_EQ(rows.right_alias, std::string("characters"));
    CHECK(rows.column_index("CHARACTERS.NAME") == std::optional<std::size_t>(4));
    CHECK(rows.column_index(JoinSide::right, "name") == std::optional<std::size_t>(4));
    CHECK(rows.column_index(JoinSide::left, "name") == std::optional<std::size_t>(2));
    CHECK(!rows.column_index(JoinSide::left, "level").has_value());
    CHECK(rows.rows[0][4] == Value("c02"));
    CHECK(rows.rows[49][4] == Value("c51"));
    for (const auto& row : rows.rows) {
        CHECK(row[1] == row[3]);
    }

    // A row at a time, the cells as views; and the statement cache keeps the
    // one statement this shape is, whatever the value bound.
    const auto names_of = [&](std::int64_t who) {
        std::vector<std::string> names;
        (void)schemata::for_each_row(
            *db, friends_join(), where::eq("character_friends.character_id", who), by_name,
            [&](const schemata::RowView& row) {
                names.emplace_back(row.get_text(*row.column_index("characters.name")));
            });
        return names;
    };
    CHECK_EQ(names_of(1).size(), std::size_t{50});
    const auto kept = db->cached_statements();
    CHECK(kept >= std::size_t{1});
    for (int round = 0; round < 3; ++round) {
        CHECK_EQ(names_of(2).size(), std::size_t{3});
        CHECK_EQ(names_of(1).front(), std::string("c02"));
        CHECK_EQ(db->cached_statements(), kept);
    }
    // The RowSet form of the same shape is the same statement text too.
    (void)schemata::select_rows(*db, friends_join(),
                                where::eq("character_friends.character_id", 2), by_name);
    CHECK_EQ(db->cached_statements(), kept);
}

/// A left join keeps the friend row of character 2 whose character is gone,
/// its right cells NULL; a condition on the right side is a WHERE in
/// `filter` and an ON in `on_filter`.
inline void a_left_join_by_name_keeps_unmatched_left_rows(const OpenFn& open) {
    auto db = open();
    join_roundtrip::seed_friends(*db);

    schemata::JoinReadOptions by_id;
    by_id.order_by = {OrderBy::asc("character_friends.id")};
    const auto two = where::eq("character_friends.character_id", 2);

    const auto inner = schemata::select_rows(*db, friends_join(), two, by_id);
    CHECK_EQ(inner.rows.size(), std::size_t{3});

    const auto left = schemata::select_rows(*db, friends_join(schemata::JoinKind::left), two,
                                            by_id);
    CHECK_EQ(left.rows.size(), std::size_t{4});
    CHECK(left.rows[3][0] == Value(std::int64_t{2999}));
    CHECK(left.rows[3][2] == Value("ghost"));
    CHECK(left.rows[3][3].is_null());
    CHECK(left.rows[3][4].is_null());
    CHECK(left.rows[0][4] == Value("c01"));

    std::int64_t absent = 0;
    (void)schemata::for_each_row(*db, friends_join(schemata::JoinKind::left), two, by_id,
                                 [&](const schemata::RowView& row) {
                                     if (row.is_null(3)) {
                                         ++absent;
                                         CHECK(row.get_text(4).empty());
                                     }
                                 });
    CHECK_EQ(absent, std::int64_t{1});

    // WHERE on the right side drops the unmatched rows; ON keeps every left
    // row and narrows which right row matches. c01 is level 99, c52 48.
    const auto where_level = schemata::select_rows(
        *db, friends_join(schemata::JoinKind::left),
        two && where::ge("characters.level", 90), by_id);
    CHECK_EQ(where_level.rows.size(), std::size_t{1});

    auto on_level      = friends_join(schemata::JoinKind::left);
    on_level.on_filter = where::ge("characters.level", 90);
    const auto kept    = schemata::select_rows(*db, on_level, two, by_id);
    CHECK_EQ(kept.rows.size(), std::size_t{4});
    CHECK(kept.rows[0][4] == Value("c01"));
    CHECK(kept.rows[1][4].is_null());
    CHECK(kept.rows[2][4].is_null());
    CHECK(kept.rows[3][4].is_null());
}

/// Both sides have `id` and `name`: each value comes from its own side, in
/// filters and orders as in the result, and a model types and validates both.
inline void join_by_name_keeps_colliding_columns_apart(const OpenFn& open) {
    auto db = open();
    join_roundtrip::seed_friends(*db);

    schemata::JoinReadOptions by_id;
    by_id.order_by = {OrderBy::desc("characters.id")};
    const auto rows = schemata::select_rows(
        *db, friends_join(),
        where::eq("character_friends.name", "pal") || where::eq("characters.name", "c52"),
        by_id);
    CHECK_EQ(rows.rows.size(), std::size_t{2});
    CHECK(rows.rows[0][0] == Value(std::int64_t{2052}));
    CHECK(rows.rows[0][2] == Value("pal52"));
    CHECK(rows.rows[0][3] == Value(std::int64_t{52}));
    CHECK(rows.rows[0][4] == Value("c52"));
    CHECK(rows.rows[1][2] == Value("pal"));
    CHECK(rows.rows[1][4] == Value("c01"));

    // With a model: every mapped column of each side, ordered by both keys,
    // and a bare name one side alone maps is taken.
    auto all     = friends_join();
    all.left.columns.clear();
    all.right.columns.clear();
    const auto modelled = schemata::select_rows(*db, join_roundtrip::friends_model(), all,
                                                where::eq("level", 48));
    CHECK_EQ(modelled.columns.size(), std::size_t{7});
    CHECK_EQ(modelled.right_begin, std::size_t{4});
    CHECK_EQ(modelled.rows.size(), std::size_t{1});
    const auto level = modelled.column_index(JoinSide::right, "level");
    CHECK(level.has_value());
    CHECK(modelled.rows[0][*level] == Value(std::int64_t{48}));
    CHECK(modelled.rows[0][*modelled.column_index("character_friends.id")] ==
          Value(std::int64_t{2052}));

    // An alias renames a side in filters, orders and the result.
    auto aliased        = friends_join();
    aliased.left.alias  = "f";
    aliased.right.alias = "c";
    const auto short_names =
        schemata::select_rows(*db, aliased, where::eq("f.character_id", 2) && where::lt("c.id", 52));
    CHECK_EQ(short_names.rows.size(), std::size_t{1});
    CHECK_EQ(short_names.columns[4], std::string("c.name"));
}

/// Order, limit and offset, bound.
inline void join_by_name_orders_and_pages(const OpenFn& open) {
    auto db = open();
    join_roundtrip::seed_friends(*db);

    schemata::JoinReadOptions page;
    page.order_by = {OrderBy::desc("characters.name")};
    page.limit    = 5;
    page.offset   = 2;
    const auto rows = schemata::select_rows(
        *db, friends_join(), where::eq("character_friends.character_id", 1), page);
    CHECK_EQ(rows.rows.size(), std::size_t{5});
    CHECK(rows.rows[0][4] == Value("c49"));
    CHECK(rows.rows[4][4] == Value("c45"));

    schemata::JoinReadOptions tail;
    tail.order_by = {OrderBy::asc("character_friends.id")};
    tail.offset   = 48;
    const auto rest = schemata::select_rows(
        *db, friends_join(), where::eq("character_friends.character_id", 1), tail);
    CHECK_EQ(rest.rows.size(), std::size_t{2});
    CHECK(rest.rows[1][4] == Value("c51"));
}

/// What a join by name refuses, with the reason, before anything is sent.
inline void join_by_name_refusals(const OpenFn& open) {
    auto db = open();
    join_roundtrip::seed_friends(*db);
    const auto& model = join_roundtrip::friends_model();
    using schemata::query_build_error;

    // An unknown column, against the model; and an unknown table, as a
    // qualifier naming neither side, or one the schema does not have.
    auto unknown = friends_join();
    unknown.right.columns = {"id", "nickname"};
    CHECK(message_of<query_build_error>([&] { (void)schemata::select_rows(*db, model, unknown); })
              .find("no column 'nickname'") != std::string::npos);
    CHECK(message_of<query_build_error>([&] {
              (void)schemata::select_rows(*db, model, friends_join(),
                                          where::eq("characters.nope", 1));
          }).find("no column 'nope'") != std::string::npos);
    const auto stranger = message_of<query_build_error>([&] {
        (void)schemata::select_rows(*db, friends_join(), where::eq("guilds.id", 1));
    });
    CHECK(stranger.find("'guilds' is neither side") != std::string::npos);
    auto missing        = friends_join();
    missing.right.table = "no_such_characters";
    CHECK_THROWS_AS((void)schemata::select_rows(*db, missing), std::exception);

    // An empty ON.
    auto no_on = friends_join();
    no_on.on.clear();
    CHECK(message_of<query_build_error>([&] { (void)schemata::select_rows(*db, no_on); })
              .find("no ON condition") != std::string::npos);

    // A bare column: ambiguous without a model, and with one where both map
    // it; one only one side maps is taken.
    const auto bare = message_of<query_build_error>([&] {
        (void)schemata::select_rows(*db, friends_join(), where::eq("character_id", 1));
    });
    CHECK(bare.find("ambiguous") != std::string::npos);
    CHECK(bare.find("'character_friends.character_id'") != std::string::npos);
    CHECK(message_of<query_build_error>([&] {
              (void)schemata::select_rows(*db, model, friends_join(), where::eq("id", 1));
          }).find("ambiguous") != std::string::npos);
    schemata::JoinReadOptions by_bare;
    by_bare.order_by = {OrderBy::asc("name")};
    CHECK(message_of<query_build_error>([&] {
              (void)schemata::select_rows(*db, model, friends_join(), {}, by_bare);
          }).find("ambiguous") != std::string::npos);
    CHECK_EQ(schemata::select_rows(*db, model, friends_join(), where::eq("character_id", 1))
                 .rows.size(),
             std::size_t{50});

    // Two sides of one name, no columns without a model, an alias with a dot.
    auto twice        = friends_join();
    twice.right.alias = "Character_Friends";
    CHECK(message_of<query_build_error>([&] { (void)schemata::select_rows(*db, twice); })
              .find("give one side an alias") != std::string::npos);
    auto unnamed = friends_join();
    unnamed.left.columns.clear();
    CHECK(message_of<query_build_error>([&] { (void)schemata::select_rows(*db, unnamed); })
              .find("names no columns") != std::string::npos);
    auto dotted       = friends_join();
    dotted.left.alias = "a.b";
    CHECK(message_of<query_build_error>([&] { (void)schemata::select_rows(*db, dotted); })
              .find("holds a dot") != std::string::npos);

    // SQLite is one database: a target schema is refused, on either side.
    if (db->dialect() == schemata::Dialect::sqlite) {
        auto targeted               = friends_join();
        targeted.right.target.schema = "main";
        CHECK_THROWS_AS((void)schemata::select_rows(*db, targeted), schemata::schema_error);
    }
}

} // namespace sch_test::rows_join_roundtrip
