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
#include <clocale>
#include <cstdint>
#include <functional>
#include <limits>
#include <locale>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

#include <schemata/context/context.h>
#include <schemata/core/error.h>
#include <schemata/driver/driver.h>
#include <schemata/model/entity.h>
#include <schemata/query/query.h>
#include <schemata/schema/manage.h>

namespace sch_test::query_roundtrip {

/// A measurement, for the floating-point cases the sample model has no
/// column for.
struct Reading {
    std::int64_t          id = 0;
    double                d  = 0.0;
    std::optional<double> maybe;
};

/// Whole numbers, for totals and averages over an integer column.
struct Tally {
    std::int64_t id     = 0;
    std::int64_t amount = 0;
};

/// An exact column, for the answers a server sends as digits rather than as
/// a float.
struct Priced {
    std::int64_t id     = 0;
    double       amount = 0.0;
};

} // namespace sch_test::query_roundtrip

template <>
struct schemata::Entity<sch_test::query_roundtrip::Tally> {
    static void describe(schemata::EntityBuilder<sch_test::query_roundtrip::Tally>& e) {
        e.table("tallies");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, amount);
    }
};

template <>
struct schemata::Entity<sch_test::query_roundtrip::Priced> {
    static void describe(schemata::EntityBuilder<sch_test::query_roundtrip::Priced>& e) {
        e.table("prices");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, amount).decimal(10, 2);
    }
};

template <>
struct schemata::Entity<sch_test::query_roundtrip::Reading> {
    static void describe(schemata::EntityBuilder<sch_test::query_roundtrip::Reading>& e) {
        e.table("readings");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, d);
        SCH_PROP(e, maybe);
    }
};

namespace sch_test::query_roundtrip {

using schemata::Model;
using sample::Post;
using sample::User;

using OpenFn = std::function<std::unique_ptr<schemata::driver::Connection>()>;

/// One model for the whole suite. By reference, because `from<T>()` refuses
/// a temporary: the Query it returns keeps a pointer to the model.
inline const Model& users_model() {
    static const Model m = [] {
        Model built;
        built.add<User>().add<Post>();
        return built;
    }();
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

inline void a_boolean_column_holding_another_number_is_refused(const OpenFn& open) {
    // A bool member read any non-zero number as true, so a TINYINT(1) holding
    // 5 came back true and was written back as 1 by the next save -- a change
    // to the application's data that nobody asked for. Refused instead, by
    // column and value, so the member can be mapped as the integer it is.
    auto db = open();
    seed(*db);
    (void)schemata::execute_sql(*db, "UPDATE users SET active = 5 WHERE id = 2");

    std::string said;
    try {
        (void)schemata::from<User>(*db, users_model()).to_vector();
    } catch (const schemata::conversion_error& e) {
        said = e.what();
    }
    CHECK(!said.empty());
    CHECK(said.find("users.active") != std::string::npos);
    CHECK(said.find('5') != std::string::npos);

    // The rows that hold what a bool can hold still read.
    (void)schemata::execute_sql(*db, "UPDATE users SET active = 1 WHERE id = 2");
    CHECK_EQ(schemata::from<User>(*db, users_model()).to_vector().size(), std::size_t{3});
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


// ---------------------------------------------------------------------------
// Aggregates, projection, bulk update, relationship filters and raw SQL.
//
// The query builder can express these without a database; what needs a live
// server is whether the three engines agree about the answer. Every test here
// exists because one of them could plausibly disagree.
// ---------------------------------------------------------------------------

/// Three posts across two of the three users, so one user has none.
///
/// The view counts are 3, 7 and 5: distinct, not in insertion order, and
/// summing to 15 -- so a total, a maximum and a per-author grouping each have
/// a different right answer and none of them can be produced by accident.
inline void seed_posts(schemata::driver::Connection& db) {
    auto stmt = db.prepare(
        "INSERT INTO posts (id, author_id, title, body, view_count) VALUES "
        "(10, 1, 'First', NULL, 3), "
        "(11, 1, 'Second', NULL, 7), "
        "(12, 2, 'Third', NULL, 5)");
    (void)stmt->step();
}

inline void seed_blog(schemata::driver::Connection& db) {
    seed(db);
    seed_posts(db);
}

inline void aggregates_agree_with_the_rows(const OpenFn& open) {
    auto       db    = open();
    const auto model = users_model();
    seed_blog(*db);

    auto posts = [&] { return schemata::from<Post>(*db, model); };

    const auto total = posts().sum(&Post::view_count);
    CHECK(total.has_value());
    CHECK_EQ(*total, std::int64_t{15});

    const auto mean = posts().avg(&Post::view_count);
    CHECK(mean.has_value());
    CHECK_EQ(*mean, 5.0);

    const auto lowest = posts().minimum(&Post::view_count);
    CHECK(lowest.has_value());
    CHECK_EQ(*lowest, std::int32_t{3});

    const auto highest = posts().maximum(&Post::view_count);
    CHECK(highest.has_value());
    CHECK_EQ(*highest, std::int32_t{7});

    CHECK_EQ(posts().count(), std::int64_t{3});
    CHECK_EQ(posts().count(&Post::view_count), std::int64_t{3});
    // Two distinct authors across three posts.
    CHECK_EQ(posts().count_distinct(&Post::author_id), std::int64_t{2});
}

inline void an_aggregate_respects_the_filter(const OpenFn& open) {
    auto       db    = open();
    const auto model = users_model();
    seed_blog(*db);

    const auto total = schemata::from<Post>(*db, model)
                           .where(schemata::col(&Post::author_id) == std::int64_t{1})
                           .sum(&Post::view_count);

    CHECK(total.has_value());
    CHECK_EQ(*total, std::int64_t{10});
}

inline void an_aggregate_over_no_rows_is_null_and_not_zero(const OpenFn& open) {
    // SUM of nothing is not zero, and reporting it as zero would turn "no
    // sales this month" into "sales of nothing this month" -- the same number
    // a real zero would give, with no way to tell them apart.
    auto       db    = open();
    const auto model = users_model();
    seed_blog(*db);

    auto none = [&] {
        return schemata::from<Post>(*db, model)
            .where(schemata::col(&Post::author_id) == std::int64_t{999});
    };

    CHECK(!none().sum(&Post::view_count).has_value());
    CHECK(!none().avg(&Post::view_count).has_value());
    CHECK(!none().minimum(&Post::view_count).has_value());
    CHECK(!none().maximum(&Post::view_count).has_value());

    // COUNT is the exception, and is zero rather than null.
    CHECK_EQ(none().count(), std::int64_t{0});
    CHECK_EQ(none().count(&Post::view_count), std::int64_t{0});
}

inline void an_average_reads_the_same_under_a_comma_decimal_locale(const OpenFn& open) {
    // The MySQL family answered AVG with DECIMAL, which arrives as text. Read
    // with strtod under a locale whose decimal separator is a comma, "4.7500"
    // stops at the point and becomes 4 -- no error, only a smaller number.
    // The locale is the calling program's to set, never the library's, so the
    // answer must not depend on it.
    //
    // An average is taken over DOUBLE on the MySQL family now and comes back
    // as a float, so the text reader is pinned by the decimal test below.
    // This keeps its place for the number itself, which every engine agrees
    // on whatever locale the program is in.
    auto       db    = open();
    const auto model = users_model();
    seed_blog(*db);
    (void)db->prepare("INSERT INTO posts (id, author_id, title, body, view_count) "
                      "VALUES (13, 2, 'Fourth', NULL, 4)")
        ->step();

    struct Restore {
        std::string name;
        ~Restore() { std::setlocale(LC_ALL, name.c_str()); }
    } restore{std::setlocale(LC_ALL, nullptr)};

    bool comma = false;
    for (const char* name : {"de_DE.UTF-8", "de_DE.utf8", "de_DE", "German_Germany.1252",
                             "fr_FR.UTF-8", "fr_FR.utf8", "French_France.1252"}) {
        if (std::setlocale(LC_NUMERIC, name) != nullptr &&
            std::localeconv()->decimal_point[0] == ',') {
            comma = true;
            break;
        }
    }
    if (!comma) {
        SKIP("no locale with a comma decimal separator is installed");
    }

    // 3, 7, 5 and 4: a mean with a fraction, exact in binary.
    const auto mean = schemata::from<Post>(*db, model).avg(&Post::view_count);
    CHECK(mean.has_value());
    CHECK_EQ(*mean, 4.75);
}

inline void a_decimal_reads_the_same_under_a_comma_decimal_locale(const OpenFn& open) {
    // A DECIMAL is exact, so a server answers a total over one with digits
    // rather than with a float and the driver reads those digits itself. A
    // reader that follows the program's locale stops at the point under a
    // comma decimal separator: "4.75" becomes 4, and a quarter goes missing
    // with no error to say so. The locale belongs to the calling program,
    // never to the library, so the answer must not depend on it.
    auto  db = open();
    Model model;
    model.add<Priced>();
    schemata::ensure_schema(*db, model);
    schemata::Context ctx(*db, model);

    std::vector<Priced> rows(2);
    rows[0].amount = 4.75;
    rows[1].amount = 0.50;
    for (Priced& row : rows) {
        ctx.add(row);
    }
    CHECK_EQ(ctx.save_changes(), std::size_t{2});

    // Both locales, and put back however this leaves: the C one a strtod
    // follows, and the C++ one a stream takes when nothing imbues it.
    // locale::global sets the C locale too where the locale has a name.
    struct Restore {
        std::locale streams;
        std::string c;
        ~Restore() {
            std::locale::global(streams);
            std::setlocale(LC_ALL, c.c_str());
        }
    } restore{std::locale(), std::setlocale(LC_ALL, nullptr)};

    bool comma = false;
    for (const char* name : {"de_DE.UTF-8", "de_DE.utf8", "de_DE", "German_Germany.1252",
                             "fr_FR.UTF-8", "fr_FR.utf8", "French_France.1252"}) {
        try {
            const std::locale candidate(name);
            if (std::use_facet<std::numpunct<char>>(candidate).decimal_point() == ',') {
                std::locale::global(candidate);
                comma = true;
                break;
            }
        } catch (const std::runtime_error&) {
            // Not installed here. The next name may be.
        }
    }
    if (!comma) {
        SKIP("no locale with a comma decimal separator is installed");
    }

    // Asked for as a double, so the decimal comes back through the reader
    // this is about. A total with a fraction, so a misread cannot land on the
    // right number by rounding.
    const auto total = schemata::rows_from_sql<double>(*db, "SELECT SUM(amount) FROM prices");
    CHECK_EQ(total.size(), std::size_t{1});
    if (!total.empty()) {
        CHECK_EQ(total.front(), 5.25);
    }

    // And a single value, which no total could be covering for.
    const auto largest = schemata::rows_from_sql<double>(*db, "SELECT MAX(amount) FROM prices");
    CHECK_EQ(largest.size(), std::size_t{1});
    if (!largest.empty()) {
        CHECK_EQ(largest.front(), 4.75);
    }
}

inline void an_average_of_whole_numbers_reads_the_same_on_every_engine(const OpenFn& open) {
    // The MySQL family averaged whole numbers as DECIMAL, rounded to the four
    // places div_precision_increment allows: 1, 1 and 2 came back as 1.3333
    // there and as 1.3333333333333333 on SQLite. The same query gave a
    // different number, with nothing to say it had been rounded.
    auto  db = open();
    Model model;
    model.add<Tally>();
    schemata::ensure_schema(*db, model);
    schemata::Context ctx(*db, model);

    std::vector<Tally> rows(3);
    rows[0].amount = 1;
    rows[1].amount = 1;
    rows[2].amount = 2;
    for (Tally& row : rows) {
        ctx.add(row);
    }
    CHECK_EQ(ctx.save_changes(), std::size_t{3});

    const auto mean = ctx.query<Tally>().avg(&Tally::amount);
    CHECK(mean.has_value());
    if (mean) {
        CHECK_EQ(*mean, 4.0 / 3.0);
    }
}

inline void a_projection_returns_only_what_it_names(const OpenFn& open) {
    auto       db    = open();
    const auto model = users_model();
    seed_blog(*db);

    // One item comes back as a plain vector rather than one-element tuples.
    const auto emails = schemata::from<User>(*db, model)
                            .order_by(&User::id)
                            .select(&User::email);

    CHECK_EQ(emails.size(), std::size_t{3});
    CHECK_EQ(emails.front(), std::string("alice@example.com"));

    // Two or more come back as tuples, in the order named.
    const auto pairs = schemata::from<User>(*db, model)
                           .order_by(&User::id)
                           .select(&User::id, &User::email);

    CHECK_EQ(pairs.size(), std::size_t{3});
    CHECK_EQ(std::get<0>(pairs.front()), std::int64_t{1});
    CHECK_EQ(std::get<1>(pairs.front()), std::string("alice@example.com"));

    // A nullable column keeps its optional through the projection, so absent
    // and empty stay different.
    const auto names = schemata::from<User>(*db, model)
                           .order_by(&User::id)
                           .select(&User::display_name);
    CHECK_EQ(names.size(), std::size_t{3});
    CHECK(!names.front().has_value());
}

inline void a_grouped_query_returns_one_row_per_group(const OpenFn& open) {
    auto       db    = open();
    const auto model = users_model();
    seed_blog(*db);

    const auto rows = schemata::from<Post>(*db, model)
                          .group_by(&Post::author_id)
                          .order_by(&Post::author_id)
                          .select(&Post::author_id, schemata::count(),
                                  schemata::sum(&Post::view_count));

    CHECK_EQ(rows.size(), std::size_t{2});
    if (rows.size() != 2) {
        return;
    }

    CHECK_EQ(std::get<0>(rows[0]), std::int64_t{1});
    CHECK_EQ(std::get<1>(rows[0]), std::int64_t{2});
    CHECK(std::get<2>(rows[0]).has_value());
    CHECK_EQ(*std::get<2>(rows[0]), std::int64_t{10});

    CHECK_EQ(std::get<0>(rows[1]), std::int64_t{2});
    CHECK_EQ(std::get<1>(rows[1]), std::int64_t{1});
    CHECK_EQ(*std::get<2>(rows[1]), std::int64_t{5});
}

inline void having_narrows_the_groups_and_not_the_rows(const OpenFn& open) {
    // The distinction matters: a WHERE that dropped the same rows would leave
    // author 1 with one post rather than removing the group entirely.
    auto       db    = open();
    const auto model = users_model();
    seed_blog(*db);

    const auto rows = schemata::from<Post>(*db, model)
                          .group_by(&Post::author_id)
                          .having(schemata::count() > 1)
                          .select(&Post::author_id, schemata::count());

    CHECK_EQ(rows.size(), std::size_t{1});
    if (rows.empty()) {
        return;
    }
    CHECK_EQ(std::get<0>(rows.front()), std::int64_t{1});
    CHECK_EQ(std::get<1>(rows.front()), std::int64_t{2});
}

inline void a_grouped_result_can_be_ordered_by_its_aggregate(const OpenFn& open) {
    auto       db    = open();
    const auto model = users_model();
    seed_blog(*db);

    const auto rows = schemata::from<Post>(*db, model)
                          .group_by(&Post::author_id)
                          .order_by(schemata::desc(schemata::sum(&Post::view_count)))
                          .select(&Post::author_id, schemata::sum(&Post::view_count));

    CHECK_EQ(rows.size(), std::size_t{2});
    if (rows.size() != 2) {
        return;
    }
    // Author 1 totals 10 and author 2 totals 5, so the bigger one leads.
    CHECK_EQ(std::get<0>(rows[0]), std::int64_t{1});
    CHECK_EQ(std::get<0>(rows[1]), std::int64_t{2});
}

inline void distinct_collapses_repeated_values(const OpenFn& open) {
    auto       db    = open();
    const auto model = users_model();
    seed_blog(*db);

    // Three posts, two authors.
    const auto authors = schemata::from<Post>(*db, model)
                             .distinct()
                             .order_by(&Post::author_id)
                             .select(&Post::author_id);

    CHECK_EQ(authors.size(), std::size_t{2});

    // And count() has to count the result rows, not the table rows, or it
    // reports three for a result that has two.
    CHECK_EQ(schemata::from<Post>(*db, model).distinct().count(), std::int64_t{3});
}

inline void a_query_the_engines_would_disagree_about_is_refused(const OpenFn& open) {
    // A bare column beside an aggregate: the MySQL family refuses it under
    // ONLY_FULL_GROUP_BY, SQLite answers it from an arbitrary row of the
    // group. Schemata refuses it on every engine, so the same code fails in
    // the same place everywhere rather than passing here and diverging there.
    auto       db    = open();
    const auto model = users_model();
    seed_blog(*db);

    CHECK_THROWS_AS((void)schemata::from<Post>(*db, model)
                        .group_by(&Post::author_id)
                        .select(&Post::title, schemata::count()),
                    schemata::query_build_error);
}

inline void a_bulk_update_writes_every_matching_row(const OpenFn& open) {
    auto       db    = open();
    const auto model = users_model();
    seed_blog(*db);

    const auto changed = schemata::from<Post>(*db, model)
                             .where(schemata::col(&Post::author_id) == std::int64_t{1})
                             .update(schemata::set(&Post::view_count, 0),
                                     schemata::set(&Post::title, "Retracted"));

    CHECK_EQ(changed, std::int64_t{2});

    const auto retracted = schemata::from<Post>(*db, model)
                               .where(schemata::col(&Post::title) == "Retracted")
                               .count();
    CHECK_EQ(retracted, std::int64_t{2});

    // The row that did not match is untouched, which is the half a WHERE that
    // silently matched everything would still pass without.
    const auto other = schemata::from<Post>(*db, model)
                           .where(schemata::col(&Post::id) == std::int64_t{12})
                           .first();
    CHECK(other.has_value());
    if (other.has_value()) {
        CHECK_EQ(other->view_count, std::int32_t{5});
        CHECK_EQ(other->title, std::string("Third"));
    }
}

inline void a_bulk_update_can_write_a_null(const OpenFn& open) {
    auto       db    = open();
    const auto model = users_model();
    seed_blog(*db);

    (void)schemata::from<User>(*db, model)
        .where(schemata::col(&User::id) == std::int64_t{2})
        .update(schemata::set_null(&User::display_name));

    const auto bob = schemata::from<User>(*db, model)
                         .where(schemata::col(&User::id) == std::int64_t{2})
                         .first();
    CHECK(bob.has_value());
    if (bob.has_value()) {
        CHECK(!bob->display_name.has_value());
    }
}

inline void a_bulk_update_of_a_key_is_refused_on_every_engine(const OpenFn& open) {
    auto       db    = open();
    const auto model = users_model();
    seed_blog(*db);

    CHECK_THROWS_AS((void)schemata::from<Post>(*db, model).update(
                        schemata::set(&Post::id, std::int64_t{99})),
                    schemata::query_build_error);
}

inline void a_parent_can_be_filtered_by_a_child_column(const OpenFn& open) {
    // The gap this closes: before where_any() there was no expression for
    // this at all, because every emitted statement was a single-table SELECT.
    auto       db    = open();
    const auto model = users_model();
    seed_blog(*db);

    const auto popular = schemata::from<User>(*db, model)
                             .where_any(&User::posts, schemata::col(&Post::view_count) > 5)
                             .order_by(&User::id)
                             .to_vector();

    // Only author 1 has a post above five views.
    CHECK_EQ(popular.size(), std::size_t{1});
    if (!popular.empty()) {
        CHECK_EQ(popular.front().id, std::int64_t{1});
    }

    // With no predicate it is "has any related row at all".
    const auto authors =
        schemata::from<User>(*db, model).where_any(&User::posts).order_by(&User::id).to_vector();
    CHECK_EQ(authors.size(), std::size_t{2});
}

inline void where_none_finds_the_orphans(const OpenFn& open) {
    auto       db    = open();
    const auto model = users_model();
    seed_blog(*db);

    const auto silent = schemata::from<User>(*db, model).where_none(&User::posts).to_vector();
    CHECK_EQ(silent.size(), std::size_t{1});
    if (!silent.empty()) {
        CHECK_EQ(silent.front().id, std::int64_t{3});
    }

    // With a predicate it means "no related row satisfies this", which a row
    // with no related rows also satisfies -- so carol is still in the answer.
    const auto quiet = schemata::from<User>(*db, model)
                           .where_none(&User::posts, schemata::col(&Post::view_count) > 5)
                           .order_by(&User::id)
                           .to_vector();
    CHECK_EQ(quiet.size(), std::size_t{2});
}

inline void a_child_can_be_filtered_by_its_parent_column(const OpenFn& open) {
    // The other correlation direction. Post::author is a reference
    // navigation, so the key is on this side and the subquery selects the
    // parent -- the opposite of the collection case, and the one more likely
    // to be emitted backwards.
    auto       db    = open();
    const auto model = users_model();
    seed_blog(*db);

    // Carol (id 3) is the inactive user and has no posts; make bob inactive
    // so the filter has something to exclude.
    (void)schemata::from<User>(*db, model)
        .where(schemata::col(&User::id) == std::int64_t{2})
        .update(schemata::set(&User::active, false));

    const auto live = schemata::from<Post>(*db, model)
                          .where_any(&Post::author, schemata::col(&User::active) == true)
                          .order_by(&Post::id)
                          .to_vector();

    // Alice is still active and wrote posts 10 and 11; bob wrote 12.
    CHECK_EQ(live.size(), std::size_t{2});
    if (live.size() == 2) {
        CHECK_EQ(live[0].id, std::int64_t{10});
        CHECK_EQ(live[1].id, std::int64_t{11});
    }

    const auto dormant = schemata::from<Post>(*db, model)
                             .where_none(&Post::author, schemata::col(&User::active) == true)
                             .to_vector();
    CHECK_EQ(dormant.size(), std::size_t{1});
    if (!dormant.empty()) {
        CHECK_EQ(dormant.front().id, std::int64_t{12});
    }
}

inline void a_relationship_filter_does_not_duplicate_the_parent(const OpenFn& open) {
    // The reason this is an EXISTS and not a join: author 1 has two matching
    // posts, and a join would return that user twice.
    auto       db    = open();
    const auto model = users_model();
    seed_blog(*db);

    const auto rows = schemata::from<User>(*db, model)
                          .where_any(&User::posts, schemata::col(&Post::view_count) > 0)
                          .to_vector();

    CHECK_EQ(rows.size(), std::size_t{2});
    // And the count agrees with the row count, which it would not if the
    // statement fanned out.
    CHECK_EQ(schemata::from<User>(*db, model)
                 .where_any(&User::posts, schemata::col(&Post::view_count) > 0)
                 .count(),
             std::int64_t{2});
}

inline void a_relationship_filter_composes_with_an_ordinary_one(const OpenFn& open) {
    auto       db    = open();
    const auto model = users_model();
    seed_blog(*db);

    const auto rows = schemata::from<User>(*db, model)
                          .where(schemata::col(&User::active) == true)
                          .where_any(&User::posts, schemata::col(&Post::view_count) > 5)
                          .to_vector();

    CHECK_EQ(rows.size(), std::size_t{1});
}

inline void raw_sql_materialises_entities_by_name(const OpenFn& open) {
    // The select list is deliberately in a different order from the model, so
    // a positional read would put created_at in id and fail loudly -- or, on a
    // less lucky schema, quietly.
    auto       db    = open();
    const auto model = users_model();
    seed_blog(*db);

    const auto rows = schemata::from_sql<User>(
        *db, model,
        "SELECT created_at, active, display_name, email, id FROM users WHERE id = ?",
        {schemata::Value{std::int64_t{2}}});

    CHECK_EQ(rows.size(), std::size_t{1});
    if (rows.empty()) {
        return;
    }
    CHECK_EQ(rows.front().id, std::int64_t{2});
    CHECK_EQ(rows.front().email, std::string("bob@example.com"));
    CHECK(rows.front().display_name.has_value());
}

inline void raw_sql_missing_a_mapped_column_is_refused(const OpenFn& open) {
    // Reported by name rather than read as a null, because a null in a column
    // the model says is not nullable is a value nobody wrote.
    auto       db    = open();
    const auto model = users_model();
    seed_blog(*db);

    CHECK_THROWS_AS((void)schemata::from_sql<User>(*db, model, "SELECT id, email FROM users"),
                    schemata::query_build_error);
}

inline void raw_sql_reads_arbitrary_columns_as_the_types_named(const OpenFn& open) {
    auto db = open();
    seed_blog(*db);

    const auto rows = schemata::rows_from_sql<std::int64_t, std::int64_t>(
        *db,
        "SELECT author_id, SUM(view_count) FROM posts GROUP BY author_id ORDER BY author_id");

    CHECK_EQ(rows.size(), std::size_t{2});
    if (rows.size() != 2) {
        return;
    }
    CHECK_EQ(std::get<0>(rows[0]), std::int64_t{1});
    CHECK_EQ(std::get<1>(rows[0]), std::int64_t{10});

    // One type flattens, matching select().
    const auto ids = schemata::rows_from_sql<std::int64_t>(
        *db, "SELECT id FROM posts ORDER BY id");
    CHECK_EQ(ids.size(), std::size_t{3});
    CHECK_EQ(ids.front(), std::int64_t{10});
}

inline void raw_sql_asking_for_more_columns_than_it_returns_is_refused(const OpenFn& open) {
    auto db = open();
    seed_blog(*db);

    // Wrapped in a lambda because the comma in the template argument list
    // would otherwise be read as a second macro argument.
    const auto ask_for_two = [&] {
        (void)schemata::rows_from_sql<std::int64_t, std::string>(*db, "SELECT id FROM posts");
    };
    CHECK_THROWS_AS(ask_for_two(), schemata::query_build_error);
}

inline void execute_sql_binds_its_parameters(const OpenFn& open) {
    // The only parameterised write available without this is through an
    // entity, which means a one-off maintenance statement either interpolates
    // its values or does not run here at all.
    auto       db    = open();
    const auto model = users_model();
    seed_blog(*db);

    const auto changed =
        schemata::execute_sql(*db, "UPDATE posts SET title = ? WHERE author_id = ?",
                              {schemata::Value{std::string("Edited")},
                               schemata::Value{std::int64_t{1}}});
    CHECK_EQ(changed, std::int64_t{2});

    CHECK_EQ(schemata::from<Post>(*db, model)
                 .where(schemata::col(&Post::title) == "Edited")
                 .count(),
             std::int64_t{2});
}

inline void a_non_finite_value_compares_but_is_never_stored(const OpenFn& open) {
    // One rule, on every engine: infinity is a comparand like any other, NaN
    // is not a comparand at all, and neither is ever written to a column.
    //
    // It used to be three different answers. SQLite refused every non-finite
    // double at bind -- so `d < inf`, a plain "every finite value" filter,
    // threw there with a message about storing a value into a SELECT -- while
    // the MySQL family accepted the same query and ran it. And a write that
    // SQLite refused with the library's message reached the servers and came
    // back as their own error 1264.
    using schemata::col;
    using schemata::Value;

    auto  db = open();
    Model model;
    model.add<Reading>();
    schemata::ensure_schema(*db, model);
    schemata::Context ctx(*db, model);

    Reading seed_row;
    seed_row.d = 1.5;
    ctx.add(seed_row);
    CHECK_EQ(ctx.save_changes(), std::size_t{1});

    const double inf = std::numeric_limits<double>::infinity();
    const double nan = std::numeric_limits<double>::quiet_NaN();

    // Infinity compares, through the builder and through raw SQL alike.
    CHECK_EQ(ctx.query<Reading>().where(col(&Reading::d) < inf).count(), std::int64_t{1});
    CHECK_EQ(ctx.query<Reading>().where(col(&Reading::d) > -inf).count(), std::int64_t{1});
    CHECK_EQ(ctx.query<Reading>().where(col(&Reading::d) > inf).count(), std::int64_t{0});
    const std::vector<Value> below{Value{-inf}};
    CHECK_EQ(ctx.from_sql<Reading>("SELECT id, d, maybe FROM readings WHERE d > ?", below)
                 .size(),
             std::size_t{1});

    // NaN does not, and says so before anything reaches the engine.
    CHECK_THROWS_AS((void)(col(&Reading::d) == nan), schemata::query_build_error);
    const std::vector<Value> not_a_number{Value{nan}};
    CHECK_THROWS_AS(
        (void)ctx.from_sql<Reading>("SELECT id, d, maybe FROM readings WHERE d = ?", not_a_number),
        schemata::query_build_error);

    // An insert of each non-finite value, into the plain column and into the
    // nullable one, is refused by the library rather than by a server.
    for (const double bad : {inf, -inf, nan}) {
        Reading plain;
        plain.d = bad;
        ctx.add(plain);
        CHECK_THROWS_AS((void)ctx.save_changes(), schemata::query_build_error);
        ctx.forget(plain);

        Reading nullable;
        nullable.d     = 2.5;
        nullable.maybe = bad;
        ctx.add(nullable);
        CHECK_THROWS_AS((void)ctx.save_changes(), schemata::query_build_error);
        ctx.forget(nullable);
    }

    // The message names the column and talks about storing.
    {
        Reading plain;
        plain.d = inf;
        ctx.add(plain);
        try {
            (void)ctx.save_changes();
            CHECK(false);
        } catch (const schemata::query_build_error& e) {
            const std::string_view said = e.what();
            CHECK(said.find("readings.d") != std::string_view::npos);
            CHECK(said.find("positive infinity") != std::string_view::npos);
            CHECK(said.find("store") != std::string_view::npos);
        }
        ctx.forget(plain);
    }

    // A tracked update, the same.
    seed_row.d = -inf;
    CHECK_THROWS_AS((void)ctx.save_changes(), schemata::query_build_error);
    seed_row.d = 1.5;

    // A bulk update, whether the assignment came through set() or was built
    // by hand around it.
    CHECK_THROWS_AS((void)ctx.query<Reading>().update(schemata::set(&Reading::d, inf)),
                    schemata::query_build_error);
    const std::vector<schemata::Assignment> by_hand{
        schemata::Assignment{schemata::member_key(&Reading::maybe), Value{nan}}};
    CHECK_THROWS_AS((void)ctx.query<Reading>().update(by_hand), schemata::query_build_error);

    // And raw SQL that writes, which cannot tell a stored parameter from a
    // compared one and so holds every parameter to the storage rule.
    const std::vector<Value> stored{Value{inf}};
    CHECK_THROWS_AS((void)ctx.execute_sql("UPDATE readings SET d = ?", stored),
                    schemata::query_build_error);

    // Nothing got through any of them.
    const auto values = ctx.rows_from_sql<double>("SELECT d FROM readings");
    CHECK_EQ(values.size(), std::size_t{1});
    if (!values.empty()) {
        CHECK_EQ(values.front(), 1.5);
    }
}

inline void find_refuses_an_unsigned_key_its_column_cannot_hold(const OpenFn& open) {
    // where() and find() are two spellings of one lookup and must disagree
    // about nothing. They did here: find() cast every integral key to int64
    // before checking it, so the largest uint64 arrived at the guard as -1,
    // which an int64 key column holds perfectly well. where() refused the
    // same comparison; find() quietly answered that no such row exists.
    auto       db    = open();
    const auto model = users_model();
    seed(*db);
    schemata::Context ctx(*db, model);

    const auto umax = std::numeric_limits<std::uint64_t>::max();
    CHECK_THROWS_AS((void)(schemata::col(&User::id) == umax), schemata::query_build_error);
    CHECK_THROWS_AS((void)ctx.find<User>(umax), schemata::query_build_error);

    // An unsigned key that fits is an ordinary key.
    CHECK(ctx.find<User>(std::uint64_t{2}).has_value());
    CHECK(ctx.find<User>(2u).has_value());
    CHECK(!ctx.find<User>(std::uint64_t{99}).has_value());
}

inline void a_total_past_the_int64_range_raises_on_every_engine(const OpenFn& open) {
    // SQLite refuses this total with "integer overflow". The MySQL family
    // computes it as DECIMAL and holds it, and the driver read that text into
    // an int64 without asking whether it fit -- so both servers answered 0,
    // an ordinary-looking total for rows whose sum is eighteen quintillion.
    auto  db = open();
    Model model;
    model.add<Tally>();
    schemata::ensure_schema(*db, model);
    schemata::Context ctx(*db, model);

    std::vector<Tally> rows(2);
    rows[0].amount = std::numeric_limits<std::int64_t>::max() - 1;
    rows[1].amount = std::numeric_limits<std::int64_t>::max() - 2;
    for (Tally& row : rows) {
        ctx.add(row);
    }
    CHECK_EQ(ctx.save_changes(), std::size_t{2});

    try {
        const auto total = ctx.query<Tally>().sum(&Tally::amount);
        CHECK(false);
        (void)total;
    } catch (const schemata::query_error& e) {
        if (schemata::is_mysql_family(db->dialect())) {
            // Named, so a log says what the server actually answered.
            const std::string_view said = e.what();
            CHECK(said.find("18446744073709551611") != std::string_view::npos);
        }
    }
}

} // namespace sch_test::query_roundtrip
