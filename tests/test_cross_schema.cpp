// Foreign keys into another schema, without a server.
//
// A key names its schema by an alias the model chooses, and the alias is bound
// to the server's name for it only when a schema is ensured. So the model, its
// fingerprint and its validation never see a schema name, and everything the
// differ compares and writes sees nothing else. These pin both halves; the
// MySQL suite proves the statements against a server.

#include "harness.h"
#include "schema/bookkeeping.h"

#include <algorithm>
#include <cstdint>
#include <cstddef>
#include <string>
#include <string_view>
#include <typeindex>
#include <vector>

#include <schemata/core/error.h>
#include <schemata/model/entity.h>
#include <schemata/scaffold/emit.h>
#include <schemata/schema/differ.h>
#include <schemata/schema/snapshot.h>
#include <schemata/sql/ddl.h>

using namespace schemata;

namespace {

struct XsItem {
    std::int64_t id{};
    std::string  name;
};

struct XsPlayerItem {
    std::int64_t id{};
    std::int64_t item_id{};
};

struct XsLocalItem {
    std::int64_t id{};
};

struct XsBuyback {
    std::int64_t id{};
    std::int64_t character_id{};
    std::int64_t account_id{};
};

struct XsNamedKey {
    std::int64_t id{};
    std::int64_t item_id{};
};

} // namespace

template <>
struct schemata::Entity<XsItem> {
    static void describe(EntityBuilder<XsItem>& e) {
        e.table("items");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, name).max_length(64);
    }
};

template <>
struct schemata::Entity<XsPlayerItem> {
    static void describe(EntityBuilder<XsPlayerItem>& e) {
        e.table("player_items");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, item_id);
        e.references({"item_id"}, "world", "items", {"id"});
    }
};

// Shares its name with the table the key above reaches into another schema
// for, which is the case a key read as local gets wrong.
template <>
struct schemata::Entity<XsLocalItem> {
    static void describe(EntityBuilder<XsLocalItem>& e) {
        e.table("items");
        SCH_KEY(e, id).identity();
    }
};

template <>
struct schemata::Entity<XsBuyback> {
    static void describe(EntityBuilder<XsBuyback>& e) {
        // Keys before the table name, so the generated name has to wait for it.
        SCH_KEY(e, id).identity();
        SCH_PROP(e, character_id);
        SCH_PROP(e, account_id);
        e.references({"character_id", "account_id"}, "player", "characters",
                     {"id", "account_id"})
            .on_delete(ReferentialAction::cascade);
        e.table("buyback_history");
    }
};

template <>
struct schemata::Entity<XsNamedKey> {
    static void describe(EntityBuilder<XsNamedKey>& e) {
        e.table("named_keys");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, item_id);
        e.references({"item_id"}, "world", "items", {"id"}).constraint_name("fk_named_item");
    }
};

namespace {

SnapshotColumn snap_column(std::string name, bool primary = false) {
    SnapshotColumn c;
    c.name          = std::move(name);
    c.type          = ColumnType::int64;
    c.declared_type = "bigint";
    c.primary_key   = primary;
    c.identity      = primary;
    return c;
}

/// `player_items` as ensure_schema would have left it, with its key pointing
/// wherever `schema` says.
SchemaSnapshot player_snapshot(std::string schema, std::string current = "hb_dev_player") {
    SnapshotTable table;
    table.name    = "player_items";
    table.engine  = "InnoDB";
    table.columns = {snap_column("id", true), snap_column("item_id")};

    SnapshotIndex primary;
    primary.name    = "PRIMARY";
    primary.columns = {"id"};
    primary.unique  = true;
    primary.primary = true;
    table.indexes.push_back(primary);

    SnapshotIndex backing;
    backing.name              = "FK_player_items_items_item_id";
    backing.columns           = {"item_id"};
    backing.constraint_backed = true;
    table.indexes.push_back(backing);

    SnapshotForeignKey fk;
    fk.name               = "FK_player_items_items_item_id";
    fk.columns            = {"item_id"};
    fk.referenced_table   = "items";
    fk.referenced_columns = {"id"};
    fk.referenced_schema  = std::move(schema);
    table.foreign_keys.push_back(fk);

    SchemaSnapshot snapshot;
    snapshot.dialect = Dialect::mysql;
    snapshot.schema  = std::move(current);
    snapshot.tables.push_back(std::move(table));
    return snapshot;
}

// The form the README shows for a binding that carries the other schema's
// model: it has to compile as written.
[[maybe_unused]] const SchemaBindings readme_bindings = [] {
    static const Model world_model;
    return SchemaBindings{{"world", {"hb_dev_world", &world_model}}};
}();

DiffOptions bound_to(std::string world) {
    DiffOptions options;
    options.schema_bindings = {{"world", SchemaBinding{std::move(world)}}};
    return options;
}

bool has(const SchemaDiff& diff, OperationKind kind) {
    return std::any_of(diff.operations.begin(), diff.operations.end(),
                       [&](const SchemaOperation& op) { return op.kind == kind; });
}

std::string thrown_by(const auto& call) {
    try {
        call();
    } catch (const schema_error& e) {
        return e.what();
    }
    return {};
}

} // namespace

TEST(core, a_key_into_another_schema_is_declared_with_an_alias) {
    Model model;
    model.add<XsPlayerItem>();

    const auto& fk = model.find<XsPlayerItem>()->foreign_keys.at(0);
    CHECK_EQ(fk.referenced_schema, std::string("world"));
    CHECK_EQ(fk.referenced_table, std::string("items"));
    CHECK(fk.referenced_columns == std::vector<std::string>{"id"});
    CHECK_EQ(fk.name, std::string("FK_player_items_items_item_id"));
}

TEST(core, a_generated_key_name_waits_for_the_table_name) {
    Model model;
    model.add<XsBuyback>();
    const auto& fk = model.find<XsBuyback>()->foreign_keys.at(0);
    CHECK_EQ(fk.name, std::string("FK_buyback_history_characters_character_id"));
    CHECK(fk.columns == (std::vector<std::string>{"character_id", "account_id"}));
    CHECK(fk.on_delete == ReferentialAction::cascade);

    Model named;
    named.add<XsNamedKey>();
    CHECK_EQ(named.find<XsNamedKey>()->foreign_keys.at(0).name, std::string("fk_named_item"));
}

TEST(core, only_mysql_takes_a_key_into_another_schema) {
    Model model;
    model.add<XsPlayerItem>();

    CHECK(model.validate(Dialect::mysql).empty());
    for (const auto dialect : {Dialect::sqlite, Dialect::mariadb}) {
        const auto problems = model.validate(dialect);
        CHECK_EQ(problems.size(), std::size_t{1});
        CHECK(!problems.empty() && problems.front().find("MySQL only") != std::string::npos);
        CHECK(!problems.empty() && problems.front().find("'world'") != std::string::npos);
    }
}

TEST(core, a_key_into_this_schema_by_name_must_name_a_mapped_table) {
    Table orphan;
    orphan.name = "orphans";
    Column id;
    id.name        = "id";
    id.type        = ColumnType::int64;
    id.primary_key = true;
    orphan.columns.push_back(id);
    Column parent = id;
    parent.name        = "parent_id";
    parent.primary_key = false;
    orphan.columns.push_back(parent);

    ForeignKey fk;
    fk.columns            = {"parent_id", "missing"};
    fk.referenced_table   = "parents";
    fk.referenced_columns = {"id"};
    orphan.foreign_keys.push_back(fk);

    Model model;
    model.add_table(orphan);
    const auto problems = model.validate(Dialect::mysql);

    const auto said = [&](std::string_view text) {
        return std::any_of(problems.begin(), problems.end(), [&](const std::string& p) {
            return p.find(text) != std::string::npos;
        });
    };
    CHECK(said("names column 'missing', which orphans does not have"));
    CHECK(said("references table 'parents', which this model does not map"));
    CHECK(said("has 2 column(s) but references 1"));
    // Named when it was added, from the table it is on.
    CHECK(said("FK_orphans_parents_parent_id"));
}

TEST(core, an_unowned_key_validates_and_is_refused_into_a_mapped_table) {
    Table child;
    child.name = "children";
    Column id;
    id.name        = "id";
    id.type        = ColumnType::int64;
    id.primary_key = true;
    child.columns.push_back(id);
    Column parent = id;
    parent.name        = "parent_id";
    parent.primary_key = false;
    child.columns.push_back(parent);

    ForeignKey fk;
    fk.columns            = {"parent_id"};
    fk.referenced_table   = "parents";
    fk.referenced_columns = {"id"};
    fk.unowned            = true;
    child.foreign_keys.push_back(fk);

    const auto said = [](const std::vector<std::string>& problems, std::string_view text) {
        return std::any_of(problems.begin(), problems.end(), [&](const std::string& p) {
            return p.find(text) != std::string::npos;
        });
    };

    for (const auto dialect : {Dialect::sqlite, Dialect::mysql, Dialect::mariadb}) {
        Model unowned;
        unowned.add_table(child);
        CHECK(unowned.validate(dialect).empty());

        // The same key, owned, is still refused into a table nobody maps.
        Table owned = child;
        owned.foreign_keys.front().unowned = false;
        Model plain;
        plain.add_table(owned);
        CHECK(said(plain.validate(dialect), "which this model does not map"));

        // Unowned into a table this model maps.
        Table parents;
        parents.name = "parents";
        parents.columns.push_back(id);
        Model mapped;
        mapped.add_table(child).add_table(parents);
        CHECK(said(mapped.validate(dialect), "as unowned, but this model maps 'parents'"));

        // The same, with the table named in another case: folded as the
        // differ folds names, so still the model's own.
        Table cased = parents;
        cased.name  = "Parents";
        Model mapped_cased;
        mapped_cased.add_table(child).add_table(cased);
        CHECK(said(mapped_cased.validate(dialect), "as unowned, but this model maps"));

        Model retiring;
        retiring.add_table(child).retire_table("PARENTS");
        CHECK(said(retiring.validate(dialect), "and this model retires 'parents'"));
    }

    // Owned and unowned fingerprint apart.
    Model a;
    a.add_table(child);
    Table owned = child;
    owned.foreign_keys.front().unowned = false;
    Model b;
    b.add_table(owned);
    CHECK(a.fingerprint(Dialect::sqlite) != b.fingerprint(Dialect::sqlite));
}

TEST(core, a_foreign_key_name_is_unique_across_a_server_schema) {
    Model model;
    model.add<XsPlayerItem>().add<XsNamedKey>();
    CHECK(model.validate(Dialect::mysql).empty());

    Table copy = *model.find<XsNamedKey>();
    copy.name  = "named_keys_2";
    copy.entity = std::type_index(typeid(void));
    Model twice;
    twice.add<XsNamedKey>().add_table(copy);
    const auto problems = twice.validate(Dialect::mysql);
    CHECK(std::any_of(problems.begin(), problems.end(), [](const std::string& p) {
        return p.find("'fk_named_item'") != std::string::npos &&
               p.find("unique across the schema") != std::string::npos;
    }));
}

TEST(core, the_fingerprint_carries_the_alias_and_never_a_binding) {
    // On MySQL, which is the only family a key into another schema is
    // declared for.
    Model a;
    a.add<XsPlayerItem>();
    Model b;
    b.add<XsPlayerItem>();
    CHECK_EQ(a.fingerprint(Dialect::mysql), b.fingerprint(Dialect::mysql));

    // The same key into this schema's own `items` is a different model.
    Table local        = *a.find<XsPlayerItem>();
    local.entity       = std::type_index(typeid(void));
    local.foreign_keys.at(0).referenced_schema.clear();
    Model here;
    here.add_table(local);
    CHECK(here.fingerprint(Dialect::mysql) != a.fingerprint(Dialect::mysql));

    // And so is one into a schema known by another alias.
    Table other                                 = *a.find<XsPlayerItem>();
    other.entity                                = std::type_index(typeid(void));
    other.foreign_keys.at(0).referenced_schema = "catalogue";
    Model elsewhere;
    elsewhere.add_table(other);
    CHECK(elsewhere.fingerprint(Dialect::mysql) != a.fingerprint(Dialect::mysql));
}


// The bindings are recorded beside the fingerprint as the server compares
// the names: folded where lower_case_table_names folds them, so a binding
// spelt `World_X` on one run and `world_x` on the next is not a move there --
// and is one where the server compares names as written.
TEST(core, a_binding_is_recorded_as_the_server_compares_its_name) {
    Model model;
    model.add<XsPlayerItem>();
    const SchemaBindings upper{{"world", "Hb_Dev_World"}};
    const SchemaBindings lower{{"world", "hb_dev_world"}};

    const auto nl = std::string{static_cast<char>(10)};
    CHECK_EQ(detail::binding_record(model, upper, true), "world=hb_dev_world" + nl);
    CHECK_EQ(detail::binding_record(model, upper, true),
             detail::binding_record(model, lower, true));
    CHECK_EQ(detail::binding_record(model, upper, false), "world=Hb_Dev_World" + nl);
    CHECK(detail::binding_record(model, upper, false) !=
          detail::binding_record(model, lower, false));

    // A model whose keys stay home records nothing, bound or not.
    Model local;
    local.add<XsItem>();
    CHECK(detail::binding_record(local, upper, true).empty());
}

TEST(core, the_referenced_table_is_qualified_part_by_part) {
    ForeignKey fk;
    fk.name               = "fk_x";
    fk.columns            = {"item_id"};
    fk.referenced_schema  = "hb_dev_world";
    fk.referenced_table   = "items";
    fk.referenced_columns = {"id"};
    fk.on_delete          = ReferentialAction::cascade;

    CHECK_EQ(add_foreign_key_sql("player_items", fk, Dialect::mysql),
             std::string("ALTER TABLE `player_items` ADD CONSTRAINT `fk_x` FOREIGN KEY "
                         "(`item_id`) REFERENCES `hb_dev_world`.`items` (`id`) ON DELETE CASCADE"));
}

TEST(core, a_new_table_references_the_bound_schema) {
    Model model;
    model.add<XsPlayerItem>();

    SchemaSnapshot empty;
    empty.dialect = Dialect::mysql;
    empty.schema  = "hb_dev_player";

    const auto diff = diff_schema(model, empty, Dialect::mysql, bound_to("hb_dev_world"));
    CHECK_EQ(diff.operations.size(), std::size_t{1});
    if (diff.operations.empty()) {
        return;
    }
    const auto& create = diff.operations.front().statements.front();
    CHECK(create.find("REFERENCES `hb_dev_world`.`items` (`id`)") != std::string::npos);
}

TEST(core, an_alias_nobody_bound_is_refused_naming_it) {
    Model model;
    model.add<XsPlayerItem>();

    const auto said = thrown_by([&] {
        (void)diff_schema(model, player_snapshot("hb_dev_world"), Dialect::mysql, {});
    });
    CHECK(said.find("'world'") != std::string::npos);
    CHECK(said.find("FK_player_items_items_item_id") != std::string::npos);
    CHECK(said.find("schema_bindings") != std::string::npos);
}

TEST(core, a_key_into_the_bound_schema_matches) {
    Model model;
    model.add<XsPlayerItem>();
    CHECK(diff_schema(model, player_snapshot("hb_dev_world"), Dialect::mysql,
                      bound_to("hb_dev_world"))
              .empty());

    // The same model in another environment, against that environment's schema.
    CHECK(diff_schema(model, player_snapshot("hbv_17_world", "hbv_17_player"), Dialect::mysql,
                      bound_to("hbv_17_world"))
              .empty());
}

TEST(core, a_key_into_another_schema_than_the_bound_one_is_recreated) {
    Model model;
    model.add<XsPlayerItem>();

    for (const std::string live : {"hb_test_world", ""}) {
        const auto diff = diff_schema(model, player_snapshot(live), Dialect::mysql,
                                      bound_to("hb_dev_world"));
        CHECK(has(diff, OperationKind::drop_foreign_key));
        CHECK(has(diff, OperationKind::add_foreign_key));
        const auto statements = diff.statements();
        CHECK(std::any_of(statements.begin(), statements.end(), [](const std::string& s) {
            return s.find("REFERENCES `hb_dev_world`.`items`") != std::string::npos;
        }));
    }
}

TEST(core, a_binding_to_the_schema_itself_is_a_key_into_it) {
    Model model;
    model.add<XsPlayerItem>();
    // The reader reports a key into its own schema with no schema at all.
    CHECK(diff_schema(model, player_snapshot("", "hb_dev_world"), Dialect::mysql,
                      bound_to("hb_dev_world"))
              .empty());
}

TEST(core, an_unmodelled_key_into_another_schema_is_proposed_for_drop) {
    Model declared;
    declared.add<XsPlayerItem>();
    Table bare  = *declared.find<XsPlayerItem>();
    bare.entity = std::type_index(typeid(void));
    bare.foreign_keys.clear();
    Model model;
    model.add_table(bare);

    const auto diff = diff_schema(model, player_snapshot("hb_dev_world"), Dialect::mysql, {});

    // With the index InnoDB made for it, which DROP FOREIGN KEY leaves behind
    // and the next run would otherwise find undeclared.
    CHECK_EQ(diff.operations.size(), std::size_t{2});
    if (diff.operations.size() != 2) {
        return;
    }
    CHECK(diff.operations[0].kind == OperationKind::drop_foreign_key);
    CHECK_EQ(diff.operations[0].object, std::string("FK_player_items_items_item_id"));
    CHECK(diff.operations[1].kind == OperationKind::drop_index);
    CHECK_EQ(diff.operations[1].object, std::string("FK_player_items_items_item_id"));
}

TEST(core, a_key_into_another_schema_orders_nothing_here) {
    // The model also maps a table called `items` of its own. The key reaches
    // into `world` for another one, so it neither waits for this one nor is a
    // key onto it.
    Model model;
    model.add<XsPlayerItem>().add<XsLocalItem>();

    std::vector<std::string> cyclic;
    const auto               order = creation_order(model, &cyclic);
    CHECK(cyclic.empty());
    CHECK_EQ(order.size(), std::size_t{2});
    if (order.size() == 2) {
        CHECK_EQ(order.front()->name, std::string("items"));  // alphabetical, not by the key
    }
}

TEST(core, the_scaffolder_leaves_a_key_into_another_schema_to_be_declared_by_hand) {
    // This schema has an `items` of its own. Taken by name, the key into
    // `hb_dev_world.items` became a belongs_to onto it -- a different key,
    // which the next verify would have proposed replacing.
    auto          snapshot = player_snapshot("hb_dev_world");
    SnapshotTable local;
    local.name    = "items";
    local.engine  = "InnoDB";
    local.columns = {snap_column("id", true)};
    SnapshotIndex primary;
    primary.name    = "PRIMARY";
    primary.columns = {"id"};
    primary.unique  = true;
    primary.primary = true;
    local.indexes.push_back(primary);
    snapshot.tables.push_back(local);

    const auto left_out = scaffold::omissions(snapshot);
    CHECK(std::any_of(left_out.begin(), left_out.end(), [](const std::string& line) {
        return line.find("FK_player_items_items_item_id") != std::string::npos &&
               line.find("another schema") != std::string::npos &&
               line.find("references()") != std::string::npos;
    }));

    for (const auto& file : scaffold::emit(snapshot)) {
        CHECK(file.content.find("e.belongs_to<") == std::string::npos);
    }
}
