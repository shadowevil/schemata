#include <schemata/schema/migrate.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <format>
#include <map>
#include <set>

#include <schemata/core/error.h>
#include <schemata/core/hash.h>
#include <schemata/core/identifier.h>
#include <schemata/core/value.h>
#include <schemata/sql/dialect.h>

namespace schemata {
namespace {

/// Create the history table if it is not there.
///
/// Named columns rather than a blob: the point of this table is that a
/// person can read it when a deploy has gone wrong, without the library.
void create_history_table(driver::Connection& c) {
    const auto d = c.dialect();

    const auto table    = quote_identifier(migrations_table, d);
    const auto id       = quote_identifier("id", d);
    const auto applied  = quote_identifier("applied_at", d);
    const auto checksum = quote_identifier("checksum", d);
    const auto steps    = quote_identifier("steps", d);
    const auto complete = quote_identifier("complete", d);

    if (is_mysql_family(d)) {
        c.execute(std::format(
            "CREATE TABLE IF NOT EXISTS {} ("
            "{} VARCHAR(190) NOT NULL, {} VARCHAR(32) NOT NULL, "
            "{} VARCHAR(32) NOT NULL, {} INT NOT NULL, {} TINYINT(1) NOT NULL, "
            "PRIMARY KEY ({})"
            ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4",
            table, id, applied, checksum, steps, complete, id));
        return;
    }

    c.execute(std::format(
        "CREATE TABLE IF NOT EXISTS {} ("
        "{} TEXT NOT NULL PRIMARY KEY, {} TEXT NOT NULL, {} TEXT NOT NULL, "
        "{} INTEGER NOT NULL, {} INTEGER NOT NULL)",
        table, id, applied, checksum, steps, complete));
}

/// Lowercase the ASCII letters and nothing else.
///
/// Deliberately not std::tolower, which follows the host program's global C
/// locale -- something a library has no control over. Under tr_TR on glibc it
/// maps 'I' to a dotless i, so two migration ids that the server's collation
/// calls the same would stop folding together here.
[[nodiscard]] std::string lower(std::string_view text) {
    std::string out(text);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return out;
}

/// True when `sql` holds more than one statement.
///
/// Scans rather than parses: the only thing that matters is whether a
/// semicolon is reached outside a literal, an identifier or a comment, with
/// something other than whitespace after it. A trailing semicolon is one
/// statement.
///
/// Quoting covers both families at once, which is deliberate -- a string this
/// rejects is one the two engines would disagree about, and disagreeing is
/// the thing being prevented. `"` is a string on MySQL and an identifier on
/// SQLite; either way its contents are not statement boundaries.
[[nodiscard]] bool holds_multiple_statements(std::string_view sql) {
    bool separated = false;

    for (std::size_t i = 0; i < sql.size(); ++i) {
        const char ch = sql[i];

        if (ch == '-' && i + 1 < sql.size() && sql[i + 1] == '-') {
            while (i < sql.size() && sql[i] != '\n') {
                ++i;
            }
            continue;
        }
        if (ch == '#') {  // MySQL's other line comment
            while (i < sql.size() && sql[i] != '\n') {
                ++i;
            }
            continue;
        }
        if (ch == '/' && i + 1 < sql.size() && sql[i + 1] == '*') {
            i += 2;
            while (i + 1 < sql.size() && !(sql[i] == '*' && sql[i + 1] == '/')) {
                ++i;
            }
            ++i;
            continue;
        }

        if (ch == '\'' || ch == '"' || ch == '`') {
            const char quote = ch;
            ++i;
            while (i < sql.size()) {
                // A backslash escape is MySQL's default and harmless to
                // honour on SQLite, where a backslash is an ordinary
                // character and the doubled-quote form is what gets used.
                if (sql[i] == '\\' && quote != '`' && i + 1 < sql.size()) {
                    i += 2;
                    continue;
                }
                if (sql[i] == quote) {
                    if (i + 1 < sql.size() && sql[i + 1] == quote) {
                        i += 2;
                        continue;
                    }
                    break;
                }
                ++i;
            }
            continue;
        }
        if (ch == '[') {  // SQLite's bracket-quoted identifier
            while (i < sql.size() && sql[i] != ']') {
                ++i;
            }
            continue;
        }

        if (ch == ';') {
            separated = true;
            continue;
        }

        const bool blank = ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n';
        if (separated && !blank) {
            return true;
        }
    }

    return false;
}

[[nodiscard]] std::string now_utc() {
    return format_timestamp(std::chrono::time_point_cast<std::chrono::microseconds>(
        std::chrono::system_clock::now()));
}

void insert_record(driver::Connection& c, const Migration& migration) {
    const auto d = c.dialect();
    auto stmt = c.prepare(std::format(
        "INSERT INTO {} ({}, {}, {}, {}, {}) VALUES (?, ?, ?, ?, ?)",
        quote_identifier(migrations_table, d), quote_identifier("id", d),
        quote_identifier("applied_at", d), quote_identifier("checksum", d),
        quote_identifier("steps", d), quote_identifier("complete", d)));

    const auto timestamp = now_utc();
    const auto checksum  = migration_checksum(migration);

    stmt->bind(0, std::string_view{migration.id});
    stmt->bind(1, std::string_view{timestamp});
    stmt->bind(2, std::string_view{checksum});
    stmt->bind(3, std::int64_t{0});
    stmt->bind(4, std::int64_t{0});
    (void)stmt->step();
}

void record_progress(driver::Connection& c, const std::string& id, std::size_t steps,
                     bool complete) {
    const auto d = c.dialect();
    auto stmt = c.prepare(std::format("UPDATE {} SET {} = ?, {} = ? WHERE {} = ?",
                                      quote_identifier(migrations_table, d),
                                      quote_identifier("steps", d),
                                      quote_identifier("complete", d),
                                      quote_identifier("id", d)));
    stmt->bind(0, static_cast<std::int64_t>(steps));
    stmt->bind(1, complete ? std::int64_t{1} : std::int64_t{0});
    stmt->bind(2, std::string_view{id});
    (void)stmt->step();

    // Every call here changes a value, so nothing matched means the row is
    // not there -- someone truncated the history table underneath a running
    // migration. Carrying on would apply statements nothing is recording.
    if (c.affected_rows() == 0) {
        throw schema_error(std::format(
            "schemata: the history row for migration '{}' vanished while it was "
            "running; something else is writing to {}",
            id, migrations_table));
    }
}

/// Point the record at what the migration says now, keeping its progress.
///
/// For a migration that has already finished. Only reached with
/// `allow_changed`, which is the caller saying the edit is deliberate --
/// a finished migration is not going to run again, so the only thing left to
/// do about the edit is stop reporting it. Progress stays as it is because it
/// is already complete and correct.
void record_checksum(driver::Connection& c, const std::string& id,
                     const std::string& checksum) {
    const auto d = c.dialect();
    auto stmt = c.prepare(std::format("UPDATE {} SET {} = ? WHERE {} = ?",
                                      quote_identifier(migrations_table, d),
                                      quote_identifier("checksum", d),
                                      quote_identifier("id", d)));
    stmt->bind(0, std::string_view{checksum});
    stmt->bind(1, std::string_view{id});
    (void)stmt->step();
}

/// Point the record at what the migration says now, and forget its progress.
///
/// Only reached with `allow_changed`, which is the caller saying the edit is
/// deliberate. Leaving the old hash would report the migration as changed
/// forever afterwards.
///
/// Resetting `steps` in the same statement is the part that matters. The
/// recorded count measured statements of a version that no longer exists, so
/// as resume progress against the new list it is meaningless -- and once the
/// checksum matches again, a later run would honour it and skip that many
/// statements that have never run, then mark the migration complete. A
/// backfill lost that way leaves no trace at all: the history reads clean and
/// nothing is pending.
void record_restart(driver::Connection& c, const std::string& id,
                    const std::string& checksum) {
    const auto d = c.dialect();
    auto stmt = c.prepare(std::format("UPDATE {} SET {} = ?, {} = 0, {} = 0 WHERE {} = ?",
                                      quote_identifier(migrations_table, d),
                                      quote_identifier("checksum", d),
                                      quote_identifier("steps", d),
                                      quote_identifier("complete", d),
                                      quote_identifier("id", d)));
    stmt->bind(0, std::string_view{checksum});
    stmt->bind(1, std::string_view{id});
    (void)stmt->step();
}

/// Those that have not completely run, in the order they would run in.
///
/// A migration that died partway is pending: it still has statements left.
[[nodiscard]] std::vector<const Migration*> pending_from(
    const std::vector<Migration>&                  migrations,
    const std::map<std::string, AppliedMigration>& records) {
    std::vector<const Migration*> pending;
    for (const auto& migration : migrations) {
        const auto record = records.find(migration.id);
        if (record != records.end() && record->second.complete) {
            continue;
        }
        pending.push_back(&migration);
    }

    std::sort(pending.begin(), pending.end(),
              [](const Migration* a, const Migration* b) { return a->id < b->id; });
    return pending;
}

/// Whether the history table is there.
///
/// Asked outright rather than inferred from a failed SELECT. Treating every
/// database fault as "nothing has ever run" turns a dropped connection or a
/// missing SELECT grant into a report that the database is empty -- and then
/// `migrate()` tries to apply the whole history again from scratch.
[[nodiscard]] bool history_table_exists(driver::Connection& c) {
    const auto d = c.dialect();
    auto stmt = c.prepare(
        is_mysql_family(d)
            ? "SELECT 1 FROM information_schema.TABLES "
              "WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = ?"
            : "SELECT 1 FROM sqlite_master WHERE type = 'table' AND name = ?");
    stmt->bind(0, std::string_view{migrations_table});
    return stmt->step();
}

/// What the database says about each migration, by id.
[[nodiscard]] std::map<std::string, AppliedMigration> history(driver::Connection& c) {
    std::map<std::string, AppliedMigration> records;
    for (auto& record : applied_migrations(c)) {
        records.emplace(record.id, std::move(record));
    }
    return records;
}

/// Refuse a list that cannot be applied, before anything is applied.
///
/// Checked up front rather than as each migration comes round, so a run
/// either goes all the way or changes nothing -- a list that would stop
/// halfway through on a duplicate id is worse than one that never starts.
void guard_list(const std::vector<Migration>& migrations,
                const std::map<std::string, AppliedMigration>& records,
                const MigrateOptions& options) {
    // Folded, because the history table's primary key is compared under the
    // server's collation. utf8mb4_0900_ai_ci -- MySQL 8's default -- ignores
    // case and accents, so '0001_Users' and '0001_users' are two ids in C++
    // and one row in the database. Left to the engine it surfaces as a
    // duplicate-key error partway through the run, after the earlier
    // migration's DDL has already committed.
    std::map<std::string, std::string> seen;
    for (const auto& migration : migrations) {
        if (migration.id.empty()) {
            throw schema_error("schemata: a migration has no id; the id is how the "
                               "database records that it has run");
        }
        if (migration.id.size() > max_migration_id_length) {
            throw schema_error(std::format(
                "schemata: migration id '{}' is {} characters; the history table "
                "records at most {}. SQLite would take it and the MySQL family would "
                "refuse it partway through the run.",
                migration.id, migration.id.size(), max_migration_id_length));
        }

        const auto folded  = lower(migration.id);
        const auto claimed = seen.emplace(folded, migration.id);
        if (!claimed.second) {
            if (claimed.first->second == migration.id) {
                throw schema_error(std::format(
                    "schemata: two migrations share the id '{}'; ids are what the "
                    "history table is keyed on, so they have to be unique",
                    migration.id));
            }
            throw schema_error(std::format(
                "schemata: migrations '{}' and '{}' differ only in case. The history "
                "table compares ids under the server's collation, which on MySQL "
                "ignores case, so these are two migrations here and one row there.",
                claimed.first->second, migration.id));
        }

        for (const auto& statement : migration.statements) {
            if (holds_multiple_statements(statement)) {
                throw schema_error(std::format(
                    "schemata: a statement of migration '{}' holds more than one "
                    "statement. SQLite would run them all and the MySQL family would "
                    "reject the string outright; split them into separate entries so "
                    "both engines do the same thing and the recorded step count means "
                    "what it says.",
                    migration.id));
            }
        }
    }

    // A new migration that sorts before one already applied would run against
    // a database the later one has already changed, leaving a state a fresh
    // build never produces.
    if (!options.allow_out_of_order) {
        std::string highest;
        for (const auto& [id, record] : records) {
            if (record.complete && id > highest) {
                highest = id;
            }
        }
        for (const auto& migration : migrations) {
            if (highest.empty() || migration.id >= highest) {
                continue;
            }
            if (records.find(migration.id) != records.end()) {
                continue;  // already known to the database, wherever it sorts
            }
            throw schema_error(std::format(
                "schemata: migration '{}' has never run but sorts before '{}', which "
                "has. Applying it now would build a state a fresh database would "
                "never reach -- the usual cause is two branches adding migrations at "
                "once. Renumber it to sort last, or set "
                "MigrateOptions::allow_out_of_order if the order genuinely does not "
                "matter.",
                migration.id, highest));
        }
    }

    if (options.allow_changed) {
        return;
    }

    for (const auto& migration : migrations) {
        const auto record = records.find(migration.id);
        if (record == records.end()) {
            continue;  // never ran
        }
        const auto checksum = migration_checksum(migration);
        if (record->second.checksum == checksum) {
            continue;
        }

        if (record->second.complete) {
            throw schema_error(std::format(
                "schemata: migration '{}' has already run, but its statements have "
                "changed since ({} recorded, {} now). The database holds what it used "
                "to say and nothing will ever apply the difference: write a new "
                "migration, or set MigrateOptions::allow_changed if the edit genuinely "
                "changes nothing.",
                migration.id, record->second.checksum, checksum));
        }

        // Partly applied, and edited since. Resuming would start at a
        // statement index counted against a version that no longer exists,
        // so the index means nothing and skipping that many statements would
        // be a guess.
        throw schema_error(std::format(
            "schemata: migration '{}' stopped after {} statement(s) and has been edited "
            "since. Statement {} of the version the database got through is not "
            "necessarily statement {} of this one. Put the statements back and let it "
            "finish, or set MigrateOptions::allow_changed to run it again from the "
            "start.",
            migration.id, record->second.steps, record->second.steps,
            record->second.steps));
    }
}

/// Run one migration's remaining statements.
///
/// \param from the statement to start at, which is how a migration that died
///        partway on the MySQL family picks up where it stopped.
std::size_t apply_one(driver::Connection& c, const Migration& migration, std::size_t from) {
    if (from >= migration.statements.size()) {
        // Nothing left to run: either the migration has no statements at all,
        // or an edit made it shorter than the progress already recorded
        // against it. Recording completion here is what stops the second case
        // from staying pending forever while every run reports it as applied.
        record_progress(c, migration.id, migration.statements.size(), true);
        return 0;
    }

    std::size_t ran = 0;

    if (!is_mysql_family(c.dialect())) {
        // The whole run is already inside one transaction on SQLite, so there
        // is no progress worth recording along the way: either all of it
        // commits or none of it does.
        for (std::size_t i = from; i < migration.statements.size(); ++i) {
            c.execute(migration.statements[i]);
            ++ran;
        }
        record_progress(c, migration.id, migration.statements.size(), true);
        return ran;
    }

    // DDL on the MySQL family commits as it goes, so a transaction here would
    // be a lie. Progress is recorded after every statement instead, and a
    // migration that fails resumes from the statement after the last one
    // recorded.
    for (std::size_t i = from; i < migration.statements.size(); ++i) {
        c.execute(migration.statements[i]);
        ++ran;
        record_progress(c, migration.id, i + 1, i + 1 == migration.statements.size());
    }
    return ran;
}

/// Hold off every other process for the length of the run.
///
/// Without this, two replicas starting together both read the same unfinished
/// migration, both compute no progress against it, and both apply it. A
/// backfill runs twice and the history reads perfectly clean afterwards.
class MigrationLock {
public:
    MigrationLock(driver::Connection& c, const MigrateOptions& options) : c_(c) {
        if (!is_mysql_family(c.dialect())) {
            // SQLite takes the database's write lock at BEGIN IMMEDIATE, which
            // `migrate()` has already done -- one writer at a time is what the
            // file format guarantees. How long a second process waits for it
            // is the connection's own busy timeout.
            return;
        }

        auto stmt = c.prepare(std::format("SELECT GET_LOCK({}, ?)", lock_name_sql));
        stmt->bind(0, static_cast<std::int64_t>(options.lock_timeout_seconds));

        // GET_LOCK returns 1 when it has the lock, 0 on timeout, NULL on
        // error. Only 1 is good enough to go on.
        const bool held = stmt->step() && !stmt->is_null(0) && stmt->get_int64(0) == 1;
        if (!held) {
            throw schema_error(std::format(
                "schemata: another process is applying migrations to this database and "
                "did not finish within {}s. Migrations run one at a time, so that two "
                "replicas starting together cannot both apply the same one.",
                options.lock_timeout_seconds));
        }
        held_ = true;
    }

    ~MigrationLock() {
        if (!held_) {
            return;
        }
        try {
            auto stmt = c_.prepare(std::format("SELECT RELEASE_LOCK({})", lock_name_sql));
            (void)stmt->step();
        } catch (...) {
            // The lock is held by the connection and goes when it does, so a
            // failure here outlives nothing. Throwing from a destructor would
            // replace whatever actually went wrong during the run.
        }
    }

    MigrationLock(const MigrationLock&)            = delete;
    MigrationLock& operator=(const MigrationLock&) = delete;

private:
    /// Named after the schema, not the server. `GET_LOCK` names are
    /// server-wide, so without this two databases on one server could not
    /// migrate at the same time. Hashed because a lock name is capped at 64
    /// characters and a schema name can be 64 on its own.
    static constexpr std::string_view lock_name_sql =
        "CONCAT('schemata_migrate_', MD5(IFNULL(DATABASE(), '')))";

    driver::Connection& c_;
    bool                held_ = false;
};

} // namespace

// ---------------------------------------------------------------------------

std::string migration_checksum(const Migration& migration) {
    // The id is hashed with the statements, so moving a body of SQL to a
    // different id reads as a different migration rather than as the same
    // one edited.
    detail::Fnv1a hash;
    hash.add(migration.id);
    for (const auto& statement : migration.statements) {
        hash.add(statement);
    }
    return hash.hex();
}

std::vector<AppliedMigration> applied_migrations(driver::Connection& c) {
    std::vector<AppliedMigration> records;

    // No history table means nothing has ever run, which is a state rather
    // than a fault. Everything else -- a dropped connection, a missing grant,
    // a history table someone has altered -- is a real failure and is left to
    // propagate. Reporting those as an empty history would have `migrate()`
    // decide the database is fresh and start applying from the beginning.
    if (!history_table_exists(c)) {
        return records;
    }

    const auto d = c.dialect();
    auto stmt = c.prepare(std::format(
        "SELECT {}, {}, {}, {}, {} FROM {}", quote_identifier("id", d),
        quote_identifier("applied_at", d), quote_identifier("checksum", d),
        quote_identifier("steps", d), quote_identifier("complete", d),
        quote_identifier(migrations_table, d)));

    while (stmt->step()) {
        AppliedMigration record;
        record.id         = stmt->get_string(0);
        record.applied_at = stmt->get_string(1);
        record.checksum   = stmt->get_string(2);
        record.steps      = static_cast<std::size_t>(stmt->get_int64(3));
        record.complete   = stmt->get_int64(4) != 0;
        records.push_back(std::move(record));
    }

    // Ordered here rather than by the engine. `ORDER BY id` sorts under the
    // column's collation, which is not byte order -- on MySQL 8 an underscore
    // sorts differently from the way `pending_from` compares the same ids --
    // so the two would disagree about what "in order" means.
    std::sort(records.begin(), records.end(),
              [](const AppliedMigration& a, const AppliedMigration& b) {
                  return a.id < b.id;
              });

    return records;
}

std::vector<std::string> pending_migrations(driver::Connection&           c,
                                            const std::vector<Migration>& migrations) {
    std::vector<std::string> ids;
    for (const Migration* migration : pending_from(migrations, history(c))) {
        ids.push_back(migration->id);
    }
    return ids;
}

/// Everything `migrate()` does once it holds the lock.
///
/// Split out so the lock and the transaction have one place to be taken and
/// one place to be let go, whichever way this returns.
MigrateResult migrate_locked(driver::Connection& c, const std::vector<Migration>& migrations,
                             const MigrateOptions& options) {
    MigrateResult result;

    create_history_table(c);

    // Read after the lock is held, never before. History read outside the
    // lock is a description of what some other process was partway through
    // changing.
    const auto records = history(c);
    guard_list(migrations, records, options);

    if (options.allow_changed) {
        // A migration that has already finished is not going to run again, so
        // the only thing left to do about a deliberate edit is stop reporting
        // it. Without this the next run would refuse all over again.
        for (const auto& migration : migrations) {
            const auto record = records.find(migration.id);
            if (record == records.end() || !record->second.complete) {
                continue;
            }
            const auto checksum = migration_checksum(migration);
            if (record->second.checksum != checksum) {
                record_checksum(c, migration.id, checksum);
            }
        }
    }

    for (const Migration* migration : pending_from(migrations, records)) {
        const auto  record = records.find(migration->id);
        std::size_t from   = 0;

        if (record == records.end()) {
            insert_record(c, *migration);
        } else {
            const auto checksum = migration_checksum(*migration);
            if (record->second.checksum == checksum) {
                // Resuming exactly where it stopped.
                from = std::min(record->second.steps, migration->statements.size());
            } else {
                // Only reachable with allow_changed, which guard_list has
                // already checked. The recorded progress counts statements of
                // a version that no longer exists, so the record is put back
                // to nothing and the migration starts again from its first
                // statement. Resetting the progress is the load-bearing half:
                // leaving it would have the next run -- whose checksum now
                // matches -- honour it as resume progress and skip that many
                // statements of the new version that have never run.
                record_restart(c, migration->id, checksum);
            }
        }

        result.statements += apply_one(c, *migration, from);
        result.applied.push_back(migration->id);
    }

    return result;
}

MigrateResult migrate(driver::Connection& c, const std::vector<Migration>& migrations,
                      const MigrateOptions& options) {
    MigrateResult result;
    if (migrations.empty()) {
        return result;
    }

    if (options.dry_run) {
        // Reads and reports. It writes nothing, so it neither takes the lock
        // nor creates the history table -- asking what would run must not be
        // a thing that changes the database, and must not block on a run
        // already in progress.
        const auto records = history(c);
        guard_list(migrations, records, options);
        for (const Migration* migration : pending_from(migrations, records)) {
            result.applied.push_back(migration->id);
        }
        return result;
    }

    if (is_mysql_family(c.dialect())) {
        const MigrationLock lock(c, options);
        return migrate_locked(c, migrations, options);
    }

    // SQLite runs the whole thing in one transaction, which is both the
    // atomicity and the mutual exclusion: BEGIN IMMEDIATE takes the
    // database's single write lock up front, so a second process waits on
    // its busy timeout rather than applying anything twice.
    c.begin();
    try {
        // `PRAGMA foreign_keys` is a no-op inside a transaction, so a
        // migration doing a manual table rebuild cannot turn enforcement off
        // the way the 12-step procedure asks. Deferring is the in-transaction
        // equivalent: checks are held to COMMIT, by which point a rebuild has
        // put the rows back. It falls away on its own at the end of the
        // transaction.
        c.execute("PRAGMA defer_foreign_keys = ON");

        result = migrate_locked(c, migrations, options);
        c.commit();
    } catch (...) {
        try {
            c.rollback();
        } catch (...) {
            // The original failure is the one worth reporting.
        }
        throw;
    }

    return result;
}

} // namespace schemata
