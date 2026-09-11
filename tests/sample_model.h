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
};

} // namespace sample

template <>
struct schemata::Entity<sample::User> {
    static void describe(schemata::EntityBuilder<sample::User>& e) {
        e.table("users");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, email).max_length(255).unique();
        SCH_PROP(e, display_name).max_length(120);
        SCH_PROP(e, active).default_sql("1");
        SCH_PROP(e, created_at);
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
    }
};
