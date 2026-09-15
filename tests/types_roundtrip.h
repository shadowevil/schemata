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

#include <chrono>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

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

/// Every shape a text or binary column can take.
struct Shapes {
    std::int32_t id = 0;

    std::string  code;     // CHAR(3)     -- fixed, short
    std::string  digest;   // CHAR(64)    -- fixed, a hex hash
    std::string  name;     // VARCHAR(80)
    std::string  notes;    // TEXT        -- no declared length
    std::string  document; // LONGTEXT    -- longer than MEDIUMTEXT holds

    schemata::Blob ip;     // VARBINARY(16)
    schemata::Blob salt;   // BINARY(32)
    schemata::Blob payload;// BLOB        -- no declared length
};

/// Exact quantities and sub-second times.
struct Precise {
    std::int32_t id = 0;

    double cpu_pct = 0.0;  // DECIMAL(5,2)
    double load1   = 0.0;  // DECIMAL(6,2)
    double plain   = 0.0;  // DOUBLE -- the same C++ type, a different column

    schemata::timestamp at;       // DATETIME(6), by default
    schemata::timestamp logged;   // DATETIME(3)
    schemata::timestamp whole;    // DATETIME(0)
};

/// Wider than a double carries reversibly, so declaring it must fail.
struct TooWide {
    std::int32_t id     = 0;
    double       amount = 0.0;
};

/// Calendar values, at the edges of what the stored form can say.
struct Dated {
    std::int32_t                  id = 0;
    schemata::date                due{};
    std::optional<schemata::date> maybe_due;
    schemata::timestamp           stamped{};
};

/// An enumeration, and a column that maintains itself.
struct Post {
    std::int32_t id = 0;

    std::string status;   // ENUM('draft','live','retracted')
    std::string severity; // ENUM('debug','log','warn','error')
    std::string title;    // an ordinary VARCHAR, for contrast

    schemata::timestamp created_at;
    schemata::timestamp updated_at;  // ON UPDATE CURRENT_TIMESTAMP
};

} // namespace sch_test::types_roundtrip

template <>
struct schemata::Entity<sch_test::types_roundtrip::Post> {
    static void describe(schemata::EntityBuilder<sch_test::types_roundtrip::Post>& e) {
        using P = sch_test::types_roundtrip::Post;
        e.table("posts");
        e.key("id", &P::id);
        // max_length alongside one_of on purpose. It is a reasonable thing
        // to write and the documentation writes it, and on the MySQL family
        // the length is discarded by the rendering -- so every test in this
        // file that ensures twice is now also a test that it converges.
        e.prop("status", &P::status).max_length(16).one_of({"draft", "live", "retracted"});
        e.prop("severity", &P::severity).one_of({"debug", "log", "warn", "error"});
        e.prop("title", &P::title).max_length(120);
        e.prop("created_at", &P::created_at);
        e.prop("updated_at", &P::updated_at).on_update_now();
    }
};

template <>
struct schemata::Entity<sch_test::types_roundtrip::Dated> {
    static void describe(schemata::EntityBuilder<sch_test::types_roundtrip::Dated>& e) {
        using D = sch_test::types_roundtrip::Dated;
        e.table("dated");
        e.key("id", &D::id);
        e.prop("due", &D::due);
        e.prop("maybe_due", &D::maybe_due);
        e.prop("stamped", &D::stamped);
    }
};

template <>
struct schemata::Entity<sch_test::types_roundtrip::Precise> {
    static void describe(schemata::EntityBuilder<sch_test::types_roundtrip::Precise>& e) {
        using P = sch_test::types_roundtrip::Precise;
        e.table("precise");
        e.key("id", &P::id);
        e.prop("cpu_pct", &P::cpu_pct).decimal(5, 2);
        e.prop("load1", &P::load1).decimal(6, 2);
        e.prop("plain", &P::plain);
        e.prop("at", &P::at);
        e.prop("logged", &P::logged).precision(3);
        e.prop("whole", &P::whole).precision(0);
    }
};

template <>
struct schemata::Entity<sch_test::types_roundtrip::TooWide> {
    static void describe(schemata::EntityBuilder<sch_test::types_roundtrip::TooWide>& e) {
        using T = sch_test::types_roundtrip::TooWide;
        e.table("too_wide");
        e.key("id", &T::id);
        e.prop("amount", &T::amount)
            .decimal(schemata::max_exact_decimal_digits + 1, 2);
    }
};

template <>
struct schemata::Entity<sch_test::types_roundtrip::Shapes> {
    static void describe(schemata::EntityBuilder<sch_test::types_roundtrip::Shapes>& e) {
        using S = sch_test::types_roundtrip::Shapes;
        e.table("shapes");
        e.key("id", &S::id);
        e.prop("code", &S::code).max_length(3).fixed_length();
        e.prop("digest", &S::digest).max_length(64).fixed_length();
        e.prop("name", &S::name).max_length(80);
        e.prop("notes", &S::notes);
        e.prop("document", &S::document).max_length(schemata::max_declarable_length);
        e.prop("ip", &S::ip).max_length(16);
        e.prop("salt", &S::salt).max_length(32).fixed_length();
        e.prop("payload", &S::payload);
    }
};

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

/// Uppercase ASCII, so a declared type can be compared whatever the engine
/// chose to shout.
inline std::string upper_ascii(std::string_view text) {
    std::string out(text);
    for (char& c : out) {
        if (c >= 'a' && c <= 'z') {
            c = static_cast<char>(c - 'a' + 'A');
        }
    }
    return out;
}

inline Model shapes_model() {
    Model m;
    m.add<Shapes>();
    return m;
}

inline void the_shapes_schema_does_not_drift(const OpenFn& open) {
    // The one that matters. CHAR, VARCHAR, TEXT, LONGTEXT, BINARY, VARBINARY
    // and BLOB are seven spellings whose lengths come back through
    // CHARACTER_MAXIMUM_LENGTH, which is populated for all of them -- so the
    // type name has to decide which of those numbers is a declared length and
    // which is a storage ceiling. Getting it wrong reports drift on a
    // database that is exactly right.
    auto db = open();
    schemata::ensure_schema(*db, shapes_model());

    CHECK(schemata::verify_schema(*db, shapes_model()).empty());
}

inline void a_fixed_length_column_renders_as_char(const OpenFn& open) {
    auto db = open();
    schemata::ensure_schema(*db, shapes_model());

    const auto snapshot = schemata::read_schema(*db);
    const auto* table   = snapshot.find("shapes");
    CHECK(table != nullptr);
    if (table == nullptr) {
        return;
    }

    const auto* code = table->find_column("code");
    const auto* name = table->find_column("name");
    CHECK(code != nullptr && name != nullptr);
    if (code == nullptr || name == nullptr) {
        return;
    }

    CHECK(code->fixed_length);
    CHECK(!name->fixed_length);
    CHECK_EQ(code->max_length, std::optional<int>{3});
    CHECK_EQ(name->max_length, std::optional<int>{80});
}

inline void a_long_text_column_gets_a_type_that_holds_it(const OpenFn& open) {
    // Rendering a LONGTEXT column as plain TEXT truncates at 64KB, which is
    // the kind of loss that only shows up in production.
    auto db = open();
    schemata::ensure_schema(*db, shapes_model());

    const auto snapshot = schemata::read_schema(*db);
    const auto* table   = snapshot.find("shapes");
    CHECK(table != nullptr);
    if (table == nullptr) {
        return;
    }
    const auto* document = table->find_column("document");
    const auto* notes    = table->find_column("notes");
    CHECK(document != nullptr && notes != nullptr);
    if (document == nullptr || notes == nullptr) {
        return;
    }

    if (db->dialect() == schemata::Dialect::sqlite) {
        // One text type, so there is nothing to choose between; both are
        // unbounded and the model's length is documentation.
        CHECK_EQ(upper_ascii(document->declared_type), std::string("TEXT"));
        return;
    }

    CHECK_EQ(upper_ascii(document->declared_type), std::string("LONGTEXT"));
    CHECK_EQ(upper_ascii(notes->declared_type), std::string("TEXT"));
}

inline void text_and_binary_values_survive_the_round_trip(const OpenFn& open) {
    auto db = open();
    schemata::ensure_schema(*db, shapes_model());

    Shapes row;
    row.id       = 1;
    row.code     = "GBP";
    row.digest   = std::string(64, 'a');
    row.name     = "a name";
    row.notes    = "free text";
    row.document = std::string(100000, 'x');  // past what plain TEXT holds
    row.ip       = schemata::Blob(16, std::byte{0x7f});
    row.salt     = schemata::Blob(32, std::byte{0x01});
    row.payload  = schemata::Blob{std::byte{0}, std::byte{255}};

    const auto model = shapes_model();
    schemata::Context context(*db, model);
    context.add(row);
    context.save_changes();

    const auto back = schemata::from<Shapes>(*db, model).to_vector();
    CHECK_EQ(back.size(), std::size_t{1});
    if (back.empty()) {
        return;
    }
    const Shapes& got = back.front();

    CHECK_EQ(got.code, row.code);
    CHECK_EQ(got.digest, row.digest);
    CHECK_EQ(got.name, row.name);
    CHECK_EQ(got.notes, row.notes);
    // The point of asking for LONGTEXT: 100000 characters is past what a
    // plain TEXT column would have kept.
    CHECK_EQ(got.document.size(), row.document.size());
    CHECK(got.ip == row.ip);
    CHECK(got.salt == row.salt);
    CHECK(got.payload == row.payload);
}

inline Model precise_model() {
    Model m;
    m.add<Precise>();
    return m;
}

inline void the_precise_schema_does_not_drift(const OpenFn& open) {
    auto db = open();
    schemata::ensure_schema(*db, precise_model());
    CHECK(schemata::verify_schema(*db, precise_model()).empty());
}

inline void a_decimal_column_is_not_a_double(const OpenFn& open) {
    // Both are a `double` in C++ and they are not the same column. A differ
    // that folded them together would never propose the change from one to
    // the other, and a schema asking for exactness would quietly not get it.
    auto db = open();
    schemata::ensure_schema(*db, precise_model());

    const auto snapshot = schemata::read_schema(*db);
    const auto* table   = snapshot.find("precise");
    CHECK(table != nullptr);
    if (table == nullptr) {
        return;
    }

    const auto* cpu   = table->find_column("cpu_pct");
    const auto* plain = table->find_column("plain");
    CHECK(cpu != nullptr && plain != nullptr);
    if (cpu == nullptr || plain == nullptr) {
        return;
    }

    CHECK_EQ(cpu->type, schemata::ColumnType::decimal);
    CHECK_EQ(plain->type, schemata::ColumnType::real);
    CHECK_EQ(cpu->precision, std::optional<int>{5});
    CHECK_EQ(cpu->scale, std::optional<int>{2});
}

inline void decimal_values_keep_their_digits(const OpenFn& open) {
    auto db = open();
    schemata::ensure_schema(*db, precise_model());

    Precise row;
    row.id      = 1;
    row.cpu_pct = 12.34;
    row.load1   = 1234.56;
    row.plain   = 0.25;

    const auto model = precise_model();
    schemata::Context context(*db, model);
    context.add(row);
    context.save_changes();

    const auto back = schemata::from<Precise>(*db, model).to_vector();
    CHECK_EQ(back.size(), std::size_t{1});
    if (back.empty()) {
        return;
    }

    // Exactly equal, not nearly. 12.34 has four significant digits and a
    // double round-trips fifteen, so anything other than equality here means
    // the value went through something that rounded it.
    CHECK_EQ(back.front().cpu_pct, 12.34);
    CHECK_EQ(back.front().load1, 1234.56);
    CHECK_EQ(back.front().plain, 0.25);
}

/// What `.decimal(p, s)` actually does, per engine.
///
/// `enforced` says whether this engine applies the declared scale and
/// precision. The MySQL family does; SQLite has affinities rather than types
/// and stores what it was given. The divergence is documented on
/// `ColumnBuilder::decimal` and pinned here, because a doc comment that
/// nothing checks is a doc comment that goes stale -- and this one is about
/// money.
inline void decimal_precision_is_enforced_only_where_it_can_be(const OpenFn& open,
                                                               bool          enforced) {
    auto db = open();
    schemata::ensure_schema(*db, precise_model());

    const auto model = precise_model();

    // cpu_pct is DECIMAL(5,2). 12.345 has one digit too many after the point.
    {
        Precise row;
        row.id      = 1;
        row.cpu_pct = 12.345;
        row.load1   = 1.0;
        row.plain   = 0.25;

        schemata::Context context(*db, model);
        context.add(row);
        context.save_changes();
    }

    const auto back = schemata::from<Precise>(*db, model).to_vector();
    CHECK_EQ(back.size(), std::size_t{1});
    if (back.empty()) {
        return;
    }

    if (enforced) {
        // Rounded to the declared scale by the server, silently.
        CHECK_EQ(back.front().cpu_pct, 12.35);
    } else {
        // Kept whole. The same model, the same C++, a different stored value.
        CHECK_EQ(back.front().cpu_pct, 12.345);
    }

    // And a value past the declared precision: refused by one engine and
    // accepted by the other, which is the half that turns a passing test into
    // a production failure.
    Precise big;
    big.id      = 2;
    big.cpu_pct = 1.0e8;  // DECIMAL(5,2) holds up to 999.99
    big.load1   = 1.0;
    big.plain   = 0.25;

    schemata::Context context(*db, model);
    context.add(big);

    if (enforced) {
        CHECK_THROWS_AS(context.save_changes(), schemata::database_error);
    } else {
        CHECK_NOTHROW(context.save_changes());
    }
}

inline void a_decimal_wider_than_a_double_is_refused(const OpenFn& open) {
    // Sixteen digits is past what a double carries reversibly, and the value
    // travels through one. Storing the column would mean writing numbers that
    // cannot be read back.
    auto db = open();

    Model m;
    m.add<TooWide>();

    CHECK_THROWS_AS(schemata::ensure_schema(*db, m), schemata::schema_error);
    CHECK(!m.validate(db->dialect()).empty());
}

inline void a_narrowed_timestamp_column_says_so(const OpenFn& open) {
    auto db = open();
    schemata::ensure_schema(*db, precise_model());

    const auto snapshot = schemata::read_schema(*db);
    const auto* table   = snapshot.find("precise");
    CHECK(table != nullptr);
    if (table == nullptr) {
        return;
    }
    const auto* logged = table->find_column("logged");
    CHECK(logged != nullptr);
    if (logged == nullptr) {
        return;
    }

    if (db->dialect() == schemata::Dialect::sqlite) {
        // A timestamp is declared TEXT here and reads back as text, because
        // there is nothing else it could be: SQLite has no date type and its
        // affinity rules see only the word. All six digits are written
        // whatever the column says, so comparing a precision would report
        // drift that no DDL could ever fix -- see DESIGN.md.
        CHECK_EQ(logged->type, schemata::ColumnType::text);
        CHECK(!logged->precision.has_value());
        return;
    }

    CHECK_EQ(logged->precision, std::optional<int>{3});
    CHECK_EQ(upper_ascii(logged->declared_type), std::string("DATETIME(3)"));
}

inline Model post_model() {
    Model m;
    m.add<Post>();
    return m;
}

inline void the_post_schema_does_not_drift(const OpenFn& open) {
    // An ENUM is a type on one engine and a CHECK on the other, and each has
    // to be read back the way it was written or every run proposes the same
    // change again.
    auto db = open();
    schemata::ensure_schema(*db, post_model());
    CHECK(schemata::verify_schema(*db, post_model()).empty());
}

inline void an_enumeration_reads_back_with_its_values(const OpenFn& open) {
    auto db = open();
    schemata::ensure_schema(*db, post_model());

    const auto snapshot = schemata::read_schema(*db);
    const auto* table   = snapshot.find("posts");
    CHECK(table != nullptr);
    if (table == nullptr) {
        return;
    }

    const auto* status = table->find_column("status");
    const auto* title  = table->find_column("title");
    CHECK(status != nullptr && title != nullptr);
    if (status == nullptr || title == nullptr) {
        return;
    }

    const std::vector<std::string> expected{"draft", "live", "retracted"};
    CHECK(status->allowed == expected);

    // Order matters on the MySQL family, which stores the position rather
    // than the text -- so two models listing the same values differently are
    // two different columns.
    CHECK(!status->allowed.empty());
    CHECK(title->allowed.empty());
}

inline void a_value_outside_the_enumeration_is_refused(const OpenFn& open) {
    // Native on one engine, a CHECK on the other, and the answer is the same.
    auto db = open();
    schemata::ensure_schema(*db, post_model());

    CHECK_THROWS_AS(
        exec(*db, "INSERT INTO posts (id, status, severity, title, created_at, "
                  "updated_at) VALUES (1, 'nonsense', 'log', 't', "
                  "'2020-01-01 00:00:00', '2020-01-01 00:00:00')"),
        schemata::database_error);

    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM posts"), std::int64_t{0});
}

inline void an_enumerated_value_survives_the_round_trip(const OpenFn& open) {
    auto db = open();
    schemata::ensure_schema(*db, post_model());

    Post row;
    row.id       = 1;
    row.status   = "retracted";
    row.severity = "warn";
    row.title    = "a title";

    const auto model = post_model();
    schemata::Context context(*db, model);
    context.add(row);
    context.save_changes();

    const auto back = schemata::from<Post>(*db, model).to_vector();
    CHECK_EQ(back.size(), std::size_t{1});
    if (!back.empty()) {
        CHECK_EQ(back.front().status, std::string("retracted"));
        CHECK_EQ(back.front().severity, std::string("warn"));
    }
}


inline void an_enum_with_a_length_converges(const OpenFn& open) {
    // one_of() with max_length() used to drift forever on MySQL and MariaDB:
    // ENUM was created, the length was discarded, the reader reported none,
    // and the differ compared the model's 16 against nothing. The statement
    // that healed it rewrote the table and changed nothing, so ensure_schema
    // rebuilt on every startup and verify_schema could never go clean.
    auto db = open();

    Model m;
    m.add<Post>();

    CHECK_NOTHROW(schemata::ensure_schema(*db, m));

    // Twice more, with the fingerprint fast path defeated so each one is a
    // real read of the live schema rather than a decision not to look.
    schemata::DiffOptions options;
    options.ignore_fingerprint = true;

    for (int pass = 0; pass < 2; ++pass) {
        const auto result = schemata::ensure_schema(*db, m, options);
        CHECK(result.diff.empty());
        CHECK_EQ(result.applied, std::size_t{0});
        CHECK(schemata::verify_schema(*db, m).empty());
    }
}

inline void an_updated_row_gets_a_new_timestamp(const OpenFn& open) {
    // ON UPDATE CURRENT_TIMESTAMP on the MySQL family, an AFTER UPDATE
    // trigger on SQLite. Same behaviour, two mechanisms.
    auto db = open();
    schemata::ensure_schema(*db, post_model());

    exec(*db, "INSERT INTO posts (id, status, severity, title, created_at, updated_at) "
              "VALUES (1, 'draft', 'log', 'before', '2020-01-01 00:00:00.000000', "
              "'2020-01-01 00:00:00.000000')");

    const auto before = scalar(*db,
        "SELECT COUNT(*) FROM posts WHERE updated_at = '2020-01-01 00:00:00.000000'");
    CHECK_EQ(before, std::int64_t{1});

    exec(*db, "UPDATE posts SET title = 'after' WHERE id = 1");

    // The column moved on its own: nothing in that statement mentioned it.
    const auto still_old = scalar(*db,
        "SELECT COUNT(*) FROM posts WHERE updated_at = '2020-01-01 00:00:00.000000'");
    CHECK_EQ(still_old, std::int64_t{0});

    // And the row is still there, with the change that was actually asked for.
    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM posts WHERE title = 'after'"),
             std::int64_t{1});
}

inline void an_explicitly_set_timestamp_is_left_alone(const OpenFn& open) {
    // What the MySQL clause does, and what the SQLite trigger's WHEN clause
    // is there to reproduce: a statement that sets the column itself wins.
    auto db = open();
    schemata::ensure_schema(*db, post_model());

    exec(*db, "INSERT INTO posts (id, status, severity, title, created_at, updated_at) "
              "VALUES (1, 'draft', 'log', 'before', '2020-01-01 00:00:00.000000', "
              "'2020-01-01 00:00:00.000000')");

    exec(*db, "UPDATE posts SET title = 'after', "
              "updated_at = '2021-06-01 12:00:00.000000' WHERE id = 1");

    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM posts "
                         "WHERE updated_at = '2021-06-01 12:00:00.000000'"),
             std::int64_t{1});
}

inline void an_update_that_changes_nothing_moves_the_timestamp_only_on_sqlite(
    const OpenFn& open) {
    // The documented divergence, pinned so the doc cannot drift from it. The
    // MySQL family moves the column only when some value in the row actually
    // changes; the SQLite trigger fires on any UPDATE that does not set the
    // column itself, including one that rewrites a value with itself.
    //
    // Not closed, deliberately: a WHEN clause testing every other column
    // changes the generated trigger text, and the reader compares that text
    // to decide the trigger is the library's -- every existing one would read
    // as hijacked and be replaced.
    auto db = open();
    schemata::ensure_schema(*db, post_model());

    exec(*db, "INSERT INTO posts (id, status, severity, title, created_at, updated_at) "
              "VALUES (1, 'draft', 'log', 'same', '2020-01-01 00:00:00.000000', "
              "'2020-01-01 00:00:00.000000')");
    exec(*db, "UPDATE posts SET title = 'same' WHERE id = 1");

    const auto untouched = scalar(
        *db, "SELECT COUNT(*) FROM posts WHERE updated_at = '2020-01-01 00:00:00.000000'");
    CHECK_EQ(untouched, db->dialect() == schemata::Dialect::sqlite ? std::int64_t{0}
                                                                   : std::int64_t{1});
}

} // namespace sch_test::types_roundtrip

namespace sch_test::types_roundtrip {

/// An enumeration whose values carry the punctuation of the list around them.
struct Parens {
    std::int32_t id = 0;
    std::string  v;
};

} // namespace sch_test::types_roundtrip

template <>
struct schemata::Entity<sch_test::types_roundtrip::Parens> {
    static void describe(schemata::EntityBuilder<sch_test::types_roundtrip::Parens>& e) {
        using P = sch_test::types_roundtrip::Parens;
        e.table("parens");
        e.key("id", &P::id);
        e.prop("v", &P::v).one_of({"x,y", "(p)", "q)", "r("});
    }
};

namespace sch_test::types_roundtrip {

inline void an_enumeration_value_holding_a_parenthesis_reads_back_whole(const OpenFn& open) {
    // SQLite keeps an enumeration in a CHECK, and the reader ended the value
    // list at the first `)` anywhere -- including one inside a quoted value.
    // It read back {'x,y', '(p'} for four values, and the rebuild that
    // "healed" it was classified widening, so every healing run copied the
    // table again.
    auto db = open();

    Model m;
    m.add<Parens>();
    schemata::ensure_schema(*db, m);

    const auto  snapshot = schemata::read_schema(*db);
    const auto* table    = snapshot.find("parens");
    CHECK(table != nullptr);
    if (table != nullptr) {
        const auto* v = table->find_column("v");
        CHECK(v != nullptr);
        if (v != nullptr) {
            const std::vector<std::string> expected{"x,y", "(p)", "q)", "r("};
            CHECK(v->allowed == expected);
        }
    }

    CHECK(schemata::verify_schema(*db, m).empty());

    schemata::DiffOptions again;
    again.ignore_fingerprint = true;
    CHECK(schemata::ensure_schema(*db, m, again).diff.empty());
}

inline schemata::timestamp midnight_of(schemata::date day) {
    return schemata::timestamp{std::chrono::sys_days{day}};
}

inline void a_date_no_engine_can_read_back_is_refused_before_it_is_stored(const OpenFn& open) {
    // A date the stored form cannot say was written without a word, and then
    // every read of its row failed -- including a whole-table read, which is
    // what made one row enough to lose the table. The engines did not even
    // agree about writing it: MySQL refused all of these, MariaDB kept
    // 0000-00-00, and SQLite kept everything.
    //
    // The realistic way in is a date member nobody set, which is
    // value-initialised to year 0, month 0, day 0.
    using namespace std::chrono;
    using schemata::col;

    auto  db = open();
    Model m;
    m.add<Dated>();
    schemata::ensure_schema(*db, m);
    schemata::Context ctx(*db, m);

    const schemata::date leap = year{2024} / February / day{29};
    const auto           row  = [&](std::int32_t id) {
        Dated d;
        d.id      = id;
        d.due     = leap;
        d.stamped = midnight_of(leap);
        return d;
    };

    // An unset member, and a message that says that is what it probably is.
    {
        Dated unset = row(1);
        unset.due   = schemata::date{};
        ctx.add(unset);
        try {
            (void)ctx.save_changes();
            CHECK(false);
        } catch (const schemata::query_build_error& e) {
            const std::string_view said = e.what();
            CHECK(said.find("dated.due") != std::string_view::npos);
            CHECK(said.find("0000-00-00") != std::string_view::npos);
            CHECK(said.find("nothing set it") != std::string_view::npos);
        }
        ctx.forget(unset);
    }

    // A day the month does not have, in the nullable column; a year past
    // 9999 in a date and in a timestamp; and a year before 0000.
    const auto refused = [&](Dated candidate) {
        ctx.add(candidate);
        CHECK_THROWS_AS((void)ctx.save_changes(), schemata::query_build_error);
        ctx.forget(candidate);
    };
    {
        Dated d     = row(2);
        d.maybe_due = year{2024} / February / day{30};
        refused(d);
    }
    {
        Dated d = row(3);
        d.due   = year{10000} / January / day{1};
        refused(d);
    }
    {
        Dated d   = row(4);
        d.stamped = midnight_of(year{10000} / January / day{1});
        refused(d);
    }
    {
        Dated d   = row(5);
        d.stamped = midnight_of(year{-1} / June / day{1});
        refused(d);
    }

    // A tracked update, and a bulk one.
    Dated kept = row(6);
    ctx.add(kept);
    CHECK_EQ(ctx.save_changes(), std::size_t{1});
    kept.due = schemata::date{};
    CHECK_THROWS_AS((void)ctx.save_changes(), schemata::query_build_error);
    kept.due = leap;
    CHECK_THROWS_AS((void)ctx.query<Dated>().update(schemata::set(&Dated::due, schemata::date{})),
                    schemata::query_build_error);

    // A comparand, which SQLite would compare as text and get wrong.
    CHECK_THROWS_AS((void)(col(&Dated::due) == schemata::date{}), schemata::query_build_error);
    CHECK_THROWS_AS(
        (void)(col(&Dated::stamped) < midnight_of(year{10000} / January / day{1})),
        schemata::query_build_error);

    // The edges themselves are ordinary values.
    Dated edges   = row(7);
    edges.due     = year{0} / January / day{1};
    edges.stamped = midnight_of(year{9999} / December / day{31}) + hours{23} + minutes{59} +
                    seconds{59} + microseconds{999'999};
    ctx.add(edges);
    CHECK_EQ(ctx.save_changes(), std::size_t{1});
    const auto back = ctx.find<Dated>(7);
    CHECK(back.has_value());
    if (back) {
        CHECK(back->due == edges.due);
        CHECK(back->stamped == edges.stamped);
    }

    // Nothing refused got through, and the table still reads whole.
    CHECK_EQ(ctx.query<Dated>().to_vector().size(), std::size_t{2});
}

inline void a_stored_date_that_is_not_a_date_is_reported_by_column(const OpenFn& open) {
    // Written by something other than Schemata -- MariaDB keeps a zero date
    // under its default sql_mode, and SQLite keeps any text. Reading it raised
    // std::invalid_argument, which no handler for schemata::error catches, and
    // named neither the table nor the column.
    auto  db = open();
    Model m;
    m.add<Dated>();
    schemata::ensure_schema(*db, m);

    if (db->dialect() != schemata::Dialect::sqlite) {
        // MySQL refuses the zero date under its default sql_mode; this
        // session only is relaxed to store what an older writer could have.
        exec(*db, "SET SESSION sql_mode = ''");
    }
    exec(*db, "INSERT INTO dated (id, due, maybe_due, stamped) "
              "VALUES (1, '0000-00-00', NULL, '2024-01-01 00:00:00')");

    try {
        (void)schemata::from<Dated>(*db, m).to_vector();
        CHECK(false);
    } catch (const schemata::conversion_error& e) {
        const std::string_view said = e.what();
        CHECK(said.find("dated.due") != std::string_view::npos);
        CHECK(said.find("0000-00-00") != std::string_view::npos);
    }
    CHECK_THROWS_AS((void)schemata::from<Dated>(*db, m).to_vector(), schemata::error);
}

} // namespace sch_test::types_roundtrip

namespace sch_test::types_roundtrip {

/// An enumeration on a column whose name holds a double quote.
struct QuotedName {
    std::int32_t id = 0;
    std::string  v;
};

/// A column with no enumeration, whose default is the text of one.
struct CheckLookalike {
    std::int32_t id = 0;
    std::string  v;
};

/// A maintained timestamp that may hold NULL.
struct Stamp {
    std::int32_t                       id = 0;
    std::string                        title;
    std::optional<schemata::timestamp> touched;
};

} // namespace sch_test::types_roundtrip

template <>
struct schemata::Entity<sch_test::types_roundtrip::QuotedName> {
    static void describe(schemata::EntityBuilder<sch_test::types_roundtrip::QuotedName>& e) {
        using Q = sch_test::types_roundtrip::QuotedName;
        e.table("quoted_enum");
        e.key("id", &Q::id);
        e.prop("we\"ird", &Q::v).one_of({"a", "b"});
    }
};

template <>
struct schemata::Entity<sch_test::types_roundtrip::CheckLookalike> {
    static void describe(schemata::EntityBuilder<sch_test::types_roundtrip::CheckLookalike>& e) {
        using C = sch_test::types_roundtrip::CheckLookalike;
        e.table("check_lookalike");
        e.key("id", &C::id);
        e.prop("v", &C::v).max_length(40).default_sql("'CHECK (\"v\" IN (''zz''))'");
    }
};

template <>
struct schemata::Entity<sch_test::types_roundtrip::Stamp> {
    static void describe(schemata::EntityBuilder<sch_test::types_roundtrip::Stamp>& e) {
        using S = sch_test::types_roundtrip::Stamp;
        e.table("stamps");
        e.key("id", &S::id);
        e.prop("title", &S::title).max_length(40);
        e.prop("touched", &S::touched).on_update_now();
    }
};

namespace sch_test::types_roundtrip {

inline void an_enumeration_on_a_column_named_with_a_quote_settles(const OpenFn& open) {
    // SQLite keeps an enumeration in a CHECK, and the reader looked for it by
    // searching the DDL for the column's name in quotes -- the raw name, where
    // the statement doubles a quote inside it. It found nothing, read no
    // values, and proposed a rebuild to add them on every run.
    auto db = open();

    Model m;
    m.add<QuotedName>();
    schemata::ensure_schema(*db, m);

    const auto  snapshot = schemata::read_schema(*db);
    const auto* table    = snapshot.find("quoted_enum");
    CHECK(table != nullptr);
    if (table != nullptr) {
        const auto* v = table->find_column("we\"ird");
        CHECK(v != nullptr);
        if (v != nullptr) {
            CHECK(v->allowed == (std::vector<std::string>{"a", "b"}));
        }
    }

    CHECK(schemata::verify_schema(*db, m).empty());

    schemata::DiffOptions again;
    again.ignore_fingerprint = true;
    CHECK(schemata::ensure_schema(*db, m, again).diff.empty());
}

inline void a_default_that_reads_like_the_enumeration_check_settles(const OpenFn& open) {
    // The same search ran over the raw DDL, string literals and all, so a
    // default whose text is the CHECK matched before anything else did: the
    // column read back an enumeration of fragments and was rebuilt every run.
    auto db = open();

    Model m;
    m.add<CheckLookalike>();
    schemata::ensure_schema(*db, m);

    const auto  snapshot = schemata::read_schema(*db);
    const auto* table    = snapshot.find("check_lookalike");
    CHECK(table != nullptr);
    if (table != nullptr) {
        const auto* v = table->find_column("v");
        CHECK(v != nullptr && v->allowed.empty());
    }

    CHECK(schemata::verify_schema(*db, m).empty());

    schemata::DiffOptions again;
    again.ignore_fingerprint = true;
    CHECK(schemata::ensure_schema(*db, m, again).diff.empty());
}

inline void a_timestamp_holding_null_moves_on_update(const OpenFn& open) {
    // The SQLite trigger tested `NEW.c = OLD.c`, which is NULL rather than
    // true when the column holds NULL -- so a maintained timestamp that began
    // empty stayed empty through every update. The servers stamp it.
    auto db = open();

    Model m;
    m.add<Stamp>();
    schemata::ensure_schema(*db, m);

    exec(*db, "INSERT INTO stamps (id, title, touched) VALUES (1, 'before', NULL)");
    exec(*db, "UPDATE stamps SET title = 'after' WHERE id = 1");

    CHECK_EQ(scalar(*db, "SELECT COUNT(*) FROM stamps WHERE touched IS NULL"), std::int64_t{0});
}

inline void an_update_assigning_the_timestamp_its_own_value_moves_it_only_on_sqlite(
    const OpenFn& open) {
    // The other half of the documented divergence, pinned. A trigger sees the
    // row before and after and nothing of the statement, so assigning the
    // value the column already holds looks exactly like not assigning it, and
    // is overwritten. The MySQL family knows the column was named, and leaves
    // it alone.
    auto db = open();
    schemata::ensure_schema(*db, post_model());

    exec(*db, "INSERT INTO posts (id, status, severity, title, created_at, updated_at) "
              "VALUES (1, 'draft', 'log', 'before', '2020-01-01 00:00:00.000000', "
              "'2020-01-01 00:00:00.000000')");
    exec(*db, "UPDATE posts SET title = 'after', updated_at = updated_at WHERE id = 1");

    const auto kept = scalar(
        *db, "SELECT COUNT(*) FROM posts WHERE updated_at = '2020-01-01 00:00:00.000000'");
    CHECK_EQ(kept, db->dialect() == schemata::Dialect::sqlite ? std::int64_t{0}
                                                              : std::int64_t{1});
}

} // namespace sch_test::types_roundtrip
