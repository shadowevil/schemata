#pragma once

#include <cstddef>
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
/// heal the rest.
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
};

/// A migration as the database has it.
struct AppliedMigration {
    std::string id;

    /// When it was first started, as `YYYY-MM-DD HH:MM:SS.ffffff` in UTC.
    std::string applied_at;

    /// The hash of the statements as they were when it ran.
    std::string checksum;

    /// How many statements have completed.
    ///
    /// Only ever 0 or all of them on SQLite, where a migration runs in a
    /// transaction. On the MySQL family DDL commits as it goes, so this is
    /// what lets a migration that died partway pick up where it stopped.
    std::size_t steps = 0;

    bool complete = false;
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
    bool allow_changed = false;
};

struct MigrateResult {
    /// The ids applied by this call, in the order they ran.
    std::vector<std::string> applied;

    /// Statements actually executed. Zero for a dry run.
    std::size_t statements = 0;
};

/// The table recording which migrations have run.
///
/// Excluded from every snapshot, so the differ never proposes dropping it.
inline constexpr std::string_view migrations_table = "__schemata_migrations";

/// The hash recorded for a migration's statements.
///
/// Exposed so a tool can show why a migration is reported as changed.
[[nodiscard]] std::string migration_checksum(const Migration& migration);

/// Every migration the database has a record of, in id order.
///
/// Returns an empty list when the history table does not exist yet, which is
/// simply the state before the first migration has ever run.
[[nodiscard]] std::vector<AppliedMigration> applied_migrations(driver::Connection& connection);

/// The ids that have not completely run, in the order they would run in.
///
/// A migration that died partway is pending: it still has statements left.
///
/// Ids rather than pointers into `migrations`, so that the commonest way to
/// call this -- passing a list built on the spot -- cannot hand back
/// references to a vector that has already gone.
[[nodiscard]] std::vector<std::string> pending_migrations(
    driver::Connection& connection, const std::vector<Migration>& migrations);

/// Apply every pending migration, in id order.
///
/// **Atomicity.** On SQLite each migration runs inside a transaction, so one
/// that fails leaves nothing of itself behind. On MySQL and MariaDB it
/// cannot: DDL there causes an implicit commit, so progress is recorded
/// after every statement and a migration that fails resumes from the
/// statement after the last one that succeeded. Either way a migration is
/// only marked complete once all of its statements have run.
///
/// \throws schema_error when two migrations share an id, when a migration
///         has already run with different statements, or when a statement
///         fails -- the last of which carries the engine's own message.
MigrateResult migrate(driver::Connection& connection, const std::vector<Migration>& migrations,
                      const MigrateOptions& options = {});

} // namespace schemata
