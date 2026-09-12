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

/// A widget entity matching `wanted_table()`, so a real Model can be built.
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

TEST(core, a_rebuild_runs_its_steps_in_the_order_that_keeps_the_data) {
    const auto  diff       = rebuild_diff();
    const auto& statements = diff.operations.front().statements;

    const auto create = index_of(statements, "CREATE TABLE");
    const auto copy   = index_of(statements, "INSERT INTO");
    const auto drop   = index_of(statements, "DROP TABLE");
    const auto rename = index_of(statements, "RENAME TO");
    const auto index  = index_of(statements, "CREATE INDEX");

    CHECK(create < copy);
    CHECK(copy < drop);    // copy first, or there is nothing left to copy
    CHECK(drop < rename);  // the name has to be free before it can be taken
    CHECK(rename < index); // index names are schema-wide, not table-scoped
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

TEST(core, a_rebuild_pins_the_rename_to_legacy_behaviour) {
    // Without this, SQLite 3.25 and later rewrites references to the renamed
    // table inside views and triggers, and errors outright on a view left
    // pointing at the table just dropped.
    const auto  diff       = rebuild_diff();
    const auto& statements = diff.operations.front().statements;
    CHECK(mentions(statements, "PRAGMA legacy_alter_table=ON"));
    CHECK(mentions(statements, "PRAGMA legacy_alter_table=OFF"));
    CHECK(index_of(statements, "legacy_alter_table=ON") < index_of(statements, "RENAME TO"));
    CHECK(index_of(statements, "RENAME TO") < index_of(statements, "legacy_alter_table=OFF"));
}

TEST(core, a_rebuild_recreates_the_triggers_it_is_about_to_drop) {
    // Schemata does not model triggers, so if the rebuild did not put them
    // back nothing would -- DROP TABLE takes them with it silently.
    auto live = live_table();
    live.triggers.push_back(
        "CREATE TRIGGER widgets_audit AFTER INSERT ON widgets BEGIN SELECT 1; END");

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

    live.indexes.push_back(SnapshotIndex{"IX_widgets_label", {"label"}, false, false, false});

    CHECK(diff_schema(widget_model(), snapshot_of(std::move(live)), Dialect::sqlite).empty());
}
