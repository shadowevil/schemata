#pragma once

// Foreign keys into another schema, against a live MySQL.
//
// Three scratch schemas stand in for Helbreath's world, player and gamedata:
// `player_items.item_id -> world.items(id)`, a single-column key taking no
// action, and `buyback_history(character_id, account_id) ->
// player.characters(id, account_id)`, a composite one that cascades. Each is
// ensured from its own model, bound to the others by alias, in the order the
// keys run.
//
// MySQL only. MariaDB refuses the key at validate(), which the core suite pins.

#include "db_config.h"
#include "harness.h"
#include "mysql_family_tests.h"

#include <cstdint>
#include <format>
#include <string>
#include <string_view>

#include <schemata/core/error.h>
#include <schemata/model/entity.h>
#include <schemata/model/model.h>
#include <schemata/schema/manage.h>
#include <schemata/schema/snapshot.h>

namespace sch_test::cross_schema {

struct XlItem {
    std::int64_t id{};
    std::string  name;
};

// The same table with a key of another signedness.
struct XlUnsignedItem {
    std::uint64_t id{};
    std::string   name;
};

struct XlCharacter {
    std::int64_t id{};
    std::int64_t account_id{};
    std::string  name;
};

// The same table without the unique index the composite key stands on.
struct XlBareCharacter {
    std::int64_t id{};
    std::int64_t account_id{};
    std::string  name;
};

// The same table with the unique index over the pair in the other order.
struct XlReversedCharacter {
    std::int64_t id{};
    std::int64_t account_id{};
    std::string  name;
};

struct XlPlayerItem {
    std::int64_t id{};
    std::int64_t character_id{};
    std::int64_t item_id{};
};

// A key onto a string, at three lengths of the referenced column.
struct XlCode {
    std::int64_t id{};
    std::string  code;
};
struct XlWideCode {
    std::int64_t id{};
    std::string  code;
};
struct XlLongCode {
    std::int64_t id{};
    std::string  code;
};
struct XlCodeUse {
    std::int64_t id{};
    std::string  code;
};

// The same table with no key onto `characters`, so a model can leave
// `characters` out.
struct XlLoosePlayerItem {
    std::int64_t id{};
    std::int64_t character_id{};
    std::int64_t item_id{};
};

struct XlBuyback {
    std::int64_t id{};
    std::int64_t character_id{};
    std::int64_t account_id{};
};

} // namespace sch_test::cross_schema

template <>
struct schemata::Entity<sch_test::cross_schema::XlItem> {
    static void describe(EntityBuilder<sch_test::cross_schema::XlItem>& e) {
        e.table("items");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, name).max_length(64);
    }
};

template <>
struct schemata::Entity<sch_test::cross_schema::XlUnsignedItem> {
    static void describe(EntityBuilder<sch_test::cross_schema::XlUnsignedItem>& e) {
        e.table("items");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, name).max_length(64);
    }
};

template <>
struct schemata::Entity<sch_test::cross_schema::XlCharacter> {
    static void describe(EntityBuilder<sch_test::cross_schema::XlCharacter>& e) {
        e.table("characters");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, account_id);
        SCH_PROP(e, name).max_length(32);
        e.index({"id", "account_id"}, true, "UX_characters_id_account");
    }
};

template <>
struct schemata::Entity<sch_test::cross_schema::XlBareCharacter> {
    static void describe(EntityBuilder<sch_test::cross_schema::XlBareCharacter>& e) {
        e.table("characters");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, account_id);
        SCH_PROP(e, name).max_length(32);
    }
};

template <>
struct schemata::Entity<sch_test::cross_schema::XlReversedCharacter> {
    static void describe(EntityBuilder<sch_test::cross_schema::XlReversedCharacter>& e) {
        e.table("characters");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, account_id);
        SCH_PROP(e, name).max_length(32);
        e.index({"account_id", "id"}, true, "UX_characters_account_id");
    }
};

template <>
struct schemata::Entity<sch_test::cross_schema::XlCode> {
    static void describe(EntityBuilder<sch_test::cross_schema::XlCode>& e) {
        e.table("codes");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, code).max_length(16).unique();
    }
};

template <>
struct schemata::Entity<sch_test::cross_schema::XlWideCode> {
    static void describe(EntityBuilder<sch_test::cross_schema::XlWideCode>& e) {
        e.table("codes");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, code).max_length(40).unique();
    }
};

template <>
struct schemata::Entity<sch_test::cross_schema::XlLongCode> {
    static void describe(EntityBuilder<sch_test::cross_schema::XlLongCode>& e) {
        e.table("codes");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, code).max_length(300).unique();
    }
};

template <>
struct schemata::Entity<sch_test::cross_schema::XlCodeUse> {
    static void describe(EntityBuilder<sch_test::cross_schema::XlCodeUse>& e) {
        e.table("code_uses");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, code).max_length(16);
        e.references({"code"}, "world", "codes", {"code"});
    }
};

template <>
struct schemata::Entity<sch_test::cross_schema::XlPlayerItem> {
    static void describe(EntityBuilder<sch_test::cross_schema::XlPlayerItem>& e) {
        using sch_test::cross_schema::XlCharacter;
        e.table("player_items");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, character_id);
        SCH_PROP(e, item_id);
        e.belongs_to<XlCharacter>(&sch_test::cross_schema::XlPlayerItem::character_id)
            .on_delete(ReferentialAction::cascade);
        e.references({"item_id"}, "world", "items", {"id"});
    }
};

template <>
struct schemata::Entity<sch_test::cross_schema::XlLoosePlayerItem> {
    static void describe(EntityBuilder<sch_test::cross_schema::XlLoosePlayerItem>& e) {
        e.table("player_items");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, character_id);
        SCH_PROP(e, item_id);
        e.references({"item_id"}, "world", "items", {"id"});
    }
};

template <>
struct schemata::Entity<sch_test::cross_schema::XlBuyback> {
    static void describe(EntityBuilder<sch_test::cross_schema::XlBuyback>& e) {
        e.table("buyback_history");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, character_id);
        SCH_PROP(e, account_id);
        e.references({"character_id", "account_id"}, "player", "characters",
                     {"id", "account_id"})
            .on_delete(ReferentialAction::cascade);
    }
};

namespace sch_test::cross_schema {

using mysql_family::scratch;

inline constexpr std::string_view item_key    = "FK_player_items_items_item_id";
inline constexpr std::string_view buyback_key = "FK_buyback_history_characters_character_id";

inline schemata::Model world_model() {
    schemata::Model m;
    m.add<XlItem>();
    return m;
}

inline schemata::Model player_model() {
    schemata::Model m;
    m.add<XlCharacter>().add<XlPlayerItem>();
    return m;
}

inline schemata::Model gamedata_model() {
    schemata::Model m;
    m.add<XlBuyback>();
    return m;
}

inline schemata::DiffOptions binding(std::string_view alias, const ScratchDatabase& schema) {
    schemata::DiffOptions options;
    options.schema_bindings = {{std::string{alias}, schema.name()}};
    return options;
}

inline std::string refusal(const auto& call) {
    try {
        (void)call();
    } catch (const schemata::schema_error& e) {
        return e.what();
    }
    return {};
}

inline std::int64_t count(schemata::driver::Connection& db, std::string_view table) {
    auto stmt = db.prepare(std::format("SELECT COUNT(*) FROM {}", table));
    return stmt->step() ? stmt->get_int64(0) : -1;
}

/// Ensure all three, in the order their keys run.
inline void build(const ScratchDatabase& world, const ScratchDatabase& player,
                  const ScratchDatabase& gamedata) {
    schemata::ensure_schema(world.db(), world_model());
    schemata::ensure_schema(player.db(), player_model(), binding("world", world));
    schemata::ensure_schema(gamedata.db(), gamedata_model(), binding("player", player));
}

inline void keys_into_other_schemas_are_created_and_converge(std::string_view p,
                                                             std::uint16_t    port,
                                                             const ConnectFn& c) {
    auto world    = scratch(p, port, c);
    auto player   = scratch(p, port, c);
    auto gamedata = scratch(p, port, c);

    schemata::ensure_schema(world.db(), world_model());
    const auto made = schemata::ensure_schema(player.db(), player_model(), binding("world", world));
    CHECK(made.applied > 0);
    const auto composite =
        schemata::ensure_schema(gamedata.db(), gamedata_model(), binding("player", player));
    CHECK(composite.applied > 0);

    // Read back through the schema each key names.
    const auto player_live = schemata::read_schema(player.db());
    const auto* holder     = player_live.find("player_items");
    CHECK(holder != nullptr);
    if (holder != nullptr) {
        const auto* key = holder->find_foreign_key(item_key);
        CHECK(key != nullptr);
        if (key != nullptr) {
            CHECK_EQ(key->referenced_schema, world.name());
            CHECK_EQ(key->referenced_table, std::string("items"));
        }
        // The key into this schema reads exactly as it did.
        const auto* local = holder->find_foreign_key("FK_player_items_characters_character_id");
        CHECK(local != nullptr && local->referenced_schema.empty());
    }
    // And the composite one is seen from the table it references.
    const auto* characters = player_live.find("characters");
    CHECK(characters != nullptr && characters->referenced_from.size() == 1);
    if (characters != nullptr && characters->referenced_from.size() == 1) {
        const auto& inbound = characters->referenced_from.front();
        CHECK_EQ(inbound.schema, gamedata.name());
        CHECK_EQ(inbound.table, std::string("buyback_history"));
        CHECK_EQ(inbound.name, std::string(buyback_key));
        CHECK_EQ(inbound.referenced_columns.size(), std::size_t{2});
    }

    // Again, reading everything: nothing to do.
    const auto converged = [](const ScratchDatabase& db, const schemata::Model& model,
                              const schemata::DiffOptions& options) {
        auto again               = options;
        again.ignore_fingerprint = true;
        const auto rerun         = schemata::ensure_schema(db.db(), model, again);
        if (!rerun.diff.empty()) {
            sch_test::fail(__FILE__, __LINE__, rerun.diff.report());
        }
        CHECK_EQ(rerun.applied, std::size_t{0});

        CHECK(schemata::ensure_schema(db.db(), model, options).skipped_by_fingerprint);
        CHECK(schemata::verify_schema(db.db(), model, options.schema_bindings).empty());
    };
    converged(player, player_model(), binding("world", world));
    converged(gamedata, gamedata_model(), binding("player", player));

    // Without the binding the alias is refused by name, not read as this schema.
    const auto said = refusal([&] { return schemata::verify_schema(player.db(), player_model()); });
    CHECK(said.find("'world'") != std::string::npos);
    CHECK(said.find("schema_bindings") != std::string::npos);
    CHECK(refusal([&] { return schemata::ensure_schema(player.db(), player_model()); })
              .find("'world'") != std::string::npos);
}

inline void keys_into_other_schemas_cascade_and_refuse(std::string_view p, std::uint16_t port,
                                                       const ConnectFn& c) {
    auto world    = scratch(p, port, c);
    auto player   = scratch(p, port, c);
    auto gamedata = scratch(p, port, c);
    build(world, player, gamedata);

    world.db().execute("INSERT INTO items (id, name) VALUES (7, 'sword')");
    player.db().execute("INSERT INTO characters (id, account_id, name) VALUES (1, 100, 'ann')");
    player.db().execute("INSERT INTO player_items (id, character_id, item_id) VALUES (1, 1, 7)");
    gamedata.db().execute(
        "INSERT INTO buyback_history (id, character_id, account_id) VALUES (1, 1, 100)");

    // NO ACTION: a held item cannot go, and a missing one cannot be held.
    CHECK_THROWS_AS(world.db().execute("DELETE FROM items WHERE id = 7"),
                    schemata::constraint_violation);
    CHECK_THROWS_AS(
        player.db().execute("INSERT INTO player_items (id, character_id, item_id) VALUES (2, 1, 99)"),
        schemata::constraint_violation);

    // The composite key holds both columns to the same row.
    CHECK_THROWS_AS(gamedata.db().execute("INSERT INTO buyback_history (id, character_id, "
                                          "account_id) VALUES (2, 1, 101)"),
                    schemata::constraint_violation);

    // CASCADE: the character goes, and its history in the other schema with it.
    CHECK_EQ(count(gamedata.db(), "buyback_history"), std::int64_t{1});
    player.db().execute("DELETE FROM characters WHERE id = 1");
    CHECK_EQ(count(gamedata.db(), "buyback_history"), std::int64_t{0});
    CHECK_EQ(count(player.db(), "player_items"), std::int64_t{0});

    // With nothing holding it, the item goes.
    CHECK_NOTHROW(world.db().execute("DELETE FROM items WHERE id = 7"));
}

inline void one_model_bound_to_two_environments_fingerprints_alike(std::string_view p,
                                                                   std::uint16_t    port,
                                                                   const ConnectFn& c) {
    auto world_a  = scratch(p, port, c);
    auto world_b  = scratch(p, port, c);
    auto player_a = scratch(p, port, c);
    auto player_b = scratch(p, port, c);

    schemata::ensure_schema(world_a.db(), world_model());
    schemata::ensure_schema(world_b.db(), world_model());
    schemata::ensure_schema(player_a.db(), player_model(), binding("world", world_a));
    schemata::ensure_schema(player_b.db(), player_model(), binding("world", world_b));

    // One model, one fingerprint, whichever schema it was bound to.
    const auto fingerprint = schemata::recorded_fingerprint(player_a.db());
    CHECK(!fingerprint.empty());
    CHECK_EQ(schemata::recorded_fingerprint(player_b.db()), fingerprint);
    CHECK_EQ(player_model().fingerprint(player_a.db().dialect()), fingerprint);

    CHECK(schemata::verify_schema(player_a.db(), player_model(),
                                  binding("world", world_a).schema_bindings)
              .empty());
    CHECK(schemata::verify_schema(player_b.db(), player_model(),
                                  binding("world", world_b).schema_bindings)
              .empty());

    // Bound elsewhere, the same database is not in line: its key points at
    // the schema it was built against.
    const auto moved = schemata::verify_schema(player_a.db(), player_model(),
                                               binding("world", world_b).schema_bindings);
    CHECK(!moved.empty());

    // And ensure_schema does not trust the fingerprint past a new binding.
    auto rebind              = binding("world", world_b);
    rebind.allow_destructive = true;  // recreating a key checks the rows again
    const auto healed        = schemata::ensure_schema(player_a.db(), player_model(), rebind);
    CHECK(!healed.skipped_by_fingerprint);
    CHECK(healed.applied > 0);

    const auto live = schemata::read_schema(player_a.db());
    const auto* key =
        live.find("player_items") != nullptr ? live.find("player_items")->find_foreign_key(item_key)
                                             : nullptr;
    CHECK(key != nullptr && key->referenced_schema == world_b.name());
    CHECK(schemata::ensure_schema(player_a.db(), player_model(), binding("world", world_b))
              .skipped_by_fingerprint);
}

inline void an_unmodelled_key_into_another_schema_is_dropped(std::string_view p,
                                                              std::uint16_t    port,
                                                              const ConnectFn& c) {
    auto world  = scratch(p, port, c);
    auto player = scratch(p, port, c);
    schemata::ensure_schema(world.db(), world_model());
    schemata::ensure_schema(player.db(), player_model(), binding("world", world));

    player.db().execute(std::format(
        "ALTER TABLE player_items ADD CONSTRAINT fk_by_hand FOREIGN KEY (item_id) "
        "REFERENCES {}.items (id)",
        schemata::quote_identifier(world.name(), player.db().dialect())));

    const auto options = binding("world", world);
    const auto drift   = schemata::verify_schema(player.db(), player_model(), options.schema_bindings);

    // The key, and the index InnoDB made for it, which would outlive it.
    CHECK_EQ(drift.operations.size(), std::size_t{2});
    if (drift.operations.size() == 2) {
        CHECK(drift.operations[0].kind == schemata::OperationKind::drop_foreign_key);
        CHECK_EQ(drift.operations[0].object, std::string("fk_by_hand"));
        CHECK(drift.operations[0].severity == schemata::Severity::destructive);
        CHECK(drift.operations[1].kind == schemata::OperationKind::drop_index);
    }

    auto heal               = options;
    heal.allow_destructive  = true;
    heal.ignore_fingerprint = true;
    schemata::ensure_schema(player.db(), player_model(), heal);
    const auto after = schemata::verify_schema(player.db(), player_model(), options.schema_bindings);
    if (!after.empty()) {
        sch_test::fail(__FILE__, __LINE__, after.report());
    }
}

inline void a_key_the_referenced_schema_cannot_take_is_refused_naming_it(std::string_view p,
                                                                         std::uint16_t    port,
                                                                         const ConnectFn& c) {
    auto world  = scratch(p, port, c);
    auto player = scratch(p, port, c);

    // `world` is there and empty: ensured in the wrong order.
    auto said = refusal(
        [&] { return schemata::ensure_schema(player.db(), player_model(), binding("world", world)); });
    CHECK(said.find("Ensure 'world' first") != std::string::npos);
    CHECK(said.find(world.name()) != std::string::npos);
    CHECK(said.find("'items'") != std::string::npos);
    // Refused before anything ran.
    CHECK(schemata::read_schema(player.db()).tables.empty());

    // Bound to a schema the server does not have at all.
    schemata::DiffOptions nowhere;
    nowhere.schema_bindings = {{"world", std::string(scratch_prefix) + "no_such_world"}};
    said = refusal([&] { return schemata::ensure_schema(player.db(), player_model(), nowhere); });
    CHECK(said.find("has no schema") != std::string::npos);
    CHECK(said.find("no_such_world") != std::string::npos);

    // Bound to a name no schema can have: the binding's problem, where quoting
    // it into the key would have raised std::invalid_argument.
    schemata::DiffOptions misnamed;
    misnamed.schema_bindings = {{"world", std::string("w\0x", 3)}};
    said = refusal(
        [&] { return schemata::ensure_schema(player.db(), player_model(), misnamed); });
    CHECK(said.find("cannot be a schema's name") != std::string::npos);
    CHECK(schemata::read_schema(player.db()).tables.empty());

    // A key onto an unsigned column from a signed one.
    schemata::Model unsigned_world;
    unsigned_world.add<XlUnsignedItem>();
    schemata::ensure_schema(world.db(), unsigned_world);
    said = refusal(
        [&] { return schemata::ensure_schema(player.db(), player_model(), binding("world", world)); });
    CHECK(said.find("3780") != std::string::npos);
    CHECK(said.find("unsigned") != std::string::npos);
    CHECK(schemata::read_schema(player.db()).tables.empty());

    // The same, caught from the other schema's model before the server is asked.
    schemata::DiffOptions with_model;
    with_model.schema_bindings = {{"world", schemata::SchemaBinding{world.name(), &unsigned_world}}};
    said = refusal([&] { return schemata::ensure_schema(player.db(), player_model(), with_model); });
    CHECK(said.find("uint64") != std::string::npos);
}

inline void a_unique_index_in_the_other_order_does_not_cover_a_key(std::string_view p,
                                                                   std::uint16_t    port,
                                                                   const ConnectFn& c) {
    // A unique index over (account_id, id) is not one over (id, account_id):
    // MySQL 8.4 refuses the key (6125), so the call does first, and says why.
    auto player   = scratch(p, port, c);
    auto gamedata = scratch(p, port, c);

    schemata::Model reversed;
    reversed.add<XlReversedCharacter>();
    schemata::ensure_schema(player.db(), reversed);

    auto said = refusal([&] {
        return schemata::ensure_schema(gamedata.db(), gamedata_model(), binding("player", player));
    });
    CHECK(said.find(buyback_key) != std::string::npos);
    CHECK(said.find("in that order") != std::string::npos);
    CHECK(schemata::read_schema(gamedata.db()).tables.empty());

    // And from the model, before the server is asked anything.
    schemata::DiffOptions judged;
    judged.schema_bindings = {{"player", schemata::SchemaBinding{player.name(), &reversed}}};
    said = refusal([&] { return schemata::ensure_schema(gamedata.db(), gamedata_model(), judged); });
    CHECK(said.find("neither the primary key nor a unique index") != std::string::npos);
}

inline void a_string_under_a_key_lengthens_while_its_length_fits_a_byte(std::string_view p,
                                                                        std::uint16_t    port,
                                                                        const ConnectFn& c) {
    // MySQL takes VARCHAR(16) to VARCHAR(40) under a key from another schema
    // and refuses VARCHAR(300) (1833), which needs a second byte to count its
    // length. The first goes through; the second is refused before it runs,
    // naming the key.
    auto world = scratch(p, port, c);
    auto uses  = scratch(p, port, c);

    schemata::Model codes;
    codes.add<XlCode>();
    schemata::ensure_schema(world.db(), codes);
    schemata::Model users;
    users.add<XlCodeUse>();
    schemata::ensure_schema(uses.db(), users, binding("world", world));

    schemata::Model wide;
    wide.add<XlWideCode>();
    const auto widened = schemata::ensure_schema(world.db(), wide);
    CHECK(widened.applied > 0);
    CHECK(schemata::verify_schema(world.db(), wide).empty());

    schemata::Model longer;
    longer.add<XlLongCode>();
    const auto said = refusal([&] { return schemata::ensure_schema(world.db(), longer); });
    CHECK(said.find("FK_code_uses_codes_code") != std::string::npos);
    CHECK(said.find(uses.name()) != std::string::npos);
    CHECK(schemata::verify_schema(world.db(), wide).empty());
}

inline void a_change_a_key_in_another_schema_stands_on_is_refused(std::string_view p,
                                                                  std::uint16_t    port,
                                                                  const ConnectFn& c) {
    auto world    = scratch(p, port, c);
    auto player   = scratch(p, port, c);
    auto gamedata = scratch(p, port, c);
    build(world, player, gamedata);

    auto everything               = binding("world", world);
    everything.allow_destructive  = true;
    everything.ignore_fingerprint = true;

    // Taking away the unique index gamedata's composite key stands on.
    schemata::Model bare;
    bare.add<XlBareCharacter>().add<XlLoosePlayerItem>();
    auto said = refusal([&] { return schemata::ensure_schema(player.db(), bare, everything); });
    CHECK(said.find(buyback_key) != std::string::npos);
    CHECK(said.find(gamedata.name()) != std::string::npos);
    CHECK(said.find("UX_characters_id_account") != std::string::npos);

    // Dropping the table it references.
    schemata::Model without;
    without.add<XlLoosePlayerItem>();
    auto dropping              = everything;
    dropping.drop_extra_tables = true;
    said = refusal([&] { return schemata::ensure_schema(player.db(), without, dropping); });
    CHECK(said.find("drop table 'characters'") != std::string::npos);
    CHECK(said.find(buyback_key) != std::string::npos);

    // verify_schema refuses what ensure_schema would.
    CHECK_THROWS_AS(schemata::verify_schema(player.db(), bare, everything.schema_bindings),
                    schemata::schema_error);

    // Nothing moved.
    CHECK(schemata::verify_schema(player.db(), player_model(), everything.schema_bindings).empty());

    // And the other schema's model, given, says the same about the key itself
    // before anything is read.
    schemata::DiffOptions judged;
    judged.schema_bindings = {{"player", schemata::SchemaBinding{player.name(), &bare}}};
    said = refusal([&] { return schemata::ensure_schema(gamedata.db(), gamedata_model(), judged); });
    CHECK(said.find("neither the primary key nor a unique index") != std::string::npos);
}

/// The pilot's R30 across two schemas. A text key into another schema cannot
/// have either end moved to another collation alone -- MySQL refuses (3780) --
/// and a run moves the columns of its own schema only. Ensuring the child
/// schema used to lift the key, move its column and fail putting the key back,
/// leaving it dropped. Both schemas' runs are refused before anything is sent,
/// naming the key, both columns, both collations and the order that works;
/// that order then works.
inline void a_text_key_across_schemas_is_refused_a_collation_move_on_one_end(
    std::string_view p, std::uint16_t port, const ConnectFn& c) {
    auto world = scratch(p, port, c);
    auto uses  = scratch(p, port, c);

    schemata::Model codes;
    codes.add<XlCode>();
    schemata::Model users;
    users.add<XlCodeUse>();
    schemata::ensure_schema(world.db(), codes);
    schemata::ensure_schema(uses.db(), users, binding("world", world));
    world.db().execute("INSERT INTO codes (id, code) VALUES (1, 'a1')");
    uses.db().execute("INSERT INTO code_uses (id, code) VALUES (1, 'a1')");

    const auto old = mysql_family::column_collation(uses.db(), "code_uses", "code");
    const std::string moved = "utf8mb4_0900_bin";
    CHECK(old != moved);
    const auto key = std::string("FK_code_uses_codes_code");

    const auto has_key = [&] {
        const auto live   = schemata::read_schema(uses.db());
        const auto* table = live.find("code_uses");
        return table != nullptr && table->find_foreign_key(key) != nullptr;
    };

    // The child's end: refused with nothing sent, the key where it was.
    schemata::Model users_moved;
    users_moved.add<XlCodeUse>();
    mysql_family::with_default_collation(users_moved);
    // Without allow_destructive, as a TEST or PROD world runs it: nothing in
    // the order below needs it.
    auto everything               = binding("world", world);
    everything.ignore_fingerprint = true;
    const auto altered = mysql_family::session_status(uses.db(), "Com_alter_table");
    auto said =
        refusal([&] { return schemata::ensure_schema(uses.db(), users_moved, everything); });
    CHECK(said.find(key) != std::string::npos);
    CHECK(said.find(std::format("code_uses.code from {} to {}", old, moved)) !=
          std::string::npos);
    CHECK(said.find(std::format("{}.codes.code is collated {}", world.name(), old)) !=
          std::string::npos);
    // Named with its schema, so it runs as given from any session.
    CHECK(said.find(std::format("ALTER TABLE `{}`.`code_uses` DROP FOREIGN KEY "
                                "`FK_code_uses_codes_code`",
                                uses.name())) != std::string::npos);
    CHECK(said.find("ensure 'world' from a model giving codes.code utf8mb4_0900_bin") !=
          std::string::npos);
    CHECK_EQ(mysql_family::session_status(uses.db(), "Com_alter_table"), altered);
    CHECK(has_key());
    CHECK_EQ(mysql_family::column_collation(uses.db(), "code_uses", "code"), old);

    // The parent's end: refused as before, now naming both collations and the
    // same order.
    schemata::Model codes_moved;
    codes_moved.add<XlCode>();
    mysql_family::with_default_collation(codes_moved);
    schemata::DiffOptions heal;
    heal.ignore_fingerprint = true;
    said = refusal([&] { return schemata::ensure_schema(world.db(), codes_moved, heal); });
    CHECK(said.find(key) != std::string::npos);
    CHECK(said.find(std::format("{}.code_uses.code is collated {}", uses.name(), old)) !=
          std::string::npos);
    CHECK(said.find(std::format("moves codes.code from {} to {}", old, moved)) !=
          std::string::npos);
    CHECK(has_key());

    // And the order works: the key off by hand, the parent's schema, then the
    // child's, which moves its column and puts the key back.
    uses.db().execute(std::format("ALTER TABLE code_uses DROP FOREIGN KEY {}", key));
    (void)schemata::ensure_schema(world.db(), codes_moved, heal);
    CHECK_EQ(mysql_family::column_collation(world.db(), "codes", "code"), moved);
    (void)schemata::ensure_schema(uses.db(), users_moved, everything);
    CHECK_EQ(mysql_family::column_collation(uses.db(), "code_uses", "code"), moved);
    CHECK(has_key());
    CHECK(schemata::verify_schema(world.db(), codes_moved).empty());
    CHECK(schemata::verify_schema(uses.db(), users_moved, everything.schema_bindings).empty());
    CHECK_EQ(count(uses.db(), "code_uses"), std::int64_t{1});
}

/// R36 across schemas. The composite, cascading key into `player`, left under
/// a legacy name by another tool, is renamed in place by a default run of
/// `gamedata`: one additive operation, its index renamed with it, the key
/// still pointing into `player` and still cascading. The next run finds
/// nothing.
inline void a_key_into_another_schema_is_renamed_in_place(std::string_view p,
                                                          std::uint16_t    port,
                                                          const ConnectFn& c) {
    auto world    = scratch(p, port, c);
    auto player   = scratch(p, port, c);
    auto gamedata = scratch(p, port, c);
    build(world, player, gamedata);
    const auto options = binding("player", player);

    gamedata.db().execute(std::format(
        "ALTER TABLE buyback_history DROP FOREIGN KEY {0}, ADD CONSTRAINT legacy_buyback "
        "FOREIGN KEY (character_id, account_id) REFERENCES `{1}`.characters (id, account_id) "
        "ON DELETE CASCADE, RENAME INDEX {0} TO legacy_buyback",
        buyback_key, player.name()));
    player.db().execute(
        "INSERT INTO characters (id, account_id, name) VALUES (1, 100, 'ann')");
    gamedata.db().execute(
        "INSERT INTO buyback_history (id, character_id, account_id) VALUES (1, 1, 100)");

    const auto drift = schemata::verify_schema(gamedata.db(), gamedata_model(),
                                               options.schema_bindings);
    CHECK_EQ(drift.operations.size(), std::size_t{1});
    CHECK(drift.report().find(std::format("rename foreign key 'legacy_buyback' on "
                                          "'buyback_history' to '{}'",
                                          buyback_key)) != std::string::npos);
    if (drift.has_destructive()) {
        ::sch_test::fail(__FILE__, __LINE__, drift.report());
    }

    schemata::DiffOptions again = options;
    again.ignore_fingerprint    = true;
    CHECK_NOTHROW(schemata::ensure_schema(gamedata.db(), gamedata_model(), again));

    const auto live   = schemata::read_schema(gamedata.db());
    const auto* table = live.find("buyback_history");
    CHECK(table != nullptr);
    if (table != nullptr) {
        const auto* key = table->find_foreign_key(buyback_key);
        CHECK(key != nullptr);
        CHECK(table->find_foreign_key("legacy_buyback") == nullptr);
        CHECK(table->find_index(buyback_key) != nullptr);
        CHECK(table->find_index("legacy_buyback") == nullptr);
        if (key != nullptr) {
            CHECK_EQ(key->referenced_schema, player.name());
        }
    }
    CHECK(schemata::verify_schema(gamedata.db(), gamedata_model(), options.schema_bindings)
              .empty());
    CHECK(schemata::ensure_schema(gamedata.db(), gamedata_model(), again).diff.empty());

    player.db().execute("DELETE FROM characters WHERE id = 1");
    CHECK_EQ(count(gamedata.db(), "buyback_history"), std::int64_t{0});
}

} // namespace sch_test::cross_schema

// SCH-0039: a key into another schema is never deferred, even where this run
// creates a table of the same name here.
namespace sch_test::cross_schema {

struct XdHolderBase {
    std::int64_t id{};
    std::int64_t item_id{};
};

struct XdHolder {
    std::int64_t id{};
    std::int64_t item_id{};
};

struct XdLocalItem {
    std::int64_t id{};
};

} // namespace sch_test::cross_schema

template <>
struct schemata::Entity<sch_test::cross_schema::XdHolderBase> {
    static void describe(EntityBuilder<sch_test::cross_schema::XdHolderBase>& e) {
        e.table("xd_holders");
        SCH_KEY(e, id);
        SCH_PROP(e, item_id);
    }
};

template <>
struct schemata::Entity<sch_test::cross_schema::XdHolder> {
    static void describe(EntityBuilder<sch_test::cross_schema::XdHolder>& e) {
        e.table("xd_holders");
        SCH_KEY(e, id);
        SCH_PROP(e, item_id);
        e.references({"item_id"}, "world", "items", {"id"});
    }
};

template <>
struct schemata::Entity<sch_test::cross_schema::XdLocalItem> {
    static void describe(EntityBuilder<sch_test::cross_schema::XdLocalItem>& e) {
        e.table("items");
        SCH_KEY(e, id);
    }
};

namespace sch_test::cross_schema {

inline void a_key_into_another_schema_is_not_deferred(std::string_view p, std::uint16_t port,
                                                      const ConnectFn& c) {
    auto world  = scratch(p, port, c);
    auto player = scratch(p, port, c);
    schemata::ensure_schema(world.db(), world_model());  // world.items, empty

    schemata::Model before;
    before.add<XdHolderBase>();
    schemata::ensure_schema(player.db(), before);
    player.db().execute("INSERT INTO xd_holders (id, item_id) VALUES (1, 7)");

    // This run creates a local `items`; the key is into world's.
    schemata::Model model;
    model.add<XdLocalItem>().add<XdHolder>();
    const auto said = refusal(
        [&] { return schemata::ensure_schema(player.db(), model, binding("world", world)); });
    CHECK(said.find("reference no row") != std::string::npos);
    CHECK(schemata::read_schema(player.db()).find("items") == nullptr);
}

} // namespace sch_test::cross_schema
