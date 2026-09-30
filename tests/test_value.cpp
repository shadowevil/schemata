#include "harness.h"

#include <schemata/core/converter.h>
#include <schemata/core/error.h>
#include <schemata/core/value.h>

#include <optional>
#include <stdexcept>
#include <string>

using namespace schemata;

namespace {

timestamp make_timestamp(int y, unsigned mo, unsigned d, int h, int mi, int s,
                         std::int64_t micros = 0) {
    const std::chrono::year_month_day ymd{std::chrono::year{y},
                                          std::chrono::month{mo},
                                          std::chrono::day{d}};
    return timestamp{std::chrono::duration_cast<std::chrono::microseconds>(
                         std::chrono::sys_days{ymd}.time_since_epoch()) +
                     std::chrono::hours{h} + std::chrono::minutes{mi} +
                     std::chrono::seconds{s} + std::chrono::microseconds{micros}};
}

enum class Colour : std::int32_t { red = 0, green = 1, blue = 2 };

} // namespace

// ---------------------------------------------------------------------------
// Value
// ---------------------------------------------------------------------------

TEST(core, value_defaults_to_null) {
    CHECK(Value{}.is_null());
    CHECK(Value{nullptr}.is_null());
}

TEST(core, value_holds_each_alternative) {
    CHECK_EQ(Value{true}.as_bool(), true);
    CHECK_EQ(Value{std::int64_t{42}}.as_int64(), std::int64_t{42});
    CHECK_EQ(Value{2.5}.as_real(), 2.5);
    CHECK_EQ(Value{"text"}.as_text(), std::string("text"));
    CHECK(Value{Blob{std::byte{1}}}.as_blob().size() == 1);
}

TEST(core, null_is_distinct_from_empty_and_zero) {
    // The change tracker's dirty check rests on this: a null must never
    // compare equal to a zero, an empty string or an empty blob.
    CHECK(Value{} != Value{std::int64_t{0}});
    CHECK(Value{} != Value{std::string{}});
    CHECK(Value{} != Value{Blob{}});
    CHECK(Value{} != Value{false});
    CHECK(Value{} == Value{});
}

TEST(core, values_of_different_kinds_are_unequal) {
    CHECK(Value{std::int64_t{1}} != Value{1.0});
    CHECK(Value{std::int64_t{1}} != Value{true});
    CHECK(Value{std::string{"1"}} != Value{std::int64_t{1}});
}

// A move-out hands over the buffer itself, and leaves the value null.
TEST(core, a_value_moves_its_text_and_blob_out) {
    Value       text{std::string(1000, 'x')};
    const char* buffer = text.as_text().data();
    std::string taken  = std::move(text).take_text();
    CHECK_EQ(taken.size(), std::size_t{1000});
    CHECK(taken.data() == buffer);
    CHECK(text.is_null());

    Value       blob{Blob(64, std::byte{7})};
    const auto* bytes = blob.as_blob().data();
    Blob        moved = std::move(blob).take_blob();
    CHECK(moved.data() == bytes);
    CHECK(blob.is_null());

    Value       any{std::string(100, 'y')};
    const char* held    = any.as_text().data();
    auto        storage = std::move(any).take();
    CHECK(std::get<std::string>(storage).data() == held);
    CHECK(any.is_null());
    CHECK(std::holds_alternative<std::monostate>(std::move(any).take()));

    // The wrong alternative throws, as as_text() does, and leaves the value.
    Value number{std::int64_t{5}};
    CHECK_THROWS_AS((void)std::move(number).take_text(), std::bad_variant_access);
    CHECK(number == Value(std::int64_t{5}));
    CHECK_THROWS_AS((void)std::move(number).take_blob(), std::bad_variant_access);
}

TEST(core, wrong_accessor_throws) {
    CHECK_THROWS_AS(Value{std::int64_t{1}}.as_text(), std::bad_variant_access);
}

// ---------------------------------------------------------------------------
// Timestamp formatting and parsing
// ---------------------------------------------------------------------------

TEST(core, formats_timestamp_with_six_fractional_digits) {
    const auto t = make_timestamp(2026, 9, 11, 14, 30, 5, 123456);
    CHECK_EQ(format_timestamp(t), std::string("2026-09-11 14:30:05.123456"));
}

TEST(core, formats_timestamp_padding_every_field) {
    const auto t = make_timestamp(2026, 1, 2, 3, 4, 5, 60);
    CHECK_EQ(format_timestamp(t), std::string("2026-01-02 03:04:05.000060"));
}

TEST(core, timestamp_round_trips) {
    const auto t = make_timestamp(1999, 12, 31, 23, 59, 59, 999999);
    CHECK(parse_timestamp(format_timestamp(t)) == t);
}

TEST(core, timestamp_round_trips_before_the_epoch) {
    // floor rounds toward negative infinity, so the time-of-day remainder
    // must stay non-negative for pre-1970 instants.
    const auto t = make_timestamp(1900, 6, 15, 8, 9, 10, 500000);
    CHECK_EQ(format_timestamp(t), std::string("1900-06-15 08:09:10.500000"));
    CHECK(parse_timestamp(format_timestamp(t)) == t);
}

TEST(core, parses_timestamp_without_a_fractional_part) {
    // A column declared without a scale hands back no fraction at all.
    CHECK(parse_timestamp("2026-09-11 14:30:05") == make_timestamp(2026, 9, 11, 14, 30, 5));
}

TEST(core, parses_timestamp_with_a_short_fractional_part) {
    // Engines trim trailing zeroes, so a three-digit fraction is millis.
    CHECK(parse_timestamp("2026-09-11 14:30:05.5") ==
          make_timestamp(2026, 9, 11, 14, 30, 5, 500000));
    CHECK(parse_timestamp("2026-09-11 14:30:05.123") ==
          make_timestamp(2026, 9, 11, 14, 30, 5, 123000));
}

TEST(core, parses_timestamp_discarding_sub_microseconds) {
    // Storage cannot hold finer than microseconds, so the excess is dropped
    // rather than rounded.
    CHECK(parse_timestamp("2026-09-11 14:30:05.123456789") ==
          make_timestamp(2026, 9, 11, 14, 30, 5, 123456));
}

TEST(core, parses_timestamp_with_either_separator) {
    CHECK(parse_timestamp("2026-09-11T14:30:05") == parse_timestamp("2026-09-11 14:30:05"));
}

TEST(core, parses_a_bare_date_as_midnight) {
    CHECK(parse_timestamp("2026-09-11") == make_timestamp(2026, 9, 11, 0, 0, 0));
}

TEST(core, rejects_malformed_timestamps) {
    CHECK_THROWS_AS(parse_timestamp(""), conversion_error);
    CHECK_THROWS_AS(parse_timestamp("not a date"), conversion_error);
    CHECK_THROWS_AS(parse_timestamp("2026-13-01 00:00:00"), conversion_error);
    CHECK_THROWS_AS(parse_timestamp("2026-02-30 00:00:00"), conversion_error);
    CHECK_THROWS_AS(parse_timestamp("2026-09-11 25:00:00"), conversion_error);
    CHECK_THROWS_AS(parse_timestamp("2026-09-11 14:30:05 trailing"), conversion_error);
}

TEST(core, a_stored_value_that_is_not_a_date_raises_a_schemata_error) {
    // These are what the materialiser meets in a row somebody else wrote, so
    // the failure has to be one a caller catching schemata::error sees.
    // std::invalid_argument went past every such handler, and one bad row
    // took the whole query down with an exception from outside the hierarchy.
    CHECK_THROWS_AS(parse_date("0000-00-00"), conversion_error);
    CHECK_THROWS_AS(parse_date("2024-02-30"), conversion_error);
    CHECK_THROWS_AS(parse_date("10000-01-01"), conversion_error);
    CHECK_THROWS_AS(parse_timestamp("10000-01-01 00:00:00.000000"), conversion_error);
    CHECK_THROWS_AS(parse_timestamp("0000-00-00 00:00:00"), conversion_error);
}

TEST(core, formats_and_parses_date) {
    const date d{std::chrono::year{2026}, std::chrono::month{9}, std::chrono::day{11}};
    CHECK_EQ(format_date(d), std::string("2026-09-11"));
    CHECK(parse_date("2026-09-11") == d);
}

TEST(core, parsing_a_date_ignores_a_time_part) {
    const date d{std::chrono::year{2026}, std::chrono::month{9}, std::chrono::day{11}};
    CHECK(parse_date("2026-09-11 14:30:05") == d);
}

// ---------------------------------------------------------------------------
// Converters
// ---------------------------------------------------------------------------

TEST(core, converter_round_trips_scalars) {
    auto round_trip = []<typename T>(T in) {
        const Value v = ValueConverter<T>::to_value(in);
        T           out{};
        ValueConverter<T>::from_value(v, out);
        return out;
    };

    CHECK_EQ(round_trip(true), true);
    CHECK_EQ(round_trip(std::int32_t{-7}), std::int32_t{-7});
    CHECK_EQ(round_trip(std::int64_t{1LL << 40}), std::int64_t{1LL << 40});
    CHECK_EQ(round_trip(2.75), 2.75);
    CHECK_EQ(round_trip(std::string("hi")), std::string("hi"));
}

TEST(core, converter_reports_column_types) {
    CHECK(ValueConverter<bool>::column_type() == ColumnType::boolean);
    CHECK(ValueConverter<std::int32_t>::column_type() == ColumnType::int32);
    CHECK(ValueConverter<std::int64_t>::column_type() == ColumnType::int64);
    CHECK(ValueConverter<double>::column_type() == ColumnType::real);
    CHECK(ValueConverter<std::string>::column_type() == ColumnType::text);
    CHECK(ValueConverter<Blob>::column_type() == ColumnType::blob);
    CHECK(ValueConverter<timestamp>::column_type() == ColumnType::timestamp);
    CHECK(ValueConverter<date>::column_type() == ColumnType::date);
}

TEST(core, optional_is_what_makes_a_column_nullable) {
    // Nullability comes from the C++ type rather than from a separate
    // declaration, so the two can never disagree.
    CHECK(!ValueConverter<std::string>::nullable());
    CHECK(ValueConverter<std::optional<std::string>>::nullable());

    // The column type is the inner type's either way.
    CHECK(ValueConverter<std::optional<std::string>>::column_type() == ColumnType::text);
}

TEST(core, optional_round_trips_both_states) {
    using Opt = std::optional<std::string>;

    CHECK(ValueConverter<Opt>::to_value(std::nullopt).is_null());

    Opt out;
    ValueConverter<Opt>::from_value(Value{}, out);
    CHECK(!out.has_value());

    ValueConverter<Opt>::from_value(Value{"set"}, out);
    CHECK(out.has_value());
    CHECK_EQ(*out, std::string("set"));
}

TEST(core, optional_distinguishes_null_from_empty_string) {
    using Opt = std::optional<std::string>;

    Opt empty;
    ValueConverter<Opt>::from_value(Value{""}, empty);
    CHECK(empty.has_value());
    CHECK_EQ(*empty, std::string(""));
}

TEST(core, enums_store_as_their_underlying_integer) {
    CHECK(ValueConverter<Colour>::column_type() == ColumnType::int32);

    const Value v = ValueConverter<Colour>::to_value(Colour::blue);
    CHECK_EQ(v.as_int64(), std::int64_t{2});

    Colour out{};
    ValueConverter<Colour>::from_value(v, out);
    CHECK(out == Colour::blue);
}

TEST(core, bool_accepts_an_integer_from_the_driver) {
    // SQLite and MySQL both store booleans as integers, so a driver that
    // fetched the column as one hands back an int64 rather than a bool.
    bool out = false;
    ValueConverter<bool>::from_value(Value{std::int64_t{1}}, out);
    CHECK_EQ(out, true);

    ValueConverter<bool>::from_value(Value{std::int64_t{0}}, out);
    CHECK_EQ(out, false);
}

TEST(core, timestamp_converter_goes_through_text) {
    const auto  t = make_timestamp(2026, 9, 11, 14, 30, 5, 123456);
    const Value v = ValueConverter<timestamp>::to_value(t);
    CHECK(v.kind() == ColumnType::text);
    CHECK_EQ(v.as_text(), std::string("2026-09-11 14:30:05.123456"));

    timestamp out{};
    ValueConverter<timestamp>::from_value(v, out);
    CHECK(out == t);
}
