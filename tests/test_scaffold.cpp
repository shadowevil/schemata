// Scaffolding: a SchemaSnapshot in, C++ source out.
//
// No database. The snapshot is a plain struct, so the naming rules, the type
// mapping and the relationship inference are all checked against fixtures
// here; the engine suites check that a real database reads back into a
// snapshot this shape.

#include "harness.h"

#include <string>

#include <schemata/scaffold/emit.h>

using namespace schemata;
using namespace schemata::scaffold;

namespace {

/// Characters this file has to put *into* names to prove they come back
/// out escaped. Named rather than written, so the test source is not
/// itself a puzzle about how many backslashes deep it is.
constexpr char BS = '\\';  // backslash
constexpr char DQ = '\"';  // double quote
constexpr char NL = '\n';  // newline

SnapshotColumn column(std::string name, ColumnType type, bool nullable = false) {
    SnapshotColumn c;
    c.name     = std::move(name);
    c.type     = type;
    c.nullable = nullable;
    return c;
}

/// users(id pk identity, email varchar(255) unique, display_name null)
/// posts(id pk identity, author_id -> users.id cascade, title)
SchemaSnapshot blog_snapshot() {
    SchemaSnapshot snapshot;
    snapshot.dialect = Dialect::sqlite;

    SnapshotTable users;
    users.name = "users";
    users.columns.push_back(column("id", ColumnType::int64));
    users.columns.front().primary_key = true;
    users.columns.front().identity    = true;
    users.columns.push_back(column("email", ColumnType::text));
    users.columns.back().max_length = 255;
    users.columns.push_back(column("display_name", ColumnType::text, true));
    SnapshotIndex email_index;
    email_index.name    = "UX_users_email";
    email_index.columns = {"email"};
    email_index.unique  = true;
    users.indexes.push_back(email_index);

    SnapshotTable posts;
    posts.name = "posts";
    posts.columns.push_back(column("id", ColumnType::int64));
    posts.columns.front().primary_key = true;
    posts.columns.front().identity    = true;
    posts.columns.push_back(column("author_id", ColumnType::int64));
    posts.columns.push_back(column("title", ColumnType::text));
    posts.foreign_keys.push_back(SnapshotForeignKey{"FK_posts_users_author_id",
                                                    {"author_id"},
                                                    "users",
                                                    {"id"},
                                                    ReferentialAction::cascade,
                                                    ReferentialAction::no_action});

    snapshot.tables.push_back(std::move(users));
    snapshot.tables.push_back(std::move(posts));
    return snapshot;
}

/// Find a generated file by name, or fail the test.
const GeneratedFile& file(const std::vector<GeneratedFile>& files, std::string_view name) {
    for (const auto& f : files) {
        if (f.path == name) {
            return f;
        }
    }
    ::sch_test::fail(__FILE__, __LINE__, std::string("no generated file named ") +
                                             std::string(name));
    throw 0;  // unreachable; fail() throws
}

bool has(const GeneratedFile& f, std::string_view fragment) {
    return f.content.find(fragment) != std::string::npos;
}

/// A table whose columns mostly inherit its collation, and one that does not.
///
/// The shape of every real schema looked at so far: 114 tables, 279 text
/// columns, and seven columns that deviate -- JSON blobs pinned to a binary
/// collation so that case and accents are not folded away underneath them.
SchemaSnapshot collated_snapshot() {
    SchemaSnapshot snapshot;
    snapshot.dialect = Dialect::mysql;

    SnapshotTable accounts;
    accounts.name      = "accounts";
    accounts.collation = "utf8mb4_0900_ai_ci";

    accounts.columns.push_back(column("id", ColumnType::int64));
    accounts.columns.front().primary_key = true;

    accounts.columns.push_back(column("name", ColumnType::text));
    accounts.columns.back().max_length = 64;
    accounts.columns.back().collation  = "utf8mb4_0900_ai_ci";  // the table's own

    accounts.columns.push_back(column("account_json", ColumnType::text));
    accounts.columns.back().max_length = 4000;
    accounts.columns.back().collation  = "utf8mb4_bin";  // chosen on purpose

    snapshot.tables.push_back(std::move(accounts));
    return snapshot;
}

} // namespace

// ---------------------------------------------------------------------------
// Naming
// ---------------------------------------------------------------------------

TEST(core, a_table_name_becomes_a_singular_pascal_case_entity) {
    CHECK_EQ(entity_name("users"), std::string("User"));
    CHECK_EQ(entity_name("blog_posts"), std::string("BlogPost"));
    CHECK_EQ(entity_name("categories"), std::string("Category"));
    CHECK_EQ(entity_name("boxes"), std::string("Box"));
    CHECK_EQ(entity_name("branches"), std::string("Branch"));
}

TEST(core, a_singular_table_name_is_left_alone) {
    // The heuristic has to stop short of mangling words that merely end in
    // 's': "status" is not the plural of "statu".
    CHECK_EQ(entity_name("status"), std::string("Status"));
    CHECK_EQ(entity_name("address"), std::string("Address"));
    CHECK_EQ(entity_name("person"), std::string("Person"));
}

TEST(core, a_column_name_that_is_a_keyword_gains_an_underscore) {
    // Legal in a database, impossible as a member name.
    CHECK_EQ(identifier("class"), std::string("class_"));
    CHECK_EQ(identifier("operator"), std::string("operator_"));
    CHECK_EQ(identifier("int"), std::string("int_"));
    CHECK_EQ(identifier("email"), std::string("email"));
}

TEST(core, a_column_name_that_is_not_an_identifier_is_repaired) {
    CHECK_EQ(identifier("user-name"), std::string("user_name"));
    CHECK_EQ(identifier("2fa_enabled"), std::string("_2fa_enabled"));
    CHECK_EQ(identifier("order total"), std::string("order_total"));
}

TEST(core, nullability_becomes_an_optional) {
    CHECK_EQ(cpp_type(column("a", ColumnType::int64)), std::string("std::int64_t"));
    CHECK_EQ(cpp_type(column("a", ColumnType::int64, true)),
             std::string("std::optional<std::int64_t>"));
    CHECK_EQ(cpp_type(column("a", ColumnType::text)), std::string("std::string"));
    CHECK_EQ(cpp_type(column("a", ColumnType::blob)), std::string("schemata::Blob"));
    CHECK_EQ(cpp_type(column("a", ColumnType::timestamp)), std::string("schemata::timestamp"));
    CHECK_EQ(cpp_type(column("a", ColumnType::boolean)), std::string("bool"));
}

// ---------------------------------------------------------------------------
// Output shape
// ---------------------------------------------------------------------------

TEST(core, one_header_per_entity_plus_a_context) {
    const auto files = emit(blog_snapshot());
    CHECK_EQ(files.size(), std::size_t{3});
    CHECK_EQ(files.back().path, std::string("Schema.h"));
    (void)file(files, "User.h");
    (void)file(files, "Post.h");
}

TEST(core, an_entity_header_holds_the_struct_and_its_members) {
    const auto  files = emit(blog_snapshot());
    const auto& user  = file(files, "User.h");

    CHECK(has(user, "namespace model {"));
    CHECK(has(user, "struct User {"));
    // Value-initialised: an entity is a plain struct the caller declares on
    // the stack, so reading one before assigning it has to be safe. Neither
    // an integer nor a chrono timestamp zeroes itself.
    CHECK(has(user, "std::int64_t id{};"));
    CHECK(has(user, "std::string email{};"));
    CHECK(has(user, "std::optional<std::string> display_name{};"));

    // describe() lives in the context header, not here.
    CHECK(!has(user, "describe"));
}

TEST(core, the_context_holds_every_describe_and_includes_every_entity) {
    const auto  files = emit(blog_snapshot());
    const auto& ctx   = file(files, "Schema.h");

    CHECK(has(ctx, "#include \"User.h\""));
    CHECK(has(ctx, "#include \"Post.h\""));
    CHECK(has(ctx, "struct schemata::Entity<model::User>"));
    CHECK(has(ctx, "struct schemata::Entity<model::Post>"));
    CHECK(has(ctx, "e.table(\"users\")"));
    CHECK(has(ctx, "m.add<model::User>();"));
}

TEST(core, column_properties_are_carried_through) {
    const auto  files = emit(blog_snapshot());
    const auto& ctx   = file(files, "Schema.h");

    CHECK(has(ctx, "SCH_KEY(e, id).identity();"));
    CHECK(has(ctx, "SCH_PROP(e, email).max_length(255).unique();"));
    CHECK(has(ctx, "SCH_PROP(e, display_name);"));
}

TEST(core, a_unique_index_on_one_column_becomes_unique_not_an_index) {
    // Both engines report a unique constraint as an index, and the DDL
    // emitter writes it as one. Scaffolding it back as an explicit index
    // would produce a model that drifts against the database it came from.
    const auto  files = emit(blog_snapshot());
    const auto& ctx   = file(files, "Schema.h");

    CHECK(has(ctx, ".unique()"));
    CHECK(!has(ctx, "UX_users_email"));
}

TEST(core, a_foreign_key_becomes_a_belongs_to_with_both_actions) {
    const auto  files = emit(blog_snapshot());
    const auto& ctx   = file(files, "Schema.h");

    CHECK(has(ctx, "e.belongs_to<model::User>(&model::Post::author_id)"));
    CHECK(has(ctx, ".on_delete(schemata::ReferentialAction::cascade)"));
    CHECK(has(ctx, ".on_update(schemata::ReferentialAction::no_action)"));
    CHECK(has(ctx, ".constraint_name(\"FK_posts_users_author_id\")"));
}

TEST(core, a_sanitised_member_uses_the_explicit_call_not_the_macro) {
    // SCH_PROP requires the member name to match the column name. When
    // sanitising changed it, the macro would name a member that does not
    // exist, so the explicit form is the only correct spelling.
    SchemaSnapshot snapshot;
    SnapshotTable  t;
    t.name = "things";
    t.columns.push_back(column("id", ColumnType::int64));
    t.columns.front().primary_key = true;
    t.columns.push_back(column("class", ColumnType::text));
    snapshot.tables.push_back(std::move(t));

    const auto  files = emit(snapshot);
    const auto& ctx   = file(files, "Schema.h");

    CHECK(has(ctx, "e.prop(\"class\", &model::Thing::class_);"));
    CHECK(!has(ctx, "SCH_PROP(e, class"));
    CHECK(has(file(files, "Thing.h"), "std::string class_{};"));
}

TEST(core, a_join_table_is_called_out) {
    SchemaSnapshot snapshot;
    SnapshotTable  t;
    t.name = "user_roles";
    t.columns.push_back(column("user_id", ColumnType::int64));
    t.columns.push_back(column("role_id", ColumnType::int64));
    t.columns[0].primary_key = true;
    t.columns[1].primary_key = true;
    t.foreign_keys.push_back(SnapshotForeignKey{
        "FK_a", {"user_id"}, "users", {"id"}, ReferentialAction::cascade,
        ReferentialAction::no_action});
    t.foreign_keys.push_back(SnapshotForeignKey{
        "FK_b", {"role_id"}, "roles", {"id"}, ReferentialAction::cascade,
        ReferentialAction::no_action});
    snapshot.tables.push_back(std::move(t));

    const auto files = emit(snapshot);
    CHECK(has(file(files, "UserRole.h"), "A join table"));
}

TEST(core, a_foreign_key_to_a_table_outside_the_snapshot_is_a_comment) {
    // Scaffolding one table of a database emitted belongs_to<User> for a key
    // pointing at a table nothing here maps, so the generated context named a
    // type no generated header declares: the output did not compile, and the
    // tool had reported success.
    SchemaSnapshot snapshot;
    SnapshotTable  t;
    t.name = "orders";
    t.columns.push_back(column("id", ColumnType::int64));
    t.columns.front().primary_key = true;
    t.columns.push_back(column("user_id", ColumnType::int64));
    t.foreign_keys.push_back(SnapshotForeignKey{"FK_orders_user",
                                                {"user_id"},
                                                "users",
                                                {"id"},
                                                ReferentialAction::no_action,
                                                ReferentialAction::no_action});
    snapshot.tables.push_back(t);

    {
        const auto  files = emit(snapshot);
        const auto& ctx   = file(files, "Schema.h");
        CHECK(!has(ctx, "e.belongs_to<"));
        CHECK(has(ctx, "Foreign key 'FK_orders_user' is not scaffolded"));
        CHECK(has(ctx, "'users'"));
        CHECK_EQ(omissions(snapshot).size(), std::size_t{1});
    }

    // Scaffold the parent as well and it is a relationship again.
    SnapshotTable users;
    users.name = "users";
    users.columns.push_back(column("id", ColumnType::int64));
    users.columns.front().primary_key = true;
    snapshot.tables.push_back(std::move(users));

    const auto  files = emit(snapshot);
    const auto& ctx   = file(files, "Schema.h");
    CHECK(has(ctx, "e.belongs_to<"));
    CHECK(omissions(snapshot).empty());
}

TEST(core, a_composite_foreign_key_is_flagged_rather_than_mis_emitted) {
    // belongs_to takes one member. Emitting a wrong single-column key would
    // be worse than saying so.
    SchemaSnapshot snapshot;
    SnapshotTable  t;
    t.name = "things";
    t.columns.push_back(column("a", ColumnType::int64));
    t.columns.front().primary_key = true;
    t.columns.push_back(column("b", ColumnType::int64));
    t.foreign_keys.push_back(SnapshotForeignKey{"FK_wide",
                                                {"a", "b"},
                                                "others",
                                                {"x", "y"},
                                                ReferentialAction::no_action,
                                                ReferentialAction::no_action});
    snapshot.tables.push_back(std::move(t));

    // Bind the vector: file() returns a reference into it, so reading
    // through the result of a temporary would dangle.
    const auto  files = emit(snapshot);
    const auto& ctx   = file(files, "Schema.h");
    CHECK(has(ctx, "Composite foreign key 'FK_wide' is not expressible yet"));
    // Matching the call rather than the bare word: the generated file's own
    // header comment explains why describe() lives there, and says
    // "belongs_to" while doing so.
    CHECK(!has(ctx, "e.belongs_to<"));
}

// ---------------------------------------------------------------------------
// Options
// ---------------------------------------------------------------------------

TEST(core, the_namespace_and_context_name_are_configurable) {
    Options options;
    options.name_space = "blog";
    options.context    = "BlogContext";

    const auto files = emit(blog_snapshot(), options);
    CHECK_EQ(files.back().path, std::string("BlogContext.h"));
    CHECK(has(file(files, "User.h"), "namespace blog {"));
    CHECK(has(files.back(), "make_blogcontext_model()"));
}

TEST(core, an_empty_namespace_puts_entities_at_global_scope) {
    Options options;
    options.name_space.clear();

    const auto files = emit(blog_snapshot(), options);
    CHECK(!has(file(files, "User.h"), "namespace"));
    CHECK(has(files.back(), "struct schemata::Entity<User>"));
}

TEST(core, the_custom_hook_is_off_by_default) {
    // An include of a file that does not exist is a build error, so it has
    // to be asked for.
    const auto plain = emit(blog_snapshot());
    CHECK(!has(file(plain, "User.h"), ".custom.inl"));

    Options options;
    options.custom_hooks = true;
    const auto hooked = emit(blog_snapshot(), options);
    CHECK(has(file(hooked, "User.h"), "#include \"User.custom.inl\""));
}

// ---------------------------------------------------------------------------
// Collations
// ---------------------------------------------------------------------------

TEST(core, a_column_that_inherits_its_table_collation_scaffolds_silently) {
    // Writing it out would be faithful and useless: every text column in the
    // schema would carry a collation, and each one would then demand a
    // per-dialect mapping nobody chose to make.
    const auto  files = emit(collated_snapshot());
    const auto& ctx   = file(files, "Schema.h");

    CHECK(has(ctx, "SCH_PROP(e, name).max_length(64);"));
}

TEST(core, a_column_that_deviates_from_its_table_keeps_its_collation) {
    // The opposite case: somebody pinned a JSON column to a binary collation
    // deliberately, and it is exactly the value an unrelated ALTER would
    // reset without saying so.
    const auto  files = emit(collated_snapshot());
    const auto& ctx   = file(files, "Schema.h");

    CHECK(has(ctx, ".collation(\"utf8mb4_bin\")"));
}

TEST(core, the_scaffolded_model_declares_what_it_read_and_nothing_else) {
    const auto  files = emit(collated_snapshot());
    const auto& ctx   = file(files, "Schema.h");

    // The engine it came from, as code.
    CHECK(has(ctx, "m.collation(\"utf8mb4_bin\", schemata::Dialect::mysql, "
                   "\"utf8mb4_bin\");"));

    // The other two, as commented lines with a question mark where the answer
    // goes. Schemata has no business filling those in: whether a collation
    // means the same thing on another engine depends on what is in the
    // column, and only its owner can say.
    CHECK(has(ctx, "// m.collation(\"utf8mb4_bin\", schemata::Dialect::sqlite, \"?\");"));
    CHECK(has(ctx, "// m.collation(\"utf8mb4_bin\", schemata::Dialect::mariadb, \"?\");"));

    // One line each, not one per column that wears it -- and nothing at all
    // for the collation every column simply inherited.
    CHECK(!has(ctx, "utf8mb4_0900_ai_ci"));
}

TEST(core, a_schema_with_no_deliberate_collation_scaffolds_none) {
    const auto  files = emit(blog_snapshot());
    const auto& ctx   = file(files, "Schema.h");

    CHECK(!has(ctx, "collation("));
}

TEST(core, metadata_is_escaped_into_the_generated_source) {
    // Every name here comes from a database the emitter did not write, and a
    // name is only a name to the server. Written through verbatim, a quote
    // ends the string literal and the rest of the name is compiled as code --
    // a column could carry a payload and the generated header would run it.
    // The quieter one is worse: a single backslash produced a header that
    // still compiled and still mapped a column, just not the one it read.
    //
    // These are all names Schemata will model. The ones it will not -- a
    // control character in a name, ill-formed UTF-8 -- are refused before
    // they reach the emitter now, and are checked separately below.
    SchemaSnapshot snapshot;

    SnapshotTable table;

    // The table name reaches a comment as well as a literal.
    table.name = "quo" + std::string(1, DQ) + "te*/ struct Boom {};";

    auto id = column("id", ColumnType::int64);
    id.primary_key = true;
    table.columns.push_back(id);

    table.columns.push_back(column("back" + std::string(1, BS) + "slash", ColumnType::text));
    table.columns.push_back(column("ends" + std::string(1, BS), ColumnType::text));
    table.columns.push_back(column("#include <cstdio>", ColumnType::text));

    auto kind = column("kind", ColumnType::text);
    kind.allowed = {"pl" + std::string(1, DQ) + "ain", "ordinary"};
    table.columns.push_back(kind);

    SnapshotIndex index;
    index.name    = "idx" + std::string(1, DQ) + "name";
    index.columns = {"back" + std::string(1, BS) + "slash"};
    table.indexes.push_back(index);

    snapshot.tables.push_back(table);

    std::string all;
    for (const auto& file : emit(snapshot, {})) {
        all += file.content;
    }

    // The quote is escaped wherever the name reaches a literal, so the
    // payload after it stays inside the string rather than becoming code.
    // The name reaches comments too, but those are `//` comments, where the
    // only thing that could end one early is a newline -- and a name holding
    // one is refused before it gets here.
    CHECK(all.find("quo" + std::string(1, BS) + std::string(1, DQ) + "te") !=
          std::string::npos);
    CHECK(all.find(std::string(1, NL) + "struct Boom") == std::string::npos);

    // Column names reach only literals and identifiers, so the raw form must
    // be absent outright. Neither can occur inside its own escaped form: the
    // escape puts a character between two the raw name has adjacent.
    CHECK(all.find("back" + std::string(1, BS) + "slash") == std::string::npos);

    // Each one is there, escaped.
    CHECK(all.find("back" + std::string(2, BS) + "slash") != std::string::npos);
    CHECK(all.find("ends" + std::string(2, BS)) != std::string::npos);
    CHECK(all.find("pl" + std::string(1, BS) + std::string(1, DQ) + "ain") != std::string::npos);
    CHECK(all.find("idx" + std::string(1, BS) + std::string(1, DQ) + "name") != std::string::npos);

    // A preprocessor directive is data, never a line of its own.
    CHECK(all.find(std::string(1, NL) + "#include <cstdio>") == std::string::npos);

    // A control byte goes out as three octal digits rather than a hex escape,
    // which in C++ takes as many hex digits as follow and would swallow the
    // next character. It reaches the emitter through an enumeration's values,
    // which are data rather than identifiers and so are not refused for it.
    SchemaSnapshot bell;
    SnapshotTable  bt;
    bt.name = "t";
    auto key = column("id", ColumnType::int64);
    key.primary_key = true;
    bt.columns.push_back(key);
    auto rings = column("rings", ColumnType::text);
    rings.allowed = {"a" + std::string(1, char{7}) + "1", "quiet"};
    bt.columns.push_back(rings);
    bell.tables.push_back(bt);

    std::string rung;
    for (const auto& file : emit(bell, {})) {
        rung += file.content;
    }
    CHECK(rung.find("a" + std::string(1, BS) + "0071") != std::string::npos);
}

TEST(core, a_column_named_after_a_macro_does_not_become_one) {
    // `identifier()` escaped keywords and stopped there, so a column named
    // NULL produced `std::optional<std::string> NULL{};` and the generated
    // header did not compile -- in any translation unit, since <string>
    // defines NULL. The scaffolder reported success and exit 0.
    //
    // <windows.h> widens it well past the standard library: `interface` and
    // `small` are macros wherever it reached the translation unit first, and
    // it reaches a great many of them.
    SchemaSnapshot snapshot;
    SnapshotTable  table;
    table.name = "t";

    auto id = column("id", ColumnType::int64);
    id.primary_key = true;
    table.columns.push_back(id);

    for (const auto* name : {"NULL", "errno", "stdout", "EOF", "interface", "small",
                             "min", "max", "DELETE", "ERROR", "unix"}) {
        table.columns.push_back(column(name, ColumnType::text));
    }

    // Function-like macros are deliberately not escaped: one expands only
    // when the next token is `(`, so `std::string assert{};` is a perfectly
    // good member and suffixing it would be noise in every generated header.
    table.columns.push_back(column("assert", ColumnType::text));
    table.columns.push_back(column("offsetof", ColumnType::text));

    snapshot.tables.push_back(table);

    std::string all;
    for (const auto& file : emit(snapshot, {})) {
        all += file.content;
    }

    for (const auto* name : {"NULL", "errno", "stdout", "EOF", "interface", "small",
                             "min", "max", "DELETE", "ERROR", "unix"}) {
        // Declared under the escaped spelling ...
        CHECK(all.find(std::string(" ") + name + "_{};") != std::string::npos);
        // ... and never under the bare one, which would be the macro.
        CHECK(all.find(std::string(" ") + name + "{};") == std::string::npos);
    }

    CHECK(all.find(" assert{};") != std::string::npos);
    CHECK(all.find(" offsetof{};") != std::string::npos);

    // The database name is untouched: the mapping is what makes the escaped
    // member still read the right column.
    CHECK(all.find("\"NULL\"") != std::string::npos);
}

TEST(core, a_column_named_after_a_limits_or_errno_macro_does_not_become_one) {
    // The list above claimed the standard libraries and held `errno`, `EOF`
    // and `SEEK_SET` -- but not `EDOM`, `ERANGE`, `INT_MAX` or `CHAR_BIT`,
    // which `<string>` and `<cstdint>` bring into every generated header. A
    // column named after any of them produced `std::int64_t 33{};` and a
    // header that did not compile anywhere, with no consumer header involved.
    //
    // The `<windows.h>` half was short too: the GDI and floating-point error
    // codes, the calling-convention macros, and the upper-case `FAR`, `NEAR`
    // and `PASCAL` beside the lower-case ones it already had. `FAR` expands to
    // nothing, so `std::optional<std::int64_t> FAR{};` loses its name
    // entirely.
    for (const char* name :
         {"EDOM",     "ERANGE",   "EILSEQ",     "EINVAL",      "INT_MAX",  "INT_MIN",
          "UINT_MAX", "LONG_MAX", "LLONG_MIN",  "ULLONG_MAX",  "CHAR_BIT", "SCHAR_MIN",
          "SIZE_MAX", "PTRDIFF_MIN", "INT8_MIN", "UINT64_MAX", "INTMAX_MAX", "WCHAR_MAX",
          "WINT_MIN", "SIG_ATOMIC_MAX", "FILENAME_MAX", "FOPEN_MAX", "L_tmpnam", "TMP_MAX",
          "MB_LEN_MAX", "MB_CUR_MAX", "CLOCKS_PER_SEC",
          "ABSOLUTE", "RELATIVE", "TRANSPARENT", "OPAQUE",   "DOMAIN",   "SING",
          "OVERFLOW", "UNDERFLOW", "TLOSS",     "PLOSS",       "CALLBACK", "WINAPI",
          "APIENTRY", "FAR",      "NEAR",       "PASCAL",      "CDECL"}) {
        CHECK_EQ(identifier(name), std::string(name) + "_");
    }

    // Case still matters: a lower-case spelling is not the macro, and the
    // ordinary name a person would give such a column is left alone.
    CHECK_EQ(identifier("domain"), std::string("domain"));
    CHECK_EQ(identifier("overflow"), std::string("overflow"));
    CHECK_EQ(identifier("int_max"), std::string("int_max"));
}

TEST(core, a_collation_is_held_to_the_rules_before_it_reaches_the_factory) {
    // Every table, column, index and foreign-key name was checked before it
    // was emitted, and the collation was not -- though it reaches the
    // generated source twice. The entity's describe() escaped it; the model
    // factory pasted it between quotes as it came.
    //
    // A collation name is an arbitrary string to SQLite, so three ordinary
    // databases broke that three ways, all reported as success: `my-coll`
    // scaffolded into a factory that throws the moment it is called, since
    // Collations::add takes bare words only; a newline broke the string
    // literal and the header did not compile; and a crafted name closed the
    // literal and ran its own statement inside make_schema_model().
    const auto refuse = [](std::string collation) {
        SchemaSnapshot snapshot;
        snapshot.dialect = Dialect::sqlite;

        SnapshotTable t;
        t.name  = "t";
        auto id = column("id", ColumnType::int64);
        id.primary_key = true;
        t.columns.push_back(id);
        auto name      = column("name", ColumnType::text);
        name.collation = std::move(collation);
        t.columns.push_back(name);
        snapshot.tables.push_back(t);

        try {
            (void)emit(snapshot, {});
        } catch (const schemata::schema_error& e) {
            return std::string(e.what());
        }
        return std::string{};
    };

    {
        const auto said = refuse("my-coll");
        CHECK(!said.empty());
        CHECK(said.find("collation") != std::string::npos);
        CHECK(said.find("t.name") != std::string::npos);
        CHECK(said.find("bare word") != std::string::npos);
    }
    CHECK(!refuse("nl" + std::string(1, NL) + "int injected = 2;").empty());
    CHECK(!refuse("NOCASE" + std::string(1, DQ) +
                  ", schemata::Dialect::sqlite, " + std::string(1, DQ) + "NOCASE" +
                  std::string(1, DQ) + "); std::puts(" + std::string(1, DQ) + "INJECTED" +
                  std::string(1, DQ) + "); //")
               .empty());

    // A collation the scaffolder does not emit is not its business. One on a
    // column that is not text is dropped rather than written, so a name there
    // that Collations::add would refuse must not refuse the schema.
    {
        SchemaSnapshot snapshot;
        snapshot.dialect = Dialect::sqlite;
        SnapshotTable t;
        t.name  = "t";
        auto id = column("id", ColumnType::int64);
        id.primary_key = true;
        id.collation   = "not-emitted";
        t.columns.push_back(id);
        snapshot.tables.push_back(t);
        CHECK_NOTHROW((void)emit(snapshot, {}));
    }

    // And an ordinary collation still reaches both places.
    const auto  files = emit(collated_snapshot());
    const auto& ctx   = file(files, "Schema.h");
    CHECK(has(ctx, ".collation(\"utf8mb4_bin\")"));
    CHECK(has(ctx, "m.collation(\"utf8mb4_bin\", schemata::Dialect::mysql, \"utf8mb4_bin\");"));
}

TEST(core, a_schema_the_model_would_refuse_is_refused_when_it_is_read) {
    // The scaffolder applied its collision guard and nothing else, so it
    // reported success on databases whose model validate() immediately
    // refuses. The consumer found out at run time, a compile and a link away
    // from the schema that caused it, with nothing pointing back.
    //
    // Every name below is a legal database object. That is exactly why this
    // has to be said when reading: the engines permit more than Schemata can
    // model portably, and the reader is the only place that sees both.
    const auto refuse = [](SnapshotTable table, Dialect dialect) {
        SchemaSnapshot snapshot;
        snapshot.dialect = dialect;
        auto id = column("id", ColumnType::int64);
        id.primary_key = true;
        table.columns.insert(table.columns.begin(), id);
        snapshot.tables.push_back(std::move(table));
        try {
            (void)emit(snapshot, {});
        } catch (const schemata::schema_error& e) {
            return std::string(e.what());
        }
        return std::string{};
    };

    // A control character in a column name. MySQL accepts all of these.
    {
        SnapshotTable t;
        t.name = "t";
        t.columns.push_back(column("new" + std::string(1, NL) + "line", ColumnType::text));
        const auto said = refuse(t, Dialect::mysql);
        CHECK(!said.empty());
        CHECK(said.find("control character") != std::string::npos);
    }

    // A trailing space on a table name. SQLite accepts it.
    {
        SnapshotTable t;
        t.name = "trailing space ";
        t.columns.push_back(column("v", ColumnType::text));
        const auto said = refuse(t, Dialect::sqlite);
        CHECK(!said.empty());
        CHECK(said.find("space") != std::string::npos);
    }

    // Ill-formed UTF-8, which MySQL takes and then silently truncates -- so
    // the model would ask for one name and the database would hold another,
    // forever.
    {
        SnapshotTable t;
        t.name = "t";
        t.columns.push_back(column("caf" + std::string(1, static_cast<char>(0xE9)),
                                   ColumnType::text));
        const auto said = refuse(t, Dialect::mysql);
        CHECK(!said.empty());
        CHECK(said.find("UTF-8") != std::string::npos);
    }

    // An enumeration value holding a quote or a backslash: the engines escape
    // those differently, so the column would accept different values on each.
    {
        SnapshotTable t;
        t.name = "t";
        auto v = column("v", ColumnType::text);
        v.allowed = {"a" + std::string(1, BS) + "b", "plain"};
        t.columns.push_back(v);
        const auto said = refuse(t, Dialect::mysql);
        CHECK(!said.empty());
        CHECK(said.find("backslash") != std::string::npos);
    }

    // And an index name is checked like any other.
    {
        SnapshotTable t;
        t.name = "t";
        t.columns.push_back(column("v", ColumnType::text));
        SnapshotIndex ix;
        ix.name    = "idx" + std::string(1, NL) + "broken";
        ix.columns = {"v"};
        t.indexes.push_back(ix);
        const auto said = refuse(t, Dialect::mysql);
        CHECK(!said.empty());
        CHECK(said.find("control character") != std::string::npos);
    }

    // Nothing here refuses an ordinary schema, which is the half that matters
    // most: a guard that fires on real databases is worse than none.
    {
        SnapshotTable t;
        t.name = "order_line";
        t.columns.push_back(column("sku", ColumnType::text));
        auto status = column("status", ColumnType::text);
        status.allowed = {"new", "shipped", "cancelled"};
        t.columns.push_back(status);
        SnapshotIndex ix;
        ix.name    = "IX_order_line_sku";
        ix.columns = {"sku"};
        t.indexes.push_back(ix);
        CHECK(refuse(t, Dialect::mysql).empty());
        CHECK(refuse(t, Dialect::sqlite).empty());
    }
}

TEST(core, a_unique_index_keeps_the_name_the_database_gave_it) {
    // .unique() renders as an index named by convention, so scaffolding a
    // hand-named unique constraint to .unique() asked for a different index
    // than the one that was read. Diffed back against the schema it came from
    // that is a create and a drop, both destructive, so ensure_schema refuses
    // the whole diff and verify_schema never goes clean -- for a model
    // scaffolded from that very database. Real schemas name their unique
    // constraints, so this is the ordinary case rather than the exotic one.
    SchemaSnapshot snapshot;

    SnapshotTable table;
    table.name = "challenges";

    auto id = column("id", ColumnType::int64);
    id.primary_key = true;
    table.columns.push_back(id);
    table.columns.push_back(column("name", ColumnType::text));
    table.columns.push_back(column("slug", ColumnType::text));

    SnapshotIndex named;
    named.name    = "uq_challenge_name";
    named.unique  = true;
    named.columns = {"name"};
    table.indexes.push_back(named);

    // The other one is named exactly as .unique() would render it, so it
    // should still scaffold to .unique() rather than to a redundant index.
    SnapshotIndex conventional;
    conventional.name    = "UX_challenges_slug";
    conventional.unique  = true;
    conventional.columns = {"slug"};
    table.indexes.push_back(conventional);

    snapshot.tables.push_back(table);

    std::string all;
    for (const auto& file : emit(snapshot, {})) {
        all += file.content;
    }

    // The database's own name survives, as a declared index.
    CHECK(all.find("\"uq_challenge_name\"") != std::string::npos);

    // And the one the convention already covers stays a column option, so
    // nothing is said twice.
    CHECK(all.find("UX_challenges_slug") == std::string::npos);
    CHECK(all.find(".unique()") != std::string::npos);
}

TEST(core, a_non_ascii_name_keeps_enough_of_itself_to_stay_distinct) {
    // Every non-ASCII *byte* used to become a single underscore, so the six
    // bytes of a two-character CJK name became '______' -- and so did the
    // next one. The collision guard then refused the schema, correctly on the
    // evidence it had, and its message blamed the schema for what was really
    // a property of the mangling.
    //
    // That is not an exotic case. It meant a Japanese, Chinese, Korean,
    // Russian, Greek, Hebrew, Arabic or Thai schema with two same-length
    // non-ASCII columns in any one table could not be scaffolded at all.
    const auto a = identifier("\xE5\x90\x8D\xE5\x89\x8D");  // U+540D U+524D
    const auto b = identifier("\xE4\xBD\x8F\xE6\x89\x80");  // U+4F4F U+6240

    CHECK(a != b);
    CHECK_EQ(a, std::string("u00540Du00524D"));
    CHECK_EQ(b, std::string("u004F4Fu006240"));

    // Accented Latin keeps its ASCII letters, so the name is still readable.
    CHECK_EQ(identifier("pr\xC3\xA9nom"), std::string("pru0000E9nom"));
    CHECK(identifier("pr\xC3\xA9nom") != identifier("pr\xC3\xA8nom"));

    // ASCII punctuation still becomes an underscore. Spelling a hyphen out
    // would make every ordinary name worse to fix a problem ASCII never had.
    CHECK_EQ(identifier("user-name"), std::string("user_name"));

    // Six hex digits always, so an escape needs no separator. Any separator
    // would be an underscore, and one beside a real underscore in the name
    // would produce '__', which C++ reserves to the implementation everywhere.
    CHECK(identifier("\xE5\x90\x8D_\xE5\x89\x8D").find("__") == std::string::npos);

    // A table name made only of such characters used to produce the empty
    // string and fall back to 'Entity' -- and so did the next one, so both
    // wanted the same file.
    CHECK(entity_name("\xE5\x90\x8D\xE5\x89\x8D") !=
          entity_name("\xE4\xBD\x8F\xE6\x89\x80"));
    CHECK(entity_name("\xE5\x90\x8D\xE5\x89\x8D") != std::string("Entity"));

    // And the whole schema now generates rather than being refused.
    SchemaSnapshot snapshot;
    SnapshotTable  t;
    t.name = "t";
    auto id = column("id", ColumnType::int64);
    id.primary_key = true;
    t.columns.push_back(id);
    t.columns.push_back(column("\xE5\x90\x8D\xE5\x89\x8D", ColumnType::text));
    t.columns.push_back(column("\xE4\xBD\x8F\xE6\x89\x80", ColumnType::text));
    snapshot.tables.push_back(t);

    CHECK_NOTHROW((void)emit(snapshot, {}));
}

TEST(core, the_names_that_come_from_the_command_line_are_checked_too) {
    // Every name read from the database is escaped on the way into the
    // generated source. These two are not read from a database -- they come
    // from the caller, which for a pipeline means whatever is in a CI
    // variable -- and they were written through verbatim.
    //
    // That is worse than mangling: the namespace below closed the namespace,
    // declared a global and opened another one, and the tool reported success.
    SchemaSnapshot snapshot;
    SnapshotTable  t;
    t.name = "t";
    auto id = column("id", ColumnType::int64);
    id.primary_key = true;
    t.columns.push_back(id);
    snapshot.tables.push_back(t);

    const auto refuse = [&](Options options) {
        try {
            (void)emit(snapshot, options);
        } catch (const schemata::schema_error& e) {
            return std::string(e.what());
        }
        return std::string{};
    };

    {
        Options options;
        options.name_space = "x{}int*pwned=nullptr;namespace_y";
        const auto said = refuse(options);
        CHECK(!said.empty());
        CHECK(said.find("namespace") != std::string::npos);
    }
    {
        Options options;
        options.context = "1bad name!";
        const auto said = refuse(options);
        CHECK(!said.empty());
        CHECK(said.find("context name") != std::string::npos);
    }
    // A keyword is not an identifier you can use, even though it is spelled
    // like one.
    {
        Options options;
        options.context = "class";
        CHECK(!refuse(options).empty());
    }
    {
        Options options;
        options.name_space = "a::";
        CHECK(!refuse(options).empty());
    }
    {
        Options options;
        options.name_space = "::a";
        CHECK(!refuse(options).empty());
    }

    // The forms that must keep working. `a::b` was already legitimate, and
    // empty is global scope, which is a real choice.
    for (const char* ns : {"model", "a::b", "a::b::c", ""}) {
        Options options;
        options.name_space = ns;
        CHECK(refuse(options).empty());
    }
}

TEST(core, a_namespace_that_would_capture_std_or_schemata_is_refused) {
    // Every segment was checked for being an identifier, and `std` and
    // `schemata` are identifiers. But the generated struct headers name
    // `std::int64_t` and `schemata::Blob` from inside the namespace they open,
    // so `app::std` bound `std::` to `app::std` and nothing compiled -- and a
    // bare `schemata` redeclared the library's own Entity template. Exit 0 in
    // each case.
    SchemaSnapshot snapshot;
    SnapshotTable  t;
    t.name  = "t";
    auto id = column("id", ColumnType::int64);
    id.primary_key = true;
    t.columns.push_back(id);
    snapshot.tables.push_back(t);

    const auto refuse = [&](const char* ns) {
        Options options;
        options.name_space = ns;
        try {
            (void)emit(snapshot, options);
        } catch (const schemata::schema_error& e) {
            return std::string(e.what());
        }
        return std::string{};
    };

    for (const char* ns : {"std", "app::std", "std::app", "schemata", "app::schemata",
                           "a::schemata::b"}) {
        const auto said = refuse(ns);
        CHECK(!said.empty());
        CHECK(said.find("namespace") != std::string::npos);
    }
    CHECK(refuse("app::std").find("'std'") != std::string::npos);
    CHECK(refuse("app::schemata").find("'schemata'") != std::string::npos);

    // Only the exact names. Something merely beginning with one is its own
    // namespace and captures nothing.
    for (const char* ns : {"standard", "app::stdx", "schemata_model", "my::schematas"}) {
        CHECK(refuse(ns).empty());
    }
}

TEST(core, a_schema_that_cannot_be_generated_is_refused) {
    // Three ways two things became one, all of them silent. Columns differing
    // only in characters an identifier cannot hold collapsed to the same
    // member and the struct did not compile. Tables that singularise alike
    // produced two files with the same path, so writing them lost one and the
    // context header included, declared and registered the survivor twice --
    // and since a repeated add<T>() is a documented no-op, one table stayed
    // unmapped even after the build was fixed by hand.
    //
    // The docs claimed collision protection, but that is the CLI's overwrite
    // guard and it does not cover duplicates produced inside one emit().
    {
        SchemaSnapshot snapshot;
        SnapshotTable  t;
        t.name = "t";
        auto id = column("id", ColumnType::int64);
        id.primary_key = true;
        t.columns.push_back(id);
        t.columns.push_back(column("a.b", ColumnType::text));
        t.columns.push_back(column("a b", ColumnType::text));
        snapshot.tables.push_back(t);
        CHECK_THROWS_AS(emit(snapshot, {}), schemata::schema_error);
    }
    {
        // page and pages both singularise to Page.
        SchemaSnapshot snapshot;
        for (const char* name : {"page", "pages"}) {
            SnapshotTable t;
            t.name = name;
            auto id = column("id", ColumnType::int64);
            id.primary_key = true;
            t.columns.push_back(id);
            snapshot.tables.push_back(t);
        }
        CHECK_THROWS_AS(emit(snapshot, {}), schemata::schema_error);
    }
    {
        SchemaSnapshot snapshot;
        SnapshotTable  t;
        t.name = "schemas";  // -> Schema, which is the default context name
        auto id = column("id", ColumnType::int64);
        id.primary_key = true;
        t.columns.push_back(id);
        snapshot.tables.push_back(t);
        CHECK_THROWS_AS(emit(snapshot, {}), schemata::schema_error);

        // And renaming the context is the way out, as the message says.
        Options options;
        options.context = "Db";
        CHECK_NOTHROW(emit(snapshot, options));
    }
}

TEST(core, names_that_differ_only_in_case_are_refused_as_one_file) {
    // The collision guard compared names exactly, and `OrderItem` and
    // `Orderitem` are two different C++ identifiers -- but `OrderItem.h` and
    // `Orderitem.h` are one file on Windows and on macOS, which is where this
    // runs. Writing both kept one, and the context header went on including,
    // declaring and registering an entity whose struct was no longer there.
    // Scaffolded with exit 0; did not compile.
    const auto tables = [](std::initializer_list<const char*> names) {
        SchemaSnapshot snapshot;
        for (const char* name : names) {
            SnapshotTable t;
            t.name  = name;
            auto id = column("id", ColumnType::int64);
            id.primary_key = true;
            t.columns.push_back(id);
            snapshot.tables.push_back(t);
        }
        return snapshot;
    };
    const auto refuse = [](const SchemaSnapshot& snapshot, Options options = {}) {
        try {
            (void)emit(snapshot, options);
        } catch (const schemata::schema_error& e) {
            return std::string(e.what());
        }
        return std::string{};
    };

    // A plural and a run-together singular, which an ordinary schema holds.
    {
        const auto said = refuse(tables({"order_items", "orderitems"}));
        CHECK(!said.empty());
        // Both spellings, so the reader can see that they are not the same
        // name and why they are still the same file.
        CHECK(said.find("'OrderItem'") != std::string::npos);
        CHECK(said.find("'Orderitem'") != std::string::npos);
        CHECK(said.find("case") != std::string::npos);
    }

    // Punctuation dropped on the way to PascalCase: `AbC` and `Abc`.
    CHECK(!refuse(tables({"ab_c", "abc"})).empty());

    // A code point's escape beside a name that happens to spell the same
    // escape in lower case: `U0000E9` and `U0000e9`.
    CHECK(!refuse(tables({"\xC3\xA9", "u0000e9"})).empty());

    // The context file collides the same way. `--context user` beside a
    // `users` table wrote `User.h` over `user.h`.
    {
        Options options;
        options.context = "user";
        const auto said = refuse(tables({"users"}), options);
        CHECK(!said.empty());
        CHECK(said.find("'User'") != std::string::npos);
        CHECK(said.find("'user'") != std::string::npos);
    }

    // Names that differ in more than case are still distinct files.
    CHECK(refuse(tables({"order_items", "orders"})).empty());
    {
        Options options;
        options.context = "Users";  // entity is User; files differ by an s
        CHECK(refuse(tables({"users"}), options).empty());
    }
}

// ---------------------------------------------------------------------------
// Declared types
// ---------------------------------------------------------------------------

namespace {

/// A column as the reader reports it: the engine's reading in `type`, and the
/// text the schema declared in `declared_type`.
SnapshotColumn declared(std::string name, std::string declared_type, ColumnType type,
                        bool nullable = true) {
    auto c          = column(std::move(name), type, nullable);
    c.declared_type = std::move(declared_type);
    return c;
}

/// Where `fragment` first appears in a generated file, or npos.
std::size_t at(const GeneratedFile& f, std::string_view fragment) {
    return f.content.find(fragment);
}

} // namespace

TEST(core, a_sqlite_column_scaffolds_from_the_type_it_was_declared_with) {
    // SQLite keeps an affinity rather than a type, and DATETIME, DATE,
    // TIMESTAMP and BOOLEAN all have NUMERIC affinity -- the same as DECIMAL.
    // The scaffold mapped the affinity, so every one of them became a double:
    // a stored '2019-03-18 14:45:10' read back as 2019, and a stored 'true'
    // failed the whole query. JSON, UUID, MONEY and the rest went the same way.
    SchemaSnapshot snapshot;
    snapshot.dialect = Dialect::sqlite;

    SnapshotTable t;
    t.name  = "customers";
    auto id = declared("id", "INTEGER", ColumnType::int64, false);
    id.primary_key = true;
    t.columns.push_back(id);
    t.columns.push_back(declared("created_at", "DATETIME", ColumnType::decimal));
    t.columns.push_back(declared("paid_at", "TIMESTAMP", ColumnType::decimal));
    t.columns.push_back(declared("birthday", "DATE", ColumnType::decimal));
    t.columns.push_back(declared("is_active", "BOOLEAN", ColumnType::decimal, false));
    t.columns.push_back(declared("verified", "bool", ColumnType::decimal));
    auto price      = declared("price", "NUMERIC(10,2)", ColumnType::decimal, false);
    price.precision = 10;
    price.scale     = 2;
    t.columns.push_back(price);
    t.columns.push_back(declared("weight", "REAL", ColumnType::real));
    t.columns.push_back(declared("visits", "BIGINT", ColumnType::int64));
    t.columns.push_back(declared("name", "TEXT", ColumnType::text, false));
    for (const char* other : {"TIME", "JSON", "UUID", "MONEY", "STRING"}) {
        t.columns.push_back(declared(std::string("t_") + other, other, ColumnType::decimal));
    }
    snapshot.tables.push_back(t);

    const auto  files  = emit(snapshot);
    const auto& entity = file(files, "Customer.h");
    const auto& ctx    = file(files, "Schema.h");

    CHECK(has(entity, "std::optional<schemata::timestamp> created_at{};"));
    CHECK(has(entity, "std::optional<schemata::timestamp> paid_at{};"));
    CHECK(has(entity, "std::optional<schemata::date> birthday{};"));
    CHECK(has(entity, "bool is_active{};"));
    CHECK(has(entity, "std::optional<bool> verified{};"));
    for (const char* other : {"TIME", "JSON", "UUID", "MONEY", "STRING"}) {
        CHECK(has(entity, std::string("std::optional<std::string> t_") + other + "{};"));
    }

    // What was already right stays right: a declared decimal keeps its digits,
    // and the types SQLite's own rules name exactly are read as before.
    CHECK(has(entity, "double price{};"));
    CHECK(has(ctx, "SCH_PROP(e, price).decimal(10, 2);"));
    CHECK(has(entity, "std::optional<double> weight{};"));
    CHECK(has(entity, "std::optional<std::int64_t> visits{};"));
    CHECK(has(entity, "std::string name{};"));

    // And nothing that is not a decimal claims to be one.
    CHECK(!has(ctx, ".decimal(10, 0)"));
}

TEST(core, an_untyped_sqlite_column_scaffolds_to_text_and_says_why) {
    // A column declared with no type has BLOB affinity, which only means
    // SQLite converts nothing: an integer stays an integer and text stays
    // text. Scaffolded as a Blob, 13316 came back as the bytes of "13316", and
    // writing through the member changed a stored integer into a blob under
    // the application that owned it. ANY, in a STRICT table, is the same.
    SchemaSnapshot snapshot;
    snapshot.dialect = Dialect::sqlite;

    SnapshotTable t;
    t.name   = "settings";
    auto key = declared("key", "TEXT", ColumnType::text, false);
    key.primary_key = true;
    t.columns.push_back(key);
    t.columns.push_back(declared("value", "", ColumnType::blob));
    t.columns.push_back(declared("extra", "ANY", ColumnType::decimal));
    t.columns.push_back(declared("payload", "BLOB", ColumnType::blob));
    snapshot.tables.push_back(t);

    const auto  files  = emit(snapshot);
    const auto& entity = file(files, "Setting.h");

    const auto value = at(entity, "std::optional<std::string> value{};");
    const auto extra = at(entity, "std::optional<std::string> extra{};");
    CHECK(value != std::string::npos);
    CHECK(extra != std::string::npos);

    // Said right above the member it explains, so whoever reads the struct
    // knows the column can hold anything before trusting it to hold text.
    const auto untyped = at(entity, "// 'value' has no declared type, so SQLite stores whatever");
    const auto any     = at(entity, "// 'extra' is declared ANY, so SQLite stores whatever");
    CHECK(untyped != std::string::npos && untyped < value);
    CHECK(any != std::string::npos && value < any && any < extra);

    // A column declared BLOB asked for bytes, and still gets them.
    CHECK(has(entity, "std::optional<schemata::Blob> payload{};"));
}

TEST(core, a_tinyint1_column_stays_bool_and_says_what_it_refuses) {
    // TINYINT(1) is how both servers spell a boolean, and also a column that
    // can hold 5. Scaffolding an integer instead would make the model emit
    // TINYINT and MODIFY the application's column; bool is right, provided
    // whoever reads the header knows what it does with a 5.
    SchemaSnapshot snapshot;
    snapshot.dialect = Dialect::mysql;

    SnapshotTable t;
    t.name  = "flags";
    auto id = declared("id", "int", ColumnType::int32, false);
    id.primary_key = true;
    t.columns.push_back(id);
    t.columns.push_back(declared("flag", "tinyint(1)", ColumnType::boolean));
    t.columns.push_back(declared("level", "tinyint", ColumnType::int8));
    snapshot.tables.push_back(t);

    const auto  files  = emit(snapshot);
    const auto& entity = file(files, "Flag.h");

    const auto flag = at(entity, "std::optional<bool> flag{};");
    const auto note = at(entity, "// 'flag' is TINYINT(1)");
    CHECK(flag != std::string::npos);
    CHECK(note != std::string::npos && note < flag);

    // Only on the column that is one.
    CHECK(!has(entity, "'level' is"));
}

// ---------------------------------------------------------------------------
// Defaults
// ---------------------------------------------------------------------------

TEST(core, a_literal_default_becomes_the_members_starting_value) {
    // An insert binds every column, and a scaffolded member started out
    // value-initialised -- so a new entity inserted is_active 0 and status ''
    // where the application's own INSERT got 1 and 'new'. A default that is a
    // plain literal is now where the member starts, so a freshly constructed
    // entity holds what the application expects of a new row.
    SchemaSnapshot snapshot;
    snapshot.dialect = Dialect::sqlite;

    SnapshotTable t;
    t.name  = "orders";
    auto id = declared("id", "INTEGER", ColumnType::int64, false);
    id.primary_key = true;
    t.columns.push_back(id);

    const auto with_default = [&](SnapshotColumn c, std::string sql) {
        c.default_sql = std::move(sql);
        t.columns.push_back(std::move(c));
    };
    with_default(declared("is_active", "BOOLEAN", ColumnType::decimal, false), "1");
    with_default(declared("archived", "BOOLEAN", ColumnType::decimal), "FALSE");
    with_default(declared("status", "TEXT", ColumnType::text, false), "'new'");
    with_default(declared("note", "TEXT", ColumnType::text), "'it''s'");
    with_default(declared("qty", "INTEGER", ColumnType::int64, false), "5");
    with_default(declared("delta", "INTEGER", ColumnType::int64), "-2");
    with_default(declared("balance", "REAL", ColumnType::real, false), "0.0");
    with_default(declared("ratio", "REAL", ColumnType::real), "1");
    with_default(declared("created_at", "DATETIME", ColumnType::decimal), "CURRENT_TIMESTAMP");
    with_default(declared("stamp", "TEXT", ColumnType::text),
                 "strftime('%Y-%m-%dT%H:%M:%fZ', 'now')");
    snapshot.tables.push_back(t);

    const auto  files  = emit(snapshot);
    const auto& entity = file(files, "Order.h");
    const auto& ctx    = file(files, "Schema.h");

    CHECK(has(entity, "bool is_active = true;"));
    CHECK(has(entity, "std::optional<bool> archived = false;"));
    CHECK(has(entity, "std::string status = \"new\";"));
    CHECK(has(entity, "std::optional<std::string> note = \"it's\";"));
    CHECK(has(entity, "std::int64_t qty = 5;"));
    CHECK(has(entity, "std::optional<std::int64_t> delta = -2;"));
    CHECK(has(entity, "double balance = 0.0;"));
    CHECK(has(entity, "std::optional<double> ratio = 1.0;"));

    // What the database works out for itself is not a value C++ can start
    // with. Left as it was, and said so.
    CHECK(has(entity, "std::optional<schemata::timestamp> created_at{};"));
    CHECK(has(entity, "// 'created_at' defaults to CURRENT_TIMESTAMP in the database"));
    CHECK(has(entity, "std::optional<std::string> stamp{};"));

    // The default is still the schema's, and still declared there.
    CHECK(has(ctx, ".default_sql(\"CURRENT_TIMESTAMP\")"));
    CHECK(has(ctx, "SCH_PROP(e, is_active).default_sql(\"1\");"));
}

TEST(core, a_starting_value_is_written_so_it_compiles_quietly_for_every_type) {
    // The generated header is compiled at the consumer's warning level, and a
    // literal that narrows inside std::optional's constructor warns there.
    SchemaSnapshot snapshot;
    snapshot.dialect = Dialect::mysql;

    SnapshotTable t;
    t.name  = "widths";
    auto id = declared("id", "int", ColumnType::int32, false);
    id.primary_key = true;
    t.columns.push_back(id);

    const auto with_default = [&](std::string name, ColumnType type, bool nullable,
                                  std::string sql) {
        auto c        = declared(std::move(name), "", type, nullable);
        c.default_sql = std::move(sql);
        t.columns.push_back(std::move(c));
    };
    with_default("narrow", ColumnType::int8, true, "-3");
    with_default("tiny", ColumnType::uint8, false, "7");
    with_default("huge", ColumnType::uint64, true, "18446744073709551615");
    with_default("level", ColumnType::real32, false, "0.5");
    with_default("unsigned_negative", ColumnType::uint16, true, "-1");
    with_default("flag", ColumnType::boolean, false, "5");
    snapshot.tables.push_back(t);

    const auto  files  = emit(snapshot);
    const auto& entity = file(files, "Width.h");

    CHECK(has(entity, "std::optional<std::int8_t> narrow = std::int8_t{-3};"));
    CHECK(has(entity, "std::uint8_t tiny = 7u;"));
    CHECK(has(entity, "std::optional<std::uint64_t> huge = std::uint64_t{18446744073709551615u};"));
    CHECK(has(entity, "float level = 0.5f;"));

    // A literal the member cannot hold is not bent into one.
    CHECK(has(entity, "std::optional<std::uint16_t> unsigned_negative{};"));
    CHECK(has(entity, "bool flag{};"));
}

// ---------------------------------------------------------------------------
// What a model cannot hold
// ---------------------------------------------------------------------------

TEST(core, a_virtual_table_and_its_shadow_tables_are_not_scaffolded) {
    // Every table the reader listed became an entity, FTS5's included: one
    // with no primary key and five its module owns. The model failed
    // validate(), and the scaffold had reported success.
    SchemaSnapshot snapshot;
    snapshot.dialect = Dialect::sqlite;

    SnapshotTable notes;
    notes.name = "notes";
    auto id    = column("id", ColumnType::int64);
    id.primary_key = true;
    notes.columns.push_back(id);
    snapshot.tables.push_back(notes);

    SnapshotTable fts;
    fts.name          = "notes_fts";
    fts.virtual_table = true;
    fts.columns.push_back(declared("title", "", ColumnType::blob));
    snapshot.tables.push_back(fts);

    SnapshotTable data;
    data.name      = "notes_fts_data";
    data.shadow_of = "notes_fts";
    data.columns.push_back(id);
    snapshot.tables.push_back(data);

    const auto files = emit(snapshot);
    CHECK_EQ(files.size(), std::size_t{2});
    const auto& ctx = file(files, "Schema.h");
    CHECK(!has(ctx, "NotesFt"));

    // Said where the entities would have been, and to whoever ran the tool.
    CHECK(has(ctx, "'notes_fts' is a virtual table"));
    CHECK(has(ctx, "'notes_fts_data' is a shadow table of 'notes_fts'"));

    const auto left_out = omissions(snapshot);
    CHECK_EQ(left_out.size(), std::size_t{2});
    for (const auto& line : left_out) {
        CHECK(line.find("notes_fts") != std::string::npos);
    }
}

TEST(core, an_index_the_model_cannot_express_is_left_as_a_comment) {
    // An index over an expression reads back with a column named "", and one
    // over a generated column names a column the table does not report. Both
    // were written as e.index(...), which validate() refuses, and an index
    // over unbounded text is one MySQL cannot build whole at all.
    SchemaSnapshot snapshot;
    snapshot.dialect = Dialect::sqlite;

    SnapshotTable t;
    t.name  = "customers";
    auto id = column("id", ColumnType::int64);
    id.primary_key = true;
    t.columns.push_back(id);
    t.columns.push_back(column("email", ColumnType::text, true));
    // Named rather than positional: SnapshotIndex has grown fields, and the
    // positional form both moves silently under it and is one GCC refuses
    // under -Werror=missing-field-initializers.
    const auto index = [](std::string name, std::vector<std::string> columns) {
        SnapshotIndex ix;
        ix.name    = std::move(name);
        ix.columns = std::move(columns);
        return ix;
    };
    // An expression reads back as a column with no name, which is how the
    // scaffolder sees one whatever the reader also flags.
    t.indexes.push_back(index("ix_customers_email_lower", {""}));
    t.indexes.push_back(index("ix_customers_domain", {"email_domain"}));
    t.indexes.push_back(index("ix_customers_email", {"email"}));
    snapshot.tables.push_back(t);

    {
        const auto  files = emit(snapshot);
        const auto& ctx   = file(files, "Schema.h");
        CHECK(!has(ctx, "e.index({\"\"}"));
        CHECK(!has(ctx, "e.index({\"email_domain\"}"));
        CHECK(has(ctx, "// Index 'ix_customers_email_lower' is not scaffolded"));
        CHECK(has(ctx, "// Index 'ix_customers_domain' is not scaffolded"));
        CHECK(has(ctx, "e.index({\"email\"}, false, \"ix_customers_email\");"));
        CHECK_EQ(omissions(snapshot).size(), std::size_t{2});
    }

    // The same text index, on a server. MySQL refuses to index TEXT without a
    // prefix length, which a model cannot declare, so the one it was read with
    // is left out too -- and only there.
    snapshot.dialect = Dialect::mysql;
    {
        const auto  files = emit(snapshot);
        const auto& ctx   = file(files, "Schema.h");
        CHECK(!has(ctx, "e.index({\"email\"}"));
        CHECK(has(ctx, "// Index 'ix_customers_email' is not scaffolded"));
        CHECK_EQ(omissions(snapshot).size(), std::size_t{3});
    }
}

TEST(core, a_schema_whose_model_validate_refuses_is_refused_with_every_problem) {
    // The scaffolder applied its own name checks and nothing else, so a table
    // with no primary key and a DECIMAL(19,4) both scaffolded with exit 0 --
    // into a model validate() refused the first time it ran. Everything the
    // model rules say is now said before any file is written, all at once.
    SchemaSnapshot snapshot;
    snapshot.dialect = Dialect::mysql;

    SnapshotTable keyless;
    keyless.name = "nopk";
    keyless.columns.push_back(column("x", ColumnType::int32, true));
    snapshot.tables.push_back(keyless);

    SnapshotTable money;
    money.name  = "ledger";
    auto id     = column("id", ColumnType::int64);
    id.primary_key = true;
    money.columns.push_back(id);
    auto amount      = column("amount", ColumnType::decimal);
    amount.precision = 19;
    amount.scale     = 4;
    money.columns.push_back(amount);
    snapshot.tables.push_back(money);

    std::string said;
    try {
        (void)emit(snapshot);
    } catch (const schemata::schema_error& e) {
        said = e.what();
    }
    CHECK(!said.empty());
    CHECK(said.find("'nopk' has no primary key") != std::string::npos);
    CHECK(said.find("ledger.amount") != std::string::npos);
    CHECK(said.find("19 digits") != std::string::npos);
    CHECK(said.find("2 problem(s)") != std::string::npos);
}

TEST(core, a_generated_server_column_is_left_out_of_the_entity_with_a_comment) {
    // A generated column was mapped like any other, so every insert through
    // the entity named it: MySQL refuses that outright (3105) and MariaDB
    // ignores the value with an error (1906). The model has no read-only
    // column, so the member is not written at all.
    SchemaSnapshot snapshot;
    snapshot.dialect = Dialect::mysql;

    SnapshotTable t;
    t.name  = "every_type";
    auto id = column("k", ColumnType::int32);
    id.primary_key = true;
    t.columns.push_back(id);
    auto code        = column("code", ColumnType::text, true);
    code.max_length  = 36;
    t.columns.push_back(code);
    auto virtual_one       = column("t_gen_v", ColumnType::text, true);
    virtual_one.max_length = 40;
    virtual_one.generated  = true;
    t.columns.push_back(virtual_one);
    auto stored      = column("t_gen_s", ColumnType::int32, true);
    stored.generated = true;
    t.columns.push_back(stored);
    snapshot.tables.push_back(t);

    const auto  files  = emit(snapshot);
    const auto& entity = file(files, "EveryType.h");
    const auto& ctx    = file(files, "Schema.h");

    CHECK(!has(entity, " t_gen_v{"));
    CHECK(!has(entity, " t_gen_s{"));
    CHECK(!has(ctx, "t_gen_v)"));
    CHECK(!has(ctx, "t_gen_s)"));
    CHECK(has(entity, "// 't_gen_v' is a generated column"));
    CHECK(has(entity, "// 't_gen_s' is a generated column"));
    CHECK(has(entity, "std::optional<std::string> code{};"));
    CHECK_EQ(omissions(snapshot).size(), std::size_t{2});
}

TEST(core, a_check_is_scaffolded_back_onto_the_column_it_was_declared_on) {
    // SQLite is the only engine that records which column a CHECK was written
    // beside, and where it did, the generated model says so the same way.
    SchemaSnapshot snapshot;
    snapshot.dialect = Dialect::sqlite;

    SnapshotTable characters;
    characters.name = "characters";
    characters.columns.push_back(column("id", ColumnType::int64));
    characters.columns.front().primary_key = true;
    characters.columns.front().identity    = true;
    characters.columns.push_back(column("level", ColumnType::int64));
    characters.checks.push_back(SnapshotCheck{"", "level", "level >= 1"});
    snapshot.tables.push_back(std::move(characters));

    const auto  files = emit(snapshot);
    const auto& ctx   = file(files, "Schema.h");

    CHECK(has(ctx, ".check(\"level >= 1\")"));
    CHECK(!has(ctx, "e.check("));
}

TEST(core, a_check_over_the_row_is_scaffolded_with_a_name_to_change) {
    // A table constraint, and one the database never named -- which is every
    // one SQLite holds unless the migration that wrote it said CONSTRAINT. It
    // has to be given a name to be emitted at all, and the name it is given
    // says nothing, on purpose: it is not what the constraint is recognised
    // by, so it is safe to rename and worth renaming.
    SchemaSnapshot snapshot;
    snapshot.dialect = Dialect::sqlite;

    SnapshotTable bookings;
    bookings.name = "bookings";
    bookings.columns.push_back(column("id", ColumnType::int64));
    bookings.columns.front().primary_key = true;
    bookings.columns.push_back(column("starts_at", ColumnType::int64));
    bookings.columns.push_back(column("ends_at", ColumnType::int64, true));
    bookings.checks.push_back(SnapshotCheck{"", "", "ends_at IS NULL OR ends_at >= starts_at"});
    bookings.checks.push_back(SnapshotCheck{"ck_named", "", "starts_at > 0"});
    snapshot.tables.push_back(std::move(bookings));

    const auto  files = emit(snapshot);
    const auto& ctx   = file(files, "Schema.h");

    CHECK(has(ctx, "e.check(\"CK_bookings_1\", \"ends_at IS NULL OR ends_at >= starts_at\")"));
    // A name the database did have is kept.
    CHECK(has(ctx, "e.check(\"ck_named\", \"starts_at > 0\")"));
}
