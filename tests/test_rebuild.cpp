// The shape of a SQLite table rebuild, without a database.
//
// The rebuild is the one operation Schemata emits that is a procedure rather
// than a statement, and getting the order wrong destroys data rather than
// failing: copy after the drop and there is nothing to copy, create the
// indexes before the rename and the names collide with the old table's. The
// live suite proves the data survives; this proves the statements say what
// they are supposed to say, on every run, without a server.

#include "harness.h"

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

/// The table as the database has it: `label` is NOT NULL, and there is
/// an extra column the model dropped.
SnapshotTable live_table() {
    SnapshotTable t;
    t.name = "widgets";

    SnapshotColumn id;
    id.name        = "id";
    id.type        = ColumnType::int64;
    id.primary_key = true;
    id.identity    = true;
    t.columns.push_back(id);

    SnapshotColumn label;
    label.name     = "label";
    label.type     = ColumnType::text;
    label.nullable = false;
    t.columns.push_back(label);

    SnapshotColumn legacy;
    legacy.name     = "legacy";
    legacy.type     = ColumnType::text;
    legacy.nullable = true;
    t.columns.push_back(legacy);

    return t;
}

SchemaSnapshot snapshot_of(SnapshotTable table, Dialect dialect = Dialect::sqlite) {
    SchemaSnapshot s;
    s.dialect = dialect;
    s.tables.push_back(std::move(table));
    return s;
}

bool mentions(const std::vector<std::string>& statements, std::string_view needle) {
    for (const auto& s : statements) {
        if (s.find(needle) != std::string::npos) {
            return true;
        }
    }
    return false;
}

std::size_t index_of(const std::vector<std::string>& statements, std::string_view needle) {
    for (std::size_t i = 0; i < statements.size(); ++i) {
        if (statements[i].find(needle) != std::string::npos) {
            return i;
        }
    }
    return statements.size();
}

} // namespace

// ---------------------------------------------------------------------------

namespace {

/// The widget entity the model side of every diff here is built from.
struct Widget {
    std::int64_t               id = 0;
    std::optional<std::string> label;
};

} // namespace

template <>
struct schemata::Entity<Widget> {
    static void describe(schemata::EntityBuilder<Widget>& e) {
        e.table("widgets");
        e.key("id", &Widget::id).identity();
        e.prop("label", &Widget::label).indexed("IX_widgets_label");
    }
};

namespace {

/// A dependent whose principal is never registered.
struct Orphan {
    std::int64_t id       = 0;
    std::int64_t owner_id = 0;
};

} // namespace

template <>
struct schemata::Entity<Orphan> {
    static void describe(schemata::EntityBuilder<Orphan>& e) {
        e.table("orphans");
        e.key("id", &Orphan::id).identity();
        e.prop("owner_id", &Orphan::owner_id);
        e.belongs_to<Widget>(&Orphan::owner_id);
    }
};

namespace {

Model widget_model() {
    Model m;
    m.add<Widget>();
    return m;
}

SchemaDiff rebuild_diff() {
    return diff_schema(widget_model(), snapshot_of(live_table()), Dialect::sqlite,
                       DiffOptions{.allow_destructive = true});
}

} // namespace

// ---------------------------------------------------------------------------

TEST(core, sqlite_folds_every_change_to_a_table_into_one_rebuild) {
    // A nullability change and a dropped column are two separate reasons.
    // Emitting two operations would copy the table twice, and the second
    // copy would be working from a table the first one already replaced.
    const auto diff = rebuild_diff();

    CHECK_EQ(diff.operations.size(), std::size_t{1});
    CHECK_EQ(to_string(diff.operations.front().kind), std::string_view("rebuild_table"));
    CHECK_EQ(diff.operations.front().table, std::string("widgets"));
}

TEST(core, a_rebuild_names_every_reason_it_was_proposed_for) {
    const auto  diff = rebuild_diff();
    const auto& op   = diff.operations.front();
    CHECK(op.description.find("label") != std::string::npos);
    CHECK(op.description.find("legacy") != std::string::npos);
}

TEST(core, a_rebuild_is_as_destructive_as_the_worst_thing_it_absorbs) {
    // Relaxing NOT NULL on its own is widening. Dropping a column is not, and
    // a rebuild that does both has to be refused like the drop would be.
    const auto  diff = rebuild_diff();
    const auto& op   = diff.operations.front();
    CHECK_EQ(to_string(op.severity), std::string_view("destructive"));
}

TEST(core, a_rebuild_that_would_lose_what_no_model_can_declare_is_destructive) {
    // The sharp case: every reason for this rebuild is widening, so without
    // this it applied on a run nobody opted into -- and the table's own rules
    // went with it, after which verify_schema() said the result was correct.
    SnapshotTable live = live_table();
    live.columns.pop_back();  // no dropped column, so the only change is widening

    const auto plain = diff_schema(widget_model(), snapshot_of(live), Dialect::sqlite, {});
    CHECK_EQ(plain.operations.size(), std::size_t{1});
    CHECK_EQ(to_string(plain.operations.front().severity), std::string_view("widening"));

    // The same rebuild over a table that says three things the model cannot.
    live.checks.push_back(SnapshotCheck{"", "label", "\"label\" <> ''"});
    live.generated_columns.push_back("upper_label");
    live.without_rowid = true;

    const auto  guarded = diff_schema(widget_model(), snapshot_of(live), Dialect::sqlite, {});
    const auto& op      = guarded.operations.front();

    CHECK_EQ(to_string(op.severity), std::string_view("destructive"));
    CHECK(op.description.find("CHECK (\"label\" <> '')") != std::string::npos);
    CHECK(op.description.find("generated column 'upper_label'") != std::string::npos);
    CHECK(op.description.find("WITHOUT ROWID") != std::string::npos);
}

TEST(core, a_rebuild_keeps_the_type_the_database_spells_where_the_two_agree) {
    // SQLite hands a declared type back as the text it was given, and other
    // readers go by it -- Python's PARSE_DECLTYPES turns DATE into a date. The
    // rebuild regenerated the model's spelling for a type both sides already
    // agreed on, which changed nothing here and everything there.
    SnapshotTable live = live_table();
    live.columns.pop_back();
    live.columns[1].declared_type = "CLOB";  // label: the same type, another name

    const auto diff = diff_schema(widget_model(), snapshot_of(live), Dialect::sqlite, {});
    CHECK(mentions(diff.operations.front().statements, "\"label\" CLOB"));
}

TEST(core, a_rebuild_runs_its_steps_in_the_order_that_keeps_the_data) {
    const auto  diff       = rebuild_diff();
    const auto& statements = diff.operations.front().statements;

    const auto clear  = index_of(statements, "DROP TABLE IF EXISTS");
    const auto create = index_of(statements, "CREATE TABLE");
    const auto copy   = index_of(statements, "INSERT INTO");
    const auto drop   = index_of(statements, "DROP TABLE \"widgets\"");
    const auto rename = index_of(statements, "RENAME TO");
    const auto index  = index_of(statements, "CREATE INDEX");

    CHECK(clear < create);  // any leftover staging table goes first
    CHECK(create < copy);
    CHECK(copy < drop);    // copy first, or there is nothing left to copy
    CHECK(drop < rename);  // the name has to be free before it can be taken
    CHECK(rename < index); // index names are schema-wide, not table-scoped
}

TEST(core, a_rebuild_clears_a_staging_table_a_crash_left_behind) {
    // The snapshot filters the internal prefix out, so a leftover is
    // invisible to the differ: without this the next rebuild fails on a bare
    // "table already exists" and nothing can see why.
    const auto  diff       = rebuild_diff();
    const auto& statements = diff.operations.front().statements;
    CHECK(statements.front().find("DROP TABLE IF EXISTS") != std::string::npos);
    CHECK(statements.front().find("__schemata_rebuild_widgets") != std::string::npos);
}

TEST(core, a_rebuild_stages_under_the_reserved_prefix) {
    // A name a user schema cannot collide with, and one that is recognisable
    // as a leftover if a rebuild dies halfway.
    const auto  diff       = rebuild_diff();
    const auto& statements = diff.operations.front().statements;
    CHECK(statements.front().find("__schemata_rebuild_widgets") != std::string::npos);
}

TEST(core, a_rebuild_copies_only_the_columns_both_sides_have) {
    // `legacy` is not in the model, so it has nowhere to go; a column the
    // model added would have no value to bring.
    const auto  diff       = rebuild_diff();
    const auto& statements = diff.operations.front().statements;
    const auto& copy       = statements[index_of(statements, "INSERT INTO")];

    CHECK(copy.find("\"id\"") != std::string::npos);
    CHECK(copy.find("\"label\"") != std::string::npos);
    CHECK(copy.find("legacy") == std::string::npos);
}

TEST(core, a_rebuild_carries_no_connection_state) {
    // legacy_alter_table and foreign_keys both have to be set for a rebuild,
    // and neither belongs in a statement list: a pragma left behind by a
    // statement that threw is not undone by a rollback, and a connection
    // handed back to a pool would carry it into unrelated work. They belong
    // to whoever applies the diff, which can put them back on every path.
    //
    // It also keeps the diff printable: a caller who dumps these statements
    // as a migration script gets schema, not session settings.
    const auto  diff       = rebuild_diff();
    const auto& statements = diff.operations.front().statements;
    CHECK(!mentions(statements, "PRAGMA"));
}

TEST(core, a_rebuild_puts_the_autoincrement_high_water_mark_back) {
    // DROP TABLE deletes the sqlite_sequence row and the copy re-derives it
    // from the surviving rows, so without this the next insert reuses an id a
    // deleted row once had -- the only thing AUTOINCREMENT buys over a plain
    // rowid alias.
    auto live              = live_table();
    live.identity_sequence = 41;

    const auto diff = diff_schema(widget_model(), snapshot_of(std::move(live)),
                                  Dialect::sqlite, DiffOptions{.allow_destructive = true});
    const auto& statements = diff.operations.front().statements;

    CHECK(mentions(statements, "sqlite_sequence"));
    CHECK(mentions(statements, "41"));
    CHECK(index_of(statements, "RENAME TO") < index_of(statements, "sqlite_sequence"));
}

TEST(core, a_table_with_no_generated_key_needs_no_sequence_restored) {
    const auto  diff       = rebuild_diff();  // live_table() records no sequence
    const auto& statements = diff.operations.front().statements;
    CHECK(!mentions(statements, "sqlite_sequence"));
}

TEST(core, a_rebuild_that_can_carry_nothing_says_so) {
    // Every column renamed, plus one change SQLite cannot make in place. The
    // absorbed drops already make it destructive; what was missing was any
    // hint in the description that the table comes back empty.
    SnapshotTable live;
    live.name = "widgets";

    SnapshotColumn old_key;
    old_key.name        = "widget_id";
    old_key.type        = ColumnType::int64;
    old_key.primary_key = true;
    old_key.identity    = true;
    live.columns.push_back(old_key);

    SnapshotColumn old_label;
    old_label.name     = "caption";
    old_label.type     = ColumnType::text;
    old_label.nullable = false;
    live.columns.push_back(old_label);

    // A foreign key the model does not declare, so a rebuild is required.
    live.foreign_keys.push_back(
        SnapshotForeignKey{"FK_widgets_other_widget_id", {"widget_id"}, "other", {"id"}});

    const auto diff = diff_schema(widget_model(), snapshot_of(std::move(live)),
                                  Dialect::sqlite, DiffOptions{.allow_destructive = true});

    CHECK_EQ(diff.operations.size(), std::size_t{1});

    const auto& op = diff.operations.front();
    CHECK_EQ(to_string(op.severity), std::string_view("destructive"));
    CHECK(op.description.find("every row is discarded") != std::string::npos);
    CHECK(!mentions(op.statements, "INSERT INTO"));
}

TEST(core, an_unresolved_foreign_key_does_not_propose_dropping_the_live_one) {
    // verify_schema does not validate the model first, so a model missing the
    // entity on the other end of a relationship still reaches the differ. The
    // live key is the model's -- it just could not be resolved -- and
    // proposing to drop it with nothing putting it back would turn a
    // modelling slip into a report that says to delete the constraint.
    SnapshotTable live;
    live.name = "orphans";

    SnapshotColumn id;
    id.name        = "id";
    id.type        = ColumnType::int64;
    id.primary_key = true;
    id.identity    = true;
    live.columns.push_back(id);

    SnapshotColumn owner;
    owner.name = "owner_id";
    owner.type = ColumnType::int64;
    live.columns.push_back(owner);

    live.foreign_keys.push_back(
        SnapshotForeignKey{"FK_orphans_widgets_owner_id", {"owner_id"}, "widgets", {"id"}});

    Model m;
    m.add<Orphan>();  // the referenced entity is deliberately absent

    for (const auto& op : diff_schema(m, snapshot_of(std::move(live), Dialect::mysql),
                                      Dialect::mysql)
                              .operations) {
        CHECK(op.kind != OperationKind::drop_foreign_key);
        CHECK(op.kind != OperationKind::rebuild_table);
    }
}


TEST(core, a_rebuild_recreates_the_triggers_it_is_about_to_drop) {
    // Schemata does not model triggers, so if the rebuild did not put them
    // back nothing would -- DROP TABLE takes them with it silently.
    auto live = live_table();
    live.triggers.push_back(schemata::SnapshotTrigger{
        .name = "widgets_audit",
        .sql  = "CREATE TRIGGER widgets_audit AFTER INSERT ON widgets BEGIN SELECT 1; END"});

    const auto diff = diff_schema(widget_model(), snapshot_of(std::move(live)),
                                  Dialect::sqlite, DiffOptions{.allow_destructive = true});
    const auto& statements = diff.operations.front().statements;

    CHECK(mentions(statements, "CREATE TRIGGER widgets_audit"));
    // After the table is back, not before it is gone.
    CHECK(index_of(statements, "RENAME TO") < index_of(statements, "CREATE TRIGGER"));
}

TEST(core, the_mysql_family_alters_in_place_rather_than_rebuilding) {
    // The same two differences, on an engine that has ALTER COLUMN. Nothing
    // is folded, because nothing needs to be.
    const auto diff = diff_schema(widget_model(), snapshot_of(live_table(), Dialect::mysql),
                                  Dialect::mysql, DiffOptions{.allow_destructive = true});

    CHECK(diff.operations.size() >= std::size_t{2});
    for (const auto& op : diff.operations) {
        CHECK(op.kind != OperationKind::rebuild_table);
        CHECK(!op.statements.empty());
    }
}

TEST(core, a_rebuild_carries_statements_rather_than_an_empty_promise) {
    // The regression this whole change exists for: a rebuild used to be
    // proposed with nothing to run, and applying it threw.
    for (const auto& op : rebuild_diff().operations) {
        CHECK(!op.statements.empty());
    }
}

TEST(core, a_matching_table_proposes_nothing) {
    // The other half of the rebuild: it must not fire on a table that is
    // already right, or every startup would copy every table.
    SnapshotTable live;
    live.name = "widgets";

    SnapshotColumn id;
    id.name        = "id";
    id.type        = ColumnType::int64;
    id.primary_key = true;
    id.identity    = true;
    live.columns.push_back(id);

    SnapshotColumn label;
    label.name     = "label";
    label.type     = ColumnType::text;
    label.nullable = true;
    live.columns.push_back(label);

    SnapshotIndex label_index;
    label_index.name    = "IX_widgets_label";
    label_index.columns = {"label"};
    live.indexes.push_back(label_index);

    CHECK(diff_schema(widget_model(), snapshot_of(std::move(live)), Dialect::sqlite).empty());
}
