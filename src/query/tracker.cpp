#include <schemata/query/tracker.h>

#include <algorithm>
#include <format>
#include <iterator>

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

std::size_t ChangeTracker::apply_all(driver::Connection&     connection,
                                    std::vector<WrittenKey>& written_keys) {
    const auto  dialect = connection.dialect();
    const auto  order   = ordered_indices();
    std::size_t applied = 0;

    // Inserts, parents first.
    for (const std::size_t i : order) {
        Entry& entry = entries_[i];
        if (entry.state != EntityState::added) {
            continue;
        }
        run(connection, insert_statement(*entry.table, entry.entity, dialect));
        ++applied;

        // Read the generated key back, so the entity holds the row's actual
        // identity and anything referencing it can be given the real value
        // rather than a zero.
        if (const Column* identity = identity_column(*entry.table)) {
            written_keys.push_back({entry.entity, identity, identity->get(entry.entity)});
            identity->set(entry.entity, Value{connection.last_insert_id()});
        }
    }
    return apply_rest(connection, order, applied);
}

void ChangeTracker::undo_written_keys(const std::vector<WrittenKey>& keys) noexcept {
    for (auto it = keys.rbegin(); it != keys.rend(); ++it) {
        try {
            it->column->set(it->entity, it->previous);
        } catch (...) {
            // Whatever brought us here is the failure worth reporting.
        }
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

    std::size_t             applied = 0;
    std::vector<WrittenKey> written;

    connection.begin();
    try {
        applied = apply_all(connection, written);
        connection.commit();
    } catch (...) {
        // Undone here rather than inside apply_all, so a commit that fails
        // is covered too: either way those rows are gone and an entity still
        // holding one of their ids would hand it to a child on the retry.
        undo_written_keys(written);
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

    // Every entity this save is about to touch, as it stands now. The
    // caller's transaction can still roll back after this returns, and then
    // the rows are gone and these have to go back to being pending.
    //
    // Only the first save in a transaction records an entity: the state to
    // restore is the one it had when the transaction began, not the one a
    // later save in the same transaction left it in.
    std::vector<Entry> before;
    for (const Entry& entry : entries_) {
        const bool already = staged_ && std::any_of(staged_->entries.begin(),
                                                    staged_->entries.end(),
                                                    [&](const Entry& seen) {
                                                        return seen.entity == entry.entity;
                                                    });
        if (!already) {
            before.push_back(entry);
        }
    }

    std::vector<WrittenKey> written;
    std::size_t             applied = 0;
    try {
        applied = apply_all(connection, written);
    } catch (...) {
        // The rollback is the caller's to make -- they own the transaction --
        // but the keys are ours, and leaving the entries un-baselined is what
        // lets them retry with the same pending changes.
        undo_written_keys(written);
        throw;
    }

    rebaseline();

    if (!staged_) {
        staged_.emplace();
    }
    staged_->entries.insert(staged_->entries.end(), std::make_move_iterator(before.begin()),
                            std::make_move_iterator(before.end()));
    staged_->keys.insert(staged_->keys.end(), written.begin(), written.end());
    return applied;
}

void ChangeTracker::commit_within() noexcept {
    staged_.reset();
}

void ChangeTracker::rollback_within() noexcept {
    if (!staged_) {
        return;
    }

    undo_written_keys(staged_->keys);

    try {
        for (Entry& saved : staged_->entries) {
            const auto it = std::find_if(entries_.begin(), entries_.end(), [&](const Entry& e) {
                return e.entity == saved.entity;
            });
            if (it != entries_.end()) {
                it->state    = saved.state;
                it->snapshot = std::move(saved.snapshot);
            } else if (saved.state == EntityState::removed) {
                // rebaseline() drops what was removed, so its absence is
                // expected and the delete goes back to being pending. An
                // entity the caller has forgotten since the save is absent
                // too, but never with this state, and forgetting is meant to
                // stick.
                entries_.push_back(std::move(saved));
            }
        }
    } catch (...) {
        // Restoring is bookkeeping over memory we already hold; there is
        // nothing useful to do if it fails, and this runs from a destructor.
    }

    staged_.reset();
}

} // namespace schemata
