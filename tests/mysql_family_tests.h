#pragma once

// Test bodies shared between the MySQL and MariaDB suites.
//
// The two engines run the same driver source, so they run the same tests.
// Each suite's translation unit supplies its own connect function and
// environment prefix; divergences get their own tests in the suite file
// rather than a flag in here.

#include "db_config.h"
#include "harness.h"

#include <schemata/core/error.h>
#include <schemata/model/entity.h>
#include <schemata/schema/migrate.h>
#include <schemata/schema/snapshot.h>
#include <schemata/schema/manage.h>
#include <schemata/model/model.h>

#include "sample_model.h"
#include "bulk_roundtrip.h"
#include "rows_roundtrip.h"
#include "rows_join_roundtrip.h"

#include <schemata/context/context.h>
#include <schemata/context/pool.h>
#include <schemata/query/query.h>

#include "schema/copy.h"
#include "schema/schema_lock.h"
#include "driver/session_facts.h"
#include "schema/target_schema.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <numeric>
#include <functional>
#include <limits>
#include <map>
#include <span>
#include <thread>
#include <vector>
#include <string>
#include <limits>
#include <vector>

#include <schemata/scaffold/emit.h>

namespace sch_test::mysql_family {

/// A table keyed by `BIGINT UNSIGNED`, the one integer key whose top half
/// has no int64 spelling.
struct UnsignedKeyed {
    std::uint64_t id = 0;
    std::string   label;
};

/// A table the model makes STRICT, which on a server is simply a table.
struct StrictPrice {
    std::int32_t id    = 0;
    double       price = 0;
    std::string  name;
};

/// One column held to a range by one conjunction.
struct CheckedRange {
    std::int32_t id = 0;
    std::int32_t x  = 0;
};

/// A table whose rules are CHECK constraints: two on their own columns and
/// one over the row.
struct CheckedCharacter {
    std::int32_t id     = 0;
    std::int32_t level  = 1;
    std::int32_t gender = 0;
};

} // namespace sch_test::mysql_family

template <>
struct schemata::Entity<sch_test::mysql_family::UnsignedKeyed> {
    static void describe(schemata::EntityBuilder<sch_test::mysql_family::UnsignedKeyed>& e) {
        e.table("unsigned_keyed");
        SCH_KEY(e, id);
        SCH_PROP(e, label).max_length(32);
    }
};

namespace sch_test::mysql_family {

/// A table a run drops a column of: the destructive change a backup is for.
struct BackupItem {
    std::int32_t id = 0;
    std::string  name;
};

} // namespace sch_test::mysql_family

template <>
struct schemata::Entity<sch_test::mysql_family::BackupItem> {
    static void describe(schemata::EntityBuilder<sch_test::mysql_family::BackupItem>& e) {
        e.table("bk_items");
        e.key("id", &sch_test::mysql_family::BackupItem::id);
        e.prop("name", &sch_test::mysql_family::BackupItem::name).max_length(32);
    }
};

namespace sch_test::mysql_family {

/// A table whose text column carries a plain literal default.
struct TextDefault {
    std::int32_t id    = 0;
    std::string  label = "new";
};

/// A table holding the two column kinds a server has and a model cannot
/// declare a member for directly: one the server computes, and one stored as
/// a run of bits.
struct GenAndBits {
    std::int32_t  id = 0;
    std::string   label;
    std::uint8_t  flag   = 0;
    std::uint8_t  mask   = 0;
    std::uint16_t wide   = 0;
    std::uint64_t bits64 = 0;
};

} // namespace sch_test::mysql_family

template <>
struct schemata::Entity<sch_test::mysql_family::StrictPrice> {
    static void describe(schemata::EntityBuilder<sch_test::mysql_family::StrictPrice>& e) {
        e.table("strict_prices");
        e.strict();
        e.key("id", &sch_test::mysql_family::StrictPrice::id).identity();
        e.prop("price", &sch_test::mysql_family::StrictPrice::price).decimal(10, 2);
        e.prop("name", &sch_test::mysql_family::StrictPrice::name).max_length(32);
    }
};

template <>
struct schemata::Entity<sch_test::mysql_family::CheckedRange> {
    static void describe(schemata::EntityBuilder<sch_test::mysql_family::CheckedRange>& e) {
        e.table("checked_range");
        e.key("id", &sch_test::mysql_family::CheckedRange::id).identity();
        e.prop("x", &sch_test::mysql_family::CheckedRange::x).check("x >= 0 AND x <= 10");
    }
};

template <>
struct schemata::Entity<sch_test::mysql_family::CheckedCharacter> {
    static void describe(
        schemata::EntityBuilder<sch_test::mysql_family::CheckedCharacter>& e) {
        e.table("checked_characters");
        e.key("id", &sch_test::mysql_family::CheckedCharacter::id).identity();
        e.prop("level", &sch_test::mysql_family::CheckedCharacter::level)
            .check("level >= 1");
        e.prop("gender", &sch_test::mysql_family::CheckedCharacter::gender)
            .check("gender IN (0, 1)");
        e.check("CK_checked_characters_starter", "gender = 0 OR level >= 10");
    }
};

template <>
struct schemata::Entity<sch_test::mysql_family::TextDefault> {
    static void describe(schemata::EntityBuilder<sch_test::mysql_family::TextDefault>& e) {
        e.table("text_default");
        SCH_KEY(e, id);
        SCH_PROP(e, label).max_length(20).default_sql("'new'");
    }
};

template <>
struct schemata::Entity<sch_test::mysql_family::GenAndBits> {
    static void describe(schemata::EntityBuilder<sch_test::mysql_family::GenAndBits>& e) {
        e.table("gen_and_bits");
        SCH_KEY(e, id);
        SCH_PROP(e, label).max_length(20);
        // The generated columns are deliberately absent: this is exactly what
        // the scaffold writes for this table.
        SCH_PROP(e, flag);
        SCH_PROP(e, mask);
        SCH_PROP(e, wide);
        SCH_PROP(e, bits64);
    }
};

namespace sch_test::mysql_family {

using schemata::Dialect;
using schemata::MySqlOptions;

/// Open a scratch database, or skip the test if this engine is unconfigured.
inline ScratchDatabase scratch(std::string_view prefix,
                               std::uint16_t    default_port,
                               const ConnectFn& connect) {
    auto options = server_options(prefix, default_port);
    if (!options) {
        SKIP(std::format("SCHEMATA_TEST_{}_USER not set", prefix));
    }
    return ScratchDatabase(*options, connect);
}

inline std::vector<std::byte> bytes_of(std::initializer_list<int> values) {
    std::vector<std::byte> out;
    out.reserve(values.size());
    for (const int v : values) {
        out.push_back(static_cast<std::byte>(v));
    }
    return out;
}

// ---------------------------------------------------------------------------

inline void connects(std::string_view p, std::uint16_t port, const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    CHECK(!db.server_version().empty());
    CHECK(db.is_alive());
    CHECK(s.name().starts_with(scratch_prefix));
}

inline void reports_expected_dialect(std::string_view p,
                                     std::uint16_t    port,
                                     const ConnectFn& c,
                                     Dialect          expected) {
    auto s = scratch(p, port, c);
    // Determined from the server version string, not from the linked client
    // library: this is the test that would catch trusting the link choice.
    CHECK(s.db().dialect() == expected);
}

inline void rejects_bad_credentials(std::string_view p,
                                    std::uint16_t    port,
                                    const ConnectFn& c) {
    auto options = server_options(p, port);
    if (!options) {
        SKIP(std::format("SCHEMATA_TEST_{}_USER not set", p));
    }
    options->user     = "definitely_not_a_real_user_xyz";
    options->password = "wrong";
    CHECK_THROWS_AS(c(*options), schemata::connection_error);
}

inline void round_trips_every_scalar_type(std::string_view p,
                                          std::uint16_t    port,
                                          const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE t (i BIGINT, d DOUBLE, s VARCHAR(64), b BLOB, f TINYINT(1))");

    auto ins = db.prepare("INSERT INTO t (i, d, s, b, f) VALUES (?, ?, ?, ?, ?)");
    CHECK_EQ(ins->parameter_count(), 5);

    const auto blob = bytes_of({0x00, 0x01, 0xFE, 0xFF});

    ins->bind(0, std::int64_t{-9007199254740993LL});
    ins->bind(1, 3.5);
    ins->bind(2, std::string_view{"hello"});
    ins->bind(3, std::span<const std::byte>{blob});
    ins->bind(4, true);
    CHECK(!ins->step());

    auto sel = db.prepare("SELECT i, d, s, b, f FROM t");
    CHECK(sel->step());
    CHECK_EQ(sel->get_int64(0), std::int64_t{-9007199254740993LL});
    CHECK_EQ(sel->get_double(1), 3.5);
    CHECK_EQ(sel->get_string(2), std::string("hello"));
    CHECK_EQ(sel->get_blob(3), blob);
    CHECK_EQ(sel->get_bool(4), true);
    CHECK(!sel->step());
}

inline void distinguishes_null_from_empty(std::string_view p,
                                          std::uint16_t    port,
                                          const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE t (a VARCHAR(32) NULL, b VARCHAR(32) NULL)");

    auto ins = db.prepare("INSERT INTO t (a, b) VALUES (?, ?)");
    ins->bind_null(0);
    ins->bind(1, std::string_view{""});
    CHECK(!ins->step());

    auto sel = db.prepare("SELECT a, b FROM t");
    CHECK(sel->step());
    CHECK(sel->is_null(0));
    CHECK(!sel->is_null(1));
    CHECK_EQ(sel->get_string(1), std::string(""));
}

inline void rebinding_over_a_null_sends_the_new_value(std::string_view p,
                                                     std::uint16_t    port,
                                                     const ConnectFn& c) {
    // libmysql tests *is_null before it looks at the buffer, so a NULL flag
    // left set from an earlier bind silently discards the value bound after
    // it. SQLite overwrites unconditionally, so getting this wrong makes the
    // two backends disagree on identical caller code -- which is exactly the
    // shape a reused prepared statement takes in a change tracker.
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE t (a BIGINT NULL, b VARCHAR(32) NULL, d DOUBLE NULL)");

    auto ins = db.prepare("INSERT INTO t (a, b, d) VALUES (?, ?, ?)");
    ins->bind_null(0);
    ins->bind_null(1);
    ins->bind_null(2);
    ins->bind(0, std::int64_t{42});
    ins->bind(1, std::string_view{"kept"});
    ins->bind(2, 1.5);
    CHECK(!ins->step());

    auto sel = db.prepare("SELECT a, b, d FROM t");
    CHECK(sel->step());
    CHECK(!sel->is_null(0));
    CHECK_EQ(sel->get_int64(0), std::int64_t{42});
    CHECK_EQ(sel->get_string(1), std::string("kept"));
    CHECK_EQ(sel->get_double(2), 1.5);
}

inline void an_unbound_parameter_is_null(std::string_view p,
                                         std::uint16_t    port,
                                         const ConnectFn& c) {
    // A zeroed MYSQL_BIND is not a NULL bind: buffer_type 0 is
    // MYSQL_TYPE_DECIMAL with a null buffer. SQLite defaults an unbound
    // parameter to NULL, so this is the other half of the same divergence.
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE t (a BIGINT NULL, b VARCHAR(32) NULL)");

    auto ins = db.prepare("INSERT INTO t (a, b) VALUES (?, ?)");
    ins->bind(0, std::int64_t{7});  // b deliberately left unbound
    CHECK(!ins->step());

    auto sel = db.prepare("SELECT a, b FROM t");
    CHECK(sel->step());
    CHECK_EQ(sel->get_int64(0), std::int64_t{7});
    CHECK(sel->is_null(1));
}

inline void booleans_round_trip_through_a_reused_statement(std::string_view p,
                                                           std::uint16_t    port,
                                                           const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE t (id INT, flag TINYINT(1) NOT NULL)");

    auto ins = db.prepare("INSERT INTO t (id, flag) VALUES (?, ?)");
    for (int i = 0; i < 2; ++i) {
        ins->reset();
        ins->bind(0, static_cast<std::int64_t>(i));
        ins->bind(1, i == 0);
        CHECK(!ins->step());
    }

    auto sel = db.prepare("SELECT flag FROM t ORDER BY id");
    CHECK(sel->step());
    CHECK_EQ(sel->get_int64(0), std::int64_t{1});
    CHECK(sel->step());
    CHECK_EQ(sel->get_int64(0), std::int64_t{0});
}

inline void a_null_number_reads_back_as_zero(std::string_view p,
                                             std::uint16_t    port,
                                             const ConnectFn& c) {
    // mysql_stmt_fetch leaves the buffer untouched for a NULL, so an
    // accessor that does not consult is_null hands back the previous row's
    // value. SQLite returns 0, and the materialiser will rely on that.
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE t (id INT, n BIGINT NULL, d DOUBLE NULL)");
    db.execute("INSERT INTO t (id, n, d) VALUES (1, 99, 9.5), (2, NULL, NULL)");

    auto sel = db.prepare("SELECT n, d FROM t ORDER BY id");
    CHECK(sel->step());
    CHECK_EQ(sel->get_int64(0), std::int64_t{99});
    CHECK(sel->step());
    CHECK(sel->is_null(0));
    CHECK_EQ(sel->get_int64(0), std::int64_t{0});
    CHECK_EQ(sel->get_double(1), 0.0);
}

inline void a_double_no_int64_can_hold_is_refused(std::string_view p,
                                                  std::uint16_t    port,
                                                  const ConnectFn& c) {
    // A DOUBLE arrives in the binary slot, and reading it as an integer cast
    // it there and then without asking whether it fit. Outside the int64
    // range that cast is undefined: 1e300 came back as an ordinary-looking
    // whole number nobody stored. The text path was given the same check when
    // a total past the range read as 0.
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE t (id INT PRIMARY KEY, d DOUBLE)");
    db.execute("INSERT INTO t (id, d) VALUES (1, 1e300), (2, 2.75)");

    auto sel = db.prepare("SELECT d AS measured FROM t WHERE id = 1");
    CHECK(sel->step());
    const auto as_an_integer = [&] { (void)sel->get_int64(0); };
    CHECK_THROWS_AS(as_an_integer(), schemata::query_error);

    // Named, so a log holds the column and what the server actually sent.
    try {
        as_an_integer();
        CHECK(false);
    } catch (const schemata::query_error& e) {
        const std::string_view said = e.what();
        CHECK(said.find("measured") != std::string_view::npos);
        CHECK(said.find("1e+300") != std::string_view::npos);
    }

    // A double the range does hold still reads, truncating towards zero as it
    // always has.
    auto small = db.prepare("SELECT d FROM t WHERE id = 2");
    CHECK(small->step());
    CHECK_EQ(small->get_int64(0), std::int64_t{2});

    // And the same through the reader a caller would write.
    const auto through_a_query = [&] {
        (void)schemata::rows_from_sql<std::int64_t>(db,
                                                    "SELECT d AS measured FROM t WHERE id = 1");
    };
    CHECK_THROWS_AS(through_a_query(), schemata::query_error);
}

inline void round_trips_a_long_string(std::string_view p,
                                      std::uint16_t    port,
                                      const ConnectFn& c) {
    // The truncation path: variable-length columns are bound with no buffer
    // so the first fetch reports the real length, and the value is then
    // re-fetched into a correctly sized buffer. A driver that skipped that
    // dance would silently truncate here.
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE t (s LONGTEXT)");

    const std::string long_value(100000, 'x');

    auto ins = db.prepare("INSERT INTO t (s) VALUES (?)");
    ins->bind(0, std::string_view{long_value});
    CHECK(!ins->step());

    auto sel = db.prepare("SELECT s FROM t");
    CHECK(sel->step());
    CHECK_EQ(sel->get_string(0).size(), long_value.size());
    CHECK_EQ(sel->get_string(0), long_value);
}

inline void round_trips_utf8mb4(std::string_view p,
                                std::uint16_t    port,
                                const ConnectFn& c) {
    // utf8mb4 rather than utf8: MySQL's "utf8" is a three-byte subset that
    // cannot hold anything outside the basic multilingual plane, so this
    // string would not survive the round trip under it.
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE t (s VARCHAR(64)) CHARACTER SET utf8mb4");

    const std::string value = "caf\xC3\xA9 \xF0\x9F\x8E\x89";  // "cafe" + party popper

    auto ins = db.prepare("INSERT INTO t (s) VALUES (?)");
    ins->bind(0, std::string_view{value});
    CHECK(!ins->step());

    auto sel = db.prepare("SELECT s FROM t");
    CHECK(sel->step());
    CHECK_EQ(sel->get_string(0), value);
}

inline void handles_binary_blob(std::string_view p,
                                std::uint16_t    port,
                                const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE t (b BLOB)");

    // Embedded NULs and high bytes: the case that breaks a driver treating
    // blobs as C strings.
    const auto blob = bytes_of({0x00, 0xFF, 0x00, 0x41, 0x00});

    auto ins = db.prepare("INSERT INTO t (b) VALUES (?)");
    ins->bind(0, std::span<const std::byte>{blob});
    CHECK(!ins->step());

    auto sel = db.prepare("SELECT b FROM t");
    CHECK(sel->step());
    CHECK_EQ(sel->get_blob(0).size(), std::size_t{5});
    CHECK_EQ(sel->get_blob(0), blob);
}

inline void iterates_multiple_rows(std::string_view p,
                                   std::uint16_t    port,
                                   const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE t (v INT, s VARCHAR(16))");
    db.execute("INSERT INTO t (v, s) VALUES (1, 'one'), (2, 'two'), (3, 'three')");

    auto         sel   = db.prepare("SELECT v, s FROM t ORDER BY v");
    std::int64_t total = 0;
    std::string  words;
    int          rows = 0;
    while (sel->step()) {
        total += sel->get_int64(0);
        words += sel->get_string(1);
        ++rows;
    }
    CHECK_EQ(rows, 3);
    CHECK_EQ(total, std::int64_t{6});
    CHECK_EQ(words, std::string("onetwothree"));
}

inline void reset_allows_reexecution(std::string_view p,
                                     std::uint16_t    port,
                                     const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE t (v INT)");

    auto ins = db.prepare("INSERT INTO t (v) VALUES (?)");
    for (std::int64_t i = 1; i <= 3; ++i) {
        ins->bind(0, i);
        CHECK(!ins->step());
        ins->reset();
    }

    auto sel = db.prepare("SELECT COUNT(*), SUM(v) FROM t");
    CHECK(sel->step());
    CHECK_EQ(sel->get_int64(0), std::int64_t{3});
    CHECK_EQ(sel->get_int64(1), std::int64_t{6});
}

inline void reports_column_names(std::string_view p,
                                 std::uint16_t    port,
                                 const ConnectFn& c) {
    auto  s    = scratch(p, port, c);
    auto  stmt = s.db().prepare("SELECT 1 AS alpha, 2 AS beta");
    CHECK_EQ(stmt->column_count(), 2);
    CHECK_EQ(stmt->column_name(0), std::string("alpha"));
    CHECK_EQ(stmt->column_name(1), std::string("beta"));
}

inline void reports_affected_rows_and_last_insert_id(std::string_view p,
                                                     std::uint16_t    port,
                                                     const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE t (id BIGINT AUTO_INCREMENT PRIMARY KEY, v INT)");

    db.execute("INSERT INTO t (v) VALUES (10)");
    CHECK_EQ(db.last_insert_id(), std::int64_t{1});
    CHECK_EQ(db.affected_rows(), std::int64_t{1});

    db.execute("INSERT INTO t (v) VALUES (20), (30)");
    CHECK_EQ(db.last_insert_id(), std::int64_t{2});
    CHECK_EQ(db.affected_rows(), std::int64_t{2});

    db.execute("UPDATE t SET v = v + 1");
    CHECK_EQ(db.affected_rows(), std::int64_t{3});
}

/// What last_insert_id() answers besides a generated key, pinned because
/// it is the C API's mysql_insert_id() and not the SQL LAST_INSERT_ID(): an
/// explicit value given to an AUTO_INCREMENT column is returned too, a table
/// without one answers 0, and so does any statement after that inserts
/// nothing.
inline void last_insert_id_after_an_explicit_key_or_no_auto_increment(std::string_view p,
                                                                      std::uint16_t    port,
                                                                      const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE lid_auto (id BIGINT AUTO_INCREMENT PRIMARY KEY, v INT)");
    db.execute("CREATE TABLE lid_plain (id BIGINT PRIMARY KEY, v INT)");

    db.execute("INSERT INTO lid_auto (id, v) VALUES (50, 1)");
    CHECK_EQ(db.last_insert_id(), std::int64_t{50});
    {
        auto stmt = db.prepare("INSERT INTO lid_auto (id, v) VALUES (?, ?)");
        stmt->bind(0, std::int64_t{60});
        stmt->bind(1, std::int64_t{1});
        (void)stmt->step();
    }
    CHECK_EQ(db.last_insert_id(), std::int64_t{60});
    db.execute("INSERT INTO lid_auto (v) VALUES (2)");
    CHECK_EQ(db.last_insert_id(), std::int64_t{61});

    db.execute("INSERT INTO lid_plain (id, v) VALUES (7, 1)");
    CHECK_EQ(db.last_insert_id(), std::int64_t{0});

    db.execute("INSERT INTO lid_auto (v) VALUES (3)");
    db.execute("UPDATE lid_plain SET v = 2");
    CHECK_EQ(db.last_insert_id(), std::int64_t{0});
}

inline void prepared_insert_reports_affected_rows(std::string_view p,
                                                  std::uint16_t    port,
                                                  const ConnectFn& c) {
    // Prepared statements report through mysql_stmt_affected_rows, which is
    // a different call from the connection-level one.
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE t (v INT)");

    auto ins = db.prepare("INSERT INTO t (v) VALUES (?)");
    ins->bind(0, std::int64_t{1});
    CHECK(!ins->step());
    CHECK_EQ(db.affected_rows(), std::int64_t{1});
}

// -- errors -----------------------------------------------------------------

inline void enum_values_read_back_exactly_as_stored(std::string_view p,
                                                    std::uint16_t    port,
                                                    const ConnectFn& c) {
    // `SnapshotColumn::allowed` is documented to report what the server
    // stores, and for two of these it did not. MySQL and MariaDB render an
    // ENUM's members into COLUMN_TYPE with some characters escaped and others
    // written as themselves, and the reader only undid the two it had been
    // told about.
    //
    // Measured on both servers rather than taken from a list of SQL escapes:
    // a backslash and a quote come back doubled, newline, carriage return and
    // NUL come back as two-character escapes, and everything else -- tab,
    // backspace, ctrl-Z included -- comes back as the byte itself. Undoing
    // a backslash-b as well would turn a member genuinely holding a backslash and a
    // 'b' into one holding a backspace.
    auto  s  = scratch(p, port, c);
    auto& db = s.db();

    const std::string BS(1, '\\');
    db.execute("CREATE TABLE t (v ENUM('a" + BS + "nb','c" + BS + "td','e" + BS +
               "rf','g" + BS + BS + "h','i''j','k" + BS + "0l','m" + BS + "Zn'))");

    const auto  snapshot = schemata::read_schema(db);
    const auto* table    = snapshot.find("t");
    CHECK(table != nullptr);
    if (table == nullptr) {
        return;
    }
    const auto* column = table->find_column("v");
    CHECK(column != nullptr);
    if (column == nullptr) {
        return;
    }

    const std::vector<std::string> want = {
        std::string("a") + '\n' + "b",
        std::string("c") + '\t' + "d",
        std::string("e") + '\r' + "f",
        std::string("g") + BS + "h",
        std::string("i") + '\'' + "j",
        std::string("k") + '\0' + "l",
        std::string("m") + '\x1a' + "n",
    };

    CHECK_EQ(column->allowed.size(), want.size());
    for (std::size_t i = 0; i < want.size() && i < column->allowed.size(); ++i) {
        CHECK_EQ(column->allowed[i], want[i]);
    }

    // The test that matters more than byte equality: every value the reader
    // reports is one the server will actually accept. A mis-decoded member is
    // a string the column rejects, which is how a scaffolded one_of() ends up
    // describing a column that cannot hold its own rows.
    for (const auto& value : column->allowed) {
        auto ins = db.prepare("INSERT INTO t (v) VALUES (?)");
        ins->bind(0, value);
        CHECK_NOTHROW((void)ins->step());
    }

    auto count = db.prepare("SELECT COUNT(*) FROM t");
    CHECK(count->step());
    CHECK_EQ(count->get_int64(0), static_cast<std::int64_t>(want.size()));
}

inline void a_blob_too_long_for_varbinary_is_promoted(std::string_view p,
                                                     std::uint16_t    port,
                                                     const ConnectFn& c) {
    // `max_length()` on a text column promoted to TEXT at 16384; on a blob
    // it promoted to nothing until 65536, so VARBINARY(65535) reached the
    // server. MariaDB refuses it ("Column length too big for column 'data'
    // (max = 65532); use BLOB or TEXT instead", 1074) and MySQL refuses the
    // row as too large (1118). There was no length at which the column
    // became a BLOB and no message saying so -- the schema simply could not
    // be applied, and Model::validate() passed it.
    //
    // 65535 is the number a caller writes, because it is `max_text_length`.
    auto  s  = scratch(p, port, c);
    auto& db = s.db();

    schemata::Model m;
    m.add<sample::Blobby>();

    CHECK_NOTHROW(schemata::ensure_schema(db, m));

    const auto  snapshot = schemata::read_schema(db);
    const auto* table    = snapshot.find("blobby");
    CHECK(table != nullptr);
    if (table == nullptr) {
        return;
    }
    const auto* data = table->find_column("data");
    CHECK(data != nullptr);
    if (data == nullptr) {
        return;
    }

    // Promoted, and read back as the unbounded spelling it now is.
    CHECK(data->type == schemata::ColumnType::blob);
    CHECK(!data->max_length.has_value());

    // It holds what it promised to hold.
    auto ins = db.prepare("INSERT INTO blobby (data) VALUES (?)");
    ins->bind(0, schemata::Blob(schemata::max_text_length, std::byte{0x41}));
    CHECK_NOTHROW((void)ins->step());

    auto size = db.prepare("SELECT LENGTH(data) FROM blobby");
    CHECK(size->step());
    CHECK_EQ(size->get_int64(0), static_cast<std::int64_t>(schemata::max_text_length));

    // And the pair converges: the model folds its declared length the same
    // way the reader folds the server, so a second run has nothing to say.
    schemata::DiffOptions again;
    again.ignore_fingerprint = true;
    CHECK(schemata::ensure_schema(db, m, again).diff.empty());
}

inline void a_negative_lock_timeout_means_the_same_on_both(std::string_view p,
                                                          std::uint16_t    port,
                                                          const ConnectFn& c) {
    // The value went straight to GET_LOCK, where the two servers read it in
    // opposite directions: MySQL waits for ever on a negative timeout and
    // MariaDB fails at once. A deploy that computes its timeout and lands
    // below zero would therefore hang on one engine and fail on the other,
    // and the message said "did not finish within -1s", which is nobody's
    // intent written back at them.
    //
    // Zero is the reading both engines share, and it is already the
    // documented shape for a deploy that would rather retry.
    auto  s  = scratch(p, port, c);
    auto& db = s.db();

    // A second connection to the same scratch database, holding the lock
    // ensure_schema() will want. The name is the library's own: the MD5 one,
    // or the SHA2 one on a server without MD5() (MySQL 9).
    auto        holder    = s.connect();
    std::string lock_name = "CONCAT('schemata_migrate_', MD5(IFNULL(DATABASE(), '')))";
    auto        take      = [&] {
        try {
            return holder->prepare(std::format("SELECT GET_LOCK({}, 0)", lock_name));
        } catch (const schemata::database_error& e) {
            if (e.native_code() != 1305) {
                throw;
            }
        }
        lock_name = "CONCAT('schemata_migrate_', LEFT(SHA2(IFNULL(DATABASE(), ''), 256), 32))";
        return holder->prepare(std::format("SELECT GET_LOCK({}, 0)", lock_name));
    }();
    CHECK(take->step());
    CHECK_EQ(take->get_int64(0), std::int64_t{1});

    schemata::Model m;
    m.add<sample::User>();

    schemata::DiffOptions blocked;
    blocked.lock_timeout_seconds = -1;

    const auto  started = std::chrono::steady_clock::now();
    std::string said;
    try {
        (void)schemata::ensure_schema(db, m, blocked);
    } catch (const schemata::error& e) {
        said = e.what();
    }
    const auto waited = std::chrono::steady_clock::now() - started;

    // It gave up rather than waiting for ever. Generous, because this is a
    // real server on a real machine -- the failing behaviour was an unbounded
    // wait, so any bound at all distinguishes them.
    CHECK(waited < std::chrono::seconds{5});

    CHECK(!said.empty());
    // And it says what it actually did, rather than quoting the value back.
    CHECK(said.find("within 0s") != std::string::npos);
    CHECK(said.find("-1s") == std::string::npos);

    auto release = holder->prepare(std::format("SELECT RELEASE_LOCK({})", lock_name));
    CHECK(release->step());

    // With the lock free again the same call goes through, so nothing above
    // broke the ordinary path.
    CHECK_NOTHROW((void)schemata::ensure_schema(db, m, blocked));
}

inline void maps_unique_violation(std::string_view p,
                                  std::uint16_t    port,
                                  const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE t (v INT UNIQUE)");
    db.execute("INSERT INTO t (v) VALUES (1)");
    CHECK_THROWS_AS(db.execute("INSERT INTO t (v) VALUES (1)"), schemata::unique_violation);
}

inline void maps_not_null_violation(std::string_view p,
                                    std::uint16_t    port,
                                    const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE t (v INT NOT NULL)");

    auto ins = db.prepare("INSERT INTO t (v) VALUES (?)");
    ins->bind_null(0);
    CHECK_THROWS_AS(ins->step(), schemata::not_null_violation);
}

inline void maps_foreign_key_violation(std::string_view p,
                                       std::uint16_t    port,
                                       const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE parent (id INT PRIMARY KEY) ENGINE=InnoDB");
    db.execute("CREATE TABLE child (id INT PRIMARY KEY, parent_id INT, "
               "FOREIGN KEY (parent_id) REFERENCES parent(id)) ENGINE=InnoDB");
    CHECK_THROWS_AS(db.execute("INSERT INTO child (id, parent_id) VALUES (1, 999)"),
                    schemata::foreign_key_violation);
}

inline void maps_syntax_error_as_query_error(std::string_view p,
                                             std::uint16_t    port,
                                             const ConnectFn& c) {
    auto s = scratch(p, port, c);
    CHECK_THROWS_AS(s.db().prepare("SELECT FROM WHERE"), schemata::query_error);
}

inline void maps_missing_table_as_query_error(std::string_view p,
                                              std::uint16_t    port,
                                              const ConnectFn& c) {
    auto s = scratch(p, port, c);
    CHECK_THROWS_AS(s.db().prepare("SELECT * FROM no_such_table"), schemata::query_error);
}

inline void error_carries_dialect_code_and_sqlstate(std::string_view p,
                                                    std::uint16_t    port,
                                                    const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE t (v INT UNIQUE)");
    db.execute("INSERT INTO t (v) VALUES (1)");
    try {
        db.execute("INSERT INTO t (v) VALUES (1)");
        CHECK(false);
    } catch (const schemata::database_error& e) {
        CHECK(e.dialect() == db.dialect());
        CHECK_EQ(e.native_code(), 1062);  // ER_DUP_ENTRY
        // Unlike SQLite, the MySQL family does supply a SQLSTATE.
        CHECK_EQ(e.sqlstate().size(), std::size_t{5});
        CHECK_EQ(e.sqlstate(), std::string("23000"));
    }
}

// -- transactions -----------------------------------------------------------

inline void commit_persists(std::string_view p, std::uint16_t port, const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE t (v INT) ENGINE=InnoDB");

    db.begin();
    db.execute("INSERT INTO t (v) VALUES (1)");
    db.commit();

    auto sel = db.prepare("SELECT COUNT(*) FROM t");
    CHECK(sel->step());
    CHECK_EQ(sel->get_int64(0), std::int64_t{1});
}

inline void rollback_discards(std::string_view p, std::uint16_t port, const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE t (v INT) ENGINE=InnoDB");

    db.begin();
    db.execute("INSERT INTO t (v) VALUES (1)");
    db.rollback();

    auto sel = db.prepare("SELECT COUNT(*) FROM t");
    CHECK(sel->step());
    CHECK_EQ(sel->get_int64(0), std::int64_t{0});
}

inline void savepoints_nest(std::string_view p, std::uint16_t port, const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE t (v INT) ENGINE=InnoDB");

    db.begin();
    db.execute("INSERT INTO t (v) VALUES (1)");

    db.savepoint("sp1");
    db.execute("INSERT INTO t (v) VALUES (2)");
    db.rollback_to("sp1");
    db.release_savepoint("sp1");

    db.commit();

    auto sel = db.prepare("SELECT COUNT(*) FROM t");
    CHECK(sel->step());
    CHECK_EQ(sel->get_int64(0), std::int64_t{1});
}

inline void ddl_causes_implicit_commit(std::string_view p,
                                       std::uint16_t    port,
                                       const ConnectFn& c) {
    // Pinning the constraint that shapes the whole Migrator design: DDL in
    // the MySQL family commits the open transaction, so a rollback after it
    // cannot undo the preceding insert.
    //
    // The connection now says so at the DDL itself rather than letting the
    // rollback quietly undo nothing: the server's status flag on the DDL's own
    // OK packet shows the transaction gone.
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE t (v INT) ENGINE=InnoDB");

    db.begin();
    db.execute("INSERT INTO t (v) VALUES (1)");
    CHECK_THROWS_AS(db.execute("CREATE TABLE other (v INT)"),  // implicit commit here
                    schemata::query_error);
    CHECK_NOTHROW(db.rollback());
    CHECK(!db.in_transaction());

    auto sel = db.prepare("SELECT COUNT(*) FROM t");
    CHECK(sel->step());
    CHECK_EQ(sel->get_int64(0), std::int64_t{1});
}

inline void enum_backslash_is_unescaped_when_read(std::string_view p, std::uint16_t port,
                                                  const ConnectFn& c) {
    // These engines treat a backslash as an escape inside a string literal
    // and render a stored one doubled in information_schema, so reading the
    // declared type verbatim reported two characters where the column has
    // one. SnapshotColumn::allowed is public API, so that was a wrong answer
    // rather than an inconvenience.
    //
    // Schemata refuses to declare such a value itself -- the engines disagree
    // about escaping, so validate() rejects it -- which is exactly why this
    // goes in as raw DDL. Reading a schema it did not write is the case the
    // reader exists for.
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE t (kind ENUM('plain', 'a\\\\b') NOT NULL) ENGINE=InnoDB");

    const auto snapshot = schemata::read_schema(db);
    const auto* table   = snapshot.find("t");
    CHECK(table != nullptr);

    const auto* kind = table->find_column("kind");
    CHECK(kind != nullptr);
    CHECK_EQ(kind->allowed.size(), std::size_t{2});
    CHECK_EQ(kind->allowed.front(), std::string("plain"));

    // One backslash, as stored -- not the two the server spells it with.
    const auto expected = "a" + std::string(1, '\\') + "b";
    CHECK_EQ(kind->allowed.back(), expected);
    CHECK_EQ(kind->allowed.back().size(), std::size_t{3});
}

inline void concurrent_ensure_schema_does_not_collide(std::string_view p, std::uint16_t port,
                                                      const ConnectFn& c) {
    // migrate() has always taken an advisory lock, and the header explains at
    // length why: two replicas starting together both read the same schema,
    // both compute the same work, and both do it. ensure_schema took nothing,
    // while being documented as cheap enough to leave on in production --
    // which is exactly the configuration that runs it on every replica at
    // once. Two of three replicas threw a raw "Table already exists".
    auto s = scratch(p, port, c);

    schemata::Model model;
    model.add<sample::User>().add<sample::Post>();

    std::atomic<int>         failures{0};
    std::vector<std::thread> threads;
    threads.reserve(4);

    for (int i = 0; i < 4; ++i) {
        threads.emplace_back([&] {
            try {
                // A connection each, as separate replicas would have.
                auto db = s.connect();
                schemata::DiffOptions options;
                options.ignore_fingerprint = true;  // every one really looks
                schemata::ensure_schema(*db, model, options);
            } catch (const std::exception&) {
                ++failures;
            }
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }

    CHECK_EQ(failures.load(), 0);

    // And the end state is the one the model asked for, once.
    auto& db = s.db();
    CHECK(schemata::verify_schema(db, model).empty());
}

inline void find_reaches_an_unsigned_key_above_the_signed_range(std::string_view p,
                                                                std::uint16_t    port,
                                                                const ConnectFn& c) {
    // find() converted every integral key through int64 before its guard saw
    // it, so 2^63 + 5 -- a perfectly good BIGINT UNSIGNED, and a row that was
    // really there -- was judged as the negative number it wrapped to and
    // refused as not fitting its own column. where() kept the type, and found
    // the row. A uint64 key in the top half of its range could not be fetched
    // by find() at all.
    auto  s  = scratch(p, port, c);
    auto& db = s.db();

    schemata::Model model;
    model.add<UnsignedKeyed>();
    schemata::ensure_schema(db, model);
    schemata::Context ctx(db, model);

    const std::uint64_t big = (std::uint64_t{1} << 63) + 5;
    UnsignedKeyed       row;
    row.id    = big;
    row.label = "big-row";
    ctx.add(row);
    CHECK_EQ(ctx.save_changes(), std::size_t{1});

    const auto by_where =
        ctx.query<UnsignedKeyed>().where(schemata::col(&UnsignedKeyed::id) == big).first();
    CHECK(by_where.has_value());

    const auto by_find = ctx.find<UnsignedKeyed>(big);
    CHECK(by_find.has_value());
    if (by_find.has_value()) {
        CHECK_EQ(by_find->id, big);
        CHECK_EQ(by_find->label, std::string("big-row"));
    }

    // The top of the range is a valid key too, and simply not there.
    CHECK(!ctx.find<UnsignedKeyed>(std::numeric_limits<std::uint64_t>::max()).has_value());
}

// ---------------------------------------------------------------------------
// When the server and the connection's count disagree about the transaction
// ---------------------------------------------------------------------------

inline sample::User transaction_user(std::string_view email) {
    sample::User u;
    u.email        = std::string(email);
    u.display_name = "Someone";
    u.created_at   = schemata::timestamp{std::chrono::microseconds{1'700'000'000'000'000LL}};
    return u;
}

inline std::int64_t count_rows(schemata::driver::Connection& db, std::string_view table) {
    auto stmt = db.prepare(std::format("SELECT COUNT(*) FROM {}", table));
    CHECK(stmt->step());
    return stmt->get_int64(0);
}

/// Whether this session has a transaction open, asked of the server.
///
/// Not through `information_schema.innodb_trx`. InnoDB fills that from a
/// cache it refreshes only when nobody has read it in the last tenth of a
/// second, so on a server where anybody else is watching transactions it goes
/// on describing one for a while after it has ended -- and on a loaded server
/// it is read constantly. Each server can answer for its own session without
/// a cache: MariaDB in `@@in_transaction`, MySQL in the performance schema's
/// current transaction event for this thread.
inline bool server_has_a_transaction(schemata::driver::Connection& db) {
    auto stmt = db.prepare(db.dialect() == Dialect::mariadb
                               ? "SELECT @@in_transaction"
                               : "SELECT COUNT(*) FROM performance_schema.events_transactions_current "
                                 "WHERE THREAD_ID = PS_CURRENT_THREAD_ID() AND STATE = 'ACTIVE'");
    CHECK(stmt->step());
    return stmt->get_int64(0) != 0;
}

inline void a_lock_wait_timeout_does_not_abandon_the_transaction(std::string_view p,
                                                                 std::uint16_t    port,
                                                                 const ConnectFn& c) {
    // With the default innodb_rollback_on_timeout=0, a lock-wait timeout rolls
    // back the statement and nothing else. It was recorded as ending the
    // transaction, so the rollback that followed sent nothing, the server
    // kept the transaction open with the insert before the timeout in it, and
    // the retry's START TRANSACTION committed that orphan before inserting
    // the row again.
    auto  s     = scratch(p, port, c);
    auto& db    = s.db();
    auto  other = s.connect();

    schemata::Model model;
    model.add<sample::User>().add<sample::Post>();
    schemata::Context ctx(db, model);
    ctx.ensure_schema();
    db.execute("SET SESSION innodb_lock_wait_timeout = 1");

    // The question below has to be able to say yes, or its no proves nothing.
    db.begin();
    CHECK(server_has_a_transaction(db));
    db.rollback();
    CHECK(!server_has_a_transaction(db));

    auto held = transaction_user("held@example.com");
    ctx.add(held);
    CHECK_EQ(ctx.save_changes(), std::size_t{1});

    other->begin();
    other->execute(std::format("UPDATE users SET display_name = 'other' WHERE id = {}", held.id));

    auto fresh = transaction_user("fresh@example.com");
    ctx.add(fresh);
    held.display_name = "mine";
    CHECK_THROWS_AS(ctx.save_changes(), schemata::query_error);

    // Closed on the server, not merely forgotten by the connection.
    CHECK(!db.in_transaction());
    CHECK(!server_has_a_transaction(db));
    other->rollback();

    auto reader = s.connect();
    CHECK_EQ(count_rows(*reader, "users"), std::int64_t{1});

    CHECK_EQ(ctx.save_changes(), std::size_t{2});
    CHECK_EQ(count_rows(*reader, "users"), std::int64_t{2});
}

inline void a_lock_wait_timeout_caught_inside_a_scope_can_be_retried(std::string_view p,
                                                                     std::uint16_t    port,
                                                                     const ConnectFn& c) {
    // The other half of the same mistake. Catching the timeout and retrying
    // the statement is valid on this server setting -- the transaction and
    // everything in it are still there -- and the commit afterwards was
    // refused with a message saying the work had not survived, while the
    // server still held it for an unrelated save to commit later.
    auto  s     = scratch(p, port, c);
    auto& db    = s.db();
    auto  other = s.connect();

    schemata::Model model;
    model.add<sample::User>().add<sample::Post>();
    schemata::Context ctx(db, model);
    ctx.ensure_schema();
    db.execute("SET SESSION innodb_lock_wait_timeout = 1");

    auto held = transaction_user("held@example.com");
    ctx.add(held);
    CHECK_EQ(ctx.save_changes(), std::size_t{1});

    auto fresh = transaction_user("scoped@example.com");
    {
        auto scope = ctx.begin();
        ctx.add(fresh);
        CHECK_EQ(ctx.save_changes(), std::size_t{1});

        other->begin();
        other->execute(
            std::format("UPDATE users SET display_name = 'other' WHERE id = {}", held.id));

        held.display_name = "mine";
        CHECK_THROWS_AS(ctx.save_changes(), schemata::query_error);
        CHECK(db.in_transaction());
        other->rollback();

        CHECK_EQ(ctx.save_changes(), std::size_t{1});
        CHECK_NOTHROW(scope.commit());
    }

    auto reader = s.connect();
    CHECK_EQ(count_rows(*reader, "users"), std::int64_t{2});
    CHECK_EQ(*ctx.find<sample::User>(held.id)->display_name, std::string("mine"));
    CHECK_EQ(ctx.save_changes(), std::size_t{0});
}

inline void a_lock_wait_timeout_is_a_lock_timeout(std::string_view p,
                                                  std::uint16_t    port,
                                                  const ConnectFn& c) {
    // A lock wait that gave up is the one failure retrying can cure, and it
    // arrived as a plain query_error that only its native code told apart
    // from a syntax error. The type says why the statement failed and changes
    // nothing about the transaction around it, which under the default
    // innodb_rollback_on_timeout=0 is still open.
    auto  s     = scratch(p, port, c);
    auto& db    = s.db();
    auto  other = s.connect();
    db.execute("CREATE TABLE t (id INT PRIMARY KEY, v INT)");
    db.execute("INSERT INTO t (id, v) VALUES (1, 0)");
    db.execute("SET SESSION innodb_lock_wait_timeout = 1");

    other->begin();
    other->execute("UPDATE t SET v = 1 WHERE id = 1");

    db.begin();
    CHECK_THROWS_AS(db.execute("UPDATE t SET v = 2 WHERE id = 1"), schemata::lock_timeout);
    CHECK(db.in_transaction());
    CHECK(db.transaction_loss() == schemata::driver::Connection::TransactionLoss::none);

    // Still a query_error, for a handler written before it had a name.
    CHECK_THROWS_AS(db.execute("UPDATE t SET v = 2 WHERE id = 1"), schemata::query_error);

    other->rollback();
    db.execute("UPDATE t SET v = 2 WHERE id = 1");
    db.commit();

    auto stmt = other->prepare("SELECT v FROM t WHERE id = 1");
    CHECK(stmt->step());
    CHECK_EQ(stmt->get_int64(0), std::int64_t{2});
}

/// InnoDB's deadlock victim raises `deadlock`: a query_error still, with its
/// 1213, its whole transaction rolled back and said so, and retryable -- and
/// the other transaction goes on.
inline void a_deadlock_is_a_deadlock(std::string_view p, std::uint16_t port,
                                     const ConnectFn& c) {
    auto  s     = scratch(p, port, c);
    auto& db    = s.db();
    auto  other = s.connect();
    db.execute("CREATE TABLE crossed (id INT PRIMARY KEY, v INT NOT NULL) ENGINE=InnoDB");
    std::string seed = "INSERT INTO crossed (id, v) VALUES (1, 0)";
    for (int id = 2; id <= 40; ++id) {
        seed += std::format(", ({}, 0)", id);
    }
    db.execute(seed);
    db.execute("SET SESSION innodb_lock_wait_timeout = 30");
    other->execute("SET SESSION innodb_lock_wait_timeout = 30");

    db.begin();
    db.execute("UPDATE crossed SET v = v + 1 WHERE id = 1");
    // The other transaction holds far more, so InnoDB picks this one.
    other->begin();
    other->execute("UPDATE crossed SET v = v + 10 WHERE id >= 2");
    bool went_on = false;
    std::thread waiter([&] {
        try {
            other->execute("UPDATE crossed SET v = v + 10 WHERE id = 1");
            went_on = true;
        } catch (...) {
        }
    });
    std::this_thread::sleep_for(std::chrono::milliseconds{500});

    // Recorded rather than checked here: a failed CHECK throws, and leaving
    // with the thread still joinable would end the suite.
    std::optional<schemata::deadlock> caught;
    bool                              as_query_error = false;
    try {
        db.execute("UPDATE crossed SET v = v + 1 WHERE id = 2");
    } catch (const schemata::deadlock& e) {
        caught = e;
        try {
            throw;
        } catch (const schemata::query_error&) {
            as_query_error = true;
        }
    } catch (...) {
    }
    waiter.join();
    other->commit();

    CHECK(caught.has_value());
    CHECK(as_query_error);
    if (caught) {
        CHECK_EQ(caught->native_code(), 1213);
        CHECK_EQ(caught->sqlstate(), std::string("40001"));
        CHECK(caught->retryable());
        const schemata::database_error& base = *caught;
        CHECK(base.retryable());
    }
    CHECK(db.transaction_loss() == schemata::driver::Connection::TransactionLoss::rolled_back);
    CHECK_THROWS_AS(db.execute("SELECT 1"), schemata::query_build_error);
    db.rollback();

    // The other went on, and the victim's work is gone.
    CHECK(went_on);
    const auto value_of = [&](int id) {
        auto stmt = db.prepare(std::format("SELECT v FROM crossed WHERE id = {}", id));
        return stmt->step() ? stmt->get_int64(0) : -1;
    };
    CHECK_EQ(value_of(1), std::int64_t{10});
    CHECK_EQ(value_of(2), std::int64_t{10});

    // Nothing else is retryable: a statement the server refused outright.
    try {
        db.execute("SELECT no_such_column FROM crossed");
        CHECK(false);
    } catch (const schemata::database_error& e) {
        CHECK(!e.retryable());
    }
    // A lock wait that gave up is.
    other->begin();
    other->execute("UPDATE crossed SET v = 0 WHERE id = 1");
    db.execute("SET SESSION innodb_lock_wait_timeout = 1");
    try {
        db.execute("UPDATE crossed SET v = 5 WHERE id = 1");
        CHECK(false);
    } catch (const schemata::database_error& e) {
        CHECK(e.retryable());
    }
    other->rollback();
}

inline void a_deadlock_victim_does_not_carry_on_outside_its_transaction(std::string_view p,
                                                                        std::uint16_t    port,
                                                                        const ConnectFn& c) {
    // InnoDB resolves a deadlock by rolling one session's whole transaction
    // back. The batch shape that skips a refused row and carries on then kept
    // routing saves into save_within(), each statement committed on its own,
    // and the Scope's rollback put all of it back as pending -- so the retry
    // wrote every one of those rows twice.
    auto  s     = scratch(p, port, c);
    auto& db    = s.db();
    auto  other = s.connect();

    schemata::Model model;
    model.add<sample::User>().add<sample::Post>();
    schemata::Context ctx(db, model);
    ctx.ensure_schema();

    db.execute("CREATE TABLE contended (id INT PRIMARY KEY, v INT NOT NULL) ENGINE=InnoDB");
    std::string seed = "INSERT INTO contended (id, v) VALUES (1, 0)";
    for (int id = 2; id <= 60; ++id) {
        seed += std::format(", ({}, 0)", id);
    }
    db.execute(seed);
    db.execute("SET SESSION innodb_lock_wait_timeout = 30");
    other->execute("SET SESSION innodb_lock_wait_timeout = 30");

    auto before = transaction_user("before@example.com");
    auto after  = transaction_user("after@example.com");
    {
        auto scope = ctx.begin();
        ctx.add(before);
        CHECK_EQ(ctx.save_changes(), std::size_t{1});
        (void)ctx.execute_sql("UPDATE contended SET v = v + 1 WHERE id = 1");

        // The other session does far more work, so this one is the victim.
        other->begin();
        other->execute("UPDATE contended SET v = v + 1 WHERE id >= 2");
        std::thread blocker([&] {
            try {
                other->execute("UPDATE contended SET v = v + 1 WHERE id = 1");
            } catch (...) {
            }
        });
        std::this_thread::sleep_for(std::chrono::milliseconds{500});

        // Recorded rather than checked here: a failed CHECK throws, and
        // leaving with the thread still joinable would terminate the suite.
        bool victim = false;
        try {
            (void)ctx.execute_sql("UPDATE contended SET v = v + 1 WHERE id = 2");
        } catch (const schemata::query_error&) {
            victim = true;
        }
        blocker.join();
        other->rollback();
        CHECK(victim);

        ctx.add(after);
        CHECK_THROWS_AS(ctx.save_changes(), schemata::query_build_error);
        CHECK_THROWS_AS(scope.commit(), schemata::query_build_error);
    }

    CHECK_EQ(count_rows(db, "users"), std::int64_t{0});
    CHECK_EQ(ctx.save_changes(), std::size_t{2});
    CHECK_EQ(count_rows(db, "users"), std::int64_t{2});
}

inline void ddl_through_execute_sql_inside_a_scope_is_reported(std::string_view p,
                                                               std::uint16_t    port,
                                                               const ConnectFn& c) {
    // Item 2 refused ensure_schema() and migrate() inside a transaction, and
    // the Context's own raw forwarder walked straight past: DDL through it
    // committed the transaction implicitly, the Scope's rollback put the
    // committed insert back as pending, and the retry wrote it twice.
    auto  s  = scratch(p, port, c);
    auto& db = s.db();

    schemata::Model model;
    model.add<sample::User>().add<sample::Post>();
    schemata::Context ctx(db, model);
    ctx.ensure_schema();

    auto u = transaction_user("ddl@example.com");
    {
        auto scope = ctx.begin();
        ctx.add(u);
        CHECK_EQ(ctx.save_changes(), std::size_t{1});

        try {
            (void)ctx.execute_sql("CREATE INDEX IX_scratch_display ON users (display_name)");
            CHECK(false);
        } catch (const schemata::query_error& e) {
            CHECK(std::string_view(e.what()).find("ended the transaction") !=
                  std::string_view::npos);
        }
    }

    // The DDL committed the insert, and the Scope did not pretend otherwise.
    CHECK_EQ(count_rows(db, "users"), std::int64_t{1});
    CHECK_THROWS_AS(ctx.save_changes(), schemata::query_build_error);
    ctx.tracker().commit_within();
    CHECK_EQ(ctx.save_changes(), std::size_t{0});
    CHECK_EQ(count_rows(db, "users"), std::int64_t{1});

    // DDL that does not commit is left alone.
    {
        auto scope = ctx.begin();
        CHECK_NOTHROW(ctx.execute_sql("CREATE TEMPORARY TABLE scratch_tmp (v INT)"));
        scope.rollback();
    }
}

} // namespace sch_test::mysql_family

// ---------------------------------------------------------------------------
// Round 3: what the servers fold, pad and cap that the library did not
// ---------------------------------------------------------------------------

namespace sch_test::mysql_family {

/// A table named with a non-ASCII capital, which a folding server stores
/// lower-cased by a rule the library does not implement.
struct FoldedUpper {
    std::int64_t id = 0;
};

/// Non-ASCII, but only lower-case: the server's fold leaves it as it is.
struct FoldedLower {
    std::int64_t id = 0;
};

/// An ASCII capital beside a non-ASCII small letter: the ASCII fold is the
/// whole of what the server does to it.
struct FoldedMixed {
    std::int64_t id = 0;
};

/// A text and a blob column either side of every size-variant boundary.
struct LongLengths {
    std::int64_t   id = 0;
    std::string    t16384;
    std::string    t65535;
    std::string    t65536;
    std::string    t70000;
    std::string    t16777215;
    std::string    t16777216;
    std::string    tmax;
    schemata::Blob b65533;
    schemata::Blob b65535;
    schemata::Blob b65536;
    schemata::Blob b16777215;
    schemata::Blob b16777216;
    schemata::Blob bmax;
};

/// A UUID as a unique `BINARY(16)`, and one as the primary key.
struct BinaryUuid {
    std::int64_t   id = 0;
    schemata::Blob uuid;
};

struct BinaryKey {
    schemata::Blob id;
    std::string    v;
};

} // namespace sch_test::mysql_family

template <>
struct schemata::Entity<sch_test::mysql_family::FoldedUpper> {
    static void describe(EntityBuilder<sch_test::mysql_family::FoldedUpper>& e) {
        e.table("\xC3\x84rger");
        SCH_KEY(e, id).identity();
    }
};

template <>
struct schemata::Entity<sch_test::mysql_family::FoldedLower> {
    static void describe(EntityBuilder<sch_test::mysql_family::FoldedLower>& e) {
        e.table("\xC3\xA4rger");
        SCH_KEY(e, id).identity();
    }
};

template <>
struct schemata::Entity<sch_test::mysql_family::FoldedMixed> {
    static void describe(EntityBuilder<sch_test::mysql_family::FoldedMixed>& e) {
        e.table("Br\xC3\xBC" "cke");
        SCH_KEY(e, id).identity();
    }
};

template <>
struct schemata::Entity<sch_test::mysql_family::LongLengths> {
    static void describe(EntityBuilder<sch_test::mysql_family::LongLengths>& e) {
        e.table("long_lengths");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, t16384).max_length(16384);
        SCH_PROP(e, t65535).max_length(65535);
        SCH_PROP(e, t65536).max_length(65536);
        SCH_PROP(e, t70000).max_length(70000);
        SCH_PROP(e, t16777215).max_length(16777215);
        SCH_PROP(e, t16777216).max_length(16777216);
        SCH_PROP(e, tmax).max_length(schemata::max_declarable_length);
        SCH_PROP(e, b65533).max_length(65533);
        SCH_PROP(e, b65535).max_length(65535);
        SCH_PROP(e, b65536).max_length(65536);
        SCH_PROP(e, b16777215).max_length(16777215);
        SCH_PROP(e, b16777216).max_length(16777216);
        SCH_PROP(e, bmax).max_length(schemata::max_declarable_length);
    }
};

template <>
struct schemata::Entity<sch_test::mysql_family::BinaryUuid> {
    static void describe(EntityBuilder<sch_test::mysql_family::BinaryUuid>& e) {
        e.table("bin_uuid");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, uuid).max_length(16).fixed_length().unique();
    }
};

template <>
struct schemata::Entity<sch_test::mysql_family::BinaryKey> {
    static void describe(EntityBuilder<sch_test::mysql_family::BinaryKey>& e) {
        e.table("bin_key");
        SCH_KEY(e, id).max_length(16).fixed_length();
        SCH_PROP(e, v).max_length(20);
    }
};

namespace sch_test::mysql_family {

inline void a_table_name_the_server_folds_past_ascii_is_refused(std::string_view p,
                                                               std::uint16_t    port,
                                                               const ConnectFn& c) {
    // A folding server stored `Ärger` as `ärger`, and the snapshot folded
    // A-Z only, so the table it had just built read as missing: drift on the
    // first verify, and a CREATE TABLE refused as "already exists" on every
    // run after. The server's fold is the only authority on its fold, so the
    // name is put to it before anything is built -- and refused, naming the
    // table, when the server would store it under a name the library cannot
    // find again.
    auto  s  = scratch(p, port, c);
    auto& db = s.db();

    std::int64_t folds = 0;
    {
        auto stmt = db.prepare("SELECT @@lower_case_table_names");
        CHECK(stmt->step());
        folds = stmt->get_int64(0);
    }
    if (folds == 0) {
        SKIP("this server keeps table names as written, so nothing is folded");
    }

    schemata::Model upper;
    upper.add<FoldedUpper>();

    std::string said;
    try {
        (void)schemata::verify_schema(db, upper);
    } catch (const schemata::schema_error& e) {
        said = e.what();
    }
    CHECK(said.find("\xC3\x84rger") != std::string::npos);
    CHECK_THROWS_AS(schemata::ensure_schema(db, upper), schemata::schema_error);

    // Refused before anything was built.
    CHECK(schemata::read_schema(db).tables.empty());

    // A non-ASCII name the server leaves alone, and one it folds only in its
    // ASCII letters, are the library's to find, and converge.
    schemata::Model fine;
    fine.add<FoldedLower>().add<FoldedMixed>();
    CHECK_NOTHROW(schemata::ensure_schema(db, fine));
    CHECK(schemata::verify_schema(db, fine).empty());

    schemata::DiffOptions again;
    again.ignore_fingerprint = true;
    CHECK(schemata::ensure_schema(db, fine, again).diff.empty());
}

inline void every_long_text_and_blob_length_converges(std::string_view p,
                                                      std::uint16_t    port,
                                                      const ConnectFn& c) {
    // The server keeps a size variant, not the length that chose it, and the
    // reader reports MEDIUMTEXT and LONGTEXT at those variants' ceilings.
    // Above 65535 only a text length of exactly 16777215 compared equal, and
    // no blob length past 16777215 did -- the rest proposed a destructive
    // MODIFY to the type the column already had, on every run.
    auto  s  = scratch(p, port, c);
    auto& db = s.db();

    schemata::Model m;
    m.add<LongLengths>();

    CHECK_NOTHROW(schemata::ensure_schema(db, m));

    const auto drift = schemata::verify_schema(db, m);
    if (!drift.empty()) {
        ::sch_test::fail(__FILE__, __LINE__,
                         "expected every length to converge, got:\n" + drift.report());
    }

    schemata::DiffOptions again;
    again.ignore_fingerprint = true;
    CHECK(schemata::ensure_schema(db, m, again).diff.empty());
}

inline void an_index_over_a_fixed_binary_column_is_built(std::string_view p,
                                                         std::uint16_t    port,
                                                         const ConnectFn& c) {
    // A UUID stored as BINARY(16), unique or as the key. Both servers index
    // it without a murmur; validate() refused both, saying the column had no
    // declared length when it declared sixteen bytes.
    auto  s  = scratch(p, port, c);
    auto& db = s.db();

    schemata::Model m;
    m.add<BinaryUuid>().add<BinaryKey>();
    CHECK(m.validate(db.dialect()).empty());

    CHECK_NOTHROW(schemata::ensure_schema(db, m));
    CHECK(schemata::verify_schema(db, m).empty());

    schemata::DiffOptions again;
    again.ignore_fingerprint = true;
    CHECK(schemata::ensure_schema(db, m, again).diff.empty());

    // And the indexes do their jobs.
    {
        auto ins = db.prepare("INSERT INTO bin_uuid (uuid) VALUES (?)");
        ins->bind(0, schemata::Blob(16, std::byte{0x01}));
        CHECK_NOTHROW((void)ins->step());
    }
    {
        auto ins = db.prepare("INSERT INTO bin_uuid (uuid) VALUES (?)");
        ins->bind(0, schemata::Blob(16, std::byte{0x01}));
        CHECK_THROWS_AS((void)ins->step(), schemata::constraint_violation);
    }
    {
        auto ins = db.prepare("INSERT INTO bin_key (id, v) VALUES (?, 'k')");
        ins->bind(0, schemata::Blob(16, std::byte{0x02}));
        CHECK_NOTHROW((void)ins->step());
    }
}

inline void a_history_table_from_before_bytewise_ids_is_upgraded(std::string_view p,
                                                                std::uint16_t    port,
                                                                const ConnectFn& c) {
    // The history key took the database collation, so ids the collation
    // equates -- an accent on MySQL, a trailing space on MariaDB -- were one
    // row, and the second insert failed with 1062 after its DDL committed.
    // New tables key on bytes; one an earlier release made has to be brought
    // up to that, without losing what it already records.
    auto  s  = scratch(p, port, c);
    auto& db = s.db();

    CHECK_NOTHROW(schemata::migrate(
        db, {schemata::Migration{"0001_cafe", "", {"CREATE TABLE m_plain (id INT PRIMARY KEY)"}}}));

    // Put the key back the way earlier releases made it.
    db.execute("ALTER TABLE __schemata_migrations MODIFY id VARCHAR(190) NOT NULL");

    const std::vector<schemata::Migration> list{
        schemata::Migration{"0001_cafe", "", {"CREATE TABLE m_plain (id INT PRIMARY KEY)"}},
        schemata::Migration{"0001_caf\xC3\xA9", "",
                            {"CREATE TABLE m_accented (id INT PRIMARY KEY)"}},
        schemata::Migration{"0003_x", "", {"CREATE TABLE m_x1 (id INT PRIMARY KEY)"}},
        schemata::Migration{"0003_x ", "", {"CREATE TABLE m_x2 (id INT PRIMARY KEY)"}}};

    schemata::MigrateResult result;
    CHECK_NOTHROW(result = schemata::migrate(db, list));
    CHECK_EQ(result.applied.size(), std::size_t{3});

    {
        auto stmt = db.prepare("SELECT DATA_TYPE FROM information_schema.COLUMNS "
                               "WHERE TABLE_SCHEMA = DATABASE() "
                               "AND TABLE_NAME = '__schemata_migrations' "
                               "AND COLUMN_NAME = 'id'");
        CHECK(stmt->step());
        CHECK_EQ(stmt->get_string(0), std::string("varbinary"));
    }

    // What was recorded before the upgrade is still read, and still counts.
    const auto history = schemata::applied_migrations(db);
    CHECK_EQ(history.size(), std::size_t{4});
    bool kept = false;
    for (const auto& record : history) {
        kept = kept || record.id == "0001_cafe";
    }
    CHECK(kept);

    // A second run finds nothing, and upgrades nothing a second time.
    CHECK(schemata::migrate(db, list).applied.empty());
}

inline void a_literal_default_is_read_as_sql_on_both_servers(std::string_view p,
                                                             std::uint16_t    port,
                                                             const ConnectFn& c) {
    // MySQL reports a column default as the value it holds and MariaDB as the
    // SQL it was written as, so `DEFAULT 'new'` read back as `new` on one
    // server and `'new'` on the other. A model declaring the default it wanted
    // therefore drifted for ever on MySQL -- the same MODIFY proposed on every
    // run -- and a scaffold could not tell the bare text from an expression
    // like uuid(), so it wrote a default no member started at.
    auto  s  = scratch(p, port, c);
    auto& db = s.db();

    db.execute("CREATE TABLE defaults_read ("
               "  id INT NOT NULL PRIMARY KEY,"
               "  label VARCHAR(20) NOT NULL DEFAULT 'new',"
               "  quoted VARCHAR(20) NOT NULL DEFAULT 'it''s',"
               "  computed VARCHAR(40) NOT NULL DEFAULT (uuid()),"
               "  counted INT NOT NULL DEFAULT 5)");

    const auto  snapshot = schemata::read_schema(db);
    const auto* table    = snapshot.find("defaults_read");
    CHECK(table != nullptr);
    if (table == nullptr) {
        return;
    }
    const auto default_of = [&](const char* name) {
        const auto* column = table->find_column(name);
        return column != nullptr && column->default_sql ? *column->default_sql
                                                        : std::string("<none>");
    };

    // The same SQL on both servers, which is what a model has to declare.
    CHECK_EQ(default_of("label"), std::string("'new'"));
    CHECK_EQ(default_of("quoted"), std::string("'it''s'"));
    CHECK_EQ(default_of("counted"), std::string("5"));

    // And an expression is still an expression rather than a quoted string.
    CHECK(default_of("computed").find("uuid()") != std::string::npos);
    CHECK(default_of("computed").front() != '\'');

    // Read as a literal, the scaffold can start the member where a new row
    // starts; read bare, it could not tell it from uuid() and left it out.
    const auto  files = schemata::scaffold::emit(snapshot);
    std::string entity;
    for (const auto& file : files) {
        if (file.path == "DefaultsRead.h") {
            entity = file.content;
        }
    }
    CHECK(entity.find("std::string label = \"new\";") != std::string::npos);

    // A model declaring that default agrees with the database it creates.
    schemata::Model model;
    model.add<TextDefault>();
    schemata::ensure_schema(db, model);

    const auto drift = schemata::verify_schema(db, model);
    if (!drift.empty()) {
        ::sch_test::fail(__FILE__, __LINE__, "unexpected drift: " + drift.report());
    }
}

inline void a_generated_column_and_a_bit_column_scaffold_and_round_trip(std::string_view p,
                                                                       std::uint16_t    port,
                                                                       const ConnectFn& c) {
    // The two column kinds the scaffold got wrong on a server. A generated
    // column was mapped like any other, so every insert through the entity
    // named it and the server refused the statement outright -- MySQL 3105,
    // MariaDB 1906 -- which meant no row of the table could be written through
    // the scaffolded model at all. A BIT(n) had no mapping and fell through to
    // text, so the member was a std::string whose digits went back as
    // characters, and the column drifted on every run besides.
    auto  s  = scratch(p, port, c);
    auto& db = s.db();

    db.execute("CREATE TABLE gen_and_bits ("
               "  id INT NOT NULL PRIMARY KEY,"
               "  label VARCHAR(20) NOT NULL,"
               "  shout VARCHAR(20) AS (UPPER(label)) VIRTUAL,"
               "  twice INT AS (id * 2) STORED,"
               "  flag BIT(1) NOT NULL,"
               "  mask BIT(8) NOT NULL,"
               "  wide BIT(12) NOT NULL,"
               "  bits64 BIT(64) NOT NULL)");

    const auto snapshot = schemata::read_schema(db);
    const auto files    = schemata::scaffold::emit(snapshot);

    std::string entity;
    for (const auto& file : files) {
        if (file.path == "GenAndBit.h") {
            entity = file.content;
        }
    }
    CHECK(!entity.empty());

    // Each BIT column as the narrowest unsigned integer that holds it.
    CHECK(entity.find("std::uint8_t flag{};") != std::string::npos);
    CHECK(entity.find("std::uint8_t mask{};") != std::string::npos);
    CHECK(entity.find("std::uint16_t wide{};") != std::string::npos);
    CHECK(entity.find("std::uint64_t bits64{};") != std::string::npos);

    // And no member for what the server computes, with a comment saying so.
    CHECK(entity.find(" shout{") == std::string::npos);
    CHECK(entity.find(" twice{") == std::string::npos);
    CHECK(entity.find("// 'shout' is a generated column") != std::string::npos);
    CHECK(entity.find("// 'twice' is a generated column") != std::string::npos);

    // The entity above is that text, written by hand. Against the database it
    // was read from, the model asks for no change at all -- in particular it
    // does not propose dropping the columns it cannot map.
    schemata::Model model;
    model.add<GenAndBits>();
    const auto drift = schemata::verify_schema(db, model);
    if (!drift.empty()) {
        ::sch_test::fail(__FILE__, __LINE__, "unexpected drift: " + drift.report());
    }

    schemata::Context ctx(db, model);

    GenAndBits row;
    row.id     = 7;
    row.label  = "widget";
    row.flag   = 1;
    row.mask   = 0xA5;
    row.wide   = 4095;                                        // every bit of BIT(12)
    row.bits64 = std::numeric_limits<std::uint64_t>::max();   // and of BIT(64)
    ctx.add(row);
    CHECK_EQ(ctx.save_changes(), std::size_t{1});

    const auto back = ctx.query<GenAndBits>().first();
    CHECK(back.has_value());
    if (back.has_value()) {
        CHECK_EQ(back->label, std::string("widget"));
        CHECK_EQ(static_cast<int>(back->flag), 1);
        CHECK_EQ(static_cast<int>(back->mask), 0xA5);
        CHECK_EQ(static_cast<int>(back->wide), 4095);
        CHECK_EQ(back->bits64, std::numeric_limits<std::uint64_t>::max());
    }

    // And the server really did compute the two columns the model leaves out,
    // which is why they are the server's to write rather than the model's.
    auto stmt = db.prepare("SELECT shout, twice FROM gen_and_bits WHERE id = 7");
    CHECK(stmt->step());
    CHECK_EQ(stmt->get_string(0), std::string("WIDGET"));
    CHECK_EQ(stmt->get_int64(1), std::int64_t{14});
}

inline void an_index_the_model_cannot_express_is_left_out_of_the_diff(std::string_view p,
                                                                     std::uint16_t    port,
                                                                     const ConnectFn& c) {
    // No model can declare a prefix index, or on MySQL one over an expression.
    // Each read as an index the model had dropped -- destructive -- so every
    // later change to the model, additive ones included, was refused until the
    // application gave its index up.
    auto  s  = scratch(p, port, c);
    auto& db = s.db();

    schemata::Model m;
    m.add<UnsignedKeyed>();
    CHECK_NOTHROW(schemata::ensure_schema(db, m));

    db.execute("CREATE INDEX ix_label_prefix ON unsigned_keyed (label(4))");
    const bool functional = db.dialect() == Dialect::mysql;
    if (functional) {
        db.execute("CREATE INDEX ix_label_lower ON unsigned_keyed ((lower(label)))");
    }

    const auto drift = schemata::verify_schema(db, m);
    if (!drift.empty()) {
        ::sch_test::fail(__FILE__, __LINE__,
                         "indexes no model can declare read as drift:\n" + drift.report());
    }

    schemata::DiffOptions again;
    again.ignore_fingerprint = true;
    CHECK(schemata::ensure_schema(db, m, again).diff.empty());

    auto stmt = db.prepare("SELECT COUNT(DISTINCT INDEX_NAME) FROM information_schema.STATISTICS "
                           "WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'unsigned_keyed' "
                           "AND INDEX_NAME LIKE 'ix_label_%'");
    CHECK(stmt->step());
    CHECK_EQ(stmt->get_int64(0), functional ? std::int64_t{2} : std::int64_t{1});
}

/// `en_parent` and `en_child`, without the key and with it.
struct EngineParent {
    std::int64_t id = 0;
};

struct EngineChild {
    std::int64_t                id = 0;
    std::optional<std::int64_t> pid;
};

struct EngineChildKeyed {
    std::int64_t                id = 0;
    std::optional<std::int64_t> pid;
};

} // namespace sch_test::mysql_family

template <>
struct schemata::Entity<sch_test::mysql_family::EngineParent> {
    static void describe(EntityBuilder<sch_test::mysql_family::EngineParent>& e) {
        e.table("en_parent");
        SCH_KEY(e, id).identity();
    }
};

template <>
struct schemata::Entity<sch_test::mysql_family::EngineChild> {
    static void describe(EntityBuilder<sch_test::mysql_family::EngineChild>& e) {
        e.table("en_child");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, pid);
    }
};

template <>
struct schemata::Entity<sch_test::mysql_family::EngineChildKeyed> {
    static void describe(EntityBuilder<sch_test::mysql_family::EngineChildKeyed>& e) {
        e.table("en_child");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, pid);
        e.belongs_to<sch_test::mysql_family::EngineParent>(
            &sch_test::mysql_family::EngineChildKeyed::pid);
    }
};

namespace sch_test::mysql_family {

inline void a_foreign_key_on_a_table_that_cannot_enforce_one_is_refused(std::string_view p,
                                                                        std::uint16_t    port,
                                                                        const ConnectFn& c) {
    // MyISAM parses FOREIGN KEY and keeps only an index. A key the model added
    // to a table moved there out of band was reported applied, never existed,
    // and drifted for ever while an orphan row went straight in. Refused now,
    // on either end of the key and whatever the options, naming the table and
    // its engine -- by verify_schema as well as ensure_schema.
    auto  s  = scratch(p, port, c);
    auto& db = s.db();

    schemata::Model loose;
    loose.add<EngineParent>().add<EngineChild>();
    schemata::ensure_schema(db, loose);

    schemata::Model keyed;
    keyed.add<EngineParent>().add<EngineChildKeyed>();

    schemata::DiffOptions everything;
    everything.allow_destructive  = true;
    everything.ignore_fingerprint = true;

    for (const std::string_view moved : {"en_child", "en_parent"}) {
        db.execute(std::format("ALTER TABLE {} ENGINE=MyISAM", moved));

        // A table no model key touches is left to whatever engine it is on.
        CHECK_NOTHROW(schemata::ensure_schema(db, loose, everything));

        std::string said;
        try {
            (void)schemata::ensure_schema(db, keyed, everything);
        } catch (const schemata::schema_error& e) {
            said = e.what();
        }
        CHECK(said.find(moved) != std::string::npos);
        CHECK(said.find("MyISAM") != std::string::npos);
        CHECK_THROWS_AS(schemata::verify_schema(db, keyed), schemata::schema_error);

        db.execute(std::format("ALTER TABLE {} ENGINE=InnoDB", moved));
    }

    // On InnoDB the same model applies, and the key is real. With the same
    // options: adding a foreign key to a table that already has rows is
    // destructive in its own right, whatever engine it is on.
    CHECK_NOTHROW(schemata::ensure_schema(db, keyed, everything));
    CHECK(schemata::verify_schema(db, keyed).empty());
    CHECK_THROWS_AS(db.execute("INSERT INTO en_child (pid) VALUES (999)"),
                    schemata::constraint_violation);
}

inline void a_table_named_like_sqlites_own_is_read(std::string_view p, std::uint16_t port,
                                                   const ConnectFn& c) {
    // `sqlite_` is SQLite's namespace alone, and the reader skipped it on every
    // engine. A server table called that was invisible: a model naming it was
    // built, then proposed again on every run and refused with 1050, and
    // drop_extra_tables could never see it to drop it.
    auto  s  = scratch(p, port, c);
    auto& db = s.db();

    db.execute("CREATE TABLE sqlite_x (id INT PRIMARY KEY) ENGINE=InnoDB");

    schemata::Model m;
    m.add<UnsignedKeyed>();
    schemata::ensure_schema(db, m);

    const auto snapshot = schemata::read_schema(db);
    CHECK(snapshot.find("sqlite_x") != nullptr);
    CHECK(snapshot.find("unsigned_keyed") != nullptr);
    // The library's own tables are still nobody's business but its own.
    CHECK(snapshot.find("__schemata_meta") == nullptr);
}

} // namespace sch_test::mysql_family

// ---------------------------------------------------------------------------
// Round 4: how a transaction ended, and what a session carries
// ---------------------------------------------------------------------------

#include "lost_reply_proxy.h"

#include <optional>

namespace sch_test::mysql_family {

inline std::int64_t scalar_of(schemata::driver::Connection& db, const std::string& sql) {
    auto stmt = db.prepare(sql);
    CHECK(stmt->step());
    return stmt->get_int64(0);
}

inline void a_commit_whose_reply_is_lost_is_left_for_the_caller_to_resolve(std::string_view p,
                                                                          std::uint16_t    port,
                                                                          const ConnectFn& c) {
    // The server ran the COMMIT and the connection died before its reply
    // arrived. Nothing on the client can tell that from a COMMIT that never
    // got there, and the connection took it for the second: the committed
    // rows went back to pending with their keys withdrawn, so the retry wrote
    // every one of them again.
    auto  s  = scratch(p, port, c);
    auto& db = s.db();

    schemata::Model model;
    model.add<sample::User>().add<sample::Post>();
    {
        schemata::Context setup(db, model);
        setup.ensure_schema();
    }

    auto options = server_options(p, port);
    CHECK(options.has_value());
    options->database             = s.name();
    const std::string   upstream  = options->host;
    const std::uint16_t upstream_port = options->port;
    options->host                 = "127.0.0.1";

    // Inside a Scope: the reply lost is the commit's own.
    auto lost = transaction_user("lost@example.com");
    {
        LostReplyProxy relay(upstream, upstream_port);
        options->port = relay.port();
        auto              victim = c(*options);
        schemata::Context ctx(*victim, model);
        {
            auto scope = ctx.begin();
            ctx.add(lost);
            CHECK_EQ(ctx.save_changes(), std::size_t{1});

            relay.lose_next_reply();
            try {
                scope.commit();
                CHECK(false);
            } catch (const schemata::connection_error& e) {
                CHECK(std::string_view(e.what()).find("unknown") != std::string_view::npos);
            }
        }
        CHECK(relay.fired());
        CHECK(victim->transaction_loss() ==
              schemata::driver::Connection::TransactionLoss::outcome_unknown);

        // The row may well exist, so the key it was given stays, and the
        // staging waits for somebody who can look.
        CHECK(lost.id != 0);
        CHECK(ctx.tracker().has_staged_work());
        CHECK_THROWS_AS(ctx.save_changes(), schemata::query_build_error);

        // It did commit. Said so, nothing is pending and nothing is written twice.
        CHECK_EQ(count_rows(db, "users"), std::int64_t{1});
        ctx.tracker().commit_within();
        ctx.forget(lost);
    }

    // Through save_changes(), which commits a transaction of its own, so the
    // reply lost has to be the one to the COMMIT after its last statement.
    // That statement is held on a row lock until the relay is armed, which
    // makes the next request the client sends the COMMIT.
    auto held = transaction_user("held@example.com");
    {
        schemata::Context plain(db, model);
        plain.add(held);
        CHECK_EQ(plain.save_changes(), std::size_t{1});
        plain.forget(held);
    }

    LostReplyProxy relay(upstream, upstream_port);
    options->port          = relay.port();
    auto              victim    = c(*options);
    const auto        victim_id = scalar_of(*victim, "SELECT CONNECTION_ID()");
    schemata::Context ctx(*victim, model);
    ctx.track(held);
    held.display_name = "saved";
    auto fresh        = transaction_user("fresh@example.com");
    ctx.add(fresh);

    auto blocker = s.connect();
    auto watcher = s.connect();
    blocker->begin();
    blocker->execute(
        std::format("UPDATE users SET display_name = 'blocker' WHERE id = {}", held.id));

    std::string outcome = "save_changes() returned normally";
    std::thread saver([&] {
        try {
            (void)ctx.save_changes();
        } catch (const std::exception& e) {
            outcome = e.what();
        }
    });

    // Recorded rather than checked until the thread is joined: a failed CHECK
    // throws, and leaving with the thread still joinable would end the suite.
    bool held_up = false;
    try {
        const auto waiting = std::format("SELECT COUNT(*) FROM information_schema.PROCESSLIST "
                                         "WHERE ID = {} AND INFO LIKE 'UPDATE%'",
                                         victim_id);
        for (int i = 0; i < 2000 && !held_up; ++i) {
            auto stmt = watcher->prepare(waiting);
            held_up   = stmt->step() && stmt->get_int64(0) != 0;
            if (!held_up) {
                std::this_thread::sleep_for(std::chrono::milliseconds{10});
            }
        }
    } catch (const std::exception&) {
        held_up = false;
    }
    if (held_up) {
        relay.lose_next_reply();
    }
    blocker->rollback();
    saver.join();

    CHECK(held_up);
    CHECK(relay.fired());
    CHECK(outcome.find("unknown") != std::string::npos);
    CHECK(fresh.id != 0);
    CHECK(ctx.tracker().has_staged_work());
    CHECK_THROWS_AS(ctx.save_changes(), schemata::query_build_error);
    CHECK_EQ(count_rows(db, "users"), std::int64_t{3});
    ctx.tracker().commit_within();
    ctx.forget(held);
    ctx.forget(fresh);
}

inline void a_procedure_that_ends_the_transaction_is_not_reported_as_ddl(std::string_view p,
                                                                        std::uint16_t    port,
                                                                        const ConnectFn& c) {
    // A handler that rolls back and re-raises ends the transaction with the
    // error of whatever failed inside it. Only a deadlock or a lock-wait
    // timeout was known to roll back; anything else ending a transaction was
    // described as DDL committing implicitly, which a CALL is not. What a
    // procedure did is not visible from outside it, so the outcome is still
    // unknown -- but it is not called DDL.
    auto  s  = scratch(p, port, c);
    auto& db = s.db();

    schemata::Model model;
    model.add<sample::User>().add<sample::Post>();
    schemata::Context ctx(db, model);
    ctx.ensure_schema();

    auto held = transaction_user("held@example.com");
    ctx.add(held);
    CHECK_EQ(ctx.save_changes(), std::size_t{1});

    db.execute("CREATE PROCEDURE insert_duplicate() BEGIN "
               "DECLARE EXIT HANDLER FOR SQLEXCEPTION BEGIN ROLLBACK; RESIGNAL; END; "
               "INSERT INTO users (email, display_name, active, created_at) "
               "VALUES ('held@example.com', 'twice', 1, NOW()); END");

    auto inside = transaction_user("inside@example.com");
    {
        auto scope = ctx.begin();
        ctx.add(inside);
        CHECK_EQ(ctx.save_changes(), std::size_t{1});

        try {
            (void)ctx.execute_sql("CALL insert_duplicate()");
            CHECK(false);
        } catch (const schemata::unique_violation& e) {
            const std::string_view what = e.what();
            CHECK(what.find("ended along with it") != std::string_view::npos);
            CHECK(what.find("DDL") == std::string_view::npos);
        }
        CHECK(db.transaction_loss() ==
              schemata::driver::Connection::TransactionLoss::outcome_unknown);
        CHECK_THROWS_AS(scope.commit(), schemata::query_build_error);
    }

    // The handler rolled it back, which only the procedure knew.
    CHECK_EQ(count_rows(db, "users"), std::int64_t{1});
    CHECK_THROWS_AS(ctx.save_changes(), schemata::query_build_error);
    ctx.tracker().rollback_within();
    CHECK_EQ(ctx.save_changes(), std::size_t{1});
    CHECK_EQ(count_rows(db, "users"), std::int64_t{2});
}

inline void a_write_conflict_under_snapshot_isolation_is_retried_by_the_transaction_loop(
    std::string_view p, std::uint16_t port, const ConnectFn& c) {
    // Under innodb_snapshot_isolation MariaDB refuses to write a row another
    // session changed after this transaction read it, with 1020, and rolls the
    // whole transaction back. That was taken for DDL's implicit commit: the
    // Scope left the first save's staging unresolved, and the retry loop the
    // documentation recommends was refused on its second attempt.
    auto  s     = scratch(p, port, c);
    auto& db    = s.db();
    auto  other = s.connect();

    schemata::Model model;
    model.add<sample::User>().add<sample::Post>();
    schemata::Context ctx(db, model);
    ctx.ensure_schema();
    try {
        db.execute("SET SESSION innodb_snapshot_isolation = ON");
    } catch (const schemata::query_error&) {
        SKIP("this server has no innodb_snapshot_isolation");
    }

    auto account = transaction_user("account@example.com");
    ctx.add(account);
    CHECK_EQ(ctx.save_changes(), std::size_t{1});
    ctx.forget(account);

    auto                        audit = transaction_user("audit@example.com");
    std::optional<sample::User> copy;
    int                         attempts  = 0;
    bool                        committed = false;
    while (!committed && attempts < 3) {
        ++attempts;
        try {
            ctx.transaction([&] {
                ctx.add(audit);
                (void)ctx.save_changes();

                // The read the snapshot is taken at, then somebody else's write.
                copy = ctx.find<sample::User>(account.id);
                if (!copy.has_value()) {
                    throw std::logic_error("the account row is missing");
                }
                if (attempts == 1) {
                    other->execute(std::format(
                        "UPDATE users SET display_name = 'raced' WHERE id = {}", account.id));
                }
                ctx.track(*copy);
                copy->display_name = "mine";
                (void)ctx.save_changes();
            });
            committed = true;
        } catch (const schemata::query_error& e) {
            CHECK_EQ(e.native_code(), 1020);
        }
        if (copy.has_value()) {
            ctx.forget(*copy);
        }
    }

    CHECK(committed);
    CHECK_EQ(attempts, 2);
    CHECK(audit.id != 0);
    auto reader = s.connect();
    CHECK_EQ(count_rows(*reader, "users"), std::int64_t{2});
    CHECK_EQ(scalar_of(*reader, std::format("SELECT COUNT(*) FROM users "
                                            "WHERE id = {} AND display_name = 'mine'",
                                            account.id)),
             std::int64_t{1});
}

inline void from_sql_reads_the_rows_a_procedure_returns(std::string_view p,
                                                        std::uint16_t    port,
                                                        const ConnectFn& c) {
    // Result metadata was read when the statement was prepared, and a CALL
    // has none then: what it returns is only known once it has run. from_sql()
    // came back empty with nothing said, and rows_from_sql() claimed the
    // statement returned no columns.
    auto  s  = scratch(p, port, c);
    auto& db = s.db();

    schemata::Model model;
    model.add<sample::User>().add<sample::Post>();
    schemata::Context ctx(db, model);
    ctx.ensure_schema();

    auto first  = transaction_user("first@example.com");
    auto second = transaction_user("second@example.com");
    ctx.add(first);
    ctx.add(second);
    CHECK_EQ(ctx.save_changes(), std::size_t{2});

    // Two result sets: the first is the one read, the second is drained.
    db.execute("CREATE PROCEDURE list_users() BEGIN "
               "SELECT * FROM users ORDER BY id; SELECT COUNT(*) FROM posts; END");
    db.execute("CREATE PROCEDURE touch_users() BEGIN UPDATE users SET active = 1; END");

    const auto users = ctx.from_sql<sample::User>("CALL list_users()");
    CHECK_EQ(users.size(), std::size_t{2});
    if (users.size() == 2) {
        CHECK_EQ(users[0].email, first.email);
        CHECK_EQ(users[1].email, second.email);
    }

    const auto pairs = [&] {
        return ctx.rows_from_sql<std::int64_t, std::string>("CALL list_users()");
    }();
    CHECK_EQ(pairs.size(), std::size_t{2});
    if (pairs.size() == 2) {
        CHECK_EQ(std::get<0>(pairs[1]), second.id);
        CHECK_EQ(std::get<1>(pairs[1]), second.email);
    }

    // A procedure that returns nothing still has nothing to read, and says so.
    CHECK_THROWS_AS(ctx.rows_from_sql<std::int64_t>("CALL touch_users()"),
                    schemata::query_build_error);

    // The connection is left usable, and a CALL inside a Scope is still allowed.
    CHECK_EQ(count_rows(db, "users"), std::int64_t{2});
    auto third = transaction_user("third@example.com");
    {
        auto scope = ctx.begin();
        CHECK_EQ(ctx.from_sql<sample::User>("CALL list_users()").size(), std::size_t{2});
        ctx.add(third);
        CHECK_EQ(ctx.save_changes(), std::size_t{1});
        CHECK_NOTHROW(ctx.execute_sql("CALL touch_users()"));
        CHECK_NOTHROW(scope.commit());
    }
    CHECK_EQ(count_rows(db, "users"), std::int64_t{3});
}

inline void a_pooled_connection_does_not_hand_its_session_on(std::string_view p,
                                                             std::uint16_t    port,
                                                             const ConnectFn& c) {
    // The pool rolled back a returned connection's transaction and left the
    // rest of its session as the last borrower made it. One that turned
    // autocommit off handed the next a session where every write opened a
    // transaction nobody committed: its statements reported success, and the
    // rollback on its own return took them away.
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE ledger (id INT PRIMARY KEY, v INT NOT NULL) ENGINE=InnoDB");
    db.execute("INSERT INTO ledger (id, v) VALUES (1, 0)");

    auto options = server_options(p, port);
    CHECK(options.has_value());
    options->database = s.name();
    // Not the server's default, so whether it survives the reset shows.
    options->charset = "latin1";

    schemata::PoolOptions pool_options;
    pool_options.max_size = 1;
    schemata::ConnectionPool pool([&] { return c(*options); }, pool_options);

    std::int64_t session = 0;
    {
        auto lease = pool.acquire();
        session    = scalar_of(*lease, "SELECT CONNECTION_ID()");
        (void)schemata::execute_sql(*lease, "SET SESSION autocommit = 0");
        (void)schemata::execute_sql(*lease, "SET @left_behind = 1");
    }
    {
        auto lease = pool.acquire();
        CHECK_EQ(scalar_of(*lease, "SELECT CONNECTION_ID()"), session);
        CHECK_EQ(schemata::execute_sql(*lease, "UPDATE ledger SET v = 7 WHERE id = 1"),
                 std::int64_t{1});
    }
    CHECK_EQ(scalar_of(db, "SELECT v FROM ledger WHERE id = 1"), std::int64_t{7});

    auto lease = pool.acquire();
    CHECK_EQ(scalar_of(*lease, "SELECT CONNECTION_ID()"), session);
    CHECK_EQ(scalar_of(*lease, "SELECT @@autocommit"), std::int64_t{1});
    CHECK_EQ(scalar_of(*lease, "SELECT @left_behind IS NULL"), std::int64_t{1});
    CHECK_EQ(scalar_of(*lease, "SELECT @@character_set_client = 'latin1'"), std::int64_t{1});
}


/// A CHECK the model declares is created, enforced, and recognised again.
///
/// The round trip is the point. Neither server keeps the expression it was
/// given -- both store the parse tree printed back out, with the identifiers
/// in the server's own quotes, the keywords in the server's own case, a
/// charset introducer before every string literal and brackets around every
/// operator. Compared as text, none of that matches what the model wrote, and
/// the differ proposes adding a constraint that is already there on every
/// single run.
inline void a_check_is_created_enforced_and_read_back(std::string_view p, std::uint16_t port,
                                                      const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();

    schemata::Model model;
    model.add<CheckedCharacter>();
    schemata::ensure_schema(db, model);

    // The server is enforcing it, which is the only part the data cares
    // about. MySQL before 8.0.16 would have taken the same DDL and enforced
    // nothing; `guard_server` refuses to write one there at all.
    CHECK_NOTHROW(
        db.execute("INSERT INTO checked_characters (level, gender) VALUES (10, 1)"));
    CHECK_THROWS_AS(db.execute("INSERT INTO checked_characters (level, gender) VALUES (0, 0)"),
                    schemata::check_violation);
    CHECK_THROWS_AS(db.execute("INSERT INTO checked_characters (level, gender) VALUES (10, 7)"),
                    schemata::check_violation);
    CHECK_THROWS_AS(db.execute("INSERT INTO checked_characters (level, gender) VALUES (5, 1)"),
                    schemata::check_violation);

    const auto drift = schemata::verify_schema(db, model);
    if (!drift.empty()) {
        ::sch_test::fail(__FILE__, __LINE__,
                         "a CHECK this library wrote read back as drift: " + drift.report());
    }
    CHECK_EQ(schemata::ensure_schema(db, model).applied, std::size_t{0});
}

/// `lit (id, x VARCHAR(20) NULL)`, holding `expression` as a CHECK of its own
/// -- on the column when `on_column`, over the row otherwise -- or none for an
/// empty one.
inline schemata::Model literal_check_model(std::string_view expression, bool on_column) {
    schemata::Column id;
    id.name        = "id";
    id.type        = schemata::ColumnType::int64;
    id.primary_key = true;
    schemata::Column x;
    x.name       = "x";
    x.type       = schemata::ColumnType::text;
    x.max_length = 20;
    x.nullable   = true;
    if (!expression.empty() && on_column) {
        x.check = std::string(expression);
    }
    schemata::Table table;
    table.name    = "lit";
    table.columns = {id, x};
    if (!expression.empty() && !on_column) {
        table.checks.push_back(schemata::TableCheck{"CK_lit_rule", std::string(expression)});
    }
    schemata::Model model;
    model.add_table(std::move(table));
    return model;
}

/// The pilot's R37. MySQL 8.4 catalogs a CHECK holding a string literal with
/// every quote behind a backslash -- `(`x` <> _utf8mb4\'\')` -- which never
/// read back as the model's rule: verify_schema() reported it for ever, and
/// ensure_schema() added it again, to be refused as a duplicate name (3822)
/// once the statements before it had committed. Each rule here, created with
/// its table or added to one already there, reads back as itself, and a
/// second run sends nothing.
inline void a_check_holding_a_string_literal_reads_back_as_itself(std::string_view p,
                                                                  std::uint16_t    port,
                                                                  const ConnectFn& c) {
    const std::vector<std::string> rules{
        "x IS NULL OR x <> ''",  // the pilot's, on `display_id`
        "x <> ''",
        "x IN ('a', 'b')",
        "x <> 'it''s'",
        R"(x <> 'a\\b')",
    };
    for (const auto& rule : rules) {
        for (const bool on_column : {false, true}) {
            auto  s     = scratch(p, port, c);
            auto& db    = s.db();
            const auto model = literal_check_model(rule, on_column);
            const auto what  = std::format("{} ({})", rule, on_column ? "column" : "table");

            // Created with its table.
            (void)schemata::ensure_schema(db, model);
            auto drift = schemata::verify_schema(db, model);
            if (!drift.empty()) {
                ::sch_test::fail(__FILE__, __LINE__, what + ": " + drift.report());
            }
            schemata::DiffOptions again;
            again.ignore_fingerprint = true;
            const auto rerun         = schemata::ensure_schema(db, model, again);
            CHECK(rerun.diff.empty());
            CHECK_EQ(rerun.applied, std::size_t{0});

            // Added to a table already there.
            db.execute("DROP TABLE lit");
            (void)schemata::ensure_schema(db, literal_check_model("", on_column), again);
            schemata::DiffOptions add = again;
            add.allow_destructive     = true;  // a new rule, on a table the run does not ask
            (void)schemata::ensure_schema(db, model, add);
            drift = schemata::verify_schema(db, model);
            if (!drift.empty()) {
                ::sch_test::fail(__FILE__, __LINE__, what + " added: " + drift.report());
            }
            CHECK_EQ(schemata::ensure_schema(db, model, again).applied, std::size_t{0});
        }
    }

    // And the rule holds what it says: the quote and the backslash are the
    // value's, not the spelling's.
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    (void)schemata::ensure_schema(db, literal_check_model("x <> 'it''s'", false));
    CHECK_THROWS_AS(db.execute("INSERT INTO lit (id, x) VALUES (1, 'it''s')"),
                    schemata::check_violation);
    CHECK_NOTHROW(db.execute(R"(INSERT INTO lit (id, x) VALUES (2, 'it\\s'))"));
    db.execute("DROP TABLE lit");
    schemata::DiffOptions again;
    again.ignore_fingerprint = true;
    (void)schemata::ensure_schema(db, literal_check_model(R"(x <> 'a\\b')", false), again);
    CHECK_THROWS_AS(db.execute(R"(INSERT INTO lit (id, x) VALUES (1, 'a\\b'))"),
                    schemata::check_violation);
    CHECK_NOTHROW(db.execute(R"(INSERT INTO lit (id, x) VALUES (2, 'a\\\\b'))"));
}

/// `ck_tiers (id, tier INT NOT NULL)`, holding `rule` -- on the column when
/// `on_column`, as `CK_ck_tiers_tier`, and over the row as `name` otherwise --
/// and each of `more` over the row, `{name, rule}`.
inline schemata::Model tier_model(
    std::string_view rule, bool on_column, std::string_view name = "CK_ck_tiers_range",
    const std::vector<std::pair<std::string, std::string>>& more = {}) {
    schemata::Column id;
    id.name        = "id";
    id.type        = schemata::ColumnType::int64;
    id.primary_key = true;
    schemata::Column tier;
    tier.name = "tier";
    tier.type = schemata::ColumnType::int32;
    if (on_column) {
        tier.check = std::string(rule);
    }
    schemata::Table table;
    table.name    = "ck_tiers";
    table.columns = {id, tier};
    if (!on_column) {
        table.checks.push_back(schemata::TableCheck{std::string(name), std::string(rule)});
    }
    for (const auto& [also, says] : more) {
        table.checks.push_back(schemata::TableCheck{also, says});
    }
    schemata::Model model;
    model.add_table(std::move(table));
    return model;
}

/// The CHECKs `table` holds, `name: clause` a line, as the server prints them.
inline std::string tier_checks(schemata::driver::Connection& db,
                               std::string_view              table = "ck_tiers") {
    std::string out;
    const auto  snapshot = schemata::read_schema(db);
    for (const auto& check : snapshot.find(table)->checks) {
        out += std::format("{}: {}\n", check.name, check.expression);
    }
    return out;
}

/// How many rows `table` holds.
inline std::int64_t tier_rows(schemata::driver::Connection& db,
                              std::string_view              table = "ck_tiers") {
    auto stmt = db.prepare(std::format("SELECT COUNT(*) FROM {}", table));
    return stmt->step() ? stmt->get_int64(0) : -1;
}

/// Every statement a run sent, in order.
inline std::vector<std::string> statements_of(const schemata::EnsureResult& result) {
    std::vector<std::string> sent;
    for (const auto& op : result.diff.operations) {
        sent.insert(sent.end(), op.statements.begin(), op.statements.end());
    }
    return sent;
}

/// How a server spells dropping CHECK `name` from `table`.
inline std::string check_dropped(schemata::driver::Connection& db, std::string_view table,
                                 std::string_view name) {
    const auto keyword = db.dialect() == schemata::Dialect::mysql ? "CHECK" : "CONSTRAINT";
    return std::format("ALTER TABLE `{}` DROP {} `{}`", table, keyword, name);
}

/// Helbreath's HB-0451. A CHECK the model kept under its name and gave a new
/// expression was added again under that name, and the server refused the
/// duplicate (3822) with the run half made. It is replaced in one statement,
/// every row kept: loosened, it is made without being asked; tightened past a
/// row, it is refused before anything is sent, naming the row, and told to go
/// ahead anyway the server refuses the whole statement and the old rule
/// stands; once made, a second run sends nothing. Spelled another way, it is
/// the same rule and nothing is done. On the column and over the row alike.
inline void a_check_changed_under_its_own_name_is_replaced(std::string_view p,
                                                           std::uint16_t    port,
                                                           const ConnectFn& c) {
    for (const bool on_column : {false, true}) {
        auto              s    = scratch(p, port, c);
        auto&             db   = s.db();
        const std::string what = on_column ? "column" : "table";
        const std::string name = on_column ? "CK_ck_tiers_tier" : "CK_ck_tiers_range";
        schemata::DiffOptions again;
        again.ignore_fingerprint = true;

        (void)schemata::ensure_schema(db, tier_model("tier BETWEEN 1 AND 5", on_column));
        db.execute("INSERT INTO ck_tiers (id, tier) VALUES (1, 5)");

        const auto respelled =
            schemata::verify_schema(db, tier_model("(`tier` between 1 and 5)", on_column));
        if (!respelled.empty()) {
            ::sch_test::fail(__FILE__, __LINE__, what + " respelled: " + respelled.report());
        }

        // Loosened.
        const auto loose = tier_model("tier BETWEEN 1 AND 6", on_column);
        const auto drift = schemata::verify_schema(db, loose);
        CHECK(!drift.empty());
        if (drift.has_destructive()) {
            ::sch_test::fail(__FILE__, __LINE__, what + " loosened: " + drift.report());
        }
        const auto made = schemata::ensure_schema(db, loose, again);
        const std::vector<std::string> expected{
            std::format("{}, ADD CONSTRAINT `{}` CHECK (tier BETWEEN 1 AND 6)",
                        check_dropped(db, "ck_tiers", name), name),
        };
        if (statements_of(made) != expected) {
            ::sch_test::fail(__FILE__, __LINE__, what + " sent: " + made.diff.report());
        }
        CHECK_NOTHROW(db.execute("INSERT INTO ck_tiers (id, tier) VALUES (2, 6)"));
        CHECK_THROWS_AS(db.execute("INSERT INTO ck_tiers (id, tier) VALUES (3, 7)"),
                        schemata::check_violation);
        CHECK_EQ(tier_rows(db), std::int64_t{2});
        const auto loosened = tier_checks(db);
        if (loosened.find(name + ":") == std::string::npos ||
            loosened.find('6') == std::string::npos ||
            loosened.find('5') != std::string::npos) {
            ::sch_test::fail(__FILE__, __LINE__, what + " held: " + loosened);
        }
        const auto settled = schemata::verify_schema(db, loose);
        if (!settled.empty()) {
            ::sch_test::fail(__FILE__, __LINE__, what + " after: " + settled.report());
        }
        CHECK_EQ(schemata::ensure_schema(db, loose, again).applied, std::size_t{0});

        // Tightened past both rows.
        const auto tight   = tier_model("tier BETWEEN 1 AND 4", on_column);
        const auto refused = bulk_roundtrip::message_of<schemata::schema_error>(
            [&] { (void)schemata::ensure_schema(db, tight, again); });
        if (refused.find("2 row(s) break CHECK (tier BETWEEN 1 AND 4), the first keyed (id) "
                         "= ('1')") == std::string::npos) {
            ::sch_test::fail(__FILE__, __LINE__, what + " tightened: " + refused);
        }
        CHECK_EQ(tier_checks(db), loosened);

        // Told to go ahead, the server refuses the one statement (3819,
        // 4025), and the rule the rows were held to is still there.
        schemata::DiffOptions anyway = again;
        anyway.allow_destructive     = true;
        CHECK_THROWS_AS((void)schemata::ensure_schema(db, tight, anyway),
                        schemata::database_error);
        CHECK_EQ(tier_checks(db), loosened);
        CHECK_THROWS_AS(db.execute("INSERT INTO ck_tiers (id, tier) VALUES (3, 7)"),
                        schemata::check_violation);

        db.execute("UPDATE ck_tiers SET tier = 4");
        CHECK_NOTHROW(schemata::ensure_schema(db, tight, again));
        CHECK_THROWS_AS(db.execute("INSERT INTO ck_tiers (id, tier) VALUES (3, 5)"),
                        schemata::check_violation);
        CHECK(schemata::verify_schema(db, tight).empty());
        CHECK_EQ(tier_rows(db), std::int64_t{2});
    }
}

/// A rule the server prints in another shape than the model wrote it is the
/// same rule: no drift, and a second run sends nothing. Each of these reads
/// back otherwise -- `NOT (a > 5)` as `a <= 5`, `MOD` and MariaDB's `%` as
/// each other, `regexp_like`, `ucase`, `octet_length`, `true` as `1` -- and
/// each was taken for a CHECK redefined under its name and replaced on every
/// run. The normaliser knows most of them; the server is asked about the rest
/// (`LENGTH` on MariaDB, a cast printed with its character set).
inline void a_check_the_server_prints_another_way_is_not_replaced(std::string_view p,
                                                                  std::uint16_t    port,
                                                                  const ConnectFn& c) {
    const std::vector<std::string> rules{
        "NOT (a > 5)",
        "NOT (a = 5) AND NOT (s IS NULL)",
        "MOD(a, 2) = 0 OR a % 3 = 0",
        "a > 0 && a < 100",
        "(CASE WHEN a > 1 THEN 1 ELSE 0 END) = 1",
        "d IS NULL OR d >= DATE '2020-01-01'",
        "s IS NULL OR s REGEXP '^[a-z]+$'",
        "s NOT LIKE 'x%'",
        "a NOT IN (7, 8) AND a NOT BETWEEN 50 AND 60",
        "s IS NULL OR upper(s) <> 'Q'",
        "LENGTH(s) < 10",
        "TRUE AND a <> FALSE",
        "CAST(a AS CHAR) <> 'x'",
    };
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    schemata::DiffOptions again;
    again.ignore_fingerprint = true;
    for (const auto& rule : rules) {
        schemata::Column id;
        id.name        = "id";
        id.type        = schemata::ColumnType::int64;
        id.primary_key = true;
        schemata::Column a;
        a.name = "a";
        a.type = schemata::ColumnType::int32;
        schemata::Column text;
        text.name       = "s";
        text.type       = schemata::ColumnType::text;
        text.max_length = 20;
        text.nullable   = true;
        schemata::Column day;
        day.name     = "d";
        day.type     = schemata::ColumnType::date;
        day.nullable = true;
        schemata::Table table;
        table.name    = "ck_spelled";
        table.columns = {id, a, text, day};
        table.checks.push_back(schemata::TableCheck{"CK_ck_spelled_rule", rule});
        schemata::Model model;
        model.add_table(std::move(table));

        (void)schemata::ensure_schema(db, model, again);
        const auto drift = schemata::verify_schema(db, model);
        if (!drift.empty()) {
            ::sch_test::fail(__FILE__, __LINE__,
                             rule + " (" + tier_checks(db, "ck_spelled") + "): " +
                                 drift.report());
        }
        CHECK_EQ(schemata::ensure_schema(db, model, again).applied, std::size_t{0});
        db.execute("DROP TABLE ck_spelled");
    }
}

/// The server is asked how it prints a rule whatever the session's settings
/// say about tables: the temporary table leads with a key of its own, for
/// MySQL's `sql_require_primary_key` (3750), and is InnoDB, where a MEMORY
/// `default_tmp_storage_engine` takes no TEXT column (1163). The key is named
/// apart from a model column that takes its name in another case (1060), and
/// where MariaDB's `enforce_storage_engine` refuses InnoDB (1290) the table is
/// made in the engine the server picks. Where it cannot be asked at all -- a
/// transaction started READ ONLY (1792), on either server -- the rule is
/// compared as the model writes it, and the report says so.
inline void a_rule_is_printed_by_the_server_whatever_the_session_says(std::string_view p,
                                                                      std::uint16_t    port,
                                                                      const ConnectFn& c) {
    auto       s     = scratch(p, port, c);
    auto&      db    = s.db();
    const bool mysql = db.dialect() == schemata::Dialect::mysql;

    // A rule only the server knows the print of: MySQL prints a cast with its
    // character set, MariaDB prints LENGTH as octet_length.
    schemata::Column id;
    id.name        = "id";
    id.type        = schemata::ColumnType::int64;
    id.primary_key = true;
    schemata::Column a;
    a.name = "a";
    a.type = schemata::ColumnType::int32;
    schemata::Column text;
    text.name       = "s";
    text.type       = schemata::ColumnType::text;
    text.max_length = 20;
    text.nullable   = true;
    schemata::Column notes;
    notes.name     = "notes";
    notes.type     = schemata::ColumnType::text;
    notes.nullable = true;
    // The temporary table's own key is `__schemata_k`; a model column under
    // that name, in another case, moves it aside.
    schemata::Column clash;
    clash.name     = "__Schemata_K";
    clash.type     = schemata::ColumnType::int32;
    clash.nullable = true;
    schemata::Table table;
    table.name    = "ck_printed";
    table.columns = {id, a, text, notes, clash};
    table.checks.push_back(schemata::TableCheck{
        "CK_ck_printed_rule", mysql ? "CAST(a AS CHAR) <> 'x'" : "LENGTH(s) < 10"});
    schemata::Model model;
    model.add_table(std::move(table));
    (void)schemata::ensure_schema(db, model);

    const auto clean = [&](std::string_view what) {
        const auto drift = schemata::verify_schema(db, model);
        if (!drift.empty()) {
            ::sch_test::fail(__FILE__, __LINE__, std::string(what) + ": " + drift.report());
        }
    };
    clean("as it stands");

    db.execute("SET SESSION default_tmp_storage_engine = MEMORY");
    clean("default_tmp_storage_engine = MEMORY");
    db.execute("SET SESSION default_tmp_storage_engine = InnoDB");

    db.execute("START TRANSACTION READ ONLY");
    const auto unasked = schemata::verify_schema(db, model);
    db.execute("ROLLBACK");
    const auto refused = mysql ? "(mysql 1792)), so it is compared as written"
                               : "(mariadb 1792)), so it is compared as written";
    if (unasked.report().find("the server could not print the model's rule (") ==
            std::string::npos ||
        unasked.report().find(refused) == std::string::npos) {
        ::sch_test::fail(__FILE__, __LINE__, "read only: " + unasked.report());
    }
    clean("after the read-only transaction");

    if (!mysql) {
        // A server held to one engine, as one is set up: its default engines
        // are that engine, and an ENGINE= naming another is refused.
        db.execute("SET SESSION default_storage_engine = MyISAM");
        db.execute("SET SESSION default_tmp_storage_engine = MyISAM");
        db.execute("SET SESSION enforce_storage_engine = MyISAM");
        clean("enforce_storage_engine = MyISAM");
        db.execute("SET SESSION enforce_storage_engine = DEFAULT");
        db.execute("SET SESSION default_tmp_storage_engine = DEFAULT");
        db.execute("SET SESSION default_storage_engine = DEFAULT");
        return;
    }
    db.execute("SET SESSION sql_require_primary_key = 1");
    clean("sql_require_primary_key = 1");
    db.execute("SET SESSION sql_require_primary_key = 0");
}

/// A compound CHECK split in two under its name and a new one, and joined back:
/// each is one replacement, once, and then nothing. Joined back, the second
/// CHECK the model no longer declares is left where it is, as any CHECK the
/// model does not name is.
inline void a_check_split_or_joined_under_its_name_is_replaced_once(std::string_view p,
                                                                    std::uint16_t    port,
                                                                    const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    schemata::DiffOptions again;
    again.ignore_fingerprint = true;
    const auto joined        = tier_model("tier > 0 AND tier < 10", false);
    const auto split = tier_model("tier > 0", false, "CK_ck_tiers_range",
                                  {{"CK_ck_tiers_upper", "tier < 10"}});
    (void)schemata::ensure_schema(db, joined);
    db.execute("INSERT INTO ck_tiers (id, tier) VALUES (1, 5)");

    const auto apart = schemata::ensure_schema(db, split, again);
    const std::vector<std::string> expected{
        std::format("{}, ADD CONSTRAINT `CK_ck_tiers_range` CHECK (tier > 0)",
                    check_dropped(db, "ck_tiers", "CK_ck_tiers_range")),
        "ALTER TABLE `ck_tiers` ADD CONSTRAINT `CK_ck_tiers_upper` CHECK (tier < 10)",
    };
    if (statements_of(apart) != expected) {
        ::sch_test::fail(__FILE__, __LINE__, "split: " + apart.diff.report());
    }
    CHECK(schemata::verify_schema(db, split).empty());
    CHECK_EQ(schemata::ensure_schema(db, split, again).applied, std::size_t{0});

    const auto together = schemata::ensure_schema(db, joined, again);
    const std::vector<std::string> rejoined{
        std::format("{}, ADD CONSTRAINT `CK_ck_tiers_range` CHECK (tier > 0 AND tier < 10)",
                    check_dropped(db, "ck_tiers", "CK_ck_tiers_range")),
    };
    if (statements_of(together) != rejoined) {
        ::sch_test::fail(__FILE__, __LINE__, "joined: " + together.diff.report());
    }
    CHECK(tier_checks(db).find("CK_ck_tiers_upper:") != std::string::npos);
    CHECK(schemata::verify_schema(db, joined).empty());
    CHECK_EQ(schemata::ensure_schema(db, joined, again).applied, std::size_t{0});
    CHECK_EQ(tier_rows(db), std::int64_t{1});
}

/// The name is matched as the servers match it, without regard to case: the
/// live CHECK is replaced under the model's spelling, and the next run is
/// clean.
inline void a_check_redefined_under_its_name_in_another_case_is_replaced(
    std::string_view p, std::uint16_t port, const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    schemata::DiffOptions again;
    again.ignore_fingerprint = true;
    (void)schemata::ensure_schema(db, tier_model("tier BETWEEN 1 AND 5", false));
    db.execute("INSERT INTO ck_tiers (id, tier) VALUES (1, 5)");

    const auto lower = tier_model("tier BETWEEN 1 AND 6", false, "ck_ck_tiers_range");
    const auto made  = schemata::ensure_schema(db, lower, again);
    const std::vector<std::string> expected{
        std::format("{}, ADD CONSTRAINT `ck_ck_tiers_range` CHECK (tier BETWEEN 1 AND 6)",
                    check_dropped(db, "ck_tiers", "CK_ck_tiers_range")),
    };
    if (statements_of(made) != expected) {
        ::sch_test::fail(__FILE__, __LINE__, made.diff.report());
    }
    CHECK_NOTHROW(db.execute("INSERT INTO ck_tiers (id, tier) VALUES (2, 6)"));
    CHECK(schemata::verify_schema(db, lower).empty());
    CHECK_EQ(schemata::ensure_schema(db, lower, again).applied, std::size_t{0});
}

/// A CHECK redefined in the run that drops a column the old rule names goes
/// in the teardown, ahead of the column: replaced in one statement after the
/// DROP COLUMN, the old rule held the column up (MySQL 3959, MariaDB 1054).
inline void a_check_redefined_as_its_column_goes_is_dropped_first(std::string_view p,
                                                                  std::uint16_t    port,
                                                                  const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    schemata::DiffOptions again;
    again.ignore_fingerprint = true;
    auto before              = tier_model("tier > 0 AND old > 0", false).tables().front();
    schemata::Column old;
    old.name = "old";
    old.type = schemata::ColumnType::int32;
    before.columns.push_back(old);
    schemata::Model with_old;
    with_old.add_table(std::move(before));
    (void)schemata::ensure_schema(db, with_old);
    db.execute("INSERT INTO ck_tiers (id, tier, old) VALUES (1, 5, 1)");

    const auto after = tier_model("tier > 0 AND tier < 10", false);
    schemata::DiffOptions dropping = again;
    dropping.allow_destructive     = true;
    const auto made                = schemata::ensure_schema(db, after, dropping);
    const std::vector<std::string> expected{
        check_dropped(db, "ck_tiers", "CK_ck_tiers_range"),
        "ALTER TABLE `ck_tiers` DROP COLUMN `old`",
        "ALTER TABLE `ck_tiers` ADD CONSTRAINT `CK_ck_tiers_range` CHECK (tier > 0 AND tier "
        "< 10)",
    };
    if (statements_of(made) != expected) {
        ::sch_test::fail(__FILE__, __LINE__, made.diff.report());
    }
    CHECK_EQ(tier_rows(db), std::int64_t{1});
    CHECK(schemata::verify_schema(db, after).empty());
    CHECK_EQ(schemata::ensure_schema(db, after, again).applied, std::size_t{0});
}

/// A session under `NO_BACKSLASH_ESCAPES` reads the model's `'a\b'` as the
/// three characters it is written with, and the server stores that -- and
/// prints it back escaped, `'a\\b'`, as it prints every literal. The model's
/// side was read with the escapes all the same, as a backspace, so the rule
/// never matched its own print: drift for ever, and the ADD proposed again.
/// Read under the session's mode, it reads back as itself, created with its
/// table or added to one, and a second run sends nothing.
inline void a_check_reads_back_as_itself_under_no_backslash_escapes(std::string_view p,
                                                                    std::uint16_t    port,
                                                                    const ConnectFn& c) {
    const std::string rule = R"(x <> 'a\b')";
    const auto no_escapes  = [](schemata::driver::Connection& db) {
        db.execute("SET SESSION sql_mode = CONCAT_WS(',', NULLIF(@@SESSION.sql_mode, ''), "
                   "'NO_BACKSLASH_ESCAPES')");
    };
    schemata::DiffOptions again;
    again.ignore_fingerprint = true;
    for (const bool on_column : {false, true}) {
        auto  s  = scratch(p, port, c);
        auto& db = s.db();
        no_escapes(db);
        const auto model = literal_check_model(rule, on_column);
        const auto what  = std::format("{} ({})", rule, on_column ? "column" : "table");

        (void)schemata::ensure_schema(db, model);
        auto drift = schemata::verify_schema(db, model);
        if (!drift.empty()) {
            ::sch_test::fail(__FILE__, __LINE__, what + ": " + drift.report());
        }
        const auto rerun = schemata::ensure_schema(db, model, again);
        CHECK(rerun.diff.empty());
        CHECK_EQ(rerun.applied, std::size_t{0});

        // The backslash is the value's: 'a\b' is three characters here. Not
        // asked of MySQL 8.4, which reads the stored print back under the
        // mode of whichever session opens the table, and so holds this one to
        // 'a\\b' -- four characters -- until the table is next opened under
        // the default mode.
        if (db.dialect() == schemata::Dialect::mariadb) {
            CHECK_THROWS_AS(db.execute(R"(INSERT INTO lit (id, x) VALUES (1, 'a\b'))"),
                            schemata::check_violation);
        }
        CHECK_NOTHROW(db.execute("INSERT INTO lit (id, x) VALUES (2, 'ab')"));

        // Added to a table already there, which has a row to ask.
        db.execute("DROP TABLE lit");
        (void)schemata::ensure_schema(db, literal_check_model("", on_column), again);
        db.execute("INSERT INTO lit (id, x) VALUES (1, 'ab')");
        const auto added = schemata::verify_schema(db, model);
        CHECK(!added.has_destructive());
        (void)schemata::ensure_schema(db, model, again);
        drift = schemata::verify_schema(db, model);
        if (!drift.empty()) {
            ::sch_test::fail(__FILE__, __LINE__, what + " added: " + drift.report());
        }
        CHECK_EQ(schemata::ensure_schema(db, model, again).applied, std::size_t{0});
    }
}

/// A table that has some of the rules already, spelled its own way.
///
/// Both halves of adoption at once: the constraint that is already there
/// under somebody else's name and spelling is recognised and left alone, and
/// the ones that are missing are added by ALTER rather than by rebuilding the
/// table, which is what the servers can do and SQLite cannot.
inline void a_check_is_matched_however_spelled_and_added_where_missing(std::string_view p,
                                                                       std::uint16_t    port,
                                                                       const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();

    db.execute("CREATE TABLE checked_characters ("
               "  id INT NOT NULL AUTO_INCREMENT PRIMARY KEY,"
               "  level INT NOT NULL,"
               "  gender INT NOT NULL,"
               "  CONSTRAINT whatever_they_called_it CHECK ((`level` >= 1)))");

    schemata::Model model;
    model.add<CheckedCharacter>();

    const auto drift = schemata::verify_schema(db, model);
    // The one it already has is not proposed again; the other two are.
    CHECK_EQ(drift.operations.size(), std::size_t{2});
    for (const auto& op : drift.operations) {
        CHECK_EQ(to_string(op.kind), std::string_view("add_check"));
        // Rows already there could break a new rule; here there are none, and
        // the table said so.
        CHECK_EQ(to_string(op.severity), std::string_view("additive"));
    }
    // Spelled in full: "level >= 1" is also a substring of the table
    // constraint's "level >= 10", and matching that proved nothing.
    CHECK(drift.report().find("CHECK (level >= 1)") == std::string::npos);
    CHECK(drift.report().find("CHECK (gender IN (0, 1))") != std::string::npos);

    // So the ALTER goes through without being opted into.
    CHECK_NOTHROW(schemata::ensure_schema(db, model));

    const auto after = schemata::verify_schema(db, model);
    if (!after.empty()) {
        ::sch_test::fail(__FILE__, __LINE__, "drift after adding the CHECKs: " + after.report());
    }

    // The table's own constraint is still there under its own name: a model
    // adopting a database does not take away what it has no words for.
    CHECK_THROWS_AS(db.execute("INSERT INTO checked_characters (level, gender) VALUES (0, 0)"),
                    schemata::check_violation);
    CHECK_THROWS_AS(db.execute("INSERT INTO checked_characters (level, gender) VALUES (10, 7)"),
                    schemata::check_violation);
}

/// And a CHECK that existing rows already break is refused by the server
/// rather than reported as applied.
inline void a_check_the_rows_already_break_fails_the_alter(std::string_view p,
                                                           std::uint16_t    port,
                                                           const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();

    db.execute("CREATE TABLE checked_characters ("
               "  id INT NOT NULL AUTO_INCREMENT PRIMARY KEY,"
               "  level INT NOT NULL,"
               "  gender INT NOT NULL)");
    db.execute("INSERT INTO checked_characters (level, gender) VALUES (0, 0)");

    schemata::Model model;
    model.add<CheckedCharacter>();

    schemata::DiffOptions options;
    options.allow_destructive = true;
    CHECK_THROWS_AS(schemata::ensure_schema(db, model, options), schemata::database_error);

    // The row is still there, and the rule the server refused is not
    // recorded as satisfied: the next run proposes it again.
    CHECK(!schemata::verify_schema(db, model).empty());
}

/// Two constraints on the server, one conjunction in the model: the same rows
/// refused either way, and so the same schema.
inline void two_checks_match_one_conjunction(std::string_view p, std::uint16_t port,
                                             const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();

    db.execute("CREATE TABLE checked_range ("
               "  id INT NOT NULL AUTO_INCREMENT PRIMARY KEY,"
               "  x INT NOT NULL,"
               "  CONSTRAINT range_low CHECK (x >= 0),"
               "  CONSTRAINT range_high CHECK (x <= 10))");

    schemata::Model model;
    model.add<CheckedRange>();
    const auto drift = schemata::verify_schema(db, model);
    if (!drift.empty()) {
        ::sch_test::fail(__FILE__, __LINE__, "unexpected drift: " + drift.report());
    }
}

/// STRICT is SQLite's. A server's columns hold their types already, so a
/// model that asks for it gets the table it would have got anyway -- DECIMAL
/// and VARCHAR as ever, not the storage classes a STRICT table is limited to.
inline void a_strict_table_is_an_ordinary_table_on_the_server(std::string_view p,
                                                              std::uint16_t port,
                                                              const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();

    schemata::Model model;
    model.add<StrictPrice>();
    schemata::ensure_schema(db, model);

    const auto drift = schemata::verify_schema(db, model);
    if (!drift.empty()) {
        ::sch_test::fail(__FILE__, __LINE__, "unexpected drift: " + drift.report());
    }

    auto types = db.prepare("SELECT COLUMN_TYPE FROM information_schema.COLUMNS "
                            "WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'strict_prices' "
                            "ORDER BY ORDINAL_POSITION");
    std::string seen;
    while (types->step()) {
        seen += types->get_string(0) + ";";
    }
    CHECK(seen.find("decimal(10,2);") != std::string::npos);
    CHECK(seen.find("varchar(32);") != std::string::npos);
}

// ---------------------------------------------------------------------------
// Connection options

/// Options aimed at this test's scratch database, or a skip.
inline MySqlOptions scratch_options(std::string_view p, std::uint16_t port,
                                    const ScratchDatabase& s) {
    auto options = server_options(p, port);
    if (!options) {
        SKIP(std::format("SCHEMATA_TEST_{}_USER not set", p));
    }
    options->database = s.name();
    return *options;
}

inline std::string session_status(schemata::driver::Connection& db, std::string_view name) {
    auto stmt = db.prepare(std::format("SHOW SESSION STATUS LIKE '{}'", name));
    return stmt->step() ? stmt->get_string(1) : std::string{};
}

inline std::int64_t session_int(schemata::driver::Connection& db, std::string_view sql) {
    auto stmt = db.prepare(sql);
    return stmt->step() ? stmt->get_int64(0) : -1;
}

/// An UPDATE writing the values a row already holds reached that row, and
/// with found_rows the count says so -- as it does on SQLite.
inline void found_rows_counts_the_rows_an_update_matched(std::string_view p,
                                                         std::uint16_t port,
                                                         const ConnectFn& c) {
    auto s = scratch(p, port, c);
    s.db().execute("CREATE TABLE t (id INT PRIMARY KEY, v INT)");
    s.db().execute("INSERT INTO t VALUES (1, 5), (2, 5)");

    s.db().execute("UPDATE t SET v = 5");
    CHECK_EQ(s.db().affected_rows(), std::int64_t{0});

    auto options       = scratch_options(p, port, s);
    options.found_rows = true;
    auto db            = c(options);
    db->execute("UPDATE t SET v = 5");
    CHECK_EQ(db->affected_rows(), std::int64_t{2});

    auto stmt = db->prepare("UPDATE t SET v = ? WHERE id = ?");
    stmt->bind(0, std::int64_t{5});
    stmt->bind(1, std::int64_t{1});
    (void)stmt->step();
    CHECK_EQ(db->affected_rows(), std::int64_t{1});
}

/// Session statements run on connect, and again after the reset a pool does
/// on every return, which puts each session variable back to the default.
inline void session_statements_hold_across_a_reset(std::string_view p, std::uint16_t port,
                                                   const ConnectFn& c) {
    auto s       = scratch(p, port, c);
    auto options = scratch_options(p, port, s);
    options.init_statements = {"SET SESSION lock_wait_timeout = 7",
                               "SET @schemata_marker = 42"};
    auto db = c(options);

    CHECK_EQ(session_int(*db, "SELECT @@SESSION.lock_wait_timeout"), std::int64_t{7});
    CHECK_EQ(session_int(*db, "SELECT @schemata_marker"), std::int64_t{42});

    db->execute("SET SESSION lock_wait_timeout = 9");
    db->reset_session();
    CHECK_EQ(session_int(*db, "SELECT @@SESSION.lock_wait_timeout"), std::int64_t{7});
    CHECK_EQ(session_int(*db, "SELECT @schemata_marker"), std::int64_t{42});
}

/// A session statement that fails on a reset leaves the session as the server
/// would have it, not with the statements before it applied and the rest not.
inline void a_session_statement_failing_on_reset_leaves_a_plain_session(std::string_view p,
                                                                        std::uint16_t port,
                                                                        const ConnectFn& c) {
    auto s = scratch(p, port, c);
    s.db().execute("CREATE TABLE reset_probe (id INT PRIMARY KEY)");

    auto options            = scratch_options(p, port, s);
    options.init_statements = {"SET SESSION lock_wait_timeout = 7",
                               "DO (SELECT COUNT(*) FROM reset_probe)"};
    auto db = c(options);
    CHECK_EQ(session_int(*db, "SELECT @@SESSION.lock_wait_timeout"), std::int64_t{7});

    s.db().execute("DROP TABLE reset_probe");
    CHECK_THROWS_AS(db->reset_session(), schemata::connection_error);
    CHECK(session_int(*db, "SELECT @@SESSION.lock_wait_timeout") != 7);
}

inline void a_failing_session_statement_fails_the_connection(std::string_view p,
                                                             std::uint16_t port,
                                                             const ConnectFn& c) {
    auto s       = scratch(p, port, c);
    auto options = scratch_options(p, port, s);
    options.init_statements = {"SET SESSION no_such_variable_here = 1"};

    bool named = false;
    try {
        (void)c(options);
    } catch (const schemata::connection_error& e) {
        named = std::string_view{e.what()}.find("no_such_variable_here") != std::string_view::npos;
    }
    CHECK(named);
}

/// Refused before any connection is attempted, so no server is needed.
inline void a_transaction_statement_is_refused_as_a_session_statement(std::string_view,
                                                                      std::uint16_t,
                                                                      const ConnectFn& c) {
    for (const std::string_view sql : {"SET autocommit = 0", "START TRANSACTION", "BEGIN",
                                       "COMMIT", "SET SESSION completion_type = 'CHAIN'",
                                       "set @@completion_type = 1"}) {
        MySqlOptions options;
        options.host            = "host.invalid";
        options.init_statements = {std::string(sql)};
        CHECK_THROWS_AS((void)c(options), schemata::connection_error);
    }

    MySqlOptions half;
    half.host     = "host.invalid";
    half.ssl_cert = "client-cert.pem";
    CHECK_THROWS_AS((void)c(half), schemata::connection_error);
}

/// A read that outlasts its timeout ends the statement, and the connection
/// with it, instead of waiting for as long as the server takes.
inline void a_read_timeout_ends_a_statement_that_runs_long(std::string_view p,
                                                           std::uint16_t port,
                                                           const ConnectFn& c) {
    auto s       = scratch(p, port, c);
    auto options = scratch_options(p, port, s);
    options.read_timeout_seconds    = 1;
    options.connect_timeout_seconds = 5;
    auto db = c(options);

    const auto start = std::chrono::steady_clock::now();
    CHECK_THROWS_AS(db->execute("DO SLEEP(30)"), schemata::connection_error);
    const auto took = std::chrono::steady_clock::now() - start;
    CHECK(took < std::chrono::seconds(15));
    CHECK(!db->is_alive());
}

/// `required` encrypts on either archive against a server offering TLS, as
/// both test servers do.
inline void ssl_required_encrypts(std::string_view p, std::uint16_t port, const ConnectFn& c) {
    auto s       = scratch(p, port, c);
    auto options = scratch_options(p, port, s);
    options.ssl_mode = schemata::SslMode::required;
    auto db = c(options);
    CHECK(!session_status(*db, "Ssl_cipher").empty());
}

// ---------------------------------------------------------------------------
// Database creation and default collations

/// Drops one database made by a test, whatever the test does.
///
/// The same rules as ScratchDatabase: the name is generated by the caller from
/// the scratch prefix, and is checked again at the drop.
class ExtraDatabase {
public:
    ExtraDatabase(MySqlOptions options, ConnectFn connect, std::string name)
        : options_(std::move(options)), connect_(std::move(connect)), name_(std::move(name)) {
        options_.database.clear();
    }
    ExtraDatabase(const ExtraDatabase&)            = delete;
    ExtraDatabase& operator=(const ExtraDatabase&) = delete;
    ~ExtraDatabase() {
        if (!name_.starts_with(scratch_prefix)) {
            return;
        }
        try {
            auto admin = connect_(options_);
            admin->execute(std::format("DROP DATABASE IF EXISTS {}",
                                       schemata::quote_identifier(name_, admin->dialect())));
        } catch (...) {
        }
    }
    [[nodiscard]] const std::string& name() const { return name_; }

private:
    MySqlOptions options_;
    ConnectFn    connect_;
    std::string  name_;
};

inline std::string database_collation(schemata::driver::Connection& db, std::string_view name) {
    auto stmt = db.prepare("SELECT DEFAULT_COLLATION_NAME FROM information_schema.SCHEMATA "
                           "WHERE SCHEMA_NAME = ?");
    stmt->bind(0, name);
    return stmt->step() ? stmt->get_string(0) : std::string{};
}

inline std::string table_collation(schemata::driver::Connection& db, std::string_view table) {
    auto stmt = db.prepare("SELECT TABLE_COLLATION FROM information_schema.TABLES "
                           "WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = ?");
    stmt->bind(0, table);
    return stmt->step() ? stmt->get_string(0) : std::string{};
}

inline std::string column_collation(schemata::driver::Connection& db, std::string_view table,
                                    std::string_view column) {
    auto stmt = db.prepare("SELECT COLLATION_NAME FROM information_schema.COLUMNS "
                           "WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = ? "
                           "AND COLUMN_NAME = ?");
    stmt->bind(0, table);
    stmt->bind(1, column);
    return stmt->step() ? stmt->get_string(0) : std::string{};
}

inline void ensure_database_creates_and_sets_its_default(std::string_view p, std::uint16_t port,
                                                         const ConnectFn& c) {
    auto options = server_options(p, port);
    if (!options) {
        SKIP(std::format("SCHEMATA_TEST_{}_USER not set", p));
    }
    const ExtraDatabase extra(*options, c, make_scratch_name() + "_db");
    auto admin = c([&] {
        auto o = *options;
        o.database.clear();
        return o;
    }());

    auto result = schemata::ensure_database(*admin, extra.name(), "utf8mb4_bin");
    CHECK(result.created);
    CHECK_EQ(database_collation(*admin, extra.name()), std::string{"utf8mb4_bin"});

    result = schemata::ensure_database(*admin, extra.name(), "UTF8MB4_BIN");
    CHECK(!result.created);
    CHECK(!result.default_changed);

    result = schemata::ensure_database(*admin, extra.name(), "utf8mb4_general_ci");
    CHECK(result.default_changed);
    CHECK_EQ(database_collation(*admin, extra.name()), std::string{"utf8mb4_general_ci"});

    // Empty leaves an existing default alone.
    result = schemata::ensure_database(*admin, extra.name());
    CHECK(!result.created);
    CHECK(!result.default_changed);

    // Each server's own utf8mb4 default. MariaDB lists its UCA-14 names only
    // in COLLATION_CHARACTER_SET_APPLICABILITY.
    const std::string native = admin->dialect() == Dialect::mariadb ? "utf8mb4_uca1400_ai_ci"
                                                                     : "utf8mb4_0900_ai_ci";
    result = schemata::ensure_database(*admin, extra.name(), native);
    CHECK(result.default_changed);
    CHECK_EQ(database_collation(*admin, extra.name()), native);

    CHECK_THROWS_AS((void)schemata::ensure_database(*admin, extra.name(), "no_such_collation_x"),
                    schemata::schema_error);
    admin->begin();
    CHECK_THROWS_AS((void)schemata::ensure_database(*admin, extra.name()), schemata::schema_error);
    admin->rollback();
}

/// A savepoint or database name no identifier can be is the caller's mistake,
/// refused before anything is sent -- the server's own statement counters do
/// not move.
inline void a_name_no_identifier_can_be_is_refused_unsent(std::string_view p,
                                                          std::uint16_t    port,
                                                          const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE t (v INT) ENGINE=InnoDB");

    const auto counted = [&](std::string_view name) {
        return std::stoll(session_status(db, name));
    };
    const std::string nul("s\0p", 3);

    const auto savepoints = counted("Com_savepoint");
    const auto releases   = counted("Com_release_savepoint");
    const auto rollbacks  = counted("Com_rollback_to_savepoint");

    db.begin();
    db.execute("INSERT INTO t (v) VALUES (1)");
    CHECK_THROWS_AS(db.savepoint(""), schemata::query_build_error);
    CHECK_THROWS_AS(db.savepoint(nul), schemata::query_build_error);
    CHECK_THROWS_AS(db.rollback_to(""), schemata::query_build_error);
    CHECK_THROWS_AS(db.rollback_to(nul), schemata::query_build_error);
    CHECK_THROWS_AS(db.release_savepoint(""), schemata::query_build_error);
    CHECK_THROWS_AS(db.release_savepoint(nul), schemata::query_build_error);
    db.commit();

    CHECK_EQ(counted("Com_savepoint"), savepoints);
    CHECK_EQ(counted("Com_release_savepoint"), releases);
    CHECK_EQ(counted("Com_rollback_to_savepoint"), rollbacks);
    CHECK_EQ(session_int(db, "SELECT COUNT(*) FROM t"), std::int64_t{1});

    const auto creates = counted("Com_create_db");
    const auto alters  = counted("Com_alter_db");
    CHECK_THROWS_AS((void)schemata::ensure_database(db, ""), schemata::schema_error);
    CHECK_THROWS_AS((void)schemata::ensure_database(db, std::string("x\0y", 3)),
                    schemata::schema_error);
    CHECK_EQ(counted("Com_create_db"), creates);
    CHECK_EQ(counted("Com_alter_db"), alters);

    // A name with a NUL in it is printed up to the NUL, so what() still
    // carries the reason after it.
    const auto said = [](const auto& call) {
        try {
            call();
        } catch (const schemata::schema_error& e) {
            return std::string(e.what());
        }
        return std::string{};
    };
    const std::string x_nul_y("x\0y", 3);
    const auto database = said([&] { (void)schemata::ensure_database(db, x_nul_y); });
    CHECK(database.find("database 'x'") != std::string::npos);
    CHECK(database.find("contains a NUL byte") != std::string::npos);

    const auto schema = said([&] { (void)schemata::recorded_fingerprint(db, x_nul_y); });
    CHECK(schema.find("schema 'x'") != std::string::npos);
    CHECK(schema.find("contains a NUL byte") != std::string::npos);

    const schemata::Model          none;
    const schemata::SchemaBindings bound{{"world", x_nul_y}};
    const auto aliased =
        said([&] { (void)schemata::verify_schema(db, none, bound, "world"); });
    CHECK(aliased.find("the alias 'world'") != std::string::npos);
    CHECK(aliased.find("contains a NUL byte") != std::string::npos);
}

/// The finding behind the model default: a database's default collation
/// does not reach the tables ensure_schema() creates, and the model's does.
inline void a_model_default_collation_reaches_the_tables_it_creates(std::string_view p,
                                                                    std::uint16_t port,
                                                                    const ConnectFn& c) {
    auto s     = scratch(p, port, c);
    auto& db   = s.db();
    (void)schemata::ensure_database(db, s.name(), "utf8mb4_bin");

    schemata::Model plain;
    plain.add<TextDefault>();
    (void)schemata::ensure_schema(db, plain);
    CHECK(table_collation(db, "text_default") != "utf8mb4_bin");
    db.execute("DROP TABLE text_default");
    db.execute("DELETE FROM __schemata_meta");

    schemata::Model binary;
    binary.add<TextDefault>();
    binary.collation("bin", Dialect::mysql, "utf8mb4_bin")
        .collation("bin", Dialect::mariadb, "utf8mb4_bin")
        .default_collation("bin");
    (void)schemata::ensure_schema(db, binary);
    CHECK_EQ(table_collation(db, "text_default"), std::string{"utf8mb4_bin"});
    CHECK_EQ(column_collation(db, "text_default", "label"), std::string{"utf8mb4_bin"});

    const auto drift = schemata::verify_schema(db, binary);
    if (!drift.empty()) {
        ::sch_test::fail(__FILE__, __LINE__, "unexpected drift: " + drift.report());
    }
}

// ---------------------------------------------------------------------------
// A named schema, on a connection whose own is another

inline std::string current_schema(schemata::driver::Connection& db) {
    auto stmt = db.prepare("SELECT DATABASE()");
    return stmt->step() && !stmt->is_null(0) ? stmt->get_string(0) : std::string{};
}

inline bool schema_has_table(schemata::driver::Connection& db, std::string_view schema,
                             std::string_view table) {
    auto stmt = db.prepare("SELECT 1 FROM information_schema.TABLES "
                           "WHERE TABLE_SCHEMA = ? AND TABLE_NAME = ?");
    stmt->bind(0, schema);
    stmt->bind(1, table);
    return stmt->step();
}

inline void a_named_schema_is_ensured_without_moving_the_session(std::string_view p,
                                                                 std::uint16_t port,
                                                                 const ConnectFn& c) {
    auto        s  = scratch(p, port, c);
    auto&       db = s.db();
    const auto  options = scratch_options(p, port, s);
    const ExtraDatabase y(options, c, make_scratch_name() + "_y");
    (void)schemata::ensure_database(db, y.name());

    schemata::Model model;
    model.add<TextDefault>();

    schemata::DiffOptions target;
    target.schema = y.name();
    const auto first = schemata::ensure_schema(db, model, target);
    CHECK(!first.skipped_by_fingerprint);
    CHECK_EQ(current_schema(db), s.name());
    CHECK(schema_has_table(db, y.name(), "text_default"));
    CHECK(schema_has_table(db, y.name(), "__schemata_meta"));
    CHECK(!schema_has_table(db, s.name(), "text_default"));

    // The ledger and the reader follow the argument, and the session's own
    // schema still reads as what it is.
    CHECK_EQ(schemata::recorded_fingerprint(db, y.name()), model.fingerprint(db.dialect()));
    CHECK(schemata::recorded_fingerprint(db).empty());
    CHECK(schemata::read_schema(db, y.name()).find("text_default") != nullptr);
    CHECK(schemata::read_schema(db).find("text_default") == nullptr);
    CHECK(schemata::verify_schema(db, model, {}, y.name()).empty());
    CHECK_EQ(current_schema(db), s.name());

    // By alias, the fast path answers for the same schema.
    schemata::DiffOptions by_alias;
    by_alias.schema_bindings = {{"world", y.name()}};
    by_alias.schema          = "world";
    CHECK(schemata::ensure_schema(db, model, by_alias).skipped_by_fingerprint);
    CHECK_EQ(current_schema(db), s.name());

    // A schema the server does not have is refused by name, and the session
    // stays where it was.
    schemata::DiffOptions missing;
    missing.schema = "schemata_test_no_such_schema";
    bool named = false;
    try {
        (void)schemata::ensure_schema(db, model, missing);
    } catch (const schemata::schema_error& e) {
        named = std::string_view{e.what()}.find("schemata_test_no_such_schema") !=
                std::string_view::npos;
    }
    CHECK(named);
    CHECK_EQ(current_schema(db), s.name());

    // A failure inside the call puts the session back too.
    CHECK_THROWS_AS((void)schemata::migrate(
                        db, {schemata::Migration{"0001_bad", "", {"INSERT INTO no_such_table VALUES (1)"}}},
                        [&] {
                            schemata::MigrateOptions o;
                            o.schema = y.name();
                            return o;
                        }()),
                    schemata::database_error);
    CHECK_EQ(current_schema(db), s.name());
}

inline void two_schemas_keep_their_own_migration_history(std::string_view p, std::uint16_t port,
                                                         const ConnectFn& c) {
    auto        s  = scratch(p, port, c);
    auto&       db = s.db();
    const auto  options = scratch_options(p, port, s);
    const ExtraDatabase y(options, c, make_scratch_name() + "_y");
    const ExtraDatabase z(options, c, make_scratch_name() + "_z");
    (void)schemata::ensure_database(db, y.name());
    (void)schemata::ensure_database(db, z.name());

    const std::vector<schemata::Migration> world{
        schemata::Migration{"0001_items", "", {"CREATE TABLE items (id INT PRIMARY KEY)"}}};
    const std::vector<schemata::Migration> player{
        schemata::Migration{"0001_chars", "", {"CREATE TABLE chars (id INT PRIMARY KEY)"}},
        schemata::Migration{"0002_seed", "", {"INSERT INTO chars VALUES (1)"}}};

    schemata::MigrateOptions into_y;
    into_y.schema = y.name();
    schemata::MigrateOptions into_z;
    into_z.schema = z.name();
    CHECK_EQ(schemata::migrate(db, world, into_y).applied.size(), std::size_t{1});
    CHECK_EQ(schemata::migrate(db, player, into_z).applied.size(), std::size_t{2});
    CHECK_EQ(current_schema(db), s.name());

    CHECK(schema_has_table(db, y.name(), "items"));
    CHECK(!schema_has_table(db, y.name(), "chars"));
    CHECK(schema_has_table(db, z.name(), "chars"));

    const auto y_history = schemata::applied_migrations(db, y.name());
    const auto z_history = schemata::applied_migrations(db, z.name());
    CHECK_EQ(y_history.size(), std::size_t{1});
    CHECK_EQ(z_history.size(), std::size_t{2});
    CHECK(schemata::applied_migrations(db).empty());
    CHECK(schemata::pending_migrations(db, player, z.name()).empty());
    CHECK_EQ(schemata::pending_migrations(db, player, y.name()).size(), std::size_t{2});
    CHECK_EQ(current_schema(db), s.name());

    // What each schema recorded that a list does not name is its own too: y
    // ran nothing of `player`, so its one row is missing from that list, and
    // z's two are named by it. Read and refused in the target, and the
    // session left where it was.
    CHECK(schemata::missing_migrations(db, player, {}, z.name()).empty());
    const auto y_missing = schemata::missing_migrations(db, player, {}, y.name());
    CHECK_EQ(y_missing.size(), std::size_t{1});
    CHECK_EQ(y_missing.front().id, std::string{"0001_items"});
    CHECK(schemata::missing_migrations(db, player, {"0001_items"}, y.name()).empty());
    CHECK(schemata::missing_migrations(db, player).empty());
    auto strict_z           = into_z;
    strict_z.refuse_missing = true;
    CHECK(schemata::migrate(db, player, strict_z).applied.empty());
    auto strict_y           = into_y;
    strict_y.refuse_missing = true;
    strict_y.dry_run        = true;
    try {
        (void)schemata::migrate(db, player, strict_y);
        CHECK(false);
    } catch (const schemata::migration_history_error& e) {
        CHECK(e.kind() == schemata::MigrationRefusal::missing);
        CHECK_EQ(e.id(), std::string{"0001_items"});
    }
    CHECK_EQ(current_schema(db), s.name());

    // A real run, refused in the target under its lock: nothing of the list
    // has run there, and the session is back where it was.
    strict_y.dry_run = false;
    try {
        (void)schemata::migrate(db, player, strict_y);
        CHECK(false);
    } catch (const schemata::migration_history_error& e) {
        CHECK(e.kind() == schemata::MigrationRefusal::missing);
        CHECK_EQ(e.id(), std::string{"0001_items"});
    }
    CHECK_EQ(current_schema(db), s.name());
    CHECK(!schema_has_table(db, y.name(), "chars"));
    CHECK_EQ(schemata::applied_migrations(db, y.name()).size(), std::size_t{1});

    // An empty list reads the target's history too, and is refused by it.
    try {
        (void)schemata::migrate(db, {}, strict_y);
        CHECK(false);
    } catch (const schemata::migration_history_error& e) {
        CHECK(e.kind() == schemata::MigrationRefusal::missing);
        CHECK_EQ(e.id(), std::string{"0001_items"});
    }
    CHECK_EQ(current_schema(db), s.name());

    // Vouched for, the empty list is the no-op it always was, in the target.
    strict_y.known_ids = {"0001_items"};
    CHECK(schemata::migrate(db, {}, strict_y).applied.empty());
    CHECK_EQ(current_schema(db), s.name());
}

/// MySQL cannot put a session back to having no default schema, so a
/// connection without one is refused a target rather than left in it.
inline void a_target_schema_needs_a_session_schema_to_return_to(std::string_view p,
                                                                std::uint16_t port,
                                                                const ConnectFn& c) {
    auto s       = scratch(p, port, c);
    auto options = scratch_options(p, port, s);
    options.database.clear();
    auto admin = c(options);

    schemata::Model model;
    model.add<TextDefault>();
    schemata::DiffOptions target;
    target.schema = s.name();
    CHECK_THROWS_AS((void)schemata::ensure_schema(*admin, model, target), schemata::schema_error);
    CHECK(current_schema(*admin).empty());
}

/// A caller's transaction the server ended during a targeted call -- here a
/// COMMIT sent as SQL, standing in for a deadlock -- has every later statement
/// refused by the transaction watch. The `USE` that puts the session back is
/// not one of them.
inline void a_lost_transaction_still_gets_its_schema_back(std::string_view p,
                                                          std::uint16_t port,
                                                          const ConnectFn& c) {
    auto        s  = scratch(p, port, c);
    auto&       db = s.db();
    const auto  options = scratch_options(p, port, s);
    const ExtraDatabase y(options, c, make_scratch_name() + "_y");
    (void)schemata::ensure_database(db, y.name());

    db.begin();
    {
        const schemata::detail::TargetSchema target(db, y.name());
        CHECK_EQ(current_schema(db), y.name());
        CHECK_THROWS_AS(db.execute("COMMIT"), schemata::query_error);
        CHECK_THROWS_AS(db.execute("SELECT 1"), schemata::query_build_error);
    }
    CHECK(db.in_transaction());
    db.rollback();
    CHECK_EQ(current_schema(db), s.name());
}

/// The lock is released by the name it was taken under, whichever schema the
/// session is in by then.
inline void the_schema_lock_is_released_by_the_name_it_was_taken_under(std::string_view p,
                                                                       std::uint16_t port,
                                                                       const ConnectFn& c) {
    auto        s  = scratch(p, port, c);
    auto&       db = s.db();
    const auto  options = scratch_options(p, port, s);
    const ExtraDatabase y(options, c, make_scratch_name() + "_y");
    (void)schemata::ensure_database(db, y.name());

    const auto lock_of = [&](const std::string& schema) {
        auto stmt = db.prepare("SELECT IS_USED_LOCK(CONCAT('schemata_migrate_', MD5(?)))");
        stmt->bind(0, std::string_view{schema});
        return stmt->step() && !stmt->is_null(0);
    };
    {
        const schemata::detail::SchemaLock lock(db, 5, "testing");
        CHECK(lock_of(s.name()));
        db.execute("USE " + y.name());
    }
    db.execute("USE " + s.name());
    CHECK(!lock_of(s.name()));
}

inline void schema_and_table_exists_look_in_a_named_schema(std::string_view p,
                                                           std::uint16_t port,
                                                           const ConnectFn& c) {
    auto        s  = scratch(p, port, c);
    auto&       db = s.db();
    auto        options = scratch_options(p, port, s);
    const ExtraDatabase y(options, c, make_scratch_name() + "_y");

    CHECK(schemata::schema_exists(db, s.name()));
    CHECK(!schemata::schema_exists(db, y.name()));
    (void)schemata::ensure_database(db, y.name());
    CHECK(schemata::schema_exists(db, y.name()));

    db.execute("CREATE TABLE " + y.name() + ".te_remote (id INT PRIMARY KEY)");
    CHECK(schemata::table_exists(db, "te_remote", y.name()));
    CHECK(!schemata::table_exists(db, "te_remote"));
    CHECK(!schemata::table_exists(db, "te_remote", "schemata_test_no_such_schema"));
    CHECK_EQ(current_schema(db), s.name());

    // No default schema: one has to be named.
    options.database.clear();
    auto bare = c(options);
    CHECK(schemata::table_exists(*bare, "te_remote", y.name()));
    CHECK_THROWS_AS((void)schemata::table_exists(*bare, "te_remote"), schemata::schema_error);
}

/// The statements a call sends, as the server counts them: `Questions`,
/// which counts each Execute and leaves out a Prepare and a Close. The read
/// that reports the count is counted too, once for each measurement.
inline std::int64_t statements_sent(schemata::driver::Connection& db,
                                    const std::function<void()>&  call) {
    const auto questions = [&] { return std::stoll(session_status(db, "Questions")); };
    const auto before    = questions();
    call();
    return questions() - before - 1;
}

/// read_schema() reads each catalog once for the whole schema, so what it
/// sends does not grow with the tables: 28 tables read a table at a time cost
/// the pilot 117 statements and 90 ms (R43). Nine on MySQL, the CHECKs read
/// from two catalogs, and eight on MariaDB, for three tables and for fifteen,
/// each with a unique index, a CHECK and all but the first a foreign key.
inline void read_schema_sends_as_many_statements_for_fifteen_tables_as_for_three(
    std::string_view p, std::uint16_t port, const ConnectFn& c) {
    const auto sent = [&](int count) {
        auto  s  = scratch(p, port, c);
        auto& db = s.db();
        for (int n = 0; n < count; ++n) {
            db.execute(std::format(
                "CREATE TABLE rs_t{0} (id BIGINT NOT NULL PRIMARY KEY, code VARCHAR(16) NOT "
                "NULL, parent_id BIGINT NULL, UNIQUE KEY UX_rs_t{0}_code (code), CONSTRAINT "
                "CK_rs_t{0}_code CHECK (code <> ''){1})",
                n,
                n == 0 ? std::string{}
                       : std::format(", CONSTRAINT FK_rs_t{} FOREIGN KEY (parent_id) "
                                     "REFERENCES rs_t{} (id)",
                                     n, n - 1)));
        }
        schemata::SchemaSnapshot snapshot;
        const auto statements =
            statements_sent(db, [&] { snapshot = schemata::read_schema(db); });
        CHECK_EQ(snapshot.tables.size(), static_cast<std::size_t>(count));
        for (const auto& table : snapshot.tables) {
            CHECK_EQ(table.checks.size(), std::size_t{1});
            CHECK_EQ(table.foreign_keys.size(), std::size_t{table.name == "rs_t0" ? 0u : 1u});
            CHECK(table.find_index(std::format("UX_{}_code", table.name)) != nullptr);
            CHECK(table.find_column("id") != nullptr && table.find_column("id")->primary_key);
        }
        return statements;
    };
    const auto three   = sent(3);
    const auto fifteen = sent(15);
    CHECK_EQ(three, fifteen);
    CHECK_EQ(three, std::int64_t{p == "MYSQL" ? 9 : 8});
}

/// list_tables() is the names read_schema() reads, in its order, in one
/// statement: base tables, a system-versioned one on MariaDB, and never a
/// view, a sequence or the library's bookkeeping. A named schema is bound,
/// the session stays where it is, and one the server has no schema by is
/// refused as read_schema() refuses it.
inline void list_tables_names_what_read_schema_reads_in_one_statement(std::string_view p,
                                                                     std::uint16_t    port,
                                                                     const ConnectFn& c) {
    auto        s       = scratch(p, port, c);
    auto&       db      = s.db();
    auto        options = scratch_options(p, port, s);
    const ExtraDatabase y(options, c, make_scratch_name() + "_y");
    (void)schemata::ensure_database(db, y.name());

    const auto names = [](const schemata::SchemaSnapshot& snapshot) {
        std::vector<std::string> out;
        for (const auto& table : snapshot.tables) {
            out.push_back(table.name);
        }
        return out;
    };
    const auto listed = [&](std::string_view schema) {
        std::vector<std::string> out;
        CHECK_EQ(statements_sent(db, [&] { out = schemata::list_tables(db, schema); }),
                 std::int64_t{1});
        return out;
    };

    // An empty schema has no tables, and is there.
    CHECK(listed(y.name()).empty());

    for (const auto& schema : {s.name(), y.name()}) {
        db.execute(std::format("CREATE TABLE {}.lt_b (id INT PRIMARY KEY)", schema));
        db.execute(std::format("CREATE TABLE {0}.lt_a (id INT PRIMARY KEY, b INT, CONSTRAINT "
                               "FK_lt_a_b_{1} FOREIGN KEY (b) REFERENCES {0}.lt_b (id))",
                               schema, schema == s.name() ? "s" : "y"));
        db.execute(std::format("CREATE TABLE {}.__schemata_lt (id INT PRIMARY KEY)", schema));
        db.execute(std::format("CREATE VIEW {}.lt_view AS SELECT id FROM {}.lt_a", schema,
                               schema));
        if (db.dialect() == schemata::Dialect::mariadb) {
            db.execute(std::format(
                "CREATE TABLE {}.lt_versioned (id INT PRIMARY KEY) WITH SYSTEM VERSIONING",
                schema));
            db.execute(std::format("CREATE SEQUENCE {}.lt_sequence", schema));
        }
    }
    (void)schemata::ensure_schema(db, schemata::Model{});  // the bookkeeping tables

    const std::vector<std::string> expected =
        db.dialect() == schemata::Dialect::mariadb
            ? std::vector<std::string>{"lt_a", "lt_b", "lt_versioned"}
            : std::vector<std::string>{"lt_a", "lt_b"};
    const auto own = listed({});
    CHECK(own == expected);
    CHECK(own == names(schemata::read_schema(db)));
    const auto other = listed(y.name());
    CHECK(other == expected);
    CHECK(other == names(schemata::read_schema(db, y.name())));
    CHECK(listed(s.name()) == own);
    CHECK_EQ(current_schema(db), s.name());

    std::string said;
    try {
        (void)schemata::list_tables(db, "schemata_test_no_such_schema");
    } catch (const schemata::schema_error& e) {
        said = e.what();
    }
    CHECK(said.find("there is no schema 'schemata_test_no_such_schema'") != std::string::npos);
    CHECK_THROWS_AS((void)schemata::list_tables(db, std::string_view("a\0b", 3)),
                    schemata::schema_error);

    // Nothing is switched, so a connection with no default schema may name one,
    // and has no tables of its own.
    options.database.clear();
    auto bare = c(options);
    CHECK(schemata::list_tables(*bare, y.name()) == expected);
    CHECK(schemata::list_tables(*bare).empty());
}

/// A named schema is found as the server finds a database, by list_tables()
/// and read_schema() alike. `café` does not make `cafe` a schema, though
/// information_schema's collation ignores accents on MariaDB, and both refuse
/// it with the one schema_error. And a server folding names folds them by its
/// own character set, so `x_Ö` is `x_ö` -- which list_tables(), folding A-Z
/// alone, refused as no schema at all.
inline void a_named_schema_is_found_as_the_server_finds_a_database(std::string_view p,
                                                                   std::uint16_t    port,
                                                                   const ConnectFn& c) {
    auto        s       = scratch(p, port, c);
    auto&       db      = s.db();
    auto        options = scratch_options(p, port, s);
    const auto  base    = make_scratch_name();
    const ExtraDatabase accented(options, c, base + "_caf\xC3\xA9");
    (void)schemata::ensure_database(db, accented.name());
    db.execute(std::format("CREATE TABLE {}.fs_a (id INT PRIMARY KEY)",
                           schemata::quote_identifier(accented.name(), db.dialect())));

    const auto plain   = base + "_cafe";
    const auto refused = [&](const std::function<void()>& call) {
        std::string said;
        try {
            call();
        } catch (const schemata::schema_error& e) {
            said = e.what();
        }
        return said.find(std::format("there is no schema '{}'", plain)) != std::string::npos;
    };
    CHECK(refused([&] { (void)schemata::read_schema(db, plain); }));
    CHECK(refused([&] { (void)schemata::list_tables(db, plain); }));
    CHECK_EQ(current_schema(db), s.name());

    std::int64_t folds = 0;
    {
        auto stmt = db.prepare("SELECT @@lower_case_table_names");
        CHECK(stmt->step());
        folds = stmt->get_int64(0);
    }
    if (folds == 0) {
        SKIP("this server keeps database names as written, so nothing is folded");
    }

    const ExtraDatabase lower(options, c, base + "_\xC3\xB6");
    (void)schemata::ensure_database(db, lower.name());
    db.execute(std::format("CREATE TABLE {}.fs_b (id INT PRIMARY KEY)",
                           schemata::quote_identifier(lower.name(), db.dialect())));

    const auto upper  = base + "_\xC3\x96";
    const auto listed = schemata::list_tables(db, upper);
    CHECK(listed == std::vector<std::string>{"fs_b"});
    std::vector<std::string> read;
    for (const auto& table : schemata::read_schema(db, upper).tables) {
        read.push_back(table.name);
    }
    CHECK(listed == read);
    CHECK_EQ(current_schema(db), s.name());
}

/// A unique index is named within its table, and on MySQL a CHECK within the
/// schema, so one table's unique index may share another table's CHECK name,
/// and TABLE_CONSTRAINTS lists both under it. The CHECK is read as the second
/// table's alone: matched by name only, MySQL's first table held it too (R43).
inline void a_unique_index_sharing_a_checks_name_holds_no_check(std::string_view p,
                                                               std::uint16_t    port,
                                                               const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE sn_t1 (id INT PRIMARY KEY, code VARCHAR(8) NOT NULL, "
               "UNIQUE KEY X_shared (code))");
    db.execute("CREATE TABLE sn_t2 (id INT PRIMARY KEY, n INT NOT NULL, "
               "CONSTRAINT X_shared CHECK (n > 0))");

    const auto snapshot = schemata::read_schema(db);
    CHECK_EQ(snapshot.tables.size(), std::size_t{2});
    for (const auto& table : snapshot.tables) {
        if (table.name == "sn_t1") {
            CHECK(table.checks.empty());
            CHECK(table.find_index("X_shared") != nullptr);
        } else {
            CHECK_EQ(table.name, std::string("sn_t2"));
            CHECK_EQ(table.checks.size(), std::size_t{1});
            CHECK(table.find_index("X_shared") == nullptr);
        }
    }
}

/// A reused statement is one Execute per run: reset() asks nothing of the
/// server, so re-running one costs a round trip rather than two.
inline void rerunning_a_statement_sends_no_reset(std::string_view p, std::uint16_t port,
                                                 const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE rr (id INT PRIMARY KEY, v INT)");

    const auto resets = [&] { return std::stoll(session_status(db, "Com_stmt_reset")); };
    const auto before = resets();

    auto insert = db.prepare("INSERT INTO rr (id, v) VALUES (?, ?)");
    for (std::int64_t i = 1; i <= 3; ++i) {
        insert->bind(0, i);
        insert->bind(1, i * 10);
        CHECK(!insert->step());
        insert->reset();
    }
    auto select = db.prepare("SELECT v FROM rr WHERE id = ?");
    for (std::int64_t i = 1; i <= 3; ++i) {
        select->bind(0, i);
        CHECK(select->step());
        CHECK_EQ(select->get_int64(0), i * 10);
        select->reset();
    }
    // Reset partway through a result, which is what a cache does with a
    // statement whose caller stopped reading.
    auto all = db.prepare("SELECT id FROM rr ORDER BY id");
    CHECK(all->step());
    all->reset();
    CHECK(all->step());
    CHECK_EQ(all->get_int64(0), std::int64_t{1});
    all->reset();

    CHECK_EQ(resets(), before);
}

/// Prepare, Execute and Close counts for this session, read in one statement.
/// The read is itself a Prepare and an Execute, counted in what it returns,
/// and a Close counted by the next read.
struct StmtCounts {
    std::int64_t prepares = 0;
    std::int64_t executes = 0;
    std::int64_t closes   = 0;
};
inline StmtCounts stmt_counts(schemata::driver::Connection& db) {
    auto stmt = db.prepare("SHOW SESSION STATUS WHERE Variable_name IN "
                           "('Com_stmt_prepare', 'Com_stmt_execute', 'Com_stmt_close')");
    StmtCounts out;
    while (stmt->step()) {
        const auto name  = stmt->get_string(0);
        const auto value = std::stoll(stmt->get_string(1));
        if (name == "Com_stmt_prepare") {
            out.prepares = value;
        } else if (name == "Com_stmt_execute") {
            out.executes = value;
        } else {
            out.closes = value;
        }
    }
    return out;
}

/// With the cache on, one Prepare per SQL text and then only Executes; the
/// bound and the idle time close statements on the server; a session reset
/// empties it, and the next run prepares again.
inline void the_statement_cache_prepares_once(std::string_view p, std::uint16_t port,
                                              const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE sc (id INT PRIMARY KEY, v INT)");
    schemata::driver::StatementCacheOptions cache;
    cache.max_statements = 2;
    db.set_statement_cache(cache);

    const auto a = stmt_counts(db);
    for (std::int64_t i = 1; i <= 3; ++i) {
        (void)schemata::execute_sql(db, "INSERT INTO sc (id, v) VALUES (?, ?)",
                                    {schemata::Value(i), schemata::Value(i)});
    }
    const auto b = stmt_counts(db);
    CHECK_EQ(b.prepares - a.prepares, std::int64_t{1 + 1});
    CHECK_EQ(b.executes - a.executes, std::int64_t{3 + 1});
    CHECK_EQ(b.closes - a.closes, std::int64_t{0 + 1});

    // A third text evicts the least recently used, closing it on the server.
    (void)schemata::execute_sql(db, "UPDATE sc SET v = v + 1 WHERE id = ?",
                                {schemata::Value(std::int64_t{1})});
    (void)schemata::execute_sql(db, "DELETE FROM sc WHERE id = ?",
                                {schemata::Value(std::int64_t{3})});
    const auto d = stmt_counts(db);
    CHECK_EQ(d.prepares - b.prepares, std::int64_t{2 + 1});
    CHECK_EQ(d.closes - b.closes, std::int64_t{1 + 1});
    CHECK_EQ(db.cached_statements(), std::size_t{2});

    // Idle past max_idle: closed when the connection is next asked.
    cache.max_idle = std::chrono::seconds(0);
    db.set_statement_cache(cache);
    (void)schemata::execute_sql(db, "UPDATE sc SET v = v + 1 WHERE id = ?",
                                {schemata::Value(std::int64_t{2})});
    const auto e = stmt_counts(db);
    CHECK_EQ(e.closes - d.closes, std::int64_t{2 + 1});

    // A session reset drops them on the server; the cache is emptied with it,
    // and the next run prepares instead of failing.
    cache.max_idle = std::chrono::seconds(300);
    db.set_statement_cache(cache);
    (void)schemata::execute_sql(db, "UPDATE sc SET v = v + 1 WHERE id = ?",
                                {schemata::Value(std::int64_t{2})});
    db.reset_session();
    CHECK_EQ(db.cached_statements(), std::size_t{0});
    (void)schemata::execute_sql(db, "UPDATE sc SET v = v + 1 WHERE id = ?",
                                {schemata::Value(std::int64_t{2})});
    CHECK_EQ(session_int(db, "SELECT v FROM sc WHERE id = 2"), std::int64_t{5});
}

/// A pool told to keep the session keeps the cache across a return.
inline void a_pool_keeping_sessions_keeps_prepared_statements(std::string_view p,
                                                              std::uint16_t port,
                                                              const ConnectFn& c) {
    auto       s       = scratch(p, port, c);
    const auto options = scratch_options(p, port, s);
    s.db().execute("CREATE TABLE sc (id INT PRIMARY KEY, v INT)");
    s.db().execute("INSERT INTO sc VALUES (1, 1)");

    schemata::PoolOptions pool_options;
    pool_options.max_size                       = 1;
    pool_options.reset_session_on_return        = false;
    pool_options.statement_cache.max_statements = 8;
    schemata::ConnectionPool pool([&] { return c(options); }, pool_options);

    const std::string_view sql = "UPDATE sc SET v = v + 1 WHERE id = ?";
    {
        auto lease = pool.acquire();
        (void)schemata::execute_sql(*lease, sql, {schemata::Value(std::int64_t{1})});
    }
    auto       lease  = pool.acquire();
    const auto before = stmt_counts(*lease);
    (void)schemata::execute_sql(*lease, sql, {schemata::Value(std::int64_t{1})});
    const auto after = stmt_counts(*lease);
    CHECK_EQ(after.prepares - before.prepares, std::int64_t{0 + 1});
    CHECK_EQ(after.executes - before.executes, std::int64_t{1 + 1});
}

/// A cached statement run again after its table changed reads the result as
/// the server now describes it: a column retyped, and one more under
/// `SELECT *`. The DDL comes from another connection, since DDL through this
/// one would empty the cache.
inline void a_cached_statement_reads_the_table_as_it_is_now(std::string_view p,
                                                            std::uint16_t port,
                                                            const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE t (id INT PRIMARY KEY, price INT)");
    db.execute("INSERT INTO t VALUES (1, 12)");
    auto elsewhere = c(scratch_options(p, port, s));
    schemata::driver::StatementCacheOptions cache;
    cache.max_statements = 4;
    db.set_statement_cache(cache);

    const auto price = [&] {
        auto stmt = db.prepare_cached("SELECT price FROM t WHERE id = 1");
        CHECK(stmt->step());
        return stmt->get_string(0);
    };
    CHECK_EQ(price(), std::string{"12"});
    elsewhere->execute("ALTER TABLE t MODIFY price DECIMAL(10,2)");
    db.execute("UPDATE t SET price = 12.50 WHERE id = 1");
    CHECK_EQ(db.cached_statements(), std::size_t{1});
    CHECK_EQ(price(), std::string{"12.50"});
    {
        auto stmt = db.prepare_cached("SELECT price FROM t WHERE id = 1");
        CHECK(stmt->step());
        CHECK_EQ(stmt->get_double(0), 12.5);
    }

    const auto columns = [&] {
        auto stmt = db.prepare_cached("SELECT * FROM t");
        CHECK(stmt->step());
        std::vector<std::string> names;
        for (int i = 0; i < stmt->column_count(); ++i) {
            names.push_back(stmt->column_name(i) + "=" + stmt->get_string(i));
        }
        return names;
    };
    CHECK_EQ(columns().size(), std::size_t{2});
    elsewhere->execute("ALTER TABLE t ADD COLUMN note VARCHAR(10) NOT NULL DEFAULT 'x'");
    const auto now = columns();
    CHECK_EQ(now.size(), std::size_t{3});
    if (now.size() == 3) {
        CHECK_EQ(now[2], std::string{"note=x"});
    }
    CHECK_EQ(db.cached_statements(), std::size_t{2});
}

/// A statement whose run threw goes, rather than back into the cache: the
/// same INSERT after a duplicate key is prepared afresh and succeeds. So does
/// one given back while an exception unwinds past it.
inline void a_cached_statement_that_failed_is_not_kept(std::string_view p, std::uint16_t port,
                                                       const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE t (id INT PRIMARY KEY)");
    schemata::driver::StatementCacheOptions cache;
    cache.max_statements = 4;
    db.set_statement_cache(cache);

    const std::string_view insert = "INSERT INTO t (id) VALUES (?)";
    (void)schemata::execute_sql(db, insert, {schemata::Value(std::int64_t{1})});
    CHECK_EQ(db.cached_statements(), std::size_t{1});
    CHECK_THROWS_AS(
        (void)schemata::execute_sql(db, insert, {schemata::Value(std::int64_t{1})}),
        schemata::unique_violation);
    CHECK_EQ(db.cached_statements(), std::size_t{0});
    (void)schemata::execute_sql(db, insert, {schemata::Value(std::int64_t{2})});
    CHECK_EQ(session_int(db, "SELECT COUNT(*) FROM t"), std::int64_t{2});
    CHECK_EQ(db.cached_statements(), std::size_t{1});

    try {
        auto stmt = db.prepare_cached("SELECT id FROM t ORDER BY id");
        CHECK(stmt->step());
        throw std::runtime_error("the caller gave up partway");
    } catch (const std::runtime_error&) {
    }
    CHECK_EQ(db.cached_statements(), std::size_t{1});
}

/// A statement that is not a plain SELECT, whose result gained a column under
/// `SELECT *`, is not sent a second time and fails -- but the refused result
/// is read off the connection, so the next statement on it runs, and the
/// statement itself, prepared again, runs and returns the new column.
inline void a_statement_refused_for_a_new_column_leaves_the_connection_usable(
    std::string_view p, std::uint16_t port, const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE t (id INT PRIMARY KEY, v INT)");
    db.execute("INSERT INTO t VALUES (1, 10)");

    // A WITH is not one `is_select()` sends again.
    auto stmt = db.prepare("WITH c AS (SELECT * FROM t) SELECT * FROM c");
    CHECK(stmt->step());
    CHECK_EQ(stmt->column_count(), 2);
    CHECK(!stmt->step());
    stmt->reset();

    db.execute("ALTER TABLE t ADD COLUMN note VARCHAR(10) NOT NULL DEFAULT 'x'");
    int         refused = 0;
    std::string said;
    try {
        (void)stmt->step();
    } catch (const schemata::query_error& e) {
        refused = e.native_code();
        said    = e.what();
    }
    CHECK_EQ(refused, 2057);  // CR_NEW_STMT_METADATA
    CHECK(said.find("the server ran it") != std::string::npos);
    CHECK(stmt->failed());

    CHECK_EQ(session_int(db, "SELECT 1"), std::int64_t{1});

    stmt->reset();
    CHECK(stmt->step());
    CHECK_EQ(stmt->column_count(), 3);
    CHECK_EQ(stmt->get_string(2), std::string{"x"});
    CHECK(!stmt->failed());
}

/// A column renamed through the connection that cached a `SELECT *` is named
/// anew at once: the DDL empties the cache, whether sent by `execute()` or
/// through a prepared statement. One renamed through another connection --
/// the same number of columns, of the same type -- is still named as it was
/// prepared, since neither client takes the new name from the execute, until
/// the cache is cleared and the statement prepared afresh.
inline void a_cached_statement_sees_a_rename_only_through_its_own_connection(
    std::string_view p, std::uint16_t port, const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE t (id INT PRIMARY KEY, a INT)");
    db.execute("INSERT INTO t VALUES (1, 10)");
    auto elsewhere = c(scratch_options(p, port, s));
    schemata::driver::StatementCacheOptions cache;
    cache.max_statements = 4;
    db.set_statement_cache(cache);

    const auto second = [&] {
        auto stmt = db.prepare_cached("SELECT * FROM t");
        CHECK(stmt->step());
        return stmt->column_name(1) + "=" + stmt->get_string(1);
    };
    CHECK_EQ(second(), std::string{"a=10"});
    CHECK_EQ(db.cached_statements(), std::size_t{1});

    db.execute("ALTER TABLE t RENAME COLUMN a TO b");
    CHECK_EQ(db.cached_statements(), std::size_t{0});
    CHECK_EQ(second(), std::string{"b=10"});

    {
        auto rename = db.prepare("ALTER TABLE t RENAME COLUMN b TO c");
        CHECK(!rename->step());
    }
    CHECK_EQ(db.cached_statements(), std::size_t{0});
    CHECK_EQ(second(), std::string{"c=10"});

    elsewhere->execute("ALTER TABLE t RENAME COLUMN c TO d");
    CHECK_EQ(second(), std::string{"c=10"});
    CHECK_EQ(db.cached_statements(), std::size_t{1});

    db.clear_statement_cache();
    CHECK_EQ(second(), std::string{"d=10"});
}

/// A pool keeping sessions passes a rename one lease made on to its other
/// connections, at their next checkout; `clear_statement_caches()` does the
/// same for a rename made outside the pool.
inline void a_pool_keeping_sessions_passes_a_rename_on(std::string_view p, std::uint16_t port,
                                                       const ConnectFn& c) {
    auto       s       = scratch(p, port, c);
    const auto options = scratch_options(p, port, s);
    s.db().execute("CREATE TABLE t (id INT PRIMARY KEY, a INT)");
    s.db().execute("INSERT INTO t VALUES (1, 10)");

    schemata::PoolOptions pool_options;
    pool_options.max_size                       = 2;
    pool_options.reset_session_on_return        = false;
    pool_options.statement_cache.max_statements = 4;
    schemata::ConnectionPool pool([&] { return c(options); }, pool_options);

    const auto second = [](schemata::driver::Connection& db) {
        auto stmt = db.prepare_cached("SELECT * FROM t");
        CHECK(stmt->step());
        return stmt->column_name(1) + "=" + stmt->get_string(1);
    };
    const auto both = [&](const std::string& expected) {
        auto one = pool.acquire();
        auto two = pool.acquire();
        CHECK(&*one != &*two);
        CHECK_EQ(second(*one), expected);
        CHECK_EQ(second(*two), expected);
        CHECK_EQ(one->cached_statements(), std::size_t{1});
        CHECK_EQ(two->cached_statements(), std::size_t{1});
    };
    both("a=10");

    {
        auto renaming = pool.acquire();
        renaming->execute("ALTER TABLE t RENAME COLUMN a TO b");
    }
    both("b=10");

    auto elsewhere = c(options);
    elsewhere->execute("ALTER TABLE t RENAME COLUMN b TO c");
    pool.clear_statement_caches();
    both("c=10");
}

/// MariaDB's `INSERT ... RETURNING *` over a table that gained a column is
/// refused by the client after the server ran it: the error says so, the row
/// is there, and the connection runs its next statement.
inline void a_returning_insert_refused_for_a_new_column_says_it_ran(
    std::string_view p, std::uint16_t port, const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE t (id INT PRIMARY KEY, v INT)");

    auto stmt = db.prepare("INSERT INTO t (id, v) VALUES (?, 10) RETURNING *");
    stmt->bind(0, std::int64_t{1});
    CHECK(stmt->step());
    CHECK_EQ(stmt->column_count(), 2);
    CHECK(!stmt->step());
    stmt->reset();

    db.execute("ALTER TABLE t ADD COLUMN note VARCHAR(10) NOT NULL DEFAULT 'x'");
    stmt->bind(0, std::int64_t{2});
    int         refused = 0;
    std::string said;
    try {
        (void)stmt->step();
    } catch (const schemata::query_error& e) {
        refused = e.native_code();
        said    = e.what();
    }
    CHECK_EQ(refused, 2057);  // CR_NEW_STMT_METADATA
    CHECK(said.find("the server ran it") != std::string::npos);
    CHECK(said.find("do not run it again") != std::string::npos);

    // Documented, not wished for: the refused statement did insert.
    CHECK_EQ(session_int(db, "SELECT COUNT(*) FROM t"), std::int64_t{2});
    CHECK_EQ(session_int(db, "SELECT 1"), std::int64_t{1});
}

/// The same SQL inside the loop over its own rows gets a statement of its
/// own, and both go back into the cache.
inline void the_statement_cache_lends_one_statement_per_caller(std::string_view p,
                                                               std::uint16_t port,
                                                               const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    schemata::driver::StatementCacheOptions cache;
    cache.max_statements = 4;
    db.set_statement_cache(cache);
    db.execute("CREATE TABLE sc (id INT PRIMARY KEY, v INT)");
    for (std::int64_t i = 1; i <= 3; ++i) {
        (void)schemata::execute_sql(db, "INSERT INTO sc (id, v) VALUES (?, ?)",
                                    {schemata::Value(i), schemata::Value(i * 10)});
    }
    CHECK_EQ(db.cached_statements(), std::size_t{1});

    const std::string_view sql = "SELECT v FROM sc WHERE id >= ? ORDER BY id";
    int rows = 0;
    {
        auto outer = db.prepare_cached(sql);
        outer->bind(0, std::int64_t{1});
        while (outer->step()) {
            auto inner = db.prepare_cached(sql);
            inner->bind(0, std::int64_t{3});
            CHECK(inner->step());
            CHECK_EQ(inner->get_int64(0), std::int64_t{30});
            ++rows;
        }
    }
    CHECK_EQ(rows, 3);
    CHECK_EQ(db.cached_statements(), std::size_t{2});

    // The table goes and comes back another shape, through another
    // connection, whose DDL leaves this cache as it is: the kept statement is
    // prepared again by the server and reads the new table.
    auto elsewhere = c(scratch_options(p, port, s));
    elsewhere->execute("DROP TABLE sc");
    elsewhere->execute("CREATE TABLE sc (id INT PRIMARY KEY, extra TEXT, v INT)");
    CHECK_EQ(db.cached_statements(), std::size_t{2});
    (void)schemata::execute_sql(db, "INSERT INTO sc (id, v) VALUES (?, ?)",
                                {schemata::Value(std::int64_t{7}),
                                 schemata::Value(std::int64_t{70})});
    {
        auto again = db.prepare_cached(sql);
        again->bind(0, std::int64_t{1});
        CHECK(again->step());
        CHECK_EQ(again->get_int64(0), std::int64_t{70});
    }
}

/// A statement keeps the default schema it was prepared under, so a `USE`
/// empties the cache, and the same SQL then reads the schema switched to --
/// by `execute()` and by a call aimed at another schema alike.
inline void a_cached_statement_follows_the_session_into_another_schema(std::string_view p,
                                                                       std::uint16_t port,
                                                                       const ConnectFn& c) {
    auto        s       = scratch(p, port, c);
    auto&       db      = s.db();
    const auto  options = scratch_options(p, port, s);
    const ExtraDatabase other(options, c, make_scratch_name() + "_u");
    (void)schemata::ensure_database(db, other.name());
    const auto other_name = schemata::quote_identifier(other.name(), db.dialect());
    const auto own_name   = schemata::quote_identifier(s.name(), db.dialect());
    db.execute("CREATE TABLE t (v INT)");
    db.execute("INSERT INTO t VALUES (1)");
    db.execute(std::format("CREATE TABLE {}.t (v INT)", other_name));
    db.execute(std::format("INSERT INTO {}.t VALUES (2)", other_name));

    schemata::driver::StatementCacheOptions cache;
    cache.max_statements = 4;
    db.set_statement_cache(cache);
    const auto read = [&] {
        auto stmt = db.prepare_cached("SELECT v FROM t");
        CHECK(stmt->step());
        return stmt->get_int64(0);
    };

    CHECK_EQ(read(), std::int64_t{1});
    CHECK_EQ(db.cached_statements(), std::size_t{1});
    db.execute(std::format("USE {}", other_name));
    CHECK_EQ(db.cached_statements(), std::size_t{0});
    CHECK_EQ(read(), std::int64_t{2});

    // Past a comment, in lower case.
    db.execute(std::format("/* back */ use {}", own_name));
    CHECK_EQ(read(), std::int64_t{1});

    {
        const schemata::detail::TargetSchema target(db, other.name());
        CHECK_EQ(read(), std::int64_t{2});
    }
    CHECK_EQ(read(), std::int64_t{1});
}

struct DcParent {
    std::int32_t id = 0;
    std::string  name;
};
struct DcChild {
    std::int32_t id        = 0;
    std::int32_t parent_id = 0;
};
struct CcParent {
    std::string code;
    std::string title;
    std::string kind;
    std::string label;
    std::string body;
    std::int32_t n = 0;
};
struct CcChild {
    std::int32_t id = 0;
    std::string  parent_code;
    std::string  note;
};

} // namespace sch_test::mysql_family

template <>
struct schemata::Entity<sch_test::mysql_family::DcParent> {
    static void describe(schemata::EntityBuilder<sch_test::mysql_family::DcParent>& e) {
        e.table("dcx_parent");
        SCH_KEY(e, id);
        SCH_PROP(e, name).max_length(20);
    }
};
template <>
struct schemata::Entity<sch_test::mysql_family::DcChild> {
    static void describe(schemata::EntityBuilder<sch_test::mysql_family::DcChild>& e) {
        e.table("dcx_child");
        SCH_KEY(e, id);
        SCH_PROP(e, parent_id);
        e.references({"parent_id"}, "world", "dcx_parent", {"id"});
    }
};

// Every text column but `label` names no collation, and `label` names one of
// its own; `code` is a text primary key another table's text key references.
template <>
struct schemata::Entity<sch_test::mysql_family::CcParent> {
    static void describe(schemata::EntityBuilder<sch_test::mysql_family::CcParent>& e) {
        e.table("ccx_parent");
        SCH_KEY(e, code).max_length(8);
        SCH_PROP(e, title).max_length(40).unique();
        SCH_PROP(e, kind).one_of({"a", "b"});
        SCH_PROP(e, label).max_length(20).collation("uni");
        SCH_PROP(e, body);
        SCH_PROP(e, n);
    }
};
template <>
struct schemata::Entity<sch_test::mysql_family::CcChild> {
    static void describe(schemata::EntityBuilder<sch_test::mysql_family::CcChild>& e) {
        e.table("ccx_child");
        SCH_KEY(e, id);
        SCH_PROP(e, parent_code).max_length(8);
        SCH_PROP(e, note).max_length(30);
        e.index({"note"});
        e.belongs_to<sch_test::mysql_family::CcParent>(
            &sch_test::mysql_family::CcChild::parent_code);
    }
};

namespace sch_test::mysql_family {

/// The model's default collation for a table, per server: MariaDB's under
/// one of its UCA-14 names, so the comparison is seen to hold for those too.
inline schemata::Model& with_default_collation(schemata::Model& model) {
    model.collation("dc", schemata::Dialect::mysql, "utf8mb4_0900_bin")
        .collation("dc", schemata::Dialect::mariadb, "utf8mb4_uca1400_as_cs")
        .default_collation("dc");
    return model;
}

inline std::string default_collation_for(schemata::driver::Connection& db) {
    return db.dialect() == schemata::Dialect::mysql ? "utf8mb4_0900_bin"
                                                    : "utf8mb4_uca1400_as_cs";
}

/// A table under another default than the model's is drift: reported by
/// verify_schema(), additive, and healed by ensure_schema() without touching
/// a row. Nothing else about the table is different, so nothing else moves.
inline void a_table_under_another_default_collation_is_healed(std::string_view p,
                                                              std::uint16_t port,
                                                              const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    const std::string wanted = default_collation_for(db);

    schemata::Model model;
    model.add<DcParent>();
    with_default_collation(model);

    (void)schemata::ensure_schema(db, model);
    CHECK_EQ(table_collation(db, "dcx_parent"), wanted);
    CHECK(schemata::verify_schema(db, model).empty());

    db.execute("INSERT INTO dcx_parent (id, name) VALUES (1, 'a')");
    db.execute("ALTER TABLE dcx_parent DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_general_ci");
    const auto drift = schemata::verify_schema(db, model);
    CHECK(drift.report().find("default collation of 'dcx_parent'") != std::string::npos);
    CHECK_EQ(drift.operations.size(), std::size_t{1});
    CHECK(!drift.has_destructive());

    // The recorded fingerprint still matches, so ensure_schema() would trust
    // it; a heal is asked for.
    schemata::DiffOptions heal;
    heal.ignore_fingerprint = true;
    (void)schemata::ensure_schema(db, model, heal);
    CHECK_EQ(table_collation(db, "dcx_parent"), wanted);
    CHECK_EQ(session_int(db, "SELECT COUNT(*) FROM dcx_parent"), std::int64_t{1});
    CHECK(schemata::verify_schema(db, model).empty());
}

/// Upgrading from rc.10, which hashed a model's default collation under
/// another tag and never gave a table already there the default: the record
/// it left no longer matches, so the first ensure_schema() reads the schema
/// and heals the table, and the next trusts the new record.
inline void a_default_collation_recorded_by_rc10_is_healed(std::string_view p,
                                                           std::uint16_t port,
                                                           const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    const std::string wanted = default_collation_for(db);

    schemata::Model model;
    model.add<DcParent>();
    with_default_collation(model);
    (void)schemata::ensure_schema(db, model);
    db.execute("INSERT INTO dcx_parent (id, name) VALUES (1, 'a')");
    db.execute("ALTER TABLE dcx_parent DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_general_ci");

    // What v0.1.0-rc.10 recorded for this model: its fingerprint under tag
    // "D", checked by reproducing rc.10's hash. The test passes with any
    // constant that is not the new fingerprint, so it is only as right as
    // that check was.
    //
    // v0.1.0-rc.14 hashes only the dialect's own aliases, and this model maps
    // "dc" for two, so reverting the tag in this tree no longer reproduces
    // rc.10 and this constant cannot be re-derived that way again. It stands
    // as what rc.10 wrote -- every dialect's aliases hashed, tag "D", and so
    // the same value on MySQL and on MariaDB, which is why one constant still
    // serves both. The point it makes is unchanged: a database rc.10 recorded
    // is read once more.
    const std::string rc10 = "498e767ab596e852";
    db.execute(std::format("UPDATE __schemata_meta SET `value` = '{}'"
                           " WHERE `key` = 'model_fingerprint'",
                           rc10));
    CHECK(model.fingerprint(db.dialect()) != rc10);

    const auto healed = schemata::ensure_schema(db, model);
    CHECK(!healed.skipped_by_fingerprint);
    CHECK_EQ(healed.diff.operations.size(), std::size_t{1});
    if (!healed.diff.operations.empty()) {
        CHECK(healed.diff.operations.front().kind ==
              schemata::OperationKind::alter_table_collation);
    }
    CHECK_EQ(table_collation(db, "dcx_parent"), wanted);
    CHECK_EQ(session_int(db, "SELECT COUNT(*) FROM dcx_parent"), std::int64_t{1});

    CHECK(schemata::ensure_schema(db, model).skipped_by_fingerprint);
    CHECK(schemata::verify_schema(db, model).empty());
}

/// The pilot's R25: a model with a key into another schema -- here an alias
/// bound to this one -- lost its default collation when the alias was bound,
/// and every table was created under the character set's own default.
///
/// MySQL only: MariaDB refuses a key into another schema at validate().
inline void a_default_collation_survives_schema_bindings(std::string_view p, std::uint16_t port,
                                                         const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    const std::string wanted = default_collation_for(db);

    schemata::Model model;
    model.add<DcParent>().add<DcChild>();
    with_default_collation(model);
    schemata::DiffOptions options;
    options.schema_bindings = {{"world", s.name()}};

    (void)schemata::ensure_schema(db, model, options);
    CHECK_EQ(table_collation(db, "dcx_parent"), wanted);
    CHECK_EQ(table_collation(db, "dcx_child"), wanted);
    CHECK(schemata::verify_schema(db, model, options.schema_bindings).empty());

    db.execute("ALTER TABLE dcx_child DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_general_ci");
    CHECK(schemata::verify_schema(db, model, options.schema_bindings)
              .report()
              .find("default collation of 'dcx_child'") != std::string::npos);
    schemata::DiffOptions heal = options;
    heal.ignore_fingerprint    = true;
    (void)schemata::ensure_schema(db, model, heal);
    CHECK_EQ(table_collation(db, "dcx_child"), wanted);
    CHECK(schemata::verify_schema(db, model, options.schema_bindings).empty());
}

// ---------------------------------------------------------------------------
// A column that names no collation follows the model's default (R30)

/// `ccx_parent` and `ccx_child`, whose text columns name no collation but
/// `label`'s, which names one of its own; with the model's default, or
/// without.
inline schemata::Model column_collation_model(bool with_default) {
    schemata::Model model;
    model.add<CcParent>().add<CcChild>();
    model.collation("uni", schemata::Dialect::mysql, "utf8mb4_unicode_ci")
        .collation("uni", schemata::Dialect::mariadb, "utf8mb4_unicode_ci");
    if (with_default) {
        with_default_collation(model);
    }
    return model;
}

/// Every column of the schema's tables but Schemata's own, by `table.column`,
/// with the collation the server records for it (empty where it has none).
inline std::map<std::string, std::string> column_collations(schemata::driver::Connection& db) {
    std::map<std::string, std::string> out;
    auto stmt = db.prepare("SELECT TABLE_NAME, COLUMN_NAME, COLLATION_NAME FROM "
                           "information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() "
                           "AND TABLE_NAME NOT LIKE '\\_\\_schemata\\_%'");
    while (stmt->step()) {
        out[stmt->get_string(0) + "." + stmt->get_string(1)] =
            stmt->is_null(2) ? std::string{} : stmt->get_string(2);
    }
    return out;
}

/// What rc.11 left: tables built without the model's default -- so every
/// column that names no collation took the character set's own -- whose
/// table defaults were then healed to the model's, leaving the columns where
/// they were. A row in each. Returns the collation the columns were left on.
inline std::string build_as_rc11_left_it(schemata::driver::Connection& db) {
    (void)schemata::ensure_schema(db, column_collation_model(false));
    db.execute("INSERT INTO ccx_parent (code, title, kind, label, body, n) "
               "VALUES ('p1', 'Title', 'a', 'Label', 'body', 1)");
    db.execute("INSERT INTO ccx_child (id, parent_code, note) VALUES (1, 'p1', 'note')");
    const auto old = column_collation(db, "ccx_parent", "title");
    for (const char* table : {"ccx_parent", "ccx_child"}) {
        db.execute(std::format("ALTER TABLE {} DEFAULT CHARSET=utf8mb4 COLLATE={}", table,
                               default_collation_for(db)));
    }
    return old;
}

/// The pilot's R30. rc.11 healed a table's default to the model's and left
/// its columns on the old one: a column that names no collation is now held
/// to the model's default. verify_schema() reports each, naming it and both
/// collations. The move changes no value, and the table says no two rows of
/// the parent's key collide under the new collation and no child row loses
/// its parent, so it is additive: a default ensure_schema() -- all a TEST or
/// PROD world may run -- makes it, key and all, leaving every column as a
/// fresh build of the model has it. Then nothing more.
inline void a_column_left_on_an_old_default_is_moved_onto_the_models(std::string_view p,
                                                                     std::uint16_t    port,
                                                                     const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    const std::string wanted = default_collation_for(db);
    const auto        model  = column_collation_model(true);

    const auto old = build_as_rc11_left_it(db);
    CHECK(old != wanted);
    CHECK_EQ(table_collation(db, "ccx_parent"), wanted);

    const auto drift  = schemata::verify_schema(db, model);
    const auto report = drift.report();
    for (const char* column : {"ccx_parent.code", "ccx_parent.title", "ccx_parent.kind",
                               "ccx_parent.body", "ccx_child.parent_code", "ccx_child.note"}) {
        CHECK(report.find(std::format("alter column '{}': collation {} -> {}, rebuilding "
                                      "every index over it",
                                      column, old, wanted)) != std::string::npos);
    }
    CHECK(report.find("ccx_parent.label") == std::string::npos);
    CHECK(report.find("ccx_parent.n'") == std::string::npos);
    if (drift.has_destructive()) {
        ::sch_test::fail(__FILE__, __LINE__, report);
    }

    schemata::DiffOptions plain;
    plain.ignore_fingerprint = true;
    const auto healed        = schemata::ensure_schema(db, model, plain);
    CHECK(!healed.skipped_by_fingerprint);

    // Every column as a fresh build of the same model has it.
    auto fresh = scratch(p, port, c);
    (void)schemata::ensure_schema(fresh.db(), model);
    const auto built = column_collations(fresh.db());
    CHECK_EQ(built.size(), std::size_t{9});
    CHECK(column_collations(db) == built);
    CHECK_EQ(column_collation(db, "ccx_parent", "title"), wanted);
    CHECK_EQ(column_collation(db, "ccx_parent", "label"), std::string("utf8mb4_unicode_ci"));
    CHECK_EQ(column_collation(db, "ccx_parent", "n"), std::string{});

    CHECK_EQ(session_int(db, "SELECT COUNT(*) FROM ccx_parent"), std::int64_t{1});
    CHECK_EQ(session_int(db, "SELECT COUNT(*) FROM ccx_child"), std::int64_t{1});
    CHECK(schemata::verify_schema(db, model).empty());
    CHECK(schemata::ensure_schema(db, model, plain).diff.operations.empty());
    CHECK(schemata::ensure_schema(db, model).skipped_by_fingerprint);
}

/// A database rc.11 recorded under the "D2" tag is not trusted: the
/// fingerprint moved to "D3", so the first ensure_schema() after the upgrade
/// reads the schema and finds the columns rc.11 left behind.
inline void a_default_collation_recorded_by_rc11_is_read_again(std::string_view p,
                                                               std::uint16_t    port,
                                                               const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    const std::string wanted = default_collation_for(db);
    const auto        model  = column_collation_model(true);
    (void)build_as_rc11_left_it(db);

    // What v0.1.0-rc.11 recorded for this model: its fingerprint under tag
    // "D2", checked by building this tree with the tag in model.cpp set back
    // to "D2" and printing column_collation_model(true).fingerprint(dialect).
    // The test passes with any constant that is not the new fingerprint, so
    // it is only as right as that check was.
    //
    // That recipe no longer reproduces it: v0.1.0-rc.14 hashes only the
    // dialect's own aliases, and this model maps its aliases for both servers,
    // so reverting the tag alone now gives a value rc.11 never wrote. The
    // constant stands as recorded -- every dialect's aliases, tag "D2", and
    // therefore one value on both servers -- and says what it always did: a
    // database rc.11 left under "D2" is read again rather than trusted.
    const std::string rc11 = "31d15c1aed6f4f3d";
    db.execute(std::format("UPDATE __schemata_meta SET `value` = '{}'"
                           " WHERE `key` = 'model_fingerprint'",
                           rc11));
    CHECK(model.fingerprint(db.dialect()) != rc11);

    // Read, and the columns moved by a default run: nothing collides.
    const auto healed = schemata::ensure_schema(db, model);
    CHECK(!healed.skipped_by_fingerprint);
    std::size_t moved = 0;
    for (const auto& op : healed.diff.operations) {
        moved += op.kind == schemata::OperationKind::alter_column ? 1 : 0;
        CHECK(op.kind != schemata::OperationKind::alter_table_collation);
    }
    CHECK_EQ(moved, std::size_t{6});
    CHECK_EQ(column_collation(db, "ccx_child", "parent_code"), wanted);

    CHECK(schemata::ensure_schema(db, model).skipped_by_fingerprint);
    CHECK(schemata::verify_schema(db, model).empty());
}

// ---------------------------------------------------------------------------
// A new rule the rows already meet is additive (R35), and so is a collation
// move no unique index refuses
// ---------------------------------------------------------------------------

/// `pc_parent (id)` and `pc_child (id, parent_id NULL, level)`; with `rules`,
/// the child holds `level >= 1` and `parent_id` references the parent, and
/// with `more` it gains a nullable `other_id` referencing the parent as well.
inline schemata::Model rule_model(bool rules, bool more = false) {
    const auto integer = [](std::string name, bool key, bool nullable) {
        schemata::Column c;
        c.name        = std::move(name);
        c.type        = schemata::ColumnType::int64;
        c.primary_key = key;
        c.nullable    = nullable;
        return c;
    };
    schemata::Table parent;
    parent.name    = "pc_parent";
    parent.columns = {integer("id", true, false)};

    schemata::Table child;
    child.name    = "pc_child";
    child.columns = {integer("id", true, false), integer("parent_id", false, true),
                     integer("level", false, false)};
    if (rules) {
        child.columns[2].check = "level >= 1";
        schemata::ForeignKey fk;
        fk.name               = "FK_pc_child_parent";
        fk.columns            = {"parent_id"};
        fk.referenced_table   = "pc_parent";
        fk.referenced_columns = {"id"};
        child.foreign_keys.push_back(fk);
    }
    if (more) {
        child.columns.push_back(integer("other_id", false, true));
        schemata::ForeignKey fk;
        fk.name               = "FK_pc_child_other";
        fk.columns            = {"other_id"};
        fk.referenced_table   = "pc_parent";
        fk.referenced_columns = {"id"};
        child.foreign_keys.push_back(fk);
    }
    schemata::Model model;
    model.add_table(std::move(parent));
    model.add_table(std::move(child));
    return model;
}

/// Whether `pc_child` holds a constraint of this name.
inline bool has_constraint(schemata::driver::Connection& db, std::string_view name) {
    auto stmt = db.prepare("SELECT COUNT(*) FROM information_schema.TABLE_CONSTRAINTS "
                           "WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'pc_child' "
                           "AND CONSTRAINT_NAME = ?");
    stmt->bind(0, name);
    return stmt->step() && stmt->get_int64(0) > 0;
}

/// The pilot's R35. A new CHECK and a new foreign key were destructive because
/// rows already there might break them, which refused them on a TEST or PROD
/// world for ever. The table is asked: with no row breaking either, both are
/// additive and a default ensure_schema() adds them; with one that does, the
/// run is refused naming how many rows and the first, and nothing is sent. A
/// row with a NULL in the key passes, as MATCH SIMPLE has it, and a key on a
/// column the run adds nullable breaks no row at all.
inline void a_new_rule_every_row_meets_is_additive(std::string_view p, std::uint16_t port,
                                                   const ConnectFn& c) {
    const auto build = [&](ScratchDatabase& s) {
        auto& db = s.db();
        (void)schemata::ensure_schema(db, rule_model(false));
        db.execute("INSERT INTO pc_parent (id) VALUES (1)");
        db.execute("INSERT INTO pc_child (id, parent_id, level) VALUES (1, 1, 5), "
                   "(2, NULL, 7)");
    };
    schemata::DiffOptions again;
    again.ignore_fingerprint = true;

    {
        auto  s  = scratch(p, port, c);
        auto& db = s.db();
        build(s);
        const auto drift = schemata::verify_schema(db, rule_model(true));
        CHECK_EQ(drift.operations.size(), std::size_t{2});
        if (drift.has_destructive()) {
            ::sch_test::fail(__FILE__, __LINE__, drift.report());
        }
        const auto applied = schemata::ensure_schema(db, rule_model(true), again);
        CHECK_EQ(applied.applied, std::size_t{2});
        CHECK(has_constraint(db, "FK_pc_child_parent"));
        CHECK(schemata::verify_schema(db, rule_model(true)).empty());
        CHECK(schemata::ensure_schema(db, rule_model(true), again).diff.empty());
        CHECK_THROWS_AS(db.execute("INSERT INTO pc_child (id, parent_id, level) VALUES "
                                   "(3, 99, 5)"),
                        schemata::constraint_violation);

        // A key on a column the run adds nullable: every row holds NULL in it.
        const auto more = schemata::verify_schema(db, rule_model(true, true));
        CHECK(!more.has_destructive());
        CHECK_NOTHROW(schemata::ensure_schema(db, rule_model(true, true), again));
        CHECK(has_constraint(db, "FK_pc_child_other"));
    }

    {
        // A row the CHECK refuses.
        auto  s  = scratch(p, port, c);
        auto& db = s.db();
        build(s);
        db.execute("INSERT INTO pc_child (id, parent_id, level) VALUES (3, 1, 0)");
        const auto report = schemata::verify_schema(db, rule_model(true)).report();
        CHECK(report.find("1 row(s) break CHECK (level >= 1), the first keyed (id) = ('3')") !=
              std::string::npos);
        const auto  altered = session_status(db, "Com_alter_table");
        std::string said;
        try {
            (void)schemata::ensure_schema(db, rule_model(true), again);
        } catch (const schemata::schema_error& e) {
            said = e.what();
        }
        CHECK(said.find("1 row(s) break CHECK (level >= 1)") != std::string::npos);
        CHECK_EQ(session_status(db, "Com_alter_table"), altered);
        CHECK(!has_constraint(db, "FK_pc_child_parent"));
    }

    {
        // Rows the key refuses; the one holding NULL is not among them.
        auto  s  = scratch(p, port, c);
        auto& db = s.db();
        build(s);
        db.execute("INSERT INTO pc_child (id, parent_id, level) VALUES (3, 99, 5), "
                   "(4, 98, 5)");
        std::string said;
        try {
            (void)schemata::ensure_schema(db, rule_model(true), again);
        } catch (const schemata::schema_error& e) {
            said = e.what();
        }
        CHECK(said.find("2 row(s) reference no row of 'pc_parent' (foreign key "
                        "'FK_pc_child_parent'), the first (parent_id) = ('9") !=
              std::string::npos);
        CHECK(said.find("break CHECK") == std::string::npos);
        CHECK(!has_constraint(db, "FK_pc_child_parent"));

        // Gone, and the key goes in without being asked.
        db.execute("DELETE FROM pc_child WHERE id IN (3, 4)");
        CHECK_NOTHROW(schemata::ensure_schema(db, rule_model(true), again));
        CHECK(has_constraint(db, "FK_pc_child_parent"));
    }
}

/// `cm_codes (id, code VARCHAR(16) UNIQUE COLLATE <alias>)`, the alias `ci` or
/// `bin`; `checked`, and the table holds `code IN ('a', 'b')` as well.
inline schemata::Model code_model(std::string_view alias, bool checked = false) {
    schemata::Column id;
    id.name        = "id";
    id.type        = schemata::ColumnType::int64;
    id.primary_key = true;
    schemata::Column code;
    code.name       = "code";
    code.type       = schemata::ColumnType::text;
    code.max_length = 16;
    code.unique     = true;
    code.collation  = std::string(alias);
    schemata::Table table;
    table.name    = "cm_codes";
    table.columns = {id, code};
    if (checked) {
        schemata::TableCheck known;
        known.name       = "CK_cm_codes_known";
        known.expression = "code IN ('a', 'b')";
        table.checks.push_back(known);
    }
    schemata::Model model;
    model.add_table(std::move(table));
    model.collation("ci", schemata::Dialect::mysql, "utf8mb4_0900_ai_ci")
        .collation("ci", schemata::Dialect::mariadb, "utf8mb4_general_ci")
        .collation("bin", schemata::Dialect::mysql, "utf8mb4_bin")
        .collation("bin", schemata::Dialect::mariadb, "utf8mb4_bin");
    return model;
}

/// A collation move under a unique index is additive unless the new
/// collation calls two of its rows equal: 'a' and 'A' are two codes under
/// utf8mb4_bin and one under a case-insensitive collation, and the MODIFY
/// would be refused (1062). The table is asked first; the refusal names the
/// index and how many rows, and sends nothing. The other way, nothing can
/// collide, and a default run moves it.
inline void a_collation_move_under_a_unique_index_is_refused_where_rows_collide(
    std::string_view p, std::uint16_t port, const ConnectFn& c) {
    schemata::DiffOptions again;
    again.ignore_fingerprint = true;
    {
        auto  s  = scratch(p, port, c);
        auto& db = s.db();
        (void)schemata::ensure_schema(db, code_model("bin"));
        db.execute("INSERT INTO cm_codes (id, code) VALUES (1, 'a'), (2, 'A'), (3, 'b')");
        const std::string ci = db.dialect() == schemata::Dialect::mysql ? "utf8mb4_0900_ai_ci"
                                                                        : "utf8mb4_general_ci";

        const auto drift = schemata::verify_schema(db, code_model("ci"));
        CHECK(drift.has_destructive());
        const auto named = std::format("2 row(s) hold a value another row holds under {}, in "
                                       "unique index 'UX_cm_codes_code'",
                                       ci);
        CHECK(drift.report().find(named) != std::string::npos);

        const auto  altered = session_status(db, "Com_alter_table");
        std::string said;
        try {
            (void)schemata::ensure_schema(db, code_model("ci"), again);
        } catch (const schemata::schema_error& e) {
            said = e.what();
        }
        CHECK(said.find(named) != std::string::npos);
        CHECK_EQ(session_status(db, "Com_alter_table"), altered);
        CHECK_EQ(column_collation(db, "cm_codes", "code"), std::string("utf8mb4_bin"));

        // Told to, the server refuses it all the same, the table unchanged.
        schemata::DiffOptions anyway = again;
        anyway.allow_destructive     = true;
        CHECK_THROWS_AS((void)schemata::ensure_schema(db, code_model("ci"), anyway),
                        schemata::database_error);
        CHECK_EQ(column_collation(db, "cm_codes", "code"), std::string("utf8mb4_bin"));

        // Without the collision, additive, and moved by a default run.
        db.execute("DELETE FROM cm_codes WHERE id = 2");
        CHECK(!schemata::verify_schema(db, code_model("ci")).has_destructive());
        CHECK_NOTHROW(schemata::ensure_schema(db, code_model("ci"), again));
        CHECK_EQ(column_collation(db, "cm_codes", "code"), ci);
    }
    {
        // Case-insensitive to exact: nothing equal becomes more equal.
        auto  s  = scratch(p, port, c);
        auto& db = s.db();
        (void)schemata::ensure_schema(db, code_model("ci"));
        db.execute("INSERT INTO cm_codes (id, code) VALUES (1, 'a'), (2, 'B')");
        const auto drift = schemata::verify_schema(db, code_model("bin"));
        CHECK_EQ(drift.operations.size(), std::size_t{1});
        CHECK(!drift.has_destructive());
        CHECK_NOTHROW(schemata::ensure_schema(db, code_model("bin"), again));
        CHECK_EQ(column_collation(db, "cm_codes", "code"), std::string("utf8mb4_bin"));
        CHECK(schemata::ensure_schema(db, code_model("bin"), again).diff.empty());
    }
}

/// A CHECK over a moving column compares its text under the column's
/// collation too: `'A'` is `IN ('a', 'b')` case-insensitively and not under
/// utf8mb4_bin. MySQL refuses the MODIFY (3819); MariaDB makes it, and leaves
/// a row breaking the table's own rule. The table is asked the CHECK as it
/// will read once the column has moved; the refusal names the CHECK and the
/// row and sends nothing. With no such row, the move is additive and a default
/// run makes it.
inline void a_collation_move_under_a_check_is_refused_where_a_row_breaks_it(
    std::string_view p, std::uint16_t port, const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    schemata::DiffOptions again;
    again.ignore_fingerprint = true;
    (void)schemata::ensure_schema(db, code_model("ci", true));
    db.execute("INSERT INTO cm_codes (id, code) VALUES (1, 'A'), (2, 'b')");
    const std::string ci = column_collation(db, "cm_codes", "code");

    const auto drift = schemata::verify_schema(db, code_model("bin", true));
    CHECK(drift.has_destructive());
    const auto report = drift.report();
    CHECK(report.find("1 row(s) break CHECK 'CK_cm_codes_known' (") != std::string::npos);
    CHECK(report.find(") under utf8mb4_bin, the first keyed (id) = ('1')") !=
          std::string::npos);

    const auto  altered = session_status(db, "Com_alter_table");
    std::string said;
    try {
        (void)schemata::ensure_schema(db, code_model("bin", true), again);
    } catch (const schemata::schema_error& e) {
        said = e.what();
    }
    CHECK(said.find("1 row(s) break CHECK 'CK_cm_codes_known'") != std::string::npos);
    CHECK_EQ(session_status(db, "Com_alter_table"), altered);
    CHECK_EQ(column_collation(db, "cm_codes", "code"), ci);

    // Told to, MySQL refuses it all the same, the column where it was.
    if (db.dialect() == schemata::Dialect::mysql) {
        schemata::DiffOptions anyway = again;
        anyway.allow_destructive     = true;
        CHECK_THROWS_AS((void)schemata::ensure_schema(db, code_model("bin", true), anyway),
                        schemata::database_error);
        CHECK_EQ(column_collation(db, "cm_codes", "code"), ci);
    }

    db.execute("UPDATE cm_codes SET code = 'a' WHERE id = 1");
    CHECK(!schemata::verify_schema(db, code_model("bin", true)).has_destructive());
    CHECK_NOTHROW(schemata::ensure_schema(db, code_model("bin", true), again));
    CHECK_EQ(column_collation(db, "cm_codes", "code"), std::string("utf8mb4_bin"));
    CHECK(schemata::verify_schema(db, code_model("bin", true)).empty());
}

/// Whether `cm_codes` holds a constraint of this name.
inline bool codes_constraint(schemata::driver::Connection& db, std::string_view name) {
    auto stmt = db.prepare("SELECT COUNT(*) FROM information_schema.TABLE_CONSTRAINTS "
                           "WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'cm_codes' "
                           "AND CONSTRAINT_NAME = ?");
    stmt->bind(0, name);
    return stmt->step() && stmt->get_int64(0) > 0;
}

/// A CHECK the model adds in the run that moves its column's collation is
/// added after the MODIFY, and judged under the new collation. Asked as the
/// column stood, `'A'` met `code IN ('a', 'b')` case-insensitively, the rule
/// was additive, the MODIFY committed and the ADD failed (MySQL 3819, MariaDB
/// 4025): a run made half. It is refused before anything is sent instead,
/// naming the CHECK and how many rows; with none breaking it, a default run
/// makes both. On MariaDB the same holds for the model's rule added beside a
/// CHECK the column holds as its own, which the MODIFY keeps.
inline void a_check_added_as_its_column_moves_is_asked_under_the_new_collation(
    std::string_view p, std::uint16_t port, const ConnectFn& c) {
    schemata::DiffOptions again;
    again.ignore_fingerprint = true;
    const auto model         = code_model("bin", true);
    const std::string named  = "1 row(s) break CHECK (code IN ('a', 'b')) with 'code' under "
                               "utf8mb4_bin, the first keyed (id) = ('1')";

    const auto refused_then_made = [&](schemata::driver::Connection& db) {
        const std::string ci = column_collation(db, "cm_codes", "code");
        const auto drift = schemata::verify_schema(db, model);
        CHECK(drift.has_destructive());
        CHECK(drift.report().find(named) != std::string::npos);

        const auto  altered = session_status(db, "Com_alter_table");
        std::string said;
        try {
            (void)schemata::ensure_schema(db, model, again);
        } catch (const schemata::schema_error& e) {
            said = e.what();
        }
        CHECK(said.find(named) != std::string::npos);
        CHECK_EQ(session_status(db, "Com_alter_table"), altered);
        CHECK_EQ(column_collation(db, "cm_codes", "code"), ci);
        CHECK(!codes_constraint(db, "CK_cm_codes_known"));

        // Only 'a' and 'b': additive, and a default run completes.
        db.execute("UPDATE cm_codes SET code = 'a' WHERE id = 1");
        const auto clean = schemata::verify_schema(db, model);
        if (clean.has_destructive()) {
            ::sch_test::fail(__FILE__, __LINE__, clean.report());
        }
        CHECK_NOTHROW(schemata::ensure_schema(db, model, again));
        CHECK_EQ(column_collation(db, "cm_codes", "code"), std::string("utf8mb4_bin"));
        CHECK(codes_constraint(db, "CK_cm_codes_known"));
        CHECK(schemata::verify_schema(db, model).empty());
    };
    {
        auto  s  = scratch(p, port, c);
        auto& db = s.db();
        (void)schemata::ensure_schema(db, code_model("ci"));
        db.execute("INSERT INTO cm_codes (id, code) VALUES (1, 'A'), (2, 'b')");
        refused_then_made(db);
    }
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    if (db.dialect() != schemata::Dialect::mariadb) {
        return;
    }
    db.execute("CREATE TABLE cm_codes (id BIGINT NOT NULL PRIMARY KEY, code VARCHAR(16) "
               "COLLATE utf8mb4_general_ci NOT NULL CHECK (code <> 'z'), UNIQUE KEY "
               "UX_cm_codes_code (code))");
    db.execute("INSERT INTO cm_codes (id, code) VALUES (1, 'A'), (2, 'b')");
    refused_then_made(db);
    CHECK_THROWS_AS(db.execute("INSERT INTO cm_codes (id, code) VALUES (3, 'z')"),
                    schemata::check_violation);
}

/// `cp_pairs (id, a, b)`, `a` under the collation `a_alias` names and `b`
/// under `b_alias`, the table holding `a <> b`. `gen` is utf8mb4_general_ci
/// and `uni` utf8mb4_unicode_ci on both servers.
inline schemata::Model pair_model(std::string_view a_alias, std::string_view b_alias = "gen") {
    schemata::Column id;
    id.name        = "id";
    id.type        = schemata::ColumnType::int64;
    id.primary_key = true;
    const auto text = [](std::string name, std::string_view alias) {
        schemata::Column column;
        column.name       = std::move(name);
        column.type       = schemata::ColumnType::text;
        column.max_length = 16;
        column.nullable   = true;
        column.collation  = std::string(alias);
        return column;
    };
    schemata::Table table;
    table.name    = "cp_pairs";
    table.columns = {id, text("a", a_alias), text("b", b_alias)};
    schemata::TableCheck apart;
    apart.name       = "CK_cp_pairs_apart";
    apart.expression = "a <> b";
    table.checks.push_back(apart);
    schemata::Model model;
    model.add_table(std::move(table));
    for (const auto dialect : {schemata::Dialect::mysql, schemata::Dialect::mariadb}) {
        model.collation("gen", dialect, "utf8mb4_general_ci")
            .collation("uni", dialect, "utf8mb4_unicode_ci");
    }
    return model;
}

/// A CHECK comparing a moving column with a text column that keeps another
/// collation cannot be asked under the new one. The question gives the moving
/// column an explicit collation, which wins; after the MODIFY both are the
/// columns' own, and the server refuses to compare them (1267) -- refusing the
/// MODIFY itself, on an empty table as well, where the question found nothing
/// breaking the rule and called the move additive. The move is destructive,
/// saying why, and a default run sends nothing.
inline void a_move_under_a_check_comparing_it_with_another_collation_is_not_asked(
    std::string_view p, std::uint16_t port, const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    schemata::DiffOptions again;
    again.ignore_fingerprint = true;
    (void)schemata::ensure_schema(db, pair_model("gen"));

    const auto drift = schemata::verify_schema(db, pair_model("uni"));
    CHECK(drift.has_destructive());
    const auto report = drift.report();
    CHECK(report.find("compares 'a' with 'b', which is under utf8mb4_general_ci once the run "
                      "is done") != std::string::npos);
    CHECK(report.find("(1267)") != std::string::npos);

    const auto altered = session_status(db, "Com_alter_table");
    CHECK_THROWS_AS((void)schemata::ensure_schema(db, pair_model("uni"), again),
                    schemata::schema_error);
    CHECK_EQ(session_status(db, "Com_alter_table"), altered);
    CHECK_EQ(column_collation(db, "cp_pairs", "a"), std::string("utf8mb4_general_ci"));

    // Told to, the server refuses it, the column where it was.
    schemata::DiffOptions anyway = again;
    anyway.allow_destructive     = true;
    CHECK_THROWS_AS((void)schemata::ensure_schema(db, pair_model("uni"), anyway),
                    schemata::database_error);
    CHECK_EQ(column_collation(db, "cp_pairs", "a"), std::string("utf8mb4_general_ci"));
}

/// Each collation move is a MODIFY of its own, so a CHECK naming two columns
/// that both move to one collation compares them under two while the first is
/// made: `a <> b`, both leaving utf8mb4_general_ci for utf8mb4_unicode_ci,
/// settles under one, but the MODIFY of `a` finds `b` still where it was and
/// is refused (1267), on an empty table too. Judged against the settled
/// collations alone, the moves were additive and the run failed on its first
/// statement. Both are destructive, saying why, and a default run sends
/// nothing.
inline void a_check_over_two_columns_that_both_move_is_not_asked(std::string_view p,
                                                                 std::uint16_t    port,
                                                                 const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    schemata::DiffOptions again;
    again.ignore_fingerprint = true;
    (void)schemata::ensure_schema(db, pair_model("gen"));
    const auto both = pair_model("uni", "uni");

    const auto drift = schemata::verify_schema(db, both);
    CHECK(drift.has_destructive());
    const auto report = drift.report();
    CHECK(report.find("compares 'a' with 'b', which is under utf8mb4_general_ci until its own "
                      "move") != std::string::npos);
    CHECK(report.find("(1267)") != std::string::npos);

    const auto altered = session_status(db, "Com_alter_table");
    CHECK_THROWS_AS((void)schemata::ensure_schema(db, both, again), schemata::schema_error);
    CHECK_EQ(session_status(db, "Com_alter_table"), altered);
    CHECK_EQ(column_collation(db, "cp_pairs", "a"), std::string("utf8mb4_general_ci"));
    CHECK_EQ(column_collation(db, "cp_pairs", "b"), std::string("utf8mb4_general_ci"));

    // Told to, the server refuses the first MODIFY, the columns where they were.
    schemata::DiffOptions anyway = again;
    anyway.allow_destructive     = true;
    CHECK_THROWS_AS((void)schemata::ensure_schema(db, both, anyway), schemata::database_error);
    CHECK_EQ(column_collation(db, "cp_pairs", "a"), std::string("utf8mb4_general_ci"));
    CHECK_EQ(column_collation(db, "cp_pairs", "b"), std::string("utf8mb4_general_ci"));

    // `b` retyped away from text rather than moved: under its collation until
    // it is retyped.
    auto retyped = pair_model("uni").tables().front();
    retyped.columns[2].type       = schemata::ColumnType::int64;
    retyped.columns[2].max_length = std::nullopt;
    retyped.columns[2].collation.clear();
    schemata::Model numbered;
    numbered.add_table(std::move(retyped));
    for (const auto dialect : {schemata::Dialect::mysql, schemata::Dialect::mariadb}) {
        numbered.collation("gen", dialect, "utf8mb4_general_ci")
            .collation("uni", dialect, "utf8mb4_unicode_ci");
    }
    CHECK(schemata::verify_schema(db, numbered)
              .report()
              .find("compares 'a' with 'b', which is under utf8mb4_general_ci until it is "
                    "retyped") != std::string::npos);
}

/// `cm_codes` built by hand under the case-insensitive collation, `n` beside
/// `code` and the table holding `code IN ('a', 'b') AND n > 0` as
/// `CK_cm_codes_both`; the model moves `code` to utf8mb4_bin, retires that
/// CHECK and declares `code IN ('a', 'b')` alone.
inline schemata::Model retired_codes(schemata::driver::Connection& db) {
    const std::string ci = db.dialect() == schemata::Dialect::mysql ? "utf8mb4_0900_ai_ci"
                                                                    : "utf8mb4_general_ci";
    db.execute(std::format("CREATE TABLE cm_codes (id BIGINT NOT NULL PRIMARY KEY, code "
                           "VARCHAR(16) COLLATE {} NOT NULL, n BIGINT NOT NULL, UNIQUE KEY "
                           "UX_cm_codes_code (code), CONSTRAINT CK_cm_codes_both CHECK (code "
                           "IN ('a', 'b') AND n > 0))",
                           ci));
    auto table = code_model("bin", true).tables().front();
    schemata::Column n;
    n.name = "n";
    n.type = schemata::ColumnType::int64;
    table.columns.push_back(n);
    table.retired_checks.push_back("CK_cm_codes_both");
    schemata::Model model;
    model.add_table(std::move(table));
    model.collation("bin", schemata::Dialect::mysql, "utf8mb4_bin")
        .collation("bin", schemata::Dialect::mariadb, "utf8mb4_bin");
    return model;
}

/// A rule the table already holds every row to cannot fail on one -- unless a
/// column it names moves, and the rule is added after the MODIFY. A compound
/// live CHECK retired, the model declaring part of it: `'A'` met `code IN
/// ('a', 'b')` under the old collation, the part was additive without being
/// asked, and its ADD failed once `code` was utf8mb4_bin, the run half made.
/// It is asked under the new collation, and refused before anything is sent.
inline void a_held_rule_re_added_as_its_column_moves_is_asked_under_the_new_collation(
    std::string_view p, std::uint16_t port, const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    schemata::DiffOptions again;
    again.ignore_fingerprint = true;
    const auto model         = retired_codes(db);
    db.execute("INSERT INTO cm_codes (id, code, n) VALUES (1, 'A', 1), (2, 'b', 1)");
    const std::string ci    = column_collation(db, "cm_codes", "code");
    const std::string named = "1 row(s) break CHECK (code IN ('a', 'b')) with 'code' under "
                              "utf8mb4_bin, the first keyed (id) = ('1')";

    const auto drift = schemata::verify_schema(db, model);
    CHECK(drift.has_destructive());
    CHECK(drift.report().find(named) != std::string::npos);

    const auto  altered = session_status(db, "Com_alter_table");
    std::string said;
    try {
        (void)schemata::ensure_schema(db, model, again);
    } catch (const schemata::schema_error& e) {
        said = e.what();
    }
    CHECK(said.find(named) != std::string::npos);
    CHECK_EQ(session_status(db, "Com_alter_table"), altered);
    CHECK_EQ(column_collation(db, "cm_codes", "code"), ci);
    CHECK(codes_constraint(db, "CK_cm_codes_both"));

    db.execute("UPDATE cm_codes SET code = 'a' WHERE id = 1");
    const auto clean = schemata::verify_schema(db, model);
    if (clean.has_destructive()) {
        ::sch_test::fail(__FILE__, __LINE__, clean.report());
    }
    CHECK_NOTHROW(schemata::ensure_schema(db, model, again));
    CHECK_EQ(column_collation(db, "cm_codes", "code"), std::string("utf8mb4_bin"));
    CHECK(!codes_constraint(db, "CK_cm_codes_both"));
    CHECK(codes_constraint(db, "CK_cm_codes_known"));
    CHECK(schemata::verify_schema(db, model).empty());
}

/// A CHECK the model adds on a column the run moves to another character set
/// is not asked under the new collation: the column still holds the old set,
/// and the server refuses the collation for it (1253), which left the CHECK
/// "could not be asked". It stays destructive, saying why, as the move does.
inline void a_check_added_as_its_column_changes_character_set_is_not_asked(
    std::string_view p, std::uint16_t port, const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE cm_codes (id BIGINT NOT NULL PRIMARY KEY, code VARCHAR(16) "
               "CHARACTER SET utf8mb3 COLLATE utf8mb3_general_ci NOT NULL, UNIQUE KEY "
               "UX_cm_codes_code (code))");
    db.execute("INSERT INTO cm_codes (id, code) VALUES (1, 'a')");

    const auto drift = schemata::verify_schema(db, code_model("bin", true));
    CHECK(drift.has_destructive());
    const auto report = drift.report();
    CHECK(report.find("add CHECK (code IN ('a', 'b')) to 'cm_codes' -- it names 'code', which "
                      "this run moves to another character set (utf8mb3 -> utf8mb4)") !=
          std::string::npos);
    CHECK(report.find("could not be asked") == std::string::npos);
}

/// A column retyped to text from a type that has no character set is not
/// moving between two: the CHECK the model adds on it is asked, and says
/// nothing of a move `( -> utf8mb4)`.
inline void a_check_added_as_its_column_is_retyped_to_text_names_no_character_set(
    std::string_view p, std::uint16_t port, const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE cm_codes (id BIGINT NOT NULL PRIMARY KEY, code BIGINT NOT NULL, "
               "UNIQUE KEY UX_cm_codes_code (code))");
    db.execute("INSERT INTO cm_codes (id, code) VALUES (1, 5)");

    const auto drift = schemata::verify_schema(db, code_model("bin", true));
    CHECK(drift.has_destructive());
    const auto report = drift.report();
    CHECK(report.find("another character set") == std::string::npos);
    CHECK(report.find("1 row(s) break CHECK (code IN ('a', 'b')) with 'code' under "
                      "utf8mb4_bin") != std::string::npos);
}

/// `cu_pairs (id, a, b)` under `UNIQUE (a, b)`, `a` under the collation
/// `a_alias` names and `b` under `b_alias`: `bin` is utf8mb4_bin and `gen`
/// utf8mb4_general_ci on both servers.
inline schemata::Model unique_pair_model(std::string_view a_alias, std::string_view b_alias) {
    schemata::Column id;
    id.name        = "id";
    id.type        = schemata::ColumnType::int64;
    id.primary_key = true;
    const auto text = [](std::string name, std::string_view alias) {
        schemata::Column column;
        column.name       = std::move(name);
        column.type       = schemata::ColumnType::text;
        column.max_length = 16;
        column.collation  = std::string(alias);
        return column;
    };
    schemata::Index both;
    both.name    = "UX_cu_pairs_ab";
    both.columns = {"a", "b"};
    both.unique  = true;
    schemata::Table table;
    table.name    = "cu_pairs";
    table.columns = {id, text("a", a_alias), text("b", b_alias)};
    table.indexes.push_back(both);
    schemata::Model model;
    model.add_table(std::move(table));
    for (const auto dialect : {schemata::Dialect::mysql, schemata::Dialect::mariadb}) {
        model.collation("bin", dialect, "utf8mb4_bin")
            .collation("gen", dialect, "utf8mb4_general_ci");
    }
    return model;
}

/// Each collation move is an ALTER of its own, so a unique index over two
/// moving columns compares its rows under one old and one new collation
/// between them. `('A', 'x')` and `('a', 'X')`, `a` under utf8mb4_bin and
/// `b` case-insensitive, the model swapping the two: apart once the run is
/// done, which the one question asked, and the MODIFY of `a` was refused
/// (1062), the run half made. Both moves are destructive, naming the index,
/// and a default run sends nothing.
inline void a_unique_index_over_two_moving_columns_is_not_asked(std::string_view p,
                                                                std::uint16_t    port,
                                                                const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    schemata::DiffOptions again;
    again.ignore_fingerprint = true;
    (void)schemata::ensure_schema(db, unique_pair_model("bin", "gen"));
    db.execute("INSERT INTO cu_pairs (id, a, b) VALUES (1, 'A', 'x'), (2, 'a', 'X')");
    const auto swapped = unique_pair_model("gen", "bin");

    const auto drift = schemata::verify_schema(db, swapped);
    CHECK(drift.has_destructive());
    const auto report = drift.report();
    CHECK(report.find("unique index 'UX_cu_pairs_ab' holds 'a', 'b', which this run moves "
                      "each in an ALTER of its own") != std::string::npos);
    CHECK(report.find("row(s) hold a value") == std::string::npos);

    const auto altered = session_status(db, "Com_alter_table");
    CHECK_THROWS_AS((void)schemata::ensure_schema(db, swapped, again), schemata::schema_error);
    CHECK_EQ(session_status(db, "Com_alter_table"), altered);
    CHECK_EQ(column_collation(db, "cu_pairs", "a"), std::string("utf8mb4_bin"));
    CHECK_EQ(column_collation(db, "cu_pairs", "b"), std::string("utf8mb4_general_ci"));

    // One of them moving alone is still asked, and moves.
    const auto one   = unique_pair_model("bin", "bin");
    const auto asked = schemata::verify_schema(db, one);
    if (asked.has_destructive()) {
        ::sch_test::fail(__FILE__, __LINE__, asked.report());
    }
    CHECK_NOTHROW(schemata::ensure_schema(db, one, again));
    CHECK_EQ(column_collation(db, "cu_pairs", "b"), std::string("utf8mb4_bin"));
}

/// The snapshot knows a column is generated, not what it computes, and an
/// expression over a moving column can have the MODIFY refused -- `g AS (a
/// <> b)` with `a` moving and `b` staying, 1267 -- or keep a stored value
/// computed under the old collation. A move on a table with a generated
/// column is destructive, naming it, and a default run sends nothing.
inline void a_collation_move_on_a_table_with_a_generated_column_is_not_asked(
    std::string_view p, std::uint16_t port, const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    schemata::DiffOptions again;
    again.ignore_fingerprint = true;
    db.execute("CREATE TABLE cp_pairs (id BIGINT NOT NULL PRIMARY KEY, a VARCHAR(16) COLLATE "
               "utf8mb4_general_ci NULL, b VARCHAR(16) COLLATE utf8mb4_general_ci NULL, g INT "
               "AS (a <> b) VIRTUAL)");
    auto table = pair_model("uni").tables().front();
    table.checks.clear();
    schemata::Model model;
    model.add_table(std::move(table));
    for (const auto dialect : {schemata::Dialect::mysql, schemata::Dialect::mariadb}) {
        model.collation("gen", dialect, "utf8mb4_general_ci")
            .collation("uni", dialect, "utf8mb4_unicode_ci");
    }

    const auto drift = schemata::verify_schema(db, model);
    CHECK(drift.has_destructive());
    CHECK(drift.report().find("the table has generated column(s) 'g', whose expressions are "
                              "not read") != std::string::npos);

    const auto altered = session_status(db, "Com_alter_table");
    CHECK_THROWS_AS((void)schemata::ensure_schema(db, model, again), schemata::schema_error);
    CHECK_EQ(session_status(db, "Com_alter_table"), altered);
    CHECK_EQ(column_collation(db, "cp_pairs", "a"), std::string("utf8mb4_general_ci"));
}

/// A rule on a column the run adds cannot be asked of the rows before the
/// column is there, but every row already there takes one value in it: NULL,
/// or its default. Where that is a value the rule reads as the column holds
/// it, the rule is asked with it in the column's place: a nullable column with
/// no default breaks `extra > 0` on no row, and one added `NOT NULL DEFAULT 0`
/// breaks `lvl > 0` on every row, which the refusal counts. On an empty table
/// neither breaks anything. A new key on a column the run adds with a default
/// cannot be put to the rows either, and is asked whether the table has any,
/// saying why, where the question it was asked failed on the server's own
/// "Unknown column".
inline void a_rule_on_a_column_the_run_adds_is_asked_with_the_value_the_rows_take(
    std::string_view p, std::uint16_t port, const ConnectFn& c) {
    const auto grown = [](bool extra, bool level, bool keyed) {
        const auto      base = rule_model(true);
        schemata::Model model;
        for (auto table : base.tables()) {
            if (table.name == "pc_child" && extra) {
                schemata::Column column;
                column.name     = "extra";
                column.type     = schemata::ColumnType::int64;
                column.nullable = true;
                column.check    = "extra > 0";
                table.columns.push_back(column);
            }
            if (table.name == "pc_child" && level) {
                schemata::Column column;
                column.name        = "lvl";
                column.type        = schemata::ColumnType::int64;
                column.default_sql = "0";
                column.check       = "lvl > 0";
                table.columns.push_back(column);
            }
            if (table.name == "pc_child" && keyed) {
                schemata::Column owner;
                owner.name        = "owner_id";
                owner.type        = schemata::ColumnType::int64;
                owner.default_sql = "1";
                table.columns.push_back(owner);
                schemata::ForeignKey fk;
                fk.name               = "FK_pc_child_owner";
                fk.columns            = {"owner_id"};
                fk.referenced_table   = "pc_parent";
                fk.referenced_columns = {"id"};
                table.foreign_keys.push_back(fk);
            }
            model.add_table(std::move(table));
        }
        return model;
    };
    schemata::DiffOptions again;
    again.ignore_fingerprint = true;

    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    (void)schemata::ensure_schema(db, rule_model(true));

    // Empty: nothing to break.
    const auto empty = schemata::verify_schema(db, grown(true, true, false));
    if (empty.has_destructive()) {
        ::sch_test::fail(__FILE__, __LINE__, empty.report());
    }

    db.execute("INSERT INTO pc_parent (id) VALUES (1)");
    db.execute("INSERT INTO pc_child (id, parent_id, level) VALUES (1, 1, 5), (2, 1, 7)");

    // NULL in every row, which the rule lets through.
    const auto nullable = schemata::verify_schema(db, grown(true, false, false));
    if (nullable.has_destructive()) {
        ::sch_test::fail(__FILE__, __LINE__, nullable.report());
    }
    CHECK(nullable.report().find("add CHECK (extra > 0) to 'pc_child', on column 'extra' this "
                                 "run adds") != std::string::npos);

    // 0 in every row, which it does not.
    const auto  level = schemata::verify_schema(db, grown(false, true, false));
    const auto  named = std::string("2 row(s) break CHECK (lvl > 0) with 'lvl' = 0, the first "
                                    "keyed (id) = ('1')");
    CHECK(level.has_destructive());
    CHECK(level.report().find(named) != std::string::npos);
    const auto  altered = session_status(db, "Com_alter_table");
    std::string said;
    try {
        (void)schemata::ensure_schema(db, grown(false, true, false), again);
    } catch (const schemata::schema_error& e) {
        said = e.what();
    }
    CHECK(said.find(named) != std::string::npos);
    CHECK_EQ(session_status(db, "Com_alter_table"), altered);
    CHECK(!has_constraint(db, "CK_pc_child_lvl"));

    const auto keyed = schemata::verify_schema(db, grown(false, false, true));
    CHECK(keyed.has_destructive());
    CHECK(keyed.report().find("add foreign key 'FK_pc_child_owner' on 'pc_child', on column "
                              "'owner_id' this run adds, which the rows already there take a "
                              "value in that cannot be asked about beforehand -- 2 row(s) are "
                              "already there to take one") != std::string::npos);
    CHECK(keyed.report().find("could not be asked") == std::string::npos);

    CHECK_NOTHROW(schemata::ensure_schema(db, grown(true, false, false), again));
    CHECK(has_constraint(db, "CK_pc_child_extra"));
    CHECK(schemata::verify_schema(db, grown(true, false, false)).empty());

    db.execute("DELETE FROM pc_child");
    CHECK(!schemata::verify_schema(db, grown(true, true, true)).has_destructive());
    CHECK_NOTHROW(schemata::ensure_schema(db, grown(true, true, true), again));
    CHECK(has_constraint(db, "CK_pc_child_lvl"));
    CHECK(has_constraint(db, "FK_pc_child_owner"));
    CHECK(schemata::verify_schema(db, grown(true, true, true)).empty());
}

/// SCH-0044: a rule the rows break at an added column's default, held back
/// under `DiffOptions::hold_back_for_backfill` rather than refused. The
/// column is added; the CHECK waits; without a backfill the next run refuses
/// it, altering nothing; after one it goes in.
inline void a_rule_on_an_added_column_waits_for_a_backfill_on_opt_in(std::string_view p,
                                                                     std::uint16_t    port,
                                                                     const ConnectFn& c) {
    const auto      base = rule_model(true);
    schemata::Model model;
    for (auto table : base.tables()) {
        if (table.name == "pc_child") {
            schemata::Column column;
            column.name        = "lvl";
            column.type        = schemata::ColumnType::int64;
            column.default_sql = "0";
            column.check       = "lvl > 0";
            table.columns.push_back(column);
        }
        model.add_table(std::move(table));
    }
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    (void)schemata::ensure_schema(db, rule_model(true));
    db.execute("INSERT INTO pc_parent (id) VALUES (1)");
    db.execute("INSERT INTO pc_child (id, parent_id, level) VALUES (1, 1, 5), (2, 1, 7)");

    // Off, as ever: refused, nothing altered.
    auto altered = session_status(db, "Com_alter_table");
    CHECK_THROWS_AS((void)schemata::ensure_schema(db, model), schemata::schema_error);
    CHECK_EQ(session_status(db, "Com_alter_table"), altered);

    schemata::DiffOptions hold;
    hold.hold_back_for_backfill = true;
    const auto held = schemata::ensure_schema(db, model, hold);
    CHECK_EQ(held.deferred_checks.size(), std::size_t{1});
    CHECK(!has_constraint(db, "CK_pc_child_lvl"));

    altered = session_status(db, "Com_alter_table");
    CHECK_THROWS_AS((void)schemata::ensure_schema(db, model, hold), schemata::schema_error);
    CHECK_EQ(session_status(db, "Com_alter_table"), altered);

    db.execute("UPDATE pc_child SET lvl = 1");
    CHECK_NOTHROW(schemata::ensure_schema(db, model, hold));
    CHECK(has_constraint(db, "CK_pc_child_lvl"));
    CHECK(schemata::verify_schema(db, model).empty());
}

/// The value an added column gives the rows is read whatever form its default
/// takes: TRUE or FALSE on a boolean column, a negative integer, and an
/// explicit DEFAULT NULL on a nullable column, which holds NULL in every row
/// as a column with no default does -- so a key on one breaks nothing and is
/// not asked about. A CHECK naming a column the run adds and one it moves is
/// asked with the value in the one and the new collation on the other.
inline void a_rule_on_an_added_column_is_asked_whatever_its_default(std::string_view p,
                                                                    std::uint16_t    port,
                                                                    const ConnectFn& c) {
    const auto grown = [](schemata::Column column, bool keyed) {
        const auto      base = rule_model(true);
        schemata::Model model;
        for (auto table : base.tables()) {
            if (table.name == "pc_child") {
                table.columns.push_back(column);
                if (keyed) {
                    schemata::ForeignKey fk;
                    fk.name               = "FK_pc_child_added";
                    fk.columns            = {column.name};
                    fk.referenced_table   = "pc_parent";
                    fk.referenced_columns = {"id"};
                    table.foreign_keys.push_back(fk);
                }
            }
            model.add_table(std::move(table));
        }
        return model;
    };
    const auto added = [](std::string name, schemata::ColumnType type, bool nullable,
                          std::string default_sql, std::string check) {
        schemata::Column column;
        column.name        = std::move(name);
        column.type        = type;
        column.nullable    = nullable;
        column.default_sql = std::move(default_sql);
        if (!check.empty()) {
            column.check = std::move(check);
        }
        return column;
    };
    const auto clean = [](const schemata::SchemaDiff& drift, int line) {
        if (drift.has_destructive()) {
            ::sch_test::fail(__FILE__, line, drift.report());
        }
    };
    schemata::DiffOptions again;
    again.ignore_fingerprint = true;
    {
        auto  s  = scratch(p, port, c);
        auto& db = s.db();
        (void)schemata::ensure_schema(db, rule_model(true));
        db.execute("INSERT INTO pc_parent (id) VALUES (1)");
        db.execute("INSERT INTO pc_child (id, parent_id, level) VALUES (1, 1, 5), (2, 1, 7)");

        using schemata::ColumnType;
        clean(schemata::verify_schema(
                  db, grown(added("flag", ColumnType::boolean, false, "TRUE", "flag = 1"),
                            false)),
              __LINE__);
        const auto falsy = schemata::verify_schema(
            db, grown(added("flag", ColumnType::boolean, false, "FALSE", "flag = 1"), false));
        CHECK(falsy.has_destructive());
        CHECK(falsy.report().find("2 row(s) break CHECK (flag = 1) with 'flag' = FALSE, the "
                                  "first keyed (id) = ('1')") != std::string::npos);

        const auto delta = [&](std::string check) {
            return grown(added("delta", ColumnType::int64, false, "-5", std::move(check)),
                         false);
        };
        clean(schemata::verify_schema(db, delta("delta < 0")), __LINE__);
        const auto negative = schemata::verify_schema(db, delta("delta >= 0"));
        CHECK(negative.has_destructive());
        CHECK(negative.report().find("2 row(s) break CHECK (delta >= 0) with 'delta' = -5, "
                                     "the first keyed (id) = ('1')") != std::string::npos);

        // DEFAULT NULL: NULL in every row, which the rule and the key let through.
        const auto nulled =
            grown(added("note", ColumnType::int64, true, "NULL", "note > 0"), true);
        const auto drift = schemata::verify_schema(db, nulled);
        clean(drift, __LINE__);
        CHECK(drift.report().find("already there to take one") == std::string::npos);
        CHECK_NOTHROW(schemata::ensure_schema(db, nulled, again));
        CHECK(has_constraint(db, "CK_pc_child_note"));
        CHECK(has_constraint(db, "FK_pc_child_added"));
    }

    // An added column and a moving one in one CHECK.
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    (void)schemata::ensure_schema(db, code_model("ci"));
    db.execute("INSERT INTO cm_codes (id, code) VALUES (1, 'A'), (2, 'b')");
    auto table = code_model("bin").tables().front();
    table.columns.push_back(added("lvl", schemata::ColumnType::int64, false, "0", ""));
    schemata::TableCheck mixed;
    mixed.name       = "CK_cm_codes_mixed";
    mixed.expression = "code IN ('a', 'b') OR lvl > 0";
    table.checks.push_back(mixed);
    schemata::Model model;
    model.add_table(std::move(table));
    model.collation("bin", schemata::Dialect::mysql, "utf8mb4_bin")
        .collation("bin", schemata::Dialect::mariadb, "utf8mb4_bin");

    const std::string named = "1 row(s) break CHECK (code IN ('a', 'b') OR lvl > 0) with "
                              "'lvl' = 0, 'code' under utf8mb4_bin, the first keyed (id) = "
                              "('1')";
    const auto        drift = schemata::verify_schema(db, model);
    CHECK(drift.has_destructive());
    CHECK(drift.report().find(named) != std::string::npos);
    const auto altered = session_status(db, "Com_alter_table");
    CHECK_THROWS_AS((void)schemata::ensure_schema(db, model, again), schemata::schema_error);
    CHECK_EQ(session_status(db, "Com_alter_table"), altered);

    db.execute("UPDATE cm_codes SET code = 'a' WHERE id = 1");
    clean(schemata::verify_schema(db, model), __LINE__);
    CHECK_NOTHROW(schemata::ensure_schema(db, model, again));
    CHECK(codes_constraint(db, "CK_cm_codes_mixed"));
    CHECK(schemata::verify_schema(db, model).empty());
}

/// A table that cannot be asked whether it is empty -- here held by another
/// session's `LOCK TABLES ... WRITE` past this one's `lock_wait_timeout`, as
/// a user without SELECT on it would be refused -- is drift like any other:
/// `verify_schema()` reports the column it needs to be empty for, at its
/// worst and saying why, where it threw the server's error.
inline void a_table_that_cannot_be_asked_is_reported_at_its_worst(std::string_view p,
                                                                  std::uint16_t    port,
                                                                  const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    (void)schemata::ensure_schema(db, rule_model(false));
    db.execute("INSERT INTO pc_child (id, parent_id, level) VALUES (1, NULL, 5)");

    const auto base = rule_model(false);
    schemata::Model model;
    for (auto table : base.tables()) {
        if (table.name == "pc_child") {
            schemata::Column needed;
            needed.name = "needed";
            needed.type = schemata::ColumnType::int64;
            table.columns.push_back(needed);
        }
        model.add_table(std::move(table));
    }

    auto other = s.connect();
    other->execute("LOCK TABLES pc_child WRITE");
    db.execute("SET SESSION lock_wait_timeout = 1");
    schemata::SchemaDiff drift;
    CHECK_NOTHROW(drift = schemata::verify_schema(db, model));
    other->execute("UNLOCK TABLES");

    CHECK(drift.has_destructive());
    CHECK(drift.report().find(
              "add column 'pc_child.needed' (the table could not be asked: ") !=
          std::string::npos);
}

/// `ck_items (id, qty BIGINT NULL)`, with `rule` as the model's CHECK on qty
/// where it is not empty.
inline schemata::Model column_check_model(std::string_view rule) {
    schemata::Column id;
    id.name        = "id";
    id.type        = schemata::ColumnType::int64;
    id.primary_key = true;
    schemata::Column qty;
    qty.name     = "qty";
    qty.type     = schemata::ColumnType::int64;
    qty.nullable = true;
    if (!rule.empty()) {
        qty.check = std::string(rule);
    }
    schemata::Table table;
    table.name    = "ck_items";
    table.columns = {id, qty};
    schemata::Model model;
    model.add_table(std::move(table));
    return model;
}

/// The CHECKs `ck_items` holds, as `name:level` in name order -- MariaDB's
/// `LEVEL`, `Column` for one written beside its column.
inline std::string column_check_levels(schemata::driver::Connection& db) {
    std::string out;
    auto stmt = db.prepare("SELECT CONSTRAINT_NAME, LEVEL FROM "
                           "information_schema.CHECK_CONSTRAINTS WHERE CONSTRAINT_SCHEMA = "
                           "DATABASE() AND TABLE_NAME = 'ck_items' ORDER BY CONSTRAINT_NAME");
    while (stmt->step()) {
        out += out.empty() ? "" : ",";
        out += stmt->get_string(0) + ":" + stmt->get_string(1);
    }
    return out;
}

/// MariaDB only. A CHECK written beside a column belongs to the column there,
/// and a MODIFY without it drops it. A MODIFY carried the model's CHECK for
/// the column instead: with none, widening the column dropped the live rule;
/// with another, it replaced it without a word. Where the model holds the
/// column to nothing, the live rule is kept as it is. Where it holds it to
/// another rule, the live one is the column's CHECK redefined (SCH-0033): it
/// is replaced in one statement, and the report says so.
inline void a_columns_own_check_survives_its_column_being_redefined(std::string_view p,
                                                                   std::uint16_t    port,
                                                                   const ConnectFn& c) {
    schemata::DiffOptions again;
    again.ignore_fingerprint = true;
    {
        auto  s  = scratch(p, port, c);
        auto& db = s.db();
        db.execute("CREATE TABLE ck_items (id BIGINT PRIMARY KEY, qty INT CHECK (qty > 0))");
        db.execute("INSERT INTO ck_items (id, qty) VALUES (1, 5)");
        CHECK_EQ(column_check_levels(db), std::string("qty:Column"));

        // Widened, the model saying nothing about a CHECK: the live one stays.
        const auto model = column_check_model("");
        const auto drift = schemata::verify_schema(db, model);
        CHECK_EQ(drift.operations.size(), std::size_t{1});
        CHECK(!drift.has_destructive());
        CHECK_NOTHROW(schemata::ensure_schema(db, model, again));
        {
            auto type = db.prepare("SELECT DATA_TYPE FROM information_schema.COLUMNS WHERE "
                                   "TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'ck_items' AND "
                                   "COLUMN_NAME = 'qty'");
            CHECK(type->step());
            CHECK_EQ(type->get_string(0), std::string("bigint"));
        }
        CHECK_EQ(column_check_levels(db), std::string("qty:Column"));
        CHECK_THROWS_AS(db.execute("INSERT INTO ck_items (id, qty) VALUES (2, 0)"),
                        schemata::check_violation);
        CHECK(schemata::verify_schema(db, model).empty());
        CHECK_EQ(schemata::ensure_schema(db, model, again).applied, std::size_t{0});
    }
    {
        auto  s  = scratch(p, port, c);
        auto& db = s.db();
        db.execute("CREATE TABLE ck_items (id BIGINT PRIMARY KEY, qty INT CHECK (qty > 0))");
        db.execute("INSERT INTO ck_items (id, qty) VALUES (1, 5)");

        // Another rule for the column: its own CHECK is the one the model
        // redefines (SCH-0033), and goes with the MODIFY that alone drops it,
        // the model's added as a constraint of its own. The run widens the
        // column too, so the two go apart, the MODIFY first.
        const auto model = column_check_model("qty < 100");
        const auto drift = schemata::verify_schema(db, model);
        CHECK(!drift.has_destructive());
        CHECK(drift.report().find("drop CHECK 'qty' (") != std::string::npos);
        CHECK(drift.report().find("which the model redefines") != std::string::npos);
        CHECK_NOTHROW(schemata::ensure_schema(db, model, again));
        CHECK_EQ(column_check_levels(db), std::string("CK_ck_items_qty:Table"));
        CHECK_NOTHROW(db.execute("INSERT INTO ck_items (id, qty) VALUES (2, 0)"));
        CHECK_THROWS_AS(db.execute("INSERT INTO ck_items (id, qty) VALUES (3, 500)"),
                        schemata::check_violation);
        CHECK(schemata::verify_schema(db, model).empty());
        CHECK_EQ(schemata::ensure_schema(db, model, again).applied, std::size_t{0});
    }
    {
        auto  s  = scratch(p, port, c);
        auto& db = s.db();
        db.execute("CREATE TABLE ck_items (id BIGINT PRIMARY KEY, qty INT CHECK (qty > 0))");
        db.execute("INSERT INTO ck_items (id, qty) VALUES (1, 5)");

        // Retired, the model holding the column to nothing, it goes with the
        // MODIFY that alone drops it.
        const auto base = column_check_model("");
        schemata::Model retiring;
        for (auto table : base.tables()) {
            table.retired_checks.push_back("qty > 0");
            retiring.add_table(std::move(table));
        }
        CHECK(!schemata::verify_schema(db, retiring).has_destructive());
        CHECK_NOTHROW(schemata::ensure_schema(db, retiring, again));
        CHECK_EQ(column_check_levels(db), std::string());
        CHECK_NOTHROW(db.execute("INSERT INTO ck_items (id, qty) VALUES (4, 0)"));
        CHECK(schemata::verify_schema(db, retiring).empty());
        CHECK_EQ(schemata::ensure_schema(db, retiring, again).applied, std::size_t{0});
    }
}

/// The foreign keys `ccx_child` holds, by name.
inline std::vector<std::string> child_keys(schemata::driver::Connection& db) {
    std::vector<std::string> out;
    auto stmt = db.prepare("SELECT CONSTRAINT_NAME FROM information_schema.TABLE_CONSTRAINTS "
                           "WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'ccx_child' "
                           "AND CONSTRAINT_TYPE = 'FOREIGN KEY'");
    while (stmt->step()) {
        out.push_back(stmt->get_string(0));
    }
    return out;
}

/// A key lifted around a collation move is put back only if every row still
/// finds its parent under the new collation. `'q1'` finds `'Q1'` under the
/// case-insensitive collation rc.11 left the columns on and none under the
/// model's, so the key could not go back; the run is refused before anything
/// is sent, naming the rows, where it would have failed with the key dropped.
///
/// A row that finds its parent comes first, then two that do not. MariaDB's
/// subquery cache answered the correlated question the orphans were first
/// counted by for `'q1'` from what it had cached for `'Q1'`, the value the
/// column's collation as it stands calls equal: no orphan, the move additive,
/// and the key's re-add refused (1452) once it had been dropped.
inline void a_key_lifted_around_a_collation_move_is_asked_for_orphans(std::string_view p,
                                                                      std::uint16_t    port,
                                                                      const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    const auto model = column_collation_model(true);
    (void)schemata::ensure_schema(db, column_collation_model(false));
    db.execute("INSERT INTO ccx_parent (code, title, kind, label, body, n) "
               "VALUES ('Q1', 'Title', 'a', 'Label', 'body', 1)");
    db.execute("INSERT INTO ccx_child (id, parent_code, note) VALUES (1, 'Q1', 'note'), "
               "(2, 'q1', 'note'), (3, 'q1', 'note')");
    for (const char* table : {"ccx_parent", "ccx_child"}) {
        db.execute(std::format("ALTER TABLE {} DEFAULT CHARSET=utf8mb4 COLLATE={}", table,
                               default_collation_for(db)));
    }
    const auto old  = column_collation(db, "ccx_child", "parent_code");
    const auto keys = child_keys(db);
    CHECK_EQ(keys.size(), std::size_t{1});

    const auto drift = schemata::verify_schema(db, model);
    CHECK(drift.has_destructive());
    CHECK(drift.report().find("2 row(s) reference no row of 'ccx_parent'") !=
          std::string::npos);

    const auto  altered = session_status(db, "Com_alter_table");
    std::string said;
    try {
        schemata::DiffOptions again;
        again.ignore_fingerprint = true;
        (void)schemata::ensure_schema(db, model, again);
    } catch (const schemata::schema_error& e) {
        said = e.what();
    }
    CHECK(said.find("2 row(s) reference no row of 'ccx_parent'") != std::string::npos);
    CHECK(said.find("the first (parent_code) = ('q1')") != std::string::npos);
    CHECK_EQ(session_status(db, "Com_alter_table"), altered);
    CHECK_EQ(column_collation(db, "ccx_child", "parent_code"), old);
    CHECK(child_keys(db) == keys);
}

/// A key the model adds in the run that moves its columns' collation is
/// asked about under the collation it will be added over. Asked as the
/// columns stood, `'q1'` found `'Q1'` case-insensitively, the key was
/// additive, the columns moved, and its `ADD` failed (1452) -- a run made
/// half. It is refused before anything is sent instead.
inline void a_key_added_as_its_columns_move_is_asked_under_the_new_collation(
    std::string_view p, std::uint16_t port, const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    const auto model = column_collation_model(true);
    (void)schemata::ensure_schema(db, column_collation_model(false));
    const auto keys = child_keys(db);
    CHECK_EQ(keys.size(), std::size_t{1});
    for (const auto& key : keys) {
        db.execute(std::format("ALTER TABLE ccx_child DROP FOREIGN KEY {}",
                               schemata::quote_identifier(key, db.dialect())));
    }
    db.execute("INSERT INTO ccx_parent (code, title, kind, label, body, n) "
               "VALUES ('Q1', 'Title', 'a', 'Label', 'body', 1)");
    db.execute("INSERT INTO ccx_child (id, parent_code, note) VALUES (1, 'Q1', 'note'), "
               "(2, 'q1', 'note')");
    const auto old = column_collation(db, "ccx_child", "parent_code");

    const auto drift = schemata::verify_schema(db, model);
    CHECK(drift.has_destructive());
    CHECK(drift.report().find("1 row(s) reference no row of 'ccx_parent'") !=
          std::string::npos);

    const auto  altered = session_status(db, "Com_alter_table");
    std::string said;
    try {
        schemata::DiffOptions again;
        again.ignore_fingerprint = true;
        (void)schemata::ensure_schema(db, model, again);
    } catch (const schemata::schema_error& e) {
        said = e.what();
    }
    CHECK(said.find("1 row(s) reference no row of 'ccx_parent'") != std::string::npos);
    CHECK_EQ(session_status(db, "Com_alter_table"), altered);
    CHECK_EQ(column_collation(db, "ccx_child", "parent_code"), old);
    CHECK(child_keys(db).empty());

    // The orphan gone, the key goes in with the move, by a default run.
    db.execute("DELETE FROM ccx_child WHERE id = 2");
    schemata::DiffOptions again;
    again.ignore_fingerprint = true;
    CHECK_NOTHROW(schemata::ensure_schema(db, model, again));
    CHECK_EQ(child_keys(db).size(), std::size_t{1});
    CHECK(schemata::verify_schema(db, model).empty());
}

// ---------------------------------------------------------------------------
// A foreign key the model calls something else is renamed in place (R36)
// ---------------------------------------------------------------------------

/// `rn_parent (id)`, `rn_pair (a, b)` and `rn_child (id, pid, pa, pb)`, the
/// child holding a key onto each -- `single` over `pid`, `pair` over `(pa, pb)`
/// -- both cascading on delete. With `wide`, `rn_parent.id` and `pid` are
/// BIGINT where they are INT. With `covered`, the child declares
/// `IX_rn_child_pair (pa, pb)`, an index leading with the pair key's columns;
/// with `single_covered`, `IX_rn_child_parent (pid)` for the single key's.
inline schemata::Model rename_model(std::string single, std::string pair, bool wide = false,
                                    bool covered = false, bool single_covered = false) {
    const auto integer = [](std::string name, bool key, bool big) {
        schemata::Column c;
        c.name        = std::move(name);
        c.type        = big ? schemata::ColumnType::int64 : schemata::ColumnType::int32;
        c.primary_key = key;
        c.nullable    = !key;
        return c;
    };
    schemata::Table parent;
    parent.name    = "rn_parent";
    parent.columns = {integer("id", true, wide)};

    schemata::Table pairs;
    pairs.name    = "rn_pair";
    pairs.columns = {integer("a", true, false), integer("b", true, false)};

    schemata::Table child;
    child.name    = "rn_child";
    child.columns = {integer("id", true, true), integer("pid", false, wide),
                     integer("pa", false, false), integer("pb", false, false)};

    schemata::ForeignKey to_parent;
    to_parent.name               = std::move(single);
    to_parent.columns            = {"pid"};
    to_parent.referenced_table   = "rn_parent";
    to_parent.referenced_columns = {"id"};
    to_parent.on_delete          = schemata::ReferentialAction::cascade;
    schemata::ForeignKey to_pair;
    to_pair.name               = std::move(pair);
    to_pair.columns            = {"pa", "pb"};
    to_pair.referenced_table   = "rn_pair";
    to_pair.referenced_columns = {"a", "b"};
    to_pair.on_delete          = schemata::ReferentialAction::cascade;
    child.foreign_keys         = {to_parent, to_pair};
    if (covered) {
        child.indexes.push_back(schemata::Index{"IX_rn_child_pair", {"pa", "pb"}, false});
    }
    if (single_covered) {
        child.indexes.push_back(schemata::Index{"IX_rn_child_parent", {"pid"}, false});
    }

    schemata::Model model;
    model.add_table(std::move(parent));
    model.add_table(std::move(pairs));
    model.add_table(std::move(child));
    return model;
}

/// The names of `rn_child`'s foreign keys, or of its indexes, sorted and
/// joined by `,`.
inline std::string child_names(schemata::driver::Connection& db, bool indexes) {
    auto stmt = db.prepare(
        indexes ? "SELECT DISTINCT INDEX_NAME FROM information_schema.STATISTICS "
                  "WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'rn_child' "
                  "AND INDEX_NAME <> 'PRIMARY' ORDER BY INDEX_NAME"
                : "SELECT CONSTRAINT_NAME FROM information_schema.REFERENTIAL_CONSTRAINTS "
                  "WHERE CONSTRAINT_SCHEMA = DATABASE() AND TABLE_NAME = 'rn_child' "
                  "ORDER BY CONSTRAINT_NAME");
    std::string out;
    while (stmt->step()) {
        out += (out.empty() ? "" : ",") + stmt->get_string(0);
    }
    return out;
}

/// `rn_child` built under `fk_old_single` and `fk_old_pair`, with a row
/// under each key and one under neither.
inline void build_with_old_key_names(schemata::driver::Connection& db, bool wide = false) {
    (void)schemata::ensure_schema(db, rename_model("fk_old_single", "fk_old_pair", wide));
    db.execute("INSERT INTO rn_parent (id) VALUES (1)");
    db.execute("INSERT INTO rn_pair (a, b) VALUES (1, 2)");
    db.execute("INSERT INTO rn_child (id, pid, pa, pb) VALUES (1, 1, 1, 2), "
               "(2, NULL, NULL, NULL)");
}

/// The pilot's R36. A key whose name alone differs from the model's -- a
/// schema built by another tool, or a key renamed in the model -- was a
/// destructive drop and an add that read every row again, refused on a TEST
/// or PROD world. It is one additive operation now, one statement --
/// `DROP FOREIGN KEY old, ADD CONSTRAINT new ...` with the session's
/// foreign_key_checks at 0 for it alone -- that renames InnoDB's index for
/// the key with it, so the next run finds nothing. A composite key, and the
/// actions, go across as they were.
inline void a_foreign_key_differing_only_by_name_is_renamed_in_place(std::string_view p,
                                                                     std::uint16_t    port,
                                                                     const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    build_with_old_key_names(db);
    CHECK_EQ(child_names(db, false), std::string("fk_old_pair,fk_old_single"));
    CHECK_EQ(child_names(db, true), std::string("fk_old_pair,fk_old_single"));

    const auto model  = rename_model("FK_rn_child_parent", "FK_rn_child_pair");
    const auto drift  = schemata::verify_schema(db, model);
    const auto report = drift.report();
    CHECK_EQ(drift.operations.size(), std::size_t{2});
    CHECK(report.find("rename foreign key 'fk_old_single' on 'rn_child' to "
                      "'FK_rn_child_parent'") != std::string::npos);
    CHECK(report.find("rename foreign key 'fk_old_pair' on 'rn_child' to "
                      "'FK_rn_child_pair'") != std::string::npos);
    CHECK(report.find("drop") == std::string::npos);
    if (drift.has_destructive()) {
        ::sch_test::fail(__FILE__, __LINE__, report);
    }

    schemata::DiffOptions again;
    again.ignore_fingerprint = true;
    const auto applied       = schemata::ensure_schema(db, model, again);
    CHECK_EQ(applied.applied, std::size_t{2});
    CHECK_EQ(session_int(db, "SELECT @@SESSION.foreign_key_checks"), std::int64_t{1});
    CHECK_EQ(child_names(db, false), std::string("FK_rn_child_pair,FK_rn_child_parent"));
    CHECK_EQ(child_names(db, true), std::string("FK_rn_child_pair,FK_rn_child_parent"));

    // Still enforced, and still cascading, the composite key included.
    CHECK_THROWS_AS(db.execute("INSERT INTO rn_child (id, pid) VALUES (3, 99)"),
                    schemata::constraint_violation);
    CHECK_THROWS_AS(db.execute("INSERT INTO rn_child (id, pa, pb) VALUES (3, 1, 9)"),
                    schemata::constraint_violation);
    db.execute("DELETE FROM rn_pair WHERE a = 1");
    CHECK_EQ(session_int(db, "SELECT COUNT(*) FROM rn_child"), std::int64_t{1});

    CHECK(schemata::verify_schema(db, model).empty());
    CHECK(schemata::ensure_schema(db, model, again).diff.empty());
}

/// A rename that fails -- here the table is held by another session past the
/// lock wait -- fails as the statement, and leaves the session enforcing keys
/// as it did, and the key as it was.
inline void a_refused_rename_leaves_the_key_and_the_session_as_they_were(std::string_view p,
                                                                         std::uint16_t port,
                                                                         const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    build_with_old_key_names(db);

    const auto model = rename_model("FK_rn_child_parent", "fk_old_pair");
    CHECK(schemata::verify_schema(db, model).report().find(
              "rename foreign key 'fk_old_single' on 'rn_child' to 'FK_rn_child_parent'") !=
          std::string::npos);

    auto holder = s.connect();
    holder->begin();
    (void)session_int(*holder, "SELECT COUNT(*) FROM rn_child");
    db.execute("SET SESSION lock_wait_timeout = 1");

    schemata::DiffOptions again;
    again.ignore_fingerprint = true;
    CHECK_THROWS_AS((void)schemata::ensure_schema(db, model, again), schemata::database_error);
    CHECK_EQ(session_int(db, "SELECT @@SESSION.foreign_key_checks"), std::int64_t{1});

    // A session that had turned them off keeps them off.
    db.execute("SET SESSION foreign_key_checks = 0");
    CHECK_THROWS_AS((void)schemata::ensure_schema(db, model, again), schemata::database_error);
    CHECK_EQ(session_int(db, "SELECT @@SESSION.foreign_key_checks"), std::int64_t{0});
    db.execute("SET SESSION foreign_key_checks = 1");

    holder->rollback();
    CHECK_EQ(child_names(db, false), std::string("fk_old_pair,fk_old_single"));
    CHECK_THROWS_AS(db.execute("INSERT INTO rn_child (id, pid) VALUES (3, 99)"),
                    schemata::constraint_violation);
    CHECK_NOTHROW(schemata::ensure_schema(db, model, again));
    CHECK_EQ(child_names(db, false), std::string("fk_old_pair,FK_rn_child_parent"));
}

/// Two live keys of the model's shape, and neither of its name: which one
/// the model means cannot be told, so nothing is taken for a rename. The key
/// is added and both others reported as not in the model, as before, and
/// the report says why.
inline void a_rename_that_cannot_be_told_apart_is_not_guessed(std::string_view p,
                                                              std::uint16_t    port,
                                                              const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    build_with_old_key_names(db);
    db.execute("ALTER TABLE rn_child ADD CONSTRAINT fk_old_again FOREIGN KEY (pid) "
               "REFERENCES rn_parent (id) ON DELETE CASCADE");

    const auto drift  = schemata::verify_schema(db, rename_model("FK_rn_child_parent",
                                                                 "fk_old_pair"));
    const auto report = drift.report();
    CHECK(drift.has_destructive());
    CHECK(report.find("rename foreign key") == std::string::npos);
    CHECK(report.find("add foreign key 'FK_rn_child_parent' on 'rn_child' (not taken for a "
                      "rename: live keys ") != std::string::npos);
    CHECK(report.find("all have its shape") != std::string::npos);
    CHECK(report.find("drop foreign key 'fk_old_single' on 'rn_child' (not in the model)") !=
          std::string::npos);
    CHECK(report.find("drop foreign key 'fk_old_again' on 'rn_child' (not in the model)") !=
          std::string::npos);
}

/// A key renamed while a column under it is retyped cannot be renamed in
/// place: the column work cannot run while it stands. It is lifted as any key
/// over a retyped column is, under its old name, and goes back under the new
/// one with its index renamed; a widening, so a default run does it all.
inline void a_key_renamed_while_its_columns_widen_goes_back_under_its_new_name(
    std::string_view p, std::uint16_t port, const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    build_with_old_key_names(db);

    const auto model  = rename_model("FK_rn_child_parent", "FK_rn_child_pair", true);
    const auto drift  = schemata::verify_schema(db, model);
    const auto report = drift.report();
    CHECK(report.find("lift foreign key 'fk_old_single' on 'rn_child' around the change to") !=
          std::string::npos);
    CHECK(report.find("add it back as 'FK_rn_child_parent'") != std::string::npos);
    CHECK(report.find("rename foreign key 'fk_old_single'") == std::string::npos);
    CHECK(report.find("rename foreign key 'fk_old_pair' on 'rn_child' to "
                      "'FK_rn_child_pair'") != std::string::npos);
    if (drift.has_destructive()) {
        ::sch_test::fail(__FILE__, __LINE__, report);
    }

    schemata::DiffOptions again;
    again.ignore_fingerprint = true;
    CHECK_NOTHROW(schemata::ensure_schema(db, model, again));
    CHECK_EQ(child_names(db, false), std::string("FK_rn_child_pair,FK_rn_child_parent"));
    CHECK_EQ(child_names(db, true), std::string("FK_rn_child_pair,FK_rn_child_parent"));
    CHECK(schemata::verify_schema(db, model).empty());
    CHECK(schemata::ensure_schema(db, model, again).diff.empty());
}

// ---------------------------------------------------------------------------
// The index under a key's name goes once the model covers the key
// (SCH-0014, SCH-0013)
// ---------------------------------------------------------------------------

/// Put the pair key's index there as a dump restore leaves it: an ordinary
/// `KEY` under the constraint's name, written out before the constraint.
/// Nothing the server reports tells it from the one InnoDB makes; what it
/// does when another index arrives over the same columns does.
inline void make_the_pair_keys_index_explicit(schemata::driver::Connection& db) {
    db.execute("ALTER TABLE rn_child DROP FOREIGN KEY fk_old_pair");
    db.execute("ALTER TABLE rn_child DROP INDEX fk_old_pair");
    db.execute("ALTER TABLE rn_child ADD KEY fk_old_pair (pa, pb)");
    db.execute("ALTER TABLE rn_child ADD CONSTRAINT fk_old_pair FOREIGN KEY (pa, pb) "
               "REFERENCES rn_pair (a, b) ON DELETE CASCADE");
}

/// What every one of these runs has to end as: the pair key resting on the
/// declared index and on nothing else, the single key -- which nothing the
/// model declares covers -- still on InnoDB's own, unreported, and a second
/// run with nothing to do.
inline void check_the_pair_key_rests_on_the_declared_index(schemata::driver::Connection& db,
                                                           const schemata::Model&        model,
                                                           std::string_view              keys,
                                                           std::string_view indexes) {
    CHECK_EQ(child_names(db, false), std::string(keys));
    CHECK_EQ(child_names(db, true), std::string(indexes));
    CHECK_EQ(session_int(db, "SELECT COUNT(DISTINCT INDEX_NAME) FROM "
                             "information_schema.STATISTICS WHERE TABLE_SCHEMA = DATABASE() "
                             "AND TABLE_NAME = 'rn_child' AND COLUMN_NAME = 'pa'"),
             std::int64_t{1});

    // Still enforced, on the index that is left.
    CHECK_THROWS_AS(db.execute("INSERT INTO rn_child (id, pa, pb) VALUES (3, 1, 9)"),
                    schemata::constraint_violation);

    CHECK(schemata::verify_schema(db, model).empty());
    schemata::DiffOptions again;
    again.ignore_fingerprint = true;
    const auto second        = schemata::ensure_schema(db, model, again);
    CHECK(second.diff.empty());
    CHECK_EQ(second.applied, std::size_t{0});
}

/// SCH-0014, the pilot's. One model change declares an index over a key's
/// columns and renames the key. The CREATE INDEX made InnoDB take its own
/// index for the key away, and the rename that followed still renamed it:
/// 1176, "Key ... doesn't exist", and a first boot refused. The index now
/// goes in the statement that creates the declared one, and the rename names
/// no index. One run, nothing destructive asked for.
inline void a_key_covered_and_renamed_in_one_change_takes_one_run(std::string_view p,
                                                                  std::uint16_t    port,
                                                                  const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    build_with_old_key_names(db);
    CHECK_EQ(child_names(db, true), std::string("fk_old_pair,fk_old_single"));

    const auto model  = rename_model("FK_rn_child_parent", "FK_rn_child_pair", false, true);
    const auto drift  = schemata::verify_schema(db, model);
    const auto report = drift.report();
    CHECK_EQ(drift.operations.size(), std::size_t{3});
    if (drift.has_destructive()) {
        ::sch_test::fail(__FILE__, __LINE__, report);
    }

    // The run first, so that what it fails with is what the server said.
    schemata::DiffOptions once;
    once.ignore_fingerprint = true;
    try {
        const auto applied = schemata::ensure_schema(db, model, once);
        CHECK_EQ(applied.applied, std::size_t{3});
    } catch (const std::exception& e) {
        ::sch_test::fail(__FILE__, __LINE__, e.what());
    }
    CHECK_EQ(session_int(db, "SELECT @@SESSION.foreign_key_checks"), std::int64_t{1});

    CHECK(report.find("create index 'IX_rn_child_pair' on 'rn_child' -- with index "
                      "'fk_old_pair' dropped in the same statement") != std::string::npos);
    CHECK(report.find("rename foreign key 'fk_old_pair' on 'rn_child' to "
                      "'FK_rn_child_pair'") != std::string::npos);
    for (const auto& op : drift.operations) {
        for (const auto& statement : op.statements) {
            // The single key's index is still renamed with it; the pair's is not.
            CHECK(statement.find("RENAME INDEX `fk_old_pair`") == std::string::npos);
        }
    }
    check_the_pair_key_rests_on_the_declared_index(db, model,
                                                   "FK_rn_child_pair,FK_rn_child_parent",
                                                   "FK_rn_child_parent,IX_rn_child_pair");
}

/// The same change on a schema restored from a dump, where the index under
/// the key's name is an ordinary `KEY` and a CREATE INDEX leaves it alone.
/// The same statement, and the same end.
inline void a_dump_restored_key_covered_and_renamed_takes_one_run(std::string_view p,
                                                                  std::uint16_t    port,
                                                                  const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    build_with_old_key_names(db);
    make_the_pair_keys_index_explicit(db);
    CHECK_EQ(child_names(db, true), std::string("fk_old_pair,fk_old_single"));

    const auto model = rename_model("FK_rn_child_parent", "FK_rn_child_pair", false, true);
    const auto drift = schemata::verify_schema(db, model);
    CHECK_EQ(drift.operations.size(), std::size_t{3});
    if (drift.has_destructive()) {
        ::sch_test::fail(__FILE__, __LINE__, drift.report());
    }

    schemata::DiffOptions once;
    once.ignore_fingerprint = true;
    try {
        const auto applied = schemata::ensure_schema(db, model, once);
        CHECK_EQ(applied.applied, std::size_t{3});
    } catch (const std::exception& e) {
        ::sch_test::fail(__FILE__, __LINE__, e.what());
    }
    check_the_pair_key_rests_on_the_declared_index(db, model,
                                                   "FK_rn_child_pair,FK_rn_child_parent",
                                                   "FK_rn_child_parent,IX_rn_child_pair");
}

/// SCH-0013, as the pilot reported it. The declared index and an explicit
/// one under the key's name both stand, the second read as the constraint's
/// own and compared with nothing -- so an upgraded schema carried an index a
/// fresh one never has, and nothing said so. It is reported now, and dropped
/// as a widening: no row, constraint or query result rests on it.
inline void an_index_left_under_a_covered_keys_name_is_reported_and_dropped(
    std::string_view p, std::uint16_t port, const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    build_with_old_key_names(db);
    make_the_pair_keys_index_explicit(db);
    db.execute("CREATE INDEX IX_rn_child_pair ON rn_child (pa, pb)");
    // Both stand, which is what makes the first one explicit: InnoDB's own
    // would have gone with that CREATE INDEX.
    CHECK_EQ(child_names(db, true), std::string("fk_old_pair,fk_old_single,IX_rn_child_pair"));

    const auto model  = rename_model("fk_old_single", "fk_old_pair", false, true);
    const auto drift  = schemata::verify_schema(db, model);
    const auto report = drift.report();
    CHECK_EQ(drift.operations.size(), std::size_t{1});
    CHECK(report.find("drop index 'fk_old_pair' on 'rn_child', which stands under the name of "
                      "foreign key 'fk_old_pair'") != std::string::npos);
    CHECK(report.find("index 'IX_rn_child_pair' covers the key") != std::string::npos);
    if (!drift.operations.empty()) {
        CHECK(drift.operations.front().severity == schemata::Severity::widening);
        CHECK_EQ(drift.operations.front().statements.front(),
                 std::string("DROP INDEX `fk_old_pair` ON `rn_child`"));
    }
    if (drift.has_destructive()) {
        ::sch_test::fail(__FILE__, __LINE__, report);
    }

    schemata::DiffOptions once;
    once.ignore_fingerprint = true;
    try {
        const auto applied = schemata::ensure_schema(db, model, once);
        CHECK_EQ(applied.applied, std::size_t{1});
    } catch (const std::exception& e) {
        ::sch_test::fail(__FILE__, __LINE__, e.what());
    }
    check_the_pair_key_rests_on_the_declared_index(db, model, "fk_old_pair,fk_old_single",
                                                   "fk_old_single,IX_rn_child_pair");
}

/// The model only declares the index, the key keeping its name: one
/// operation, one run, one index -- whether the index under the key's name
/// was InnoDB's, which the server would have taken away itself, or a dump's,
/// which it would have left.
inline void a_key_covered_without_a_rename_ends_with_one_index(std::string_view p,
                                                               std::uint16_t    port,
                                                               const ConnectFn& c) {
    for (const bool explicit_index : {false, true}) {
        auto  s  = scratch(p, port, c);
        auto& db = s.db();
        build_with_old_key_names(db);
        if (explicit_index) {
            make_the_pair_keys_index_explicit(db);
        }

        const auto model = rename_model("fk_old_single", "fk_old_pair", false, true);
        const auto drift = schemata::verify_schema(db, model);
        CHECK_EQ(drift.operations.size(), std::size_t{1});
        if (!drift.operations.empty()) {
            CHECK(drift.operations.front().kind == schemata::OperationKind::create_index);
            CHECK(drift.operations.front().severity == schemata::Severity::additive);
            CHECK_EQ(drift.operations.front().statements.front(),
                     std::string("ALTER TABLE `rn_child` ADD INDEX `IX_rn_child_pair` "
                                 "(`pa`, `pb`), DROP INDEX `fk_old_pair`"));
        }

        schemata::DiffOptions once;
        once.ignore_fingerprint = true;
        try {
            const auto applied = schemata::ensure_schema(db, model, once);
            CHECK_EQ(applied.applied, std::size_t{1});
        } catch (const std::exception& e) {
            ::sch_test::fail(__FILE__, __LINE__, e.what());
        }
        check_the_pair_key_rests_on_the_declared_index(db, model, "fk_old_pair,fk_old_single",
                                                       "fk_old_single,IX_rn_child_pair");
    }
}

/// A database rc.14 found in line and recorded, carrying the index of
/// SCH-0013. The model has not changed, so under rc.14's rules number the
/// record would still match and a default `ensure_schema()` would skip the
/// very drift `verify_schema()` reports. The MySQL family's rules number
/// moved to 4 for that: the first run reads the schema, drops the index, and
/// records the new fingerprint, which the next run trusts.
inline void an_index_under_a_covered_keys_name_recorded_by_rc14_is_dropped(
    std::string_view p, std::uint16_t port, const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    build_with_old_key_names(db);
    make_the_pair_keys_index_explicit(db);
    db.execute("CREATE INDEX IX_rn_child_pair ON rn_child (pa, pb)");

    // What v0.1.0-rc.14 recorded for this model, on MySQL and on MariaDB
    // alike: its fingerprint under "rules 3", printed by this tree before
    // model.cpp moved the MySQL family to "rules 4". The test passes with any
    // constant that is not the new fingerprint, so it is only as right as
    // that check was.
    const auto        model = rename_model("fk_old_single", "fk_old_pair", false, true);
    const std::string rc14  = "84a91784e9b725a7";
    db.execute(std::format("UPDATE __schemata_meta SET `value` = '{}'"
                           " WHERE `key` = 'model_fingerprint'",
                           rc14));
    CHECK(model.fingerprint(db.dialect()) != rc14);

    const auto healed = schemata::ensure_schema(db, model);
    CHECK(!healed.skipped_by_fingerprint);
    CHECK_EQ(healed.applied, std::size_t{1});
    CHECK_EQ(healed.diff.operations.size(), std::size_t{1});
    if (!healed.diff.operations.empty()) {
        CHECK(healed.diff.operations.front().kind == schemata::OperationKind::drop_index);
        CHECK(healed.diff.operations.front().severity == schemata::Severity::widening);
    }
    CHECK_EQ(child_names(db, true), std::string("fk_old_single,IX_rn_child_pair"));

    CHECK(schemata::ensure_schema(db, model).skipped_by_fingerprint);
    CHECK(schemata::verify_schema(db, model).empty());
}

/// A covered key over a column the same run retypes. The key is lifted
/// around the column work and goes back under its new name; the index under
/// its old one, which outlives the DROP FOREIGN KEY, goes in the statement
/// that creates the declared index, and the key going back names no index.
/// It renamed that index before: 1176, with the key off and the column moved.
inline void a_covered_key_lifted_around_its_column_goes_back_on_the_declared_index(
    std::string_view p, std::uint16_t port, const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    build_with_old_key_names(db);

    const auto model =
        rename_model("FK_rn_child_parent", "FK_rn_child_pair", true, false, true);
    const auto drift  = schemata::verify_schema(db, model);
    const auto report = drift.report();
    CHECK(report.find("lift foreign key 'fk_old_single' on 'rn_child' around the change to") !=
          std::string::npos);
    if (drift.has_destructive()) {
        ::sch_test::fail(__FILE__, __LINE__, report);
    }

    schemata::DiffOptions once;
    once.ignore_fingerprint = true;
    try {
        (void)schemata::ensure_schema(db, model, once);
    } catch (const std::exception& e) {
        ::sch_test::fail(__FILE__, __LINE__, e.what());
    }
    CHECK(report.find("create index 'IX_rn_child_parent' on 'rn_child' -- with index "
                      "'fk_old_single' dropped in the same statement") != std::string::npos);
    for (const auto& op : drift.operations) {
        for (const auto& statement : op.statements) {
            CHECK(statement.find("RENAME INDEX `fk_old_single`") == std::string::npos);
        }
    }
    CHECK_EQ(child_names(db, false), std::string("FK_rn_child_pair,FK_rn_child_parent"));
    // The pair key, which nothing declared covers, keeps InnoDB's index.
    CHECK_EQ(child_names(db, true), std::string("FK_rn_child_pair,IX_rn_child_parent"));
    CHECK_THROWS_AS(db.execute("INSERT INTO rn_child (id, pid) VALUES (3, 99)"),
                    schemata::constraint_violation);
    CHECK(schemata::verify_schema(db, model).empty());
    CHECK(schemata::ensure_schema(db, model, once).diff.empty());
}

/// The declared index is live under its name over another column, so the run
/// recreates it: the old definition off with the teardown, the new one in
/// the build-up -- and the index under the key's name with the new one, as
/// for an index created outright.
inline void a_covering_index_recreated_in_the_run_takes_the_keys_own_index(
    std::string_view p, std::uint16_t port, const ConnectFn& c) {
    for (const bool explicit_index : {false, true}) {
        auto  s  = scratch(p, port, c);
        auto& db = s.db();
        build_with_old_key_names(db);
        if (explicit_index) {
            make_the_pair_keys_index_explicit(db);
        }
        db.execute("CREATE INDEX IX_rn_child_pair ON rn_child (pb)");

        const auto model = rename_model("fk_old_single", "fk_old_pair", false, true);
        const auto drift = schemata::verify_schema(db, model);
        CHECK_EQ(drift.operations.size(), std::size_t{2});
        if (drift.has_destructive()) {
            ::sch_test::fail(__FILE__, __LINE__, drift.report());
        }

        schemata::DiffOptions once;
        once.ignore_fingerprint = true;
        try {
            const auto applied = schemata::ensure_schema(db, model, once);
            CHECK_EQ(applied.applied, std::size_t{2});
        } catch (const std::exception& e) {
            ::sch_test::fail(__FILE__, __LINE__, e.what());
        }
        check_the_pair_key_rests_on_the_declared_index(db, model, "fk_old_pair,fk_old_single",
                                                       "fk_old_single,IX_rn_child_pair");
    }
}

/// What `covering_model` varies.
struct CoveringShape {
    /// The child's primary key columns, in the order they stand in the table.
    std::vector<std::string> primary = {"id"};
    std::string              pair    = "fk_cv_pair";  // the key over (a, b)
    std::string              one;                     // a key over (a) alone, if named
    std::vector<schemata::Index> indexes;
    bool                         with_c = true;
};

/// `cv_parent (a, b)`, `cv_solo (a)` and `cv_child (a, b, id, c)`, the child
/// holding a key over `(a, b)` onto the first and, where `one` is named, a
/// key over `a` onto the second.
inline schemata::Model covering_model(const CoveringShape& shape) {
    const auto integer = [](std::string name, bool key, bool big) {
        schemata::Column c;
        c.name        = std::move(name);
        c.type        = big ? schemata::ColumnType::int64 : schemata::ColumnType::int32;
        c.primary_key = key;
        c.nullable    = false;
        return c;
    };
    const auto keyed = [&](std::string_view name) {
        return std::find(shape.primary.begin(), shape.primary.end(), name) !=
               shape.primary.end();
    };
    schemata::Table parent;
    parent.name    = "cv_parent";
    parent.columns = {integer("a", true, false), integer("b", true, false)};
    schemata::Table solo;
    solo.name    = "cv_solo";
    solo.columns = {integer("a", true, false)};

    schemata::Table child;
    child.name    = "cv_child";
    child.columns = {integer("a", keyed("a"), false), integer("b", keyed("b"), false),
                     integer("id", keyed("id"), true)};
    if (shape.with_c) {
        child.columns.push_back(integer("c", false, false));
    }
    schemata::ForeignKey pair;
    pair.name               = shape.pair;
    pair.columns            = {"a", "b"};
    pair.referenced_table   = "cv_parent";
    pair.referenced_columns = {"a", "b"};
    child.foreign_keys.push_back(pair);
    if (!shape.one.empty()) {
        schemata::ForeignKey one;
        one.name               = shape.one;
        one.columns            = {"a"};
        one.referenced_table   = "cv_solo";
        one.referenced_columns = {"a"};
        child.foreign_keys.push_back(one);
    }
    child.indexes = shape.indexes;

    schemata::Model model;
    model.add_table(std::move(parent));
    model.add_table(std::move(solo));
    model.add_table(std::move(child));
    return model;
}

/// The names of `cv_child`'s foreign keys, or of its indexes other than the
/// primary key, sorted and joined by `,`.
inline std::string covering_names(schemata::driver::Connection& db, bool indexes) {
    auto stmt = db.prepare(
        indexes ? "SELECT DISTINCT INDEX_NAME FROM information_schema.STATISTICS "
                  "WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'cv_child' "
                  "AND INDEX_NAME <> 'PRIMARY' ORDER BY INDEX_NAME"
                : "SELECT CONSTRAINT_NAME FROM information_schema.REFERENTIAL_CONSTRAINTS "
                  "WHERE CONSTRAINT_SCHEMA = DATABASE() AND TABLE_NAME = 'cv_child' "
                  "ORDER BY CONSTRAINT_NAME");
    std::string out;
    while (stmt->step()) {
        out += (out.empty() ? "" : ",") + stmt->get_string(0);
    }
    return out;
}

/// Build `shape` and put a row under each key.
inline void build_covering(schemata::driver::Connection& db, const CoveringShape& shape) {
    (void)schemata::ensure_schema(db, covering_model(shape));
    db.execute("INSERT INTO cv_parent (a, b) VALUES (1, 2)");
    db.execute("INSERT INTO cv_solo (a) VALUES (1)");
    db.execute(shape.with_c ? "INSERT INTO cv_child (a, b, id, c) VALUES (1, 2, 1, 0)"
                            : "INSERT INTO cv_child (a, b, id) VALUES (1, 2, 1)");
}

/// The pair key's index as a dump restore leaves it, as for `rn_child`.
inline void make_the_covering_keys_index_explicit(schemata::driver::Connection& db,
                                                  std::string_view              key) {
    db.execute(std::format("ALTER TABLE cv_child DROP FOREIGN KEY {}", key));
    db.execute(std::format("ALTER TABLE cv_child DROP INDEX {}", key));
    db.execute(std::format("ALTER TABLE cv_child ADD KEY {} (a, b)", key));
    db.execute(std::format("ALTER TABLE cv_child ADD CONSTRAINT {} FOREIGN KEY (a, b) "
                           "REFERENCES cv_parent (a, b)",
                           key));
}

/// One run of `model`, which has to leave `keys` and `indexes` on `cv_child`,
/// the pair key enforced, and nothing for a second run or a verify to find.
inline void check_one_run_reaches(schemata::driver::Connection& db,
                                  const schemata::Model& model, bool destructive,
                                  std::string_view keys, std::string_view indexes) {
    schemata::DiffOptions once;
    once.ignore_fingerprint = true;
    once.allow_destructive  = destructive;
    try {
        (void)schemata::ensure_schema(db, model, once);
    } catch (const std::exception& e) {
        ::sch_test::fail(__FILE__, __LINE__, e.what());
    }
    CHECK_EQ(covering_names(db, false), std::string(keys));
    CHECK_EQ(covering_names(db, true), std::string(indexes));
    CHECK_THROWS_AS(db.execute("INSERT INTO cv_child (a, b, id) VALUES (7, 7, 9)"),
                    schemata::constraint_violation);
    CHECK(schemata::verify_schema(db, model).empty());
    const auto second = schemata::ensure_schema(db, model, once);
    CHECK(second.diff.empty());
    CHECK_EQ(second.applied, std::size_t{0});
}

/// The primary key leads with the key's columns, so it is what the key
/// rests on; an index under the key's name beside it -- a dump's, since
/// InnoDB makes none here -- is reported and dropped as a widening.
inline void the_primary_key_covering_a_key_takes_its_own_index_away(std::string_view p,
                                                                    std::uint16_t    port,
                                                                    const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    CoveringShape shape;
    shape.primary = {"a", "b", "id"};
    build_covering(db, shape);
    CHECK_EQ(covering_names(db, true), std::string{});
    db.execute("ALTER TABLE cv_child ADD KEY fk_cv_pair (a, b)");

    const auto model = covering_model(shape);
    const auto drift = schemata::verify_schema(db, model);
    CHECK_EQ(drift.operations.size(), std::size_t{1});
    CHECK(drift.report().find("drop index 'fk_cv_pair' on 'cv_child'") != std::string::npos);
    CHECK(drift.report().find("the primary key covers the key") != std::string::npos);
    if (!drift.operations.empty()) {
        CHECK(drift.operations.front().severity == schemata::Severity::widening);
    }
    check_one_run_reaches(db, model, false, "fk_cv_pair", "");
}

/// The run moves the primary key to lead with a key's columns and renames
/// the key. `DROP PRIMARY KEY, ADD PRIMARY KEY` made InnoDB take its own
/// index for the key away, and the rename that followed renamed it: 1176,
/// with the primary key already moved. The index goes in the statement that
/// moves the key, InnoDB's or a dump's, and the rename names none.
inline void a_primary_key_moved_onto_a_renamed_key_takes_one_run(std::string_view p,
                                                                 std::uint16_t    port,
                                                                 const ConnectFn& c) {
    for (const bool explicit_index : {false, true}) {
        auto  s  = scratch(p, port, c);
        auto& db = s.db();
        CoveringShape built;
        built.pair = "fk_cv_old";
        build_covering(db, built);
        if (explicit_index) {
            make_the_covering_keys_index_explicit(db, "fk_cv_old");
        }
        CHECK_EQ(covering_names(db, true), std::string("fk_cv_old"));

        CoveringShape moved;
        moved.primary    = {"a", "b"};
        moved.pair       = "FK_cv_new";
        const auto model = covering_model(moved);
        const auto drift = schemata::verify_schema(db, model);
        CHECK(drift.report().find("with index 'fk_cv_old' dropped in the same statement") !=
              std::string::npos);
        check_one_run_reaches(db, model, true, "FK_cv_new", "");
        CHECK_EQ(session_int(db, "SELECT COUNT(*) FROM cv_child"), std::int64_t{1});
    }
}

/// Two keys leading with the same column share the one index InnoDB made,
/// under the wider key's name. The model declares an index over the wider
/// key's columns and renames both: the declared index takes both keys, the
/// shared one goes in the creating statement, and neither rename names it.
inline void two_covered_keys_sharing_an_index_end_on_the_declared_one(std::string_view p,
                                                                      std::uint16_t    port,
                                                                      const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    CoveringShape built;
    built.pair = "fk_cv_old";
    built.one  = "fk_cv_one_old";
    build_covering(db, built);
    // However many InnoDB made for the two, each is under its key's name.
    const auto before = covering_names(db, true);
    CHECK(before == "fk_cv_old" || before == "fk_cv_old,fk_cv_one_old" ||
          before == "fk_cv_one_old,fk_cv_old");

    CoveringShape covered;
    covered.pair       = "FK_cv_new";
    covered.one        = "FK_cv_one_new";
    covered.indexes    = {schemata::Index{"IX_cv_child_pair", {"a", "b"}, false}};
    const auto model   = covering_model(covered);
    const auto drift   = schemata::verify_schema(db, model);
    if (drift.has_destructive()) {
        ::sch_test::fail(__FILE__, __LINE__, drift.report());
    }
    check_one_run_reaches(db, model, false, "FK_cv_new,FK_cv_one_new", "IX_cv_child_pair");
    CHECK_THROWS_AS(db.execute("INSERT INTO cv_child (a, b, id) VALUES (9, 2, 9)"),
                    schemata::constraint_violation);
}

/// The reviewer's F1. A key rests on `x3`, an index the model then drops
/// while declaring `d3` over the same columns. The drop was rewritten to
/// leave an index under the key's name for the key to rest on, and the
/// CREATE INDEX then put `d3` beside it: the redundant index of SCH-0013,
/// made by the plan. The key goes straight from `x3` to `d3` in one
/// statement -- or, where the same run drops a column `x3` names, by way of
/// an index under its own name that goes as `d3` arrives.
inline void a_key_moves_from_a_dropped_index_to_the_declared_one_in_one_run(
    std::string_view p, std::uint16_t port, const ConnectFn& c) {
    for (const bool column_work : {false, true}) {
        auto  s  = scratch(p, port, c);
        auto& db = s.db();
        CoveringShape built;
        built.indexes = {schemata::Index{
            "x3", column_work ? std::vector<std::string>{"a", "b", "c"}
                              : std::vector<std::string>{"a", "b"},
            false}};
        build_covering(db, built);
        CHECK_EQ(covering_names(db, true), std::string("x3"));  // and the key rests on it

        CoveringShape wanted;
        wanted.indexes   = {schemata::Index{"d3", {"a", "b"}, false}};
        wanted.with_c    = !column_work;
        const auto model = covering_model(wanted);
        const auto drift = schemata::verify_schema(db, model);
        const auto report = drift.report();
        if (column_work) {
            CHECK(report.find("replaced in the same statement by an index named after "
                              "foreign key 'fk_cv_pair'") != std::string::npos);
            CHECK(report.find("create index 'd3' on 'cv_child' -- with index 'fk_cv_pair' "
                              "dropped in the same statement") != std::string::npos);
        } else {
            CHECK_EQ(drift.operations.size(), std::size_t{1});
            if (!drift.operations.empty()) {
                CHECK_EQ(drift.operations.front().statements.front(),
                         std::string("ALTER TABLE `cv_child` ADD INDEX `d3` (`a`, `b`), "
                                     "DROP INDEX `x3`"));
            }
        }
        CHECK(drift.has_destructive());  // an index nobody declares is dropped
        check_one_run_reaches(db, model, true, "fk_cv_pair", "d3");
    }
}

/// The key rests on `ix`, which the model then declares over another column
/// while declaring `d` over the key's columns, after it. The drop of `ix` was
/// held for `d`'s statement, and the new `ix` was created while the old one
/// still held the name: 1061, on every run. The old one comes off first,
/// replaced for the meantime, and the replacement goes as `d` arrives.
inline void a_dropped_index_whose_name_the_run_reuses_takes_one_run(std::string_view p,
                                                                    std::uint16_t    port,
                                                                    const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    CoveringShape built;
    built.indexes = {schemata::Index{"ix", {"a", "b"}, false}};
    build_covering(db, built);
    CHECK_EQ(covering_names(db, true), std::string("ix"));

    CoveringShape wanted;
    wanted.indexes   = {schemata::Index{"ix", {"c"}, false},
                        schemata::Index{"d", {"a", "b"}, false}};
    const auto model = covering_model(wanted);
    const auto drift = schemata::verify_schema(db, model);
    if (drift.has_destructive()) {
        ::sch_test::fail(__FILE__, __LINE__, drift.report());
    }
    check_one_run_reaches(db, model, false, "fk_cv_pair", "d,ix");
    CHECK_EQ(session_int(db, "SELECT COUNT(*) FROM information_schema.STATISTICS "
                             "WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'cv_child' "
                             "AND INDEX_NAME = 'ix' AND COLUMN_NAME = 'c'"),
             std::int64_t{1});
}

/// The model drops the index a key rests on, declares none, and moves the
/// primary key to lead with the key's columns. The index made for the key to
/// rest on meanwhile stayed beside the primary key, and the verify after the
/// run reported it. It goes in the statement that moves the key.
inline void a_replacement_goes_as_the_primary_key_arrives(std::string_view p,
                                                          std::uint16_t    port,
                                                          const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    CoveringShape built;
    built.indexes = {schemata::Index{"x3", {"a", "b"}, false}};
    build_covering(db, built);

    CoveringShape moved;
    moved.primary = {"a", "b"};
    check_one_run_reaches(db, covering_model(moved), true, "fk_cv_pair", "");
}

/// SCH-0025. The model drops the index a key rests on and renames the key,
/// and nothing arrives to cover it. The replacement was made under the key's
/// old name and left there by the rename: read next as an index nobody
/// declared, proposed for a destructive drop, and refused by the server
/// (1553). It is made under the model's name for the key -- and a run stopped
/// between the two statements leaves only the rename to do.
inline void a_replacement_for_a_renamed_key_is_named_as_the_model_names_it(
    std::string_view p, std::uint16_t port, const ConnectFn& c) {
    for (const bool stopped : {false, true}) {
        auto  s  = scratch(p, port, c);
        auto& db = s.db();
        CoveringShape built;
        built.pair    = "fk_cv_old";
        built.indexes = {schemata::Index{"x3", {"a", "b"}, false}};
        build_covering(db, built);

        CoveringShape wanted;
        wanted.pair      = "FK_cv_new";
        const auto model = covering_model(wanted);
        if (stopped) {
            // The first statement of the plan, and nothing after it.
            db.execute("ALTER TABLE cv_child DROP INDEX x3, ADD INDEX FK_cv_new (a, b)");
            const auto rest = schemata::verify_schema(db, model);
            CHECK_EQ(rest.operations.size(), std::size_t{1});
            if (rest.has_destructive()) {
                ::sch_test::fail(__FILE__, __LINE__, rest.report());
            }
        } else {
            const auto drift = schemata::verify_schema(db, model);
            CHECK(drift.report().find("named after foreign key 'FK_cv_new'") !=
                  std::string::npos);
        }
        check_one_run_reaches(db, model, !stopped, "FK_cv_new", "FK_cv_new");
    }
}

/// `px_parent (code)` and `px_child (id, code)` with a key over `code`; with
/// `indexed`, the child declares `IX_px_code (code)`.
inline schemata::Model prefix_model(bool indexed) {
    schemata::Column code;
    code.name        = "code";
    code.type        = schemata::ColumnType::text;
    code.max_length  = 40;
    code.primary_key = true;
    code.nullable    = false;
    schemata::Table parent;
    parent.name    = "px_parent";
    parent.columns = {code};

    schemata::Column id;
    id.name        = "id";
    id.type        = schemata::ColumnType::int64;
    id.primary_key = true;
    id.nullable    = false;
    code.primary_key = false;
    schemata::Table child;
    child.name    = "px_child";
    child.columns = {id, code};
    schemata::ForeignKey fk;
    fk.name               = "fk_px";
    fk.columns            = {"code"};
    fk.referenced_table   = "px_parent";
    fk.referenced_columns = {"code"};
    child.foreign_keys.push_back(fk);
    if (indexed) {
        child.indexes.push_back(schemata::Index{"IX_px_code", {"code"}, false});
    }

    schemata::Model model;
    model.add_table(std::move(parent));
    model.add_table(std::move(child));
    return model;
}

/// The reviewer's F2. An index over the first characters of a column, under
/// the declared index's name, matches it -- and InnoDB rests no key on it, so
/// its own index for the key stays the only thing the key has. Taken for a
/// live cover, it had that index dropped: 1553, on every run. It is no
/// cover, and the key's index stays, unreported.
inline void a_prefix_index_under_the_declared_name_covers_no_key(std::string_view p,
                                                                 std::uint16_t    port,
                                                                 const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    (void)schemata::ensure_schema(db, prefix_model(false));
    db.execute("CREATE INDEX IX_px_code ON px_child (code(8))");
    CHECK_EQ(session_int(db, "SELECT COUNT(DISTINCT INDEX_NAME) FROM "
                             "information_schema.STATISTICS WHERE TABLE_SCHEMA = DATABASE() "
                             "AND TABLE_NAME = 'px_child' AND INDEX_NAME <> 'PRIMARY'"),
             std::int64_t{2});  // InnoDB's own stays: the prefix index backs nothing

    const auto model = prefix_model(true);
    const auto drift = schemata::verify_schema(db, model);
    if (!drift.empty()) {
        ::sch_test::fail(__FILE__, __LINE__, drift.report());
    }
    schemata::DiffOptions once;
    once.ignore_fingerprint = true;
    try {
        CHECK_EQ(schemata::ensure_schema(db, model, once).applied, std::size_t{0});
    } catch (const std::exception& e) {
        ::sch_test::fail(__FILE__, __LINE__, e.what());
    }
    CHECK_EQ(session_int(db, "SELECT COUNT(*) FROM information_schema.STATISTICS "
                             "WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'px_child' "
                             "AND INDEX_NAME = 'fk_px'"),
             std::int64_t{1});
}

// ---------------------------------------------------------------------------
// A column's own CHECK is named alike however it arrives (M4)
// ---------------------------------------------------------------------------

/// `ck_items (id, level INT CHECK (level >= 1), note)`; with `wide`, `level`
/// is BIGINT, and with `graded` the table gains a nullable
/// `grade INT CHECK (grade <= 9)`.
inline schemata::Model checked_model(bool wide, bool graded) {
    schemata::Column id;
    id.name        = "id";
    id.type        = schemata::ColumnType::int64;
    id.primary_key = true;
    schemata::Column level;
    level.name  = "level";
    level.type  = wide ? schemata::ColumnType::int64 : schemata::ColumnType::int32;
    level.check = "level >= 1";
    schemata::Column note;
    note.name       = "note";
    note.type       = schemata::ColumnType::text;
    note.max_length = 20;
    note.nullable   = true;

    schemata::Table table;
    table.name    = "ck_items";
    table.columns = {id, level, note};
    if (graded) {
        schemata::Column grade;
        grade.name     = "grade";
        grade.type     = schemata::ColumnType::int32;
        grade.nullable = true;
        grade.check    = "grade <= 9";
        table.columns.push_back(grade);
    }
    schemata::Model model;
    model.add_table(std::move(table));
    return model;
}

/// The names of `ck_items`' CHECKs, sorted and joined by `,`.
inline std::string check_names(schemata::driver::Connection& db) {
    auto stmt = db.prepare(
        db.dialect() == schemata::Dialect::mariadb
            ? "SELECT CONSTRAINT_NAME FROM information_schema.CHECK_CONSTRAINTS "
              "WHERE CONSTRAINT_SCHEMA = DATABASE() AND TABLE_NAME = 'ck_items' "
              "ORDER BY CONSTRAINT_NAME"
            : "SELECT CONSTRAINT_NAME FROM information_schema.TABLE_CONSTRAINTS "
              "WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'ck_items' "
              "AND CONSTRAINT_TYPE = 'CHECK' ORDER BY CONSTRAINT_NAME");
    std::string out;
    while (stmt->step()) {
        out += (out.empty() ? "" : ",") + stmt->get_string(0);
    }
    return out;
}

/// Review item M4. CREATE TABLE wrote a column's CHECK beside the column, so
/// the server named it -- `ck_items_chk_1` on MySQL, `level` on MariaDB --
/// while one the differ added later was `CK_ck_items_level`: one model, two
/// spellings, depending on how the schema had grown. Now CREATE TABLE names it
/// as the ALTER does, a column added with a CHECK carries one constraint of
/// that name (not a second, the server's, beside the column), and a MODIFY
/// of the column adds no copy. A table already built under the server's
/// names is matched by what its CHECKs say: nothing to rename, and a MODIFY
/// keeps the one it has.
inline void a_column_check_is_named_alike_however_it_arrives(std::string_view p,
                                                             std::uint16_t    port,
                                                             const ConnectFn& c) {
    schemata::DiffOptions again;
    again.ignore_fingerprint = true;
    {
        auto  s  = scratch(p, port, c);
        auto& db = s.db();
        (void)schemata::ensure_schema(db, checked_model(false, false));
        CHECK_EQ(check_names(db), std::string("CK_ck_items_level"));
        db.execute("INSERT INTO ck_items (id, level) VALUES (1, 5)");

        // Widened: the column is redefined, and its CHECK is not copied.
        CHECK_NOTHROW(schemata::ensure_schema(db, checked_model(true, false), again));
        CHECK_EQ(check_names(db), std::string("CK_ck_items_level"));

        // A column added with a CHECK of its own: one constraint, so named.
        schemata::DiffOptions anyway = again;
        anyway.allow_destructive     = true;
        CHECK_NOTHROW(schemata::ensure_schema(db, checked_model(true, true), anyway));
        CHECK_EQ(check_names(db), std::string("CK_ck_items_grade,CK_ck_items_level"));
        CHECK_THROWS_AS(
            db.execute("INSERT INTO ck_items (id, level, grade) VALUES (2, 5, 10)"),
            schemata::check_violation);
        CHECK(schemata::verify_schema(db, checked_model(true, true)).empty());
        CHECK(schemata::ensure_schema(db, checked_model(true, true), again).diff.empty());

        // As a fresh build of the same model has them.
        auto fresh = scratch(p, port, c);
        (void)schemata::ensure_schema(fresh.db(), checked_model(true, true));
        CHECK_EQ(check_names(fresh.db()), check_names(db));
    }
    {
        auto  s  = scratch(p, port, c);
        auto& db = s.db();
        db.execute("CREATE TABLE ck_items (id BIGINT NOT NULL PRIMARY KEY, "
                   "level INT NOT NULL CHECK (level >= 1), note VARCHAR(20) NULL)");
        const auto servers = check_names(db);
        CHECK_EQ(servers, std::string(db.dialect() == schemata::Dialect::mysql
                                          ? "ck_items_chk_1"
                                          : "level"));

        CHECK(schemata::verify_schema(db, checked_model(false, false)).empty());
        CHECK(schemata::ensure_schema(db, checked_model(false, false)).diff.empty());

        CHECK_NOTHROW(schemata::ensure_schema(db, checked_model(true, false), again));
        CHECK_EQ(check_names(db), servers);
        CHECK_THROWS_AS(db.execute("INSERT INTO ck_items (id, level) VALUES (1, 0)"),
                        schemata::check_violation);
        CHECK(schemata::verify_schema(db, checked_model(true, false)).empty());
    }
}

/// A model that gives no default says nothing about a column that names no
/// collation, whatever the server has it under.
inline void without_a_default_a_columns_collation_is_its_own(std::string_view p,
                                                              std::uint16_t    port,
                                                              const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    const auto model = column_collation_model(false);
    (void)schemata::ensure_schema(db, model);
    db.execute("ALTER TABLE ccx_parent MODIFY COLUMN title VARCHAR(40) NOT NULL "
               "COLLATE utf8mb4_general_ci");
    db.execute("ALTER TABLE ccx_child MODIFY COLUMN note VARCHAR(30) NOT NULL "
               "COLLATE utf8mb4_bin");
    CHECK(schemata::verify_schema(db, model).empty());
    schemata::DiffOptions again;
    again.ignore_fingerprint = true;
    CHECK(schemata::ensure_schema(db, model, again).diff.operations.empty());
    CHECK_EQ(column_collation(db, "ccx_parent", "title"), std::string("utf8mb4_general_ci"));
}

// ---------------------------------------------------------------------------
// Multi-row writes: what the MySQL family alone does with them. What every
// engine does is in bulk_roundtrip.h.
// ---------------------------------------------------------------------------

/// ON DUPLICATE KEY UPDATE fires on any unique key, so an upsert must key on
/// one the table has -- as the model has it, or as the server reports it.
inline void a_bulk_upsert_keys_only_on_a_unique_key(std::string_view p, std::uint16_t port,
                                                    const ConnectFn& c) {
    namespace bulk = sch_test::bulk_roundtrip;
    using schemata::Value;

    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    (void)schemata::ensure_schema(db, bulk::model());
    CHECK_EQ(schemata::insert_many(db, bulk::model(), bulk::items(1, 2)), std::int64_t{2});

    // The model's: a column that is no unique key is refused, naming why.
    schemata::BulkOptions by_name;
    by_name.key_columns = {"name"};
    const auto refused  = bulk::message_of<schemata::query_build_error>([&] {
        (void)schemata::upsert_many(db, bulk::model(), bulk::items(1, 1), by_name);
    });
    CHECK(refused.find("ON DUPLICATE KEY UPDATE fires on a collision with any unique key") !=
          std::string::npos);

    // A unique column is a key: the row with that code is found and renamed.
    schemata::BulkOptions by_code;
    by_code.key_columns    = {"code"};
    by_code.update_columns = std::vector<std::string>{"name"};
    std::vector<bulk::Item> renamed{bulk::item(50, "found by code")};
    renamed[0].code = "c1";
    CHECK_EQ(schemata::upsert_many(db, bulk::model(), renamed, by_code), std::int64_t{2});
    CHECK_EQ(bulk::find(db, 1)->name, std::string("found by code"));
    CHECK_EQ(bulk::count(db, "bulk_items"), std::int64_t{2});

    // The server's, for a table the model does not hold. A prefix index is
    // unique over less than its column, so it is not a key to name.
    db.execute("CREATE TABLE raw_people (id INT PRIMARY KEY, email VARCHAR(64), v INT, "
               "handle VARCHAR(64), UNIQUE KEY u_email (email), UNIQUE KEY u_handle "
               "(handle(4)))");
    db.execute("INSERT INTO raw_people VALUES (1, 'a@x', 1, 'aaaa1'), (2, 'b@x', 2, 'bbbb2')");
    const std::vector<std::string> columns{"id", "email", "v", "handle"};

    for (const std::vector<std::string>& keys :
         {std::vector<std::string>{"v"}, std::vector<std::string>{"handle"},
          std::vector<std::string>{"id", "email"}}) {
        schemata::BulkOptions options;
        options.key_columns = keys;
        CHECK_THROWS_AS(schemata::upsert_rows(db, "raw_people", columns,
                                              {{Value(std::int64_t{3}), Value("c@x"),
                                                Value(std::int64_t{3}), Value("cccc3")}},
                                              options),
                        schemata::query_build_error);
    }
    CHECK_EQ(bulk::count(db, "raw_people"), std::int64_t{2});

    schemata::BulkOptions by_email;
    by_email.key_columns    = {"EMAIL"};
    by_email.update_columns = std::vector<std::string>{"v"};
    (void)schemata::upsert_rows(db, "raw_people", columns,
                                {{Value(std::int64_t{9}), Value("b@x"),
                                  Value(std::int64_t{20}), Value("zzzz9")}},
                                by_email);
    CHECK_EQ(session_int(db, "SELECT v FROM raw_people WHERE id = 2"), std::int64_t{20});

    // What the engine does and no check can stop: keyed on the id, a row that
    // collides on the email instead overwrites the row holding that email.
    schemata::BulkOptions by_id;
    by_id.key_columns    = {"id"};
    by_id.update_columns = std::vector<std::string>{"v"};
    (void)schemata::upsert_rows(db, "raw_people", columns,
                                {{Value(std::int64_t{3}), Value("a@x"),
                                  Value(std::int64_t{30}), Value("cccc3")}},
                                by_id);
    CHECK_EQ(bulk::count(db, "raw_people"), std::int64_t{2});
    CHECK_EQ(session_int(db, "SELECT v FROM raw_people WHERE id = 1"), std::int64_t{30});
}

/// With found_rows, a row an upsert leaves as it was counts one, not none.
inline void a_bulk_upsert_counts_an_unchanged_row_under_found_rows(std::string_view p,
                                                                   std::uint16_t    port,
                                                                   const ConnectFn& c) {
    namespace bulk = sch_test::bulk_roundtrip;

    auto s = scratch(p, port, c);
    (void)schemata::ensure_schema(s.db(), bulk::model());
    CHECK_EQ(schemata::insert_many(s.db(), bulk::model(), bulk::items(1, 2)), std::int64_t{2});

    auto options       = scratch_options(p, port, s);
    options.found_rows = true;
    auto db            = c(options);

    // One unchanged, one overwritten, one inserted.
    std::vector<bulk::Item> rows{bulk::item(1, "item 1", 10), bulk::item(2, "two", 20),
                                 bulk::item(3, "three", 30)};
    CHECK_EQ(schemata::upsert_many(*db, bulk::model(), rows), std::int64_t{1 + 2 + 1});
    CHECK_EQ(schemata::upsert_many(s.db(), bulk::model(), rows), std::int64_t{0});
}

/// Every full statement has the same text, so the statement cache prepares
/// it once; the short one at the end has a text of its own, and is prepared
/// once as well where the next call ends on as many rows.
inline void a_bulk_write_prepares_its_full_statements_once(std::string_view p,
                                                           std::uint16_t    port,
                                                           const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE sc (id INT PRIMARY KEY, v INT)");
    schemata::driver::StatementCacheOptions cache;
    cache.max_statements = 4;
    db.set_statement_cache(cache);

    const auto rows_from = [](std::int64_t first) {
        std::vector<std::vector<schemata::Value>> rows;
        for (std::int64_t id = first; id < first + 35; ++id) {
            rows.push_back({schemata::Value(id), schemata::Value(id)});
        }
        return rows;
    };
    schemata::BulkOptions options;
    options.max_rows_per_statement = 10;

    // Each count also takes in stmt_counts' own statement: a prepare and an
    // execute before it reads, and its close after.
    const auto a = stmt_counts(db);
    CHECK_EQ(schemata::insert_rows(db, "sc", {"id", "v"}, rows_from(1), options),
             std::int64_t{35});
    const auto b = stmt_counts(db);
    // max_allowed_packet, the full statement, the short one. Only the first
    // is closed: it is asked once, and not through the cache.
    CHECK_EQ(b.prepares - a.prepares, std::int64_t{1 + 1 + 1 + 1});
    CHECK_EQ(b.executes - a.executes, std::int64_t{1 + 3 + 1 + 1});
    CHECK_EQ(b.closes - a.closes, std::int64_t{1 + 1});

    CHECK_EQ(schemata::insert_rows(db, "sc", {"id", "v"}, rows_from(101), options),
             std::int64_t{35});
    const auto d = stmt_counts(db);
    // Nothing but Executes: three full statements and the short one. The
    // packet is not asked for twice.
    CHECK_EQ(d.prepares - b.prepares, std::int64_t{0 + 1});
    CHECK_EQ(d.executes - b.executes, std::int64_t{3 + 1 + 1});
    CHECK_EQ(d.closes - b.closes, std::int64_t{0 + 1});
    CHECK_EQ(session_int(db, "SELECT COUNT(*) FROM sc"), std::int64_t{70});
}

/// A one-row bulk write repeated is one Execute a call after the first, with
/// the statement cache on: the statement is kept, and neither the packet nor
/// the table's keys are asked for again.
inline void a_repeated_one_row_bulk_write_is_one_execute(std::string_view p,
                                                         std::uint16_t    port,
                                                         const ConnectFn& c) {
    using schemata::Value;
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE one (id INT PRIMARY KEY, v INT)");
    schemata::driver::StatementCacheOptions cache;
    cache.max_statements = 4;
    db.set_statement_cache(cache);

    schemata::BulkOptions by_id;
    by_id.key_columns = {"id"};
    const auto upsert = [&](std::int64_t v) {
        (void)schemata::upsert_rows(db, "one", {"id", "v"}, {{Value(std::int64_t{1}), Value(v)}},
                                    by_id);
    };

    // Each count also takes in stmt_counts' own statement: a prepare and an
    // execute before it reads, and its close after.
    const auto a = stmt_counts(db);
    upsert(1);
    const auto b = stmt_counts(db);
    // max_allowed_packet and SHOW INDEX, each prepared, run and closed; then
    // the statement, prepared and run.
    CHECK_EQ(b.prepares - a.prepares, std::int64_t{2 + 1 + 1});
    CHECK_EQ(b.executes - a.executes, std::int64_t{2 + 1 + 1});
    CHECK_EQ(b.closes - a.closes, std::int64_t{2 + 0 + 1});

    auto before = b;
    for (std::int64_t v = 2; v <= 4; ++v) {
        upsert(v);
        const auto after = stmt_counts(db);
        CHECK_EQ(after.prepares - before.prepares, std::int64_t{0 + 1});
        CHECK_EQ(after.executes - before.executes, std::int64_t{1 + 1});
        CHECK_EQ(after.closes - before.closes, std::int64_t{0 + 1});
        before = after;
    }
    CHECK_EQ(session_int(db, "SELECT v FROM one WHERE id = 1"), std::int64_t{4});

    // The insert the same: prepared with its first call, one Execute after.
    before = stmt_counts(db);
    for (std::int64_t id = 2; id <= 4; ++id) {
        CHECK_EQ(schemata::insert_rows(db, "one", {"id", "v"}, {{Value(id), Value(id)}}),
                 std::int64_t{1});
        const auto after = stmt_counts(db);
        CHECK_EQ(after.prepares - before.prepares, std::int64_t{(id == 2 ? 1 : 0) + 1});
        CHECK_EQ(after.executes - before.executes, std::int64_t{1 + 1});
        CHECK_EQ(after.closes - before.closes, std::int64_t{0 + 1});
        before = after;
    }
    CHECK_EQ(session_int(db, "SELECT COUNT(*) FROM one"), std::int64_t{4});
}

/// A call of a hundred rows -- short of a full statement -- repeated in one
/// shape is one Execute after the first. A caller varying its row count
/// around it prepares and, past the bound, closes one statement for each new
/// count, and never the one in use.
inline void a_repeated_bulk_write_of_one_shape_is_one_execute(std::string_view p,
                                                              std::uint16_t    port,
                                                              const ConnectFn& c) {
    using schemata::Value;
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE hs (id INT PRIMARY KEY, v INT)");
    schemata::driver::StatementCacheOptions cache;
    cache.max_statements = 8;  // so four statements cut short at most
    db.set_statement_cache(cache);

    schemata::BulkOptions by_id;
    by_id.key_columns = {"id"};
    std::int64_t tick = 0;
    // Rows 1 to `count`, overwritten each call.
    const auto upsert = [&](std::size_t count) {
        ++tick;
        std::vector<std::vector<Value>> rows;
        for (std::size_t i = 1; i <= count; ++i) {
            rows.push_back({Value(static_cast<std::int64_t>(i)), Value(tick)});
        }
        (void)schemata::upsert_rows(db, "hs", {"id", "v"}, rows, by_id);
    };

    const auto a = stmt_counts(db);
    upsert(100);
    const auto b = stmt_counts(db);
    // max_allowed_packet and SHOW INDEX, each prepared, run and closed; then
    // the statement, prepared and run.
    CHECK_EQ(b.prepares - a.prepares, std::int64_t{2 + 1 + 1});
    CHECK_EQ(b.executes - a.executes, std::int64_t{2 + 1 + 1});
    CHECK_EQ(b.closes - a.closes, std::int64_t{2 + 0 + 1});

    auto before = b;
    for (int call = 0; call < 3; ++call) {
        upsert(100);
        const auto after = stmt_counts(db);
        CHECK_EQ(after.prepares - before.prepares, std::int64_t{0 + 1});
        CHECK_EQ(after.executes - before.executes, std::int64_t{1 + 1});
        CHECK_EQ(after.closes - before.closes, std::int64_t{0 + 1});
        before = after;
    }

    // Thirty-nine other row counts, the hundred rows again after each. Every
    // new count is a Prepare; with four kept at most, and the hundred rows
    // one of them, every count from the fourth on closes the oldest of the
    // other three: thirty-six. The hundred rows are never prepared again.
    for (std::size_t count = 2; count <= 40; ++count) {
        upsert(count);
        upsert(100);
        CHECK(db.cached_statements() <= std::size_t{4});
    }
    const auto d = stmt_counts(db);
    CHECK_EQ(d.prepares - before.prepares, std::int64_t{39 + 1});
    CHECK_EQ(d.executes - before.executes, std::int64_t{39 + 39 + 1});
    CHECK_EQ(d.closes - before.closes, std::int64_t{36 + 1});
    CHECK_EQ(db.cached_statements(), std::size_t{4});
    CHECK_EQ(session_int(db, "SELECT COUNT(*) FROM hs"), std::int64_t{100});
    CHECK_EQ(session_int(db, "SELECT COUNT(*) FROM hs WHERE v = " + std::to_string(tick)),
             std::int64_t{100});
}

/// max_allowed_packet is read once per session, whether the statement cache
/// is on or not: not again after the cache is emptied, since nothing sent
/// through a session can change its value, and again after a session reset.
inline void a_bulk_write_reads_the_packet_once_per_session(std::string_view p,
                                                           std::uint16_t    port,
                                                           const ConnectFn& c) {
    using schemata::Value;
    auto s = scratch(p, port, c);
    s.db().execute("CREATE TABLE pk (id INT PRIMARY KEY, v INT)");

    // With no statement cache: every statement is prepared, run and closed.
    auto         plain = c(scratch_options(p, port, s));
    std::int64_t id    = 0;
    const auto insert = [&](schemata::driver::Connection& db) {
        ++id;
        CHECK_EQ(schemata::insert_rows(db, "pk", {"id", "v"}, {{Value(id), Value(id)}}),
                 std::int64_t{1});
    };
    // What one call cost: its statements, without stmt_counts' own.
    const auto cost = [&](schemata::driver::Connection& db) {
        const auto a = stmt_counts(db);
        insert(db);
        const auto b = stmt_counts(db);
        return StmtCounts{b.prepares - a.prepares - 1, b.executes - a.executes - 1,
                          b.closes - a.closes - 1};
    };

    auto first = cost(*plain);
    CHECK_EQ(first.prepares, std::int64_t{2});  // the packet, and the insert
    CHECK_EQ(first.executes, std::int64_t{2});
    CHECK_EQ(first.closes, std::int64_t{2});
    for (int call = 0; call < 2; ++call) {
        const auto next = cost(*plain);
        CHECK_EQ(next.prepares, std::int64_t{1});  // the insert alone
        CHECK_EQ(next.executes, std::int64_t{1});
        CHECK_EQ(next.closes, std::int64_t{1});
    }

    // The session's value is read only, which is what makes once enough.
    CHECK_THROWS_AS(plain->execute("SET SESSION max_allowed_packet = 1048576"),
                    schemata::database_error);

    // With the cache on, and emptied: the insert is prepared again, the
    // packet is not read again.
    auto& db = s.db();
    schemata::driver::StatementCacheOptions cache;
    cache.max_statements = 4;
    db.set_statement_cache(cache);
    first = cost(db);
    CHECK_EQ(first.prepares, std::int64_t{2});
    CHECK_EQ(first.executes, std::int64_t{2});
    CHECK_EQ(first.closes, std::int64_t{1});  // the packet's; the insert is kept
    db.clear_statement_cache();
    auto next = cost(db);
    CHECK_EQ(next.prepares, std::int64_t{1});
    CHECK_EQ(next.executes, std::int64_t{1});
    db.execute("CREATE TABLE pk_other (id INT PRIMARY KEY)");  // DDL empties it too
    next = cost(db);
    CHECK_EQ(next.prepares, std::int64_t{1});
    CHECK_EQ(next.executes, std::int64_t{1});

    // A session reset starts a session, which takes the global value as it is
    // by then: read again, once.
    db.reset_session();
    next = cost(db);
    CHECK_EQ(next.prepares, std::int64_t{2});
    CHECK_EQ(next.executes, std::int64_t{2});
    next = cost(db);
    CHECK_EQ(next.prepares, std::int64_t{0});
    CHECK_EQ(next.executes, std::int64_t{1});
    CHECK_EQ(session_int(db, "SELECT COUNT(*) FROM pk"), id);
}

/// With the statement cache on and no max_rows_per_statement, a call is cut
/// to statements of 4,096 parameters, so the full ones share a text whatever
/// the call's row count; a call that fits in one statement is kept by its
/// shape; max_rows_per_statement set past the default sends one statement as
/// before, too large to keep; a call the cut splits is all or nothing; and
/// with the cache off nothing is cut that was not before.
inline void a_bulk_write_is_cut_to_4096_parameters_by_default(std::string_view p,
                                                              std::uint16_t    port,
                                                              const ConnectFn& c) {
    using schemata::Value;
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE dc (id INT PRIMARY KEY, v INT)");
    schemata::driver::StatementCacheOptions cache;
    cache.max_statements = 8;
    db.set_statement_cache(cache);

    std::int64_t next = 1;
    const auto rows_of = [&](std::size_t count) {
        std::vector<std::vector<Value>> rows;
        for (std::size_t i = 0; i < count; ++i, ++next) {
            rows.push_back({Value(next), Value(next)});
        }
        return rows;
    };
    // What one call cost: its statements, without stmt_counts' own.
    const auto cost = [&](std::size_t count, const schemata::BulkOptions& options = {}) {
        const auto rows = rows_of(count);
        const auto a    = stmt_counts(db);
        CHECK_EQ(schemata::insert_rows(db, "dc", {"id", "v"}, rows, options),
                 static_cast<std::int64_t>(count));
        const auto b = stmt_counts(db);
        return StmtCounts{b.prepares - a.prepares - 1, b.executes - a.executes - 1,
                          b.closes - a.closes - 1};
    };

    // 5,000 rows of two columns: two statements of 2,048 rows and one of 904.
    auto call = cost(5000);
    CHECK_EQ(call.prepares, std::int64_t{1 + 1 + 1});  // the packet, the full, the short
    CHECK_EQ(call.executes, std::int64_t{1 + 2 + 1});
    CHECK_EQ(call.closes, std::int64_t{1});  // the packet's
    call = cost(5000);
    CHECK_EQ(call.prepares, std::int64_t{0});
    CHECK_EQ(call.executes, std::int64_t{2 + 1});
    CHECK_EQ(call.closes, std::int64_t{0});

    // Another row count: the full statement is the one already kept, and
    // only the last is new.
    call = cost(4500);
    CHECK_EQ(call.prepares, std::int64_t{1});
    CHECK_EQ(call.executes, std::int64_t{2 + 1});
    CHECK_EQ(call.closes, std::int64_t{0});

    // A call of exactly a full statement is that statement.
    call = cost(2048);
    CHECK_EQ(call.prepares, std::int64_t{0});
    CHECK_EQ(call.executes, std::int64_t{1});

    // One that fits in a single statement, short of a full one: prepared the
    // first time, run the second.
    call = cost(300);
    CHECK_EQ(call.prepares, std::int64_t{1});
    CHECK_EQ(call.executes, std::int64_t{1});
    CHECK_EQ(call.closes, std::int64_t{0});
    call = cost(300);
    CHECK_EQ(call.prepares, std::int64_t{0});
    CHECK_EQ(call.executes, std::int64_t{1});
    CHECK_EQ(call.closes, std::int64_t{0});

    // max_rows_per_statement lifts the default: 10,000 parameters in one
    // statement, as before.
    schemata::BulkOptions whole;
    whole.max_rows_per_statement = 65535;
    call = cost(5000, whole);
    CHECK_EQ(call.prepares, std::int64_t{1});
    CHECK_EQ(call.executes, std::int64_t{1});
    CHECK_EQ(call.closes, std::int64_t{1});  // 10,000 parameters: not kept
    CHECK_EQ(session_int(db, "SELECT COUNT(*) FROM dc"), next - 1);

    // A call the default cuts in three, the third colliding with a row
    // already there: nothing of it is written, no transaction is left open,
    // and the same rows done right go in.
    const auto written = next - 1;
    auto       bad     = rows_of(5000);
    bad[4500]          = {Value(std::int64_t{1}), Value(std::int64_t{0})};
    CHECK_THROWS_AS(schemata::insert_rows(db, "dc", {"id", "v"}, bad),
                    schemata::constraint_violation);
    CHECK(!db.in_transaction());
    CHECK_EQ(session_int(db, "SELECT COUNT(*) FROM dc"), written);
    bad[4500] = {Value(next), Value(next)};
    ++next;
    CHECK_EQ(schemata::insert_rows(db, "dc", {"id", "v"}, bad), std::int64_t{5000});
    CHECK_EQ(session_int(db, "SELECT COUNT(*) FROM dc"), written + 5000);

    // With the statement cache off the call is one statement, as before:
    // the packet and the statement, each prepared, run and closed.
    auto       plain = c(scratch_options(p, port, s));
    const auto rows  = rows_of(5000);
    const auto a     = stmt_counts(*plain);
    CHECK_EQ(schemata::insert_rows(*plain, "dc", {"id", "v"}, rows), std::int64_t{5000});
    const auto b = stmt_counts(*plain);
    CHECK_EQ(b.prepares - a.prepares, std::int64_t{1 + 1 + 1});
    CHECK_EQ(b.executes - a.executes, std::int64_t{1 + 1 + 1});
    CHECK_EQ(b.closes - a.closes, std::int64_t{1 + 1 + 1});
    CHECK_EQ(session_status(*plain, "Com_begin"), std::string("0"));
}

/// A cache full of statements nobody is running, and a bulk writer arriving
/// after it filled. One, two, three or four shapes repeating: each is
/// prepared and closed on its own the first time, prepared and kept the
/// second -- one of the cold statements closed for it -- and one Execute from
/// its third call on. Then thirty-nine row counts sent once each around a
/// hundred-row call: each prepared and closed on its own, the hundred rows
/// never prepared again, and none of the caller's statements displaced.
inline void a_repeated_bulk_write_in_a_full_cache_is_one_execute_from_its_third_call(
    std::string_view p, std::uint16_t port, const ConnectFn& c) {
    using schemata::Value;
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE fc (id INT PRIMARY KEY, v INT)");
    schemata::driver::StatementCacheOptions cache;
    cache.max_statements = 8;
    db.set_statement_cache(cache);

    std::int64_t next = 1;
    const auto insert = [&](std::size_t count) {
        std::vector<std::vector<Value>> rows;
        for (std::size_t i = 0; i < count; ++i, ++next) {
            rows.push_back({Value(next), Value(next)});
        }
        CHECK_EQ(schemata::insert_rows(db, "fc", {"id", "v"}, rows),
                 static_cast<std::int64_t>(count));
    };
    std::vector<std::string> own;
    for (int i = 0; i < 8; ++i) {
        own.push_back(std::format("SELECT COUNT(*) FROM fc WHERE id > {}", i));
    }
    const auto fill = [&] {
        db.clear_statement_cache();
        for (const auto& sql : own) {
            auto stmt = db.prepare_cached(sql);
            CHECK(stmt->step());
        }
        CHECK_EQ(db.cached_statements(), std::size_t{8});
    };
    insert(1);  // max_allowed_packet, read once and out of the way

    const std::vector<std::size_t> shapes{1, 100, 7, 33};
    for (std::int64_t repeating = 1; repeating <= 4; ++repeating) {
        fill();
        // Each count also takes in stmt_counts' own statement: a prepare and
        // an execute before it reads, and its close after.
        auto before = stmt_counts(db);
        const auto round = [&] {
            for (std::int64_t i = 0; i < repeating; ++i) {
                insert(shapes[static_cast<std::size_t>(i)]);
            }
            const auto after = stmt_counts(db);
            const StmtCounts cost{after.prepares - before.prepares - 1,
                                  after.executes - before.executes - 1,
                                  after.closes - before.closes - 1};
            before = after;
            return cost;
        };
        auto cost = round();  // not kept: prepared, run, closed
        CHECK_EQ(cost.prepares, repeating);
        CHECK_EQ(cost.executes, repeating);
        CHECK_EQ(cost.closes, repeating);
        cost = round();  // kept: prepared and run, a cold statement closed for each
        CHECK_EQ(cost.prepares, repeating);
        CHECK_EQ(cost.executes, repeating);
        CHECK_EQ(cost.closes, repeating);
        for (int more = 0; more < 3; ++more) {
            cost = round();
            CHECK_EQ(cost.prepares, std::int64_t{0});
            CHECK_EQ(cost.executes, repeating);
            CHECK_EQ(cost.closes, std::int64_t{0});
        }
        CHECK_EQ(db.cached_statements(), std::size_t{8});
    }

    // The four are kept. Thirty-nine counts sent once each, the hundred rows
    // after each: 39 statements prepared, run and closed, 39 Executes of the
    // hundred rows, and nothing of the cache touched.
    const auto a = stmt_counts(db);
    for (std::size_t count = 200; count < 239; ++count) {
        insert(count);
        insert(100);
        CHECK_EQ(db.cached_statements(), std::size_t{8});
    }
    const auto b = stmt_counts(db);
    CHECK_EQ(b.prepares - a.prepares, std::int64_t{39 + 1});
    CHECK_EQ(b.executes - a.executes, std::int64_t{39 + 39 + 1});
    CHECK_EQ(b.closes - a.closes, std::int64_t{39 + 1});

    // All eight of the caller's, lent together so that one prepared afresh
    // pushes no other out: the four the repeating shapes took are prepared
    // again, and no fifth.
    {
        std::vector<schemata::driver::CachedStatement> lent;
        for (const auto& sql : own) {
            lent.push_back(db.prepare_cached(sql));
        }
        const auto e = stmt_counts(db);
        CHECK_EQ(e.prepares - b.prepares, std::int64_t{4 + 1});
    }
    CHECK_EQ(session_int(db, "SELECT COUNT(*) FROM fc"), next - 1);
}

/// Ninety-nine row counts a round, two rows to a hundred, in a cache of 256.
/// At the default bound of sixteen the first sixteen are kept and the rest
/// are sent as chunks, nineteen statements prepared in all. With
/// `max_partial_bulk_statements` at 128 each is prepared once and every round
/// after is Executes alone. And in a cache that was full before the first of
/// them, each earns its place on its second sending -- which takes the
/// connection remembering all ninety-nine between -- and is Executes alone
/// from its third.
inline void ninety_nine_row_counts_are_kept_under_a_raised_bound(std::string_view p,
                                                                 std::uint16_t    port,
                                                                 const ConnectFn& c) {
    using schemata::Value;
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE nn (id INT PRIMARY KEY, v INT)");
    schemata::driver::StatementCacheOptions cache;
    cache.max_statements = 256;
    db.set_statement_cache(cache);

    std::int64_t next = 1;
    const auto insert = [&](std::size_t count) {
        std::vector<std::vector<Value>> rows;
        for (std::size_t i = 0; i < count; ++i, ++next) {
            rows.push_back({Value(next), Value(next)});
        }
        CHECK_EQ(schemata::insert_rows(db, "nn", {"id", "v"}, rows),
                 static_cast<std::int64_t>(count));
    };
    insert(1);  // max_allowed_packet, read once and out of the way

    // What a round of the ninety-nine cost, without stmt_counts' own.
    const auto round = [&] {
        const auto a = stmt_counts(db);
        for (std::size_t count = 2; count <= 100; ++count) {
            insert(count);
        }
        const auto b = stmt_counts(db);
        return StmtCounts{b.prepares - a.prepares - 1, b.executes - a.executes - 1,
                          b.closes - a.closes - 1};
    };

    // The default: the first sixteen counts kept, two rows to seventeen, and
    // every count after sent as chunks -- of 64, 32 and 16 rows and of what
    // is left under sixteen. Of those only 64, 32 and one row are statements
    // the sixteen did not already hold, so the round prepares nineteen and
    // the rounds after none, where each of the ninety-nine was prepared and
    // closed every round before.
    db.clear_statement_cache();
    std::int64_t composed = 16;
    for (std::size_t count = 18; count <= 100; ++count) {
        composed += static_cast<std::int64_t>(
            schemata::detail::compose_bulk_statement(count, 2).size());
    }
    auto cost = round();
    CHECK_EQ(cost.prepares, std::int64_t{16 + 3});
    CHECK_EQ(cost.executes, composed);
    CHECK_EQ(cost.closes, std::int64_t{0});
    cost = round();
    CHECK_EQ(cost.prepares, std::int64_t{0});
    CHECK_EQ(cost.executes, composed);
    CHECK_EQ(cost.closes, std::int64_t{0});
    CHECK_EQ(db.cached_statements(), std::size_t{16 + 3});

    // 128: each prepared once, and nothing but Executes after.
    cache.max_partial_bulk_statements = 128;
    db.set_statement_cache(cache);
    db.clear_statement_cache();
    cost = round();
    CHECK_EQ(cost.prepares, std::int64_t{99});
    CHECK_EQ(cost.closes, std::int64_t{0});
    for (int more = 0; more < 3; ++more) {
        cost = round();
        CHECK_EQ(cost.prepares, std::int64_t{0});
        CHECK_EQ(cost.executes, std::int64_t{99});
        CHECK_EQ(cost.closes, std::int64_t{0});
    }
    CHECK_EQ(db.cached_statements(), std::size_t{99});

    // The same bound in a cache already full of 256 other statements.
    db.clear_statement_cache();
    for (int i = 0; i < 256; ++i) {
        auto stmt = db.prepare_cached(std::format("SELECT COUNT(*) FROM nn WHERE id > {}", i));
        CHECK(stmt->step());
    }
    CHECK_EQ(db.cached_statements(), std::size_t{256});
    // Not kept, the cache being full: sent as chunks, whose eighteen sizes
    // -- 64, 32, 16 and one row to fifteen -- take the places of eighteen
    // of the other statements, where each of the ninety-nine was prepared
    // and closed before.
    cost = round();
    CHECK_EQ(cost.prepares, std::int64_t{18});
    CHECK_EQ(cost.executes, composed + 1);  // seventeen rows are 16 and 1
    CHECK_EQ(cost.closes, std::int64_t{18});
    // Kept, one of the other statements closed for each -- but for the
    // seventeen counts that are a chunk size, whose statement is there.
    cost = round();
    CHECK_EQ(cost.prepares, std::int64_t{99 - 17});
    CHECK_EQ(cost.executes, std::int64_t{99});
    CHECK_EQ(cost.closes, std::int64_t{99 - 17});
    for (int more = 0; more < 2; ++more) {
        cost = round();
        CHECK_EQ(cost.prepares, std::int64_t{0});
        CHECK_EQ(cost.executes, std::int64_t{99});
        CHECK_EQ(cost.closes, std::int64_t{0});
    }
    CHECK_EQ(db.cached_statements(), std::size_t{256});
    CHECK_EQ(session_int(db, "SELECT COUNT(*) FROM nn"), next - 1);
}

/// What a session has sent, by the server's own counts: the prepared
/// statement commands and the ones that begin, end and mark a transaction.
/// The read is a Prepare and an Execute, counted in what it returns, and a
/// Close counted by the next read; `since()` takes those out.
struct WireCounts {
    std::int64_t prepares   = 0;
    std::int64_t executes   = 0;
    std::int64_t closes     = 0;
    std::int64_t begins     = 0;
    std::int64_t commits    = 0;
    std::int64_t rollbacks  = 0;
    std::int64_t savepoints = 0;
    std::int64_t releases   = 0;
    std::int64_t backs      = 0;  // ROLLBACK TO SAVEPOINT

    [[nodiscard]] WireCounts since(const WireCounts& a) const {
        return {prepares - a.prepares - 1, executes - a.executes - 1, closes - a.closes - 1,
                begins - a.begins,         commits - a.commits,       rollbacks - a.rollbacks,
                savepoints - a.savepoints, releases - a.releases,     backs - a.backs};
    }
};
inline WireCounts wire_counts(schemata::driver::Connection& db) {
    auto stmt = db.prepare(
        "SHOW SESSION STATUS WHERE Variable_name IN ('Com_stmt_prepare', 'Com_stmt_execute', "
        "'Com_stmt_close', 'Com_begin', 'Com_commit', 'Com_rollback', 'Com_savepoint', "
        "'Com_release_savepoint', 'Com_rollback_to_savepoint')");
    WireCounts out;
    while (stmt->step()) {
        const auto name  = stmt->get_string(0);
        const auto value = std::stoll(stmt->get_string(1));
        (name == "Com_stmt_prepare"        ? out.prepares
         : name == "Com_stmt_execute"      ? out.executes
         : name == "Com_stmt_close"        ? out.closes
         : name == "Com_begin"             ? out.begins
         : name == "Com_commit"            ? out.commits
         : name == "Com_rollback"          ? out.rollbacks
         : name == "Com_savepoint"         ? out.savepoints
         : name == "Com_release_savepoint" ? out.releases
                                           : out.backs) = value;
    }
    return out;
}

/// The row counts `from` to `to` once each, in an order that is the same
/// every run and is not sorted.
inline std::vector<std::size_t> shuffled_counts(std::size_t from, std::size_t to) {
    std::vector<std::size_t> out;
    for (std::size_t count = from; count <= to; ++count) {
        out.push_back(count);
    }
    std::uint64_t state = 0x9E3779B97F4A7C15ull;
    for (std::size_t i = out.size() - 1; i > 0; --i) {
        state = state * 6364136223846793005ull + 1442695040888963407ull;
        std::swap(out[i], out[static_cast<std::size_t>((state >> 33) % (i + 1))]);
    }
    return out;
}

/// SCH-0030: consecutive upserts of one shape whose row count differs every
/// call -- one row to two hundred, each count once a round, shuffled --
/// prepare nothing once the first round is over, in a cache of 256 at the
/// default bound. The first sixteen counts are kept as they are; every other
/// is sent as chunks of 128, 64, 32 and 16 rows and one of 1 to 15, which
/// are the only other statements the connection ever prepares. The same with
/// the caller's transaction around each call, where a call of several
/// statements takes a savepoint in place of a transaction of its own; and
/// for thirty to fifty rows, the range the requirement came from.
inline void a_varying_row_count_prepares_nothing_after_warm_up(std::string_view p,
                                                               std::uint16_t    port,
                                                               const ConnectFn& c) {
    using schemata::Value;
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE vr (id INT PRIMARY KEY, v INT, w INT)");
    schemata::driver::StatementCacheOptions cache;
    cache.max_statements = 256;
    db.set_statement_cache(cache);
    schemata::BulkOptions keyed;
    keyed.key_columns = {"id"};

    std::int64_t stamp = 0;
    const auto upsert = [&](std::size_t count) {
        ++stamp;
        std::vector<std::vector<Value>> rows;
        for (std::size_t i = 1; i <= count; ++i) {
            rows.push_back({Value(static_cast<std::int64_t>(i)), Value(stamp),
                            Value(static_cast<std::int64_t>(count))});
        }
        (void)schemata::upsert_rows(db, "vr", {"id", "v", "w"}, rows, keyed);
        // Every row of the call, and no other, holds what the call wrote.
        CHECK_EQ(session_int(db, std::format("SELECT COUNT(*) FROM vr WHERE v = {} AND w = {}",
                                             stamp, count)),
                 static_cast<std::int64_t>(count));
    };

    for (const bool thirties : {false, true}) {
        // Emptied, which forgets the table's keys with it: one row first, so
        // that what is read once is read before anything is counted. That
        // row count is the first of the sixteen kept.
        db.clear_statement_cache();
        upsert(1);
        const auto counts = thirties ? shuffled_counts(30, 50) : shuffled_counts(1, 200);
        CHECK(!std::is_sorted(counts.begin(), counts.end()));

        // What a round sends: one statement for each of the first sixteen
        // counts, the chunks of every other.
        std::int64_t executes = 0;
        std::int64_t several  = 0;  // calls of more than one statement
        std::vector<std::size_t> kept{1};
        std::vector<std::size_t> sizes{1};
        for (const auto count : counts) {
            const bool is_kept = std::find(kept.begin(), kept.end(), count) != kept.end();
            if (is_kept || kept.size() < 16) {
                if (!is_kept) {
                    kept.push_back(count);
                }
                executes += 1;
                sizes.push_back(count);
                continue;
            }
            const auto parts = schemata::detail::compose_bulk_statement(count, 3);
            executes += static_cast<std::int64_t>(parts.size());
            several += parts.size() > 1 ? 1 : 0;
            sizes.insert(sizes.end(), parts.begin(), parts.end());
        }
        CHECK_EQ(kept.size(), std::size_t{16});
        std::sort(sizes.begin(), sizes.end());
        sizes.erase(std::unique(sizes.begin(), sizes.end()), sizes.end());
        const auto statements = static_cast<std::int64_t>(sizes.size());
        // Sixteen kept and the chunk sizes: 128, 64, 32, 16 and 1 to 15,
        // less the ones a kept count already is.
        CHECK(statements <= 16 + 19);
        CHECK(several > 0);

        // The round that warms it up, each call in a transaction of its own
        // making where it is several statements.
        auto before = wire_counts(db);
        for (const auto count : counts) {
            upsert(count);
        }
        auto after = wire_counts(db);
        auto cost  = after.since(before);
        // session_int() in upsert(): a Prepare, an Execute and a Close a call.
        const auto calls = static_cast<std::int64_t>(counts.size());
        CHECK_EQ(cost.prepares - calls, statements - 1);  // the one row is there
        CHECK_EQ(cost.executes - calls, executes);
        CHECK_EQ(cost.closes - calls, std::int64_t{0});
        CHECK_EQ(cost.begins, several);
        CHECK_EQ(cost.commits, several);
        CHECK_EQ(cost.savepoints, std::int64_t{0});
        CHECK_EQ(db.cached_statements(), static_cast<std::size_t>(statements));

        // After it: nothing prepared, nothing closed, whatever the order.
        for (int round = 0; round < 2; ++round) {
            before = wire_counts(db);
            for (auto at = counts.rbegin(); at != counts.rend(); ++at) {
                upsert(*at);
            }
            cost = wire_counts(db).since(before);
            CHECK_EQ(cost.prepares - calls, std::int64_t{0});
            CHECK_EQ(cost.executes - calls, executes);
            CHECK_EQ(cost.closes - calls, std::int64_t{0});
            CHECK_EQ(cost.begins, several);
            CHECK_EQ(cost.commits, several);
        }

        // And inside the caller's transaction: a savepoint where the call is
        // several statements, and no transaction but the caller's.
        before = wire_counts(db);
        for (const auto count : counts) {
            db.begin();
            upsert(count);
            db.commit();
        }
        cost = wire_counts(db).since(before);
        CHECK_EQ(cost.prepares - calls, std::int64_t{0});
        CHECK_EQ(cost.executes - calls, executes);
        CHECK_EQ(cost.closes - calls, std::int64_t{0});
        CHECK_EQ(cost.begins, calls);
        CHECK_EQ(cost.commits, calls);
        CHECK_EQ(cost.savepoints, several);
        CHECK_EQ(cost.releases, several);
        CHECK_EQ(cost.backs, std::int64_t{0});
        CHECK_EQ(db.cached_statements(), static_cast<std::size_t>(statements));
    }
}

/// A caller whose row count repeats is where it was: its statement prepared
/// on its first call and kept, one Execute a call after, alone -- no
/// transaction of the call's own -- whatever else the connection sends
/// between. At the default bound, in a cache with room; and still so when
/// sixteen other counts hold the bound, having been kept before them.
inline void a_row_count_that_repeats_is_one_execute_as_before(std::string_view p,
                                                              std::uint16_t    port,
                                                              const ConnectFn& c) {
    using schemata::Value;
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE fx (id INT PRIMARY KEY, v INT)");
    schemata::driver::StatementCacheOptions cache;
    cache.max_statements = 256;
    db.set_statement_cache(cache);

    std::int64_t next = 1;
    const auto insert = [&](std::size_t count) {
        std::vector<std::vector<Value>> rows;
        for (std::size_t i = 0; i < count; ++i, ++next) {
            rows.push_back({Value(next), Value(next)});
        }
        const auto before = wire_counts(db);
        CHECK_EQ(schemata::insert_rows(db, "fx", {"id", "v"}, rows),
                 static_cast<std::int64_t>(count));
        return wire_counts(db).since(before);
    };
    (void)insert(1);  // max_allowed_packet, read once

    // A hundred rows: prepared by its own count on the first call.
    auto cost = insert(100);
    CHECK_EQ(cost.prepares, std::int64_t{1});
    CHECK_EQ(cost.executes, std::int64_t{1});
    CHECK_EQ(cost.begins, std::int64_t{0});
    for (int again = 0; again < 3; ++again) {
        cost = insert(100);
        CHECK_EQ(cost.prepares, std::int64_t{0});
        CHECK_EQ(cost.executes, std::int64_t{1});
        CHECK_EQ(cost.closes, std::int64_t{0});
        CHECK_EQ(cost.begins, std::int64_t{0});
        CHECK_EQ(cost.commits, std::int64_t{0});
    }

    // Forty other counts between, most of them past the bound and so sent
    // as chunks: the hundred rows keep their statement.
    for (std::size_t count = 101; count <= 140; ++count) {
        (void)insert(count);
        cost = insert(100);
        CHECK_EQ(cost.prepares, std::int64_t{0});
        CHECK_EQ(cost.executes, std::int64_t{1});
        CHECK_EQ(cost.closes, std::int64_t{0});
        CHECK_EQ(cost.begins, std::int64_t{0});
    }
    // One past the bound is two statements, in a transaction of the call's
    // own: 139 rows are 128 and 11.
    cost = insert(139);
    CHECK_EQ(cost.prepares, std::int64_t{0});
    CHECK_EQ(cost.executes, std::int64_t{2});
    CHECK_EQ(cost.begins, std::int64_t{1});
    CHECK_EQ(cost.commits, std::int64_t{1});
    CHECK_EQ(session_int(db, "SELECT COUNT(*) FROM fx"), next - 1);
}

/// A call sent as chunks is all or nothing, as any call of several
/// statements: a row the server refuses in the last chunk leaves none of the
/// rows of the chunks before it. With no transaction open the call's own is
/// rolled back; inside the caller's, its savepoint is, and the caller's work
/// before the call stands.
inline void a_composed_call_is_all_or_nothing(std::string_view p, std::uint16_t port,
                                              const ConnectFn& c) {
    using schemata::Value;
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE an (id INT PRIMARY KEY, v INT)");
    db.execute("INSERT INTO an VALUES (100000, 0)");
    schemata::driver::StatementCacheOptions cache;
    cache.max_statements              = 64;
    cache.max_partial_bulk_statements = 0;  // every short statement composed
    db.set_statement_cache(cache);
    // max_allowed_packet, read once and out of the counts below.
    CHECK_EQ(schemata::insert_rows(db, "an", {"id", "v"},
                                   {{Value(std::int64_t{100001}), Value(std::int64_t{0})}}),
             std::int64_t{1});

    // A hundred rows are 64, 32 and 4; the last row is the one already there.
    const auto rows_ending_in = [](std::int64_t first, std::int64_t last_id) {
        std::vector<std::vector<Value>> rows;
        for (std::int64_t i = 0; i < 99; ++i) {
            rows.push_back({Value(first + i), Value(first + i)});
        }
        rows.push_back({Value(last_id), Value(std::int64_t{1})});
        return rows;
    };
    CHECK(schemata::detail::compose_bulk_statement(100, 2) ==
          (std::vector<std::size_t>{64, 32, 4}));

    // No transaction open.
    auto before = wire_counts(db);
    CHECK_THROWS_AS(schemata::insert_rows(db, "an", {"id", "v"}, rows_ending_in(1, 100000)),
                    schemata::constraint_violation);
    auto cost = wire_counts(db).since(before);
    CHECK_EQ(cost.executes, std::int64_t{3});
    CHECK_EQ(cost.begins, std::int64_t{1});
    CHECK_EQ(cost.rollbacks, std::int64_t{1});
    CHECK_EQ(cost.commits, std::int64_t{0});
    CHECK_EQ(session_int(db, "SELECT COUNT(*) FROM an"), std::int64_t{2});
    CHECK(!db.in_transaction());

    // Inside the caller's.
    db.begin();
    db.execute("INSERT INTO an VALUES (200000, 0)");
    before = wire_counts(db);
    CHECK_THROWS_AS(schemata::insert_rows(db, "an", {"id", "v"}, rows_ending_in(1, 100000)),
                    schemata::constraint_violation);
    cost = wire_counts(db).since(before);
    CHECK_EQ(cost.executes, std::int64_t{3});
    CHECK_EQ(cost.begins, std::int64_t{0});
    CHECK_EQ(cost.savepoints, std::int64_t{1});
    CHECK_EQ(cost.backs, std::int64_t{1});
    CHECK_EQ(cost.rollbacks, std::int64_t{0});
    CHECK(db.in_transaction());
    CHECK_EQ(session_int(db, "SELECT COUNT(*) FROM an"), std::int64_t{3});
    // The transaction is still the caller's to use and to end.
    CHECK_EQ(schemata::insert_rows(db, "an", {"id", "v"}, rows_ending_in(1, 100)),
             std::int64_t{100});
    db.commit();
    CHECK_EQ(session_int(db, "SELECT COUNT(*) FROM an"), std::int64_t{103});

    // And one that succeeds with nothing open is committed: another session
    // sees it.
    CHECK_EQ(schemata::insert_rows(db, "an", {"id", "v"}, rows_ending_in(1000, 1100)),
             std::int64_t{100});
    auto other = c(scratch_options(p, port, s));
    CHECK_EQ(session_int(*other, "SELECT COUNT(*) FROM an"), std::int64_t{203});
}

/// Where a short statement is composed and where it is left as it was. At a
/// bound of zero every one is composed, a row count that repeats included,
/// and the rows a call past the cut has left over, inside the transaction
/// the call already had. One past 4,096 parameters, which was never kept,
/// is composed of parts within them. In a cache too small for the chunk
/// sizes, and with the cache off, nothing is composed: one statement,
/// prepared and closed, with no transaction of its own.
inline void a_short_statement_is_composed_only_where_it_can_be(std::string_view p,
                                                               std::uint16_t    port,
                                                               const ConnectFn& c) {
    using schemata::Value;
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE cw (id INT PRIMARY KEY, v INT)");
    schemata::driver::StatementCacheOptions cache;
    cache.max_statements              = 64;
    cache.max_partial_bulk_statements = 0;
    db.set_statement_cache(cache);

    std::int64_t next = 1;
    const auto insert = [&](std::size_t count, const schemata::BulkOptions& options = {}) {
        std::vector<std::vector<Value>> rows;
        for (std::size_t i = 0; i < count; ++i, ++next) {
            rows.push_back({Value(next), Value(next)});
        }
        const auto before = wire_counts(db);
        CHECK_EQ(schemata::insert_rows(db, "cw", {"id", "v"}, rows, options),
                 static_cast<std::int64_t>(count));
        return wire_counts(db).since(before);
    };
    (void)insert(1);  // max_allowed_packet, read once; and the one-row chunk

    // Bound zero: a hundred rows are 64, 32 and 4 every time, in a
    // transaction of the call's own.
    auto cost = insert(100);
    CHECK_EQ(cost.prepares, std::int64_t{3});
    CHECK_EQ(cost.executes, std::int64_t{3});
    CHECK_EQ(cost.begins, std::int64_t{1});
    cost = insert(100);
    CHECK_EQ(cost.prepares, std::int64_t{0});
    CHECK_EQ(cost.executes, std::int64_t{3});
    CHECK_EQ(cost.closes, std::int64_t{0});
    CHECK_EQ(cost.begins, std::int64_t{1});
    CHECK_EQ(cost.commits, std::int64_t{1});
    // A count that is one chunk is one statement, alone.
    cost = insert(32);
    CHECK_EQ(cost.prepares, std::int64_t{0});
    CHECK_EQ(cost.executes, std::int64_t{1});
    CHECK_EQ(cost.begins, std::int64_t{0});
    cost = insert(7);
    CHECK_EQ(cost.prepares, std::int64_t{1});
    CHECK_EQ(cost.executes, std::int64_t{1});
    CHECK_EQ(cost.begins, std::int64_t{0});
    // 1, 64, 32, 4 and 7 rows.
    CHECK_EQ(db.cached_statements(), std::size_t{5});

    // Past the cut: two full statements of 2,048 rows and 904 rows left
    // over, which are 512, 256, 128 and 8 -- six Executes in the one
    // transaction the call had anyway.
    cost = insert(5000);
    CHECK_EQ(cost.prepares, std::int64_t{1 + 4});
    CHECK_EQ(cost.executes, std::int64_t{2 + 4});
    CHECK_EQ(cost.begins, std::int64_t{1});
    CHECK_EQ(cost.commits, std::int64_t{1});
    cost = insert(5000);
    CHECK_EQ(cost.prepares, std::int64_t{0});
    CHECK_EQ(cost.executes, std::int64_t{2 + 4});
    CHECK_EQ(cost.closes, std::int64_t{0});

    // One statement of 2,100 rows, 4,200 parameters, by the caller's own
    // cut: never kept, at any bound. Composed of 2,048 (the full statement
    // above, as it happens), 32, 16 and 4.
    cache.max_partial_bulk_statements = 16;
    db.set_statement_cache(cache);
    schemata::BulkOptions whole;
    whole.max_rows_per_statement = 65535;
    cost = insert(2100, whole);
    CHECK_EQ(cost.prepares, std::int64_t{1});  // 16 rows
    CHECK_EQ(cost.executes, std::int64_t{4});
    CHECK_EQ(cost.begins, std::int64_t{1});
    cost = insert(2100, whole);
    CHECK_EQ(cost.prepares, std::int64_t{0});
    CHECK_EQ(cost.executes, std::int64_t{4});
    CHECK_EQ(cost.closes, std::int64_t{0});

    // A cache with no room for the chunk sizes: as it was. Half of it bounds
    // the counts kept, and past that each new one takes the place of the
    // least recently sent -- a Prepare and a Close a call, one statement,
    // alone.
    CHECK_EQ(schemata::detail::bulk_composed_shapes(24, 12), std::size_t{0});
    cache.max_statements = 24;
    db.set_statement_cache(cache);
    db.clear_statement_cache();
    for (std::size_t count = 101; count <= 112; ++count) {
        cost = insert(count);
        CHECK_EQ(cost.prepares, std::int64_t{1});
        CHECK_EQ(cost.executes, std::int64_t{1});
        CHECK_EQ(cost.begins, std::int64_t{0});
    }
    CHECK_EQ(db.cached_statements(), std::size_t{12});
    for (std::size_t count = 113; count <= 130; ++count) {
        cost = insert(count);
        CHECK_EQ(cost.prepares, std::int64_t{1});
        CHECK_EQ(cost.executes, std::int64_t{1});
        CHECK_EQ(cost.closes, std::int64_t{1});
        CHECK_EQ(cost.begins, std::int64_t{0});
        CHECK_EQ(db.cached_statements(), std::size_t{12});
    }
    // At a bound of zero, in a cache with fewer than the 24 places a shape's
    // chunks may take, none is kept and none composed.
    CHECK_EQ(schemata::detail::bulk_composed_shapes(20, 0), std::size_t{0});
    cache.max_statements              = 20;
    cache.max_partial_bulk_statements = 0;
    db.set_statement_cache(cache);
    db.clear_statement_cache();
    for (int again = 0; again < 2; ++again) {
        cost = insert(100);
        CHECK_EQ(cost.prepares, std::int64_t{1});
        CHECK_EQ(cost.executes, std::int64_t{1});
        CHECK_EQ(cost.closes, std::int64_t{1});
        CHECK_EQ(cost.begins, std::int64_t{0});
    }
    CHECK_EQ(db.cached_statements(), std::size_t{0});

    // The cache off: a Prepare, an Execute and a Close a call, one
    // statement whatever its size.
    cache.max_statements = 0;
    db.set_statement_cache(cache);
    for (const std::size_t count : {100u, 139u, 100u, 5000u}) {
        cost = insert(count);
        CHECK_EQ(cost.prepares, std::int64_t{1});
        CHECK_EQ(cost.executes, std::int64_t{1});
        CHECK_EQ(cost.closes, std::int64_t{1});
        CHECK_EQ(cost.begins, std::int64_t{0});
    }
    CHECK_EQ(session_int(db, "SELECT COUNT(*) FROM cw"), next - 1);
}

/// S30-1: a row count that arrives after the bound is full, and then keeps
/// coming, is not sent as chunks for ever. Sent sixteen times among the
/// connection's last sixty-four statements cut short, and twice what the
/// least sent of the kept ones was besides, it takes that one's place: here
/// on its eighteenth call, the sixteen kept having been sent once each, and
/// it is one Execute a call from then on. A second one does the same; and
/// one that was kept that way and then stopped coming gives its place to
/// the next, where no kept one is idler.
inline void a_row_count_sent_often_earns_a_kept_place(std::string_view p, std::uint16_t port,
                                                      const ConnectFn& c) {
    using schemata::Value;
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE ep (id INT PRIMARY KEY, v INT)");
    schemata::driver::StatementCacheOptions cache;
    cache.max_statements = 256;
    db.set_statement_cache(cache);
    schemata::BulkOptions keyed;
    keyed.key_columns = {"id"};

    std::int64_t stamp = 0;
    const auto upsert = [&](std::size_t count) {
        ++stamp;
        std::vector<std::vector<Value>> rows;
        for (std::size_t i = 1; i <= count; ++i) {
            rows.push_back({Value(static_cast<std::int64_t>(i)), Value(stamp)});
        }
        const auto before = wire_counts(db);
        (void)schemata::upsert_rows(db, "ep", {"id", "v"}, rows, keyed);
        return wire_counts(db).since(before);
    };
    // How many calls of `count` rows until one is a single Execute, and that
    // every call after is; the calls before it are chunks.
    const auto calls_until_kept = [&](std::size_t count, int calls) {
        const auto parts = static_cast<std::int64_t>(
            schemata::detail::compose_bulk_statement(count, 2).size());
        int kept_at = 0;
        for (int call = 1; call <= calls; ++call) {
            const auto cost = upsert(count);
            if (kept_at == 0 && cost.executes == 1) {
                kept_at = call;
                CHECK_EQ(cost.prepares, std::int64_t{1});  // its own statement
                CHECK_EQ(cost.closes, std::int64_t{1});    // and the one it took the place of
                CHECK_EQ(cost.begins, std::int64_t{0});
            } else if (kept_at == 0) {
                CHECK_EQ(cost.executes, parts);
                CHECK_EQ(cost.begins, std::int64_t{1});
                CHECK_EQ(cost.closes, std::int64_t{0});
            } else {
                CHECK_EQ(cost.prepares, std::int64_t{0});
                CHECK_EQ(cost.executes, std::int64_t{1});
                CHECK_EQ(cost.closes, std::int64_t{0});
                CHECK_EQ(cost.begins, std::int64_t{0});
            }
        }
        return kept_at;
    };

    // The reviewer's scenario: sixteen row counts sent once each fill the
    // bound -- one row, which also reads what is read once, and fifteen
    // more -- and then a hundred rows, over and over.
    (void)upsert(1);
    for (std::size_t count = 40; count < 55; ++count) {
        const auto cost = upsert(count);
        CHECK_EQ(cost.executes, std::int64_t{1});
    }
    CHECK_EQ(db.cached_statements(), std::size_t{16});
    CHECK_EQ(calls_until_kept(100, 60), 18);

    // The next one meets fifteen kept that the last sixty-four sendings do
    // not hold at all, so sixteen sendings are enough.
    CHECK_EQ(calls_until_kept(90, 60), 16);
    // Both keep their places while each is sent.
    for (int turn = 0; turn < 10; ++turn) {
        CHECK_EQ(upsert(100).executes, std::int64_t{1});
        CHECK_EQ(upsert(90).executes, std::int64_t{1});
    }

    // A bound of two, held by the two that earned it: a hundred rows stop
    // coming, ninety go on, and eighty rows then take the place of the
    // hundred, which are chunks again; the ninety keep theirs.
    cache.max_partial_bulk_statements = 2;
    db.set_statement_cache(cache);
    for (int more = 0; more < 70; ++more) {
        CHECK_EQ(upsert(90).executes, std::int64_t{1});
    }
    CHECK_EQ(calls_until_kept(80, 30), 16);
    auto cost = upsert(100);
    CHECK_EQ(cost.executes, std::int64_t{3});  // 64, 32 and 4
    CHECK_EQ(cost.prepares, std::int64_t{0});
    CHECK_EQ(upsert(90).executes, std::int64_t{1});
    CHECK_EQ(upsert(80).executes, std::int64_t{1});
}

/// S30-1, the other side: row counts that take turns never meet the margin,
/// so nothing kept is displaced and nothing is prepared after the warm-up.
/// Twenty-one row counts drawn at random -- not in rounds, where each would
/// come exactly as often as the next -- at the default bound of sixteen, and
/// two hundred of them, a thousand calls each.
inline void row_counts_that_take_turns_displace_nothing(std::string_view p, std::uint16_t port,
                                                        const ConnectFn& c) {
    using schemata::Value;
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE tt (id INT PRIMARY KEY, v INT)");
    schemata::driver::StatementCacheOptions cache;
    cache.max_statements = 256;
    db.set_statement_cache(cache);
    schemata::BulkOptions keyed;
    keyed.key_columns = {"id"};

    std::int64_t stamp = 0;
    const auto upsert = [&](std::size_t count) {
        ++stamp;
        std::vector<std::vector<Value>> rows;
        for (std::size_t i = 1; i <= count; ++i) {
            rows.push_back({Value(static_cast<std::int64_t>(i)), Value(stamp)});
        }
        (void)schemata::upsert_rows(db, "tt", {"id", "v"}, rows, keyed);
    };

    std::uint64_t state = 0x9E3779B97F4A7C15ull;
    for (const bool thirties : {true, false}) {
        db.clear_statement_cache();
        const std::size_t from = thirties ? 30 : 1;
        const std::size_t span = thirties ? 21 : 200;
        upsert(1);
        // Every row count once, which prepares what there is to prepare.
        for (const auto count : shuffled_counts(from, from + span - 1)) {
            upsert(count);
        }
        const auto kept   = db.cached_statements();
        const auto before = wire_counts(db);
        for (int call = 0; call < 1000; ++call) {
            state = state * 6364136223846793005ull + 1442695040888963407ull;
            upsert(from + static_cast<std::size_t>((state >> 33) % span));
        }
        const auto cost = wire_counts(db).since(before);
        CHECK_EQ(cost.prepares, std::int64_t{0});
        CHECK_EQ(cost.closes, std::int64_t{0});
        CHECK(cost.executes >= 1000);
        CHECK_EQ(db.cached_statements(), kept);
    }
}

/// S30-2: the shapes composed are as many as the cache has room for the
/// chunk statements of beside the row counts it may keep -- none in a cache
/// under 40 at the default bound, one in a cache of 40, two in one of 64 --
/// and a shape past those is left the rule of a cache that composes
/// nothing. Four tables written at every row count from one row to two
/// hundred, in turn: the shapes composed prepare nothing once warm, and the
/// four together prepare no more than they do in a cache of 39, where
/// nothing is composed. A shape that stops being composed gives its place
/// up after 256 statements cut short, to one that asks. And under the
/// floor nothing is changed: as many row counts kept as before, one Execute
/// a call each, and one past them prepared for the call.
inline void the_shapes_composed_are_bounded_by_the_cache(std::string_view p,
                                                         std::uint16_t    port,
                                                         const ConnectFn& c) {
    using schemata::Value;
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    const std::vector<std::string> tables{"sa", "sb", "sc", "sd"};
    for (const auto& table : tables) {
        db.execute(std::format("CREATE TABLE {} (id INT PRIMARY KEY, v INT)", table));
    }
    schemata::BulkOptions keyed;
    keyed.key_columns = {"id"};

    std::int64_t stamp = 0;
    const auto upsert = [&](const std::string& table, std::size_t count) {
        ++stamp;
        std::vector<std::vector<Value>> rows;
        for (std::size_t i = 1; i <= count; ++i) {
            rows.push_back({Value(static_cast<std::int64_t>(i)), Value(stamp)});
        }
        (void)schemata::upsert_rows(db, table, {"id", "v"}, rows, keyed);
    };
    const auto counts = shuffled_counts(1, 200);

    // One round of every count for every table, the tables in turn; and the
    // Prepares of a round, by table.
    const auto round = [&] {
        std::vector<std::int64_t> prepares(tables.size(), 0);
        for (const auto count : counts) {
            for (std::size_t t = 0; t < tables.size(); ++t) {
                const auto before = wire_counts(db);
                upsert(tables[t], count);
                prepares[t] += wire_counts(db).since(before).prepares;
            }
        }
        return prepares;
    };
    const auto steady = [&](std::size_t statements) {
        schemata::driver::StatementCacheOptions cache;
        cache.max_statements = statements;
        db.set_statement_cache(cache);
        db.clear_statement_cache();
        for (const auto& table : tables) {
            upsert(table, 1);  // what is read once
        }
        (void)round();
        return round();
    };
    const auto sum = [](const std::vector<std::int64_t>& v) {
        return std::accumulate(v.begin(), v.end(), std::int64_t{0});
    };

    // Nothing composed, in a cache with no room for a shape's chunks beside
    // the sixteen row counts: nearly every call prepares, at 39 as at 32.
    CHECK(sum(steady(32)) > 700);
    const auto old_rule = steady(39);
    CHECK(sum(old_rule) > 700);

    // A cache of 40: the first table to need it is composed, and prepares
    // nothing; the others are as they were.
    const auto one = steady(40);
    CHECK_EQ(one[0], std::int64_t{0});
    CHECK(sum(one) <= sum(old_rule));
    for (std::size_t t = 1; t < tables.size(); ++t) {
        CHECK(one[t] <= old_rule[t]);
        CHECK(one[t] > 100);
    }

    // A cache of 64: two.
    const auto two = steady(64);
    CHECK_EQ(two[0], std::int64_t{0});
    CHECK_EQ(two[1], std::int64_t{0});
    CHECK(sum(two) <= sum(old_rule));
    CHECK(two[2] <= old_rule[2]);
    CHECK(two[3] <= old_rule[3]);

    // A cache of 128: all four.
    const auto four = steady(128);
    CHECK_EQ(sum(four), std::int64_t{0});

    // Back in a cache of 40, the first table has the place. The last asks
    // alone: it prepares on every call while the first's place stands, 256
    // statements cut short, and is composed after.
    (void)steady(40);
    auto before = wire_counts(db);
    for (int call = 0; call < 256; ++call) {
        upsert(tables[3], counts[static_cast<std::size_t>(call) % counts.size()]);
    }
    auto cost = wire_counts(db).since(before);
    CHECK(cost.prepares > 200);
    for (const auto count : counts) {
        upsert(tables[3], count);
    }
    before = wire_counts(db);
    for (const auto count : counts) {
        upsert(tables[3], count);
    }
    cost = wire_counts(db).since(before);
    CHECK_EQ(cost.prepares, std::int64_t{0});
    // And the first, asking again, finds its place gone.
    before = wire_counts(db);
    for (std::size_t i = 0; i < 40; ++i) {
        upsert(tables[0], counts[i]);
    }
    cost = wire_counts(db).since(before);
    CHECK(cost.prepares > 20);

    // Under the floor the row counts kept are what they were -- half the
    // cache, sixteen at the most -- and none is given up for chunks: twelve
    // row counts taking turns, and sixteen, are one Execute a call in caches
    // of 32 and 36 as in one of 31.
    schemata::driver::StatementCacheOptions cache;
    for (const std::size_t statements : {31u, 32u, 36u}) {
        for (const std::size_t distinct : {12u, 16u}) {
            if (distinct > statements / 2) {
                continue;  // fifteen kept in a cache of 31
            }
            cache.max_statements = statements;
            db.set_statement_cache(cache);
            db.clear_statement_cache();
            for (std::size_t i = 0; i < distinct; ++i) {
                upsert(tables[0], 101 + i);
            }
            before = wire_counts(db);
            for (int turn = 0; turn < 3; ++turn) {
                for (std::size_t i = 0; i < distinct; ++i) {
                    upsert(tables[0], 101 + i);
                }
            }
            cost = wire_counts(db).since(before);
            CHECK_EQ(cost.prepares, std::int64_t{0});
            CHECK_EQ(cost.executes, static_cast<std::int64_t>(3 * distinct));
            CHECK_EQ(cost.closes, std::int64_t{0});
            CHECK_EQ(cost.begins, std::int64_t{0});
        }
    }
    // And a seventeenth row count there is rc.15's: one statement, prepared
    // for the call, the least recently sent of the sixteen closed for it.
    // Composed, 150 rows would be 128, 16 and 6.
    before = wire_counts(db);
    upsert(tables[0], 150);
    cost = wire_counts(db).since(before);
    CHECK_EQ(cost.prepares, std::int64_t{1});
    CHECK_EQ(cost.executes, std::int64_t{1});
    CHECK_EQ(cost.closes, std::int64_t{1});
    CHECK_EQ(cost.begins, std::int64_t{0});
}

/// A call of several statements made while the server has a transaction open
/// that the connection's count does not know joins it under a savepoint,
/// where it used to send START TRANSACTION and commit the caller's pending
/// work and its own rows with it. Pinned here: a session at autocommit = 0
/// with work pending; one with nothing pending, which the server does not
/// report as a transaction, so the call runs in one of its own and is
/// committed; and LOCK TABLES, which no status flag shows, and whose locks
/// the call's START TRANSACTION releases -- unless autocommit = 0 was set
/// before they were taken, which keeps them.
inline void a_bulk_write_joins_a_transaction_only_the_server_knows(std::string_view p,
                                                                   std::uint16_t    port,
                                                                   const ConnectFn& c) {
    using schemata::Value;
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE jt (id INT PRIMARY KEY, v INT)");
    auto elsewhere = c(scratch_options(p, port, s));
    // What is committed: another session sees nothing else.
    const auto committed = [&] { return session_int(*elsewhere, "SELECT COUNT(*) FROM jt"); };

    std::int64_t next = 1;
    const auto rows_of = [&](std::size_t count) {
        std::vector<std::vector<Value>> rows;
        for (std::size_t i = 0; i < count; ++i, ++next) {
            rows.push_back({Value(next), Value(next)});
        }
        return rows;
    };
    schemata::BulkOptions twos;
    twos.max_rows_per_statement = 2;

    // autocommit = 0, a row pending: joined, and the ROLLBACK takes it all.
    db.execute("SET autocommit = 0");
    db.execute("INSERT INTO jt VALUES (1000, 0)");
    CHECK(!db.in_transaction());
    CHECK_EQ(schemata::insert_rows(db, "jt", {"id", "v"}, rows_of(5), twos), std::int64_t{5});
    CHECK_EQ(committed(), std::int64_t{0});
    db.execute("ROLLBACK");
    CHECK_EQ(committed(), std::int64_t{0});

    // The same, with a call that fails in its last statement: the pending row
    // is still the caller's to commit, and nothing of the call is.
    db.execute("INSERT INTO jt VALUES (1000, 0)");
    auto bad = rows_of(5);
    bad[4]   = {Value(std::int64_t{1000}), Value(std::int64_t{1})};
    CHECK_THROWS_AS(schemata::insert_rows(db, "jt", {"id", "v"}, bad, twos),
                    schemata::constraint_violation);
    db.execute("COMMIT");
    CHECK_EQ(committed(), std::int64_t{1});

    // autocommit = 0 and nothing pending: the server reports no transaction
    // until a statement opens one, so the call begins and commits its own.
    // Its rows are committed, and a ROLLBACK after it undoes nothing.
    CHECK_EQ(schemata::insert_rows(db, "jt", {"id", "v"}, rows_of(5), twos), std::int64_t{5});
    db.execute("ROLLBACK");
    CHECK_EQ(committed(), std::int64_t{1 + 5});
    db.execute("SET autocommit = 1");

    // LOCK TABLES: the lock holds another session out until the call's START
    // TRANSACTION releases it, as the server does for any.
    elsewhere->execute("SET SESSION lock_wait_timeout = 1");
    db.execute("LOCK TABLES jt WRITE");
    CHECK_THROWS_AS(elsewhere->execute("INSERT INTO jt VALUES (2000, 0)"),
                    schemata::database_error);
    CHECK_EQ(schemata::insert_rows(db, "jt", {"id", "v"}, rows_of(5), twos), std::int64_t{5});
    elsewhere->execute("INSERT INTO jt VALUES (2000, 0)");
    db.execute("UNLOCK TABLES");
    CHECK_EQ(committed(), std::int64_t{1 + 5 + 5 + 1});

    // What keeps the locks: autocommit = 0 set before they are taken. The
    // call then sends no START TRANSACTION, with a row pending or with none,
    // and the other session is still held out after it.
    const auto held_out = [&] {
        CHECK_THROWS_AS(elsewhere->execute("INSERT INTO jt VALUES (3000, 0)"),
                        schemata::database_error);
    };
    for (const bool pending : {false, true}) {
        db.execute("SET autocommit = 0");
        db.execute("LOCK TABLES jt WRITE");
        if (pending) {
            db.execute("INSERT INTO jt VALUES (4000, 0)");
        }
        CHECK_EQ(schemata::insert_rows(db, "jt", {"id", "v"}, rows_of(5), twos),
                 std::int64_t{5});
        held_out();
        db.execute("COMMIT");
        held_out();
        db.execute("UNLOCK TABLES");
        db.execute("SET autocommit = 1");
    }
    CHECK_EQ(committed(), std::int64_t{1 + 5 + 5 + 1 + 5 + 1 + 5});
}

/// A write larger than the server's max_allowed_packet is cut to fit it, and
/// a row that fits in no statement is refused, named, with nothing sent.
///
/// The packet cannot be lowered for one session -- its session value is read
/// only -- so this writes a quarter more than the server's own; the cut
/// itself is pinned against small budgets in test_bulk.cpp.
inline void a_bulk_write_is_cut_to_the_packet(std::string_view p, std::uint16_t port,
                                              const ConnectFn& c) {
    auto       s      = scratch(p, port, c);
    auto&      db     = s.db();
    const auto packet = session_int(db, "SELECT @@max_allowed_packet");
    if (packet > std::int64_t{64} * 1024 * 1024) {
        SKIP(std::format("max_allowed_packet is {}; this writes a quarter more than it",
                         packet));
    }
    db.execute("CREATE TABLE big (id INT PRIMARY KEY, b LONGBLOB)");

    constexpr std::size_t row_bytes = 256 * 1024;
    const auto            count     = static_cast<std::size_t>(packet) / row_bytes * 5 / 4 + 1;
    const schemata::Blob  payload(row_bytes, std::byte{0x5A});

    std::vector<std::vector<schemata::Value>> rows;
    for (std::size_t i = 0; i < count; ++i) {
        rows.push_back(
            {schemata::Value(static_cast<std::int64_t>(i)), schemata::Value(payload)});
    }

    const auto a = stmt_counts(db);
    CHECK_EQ(schemata::insert_rows(db, "big", {"id", "b"}, rows),
             static_cast<std::int64_t>(count));
    const auto b = stmt_counts(db);
    // max_allowed_packet, at least two statements, and stmt_counts itself.
    CHECK(b.executes - a.executes >= std::int64_t{1 + 2 + 1});
    CHECK_EQ(session_int(db, "SELECT COUNT(*) FROM big"), static_cast<std::int64_t>(count));
    CHECK_EQ(session_int(db, "SELECT SUM(LENGTH(b)) FROM big"),
             static_cast<std::int64_t>(count * row_bytes));

    // A row the packet cannot carry at all.
    std::vector<std::vector<schemata::Value>> oversized{
        {schemata::Value(std::int64_t{-1}), schemata::Value(payload)},
        {schemata::Value(std::int64_t{-2}),
         schemata::Value(schemata::Blob(static_cast<std::size_t>(packet), std::byte{0x5A}))}};
    const auto refused = sch_test::bulk_roundtrip::message_of<schemata::query_build_error>(
        [&] { (void)schemata::insert_rows(db, "big", {"id", "b"}, oversized); });
    CHECK(refused.find("row 1 ") != std::string::npos);
    CHECK(refused.find("max_allowed_packet") != std::string::npos);
    CHECK_EQ(session_int(db, "SELECT COUNT(*) FROM big"), static_cast<std::int64_t>(count));
}

/// For a table the model does not hold, the unique keys are the ones of the
/// table a statement would write: a TEMPORARY table's, which
/// information_schema does not list. A table that is not there is said to be
/// missing, not to have no unique key.
inline void a_bulk_upsert_finds_the_table_a_statement_would(std::string_view p,
                                                            std::uint16_t    port,
                                                            const ConnectFn& c) {
    using schemata::Value;
    auto  s  = scratch(p, port, c);
    auto& db = s.db();

    db.execute("CREATE TEMPORARY TABLE tmp_codes (id INT PRIMARY KEY, code VARCHAR(16), "
               "v INT, UNIQUE KEY u_code (code))");
    db.execute("INSERT INTO tmp_codes VALUES (1, 'a', 1), (2, 'b', 2)");

    schemata::BulkOptions by_code;
    by_code.key_columns    = {"code"};
    by_code.update_columns = std::vector<std::string>{"v"};
    (void)schemata::upsert_rows(db, "tmp_codes", {"id", "code", "v"},
                                {{Value(std::int64_t{9}), Value("b"), Value(std::int64_t{20})},
                                 {Value(std::int64_t{3}), Value("c"), Value(std::int64_t{3})}},
                                by_code);
    CHECK_EQ(session_int(db, "SELECT COUNT(*) FROM tmp_codes"), std::int64_t{3});
    CHECK_EQ(session_int(db, "SELECT v FROM tmp_codes WHERE id = 2"), std::int64_t{20});

    // Still keyed only on a unique key of it.
    schemata::BulkOptions by_v;
    by_v.key_columns = {"v"};
    CHECK_THROWS_AS(schemata::upsert_rows(db, "tmp_codes", {"id", "code", "v"},
                                          {{Value(std::int64_t{4}), Value("d"),
                                            Value(std::int64_t{4})}},
                                          by_v),
                    schemata::query_build_error);

    schemata::BulkOptions by_id;
    by_id.key_columns = {"id"};
    const std::vector<std::vector<Value>> row{{Value(std::int64_t{1})}};
    const auto missing = sch_test::bulk_roundtrip::message_of<schemata::query_build_error>(
        [&] { (void)schemata::upsert_rows(db, "no_such_table", {"id"}, row, by_id); });
    CHECK(missing.find("found no table of that name in the connection's default schema") !=
          std::string::npos);
    CHECK(missing.find("schema-qualified") == std::string::npos);

    // A schema-qualified name is one name, and the message says so.
    const auto qualified = sch_test::bulk_roundtrip::message_of<schemata::query_build_error>(
        [&] { (void)schemata::upsert_rows(db, "mysql.user", {"id"}, row, by_id); });
    CHECK(qualified.find("found no table of that name") != std::string::npos);
    CHECK(qualified.find("schema-qualified name is not supported") != std::string::npos);
}

/// A call inside the caller's transaction runs under a savepoint of its own
/// name, so the caller's savepoints -- one named as a call's once was
/// included -- are there after it, to roll back to.
inline void a_bulk_write_leaves_the_callers_savepoints_alone(std::string_view p,
                                                             std::uint16_t    port,
                                                             const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE sp (id INT PRIMARY KEY, v INT)");

    std::vector<std::vector<schemata::Value>> rows;
    for (std::int64_t id = 1; id <= 10; ++id) {
        rows.push_back({schemata::Value(id), schemata::Value(id)});
    }
    schemata::BulkOptions options;
    options.max_rows_per_statement = 3;  // several statements, so the savepoint

    db.begin();
    db.execute("INSERT INTO sp VALUES (100, 100)");
    db.savepoint("schemata_bulk");
    db.savepoint("mine");
    CHECK_EQ(schemata::insert_rows(db, "sp", {"id", "v"}, rows, options), std::int64_t{10});
    CHECK_EQ(session_int(db, "SELECT COUNT(*) FROM sp"), std::int64_t{11});

    db.rollback_to("mine");
    CHECK_EQ(session_int(db, "SELECT COUNT(*) FROM sp"), std::int64_t{1});
    CHECK_EQ(schemata::insert_rows(db, "sp", {"id", "v"}, rows, options), std::int64_t{10});
    db.rollback_to("schemata_bulk");
    CHECK_EQ(session_int(db, "SELECT COUNT(*) FROM sp"), std::int64_t{1});
    db.commit();
    CHECK_EQ(session_int(db, "SELECT COUNT(*) FROM sp"), std::int64_t{1});
}

// ---------------------------------------------------------------------------
// A statement refused a privilege

/// A statement the server refuses a privilege for, or that names a database
/// that is not there, fails as a statement (the pilot's R31): a query_error
/// carrying the server's code, never a connection_error, and the connection
/// runs the next statement. Named in the options, a database that is not
/// there still fails the connection.
inline void a_statement_refused_a_privilege_is_not_a_connection_error(std::string_view p,
                                                                     std::uint16_t    port,
                                                                     const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();

    std::string state;
    const auto  refused = [&](const auto& body) {
        try {
            body();
        } catch (const schemata::connection_error&) {
            return -1;
        } catch (const schemata::query_error& e) {
            state = e.sqlstate();
            return e.native_code();
        }
        return 0;
    };

    // Nobody writes into information_schema, root included: 1044, through
    // execute() and through a prepared statement alike.
    const std::string create = "CREATE TABLE information_schema.schemata_nope (a INT)";
    CHECK_EQ(refused([&] { db.execute(create); }), 1044);
    CHECK_EQ(state, std::string("42000"));
    CHECK_EQ(session_int(db, "SELECT 1"), std::int64_t{1});
    CHECK_EQ(refused([&] {
                 auto stmt = db.prepare(create);
                 (void)stmt->step();
             }),
             1044);
    CHECK_EQ(session_int(db, "SELECT 1"), std::int64_t{1});

    // A database a statement names that is not there: 1049.
    CHECK_EQ(refused([&] { db.execute("USE schemata_test_no_such_schema"); }), 1049);
    CHECK_EQ(session_int(db, "SELECT 1"), std::int64_t{1});
    CHECK_EQ(current_schema(db), s.name());

    auto options     = scratch_options(p, port, s);
    options.database = "schemata_test_no_such_schema";
    CHECK_THROWS_AS((void)c(options), schemata::connection_error);
}

// ---------------------------------------------------------------------------
// Bulk writes into a named schema, and the key check kept per connection

/// A multi-row write names its table's schema rather than switching to it (the
/// pilot's R29). From a session defaulted to information_schema, where nothing
/// can be written, every form writes into the schema named; the session's
/// default is the same afterwards, and the statement cache keeps what it held.
inline void a_bulk_write_reaches_a_named_schema_without_moving_the_session(
    std::string_view p, std::uint16_t port, const ConnectFn& c) {
    using schemata::Value;
    namespace bulk = sch_test::bulk_roundtrip;
    auto s = scratch(p, port, c);
    (void)schemata::ensure_schema(s.db(), bulk::model());
    s.db().execute("CREATE TABLE plain (id INT PRIMARY KEY, v INT)");

    auto options     = scratch_options(p, port, s);
    options.database = "information_schema";
    auto db          = c(options);
    schemata::driver::StatementCacheOptions cache;
    cache.max_statements = 16;
    db->set_statement_cache(cache);
    {
        // Kept, as a USE would not have left it.
        auto stmt = db->prepare_cached("SELECT 1");
        CHECK(stmt->step());
    }
    CHECK_EQ(db->cached_statements(), std::size_t{1});

    schemata::BulkOptions into;
    into.schema = s.name();
    schemata::BulkOptions keyed = into;
    keyed.key_columns           = {"id"};

    // Every form, each leaving the session and the cache as they were.
    std::size_t kept = db->cached_statements();
    const auto  held = [&] {
        const bool same = db->cached_statements() >= kept &&
                         current_schema(*db) == "information_schema";
        kept = db->cached_statements();
        return same;
    };
    CHECK_EQ(schemata::insert_rows(*db, "plain", {"id", "v"},
                                   {{Value(std::int64_t{1}), Value(std::int64_t{1})},
                                    {Value(std::int64_t{2}), Value(std::int64_t{2})}},
                                   into),
             std::int64_t{2});
    CHECK(held());
    (void)schemata::upsert_rows(*db, "plain", {"id", "v"},
                                {{Value(std::int64_t{2}), Value(std::int64_t{20})},
                                 {Value(std::int64_t{3}), Value(std::int64_t{3})}},
                                keyed);
    CHECK(held());
    CHECK_EQ(session_int(s.db(), "SELECT COUNT(*) FROM plain"), std::int64_t{3});
    CHECK_EQ(session_int(s.db(), "SELECT v FROM plain WHERE id = 2"), std::int64_t{20});

    CHECK_EQ(schemata::insert_many(*db, bulk::model(), bulk::items(1, 3), into),
             std::int64_t{3});
    CHECK(held());
    (void)schemata::upsert_many(*db, bulk::model(), bulk::items(3, 5), into);
    CHECK(held());
    CHECK_EQ(bulk::count(s.db(), "bulk_items"), std::int64_t{5});

    // The SELECT 1 from before is still there to be lent.
    {
        const auto before = db->cached_statements();
        auto       stmt   = db->prepare_cached("SELECT 1");
        CHECK_EQ(db->cached_statements(), before - 1);
    }

    // By alias, resolved as ensure_schema() resolves one.
    schemata::BulkOptions by_alias;
    by_alias.schema          = "world";
    by_alias.schema_bindings = {{"world", s.name()}};
    CHECK_EQ(schemata::insert_rows(*db, "plain", {"id", "v"},
                                   {{Value(std::int64_t{10}), Value(std::int64_t{10})}},
                                   by_alias),
             std::int64_t{1});
    CHECK(held());

    // A schema the server does not have is refused by name, nothing written.
    schemata::BulkOptions missing;
    missing.schema = "schemata_test_no_such_schema";
    const auto unknown = bulk::message_of<schemata::schema_error>([&] {
        (void)schemata::insert_rows(*db, "plain", {"id"}, {{Value(std::int64_t{99})}},
                                    missing);
    });
    CHECK(unknown.find("no schema 'schemata_test_no_such_schema'") != std::string::npos);
    schemata::BulkOptions missing_alias;
    missing_alias.schema          = "world";
    missing_alias.schema_bindings = {{"world", "schemata_test_no_such_schema"}};
    const auto unbound = bulk::message_of<schemata::schema_error>([&] {
        (void)schemata::insert_rows(*db, "plain", {"id"}, {{Value(std::int64_t{99})}},
                                    missing_alias);
    });
    CHECK(unbound.find("the alias 'world'") != std::string::npos);
    CHECK(held());

    // A table the schema does not have, found by the key check, is refused as
    // the caller's mistake (the pilot's K1), naming schema and table.
    const std::vector<std::vector<Value>> row{{Value(std::int64_t{1})}};
    const auto no_table = bulk::message_of<schemata::query_build_error>(
        [&] { (void)schemata::upsert_rows(*db, "no_such_table", {"id"}, row, keyed); });
    CHECK(no_table.find(s.name() + ".no_such_table") != std::string::npos);
    CHECK(no_table.find("found no table of that name in schema") != std::string::npos);

    // information_schema's own 1109, and a session with no default schema at
    // all (1046), are refused the same way.
    schemata::BulkOptions by_id;
    by_id.key_columns = {"id"};
    CHECK_THROWS_AS(schemata::upsert_rows(*db, "no_such_table", {"id"}, row, by_id),
                    schemata::query_build_error);
    options.database.clear();
    auto none           = c(options);
    const auto unnamed  = bulk::message_of<schemata::query_build_error>(
        [&] { (void)schemata::upsert_rows(*none, "plain", {"id"}, row, by_id); });
    CHECK(unnamed.find("BulkOptions::schema") != std::string::npos);
    // Named, it needs none: nothing is switched, so nothing is switched back.
    (void)schemata::upsert_rows(*none, "plain", {"id"}, {{Value(std::int64_t{11})}}, keyed);
    CHECK(current_schema(*none).empty());
    CHECK(held());

    // The pilot's own case: 4,700 rows upserted into another schema from a
    // session defaulted elsewhere, as one statement and cut to a thousand a
    // statement, the full ones through the cache.
    s.db().execute("CREATE TABLE big (id INT PRIMARY KEY, name VARCHAR(32), v INT)");
    std::vector<std::vector<Value>> rows;
    for (std::int64_t id = 1; id <= 4700; ++id) {
        rows.push_back({Value(id), Value(std::format("n{}", id)), Value(id)});
    }
    CHECK_EQ(schemata::upsert_rows(*db, "big", {"id", "name", "v"}, rows, keyed),
             std::int64_t{4700});
    CHECK(held());
    for (auto& r : rows) {
        r[2] = Value(r[0].as_int64() * 2);
    }
    schemata::BulkOptions cut = keyed;
    cut.max_rows_per_statement = 1000;
    CHECK_EQ(schemata::upsert_rows(*db, "big", {"id", "name", "v"}, rows, cut),
             std::int64_t{2 * 4700});
    CHECK(held());
    CHECK_EQ(session_int(s.db(), "SELECT COUNT(*) FROM big"), std::int64_t{4700});
    CHECK_EQ(session_int(s.db(), "SELECT SUM(v) FROM big"), std::int64_t{4700 * 4701});
    CHECK_EQ(current_schema(*db), std::string("information_schema"));
}

/// An upsert into a table the model does not hold reads its unique keys once
/// per connection (the pilot's K4), with the statement cache off: the second
/// call sends no SHOW INDEX, DDL through the connection has the next call
/// read them again, once, and so does `clear_statement_cache()`.
inline void a_bulk_upsert_reads_a_tables_keys_once_per_connection(std::string_view p,
                                                                  std::uint16_t    port,
                                                                  const ConnectFn& c) {
    using schemata::Value;
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE k (id INT PRIMARY KEY, code VARCHAR(8), v INT)");
    CHECK_EQ(db.cached_statements(), std::size_t{0});

    const auto probes = [&] { return std::stoll(session_status(db, "Com_show_keys")); };
    schemata::BulkOptions by_id;
    by_id.key_columns = {"id"};
    const auto upsert = [&](std::int64_t id, const schemata::BulkOptions& options) {
        (void)schemata::upsert_rows(db, "k", {"id", "code", "v"},
                                    {{Value(id), Value(std::format("c{}", id)), Value(id)}},
                                    options);
    };

    const auto a = probes();
    upsert(1, by_id);
    const auto b = probes();
    upsert(1, by_id);
    upsert(2, by_id);
    const auto d = probes();
    CHECK_EQ(b - a, std::int64_t{1});
    CHECK_EQ(d - b, std::int64_t{0});

    // DDL through the connection may have changed the keys: read again, once,
    // and the new unique index is one to key on.
    db.execute("CREATE UNIQUE INDEX u_code ON k (code)");
    schemata::BulkOptions by_code;
    by_code.key_columns = {"code"};
    upsert(3, by_code);
    upsert(4, by_code);
    const auto e = probes();
    CHECK_EQ(e - d, std::int64_t{1});

    // Named by its schema, it is another table as far as the memo goes.
    schemata::BulkOptions named = by_id;
    named.schema                = s.name();
    upsert(5, named);
    upsert(6, named);
    const auto f = probes();
    CHECK_EQ(f - e, std::int64_t{1});

    db.clear_statement_cache();
    upsert(7, by_id);
    upsert(8, by_id);
    CHECK_EQ(probes() - f, std::int64_t{1});
    CHECK_EQ(session_int(db, "SELECT COUNT(*) FROM k"), std::int64_t{8});
}

/// A target schema a connection found, dropped since by another, is refused by
/// name as the up-front check refuses one, and forgotten -- whether the INSERT
/// or the key check is the first to find it gone (MySQL answers 1049 there,
/// MariaDB 1146). A session reset is not what drops a schema, so the schemas
/// found are kept across one.
inline void a_bulk_write_into_a_schema_dropped_since_is_a_schema_error(
    std::string_view p, std::uint16_t port, const ConnectFn& c) {
    using schemata::Value;
    namespace bulk = sch_test::bulk_roundtrip;
    auto                s       = scratch(p, port, c);
    auto&               db      = s.db();
    const auto          options = scratch_options(p, port, s);
    const ExtraDatabase y(options, c, make_scratch_name() + "_y");
    auto                admin_options = options;
    admin_options.database.clear();
    auto admin = c(admin_options);

    const auto quoted = schemata::quote_identifier(y.name(), db.dialect());
    const auto make   = [&] {
        admin->execute(std::format("CREATE DATABASE {}", quoted));
        admin->execute(std::format("CREATE TABLE {}.t (id INT PRIMARY KEY, v INT)", quoted));
        admin->execute(std::format("CREATE TABLE {}.u (id INT PRIMARY KEY, v INT)", quoted));
    };
    const auto drop  = [&] { admin->execute(std::format("DROP DATABASE {}", quoted)); };
    const auto known = [&] {
        return schemata::detail::session_facts(db).schemas.contains(y.name());
    };

    schemata::BulkOptions into;
    into.schema                 = y.name();
    schemata::BulkOptions keyed = into;
    keyed.key_columns           = {"id"};
    const std::vector<std::vector<Value>> row{
        {Value(std::int64_t{1}), Value(std::int64_t{1})}};
    const auto gone = std::format("there is no schema '{}' on this server", y.name());

    make();
    CHECK_EQ(schemata::insert_rows(db, "t", {"id", "v"}, row, into), std::int64_t{1});
    CHECK(known());
    db.reset_session();
    CHECK(known());

    // The INSERT is the first to find it gone.
    drop();
    CHECK(bulk::message_of<schemata::schema_error>([&] {
              (void)schemata::insert_rows(db, "t", {"id", "v"}, row, into);
          }).find(gone) != std::string::npos);
    CHECK(!known());

    // The key check is: `u` has not been upserted into, so SHOW INDEX runs.
    make();
    (void)schemata::upsert_rows(db, "t", {"id", "v"}, row, keyed);
    CHECK(known());
    drop();
    CHECK(bulk::message_of<schemata::schema_error>([&] {
              (void)schemata::upsert_rows(db, "u", {"id", "v"}, row, keyed);
          }).find(gone) != std::string::npos);
    CHECK(!known());

    // An upsert whose key is remembered goes straight to the INSERT.
    make();
    (void)schemata::upsert_rows(db, "t", {"id", "v"}, row, keyed);
    CHECK(known());
    drop();
    CHECK(bulk::message_of<schemata::schema_error>([&] {
              (void)schemata::upsert_rows(db, "t", {"id", "v"}, row, keyed);
          }).find(gone) != std::string::npos);
    CHECK(!known());

    // Asked afresh, and found, once it is back.
    make();
    CHECK_EQ(schemata::insert_rows(db, "t", {"id", "v"}, row, into), std::int64_t{1});
    CHECK(known());
    CHECK_EQ(session_int(db, "SELECT 1"), std::int64_t{1});
}

/// A session the server ended is a lost connection: one past wait_timeout,
/// and one KILLed under its statement. The clients here read 2013 for both;
/// where a client reads the server's own farewell first -- MySQL's
/// ER_CLIENT_INTERACTION_TIMEOUT (4031), MariaDB's ER_CONNECTION_KILLED
/// (1927) -- that is mapped to connection_error too.
inline void a_session_the_server_ended_is_a_connection_error(std::string_view p,
                                                              std::uint16_t    port,
                                                              const ConnectFn& c) {
    auto       s       = scratch(p, port, c);
    const auto options = scratch_options(p, port, s);

    // The code of the connection_error raised, or the negated code of any
    // other database_error.
    const auto lost = [](const auto& body) {
        try {
            body();
        } catch (const schemata::connection_error& e) {
            return e.native_code();
        } catch (const schemata::database_error& e) {
            return -e.native_code();
        }
        return 0;
    };

    {
        auto db = c(options);
        db->execute("SET SESSION wait_timeout = 1");
        std::this_thread::sleep_for(std::chrono::milliseconds{2500});
        CHECK(lost([&] { (void)session_int(*db, "SELECT 1"); }) > 0);
    }

    auto               victim = c(options);
    const std::int64_t id     = session_int(*victim, "SELECT CONNECTION_ID()");
    std::atomic<int>   code{0};
    std::thread sleeper([&] { code = lost([&] { victim->execute("DO SLEEP(30)"); }); });
    const auto  asleep = [&] {
        return session_int(s.db(), std::format("SELECT COUNT(*) FROM "
                                                "information_schema.PROCESSLIST WHERE ID = {} "
                                                "AND INFO LIKE 'DO SLEEP%'",
                                                id));
    };
    for (int i = 0; i < 500 && asleep() == 0; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds{10});
    }
    s.db().execute(std::format("KILL CONNECTION {}", id));
    sleeper.join();
    CHECK(code.load() > 0);
}

// ---------------------------------------------------------------------------
// Reads and writes by name: what the MySQL family alone does with them. What
// every engine does is in rows_roundtrip.h.
// ---------------------------------------------------------------------------

/// The pilot's acceptance (R32, R34): from a session defaulted to
/// information_schema, every read and write by name reaches the schema named,
/// and leaves the session's default schema and the statement cache as they
/// were. An UPDATE with a two-column equality counts a row already holding the
/// values; a DELETE counts its own table's rows and not a cascade's; an insert
/// into an AUTO_INCREMENT table gives the new id, and into a table without one
/// nothing.
inline void rows_by_name_reach_a_named_schema_without_moving_the_session(
    std::string_view p, std::uint16_t port, const ConnectFn& c) {
    using schemata::Value;
    namespace where = schemata::where;
    auto s = scratch(p, port, c);
    s.db().execute("CREATE TABLE t (id BIGINT AUTO_INCREMENT PRIMARY KEY, a INT, b INT, "
                   "v INT, name VARCHAR(16))");
    s.db().execute("CREATE TABLE kv (k VARCHAR(8) PRIMARY KEY, v INT)");
    s.db().execute("CREATE TABLE child (id INT PRIMARY KEY, t_id BIGINT NOT NULL, "
                   "FOREIGN KEY (t_id) REFERENCES t (id) ON DELETE CASCADE)");

    auto options     = scratch_options(p, port, s);
    options.database = "information_schema";
    auto db          = c(options);
    schemata::driver::StatementCacheOptions cache;
    cache.max_statements = 32;
    db->set_statement_cache(cache);
    {
        auto stmt = db->prepare_cached("SELECT 1");
        CHECK(stmt->step());
    }

    std::size_t kept = db->cached_statements();
    const auto  held = [&] {
        const bool same = db->cached_statements() >= kept &&
                         current_schema(*db) == "information_schema";
        kept = db->cached_statements();
        return same;
    };

    schemata::TableTarget other;
    other.schema = s.name();

    // Inserts: the new id where there is one to generate, nothing where not.
    CHECK(schemata::insert_row(*db, "t", {"a", "b", "v", "name"},
                               {Value(std::int64_t{1}), Value(std::int64_t{10}),
                                Value(std::int64_t{5}), Value("one")},
                               other) == std::optional<std::int64_t>(1));
    CHECK(schemata::insert_row(*db, "t", {"a", "b", "v", "name"},
                               {Value(std::int64_t{2}), Value(std::int64_t{20}),
                                Value(std::int64_t{5}), Value("two")},
                               other) == std::optional<std::int64_t>(2));
    CHECK(held());
    CHECK(!schemata::insert_row(*db, "kv", {"k", "v"}, {Value("a"), Value(std::int64_t{1})},
                                other)
               .has_value());
    CHECK(held());
    for (std::int64_t id = 1; id <= 3; ++id) {
        const std::int64_t parent = id < 3 ? 1 : 2;
        (void)schemata::insert_row(*db, "child", {"id", "t_id"}, {Value(id), Value(parent)},
                                   other);
    }

    // An UPDATE whose row already holds the values is one matched.
    const auto pair = where::eq("a", 1) && where::eq("b", 10);
    CHECK_EQ(schemata::update_rows(*db, "t", {{"v", Value(std::int64_t{5})}}, pair, other),
             std::int64_t{1});
    CHECK_EQ(db->affected_rows(), std::int64_t{0});
    CHECK(held());
    CHECK_EQ(schemata::update_rows(*db, "t", {{"v", Value(std::int64_t{6})}}, pair, other),
             std::int64_t{1});
    CHECK(held());

    // Reads, into the same schema.
    schemata::ReadOptions read;
    read.schema   = s.name();
    read.order_by = {schemata::OrderBy::asc("id")};
    const auto rows = schemata::select_rows(*db, "t", {"id", "v", "name"}, {}, read);
    CHECK_EQ(rows.rows.size(), std::size_t{2});
    CHECK(rows.rows[0][1] == Value(std::int64_t{6}));
    CHECK(rows.rows[1][2] == Value("two"));
    CHECK_EQ(schemata::count_rows(*db, "child", where::eq("t_id", 1), other), std::int64_t{2});
    CHECK(schemata::max_of(*db, "t", "id", {}, other) == Value(std::int64_t{2}));
    std::int64_t names = 0;
    (void)schemata::for_each_row(*db, "t", {"name"}, where::starts_with("name", "t"), read,
                                 [&](const schemata::RowView& row) {
                                     names += row.get_text(0) == "two" ? 1 : 0;
                                 });
    CHECK_EQ(names, std::int64_t{1});
    CHECK(held());

    // A DELETE counts the one row of its own table, not the two children the
    // cascade takes with it.
    CHECK_EQ(schemata::delete_rows(*db, "t", where::eq("id", 1), other), std::int64_t{1});
    CHECK_EQ(session_int(s.db(), "SELECT COUNT(*) FROM child"), std::int64_t{1});
    CHECK_EQ(session_int(s.db(), "SELECT COUNT(*) FROM t"), std::int64_t{1});
    CHECK(held());

    // A limited delete reaches the named schema too, in its order (SCH-0048).
    s.db().execute("CREATE TABLE expiring (id INT PRIMARY KEY, at INT NOT NULL)");
    s.db().execute("INSERT INTO expiring VALUES (1, 30), (2, 10), (3, 20), (4, 40)");
    CHECK_EQ(schemata::delete_rows(*db, "expiring", where::lt("at", 35),
                                   schemata::DeleteLimit{2, {schemata::OrderBy::asc("at")}},
                                   other),
             std::int64_t{2});
    CHECK_EQ(session_int(s.db(), "SELECT COUNT(*) FROM expiring WHERE id IN (1, 4)"),
             std::int64_t{2});
    CHECK_EQ(schemata::delete_rows(*db, "expiring", where::lt("at", 35),
                                   schemata::DeleteLimit{2}, other),
             std::int64_t{1});
    CHECK(held());

    // By alias, resolved as ensure_schema() resolves one.
    schemata::TableTarget by_alias;
    by_alias.schema          = "world";
    by_alias.schema_bindings = {{"world", s.name()}};
    CHECK_EQ(schemata::count_rows(*db, "t", {}, by_alias), std::int64_t{1});

    // A schema the server does not have is refused by name, nothing sent.
    schemata::TableTarget missing;
    missing.schema = "schemata_test_no_such_schema";
    const auto unknown = sch_test::bulk_roundtrip::message_of<schemata::schema_error>(
        [&] { (void)schemata::count_rows(*db, "t", {}, missing); });
    CHECK(unknown.find("no schema 'schemata_test_no_such_schema'") != std::string::npos);
    CHECK(held());

    // The SELECT 1 from before is still there to be lent.
    {
        const auto before = db->cached_statements();
        auto       stmt   = db->prepare_cached("SELECT 1");
        CHECK_EQ(db->cached_statements(), before - 1);
    }
    CHECK_EQ(current_schema(*db), std::string("information_schema"));
}

/// SCH-0051, Helbreath's R49: a join by name from a session on
/// information_schema, every table qualified by its own side's target. The
/// acceptance case in one schema (50 friends with names in one statement),
/// then across two -- the same table name in both, told apart by an alias --
/// with the session's schema and the statement cache as they were, and a
/// schema the server does not have refused by name.
inline void a_join_by_name_reaches_two_named_schemas_from_information_schema(
    std::string_view p, std::uint16_t port, const ConnectFn& c) {
    using schemata::OrderBy;
    using schemata::Value;
    namespace where = schemata::where;
    auto player = scratch(p, port, c);
    auto world  = scratch(p, port, c);
    sch_test::join_roundtrip::seed_friends(player.db());
    sch_test::join_roundtrip::seed_friends(world.db());
    world.db().execute("UPDATE characters SET name = CONCAT('w_', name)");

    auto options     = scratch_options(p, port, player);
    options.database = "information_schema";
    auto db          = c(options);
    schemata::driver::StatementCacheOptions cache;
    cache.max_statements = 32;
    db->set_statement_cache(cache);

    schemata::TableTarget in_player;
    in_player.schema = player.name();
    schemata::TableTarget in_world;
    in_world.schema = world.name();

    // The acceptance case: player.character_friends JOIN player.characters.
    schemata::JoinSpec friends;
    friends.left  = {in_player, "character_friends", {"id", "other_character_id"}, {}};
    friends.right = {in_player, "characters", {"id", "name"}, {}};
    friends.on    = {{"other_character_id", "id"}};
    schemata::JoinReadOptions by_name;
    by_name.order_by = {OrderBy::asc("characters.name")};
    const auto read = [&](const schemata::JoinSpec& join, std::int64_t who) {
        return schemata::select_rows(*db, join, where::eq("character_friends.character_id", who),
                                     by_name);
    };
    const auto fifty = read(friends, 1);
    CHECK_EQ(fifty.rows.size(), std::size_t{50});
    CHECK(fifty.rows.front()[3] == Value("c02"));
    CHECK(fifty.rows.back()[3] == Value("c51"));
    CHECK_EQ(current_schema(*db), std::string("information_schema"));

    const auto kept = db->cached_statements();
    CHECK(kept >= std::size_t{1});
    CHECK_EQ(read(friends, 2).rows.size(), std::size_t{3});
    CHECK_EQ(read(friends, 1).rows.size(), std::size_t{50});
    CHECK_EQ(db->cached_statements(), kept);

    // Across two schemas: the friend rows in player, the names in world. The
    // two `characters` tables are one name, so the world side has an alias.
    schemata::JoinSpec across = friends;
    across.right.target       = in_world;
    schemata::JoinReadOptions by_world_name;
    by_world_name.order_by = {OrderBy::desc("characters.name")};
    const auto crossed     = schemata::select_rows(
        *db, across, where::eq("character_friends.character_id", 1), by_world_name);
    CHECK_EQ(crossed.rows.size(), std::size_t{50});
    CHECK(crossed.rows.front()[3] == Value("w_c51"));

    schemata::JoinSpec twins;
    twins.left        = {in_player, "characters", {"id", "name"}, {}};
    twins.right       = {in_world, "characters", {"id", "name"}, "w"};
    twins.on          = {{"id", "id"}};
    schemata::JoinReadOptions page;
    page.order_by = {OrderBy::asc("w.id")};
    page.limit    = 3;
    const auto both = schemata::select_rows(*db, twins, where::le("characters.level", 98), page);
    CHECK_EQ(both.rows.size(), std::size_t{3});
    CHECK(both.rows[0][0] == Value(std::int64_t{2}));
    CHECK(both.rows[0][1] == Value("c02"));
    CHECK(both.rows[0][3] == Value("w_c02"));
    CHECK_EQ(both.columns[3], std::string("w.name"));

    // Without the alias, both sides are 'characters': refused, nothing sent.
    schemata::JoinSpec unnamed = twins;
    unnamed.right.alias.clear();
    const auto twin = sch_test::bulk_roundtrip::message_of<schemata::query_build_error>(
        [&] { (void)schemata::select_rows(*db, unnamed); });
    CHECK(twin.find("give one side an alias") != std::string::npos);

    // A left join across the schemas keeps the friend whose character is gone.
    schemata::JoinSpec left_across = across;
    left_across.kind               = schemata::JoinKind::left;
    const auto with_ghost          = schemata::select_rows(
        *db, left_across, where::eq("character_friends.character_id", 2), by_name);
    CHECK_EQ(with_ghost.rows.size(), std::size_t{4});
    std::size_t ghosts = 0;
    for (const auto& row : with_ghost.rows) {
        ghosts += row[2].is_null() && row[3].is_null() ? 1 : 0;
    }
    CHECK_EQ(ghosts, std::size_t{1});

    // A schema the server does not have is refused by name.
    schemata::JoinSpec lost        = friends;
    lost.right.target.schema       = "schemata_test_no_such_schema";
    const auto unknown = sch_test::bulk_roundtrip::message_of<schemata::schema_error>(
        [&] { (void)schemata::select_rows(*db, lost); });
    CHECK(unknown.find("no schema 'schemata_test_no_such_schema'") != std::string::npos);

    CHECK_EQ(read(friends, 1).rows.size(), std::size_t{50});
    CHECK(db->cached_statements() >= kept);
    CHECK_EQ(current_schema(*db), std::string("information_schema"));
}

/// An UPDATE's matched rows come from the server's info line, so they are the
/// same with `found_rows` as without it, through a prepared statement and
/// through execute(); the affected rows are what each connection counts.
inline void an_update_counts_the_rows_it_matched_with_or_without_found_rows(
    std::string_view p, std::uint16_t port, const ConnectFn& c) {
    using schemata::Value;
    namespace where = schemata::where;
    auto s = scratch(p, port, c);
    s.db().execute("CREATE TABLE t (id INT PRIMARY KEY, v INT)");
    s.db().execute("INSERT INTO t VALUES (1, 5), (2, 5), (3, 6)");

    for (const bool found : {false, true}) {
        auto options       = scratch_options(p, port, s);
        options.found_rows = found;
        auto db            = c(options);

        CHECK_EQ(schemata::update_rows(*db, "t", {{"v", Value(std::int64_t{5})}},
                                       where::lt("id", 3)),
                 std::int64_t{2});
        CHECK_EQ(db->affected_rows(), found ? std::int64_t{2} : std::int64_t{0});
        CHECK_EQ(
            schemata::update_rows(*db, "t", {{"v", Value(std::int64_t{5})}}, where::all()),
            std::int64_t{3});
        CHECK_EQ(db->affected_rows(), found ? std::int64_t{3} : std::int64_t{1});

        db->execute("UPDATE t SET v = 5");
        CHECK_EQ(db->matched_rows(), std::int64_t{3});
        CHECK_EQ(db->affected_rows(), found ? std::int64_t{3} : std::int64_t{0});

        // A multi-row INSERT has an info line too, and it is not an UPDATE's.
        db->execute("INSERT INTO t VALUES (10, 1), (11, 1)");
        CHECK_EQ(db->matched_rows(), std::int64_t{2});
        db->execute("DELETE FROM t WHERE id >= 10");
        CHECK_EQ(db->matched_rows(), std::int64_t{2});
        s.db().execute("UPDATE t SET v = 6 WHERE id = 3");
    }
}

/// A prefix is read as a range of the column's index, as a literal prefix
/// is, and the escape holds under NO_BACKSLASH_ESCAPES.
inline void starts_with_reads_a_range_of_the_columns_index(std::string_view p,
                                                           std::uint16_t    port,
                                                           const ConnectFn& c) {
    using schemata::Value;
    namespace where = schemata::where;
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE p (id INT PRIMARY KEY, name VARCHAR(32), pad VARCHAR(64), "
               "INDEX ix_name (name))");
    std::vector<std::vector<Value>> rows;
    for (std::int64_t id = 0; id < 2000; ++id) {
        rows.push_back(
            {Value(id), Value(std::format("n{}", id)), Value(std::string(60, 'x'))});
    }
    (void)schemata::insert_rows(db, "p", {"id", "name", "pad"}, rows);
    db.execute("ANALYZE TABLE p");

    const auto plan = [&](std::string_view prefix) {
        const auto sql = schemata::detail::select_rows_sql(
            db.dialect(), "", "p", {"id", "pad"}, where::starts_with("name", prefix), {},
            std::nullopt, 0);
        auto stmt = db.prepare("EXPLAIN " + sql.text);
        schemata::bind_params(*stmt, sql.params);
        std::string type;
        std::string key;
        while (stmt->step()) {
            for (int i = 0; i < stmt->column_count(); ++i) {
                if (stmt->column_name(i) == "type") {
                    type = stmt->get_string(i);
                }
                if (stmt->column_name(i) == "key" && !stmt->is_null(i)) {
                    key = stmt->get_string(i);
                }
            }
        }
        return type + "/" + key;
    };
    CHECK_EQ(plan("n123"), std::string("range/ix_name"));
    CHECK_EQ(plan("n1_"), std::string("range/ix_name"));

    CHECK_EQ(schemata::count_rows(db, "p", where::starts_with("name", "n123")),
             std::int64_t{11});
    CHECK_EQ(schemata::count_rows(db, "p", where::starts_with("name", "n1_")),
             std::int64_t{0});

    // Under NO_BACKSLASH_ESCAPES the ESCAPE '!' literal reads the same, and a
    // backslash is a character like any other either way.
    (void)schemata::insert_row(db, "p", {"id", "name"}, {Value(std::int64_t{9001}),
                                                         Value("back\\slash")});
    for (const bool no_backslash : {false, true}) {
        db.execute(no_backslash
                       ? "SET SESSION sql_mode = CONCAT_WS(',', NULLIF(@@sql_mode, ''), "
                         "'NO_BACKSLASH_ESCAPES')"
                       : "SET SESSION sql_mode = DEFAULT");
        CHECK_EQ(schemata::count_rows(db, "p", where::starts_with("name", "back\\")),
                 std::int64_t{1});
        CHECK_EQ(schemata::count_rows(db, "p", where::starts_with("name", "back\\s%")),
                 std::int64_t{0});
    }
}

/// insert_row() asks the table for its AUTO_INCREMENT column once per
/// connection (SHOW COLUMNS), again after DDL through it or a session reset,
/// and never for a table the model holds.
inline void insert_row_reads_a_tables_generated_key_once_per_connection(
    std::string_view p, std::uint16_t port, const ConnectFn& c) {
    using schemata::Value;
    namespace rows = sch_test::rows_roundtrip;
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE g (id INT AUTO_INCREMENT PRIMARY KEY, v INT)");
    (void)schemata::ensure_schema(db, rows::model());

    const auto probes = [&] { return std::stoll(session_status(db, "Com_show_fields")); };
    const auto insert = [&] {
        return schemata::insert_row(db, "g", {"v"}, {Value(std::int64_t{1})});
    };
    std::int64_t next     = 100;
    const auto   with_key = [&] {
        return schemata::insert_row(db, "g", {"id", "v"},
                                    {Value(next++), Value(std::int64_t{1})});
    };

    const auto a = probes();
    CHECK(insert() == std::optional<std::int64_t>(1));
    CHECK(insert() == std::optional<std::int64_t>(2));
    const auto b = probes();
    CHECK_EQ(b - a, std::int64_t{1});

    // DDL through the connection: asked again, once -- and the key it no
    // longer has is not reported.
    db.execute("ALTER TABLE g MODIFY id INT NOT NULL");
    CHECK(!with_key().has_value());
    CHECK(!with_key().has_value());
    const auto d = probes();
    CHECK_EQ(d - b, std::int64_t{1});

    db.execute("ALTER TABLE g MODIFY id INT NOT NULL AUTO_INCREMENT");
    CHECK(insert().has_value());
    CHECK(insert().has_value());
    CHECK_EQ(probes() - d, std::int64_t{1});

    // A session reset: asked again, once. The reset zeroes the session's
    // counters too, so they are read afresh after it.
    db.reset_session();
    const auto reset = probes();
    CHECK(insert().has_value());
    CHECK(insert().has_value());
    const auto e = probes();
    CHECK_EQ(e - reset, std::int64_t{1});

    // A table the model holds: its identity key, and no question.
    CHECK(schemata::insert_row(db, rows::model(), "rows_items", {"name", "qty", "price"},
                               {Value("m"), Value(std::int64_t{1}), Value(1.0)}) ==
          std::optional<std::int64_t>(1));
    CHECK_EQ(probes() - e, std::int64_t{0});

    // A table that is not there is the INSERT's error to raise, and nothing
    // is remembered of it.
    CHECK_THROWS_AS(schemata::insert_row(db, "no_such_table", {"v"}, {Value(std::int64_t{1})}),
                    schemata::query_error);
    CHECK(schemata::detail::session_facts(db).generated_keys.count({"", "no_such_table"}) ==
          0);
}

/// Without a model, each value is what the server sends: an unsigned integer
/// signed where it fits, bytes for a binary column, a DECIMAL, a date and a
/// JSON document as their text.
inline void a_read_by_name_types_values_as_the_server_sends_them(std::string_view p,
                                                                 std::uint16_t    port,
                                                                 const ConnectFn& c) {
    using schemata::Value;
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE typed (id INT PRIMARY KEY, u BIGINT UNSIGNED, d DECIMAL(10,2), "
               "vb VARBINARY(8), dt DATETIME, flag TINYINT(1), bits BIT(8), doc JSON, "
               "f FLOAT, txt TEXT, bl BLOB)");
    db.execute("INSERT INTO typed VALUES (1, 18446744073709551615, 12.34, X'00FF', "
               "'2026-09-30 12:34:56', 1, b'00001111', '{\"a\": 1}', 0.5, 'text', X'0102'), "
               "(2, 5, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL)");

    schemata::ReadOptions by_id;
    by_id.order_by = {schemata::OrderBy::asc("id")};
    const auto rows = schemata::select_rows(
        db, "typed", {"u", "d", "vb", "dt", "flag", "bits", "doc", "f", "txt", "bl"}, {},
        by_id);
    CHECK_EQ(rows.rows.size(), std::size_t{2});
    const auto& first = rows.rows[0];
    CHECK(first[0] == Value(std::numeric_limits<std::uint64_t>::max()));
    CHECK(first[1] == Value("12.34"));
    CHECK(first[2] == Value(bytes_of({0x00, 0xFF})));
    CHECK(first[3] == Value("2026-09-30 12:34:56"));
    CHECK(first[4] == Value(std::int64_t{1}));
    CHECK(first[5] == Value(std::int64_t{15}));
    CHECK(std::holds_alternative<std::string>(first[6].storage()));
    CHECK(first[7] == Value(0.5));
    CHECK(first[8] == Value("text"));
    CHECK(first[9] == Value(bytes_of({0x01, 0x02})));

    const auto& second = rows.rows[1];
    CHECK(second[0] == Value(std::int64_t{5}));
    for (std::size_t i = 1; i < second.size(); ++i) {
        CHECK(second[i].is_null());
    }
}

// ---------------------------------------------------------------------------
// A copy of the schema before a destructive change (R38)
// ---------------------------------------------------------------------------

using sch_test::bulk_roundtrip::message_of;

inline bool schema_has_column(schemata::driver::Connection& db, std::string_view schema,
                              std::string_view table, std::string_view column) {
    auto stmt = db.prepare("SELECT 1 FROM information_schema.COLUMNS "
                           "WHERE TABLE_SCHEMA = ? AND TABLE_NAME = ? AND COLUMN_NAME = ?");
    stmt->bind(0, schema);
    stmt->bind(1, table);
    stmt->bind(2, column);
    return stmt->step();
}

/// A session variable's value, as text.
inline std::string session_text(schemata::driver::Connection& db, std::string_view sql) {
    auto stmt = db.prepare(sql);
    return stmt->step() ? stmt->get_string(0) : std::string{};
}

inline const schemata::Model& backup_model() {
    static const schemata::Model model = [] {
        schemata::Model m;
        m.add<BackupItem>();
        return m;
    }();
    return model;
}

/// Base tables of a schema, by name, each with its rows counted.
inline std::map<std::string, std::int64_t> table_rows(schemata::driver::Connection& db,
                                                      std::string_view            schema) {
    std::vector<std::string> names;
    {
        auto stmt = db.prepare("SELECT TABLE_NAME FROM information_schema.TABLES "
                               "WHERE TABLE_SCHEMA = ? AND TABLE_TYPE = 'BASE TABLE'");
        stmt->bind(0, schema);
        while (stmt->step()) {
            names.push_back(stmt->get_string(0));
        }
    }
    std::map<std::string, std::int64_t> out;
    for (const auto& name : names) {
        out[name] = session_int(
            db, std::format("SELECT COUNT(*) FROM {}.{}",
                            schemata::quote_identifier(schema, db.dialect()),
                            schemata::quote_identifier(name, db.dialect())));
    }
    return out;
}

/// The table a run drops a column of, with rows past one page, a table keyed
/// on two columns, one with no key at all, and one with a key into the first:
/// every one of them base tables the copy must hold.
inline void build_backup_fixture(schemata::driver::Connection& db) {
    db.execute("CREATE TABLE bk_items (id INT NOT NULL PRIMARY KEY, "
               "name VARCHAR(32) NOT NULL, extra INT NULL) ENGINE=InnoDB "
               "DEFAULT CHARSET=utf8mb4");
    db.execute("CREATE TABLE bk_pairs (a INT NOT NULL, b VARCHAR(8) NOT NULL, v INT, "
               "PRIMARY KEY (a, b)) ENGINE=InnoDB");
    db.execute("CREATE TABLE bk_loose (v INT, w VARCHAR(8)) ENGINE=InnoDB");
    db.execute("CREATE TABLE bk_refs (id BIGINT AUTO_INCREMENT PRIMARY KEY, "
               "item INT NOT NULL, CONSTRAINT fk_bk_refs_item FOREIGN KEY (item) "
               "REFERENCES bk_items (id)) ENGINE=InnoDB");
    using schemata::Value;
    std::vector<std::vector<Value>> items;
    std::vector<std::vector<Value>> pairs;
    std::vector<std::vector<Value>> loose;
    for (std::int64_t i = 1; i <= 4100; ++i) {
        items.push_back({Value(i), Value(std::format("item {}", i)), Value(i * 3)});
        pairs.push_back({Value(i % 7), Value(std::format("b{}", i)), Value(i)});
        loose.push_back({Value(i % 11), Value(std::format("w{}", i % 13))});
    }
    (void)schemata::insert_rows(db, "bk_items", {"id", "name", "extra"}, items);
    (void)schemata::insert_rows(db, "bk_pairs", {"a", "b", "v"}, pairs);
    (void)schemata::insert_rows(db, "bk_loose", {"v", "w"}, loose);
    db.execute("INSERT INTO bk_refs (item) SELECT id FROM bk_items WHERE id <= 50");
}

/// The lock's holder, asked from another connection in the same schema: the
/// name every Schemata build takes, MD5 where the server has it.
inline std::int64_t schema_lock_holder(schemata::driver::Connection& other) {
    for (const auto* name : {"CONCAT('schemata_migrate_', MD5(IFNULL(DATABASE(), '')))",
                             "CONCAT('schemata_migrate_', "
                             "LEFT(SHA2(IFNULL(DATABASE(), ''), 256), 32))"}) {
        try {
            auto stmt = other.prepare(std::format("SELECT IS_USED_LOCK({})", name));
            if (stmt->step() && !stmt->is_null(0)) {
                return stmt->get_int64(0);
            }
        } catch (const schemata::database_error&) {
            // No MD5() on this server: the other name is the one.
        }
    }
    return -1;
}

/// Clears the copy hook however the test leaves.
struct CopyHookGuard {
    explicit CopyHookGuard(std::function<void(std::string_view)> hook) {
        schemata::detail::copy_schema_hook() = std::move(hook);
    }
    ~CopyHookGuard() { schemata::detail::copy_schema_hook() = nullptr; }
    CopyHookGuard(const CopyHookGuard&)            = delete;
    CopyHookGuard& operator=(const CopyHookGuard&) = delete;
};

/// Clears the page hook however the test leaves.
struct PageHookGuard {
    explicit PageHookGuard(std::function<void(std::string_view, std::size_t)> hook) {
        schemata::detail::copy_page_hook() = std::move(hook);
    }
    ~PageHookGuard() { schemata::detail::copy_page_hook() = nullptr; }
    PageHookGuard(const PageHookGuard&)            = delete;
    PageHookGuard& operator=(const PageHookGuard&) = delete;
};

/// The pilot's R38: a run whose settled diff drops something, let through,
/// first copies the schema -- every base table, every row -- under the lock
/// the run holds, and says what it named the copy.
inline void ensure_copies_the_schema_before_a_destructive_change(std::string_view p,
                                                                 std::uint16_t    port,
                                                                 const ConnectFn& c) {
    auto s = scratch(p, port, c);
    build_backup_fixture(s.db());
    const auto before = table_rows(s.db(), s.name());
    CHECK_EQ(before.size(), std::size_t{4});

    auto       other  = s.connect();
    const auto self   = session_int(s.db(), "SELECT CONNECTION_ID()");
    int        copied = 0;
    const CopyHookGuard hook([&](std::string_view) {
        // Taken under the run's own lock: the other connection sees it held,
        // by this one.
        CHECK_EQ(schema_lock_holder(*other), self);
        ++copied;
    });

    schemata::DiffOptions options;
    options.allow_destructive = true;
    options.backup            = true;
    const auto result         = schemata::ensure_schema(s.db(), backup_model(), options);
    const ExtraDatabase copy(scratch_options(p, port, s), c, result.backup_schema);

    CHECK(result.diff.has_destructive());
    CHECK(result.backup_schema.starts_with(s.name() + "__bk_"));
    CHECK_EQ(result.backup_schema.size(), s.name().size() + 20);
    CHECK(schemata::schema_exists(s.db(), result.backup_schema));
    CHECK_EQ(copied, 4);

    // Every base table, every row -- the column the run dropped included.
    CHECK(table_rows(s.db(), result.backup_schema) == before);
    CHECK(!schema_has_column(s.db(), s.name(), "bk_items", "extra"));
    CHECK(schema_has_column(s.db(), result.backup_schema, "bk_items", "extra"));
    CHECK_EQ(session_int(s.db(), std::format("SELECT SUM(extra) FROM {}.bk_items",
                                             result.backup_schema)),
             std::int64_t{3 * 4100 * 4101 / 2});
    // No foreign key: LIKE leaves them out.
    CHECK_EQ(session_int(s.db(), std::format(
                                     "SELECT COUNT(*) FROM information_schema."
                                     "REFERENTIAL_CONSTRAINTS WHERE CONSTRAINT_SCHEMA = '{}'",
                                     result.backup_schema)),
             std::int64_t{0});
    CHECK_EQ(current_schema(s.db()), s.name());
}

/// A run with nothing destructive copies nothing, and neither does one whose
/// destructive change is refused.
inline void ensure_copies_nothing_without_a_destructive_change(std::string_view p,
                                                               std::uint16_t    port,
                                                               const ConnectFn& c) {
    auto s = scratch(p, port, c);
    s.db().execute("CREATE TABLE bk_items (id INT NOT NULL PRIMARY KEY, name VARCHAR(32) "
                   "NOT NULL, extra INT NULL)");
    const auto named = [&](std::string_view like) {
        return session_int(s.db(),
                           std::format("SELECT COUNT(*) FROM information_schema.SCHEMATA "
                                       "WHERE SCHEMA_NAME LIKE '{}'",
                                       like));
    };

    // Refused: allow_destructive is not set, so there is no copy either.
    schemata::DiffOptions refused;
    refused.backup = true;
    CHECK_THROWS_AS(schemata::ensure_schema(s.db(), backup_model(), refused),
                    schemata::schema_error);
    CHECK_EQ(named(s.name() + "\\_\\_bk\\_%"), std::int64_t{0});

    // Nothing destructive: an additive change, the column the model has and
    // the table lacks.
    s.db().execute("ALTER TABLE bk_items DROP COLUMN extra, DROP COLUMN name");
    schemata::DiffOptions allowed;
    allowed.allow_destructive = true;
    allowed.backup_schema     = s.name() + "_never";
    const auto result         = schemata::ensure_schema(s.db(), backup_model(), allowed);
    CHECK(!result.diff.empty());
    CHECK(!result.diff.has_destructive());
    CHECK(result.backup_schema.empty());
    CHECK(!schemata::schema_exists(s.db(), s.name() + "_never"));
    CHECK_EQ(named(s.name() + "\\_\\_bk\\_%"), std::int64_t{0});
}

/// A name the copy could never have is refused before anything is read, and
/// one the server already has before the run's first statement: either way
/// nothing is changed.
inline void a_backup_name_that_cannot_be_made_is_refused_first(std::string_view p,
                                                               std::uint16_t    port,
                                                               const ConnectFn& c) {
    auto s = scratch(p, port, c);
    s.db().execute("CREATE TABLE bk_items (id INT NOT NULL PRIMARY KEY, name VARCHAR(32) "
                   "NOT NULL, extra INT NULL)");
    const auto untouched = [&] {
        return schema_has_column(s.db(), s.name(), "bk_items", "extra") &&
               schemata::recorded_fingerprint(s.db()).empty();
    };

    schemata::DiffOptions options;
    options.allow_destructive = true;

    // Past 64 characters.
    options.backup_schema = s.name() + std::string(40, 'x');
    const auto too_long   = message_of<schemata::schema_error>(
        [&] { (void)schemata::ensure_schema(s.db(), backup_model(), options); });
    CHECK(too_long.find("backup_schema") != std::string::npos);
    CHECK(untouched());

    // Named after a schema whose own name leaves no room for the stamp.
    const auto   admin = scratch_options(p, port, s);
    const ExtraDatabase long_schema(admin, c, s.name() + "_" + std::string(20, 'l'));
    s.db().execute(std::format("CREATE DATABASE {}", long_schema.name()));
    s.db().execute(std::format("CREATE TABLE {}.bk_items (id INT NOT NULL PRIMARY KEY, "
                               "name VARCHAR(32) NOT NULL, extra INT NULL)",
                               long_schema.name()));
    schemata::DiffOptions stamped;
    stamped.allow_destructive = true;
    stamped.backup            = true;
    stamped.schema            = long_schema.name();
    const auto no_room        = message_of<schemata::schema_error>(
        [&] { (void)schemata::ensure_schema(s.db(), backup_model(), stamped); });
    CHECK(no_room.find("64") != std::string::npos);
    CHECK(schema_has_column(s.db(), long_schema.name(), "bk_items", "extra"));

    // One the server has: refused once the run knows it would copy, and
    // before it changes anything.
    const ExtraDatabase taken(admin, c, s.name() + "_taken");
    s.db().execute(std::format("CREATE DATABASE {}", taken.name()));
    options.backup_schema = taken.name();
    const auto exists     = message_of<schemata::schema_error>(
        [&] { (void)schemata::ensure_schema(s.db(), backup_model(), options); });
    CHECK(exists.find("already has a schema") != std::string::npos);
    CHECK(untouched());
    CHECK(table_rows(s.db(), taken.name()).empty());

    // A name no identifier can be.
    options.backup_schema = "bad name ";
    CHECK_THROWS_AS(schemata::ensure_schema(s.db(), backup_model(), options),
                    schemata::schema_error);
    CHECK(untouched());
}

/// copy_schema(): every table and row, whatever it is keyed on, the new
/// schema under the old one's defaults; and what it refuses.
inline void copy_schema_copies_every_table_and_row(std::string_view p, std::uint16_t port,
                                                   const ConnectFn& c) {
    using schemata::Value;
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    build_backup_fixture(db);
    // Keys a double cannot tell apart, compared as DECIMALs; a key of 0 in an
    // AUTO_INCREMENT column; a key the keyset cannot page (ENUM), past a page
    // and declared out of alphabetical order, so that paging it by its text
    // would miss rows; a generated column; bytes; a TIMESTAMP in the hour a
    // clock change repeats elsewhere; a key on a prefix; zero dates.
    db.execute("CREATE TABLE bk_decimal (k DECIMAL(30, 0) NOT NULL PRIMARY KEY, v INT)");
    std::vector<std::vector<Value>> decimals;
    for (int i = 0; i < 2500; ++i) {
        decimals.push_back(
            {Value(std::format("1000000000000000000{:04}", i)), Value(std::int64_t{i})});
    }
    (void)schemata::insert_rows(db, "bk_decimal", {"k", "v"}, decimals);
    db.execute("CREATE TABLE bk_zero (id INT AUTO_INCREMENT PRIMARY KEY, v INT) "
               "AUTO_INCREMENT = 500");
    db.execute("SET SESSION sql_mode = CONCAT(@@sql_mode, ',NO_AUTO_VALUE_ON_ZERO')");
    db.execute("INSERT INTO bk_zero VALUES (0, 1), (7, 2)");
    db.execute("CREATE TABLE bk_enum (e ENUM('z', 'a', 'm') NOT NULL, n INT NOT NULL, "
               "g INT AS (LENGTH(e) * 2) STORED, b VARBINARY(8), t TIMESTAMP(3) NULL, "
               "PRIMARY KEY (e, n))");
    db.execute("SET SESSION time_zone = '+00:00'");
    db.execute("INSERT INTO bk_enum (e, n, b, t) VALUES "
               "('m', 0, X'00FF', '2026-10-25 01:30:00.125'), ('z', 0, X'', NULL), "
               "('a', 0, NULL, '2026-10-25 00:30:00.500')");
    std::vector<std::vector<Value>> enums;
    for (std::int64_t n = 1; n <= 800; ++n) {
        for (const auto* e : {"z", "a", "m"}) {
            enums.push_back({Value(std::string(e)), Value(n)});
        }
    }
    (void)schemata::insert_rows(db, "bk_enum", {"e", "n"}, enums);
    db.execute("CREATE TABLE bk_prefix (v VARCHAR(40) NOT NULL, w INT, PRIMARY KEY (v(6)))");
    std::vector<std::vector<Value>> prefixed;
    for (std::int64_t i = 0; i < 2500; ++i) {
        prefixed.push_back({Value(std::format("{:06}-{}", 2500 - i, i)), Value(i)});
    }
    (void)schemata::insert_rows(db, "bk_prefix", {"v", "w"}, prefixed);
    // Dates only a lax mode lets in: the copy's strict mode still takes them.
    db.execute("SET SESSION sql_mode = 'NO_AUTO_VALUE_ON_ZERO,ALLOW_INVALID_DATES'");
    db.execute("CREATE TABLE bk_dates (id INT NOT NULL PRIMARY KEY, d DATE, dt DATETIME, "
               "ts TIMESTAMP NULL)");
    db.execute("INSERT INTO bk_dates VALUES "
               "(1, '0000-00-00', '0000-00-00 00:00:00', '0000-00-00 00:00:00'), "
               "(2, '2020-00-15', '2020-05-00 10:00:00', NULL), "
               "(3, '2020-02-31', '2020-02-30 10:00:00', NULL)");
    // An ENUM's error value -- '', index 0 -- which a lax mode stores for a
    // value the ENUM does not list, and no strict insert takes; beside it a ''
    // the ENUM lists, a SET's empty set, a NULL, and a column whose name has a
    // quote in it. Past a page, some rows holding the error value in one
    // column, some in several -- `f` among them, where '' is also a member,
    // index 1, which other rows hold.
    db.execute("CREATE TABLE bk_legacy (id INT NOT NULL PRIMARY KEY, "
               "e ENUM('x', 'y') NOT NULL, f ENUM('', 'q') NOT NULL, "
               "s SET('p', 'r') NOT NULL, n ENUM('x') NULL, `o'k` ENUM('u', 'v') NOT NULL)");
    std::vector<std::vector<Value>> legacy;
    for (std::int64_t id = 1; id <= 2500; ++id) {
        legacy.push_back({Value(id), Value(std::string(id % 3 == 0 ? "bogus" : "y")),
                          Value(std::string(id % 13 == 0  ? "bogus"
                                            : id % 2 == 0 ? ""
                                                          : "q")),
                          Value(std::string(id % 5 == 0 ? "" : "p,r")),
                          id % 7 == 1 ? Value{} : Value(std::string(id % 7 == 0 ? "z" : "x")),
                          Value(std::string(id % 11 == 0 ? "w" : "v"))});
    }
    (void)schemata::insert_rows(db, "bk_legacy", {"id", "e", "f", "s", "n", "o'k"}, legacy);
    const auto errors = [&](const std::string& schema) {
        return session_int(db, std::format("SELECT SUM(f + 0 = 0) * 1000000000 + "
                                           "SUM(e + 0 = 0) * 1000000 + "
                                           "SUM(n + 0 = 0) * 1000 + SUM(`o'k` + 0 = 0) "
                                           "FROM {}.bk_legacy",
                                           schema));
    };
    CHECK_EQ(errors(s.name()),
             std::int64_t{192} * 1000000000 + 833 * 1000000 + 357 * 1000 + 227);
    CHECK_EQ(session_int(db, "SELECT COUNT(*) FROM bk_legacy WHERE f + 0 = 1"),
             std::int64_t{1154});
    db.execute("CREATE VIEW bk_view AS SELECT id FROM bk_items");

    const auto admin = scratch_options(p, port, s);
    const ExtraDatabase copy(admin, c, s.name() + "_copy");
    // Neither UTC nor the copy's own mode, so that putting them back shows.
    db.execute("SET SESSION time_zone = '+05:00', "
               "sql_mode = 'ERROR_FOR_DIVISION_BY_ZERO,NO_AUTO_VALUE_ON_ZERO'");
    const auto mode   = session_text(db, "SELECT @@SESSION.sql_mode");
    const auto result = schemata::copy_schema(db, s.name(), copy.name());
    // The session's settings are its own again.
    CHECK_EQ(session_text(db, "SELECT @@SESSION.sql_mode"), mode);
    CHECK_EQ(session_text(db, "SELECT @@SESSION.time_zone"), std::string("+05:00"));
    const auto rows   = table_rows(db, s.name());
    CHECK_EQ(result.tables, rows.size());
    CHECK_EQ(result.tables, std::size_t{10});
    CHECK_EQ(rows.at("bk_enum"), std::int64_t{2403});
    std::int64_t total = 0;
    for (const auto& [table, count] : rows) {
        total += count;
    }
    CHECK_EQ(result.rows, total);
    CHECK(table_rows(db, copy.name()) == rows);
    CHECK(!schema_has_table(db, copy.name(), "bk_view"));

    // Each row as it was: the checksum of every table the same in both.
    for (const auto& [table, count] : rows) {
        const auto sum = [&](const std::string& schema) {
            auto stmt = db.prepare(std::format("CHECKSUM TABLE {}.{}", schema, table));
            return stmt->step() ? stmt->get_int64(1) : -1;
        };
        CHECK_EQ(sum(copy.name()), sum(s.name()));
    }
    CHECK_EQ(session_int(db, std::format("SELECT COUNT(*) FROM {}.bk_zero WHERE id = 0",
                                         copy.name())),
             std::int64_t{1});
    CHECK_EQ(session_int(db, std::format("SELECT COUNT(*) FROM {}.bk_dates WHERE "
                                         "d = '0000-00-00' OR MONTH(d) = 0 OR DAY(d) = 31",
                                         copy.name())),
             std::int64_t{3});
    CHECK_EQ(database_collation(db, copy.name()), database_collation(db, s.name()));
    // The error values as they were, each in its row: the checksums above
    // say so, and the counts.
    CHECK_EQ(errors(copy.name()), errors(s.name()));
    CHECK_EQ(session_int(db, std::format("SELECT COUNT(*) FROM {}.bk_legacy a JOIN "
                                         "{}.bk_legacy b USING (id) WHERE a.e + 0 = b.e + 0 "
                                         "AND a.f + 0 = b.f + 0 AND a.s + 0 = b.s + 0 AND "
                                         "a.n <=> b.n AND a.`o'k` + 0 = b.`o'k` + 0",
                                         copy.name(), s.name())),
             std::int64_t{2500});

    // max_error_count bounds the warnings a statement lists, not the number
    // it counts: a copy under 0 is the same copy.
    const ExtraDatabase unlisted(admin, c, s.name() + "_e");
    db.execute("SET SESSION max_error_count = 0");
    (void)schemata::copy_schema(db, s.name(), unlisted.name());
    db.execute("SET SESSION max_error_count = DEFAULT");
    CHECK_EQ(errors(unlisted.name()), errors(s.name()));

    // Refused: a target the server has, a source it has not, a name no
    // schema can have, and inside a transaction.
    const auto exists = message_of<schemata::schema_error>(
        [&] { (void)schemata::copy_schema(db, s.name(), copy.name()); });
    CHECK(exists.find("already there") != std::string::npos);
    const auto missing = message_of<schemata::schema_error>([&] {
        (void)schemata::copy_schema(db, "schemata_test_no_such_schema", s.name() + "_n");
    });
    CHECK(missing.find("no schema 'schemata_test_no_such_schema'") != std::string::npos);
    CHECK(!schemata::schema_exists(db, s.name() + "_n"));
    CHECK_THROWS_AS(schemata::copy_schema(db, s.name(), std::string(65, 'n')),
                    schemata::schema_error);
    db.begin();
    CHECK_THROWS_AS(schemata::copy_schema(db, s.name(), s.name() + "_t"),
                    schemata::schema_error);
    db.rollback();
}

/// A table whose CREATE TABLE ... LIKE is no table of its own to copy rows
/// into -- a MERGE table, whose copy writes into the source's own tables; a
/// BLACKHOLE one, whose copy keeps nothing -- is refused by name before the
/// new schema is created, and the source is not written.
inline void a_copy_refuses_a_table_that_keeps_no_rows_of_its_own(std::string_view p,
                                                                 std::uint16_t    port,
                                                                 const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE m1 (id INT NOT NULL, KEY (id)) ENGINE=MyISAM");
    db.execute("INSERT INTO m1 VALUES (1), (2)");
    db.execute("CREATE TABLE m_all (id INT NOT NULL, KEY (id)) ENGINE=MERGE UNION=(m1)");

    const auto          admin = scratch_options(p, port, s);
    const ExtraDatabase copy(admin, c, s.name() + "_merge");
    const auto          refused = message_of<schemata::schema_error>(
        [&] { (void)schemata::copy_schema(db, s.name(), copy.name()); });
    CHECK(refused.find(std::format("'{}.m_all'", s.name())) != std::string::npos);
    CHECK(refused.find("MRG_") != std::string::npos);
    CHECK(!schemata::schema_exists(db, copy.name()));
    CHECK_EQ(session_int(db, "SELECT COUNT(*) FROM m1"), std::int64_t{2});

    // BLACKHOLE, where the server has it: MySQL does, MariaDB 12.3 by default
    // does not.
    db.execute("DROP TABLE m_all");
    if (session_int(db, "SELECT COUNT(*) FROM information_schema.ENGINES WHERE "
                        "ENGINE = 'BLACKHOLE' AND SUPPORT IN ('YES', 'DEFAULT')") == 1) {
        db.execute("CREATE TABLE sink (id INT) ENGINE=BLACKHOLE");
        const auto sink = message_of<schemata::schema_error>(
            [&] { (void)schemata::copy_schema(db, s.name(), copy.name()); });
        CHECK(sink.find("BLACKHOLE") != std::string::npos);
        CHECK(!schemata::schema_exists(db, copy.name()));
        db.execute("DROP TABLE sink");
    }

    // The engines it takes, MyISAM among them.
    const auto result = schemata::copy_schema(db, s.name(), copy.name());
    CHECK_EQ(result.tables, std::size_t{1});
    CHECK_EQ(result.rows, std::int64_t{2});
}

/// A copy that fails part-way drops what it made and puts the session's
/// settings back; under ensure_schema() the run stops there, having applied
/// nothing and recorded nothing.
inline void a_copy_that_fails_leaves_nothing_behind(std::string_view p, std::uint16_t port,
                                                    const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    build_backup_fixture(db);
    db.execute("SET SESSION time_zone = '+05:00', "
               "sql_mode = 'ERROR_FOR_DIVISION_BY_ZERO,NO_AUTO_VALUE_ON_ZERO'");
    const auto mode = session_text(db, "SELECT @@SESSION.sql_mode");

    int                 copied = 0;
    const CopyHookGuard hook([&](std::string_view) {
        if (++copied == 1) {
            throw std::runtime_error("the copy failed after its first table");
        }
    });

    const auto          admin = scratch_options(p, port, s);
    const ExtraDatabase copy(admin, c, s.name() + "_failed");
    CHECK_THROWS_AS(schemata::copy_schema(db, s.name(), copy.name()), std::runtime_error);
    CHECK_EQ(copied, 1);
    CHECK(!schemata::schema_exists(db, copy.name()));
    CHECK_EQ(session_text(db, "SELECT @@SESSION.sql_mode"), mode);
    CHECK_EQ(session_text(db, "SELECT @@SESSION.time_zone"), std::string("+05:00"));
    CHECK(!db.in_transaction());

    // The run whose copy failed: nothing applied, nothing recorded, no copy.
    copied = 0;
    schemata::DiffOptions options;
    options.allow_destructive = true;
    options.backup_schema     = s.name() + "_bk";
    const ExtraDatabase backup(admin, c, options.backup_schema);
    CHECK_THROWS_AS(schemata::ensure_schema(db, backup_model(), options), std::runtime_error);
    CHECK_EQ(copied, 1);
    CHECK(schema_has_column(db, s.name(), "bk_items", "extra"));
    CHECK(schemata::recorded_fingerprint(db).empty());
    CHECK(!schemata::schema_exists(db, options.backup_schema));
    CHECK_EQ(session_text(db, "SELECT @@SESSION.sql_mode"), mode);
    CHECK_EQ(session_text(db, "SELECT @@SESSION.time_zone"), std::string("+05:00"));
}

/// A row holding an ENUM's error value is written without strict mode, and
/// only the error values' own warnings are let through: one more fails the
/// copy, which leaves nothing.
inline void an_error_value_row_is_held_to_its_own_warnings(std::string_view p,
                                                           std::uint16_t    port,
                                                           const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("SET SESSION sql_mode = ''");
    db.execute("CREATE TABLE bk_a (id INT NOT NULL PRIMARY KEY)");
    db.execute("CREATE TABLE bk_b (id INT NOT NULL PRIMARY KEY, e ENUM('x') NOT NULL, "
               "v VARCHAR(8) NOT NULL)");
    db.execute("INSERT INTO bk_a VALUES (1)");
    CHECK(db.warning_count() == std::optional<std::int64_t>(0));
    db.execute("INSERT INTO bk_b VALUES (1, 'bogus', 'eight ch')");
    CHECK(db.warning_count() == std::optional<std::int64_t>(1));

    const ExtraDatabase copy(scratch_options(p, port, s), c, s.name() + "_w");
    auto                other = s.connect();
    // Once bk_a is copied, bk_b's copy is narrowed on another connection:
    // its one row's text no longer fits, which a lax insert truncates.
    const CopyHookGuard hook([&](std::string_view table) {
        if (table == "bk_a") {
            other->execute(std::format("ALTER TABLE {}.bk_b MODIFY v VARCHAR(2) NOT NULL",
                                       copy.name()));
        }
    });
    const auto refused = message_of<schemata::schema_error>(
        [&] { (void)schemata::copy_schema(db, s.name(), copy.name()); });
    CHECK(refused.find(std::format("'{}.bk_b'", s.name())) != std::string::npos);
    CHECK(refused.find("'e'") != std::string::npos);
    CHECK(refused.find("drew 2 warning(s) where the error values account for 1") !=
          std::string::npos);
    CHECK(!schemata::schema_exists(db, copy.name()));
}

/// A connection that sends everything through another, and keeps
/// `warning_count()`'s default: a driver of the MySQL family that reports no
/// count.
class CountlessConnection final : public schemata::driver::Connection {
public:
    explicit CountlessConnection(schemata::driver::Connection& inner) : inner_(&inner) {}
    ~CountlessConnection() override { clear_statement_cache(); }
    CountlessConnection(const CountlessConnection&)            = delete;
    CountlessConnection& operator=(const CountlessConnection&) = delete;

    [[nodiscard]] schemata::Dialect dialect() const noexcept override {
        return inner_->dialect();
    }
    [[nodiscard]] std::string server_version() const override {
        return inner_->server_version();
    }
    [[nodiscard]] std::unique_ptr<schemata::driver::Statement> prepare(
        std::string_view sql) override {
        return inner_->prepare(sql);
    }
    [[nodiscard]] std::size_t max_parameters() const override {
        return inner_->max_parameters();
    }
    void execute(std::string_view sql) override { inner_->execute(sql); }
    [[nodiscard]] std::int64_t affected_rows() const override {
        return inner_->affected_rows();
    }
    [[nodiscard]] std::int64_t last_insert_id() const override {
        return inner_->last_insert_id();
    }
    void savepoint(std::string_view name) override { inner_->savepoint(name); }
    void release_savepoint(std::string_view name) override { inner_->release_savepoint(name); }
    void rollback_to(std::string_view name) override { inner_->rollback_to(name); }
    [[nodiscard]] bool is_alive() override { return inner_->is_alive(); }

protected:
    void do_begin() override { inner_->begin(); }
    void do_commit() override { inner_->commit(); }
    void do_rollback() override { inner_->rollback(); }

private:
    schemata::driver::Connection* inner_;
};

/// A row holding an ENUM's error value cannot be copied through a driver that
/// reports no warning count: nothing would say the lax insert changed nothing
/// else. The copy fails, saying so, and leaves nothing.
inline void an_error_value_row_needs_a_warning_count(std::string_view p, std::uint16_t port,
                                                     const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("SET SESSION sql_mode = ''");
    db.execute("CREATE TABLE bk_n (id INT NOT NULL PRIMARY KEY, e ENUM('x') NOT NULL)");
    db.execute("INSERT INTO bk_n VALUES (1, 'x'), (2, 'bogus')");

    const ExtraDatabase copy(scratch_options(p, port, s), c, s.name() + "_n");
    const auto          refused = message_of<schemata::schema_error>([&] {
        CountlessConnection countless(db);
        (void)schemata::copy_schema(countless, s.name(), copy.name());
    });
    CHECK(refused.find(std::format("'{}.bk_n'", s.name())) != std::string::npos);
    CHECK(refused.find("reports no warning count") != std::string::npos);
    CHECK(!schemata::schema_exists(db, copy.name()));
    CHECK(!db.in_transaction());
}

/// The stamped copy's name is held to 64 characters, not 64 bytes: a schema
/// named in two-byte characters, 30 of them, takes a stamp that makes 50.
inline void a_stamped_backup_name_counts_characters(std::string_view p, std::uint16_t port,
                                                    const ConnectFn& c) {
    auto        s     = scratch(p, port, c);
    const auto  admin = scratch_options(p, port, s);
    std::string name(scratch_prefix);
    for (int i = 0; i < 16; ++i) {
        name += "\xC3\xA9";  // U+00E9, two bytes
    }
    const ExtraDatabase wide(admin, c, name);
    const auto          quoted = schemata::quote_identifier(name, s.db().dialect());
    s.db().execute(std::format("CREATE DATABASE {} CHARACTER SET utf8mb4", quoted));
    s.db().execute(std::format("CREATE TABLE {}.bk_items (id INT NOT NULL PRIMARY KEY, "
                               "name VARCHAR(32) NOT NULL, extra INT NULL)",
                               quoted));

    schemata::DiffOptions options;
    options.allow_destructive = true;
    options.backup            = true;
    options.schema            = name;
    const auto          result = schemata::ensure_schema(s.db(), backup_model(), options);
    const ExtraDatabase copy(admin, c, result.backup_schema);
    CHECK(result.backup_schema.starts_with(name + "__bk_"));
    CHECK_EQ(result.backup_schema.size(), name.size() + 20);
    CHECK(result.backup_schema.size() > 64);
    CHECK(schemata::schema_exists(s.db(), result.backup_schema));
    CHECK(schema_has_column(s.db(), result.backup_schema, "bk_items", "extra"));
    CHECK(!schema_has_column(s.db(), name, "bk_items", "extra"));
}

/// MariaDB's UUID orders by its own rules, not as its text sorts, and a
/// string bound against it compares by the same rules: a table keyed on one,
/// past a page, is read in pages in key order and copied whole. INET6
/// likewise.
inline void a_uuid_keyed_table_is_copied_in_pages(std::string_view p, std::uint16_t port,
                                                  const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE bk_uuid (k UUID NOT NULL PRIMARY KEY, n INT NOT NULL)");
    db.execute("INSERT INTO bk_uuid SELECT UUID(), seq FROM seq_1_to_1500");
    db.execute("INSERT INTO bk_uuid SELECT UUID_v4(), seq FROM seq_1_to_1500");
    db.execute("INSERT INTO bk_uuid SELECT UUID_v7(), seq FROM seq_1_to_1500");
    db.execute("CREATE TABLE bk_inet (k INET6 NOT NULL PRIMARY KEY)");
    db.execute("INSERT INTO bk_inet SELECT CONCAT('2001:db8::', HEX(seq)) FROM seq_1_to_2500");
    db.execute("INSERT INTO bk_inet SELECT CONCAT('10.0.', seq DIV 256, '.', seq MOD 256) "
               "FROM seq_1_to_2500");
    // The text order is not the key order, or this would prove nothing.
    CHECK(session_int(db, "SELECT COUNT(*) FROM (SELECT k, LEAD(k) OVER (ORDER BY k) AS nx "
                          "FROM bk_uuid) o WHERE nx IS NOT NULL AND "
                          "CAST(nx AS CHAR) < CAST(k AS CHAR)") > 0);

    // Each page the keyset read, by table.
    std::map<std::string, std::vector<std::size_t>> pages;
    const PageHookGuard hook([&](std::string_view table, std::size_t rows) {
        pages[std::string(table)].push_back(rows);
    });
    const ExtraDatabase copy(scratch_options(p, port, s), c, s.name() + "_uuid");
    const auto          result = schemata::copy_schema(db, s.name(), copy.name());
    CHECK(pages["bk_uuid"] == std::vector<std::size_t>({2000, 2000, 500}));
    CHECK(pages["bk_inet"] == std::vector<std::size_t>({2000, 2000, 1000}));
    CHECK_EQ(result.rows, std::int64_t{4500 + 5000});
    CHECK(table_rows(db, copy.name()) == table_rows(db, s.name()));
    for (const auto* table : {"bk_uuid", "bk_inet"}) {
        CHECK_EQ(session_int(db, std::format("SELECT COUNT(*) FROM {0}.{2} a JOIN {1}.{2} b "
                                             "USING (k)",
                                             s.name(), copy.name(), table)),
                 session_int(db, std::format("SELECT COUNT(*) FROM {}", table)));
    }
}

/// The copy reads one snapshot, and takes no lock on what it reads: rows
/// written on another connection once it has begun -- into a table already
/// copied and into one not yet read -- neither wait for it nor reach it.
inline void a_copy_reads_one_snapshot_and_blocks_no_writer(std::string_view p,
                                                           std::uint16_t    port,
                                                           const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE snap_a (id INT PRIMARY KEY, v INT) ENGINE=InnoDB");
    db.execute("CREATE TABLE snap_b (id INT PRIMARY KEY, v INT) ENGINE=InnoDB");
    db.execute("INSERT INTO snap_a VALUES (1, 10), (2, 20), (3, 30)");
    db.execute("INSERT INTO snap_b VALUES (1, 100), (2, 200)");

    auto writer = s.connect();
    // A second, not the default fifty: a write the copy's reads had locked
    // out would fail here, rather than pass once they were done.
    writer->execute("SET SESSION innodb_lock_wait_timeout = 1");
    bool wrote = false;
    const CopyHookGuard hook([&](std::string_view table) {
        if (table != "snap_a") {
            return;
        }
        // snap_a is copied, snap_b is not yet read.
        writer->execute("INSERT INTO snap_a VALUES (4, 40)");
        writer->execute("UPDATE snap_a SET v = 11 WHERE id = 1");
        writer->execute("DELETE FROM snap_a WHERE id = 3");
        writer->execute("INSERT INTO snap_b VALUES (3, 300)");
        writer->execute("UPDATE snap_b SET v = 101 WHERE id = 1");
        wrote = true;
    });

    const ExtraDatabase copy(scratch_options(p, port, s), c, s.name() + "_snap");
    (void)schemata::copy_schema(db, s.name(), copy.name());
    CHECK(wrote);

    const auto in = [&](const std::string& schema, std::string sql) {
        sql.replace(sql.find("{}"), 2, schema);
        return session_int(db, sql);
    };
    // The live tables have every write.
    CHECK_EQ(in(s.name(), "SELECT COUNT(*) FROM {}.snap_a"), std::int64_t{3});
    CHECK_EQ(in(s.name(), "SELECT COUNT(*) FROM {}.snap_b"), std::int64_t{3});
    // The copy has none: both tables as they were when it began, snap_b
    // included, though it was read after the writes committed.
    CHECK_EQ(in(copy.name(), "SELECT COUNT(*) FROM {}.snap_a"), std::int64_t{3});
    CHECK_EQ(in(copy.name(), "SELECT v FROM {}.snap_a WHERE id = 1"), std::int64_t{10});
    CHECK_EQ(in(copy.name(), "SELECT COUNT(*) FROM {}.snap_a WHERE id = 3"), std::int64_t{1});
    CHECK_EQ(in(copy.name(), "SELECT COUNT(*) FROM {}.snap_b"), std::int64_t{2});
    CHECK_EQ(in(copy.name(), "SELECT v FROM {}.snap_b WHERE id = 1"), std::int64_t{100});
}

/// The rules a model opts into reach ensure_schema() through DiffOptions and
/// verify_schema() through its own argument: refused before anything is read,
/// and the same model built without them.
inline void a_rule_the_model_opts_into_is_applied_by_ensure_and_verify(std::string_view p,
                                                                       std::uint16_t    port,
                                                                       const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    schemata::Model model;
    model.add<sample::Category>().add<sample::Item>();  // items.category_id has no index

    schemata::DiffOptions options;
    options.validation.foreign_keys_indexed = true;
    const auto refused = message_of<schemata::schema_error>(
        [&] { (void)schemata::ensure_schema(db, model, options); });
    CHECK(refused.find("table 'items': foreign key") != std::string::npos);
    CHECK(table_rows(db, s.name()).empty());

    schemata::ValidateOptions rule;
    rule.foreign_keys_indexed = true;
    CHECK_THROWS_AS((void)schemata::verify_schema(db, model, {}, {}, rule),
                    schemata::schema_error);

    (void)schemata::ensure_schema(db, model);
    CHECK(schemata::verify_schema(db, model).empty());
    CHECK_THROWS_AS((void)schemata::verify_schema(db, model, {}, {}, rule),
                    schemata::schema_error);
}

/// A CHECK redefined in the run that moves a column it names to another
/// collation goes ahead of the MODIFY, and the model's is added after it,
/// asked of the rows under the new collation: kept, the old rule was held to
/// the column through the move.
inline void a_check_redefined_as_its_column_moves_is_dropped_first(std::string_view p,
                                                                   std::uint16_t    port,
                                                                   const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    schemata::DiffOptions again;
    again.ignore_fingerprint = true;
    const auto coded         = [](std::string_view alias, std::string_view rule) {
        auto model = code_model(alias);
        auto table = model.tables().front();
        table.checks.push_back(schemata::TableCheck{"CK_cm_codes_known", std::string(rule)});
        schemata::Model out;
        out.add_table(std::move(table));
        for (const auto dialect : {schemata::Dialect::mysql, schemata::Dialect::mariadb}) {
            out.collation("ci", dialect,
                          dialect == schemata::Dialect::mysql ? "utf8mb4_0900_ai_ci"
                                                              : "utf8mb4_general_ci")
                .collation("bin", dialect, "utf8mb4_bin");
        }
        return out;
    };
    (void)schemata::ensure_schema(db, coded("ci", "code IN ('a', 'b')"));
    db.execute("INSERT INTO cm_codes (id, code) VALUES (1, 'a')");

    const auto moved = coded("bin", "code IN ('a', 'b', 'c')");
    const auto made  = schemata::ensure_schema(db, moved, again);
    const auto sent  = statements_of(made);
    if (sent.size() != 3 || sent[0] != check_dropped(db, "cm_codes", "CK_cm_codes_known") ||
        sent[1].find("MODIFY COLUMN `code`") == std::string::npos ||
        sent[2] != "ALTER TABLE `cm_codes` ADD CONSTRAINT `CK_cm_codes_known` CHECK (code IN "
                   "('a', 'b', 'c'))") {
        ::sch_test::fail(__FILE__, __LINE__, made.diff.report());
    }
    CHECK_EQ(column_collation(db, "cm_codes", "code"), std::string("utf8mb4_bin"));
    CHECK(schemata::verify_schema(db, moved).empty());
    CHECK_EQ(schemata::ensure_schema(db, moved, again).applied, std::size_t{0});
}

/// MariaDB. A table built before rc.12 holds a column's CHECK written beside
/// the column, which the server names after it and drops only by redefining
/// the column. Redefined by the model, it is replaced in one statement -- the
/// MODIFY that takes it off and the model's added as a constraint of its own
/// -- where it was kept beside the model's, holding every row to the old rule.
inline void a_column_level_check_from_before_rc12_is_replaced(std::string_view p,
                                                              std::uint16_t    port,
                                                              const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    schemata::DiffOptions again;
    again.ignore_fingerprint = true;
    db.execute("CREATE TABLE ck_tiers (id BIGINT NOT NULL PRIMARY KEY, tier INT NOT NULL "
               "CHECK (tier BETWEEN 1 AND 5))");
    db.execute("INSERT INTO ck_tiers (id, tier) VALUES (1, 5)");
    CHECK(tier_checks(db).starts_with("tier: "));

    const auto loose = tier_model("tier BETWEEN 1 AND 6", true);
    const auto made  = schemata::ensure_schema(db, loose, again);
    const auto sent  = statements_of(made);
    if (sent.size() != 1 ||
        !sent[0].starts_with("ALTER TABLE `ck_tiers` MODIFY COLUMN `tier` ") ||
        !sent[0].ends_with(
            ", ADD CONSTRAINT `CK_ck_tiers_tier` CHECK (tier BETWEEN 1 AND 6)")) {
        ::sch_test::fail(__FILE__, __LINE__, made.diff.report());
    }
    CHECK_EQ(tier_checks(db), std::string("CK_ck_tiers_tier: `tier` between 1 and 6\n"));
    CHECK_NOTHROW(db.execute("INSERT INTO ck_tiers (id, tier) VALUES (2, 6)"));
    CHECK_EQ(tier_rows(db), std::int64_t{2});
    CHECK(schemata::verify_schema(db, loose).empty());
    CHECK_EQ(schemata::ensure_schema(db, loose, again).applied, std::size_t{0});
}

// ---------------------------------------------------------------------------
// Column order (SCH-0034): the model's declaration order is the order wanted.
// ---------------------------------------------------------------------------

/// `co_people` with its columns in `order`: `id` its key, `parent_id` a key
/// into `co_parent`, `name` indexed, `rank` checked, and any other name a
/// nullable INT. `co_parent` comes with it.
inline schemata::Model ordered_people(const std::vector<std::string>& order) {
    schemata::Table parent;
    parent.name = "co_parent";
    schemata::Column parent_id;
    parent_id.name        = "id";
    parent_id.type        = schemata::ColumnType::int64;
    parent_id.primary_key = true;
    parent.columns.push_back(parent_id);

    schemata::Table people;
    people.name = "co_people";
    for (const auto& name : order) {
        schemata::Column column;
        column.name     = name;
        column.type     = schemata::ColumnType::int32;
        column.nullable = true;
        if (name == "id") {
            column.type        = schemata::ColumnType::int64;
            column.nullable    = false;
            column.primary_key = true;
        } else if (name == "parent_id") {
            column.type = schemata::ColumnType::int64;
        } else if (name == "name") {
            column.type       = schemata::ColumnType::text;
            column.max_length = 40;
        } else if (name == "rank") {
            column.check = "`rank` >= 0";
        }
        people.columns.push_back(column);
    }
    people.indexes.push_back(schemata::Index{"ix_co_people_name", {"name"}, false});
    schemata::ForeignKey fk;
    fk.name               = "fk_co_people_parent";
    fk.columns            = {"parent_id"};
    fk.referenced_table   = "co_parent";
    fk.referenced_columns = {"id"};
    people.foreign_keys.push_back(fk);

    schemata::Model model;
    model.add_table(std::move(parent));
    model.add_table(std::move(people));
    return model;
}

/// `table`'s columns as the server orders them, comma-separated.
inline std::string live_order(schemata::driver::Connection& db, std::string_view table) {
    auto stmt = db.prepare(std::format(
        "SELECT COLUMN_NAME FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() "
        "AND TABLE_NAME = '{}' ORDER BY ORDINAL_POSITION",
        table));
    std::string out;
    while (stmt->step()) {
        out += (out.empty() ? "" : ",") + stmt->get_string(0);
    }
    return out;
}

/// Run each statement of `diff` at `ALGORITHM=INSTANT`, which the server
/// refuses (1845, 1846) for anything it could only do by copying the table.
inline void apply_instantly(schemata::driver::Connection& db,
                            const schemata::SchemaDiff&   diff) {
    for (const auto& statement : diff.statements()) {
        db.execute(statement.find("ALGORITHM=") == std::string::npos
                       ? statement + ", ALGORITHM=INSTANT"
                       : statement);
    }
}

/// A column the model adds between two others lands there -- `AFTER` the one
/// before it, or `FIRST` -- and the server does it without copying the table,
/// on a table with a secondary index, a foreign key and a CHECK.
inline void a_new_column_is_added_at_its_model_place(std::string_view p, std::uint16_t port,
                                                     const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    (void)schemata::ensure_schema(db, ordered_people({"id", "parent_id", "name", "rank"}));
    db.execute("INSERT INTO co_parent (id) VALUES (1)");
    db.execute("INSERT INTO co_people (id, parent_id, name, `rank`) VALUES (1, 1, 'a', 2)");

    const auto wanted = ordered_people({"lead", "id", "parent_id", "name", "email", "rank"});
    const auto diff   = schemata::diff_schema(wanted, schemata::read_schema(db), db.dialect());
    const auto sent   = diff.statements();
    if (sent.size() != 2 ||
        !sent[0].starts_with("ALTER TABLE `co_people` ADD COLUMN `lead` ") ||
        !sent[0].ends_with(" FIRST") ||
        !sent[1].starts_with("ALTER TABLE `co_people` ADD COLUMN `email` ") ||
        !sent[1].ends_with(" AFTER `name`") || !diff.notices.empty()) {
        ::sch_test::fail(__FILE__, __LINE__, diff.report());
    }
    apply_instantly(db, diff);
    CHECK_EQ(live_order(db, "co_people"), std::string("lead,id,parent_id,name,email,rank"));
    CHECK_EQ(tier_rows(db, "co_people"), std::int64_t{1});

    const auto verified = schemata::verify_schema(db, wanted);
    CHECK(verified.empty());
    CHECK(verified.notices.empty());
    schemata::DiffOptions again;
    again.ignore_fingerprint = true;
    CHECK_EQ(schemata::ensure_schema(db, wanted, again).applied, std::size_t{0});
}

/// A table holding a generated column. MySQL adds the new column in place.
/// MariaDB would copy the table to put it anywhere but last, or to move it past
/// the virtual column (1846), so there it goes last and its place is a notice.
/// Either way the table is not copied.
inline void a_new_column_beside_a_generated_one_lands_in_place(std::string_view p,
                                                               std::uint16_t    port,
                                                               const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE co_gen (id BIGINT NOT NULL PRIMARY KEY, a INT NULL, "
               "g INT AS (a + 1) VIRTUAL, b INT NULL)");
    db.execute("INSERT INTO co_gen (id, a, b) VALUES (1, 1, 2)");

    schemata::Table table;
    table.name = "co_gen";
    for (const std::string_view name : {"id", "a", "n", "b"}) {
        schemata::Column column;
        column.name     = std::string(name);
        column.type     = schemata::ColumnType::int32;
        column.nullable = true;
        if (name == "id") {
            column.type        = schemata::ColumnType::int64;
            column.nullable    = false;
            column.primary_key = true;
        }
        table.columns.push_back(column);
    }
    schemata::Model model;
    model.add_table(std::move(table));

    const bool maria = db.dialect() == schemata::Dialect::mariadb;
    const auto diff  = schemata::diff_schema(model, schemata::read_schema(db), db.dialect());
    apply_instantly(db, diff);
    const auto order = live_order(db, "co_gen");
    if (order != (maria ? "id,a,g,b,n" : "id,a,n,g,b") ||
        diff.notices.size() != (maria ? 1U : 0U)) {
        ::sch_test::fail(__FILE__, __LINE__, order + "\n" + diff.report());
    }
    const auto verified = schemata::verify_schema(db, model);
    CHECK(verified.empty());
    CHECK_EQ(verified.notices.size(), maria ? std::size_t{1} : std::size_t{0});
    schemata::DiffOptions again;
    again.ignore_fingerprint = true;
    CHECK_EQ(schemata::ensure_schema(db, model, again).applied, std::size_t{0});
}

/// A table whose columns sit in another order than the model's -- the order
/// a release before rc.18 left behind, with a later column last. Never drift:
/// `verify_schema()` passes with a notice, and nothing is destructive. MariaDB
/// moves it in place unasked; MySQL, which would rebuild the table, only with
/// `reorder_columns`. Either way the rows stay, and a rerun does nothing.
inline void a_column_out_of_model_order_is_a_notice(std::string_view p, std::uint16_t port,
                                                    const ConnectFn& c) {
    auto       s      = scratch(p, port, c);
    auto&      db     = s.db();
    const bool maria  = db.dialect() == schemata::Dialect::mariadb;
    const auto wanted = ordered_people({"id", "parent_id", "name", "email", "rank"});

    // As rc.17 built it: the model's first columns, then `email` added last.
    (void)schemata::ensure_schema(db, ordered_people({"id", "parent_id", "name", "rank"}));
    db.execute("ALTER TABLE co_people ADD COLUMN email INT NULL");
    db.execute("INSERT INTO co_parent (id) VALUES (1)");
    db.execute("INSERT INTO co_people (id, parent_id, name, `rank`, email) "
               "VALUES (1, 1, 'a', 2, 7)");

    const auto drift = schemata::verify_schema(db, wanted);
    if (!drift.empty() || drift.has_destructive() || drift.notices.size() != 1 ||
        drift.notices[0].find("'email'") == std::string::npos) {
        ::sch_test::fail(__FILE__, __LINE__, drift.report());
    }

    // Unasked: MariaDB moves it at ALGORITHM=INSTANT, MySQL leaves a notice.
    const auto made = schemata::ensure_schema(db, wanted);
    if (maria) {
        const auto sent = statements_of(made);
        if (sent.size() != 1 ||
            !sent[0].starts_with("ALTER TABLE `co_people` MODIFY COLUMN `email` ") ||
            !sent[0].ends_with(" AFTER `name`, ALGORITHM=INSTANT") ||
            !made.diff.notices.empty()) {
            ::sch_test::fail(__FILE__, __LINE__, made.diff.report());
        }
        CHECK_EQ(live_order(db, "co_people"), std::string("id,parent_id,name,email,rank"));
    } else {
        if (made.applied != 0 || made.diff.notices.size() != 1) {
            ::sch_test::fail(__FILE__, __LINE__, made.diff.report());
        }
        CHECK_EQ(live_order(db, "co_people"), std::string("id,parent_id,name,rank,email"));
        // The fingerprint is recorded: the next start reads nothing.
        CHECK(schemata::ensure_schema(db, wanted).skipped_by_fingerprint);

        // Asked: the table is rebuilt with the column in place, though the
        // fingerprint matches.
        schemata::DiffOptions reorder;
        reorder.reorder_columns = true;
        const auto moved = schemata::ensure_schema(db, wanted, reorder);
        const auto sent  = statements_of(moved);
        if (sent.size() != 1 ||
            !sent[0].starts_with("ALTER TABLE `co_people` MODIFY COLUMN `email` int ") ||
            !sent[0].ends_with(" AFTER `name`") ||
            sent[0].find("ALGORITHM") != std::string::npos || moved.diff.has_destructive()) {
            ::sch_test::fail(__FILE__, __LINE__, moved.diff.report());
        }
        CHECK_EQ(live_order(db, "co_people"), std::string("id,parent_id,name,email,rank"));
        CHECK_EQ(schemata::ensure_schema(db, wanted, reorder).applied, std::size_t{0});
    }

    auto stmt = db.prepare("SELECT email FROM co_people WHERE id = 1");
    CHECK(stmt->step());
    CHECK_EQ(stmt->get_int64(0), std::int64_t{7});
    const auto clean = schemata::verify_schema(db, wanted);
    CHECK(clean.empty());
    CHECK(clean.notices.empty());
    schemata::DiffOptions again;
    again.ignore_fingerprint = true;
    CHECK_EQ(schemata::ensure_schema(db, wanted, again).applied, std::size_t{0});
}

/// A move MariaDB will not make in place -- on an Aria table, which has no
/// INSTANT at all (1845) -- leaves the columns where they are, says why in a
/// notice, and fails nothing. MySQL never tries one unasked.
inline void a_move_the_server_will_not_make_in_place_is_a_notice(std::string_view p,
                                                                 std::uint16_t    port,
                                                                 const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    if (db.dialect() == schemata::Dialect::mariadb) {
        db.execute("CREATE TABLE co_aria (id BIGINT NOT NULL PRIMARY KEY, b INT NULL, "
                   "a INT NULL) ENGINE=Aria");
    } else {
        db.execute("CREATE TABLE co_aria (id BIGINT NOT NULL PRIMARY KEY, b INT NULL, "
                   "a INT NULL) ENGINE=MyISAM");
    }
    schemata::Table table;
    table.name = "co_aria";
    for (const std::string_view name : {"id", "a", "b"}) {
        schemata::Column column;
        column.name     = std::string(name);
        column.type     = schemata::ColumnType::int32;
        column.nullable = true;
        if (name == "id") {
            column.type        = schemata::ColumnType::int64;
            column.nullable    = false;
            column.primary_key = true;
        }
        table.columns.push_back(column);
    }
    schemata::Model model;
    model.add_table(std::move(table));

    const auto made = schemata::ensure_schema(db, model);
    if (made.applied != 0 || !made.diff.empty() || made.diff.notices.size() != 1 ||
        (db.dialect() == schemata::Dialect::mariadb &&
         made.diff.notices[0].find("refused") == std::string::npos)) {
        ::sch_test::fail(__FILE__, __LINE__, made.diff.report());
    }
    CHECK_EQ(live_order(db, "co_aria"), std::string("id,b,a"));
    const auto verified = schemata::verify_schema(db, model);
    CHECK(verified.empty());
    CHECK_EQ(verified.notices.size(), std::size_t{1});
}

/// A move changes the column's place and nothing else: a default the model does
/// not declare, a COMMENT and INVISIBLE -- none of which the differ compares --
/// are kept, as the live table has them. MariaDB moves unasked; MySQL with
/// `reorder_columns`.
inline void a_moved_column_keeps_what_the_model_does_not_say(std::string_view p,
                                                             std::uint16_t    port,
                                                             const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute("CREATE TABLE co_kept (b INT NULL DEFAULT 9 COMMENT 'kept by the DBA' "
               "INVISIBLE, id BIGINT NOT NULL PRIMARY KEY, a INT NULL)");
    db.execute("INSERT INTO co_kept (id, b, a) VALUES (1, 4, 3)");

    schemata::Table table;
    table.name = "co_kept";
    for (const std::string_view name : {"id", "a", "b"}) {
        schemata::Column column;
        column.name     = std::string(name);
        column.type     = schemata::ColumnType::int32;
        column.nullable = true;
        if (name == "id") {
            column.type        = schemata::ColumnType::int64;
            column.nullable    = false;
            column.primary_key = true;
        }
        table.columns.push_back(column);
    }
    schemata::Model model;
    model.add_table(std::move(table));

    schemata::DiffOptions options;
    options.reorder_columns = db.dialect() == schemata::Dialect::mysql;
    const auto made = schemata::ensure_schema(db, model, options);
    if (made.applied != 1 || live_order(db, "co_kept") != "id,a,b") {
        ::sch_test::fail(__FILE__, __LINE__, live_order(db, "co_kept") + "\n" +
                                                 made.diff.report());
    }
    auto stmt = db.prepare(
        "SELECT COLUMN_DEFAULT, COLUMN_COMMENT, EXTRA FROM information_schema.COLUMNS "
        "WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'co_kept' AND COLUMN_NAME = 'b'");
    CHECK(stmt->step());
    CHECK_EQ(stmt->get_string(0), std::string("9"));
    CHECK_EQ(stmt->get_string(1), std::string("kept by the DBA"));
    CHECK(stmt->get_string(2).find("INVISIBLE") != std::string::npos);
    auto row = db.prepare("SELECT b FROM co_kept WHERE id = 1");
    CHECK(row->step());
    CHECK_EQ(row->get_int64(0), std::int64_t{4});
}

/// The column's default and COMMENT, as hex, so a byte that changed shows.
inline std::string kept_bytes(schemata::driver::Connection& db) {
    auto stmt = db.prepare(
        "SELECT HEX(COLUMN_DEFAULT), HEX(COLUMN_COMMENT) FROM information_schema.COLUMNS "
        "WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'co_esc' AND COLUMN_NAME = 'b'");
    return stmt->step() ? stmt->get_string(0) + "/" + stmt->get_string(1) : std::string{};
}

/// `SHOW CREATE TABLE` prints a newline, a quote and a backslash with backslash
/// escapes whatever the session's `sql_mode`. A move carried from it under
/// NO_BACKSLASH_ESCAPES is run with the escapes read, so the default and the
/// COMMENT come through byte for byte.
inline void a_moved_column_keeps_its_escapes_under_no_backslash_escapes(
    std::string_view p, std::uint16_t port, const ConnectFn& c) {
    auto  s  = scratch(p, port, c);
    auto& db = s.db();
    db.execute(R"(CREATE TABLE co_esc (b VARCHAR(40) NULL DEFAULT 'a\nb''c\\d' )"
               R"(COMMENT 'x\ny''z\\w', id BIGINT NOT NULL PRIMARY KEY, a INT NULL))");
    const auto before = kept_bytes(db);
    CHECK(before.find("0A") != std::string::npos);
    db.execute("SET SESSION sql_mode = CONCAT_WS(',', NULLIF(@@SESSION.sql_mode, ''), "
               "'NO_BACKSLASH_ESCAPES')");

    schemata::Table table;
    table.name = "co_esc";
    for (const std::string_view name : {"id", "a", "b"}) {
        schemata::Column column;
        column.name     = std::string(name);
        column.type     = schemata::ColumnType::int32;
        column.nullable = true;
        if (name == "id") {
            column.type        = schemata::ColumnType::int64;
            column.nullable    = false;
            column.primary_key = true;
        } else if (name == "b") {
            column.type       = schemata::ColumnType::text;
            column.max_length = 40;
        }
        table.columns.push_back(column);
    }
    schemata::Model model;
    model.add_table(std::move(table));

    schemata::DiffOptions options;
    options.reorder_columns = db.dialect() == schemata::Dialect::mysql;
    const auto made = schemata::ensure_schema(db, model, options);
    if (made.applied != 1 || live_order(db, "co_esc") != "id,a,b") {
        ::sch_test::fail(__FILE__, __LINE__, live_order(db, "co_esc") + "\n" +
                                                 made.diff.report());
    }
    CHECK_EQ(kept_bytes(db), before);
    auto mode = db.prepare("SELECT @@SESSION.sql_mode");
    CHECK(mode->step());
    CHECK(mode->get_string(0).find("NO_BACKSLASH_ESCAPES") != std::string::npos);
}

} // namespace sch_test::mysql_family
