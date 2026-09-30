// A model's default collation, without a server.
//
// Every table is created DEFAULT CHARSET=utf8mb4 on the MySQL family, and a
// table that names its character set takes that set's default collation, not
// the database's. So a database made COLLATE utf8mb4_0900_bin still got
// utf8mb4_0900_ai_ci tables from ensure_schema(). The model's default is what
// reaches them; the MySQL and MariaDB suites prove it against a server.

#include "harness.h"

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <schemata/core/error.h>
#include <schemata/model/entity.h>
#include <schemata/schema/differ.h>
#include <schemata/schema/snapshot.h>
#include <schemata/sql/ddl.h>

using namespace schemata;

namespace {

struct DcAccount {
    std::int64_t id{};
    std::string  name;
};

struct DcNote {
    std::int64_t id{};
    std::string  title;
    std::string  code;
    std::string  kind;
    std::int32_t level{};
};

} // namespace

template <>
struct schemata::Entity<DcAccount> {
    static void describe(EntityBuilder<DcAccount>& e) {
        e.table("dc_accounts");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, name).max_length(20);
    }
};

template <>
struct schemata::Entity<DcNote> {
    static void describe(EntityBuilder<DcNote>& e) {
        e.table("dc_notes");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, title).max_length(40);
        SCH_PROP(e, code).max_length(8).collation("ci");
        SCH_PROP(e, kind).one_of({"a", "b"});
        SCH_PROP(e, level);
    }
};

namespace {

Model binary_model() {
    Model m;
    m.add<DcAccount>();
    m.collation("bin", Dialect::mysql, "utf8mb4_0900_bin")
        .collation("bin", Dialect::mariadb, "utf8mb4_bin")
        .default_collation("bin");
    return m;
}

std::string create_statement(const Model& m, Dialect dialect) {
    const auto diff = diff_schema(m, SchemaSnapshot{}, dialect);
    for (const auto& op : diff.operations) {
        if (op.kind == OperationKind::create_table) {
            return op.statements.front();
        }
    }
    return {};
}

bool mentions(const std::vector<std::string>& problems, std::string_view text) {
    return std::any_of(problems.begin(), problems.end(), [&](const std::string& p) {
        return p.find(text) != std::string::npos;
    });
}

} // namespace

TEST(core, a_default_collation_reaches_the_tables_a_model_creates) {
    const auto m = binary_model();
    CHECK(m.validate(Dialect::mysql).empty());
    CHECK(m.validate(Dialect::mariadb).empty());
    CHECK(m.validate(Dialect::sqlite).empty());  // no table default there, so no mapping needed

    CHECK(create_statement(m, Dialect::mysql)
              .ends_with("DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_0900_bin"));
    CHECK(create_statement(m, Dialect::mariadb)
              .ends_with("DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_bin"));
    CHECK(create_statement(m, Dialect::sqlite).find("COLLATE") == std::string::npos);

    Model plain;
    plain.add<DcAccount>();
    CHECK(create_statement(plain, Dialect::mysql).ends_with("DEFAULT CHARSET=utf8mb4"));
}

TEST(core, a_default_collation_is_part_of_the_fingerprint_only_when_set) {
    Model plain;
    plain.add<DcAccount>();
    Model mapped;
    mapped.add<DcAccount>();
    mapped.collation("bin", Dialect::mysql, "utf8mb4_0900_bin")
        .collation("bin", Dialect::mariadb, "utf8mb4_bin");

    // The mapping alone moves it, as it always has; the default moves it again.
    CHECK(plain.fingerprint() != mapped.fingerprint());
    CHECK(mapped.fingerprint() != binary_model().fingerprint());
    CHECK(binary_model().fingerprint() == binary_model().fingerprint());
}

TEST(core, a_default_collation_the_servers_cannot_take_is_refused) {
    Model unmapped;
    unmapped.add<DcAccount>();
    unmapped.collation("bin", Dialect::mysql, "utf8mb4_0900_bin").default_collation("bin");
    CHECK(unmapped.validate(Dialect::mysql).empty());
    CHECK(mentions(unmapped.validate(Dialect::mariadb), "not mapped for mariadb"));

    Model latin;
    latin.add<DcAccount>();
    latin.collation("l", Dialect::mysql, "latin1_bin").default_collation("l");
    CHECK(mentions(latin.validate(Dialect::mysql), "not a utf8mb4 collation"));
}

namespace {

/// `dc_notes` as a server holds it after rc.11 healed its table default: the
/// table under the model's, every text column still under `was`.
SchemaSnapshot healed_table_only(Dialect dialect, std::string_view table_default,
                                 const std::string& was) {
    SnapshotTable live;
    live.name      = "dc_notes";
    live.collation = std::string(table_default);
    const auto column = [&](std::string name, ColumnType type, std::string collation) {
        SnapshotColumn c;
        c.name      = std::move(name);
        c.type      = type;
        c.collation = std::move(collation);
        return c;
    };
    auto id        = column("id", ColumnType::int64, "");
    id.primary_key = true;
    id.identity    = true;
    live.columns.push_back(id);
    auto title       = column("title", ColumnType::text, was);
    title.max_length = 40;
    live.columns.push_back(title);
    auto code       = column("code", ColumnType::text, "utf8mb4_0900_ai_ci");
    code.max_length = 8;
    live.columns.push_back(code);
    auto kind    = column("kind", ColumnType::text, was);
    kind.allowed = {"a", "b"};
    live.columns.push_back(kind);
    live.columns.push_back(column("level", ColumnType::int32, ""));

    SchemaSnapshot snapshot;
    snapshot.dialect = dialect;
    snapshot.tables  = {live};
    return snapshot;
}

Model notes_model(bool with_default) {
    Model m;
    m.add<DcNote>();
    m.collation("bin", Dialect::mysql, "utf8mb4_0900_bin")
        .collation("bin", Dialect::mariadb, "utf8mb4_bin")
        .collation("ci", Dialect::mysql, "utf8mb4_0900_ai_ci")
        .collation("ci", Dialect::mariadb, "utf8mb4_0900_ai_ci")
        .collation("ci", Dialect::sqlite, "NOCASE");
    if (with_default) {
        m.default_collation("bin");
    }
    return m;
}

} // namespace

// The pilot's R30. A column that names no collation is held to the model's
// default: one created under the old default is drift, moved by the MODIFY a
// declared collation change is moved by, and reported as re-collating it. A
// column that names its own keeps it; one that carries none is not compared.
// A move within the character set changes no value, so where no unique index
// covers the column it is additive.
TEST(core, a_column_under_an_old_default_is_moved_onto_the_models) {
    const auto m = notes_model(true);
    const auto diff =
        diff_schema(m, healed_table_only(Dialect::mysql, "utf8mb4_0900_bin",
                                         "utf8mb4_0900_ai_ci"),
                    Dialect::mysql);

    std::vector<std::string> moved;
    for (const auto& op : diff.operations) {
        CHECK(op.kind == OperationKind::alter_column);
        CHECK(op.severity == Severity::additive);
        CHECK(op.probes.empty());
        CHECK(op.description.find("collation utf8mb4_0900_ai_ci -> utf8mb4_0900_bin, "
                                  "rebuilding every index over it") != std::string::npos);
        CHECK_EQ(op.statements.size(), std::size_t{1});
        if (!op.statements.empty()) {
            CHECK(op.statements.front().starts_with("ALTER TABLE `dc_notes` MODIFY COLUMN"));
            CHECK(op.statements.front().find("COLLATE utf8mb4_0900_bin") != std::string::npos);
        }
        moved.push_back(op.object);
    }
    CHECK(moved == (std::vector<std::string>{"title", "kind"}));

    // Once they are there, nothing.
    auto settled = healed_table_only(Dialect::mysql, "utf8mb4_0900_bin", "utf8mb4_0900_bin");
    CHECK(diff_schema(m, settled, Dialect::mysql).empty());

    // With the table default still old as well, both run: the default first.
    const auto both =
        diff_schema(m, healed_table_only(Dialect::mysql, "utf8mb4_0900_ai_ci",
                                         "utf8mb4_0900_ai_ci"),
                    Dialect::mysql);
    CHECK_EQ(both.operations.size(), std::size_t{3});
    if (both.operations.size() == 3) {
        CHECK(both.operations[0].kind == OperationKind::alter_table_collation);
        CHECK(both.operations[1].kind == OperationKind::alter_column);
        CHECK(both.operations[2].kind == OperationKind::alter_column);
    }

    // MariaDB, under its own name for the default.
    CHECK_EQ(diff_schema(m, healed_table_only(Dialect::mariadb, "utf8mb4_bin",
                                              "utf8mb4_uca1400_ai_ci"),
                         Dialect::mariadb)
                 .operations.size(),
             std::size_t{2});
}

TEST(core, without_a_model_default_a_column_that_names_no_collation_is_not_compared) {
    const auto m = notes_model(false);
    CHECK(diff_schema(m, healed_table_only(Dialect::mysql, "utf8mb4_0900_ai_ci",
                                           "utf8mb4_general_ci"),
                      Dialect::mysql)
              .empty());

    // SQLite has no table default, and is not held to one.
    SchemaSnapshot sqlite = healed_table_only(Dialect::sqlite, "", "");
    sqlite.tables.front().columns[2].collation = "NOCASE";
    for (auto& column : sqlite.tables.front().columns) {
        if (column.name == "kind") {
            column.allowed.clear();  // SQLite keeps the values in a CHECK
        }
    }
    const auto on_sqlite = diff_schema(notes_model(true), sqlite, Dialect::sqlite);
    for (const auto& op : on_sqlite.operations) {
        CHECK(op.description.find("collation") == std::string::npos);
    }
}

TEST(core, a_new_table_or_column_takes_the_default_from_its_table) {
    // Spelled as before: no COLLATE on a column that names none, the default
    // on the table.
    const auto create = create_statement(notes_model(true), Dialect::mysql);
    CHECK(create.find("`title` VARCHAR(40) NOT NULL") != std::string::npos);
    CHECK(create.find("`code` VARCHAR(8) COLLATE utf8mb4_0900_ai_ci") != std::string::npos);
    CHECK(create.ends_with("COLLATE=utf8mb4_0900_bin"));

    auto snapshot = healed_table_only(Dialect::mysql, "utf8mb4_0900_bin", "utf8mb4_0900_bin");
    auto& columns = snapshot.tables.front().columns;
    columns.erase(columns.begin() + 1);  // title
    const auto diff = diff_schema(notes_model(true), snapshot, Dialect::mysql);
    CHECK_EQ(diff.operations.size(), std::size_t{1});
    if (!diff.operations.empty()) {
        CHECK(diff.operations.front().kind == OperationKind::add_column);
        CHECK(diff.operations.front().statements.front().find("COLLATE") == std::string::npos);
    }
}

TEST(core, a_collation_move_out_of_another_character_set_says_so) {
    // A collation names its character set, so a column moved from latin1 onto
    // the model's utf8mb4 default is converted as well as re-collated, and the
    // report says both. A move within utf8mb4 says nothing of the set.
    const auto diff = diff_schema(
        notes_model(true),
        healed_table_only(Dialect::mysql, "utf8mb4_0900_bin", "latin1_swedish_ci"),
        Dialect::mysql);
    CHECK_EQ(diff.operations.size(), std::size_t{2});
    for (const auto& op : diff.operations) {
        CHECK(op.description.find("collation latin1_swedish_ci -> utf8mb4_0900_bin and "
                                  "character set latin1 -> utf8mb4, rebuilding every index "
                                  "over it") != std::string::npos);
    }

    const auto within = diff_schema(
        notes_model(true),
        healed_table_only(Dialect::mysql, "utf8mb4_0900_bin", "utf8mb4_0900_ai_ci"),
        Dialect::mysql);
    for (const auto& op : within.operations) {
        CHECK(op.description.find("character set") == std::string::npos);
    }
}

TEST(core, a_collation_move_under_a_unique_index_asks_the_table_first) {
    // Two values the old collation kept apart can be one under the new, and
    // a unique index then refuses the MODIFY. So a move under one is
    // destructive until the table says no two rows collide: one question per
    // index, grouping its columns as they will compare.
    auto snapshot =
        healed_table_only(Dialect::mysql, "utf8mb4_0900_bin", "utf8mb4_0900_ai_ci");
    auto& live = snapshot.tables.front();
    const auto index = [](std::string name, std::vector<std::string> columns, bool unique) {
        SnapshotIndex made;
        made.name    = std::move(name);
        made.columns = std::move(columns);
        made.unique  = unique;
        return made;
    };
    live.indexes.push_back(index("UX_title_level", {"title", "level"}, true));
    live.indexes.push_back(index("IX_kind", {"kind"}, false));

    // The model declares neither index, so both are proposed for dropping as
    // well; only the moves are looked at here.
    const auto  diff  = diff_schema(notes_model(true), snapshot, Dialect::mysql);
    std::size_t moves = 0;
    for (const auto& op : diff.operations) {
        if (op.kind != OperationKind::alter_column) {
            continue;
        }
        ++moves;
        if (op.object == "title") {
            CHECK(op.severity == Severity::destructive);
            CHECK(op.severity_when_clean == Severity::additive);
            CHECK_EQ(op.probes.size(), std::size_t{1});
            if (!op.probes.empty()) {
                const auto& sql = op.probes.front().count_sql;
                CHECK(sql.find("GROUP BY `title` COLLATE utf8mb4_0900_bin, `level` HAVING "
                               "COUNT(*) > 1") != std::string::npos);
                CHECK(sql.find("`title` IS NOT NULL AND `level` IS NOT NULL") !=
                      std::string::npos);
                CHECK(op.probes.front().breaks.find("unique index 'UX_title_level'") !=
                      std::string::npos);
            }
        } else {
            // An ordinary index is rebuilt and refuses nothing.
            CHECK_EQ(op.object, std::string("kind"));
            CHECK(op.severity == Severity::additive);
            CHECK(op.probes.empty());
        }
    }
    CHECK_EQ(moves, std::size_t{2});

    // A move out of another character set converts every value, and is
    // destructive whatever covers it, with nothing to ask.
    const auto converted = diff_schema(
        notes_model(true),
        healed_table_only(Dialect::mysql, "utf8mb4_0900_bin", "latin1_swedish_ci"),
        Dialect::mysql);
    for (const auto& op : converted.operations) {
        CHECK(op.severity == Severity::destructive);
        CHECK(op.probes.empty());
    }
}
