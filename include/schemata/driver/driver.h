#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <schemata/core/error.h>
#include <schemata/sql/dialect.h>

namespace schemata::driver {

class Connection;

/// A prepared statement.
///
/// Parameter and column indices are both **zero-based**. SQLite numbers its
/// parameters from one and its columns from zero, in the same API; that
/// inconsistency is normalised away here rather than being passed on.
///
/// Bound values are copied or otherwise made safe by the implementation, so
/// a caller's buffer need not outlive the bind call.
class Statement {
public:
    Statement()                            = default;
    Statement(const Statement&)            = delete;
    Statement& operator=(const Statement&) = delete;
    virtual ~Statement();

    // -- binding ----------------------------------------------------------

    virtual void bind_null(int index)                          = 0;
    virtual void bind(int index, bool value)                   = 0;
    virtual void bind(int index, std::int64_t value)           = 0;

    /// Bind an unsigned 64-bit value.
    ///
    /// Separate from the signed binding because above 2^63 the two disagree
    /// about what the top bit means, and only the driver knows whether its
    /// engine has anywhere to put the difference. The MySQL family does;
    /// SQLite's INTEGER is signed 64-bit and its driver throws rather than
    /// storing a value that would read back negative.
    virtual void bind(int index, std::uint64_t value)          = 0;
    virtual void bind(int index, double value)                 = 0;
    virtual void bind(int index, std::string_view value)       = 0;
    virtual void bind(int index, std::span<const std::byte> value) = 0;

    /// Number of parameters the statement expects.
    [[nodiscard]] virtual int parameter_count() const = 0;

    // -- execution --------------------------------------------------------

    /// Advance to the next row.
    ///
    /// \returns true when a row is available and the column accessors below
    ///          are valid; false when the result is exhausted.
    /// \throws  query_error or constraint_violation on failure.
    [[nodiscard]] virtual bool step() = 0;

    /// Return the statement to its pre-execution state, keeping the
    /// compiled plan. Bindings are cleared.
    virtual void reset() = 0;

    // -- results ----------------------------------------------------------

    [[nodiscard]] virtual int         column_count() const      = 0;
    [[nodiscard]] virtual std::string column_name(int index) const = 0;

    [[nodiscard]] virtual bool         is_null(int index) const    = 0;
    [[nodiscard]] virtual bool         get_bool(int index) const   = 0;
    [[nodiscard]] virtual std::int64_t get_int64(int index) const  = 0;
    [[nodiscard]] virtual double       get_double(int index) const = 0;
    [[nodiscard]] virtual std::string  get_string(int index) const = 0;
    [[nodiscard]] virtual std::vector<std::byte> get_blob(int index) const = 0;

protected:
    // A statement runs inside its connection's transaction, so it reports to
    // the same watch the connection's own `execute()` does. These forward to
    // `Connection`'s hooks of the same names; see those for what each checks.
    // Call `before_statement` before the statement first goes to the engine,
    // `after_statement` once the engine has finished it, and
    // `after_failed_statement` when the engine refuses it, appending what it
    // returns to the error raised.
    static void before_statement(Connection& connection);
    static void after_statement(Connection& connection, std::string_view sql);
    [[nodiscard]] static std::string_view after_failed_statement(Connection& connection,
                                                                 bool engine_rolled_back) noexcept;
};

/// A live connection to one database.
///
/// The only thing sch_core knows about a backend. Each engine project
/// supplies an implementation and a factory function; sch_core never
/// includes a vendor header and never links a vendor library.
///
/// A Connection is not thread-safe and must not be shared between threads.
/// That is not a restriction Schemata invents: the MySQL C API requires one
/// connection per thread, and SQLite's threading modes make sharing a handle
/// a runtime configuration question rather than a guarantee. Concurrency is
/// served by giving each thread its own connection from a pool, which is
/// ConnectionPool's job rather than this interface's.
class Connection {
public:
    Connection()                             = default;
    Connection(const Connection&)            = delete;
    Connection& operator=(const Connection&) = delete;
    virtual ~Connection();

    // -- identity ---------------------------------------------------------

    /// The dialect this connection actually speaks.
    ///
    /// Determined from the server at connect time, not from which archive
    /// was linked: sch_mysql pointed at a MariaDB server reports
    /// Dialect::mariadb, because the wire protocol is compatible but the DDL
    /// is not.
    [[nodiscard]] virtual Dialect dialect() const noexcept = 0;

    /// Raw server version string, for diagnostics and feature gating.
    [[nodiscard]] virtual std::string server_version() const = 0;

    // -- statements -------------------------------------------------------

    [[nodiscard]] virtual std::unique_ptr<Statement> prepare(std::string_view sql) = 0;

    /// Run a statement that returns no rows.
    ///
    /// For DDL and bookkeeping only. Everything carrying a value goes
    /// through prepare() and bound parameters: there is no interpolation
    /// path in the query API, and this is not one.
    virtual void execute(std::string_view sql) = 0;

    /// Rows affected by the most recent statement on this connection.
    [[nodiscard]] virtual std::int64_t affected_rows() const = 0;

    /// Value generated for the most recent identity insert.
    [[nodiscard]] virtual std::int64_t last_insert_id() const = 0;

    // -- transactions -----------------------------------------------------
    //
    // Raw control. Prefer the RAII Transaction guard in <schemata/context>
    // over calling these directly.
    //
    // Note for the MySQL family: DDL causes an implicit commit, so schema
    // changes cannot participate in a transaction. The Migrator records
    // progress per statement for exactly this reason.

    /// Whether a transaction Schemata opened is still counted as open.
    ///
    /// The count is what Schemata was asked to do: `begin()` sets it,
    /// `commit()` and `rollback()` clear it. It is what lets the RAII guard,
    /// the change tracker and the nesting refusal agree, and it is not the
    /// whole story -- a deadlock, a trigger's `RAISE(ROLLBACK)` or DDL's
    /// implicit commit can end the transaction on the server while the count
    /// still says open. `transaction_loss()` says when that has happened, and
    /// every statement sent while it has is refused before it goes.
    ///
    /// A caller who issues `BEGIN` through `execute()` goes around the count,
    /// which is their business; the documented way in is these three.
    [[nodiscard]] bool in_transaction() const noexcept { return in_transaction_; }

    /// A number no other transaction, on this or any other connection, has
    /// had or will have.
    ///
    /// `in_transaction()` cannot tell a second transaction from the first,
    /// and something that staged work inside one needs to. Pairing the two
    /// answers the question that actually matters: is this the same
    /// transaction my work is sitting in? Drawn from one process-wide
    /// sequence, because that question is asked across connections too -- a
    /// pool hands the same tracker a different connection -- and a count per
    /// connection gave the first transaction on each of them the same number.
    [[nodiscard]] std::uint64_t transaction_generation() const noexcept {
        return transaction_generation_;
    }

    /// How a transaction the count still calls open was ended on the server.
    enum class TransactionLoss : unsigned char {
        /// Nothing ended it behind the connection's back.
        none,

        /// The engine rolled it back while refusing a statement: InnoDB's
        /// deadlock victim, a lock-wait timeout under
        /// `innodb_rollback_on_timeout`, a trigger's `RAISE(ROLLBACK)`.
        /// Nothing in it survived.
        rolled_back,

        /// A statement that succeeded ended it -- DDL's implicit commit on the
        /// MySQL family, or a `COMMIT` or `ROLLBACK` sent as raw SQL -- or it
        /// ended where no statement was watching. Its work may or may not
        /// have been committed, and nothing here can tell which.
        outcome_unknown,
    };

    /// What ended the current or most recent transaction, if it was not
    /// `commit()` or `rollback()`.
    ///
    /// Kept until the next `begin()`, so code resolving work after the
    /// rollback -- `Context::Scope`, for one -- can still ask how it went.
    [[nodiscard]] TransactionLoss transaction_loss() const noexcept { return loss_; }

    /// Refuse to go on inside a transaction the server has already ended.
    ///
    /// For code about to join the caller's transaction: past this point every
    /// statement would run on its own, committed at once, while the caller
    /// still believed it could roll it back. Does nothing when no transaction
    /// is counted as open, which is the caller's own case to handle.
    ///
    /// \throws query_build_error naming `what` and how the transaction ended.
    void require_live_transaction(std::string_view what) const;

    /// Begin a transaction.
    ///
    /// Refuses to nest. Neither engine nests, and the two disagree about
    /// what happens if you try: SQLite raises, and MySQL's START TRANSACTION
    /// silently commits whatever was in flight, so the engine that destroys
    /// data is the one that says nothing. Refusing here means the check runs
    /// before the statement that would have done the damage.
    void begin();

    /// Commit.
    ///
    /// Refuses when nothing is open rather than sending a `COMMIT` the MySQL
    /// family accepts and quietly does nothing with -- which is how work gets
    /// reported as saved after a deadlock or an implicit commit has already
    /// thrown the transaction away. Refuses too when the server has already
    /// ended the transaction, saying how, since that decides whether its work
    /// survived.
    ///
    /// A `COMMIT` the server refuses while keeping the transaction open --
    /// SQLite's busy COMMIT in rollback-journal mode -- is rolled back before
    /// the error goes on, so a failed commit always means nothing happened
    /// and the connection is not left holding a write lock nobody can release.
    void commit();

    /// Roll back. Does nothing when nothing is open.
    ///
    /// Quiet rather than strict, because this is what destructors call while
    /// an exception is already unwinding. Sends `ROLLBACK` whenever the server
    /// still has the transaction open, and nothing once it has let go.
    void rollback();

    /// Roll back whatever transaction is open, however it was opened.
    ///
    /// For a connection changing hands: the pool calls this on every return,
    /// so the next borrower never inherits a transaction. Unlike `rollback()`
    /// it also catches one the count never saw -- a `BEGIN` sent as raw SQL,
    /// or a SQLite `SAVEPOINT` outside a transaction -- wherever the driver
    /// can ask the server.
    ///
    /// \throws whatever the `ROLLBACK` raises; a connection that cannot even
    ///         be rolled back is not one to hand to anybody else.
    void reset_transaction();

    /// Raw savepoints.
    ///
    /// Two things these do not do, both of which `Context::savepoint()` does.
    ///
    /// They do not coordinate with a change tracker: a `rollback_to()` takes
    /// the rows away, and a tracker that staged them goes on believing they
    /// were saved, so the commit baselines them and the work is gone with
    /// nothing raised.
    ///
    /// And they do not agree across engines about what happens with no
    /// transaction open. SQLite's `SAVEPOINT` quietly starts one, so the
    /// rollback works; the MySQL family's does not, so the rows are already
    /// committed and the `ROLLBACK TO` fails with "SAVEPOINT does not exist"
    /// having undone nothing. That divergence is the server's, and it is
    /// left intact here rather than papered over -- these are the raw calls.
    virtual void savepoint(std::string_view name)    = 0;
    virtual void release_savepoint(std::string_view name) = 0;
    virtual void rollback_to(std::string_view name)  = 0;

    // -- health -----------------------------------------------------------

    /// Whether the connection is still usable.
    ///
    /// Checked by the pool on checkout: MySQL closes idle connections after
    /// wait_timeout, eight hours by default, and a pool that hands out a
    /// dead connection is worse than no pool at all.
    [[nodiscard]] virtual bool is_alive() = 0;

protected:
    // The statements themselves. The public trio above keeps the count and
    // then calls these, so a driver never has to remember to.
    virtual void do_begin()    = 0;
    virtual void do_commit()   = 0;
    virtual void do_rollback() = 0;

    /// What the server says about whether a transaction is open right now.
    ///
    /// The count above tracks what Schemata was asked to do, which is not
    /// always what happened: a deadlock or a trigger's `RAISE(ROLLBACK)` rolls
    /// the transaction back, DDL on the MySQL family commits it, and a caller
    /// can send `COMMIT` or `ROLLBACK` through `execute()`. Every one of those
    /// leaves the count saying "open" and the server saying otherwise, and a
    /// `COMMIT` sent into that gap succeeds while committing nothing.
    ///
    /// Both engines can answer. SQLite reads `sqlite3_get_autocommit`. The
    /// MySQL family reads `SERVER_STATUS_IN_TRANS` from the status flags of
    /// the last packet -- `MYSQL::server_status` on libmysqlclient,
    /// `mariadb_get_infov(MARIADB_CONNECTION_SERVER_STATUS)` on MariaDB
    /// Connector/C -- except that an error packet carries no flags, so after
    /// an error the first question costs one no-op round trip to refresh
    /// them. `std::nullopt` means this driver cannot say, or the connection
    /// is too far gone to ask, and the count stands alone.
    [[nodiscard]] virtual std::optional<bool> server_in_transaction() const {
        return std::nullopt;
    }

    /// Forget any transaction this connection believed it had.
    ///
    /// For a driver that has just reconnected, or otherwise knows the
    /// server-side transaction is gone.
    void forget_transaction() noexcept { in_transaction_ = false; }

    // The transaction's watch over the statements run inside it. A driver
    // calls these around every statement it executes -- its Statement
    // implementations reach them through `Statement`'s forwarders -- and they
    // do nothing unless the count says a transaction is open. Checking at the
    // statement is what finds the first one that would run outside the
    // caller's transaction, rather than finding out at commit time, when all
    // of it has already committed on its own.

    /// Refuse to send a statement into a transaction the server has ended.
    ///
    /// \throws query_build_error, and nothing is sent.
    void before_statement();

    /// Check a statement the engine accepted did not end the transaction.
    ///
    /// DDL's implicit commit on the MySQL family shows here, on the DDL's own
    /// OK packet, and so does a `COMMIT` or `ROLLBACK` sent as raw SQL.
    ///
    /// \throws query_error naming `sql`.
    void after_statement(std::string_view sql);

    /// Record whether a statement the engine refused ended the transaction.
    ///
    /// \param engine_rolled_back whether an error of this kind rolls the
    ///        transaction back, as a deadlock does, rather than ending it some
    ///        other way -- a failed DDL statement on the MySQL family has
    ///        already committed implicitly.
    /// \returns a sentence to append to the error, empty when the transaction
    ///          is unaffected.
    [[nodiscard]] std::string_view after_failed_statement(bool engine_rolled_back) noexcept;

private:
    friend class Statement;

    bool            in_transaction_         = false;
    std::uint64_t   transaction_generation_ = 0;
    TransactionLoss loss_                   = TransactionLoss::none;
};

inline void Statement::before_statement(Connection& connection) {
    connection.before_statement();
}

inline void Statement::after_statement(Connection& connection, std::string_view sql) {
    connection.after_statement(sql);
}

inline std::string_view Statement::after_failed_statement(Connection& connection,
                                                          bool engine_rolled_back) noexcept {
    return connection.after_failed_statement(engine_rolled_back);
}

} // namespace schemata::driver
