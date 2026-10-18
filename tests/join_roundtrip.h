#pragma once

// Two-table joins (SCH-0049), run identically against every engine.
//
// What needs proving is what a join can get quietly wrong: a column both
// tables map arriving in the wrong entity, a filter or an order resolved
// against the wrong side, and -- for a left join -- a missing row read back
// as a row of defaults.

#include "harness.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <schemata/context/context.h>
#include <schemata/core/error.h>
#include <schemata/driver/driver.h>
#include <schemata/model/entity.h>
#include <schemata/query/join.h>
#include <schemata/schema/manage.h>

namespace sch_test::join_roundtrip {

/// Both map `id` and `name`, so the collision case is the fixture's own.
struct Character {
    std::int64_t id = 0;
    std::string  name;
    int          level = 0;
};

struct CharacterFriend {
    std::int64_t id                 = 0;
    std::int64_t character_id       = 0;
    std::int64_t other_character_id = 0;
    std::string  name;
};

/// A two-column key, joined on both columns.
struct Bag {
    std::int64_t owner = 0;
    int          slot  = 0;
    std::string  label;
};

struct Gem {
    std::int64_t id    = 0;
    std::int64_t owner = 0;
    int          slot  = 0;
    std::string  kind;
};

} // namespace sch_test::join_roundtrip

template <>
struct schemata::Entity<sch_test::join_roundtrip::Character> {
    static void describe(schemata::EntityBuilder<sch_test::join_roundtrip::Character>& e) {
        using C = sch_test::join_roundtrip::Character;
        e.table("characters");
        e.key("id", &C::id);
        e.prop("name", &C::name).max_length(40);
        e.prop("level", &C::level);
    }
};

template <>
struct schemata::Entity<sch_test::join_roundtrip::CharacterFriend> {
    static void describe(
        schemata::EntityBuilder<sch_test::join_roundtrip::CharacterFriend>& e) {
        using F = sch_test::join_roundtrip::CharacterFriend;
        e.table("character_friends");
        e.key("id", &F::id);
        e.prop("character_id", &F::character_id).indexed();
        e.prop("other_character_id", &F::other_character_id);
        e.prop("name", &F::name).max_length(40);
    }
};

template <>
struct schemata::Entity<sch_test::join_roundtrip::Bag> {
    static void describe(schemata::EntityBuilder<sch_test::join_roundtrip::Bag>& e) {
        using B = sch_test::join_roundtrip::Bag;
        e.table("bags");
        e.key("owner", &B::owner);
        e.key("slot", &B::slot);
        e.prop("label", &B::label).max_length(40);
    }
};

template <>
struct schemata::Entity<sch_test::join_roundtrip::Gem> {
    static void describe(schemata::EntityBuilder<sch_test::join_roundtrip::Gem>& e) {
        using G = sch_test::join_roundtrip::Gem;
        e.table("gems");
        e.key("id", &G::id);
        e.prop("owner", &G::owner);
        e.prop("slot", &G::slot);
        e.prop("kind", &G::kind).max_length(40);
    }
};

namespace sch_test::join_roundtrip {

using schemata::col;
using schemata::Model;

using OpenFn = std::function<std::unique_ptr<schemata::driver::Connection>()>;

inline const Model& friends_model() {
    static const Model m = [] {
        Model built;
        built.add<Character>().add<CharacterFriend>();
        return built;
    }();
    return m;
}

inline const Model& bags_model() {
    static const Model m = [] {
        Model built;
        built.add<Bag>().add<Gem>();
        return built;
    }();
    return m;
}

inline void exec(schemata::driver::Connection& db, std::string_view sql) {
    auto stmt = db.prepare(sql);
    (void)stmt->step();
}

inline schemata::Predicate friend_on() {
    return col(&CharacterFriend::other_character_id) == col(&Character::id);
}

/// Characters 1..60, named `c01`..`c60` at level 100 - id. Character 1 has
/// 50 friends (2..51), character 2 has three (1, 52, 53), and one friend row
/// of character 2 points at a character that does not exist (999).
inline void seed_friends(schemata::driver::Connection& db) {
    schemata::ensure_schema(db, friends_model());

    std::string chars = "INSERT INTO characters (id, name, level) VALUES ";
    for (int i = 1; i <= 60; ++i) {
        if (i != 1) {
            chars += ", ";
        }
        const std::string name = (i < 10 ? "c0" : "c") + std::to_string(i);
        chars += "(" + std::to_string(i) + ", '" + name + "', " + std::to_string(100 - i) + ")";
    }
    exec(db, chars);

    std::string friends =
        "INSERT INTO character_friends (id, character_id, other_character_id, name) VALUES ";
    for (int i = 2; i <= 51; ++i) {
        if (i != 2) {
            friends += ", ";
        }
        friends += "(" + std::to_string(1000 + i) + ", 1, " + std::to_string(i) + ", 'nick" +
                   std::to_string(i) + "')";
    }
    friends += ", (2001, 2, 1, 'pal'), (2052, 2, 52, 'pal52'), (2053, 2, 53, 'pal53'), "
               "(2999, 2, 999, 'ghost')";
    exec(db, friends);
}

// ---------------------------------------------------------------------------

inline void fifty_friends_with_names_in_one_statement(const OpenFn& open) {
    auto db = open();
    seed_friends(*db);

    const auto q = schemata::join<CharacterFriend, Character>(*db, friends_model(), friend_on())
                       .where(col(&CharacterFriend::character_id) == std::int64_t{1})
                       .order_by(&Character::name);

    // One statement: the whole list is a single SELECT over both tables.
    const auto sql = q.to_sql().text;
    CHECK(sql.find("INNER JOIN") != std::string::npos);
    CHECK_EQ(sql.find("SELECT", 1), std::string::npos);

    const auto rows = q.to_vector();
    CHECK_EQ(rows.size(), std::size_t{50});
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const auto& [link, other] = rows[i];
        const std::int64_t expected = static_cast<std::int64_t>(i) + 2;
        CHECK_EQ(link.character_id, std::int64_t{1});
        CHECK_EQ(link.other_character_id, expected);
        CHECK_EQ(other.id, expected);
        const std::string name = (expected < 10 ? "c0" : "c") + std::to_string(expected);
        CHECK_EQ(other.name, name);
        CHECK_EQ(other.level, static_cast<int>(100 - expected));
    }
    CHECK_EQ(q.count(), std::int64_t{50});
}

inline void colliding_columns_land_on_their_own_side(const OpenFn& open) {
    // Both tables map `id` and `name`; each must arrive in its own entity.
    auto db = open();
    seed_friends(*db);

    const auto row = schemata::join<CharacterFriend, Character>(*db, friends_model(), friend_on())
                         .where(col(&CharacterFriend::id) == std::int64_t{1007})
                         .first();
    CHECK(row.has_value());
    CHECK_EQ(row->first.id, std::int64_t{1007});
    CHECK_EQ(row->first.name, std::string("nick7"));
    CHECK_EQ(row->second.id, std::int64_t{7});
    CHECK_EQ(row->second.name, std::string("c07"));

    // And the select list aliases them apart.
    const auto sql = schemata::join<CharacterFriend, Character>(*db, friends_model(), friend_on())
                         .to_sql()
                         .text;
    CHECK(sql.find("l0") != std::string::npos);
    CHECK(sql.find("r0") != std::string::npos);
}

inline void a_filter_on_either_side_narrows(const OpenFn& open) {
    auto db = open();
    seed_friends(*db);

    // Right side: friends of character 1 whose level is at least 90 -- ids
    // 2..10.
    const auto right = schemata::join<CharacterFriend, Character>(*db, friends_model(), friend_on())
                           .where(col(&CharacterFriend::character_id) == std::int64_t{1})
                           .where(col(&Character::level) >= 90)
                           .order_by(&Character::id)
                           .to_vector();
    CHECK_EQ(right.size(), std::size_t{9});
    CHECK_EQ(right.front().second.id, std::int64_t{2});
    CHECK_EQ(right.back().second.id, std::int64_t{10});

    // Left side: character 2's list. The friend row pointing at 999 has no
    // match and an inner join drops it.
    const auto left = schemata::join<CharacterFriend, Character>(*db, friends_model(), friend_on())
                          .where(col(&CharacterFriend::character_id) == std::int64_t{2})
                          .order_by(&CharacterFriend::id)
                          .to_vector();
    CHECK_EQ(left.size(), std::size_t{3});
    CHECK_EQ(left[0].second.name, std::string("c01"));
    CHECK_EQ(left[1].second.name, std::string("c52"));
    CHECK_EQ(left[2].first.name, std::string("pal53"));
}

inline void order_and_take_page_the_join(const OpenFn& open) {
    auto db = open();
    seed_friends(*db);

    const auto rows = schemata::join<CharacterFriend, Character>(*db, friends_model(), friend_on())
                          .where(col(&CharacterFriend::character_id) == std::int64_t{1})
                          .order_by(schemata::desc(&Character::level))
                          .take(5)
                          .skip(2)
                          .to_vector();
    CHECK_EQ(rows.size(), std::size_t{5});
    // Levels descend with id ascending: 98 (id 2), 97, ... -- skip two.
    CHECK_EQ(rows.front().second.id, std::int64_t{4});
    CHECK_EQ(rows.back().second.id, std::int64_t{8});
}

inline void an_empty_join_returns_no_rows(const OpenFn& open) {
    auto db = open();
    seed_friends(*db);

    auto q = schemata::join<CharacterFriend, Character>(*db, friends_model(), friend_on())
                 .where(col(&CharacterFriend::character_id) == std::int64_t{42});
    CHECK(q.to_vector().empty());
    CHECK(!q.first().has_value());
    CHECK_EQ(q.count(), std::int64_t{0});
}

inline void a_multi_column_key_joins_on_every_column(const OpenFn& open) {
    auto db = open();
    schemata::ensure_schema(*db, bags_model());
    exec(*db, "INSERT INTO bags (owner, slot, label) VALUES "
              "(1, 1, 'pouch'), (1, 2, 'satchel'), (2, 1, 'sack')");
    exec(*db, "INSERT INTO gems (id, owner, slot, kind) VALUES "
              "(10, 1, 1, 'ruby'), (11, 1, 2, 'opal'), (12, 2, 1, 'jade'), (13, 2, 2, 'onyx')");

    const auto rows =
        schemata::join<Gem, Bag>(*db, bags_model(), col(&Gem::owner) == col(&Bag::owner))
            .on(col(&Gem::slot) == col(&Bag::slot))
            .order_by(&Gem::id)
            .to_vector();
    // Gem 13 sits in (2, 2), which no bag occupies.
    CHECK_EQ(rows.size(), std::size_t{3});
    CHECK_EQ(rows[0].second.label, std::string("pouch"));
    CHECK_EQ(rows[1].second.label, std::string("satchel"));
    CHECK_EQ(rows[2].second.label, std::string("sack"));
    CHECK_EQ(rows[2].first.kind, std::string("jade"));
}

inline void a_left_join_keeps_unmatched_rows_empty(const OpenFn& open) {
    auto db = open();
    seed_friends(*db);

    const auto rows =
        schemata::left_join<CharacterFriend, Character>(*db, friends_model(), friend_on())
            .where(col(&CharacterFriend::character_id) == std::int64_t{2})
            .order_by(&CharacterFriend::id)
            .to_vector();
    CHECK_EQ(rows.size(), std::size_t{4});
    CHECK(rows[0].second.has_value());
    CHECK_EQ(rows[0].second->name, std::string("c01"));
    CHECK_EQ(rows[3].first.name, std::string("ghost"));
    CHECK(!rows[3].second.has_value());
}

inline void a_member_of_neither_side_is_refused(const OpenFn& open) {
    auto db = open();
    seed_friends(*db);

    auto q = schemata::join<CharacterFriend, Character>(*db, friends_model(), friend_on())
                 .where(col(&Gem::kind) == std::string("ruby"));
    CHECK_THROWS_AS((void)q.to_vector(), schemata::query_build_error);

    // And a join with no condition at all is refused rather than run as a
    // cross join.
    auto bare =
        schemata::join<CharacterFriend, Character>(*db, friends_model(), schemata::Predicate{});
    CHECK_THROWS_AS((void)bare.to_vector(), schemata::query_build_error);
}

inline void skip_without_take_pages_from_the_offset(const OpenFn& open) {
    auto db = open();
    seed_friends(*db);

    const auto rows = schemata::join<CharacterFriend, Character>(*db, friends_model(), friend_on())
                          .where(col(&CharacterFriend::character_id) == std::int64_t{1})
                          .order_by(&Character::id)
                          .skip(45)
                          .to_vector();
    CHECK_EQ(rows.size(), std::size_t{5});
    CHECK_EQ(rows.front().second.id, std::int64_t{47});
    CHECK_EQ(rows.back().second.id, std::int64_t{51});
}

inline void count_ignores_take_and_skip(const OpenFn& open) {
    auto db = open();
    seed_friends(*db);

    const auto q = schemata::join<CharacterFriend, Character>(*db, friends_model(), friend_on())
                       .where(col(&CharacterFriend::character_id) == std::int64_t{1})
                       .order_by(&Character::id)
                       .take(3)
                       .skip(10);
    CHECK_EQ(q.to_vector().size(), std::size_t{3});
    CHECK_EQ(q.count(), std::int64_t{50});
}

inline void a_context_joins_and_left_joins(const OpenFn& open) {
    auto db = open();
    seed_friends(*db);
    schemata::Context ctx(*db, friends_model());

    const auto inner = ctx.join<CharacterFriend, Character>(friend_on())
                           .where(col(&CharacterFriend::character_id) == std::int64_t{2})
                           .order_by(&CharacterFriend::id)
                           .to_vector();
    CHECK_EQ(inner.size(), std::size_t{3});
    CHECK_EQ(inner[0].second.name, std::string("c01"));

    const auto left = ctx.left_join<CharacterFriend, Character>(friend_on())
                          .where(col(&CharacterFriend::character_id) == std::int64_t{2})
                          .order_by(&CharacterFriend::id)
                          .to_vector();
    CHECK_EQ(left.size(), std::size_t{4});
    CHECK(!left[3].second.has_value());
    const auto all = ctx.left_join<CharacterFriend, Character>(friend_on()).count();
    CHECK_EQ(all, std::int64_t{54});
}

inline void a_left_join_filter_on_the_right_drops_unmatched_rows(const OpenFn& open) {
    // WHERE semantics: a where() on B's columns is applied after the join,
    // so the rows with no B (NULL there) fail it and are dropped.
    auto db = open();
    seed_friends(*db);

    const auto filtered =
        schemata::left_join<CharacterFriend, Character>(*db, friends_model(), friend_on())
            .where(col(&CharacterFriend::character_id) == std::int64_t{2})
            .where(col(&Character::level) >= 50)
            .to_vector();
    CHECK_EQ(filtered.size(), std::size_t{1});
    CHECK_EQ(filtered[0].second->id, std::int64_t{1});

    // The same condition in on() narrows which B matches and keeps every A.
    const auto kept =
        schemata::left_join<CharacterFriend, Character>(*db, friends_model(), friend_on())
            .on(col(&Character::level) >= 50)
            .where(col(&CharacterFriend::character_id) == std::int64_t{2})
            .order_by(&CharacterFriend::id)
            .to_vector();
    CHECK_EQ(kept.size(), std::size_t{4});
    CHECK(kept[0].second.has_value());
    CHECK(!kept[1].second.has_value());
    CHECK(!kept[2].second.has_value());
    CHECK(!kept[3].second.has_value());
}

} // namespace sch_test::join_roundtrip
