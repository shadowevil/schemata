#pragma once

// Querying a live database, run identically against every engine.
//
// The schema suite proves Schemata can build a schema; this proves it can
// read rows back out of one. The interesting cases are the ones where the
// engines store something differently from how C++ spells it -- a boolean,
// a null, a timestamp with microseconds -- because those are where a
// materialiser quietly hands back the wrong value rather than failing.

#include "harness.h"
#include "sample_model.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <schemata/core/error.h>
#include <schemata/driver/driver.h>
#include <schemata/model/entity.h>
#include <schemata/query/query.h>
#include <schemata/schema/manage.h>

namespace sch_test::query_roundtrip {

using schemata::Model;
using sample::Post;
using sample::User;

using OpenFn = std::function<std::unique_ptr<schemata::driver::Connection>()>;

inline Model users_model() {
    Model m;
    m.add<User>().add<Post>();
    return m;
}

/// A timestamp with a non-zero microsecond field.
///
/// Deliberately not "now": a fixed instant makes a precision loss show up as
/// a mismatch rather than as a value that merely looks plausible.
inline schemata::timestamp sample_instant(int seconds_offset = 0) {
    using namespace std::chrono;
    return schemata::timestamp{microseconds{1'700'000'000'000'000LL} +
                               seconds{seconds_offset} + microseconds{123'456}};
}

/// Insert one user through the driver, since there is no writing API yet.
inline void insert_user(schemata::driver::Connection& db,
                        std::int64_t                  id,
                        std::string_view              email,
                        std::optional<std::string>    display_name,
                        bool                          active,
                        schemata::timestamp           created_at) {
    auto stmt = db.prepare(
        "INSERT INTO users (id, email, display_name, active, created_at) "
        "VALUES (?, ?, ?, ?, ?)");
    stmt->bind(0, id);
    stmt->bind(1, email);
    if (display_name) {
        stmt->bind(2, std::string_view{*display_name});
    } else {
        stmt->bind_null(2);
    }
    stmt->bind(3, active);
    stmt->bind(4, std::string_view{schemata::format_timestamp(created_at)});
    (void)stmt->step();
}

/// Three users, in an order that is not the order any test asks for.
inline void seed(schemata::driver::Connection& db) {
    schemata::ensure_schema(db, users_model());
    insert_user(db, 2, "bob@example.com", "Bob", true, sample_instant(20));
    insert_user(db, 1, "alice@example.com", std::nullopt, true, sample_instant(10));
    insert_user(db, 3, "carol@example.com", "Carol", false, sample_instant(30));
}

// ---------------------------------------------------------------------------

inline void every_column_materialises(const OpenFn& open) {
    auto db = open();
    seed(*db);

    const auto rows = schemata::from<User>(*db, users_model())
                          .where(schemata::col(&User::id) == 2)
                          .to_vector();

    CHECK_EQ(rows.size(), std::size_t{1});
    const User& u = rows.front();
    CHECK_EQ(u.id, std::int64_t{2});
    CHECK_EQ(u.email, std::string("bob@example.com"));
    CHECK(u.display_name.has_value());
    CHECK_EQ(*u.display_name, std::string("Bob"));
    CHECK(u.active);
}

inline void a_null_column_materialises_as_nullopt(const OpenFn& open) {
    // std::optional is how a column is made nullable, so the round trip has
    // to preserve the difference between absent and empty.
    auto db = open();
    seed(*db);

    const auto alice = schemata::from<User>(*db, users_model())
                           .where(schemata::col(&User::id) == 1)
                           .first();

    CHECK(alice.has_value());
    CHECK(!alice->display_name.has_value());
}

inline void a_boolean_survives_being_stored_as_a_number(const OpenFn& open) {
    // Neither engine has a boolean type: SQLite stores an integer and MySQL
    // a TINYINT(1). A materialiser that asked for a bool directly would get
    // whatever the driver decided to hand back.
    auto db = open();
    seed(*db);

    const auto model  = users_model();
    const auto active = schemata::from<User>(*db, model)
                            .where(schemata::col(&User::active) == true)
                            .to_vector();
    CHECK_EQ(active.size(), std::size_t{2});
    for (const User& u : active) {
        CHECK(u.active);
    }

    const auto inactive = schemata::from<User>(*db, model)
                              .where(schemata::col(&User::active) == false)
                              .to_vector();
    CHECK_EQ(inactive.size(), std::size_t{1});
    CHECK(!inactive.front().active);
}

inline void a_timestamp_keeps_its_microseconds(const OpenFn& open) {
    // The failure this guards is a silent truncation to whole seconds, which
    // looks right in every log and wrong in every comparison.
    auto db = open();
    seed(*db);

    const auto bob = schemata::from<User>(*db, users_model())
                         .where(schemata::col(&User::id) == 2)
                         .first();

    CHECK(bob.has_value());
    CHECK(bob->created_at == sample_instant(20));
}

inline void ordering_is_applied_by_the_database(const OpenFn& open) {
    auto db = open();
    seed(*db);

    const auto rows = schemata::from<User>(*db, users_model())
                          .order_by(schemata::asc(&User::email))
                          .to_vector();

    CHECK_EQ(rows.size(), std::size_t{3});
    CHECK_EQ(rows[0].email, std::string("alice@example.com"));
    CHECK_EQ(rows[1].email, std::string("bob@example.com"));
    CHECK_EQ(rows[2].email, std::string("carol@example.com"));
}

inline void descending_order_reverses_it(const OpenFn& open) {
    auto db = open();
    seed(*db);

    const auto rows = schemata::from<User>(*db, users_model())
                          .order_by(schemata::desc(&User::id))
                          .to_vector();
    CHECK_EQ(rows.front().id, std::int64_t{3});
    CHECK_EQ(rows.back().id, std::int64_t{1});
}

inline void take_and_skip_page_the_result(const OpenFn& open) {
    auto db = open();
    seed(*db);

    const auto model = users_model();
    const auto page  = schemata::from<User>(*db, model)
                          .order_by(schemata::asc(&User::id))
                          .skip(1)
                          .take(1)
                          .to_vector();

    CHECK_EQ(page.size(), std::size_t{1});
    CHECK_EQ(page.front().id, std::int64_t{2});

    // Skipping without taking has to work too, since neither engine accepts
    // a bare OFFSET.
    const auto rest = schemata::from<User>(*db, model)
                          .order_by(schemata::asc(&User::id))
                          .skip(1)
                          .to_vector();
    CHECK_EQ(rest.size(), std::size_t{2});
}

inline void count_ignores_paging(const OpenFn& open) {
    auto db = open();
    seed(*db);

    const auto n = schemata::from<User>(*db, users_model())
                       .where(schemata::col(&User::active) == true)
                       .take(1)
                       .count();
    CHECK_EQ(n, std::int64_t{2});
}

inline void first_returns_nothing_when_no_row_matches(const OpenFn& open) {
    // A row that is not there is an ordinary outcome, not a fault, so it is
    // spelled as an empty optional rather than an exception (D11).
    auto db = open();
    seed(*db);

    const auto none = schemata::from<User>(*db, users_model())
                          .where(schemata::col(&User::email) == "nobody@example.com")
                          .first();
    CHECK(!none.has_value());
}

inline void composed_predicates_reach_the_database_intact(const OpenFn& open) {
    auto db = open();
    seed(*db);

    using schemata::col;
    const auto rows =
        schemata::from<User>(*db, users_model())
            .where((col(&User::id) == 1 || col(&User::id) == 3) && col(&User::active) == true)
            .to_vector();

    // Parenthesisation matters: without it this would read as
    // `id = 1 OR (id = 3 AND active)` and return carol as well.
    CHECK_EQ(rows.size(), std::size_t{1});
    CHECK_EQ(rows.front().id, std::int64_t{1});
}

inline void in_and_like_run_against_the_server(const OpenFn& open) {
    auto db = open();
    seed(*db);

    const auto model = users_model();
    const auto some  = schemata::from<User>(*db, model)
                          .where(schemata::in(schemata::col(&User::id), {1, 3}))
                          .to_vector();
    CHECK_EQ(some.size(), std::size_t{2});

    const auto matched = schemata::from<User>(*db, model)
                             .where(schemata::like(schemata::col(&User::email), "b%"))
                             .to_vector();
    CHECK_EQ(matched.size(), std::size_t{1});
    CHECK_EQ(matched.front().email, std::string("bob@example.com"));

    // An empty set returns nothing rather than failing to parse.
    const std::vector<std::int64_t> nothing;
    CHECK_EQ(schemata::from<User>(*db, model)
                 .where(schemata::in(schemata::col(&User::id), nothing))
                 .count(),
             std::int64_t{0});
}

inline void a_null_test_finds_the_null_row(const OpenFn& open) {
    auto db = open();
    seed(*db);

    const auto rows = schemata::from<User>(*db, users_model())
                          .where(schemata::is_null(schemata::col(&User::display_name)))
                          .to_vector();
    CHECK_EQ(rows.size(), std::size_t{1});
    CHECK_EQ(rows.front().id, std::int64_t{1});
}

inline void a_comparand_is_never_interpolated(const OpenFn& open) {
    // The end-to-end proof of what the emitter tests assert structurally:
    // this string matches no row and damages nothing.
    auto db = open();
    seed(*db);

    const auto model = users_model();
    const auto rows  = schemata::from<User>(*db, model)
                          .where(schemata::col(&User::email) == "' OR 1=1 --")
                          .to_vector();
    CHECK(rows.empty());

    // Every row is still there.
    CHECK_EQ(schemata::from<User>(*db, model).count(), std::int64_t{3});
}

inline void remove_deletes_only_matching_rows(const OpenFn& open) {
    auto db = open();
    seed(*db);

    const auto model   = users_model();
    auto       deleted = schemata::from<User>(*db, model)
                       .where(schemata::col(&User::active) == false)
                       .remove();

    CHECK_EQ(deleted, std::int64_t{1});
    CHECK_EQ(schemata::from<User>(*db, model).count(), std::int64_t{2});
}

inline void an_empty_table_yields_an_empty_vector(const OpenFn& open) {
    auto db = open();
    schemata::ensure_schema(*db, users_model());

    const auto rows = schemata::from<User>(*db, users_model()).to_vector();
    CHECK(rows.empty());
    CHECK_EQ(schemata::from<User>(*db, users_model()).count(), std::int64_t{0});
}

} // namespace sch_test::query_roundtrip
