// The order the diff's operations come out in.
//
// Every dependency in a schema runs one way: an index, a foreign key and a
// trigger all name columns, and a child table names its parent. So a teardown
// has to run inwards -- trigger, key, index, then the column -- and a build-up
// outwards, and extra tables have to go children first.
//
// Getting this wrong does not merely fail: on SQLite it wedges. The same diff
// is proposed on every subsequent run and refused the same way, and no option
// gets past it, so the schema can never move forward again. That is why this
// is checked without a server as well as with one -- the live suites prove the
// statements work, this proves they are ordered before anyone runs them.

#include "harness.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <schemata/model/entity.h>
#include <schemata/schema/differ.h>
#include <schemata/schema/snapshot.h>

using namespace schemata;

namespace {

SnapshotColumn snap_column(std::string name, ColumnType type, bool nullable = true) {
    SnapshotColumn c;
    c.name     = std::move(name);
    c.type     = type;
    c.nullable = nullable;
    return c;
}

SnapshotColumn snap_key() {
    SnapshotColumn c  = snap_column("id", ColumnType::int64, false);
    c.primary_key     = true;
    c.identity        = true;
    return c;
}

/// Where `kind` sits in the emitted diff, or -1 when it is not there.
[[nodiscard]] int position_of(const SchemaDiff& diff, OperationKind kind) {
    for (std::size_t i = 0; i < diff.operations.size(); ++i) {
        if (diff.operations[i].kind == kind) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

[[nodiscard]] int position_of_table(const SchemaDiff& diff, std::string_view table) {
    for (std::size_t i = 0; i < diff.operations.size(); ++i) {
        if (diff.operations[i].kind == OperationKind::drop_table &&
            diff.operations[i].table == table) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

DiffOptions dropping_extras() {
    DiffOptions options;
    options.drop_extra_tables = true;
    return options;
}

// ---------------------------------------------------------------------------
// A model with one table and one column, so anything the snapshot carries
// beyond that is something the diff has to take away.
// ---------------------------------------------------------------------------
struct Doc {
    std::int64_t id{};
    std::string  title;
};

Model one_column_model() {
    Model m;
    m.add<Doc>();
    return m;
}

/// A table whose column carries `on_update_now`, which on SQLite is a
/// trigger with a name this library chooses.
struct Stamped {
    std::int64_t        id{};
    schemata::timestamp touched;
};

Model stamped_model() {
    Model m;
    m.add<Stamped>();
    return m;
}

} // namespace

template <>
struct schemata::Entity<Doc> {
    static void describe(EntityBuilder<Doc>& e) {
        e.table("doc");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, title).max_length(80);
    }
};

template <>
struct schemata::Entity<Stamped> {
    static void describe(EntityBuilder<Stamped>& e) {
        e.table("stamped");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, touched).on_update_now();
    }
};

namespace {

/// The live table, plus whatever the caller hangs off `tag`.
SnapshotTable doc_with_tag() {
    SnapshotTable t;
    t.name = "doc";
    t.columns.push_back(snap_key());
    t.columns.push_back(snap_column("title", ColumnType::text, false));
    t.columns.push_back(snap_column("tag", ColumnType::text));
    return t;
}

SchemaSnapshot snapshot_of(SnapshotTable table, Dialect dialect) {
    SchemaSnapshot s;
    s.dialect = dialect;
    s.tables.push_back(std::move(table));
    return s;
}

TEST(diff_order, an_index_comes_off_before_the_column_it_covers) {
    // SQLite: "error in index IX_doc_tag after drop column: no such column".
    // MySQL drops the index itself with the column and then refuses the
    // explicit DROP INDEX with 1091. Two different complaints, one cause.
    for (const Dialect dialect : {Dialect::sqlite, Dialect::mysql, Dialect::mariadb}) {
        SnapshotTable live = doc_with_tag();
        SnapshotIndex ix;
        ix.name    = "IX_doc_tag";
        ix.columns = {"tag"};
        live.indexes.push_back(ix);

        const auto diff = diff_schema(one_column_model(), snapshot_of(live, dialect), dialect,
                                      DiffOptions{});

        const int index = position_of(diff, OperationKind::drop_index);
        const int column = position_of(diff, OperationKind::drop_column);
        CHECK(index >= 0);
        CHECK(column >= 0);
        CHECK(index < column);
    }
}

TEST(diff_order, a_foreign_key_comes_off_before_the_column_it_needs) {
    // InnoDB: "Cannot drop column 'other_id': needed in a foreign key
    // constraint". The MySQL family only, since SQLite has no way to drop a
    // constraint and rebuilds the table instead.
    for (const Dialect dialect : {Dialect::mysql, Dialect::mariadb}) {
        SnapshotTable live = doc_with_tag();
        live.columns.push_back(snap_column("other_id", ColumnType::int64));

        SnapshotForeignKey fk;
        fk.name               = "FK_doc_other";
        fk.columns            = {"other_id"};
        fk.referenced_table   = "other";
        fk.referenced_columns = {"id"};
        live.foreign_keys.push_back(fk);

        const auto diff = diff_schema(one_column_model(), snapshot_of(live, dialect), dialect,
                                      DiffOptions{});

        const int key = position_of(diff, OperationKind::drop_foreign_key);
        const int column = position_of(diff, OperationKind::drop_column);
        CHECK(key >= 0);
        CHECK(column >= 0);
        CHECK(key < column);
    }
}

TEST(diff_order, a_dropped_column_takes_its_on_update_trigger_with_it) {
    // SQLite models on_update_now as a trigger, and the trigger body names
    // NEW.<column>. Drop the column with the trigger still attached and
    // SQLite refuses -- forever, since the same diff comes back every run.
    //
    // The trigger is not in the model at all once the column is gone, so
    // nothing walking the model's columns can find it.
    SnapshotTable live = doc_with_tag();
    live.columns.back().on_update_now = true;

    const auto diff = diff_schema(one_column_model(), snapshot_of(live, Dialect::sqlite),
                                  Dialect::sqlite, DiffOptions{});

    const int trigger = position_of(diff, OperationKind::drop_trigger);
    const int column  = position_of(diff, OperationKind::drop_column);
    CHECK(trigger >= 0);
    CHECK(column >= 0);
    CHECK(trigger < column);

    // And it names the trigger the reader would have recognised, not some
    // other spelling -- otherwise the DROP is aimed at nothing.
    const auto& op = diff.operations[static_cast<std::size_t>(trigger)];
    CHECK_EQ(op.object, std::string("trg_doc_tag_on_update"));
    CHECK(op.severity == Severity::destructive);
}

TEST(diff_order, an_sqlite_without_drop_column_rebuilds_the_table_instead) {
    // ALTER TABLE ... DROP COLUMN arrived in SQLite 3.35, and Debian 11 and
    // RHEL 9 ship 3.34, where the statement is a syntax error on every run.
    // The rebuild leaves the column behind instead -- still destructive, so
    // still refused without the opt-in.
    auto live                   = snapshot_of(doc_with_tag(), Dialect::sqlite);
    live.drops_columns_in_place = false;

    const auto diff = diff_schema(one_column_model(), live, Dialect::sqlite, DiffOptions{});

    CHECK_EQ(position_of(diff, OperationKind::drop_column), -1);
    const int rebuild = position_of(diff, OperationKind::rebuild_table);
    CHECK(rebuild >= 0);
    if (rebuild < 0) {
        return;
    }
    const auto& op = diff.operations[static_cast<std::size_t>(rebuild)];
    CHECK(op.severity == Severity::destructive);
    CHECK(op.description.find("drop column 'doc.tag'") != std::string::npos);
    bool copied = false;
    for (const auto& statement : op.statements) {
        CHECK(statement.find("DROP COLUMN") == std::string::npos);
        // The copy names what survives, and the dropped column is not in it.
        if (statement.starts_with("INSERT INTO")) {
            copied = true;
            CHECK(statement.find("\"tag\"") == std::string::npos);
            CHECK(statement.find("\"title\"") != std::string::npos);
        }
    }
    CHECK(copied);
}

TEST(diff_order, everything_that_names_a_column_comes_off_before_it) {
    // Trigger and index together on SQLite, which is where both apply: the
    // ordering has to hold between the teardown steps as well, not just
    // between each of them and the column.
    //
    // No foreign key here, and deliberately -- see the next test.
    SnapshotTable live = doc_with_tag();
    live.columns.back().on_update_now = true;

    SnapshotIndex ix;
    ix.name    = "IX_doc_tag";
    ix.columns = {"tag"};
    live.indexes.push_back(ix);

    const auto diff = diff_schema(one_column_model(), snapshot_of(live, Dialect::sqlite),
                                  Dialect::sqlite, DiffOptions{});

    const int trigger = position_of(diff, OperationKind::drop_trigger);
    const int index   = position_of(diff, OperationKind::drop_index);
    const int column  = position_of(diff, OperationKind::drop_column);
    CHECK(trigger >= 0);
    CHECK(index >= 0);
    CHECK(column >= 0);
    CHECK(trigger < index);
    CHECK(index < column);
}

TEST(diff_order, a_sqlite_rebuild_absorbs_the_ordering_rather_than_needing_it) {
    // SQLite cannot drop a constraint, so a foreign key change turns the
    // whole table's work into one rebuild -- and the rebuild creates the
    // table from the model, indexes and triggers included, so there is
    // nothing left to order.
    //
    // Worth pinning: it is the reason the ordering above is tested without a
    // foreign key, and it would be easy to "fix" the rebuild into emitting
    // separate operations again and reintroduce the wedge.
    SnapshotTable live = doc_with_tag();
    live.columns.back().on_update_now = true;

    SnapshotForeignKey fk;
    fk.name               = "FK_doc_other";
    fk.columns            = {"id"};
    fk.referenced_table   = "other";
    fk.referenced_columns = {"id"};
    live.foreign_keys.push_back(fk);

    const auto diff = diff_schema(one_column_model(), snapshot_of(live, Dialect::sqlite),
                                  Dialect::sqlite, DiffOptions{});

    CHECK_EQ(diff.operations.size(), std::size_t{1});
    CHECK(diff.operations[0].kind == OperationKind::rebuild_table);
}

TEST(diff_order, a_new_index_is_created_after_the_column_it_covers) {
    // The mirror of the teardown, and the reason the phases are ordered
    // rather than simply reversed: a build-up step depends on the column work
    // having happened, not on it not having happened.
    //
    // On MySQL: the column is NOT NULL with no default, which SQLite can add
    // only by rebuilding the table, and a rebuild has no phases to order.
    SnapshotTable live;
    live.name = "doc";
    live.columns.push_back(snap_key());

    Model m;
    m.add<Doc>();

    const auto diff =
        diff_schema(m, snapshot_of(live, Dialect::mysql), Dialect::mysql, DiffOptions{});

    const int added = position_of(diff, OperationKind::add_column);
    CHECK(added >= 0);
    const int created = position_of(diff, OperationKind::create_index);
    if (created >= 0) {
        CHECK(added < created);
    }
}

TEST(diff_order, extra_tables_are_dropped_children_first) {
    // "Cannot drop table 'aaa_parent' referenced by a foreign key constraint
    // 'FK_zzz' on table 'zzz_child'." Named so that alphabetical order -- what
    // the reader produces -- is the reverse of what is safe.
    for (const Dialect dialect : {Dialect::sqlite, Dialect::mysql, Dialect::mariadb}) {
        SchemaSnapshot snapshot;
        snapshot.dialect = dialect;

        SnapshotTable parent;
        parent.name = "aaa_parent";
        parent.columns.push_back(snap_key());
        snapshot.tables.push_back(parent);

        SnapshotTable child;
        child.name = "zzz_child";
        child.columns.push_back(snap_key());
        child.columns.push_back(snap_column("parent_id", ColumnType::int64));
        SnapshotForeignKey fk;
        fk.name               = "FK_zzz";
        fk.columns            = {"parent_id"};
        fk.referenced_table   = "aaa_parent";
        fk.referenced_columns = {"id"};
        child.foreign_keys.push_back(fk);
        snapshot.tables.push_back(child);

        const auto diff = diff_schema(Model{}, snapshot, dialect, dropping_extras());

        const int parent_at = position_of_table(diff, "aaa_parent");
        const int child_at  = position_of_table(diff, "zzz_child");
        CHECK(parent_at >= 0);
        CHECK(child_at >= 0);
        CHECK(child_at < parent_at);
    }
}

TEST(diff_order, a_chain_of_extra_tables_unwinds_from_the_far_end) {
    // Three deep, and the safe order is the exact reverse of the name order
    // the reader hands over -- so a sort that merely reverses would pass this
    // by luck. `b` references `a`, `c` references `b`.
    SchemaSnapshot snapshot;
    snapshot.dialect = Dialect::mysql;

    const std::string names[] = {"a", "b", "c"};
    for (std::size_t i = 0; i < 3; ++i) {
        SnapshotTable t;
        t.name = names[i];
        t.columns.push_back(snap_key());
        if (i > 0) {
            t.columns.push_back(snap_column("prev_id", ColumnType::int64));
            SnapshotForeignKey fk;
            fk.name               = "FK_" + names[i];
            fk.columns            = {"prev_id"};
            fk.referenced_table   = names[i - 1];
            fk.referenced_columns = {"id"};
            t.foreign_keys.push_back(fk);
        }
        snapshot.tables.push_back(std::move(t));
    }

    const auto diff = diff_schema(Model{}, snapshot, Dialect::mysql, dropping_extras());

    CHECK_EQ(diff.operations.size(), std::size_t{3});
    CHECK(position_of_table(diff, "c") < position_of_table(diff, "b"));
    CHECK(position_of_table(diff, "b") < position_of_table(diff, "a"));
}

TEST(diff_order, a_table_that_references_itself_is_still_dropped) {
    // A self-reference must not hold a table back from its own drop, or the
    // cycle escape swallows an ordinary case.
    SchemaSnapshot snapshot;
    snapshot.dialect = Dialect::mysql;

    SnapshotTable t;
    t.name = "node";
    t.columns.push_back(snap_key());
    t.columns.push_back(snap_column("parent_id", ColumnType::int64));
    SnapshotForeignKey fk;
    fk.name               = "FK_node_node";
    fk.columns            = {"parent_id"};
    fk.referenced_table   = "node";
    fk.referenced_columns = {"id"};
    t.foreign_keys.push_back(fk);
    snapshot.tables.push_back(std::move(t));

    const auto diff = diff_schema(Model{}, snapshot, Dialect::mysql, dropping_extras());
    CHECK_EQ(diff.operations.size(), std::size_t{1});
    CHECK_EQ(diff.operations[0].table, std::string("node"));
}

/// Two extra tables that reference each other, so neither can go first.
SchemaSnapshot a_reference_cycle(Dialect dialect) {
    SchemaSnapshot snapshot;
    snapshot.dialect = dialect;

    for (const std::string& name : {std::string("x"), std::string("y")}) {
        SnapshotTable t;
        t.name = name;
        t.columns.push_back(snap_key());
        t.columns.push_back(snap_column("other_id", ColumnType::int64));
        SnapshotForeignKey fk;
        fk.name               = "FK_" + name;
        fk.columns            = {"other_id"};
        fk.referenced_table   = name == "x" ? "y" : "x";
        fk.referenced_columns = {"id"};
        t.foreign_keys.push_back(fk);
        snapshot.tables.push_back(std::move(t));
    }
    return snapshot;
}

TEST(diff_order, a_cycle_between_extra_tables_is_broken_before_it_is_dropped) {
    // No order of two DROP TABLEs gets past a cycle: MySQL refuses the first
    // with 3730, and MariaDB and SQLite refuse it as soon as a row on the
    // other side references it. Emitting the drops as they stood and letting
    // the server object was a wedge, not an answer -- the same refusal on
    // every run, for tables the caller had asked to be rid of.
    //
    // The snapshot holds every constraint of both tables, so the MySQL family
    // takes the keys between them off first, and then the order stops
    // mattering.
    for (const Dialect dialect : {Dialect::mysql, Dialect::mariadb}) {
        const auto diff =
            diff_schema(Model{}, a_reference_cycle(dialect), dialect, dropping_extras());

        CHECK_EQ(diff.operations.size(), std::size_t{4});

        int last_key   = -1;
        int first_drop = static_cast<int>(diff.operations.size());
        int keys       = 0;
        for (std::size_t i = 0; i < diff.operations.size(); ++i) {
            const auto& op = diff.operations[i];
            if (op.kind == OperationKind::drop_foreign_key) {
                ++keys;
                last_key = static_cast<int>(i);
                CHECK(op.severity == Severity::destructive);
            } else if (op.kind == OperationKind::drop_table) {
                first_drop = std::min(first_drop, static_cast<int>(i));
                CHECK(!op.suspends_foreign_keys);
            }
        }
        CHECK_EQ(keys, 2);
        CHECK(position_of_table(diff, "x") >= 0);
        CHECK(position_of_table(diff, "y") >= 0);
        CHECK(last_key < first_drop);
    }

    // SQLite cannot drop a constraint at all. It drops the tables with
    // enforcement off instead, which is what a rebuild already does, and the
    // operations say so because only the applier can act on it.
    const auto diff =
        diff_schema(Model{}, a_reference_cycle(Dialect::sqlite), Dialect::sqlite,
                    dropping_extras());
    CHECK_EQ(diff.operations.size(), std::size_t{2});
    for (const auto& op : diff.operations) {
        CHECK(op.kind == OperationKind::drop_table);
        CHECK(op.suspends_foreign_keys);
    }
}

TEST(diff_order, extra_tables_outside_a_cycle_do_not_suspend_anything) {
    // The half that keeps the fix narrow: an ordinary chain orders itself,
    // so it neither loses its constraints nor asks for enforcement off.
    for (const Dialect dialect : {Dialect::sqlite, Dialect::mysql}) {
        SchemaSnapshot snapshot;
        snapshot.dialect = dialect;

        SnapshotTable parent;
        parent.name = "parent";
        parent.columns.push_back(snap_key());
        snapshot.tables.push_back(parent);

        SnapshotTable child;
        child.name = "child";
        child.columns.push_back(snap_key());
        child.columns.push_back(snap_column("parent_id", ColumnType::int64));
        SnapshotForeignKey fk;
        fk.name               = "FK_child";
        fk.columns            = {"parent_id"};
        fk.referenced_table   = "parent";
        fk.referenced_columns = {"id"};
        child.foreign_keys.push_back(fk);
        snapshot.tables.push_back(child);

        const auto diff = diff_schema(Model{}, snapshot, dialect, dropping_extras());
        CHECK_EQ(diff.operations.size(), std::size_t{2});
        for (const auto& op : diff.operations) {
            CHECK(op.kind == OperationKind::drop_table);
            CHECK(!op.suspends_foreign_keys);
        }
    }
}

TEST(diff_order, a_table_that_is_staying_does_not_hold_up_a_drop) {
    // `doc` is in the model and references the extra table, so the extra one
    // genuinely cannot go -- but that is the engine's refusal to make, with a
    // message naming the constraint. Ordering must not try to fix it by
    // withholding the operation, or verify_schema() stops reporting the
    // drift.
    SchemaSnapshot snapshot;
    snapshot.dialect = Dialect::mysql;

    SnapshotTable doc = doc_with_tag();
    doc.columns.pop_back();
    SnapshotForeignKey fk;
    fk.name               = "FK_doc_legacy";
    fk.columns            = {"id"};
    fk.referenced_table   = "legacy";
    fk.referenced_columns = {"id"};
    doc.foreign_keys.push_back(fk);
    snapshot.tables.push_back(std::move(doc));

    SnapshotTable legacy;
    legacy.name = "legacy";
    legacy.columns.push_back(snap_key());
    snapshot.tables.push_back(std::move(legacy));

    const auto diff =
        diff_schema(one_column_model(), snapshot, Dialect::mysql, dropping_extras());
    CHECK(position_of_table(diff, "legacy") >= 0);
}

/// A table holding a trigger that belongs, by name, to another table.
SnapshotTable table_holding(std::string name, std::string trigger) {
    SnapshotTable t;
    t.name = std::move(name);
    t.columns.push_back(snap_key());
    t.columns.push_back(snap_column("touched", ColumnType::timestamp));

    SnapshotTrigger held;
    held.name = std::move(trigger);
    held.sql  = "CREATE TRIGGER \"" + held.name + "\" AFTER UPDATE ON \"" + t.name +
               "\" FOR EACH ROW BEGIN SELECT 1; END";
    t.triggers.push_back(std::move(held));
    return t;
}

TEST(diff_order, a_trigger_name_another_table_is_holding_is_taken_back_first) {
    // SQLite scopes a trigger name to the database, and the name is derived
    // from the table and column alone. Rename a table out of band and its
    // trigger goes with it under the old name; the model still declares the
    // old table, so the diff proposes creating it -- and CREATE TRIGGER
    // fails on a name that is taken, which rolls back the whole transaction,
    // CREATE TABLE included. Every run after that fails the same way.
    SchemaSnapshot snapshot;
    snapshot.dialect = Dialect::sqlite;
    snapshot.tables.push_back(table_holding("stamped_old", "trg_stamped_touched_on_update"));

    const auto diff = diff_schema(stamped_model(), snapshot, Dialect::sqlite, DiffOptions{});

    const int drop   = position_of(diff, OperationKind::drop_trigger);
    const int create = position_of(diff, OperationKind::create_table);
    CHECK(drop >= 0);
    CHECK(create >= 0);
    // Before the CREATE TABLE, because the trigger travels with it.
    CHECK(drop < create);

    const auto& op = diff.operations[static_cast<std::size_t>(drop)];
    CHECK_EQ(op.object, std::string("trg_stamped_touched_on_update"));
    CHECK(op.severity == Severity::destructive);
    // The one fact the old failure never said: which table is holding it.
    CHECK_EQ(op.table, std::string("stamped_old"));
    CHECK(op.description.find("stamped_old") != std::string::npos);
}

TEST(diff_order, a_rebuild_does_not_hand_a_reclaimed_trigger_name_straight_back) {
    // The holder is rebuilt in the same run. A rebuild drops the table and
    // puts its unmodelled triggers back afterwards -- so replaying this one
    // would recreate the name the diff has just taken away, and the
    // CREATE TRIGGER that wanted it would fail exactly as before.
    //
    // The nullability change is what forces the rebuild: SQLite can add and
    // drop a column in place, so a column difference alone would produce
    // ordinary operations and never reach the replay.
    SchemaSnapshot snapshot;
    snapshot.dialect = Dialect::sqlite;

    SnapshotTable holder = table_holding("doc", "trg_stamped_touched_on_update");
    holder.columns.push_back(snap_column("title", ColumnType::text, true));
    snapshot.tables.push_back(std::move(holder));

    Model m;
    m.add<Doc>().add<Stamped>();

    const auto diff = diff_schema(m, snapshot, Dialect::sqlite,
                                  DiffOptions{.allow_destructive = true});

    CHECK(position_of(diff, OperationKind::drop_trigger) >= 0);
    // Without a rebuild this test proves nothing, so say so here rather than
    // let it pass silently if the differ ever stops needing one.
    CHECK(position_of(diff, OperationKind::rebuild_table) >= 0);

    for (const auto& op : diff.operations) {
        if (op.kind != OperationKind::rebuild_table) {
            continue;
        }
        for (const auto& statement : op.statements) {
            CHECK(statement.find("trg_stamped_touched_on_update") == std::string::npos);
        }
    }
}

TEST(diff_order, a_table_holding_its_own_trigger_is_left_alone) {
    // The half that matters more: nothing is reclaimed when the name is
    // where it belongs. A guard that dropped and recreated the trigger on
    // every run would be drift of its own.
    SchemaSnapshot snapshot;
    snapshot.dialect = Dialect::sqlite;

    SnapshotTable live;
    live.name = "stamped";
    live.columns.push_back(snap_key());
    auto touched = snap_column("touched", ColumnType::timestamp, false);
    touched.on_update_now = true;
    live.columns.push_back(touched);

    SnapshotTrigger own;
    own.name     = "trg_stamped_touched_on_update";
    own.sql      = "CREATE TRIGGER \"trg_stamped_touched_on_update\" AFTER UPDATE ON "
              "\"stamped\" FOR EACH ROW BEGIN SELECT 1; END";
    own.modelled = true;
    live.triggers.push_back(std::move(own));
    snapshot.tables.push_back(std::move(live));

    DiffOptions options;
    options.ignore_fingerprint = true;
    const auto diff = diff_schema(stamped_model(), snapshot, Dialect::sqlite, options);

    CHECK(diff.empty());
}

} // namespace

// ---------------------------------------------------------------------------
// Recreates, and the teardown hidden inside them
// ---------------------------------------------------------------------------

namespace {

/// `pair` after its index has been narrowed to one column under the same name.
struct Narrowed {
    std::int64_t id{};
    std::string  a;
};

/// `owner`, which `owned` references.
struct Owner {
    std::int64_t id{};
    std::string  name;
};

/// `owned` after its key has moved from `p1` to `p2`, keeping its name.
struct Owned {
    std::int64_t                id{};
    std::optional<std::int64_t> p2;
};

/// `fkp` and `fkc`: a child whose key column is not indexed in the model.
struct FkParent {
    std::int64_t id{};
};

struct FkChild {
    std::int64_t id{};
    std::int64_t p1{};
};

/// The same child, still declaring a wider index that leads with the key.
struct FkChildWide {
    std::int64_t id{};
    std::int64_t p1{};
};

/// `cp` after its `code` column has gone.
struct CodeParent {
    std::int64_t id{};
};

/// `OrderHead` and `OrderLine`, named the way a folding server will not store them.
struct MixedHead {
    std::int64_t id{};
    std::string  v;
};

struct MixedLine {
    std::int64_t id{};
    std::int64_t head_id{};
};

/// `renamed`, with its column spelled `Name` where the database says `name`.
struct CaseRenamed {
    std::int64_t id{};
    std::string  name;
};

} // namespace

template <>
struct schemata::Entity<Narrowed> {
    static void describe(EntityBuilder<Narrowed>& e) {
        e.table("pair");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, a).max_length(40);
        e.index({"a"}, false, "IX_pair");
    }
};

template <>
struct schemata::Entity<Owner> {
    static void describe(EntityBuilder<Owner>& e) {
        e.table("owner");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, name).max_length(20);
    }
};

template <>
struct schemata::Entity<Owned> {
    static void describe(EntityBuilder<Owned>& e) {
        e.table("owned");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, p2);
        e.belongs_to<Owner>(&Owned::p2).constraint_name("FK_owned_owner");
    }
};

template <>
struct schemata::Entity<FkParent> {
    static void describe(EntityBuilder<FkParent>& e) {
        e.table("fkp");
        SCH_KEY(e, id).identity();
    }
};

template <>
struct schemata::Entity<FkChild> {
    static void describe(EntityBuilder<FkChild>& e) {
        e.table("fkc");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, p1);
        e.belongs_to<FkParent>(&FkChild::p1);
    }
};

template <>
struct schemata::Entity<FkChildWide> {
    static void describe(EntityBuilder<FkChildWide>& e) {
        e.table("fkc");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, p1);
        e.index({"p1", "id"}, false, "IX_fkc_wide");
        e.belongs_to<FkParent>(&FkChildWide::p1);
    }
};

template <>
struct schemata::Entity<CodeParent> {
    static void describe(EntityBuilder<CodeParent>& e) {
        e.table("cp");
        SCH_KEY(e, id).identity();
    }
};

template <>
struct schemata::Entity<MixedHead> {
    static void describe(EntityBuilder<MixedHead>& e) {
        e.table("OrderHead");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, v).max_length(10);
    }
};

template <>
struct schemata::Entity<MixedLine> {
    static void describe(EntityBuilder<MixedLine>& e) {
        e.table("OrderLine");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, head_id);
        e.belongs_to<MixedHead>(&MixedLine::head_id);
    }
};

template <>
struct schemata::Entity<CaseRenamed> {
    static void describe(EntityBuilder<CaseRenamed>& e) {
        e.table("renamed");
        SCH_KEY(e, id).identity();
        e.prop("Name", &CaseRenamed::name).max_length(40).indexed();
    }
};

namespace {

/// A bounded, required text column, as the reader reports one.
SnapshotColumn snap_text(std::string name, int length) {
    SnapshotColumn c = snap_column(std::move(name), ColumnType::text, false);
    c.max_length     = length;
    return c;
}

[[nodiscard]] int position_of(const SchemaDiff& diff, OperationKind kind,
                              std::string_view object) {
    for (std::size_t i = 0; i < diff.operations.size(); ++i) {
        if (diff.operations[i].kind == kind && diff.operations[i].object == object) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

TEST(diff_order, an_index_recreated_under_its_own_name_comes_off_before_its_column) {
    // The natural edit when a column leaves a composite index: drop the
    // column, keep the index name, narrow its column list. The recreate used
    // to travel as one build-up operation carrying its own DROP INDEX, so the
    // drop ran after the column's -- and SQLite refuses to drop a column an
    // index still names, on every run, for ever.
    for (const Dialect dialect : {Dialect::sqlite, Dialect::mysql, Dialect::mariadb}) {
        SnapshotTable live;
        live.name = "pair";
        live.columns.push_back(snap_key());
        live.columns.push_back(snap_text("a", 40));
        live.columns.push_back(snap_text("b", 40));
        SnapshotIndex ix;
        ix.name    = "IX_pair";
        ix.columns = {"a", "b"};
        live.indexes.push_back(ix);

        Model m;
        m.add<Narrowed>();
        const auto diff = diff_schema(m, snapshot_of(live, dialect), dialect, DiffOptions{});

        const int dropped = position_of(diff, OperationKind::drop_index, "IX_pair");
        const int column  = position_of(diff, OperationKind::drop_column, "b");
        const int created = position_of(diff, OperationKind::create_index, "IX_pair");
        CHECK(dropped >= 0);
        CHECK(column >= 0);
        CHECK(created >= 0);
        CHECK(dropped < column);
        CHECK(column < created);

        // Nothing in the build-up half tears anything down any more.
        for (const auto& op : diff.operations) {
            if (op.kind != OperationKind::create_index) {
                continue;
            }
            for (const auto& statement : op.statements) {
                CHECK(statement.find("DROP") == std::string::npos);
            }
        }

        // The split is not a new refusal: a non-unique index recreated
        // without the opt-in still is, and both halves still say what they
        // are part of.
        if (dropped >= 0 && created >= 0) {
            const auto& drop   = diff.operations[static_cast<std::size_t>(dropped)];
            const auto& create = diff.operations[static_cast<std::size_t>(created)];
            CHECK(drop.severity == Severity::additive);
            CHECK(create.severity == Severity::additive);
            CHECK(drop.description.find("recreate index 'IX_pair'") != std::string::npos);
            CHECK(create.description.find("recreate index 'IX_pair'") != std::string::npos);
        }
    }
}

TEST(diff_order, a_foreign_key_recreated_under_its_own_name_comes_off_before_its_column) {
    // The same shape one layer out. A key that keeps its constraint_name()
    // while moving to a new column is matched by name on the MySQL family,
    // so the old definition never got a teardown operation of its own: its
    // DROP FOREIGN KEY rode inside the add, after the old column's drop, and
    // InnoDB refused that drop on every run ("needed in a foreign key
    // constraint").
    for (const Dialect dialect : {Dialect::mysql, Dialect::mariadb}) {
        SchemaSnapshot snapshot;
        snapshot.dialect = dialect;

        SnapshotTable owner;
        owner.name = "owner";
        owner.columns.push_back(snap_key());
        owner.columns.push_back(snap_text("name", 20));
        snapshot.tables.push_back(owner);

        SnapshotTable owned;
        owned.name = "owned";
        owned.columns.push_back(snap_key());
        owned.columns.push_back(snap_column("p1", ColumnType::int64, false));
        SnapshotForeignKey fk;
        fk.name               = "FK_owned_owner";
        fk.columns            = {"p1"};
        fk.referenced_table   = "owner";
        fk.referenced_columns = {"id"};
        owned.foreign_keys.push_back(fk);
        snapshot.tables.push_back(owned);

        Model m;
        m.add<Owner>().add<Owned>();
        const auto diff = diff_schema(m, snapshot, dialect, DiffOptions{});

        const int dropped = position_of(diff, OperationKind::drop_foreign_key, "FK_owned_owner");
        const int column  = position_of(diff, OperationKind::drop_column, "p1");
        const int added   = position_of(diff, OperationKind::add_foreign_key, "FK_owned_owner");
        CHECK(dropped >= 0);
        CHECK(column >= 0);
        CHECK(added >= 0);
        CHECK(dropped < column);
        CHECK(column < added);

        for (const auto& op : diff.operations) {
            if (op.kind != OperationKind::add_foreign_key) {
                continue;
            }
            for (const auto& statement : op.statements) {
                CHECK(statement.find("DROP") == std::string::npos);
            }
        }

        if (dropped >= 0) {
            const auto& drop = diff.operations[static_cast<std::size_t>(dropped)];
            CHECK(drop.severity == Severity::destructive);
            CHECK(drop.description.find("recreate foreign key 'FK_owned_owner'") !=
                  std::string::npos);
        }
    }
}

/// `fkc` as InnoDB leaves it when the model had `indexed()` on the key column:
/// the explicit index backs the constraint and InnoDB created none of its own.
SchemaSnapshot a_key_resting_on_an_explicit_index(Dialect dialect) {
    SchemaSnapshot snapshot;
    snapshot.dialect = dialect;

    SnapshotTable parent;
    parent.name = "fkp";
    parent.columns.push_back(snap_key());
    snapshot.tables.push_back(parent);

    SnapshotTable child;
    child.name = "fkc";
    child.columns.push_back(snap_key());
    child.columns.push_back(snap_column("p1", ColumnType::int64, false));
    SnapshotIndex ix;
    ix.name    = "IX_fkc_p1";
    ix.columns = {"p1"};
    child.indexes.push_back(ix);
    SnapshotForeignKey fk;
    fk.name               = "FK_fkc_fkp_p1";
    fk.columns            = {"p1"};
    fk.referenced_table   = "fkp";
    fk.referenced_columns = {"id"};
    child.foreign_keys.push_back(fk);
    snapshot.tables.push_back(child);
    return snapshot;
}

TEST(diff_order, an_index_a_foreign_key_rests_on_is_replaced_in_the_same_statement) {
    // InnoDB uses an index the user declared to back a foreign key over the
    // same columns, and creates none of its own. Take indexed() away and no
    // ordering of DROP INDEX passes: the server refuses it (1553) while the
    // key stands, and the key is staying. One ALTER that drops the index and
    // adds one named after the constraint never leaves the key uncovered --
    // and the reader already recognises that name as the constraint's own.
    for (const Dialect dialect : {Dialect::mysql, Dialect::mariadb}) {
        Model m;
        m.add<FkParent>().add<FkChild>();
        const auto diff =
            diff_schema(m, a_key_resting_on_an_explicit_index(dialect), dialect, DiffOptions{});

        CHECK_EQ(diff.operations.size(), std::size_t{1});
        if (diff.operations.size() != 1) {
            continue;
        }
        const auto& op = diff.operations.front();
        CHECK(op.kind == OperationKind::drop_index);
        CHECK_EQ(op.statements.size(), std::size_t{1});
        CHECK_EQ(op.statements.front(),
                 std::string("ALTER TABLE `fkc` DROP INDEX `IX_fkc_p1`, "
                             "ADD INDEX `FK_fkc_fkp_p1` (`p1`)"));
        CHECK(op.description.find("FK_fkc_fkp_p1") != std::string::npos);
    }

    // SQLite keeps no index for a foreign key and needs none: a plain drop.
    Model m;
    m.add<FkParent>().add<FkChild>();
    const auto diff = diff_schema(m, a_key_resting_on_an_explicit_index(Dialect::sqlite),
                                  Dialect::sqlite, DiffOptions{});
    CHECK_EQ(diff.operations.size(), std::size_t{1});
    if (!diff.operations.empty()) {
        CHECK_EQ(diff.operations.front().statements.front(),
                 std::string("DROP INDEX \"IX_fkc_p1\""));
    }
}

TEST(diff_order, an_index_is_dropped_plainly_when_another_still_covers_the_key) {
    // The replacement is for the one index a key rests on, not every index
    // that happens to lead with its columns. An index the model keeps is
    // still there to back the key, so the drop is an ordinary drop.
    Model kept;
    kept.add<FkParent>().add<FkChildWide>();

    auto snapshot = a_key_resting_on_an_explicit_index(Dialect::mysql);
    SnapshotIndex wide;
    wide.name    = "IX_fkc_wide";
    wide.columns = {"p1", "id"};
    snapshot.tables[1].indexes.push_back(wide);

    const auto diff = diff_schema(kept, snapshot, Dialect::mysql, DiffOptions{});
    CHECK_EQ(diff.operations.size(), std::size_t{1});
    if (!diff.operations.empty()) {
        CHECK_EQ(diff.operations.front().statements.front(),
                 std::string("DROP INDEX `IX_fkc_p1` ON `fkc`"));
    }

    // Two unmodelled indexes that both cover the key: the first is replaced,
    // and the second then has the replacement to lean on. Replacing both
    // would add the constraint's name twice.
    Model bare;
    bare.add<FkParent>().add<FkChild>();
    auto doubled = a_key_resting_on_an_explicit_index(Dialect::mysql);
    SnapshotIndex second;
    second.name    = "IX_fkc_p1_again";
    second.columns = {"p1"};
    doubled.tables[1].indexes.push_back(second);

    const auto both = diff_schema(bare, doubled, Dialect::mysql, DiffOptions{});
    CHECK_EQ(both.operations.size(), std::size_t{2});
    int replaced = 0;
    for (const auto& op : both.operations) {
        for (const auto& statement : op.statements) {
            if (statement.find("ADD INDEX") != std::string::npos) {
                ++replaced;
            }
        }
    }
    CHECK_EQ(replaced, 1);
}

TEST(diff_order, an_extra_table_goes_before_the_teardown_it_holds_up) {
    // A leftover table references a column the model drops, and the run is
    // asked to drop leftovers. Every drop_table used to be appended after all
    // the kept tables' work, so InnoDB refused the kept table's DROP INDEX
    // (1553) because the one thing in its way was the table scheduled last.
    //
    // Dropping a child is always safe, so the leftovers go after the kept
    // tables' own teardown and before their column work.
    for (const Dialect dialect : {Dialect::sqlite, Dialect::mysql, Dialect::mariadb}) {
        SchemaSnapshot snapshot;
        snapshot.dialect = dialect;

        SnapshotTable cp;
        cp.name = "cp";
        cp.columns.push_back(snap_key());
        cp.columns.push_back(snap_text("code", 20));
        SnapshotIndex ux;
        ux.name    = "UX_cp_code";
        ux.columns = {"code"};
        ux.unique  = true;
        cp.indexes.push_back(ux);
        snapshot.tables.push_back(cp);

        SnapshotTable legacy;
        legacy.name = "legacy_child";
        legacy.columns.push_back(snap_key());
        legacy.columns.push_back(snap_column("code", ColumnType::text));
        SnapshotForeignKey fk;
        fk.name               = "fk_legacy_code";
        fk.columns            = {"code"};
        fk.referenced_table   = "cp";
        fk.referenced_columns = {"code"};
        legacy.foreign_keys.push_back(fk);
        snapshot.tables.push_back(legacy);

        Model m;
        m.add<CodeParent>();
        const auto diff = diff_schema(m, snapshot, dialect, dropping_extras());

        const int table  = position_of_table(diff, "legacy_child");
        const int index  = position_of(diff, OperationKind::drop_index, "UX_cp_code");
        const int column = position_of(diff, OperationKind::drop_column, "code");
        CHECK(table >= 0);
        CHECK(index >= 0);
        CHECK(column >= 0);
        CHECK(table < index);
        CHECK(table < column);
    }
}

TEST(diff_order, a_kept_tables_own_key_onto_an_extra_table_still_comes_off_first) {
    // The ordering the previous test depends on, from the other side: a kept
    // table's key onto a leftover is teardown of the kept table, so it runs
    // before the leftover is dropped rather than being overtaken by it.
    SchemaSnapshot snapshot;
    snapshot.dialect = Dialect::mysql;

    SnapshotTable doc = doc_with_tag();
    doc.columns.pop_back();
    SnapshotForeignKey fk;
    fk.name               = "FK_doc_legacy";
    fk.columns            = {"id"};
    fk.referenced_table   = "legacy";
    fk.referenced_columns = {"id"};
    doc.foreign_keys.push_back(fk);
    snapshot.tables.push_back(std::move(doc));

    SnapshotTable legacy;
    legacy.name = "legacy";
    legacy.columns.push_back(snap_key());
    snapshot.tables.push_back(std::move(legacy));

    const auto diff =
        diff_schema(one_column_model(), snapshot, Dialect::mysql, dropping_extras());
    const int key   = position_of(diff, OperationKind::drop_foreign_key);
    const int table = position_of_table(diff, "legacy");
    CHECK(key >= 0);
    CHECK(table >= 0);
    CHECK(key < table);
}

TEST(diff_order, a_foreign_key_to_a_table_the_server_stored_folded_does_not_drift) {
    // A folding server reports REFERENCED_TABLE_NAME lower-cased, and the key
    // was compared to the model's `OrderHead` byte for byte -- a destructive
    // recreate on every run, on a database the call had just built. The
    // table itself was already matched through the fold; its reference was
    // not.
    for (const Dialect dialect : {Dialect::sqlite, Dialect::mysql, Dialect::mariadb}) {
        SchemaSnapshot snapshot;
        snapshot.dialect           = dialect;
        snapshot.folds_table_names = true;

        SnapshotTable head;
        head.name = "orderhead";
        head.columns.push_back(snap_key());
        head.columns.push_back(snap_text("v", 10));
        snapshot.tables.push_back(head);

        SnapshotTable line;
        line.name = "orderline";
        line.columns.push_back(snap_key());
        line.columns.push_back(snap_column("head_id", ColumnType::int64, false));
        SnapshotForeignKey fk;
        fk.name               = "FK_OrderLine_OrderHead_head_id";
        fk.columns            = {"head_id"};
        fk.referenced_table   = "orderhead";
        fk.referenced_columns = {"id"};
        line.foreign_keys.push_back(fk);
        snapshot.tables.push_back(line);

        Model m;
        m.add<MixedHead>().add<MixedLine>();

        DiffOptions options;
        options.drop_extra_tables = true;
        const auto diff = diff_schema(m, snapshot, dialect, options);
        CHECK(diff.empty());
        for (const auto& op : diff.operations) {
            CHECK_EQ(op.description, std::string("<no drift expected>"));
        }
    }
}

TEST(diff_order, a_column_renamed_by_case_only_is_no_difference) {
    // Column and index names are case-insensitive on every engine here, and
    // validate() says so -- but the differ matched them byte for byte, so
    // `name` becoming `Name` was an ADD COLUMN the engine refused as a
    // duplicate, on every run. And a "drop column" that loses nothing.
    for (const Dialect dialect : {Dialect::sqlite, Dialect::mysql, Dialect::mariadb}) {
        SnapshotTable live;
        live.name = "renamed";
        live.columns.push_back(snap_key());
        live.columns.push_back(snap_text("name", 40));
        SnapshotIndex ix;
        ix.name    = "IX_renamed_name";
        ix.columns = {"name"};
        live.indexes.push_back(ix);

        Model m;
        m.add<CaseRenamed>();
        const auto diff = diff_schema(m, snapshot_of(live, dialect), dialect, DiffOptions{});
        CHECK(diff.empty());
        for (const auto& op : diff.operations) {
            CHECK_EQ(op.description, std::string("<no drift expected>"));
        }
    }
}

} // namespace

// ---------------------------------------------------------------------------
// Keys, and what the columns under them carry
// ---------------------------------------------------------------------------

namespace {

/// `pk_row` keyed on `code`, where the database may key it on `id`.
struct KeyedByCode {
    std::int64_t id{};
    std::string  code;
    std::string  name;
};

/// `rt_parent` and `rt_child`, with both key columns widened to BIGINT.
struct WideParent {
    std::int64_t id{};
    std::string  name;
};

struct WideChild {
    std::int64_t id{};
    std::int64_t parent_id{};
};

/// `tl_parent` and `tl_child`, with the text key lengthened to 40.
struct LongParent {
    std::string code;
};

struct LongChild {
    std::int64_t id{};
    std::string  code;
};

/// `ou_row`, whose timestamp updates itself, and the same table where it does not.
struct TouchedRow {
    std::int64_t        id{};
    schemata::timestamp touched;
};

struct UntouchedRow {
    std::int64_t        id{};
    schemata::timestamp touched;
};

/// A column the model has relaxed and shortened at once.
struct RelaxedRow {
    std::int64_t               id{};
    std::optional<std::string> display_id;
};

/// `ct_parent` and `ct_child`, renamed by case only.
struct CaseParent {
    std::int64_t id{};
};

struct CaseChild {
    std::int64_t id{};
    std::int64_t pid{};
};

/// `fresh`, a new table with a unique column and an indexed one.
struct FreshIndexed {
    std::int64_t id{};
    std::string  code;
    std::string  name;
};

} // namespace

template <>
struct schemata::Entity<KeyedByCode> {
    static void describe(EntityBuilder<KeyedByCode>& e) {
        e.table("pk_row");
        SCH_PROP(e, id);
        SCH_KEY(e, code).max_length(20);
        SCH_PROP(e, name).max_length(20);
    }
};

template <>
struct schemata::Entity<WideParent> {
    static void describe(EntityBuilder<WideParent>& e) {
        e.table("rt_parent");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, name).max_length(20);
    }
};

template <>
struct schemata::Entity<WideChild> {
    static void describe(EntityBuilder<WideChild>& e) {
        e.table("rt_child");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, parent_id);
        e.belongs_to<WideParent>(&WideChild::parent_id);
    }
};

template <>
struct schemata::Entity<LongParent> {
    static void describe(EntityBuilder<LongParent>& e) {
        e.table("tl_parent");
        SCH_KEY(e, code).max_length(40);
    }
};

template <>
struct schemata::Entity<LongChild> {
    static void describe(EntityBuilder<LongChild>& e) {
        e.table("tl_child");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, code).max_length(40);
        e.belongs_to<LongParent>(&LongChild::code);
    }
};

template <>
struct schemata::Entity<TouchedRow> {
    static void describe(EntityBuilder<TouchedRow>& e) {
        e.table("ou_row");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, touched).on_update_now();
    }
};

template <>
struct schemata::Entity<RelaxedRow> {
    static void describe(EntityBuilder<RelaxedRow>& e) {
        e.table("sw_row");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, display_id).max_length(32);
    }
};

template <>
struct schemata::Entity<UntouchedRow> {
    static void describe(EntityBuilder<UntouchedRow>& e) {
        e.table("ou_row");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, touched);
    }
};

template <>
struct schemata::Entity<CaseParent> {
    static void describe(EntityBuilder<CaseParent>& e) {
        e.table("CT_Parent");
        SCH_KEY(e, id).identity();
    }
};

template <>
struct schemata::Entity<CaseChild> {
    static void describe(EntityBuilder<CaseChild>& e) {
        e.table("CT_Child");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, pid);
        e.belongs_to<CaseParent>(&CaseChild::pid);
    }
};

template <>
struct schemata::Entity<FreshIndexed> {
    static void describe(EntityBuilder<FreshIndexed>& e) {
        e.table("fresh");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, code).max_length(20).unique();
        SCH_PROP(e, name).max_length(20).indexed();
    }
};

namespace {

/// A key column the way the reader reports an `INT` one.
SnapshotColumn snap_int32_key() {
    SnapshotColumn c = snap_column("id", ColumnType::int32, false);
    c.primary_key    = true;
    c.identity       = true;
    return c;
}

/// The one operation whose description mentions `fragment`, or null.
[[nodiscard]] const SchemaOperation* described(const SchemaDiff& diff, std::string_view fragment) {
    for (const auto& op : diff.operations) {
        if (op.description.find(fragment) != std::string::npos) {
            return &op;
        }
    }
    return nullptr;
}

/// Where the first and last `alter_column` sit, or -1 for both.
[[nodiscard]] std::pair<int, int> alter_span(const SchemaDiff& diff) {
    int first = -1;
    int last  = -1;
    for (std::size_t i = 0; i < diff.operations.size(); ++i) {
        if (diff.operations[i].kind == OperationKind::alter_column) {
            first = first < 0 ? static_cast<int>(i) : first;
            last  = static_cast<int>(i);
        }
    }
    return {first, last};
}

[[nodiscard]] std::size_t count_of(const SchemaDiff& diff, OperationKind kind) {
    return static_cast<std::size_t>(
        std::count_if(diff.operations.begin(), diff.operations.end(),
                      [&](const SchemaOperation& op) { return op.kind == kind; }));
}

TEST(diff_order, a_primary_key_moved_to_another_column_is_a_destructive_change) {
    // Which columns make the key was never compared. A model keyed on `code`
    // over a table keyed on `id` read clean on every engine, the database went
    // on accepting two rows the model calls one, and removing one entity
    // deleted both.
    for (const Dialect dialect : {Dialect::sqlite, Dialect::mysql, Dialect::mariadb}) {
        SnapshotTable live;
        live.name         = "pk_row";
        SnapshotColumn id = snap_column("id", ColumnType::int64, false);
        id.primary_key    = true;
        live.columns.push_back(id);
        live.columns.push_back(snap_text("code", 20));
        live.columns.push_back(snap_text("name", 20));

        Model m;
        m.add<KeyedByCode>();
        const auto diff = diff_schema(m, snapshot_of(live, dialect), dialect, DiffOptions{});

        const SchemaOperation* moved = described(diff, "primary key");
        CHECK(moved != nullptr);
        if (moved == nullptr) {
            continue;
        }
        CHECK(moved->severity == Severity::destructive);
        CHECK(moved->description.find("(id)") != std::string::npos);
        CHECK(moved->description.find("(code)") != std::string::npos);

        if (dialect == Dialect::sqlite) {
            CHECK_EQ(to_string(moved->kind), std::string_view("rebuild_table"));
            continue;
        }
        CHECK_EQ(to_string(moved->kind), std::string_view("alter_primary_key"));
        CHECK_EQ(moved->statements.size(), std::size_t{1});
        if (!moved->statements.empty()) {
            CHECK_EQ(moved->statements.front(),
                     std::string("ALTER TABLE `pk_row` DROP PRIMARY KEY, ADD PRIMARY KEY (`code`)"));
        }

        // A key moved onto a column this run adds waits for the column.
        SnapshotTable without_code;
        without_code.name = "pk_row";
        without_code.columns.push_back(id);
        without_code.columns.push_back(snap_text("name", 20));
        const auto onto_new =
            diff_schema(m, snapshot_of(without_code, dialect), dialect, DiffOptions{});
        const int added = position_of(onto_new, OperationKind::add_column, "code");
        const auto* key = described(onto_new, "primary key");
        CHECK(added >= 0);
        CHECK(key != nullptr);
        if (key != nullptr) {
            CHECK(added < static_cast<int>(key - onto_new.operations.data()));
        }
    }
}

TEST(diff_order, the_same_key_spelled_in_another_case_is_no_change) {
    for (const Dialect dialect : {Dialect::sqlite, Dialect::mysql, Dialect::mariadb}) {
        SnapshotTable live;
        live.name         = "pk_row";
        live.columns.push_back(snap_column("id", ColumnType::int64, false));
        SnapshotColumn code = snap_text("CODE", 20);
        code.primary_key    = true;
        live.columns.push_back(code);
        live.columns.push_back(snap_text("name", 20));

        Model m;
        m.add<KeyedByCode>();
        const auto diff = diff_schema(m, snapshot_of(live, dialect), dialect, DiffOptions{});
        CHECK(diff.empty());
        for (const auto& op : diff.operations) {
            CHECK_EQ(op.description, std::string("<no drift expected>"));
        }
    }
}

/// `rt_parent` and `rt_child` as a first build of INT keys left them.
SchemaSnapshot int_keys_with_a_foreign_key(Dialect dialect) {
    SchemaSnapshot snapshot;
    snapshot.dialect = dialect;

    SnapshotTable parent;
    parent.name = "rt_parent";
    parent.columns.push_back(snap_int32_key());
    parent.columns.push_back(snap_text("name", 20));
    snapshot.tables.push_back(parent);

    SnapshotTable child;
    child.name = "rt_child";
    child.columns.push_back(snap_int32_key());
    child.columns.push_back(snap_column("parent_id", ColumnType::int32, false));
    SnapshotForeignKey fk;
    fk.name               = "FK_rt_child_rt_parent_parent_id";
    fk.columns            = {"parent_id"};
    fk.referenced_table   = "rt_parent";
    fk.referenced_columns = {"id"};
    child.foreign_keys.push_back(fk);
    SnapshotIndex backing;
    backing.name              = "FK_rt_child_rt_parent_parent_id";
    backing.columns           = {"parent_id"};
    backing.constraint_backed = true;
    child.indexes.push_back(backing);
    snapshot.tables.push_back(child);
    return snapshot;
}

/// The same with a VARCHAR(20) key, as `tl_parent` and `tl_child`.
SchemaSnapshot text_key_with_a_foreign_key(Dialect dialect) {
    SchemaSnapshot snapshot;
    snapshot.dialect = dialect;

    SnapshotTable parent;
    parent.name       = "tl_parent";
    SnapshotColumn code = snap_text("code", 20);
    code.primary_key  = true;
    parent.columns.push_back(code);
    snapshot.tables.push_back(parent);

    SnapshotTable child;
    child.name = "tl_child";
    child.columns.push_back(snap_key());
    child.columns.push_back(snap_text("code", 20));
    SnapshotForeignKey fk;
    fk.name               = "FK_tl_child_tl_parent_code";
    fk.columns            = {"code"};
    fk.referenced_table   = "tl_parent";
    fk.referenced_columns = {"code"};
    child.foreign_keys.push_back(fk);
    snapshot.tables.push_back(child);
    return snapshot;
}

/// The key comes off before any column under it changes and goes back after,
/// once, and costs no more than the change that needed it.
void check_lifted_around_the_column_work(const SchemaDiff& diff, std::string_view key) {
    const int  dropped = position_of(diff, OperationKind::drop_foreign_key, key);
    const int  added   = position_of(diff, OperationKind::add_foreign_key, key);
    const auto span    = alter_span(diff);
    CHECK(dropped >= 0);
    CHECK(added >= 0);
    CHECK(span.first >= 0);
    CHECK(dropped < span.first);
    CHECK(span.second < added);
    CHECK_EQ(count_of(diff, OperationKind::drop_foreign_key), std::size_t{1});
    CHECK_EQ(count_of(diff, OperationKind::add_foreign_key), std::size_t{1});
    CHECK(!diff.has_destructive());
    for (const auto& op : diff.operations) {
        if (op.kind == OperationKind::drop_foreign_key || op.kind == OperationKind::add_foreign_key) {
            CHECK(op.severity == Severity::widening);
        }
    }
}

TEST(diff_order, a_key_column_a_foreign_key_references_is_widened_with_the_key_lifted) {
    // MySQL refuses to MODIFY either side of a foreign key into a type the
    // other does not share (3780), and MariaDB refuses to change a column a
    // key uses at all (1833). Both columns were widened with the key standing,
    // so the first MODIFY failed on every run.
    for (const Dialect dialect : {Dialect::mysql, Dialect::mariadb}) {
        Model m;
        m.add<WideParent>().add<WideChild>();
        const auto diff = diff_schema(m, int_keys_with_a_foreign_key(dialect), dialect, DiffOptions{});
        check_lifted_around_the_column_work(diff, "FK_rt_child_rt_parent_parent_id");
    }
}

TEST(diff_order, a_text_key_a_foreign_key_references_is_lengthened_with_the_key_lifted) {
    // MySQL lengthens a VARCHAR under a foreign key in place; MariaDB refuses
    // (1833). Lifted on both, so one model means one plan.
    for (const Dialect dialect : {Dialect::mysql, Dialect::mariadb}) {
        Model m;
        m.add<LongParent>().add<LongChild>();
        const auto diff = diff_schema(m, text_key_with_a_foreign_key(dialect), dialect, DiffOptions{});
        check_lifted_around_the_column_work(diff, "FK_tl_child_tl_parent_code");
    }
}

TEST(diff_order, an_on_update_clause_alone_is_a_widening_change_that_says_so) {
    // Nothing else about the column changes, so no existing row can stop
    // being valid. It fell through every branch to destructive, and said
    // "timestamp -> timestamp".
    for (const Dialect dialect : {Dialect::mysql, Dialect::mariadb}) {
        for (const bool adding : {true, false}) {
            SnapshotTable live;
            live.name              = "ou_row";
            live.columns.push_back(snap_key());
            SnapshotColumn touched = snap_column("touched", ColumnType::timestamp, false);
            touched.on_update_now  = !adding;
            live.columns.push_back(touched);

            Model m;
            if (adding) {
                m.add<TouchedRow>();
            } else {
                m.add<UntouchedRow>();
            }
            const auto diff = diff_schema(m, snapshot_of(live, dialect), dialect, DiffOptions{});
            CHECK_EQ(diff.operations.size(), std::size_t{1});
            if (diff.operations.size() != 1) {
                continue;
            }
            const auto& op = diff.operations.front();
            CHECK(op.kind == OperationKind::alter_column);
            CHECK(op.severity == Severity::widening);
            CHECK(op.description.find(adding ? "on update clause added"
                                             : "on update clause removed") != std::string::npos);
            CHECK(op.description.find("timestamp -> timestamp") == std::string::npos);
        }
    }
}

TEST(diff_order, a_column_change_no_type_name_shows_is_said_in_words) {
    // "alter column 'status_effects.display_id': text -> text" was the whole
    // report of a column that had become nullable. The pilot asked what had
    // changed, and every word of the answer was already known here.
    for (const Dialect dialect : {Dialect::mysql, Dialect::mariadb}) {
        SnapshotTable live;
        live.name = "sw_row";
        live.columns.push_back(snap_key());
        SnapshotColumn display = snap_column("display_id", ColumnType::text, false);
        display.max_length     = 64;
        live.columns.push_back(display);

        Model m;
        m.add<RelaxedRow>();
        const auto diff = diff_schema(m, snapshot_of(live, dialect), dialect, DiffOptions{});
        CHECK_EQ(diff.operations.size(), std::size_t{1});
        if (diff.operations.size() != 1) {
            continue;
        }
        const auto& said = diff.operations.front().description;
        CHECK(said.find("NOT NULL -> nullable") != std::string::npos);
        CHECK(said.find("length 64 -> 32") != std::string::npos);
        CHECK(said.find("text -> text") == std::string::npos);
    }
}

TEST(diff_order, a_column_whose_type_changes_still_names_both_types) {
    // The other half: the type pair is dropped only where the type is the
    // same, and what else changed is said beside it.
    SnapshotTable live;
    live.name = "sw_row";
    live.columns.push_back(snap_key());
    live.columns.push_back(snap_column("display_id", ColumnType::int32, false));

    Model m;
    m.add<RelaxedRow>();
    const auto diff = diff_schema(m, snapshot_of(live, Dialect::mysql), Dialect::mysql,
                                  DiffOptions{});
    CHECK_EQ(diff.operations.size(), std::size_t{1});
    const auto& said = diff.operations.front().description;
    CHECK(said.find("int32 -> text") != std::string::npos);
    CHECK(said.find("(NOT NULL -> nullable)") != std::string::npos);
}

TEST(diff_order, a_foreign_key_named_after_a_table_renamed_by_case_is_the_same_key) {
    // The default name embeds the tables as declared, and a folding server
    // compares it the way it compares them. It was found and claimed byte for
    // byte, so renaming the tables by case alone dropped every such key and
    // added it back -- destructive, and refused on every default run.
    for (const Dialect dialect : {Dialect::mysql, Dialect::mariadb}) {
        SchemaSnapshot snapshot;
        snapshot.dialect           = dialect;
        snapshot.folds_table_names = true;

        SnapshotTable parent;
        parent.name = "ct_parent";
        parent.columns.push_back(snap_key());
        snapshot.tables.push_back(parent);

        SnapshotTable child;
        child.name = "ct_child";
        child.columns.push_back(snap_key());
        child.columns.push_back(snap_column("pid", ColumnType::int64, false));
        SnapshotForeignKey fk;
        fk.name               = "FK_ct_child_ct_parent_pid";
        fk.columns            = {"pid"};
        fk.referenced_table   = "ct_parent";
        fk.referenced_columns = {"id"};
        child.foreign_keys.push_back(fk);
        SnapshotIndex backing;
        backing.name              = "FK_ct_child_ct_parent_pid";
        backing.columns           = {"pid"};
        backing.constraint_backed = true;
        child.indexes.push_back(backing);
        snapshot.tables.push_back(child);

        Model m;
        m.add<CaseParent>().add<CaseChild>();
        const auto diff = diff_schema(m, snapshot, dialect, DiffOptions{});
        CHECK(diff.empty());
        for (const auto& op : diff.operations) {
            CHECK_EQ(op.description, std::string("<no drift expected>"));
        }
    }
}

TEST(diff_order, a_new_tables_indexes_arrive_in_its_create_statement_on_the_mysql_family) {
    // Every statement commits on its own there, and the indexes used to follow
    // CREATE TABLE as statements of their own. A first build cut off between
    // the two left a table without its unique index, and the next default run
    // refused to create it -- a unique index is destructive on an existing
    // table -- for ever.
    for (const Dialect dialect : {Dialect::mysql, Dialect::mariadb}) {
        SchemaSnapshot empty;
        empty.dialect = dialect;

        Model m;
        m.add<FreshIndexed>();
        const auto diff = diff_schema(m, empty, dialect, DiffOptions{});
        CHECK_EQ(diff.operations.size(), std::size_t{1});
        if (diff.operations.size() != 1) {
            continue;
        }
        const auto& op = diff.operations.front();
        CHECK(op.kind == OperationKind::create_table);
        CHECK_EQ(op.statements.size(), std::size_t{1});
        if (op.statements.empty()) {
            continue;
        }
        CHECK(op.statements.front().find("UNIQUE KEY `UX_fresh_code` (`code`)") != std::string::npos);
        CHECK(op.statements.front().find("KEY `IX_fresh_name` (`name`)") != std::string::npos);
    }

    // SQLite creates the table inside the run's transaction, so it keeps its
    // CREATE INDEX statements -- and has no inline form to give them anyway.
    SchemaSnapshot empty;
    empty.dialect = Dialect::sqlite;
    Model m;
    m.add<FreshIndexed>();
    const auto diff = diff_schema(m, empty, Dialect::sqlite, DiffOptions{});
    CHECK_EQ(diff.operations.size(), std::size_t{1});
    if (!diff.operations.empty()) {
        CHECK_EQ(diff.operations.front().statements.size(), std::size_t{3});
    }
}

TEST(diff_order, a_new_tables_key_onto_a_column_this_run_retypes_waits_for_the_column) {
    // A new table is created before any existing table's column work, so its
    // key named the column as it still was: MySQL refused the CREATE (3780) and
    // MariaDB refused it as errno 150. Nothing else in the run could land
    // either, because the column change that would have made the two fit came
    // after the statement that failed. Lifting the key cannot help here -- there
    // is no live key to lift -- so the table is created bare, as one in a
    // dependency cycle already is.
    for (const Dialect dialect : {Dialect::mysql, Dialect::mariadb}) {
        auto live = int_keys_with_a_foreign_key(dialect);
        live.tables.pop_back();  // rt_child arrives in this run

        Model m;
        m.add<WideParent>().add<WideChild>();
        const auto diff = diff_schema(m, live, dialect, DiffOptions{});

        const SchemaOperation* created = described(diff, "create table 'rt_child'");
        CHECK(created != nullptr);
        if (created != nullptr && !created->statements.empty()) {
            CHECK(created->statements.front().find("FOREIGN KEY") == std::string::npos);
        }

        const int altered = position_of(diff, OperationKind::alter_column, "id");
        const int added   = position_of(diff, OperationKind::add_foreign_key,
                                        "FK_rt_child_rt_parent_parent_id");
        CHECK(altered >= 0);
        CHECK(added > altered);

        // Nothing here can lose anything: the table is new and has no rows.
        CHECK(!diff.has_destructive());
    }
}

} // namespace

TEST(diff_order, a_not_null_column_without_default_needs_an_empty_table_on_sqlite) {
    // Destructive where the table has rows, on every engine; what it costs on
    // an empty one is said beside it, for ensure_schema() to apply it at.
    SnapshotTable live;
    live.name = "doc";
    live.columns.push_back(snap_key());

    Model m;
    m.add<Doc>();

    const auto diff =
        diff_schema(m, snapshot_of(live, Dialect::sqlite), Dialect::sqlite, DiffOptions{});
    CHECK_EQ(diff.operations.size(), std::size_t{1});
    CHECK(diff.operations[0].kind == OperationKind::rebuild_table);
    CHECK(diff.operations[0].needs_empty_table);
    CHECK(diff.operations[0].severity == Severity::destructive);
    CHECK(diff.operations[0].severity_when_empty != Severity::destructive);
}

TEST(diff_order, an_identity_key_added_on_sqlite_does_not_need_an_empty_table) {
    // The engine numbers the rows, so there is something to fill them with.
    SnapshotTable live;
    live.name = "doc";
    live.columns.push_back(snap_column("title", ColumnType::text, false));

    Model m;
    m.add<Doc>();

    const auto diff =
        diff_schema(m, snapshot_of(live, Dialect::sqlite), Dialect::sqlite, DiffOptions{});
    CHECK(!diff.empty());
    for (const auto& op : diff.operations) {
        CHECK(!op.needs_empty_table);
    }
}

TEST(diff_order, a_left_key_index_is_the_keys_own_only_where_nothing_declared_covers_it) {
    // `DROP FOREIGN KEY` by hand leaves the index InnoDB made for the key,
    // under the key's name. Where the model declares nothing leading with the
    // key's columns it is the index a fresh build has, and the key goes back
    // onto it. Where the model declares such an index, InnoDB rests the key on
    // that one, a fresh build has no other, and the one left is redundant.
    for (const bool declared : {false, true}) {
        SchemaSnapshot live;
        live.dialect = Dialect::mysql;
        SnapshotTable parent;
        parent.name = "ko_parent";
        parent.columns.push_back(snap_key());
        live.tables.push_back(parent);
        SnapshotTable child;
        child.name = "ko_child";
        child.columns.push_back(snap_key());
        child.columns.push_back(snap_column("parent_id", ColumnType::int64, false));
        SnapshotIndex left;
        left.name    = "FK_ko_child_parent";
        left.columns = {"parent_id"};
        child.indexes.push_back(left);
        if (declared) {
            SnapshotIndex index;
            index.name    = "IX_ko_child_parent";
            index.columns = {"parent_id", "id"};
            child.indexes.push_back(index);
        }
        live.tables.push_back(child);

        Column id;
        id.name        = "id";
        id.type        = ColumnType::int64;
        id.primary_key = true;
        id.identity    = true;
        Column parent_id;
        parent_id.name = "parent_id";
        parent_id.type = ColumnType::int64;
        Table model_parent;
        model_parent.name    = "ko_parent";
        model_parent.columns = {id};
        Table model_child;
        model_child.name    = "ko_child";
        model_child.columns = {id, parent_id};
        ForeignKey fk;
        fk.name               = "FK_ko_child_parent";
        fk.columns            = {"parent_id"};
        fk.referenced_table   = "ko_parent";
        fk.referenced_columns = {"id"};
        model_child.foreign_keys.push_back(fk);
        if (declared) {
            Index index;
            index.name    = "IX_ko_child_parent";
            index.columns = {"parent_id", "id"};
            model_child.indexes.push_back(index);
        }
        Model m;
        m.add_table(model_parent);
        m.add_table(model_child);

        const auto diff = diff_schema(m, live, Dialect::mysql, DiffOptions{});
        CHECK_EQ(count_of(diff, OperationKind::add_foreign_key), std::size_t{1});
        const int dropped = position_of(diff, OperationKind::drop_index, "FK_ko_child_parent");
        CHECK_EQ(dropped >= 0, declared);
    }
}
