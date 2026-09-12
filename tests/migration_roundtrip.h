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

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <schemata/core/error.h>
#include <schemata/driver/driver.h>
#include <schemata/schema/migrate.h>
#include <schemata/schema/snapshot.h>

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
    // The engines diverge on what a failure leaves behind -- SQLite rolls the
    // migration back, the MySQL family cannot because DDL commits as it goes
    // -- so what is asserted is the part that has to be true on both: the
    // migration is still pending, and running it again finishes the job
    // without doing anything twice.
    auto db = open();

    const std::vector<Migration> risky{
        Migration{"0001_risky", "",
                  {"CREATE TABLE first_step (id INTEGER NOT NULL PRIMARY KEY)",
                   "INSERT INTO absent_table (id) VALUES (1)",
                   "CREATE TABLE last_step (id INTEGER NOT NULL PRIMARY KEY)"}}};

    CHECK_THROWS_AS(schemata::migrate(*db, risky), schemata::database_error);

    const auto history = schemata::applied_migrations(*db);
    CHECK_EQ(history.size(), std::size_t{1});
    CHECK(!history.front().complete);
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
    CHECK_THROWS_AS(schemata::migrate(*db, edited), schemata::schema_error);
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

} // namespace sch_test::migration_roundtrip
