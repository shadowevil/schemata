#pragma once

#include <cstddef>
#include <optional>
#include <typeindex>
#include <vector>

#include <schemata/core/error.h>
#include <schemata/core/value.h>
#include <schemata/driver/driver.h>
#include <schemata/model/model.h>

namespace schemata {

/// What a tracked entity is waiting to become.
enum class EntityState {
    /// Not in the database yet.
    added,

    /// In the database. Whether it needs an UPDATE is decided at save time
    /// by comparing against the snapshot, not by the caller saying so.
    unchanged,

    /// In the database, and to be deleted.
    removed,
};

/// Pending row changes, applied together by `save_changes()`.
///
/// The tracker holds pointers to entities the caller owns; it never copies
/// them and never takes ownership. That follows from D3 -- there is no
/// identity map and no proxying, so an entity is a plain struct that happens
/// to be known to the tracker. The consequence is the one rule here: a
/// tracked entity must outlive the tracker, or be released with `forget()`.
///
/// Worth stating plainly, because breaking it is quiet. Nothing detects a
/// tracked entity going out of scope -- there is no identity map to notice
/// and no proxy to intercept -- so the next `save_changes()` reads whatever
/// now occupies that memory and sends an UPDATE built from it. The statement
/// succeeds. The shape that does it is an ordinary-looking loop that declares
/// its entity inside the body and tracks it, and the fix is to keep the
/// entities alive for as long as the tracker refers to them: a vector that
/// outlives the loop, or `forget()` before each one goes.
///
/// What it does hold is a snapshot of each tracked entity's column values,
/// taken when it was tracked. That is what makes the UPDATE minimal: at save
/// time the current values are compared against the snapshot and only the
/// columns that actually differ are sent.
class ChangeTracker {
public:
    explicit ChangeTracker(const Model& model) : model_(&model) {}

    /// A tracker outlives the expression that made it, so a temporary model
    /// would dangle from the first call onwards. Refused at compile time
    /// rather than left to surface as a crash somewhere else.
    explicit ChangeTracker(const Model&&) = delete;

    /// Register a new entity to be inserted.
    template <typename T>
    void add(T& entity) {
        enter(&entity, std::type_index(typeid(T)), EntityState::added);
    }

    /// Register an entity that already exists, snapshotting it.
    ///
    /// Call this after materialising a row you intend to modify. Anything
    /// changed on it afterwards becomes the UPDATE.
    template <typename T>
    void track(T& entity) {
        enter(&entity, std::type_index(typeid(T)), EntityState::unchanged);
    }

    /// Register an existing entity to be deleted.
    template <typename T>
    void remove(T& entity) {
        enter(&entity, std::type_index(typeid(T)), EntityState::removed);
    }

    /// Stop tracking an entity, discarding any pending change to it.
    ///
    /// The way to release an entity that is about to go out of scope.
    template <typename T>
    void forget(T& entity) {
        release(&entity);
    }

    /// How many entities are tracked, whatever their state.
    [[nodiscard]] std::size_t tracked() const noexcept { return entries_.size(); }

    /// Forget everything without applying it.
    void clear() noexcept { entries_.clear(); }

    /// Apply every pending change, in one transaction.
    ///
    /// Order follows the foreign keys: inserts run parent-first so a row
    /// never references one that does not exist yet, and deletes run in
    /// reverse so a row is never removed while something still points at it.
    /// Within one table, the order entities were registered is preserved.
    ///
    /// A generated key is read back into the entity after its insert, so the
    /// entity holds the row's real identity when this returns.
    ///
    /// What that does *not* do is fill in a child's foreign key. Navigations
    /// are value containers with no link back to the parent object (D3), so
    /// nothing here can know that `post.author_id` was meant to follow
    /// `user.id`. Adding both in one call would send whatever `author_id`
    /// happened to hold -- a zero -- and the server would reject it. Insert
    /// the parent, read its key off the entity, assign it, then save the
    /// child:
    ///
    ///     tracker.add(user);
    ///     tracker.save_changes(db);      // user.id is now the real key
    ///     post.author_id = user.id;
    ///     tracker.add(post);
    ///     tracker.save_changes(db);
    ///
    /// Deletes have no such gap: the keys already exist, so parents and
    /// children can go in one call and the ordering here handles them.
    ///
    /// After a successful save every added and unchanged entity is tracked
    /// as unchanged with a fresh snapshot, and removed entities are
    /// forgotten -- so calling twice does not repeat the work.
    ///
    /// \returns the number of statements executed.
    /// \throws  anything the driver raises. The transaction is rolled back
    ///          first, so a failed save leaves the database as it was.
    std::size_t save_changes(driver::Connection& connection);

    /// Apply every pending change without opening a transaction.
    ///
    /// For a caller that already has one open. Neither engine nests
    /// transactions, and they fail differently: SQLite refuses a second
    /// BEGIN, while MySQL's START TRANSACTION silently commits whatever was
    /// in flight -- so a nested save would quietly end the caller's
    /// transaction and leave half its work committed.
    ///
    /// On failure the entries are left untouched rather than re-baselined,
    /// so the caller's rollback and a later retry still see the same pending
    /// changes.
    ///
    /// Success is not the end of it either. The caller's transaction may
    /// still roll back after this returns, and then the rows are gone --
    /// so what was applied is staged rather than baselined, and the caller
    /// has to say which way it went with `commit_within()` or
    /// `rollback_within()`. `Context::Scope` does that for you; a caller
    /// driving a `Transaction` by hand has to do it itself.
    std::size_t save_within(driver::Connection& connection);

    /// The transaction a `save_within()` joined has committed.
    ///
    /// What was applied is now permanent, so the staged undo is dropped and
    /// the entries stay baselined.
    void commit_within() noexcept;

    /// The transaction a `save_within()` joined has rolled back.
    ///
    /// Puts the tracker back as it was before the save: inserts and deletes
    /// become pending again, updated entities go back to their old snapshots,
    /// and generated keys written into entities are undone -- those rows no
    /// longer exist, and an entity still holding one would hand it to a child
    /// on the retry.
    ///
    /// Entities the caller has tracked since the save are left alone, and so
    /// is one it has since forgotten.
    void rollback_within() noexcept;

private:
    struct Entry {
        void*              entity = nullptr;
        const Table*       table  = nullptr;
        EntityState        state  = EntityState::added;
        std::vector<Value> snapshot;
    };

    /// A generated key written into an entity, and what it held before.
    ///
    /// Kept so it can be put back if the rows it came from never survive:
    /// an entity still holding the id of a row that was rolled back would
    /// hand it to a child on the retry and produce a foreign key violation
    /// against a row that was never there.
    struct WrittenKey {
        void*         entity = nullptr;
        const Column* column = nullptr;
        Value         previous;
    };

    /// A save that has been applied but whose transaction has not resolved.
    ///
    /// `entries` holds each touched entity as it stood the first time a save
    /// in this transaction touched it, which is what the rollback restores.
    struct Staged {
        std::vector<Entry>      entries;
        std::vector<WrittenKey> keys;
    };

    /// True when anything is actually pending: an insert, a delete, or a
    /// tracked entity whose columns differ from its snapshot.
    [[nodiscard]] bool has_work() const;

    /// Run every pending statement, in order. No transaction of its own.
    ///
    /// Generated keys written into entities are appended to `written_keys`,
    /// including when this throws: whether they are put back depends on
    /// whether the caller's transaction survives, which only the caller
    /// knows.
    std::size_t apply_all(driver::Connection& connection, std::vector<WrittenKey>& written_keys);

    /// Put generated keys back the way they were before they were written.
    static void undo_written_keys(const std::vector<WrittenKey>& keys) noexcept;

    /// The updates and deletes, once the inserts have landed.
    std::size_t apply_rest(driver::Connection&             connection,
                           const std::vector<std::size_t>& order,
                           std::size_t                     applied);

    /// Mark what was applied as the new baseline and drop what was removed.
    void rebaseline();

    void enter(void* entity, std::type_index type, EntityState state);
    void release(const void* entity) noexcept;

    /// Entry indices grouped by table, in foreign-key dependency order.
    [[nodiscard]] std::vector<std::size_t> ordered_indices() const;

    const Model*       model_;
    std::vector<Entry> entries_;

    /// Set between a `save_within()` and the commit or rollback that decides
    /// whether it counted.
    std::optional<Staged> staged_;
};

} // namespace schemata
