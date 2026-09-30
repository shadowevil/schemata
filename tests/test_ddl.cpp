#include "harness.h"
#include "sample_model.h"

#include <schemata/core/error.h>
#include <schemata/sql/ddl.h>
#include <schemata/schema/snapshot.h>
#include <schemata/schema/differ.h>

#include <string>
#include <optional>
#include <utility>

using namespace schemata;
using sample::Post;
using sample::User;

namespace {

Model sample_model() {
    Model m;
    m.add<User>().add<Post>();
    return m;
}

Column make_column(std::string name, ColumnType type) {
    Column c;
    c.name = std::move(name);
    c.type = type;
    return c;
}

bool contains(std::string_view haystack, std::string_view needle) {
    return haystack.find(needle) != std::string_view::npos;
}

} // namespace

// ---------------------------------------------------------------------------
// Type rendering
// ---------------------------------------------------------------------------

TEST(core, renders_every_integer_width_on_the_mysql_family) {
    const auto sql = [](ColumnType t) {
        return column_type_sql(make_column("c", t), Dialect::mysql);
    };

    CHECK_EQ(sql(ColumnType::int8), std::string("TINYINT"));
    CHECK_EQ(sql(ColumnType::int16), std::string("SMALLINT"));
    CHECK_EQ(sql(ColumnType::int32), std::string("INT"));
    CHECK_EQ(sql(ColumnType::int64), std::string("BIGINT"));

    CHECK_EQ(sql(ColumnType::uint8), std::string("TINYINT UNSIGNED"));
    CHECK_EQ(sql(ColumnType::uint16), std::string("SMALLINT UNSIGNED"));
    CHECK_EQ(sql(ColumnType::uint32), std::string("INT UNSIGNED"));
    CHECK_EQ(sql(ColumnType::uint64), std::string("BIGINT UNSIGNED"));

    // TINYINT(1) stays reserved for the boolean, which is how both engines
    // spell one -- an int8 must not collide with it.
    CHECK_EQ(sql(ColumnType::boolean), std::string("TINYINT(1)"));
    CHECK(sql(ColumnType::int8) != sql(ColumnType::boolean));
}

TEST(core, renders_float_apart_from_double) {
    CHECK_EQ(column_type_sql(make_column("c", ColumnType::real32), Dialect::mysql),
             std::string("FLOAT"));
    CHECK_EQ(column_type_sql(make_column("c", ColumnType::real), Dialect::mysql),
             std::string("DOUBLE"));

    // SQLite has one floating type and calling it anything else would change
    // nothing about what is stored.
    CHECK_EQ(column_type_sql(make_column("c", ColumnType::real32), Dialect::sqlite),
             std::string("REAL"));
}

TEST(core, sqlite_spells_every_integer_the_same_way) {
    // SQLite derives affinity from the declared text and has exactly one
    // integer type, so writing SMALLINT here would be decoration that the
    // reader might mistake for a promise.
    for (const auto t : {ColumnType::int8, ColumnType::int16, ColumnType::int32,
                         ColumnType::int64, ColumnType::uint8, ColumnType::uint16,
                         ColumnType::uint32, ColumnType::uint64}) {
        CHECK_EQ(column_type_sql(make_column("c", t), Dialect::sqlite),
                 std::string("INTEGER"));
    }
}

TEST(core, an_unsigned_column_carries_a_check_on_sqlite_only) {
    // The type system carries it on the MySQL family; on SQLite there is
    // nowhere to put it but a constraint.
    const auto column = make_column("qty", ColumnType::uint32);

    const auto sqlite = column_definition_sql(column, Dialect::sqlite, false);
    CHECK(contains(sqlite, "CHECK (\"qty\" >= 0)"));

    const auto mysql = column_definition_sql(column, Dialect::mysql, false);
    CHECK(!contains(mysql, "CHECK"));
    CHECK(contains(mysql, "INT UNSIGNED"));
}

TEST(core, a_signed_column_carries_no_check) {
    const auto sqlite = column_definition_sql(make_column("n", ColumnType::int32), Dialect::sqlite, false);
    CHECK(!contains(sqlite, "CHECK"));
}

TEST(core, the_current_time_default_is_spelled_the_way_each_engine_wants) {
    // Every one of these arrives from some engine's information_schema and
    // means the same thing. SQLite accepts only the bare keyword and fails on
    // the parentheses, so a model scaffolded from MariaDB -- which reports
    // `current_timestamp()` -- would not apply to SQLite over punctuation.
    auto column = make_column("at", ColumnType::timestamp);

    for (const char* spelling : {"CURRENT_TIMESTAMP", "current_timestamp()",
                                 "current_timestamp(3)", "now()"}) {
        column.default_sql = spelling;
        const auto sqlite = column_definition_sql(column, Dialect::sqlite, false);
        CHECK(contains(sqlite, "DEFAULT CURRENT_TIMESTAMP"));
        CHECK(!contains(sqlite, "("));
    }
}

TEST(core, a_current_time_default_keeps_its_digits_on_mysql) {
    auto column = make_column("at", ColumnType::timestamp);

    column.default_sql = "current_timestamp(3)";
    CHECK(contains(column_definition_sql(column, Dialect::mysql, false),
                   "DEFAULT CURRENT_TIMESTAMP(3)"));

    // Taken from the column when the spelling carried none, so the default
    // and the column agree and the server reports back what was written.
    column.default_sql = "current_timestamp";
    column.precision   = 6;
    CHECK(contains(column_definition_sql(column, Dialect::mysql, false),
                   "DEFAULT CURRENT_TIMESTAMP(6)"));
}

TEST(core, an_ordinary_default_is_still_emitted_verbatim) {
    // The current-time recognition must not turn into general SQL rewriting.
    auto column = make_column("name", ColumnType::text);
    column.max_length = 20;

    column.default_sql = "'current_timestamp is a fine name'";
    CHECK(contains(column_definition_sql(column, Dialect::sqlite, false),
                   "DEFAULT 'current_timestamp is a fine name'"));

    column.default_sql = "nowhere()";
    CHECK(contains(column_definition_sql(column, Dialect::sqlite, false),
                   "DEFAULT nowhere()"));
}

TEST(core, an_unsigned_identity_key_takes_sqlites_inline_spelling) {
    // Without this it comes out as an ordinary PRIMARY KEY clause with no
    // AUTOINCREMENT, reads back as not generated, and the differ proposes a
    // table rebuild on every run for a table that is exactly right. A real
    // schema found this: `bigint unsigned` is the commonest surrogate key
    // there is.
    Table table;
    table.name = "t";

    Column key = make_column("id", ColumnType::uint64);
    key.primary_key = true;
    key.identity    = true;
    table.columns.push_back(key);

    const auto sql = create_table_sql(table, Dialect::sqlite);
    CHECK(contains(sql, "\"id\" INTEGER PRIMARY KEY"));
    CHECK(!contains(sql, "PRIMARY KEY (\"id\")"));
    // The keyword only where the model asked for it.
    CHECK(!contains(sql, "AUTOINCREMENT"));

    Table asked                    = table;
    asked.columns[0].autoincrement = true;
    CHECK(contains(create_table_sql(asked, Dialect::sqlite),
                   "\"id\" INTEGER PRIMARY KEY AUTOINCREMENT"));
}

TEST(core, a_collation_follows_the_type) {
    auto column = make_column("name", ColumnType::text);
    column.max_length = 40;

    // One clause, spelled the same way by all three engines -- which is the
    // only thing about collations that is portable.
    CHECK_EQ(column_definition_sql(column, Dialect::mysql, false, "utf8mb4_bin"),
             std::string("`name` VARCHAR(40) COLLATE utf8mb4_bin NOT NULL"));
    CHECK_EQ(column_definition_sql(column, Dialect::sqlite, false, "NOCASE"),
             std::string("\"name\" VARCHAR(40) COLLATE NOCASE NOT NULL"));

    // And nothing at all when the column does not ask for one, so the engine
    // keeps its own default rather than being told what it already is.
    CHECK(!contains(column_definition_sql(column, Dialect::sqlite, false), "COLLATE"));
}

TEST(core, a_collation_that_is_not_a_bare_word_is_refused) {
    // The second injection surface after identifiers, and the harder one:
    // there is no quoting both families accept, so it is closed structurally
    // rather than by escaping. Refused here as well as where it is declared,
    // because this is also reachable with a name that came off a live server.
    auto column = make_column("name", ColumnType::text);

    CHECK_THROWS_AS(column_definition_sql(column, Dialect::mysql, false,
                                          "utf8mb4_bin; DROP TABLE users"),
                    schemata::schema_error);
    CHECK_THROWS_AS(column_definition_sql(column, Dialect::sqlite, false, "NO CASE"),
                    schemata::schema_error);
}

TEST(core, each_column_gets_its_own_collation) {
    Table table;
    table.name = "t";

    Column id = make_column("id", ColumnType::int64);
    id.primary_key = true;
    table.columns.push_back(id);

    auto name = make_column("name", ColumnType::text);
    name.max_length = 40;
    table.columns.push_back(name);

    auto token = make_column("token", ColumnType::text);
    token.max_length = 64;
    table.columns.push_back(token);

    ColumnCollations collations;
    collations.set("name", "utf8mb4_0900_ai_ci");
    collations.set("token", "utf8mb4_bin");

    const auto sql = create_table_sql(table, Dialect::mysql, collations);
    CHECK(contains(sql, "`name` VARCHAR(40) COLLATE utf8mb4_0900_ai_ci"));
    CHECK(contains(sql, "`token` VARCHAR(64) COLLATE utf8mb4_bin"));
    CHECK(!contains(sql, "`id` BIGINT COLLATE"));
}

TEST(core, a_modify_always_names_the_collation) {
    // Verified against MySQL 8.4.8: a MODIFY COLUMN that does not name a
    // collation resets the column to the table default. So a hand-set
    // utf8mb4_bin becomes case-insensitive because a neighbouring column was
    // lengthened -- silently, and on a column whose whole purpose may be that
    // two values differing in case are two different values.
    auto column = make_column("token", ColumnType::text);
    column.max_length = 64;

    CHECK(contains(modify_column_sql("t", column, Dialect::mysql, "utf8mb4_bin"),
                   "COLLATE utf8mb4_bin"));
}

TEST(core, an_enum_renders_as_a_type_on_mysql_and_a_check_on_sqlite) {
    auto column = make_column("status", ColumnType::text);
    column.allowed = {"draft", "live"};

    CHECK_EQ(column_type_sql(column, Dialect::mysql), std::string("ENUM('draft','live')"));

    // Long enough for the longest value, with the restriction beside it.
    const auto sqlite = column_definition_sql(column, Dialect::sqlite, false);
    CHECK(contains(sqlite, "VARCHAR(5)"));
    CHECK(contains(sqlite, "CHECK (\"status\" IN ('draft','live'))"));
}

TEST(core, renders_mysql_types) {
    CHECK_EQ(column_type_sql(make_column("c", ColumnType::boolean), Dialect::mysql),
             std::string("TINYINT(1)"));
    CHECK_EQ(column_type_sql(make_column("c", ColumnType::int32), Dialect::mysql),
             std::string("INT"));
    CHECK_EQ(column_type_sql(make_column("c", ColumnType::int64), Dialect::mysql),
             std::string("BIGINT"));
    CHECK_EQ(column_type_sql(make_column("c", ColumnType::real), Dialect::mysql),
             std::string("DOUBLE"));
    CHECK_EQ(column_type_sql(make_column("c", ColumnType::blob), Dialect::mysql),
             std::string("BLOB"));
    CHECK_EQ(column_type_sql(make_column("c", ColumnType::date), Dialect::mysql),
             std::string("DATE"));
}

TEST(core, mysql_timestamps_keep_microsecond_precision) {
    // Without the (6) MySQL truncates to whole seconds silently, and a
    // round-trip test passes by accident at second granularity.
    CHECK_EQ(column_type_sql(make_column("c", ColumnType::timestamp), Dialect::mysql),
             std::string("DATETIME(6)"));
}

TEST(core, text_length_decides_varchar_versus_text) {
    Column bounded = make_column("c", ColumnType::text);
    bounded.max_length = 255;
    CHECK_EQ(column_type_sql(bounded, Dialect::mysql), std::string("VARCHAR(255)"));

    const Column unbounded = make_column("c", ColumnType::text);
    CHECK_EQ(column_type_sql(unbounded, Dialect::mysql), std::string("TEXT"));
}

TEST(core, blob_length_decides_varbinary_versus_blob) {
    // The text path promoted at max_varchar_length and the blob path did not
    // promote at all until 65536, so `max_length(65535)` on a blob rendered
    // as VARBINARY(65535) -- which MariaDB refuses outright ("max = 65532;
    // use BLOB or TEXT instead", 1074) and MySQL refuses as a row too large
    // (1118). There was no length at which the column became a BLOB, so a
    // model that asked for one could not be applied at all.
    //
    // 65535 is exactly the number a caller reaches for: it is the library's
    // own max_text_length.
    const auto sql = [](int length) {
        Column c      = make_column("c", ColumnType::blob);
        c.max_length  = length;
        return column_type_sql(c, Dialect::mysql);
    };

    CHECK_EQ(sql(255), std::string("VARBINARY(255)"));
    CHECK_EQ(sql(max_varbinary_length), std::string("VARBINARY(65532)"));
    CHECK_EQ(sql(max_varbinary_length + 1), std::string("BLOB"));
    CHECK_EQ(sql(max_text_length), std::string("BLOB"));
    CHECK_EQ(sql(max_text_length + 1), std::string("MEDIUMBLOB"));
    CHECK_EQ(sql(max_mediumtext_length), std::string("MEDIUMBLOB"));
    CHECK_EQ(sql(max_mediumtext_length + 1), std::string("LONGBLOB"));

    // Unbounded is still the unbounded spelling.
    CHECK_EQ(column_type_sql(make_column("c", ColumnType::blob), Dialect::mysql),
             std::string("BLOB"));

    // The two cut-overs are the same 65535-byte row counted in different
    // units: 16383 characters at utf8mb4's four bytes each.
    CHECK_EQ(max_varbinary_length, max_varchar_length * 4);
}

TEST(core, a_promoted_blob_reports_no_length_so_it_does_not_drift) {
    // The differ has to fold the model exactly the way the reader folds the
    // server. A plain BLOB declares no length, and information_schema reports
    // none -- so a model asking for 65535 must compare as "no length" or the
    // column is rewritten on every single run.
    Model m;
    m.add<sample::Blobby>();

    SnapshotTable live;
    live.name = "blobby";

    SnapshotColumn id;
    id.name        = "id";
    id.type        = ColumnType::int64;
    id.nullable    = false;
    id.primary_key = true;
    id.identity    = true;
    live.columns.push_back(id);

    SnapshotColumn data;
    data.name     = "data";
    data.type     = ColumnType::blob;
    data.nullable = false;
    // What the reader reports for a column rendered as plain BLOB.
    data.max_length = std::nullopt;
    live.columns.push_back(data);

    for (const auto dialect : {Dialect::mysql, Dialect::mariadb}) {
        SchemaSnapshot snapshot;
        snapshot.dialect = dialect;
        snapshot.tables  = {live};

        DiffOptions options;
        options.ignore_fingerprint = true;
        const auto diff = diff_schema(m, snapshot, dialect, options);
        CHECK(diff.empty());
        for (const auto& op : diff.operations) {
            CHECK_EQ(op.description, std::string("<no drift expected>"));
        }
    }
}

namespace {

/// Every length either side of the TEXT and BLOB size variants.
struct LongLengths {
    std::int64_t   id{};
    std::string    t16384;
    std::string    t65535;
    std::string    t65536;
    std::string    t70000;
    std::string    t16777215;
    std::string    t16777216;
    std::string    tmax;
    schemata::Blob b65533;
    schemata::Blob b65535;
    schemata::Blob b65536;
    schemata::Blob b16777215;
    schemata::Blob b16777216;
    schemata::Blob bmax;
};

/// Fixed lengths a server can pad, and one it cannot.
struct FixedEdge {
    std::int64_t   id{};
    std::string    code;
    schemata::Blob digest;
};

} // namespace

template <>
struct schemata::Entity<LongLengths> {
    static void describe(EntityBuilder<LongLengths>& e) {
        e.table("long_lengths");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, t16384).max_length(16384);
        SCH_PROP(e, t65535).max_length(65535);
        SCH_PROP(e, t65536).max_length(65536);
        SCH_PROP(e, t70000).max_length(70000);
        SCH_PROP(e, t16777215).max_length(16777215);
        SCH_PROP(e, t16777216).max_length(16777216);
        SCH_PROP(e, tmax).max_length(max_declarable_length);
        SCH_PROP(e, b65533).max_length(65533);
        SCH_PROP(e, b65535).max_length(65535);
        SCH_PROP(e, b65536).max_length(65536);
        SCH_PROP(e, b16777215).max_length(16777215);
        SCH_PROP(e, b16777216).max_length(16777216);
        SCH_PROP(e, bmax).max_length(max_declarable_length);
    }
};

template <>
struct schemata::Entity<FixedEdge> {
    static void describe(EntityBuilder<FixedEdge>& e) {
        e.table("fixed_edge");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, code).max_length(256).fixed_length();
        SCH_PROP(e, digest).max_length(256).fixed_length();
    }
};

TEST(core, every_text_and_blob_size_variant_compares_as_the_reader_reports_it) {
    // The reader reports MEDIUMTEXT and MEDIUMBLOB as max_mediumtext_length
    // and the LONG variants as max_declarable_length, because that is the
    // length that renders back as the same type. The model was folded to
    // match for a medium blob only: every text length past 65535 but one,
    // and every long blob, compared its own number against the ceiling and
    // proposed a destructive MODIFY on every run that changed nothing.
    Model m;
    m.add<LongLengths>();

    SnapshotTable live;
    live.name = "long_lengths";
    {
        SnapshotColumn id;
        id.name        = "id";
        id.type        = ColumnType::int64;
        id.primary_key = true;
        id.identity    = true;
        live.columns.push_back(id);
    }

    const auto column = [&](std::string name, ColumnType type, std::optional<int> length) {
        SnapshotColumn c;
        c.name       = std::move(name);
        c.type       = type;
        c.max_length = length;
        live.columns.push_back(std::move(c));
    };

    // Exactly what `mysql_text_shape` hands back for the type each renders as.
    column("t16384", ColumnType::text, std::nullopt);                       // TEXT
    column("t65535", ColumnType::text, std::nullopt);                       // TEXT
    column("t65536", ColumnType::text, max_mediumtext_length);              // MEDIUMTEXT
    column("t70000", ColumnType::text, max_mediumtext_length);              // MEDIUMTEXT
    column("t16777215", ColumnType::text, max_mediumtext_length);           // MEDIUMTEXT
    column("t16777216", ColumnType::text, max_declarable_length);           // LONGTEXT
    column("tmax", ColumnType::text, max_declarable_length);                // LONGTEXT
    column("b65533", ColumnType::blob, std::nullopt);                       // BLOB
    column("b65535", ColumnType::blob, std::nullopt);                       // BLOB
    column("b65536", ColumnType::blob, max_mediumtext_length);              // MEDIUMBLOB
    column("b16777215", ColumnType::blob, max_mediumtext_length);           // MEDIUMBLOB
    column("b16777216", ColumnType::blob, max_declarable_length);           // LONGBLOB
    column("bmax", ColumnType::blob, max_declarable_length);                // LONGBLOB

    for (const auto dialect : {Dialect::mysql, Dialect::mariadb}) {
        SchemaSnapshot snapshot;
        snapshot.dialect = dialect;
        snapshot.tables  = {live};

        const auto diff = diff_schema(m, snapshot, dialect);
        CHECK(diff.empty());
        for (const auto& op : diff.operations) {
            CHECK_EQ(op.description, std::string("<no drift expected>"));
        }
    }
}

TEST(core, a_fixed_length_is_rendered_only_where_a_padded_type_exists) {
    // CHAR(n) and BINARY(n) stop at 255. Past that validate() refuses the
    // model, and a diff reached without it renders the varying type and
    // compares it as one -- never a CHAR(256) the server refuses, and never a
    // padded column the reader cannot report.
    const auto render = [](ColumnType type, int length) {
        Column c       = make_column("c", type);
        c.max_length   = length;
        c.fixed_length = true;
        return column_type_sql(c, Dialect::mysql);
    };

    CHECK_EQ(render(ColumnType::text, max_fixed_length), std::string("CHAR(255)"));
    CHECK_EQ(render(ColumnType::text, max_fixed_length + 1), std::string("VARCHAR(256)"));
    CHECK_EQ(render(ColumnType::blob, max_fixed_length), std::string("BINARY(255)"));
    CHECK_EQ(render(ColumnType::blob, max_fixed_length + 1), std::string("VARBINARY(256)"));

    Model m;
    m.add<FixedEdge>();

    SnapshotTable live;
    live.name = "fixed_edge";
    SnapshotColumn id;
    id.name        = "id";
    id.type        = ColumnType::int64;
    id.primary_key = true;
    id.identity    = true;
    live.columns.push_back(id);
    for (const auto& [name, type] :
         {std::pair{"code", ColumnType::text}, std::pair{"digest", ColumnType::blob}}) {
        SnapshotColumn c;
        c.name         = name;
        c.type         = type;
        c.max_length   = 256;
        c.fixed_length = false;  // what VARCHAR(256) and VARBINARY(256) read back as
        live.columns.push_back(c);
    }

    SchemaSnapshot snapshot;
    snapshot.dialect = Dialect::mysql;
    snapshot.tables  = {live};
    CHECK(diff_schema(m, snapshot, Dialect::mysql).empty());
}

TEST(core, renders_sqlite_types) {
    // Everything integral collapses to INTEGER, because SQLite has affinities
    // rather than types.
    CHECK_EQ(column_type_sql(make_column("c", ColumnType::boolean), Dialect::sqlite),
             std::string("INTEGER"));
    CHECK_EQ(column_type_sql(make_column("c", ColumnType::int32), Dialect::sqlite),
             std::string("INTEGER"));
    CHECK_EQ(column_type_sql(make_column("c", ColumnType::int64), Dialect::sqlite),
             std::string("INTEGER"));
    CHECK_EQ(column_type_sql(make_column("c", ColumnType::real), Dialect::sqlite),
             std::string("REAL"));
    CHECK_EQ(column_type_sql(make_column("c", ColumnType::timestamp), Dialect::sqlite),
             std::string("TEXT"));
    CHECK_EQ(column_type_sql(make_column("c", ColumnType::date), Dialect::sqlite),
             std::string("TEXT"));
}

TEST(core, mariadb_renders_the_same_types_as_mysql) {
    for (const auto type : {ColumnType::boolean, ColumnType::int32, ColumnType::int64,
                            ColumnType::real, ColumnType::text, ColumnType::blob,
                            ColumnType::timestamp, ColumnType::date}) {
        const Column c = make_column("c", type);
        CHECK_EQ(column_type_sql(c, Dialect::mariadb), column_type_sql(c, Dialect::mysql));
    }
}

// ---------------------------------------------------------------------------
// Column definitions
// ---------------------------------------------------------------------------

TEST(core, non_nullable_columns_say_so) {
    const Column c = make_column("email", ColumnType::text);
    CHECK(contains(column_definition_sql(c, Dialect::mysql, false), "NOT NULL"));
}

TEST(core, nullable_columns_omit_not_null) {
    Column c    = make_column("nickname", ColumnType::text);
    c.nullable  = true;
    CHECK(!contains(column_definition_sql(c, Dialect::mysql, false), "NOT NULL"));
}

TEST(core, defaults_are_emitted_verbatim) {
    Column c       = make_column("active", ColumnType::boolean);
    c.default_sql  = "1";
    CHECK(contains(column_definition_sql(c, Dialect::mysql, false), "DEFAULT 1"));
}

TEST(core, identity_uses_auto_increment_on_mysql) {
    Column c    = make_column("id", ColumnType::int64);
    c.identity  = true;
    c.primary_key = true;
    CHECK(contains(column_definition_sql(c, Dialect::mysql, false), "AUTO_INCREMENT"));
}

TEST(core, column_names_are_quoted_per_dialect) {
    const Column c = make_column("order", ColumnType::int32);  // a reserved word
    CHECK(contains(column_definition_sql(c, Dialect::mysql, false), "`order`"));
    CHECK(contains(column_definition_sql(c, Dialect::sqlite, false), "\"order\""));
}

// ---------------------------------------------------------------------------
// SQLite's inline identity key
// ---------------------------------------------------------------------------

TEST(core, sqlite_declares_a_single_integer_identity_key_inline) {
    // AUTOINCREMENT is legal only on a column spelled exactly
    // INTEGER PRIMARY KEY, so such a table cannot use a separate key clause.
    const Model m = sample_model();
    CHECK(uses_inline_identity_key(*m.find<User>(), Dialect::sqlite));

    const auto sql = create_table_sql(*m.find<User>(), Dialect::sqlite);
    CHECK(contains(sql, "\"id\" INTEGER PRIMARY KEY"));
    CHECK(!contains(sql, "PRIMARY KEY (\"id\")"));
    // BIGINT would make AUTOINCREMENT illegal, so it must not appear.
    CHECK(!contains(sql, "BIGINT"));
}

TEST(core, mysql_uses_a_separate_primary_key_clause) {
    const Model m   = sample_model();
    CHECK(!uses_inline_identity_key(*m.find<User>(), Dialect::mysql));

    const auto sql = create_table_sql(*m.find<User>(), Dialect::mysql);
    CHECK(contains(sql, "`id` BIGINT NOT NULL AUTO_INCREMENT"));
    CHECK(contains(sql, "PRIMARY KEY (`id`)"));
}

TEST(core, a_non_identity_key_is_not_inlined_on_sqlite) {
    Table t;
    t.name = "t";
    Column k    = make_column("code", ColumnType::text);
    k.primary_key = true;
    t.columns.push_back(k);

    CHECK(!uses_inline_identity_key(t, Dialect::sqlite));
    CHECK(contains(create_table_sql(t, Dialect::sqlite), "PRIMARY KEY (\"code\")"));
}

TEST(core, a_composite_key_is_not_inlined_on_sqlite) {
    Table t;
    t.name = "t";
    for (const char* name : {"a", "b"}) {
        Column c      = make_column(name, ColumnType::int64);
        c.primary_key = true;
        c.identity    = true;  // even so: two key columns cannot be inlined
        t.columns.push_back(c);
    }

    CHECK(!uses_inline_identity_key(t, Dialect::sqlite));
    CHECK(contains(create_table_sql(t, Dialect::sqlite), "PRIMARY KEY (\"a\", \"b\")"));
}

// ---------------------------------------------------------------------------
// CREATE TABLE
// ---------------------------------------------------------------------------

TEST(core, mysql_tables_are_innodb_and_utf8mb4) {
    // InnoDB for foreign keys and transactions; utf8mb4 because MySQL's
    // "utf8" cannot hold anything outside the basic multilingual plane.
    const Model m   = sample_model();
    const auto  sql = create_table_sql(*m.find<User>(), Dialect::mysql);
    CHECK(contains(sql, "ENGINE=InnoDB"));
    CHECK(contains(sql, "CHARSET=utf8mb4"));
}

TEST(core, sqlite_tables_carry_no_engine_clause) {
    const Model m   = sample_model();
    const auto  sql = create_table_sql(*m.find<User>(), Dialect::sqlite);
    CHECK(!contains(sql, "ENGINE"));
    CHECK(!contains(sql, "CHARSET"));
}

TEST(core, foreign_keys_are_emitted_inline_with_their_actions) {
    const Model m   = sample_model();
    const auto  sql = create_table_sql(*m.find<Post>(), Dialect::mysql);
    CHECK(contains(sql, "CONSTRAINT `FK_posts_users_author_id` FOREIGN KEY (`author_id`)"));
    CHECK(contains(sql, "REFERENCES `users` (`id`)"));
    CHECK(contains(sql, "ON DELETE CASCADE"));
}

TEST(core, no_action_is_left_unsaid) {
    // NO ACTION is the default; emitting it would differ pointlessly from
    // what the engines report back.
    Table t;
    t.name = "child";
    Column c      = make_column("parent_id", ColumnType::int64);
    c.primary_key = true;
    t.columns.push_back(c);

    ForeignKey fk;
    fk.name               = "FK_child_parent";
    fk.columns            = {"parent_id"};
    fk.referenced_table   = "parent";
    fk.referenced_columns = {"id"};
    t.foreign_keys.push_back(fk);

    const auto sql = create_table_sql(t, Dialect::mysql);
    CHECK(contains(sql, "FOREIGN KEY"));
    CHECK(!contains(sql, "ON DELETE"));
    CHECK(!contains(sql, "ON UPDATE"));
}

TEST(core, unresolved_foreign_keys_are_skipped_rather_than_emitted_broken) {
    Table t;
    t.name = "child";
    Column c      = make_column("parent_id", ColumnType::int64);
    c.primary_key = true;
    t.columns.push_back(c);
    t.foreign_keys.push_back(ForeignKey{});  // never resolved

    CHECK(!contains(create_table_sql(t, Dialect::mysql), "FOREIGN KEY"));
}

// ---------------------------------------------------------------------------
// Indexes
// ---------------------------------------------------------------------------

TEST(core, a_unique_column_becomes_a_unique_index) {
    // Emitted as an index rather than a column constraint, because that is
    // how both engines report it when read back. Emitting it the way it is
    // read keeps the differ from seeing drift that is not there.
    const Model m          = sample_model();
    const auto  statements = table_index_statements(*m.find<User>(), Dialect::mysql);

    bool found = false;
    for (const auto& s : statements) {
        if (contains(s, "CREATE UNIQUE INDEX `UX_users_email` ON `users` (`email`)")) {
            found = true;
        }
    }
    CHECK(found);

    // ...and not as an inline constraint.
    CHECK(!contains(create_table_sql(*m.find<User>(), Dialect::mysql), "UNIQUE"));
}

TEST(core, implicit_unique_index_names_are_deterministic) {
    CHECK_EQ(implicit_unique_index_name("users", "email"), std::string("UX_users_email"));
}

TEST(core, declared_indexes_are_emitted) {
    const Model m          = sample_model();
    const auto  statements = table_index_statements(*m.find<Post>(), Dialect::sqlite);
    CHECK_EQ(statements.size(), std::size_t{1});
    CHECK_EQ(statements.front(),
             std::string("CREATE INDEX \"IX_posts_author_id\" ON \"posts\" (\"author_id\")"));
}

TEST(core, dropping_an_index_names_the_table_only_on_mysql) {
    // Index names are scoped per table in MySQL and per database in SQLite.
    CHECK_EQ(drop_index_sql("users", "IX_users_email", Dialect::mysql),
             std::string("DROP INDEX `IX_users_email` ON `users`"));
    CHECK_EQ(drop_index_sql("users", "IX_users_email", Dialect::sqlite),
             std::string("DROP INDEX \"IX_users_email\""));
}

// ---------------------------------------------------------------------------
// The trigger standing in for on_update_now
// ---------------------------------------------------------------------------

namespace {

/// A table with a text key and a column the library maintains.
Table stamped_table() {
    Table t;
    t.name = "wr_products";

    Column sku      = make_column("sku", ColumnType::text);
    sku.primary_key = true;
    sku.max_length  = 20;
    t.columns.push_back(std::move(sku));

    Column touched      = make_column("touched", ColumnType::timestamp);
    touched.on_update_now = true;
    t.columns.push_back(std::move(touched));

    return t;
}

} // namespace

TEST(core, the_on_update_trigger_finds_its_row_by_primary_key) {
    // Pinned as a whole string, because the reader recognises this library's
    // own trigger by regenerating this text and comparing it: a change here
    // that is not matched there reads every existing trigger as somebody
    // else's and leaves a second one beside it.
    const auto statements = table_trigger_statements(stamped_table(), Dialect::sqlite);

    CHECK_EQ(statements.size(), std::size_t{1});
    CHECK_EQ(statements.front(),
             std::string("CREATE TRIGGER \"trg_wr_products_touched_on_update\" "
                         "AFTER UPDATE ON \"wr_products\" FOR EACH ROW "
                         "WHEN NEW.\"touched\" IS OLD.\"touched\" "
                         "BEGIN UPDATE \"wr_products\" SET \"touched\" = "
                         "strftime('%Y-%m-%d %H:%M:%f', 'now') "
                         "WHERE \"sku\" = NEW.\"sku\"; END"));

    // `IS`, not `=`: `=` is NULL rather than true when the column holds NULL,
    // so a maintained timestamp that began empty was never stamped at all.
    CHECK(contains(statements.front(), "IS OLD."));

    // And not rowid, which a WITHOUT ROWID table does not have and a column
    // called `rowid` hides.
    CHECK(!contains(statements.front(), "rowid"));
}

TEST(core, the_on_update_trigger_keys_on_every_column_of_a_composite_key) {
    Table t = stamped_table();

    Column region      = make_column("region", ColumnType::text);
    region.primary_key = true;
    t.columns.insert(t.columns.begin() + 1, std::move(region));

    const auto statements = table_trigger_statements(t, Dialect::sqlite);
    CHECK_EQ(statements.size(), std::size_t{1});
    CHECK(contains(statements.front(),
                   "WHERE \"sku\" = NEW.\"sku\" AND \"region\" = NEW.\"region\""));
}

TEST(core, the_on_update_trigger_falls_back_to_rowid_without_a_key) {
    // A table Schemata did not write may have no declared key at all, and
    // SQLite's own rowid is then the only way to name the row.
    Table t = stamped_table();
    t.columns.front().primary_key = false;

    const auto statements = table_trigger_statements(t, Dialect::sqlite);
    CHECK_EQ(statements.size(), std::size_t{1});
    CHECK(contains(statements.front(), "WHERE rowid = NEW.rowid"));
}

TEST(core, the_mysql_family_says_the_clause_in_the_column_instead) {
    CHECK(table_trigger_statements(stamped_table(), Dialect::mysql).empty());
    CHECK(table_trigger_statements(stamped_table(), Dialect::mariadb).empty());
}

// ---------------------------------------------------------------------------
// ALTER
// ---------------------------------------------------------------------------

TEST(core, adds_and_drops_columns) {
    Column c   = make_column("nickname", ColumnType::text);
    c.nullable = true;
    c.max_length = 50;

    CHECK_EQ(add_column_sql("users", c, Dialect::mysql),
             std::string("ALTER TABLE `users` ADD COLUMN `nickname` VARCHAR(50)"));
    CHECK_EQ(drop_column_sql("users", "nickname", Dialect::sqlite),
             std::string("ALTER TABLE \"users\" DROP COLUMN \"nickname\""));
}

TEST(core, sqlite_refuses_to_modify_a_column_in_place) {
    // The constraint that forces the differ to express a table rebuild rather
    // than only a list of ALTERs.
    const Column c = make_column("email", ColumnType::text);
    CHECK_THROWS_AS(modify_column_sql("users", c, Dialect::sqlite), schema_error);
    CHECK_NOTHROW(modify_column_sql("users", c, Dialect::mysql));
}

TEST(core, sqlite_refuses_to_drop_a_foreign_key) {
    CHECK_THROWS_AS(drop_foreign_key_sql("posts", "FK_x", Dialect::sqlite), schema_error);
    CHECK_NOTHROW(drop_foreign_key_sql("posts", "FK_x", Dialect::mysql));
}

TEST(core, adds_a_foreign_key_with_actions) {
    ForeignKey fk;
    fk.name               = "FK_posts_users_author_id";
    fk.columns            = {"author_id"};
    fk.referenced_table   = "users";
    fk.referenced_columns = {"id"};
    fk.on_delete          = ReferentialAction::cascade;

    CHECK_EQ(add_foreign_key_sql("posts", fk, Dialect::mysql),
             std::string("ALTER TABLE `posts` ADD CONSTRAINT `FK_posts_users_author_id` "
                         "FOREIGN KEY (`author_id`) REFERENCES `users` (`id`) "
                         "ON DELETE CASCADE"));
}

TEST(core, renames_a_foreign_key_and_its_index_in_one_statement) {
    ForeignKey fk;
    fk.name               = "FK_c_pair";
    fk.columns            = {"pa", "pb"};
    fk.referenced_table   = "pairs";
    fk.referenced_columns = {"a", "b"};
    fk.on_delete          = ReferentialAction::cascade;

    CHECK_EQ(rename_foreign_key_sql("c", "old_pair", fk, Dialect::mariadb, "old_pair"),
             std::string("ALTER TABLE `c` DROP FOREIGN KEY `old_pair`, ADD CONSTRAINT "
                         "`FK_c_pair` FOREIGN KEY (`pa`, `pb`) REFERENCES `pairs` (`a`, `b`) "
                         "ON DELETE CASCADE, RENAME INDEX `old_pair` TO `FK_c_pair`"));
    CHECK_EQ(rename_foreign_key_sql("c", "old_pair", fk, Dialect::mysql),
             std::string("ALTER TABLE `c` DROP FOREIGN KEY `old_pair`, ADD CONSTRAINT "
                         "`FK_c_pair` FOREIGN KEY (`pa`, `pb`) REFERENCES `pairs` (`a`, `b`) "
                         "ON DELETE CASCADE"));
    CHECK_THROWS_AS(rename_foreign_key_sql("c", "old_pair", fk, Dialect::sqlite),
                    schema_error);
}

// ---------------------------------------------------------------------------
// CHECK constraints
// ---------------------------------------------------------------------------

TEST(core, a_column_check_is_emitted_verbatim_on_every_dialect) {
    // Verbatim is the whole contract: there is no dialect to translate a raw
    // expression into, so what the model wrote is what the server is asked
    // for. Rewriting it would be guessing at somebody else's SQL.
    auto column  = make_column("level", ColumnType::int64);
    column.check = "level >= 1";

    for (const auto dialect : {Dialect::sqlite, Dialect::mysql, Dialect::mariadb}) {
        CHECK(contains(column_definition_sql(column, dialect, false), "CHECK (level >= 1)"));
    }
}

TEST(core, create_table_names_a_columns_check_on_the_mysql_family) {
    // As the differ names one it adds to a table already there, so the two
    // read back alike. SQLite keeps it beside the column.
    Table table;
    table.name   = "items";
    auto id      = make_column("id", ColumnType::int64);
    id.primary_key = true;
    auto level   = make_column("level", ColumnType::int32);
    level.check  = "level >= 1";
    table.columns = {id, level};

    for (const auto dialect : {Dialect::mysql, Dialect::mariadb}) {
        const auto sql = create_table_sql(table, dialect);
        CHECK(contains(sql, "CONSTRAINT `CK_items_level` CHECK (level >= 1)"));
        CHECK(!contains(sql, "`level` INT NOT NULL CHECK"));
    }
    CHECK_EQ(column_check_name("items", "level"), std::string("CK_items_level"));
    CHECK(contains(create_table_sql(table, Dialect::sqlite), "CHECK (level >= 1)"));
    CHECK(!contains(create_table_sql(table, Dialect::sqlite), "CONSTRAINT"));
}

TEST(core, a_check_on_an_identity_key_follows_the_inline_spelling) {
    // The inline INTEGER PRIMARY KEY path returns early, and for a while took
    // the CHECK with it. AUTOINCREMENT has to sit against PRIMARY KEY; a CHECK
    // is a separate column constraint and may follow.
    Table table;
    table.name = "t";

    Column key         = make_column("id", ColumnType::int64);
    key.primary_key    = true;
    key.identity       = true;
    key.autoincrement  = true;
    key.check          = "id < 1000000";
    table.columns.push_back(key);

    const auto sql = create_table_sql(table, Dialect::sqlite);
    CHECK(contains(sql, "INTEGER PRIMARY KEY AUTOINCREMENT CHECK (id < 1000000)"));
}

TEST(core, a_table_check_is_emitted_with_the_name_the_model_gave_it) {
    Table table;
    table.name = "bookings";
    table.columns.push_back(make_column("starts_at", ColumnType::int64));
    table.columns.push_back(make_column("ends_at", ColumnType::int64));
    table.checks.push_back(TableCheck{"CK_bookings_span", "ends_at >= starts_at"});

    CHECK(contains(create_table_sql(table, Dialect::sqlite),
                   "CONSTRAINT \"CK_bookings_span\" CHECK (ends_at >= starts_at)"));
    CHECK(contains(create_table_sql(table, Dialect::mysql),
                   "CONSTRAINT `CK_bookings_span` CHECK (ends_at >= starts_at)"));
}

TEST(core, a_table_without_checks_says_nothing_about_them) {
    Table table;
    table.name = "t";
    table.columns.push_back(make_column("a", ColumnType::int64));
    CHECK(!contains(create_table_sql(table, Dialect::sqlite), "CHECK"));
}

TEST(core, the_two_servers_drop_a_check_with_the_word_each_has_always_had) {
    // MySQL introduced CHECK with `DROP CHECK` and only later accepted the
    // standard spelling; MariaDB has only ever had `DROP CONSTRAINT`, and
    // refuses `DROP CHECK` for one declared on a column.
    CHECK_EQ(drop_check_sql("t", "ck", Dialect::mysql),
             std::string("ALTER TABLE `t` DROP CHECK `ck`"));
    CHECK_EQ(drop_check_sql("t", "ck", Dialect::mariadb),
             std::string("ALTER TABLE `t` DROP CONSTRAINT `ck`"));
}

TEST(core, sqlite_refuses_to_alter_a_check_rather_than_emitting_something_that_fails) {
    // There is no ALTER for one there. Saying so here means the differ's
    // rebuild path is the only way a CHECK ever changes on SQLite, rather than
    // a statement the engine rejects at apply time.
    CHECK_THROWS_AS(add_check_sql("t", "ck", "a > 0", Dialect::sqlite), schema_error);
    CHECK_THROWS_AS(drop_check_sql("t", "ck", Dialect::sqlite), schema_error);
}

// ---------------------------------------------------------------------------
// STRICT
// ---------------------------------------------------------------------------

TEST(core, a_strict_table_is_spelled_the_way_strict_requires) {
    Table table;
    table.name   = "readings";
    table.strict = true;
    table.columns.push_back(make_column("n", ColumnType::int16));
    table.columns.push_back(make_column("flag", ColumnType::boolean));
    auto price      = make_column("price", ColumnType::decimal);
    price.precision = 10;
    price.scale     = 2;
    table.columns.push_back(price);
    table.columns.push_back(make_column("ratio", ColumnType::real32));
    auto name       = make_column("name", ColumnType::text);
    name.max_length = 32;
    table.columns.push_back(name);
    auto code         = make_column("code", ColumnType::text);
    code.max_length   = 3;
    code.fixed_length = true;
    table.columns.push_back(code);
    table.columns.push_back(make_column("at", ColumnType::timestamp));
    table.columns.push_back(make_column("on", ColumnType::date));
    table.columns.push_back(make_column("raw", ColumnType::blob));

    const auto sql = create_table_sql(table, Dialect::sqlite);
    CHECK(sql.ends_with("\n) STRICT"));
    CHECK(contains(sql, "\"n\" INTEGER"));
    CHECK(contains(sql, "\"flag\" INTEGER"));
    CHECK(contains(sql, "\"price\" REAL"));
    CHECK(contains(sql, "\"ratio\" REAL"));
    CHECK(contains(sql, "\"name\" TEXT"));
    CHECK(contains(sql, "\"code\" TEXT"));
    CHECK(contains(sql, "\"at\" TEXT"));
    CHECK(contains(sql, "\"on\" TEXT"));
    CHECK(contains(sql, "\"raw\" BLOB"));
    CHECK(!contains(sql, "VARCHAR"));
    CHECK(!contains(sql, "CHAR("));
    CHECK(!contains(sql, "DECIMAL"));

    // Nothing of it on a server, whose columns are typed already.
    const auto mysql = create_table_sql(table, Dialect::mysql);
    CHECK(!contains(mysql, "STRICT"));
    CHECK(contains(mysql, "`price` DECIMAL(10,2)"));
    CHECK(contains(mysql, "`name` VARCHAR(32)"));
}

TEST(core, a_loose_table_says_nothing_about_strict) {
    Table table;
    table.name = "t";
    auto name       = make_column("name", ColumnType::text);
    name.max_length = 32;
    table.columns.push_back(name);
    const auto sql = create_table_sql(table, Dialect::sqlite);
    CHECK(!contains(sql, "STRICT"));
    CHECK(contains(sql, "\"name\" VARCHAR(32)"));
}

TEST(core, a_column_added_to_a_strict_table_is_spelled_for_it) {
    auto label       = make_column("label", ColumnType::text);
    label.max_length = 16;
    label.nullable   = true;
    CHECK_EQ(add_column_sql("t", label, Dialect::sqlite, {}, true),
             std::string("ALTER TABLE \"t\" ADD COLUMN \"label\" TEXT"));
    CHECK_EQ(add_column_sql("t", label, Dialect::sqlite),
             std::string("ALTER TABLE \"t\" ADD COLUMN \"label\" VARCHAR(16)"));
    // A server has no STRICT to be spelled for.
    CHECK_EQ(add_column_sql("t", label, Dialect::mysql, {}, true),
             std::string("ALTER TABLE `t` ADD COLUMN `label` VARCHAR(16)"));
}

TEST(core, a_declared_type_a_strict_table_refuses_is_not_carried_into_one) {
    auto name       = make_column("name", ColumnType::text);
    name.max_length = 32;
    CHECK_EQ(column_definition_sql(name, Dialect::sqlite, false, {}, "NVARCHAR(32)", true),
             std::string("\"name\" TEXT NOT NULL"));
    // ANY is a STRICT table's own word, and is kept.
    CHECK_EQ(column_definition_sql(name, Dialect::sqlite, false, {}, "any", true),
             std::string("\"name\" any NOT NULL"));
    CHECK_EQ(column_definition_sql(name, Dialect::sqlite, false, {}, "NVARCHAR(32)"),
             std::string("\"name\" NVARCHAR(32) NOT NULL"));
}
