// Model validation.
//
// Everything here is a model that would be accepted, emitted, and then never
// agree with what the database reports -- so `ensure_schema` proposes the
// same change on every run and `verify_schema` reports drift that no run can
// clear. Catching them in `validate()` turns a permanent runtime fault into
// one message naming the entity.

#include "harness.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <schemata/model/entity.h>
#include <schemata/model/model.h>

using namespace schemata;

namespace {

/// A key column declared nullable. Both engines force a primary key to NOT
/// NULL whatever the DDL asked, so model and database can never agree.
struct OptionalKey {
    std::optional<std::int64_t> id;
    std::string                 label;
};

/// A generated column inside a composite key. SQLite spells a generated key
/// on the column itself, which only exists for a single-column key.
struct CompositeIdentity {
    std::int64_t id    = 0;
    std::int64_t scope = 0;
    std::string  label;
};

/// Two tables whose index names collide. Legal on MySQL, where index names
/// are scoped to the table; not on SQLite, where they are database-wide.
struct CollidingLeft {
    std::int64_t id = 0;
    std::string  a;
};

struct CollidingRight {
    std::int64_t id = 0;
    std::string  b;
};

/// A unique column on a table long enough that the implied index name
/// overruns the identifier limit.
struct LongUnique {
    std::int64_t id = 0;
    std::string  a_column_name_that_is_also_rather_long_indeed;
};

/// A referential action InnoDB parses and then rejects.
struct DefaultingParent {
    std::int64_t id = 0;
};

struct DefaultingChild {
    std::int64_t id        = 0;
    std::int64_t parent_id = 0;
};

} // namespace

template <>
struct schemata::Entity<OptionalKey> {
    static void describe(schemata::EntityBuilder<OptionalKey>& e) {
        e.table("optional_key");
        SCH_KEY(e, id);
        SCH_PROP(e, label);
    }
};

template <>
struct schemata::Entity<CompositeIdentity> {
    static void describe(schemata::EntityBuilder<CompositeIdentity>& e) {
        e.table("composite_identity");
        SCH_KEY(e, id).identity();
        SCH_KEY(e, scope);
        SCH_PROP(e, label);
    }
};

template <>
struct schemata::Entity<CollidingLeft> {
    static void describe(schemata::EntityBuilder<CollidingLeft>& e) {
        e.table("colliding_left");
        SCH_KEY(e, id);
        SCH_PROP(e, a);
        e.index({"a"}, false, "IX_shared");
    }
};

template <>
struct schemata::Entity<CollidingRight> {
    static void describe(schemata::EntityBuilder<CollidingRight>& e) {
        e.table("colliding_right");
        SCH_KEY(e, id);
        SCH_PROP(e, b);
        e.index({"b"}, false, "IX_shared");
    }
};

template <>
struct schemata::Entity<LongUnique> {
    static void describe(schemata::EntityBuilder<LongUnique>& e) {
        e.table("a_table_name_that_is_quite_long_on_its_own_account");
        SCH_KEY(e, id);
        SCH_PROP(e, a_column_name_that_is_also_rather_long_indeed).unique();
    }
};

template <>
struct schemata::Entity<DefaultingParent> {
    static void describe(schemata::EntityBuilder<DefaultingParent>& e) {
        e.table("defaulting_parents");
        SCH_KEY(e, id);
    }
};

template <>
struct schemata::Entity<DefaultingChild> {
    static void describe(schemata::EntityBuilder<DefaultingChild>& e) {
        e.table("defaulting_children");
        SCH_KEY(e, id);
        SCH_PROP(e, parent_id);
        e.belongs_to<DefaultingParent>(&DefaultingChild::parent_id)
            .on_delete(schemata::ReferentialAction::set_default);
    }
};

// ---------------------------------------------------------------------------

namespace {

/// True when some problem mentions `fragment`.
bool reports(const std::vector<std::string>& problems, std::string_view fragment) {
    for (const auto& p : problems) {
        if (p.find(fragment) != std::string::npos) {
            return true;
        }
    }
    return false;
}

} // namespace

TEST(core, a_nullable_primary_key_is_reported) {
    Model m;
    m.add<OptionalKey>();

    // Both engines force a key column to NOT NULL, so this would otherwise
    // read back as non-nullable and differ from the model on every run.
    CHECK(reports(m.validate(Dialect::sqlite), "nullable"));
    CHECK(reports(m.validate(Dialect::mysql), "nullable"));
}

TEST(core, an_identity_column_in_a_composite_key_is_reported_on_sqlite_only) {
    Model m;
    m.add<CompositeIdentity>();

    // SQLite drops the AUTOINCREMENT silently, and the resulting diff asks
    // for a table rebuild it cannot perform.
    CHECK(reports(m.validate(Dialect::sqlite), "composite primary key"));

    // MySQL spells it as a column attribute, so a composite key is fine.
    CHECK(!reports(m.validate(Dialect::mysql), "composite primary key"));
}

TEST(core, two_indexes_sharing_a_name_are_reported) {
    Model m;
    m.add<CollidingLeft>().add<CollidingRight>();
    CHECK(reports(m.validate(Dialect::sqlite), "shares its name"));
}

TEST(core, the_index_name_implied_by_unique_is_checked_for_length) {
    // The name is built at emit time, so without this it escapes validation
    // entirely and fails at CREATE UNIQUE INDEX instead.
    Model m;
    m.add<LongUnique>();
    CHECK(reports(m.validate(Dialect::mysql), "is unique, and the index name"));
}

TEST(core, set_default_is_reported_on_the_mysql_family_only) {
    Model m;
    m.add<DefaultingParent>().add<DefaultingChild>();

    // InnoDB parses SET DEFAULT and then refuses it, so CREATE TABLE fails.
    CHECK(reports(m.validate(Dialect::mysql), "SET DEFAULT"));
    CHECK(reports(m.validate(Dialect::mariadb), "SET DEFAULT"));

    // SQLite implements it.
    CHECK(!reports(m.validate(Dialect::sqlite), "SET DEFAULT"));
}
