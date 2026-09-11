// Row statements: what an insert, update or delete looks like for a given
// entity, and what the tracker's dirty check does with a snapshot.
//
// No database. These take an entity and a Table and produce a statement plus
// a parameter list, so the minimal-UPDATE logic -- the part most likely to
// send the wrong column or address the wrong row -- is checked directly.

#include "harness.h"
#include "sample_model.h"

#include <cstdint>
#include <string>

#include <schemata/core/error.h>
#include <schemata/model/entity.h>
#include <schemata/sql/dml.h>

using namespace schemata;
using sample::Post;
using sample::User;

namespace {

const Model& model() {
    static const Model instance = [] {
        Model m;
        m.add<User>().add<Post>();
        return m;
    }();
    return instance;
}

const Table& users() { return *model().find<User>(); }
const Table& posts() { return *model().find<Post>(); }

User a_user() {
    User u;
    u.id           = 7;
    u.email        = "bob@example.com";
    u.display_name = "Bob";
    u.active       = true;
    return u;
}

} // namespace

// ---------------------------------------------------------------------------
// INSERT
// ---------------------------------------------------------------------------

TEST(core, insert_omits_the_identity_column) {
    // The engine generates it. Sending the field's current value would hand
    // it a zero and claim that as the key.
    const User u  = a_user();
    const auto sql = insert_statement(users(), &u, Dialect::sqlite);

    CHECK_EQ(sql.text,
             std::string("INSERT INTO \"users\" "
                         "(\"email\", \"display_name\", \"active\", \"created_at\") "
                         "VALUES (?, ?, ?, ?)"));
    CHECK_EQ(sql.params.size(), std::size_t{4});
    CHECK_EQ(sql.params.front().as_text(), std::string("bob@example.com"));
}

TEST(core, insert_binds_a_null_for_an_absent_optional) {
    User u          = a_user();
    u.display_name  = std::nullopt;

    const auto sql = insert_statement(users(), &u, Dialect::sqlite);
    CHECK(sql.params[1].is_null());
}

TEST(core, insert_quotes_for_the_dialect) {
    const User u = a_user();
    CHECK(insert_statement(users(), &u, Dialect::mysql)
              .text.starts_with("INSERT INTO `users` (`email`"));
}

// ---------------------------------------------------------------------------
// UPDATE
// ---------------------------------------------------------------------------

TEST(core, update_names_only_the_columns_that_changed) {
    // The point of snapshotting. An UPDATE that rewrote every column would
    // clobber concurrent changes to fields this caller never touched.
    User       u      = a_user();
    const auto before = capture(users(), &u);

    u.email = "robert@example.com";

    const auto sql = update_statement(users(), &u, before, Dialect::sqlite);
    CHECK(sql.has_value());
    CHECK_EQ(sql->text,
             std::string("UPDATE \"users\" SET \"email\" = ? WHERE \"id\" = ?"));
    CHECK_EQ(sql->params.size(), std::size_t{2});
    CHECK_EQ(sql->params[0].as_text(), std::string("robert@example.com"));
    CHECK_EQ(sql->params[1].as_int64(), std::int64_t{7});
}

TEST(core, an_unchanged_entity_produces_no_statement) {
    // No round trip at all, and nothing to touch an ON UPDATE timestamp.
    User       u      = a_user();
    const auto before = capture(users(), &u);
    CHECK(!update_statement(users(), &u, before, Dialect::sqlite).has_value());
}

TEST(core, update_treats_null_as_different_from_empty) {
    // Value equality is by alternative and content, so clearing an optional
    // is a change even though both states are falsy in C++.
    User       u      = a_user();
    const auto before = capture(users(), &u);

    u.display_name = std::nullopt;

    const auto sql = update_statement(users(), &u, before, Dialect::sqlite);
    CHECK(sql.has_value());
    CHECK(sql->text.find("\"display_name\" = ?") != std::string::npos);
    CHECK(sql->params.front().is_null());
}

TEST(core, update_sets_several_columns_in_declaration_order) {
    User       u      = a_user();
    const auto before = capture(users(), &u);

    u.active       = false;
    u.display_name = "Robert";

    const auto sql = update_statement(users(), &u, before, Dialect::sqlite);
    CHECK(sql.has_value());
    CHECK_EQ(sql->text, std::string("UPDATE \"users\" SET \"display_name\" = ?, "
                                    "\"active\" = ? WHERE \"id\" = ?"));
}

TEST(core, update_addresses_the_row_by_its_snapshotted_key) {
    // The key in the WHERE has to be the row's key as the database has it.
    // Taking it from the entity would address whatever the caller last
    // assigned, which may be a row that does not exist.
    User       u      = a_user();
    const auto before = capture(users(), &u);

    u.email = "robert@example.com";

    const auto sql = update_statement(users(), &u, before, Dialect::sqlite);
    CHECK_EQ(sql->params.back().as_int64(), std::int64_t{7});
}

TEST(core, changing_a_key_on_a_tracked_entity_is_refused) {
    // Silently ignoring it would update the wrong row; silently honouring it
    // would move the row. Neither is what the caller meant.
    User       u      = a_user();
    const auto before = capture(users(), &u);

    u.id = 9;

    CHECK_THROWS_AS(update_statement(users(), &u, before, Dialect::sqlite),
                    schemata::query_build_error);
}

TEST(core, a_snapshot_from_a_different_model_is_refused) {
    const User u = a_user();
    const std::vector<Value> wrong_shape{Value{std::int64_t{1}}};
    CHECK_THROWS_AS(update_statement(users(), &u, wrong_shape, Dialect::sqlite),
                    schemata::query_build_error);
}

// ---------------------------------------------------------------------------
// DELETE
// ---------------------------------------------------------------------------

TEST(core, delete_addresses_one_row_by_key) {
    const User u = a_user();
    const auto sql = delete_statement(users(), &u, Dialect::sqlite);

    CHECK_EQ(sql.text, std::string("DELETE FROM \"users\" WHERE \"id\" = ?"));
    CHECK_EQ(sql.params.size(), std::size_t{1});
    CHECK_EQ(sql.params.front().as_int64(), std::int64_t{7});
}

// ---------------------------------------------------------------------------

TEST(core, delete_by_snapshot_addresses_the_row_that_is_actually_there) {
    // The counterpart to the update path. Taking the key from the entity
    // would address whatever the caller last assigned -- a different row
    // entirely -- and delete that instead.
    User       u      = a_user();
    const auto before = capture(users(), &u);

    u.id = 9;  // the caller reassigned the key after tracking

    const auto sql = delete_statement(users(), before, Dialect::sqlite);
    CHECK_EQ(sql.params.front().as_int64(), std::int64_t{7});

    // The entity-only overload is for something never tracked, and follows
    // the entity by design.
    CHECK_EQ(delete_statement(users(), &u, Dialect::sqlite).params.front().as_int64(),
             std::int64_t{9});
}

TEST(core, identity_column_finds_the_generated_key) {
    const Column* id = identity_column(users());
    CHECK(id != nullptr);
    CHECK_EQ(id->name, std::string("id"));

    // posts also has one; a table without would report none.
    CHECK(identity_column(posts()) != nullptr);
}

TEST(core, capture_reads_every_column_in_declaration_order) {
    const User u      = a_user();
    const auto values = capture(users(), &u);

    CHECK_EQ(values.size(), users().columns.size());
    CHECK_EQ(values[0].as_int64(), std::int64_t{7});
    CHECK_EQ(values[1].as_text(), std::string("bob@example.com"));
}
