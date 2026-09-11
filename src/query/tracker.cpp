#include <schemata/query/tracker.h>

#include <algorithm>
#include <format>

#include <schemata/query/query.h>
#include <schemata/schema/differ.h>
#include <schemata/sql/dml.h>

namespace schemata {
namespace {

/// Run one statement and its bindings.
void run(driver::Connection& connection, const SqlFragment& fragment) {
    auto stmt = connection.prepare(fragment.text);
    bind_params(*stmt, fragment.params);
    (void)stmt->step();
}

} // namespace

void ChangeTracker::enter(void* entity, std::type_index type, EntityState state) {
    const Table* table = model_->find(type);
    if (table == nullptr) {
        throw query_build_error(
            "schemata: this entity is not registered in the model; call add<T>() first");
    }

    // Re-registering an entity replaces its state rather than duplicating
    // it, so add() then remove() on the same object is the last word instead
    // of two conflicting statements.
    //
    // Matched on the table as well as the address, because an address alone
    // is not an identity: an entity destroyed without forget() leaves its
    // slot free for something else, and rebinding a stale entry would read
    // the new object through the old type's accessors -- a string accessor
    // at the wrong offset. Re-pointing the entry is the repair; it costs one
    // comparison and turns memory corruption into correct behaviour.
    for (Entry& existing : entries_) {
        if (existing.entity != entity) {
            continue;
        }
        existing.table = table;
        existing.state = state;
        existing.snapshot.clear();
        if (state != EntityState::added) {
            existing.snapshot = capture(*table, entity);
        }
        return;
    }

    Entry entry;
    entry.entity = entity;
    entry.table  = table;
    entry.state  = state;
    if (state != EntityState::added) {
        // An added entity has nothing to compare against: every column is
        // new. Only an existing row gets a snapshot.
        entry.snapshot = capture(*table, entity);
    }
    entries_.push_back(std::move(entry));
}

void ChangeTracker::release(const void* entity) noexcept {
    const auto it = std::find_if(entries_.begin(), entries_.end(),
                                 [&](const Entry& e) { return e.entity == entity; });
    if (it != entries_.end()) {
        entries_.erase(it);
    }
}

bool ChangeTracker::has_work() const {
    for (const Entry& entry : entries_) {
        if (entry.state != EntityState::unchanged) {
            return true;  // an insert or a delete always has something to do
        }
        for (std::size_t i = 0; i < entry.table->columns.size(); ++i) {
            const Column& column = entry.table->columns[i];
            if (column.identity || column.primary_key || !column.get) {
                continue;
            }
            if (!(column.get(entry.entity) == entry.snapshot[i])) {
                return true;
            }
        }
    }
    return false;
}

std::vector<std::size_t> ChangeTracker::ordered_indices() const {
    // creation_order sorts tables so that a foreign key's target comes
    // first, which is the same order rows have to be inserted in.
    std::vector<std::string> cyclic;
    const auto               order = creation_order(*model_, &cyclic);

    std::vector<std::size_t> indices;
    indices.reserve(entries_.size());

    for (const Table* table : order) {
        for (std::size_t i = 0; i < entries_.size(); ++i) {
            if (entries_[i].table == table) {
                indices.push_back(i);
            }
        }
    }

    // Tables in a dependency cycle cannot be ordered against each other, so
    // their rows keep the order they were registered in. A self-referencing
    // table is the usual case, and there the caller has to add the parent
    // before the child regardless -- no automatic ordering could know which
    // row is which.
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        if (std::find(indices.begin(), indices.end(), i) == indices.end()) {
            indices.push_back(i);
        }
    }
    return indices;
}

std::size_t ChangeTracker::apply_all(driver::Connection& connection) {
    const auto  dialect = connection.dialect();
    const auto  order   = ordered_indices();
    std::size_t applied = 0;

    /// A generated key written into an entity, and what it held before.
    ///
    /// If a later statement fails the whole batch is rolled back, so those
    /// rows no longer exist. An entity still holding one of their ids would
    /// hand it to a child on the retry and produce a foreign key violation
    /// against a row that was never there.
    struct WrittenKey {
        void*         entity;
        const Column* column;
        Value         previous;
    };
    std::vector<WrittenKey> written_keys;

    const auto undo_written_keys = [&written_keys]() noexcept {
        for (auto it = written_keys.rbegin(); it != written_keys.rend(); ++it) {
            try {
                it->column->set(it->entity, it->previous);
            } catch (...) {
                // Already unwinding; the original failure is the one worth
                // reporting.
            }
        }
    };

    try {
        // Inserts, parents first.
        for (const std::size_t i : order) {
            Entry& entry = entries_[i];
            if (entry.state != EntityState::added) {
                continue;
            }
            run(connection, insert_statement(*entry.table, entry.entity, dialect));
            ++applied;

            // Read the generated key back, so the entity holds the row's
            // actual identity and anything referencing it can be given the
            // real value rather than a zero.
            if (const Column* identity = identity_column(*entry.table)) {
                written_keys.push_back({entry.entity, identity, identity->get(entry.entity)});
                identity->set(entry.entity, Value{connection.last_insert_id()});
            }
        }
        return apply_rest(connection, order, applied);
    } catch (...) {
        undo_written_keys();
        throw;
    }
}

std::size_t ChangeTracker::apply_rest(driver::Connection&             connection,
                                      const std::vector<std::size_t>& order,
                                      std::size_t                     applied) {
    const auto dialect = connection.dialect();

    // Updates. Order among them does not matter: every one addresses a row
    // that already exists and none creates a dependency.
    for (const std::size_t i : order) {
        Entry& entry = entries_[i];
        if (entry.state != EntityState::unchanged) {
            continue;
        }
        const auto statement =
            update_statement(*entry.table, entry.entity, entry.snapshot, dialect);
        if (!statement) {
            continue;  // nothing changed, so nothing is sent
        }
        run(connection, *statement);
        ++applied;
    }

    // Deletes, children first: the reverse of the insert order.
    for (auto it = order.rbegin(); it != order.rend(); ++it) {
        Entry& entry = entries_[*it];
        if (entry.state != EntityState::removed) {
            continue;
        }
        // By the snapshotted key, not the entity's current one: a key
        // changed on a tracked entity would otherwise address a different
        // row entirely, and delete it.
        run(connection, delete_statement(*entry.table, entry.snapshot, dialect));
        ++applied;
    }

    return applied;
}

void ChangeTracker::rebaseline() {
    // What was added is now an ordinary row, what was updated matches its
    // snapshot again, and what was removed is gone. Without this, saving
    // twice would repeat every statement.
    std::vector<Entry> kept;
    kept.reserve(entries_.size());
    for (Entry& entry : entries_) {
        if (entry.state == EntityState::removed) {
            continue;
        }
        entry.state    = EntityState::unchanged;
        entry.snapshot = capture(*entry.table, entry.entity);
        kept.push_back(std::move(entry));
    }
    entries_ = std::move(kept);
}

std::size_t ChangeTracker::save_changes(driver::Connection& connection) {
    if (!has_work()) {
        // Nothing to send, so no transaction either. On SQLite that matters
        // beyond the round trip: BEGIN IMMEDIATE takes the write lock up
        // front, so a no-op save would block other writers for the busy
        // timeout or fail outright with SQLITE_BUSY.
        return 0;
    }

    std::size_t applied = 0;
    connection.begin();
    try {
        applied = apply_all(connection);
        connection.commit();
    } catch (...) {
        try {
            connection.rollback();
        } catch (...) {
            // The original failure is the one worth reporting.
        }
        throw;
    }

    rebaseline();
    return applied;
}

std::size_t ChangeTracker::save_within(driver::Connection& connection) {
    if (!has_work()) {
        return 0;
    }
    // Deliberately no try/catch: the caller owns the transaction, so the
    // rollback is theirs to make. Leaving the entries un-baselined on the
    // way out is what lets them retry with the same pending changes.
    const auto applied = apply_all(connection);
    rebaseline();
    return applied;
}

} // namespace schemata
