#pragma once

// Collations, against a live engine.
//
// Two claims are being checked, and they pull in opposite directions.
//
// A collation the model *declares* has to reach the database, be read back as
// the same thing, and then stop producing drift -- the ordinary round trip.
//
// A collation the model says *nothing* about has to survive. That one is the
// reason any of this exists: `MODIFY COLUMN` resets a column to the table
// default whenever the statement omits the collation, and the SQLite rebuild
// regenerates `CREATE TABLE` from the model. So a value Schemata does not
// carry is a value the next unrelated change silently destroys, and no test
// of the first claim would ever notice.

#include "harness.h"

#include <cstddef>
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

namespace sch_test::collation_roundtrip {

using schemata::Dialect;
using schemata::Model;

using OpenFn = std::function<std::unique_ptr<schemata::driver::Connection>()>;

/// One column per intent, plus one the model deliberately does not speak for.
struct Account {
    std::int32_t id = 0;

    std::string name;   // compared case-insensitively
    std::string token;  // compared exactly -- a hash, where case is meaning
    std::string note;   // nothing declared
};

/// A table with no collation anywhere in its model, used to prove that a
/// collation set outside Schemata survives a change made through it.
struct Kept {
    std::int32_t id = 0;
    std::string  note;
};

/// The same table with `note` made nullable -- a widening the MySQL family
/// applies with a MODIFY and SQLite cannot apply at all, so one change drives
/// both paths through the emitter.
///
/// Deliberately a change to the collated column itself, because that is where
/// the two engines' blast radii differ: a MySQL MODIFY resets the collation
/// of the column it names, and a SQLite rebuild resets every column in the
/// table.
///
/// Not a length change. SQLite does not enforce a declared length, so the
/// differ rightly reports nothing at all and the test would prove nothing.
struct KeptWide {
    std::int32_t               id = 0;
    std::optional<std::string> note;
};

} // namespace sch_test::collation_roundtrip

template <>
struct schemata::Entity<sch_test::collation_roundtrip::Account> {
    static void describe(schemata::EntityBuilder<sch_test::collation_roundtrip::Account>& e) {
        using T = sch_test::collation_roundtrip::Account;
        e.table("accounts");
        e.key("id", &T::id).identity();
        e.prop("name", &T::name).max_length(40).collation("ci");
        e.prop("token", &T::token).max_length(64).collation("bin");
        e.prop("note", &T::note).max_length(40);
    }
};

template <>
struct schemata::Entity<sch_test::collation_roundtrip::Kept> {
    static void describe(schemata::EntityBuilder<sch_test::collation_roundtrip::Kept>& e) {
        using T = sch_test::collation_roundtrip::Kept;
        e.table("kept");
        e.key("id", &T::id).identity();
        e.prop("note", &T::note).max_length(40);
    }
};

template <>
struct schemata::Entity<sch_test::collation_roundtrip::KeptWide> {
    static void describe(schemata::EntityBuilder<sch_test::collation_roundtrip::KeptWide>& e) {
        using T = sch_test::collation_roundtrip::KeptWide;
        e.table("kept");
        e.key("id", &T::id).identity();
        e.prop("note", &T::note).max_length(40);
    }
};

namespace sch_test::collation_roundtrip {

/// The claim this test suite makes on the implementer's behalf.
///
/// `utf8mb4_general_ci` rather than `utf8mb4_0900_ai_ci` for MariaDB, which
/// does not have the latter at any version -- which is the whole reason the
/// mapping is declared per engine rather than assumed.
inline Model account_model() {
    Model m;
    m.add<Account>();
    m.collation("ci", Dialect::mysql, "utf8mb4_0900_ai_ci")
        .collation("ci", Dialect::mariadb, "utf8mb4_general_ci")
        .collation("ci", Dialect::sqlite, "NOCASE")
        .collation("bin", Dialect::mysql, "utf8mb4_bin")
        .collation("bin", Dialect::mariadb, "utf8mb4_bin")
        .collation("bin", Dialect::sqlite, "BINARY");
    return m;
}

inline Model kept_model() {
    Model m;
    m.add<Kept>();
    return m;
}

inline Model kept_wide_model() {
    Model m;
    m.add<KeptWide>();
    return m;
}

/// What this engine is expected to call an alias, for the assertions below.
inline std::string expected(std::string_view alias, Dialect dialect) {
    const Model model = account_model();
    const auto* name  = model.collations().find(alias, dialect);
    return name != nullptr ? *name : std::string{};
}

/// A collation that is not the default, so preserving it is observable.
///
/// BINARY would be useless on SQLite: it is what a column with no COLLATE
/// clause already has, so a test that lost it would still pass.
inline std::string_view hand_set(Dialect dialect) {
    return dialect == Dialect::sqlite ? "NOCASE" : "utf8mb4_bin";
}

inline std::string collation_of(schemata::driver::Connection& db, std::string_view table,
                                std::string_view column) {
    const auto  snapshot = schemata::read_schema(db);
    const auto* found    = snapshot.find(table);
    if (found == nullptr) {
        return "<no table>";
    }
    const auto* col = found->find_column(column);
    return col != nullptr ? col->collation : std::string{"<no column>"};
}

// ---------------------------------------------------------------------------

inline void a_declared_collation_reaches_the_database(const OpenFn& open) {
    auto db = open();
    schemata::ensure_schema(*db, account_model());

    const auto dialect = db->dialect();
    CHECK_EQ(collation_of(*db, "accounts", "name"), expected("ci", dialect));
    CHECK_EQ(collation_of(*db, "accounts", "token"), expected("bin", dialect));
}

inline void a_column_that_declares_nothing_gets_the_default(const OpenFn& open) {
    // Not an accident of emission: a column the model does not speak for is
    // left to the engine, and only then can "says nothing" mean "do not
    // change" rather than "set it to the default".
    auto db = open();
    schemata::ensure_schema(*db, account_model());

    const auto note = collation_of(*db, "accounts", "note");
    if (db->dialect() == Dialect::sqlite) {
        CHECK(note.empty());  // no COLLATE clause at all
    } else {
        // Whatever the table default is -- utf8mb4's, since that is the
        // charset every table Schemata creates declares.
        CHECK(!note.empty());
        CHECK(note != expected("bin", db->dialect()));
    }
}

inline void the_collated_schema_does_not_drift(const OpenFn& open) {
    // The one that matters. A collation the writer emits and the reader
    // normalises differently is phantom drift, and on SQLite it is phantom
    // drift with a whole-table rebuild behind it.
    auto db = open();
    schemata::ensure_schema(*db, account_model());

    CHECK(schemata::verify_schema(*db, account_model()).empty());

    const auto second = schemata::ensure_schema(*db, account_model());
    CHECK_EQ(second.applied, std::size_t{0});
}

inline void a_collation_this_model_does_not_map_is_refused(const OpenFn& open) {
    // The loud gap. Falling back to the engine's default here would be
    // Schemata deciding that NOCASE is close enough to utf8mb4_0900_ai_ci --
    // true for ASCII, false for everything else, and not a claim a library
    // can make about someone else's data.
    Model m;
    m.add<Account>();
    m.collation("ci", Dialect::mysql, "utf8mb4_0900_ai_ci");  // and nothing else

    auto db = open();

    // 'bin' is unmapped on every engine, and 'ci' on two of the three.
    CHECK(!m.validate(db->dialect()).empty());

    bool refused = false;
    try {
        schemata::ensure_schema(*db, m);
    } catch (const schemata::schema_error&) {
        refused = true;
    }
    CHECK(refused);
}

inline void an_unrelated_change_keeps_a_collation_the_model_never_knew(const OpenFn& open) {
    // The defect this whole feature exists to fix, reproduced end to end.
    //
    // A column is collated outside Schemata -- by a DBA, by an earlier tool,
    // by a migration written before any of this. The model says nothing about
    // it and never will. Then something else about the table changes, and the
    // statement that carries out that change rewrites the column.
    auto       db      = open();
    const auto dialect = db->dialect();
    const auto hand    = std::string{hand_set(dialect)};

    if (dialect == Dialect::sqlite) {
        // No ALTER to reach for, so the table arrives already collated --
        // which is the realistic shape of it anyway.
        db->execute(
            "CREATE TABLE \"kept\" (\n"
            "  \"id\" INTEGER PRIMARY KEY AUTOINCREMENT,\n"
            "  \"note\" VARCHAR(40) COLLATE NOCASE NOT NULL\n"
            ")");
    } else {
        schemata::ensure_schema(*db, kept_model());
        db->execute("ALTER TABLE kept MODIFY COLUMN note VARCHAR(40) "
                    "COLLATE utf8mb4_bin NOT NULL");
    }

    CHECK_EQ(collation_of(*db, "kept", "note"), hand);

    // Silence is not drift. A model that does not speak for a collation must
    // not propose changing one, or every existing schema would start
    // rebuilding itself the day collations shipped.
    CHECK(schemata::verify_schema(*db, kept_model()).empty());

    // Now the change: the column becomes nullable. A MODIFY on the MySQL
    // family, a twelve-step rebuild on SQLite -- two entirely different paths
    // into the same emitter, and both used to lose the collation.
    const auto widened = schemata::ensure_schema(*db, kept_wide_model());
    CHECK(widened.applied > 0);

    CHECK_EQ(collation_of(*db, "kept", "note"), hand);
    CHECK(schemata::verify_schema(*db, kept_wide_model()).empty());
}

inline void changing_a_declared_collation_moves_the_column(const OpenFn& open) {
    // Re-collating changes what equality and ordering mean, and every index
    // over the column is rebuilt. On MySQL and MariaDB a move within the
    // character set changes no value, and with no unique index over the
    // column to refuse rows it is additive: made without being asked. SQLite
    // rebuilds the table to do it, and a rebuild that changes a column is
    // destructive -- reported, and not applied without being asked.
    auto db = open();
    schemata::ensure_schema(*db, account_model());
    db->execute("INSERT INTO accounts (name, token, note) VALUES ('Ann', 'x', 'n')");

    Model changed;
    changed.add<Account>();
    changed.collation("ci", Dialect::mysql, "utf8mb4_bin")
        .collation("ci", Dialect::mariadb, "utf8mb4_bin")
        .collation("ci", Dialect::sqlite, "BINARY")
        .collation("bin", Dialect::mysql, "utf8mb4_bin")
        .collation("bin", Dialect::mariadb, "utf8mb4_bin")
        .collation("bin", Dialect::sqlite, "BINARY");

    const auto drift = schemata::verify_schema(*db, changed);
    CHECK(!drift.empty());

    // And the report says what changed, rather than "text -> text".
    CHECK(drift.report().find("collation") != std::string::npos);

    if (db->dialect() == Dialect::sqlite) {
        CHECK(drift.has_destructive());
        bool refused = false;
        try {
            schemata::ensure_schema(*db, changed);
        } catch (const schemata::schema_error&) {
            refused = true;
        }
        CHECK(refused);

        // Still what it was: a refused diff applies nothing at all.
        CHECK_EQ(collation_of(*db, "accounts", "name"), expected("ci", db->dialect()));
        return;
    }

    CHECK(!drift.has_destructive());
    CHECK_NOTHROW(schemata::ensure_schema(*db, changed));
    CHECK_EQ(collation_of(*db, "accounts", "name"), std::string("utf8mb4_bin"));
    CHECK(schemata::verify_schema(*db, changed).empty());
}

} // namespace sch_test::collation_roundtrip
