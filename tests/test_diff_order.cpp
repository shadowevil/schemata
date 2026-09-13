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
    SnapshotTable live;
    live.name = "doc";
    live.columns.push_back(snap_key());

    Model m;
    m.add<Doc>();

    const auto diff =
        diff_schema(m, snapshot_of(live, Dialect::sqlite), Dialect::sqlite, DiffOptions{});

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

TEST(diff_order, a_cycle_between_extra_tables_still_proposes_every_drop) {
    // Nothing orders a cycle, and refusing to emit the drops would be worse
    // than emitting them: the caller would be told the database matches.
    SchemaSnapshot snapshot;
    snapshot.dialect = Dialect::mysql;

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

    const auto diff = diff_schema(Model{}, snapshot, Dialect::mysql, dropping_extras());
    CHECK_EQ(diff.operations.size(), std::size_t{2});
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
