// Model validation.
//
// Everything here is a model that would be accepted, emitted, and then never
// agree with what the database reports -- so `ensure_schema` proposes the
// same change on every run and `verify_schema` reports drift that no run can
// clear. Catching them in `validate()` turns a permanent runtime fault into
// one message naming the entity.

#include "harness.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <schemata/core/error.h>
#include <schemata/core/identifier.h>
#include <schemata/model/entity.h>
#include <schemata/model/model.h>
#include <schemata/sql/ddl.h>

using namespace schemata;

namespace {

/// A key column declared nullable. The servers force a primary key to NOT
/// NULL whatever the DDL asked, so model and database can never agree there.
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

/// A composite-keyed parent, and the two shapes of relationship that cannot
/// reach it. Everything about the parent on its own is ordinary; it is only
/// the relationships that are refused.
struct Warehouse {
    std::int64_t              tenant_id = 0;
    std::string               code;
    std::string               name;
    std::vector<struct Bin>   bins;
};

struct Bin {
    std::int64_t id      = 0;
    std::string  wh_code;
    std::string  label;
};

/// The same parent with nothing pointing at it, which must stay usable.
struct LoneWarehouse {
    std::int64_t tenant_id = 0;
    std::string  code;
    std::string  name;
};

/// An enumeration carrying a character the MySQL family cannot describe in
/// its own metadata.
struct Astral {
    std::int64_t id = 0;
    std::string  mood;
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

/// Three columns that are one column. Every engine here folds column names
/// for comparison, so these collide at CREATE TABLE time with a duplicate
/// name error from the server -- which is exactly the class of thing
/// validate() exists to catch first.
struct CaseOnlyColumns {
    std::int64_t id = 0;
    std::string  Foo;
    std::string  foo;
    std::string  FOO;
};

/// A unique column on a table long enough that the implied index name would
/// overrun the identifier limit if it were not shortened.
struct LongUnique {
    std::int64_t id = 0;
    std::string  a_column_name_that_is_also_rather_long_indeed;
};

/// A unique index over a string with no declared length.
struct UnboundedUnique {
    std::int64_t id = 0;
    std::string  body;
};

/// A composite index whose columns together overrun InnoDB's key limit:
/// 800 characters at four bytes each is 3200, against a ceiling of 3072.
struct OverlongIndex {
    std::int64_t id = 0;
    std::string  a;
    std::string  b;
};

/// The same columns, one character shorter each, which fits.
struct FittingIndex {
    std::int64_t id = 0;
    std::string  a;
    std::string  b;
};

/// An unbounded string that nobody indexes: the ordinary case.
struct UnindexedText {
    std::int64_t id = 0;
    std::string  body;
};

/// A string primary key with no declared length.
struct UnboundedKey {
    std::string label;
    std::int64_t count = 0;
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
struct schemata::Entity<Warehouse> {
    static void describe(EntityBuilder<Warehouse>& e) {
        e.table("warehouse");
        SCH_KEY(e, tenant_id);
        SCH_KEY(e, code).max_length(16);
        SCH_PROP(e, name).max_length(64);
        e.has_many("bins", &Warehouse::bins, &Bin::wh_code);
    }
};

template <>
struct schemata::Entity<Bin> {
    static void describe(EntityBuilder<Bin>& e) {
        e.table("bin");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, wh_code).max_length(16);
        SCH_PROP(e, label).max_length(64);
    }
};

template <>
struct schemata::Entity<LoneWarehouse> {
    static void describe(EntityBuilder<LoneWarehouse>& e) {
        e.table("lone_warehouse");
        SCH_KEY(e, tenant_id);
        SCH_KEY(e, code).max_length(16);
        SCH_PROP(e, name).max_length(64);
    }
};

template <>
struct schemata::Entity<Astral> {
    static void describe(EntityBuilder<Astral>& e) {
        e.table("astral");
        SCH_KEY(e, id).identity();
        // U+1F389, outside the Basic Multilingual Plane.
        SCH_PROP(e, mood).one_of({"\xF0\x9F\x8E\x89", "plain"});
    }
};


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

template <>
struct schemata::Entity<UnboundedUnique> {
    static void describe(schemata::EntityBuilder<UnboundedUnique>& e) {
        e.table("unbounded_unique");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, body).unique();  // no max_length
    }
};

template <>
struct schemata::Entity<OverlongIndex> {
    static void describe(schemata::EntityBuilder<OverlongIndex>& e) {
        e.table("overlong_index");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, a).max_length(400);
        SCH_PROP(e, b).max_length(400);
        e.index({"a", "b"});
    }
};

template <>
struct schemata::Entity<FittingIndex> {
    static void describe(schemata::EntityBuilder<FittingIndex>& e) {
        e.table("fitting_index");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, a).max_length(384);
        SCH_PROP(e, b).max_length(384);
        e.index({"a", "b"});
    }
};

template <>
struct schemata::Entity<UnindexedText> {
    static void describe(schemata::EntityBuilder<UnindexedText>& e) {
        e.table("unindexed_text");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, body);
    }
};

template <>
struct schemata::Entity<UnboundedKey> {
    static void describe(schemata::EntityBuilder<UnboundedKey>& e) {
        e.table("unbounded_key");
        SCH_KEY(e, label);  // no max_length
        SCH_PROP(e, count);
    }
};

TEST(core, a_nullable_primary_key_is_reported) {
    Model m;
    m.add<OptionalKey>();

    // The servers force a key column to NOT NULL, so this would read back as
    // non-nullable and differ from the model on every run. Refused on SQLite
    // too, which would take it, so that the model stays one model.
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

TEST(core, the_index_name_implied_by_unique_is_shortened_to_fit) {
    // The name is built at emit time. It used to be checked for length here
    // and refused, which made the model unusable over a name nobody chose;
    // now a name that would not fit is shortened, and the check that remains
    // is for everything else an identifier can get wrong.
    Model m;
    m.add<LongUnique>();
    CHECK(!reports(m.validate(Dialect::mysql), "is unique, and the index name"));

    const auto implied = implicit_unique_index_name(
        "a_table_name_that_is_quite_long_on_its_own_account",
        "a_column_name_that_is_also_rather_long_indeed");
    CHECK(!identifier_problem(implied, Dialect::mysql).has_value());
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

// ---------------------------------------------------------------------------
// Index key limits on the MySQL family
//
// Verified against both servers: MySQL refuses an unbounded column outright
// (1170) and an over-long key outright (1071), while MariaDB 12.3 accepts
// both statements and quietly indexes something else -- a hash index for a
// unique one, a 768-byte prefix for the rest. Neither substitution is what
// the model asked for, and neither shows up as drift afterwards, because an
// index type and a prefix length are not part of the snapshot.
// ---------------------------------------------------------------------------

TEST(core, indexing_an_unbounded_string_is_reported_on_the_mysql_family) {
    Model m;
    m.add<UnboundedUnique>();

    CHECK(reports(m.validate(Dialect::mysql), "unbounded text with no declared length"));
    CHECK(reports(m.validate(Dialect::mariadb), "unbounded text with no declared length"));

    // SQLite stores whatever it is given and has no key limit at all.
    CHECK(m.validate(Dialect::sqlite).empty());
}

TEST(core, an_unbounded_string_primary_key_is_reported) {
    // The commonest place to put a string that turns out to have no length,
    // and the one where the failure is a CREATE TABLE rather than a
    // CREATE INDEX.
    Model m;
    m.add<UnboundedKey>();

    CHECK(reports(m.validate(Dialect::mysql), "PRIMARY"));
    CHECK(m.validate(Dialect::sqlite).empty());
}

TEST(core, an_index_over_innodbs_key_limit_is_reported) {
    Model m;
    m.add<OverlongIndex>();

    // 800 characters at four bytes each.
    CHECK(reports(m.validate(Dialect::mysql), "3200 bytes an entry"));
    CHECK(reports(m.validate(Dialect::mariadb), "3200 bytes an entry"));
    CHECK(m.validate(Dialect::sqlite).empty());
}

TEST(core, an_index_that_fits_is_not_reported) {
    // 768 characters at four bytes each is exactly the ceiling. The rule has
    // to be off by nothing, or it refuses schemas that work.
    Model m;
    m.add<FittingIndex>();

    CHECK(m.validate(Dialect::mysql).empty());
    CHECK(m.validate(Dialect::mariadb).empty());
    CHECK(m.validate(Dialect::sqlite).empty());
}

TEST(core, an_unindexed_unbounded_string_is_perfectly_fine) {
    // The rule is about indexes, not about columns. A TEXT body nobody
    // indexes is the ordinary case and must stay silent.
    Model m;
    m.add<UnindexedText>();

    CHECK(m.validate(Dialect::mysql).empty());
    CHECK(m.validate(Dialect::mariadb).empty());
}

// ---------------------------------------------------------------------------
// Rules a real 114-table schema turned up
// ---------------------------------------------------------------------------

namespace {

/// bigint unsigned with AUTO_INCREMENT -- the commonest surrogate key there
/// is, and one validate() used to refuse.
struct UnsignedKey {
    std::uint64_t id = 0;
    std::string   label;
};

/// A nullable TEXT column whose default is NULL. MySQL refuses a *value* as
/// the default of a TEXT column and takes this without complaint, because it
/// is not storing a value so much as saying there is none.
struct NullDefault {
    std::int64_t               id = 0;
    std::optional<std::string> body;
};

/// The same column with a real default, which MySQL genuinely cannot store.
struct RealDefault {
    std::int64_t id = 0;
    std::string  body;
};

/// An ENUM with a default and an index over it. An enumeration renders as its
/// own type rather than as TEXT, so neither the default rule nor the
/// unindexable-text rule should reach it.
struct EnumColumn {
    std::int64_t id = 0;
    std::string  status;
};

/// Two tables that name an index the same way. Per-table on the MySQL family,
/// per-database on SQLite.
struct SharedIndexA {
    std::int64_t        id = 0;
    schemata::timestamp ts;
};

struct SharedIndexB {
    std::int64_t        id = 0;
    schemata::timestamp ts;
};

} // namespace

template <>
struct schemata::Entity<UnsignedKey> {
    static void describe(schemata::EntityBuilder<UnsignedKey>& e) {
        e.table("unsigned_key");
        e.key("id", &UnsignedKey::id).identity();
        e.prop("label", &UnsignedKey::label).max_length(32);
    }
};

template <>
struct schemata::Entity<NullDefault> {
    static void describe(schemata::EntityBuilder<NullDefault>& e) {
        e.table("null_default");
        e.key("id", &NullDefault::id);
        e.prop("body", &NullDefault::body).default_sql("NULL");
    }
};

template <>
struct schemata::Entity<RealDefault> {
    static void describe(schemata::EntityBuilder<RealDefault>& e) {
        e.table("real_default");
        e.key("id", &RealDefault::id);
        e.prop("body", &RealDefault::body).default_sql("''");
    }
};

template <>
struct schemata::Entity<EnumColumn> {
    static void describe(schemata::EntityBuilder<EnumColumn>& e) {
        e.table("enum_column");
        e.key("id", &EnumColumn::id);
        e.prop("status", &EnumColumn::status)
            .one_of({"draft", "live"})
            .default_sql("'draft'")
            .indexed("idx_status");
    }
};

template <>
struct schemata::Entity<SharedIndexA> {
    static void describe(schemata::EntityBuilder<SharedIndexA>& e) {
        e.table("shared_a");
        e.key("id", &SharedIndexA::id);
        e.prop("ts", &SharedIndexA::ts).indexed("idx_ts");
    }
};

template <>
struct schemata::Entity<SharedIndexB> {
    static void describe(schemata::EntityBuilder<SharedIndexB>& e) {
        e.table("shared_b");
        e.key("id", &SharedIndexB::id);
        e.prop("ts", &SharedIndexB::ts).indexed("idx_ts");
    }
};

TEST(core, an_unsigned_identity_column_is_allowed) {
    Model m;
    m.add<UnsignedKey>();

    CHECK(m.validate(Dialect::mysql).empty());
    CHECK(m.validate(Dialect::sqlite).empty());
}

TEST(core, a_default_null_on_a_text_column_is_allowed_on_mysql) {
    // A rule that could not tell DEFAULT NULL from a real default refused
    // twenty perfectly ordinary columns in a real schema.
    Model m;
    m.add<NullDefault>();
    CHECK(m.validate(Dialect::mysql).empty());
}

TEST(core, a_real_default_on_a_text_column_is_refused_on_mysql) {
    Model m;
    m.add<RealDefault>();
    CHECK(!m.validate(Dialect::mysql).empty());

    // MariaDB takes it from 10.2.1, which ensure_schema checks against the
    // live server rather than refusing here.
    CHECK(m.validate(Dialect::mariadb).empty());
}

TEST(core, an_enum_may_have_a_default_and_an_index) {
    // It renders as ENUM(...) rather than TEXT and is stored as a position,
    // so neither the TEXT-default rule nor the unindexable-text rule applies.
    Model m;
    m.add<EnumColumn>();

    CHECK(m.validate(Dialect::mysql).empty());
    CHECK(m.validate(Dialect::mariadb).empty());
    CHECK(m.validate(Dialect::sqlite).empty());
}

TEST(core, duplicate_index_names_are_a_sqlite_rule_only) {
    // Refusing this everywhere would mean a model scaffolded from a real
    // MySQL database could not be applied back to the database it came from.
    Model m;
    m.add<SharedIndexA>().add<SharedIndexB>();

    CHECK(m.validate(Dialect::mysql).empty());
    CHECK(m.validate(Dialect::mariadb).empty());
    CHECK(!m.validate(Dialect::sqlite).empty());
}

// ---------------------------------------------------------------------------
// Collations
// ---------------------------------------------------------------------------

namespace {

struct Collated {
    std::int64_t id = 0;
    std::string  name;
};

/// A collation asked for on a column that is not text, where no engine here
/// would have anywhere to put it.
struct CollatedNumber {
    std::int64_t id = 0;
    std::int64_t count = 0;
};

} // namespace

template <>
struct schemata::Entity<Collated> {
    static void describe(schemata::EntityBuilder<Collated>& e) {
        e.table("collated");
        e.key("id", &Collated::id);
        e.prop("name", &Collated::name).max_length(40).collation("ci");
    }
};

template <>
struct schemata::Entity<CollatedNumber> {
    static void describe(schemata::EntityBuilder<CollatedNumber>& e) {
        e.table("collated_number");
        e.key("id", &CollatedNumber::id);
        e.prop("count", &CollatedNumber::count).collation("ci");
    }
};

TEST(core, a_collation_mapped_for_every_dialect_is_accepted) {
    Model m;
    m.add<Collated>();
    m.collation("ci", Dialect::mysql, "utf8mb4_0900_ai_ci")
        .collation("ci", Dialect::mariadb, "utf8mb4_general_ci")
        .collation("ci", Dialect::sqlite, "NOCASE");

    CHECK(m.validate(Dialect::mysql).empty());
    CHECK(m.validate(Dialect::mariadb).empty());
    CHECK(m.validate(Dialect::sqlite).empty());
}

TEST(core, a_collation_the_model_does_not_map_is_refused) {
    // The loud gap, and the whole reason the alias exists. Falling back to
    // the engine's default here would be Schemata deciding that NOCASE is
    // close enough to utf8mb4_0900_ai_ci -- which is true for ASCII text and
    // false for anything else, and not a claim a library can make about
    // someone else's data.
    Model m;
    m.add<Collated>();
    m.collation("ci", Dialect::mysql, "utf8mb4_0900_ai_ci");

    CHECK(m.validate(Dialect::mysql).empty());

    // One message per alias, not per column. A scaffolded model can have one
    // collation on hundreds of columns, and the fix is a single line -- a
    // message each would bury it in its own repetition.
    const auto problems = m.validate(Dialect::sqlite);
    CHECK_EQ(problems.size(), std::size_t{1});
    if (!problems.empty()) {
        CHECK(problems.front().find("'ci'") != std::string::npos);
        CHECK(problems.front().find("collated.name") != std::string::npos);
        CHECK(problems.front().find("model.collation") != std::string::npos);
    }
}

TEST(core, a_collation_on_a_column_that_is_not_text_is_refused) {
    Model m;
    m.add<CollatedNumber>();
    m.collation("ci", Dialect::mysql, "utf8mb4_0900_ai_ci");

    CHECK(!m.validate(Dialect::mysql).empty());
}

TEST(core, a_collation_name_that_is_not_a_bare_word_is_refused_on_the_spot) {
    // Thrown rather than collected. A collation reaches the server as syntax
    // and there is no quoting both families accept, so the surface is closed
    // at the boundary -- the same treatment identifiers get, for the same
    // reason (D8).
    Model m;
    CHECK_THROWS_AS(m.collation("ci", Dialect::mysql, "utf8mb4_bin; DROP TABLE users"),
                    schemata::schema_error);
    CHECK_THROWS_AS(m.collation("ci", Dialect::sqlite, "NO CASE"),
                    schemata::schema_error);
    CHECK_NOTHROW(m.collation("ci", Dialect::sqlite, "NOCASE"));
}

TEST(core, remapping_a_collation_replaces_it_rather_than_adding_a_second) {
    Model m;
    m.collation("ci", Dialect::mysql, "utf8mb4_general_ci");
    m.collation("ci", Dialect::mysql, "utf8mb4_0900_ai_ci");

    CHECK_EQ(m.collations().entries().size(), std::size_t{1});
    const auto* name = m.collations().find("ci", Dialect::mysql);
    CHECK(name != nullptr);
    if (name != nullptr) {
        CHECK_EQ(*name, std::string("utf8mb4_0900_ai_ci"));
    }
}

template <>
struct schemata::Entity<CaseOnlyColumns> {
    static void describe(schemata::EntityBuilder<CaseOnlyColumns>& e) {
        e.table("case_only");
        e.key("id", &CaseOnlyColumns::id);
        e.prop("Foo", &CaseOnlyColumns::Foo).max_length(16);
        e.prop("foo", &CaseOnlyColumns::foo).max_length(16);
        e.prop("FOO", &CaseOnlyColumns::FOO).max_length(16);
    }
};

TEST(core, columns_differing_only_in_case_are_reported) {
    // Passed validate() on every dialect and then failed the migration:
    // "Duplicate column name 'foo'" from MySQL, "duplicate column name: foo"
    // from SQLite. Model::validate is documented to catch duplicate columns
    // that would otherwise surface as a failed migration, and this is that.
    Model m;
    m.add<CaseOnlyColumns>();

    CHECK(reports(m.validate(Dialect::sqlite), "declared more than once"));
    CHECK(reports(m.validate(Dialect::mysql), "declared more than once"));
    CHECK(reports(m.validate(Dialect::mariadb), "declared more than once"));
}

TEST(core, an_identifier_these_servers_cannot_describe_is_reported) {
    // A character outside the Basic Multilingual Plane stores fine in a
    // utf8mb4 column, but MySQL and MariaDB describe their own schema in
    // utf8mb3: information_schema and SHOW CREATE TABLE both render it as a
    // question mark. So the column could be created and then never read back,
    // and the differ compared the model against '?' forever -- an un-appliable
    // destructive diff on every run, or on a column name, ensure_schema
    // throwing every time. MariaDB refuses such an identifier outright.
    //
    // A clear refusal beats a permanently red gate. SQLite has no such
    // trouble and is left alone.
    const std::string emoji = "a😀b";

    CHECK(identifier_problem(emoji, Dialect::mysql).has_value());
    CHECK(identifier_problem(emoji, Dialect::mariadb).has_value());
    CHECK(!identifier_problem(emoji, Dialect::sqlite).has_value());

    // Ordinary non-ASCII is fine everywhere: this is about what the servers
    // can describe, not about being English.
    CHECK(!identifier_problem("café", Dialect::mysql).has_value());
    CHECK(!identifier_problem("日本語", Dialect::mysql).has_value());
}

TEST(core, a_name_full_of_sql_is_legal_and_stays_legal) {
    // Pinned deliberately, because it looks like a hole and is not one.
    // `Collations::add` refuses everything this name contains, so the two
    // rules read as an inconsistency -- and the tempting "fix" is to make
    // validate() demand a bare word too, which would refuse names that real
    // databases hold and that scaffold perfectly well today.
    //
    // The rules differ because the surfaces differ. An identifier is quoted
    // by delimiter doubling, which is the complete escape in both families,
    // so the rule only has to cover what the server will refuse. A collation
    // cannot be portably quoted at all, so there the rule is the whole
    // defence.
    const std::string hostile = "ev\"il; DROP TABLE item; --";

    for (const auto dialect : {Dialect::sqlite, Dialect::mysql, Dialect::mariadb}) {
        CHECK(!identifier_problem(hostile, dialect).has_value());

        // And the quoting really is complete: the name comes back out as one
        // identifier, with the delimiter doubled and nothing escaping it.
        const auto quoted = quote_identifier(hostile, dialect);
        CHECK(quoted.front() == quoted.back());
        CHECK(quoted.find("DROP TABLE") != std::string::npos);
    }

    // The stricter rule still applies where there is no quoting to fall back
    // on, which is the half that makes the asymmetry deliberate.
    CHECK(collation_problem(hostile).has_value());
    CHECK(collation_problem("with space").has_value());
    CHECK(!collation_problem("utf8mb4_0900_ai_ci").has_value());
}

TEST(core, a_composite_key_is_usable_alone_and_inert_relationally) {
    // Pinned because the doc comment on key() now claims it. A composite key
    // costs every declared relationship: nothing may reference the table and
    // nothing may navigate from it. Each refusal is precise and early, which
    // is the good half -- but the combined effect is a decision about the
    // entity's relationships, not only about its identity, and that is worth
    // a test as well as a sentence.
    {
        Model m;
        m.add<Warehouse>().add<Bin>();
        const auto problems = m.validate(Dialect::sqlite);
        CHECK(!problems.empty());
        CHECK(reports(problems, "single-column key"));
    }

    // The half that matters more: the table on its own is entirely ordinary.
    for (const auto dialect : {Dialect::sqlite, Dialect::mysql, Dialect::mariadb}) {
        Model m;
        m.add<LoneWarehouse>();
        CHECK(m.validate(dialect).empty());
    }
}

TEST(core, an_enumeration_value_the_server_cannot_describe_is_refused) {
    // An enumeration's values are its type, so they live in the schema
    // metadata -- and the MySQL family describes its own metadata in utf8mb3.
    // A value outside the Basic Multilingual Plane goes in and reads back as
    // '?', so the column would drift against the model for ever.
    Model m;
    m.add<Astral>();

    const auto problems = m.validate(Dialect::mysql);
    CHECK(!problems.empty());
    CHECK(reports(problems, "Basic Multilingual Plane"));
    CHECK(reports(m.validate(Dialect::mariadb), "Basic Multilingual Plane"));

    // SQLite writes the values into a CHECK constraint rather than a type, so
    // there is no metadata encoding to lose them and nothing to refuse.
    CHECK(m.validate(Dialect::sqlite).empty());
}

// ---------------------------------------------------------------------------
// Round 3: what the engines refuse that validate() let through
// ---------------------------------------------------------------------------

namespace {

/// `order_item.updated_at` and `order.item_updated_at`: two different columns
/// whose generated trigger names are the same string.
struct CollidingStampA {
    std::int64_t        id = 0;
    schemata::timestamp updated_at;
};

struct CollidingStampB {
    std::int64_t        id = 0;
    schemata::timestamp item_updated_at;
};

/// Two tables whose names differ only in case.
struct DupLower {
    std::int64_t id = 0;
};

struct DupUpper {
    std::int64_t id = 0;
};

/// Fixed lengths either side of what CHAR(n) and BINARY(n) can declare.
struct FixedTooLong {
    std::int64_t   id = 0;
    std::string    code;
    schemata::Blob digest;
};

struct FixedLongest {
    std::int64_t   id = 0;
    std::string    code;
    schemata::Blob digest;
};

/// A UUID key, and a UUID behind a unique index: BINARY(16) either way.
struct BinaryKey {
    schemata::Blob id;
    std::string    v;
};

struct BinaryUnique {
    std::int64_t   id = 0;
    schemata::Blob uuid;
};

/// A blob long enough to render as BLOB, behind an index.
struct IndexedLongBlob {
    std::int64_t   id = 0;
    schemata::Blob data;
};

/// Enumerations the engines refuse: members equal under the servers'
/// collation, and a member holding a NUL.
struct EnumCaseTwins {
    std::int64_t id = 0;
    std::string  v;
};

struct EnumNul {
    std::int64_t id = 0;
    std::string  v;
};

} // namespace

template <>
struct schemata::Entity<CollidingStampA> {
    static void describe(schemata::EntityBuilder<CollidingStampA>& e) {
        e.table("order_item");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, updated_at).on_update_now();
    }
};

template <>
struct schemata::Entity<CollidingStampB> {
    static void describe(schemata::EntityBuilder<CollidingStampB>& e) {
        e.table("order");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, item_updated_at).on_update_now();
    }
};

template <>
struct schemata::Entity<DupLower> {
    static void describe(schemata::EntityBuilder<DupLower>& e) {
        e.table("ord_dup");
        SCH_KEY(e, id).identity();
    }
};

template <>
struct schemata::Entity<DupUpper> {
    static void describe(schemata::EntityBuilder<DupUpper>& e) {
        e.table("ORD_DUP");
        SCH_KEY(e, id).identity();
    }
};

template <>
struct schemata::Entity<FixedTooLong> {
    static void describe(schemata::EntityBuilder<FixedTooLong>& e) {
        e.table("fixed_too_long");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, code).max_length(256).fixed_length();
        SCH_PROP(e, digest).max_length(256).fixed_length();
    }
};

template <>
struct schemata::Entity<FixedLongest> {
    static void describe(schemata::EntityBuilder<FixedLongest>& e) {
        e.table("fixed_longest");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, code).max_length(255).fixed_length();
        SCH_PROP(e, digest).max_length(255).fixed_length();
    }
};

template <>
struct schemata::Entity<BinaryKey> {
    static void describe(schemata::EntityBuilder<BinaryKey>& e) {
        e.table("binary_key");
        SCH_KEY(e, id).max_length(16).fixed_length();
        SCH_PROP(e, v).max_length(20);
    }
};

template <>
struct schemata::Entity<BinaryUnique> {
    static void describe(schemata::EntityBuilder<BinaryUnique>& e) {
        e.table("binary_unique");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, uuid).max_length(16).fixed_length().unique();
    }
};

template <>
struct schemata::Entity<IndexedLongBlob> {
    static void describe(schemata::EntityBuilder<IndexedLongBlob>& e) {
        e.table("indexed_long_blob");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, data).max_length(70000).indexed();
    }
};

template <>
struct schemata::Entity<EnumCaseTwins> {
    static void describe(schemata::EntityBuilder<EnumCaseTwins>& e) {
        e.table("enum_case_twins");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, v).one_of({"A", "a"});
    }
};

template <>
struct schemata::Entity<EnumNul> {
    static void describe(schemata::EntityBuilder<EnumNul>& e) {
        e.table("enum_nul");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, v).one_of({std::string("nul\0byte", 8), "z"});
    }
};

TEST(core, two_on_update_triggers_with_one_generated_name_are_refused_on_sqlite) {
    // `trg_<table>_<column>_on_update` joins with an underscore that either
    // part may contain, so `order_item.updated_at` and `order.item_updated_at`
    // both produce `trg_order_item_updated_at_on_update`. SQLite scopes the
    // name to the database: a fresh build failed on "already exists" for
    // ever, and an existing one had the reclaim hand the name back and forth
    // between the tables on every run, each time leaving one column that no
    // longer updated itself.
    //
    // Refused rather than renamed. The reader recognises the library's
    // triggers by name, so a new naming scheme would orphan every trigger
    // already in every database.
    Model m;
    m.add<CollidingStampA>().add<CollidingStampB>();

    const auto problems = m.validate(Dialect::sqlite);
    CHECK(reports(problems, "trg_order_item_updated_at_on_update"));
    CHECK(reports(problems, "order_item.updated_at"));
    CHECK(reports(problems, "order.item_updated_at"));

    // The clause is part of the column definition on the MySQL family, so
    // there is no trigger and no name to share.
    CHECK(m.validate(Dialect::mysql).empty());
    CHECK(m.validate(Dialect::mariadb).empty());

    // Either table on its own is ordinary.
    Model alone;
    alone.add<CollidingStampA>();
    CHECK(alone.validate(Dialect::sqlite).empty());
}

TEST(core, two_tables_whose_names_differ_only_in_case_are_refused) {
    // Every engine here compares table names without regard to case -- SQLite
    // always, the MySQL family on the hosts that fold -- so `ord_dup` and
    // `ORD_DUP` are one table declared twice, and every engine failed the
    // second CREATE TABLE. Columns were already checked this way.
    Model m;
    m.add<DupLower>().add<DupUpper>();

    for (const auto dialect : {Dialect::sqlite, Dialect::mysql, Dialect::mariadb}) {
        const auto problems = m.validate(dialect);
        CHECK(reports(problems, "ORD_DUP"));
        CHECK(reports(problems, "ord_dup"));
    }
}

TEST(core, a_fixed_length_past_what_char_can_declare_is_refused) {
    // CHAR(n) and BINARY(n) stop at 255 on both servers, whatever a varying
    // column could hold. The bound here was the VARCHAR/VARBINARY cut-over, so
    // CHAR(16383) and BINARY(65532) passed and were refused at CREATE TABLE
    // with 1074.
    Model m;
    m.add<FixedTooLong>();
    for (const auto dialect : {Dialect::sqlite, Dialect::mysql, Dialect::mariadb}) {
        const auto problems = m.validate(dialect);
        CHECK(reports(problems, "fixed_too_long.code"));
        CHECK(reports(problems, "fixed_too_long.digest"));
    }

    // 255 is a column both servers make.
    Model fits;
    fits.add<FixedLongest>();
    for (const auto dialect : {Dialect::sqlite, Dialect::mysql, Dialect::mariadb}) {
        CHECK(fits.validate(dialect).empty());
    }
}

TEST(core, an_index_over_a_declared_binary_column_is_accepted) {
    // A blob was costed as unindexable whatever its length, so a UUID key --
    // BINARY(16), which both servers index happily -- was refused by
    // validate(), by ensure_schema() and by verify_schema() on a schema the
    // servers had built. The message said the column had no declared length
    // when it declared sixteen.
    for (const auto dialect : {Dialect::sqlite, Dialect::mysql, Dialect::mariadb}) {
        Model key;
        key.add<BinaryKey>();
        CHECK(key.validate(dialect).empty());

        Model unique;
        unique.add<BinaryUnique>();
        CHECK(unique.validate(dialect).empty());
    }

    // A blob long enough to render as BLOB still cannot be indexed whole, and
    // the message no longer claims it has no length.
    Model long_blob;
    long_blob.add<IndexedLongBlob>();
    const auto problems = long_blob.validate(Dialect::mysql);
    CHECK(reports(problems, "indexed_long_blob.data"));
    CHECK(!reports(problems, "no declared length"));
}

TEST(core, enumeration_members_the_servers_call_equal_are_refused_there) {
    // MySQL and MariaDB compare ENUM members under the column's collation and
    // refuse `ENUM('A','a')` with 1291. SQLite's CHECK compares bytes and
    // takes both.
    Model m;
    m.add<EnumCaseTwins>();
    CHECK(reports(m.validate(Dialect::mysql), "enum_case_twins.v"));
    CHECK(reports(m.validate(Dialect::mariadb), "enum_case_twins.v"));
    CHECK(m.validate(Dialect::sqlite).empty());
}

TEST(core, an_enumeration_member_holding_a_nul_is_refused_everywhere) {
    // SQLite cuts the CREATE TABLE at the NUL and fails; the MySQL family
    // happens to store it. One rule for all three, and the message spells
    // the NUL out rather than being cut short by it.
    Model m;
    m.add<EnumNul>();
    for (const auto dialect : {Dialect::sqlite, Dialect::mysql, Dialect::mariadb}) {
        const auto problems = m.validate(dialect);
        CHECK(reports(problems, "enum_nul.v"));
        CHECK(reports(problems, "nul\\0byte"));
    }
}

namespace {

/// A table in the namespace SQLite keeps for itself.
struct ReservedBySqlite {
    std::int64_t id = 0;
};

/// A table in the namespace Schemata keeps for itself, spelled the way a
/// folding server would not store it.
struct ReservedByLibrary {
    std::int64_t id = 0;
};

/// A name that merely contains both reserved words.
struct MerelySimilar {
    std::int64_t id = 0;
};

} // namespace

template <>
struct schemata::Entity<ReservedBySqlite> {
    static void describe(schemata::EntityBuilder<ReservedBySqlite>& e) {
        e.table("SQLite_stat");
        SCH_KEY(e, id).identity();
    }
};

template <>
struct schemata::Entity<ReservedByLibrary> {
    static void describe(schemata::EntityBuilder<ReservedByLibrary>& e) {
        e.table("__Schemata_meta");
        SCH_KEY(e, id).identity();
    }
};

template <>
struct schemata::Entity<MerelySimilar> {
    static void describe(schemata::EntityBuilder<MerelySimilar>& e) {
        e.table("my_sqlite___schemata_log");
        SCH_KEY(e, id).identity();
    }
};

TEST(core, a_table_name_an_engine_or_the_library_reserves_is_refused) {
    // SQLite refuses to create a table whose name begins `sqlite_`, in any
    // case, and the server reader skipped one on every engine: a model naming
    // it built the table on MySQL and proposed building it again on every run
    // after. `__schemata_` is where the library keeps its own tables, and a
    // model table called `__schemata_meta` was that table. Refused on every
    // dialect, because a model has to stay portable.
    Model m;
    m.add<ReservedBySqlite>().add<ReservedByLibrary>();
    for (const auto dialect : {Dialect::sqlite, Dialect::mysql, Dialect::mariadb}) {
        const auto problems = m.validate(dialect);
        CHECK(reports(problems, "table 'SQLite_stat'"));
        CHECK(reports(problems, "table '__Schemata_meta'"));
        CHECK(reports(problems, "reserved"));
    }

    Model similar;
    similar.add<MerelySimilar>();
    for (const auto dialect : {Dialect::sqlite, Dialect::mysql, Dialect::mariadb}) {
        CHECK(similar.validate(dialect).empty());
    }
}


// ---------------------------------------------------------------------------
// CHECK expressions
//
// Thin on purpose: a CHECK is raw SQL and there is no grammar here to hold it
// to. What is refused is only what is wrong under every engine's grammar, and
// the reason to refuse it here is that a CREATE TABLE which fails on a stray
// bracket reports the bracket rather than the model that wrote it.
// ---------------------------------------------------------------------------

namespace {

/// A model built by hand, because the builder cannot express a broken one:
/// every one of these is a typed-in string.
[[nodiscard]] Model model_with_column_check(std::string expression) {
    Model  m;
    Table  t;
    t.name = "t";

    Column id;
    id.name        = "id";
    id.type        = ColumnType::int64;
    id.primary_key = true;
    t.columns.push_back(std::move(id));

    Column level;
    level.name  = "level";
    level.type  = ColumnType::int64;
    level.check = std::move(expression);
    t.columns.push_back(std::move(level));

    m.add_table(std::move(t));
    return m;
}

} // namespace

TEST(core, an_empty_check_is_reported) {
    CHECK(reports(model_with_column_check("").validate(Dialect::sqlite), "empty"));
    CHECK(reports(model_with_column_check("   ").validate(Dialect::sqlite), "empty"));
}

TEST(core, an_unbalanced_check_is_reported) {
    CHECK(reports(model_with_column_check("(level >= 1").validate(Dialect::sqlite),
                  "leaves a parenthesis open"));
    CHECK(reports(model_with_column_check("level >= 1)").validate(Dialect::sqlite),
                  "closes a parenthesis it never opened"));
}

TEST(core, a_check_carrying_a_statement_terminator_is_reported) {
    // Not a sanitiser -- the expression comes from the model, the same as a
    // default does. A semicolon is simply never part of an expression, and one
    // here means a whole statement was pasted in by mistake.
    CHECK(reports(model_with_column_check("level >= 1; DROP TABLE t").validate(Dialect::sqlite),
                  "semicolon"));
}

TEST(core, a_check_with_an_unterminated_quote_is_reported) {
    CHECK(reports(model_with_column_check("name <> 'x").validate(Dialect::sqlite),
                  "leaves a quote open"));
}

TEST(core, an_ordinary_check_is_accepted) {
    CHECK_EQ(model_with_column_check("level >= 1").validate(Dialect::sqlite).size(),
             std::size_t{0});
    CHECK_EQ(model_with_column_check("level IN (1, 2, 3)").validate(Dialect::sqlite).size(),
             std::size_t{0});
    CHECK_EQ(model_with_column_check("name <> 'it''s'").validate(Dialect::sqlite).size(),
             std::size_t{0});
}

namespace {

/// `fk_codes (code)` and `fk_uses (code) -> fk_codes (code)`, each text column
/// naming the collation alias given, or none for an empty one, in a model whose
/// default is `bin` when `with_default`.
Model keyed_on_text(std::string_view parent, std::string_view child, bool with_default) {
    const auto text = [](std::string name, std::string_view collation, bool key) {
        Column c;
        c.name        = std::move(name);
        c.type        = ColumnType::text;
        c.max_length  = 16;
        c.collation   = std::string(collation);
        c.primary_key = key;
        return c;
    };
    Column id;
    id.name        = "id";
    id.type        = ColumnType::int64;
    id.primary_key = true;

    Table codes;
    codes.name = "fk_codes";
    codes.columns.push_back(text("code", parent, true));

    Table uses;
    uses.name = "fk_uses";
    uses.columns.push_back(id);
    uses.columns.push_back(text("code", child, false));
    ForeignKey fk;
    fk.name               = "FK_fk_uses_code";
    fk.columns            = {"code"};
    fk.referenced_table   = "fk_codes";
    fk.referenced_columns = {"code"};
    uses.foreign_keys.push_back(fk);

    Model m;
    m.add_table(codes);
    m.add_table(uses);
    m.collation("bin", Dialect::mysql, "utf8mb4_0900_bin")
        .collation("bin", Dialect::mariadb, "utf8mb4_bin")
        .collation("uni", Dialect::mysql, "utf8mb4_unicode_ci")
        .collation("uni", Dialect::mariadb, "utf8mb4_unicode_ci");
    if (with_default) {
        m.default_collation("bin");
    }
    return m;
}

} // namespace

TEST(core, a_text_key_whose_two_ends_collate_differently_is_refused) {
    // The parent names a collation and the child takes the model's default,
    // which is another: the server refuses the key (3780) at CREATE TABLE, or
    // with the key already lifted partway through a run that moves one end.
    for (const auto dialect : {Dialect::mysql, Dialect::mariadb}) {
        const auto parent_names = keyed_on_text("uni", "", true).validate(dialect);
        CHECK(reports(parent_names,
                      "foreign key 'FK_fk_uses_code' pairs fk_uses.code, collated utf8mb4_"));
        CHECK(reports(parent_names, "fk_codes.code, collated utf8mb4_unicode_ci"));
        CHECK(reports(parent_names,
                      dialect == Dialect::mysql ? "MySQL refuses" : "MariaDB refuses"));
        CHECK(reports(parent_names,
                      dialect == Dialect::mysql ? "(3780)" : "(1005, errno 150)"));

        // And the other way round.
        const auto child_names = keyed_on_text("", "uni", true).validate(dialect);
        CHECK(reports(child_names, "fk_uses.code, collated utf8mb4_unicode_ci"));

        // The same collation either way passes: declared on both, or the
        // default on both, or declared as the default on one.
        CHECK(keyed_on_text("uni", "uni", true).validate(dialect).empty());
        CHECK(keyed_on_text("", "", true).validate(dialect).empty());
        CHECK(keyed_on_text("bin", "", true).validate(dialect).empty());

        // Without a default, a column naming none is the server's to judge.
        CHECK(keyed_on_text("uni", "", false).validate(dialect).empty());
    }

    // SQLite compares text by the parent's rule whatever the child's is.
    CHECK(!reports(keyed_on_text("", "uni", true).validate(Dialect::sqlite), "3780"));
}

namespace {

/// `<table> (id, <column> CHECK (<column> > 0))`.
Table checked_table(std::string name, std::string column) {
    Column id;
    id.name        = "id";
    id.type        = ColumnType::int64;
    id.primary_key = true;
    Column checked;
    checked.name     = column;
    checked.type     = ColumnType::int64;
    checked.nullable = true;
    checked.check    = column + " > 0";
    Table table;
    table.name    = std::move(name);
    table.columns = {id, checked};
    return table;
}

} // namespace

TEST(core, two_checks_of_one_name_are_refused_where_the_server_would) {
    // `a_b.c` and `a.b_c` both name their column's CHECK `CK_a_b_c`. MySQL
    // keeps a CHECK's name unique across the schema, so the second table's
    // CREATE was refused (3822) with the first already made; MariaDB keeps
    // one per table, and SQLite keeps none, so both take the pair.
    Model generated;
    generated.add_table(checked_table("a_b", "c"));
    generated.add_table(checked_table("a", "b_c"));
    const auto mysql = generated.validate(Dialect::mysql);
    CHECK(reports(mysql,
                  "the CHECK on a_b.c and the CHECK on a.b_c are both named 'CK_a_b_c'"));
    CHECK(reports(mysql, "3822"));
    CHECK(generated.validate(Dialect::mariadb).empty());
    CHECK(generated.validate(Dialect::sqlite).empty());

    // A table's CHECK given the name its column's own CHECK has: one table,
    // so both servers refuse it at CREATE TABLE. SQLite writes a column's own
    // CHECK unnamed beside it, so there the name is the table CHECK's alone.
    auto items = checked_table("items", "qty");
    TableCheck named;
    named.name       = "CK_items_qty";
    named.expression = "qty < 100";
    items.checks.push_back(named);
    Model explicit_name;
    explicit_name.add_table(items);
    for (const auto dialect : {Dialect::mysql, Dialect::mariadb}) {
        const auto problems = explicit_name.validate(dialect);
        CHECK(reports(problems, "the CHECK on items.qty and CHECK 'CK_items_qty' on 'items' "
                                "are both named 'CK_items_qty'"));
    }
    CHECK(reports(explicit_name.validate(Dialect::mariadb), "1826"));
    CHECK(explicit_name.validate(Dialect::sqlite).empty());

    // Two table CHECKs of one name are refused there all the same.
    TableCheck twin;
    twin.name       = "CK_items_ceiling";
    twin.expression = "qty < 100";
    TableCheck other = twin;
    other.expression = "qty <> 42";
    auto twins       = checked_table("items", "qty");
    twins.checks     = {twin, other};
    Model twice;
    twice.add_table(twins);
    CHECK(reports(twice.validate(Dialect::sqlite),
                  "CHECK 'CK_items_ceiling' on 'items' and CHECK 'CK_items_ceiling' on "
                  "'items' are both named 'CK_items_ceiling'"));

    // Named apart, nothing to say.
    items.checks.front().name = "CK_items_qty_ceiling";
    Model apart;
    apart.add_table(items);
    for (const auto dialect : {Dialect::mysql, Dialect::mariadb, Dialect::sqlite}) {
        CHECK(apart.validate(dialect).empty());
    }
}

TEST(core, a_literal_the_server_respells_in_a_check_is_refused_on_the_mysql_family) {
    // MySQL stores `x'61'`, `0x61`, `b'1100001'` and `0b1100001` as `0x61` and
    // `N'a'` as `_utf8mb3'a'`; MariaDB stores all five as `'a'`. The CHECK read
    // back never says what the model's does, so it was drift on every run and
    // the ADD proposed again, to be refused as a duplicate name.
    const auto with_rule = [](std::string rule) {
        Column id;
        id.name        = "id";
        id.type        = ColumnType::int64;
        id.primary_key = true;
        Column code;
        code.name       = "code";
        code.type       = ColumnType::text;
        code.max_length = 8;
        code.nullable   = true;
        code.check      = std::move(rule);
        Table table;
        table.name    = "lits";
        table.columns = {id, code};
        Model m;
        m.add_table(table);
        return m;
    };
    const std::vector<std::pair<std::string, std::string>> respelled{
        {"code <> x'61'", "x'61' is a hex literal"},
        {"code <> X'61'", "X'61' is a hex literal"},
        {"code <> 0x61", "0x61 is a hex literal"},
        {"code <> b'1100001'", "b'1100001' is a bit literal"},
        {"code <> B'1100001'", "B'1100001' is a bit literal"},
        {"code <> 0b1100001", "0b1100001 is a bit literal"},
        {"code <> N'a'", "N'a' is a national literal"},
        {"code IN ('b', n'a')", "n'a' is a national literal"},
    };
    for (const auto& [rule, said] : respelled) {
        for (const auto dialect : {Dialect::mysql, Dialect::mariadb}) {
            const auto problems = with_rule(rule).validate(dialect);
            CHECK(reports(problems, said));
            CHECK(reports(problems, "write it as a plain string or number"));
        }
    }
    // SQLite keeps the text it was given, and a blob literal is one there.
    CHECK(with_rule("code <> x'61'").validate(Dialect::sqlite).empty());

    // What reads back as itself is fine: a plain literal, `_binary`, a word
    // that is only a column called `b`, and a literal holding the text.
    for (const auto dialect : {Dialect::mysql, Dialect::mariadb}) {
        CHECK(with_rule("code <> 'a'").validate(dialect).empty());
        CHECK(with_rule("code <> _binary'a'").validate(dialect).empty());
        CHECK(with_rule("code <> 'x''61'''").validate(dialect).empty());
        CHECK(with_rule("code <> 'N' AND code <> '0x61'").validate(dialect).empty());
    }

    // `0x` and `0b` are literals only in lower case and followed by a digit of
    // their base alone; `0X61`, `0B1` and `0xg` are identifiers to the server,
    // which it reads as columns, and nothing it respells.
    for (const auto dialect : {Dialect::mysql, Dialect::mariadb}) {
        for (const std::string rule : {"code <> 0X61", "code <> 0B1", "code <> 0xg",
                                       "code <> 0b12"}) {
            const auto problems = with_rule(rule).validate(dialect);
            CHECK(!reports(problems, "is a hex literal"));
            CHECK(!reports(problems, "is a bit literal"));
        }
    }
}

// ---------------------------------------------------------------------------
// Rules a model opts into (R41)
// ---------------------------------------------------------------------------

namespace {

/// A unique column that may be NULL, and a unique index over one that may.
struct NullableUnique {
    std::int64_t               id = 0;
    std::optional<std::string> code;
};

struct NullableInUniqueIndex {
    std::int64_t                id = 0;
    std::int64_t                a  = 0;
    std::optional<std::int64_t> b;
};

/// The same shapes, NOT NULL.
struct PlainUnique {
    std::int64_t id = 0;
    std::string  code;
    std::int64_t a = 0;
    std::int64_t b = 0;
};

/// A parent, and children keyed to it: with no index, with one whose leading
/// column the key is, with one it is only the second column of, keyed on a
/// unique column, and keyed through its own primary key.
struct RuleParent {
    std::int64_t id = 0;
};

struct UnindexedChild {
    std::int64_t id        = 0;
    std::int64_t parent_id = 0;
};

struct LeadingIndexChild {
    std::int64_t id        = 0;
    std::int64_t parent_id = 0;
    std::int64_t rank      = 0;
};

struct TrailingIndexChild {
    std::int64_t id        = 0;
    std::int64_t parent_id = 0;
    std::int64_t rank      = 0;
};

struct UniqueKeyChild {
    std::int64_t id        = 0;
    std::int64_t parent_id = 0;
};

struct SharedKeyChild {
    std::int64_t parent_id = 0;
    std::string  note;
};

} // namespace

template <>
struct schemata::Entity<NullableUnique> {
    static void describe(EntityBuilder<NullableUnique>& e) {
        e.table("nullable_unique");
        SCH_KEY(e, id);
        SCH_PROP(e, code).max_length(16).unique();
    }
};

template <>
struct schemata::Entity<NullableInUniqueIndex> {
    static void describe(EntityBuilder<NullableInUniqueIndex>& e) {
        e.table("nullable_in_unique_index");
        SCH_KEY(e, id);
        SCH_PROP(e, a);
        SCH_PROP(e, b);
        e.index({"a", "b"}, true);
    }
};

template <>
struct schemata::Entity<PlainUnique> {
    static void describe(EntityBuilder<PlainUnique>& e) {
        e.table("plain_unique");
        SCH_KEY(e, id);
        SCH_PROP(e, code).max_length(16).unique();
        SCH_PROP(e, a);
        SCH_PROP(e, b);
        e.index({"a", "b"}, true);
    }
};

template <>
struct schemata::Entity<RuleParent> {
    static void describe(EntityBuilder<RuleParent>& e) {
        e.table("rule_parent");
        SCH_KEY(e, id);
    }
};

template <>
struct schemata::Entity<UnindexedChild> {
    static void describe(EntityBuilder<UnindexedChild>& e) {
        e.table("unindexed_child");
        SCH_KEY(e, id);
        SCH_PROP(e, parent_id);
        e.belongs_to<RuleParent>(&UnindexedChild::parent_id);
    }
};

template <>
struct schemata::Entity<LeadingIndexChild> {
    static void describe(EntityBuilder<LeadingIndexChild>& e) {
        e.table("leading_index_child");
        SCH_KEY(e, id);
        SCH_PROP(e, parent_id);
        SCH_PROP(e, rank);
        e.belongs_to<RuleParent>(&LeadingIndexChild::parent_id);
        e.index({"parent_id", "rank"});
    }
};

template <>
struct schemata::Entity<TrailingIndexChild> {
    static void describe(EntityBuilder<TrailingIndexChild>& e) {
        e.table("trailing_index_child");
        SCH_KEY(e, id);
        SCH_PROP(e, parent_id);
        SCH_PROP(e, rank);
        e.belongs_to<RuleParent>(&TrailingIndexChild::parent_id);
        e.index({"rank", "parent_id"});
    }
};

template <>
struct schemata::Entity<UniqueKeyChild> {
    static void describe(EntityBuilder<UniqueKeyChild>& e) {
        e.table("unique_key_child");
        SCH_KEY(e, id);
        SCH_PROP(e, parent_id).unique();
        e.belongs_to<RuleParent>(&UniqueKeyChild::parent_id);
    }
};

template <>
struct schemata::Entity<SharedKeyChild> {
    static void describe(EntityBuilder<SharedKeyChild>& e) {
        e.table("shared_key_child");
        SCH_KEY(e, parent_id);
        SCH_PROP(e, note).max_length(16);
        e.belongs_to<RuleParent>(&SharedKeyChild::parent_id);
    }
};

// Each rule, turned on, refuses its case on every engine, naming the table, the
// columns and the key; turned off -- the default -- the same model passes.
TEST(core, a_nullable_unique_key_is_refused_when_asked) {
    Model nullable;
    nullable.add<NullableUnique>().add<NullableInUniqueIndex>();
    Model plain;
    plain.add<PlainUnique>();

    ValidateOptions rule;
    rule.unique_columns_not_null = true;
    for (const auto dialect : {Dialect::sqlite, Dialect::mysql, Dialect::mariadb}) {
        CHECK(nullable.validate(dialect).empty());
        CHECK(nullable.validate(dialect, ValidateOptions{}).empty());

        const auto problems = nullable.validate(dialect, rule);
        CHECK_EQ(problems.size(), std::size_t{2});
        CHECK(reports(problems, "table 'nullable_unique': column 'code' is unique() and "
                                "nullable"));
        CHECK(reports(problems, "table 'nullable_in_unique_index': unique index "
                                "'UX_nullable_in_unique_index_a_b' on (a, b) is over "
                                "nullable column(s) (b)"));

        CHECK(plain.validate(dialect, rule).empty());
    }
}

TEST(core, a_foreign_key_without_an_index_is_refused_when_asked) {
    Model unindexed;
    unindexed.add<RuleParent>().add<UnindexedChild>().add<TrailingIndexChild>();
    Model indexed;
    indexed.add<RuleParent>()
        .add<LeadingIndexChild>()
        .add<UniqueKeyChild>()
        .add<SharedKeyChild>();

    ValidateOptions rule;
    rule.foreign_keys_indexed = true;
    for (const auto dialect : {Dialect::sqlite, Dialect::mysql, Dialect::mariadb}) {
        CHECK(unindexed.validate(dialect).empty());

        const auto problems = unindexed.validate(dialect, rule);
        CHECK_EQ(problems.size(), std::size_t{2});
        CHECK(reports(problems, "table 'unindexed_child': foreign key "
                                "'FK_unindexed_child_rule_parent_parent_id' on (parent_id) is "
                                "not the leading columns of any index"));
        // Second in an index is not leading it.
        CHECK(reports(problems, "table 'trailing_index_child': foreign key"));
        CHECK(reports(problems, "e.index({\"parent_id\"})"));

        // Leading an index, a unique() column, or the primary key: each is an
        // index to check by.
        CHECK(indexed.validate(dialect, rule).empty());
    }

    // Both rules at once report both.
    ValidateOptions both;
    both.foreign_keys_indexed    = true;
    both.unique_columns_not_null = true;
    Model mixed;
    mixed.add<RuleParent>().add<UnindexedChild>().add<NullableUnique>();
    CHECK_EQ(mixed.validate(Dialect::sqlite, both).size(), std::size_t{2});
}
