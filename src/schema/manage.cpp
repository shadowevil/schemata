#include <schemata/schema/manage.h>

#include "bookkeeping.h"
#include "schema_lock.h"

#include <algorithm>
#include <cstdint>
#include <format>
#include <map>
#include <set>
#include <utility>
#include <vector>

#include <schemata/core/error.h>
#include <schemata/core/identifier.h>
#include <schemata/schema/snapshot.h>
#include <schemata/sql/ddl.h>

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
            "CREATE TABLE IF NOT EXISTS {} ({} TEXT NOT NULL PRIMARY KEY, {} TEXT NOT NULL){}",
            table, key, value, detail::sqlite_strict_suffix(c)));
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

/// Record the fingerprint, unless it is already the one recorded.
///
/// A run with nothing to do -- asked to ignore the fingerprint, or pointed at
/// a database already aligned under another name for the same model -- still
/// rewrote the row, so a call that reported nothing applied had modified the
/// database all the same. A deploy gate that runs `ensure_schema` against a
/// read-mostly file noticed.
void settle_fingerprint(driver::Connection& c, const std::string& wanted) {
    if (recorded_fingerprint(c) == wanted) {
        return;
    }
    create_meta_table(c);
    record_fingerprint(c, wanted);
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
/// connection to ask. Two rules so far, so they are written out rather than
/// put in a table: a table of `(dialect, version) -> feature` is the right
/// shape once there is a third, and this is where it goes.
///
/// The first: a string column with no declared length renders as `TEXT`, and
/// a `TEXT` column could not carry a default before MySQL 8.0.13 or MariaDB
/// 10.2.1. On an older server the CREATE fails with a message about the
/// column; saying it here names the model instead.
///
/// The second: MySQL before 8.0.16 *accepts* a CHECK constraint and enforces
/// nothing. Not an error, not a warning -- the clause is parsed and dropped.
/// Which makes it the worst kind of unsupported: `ensure_schema` would report
/// the table created, the constraint would not exist, the rows it was meant
/// to refuse would go in, and the next run would read the table back, find
/// the CHECK missing and propose adding it again, for ever. MariaDB has
/// enforced them since 10.2.1, well under this library's own floor, so only
/// MySQL is asked.
void guard_server(driver::Connection& c, const Model& model,
                  const std::vector<SchemaOperation>& operations) {
    if (!is_mysql_family(c.dialect())) {
        return;
    }

    const auto version = parse_server_version(c.server_version());
    if (!version.known()) {
        return;  // it would not say; do not guess
    }

    // MariaDB only. The same restriction on MySQL is absolute rather than
    // versioned, so `Model::validate` carries it and this never sees it.
    const bool defaults_on_lobs =
        c.dialect() == Dialect::mariadb && version < ServerVersion{10, 2, 1};
    const bool checks_enforced =
        c.dialect() != Dialect::mysql || version >= ServerVersion{8, 0, 16};

    if (!defaults_on_lobs && checks_enforced) {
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

        if (!checks_enforced) {
            for (const auto& column : table.columns) {
                if (column.check) {
                    problems.push_back(std::format(
                        "{}.{} declares a CHECK; MySQL parsed and ignored CHECK "
                        "constraints before 8.0.16 and this server reports {}, so the "
                        "rule would be reported as applied and enforce nothing",
                        table.name, column.name, c.server_version()));
                }
            }
            for (const auto& check : table.checks) {
                problems.push_back(std::format(
                    "'{}' on {} declares a CHECK; MySQL parsed and ignored CHECK "
                    "constraints before 8.0.16 and this server reports {}, so the "
                    "rule would be reported as applied and enforce nothing",
                    check.name, table.name, c.server_version()));
            }
        }

        if (!defaults_on_lobs) {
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

/// Refuse a STRICT table the SQLite in use cannot create.
///
/// STRICT arrived in 3.37; before it, `) STRICT` is a syntax error, and a
/// model asking for one could only ever drift. Every table is named, whether
/// or not this run touches it, because on such a SQLite none of them can be
/// what the model says. Needs the snapshot, which carries the version, so it
/// runs after the read -- in `verify_schema()` as well.
void guard_strict_tables(driver::Connection& c, const SchemaSnapshot& snapshot,
                         const Model& model) {
    if (is_mysql_family(c.dialect()) || snapshot.strict_tables) {
        return;
    }
    std::string names;
    for (const auto& table : model.tables()) {
        if (table.strict) {
            names += std::format("{}'{}'", names.empty() ? "" : ", ", table.name);
        }
    }
    if (names.empty()) {
        return;
    }
    throw schema_error(std::format(
        "schemata: the model declares {} STRICT, which SQLite added in 3.37.0; this "
        "connection reports SQLite {}",
        names, c.server_version()));
}

/// Refuse a model foreign key on or to a table whose storage engine does not
/// enforce foreign keys.
///
/// Schemata creates every table on InnoDB, because that is the engine that
/// has them. A table moved to MyISAM, Aria or MEMORY out of band still takes
/// `ADD CONSTRAINT ... FOREIGN KEY` without complaint and keeps nothing but an
/// index, so the key the model asked for was reported applied, never existed,
/// let orphan rows in, and drifted on every verify after -- with every heal
/// dropping the index and "adding" the key again.
///
/// Refused whatever the options, because no option makes the key exist, and
/// on both ends: InnoDB will not reference a table on another engine either.
/// A table on another engine that no model key touches is its own business.
/// Needs the snapshot, so it runs after the read, in `verify_schema()` as well
/// as `ensure_schema()`: an attestation that passed what the deploy refuses
/// would be worse than none.
void guard_storage_engines(const SchemaSnapshot& snapshot, const Model& model) {
    if (!is_mysql_family(snapshot.dialect)) {
        return;
    }

    // Empty is a snapshot that did not say, which is not a reason to refuse.
    const auto enforces = [](std::string_view engine) {
        static constexpr std::string_view innodb = "innodb";
        if (engine.empty()) {
            return true;
        }
        if (engine.size() != innodb.size()) {
            return false;
        }
        for (std::size_t i = 0; i < engine.size(); ++i) {
            const char c = engine[i] >= 'A' && engine[i] <= 'Z'
                               ? static_cast<char>(engine[i] - 'A' + 'a')
                               : engine[i];
            if (c != innodb[i]) {
                return false;
            }
        }
        return true;
    };

    std::vector<std::string> problems;
    for (const auto& table : model.tables()) {
        for (const auto& fk : table.foreign_keys) {
            if (fk.referenced_table.empty()) {
                continue;  // unresolved; Model::validate reports it
            }

            std::vector<const SnapshotTable*> ends;
            if (const auto* holder = snapshot.find(table.name)) {
                ends.push_back(holder);
            }
            if (const auto* target = snapshot.find(fk.referenced_table)) {
                if (std::find(ends.begin(), ends.end(), target) == ends.end()) {
                    ends.push_back(target);
                }
            }

            for (const SnapshotTable* live : ends) {
                if (enforces(live->engine)) {
                    continue;
                }
                problems.push_back(std::format(
                    "foreign key '{}' on '{}' needs table '{}' to enforce it, and that table is "
                    "on the {} storage engine, which accepts a foreign key and keeps only an "
                    "index. Move the table to InnoDB (ALTER TABLE {} ENGINE=InnoDB), or take the "
                    "key out of the model",
                    fk.name, table.name, live->name, live->engine,
                    quote_identifier(live->name, snapshot.dialect)));
            }
        }
    }

    if (problems.empty()) {
        return;
    }

    std::string detail = std::format("schemata: the model declares {} foreign key(s) this "
                                     "database cannot enforce:\n",
                                     problems.size());
    for (const auto& p : problems) {
        detail += std::format("  - {}\n", p);
    }
    throw schema_error(detail);
}

/// Two names compared the way every engine compares a column or an index name.
[[nodiscard]] bool same_ascii(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) {
        return false;
    }
    const auto fold = [](char c) {
        return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    };
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (fold(a[i]) != fold(b[i])) {
            return false;
        }
    }
    return true;
}

/// Refuse the changes MariaDB will not make to a system-versioned table.
///
/// Such a table keeps its own history, and the server will not add, change or
/// drop a column on it, move its primary key, or create a unique index over it
/// while `@@system_versioning_alter_history` leaves the fate of the history
/// unsaid -- it raises 4119 instead. Now that the reader reports these tables at
/// all, the differ proposes exactly those ALTERs, and `ensure_schema()` ran them
/// for the server to refuse partway through a plan, with a message about a
/// variable and no mention of the model.
///
/// Only what the server actually refuses, tried against MariaDB 12.3 rather
/// than reasoned from the manual: a plain `CREATE INDEX`, `DROP INDEX`, adding
/// and dropping a foreign key, a rename and a drop all go through on a
/// versioned table, and refusing those would block a heal the server allows.
///
/// Refused here rather than handled, because the way through is a decision
/// about the rows already in the history -- whether they should read back under
/// the new definition -- which belongs to whoever owns that data. The message
/// says which session variable says so; setting it is theirs to do.
void guard_versioned_tables(const SchemaSnapshot& snapshot, const Model& model,
                            const std::vector<SchemaOperation>& operations) {
    if (snapshot.dialect != Dialect::mariadb) {
        return;  // MySQL has no such table
    }

    // A unique index is refused where a plain one is not, so which it is
    // decides. The model says, since the index is one it declares -- by name on
    // the table, or implied by a column marked unique().
    const auto is_unique_index = [&](std::string_view table, std::string_view index) {
        const Table* declared = model.find_table(table);
        if (declared == nullptr) {
            return false;
        }
        for (const auto& column : declared->columns) {
            if (column.unique &&
                same_ascii(implicit_unique_index_name(declared->name, column.name), index)) {
                return true;
            }
        }
        for (const auto& declared_index : declared->indexes) {
            if (same_ascii(declared_index.name, index)) {
                return declared_index.unique;
            }
        }
        return false;
    };

    const auto refused = [&](const SchemaOperation& op) {
        switch (op.kind) {
            case OperationKind::add_column:
            case OperationKind::alter_column:
            case OperationKind::drop_column:
            case OperationKind::alter_primary_key:
                return true;
            case OperationKind::create_index:
                return is_unique_index(op.table, op.object);
            default:
                return false;
        }
    };

    // Live name to what this run would do to it, so the message reads in the
    // order the tables come back rather than the order the diff was built in.
    std::map<std::string, std::vector<std::string>> blocked;
    for (const auto& op : operations) {
        const SnapshotTable* live = snapshot.find(op.table);
        if (live != nullptr && live->system_versioned && refused(op)) {
            blocked[live->name].push_back(op.description);
        }
    }

    if (blocked.empty()) {
        return;
    }

    std::string detail = "schemata: the model asks for changes MariaDB will not make to a "
                         "system-versioned table:\n";
    for (const auto& [table, changes] : blocked) {
        detail += std::format(
            "  - table '{}' is system-versioned, and the server refuses to add, change or "
            "drop a column on it, to move its primary key, or to create a unique index over "
            "it (4119). {} operation(s) in this run do that:\n",
            table, changes.size());
        for (const auto& change : changes) {
            detail += std::format("      {}\n", change);
        }
    }
    detail +=
        "MariaDB makes such a change only while @@system_versioning_alter_history is KEEP, "
        "which decides whether the rows already in the history read back under the new "
        "definition -- a decision about that data, so Schemata does not make it. Run "
        "SET SESSION system_versioning_alter_history = KEEP on the connection making the "
        "change and call again, or leave the table out of the model.\n";
    throw schema_error(detail);
}

/// Refuse a table name this server would store under a name the library could
/// not find again.
///
/// A server with `lower_case_table_names` set lower-cases a table's name on
/// the way in, and the snapshot folds A-Z to match. That is all it can do,
/// because the server's fold is not ASCII: it lower-cases by its own
/// character set, so `Ärger` is stored as `ärger`. The table the call had just
/// built then read as missing -- drift on the first verify, and a CREATE TABLE
/// refused as "already exists" on every run after.
///
/// The server is the only authority on its own fold, so the name is put to
/// it: `LOWER` under the utf8mb3 general collation, which is how both servers
/// fold a file name. Only a name holding a byte outside ASCII is asked about,
/// because that is the only kind the ASCII fold can get wrong, and a model
/// without one costs nothing. Refused rather than followed, naming the table:
/// converging on the server's spelling would put every lookup through the
/// server, for a spelling the model can simply declare.
void guard_folded_table_names(driver::Connection& c, const Model& model) {
    if (!is_mysql_family(c.dialect())) {
        return;  // SQLite folds ASCII case and nothing more
    }

    std::vector<const Table*> suspect;
    for (const auto& table : model.tables()) {
        if (std::any_of(table.name.begin(), table.name.end(),
                        [](unsigned char byte) { return byte >= 0x80; })) {
            suspect.push_back(&table);
        }
    }
    if (suspect.empty()) {
        return;
    }

    std::int64_t folds = 0;
    {
        auto stmt = c.prepare("SELECT @@lower_case_table_names");
        if (stmt->step() && !stmt->is_null(0)) {
            folds = stmt->get_int64(0);
        }
    }
    if (folds == 0) {
        return;  // stored as written and compared as written
    }

    std::vector<std::string> problems;
    for (const Table* table : suspect) {
        std::string stored;
        {
            auto stmt =
                c.prepare("SELECT LOWER(CONVERT(? USING utf8mb3) COLLATE utf8mb3_general_ci)");
            stmt->bind(0, std::string_view{table->name});
            if (stmt->step() && !stmt->is_null(0)) {
                stored = stmt->get_string(0);
            }
        }

        std::string ascii = table->name;
        for (char& ch : ascii) {
            if (ch >= 'A' && ch <= 'Z') {
                ch = static_cast<char>(ch - 'A' + 'a');
            }
        }
        if (stored == ascii) {
            continue;
        }

        problems.push_back(std::format(
            "table '{}' would be stored as '{}'. This server folds table names "
            "(lower_case_table_names = {}) by its own character set, which lower-cases "
            "more than the ASCII letters Schemata can follow, so the table could never be "
            "found again under the name the model gives it. Declare the name the way the "
            "server stores it",
            table->name, stored, folds));
    }

    if (problems.empty()) {
        return;
    }

    std::string detail = std::format("schemata: the model names {} table(s) this server "
                                     "cannot keep under that name:\n",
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

/// Whether any operation needs SQLite to stop enforcing foreign keys.
[[nodiscard]] bool suspends_foreign_keys(const SchemaDiff& diff) {
    return std::any_of(diff.operations.begin(), diff.operations.end(),
                       [](const SchemaOperation& op) { return op.suspends_foreign_keys; });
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

/// Two names the engines would call the same, without regard to ASCII case.
[[nodiscard]] bool same_column_name(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        const auto fold = [](char c) {
            return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
        };
        if (fold(a[i]) != fold(b[i])) {
            return false;
        }
    }
    return true;
}

/// Refuse to take a column out from under a view. SQLite only.
///
/// SQLite runs this check itself for `ALTER TABLE ... DROP COLUMN` and fails
/// with its own message -- but a table rebuild runs with `legacy_alter_table`
/// on, which switches that check off, so the very same drop went through
/// whenever anything else about the table needed a rebuild. What it left
/// behind was a view that failed on every read, in a database that had just
/// been reported as successfully migrated.
///
/// Refused on both paths, and `allow_destructive` does not lift it. That
/// option says yes to losing rows; it does not say yes to leaving the rest of
/// the database broken for every other reader. A view is the user's own
/// object, Schemata does not model one, and the fix -- drop it, or write it
/// against the new shape -- is theirs to choose.
///
/// Name-based and deliberately blunt: see `SnapshotView::mentions`.
void guard_views(const SchemaSnapshot& snapshot, const Model& model, const SchemaDiff& diff) {
    if (snapshot.views.empty()) {
        return;
    }

    // Table and column, for every column this diff would take away.
    std::vector<std::pair<std::string, std::string>> removed;
    for (const auto& op : diff.operations) {
        if (op.kind == OperationKind::drop_column) {
            removed.emplace_back(op.table, op.object);
            continue;
        }
        if (op.kind != OperationKind::rebuild_table) {
            continue;
        }

        // A rebuild regenerates the table from the model, so every live column
        // the model does not have is gone when it finishes -- and so is every
        // generated column, which no model can carry.
        const SnapshotTable* live   = snapshot.find(op.table);
        const Table*         wanted = model.find_table(op.table);
        if (live == nullptr) {
            continue;
        }
        for (const auto& column : live->columns) {
            const bool kept =
                wanted != nullptr &&
                std::any_of(wanted->columns.begin(), wanted->columns.end(),
                            [&](const Column& c) {
                                return same_column_name(c.name, column.name);
                            });
            if (!kept) {
                removed.emplace_back(live->name, column.name);
            }
        }
        for (const auto& column : live->generated_columns) {
            removed.emplace_back(live->name, column);
        }
    }

    std::string detail;
    for (const auto& [table, column] : removed) {
        for (const auto& view : snapshot.views) {
            if (view.mentions(table) && view.mentions(column)) {
                detail += std::format("  - view '{}' names '{}.{}'\n", view.name, table, column);
            }
        }
    }
    if (detail.empty()) {
        return;
    }

    throw schema_error(std::format(
        "schemata: refusing to remove a column a view still names:\n{}"
        "SQLite does not rewrite a view when a column it reads goes away, so the view "
        "would fail on every read from then on -- and a table rebuild switches off the "
        "check that would otherwise have stopped this. Drop or change the view first, "
        "then run this again. allow_destructive does not cover it: it says yes to losing "
        "rows, not to leaving the rest of the database broken.",
        detail));
}

/// Whether the database was last brought in line with exactly this model.
[[nodiscard]] bool fingerprint_matches(driver::Connection& c, const std::string& wanted,
                                       const DiffOptions& options) {
    return !options.ignore_fingerprint && !wanted.empty() &&
           recorded_fingerprint(c) == wanted;
}

/// The MySQL family: under the advisory lock, one statement at a time.
EnsureResult ensure_mysql_family(driver::Connection& connection, const Model& model,
                                 const DiffOptions& options, const std::string& wanted) {
    EnsureResult result;

    // Held for the read and everything that follows from it. Without it two
    // replicas starting together both read the same schema, both compute the
    // same work, and both do it -- and the losers surface a raw engine error
    // from a call the documentation recommends leaving on in production,
    // which is exactly the configuration that runs it on every replica at
    // once. migrate() has always taken this; ensure_schema took nothing.
    const detail::SchemaLock lock(connection, options.lock_timeout_seconds,
                                  "building the schema of");

    const auto snapshot = read_schema(connection);
    guard_storage_engines(snapshot, model);
    result.diff         = diff_schema(model, snapshot, connection.dialect(), options);

    // After the diff, so it judges what this run would actually change. An
    // old server is a reason to refuse the column it cannot store, not a
    // reason to refuse every schema change anywhere in the model -- including
    // the ones that emit nothing at all.
    guard_server(connection, model, result.diff.operations);
    guard_versioned_tables(snapshot, model, result.diff.operations);

    guard_destructive(result.diff, options);

    // DDL causes an implicit commit here, so a transaction would be a lie.
    // Statements land one at a time; the fingerprint is written only after
    // all of them succeed, so a failure partway leaves the next run to
    // re-read the schema and finish.
    result.applied = apply(connection, result.diff);
    settle_fingerprint(connection, wanted);
    return result;
}

/// SQLite: the read, the diff and the apply all inside one BEGIN IMMEDIATE.
///
/// SQLite has a single write lock and BEGIN IMMEDIATE takes it, which is why
/// it needs no advisory lock. But that lock only covers what runs after it.
/// The read used to happen first, so two processes starting on one new file
/// both read it empty, both computed CREATE TABLE for everything, and the one
/// that got the lock second died on "table already exists" -- from a call the
/// documentation recommends leaving on in production. So the transaction
/// begins before anything is read, and the fingerprint is checked again
/// inside it: whoever held the lock before may have just applied this very
/// model, and then there is nothing left to do.
///
/// Some operations need foreign key enforcement off -- a rebuild, which drops
/// and recreates a table, and dropping tables caught in a reference cycle --
/// and `PRAGMA foreign_keys` is a no-op inside a transaction. Whether it is
/// needed is only known once the diff exists, so when it is, the transaction
/// is rolled back, the pragmas set, and the whole read done again under a
/// fresh lock. The schema may have changed while no lock was held, and a diff
/// computed before that is not one to apply.
///
/// Both pragmas are connection state rather than schema, so neither belongs
/// in an operation's statement list: a pragma left behind by a statement that
/// threw is not undone by a rollback, and a connection handed back to the pool
/// would carry it into unrelated work. They are put back whichever way this
/// returns.
///
/// legacy_alter_table is set with foreign_keys because from 3.25 onwards
/// SQLite rewrites references to a renamed table inside views and triggers,
/// and errors outright on a view left pointing at the table just dropped. The
/// rename in a rebuild has to be a rename and nothing else.
EnsureResult ensure_sqlite(driver::Connection& connection, const Model& model,
                           const DiffOptions& options, const std::string& wanted) {
    EnsureResult result;

    bool suspended  = false;
    bool restore_fk = false;

    const auto restore_pragmas = [&] {
        if (!suspended) {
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
        for (;;) {
            connection.begin();
            bool open = true;
            try {
                if (fingerprint_matches(connection, wanted, options)) {
                    open = false;
                    connection.rollback();
                    result                        = EnsureResult{};
                    result.skipped_by_fingerprint = true;
                    break;
                }

                const auto snapshot = read_schema(connection);
                guard_strict_tables(connection, snapshot, model);
                result.diff         = diff_schema(model, snapshot, Dialect::sqlite, options);

                // Before the destructive guard, because this one is not about
                // losing rows and no option lifts it.
                guard_views(snapshot, model, result.diff);
                guard_destructive(result.diff, options);

                if (!suspended && suspends_foreign_keys(result.diff)) {
                    open = false;
                    connection.rollback();

                    // Marked before the pragmas are set, so a failure setting
                    // them still puts back whatever did get set.
                    suspended  = true;
                    restore_fk = foreign_keys_enabled(connection);
                    if (restore_fk) {
                        connection.execute("PRAGMA foreign_keys=OFF");
                    }
                    connection.execute("PRAGMA legacy_alter_table=ON");
                    continue;
                }

                result.applied = apply(connection, result.diff);

                const auto rebuilt = rebuilt_tables(result.diff);
                if (!rebuilt.empty()) {
                    check_foreign_keys(connection, rebuilt);
                }

                settle_fingerprint(connection, wanted);
                open = false;
                connection.commit();
                break;
            } catch (...) {
                if (open) {
                    try {
                        connection.rollback();
                    } catch (...) {
                        // The original failure is the one worth reporting.
                    }
                }
                throw;
            }
        }
    } catch (...) {
        restore_pragmas();
        throw;
    }

    restore_pragmas();
    return result;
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
    // The same gates ensure_schema applies, and for the same reason. Without
    // them the two disagreed about whether a model was usable at all: a schema
    // could be read, scaffolded correctly, attested here as a perfect match,
    // and then refused outright by ensure_schema. A deploy gate that passes
    // what the deploy will reject is worse than one that fails.
    guard_model(model, connection.dialect());
    guard_folded_table_names(connection, model);

    const auto snapshot = read_schema(connection);
    guard_storage_engines(snapshot, model);
    guard_strict_tables(connection, snapshot, model);

    const auto diff = diff_schema(model, snapshot, connection.dialect());

    // After the diff, because both refuse what a run would *do* rather than
    // what the database is: a system-versioned table nothing would touch, and a
    // view over columns nothing would drop, are attested like anything else.
    // Both also run in ensure_schema(), so the gate cannot pass what the deploy
    // would refuse.
    guard_versioned_tables(snapshot, model, diff.operations);
    guard_views(snapshot, model, diff);
    return diff;
}

EnsureResult ensure_schema(driver::Connection& connection, const Model& model,
                           const DiffOptions& options) {
    refuse_inside_a_transaction(connection, "ensure_schema()");

    const auto dialect = connection.dialect();
    guard_model(model, dialect);

    // Before the fingerprint. A model naming such a table could have been
    // applied once, fingerprint and all, before this was checked -- and the
    // fast path would then go on attesting a schema the next real read calls
    // drift.
    guard_folded_table_names(connection, model);

    const auto wanted = model.fingerprint();
    if (fingerprint_matches(connection, wanted, options)) {
        // The schema was last brought in line with this exact model, so there
        // is nothing to read and nothing to do.
        EnsureResult result;
        result.skipped_by_fingerprint = true;
        return result;
    }

    if (is_mysql_family(dialect)) {
        return ensure_mysql_family(connection, model, options, wanted);
    }
    return ensure_sqlite(connection, model, options, wanted);
}

} // namespace schemata
