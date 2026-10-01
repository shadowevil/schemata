#include "harness.h"
#include "sample_model.h"

#include <schemata/model/entity.h>
#include <schemata/model/model.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <schemata/sql/ddl.h>

using namespace schemata;
using sample::Post;
using sample::User;

namespace {

Model sample_model() {
    Model m;
    m.add<User>().add<Post>();
    return m;
}

/// An entity whose describe() forgets to name a table.
struct Unnamed {
    std::int64_t id = 0;
};

/// An entity with no primary key.
struct Keyless {
    std::int64_t value = 0;
};

/// An identity column that is neither a key nor an integer.
struct BadIdentity {
    std::int64_t id = 0;
    std::string  label;
};

/// Two entities over the same table and the same columns, one of which also
/// declares a navigation. Used to show the navigation changes no schema.
struct Plain {
    std::int64_t id = 0;
    std::string  name;
};

struct Navigated {
    std::int64_t              id = 0;
    std::string               name;
    std::vector<sample::Post> posts;
};

/// Declares the same navigation twice.
struct TwiceNavigated {
    std::int64_t              id = 0;
    std::vector<sample::Post> posts;
};

/// Declares a relationship on a member it never mapped.
struct DanglingRelation {
    std::int64_t id = 0;
    std::int64_t owner_id = 0;
};

} // namespace

template <>
struct schemata::Entity<Unnamed> {
    static void describe(schemata::EntityBuilder<Unnamed>& e) { SCH_KEY(e, id); }
};

template <>
struct schemata::Entity<Plain> {
    static void describe(schemata::EntityBuilder<Plain>& e) {
        e.table("thing");
        SCH_KEY(e, id);
        SCH_PROP(e, name).max_length(40);
    }
};

template <>
struct schemata::Entity<Navigated> {
    static void describe(schemata::EntityBuilder<Navigated>& e) {
        e.table("thing");
        SCH_KEY(e, id);
        SCH_PROP(e, name).max_length(40);
        e.has_many("posts", &Navigated::posts, &sample::Post::author_id);
    }
};

template <>
struct schemata::Entity<TwiceNavigated> {
    static void describe(schemata::EntityBuilder<TwiceNavigated>& e) {
        e.table("twice");
        SCH_KEY(e, id);
        e.has_many("posts", &TwiceNavigated::posts, &sample::Post::author_id);
        e.has_many("posts", &TwiceNavigated::posts, &sample::Post::author_id);
    }
};

template <>
struct schemata::Entity<Keyless> {
    static void describe(schemata::EntityBuilder<Keyless>& e) {
        e.table("keyless");
        SCH_PROP(e, value);
    }
};

template <>
struct schemata::Entity<DanglingRelation> {
    static void describe(schemata::EntityBuilder<DanglingRelation>& e) {
        e.table("dangling");
        SCH_KEY(e, id);
        // owner_id is never mapped with prop(), so this cannot resolve.
        e.belongs_to<sample::User>(&DanglingRelation::owner_id);
    }
};

template <>
struct schemata::Entity<BadIdentity> {
    static void describe(schemata::EntityBuilder<BadIdentity>& e) {
        e.table("bad_identity");
        SCH_KEY(e, id);
        SCH_PROP(e, label).identity();
    }
};

// ---------------------------------------------------------------------------
// Registration
// ---------------------------------------------------------------------------

TEST(core, model_maps_declared_columns) {
    const Model  m     = sample_model();
    const Table* users = m.find<User>();

    CHECK(users != nullptr);
    CHECK_EQ(users->name, std::string("users"));
    CHECK_EQ(users->columns.size(), std::size_t{5});
    CHECK(users->find_column("email") != nullptr);
    CHECK(users->find_column("created_at") != nullptr);
}

TEST(core, navigations_are_not_columns) {
    // User::posts is a std::vector<Post>. describe() does not map it, so it
    // simply is not a column -- no exclusion logic required anywhere.
    const Model m = sample_model();
    CHECK(m.find<User>()->find_column("posts") == nullptr);
}

TEST(core, column_types_come_from_the_member_type) {
    const Model  m     = sample_model();
    const Table* users = m.find<User>();
    CHECK(users->find_column("id")->type == ColumnType::int64);
    CHECK(users->find_column("email")->type == ColumnType::text);
    CHECK(users->find_column("active")->type == ColumnType::boolean);
    CHECK(users->find_column("created_at")->type == ColumnType::timestamp);

    CHECK(m.find<Post>()->find_column("view_count")->type == ColumnType::int32);
}

TEST(core, optional_members_become_nullable_columns) {
    const Model  m     = sample_model();
    const Table* users = m.find<User>();
    CHECK(!users->find_column("email")->nullable);
    CHECK(users->find_column("display_name")->nullable);
}

TEST(core, key_columns_are_reported_in_declaration_order) {
    const Model  m     = sample_model();
    const Table* users = m.find<User>();
    const auto   keys  = users->key_columns();
    CHECK_EQ(keys.size(), std::size_t{1});
    CHECK_EQ(keys.front()->name, std::string("id"));
    CHECK(keys.front()->identity);
}

TEST(core, adding_the_same_entity_twice_is_a_no_op) {
    Model m;
    m.add<User>().add<User>().add<User>();
    CHECK_EQ(m.tables().size(), std::size_t{1});
}

TEST(core, unnamed_table_is_rejected) {
    Model m;
    CHECK_THROWS_AS(m.add<Unnamed>(), std::logic_error);
}

// ---------------------------------------------------------------------------
// Accessors
// ---------------------------------------------------------------------------

TEST(core, column_accessors_read_and_write_the_right_member) {
    const Model  m     = sample_model();
    const Table* users = m.find<User>();

    User u;
    u.id    = 7;
    u.email = "a@b.c";

    CHECK_EQ(users->find_column("id")->get(&u).as_int64(), std::int64_t{7});
    CHECK_EQ(users->find_column("email")->get(&u).as_text(), std::string("a@b.c"));

    users->find_column("email")->set(&u, Value{"changed@b.c"});
    CHECK_EQ(u.email, std::string("changed@b.c"));
}

TEST(core, accessors_handle_null_for_optional_members) {
    const Model   m      = sample_model();
    const Table*  users  = m.find<User>();
    const Column* column = users->find_column("display_name");

    User u;
    CHECK(column->get(&u).is_null());

    column->set(&u, Value{"Ada"});
    CHECK(u.display_name.has_value());
    CHECK_EQ(*u.display_name, std::string("Ada"));

    column->set(&u, Value{});
    CHECK(!u.display_name.has_value());
}

TEST(core, members_resolve_by_pointer) {
    // The bridge between the compile-time handle used by the query DSL and
    // the runtime column recorded by describe().
    const Model  m     = sample_model();
    const Table* users = m.find<User>();
    const auto*  found = users->find_member(member_key(&User::email));
    CHECK(found != nullptr);
    CHECK_EQ(found->name, std::string("email"));
}

TEST(core, distinct_members_have_distinct_keys) {
    CHECK(!(member_key(&User::id) == member_key(&User::email)));
    CHECK(member_key(&User::email) == member_key(&User::email));
}

// ---------------------------------------------------------------------------
// Relationships
// ---------------------------------------------------------------------------

TEST(core, foreign_key_resolves_regardless_of_registration_order) {
    // Post is described before User exists in the model, so the target is
    // filled in by the resolve pass rather than at declaration.
    Model m;
    m.add<Post>();
    CHECK(m.find<Post>()->foreign_keys.front().referenced_table.empty());

    m.add<User>();
    const ForeignKey& fk = m.find<Post>()->foreign_keys.front();
    CHECK_EQ(fk.referenced_table, std::string("users"));
    CHECK_EQ(fk.referenced_columns.size(), std::size_t{1});
    CHECK_EQ(fk.referenced_columns.front(), std::string("id"));
    CHECK_EQ(fk.columns.front(), std::string("author_id"));
    CHECK(fk.on_delete == ReferentialAction::cascade);
}

TEST(core, foreign_keys_are_named_automatically) {
    const Model m = sample_model();
    CHECK_EQ(m.find<Post>()->foreign_keys.front().name,
             std::string("FK_posts_users_author_id"));
}

TEST(core, belongs_to_on_an_unmapped_member_is_rejected) {
    // Declaring a relationship on a member that was never mapped is a defect
    // in describe(), caught there rather than at migration time.
    Model m;
    CHECK_THROWS_AS(m.add<DanglingRelation>(), std::logic_error);
}

TEST(core, indexed_creates_a_named_index) {
    const Model  m     = sample_model();
    const Table* posts = m.find<Post>();
    CHECK_EQ(posts->indexes.size(), std::size_t{1});
    CHECK_EQ(posts->indexes.front().name, std::string("IX_posts_author_id"));
    CHECK_EQ(posts->indexes.front().columns.front(), std::string("author_id"));
    CHECK(!posts->indexes.front().unique);
}

// ---------------------------------------------------------------------------
// Fingerprint
// ---------------------------------------------------------------------------

TEST(core, fingerprint_is_stable_across_builds_of_the_same_model) {
    CHECK_EQ(sample_model().fingerprint(Dialect::mysql),
             sample_model().fingerprint(Dialect::mysql));
    CHECK_EQ(sample_model().fingerprint(Dialect::sqlite),
             sample_model().fingerprint(Dialect::sqlite));
}

TEST(core, fingerprint_ignores_entity_registration_order) {
    Model a;
    a.add<User>().add<Post>();
    Model b;
    b.add<Post>().add<User>();
    CHECK_EQ(a.fingerprint(Dialect::mysql), b.fingerprint(Dialect::mysql));
}

TEST(core, fingerprint_changes_when_the_schema_changes) {
    Model base = sample_model();
    const auto before = base.fingerprint(Dialect::mysql);

    Model wider;
    wider.add<User>().add<Post>().add<Keyless>();
    CHECK(wider.fingerprint(Dialect::mysql) != before);
}

namespace {

/// Which shape `Shaped::describe()` should produce.
///
/// A model is built by a static `describe()`, so two models differing in one
/// property would ordinarily need two entity types. One type that can be
/// asked keeps the test to the property under examination.
int shaped_variant = 0;

struct Shaped {
    std::int64_t        id     = 0;
    std::string         label;
    double              amount = 0.0;
    schemata::timestamp at;
    std::string         note;  // mapped by variant 9 alone
};

} // namespace

template <>
struct schemata::Entity<Shaped> {
    static void describe(schemata::EntityBuilder<Shaped>& e) {
        e.table("shaped");
        e.key("id", &Shaped::id);

        auto label  = e.prop("label", &Shaped::label).max_length(40);
        auto amount = e.prop("amount", &Shaped::amount).decimal(8, 2);
        auto at     = e.prop("at", &Shaped::at);

        switch (shaped_variant) {
            case 1: label.fixed_length(); break;
            case 2: amount.decimal(8, 4); break;   // same type, different scale
            case 3: amount.decimal(10, 2); break;  // same type, more digits
            case 4: at.precision(3); break;
            case 5: at.on_update_now(); break;
            case 6: label.one_of({"a", "b"}); break;
            case 7: label.collation("ci"); break;
            case 8: e.strict(); break;
            // Not a shape but a column, and one every engine emits: the
            // control for the properties that only one of them does.
            case 9: e.prop("note", &Shaped::note).max_length(10); break;
            default: break;
        }
    }
};

TEST(core, fingerprint_covers_every_shape_a_column_can_have) {
    // The fingerprint is what lets ensure_schema skip reading the live
    // schema, so anything it leaves out is a change that can be made,
    // recorded as already applied, and then never applied. It used to cover
    // name, type, nullability, keys and length and nothing else -- so a model
    // whose only change was .precision(3) to .precision(6) hashed the same as
    // the one before it and the fast path stepped straight over the drift it
    // was meant to heal.
    const auto hash = [](int variant, Dialect dialect) {
        shaped_variant = variant;
        Model m;
        m.add<Shaped>();
        m.collation("ci", Dialect::mysql, "utf8mb4_bin");
        const auto fp  = m.fingerprint(dialect);
        shaped_variant = 0;
        return fp;
    };

    // Both engines, because the hash is taken for one of them and a shape
    // covered on only one is a shape the other's fast path steps over.
    for (const Dialect dialect : {Dialect::mysql, Dialect::sqlite}) {
        const auto base = hash(0, dialect);
        for (int variant = 1; variant <= 8; ++variant) {
            // Bar STRICT, which is SQLite's alone: on MySQL it emits nothing,
            // so leaving the hash alone there is the point rather than a gap.
            // `fingerprint_ignores_what_this_engine_never_emits` holds it to
            // that.
            if (variant == 8 && dialect != Dialect::sqlite) {
                continue;
            }
            // And a timestamp's digits, which SQLite stores as TEXT and never
            // compares: the other way round, leaving that hash alone is the
            // point. `sqlite_hashes_only_what_sqlite_is_given` holds it there.
            if (variant == 4 && dialect == Dialect::sqlite) {
                CHECK_EQ(hash(variant, dialect), base);
                continue;
            }
            CHECK(hash(variant, dialect) != base);
        }
    }
}

TEST(core, fingerprint_ignores_what_this_engine_never_emits) {
    // Helbreath's R44. STRICT and a SQLite collation mapping have no DDL on
    // the MySQL family, so they are not a schema change there and must not
    // move its hash: they used to, and the boot after such an edit paid for a
    // full live-schema read and a `__schemata_meta` rewrite over a line the
    // server could never hold.
    const auto hash = [](bool strict, bool sqlite_mapping, Dialect dialect) {
        shaped_variant = strict ? 8 : 0;
        Model m;
        m.add<Shaped>();
        m.collation("ci", Dialect::mysql, "utf8mb4_bin");
        if (sqlite_mapping) {
            m.collation("ci", Dialect::sqlite, "NOCASE");
        }
        const auto fp  = m.fingerprint(dialect);
        shaped_variant = 0;
        return fp;
    };

    // STRICT is SQLite's; a SQLite collation mapping is SQLite's. Neither
    // reaches a MySQL or MariaDB table, so neither moves their fingerprint.
    for (const Dialect dialect : {Dialect::mysql, Dialect::mariadb}) {
        CHECK_EQ(hash(false, false, dialect), hash(true, false, dialect));
        CHECK_EQ(hash(false, false, dialect), hash(false, true, dialect));
    }

    // On SQLite both do reach the database, so there both are a change.
    CHECK(hash(true, false, Dialect::sqlite) != hash(false, false, Dialect::sqlite));
    CHECK(hash(false, true, Dialect::sqlite) != hash(false, false, Dialect::sqlite));

    // And a change MySQL does emit still moves MySQL's own. Without this the
    // gate could be a blanket one -- a fingerprint that never moves skips
    // every migration there is, which is the failure worth being afraid of.
    const auto column = [](Dialect dialect) {
        shaped_variant = 9;
        Model m;
        m.add<Shaped>();
        m.collation("ci", Dialect::mysql, "utf8mb4_bin");
        const auto fp  = m.fingerprint(dialect);
        shaped_variant = 0;
        return fp;
    };
    CHECK(column(Dialect::mysql) != hash(false, false, Dialect::mysql));
    CHECK(column(Dialect::mariadb) != hash(false, false, Dialect::mariadb));
    CHECK(column(Dialect::sqlite) != hash(false, false, Dialect::sqlite));
}

namespace {

/// Shapes the one column `one_column_model` varies.
using ColumnShape = std::function<void(Column&)>;

/// A table of a key and one column, shaped by `shape`: two models built from
/// two shapes differ in that column and nothing else.
Model one_column_model(const ColumnShape& shape) {
    Table table;
    table.name = "one_column";

    Column id;
    id.name        = "id";
    id.type        = ColumnType::int64;
    id.primary_key = true;
    table.columns.push_back(id);

    Column value;
    value.name     = "value";
    value.nullable = true;
    shape(value);
    table.columns.push_back(value);

    Model m;
    m.add_table(std::move(table));
    return m;
}

ColumnShape typed(ColumnType type) {
    return [type](Column& c) { c.type = type; };
}

/// Whether the two shapes are one column to SQLite and two to both servers.
bool only_sqlite_cannot_tell(const ColumnShape& a, const ColumnShape& b) {
    const auto fp = [](const ColumnShape& shape, Dialect dialect) {
        return one_column_model(shape).fingerprint(dialect);
    };
    return fp(a, Dialect::sqlite) == fp(b, Dialect::sqlite) &&
           fp(a, Dialect::mysql) != fp(b, Dialect::mysql) &&
           fp(a, Dialect::mariadb) != fp(b, Dialect::mariadb);
}

/// Whether SQLite, as well as both servers, tells the two shapes apart.
bool every_engine_tells(const ColumnShape& a, const ColumnShape& b) {
    for (const Dialect dialect : {Dialect::sqlite, Dialect::mysql, Dialect::mariadb}) {
        if (one_column_model(a).fingerprint(dialect) ==
            one_column_model(b).fingerprint(dialect)) {
            return false;
        }
    }
    return true;
}

} // namespace

TEST(core, sqlite_hashes_only_what_sqlite_is_given) {
    // SCH-0006. SQLite is given one `INTEGER` for every integer width, one
    // `REAL` for both floating types, `TEXT` for a date and a timestamp alike,
    // a bare `BLOB` whatever its length or padding, and no digits for a
    // timestamp. So a model differing in only one of those is one schema to
    // SQLite, and a SQLite database must not read its live schema over it --
    // while both servers, which are given every one of them, still must.
    for (const ColumnType narrower :
         {ColumnType::int8, ColumnType::int16, ColumnType::int32}) {
        CHECK(only_sqlite_cannot_tell(typed(narrower), typed(ColumnType::int64)));
    }
    for (const ColumnType narrower :
         {ColumnType::uint8, ColumnType::uint16, ColumnType::uint32}) {
        CHECK(only_sqlite_cannot_tell(typed(narrower), typed(ColumnType::uint64)));
    }
    CHECK(only_sqlite_cannot_tell(typed(ColumnType::real32), typed(ColumnType::real)));
    CHECK(only_sqlite_cannot_tell(typed(ColumnType::date), typed(ColumnType::timestamp)));

    const auto stamped = [](std::optional<int> digits) -> ColumnShape {
        return [digits](Column& c) {
            c.type      = ColumnType::timestamp;
            c.precision = digits;
        };
    };
    CHECK(only_sqlite_cannot_tell(stamped(std::nullopt), stamped(3)));
    CHECK(only_sqlite_cannot_tell(stamped(3), stamped(6)));

    const auto blob = [](int length, bool fixed) -> ColumnShape {
        return [length, fixed](Column& c) {
            c.type         = ColumnType::blob;
            c.max_length   = length;
            c.fixed_length = fixed;
        };
    };
    CHECK(only_sqlite_cannot_tell(blob(16, false), blob(16, true)));
    CHECK(only_sqlite_cannot_tell(blob(16, false), blob(32, false)));
    CHECK(only_sqlite_cannot_tell(typed(ColumnType::blob), blob(16, false)));

    // And what SQLite is given, or reads, it still tells apart. Signedness is
    // the CHECK beside the column. A boolean is not an integer to the emitter,
    // text carries its collation through a rebuild, a decimal is its own
    // affinity with its digits compared, and a text column's length and
    // padding are VARCHAR(n) against CHAR(n) -- where a blob's are not.
    CHECK(every_engine_tells(typed(ColumnType::int64), typed(ColumnType::uint64)));
    CHECK(every_engine_tells(typed(ColumnType::int64), typed(ColumnType::boolean)));
    CHECK(every_engine_tells(typed(ColumnType::text), typed(ColumnType::timestamp)));
    CHECK(every_engine_tells(typed(ColumnType::decimal), typed(ColumnType::real)));
    const auto text = [](int length, bool fixed) -> ColumnShape {
        return [length, fixed](Column& c) {
            c.type         = ColumnType::text;
            c.max_length   = length;
            c.fixed_length = fixed;
        };
    };
    CHECK(every_engine_tells(text(16, false), text(16, true)));
    CHECK(every_engine_tells(text(16, false), text(32, false)));
    const auto decimal = [](int digits) -> ColumnShape {
        return [digits](Column& c) {
            c.type      = ColumnType::decimal;
            c.precision = digits;
            c.scale     = 2;
        };
    };
    CHECK(every_engine_tells(decimal(8), decimal(10)));
}

TEST(core, a_sqlite_model_of_the_types_each_set_hashes_under_hashes_as_it_did) {
    // Each set of types SQLite cannot tell apart hashes under the member most
    // models already use: int64, uint64, real, timestamp. So a model of those
    // alone -- no mapping, nothing STRICT, no timestamp digits, no blob
    // length or padding -- fingerprints on SQLite exactly as rc.13 recorded
    // it, and such a database is not read again for rc.14 or since.
    //
    // Until v0.1.0-rc.15 this was said as "the same as on MySQL", which is
    // untouched by the SQLite gates. rc.15 moved the MySQL family to rules 4
    // and left SQLite at 3, so the two no longer agree and each value is
    // pinned instead: what this tree printed for SQLite before that change,
    // when it still equalled the MySQL one for every type here.
    const std::pair<ColumnType, std::string_view> recorded[] = {
        {ColumnType::int64, "6d7a32298d9524b9"},     {ColumnType::uint64, "2bfe0b566b2aa122"},
        {ColumnType::real, "02ba6bf0f5e06bd8"},      {ColumnType::decimal, "8e247820be34116d"},
        {ColumnType::timestamp, "4e5b8551d617711c"}, {ColumnType::text, "e6e0a87abb1d853d"},
        {ColumnType::blob, "880871ee376b2db1"},      {ColumnType::boolean, "fa7ab3f9f4095458"},
    };
    for (const auto& [type, hash] : recorded) {
        const auto m = one_column_model(typed(type));
        CHECK_EQ(m.fingerprint(Dialect::sqlite), std::string(hash));
        // And the MySQL family has moved, both servers alike.
        CHECK(m.fingerprint(Dialect::mysql) != std::string(hash));
        CHECK_EQ(m.fingerprint(Dialect::mysql), m.fingerprint(Dialect::mariadb));
    }

    // One that uses another member moves on SQLite, once: the upgrade note
    // says so.
    const auto narrow = one_column_model(typed(ColumnType::int32));
    CHECK(narrow.fingerprint(Dialect::sqlite) != narrow.fingerprint(Dialect::mysql));
}

TEST(core, a_model_that_asks_for_nothing_new_hashes_as_it_did) {
    // A changed fingerprint costs every database a read of its live schema,
    // and on the release that changed the comparison rules that read is the
    // point. A feature a model does not use is not such a change -- adding
    // STRICT left this hash alone, and whatever comes next should too, or say
    // why it does not.
    //
    // v0.1.0-rc.7 moved it on purpose: rules 3 compares a foreign key on the
    // schema it references, so a database rc.6 found in line is read once
    // more. A key into another schema is hashed only where one is declared,
    // so that feature itself moved nothing.
    //
    // v0.1.0-rc.14's hash per dialect left it alone, as it had to: this model
    // marks nothing STRICT and maps its alias for MySQL alone, so on MySQL
    // nothing it gates is here to gate. It stood at 6586a89704d4664b from
    // rc.7 to rc.14.
    //
    // v0.1.0-rc.15 moved it on purpose, on the MySQL family alone: rules 4
    // compares an index standing under a foreign key's name where the model
    // covers the key (SCH-0013), which rc.14 hid, so a database rc.14 found
    // in line is read once more and loses that index where it has one.
    shaped_variant = 0;
    Model m;
    m.add<Shaped>();
    m.collation("ci", Dialect::mysql, "utf8mb4_bin");
    const auto fingerprint = m.fingerprint(Dialect::mysql);
    if (fingerprint != "7806ca82349b8104") {
        sch_test::fail(__FILE__, __LINE__,
                       "the fingerprint is " + fingerprint +
                           ", and v0.1.0-rc.15 made it 7806ca82349b8104");
    }

    // SQLite did not move: rules 3 still, and the value this tree gave before
    // rc.15's change. It never equalled the MySQL one for this model, which
    // maps its alias for MySQL alone.
    const auto sqlite = m.fingerprint(Dialect::sqlite);
    if (sqlite != "862b098754f61a43") {
        sch_test::fail(__FILE__, __LINE__,
                       "the SQLite fingerprint is " + sqlite +
                           ", and rc.14 left it 862b098754f61a43");
    }
}

TEST(core, fingerprint_covers_what_an_alias_maps_to) {
    // The column still says "ci" in both. What changed is the claim about
    // what "ci" means on this engine, which is as much a schema change as
    // changing the column's type.
    const auto hash = [](std::string_view name) {
        shaped_variant = 7;
        Model m;
        m.add<Shaped>();
        m.collation("ci", Dialect::mysql, name);
        m.collation("ci", Dialect::sqlite, "NOCASE");
        const auto fp  = m.fingerprint(Dialect::mysql);
        shaped_variant = 0;
        return fp;
    };

    CHECK(hash("utf8mb4_bin") != hash("utf8mb4_general_ci"));
}

TEST(core, fingerprint_is_sixteen_hex_digits) {
    const auto fp = sample_model().fingerprint(Dialect::mysql);
    CHECK_EQ(fp.size(), std::size_t{16});
    CHECK(fp.find_first_not_of("0123456789abcdef") == std::string::npos);
}

// ---------------------------------------------------------------------------
// Validation
// ---------------------------------------------------------------------------

TEST(core, a_sound_model_validates_clean) {
    CHECK(sample_model().validate(Dialect::mysql).empty());
    CHECK(sample_model().validate(Dialect::sqlite).empty());
    CHECK(sample_model().validate(Dialect::mariadb).empty());
}

TEST(core, a_table_without_a_primary_key_is_reported) {
    Model m;
    m.add<Keyless>();
    const auto problems = m.validate(Dialect::sqlite);
    CHECK(!problems.empty());
}

TEST(core, a_non_integer_identity_column_is_reported) {
    Model m;
    m.add<BadIdentity>();
    const auto problems = m.validate(Dialect::mysql);
    // Two complaints: not part of the key, and not an integer.
    CHECK(problems.size() >= std::size_t{2});
}

TEST(core, an_unregistered_foreign_key_target_is_reported) {
    Model m;
    m.add<Post>();  // User deliberately absent
    const auto problems = m.validate(Dialect::mysql);
    CHECK(!problems.empty());
}

// ---------------------------------------------------------------------------
// Navigations
// ---------------------------------------------------------------------------

TEST(core, a_navigation_is_recorded_without_becoming_a_column) {
    const auto   model = sample_model();
    const Table& users = *model.find<User>();

    CHECK_EQ(users.navigations.size(), std::size_t{1});
    CHECK_EQ(users.navigations.front().name, std::string("posts"));

    // The same member is not a column, so nothing has to exclude it from a
    // SELECT, an INSERT or the fingerprint.
    CHECK(users.find_member(member_key(&User::posts)) == nullptr);
    CHECK(users.find_column("posts") == nullptr);
}

TEST(core, a_navigation_records_the_target_and_the_side_holding_the_key) {
    const auto   model = sample_model();
    const Table& users = *model.find<User>();
    const Table& posts = *model.find<Post>();

    const Navigation* many = users.find_navigation(member_key(&User::posts));
    CHECK(many != nullptr);
    CHECK(many->collection);
    CHECK(many->target == std::type_index(typeid(Post)));
    CHECK(many->foreign_key == member_key(&Post::author_id));

    const Navigation* one = posts.find_navigation(member_key(&Post::author));
    CHECK(one != nullptr);
    CHECK(!one->collection);
    CHECK(one->target == std::type_index(typeid(User)));
    CHECK(one->foreign_key == member_key(&Post::author_id));
}

TEST(core, a_navigation_carries_accessors_for_both_directions) {
    const auto   model = sample_model();
    const Table& users = *model.find<User>();

    const Navigation& nav = users.navigations.front();
    CHECK(static_cast<bool>(nav.clear));
    CHECK(static_cast<bool>(nav.attach));

    // clear() reaches the right member through the type erasure.
    User u;
    u.posts.emplace_back();
    nav.clear(&u);
    CHECK(u.posts.empty());
}

TEST(core, declaring_the_same_navigation_twice_is_refused) {
    Model m;
    CHECK_THROWS_AS(m.add<TwiceNavigated>(), std::logic_error);
}

TEST(core, a_navigation_does_not_reach_the_ddl) {
    // The foreign key is the truth; the navigation is a container the query
    // layer fills. Nothing about it is stored, so nothing about it is
    // created -- which is also why it cannot cause drift.
    const auto  model = sample_model();
    const auto  sql   = create_table_sql(*model.find<User>(), Dialect::sqlite);
    CHECK(sql.find("posts") == std::string::npos);
}

TEST(core, navigations_do_not_reach_the_fingerprint) {
    // Two entities over the same table and the same columns, one of which
    // also declares a navigation. The schema is identical, so the hash that
    // decides whether startup reads the live schema must be too -- otherwise
    // adding a navigation would cost every process a migration check.
    Model plain;
    plain.add<Plain>();

    Model navigated;
    navigated.add<Navigated>();

    CHECK_EQ(plain.fingerprint(Dialect::mysql), navigated.fingerprint(Dialect::mysql));
    CHECK_EQ(plain.fingerprint(Dialect::sqlite), navigated.fingerprint(Dialect::sqlite));
}

TEST(core, a_model_that_maps_only_one_side_of_a_relationship_validates_clean) {
    // A navigation reaches no schema, so mapping only the entity you care
    // about is an ordinary thing to do. Reporting the unregistered target
    // here would make every narrow model illegal; include() is where the
    // absence actually matters, and it says so there.
    Model narrow;
    narrow.add<User>();  // User declares has_many<Post>, Post is not added

    CHECK(narrow.validate(Dialect::sqlite).empty());
    CHECK(narrow.validate(Dialect::mysql).empty());
}

// A retired table is a name the model does not declare, retired once; it
// moves the fingerprint, in whatever order the retirements were made, and a
// model retiring nothing hashes as it did.
TEST(core, a_retired_table_is_validated_and_fingerprinted) {
    schemata::Model plain;
    plain.add<sample::User>().add<sample::Post>();
    const auto before = plain.fingerprint(schemata::Dialect::mysql);

    schemata::Model retiring = plain;
    retiring.retire_table("old_notes").retire_table("old_tags");
    CHECK(retiring.fingerprint(schemata::Dialect::mysql) != before);
    CHECK(retiring.validate(schemata::Dialect::mysql).empty());
    CHECK_EQ(retiring.retired_tables().size(), std::size_t{2});

    schemata::Model reordered = plain;
    reordered.retire_table("old_tags").retire_table("old_notes");
    CHECK_EQ(reordered.fingerprint(schemata::Dialect::mysql),
             retiring.fingerprint(schemata::Dialect::mysql));
    CHECK_EQ(plain.fingerprint(schemata::Dialect::mysql), before);

    const auto problems_of = [](const schemata::Model& m) {
        std::string all;
        for (const auto& p : m.validate(schemata::Dialect::sqlite)) {
            all += p + "\n";
        }
        return all;
    };
    schemata::Model declared = plain;
    declared.retire_table("Posts");
    CHECK(problems_of(declared).find("table 'posts' is retired and declared both") !=
          std::string::npos);

    schemata::Model twice = plain;
    twice.retire_table("old_notes").retire_table("OLD_NOTES");
    CHECK(problems_of(twice).find("retired more than once (as 'old_notes' too)") !=
          std::string::npos);

    schemata::Model reserved = plain;
    reserved.retire_table("sqlite_sequence").retire_table("__schemata_meta").retire_table("");
    const auto refused = problems_of(reserved);
    CHECK(refused.find("retired table 'sqlite_sequence'") != std::string::npos);
    CHECK(refused.find("retired table '__schemata_meta'") != std::string::npos);
    CHECK(refused.find("retired table '': identifier is empty") != std::string::npos);
}
