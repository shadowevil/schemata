#pragma once

// Writing rows through the change tracker, run identically against every
// engine.
//
// The statement shapes are checked without a database in test_dml.cpp. What
// needs a live server is everything around them: that a generated key comes
// back, that ordering satisfies the foreign keys, that a failure partway
// leaves nothing behind, and that saving twice does not repeat the work.

#include "harness.h"
#include "sample_model.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include <schemata/core/error.h>
#include <schemata/driver/driver.h>
#include <schemata/model/entity.h>
#include <schemata/query/query.h>
#include <schemata/query/tracker.h>
#include <schemata/schema/manage.h>

namespace sch_test::tracker_roundtrip {

/// A row whose key the caller chooses rather than the engine.
struct Region {
    std::int64_t code = 0;
    std::string  name;
};

/// A row that may not outlive the region it names.
struct Office {
    std::int64_t id          = 0;
    std::int64_t region_code = 0;
    std::string  city;
};

} // namespace sch_test::tracker_roundtrip

template <>
struct schemata::Entity<sch_test::tracker_roundtrip::Region> {
    static void describe(EntityBuilder<sch_test::tracker_roundtrip::Region>& e) {
        e.table("regions");
        SCH_KEY(e, code);
        SCH_PROP(e, name).max_length(40);
    }
};

template <>
struct schemata::Entity<sch_test::tracker_roundtrip::Office> {
    static void describe(EntityBuilder<sch_test::tracker_roundtrip::Office>& e) {
        e.table("offices");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, region_code).indexed();
        SCH_PROP(e, city).max_length(40);
        e.belongs_to<sch_test::tracker_roundtrip::Region>(
             &sch_test::tracker_roundtrip::Office::region_code)
            .on_delete(schemata::ReferentialAction::restrict_);
    }
};

namespace sch_test::tracker_roundtrip {

using schemata::ChangeTracker;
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
    u.created_at   = schemata::timestamp{std::chrono::microseconds{1'700'000'000'123'456LL}};
    return u;
}

// ---------------------------------------------------------------------------

inline void add_inserts_a_row(const OpenFn& open) {
    auto db = open();
    schemata::ensure_schema(*db, blog_model());

    const auto    model = blog_model();
    ChangeTracker tracker(model);

    User u = make_user("bob@example.com");
    tracker.add(u);
    CHECK_EQ(tracker.save_changes(*db), std::size_t{1});

    const auto rows = schemata::from<User>(*db, model).to_vector();
    CHECK_EQ(rows.size(), std::size_t{1});
    CHECK_EQ(rows.front().email, std::string("bob@example.com"));
}

inline void a_generated_key_is_read_back_into_the_entity(const OpenFn& open) {
    // Without this the caller holds a zero and has no way to reference the
    // row it just created.
    auto db = open();
    schemata::ensure_schema(*db, blog_model());

    const auto    model = blog_model();
    ChangeTracker tracker(model);

    User u = make_user("bob@example.com");
    CHECK_EQ(u.id, std::int64_t{0});
    tracker.add(u);
    tracker.save_changes(*db);

    CHECK(u.id > 0);

    const auto stored = schemata::from<User>(*db, model)
                            .where(schemata::col(&User::id) == u.id)
                            .first();
    CHECK(stored.has_value());
    CHECK_EQ(stored->email, std::string("bob@example.com"));
}

inline void saving_twice_does_not_repeat_the_insert(const OpenFn& open) {
    // After a save, what was added is an ordinary tracked row. Without the
    // re-baseline the second call would insert it again.
    auto db = open();
    schemata::ensure_schema(*db, blog_model());

    const auto    model = blog_model();
    ChangeTracker tracker(model);

    User u = make_user("bob@example.com");
    tracker.add(u);
    tracker.save_changes(*db);
    CHECK_EQ(tracker.save_changes(*db), std::size_t{0});

    CHECK_EQ(schemata::from<User>(*db, model).count(), std::int64_t{1});
}

inline void a_tracked_change_becomes_a_minimal_update(const OpenFn& open) {
    auto db = open();
    schemata::ensure_schema(*db, blog_model());

    const auto    model = blog_model();
    ChangeTracker tracker(model);

    User u = make_user("bob@example.com");
    tracker.add(u);
    tracker.save_changes(*db);

    u.display_name = "Robert";
    CHECK_EQ(tracker.save_changes(*db), std::size_t{1});

    const auto stored = schemata::from<User>(*db, model)
                            .where(schemata::col(&User::id) == u.id)
                            .first();
    CHECK(stored.has_value());
    CHECK_EQ(*stored->display_name, std::string("Robert"));
    CHECK_EQ(stored->email, std::string("bob@example.com"));
}

inline void an_unchanged_entity_costs_no_statement(const OpenFn& open) {
    auto db = open();
    schemata::ensure_schema(*db, blog_model());

    const auto    model = blog_model();
    ChangeTracker tracker(model);

    User u = make_user("bob@example.com");
    tracker.add(u);
    tracker.save_changes(*db);

    // Touching a field and putting it back is not a change.
    u.display_name = "Robert";
    u.display_name = "Someone";
    CHECK_EQ(tracker.save_changes(*db), std::size_t{0});
}

inline void a_materialised_row_can_be_tracked_and_updated(const OpenFn& open) {
    // The ordinary read-modify-write path: query a row, track it, change it.
    auto db = open();
    schemata::ensure_schema(*db, blog_model());

    const auto    model = blog_model();
    ChangeTracker seed(model);
    User          original = make_user("bob@example.com");
    seed.add(original);
    seed.save_changes(*db);

    auto loaded = schemata::from<User>(*db, model).first();
    CHECK(loaded.has_value());

    ChangeTracker tracker(model);
    tracker.track(*loaded);
    loaded->active = false;
    CHECK_EQ(tracker.save_changes(*db), std::size_t{1});

    const auto reread = schemata::from<User>(*db, model).first();
    CHECK(reread.has_value());
    CHECK(!reread->active);
}

inline void remove_deletes_the_row(const OpenFn& open) {
    auto db = open();
    schemata::ensure_schema(*db, blog_model());

    const auto    model = blog_model();
    ChangeTracker tracker(model);

    User u = make_user("bob@example.com");
    tracker.add(u);
    tracker.save_changes(*db);

    tracker.remove(u);
    CHECK_EQ(tracker.save_changes(*db), std::size_t{1});
    CHECK_EQ(schemata::from<User>(*db, model).count(), std::int64_t{0});

    // A removed entity is forgotten, so saving again does nothing.
    CHECK_EQ(tracker.save_changes(*db), std::size_t{0});
}

inline void deletes_run_children_first(const OpenFn& open) {
    // posts references users with ON DELETE CASCADE, but the ordering must
    // not depend on that: a RESTRICT relationship would fail outright if the
    // parent went first. Both go in one call.
    auto db = open();
    schemata::ensure_schema(*db, blog_model());

    const auto    model = blog_model();
    ChangeTracker tracker(model);

    User u = make_user("bob@example.com");
    tracker.add(u);
    tracker.save_changes(*db);

    Post p;
    p.author_id = u.id;
    p.title     = "Hello";
    tracker.add(p);
    tracker.save_changes(*db);

    // Registered parent-first, so only correct ordering saves this.
    tracker.remove(u);
    tracker.remove(p);
    CHECK_NOTHROW(tracker.save_changes(*db));

    CHECK_EQ(schemata::from<Post>(*db, model).count(), std::int64_t{0});
    CHECK_EQ(schemata::from<User>(*db, model).count(), std::int64_t{0});
}

inline void inserts_run_parents_first(const OpenFn& open) {
    // The model registers Post before User, so only the dependency ordering
    // puts the user in first. The key is copied across between saves, since
    // nothing links a child entity back to its parent object (D3).
    auto db = open();
    Model model;
    model.add<Post>().add<User>();
    schemata::ensure_schema(*db, model);

    ChangeTracker tracker(model);

    User u = make_user("bob@example.com");
    tracker.add(u);
    tracker.save_changes(*db);

    Post p;
    p.author_id = u.id;
    p.title     = "Hello";
    tracker.add(p);
    CHECK_NOTHROW(tracker.save_changes(*db));

    const auto stored = schemata::from<Post>(*db, model).first();
    CHECK(stored.has_value());
    CHECK_EQ(stored->author_id, u.id);
}

inline void a_failed_save_leaves_nothing_behind(const OpenFn& open) {
    // Everything runs in one transaction, so a violation partway through
    // takes the whole batch with it rather than leaving half of it applied.
    auto db = open();
    schemata::ensure_schema(*db, blog_model());

    const auto    model = blog_model();
    ChangeTracker tracker(model);

    User first  = make_user("bob@example.com");
    User second = make_user("bob@example.com");  // email is unique

    tracker.add(first);
    tracker.add(second);
    CHECK_THROWS_AS(tracker.save_changes(*db), schemata::constraint_violation);

    CHECK_EQ(schemata::from<User>(*db, model).count(), std::int64_t{0});
}

inline void forget_discards_a_pending_change(const OpenFn& open) {
    auto db = open();
    schemata::ensure_schema(*db, blog_model());

    const auto    model = blog_model();
    ChangeTracker tracker(model);

    User keep = make_user("keep@example.com");
    User drop = make_user("drop@example.com");
    tracker.add(keep);
    tracker.add(drop);
    tracker.forget(drop);

    CHECK_EQ(tracker.tracked(), std::size_t{1});
    tracker.save_changes(*db);
    CHECK_EQ(schemata::from<User>(*db, model).count(), std::int64_t{1});
}

inline void re_registering_replaces_the_pending_state(const OpenFn& open) {
    // add() then remove() on the same object is the last word, not two
    // conflicting statements.
    auto db = open();
    schemata::ensure_schema(*db, blog_model());

    const auto    model = blog_model();
    ChangeTracker tracker(model);

    User u = make_user("bob@example.com");
    tracker.add(u);
    tracker.save_changes(*db);

    tracker.remove(u);
    tracker.track(u);  // changed its mind
    CHECK_EQ(tracker.save_changes(*db), std::size_t{0});
    CHECK_EQ(schemata::from<User>(*db, model).count(), std::int64_t{1});
}

inline void a_key_changed_on_its_own_is_refused_like_any_other(const OpenFn& open) {
    // The refusal in update_statement is good and says what to do instead.
    // It was only ever reached when some *other* column had also changed,
    // because has_work() skipped key and identity columns when deciding
    // whether there was anything to do at all.
    //
    // So the same mistake got a clear exception or a silent success
    // depending on what else happened to be pending, which is the worst of
    // both: it reported 0 statements and returned normally, and the row in
    // the database still had the old key.
    auto db = open();
    schemata::ensure_schema(*db, blog_model());

    const auto    model = blog_model();
    ChangeTracker tracker(model);

    User u = make_user("keyed@example.com");
    tracker.add(u);
    tracker.save_changes(*db);

    const auto real_id = u.id;

    // Nothing else pending. This used to return 0 and say nothing.
    u.id = real_id + 1000;
    CHECK_THROWS_AS(tracker.save_changes(*db), schemata::query_build_error);

    // The row is untouched, and so is the one that borrowed key would have
    // hit if it had existed.
    CHECK(schemata::from<User>(*db, model)
              .where(schemata::col(&User::id) == real_id)
              .first()
              .has_value());
    CHECK_EQ(schemata::from<User>(*db, model).count(), std::int64_t{1});

    // The message names the column and says what to do, rather than
    // reporting a count of zero.
    try {
        (void)tracker.save_changes(*db);
        CHECK(false);
    } catch (const schemata::query_build_error& e) {
        const std::string_view what(e.what());
        CHECK(what.find("primary key") != std::string_view::npos);
        CHECK(what.find("users.id") != std::string_view::npos);
    }

    // Putting it back makes the tracker quiet again: the guard is about the
    // value differing from the snapshot, not about having ever touched it.
    u.id = real_id;
    CHECK_EQ(tracker.save_changes(*db), std::size_t{0});

    // And an ordinary column change still saves normally afterwards.
    u.email = "moved@example.com";
    CHECK_EQ(tracker.save_changes(*db), std::size_t{1});
}

inline void a_key_changed_before_remove_is_refused_rather_than_guessed(const OpenFn& open) {
    // The same hazard in the order that actually defeated the guard. Mutating
    // the key *before* remove() rather than after meant the re-registration
    // re-captured the snapshot from the mutated entity, so the delete was
    // addressed by the new key -- deleting nothing if no such row existed, and
    // somebody else's row if one did.
    //
    // Round 2 answered that by keeping the first snapshot, which deleted the
    // original row. That was right for this shape and wrong for the one next
    // to it -- an object reused to hold a different row, where the original
    // row is exactly the one that must survive -- and re-registration cannot
    // tell the two apart. So it no longer guesses: a key that moved between
    // tracking and remove() is refused, and the caller says which row it meant.
    auto db = open();
    schemata::ensure_schema(*db, blog_model());

    const auto    model = blog_model();
    ChangeTracker tracker(model);

    User doomed    = make_user("doomed@example.com");
    User bystander = make_user("bystander@example.com");
    tracker.add(doomed);
    tracker.add(bystander);
    tracker.save_changes(*db);

    const auto doomed_id    = doomed.id;
    const auto bystander_id = bystander.id;

    // Track it, change the key, then ask for it to go.
    tracker.track(doomed);
    doomed.id = bystander_id;
    CHECK_THROWS_AS(tracker.remove(doomed), schemata::query_build_error);

    // Nothing was deleted, by either key.
    CHECK_EQ(schemata::from<User>(*db, model).count(), std::int64_t{2});

    // With the key it was tracked under, the delete goes where it always did.
    doomed.id = doomed_id;
    tracker.remove(doomed);
    CHECK_EQ(tracker.save_changes(*db), std::size_t{1});

    CHECK(!schemata::from<User>(*db, model)
               .where(schemata::col(&User::id) == doomed_id)
               .first()
               .has_value());
    CHECK(schemata::from<User>(*db, model)
              .where(schemata::col(&User::id) == bystander_id)
              .first()
              .has_value());
    CHECK_EQ(schemata::from<User>(*db, model).count(), std::int64_t{1});
}

inline void an_object_reused_for_another_row_is_refused_rather_than_deleting_the_first(
    const OpenFn& open) {
    // Reassignment and a loop local at the same address both do this: one
    // object is tracked holding one row, then made to hold another. Keeping
    // the first snapshot on re-registration meant remove() then deleted the
    // row the object used to hold -- while it was alive and in plain view,
    // which is not the documented lifetime hazard -- and left the row that
    // was asked for untouched.
    auto db = open();
    schemata::ensure_schema(*db, blog_model());

    const auto    model = blog_model();
    ChangeTracker seed(model);
    User          one = make_user("one@example.com");
    User          two = make_user("two@example.com");
    seed.add(one);
    seed.add(two);
    seed.save_changes(*db);

    const auto row = [&](std::int64_t id) {
        return *schemata::from<User>(*db, model).where(schemata::col(&User::id) == id).first();
    };

    ChangeTracker tracker(model);
    User          slot = row(one.id);
    tracker.track(slot);
    slot.display_name = "touched";
    CHECK_EQ(tracker.save_changes(*db), std::size_t{1});

    // The same object, now holding the other row.
    slot = row(two.id);
    CHECK_THROWS_AS(tracker.remove(slot), schemata::query_build_error);
    CHECK_EQ(schemata::from<User>(*db, model).count(), std::int64_t{2});

    // The message says how to get what was meant.
    try {
        tracker.remove(slot);
        CHECK(false);
    } catch (const schemata::query_build_error& e) {
        CHECK(std::string_view(e.what()).find("forget()") != std::string_view::npos);
    }

    tracker.forget(slot);
    tracker.remove(slot);
    CHECK_EQ(tracker.save_changes(*db), std::size_t{1});

    CHECK(schemata::from<User>(*db, model)
              .where(schemata::col(&User::id) == one.id)
              .first()
              .has_value());
    CHECK(!schemata::from<User>(*db, model)
               .where(schemata::col(&User::id) == two.id)
               .first()
               .has_value());
}

inline void tracking_a_reloaded_row_again_takes_a_fresh_snapshot(const OpenFn& open) {
    // track() says to call it after materialising a row. Doing exactly that
    // -- reload after somebody else changed the row, track the reloaded
    // object -- kept the snapshot from before the change, so setting the
    // column back to its old value compared equal to that stale snapshot and
    // was discarded with a count of zero.
    auto db = open();
    schemata::ensure_schema(*db, blog_model());

    const auto    model = blog_model();
    ChangeTracker tracker(model);

    User u = make_user("reloaded@example.com");
    tracker.add(u);
    tracker.save_changes(*db);

    // Another writer changes the row underneath the tracked entity.
    (void)schemata::execute_sql(*db, "UPDATE users SET display_name = ? WHERE id = ?",
                                {schemata::Value{std::string("bulk")}, schemata::Value{u.id}});

    u = *schemata::from<User>(*db, model).where(schemata::col(&User::id) == u.id).first();
    tracker.track(u);
    CHECK_EQ(*u.display_name, std::string("bulk"));

    u.display_name = "Someone";
    CHECK_EQ(tracker.save_changes(*db), std::size_t{1});

    const auto stored =
        schemata::from<User>(*db, model).where(schemata::col(&User::id) == u.id).first();
    CHECK(stored.has_value());
    CHECK_EQ(*stored->display_name, std::string("Someone"));
}

inline void a_delete_follows_the_snapshotted_key(const OpenFn& open) {
    // A key reassigned on a tracked entity must not redirect the delete onto
    // an unrelated row. The update path refuses the change outright; the
    // delete path addresses the row the database actually has.
    auto db = open();
    schemata::ensure_schema(*db, blog_model());

    const auto    model = blog_model();
    ChangeTracker tracker(model);

    User doomed   = make_user("doomed@example.com");
    User bystander = make_user("bystander@example.com");
    tracker.add(doomed);
    tracker.add(bystander);
    tracker.save_changes(*db);

    const auto bystander_id = bystander.id;
    tracker.remove(doomed);
    doomed.id = bystander_id;  // reassigned after being marked for deletion
    tracker.save_changes(*db);

    // The bystander is still there and the intended row is gone.
    CHECK(schemata::from<User>(*db, model)
              .where(schemata::col(&User::id) == bystander_id)
              .first()
              .has_value());
    CHECK_EQ(schemata::from<User>(*db, model).count(), std::int64_t{1});
}

inline void a_save_with_nothing_pending_opens_no_transaction(const OpenFn& open) {
    // On SQLite that matters beyond the round trip: BEGIN IMMEDIATE takes
    // the write lock up front, so a no-op save would block other writers for
    // the busy timeout.
    auto db = open();
    schemata::ensure_schema(*db, blog_model());

    const auto    model = blog_model();
    ChangeTracker tracker(model);

    User u = make_user("bob@example.com");
    tracker.add(u);
    tracker.save_changes(*db);

    // Nothing changed since, so nothing at all should be sent -- including
    // the BEGIN. A second call inside an explicit transaction proves it:
    // if save_changes opened one, this would fail.
    db->begin();
    CHECK_EQ(tracker.save_changes(*db), std::size_t{0});
    db->rollback();
}

inline void an_unregistered_entity_is_refused(const OpenFn& open) {
    auto db = open();

    Model narrow;
    narrow.add<User>();  // Post deliberately absent
    ChangeTracker tracker(narrow);

    Post p;
    CHECK_THROWS_AS(tracker.add(p), schemata::query_build_error);
}

// ---------------------------------------------------------------------------
// A key removed and added again in one save
// ---------------------------------------------------------------------------

inline Model regions_model() {
    Model m;
    m.add<Region>().add<Office>();
    return m;
}

inline std::int64_t count_of(schemata::driver::Connection& db, std::string_view table) {
    auto stmt = db.prepare(std::format("SELECT COUNT(*) FROM {}", table));
    CHECK(stmt->step());
    return stmt->get_int64(0);
}

inline void a_removed_key_can_be_added_again_in_the_same_save(const OpenFn& open) {
    // Replacing a row whose key the caller chooses is a remove() and an add()
    // of the same key. Every insert ran before every delete, so the new row
    // met the old one's key and the whole save was refused with a unique
    // violation -- a replacement could only be written as two saves.
    auto       db    = open();
    const auto model = regions_model();
    schemata::ensure_schema(*db, model);
    ChangeTracker tracker(model);

    Region old{7, "old"};
    tracker.add(old);
    CHECK_EQ(tracker.save_changes(*db), std::size_t{1});

    Region replacement{7, "new"};
    tracker.remove(old);
    tracker.add(replacement);
    CHECK_EQ(tracker.save_changes(*db), std::size_t{2});

    const auto rows = schemata::from<Region>(*db, model).to_vector();
    CHECK_EQ(rows.size(), std::size_t{1});
    if (rows.size() == 1) {
        CHECK_EQ(rows.front().code, std::int64_t{7});
        CHECK_EQ(rows.front().name, std::string("new"));
    }
    CHECK_EQ(tracker.save_changes(*db), std::size_t{0});
}

inline void a_re_added_key_still_deletes_the_rows_removed_beneath_it_first(const OpenFn& open) {
    // The delete that has to go before the inserts takes the deletes of rows
    // pointing at it along, children first -- otherwise moving it forward
    // trades the unique violation for a foreign key one. Registered parent
    // first, so only the ordering saves this.
    auto       db    = open();
    const auto model = regions_model();
    schemata::ensure_schema(*db, model);
    ChangeTracker tracker(model);

    Region old{7, "old"};
    tracker.add(old);
    CHECK_EQ(tracker.save_changes(*db), std::size_t{1});

    Office office;
    office.region_code = 7;
    office.city        = "Leeds";
    tracker.add(office);
    CHECK_EQ(tracker.save_changes(*db), std::size_t{1});

    Region replacement{7, "new"};
    tracker.remove(old);
    tracker.add(replacement);
    tracker.remove(office);
    CHECK_EQ(tracker.save_changes(*db), std::size_t{3});

    CHECK_EQ(count_of(*db, "offices"), std::int64_t{0});
    CHECK_EQ(count_of(*db, "regions"), std::int64_t{1});
}

inline void a_re_added_key_beside_an_update_still_pointing_at_it_is_refused(const OpenFn& open) {
    // The one order that cannot be had: the old row has to be deleted before
    // the inserts, and the update moving a row away from it runs after them.
    // Deleting first would meet the foreign key -- or, on a cascading one,
    // take the updated row with it and leave its UPDATE matching nothing.
    auto       db    = open();
    const auto model = regions_model();
    schemata::ensure_schema(*db, model);
    ChangeTracker tracker(model);

    Region old{7, "old"};
    Region other{8, "other"};
    tracker.add(old);
    tracker.add(other);
    CHECK_EQ(tracker.save_changes(*db), std::size_t{2});

    Office office;
    office.region_code = 7;
    office.city        = "Leeds";
    tracker.add(office);
    CHECK_EQ(tracker.save_changes(*db), std::size_t{1});

    Region replacement{7, "new"};
    tracker.remove(old);
    tracker.add(replacement);
    office.region_code = 8;
    CHECK_THROWS_AS(tracker.save_changes(*db), schemata::query_build_error);

    // Nothing was sent, and the office is still where it was.
    CHECK_EQ(count_of(*db, "regions"), std::int64_t{2});
    CHECK_EQ(schemata::from<Office>(*db, model)
                 .where(schemata::col(&Office::region_code) == std::int64_t{7})
                 .count(),
             std::int64_t{1});

    // Saved one after the other, both go through.
    tracker.forget(old);
    tracker.forget(replacement);
    CHECK_EQ(tracker.save_changes(*db), std::size_t{1});
    tracker.remove(old);
    tracker.add(replacement);
    CHECK_EQ(tracker.save_changes(*db), std::size_t{2});
    CHECK_EQ(count_of(*db, "offices"), std::int64_t{1});
}

/// `pk_row` as the database keys it, on `id`.
struct RowById {
    std::int64_t id = 0;
    std::string  code;
    std::string  name;
};

/// The same table as a model keyed on `code` describes it.
struct RowByCode {
    std::int64_t id = 0;
    std::string  code;
    std::string  name;
};

} // namespace sch_test::tracker_roundtrip

template <>
struct schemata::Entity<sch_test::tracker_roundtrip::RowById> {
    static void describe(schemata::EntityBuilder<sch_test::tracker_roundtrip::RowById>& e) {
        e.table("pk_row");
        SCH_KEY(e, id);
        SCH_PROP(e, code).max_length(20);
        SCH_PROP(e, name).max_length(20);
    }
};

template <>
struct schemata::Entity<sch_test::tracker_roundtrip::RowByCode> {
    static void describe(schemata::EntityBuilder<sch_test::tracker_roundtrip::RowByCode>& e) {
        e.table("pk_row");
        SCH_PROP(e, id);
        SCH_KEY(e, code).max_length(20);
        SCH_PROP(e, name).max_length(20);
    }
};

namespace sch_test::tracker_roundtrip {

inline void a_keyed_write_that_reaches_more_than_one_row_is_rolled_back(const OpenFn& open) {
    // A model whose key the database does not enforce -- keyed on `code` over
    // a table keyed on `id` -- addresses every row sharing the code. Removing
    // one entity deleted both rows, and save_changes() reported one statement
    // and success.
    auto db = open();

    Model by_id;
    by_id.add<RowById>();
    schemata::ensure_schema(*db, by_id);
    db->execute("INSERT INTO pk_row (id, code, name) VALUES (1, 'A', 'first')");
    db->execute("INSERT INTO pk_row (id, code, name) VALUES (2, 'B', 'second')");
    db->execute("INSERT INTO pk_row (id, code, name) VALUES (3, 'A', 'dup of A')");

    const auto rows_named = [&](std::string_view name) {
        return schemata::from<RowById>(*db, by_id)
            .where(schemata::col(&RowById::name) == std::string(name))
            .count();
    };

    Model     by_code;
    by_code.add<RowByCode>();
    RowByCode renamed{1, "A", "first"};
    RowByCode doomed{1, "A", "first"};
    RowByCode lone{2, "B", "second"};
    ChangeTracker tracker(by_code);

    // An UPDATE. Both rows change, so the MySQL family counts both too.
    tracker.track(renamed);
    renamed.name = "renamed";
    CHECK_THROWS_AS(tracker.save_changes(*db), schemata::schema_error);
    CHECK_EQ(rows_named("renamed"), std::int64_t{0});
    tracker.forget(renamed);

    // A DELETE, which names the table and what the key failed to single out.
    tracker.track(doomed);
    tracker.remove(doomed);
    std::string said;
    try {
        (void)tracker.save_changes(*db);
    } catch (const schemata::schema_error& e) {
        said = e.what();
    }
    CHECK(said.find("pk_row") != std::string::npos);
    CHECK_EQ(schemata::from<RowById>(*db, by_id).count(), std::int64_t{3});
    tracker.forget(doomed);

    // A key that does single out one row is written exactly as before.
    tracker.track(lone);
    tracker.remove(lone);
    CHECK_EQ(tracker.save_changes(*db), std::size_t{1});
    CHECK_EQ(schemata::from<RowById>(*db, by_id).count(), std::int64_t{2});
}

} // namespace sch_test::tracker_roundtrip
