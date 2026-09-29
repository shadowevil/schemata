#pragma once

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <schemata/driver/driver.h>

namespace schemata {

/// One named, ordered change to the database.
///
/// Migrations exist for what a differ can never work out on its own. A differ
/// sees two schemas and no history, so a rename is indistinguishable from a
/// drop plus an add, and a backfill is invisible to it entirely. Those are
/// written by hand, run once, in a fixed order, and recorded.
///
/// Everything a differ *can* work out stays with `ensure_schema()`, which is
/// why a migration here is plain SQL rather than a second schema definition.
/// The usual shape of a startup is both, in order: migrations first for the
/// steps only a person could know about, then `ensure_schema()` to build and
/// heal the rest. A migration that needs the schema to be there first -- a
/// seed -- says so with its `phase`, and runs in a second pass after it.
///
/// When a migration runs, relative to `ensure_schema()`.
enum class MigrationPhase {
    /// Whenever `migrate()` is called, in any pass, and on a new database
    /// like any other. What every migration was before phases existed.
    any,

    /// Before `ensure_schema()`, to carry an existing database's rows into the
    /// shape the model is about to take: a column replaced by one computed
    /// from a join, say, which no differ can do because it cannot know the
    /// join. On a database with no tables yet there are no rows to carry and
    /// no old shape to carry them from, so there it is recorded as run without
    /// running -- `ensure_schema()` builds the new shape directly. "No tables"
    /// is asked again once an earlier migration in the same call has run, so
    /// a list that builds the old shape and then reshapes it carries its rows
    /// as an upgrade would.
    before_schema,

    /// After `ensure_schema()`: seeds and backfills that need the model's
    /// tables and columns to exist.
    after_schema,
};

struct Migration {
    /// Identity and order in one. Sorted as text, so a numeric prefix is the
    /// usual shape: "0001_initial", "0002_split_display_name".
    ///
    /// It is recorded in the database, so it must not change once a
    /// migration has run anywhere.
    std::string id;

    /// What this migration is for, in a form fit for a log. Not recorded.
    std::string description;

    /// Statements to run, in order.
    std::vector<std::string> statements;

    /// Where the migration came from, in a form fit for a message: a file
    /// path, usually. Not recorded and not hashed; quoted beside the id in
    /// every refusal about this migration, so the message names the file to
    /// open. Empty says nothing.
    std::string origin{};

    /// Which pass it runs in. See `MigrationPhase`; not hashed, so giving a
    /// migration that has run a phase does not make it an edit.
    MigrationPhase phase = MigrationPhase::any;

    /// A line for whoever reads the history table later: why it ran, the
    /// ticket it belongs to. Recorded when the migration is first started, at
    /// most `max_migration_note_length` bytes; not hashed, so a note may be
    /// added or reworded without the migration reading as edited.
    std::string note{};

    /// What the migration's content hashes to, worked out by the caller --
    /// a hash of the file it is read from, say. When set, this rather than the
    /// statements is what the history records and compares, so a migration
    /// that has run need never be read again to be checked: change the
    /// content, change the hash, and the edit is refused as ever.
    ///
    /// A migration recorded under its statements' hash, before it had one of
    /// these, is moved over quietly the first time: its statements are hashed
    /// once more, and where they match what was recorded the record takes the
    /// new hash instead of reading as edited.
    std::string content_hash{};

    /// Produces the statements, for a migration too large to hold in every
    /// list: called only when the migration has to run, or once to move a
    /// record over as above. Needs `content_hash`, since there are no
    /// statements to hash without calling it, and leaves `statements` empty.
    /// What it returns is held to the same rules as `statements`, before any
    /// migration of the run starts.
    std::function<std::vector<std::string>()> load_statements{};
};

/// A migration as the database has it.
struct AppliedMigration {
    std::string id;

    /// When it was first started, as `YYYY-MM-DD HH:MM:SS.ffffff` in UTC.
    std::string applied_at;

    /// The hash of the statements as they were when it ran.
    std::string checksum;

    /// How many statements have been recorded as run.
    ///
    /// Only ever 0 or all of them on SQLite, where the whole run is one
    /// transaction, and for a data-only migration on the MySQL family, which
    /// runs as one. Otherwise on the MySQL family DDL commits as it goes, so this is
    /// what lets a migration that died partway pick up where it stopped. It
    /// counts statements *recorded*, which trails statements *executed* by at
    /// most one -- see the note on `migrate()`.
    std::size_t steps = 0;

    bool complete = false;

    /// `Migration::note` and `MigrateOptions::applied_by` as they were when it
    /// was first started. Empty where none was given, and for a migration
    /// recorded before the history table had room for them.
    std::string note{};
    std::string applied_by{};
};

struct MigrateOptions {
    /// Report what would run without running any of it.
    bool dry_run = false;

    /// Accept a migration whose statements no longer hash to what was
    /// recorded.
    ///
    /// Off by default. A changed checksum means the database and the source
    /// have quietly diverged: the database holds what the migration used to
    /// say, and nothing will ever apply the difference.
    ///
    /// A migration that had stopped partway starts again from its first
    /// statement, because the recorded step count counted statements of a
    /// version that no longer exists.
    bool allow_changed = false;

    /// Accept a migration whose id sorts before one that has already run.
    ///
    /// Off by default. Two people branching at the same time is the ordinary
    /// way this happens: one writes `0005_add_index`, the other
    /// `0006_drop_column`, and whichever merges second would otherwise run
    /// out of order on a database the first has already changed -- leaving a
    /// state a fresh build would never produce.
    bool allow_out_of_order = false;

    /// How long to wait for another process that is already migrating.
    ///
    /// Migrations take a lock for the whole run, so two application replicas
    /// starting at once cannot both apply the same backfill. This is how long
    /// the second one waits before giving up. Zero fails immediately, which
    /// is what a deploy that would rather retry wants, and a negative value is
    /// read as zero -- passed through, MySQL would wait for ever on it and
    /// MariaDB would fail at once.
    ///
    /// The MySQL family only. SQLite's lock is the database's own write lock,
    /// so how long a second process waits for it is the connection's
    /// `busy_timeout` rather than anything settable here.
    int lock_timeout_seconds = 30;

    /// The schema to migrate, when it is not the session's own. Empty is the
    /// session's. A physical name: `migrate()` takes no bindings, so an alias
    /// is not resolved here.
    ///
    /// The history table, the lock and every statement are that schema's, and
    /// the session's default schema is what it was afterwards. A schema the
    /// server does not have is refused by name. MySQL and MariaDB only, and the
    /// connection needs a default schema of its own to go back to.
    std::string schema{};

    /// The pass to run: only pending migrations of this phase, and those of
    /// `MigrationPhase::any`. Unset, or `any`, runs every pending migration,
    /// whatever its phase, in id order.
    ///
    /// The phased startup is three calls, with the whole list each time:
    ///
    ///     migrate(db, all, {.phase = MigrationPhase::before_schema});
    ///     ensure_schema(db, model);
    ///     migrate(db, all, {.phase = MigrationPhase::after_schema});
    ///
    /// The order rule -- a new migration may not sort before one that has
    /// run -- holds within a phase, since that is the order a new database
    /// runs them in: every before_schema one, then the schema, then every
    /// after_schema one. A recorded migration the list does not include
    /// counts for both.
    std::optional<MigrationPhase> phase{};

    /// Who or what is running this: a deploy id, a host, a user. Recorded
    /// beside each migration this call starts, at most
    /// `max_migration_note_length` bytes. Empty records nothing.
    std::string applied_by{};
};

struct MigrateResult {
    /// The ids applied by this call, in the order they ran.
    std::vector<std::string> applied;

    /// Statements actually executed. Zero for a dry run.
    std::size_t statements = 0;

    /// `before_schema` migrations recorded as run without running, because
    /// the database had no tables when they came to run. Not in `applied`.
    /// A dry run judges that once, from the database as it is.
    std::vector<std::string> inert{};
};

/// The longest id the history table can hold, in bytes.
///
/// Ids are compared as bytes on every engine. On the MySQL family the key
/// column is `VARBINARY(760)`: a text column would take the database's
/// collation, under which `0001_cafe` and `0001_café` -- or, on MariaDB,
/// `0003_x` and `0003_x ` -- are one row, so the second of two migrations
/// failed with a duplicate key after the first one's DDL had committed. A
/// history table made by an earlier release, keyed on `VARCHAR(190)`, is
/// converted the next time `migrate()` runs; 760 bytes is what that column
/// could hold, so the conversion never truncates an id already recorded.
///
/// Converting needs the ALTER privilege. A user without it -- one allowed to
/// CREATE and write, which is all a data migration ever needed -- keeps the
/// old key and migrates as every earlier release did, and with it keeps the
/// old key's hazard: two ids the collation calls equal still collide. The
/// first run by a user who may ALTER converts it.
///
/// The limit itself is unchanged. A longer id is accepted by SQLite and
/// rejected by the MySQL family, which is a divergence worth catching before
/// anything has run.
inline constexpr std::size_t max_migration_id_length = 190;

/// The longest `Migration::note` or `MigrateOptions::applied_by` the history
/// table records, in bytes.
///
/// The columns holding them were added in rc.10. A history table made earlier
/// gains them the next time `migrate()` runs; on the MySQL family that needs
/// the ALTER privilege, and a user without it migrates as before, recording
/// neither, until a user who may ALTER runs.
inline constexpr std::size_t max_migration_note_length = 255;

/// The table recording which migrations have run.
///
/// Excluded from every snapshot, so the differ never proposes dropping it.
inline constexpr std::string_view migrations_table = "__schemata_migrations";

/// The hash recorded for a migration: of its `content_hash` where it has one,
/// of its statements otherwise.
///
/// Exposed so a tool can show why a migration is reported as changed. Never
/// calls `load_statements`.
[[nodiscard]] std::string migration_checksum(const Migration& migration);

/// Every migration the database has a record of, in id order.
///
/// Returns an empty list when the history table does not exist yet, which is
/// simply the state before the first migration has ever run.
///
/// `schema` reads another schema's history than the session's own, leaving the
/// session where it was -- see `MigrateOptions::schema`.
[[nodiscard]] std::vector<AppliedMigration> applied_migrations(driver::Connection& connection,
                                                               std::string_view    schema = {});

/// The ids that have not completely run, in the order they would run in.
///
/// A migration that died partway is pending: it still has statements left.
///
/// Ids rather than pointers into `migrations`, so that the commonest way to
/// call this -- passing a list built on the spot -- cannot hand back
/// references to a vector that has already gone.
///
/// `schema` as for `applied_migrations()`.
[[nodiscard]] std::vector<std::string> pending_migrations(
    driver::Connection& connection, const std::vector<Migration>& migrations,
    std::string_view schema = {});

/// Apply every pending migration, in id order.
///
/// **The list need not hold what has run.** Only the migrations given are
/// checked and applied; a recorded migration the list leaves out is neither
/// run nor looked at again, so a project may squash its history into a
/// baseline and hand over only the baseline onward. What a recorded migration
/// still does is anchor the order rule: a migration given that has never run
/// and sorts below the highest completed id on record -- in the list or not --
/// is refused unless `MigrateOptions::allow_out_of_order`. A migration given
/// that has run is compared with what it was, and an edit is refused as ever.
///
/// **Only one process at a time.** The run takes a lock for its whole
/// duration -- `GET_LOCK()` on the MySQL family, the write lock an immediate
/// transaction already holds on SQLite. Without it two replicas starting
/// together both read an unfinished migration, both decide it has no
/// progress, and both apply it: a backfill runs twice and the history looks
/// perfectly clean afterwards. A second caller waits
/// `MigrateOptions::lock_timeout_seconds` and then throws.
///
/// **Atomicity.** On SQLite the *entire run* is one transaction, so a failure
/// anywhere leaves the database exactly as it started, history row included.
///
/// On MySQL and MariaDB it cannot be: DDL there causes an implicit commit.
/// Progress is recorded after every statement, and a migration that failed
/// resumes from the statement after the last one *recorded* -- which is not
/// quite the same as the last one that succeeded. A process killed between
/// executing a statement and recording it will run that statement a second
/// time on the next attempt. **Write MySQL-family migration statements so
/// that running one twice is harmless** (`CREATE TABLE IF NOT EXISTS`,
/// `INSERT ... ON DUPLICATE KEY UPDATE`, an `UPDATE` with a guard in its
/// `WHERE`). There is no way to close that window from the client side: a
/// statement and the record of it are two round trips, and DDL will not sit
/// inside a transaction with them.
///
/// **A data-only migration is the exception.** When every statement of one
/// migration reads or writes rows -- INSERT, UPDATE, DELETE, REPLACE, SELECT,
/// WITH, VALUES, TABLE, DO -- nothing in it commits implicitly, so on the MySQL
/// family it runs in
/// one transaction with its completion recorded inside it. A seed that fails
/// at statement 150 of 260 leaves none of its rows and no record claiming
/// them, and a process killed partway leaves the same. Detected per migration
/// from each statement's leading keyword; one DDL statement, CALL, SET or
/// executable comment (`/*! */`) puts the whole migration back on the
/// per-statement path. Such a migration that failed has recorded no progress,
/// so it may be corrected and run again without `allow_changed`, as on SQLite. Keep seeds and backfills
/// in migrations of their own to get this, and keep their tables on InnoDB --
/// a rollback cannot undo rows written to a MyISAM table.
///
/// Either way a migration is only marked complete once all of its statements
/// have run.
///
/// **One statement per string.** SQLite would run `"A; B"` as two and the
/// MySQL family would reject it, so it is refused here instead -- that
/// divergence is exactly the kind this library exists to remove. It also
/// keeps the recorded step count meaning what it says.
///
/// \throws migration_error when called inside a transaction the caller
///         opened, before anything is read or written.
/// \throws migration_history_error (a `schema_error`) when two migrations
///         share an id or differ only in case, when a migration has already
///         run with different statements or stopped partway and was edited
///         since, when a new migration sorts before one already applied, when
///         a pending id matches a recorded one except in case, when an id is
///         empty or too long to record, or when a statement string holds more
///         than one statement -- carrying `kind()`, `id()` and, for an edit,
///         both checksums, or when a note is longer than
///         `max_migration_note_length`. Each names the migration's `origin` if
///         it has one.
/// \throws schema_error when `applied_by` is longer than
///         `max_migration_note_length`, when another process holds the lock, when the target
///         schema is refused (see `MigrateOptions::schema`), or when a history
///         row vanishes while its migration runs.
/// \throws query_error (a `database_error`) when a statement fails, carrying
///         the engine's own code and message. Progress up to that statement
///         is kept on the MySQL family and rolled back on SQLite.
MigrateResult migrate(driver::Connection& connection, const std::vector<Migration>& migrations,
                      const MigrateOptions& options = {});

} // namespace schemata
