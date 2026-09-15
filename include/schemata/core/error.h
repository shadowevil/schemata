#pragma once

#include <cstdint>
#include <stdexcept>
#include <string>

#include <schemata/sql/dialect.h>

namespace schemata {

/// Base for every error Schemata raises.
///
/// Schemata reports failure through exceptions rather than a result type.
/// C++20 has no std::expected, so a result type would have to be
/// hand-rolled, and it would then appear in the return type of every
/// function that can fail -- which is most of them.
///
/// The usual argument against exceptions here is that a constraint
/// violation is an expected outcome rather than an exceptional one. That is
/// true, and the answer is API shape rather than return types: operations
/// whose failure is routine are spelled so that failure is not an error at
/// all. find() returns std::optional<T> rather than throwing when a row is
/// absent. Only genuine faults -- a dropped connection, a violated
/// constraint, a malformed migration -- raise.
///
/// The hierarchy is fine-grained so that catching precisely is possible
/// without inspecting strings or native codes.
class error : public std::runtime_error {
public:
    explicit error(const std::string& what) : std::runtime_error(what) {}
};

/// A failure reported by the database server or client library.
///
/// Carries the native error code and SQLSTATE alongside the message,
/// because the normalisation into the subclasses below is necessarily
/// incomplete: engines invent codes faster than any mapping can track them.
class database_error : public error {
public:
    database_error(const std::string& what,
                   Dialect            dialect,
                   int                native_code,
                   std::string        sqlstate = {})
        : error(what),
          dialect_(dialect),
          native_code_(native_code),
          sqlstate_(std::move(sqlstate)) {}

    /// Which engine produced this.
    [[nodiscard]] Dialect dialect() const noexcept { return dialect_; }

    /// The engine's own error number, unmapped.
    [[nodiscard]] int native_code() const noexcept { return native_code_; }

    /// Five-character SQLSTATE, when the engine supplied one. SQLite does
    /// not, so this is empty there.
    [[nodiscard]] const std::string& sqlstate() const noexcept { return sqlstate_; }

private:
    Dialect     dialect_;
    int         native_code_;
    std::string sqlstate_;
};

/// Could not establish or maintain a connection.
class connection_error : public database_error {
public:
    using database_error::database_error;
};

/// A statement failed for a reason that is not a constraint violation:
/// syntax, a missing table, a type mismatch, a permission problem.
class query_error : public database_error {
public:
    using database_error::database_error;
};

/// A statement waited for a lock another connection held, and gave up.
///
/// SQLite's `SQLITE_BUSY` and `SQLITE_LOCKED`, in every extended form -- the
/// first once the connection's busy timeout has run out, the second at once,
/// since no timeout applies to it -- and error 1205 on MySQL and MariaDB, once
/// `innodb_lock_wait_timeout` has. The statement did not run, so this is the
/// one failure that trying again unchanged can cure, which is why it has a
/// type of its own.
///
/// A subclass of `query_error`, which is what these were raised as before, so
/// a handler catching that still catches them. It says why the statement
/// failed and nothing about the transaction around it: under the MySQL
/// family's default `innodb_rollback_on_timeout=0` a 1205 leaves the
/// transaction open with its earlier work in it, under `=1` it rolls the
/// transaction back, and `Connection::transaction_loss()` is what tells the
/// two apart. A deadlock (1213) is not one of these. It always takes the
/// transaction with it, and stays a plain `query_error`.
class lock_timeout : public query_error {
public:
    using query_error::query_error;
};

/// A write was rejected by a constraint.
///
/// Normalised across engines: the same logical violation raises the same
/// C++ type whether it came from SQLite, MySQL or MariaDB, even though the
/// three report entirely unrelated numbers for it.
class constraint_violation : public database_error {
public:
    using database_error::database_error;
};

class unique_violation : public constraint_violation {
public:
    using constraint_violation::constraint_violation;
};

class foreign_key_violation : public constraint_violation {
public:
    using constraint_violation::constraint_violation;
};

class not_null_violation : public constraint_violation {
public:
    using constraint_violation::constraint_violation;
};

class check_violation : public constraint_violation {
public:
    using constraint_violation::constraint_violation;
};

/// A query could not be built, so nothing was sent to the server.
///
/// Distinct from `query_error`, which is the server rejecting a statement:
/// this is Schemata rejecting one first, because a predicate named a member
/// the model does not map, an ordering named a table the query does not
/// reach, or the entity was never registered. It carries no native code
/// because no engine was involved.
class query_build_error : public error {
public:
    using error::error;
};

/// A value read from the database is not one the C++ type it maps to can
/// hold.
///
/// Not the query's fault, which ran, nor the server's, which returned what
/// it holds: the stored value itself cannot be read as asked -- a date column
/// holding `0000-00-00`, or a timestamp past the year 9999 that something
/// other than Schemata wrote. Raised by `parse_timestamp()` and `parse_date()`
/// on text that is not one, and by the materialiser, which adds the column
/// it was reading.
///
/// Its own type rather than `query_build_error`, because something did reach
/// the server, and rather than a `database_error`, because nothing there went
/// wrong. It carries no native code for the same reason.
class conversion_error : public error {
public:
    using error::error;
};

/// The live schema is not what the model expects, and healing it was not
/// permitted -- either because verify_schema() only reports, or because the
/// diff contained a destructive operation that was not opted into.
class schema_error : public error {
public:
    using error::error;
};

/// `migrate()` was asked to run where it cannot run safely: inside a
/// transaction the caller opened, whose implicit DDL commit on the MySQL
/// family would end that transaction without a word.
///
/// Narrower than its name. A migration list or recorded history that does
/// not hold together is a `schema_error`, like every other refusal to change
/// a schema, and a statement the engine rejects is the engine's own
/// `query_error`.
class migration_error : public error {
public:
    using error::error;
};

} // namespace schemata
