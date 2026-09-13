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

} // namespace sch_test::context_roundtrip
