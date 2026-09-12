#pragma once

// Every type in the vocabulary, written to a live engine and read back.
//
// Two things are checked for each, and the second is the one that matters.
// The first is that a value survives the round trip. The second is that
// `verify_schema` comes back empty afterwards -- because a type the writer
// emits and the reader normalises differently is phantom drift, and a differ
// that proposes changes to a database it just built is worse than none.
//
// The engines are not asked to agree about everything. SQLite has five
// storage classes and no unsigned integer, so what it can promise is
// narrower; where that is so, the test says which engine it is talking to
// rather than lowering the bar for all of them.

#include "harness.h"

#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include <schemata/core/error.h>
#include <schemata/driver/driver.h>
#include <schemata/model/entity.h>
#include <schemata/query/query.h>
#include <schemata/context/context.h>
#include <schemata/schema/manage.h>
#include <schemata/schema/snapshot.h>

namespace sch_test::types_roundtrip {

using schemata::Model;

using OpenFn = std::function<std::unique_ptr<schemata::driver::Connection>()>;

/// One column of every integer width, signed and not, plus both floats.
struct Widths {
    std::int32_t id = 0;

    std::int8_t  i8  = 0;
    std::int16_t i16 = 0;
    std::int32_t i32 = 0;
    std::int64_t i64 = 0;

    std::uint8_t  u8  = 0;
    std::uint16_t u16 = 0;
    std::uint32_t u32 = 0;
    std::uint64_t u64 = 0;

    float  f32 = 0.0f;
    double f64 = 0.0;
};

} // namespace sch_test::types_roundtrip

template <>
struct schemata::Entity<sch_test::types_roundtrip::Widths> {
    static void describe(schemata::EntityBuilder<sch_test::types_roundtrip::Widths>& e) {
        using W = sch_test::types_roundtrip::Widths;
        e.table("widths");
        e.key("id", &W::id);
        e.prop("i8", &W::i8);
        e.prop("i16", &W::i16);
        e.prop("i32", &W::i32);
        e.prop("i64", &W::i64);
        e.prop("u8", &W::u8);
        e.prop("u16", &W::u16);
        e.prop("u32", &W::u32);
        e.prop("u64", &W::u64);
        e.prop("f32", &W::f32);
        e.prop("f64", &W::f64);
    }
};

namespace sch_test::types_roundtrip {

inline Model widths_model() {
    Model m;
    m.add<Widths>();
    return m;
}

inline void exec(schemata::driver::Connection& db, std::string_view sql) {
    db.execute(sql);
}

inline std::int64_t scalar(schemata::driver::Connection& db, std::string_view sql) {
    auto stmt = db.prepare(sql);
    return stmt->step() ? stmt->get_int64(0) : -1;
}

// ---------------------------------------------------------------------------

inline void every_integer_width_survives_the_round_trip(const OpenFn& open) {
    auto db = open();
    schemata::ensure_schema(*db, widths_model());

    Widths row;
    row.id  = 1;
    row.i8  = std::numeric_limits<std::int8_t>::min();
    row.i16 = std::numeric_limits<std::int16_t>::min();
    row.i32 = std::numeric_limits<std::int32_t>::min();
    row.i64 = std::numeric_limits<std::int64_t>::min();
    row.u8  = std::numeric_limits<std::uint8_t>::max();
    row.u16 = std::numeric_limits<std::uint16_t>::max();
    row.u32 = std::numeric_limits<std::uint32_t>::max();
    row.u64 = std::numeric_limits<std::int64_t>::max();  // the top is its own test
    row.f32 = 0.5f;                                      // exact in binary, so no rounding
    row.f64 = 0.25;

    const auto model = widths_model();
    schemata::Context context(*db, model);
    context.add(row);
    context.save_changes();

    const auto back = schemata::from<Widths>(*db, model).to_vector();
    CHECK_EQ(back.size(), std::size_t{1});
    if (back.empty()) {
        return;
    }
    const Widths& got = back.front();

    // The extremes are the point: a type read back one width too narrow
    // reports the right value for a small number and the wrong one here.
    CHECK_EQ(got.i8, row.i8);
    CHECK_EQ(got.i16, row.i16);
    CHECK_EQ(got.i32, row.i32);
    CHECK_EQ(got.i64, row.i64);
    CHECK_EQ(got.u8, row.u8);
    CHECK_EQ(got.u16, row.u16);
    CHECK_EQ(got.u32, row.u32);
    CHECK_EQ(got.u64, row.u64);
    CHECK_EQ(got.f32, row.f32);
    CHECK_EQ(got.f64, row.f64);
}

inline void the_widths_schema_does_not_drift(const OpenFn& open) {
    // The phantom-drift check for the whole integer vocabulary at once. Each
    // of these is spelled one way going out and read back through
    // information_schema or an affinity rule, and any mismatch shows here.
    auto db = open();
    schemata::ensure_schema(*db, widths_model());

    CHECK(schemata::verify_schema(*db, widths_model()).empty());

    // And again, because the first ensure records a fingerprint that the
    // second would otherwise hide behind.
    const auto second = schemata::ensure_schema(*db, widths_model());
    CHECK(second.diff.operations.empty() || second.skipped_by_fingerprint);
}

inline void an_unsigned_column_refuses_a_negative(const OpenFn& open) {
    // Carried by the type on the MySQL family and by a CHECK on SQLite, but
    // the answer has to be the same: the row does not go in.
    auto db = open();
    schemata::ensure_schema(*db, widths_model());

    CHECK_THROWS_AS(
        exec(*db, "INSERT INTO widths (id, i8, i16, i32, i64, u8, u16, u32, u64, f32, f64) "
                  "VALUES (1, 0, 0, 0, 0, 0, 0, 0, -1, 0, 0)"),
        schemata::database_error);

    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM widths"), std::int64_t{0});
}

inline void the_top_of_uint64_is_stored_or_refused_but_never_wrapped(const OpenFn& open) {
    // A value above 2^63 has a representation on the MySQL family and none on
    // SQLite, whose INTEGER is signed 64-bit. What must not happen anywhere
    // is the third outcome: storing the bit pattern and handing it back as a
    // negative number.
    auto db = open();
    schemata::ensure_schema(*db, widths_model());

    constexpr std::uint64_t huge = std::numeric_limits<std::uint64_t>::max() - 1;

    Widths row;
    row.id  = 1;
    row.u64 = huge;

    const auto model = widths_model();
    schemata::Context context(*db, model);
    context.add(row);

    if (db->dialect() == schemata::Dialect::sqlite) {
        CHECK_THROWS_AS(context.save_changes(), schemata::query_build_error);
        return;
    }

    context.save_changes();

    const auto back = schemata::from<Widths>(*db, model).to_vector();
    CHECK_EQ(back.size(), std::size_t{1});
    if (!back.empty()) {
        CHECK_EQ(back.front().u64, huge);
    }
}

inline void a_float_column_is_not_a_double(const OpenFn& open) {
    // FLOAT and DOUBLE are different columns and the differ has to say so,
    // or a model asking for one against a database holding the other reports
    // no change forever.
    auto db = open();
    schemata::ensure_schema(*db, widths_model());

    const auto snapshot = schemata::read_schema(*db);
    const auto* table   = snapshot.find("widths");
    CHECK(table != nullptr);
    if (table == nullptr) {
        return;
    }

    const auto* f32 = table->find_column("f32");
    const auto* f64 = table->find_column("f64");
    CHECK(f32 != nullptr && f64 != nullptr);
    if (f32 == nullptr || f64 == nullptr) {
        return;
    }

    if (db->dialect() == schemata::Dialect::sqlite) {
        // One floating type, so both read back the same and the differ folds
        // them together rather than proposing a rebuild that changes nothing.
        CHECK_EQ(f32->type, f64->type);
        return;
    }

    CHECK_EQ(f32->type, schemata::ColumnType::real32);
    CHECK_EQ(f64->type, schemata::ColumnType::real);
}

} // namespace sch_test::types_roundtrip
