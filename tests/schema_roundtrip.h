#pragma once

// End-to-end schema management, run identically against every engine.
//
// The load-bearing test here is `verify_reports_no_drift_after_ensure`. A
// differ that proposes changes to a database it just created is worse than no
// differ at all, and phantom drift is the failure mode that gets there: a
// type spelled differently on the way out than it reads back, a unique
// constraint reported as an index, a primary key counted twice. Every engine
// has its own way of producing it, so every engine runs this.

#include "harness.h"
#include "sample_model.h"

#include <functional>
#include <memory>
#include <string>

#include <schemata/core/error.h>
#include <schemata/driver/driver.h>
#include <schemata/model/entity.h>
#include <schemata/schema/manage.h>
#include <schemata/schema/snapshot.h>
#include <schemata/scaffold/emit.h>
#include <schemata/sql/ddl.h>

namespace sch_test::schema_roundtrip {

using schemata::Model;
using sample::Post;
using sample::User;

/// Opens a connection to an empty, disposable database.
using OpenFn = std::function<std::unique_ptr<schemata::driver::Connection>()>;

inline Model two_table_model() {
    Model m;
    m.add<User>().add<Post>();
    return m;
}

/// A model whose foreign key column is not explicitly indexed and whose
/// referential action is declared rather than left at the default.
inline Model plain_relation_model() {
    Model m;
    m.add<sample::Category>().add<sample::Item>();
    return m;
}

// ---------------------------------------------------------------------------

inline void ensure_creates_the_schema(const OpenFn& open) {
    auto db = open();
    const auto result = schemata::ensure_schema(*db, two_table_model());

    CHECK(!result.skipped_by_fingerprint);
    CHECK(result.applied > 0);

    const auto snapshot = schemata::read_schema(*db);
    CHECK(snapshot.find("users") != nullptr);
    CHECK(snapshot.find("posts") != nullptr);
    // Schemata's own bookkeeping must never appear, or the differ would
    // propose dropping it on the next run.
    CHECK(snapshot.find("__schemata_meta") == nullptr);
}

inline void verify_reports_no_drift_after_ensure(const OpenFn& open) {
    // The phantom-drift test. verify_schema always reads the live schema, so
    // this compares what was written against what the model asked for, with
    // no fingerprint shortcut hiding a mismatch.
    auto db = open();
    schemata::ensure_schema(*db, two_table_model());

    const auto drift = schemata::verify_schema(*db, two_table_model());
    if (!drift.empty()) {
        ::sch_test::fail(__FILE__, __LINE__,
                         "expected no drift after ensure_schema, got:\n" + drift.report());
    }
}

inline void ensure_is_idempotent(const OpenFn& open) {
    auto db = open();
    schemata::ensure_schema(*db, two_table_model());

    const auto second = schemata::ensure_schema(*db, two_table_model());
    CHECK(second.skipped_by_fingerprint);
    CHECK_EQ(second.applied, std::size_t{0});
}

inline void fingerprint_is_recorded(const OpenFn& open) {
    auto db = open();
    schemata::ensure_schema(*db, two_table_model());
    CHECK_EQ(schemata::recorded_fingerprint(*db), two_table_model().fingerprint());
}

inline void columns_round_trip_with_their_properties(const OpenFn& open) {
    auto db = open();
    schemata::ensure_schema(*db, two_table_model());

    const auto  snapshot = schemata::read_schema(*db);
    const auto* users    = snapshot.find("users");
    CHECK(users != nullptr);

    const auto* id = users->find_column("id");
    CHECK(id != nullptr);
    CHECK(id->primary_key);
    CHECK(id->identity);
    CHECK(!id->nullable);

    // Nullability comes from std::optional in the model and must survive the
    // trip to the database and back.
    CHECK(!users->find_column("email")->nullable);
    CHECK(users->find_column("display_name")->nullable);
}

inline void unique_columns_read_back_as_unique_indexes(const OpenFn& open) {
    // The emitter writes a unique column as an index because that is how both
    // engines report it. If the two disagreed, the differ would recreate it
    // on every run.
    auto db = open();
    schemata::ensure_schema(*db, two_table_model());

    const auto  snapshot = schemata::read_schema(*db);
    const auto* index    = snapshot.find("users")->find_index("UX_users_email");
    CHECK(index != nullptr);
    CHECK(index->unique);
    CHECK_EQ(index->columns.size(), std::size_t{1});
    CHECK_EQ(index->columns.front(), std::string("email"));
}

inline void primary_key_is_not_diffed_as_an_index(const OpenFn& open) {
    // Both engines report the primary key as an index. Treating it as a
    // separate object would make the differ drop and recreate it forever.
    auto db = open();
    schemata::ensure_schema(*db, two_table_model());

    const auto snapshot = schemata::read_schema(*db);
    for (const auto& index : snapshot.find("users")->indexes) {
        if (index.primary) {
            CHECK(index.columns.size() >= std::size_t{1});
        }
    }
    CHECK(schemata::verify_schema(*db, two_table_model()).empty());
}

inline void foreign_keys_round_trip(const OpenFn& open) {
    auto db = open();
    schemata::ensure_schema(*db, two_table_model());

    const auto  snapshot = schemata::read_schema(*db);
    const auto* posts    = snapshot.find("posts");
    CHECK(posts != nullptr);
    CHECK_EQ(posts->foreign_keys.size(), std::size_t{1});

    const auto& fk = posts->foreign_keys.front();
    CHECK_EQ(fk.referenced_table, std::string("users"));
    CHECK_EQ(fk.columns.front(), std::string("author_id"));
    CHECK(fk.on_delete == schemata::ReferentialAction::cascade);
}

inline void tables_are_created_in_dependency_order(const OpenFn& open) {
    // posts references users, so users has to exist first. Registering posts
    // first in the model must not change that.
    auto db = open();
    Model m;
    m.add<Post>().add<User>();
    CHECK_NOTHROW(schemata::ensure_schema(*db, m));
    CHECK(schemata::verify_schema(*db, m).empty());
}

inline void an_added_column_is_applied(const OpenFn& open) {
    auto db = open();

    // Start from a model without posts at all, then grow it.
    Model narrow;
    narrow.add<User>();
    schemata::ensure_schema(*db, narrow);
    CHECK(schemata::read_schema(*db).find("posts") == nullptr);

    const auto result = schemata::ensure_schema(*db, two_table_model());
    CHECK(result.applied > 0);
    CHECK(schemata::read_schema(*db).find("posts") != nullptr);
    CHECK(schemata::verify_schema(*db, two_table_model()).empty());
}

inline void a_column_removed_behind_our_back_is_healed(const OpenFn& open) {
    // Self-healing: something else dropped a column the model still declares.
    auto db = open();
    schemata::ensure_schema(*db, two_table_model());
    db->execute(schemata::drop_column_sql("users", "display_name", db->dialect()));

    const auto drift = schemata::verify_schema(*db, two_table_model());
    CHECK(!drift.empty());
    // Putting a nullable column back loses nothing, so healing is permitted
    // without an opt-in.
    CHECK(!drift.has_destructive());

    // The fingerprint still matches the model, so healing has to say so
    // explicitly: nothing about the model changed, only the database.
    schemata::DiffOptions heal;
    heal.ignore_fingerprint = true;
    schemata::ensure_schema(*db, two_table_model(), heal);

    CHECK(schemata::read_schema(*db).find("users")->find_column("display_name") != nullptr);
    CHECK(schemata::verify_schema(*db, two_table_model()).empty());
}

inline void the_fingerprint_fast_path_does_not_see_outside_changes(const OpenFn& open) {
    // Documents the limit of the fast path rather than pretending it is not
    // there: the fingerprint tracks the model, not the database.
    auto db = open();
    schemata::ensure_schema(*db, two_table_model());
    db->execute(schemata::drop_column_sql("users", "display_name", db->dialect()));

    const auto skipped = schemata::ensure_schema(*db, two_table_model());
    CHECK(skipped.skipped_by_fingerprint);
    CHECK_EQ(skipped.applied, std::size_t{0});

    // verify_schema always reads, so it sees what ensure_schema skipped.
    CHECK(!schemata::verify_schema(*db, two_table_model()).empty());
}

inline void destructive_operations_are_refused_by_default(const OpenFn& open) {
    auto db = open();
    schemata::ensure_schema(*db, two_table_model());

    // A table the model does not know about.
    db->execute(db->dialect() == schemata::Dialect::sqlite
                    ? "CREATE TABLE leftovers (id INTEGER PRIMARY KEY)"
                    : "CREATE TABLE leftovers (id INT PRIMARY KEY) ENGINE=InnoDB");

    schemata::DiffOptions drop_extras;
    drop_extras.drop_extra_tables  = true;
    // The model has not changed, so without this the run would take the
    // fingerprint fast path and never reach the guard being tested.
    drop_extras.ignore_fingerprint = true;

    const auto snapshot = schemata::read_schema(*db);
    const auto diff =
        schemata::diff_schema(two_table_model(), snapshot, db->dialect(), drop_extras);
    CHECK(diff.has_destructive());

    // ensure_schema refuses the whole diff rather than applying part of it.
    CHECK_THROWS_AS(schemata::ensure_schema(*db, two_table_model(), drop_extras),
                    schemata::schema_error);
    CHECK(schemata::read_schema(*db).find("leftovers") != nullptr);
}

/// Applied and converged, or the schema is stuck.
///
/// A diff that fails partway is not merely an error: the same diff is
/// proposed on the next run and fails the same way, so the model can never
/// reach the database again. `applied_and_settled` is what "the schema moved
/// forward" actually means -- the statements ran, and a second look finds
/// nothing left to do.
inline void applied_and_settled(schemata::driver::Connection& db, const Model& model) {
    schemata::DiffOptions options;
    options.allow_destructive = true;
    options.ignore_fingerprint = true;

    schemata::ensure_schema(db, model, options);

    // The second run is the one that matters. An operation that failed would
    // have thrown above; one that ran but did not achieve anything shows up
    // only here.
    CHECK(schemata::verify_schema(db, model).empty());
}

inline void a_column_is_dropped_even_when_an_index_covers_it(const OpenFn& open) {
    // SQLite refuses "DROP COLUMN" while an index names the column, and the
    // MySQL family drops the index itself and then refuses the explicit DROP
    // INDEX with 1091. Emitting the column drop first hits both.
    auto db = open();
    schemata::ensure_schema(*db, two_table_model());

    schemata::Column extra;
    extra.name     = "legacy_tag";
    extra.type     = schemata::ColumnType::text;
    extra.nullable = true;
    // Bounded, because MySQL refuses to index an unbounded TEXT without a
    // key length. Nothing to do with what is being tested; the column simply
    // has to be indexable on every engine.
    extra.max_length = 40;
    db->execute(schemata::add_column_sql("users", extra, db->dialect(), ""));

    schemata::Index ix;
    ix.name    = "IX_users_legacy_tag";
    ix.columns = {"legacy_tag"};
    db->execute(schemata::create_index_sql("users", ix, db->dialect()));

    applied_and_settled(*db, two_table_model());

    // The snapshot is held by value first. `find()` returns a pointer into
    // it, and a temporary would be gone before the next line reads it.
    const auto after = schemata::read_schema(*db);
    const auto* live = after.find("users");
    CHECK(live != nullptr);
    CHECK(live->find_column("legacy_tag") == nullptr);
    CHECK(live->find_index("IX_users_legacy_tag") == nullptr);
}

inline void a_column_is_dropped_even_when_a_foreign_key_needs_it(const OpenFn& open) {
    // InnoDB: "Cannot drop column 'legacy_ref': needed in a foreign key
    // constraint". SQLite has no DROP CONSTRAINT and rebuilds the table
    // instead, so it reaches the same place by another road -- worth running
    // on all three to prove both roads arrive.
    auto db = open();
    schemata::ensure_schema(*db, two_table_model());

    schemata::Column extra;
    extra.name     = "legacy_ref";
    extra.type     = schemata::ColumnType::int64;
    extra.nullable = true;
    db->execute(schemata::add_column_sql("posts", extra, db->dialect(), ""));

    if (db->dialect() != schemata::Dialect::sqlite) {
        db->execute(
            "ALTER TABLE `posts` ADD CONSTRAINT `FK_posts_legacy` "
            "FOREIGN KEY (`legacy_ref`) REFERENCES `users` (`id`)");
    }

    applied_and_settled(*db, two_table_model());

    const auto after = schemata::read_schema(*db);
    const auto* live = after.find("posts");
    CHECK(live != nullptr);
    CHECK(live->find_column("legacy_ref") == nullptr);
}

inline void a_column_is_dropped_even_when_a_trigger_names_it(const OpenFn& open) {
    // SQLite only: on_update_now is a trigger there, the body says
    // NEW.<column>, and SQLite refuses to drop a column any trigger mentions.
    // On the MySQL family the clause lives in the column definition and goes
    // with it, so there is nothing to order.
    auto db = open();
    if (db->dialect() != schemata::Dialect::sqlite) {
        return;
    }
    schemata::ensure_schema(*db, two_table_model());

    schemata::Column extra;
    extra.name          = "touched_at";
    extra.type          = schemata::ColumnType::timestamp;
    extra.nullable      = true;
    extra.on_update_now = true;
    db->execute(schemata::add_column_sql("users", extra, db->dialect(), ""));

    schemata::Table one;
    one.name = "users";
    one.columns.push_back(extra);
    for (const auto& statement : schemata::table_trigger_statements(one, db->dialect())) {
        db->execute(statement);
    }

    // The reader has to recognise it before the differ can drop it.
    const auto  snapshot = schemata::read_schema(*db);
    const auto* before   = snapshot.find("users");
    CHECK(before != nullptr);
    CHECK(before->find_column("touched_at") != nullptr);
    CHECK(before->find_column("touched_at")->on_update_now);

    applied_and_settled(*db, two_table_model());

    CHECK(schemata::read_schema(*db).find("users")->find_column("touched_at") == nullptr);
}

inline void extra_tables_are_dropped_parents_last(const OpenFn& open) {
    // Named so that name order -- what the reader hands over -- is the exact
    // reverse of the order a foreign key permits.
    auto db = open();
    schemata::ensure_schema(*db, two_table_model());

    const bool sqlite = db->dialect() == schemata::Dialect::sqlite;
    db->execute(sqlite ? "CREATE TABLE aaa_parent (id INTEGER PRIMARY KEY)"
                       : "CREATE TABLE `aaa_parent` (`id` INT PRIMARY KEY) ENGINE=InnoDB");
    db->execute(sqlite ? "CREATE TABLE zzz_child (id INTEGER PRIMARY KEY, "
                         "parent_id INTEGER REFERENCES aaa_parent(id))"
                       : "CREATE TABLE `zzz_child` (`id` INT PRIMARY KEY, "
                         "`parent_id` INT, CONSTRAINT `FK_zzz` FOREIGN KEY (`parent_id`) "
                         "REFERENCES `aaa_parent` (`id`)) ENGINE=InnoDB");

    // A row in the child, so SQLite's deferred check has something to refuse
    // as well -- without it SQLite would drop the parent quite happily and
    // the test would pass on the one engine for the wrong reason.
    db->execute(sqlite ? "INSERT INTO aaa_parent (id) VALUES (1)"
                       : "INSERT INTO `aaa_parent` (`id`) VALUES (1)");
    db->execute(sqlite ? "INSERT INTO zzz_child (id, parent_id) VALUES (1, 1)"
                       : "INSERT INTO `zzz_child` (`id`, `parent_id`) VALUES (1, 1)");

    schemata::DiffOptions options;
    options.allow_destructive  = true;
    options.drop_extra_tables  = true;
    options.ignore_fingerprint = true;
    schemata::ensure_schema(*db, two_table_model(), options);

    const auto after = schemata::read_schema(*db);
    CHECK(after.find("aaa_parent") == nullptr);
    CHECK(after.find("zzz_child") == nullptr);
}

inline Model camel_case_model() {
    Model m;
    m.add<sample::OrderLine>();
    return m;
}

inline void a_camel_cased_table_name_does_not_drift(const OpenFn& open) {
    // With lower_case_table_names set -- the default on Windows and macOS --
    // the server stores `OrderLine` as `orderline`. The differ compared names
    // byte for byte, so it never found the table it had just created:
    // permanent additive drift on a database that was correct, reported by
    // the one call documented as a deploy gate.
    //
    // Masked only by the fingerprint fast path, and both documented ways out
    // of that path went wrong -- verify_schema() reported drift forever, and
    // ignore_fingerprint threw "table 'orderline' already exists".
    auto       db    = open();
    const auto model = camel_case_model();

    const auto created = schemata::ensure_schema(*db, model);
    CHECK(created.applied > 0);

    // The gate.
    CHECK(schemata::verify_schema(*db, model).empty());

    // The healing path, which has to read rather than trust the fingerprint.
    schemata::DiffOptions heal;
    heal.ignore_fingerprint = true;
    CHECK_NOTHROW(schemata::ensure_schema(*db, model, heal));
    CHECK(schemata::verify_schema(*db, model).empty());

    // And the table must not look like a stranger to a run that drops them.
    schemata::DiffOptions sweep;
    sweep.ignore_fingerprint = true;
    sweep.drop_extra_tables  = true;
    sweep.allow_destructive  = true;
    CHECK_NOTHROW(schemata::ensure_schema(*db, model, sweep));

    const auto after = schemata::read_schema(*db);
    CHECK(after.find("OrderLine") != nullptr);

    // Whatever case the server chose to store, asking either way finds it.
    CHECK(after.find("orderline") != nullptr || !after.folds_table_names);
}

inline void unknown_tables_are_left_alone_by_default(const OpenFn& open) {
    // A database routinely holds tables that are none of Schemata's business.
    auto db = open();
    schemata::ensure_schema(*db, two_table_model());
    db->execute(db->dialect() == schemata::Dialect::sqlite
                    ? "CREATE TABLE other_app (id INTEGER PRIMARY KEY)"
                    : "CREATE TABLE other_app (id INT PRIMARY KEY) ENGINE=InnoDB");

    CHECK(schemata::verify_schema(*db, two_table_model()).empty());
}

inline void an_unindexed_foreign_key_does_not_drift(const OpenFn& open) {
    // InnoDB backs an unindexed foreign key with an index of its own, named
    // after the constraint. The model never declares that index, so reading
    // it back as an ordinary one makes the differ propose dropping it --
    // which is destructive, so ensure_schema then refuses the whole diff and
    // never recovers. The server also refuses the drop, since the index is
    // needed by the constraint.
    //
    // sample::Post hides this by calling .indexed() on its key column, which
    // makes InnoDB reuse that index instead. sample::Item deliberately does
    // not.
    auto db = open();
    schemata::ensure_schema(*db, plain_relation_model());

    const auto drift = schemata::verify_schema(*db, plain_relation_model());
    if (!drift.empty()) {
        ::sch_test::fail(__FILE__, __LINE__,
                         "expected no drift for an unindexed foreign key, got:\n" +
                             drift.report());
    }
}

inline void an_explicit_restrict_action_does_not_drift(const OpenFn& open) {
    // MariaDB reports RESTRICT where MySQL reports NO ACTION for identical
    // DDL, so the two are folded together when comparing. Folding only the
    // value read back would swap one permanent drift for another: a model
    // that asks for RESTRICT explicitly would never match. Both sides have
    // to be folded, or neither.
    auto db = open();
    schemata::ensure_schema(*db, plain_relation_model());

    // Bind the snapshot: find() returns a pointer into it, so reading
    // through the result of a temporary would dangle.
    const auto  snapshot = schemata::read_schema(*db);
    const auto* items    = snapshot.find("items");
    CHECK(items != nullptr);
    CHECK_EQ(items->foreign_keys.size(), std::size_t{1});

    const auto drift = schemata::verify_schema(*db, plain_relation_model());
    if (!drift.empty()) {
        ::sch_test::fail(__FILE__, __LINE__,
                         "expected no drift for an explicit RESTRICT, got:\n" + drift.report());
    }
}

inline void a_second_run_over_a_plain_relation_changes_nothing(const OpenFn& open) {
    // The shape the two bugs above actually broke: ensure, change the model,
    // ensure again. A phantom drop_index in the diff is destructive, so the
    // guard refuses the legitimate work alongside it.
    auto db = open();
    schemata::ensure_schema(*db, plain_relation_model());

    Model grown = plain_relation_model();
    grown.add<User>();
    CHECK_NOTHROW(schemata::ensure_schema(*db, grown));

    CHECK(schemata::read_schema(*db).find("users") != nullptr);
    CHECK(schemata::verify_schema(*db, grown).empty());
}

inline void a_self_referencing_table_gets_its_foreign_key(const OpenFn& open) {
    // A table that references itself is a dependency cycle of length one, so
    // no creation order can satisfy it. MySQL needs the table to exist
    // before the constraint is added, so its key is deferred; SQLite accepts
    // a forward reference and takes the key with the CREATE.
    //
    // Skipping the key on SQLite instead produced a schema that was quietly
    // incomplete and then reported drift that no run could clear, because
    // adding a constraint there needs a table rebuild.
    auto db = open();
    Model m;
    m.add<sample::Employee>();
    CHECK_NOTHROW(schemata::ensure_schema(*db, m));

    const auto  snapshot  = schemata::read_schema(*db);
    const auto* employees = snapshot.find("employees");
    CHECK(employees != nullptr);
    CHECK_EQ(employees->foreign_keys.size(), std::size_t{1});
    CHECK_EQ(employees->foreign_keys.front().referenced_table, std::string("employees"));

    CHECK(schemata::verify_schema(*db, m).empty());
}

inline void a_live_schema_scaffolds_back_into_entities(const OpenFn& open) {
    // The scaffolder's own rules are covered against fixtures with no
    // database. What needs a real server is the step before: that what the
    // reader produces from a schema Schemata itself built carries everything
    // the emitter needs -- identity, lengths, uniqueness, foreign keys.
    auto db = open();
    schemata::ensure_schema(*db, two_table_model());

    const auto snapshot = schemata::read_schema(*db);
    const auto files    = schemata::scaffold::emit(snapshot);

    // Two entities plus the context.
    CHECK_EQ(files.size(), std::size_t{3});

    std::string context;
    std::string post;
    for (const auto& f : files) {
        if (f.path == "Schema.h") {
            context = f.content;
        } else if (f.path == "Post.h") {
            post = f.content;
        }
    }
    CHECK(!context.empty());
    CHECK(!post.empty());

    const auto mentions = [](const std::string& text, std::string_view fragment) {
        return text.find(fragment) != std::string::npos;
    };

    CHECK(mentions(post, "struct Post"));
    CHECK(mentions(post, "std::optional<std::string> body{};"));

    CHECK(mentions(context, "e.table(\"users\")"));
    CHECK(mentions(context, "e.table(\"posts\")"));
    CHECK(mentions(context, ".identity()"));
    CHECK(mentions(context, ".unique()"));
    CHECK(mentions(context, "e.belongs_to<model::User>(&model::Post::author_id)"));
    CHECK(mentions(context, "schemata::ReferentialAction::cascade"));

    // The index InnoDB creates to back a foreign key is not a separate
    // object, so it must not be scaffolded as one.
    CHECK(!mentions(context, "FK_posts_users_author_id\"}"));
}

inline void an_invalid_model_is_refused_before_touching_the_database(const OpenFn& open) {
    auto db = open();
    Model broken;
    broken.add<Post>();  // User deliberately absent, so the FK cannot resolve

    CHECK_THROWS_AS(schemata::ensure_schema(*db, broken), schemata::schema_error);
    CHECK(schemata::read_schema(*db).find("posts") == nullptr);
}

inline void verify_and_ensure_agree_about_an_invalid_model(const OpenFn& open) {
    // They disagreed: verify_schema did not validate and ensure_schema did,
    // so a model could be attested as a perfect match and then refused
    // outright by the very next call. A deploy gate that passes what the
    // deploy will reject is worse than one that fails.
    auto db = open();

    Model bad;
    bad.add<Post>();  // User deliberately absent, so the FK cannot resolve

    CHECK_THROWS_AS(schemata::verify_schema(*db, bad), schemata::schema_error);
    CHECK_THROWS_AS(schemata::ensure_schema(*db, bad), schemata::schema_error);
}

} // namespace sch_test::schema_roundtrip
