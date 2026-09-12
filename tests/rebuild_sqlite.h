#pragma once

// The SQLite table rebuild, against a live database.
//
// SQLite can rename a table, add a column and drop a column. Everything else
// -- a type, a nullability, a key, a constraint -- means building the table
// again beside the old one and swapping them over, and the whole point of
// doing that rather than refusing is that the rows come through unharmed.
// So every test here puts data in first and checks it afterwards.
//
// Only SQLite has this problem, so only SQLite runs these. The statement
// shapes are checked without a server in test_rebuild.cpp.

#include "harness.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include <schemata/core/error.h>
#include <schemata/driver/driver.h>
#include <schemata/model/entity.h>
#include <schemata/schema/manage.h>
#include <schemata/schema/snapshot.h>

namespace sch_test::rebuild_sqlite {

/// `widgets` as first created: label is required, quantity is a 32-bit int.
struct WidgetStrict {
    std::int64_t id = 0;
    std::string  label;
    std::int32_t quantity = 0;
};

/// The same table relaxed: label is optional, quantity widened to 64 bits.
/// Neither change is expressible as an ALTER on SQLite, and neither can lose
/// a row.
struct WidgetRelaxed {
    std::int64_t                id = 0;
    std::optional<std::string>  label;
    std::int64_t                quantity = 0;
};

/// The same table with a column removed.
struct WidgetTrimmed {
    std::int64_t               id = 0;
    std::optional<std::string> label;
};

/// `parts` with a plain column where a foreign key could be.
struct PartLoose {
    std::int64_t id        = 0;
    std::int64_t widget_id = 0;
    std::string  name;
};

/// The same table, with the relationship actually declared.
struct PartLinked {
    std::int64_t id        = 0;
    std::int64_t widget_id = 0;
    std::string  name;
};

} // namespace sch_test::rebuild_sqlite

template <>
struct schemata::Entity<sch_test::rebuild_sqlite::WidgetStrict> {
    static void describe(schemata::EntityBuilder<sch_test::rebuild_sqlite::WidgetStrict>& e) {
        using W = sch_test::rebuild_sqlite::WidgetStrict;
        e.table("widgets");
        e.key("id", &W::id).identity();
        e.prop("label", &W::label).max_length(80).indexed("IX_widgets_label");
        e.prop("quantity", &W::quantity);
    }
};

template <>
struct schemata::Entity<sch_test::rebuild_sqlite::WidgetRelaxed> {
    static void describe(schemata::EntityBuilder<sch_test::rebuild_sqlite::WidgetRelaxed>& e) {
        using W = sch_test::rebuild_sqlite::WidgetRelaxed;
        e.table("widgets");
        e.key("id", &W::id).identity();
        e.prop("label", &W::label).max_length(80).indexed("IX_widgets_label");
        e.prop("quantity", &W::quantity);
    }
};

template <>
struct schemata::Entity<sch_test::rebuild_sqlite::WidgetTrimmed> {
    static void describe(schemata::EntityBuilder<sch_test::rebuild_sqlite::WidgetTrimmed>& e) {
        using W = sch_test::rebuild_sqlite::WidgetTrimmed;
        e.table("widgets");
        e.key("id", &W::id).identity();
        e.prop("label", &W::label).max_length(80).indexed("IX_widgets_label");
    }
};

template <>
struct schemata::Entity<sch_test::rebuild_sqlite::PartLoose> {
    static void describe(schemata::EntityBuilder<sch_test::rebuild_sqlite::PartLoose>& e) {
        using P = sch_test::rebuild_sqlite::PartLoose;
        e.table("parts");
        e.key("id", &P::id).identity();
        e.prop("widget_id", &P::widget_id);
        e.prop("name", &P::name).max_length(80);
    }
};

template <>
struct schemata::Entity<sch_test::rebuild_sqlite::PartLinked> {
    static void describe(schemata::EntityBuilder<sch_test::rebuild_sqlite::PartLinked>& e) {
        using P = sch_test::rebuild_sqlite::PartLinked;
        e.table("parts");
        e.key("id", &P::id).identity();
        e.prop("widget_id", &P::widget_id);
        e.prop("name", &P::name).max_length(80);

        e.belongs_to<sch_test::rebuild_sqlite::WidgetStrict>(&P::widget_id)
            .on_delete(schemata::ReferentialAction::cascade);
    }
};

namespace sch_test::rebuild_sqlite {

using schemata::Model;

using OpenFn = std::function<std::unique_ptr<schemata::driver::Connection>()>;

inline Model strict_model() {
    Model m;
    m.add<WidgetStrict>();
    return m;
}

inline Model relaxed_model() {
    Model m;
    m.add<WidgetRelaxed>();
    return m;
}

inline Model trimmed_model() {
    Model m;
    m.add<WidgetTrimmed>();
    return m;
}

inline Model loose_relation_model() {
    Model m;
    m.add<WidgetStrict>().add<PartLoose>();
    return m;
}

inline Model linked_relation_model() {
    Model m;
    m.add<WidgetStrict>().add<PartLinked>();
    return m;
}

inline void exec(schemata::driver::Connection& db, std::string_view sql) {
    auto stmt = db.prepare(sql);
    (void)stmt->step();
}

inline std::int64_t scalar(schemata::driver::Connection& db, std::string_view sql) {
    auto stmt = db.prepare(sql);
    return stmt->step() ? stmt->get_int64(0) : -1;
}

inline std::string text(schemata::driver::Connection& db, std::string_view sql) {
    auto stmt = db.prepare(sql);
    return stmt->step() ? stmt->get_string(0) : std::string{};
}

inline void seed_widgets(schemata::driver::Connection& db) {
    exec(db, "INSERT INTO widgets (id, label, quantity) VALUES "
             "(1, 'left', 10), (2, 'right', 20), (3, 'centre', 30)");
}

// ---------------------------------------------------------------------------

inline void a_widening_change_rebuilds_and_keeps_every_row(const OpenFn& open) {
    auto db = open();
    schemata::ensure_schema(*db, strict_model());
    seed_widgets(*db);

    // Relaxing NOT NULL and widening an integer are both safe, so neither
    // needs the destructive opt-in -- but SQLite still cannot do either
    // without copying the table.
    const auto result = schemata::ensure_schema(*db, relaxed_model());
    CHECK(!result.skipped_by_fingerprint);
    CHECK_EQ(result.diff.operations.size(), std::size_t{1});
    CHECK_EQ(to_string(result.diff.operations.front().kind),
             std::string_view("rebuild_table"));

    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM widgets"), std::int64_t{3});
    CHECK_EQ(text(*db, "SELECT label FROM widgets WHERE id = 2"), std::string("right"));
    CHECK_EQ(scalar(*db, "SELECT quantity FROM widgets WHERE id = 3"), std::int64_t{30});
}

inline void a_rebuild_leaves_the_schema_matching_the_model(const OpenFn& open) {
    // The phantom-drift test for the rebuild. A rebuild that does not land
    // exactly on the model would propose itself again on the next startup,
    // and copy the table every time.
    auto db = open();
    schemata::ensure_schema(*db, strict_model());
    seed_widgets(*db);
    schemata::ensure_schema(*db, relaxed_model());

    CHECK(schemata::verify_schema(*db, relaxed_model()).empty());

    const auto again = schemata::ensure_schema(
        *db, relaxed_model(), schemata::DiffOptions{.ignore_fingerprint = true});
    CHECK_EQ(again.applied, std::size_t{0});
}

inline void a_rebuild_keeps_the_indexes_the_model_declares(const OpenFn& open) {
    auto db = open();
    schemata::ensure_schema(*db, strict_model());
    seed_widgets(*db);
    schemata::ensure_schema(*db, relaxed_model());

    const auto  snapshot = schemata::read_schema(*db);
    const auto* widgets  = snapshot.find("widgets");
    CHECK(widgets != nullptr);
    CHECK(widgets->find_index("IX_widgets_label") != nullptr);
}

inline void a_rebuild_puts_a_trigger_back(const OpenFn& open) {
    // Schemata does not model triggers, so nothing else would: DROP TABLE
    // takes them with it without a word.
    auto db = open();
    schemata::ensure_schema(*db, strict_model());
    exec(*db, "CREATE TABLE audit (note TEXT)");
    exec(*db, "CREATE TRIGGER widgets_audit AFTER INSERT ON widgets "
              "BEGIN INSERT INTO audit (note) VALUES ('inserted'); END");

    seed_widgets(*db);
    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM audit"), std::int64_t{3});

    schemata::ensure_schema(*db, relaxed_model());

    // Still declared, and still firing.
    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM sqlite_master WHERE type = 'trigger' "
                         "AND name = 'widgets_audit'"),
             std::int64_t{1});
    exec(*db, "INSERT INTO widgets (label, quantity) VALUES ('extra', 40)");
    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM audit"), std::int64_t{4});
}

inline void a_rebuild_that_drops_a_column_needs_the_opt_in(const OpenFn& open) {
    auto db = open();
    schemata::ensure_schema(*db, strict_model());
    seed_widgets(*db);

    // The rebuild is as destructive as the worst thing it absorbs, so a
    // rebuild that also drops a column is refused like the drop would be.
    CHECK_THROWS_AS(schemata::ensure_schema(*db, trimmed_model()), schemata::schema_error);
    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM pragma_table_info('widgets') "
                         "WHERE name = 'quantity'"),
             std::int64_t{1});

    schemata::ensure_schema(*db, trimmed_model(),
                            schemata::DiffOptions{.allow_destructive = true});

    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM pragma_table_info('widgets') "
                         "WHERE name = 'quantity'"),
             std::int64_t{0});
    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM widgets"), std::int64_t{3});
    CHECK_EQ(text(*db, "SELECT label FROM widgets WHERE id = 1"), std::string("left"));
}

inline void adding_a_foreign_key_rebuilds_the_dependent_table(const OpenFn& open) {
    auto db = open();
    schemata::ensure_schema(*db, loose_relation_model());
    seed_widgets(*db);
    exec(*db, "INSERT INTO parts (id, widget_id, name) VALUES (1, 2, 'bolt')");

    const auto result = schemata::ensure_schema(
        *db, linked_relation_model(), schemata::DiffOptions{.allow_destructive = true});
    CHECK(result.applied > 0);

    const auto  snapshot = schemata::read_schema(*db);
    const auto* parts    = snapshot.find("parts");
    CHECK(parts != nullptr);
    CHECK_EQ(parts->foreign_keys.size(), std::size_t{1});
    CHECK_EQ(parts->foreign_keys.front().referenced_table, std::string("widgets"));

    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM parts"), std::int64_t{1});
    CHECK(schemata::verify_schema(*db, linked_relation_model()).empty());
}

inline void a_foreign_key_the_model_dropped_is_rebuilt_away(const OpenFn& open) {
    // The other direction, and the one a differ that only walks the model
    // never notices: a constraint nobody declared still refuses writes.
    auto db = open();
    schemata::ensure_schema(*db, linked_relation_model());
    seed_widgets(*db);
    exec(*db, "INSERT INTO parts (id, widget_id, name) VALUES (1, 2, 'bolt')");

    const auto drift = schemata::verify_schema(*db, loose_relation_model());
    CHECK(!drift.empty());

    schemata::ensure_schema(*db, loose_relation_model(),
                            schemata::DiffOptions{.allow_destructive = true});

    const auto  snapshot = schemata::read_schema(*db);
    const auto* parts    = snapshot.find("parts");
    CHECK(parts != nullptr);
    CHECK(parts->foreign_keys.empty());
    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM parts"), std::int64_t{1});
}

inline void a_rebuild_that_would_orphan_rows_is_rolled_back(const OpenFn& open) {
    // Enforcement has to be off while the table is dropped and recreated, so
    // the foreign_key_check afterwards is the only thing between a rebuild
    // and a quietly broken relationship.
    auto db = open();
    schemata::ensure_schema(*db, loose_relation_model());
    seed_widgets(*db);
    exec(*db, "INSERT INTO parts (id, widget_id, name) VALUES (1, 99, 'orphan')");

    CHECK_THROWS_AS(schemata::ensure_schema(*db, linked_relation_model(),
                                            schemata::DiffOptions{.allow_destructive = true}),
                    schemata::schema_error);

    // Nothing was kept: no constraint, no lost row, no staging table.
    const auto  snapshot = schemata::read_schema(*db);
    const auto* parts    = snapshot.find("parts");
    CHECK(parts != nullptr);
    CHECK(parts->foreign_keys.empty());
    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM parts"), std::int64_t{1});
    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM sqlite_master WHERE type = 'table' "
                         "AND name LIKE '__schemata_rebuild%'"),
             std::int64_t{0});
}

inline void foreign_key_enforcement_survives_a_rebuild(const OpenFn& open) {
    // Enforcement is turned off for the duration of a rebuild and has to be
    // put back: leaving it off would let the next write break a relationship
    // with no complaint at all.
    auto db = open();
    schemata::ensure_schema(*db, loose_relation_model());
    CHECK_EQ(scalar(*db, "PRAGMA foreign_keys"), std::int64_t{1});

    seed_widgets(*db);
    schemata::ensure_schema(*db, linked_relation_model(),
                            schemata::DiffOptions{.allow_destructive = true});

    CHECK_EQ(scalar(*db, "PRAGMA foreign_keys"), std::int64_t{1});

    // Asked rather than assumed: the new constraint actually bites.
    CHECK_THROWS_AS(exec(*db, "INSERT INTO parts (id, widget_id, name) "
                              "VALUES (1, 99, 'orphan')"),
                    schemata::constraint_violation);
}

inline void foreign_key_enforcement_is_restored_after_a_failed_rebuild(const OpenFn& open) {
    // The path that matters most, because it is the one where the pragma is
    // already off when things go wrong.
    auto db = open();
    schemata::ensure_schema(*db, loose_relation_model());
    seed_widgets(*db);
    exec(*db, "INSERT INTO parts (id, widget_id, name) VALUES (1, 99, 'orphan')");

    CHECK_THROWS_AS(schemata::ensure_schema(*db, linked_relation_model(),
                                            schemata::DiffOptions{.allow_destructive = true}),
                    schemata::schema_error);

    CHECK_EQ(scalar(*db, "PRAGMA foreign_keys"), std::int64_t{1});
}

inline void a_rebuild_leaves_no_staging_table_behind(const OpenFn& open) {
    auto db = open();
    schemata::ensure_schema(*db, strict_model());
    seed_widgets(*db);
    schemata::ensure_schema(*db, relaxed_model());

    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM sqlite_master WHERE type = 'table' "
                         "AND name LIKE '__schemata_rebuild%'"),
             std::int64_t{0});

    // And the snapshot never shows Schemata's own workings to the differ.
    const auto snapshot = schemata::read_schema(*db);
    for (const auto& table : snapshot.tables) {
        CHECK(!table.name.starts_with("__schemata_"));
    }
}

inline void a_rebuild_keeps_the_identity_key_generating(const OpenFn& open) {
    // The table is dropped and recreated, which resets SQLite's sequence
    // bookkeeping. A new row must still get a key past the ones already
    // there rather than colliding with one.
    auto db = open();
    schemata::ensure_schema(*db, strict_model());
    seed_widgets(*db);
    schemata::ensure_schema(*db, relaxed_model());

    exec(*db, "INSERT INTO widgets (label, quantity) VALUES ('new', 40)");
    CHECK(scalar(*db, "SELECT MAX(id) FROM widgets") > std::int64_t{3});
    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM widgets"), std::int64_t{4});
}

inline void an_orphan_in_an_unrelated_table_does_not_block_a_rebuild(const OpenFn& open) {
    // foreign_key_check with no argument walks the whole database. A single
    // orphan row left by another tool, or by a period with enforcement
    // switched off, would then blame every future rebuild for it and block
    // the schema permanently with a message naming the wrong table.
    auto db = open();
    schemata::ensure_schema(*db, linked_relation_model());
    seed_widgets(*db);

    // A table Schemata does not manage, holding a broken relationship.
    exec(*db, "CREATE TABLE notes (id INTEGER NOT NULL PRIMARY KEY, "
              "widget_id INTEGER REFERENCES widgets(id))");
    exec(*db, "PRAGMA foreign_keys=OFF");
    exec(*db, "INSERT INTO notes (id, widget_id) VALUES (1, 404)");
    exec(*db, "PRAGMA foreign_keys=ON");

    // A rebuild of an entirely different table still goes through.
    CHECK_NOTHROW(schemata::ensure_schema(*db, relaxed_model()));
    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM widgets"), std::int64_t{3});

    // And the orphan is still there, untouched and unmentioned.
    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM notes"), std::int64_t{1});
}

inline void a_rebuild_leaves_the_rename_behaviour_as_it_found_it(const OpenFn& open) {
    // legacy_alter_table is connection state, not schema: a rollback does not
    // undo it and a pooled connection would carry it into unrelated work,
    // where it silently stops ALTER TABLE ... RENAME rewriting references in
    // views and triggers.
    auto db = open();
    CHECK_EQ(scalar(*db, "PRAGMA legacy_alter_table"), std::int64_t{0});

    schemata::ensure_schema(*db, strict_model());
    seed_widgets(*db);
    schemata::ensure_schema(*db, relaxed_model());
    CHECK_EQ(scalar(*db, "PRAGMA legacy_alter_table"), std::int64_t{0});
}

inline void a_failed_rebuild_leaves_the_rename_behaviour_as_it_found_it(const OpenFn& open) {
    auto db = open();
    schemata::ensure_schema(*db, loose_relation_model());
    seed_widgets(*db);
    exec(*db, "INSERT INTO parts (id, widget_id, name) VALUES (1, 99, 'orphan')");

    CHECK_THROWS_AS(schemata::ensure_schema(*db, linked_relation_model(),
                                            schemata::DiffOptions{.allow_destructive = true}),
                    schemata::schema_error);

    CHECK_EQ(scalar(*db, "PRAGMA legacy_alter_table"), std::int64_t{0});
}

inline void a_rebuild_does_not_let_a_generated_key_be_reused(const OpenFn& open) {
    // AUTOINCREMENT buys exactly one thing over a plain rowid alias: an id is
    // never handed out twice. DROP TABLE deletes the sqlite_sequence row and
    // the copy re-derives it from the rows that survived, so without putting
    // the old mark back, deleting the last row and rebuilding would reissue
    // its id -- and anything holding that id outside the database, a log line
    // or an export, would then point at a different row.
    auto db = open();
    schemata::ensure_schema(*db, strict_model());
    seed_widgets(*db);
    exec(*db, "DELETE FROM widgets WHERE id = 3");

    CHECK_EQ(scalar(*db, "SELECT seq FROM sqlite_sequence WHERE name = 'widgets'"),
             std::int64_t{3});

    schemata::ensure_schema(*db, relaxed_model());

    exec(*db, "INSERT INTO widgets (label, quantity) VALUES ('new', 40)");
    CHECK_EQ(scalar(*db, "SELECT MAX(id) FROM widgets"), std::int64_t{4});
}

inline void a_staging_table_left_by_a_crash_is_cleared(const OpenFn& open) {
    // The snapshot filters the internal prefix out, so a leftover is
    // invisible to the differ and the next rebuild would fail on a bare
    // "table already exists" with nothing able to explain it.
    auto db = open();
    schemata::ensure_schema(*db, strict_model());
    seed_widgets(*db);

    exec(*db, "CREATE TABLE __schemata_rebuild_widgets (nonsense INTEGER)");
    CHECK_NOTHROW(schemata::ensure_schema(*db, relaxed_model()));
    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM widgets"), std::int64_t{3});
}

} // namespace sch_test::rebuild_sqlite
