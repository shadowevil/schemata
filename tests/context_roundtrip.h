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
#include <limits>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include <schemata/context/context.h>
#include <schemata/context/pool.h>
#include <schemata/core/error.h>
#include <schemata/model/entity.h>

namespace sch_test::context_roundtrip {

/// Two columns with defaults: one nullable, one not.
struct Defaulted {
    std::int64_t                id = 0;
    std::optional<std::int32_t> priority;
    std::int32_t                level = 0;
};

} // namespace sch_test::context_roundtrip

template <>
struct schemata::Entity<sch_test::context_roundtrip::Defaulted> {
    static void describe(schemata::EntityBuilder<sch_test::context_roundtrip::Defaulted>& e) {
        e.table("defaulted");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, priority).default_sql("5");
        SCH_PROP(e, level).default_sql("7");
    }
};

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

inline void a_found_row_is_saved_only_once_it_is_tracked(const OpenFn& open) {
    // find() was documented as tracking the row it loads. It returns a copy
    // by value and cannot track that, since the caller's object does not exist
    // yet when find() returns -- so a change to what it handed back was
    // silently never saved. This pins the flow the documentation now gives.
    auto       db    = open();
    const auto model = blog_model();
    Context    ctx(*db, model);
    ctx.ensure_schema();

    User u = make_user("bob@example.com");
    ctx.add(u);
    CHECK_EQ(ctx.save_changes(), std::size_t{1});
    ctx.forget(u);

    auto copy = ctx.find<User>(u.id);
    CHECK(copy.has_value());
    if (!copy) {
        return;
    }
    copy->display_name = "Untracked";
    CHECK_EQ(ctx.save_changes(), std::size_t{0});
    CHECK_EQ(*ctx.find<User>(u.id)->display_name, std::string("Someone"));

    auto tracked = ctx.find<User>(u.id);
    CHECK(tracked.has_value());
    if (!tracked) {
        return;
    }
    ctx.track(*tracked);
    tracked->display_name = "Tracked";
    CHECK_EQ(ctx.save_changes(), std::size_t{1});
    CHECK_EQ(*ctx.find<User>(u.id)->display_name, std::string("Tracked"));
    ctx.forget(*tracked);
}

inline void a_key_that_cannot_be_the_key_is_refused(const OpenFn& open) {
    // Two ways of asking for one row disagreed about identical mistakes.
    // `where(col(&User::id) == 1.5)` raises, because the comparand guard
    // knows the member's type; `find<User>(1.5)` quietly returned nothing,
    // because a key converts by shape so that `find<User>(7)` works whether
    // the column is int32 or int64.
    //
    // Returning nothing is the worst available answer: it is exactly what a
    // row that is not there looks like, so the caller reads a bug as an empty
    // result and moves on.
    auto       db    = open();
    const auto model = blog_model();
    Context    ctx(*db, model);
    ctx.ensure_schema();

    User u = make_user("bob@example.com");
    ctx.add(u);
    ctx.save_changes();

    // The one that matters most: 1.5 truncates to 1, which is a real key.
    CHECK_THROWS_AS(ctx.find<User>(1.5), schemata::query_build_error);

    CHECK_THROWS_AS(ctx.find<User>(std::numeric_limits<double>::quiet_NaN()),
                    schemata::query_build_error);
    CHECK_THROWS_AS(ctx.find<User>(1e308), schemata::query_build_error);

    // Text against a numeric key: on the where() side this does not even
    // compile, so matching nothing was never the agreed answer.
    CHECK_THROWS_AS(ctx.find<User>("bob"), schemata::query_build_error);

    // And every shape that has always worked still does. A key is normally
    // written as a literal, so the int/long/whole-double spellings all have
    // to keep reaching the same row.
    CHECK(ctx.find<User>(u.id).has_value());
    CHECK(ctx.find<User>(static_cast<int>(u.id)).has_value());
    CHECK(ctx.find<User>(static_cast<double>(u.id)).has_value());
    CHECK(!ctx.find<User>(u.id + 1000).has_value());
}

inline void a_write_that_matches_no_row_is_not_an_error(const OpenFn& open) {
    // Entity Framework Core raises DbUpdateConcurrencyException here and
    // Schemata does not, so the difference is documented on save_changes()
    // and pinned here. Someone arriving from EF Core will otherwise assume
    // the guarantee exists, and the shape of the assumption is dangerous: a
    // lost update reads exactly like a successful one.
    auto       db    = open();
    const auto model = blog_model();
    Context    ctx(*db, model);
    ctx.ensure_schema();

    User u = make_user("bob@example.com");
    ctx.add(u);
    ctx.save_changes();

    // The row goes out from under the tracked entity, which is what a second
    // writer doing the same work looks like.
    auto wipe = db->prepare("DELETE FROM users WHERE id = ?");
    wipe->bind(0, u.id);
    (void)wipe->step();

    u.display_name = "Renamed";
    ctx.track(u);
    CHECK_NOTHROW((void)ctx.save_changes());

    // Nothing came back, and nothing said so.
    CHECK(!ctx.find<User>(u.id).has_value());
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


inline void a_bare_transaction_beside_a_scope_is_refused(const OpenFn& open) {
    // The refusal used to live on the Context, which only knew about its own
    // Scope. A bare Transaction on the same connection walked straight past
    // it -- and on the MySQL family that second BEGIN is what commits the
    // outer transaction's work, so the guard was missing in exactly the case
    // that loses data.
    auto       db    = open();
    const auto model = blog_model();
    Context    ctx(*db, model);
    ctx.ensure_schema();

    User u = make_user("bare@example.com");
    {
        auto scope = ctx.begin();
        ctx.add(u);
        CHECK_EQ(ctx.save_changes(), std::size_t{1});

        CHECK_THROWS_AS(schemata::Transaction(*db), schemata::query_build_error);

        scope.rollback();
    }
    CHECK_EQ(ctx.query<User>().count(), std::int64_t{0});
}

inline void a_second_context_on_one_connection_is_refused(const OpenFn& open) {
    // The realistic shape of the same hole: two Contexts, one connection,
    // each opening a transaction of its own. Neither knows about the other,
    // so only the connection is in a position to refuse.
    auto       db    = open();
    const auto model = blog_model();
    Context    a(*db, model);
    Context    b(*db, model);
    a.ensure_schema();

    User u = make_user("ctxa@example.com");
    {
        auto outer = a.begin();
        a.add(u);
        CHECK_EQ(a.save_changes(), std::size_t{1});

        CHECK_THROWS_AS((void)b.begin(), schemata::query_build_error);

        outer.rollback();
    }
    CHECK_EQ(a.query<User>().count(), std::int64_t{0});
}

inline void committing_nothing_is_refused_rather_than_reported_as_saved(const OpenFn& open) {
    // A COMMIT with nothing open succeeds silently on the MySQL family, so
    // "the server accepted it" is not evidence the work survived. That is how
    // a deadlock, or an implicit commit, turns into a save that reports
    // success and left nothing behind.
    auto db = open();
    CHECK_THROWS_AS(db->commit(), schemata::query_build_error);

    // A rollback with nothing open stays quiet, because destructors call it
    // while an exception is already unwinding.
    CHECK_NOTHROW(db->rollback());

    // And the ordinary sequence is unaffected.
    CHECK_NOTHROW(db->begin());
    CHECK_NOTHROW(db->commit());
    CHECK_THROWS_AS(db->commit(), schemata::query_build_error);
}

inline void schema_work_inside_a_transaction_is_refused(const OpenFn& open) {
    // On the MySQL family DDL commits implicitly, so ensure_schema() inside a
    // caller's transaction ends it without saying so -- and then the caller's
    // rollback puts the already-committed insert back as pending, and the
    // retry writes it a second time. One row in, two rows out.
    auto       db    = open();
    const auto model = blog_model();
    Context    ctx(*db, model);
    ctx.ensure_schema();

    User u = make_user("ddl@example.com");
    {
        auto scope = ctx.begin();
        ctx.add(u);
        CHECK_EQ(ctx.save_changes(), std::size_t{1});

        CHECK_THROWS_AS(ctx.ensure_schema(), schemata::schema_error);

        scope.rollback();
    }

    // The transaction was still the caller's to roll back, and it did.
    CHECK_EQ(ctx.query<User>().count(), std::int64_t{0});

    // Exactly one row after the retry, which is the whole point.
    CHECK_EQ(ctx.save_changes(), std::size_t{1});
    CHECK_EQ(ctx.query<User>().count(), std::int64_t{1});
}

inline void staging_left_unresolved_is_refused_rather_than_repeated(const OpenFn& open) {
    // save_within() stages what it applied so a rollback can put it back. If
    // the transaction ends without commit_within() or rollback_within(), that
    // staging outlives the transaction it describes -- and merging it into the
    // next one inserts the committed rows again.
    //
    // Nothing here can tell whether they survived, so neither guess is safe
    // and the honest answer is to refuse.
    auto       db    = open();
    const auto model = blog_model();
    Context    ctx(*db, model);
    ctx.ensure_schema();

    schemata::ChangeTracker tracker(model);
    User                    first = make_user("first@example.com");

    {
        schemata::Transaction txn(*db);
        tracker.add(first);
        CHECK_EQ(tracker.save_within(*db), std::size_t{1});
        txn.commit();
        // Deliberately no commit_within().
    }

    CHECK(tracker.has_staged_work());
    CHECK_EQ(ctx.query<User>().count(), std::int64_t{1});

    User second = make_user("second@example.com");
    tracker.add(second);

    {
        schemata::Transaction txn(*db);
        CHECK_THROWS_AS(tracker.save_within(*db), schemata::query_build_error);
    }

    // Outside a transaction too: the same staging, the same refusal.
    CHECK_THROWS_AS(tracker.save_changes(*db), schemata::query_build_error);

    // Still one row. Without the refusal, "first" would be here twice.
    CHECK_EQ(ctx.query<User>().count(), std::int64_t{1});

    // Saying how it went clears it, and work resumes normally.
    tracker.commit_within();
    CHECK(!tracker.has_staged_work());
    CHECK_EQ(tracker.save_changes(*db), std::size_t{1});
    CHECK_EQ(ctx.query<User>().count(), std::int64_t{2});
}

inline void save_within_needs_a_transaction_to_be_within(const OpenFn& open) {
    auto       db    = open();
    const auto model = blog_model();
    Context    ctx(*db, model);
    ctx.ensure_schema();

    schemata::ChangeTracker tracker(model);
    User                    u = make_user("loose@example.com");
    tracker.add(u);

    CHECK_THROWS_AS(tracker.save_within(*db), schemata::query_build_error);
    CHECK_EQ(ctx.query<User>().count(), std::int64_t{0});
}

inline void a_committed_scope_can_be_followed_by_another(const OpenFn& open) {
    // begin / work / commit, then a second transaction in the same function,
    // with the first Scope still in view. Ordinary code, and it was refused
    // because only the destructor released the Context's flag.
    auto       db    = open();
    const auto model = blog_model();
    Context    ctx(*db, model);
    ctx.ensure_schema();

    User first = make_user("phase1@example.com");
    {
        auto phase1 = ctx.begin();
        ctx.add(first);
        CHECK_EQ(ctx.save_changes(), std::size_t{1});
        phase1.commit();
        CHECK(phase1.finished());

        User second = make_user("phase2@example.com");
        {
            auto phase2 = ctx.begin();
            ctx.add(second);
            CHECK_EQ(ctx.save_changes(), std::size_t{1});
            phase2.commit();
        }
        CHECK_EQ(ctx.query<User>().count(), std::int64_t{2});
        ctx.forget(second);
    }
}


inline void a_savepoint_rollback_takes_its_saves_back_with_it(const OpenFn& open) {
    // The refusal to nest transactions points the caller at savepoints, so
    // savepoints had better not lose their work. They did: rollback_to()
    // takes the rows away and the tracker goes on believing they were saved,
    // so the commit baselines them and save_changes() afterwards reports
    // nothing to do. The rows are gone and nothing was raised.
    auto       db    = open();
    const auto model = blog_model();
    Context    ctx(*db, model);
    ctx.ensure_schema();

    User kept    = make_user("kept@example.com");
    User dropped = make_user("dropped@example.com");

    {
        auto scope = ctx.begin();

        ctx.add(kept);
        CHECK_EQ(ctx.save_changes(), std::size_t{1});

        ctx.savepoint("sp");
        ctx.add(dropped);
        CHECK_EQ(ctx.save_changes(), std::size_t{1});
        CHECK_EQ(ctx.query<User>().count(), std::int64_t{2});

        ctx.rollback_to("sp");
        CHECK_EQ(ctx.query<User>().count(), std::int64_t{1});

        scope.commit();
    }

    // One row committed, and the other is pending again rather than lost.
    CHECK_EQ(ctx.query<User>().count(), std::int64_t{1});
    CHECK_EQ(dropped.id, std::int64_t{0});
    CHECK_EQ(ctx.save_changes(), std::size_t{1});
    CHECK_EQ(ctx.query<User>().count(), std::int64_t{2});
}

inline void a_released_savepoint_keeps_its_work(const OpenFn& open) {
    // The other half: release means "this is part of the transaction after
    // all", so nothing goes back to pending.
    auto       db    = open();
    const auto model = blog_model();
    Context    ctx(*db, model);
    ctx.ensure_schema();

    User u = make_user("released@example.com");
    {
        auto scope = ctx.begin();
        ctx.savepoint("sp");
        ctx.add(u);
        CHECK_EQ(ctx.save_changes(), std::size_t{1});
        ctx.release_savepoint("sp");
        scope.commit();
    }

    CHECK_EQ(ctx.query<User>().count(), std::int64_t{1});
    CHECK_EQ(ctx.save_changes(), std::size_t{0});
}

inline void a_savepoint_outside_a_transaction_is_refused(const OpenFn& open) {
    // SQLite's SAVEPOINT quietly opens a transaction and the MySQL family's
    // does not, so the same three lines roll back on one engine and commit on
    // the other. Refusing is the only answer that means the same thing
    // everywhere.
    auto       db    = open();
    const auto model = blog_model();
    Context    ctx(*db, model);
    ctx.ensure_schema();

    CHECK_THROWS_AS(ctx.savepoint("loose"), schemata::query_build_error);
    CHECK_THROWS_AS(ctx.rollback_to("loose"), schemata::query_build_error);
    CHECK_THROWS_AS(ctx.release_savepoint("loose"), schemata::query_build_error);

    // And a name that was never taken is named, rather than silently ignored.
    {
        auto scope = ctx.begin();
        CHECK_THROWS_AS(ctx.rollback_to("never"), schemata::query_build_error);
        scope.rollback();
    }

    // A name no identifier can be is the caller's mistake, not a quoting fault.
    {
        auto              scope = ctx.begin();
        const std::string nul("s\0p", 3);
        CHECK_THROWS_AS(ctx.savepoint(""), schemata::query_build_error);
        CHECK_THROWS_AS(ctx.savepoint(nul), schemata::query_build_error);
        CHECK_THROWS_AS(ctx.rollback_to(""), schemata::query_build_error);
        CHECK_THROWS_AS(ctx.release_savepoint(nul), schemata::query_build_error);
        scope.rollback();
    }
}

inline void a_rolled_back_parent_key_is_not_written_into_a_child(const OpenFn& open) {
    // rollback_within() puts the parent's generated key back, but a copy the
    // caller took into the child by hand is beyond its reach. The retry then
    // inserts the parent under a new id while the child still carries the old
    // one -- which on SQLite attaches the child to whatever row took that id,
    // silently, and on the MySQL family fails forever against a row that was
    // never there.
    auto       db    = open();
    const auto model = blog_model();
    Context    ctx(*db, model);
    ctx.ensure_schema();

    User author = make_user("author@example.com");
    Post book{};
    book.title = "C";

    {
        auto scope = ctx.begin();
        ctx.add(author);
        CHECK_EQ(ctx.save_changes(), std::size_t{1});

        book.author_id = author.id;  // the ordinary way to relate two new rows
        ctx.add(book);
        CHECK_EQ(ctx.save_changes(), std::size_t{1});

        scope.rollback();
    }

    // The parent's key was put back; the child's copy of it was not, and
    // could not be.
    CHECK_EQ(author.id, std::int64_t{0});
    CHECK(book.author_id != 0);

    // So the retry is refused, naming the column that is wrong, rather than
    // writing a key pointing at a row that never existed.
    CHECK_THROWS_AS(ctx.save_changes(), schemata::query_build_error);
    CHECK_EQ(ctx.query<User>().count(), std::int64_t{0});
    CHECK_EQ(ctx.query<Post>().count(), std::int64_t{0});

    // Re-propagating by hand is what the message asks for, and it works.
    ctx.forget(book);
    CHECK_EQ(ctx.save_changes(), std::size_t{1});
    book.author_id = author.id;
    ctx.add(book);
    CHECK_EQ(ctx.save_changes(), std::size_t{1});

    CHECK_EQ(ctx.query<Post>().count(), std::int64_t{1});
    CHECK(schemata::from<Post>(*db, model)
              .where(schemata::col(&Post::author_id) == author.id)
              .first()
              .has_value());
}

inline void a_failed_save_caught_inside_a_scope_leaves_nothing_applied(const OpenFn& open) {
    // The batch-import shape: skip the row the database refuses and carry on.
    // A statement failing does not end the transaction on any engine, so the
    // insert that ran before the refused one was still there -- while the
    // tracker had put the parent back as pending. Saving again inserted it a
    // second time, and the commit kept both.
    auto       db    = open();
    const auto model = blog_model();
    Context    ctx(*db, model);
    ctx.ensure_schema();

    User parent = make_user("parent@example.com");
    Post orphan{};
    orphan.title     = "no such author";
    orphan.author_id = 987'654'321;

    {
        auto scope = ctx.begin();
        ctx.add(parent);
        ctx.add(orphan);
        CHECK_THROWS_AS(ctx.save_changes(), schemata::foreign_key_violation);
        CHECK_EQ(parent.id, std::int64_t{0});

        ctx.forget(orphan);
        CHECK_EQ(ctx.save_changes(), std::size_t{1});
        scope.commit();
    }

    CHECK_EQ(ctx.query<User>().count(), std::int64_t{1});
    CHECK_EQ(ctx.query<Post>().count(), std::int64_t{0});
    CHECK_EQ(ctx.save_changes(), std::size_t{0});
}

inline void rollback_to_restores_an_entity_saved_on_both_sides_of_the_savepoint(
    const OpenFn& open) {
    // The staging recorded an entity only the first time a transaction
    // touched it, and a savepoint mark is a count of those records. An entity
    // saved before the savepoint and again after it had no record past the
    // mark, so rollback_to() took its rows back and left the tracker
    // baselined at the values that were undone -- an update, or a delete,
    // lost with nothing raised.
    auto       db    = open();
    const auto model = blog_model();
    Context    ctx(*db, model);
    ctx.ensure_schema();

    User edited = make_user("edited@example.com");
    ctx.add(edited);
    CHECK_EQ(ctx.save_changes(), std::size_t{1});

    User doomed = make_user("doomed@example.com");
    {
        auto scope = ctx.begin();

        edited.display_name = "before";
        CHECK_EQ(ctx.save_changes(), std::size_t{1});
        ctx.add(doomed);
        CHECK_EQ(ctx.save_changes(), std::size_t{1});

        ctx.savepoint("sp");
        edited.display_name = "after";
        CHECK_EQ(ctx.save_changes(), std::size_t{1});
        ctx.remove(doomed);
        CHECK_EQ(ctx.save_changes(), std::size_t{1});

        ctx.rollback_to("sp");
        scope.commit();
    }

    // What was saved before the savepoint is committed...
    CHECK_EQ(*ctx.find<User>(edited.id)->display_name, std::string("before"));
    CHECK(ctx.find<User>(doomed.id).has_value());

    // ...and what came after it is pending again, both the update and the
    // delete.
    CHECK_EQ(ctx.save_changes(), std::size_t{2});
    CHECK_EQ(*ctx.find<User>(edited.id)->display_name, std::string("after"));
    CHECK(!ctx.find<User>(doomed.id).has_value());
}

inline void a_rolled_back_transaction_keeps_the_last_word_on_each_entity(const OpenFn& open) {
    // The same first-touch-only recording, from the whole-transaction side.
    // An entity updated and then removed in one transaction came back from
    // the rollback untracked, so the retry reported success having neither
    // updated nor deleted it. And a remove() registered after the last save
    // was overwritten by the restored state, so the retry applied the update
    // and never the delete that was the caller's last word.
    auto       db    = open();
    const auto model = blog_model();
    Context    ctx(*db, model);
    ctx.ensure_schema();

    User saved_remove    = make_user("saved-remove@example.com");
    User pending_remove  = make_user("pending-remove@example.com");
    User added_then_gone = make_user("added-then-gone@example.com");
    ctx.add(saved_remove);
    ctx.add(pending_remove);
    CHECK_EQ(ctx.save_changes(), std::size_t{2});

    {
        auto scope = ctx.begin();

        saved_remove.display_name   = "edited";
        pending_remove.display_name = "edited";
        CHECK_EQ(ctx.save_changes(), std::size_t{2});

        ctx.remove(saved_remove);
        CHECK_EQ(ctx.save_changes(), std::size_t{1});

        ctx.add(added_then_gone);
        CHECK_EQ(ctx.save_changes(), std::size_t{1});
        ctx.remove(added_then_gone);
        CHECK_EQ(ctx.save_changes(), std::size_t{1});

        ctx.remove(pending_remove);  // registered, never saved
        scope.rollback();
    }

    CHECK_EQ(ctx.query<User>().count(), std::int64_t{2});

    // Both deletes are pending; the insert and the delete that cancelled it
    // leave nothing behind.
    CHECK_EQ(ctx.tracker().tracked(), std::size_t{2});
    CHECK_EQ(ctx.save_changes(), std::size_t{2});
    CHECK_EQ(ctx.query<User>().count(), std::int64_t{0});
}

inline void staging_from_another_connections_transaction_is_refused(const OpenFn& open) {
    // Item 5's guard compares generations, and every connection used to
    // count its own from zero. A tracker holding unresolved staging from one
    // connection's first transaction saw "the same transaction" in another
    // connection's first transaction, merged into it, and wrote the rows a
    // second time. A pool that reopens a connection does exactly this.
    const auto model  = blog_model();
    auto       first  = open();
    auto       second = open();
    schemata::ensure_schema(*first, model);
    schemata::ensure_schema(*second, model);

    schemata::ChangeTracker tracker(model);
    User                    a = make_user("gen-a@example.com");
    {
        schemata::Transaction txn(*first);
        tracker.add(a);
        CHECK_EQ(tracker.save_within(*first), std::size_t{1});
        txn.commit();
        // Deliberately no commit_within().
    }

    User b = make_user("gen-b@example.com");
    tracker.add(b);
    {
        schemata::Transaction txn(*second);
        CHECK(first->transaction_generation() != second->transaction_generation());
        CHECK_THROWS_AS(tracker.save_within(*second), schemata::query_build_error);
    }
}

inline void a_finished_scope_leaves_a_later_scopes_work_alone(const OpenFn& open) {
    // begin/commit/begin with the first Scope still alive is legal, and
    // resolving the first again must not reach the second. It did: commit()
    // and rollback() skipped the transaction once finished but still
    // resolved the Context's staging, which by then was the second Scope's.
    auto       db    = open();
    const auto model = blog_model();
    Context    ctx(*db, model);
    ctx.ensure_schema();

    User a = make_user("scope-a@example.com");
    User b = make_user("scope-b@example.com");
    User c = make_user("scope-c@example.com");
    {
        auto first = ctx.begin();
        ctx.add(a);
        CHECK_EQ(ctx.save_changes(), std::size_t{1});
        first.commit();

        {
            auto second = ctx.begin();
            ctx.add(b);
            CHECK_EQ(ctx.save_changes(), std::size_t{1});
            first.rollback();  // finished already
            CHECK(b.id != 0);
            second.commit();
        }
        CHECK_EQ(ctx.save_changes(), std::size_t{0});
        CHECK_EQ(ctx.query<User>().count(), std::int64_t{2});

        {
            auto third = ctx.begin();
            ctx.add(c);
            CHECK_EQ(ctx.save_changes(), std::size_t{1});
            first.commit();  // finished already
            third.rollback();
        }
        CHECK_EQ(c.id, std::int64_t{0});
        CHECK_EQ(ctx.query<User>().count(), std::int64_t{2});
        CHECK_EQ(ctx.save_changes(), std::size_t{1});
        CHECK_EQ(ctx.query<User>().count(), std::int64_t{3});
    }

    // A finished Scope going away does not take a live one's savepoints.
    std::optional<Context::Scope> done;
    done.emplace(ctx, ctx.connection());
    done->commit();

    auto live = ctx.begin();
    ctx.savepoint("kept");
    done.reset();
    CHECK_NOTHROW(ctx.rollback_to("kept"));
    live.rollback();
}

inline void a_forgotten_entity_is_not_written_by_a_rollback(const OpenFn& open) {
    // forget() is documented as the way to release an entity about to go out
    // of scope, and rollback still wrote the withdrawn key back into it --
    // into a live object the caller had moved on with, or into freed memory.
    auto       db    = open();
    const auto model = blog_model();
    Context    ctx(*db, model);
    ctx.ensure_schema();

    User kept = make_user("forgotten@example.com");
    {
        auto scope = ctx.begin();
        ctx.add(kept);
        CHECK_EQ(ctx.save_changes(), std::size_t{1});
        ctx.forget(kept);
        kept.id = 4242;
        scope.rollback();
    }
    CHECK_EQ(kept.id, std::int64_t{4242});
    CHECK_EQ(ctx.tracker().tracked(), std::size_t{0});

    // clear() lets go of everything the same way.
    User cleared = make_user("cleared@example.com");
    {
        auto scope = ctx.begin();
        ctx.add(cleared);
        CHECK_EQ(ctx.save_changes(), std::size_t{1});
        ctx.tracker().clear();
        cleared.id = 777;
        scope.rollback();
    }
    CHECK_EQ(cleared.id, std::int64_t{777});
    CHECK_EQ(ctx.tracker().tracked(), std::size_t{0});
    CHECK_EQ(ctx.query<User>().count(), std::int64_t{0});
}

namespace detail {

/// Roll back a parent and a child that copied its key, and abandon both.
///
/// Returns the key the parent held, which is now a withdrawn key the tracker
/// remembers.
inline std::int64_t abandon_a_rolled_back_pair(Context& ctx, std::string_view email) {
    User author = make_user(email);
    Post book{};
    book.title = "draft";
    std::int64_t withdrawn = 0;
    {
        auto scope = ctx.begin();
        ctx.add(author);
        CHECK_EQ(ctx.save_changes(), std::size_t{1});
        withdrawn      = author.id;
        book.author_id = author.id;
        ctx.add(book);
        CHECK_EQ(ctx.save_changes(), std::size_t{1});
        scope.rollback();
    }
    ctx.forget(book);
    ctx.forget(author);
    return withdrawn;
}

/// Have somebody else legitimately end up holding `id`, with a book of theirs
/// pointing at it.
///
/// SQLite hands a rolled-back id straight back out; the MySQL family does
/// not, so the id is given explicitly there. Either way it is a real row now.
inline void take_the_id(schemata::driver::Connection& db, const Model& model, std::int64_t id,
                        std::string_view email) {
    schemata::ChangeTracker other(model);
    User                    taker = make_user(email);
    other.add(taker);
    other.save_changes(db);
    if (taker.id != id) {
        (void)schemata::execute_sql(db, "UPDATE users SET id = ? WHERE id = ?",
                                    {schemata::Value{id}, schemata::Value{taker.id}});
    }
    (void)schemata::execute_sql(
        db, "INSERT INTO posts (author_id, title, view_count) VALUES (?, ?, ?)",
        {schemata::Value{id}, schemata::Value{std::string("theirs")},
         schemata::Value{std::int64_t{0}}});
}

} // namespace detail

inline void a_withdrawn_key_is_only_refused_where_it_would_be_written(const OpenFn& open) {
    // Item 7 refuses to write a foreign key still holding a rolled-back
    // parent's id. It checked every tracked entity holding that value,
    // including one that would not write the column at all -- so once the
    // id was legitimately somebody else's, an unrelated book pointing at it
    // could not even be renamed.
    auto       db    = open();
    const auto model = blog_model();
    Context    ctx(*db, model);
    ctx.ensure_schema();

    const auto withdrawn = detail::abandon_a_rolled_back_pair(ctx, "abandoned@example.com");
    detail::take_the_id(*db, model, withdrawn, "taker@example.com");

    auto theirs = ctx.query<Post>().where(schemata::col(&Post::author_id) == withdrawn).first();
    CHECK(theirs.has_value());
    ctx.track(*theirs);
    theirs->title = "renamed";
    CHECK_EQ(ctx.save_changes(), std::size_t{1});
    ctx.forget(*theirs);

    // A write of the column itself is still refused, which is the guard.
    const auto again = detail::abandon_a_rolled_back_pair(ctx, "again@example.com");
    Post       child{};
    child.title     = "stale";
    child.author_id = again;
    ctx.add(child);
    CHECK_THROWS_AS(ctx.save_changes(), schemata::query_build_error);
}

inline void clear_lets_go_of_withdrawn_keys(const OpenFn& open) {
    // clear() is "forget everything without applying it", and it kept the
    // withdrawn keys -- so a tracker emptied after an abandoned batch still
    // refused a new row pointing at an id that had since become real.
    auto       db    = open();
    const auto model = blog_model();
    Context    ctx(*db, model);
    ctx.ensure_schema();

    const auto withdrawn = detail::abandon_a_rolled_back_pair(ctx, "abandoned@example.com");
    ctx.tracker().clear();
    detail::take_the_id(*db, model, withdrawn, "taker@example.com");

    Post mine{};
    mine.title     = "mine";
    mine.author_id = withdrawn;
    ctx.add(mine);
    CHECK_EQ(ctx.save_changes(), std::size_t{1});
    CHECK_EQ(ctx.query<Post>().where(schemata::col(&Post::author_id) == withdrawn).count(),
             std::int64_t{2});
}

inline void a_commit_issued_as_raw_sql_inside_a_scope_is_reported(const OpenFn& open) {
    // The count on the connection tracks what Schemata was asked to do, and a
    // COMMIT sent as raw SQL goes around it. Every later statement then ran
    // on its own, committed at once, while the Scope still believed it could
    // roll them back -- and the rollback put already-committed work back as
    // pending, so the retry wrote it twice.
    //
    // Sent straight to the connection: the Context's own execute_sql() now
    // refuses a COMMIT inside a transaction before it goes, which is the
    // better answer where there is a Context to give it.
    //
    // The statement that ended the transaction is the one that raises now,
    // and nothing afterwards joins a transaction that is not there. What it
    // did to the work before it cannot be known from the outside -- it could
    // as easily have been a ROLLBACK -- so the staging is left for the caller
    // to resolve rather than guessed at in either direction.
    auto       db    = open();
    const auto model = blog_model();
    Context    ctx(*db, model);
    ctx.ensure_schema();

    User u = make_user("rawcommit@example.com");
    {
        auto scope = ctx.begin();
        ctx.add(u);
        CHECK_EQ(ctx.save_changes(), std::size_t{1});

        CHECK_THROWS_AS(db->execute("COMMIT"), schemata::query_error);

        User late = make_user("late@example.com");
        ctx.add(late);
        CHECK_THROWS_AS(ctx.save_changes(), schemata::query_build_error);
        CHECK_THROWS_AS(ctx.savepoint("sp"), schemata::query_build_error);
        ctx.forget(late);

        try {
            scope.commit();
            CHECK(false);
        } catch (const schemata::query_build_error& e) {
            // Not "the work did not survive": here it did.
            CHECK(std::string_view(e.what()).find("did not survive") == std::string_view::npos);
        }
    }

    CHECK_EQ(ctx.query<User>().count(), std::int64_t{1});

    CHECK_THROWS_AS(ctx.save_changes(), schemata::query_build_error);
    ctx.tracker().commit_within();
    CHECK_EQ(ctx.save_changes(), std::size_t{0});
    CHECK_EQ(ctx.query<User>().count(), std::int64_t{1});
}

inline void transaction_control_sent_as_raw_sql_inside_a_transaction_is_refused_unsent(
    const OpenFn& open) {
    // A statement that ends the transaction and opens another -- a COMMIT
    // followed by START TRANSACTION, or MariaDB's START TRANSACTION on its own,
    // which commits first -- leaves the server reporting a transaction open,
    // so nothing afterwards could see the first one had gone. The Scope then
    // rolled back only the second, put the committed work back as pending,
    // and the retry wrote it twice. Whatever ends or opens a transaction has
    // no business being sent inside one, so it is refused before it goes.
    auto       db    = open();
    const auto model = blog_model();
    Context    ctx(*db, model);
    ctx.ensure_schema();

    const auto refused = [&](std::string_view sql) {
        try {
            (void)ctx.execute_sql(sql);
        } catch (const schemata::query_build_error&) {
            return true;
        } catch (const std::exception&) {
            return false;
        }
        return false;
    };

    User u = make_user("control@example.com");
    {
        auto scope = ctx.begin();
        ctx.add(u);
        CHECK_EQ(ctx.save_changes(), std::size_t{1});

        CHECK(refused("COMMIT"));
        CHECK(refused("  rollback"));
        CHECK(refused("-- a comment first\nBEGIN"));
        CHECK(refused("/* a block comment */ START TRANSACTION"));
        CHECK(refused("END TRANSACTION"));
        CHECK(refused("SET autocommit = 0"));
        CHECK(refused("SET SESSION autocommit = 1"));
        CHECK(refused("XA START 'x'"));
        CHECK_THROWS_AS(ctx.rows_from_sql<std::int64_t>("COMMIT"), schemata::query_build_error);
        CHECK_THROWS_AS(ctx.from_sql<User>("ROLLBACK"), schemata::query_build_error);

        // Named, with the call that does it without losing track.
        try {
            (void)ctx.execute_sql("COMMIT");
            CHECK(false);
        } catch (const schemata::query_build_error& e) {
            const std::string_view what = e.what();
            CHECK(what.find("COMMIT") != std::string_view::npos);
            CHECK(what.find("commit()") != std::string_view::npos);
        }

        // Nothing was sent, so the transaction is still the caller's.
        CHECK(db->in_transaction());
        User later = make_user("later@example.com");
        ctx.add(later);
        CHECK_EQ(ctx.save_changes(), std::size_t{1});
        CHECK_NOTHROW(scope.commit());
    }
    CHECK_EQ(ctx.query<User>().count(), std::int64_t{2});
}

inline void a_default_applies_only_to_rows_other_code_inserts(const OpenFn& open) {
    // Schemata's INSERT names every mapped column but a generated key, so a
    // column's default never applies to a row it writes: an empty optional is
    // written as NULL, and a plain member as whatever it holds. Documented
    // rather than changed, because leaving an empty optional out so that the
    // default applies would take away the only way to insert NULL into a
    // nullable column that has one. Pinned so it cannot change quietly.
    auto  db = open();
    Model model;
    model.add<Defaulted>();
    Context ctx(*db, model);
    ctx.ensure_schema();

    Defaulted ours;
    ctx.add(ours);
    CHECK_EQ(ctx.save_changes(), std::size_t{1});
    const auto written = ctx.find<Defaulted>(ours.id);
    CHECK(written.has_value());
    if (written) {
        CHECK(!written->priority.has_value());
        CHECK_EQ(written->level, std::int32_t{0});
    }

    // A row inserted without naming the columns gets both defaults.
    (void)ctx.execute_sql(schemata::is_mysql_family(db->dialect())
                              ? "INSERT INTO defaulted () VALUES ()"
                              : "INSERT INTO defaulted DEFAULT VALUES");
    const auto theirs =
        ctx.query<Defaulted>().where(schemata::col(&Defaulted::id) != ours.id).to_vector();
    CHECK_EQ(theirs.size(), std::size_t{1});
    if (theirs.size() == 1) {
        CHECK(theirs.front().priority == std::optional<std::int32_t>{5});
        CHECK_EQ(theirs.front().level, std::int32_t{7});
    }
    ctx.forget(ours);
}

} // namespace sch_test::context_roundtrip
