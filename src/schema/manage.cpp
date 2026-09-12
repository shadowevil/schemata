#include <schemata/schema/manage.h>

#include <algorithm>
#include <format>

#include <schemata/core/error.h>
#include <schemata/core/identifier.h>
#include <schemata/schema/snapshot.h>

namespace schemata {
namespace {

constexpr std::string_view fingerprint_key = "model_fingerprint";

void create_meta_table(driver::Connection& c) {
    const auto table = quote_identifier(meta_table, c.dialect());

    const auto key   = quote_identifier("key", c.dialect());
    const auto value = quote_identifier("value", c.dialect());

    if (is_mysql_family(c.dialect())) {
        c.execute(std::format(
            "CREATE TABLE IF NOT EXISTS {} ("
            "{} VARCHAR(64) NOT NULL, {} TEXT NOT NULL, PRIMARY KEY ({})"
            ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4",
            table, key, value, key));
    } else {
        c.execute(std::format(
            "CREATE TABLE IF NOT EXISTS {} ({} TEXT NOT NULL PRIMARY KEY, {} TEXT NOT NULL)",
            table, key, value));
    }
}

void record_fingerprint(driver::Connection& c, const std::string& fingerprint) {
    const auto table = quote_identifier(meta_table, c.dialect());

    // Both engines support an upsert, but they spell it differently. Neither
    // spelling interpolates a value: the key and the fingerprint are bound.
    const auto key   = quote_identifier("key", c.dialect());
    const auto value = quote_identifier("value", c.dialect());

    const auto sql =
        is_mysql_family(c.dialect())
            ? std::format("INSERT INTO {} ({}, {}) VALUES (?, ?) "
                          "ON DUPLICATE KEY UPDATE {} = VALUES({})",
                          table, key, value, value, value)
            : std::format("INSERT INTO {} ({}, {}) VALUES (?, ?) "
                          "ON CONFLICT({}) DO UPDATE SET {} = excluded.{}",
                          table, key, value, key, value, value);

    auto stmt = c.prepare(sql);
    stmt->bind(0, fingerprint_key);
    stmt->bind(1, std::string_view{fingerprint});
    (void)stmt->step();
}

/// Refuse a diff that would destroy something without an explicit opt-in.
void guard_destructive(const SchemaDiff& diff, const DiffOptions& options) {
    if (options.allow_destructive) {
        return;
    }
    const auto risky = diff.destructive();
    if (risky.empty()) {
        return;
    }

    std::string detail = std::format(
        "schemata: refusing to apply {} destructive operation(s); "
        "set DiffOptions::allow_destructive for this call if that is intended:\n",
        risky.size());
    for (const SchemaOperation* op : risky) {
        detail += std::format("  - {}\n", op->description);
    }
    throw schema_error(detail);
}

void guard_model(const Model& model, Dialect dialect) {
    const auto problems = model.validate(dialect);
    if (problems.empty()) {
        return;
    }
    std::string detail = std::format("schemata: the model has {} problem(s):\n",
                                     problems.size());
    for (const auto& p : problems) {
        detail += std::format("  - {}\n", p);
    }
    throw schema_error(detail);
}

/// Apply every statement, reporting how many ran.
///
/// An operation with nothing to run is treated as a defect rather than
/// silently skipped: reporting success for work that did not happen is worse
/// than failing.
std::size_t apply(driver::Connection& c, const SchemaDiff& diff) {
    std::size_t applied = 0;
    for (const auto& op : diff.operations) {
        if (op.statements.empty()) {
            throw schema_error(std::format(
                "schemata: operation '{}' on '{}' carries no statements -- {}. "
                "This is a defect in the differ, not something the schema did.",
                to_string(op.kind), op.table, op.description));
        }
        for (const auto& statement : op.statements) {
            c.execute(statement);
            ++applied;
        }
    }
    return applied;
}

[[nodiscard]] bool has_rebuild(const SchemaDiff& diff) {
    return std::any_of(diff.operations.begin(), diff.operations.end(),
                       [](const SchemaOperation& op) {
                           return op.kind == OperationKind::rebuild_table;
                       });
}

/// Whether SQLite is currently enforcing foreign keys on this connection.
///
/// Asked rather than assumed, so that restoring the setting afterwards puts
/// back what was there rather than turning enforcement on for a caller who
/// had deliberately turned it off.
[[nodiscard]] bool foreign_keys_enabled(driver::Connection& c) {
    auto stmt = c.prepare("PRAGMA foreign_keys");
    return stmt->step() && stmt->get_int64(0) != 0;
}

/// Step 9 of the rebuild: prove nothing was orphaned on the way through.
///
/// Enforcement is off while a rebuild runs -- it has to be, since the table
/// is dropped and recreated -- so this is the only thing standing between a
/// rebuild and a quietly broken relationship. Run inside the transaction, so
/// a violation rolls the whole thing back.
void check_foreign_keys(driver::Connection& c) {
    auto stmt = c.prepare("PRAGMA foreign_key_check");

    std::string  detail;
    std::size_t  found = 0;
    while (stmt->step()) {
        ++found;
        if (found <= 5) {
            detail += std::format("  - row {} of '{}' has no parent in '{}'\n",
                                  stmt->get_int64(1), stmt->get_string(0),
                                  stmt->get_string(2));
        }
    }
    if (found == 0) {
        return;
    }
    throw schema_error(std::format(
        "schemata: the table rebuild left {} row(s) with no parent row, so it has been "
        "rolled back:\n{}", found, detail));
}

} // namespace

std::string recorded_fingerprint(driver::Connection& c) {
    try {
        // Identifiers must be quoted for the dialect, not spelled with double
        // quotes: outside ANSI_QUOTES mode MySQL reads "value" as a string
        // literal, so the query would return that text for every row.
        const auto d   = c.dialect();
        auto       stmt = c.prepare(std::format("SELECT {} FROM {} WHERE {} = ?",
                                                quote_identifier("value", d),
                                                quote_identifier(meta_table, d),
                                                quote_identifier("key", d)));
        stmt->bind(0, fingerprint_key);
        if (stmt->step()) {
            return stmt->get_string(0);
        }
    } catch (const database_error&) {
        // No meta table yet, which simply means nothing has been recorded.
        // Distinguishing "absent" from "unreadable" here would cost a second
        // round trip to learn nothing useful: either way the answer is that
        // the live schema has to be read.
        //
        // Only database faults are swallowed. A programmer error -- a bind
        // index out of range, say -- raises std::invalid_argument and passes
        // straight through, because turning that into "nothing recorded"
        // would hide the defect behind a full schema read on every startup.
    }
    return {};
}

SchemaDiff verify_schema(driver::Connection& connection, const Model& model) {
    const auto snapshot = read_schema(connection);
    return diff_schema(model, snapshot, connection.dialect());
}

EnsureResult ensure_schema(driver::Connection& connection, const Model& model,
                           const DiffOptions& options) {
    const auto dialect = connection.dialect();
    guard_model(model, dialect);

    EnsureResult result;

    const auto wanted = model.fingerprint();
    if (!options.ignore_fingerprint && !wanted.empty() &&
        recorded_fingerprint(connection) == wanted) {
        // The schema was last brought in line with this exact model, so there
        // is nothing to read and nothing to do.
        result.skipped_by_fingerprint = true;
        return result;
    }

    const auto snapshot = read_schema(connection);
    result.diff         = diff_schema(model, snapshot, dialect, options);

    guard_destructive(result.diff, options);

    if (is_mysql_family(dialect)) {
        // DDL causes an implicit commit here, so a transaction would be a
        // lie. Statements land one at a time; the fingerprint is written only
        // after all of them succeed, so a failure partway leaves the next run
        // to re-read the schema and finish.
        result.applied = apply(connection, result.diff);
        create_meta_table(connection);
        record_fingerprint(connection, wanted);
        return result;
    }

    // SQLite runs DDL inside a transaction, so the whole diff is atomic.
    //
    // A rebuild needs more than that. It drops and recreates a table, which
    // under live enforcement would either fail or cascade the rows away, so
    // foreign keys go off for the duration and a foreign_key_check proves
    // afterwards that nothing was orphaned. Both pragmas sit outside the
    // transaction, because foreign_keys is a no-op inside one.
    const bool rebuilding = has_rebuild(result.diff);
    const bool restore_fk = rebuilding && foreign_keys_enabled(connection);

    if (restore_fk) {
        connection.execute("PRAGMA foreign_keys=OFF");
    }

    try {
        connection.begin();
        try {
            result.applied = apply(connection, result.diff);
            if (rebuilding) {
                check_foreign_keys(connection);
            }
            create_meta_table(connection);
            record_fingerprint(connection, wanted);
            connection.commit();
        } catch (...) {
            try {
                connection.rollback();
            } catch (...) {
                // The original failure is the one worth reporting.
            }
            throw;
        }
    } catch (...) {
        if (restore_fk) {
            try {
                connection.execute("PRAGMA foreign_keys=ON");
            } catch (...) {
                // Likewise.
            }
        }
        throw;
    }

    if (restore_fk) {
        connection.execute("PRAGMA foreign_keys=ON");
    }

    return result;
}

} // namespace schemata
