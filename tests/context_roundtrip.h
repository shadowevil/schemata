#pragma once

// Context and transactions, run identically against every engine.
//
// Context is a convenience over Query, ChangeTracker and ensure_schema, so
// what needs proving here is the part it adds: that a transaction rolls back
// when it is not committed, that save_changes joins an open transaction
// rather than nesting one, and that a lease-backed Context talks to the same
// database the pool does.

#include "harness.h"
#include "sample_model.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include <schemata/context/context.h>
#include <schemata/context/pool.h>
#include <schemata/core/error.h>
#include <schemata/model/entity.h>

namespace sch_test::context_roundtrip {

using schemata::Context;
using schemata::Model;
using sample::Post;
using sample::User;

using OpenFn = std::function<std::unique_ptr<schemata::driver::Connection>()>;

inline Model blog_model() {
    Model m;
    m.add<User>().add<Post>();
    return m;
}

inline User make_user(std::string_view email) {
    User u;
    u.email        = std::string(email);
    u.display_name = "Someone";
    u.active       = true;
    u.created_at   = schemata::timestamp{std::chrono::microseconds{1'700'000'000'000'000LL}};
    return u;
}

// ---------------------------------------------------------------------------

inline void a_context_builds_and_queries(const OpenFn& open) {
    auto       db = open();
    const auto model = blog_model();
    Context    ctx(*db, model);

    ctx.ensure_schema();
    CHECK(ctx.verify_schema().empty());

    User u = make_user("bob@example.com");
    ctx.add(u);
    CHECK_EQ(ctx.save_changes(), std::size_t{1});

    CHECK_EQ(ctx.query<User>().count(), std::int64_t{1});
}

inline void find_loads_a_row_by_key(const OpenFn& open) {
    auto       db    = open();
    const auto model = blog_model();
    Context    ctx(*db, model);
    ctx.ensure_schema();

    User u = make_user("bob@example.com");
    ctx.add(u);
    ctx.save_changes();

    const auto found = ctx.find<User>(u.id);
    CHECK(found.has_value());
    CHECK_EQ(found->email, std::string("bob@example.com"));

    // A key that is not there is an ordinary outcome, not a fault.
    CHECK(!ctx.find<User>(u.id + 1000).has_value());
}

inline void a_committed_transaction_keeps_its_work(const OpenFn& open) {
    auto       db    = open();
    const auto model = blog_model();
    Context    ctx(*db, model);
    ctx.ensure_schema();

    User u = make_user("bob@example.com");
    {
        auto tx = ctx.begin();
        ctx.add(u);
        ctx.save_changes();
        tx.commit();
    }

    CHECK_EQ(ctx.query<User>().count(), std::int64_t{1});
}

inline void an_uncommitted_transaction_rolls_back(const OpenFn& open) {
    // The whole reason the guard exists: an early return or a thrown
    // exception between BEGIN and COMMIT must not leave the work half done
    // or the connection inside an open transaction.
    auto       db    = open();
    const auto model = blog_model();
    Context    ctx(*db, model);
    ctx.ensure_schema();

    User u = make_user("bob@example.com");
    {
        auto tx = ctx.begin();
        ctx.add(u);
        ctx.save_changes();
        // tx goes out of scope without a commit
    }

    CHECK_EQ(ctx.query<User>().count(), std::int64_t{0});

    // The connection is usable afterwards, which it would not be if the
    // transaction had been left open.
    ctx.tracker().clear();
    User other = make_user("carol@example.com");
    ctx.add(other);
    CHECK_NOTHROW(ctx.save_changes());
    CHECK_EQ(ctx.query<User>().count(), std::int64_t{1});
}

inline void save_changes_joins_an_open_transaction(const OpenFn& open) {
    // Neither engine nests transactions, and they fail differently: SQLite
    // refuses a second BEGIN, while MySQL's START TRANSACTION silently
    // commits whatever was in flight. Either way a save that opened its own
    // would break the caller's.
    auto       db    = open();
    const auto model = blog_model();
    Context    ctx(*db, model);
    ctx.ensure_schema();

    User first  = make_user("a@example.com");
    User second = make_user("b@example.com");

    {
        auto tx = ctx.begin();
        ctx.add(first);
        CHECK_NOTHROW(ctx.save_changes());
        ctx.add(second);
        CHECK_NOTHROW(ctx.save_changes());
        // No commit: both saves belong to this transaction, so both go.
    }

    CHECK_EQ(ctx.query<User>().count(), std::int64_t{0});
}

inline void the_transaction_helper_commits_on_success(const OpenFn& open) {
    auto       db    = open();
    const auto model = blog_model();
    Context    ctx(*db, model);
    ctx.ensure_schema();

    User u = make_user("bob@example.com");
    ctx.transaction([&] {
        ctx.add(u);
        ctx.save_changes();
    });

    CHECK_EQ(ctx.query<User>().count(), std::int64_t{1});
}

inline void the_transaction_helper_rolls_back_on_a_throw(const OpenFn& open) {
    auto       db    = open();
    const auto model = blog_model();
    Context    ctx(*db, model);
    ctx.ensure_schema();

    User u = make_user("bob@example.com");
    CHECK_THROWS_AS(ctx.transaction([&] {
                        ctx.add(u);
                        ctx.save_changes();
                        throw schemata::query_build_error("deliberate");
                    }),
                    schemata::query_build_error);

    CHECK_EQ(ctx.query<User>().count(), std::int64_t{0});

    // And the Context knows it is no longer inside a transaction, so the
    // next save opens one of its own rather than running bare.
    ctx.tracker().clear();
    User other = make_user("carol@example.com");
    ctx.add(other);
    CHECK_NOTHROW(ctx.save_changes());
    CHECK_EQ(ctx.query<User>().count(), std::int64_t{1});
}

inline void the_transaction_helper_returns_a_value(const OpenFn& open) {
    auto       db    = open();
    const auto model = blog_model();
    Context    ctx(*db, model);
    ctx.ensure_schema();

    User u = make_user("bob@example.com");
    const auto id = ctx.transaction([&] {
        ctx.add(u);
        ctx.save_changes();
        return u.id;
    });

    CHECK(id > 0);
    CHECK(ctx.find<User>(id).has_value());
}

inline void a_context_over_a_pool_lease_shares_the_database(const OpenFn& open) {
    // The intended shape: a long-lived pool, and a cheap Context per unit of
    // work over one lease.
    schemata::ConnectionPool pool([&] { return open(); });
    const auto               model = blog_model();

    {
        Context ctx(pool.acquire(), model);
        ctx.ensure_schema();
        User u = make_user("bob@example.com");
        ctx.add(u);
        ctx.save_changes();
    }

    // The lease came back, and a new Context over it sees the same rows.
    CHECK_EQ(pool.in_use(), std::size_t{0});
    Context later(pool.acquire(), model);
    CHECK_EQ(later.query<User>().count(), std::int64_t{1});
}

inline void a_failed_save_inside_a_transaction_leaves_it_retryable(const OpenFn& open) {
    // save_within deliberately does not swallow the failure or re-baseline,
    // so the caller's rollback and a retry still see the same pending
    // changes.
    auto       db    = open();
    const auto model = blog_model();
    Context    ctx(*db, model);
    ctx.ensure_schema();

    User first  = make_user("same@example.com");
    User second = make_user("same@example.com");  // email is unique

    {
        auto tx = ctx.begin();
        ctx.add(first);
        ctx.add(second);
        CHECK_THROWS_AS(ctx.save_changes(), schemata::constraint_violation);
    }

    CHECK_EQ(ctx.query<User>().count(), std::int64_t{0});
    CHECK_EQ(ctx.tracker().tracked(), std::size_t{2});
}

inline void a_save_inside_a_rolled_back_transaction_stays_pending(const OpenFn& open) {
    // The half that failing saves already covered and succeeding ones did
    // not. save_within() applied the insert and baselined it immediately, so
    // when the caller's transaction rolled back the row went away while the
    // tracker went on believing the entity was an ordinary saved row. The
    // obvious retry then emitted an UPDATE that matched nothing and reported
    // success, and the insert could never be issued again.
    auto       db    = open();
    const auto model = blog_model();
    Context    ctx(*db, model);
    ctx.ensure_schema();

    User u = make_user("retry@example.com");

    {
        auto tx = ctx.begin();
        ctx.add(u);
        CHECK_EQ(ctx.save_changes(), std::size_t{1});
        CHECK_EQ(ctx.query<User>().count(), std::int64_t{1});
        // No commit: the scope rolls back on the way out.
    }

    CHECK_EQ(ctx.query<User>().count(), std::int64_t{0});

    // Still an insert waiting to happen, not a row believed to exist.
    CHECK_EQ(ctx.tracker().tracked(), std::size_t{1});

    // The generated key went back with it. An entity still holding the id of
    // a row that never survived would hand it to a child on the retry.
    CHECK_EQ(u.id, std::int64_t{0});

    const auto applied = ctx.save_changes();
    CHECK_EQ(applied, std::size_t{1});
    CHECK_EQ(ctx.query<User>().count(), std::int64_t{1});
    CHECK(u.id != 0);
}

inline void a_committed_transaction_still_baselines_the_save(const OpenFn& open) {
    // The other direction, so that deferring the baseline does not simply
    // move the bug: once the transaction commits, saving again must be a
    // no-op rather than inserting the row a second time.
    auto       db    = open();
    const auto model = blog_model();
    Context    ctx(*db, model);
    ctx.ensure_schema();

    User u = make_user("once@example.com");

    ctx.transaction([&] {
        ctx.add(u);
        CHECK_EQ(ctx.save_changes(), std::size_t{1});
        // Twice inside one transaction is a no-op too: the first save is
        // staged, not forgotten.
        CHECK_EQ(ctx.save_changes(), std::size_t{0});
    });

    CHECK_EQ(ctx.save_changes(), std::size_t{0});
    CHECK_EQ(ctx.query<User>().count(), std::int64_t{1});
}

inline void a_second_transaction_on_one_context_is_refused(const OpenFn& open) {
    // Transaction's own documentation has always said neither engine nests:
    // SQLite refuses a second BEGIN, and MySQL's START TRANSACTION silently
    // commits whatever was in flight. Nothing enforced it, so on the MySQL
    // family the inner BEGIN committed the outer's work and the outer's
    // rollback then had nothing left to undo.
    auto       db    = open();
    const auto model = blog_model();
    Context    ctx(*db, model);
    ctx.ensure_schema();

    User u = make_user("outer@example.com");

    {
        auto outer = ctx.begin();
        ctx.add(u);
        CHECK_EQ(ctx.save_changes(), std::size_t{1});

        CHECK_THROWS_AS((void)ctx.begin(), schemata::query_build_error);
        CHECK_THROWS_AS(ctx.transaction([] {}), schemata::query_build_error);

        outer.rollback();
    }

    // The outer transaction's own work did not survive its own rollback.
    CHECK_EQ(ctx.query<User>().count(), std::int64_t{0});

    // And the Context is usable again once the scope is gone.
    CHECK_NOTHROW(ctx.transaction([] {}));
}

} // namespace sch_test::context_roundtrip
