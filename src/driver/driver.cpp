#include <schemata/driver/driver.h>

#include <schemata/core/error.h>

namespace schemata::driver {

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
    in_transaction_ = true;
    ++transaction_generation_;
}

void Connection::commit() {
    if (!in_transaction_) {
        throw query_build_error(
            "schemata: there is no transaction open on this connection to commit. On the "
            "MySQL family the server would accept this COMMIT and do nothing, which is "
            "how work gets reported as saved after a deadlock, an implicit commit from "
            "DDL, or a rollback issued elsewhere has already discarded it.");
    }

    // What the server thinks, where it will say. This is the case the count
    // cannot cover on its own: a deadlock, a lock-wait timeout or a KILL has
    // already rolled the transaction back, or DDL has already committed it,
    // and the COMMIT below would succeed having committed nothing. Reporting
    // that as saved is how the work disappears.
    if (const auto live = server_in_transaction(); live.has_value() && !*live) {
        in_transaction_ = false;
        throw query_build_error(
            "schemata: the transaction this commit belongs to is no longer open on the "
            "server. Something ended it already -- a deadlock or lock-wait timeout rolled "
            "it back, DDL committed it implicitly, or a ROLLBACK was issued outside "
            "Schemata -- so the work inside it did not survive and committing now would "
            "report success for nothing. Treat it as rolled back and retry it.");
    }

    // Cleared first, and whatever the outcome. A COMMIT the server refuses
    // has ended the transaction just as surely as one it accepted -- it
    // rolls back rather than leaving it open -- and a connection that still
    // believed otherwise would refuse the next begin().
    in_transaction_ = false;
    do_commit();
}

void Connection::rollback() {
    if (!in_transaction_) {
        return;
    }
    in_transaction_ = false;

    // Nothing to send if the server has already let go of it, and a stray
    // ROLLBACK on the MySQL family would be accepted silently -- harmless in
    // itself, but it would also roll back a transaction some *later* code had
    // legitimately opened if the counts ever drifted apart.
    if (const auto live = server_in_transaction(); live.has_value() && !*live) {
        return;
    }
    do_rollback();
}

} // namespace schemata::driver
