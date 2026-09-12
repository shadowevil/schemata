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
}

/// Point the record at what the migration says now.
///
/// Only reached with `allow_changed`, which is the caller saying the edit is
/// deliberate. Leaving the old hash would report the migration as changed
/// forever afterwards.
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
    std::set<std::string> seen;
    for (const auto& migration : migrations) {
        if (migration.id.empty()) {
            throw schema_error("schemata: a migration has no id; the id is how the "
                               "database records that it has run");
        }
        if (!seen.insert(migration.id).second) {
            throw schema_error(std::format(
                "schemata: two migrations share the id '{}'; ids are what the history "
                "table is keyed on, so they have to be unique",
                migration.id));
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
    const bool transactional = !is_mysql_family(c.dialect());

    std::size_t ran = 0;

    if (transactional) {
        // SQLite runs DDL inside a transaction, so the whole migration is
        // atomic and there is no progress worth recording along the way.
        c.begin();
        try {
            for (std::size_t i = from; i < migration.statements.size(); ++i) {
                c.execute(migration.statements[i]);
                ++ran;
            }
            record_progress(c, migration.id, migration.statements.size(), true);
            c.commit();
        } catch (...) {
            try {
                c.rollback();
            } catch (...) {
                // The original failure is the one worth reporting.
            }
            throw;
        }
        return ran;
    }

    // DDL on the MySQL family commits as it goes, so a transaction here would
    // be a lie. Progress is recorded after every statement instead, and a
    // migration that fails resumes from the statement after the last one that
    // got through.
    for (std::size_t i = from; i < migration.statements.size(); ++i) {
        c.execute(migration.statements[i]);
        ++ran;
        record_progress(c, migration.id, i + 1, i + 1 == migration.statements.size());
    }
    if (migration.statements.empty()) {
        record_progress(c, migration.id, 0, true);
    }
    return ran;
}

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

    try {
        const auto d = c.dialect();
        auto stmt = c.prepare(std::format(
            "SELECT {}, {}, {}, {}, {} FROM {} ORDER BY {}", quote_identifier("id", d),
            quote_identifier("applied_at", d), quote_identifier("checksum", d),
            quote_identifier("steps", d), quote_identifier("complete", d),
            quote_identifier(migrations_table, d), quote_identifier("id", d)));

        while (stmt->step()) {
            AppliedMigration record;
            record.id         = stmt->get_string(0);
            record.applied_at = stmt->get_string(1);
            record.checksum   = stmt->get_string(2);
            record.steps      = static_cast<std::size_t>(stmt->get_int64(3));
            record.complete   = stmt->get_int64(4) != 0;
            records.push_back(std::move(record));
        }
    } catch (const database_error&) {
        // No history table, which simply means nothing has ever run. Only
        // database faults are swallowed: a programmer error passes straight
        // through rather than being reported as an empty history.
    }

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

MigrateResult migrate(driver::Connection& c, const std::vector<Migration>& migrations,
                      const MigrateOptions& options) {
    MigrateResult result;
    if (migrations.empty()) {
        return result;
    }

    const auto records = history(c);
    guard_list(migrations, records, options);

    const auto pending = pending_from(migrations, records);

    if (options.dry_run) {
        for (const Migration* migration : pending) {
            result.applied.push_back(migration->id);
        }
        return result;
    }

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

    if (pending.empty()) {
        return result;
    }

    create_history_table(c);

    for (const Migration* migration : pending) {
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
                // a version that no longer exists, so it starts again.
                record_checksum(c, migration->id, checksum);
            }
        }

        result.statements += apply_one(c, *migration, from);
        result.applied.push_back(migration->id);
    }

    return result;
}

} // namespace schemata
