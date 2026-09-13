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

// ---------------------------------------------------------------------------
// Projection and aggregates
// ---------------------------------------------------------------------------

TEST(core, a_projection_replaces_the_column_list) {
    auto plan = plan_for_users();
    plan.project(Aggregate{AggregateOp::none, member_key(&User::email), false});
    plan.project(Aggregate{AggregateOp::none, member_key(&User::id), false});

    CHECK_EQ(select_from_users(plan),
             std::string("SELECT \"users\".\"email\", \"users\".\"id\" FROM \"users\""));
}

TEST(core, distinct_reaches_the_select) {
    auto plan = plan_for_users();
    plan.project(Aggregate{AggregateOp::none, member_key(&User::active), false});
    plan.distinct(true);

    CHECK_EQ(select_from_users(plan),
             std::string("SELECT DISTINCT \"users\".\"active\" FROM \"users\""));
}

TEST(core, every_aggregate_emits_its_own_function) {
    const struct {
        AggregateOp op;
        const char* text;
    } cases[] = {
        {AggregateOp::sum, "SUM"},
        {AggregateOp::avg, "AVG"},
        {AggregateOp::min, "MIN"},
        {AggregateOp::max, "MAX"},
    };

    for (const auto& one : cases) {
        auto plan = plan_for_users();
        plan.project(Aggregate{one.op, member_key(&User::id), false});
        CHECK_EQ(select_from_users(plan),
                 std::string("SELECT ") + one.text + "(\"users\".\"id\") FROM \"users\"");
    }
}

TEST(core, count_star_names_no_column_and_count_distinct_does) {
    {
        auto plan = plan_for_users();
        plan.project(count().term());
        CHECK_EQ(select_from_users(plan), std::string("SELECT COUNT(*) FROM \"users\""));
    }
    {
        auto plan = plan_for_users();
        plan.project(count_distinct(&User::email).term());
        CHECK_EQ(select_from_users(plan),
                 std::string("SELECT COUNT(DISTINCT \"users\".\"email\") FROM \"users\""));
    }
}

TEST(core, grouping_emits_group_by_and_having_in_order) {
    auto plan = plan_for_users();
    plan.project(Aggregate{AggregateOp::none, member_key(&User::active), false});
    plan.project(count().term());
    plan.group(member_key(&User::active));
    plan.having(count() > 1);
    plan.order(desc(count()));

    const auto fragment = plan.select_sql();
    CHECK_EQ(fragment.text,
             std::string("SELECT \"users\".\"active\", COUNT(*) FROM \"users\" "
                         "GROUP BY \"users\".\"active\" HAVING COUNT(*) > ? "
                         "ORDER BY COUNT(*) DESC"));
    // The HAVING comparand is bound like every other value.
    CHECK_EQ(fragment.params.size(), std::size_t{1});
}

TEST(core, where_comes_before_group_by_and_having_after_it) {
    // The three clauses are easy to emit in the wrong order, and the engines
    // report that as a syntax error a long way from the call that caused it.
    auto plan = plan_for_users();
    plan.filter(col(&User::active) == true);
    plan.project(Aggregate{AggregateOp::none, member_key(&User::active), false});
    plan.project(count().term());
    plan.group(member_key(&User::active));
    plan.having(count() >= 2);

    const auto text      = plan.select_sql().text;
    const auto where_at  = text.find(" WHERE ");
    const auto group_at  = text.find(" GROUP BY ");
    const auto having_at = text.find(" HAVING ");

    CHECK(where_at != std::string::npos);
    CHECK(where_at < group_at);
    CHECK(group_at < having_at);
}

TEST(core, an_ungrouped_column_beside_an_aggregate_is_refused) {
    // The MySQL family refuses this under ONLY_FULL_GROUP_BY and SQLite
    // answers it from an arbitrary row of the group, so the same code would
    // return different numbers on a developer machine and in production.
    auto plan = plan_for_users();
    plan.project(Aggregate{AggregateOp::none, member_key(&User::email), false});
    plan.project(count().term());
    plan.group(member_key(&User::active));

    CHECK_THROWS_AS(plan.select_sql(), schemata::query_build_error);
}

TEST(core, a_column_beside_an_aggregate_with_no_grouping_is_refused) {
    auto plan = plan_for_users();
    plan.project(Aggregate{AggregateOp::none, member_key(&User::email), false});
    plan.project(count().term());

    CHECK_THROWS_AS(plan.select_sql(), schemata::query_build_error);
}

TEST(core, ordering_by_an_ungrouped_column_is_refused_too) {
    // ORDER BY is the half that is easy to forget: the select list can be
    // perfectly grouped and the ordering still name a bare column.
    auto plan = plan_for_users();
    plan.project(Aggregate{AggregateOp::none, member_key(&User::active), false});
    plan.project(count().term());
    plan.group(member_key(&User::active));
    plan.order(asc(&User::email));

    CHECK_THROWS_AS(plan.select_sql(), schemata::query_build_error);
}

TEST(core, a_grouped_query_that_selects_nothing_is_refused) {
    // Without a select list this would emit every mapped column, and every
    // one of them would break the rule above.
    auto plan = plan_for_users();
    plan.group(member_key(&User::active));
    CHECK_THROWS_AS(plan.select_sql(), schemata::query_build_error);
}

TEST(core, a_grouped_column_may_be_selected_and_ordered_by) {
    auto plan = plan_for_users();
    plan.project(Aggregate{AggregateOp::none, member_key(&User::active), false});
    plan.project(count().term());
    plan.group(member_key(&User::active));
    plan.order(asc(&User::active));

    CHECK_NOTHROW((void)plan.select_sql());
}

TEST(core, counting_a_grouped_or_distinct_query_counts_result_rows) {
    // COUNT(*) over the table would answer a different question, and answer
    // it plausibly -- which is the dangerous kind of wrong.
    {
        auto plan = plan_for_users();
        plan.project(Aggregate{AggregateOp::none, member_key(&User::active), false});
        plan.project(count().term());
        plan.group(member_key(&User::active));

        CHECK_EQ(plan.count_sql().text,
                 std::string("SELECT COUNT(*) FROM (SELECT \"users\".\"active\", COUNT(*) "
                             "FROM \"users\" GROUP BY \"users\".\"active\") "
                             "AS \"schemata_rows\""));
    }
    {
        auto plan = plan_for_users();
        plan.project(Aggregate{AggregateOp::none, member_key(&User::active), false});
        plan.distinct(true);

        CHECK_EQ(plan.count_sql().text,
                 std::string("SELECT COUNT(*) FROM (SELECT DISTINCT \"users\".\"active\" "
                             "FROM \"users\") AS \"schemata_rows\""));
    }
}

TEST(core, counting_a_distinct_query_with_no_projection_names_every_column) {
    // The inner select has to name what the query would actually return.
    // Standing a constant in for an absent projection makes it
    // `SELECT DISTINCT 1`, which collapses every row to one -- so a DISTINCT
    // query over whole entities reported a count of 1 on all three engines.
    auto plan = plan_for_users();
    plan.distinct(true);

    CHECK_EQ(plan.count_sql().text,
             std::string("SELECT COUNT(*) FROM (SELECT DISTINCT ") + user_columns +
                 " FROM \"users\") AS \"schemata_rows\"");
}

TEST(core, an_ordinary_count_is_still_a_plain_count) {
    // The wrapping above must not become the general case: it is a derived
    // table the planner has to run, for a query that did not need one.
    auto plan = plan_for_users();
    plan.filter(col(&User::active) == true);
    CHECK_EQ(plan.count_sql().text,
             std::string("SELECT COUNT(*) FROM \"users\" WHERE \"users\".\"active\" = ?"));
}

TEST(core, a_projection_reports_the_types_to_read_it_back_as) {
    auto plan = plan_for_users();
    plan.project(Aggregate{AggregateOp::none, member_key(&User::email), false});
    plan.project(count().term());
    plan.project(Aggregate{AggregateOp::sum, member_key(&User::id), false});
    plan.project(Aggregate{AggregateOp::avg, member_key(&User::id), false});
    plan.project(Aggregate{AggregateOp::max, member_key(&User::created_at), false});

    const auto types = plan.projection_types();
    CHECK_EQ(types.size(), std::size_t{5});
    CHECK(types[0] == ColumnType::text);
    CHECK(types[1] == ColumnType::int64);
    // An integer total stays an integer, so it stays exact past 2^53.
    CHECK(types[2] == ColumnType::int64);
    // An average is always fractional.
    CHECK(types[3] == ColumnType::real);
    // MIN and MAX stay in the column's own domain.
    CHECK(types[4] == ColumnType::timestamp);
}

TEST(core, shaping_clauses_do_not_combine_with_remove) {
    auto plan = plan_for_users();
    plan.distinct(true);
    CHECK_THROWS_AS(plan.delete_sql(), schemata::query_build_error);
}

// ---------------------------------------------------------------------------
// Set-based UPDATE
// ---------------------------------------------------------------------------

TEST(core, update_names_columns_unqualified_and_binds_every_value) {
    auto plan = plan_for_users();
    plan.filter(col(&User::active) == true);

    const auto fragment =
        plan.update_sql({set(&User::active, false), set(&User::email, "x@example.com")});

    CHECK_EQ(fragment.text,
             std::string("UPDATE \"users\" SET \"active\" = ?, \"email\" = ? "
                         "WHERE \"users\".\"active\" = ?"));
    // Two assignments and one filter comparand, in that order.
    CHECK_EQ(fragment.params.size(), std::size_t{3});
}

TEST(core, an_update_with_nothing_to_set_is_refused) {
    auto plan = plan_for_users();
    CHECK_THROWS_AS(plan.update_sql({}), schemata::query_build_error);
}

TEST(core, an_update_that_assigns_a_key_column_is_refused) {
    // A set-based key rewrite cannot be followed by the change tracker, and
    // where foreign keys are not enforced it silently orphans children.
    auto plan = plan_for_users();
    CHECK_THROWS_AS(plan.update_sql({set(&User::id, std::int64_t{7})}),
                    schemata::query_build_error);
}

TEST(core, an_update_that_nulls_a_not_null_column_is_refused) {
    // Caught here rather than at the server, where it arrives as a
    // constraint violation naming the column but not the call.
    auto plan = plan_for_users();
    CHECK_THROWS_AS(plan.update_sql({set_null(&User::email)}), schemata::query_build_error);
    // The nullable one is fine.
    CHECK_NOTHROW((void)plan.update_sql({set_null(&User::display_name)}));
}

TEST(core, an_update_with_paging_is_refused_rather_than_ignored) {
    // The same reason remove() refuses it: SQLite cannot express
    // UPDATE ... LIMIT, so honouring it would mean the same code updating
    // ten rows on one engine and all of them on the other.
    auto plan = plan_for_users();
    plan.limit(10);
    CHECK_THROWS_AS(plan.update_sql({set(&User::active, false)}), schemata::query_build_error);
}

TEST(core, an_update_is_quoted_for_its_dialect) {
    auto plan = plan_for_users(Dialect::mysql);
    CHECK_EQ(plan.update_sql({set(&User::active, false)}).text,
             std::string("UPDATE `users` SET `active` = ?"));
}

// ---------------------------------------------------------------------------
// Relationship filters
// ---------------------------------------------------------------------------

TEST(core, a_collection_navigation_correlates_the_child_key_to_the_parent) {
    auto plan = plan_for_users();
    plan.filter(plan.related(member_key(&User::posts), col(&Post::view_count) > 10, false));

    CHECK_EQ(plan.select_sql().text,
             std::string("SELECT ") + user_columns +
                 " FROM \"users\" WHERE EXISTS (SELECT 1 FROM \"posts\" WHERE "
                 "\"posts\".\"author_id\" = \"users\".\"id\" AND "
                 "(\"posts\".\"view_count\" > ?))");
}

TEST(core, a_reference_navigation_correlates_the_other_way) {
    // Post::author holds the key on this side, so the subquery selects the
    // parent and the correlation runs from the child column.
    QueryPlan plan(model(), *model().find<Post>(), Dialect::sqlite);
    plan.filter(plan.related(member_key(&Post::author), col(&User::active) == true, false));

    const auto text = plan.select_sql().text;
    CHECK(text.find("EXISTS (SELECT 1 FROM \"users\" WHERE \"users\".\"id\" = "
                    "\"posts\".\"author_id\" AND (\"users\".\"active\" = ?))") !=
          std::string::npos);
}

TEST(core, a_relationship_filter_with_no_predicate_asks_only_that_one_exists) {
    auto plan = plan_for_users();
    plan.filter(plan.related(member_key(&User::posts), Predicate{}, false));

    const auto text = plan.select_sql().text;
    CHECK(text.find("EXISTS (SELECT 1 FROM \"posts\" WHERE \"posts\".\"author_id\" = "
                    "\"users\".\"id\")") != std::string::npos);
}

TEST(core, a_negated_relationship_filter_emits_not_exists) {
    auto plan = plan_for_users();
    plan.filter(plan.related(member_key(&User::posts), Predicate{}, true));
    CHECK(plan.select_sql().text.find("NOT EXISTS (SELECT 1 FROM \"posts\"") !=
          std::string::npos);
}

TEST(core, an_inner_predicate_is_parenthesised_so_an_or_cannot_widen_it) {
    // Without the brackets this reads as
    //     author_id = users.id AND view_count > ? OR title = ?
    // which AND binds tighter than -- so every post in the table with that
    // title would satisfy the subquery, for every user.
    auto plan = plan_for_users();
    plan.filter(plan.related(member_key(&User::posts),
                             (col(&Post::view_count) > 10) || (col(&Post::title) == "x"),
                             false));

    const auto text = plan.select_sql().text;
    CHECK(text.find("AND (\"posts\".\"view_count\" > ? OR \"posts\".\"title\" = ?)") !=
          std::string::npos);
}

TEST(core, an_inner_predicate_naming_the_outer_entity_is_refused) {
    // Inside the subquery the queried entity is not in scope, so this would
    // silently correlate to the outer row and match every child.
    auto plan = plan_for_users();
    CHECK_THROWS_AS(
        (void)plan.related(member_key(&User::posts), col(&User::active) == true, false),
        schemata::query_build_error);
}

TEST(core, filtering_on_a_member_that_is_not_a_navigation_is_refused) {
    auto plan = plan_for_users();
    CHECK_THROWS_AS((void)plan.related(member_key(&User::email), Predicate{}, false),
                    schemata::query_build_error);
}

TEST(core, a_relationship_filter_binds_its_parameters_in_clause_order) {
    // The subquery comparands have to land between the ones around them, or
    // every parameter after it is bound to the wrong placeholder.
    auto plan = plan_for_users();
    plan.filter(col(&User::id) > 1);
    plan.filter(plan.related(member_key(&User::posts), col(&Post::view_count) > 10, false));
    plan.filter(col(&User::email) == "z@example.com");

    const auto fragment = plan.select_sql();
    CHECK_EQ(fragment.params.size(), std::size_t{3});
    CHECK_EQ(fragment.params[0].as_int64(), std::int64_t{1});
    CHECK_EQ(fragment.params[1].as_int64(), std::int64_t{10});
    CHECK_EQ(fragment.params[2].as_text(), std::string("z@example.com"));
}
