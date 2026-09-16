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
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include <schemata/core/error.h>
#include <schemata/driver/driver.h>
#include <schemata/model/entity.h>
#include <schemata/schema/manage.h>
#include <schemata/schema/snapshot.h>
#include <schemata/sql/dialect.h>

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
        e.key("id", &W::id).autoincrement();
        e.prop("label", &W::label).max_length(80).indexed("IX_widgets_label");
        e.prop("quantity", &W::quantity);
    }
};

template <>
struct schemata::Entity<sch_test::rebuild_sqlite::WidgetRelaxed> {
    static void describe(schemata::EntityBuilder<sch_test::rebuild_sqlite::WidgetRelaxed>& e) {
        using W = sch_test::rebuild_sqlite::WidgetRelaxed;
        e.table("widgets");
        e.key("id", &W::id).autoincrement();
        e.prop("label", &W::label).max_length(80).indexed("IX_widgets_label");
        e.prop("quantity", &W::quantity);
    }
};

template <>
struct schemata::Entity<sch_test::rebuild_sqlite::WidgetTrimmed> {
    static void describe(schemata::EntityBuilder<sch_test::rebuild_sqlite::WidgetTrimmed>& e) {
        using W = sch_test::rebuild_sqlite::WidgetTrimmed;
        e.table("widgets");
        e.key("id", &W::id).autoincrement();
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

// ---------------------------------------------------------------------------
// What a rebuild cannot put back
//
// A table Schemata did not create carries clauses no model can declare, and
// the rebuild regenerates CREATE TABLE from the model. So a rebuild that would
// lose one is refused and names it, and what can be carried is carried.
// ---------------------------------------------------------------------------

namespace sch_test::rebuild_sqlite {

/// `uo_parent`, the target of a foreign key declared DEFERRABLE.
struct ItemParent {
    std::int64_t id = 0;
};

/// `uo_item` with exactly the columns the hand-made table has.
struct ItemStrict {
    std::int64_t                id = 0;
    std::optional<std::int64_t> parent_id;
    double                      price = 0.0;
    std::int64_t                qty   = 0;
    std::optional<std::string>  a;
    std::optional<std::string>  b;
};

/// The same table with `qty` relaxed, which SQLite can only do by rebuilding.
struct ItemRelaxed {
    std::int64_t                id = 0;
    std::optional<std::int64_t> parent_id;
    double                      price = 0.0;
    std::optional<std::int64_t> qty;
    std::optional<std::string>  a;
    std::optional<std::string>  b;
};

/// A WITHOUT ROWID table, then relaxed.
struct Unrowed {
    std::int64_t id = 0;
    std::int64_t n  = 0;
};

struct UnrowedRelaxed {
    std::int64_t                id = 0;
    std::optional<std::int64_t> n;
};

/// A STRICT table, then relaxed.
struct Typed {
    std::int64_t id = 0;
    std::int64_t n  = 0;
};

struct TypedRelaxed {
    std::int64_t                id = 0;
    std::optional<std::int64_t> n;
};

/// Columns declared in spellings the model would not have chosen itself.
struct Spelled {
    std::int64_t          id    = 0;
    double                price = 0.0;
    std::optional<double> due;
    std::string           label;
    std::int64_t          big = 0;
};

struct SpelledRelaxed {
    std::int64_t               id    = 0;
    double                     price = 0.0;
    std::optional<double>      due;
    std::optional<std::string> label;
    std::int64_t               big = 0;
};

/// The pilot's orders, as its own DDL made them.
///
/// DATE and TIMESTAMP carry NUMERIC affinity, which is what a decimal compares
/// equal to; that is how this model matches them today.
struct PilotOrder {
    std::int64_t               id = 0;
    std::string                status;
    double                     total = 0.0;
    std::optional<double>      shipped_on;
    std::optional<double>      paid_at;
    std::optional<std::string> email;
    std::int64_t               qty = 0;
};

struct PilotOrderRelaxed {
    std::int64_t               id = 0;
    std::string                status;
    std::optional<double>      total;
    std::optional<double>      shipped_on;
    std::optional<double>      paid_at;
    std::optional<std::string> email;
    std::int64_t               qty = 0;
};

/// The pilot's products, a WITHOUT ROWID table keyed on text.
struct PilotProduct {
    std::string sku;
    std::string title;
    double      price = 0.0;
};

/// The same, with a timestamp the library maintains on update.
struct PilotProductStamped {
    std::string                        sku;
    std::string                        title;
    double                             price = 0.0;
    std::optional<schemata::timestamp> updated_at;
};

} // namespace sch_test::rebuild_sqlite

template <>
struct schemata::Entity<sch_test::rebuild_sqlite::ItemParent> {
    static void describe(schemata::EntityBuilder<sch_test::rebuild_sqlite::ItemParent>& e) {
        e.table("uo_parent");
        e.key("id", &sch_test::rebuild_sqlite::ItemParent::id).identity();
    }
};

template <>
struct schemata::Entity<sch_test::rebuild_sqlite::ItemStrict> {
    static void describe(schemata::EntityBuilder<sch_test::rebuild_sqlite::ItemStrict>& e) {
        using I = sch_test::rebuild_sqlite::ItemStrict;
        e.table("uo_item");
        e.key("id", &I::id).identity();
        e.prop("parent_id", &I::parent_id);
        e.prop("price", &I::price);
        e.prop("qty", &I::qty);
        e.prop("a", &I::a).max_length(20);
        e.prop("b", &I::b).max_length(20);
        e.belongs_to<sch_test::rebuild_sqlite::ItemParent>(&I::parent_id);
    }
};

template <>
struct schemata::Entity<sch_test::rebuild_sqlite::ItemRelaxed> {
    static void describe(schemata::EntityBuilder<sch_test::rebuild_sqlite::ItemRelaxed>& e) {
        using I = sch_test::rebuild_sqlite::ItemRelaxed;
        e.table("uo_item");
        e.key("id", &I::id).identity();
        e.prop("parent_id", &I::parent_id);
        e.prop("price", &I::price);
        e.prop("qty", &I::qty);
        e.prop("a", &I::a).max_length(20);
        e.prop("b", &I::b).max_length(20);
        e.belongs_to<sch_test::rebuild_sqlite::ItemParent>(&I::parent_id);
    }
};

template <>
struct schemata::Entity<sch_test::rebuild_sqlite::Unrowed> {
    static void describe(schemata::EntityBuilder<sch_test::rebuild_sqlite::Unrowed>& e) {
        e.table("opt_unrowed");
        e.key("id", &sch_test::rebuild_sqlite::Unrowed::id);
        e.prop("n", &sch_test::rebuild_sqlite::Unrowed::n);
    }
};

template <>
struct schemata::Entity<sch_test::rebuild_sqlite::UnrowedRelaxed> {
    static void describe(schemata::EntityBuilder<sch_test::rebuild_sqlite::UnrowedRelaxed>& e) {
        e.table("opt_unrowed");
        e.key("id", &sch_test::rebuild_sqlite::UnrowedRelaxed::id);
        e.prop("n", &sch_test::rebuild_sqlite::UnrowedRelaxed::n);
    }
};

template <>
struct schemata::Entity<sch_test::rebuild_sqlite::Typed> {
    static void describe(schemata::EntityBuilder<sch_test::rebuild_sqlite::Typed>& e) {
        e.table("opt_typed");
        e.key("id", &sch_test::rebuild_sqlite::Typed::id);
        e.prop("n", &sch_test::rebuild_sqlite::Typed::n);
    }
};

template <>
struct schemata::Entity<sch_test::rebuild_sqlite::TypedRelaxed> {
    static void describe(schemata::EntityBuilder<sch_test::rebuild_sqlite::TypedRelaxed>& e) {
        e.table("opt_typed");
        e.key("id", &sch_test::rebuild_sqlite::TypedRelaxed::id);
        e.prop("n", &sch_test::rebuild_sqlite::TypedRelaxed::n);
    }
};

template <>
struct schemata::Entity<sch_test::rebuild_sqlite::Spelled> {
    static void describe(schemata::EntityBuilder<sch_test::rebuild_sqlite::Spelled>& e) {
        using S = sch_test::rebuild_sqlite::Spelled;
        e.table("spelled");
        e.key("id", &S::id).identity();
        e.prop("price", &S::price).decimal(10, 2);
        e.prop("due", &S::due).decimal(10, 0);
        e.prop("label", &S::label).max_length(30);
        e.prop("big", &S::big);
    }
};

template <>
struct schemata::Entity<sch_test::rebuild_sqlite::SpelledRelaxed> {
    static void describe(schemata::EntityBuilder<sch_test::rebuild_sqlite::SpelledRelaxed>& e) {
        using S = sch_test::rebuild_sqlite::SpelledRelaxed;
        e.table("spelled");
        e.key("id", &S::id).identity();
        e.prop("price", &S::price).decimal(10, 2);
        e.prop("due", &S::due).decimal(10, 0);
        e.prop("label", &S::label).max_length(30);
        e.prop("big", &S::big);
    }
};

template <>
struct schemata::Entity<sch_test::rebuild_sqlite::PilotOrder> {
    static void describe(schemata::EntityBuilder<sch_test::rebuild_sqlite::PilotOrder>& e) {
        using O = sch_test::rebuild_sqlite::PilotOrder;
        e.table("pilot_orders");
        e.key("id", &O::id).identity();
        e.prop("status", &O::status).one_of({"new", "paid", "shipped"}).default_sql("'new'");
        e.prop("total", &O::total).decimal(10, 2).default_sql("0");
        e.prop("shipped_on", &O::shipped_on).decimal(10, 0);
        e.prop("paid_at", &O::paid_at).decimal(10, 0);
        e.prop("email", &O::email);
        e.prop("qty", &O::qty);
    }
};

template <>
struct schemata::Entity<sch_test::rebuild_sqlite::PilotOrderRelaxed> {
    static void describe(schemata::EntityBuilder<sch_test::rebuild_sqlite::PilotOrderRelaxed>& e) {
        using O = sch_test::rebuild_sqlite::PilotOrderRelaxed;
        e.table("pilot_orders");
        e.key("id", &O::id).identity();
        e.prop("status", &O::status).one_of({"new", "paid", "shipped"}).default_sql("'new'");
        e.prop("total", &O::total).decimal(10, 2).default_sql("0");
        e.prop("shipped_on", &O::shipped_on).decimal(10, 0);
        e.prop("paid_at", &O::paid_at).decimal(10, 0);
        e.prop("email", &O::email);
        e.prop("qty", &O::qty);
    }
};

template <>
struct schemata::Entity<sch_test::rebuild_sqlite::PilotProduct> {
    static void describe(schemata::EntityBuilder<sch_test::rebuild_sqlite::PilotProduct>& e) {
        using P = sch_test::rebuild_sqlite::PilotProduct;
        e.table("pilot_products");
        e.key("sku", &P::sku).max_length(20);
        e.prop("title", &P::title).max_length(80);
        e.prop("price", &P::price).decimal(10, 2);
    }
};

template <>
struct schemata::Entity<sch_test::rebuild_sqlite::PilotProductStamped> {
    static void describe(
        schemata::EntityBuilder<sch_test::rebuild_sqlite::PilotProductStamped>& e) {
        using P = sch_test::rebuild_sqlite::PilotProductStamped;
        e.table("pilot_products");
        e.key("sku", &P::sku).max_length(20);
        e.prop("title", &P::title).max_length(80);
        e.prop("price", &P::price).decimal(10, 2);
        e.prop("updated_at", &P::updated_at).on_update_now();
    }
};

namespace sch_test::rebuild_sqlite {

/// The message a call was refused with, or empty when it was not refused.
template <typename Call>
std::string schema_refusal(Call&& call) {
    try {
        std::forward<Call>(call)();
    } catch (const schemata::schema_error& e) {
        return e.what();
    }
    return {};
}

/// Fail naming the clause, when a refusal does not mention it.
inline void expect_named(const std::string& refusal, std::string_view clause) {
    if (refusal.find(clause) == std::string::npos) {
        ::sch_test::fail(__FILE__, __LINE__,
                         std::format("the refusal does not name {}:\n{}", clause,
                                     refusal.empty() ? "(nothing was refused)" : refusal));
    }
}

inline Model item_model(bool relaxed) {
    Model m;
    m.add<ItemParent>();
    if (relaxed) {
        m.add<ItemRelaxed>();
    } else {
        m.add<ItemStrict>();
    }
    return m;
}

inline Model pilot_model(bool relax_total, bool stamp_products) {
    Model m;
    if (relax_total) {
        m.add<PilotOrderRelaxed>();
    } else {
        m.add<PilotOrder>();
    }
    if (stamp_products) {
        m.add<PilotProductStamped>();
    } else {
        m.add<PilotProduct>();
    }
    return m;
}

inline void a_widening_rebuild_that_would_lose_what_the_model_cannot_declare_is_refused(
    const OpenFn& open) {
    // A hand-made table with exactly the model's columns, and five things the
    // model has no words for. Making `qty` nullable is widening, and the
    // rebuild it takes regenerated CREATE TABLE from the model: both CHECKs,
    // the UNIQUE, the generated column and DEFERRABLE were gone after a run
    // with no opt-in, and verify_schema() then said clean.
    auto db = open();
    exec(*db, "CREATE TABLE uo_parent (id INTEGER PRIMARY KEY AUTOINCREMENT)");
    exec(*db, "CREATE TABLE uo_item (\n"
              "  id INTEGER PRIMARY KEY AUTOINCREMENT,\n"
              "  parent_id INTEGER,\n"
              "  price REAL NOT NULL CHECK (price >= 0),\n"
              "  qty INTEGER NOT NULL,\n"
              "  a VARCHAR(20),\n"
              "  b VARCHAR(20),\n"
              "  total REAL GENERATED ALWAYS AS (price * qty) VIRTUAL,\n"
              "  FOREIGN KEY (parent_id) REFERENCES uo_parent (id) DEFERRABLE INITIALLY DEFERRED,\n"
              "  UNIQUE (a, b),\n"
              "  CHECK (qty < 1000)\n"
              ")");
    exec(*db, "INSERT INTO uo_parent (id) VALUES (1)");
    exec(*db, "INSERT INTO uo_item (parent_id, price, qty, a, b) VALUES (1, 1.5, 2, 'x', 'y')");

    CHECK(schemata::verify_schema(*db, item_model(false)).empty());

    const auto refusal =
        schema_refusal([&] { (void)schemata::ensure_schema(*db, item_model(true)); });
    expect_named(refusal, "CHECK (price >= 0)");
    expect_named(refusal, "CHECK (qty < 1000)");
    expect_named(refusal, "UNIQUE (a, b)");
    expect_named(refusal, "'total'");
    expect_named(refusal, "DEFERRABLE");

    // Refused before anything ran: the constraints still refuse what they did.
    CHECK_THROWS_AS(exec(*db, "INSERT INTO uo_item (parent_id, price, qty, a, b) "
                              "VALUES (1, -1, 1, 'n', 'p')"),
                    schemata::constraint_violation);
    CHECK_EQ(scalar(*db, "SELECT total FROM uo_item WHERE a = 'x'"), std::int64_t{3});

    // With the opt-in it goes ahead, as any destructive change does.
    CHECK_NOTHROW(schemata::ensure_schema(*db, item_model(true),
                                          schemata::DiffOptions{.allow_destructive = true}));
    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM pragma_table_xinfo('uo_item') "
                         "WHERE name = 'total'"),
             std::int64_t{0});
    CHECK(schemata::verify_schema(*db, item_model(true)).empty());
}

inline void a_rebuild_that_would_lose_a_table_option_is_refused(const OpenFn& open) {
    // WITHOUT ROWID and STRICT live after the closing parenthesis, where the
    // regenerated statement has nothing. Losing the first changes how every
    // row is stored and what the old application's queries cost; losing the
    // second stops the table refusing text in an INTEGER column.
    auto db = open();
    exec(*db, "CREATE TABLE opt_unrowed (id INTEGER NOT NULL PRIMARY KEY, n INTEGER NOT NULL) "
              "WITHOUT ROWID");

    Model unrowed;
    unrowed.add<Unrowed>();
    CHECK(schemata::verify_schema(*db, unrowed).empty());

    Model unrowed_relaxed;
    unrowed_relaxed.add<UnrowedRelaxed>();
    expect_named(schema_refusal([&] { (void)schemata::ensure_schema(*db, unrowed_relaxed); }),
                 "WITHOUT ROWID");
    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM sqlite_master WHERE name = 'opt_unrowed' "
                         "AND sql LIKE '%WITHOUT ROWID%'"),
             std::int64_t{1});

    // STRICT arrived in 3.37.
    if (schemata::parse_server_version(db->server_version()) <
        schemata::ServerVersion{3, 37, 0}) {
        return;
    }
    exec(*db, "CREATE TABLE opt_typed (id INTEGER NOT NULL PRIMARY KEY, n INTEGER NOT NULL) STRICT");

    Model typed;
    typed.add<Unrowed>().add<Typed>();
    CHECK(schemata::verify_schema(*db, typed).empty());

    Model typed_relaxed;
    typed_relaxed.add<Unrowed>().add<TypedRelaxed>();
    expect_named(schema_refusal([&] { (void)schemata::ensure_schema(*db, typed_relaxed); }),
                 "STRICT");
    CHECK_THROWS_AS(exec(*db, "INSERT INTO opt_typed (id, n) VALUES (1, 'text')"),
                    schemata::database_error);
}

inline void a_rebuild_keeps_a_declared_type_the_model_spells_differently(const OpenFn& open) {
    // SQLite keeps the declared type as written, and other readers go by it:
    // Python's PARSE_DECLTYPES turns DATE and TIMESTAMP into date objects. A
    // rebuild rewrote NUMERIC(10,2) as DECIMAL(10,2), DATE as DECIMAL(10,0) and
    // NVARCHAR(30) as VARCHAR(30) -- the same affinity, a different column to
    // everything that reads the declaration.
    auto db = open();
    exec(*db, "CREATE TABLE spelled (\n"
              "  id INTEGER PRIMARY KEY AUTOINCREMENT,\n"
              "  price NUMERIC(10,2) NOT NULL,\n"
              "  due DATE,\n"
              "  label NVARCHAR(30) NOT NULL,\n"
              "  big BIGINT NOT NULL\n"
              ")");
    exec(*db, "INSERT INTO spelled (price, due, label, big) VALUES (1.25, '2024-04-20', 'a', 7)");

    Model strict;
    strict.add<Spelled>();
    CHECK(schemata::verify_schema(*db, strict).empty());

    Model relaxed;
    relaxed.add<SpelledRelaxed>();
    CHECK_NOTHROW(schemata::ensure_schema(*db, relaxed));
    CHECK_EQ(scalar(*db, "SELECT \"notnull\" FROM pragma_table_info('spelled') "
                         "WHERE name = 'label'"),
             std::int64_t{0});

    CHECK_EQ(text(*db, "SELECT type FROM pragma_table_info('spelled') WHERE name = 'price'"),
             std::string("NUMERIC(10,2)"));
    CHECK_EQ(text(*db, "SELECT type FROM pragma_table_info('spelled') WHERE name = 'due'"),
             std::string("DATE"));
    CHECK_EQ(text(*db, "SELECT type FROM pragma_table_info('spelled') WHERE name = 'label'"),
             std::string("NVARCHAR(30)"));
    CHECK_EQ(text(*db, "SELECT type FROM pragma_table_info('spelled') WHERE name = 'big'"),
             std::string("BIGINT"));
    CHECK_EQ(text(*db, "SELECT due FROM spelled"), std::string("2024-04-20"));

    CHECK(schemata::verify_schema(*db, relaxed).empty());
    CHECK_EQ(schemata::ensure_schema(*db, relaxed, schemata::DiffOptions{.ignore_fingerprint = true})
                 .applied,
             std::size_t{0});
}

inline void a_rebuild_keeps_the_order_and_collation_of_an_index_the_model_declares(
    const OpenFn& open) {
    // pragma_index_list says nothing of either, so an index the model owns by
    // name and columns reads as matching -- and the rebuild regenerated it
    // ascending and BINARY.
    auto db = open();
    schemata::ensure_schema(*db, strict_model());
    seed_widgets(*db);
    exec(*db, "DROP INDEX IX_widgets_label");
    exec(*db, "CREATE INDEX IX_widgets_label ON widgets (label COLLATE NOCASE DESC)");
    CHECK(schemata::verify_schema(*db, strict_model()).empty());

    CHECK_NOTHROW(schemata::ensure_schema(*db, relaxed_model()));

    CHECK_EQ(scalar(*db, "SELECT \"desc\" FROM pragma_index_xinfo('IX_widgets_label') "
                         "WHERE key = 1 AND cid >= 0"),
             std::int64_t{1});
    CHECK_EQ(text(*db, "SELECT coll FROM pragma_index_xinfo('IX_widgets_label') "
                       "WHERE key = 1 AND cid >= 0"),
             std::string("NOCASE"));
    CHECK(schemata::verify_schema(*db, relaxed_model()).empty());
}

inline void an_adopted_database_verifies_clean_and_names_what_a_rebuild_would_lose(
    const OpenFn& open) {
    // The pilot's shape: tables an application's own DDL made, holding what
    // such tables hold -- an enumeration CHECK and a CHECK of its own, an
    // inline UNIQUE, a generated column, NUMERIC, DATE and TIMESTAMP, an
    // expression index, a rowid key without AUTOINCREMENT, and a WITHOUT ROWID
    // table. A model matching it has to attest clean; the first widening
    // change has to stop and say what the rebuild would take with it; and a
    // maintained timestamp has to work on the WITHOUT ROWID table.
    auto db = open();
    exec(*db, "CREATE TABLE pilot_orders (\n"
              "  id INTEGER PRIMARY KEY,\n"
              "  status TEXT NOT NULL DEFAULT 'new' CHECK (status IN ('new', 'paid', 'shipped')),\n"
              "  total NUMERIC(10,2) NOT NULL DEFAULT 0,\n"
              "  shipped_on DATE,\n"
              "  paid_at TIMESTAMP,\n"
              "  email TEXT UNIQUE,\n"
              "  qty INTEGER NOT NULL CHECK (qty > 0),\n"
              "  email_domain TEXT GENERATED ALWAYS AS "
              "(lower(substr(email, instr(email, '@') + 1))) VIRTUAL\n"
              ")");
    exec(*db, "CREATE INDEX ix_pilot_orders_email_lower ON pilot_orders (lower(email))");
    exec(*db, "CREATE TABLE pilot_products (\n"
              "  sku TEXT PRIMARY KEY,\n"
              "  title TEXT NOT NULL,\n"
              "  price NUMERIC(10,2) NOT NULL\n"
              ") WITHOUT ROWID");
    exec(*db, "INSERT INTO pilot_orders (id, status, total, shipped_on, paid_at, email, qty) "
              "VALUES (1, 'paid', 12.5, NULL, '2024-03-25 12:00:00', 'ann@example.com', 2), "
              "(2, 'shipped', 7.25, '2024-04-20', '2024-04-19 09:30:00', 'bob@example.org', 1)");
    exec(*db, "INSERT INTO pilot_products (sku, title, price) "
              "VALUES ('SKU-1', 'first', 19.99), ('SKU-2', 'second', 5)");

    const auto drift = schemata::verify_schema(*db, pilot_model(false, false));
    if (!drift.empty()) {
        ::sch_test::fail(__FILE__, __LINE__,
                         "the adopted tables do not verify clean:\n" + drift.report());
    }
    CHECK_EQ(schemata::ensure_schema(*db, pilot_model(false, false)).applied, std::size_t{0});

    // Relaxing `total` is widening, and takes a rebuild.
    const auto refusal =
        schema_refusal([&] { (void)schemata::ensure_schema(*db, pilot_model(true, false)); });
    expect_named(refusal, "CHECK (qty > 0)");
    expect_named(refusal, "UNIQUE (email)");
    expect_named(refusal, "'email_domain'");
    expect_named(refusal, "ix_pilot_orders_email_lower");
    // The enumeration is the model's own, and would come back with it.
    CHECK(refusal.find("status IN") == std::string::npos);

    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM pilot_orders WHERE email_domain = 'example.org'"),
             std::int64_t{1});
    CHECK_THROWS_AS(exec(*db, "INSERT INTO pilot_orders (id, email, qty) "
                              "VALUES (3, 'ann@example.com', 1)"),
                    schemata::constraint_violation);

    // A maintained timestamp on the WITHOUT ROWID table: a column and its
    // trigger, both additive, and an UPDATE by anyone still works.
    CHECK_NOTHROW(schemata::ensure_schema(*db, pilot_model(false, true)));
    CHECK_NOTHROW(exec(*db, "UPDATE pilot_products SET title = 'renamed' WHERE sku = 'SKU-1'"));
    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM pilot_products WHERE updated_at IS NOT NULL"),
             std::int64_t{1});
    CHECK(schemata::verify_schema(*db, pilot_model(false, true)).empty());
}

} // namespace sch_test::rebuild_sqlite
