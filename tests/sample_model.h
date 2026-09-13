#pragma once

// A small mapped schema, shared by the model, emitter and differ suites so
// they all describe the same thing.

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <schemata/model/entity.h>

namespace sample {

struct User {
    std::int64_t               id = 0;
    std::string                email;
    std::optional<std::string> display_name;
    bool                       active = true;
    schemata::timestamp        created_at;

    /// A navigation, not a column. `describe()` simply does not map it, so
    /// nothing has to exclude it.
    std::vector<struct Post> posts;
};

struct Post {
    std::int64_t               id = 0;
    std::int64_t               author_id = 0;
    std::string                title;
    std::optional<std::string> body;
    std::int32_t               view_count = 0;

    /// The other side of the same relationship. Optional rather than a plain
    /// User so that "nobody loaded it" and "a user full of defaults" are not
    /// the same object.
    std::optional<User> author;
};

/// A second pair, deliberately declared the way the first one is not.
///
/// `Item::category_id` carries no `.indexed()` and its foreign key asks for
/// RESTRICT explicitly. Both are ordinary things to write, and both used to
/// produce permanent phantom drift on the MySQL family: InnoDB creates its
/// own index to back an unindexed foreign key, and the two servers disagree
/// about whether an unspecified rule is called RESTRICT or NO ACTION.
struct Category {
    std::int64_t id = 0;
    std::string  name;
};

struct Item {
    std::int64_t id          = 0;
    std::int64_t category_id = 0;
    std::string  label;
};

/// A self-referencing entity: the shortest possible dependency cycle, and
/// the commonest one in practice (org charts, category trees, threads).
struct Employee {
    std::int64_t                id = 0;
    std::string                 name;
    std::optional<std::int64_t> manager_id;

    /// A collection navigation onto the same entity, over a nullable key.
    /// Legal where a reference one would not be: a vector of an incomplete
    /// type is fine, an optional of one is not -- and an Employee holding an
    /// Employee by value has no size.
    std::vector<Employee> reports;
};


/// A table named the way an EF Core user would name it.
///
/// The default table name there is the class name, so `OrderLine` is the
/// obvious spelling -- and on a server with `lower_case_table_names` set, it
/// is stored as `orderline` and the differ used to look for it under the name
/// it asked for and never find it.
struct OrderLine {
    std::int64_t id = 0;
    std::string  sku;
};

/// A blob long enough to be promoted out of VARBINARY(n).
///
/// 65535 is the number a caller reaches for -- it is `max_text_length`, the
/// library's own constant -- and it is three bytes past what a VARBINARY can
/// declare.
struct Blobby {
    std::int64_t         id{};
    schemata::Blob data;
};

} // namespace sample

template <>
struct schemata::Entity<sample::Blobby> {
    static void describe(EntityBuilder<sample::Blobby>& e) {
        e.table("blobby");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, data).max_length(schemata::max_text_length);
    }
};

template <>
struct schemata::Entity<sample::User> {
    static void describe(schemata::EntityBuilder<sample::User>& e) {
        e.table("users");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, email).max_length(255).unique();
        SCH_PROP(e, display_name).max_length(120);
        SCH_PROP(e, active).default_sql("1");
        SCH_PROP(e, created_at);

        // A navigation, not a column: nothing about it reaches the schema.
        e.has_many("posts", &sample::User::posts, &sample::Post::author_id);
    }
};

template <>
struct schemata::Entity<sample::Post> {
    static void describe(schemata::EntityBuilder<sample::Post>& e) {
        e.table("posts");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, author_id).indexed();
        SCH_PROP(e, title).max_length(200);
        SCH_PROP(e, body);
        SCH_PROP(e, view_count);

        // Declared on the dependent side. User need not be registered yet.
        e.belongs_to<sample::User>(&sample::Post::author_id)
            .on_delete(schemata::ReferentialAction::cascade);

        e.has_one("author", &sample::Post::author, &sample::Post::author_id);
    }
};

template <>
struct schemata::Entity<sample::Employee> {
    static void describe(schemata::EntityBuilder<sample::Employee>& e) {
        e.table("employees");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, name).max_length(120);
        SCH_PROP(e, manager_id).indexed();

        // Points at its own table, so creation order can never satisfy it.
        e.belongs_to<sample::Employee>(&sample::Employee::manager_id)
            .on_delete(schemata::ReferentialAction::set_null);

        e.has_many("reports", &sample::Employee::reports, &sample::Employee::manager_id);
    }
};

template <>
struct schemata::Entity<sample::Category> {
    static void describe(schemata::EntityBuilder<sample::Category>& e) {
        e.table("categories");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, name).max_length(80);
    }
};

template <>
struct schemata::Entity<sample::Item> {
    static void describe(schemata::EntityBuilder<sample::Item>& e) {
        e.table("items");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, category_id);  // deliberately not .indexed()
        SCH_PROP(e, label).max_length(120);

        e.belongs_to<sample::Category>(&sample::Item::category_id)
            .on_delete(schemata::ReferentialAction::restrict_);
    }
};

template <>
struct schemata::Entity<sample::OrderLine> {
    static void describe(schemata::EntityBuilder<sample::OrderLine>& e) {
        e.table("OrderLine");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, sku).max_length(40);
    }
};
