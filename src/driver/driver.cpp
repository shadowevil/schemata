#include <schemata/driver/driver.h>

#include <atomic>
#include <format>
#include <utility>

#include <schemata/core/error.h>

namespace schemata::driver {

namespace {

/// Where every transaction on every connection draws its generation from.
///
/// Process-wide rather than per connection, because the question a
/// generation answers -- "is this the transaction my work is sitting in?" --
/// is asked across connections as well as along one. Counting from zero on
/// each connection meant the first transaction on any two of them looked
/// identical, so staging left over on a reopened pool connection passed as
/// live in a different connection's transaction. A number can never be
/// confused with one issued elsewhere if it is only ever issued once.
std::atomic<std::uint64_t> next_generation{0};

/// Why a transaction is no longer there, and what that means for its work.
[[nodiscard]] std::string_view describe(Connection::TransactionLoss loss) noexcept {
    if (loss == Connection::TransactionLoss::rolled_back) {
        return "The engine rolled it back when it refused an earlier statement -- a deadlock, "
               "a lock-wait timeout under innodb_rollback_on_timeout, or a trigger's "
               "RAISE(ROLLBACK) -- so nothing in it survived. Roll it back and retry the work "
               "from the start.";
    }
    return "An earlier statement ended it: DDL on MySQL and MariaDB commits implicitly, and a "
           "stored procedure can commit or roll back where nothing here can see it. What it "
           "held may already be committed, so check the data before retrying anything.";
}

/// Appended to a COMMIT that failed with the connection under it.
constexpr std::string_view lost_commit_note =
    " The outcome of this commit is unknown. MySQL and MariaDB run the COMMIT on the server, "
    "so the transaction may have been committed and the reply lost with the connection, or "
    "rolled back as the session ended -- and nothing here can tell which, since reconnecting "
    "asks a different session. Any work staged in this transaction has been left as it stands "
    "rather than withdrawn: check the data, then say which way it went with "
    "ChangeTracker::commit_within() or rollback_within().";

} // namespace

// Out-of-line so each vtable is emitted once here rather than in every
// translation unit that sees the class definition.
Connection::~Connection() = default;
Statement::~Statement()   = default;

void Connection::begin() {
    if (in_transaction_) {
        throw query_build_error(
            "schemata: a transaction is already open on this connection, and neither "
            "engine nests them -- SQLite refuses a second BEGIN, and MySQL's START "
            "TRANSACTION silently commits whatever was in flight. Finish the outer "
            "transaction first, or use Context::savepoint() for partial rollback -- "
            "which also keeps the change tracker in step, where the connection's own "
            "savepoint() cannot.");
    }

    // Counted only once the statement has actually run: a BEGIN the server
    // refused leaves no transaction, and recording one would make every
    // later commit refuse.
    do_begin();
    in_transaction_         = true;
    loss_                   = TransactionLoss::none;
    transaction_generation_ = next_generation.fetch_add(1, std::memory_order_relaxed) + 1;
}

void Connection::commit() {
    if (!in_transaction_) {
        throw query_build_error(
            "schemata: there is no transaction open on this connection to commit. On the "
            "MySQL family the server would accept this COMMIT and do nothing, which is "
            "how work gets reported as saved after a deadlock, an implicit commit from "
            "DDL, or a rollback issued elsewhere has already discarded it.");
    }

    // The case the count cannot cover on its own: something already ended the
    // transaction, and the COMMIT below would succeed having committed nothing.
    // How it ended decides what the message may claim. A rollback by the
    // engine really did take the work with it; a statement that ended it may
    // just as well have committed it, and saying "it did not survive" there
    // is what sends a caller off to write it a second time.
    const auto live = server_in_transaction();
    if (loss_ != TransactionLoss::none || (live.has_value() && !*live)) {
        in_transaction_ = false;
        if (loss_ == TransactionLoss::none) {
            loss_ = TransactionLoss::outcome_unknown;
        }
        if (loss_ == TransactionLoss::rolled_back) {
            throw query_build_error(
                "schemata: the transaction this commit belongs to was rolled back by the "
                "engine when it refused an earlier statement -- a deadlock, a lock-wait "
                "timeout under innodb_rollback_on_timeout, or a trigger's RAISE(ROLLBACK) -- "
                "so the work inside it did not survive and committing now would report "
                "success for nothing. Treat it as rolled back and retry it.");
        }
        throw query_build_error(
            "schemata: the transaction this commit belongs to was already ended by a "
            "statement inside it -- DDL on MySQL and MariaDB commits implicitly, and a stored "
            "procedure can commit or roll back out of sight. Whether the work "
            "before that statement was committed or discarded cannot be told from here, so "
            "this neither reports it as saved nor puts it back as pending. Check the data, "
            "then say which way it went with ChangeTracker::commit_within() or "
            "rollback_within().");
    }

    // A refused COMMIT has not always ended the transaction. SQLite's busy
    // COMMIT in rollback-journal mode leaves it active, holding its write lock
    // -- and with the count already clear nothing would ever close it, so
    // neither this connection nor anybody else on the file could write again
    // until it closed. Where the server says it is still open, it is rolled
    // back here, which is what makes "a failed commit means nothing happened"
    // true wherever it is true at all.
    const auto roll_back_if_still_open = [this](std::optional<bool> after) {
        if (!after.has_value() || !*after) {
            return false;
        }
        try {
            do_rollback();
        } catch (...) {
            // The refused COMMIT is the failure worth reporting.
        }
        return true;
    };

    // Cleared before the statement, so the statement hooks see a connection
    // that is ending its own transaction rather than one that lost it.
    in_transaction_ = false;
    try {
        do_commit();
    } catch (const connection_error& e) {
        if (roll_back_if_still_open(server_in_transaction()) || dialect() == Dialect::sqlite) {
            throw;
        }
        // The MySQL family runs the COMMIT on the server, so a connection that
        // dies under one takes the answer with it rather than the commit: the
        // transaction may have been committed and the reply lost, or rolled
        // back as the session ended. Recorded as unknown rather than guessed,
        // and said out loud in the error, because the guess that a failed
        // commit changed nothing is the one that quietly loses a write.
        loss_ = TransactionLoss::outcome_unknown;
        throw connection_error(std::format("{}{}", e.what(), lost_commit_note), e.dialect(),
                               e.native_code(), e.sqlstate());
    } catch (...) {
        const auto after = server_in_transaction();
        if (!roll_back_if_still_open(after) && !after.has_value() &&
            dialect() != Dialect::sqlite) {
            // The status could not be read afterwards, so whether the COMMIT
            // reached the server is exactly as unknown as above.
            loss_ = TransactionLoss::outcome_unknown;
        }
        throw;
    }
}

void Connection::rollback() {
    if (!in_transaction_) {
        return;
    }
    in_transaction_ = false;

    // Decided by the server wherever it can say, not by what the connection
    // last recorded. A ROLLBACK is sent whenever the transaction is still
    // open there, because nothing else will ever close it: a lock-wait
    // timeout that was taken for a rollback left exactly such an orphan, and
    // the next START TRANSACTION committed it implicitly.
    //
    // Nothing is sent once the server has let go of it. A stray ROLLBACK on
    // the MySQL family would be accepted silently -- harmless in itself, but
    // it would also roll back a transaction some later code had legitimately
    // opened.
    if (const auto live = server_in_transaction(); live.has_value() && !*live) {
        if (loss_ == TransactionLoss::none) {
            loss_ = TransactionLoss::outcome_unknown;
        }
        return;
    }
    do_rollback();
}

void Connection::reset_transaction() {
    const auto live    = server_in_transaction();
    const bool counted = std::exchange(in_transaction_, false);

    // Whatever the server says, where it can say; otherwise the count. A
    // BEGIN sent as raw SQL, or a SQLite SAVEPOINT outside a transaction, is
    // invisible to the count and plain to the server, and a connection
    // changing hands has to shed those too.
    if (live.has_value() ? *live : counted) {
        do_rollback();
    }
}

void Connection::reset_session() {
    // The rollback goes first. Rolling back is what the previous borrower's
    // transaction needs, and it has to happen while that borrower's settings
    // are still in force: a session left in autocommit = 0 has an open
    // transaction whether or not anybody said BEGIN.
    reset_transaction();
    do_reset_session();
}

void Connection::require_live_transaction(std::string_view what) const {
    if (!in_transaction_) {
        return;
    }
    const auto live = server_in_transaction();
    if (loss_ == TransactionLoss::none && (!live.has_value() || *live)) {
        return;
    }
    const auto loss =
        loss_ == TransactionLoss::none ? TransactionLoss::outcome_unknown : loss_;
    throw query_build_error(std::format(
        "schemata: {} cannot join the transaction open on this connection, because the "
        "server has already ended it. Joining would run every statement on its own, "
        "committed at once, while the code around it still believed it could roll them "
        "back. {}",
        what, describe(loss)));
}

void Connection::before_statement() {
    if (!in_transaction_) {
        return;
    }
    if (loss_ == TransactionLoss::none) {
        const auto live = server_in_transaction();
        if (!live.has_value() || *live) {
            return;
        }
        // Ended without any statement here noticing: a driver that cannot
        // watch its own statements. Nothing says which way it went.
        loss_ = TransactionLoss::outcome_unknown;
    }
    throw query_build_error(std::format(
        "schemata: the transaction open on this connection has already ended on the server, "
        "so this statement was not sent. Run now, it would execute outside that transaction "
        "and commit on its own. {}",
        describe(loss_)));
}

void Connection::after_statement(std::string_view sql) {
    if (!in_transaction_ || loss_ != TransactionLoss::none) {
        return;
    }
    const auto live = server_in_transaction();
    if (!live.has_value() || *live) {
        return;
    }
    loss_ = TransactionLoss::outcome_unknown;
    throw query_error(
        std::format(
            "schemata: '{}' ended the transaction open on this connection. On MySQL and "
            "MariaDB DDL commits implicitly -- CREATE, ALTER, DROP, TRUNCATE and RENAME among "
            "others -- and a stored procedure can commit or roll back inside itself. Either way "
            "the work before this statement is no longer the transaction's to roll back, and "
            "nothing more will be sent inside it. Finish the transaction, check what was "
            "committed, and resolve any staged work with ChangeTracker::commit_within() or "
            "rollback_within().",
            sql),
        dialect(), 0);
}

std::string_view Connection::after_failed_statement(TransactionEnding ending) noexcept {
    if (!in_transaction_ || loss_ != TransactionLoss::none) {
        return {};
    }
    try {
        const auto live = server_in_transaction();
        if (!live.has_value() || *live) {
            return {};
        }
    } catch (...) {
        return {};
    }
    if (ending == TransactionEnding::rolled_back) {
        loss_ = TransactionLoss::rolled_back;
        return " The engine rolled back the whole transaction along with this statement, so "
               "nothing in it survived and nothing more will be sent inside it: roll it back "
               "and retry the work from the start.";
    }
    loss_ = TransactionLoss::outcome_unknown;
    if (ending == TransactionEnding::implicit_commit) {
        return " The transaction open on this connection ended along with it: on MySQL and "
               "MariaDB a DDL statement commits implicitly before it runs, so the work before "
               "it is committed whether the statement itself succeeded or not, and nothing "
               "more will be sent inside it.";
    }
    return " The transaction open on this connection ended along with it, and what ended it "
           "is not visible from here -- a stored procedure or a script can commit or roll back "
           "statements of its own. What the transaction held may or may not have been "
           "committed, so check the data; nothing more will be sent inside it.";
}

} // namespace schemata::driver
