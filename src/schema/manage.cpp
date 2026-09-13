#include <schemata/schema/manage.h>

#include "schema_lock.h"

#include <format>
#include <set>
#include <vector>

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

/// Refuse what this particular server cannot store, as opposed to what the
/// dialect cannot express.
///
/// Separate from `Model::validate`, which takes a dialect and has no
/// connection to ask. Only one rule so far, so it is written out rather than
/// put in a table: a table of `(dialect, version) -> feature` is the right
/// shape once there is a second, and this is where it goes.
///
/// The rule: a string column with no declared length renders as `TEXT`, and
/// a `TEXT` column could not carry a default before MySQL 8.0.13 or MariaDB
/// 10.2.1. On an older server the CREATE fails with a message about the
/// column; saying it here names the model instead.
void guard_server(driver::Connection& c, const Model& model,
                  const std::vector<SchemaOperation>& operations) {
    // MariaDB only. The same restriction on MySQL is absolute rather than
    // versioned, so `Model::validate` carries it and this never sees it.
    if (c.dialect() != Dialect::mariadb) {
        return;
    }

    const auto version = parse_server_version(c.server_version());
    if (!version.known()) {
        return;  // it would not say; do not guess
    }
    if (version >= ServerVersion{10, 2, 1}) {
        return;
    }

    // Only the tables this run would actually touch. Gating the whole model
    // would have an old server refuse every call, including ones that emit no
    // DDL at all and ones about entirely unrelated tables.
    std::set<std::string> touched;
    for (const auto& operation : operations) {
        touched.insert(operation.table);
    }

    std::vector<std::string> problems;
    for (const auto& table : model.tables()) {
        if (!touched.contains(table.name)) {
            continue;
        }
        for (const auto& column : table.columns) {
            const bool lob =
                column.allowed.empty() &&
                ((column.type == ColumnType::text &&
                  (!column.max_length || *column.max_length > max_varchar_length)) ||
                 (column.type == ColumnType::blob &&
                  (!column.max_length || *column.max_length > max_varbinary_length)));

            const bool null_default =
                column.default_sql &&
                (*column.default_sql == "NULL" || *column.default_sql == "null");

            if (column.default_sql && !null_default && lob) {
                problems.push_back(std::format(
                    "{}.{} declares a default and renders as {}; MariaDB could not "
                    "give one a default before 10.2.1 and this server reports {}. "
                    "Give the column a max_length so it renders as VARCHAR, or drop "
                    "the default",
                    table.name, column.name,
                    column.type == ColumnType::blob ? "BLOB" : "TEXT",
                    c.server_version()));
            }
        }
    }

    if (problems.empty()) {
        return;
    }

    std::string detail = std::format("schemata: the model asks for {} thing(s) this "
                                     "server cannot store:\n",
                                     problems.size());
    for (const auto& p : problems) {
        detail += std::format("  - {}\n", p);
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

/// The tables this diff rebuilds, in the order it rebuilds them.
[[nodiscard]] std::vector<std::string> rebuilt_tables(const SchemaDiff& diff) {
    std::vector<std::string> tables;
    for (const auto& op : diff.operations) {
        if (op.kind == OperationKind::rebuild_table) {
            tables.push_back(op.table);
        }
    }
    return tables;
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
///
/// Scoped to the tables that were actually rebuilt. The bare
/// `PRAGMA foreign_key_check` walks the entire database, so one orphan row
/// left in an unrelated table -- by another tool, or by a period with
/// enforcement switched off -- would blame the rebuild for it and block
/// every future schema change with a message naming the wrong table.
void check_foreign_keys(driver::Connection& c, const std::vector<std::string>& tables) {
    std::string detail;
    std::size_t found = 0;

    for (const auto& table : tables) {
        auto stmt = c.prepare(std::format("PRAGMA foreign_key_check({})",
                                          quote_identifier(table, c.dialect())));
        while (stmt->step()) {
            ++found;
            if (found <= 5) {
                detail += std::format("  - row {} of '{}' has no parent in '{}'\n",
                                      stmt->get_int64(1), stmt->get_string(0),
                                      stmt->get_string(2));
            }
        }
    }

    if (found == 0) {
        return;
    }
    throw schema_error(std::format(
        "schemata: the table rebuild left {} row(s) with no parent row, so it has been "
        "rolled back:\n{}", found, detail));
}

/// Refuse schema work inside a transaction the caller owns.
///
/// On the MySQL family DDL commits implicitly, so a `CREATE TABLE` issued
/// inside a transaction ends it -- silently, and taking with it whatever the
/// caller had done so far. The rollback they issue afterwards then rolls back
/// nothing, while every guard above this one still believes the transaction
/// was open. That is how one row becomes two: the work is committed by the
/// DDL and put back as pending by the rollback.
///
/// SQLite would nest a BEGIN here instead and be refused, so the refusal is
/// unconditional: one rule, said once, rather than an engine-dependent
/// surprise.
void refuse_inside_a_transaction(const driver::Connection& connection,
                                 std::string_view          what) {
    if (!connection.in_transaction()) {
        return;
    }
    throw schema_error(std::format(
        "schemata: {} cannot run inside a transaction you opened. On MySQL and MariaDB "
        "DDL commits implicitly, so the schema change would end your transaction without "
        "saying so and a later rollback would silently do nothing. Finish the "
        "transaction first, then change the schema.",
        what));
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
    // The same gate ensure_schema applies, and for the same reason. Without
    // it the two disagreed about whether a model was usable at all: a schema
    // could be read, scaffolded correctly, attested here as a perfect match,
    // and then refused outright by ensure_schema. A deploy gate that passes
    // what the deploy will reject is worse than one that fails.
    guard_model(model, connection.dialect());

    const auto snapshot = read_schema(connection);
    return diff_schema(model, snapshot, connection.dialect());
}

EnsureResult ensure_schema(driver::Connection& connection, const Model& model,
                           const DiffOptions& options) {
    refuse_inside_a_transaction(connection, "ensure_schema()");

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

    // Held for the read and everything that follows from it. Without it two
    // replicas starting together both read the same schema, both compute the
    // same work, and both do it -- and the losers surface a raw engine error
    // from a call the documentation recommends leaving on in production,
    // which is exactly the configuration that runs it on every replica at
    // once. migrate() has always taken this; ensure_schema took nothing.
    const detail::SchemaLock lock(connection, options.lock_timeout_seconds,
                                  "building the schema of");

    const auto snapshot = read_schema(connection);
    result.diff         = diff_schema(model, snapshot, dialect, options);

    // After the diff, so it judges what this run would actually change. An
    // old server is a reason to refuse the column it cannot store, not a
    // reason to refuse every schema change anywhere in the model -- including
    // the ones that emit nothing at all.
    guard_server(connection, model, result.diff.operations);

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
    const auto rebuilding = rebuilt_tables(result.diff);
    const bool restore_fk  = !rebuilding.empty() && foreign_keys_enabled(connection);

    if (!rebuilding.empty()) {
        // Both of these are connection state rather than schema, so neither
        // belongs in an operation's statement list: a pragma left behind by a
        // statement that threw is not undone by a rollback, and a connection
        // handed back to the pool would carry it into unrelated work.
        //
        // foreign_keys, because a rebuild drops and recreates a table and
        // live enforcement would either refuse it or cascade the rows away.
        // It sits outside the transaction, being a no-op inside one.
        //
        // legacy_alter_table, because from 3.25 onwards SQLite rewrites
        // references to a renamed table inside views and triggers, and errors
        // outright on a view left pointing at the table just dropped. The
        // rename in a rebuild has to be a rename and nothing else.
        if (restore_fk) {
            connection.execute("PRAGMA foreign_keys=OFF");
        }
        connection.execute("PRAGMA legacy_alter_table=ON");
    }

    const auto restore_pragmas = [&] {
        if (rebuilding.empty()) {
            return;
        }
        try {
            connection.execute("PRAGMA legacy_alter_table=OFF");
        } catch (...) {
            // The original failure, if there is one, is what matters.
        }
        if (restore_fk) {
            try {
                connection.execute("PRAGMA foreign_keys=ON");
            } catch (...) {
                // Likewise.
            }
        }
    };

    try {
        connection.begin();
        try {
            result.applied = apply(connection, result.diff);
            if (!rebuilding.empty()) {
                check_foreign_keys(connection, rebuilding);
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
        restore_pragmas();
        throw;
    }

    restore_pragmas();
    return result;
}

} // namespace schemata
