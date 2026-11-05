#pragma once

// Ordered migrations against a live database, run identically on every
// engine.
//
// The differ handles everything it can work out from two schemas. Migrations
// are for what it cannot: a rename is indistinguishable from a drop plus an
// add, and a backfill is invisible to it entirely. So what needs proving here
// is the bookkeeping -- that each migration runs exactly once, in order, that
// a migration edited after it ran is caught rather than ignored, and that one
// that died partway can be finished rather than started again.

#include "harness.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <schemata/core/error.h>
#include <schemata/core/hash.h>
#include <schemata/driver/driver.h>
#include <schemata/model/entity.h>
#include <schemata/schema/manage.h>
#include <schemata/schema/migrate.h>
#include <schemata/schema/migration_files.h>
#include <schemata/schema/snapshot.h>
#include <schemata/sql/script.h>

namespace sch_test::migration_roundtrip {

// The pilot's reshape: spawns named their map by text, and now carry its id.
struct RsMap {
    std::int32_t id = 0;
    std::string  name;
};
struct RsSpawnOld {
    std::int32_t id = 0;
    std::string  map_name;
    std::int32_t x = 0;
};
struct RsSpawn {
    std::int32_t id     = 0;
    std::int32_t map_id = 0;
    std::int32_t x      = 0;
};

} // namespace sch_test::migration_roundtrip

template <>
struct schemata::Entity<sch_test::migration_roundtrip::RsMap> {
    static void describe(schemata::EntityBuilder<sch_test::migration_roundtrip::RsMap>& e) {
        e.table("rs_maps");
        SCH_KEY(e, id);
        SCH_PROP(e, name).max_length(40);
    }
};
template <>
struct schemata::Entity<sch_test::migration_roundtrip::RsSpawnOld> {
    static void describe(schemata::EntityBuilder<sch_test::migration_roundtrip::RsSpawnOld>& e) {
        e.table("rs_spawns");
        SCH_KEY(e, id);
        SCH_PROP(e, map_name).max_length(40);
        SCH_PROP(e, x);
    }
};
template <>
struct schemata::Entity<sch_test::migration_roundtrip::RsSpawn> {
    static void describe(schemata::EntityBuilder<sch_test::migration_roundtrip::RsSpawn>& e) {
        e.table("rs_spawns");
        SCH_KEY(e, id);
        SCH_PROP(e, map_id);
        SCH_PROP(e, x);
    }
};

namespace sch_test::migration_roundtrip {

using schemata::Migration;

using OpenFn = std::function<std::unique_ptr<schemata::driver::Connection>()>;

/// Three migrations where the second and third only work if the first ran.
///
/// Ordering is not asserted by reading the history back -- that would pass
/// even if they had all run at once. It is asserted by the SQL failing if
/// they run in any other order.
inline std::vector<Migration> chained() {
    return {
        Migration{"0003_backfill", "give everyone a full name",
                  {"UPDATE people SET full_name = first_name"}},
        Migration{"0001_people", "the table itself",
                  {"CREATE TABLE people (id INTEGER NOT NULL PRIMARY KEY, "
                   "first_name VARCHAR(80) NOT NULL)",
                   "INSERT INTO people (id, first_name) VALUES (1, 'Ada'), (2, 'Grace')"}},
        Migration{"0002_full_name", "the column the differ could not infer",
                  {"ALTER TABLE people ADD COLUMN full_name VARCHAR(160)"}},
    };
}

inline void exec(schemata::driver::Connection& db, std::string_view sql) {
    auto stmt = db.prepare(sql);
    (void)stmt->step();
}

inline std::int64_t scalar(schemata::driver::Connection& db, std::string_view sql) {
    auto stmt = db.prepare(sql);
    return stmt->step() ? stmt->get_int64(0) : -1;
}

inline std::string text(schemata::driver::Connection& db, std::string_view sql) {
    auto stmt = db.prepare(sql);
    return stmt->step() ? stmt->get_string(0) : std::string{};
}

inline bool has_table(schemata::driver::Connection& db, std::string_view name) {
    return schemata::read_schema(db).find(name) != nullptr;
}

/// Whether a table is there at all, including Schemata's own.
///
/// `read_schema` deliberately hides anything under the internal prefix, so
/// asking it about the history table always says no.
inline bool table_is_present(schemata::driver::Connection& db, std::string_view name) {
    try {
        auto stmt = db.prepare(std::string("SELECT 1 FROM ") + std::string(name));
        (void)stmt->step();
        return true;
    } catch (const schemata::database_error&) {
        return false;
    }
}

// ---------------------------------------------------------------------------

inline void migrations_run_in_id_order(const OpenFn& open) {
    auto db = open();

    const auto result = schemata::migrate(*db, chained());
    CHECK_EQ(result.applied.size(), std::size_t{3});
    CHECK_EQ(result.applied[0], std::string("0001_people"));
    CHECK_EQ(result.applied[1], std::string("0002_full_name"));
    CHECK_EQ(result.applied[2], std::string("0003_backfill"));
    CHECK_EQ(result.statements, std::size_t{4});

    // The backfill only has anything to copy if all three ran in order.
    CHECK_EQ(text(*db, "SELECT full_name FROM people WHERE id = 1"), std::string("Ada"));
}

inline void a_second_run_applies_nothing(const OpenFn& open) {
    auto db = open();
    schemata::migrate(*db, chained());

    const auto again = schemata::migrate(*db, chained());
    CHECK(again.applied.empty());
    CHECK_EQ(again.statements, std::size_t{0});

    // And in particular the backfill did not run twice over changed data.
    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM people"), std::int64_t{2});
}

inline void the_history_records_what_ran(const OpenFn& open) {
    auto db = open();
    schemata::migrate(*db, chained());

    const auto history = schemata::applied_migrations(*db);
    CHECK_EQ(history.size(), std::size_t{3});
    CHECK_EQ(history.front().id, std::string("0001_people"));
    CHECK(history.front().complete);
    CHECK_EQ(history.front().steps, std::size_t{2});
    CHECK_EQ(history.front().checksum, schemata::migration_checksum(chained()[1]));

    // A timestamp in the format the whole library uses, not the engine's.
    CHECK_EQ(history.front().applied_at.size(), std::size_t{26});
    CHECK_EQ(history.front().applied_at[4], '-');
}

inline void pending_lists_what_would_run(const OpenFn& open) {
    auto db = open();

    const auto migrations = chained();
    const auto pending    = schemata::pending_migrations(*db, migrations);
    CHECK_EQ(pending.size(), std::size_t{3});
    CHECK_EQ(pending.front(), std::string("0001_people"));
    CHECK_EQ(pending.back(), std::string("0003_backfill"));

    schemata::migrate(*db, migrations);
    CHECK(schemata::pending_migrations(*db, migrations).empty());
}

inline void a_dry_run_changes_nothing(const OpenFn& open) {
    auto db = open();

    const auto planned = schemata::migrate(*db, chained(),
                                           schemata::MigrateOptions{.dry_run = true});
    CHECK_EQ(planned.applied.size(), std::size_t{3});
    CHECK_EQ(planned.statements, std::size_t{0});

    CHECK(!has_table(*db, "people"));
    CHECK(schemata::applied_migrations(*db).empty());
}

inline void an_edited_migration_is_refused(const OpenFn& open) {
    // The database holds what the migration used to say. Nothing will ever
    // apply the difference, so saying nothing would be the worst answer.
    auto db = open();
    schemata::migrate(*db, chained());

    auto edited = chained();
    edited[2].statements.front() = "ALTER TABLE people ADD COLUMN full_name VARCHAR(200)";

    CHECK_THROWS_AS(schemata::migrate(*db, edited), schemata::schema_error);
}

/// The refusal a caller acts on, caught by type and read by field.
inline schemata::migration_history_error refusal_of(schemata::driver::Connection& db,
                                                    const std::vector<Migration>& list,
                                                    const schemata::MigrateOptions& options = {}) {
    try {
        (void)schemata::migrate(db, list, options);
    } catch (const schemata::migration_history_error& e) {
        return e;
    }
    ::sch_test::fail(__FILE__, __LINE__, "expected a migration_history_error");
    return schemata::migration_history_error("", schemata::MigrationRefusal::malformed, {});
}

inline void a_migration_refusal_carries_its_kind_and_migration(const OpenFn& open) {
    using schemata::MigrationRefusal;
    auto db = open();
    schemata::migrate(*db, chained());

    // Edited after it ran: both checksums, and the file it came from.
    auto edited = chained();
    edited[2].statements.front() = "ALTER TABLE people ADD COLUMN full_name VARCHAR(200)";
    edited[2].origin             = "db/migrations/0002_full_name.sql";
    const auto changed = refusal_of(*db, edited);
    CHECK(changed.kind() == MigrationRefusal::changed);
    CHECK_EQ(changed.id(), std::string{"0002_full_name"});
    CHECK_EQ(changed.recorded_checksum(), schemata::migration_checksum(chained()[2]));
    CHECK_EQ(changed.current_checksum(), schemata::migration_checksum(edited[2]));
    CHECK(std::string_view{changed.what()}.find("db/migrations/0002_full_name.sql") !=
          std::string_view::npos);

    // Never run, and sorting before one that has.
    auto late = chained();
    late.push_back(Migration{"0000_early", "", {"SELECT 1"}});
    const auto out_of_order = refusal_of(*db, late);
    CHECK(out_of_order.kind() == MigrationRefusal::out_of_order);
    CHECK_EQ(out_of_order.id(), std::string{"0000_early"});
    CHECK(out_of_order.recorded_checksum().empty());

    // The one that ran, renamed by case.
    auto renamed = chained();
    renamed[1].id = "0001_PEOPLE";
    CHECK(refusal_of(*db, renamed).kind() == MigrationRefusal::case_twin);

    // Two in one list.
    auto doubled = chained();
    doubled.push_back(doubled[0]);
    CHECK(refusal_of(*db, doubled).kind() == MigrationRefusal::duplicate);

    // Still a schema_error, for code that catches that.
    CHECK_THROWS_AS(schemata::migrate(*db, edited), schemata::schema_error);
}

inline void a_partial_edit_is_refused_as_partial(const OpenFn& open) {
    auto db = open();
    if (db->dialect() == schemata::Dialect::sqlite) {
        return;  // a failed run leaves no progress to be partial
    }
    const std::vector<Migration> first{
        Migration{"0001_work", "",
                  {"CREATE TABLE step_one (id INTEGER NOT NULL PRIMARY KEY)",
                   "INSERT INTO absent_table (id) VALUES (1)"}}};
    CHECK_THROWS_AS(schemata::migrate(*db, first), schemata::database_error);

    auto edited = first;
    edited[0].statements[1] = "CREATE TABLE step_two (id INTEGER NOT NULL PRIMARY KEY)";
    const auto partial = refusal_of(*db, edited);
    CHECK(partial.kind() == schemata::MigrationRefusal::partial);
    CHECK_EQ(partial.recorded_checksum(), schemata::migration_checksum(first[0]));
    CHECK_EQ(partial.current_checksum(), schemata::migration_checksum(edited[0]));
}

inline void a_description_is_not_part_of_the_checksum(const OpenFn& open) {
    // Only the statements decide whether a migration has changed, so a
    // comment can be improved after the fact without an argument about it.
    auto db = open();
    schemata::migrate(*db, chained());

    auto reworded = chained();
    reworded[2].description = "the column the differ could never have inferred";

    CHECK_NOTHROW(schemata::migrate(*db, reworded));
}

inline void an_edited_migration_can_be_accepted_deliberately(const OpenFn& open) {
    auto db = open();
    schemata::migrate(*db, chained());

    auto edited = chained();
    edited[2].statements.front() = "ALTER TABLE people ADD COLUMN full_name VARCHAR(200)";

    const auto result = schemata::migrate(
        *db, edited, schemata::MigrateOptions{.allow_changed = true});

    // Accepted, but not re-run: it already finished, and running it again
    // would be a different thing entirely from forgiving the edit.
    CHECK(result.applied.empty());
    CHECK_EQ(result.statements, std::size_t{0});

    // And the record now says what the source says, so the next run is quiet
    // without needing the opt-in again.
    CHECK_NOTHROW(schemata::migrate(*db, edited));
}

inline void a_named_changed_migration_is_re_recorded_not_re_run(const OpenFn& open) {
    auto db = open();
    schemata::migrate(*db, chained());
    CHECK_EQ(text(*db, "SELECT full_name FROM people WHERE id = 1"), std::string{"Ada"});

    // The backfill is edited so that, were it run again, the rows would change.
    auto edited = chained();
    edited[0].statements.front() = "UPDATE people SET full_name = 'rewritten'";

    schemata::MigrateOptions accept;
    accept.accept_changed = {"0003_backfill"};
    const auto result = schemata::migrate(*db, edited, accept);

    CHECK(result.applied.empty());
    CHECK_EQ(result.statements, std::size_t{0});
    CHECK_EQ(text(*db, "SELECT full_name FROM people WHERE id = 1"), std::string{"Ada"});

    // Progress is kept and the record now says what the source says, so the
    // next run is clean without the option.
    for (const auto& record : schemata::applied_migrations(*db)) {
        CHECK(record.complete);
    }
    CHECK_NOTHROW(schemata::migrate(*db, edited));
    CHECK(schemata::pending_migrations(*db, edited).empty());
    CHECK_EQ(text(*db, "SELECT full_name FROM people WHERE id = 1"), std::string{"Ada"});
}

inline void a_changed_migration_not_named_is_still_refused(const OpenFn& open) {
    auto db = open();
    schemata::migrate(*db, chained());

    auto edited = chained();
    edited[0].statements.front() = "UPDATE people SET full_name = 'rewritten'";
    edited[2].statements.front() = "ALTER TABLE people ADD COLUMN full_name VARCHAR(200)";

    schemata::MigrateOptions accept;
    accept.accept_changed = {"0003_backfill"};
    try {
        (void)schemata::migrate(*db, edited, accept);
        CHECK(false);
    } catch (const schemata::migration_history_error& e) {
        CHECK(e.kind() == schemata::MigrationRefusal::changed);
        CHECK_EQ(e.id(), std::string{"0002_full_name"});
    }

    // Nothing was accepted by the refused call: both still differ.
    CHECK_THROWS_AS(schemata::migrate(*db, edited), schemata::migration_history_error);

    // Naming both accepts both.
    accept.accept_changed = {"0003_backfill", "0002_full_name"};
    CHECK_NOTHROW(schemata::migrate(*db, edited, accept));
    CHECK_NOTHROW(schemata::migrate(*db, edited));
}

inline void an_unchanged_or_unknown_accepted_id_is_refused(const OpenFn& open) {
    auto db = open();
    schemata::migrate(*db, chained());

    auto edited = chained();
    edited[0].statements.front() = "UPDATE people SET full_name = 'rewritten'";

    // Each is refused as `malformed`, naming the listed id.
    const auto refused_as_malformed = [&](const std::vector<Migration>&   list,
                                          const schemata::MigrateOptions& options,
                                          const std::string&              id) {
        try {
            (void)schemata::migrate(*db, list, options);
            CHECK(false);
        } catch (const schemata::migration_history_error& e) {
            CHECK(e.kind() == schemata::MigrationRefusal::malformed);
            CHECK_EQ(e.id(), id);
        }
    };

    // Unchanged: the id of a migration that did not change.
    schemata::MigrateOptions accept;
    accept.accept_changed = {"0001_people"};
    refused_as_malformed(edited, accept, "0001_people");

    // Unchanged alongside a valid one: still refused, and nothing recorded.
    accept.accept_changed = {"0003_backfill", "0001_people"};
    refused_as_malformed(edited, accept, "0001_people");
    CHECK_THROWS_AS(schemata::migrate(*db, edited), schemata::migration_history_error);

    // Not in the list.
    accept.accept_changed = {"0099_typo"};
    refused_as_malformed(edited, accept, "0099_typo");

    // In the list but never run.
    auto more = edited;
    more.push_back(Migration{"0004_new", "", {"CREATE TABLE later (id INTEGER NOT NULL)"}});
    accept.accept_changed = {"0004_new"};
    refused_as_malformed(more, accept, "0004_new");
    CHECK(!has_table(*db, "later"));

    // A dry run refuses the same.
    accept.dry_run        = true;
    accept.accept_changed = {"0099_typo"};
    refused_as_malformed(edited, accept, "0099_typo");

    // A dry run with a valid id accepts nothing and changes nothing.
    accept.accept_changed = {"0003_backfill"};
    CHECK_NOTHROW(schemata::migrate(*db, edited, accept));
    CHECK_THROWS_AS(schemata::migrate(*db, edited), schemata::migration_history_error);
}

inline void migrate_and_ensure_accepts_a_named_change_once(const OpenFn& open) {
    auto db = open();
    const schemata::Model model;  // no tables of its own; the migrations build theirs
    schemata::StartupOptions options;

    (void)schemata::migrate_and_ensure(*db, chained(), model, options);

    auto edited = chained();
    edited[0].statements.front() = "UPDATE people SET full_name = 'rewritten'";

    options.migrate.accept_changed = {"0003_backfill"};
    CHECK_NOTHROW(schemata::migrate_and_ensure(*db, edited, model, options));
    CHECK_EQ(text(*db, "SELECT full_name FROM people WHERE id = 1"), std::string{"Ada"});

    // The first pass re-recorded it, so the same options now name an id that
    // has not changed: refused as stale. The caller drops the id.
    try {
        (void)schemata::migrate_and_ensure(*db, edited, model, options);
        CHECK(false);
    } catch (const schemata::migration_history_error& e) {
        CHECK(e.kind() == schemata::MigrationRefusal::malformed);
        CHECK_EQ(e.id(), std::string{"0003_backfill"});
    }

    options.migrate.accept_changed.clear();
    CHECK_NOTHROW(schemata::migrate_and_ensure(*db, edited, model, options));
}

inline void allow_changed_with_a_listed_partial_id_restarts_it(const OpenFn& open) {
    auto db = open();
    if (db->dialect() == schemata::Dialect::sqlite) {
        return;  // a failed run leaves no record, so nothing is partial
    }

    const std::vector<Migration> first{
        Migration{"0001_work", "",
                  {"CREATE TABLE scratch_a (id INTEGER NOT NULL PRIMARY KEY)",
                   "INSERT INTO absent_table (id) VALUES (1)"}}};
    CHECK_THROWS_AS(schemata::migrate(*db, first), schemata::database_error);

    const std::vector<Migration> edited{
        Migration{"0001_work", "",
                  {"CREATE TABLE IF NOT EXISTS scratch_a (id INTEGER NOT NULL PRIMARY KEY)",
                   "CREATE TABLE scratch_b (id INTEGER NOT NULL PRIMARY KEY)"}}};

    // Listed alone it is refused; with allow_changed the restart is explicit.
    schemata::MigrateOptions both;
    both.allow_changed    = true;
    both.accept_changed   = {"0001_work"};
    const auto result     = schemata::migrate(*db, edited, both);
    CHECK_EQ(result.applied.size(), std::size_t{1});
    CHECK(has_table(*db, "scratch_b"));
    CHECK(schemata::applied_migrations(*db).front().complete);
}

inline void allow_changed_does_not_excuse_an_unchanged_listed_id(const OpenFn& open) {
    auto db = open();
    if (db->dialect() == schemata::Dialect::sqlite) {
        return;  // the other engines' suites cover the combination
    }
    schemata::migrate(*db, chained());

    auto edited = chained();
    edited[0].statements.front() = "UPDATE people SET full_name = 'rewritten'";

    schemata::MigrateOptions both;
    both.allow_changed  = true;
    both.accept_changed = {"0001_people"};  // unchanged
    try {
        (void)schemata::migrate(*db, edited, both);
        CHECK(false);
    } catch (const schemata::migration_history_error& e) {
        CHECK(e.kind() == schemata::MigrationRefusal::malformed);
        CHECK_EQ(e.id(), std::string{"0001_people"});
    }
    // Refused before anything was written: the change is still unaccepted.
    CHECK_THROWS_AS(schemata::migrate(*db, edited), schemata::migration_history_error);
}

inline void an_unfinished_migration_without_progress_is_not_accepted_by_name(const OpenFn& open) {
    auto db = open();
    if (db->dialect() == schemata::Dialect::sqlite) {
        return;  // a failed run leaves no record at all
    }

    // Fails on its first statement, after the record exists: steps = 0.
    const std::vector<Migration> first{
        Migration{"0001_work", "",
                  {"INSERT INTO absent_table (id) VALUES (1)",
                   "CREATE TABLE scratch_a (id INTEGER NOT NULL PRIMARY KEY)"}}};
    CHECK_THROWS_AS(schemata::migrate(*db, first), schemata::database_error);
    const auto recorded = schemata::applied_migrations(*db);
    if (recorded.size() != 1 || recorded.front().steps != 0 || recorded.front().complete) {
        CHECK(false);  // the setup did not leave an unfinished record with no progress
        return;
    }

    const std::vector<Migration> edited{
        Migration{"0001_work", "",
                  {"CREATE TABLE scratch_a (id INTEGER NOT NULL PRIMARY KEY)"}}};

    schemata::MigrateOptions accept;
    accept.accept_changed = {"0001_work"};
    try {
        (void)schemata::migrate(*db, edited, accept);
        CHECK(false);
    } catch (const schemata::migration_history_error& e) {
        CHECK(e.kind() == schemata::MigrationRefusal::malformed);
        CHECK_EQ(e.id(), std::string{"0001_work"});
    }

    // Unlisted, it simply runs as its new version.
    CHECK_NOTHROW(schemata::migrate(*db, edited));
    CHECK(has_table(*db, "scratch_a"));
}

inline void a_partial_migration_is_not_accepted_by_name(const OpenFn& open) {
    auto db = open();
    if (db->dialect() == schemata::Dialect::sqlite) {
        return;  // a failed run leaves no record, so nothing is partial
    }

    const std::vector<Migration> first{
        Migration{"0001_work", "",
                  {"CREATE TABLE scratch_a (id INTEGER NOT NULL PRIMARY KEY)",
                   "INSERT INTO absent_table (id) VALUES (1)"}}};
    CHECK_THROWS_AS(schemata::migrate(*db, first), schemata::database_error);

    const std::vector<Migration> edited{
        Migration{"0001_work", "",
                  {"CREATE TABLE scratch_a (id INTEGER NOT NULL PRIMARY KEY)",
                   "CREATE TABLE scratch_b (id INTEGER NOT NULL PRIMARY KEY)"}}};

    schemata::MigrateOptions accept;
    accept.accept_changed = {"0001_work"};
    try {
        (void)schemata::migrate(*db, edited, accept);
        CHECK(false);
    } catch (const schemata::migration_history_error& e) {
        CHECK(e.kind() == schemata::MigrationRefusal::partial);
    }
    CHECK(!has_table(*db, "scratch_b"));

    const auto recorded = schemata::applied_migrations(*db);
    CHECK_EQ(recorded.size(), std::size_t{1});
    if (!recorded.empty()) {
        CHECK(!recorded.front().complete);
        CHECK_EQ(recorded.front().steps, std::size_t{1});
    }
}

inline void two_migrations_with_one_id_are_refused(const OpenFn& open) {
    auto db = open();

    std::vector<Migration> clashing{
        Migration{"0001_people", "", {"CREATE TABLE a (id INTEGER NOT NULL PRIMARY KEY)"}},
        Migration{"0001_people", "", {"CREATE TABLE b (id INTEGER NOT NULL PRIMARY KEY)"}},
    };

    CHECK_THROWS_AS(schemata::migrate(*db, clashing), schemata::schema_error);

    // Refused before anything ran, not halfway through.
    CHECK(!has_table(*db, "a"));
    CHECK(schemata::applied_migrations(*db).empty());
}

inline void a_migration_without_an_id_is_refused(const OpenFn& open) {
    auto db = open();

    std::vector<Migration> nameless{
        Migration{"", "", {"CREATE TABLE a (id INTEGER NOT NULL PRIMARY KEY)"}}};

    CHECK_THROWS_AS(schemata::migrate(*db, nameless), schemata::schema_error);
    CHECK(!has_table(*db, "a"));
}

inline void a_migration_that_fails_partway_can_be_finished(const OpenFn& open) {
    // The engines diverge on what a failure leaves behind, and the divergence
    // is the point rather than an accident: SQLite runs the whole call in one
    // transaction so a failure undoes every trace of it, while the MySQL
    // family cannot, because DDL there commits as it goes. What is asserted
    // on both is the part that has to hold either way -- the migration is
    // still pending, and running it again finishes the job without doing
    // anything twice.
    auto db = open();
    const bool atomic = db->dialect() == schemata::Dialect::sqlite;

    const std::vector<Migration> risky{
        Migration{"0001_risky", "",
                  {"CREATE TABLE first_step (id INTEGER NOT NULL PRIMARY KEY)",
                   "INSERT INTO absent_table (id) VALUES (1)",
                   "CREATE TABLE last_step (id INTEGER NOT NULL PRIMARY KEY)"}}};

    CHECK_THROWS_AS(schemata::migrate(*db, risky), schemata::database_error);

    const auto history = schemata::applied_migrations(*db);
    if (atomic) {
        // Rolled all the way back: no history row, and the table the first
        // statement created is gone with it.
        CHECK_EQ(history.size(), std::size_t{0});
        CHECK(!has_table(*db, "first_step"));
    } else {
        CHECK_EQ(history.size(), std::size_t{1});
        CHECK(!history.front().complete);
        CHECK(has_table(*db, "first_step"));
    }
    CHECK(!has_table(*db, "last_step"));

    // Give the failing statement something to work with and run the very same
    // list again: no edit, so the checksum still matches and it picks up from
    // wherever it actually got to.
    exec(*db, "CREATE TABLE absent_table (id INTEGER NOT NULL PRIMARY KEY)");
    CHECK_NOTHROW(schemata::migrate(*db, risky));

    CHECK(has_table(*db, "first_step"));
    CHECK(has_table(*db, "last_step"));
    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM absent_table"), std::int64_t{1});

    const auto finished = schemata::applied_migrations(*db);
    CHECK_EQ(finished.size(), std::size_t{1});
    CHECK(finished.front().complete);
}

inline void a_migration_edited_after_it_failed_is_refused(const OpenFn& open) {
    // Statement 2 of the version the database got through is not necessarily
    // statement 2 of this one, so resuming would be a guess.
    //
    // Only reachable where a failure can leave progress behind. On SQLite the
    // failed call rolled itself back entirely, so there is no partial state
    // for an edit to contradict and the edited list is simply a migration
    // that has never run.
    auto db = open();

    const std::vector<Migration> risky{
        Migration{"0001_risky", "",
                  {"CREATE TABLE first_step (id INTEGER NOT NULL PRIMARY KEY)",
                   "INSERT INTO absent_table (id) VALUES (1)"}}};
    CHECK_THROWS_AS(schemata::migrate(*db, risky), schemata::database_error);

    const std::vector<Migration> edited{
        Migration{"0001_risky", "",
                  {"CREATE TABLE first_step (id INTEGER NOT NULL PRIMARY KEY)",
                   "CREATE TABLE second_step (id INTEGER NOT NULL PRIMARY KEY)"}}};

    if (db->dialect() == schemata::Dialect::sqlite) {
        CHECK_NOTHROW(schemata::migrate(*db, edited));
        CHECK(has_table(*db, "second_step"));
        return;
    }

    CHECK_THROWS_AS(schemata::migrate(*db, edited), schemata::schema_error);
}

inline void a_restarted_migration_forgets_its_old_progress(const OpenFn& open) {
    // The bug this pins lost a backfill silently and left the history looking
    // perfectly clean.
    //
    // A migration stops partway, so its record holds a step count measured
    // against that version. The author rewrites it and runs with
    // allow_changed, which used to update the checksum and leave the count
    // alone. On the *next* run the checksum matches, so the count is honoured
    // as resume progress -- against a statement list where it means nothing
    // -- and that many statements are skipped, never having run. The
    // migration is then marked complete and nothing will ever apply them.
    auto db = open();
    if (db->dialect() == schemata::Dialect::sqlite) {
        // Nothing to restart from: a failed run on SQLite leaves no record at
        // all, which is the stronger guarantee rather than a gap in coverage.
        return;
    }

    exec(*db, "CREATE TABLE ledger (n INTEGER NOT NULL)");

    // Run 1: stops on the second statement, recording steps = 1.
    const std::vector<Migration> first{
        Migration{"0001_work", "",
                  {"CREATE TABLE scratch_a (id INTEGER NOT NULL PRIMARY KEY)",
                   "INSERT INTO absent_table (id) VALUES (1)"}}};
    CHECK_THROWS_AS(schemata::migrate(*db, first), schemata::database_error);
    // Counted before the record is read: a run that failed for some other
    // reason leaves no record, and reading one that is not there would take
    // the whole suite down instead of failing this test.
    auto recorded = schemata::applied_migrations(*db);
    CHECK_EQ(recorded.size(), std::size_t{1});
    if (recorded.empty()) {
        return;
    }
    CHECK_EQ(recorded.front().steps, std::size_t{1});

    // Run 2: rewritten so its first statement is the backfill that must not
    // be skipped. It still fails, on its own third statement. The DDL in the
    // middle keeps it on the per-statement path: a migration of rows alone
    // would run as one transaction and leave no progress to restart from.
    const std::vector<Migration> rewritten{
        Migration{"0001_work", "",
                  {"INSERT INTO ledger (n) VALUES (7)",
                   "CREATE TABLE scratch_b (id INTEGER NOT NULL PRIMARY KEY)",
                   "INSERT INTO absent_table (id) VALUES (1)"}}};

    schemata::MigrateOptions changed;
    changed.allow_changed = true;
    CHECK_THROWS_AS(schemata::migrate(*db, rewritten, changed),
                    schemata::database_error);

    // The backfill ran once, and the recorded progress counts *this* version.
    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM ledger"), std::int64_t{1});
    recorded = schemata::applied_migrations(*db);
    CHECK_EQ(recorded.size(), std::size_t{1});
    if (recorded.empty()) {
        return;
    }
    CHECK_EQ(recorded.front().steps, std::size_t{2});

    // Run 3: fix what statement 3 needed and run the same list again, with no
    // edit. It must resume at statement 3 and not re-run the backfill.
    exec(*db, "CREATE TABLE absent_table (id INTEGER NOT NULL PRIMARY KEY)");
    CHECK_NOTHROW(schemata::migrate(*db, rewritten));

    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM ledger"), std::int64_t{1});
    const auto finished = schemata::applied_migrations(*db);
    CHECK_EQ(finished.front().steps, std::size_t{3});
    CHECK(finished.front().complete);
}

inline void a_data_only_migration_fails_as_a_whole(const OpenFn& open) {
    // A seed of rows alone, failing on its last statement. Every engine keeps
    // none of it: SQLite because the whole run is one transaction, the MySQL
    // family because a migration with nothing but data statements runs as
    // one. What the pilot hit without this was a seed stopped at statement
    // 150 of 260 and a world half-written.
    auto db = open();
    exec(*db, "CREATE TABLE seeded (id INTEGER NOT NULL PRIMARY KEY, name VARCHAR(40))");

    const std::vector<Migration> seed{
        Migration{"0001_seed", "",
                  {"INSERT INTO seeded (id, name) VALUES (1, 'a')",
                   "UPDATE seeded SET name = 'b' WHERE id = 1",
                   "INSERT INTO seeded (id, name) VALUES (2, 'c')",
                   "INSERT INTO absent_table (id) VALUES (1)"}}};

    CHECK_THROWS_AS(schemata::migrate(*db, seed), schemata::database_error);
    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM seeded"), std::int64_t{0});
    CHECK(!db->in_transaction());

    const auto history = schemata::applied_migrations(*db);
    if (db->dialect() == schemata::Dialect::sqlite) {
        CHECK_EQ(history.size(), std::size_t{0});
    } else {
        // The row saying it was started stays; the progress it records does
        // not move past what committed, which is nothing.
        CHECK_EQ(history.size(), std::size_t{1});
        CHECK_EQ(history.front().steps, std::size_t{0});
        CHECK(!history.front().complete);
    }

    // Fixed, the same list runs from its first statement and applies each
    // row once.
    exec(*db, "CREATE TABLE absent_table (id INTEGER NOT NULL PRIMARY KEY)");
    CHECK_NOTHROW(schemata::migrate(*db, seed));
    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM seeded"), std::int64_t{2});
    CHECK_EQ(text(*db, "SELECT name FROM seeded WHERE id = 1"), std::string{"b"});
    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM absent_table"), std::int64_t{1});

    const auto finished = schemata::applied_migrations(*db);
    CHECK_EQ(finished.size(), std::size_t{1});
    CHECK_EQ(finished.front().steps, std::size_t{4});
    CHECK(finished.front().complete);
}

inline void a_split_seed_script_migrates_as_one_transaction(const OpenFn& open) {
    // The pilot's shape: a seed file, split by split_script() and handed to
    // migrate() as one migration. The comments ride along in front of their
    // statements, which leaves each one still a data statement, so the whole
    // seed commits or none of it does.
    auto db = open();
    exec(*db, "CREATE TABLE seeded (id INTEGER NOT NULL PRIMARY KEY, name VARCHAR(40))");

    const std::string script = "-- items; the first two\n"
                               "INSERT INTO seeded VALUES (1, 'a;b');\n"
                               "/* the second */ INSERT INTO seeded VALUES (2, 'it''s');\n"
                               "INSERT INTO absent_table VALUES (1);\n";

    const std::vector<Migration> seed{
        Migration{"0001_seed", "", schemata::split_script(script, db->dialect())}};
    CHECK_EQ(seed.front().statements.size(), std::size_t{3});

    CHECK_THROWS_AS(schemata::migrate(*db, seed), schemata::database_error);
    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM seeded"), std::int64_t{0});

    exec(*db, "CREATE TABLE absent_table (id INTEGER NOT NULL PRIMARY KEY)");
    CHECK_NOTHROW(schemata::migrate(*db, seed));
    CHECK_EQ(text(*db, "SELECT name FROM seeded WHERE id = 1"), std::string{"a;b"});
    CHECK_EQ(text(*db, "SELECT name FROM seeded WHERE id = 2"), std::string{"it's"});
}

inline void a_split_body_migrates_as_one_statement(const OpenFn& open) {
    // A trigger or procedure comes out of split_script() whole, semicolons
    // and all, and migrate() has to take it as the one statement it is.
    auto db = open();
    exec(*db, "CREATE TABLE bodies (x INTEGER NOT NULL PRIMARY KEY, y INTEGER)");

    const std::string script =
        db->dialect() == schemata::Dialect::sqlite
            ? "CREATE TRIGGER bodies_mark AFTER INSERT ON bodies BEGIN\n"
              "  UPDATE bodies SET y = CASE WHEN new.x > 1 THEN 1 ELSE 0 END WHERE x = new.x;\n"
              "  UPDATE bodies SET y = y + 10 WHERE x = new.x;\n"
              "END;\n"
              "INSERT INTO bodies (x) VALUES (2);\n"
            : "DELIMITER $$\n"
              "CREATE PROCEDURE bodies_fill(n INT) BEGIN\n"
              "  IF n > 1 THEN\n"
              "    INSERT INTO bodies (x, y) VALUES (n, CASE WHEN n > 1 THEN 1 ELSE 0 END);\n"
              "  END IF;\n"
              "  UPDATE bodies SET y = y + 10 WHERE x = n;\n"
              "END$$\n"
              "DELIMITER ;\n"
              "CALL bodies_fill(2);\n";

    const std::vector<Migration> list{
        Migration{"0001_bodies", "", schemata::split_script(script, db->dialect())}};
    CHECK_EQ(list.front().statements.size(), std::size_t{2});
    CHECK_NOTHROW(schemata::migrate(*db, list));
    CHECK_EQ(scalar(*db, "SELECT y FROM bodies WHERE x = 2"), std::int64_t{11});

    // Still refused: two statements where no body holds them together.
    const std::vector<Migration> two{
        Migration{"0002_two", "",
                  {"CREATE TABLE b1 (id INTEGER NOT NULL PRIMARY KEY); "
                   "CREATE TABLE b2 (id INTEGER NOT NULL PRIMARY KEY)"}}};
    CHECK_THROWS_AS(schemata::migrate(*db, two), schemata::schema_error);
}

inline void a_failed_data_only_migration_can_be_corrected(const OpenFn& open) {
    // The usual recovery: fix the bad statement in the seed and run again.
    // Nothing of it was recorded as run, so no allow_changed is needed, and
    // every engine agrees.
    auto db = open();
    exec(*db, "CREATE TABLE seeded (id INTEGER NOT NULL PRIMARY KEY)");

    const std::vector<Migration> bad{
        Migration{"0001_seed", "",
                  {"INSERT INTO seeded (id) VALUES (1)", "INSERT INTO seedd (id) VALUES (2)"}}};
    CHECK_THROWS_AS(schemata::migrate(*db, bad), schemata::database_error);

    const std::vector<Migration> fixed{
        Migration{"0001_seed", "",
                  {"INSERT INTO seeded (id) VALUES (1)", "INSERT INTO seeded (id) VALUES (2)"}}};
    CHECK_NOTHROW(schemata::migrate(*db, fixed));
    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM seeded"), std::int64_t{2});

    const auto history = schemata::applied_migrations(*db);
    CHECK_EQ(history.size(), std::size_t{1});
    CHECK(history.front().complete);
    CHECK_EQ(history.front().checksum, schemata::migration_checksum(fixed.front()));
}

/// The reshape as a before_schema migration, and a seed that sorts before it
/// as an after_schema one.
inline std::vector<Migration> reshape_list(schemata::Dialect dialect) {
    using schemata::MigrationPhase;
    Migration reshape{"0004_spawn_map_id", "map_name -> map_id", {}};
    reshape.phase = MigrationPhase::before_schema;
    if (dialect == schemata::Dialect::sqlite) {
        // A rebuild by hand, which every SQLite back to 3.34 can do, in the
        // transaction migrate() runs the whole call in.
        reshape.statements = {
            "CREATE TABLE rs_spawns_new (id INTEGER NOT NULL PRIMARY KEY, "
            "map_id INTEGER NOT NULL, x INTEGER NOT NULL)",
            "INSERT INTO rs_spawns_new (id, map_id, x) SELECT s.id, m.id, s.x "
            "FROM rs_spawns s JOIN rs_maps m ON m.name = s.map_name",
            "DROP TABLE rs_spawns",
            "ALTER TABLE rs_spawns_new RENAME TO rs_spawns"};
    } else {
        reshape.statements = {
            "ALTER TABLE rs_spawns ADD COLUMN map_id INT NULL AFTER id",
            "UPDATE rs_spawns s JOIN rs_maps m ON m.name = s.map_name SET s.map_id = m.id",
            "ALTER TABLE rs_spawns MODIFY map_id INT NOT NULL",
            "ALTER TABLE rs_spawns DROP COLUMN map_name"};
    }

    Migration seed{"0003_seed_maps", "", {"INSERT INTO rs_maps (id, name) VALUES (3, 'middleland')"}};
    seed.phase = MigrationPhase::after_schema;
    return {seed, reshape};
}

/// The phased startup: before_schema, the schema, after_schema.
inline schemata::MigrateResult start_up(schemata::driver::Connection& db,
                                        const std::vector<Migration>& list,
                                        const schemata::Model& model,
                                        std::vector<std::string>& seeded) {
    schemata::MigrateOptions before;
    before.phase      = schemata::MigrationPhase::before_schema;
    const auto result = schemata::migrate(db, list, before);
    (void)schemata::ensure_schema(db, model);
    schemata::MigrateOptions after;
    after.phase = schemata::MigrationPhase::after_schema;
    seeded      = schemata::migrate(db, list, after).applied;
    return result;
}

inline void a_reshape_runs_before_the_schema_and_keeps_its_rows(const OpenFn& open) {
    auto db = open();

    schemata::Model old_model;
    old_model.add<RsMap>().add<RsSpawnOld>();
    (void)schemata::ensure_schema(*db, old_model);
    exec(*db, "INSERT INTO rs_maps (id, name) VALUES (1, 'aresden'), (2, 'elvine')");
    exec(*db, "INSERT INTO rs_spawns (id, map_name, x) VALUES (10, 'elvine', 5), "
              "(11, 'aresden', 7)");

    schemata::Model model;
    model.add<RsMap>().add<RsSpawn>();
    const auto list = reshape_list(db->dialect());

    std::vector<std::string> seeded;
    const auto before = start_up(*db, list, model, seeded);
    CHECK(before.applied == std::vector<std::string>{"0004_spawn_map_id"});
    CHECK(before.inert.empty());
    CHECK(seeded == std::vector<std::string>{"0003_seed_maps"});

    CHECK_EQ(scalar(*db, "SELECT map_id FROM rs_spawns WHERE id = 10"), std::int64_t{2});
    CHECK_EQ(scalar(*db, "SELECT map_id FROM rs_spawns WHERE id = 11"), std::int64_t{1});
    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM rs_maps"), std::int64_t{3});
    const auto drift = schemata::verify_schema(*db, model);
    if (!drift.empty()) {
        ::sch_test::fail(__FILE__, __LINE__, "unexpected drift: " + drift.report());
    }

    // The next start does nothing in either pass.
    CHECK(start_up(*db, list, model, seeded).applied.empty());
    CHECK(seeded.empty());
}

inline void a_reshape_is_recorded_but_inert_on_a_new_database(const OpenFn& open) {
    auto db = open();
    // A session's temporary table says nothing about the schema; MariaDB 11.2
    // and later list it in information_schema all the same.
    exec(*db, "CREATE TEMPORARY TABLE rs_scratch (id INTEGER)");

    schemata::Model model;
    model.add<RsMap>().add<RsSpawn>();
    const auto list = reshape_list(db->dialect());

    std::vector<std::string> seeded;
    const auto before = start_up(*db, list, model, seeded);
    CHECK(before.applied.empty());
    CHECK(before.inert == std::vector<std::string>{"0004_spawn_map_id"});
    CHECK(seeded == std::vector<std::string>{"0003_seed_maps"});
    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM rs_maps"), std::int64_t{1});
    CHECK(schemata::verify_schema(*db, model).empty());

    const auto history = schemata::applied_migrations(*db);
    CHECK_EQ(history.size(), std::size_t{2});
    for (const auto& record : history) {
        CHECK(record.complete);
    }
    CHECK_EQ(history.back().id, std::string{"0004_spawn_map_id"});
    CHECK_EQ(history.back().steps, std::size_t{0});

    // A migration of no phase still runs on a new database, as it always did.
    const auto plain = schemata::migrate(
        *db, {Migration{"0005_plain", "", {"INSERT INTO rs_maps (id, name) VALUES (4, 'x')"}}});
    CHECK_EQ(plain.applied.size(), std::size_t{1});
}

/// A list that builds the old shape itself, then reshapes it: by the time the
/// reshape comes round the database is no longer new, and the rows are
/// carried as on an upgrade rather than left for the schema to drop.
inline void a_list_that_builds_the_old_shape_still_carries_it(const OpenFn& open) {
    auto db = open();
    auto list = reshape_list(db->dialect());
    list.push_back(Migration{"0001_old_shape", "", {
        "CREATE TABLE rs_maps (id INTEGER NOT NULL PRIMARY KEY, name VARCHAR(40) NOT NULL)",
        "CREATE TABLE rs_spawns (id INTEGER NOT NULL PRIMARY KEY, "
        "map_name VARCHAR(40) NOT NULL, x INTEGER NOT NULL)"}});
    list.push_back(Migration{"0002_old_rows", "", {
        "INSERT INTO rs_maps (id, name) VALUES (1, 'aresden'), (2, 'elvine')",
        "INSERT INTO rs_spawns (id, map_name, x) VALUES (10, 'elvine', 5)"}});

    schemata::MigrateOptions before;
    before.phase      = schemata::MigrationPhase::before_schema;
    const auto result = schemata::migrate(*db, list, before);
    CHECK(result.inert.empty());
    CHECK(result.applied ==
          (std::vector<std::string>{"0001_old_shape", "0002_old_rows", "0004_spawn_map_id"}));
    CHECK_EQ(scalar(*db, "SELECT map_id FROM rs_spawns WHERE id = 10"), std::int64_t{2});

    // `any` as the pass is every pass: the seed runs too.
    schemata::MigrateOptions every;
    every.phase = schemata::MigrationPhase::any;
    CHECK(schemata::migrate(*db, list, every).applied ==
          std::vector<std::string>{"0003_seed_maps"});
}

inline void a_list_may_leave_out_what_has_run(const OpenFn& open) {
    // The pilot hands migrate() its newest baseline onward, never the files
    // the baseline replaced.
    auto db = open();
    const Migration m1{"0001_a", "", {"CREATE TABLE lo_a (id INTEGER NOT NULL PRIMARY KEY)"}};
    const Migration m2{"0002_b", "", {"CREATE TABLE lo_b (id INTEGER NOT NULL PRIMARY KEY)"}};
    const Migration m3{"0003_c", "", {"CREATE TABLE lo_c (id INTEGER NOT NULL PRIMARY KEY)"}};
    schemata::migrate(*db, {m1, m2});

    // Recorded {0001, 0002}, given {0003}: 0003 applies, the others are left
    // alone.
    const auto later = schemata::migrate(*db, {m3});
    CHECK(later.applied == std::vector<std::string>{"0003_c"});
    CHECK_EQ(schemata::applied_migrations(*db).size(), std::size_t{3});

    // Recorded 0003, given an edited 0003: refused as ever.
    Migration edited = m3;
    edited.statements.front() = "CREATE TABLE lo_c2 (id INTEGER NOT NULL PRIMARY KEY)";
    CHECK_THROWS_AS(schemata::migrate(*db, {edited}), schemata::migration_history_error);

    // Given an id below the recorded highest, which the list does not hold:
    // refused, unless the order is declared not to matter.
    const Migration m0{"0000_z", "", {"CREATE TABLE lo_z (id INTEGER NOT NULL PRIMARY KEY)"}};
    CHECK_THROWS_AS(schemata::migrate(*db, {m0}), schemata::migration_history_error);
    schemata::MigrateOptions any_order;
    any_order.allow_out_of_order = true;
    CHECK(schemata::migrate(*db, {m0}, any_order).applied ==
          std::vector<std::string>{"0000_z"});
}

inline void a_baseline_alone_builds_a_new_database(const OpenFn& open) {
    auto db = open();
    const Migration baseline{"0003_baseline", "",
                             {"CREATE TABLE lo_base (id INTEGER NOT NULL PRIMARY KEY)"}};
    CHECK(schemata::migrate(*db, {baseline}).applied ==
          std::vector<std::string>{"0003_baseline"});
    CHECK(has_table(*db, "lo_base"));
}

// The columns a reader outside the library may rely on -- id, applied_at,
// complete, note, applied_by -- read by name with plain SQL, as a dashboard or
// a deploy script would, on every engine.
inline void the_history_reads_by_its_stable_columns_without_the_library(const OpenFn& open) {
    auto db = open();
    Migration first{"0001_sc", "", {"CREATE TABLE sc_a (id INTEGER NOT NULL PRIMARY KEY)"}};
    first.note = "ticket 7";
    const Migration second{"0002_sc", "",
                           {"CREATE TABLE sc_b (id INTEGER NOT NULL PRIMARY KEY)"}};
    schemata::MigrateOptions by;
    by.applied_by = "ci";
    (void)schemata::migrate(*db, {first}, by);
    (void)schemata::migrate(*db, {first, second});

    auto stmt = db->prepare("SELECT id, applied_at, complete, note, applied_by "
                            "FROM __schemata_migrations WHERE complete = 1");
    std::vector<std::string> ids;
    while (stmt->step()) {
        const auto id = stmt->get_string(0);
        ids.push_back(id);

        // UTC, as text: YYYY-MM-DD HH:MM:SS.ffffff.
        const auto at = stmt->get_string(1);
        CHECK_EQ(at.size(), std::size_t{26});
        CHECK_EQ(at.substr(4, 1), std::string{"-"});
        CHECK_EQ(at.substr(10, 1), std::string{" "});
        CHECK_EQ(at.substr(19, 1), std::string{"."});

        CHECK_EQ(stmt->get_int64(2), std::int64_t{1});
        if (id == "0001_sc") {
            CHECK_EQ(stmt->get_string(3), std::string{"ticket 7"});
            CHECK_EQ(stmt->get_string(4), std::string{"ci"});
        } else {
            // Nothing said is NULL, not an empty string.
            CHECK(stmt->is_null(3));
            CHECK(stmt->is_null(4));
        }
    }
    std::sort(ids.begin(), ids.end());
    CHECK((ids == std::vector<std::string>{"0001_sc", "0002_sc"}));
}

inline void a_note_and_who_ran_it_are_recorded(const OpenFn& open) {
    auto db = open();
    Migration first{"0001_a", "", {"CREATE TABLE ln_a (id INTEGER NOT NULL PRIMARY KEY)"}};
    first.note = "ticket 42";
    const Migration second{"0002_b", "", {"CREATE TABLE ln_b (id INTEGER NOT NULL PRIMARY KEY)"}};
    schemata::MigrateOptions by;
    by.applied_by = "deploy 7 on host-a";
    (void)schemata::migrate(*db, {first, second}, by);

    const auto history = schemata::applied_migrations(*db);
    CHECK_EQ(history.size(), std::size_t{2});
    CHECK_EQ(history[0].note, std::string{"ticket 42"});
    CHECK_EQ(history[0].applied_by, std::string{"deploy 7 on host-a"});
    CHECK(history[1].note.empty());
    CHECK_EQ(history[1].applied_by, std::string{"deploy 7 on host-a"});

    // Not hashed: a reworded note is not an edit.
    first.note = "ticket 42, reworded";
    CHECK(schemata::migrate(*db, {first, second}).applied.empty());

    // Refused before anything runs when the table could not hold it.
    Migration wordy{"0003_c", "", {"CREATE TABLE ln_c (id INTEGER NOT NULL PRIMARY KEY)"}};
    wordy.note.assign(schemata::max_migration_note_length + 1, 'x');
    CHECK_THROWS_AS(schemata::migrate(*db, {first, second, wordy}),
                    schemata::migration_history_error);
    schemata::MigrateOptions long_by;
    long_by.applied_by.assign(schemata::max_migration_note_length + 1, 'x');
    wordy.note.clear();
    CHECK_THROWS_AS(schemata::migrate(*db, {wordy}, long_by), schemata::schema_error);
    wordy.note = "caf\xE9";  // Latin-1, not UTF-8
    CHECK_THROWS_AS(schemata::migrate(*db, {first, second, wordy}),
                    schemata::migration_history_error);
    CHECK(!has_table(*db, "ln_c"));
}

inline void a_history_table_without_notes_gains_them(const OpenFn& open) {
    auto db = open();
    const Migration old{"0001_old", "", {"CREATE TABLE ln_old (id INTEGER NOT NULL PRIMARY KEY)"}};
    exec(*db, "CREATE TABLE ln_old (id INTEGER NOT NULL PRIMARY KEY)");
    // The history table every release before rc.10 made.
    if (db->dialect() == schemata::Dialect::sqlite) {
        exec(*db, "CREATE TABLE __schemata_migrations (id TEXT NOT NULL PRIMARY KEY, "
                  "applied_at TEXT NOT NULL, checksum TEXT NOT NULL, steps INTEGER NOT NULL, "
                  "complete INTEGER NOT NULL)");
    } else {
        exec(*db, "CREATE TABLE __schemata_migrations (id VARBINARY(760) NOT NULL, "
                  "applied_at VARCHAR(32) NOT NULL, checksum VARCHAR(32) NOT NULL, "
                  "steps INT NOT NULL, complete TINYINT(1) NOT NULL, PRIMARY KEY (id)) "
                  "ENGINE=InnoDB DEFAULT CHARSET=utf8mb4");
    }
    {
        auto stmt = db->prepare("INSERT INTO __schemata_migrations "
                                "VALUES ('0001_old', '2026-01-01 00:00:00.000000', ?, 1, 1)");
        const auto checksum = schemata::migration_checksum(old);
        stmt->bind(0, std::string_view{checksum});
        (void)stmt->step();
    }
    CHECK_EQ(schemata::applied_migrations(*db).size(), std::size_t{1});

    Migration next{"0002_new", "", {"CREATE TABLE ln_new (id INTEGER NOT NULL PRIMARY KEY)"}};
    next.note = "after the upgrade";
    schemata::MigrateOptions by;
    by.applied_by = "ci";
    CHECK(schemata::migrate(*db, {old, next}, by).applied == std::vector<std::string>{"0002_new"});

    const auto history = schemata::applied_migrations(*db);
    CHECK_EQ(history.size(), std::size_t{2});
    CHECK(history[0].note.empty());
    CHECK(history[0].applied_by.empty());
    CHECK(history[0].complete);
    CHECK_EQ(history[1].note, std::string{"after the upgrade"});
    CHECK_EQ(history[1].applied_by, std::string{"ci"});
}

inline void a_loader_runs_only_when_its_migration_has_to(const OpenFn& open) {
    auto db    = open();
    int  loads = 0;
    Migration big{"0001_big", "", {}};
    big.content_hash    = "sha256:aa";
    big.load_statements = [&loads] {
        ++loads;
        return std::vector<std::string>{"CREATE TABLE ch_big (id INTEGER NOT NULL PRIMARY KEY)",
                                        "INSERT INTO ch_big (id) VALUES (1)"};
    };
    CHECK(schemata::migrate(*db, {big}).applied == std::vector<std::string>{"0001_big"});
    CHECK_EQ(loads, 1);
    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM ch_big"), std::int64_t{1});
    CHECK_EQ(schemata::applied_migrations(*db).front().checksum,
             schemata::migration_checksum(big));

    // Every later start checks it by its hash alone.
    CHECK(schemata::migrate(*db, {big}).applied.empty());
    CHECK(schemata::pending_migrations(*db, {big}).empty());
    CHECK_EQ(loads, 1);

    // New content, new hash: an edit, refused as one.
    big.content_hash = "sha256:bb";
    try {
        (void)schemata::migrate(*db, {big});
        ::sch_test::fail(__FILE__, __LINE__, "a changed content hash was not refused");
    } catch (const schemata::migration_history_error& e) {
        CHECK(e.kind() == schemata::MigrationRefusal::changed);
        // Its content, by the hash it gives -- not statements nobody loaded.
        const std::string what = e.what();
        CHECK(what.find("its content has changed since (content_hash is now 'sha256:bb')") !=
              std::string::npos);
        CHECK(what.find("statements") == std::string::npos);
    }
}

inline void a_recorded_migration_moves_to_a_content_hash_quietly(const OpenFn& open) {
    auto db = open();
    const std::vector<std::string> body{
        "CREATE TABLE ch_moved (id INTEGER NOT NULL PRIMARY KEY)"};
    Migration plain{"0001_moved", "", body};
    (void)schemata::migrate(*db, {plain});

    // The same statements, now behind a loader and a hash.
    int       loads = 0;
    Migration hashed{"0001_moved", "", {}};
    hashed.content_hash    = "file:1";
    hashed.load_statements = [&] {
        ++loads;
        return body;
    };
    CHECK(schemata::migrate(*db, {hashed}).applied.empty());
    CHECK_EQ(loads, 1);
    CHECK_EQ(schemata::applied_migrations(*db).front().checksum,
             schemata::migration_checksum(hashed));
    CHECK(schemata::migrate(*db, {hashed}).applied.empty());
    CHECK_EQ(loads, 1);

    // Different statements behind the hash are not moved over, and read as the
    // edit they are.
    Migration other{"0002_other", "", {"CREATE TABLE ch_other (id INTEGER NOT NULL PRIMARY KEY)"}};
    (void)schemata::migrate(*db, {hashed, other});
    other.statements.front() = "CREATE TABLE ch_other2 (id INTEGER NOT NULL PRIMARY KEY)";
    other.content_hash       = "file:2";
    CHECK_THROWS_AS(schemata::migrate(*db, {hashed, other}), schemata::migration_history_error);
}

inline void a_loader_is_held_to_the_rules_before_anything_runs(const OpenFn& open) {
    auto db = open();
    const auto kind_of = [&](const std::vector<Migration>& list) {
        try {
            (void)schemata::migrate(*db, list);
        } catch (const schemata::migration_history_error& e) {
            return e.kind();
        }
        ::sch_test::fail(__FILE__, __LINE__, "the list was not refused");
        return schemata::MigrationRefusal::changed;
    };
    const auto loader = [] {
        return std::vector<std::string>{"CREATE TABLE ch_x (id INTEGER NOT NULL PRIMARY KEY)"};
    };

    Migration no_hash{"0001_no_hash", "", {}};
    no_hash.load_statements = loader;
    CHECK(kind_of({no_hash}) == schemata::MigrationRefusal::malformed);

    Migration both{"0001_both", "", {"SELECT 1"}};
    both.content_hash    = "h";
    both.load_statements = loader;
    CHECK(kind_of({both}) == schemata::MigrationRefusal::malformed);

    const Migration first{"0001_first", "", {"CREATE TABLE ch_first (id INTEGER NOT NULL PRIMARY KEY)"}};
    Migration joined{"0002_joined", "", {}};
    joined.content_hash    = "h";
    joined.load_statements = [] {
        return std::vector<std::string>{"INSERT INTO ch_first VALUES (1); INSERT INTO ch_first VALUES (2)"};
    };
    CHECK(kind_of({first, joined}) == schemata::MigrationRefusal::malformed);
    CHECK(!has_table(*db, "ch_first"));
}

/// A content-hashed migration that stopped partway resumes only while its
/// loader still splits it the way it was split when it stopped: the hash says
/// what the file holds, not where statement 2 begins.
inline void a_partial_content_hashed_migration_resumes_only_as_it_was_split(const OpenFn& open) {
    auto db = open();
    if (db->dialect() == schemata::Dialect::sqlite) {
        return;  // one transaction there: nothing is ever left partway
    }
    Migration part{"0001_part", "", {}};
    part.content_hash    = "file:part";
    part.load_statements = [] {
        return std::vector<std::string>{"CREATE TABLE ch_part (id INT PRIMARY KEY)",
                                        "INSERT INTO ch_dep (id) VALUES (1)"};
    };
    CHECK_THROWS_AS(schemata::migrate(*db, {part}), schemata::database_error);
    exec(*db, "CREATE TABLE ch_dep (id INT PRIMARY KEY)");
    CHECK(schemata::migrate(*db, {part}).applied == std::vector<std::string>{"0001_part"});
    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM ch_dep"), std::int64_t{1});
    const auto record = schemata::applied_migrations(*db).front();
    CHECK(record.complete);
    CHECK_EQ(record.checksum, schemata::migration_checksum(part));

    // The same content, split differently after it stopped: refused.
    Migration moved{"0002_moved", "", {}};
    moved.content_hash    = "file:moved";
    moved.load_statements = [] {
        return std::vector<std::string>{"CREATE TABLE ch_moved (id INT PRIMARY KEY)",
                                        "INSERT INTO ch_dep2 (id) VALUES (1)"};
    };
    CHECK_THROWS_AS(schemata::migrate(*db, {part, moved}), schemata::database_error);
    moved.load_statements = [] {
        return std::vector<std::string>{"CREATE TABLE IF NOT EXISTS ch_moved (id INT PRIMARY KEY)",
                                        "SELECT 1", "INSERT INTO ch_dep2 (id) VALUES (1)"};
    };
    try {
        (void)schemata::migrate(*db, {part, moved});
        ::sch_test::fail(__FILE__, __LINE__, "a re-split partial migration was resumed");
    } catch (const schemata::migration_history_error& e) {
        CHECK(e.kind() == schemata::MigrationRefusal::partial);
    }
}

/// A dry run loads what it would run, and neither run loads a before_schema
/// migration a new database records as inert.
inline void a_dry_run_loads_what_would_run_and_nothing_inert(const OpenFn& open) {
    auto db    = open();
    int  loads = 0;
    Migration reshape{"0001_reshape", "", {}};
    reshape.phase           = schemata::MigrationPhase::before_schema;
    reshape.content_hash    = "file:reshape";
    reshape.load_statements = [&loads] {
        ++loads;
        return std::vector<std::string>{"SELECT 1"};
    };
    schemata::MigrateOptions dry;
    dry.dry_run = true;
    CHECK(schemata::migrate(*db, {reshape}, dry).inert ==
          std::vector<std::string>{"0001_reshape"});
    CHECK(schemata::migrate(*db, {reshape}).inert == std::vector<std::string>{"0001_reshape"});
    CHECK_EQ(loads, 0);

    Migration joined{"0002_joined", "", {}};
    joined.content_hash    = "file:joined";
    joined.load_statements = [] {
        return std::vector<std::string>{"SELECT 1; SELECT 2"};
    };
    CHECK_THROWS_AS(schemata::migrate(*db, {reshape, joined}, dry),
                    schemata::migration_history_error);
}

inline void a_data_only_migration_resumes_old_progress_atomically(const OpenFn& open) {
    // A history an earlier release left: a seed recorded as two statements
    // in. The rest runs as one transaction from statement three, so the two
    // that committed then are not run again, and a failure in the rest keeps
    // the recorded two.
    auto db = open();
    if (db->dialect() == schemata::Dialect::sqlite) {
        return;  // a failed run leaves no progress there to resume
    }
    exec(*db, "CREATE TABLE seeded (id INTEGER NOT NULL PRIMARY KEY)");

    const std::vector<Migration> seed{
        Migration{"0001_seed", "",
                  {"INSERT INTO seeded (id) VALUES (1)", "INSERT INTO seeded (id) VALUES (2)",
                   "INSERT INTO seeded (id) VALUES (3)",
                   "INSERT INTO absent_table (id) VALUES (1)"}}};

    // Make the history table, then write the partial record by hand.
    schemata::migrate(*db, {Migration{"0000_start", "", {}}});
    exec(*db, "INSERT INTO seeded (id) VALUES (1)");
    exec(*db, "INSERT INTO seeded (id) VALUES (2)");
    {
        auto stmt = db->prepare("INSERT INTO __schemata_migrations "
                                "(id, applied_at, checksum, steps, complete) "
                                "VALUES ('0001_seed', '2026-01-01 00:00:00.000000', ?, 2, 0)");
        const auto checksum = schemata::migration_checksum(seed.front());
        stmt->bind(0, std::string_view{checksum});
        (void)stmt->step();
    }

    CHECK_THROWS_AS(schemata::migrate(*db, seed), schemata::database_error);
    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM seeded"), std::int64_t{2});
    CHECK_EQ(schemata::applied_migrations(*db).back().steps, std::size_t{2});

    exec(*db, "CREATE TABLE absent_table (id INTEGER NOT NULL PRIMARY KEY)");
    CHECK_NOTHROW(schemata::migrate(*db, seed));
    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM seeded"), std::int64_t{3});
    CHECK(schemata::applied_migrations(*db).back().complete);
}

inline void a_migration_shortened_below_its_progress_completes(const OpenFn& open) {
    // The other half of the same bug. When the recorded count is at or past
    // the end of the new statement list, the loop runs zero times -- and used
    // to record nothing, so `complete` stayed false forever while every run
    // reported the migration as applied and did no work.
    auto db = open();
    if (db->dialect() == schemata::Dialect::sqlite) {
        return;  // no partial progress to be past the end of
    }

    const std::vector<Migration> longer{
        Migration{"0001_work", "",
                  {"CREATE TABLE step_one (id INTEGER NOT NULL PRIMARY KEY)",
                   "CREATE TABLE step_two (id INTEGER NOT NULL PRIMARY KEY)",
                   "INSERT INTO absent_table (id) VALUES (1)"}}};
    CHECK_THROWS_AS(schemata::migrate(*db, longer), schemata::database_error);
    CHECK_EQ(schemata::applied_migrations(*db).front().steps, std::size_t{2});

    // Rewritten shorter than the progress already recorded against it.
    const std::vector<Migration> shorter{
        Migration{"0001_work", "",
                  {"CREATE TABLE step_one (id INTEGER NOT NULL PRIMARY KEY)"}}};

    schemata::MigrateOptions changed;
    changed.allow_changed = true;

    // The restart puts progress back to nothing, so the one remaining
    // statement runs -- and it is an IF NOT EXISTS away from being harmless,
    // which is exactly what the header asks MySQL-family statements to be.
    // Here it simply fails, and what matters is that it is not reported as
    // applied while doing nothing.
    CHECK_THROWS_AS(schemata::migrate(*db, shorter, changed), schemata::database_error);

    exec(*db, "DROP TABLE step_one");
    CHECK_NOTHROW(schemata::migrate(*db, shorter));

    const auto finished = schemata::applied_migrations(*db);
    CHECK_EQ(finished.front().steps, std::size_t{1});
    CHECK(finished.front().complete);
    CHECK(schemata::pending_migrations(*db, shorter).empty());
}

inline void ids_that_differ_only_in_case_are_refused(const OpenFn& open) {
    // The history table's primary key is compared under the server's
    // collation, and MySQL 8's default ignores case. Two ids here, one row
    // there -- which without this check surfaces as a duplicate-key error
    // partway through the run, after the first migration's DDL has committed.
    auto db = open();

    const std::vector<Migration> clashing{
        Migration{"0001_Users", "", {"CREATE TABLE u (id INTEGER NOT NULL PRIMARY KEY)"}},
        Migration{"0001_users", "", {"CREATE TABLE o (id INTEGER NOT NULL PRIMARY KEY)"}}};

    CHECK_THROWS_AS(schemata::migrate(*db, clashing), schemata::schema_error);
    CHECK(!has_table(*db, "u"));
    CHECK(!has_table(*db, "o"));
}

inline void an_id_too_long_to_record_is_refused(const OpenFn& open) {
    // SQLite would take it; the MySQL family would refuse it with "Data too
    // long" once the run was already underway.
    auto db = open();

    const std::vector<Migration> huge{
        Migration{std::string(schemata::max_migration_id_length + 1, 'x'), "",
                  {"CREATE TABLE a (id INTEGER NOT NULL PRIMARY KEY)"}}};

    CHECK_THROWS_AS(schemata::migrate(*db, huge), schemata::schema_error);
    CHECK(!has_table(*db, "a"));
}

inline void a_string_holding_two_statements_is_refused(const OpenFn& open) {
    // SQLite would run both and the MySQL family would reject the string, so
    // it is refused here and the engines agree.
    auto db = open();

    const std::vector<Migration> crammed{
        Migration{"0001_two", "",
                  {"CREATE TABLE a (id INTEGER NOT NULL PRIMARY KEY); "
                   "CREATE TABLE b (id INTEGER NOT NULL PRIMARY KEY)"}}};

    CHECK_THROWS_AS(schemata::migrate(*db, crammed), schemata::schema_error);
    CHECK(!has_table(*db, "a"));
    CHECK(!has_table(*db, "b"));
}

inline void a_semicolon_inside_a_literal_is_not_a_separator(const OpenFn& open) {
    // The refusal above must not cost a statement that merely contains a
    // semicolon in a string, which is ordinary in seed data.
    auto db = open();

    const std::vector<Migration> quoted{
        Migration{"0001_seed", "",
                  {"CREATE TABLE note (id INTEGER NOT NULL PRIMARY KEY, "
                   "body VARCHAR(64) NOT NULL)",
                   "INSERT INTO note (id, body) VALUES (1, 'a; b -- not a comment')",
                   "INSERT INTO note (id, body) VALUES (2, 'trailing');"}}};

    CHECK_NOTHROW(schemata::migrate(*db, quoted));
    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM note"), std::int64_t{2});
}

inline void a_migration_sorting_before_an_applied_one_is_refused(const OpenFn& open) {
    // Two branches adding migrations at once. Whichever merges second would
    // otherwise run against a database the first has already changed, leaving
    // a state a fresh build never produces.
    auto db = open();

    const std::vector<Migration> later{
        Migration{"0006_later", "", {"CREATE TABLE later (id INTEGER NOT NULL PRIMARY KEY)"}}};
    CHECK_NOTHROW(schemata::migrate(*db, later));

    const std::vector<Migration> both{
        Migration{"0005_earlier", "",
                  {"CREATE TABLE earlier (id INTEGER NOT NULL PRIMARY KEY)"}},
        Migration{"0006_later", "", {"CREATE TABLE later (id INTEGER NOT NULL PRIMARY KEY)"}}};

    CHECK_THROWS_AS(schemata::migrate(*db, both), schemata::schema_error);
    CHECK(!has_table(*db, "earlier"));

    // Deliberately allowed, for when the order genuinely does not matter.
    schemata::MigrateOptions out_of_order;
    out_of_order.allow_out_of_order = true;
    CHECK_NOTHROW(schemata::migrate(*db, both, out_of_order));
    CHECK(has_table(*db, "earlier"));
}

inline void the_history_table_is_invisible_to_the_differ(const OpenFn& open) {
    // Otherwise the first ensure_schema after a migration would propose
    // dropping Schemata's own bookkeeping.
    auto db = open();
    schemata::migrate(*db, chained());

    CHECK(table_is_present(*db, "__schemata_migrations"));

    const auto snapshot = schemata::read_schema(*db);
    CHECK(snapshot.find("__schemata_migrations") == nullptr);
    CHECK(snapshot.find("people") != nullptr);
}

inline void an_empty_list_is_a_no_op(const OpenFn& open) {
    auto db = open();

    const auto result = schemata::migrate(*db, {});
    CHECK(result.applied.empty());

    // Not even the history table, so a program that never writes a migration
    // never grows one.
    CHECK(schemata::applied_migrations(*db).empty());
    CHECK(!table_is_present(*db, "__schemata_migrations"));
}

inline void a_migration_with_no_statements_still_counts_as_run(const OpenFn& open) {
    // A placeholder, or one whose work turned out to be unnecessary. It has
    // to be recorded, or it stays pending forever.
    auto db = open();

    const std::vector<Migration> empty{Migration{"0001_nothing", "reserved", {}}};
    schemata::migrate(*db, empty);

    const auto history = schemata::applied_migrations(*db);
    CHECK_EQ(history.size(), std::size_t{1});
    CHECK(history.front().complete);
    CHECK(schemata::pending_migrations(*db, empty).empty());
}

inline void a_migration_renamed_by_case_after_it_ran_is_refused(const OpenFn& open) {
    // `0001_Init` has run; the source now says `0001_init`. The lookup against
    // history was a byte match, so the renamed id read as never run: MySQL
    // and MariaDB then hit their case-insensitive key with a raw 1062, and
    // SQLite ran the migration a second time -- only a CREATE TABLE that
    // already existed stopped it, and a data migration would have gone
    // through twice.
    auto db = open();

    const std::string create_init = "CREATE TABLE m_init (id INTEGER NOT NULL PRIMARY KEY)";
    CHECK_NOTHROW(schemata::migrate(*db, {Migration{"0001_Init", "", {create_init}}}));

    const std::vector<Migration> renamed{
        Migration{"0001_init", "", {create_init}},
        Migration{"0002_next", "", {"CREATE TABLE m_next (id INTEGER NOT NULL PRIMARY KEY)"}}};

    std::string said;
    try {
        (void)schemata::migrate(*db, renamed);
    } catch (const schemata::schema_error& e) {
        said = e.what();
    }
    CHECK(!said.empty());
    CHECK(said.find("0001_Init") != std::string::npos);
    CHECK(said.find("0001_init") != std::string::npos);

    // Refused before anything ran, and asking what would run says the same.
    CHECK(!has_table(*db, "m_next"));
    CHECK_EQ(schemata::applied_migrations(*db).size(), std::size_t{1});
    CHECK_THROWS_AS(schemata::migrate(*db, renamed, schemata::MigrateOptions{.dry_run = true}),
                    schemata::schema_error);
}

inline void ids_a_server_collation_would_equate_are_separate_migrations(const OpenFn& open) {
    // Two ids are two migrations when their bytes differ. The history key on
    // the MySQL family took the database's collation, which ignores accents
    // on MySQL and pads trailing spaces on MariaDB, so these pairs were one
    // row there and the second insert failed with 1062 -- after the first
    // migration's DDL had committed.
    auto db = open();

    const std::vector<Migration> list{
        Migration{"0001_cafe", "", {"CREATE TABLE m_plain (id INTEGER NOT NULL PRIMARY KEY)"}},
        Migration{"0001_caf\xC3\xA9", "",
                  {"CREATE TABLE m_accented (id INTEGER NOT NULL PRIMARY KEY)"}},
        Migration{"0003_x", "", {"CREATE TABLE m_x1 (id INTEGER NOT NULL PRIMARY KEY)"}},
        Migration{"0003_x ", "", {"CREATE TABLE m_x2 (id INTEGER NOT NULL PRIMARY KEY)"}}};

    schemata::MigrateResult result;
    CHECK_NOTHROW(result = schemata::migrate(*db, list));
    CHECK_EQ(result.applied.size(), std::size_t{4});

    for (const std::string_view table : {"m_plain", "m_accented", "m_x1", "m_x2"}) {
        CHECK(has_table(*db, table));
    }
    CHECK_EQ(schemata::applied_migrations(*db).size(), std::size_t{4});

    // Each is recorded under its own bytes, so the next run finds all four.
    CHECK(schemata::migrate(*db, list).applied.empty());
}

/// A directory of its own under the temp directory, removed with its files.
class MigrationDirectory {
public:
    MigrationDirectory()
        : path_(std::filesystem::temp_directory_path() /
                std::format("schemata_migration_dir_{}",
                            std::chrono::steady_clock::now().time_since_epoch().count())) {
        std::filesystem::create_directories(path_);
    }
    ~MigrationDirectory() {
        std::error_code ec;
        std::filesystem::remove_all(path_, ec);
    }
    MigrationDirectory(const MigrationDirectory&)            = delete;
    MigrationDirectory& operator=(const MigrationDirectory&) = delete;

    [[nodiscard]] const std::filesystem::path& path() const { return path_; }

    void write(std::string_view name, std::string_view bytes) const {
        std::ofstream out(path_ / name, std::ios::binary | std::ios::trunc);
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    }

private:
    std::filesystem::path path_;
};

/// Migrations read from a directory of .sql files and run: phases and notes
/// as the headers say, a baseline squashing the files before it on a
/// database that ran them and on a new one, a file changed after it was
/// listed refused with nothing run, and a history another loader recorded
/// under the standard FNV-1a 64 of each file matched by that hash.
inline void migrations_from_a_directory_run_as_their_files_say(const OpenFn& open) {
    auto                     db      = open();
    const auto               dialect = db->dialect();
    const MigrationDirectory dir;
    const std::string        create =
        "-- release: 1.0.0\n"
        "CREATE TABLE dm_items (id INTEGER NOT NULL PRIMARY KEY, v INTEGER NOT NULL);\n";
    const std::string seed = "-- release: 1.0.0\n-- phase: after_schema\n"
                             "INSERT INTO dm_items (id, v) VALUES (1, 10);\n";
    dir.write("0001_create.sql", create);
    dir.write("0002_seed.sql", seed);
    dir.write("README.md", "The data migrations.");

    // Recorded first as another loader would have: the standard FNV-1a 64 of
    // each file's bytes, as sixteen lowercase hex digits.
    std::vector<Migration> theirs;
    const std::pair<std::string, std::string> files[] = {{"0001_create", create},
                                                         {"0002_seed", seed}};
    for (const auto& [id, bytes] : files) {
        Migration migration;
        migration.id           = id;
        migration.content_hash = schemata::detail::fnv1a64_standard(bytes);
        migration.statements   = schemata::split_script(bytes, dialect);
        theirs.push_back(std::move(migration));
    }
    CHECK_EQ(schemata::migrate(*db, theirs).applied.size(), std::size_t{2});

    schemata::DirectoryOptions options;
    options.note_directive = "release";
    options.hash           = schemata::FileHash::fnv1a64;
    const auto listed      = schemata::migrations_from_directory(dir.path(), dialect, options);
    CHECK_EQ(listed.size(), std::size_t{2});
    CHECK(listed[0].phase == schemata::MigrationPhase::any);
    CHECK(listed[1].phase == schemata::MigrationPhase::after_schema);
    CHECK_EQ(listed[1].note, std::string("1.0.0"));
    CHECK_EQ(listed[0].content_hash, theirs[0].content_hash);
    // The same hash: not an edit, and nothing to run.
    CHECK(schemata::migrate(*db, listed).applied.empty());
    // Under Schemata's own hash the same files read as edited.
    const auto own_hash = schemata::migrations_from_directory(dir.path(), dialect);
    CHECK_THROWS_AS(schemata::migrate(*db, own_hash), schemata::migration_history_error);

    // A baseline stating what the two built, harmless where it is there, and
    // one after it.
    dir.write("0003_baseline.sql",
              "-- baseline\n-- release: 1.1.0\n"
              "CREATE TABLE IF NOT EXISTS dm_items (id INTEGER NOT NULL PRIMARY KEY, "
              "v INTEGER NOT NULL);\n"
              "REPLACE INTO dm_items (id, v) VALUES (1, 10);\n");
    dir.write("0004_more.sql", "-- release: 1.1.0\n-- phase: after_schema\n"
                               "INSERT INTO dm_items (id, v) VALUES (2, 20);\n");
    const auto squashed = schemata::migrations_from_directory(dir.path(), dialect, options);
    CHECK_EQ(squashed.size(), std::size_t{2});
    CHECK_EQ(squashed[0].id, std::string("0003_baseline"));

    // A file changed after the listing: refused as it is loaded, before any
    // migration of the run starts.
    dir.write("0004_more.sql", "-- release: 1.1.0\n-- phase: after_schema\n"
                               "INSERT INTO dm_items (id, v) VALUES (2, 21);\n");
    CHECK_THROWS_AS(schemata::migrate(*db, squashed), schemata::migration_error);
    CHECK_EQ(schemata::applied_migrations(*db).size(), std::size_t{2});
    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM dm_items"), std::int64_t{1});

    // Listed again: the database that ran what the baseline replaced runs the
    // baseline and what follows, and refuses nothing it left out.
    const auto relisted = schemata::migrations_from_directory(dir.path(), dialect, options);
    const auto result   = schemata::migrate(*db, relisted);
    CHECK(result.applied == (std::vector<std::string>{"0003_baseline", "0004_more"}));
    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM dm_items"), std::int64_t{2});
    CHECK_EQ(scalar(*db, "SELECT v FROM dm_items WHERE id = 2"), std::int64_t{21});
    const auto history = schemata::applied_migrations(*db);
    CHECK_EQ(history.size(), std::size_t{4});
    CHECK_EQ(history.back().note, std::string("1.1.0"));
    CHECK(schemata::migrate(*db, relisted).applied.empty());
    CHECK(schemata::pending_migrations(*db, relisted).empty());

    // A new database runs the baseline onward and nothing before it.
    if (dialect == schemata::Dialect::sqlite) {
        auto fresh = open();
        CHECK(schemata::migrate(*fresh, relisted).applied ==
              (std::vector<std::string>{"0003_baseline", "0004_more"}));
        CHECK_EQ(scalar(*fresh, "SELECT COUNT(*) FROM dm_items"), std::int64_t{2});
        CHECK_EQ(schemata::applied_migrations(*fresh).size(), std::size_t{2});
    }
}

/// A file in a directory named outside ASCII runs, and is recorded, by the
/// UTF-8 of its name: the id a deployment on any platform records, and one a
/// utf8mb4 history column takes.
inline void a_migration_file_named_outside_ascii_is_recorded_in_utf8(const OpenFn& open) {
    auto                     db = open();
    const MigrationDirectory dir;
    const auto sub  = dir.path() / std::filesystem::path(u8"\u0141\u00F3d\u017A");
    const auto file = sub / std::filesystem::path(u8"0001_caf\u00E9.sql");
    std::filesystem::create_directories(sub);
    {
        std::ofstream out(file, std::ios::binary);
        out << "CREATE TABLE dm_cafe (id INTEGER NOT NULL PRIMARY KEY);\n";
    }

    const auto        listed = schemata::migrations_from_directory(sub, db->dialect());
    const std::string id     = "0001_caf\xC3\xA9";
    CHECK(schemata::migrate(*db, listed).applied == (std::vector<std::string>{id}));
    const auto history = schemata::applied_migrations(*db);
    CHECK_EQ(history.size(), std::size_t{1});
    CHECK_EQ(history.front().id, id);
    CHECK(schemata::migrate(*db, listed).applied.empty());
    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM dm_cafe"), std::int64_t{0});
}

/// The ids of history rows, as `missing_migrations()` returns them.
inline std::vector<std::string> ids_of(
    const std::vector<schemata::AppliedMigration>& records) {
    std::vector<std::string> out;
    for (const auto& record : records) {
        out.push_back(record.id);
    }
    return out;
}

/// What `MigrateOptions::refuse_missing` refuses, and what it leaves alone: a
/// recorded id that neither the list nor `known_ids` names -- in the middle of
/// the list, above its end (the database ahead of the code), all of them for
/// an empty list -- with `missing_migrations()` returning the same set each
/// time, and nothing changed for a caller that does not ask.
inline void a_recorded_migration_nothing_names_is_refused_where_asked(const OpenFn& open) {
    using schemata::MigrationRefusal;
    auto db = open();
    const Migration m1{"0001_a", "", {"CREATE TABLE mm_a (id INTEGER NOT NULL PRIMARY KEY)"}};
    const Migration m2{"0002_b", "", {"CREATE TABLE mm_b (id INTEGER NOT NULL PRIMARY KEY)"}};
    const Migration m3{"0003_c", "", {"CREATE TABLE mm_c (id INTEGER NOT NULL PRIMARY KEY)"}};

    // A migration that would load its statements, to show the read never does.
    int       loads = 0;
    Migration lazy{"0009_lazy", "", {}};
    lazy.content_hash    = "file:lazy";
    lazy.load_statements = [&loads] {
        ++loads;
        return std::vector<std::string>{"SELECT 1"};
    };

    schemata::MigrateOptions strict;
    strict.refuse_missing = true;
    schemata::MigrateOptions strict_dry = strict;
    strict_dry.dry_run                  = true;

    // No history table yet: nothing recorded, so nothing missing, and the
    // first run is refused nothing.
    CHECK(schemata::missing_migrations(*db, {m1}).empty());
    CHECK(schemata::missing_migrations(*db, {}).empty());
    CHECK(!table_is_present(*db, "__schemata_migrations"));
    CHECK(schemata::migrate(*db, {}, strict).applied.empty());
    CHECK(!table_is_present(*db, "__schemata_migrations"));
    CHECK_EQ(schemata::migrate(*db, {m1, m2, m3}, strict).applied.size(), std::size_t{3});

    // Every recorded id in the list: nothing missing.
    CHECK(schemata::missing_migrations(*db, {m1, m2, m3}).empty());
    CHECK(schemata::migrate(*db, {m1, m2, m3}, strict).applied.empty());

    // The database ahead of the code: a recorded id above the last listed.
    {
        const std::vector<Migration> older{m1, m2};
        const auto missing = schemata::missing_migrations(*db, older);
        CHECK(ids_of(missing) == std::vector<std::string>{"0003_c"});
        CHECK(missing.front().complete);
        CHECK(!missing.front().applied_at.empty());
        const auto refused = refusal_of(*db, older, strict);
        CHECK(refused.kind() == MigrationRefusal::missing);
        CHECK_EQ(refused.id(), std::string{"0003_c"});
        CHECK(refused.recorded_checksum().empty());
        CHECK(std::string_view{refused.what()}.find("'0003_c'") != std::string_view::npos);
        // Still a schema_error, for code that catches that.
        CHECK_THROWS_AS(schemata::migrate(*db, older, strict), schemata::schema_error);
        // Not asked: as it always was.
        CHECK(schemata::migrate(*db, older).applied.empty());
    }

    // One from the middle of the list, and a dry run refuses it too.
    {
        const std::vector<Migration> holed{m1, m3};
        CHECK(ids_of(schemata::missing_migrations(*db, holed)) ==
              std::vector<std::string>{"0002_b"});
        CHECK_EQ(refusal_of(*db, holed, strict).id(), std::string{"0002_b"});
        const auto dry = refusal_of(*db, holed, strict_dry);
        CHECK(dry.kind() == MigrationRefusal::missing);
        CHECK_EQ(dry.id(), std::string{"0002_b"});
    }

    // Each pass of a phased startup takes the whole list, and refuses alike.
    for (const auto phase : {schemata::MigrationPhase::before_schema,
                             schemata::MigrationPhase::after_schema,
                             schemata::MigrationPhase::any}) {
        auto pass  = strict;
        pass.phase = phase;
        const auto refused = refusal_of(*db, {m1, m3}, pass);
        CHECK(refused.kind() == MigrationRefusal::missing);
        CHECK_EQ(refused.id(), std::string{"0002_b"});
    }

    // A list squashed by hand: the ids it replaced, vouched for.
    {
        const std::vector<Migration> squashed{m3};
        CHECK(ids_of(schemata::missing_migrations(*db, squashed)) ==
              (std::vector<std::string>{"0001_a", "0002_b"}));
        // Several: the lowest is named, and the message counts the rest.
        const auto both = refusal_of(*db, squashed, strict);
        CHECK_EQ(both.id(), std::string{"0001_a"});
        CHECK(std::string_view{both.what()}.find("1 more") != std::string_view::npos);

        auto vouched      = strict;
        vouched.known_ids = {"0001_a"};
        CHECK(ids_of(schemata::missing_migrations(*db, squashed, vouched.known_ids)) ==
              std::vector<std::string>{"0002_b"});
        CHECK_EQ(refusal_of(*db, squashed, vouched).id(), std::string{"0002_b"});

        // All of them, with one no database recorded and one the list holds
        // too: neither is a fault.
        vouched.known_ids = {"0002_b", "0001_a", "0000_never", "0003_c"};
        CHECK(schemata::missing_migrations(*db, squashed, vouched.known_ids).empty());
        CHECK(schemata::migrate(*db, squashed, vouched).applied.empty());

        // A known id in another case names nothing: bytes, as the history is
        // keyed. The message says what it found.
        vouched.known_ids = {"0001_A", "0002_b"};
        CHECK(ids_of(schemata::missing_migrations(*db, squashed, vouched.known_ids)) ==
              std::vector<std::string>{"0001_a"});
        const auto cased = refusal_of(*db, squashed, vouched);
        CHECK(cased.kind() == MigrationRefusal::missing);
        CHECK_EQ(cased.id(), std::string{"0001_a"});
        CHECK(std::string_view{cased.what()}.find("'0001_A'") != std::string_view::npos);
        CHECK(std::string_view{cased.what()}.find("only in case") != std::string_view::npos);

        // Not asked: known_ids is not read, whatever it holds.
        schemata::MigrateOptions unasked;
        unasked.known_ids = {"0001_A"};
        CHECK(schemata::migrate(*db, squashed, unasked).applied.empty());
        CHECK(schemata::migrate(*db, squashed).applied.empty());
    }

    // An empty list: every recorded id is missing, where an empty list is
    // otherwise a no-op.
    {
        CHECK_EQ(schemata::missing_migrations(*db, {}).size(), std::size_t{3});
        const auto emptied = refusal_of(*db, {}, strict);
        CHECK(emptied.kind() == MigrationRefusal::missing);
        CHECK_EQ(emptied.id(), std::string{"0001_a"});
        CHECK(std::string_view{emptied.what()}.find("2 more") != std::string_view::npos);
        CHECK_EQ(refusal_of(*db, {}, strict_dry).id(), std::string{"0001_a"});
        CHECK(schemata::migrate(*db, {}).applied.empty());
        auto vouched      = strict;
        vouched.known_ids = {"0001_a", "0002_b", "0003_c"};
        CHECK(schemata::migrate(*db, {}, vouched).applied.empty());
    }

    // The one that ran, respelled in the list: a case twin first, which says
    // the same thing more exactly. The read, which refuses nothing, reports
    // the recorded spelling as named by nothing.
    {
        Migration respelled = m3;
        respelled.id        = "0003_C";
        const std::vector<Migration> list{m1, m2, respelled};
        CHECK(refusal_of(*db, list, strict).kind() == MigrationRefusal::case_twin);
        CHECK(ids_of(schemata::missing_migrations(*db, list)) ==
              std::vector<std::string>{"0003_c"});
    }

    // The one that ran, renumbered lower: out of order where the check is
    // off, which never says the old id has gone; missing where it is on.
    {
        Migration renumbered = m3;
        renumbered.id        = "0002_z";
        const std::vector<Migration> list{m1, m2, renumbered};
        CHECK(refusal_of(*db, list).kind() == MigrationRefusal::out_of_order);
        const auto refused = refusal_of(*db, list, strict);
        CHECK(refused.kind() == MigrationRefusal::missing);
        CHECK_EQ(refused.id(), std::string{"0003_c"});
    }

    // A migration with no record is never loaded: not by the read, and not
    // by a run refused before it would have run.
    CHECK(ids_of(schemata::missing_migrations(*db, {m1, m2, lazy})) ==
          std::vector<std::string>{"0003_c"});
    CHECK(refusal_of(*db, {m1, m2, lazy}, strict).kind() == MigrationRefusal::missing);
    CHECK(refusal_of(*db, {m1, m2, lazy}, strict_dry).kind() == MigrationRefusal::missing);
    CHECK_EQ(loads, 0);

    // Nothing above ran, recorded or changed anything.
    CHECK_EQ(schemata::applied_migrations(*db).size(), std::size_t{3});
    CHECK(!has_table(*db, "mm_lazy"));
}

/// A recorded migration that stopped partway and that nothing names is
/// missing like any other, and the refusal says it never finished: nothing is
/// left to resume it.
inline void a_missing_migration_that_never_finished_is_reported(const OpenFn& open) {
    auto db = open();
    const Migration first{"0001_a", "",
                          {"CREATE TABLE mu_a (id INTEGER NOT NULL PRIMARY KEY)"}};
    const Migration stuck{"0002_stuck", "",
                          {"CREATE TABLE mu_b (id INTEGER NOT NULL PRIMARY KEY)",
                           "INSERT INTO mu_absent (id) VALUES (1)"}};

    if (db->dialect() == schemata::Dialect::sqlite) {
        // A failed run leaves no row here, so the row is put as the MySQL
        // family leaves it: begun, one statement recorded, not complete.
        schemata::migrate(*db, {first});
        exec(*db, "INSERT INTO __schemata_migrations "
                  "(id, applied_at, checksum, steps, complete) "
                  "VALUES ('0002_stuck', '2026-01-01 00:00:00.000000', 'x', 1, 0)");
    } else {
        CHECK_THROWS_AS(schemata::migrate(*db, {first, stuck}), schemata::database_error);
    }

    const auto history = schemata::applied_migrations(*db);
    CHECK_EQ(history.size(), std::size_t{2});
    CHECK(!history.back().complete);
    CHECK_EQ(history.back().steps, std::size_t{1});

    // Its migration gone from the list: not pending, since no migration is
    // left to be pending, and with the check off nothing says a word.
    CHECK(schemata::pending_migrations(*db, {first}).empty());
    CHECK(schemata::migrate(*db, {first}).applied.empty());

    const auto missing = schemata::missing_migrations(*db, {first});
    CHECK(ids_of(missing) == std::vector<std::string>{"0002_stuck"});
    CHECK(!missing.front().complete);
    CHECK_EQ(missing.front().steps, std::size_t{1});

    schemata::MigrateOptions strict;
    strict.refuse_missing = true;
    const auto refused    = refusal_of(*db, {first}, strict);
    CHECK(refused.kind() == schemata::MigrationRefusal::missing);
    CHECK_EQ(refused.id(), std::string{"0002_stuck"});
    CHECK(std::string_view{refused.what()}.find("never finished") != std::string_view::npos);

    // Vouched for, it is let through unfinished: known_ids only names.
    strict.known_ids = {"0002_stuck"};
    CHECK(schemata::migrate(*db, {first}, strict).applied.empty());
    CHECK(!schemata::applied_migrations(*db).back().complete);
}

/// The pilot's three cases, through the directory: a recorded file deleted is
/// refused by name; a newer baseline with the replaced files still beside it
/// is not, their ids passed as known; and a replaced file deleted beside the
/// baseline is refused again.
inline void a_deleted_migration_file_is_refused_and_a_superseded_one_is_not(
    const OpenFn& open) {
    using schemata::MigrationRefusal;
    auto                     db      = open();
    const auto               dialect = db->dialect();
    const MigrationDirectory dir;
    const std::string        world =
        "CREATE TABLE md_world (id INTEGER NOT NULL PRIMARY KEY, v INTEGER NOT NULL);\n";
    const std::string x = "INSERT INTO md_world (id, v) VALUES (1, 10);\n";
    dir.write("0003_w.sql", world);
    dir.write("0004_x.sql", x);

    /// The directory as it is now, checked: every file named, in the list or
    /// as superseded.
    const auto checked = [](const schemata::DirectoryListing& listing) {
        schemata::MigrateOptions options;
        options.refuse_missing = true;
        options.known_ids      = listing.superseded;
        return options;
    };

    /// What the database has recorded that no file of the listing names.
    const auto unnamed = [&db](const schemata::DirectoryListing& listing) {
        return ids_of(
            schemata::missing_migrations(*db, listing.migrations, listing.superseded));
    };

    const auto whole = schemata::list_migration_directory(dir.path(), dialect);
    CHECK(whole.superseded.empty());
    CHECK(schemata::migrate(*db, whole.migrations, checked(whole)).applied ==
          (std::vector<std::string>{"0003_w", "0004_x"}));
    CHECK(schemata::migrate(*db, whole.migrations, checked(whole)).applied.empty());
    CHECK(schemata::missing_migrations(*db, whole.migrations, whole.superseded).empty());

    // 1. The file of a recorded migration deleted.
    std::filesystem::remove(dir.path() / "0004_x.sql");
    {
        const auto listing = schemata::list_migration_directory(dir.path(), dialect);
        CHECK_EQ(listing.migrations.size(), std::size_t{1});

        // Unasked, as rc.14: nothing pending, nothing refused, nothing run.
        CHECK(schemata::pending_migrations(*db, listing.migrations).empty());
        CHECK(schemata::migrate(*db, listing.migrations).applied.empty());
        CHECK(schemata::migrate(*db, schemata::migrations_from_directory(dir.path(), dialect))
                  .applied.empty());

        CHECK(unnamed(listing) == std::vector<std::string>{"0004_x"});
        const auto refused = refusal_of(*db, listing.migrations, checked(listing));
        CHECK(refused.kind() == MigrationRefusal::missing);
        CHECK_EQ(refused.id(), std::string{"0004_x"});

        auto dry    = checked(listing);
        dry.dry_run = true;
        CHECK_EQ(refusal_of(*db, listing.migrations, dry).id(), std::string{"0004_x"});
    }

    // 2. The file back, and a newer baseline beside it: the replaced files
    // are still there, so their ids are known, and nothing is refused.
    dir.write("0004_x.sql", x);
    dir.write("0005_y.sql",
              "-- baseline\n"
              "CREATE TABLE IF NOT EXISTS md_world (id INTEGER NOT NULL PRIMARY KEY, "
              "v INTEGER NOT NULL);\n"
              "REPLACE INTO md_world (id, v) VALUES (1, 10);\n");
    {
        const auto listing = schemata::list_migration_directory(dir.path(), dialect);
        CHECK_EQ(listing.migrations.size(), std::size_t{1});
        CHECK(listing.superseded == (std::vector<std::string>{"0003_w", "0004_x"}));
        CHECK(unnamed(listing).empty());

        // The list alone names neither replaced file: without known_ids both
        // read as deleted, which is why the listing reports them.
        CHECK(ids_of(schemata::missing_migrations(*db, listing.migrations)) ==
              (std::vector<std::string>{"0003_w", "0004_x"}));
        schemata::MigrateOptions bare;
        bare.refuse_missing = true;
        CHECK_EQ(refusal_of(*db, listing.migrations, bare).id(), std::string{"0003_w"});

        CHECK(schemata::migrate(*db, listing.migrations, checked(listing)).applied ==
              std::vector<std::string>{"0005_y"});
        CHECK(schemata::migrate(*db, listing.migrations, checked(listing)).applied.empty());
        CHECK_EQ(schemata::applied_migrations(*db).size(), std::size_t{3});
        CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM md_world"), std::int64_t{1});
    }

    // 3. A replaced file deleted beside the baseline: refused.
    std::filesystem::remove(dir.path() / "0004_x.sql");
    {
        const auto listing = schemata::list_migration_directory(dir.path(), dialect);
        CHECK(listing.superseded == std::vector<std::string>{"0003_w"});
        CHECK(unnamed(listing) == std::vector<std::string>{"0004_x"});
        const auto refused = refusal_of(*db, listing.migrations, checked(listing));
        CHECK(refused.kind() == MigrationRefusal::missing);
        CHECK_EQ(refused.id(), std::string{"0004_x"});
        // Unasked, the baseline list runs as it always did.
        CHECK(schemata::migrate(*db, listing.migrations).applied.empty());
    }
}

} // namespace sch_test::migration_roundtrip
