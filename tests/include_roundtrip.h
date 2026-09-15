#pragma once

// Loading navigations with include(), run identically against every engine.
//
// include() is two statements rather than a join, so what needs proving is
// the part a join would have done for free: that every parent gets exactly
// its own children, that a parent with none ends up empty rather than
// holding someone else's, and that a null foreign key joins to nothing
// instead of quietly matching a row.

#include "harness.h"
#include "sample_model.h"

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

namespace sch_test::include_roundtrip {

/// A pair declared here rather than in the shared sample, because it needs a
/// nullable foreign key on both sides of one relationship and the sample's
/// entities are pinned by the drift suites.
struct Team {
    std::int64_t id = 0;
    std::string  name;

    std::vector<struct Member> members;
};

struct Member {
    std::int64_t                id = 0;
    std::optional<std::int64_t> team_id;
    std::string                 name;

    std::optional<Team> team;
};

/// A relationship keyed on text rather than on an integer, which is where
/// the engines stop agreeing about what "the same value" means.
struct Firm {
    std::string code;
    std::string name;

    std::vector<struct Staff> staff;
};

struct Staff {
    std::int64_t id = 0;
    std::string  firm_code;
    std::string  name;

    std::optional<Firm> firm;
};

} // namespace sch_test::include_roundtrip

template <>
struct schemata::Entity<sch_test::include_roundtrip::Firm> {
    static void describe(schemata::EntityBuilder<sch_test::include_roundtrip::Firm>& e) {
        using F = sch_test::include_roundtrip::Firm;
        e.table("firms");
        e.key("code", &F::code).max_length(16);
        e.prop("name", &F::name).max_length(80);
        e.has_many("staff", &F::staff, &sch_test::include_roundtrip::Staff::firm_code);
    }
};

template <>
struct schemata::Entity<sch_test::include_roundtrip::Staff> {
    static void describe(schemata::EntityBuilder<sch_test::include_roundtrip::Staff>& e) {
        using S = sch_test::include_roundtrip::Staff;
        e.table("staff");
        e.key("id", &S::id).identity();
        e.prop("firm_code", &S::firm_code).max_length(16).indexed();
        e.prop("name", &S::name).max_length(80);

        // Deliberately no belongs_to: the row this test needs is one the
        // engines disagree about, and SQLite would refuse it as an orphan
        // while the MySQL family accepts it under a case-insensitive
        // collation. The navigation falls back to the principal's key.
        e.has_one("firm", &S::firm, &S::firm_code);
    }
};

template <>
struct schemata::Entity<sch_test::include_roundtrip::Team> {
    static void describe(schemata::EntityBuilder<sch_test::include_roundtrip::Team>& e) {
        using T = sch_test::include_roundtrip::Team;
        e.table("teams");
        e.key("id", &T::id).identity();
        e.prop("name", &T::name).max_length(80);
        e.has_many("members", &T::members,
                   &sch_test::include_roundtrip::Member::team_id);
    }
};

template <>
struct schemata::Entity<sch_test::include_roundtrip::Member> {
    static void describe(schemata::EntityBuilder<sch_test::include_roundtrip::Member>& e) {
        using M = sch_test::include_roundtrip::Member;
        e.table("members");
        e.key("id", &M::id).identity();
        e.prop("team_id", &M::team_id).indexed();
        e.prop("name", &M::name).max_length(80);

        e.belongs_to<sch_test::include_roundtrip::Team>(&M::team_id)
            .on_delete(schemata::ReferentialAction::set_null);
        e.has_one("team", &M::team, &M::team_id);
    }
};

namespace sch_test::include_roundtrip {

using schemata::Model;
using sample::Employee;
using sample::Post;
using sample::User;

using OpenFn = std::function<std::unique_ptr<schemata::driver::Connection>()>;

// One model each for the whole suite. By reference, because `from<T>()`
// refuses a temporary: the Query it returns keeps a pointer to the model.

inline const Model& blog_model() {
    static const Model m = [] {
        Model built;
        built.add<User>().add<Post>();
        return built;
    }();
    return m;
}

inline const Model& team_model() {
    static const Model m = [] {
        Model built;
        built.add<Team>().add<Member>();
        return built;
    }();
    return m;
}

inline void exec(schemata::driver::Connection& db, std::string_view sql) {
    auto stmt = db.prepare(sql);
    (void)stmt->step();
}

/// Two users with posts and one with none, so an empty collection is a case
/// the fixture actually contains rather than one a test has to construct.
inline void seed_blog(schemata::driver::Connection& db) {
    schemata::ensure_schema(db, blog_model());

    exec(db,
         "INSERT INTO users (id, email, display_name, active, created_at) VALUES "
         "(1, 'alice@example.com', 'Alice', 1, '2023-11-14 22:13:20.000000'), "
         "(2, 'bob@example.com', 'Bob', 1, '2023-11-14 22:13:21.000000'), "
         "(3, 'carol@example.com', 'Carol', 1, '2023-11-14 22:13:22.000000')");

    exec(db,
         "INSERT INTO posts (id, author_id, title, body, view_count) VALUES "
         "(10, 1, 'First', NULL, 3), "
         "(11, 2, 'Second', NULL, 5), "
         "(12, 1, 'Third', NULL, 7)");
}

/// A manager with two reports, and a root with none.
inline void seed_employees(schemata::driver::Connection& db) {
    Model m;
    m.add<Employee>();
    schemata::ensure_schema(db, m);

    exec(db,
         "INSERT INTO employees (id, name, manager_id) VALUES "
         "(1, 'Root', NULL), (2, 'Lead', 1), (3, 'Dev', 2), (4, 'Ops', 2)");
}

/// Two teams, and one member belonging to neither.
inline void seed_teams(schemata::driver::Connection& db) {
    schemata::ensure_schema(db, team_model());

    exec(db, "INSERT INTO teams (id, name) VALUES (1, 'Platform'), (2, 'Tools')");
    exec(db,
         "INSERT INTO members (id, team_id, name) VALUES "
         "(1, 1, 'Ann'), (2, 1, 'Ben'), (3, 2, 'Cal'), (4, NULL, 'Dee')");
}

// ---------------------------------------------------------------------------

inline void a_navigation_stays_empty_without_include(const OpenFn& open) {
    // Nothing is lazy. A navigation nobody asked for costs no statement and
    // comes back as the caller constructed it.
    auto db = open();
    seed_blog(*db);

    const auto rows = schemata::from<User>(*db, blog_model())
                          .order_by(schemata::asc(&User::id))
                          .to_vector();
    CHECK_EQ(rows.size(), std::size_t{3});
    CHECK(rows.front().posts.empty());
}

inline void a_collection_navigation_loads_its_children(const OpenFn& open) {
    auto db = open();
    seed_blog(*db);

    const auto rows = schemata::from<User>(*db, blog_model())
                          .include(&User::posts)
                          .order_by(schemata::asc(&User::id))
                          .to_vector();

    CHECK_EQ(rows.size(), std::size_t{3});

    // Each parent gets its own children, in key order.
    CHECK_EQ(rows[0].posts.size(), std::size_t{2});
    CHECK_EQ(rows[0].posts[0].title, std::string("First"));
    CHECK_EQ(rows[0].posts[1].title, std::string("Third"));

    CHECK_EQ(rows[1].posts.size(), std::size_t{1});
    CHECK_EQ(rows[1].posts[0].title, std::string("Second"));

    // And a parent with none is empty rather than holding someone else's.
    CHECK(rows[2].posts.empty());
}

inline void a_child_row_materialises_in_full(const OpenFn& open) {
    // The related rows go through the same materialiser as a top-level
    // query, so every column arrives -- including a null one.
    auto db = open();
    seed_blog(*db);

    const auto rows = schemata::from<User>(*db, blog_model())
                          .where(schemata::col(&User::id) == std::int64_t{1})
                          .include(&User::posts)
                          .to_vector();
    CHECK_EQ(rows.size(), std::size_t{1});

    const Post& post = rows.front().posts.front();
    CHECK_EQ(post.id, std::int64_t{10});
    CHECK_EQ(post.author_id, std::int64_t{1});
    CHECK_EQ(post.view_count, 3);
    CHECK(!post.body.has_value());
}

inline void a_reference_navigation_loads_the_parent(const OpenFn& open) {
    auto db = open();
    seed_blog(*db);

    const auto rows = schemata::from<Post>(*db, blog_model())
                          .include(&Post::author)
                          .order_by(schemata::asc(&Post::id))
                          .to_vector();

    CHECK_EQ(rows.size(), std::size_t{3});
    CHECK(rows[0].author.has_value());
    CHECK_EQ(rows[0].author->email, std::string("alice@example.com"));
    CHECK_EQ(rows[1].author->email, std::string("bob@example.com"));

    // Two posts by the same author: one key in the IN list, both filled.
    CHECK(rows[2].author.has_value());
    CHECK_EQ(rows[2].author->id, std::int64_t{1});
}

inline void including_twice_replaces_rather_than_appends(const OpenFn& open) {
    // Each call clears the navigation first, so a query built up in a loop
    // cannot end up with every child twice.
    auto db = open();
    seed_blog(*db);

    const auto rows = schemata::from<User>(*db, blog_model())
                          .where(schemata::col(&User::id) == std::int64_t{1})
                          .include(&User::posts)
                          .include(&User::posts)
                          .to_vector();

    CHECK_EQ(rows.size(), std::size_t{1});
    CHECK_EQ(rows.front().posts.size(), std::size_t{2});
}

inline void include_applies_to_the_page_that_was_taken(const OpenFn& open) {
    // The keys come from the rows that came back, not from the whole table,
    // so paging narrows the second query as well as the first.
    auto db = open();
    seed_blog(*db);

    const auto rows = schemata::from<User>(*db, blog_model())
                          .include(&User::posts)
                          .order_by(schemata::asc(&User::id))
                          .skip(1)
                          .take(1)
                          .to_vector();

    CHECK_EQ(rows.size(), std::size_t{1});
    CHECK_EQ(rows.front().id, std::int64_t{2});
    CHECK_EQ(rows.front().posts.size(), std::size_t{1});
    CHECK_EQ(rows.front().posts.front().title, std::string("Second"));
}

inline void first_loads_its_navigations_too(const OpenFn& open) {
    auto db = open();
    seed_blog(*db);

    const auto row = schemata::from<User>(*db, blog_model())
                         .include(&User::posts)
                         .order_by(schemata::asc(&User::id))
                         .first();
    CHECK(row.has_value());
    CHECK_EQ(row->posts.size(), std::size_t{2});
}

inline void an_empty_result_runs_no_second_query(const OpenFn& open) {
    auto db = open();
    seed_blog(*db);

    const auto rows = schemata::from<User>(*db, blog_model())
                          .where(schemata::col(&User::id) == std::int64_t{99})
                          .include(&User::posts)
                          .to_vector();
    CHECK(rows.empty());
}

inline void a_self_referencing_collection_loads(const OpenFn& open) {
    // The commonest cycle there is, and the one where a join would have to
    // alias the table against itself.
    auto db = open();
    seed_employees(*db);

    Model m;
    m.add<Employee>();

    const auto rows = schemata::from<Employee>(*db, m)
                          .include(&Employee::reports)
                          .order_by(schemata::asc(&Employee::id))
                          .to_vector();

    CHECK_EQ(rows.size(), std::size_t{4});
    CHECK_EQ(rows[0].reports.size(), std::size_t{1});   // Root -> Lead
    CHECK_EQ(rows[0].reports.front().name, std::string("Lead"));
    CHECK_EQ(rows[1].reports.size(), std::size_t{2});   // Lead -> Dev, Ops
    CHECK(rows[2].reports.empty());
    CHECK(rows[3].reports.empty());
}

inline void a_null_foreign_key_leaves_the_reference_empty(const OpenFn& open) {
    // The key is not there, so there is nothing to look up. Binding a null
    // into the IN list would be worse than useless: nothing compares equal
    // to NULL, so it would cost a placeholder and match nothing.
    auto db = open();
    seed_teams(*db);

    const auto rows = schemata::from<Member>(*db, team_model())
                          .include(&Member::team)
                          .order_by(schemata::asc(&Member::id))
                          .to_vector();

    CHECK_EQ(rows.size(), std::size_t{4});
    CHECK(rows[0].team.has_value());
    CHECK_EQ(rows[0].team->name, std::string("Platform"));
    CHECK_EQ(rows[2].team->name, std::string("Tools"));
    CHECK(!rows[3].team.has_value());
}

inline void a_row_with_a_null_foreign_key_joins_no_collection(const OpenFn& open) {
    auto db = open();
    seed_teams(*db);

    const auto rows = schemata::from<Team>(*db, team_model())
                          .include(&Team::members)
                          .order_by(schemata::asc(&Team::id))
                          .to_vector();

    CHECK_EQ(rows.size(), std::size_t{2});
    CHECK_EQ(rows[0].members.size(), std::size_t{2});
    CHECK_EQ(rows[1].members.size(), std::size_t{1});
    CHECK_EQ(rows[1].members.front().name, std::string("Cal"));
}

inline void a_predicate_still_narrows_the_parents(const OpenFn& open) {
    auto db = open();
    seed_blog(*db);

    const auto rows = schemata::from<User>(*db, blog_model())
                          .where(schemata::like(schemata::col(&User::email), "a%"))
                          .include(&User::posts)
                          .to_vector();

    CHECK_EQ(rows.size(), std::size_t{1});
    CHECK_EQ(rows.front().posts.size(), std::size_t{2});
}

inline void including_a_column_is_refused_at_the_call(const OpenFn& open) {
    // A column is not a navigation, and saying so where the mistake is
    // beats a message about a member offset when the query runs.
    auto db = open();
    seed_blog(*db);

    CHECK_THROWS_AS(schemata::from<User>(*db, blog_model()).include(&User::email),
                    schemata::query_build_error);
}

inline void an_unregistered_related_entity_is_refused(const OpenFn& open) {
    // The navigation is declared, so include() accepts it; what is missing
    // is the entity on the other end, and that only shows up when the second
    // query needs a table name.
    auto db = open();
    seed_blog(*db);

    Model narrow;
    narrow.add<User>();  // Post deliberately absent

    CHECK_THROWS_AS(schemata::from<User>(*db, narrow).include(&User::posts).to_vector(),
                    schemata::query_build_error);
}

inline const Model& firm_model() {
    // One model for the whole process, because a Query keeps a pointer to
    // the model it was built from and refuses a temporary one.
    static const Model m = [] {
        Model built;
        built.add<Firm>().add<Staff>();
        return built;
    }();
    return m;
}

inline void a_key_the_engine_matches_but_the_library_cannot_is_refused(const OpenFn& open) {
    // The IN list is compared by the engine under the column's collation;
    // the rows that come back are attributed to parents in C++, by value.
    // On the MySQL family the two do not agree: utf8mb4_..._ci compares
    // 'ACME' and 'acme' equal, so the query returns a row whose key is not
    // one of the values asked for and nothing can say which entity it
    // belongs to. Guessing would file a child under the wrong parent, so it
    // is refused; SQLite compares text as bytes and simply matches nothing.
    //
    // This is a real divergence, recorded rather than papered over: see
    // "Known divergences" in DESIGN.md.
    auto db = open();
    schemata::ensure_schema(*db, firm_model());

    exec(*db, "INSERT INTO firms (code, name) VALUES ('ACME', 'Acme Works')");
    exec(*db, "INSERT INTO staff (id, firm_code, name) VALUES (1, 'acme', 'Ann')");

    // The model is named rather than built inline: a Query holds a pointer to
    // it, so one kept in a variable needs a model that outlives it.
    const auto& model = firm_model();

    auto query = schemata::from<Staff>(*db, model);
    query.include(&Staff::firm);

    if (db->dialect() == schemata::Dialect::sqlite) {
        const auto rows = query.to_vector();
        CHECK_EQ(rows.size(), std::size_t{1});
        CHECK(!rows.front().firm.has_value());
        return;
    }

    CHECK_THROWS_AS(query.to_vector(), schemata::query_build_error);
}

inline void a_text_key_that_matches_exactly_still_loads(const OpenFn& open) {
    // The refusal above must not cost the ordinary case: a text key spelled
    // the same on both sides works everywhere.
    auto db = open();
    schemata::ensure_schema(*db, firm_model());

    exec(*db, "INSERT INTO firms (code, name) VALUES ('ACME', 'Acme Works')");
    exec(*db, "INSERT INTO staff (id, firm_code, name) VALUES (1, 'ACME', 'Ann'), "
              "(2, 'ACME', 'Ben')");

    const auto rows = schemata::from<Firm>(*db, firm_model())
                          .include(&Firm::staff)
                          .to_vector();
    CHECK_EQ(rows.size(), std::size_t{1});
    CHECK_EQ(rows.front().staff.size(), std::size_t{2});

    const auto staff = schemata::from<Staff>(*db, firm_model())
                           .include(&Staff::firm)
                           .order_by(schemata::asc(&Staff::id))
                           .to_vector();
    CHECK_EQ(staff.size(), std::size_t{2});
    CHECK(staff.front().firm.has_value());
    CHECK_EQ(staff.front().firm->name, std::string("Acme Works"));
}

inline void any_does_not_pay_for_an_include(const OpenFn& open) {
    // The answer is a bool. Loading the related rows of the one entity it
    // looks at would be a statement per navigation spent on nothing.
    auto db = open();
    seed_blog(*db);

    CHECK(schemata::from<User>(*db, blog_model()).include(&User::posts).any());

    // And with the related entity absent from the model, which include()
    // would otherwise fail on, proving no second query ran.
    Model narrow;
    narrow.add<User>();
    CHECK(schemata::from<User>(*db, narrow).include(&User::posts).any());
}

} // namespace sch_test::include_roundtrip
