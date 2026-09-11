// Query plan construction: the SQL a query builds, and what it refuses.
//
// No database. QueryPlan is not a template and produces a SqlFragment, so
// every clause, every dialect and every rejection is testable here -- which
// is where a dialect regression in a query should be caught, rather than in
// an engine suite that needs a live server.

#include "harness.h"
#include "sample_model.h"

#include <cstdint>
#include <limits>
#include <string>

#include <schemata/core/error.h>
#include <schemata/model/entity.h>
#include <schemata/query/plan.h>
#include <schemata/sql/expr.h>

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

QueryPlan plan_for_users(Dialect dialect = Dialect::sqlite) {
    return QueryPlan(model(), *model().find<User>(), dialect);
}

/// Every column of `users`, qualified and quoted, in declaration order.
const char* user_columns =
    "\"users\".\"id\", \"users\".\"email\", \"users\".\"display_name\", "
    "\"users\".\"active\", \"users\".\"created_at\"";

std::string select_from_users(const QueryPlan& plan) { return plan.select_sql().text; }

} // namespace

// ---------------------------------------------------------------------------
// SELECT shape
// ---------------------------------------------------------------------------

TEST(core, a_bare_query_selects_every_mapped_column) {
    // Columns are named rather than starred, so the materialiser can read
    // them positionally and a column added out of band cannot shift the
    // mapping.
    CHECK_EQ(select_from_users(plan_for_users()),
             std::string("SELECT ") + user_columns + " FROM \"users\"");
}

TEST(core, a_filter_becomes_a_where_clause) {
    auto plan = plan_for_users();
    plan.filter(col(&User::active) == true);

    const auto sql = plan.select_sql();
    CHECK_EQ(sql.text, std::string("SELECT ") + user_columns +
                           " FROM \"users\" WHERE \"users\".\"active\" = ?");
    CHECK_EQ(sql.params.size(), std::size_t{1});
}

TEST(core, repeated_filters_are_combined_with_and) {
    // Lets a caller build a filter up conditionally without tracking
    // whether anything has been added yet.
    auto plan = plan_for_users();
    plan.filter(col(&User::active) == true);
    plan.filter(col(&User::email) == "bob");

    const auto sql = plan.select_sql();
    CHECK(sql.text.find("WHERE \"users\".\"active\" = ? AND \"users\".\"email\" = ?") !=
          std::string::npos);
    CHECK_EQ(sql.params.size(), std::size_t{2});
}

TEST(core, ordering_names_a_direction_explicitly) {
    auto plan = plan_for_users();
    plan.order(desc(&User::created_at));
    plan.order(asc(&User::email));

    CHECK(select_from_users(plan).ends_with(
        "ORDER BY \"users\".\"created_at\" DESC, \"users\".\"email\" ASC"));
}

// ---------------------------------------------------------------------------
// Paging
// ---------------------------------------------------------------------------

TEST(core, take_binds_its_limit) {
    // Bound, not interpolated: the row count is input like any other.
    auto plan = plan_for_users();
    plan.limit(20);

    const auto sql = plan.select_sql();
    CHECK(sql.text.ends_with("LIMIT ?"));
    CHECK_EQ(sql.params.size(), std::size_t{1});
    CHECK_EQ(sql.params.front().as_int64(), std::int64_t{20});
}

TEST(core, take_and_skip_emit_limit_before_offset) {
    auto plan = plan_for_users();
    plan.limit(10);
    plan.offset(40);

    const auto sql = plan.select_sql();
    CHECK(sql.text.ends_with("LIMIT ? OFFSET ?"));
    CHECK_EQ(sql.params[0].as_int64(), std::int64_t{10});
    CHECK_EQ(sql.params[1].as_int64(), std::int64_t{40});
}

TEST(core, skipping_without_taking_still_names_a_limit) {
    // Neither engine accepts a bare OFFSET, so skipping alone has to name a
    // limit that will not be reached.
    auto plan = plan_for_users();
    plan.offset(5);

    const auto sql = plan.select_sql();
    CHECK(sql.text.ends_with("LIMIT ? OFFSET ?"));
    CHECK_EQ(sql.params[0].as_int64(), std::numeric_limits<std::int64_t>::max());
    CHECK_EQ(sql.params[1].as_int64(), std::int64_t{5});
}

TEST(core, a_negative_page_size_is_clamped_rather_than_emitted) {
    auto plan = plan_for_users();
    plan.limit(-3);
    CHECK_EQ(plan.select_sql().params.front().as_int64(), std::int64_t{0});
}

// ---------------------------------------------------------------------------
// COUNT and DELETE
// ---------------------------------------------------------------------------

TEST(core, count_keeps_the_filter_and_drops_the_paging) {
    // Order changes which rows come back, not how many match, and a LIMIT
    // would silently cap the answer.
    auto plan = plan_for_users();
    plan.filter(col(&User::active) == true);
    plan.order(desc(&User::created_at));
    plan.limit(5);

    const auto sql = plan.count_sql();
    CHECK_EQ(sql.text, std::string("SELECT COUNT(*) FROM \"users\" "
                                   "WHERE \"users\".\"active\" = ?"));
    CHECK_EQ(sql.params.size(), std::size_t{1});
}

TEST(core, delete_keeps_the_filter) {
    auto plan = plan_for_users();
    plan.filter(col(&User::id) == 7);

    CHECK_EQ(plan.delete_sql().text,
             std::string("DELETE FROM \"users\" WHERE \"users\".\"id\" = ?"));
}

// ---------------------------------------------------------------------------
// Dialects
// ---------------------------------------------------------------------------

TEST(core, a_query_is_quoted_for_its_dialect) {
    auto plan = plan_for_users(Dialect::mysql);
    plan.filter(col(&User::email) == "bob");

    const auto sql = plan.select_sql().text;
    CHECK(sql.starts_with("SELECT `users`.`id`, `users`.`email`"));
    CHECK(sql.ends_with("WHERE `users`.`email` = ?"));
}

// ---------------------------------------------------------------------------
// Refusals
// ---------------------------------------------------------------------------

TEST(core, filtering_on_another_entitys_column_is_refused) {
    // Nothing joins these tables, so the column would not resolve and the
    // server would reject the statement with a message about `posts`. Saying
    // so before anything is sent names the actual mistake.
    auto plan = plan_for_users();
    plan.filter(col(&Post::title) == "hello");

    CHECK_THROWS_AS(plan.select_sql(), schemata::query_build_error);
}

TEST(core, ordering_by_another_entitys_column_is_refused) {
    auto plan = plan_for_users();
    plan.order(asc(&Post::view_count));
    CHECK_THROWS_AS(plan.select_sql(), schemata::query_build_error);
}

TEST(core, filtering_on_an_unmapped_member_is_refused) {
    // `posts` is a navigation, not a column: describe() never maps it.
    auto plan = plan_for_users();
    plan.filter(col(&User::posts) == col(&User::posts));
    CHECK_THROWS_AS(plan.select_sql(), schemata::query_build_error);
}

// ---------------------------------------------------------------------------
// Regressions found by review
// ---------------------------------------------------------------------------

TEST(core, a_delete_with_paging_is_refused_rather_than_ignored) {
    // ".where(inactive).take(10).remove()" reads as though it deletes ten
    // rows. Dropping the bound silently would delete every inactive user,
    // and to_sql() -- the documented way to check -- would show a LIMIT the
    // DELETE never carried. Honouring it is not available either: MySQL
    // accepts DELETE ... LIMIT and a stock SQLite build does not.
    auto plan = plan_for_users();
    plan.filter(col(&User::active) == false);
    plan.limit(10);

    CHECK_THROWS_AS(plan.delete_sql(), schemata::query_build_error);

    auto skipped = plan_for_users();
    skipped.offset(5);
    CHECK_THROWS_AS(skipped.delete_sql(), schemata::query_build_error);
}

TEST(core, ordering_alone_does_not_block_a_delete) {
    // An ORDER BY without a limit changes nothing about which rows match, so
    // there is nothing to refuse.
    auto plan = plan_for_users();
    plan.order(asc(&User::id));
    CHECK_NOTHROW(plan.delete_sql());
}
