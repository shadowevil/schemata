#include "harness.h"
#include "sample_model.h"

#include <schemata/model/entity.h>
#include <schemata/model/model.h>

#include <stdexcept>
#include <string>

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
    CHECK_EQ(sample_model().fingerprint(), sample_model().fingerprint());
}

TEST(core, fingerprint_ignores_entity_registration_order) {
    Model a;
    a.add<User>().add<Post>();
    Model b;
    b.add<Post>().add<User>();
    CHECK_EQ(a.fingerprint(), b.fingerprint());
}

TEST(core, fingerprint_changes_when_the_schema_changes) {
    Model base = sample_model();
    const auto before = base.fingerprint();

    Model wider;
    wider.add<User>().add<Post>().add<Keyless>();
    CHECK(wider.fingerprint() != before);
}

TEST(core, fingerprint_is_sixteen_hex_digits) {
    const auto fp = sample_model().fingerprint();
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
