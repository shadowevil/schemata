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

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

#include <schemata/core/error.h>
#include <schemata/driver/driver.h>
#include <schemata/model/entity.h>
#include <schemata/schema/manage.h>
#include <schemata/schema/migrate.h>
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
    CHECK_EQ(schemata::recorded_fingerprint(*db),
             two_table_model().fingerprint(db->dialect()));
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

/// Refuse a test that changes the database behind the library's back with
/// `ALTER TABLE ... DROP COLUMN`, where the engine has none: SQLite before
/// 3.35. What such a test checks does not depend on the engine version, so
/// the newer SQLite and the servers keep covering it.
inline void skip_without_drop_column(auto& db) {
    if (!schemata::read_schema(db).drops_columns_in_place) {
        SKIP("this SQLite has no DROP COLUMN to make the outside change with");
    }
}

inline void a_column_removed_behind_our_back_is_healed(const OpenFn& open) {
    // Self-healing: something else dropped a column the model still declares.
    auto db = open();
    skip_without_drop_column(*db);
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
    skip_without_drop_column(*db);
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

    // The trigger finds the row it stamps by primary key, so the table it is
    // generated from has to carry the key column as well as the stamped one --
    // in declaration order, which is the shape the reader regenerates to
    // recognise the trigger as the library's own.
    schemata::Column key;
    key.name        = "id";
    key.type        = schemata::ColumnType::int64;
    key.primary_key = true;
    key.identity    = true;

    schemata::Table one;
    one.name = "users";
    one.columns.push_back(std::move(key));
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

// ---------------------------------------------------------------------------
// Round 3: shapes the dependency sort could not reach, and names compared
// more strictly than the engines compare them
// ---------------------------------------------------------------------------

namespace sch_test::schema_roundtrip {

/// `narrow`, with a composite index...
struct NarrowWide {
    std::int64_t id = 0;
    std::string  a;
    std::string  b;
};

/// ...and after `b` has gone, the index narrowed under the same name.
struct NarrowSlim {
    std::int64_t id = 0;
    std::string  a;
};

/// `owner`, and `owned` before and after its named key moves column.
struct Owner {
    std::int64_t id = 0;
    std::string  name;
};

struct OwnedBefore {
    std::int64_t id = 0;
    std::int64_t p1 = 0;
};

struct OwnedAfter {
    std::int64_t                id = 0;
    std::optional<std::int64_t> p2;
};

/// `fk_child`, whose key column is indexed, unique, or neither.
struct FkParent {
    std::int64_t id = 0;
};

struct FkChildIndexed {
    std::int64_t id = 0;
    std::int64_t p1 = 0;
};

struct FkChildUnique {
    std::int64_t id = 0;
    std::int64_t p1 = 0;
};

struct FkChildBare {
    std::int64_t id = 0;
    std::int64_t p1 = 0;
};

/// `code_parent`, before and after its unique `code` column goes.
struct CodeParentWith {
    std::int64_t id = 0;
    std::string  code;
};

struct CodeParentWithout {
    std::int64_t id = 0;
};

/// A reference between two tables whose declared names a folding server
/// stores lower-cased.
struct MixedHead {
    std::int64_t id = 0;
    std::string  v;
};

struct MixedLine {
    std::int64_t id      = 0;
    std::int64_t head_id = 0;
};

/// `case_col`, with its indexed column spelled `name` and then `Name`.
struct CaseColumnBefore {
    std::int64_t id = 0;
    std::string  name;
};

struct CaseColumnAfter {
    std::int64_t id = 0;
    std::string  name;
};

/// `ord_case`, then `Ord_Case`, with a column that maintains itself -- which
/// on SQLite is a trigger whose name carries the table's.
struct CaseTableBefore {
    std::int64_t        id = 0;
    std::string         v;
    schemata::timestamp touched;
};

struct CaseTableAfter {
    std::int64_t        id = 0;
    std::string         v;
    schemata::timestamp touched;
};

} // namespace sch_test::schema_roundtrip

template <>
struct schemata::Entity<sch_test::schema_roundtrip::NarrowWide> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::NarrowWide>& e) {
        e.table("narrow");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, a).max_length(40);
        SCH_PROP(e, b).max_length(40);
        e.index({"a", "b"}, false, "IX_narrow_pair");
    }
};

template <>
struct schemata::Entity<sch_test::schema_roundtrip::NarrowSlim> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::NarrowSlim>& e) {
        e.table("narrow");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, a).max_length(40);
        e.index({"a"}, false, "IX_narrow_pair");
    }
};

template <>
struct schemata::Entity<sch_test::schema_roundtrip::Owner> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::Owner>& e) {
        e.table("owner");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, name).max_length(20);
    }
};

template <>
struct schemata::Entity<sch_test::schema_roundtrip::OwnedBefore> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::OwnedBefore>& e) {
        using O = sch_test::schema_roundtrip::OwnedBefore;
        e.table("owned");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, p1);
        e.belongs_to<sch_test::schema_roundtrip::Owner>(&O::p1).constraint_name("FK_owned_owner");
    }
};

template <>
struct schemata::Entity<sch_test::schema_roundtrip::OwnedAfter> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::OwnedAfter>& e) {
        using O = sch_test::schema_roundtrip::OwnedAfter;
        e.table("owned");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, p2);
        e.belongs_to<sch_test::schema_roundtrip::Owner>(&O::p2).constraint_name("FK_owned_owner");
    }
};

template <>
struct schemata::Entity<sch_test::schema_roundtrip::FkParent> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::FkParent>& e) {
        e.table("fk_parent");
        SCH_KEY(e, id).identity();
    }
};

template <>
struct schemata::Entity<sch_test::schema_roundtrip::FkChildIndexed> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::FkChildIndexed>& e) {
        using C = sch_test::schema_roundtrip::FkChildIndexed;
        e.table("fk_child");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, p1).indexed();
        e.belongs_to<sch_test::schema_roundtrip::FkParent>(&C::p1);
    }
};

template <>
struct schemata::Entity<sch_test::schema_roundtrip::FkChildUnique> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::FkChildUnique>& e) {
        using C = sch_test::schema_roundtrip::FkChildUnique;
        e.table("fk_child");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, p1).unique();
        e.belongs_to<sch_test::schema_roundtrip::FkParent>(&C::p1);
    }
};

template <>
struct schemata::Entity<sch_test::schema_roundtrip::FkChildBare> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::FkChildBare>& e) {
        using C = sch_test::schema_roundtrip::FkChildBare;
        e.table("fk_child");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, p1);
        e.belongs_to<sch_test::schema_roundtrip::FkParent>(&C::p1);
    }
};

template <>
struct schemata::Entity<sch_test::schema_roundtrip::CodeParentWith> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::CodeParentWith>& e) {
        e.table("code_parent");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, code).max_length(20).unique();
    }
};

template <>
struct schemata::Entity<sch_test::schema_roundtrip::CodeParentWithout> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::CodeParentWithout>& e) {
        e.table("code_parent");
        SCH_KEY(e, id).identity();
    }
};

template <>
struct schemata::Entity<sch_test::schema_roundtrip::MixedHead> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::MixedHead>& e) {
        e.table("OrderHead");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, v).max_length(10);
    }
};

template <>
struct schemata::Entity<sch_test::schema_roundtrip::MixedLine> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::MixedLine>& e) {
        using L = sch_test::schema_roundtrip::MixedLine;
        e.table("OrderLine");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, head_id);
        e.belongs_to<sch_test::schema_roundtrip::MixedHead>(&L::head_id);
    }
};

template <>
struct schemata::Entity<sch_test::schema_roundtrip::CaseColumnBefore> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::CaseColumnBefore>& e) {
        using C = sch_test::schema_roundtrip::CaseColumnBefore;
        e.table("case_col");
        SCH_KEY(e, id).identity();
        e.prop("name", &C::name).max_length(40).indexed();
    }
};

template <>
struct schemata::Entity<sch_test::schema_roundtrip::CaseColumnAfter> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::CaseColumnAfter>& e) {
        using C = sch_test::schema_roundtrip::CaseColumnAfter;
        e.table("case_col");
        SCH_KEY(e, id).identity();
        e.prop("Name", &C::name).max_length(40).indexed();
    }
};

template <>
struct schemata::Entity<sch_test::schema_roundtrip::CaseTableBefore> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::CaseTableBefore>& e) {
        e.table("ord_case");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, v).max_length(10);
        SCH_PROP(e, touched).on_update_now();
    }
};

template <>
struct schemata::Entity<sch_test::schema_roundtrip::CaseTableAfter> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::CaseTableAfter>& e) {
        e.table("Ord_Case");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, v).max_length(10);
        SCH_PROP(e, touched).on_update_now();
    }
};

namespace sch_test::schema_roundtrip {

/// The model reached in one run, and a second run that finds nothing to do.
///
/// A wedge fails on the second run as surely as on the first -- the same
/// diff comes back and is refused the same way -- so proving the first went
/// through is half of proving the schema can move forward.
inline void settles_in_one_run(schemata::driver::Connection& db, const Model& model) {
    applied_and_settled(db, model);

    schemata::DiffOptions again;
    again.allow_destructive  = true;
    again.ignore_fingerprint = true;
    const auto second = schemata::ensure_schema(db, model, again);
    if (!second.diff.empty()) {
        ::sch_test::fail(__FILE__, __LINE__,
                         "expected nothing left for a second run, got:\n" + second.diff.report());
    }
}

inline std::int64_t count_rows(schemata::driver::Connection& db, std::string_view sql) {
    auto stmt = db.prepare(sql);
    return stmt->step() ? stmt->get_int64(0) : -1;
}

inline void an_index_narrowed_under_its_own_name_survives_its_column_going(const OpenFn& open) {
    // A recreate travelled as one build-up operation carrying its own DROP
    // INDEX, so the drop ran after the column's. SQLite refuses to drop a
    // column an index still names ("error in index ... after drop column"),
    // and did so on every run.
    auto db = open();

    Model wide;
    wide.add<NarrowWide>();
    schemata::ensure_schema(*db, wide);
    db->execute("INSERT INTO narrow (a, b) VALUES ('x', 'y')");

    Model slim;
    slim.add<NarrowSlim>();
    settles_in_one_run(*db, slim);

    const auto  after = schemata::read_schema(*db);
    const auto* live  = after.find("narrow");
    CHECK(live != nullptr);
    if (live != nullptr) {
        CHECK(live->find_column("b") == nullptr);
        const auto* index = live->find_index("IX_narrow_pair");
        CHECK(index != nullptr);
        if (index != nullptr) {
            CHECK_EQ(index->columns.size(), std::size_t{1});
        }
    }
    CHECK_EQ(count_rows(*db, "SELECT COUNT(*) FROM narrow"), std::int64_t{1});
}

inline void a_named_foreign_key_can_move_to_another_column(const OpenFn& open) {
    // A key that keeps its constraint_name() while moving to a new column is
    // matched by name on the MySQL family, so its DROP FOREIGN KEY rode
    // inside the add, after the old column's drop -- and InnoDB refused that
    // drop on every run, with the new column already committed. SQLite
    // rebuilds the table and runs here to prove its road arrives too.
    auto db = open();

    Model before;
    before.add<Owner>().add<OwnedBefore>();
    schemata::ensure_schema(*db, before);
    db->execute("INSERT INTO owner (name) VALUES ('p')");
    db->execute("INSERT INTO owned (p1) VALUES (1)");

    Model after;
    after.add<Owner>().add<OwnedAfter>();
    settles_in_one_run(*db, after);

    const auto  snapshot = schemata::read_schema(*db);
    const auto* owned    = snapshot.find("owned");
    CHECK(owned != nullptr);
    if (owned != nullptr) {
        CHECK(owned->find_column("p1") == nullptr);
        CHECK_EQ(owned->foreign_keys.size(), std::size_t{1});
        if (!owned->foreign_keys.empty()) {
            CHECK_EQ(owned->foreign_keys.front().columns.front(), std::string("p2"));
        }
    }
    CHECK_EQ(count_rows(*db, "SELECT COUNT(*) FROM owned"), std::int64_t{1});
}

/// Take the declared index away from a key column that InnoDB was using it
/// to back.
inline void removing_the_index_under_a_foreign_key(const OpenFn& open, const Model& declared) {
    auto db = open();
    schemata::ensure_schema(*db, declared);
    db->execute("INSERT INTO fk_parent (id) VALUES (1)");
    db->execute("INSERT INTO fk_child (p1) VALUES (1)");

    Model bare;
    bare.add<FkParent>().add<FkChildBare>();
    settles_in_one_run(*db, bare);

    // The key is still there and still enforced.
    const auto  snapshot = schemata::read_schema(*db);
    const auto* child    = snapshot.find("fk_child");
    CHECK(child != nullptr);
    if (child != nullptr) {
        CHECK_EQ(child->foreign_keys.size(), std::size_t{1});
        CHECK(child->find_index("IX_fk_child_p1") == nullptr);
        CHECK(child->find_index("UX_fk_child_p1") == nullptr);
    }
    CHECK_THROWS_AS(db->execute("INSERT INTO fk_child (p1) VALUES (999)"),
                    schemata::constraint_violation);
}

inline void removing_indexed_from_a_foreign_key_column_converges(const OpenFn& open) {
    // InnoDB backs a key with an index the user declared over the same column
    // and creates none of its own. Remove indexed() and DROP INDEX is refused
    // (1553) while the key stands -- no ordering of the operations the diff
    // had could get past it, on any run.
    Model declared;
    declared.add<FkParent>().add<FkChildIndexed>();
    removing_the_index_under_a_foreign_key(open, declared);
}

inline void removing_unique_from_a_foreign_key_column_converges(const OpenFn& open) {
    Model declared;
    declared.add<FkParent>().add<FkChildUnique>();
    removing_the_index_under_a_foreign_key(open, declared);
}

inline void an_extra_table_referencing_a_dropped_column_goes_first(const OpenFn& open) {
    // The leftover references a column the model drops, and the run is asked
    // to drop leftovers. Every drop_table was appended after all the kept
    // tables' work, so InnoDB refused the kept table's DROP INDEX (1553):
    // the one thing in its way was the table scheduled last.
    auto db = open();

    Model with;
    with.add<CodeParentWith>();
    schemata::ensure_schema(*db, with);

    const bool sqlite = db->dialect() == schemata::Dialect::sqlite;
    db->execute(sqlite ? "CREATE TABLE legacy_child (id INTEGER PRIMARY KEY, "
                         "code TEXT REFERENCES code_parent(code))"
                       : "CREATE TABLE `legacy_child` (`id` INT PRIMARY KEY, "
                         "`code` VARCHAR(20), CONSTRAINT `fk_legacy_code` FOREIGN KEY "
                         "(`code`) REFERENCES `code_parent` (`code`)) "
                         "ENGINE=InnoDB DEFAULT CHARSET=utf8mb4");
    db->execute("INSERT INTO code_parent (code) VALUES ('x')");
    db->execute("INSERT INTO legacy_child (id, code) VALUES (1, 'x')");

    Model without;
    without.add<CodeParentWithout>();

    schemata::DiffOptions options;
    options.allow_destructive  = true;
    options.drop_extra_tables  = true;
    options.ignore_fingerprint = true;
    CHECK_NOTHROW(schemata::ensure_schema(*db, without, options));

    const auto after = schemata::read_schema(*db);
    CHECK(after.find("legacy_child") == nullptr);
    CHECK(after.find("code_parent") != nullptr);
    if (const auto* parent = after.find("code_parent")) {
        CHECK(parent->find_column("code") == nullptr);
    }

    CHECK(schemata::ensure_schema(*db, without, options).diff.empty());
}

inline void extra_tables_in_a_reference_cycle_are_dropped(const OpenFn& open) {
    // Two leftovers referencing each other, a row each. No order of two DROP
    // TABLEs gets past that -- MySQL refuses the first outright, MariaDB and
    // SQLite refuse it for the row -- and the diff emitted them as they stood
    // and let the server say so, on every run. The snapshot holds both
    // constraints, so there was always a way through.
    auto db = open();
    schemata::ensure_schema(*db, two_table_model());

    if (db->dialect() == schemata::Dialect::sqlite) {
        db->execute("CREATE TABLE cyc_a (id INTEGER PRIMARY KEY, "
                    "b_id INTEGER REFERENCES cyc_b(id))");
        db->execute("CREATE TABLE cyc_b (id INTEGER PRIMARY KEY, "
                    "a_id INTEGER REFERENCES cyc_a(id))");
    } else {
        db->execute("CREATE TABLE cyc_a (id INT PRIMARY KEY, b_id INT) ENGINE=InnoDB");
        db->execute("CREATE TABLE cyc_b (id INT PRIMARY KEY, a_id INT, CONSTRAINT fk_b_a "
                    "FOREIGN KEY (a_id) REFERENCES cyc_a(id)) ENGINE=InnoDB");
        db->execute("ALTER TABLE cyc_a ADD CONSTRAINT fk_a_b FOREIGN KEY (b_id) "
                    "REFERENCES cyc_b(id)");
    }
    db->execute("INSERT INTO cyc_a (id, b_id) VALUES (1, NULL)");
    db->execute("INSERT INTO cyc_b (id, a_id) VALUES (1, 1)");
    db->execute("UPDATE cyc_a SET b_id = 1");

    schemata::DiffOptions options;
    options.allow_destructive  = true;
    options.drop_extra_tables  = true;
    options.ignore_fingerprint = true;
    CHECK_NOTHROW(schemata::ensure_schema(*db, two_table_model(), options));

    const auto after = schemata::read_schema(*db);
    CHECK(after.find("cyc_a") == nullptr);
    CHECK(after.find("cyc_b") == nullptr);
    CHECK(after.find("users") != nullptr);
    CHECK(schemata::ensure_schema(*db, two_table_model(), options).diff.empty());

    // Enforcement, suspended for the drops on SQLite, is back afterwards.
    if (db->dialect() == schemata::Dialect::sqlite) {
        CHECK_EQ(count_rows(*db, "PRAGMA foreign_keys"), std::int64_t{1});
    }
}

inline void a_foreign_key_to_a_mixed_case_table_does_not_drift(const OpenFn& open) {
    // A folding server reports REFERENCED_TABLE_NAME lower-cased, and the key
    // was compared byte for byte against the model's `OrderHead`: drift on a
    // database the call had just built, and a healing run refused whole
    // because the phantom was destructive.
    auto       db = open();
    Model      m;
    m.add<MixedHead>().add<MixedLine>();

    schemata::ensure_schema(*db, m);
    const auto drift = schemata::verify_schema(*db, m);
    if (!drift.empty()) {
        ::sch_test::fail(__FILE__, __LINE__,
                         "expected no drift for a mixed-case reference, got:\n" +
                             drift.report());
    }

    schemata::DiffOptions heal;
    heal.ignore_fingerprint = true;
    CHECK_NOTHROW(schemata::ensure_schema(*db, m, heal));
    CHECK(schemata::ensure_schema(*db, m, heal).diff.empty());
}

inline void a_column_renamed_by_case_only_is_no_change(const OpenFn& open) {
    // Column and index names are case-insensitive on all three engines, and
    // validate() says as much -- but the differ matched them byte for byte.
    // `name` becoming `Name` was an ADD COLUMN every engine refused as a
    // duplicate, on every run, beside a "drop column" that loses nothing.
    auto db = open();

    Model before;
    before.add<CaseColumnBefore>();
    schemata::ensure_schema(*db, before);
    db->execute("INSERT INTO case_col (name) VALUES ('kept')");

    Model after;
    after.add<CaseColumnAfter>();

    schemata::EnsureResult result;
    CHECK_NOTHROW(result = schemata::ensure_schema(*db, after));
    CHECK(result.diff.empty());
    CHECK(schemata::verify_schema(*db, after).empty());
    CHECK_EQ(count_rows(*db, "SELECT COUNT(*) FROM case_col WHERE name = 'kept'"),
             std::int64_t{1});
}

inline void a_table_renamed_by_case_only_is_no_change(const OpenFn& open) {
    // SQLite preserves a table name's case and compares it without, and the
    // snapshot said otherwise: `ord_case` becoming `Ord_Case` was a CREATE
    // TABLE refused as "already exists" on every run. The MySQL family
    // already folded where the server does; this holds it to that as well.
    auto db = open();

    Model before;
    before.add<CaseTableBefore>();
    schemata::ensure_schema(*db, before);
    db->execute("INSERT INTO ord_case (v, touched) VALUES ('row', '2000-01-01 00:00:00.000000')");

    Model after;
    after.add<CaseTableAfter>();

    CHECK_NOTHROW(schemata::ensure_schema(*db, after));
    CHECK(schemata::verify_schema(*db, after).empty());

    schemata::DiffOptions again;
    again.ignore_fingerprint = true;
    CHECK(schemata::ensure_schema(*db, after, again).diff.empty());

    CHECK_EQ(count_rows(*db, "SELECT COUNT(*) FROM ord_case"), std::int64_t{1});

    // And the column still maintains itself, which on SQLite means the
    // trigger kept the name it was recognised by.
    db->execute("UPDATE ord_case SET v = 'moved'");
    CHECK_EQ(count_rows(*db, "SELECT COUNT(*) FROM ord_case "
                             "WHERE touched = '2000-01-01 00:00:00.000000'"),
             std::int64_t{0});
}

} // namespace sch_test::schema_roundtrip

// ---------------------------------------------------------------------------
// Round 4: keys, the columns under them, and a table built in one statement
// ---------------------------------------------------------------------------

namespace sch_test::schema_roundtrip {

/// `pk_row`, keyed on `id` and then on `code`.
struct KeyedById {
    std::int64_t id = 0;
    std::string  code;
    std::string  name;
};

struct KeyedByCode {
    std::int64_t id = 0;
    std::string  code;
    std::string  name;
};

/// `rt_parent` and `rt_child`, keyed on INT and then on BIGINT.
struct NarrowKeyParent {
    std::int32_t id = 0;
    std::string  name;
};

struct NarrowKeyChild {
    std::int32_t id        = 0;
    std::int32_t parent_id = 0;
};

struct WideKeyParent {
    std::int64_t id = 0;
    std::string  name;
};

struct WideKeyChild {
    std::int64_t id        = 0;
    std::int64_t parent_id = 0;
};

/// `tl_parent` and `tl_child`, keyed on VARCHAR(20) and then on VARCHAR(40).
struct ShortCodeParent {
    std::string code;
    std::string name;
};

struct ShortCodeChild {
    std::int64_t id = 0;
    std::string  code;
};

struct LongCodeParent {
    std::string code;
    std::string name;
};

struct LongCodeChild {
    std::int64_t id = 0;
    std::string  code;
};

/// `ct_parent` and `ct_child`, and the same two renamed by case only.
struct CaseFkParentBefore {
    std::int64_t id = 0;
    std::string  v;
};

struct CaseFkChildBefore {
    std::int64_t id  = 0;
    std::int64_t pid = 0;
};

struct CaseFkParentAfter {
    std::int64_t id = 0;
    std::string  v;
};

struct CaseFkChildAfter {
    std::int64_t id  = 0;
    std::int64_t pid = 0;
};

/// `ix_parent` and `ix_child`: a unique column, a composite unique index in an
/// order of its own, an index covering one foreign key and none covering
/// another.
struct IndexedParent {
    std::int64_t id = 0;
    std::string  code;
};

struct IndexedChild {
    std::int64_t                id        = 0;
    std::int64_t                parent_id = 0;
    std::optional<std::int64_t> other_id;
    std::string                 a;
    std::string                 b;
    std::int32_t                sort_order = 0;
};

} // namespace sch_test::schema_roundtrip

template <>
struct schemata::Entity<sch_test::schema_roundtrip::KeyedById> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::KeyedById>& e) {
        e.table("pk_row");
        SCH_KEY(e, id);
        SCH_PROP(e, code).max_length(20);
        SCH_PROP(e, name).max_length(20);
    }
};

template <>
struct schemata::Entity<sch_test::schema_roundtrip::KeyedByCode> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::KeyedByCode>& e) {
        e.table("pk_row");
        SCH_PROP(e, id);
        SCH_KEY(e, code).max_length(20);
        SCH_PROP(e, name).max_length(20);
    }
};

template <>
struct schemata::Entity<sch_test::schema_roundtrip::NarrowKeyParent> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::NarrowKeyParent>& e) {
        e.table("rt_parent");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, name).max_length(20);
    }
};

template <>
struct schemata::Entity<sch_test::schema_roundtrip::NarrowKeyChild> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::NarrowKeyChild>& e) {
        using sch_test::schema_roundtrip::NarrowKeyChild;
        e.table("rt_child");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, parent_id);
        e.belongs_to<sch_test::schema_roundtrip::NarrowKeyParent>(&NarrowKeyChild::parent_id);
    }
};

template <>
struct schemata::Entity<sch_test::schema_roundtrip::WideKeyParent> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::WideKeyParent>& e) {
        e.table("rt_parent");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, name).max_length(20);
    }
};

template <>
struct schemata::Entity<sch_test::schema_roundtrip::WideKeyChild> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::WideKeyChild>& e) {
        using sch_test::schema_roundtrip::WideKeyChild;
        e.table("rt_child");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, parent_id);
        e.belongs_to<sch_test::schema_roundtrip::WideKeyParent>(&WideKeyChild::parent_id);
    }
};

template <>
struct schemata::Entity<sch_test::schema_roundtrip::ShortCodeParent> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::ShortCodeParent>& e) {
        e.table("tl_parent");
        SCH_KEY(e, code).max_length(20);
        SCH_PROP(e, name).max_length(20);
    }
};

template <>
struct schemata::Entity<sch_test::schema_roundtrip::ShortCodeChild> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::ShortCodeChild>& e) {
        using sch_test::schema_roundtrip::ShortCodeChild;
        e.table("tl_child");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, code).max_length(20);
        e.belongs_to<sch_test::schema_roundtrip::ShortCodeParent>(&ShortCodeChild::code);
    }
};

template <>
struct schemata::Entity<sch_test::schema_roundtrip::LongCodeParent> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::LongCodeParent>& e) {
        e.table("tl_parent");
        SCH_KEY(e, code).max_length(40);
        SCH_PROP(e, name).max_length(20);
    }
};

template <>
struct schemata::Entity<sch_test::schema_roundtrip::LongCodeChild> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::LongCodeChild>& e) {
        using sch_test::schema_roundtrip::LongCodeChild;
        e.table("tl_child");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, code).max_length(40);
        e.belongs_to<sch_test::schema_roundtrip::LongCodeParent>(&LongCodeChild::code);
    }
};

template <>
struct schemata::Entity<sch_test::schema_roundtrip::CaseFkParentBefore> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::CaseFkParentBefore>& e) {
        e.table("ct_parent");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, v).max_length(10);
    }
};

template <>
struct schemata::Entity<sch_test::schema_roundtrip::CaseFkChildBefore> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::CaseFkChildBefore>& e) {
        using sch_test::schema_roundtrip::CaseFkChildBefore;
        e.table("ct_child");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, pid);
        e.belongs_to<sch_test::schema_roundtrip::CaseFkParentBefore>(&CaseFkChildBefore::pid);
    }
};

template <>
struct schemata::Entity<sch_test::schema_roundtrip::CaseFkParentAfter> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::CaseFkParentAfter>& e) {
        e.table("CT_Parent");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, v).max_length(10);
    }
};

template <>
struct schemata::Entity<sch_test::schema_roundtrip::CaseFkChildAfter> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::CaseFkChildAfter>& e) {
        using sch_test::schema_roundtrip::CaseFkChildAfter;
        e.table("CT_Child");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, pid);
        e.belongs_to<sch_test::schema_roundtrip::CaseFkParentAfter>(&CaseFkChildAfter::pid);
    }
};

template <>
struct schemata::Entity<sch_test::schema_roundtrip::IndexedParent> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::IndexedParent>& e) {
        e.table("ix_parent");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, code).max_length(20).unique();
    }
};

template <>
struct schemata::Entity<sch_test::schema_roundtrip::IndexedChild> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::IndexedChild>& e) {
        using sch_test::schema_roundtrip::IndexedChild;
        using sch_test::schema_roundtrip::IndexedParent;
        e.table("ix_child");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, parent_id).indexed();
        SCH_PROP(e, other_id);
        SCH_PROP(e, a).max_length(20);
        SCH_PROP(e, b).max_length(20);
        SCH_PROP(e, sort_order);
        e.index({"b", "a", "sort_order"}, true, "UX_ix_child_ba");
        e.belongs_to<IndexedParent>(&IndexedChild::parent_id);
        e.belongs_to<IndexedParent>(&IndexedChild::other_id);
    }
};

namespace sch_test::schema_roundtrip {

inline void a_primary_key_moved_to_another_column_is_applied_only_on_opt_in(const OpenFn& open) {
    // Which columns make the key was never compared. The model moved its key
    // from `id` to `code`, verify_schema attested a table still keyed on `id`,
    // and the database went on accepting two rows the model calls one.
    auto db = open();

    Model by_id;
    by_id.add<KeyedById>();
    schemata::ensure_schema(*db, by_id);
    db->execute("INSERT INTO pk_row (id, code, name) VALUES (1, 'A', 'first')");
    db->execute("INSERT INTO pk_row (id, code, name) VALUES (2, 'B', 'second')");

    Model by_code;
    by_code.add<KeyedByCode>();

    const auto drift = schemata::verify_schema(*db, by_code);
    CHECK(drift.has_destructive());
    CHECK(drift.report().find("primary key") != std::string::npos);
    CHECK_THROWS_AS(schemata::ensure_schema(*db, by_code), schemata::schema_error);

    schemata::DiffOptions destructive;
    destructive.allow_destructive = true;
    CHECK_NOTHROW(schemata::ensure_schema(*db, by_code, destructive));

    const auto  snapshot = schemata::read_schema(*db);
    const auto* table    = snapshot.find("pk_row");
    CHECK(table != nullptr);
    if (table != nullptr) {
        const auto keys = table->key_columns();
        CHECK_EQ(keys.size(), std::size_t{1});
        if (!keys.empty()) {
            CHECK_EQ(keys.front()->name, std::string("code"));
        }
    }
    CHECK(schemata::verify_schema(*db, by_code).empty());
    CHECK_EQ(count_rows(*db, "SELECT COUNT(*) FROM pk_row"), std::int64_t{2});

    // And the database now holds the model's key to what the model says.
    CHECK_THROWS_AS(db->execute("INSERT INTO pk_row (id, code, name) VALUES (3, 'A', 'dup')"),
                    schemata::constraint_violation);
}

inline void a_key_column_a_foreign_key_references_can_be_widened(const OpenFn& open) {
    // Both key columns widened from INT to BIGINT. MySQL refused the first
    // MODIFY (3780) and MariaDB refused it too (1833) -- on every run, with
    // every option, because the key stood through the column work.
    auto db = open();

    Model narrow;
    narrow.add<NarrowKeyParent>().add<NarrowKeyChild>();
    schemata::ensure_schema(*db, narrow);
    db->execute("INSERT INTO rt_parent (name) VALUES ('p1')");
    db->execute("INSERT INTO rt_child (parent_id) VALUES (1)");

    Model wide;
    wide.add<WideKeyParent>().add<WideKeyChild>();
    CHECK_NOTHROW(schemata::ensure_schema(*db, wide));

    const auto drift = schemata::verify_schema(*db, wide);
    if (!drift.empty()) {
        ::sch_test::fail(__FILE__, __LINE__,
                         "expected the widened keys to settle, got:\n" + drift.report());
    }
    CHECK_EQ(count_rows(*db, "SELECT COUNT(*) FROM rt_child"), std::int64_t{1});
    CHECK_THROWS_AS(db->execute("INSERT INTO rt_child (parent_id) VALUES (999)"),
                    schemata::constraint_violation);
}

inline void a_new_table_can_reference_a_key_the_same_run_widens(const OpenFn& open) {
    // The child table arrives in the very run that widens the key it
    // references. Its CREATE runs before any existing table's column work, so
    // it named rt_parent.id as that column still was: MySQL refused the CREATE
    // (3780) and MariaDB refused it as errno 150. Nothing could be applied at
    // all, because the column change that would have made the two fit came
    // after the statement that failed.
    auto db = open();

    Model narrow;
    narrow.add<NarrowKeyParent>();
    schemata::ensure_schema(*db, narrow);
    db->execute("INSERT INTO rt_parent (name) VALUES ('p1')");

    Model wide;
    wide.add<WideKeyParent>().add<WideKeyChild>();
    CHECK_NOTHROW(schemata::ensure_schema(*db, wide));

    const auto drift = schemata::verify_schema(*db, wide);
    if (!drift.empty()) {
        ::sch_test::fail(__FILE__, __LINE__,
                         "expected the widened key and the new table to settle, got:\n" +
                             drift.report());
    }

    // The key the new table arrived with is a real one.
    db->execute("INSERT INTO rt_child (parent_id) VALUES (1)");
    CHECK_EQ(count_rows(*db, "SELECT COUNT(*) FROM rt_child"), std::int64_t{1});
    CHECK_THROWS_AS(db->execute("INSERT INTO rt_child (parent_id) VALUES (999)"),
                    schemata::constraint_violation);
}

inline void a_text_key_a_foreign_key_references_can_be_lengthened(const OpenFn& open) {
    // MySQL lengthens a VARCHAR under a foreign key in place. MariaDB refused
    // (1833), on every run.
    auto db = open();

    Model shorter;
    shorter.add<ShortCodeParent>().add<ShortCodeChild>();
    schemata::ensure_schema(*db, shorter);
    db->execute("INSERT INTO tl_parent (code, name) VALUES ('a', 'x')");
    db->execute("INSERT INTO tl_child (code) VALUES ('a')");

    Model longer;
    longer.add<LongCodeParent>().add<LongCodeChild>();
    CHECK_NOTHROW(schemata::ensure_schema(*db, longer));

    const auto drift = schemata::verify_schema(*db, longer);
    if (!drift.empty()) {
        ::sch_test::fail(__FILE__, __LINE__,
                         "expected the lengthened key to settle, got:\n" + drift.report());
    }
    CHECK_EQ(count_rows(*db, "SELECT COUNT(*) FROM tl_child"), std::int64_t{1});
    CHECK_THROWS_AS(db->execute("INSERT INTO tl_child (code) VALUES ('nope')"),
                    schemata::constraint_violation);
}

inline void a_table_renamed_by_case_only_keeps_its_foreign_keys(const OpenFn& open) {
    // A foreign key's default name carries its tables as they were declared,
    // and on the MySQL family it was found and claimed byte for byte. Renaming
    // both tables by case alone dropped the key and added it back --
    // destructive, so every default run was refused.
    auto db = open();
    if (!schemata::read_schema(*db).folds_table_names) {
        SKIP("this server keeps table names as written, so a change of case names "
             "different tables");
    }

    Model before;
    before.add<CaseFkParentBefore>().add<CaseFkChildBefore>();
    schemata::ensure_schema(*db, before);
    db->execute("INSERT INTO ct_parent (v) VALUES ('x')");
    db->execute("INSERT INTO ct_child (pid) VALUES (1)");

    Model after;
    after.add<CaseFkParentAfter>().add<CaseFkChildAfter>();

    schemata::EnsureResult result;
    CHECK_NOTHROW(result = schemata::ensure_schema(*db, after));
    CHECK(result.diff.empty());
    for (const auto& op : result.diff.operations) {
        CHECK_EQ(op.description, std::string("<no drift expected>"));
    }
    CHECK(schemata::verify_schema(*db, after).empty());
    CHECK_EQ(count_rows(*db, "SELECT COUNT(*) FROM ct_child"), std::int64_t{1});
}

inline void a_first_build_reads_every_index_back_as_declared(const OpenFn& open) {
    // On the MySQL family a new table's indexes are declared inside its
    // CREATE TABLE, so a build cut off partway cannot leave the table without
    // them. What reads back has to be what separate CREATE INDEX statements
    // left: the same names, uniqueness and column order, and InnoDB's own
    // index for the key no declared index covers.
    auto db = open();

    Model m;
    m.add<IndexedParent>().add<IndexedChild>();
    CHECK_NOTHROW(schemata::ensure_schema(*db, m));

    const auto drift = schemata::verify_schema(*db, m);
    if (!drift.empty()) {
        ::sch_test::fail(__FILE__, __LINE__,
                         "expected a first build to read back clean, got:\n" + drift.report());
    }
    schemata::DiffOptions again;
    again.ignore_fingerprint = true;
    CHECK(schemata::ensure_schema(*db, m, again).diff.empty());

    const auto  snapshot = schemata::read_schema(*db);
    const auto* child    = snapshot.find("ix_child");
    CHECK(child != nullptr);
    if (child == nullptr) {
        return;
    }
    const auto* composite = child->find_index("UX_ix_child_ba");
    CHECK(composite != nullptr);
    if (composite != nullptr) {
        CHECK(composite->unique);
        CHECK(composite->columns == (std::vector<std::string>{"b", "a", "sort_order"}));
    }
    const auto* covering = child->find_index("IX_ix_child_parent_id");
    CHECK(covering != nullptr);
    if (covering != nullptr) {
        CHECK(!covering->unique);
    }

    db->execute("INSERT INTO ix_parent (code) VALUES ('p')");
    CHECK_THROWS_AS(db->execute("INSERT INTO ix_parent (code) VALUES ('p')"),
                    schemata::constraint_violation);
}

inline void table_exists_answers_for_base_tables_only(const OpenFn& open) {
    auto db = open();
    db->execute("CREATE TABLE te_items (id INTEGER NOT NULL PRIMARY KEY)");
    db->execute("CREATE VIEW te_view AS SELECT id FROM te_items");
    db->execute("CREATE TEMPORARY TABLE te_scratch (id INTEGER)");

    CHECK(schemata::table_exists(*db, "te_items"));
    CHECK(!schemata::table_exists(*db, "te_view"));
    CHECK(!schemata::table_exists(*db, "te_scratch"));
    CHECK(!schemata::table_exists(*db, "te_missing"));
    if (db->dialect() == schemata::Dialect::sqlite) {
        CHECK(schemata::table_exists(*db, "TE_ITEMS"));
        CHECK_THROWS_AS((void)schemata::table_exists(*db, "te_items", "main"),
                        schemata::schema_error);
        CHECK_THROWS_AS((void)schemata::schema_exists(*db, "main"), schemata::schema_error);
    }

    // Only reads, so a transaction is no obstacle.
    db->begin();
    CHECK(schemata::table_exists(*db, "te_items"));
    db->rollback();
}

struct LevelBefore {
    std::int32_t id = 0;
    std::string  name;
};
struct LevelAfter {
    std::int32_t id = 0;
    std::string  name;
    std::int32_t level = 0;
};

} // namespace sch_test::schema_roundtrip

template <>
struct schemata::Entity<sch_test::schema_roundtrip::LevelBefore> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::LevelBefore>& e) {
        e.table("nn_levels");
        SCH_KEY(e, id);
        SCH_PROP(e, name).max_length(20);
    }
};
template <>
struct schemata::Entity<sch_test::schema_roundtrip::LevelAfter> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::LevelAfter>& e) {
        e.table("nn_levels");
        SCH_KEY(e, id);
        SCH_PROP(e, name).max_length(20);
        SCH_PROP(e, level);
    }
};

namespace sch_test::schema_roundtrip {

/// A NOT NULL column with no default has nothing to give rows already there.
/// On an empty table it simply goes in -- SQLite, which refuses the ADD
/// COLUMN outright, by a rebuild.
inline void a_not_null_column_goes_into_an_empty_table(const OpenFn& open) {
    auto db = open();
    Model before;
    before.add<LevelBefore>();
    (void)schemata::ensure_schema(*db, before);

    Model after;
    after.add<LevelAfter>();
    const auto result = schemata::ensure_schema(*db, after);
    CHECK(result.applied > 0);
    CHECK(schemata::verify_schema(*db, after).empty());
    db->execute("INSERT INTO nn_levels (id, name, level) VALUES (1, 'a', 3)");
}

/// With rows it is refused before anything runs, naming the column and the
/// ways through -- where the engine used to fail partway, or fill in zeros.
inline void a_not_null_column_is_refused_on_a_table_with_rows(const OpenFn& open) {
    auto db = open();
    Model before;
    before.add<LevelBefore>();
    (void)schemata::ensure_schema(*db, before);
    db->execute("INSERT INTO nn_levels (id, name) VALUES (1, 'a')");

    Model after;
    after.add<LevelAfter>();
    std::string message;
    try {
        (void)schemata::ensure_schema(*db, after);
    } catch (const schemata::schema_error& e) {
        message = e.what();
    }
    CHECK(message.find("nn_levels.level") != std::string::npos);
    CHECK(message.find("before_schema") != std::string::npos);
    CHECK(schemata::read_schema(*db).find("nn_levels")->find_column("level") == nullptr);

    // The MySQL family's own answer, asked for by name.
    schemata::DiffOptions anyway;
    anyway.allow_destructive = true;
    if (db->dialect() == schemata::Dialect::sqlite) {
        CHECK_THROWS_AS((void)schemata::ensure_schema(*db, after, anyway),
                        schemata::schema_error);
    } else {
        (void)schemata::ensure_schema(*db, after, anyway);
        auto stmt = db->prepare("SELECT level FROM nn_levels WHERE id = 1");
        CHECK(stmt->step());
        CHECK_EQ(stmt->get_int64(0), std::int64_t{0});
    }
}

struct RetiredBefore {
    std::int32_t id    = 0;
    std::int32_t level = 0;
};
struct RetiredSilent {
    std::int32_t id    = 0;
    std::int32_t level = 0;
};
struct RetiredAfter {
    std::int32_t id    = 0;
    std::int32_t level = 0;
};

} // namespace sch_test::schema_roundtrip

template <>
struct schemata::Entity<sch_test::schema_roundtrip::RetiredBefore> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::RetiredBefore>& e) {
        e.table("rk_items");
        SCH_KEY(e, id);
        SCH_PROP(e, level).check("level >= 1");
    }
};
template <>
struct schemata::Entity<sch_test::schema_roundtrip::RetiredSilent> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::RetiredSilent>& e) {
        e.table("rk_items");
        SCH_KEY(e, id);
        SCH_PROP(e, level);
    }
};
template <>
struct schemata::Entity<sch_test::schema_roundtrip::RetiredAfter> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::RetiredAfter>& e) {
        e.table("rk_items");
        SCH_KEY(e, id);
        SCH_PROP(e, level);
        e.retire_check("level>=1");
    }
};

namespace sch_test::schema_roundtrip {

/// A CHECK the model stops declaring is kept -- it may be the database's own
/// rule -- until the model retires it, and then it goes with every row kept.
inline void a_retired_check_is_dropped_and_the_rows_kept(const OpenFn& open) {
    auto db = open();
    Model before;
    before.add<RetiredBefore>();
    (void)schemata::ensure_schema(*db, before);
    db->execute("INSERT INTO rk_items (id, level) VALUES (1, 5)");
    CHECK_THROWS_AS(db->execute("INSERT INTO rk_items (id, level) VALUES (2, 0)"),
                    schemata::constraint_violation);

    // Left out, it is left alone.
    Model silent;
    silent.add<RetiredSilent>();
    CHECK(schemata::verify_schema(*db, silent).empty());

    // Retired, it is reported before it goes, and not as destructive.
    Model after;
    after.add<RetiredAfter>();
    CHECK(after.fingerprint(db->dialect()) != silent.fingerprint(db->dialect()));
    const auto drift = schemata::verify_schema(*db, after);
    CHECK(!drift.empty());
    CHECK(!drift.has_destructive());
    CHECK(drift.report().find("retired CHECK") != std::string::npos);

    const auto result = schemata::ensure_schema(*db, after);
    CHECK(result.applied > 0);
    db->execute("INSERT INTO rk_items (id, level) VALUES (2, 0)");
    auto stmt = db->prepare("SELECT level FROM rk_items WHERE id = 1");
    CHECK(stmt->step());
    CHECK_EQ(stmt->get_int64(0), std::int64_t{5});
    CHECK(schemata::read_schema(*db).find("rk_items")->checks.empty());
    CHECK(schemata::verify_schema(*db, after).empty());
    CHECK(schemata::ensure_schema(*db, after).skipped_by_fingerprint);
}

struct RangeBefore {
    std::int32_t id    = 0;
    std::int32_t level = 0;
};
struct RangeAfter {
    std::int32_t id    = 0;
    std::int32_t level = 0;
};

} // namespace sch_test::schema_roundtrip

template <>
struct schemata::Entity<sch_test::schema_roundtrip::RangeBefore> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::RangeBefore>& e) {
        e.table("rk_range");
        SCH_KEY(e, id);
        SCH_PROP(e, level);
        e.check("ck_range", "level >= 1 AND level <= 99");
    }
};
template <>
struct schemata::Entity<sch_test::schema_roundtrip::RangeAfter> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::RangeAfter>& e) {
        e.table("rk_range");
        SCH_KEY(e, id);
        SCH_PROP(e, level).check("level >= 1");
        e.retire_check("ck_range");
    }
};

namespace sch_test::schema_roundtrip {

/// Retiring a compound CHECK drops the rule only it held and keeps the one
/// the model still declares -- a table constraint on MariaDB, by name.
inline void a_retired_compound_check_keeps_the_declared_rule(const OpenFn& open) {
    auto db = open();
    Model before;
    before.add<RangeBefore>();
    (void)schemata::ensure_schema(*db, before);
    db->execute("INSERT INTO rk_range (id, level) VALUES (1, 50)");

    Model after;
    after.add<RangeAfter>();
    (void)schemata::ensure_schema(*db, after);
    db->execute("INSERT INTO rk_range (id, level) VALUES (2, 500)");
    CHECK_THROWS_AS(db->execute("INSERT INTO rk_range (id, level) VALUES (3, 0)"),
                    schemata::constraint_violation);
    {
        auto count = db->prepare("SELECT COUNT(*) FROM rk_range");
        CHECK(count->step());
        CHECK_EQ(count->get_int64(0), std::int64_t{2});
    }
    const auto drift = schemata::verify_schema(*db, after);
    if (!drift.empty()) {
        ::sch_test::fail(__FILE__, __LINE__, "drift after retiring: " + drift.report());
    }
}

struct RtLabel {
    std::int32_t id = 0;
    std::string  name;
};
struct RtNoteKeyed {
    std::int32_t id       = 0;
    std::int32_t label_id = 0;
};
struct RtNote {
    std::int32_t id       = 0;
    std::int32_t label_id = 0;
};

} // namespace sch_test::schema_roundtrip

template <>
struct schemata::Entity<sch_test::schema_roundtrip::RtLabel> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::RtLabel>& e) {
        e.table("rt_labels");
        SCH_KEY(e, id);
        SCH_PROP(e, name).max_length(40);
    }
};
template <>
struct schemata::Entity<sch_test::schema_roundtrip::RtNoteKeyed> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::RtNoteKeyed>& e) {
        e.table("rt_notes");
        SCH_KEY(e, id);
        SCH_PROP(e, label_id).indexed();
        e.belongs_to<sch_test::schema_roundtrip::RtLabel>(
            &sch_test::schema_roundtrip::RtNoteKeyed::label_id);
    }
};
template <>
struct schemata::Entity<sch_test::schema_roundtrip::RtNote> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::RtNote>& e) {
        e.table("rt_notes");
        SCH_KEY(e, id);
        SCH_PROP(e, label_id).indexed();
    }
};

namespace sch_test::schema_roundtrip {

/// A table the model retires is reported while it is there, dropped only
/// under allow_destructive, and never proposed once gone; a model that never
/// had it is untouched. A key a kept table holds onto it comes off first, and
/// one a table outside the model holds refuses the run before it starts.
inline void a_retired_table_is_dropped_where_it_is_there(const OpenFn& open) {
    auto db = open();

    // The model before: the table and a key onto it from a table it keeps.
    Model before;
    before.add<User>().add<Post>().add<RtLabel>().add<RtNoteKeyed>();
    (void)schemata::ensure_schema(*db, before);
    db->execute("INSERT INTO rt_labels (id, name) VALUES (1, 'old'), (2, 'older')");
    db->execute("INSERT INTO rt_notes (id, label_id) VALUES (10, 1), (11, 2)");

    Model after;
    after.add<User>().add<Post>().add<RtNote>();
    const auto kept_fingerprint = after.fingerprint(db->dialect());
    after.retire_table("rt_labels");
    CHECK(after.fingerprint(db->dialect()) != kept_fingerprint);
    CHECK(after.validate(db->dialect()).empty());

    // Reported while it is there, as destructive.
    const auto drift = schemata::verify_schema(*db, after);
    CHECK(drift.has_destructive());
    CHECK(drift.report().find("drop table 'rt_labels' (retired by the model)") !=
          std::string::npos);

    // A key from a table the model does not declare, which the run leaves
    // standing, refuses it before anything changes.
    db->execute("CREATE TABLE rt_outside (id INTEGER NOT NULL PRIMARY KEY, label_id INTEGER, "
                "CONSTRAINT fk_rt_outside FOREIGN KEY (label_id) REFERENCES rt_labels (id))");
    db->execute("INSERT INTO rt_outside (id, label_id) VALUES (1, 1)");
    schemata::DiffOptions destroy;
    destroy.allow_destructive = true;
    std::string outside;
    try {
        (void)schemata::ensure_schema(*db, after, destroy);
    } catch (const schemata::schema_error& e) {
        outside = e.what();
    }
    CHECK(outside.find("on 'rt_outside', onto 'rt_labels'") != std::string::npos);
    // SQLite reads no key's name back: the key is named by its columns, not
    // by the name its snapshot makes up.
    CHECK(outside.find(db->dialect() == schemata::Dialect::sqlite
                           ? "the foreign key (label_id) on 'rt_outside'"
                           : "foreign key 'fk_rt_outside' on 'rt_outside'") !=
          std::string::npos);
    CHECK(outside.find("FK_rt_outside") == std::string::npos);
    CHECK(schemata::read_schema(*db).find("rt_labels") != nullptr);
    db->execute("DROP TABLE rt_outside");

    // Refused without allow_destructive, and left where it is.
    CHECK_THROWS_AS(schemata::ensure_schema(*db, after), schemata::schema_error);
    CHECK(schemata::read_schema(*db).find("rt_labels") != nullptr);

    // Dropped under it, after the key onto it, and the kept rows kept.
    const auto dropped = schemata::ensure_schema(*db, after, destroy);
    std::size_t drops = 0;
    bool        key_first = false;
    for (const auto& op : dropped.diff.operations) {
        if (op.kind == schemata::OperationKind::drop_table) {
            ++drops;
            CHECK_EQ(op.table, std::string("rt_labels"));
            CHECK(op.severity == schemata::Severity::destructive);
        } else if (drops == 0 && op.table == "rt_notes") {
            key_first = true;  // the key's drop, or SQLite's rebuild without it
        }
    }
    CHECK_EQ(drops, std::size_t{1});
    CHECK(key_first);
    const auto gone = schemata::read_schema(*db);
    CHECK(gone.find("rt_labels") == nullptr);
    CHECK(gone.find("rt_notes")->foreign_keys.empty());
    auto count = db->prepare("SELECT COUNT(*) FROM rt_notes");
    CHECK(count->step());
    CHECK_EQ(count->get_int64(0), std::int64_t{2});
    count.reset();

    // Gone, it is never proposed again.
    CHECK(schemata::verify_schema(*db, after).empty());
    CHECK(schemata::ensure_schema(*db, after).skipped_by_fingerprint);
    schemata::DiffOptions read;
    read.ignore_fingerprint = true;
    CHECK(schemata::ensure_schema(*db, after, read).diff.empty());

    // A model that never had it: the retirement is read once, and proposes
    // nothing.
    auto  other = open();
    Model plain = two_table_model();
    (void)schemata::ensure_schema(*other, plain);
    CHECK(schemata::ensure_schema(*other, plain).skipped_by_fingerprint);
    plain.retire_table("rt_labels");
    const auto once = schemata::ensure_schema(*other, plain);
    CHECK(!once.skipped_by_fingerprint);
    CHECK(once.diff.empty());
    CHECK(schemata::ensure_schema(*other, plain).skipped_by_fingerprint);

    // Made again behind its back, and nothing holding a key onto it: the drop
    // is the whole of the run.
    other->execute("CREATE TABLE rt_labels (id INTEGER NOT NULL PRIMARY KEY)");
    schemata::DiffOptions heal;
    heal.allow_destructive  = true;
    heal.ignore_fingerprint = true;
    const auto alone = schemata::ensure_schema(*other, plain, heal);
    CHECK_EQ(alone.diff.operations.size(), std::size_t{1});
    CHECK(alone.diff.operations.front().kind == schemata::OperationKind::drop_table);
    CHECK(schemata::read_schema(*other).find("rt_labels") == nullptr);
}

} // namespace sch_test::schema_roundtrip

// ---------------------------------------------------------------------------
// SCH-0039: a new foreign key into a table the same run creates waits for the
// seed. `ms_items` has rows; `ms_masteries` is new, and empty until an
// after_schema migration fills it.

namespace sch_test::schema_roundtrip {

struct MasteryItemBefore {
    std::int32_t id = 0;
    std::string  name;
};

/// The same table with the key column, and no key: what a baseline built
/// before the new table existed.
struct MasteryItemColumnOnly {
    std::int32_t id         = 0;
    std::string  name;
    std::int32_t mastery_id = 0;
};

struct Mastery {
    std::int32_t id = 0;
    std::string  name;
};

struct MasteryItem {
    std::int32_t id         = 0;
    std::string  name;
    std::int32_t mastery_id = 0;
};

} // namespace sch_test::schema_roundtrip

template <>
struct schemata::Entity<sch_test::schema_roundtrip::MasteryItemBefore> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::MasteryItemBefore>& e) {
        e.table("ms_items");
        SCH_KEY(e, id);
        SCH_PROP(e, name).max_length(20);
    }
};

template <>
struct schemata::Entity<sch_test::schema_roundtrip::MasteryItemColumnOnly> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::MasteryItemColumnOnly>& e) {
        e.table("ms_items");
        SCH_KEY(e, id);
        SCH_PROP(e, name).max_length(20);
        SCH_PROP(e, mastery_id).default_sql("0");
    }
};

template <>
struct schemata::Entity<sch_test::schema_roundtrip::Mastery> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::Mastery>& e) {
        e.table("ms_masteries");
        SCH_KEY(e, id);
        SCH_PROP(e, name).max_length(20);
    }
};

template <>
struct schemata::Entity<sch_test::schema_roundtrip::MasteryItem> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::MasteryItem>& e) {
        using sch_test::schema_roundtrip::MasteryItem;
        e.table("ms_items");
        SCH_KEY(e, id);
        SCH_PROP(e, name).max_length(20);
        SCH_PROP(e, mastery_id).default_sql("0");
        e.belongs_to<sch_test::schema_roundtrip::Mastery>(&MasteryItem::mastery_id);
    }
};

namespace sch_test::schema_roundtrip {

inline Model mastery_model() {
    Model m;
    m.add<Mastery>().add<MasteryItem>();
    return m;
}

/// The seed, as the phased startup runs it: an after_schema migration.
inline void seed_masteries(schemata::driver::Connection& db, std::string_view values) {
    schemata::Migration seed;
    seed.id    = "0002_seed_masteries";
    seed.phase = schemata::MigrationPhase::after_schema;
    seed.statements.push_back(
        std::string("INSERT INTO ms_masteries (id, name) VALUES ") + std::string(values));
    schemata::MigrateOptions options;
    options.phase = schemata::MigrationPhase::after_schema;
    schemata::migrate(db, {seed}, options);
}

[[nodiscard]] inline std::size_t item_keys(schemata::driver::Connection& db) {
    const auto  snapshot = schemata::read_schema(db);
    const auto* items    = snapshot.find("ms_items");
    return items == nullptr ? std::size_t{99} : items->foreign_keys.size();
}

/// The first run: everything but the key, which it defers, and no fingerprint.
inline void defers_the_key(schemata::driver::Connection& db, const Model& model) {
    const auto first = schemata::ensure_schema(db, model);
    CHECK_EQ(first.deferred_foreign_keys.size(), std::size_t{1});
    if (!first.deferred_foreign_keys.empty()) {
        CHECK_EQ(first.deferred_foreign_keys.front().table, std::string("ms_items"));
        CHECK_EQ(first.deferred_foreign_keys.front().referenced_table,
                 std::string("ms_masteries"));
    }
    CHECK(!first.diff.notices.empty());
    CHECK(schemata::read_schema(db).find("ms_masteries") != nullptr);
    CHECK_EQ(item_keys(db), std::size_t{0});
    CHECK(schemata::recorded_fingerprint(db) != model.fingerprint(db.dialect()));
    // Not in line yet, and saying so.
    CHECK(!schemata::verify_schema(db, model).empty());
}

inline void a_new_key_into_a_table_this_run_creates_waits_for_the_seed(const OpenFn& open) {
    // HB-0489, an existing database: items gains mastery_id DEFAULT 0 and a
    // key into masteries, which the same run creates. Put to the rows at once
    // every item was an orphan, and the run was refused.
    auto db = open();
    Model before;
    before.add<MasteryItemBefore>();
    schemata::ensure_schema(*db, before);
    db->execute("INSERT INTO ms_items (id, name) VALUES (1, 'sword'), (2, 'shield')");

    const auto model = mastery_model();
    defers_the_key(*db, model);

    seed_masteries(*db, "(0, 'none')");
    const auto second = schemata::ensure_schema(*db, model);
    CHECK(second.deferred_foreign_keys.empty());
    CHECK_EQ(item_keys(*db), std::size_t{1});
    CHECK(schemata::verify_schema(*db, model).empty());
    CHECK_EQ(schemata::recorded_fingerprint(*db), model.fingerprint(db->dialect()));
    CHECK(schemata::ensure_schema(*db, model).skipped_by_fingerprint);
    CHECK_EQ(count_rows(*db, "SELECT COUNT(*) FROM ms_items"), std::int64_t{2});
}

inline void a_baseline_filled_before_the_new_table_waits_for_the_seed(const OpenFn& open) {
    // HB-0489, a new database: a baseline builds and fills items, key column
    // and all, before masteries exists.
    auto  db = open();
    Model baseline;
    baseline.add<MasteryItemColumnOnly>();
    schemata::ensure_schema(*db, baseline);
    db->execute(
        "INSERT INTO ms_items (id, name, mastery_id) VALUES (1, 'sword', 1), (2, 'shield', 2)");

    const auto model = mastery_model();
    defers_the_key(*db, model);

    seed_masteries(*db, "(1, 'blade'), (2, 'guard')");
    CHECK_NOTHROW(schemata::ensure_schema(*db, model));
    CHECK_EQ(item_keys(*db), std::size_t{1});
    CHECK(schemata::verify_schema(*db, model).empty());
    CHECK_EQ(schemata::recorded_fingerprint(*db), model.fingerprint(db->dialect()));
}

inline void a_key_still_orphaned_after_the_seed_is_refused(const OpenFn& open) {
    auto  db = open();
    Model before;
    before.add<MasteryItemBefore>();
    schemata::ensure_schema(*db, before);
    db->execute("INSERT INTO ms_items (id, name) VALUES (1, 'sword')");

    const auto model = mastery_model();
    defers_the_key(*db, model);

    // A seed that leaves every item's 0 referencing nothing.
    seed_masteries(*db, "(1, 'blade')");
    try {
        (void)schemata::ensure_schema(*db, model);
        ::sch_test::fail(__FILE__, __LINE__, "expected the orphaned key to be refused");
    } catch (const schemata::schema_error& e) {
        CHECK(std::string(e.what()).find("reference no row of 'ms_masteries'") !=
              std::string::npos);
    }
    CHECK_EQ(item_keys(*db), std::size_t{0});

    // Told to go ahead anyway, the engine refuses the rows, and the key is
    // still not there -- nothing is half done.
    schemata::DiffOptions destructive;
    destructive.allow_destructive = true;
    CHECK_THROWS_AS(schemata::ensure_schema(*db, model, destructive), std::exception);
    CHECK_EQ(item_keys(*db), std::size_t{0});
    CHECK(schemata::recorded_fingerprint(*db) != model.fingerprint(db->dialect()));
}

} // namespace sch_test::schema_roundtrip

// SCH-0039 review: the edges.

namespace sch_test::schema_roundtrip {

struct Rank {
    std::int32_t id = 0;
    std::string  name;
};

/// Two new keys at once, into two tables the run creates.
struct MasteryItemTwo {
    std::int32_t id         = 0;
    std::string  name;
    std::int32_t mastery_id = 0;
    std::int32_t rank_id    = 0;
};

/// The key column nullable, without and then with its key.
struct NullableItemBase {
    std::int32_t                id = 0;
    std::string                 name;
    std::optional<std::int32_t> mastery_id;
};

struct NullableItem {
    std::int32_t                id = 0;
    std::string                 name;
    std::optional<std::int32_t> mastery_id;
};

/// A composite key: `slot_id` is already there, `slot_kind` arrives.
struct Slot {
    std::int32_t id   = 0;
    std::int32_t kind = 0;
};

struct SlotItemBase {
    std::int32_t                id = 0;
    std::optional<std::int32_t> slot_id;
};

struct SlotItem {
    std::int32_t                id = 0;
    std::optional<std::int32_t> slot_id;
    std::int32_t                slot_kind = 0;
};

} // namespace sch_test::schema_roundtrip

template <>
struct schemata::Entity<sch_test::schema_roundtrip::Rank> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::Rank>& e) {
        e.table("ms_ranks");
        SCH_KEY(e, id);
        SCH_PROP(e, name).max_length(20);
    }
};

template <>
struct schemata::Entity<sch_test::schema_roundtrip::MasteryItemTwo> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::MasteryItemTwo>& e) {
        using sch_test::schema_roundtrip::MasteryItemTwo;
        e.table("ms_items");
        SCH_KEY(e, id);
        SCH_PROP(e, name).max_length(20);
        SCH_PROP(e, mastery_id).default_sql("0");
        SCH_PROP(e, rank_id).default_sql("0");
        e.belongs_to<sch_test::schema_roundtrip::Mastery>(&MasteryItemTwo::mastery_id);
        e.belongs_to<sch_test::schema_roundtrip::Rank>(&MasteryItemTwo::rank_id);
    }
};

template <>
struct schemata::Entity<sch_test::schema_roundtrip::NullableItemBase> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::NullableItemBase>& e) {
        e.table("ms_items");
        SCH_KEY(e, id);
        SCH_PROP(e, name).max_length(20);
        SCH_PROP(e, mastery_id);
    }
};

template <>
struct schemata::Entity<sch_test::schema_roundtrip::NullableItem> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::NullableItem>& e) {
        using sch_test::schema_roundtrip::NullableItem;
        e.table("ms_items");
        SCH_KEY(e, id);
        SCH_PROP(e, name).max_length(20);
        SCH_PROP(e, mastery_id);
        e.belongs_to<sch_test::schema_roundtrip::Mastery>(&NullableItem::mastery_id);
    }
};

template <>
struct schemata::Entity<sch_test::schema_roundtrip::Slot> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::Slot>& e) {
        e.table("ms_slots");
        SCH_KEY(e, id);
        SCH_PROP(e, kind);
        e.index({"id", "kind"}, true, "UX_ms_slots_id_kind");
    }
};

template <>
struct schemata::Entity<sch_test::schema_roundtrip::SlotItemBase> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::SlotItemBase>& e) {
        e.table("ms_slot_items");
        SCH_KEY(e, id);
        SCH_PROP(e, slot_id);
    }
};

template <>
struct schemata::Entity<sch_test::schema_roundtrip::SlotItem> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::SlotItem>& e) {
        e.table("ms_slot_items");
        SCH_KEY(e, id);
        SCH_PROP(e, slot_id);
        SCH_PROP(e, slot_kind).default_sql("0");
        e.references({"slot_id", "slot_kind"}, "", "ms_slots", {"id", "kind"});
    }
};

namespace sch_test::schema_roundtrip {

[[nodiscard]] inline std::size_t keys_on(schemata::driver::Connection& db, std::string_view t) {
    const auto  snapshot = schemata::read_schema(db);
    const auto* table    = snapshot.find(t);
    return table == nullptr ? std::size_t{99} : table->foreign_keys.size();
}

inline void a_deferring_run_forgets_the_fingerprint_it_had(const OpenFn& open) {
    // The model before stayed recorded: its binary, rolled back to, took the
    // fast path over a database that had moved on.
    auto  db = open();
    Model before;
    before.add<MasteryItemBefore>();
    schemata::ensure_schema(*db, before);
    CHECK_EQ(schemata::recorded_fingerprint(*db), before.fingerprint(db->dialect()));
    db->execute("INSERT INTO ms_items (id, name) VALUES (1, 'sword')");

    defers_the_key(*db, mastery_model());
    CHECK(schemata::recorded_fingerprint(*db).empty());

    bool skipped = false;
    try {
        skipped = schemata::ensure_schema(*db, before).skipped_by_fingerprint;
    } catch (const schemata::schema_error&) {
        // Refusing what the newer run left is fine; skipping is not.
    }
    CHECK(!skipped);
}

inline void migrate_and_ensure_runs_the_post_seed_pass(const OpenFn& open) {
    auto  db = open();
    Model before;
    before.add<MasteryItemBefore>();
    schemata::ensure_schema(*db, before);
    db->execute("INSERT INTO ms_items (id, name) VALUES (1, 'sword'), (2, 'shield')");

    schemata::Migration seed;
    seed.id    = "0002_seed_masteries";
    seed.phase = schemata::MigrationPhase::after_schema;
    seed.statements.push_back("INSERT INTO ms_masteries (id, name) VALUES (0, 'none')");
    const std::vector<schemata::Migration> all{seed};

    const auto model = mastery_model();
    const auto first = schemata::migrate_and_ensure(*db, all, model);
    CHECK_EQ(first.schema.deferred_foreign_keys.size(), std::size_t{1});
    CHECK_EQ(first.after.applied.size(), std::size_t{1});
    CHECK(first.post_seed.has_value());
    if (first.post_seed) {
        CHECK(first.post_seed->deferred_foreign_keys.empty());
    }
    CHECK_EQ(item_keys(*db), std::size_t{1});
    CHECK(schemata::verify_schema(*db, model).empty());
    CHECK_EQ(schemata::recorded_fingerprint(*db), model.fingerprint(db->dialect()));

    // The next start: nothing to defer, so no second pass.
    const auto again = schemata::migrate_and_ensure(*db, all, model);
    CHECK(again.schema.skipped_by_fingerprint);
    CHECK(!again.post_seed.has_value());

    schemata::MigrateOptions dry;
    dry.dry_run = true;
    CHECK_THROWS_AS(schemata::migrate_and_ensure(*db, all, model, dry), schemata::schema_error);
}

inline void a_key_into_a_table_already_there_is_not_deferred(const OpenFn& open) {
    // Only a table this run creates waits for a seed. One already there, and
    // empty, is the rows' problem, refused as ever.
    auto  db = open();
    Model before;
    before.add<Mastery>().add<MasteryItemBefore>();
    schemata::ensure_schema(*db, before);
    db->execute("INSERT INTO ms_items (id, name) VALUES (1, 'sword')");

    // Refused as before: the rows already there take the new column's 0.
    CHECK_THROWS_AS(schemata::ensure_schema(*db, mastery_model()), schemata::schema_error);
    CHECK_EQ(item_keys(*db), std::size_t{0});
}

inline void a_key_into_a_table_already_there_waits_for_the_backfill(const OpenFn& open) {
    // Under DiffOptions::hold_back_for_backfill a key into a table already
    // there, on a column this run adds, waits for an after_columns backfill
    // (SCH-0044) -- and without one is refused as ever.
    auto  db = open();
    Model before;
    before.add<Mastery>().add<MasteryItemBefore>();
    schemata::ensure_schema(*db, before);
    db->execute("INSERT INTO ms_items (id, name) VALUES (1, 'sword')");

    const auto            model = mastery_model();
    schemata::DiffOptions hold;
    hold.hold_back_for_backfill = true;
    const auto first            = schemata::ensure_schema(*db, model, hold);
    CHECK_EQ(first.deferred_foreign_keys.size(), std::size_t{1});
    if (!first.deferred_foreign_keys.empty()) {
        const auto& key = first.deferred_foreign_keys.front();
        CHECK(!key.waits_for_seed);
        CHECK(key.new_columns == std::vector<std::string>{"mastery_id"});
        CHECK_EQ(key.referenced_table, std::string("ms_masteries"));
    }
    CHECK(first.deferred_checks.empty());
    CHECK(!first.diff.notices.empty());
    CHECK_EQ(item_keys(*db), std::size_t{0});
    CHECK(schemata::recorded_fingerprint(*db) != model.fingerprint(db->dialect()));

    // No backfill: the rows' 0 still references nothing, and is refused.
    CHECK_THROWS_AS(schemata::ensure_schema(*db, model, hold), schemata::schema_error);
    CHECK_EQ(item_keys(*db), std::size_t{0});

    // The backfill an after_columns migration would run, then the key.
    db->execute("INSERT INTO ms_masteries (id, name) VALUES (3, 'blade')");
    db->execute("UPDATE ms_items SET mastery_id = 3");
    const auto second = schemata::ensure_schema(*db, model);
    CHECK(second.deferred_foreign_keys.empty());
    CHECK_EQ(item_keys(*db), std::size_t{1});
    CHECK_EQ(schemata::recorded_fingerprint(*db), model.fingerprint(db->dialect()));
}

inline void a_key_on_an_empty_table_goes_in_on_the_first_run(const OpenFn& open) {
    {
        auto  db = open();
        Model before;
        before.add<MasteryItemBefore>();
        schemata::ensure_schema(*db, before);
        const auto model = mastery_model();
        const auto run   = schemata::ensure_schema(*db, model);
        CHECK(run.deferred_foreign_keys.empty());
        CHECK_EQ(item_keys(*db), std::size_t{1});
        CHECK_EQ(schemata::recorded_fingerprint(*db), model.fingerprint(db->dialect()));
    }
}

inline void a_key_every_row_holds_null_in_goes_in_on_the_first_run(const OpenFn& open) {
    {
        auto  db = open();
        Model before;
        before.add<NullableItemBase>();
        schemata::ensure_schema(*db, before);
        db->execute("INSERT INTO ms_items (id, name) VALUES (1, 'sword'), (2, 'shield')");
        Model model;
        model.add<Mastery>().add<NullableItem>();
        const auto run = schemata::ensure_schema(*db, model);
        CHECK(run.deferred_foreign_keys.empty());
        CHECK_EQ(item_keys(*db), std::size_t{1});
        CHECK_EQ(schemata::recorded_fingerprint(*db), model.fingerprint(db->dialect()));
    }
}

inline void two_keys_into_new_tables_wait_together(const OpenFn& open) {
    // On SQLite both are reasons of one rebuild.
    auto  db = open();
    Model before;
    before.add<MasteryItemBefore>();
    schemata::ensure_schema(*db, before);
    db->execute("INSERT INTO ms_items (id, name) VALUES (1, 'sword')");

    Model model;
    model.add<Mastery>().add<Rank>().add<MasteryItemTwo>();
    const auto first = schemata::ensure_schema(*db, model);
    CHECK_EQ(first.deferred_foreign_keys.size(), std::size_t{2});
    CHECK_EQ(item_keys(*db), std::size_t{0});
    CHECK(schemata::read_schema(*db).find("ms_ranks") != nullptr);
    CHECK(schemata::recorded_fingerprint(*db).empty());

    db->execute("INSERT INTO ms_masteries (id, name) VALUES (0, 'none')");
    db->execute("INSERT INTO ms_ranks (id, name) VALUES (0, 'none')");
    const auto second = schemata::ensure_schema(*db, model);
    CHECK(second.deferred_foreign_keys.empty());
    CHECK_EQ(item_keys(*db), std::size_t{2});
    CHECK(schemata::verify_schema(*db, model).empty());
}

inline void a_composite_key_half_arriving_waits_for_the_seed(const OpenFn& open) {
    // slot_id is there, slot_kind arrives at 0. A row NULL in slot_id breaks
    // nothing; the row holding one does, until the seed.
    auto  db = open();
    Model before;
    before.add<SlotItemBase>();
    schemata::ensure_schema(*db, before);
    db->execute("INSERT INTO ms_slot_items (id, slot_id) VALUES (1, 5), (2, NULL)");

    Model model;
    model.add<Slot>().add<SlotItem>();
    const auto first = schemata::ensure_schema(*db, model);
    CHECK_EQ(first.deferred_foreign_keys.size(), std::size_t{1});
    CHECK_EQ(keys_on(*db, "ms_slot_items"), std::size_t{0});

    db->execute("INSERT INTO ms_slots (id, kind) VALUES (5, 0)");
    CHECK_NOTHROW(schemata::ensure_schema(*db, model));
    CHECK_EQ(keys_on(*db, "ms_slot_items"), std::size_t{1});
    CHECK(schemata::verify_schema(*db, model).empty());
}

// ---------------------------------------------------------------------------
// Column renames the model declares (SCH-0041)

struct RnParent {
    std::int32_t id = 0;
    std::string  name;
};
struct RnBefore {
    std::int32_t id         = 0;
    std::int32_t parent_id  = 0;
    std::int32_t sell_price = 0;
    std::string  label;
};
struct RnAfter {
    std::int32_t id       = 0;
    std::int32_t owner_id = 0;
    std::int32_t value    = 0;
    std::string  label;
};
struct RnWide {
    std::int32_t id       = 0;
    std::int32_t owner_id = 0;
    std::int64_t value    = 0;
    std::string  label;
};
struct RnBoth {
    std::int32_t id         = 0;
    std::int32_t parent_id  = 0;
    std::int32_t sell_price = 0;
    std::int32_t value      = 0;
    std::string  label;
};
struct RnBad {
    std::int32_t id    = 0;
    std::int32_t value = 0;
    std::int32_t label = 0;
};

} // namespace sch_test::schema_roundtrip

template <>
struct schemata::Entity<sch_test::schema_roundtrip::RnParent> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::RnParent>& e) {
        e.table("rn_parents");
        SCH_KEY(e, id);
        SCH_PROP(e, name).max_length(40);
    }
};
template <>
struct schemata::Entity<sch_test::schema_roundtrip::RnBefore> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::RnBefore>& e) {
        using T = sch_test::schema_roundtrip::RnBefore;
        e.table("rn_items");
        SCH_KEY(e, id);
        SCH_PROP(e, parent_id);
        SCH_PROP(e, sell_price).check("sell_price >= 0").indexed();
        SCH_PROP(e, label).max_length(40);
        e.check("ck_rn_items_cap", "sell_price <= 1000");
        e.belongs_to<sch_test::schema_roundtrip::RnParent>(&T::parent_id);
    }
};
template <>
struct schemata::Entity<sch_test::schema_roundtrip::RnAfter> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::RnAfter>& e) {
        using T = sch_test::schema_roundtrip::RnAfter;
        e.table("rn_items");
        SCH_KEY(e, id);
        SCH_PROP(e, owner_id).renamed_from("parent_id");
        SCH_PROP(e, value).renamed_from("sell_price").check("value >= 0").indexed();
        SCH_PROP(e, label).max_length(40);
        e.check("ck_rn_items_cap", "value <= 1000");
        e.belongs_to<sch_test::schema_roundtrip::RnParent>(&T::owner_id);
    }
};
template <>
struct schemata::Entity<sch_test::schema_roundtrip::RnWide> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::RnWide>& e) {
        using T = sch_test::schema_roundtrip::RnWide;
        e.table("rn_items");
        SCH_KEY(e, id);
        SCH_PROP(e, owner_id).renamed_from("parent_id");
        SCH_PROP(e, value).renamed_from("SELL_PRICE").check("value >= 0").indexed();
        SCH_PROP(e, label).max_length(40);
        e.check("ck_rn_items_cap", "value <= 1000");
        e.belongs_to<sch_test::schema_roundtrip::RnParent>(&T::owner_id);
    }
};
template <>
struct schemata::Entity<sch_test::schema_roundtrip::RnBoth> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::RnBoth>& e) {
        using T = sch_test::schema_roundtrip::RnBoth;
        e.table("rn_items");
        SCH_KEY(e, id);
        SCH_PROP(e, parent_id);
        SCH_PROP(e, sell_price);
        SCH_PROP(e, value);
        SCH_PROP(e, label).max_length(40);
        e.belongs_to<sch_test::schema_roundtrip::RnParent>(&T::parent_id);
    }
};
template <>
struct schemata::Entity<sch_test::schema_roundtrip::RnBad> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::RnBad>& e) {
        e.table("rn_bad");
        SCH_KEY(e, id);
        SCH_PROP(e, value).renamed_from("label");
        SCH_PROP(e, label);
    }
};

namespace sch_test::schema_roundtrip {

inline std::string rn_lower(std::string text) {
    for (auto& c : text) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return text;
}

inline std::int64_t rn_value_of(schemata::driver::Connection& db, std::string_view column,
                                int id) {
    auto stmt = db.prepare(std::string("SELECT ") + std::string(column) +
                           " FROM rn_items WHERE id = " + std::to_string(id));
    CHECK(stmt->step());
    return stmt->get_int64(0);
}

inline void rn_seed(schemata::driver::Connection& db) {
    db.execute("INSERT INTO rn_parents (id, name) VALUES (1, 'one'), (2, 'two')");
    db.execute(
        "INSERT INTO rn_items (id, parent_id, sell_price, label) VALUES (1, 1, 7, 'a'), "
        "(2, 2, 900, 'b')");
}

/// A column the model renamed is renamed in place: the rows keep their values,
/// nothing is destructive or rebuilt, and the CHECKs, the index and the
/// foreign key naming it follow it, so the next diff proposes nothing.
inline void a_renamed_column_keeps_its_rows(const OpenFn& open) {
    auto  db = open();
    Model before;
    before.add<RnParent>().add<RnBefore>();
    (void)schemata::ensure_schema(*db, before);
    rn_seed(*db);

    Model after;
    after.add<RnParent>().add<RnAfter>();
    const auto drift = schemata::verify_schema(*db, after);
    CHECK(!drift.has_destructive());
    std::size_t renames = 0;
    for (const auto& op : drift.operations) {
        CHECK(op.kind != schemata::OperationKind::rebuild_table);
        CHECK(op.kind != schemata::OperationKind::drop_column);
        CHECK(op.kind != schemata::OperationKind::add_column);
        if (op.kind == schemata::OperationKind::rename_column) {
            ++renames;
            CHECK(op.severity == schemata::Severity::additive);
        }
    }
    CHECK_EQ(renames, std::size_t{2});
    CHECK(drift.report().find("rename column 'sell_price' on 'rn_items' to 'value'") !=
          std::string::npos);

    const auto result = schemata::ensure_schema(*db, after);
    CHECK(result.applied > 0);
    CHECK_EQ(rn_value_of(*db, "value", 1), std::int64_t{7});
    CHECK_EQ(rn_value_of(*db, "value", 2), std::int64_t{900});
    CHECK_EQ(rn_value_of(*db, "owner_id", 2), std::int64_t{2});

    const auto snapshot = schemata::read_schema(*db);
    const auto* items   = snapshot.find("rn_items");
    CHECK(items != nullptr);
    CHECK(items->find_column("sell_price") == nullptr);
    CHECK(items->find_column("parent_id") == nullptr);
    CHECK(items->find_index("IX_rn_items_value") != nullptr);
    CHECK(items->find_index("IX_rn_items_sell_price") == nullptr);
    CHECK_EQ(items->foreign_keys.size(), std::size_t{1});
    CHECK_EQ(items->foreign_keys[0].columns.size(), std::size_t{1});
    CHECK(rn_lower(items->foreign_keys[0].columns[0]) == "owner_id");
    if (db->dialect() != schemata::Dialect::sqlite) {
        bool named = false;
        for (const auto& check : items->checks) {
            named = named || rn_lower(check.name) == rn_lower(schemata::column_check_name("rn_items", "value"));
        }
        CHECK(named);
    }

    // The rules still hold, under the new name.
    CHECK_THROWS_AS(db->execute("INSERT INTO rn_items (id, owner_id, value, label) VALUES "
                                "(3, 1, -1, 'c')"),
                    schemata::constraint_violation);
    CHECK_THROWS_AS(db->execute("INSERT INTO rn_items (id, owner_id, value, label) VALUES "
                                "(3, 1, 5000, 'c')"),
                    schemata::constraint_violation);
    CHECK_THROWS_AS(db->execute("INSERT INTO rn_items (id, owner_id, value, label) VALUES "
                                "(3, 99, 5, 'c')"),
                    schemata::constraint_violation);
    db->execute("INSERT INTO rn_items (id, owner_id, value, label) VALUES (3, 1, 5, 'c')");

    // No churn: no CHECK re-created, no index rebuilt, nothing at all.
    const auto again = schemata::verify_schema(*db, after);
    if (!again.empty()) {
        ::sch_test::fail(__FILE__, __LINE__, again.report());
    }
    CHECK(again.notices.empty());
    CHECK(schemata::ensure_schema(*db, after).skipped_by_fingerprint);
    schemata::DiffOptions full;
    full.ignore_fingerprint = true;
    CHECK_EQ(schemata::ensure_schema(*db, after, full).applied, std::size_t{0});
}

/// On a new database the column is simply created under its new name.
inline void a_new_database_takes_a_renamed_column_as_declared(const OpenFn& open) {
    auto  db = open();
    Model after;
    after.add<RnParent>().add<RnAfter>();
    (void)schemata::ensure_schema(*db, after);
    const auto snapshot = schemata::read_schema(*db);
    CHECK(snapshot.find("rn_items")->find_column("value") != nullptr);
    CHECK(snapshot.find("rn_items")->find_column("sell_price") == nullptr);
    CHECK(schemata::verify_schema(*db, after).empty());
}

/// Once renamed, the rename says nothing: run again with the fingerprint
/// ignored, there is nothing to do.
inline void a_rename_already_made_is_a_no_op(const OpenFn& open) {
    auto  db = open();
    Model before;
    before.add<RnParent>().add<RnBefore>();
    (void)schemata::ensure_schema(*db, before);
    rn_seed(*db);
    Model after;
    after.add<RnParent>().add<RnAfter>();
    (void)schemata::ensure_schema(*db, after);
    schemata::DiffOptions full;
    full.ignore_fingerprint = true;
    const auto rerun = schemata::ensure_schema(*db, after, full);
    CHECK_EQ(rerun.applied, std::size_t{0});
    CHECK(rerun.diff.empty());
    CHECK_EQ(rn_value_of(*db, "value", 1), std::int64_t{7});
}

/// A rename and a type change on the same column, in one run: renamed first,
/// then widened, the rows kept. And the old name matched without regard to
/// case.
inline void a_renamed_column_can_change_type_in_the_same_run(const OpenFn& open) {
    auto  db = open();
    Model before;
    before.add<RnParent>().add<RnBefore>();
    (void)schemata::ensure_schema(*db, before);
    rn_seed(*db);

    Model wide;
    wide.add<RnParent>().add<RnWide>();
    const auto drift = schemata::verify_schema(*db, wide);
    CHECK(!drift.has_destructive());
    CHECK(!drift.empty());
    CHECK(drift.operations.front().kind == schemata::OperationKind::rename_column);
    (void)schemata::ensure_schema(*db, wide);
    CHECK_EQ(rn_value_of(*db, "value", 2), std::int64_t{900});
    db->execute("INSERT INTO rn_items (id, owner_id, value, label) VALUES "
                "(3, 1, 1000, 'c')");
    const auto again = schemata::verify_schema(*db, wide);
    if (!again.empty()) {
        ::sch_test::fail(__FILE__, __LINE__, again.report());
    }
}

/// Both columns there: nothing is renamed, the diff says why, and the old
/// column is one the model does not declare -- its drop refused as ever.
inline void a_rename_onto_a_column_already_there_is_refused_with_a_notice(const OpenFn& open) {
    auto  db = open();
    Model both;
    both.add<RnParent>().add<RnBoth>();
    (void)schemata::ensure_schema(*db, both);
    db->execute("INSERT INTO rn_parents (id, name) VALUES (1, 'one')");
    db->execute("INSERT INTO rn_items (id, parent_id, sell_price, value, label) VALUES "
                "(1, 1, 7, 8, 'a')");

    Model after;
    after.add<RnParent>().add<RnAfter>();
    const auto drift = schemata::verify_schema(*db, after);
    bool noticed = false;
    for (const auto& notice : drift.notices) {
        noticed = noticed || notice.find("has both columns") != std::string::npos;
    }
    CHECK(noticed);
    for (const auto& op : drift.operations) {
        CHECK(!(op.kind == schemata::OperationKind::rename_column && op.object == "value"));
    }
    CHECK(drift.has_destructive());  // dropping sell_price
    CHECK_THROWS_AS(schemata::ensure_schema(*db, after), schemata::schema_error);
    CHECK_EQ(rn_value_of(*db, "sell_price", 1), std::int64_t{7});
    CHECK_EQ(rn_value_of(*db, "value", 1), std::int64_t{8});
}

/// A rename from a name the table still declares, or two from one name, is
/// refused before anything runs.
inline void a_rename_from_a_declared_column_is_refused(const OpenFn& open) {
    auto  db = open();
    Model bad;
    bad.add<RnBad>();
    const auto problems = bad.validate(db->dialect());
    bool       found    = false;
    for (const auto& p : problems) {
        found = found || p.find("renamed from 'label', which the table still declares") !=
                             std::string::npos;
    }
    CHECK(found);
}


struct RnFkParent {
    std::int32_t id = 0;
};
struct RnFkBefore {
    std::int32_t id  = 0;
    std::int32_t grp = 0;
};
struct RnFkAfter {
    std::int32_t id     = 0;
    std::int32_t grp_id = 0;
};
struct RnCkParentBefore {
    std::int32_t id = 0;
};
struct RnCkParentAfter {
    std::int32_t pid = 0;
};
struct RnCkChild {
    std::int32_t id        = 0;
    std::int32_t parent_id = 0;
};
struct RnCkChildAfter {
    std::int32_t id        = 0;
    std::int32_t parent_id = 0;
};
struct RnPkParentBefore {
    std::int32_t id = 0;
    std::string  name;
};
struct RnPkParentAfter {
    std::int32_t pid = 0;
    std::string  name;
};
struct RnPkChild {
    std::int32_t id        = 0;
    std::int32_t parent_id = 0;
};
struct RnPkChildAfter {
    std::int32_t id        = 0;
    std::int32_t parent_id = 0;
};
struct RnCaseBefore {
    std::int32_t id         = 0;
    std::int32_t sell_price = 0;
};
struct RnCaseAfter {
    std::int32_t id    = 0;
    std::int32_t value = 0;
};
struct RnChain {
    std::int32_t id    = 0;
    std::int32_t a     = 0;
    std::int32_t b     = 0;
};
struct RnCaseOnly {
    std::int32_t id    = 0;
    std::int32_t Value = 0;
};

} // namespace sch_test::schema_roundtrip

template <>
struct schemata::Entity<sch_test::schema_roundtrip::RnFkParent> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::RnFkParent>& e) {
        e.table("rn_fk_parents");
        SCH_KEY(e, id);
    }
};
template <>
struct schemata::Entity<sch_test::schema_roundtrip::RnFkBefore> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::RnFkBefore>& e) {
        using T = sch_test::schema_roundtrip::RnFkBefore;
        e.table("rn_fk_items");
        SCH_KEY(e, id);
        SCH_PROP(e, grp).check("grp >= 1");
        e.index({"grp"}, true, "ux_rn_fk_grp");
        e.belongs_to<sch_test::schema_roundtrip::RnFkParent>(&T::grp);
    }
};
template <>
struct schemata::Entity<sch_test::schema_roundtrip::RnFkAfter> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::RnFkAfter>& e) {
        using T = sch_test::schema_roundtrip::RnFkAfter;
        e.table("rn_fk_items");
        SCH_KEY(e, id);
        SCH_PROP(e, grp_id).renamed_from("grp").check("grp_id >= 1");
        e.index({"grp_id"}, true, "ux_rn_fk_grp_id");
        e.belongs_to<sch_test::schema_roundtrip::RnFkParent>(&T::grp_id);
    }
};
template <>
struct schemata::Entity<sch_test::schema_roundtrip::RnCkParentBefore> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::RnCkParentBefore>& e) {
        e.table("rn_ck_parents");
        SCH_KEY(e, id).check("id >= 1");
    }
};
template <>
struct schemata::Entity<sch_test::schema_roundtrip::RnCkParentAfter> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::RnCkParentAfter>& e) {
        e.table("rn_ck_parents");
        SCH_KEY(e, pid).renamed_from("id").check("pid >= 1");
    }
};
template <>
struct schemata::Entity<sch_test::schema_roundtrip::RnCkChild> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::RnCkChild>& e) {
        using T = sch_test::schema_roundtrip::RnCkChild;
        e.table("rn_ck_children");
        SCH_KEY(e, id);
        SCH_PROP(e, parent_id);
        e.belongs_to<sch_test::schema_roundtrip::RnCkParentBefore>(&T::parent_id);
    }
};
template <>
struct schemata::Entity<sch_test::schema_roundtrip::RnCkChildAfter> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::RnCkChildAfter>& e) {
        using T = sch_test::schema_roundtrip::RnCkChildAfter;
        e.table("rn_ck_children");
        SCH_KEY(e, id);
        SCH_PROP(e, parent_id);
        e.belongs_to<sch_test::schema_roundtrip::RnCkParentAfter>(&T::parent_id);
    }
};
template <>
struct schemata::Entity<sch_test::schema_roundtrip::RnPkParentBefore> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::RnPkParentBefore>& e) {
        e.table("rn_pk_parents");
        SCH_KEY(e, id);
        SCH_PROP(e, name).max_length(40);
    }
};
template <>
struct schemata::Entity<sch_test::schema_roundtrip::RnPkParentAfter> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::RnPkParentAfter>& e) {
        e.table("rn_pk_parents");
        SCH_KEY(e, pid).renamed_from("id");
        SCH_PROP(e, name).max_length(40);
    }
};
template <>
struct schemata::Entity<sch_test::schema_roundtrip::RnPkChild> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::RnPkChild>& e) {
        using T = sch_test::schema_roundtrip::RnPkChild;
        e.table("rn_pk_children");
        SCH_KEY(e, id);
        SCH_PROP(e, parent_id);
        e.belongs_to<sch_test::schema_roundtrip::RnPkParentBefore>(&T::parent_id);
    }
};
template <>
struct schemata::Entity<sch_test::schema_roundtrip::RnPkChildAfter> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::RnPkChildAfter>& e) {
        using T = sch_test::schema_roundtrip::RnPkChildAfter;
        e.table("rn_pk_children");
        SCH_KEY(e, id);
        SCH_PROP(e, parent_id);
        e.belongs_to<sch_test::schema_roundtrip::RnPkParentAfter>(&T::parent_id);
    }
};
template <>
struct schemata::Entity<sch_test::schema_roundtrip::RnCaseBefore> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::RnCaseBefore>& e) {
        e.table("Rn_Case");
        SCH_KEY(e, id);
        SCH_PROP(e, sell_price).check("sell_price >= 0");
    }
};
template <>
struct schemata::Entity<sch_test::schema_roundtrip::RnCaseAfter> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::RnCaseAfter>& e) {
        e.table("Rn_Case");
        SCH_KEY(e, id);
        SCH_PROP(e, value).renamed_from("sell_price").check("value >= 0");
    }
};
template <>
struct schemata::Entity<sch_test::schema_roundtrip::RnChain> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::RnChain>& e) {
        e.table("rn_chain");
        SCH_KEY(e, id);
        SCH_PROP(e, a).renamed_from("b");
        SCH_PROP(e, b).renamed_from("c");
    }
};
template <>
struct schemata::Entity<sch_test::schema_roundtrip::RnCaseOnly> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::RnCaseOnly>& e) {
        e.table("rn_case_only");
        SCH_KEY(e, id);
        SCH_PROP(e, Value).renamed_from("value");
    }
};

namespace sch_test::schema_roundtrip {

/// On the MySQL family the CHECKs, the column and its index move in one ALTER,
/// so no auto-commit leaves the table between them.
inline void a_rename_is_one_statement_on_the_servers(const OpenFn& open) {
    auto  db = open();
    Model before;
    before.add<RnParent>().add<RnBefore>();
    (void)schemata::ensure_schema(*db, before);
    Model after;
    after.add<RnParent>().add<RnAfter>();
    const auto drift = schemata::verify_schema(*db, after);
    bool       seen  = false;
    for (const auto& op : drift.operations) {
        if (op.kind != schemata::OperationKind::rename_column || op.object != "value") {
            continue;
        }
        seen = true;
        if (db->dialect() == schemata::Dialect::sqlite) {
            continue;
        }
        CHECK_EQ(op.statements.size(), std::size_t{1});
        const auto& sql = op.statements.front();
        CHECK(sql.find("RENAME COLUMN") != std::string::npos);
        CHECK(sql.find("RENAME INDEX") != std::string::npos);
        CHECK(sql.find("ADD CONSTRAINT") != std::string::npos);
        CHECK(sql.find("DROP ") != std::string::npos);
    }
    CHECK(seen);
}

/// A column in a foreign key, with a CHECK and a UNIQUE index, renamed with rows
/// present (SCH-0061): MySQL 8.4 refuses the one-ALTER form (1846), so the
/// CHECK goes back in a statement of its own.
inline void a_renamed_key_column_with_a_check_and_an_index_keeps_its_rows(const OpenFn& open) {
    auto  db = open();
    Model before;
    before.add<RnFkParent>().add<RnFkBefore>();
    (void)schemata::ensure_schema(*db, before);
    db->execute("INSERT INTO rn_fk_parents (id) VALUES (1), (2), (3)");
    db->execute("INSERT INTO rn_fk_items (id, grp) VALUES (10, 1), (11, 2), (12, 3)");

    Model after;
    after.add<RnFkParent>().add<RnFkAfter>();
    const auto drift = schemata::verify_schema(*db, after);
    CHECK(!drift.has_destructive());
    if (db->dialect() != schemata::Dialect::sqlite) {
        for (const auto& op : drift.operations) {
            if (op.kind == schemata::OperationKind::rename_column && op.object == "grp_id") {
                CHECK_EQ(op.statements.size(), std::size_t{2});
            }
        }
    }
    CHECK_NOTHROW((void)schemata::ensure_schema(*db, after));

    auto stmt = db->prepare("SELECT COUNT(*) FROM rn_fk_items WHERE grp_id >= 1");
    CHECK(stmt->step());
    CHECK_EQ(stmt->get_int64(0), std::int64_t{3});
    stmt.reset();
    CHECK_THROWS_AS(db->execute("INSERT INTO rn_fk_items (id, grp_id) VALUES (13, 0)"),
                    schemata::constraint_violation);
    CHECK_THROWS_AS(db->execute("INSERT INTO rn_fk_items (id, grp_id) VALUES (13, 1)"),
                    schemata::constraint_violation);  // the UNIQUE index
    const auto snapshot = schemata::read_schema(*db);
    const auto* items   = snapshot.find("rn_fk_items");
    CHECK(items != nullptr);
    CHECK(items->find_index("ux_rn_fk_grp_id") != nullptr);
    CHECK(items->find_index("ux_rn_fk_grp") == nullptr);
    CHECK_EQ(items->foreign_keys.size(), std::size_t{1});
    CHECK(rn_lower(items->foreign_keys[0].columns.at(0)) == "grp_id");
    const auto again = schemata::verify_schema(*db, after);
    if (!again.empty()) {
        ::sch_test::fail(__FILE__, __LINE__, again.report());
    }
}

/// The parent side: a column another table's key references, with a CHECK.
inline void a_renamed_referenced_column_with_a_check_keeps_its_rows(const OpenFn& open) {
    auto  db = open();
    Model before;
    before.add<RnCkParentBefore>().add<RnCkChild>();
    (void)schemata::ensure_schema(*db, before);
    db->execute("INSERT INTO rn_ck_parents (id) VALUES (1), (2), (3)");
    db->execute("INSERT INTO rn_ck_children (id, parent_id) VALUES (10, 1), (11, 2)");

    Model after;
    after.add<RnCkParentAfter>().add<RnCkChildAfter>();
    CHECK(!schemata::verify_schema(*db, after).has_destructive());
    CHECK_NOTHROW((void)schemata::ensure_schema(*db, after));

    auto stmt = db->prepare("SELECT COUNT(*) FROM rn_ck_parents WHERE pid >= 1");
    CHECK(stmt->step());
    CHECK_EQ(stmt->get_int64(0), std::int64_t{3});
    stmt.reset();
    CHECK_THROWS_AS(db->execute("INSERT INTO rn_ck_parents (pid) VALUES (0)"),
                    schemata::constraint_violation);
    CHECK_THROWS_AS(db->execute("INSERT INTO rn_ck_children (id, parent_id) VALUES (12, 99)"),
                    schemata::constraint_violation);
    const auto again = schemata::verify_schema(*db, after);
    if (!again.empty()) {
        ::sch_test::fail(__FILE__, __LINE__, again.report());
    }
}

/// A primary key column renamed, with a key from another table onto it.
inline void a_renamed_primary_key_keeps_the_keys_onto_it(const OpenFn& open) {
    auto  db = open();
    Model before;
    before.add<RnPkParentBefore>().add<RnPkChild>();
    (void)schemata::ensure_schema(*db, before);
    db->execute("INSERT INTO rn_pk_parents (id, name) VALUES (1, 'one')");
    db->execute("INSERT INTO rn_pk_children (id, parent_id) VALUES (10, 1)");

    Model after;
    after.add<RnPkParentAfter>().add<RnPkChildAfter>();
    const auto drift = schemata::verify_schema(*db, after);
    CHECK(!drift.has_destructive());
    (void)schemata::ensure_schema(*db, after);

    auto stmt = db->prepare("SELECT pid FROM rn_pk_parents");
    CHECK(stmt->step());
    CHECK_EQ(stmt->get_int64(0), std::int64_t{1});
    stmt.reset();
    CHECK_THROWS_AS(
        db->execute("INSERT INTO rn_pk_children (id, parent_id) VALUES (11, 99)"),
        schemata::constraint_violation);
    db->execute("INSERT INTO rn_pk_children (id, parent_id) VALUES (11, 1)");
    const auto snapshot = schemata::read_schema(*db);
    const auto* children = snapshot.find("rn_pk_children");
    CHECK_EQ(children->foreign_keys.size(), std::size_t{1});
    CHECK(rn_lower(children->foreign_keys[0].referenced_columns.at(0)) == "pid");
    const auto again = schemata::verify_schema(*db, after);
    if (!again.empty()) {
        ::sch_test::fail(__FILE__, __LINE__, again.report());
    }
}

/// A table whose name the model spells in mixed case: the CHECK renamed with
/// the column is not proposed again.
inline void a_rename_on_a_mixed_case_table_does_not_churn_its_check(const OpenFn& open) {
    auto  db = open();
    Model before;
    before.add<RnCaseBefore>();
    (void)schemata::ensure_schema(*db, before);
    db->execute("INSERT INTO Rn_Case (id, sell_price) VALUES (1, 3)");
    Model after;
    after.add<RnCaseAfter>();
    (void)schemata::ensure_schema(*db, after);
    CHECK_THROWS_AS(db->execute("INSERT INTO Rn_Case (id, value) VALUES (2, -1)"),
                    schemata::constraint_violation);
    const auto again = schemata::verify_schema(*db, after);
    if (!again.empty()) {
        ::sch_test::fail(__FILE__, __LINE__, again.report());
    }
}

/// A chain of renames and a rename by case alone are refused, each saying so.
inline void a_rename_chain_or_case_only_rename_is_refused(const OpenFn& open) {
    auto       db = open();
    const auto has = [](const std::vector<std::string>& problems, std::string_view text) {
        for (const auto& p : problems) {
            if (p.find(text) != std::string::npos) {
                return true;
            }
        }
        return false;
    };
    Model chain;
    chain.add<RnChain>();
    CHECK(has(chain.validate(db->dialect()), "a chain of renames is not supported"));
    Model case_only;
    case_only.add<RnCaseOnly>();
    CHECK(has(case_only.validate(db->dialect()), "differs from its name only in case"));
}

/// SQLite: a view and a trigger of the user's over the renamed column are
/// rewritten by the engine, and go on working under the new name.
inline void a_view_and_a_trigger_follow_a_renamed_column(const OpenFn& open) {
    auto  db = open();
    Model before;
    before.add<RnParent>().add<RnBefore>();
    (void)schemata::ensure_schema(*db, before);
    rn_seed(*db);
    db->execute("CREATE VIEW rn_prices AS SELECT id, sell_price FROM rn_items");
    db->execute(
        "CREATE TRIGGER rn_priced AFTER UPDATE OF sell_price ON rn_items "
        "BEGIN UPDATE rn_items SET label = 'repriced' WHERE id = NEW.id; END");

    Model after;
    after.add<RnParent>().add<RnAfter>();
    (void)schemata::ensure_schema(*db, after);

    auto view = db->prepare("SELECT value FROM rn_prices WHERE id = 1");
    CHECK(view->step());
    CHECK_EQ(view->get_int64(0), std::int64_t{7});
    view.reset();
    db->execute("UPDATE rn_items SET value = 8 WHERE id = 1");
    auto label = db->prepare("SELECT label FROM rn_items WHERE id = 1");
    CHECK(label->step());
    CHECK(label->get_string(0) == "repriced");
    label.reset();
    const auto again = schemata::verify_schema(*db, after);
    if (!again.empty()) {
        ::sch_test::fail(__FILE__, __LINE__, again.report());
    }
}


// --- SCH-0044: the after_columns phase ---------------------------------------

struct AcBefore {
    std::int32_t id   = 0;
    std::int32_t kind = 0;
};

/// `blend_mode` arrives DEFAULT 0 under a CHECK the rows of kinds 1-3 break
/// at 0 (HB-0569's appearance_colors).
struct AcAfter {
    std::int32_t id         = 0;
    std::int32_t kind       = 0;
    std::int32_t blend_mode = 0;
};

/// A CHECK on a column already there.
struct AcKindChecked {
    std::int32_t id   = 0;
    std::int32_t kind = 0;
};

/// A column's own CHECK on a column this run adds.
struct AcOwnCheck {
    std::int32_t id         = 0;
    std::int32_t kind       = 0;
    std::int32_t blend_mode = 0;
};

} // namespace sch_test::schema_roundtrip

template <>
struct schemata::Entity<sch_test::schema_roundtrip::AcBefore> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::AcBefore>& e) {
        e.table("ac_colors");
        SCH_KEY(e, id);
        SCH_PROP(e, kind);
    }
};

template <>
struct schemata::Entity<sch_test::schema_roundtrip::AcAfter> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::AcAfter>& e) {
        e.table("ac_colors");
        SCH_KEY(e, id);
        SCH_PROP(e, kind);
        SCH_PROP(e, blend_mode).default_sql("0");
        e.check("ck_ac_colors_mode", "kind NOT IN (1, 2, 3) OR blend_mode = 1");
    }
};

template <>
struct schemata::Entity<sch_test::schema_roundtrip::AcKindChecked> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::AcKindChecked>& e) {
        e.table("ac_colors");
        SCH_KEY(e, id);
        SCH_PROP(e, kind);
        e.check("ck_ac_colors_kind", "kind <= 5");
    }
};

template <>
struct schemata::Entity<sch_test::schema_roundtrip::AcOwnCheck> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::AcOwnCheck>& e) {
        e.table("ac_colors");
        SCH_KEY(e, id);
        SCH_PROP(e, kind);
        SCH_PROP(e, blend_mode).default_sql("0").check("blend_mode = 1");
    }
};

namespace sch_test::schema_roundtrip {

/// The old table with rows of kinds 1-3, which must hold blend_mode 1, and
/// one of kind 7, which may hold 0.
inline void ac_rows(schemata::driver::Connection& db) {
    Model before;
    before.add<AcBefore>();
    schemata::ensure_schema(db, before);
    db.execute("INSERT INTO ac_colors (id, kind) VALUES (1, 1), (2, 2), (3, 7)");
}

[[nodiscard]] inline Model ac_model() {
    Model m;
    m.add<AcAfter>();
    return m;
}

/// The backfill, as an after_columns migration.
[[nodiscard]] inline schemata::Migration ac_backfill() {
    schemata::Migration backfill;
    backfill.id    = "0002_backfill_blend_mode";
    backfill.phase = schemata::MigrationPhase::after_columns;
    backfill.statements.push_back("UPDATE ac_colors SET blend_mode = 1 WHERE kind IN (1, 2, 3)");
    return backfill;
}

[[nodiscard]] inline std::size_t ac_checks(schemata::driver::Connection& db) {
    const auto  snapshot = schemata::read_schema(db);
    const auto* colors   = snapshot.find("ac_colors");
    return colors == nullptr ? std::size_t{99} : colors->checks.size();
}

[[nodiscard]] inline bool ac_has_blend_mode(schemata::driver::Connection& db) {
    const auto  snapshot = schemata::read_schema(db);
    const auto* colors   = snapshot.find("ac_colors");
    return colors != nullptr && colors->find_column("blend_mode") != nullptr;
}

/// Whether the table refuses a row of kind 1 at blend_mode 0 -- the CHECK, in
/// force.
[[nodiscard]] inline bool ac_refuses_a_bad_row(schemata::driver::Connection& db) {
    try {
        db.execute("INSERT INTO ac_colors (id, kind, blend_mode) VALUES (90, 1, 0)");
    } catch (const std::exception&) {
        return true;
    }
    db.execute("DELETE FROM ac_colors WHERE id = 90");
    return false;
}

inline void a_check_on_a_new_column_waits_for_the_after_columns_backfill(const OpenFn& open) {
    // R45 (HB-0569), by hand: the first run adds the column and holds the
    // CHECK back; the after_columns pass backfills; the next run adds it.
    auto db = open();
    ac_rows(*db);
    const auto model = ac_model();

    // Off, as in rc.20: refused on the first run, nothing applied.
    CHECK_THROWS_AS(schemata::ensure_schema(*db, model), schemata::schema_error);
    CHECK(!ac_has_blend_mode(*db));

    schemata::DiffOptions hold;
    hold.hold_back_for_backfill = true;
    const auto first = schemata::ensure_schema(*db, model, hold);
    CHECK_EQ(first.deferred_checks.size(), std::size_t{1});
    if (!first.deferred_checks.empty()) {
        CHECK_EQ(first.deferred_checks.front().table, std::string("ac_colors"));
        CHECK_EQ(first.deferred_checks.front().name, std::string("ck_ac_colors_mode"));
    }
    CHECK(first.deferred_foreign_keys.empty());
    CHECK(!first.diff.notices.empty());
    CHECK(ac_has_blend_mode(*db));
    CHECK_EQ(ac_checks(*db), std::size_t{0});
    CHECK(schemata::recorded_fingerprint(*db).empty());
    CHECK(!schemata::verify_schema(*db, model).empty());

    schemata::MigrateOptions columns;
    columns.phase = schemata::MigrationPhase::after_columns;
    CHECK_EQ(schemata::migrate(*db, {ac_backfill()}, columns).applied.size(), std::size_t{1});

    const auto second = schemata::ensure_schema(*db, model);
    CHECK(second.deferred_checks.empty());
    CHECK_EQ(ac_checks(*db), std::size_t{1});
    CHECK(schemata::verify_schema(*db, model).empty());
    CHECK_EQ(schemata::recorded_fingerprint(*db), model.fingerprint(db->dialect()));
    CHECK(ac_refuses_a_bad_row(*db));
    CHECK_EQ(count_rows(*db, "SELECT COUNT(*) FROM ac_colors WHERE blend_mode = 1"),
             std::int64_t{2});
}

inline void migrate_and_ensure_runs_the_after_columns_pass(const OpenFn& open) {
    // R45's acceptance, in one call; and the next start runs nothing again.
    auto db = open();
    ac_rows(*db);
    const auto                             model = ac_model();
    const std::vector<schemata::Migration> all{ac_backfill()};

    const auto first = schemata::migrate_and_ensure(*db, all, model);
    CHECK_EQ(first.schema.deferred_checks.size(), std::size_t{1});
    CHECK(first.columns.applied == std::vector<std::string>{"0002_backfill_blend_mode"});
    CHECK(first.post_columns.has_value());
    if (first.post_columns) {
        CHECK(first.post_columns->deferred_checks.empty());
        CHECK(first.post_columns->deferred_foreign_keys.empty());
    }
    CHECK(!first.post_seed.has_value());
    CHECK_EQ(ac_checks(*db), std::size_t{1});
    CHECK(schemata::verify_schema(*db, model).empty());
    CHECK_EQ(schemata::recorded_fingerprint(*db), model.fingerprint(db->dialect()));
    CHECK(ac_refuses_a_bad_row(*db));
}

inline void after_columns_migrations_run_once(const OpenFn& open) {
    auto db = open();
    ac_rows(*db);
    const auto model = ac_model();

    // A second statement that fails if run twice: the key is taken.
    auto backfill = ac_backfill();
    backfill.statements.push_back("INSERT INTO ac_colors (id, kind, blend_mode) VALUES (4, 9, 0)");
    const std::vector<schemata::Migration> all{backfill};

    const auto first = schemata::migrate_and_ensure(*db, all, model);
    CHECK_EQ(first.columns.applied.size(), std::size_t{1});

    const auto again = schemata::migrate_and_ensure(*db, all, model);
    CHECK(again.before.applied.empty());
    CHECK(again.columns.applied.empty());
    CHECK(again.after.applied.empty());
    CHECK(again.schema.skipped_by_fingerprint);
    CHECK(!again.post_columns.has_value());
    CHECK(!again.post_seed.has_value());
    CHECK(schemata::pending_migrations(*db, all).empty());
    CHECK_EQ(count_rows(*db, "SELECT COUNT(*) FROM ac_colors"), std::int64_t{4});

    // Nor does a pass of another phase pick it up.
    schemata::MigrateOptions after;
    after.phase = schemata::MigrationPhase::after_schema;
    CHECK(schemata::migrate(*db, all, after).applied.empty());
}

inline void a_check_on_a_new_column_without_a_backfill_is_refused(const OpenFn& open) {
    auto db = open();
    ac_rows(*db);
    const auto model = ac_model();

    // No after_columns migration pending: nothing is held back, and the
    // first pass refuses the CHECK with nothing applied, as in rc.20.
    try {
        (void)schemata::migrate_and_ensure(*db, {}, model);
        ::sch_test::fail(__FILE__, __LINE__, "expected the CHECK to be refused");
    } catch (const schemata::schema_error& e) {
        CHECK(std::string(e.what()).find("break CHECK") != std::string::npos);
    }
    CHECK(!ac_has_blend_mode(*db));
    CHECK_EQ(ac_checks(*db), std::size_t{0});
    CHECK(schemata::recorded_fingerprint(*db) != model.fingerprint(db->dialect()));
    CHECK(!schemata::verify_schema(*db, model).empty());

    // Told to go ahead anyway, the engine refuses the rows: nothing weakened.
    schemata::DiffOptions destructive;
    destructive.allow_destructive = true;
    CHECK_THROWS_AS(schemata::ensure_schema(*db, model, destructive), std::exception);
    CHECK_EQ(ac_checks(*db), std::size_t{0});
    CHECK(schemata::recorded_fingerprint(*db) != model.fingerprint(db->dialect()));
}

inline void after_columns_on_a_new_database_holds_nothing_back(const OpenFn& open) {
    auto                                   db    = open();
    const auto                             model = ac_model();
    const std::vector<schemata::Migration> all{ac_backfill()};

    const auto first = schemata::migrate_and_ensure(*db, all, model);
    CHECK(first.schema.deferred_checks.empty());
    CHECK(first.schema.deferred_foreign_keys.empty());
    CHECK_EQ(first.columns.applied.size(), std::size_t{1});  // against no rows
    CHECK(!first.post_columns.has_value());
    CHECK(!first.post_seed.has_value());
    CHECK_EQ(ac_checks(*db), std::size_t{1});
    CHECK_EQ(schemata::recorded_fingerprint(*db), model.fingerprint(db->dialect()));
}

inline void after_columns_and_the_seed_wait_in_one_run(const OpenFn& open) {
    // A CHECK on a new column and a key into a new table, in one startup:
    // the key keeps waiting for the seed through the pass after the backfill.
    auto  db = open();
    Model before;
    before.add<MasteryItemBefore>().add<AcBefore>();
    schemata::ensure_schema(*db, before);
    db->execute("INSERT INTO ms_items (id, name) VALUES (1, 'sword')");
    db->execute("INSERT INTO ac_colors (id, kind) VALUES (1, 1), (2, 7)");

    Model model;
    model.add<Mastery>().add<MasteryItem>().add<AcAfter>();
    schemata::Migration seed;
    seed.id    = "0003_seed_masteries";
    seed.phase = schemata::MigrationPhase::after_schema;
    seed.statements.push_back("INSERT INTO ms_masteries (id, name) VALUES (0, 'none')");
    const std::vector<schemata::Migration> all{ac_backfill(), seed};

    const auto run = schemata::migrate_and_ensure(*db, all, model);
    CHECK_EQ(run.schema.deferred_checks.size(), std::size_t{1});
    CHECK_EQ(run.schema.deferred_foreign_keys.size(), std::size_t{1});
    if (!run.schema.deferred_foreign_keys.empty()) {
        CHECK(run.schema.deferred_foreign_keys.front().waits_for_seed);
    }
    CHECK(run.post_columns.has_value());
    if (run.post_columns) {
        CHECK(run.post_columns->deferred_checks.empty());
        CHECK_EQ(run.post_columns->deferred_foreign_keys.size(), std::size_t{1});
    }
    CHECK_EQ(run.after.applied.size(), std::size_t{1});
    CHECK(run.post_seed.has_value());
    if (run.post_seed) {
        CHECK(run.post_seed->deferred_foreign_keys.empty());
        CHECK(run.post_seed->deferred_checks.empty());
    }
    CHECK_EQ(item_keys(*db), std::size_t{1});
    CHECK_EQ(ac_checks(*db), std::size_t{1});
    CHECK(schemata::verify_schema(*db, model).empty());
    CHECK_EQ(schemata::recorded_fingerprint(*db), model.fingerprint(db->dialect()));
}

/// SCH-0046: the before_seed hook. A database with rows that the startup
/// holds a CHECK back on for the backfill and a key into a new table back on
/// for the seed; the seed copies a row only the hook writes.
inline void before_seed_rows(schemata::driver::Connection& db) {
    Model before;
    before.add<MasteryItemBefore>().add<AcBefore>();
    schemata::ensure_schema(db, before);
    db.execute("INSERT INTO ms_items (id, name) VALUES (1, 'sword')");
    db.execute("INSERT INTO ac_colors (id, kind) VALUES (1, 1), (2, 7)");
}

[[nodiscard]] inline Model before_seed_model() {
    Model model;
    model.add<Mastery>().add<MasteryItem>().add<AcAfter>();
    return model;
}

/// The seed reads the row the hook writes; without it the key stays orphaned.
[[nodiscard]] inline std::vector<schemata::Migration> before_seed_migrations() {
    schemata::Migration seed;
    seed.id    = "0003_seed_from_stamp";
    seed.phase = schemata::MigrationPhase::after_schema;
    seed.statements.push_back(
        "INSERT INTO ms_masteries (id, name) SELECT 0, name FROM ms_masteries WHERE id = 7");
    return {ac_backfill(), seed};
}

inline void write_stamp(schemata::driver::Connection& db) {
    db.execute("INSERT INTO ms_masteries (id, name) VALUES (7, 'stamp')");
}

inline void before_seed_writes_what_the_seed_needs_in_one_call(const OpenFn& open) {
    auto db = open();
    before_seed_rows(*db);
    const auto model = before_seed_model();
    const auto all   = before_seed_migrations();

    int                    calls        = 0;
    std::size_t            seen_checks  = 99;
    std::size_t            seen_keys    = 99;
    std::size_t            seen_applied = 0;
    std::size_t            live_checks  = 99;
    std::vector<std::string> pending_then;
    schemata::StartupOptions startup;
    startup.before_seed = [&](schemata::driver::Connection& conn,
                              const schemata::EnsureResult& first) {
        ++calls;
        seen_checks  = first.deferred_checks.size();
        seen_keys    = first.deferred_foreign_keys.size();
        seen_applied = first.applied;
        live_checks  = ac_checks(conn);  // the post_columns pass already ran
        pending_then = schemata::pending_migrations(conn, all);
        write_stamp(conn);
    };
    const auto run = schemata::migrate_and_ensure(*db, all, model, startup);
    CHECK_EQ(calls, 1);
    CHECK_EQ(seen_checks, run.schema.deferred_checks.size());
    CHECK_EQ(seen_checks, std::size_t{1});
    CHECK_EQ(seen_keys, std::size_t{1});
    CHECK_EQ(seen_applied, run.schema.applied);
    CHECK_EQ(live_checks, std::size_t{1});
    CHECK(pending_then == std::vector<std::string>{"0003_seed_from_stamp"});
    CHECK(run.post_columns.has_value());
    CHECK_EQ(run.after.applied.size(), std::size_t{1});
    CHECK(run.post_seed.has_value());
    CHECK_EQ(item_keys(*db), std::size_t{1});
    CHECK_EQ(ac_checks(*db), std::size_t{1});
    CHECK(schemata::verify_schema(*db, model).empty());
    CHECK_EQ(schemata::recorded_fingerprint(*db), model.fingerprint(db->dialect()));

    // The next startup has nothing to do and still calls the hook, once.
    calls               = 0;
    startup.before_seed = [&](schemata::driver::Connection&, const schemata::EnsureResult& first) {
        ++calls;
        CHECK(first.skipped_by_fingerprint);
    };
    const auto again = schemata::migrate_and_ensure(*db, all, model, startup);
    CHECK_EQ(calls, 1);
    CHECK(again.after.applied.empty());
}

inline void a_throwing_before_seed_stops_the_startup_and_the_next_completes(const OpenFn& open) {
    auto db = open();
    before_seed_rows(*db);
    const auto model = before_seed_model();
    const auto all   = before_seed_migrations();

    struct stamp_failed : std::runtime_error {
        using std::runtime_error::runtime_error;
    };
    int                      calls = 0;
    schemata::StartupOptions failing;
    failing.before_seed = [&](schemata::driver::Connection&, const schemata::EnsureResult&) {
        ++calls;
        throw stamp_failed("no stamp");
    };
    CHECK_THROWS_AS((void)schemata::migrate_and_ensure(*db, all, model, failing), stamp_failed);
    CHECK_EQ(calls, 1);
    // Earlier steps stay done; the seed has not run; the key still waits.
    CHECK(schemata::pending_migrations(*db, all) ==
          std::vector<std::string>{"0003_seed_from_stamp"});
    CHECK_EQ(ac_checks(*db), std::size_t{1});
    CHECK_EQ(item_keys(*db), std::size_t{0});
    CHECK(schemata::recorded_fingerprint(*db) != model.fingerprint(db->dialect()));

    calls = 0;
    schemata::StartupOptions working;
    working.before_seed = [&](schemata::driver::Connection& conn, const schemata::EnsureResult&) {
        ++calls;
        write_stamp(conn);
    };
    const auto next = schemata::migrate_and_ensure(*db, all, model, working);
    CHECK_EQ(calls, 1);
    CHECK_EQ(next.after.applied.size(), std::size_t{1});
    CHECK(next.post_seed.has_value());
    CHECK_EQ(item_keys(*db), std::size_t{1});
    CHECK(schemata::verify_schema(*db, model).empty());
    CHECK_EQ(schemata::recorded_fingerprint(*db), model.fingerprint(db->dialect()));
}

inline void before_seed_on_a_fresh_database(const OpenFn& open) {
    auto       db    = open();
    const auto model = before_seed_model();
    const auto all   = before_seed_migrations();

    int                      calls = 0;
    bool                     built = false;
    std::size_t              tables_then = 0;
    schemata::StartupOptions startup;
    startup.before_seed = [&](schemata::driver::Connection& conn,
                              const schemata::EnsureResult& first) {
        ++calls;
        built = !first.diff.empty() && first.applied > 0 && !first.skipped_by_fingerprint;
        const auto snapshot = schemata::read_schema(conn);
        tables_then = static_cast<std::size_t>(snapshot.find("ms_masteries") != nullptr) +
                      static_cast<std::size_t>(snapshot.find("ms_items") != nullptr) +
                      static_cast<std::size_t>(snapshot.find("ac_colors") != nullptr);
        write_stamp(conn);
    };
    const auto run = schemata::migrate_and_ensure(*db, all, model, startup);
    CHECK_EQ(calls, 1);
    CHECK(built);
    CHECK_EQ(tables_then, std::size_t{3});
    CHECK(run.schema.deferred_foreign_keys.empty());
    CHECK_EQ(run.after.applied.size(), std::size_t{1});
    CHECK(!run.post_seed.has_value());
    CHECK(schemata::verify_schema(*db, model).empty());
    CHECK_EQ(schemata::recorded_fingerprint(*db), model.fingerprint(db->dialect()));
}

/// The stamp, written once: a hook a resumed startup calls again.
inline void write_stamp_once(schemata::driver::Connection& db) {
    auto stmt = db.prepare("SELECT 1 FROM ms_masteries WHERE id = 7");
    if (!stmt->step()) {
        write_stamp(db);
    }
}

/// The resumed startup: the working seed and hook, and everything in place.
inline void before_seed_resumes(schemata::driver::Connection& db, const Model& model) {
    int                      calls = 0;
    schemata::StartupOptions working;
    working.before_seed = [&](schemata::driver::Connection& conn, const schemata::EnsureResult&) {
        ++calls;
        write_stamp_once(conn);
    };
    const auto next = schemata::migrate_and_ensure(db, before_seed_migrations(), model, working);
    CHECK_EQ(calls, 1);
    CHECK_EQ(next.after.applied.size(), std::size_t{1});
    CHECK(next.post_seed.has_value());
    CHECK_EQ(item_keys(db), std::size_t{1});
    CHECK(schemata::verify_schema(db, model).empty());
    CHECK_EQ(schemata::recorded_fingerprint(db), model.fingerprint(db.dialect()));
}

inline void a_hook_that_writes_the_parent_then_a_failing_seed_resumes(const OpenFn& open) {
    auto db = open();
    before_seed_rows(*db);
    const auto model = before_seed_model();
    auto       all   = before_seed_migrations();
    all.back().statements.push_back("INSERT INTO sch_no_such_table (id) VALUES (1)");

    schemata::StartupOptions startup;
    startup.before_seed = [](schemata::driver::Connection& conn, const schemata::EnsureResult&) {
        write_stamp_once(conn);
    };
    CHECK_THROWS_AS((void)schemata::migrate_and_ensure(*db, all, model, startup),
                    std::exception);
    CHECK(schemata::pending_migrations(*db, all) ==
          std::vector<std::string>{"0003_seed_from_stamp"});
    CHECK_EQ(item_keys(*db), std::size_t{0});
    // The parent now has a row (the stamp), and ms_items still references
    // nothing in it: the next startup holds the key for the seed again.
    before_seed_resumes(*db, model);
}

inline void a_hook_that_writes_the_parent_then_throws_resumes(const OpenFn& open) {
    auto db = open();
    before_seed_rows(*db);
    const auto model = before_seed_model();

    schemata::StartupOptions startup;
    startup.before_seed = [](schemata::driver::Connection& conn, const schemata::EnsureResult&) {
        write_stamp_once(conn);
        throw std::runtime_error("after the stamp");
    };
    CHECK_THROWS_AS(
        (void)schemata::migrate_and_ensure(*db, before_seed_migrations(), model, startup),
        std::runtime_error);
    CHECK_EQ(item_keys(*db), std::size_t{0});
    before_seed_resumes(*db, model);
}

inline void a_hook_that_leaves_a_transaction_open_is_refused(const OpenFn& open) {
    auto db = open();
    before_seed_rows(*db);
    const auto model = before_seed_model();
    const auto all   = before_seed_migrations();

    schemata::StartupOptions startup;
    startup.before_seed = [](schemata::driver::Connection& conn, const schemata::EnsureResult&) {
        conn.begin();
        write_stamp(conn);
    };
    bool named = false;
    try {
        (void)schemata::migrate_and_ensure(*db, all, model, startup);
    } catch (const schemata::schema_error& e) {
        named = std::string_view(e.what()).find("before_seed") != std::string_view::npos;
    }
    CHECK(named);
    if (db->in_transaction()) {
        db->rollback();
    }
    CHECK(schemata::pending_migrations(*db, all) ==
          std::vector<std::string>{"0003_seed_from_stamp"});
    before_seed_resumes(*db, model);
}

/// SCH-0046 S2: an orphaning key into a table already there, with an
/// after_schema migration pending that does not supply its rows. Deferred at
/// step 2, refused after the seed (which is recorded); refused at step 2 on
/// the next start. `run` is one overload or the other, which must agree.
template <typename Run>
void an_orphaned_parent_with_an_unrelated_seed(const OpenFn& open, const Run& run) {
    auto  db = open();
    Model baseline;
    baseline.add<Mastery>().add<MasteryItemColumnOnly>();
    schemata::ensure_schema(*db, baseline);
    db->execute("INSERT INTO ms_items (id, name, mastery_id) VALUES (1, 'sword', 4)");

    const auto          model = mastery_model();
    schemata::Migration unrelated;
    unrelated.id    = "0009_unrelated_seed";
    unrelated.phase = schemata::MigrationPhase::after_schema;
    unrelated.statements.push_back("INSERT INTO ms_masteries (id, name) VALUES (3, 'axe')");
    const std::vector<schemata::Migration> all{unrelated};

    int calls = 0;
    CHECK_THROWS_AS((void)run(*db, all, model, calls), schemata::schema_error);
    CHECK_EQ(calls, 1);  // step 2 deferred the key, so the seed ran
    CHECK(schemata::pending_migrations(*db, all).empty());  // and is recorded
    CHECK_EQ(item_keys(*db), std::size_t{0});

    calls = 0;
    CHECK_THROWS_AS((void)run(*db, all, model, calls), schemata::schema_error);
    CHECK_EQ(calls, 0);  // refused at step 2 this time
    CHECK_EQ(item_keys(*db), std::size_t{0});
}

inline void an_orphaned_parent_with_an_unrelated_seed_via_startup_options(const OpenFn& open) {
    an_orphaned_parent_with_an_unrelated_seed(
        open, [](schemata::driver::Connection& db, const std::vector<schemata::Migration>& all,
                 const Model& model, int& calls) {
            schemata::StartupOptions startup;
            startup.before_seed = [&calls](schemata::driver::Connection&,
                                           const schemata::EnsureResult&) { ++calls; };
            return schemata::migrate_and_ensure(db, all, model, startup);
        });
}

inline void an_orphaned_parent_with_an_unrelated_seed_via_the_old_overload(const OpenFn& open) {
    // The five-argument overload has no hook; `calls` says, by the ledger,
    // whether the after_schema pass was reached, as the hook does above.
    an_orphaned_parent_with_an_unrelated_seed(
        open, [](schemata::driver::Connection& db, const std::vector<schemata::Migration>& all,
                 const Model& model, int& calls) {
            const bool pending = !schemata::pending_migrations(db, all).empty();
            try {
                return schemata::migrate_and_ensure(db, all, model, schemata::MigrateOptions{},
                                                    schemata::DiffOptions{});
            } catch (...) {
                const bool reached = pending && schemata::pending_migrations(db, all).empty();
                calls += reached ? 1 : 0;
                throw;
            }
        });
}

inline void a_check_on_a_column_already_there_is_not_deferred(const OpenFn& open) {
    auto  db = open();
    Model before;
    before.add<AcBefore>();
    schemata::ensure_schema(*db, before);
    db->execute("INSERT INTO ac_colors (id, kind) VALUES (1, 9)");

    Model model;
    model.add<AcKindChecked>();
    try {
        (void)schemata::ensure_schema(*db, model);
        ::sch_test::fail(__FILE__, __LINE__, "expected the CHECK to be refused");
    } catch (const schemata::schema_error& e) {
        CHECK(std::string(e.what()).find("break CHECK") != std::string::npos);
    }
    CHECK_EQ(ac_checks(*db), std::size_t{0});

    // A row it keeps: added on the first run, nothing held back.
    db->execute("UPDATE ac_colors SET kind = 4");
    const auto run = schemata::ensure_schema(*db, model);
    CHECK(run.deferred_checks.empty());
    CHECK_EQ(ac_checks(*db), std::size_t{1});
}

inline void a_new_columns_own_check_waits_for_the_backfill(const OpenFn& open) {
    auto db = open();
    ac_rows(*db);
    Model model;
    model.add<AcOwnCheck>();

    schemata::Migration backfill;
    backfill.id    = "0002_backfill_blend_mode";
    backfill.phase = schemata::MigrationPhase::after_columns;
    backfill.statements.push_back("UPDATE ac_colors SET blend_mode = 1");

    const auto run = schemata::migrate_and_ensure(*db, {backfill}, model);
    CHECK_EQ(run.schema.deferred_checks.size(), std::size_t{1});
    CHECK(run.post_columns.has_value());
    CHECK(schemata::verify_schema(*db, model).empty());
    CHECK_EQ(schemata::recorded_fingerprint(*db), model.fingerprint(db->dialect()));
    CHECK(ac_refuses_a_bad_row(*db));
}


/// `kind <= 5 OR blend_mode = 2`: a CHECK over a column already there and one
/// this run adds.
struct AcMixed {
    std::int32_t id         = 0;
    std::int32_t kind       = 0;
    std::int32_t blend_mode = 0;
};

/// A text column arriving with a string default, which the rule cannot be
/// asked with beforehand.
struct AcTagged {
    std::int32_t id   = 0;
    std::int32_t kind = 0;
    std::string  tag;
};

/// The old table with a column the model drops, for a rebuild destructive
/// for a reason of its own.
struct AcLegacy {
    std::int32_t id     = 0;
    std::int32_t kind   = 0;
    std::int32_t legacy = 0;
};

/// `blend_mode` arriving DEFAULT 1, which every row keeps.
struct AcKept {
    std::int32_t id         = 0;
    std::int32_t kind       = 0;
    std::int32_t blend_mode = 0;
};

} // namespace sch_test::schema_roundtrip

template <>
struct schemata::Entity<sch_test::schema_roundtrip::AcMixed> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::AcMixed>& e) {
        e.table("ac_colors");
        SCH_KEY(e, id);
        SCH_PROP(e, kind);
        SCH_PROP(e, blend_mode).default_sql("0");
        e.check("ck_ac_colors_mixed", "kind <= 5 OR blend_mode = 2");
    }
};

template <>
struct schemata::Entity<sch_test::schema_roundtrip::AcTagged> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::AcTagged>& e) {
        e.table("ac_colors");
        SCH_KEY(e, id);
        SCH_PROP(e, kind);
        SCH_PROP(e, tag).max_length(8).default_sql("'a'");
        e.check("ck_ac_colors_tag", "tag IN ('b', 'c')");
    }
};

template <>
struct schemata::Entity<sch_test::schema_roundtrip::AcLegacy> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::AcLegacy>& e) {
        e.table("ac_colors");
        SCH_KEY(e, id);
        SCH_PROP(e, kind);
        SCH_PROP(e, legacy);
    }
};

template <>
struct schemata::Entity<sch_test::schema_roundtrip::AcKept> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::AcKept>& e) {
        e.table("ac_colors");
        SCH_KEY(e, id);
        SCH_PROP(e, kind);
        SCH_PROP(e, blend_mode).default_sql("1");
        e.check("ck_ac_colors_kept", "kind NOT IN (1, 2, 3) OR blend_mode = 1");
    }
};

namespace sch_test::schema_roundtrip {

inline void a_backfill_that_misses_a_row_fails_the_post_columns_pass(const OpenFn& open) {
    // The after_columns pass runs, the pass after it refuses the CHECK, and
    // the run stops there with the column in and the migration recorded. The
    // next run, with a before_schema fix -- the column is there now -- adds it.
    auto db = open();
    ac_rows(*db);
    const auto model = ac_model();

    auto missed = ac_backfill();
    missed.statements = {"UPDATE ac_colors SET blend_mode = 1 WHERE kind = 1"};
    CHECK_THROWS_AS((void)schemata::migrate_and_ensure(*db, {missed}, model),
                    schemata::schema_error);
    CHECK(ac_has_blend_mode(*db));
    CHECK_EQ(ac_checks(*db), std::size_t{0});
    CHECK(schemata::pending_migrations(*db, {missed}).empty());
    CHECK(schemata::recorded_fingerprint(*db).empty());

    schemata::Migration fix;
    fix.id    = "0003_fix_blend_mode";
    fix.phase = schemata::MigrationPhase::before_schema;
    fix.statements.push_back("UPDATE ac_colors SET blend_mode = 1 WHERE kind IN (1, 2, 3)");
    const auto next = schemata::migrate_and_ensure(*db, {missed, fix}, model);
    CHECK_EQ(next.before.applied.size(), std::size_t{1});
    CHECK(next.columns.applied.empty());
    CHECK(next.schema.deferred_checks.empty());
    CHECK(!next.post_columns.has_value());
    CHECK_EQ(ac_checks(*db), std::size_t{1});
    CHECK_EQ(schemata::recorded_fingerprint(*db), model.fingerprint(db->dialect()));
}

inline void a_check_on_a_new_and_an_old_column_waits_for_the_backfill(const OpenFn& open) {
    auto db = open();
    ac_rows(*db);  // kinds 1, 2 and 7: the 7 breaks it at blend_mode 0
    Model model;
    model.add<AcMixed>();

    schemata::Migration backfill = ac_backfill();
    backfill.statements = {"UPDATE ac_colors SET blend_mode = 2 WHERE kind > 5"};
    const auto run = schemata::migrate_and_ensure(*db, {backfill}, model);
    CHECK_EQ(run.schema.deferred_checks.size(), std::size_t{1});
    CHECK(run.post_columns.has_value());
    CHECK_EQ(ac_checks(*db), std::size_t{1});
    CHECK(schemata::verify_schema(*db, model).empty());
    CHECK_THROWS_AS(db->execute("INSERT INTO ac_colors (id, kind, blend_mode) VALUES (9, 8, 0)"),
                    std::exception);
}

inline void a_new_key_column_into_a_new_table_waits_for_both(const OpenFn& open) {
    auto  db = open();
    Model before;
    before.add<MasteryItemBefore>();
    schemata::ensure_schema(*db, before);
    db->execute("INSERT INTO ms_items (id, name) VALUES (1, 'sword')");

    schemata::Migration backfill;
    backfill.id    = "0002_backfill_mastery";
    backfill.phase = schemata::MigrationPhase::after_columns;
    backfill.statements.push_back("UPDATE ms_items SET mastery_id = 5");
    schemata::Migration seed;
    seed.id    = "0003_seed_masteries";
    seed.phase = schemata::MigrationPhase::after_schema;
    seed.statements.push_back("INSERT INTO ms_masteries (id, name) VALUES (5, 'blade')");

    const auto model = mastery_model();
    const auto run   = schemata::migrate_and_ensure(*db, {backfill, seed}, model);
    CHECK_EQ(run.schema.deferred_foreign_keys.size(), std::size_t{1});
    if (!run.schema.deferred_foreign_keys.empty()) {
        const auto& key = run.schema.deferred_foreign_keys.front();
        CHECK(key.waits_for_seed);
        CHECK(key.new_columns == std::vector<std::string>{"mastery_id"});
        CHECK(key.referenced_schema.empty());
    }
    bool both = false;
    for (const auto& notice : run.schema.diff.notices) {
        both = both || (notice.find("after_columns") != std::string::npos &&
                        notice.find("after_schema") != std::string::npos);
    }
    CHECK(both);
    CHECK(run.post_columns.has_value());
    if (run.post_columns) {
        CHECK_EQ(run.post_columns->deferred_foreign_keys.size(), std::size_t{1});
    }
    CHECK(run.post_seed.has_value());
    CHECK_EQ(item_keys(*db), std::size_t{1});
    CHECK(schemata::verify_schema(*db, model).empty());
    CHECK_EQ(schemata::recorded_fingerprint(*db), model.fingerprint(db->dialect()));
}

inline void a_check_that_cannot_be_asked_on_a_new_column_waits_for_the_backfill(
    const OpenFn& open) {
    // A string default: the rule cannot be put to the rows with it
    // beforehand, so a table with rows is taken to break it.
    auto db = open();
    ac_rows(*db);
    Model model;
    model.add<AcTagged>();

    CHECK_THROWS_AS(schemata::ensure_schema(*db, model), schemata::schema_error);

    schemata::Migration backfill = ac_backfill();
    backfill.statements = {"UPDATE ac_colors SET tag = 'b'"};
    const auto run = schemata::migrate_and_ensure(*db, {backfill}, model);
    CHECK_EQ(run.schema.deferred_checks.size(), std::size_t{1});
    CHECK(run.post_columns.has_value());
    CHECK_EQ(ac_checks(*db), std::size_t{1});
    CHECK(schemata::verify_schema(*db, model).empty());
}

inline void a_kept_check_is_not_held_for_another_reasons_rebuild(const OpenFn& open) {
    // On SQLite a CHECK comes with a rebuild, here destructive because it
    // also drops `legacy`. The CHECK's own probe finds no row breaking it, so
    // under allow_destructive it goes in with the rebuild, not held back;
    // only its own reason decides.
    auto  db = open();
    Model before;
    before.add<AcLegacy>();
    schemata::ensure_schema(*db, before);
    db->execute("INSERT INTO ac_colors (id, kind, legacy) VALUES (1, 1, 0), (2, 7, 0)");

    Model model;
    model.add<AcKept>();
    schemata::DiffOptions options;
    options.hold_back_for_backfill = true;
    options.allow_destructive      = true;
    const auto run = schemata::ensure_schema(*db, model, options);
    CHECK(run.deferred_checks.empty());
    CHECK_EQ(ac_checks(*db), std::size_t{1});
    CHECK(schemata::verify_schema(*db, model).empty());

}

inline void a_breaking_check_waits_under_allow_destructive(const OpenFn& open) {
    // One its rows do break waits, under allow_destructive as well.
    auto  db2 = open();
    Model before;
    before.add<AcLegacy>();
    schemata::DiffOptions options;
    options.hold_back_for_backfill = true;
    options.allow_destructive      = true;
    schemata::ensure_schema(*db2, before);
    db2->execute("INSERT INTO ac_colors (id, kind, legacy) VALUES (1, 1, 0), (2, 7, 0)");
    Model breaking;
    breaking.add<AcAfter>();
    const auto held = schemata::ensure_schema(*db2, breaking, options);
    CHECK_EQ(held.deferred_checks.size(), std::size_t{1});
    CHECK_EQ(ac_checks(*db2), std::size_t{0});
}

// SCH-0058: a numeric literal default on a decimal or double column is a value
// the arriving CHECK can be asked with beforehand.

#define SCH_DEC_STRUCT(NAME)                                                         \
    struct NAME {                                                                    \
        std::int32_t id   = 0;                                                       \
        std::int32_t kind = 0;                                                       \
        double       c    = 0;                                                       \
    };

SCH_DEC_STRUCT(AcDecOne)
SCH_DEC_STRUCT(AcDecTwo)
SCH_DEC_STRUCT(AcDecNeg)
SCH_DEC_STRUCT(AcDecScale)
SCH_DEC_STRUCT(AcDecInt)
SCH_DEC_STRUCT(AcRealOk)
SCH_DEC_STRUCT(AcRealBad)
SCH_DEC_STRUCT(AcDblPin)
SCH_DEC_STRUCT(AcDecBig)
SCH_DEC_STRUCT(AcDecPlus)
SCH_DEC_STRUCT(AcDecNegZero)

struct AcF32 {
    std::int32_t id   = 0;
    std::int32_t kind = 0;
    float        c    = 0;
};

} // namespace sch_test::schema_roundtrip

#define SCH_DEC_MODEL(NAME, DEC, DEFAULT, CHECK1, CHECK2)                            \
    template <>                                                                      \
    struct schemata::Entity<sch_test::schema_roundtrip::NAME> {                      \
        static void describe(EntityBuilder<sch_test::schema_roundtrip::NAME>& e) {   \
            e.table("ac_colors");                                                    \
            SCH_KEY(e, id);                                                          \
            SCH_PROP(e, kind);                                                       \
            SCH_PROP(e, c) DEC.default_sql(DEFAULT);                                 \
            e.check("ck_ac_c_one", CHECK1);                                          \
            e.check("ck_ac_c_two", CHECK2);                                          \
        }                                                                            \
    };

SCH_DEC_MODEL(AcDecOne, .decimal(5, 4), "1.0000", "c BETWEEN 0 AND 1", "c = 1 OR kind = 5")
SCH_DEC_MODEL(AcDecTwo, .decimal(5, 4), "2.0000", "c BETWEEN 0 AND 1", "c = 1 OR kind = 5")
SCH_DEC_MODEL(AcDecNeg, .decimal(5, 2), "-1.5", "c < 0", "c = -1.5 OR kind = 5")
SCH_DEC_MODEL(AcDecScale, .decimal(5, 2), "1.500", "c >= 0", "c = 1.5 OR kind = 5")
SCH_DEC_MODEL(AcDecInt, .decimal(5, 2), "1", "c >= 0", "c = 1 OR kind = 5")
SCH_DEC_MODEL(AcRealOk, , "1.5", "c >= 0", "c = 1.5 OR kind = 5")
SCH_DEC_MODEL(AcRealBad, , "2.5", "c <= 2", "c = 2.5 OR kind = 5")
SCH_DEC_MODEL(AcDblPin, , "0.1", "c >= 0", "c * 3 = 0.3 OR kind = 5")
SCH_DEC_MODEL(AcDecBig, .decimal(5, 4), "123.45", "c >= 0", "c = 123.45 OR kind = 5")
SCH_DEC_MODEL(AcDecPlus, .decimal(5, 2), "+007.50", "c >= 0", "c = 7.5 OR kind = 5")
SCH_DEC_MODEL(AcDecNegZero, .decimal(5, 2), "-0", "c <= 0", "c = 0 OR kind = 5")
SCH_DEC_MODEL(AcF32, , "1.5", "c >= 0", "c = 1.5 OR kind = 5")

namespace sch_test::schema_roundtrip {

template <typename T>
inline void ac_dec_applies(const OpenFn& open) {
    auto db = open();
    ac_rows(*db);
    Model model;
    model.add<T>();
    CHECK_NOTHROW(schemata::ensure_schema(*db, model));
    CHECK_EQ(ac_checks(*db), std::size_t{2});
    CHECK(schemata::verify_schema(*db, model).empty());
}

template <typename T>
inline void ac_dec_refused(const OpenFn& open) {
    auto db = open();
    ac_rows(*db);
    Model model;
    model.add<T>();
    CHECK_THROWS_AS(schemata::ensure_schema(*db, model), schemata::schema_error);
}

inline void a_decimal_default_is_asked_of_the_rows_in_one_run(const OpenFn& open) {
    auto db = open();
    ac_rows(*db);
    Model model;
    model.add<AcDecOne>();
    CHECK_NOTHROW(schemata::ensure_schema(*db, model));
    CHECK_EQ(ac_checks(*db), std::size_t{2});
    CHECK_EQ(count_rows(*db, "SELECT COUNT(*) FROM ac_colors WHERE c = 1"), std::int64_t{3});
    CHECK(schemata::verify_schema(*db, model).empty());
    CHECK_THROWS_AS(db->execute("INSERT INTO ac_colors (id, kind, c) VALUES (9, 1, 0.5)"),
                    std::exception);
    CHECK_THROWS_AS(db->execute("INSERT INTO ac_colors (id, kind, c) VALUES (9, 5, 1.5)"),
                    std::exception);
}

inline void a_decimal_default_that_breaks_a_row_is_refused(const OpenFn& open) {
    auto db = open();
    ac_rows(*db);
    Model model;
    model.add<AcDecTwo>();
    try {
        (void)schemata::ensure_schema(*db, model);
        ::sch_test::fail(__FILE__, __LINE__, "expected the breaking default to be refused");
    } catch (const schemata::schema_error& e) {
        const std::string what = e.what();
        CHECK(what.find("ac_colors") != std::string::npos);
        CHECK(what.find("row") != std::string::npos);
    }
}

inline void a_double_default_is_probed_as_the_double_it_is(const OpenFn& open) {
    // 0.1 * 3 = 0.3 is false for the double 0.1, true for the decimal
    // literal: the probe must not call it true and leave the ADD CHECK to fail.
    ac_dec_refused<AcDblPin>(open);
}

inline void a_decimal_default_over_its_integer_digits_stays_unknowable(const OpenFn& open) {
    ac_dec_refused<AcDecBig>(open);
}

inline void a_float_default_stays_unknowable(const OpenFn& open) {
    ac_dec_refused<AcF32>(open);
}

inline void a_signed_padded_decimal_default_is_asked(const OpenFn& open) {
    ac_dec_applies<AcDecPlus>(open);
}

inline void a_negative_zero_decimal_default_is_asked(const OpenFn& open) {
    ac_dec_applies<AcDecNegZero>(open);
}

inline void a_decimal_default_under_hold_back_is_asked_not_held(const OpenFn& open) {
    schemata::DiffOptions hold;
    hold.hold_back_for_backfill = true;
    {
        auto db = open();
        ac_rows(*db);
        Model model;
        model.add<AcDecOne>();
        const auto run = schemata::ensure_schema(*db, model, hold);
        CHECK(run.deferred_checks.empty());
        CHECK_EQ(ac_checks(*db), std::size_t{2});
    }
}

inline void a_breaking_decimal_default_under_hold_back_is_held(const OpenFn& open) {
    schemata::DiffOptions hold;
    hold.hold_back_for_backfill = true;
    auto db = open();
    ac_rows(*db);
    Model model;
    model.add<AcDecTwo>();
    const auto run = schemata::ensure_schema(*db, model, hold);
    CHECK_EQ(run.deferred_checks.size(), std::size_t{2});
    CHECK_EQ(ac_checks(*db), std::size_t{0});
}

inline void a_negative_decimal_default_is_asked(const OpenFn& open) {
    ac_dec_applies<AcDecNeg>(open);
}

inline void a_decimal_default_over_its_scale_stays_unknowable(const OpenFn& open) {
    ac_dec_refused<AcDecScale>(open);
}

inline void an_integer_default_on_a_decimal_column_is_asked(const OpenFn& open) {
    ac_dec_applies<AcDecInt>(open);
}

inline void a_double_default_is_asked_of_the_rows(const OpenFn& open) {
    ac_dec_applies<AcRealOk>(open);
}

inline void a_double_default_that_breaks_a_row_is_refused(const OpenFn& open) {
    auto db = open();
    ac_rows(*db);
    Model model;
    model.add<AcRealBad>();
    CHECK_THROWS_AS(schemata::ensure_schema(*db, model), schemata::schema_error);
}

// SCH-0063: a quoted plain numeric default is a value the arriving CHECK can be
// asked with, as the bare literal is.

SCH_DEC_STRUCT(AcDecQuoted)
SCH_DEC_STRUCT(AcDecQuotedBad)
SCH_DEC_STRUCT(AcDecQuotedPlus)
SCH_DEC_STRUCT(AcRealQuotedExp)

struct AcBigInt {
    std::int32_t id   = 0;
    std::int32_t kind = 0;
    std::int64_t c    = 0;
};

struct AcMinMaxBad {
    std::int32_t id   = 0;
    std::int32_t kind = 0;
    std::int32_t lo   = 0;
    std::int32_t hi   = 0;
};

struct AcStrQuoted {
    std::int32_t id   = 0;
    std::int32_t kind = 0;
    std::string  c;
};

struct AcMinMax {
    std::int32_t id   = 0;
    std::int32_t kind = 0;
    std::int32_t lo   = 0;
    std::int32_t hi   = 0;
};

} // namespace sch_test::schema_roundtrip

SCH_DEC_MODEL(AcDecQuoted, .decimal(5, 4), "'0'", "c BETWEEN 0 AND 1", "c = 0 OR kind = 5")
SCH_DEC_MODEL(AcDecQuotedBad, .decimal(5, 4), "'2.0000'", "c BETWEEN 0 AND 1", "c = 2 OR kind = 5")
SCH_DEC_MODEL(AcDecQuotedPlus, .decimal(5, 4), "'+0.5'", "c BETWEEN 0 AND 1", "c = 0.5 OR kind = 5")
SCH_DEC_MODEL(AcRealQuotedExp, , "'2.5e0'", "c >= 0", "c = 2.5 OR kind = 5")
SCH_DEC_MODEL(AcBigInt, , "1000000000000000000", "c >= 0", "c = 1000000000000000000 OR kind = 5")

template <>
struct schemata::Entity<sch_test::schema_roundtrip::AcMinMaxBad> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::AcMinMaxBad>& e) {
        e.table("ac_colors");
        SCH_KEY(e, id);
        SCH_PROP(e, kind);
        SCH_PROP(e, lo).default_sql("'10'");
        SCH_PROP(e, hi).default_sql("'0'");
        e.check("ck_ac_lo_hi", "lo <= hi");
    }
};

template <>
struct schemata::Entity<sch_test::schema_roundtrip::AcStrQuoted> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::AcStrQuoted>& e) {
        e.table("ac_colors");
        SCH_KEY(e, id);
        SCH_PROP(e, kind);
        SCH_PROP(e, c).max_length(20).default_sql("'abc'");
        e.check("ck_ac_c_one", "c <> 'zzz'");
        e.check("ck_ac_c_two", "c = 'abc' OR kind = 5");
    }
};

template <>
struct schemata::Entity<sch_test::schema_roundtrip::AcMinMax> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::AcMinMax>& e) {
        e.table("ac_colors");
        SCH_KEY(e, id);
        SCH_PROP(e, kind);
        SCH_PROP(e, lo).default_sql("'0'");
        SCH_PROP(e, hi).default_sql("'10'");
        e.check("ck_ac_lo_hi", "lo <= hi");
    }
};

namespace sch_test::schema_roundtrip {

inline void a_quoted_numeric_default_is_asked_of_the_rows(const OpenFn& open) {
    // No allow_destructive: the probe finds nothing the CHECK would break.
    ac_dec_applies<AcDecQuoted>(open);
}

inline void a_quoted_default_on_two_columns_with_a_check_between_them_applies(
    const OpenFn& open) {
    auto db = open();
    ac_rows(*db);
    Model model;
    model.add<AcMinMax>();
    CHECK_NOTHROW(schemata::ensure_schema(*db, model));
    CHECK_EQ(ac_checks(*db), std::size_t{1});
    CHECK(schemata::verify_schema(*db, model).empty());
    schemata::DiffOptions reread;
    reread.ignore_fingerprint = true;
    const auto again          = schemata::ensure_schema(*db, model, reread);
    CHECK(again.diff.operations.empty());
    CHECK_EQ(again.applied, std::size_t{0});
}

inline void a_quoted_non_numeric_default_stays_unknowable(const OpenFn& open) {
    ac_dec_refused<AcStrQuoted>(open);
}

inline void a_quoted_exponent_default_stays_unknowable(const OpenFn& open) {
    ac_dec_refused<AcRealQuotedExp>(open);
}

template <typename T>
inline void ac_refused_naming_rows(const OpenFn& open) {
    auto db = open();
    ac_rows(*db);
    Model model;
    model.add<T>();
    try {
        (void)schemata::ensure_schema(*db, model);
        ::sch_test::fail(__FILE__, __LINE__, "expected the breaking default to be refused");
    } catch (const schemata::schema_error& e) {
        const std::string what = e.what();
        CHECK(what.find("ac_colors") != std::string::npos);
        CHECK(what.find("row") != std::string::npos);
    }
}

inline void a_quoted_default_that_breaks_a_row_is_refused(const OpenFn& open) {
    ac_refused_naming_rows<AcDecQuotedBad>(open);
}

inline void a_quoted_default_pair_that_breaks_a_row_is_refused(const OpenFn& open) {
    ac_refused_naming_rows<AcMinMaxBad>(open);
}

inline void a_quoted_plus_signed_default_is_asked(const OpenFn& open) {
    ac_dec_applies<AcDecQuotedPlus>(open);
}

inline void an_integer_default_over_18_digits_stays_unknowable(const OpenFn& open) {
    ac_dec_refused<AcBigInt>(open);
}

// SCH-0054: a key into a table another model owns, in the same database.
// Login's model owns uo_accounts; World's owns uo_characters only.

struct UoAccount {
    std::int64_t id = 0;
    std::string  name;
};

struct UoCharacter {
    std::int64_t id         = 0;
    std::int64_t account_id = 0;
    std::string  name;
};

struct UoBadCharacter {
    std::int64_t id = 0;
    std::string  account_name;
};

} // namespace sch_test::schema_roundtrip

template <>
struct schemata::Entity<sch_test::schema_roundtrip::UoAccount> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::UoAccount>& e) {
        e.table("uo_accounts");
        SCH_KEY(e, id);
        SCH_PROP(e, name).max_length(20);
    }
};

template <>
struct schemata::Entity<sch_test::schema_roundtrip::UoCharacter> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::UoCharacter>& e) {
        e.table("uo_characters");
        SCH_KEY(e, id);
        SCH_PROP(e, account_id);
        SCH_PROP(e, name).max_length(20);
        e.references_unowned({"account_id"}, "uo_accounts", {"id"})
            .on_delete(schemata::ReferentialAction::cascade);
    }
};

template <>
struct schemata::Entity<sch_test::schema_roundtrip::UoBadCharacter> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::UoBadCharacter>& e) {
        e.table("uo_bad_characters");
        SCH_KEY(e, id);
        SCH_PROP(e, account_name).max_length(20);
        e.references_unowned({"account_name"}, "uo_accounts", {"name"});
    }
};

namespace sch_test::schema_roundtrip {

inline Model uo_login_model() {
    Model m;
    m.add<UoAccount>();
    return m;
}

inline Model uo_world_model() {
    Model m;
    m.add<UoCharacter>();
    return m;
}

/// The owner's table as the engine stores its definition.
[[nodiscard]] inline std::string uo_accounts_ddl(schemata::driver::Connection& db) {
    if (db.dialect() == schemata::Dialect::sqlite) {
        auto stmt = db.prepare("SELECT sql FROM sqlite_master WHERE name = 'uo_accounts'");
        return stmt->step() ? stmt->get_string(0) : std::string{};
    }
    auto stmt = db.prepare("SHOW CREATE TABLE uo_accounts");
    return stmt->step() ? stmt->get_string(1) : std::string{};
}

[[nodiscard]] inline std::size_t uo_character_keys(schemata::driver::Connection& db) {
    const auto  snapshot = schemata::read_schema(db);
    const auto* table    = snapshot.find("uo_characters");
    return table == nullptr ? std::size_t{99} : table->foreign_keys.size();
}

inline void an_unowned_key_into_an_owners_table_syncs_and_cascades(const OpenFn& open) {
    auto db = open();
    schemata::ensure_schema(*db, uo_login_model());
    db->execute("INSERT INTO uo_accounts (id, name) VALUES (1, 'ann'), (2, 'bob')");
    const auto before = uo_accounts_ddl(*db);
    CHECK(!before.empty());

    const auto world = uo_world_model();
    const auto first = schemata::ensure_schema(*db, world);
    CHECK(first.deferred_foreign_keys.empty());
    CHECK_EQ(uo_character_keys(*db), std::size_t{1});
    CHECK_EQ(uo_accounts_ddl(*db), before);
    CHECK(schemata::verify_schema(*db, world).empty());
    CHECK_EQ(schemata::recorded_fingerprint(*db), world.fingerprint(db->dialect()));

    db->execute("INSERT INTO uo_characters (id, account_id, name) VALUES "
                "(10, 1, 'a1'), (11, 1, 'a2'), (20, 2, 'b1')");
    db->execute("DELETE FROM uo_accounts WHERE id = 1");
    CHECK_EQ(count_rows(*db, "SELECT COUNT(*) FROM uo_characters"), std::int64_t{1});

    // A second run is a no-op, read or not, and the owner's table is never
    // an extra to this model, even when extras are dropped.
    CHECK(schemata::ensure_schema(*db, world).skipped_by_fingerprint);
    schemata::DiffOptions reread;
    reread.ignore_fingerprint = true;
    reread.drop_extra_tables  = true;
    const auto again = schemata::ensure_schema(*db, world, reread);
    CHECK(again.diff.operations.empty());
    CHECK_EQ(again.applied, std::size_t{0});
    CHECK_EQ(uo_accounts_ddl(*db), before);
    CHECK_EQ(count_rows(*db, "SELECT COUNT(*) FROM uo_accounts"), std::int64_t{1});
}

inline void an_unowned_key_waits_for_its_table_and_is_added_later(const OpenFn& open) {
    auto       db    = open();
    const auto world = uo_world_model();

    const auto first = schemata::ensure_schema(*db, world);
    CHECK_EQ(first.deferred_foreign_keys.size(), std::size_t{1});
    if (!first.deferred_foreign_keys.empty()) {
        const auto& key = first.deferred_foreign_keys.front();
        CHECK_EQ(key.table, std::string("uo_characters"));
        CHECK_EQ(key.referenced_table, std::string("uo_accounts"));
        CHECK(key.waits_for_table);
        CHECK(!key.waits_for_seed);
    }
    CHECK(!first.diff.notices.empty());
    CHECK(schemata::read_schema(*db).find("uo_accounts") == nullptr);
    CHECK_EQ(uo_character_keys(*db), std::size_t{0});
    CHECK(schemata::recorded_fingerprint(*db) != world.fingerprint(db->dialect()));

    // Still waiting: the next run defers it again rather than failing.
    CHECK_EQ(schemata::ensure_schema(*db, world).deferred_foreign_keys.size(), std::size_t{1});

    schemata::ensure_schema(*db, uo_login_model());
    const auto second = schemata::ensure_schema(*db, world);
    CHECK(second.deferred_foreign_keys.empty());
    CHECK_EQ(uo_character_keys(*db), std::size_t{1});
    CHECK(schemata::verify_schema(*db, world).empty());
    CHECK_EQ(schemata::recorded_fingerprint(*db), world.fingerprint(db->dialect()));
}

inline void an_unowned_key_onto_columns_that_are_not_a_key_is_refused(const OpenFn& open) {
    auto db = open();
    schemata::ensure_schema(*db, uo_login_model());
    const auto before = uo_accounts_ddl(*db);
    Model      bad;
    bad.add<UoBadCharacter>();
    bool said = false;
    try {
        schemata::ensure_schema(*db, bad);
    } catch (const schemata::schema_error& e) {
        const std::string what = e.what();
        said = what.find("uo_accounts") != std::string::npos &&
               what.find("account_name") != std::string::npos &&
               what.find("(name)") != std::string::npos;
    }
    CHECK(said);
    CHECK(schemata::read_schema(*db).find("uo_bad_characters") == nullptr);
    CHECK_EQ(uo_accounts_ddl(*db), before);
}

inline void an_unowned_key_over_orphaned_rows_is_destructive(const OpenFn& open) {
    auto       db    = open();
    const auto world = uo_world_model();
    schemata::ensure_schema(*db, world);  // deferred: no uo_accounts yet
    db->execute("INSERT INTO uo_characters (id, account_id, name) VALUES (1, 9, 'lost')");
    schemata::ensure_schema(*db, uo_login_model());

    CHECK_THROWS_AS(schemata::ensure_schema(*db, world), schemata::schema_error);
    CHECK_EQ(uo_character_keys(*db), std::size_t{0});
    CHECK_EQ(count_rows(*db, "SELECT COUNT(*) FROM uo_characters"), std::int64_t{1});

    // Once the row has a parent, the key goes in.
    db->execute("INSERT INTO uo_accounts (id, name) VALUES (9, 'found')");
    const auto healed = schemata::ensure_schema(*db, world);
    CHECK(healed.deferred_foreign_keys.empty());
    CHECK_EQ(uo_character_keys(*db), std::size_t{1});
}

} // namespace sch_test::schema_roundtrip

namespace sch_test::schema_roundtrip {

// An owner table with a composite primary key and a unique non-key column.
struct UoSlot {
    std::int64_t realm = 0;
    std::int64_t slot  = 0;
    std::string  code;
};

// Children of it, each declared by a builder chosen at run time.
struct UoSlotChild {
    std::int64_t id    = 0;
    std::int64_t realm = 0;
    std::int64_t slot  = 0;
    std::string  code;
};

/// Which key a UoSlotChild declares; read by its describe().
enum class UoSlotRef { in_order, reversed, unique_code };
inline UoSlotRef& uo_slot_ref() {
    static UoSlotRef ref = UoSlotRef::in_order;
    return ref;
}

} // namespace sch_test::schema_roundtrip

template <>
struct schemata::Entity<sch_test::schema_roundtrip::UoSlot> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::UoSlot>& e) {
        e.table("uo_slots");
        SCH_KEY(e, realm);
        SCH_KEY(e, slot);
        SCH_PROP(e, code).max_length(20).unique();
    }
};

template <>
struct schemata::Entity<sch_test::schema_roundtrip::UoSlotChild> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::UoSlotChild>& e) {
        using sch_test::schema_roundtrip::UoSlotRef;
        e.table("uo_slot_children");
        SCH_KEY(e, id);
        SCH_PROP(e, realm);
        SCH_PROP(e, slot);
        SCH_PROP(e, code).max_length(20);
        switch (sch_test::schema_roundtrip::uo_slot_ref()) {
        case UoSlotRef::in_order:
            e.references_unowned({"realm", "slot"}, "uo_slots", {"realm", "slot"});
            break;
        case UoSlotRef::reversed:
            e.references_unowned({"slot", "realm"}, "uo_slots", {"slot", "realm"});
            break;
        case UoSlotRef::unique_code:
            e.references_unowned({"code"}, "uo_slots", {"code"});
            break;
        }
    }
};

namespace sch_test::schema_roundtrip {

[[nodiscard]] inline Model uo_slot_child_model(UoSlotRef ref) {
    uo_slot_ref() = ref;
    Model m;
    m.add<UoSlotChild>();
    return m;
}

[[nodiscard]] inline std::size_t uo_slot_child_keys(schemata::driver::Connection& db) {
    const auto  snapshot = schemata::read_schema(db);
    const auto* table    = snapshot.find("uo_slot_children");
    return table == nullptr ? std::size_t{99} : table->foreign_keys.size();
}

inline void an_unowned_key_onto_a_composite_or_unique_key_is_matched_per_engine(
    const OpenFn& open) {
    auto db = open();
    {
        Model owner;
        owner.add<UoSlot>();
        schemata::ensure_schema(*db, owner);
    }
    db->execute("INSERT INTO uo_slots (realm, slot, code) VALUES (1, 2, 'x')");

    // The primary key in its own order: every engine takes it.
    CHECK(schemata::ensure_schema(*db, uo_slot_child_model(UoSlotRef::in_order))
              .deferred_foreign_keys.empty());
    CHECK_EQ(uo_slot_child_keys(*db), std::size_t{1});
    db->execute("DROP TABLE uo_slot_children");

    // A unique column that is not the primary key.
    CHECK(schemata::ensure_schema(*db, uo_slot_child_model(UoSlotRef::unique_code))
              .deferred_foreign_keys.empty());
    CHECK_EQ(uo_slot_child_keys(*db), std::size_t{1});
    db->execute("INSERT INTO uo_slot_children (id, realm, slot, code) VALUES (1, 0, 0, 'x')");
    db->execute("DROP TABLE uo_slot_children");

    // The primary key's columns reversed: SQLite matches a set, InnoDB needs
    // the index order and is refused with our message, before any statement.
    const auto reversed = uo_slot_child_model(UoSlotRef::reversed);
    if (db->dialect() == schemata::Dialect::sqlite) {
        schemata::ensure_schema(*db, reversed);
        CHECK_EQ(uo_slot_child_keys(*db), std::size_t{1});
    } else {
        bool said = false;
        try {
            schemata::ensure_schema(*db, reversed);
        } catch (const schemata::schema_error& e) {
            const std::string what = e.what();
            said = what.find("(slot, realm)") != std::string::npos &&
                   what.find("uo_slots") != std::string::npos &&
                   what.find("in that order") != std::string::npos;
        }
        CHECK(said);
        CHECK(schemata::read_schema(*db).find("uo_slot_children") == nullptr);
    }
    uo_slot_ref() = UoSlotRef::in_order;
}

/// A model naming the owner's table in another case: the same table wherever
/// the engine folds table names (SQLite always; a server per its setting).
struct UoCasedCharacter {
    std::int64_t id         = 0;
    std::int64_t account_id = 0;
};

} // namespace sch_test::schema_roundtrip

template <>
struct schemata::Entity<sch_test::schema_roundtrip::UoCasedCharacter> {
    static void describe(EntityBuilder<sch_test::schema_roundtrip::UoCasedCharacter>& e) {
        e.table("uo_cased_characters");
        SCH_KEY(e, id);
        SCH_PROP(e, account_id);
        e.references_unowned({"account_id"}, "UO_Accounts", {"id"});
    }
};

namespace sch_test::schema_roundtrip {

inline void an_unowned_key_finds_its_table_in_another_case(const OpenFn& open) {
    auto db = open();
    schemata::ensure_schema(*db, uo_login_model());
    if (!schemata::read_schema(*db).folds_table_names) {
        return;  // a case-sensitive server: UO_Accounts is another table
    }
    Model cased;
    cased.add<UoCasedCharacter>();
    const auto first = schemata::ensure_schema(*db, cased);
    CHECK(first.deferred_foreign_keys.empty());
    const auto  snapshot = schemata::read_schema(*db);
    const auto* table    = snapshot.find("uo_cased_characters");
    CHECK(table != nullptr && table->foreign_keys.size() == 1);
    CHECK(schemata::verify_schema(*db, cased).empty());
    CHECK(schemata::ensure_schema(*db, cased).skipped_by_fingerprint);
}

inline void migrate_and_ensure_waits_for_an_unowned_table(const OpenFn& open) {
    auto       db    = open();
    const auto world = uo_world_model();
    const std::vector<schemata::Migration> none;

    const auto first = schemata::migrate_and_ensure(*db, none, world);
    CHECK_EQ(first.schema.deferred_foreign_keys.size(), std::size_t{1});
    if (!first.schema.deferred_foreign_keys.empty()) {
        CHECK(first.schema.deferred_foreign_keys.front().waits_for_table);
    }
    // The post-seed pass finds the table still missing and keeps waiting.
    CHECK(first.post_seed.has_value());
    if (first.post_seed) {
        CHECK_EQ(first.post_seed->deferred_foreign_keys.size(), std::size_t{1});
    }
    CHECK_EQ(uo_character_keys(*db), std::size_t{0});

    schemata::ensure_schema(*db, uo_login_model());
    const auto second = schemata::migrate_and_ensure(*db, none, world);
    CHECK(second.schema.deferred_foreign_keys.empty());
    CHECK(!second.post_seed.has_value());
    CHECK_EQ(uo_character_keys(*db), std::size_t{1});
    CHECK_EQ(schemata::recorded_fingerprint(*db), world.fingerprint(db->dialect()));
}

} // namespace sch_test::schema_roundtrip
