// Expression lowering: the SQL a predicate produces, and the parameters it
// binds alongside it.
//
// Entirely golden-file in spirit -- every case here is "this expression
// emits exactly this text" -- because the emitter is the one component
// where a dialect regression is both easy to introduce and invisible until
// a query runs against a real server.

#include "harness.h"
#include "sample_model.h"

#include <chrono>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

#include <schemata/core/error.h>
#include <schemata/core/identifier.h>
#include <schemata/model/entity.h>
#include <schemata/sql/expr.h>

using namespace schemata;
using sample::Post;
using sample::User;

namespace {

/// Narrow integer columns. On MSVC these member types are spelled `signed
/// char` and `unsigned char`, which is the whole point.
struct Narrow {
    std::int64_t id    = 0;
    std::int8_t  tiny  = 0;
    std::uint8_t utiny = 0;
};

/// Floating columns of each width, one of them nullable. Predicates and
/// assignments are built without a model, so nothing here is registered.
struct Measured {
    std::int64_t          id    = 0;
    double                d     = 0.0;
    float                 f32   = 0.0f;
    std::optional<double> maybe;
};


const Model& model() {
    static const Model instance = [] {
        Model m;
        m.add<User>().add<Post>().add<Narrow>();
        return m;
    }();
    return instance;
}

/// Resolve a member to a quoted, table-qualified column name.
///
/// Roughly what the query builder will install, so the quoting in these
/// expectations is the quoting a real query emits.
ColumnResolver resolver(Dialect dialect) {
    return [dialect](const MemberKey& key) -> std::string {
        const Table* table = model().find(key.entity);
        if (table == nullptr) {
            throw schema_error("test: unmapped entity in predicate");
        }
        const Column* column = table->find_member(key);
        if (column == nullptr) {
            throw schema_error("test: unmapped member in predicate");
        }
        return quote_identifier(table->name, dialect) + "." +
               quote_identifier(column->name, dialect);
    };
}

SqlFragment lower(const Predicate& predicate, Dialect dialect = Dialect::sqlite) {
    return emit_expr(*predicate.node(), dialect, resolver(dialect));
}

std::string sql_of(const Predicate& predicate, Dialect dialect = Dialect::sqlite) {
    return lower(predicate, dialect).text;
}

} // namespace

template <>
struct schemata::Entity<Narrow> {
    static void describe(schemata::EntityBuilder<Narrow>& e) {
        e.table("narrow");
        e.key("id", &Narrow::id);
        e.prop("tiny", &Narrow::tiny);
        e.prop("utiny", &Narrow::utiny);
    }
};


// ---------------------------------------------------------------------------
// Operators
// ---------------------------------------------------------------------------

TEST(expr, comparison_operators_each_emit_their_own_symbol) {
    CHECK_EQ(sql_of(col(&User::id) == 1), std::string("\"users\".\"id\" = ?"));
    CHECK_EQ(sql_of(col(&User::id) != 1), std::string("\"users\".\"id\" <> ?"));
    CHECK_EQ(sql_of(col(&User::id) < 1), std::string("\"users\".\"id\" < ?"));
    CHECK_EQ(sql_of(col(&User::id) <= 1), std::string("\"users\".\"id\" <= ?"));
    CHECK_EQ(sql_of(col(&User::id) > 1), std::string("\"users\".\"id\" > ?"));
    CHECK_EQ(sql_of(col(&User::id) >= 1), std::string("\"users\".\"id\" >= ?"));
}

TEST(expr, values_are_bound_never_interpolated) {
    // The whole sanitisation story rests on this: no comparand reaches the
    // text, whatever it contains.
    const auto lowered = lower(col(&User::email) == "'; DROP TABLE users; --");

    CHECK_EQ(lowered.text, std::string("\"users\".\"email\" = ?"));
    CHECK_EQ(lowered.params.size(), std::size_t{1});
    CHECK_EQ(lowered.params.front().as_text(), std::string("'; DROP TABLE users; --"));
}

TEST(expr, a_comparand_is_converted_to_the_columns_own_type) {
    // `id` is int64 and the literal is int, so what gets bound must be an
    // int64 rather than whatever the literal happened to be.
    const auto lowered = lower(col(&User::id) == 7);
    CHECK(lowered.params.front().kind() == ColumnType::int64);
    CHECK_EQ(lowered.params.front().as_int64(), std::int64_t{7});

    // A string literal binds as text, not as a pointer.
    const auto text = lower(col(&User::email) == "bob");
    CHECK(text.params.front().kind() == ColumnType::text);
}

TEST(expr, an_optional_column_compares_against_its_inner_type) {
    // display_name is std::optional<std::string>; comparing it against a
    // string is the natural spelling and must not need unwrapping.
    CHECK_EQ(sql_of(col(&User::display_name) == "bob"),
             std::string("\"users\".\"display_name\" = ?"));
}

TEST(expr, like_binds_its_pattern) {
    const auto lowered = lower(like(col(&User::email), "%@example.com"));
    CHECK_EQ(lowered.text, std::string("\"users\".\"email\" LIKE ?"));
    CHECK_EQ(lowered.params.front().as_text(), std::string("%@example.com"));
}

TEST(expr, null_tests_take_no_parameter) {
    const auto lowered = lower(is_null(col(&User::display_name)));
    CHECK_EQ(lowered.text, std::string("\"users\".\"display_name\" IS NULL"));
    CHECK(lowered.params.empty());

    CHECK_EQ(sql_of(is_not_null(col(&User::display_name))),
             std::string("\"users\".\"display_name\" IS NOT NULL"));
}

TEST(expr, two_columns_can_be_compared_directly) {
    CHECK_EQ(sql_of(col(&Post::id) == col(&Post::author_id)),
             std::string("\"posts\".\"id\" = \"posts\".\"author_id\""));
}

// ---------------------------------------------------------------------------
// IN
// ---------------------------------------------------------------------------

TEST(expr, in_emits_one_placeholder_per_value) {
    const auto lowered = lower(in(col(&User::id), {1, 2, 3}));
    CHECK_EQ(lowered.text, std::string("\"users\".\"id\" IN (?, ?, ?)"));
    CHECK_EQ(lowered.params.size(), std::size_t{3});
    CHECK_EQ(lowered.params[2].as_int64(), std::int64_t{3});
}

TEST(expr, not_in_emits_the_negated_form) {
    CHECK_EQ(sql_of(not_in(col(&User::id), {1, 2})),
             std::string("\"users\".\"id\" NOT IN (?, ?)"));
}

TEST(expr, in_accepts_a_vector) {
    const std::vector<std::string> emails{"a@example.com", "b@example.com"};
    CHECK_EQ(sql_of(in(col(&User::email), emails)),
             std::string("\"users\".\"email\" IN (?, ?)"));
}

TEST(expr, an_empty_in_list_emits_a_constant_rather_than_invalid_sql) {
    // `IN ()` does not parse on either engine. A caller filtering by a set
    // that turned out to be empty should get a query that returns nothing,
    // not a syntax error.
    const std::vector<std::int64_t> none;
    const auto                      lowered = lower(in(col(&User::id), none));

    CHECK_EQ(lowered.text, std::string("1 = 0"));
    CHECK(lowered.params.empty());

    CHECK_EQ(sql_of(not_in(col(&User::id), none)), std::string("1 = 1"));
}

// ---------------------------------------------------------------------------
// Composition and precedence
// ---------------------------------------------------------------------------

TEST(expr, and_needs_no_parentheses_around_comparisons) {
    CHECK_EQ(sql_of(col(&User::id) == 1 && col(&User::active) == true),
             std::string("\"users\".\"id\" = ? AND \"users\".\"active\" = ?"));
}

TEST(expr, or_inside_and_is_parenthesised) {
    // The case that silently changes a query's meaning if it is got wrong.
    const auto predicate =
        (col(&User::id) == 1 || col(&User::id) == 2) && col(&User::active) == true;

    CHECK_EQ(sql_of(predicate),
             std::string("(\"users\".\"id\" = ? OR \"users\".\"id\" = ?) "
                         "AND \"users\".\"active\" = ?"));
}

TEST(expr, and_inside_or_needs_no_parentheses) {
    // AND binds tighter than OR already, so adding parentheses to the SQL
    // would only make the output harder to read.
    //
    // The parentheses below are in the C++ and not in the tree: `&&` already
    // binds tighter there too, so they group exactly what the compiler would
    // have grouped anyway, and the emitted SQL asserted underneath is what
    // this test is actually about. They are written out because GCC's
    // -Wparentheses asks for them, and it is right to -- an && inside an ||
    // is worth spelling out even where the precedence is on your side.
    const auto predicate =
        (col(&User::id) == 1 && col(&User::active) == true) || col(&User::id) == 2;

    CHECK_EQ(sql_of(predicate),
             std::string("\"users\".\"id\" = ? AND \"users\".\"active\" = ? "
                         "OR \"users\".\"id\" = ?"));
}

TEST(expr, not_parenthesises_a_looser_operand) {
    CHECK_EQ(sql_of(!(col(&User::id) == 1 && col(&User::active) == true)),
             std::string("NOT (\"users\".\"id\" = ? AND \"users\".\"active\" = ?)"));

    // A comparison binds tighter than NOT, so it stands alone.
    CHECK_EQ(sql_of(!(col(&User::id) == 1)), std::string("NOT \"users\".\"id\" = ?"));
}

TEST(expr, parameters_come_out_in_emission_order) {
    // Binding is positional, so an ordering bug here puts every value in the
    // wrong column without necessarily failing.
    const auto lowered = lower((col(&User::id) == 10 || col(&User::id) == 20) &&
                               col(&User::email) == "bob");

    CHECK_EQ(lowered.params.size(), std::size_t{3});
    CHECK_EQ(lowered.params[0].as_int64(), std::int64_t{10});
    CHECK_EQ(lowered.params[1].as_int64(), std::int64_t{20});
    CHECK_EQ(lowered.params[2].as_text(), std::string("bob"));
}

TEST(expr, an_empty_predicate_is_the_identity_for_composition) {
    // Lets a caller build a filter up conditionally with no special case for
    // the first clause.
    const Predicate none;
    const auto      one = col(&User::id) == 1;

    CHECK_EQ(sql_of(none && one), std::string("\"users\".\"id\" = ?"));
    CHECK_EQ(sql_of(one && none), std::string("\"users\".\"id\" = ?"));
    CHECK_EQ(sql_of(none || one), std::string("\"users\".\"id\" = ?"));
    CHECK((!none).empty());
}

// ---------------------------------------------------------------------------
// Dialects
// ---------------------------------------------------------------------------

TEST(expr, identifiers_are_quoted_for_the_dialect) {
    const auto predicate = col(&User::email) == "bob";

    CHECK_EQ(sql_of(predicate, Dialect::sqlite), std::string("\"users\".\"email\" = ?"));
    CHECK_EQ(sql_of(predicate, Dialect::mysql), std::string("`users`.`email` = ?"));
    CHECK_EQ(sql_of(predicate, Dialect::mariadb), std::string("`users`.`email` = ?"));
}

TEST(expr, one_predicate_can_be_emitted_for_more_than_one_dialect) {
    // The tree holds member keys rather than names, so nothing about it is
    // dialect-specific until it is lowered.
    const auto predicate = col(&Post::view_count) >= 100 && is_not_null(col(&Post::body));

    CHECK_EQ(sql_of(predicate, Dialect::sqlite),
             std::string("\"posts\".\"view_count\" >= ? AND \"posts\".\"body\" IS NOT NULL"));
    CHECK_EQ(sql_of(predicate, Dialect::mysql),
             std::string("`posts`.`view_count` >= ? AND `posts`.`body` IS NOT NULL"));
}

// ---------------------------------------------------------------------------
// Type safety
// ---------------------------------------------------------------------------
//
// The negative cases cannot be asserted at runtime, so they are asserted
// against the concept directly. Each line below is a comparison that must
// not compile; `Comparand` is what stops it.

static_assert(Comparand<int, std::int64_t>, "an int literal may compare against BIGINT");
static_assert(Comparand<const char*, std::string>, "a string literal may compare against TEXT");
static_assert(Comparand<std::string_view, std::string>);
static_assert(Comparand<bool, bool>);
static_assert(Comparand<int, double>, "an int literal may compare against DOUBLE");

static_assert(!Comparand<int, bool>, "col(&User::active) == 5 must not compile");
static_assert(!Comparand<bool, std::int64_t>, "col(&User::id) == true must not compile");
static_assert(!Comparand<int, std::string>, "col(&User::email) == 5 must not compile");
static_assert(!Comparand<const char*, std::int64_t>, "col(&User::id) == \"x\" must not compile");
static_assert(!Comparand<std::string, std::int64_t>);

// `std::optional<std::string>` compares against `std::string`, not against
// the optional itself.
static_assert(std::same_as<query_operand_t<std::optional<std::string>>, std::string>);
static_assert(std::same_as<query_operand_t<std::int64_t>, std::int64_t>);

TEST(expr, the_type_rules_asserted_above_hold) {
    // The static_asserts are the test; this exists so the suite reports them
    // as a case that ran rather than leaving the file looking untested.
    CHECK(true);
}

// ---------------------------------------------------------------------------
// Regressions found by review
// ---------------------------------------------------------------------------

TEST(expr, a_value_too_large_for_the_column_is_refused) {
    // view_count is int32. A static_cast would make 3000000000 into
    // -1294967296, so a filter written to match nothing would match every
    // row -- and that reaches remove() as readily as to_vector().
    CHECK_THROWS_AS(col(&Post::view_count) > 3000000000LL, schemata::query_build_error);
    CHECK_THROWS_AS(col(&Post::view_count) == 9000000000LL, schemata::query_build_error);
    CHECK_THROWS_AS(in(col(&Post::view_count), {3000000000LL}), schemata::query_build_error);

    // A wide literal that does fit is fine: the types alone cannot tell the
    // two apart, which is why this is checked by value.
    CHECK_NOTHROW(col(&Post::view_count) == 5LL);
    CHECK_NOTHROW(col(&User::id) == 9000000000LL);
}

TEST(expr, a_floating_value_the_column_cannot_hold_is_refused) {
    // The guard fired only when both sides were integral, so a floating
    // comparand took the unguarded static_cast: 3e9 against an int32 column
    // became -2147483648, and that reached remove() and deleted every row.
    // Out of range here is undefined behaviour as well as wrong, and NaN
    // fits nothing at all.
    CHECK_THROWS_AS(col(&Post::view_count) > 3.0e9, schemata::query_build_error);
    CHECK_THROWS_AS(col(&Post::view_count) == 1.0e300, schemata::query_build_error);
    CHECK_THROWS_AS(col(&Post::view_count) > 3.0e9f, schemata::query_build_error);
    CHECK_THROWS_AS(in(col(&Post::view_count), {3.0e9}), schemata::query_build_error);

    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();
    CHECK_THROWS_AS(col(&Post::view_count) == nan, schemata::query_build_error);
    CHECK_THROWS_AS(col(&Post::view_count) < inf, schemata::query_build_error);
    CHECK_THROWS_AS(col(&User::id) > -inf, schemata::query_build_error);
    CHECK_THROWS_AS(col(&User::id) == nan, schemata::query_build_error);

    // The ends of the range are in range. These are the cases a bound built
    // from the column's own maximum gets wrong: as a double, int32's maximum
    // is exact but int64's rounds up, so the bound is maximum-plus-one --
    // a power of two, which survives the conversion intact.
    CHECK_NOTHROW(col(&Post::view_count) == 5.0);
    CHECK_NOTHROW(col(&Post::view_count) <= 2147483647.0);
    CHECK_NOTHROW(col(&Post::view_count) >= -2147483648.0);
    CHECK_NOTHROW(col(&User::id) < 9.0e18);

    // One past either end.
    CHECK_THROWS_AS(col(&Post::view_count) == 2147483648.0, schemata::query_build_error);
    CHECK_THROWS_AS(col(&Post::view_count) == -2147483649.0, schemata::query_build_error);
    CHECK_THROWS_AS(col(&User::id) < 9.3e18, schemata::query_build_error);

    // An unsigned column has no negatives to give, and -1 is the case that
    // used to arrive as 4294967295. Nothing in the sample model is unsigned,
    // so this one goes at the guard directly rather than through a column
    // that does not exist.
    CHECK_THROWS_AS(detail::require_representable<std::uint32_t>(-1.0),
                    schemata::query_build_error);
    CHECK_THROWS_AS(detail::require_representable<std::uint64_t>(-1.0),
                    schemata::query_build_error);

    // -0.5 is in range -- it truncates to zero, which an unsigned column
    // holds perfectly well -- and is refused anyway, for being fractional.
    // That is the point: following the conversion is what loses the meaning.
    CHECK_THROWS_AS(detail::require_representable<std::uint64_t>(-0.5),
                    schemata::query_build_error);
    CHECK_NOTHROW(detail::require_representable<std::uint32_t>(4294967295.0));
    CHECK_THROWS_AS(detail::require_representable<std::uint32_t>(4294967296.0),
                    schemata::query_build_error);

    // An integer comparand still takes the path it always did, and a
    // floating column narrows nothing so it takes neither.
    CHECK_THROWS_AS(col(&Post::view_count) == 3000000000LL, schemata::query_build_error);
    CHECK_NOTHROW(detail::require_representable<double>(1.0e300));
    CHECK_NOTHROW(detail::require_representable<double>(nan));
}

TEST(expr, nan_is_refused_as_a_comparand_and_infinity_is_not) {
    // NaN compares unequal to everything, itself included, and the engines do
    // not even agree about that: SQLite binds it as NULL, so `d == NaN` and
    // `d != NaN` both match nothing there, while the MySQL family answers the
    // second with every row. No predicate over NaN means one thing everywhere.
    //
    // Infinity is the opposite case. `d < inf` is an ordinary "every finite
    // value" filter that all three engines answer alike -- and it was refused
    // on SQLite alone, because the driver's storage refusal fired on every
    // bind, comparisons included.
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();

    CHECK_THROWS_AS(col(&Measured::d) == nan, schemata::query_build_error);
    CHECK_THROWS_AS(col(&Measured::d) != nan, schemata::query_build_error);
    CHECK_THROWS_AS(col(&Measured::f32) < nan, schemata::query_build_error);
    CHECK_THROWS_AS(col(&Measured::maybe) >= nan, schemata::query_build_error);
    const std::vector<double> with_nan{1.0, nan};
    CHECK_THROWS_AS(in(col(&Measured::d), with_nan), schemata::query_build_error);

    // find() takes the same rule through the runtime twin of the guard.
    CHECK_THROWS_AS(detail::require_key_matches(Value{nan}, ColumnType::real),
                    schemata::query_build_error);

    CHECK_NOTHROW(col(&Measured::d) < inf);
    CHECK_NOTHROW(col(&Measured::d) > -inf);
    CHECK_NOTHROW(col(&Measured::f32) <= inf);
    CHECK_NOTHROW(col(&Measured::maybe) != -inf);
    CHECK_NOTHROW(detail::require_key_matches(Value{inf}, ColumnType::real));

    // The message is about comparing. Nothing is being stored, and saying so
    // sent the reader to a column they were not writing to.
    try {
        (void)(col(&Measured::d) == nan);
        CHECK(false);
    } catch (const schemata::query_build_error& e) {
        const std::string_view said = e.what();
        CHECK(said.find("NaN") != std::string_view::npos);
        CHECK(said.find("compar") != std::string_view::npos);
        CHECK(said.find("store") == std::string_view::npos);
    }
}

TEST(expr, a_non_finite_value_is_refused_as_an_assignment) {
    // set() writes, so it takes the storage rule rather than the comparison
    // one. MySQL and MariaDB refuse all three non-finite values with 1264 and
    // SQLite would write NaN as NULL, so none of them stores the same way
    // everywhere -- and a value that stores on one engine and not another is
    // what this library exists to stop.
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();

    CHECK_THROWS_AS(set(&Measured::d, inf), schemata::query_build_error);
    CHECK_THROWS_AS(set(&Measured::d, -inf), schemata::query_build_error);
    CHECK_THROWS_AS(set(&Measured::d, nan), schemata::query_build_error);
    CHECK_THROWS_AS(set(&Measured::f32, std::numeric_limits<float>::infinity()),
                    schemata::query_build_error);
    CHECK_THROWS_AS(set(&Measured::maybe, nan), schemata::query_build_error);

    CHECK_NOTHROW(set(&Measured::d, 1.5));
    CHECK_NOTHROW(set(&Measured::d, std::numeric_limits<double>::max()));
    CHECK_NOTHROW(set(&Measured::d, std::numeric_limits<double>::lowest()));
    CHECK_NOTHROW(set(&Measured::maybe, -0.0));

    try {
        (void)set(&Measured::d, -inf);
        CHECK(false);
    } catch (const schemata::query_build_error& e) {
        const std::string_view said = e.what();
        CHECK(said.find("negative infinity") != std::string_view::npos);
        CHECK(said.find("store") != std::string_view::npos);
    }
}

TEST(expr, a_fractional_value_against_a_whole_number_column_is_refused) {
    // The quietest member of the family. Nothing is out of range and nothing
    // is undefined -- the cast simply truncates toward zero, so the predicate
    // ends up meaning something the caller did not write. `view_count <
    // 10.5` asks for `< 10`, which excludes the 10 the written form includes;
    // `> -3.5` asks for `> -3`, which excludes the -3 it includes.
    CHECK_THROWS_AS(col(&Post::view_count) < 10.5, schemata::query_build_error);
    CHECK_THROWS_AS(col(&Post::view_count) > -3.5, schemata::query_build_error);
    CHECK_THROWS_AS(col(&Post::view_count) == 3.5, schemata::query_build_error);
    CHECK_THROWS_AS(col(&Post::view_count) >= 0.1f, schemata::query_build_error);
    CHECK_THROWS_AS(in(col(&Post::view_count), {1.5}), schemata::query_build_error);
    CHECK_THROWS_AS(col(&User::id) <= 1.0e9 + 0.5, schemata::query_build_error);

    // A whole number that happens to arrive as a double is still a whole
    // number, and still ordinary. This is what keeps `count == 5.0` working
    // and stops the rule being about the type rather than the value.
    CHECK_NOTHROW(col(&Post::view_count) == 5.0);
    CHECK_NOTHROW(col(&Post::view_count) < -7.0);
    CHECK_NOTHROW(col(&Post::view_count) == 0.0);
    CHECK_NOTHROW(col(&Post::view_count) == -0.0);
    CHECK_NOTHROW(col(&Post::view_count) >= 2147483647.0);
    CHECK_NOTHROW(col(&User::id) == 5.0f);

    // And a floating column takes whatever it is given: nothing is narrowed,
    // so there is nothing to lose.
    CHECK_NOTHROW(detail::require_representable<double>(10.5));
    CHECK_NOTHROW(detail::require_representable<float>(-0.5));

    // The complaint names the actual problem rather than the range.
    try {
        (void)(col(&Post::view_count) < 10.5);
        CHECK(false);
    } catch (const schemata::query_build_error& e) {
        CHECK(std::string_view(e.what()).find("whole numbers") != std::string_view::npos);
    }
}

TEST(expr, a_narrow_integer_column_can_be_compared) {
    // is_character_v excluded signed char and unsigned char, which on MSVC
    // *are* int8_t and uint8_t -- so prop() mapped such a column happily and
    // then every predicate over it failed to compile, including one against a
    // literal of the column's own type. The exclusion is aimed at char, and
    // caught the fixed-width aliases as collateral.
    CHECK_NOTHROW(col(&Narrow::tiny) == std::int8_t{5});
    CHECK_NOTHROW(col(&Narrow::tiny) > std::int8_t{0});
    CHECK_NOTHROW(col(&Narrow::utiny) == std::uint8_t{200});
    CHECK_NOTHROW(in(col(&Narrow::tiny), {std::int8_t{1}, std::int8_t{2}}));

    // And an ordinary integer literal still works against it, with the range
    // guard still doing its job.
    CHECK_NOTHROW(col(&Narrow::tiny) == 5);
    CHECK_THROWS_AS(col(&Narrow::tiny) == 300, schemata::query_build_error);

    // A char column is still not a number: that is what the exclusion is for.
    CHECK_EQ(sql_of(col(&Narrow::tiny) == std::int8_t{5}),
             std::string("\"narrow\".\"tiny\" = ?"));
}

TEST(expr, a_timestamp_column_compares_against_any_clock_precision) {
    // system_clock::duration is 100ns on MSVC, 1ns on libstdc++ and
    // microseconds on libc++. Requiring an exact match would make identical
    // source compile on one platform and fail on the other two.
    const auto now = std::chrono::system_clock::now();
    CHECK_EQ(sql_of(col(&User::created_at) < now),
             std::string("\"users\".\"created_at\" < ?"));

    const auto lowered = lower(col(&User::created_at) >= now);
    CHECK(lowered.params.front().kind() == ColumnType::text);
}

// Character types are integral, but nobody means to compare a count against
// one: `view_count == 'x'` would otherwise bind 120.
static_assert(!Comparand<char, std::int32_t>);
static_assert(!Comparand<wchar_t, std::int64_t>);
static_assert(!Comparand<std::int32_t, char>);

// A clock reading compares against a timestamp column, whatever its
// precision; an unrelated duration does not.
static_assert(Comparand<std::chrono::sys_time<std::chrono::nanoseconds>, schemata::timestamp>);
static_assert(Comparand<schemata::timestamp, schemata::timestamp>);
static_assert(!Comparand<std::chrono::seconds, schemata::timestamp>);
static_assert(!Comparand<std::int64_t, schemata::timestamp>);

TEST(expr, a_value_a_real_column_cannot_hold_is_refused) {
    // The integral guards were added and the floating one was not, so a REAL
    // column took anything at all. The comparand is narrowed to the column's
    // own type before it is bound, so nothing fails -- the value simply
    // becomes a different value and the predicate goes on to mean something
    // the caller did not write.
    //
    // `f32 == 1e-300` became `f32 = 0` and matched every zero row. That
    // reaches remove() as readily as it reaches to_vector().
    CHECK_THROWS_AS(detail::require_representable<float>(1.0e-300), schemata::query_build_error);
    CHECK_THROWS_AS(detail::require_representable<float>(-1.0e-300), schemata::query_build_error);
    CHECK_THROWS_AS(detail::require_representable<float>(std::numeric_limits<double>::denorm_min()),
                    schemata::query_build_error);

    // And too large the other way, which becomes infinity and matches
    // everything rather than nothing.
    CHECK_THROWS_AS(detail::require_representable<float>(1.0e308), schemata::query_build_error);
    CHECK_THROWS_AS(detail::require_representable<float>(-1.0e308), schemata::query_build_error);
    CHECK_THROWS_AS(detail::require_representable<float>(std::numeric_limits<double>::max()),
                    schemata::query_build_error);

    // Zero itself is not "flushed to zero" -- it was already zero, and the
    // comparison means exactly what it says.
    CHECK_NOTHROW(detail::require_representable<float>(0.0));
    CHECK_NOTHROW(detail::require_representable<float>(-0.0));

    // Ordinary precision loss is inherent to a REAL column and is left alone.
    // Refusing it would make the column unqueryable.
    CHECK_NOTHROW(detail::require_representable<float>(0.1));
    CHECK_NOTHROW(detail::require_representable<float>(1.0 / 3.0));
    CHECK_NOTHROW(detail::require_representable<float>(16777217.0));

    // The extremes a float can actually hold still go through.
    CHECK_NOTHROW(detail::require_representable<float>(
        static_cast<double>(std::numeric_limits<float>::max())));
    CHECK_NOTHROW(detail::require_representable<float>(
        static_cast<double>(std::numeric_limits<float>::denorm_min())));

    // NaN narrows to NaN and means the same thing on both sides of the
    // conversion, so there is nothing to refuse. Infinity given deliberately
    // is likewise unchanged.
    CHECK_NOTHROW(detail::require_representable<float>(
        std::numeric_limits<double>::quiet_NaN()));
    CHECK_NOTHROW(detail::require_representable<float>(
        std::numeric_limits<double>::infinity()));

    // A double column narrows nothing, so it still takes everything.
    CHECK_NOTHROW(detail::require_representable<double>(1.0e-300));
    CHECK_NOTHROW(detail::require_representable<double>(1.0e308));

    // The message says which way it went wrong, so the reader knows whether
    // to widen the column or to stop passing a value it cannot hold.
    try {
        detail::require_representable<float>(1.0e-300);
        CHECK(false);
    } catch (const schemata::query_build_error& e) {
        CHECK(std::string_view(e.what()).find("zero") != std::string_view::npos);
    }
    try {
        detail::require_representable<float>(1.0e308);
        CHECK(false);
    } catch (const schemata::query_build_error& e) {
        CHECK(std::string_view(e.what()).find("infinity") != std::string_view::npos);
    }
}

// ---------------------------------------------------------------------------
// Aggregates
// ---------------------------------------------------------------------------

namespace {

/// Lower a bare node, for the two alternatives that are not predicates.
std::string sql_of_node(const ExprNode& node, Dialect dialect = Dialect::sqlite) {
    return emit_expr(node, dialect, resolver(dialect)).text;
}

} // namespace

TEST(expr, an_aggregate_wraps_its_column_in_its_function) {
    CHECK_EQ(sql_of_node(ExprNode{sum(&Post::view_count).term()}),
             std::string("SUM(\"posts\".\"view_count\")"));
    CHECK_EQ(sql_of_node(ExprNode{avg(&Post::view_count).term()}),
             std::string("AVG(\"posts\".\"view_count\")"));
    CHECK_EQ(sql_of_node(ExprNode{minimum(&Post::view_count).term()}),
             std::string("MIN(\"posts\".\"view_count\")"));
    CHECK_EQ(sql_of_node(ExprNode{maximum(&Post::view_count).term()}),
             std::string("MAX(\"posts\".\"view_count\")"));
}

TEST(expr, count_has_a_starred_form_and_a_distinct_one) {
    CHECK_EQ(sql_of_node(ExprNode{count().term()}), std::string("COUNT(*)"));
    CHECK_EQ(sql_of_node(ExprNode{count(&Post::author_id).term()}),
             std::string("COUNT(\"posts\".\"author_id\")"));
    CHECK_EQ(sql_of_node(ExprNode{count_distinct(&Post::author_id).term()}),
             std::string("COUNT(DISTINCT \"posts\".\"author_id\")"));
}

TEST(expr, an_aggregate_with_no_op_is_the_bare_column) {
    // The select list holds columns and aggregates in one list, so the bare
    // case has to lower through the same node.
    CHECK_EQ(sql_of_node(ExprNode{Aggregate{AggregateOp::none,
                                            member_key(&Post::view_count), false}}),
             std::string("\"posts\".\"view_count\""));
}

TEST(expr, an_aggregate_is_quoted_for_its_dialect) {
    CHECK_EQ(sql_of_node(ExprNode{sum(&Post::view_count).term()}, Dialect::mysql),
             std::string("SUM(`posts`.`view_count`)"));
}

TEST(expr, an_average_is_taken_over_doubles_on_the_mysql_family) {
    // The MySQL family averages whole numbers as DECIMAL, rounded to four
    // places by div_precision_increment, so 1, 1 and 2 averaged to 1.3333
    // there and to 1.3333333333333333 on SQLite. Multiplying by a double
    // literal makes the argument DOUBLE before it is averaged.
    CHECK_EQ(sql_of_node(ExprNode{avg(&Post::view_count).term()}, Dialect::mysql),
             std::string("AVG(`posts`.`view_count` * 1E0)"));
    CHECK_EQ(sql_of_node(ExprNode{avg(&Post::view_count).term()}, Dialect::mariadb),
             std::string("AVG(`posts`.`view_count` * 1E0)"));
    CHECK_EQ(sql_of_node(ExprNode{avg(&Post::view_count).term()}, Dialect::sqlite),
             std::string("AVG(\"posts\".\"view_count\")"));
}

TEST(expr, an_aggregate_compares_against_a_bound_value) {
    const auto fragment = lower(sum(&Post::view_count) > 100);
    CHECK_EQ(fragment.text, std::string("SUM(\"posts\".\"view_count\") > ?"));
    CHECK_EQ(fragment.params.size(), std::size_t{1});
    // SUM of an integer column totals as an integer, so the comparand is
    // bound as one rather than as a double.
    CHECK_EQ(fragment.params.front().as_int64(), std::int64_t{100});
}

TEST(expr, an_aggregate_binds_tightly_enough_not_to_be_parenthesised) {
    CHECK_EQ(sql_of((count() > 1) && (col(&Post::author_id) == 2)),
             std::string("COUNT(*) > ? AND \"posts\".\"author_id\" = ?"));
}

TEST(expr, a_sum_over_no_column_is_refused) {
    // COUNT is the only aggregate with a starred form, so anything else
    // reaching the emitter without a column is a corrupt tree, not SQL to
    // guess at.
    const ExprNode node{Aggregate{AggregateOp::sum, std::nullopt, false}};
    CHECK_THROWS_AS(sql_of_node(node), schemata::schema_error);
}

// ---------------------------------------------------------------------------
// EXISTS
// ---------------------------------------------------------------------------

namespace {

Exists posts_of_user(std::string inner_sql = {}, std::vector<Value> params = {},
                     bool negated = false) {
    Exists node;
    node.target_table     = "\"posts\"";
    node.inner_column     = "\"posts\".\"author_id\"";
    node.outer_column     = "\"users\".\"id\"";
    node.predicate_sql    = std::move(inner_sql);
    node.predicate_params = std::move(params);
    node.negated          = negated;
    return node;
}

} // namespace

TEST(expr, exists_emits_a_correlated_subquery) {
    CHECK_EQ(sql_of_node(ExprNode{posts_of_user()}),
             std::string("EXISTS (SELECT 1 FROM \"posts\" WHERE "
                         "\"posts\".\"author_id\" = \"users\".\"id\")"));
}

TEST(expr, a_negated_exists_says_so) {
    CHECK_EQ(sql_of_node(ExprNode{posts_of_user({}, {}, true)}),
             std::string("NOT EXISTS (SELECT 1 FROM \"posts\" WHERE "
                         "\"posts\".\"author_id\" = \"users\".\"id\")"));
}

TEST(expr, an_inner_predicate_is_always_bracketed) {
    // Unbracketed, `a = b AND x > ? OR y = ?` binds the OR loosest and the
    // subquery matches every related row -- which reads as a correct answer.
    const auto text = sql_of_node(
        ExprNode{posts_of_user("\"posts\".\"a\" > ? OR \"posts\".\"b\" = ?",
                               {Value{std::int64_t{1}}, Value{std::int64_t{2}}})});

    CHECK_EQ(text, std::string("EXISTS (SELECT 1 FROM \"posts\" WHERE "
                               "\"posts\".\"author_id\" = \"users\".\"id\" AND "
                               "(\"posts\".\"a\" > ? OR \"posts\".\"b\" = ?))"));
}

TEST(expr, an_inner_predicate_contributes_its_parameters_in_place) {
    // The subquery sits in the middle of the surrounding expression, so its
    // parameters have to land between the ones on either side.
    const Predicate whole = (col(&User::id) > 1) &&
                            Predicate(detail::make(ExprNode{posts_of_user(
                                "\"posts\".\"view_count\" > ?", {Value{std::int64_t{9}}})})) &&
                            (col(&User::email) == "z");

    const auto fragment = lower(whole);
    CHECK_EQ(fragment.params.size(), std::size_t{3});
    CHECK_EQ(fragment.params[0].as_int64(), std::int64_t{1});
    CHECK_EQ(fragment.params[1].as_int64(), std::int64_t{9});
    CHECK_EQ(fragment.params[2].as_text(), std::string("z"));
}

TEST(expr, exists_is_atomic_under_negation) {
    // The parenthesised subquery binds on its own, so NOT does not need to
    // wrap it again -- but it must not be left dangling either.
    const Predicate one = Predicate(detail::make(ExprNode{posts_of_user()}));
    CHECK_EQ(sql_of(!one), std::string("NOT EXISTS (SELECT 1 FROM \"posts\" WHERE "
                                       "\"posts\".\"author_id\" = \"users\".\"id\")"));
}
