#pragma once

#include <cstddef>
#include <string>
#include <string_view>

#include <schemata/driver/driver.h>
#include <schemata/model/model.h>
#include <schemata/schema/differ.h>

namespace schemata {

/// What `ensure_schema()` did.
struct EnsureResult {
    /// The differences found. Empty when the database already matched.
    SchemaDiff diff;

    /// Statements actually executed.
    std::size_t applied = 0;

    /// True when the live schema was never read because the recorded
    /// fingerprint already matched the model.
    bool skipped_by_fingerprint = false;
};

/// Build and heal: bring the database in line with the model.
///
/// Additive and widening operations are applied. Destructive ones are
/// refused, with a `schema_error` naming every one of them, unless
/// `DiffOptions::allow_destructive` is set for this call. Nothing is applied
/// when the diff is refused -- it is all or nothing, not best effort.
///
/// **Startup cost.** The model's fingerprint is recorded in
/// `__schemata_meta`. When it still matches, the live schema is not read at
/// all and this costs one query, which is what makes it reasonable to leave
/// on in production rather than something to reason about disabling.
///
/// **Atomicity.** On SQLite the whole diff runs inside a transaction, so a
/// failure leaves nothing half-applied. On MySQL and MariaDB it cannot:
/// DDL there causes an implicit commit, so statements land one at a time and
/// a failure partway leaves the earlier ones in place. The fingerprint is
/// only recorded once every statement has succeeded, so the next run
/// re-reads the live schema and finishes the job.
///
/// \throws schema_error when the model is invalid, or when the diff contains
///         destructive operations that were not opted into.
EnsureResult ensure_schema(driver::Connection& connection, const Model& model,
                           const DiffOptions& options = {});

/// Attest only: report drift without changing anything.
///
/// Always reads the live schema. Unlike `ensure_schema()` there is no
/// fingerprint shortcut, because the point of attestation is to check the
/// database rather than to trust a hash that says it was checked before.
///
/// Reads rows too, while there is drift of a kind the rows decide: a new
/// CHECK or foreign key, a collation move, a NOT NULL column with no default.
/// Each is put to the table as `ensure_schema()` puts it (see
/// `SchemaOperation::probes`), so the report says what a run would do -- and
/// each is a scan of the table, or of both tables for a key, paid for as long
/// as that drift is pending. A question the server will not answer is not a
/// failure: the operation is reported at its worst, saying why.
///
/// Validates the model first, and throws if it does not hold up -- the same
/// gate `ensure_schema()` applies. An invalid model is not drift and cannot
/// honestly be reported as none: a gate that passes what the deploy will
/// then refuse is worse than one that fails.
///
/// \throws schema_error if the model is invalid for this dialect.
///
/// **On SQLite, the default options write to the file.** Not here -- this
/// function only reads -- but `schemata::sqlite(path)` opens with
/// `SqliteOptions::wal` set, and switching a database into write-ahead logging
/// is itself a write: it creates a `-wal` and a `-shm` file beside the
/// database and leaves the mode changed after the connection closes. To
/// attest a database without changing anything about it at all, open it
/// read-only, which cannot create the file, cannot switch the journal mode and
/// cannot write a row:
///
///     schemata::SqliteOptions options;
///     options.path      = "app.db";
///     options.read_only = true;
///     const auto drift = schemata::verify_schema(*schemata::sqlite(options), model);
///
/// Suitable as a deploy gate or a startup assertion:
///
///     const auto drift = schemata::verify_schema(db, model);
///     if (!drift.empty()) {
///         std::fputs(drift.report().c_str(), stderr);
///     }
///
/// A model whose foreign keys reach into other schemas needs the same
/// `bindings` `ensure_schema()` was given in `DiffOptions::schema_bindings`,
/// and is refused, naming the alias, without them.
///
/// `schema` attests another schema than the session's own, as
/// `DiffOptions::schema` ensures one: a physical name or an alias in
/// `bindings`, and the session is where it was afterwards. Naming one needs
/// the connection to have a default schema of its own to go back to.
[[nodiscard]] SchemaDiff verify_schema(driver::Connection& connection, const Model& model,
                                       const SchemaBindings& bindings = {},
                                       std::string_view      schema   = {});

/// What `ensure_database()` did.
struct EnsureDatabaseResult {
    /// The database was not there and has been created.
    bool created = false;

    /// It was there with another default collation, and has this one now.
    bool default_changed = false;
};

/// Make sure a database -- a schema, in MySQL's own words -- exists on the
/// server, with the default collation given.
///
/// For a deployment that creates its schemas rather than being handed them,
/// which is what `ensure_schema()` with keys into another schema needs first.
/// Run it on a connection opened without a database, or with any other one.
///
/// `collation` is the server's own name, `utf8mb4_0900_bin` say, and the
/// character set is the one it belongs to. Empty creates the database
/// `CHARACTER SET utf8mb4` under that set's default collation, and leaves an
/// existing one's default alone. A database already there under another
/// default is altered to this one, which changes only the default -- no table
/// in it and no column is touched.
///
/// **The database default does not reach the tables `ensure_schema()`
/// creates.** Each is created `DEFAULT CHARSET=utf8mb4`, and MySQL gives a
/// table that names its character set that set's default collation, not the
/// database's. `Model::default_collation()` is what sets theirs.
///
/// \throws schema_error on SQLite, where a database is a file and opening it
///         creates it; when the name cannot be an identifier; when the server
///         has no such collation; and inside a transaction the caller opened,
///         which the implicit commit of CREATE DATABASE would end.
EnsureDatabaseResult ensure_database(driver::Connection& connection, std::string_view name,
                                     std::string_view collation = {});

/// Whether the server has a database -- a schema -- by this name.
///
/// For a deployment that must know before it moves anything: whether a
/// schema was created by an earlier start, say, or has yet to be. Compared as
/// the server compares database names, so under `lower_case_table_names` = 1
/// the case does not matter. Allowed inside a transaction; it only reads.
///
/// \throws schema_error on SQLite, where a connection is one database.
[[nodiscard]] bool schema_exists(driver::Connection& connection, std::string_view name);

/// Whether a table by this name exists.
///
/// A base table only -- on MariaDB a system-versioned one counts. A view and
/// a session's temporary table answer no: the one is not a table, and the
/// other belongs to the session rather than to the schema. Schemata's own
/// bookkeeping tables are base tables, and answer yes, as does SQLite's
/// `sqlite_sequence`.
///
/// Names compare as the engine compares them: without regard to case on
/// SQLite, and on the MySQL family as `lower_case_table_names` says. One
/// catalog query, allowed inside a transaction.
///
/// \param schema the schema to look in, MySQL and MariaDB only. Empty is the
///        session's own; a connection with no default schema needs one named.
/// \throws schema_error for a schema on SQLite, or for none on a MySQL-family
///         connection that has no default schema.
[[nodiscard]] bool table_exists(driver::Connection& connection, std::string_view table,
                                std::string_view schema = {});

/// The table holding Schemata's own bookkeeping.
///
/// Excluded from every snapshot, so the differ never proposes dropping it.
inline constexpr std::string_view meta_table = "__schemata_meta";

/// Read the recorded model fingerprint, or an empty string when absent.
///
/// Once `ensure_schema()` has brought a schema in line, this is the model's
/// `Model::fingerprint()` -- a model with keys into other schemas included.
/// Where those schemas were bound is recorded as a row of its own in
/// `__schemata_meta`, never folded into this, so one model bound in two
/// environments records one fingerprint in both.
///
/// `schema` reads another schema's than the session's own, leaving the session
/// where it was. Naming one needs the connection to have a default schema of
/// its own to go back to.
[[nodiscard]] std::string recorded_fingerprint(driver::Connection& connection,
                                               std::string_view    schema = {});

} // namespace schemata
