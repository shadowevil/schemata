#include "harness.h"

#include <algorithm>
#include <atomic>
#include <chrono>

#include <schemata/scaffold/emit.h>
#include <schemata/schema/manage.h>
#include <schemata/schema/snapshot.h>
#include <schemata/sqlite.h>
#include <schemata/query/query.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

using namespace schemata;

namespace {

/// A private in-memory database, fresh per test.
std::unique_ptr<driver::Connection> memory_db() {
    return sqlite(":memory:");
}

std::vector<std::byte> bytes_of(std::initializer_list<int> values) {
    std::vector<std::byte> out;
    out.reserve(values.size());
    for (const int v : values) {
        out.push_back(static_cast<std::byte>(v));
    }
    return out;
}

} // namespace

// ---------------------------------------------------------------------------
// Connection
// ---------------------------------------------------------------------------

TEST(sqlite, connects_in_memory) {
    auto db = memory_db();
    CHECK(db->dialect() == Dialect::sqlite);
    CHECK(!db->server_version().empty());
    CHECK(db->is_alive());
}

TEST(sqlite, foreign_keys_are_enforced) {
    // SQLite leaves foreign keys off by default, which silently turns every
    // declared relationship into documentation. The driver enables them.
    auto db = memory_db();
    db->execute("CREATE TABLE parent (id INTEGER PRIMARY KEY)");
    db->execute("CREATE TABLE child (id INTEGER PRIMARY KEY, "
                "parent_id INTEGER REFERENCES parent(id))");

    CHECK_THROWS_AS(db->execute("INSERT INTO child (id, parent_id) VALUES (1, 999)"),
                    foreign_key_violation);
}

TEST(sqlite, opening_an_unwritable_path_raises_connection_error) {
    SqliteOptions options;
    options.path = "/nonexistent-directory-xyz/db.sqlite";
    CHECK_THROWS_AS(sqlite(options), connection_error);
}

// The same SQLITE_CANTOPEN on a statement is that statement's failure: the
// connection is there to run the next one, and reconnecting would not help.
TEST(sqlite, a_statement_that_cannot_open_a_file_is_not_a_connection_error) {
    auto db   = sqlite(":memory:");
    int  code = 0;
    try {
        db->execute("ATTACH DATABASE '/nonexistent-directory-xyz/db.sqlite' AS elsewhere");
    } catch (const connection_error&) {
        code = -1;
    } catch (const query_error& e) {
        code = e.native_code();
    }
    CHECK_EQ(code & 0xFF, 14);  // SQLITE_CANTOPEN, in any extended form
    auto stmt = db->prepare("SELECT 1");
    CHECK(stmt->step());
}

// A file that is no database is refused at open in every mode. Only the WAL
// switch read the header, so read-only or with wal = false the file opened and
// the first statement raised SQLITE_NOTADB as its own query_error.
TEST(sqlite, a_file_that_is_no_database_is_refused_at_open_in_every_mode) {
    const auto path = std::filesystem::temp_directory_path() /
                      std::format("schemata_notadb_{}.db", std::chrono::steady_clock::now()
                                                               .time_since_epoch()
                                                               .count());
    {
        std::ofstream out(path, std::ios::binary);
        for (int i = 0; i < 64; ++i) {
            out << "this is not a SQLite database, only text in its place. ";
        }
    }

    const auto refused_at_open = [&](bool read_only, bool wal) {
        SqliteOptions options;
        options.path      = path.string();
        options.read_only = read_only;
        options.wal       = wal;
        int code          = 0;
        try {
            (void)sqlite(options);
        } catch (const connection_error& e) {
            code = e.native_code();
        } catch (const database_error&) {
            code = -1;
        }
        return code & 0xFF;
    };
    CHECK_EQ(refused_at_open(true, true), 26);  // SQLITE_NOTADB
    CHECK_EQ(refused_at_open(false, false), 26);
    CHECK_EQ(refused_at_open(true, false), 26);
    CHECK_EQ(refused_at_open(false, true), 26);

    std::error_code ec;
    std::filesystem::remove(path, ec);
}

// ---------------------------------------------------------------------------
// Binding and reading
// ---------------------------------------------------------------------------

TEST(sqlite, round_trips_every_scalar_type) {
    auto db = memory_db();
    db->execute("CREATE TABLE t (i INTEGER, d REAL, s TEXT, b BLOB, f INTEGER)");

    auto ins = db->prepare("INSERT INTO t (i, d, s, b, f) VALUES (?, ?, ?, ?, ?)");
    CHECK_EQ(ins->parameter_count(), 5);

    const auto blob = bytes_of({0x00, 0x01, 0xFE, 0xFF});

    ins->bind(0, std::int64_t{-9007199254740993LL});  // beyond double precision
    ins->bind(1, 3.5);
    ins->bind(2, std::string_view{"hello"});
    ins->bind(3, std::span<const std::byte>{blob});
    ins->bind(4, true);
    CHECK(!ins->step());

    auto sel = db->prepare("SELECT i, d, s, b, f FROM t");
    CHECK(sel->step());
    CHECK_EQ(sel->get_int64(0), std::int64_t{-9007199254740993LL});
    CHECK_EQ(sel->get_double(1), 3.5);
    CHECK_EQ(sel->get_string(2), std::string("hello"));
    CHECK_EQ(sel->get_blob(3), blob);
    CHECK_EQ(sel->get_bool(4), true);
    CHECK(!sel->step());
}

TEST(sqlite, distinguishes_null_from_empty) {
    auto db = memory_db();
    db->execute("CREATE TABLE t (a TEXT, b TEXT)");

    auto ins = db->prepare("INSERT INTO t (a, b) VALUES (?, ?)");
    ins->bind_null(0);
    ins->bind(1, std::string_view{""});
    CHECK(!ins->step());

    auto sel = db->prepare("SELECT a, b FROM t");
    CHECK(sel->step());
    CHECK(sel->is_null(0));
    CHECK(!sel->is_null(1));
    CHECK_EQ(sel->get_string(1), std::string(""));
}

TEST(sqlite, preserves_embedded_nul_in_text) {
    // Reading with strlen rather than column_bytes would truncate here.
    using namespace std::string_view_literals;
    auto db = memory_db();
    db->execute("CREATE TABLE t (s TEXT)");

    auto ins = db->prepare("INSERT INTO t (s) VALUES (?)");
    ins->bind(0, "a\0b"sv);
    CHECK(!ins->step());

    auto sel = db->prepare("SELECT s FROM t");
    CHECK(sel->step());
    CHECK_EQ(sel->get_string(0).size(), std::size_t{3});
    CHECK_EQ(sel->get_string(0), std::string("a\0b", 3));
}

TEST(sqlite, handles_zero_length_blob) {
    // sqlite3_column_blob returns nullptr for an empty blob, which must not
    // be confused with NULL.
    auto db = memory_db();
    db->execute("CREATE TABLE t (b BLOB)");

    auto ins = db->prepare("INSERT INTO t (b) VALUES (?)");
    ins->bind(0, std::span<const std::byte>{});
    CHECK(!ins->step());

    auto sel = db->prepare("SELECT b FROM t");
    CHECK(sel->step());
    CHECK(!sel->is_null(0));
    CHECK(sel->get_blob(0).empty());
}

TEST(sqlite, parameter_indices_are_zero_based) {
    // SQLite numbers parameters from one; the driver normalises that away.
    // Binding index 0 must fill the first placeholder.
    auto db  = memory_db();
    auto stmt = db->prepare("SELECT ?, ?");
    stmt->bind(0, std::string_view{"first"});
    stmt->bind(1, std::string_view{"second"});
    CHECK(stmt->step());
    CHECK_EQ(stmt->get_string(0), std::string("first"));
    CHECK_EQ(stmt->get_string(1), std::string("second"));
}

TEST(sqlite, a_parameter_index_out_of_range_is_a_programmer_error) {
    // D11 keeps programmer errors apart from database faults, and the
    // distinction is load-bearing: recorded_fingerprint() catches
    // database_error to mean "no meta table yet", so a bind bug reported as
    // one would be swallowed and re-read the whole schema every startup.
    auto db   = memory_db();
    auto stmt = db->prepare("SELECT ?");
    CHECK_THROWS_AS(stmt->bind(4, std::int64_t{1}), std::invalid_argument);
}

TEST(sqlite, prepare_refuses_a_script) {
    // sqlite3_prepare_v2 compiles the first statement and hands back the
    // rest. Running part of what was asked for and reporting success is
    // worse than refusing.
    auto db = memory_db();
    CHECK_THROWS_AS(db->prepare("SELECT 1; SELECT 2"), std::invalid_argument);

    // A single statement with a trailing semicolon is still one statement.
    CHECK_NOTHROW(db->prepare("SELECT 1;"));
}

TEST(sqlite, reports_column_names) {
    auto db   = memory_db();
    auto stmt = db->prepare("SELECT 1 AS alpha, 2 AS beta");
    CHECK_EQ(stmt->column_count(), 2);
    CHECK_EQ(stmt->column_name(0), std::string("alpha"));
    CHECK_EQ(stmt->column_name(1), std::string("beta"));
}

TEST(sqlite, reset_allows_reexecution) {
    auto db = memory_db();
    db->execute("CREATE TABLE t (v INTEGER)");

    auto ins = db->prepare("INSERT INTO t (v) VALUES (?)");
    for (std::int64_t i = 1; i <= 3; ++i) {
        ins->bind(0, i);
        CHECK(!ins->step());
        ins->reset();
    }

    auto sel = db->prepare("SELECT COUNT(*), SUM(v) FROM t");
    CHECK(sel->step());
    CHECK_EQ(sel->get_int64(0), std::int64_t{3});
    CHECK_EQ(sel->get_int64(1), std::int64_t{6});
}

TEST(sqlite, iterates_multiple_rows) {
    auto db = memory_db();
    db->execute("CREATE TABLE t (v INTEGER)");
    db->execute("INSERT INTO t (v) VALUES (1), (2), (3)");

    auto         sel   = db->prepare("SELECT v FROM t ORDER BY v");
    std::int64_t total = 0;
    int          rows  = 0;
    while (sel->step()) {
        total += sel->get_int64(0);
        ++rows;
    }
    CHECK_EQ(rows, 3);
    CHECK_EQ(total, std::int64_t{6});
}

// ---------------------------------------------------------------------------
// Row counts and identity
// ---------------------------------------------------------------------------

TEST(sqlite, reports_affected_rows_and_last_insert_id) {
    auto db = memory_db();
    db->execute("CREATE TABLE t (id INTEGER PRIMARY KEY AUTOINCREMENT, v INTEGER)");

    db->execute("INSERT INTO t (v) VALUES (10)");
    CHECK_EQ(db->last_insert_id(), std::int64_t{1});
    CHECK_EQ(db->affected_rows(), std::int64_t{1});

    db->execute("INSERT INTO t (v) VALUES (20), (30)");
    CHECK_EQ(db->last_insert_id(), std::int64_t{3});
    CHECK_EQ(db->affected_rows(), std::int64_t{2});

    db->execute("UPDATE t SET v = v + 1");
    CHECK_EQ(db->affected_rows(), std::int64_t{3});
}

// sqlite3_last_insert_rowid(): the rowid of the last row inserted into a rowid
// table, which an explicit INTEGER PRIMARY KEY is, and which a table keyed on
// anything else still has. A WITHOUT ROWID table and a statement that
// inserts nothing leave it where it was.
TEST(sqlite, last_insert_id_after_an_explicit_key_or_no_integer_key) {
    auto db = memory_db();
    db->execute("CREATE TABLE lid_auto (id INTEGER PRIMARY KEY AUTOINCREMENT, v INTEGER)");
    db->execute("CREATE TABLE lid_text (code TEXT PRIMARY KEY, v INTEGER)");
    db->execute("CREATE TABLE lid_bare (code TEXT PRIMARY KEY, v INTEGER) WITHOUT ROWID");

    db->execute("INSERT INTO lid_auto (id, v) VALUES (50, 1)");
    CHECK_EQ(db->last_insert_id(), std::int64_t{50});
    db->execute("INSERT INTO lid_auto (v) VALUES (2)");
    CHECK_EQ(db->last_insert_id(), std::int64_t{51});

    db->execute("INSERT INTO lid_text (code, v) VALUES ('a', 1)");
    CHECK_EQ(db->last_insert_id(), std::int64_t{1});

    db->execute("INSERT INTO lid_bare (code, v) VALUES ('a', 1)");
    CHECK_EQ(db->last_insert_id(), std::int64_t{1});
    db->execute("UPDATE lid_auto SET v = 3");
    CHECK_EQ(db->last_insert_id(), std::int64_t{1});
}

// ---------------------------------------------------------------------------
// Errors
// ---------------------------------------------------------------------------

TEST(sqlite, maps_unique_violation) {
    auto db = memory_db();
    db->execute("CREATE TABLE t (v INTEGER UNIQUE)");
    db->execute("INSERT INTO t (v) VALUES (1)");
    CHECK_THROWS_AS(db->execute("INSERT INTO t (v) VALUES (1)"), unique_violation);
}

TEST(sqlite, maps_primary_key_violation_as_unique) {
    auto db = memory_db();
    db->execute("CREATE TABLE t (id INTEGER PRIMARY KEY, v INTEGER) WITHOUT ROWID");
    db->execute("INSERT INTO t (id, v) VALUES (1, 1)");
    CHECK_THROWS_AS(db->execute("INSERT INTO t (id, v) VALUES (1, 2)"), unique_violation);
}

TEST(sqlite, maps_not_null_violation) {
    auto db = memory_db();
    db->execute("CREATE TABLE t (v INTEGER NOT NULL)");
    CHECK_THROWS_AS(db->execute("INSERT INTO t (v) VALUES (NULL)"), not_null_violation);
}

TEST(sqlite, maps_check_violation) {
    auto db = memory_db();
    db->execute("CREATE TABLE t (v INTEGER CHECK (v > 0))");
    CHECK_THROWS_AS(db->execute("INSERT INTO t (v) VALUES (0)"), check_violation);
}

TEST(sqlite, maps_syntax_error_as_query_error) {
    auto db = memory_db();
    CHECK_THROWS_AS(db->prepare("SELECT FROM WHERE"), query_error);
}

TEST(sqlite, maps_missing_table_as_query_error) {
    auto db = memory_db();
    CHECK_THROWS_AS(db->prepare("SELECT * FROM no_such_table"), query_error);
}

TEST(sqlite, error_carries_dialect_and_native_code) {
    auto db = memory_db();
    db->execute("CREATE TABLE t (v INTEGER UNIQUE)");
    db->execute("INSERT INTO t (v) VALUES (1)");
    try {
        db->execute("INSERT INTO t (v) VALUES (1)");
        CHECK(false);
    } catch (const database_error& e) {
        CHECK(e.dialect() == Dialect::sqlite);
        CHECK(e.native_code() != 0);
        // SQLite has no SQLSTATE.
        CHECK(e.sqlstate().empty());
    }
}

// ---------------------------------------------------------------------------
// Transactions
// ---------------------------------------------------------------------------

TEST(sqlite, commit_persists) {
    auto db = memory_db();
    db->execute("CREATE TABLE t (v INTEGER)");

    db->begin();
    db->execute("INSERT INTO t (v) VALUES (1)");
    db->commit();

    auto sel = db->prepare("SELECT COUNT(*) FROM t");
    CHECK(sel->step());
    CHECK_EQ(sel->get_int64(0), std::int64_t{1});
}

TEST(sqlite, rollback_discards) {
    auto db = memory_db();
    db->execute("CREATE TABLE t (v INTEGER)");

    db->begin();
    db->execute("INSERT INTO t (v) VALUES (1)");
    db->rollback();

    auto sel = db->prepare("SELECT COUNT(*) FROM t");
    CHECK(sel->step());
    CHECK_EQ(sel->get_int64(0), std::int64_t{0});
}

TEST(sqlite, savepoints_nest) {
    auto db = memory_db();
    db->execute("CREATE TABLE t (v INTEGER)");

    db->begin();
    db->execute("INSERT INTO t (v) VALUES (1)");

    db->savepoint("sp1");
    db->execute("INSERT INTO t (v) VALUES (2)");
    db->rollback_to("sp1");
    db->release_savepoint("sp1");

    db->commit();

    // The inner insert is gone; the outer one survives.
    auto sel = db->prepare("SELECT COUNT(*) FROM t");
    CHECK(sel->step());
    CHECK_EQ(sel->get_int64(0), std::int64_t{1});
}

TEST(sqlite, savepoint_release_keeps_work) {
    auto db = memory_db();
    db->execute("CREATE TABLE t (v INTEGER)");

    db->begin();
    db->savepoint("sp1");
    db->execute("INSERT INTO t (v) VALUES (1)");
    db->release_savepoint("sp1");
    db->commit();

    auto sel = db->prepare("SELECT COUNT(*) FROM t");
    CHECK(sel->step());
    CHECK_EQ(sel->get_int64(0), std::int64_t{1});
}

TEST(sqlite, a_savepoint_name_no_identifier_can_be_is_refused_unsent) {
    auto db = memory_db();
    db->execute("CREATE TABLE t (v INTEGER)");
    const std::string nul("s\0p", 3);

    // Outside a transaction, where a SAVEPOINT sent would have opened one and
    // the BEGIN below would fail.
    CHECK_THROWS_AS(db->savepoint(""), schemata::query_build_error);
    CHECK_THROWS_AS(db->savepoint(nul), schemata::query_build_error);

    db->begin();
    db->execute("INSERT INTO t (v) VALUES (1)");
    db->savepoint("sp");
    db->execute("INSERT INTO t (v) VALUES (2)");
    CHECK_THROWS_AS(db->rollback_to(""), schemata::query_build_error);
    CHECK_THROWS_AS(db->rollback_to(nul), schemata::query_build_error);
    CHECK_THROWS_AS(db->release_savepoint(""), schemata::query_build_error);
    CHECK_THROWS_AS(db->release_savepoint(nul), schemata::query_build_error);
    db->release_savepoint("sp");
    db->commit();

    auto sel = db->prepare("SELECT COUNT(*) FROM t");
    CHECK(sel->step());
    CHECK_EQ(sel->get_int64(0), std::int64_t{2});

    // ensure_database() is refused on SQLite whatever the name.
    CHECK_THROWS_AS((void)schemata::ensure_database(*db, ""), schemata::schema_error);
}

// ---------------------------------------------------------------------------
// Schema management, run identically against every engine
// ---------------------------------------------------------------------------

#include "schema_roundtrip.h"

#define SQLITE_SCHEMA_TEST(name)                                                   TEST(sqlite, name) {                                                               sch_test::schema_roundtrip::name(                                                  [] { return schemata::sqlite(":memory:"); });                          }

SQLITE_SCHEMA_TEST(ensure_creates_the_schema)
SQLITE_SCHEMA_TEST(verify_reports_no_drift_after_ensure)
SQLITE_SCHEMA_TEST(ensure_is_idempotent)
SQLITE_SCHEMA_TEST(fingerprint_is_recorded)
SQLITE_SCHEMA_TEST(columns_round_trip_with_their_properties)
SQLITE_SCHEMA_TEST(unique_columns_read_back_as_unique_indexes)
SQLITE_SCHEMA_TEST(primary_key_is_not_diffed_as_an_index)
SQLITE_SCHEMA_TEST(foreign_keys_round_trip)
SQLITE_SCHEMA_TEST(tables_are_created_in_dependency_order)
SQLITE_SCHEMA_TEST(an_added_column_is_applied)
SQLITE_SCHEMA_TEST(a_column_removed_behind_our_back_is_healed)
SQLITE_SCHEMA_TEST(the_fingerprint_fast_path_does_not_see_outside_changes)
SQLITE_SCHEMA_TEST(destructive_operations_are_refused_by_default)
SQLITE_SCHEMA_TEST(unknown_tables_are_left_alone_by_default)
SQLITE_SCHEMA_TEST(a_camel_cased_table_name_does_not_drift)
SQLITE_SCHEMA_TEST(a_column_is_dropped_even_when_an_index_covers_it)
SQLITE_SCHEMA_TEST(a_column_is_dropped_even_when_a_foreign_key_needs_it)
SQLITE_SCHEMA_TEST(a_column_is_dropped_even_when_a_trigger_names_it)
SQLITE_SCHEMA_TEST(extra_tables_are_dropped_parents_last)
SQLITE_SCHEMA_TEST(an_unindexed_foreign_key_does_not_drift)
SQLITE_SCHEMA_TEST(an_explicit_restrict_action_does_not_drift)
SQLITE_SCHEMA_TEST(a_second_run_over_a_plain_relation_changes_nothing)
SQLITE_SCHEMA_TEST(a_self_referencing_table_gets_its_foreign_key)
SQLITE_SCHEMA_TEST(a_live_schema_scaffolds_back_into_entities)
SQLITE_SCHEMA_TEST(an_invalid_model_is_refused_before_touching_the_database)
SQLITE_SCHEMA_TEST(verify_and_ensure_agree_about_an_invalid_model)
SQLITE_SCHEMA_TEST(an_index_narrowed_under_its_own_name_survives_its_column_going)
SQLITE_SCHEMA_TEST(a_named_foreign_key_can_move_to_another_column)
SQLITE_SCHEMA_TEST(removing_indexed_from_a_foreign_key_column_converges)
SQLITE_SCHEMA_TEST(removing_unique_from_a_foreign_key_column_converges)
SQLITE_SCHEMA_TEST(an_extra_table_referencing_a_dropped_column_goes_first)
SQLITE_SCHEMA_TEST(extra_tables_in_a_reference_cycle_are_dropped)
SQLITE_SCHEMA_TEST(a_foreign_key_to_a_mixed_case_table_does_not_drift)
SQLITE_SCHEMA_TEST(a_column_renamed_by_case_only_is_no_change)
SQLITE_SCHEMA_TEST(a_table_renamed_by_case_only_is_no_change)
SQLITE_SCHEMA_TEST(a_primary_key_moved_to_another_column_is_applied_only_on_opt_in)
SQLITE_SCHEMA_TEST(a_new_key_into_a_table_this_run_creates_waits_for_the_seed)
SQLITE_SCHEMA_TEST(a_baseline_filled_before_the_new_table_waits_for_the_seed)
SQLITE_SCHEMA_TEST(a_key_still_orphaned_after_the_seed_is_refused)
SQLITE_SCHEMA_TEST(a_deferring_run_forgets_the_fingerprint_it_had)
SQLITE_SCHEMA_TEST(migrate_and_ensure_runs_the_post_seed_pass)
SQLITE_SCHEMA_TEST(a_key_into_a_table_already_there_is_not_deferred)
SQLITE_SCHEMA_TEST(a_key_into_a_table_already_there_waits_for_the_backfill)
SQLITE_SCHEMA_TEST(a_backfill_that_misses_a_row_fails_the_post_columns_pass)
SQLITE_SCHEMA_TEST(a_check_on_a_new_and_an_old_column_waits_for_the_backfill)
SQLITE_SCHEMA_TEST(a_new_key_column_into_a_new_table_waits_for_both)
SQLITE_SCHEMA_TEST(a_check_that_cannot_be_asked_on_a_new_column_waits_for_the_backfill)
SQLITE_SCHEMA_TEST(a_kept_check_is_not_held_for_another_reasons_rebuild)
SQLITE_SCHEMA_TEST(a_decimal_default_is_asked_of_the_rows_in_one_run)
SQLITE_SCHEMA_TEST(a_decimal_default_that_breaks_a_row_is_refused)
SQLITE_SCHEMA_TEST(a_negative_decimal_default_is_asked)
SQLITE_SCHEMA_TEST(a_decimal_default_over_its_scale_stays_unknowable)
SQLITE_SCHEMA_TEST(an_integer_default_on_a_decimal_column_is_asked)
SQLITE_SCHEMA_TEST(a_double_default_is_asked_of_the_rows)
SQLITE_SCHEMA_TEST(a_double_default_that_breaks_a_row_is_refused)
SQLITE_SCHEMA_TEST(a_quoted_numeric_default_is_asked_of_the_rows)
SQLITE_SCHEMA_TEST(a_quoted_default_on_two_columns_with_a_check_between_them_applies)
SQLITE_SCHEMA_TEST(a_quoted_non_numeric_default_stays_unknowable)
SQLITE_SCHEMA_TEST(a_quoted_exponent_default_stays_unknowable)
SQLITE_SCHEMA_TEST(a_quoted_default_that_breaks_a_row_is_refused)
SQLITE_SCHEMA_TEST(a_quoted_default_pair_that_breaks_a_row_is_refused)
SQLITE_SCHEMA_TEST(a_quoted_plus_signed_default_is_asked)
SQLITE_SCHEMA_TEST(an_integer_default_over_18_digits_stays_unknowable)
SQLITE_SCHEMA_TEST(a_double_default_is_probed_as_the_double_it_is)
SQLITE_SCHEMA_TEST(a_decimal_default_over_its_integer_digits_stays_unknowable)
SQLITE_SCHEMA_TEST(a_float_default_stays_unknowable)
SQLITE_SCHEMA_TEST(a_signed_padded_decimal_default_is_asked)
SQLITE_SCHEMA_TEST(a_negative_zero_decimal_default_is_asked)
SQLITE_SCHEMA_TEST(a_decimal_default_under_hold_back_is_asked_not_held)
SQLITE_SCHEMA_TEST(a_breaking_decimal_default_under_hold_back_is_held)
SQLITE_SCHEMA_TEST(a_breaking_check_waits_under_allow_destructive)
SQLITE_SCHEMA_TEST(a_check_on_a_new_column_waits_for_the_after_columns_backfill)
SQLITE_SCHEMA_TEST(migrate_and_ensure_runs_the_after_columns_pass)
SQLITE_SCHEMA_TEST(after_columns_migrations_run_once)
SQLITE_SCHEMA_TEST(a_check_on_a_new_column_without_a_backfill_is_refused)
SQLITE_SCHEMA_TEST(after_columns_on_a_new_database_holds_nothing_back)
SQLITE_SCHEMA_TEST(after_columns_and_the_seed_wait_in_one_run)
SQLITE_SCHEMA_TEST(before_seed_writes_what_the_seed_needs_in_one_call)
SQLITE_SCHEMA_TEST(a_throwing_before_seed_stops_the_startup_and_the_next_completes)
SQLITE_SCHEMA_TEST(before_seed_on_a_fresh_database)
SQLITE_SCHEMA_TEST(a_hook_that_writes_the_parent_then_a_failing_seed_resumes)
SQLITE_SCHEMA_TEST(a_hook_that_writes_the_parent_then_throws_resumes)
SQLITE_SCHEMA_TEST(a_hook_that_leaves_a_transaction_open_is_refused)
SQLITE_SCHEMA_TEST(an_orphaned_parent_with_an_unrelated_seed_via_startup_options)
SQLITE_SCHEMA_TEST(an_orphaned_parent_with_an_unrelated_seed_via_the_old_overload)
SQLITE_SCHEMA_TEST(a_check_on_a_column_already_there_is_not_deferred)
SQLITE_SCHEMA_TEST(a_new_columns_own_check_waits_for_the_backfill)
SQLITE_SCHEMA_TEST(a_key_on_an_empty_table_goes_in_on_the_first_run)
SQLITE_SCHEMA_TEST(a_key_every_row_holds_null_in_goes_in_on_the_first_run)
SQLITE_SCHEMA_TEST(two_keys_into_new_tables_wait_together)
SQLITE_SCHEMA_TEST(a_composite_key_half_arriving_waits_for_the_seed)
SQLITE_SCHEMA_TEST(a_key_column_a_foreign_key_references_can_be_widened)
SQLITE_SCHEMA_TEST(a_text_key_a_foreign_key_references_can_be_lengthened)
SQLITE_SCHEMA_TEST(a_table_renamed_by_case_only_keeps_its_foreign_keys)
SQLITE_SCHEMA_TEST(a_first_build_reads_every_index_back_as_declared)
SQLITE_SCHEMA_TEST(a_new_table_can_reference_a_key_the_same_run_widens)
SQLITE_SCHEMA_TEST(table_exists_answers_for_base_tables_only)
SQLITE_SCHEMA_TEST(a_not_null_column_goes_into_an_empty_table)
SQLITE_SCHEMA_TEST(a_not_null_column_is_refused_on_a_table_with_rows)
SQLITE_SCHEMA_TEST(a_retired_check_is_dropped_and_the_rows_kept)
SQLITE_SCHEMA_TEST(a_retired_compound_check_keeps_the_declared_rule)
SQLITE_SCHEMA_TEST(a_retired_table_is_dropped_where_it_is_there)
SQLITE_SCHEMA_TEST(a_renamed_column_keeps_its_rows)
SQLITE_SCHEMA_TEST(a_rename_already_made_is_a_no_op)
SQLITE_SCHEMA_TEST(a_new_database_takes_a_renamed_column_as_declared)
SQLITE_SCHEMA_TEST(a_renamed_column_can_change_type_in_the_same_run)
SQLITE_SCHEMA_TEST(a_rename_onto_a_column_already_there_is_refused_with_a_notice)
SQLITE_SCHEMA_TEST(a_rename_from_a_declared_column_is_refused)
SQLITE_SCHEMA_TEST(a_rename_is_one_statement_on_the_servers)
SQLITE_SCHEMA_TEST(a_renamed_key_column_with_a_check_and_an_index_keeps_its_rows)
SQLITE_SCHEMA_TEST(a_renamed_referenced_column_with_a_check_keeps_its_rows)
SQLITE_SCHEMA_TEST(a_renamed_primary_key_keeps_the_keys_onto_it)
SQLITE_SCHEMA_TEST(a_rename_on_a_mixed_case_table_does_not_churn_its_check)
SQLITE_SCHEMA_TEST(a_rename_chain_or_case_only_rename_is_refused)
SQLITE_SCHEMA_TEST(a_view_and_a_trigger_follow_a_renamed_column)
SQLITE_SCHEMA_TEST(an_unowned_key_into_an_owners_table_syncs_and_cascades)
SQLITE_SCHEMA_TEST(an_unowned_key_waits_for_its_table_and_is_added_later)
SQLITE_SCHEMA_TEST(an_unowned_key_onto_columns_that_are_not_a_key_is_refused)
SQLITE_SCHEMA_TEST(an_unowned_key_over_orphaned_rows_is_destructive)
SQLITE_SCHEMA_TEST(an_unowned_key_onto_a_composite_or_unique_key_is_matched_per_engine)
SQLITE_SCHEMA_TEST(an_unowned_key_finds_its_table_in_another_case)
SQLITE_SCHEMA_TEST(migrate_and_ensure_waits_for_an_unowned_table)

// ---------------------------------------------------------------------------
// Querying, run identically against every engine
// ---------------------------------------------------------------------------

#include "query_roundtrip.h"

#define SQLITE_QUERY_TEST(name) TEST(sqlite, name) { sch_test::query_roundtrip::name([] { return schemata::sqlite(":memory:"); }); }

SQLITE_QUERY_TEST(every_column_materialises)
SQLITE_QUERY_TEST(a_null_column_materialises_as_nullopt)
SQLITE_QUERY_TEST(a_boolean_survives_being_stored_as_a_number)
SQLITE_QUERY_TEST(a_timestamp_keeps_its_microseconds)
SQLITE_QUERY_TEST(ordering_is_applied_by_the_database)
SQLITE_QUERY_TEST(descending_order_reverses_it)
SQLITE_QUERY_TEST(take_and_skip_page_the_result)
SQLITE_QUERY_TEST(count_ignores_paging)
SQLITE_QUERY_TEST(first_returns_nothing_when_no_row_matches)
SQLITE_QUERY_TEST(composed_predicates_reach_the_database_intact)
SQLITE_QUERY_TEST(in_and_like_run_against_the_server)
SQLITE_QUERY_TEST(a_null_test_finds_the_null_row)
SQLITE_QUERY_TEST(a_comparand_is_never_interpolated)
SQLITE_QUERY_TEST(remove_deletes_only_matching_rows)
SQLITE_QUERY_TEST(an_empty_table_yields_an_empty_vector)
SQLITE_QUERY_TEST(aggregates_agree_with_the_rows)
SQLITE_QUERY_TEST(an_aggregate_respects_the_filter)
SQLITE_QUERY_TEST(an_aggregate_over_no_rows_is_null_and_not_zero)
SQLITE_QUERY_TEST(an_average_reads_the_same_under_a_comma_decimal_locale)
SQLITE_QUERY_TEST(a_decimal_reads_the_same_under_a_comma_decimal_locale)
SQLITE_QUERY_TEST(an_average_of_whole_numbers_reads_the_same_on_every_engine)
SQLITE_QUERY_TEST(a_projection_returns_only_what_it_names)
SQLITE_QUERY_TEST(a_grouped_query_returns_one_row_per_group)
SQLITE_QUERY_TEST(having_narrows_the_groups_and_not_the_rows)
SQLITE_QUERY_TEST(a_grouped_result_can_be_ordered_by_its_aggregate)
SQLITE_QUERY_TEST(distinct_collapses_repeated_values)
SQLITE_QUERY_TEST(a_query_the_engines_would_disagree_about_is_refused)
SQLITE_QUERY_TEST(a_bulk_update_writes_every_matching_row)
SQLITE_QUERY_TEST(a_bulk_update_can_write_a_null)
SQLITE_QUERY_TEST(a_bulk_update_of_a_key_is_refused_on_every_engine)
SQLITE_QUERY_TEST(a_parent_can_be_filtered_by_a_child_column)
SQLITE_QUERY_TEST(where_none_finds_the_orphans)
SQLITE_QUERY_TEST(a_child_can_be_filtered_by_its_parent_column)
SQLITE_QUERY_TEST(a_relationship_filter_does_not_duplicate_the_parent)
SQLITE_QUERY_TEST(a_relationship_filter_composes_with_an_ordinary_one)
SQLITE_QUERY_TEST(raw_sql_materialises_entities_by_name)
SQLITE_QUERY_TEST(raw_sql_missing_a_mapped_column_is_refused)
SQLITE_QUERY_TEST(raw_sql_reads_arbitrary_columns_as_the_types_named)
SQLITE_QUERY_TEST(raw_sql_asking_for_more_columns_than_it_returns_is_refused)
SQLITE_QUERY_TEST(execute_sql_binds_its_parameters)
SQLITE_QUERY_TEST(a_non_finite_value_compares_but_is_never_stored)
SQLITE_QUERY_TEST(find_refuses_an_unsigned_key_its_column_cannot_hold)
SQLITE_QUERY_TEST(a_boolean_column_holding_another_number_is_refused)
SQLITE_QUERY_TEST(a_total_past_the_int64_range_raises_on_every_engine)

// ---------------------------------------------------------------------------
// Reading a database another application wrote
//
// SQLite keeps an affinity for each column beside the type the application
// declared, and stores whatever it is handed. A scaffold maps the declared
// type, so the model it writes has to agree with the schema it came from and
// has to refuse a stored value it cannot hold rather than bend it.
// ---------------------------------------------------------------------------

namespace sqlite_adoption {

/// A table an application created with its own DDL, mapped the way the
/// scaffold now maps it.
struct Customer {
    std::int64_t                       id = 0;
    std::optional<schemata::timestamp> created_at;
    std::optional<schemata::date>      birthday;
    std::optional<schemata::timestamp> paid_at;
    bool                               is_active = false;
    std::optional<std::string>         notes;
    std::optional<std::string>         nickname;
};

struct Amount {
    std::int64_t id     = 0;
    double       amount = 0.0;
};

struct Flag {
    std::int64_t id      = 0;
    bool         enabled = false;
};

} // namespace sqlite_adoption

template <>
struct schemata::Entity<sqlite_adoption::Customer> {
    static void describe(schemata::EntityBuilder<sqlite_adoption::Customer>& e) {
        e.table("customers");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, created_at);
        SCH_PROP(e, birthday);
        SCH_PROP(e, paid_at);
        SCH_PROP(e, is_active);
        SCH_PROP(e, notes);
        SCH_PROP(e, nickname);
    }
};

template <>
struct schemata::Entity<sqlite_adoption::Amount> {
    static void describe(schemata::EntityBuilder<sqlite_adoption::Amount>& e) {
        e.table("amounts");
        SCH_KEY(e, id);
        SCH_PROP(e, amount).decimal(10, 2);
    }
};

template <>
struct schemata::Entity<sqlite_adoption::Flag> {
    static void describe(schemata::EntityBuilder<sqlite_adoption::Flag>& e) {
        e.table("flags");
        SCH_KEY(e, id);
        SCH_PROP(e, enabled);
    }
};

TEST(sqlite, a_column_mapped_by_its_declared_type_does_not_drift) {
    // The scaffold maps DATETIME to a timestamp, which Schemata itself stores
    // as TEXT. Compared by affinity alone, DATETIME is NUMERIC and TEXT is
    // not, so verify_schema reported drift against the very database the
    // model was read from -- and the heal it proposed was a table rebuild.
    auto db = memory_db();
    db->execute("CREATE TABLE customers (id INTEGER PRIMARY KEY AUTOINCREMENT, "
                "created_at DATETIME, birthday DATE, paid_at TIMESTAMP, "
                "is_active BOOLEAN NOT NULL, notes, nickname STRING)");

    Model model;
    model.add<sqlite_adoption::Customer>();

    const auto drift = schemata::verify_schema(*db, model);
    if (!drift.empty()) {
        ::sch_test::fail(__FILE__, __LINE__, drift.report());
    }
}

TEST(sqlite, a_decimal_column_holding_text_is_refused_rather_than_truncated) {
    // parse_decimal checked that a number was found and not that the text was
    // one, so '12abc' read as 12. Text with no number at the front threw
    // std::invalid_argument instead, outside the library's own errors.
    auto db = memory_db();
    db->execute("CREATE TABLE amounts (id INTEGER PRIMARY KEY, amount NUMERIC(10,2) NOT NULL)");
    db->execute("INSERT INTO amounts (id, amount) VALUES (1, '12abc')");

    Model model;
    model.add<sqlite_adoption::Amount>();

    CHECK_THROWS_AS(schemata::from<sqlite_adoption::Amount>(*db, model).to_vector(),
                    conversion_error);

    db->execute("UPDATE amounts SET amount = 'abc'");
    CHECK_THROWS_AS(schemata::from<sqlite_adoption::Amount>(*db, model).to_vector(),
                    conversion_error);

    // A number is still a number.
    db->execute("UPDATE amounts SET amount = '12.50'");
    const auto rows = schemata::from<sqlite_adoption::Amount>(*db, model).to_vector();
    CHECK_EQ(rows.size(), std::size_t{1});
    CHECK_EQ(rows.at(0).amount, 12.5);
}

TEST(sqlite, a_boolean_column_holding_text_is_refused_rather_than_read_as_false) {
    // A BOOLEAN column scaffolds to bool now, and SQLite hands the integer
    // reader a zero for any text at all -- so an application that stored
    // 'true' and 'false', or Rails' 't' and 'f', read every row as false.
    auto db = memory_db();
    db->execute("CREATE TABLE flags (id INTEGER PRIMARY KEY, enabled BOOLEAN NOT NULL)");
    db->execute("INSERT INTO flags (id, enabled) VALUES (1, 'true')");

    Model model;
    model.add<sqlite_adoption::Flag>();

    CHECK_THROWS_AS(schemata::from<sqlite_adoption::Flag>(*db, model).to_vector(),
                    conversion_error);

    db->execute("UPDATE flags SET enabled = 1");
    const auto rows = schemata::from<sqlite_adoption::Flag>(*db, model).to_vector();
    CHECK_EQ(rows.size(), std::size_t{1});
    CHECK(rows.at(0).enabled);
}

TEST(sqlite, a_virtual_table_and_its_shadow_tables_are_marked_and_not_scaffolded) {
    // FTS5 keeps its index in five ordinary tables beside the virtual one, and
    // the reader listed all six as tables. The scaffold wrote an entity for
    // each -- one with no primary key, five that nothing but FTS5 may write --
    // and reported success for a model validate() refused.
    auto db = memory_db();
    db->execute("CREATE TABLE notes (id INTEGER PRIMARY KEY, body TEXT)");
    db->execute("CREATE VIRTUAL TABLE notes_fts USING fts5(title, body)");
    // Named like a shadow table and not one: it is the application's own.
    db->execute("CREATE TABLE notes_fts_archive (id INTEGER PRIMARY KEY, body TEXT)");

    const auto  snapshot = read_schema(*db);
    const auto* fts      = snapshot.find("notes_fts");
    CHECK(fts != nullptr && fts->virtual_table);
    for (const char* shadow : {"notes_fts_data", "notes_fts_idx", "notes_fts_content",
                               "notes_fts_docsize", "notes_fts_config"}) {
        const auto* table = snapshot.find(shadow);
        CHECK(table != nullptr && table->shadow_of == "notes_fts");
    }
    const auto* archive = snapshot.find("notes_fts_archive");
    CHECK(archive != nullptr && !archive->virtual_table && archive->shadow_of.empty());

    // Two entities and the context, and nothing for FTS5.
    const auto files = schemata::scaffold::emit(snapshot);
    int        fts_files = 0;
    for (const auto& file : files) {
        fts_files += file.path.starts_with("NotesFts") && file.path != "NotesFtsArchive.h";
    }
    CHECK_EQ(files.size(), std::size_t{3});
    CHECK_EQ(fts_files, 0);
    CHECK_EQ(schemata::scaffold::omissions(snapshot).size(), std::size_t{6});
}

TEST(sqlite, list_tables_names_what_read_schema_reads) {
    // The names alone, out of sqlite_master: a virtual table and its shadow
    // tables as read_schema() reads them, and neither a view, the library's
    // bookkeeping nor SQLite's own tables.
    auto db = memory_db();
    db->execute("CREATE TABLE notes (id INTEGER PRIMARY KEY AUTOINCREMENT, body TEXT)");
    db->execute("CREATE VIRTUAL TABLE notes_fts USING fts5(title, body)");
    db->execute("CREATE VIEW notes_view AS SELECT id FROM notes");
    db->execute("INSERT INTO notes (body) VALUES ('x')");  // sqlite_sequence
    (void)ensure_schema(*db, Model{});                     // __schemata_meta

    std::vector<std::string> read;
    for (const auto& table : read_schema(*db).tables) {
        read.push_back(table.name);
    }
    const auto listed = list_tables(*db);
    CHECK(listed == read);
    CHECK_EQ(listed.size(), std::size_t{7});  // notes, notes_fts and five shadows
    CHECK(std::find(listed.begin(), listed.end(), "notes_fts_data") != listed.end());

    // A connection is one database, `main` included.
    CHECK_THROWS_AS((void)list_tables(*db, "main"), schema_error);
}

// ---------------------------------------------------------------------------
// Writing through the change tracker, run identically against every engine
// ---------------------------------------------------------------------------

#include "tracker_roundtrip.h"

#define SQLITE_TRACKER_TEST(name) TEST(sqlite, name) { sch_test::tracker_roundtrip::name([] { return schemata::sqlite(":memory:"); }); }

SQLITE_TRACKER_TEST(add_inserts_a_row)
SQLITE_TRACKER_TEST(a_generated_key_is_read_back_into_the_entity)
SQLITE_TRACKER_TEST(saving_twice_does_not_repeat_the_insert)
SQLITE_TRACKER_TEST(a_tracked_change_becomes_a_minimal_update)
SQLITE_TRACKER_TEST(an_unchanged_entity_costs_no_statement)
SQLITE_TRACKER_TEST(a_materialised_row_can_be_tracked_and_updated)
SQLITE_TRACKER_TEST(remove_deletes_the_row)
SQLITE_TRACKER_TEST(deletes_run_children_first)
SQLITE_TRACKER_TEST(inserts_run_parents_first)
SQLITE_TRACKER_TEST(a_failed_save_leaves_nothing_behind)
SQLITE_TRACKER_TEST(forget_discards_a_pending_change)
SQLITE_TRACKER_TEST(re_registering_replaces_the_pending_state)
SQLITE_TRACKER_TEST(a_delete_follows_the_snapshotted_key)
SQLITE_TRACKER_TEST(a_key_changed_before_remove_is_refused_rather_than_guessed)
SQLITE_TRACKER_TEST(an_object_reused_for_another_row_is_refused_rather_than_deleting_the_first)
SQLITE_TRACKER_TEST(tracking_a_reloaded_row_again_takes_a_fresh_snapshot)
SQLITE_TRACKER_TEST(a_key_changed_on_its_own_is_refused_like_any_other)
SQLITE_TRACKER_TEST(a_save_with_nothing_pending_opens_no_transaction)
SQLITE_TRACKER_TEST(an_unregistered_entity_is_refused)
SQLITE_TRACKER_TEST(a_removed_key_can_be_added_again_in_the_same_save)
SQLITE_TRACKER_TEST(a_re_added_key_still_deletes_the_rows_removed_beneath_it_first)
SQLITE_TRACKER_TEST(a_re_added_key_beside_an_update_still_pointing_at_it_is_refused)
SQLITE_TRACKER_TEST(a_keyed_write_that_reaches_more_than_one_row_is_rolled_back)

// ---------------------------------------------------------------------------
// Context and transactions, run identically against every engine
// ---------------------------------------------------------------------------

TEST(sqlite, a_nan_is_refused_at_bind_rather_than_bound_as_null) {
    // SQLite binds NaN as NULL and says nothing, so a nullable column cannot
    // tell the value from one that was never written, and a comparison with
    // it matches nothing whatever its operator. On a NOT NULL column it does
    // raise, but blames the constraint, which sends the caller looking for a
    // column they definitely set.
    //
    // Only NaN. This bind used to refuse the infinities too, and that reached
    // every comparison as well as every write: `d < inf` threw here and ran
    // on the MySQL family. Storing a non-finite value is refused by the
    // library, on the paths that write and on every engine alike -- which the
    // query round trip checks -- because a bind cannot see whether its
    // statement writes.
    auto db = schemata::sqlite(":memory:");
    db->execute("CREATE TABLE m (id INTEGER PRIMARY KEY, v REAL NULL)");
    db->execute("INSERT INTO m (v) VALUES (1.5)");

    const auto count_where = [&](std::string_view sql, double value) {
        auto stmt = db->prepare(sql);
        stmt->bind(0, value);
        CHECK(stmt->step());
        return stmt->get_int64(0);
    };

    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();

    CHECK_THROWS_AS(count_where("SELECT COUNT(*) FROM m WHERE v = ?", nan),
                    schemata::query_build_error);
    CHECK_THROWS_AS(count_where("SELECT COUNT(*) FROM m WHERE v <> ?", nan),
                    schemata::query_build_error);

    // Infinity binds as itself, and compares as it should.
    CHECK_EQ(count_where("SELECT COUNT(*) FROM m WHERE v < ?", inf), std::int64_t{1});
    CHECK_EQ(count_where("SELECT COUNT(*) FROM m WHERE v > ?", -inf), std::int64_t{1});
    CHECK_EQ(count_where("SELECT COUNT(*) FROM m WHERE v > ?", inf), std::int64_t{0});

    // Every finite value still goes through, including the extremes and the
    // negative zero SQLite cannot keep the sign of.
    for (const double value : {0.0, -0.0, std::numeric_limits<double>::max(),
                               std::numeric_limits<double>::lowest(),
                               std::numeric_limits<double>::denorm_min()}) {
        auto stmt = db->prepare("INSERT INTO m (v) VALUES (?)");
        CHECK_NOTHROW(stmt->bind(0, value));
        (void)stmt->step();
    }
    auto after = db->prepare("SELECT COUNT(*) FROM m");
    CHECK(after->step());
    CHECK_EQ(after->get_int64(0), std::int64_t{6});

    // The message names the value rather than a column, and does not claim a
    // storing that the statement may not be doing.
    try {
        (void)count_where("SELECT COUNT(*) FROM m WHERE v = ?", nan);
        CHECK(false);
    } catch (const schemata::query_build_error& e) {
        const std::string_view said = e.what();
        CHECK(said.find("NaN") != std::string_view::npos);
        CHECK(said.find("REAL column") == std::string_view::npos);
    }
}

#include "context_roundtrip.h"

#define SQLITE_CONTEXT_TEST(name) TEST(sqlite, name) { sch_test::context_roundtrip::name([] { return schemata::sqlite(":memory:"); }); }

SQLITE_CONTEXT_TEST(a_context_builds_and_queries)
SQLITE_CONTEXT_TEST(find_loads_a_row_by_key)
SQLITE_CONTEXT_TEST(a_found_row_is_saved_only_once_it_is_tracked)
SQLITE_CONTEXT_TEST(a_key_that_cannot_be_the_key_is_refused)
SQLITE_CONTEXT_TEST(a_write_that_matches_no_row_is_not_an_error)
SQLITE_CONTEXT_TEST(a_committed_transaction_keeps_its_work)
SQLITE_CONTEXT_TEST(an_uncommitted_transaction_rolls_back)
SQLITE_CONTEXT_TEST(save_changes_joins_an_open_transaction)
SQLITE_CONTEXT_TEST(the_transaction_helper_commits_on_success)
SQLITE_CONTEXT_TEST(the_transaction_helper_rolls_back_on_a_throw)
SQLITE_CONTEXT_TEST(the_transaction_helper_returns_a_value)
SQLITE_CONTEXT_TEST(a_context_over_a_pool_lease_shares_the_database)
SQLITE_CONTEXT_TEST(a_failed_save_inside_a_transaction_leaves_it_retryable)
SQLITE_CONTEXT_TEST(a_save_inside_a_rolled_back_transaction_stays_pending)
SQLITE_CONTEXT_TEST(a_committed_transaction_still_baselines_the_save)
SQLITE_CONTEXT_TEST(a_second_transaction_on_one_context_is_refused)
SQLITE_CONTEXT_TEST(a_bare_transaction_beside_a_scope_is_refused)
SQLITE_CONTEXT_TEST(a_second_context_on_one_connection_is_refused)
SQLITE_CONTEXT_TEST(committing_nothing_is_refused_rather_than_reported_as_saved)
SQLITE_CONTEXT_TEST(schema_work_inside_a_transaction_is_refused)
SQLITE_CONTEXT_TEST(staging_left_unresolved_is_refused_rather_than_repeated)
SQLITE_CONTEXT_TEST(save_within_needs_a_transaction_to_be_within)
SQLITE_CONTEXT_TEST(a_committed_scope_can_be_followed_by_another)
SQLITE_CONTEXT_TEST(a_savepoint_rollback_takes_its_saves_back_with_it)
SQLITE_CONTEXT_TEST(a_released_savepoint_keeps_its_work)
SQLITE_CONTEXT_TEST(a_savepoint_outside_a_transaction_is_refused)
SQLITE_CONTEXT_TEST(a_rolled_back_parent_key_is_not_written_into_a_child)
SQLITE_CONTEXT_TEST(a_failed_save_caught_inside_a_scope_leaves_nothing_applied)
SQLITE_CONTEXT_TEST(rollback_to_restores_an_entity_saved_on_both_sides_of_the_savepoint)
SQLITE_CONTEXT_TEST(a_rolled_back_transaction_keeps_the_last_word_on_each_entity)
SQLITE_CONTEXT_TEST(staging_from_another_connections_transaction_is_refused)
SQLITE_CONTEXT_TEST(a_finished_scope_leaves_a_later_scopes_work_alone)
SQLITE_CONTEXT_TEST(a_forgotten_entity_is_not_written_by_a_rollback)
SQLITE_CONTEXT_TEST(a_withdrawn_key_is_only_refused_where_it_would_be_written)
SQLITE_CONTEXT_TEST(clear_lets_go_of_withdrawn_keys)
SQLITE_CONTEXT_TEST(a_commit_issued_as_raw_sql_inside_a_scope_is_reported)
SQLITE_CONTEXT_TEST(transaction_control_sent_as_raw_sql_inside_a_transaction_is_refused_unsent)
SQLITE_CONTEXT_TEST(a_default_applies_only_to_rows_other_code_inserts)

TEST(sqlite, a_pooled_connection_gets_back_the_settings_it_was_opened_with) {
    // The pool rolled back a returned connection's transaction and left every
    // other setting as the last borrower made it. One that switched foreign
    // keys off for a bulk fix handed every later borrower a connection that
    // enforced none, and nothing said so.
    PoolOptions options;
    options.max_size = 1;
    ConnectionPool pool([] { return sqlite(":memory:"); }, options);

    const auto pragma = [](driver::Connection& db, std::string_view name) {
        auto stmt = db.prepare(std::format("PRAGMA {}", name));
        CHECK(stmt->step());
        return stmt->get_int64(0);
    };

    const driver::Connection* first = nullptr;
    {
        auto lease = pool.acquire();
        first      = &lease.get();
        lease->execute("PRAGMA foreign_keys = OFF");
        lease->execute("PRAGMA busy_timeout = 0");
        CHECK_EQ(pragma(*lease, "foreign_keys"), std::int64_t{0});
    }

    auto lease = pool.acquire();
    CHECK(&lease.get() == first);
    CHECK_EQ(pragma(*lease, "foreign_keys"), std::int64_t{1});
    CHECK_EQ(pragma(*lease, "busy_timeout"), std::int64_t{5000});
}

TEST(sqlite, a_transaction_the_engine_rolled_back_is_not_joined_afterwards) {
    // RAISE(ROLLBACK) in a trigger rolls the whole transaction back as part of
    // refusing the statement. The count on the connection still said open, so
    // the batch that skipped the refused row and carried on routed every later
    // save into a transaction that was not there: each statement committed on
    // its own, the commit was refused, and the retry wrote them all again.
    auto db = memory_db();

    Model model;
    model.add<sample::User>().add<sample::Post>();
    Context ctx(*db, model);
    ctx.ensure_schema();
    db->execute("CREATE TRIGGER refuse_bad BEFORE INSERT ON users "
                "WHEN NEW.email = 'bad@example.com' "
                "BEGIN SELECT RAISE(ROLLBACK, 'refused'); END");

    const auto user = [](std::string_view email) {
        sample::User u;
        u.email      = std::string(email);
        u.created_at = schemata::timestamp{std::chrono::microseconds{1'700'000'000'000'000LL}};
        return u;
    };
    const auto users = [&] {
        auto stmt = db->prepare("SELECT COUNT(*) FROM users");
        CHECK(stmt->step());
        return stmt->get_int64(0);
    };

    auto first = user("first@example.com");
    auto bad   = user("bad@example.com");
    auto later = user("later@example.com");
    {
        auto scope = ctx.begin();
        ctx.add(first);
        CHECK_EQ(ctx.save_changes(), std::size_t{1});

        ctx.add(bad);
        CHECK_THROWS_AS(ctx.save_changes(), schemata::constraint_violation);
        ctx.forget(bad);

        // Nothing joins it, and nothing runs outside it pretending otherwise.
        ctx.add(later);
        CHECK_THROWS_AS(ctx.save_changes(), schemata::query_build_error);
        CHECK_THROWS_AS(ctx.savepoint("after_bad"), schemata::query_build_error);
        CHECK_THROWS_AS(db->execute("DELETE FROM users"), schemata::query_build_error);
        CHECK_THROWS_AS(scope.commit(), schemata::query_build_error);
    }
    CHECK_EQ(users(), std::int64_t{0});

    // The engine rolled it back, so the work is pending again and the retry
    // writes each row once.
    CHECK_EQ(first.id, std::int64_t{0});
    CHECK_EQ(ctx.save_changes(), std::size_t{2});
    CHECK_EQ(users(), std::int64_t{2});
}

TEST(sqlite, a_commit_refused_as_busy_does_not_leave_the_transaction_open) {
    // In rollback-journal mode COMMIT returns SQLITE_BUSY while a reader holds
    // a shared lock, and the transaction stays active. The connection cleared
    // its count first, on the belief that a refused COMMIT had ended it, so
    // nothing ever closed it: the writer could neither begin nor save, and
    // every other connection on the file was locked out until it closed.
    const auto path = std::filesystem::temp_directory_path() /
                      std::format("schemata_busy_commit_{}.db", std::chrono::steady_clock::now()
                                                                    .time_since_epoch()
                                                                    .count());
    std::error_code ec;
    std::filesystem::remove(path, ec);

    {
        SqliteOptions options;
        options.path         = path.string();
        options.wal          = false;
        options.busy_timeout = std::chrono::milliseconds{200};

        auto writer = sqlite(options);
        auto reader = sqlite(options);

        Model model;
        model.add<sample::User>().add<sample::Post>();
        Context ctx(*writer, model);
        ctx.ensure_schema();

        sample::User seed;
        seed.email      = "seed@example.com";
        seed.created_at = schemata::timestamp{std::chrono::microseconds{1'700'000'000'000'000LL}};
        ctx.add(seed);
        CHECK_EQ(ctx.save_changes(), std::size_t{1});

        auto held = reader->prepare("SELECT id FROM users");
        CHECK(held->step());  // a shared lock, held until the statement is reset

        sample::User busy = seed;
        busy.id           = 0;
        busy.email        = "busy@example.com";
        ctx.forget(seed);
        CHECK_THROWS_AS(ctx.transaction([&] {
                            ctx.add(busy);
                            CHECK_EQ(ctx.save_changes(), std::size_t{1});
                        }),
                        schemata::query_error);
        CHECK(!writer->in_transaction());

        held->reset();
        held.reset();

        // Neither the writer nor anybody else on the file is wedged, and the
        // work is pending rather than lost.
        CHECK_EQ(busy.id, std::int64_t{0});
        CHECK_EQ(ctx.save_changes(), std::size_t{1});

        auto count = reader->prepare("SELECT COUNT(*) FROM users");
        CHECK(count->step());
        CHECK_EQ(count->get_int64(0), std::int64_t{2});
    }

    std::filesystem::remove(path, ec);
    std::filesystem::remove(path.string() + "-journal", ec);
}

TEST(sqlite, a_database_locked_past_the_busy_timeout_is_a_lock_timeout) {
    // The busy timeout is a wait and not a queue, so a writer in another
    // process can hold the lock for longer than it -- a trial beside a busy
    // co-tenant saw exactly that. What surfaced was a plain query_error with
    // native code 5, which a retry loop could tell from a syntax error only
    // by the number.
    const auto path = std::filesystem::temp_directory_path() /
                      std::format("schemata_lock_timeout_{}.db", std::chrono::steady_clock::now()
                                                                     .time_since_epoch()
                                                                     .count());
    std::error_code ec;
    std::filesystem::remove(path, ec);

    {
        SqliteOptions options;
        options.path         = path.string();
        options.busy_timeout = std::chrono::milliseconds{100};

        auto holder = sqlite(options);
        auto waiter = sqlite(options);
        holder->execute("CREATE TABLE t (id INTEGER PRIMARY KEY, v INTEGER)");

        holder->begin();
        holder->execute("INSERT INTO t (v) VALUES (1)");

        CHECK_THROWS_AS(waiter->begin(), schemata::lock_timeout);
        CHECK(!waiter->in_transaction());
        CHECK_THROWS_AS(waiter->execute("INSERT INTO t (v) VALUES (2)"), schemata::lock_timeout);

        // Still a query_error, for a handler written before it had a name.
        CHECK_THROWS_AS(waiter->begin(), schemata::query_error);

        // One a retry can cure, as a statement the engine refused is not.
        try {
            waiter->execute("INSERT INTO t (v) VALUES (2)");
            CHECK(false);
        } catch (const schemata::database_error& e) {
            CHECK(e.retryable());
        }
        try {
            waiter->execute("INSERT INTO no_such_table (v) VALUES (2)");
            CHECK(false);
        } catch (const schemata::database_error& e) {
            CHECK(!e.retryable());
        }

        holder->commit();
        waiter->begin();
        waiter->execute("INSERT INTO t (v) VALUES (2)");
        waiter->commit();

        auto count = holder->prepare("SELECT COUNT(*) FROM t");
        CHECK(count->step());
        CHECK_EQ(count->get_int64(0), std::int64_t{2});
    }

    std::filesystem::remove(path, ec);
    std::filesystem::remove(path.string() + "-wal", ec);
    std::filesystem::remove(path.string() + "-shm", ec);
}

// Plain SQLITE_LOCKED is the connection's own conflict: a DROP TABLE while a
// read of the table is open on the same connection. No other connection ends
// it, so a retry loop would spin for ever: it says it is not retryable.
TEST(sqlite, a_lock_the_connection_itself_holds_is_not_retryable) {
    auto db = memory_db();
    db->execute("CREATE TABLE t (id INTEGER PRIMARY KEY)");
    db->execute("INSERT INTO t (id) VALUES (1), (2)");

    auto read = db->prepare("SELECT id FROM t");
    CHECK(read->step());
    bool refused = false;
    try {
        db->execute("DROP TABLE t");
    } catch (const schemata::lock_timeout& e) {
        refused = true;
        CHECK_EQ(e.native_code(), 6);
        CHECK(!e.retryable());
    }
    CHECK(refused);

    // Once the read is done the same statement runs.
    read.reset();
    db->execute("DROP TABLE t");
}

TEST(sqlite, a_wait_shorter_than_a_second_is_still_a_wait) {
    // SQLite's busy handler sleeps in milliseconds only where it has been told
    // it can: on Windows, or where HAVE_USLEEP is defined. The amalgamation
    // built here said nothing on Linux or macOS, so it slept a whole second at
    // a time, a timeout under a second never retried at all, and the default
    // five seconds bought five tries -- which eight processes starting on one
    // file could use up between them, now and then.
    const auto path = std::filesystem::temp_directory_path() /
                      std::format("schemata_short_wait_{}.db", std::chrono::steady_clock::now()
                                                                   .time_since_epoch()
                                                                   .count());
    std::error_code ec;
    std::filesystem::remove(path, ec);

    {
        SqliteOptions options;
        options.path         = path.string();
        options.busy_timeout = std::chrono::milliseconds{800};

        auto holder = sqlite(options);
        auto waiter = sqlite(options);
        holder->execute("CREATE TABLE t (id INTEGER PRIMARY KEY)");

        holder->begin();
        holder->execute("INSERT INTO t DEFAULT VALUES");
        std::thread release([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds{50});
            holder->commit();
        });

        // A failed CHECK throws, and must not unwind past a joinable thread.
        std::string refused;
        try {
            waiter->begin();
        } catch (const std::exception& e) {
            refused = e.what();
        }
        release.join();
        if (!refused.empty()) {
            sch_test::fail(__FILE__, __LINE__, "the wait gave up at once: " + refused);
        }
        waiter->rollback();
    }

    std::filesystem::remove(path, ec);
    std::filesystem::remove(path.string() + "-wal", ec);
    std::filesystem::remove(path.string() + "-shm", ec);
}

// ---------------------------------------------------------------------------
// Loading navigations with include(), run identically against every engine
// ---------------------------------------------------------------------------

#include "include_roundtrip.h"

#define SQLITE_INCLUDE_TEST(name) TEST(sqlite, name) { sch_test::include_roundtrip::name([] { return schemata::sqlite(":memory:"); }); }

SQLITE_INCLUDE_TEST(a_navigation_stays_empty_without_include)
SQLITE_INCLUDE_TEST(a_collection_navigation_loads_its_children)
SQLITE_INCLUDE_TEST(a_child_row_materialises_in_full)
SQLITE_INCLUDE_TEST(a_reference_navigation_loads_the_parent)
SQLITE_INCLUDE_TEST(including_twice_replaces_rather_than_appends)
SQLITE_INCLUDE_TEST(include_applies_to_the_page_that_was_taken)
SQLITE_INCLUDE_TEST(first_loads_its_navigations_too)
SQLITE_INCLUDE_TEST(an_empty_result_runs_no_second_query)
SQLITE_INCLUDE_TEST(a_self_referencing_collection_loads)
SQLITE_INCLUDE_TEST(a_null_foreign_key_leaves_the_reference_empty)
SQLITE_INCLUDE_TEST(a_row_with_a_null_foreign_key_joins_no_collection)
SQLITE_INCLUDE_TEST(a_predicate_still_narrows_the_parents)
SQLITE_INCLUDE_TEST(including_a_column_is_refused_at_the_call)
SQLITE_INCLUDE_TEST(an_unregistered_related_entity_is_refused)
SQLITE_INCLUDE_TEST(a_key_the_engine_matches_but_the_library_cannot_is_refused)
SQLITE_INCLUDE_TEST(a_text_key_that_matches_exactly_still_loads)
SQLITE_INCLUDE_TEST(any_does_not_pay_for_an_include)

// ---------------------------------------------------------------------------
// Two-table joins (SCH-0049), run identically against every engine
// ---------------------------------------------------------------------------

#include "join_roundtrip.h"

#define SQLITE_JOIN_TEST(name) TEST(sqlite, name) { sch_test::join_roundtrip::name([] { return schemata::sqlite(":memory:"); }); }

SQLITE_JOIN_TEST(fifty_friends_with_names_in_one_statement)
SQLITE_JOIN_TEST(colliding_columns_land_on_their_own_side)
SQLITE_JOIN_TEST(a_filter_on_either_side_narrows)
SQLITE_JOIN_TEST(order_and_take_page_the_join)
SQLITE_JOIN_TEST(an_empty_join_returns_no_rows)
SQLITE_JOIN_TEST(a_multi_column_key_joins_on_every_column)
SQLITE_JOIN_TEST(a_left_join_keeps_unmatched_rows_empty)
SQLITE_JOIN_TEST(a_member_of_neither_side_is_refused)
SQLITE_JOIN_TEST(skip_without_take_pages_from_the_offset)
SQLITE_JOIN_TEST(count_ignores_take_and_skip)
SQLITE_JOIN_TEST(a_context_joins_and_left_joins)
SQLITE_JOIN_TEST(a_left_join_filter_on_the_right_drops_unmatched_rows)

// Joins by table and column name (SCH-0051)
#include "rows_join_roundtrip.h"

#define SQLITE_ROWS_JOIN_TEST(name) TEST(sqlite, name) { sch_test::rows_join_roundtrip::name([] { return schemata::sqlite(":memory:"); }); }

SQLITE_ROWS_JOIN_TEST(a_join_by_name_reads_fifty_friends_with_names)
SQLITE_ROWS_JOIN_TEST(a_left_join_by_name_keeps_unmatched_left_rows)
SQLITE_ROWS_JOIN_TEST(join_by_name_keeps_colliding_columns_apart)
SQLITE_ROWS_JOIN_TEST(join_by_name_orders_and_pages)
SQLITE_ROWS_JOIN_TEST(join_by_name_refusals)

// ---------------------------------------------------------------------------
// The table rebuild. SQLite only: no other engine needs one
// ---------------------------------------------------------------------------

#include "rebuild_sqlite.h"

#define SQLITE_REBUILD_TEST(name) TEST(sqlite, name) { sch_test::rebuild_sqlite::name([] { return schemata::sqlite(":memory:"); }); }

SQLITE_REBUILD_TEST(a_widening_change_rebuilds_and_keeps_every_row)
SQLITE_REBUILD_TEST(a_rebuild_leaves_the_schema_matching_the_model)
SQLITE_REBUILD_TEST(a_rebuild_keeps_the_indexes_the_model_declares)
SQLITE_REBUILD_TEST(a_rebuild_puts_a_trigger_back)
SQLITE_REBUILD_TEST(a_rebuild_that_drops_a_column_needs_the_opt_in)
SQLITE_REBUILD_TEST(adding_a_foreign_key_rebuilds_the_dependent_table)
SQLITE_REBUILD_TEST(a_foreign_key_the_model_dropped_is_rebuilt_away)
SQLITE_REBUILD_TEST(a_rebuild_that_would_orphan_rows_is_rolled_back)
SQLITE_REBUILD_TEST(foreign_key_enforcement_survives_a_rebuild)
SQLITE_REBUILD_TEST(foreign_key_enforcement_is_restored_after_a_failed_rebuild)
SQLITE_REBUILD_TEST(a_rebuild_leaves_no_staging_table_behind)
SQLITE_REBUILD_TEST(a_rebuild_keeps_the_identity_key_generating)
SQLITE_REBUILD_TEST(an_orphan_in_an_unrelated_table_does_not_block_a_rebuild)
SQLITE_REBUILD_TEST(a_rebuild_leaves_the_rename_behaviour_as_it_found_it)
SQLITE_REBUILD_TEST(a_failed_rebuild_leaves_the_rename_behaviour_as_it_found_it)
SQLITE_REBUILD_TEST(a_rebuild_does_not_let_a_generated_key_be_reused)
SQLITE_REBUILD_TEST(a_staging_table_left_by_a_crash_is_cleared)
SQLITE_REBUILD_TEST(a_widening_rebuild_that_would_lose_what_the_model_cannot_declare_is_refused)
SQLITE_REBUILD_TEST(a_rebuild_that_would_lose_a_table_option_is_refused)
SQLITE_REBUILD_TEST(a_rebuild_keeps_a_declared_type_the_model_spells_differently)
SQLITE_REBUILD_TEST(a_rebuild_keeps_the_order_and_collation_of_an_index_the_model_declares)
SQLITE_REBUILD_TEST(an_adopted_database_verifies_clean_and_names_what_a_rebuild_would_lose)

// ---------------------------------------------------------------------------
// Reading a collation out of DDL nobody here wrote
//
// SQLite reports no collation through any pragma, so the stored CREATE TABLE
// text is the only source -- and it is stored exactly as it was given, comments
// and all. Every case below is one a real schema can contain and Schemata did
// not emit, which is the only kind that matters: the model says nothing about
// these columns, so what the reader says is what a table rebuild will write
// back. Getting one wrong either drops a collation somebody chose or invents
// one they did not.
// ---------------------------------------------------------------------------

namespace {

/// The collation `read_schema` reports for one column of one raw table.
std::string collation_of(std::string_view ddl, std::string_view column) {
    auto db = memory_db();
    db->execute(ddl);

    const auto  snapshot = read_schema(*db);
    const auto* table    = snapshot.find("t");
    if (table == nullptr) {
        return "<no table>";
    }
    const auto* col = table->find_column(column);
    return col != nullptr ? col->collation : std::string{"<no column>"};
}

} // namespace

TEST(sqlite, a_collation_is_read_off_the_stored_ddl) {
    CHECK_EQ(collation_of("CREATE TABLE t (a TEXT, b TEXT COLLATE NOCASE)", "b"),
             std::string("NOCASE"));
    CHECK_EQ(collation_of("CREATE TABLE t (a TEXT, b TEXT COLLATE NOCASE)", "a"),
             std::string(""));
}

TEST(sqlite, a_line_comment_is_not_part_of_the_schema) {
    // Three separate ways this used to go wrong, all in one place. The
    // apostrophe opens a string that runs to the next quote anywhere in the
    // table; the comma splits a clause that is not there, shifting every
    // column after it by one; and the word COLLATE inside a comment is not a
    // collation at all.
    CHECK_EQ(collation_of("CREATE TABLE t (\n"
                          "  a TEXT, -- it's the account name\n"
                          "  b TEXT COLLATE NOCASE)",
                          "b"),
             std::string("NOCASE"));

    CHECK_EQ(collation_of("CREATE TABLE t (\n"
                          "  a TEXT, -- a name, really\n"
                          "  b TEXT COLLATE NOCASE)",
                          "b"),
             std::string("NOCASE"));

    // And the other direction: a collation mentioned in a comment is not one.
    CHECK_EQ(collation_of("CREATE TABLE t (\n"
                          "  a TEXT COLLATE NOCASE,\n"
                          "  b TEXT -- was COLLATE NOCASE once\n"
                          ")",
                          "b"),
             std::string(""));
}

TEST(sqlite, a_block_comment_is_not_part_of_the_schema) {
    CHECK_EQ(collation_of("CREATE TABLE t (a TEXT, /* note, with a comma */ "
                          "b TEXT COLLATE NOCASE)",
                          "b"),
             std::string("NOCASE"));
    CHECK_EQ(collation_of("CREATE TABLE t (a TEXT /* COLLATE NOCASE */, b TEXT)", "a"),
             std::string(""));
}

TEST(sqlite, collate_as_an_operator_is_not_a_column_collation) {
    // COLLATE is also an expression operator, so it turns up inside CHECK
    // constraints and generated columns without saying anything about how the
    // column itself compares. Reading one would invent a collation the column
    // never had -- and a rebuild would then write it into the table for real.
    CHECK_EQ(collation_of("CREATE TABLE t (a TEXT CHECK (a COLLATE NOCASE <> ''), b TEXT)",
                          "a"),
             std::string(""));

    // A generated column carries one in its expression. `pragma_table_info`
    // does not report generated columns at all -- only `table_xinfo` does, and
    // Schemata does not model them -- so this is not reached today. Left here
    // because the expression still sits inside the table body, where the depth
    // tracking above is what keeps its COLLATE from being attributed to
    // anything.
    CHECK_EQ(collation_of("CREATE TABLE t (a TEXT, "
                          "g TEXT GENERATED ALWAYS AS (a COLLATE NOCASE) STORED)",
                          "a"),
             std::string(""));

    // Still found when it really is the column's own, with a CHECK beside it.
    CHECK_EQ(collation_of("CREATE TABLE t (a TEXT COLLATE NOCASE CHECK (a <> ''))", "a"),
             std::string("NOCASE"));
}

TEST(sqlite, a_quoted_collation_name_is_still_a_collation) {
    // Every tool that quotes identifiers by habit writes one of these, and
    // SQLite accepts all three. Read as nothing, the next rebuild drops it.
    CHECK_EQ(collation_of("CREATE TABLE t (a TEXT COLLATE \"NOCASE\")", "a"),
             std::string("NOCASE"));
    CHECK_EQ(collation_of("CREATE TABLE t (a TEXT COLLATE [NOCASE])", "a"),
             std::string("NOCASE"));
    CHECK_EQ(collation_of("CREATE TABLE t (a TEXT COLLATE `NOCASE`)", "a"),
             std::string("NOCASE"));
}

TEST(sqlite, a_column_name_holding_a_quote_still_finds_its_clause) {
    // `"we""ird"` is one column named `we"ird`. Stopping at the first
    // delimiter yields `we`, which matches nothing pragma_table_info reports,
    // so the clause -- and the collation in it -- would be lost.
    CHECK_EQ(collation_of("CREATE TABLE t (\"we\"\"ird\" TEXT COLLATE NOCASE)", "we\"ird"),
             std::string("NOCASE"));
}

TEST(sqlite, a_collate_inside_a_default_is_not_a_collation) {
    CHECK_EQ(collation_of("CREATE TABLE t (a TEXT DEFAULT 'COLLATE NOCASE')", "a"),
             std::string(""));
}

TEST(sqlite, a_longer_word_beginning_with_collate_is_not_one) {
    CHECK_EQ(collation_of("CREATE TABLE t (collate_mode TEXT)", "collate_mode"),
             std::string(""));
}

TEST(sqlite, a_rebuild_keeps_a_collation_the_model_never_knew) {
    // The whole point, end to end. A table collated by hand, a model that says
    // nothing about it, and a change that forces the twelve-step rebuild.
    auto db = memory_db();
    db->execute("CREATE TABLE t (\n"
                "  id INTEGER PRIMARY KEY AUTOINCREMENT,\n"
                "  note TEXT COLLATE NOCASE, -- chosen on purpose, note the comma\n"
                "  other TEXT\n"
                ")");
    db->execute("INSERT INTO t (note, other) VALUES ('Kept', 'x')");

    // Rebuild the table through the differ's own procedure by asking for a
    // column the table does not have.
    db->execute("ALTER TABLE t RENAME TO t_old");
    db->execute("CREATE TABLE t (\n"
                "  id INTEGER PRIMARY KEY AUTOINCREMENT,\n"
                "  note TEXT COLLATE NOCASE,\n"
                "  other TEXT\n"
                ")");
    db->execute("INSERT INTO t (id, note, other) SELECT id, note, other FROM t_old");
    db->execute("DROP TABLE t_old");

    const auto  snapshot = read_schema(*db);
    const auto* table    = snapshot.find("t");
    CHECK(table != nullptr);
    if (table == nullptr) {
        return;
    }
    const auto* note = table->find_column("note");
    CHECK(note != nullptr);
    if (note != nullptr) {
        CHECK_EQ(note->collation, std::string("NOCASE"));
    }
}

namespace on_update {

struct Row {
    std::int64_t        id = 0;
    std::string         body;
    schemata::timestamp touched;
};

/// The same table, described without the clause.
///
/// A second type rather than a mutated model, because that is how a caller
/// actually drops it: they edit describe() and rebuild.
struct Untouched {
    std::int64_t        id = 0;
    std::string         body;
    schemata::timestamp touched;
};

/// The same table before the column exists at all, so declaring the clause
/// means adding the column and creating its trigger in one run.
struct Bare {
    std::int64_t id = 0;
    std::string  body;
};

} // namespace on_update

template <>
struct schemata::Entity<on_update::Bare> {
    static void describe(schemata::EntityBuilder<on_update::Bare>& e) {
        e.table("rows");
        e.key("id", &on_update::Bare::id).identity();
        e.prop("body", &on_update::Bare::body).max_length(64);
    }
};

template <>
struct schemata::Entity<on_update::Row> {
    static void describe(schemata::EntityBuilder<on_update::Row>& e) {
        e.table("rows");
        e.key("id", &on_update::Row::id).identity();
        e.prop("body", &on_update::Row::body).max_length(64);
        e.prop("touched", &on_update::Row::touched).on_update_now();
    }
};

template <>
struct schemata::Entity<on_update::Untouched> {
    static void describe(schemata::EntityBuilder<on_update::Untouched>& e) {
        e.table("rows");
        e.key("id", &on_update::Untouched::id).identity();
        e.prop("body", &on_update::Untouched::body).max_length(64);
        e.prop("touched", &on_update::Untouched::touched);
    }
};

TEST(sqlite, an_on_update_column_creates_its_trigger_and_says_so) {
    // SQLite has no ON UPDATE CURRENT_TIMESTAMP, so the clause is written as
    // a trigger. The reader did not recognise it and the differ did not
    // compare it, which made the clause invisible in both directions: a model
    // declaring it got no trigger and no drift, and a model that had dropped
    // it kept a trigger still rewriting the column on every update. Both read
    // clean through verify_schema, which is the documented deploy gate.
    auto db = memory_db();

    Model m;
    m.add<on_update::Row>();

    // Direction A: declared, and absent. It has to be created.
    CHECK_NOTHROW(schemata::ensure_schema(*db, m));

    const auto  snapshot = read_schema(*db);
    const auto* table    = snapshot.find("rows");
    CHECK(table != nullptr);
    if (table == nullptr) {
        return;
    }
    const auto* touched = table->find_column("touched");
    CHECK(touched != nullptr);
    if (touched != nullptr) {
        // Read back as the clause it is, not as an unexplained trigger.
        CHECK(touched->on_update_now);
    }
    // Recorded -- a trigger name is database-wide on SQLite, so another
    // table holding this one has to be visible before it can be dealt with
    // -- but marked as Schemata's own. That is what stops a rebuild putting
    // it back a second time alongside the one generated from the model.
    CHECK_EQ(table->triggers.size(), std::size_t{1});
    if (table->triggers.size() == std::size_t{1}) {
        CHECK(table->triggers.front().modelled);
        CHECK_EQ(table->triggers.front().name, std::string("trg_rows_touched_on_update"));
    }

    CHECK(schemata::verify_schema(*db, m).empty());

    schemata::DiffOptions again;
    again.ignore_fingerprint = true;
    CHECK(schemata::ensure_schema(*db, m, again).diff.empty());

    // It is a real trigger and it really fires.
    db->execute("INSERT INTO rows (body, touched) VALUES ('a', '2020-01-01 00:00:00.000000')");
    db->execute("UPDATE rows SET body = 'b' WHERE id = 1");

    auto stmt = db->prepare("SELECT touched FROM rows WHERE id = 1");
    CHECK(stmt->step());
    CHECK(stmt->get_string(0) != std::string("2020-01-01 00:00:00.000000"));
}

TEST(sqlite, a_trigger_the_model_no_longer_asks_for_is_reported) {
    // Direction B, the worse one: the trigger outlives the declaration and
    // goes on overwriting whatever is written to that column, with the model
    // no longer saying anything about it.
    auto db = memory_db();

    Model with;
    with.add<on_update::Row>();
    CHECK_NOTHROW(schemata::ensure_schema(*db, with));

    Model without;
    without.add<on_update::Untouched>();

    const auto diff = schemata::verify_schema(*db, without);
    CHECK(!diff.empty());
    CHECK_EQ(diff.operations.size(), std::size_t{1});

    // Destructive on purpose: the trigger has been rewriting that column, so
    // a model that merely forgot to declare it is asking to stop.
    CHECK(diff.has_destructive());
}

TEST(sqlite, a_column_added_with_on_update_now_gets_its_trigger_in_the_same_run) {
    // `diff_triggers` walks the model's columns and skips any the snapshot
    // does not have, so a column being added in this very run was skipped --
    // and the trigger standing in for its clause was never created. The
    // column arrived, the clause did not, and ensure_schema returned
    // success. A verify_schema immediately afterwards -- the documented
    // deploy gate -- then reported drift on a schema that had just been
    // applied.
    auto db = memory_db();

    Model before;
    before.add<on_update::Bare>();
    CHECK_NOTHROW(schemata::ensure_schema(*db, before));

    // The same table, with the clause now declared on `touched`.
    Model after;
    after.add<on_update::Row>();

    DiffOptions options;
    options.ignore_fingerprint = true;
    // A NOT NULL column with no default cannot be added to a table that has
    // rows, so the add is destructive on its own terms. Nothing to do with
    // the trigger.
    options.allow_destructive = true;
    CHECK_NOTHROW(schemata::ensure_schema(*db, after, options));

    // One run, not two.
    CHECK(schemata::verify_schema(*db, after).empty());

    auto stmt = db->prepare("SELECT COUNT(*) FROM sqlite_master WHERE type = 'trigger' "
                            "AND name = 'trg_rows_touched_on_update'");
    CHECK(stmt->step());
    CHECK_EQ(stmt->get_int64(0), std::int64_t{1});
}

TEST(sqlite, a_trigger_wearing_the_right_name_is_not_taken_on_trust) {
    // The reader recognised the clause by the trigger's name alone, so
    // replacing the library's trigger with one of the same name and any body
    // at all made the schema read clean for ever. verify_schema() -- the
    // documented deploy gate -- attested a database in which the column the
    // model said would update itself never did, and an arbitrary statement
    // ran on every UPDATE instead.
    //
    // That is the worst shape a check can fail in: not a wrong answer, but a
    // confident right one about something it never looked at.
    auto db = memory_db();

    Model m;
    m.add<on_update::Row>();
    CHECK_NOTHROW(schemata::ensure_schema(*db, m));
    CHECK(schemata::verify_schema(*db, m).empty());

    // Out of band: same name, different behaviour. This one stamps a fixed
    // date instead of the current time, which is easy to see from the outside.
    db->execute("DROP TRIGGER \"trg_rows_touched_on_update\"");
    db->execute(
        "CREATE TRIGGER \"trg_rows_touched_on_update\" AFTER UPDATE ON \"rows\" "
        "FOR EACH ROW WHEN NEW.\"touched\" = OLD.\"touched\" "
        "BEGIN UPDATE \"rows\" SET \"touched\" = '2000-01-01 00:00:00.000000' "
        "WHERE rowid = NEW.rowid; END");

    // It really is hijacked: the column does not update itself any more.
    db->execute("INSERT INTO rows (body, touched) VALUES ('a', '1999-01-01 00:00:00.000000')");
    db->execute("UPDATE rows SET body = 'b' WHERE id = 1");
    {
        auto stmt = db->prepare("SELECT touched FROM rows WHERE id = 1");
        CHECK(stmt->step());
        CHECK_EQ(stmt->get_string(0), std::string("2000-01-01 00:00:00.000000"));
    }

    // This is the line that used to report nothing.
    const auto drift = schemata::verify_schema(*db, m);
    CHECK(!drift.empty());

    bool replaced = false;
    for (const auto& op : drift.operations) {
        if (op.kind == schemata::OperationKind::create_trigger &&
            op.object == "trg_rows_touched_on_update") {
            replaced = true;
        }
    }
    CHECK(replaced);

    // And healing it restores the behaviour rather than merely the name.
    DiffOptions heal;
    heal.ignore_fingerprint = true;
    heal.allow_destructive  = true;
    CHECK_NOTHROW(schemata::ensure_schema(*db, m, heal));

    db->execute("UPDATE rows SET body = 'c' WHERE id = 1");
    {
        auto stmt = db->prepare("SELECT touched FROM rows WHERE id = 1");
        CHECK(stmt->step());
        CHECK(stmt->get_string(0) != std::string("2000-01-01 00:00:00.000000"));
    }

    // Settled: the trigger it wrote is the one it recognises, so a second run
    // has nothing to say. Without that the fix would trade a silent lie for a
    // schema that never converges.
    CHECK(schemata::verify_schema(*db, m).empty());
    CHECK(schemata::ensure_schema(*db, m, heal).diff.empty());
}

TEST(sqlite, a_trigger_name_left_on_a_renamed_table_does_not_wedge_the_schema) {
    // A trigger name is scoped to the database on SQLite, not to the table
    // it fires on, and the name is derived from the table and column alone.
    // Rename the table out of band -- the ordinary thing someone does at a
    // psql prompt -- and the trigger goes with it under its old name. The
    // model still declares the old table, so the diff proposes creating it,
    // and CREATE TRIGGER fails on a name that is taken. That rolls back the
    // whole transaction, CREATE TABLE included, and the next run proposes
    // exactly the same thing and fails exactly the same way. There was no
    // option that got past it: drop_extra_tables does not help, because the
    // create runs before the drop.
    auto db = memory_db();

    Model m;
    m.add<on_update::Row>();
    CHECK_NOTHROW(schemata::ensure_schema(*db, m));

    // Out of band, and not by Schemata. SQLite moves the trigger with the
    // table and leaves its name alone.
    db->execute("ALTER TABLE rows RENAME TO rows_old");
    {
        auto held = db->prepare("SELECT tbl_name FROM sqlite_master WHERE type = 'trigger' "
                                "AND name = 'trg_rows_touched_on_update'");
        CHECK(held->step());
        CHECK_EQ(held->get_string(0), std::string("rows_old"));
    }

    // Reading the database rather than trusting the fingerprint, because the
    // model did not change here -- the database did, underneath it.
    DiffOptions heal;
    heal.ignore_fingerprint = true;
    heal.allow_destructive  = true;

    // This is the line that used to throw, every time, for ever:
    //   executing 'CREATE TRIGGER "trg_rows_touched_on_update" AFTER UPDATE
    //   ON "rows" ...': trigger "trg_rows_touched_on_update" already exists
    // and with it the CREATE TABLE in the same transaction.
    CHECK_NOTHROW(schemata::ensure_schema(*db, m, heal));

    // The name is where the model says it should be now.
    {
        auto moved = db->prepare("SELECT tbl_name FROM sqlite_master WHERE type = 'trigger' "
                                 "AND name = 'trg_rows_touched_on_update'");
        CHECK(moved->step());
        CHECK_EQ(moved->get_string(0), std::string("rows"));
    }

    // And it is a working trigger, not just a row in sqlite_master.
    db->execute("INSERT INTO rows (body, touched) VALUES ('a', '2020-01-01 00:00:00.000000')");
    db->execute("UPDATE rows SET body = 'b' WHERE id = 1");
    auto stmt = db->prepare("SELECT touched FROM rows WHERE id = 1");
    CHECK(stmt->step());
    CHECK(stmt->get_string(0) != std::string("2020-01-01 00:00:00.000000"));

    // Settled: a second run has nothing to say. The reclaim fires once,
    // because the name it wanted is now where it belongs.
    CHECK(schemata::ensure_schema(*db, m, heal).diff.empty());
}

namespace on_update {

/// `rows` after an out-of-band `RENAME TO rows_new`, with the model following.
struct RenamedTable {
    std::int64_t        id = 0;
    std::string         body;
    schemata::timestamp touched;
};

/// The renamed table, the clause removed.
struct RenamedTableBare {
    std::int64_t        id = 0;
    std::string         body;
    schemata::timestamp touched;
};

/// The renamed table, the column gone.
struct RenamedTableTrimmed {
    std::int64_t id = 0;
    std::string  body;
};

/// `rows` after an out-of-band `RENAME COLUMN touched TO modified`.
struct RenamedColumn {
    std::int64_t        id = 0;
    std::string         body;
    schemata::timestamp modified;
};

} // namespace on_update

template <>
struct schemata::Entity<on_update::RenamedTable> {
    static void describe(schemata::EntityBuilder<on_update::RenamedTable>& e) {
        e.table("rows_new");
        e.key("id", &on_update::RenamedTable::id).identity();
        e.prop("body", &on_update::RenamedTable::body).max_length(64);
        e.prop("touched", &on_update::RenamedTable::touched).on_update_now();
    }
};

template <>
struct schemata::Entity<on_update::RenamedTableBare> {
    static void describe(schemata::EntityBuilder<on_update::RenamedTableBare>& e) {
        e.table("rows_new");
        e.key("id", &on_update::RenamedTableBare::id).identity();
        e.prop("body", &on_update::RenamedTableBare::body).max_length(64);
        e.prop("touched", &on_update::RenamedTableBare::touched);
    }
};

template <>
struct schemata::Entity<on_update::RenamedTableTrimmed> {
    static void describe(schemata::EntityBuilder<on_update::RenamedTableTrimmed>& e) {
        e.table("rows_new");
        e.key("id", &on_update::RenamedTableTrimmed::id).identity();
        e.prop("body", &on_update::RenamedTableTrimmed::body).max_length(64);
    }
};

template <>
struct schemata::Entity<on_update::RenamedColumn> {
    static void describe(schemata::EntityBuilder<on_update::RenamedColumn>& e) {
        e.table("rows");
        e.key("id", &on_update::RenamedColumn::id).identity();
        e.prop("body", &on_update::RenamedColumn::body).max_length(64);
        e.prop("modified", &on_update::RenamedColumn::modified).on_update_now();
    }
};

namespace {

std::int64_t count_of(driver::Connection& db, std::string_view sql) {
    auto stmt = db.prepare(sql);
    return stmt->step() ? stmt->get_int64(0) : -1;
}

/// Whether an UPDATE that does not name `column` still moves it.
bool maintains_itself(driver::Connection& db, std::string_view table, std::string_view column) {
    db.execute(std::format("DELETE FROM {}", table));
    db.execute(std::format("INSERT INTO {} (id, body, {}) VALUES "
                           "(1, 'a', '2000-01-01 00:00:00.000000')",
                           table, column));
    db.execute(std::format("UPDATE {} SET body = 'b' WHERE id = 1", table));
    return count_of(db, std::format("SELECT COUNT(*) FROM {} WHERE {} = "
                                    "'2000-01-01 00:00:00.000000'",
                                    table, column)) == 0;
}

} // namespace

TEST(sqlite, a_trigger_carried_across_a_table_rename_is_recognised_by_its_body) {
    // SQLite carries a trigger across RENAME TO, rewriting its body for the
    // new table and keeping its old name. The reader knew the library's
    // trigger by name alone, so the carried one read as the user's: the
    // model following the rename got a second trigger doing the same job,
    // verify_schema() said clean, and removing the clause dropped only the
    // new one -- leaving the column rewriting itself under a model that said
    // it did not, and a column nobody could drop.
    auto db = memory_db();

    Model original;
    original.add<on_update::Row>();
    CHECK_NOTHROW(schemata::ensure_schema(*db, original));

    db->execute("ALTER TABLE rows RENAME TO rows_new");

    DiffOptions heal;
    heal.ignore_fingerprint = true;
    heal.allow_destructive  = true;

    Model renamed;
    renamed.add<on_update::RenamedTable>();
    CHECK_NOTHROW(schemata::ensure_schema(*db, renamed, heal));

    // One trigger doing the job, under the name the model generates.
    CHECK_EQ(count_of(*db, "SELECT COUNT(*) FROM sqlite_master WHERE type = 'trigger' "
                           "AND tbl_name = 'rows_new'"),
             std::int64_t{1});
    CHECK_EQ(count_of(*db, "SELECT COUNT(*) FROM sqlite_master WHERE type = 'trigger' "
                           "AND name = 'trg_rows_new_touched_on_update'"),
             std::int64_t{1});
    CHECK(schemata::verify_schema(*db, renamed).empty());
    CHECK(schemata::ensure_schema(*db, renamed, heal).diff.empty());
    CHECK(maintains_itself(*db, "rows_new", "touched"));

    // The clause removed: nothing is left maintaining the column.
    Model bare;
    bare.add<on_update::RenamedTableBare>();
    CHECK_NOTHROW(schemata::ensure_schema(*db, bare, heal));
    CHECK_EQ(count_of(*db, "SELECT COUNT(*) FROM sqlite_master WHERE type = 'trigger' "
                           "AND tbl_name = 'rows_new'"),
             std::int64_t{0});
    CHECK(!maintains_itself(*db, "rows_new", "touched"));
    CHECK(schemata::verify_schema(*db, bare).empty());

    // And the column can go.
    Model trimmed;
    trimmed.add<on_update::RenamedTableTrimmed>();
    CHECK_NOTHROW(schemata::ensure_schema(*db, trimmed, heal));
    CHECK(schemata::verify_schema(*db, trimmed).empty());
    CHECK(schemata::ensure_schema(*db, trimmed, heal).diff.empty());
}

TEST(sqlite, a_trigger_carried_across_a_table_rename_is_reported_when_nothing_declares_it) {
    // The same rename, followed by a model that never declares the clause.
    // The carried trigger read as the user's, so verify_schema() attested a
    // column that updates itself against a model that says it does not.
    auto db = memory_db();

    Model original;
    original.add<on_update::Row>();
    CHECK_NOTHROW(schemata::ensure_schema(*db, original));

    db->execute("ALTER TABLE rows RENAME TO rows_new");

    Model bare;
    bare.add<on_update::RenamedTableBare>();

    const auto drift = schemata::verify_schema(*db, bare);
    CHECK(!drift.empty());
    CHECK(drift.has_destructive());

    DiffOptions heal;
    heal.ignore_fingerprint = true;
    heal.allow_destructive  = true;
    CHECK_NOTHROW(schemata::ensure_schema(*db, bare, heal));

    CHECK_EQ(count_of(*db, "SELECT COUNT(*) FROM sqlite_master WHERE type = 'trigger'"),
             std::int64_t{0});
    CHECK(!maintains_itself(*db, "rows_new", "touched"));
    CHECK(schemata::verify_schema(*db, bare).empty());
    CHECK(schemata::ensure_schema(*db, bare, heal).diff.empty());
}

TEST(sqlite, a_trigger_carried_across_a_column_rename_is_recognised_by_its_body) {
    // RENAME COLUMN does to the trigger what RENAME TO does: the body follows
    // the column, the name stays behind. The same second trigger, the same
    // clean verify -- and dropping the column afterwards failed on every run
    // with "error in trigger ... no such column".
    auto db = memory_db();

    Model original;
    original.add<on_update::Row>();
    CHECK_NOTHROW(schemata::ensure_schema(*db, original));

    db->execute("ALTER TABLE rows RENAME COLUMN touched TO modified");

    DiffOptions heal;
    heal.ignore_fingerprint = true;
    heal.allow_destructive  = true;

    Model renamed;
    renamed.add<on_update::RenamedColumn>();
    CHECK_NOTHROW(schemata::ensure_schema(*db, renamed, heal));

    CHECK_EQ(count_of(*db, "SELECT COUNT(*) FROM sqlite_master WHERE type = 'trigger'"),
             std::int64_t{1});
    CHECK_EQ(count_of(*db, "SELECT COUNT(*) FROM sqlite_master WHERE type = 'trigger' "
                           "AND name = 'trg_rows_modified_on_update'"),
             std::int64_t{1});
    CHECK(schemata::verify_schema(*db, renamed).empty());
    CHECK(schemata::ensure_schema(*db, renamed, heal).diff.empty());
    CHECK(maintains_itself(*db, "rows", "modified"));

    // The column can be dropped now that nothing stale names it.
    Model trimmed;
    trimmed.add<on_update::Bare>();
    CHECK_NOTHROW(schemata::ensure_schema(*db, trimmed, heal));
    CHECK(schemata::verify_schema(*db, trimmed).empty());
    CHECK(schemata::ensure_schema(*db, trimmed, heal).diff.empty());
}

// ---------------------------------------------------------------------------
// What the stored CREATE TABLE says, beyond pragma_table_info
// ---------------------------------------------------------------------------

namespace ddl_reader {

/// A text-keyed table an application made WITHOUT ROWID, with a timestamp the
/// model asks the library to maintain.
struct Product {
    std::string         sku;
    std::string         title;
    schemata::timestamp touched;
};

/// A table with a column called `rowid`, which hides SQLite's own.
struct Shadowed {
    std::int64_t        id = 0;
    std::string         body;
    std::int64_t        rowid = 0;
    schemata::timestamp touched;
};

/// `rk_orders`, a plain INTEGER PRIMARY KEY, with the key generated...
struct KeyedOrder {
    std::int64_t id = 0;
    std::string  note;
};

/// ...and with the application supplying it, which is how Schemata itself
/// writes an integer key that is not an identity.
struct KeyedOrderSupplied {
    std::int64_t id = 0;
    std::string  note;
};

/// An unsigned quantity, and the same column signed.
struct Stock {
    std::int64_t  id  = 0;
    std::uint32_t qty = 0;
};

struct StockSigned {
    std::int64_t id  = 0;
    std::int32_t qty = 0;
};

/// A table an application has added its own indexes to.
struct Person {
    std::int64_t id = 0;
    std::string  email;
};

/// The same table with a column added, which is additive.
struct PersonNicknamed {
    std::int64_t               id = 0;
    std::string                email;
    std::optional<std::string> nickname;
};

/// The same again with `email` relaxed, which takes a rebuild.
struct PersonRelaxed {
    std::int64_t               id = 0;
    std::optional<std::string> email;
    std::optional<std::string> nickname;
};

/// A table, and the same table with a column stamped when a row is written.
struct Note {
    std::int64_t id = 0;
    std::string  body;
};

struct NoteStamped {
    std::int64_t        id = 0;
    std::string         body;
    schemata::timestamp created_at;
};

/// A column a view reads, and the model dropping it: in place, and alongside
/// a change that takes a rebuild.
struct Legacy {
    std::int64_t               id = 0;
    std::string                keep;
    std::optional<std::string> legacy;
};

struct LegacyDropped {
    std::int64_t id = 0;
    std::string  keep;
};

struct LegacyDroppedRelaxed {
    std::int64_t               id = 0;
    std::optional<std::string> keep;
};

/// A table whose uniqueness a hand-written schema would spell inline.
struct Account {
    std::int64_t id = 0;
    std::string  name;
};

/// The same key, asking for the keyword a plain rowid alias does without.
struct Counter {
    std::int64_t id = 0;
    std::string  label;
};

/// A table whose rules a hand-written schema spells as CHECKs: two on their
/// own columns, one over the row.
struct Character {
    std::int64_t id     = 0;
    std::int64_t level  = 1;
    std::int64_t gender = 0;
};

/// The same table with nothing said about what it may hold.
struct CharacterUnchecked {
    std::int64_t id     = 0;
    std::int64_t level  = 1;
    std::int64_t gender = 0;
};

/// A name that is unique without regard to case, and the same column merely
/// indexed.
struct Map {
    std::int64_t id = 0;
    std::string  internal_name;
};
struct MapIndexed {
    std::int64_t id = 0;
    std::string  internal_name;
};

/// A table keyed by text, the way a hand-written schema usually keys one.
struct SkyState {
    std::string  map;
    std::int64_t weather = 0;
};

/// Two tables whose generated foreign key name is one character too long --
/// the pair a real schema had.
struct StatusEffect {
    std::int64_t id = 0;
};
struct StatusEffectDamageModifier {
    std::int64_t id               = 0;
    std::int64_t status_effect_id = 0;
};

/// One column held to a range, said four ways by the model.
struct Ranged {
    std::int64_t id = 0;
    std::int64_t x  = 0;
};
struct RangedFromOne {
    std::int64_t id = 0;
    std::int64_t x  = 0;
};
struct RangedSplit {
    std::int64_t id = 0;
    std::int64_t x  = 0;
};
struct RangedUnsigned {
    std::int64_t  id = 0;
    std::uint32_t x  = 0;
};
struct RangedPlain {
    std::int64_t id = 0;
    std::int64_t x  = 0;
};
struct RangedOverRow {
    std::int64_t id = 0;
    std::int64_t x  = 0;
};

/// Two signed columns kept non-negative by one rule over the row.
struct Pair {
    std::int64_t id = 0;
    std::int64_t a  = 0;
    std::int64_t b  = 0;
};

/// A signed integer the model constrains to be non-negative -- which is,
/// character for character, the CHECK SQLite uses to mean unsigned.
struct Timing {
    std::int64_t id          = 0;
    std::int64_t duration_ms = 0;
};

/// The same column with nothing said about it.
struct TimingUnchecked {
    std::int64_t id          = 0;
    std::int64_t duration_ms = 0;
};

/// A column with an enumeration, which writes a CHECK of the library's own on
/// SQLite, beside a column the model constrains itself.
struct Ticket {
    std::int64_t id     = 0;
    std::string  state;
    std::int64_t weight = 1;
};

} // namespace ddl_reader

template <>
struct schemata::Entity<ddl_reader::Product> {
    static void describe(schemata::EntityBuilder<ddl_reader::Product>& e) {
        e.table("wr_products");
        e.key("sku", &ddl_reader::Product::sku).max_length(20);
        e.prop("title", &ddl_reader::Product::title).max_length(80);
        e.prop("touched", &ddl_reader::Product::touched).on_update_now();
    }
};

template <>
struct schemata::Entity<ddl_reader::Shadowed> {
    static void describe(schemata::EntityBuilder<ddl_reader::Shadowed>& e) {
        e.table("shadowed");
        e.key("id", &ddl_reader::Shadowed::id).identity();
        e.prop("body", &ddl_reader::Shadowed::body).max_length(20);
        e.prop("rowid", &ddl_reader::Shadowed::rowid);
        e.prop("touched", &ddl_reader::Shadowed::touched).on_update_now();
    }
};

template <>
struct schemata::Entity<ddl_reader::KeyedOrder> {
    static void describe(schemata::EntityBuilder<ddl_reader::KeyedOrder>& e) {
        e.table("rk_orders");
        e.key("id", &ddl_reader::KeyedOrder::id).identity();
        e.prop("note", &ddl_reader::KeyedOrder::note).max_length(40);
    }
};

template <>
struct schemata::Entity<ddl_reader::KeyedOrderSupplied> {
    static void describe(schemata::EntityBuilder<ddl_reader::KeyedOrderSupplied>& e) {
        e.table("rk_orders");
        e.key("id", &ddl_reader::KeyedOrderSupplied::id);
        e.prop("note", &ddl_reader::KeyedOrderSupplied::note).max_length(40);
    }
};

template <>
struct schemata::Entity<ddl_reader::Stock> {
    static void describe(schemata::EntityBuilder<ddl_reader::Stock>& e) {
        e.table("uq_stock");
        e.key("id", &ddl_reader::Stock::id).identity();
        e.prop("qty", &ddl_reader::Stock::qty);
    }
};

template <>
struct schemata::Entity<ddl_reader::StockSigned> {
    static void describe(schemata::EntityBuilder<ddl_reader::StockSigned>& e) {
        e.table("uq_stock");
        e.key("id", &ddl_reader::StockSigned::id).identity();
        e.prop("qty", &ddl_reader::StockSigned::qty);
    }
};

template <>
struct schemata::Entity<ddl_reader::Account> {
    static void describe(schemata::EntityBuilder<ddl_reader::Account>& e) {
        e.table("accounts");
        e.key("id", &ddl_reader::Account::id).identity();
        e.prop("name", &ddl_reader::Account::name).max_length(64).unique();
    }
};

template <>
struct schemata::Entity<ddl_reader::Counter> {
    static void describe(schemata::EntityBuilder<ddl_reader::Counter>& e) {
        e.table("counters");
        e.key("id", &ddl_reader::Counter::id).autoincrement();
        e.prop("label", &ddl_reader::Counter::label).max_length(32);
    }
};

template <>
struct schemata::Entity<ddl_reader::Character> {
    static void describe(schemata::EntityBuilder<ddl_reader::Character>& e) {
        e.table("hb_characters");
        e.key("id", &ddl_reader::Character::id).identity();
        e.prop("level", &ddl_reader::Character::level).check("level >= 1");
        e.prop("gender", &ddl_reader::Character::gender).check("gender IN (0, 1)");
        e.check("CK_hb_characters_starter", "gender = 0 OR level >= 10");
    }
};

template <>
struct schemata::Entity<ddl_reader::CharacterUnchecked> {
    static void describe(schemata::EntityBuilder<ddl_reader::CharacterUnchecked>& e) {
        e.table("hb_characters");
        e.key("id", &ddl_reader::CharacterUnchecked::id).identity();
        e.prop("level", &ddl_reader::CharacterUnchecked::level);
        e.prop("gender", &ddl_reader::CharacterUnchecked::gender);
    }
};

template <>
struct schemata::Entity<ddl_reader::Map> {
    static void describe(schemata::EntityBuilder<ddl_reader::Map>& e) {
        e.table("maps");
        e.key("id", &ddl_reader::Map::id).identity();
        e.prop("internal_name", &ddl_reader::Map::internal_name)
            .max_length(32)
            .collation("ci")
            .unique();
    }
};

template <>
struct schemata::Entity<ddl_reader::MapIndexed> {
    static void describe(schemata::EntityBuilder<ddl_reader::MapIndexed>& e) {
        e.table("maps");
        e.key("id", &ddl_reader::MapIndexed::id).identity();
        e.prop("internal_name", &ddl_reader::MapIndexed::internal_name)
            .max_length(32)
            .collation("ci")
            .indexed();
    }
};

template <>
struct schemata::Entity<ddl_reader::SkyState> {
    static void describe(schemata::EntityBuilder<ddl_reader::SkyState>& e) {
        e.table("sky_state");
        e.key("map", &ddl_reader::SkyState::map).max_length(32).collation("ci");
        e.prop("weather", &ddl_reader::SkyState::weather);
    }
};

template <>
struct schemata::Entity<ddl_reader::StatusEffect> {
    static void describe(schemata::EntityBuilder<ddl_reader::StatusEffect>& e) {
        e.table("status_effects");
        e.key("id", &ddl_reader::StatusEffect::id).identity();
    }
};

template <>
struct schemata::Entity<ddl_reader::StatusEffectDamageModifier> {
    static void describe(schemata::EntityBuilder<ddl_reader::StatusEffectDamageModifier>& e) {
        e.table("status_effect_damage_modifiers");
        e.key("id", &ddl_reader::StatusEffectDamageModifier::id).identity();
        e.prop("status_effect_id", &ddl_reader::StatusEffectDamageModifier::status_effect_id);
        e.belongs_to<ddl_reader::StatusEffect>(
            &ddl_reader::StatusEffectDamageModifier::status_effect_id);
    }
};

template <>
struct schemata::Entity<ddl_reader::Ranged> {
    static void describe(schemata::EntityBuilder<ddl_reader::Ranged>& e) {
        e.table("ranged");
        e.key("id", &ddl_reader::Ranged::id).identity();
        e.prop("x", &ddl_reader::Ranged::x).check("x >= 0 AND x <= 10");
    }
};

template <>
struct schemata::Entity<ddl_reader::RangedFromOne> {
    static void describe(schemata::EntityBuilder<ddl_reader::RangedFromOne>& e) {
        e.table("ranged");
        e.key("id", &ddl_reader::RangedFromOne::id).identity();
        e.prop("x", &ddl_reader::RangedFromOne::x).check("x >= 1 AND x <= 10");
    }
};

template <>
struct schemata::Entity<ddl_reader::RangedSplit> {
    static void describe(schemata::EntityBuilder<ddl_reader::RangedSplit>& e) {
        e.table("ranged");
        e.key("id", &ddl_reader::RangedSplit::id).identity();
        e.prop("x", &ddl_reader::RangedSplit::x).check("x >= 0");
        e.check("CK_ranged_top", "x <= 10");
    }
};

template <>
struct schemata::Entity<ddl_reader::RangedUnsigned> {
    static void describe(schemata::EntityBuilder<ddl_reader::RangedUnsigned>& e) {
        e.table("ranged");
        e.key("id", &ddl_reader::RangedUnsigned::id).identity();
        e.prop("x", &ddl_reader::RangedUnsigned::x).check("x <= 10");
    }
};

template <>
struct schemata::Entity<ddl_reader::RangedPlain> {
    static void describe(schemata::EntityBuilder<ddl_reader::RangedPlain>& e) {
        e.table("ranged");
        e.key("id", &ddl_reader::RangedPlain::id).identity();
        e.prop("x", &ddl_reader::RangedPlain::x);
    }
};

template <>
struct schemata::Entity<ddl_reader::RangedOverRow> {
    static void describe(schemata::EntityBuilder<ddl_reader::RangedOverRow>& e) {
        e.table("ranged");
        e.key("id", &ddl_reader::RangedOverRow::id).identity();
        e.prop("x", &ddl_reader::RangedOverRow::x);
        e.check("CK_ranged_x", "x >= 0");
    }
};

template <>
struct schemata::Entity<ddl_reader::Pair> {
    static void describe(schemata::EntityBuilder<ddl_reader::Pair>& e) {
        e.table("pairs");
        e.key("id", &ddl_reader::Pair::id).identity();
        e.prop("a", &ddl_reader::Pair::a);
        e.prop("b", &ddl_reader::Pair::b);
        e.check("CK_pairs_non_negative", "a >= 0 AND b >= 0");
    }
};

template <>
struct schemata::Entity<ddl_reader::Timing> {
    static void describe(schemata::EntityBuilder<ddl_reader::Timing>& e) {
        e.table("timings");
        e.key("id", &ddl_reader::Timing::id).identity();
        e.prop("duration_ms", &ddl_reader::Timing::duration_ms).check("duration_ms >= 0");
    }
};

template <>
struct schemata::Entity<ddl_reader::TimingUnchecked> {
    static void describe(schemata::EntityBuilder<ddl_reader::TimingUnchecked>& e) {
        e.table("timings");
        e.key("id", &ddl_reader::TimingUnchecked::id).identity();
        e.prop("duration_ms", &ddl_reader::TimingUnchecked::duration_ms);
    }
};

template <>
struct schemata::Entity<ddl_reader::Ticket> {
    static void describe(schemata::EntityBuilder<ddl_reader::Ticket>& e) {
        e.table("tickets");
        e.key("id", &ddl_reader::Ticket::id).identity();
        e.prop("state", &ddl_reader::Ticket::state)
            .max_length(16)
            .one_of({"open", "held", "closed"});
        e.prop("weight", &ddl_reader::Ticket::weight).check("weight >= 1");
    }
};

template <>
struct schemata::Entity<ddl_reader::Person> {
    static void describe(schemata::EntityBuilder<ddl_reader::Person>& e) {
        e.table("ix_people");
        e.key("id", &ddl_reader::Person::id).identity();
        e.prop("email", &ddl_reader::Person::email).max_length(80);
    }
};

template <>
struct schemata::Entity<ddl_reader::PersonNicknamed> {
    static void describe(schemata::EntityBuilder<ddl_reader::PersonNicknamed>& e) {
        e.table("ix_people");
        e.key("id", &ddl_reader::PersonNicknamed::id).identity();
        e.prop("email", &ddl_reader::PersonNicknamed::email).max_length(80);
        e.prop("nickname", &ddl_reader::PersonNicknamed::nickname).max_length(40);
    }
};

template <>
struct schemata::Entity<ddl_reader::PersonRelaxed> {
    static void describe(schemata::EntityBuilder<ddl_reader::PersonRelaxed>& e) {
        e.table("ix_people");
        e.key("id", &ddl_reader::PersonRelaxed::id).identity();
        e.prop("email", &ddl_reader::PersonRelaxed::email).max_length(80);
        e.prop("nickname", &ddl_reader::PersonRelaxed::nickname).max_length(40);
    }
};

template <>
struct schemata::Entity<ddl_reader::Note> {
    static void describe(schemata::EntityBuilder<ddl_reader::Note>& e) {
        e.table("stamped_notes");
        e.key("id", &ddl_reader::Note::id).identity();
        e.prop("body", &ddl_reader::Note::body).max_length(40);
    }
};

template <>
struct schemata::Entity<ddl_reader::NoteStamped> {
    static void describe(schemata::EntityBuilder<ddl_reader::NoteStamped>& e) {
        e.table("stamped_notes");
        e.key("id", &ddl_reader::NoteStamped::id).identity();
        e.prop("body", &ddl_reader::NoteStamped::body).max_length(40);
        e.prop("created_at", &ddl_reader::NoteStamped::created_at)
            .default_sql("CURRENT_TIMESTAMP");
    }
};

template <>
struct schemata::Entity<ddl_reader::Legacy> {
    static void describe(schemata::EntityBuilder<ddl_reader::Legacy>& e) {
        e.table("dc_row");
        e.key("id", &ddl_reader::Legacy::id).identity();
        e.prop("keep", &ddl_reader::Legacy::keep).max_length(20);
        e.prop("legacy", &ddl_reader::Legacy::legacy).max_length(20);
    }
};

template <>
struct schemata::Entity<ddl_reader::LegacyDropped> {
    static void describe(schemata::EntityBuilder<ddl_reader::LegacyDropped>& e) {
        e.table("dc_row");
        e.key("id", &ddl_reader::LegacyDropped::id).identity();
        e.prop("keep", &ddl_reader::LegacyDropped::keep).max_length(20);
    }
};

template <>
struct schemata::Entity<ddl_reader::LegacyDroppedRelaxed> {
    static void describe(schemata::EntityBuilder<ddl_reader::LegacyDroppedRelaxed>& e) {
        e.table("dc_row");
        e.key("id", &ddl_reader::LegacyDroppedRelaxed::id).identity();
        e.prop("keep", &ddl_reader::LegacyDroppedRelaxed::keep).max_length(20);
    }
};

namespace {

std::string text_of(driver::Connection& db, std::string_view sql) {
    auto stmt = db.prepare(sql);
    return stmt->step() && !stmt->is_null(0) ? stmt->get_string(0) : std::string{};
}

/// The message a call was refused with, or empty when it was not refused.
template <typename Call>
std::string schema_refusal(Call&& call) {
    try {
        std::forward<Call>(call)();
    } catch (const schemata::schema_error& e) {
        return e.what();
    }
    return {};
}

} // namespace

TEST(sqlite, on_update_now_works_on_a_table_without_rowid) {
    // The trigger standing in for the clause was keyed on rowid, on the
    // grounds that Schemata never writes WITHOUT ROWID. It does write the
    // trigger onto tables it did not create: adding the clause to one was
    // additive, and from then on every UPDATE of the table failed for every
    // client with "no such column: rowid".
    auto db = memory_db();
    db->execute("CREATE TABLE wr_products (sku TEXT NOT NULL PRIMARY KEY, "
                "title TEXT NOT NULL, touched TEXT NOT NULL) WITHOUT ROWID");
    db->execute("INSERT INTO wr_products (sku, title, touched) VALUES "
                "('A', 'first', '2000-01-01 00:00:00.000000'), "
                "('B', 'second', '2000-01-01 00:00:00.000000')");

    Model m;
    m.add<ddl_reader::Product>();
    const auto result = schemata::ensure_schema(*db, m);
    CHECK(!result.diff.has_destructive());

    CHECK_NOTHROW(db->execute("UPDATE wr_products SET title = 'renamed' WHERE sku = 'A'"));
    CHECK_EQ(count_of(*db, "SELECT COUNT(*) FROM wr_products "
                           "WHERE touched = '2000-01-01 00:00:00.000000'"),
             std::int64_t{1});
    CHECK(schemata::verify_schema(*db, m).empty());
}

TEST(sqlite, on_update_now_stamps_only_the_row_it_updates_beside_a_column_named_rowid) {
    // A column called rowid hides SQLite's own, so `WHERE rowid = NEW.rowid`
    // compared that column instead -- and stamped every row sharing its value.
    auto db = memory_db();
    Model m;
    m.add<ddl_reader::Shadowed>();
    CHECK_NOTHROW(schemata::ensure_schema(*db, m));

    db->execute("INSERT INTO shadowed (id, body, \"rowid\", touched) VALUES "
                "(1, 'a', 7, '2000-01-01 00:00:00.000000'), "
                "(2, 'b', 7, '2000-01-01 00:00:00.000000'), "
                "(3, 'c', 7, '2000-01-01 00:00:00.000000')");
    db->execute("UPDATE shadowed SET body = 'z' WHERE id = 1");

    CHECK_EQ(count_of(*db, "SELECT COUNT(*) FROM shadowed "
                           "WHERE touched = '2000-01-01 00:00:00.000000'"),
             std::int64_t{2});
    CHECK_EQ(count_of(*db, "SELECT COUNT(*) FROM shadowed WHERE id = 1 "
                           "AND touched = '2000-01-01 00:00:00.000000'"),
             std::int64_t{0});
}

TEST(sqlite, an_on_update_trigger_an_older_release_wrote_is_replaced_without_the_opt_in) {
    // The trigger's text changed, and the reader recognises the library's
    // trigger by its text. The old text has to go on reading as the library's
    // -- a rebuild must not replay it beside the new one -- and be replaced, as
    // a heal nobody has to opt into: it is the same clause, now keyed on the
    // primary key and moving a column that holds NULL.
    auto db = memory_db();
    Model m;
    m.add<on_update::Row>();
    CHECK_NOTHROW(schemata::ensure_schema(*db, m));

    db->execute("DROP TRIGGER \"trg_rows_touched_on_update\"");
    db->execute("CREATE TRIGGER \"trg_rows_touched_on_update\" AFTER UPDATE ON \"rows\" "
                "FOR EACH ROW WHEN NEW.\"touched\" = OLD.\"touched\" "
                "BEGIN UPDATE \"rows\" SET \"touched\" = strftime('%Y-%m-%d %H:%M:%f', 'now') "
                "WHERE rowid = NEW.rowid; END");

    const auto  snapshot = read_schema(*db);
    const auto* table    = snapshot.find("rows");
    CHECK(table != nullptr);
    if (table != nullptr) {
        CHECK_EQ(table->triggers.size(), std::size_t{1});
        CHECK(!table->triggers.empty() && table->triggers.front().modelled);
    }

    const auto drift = schemata::verify_schema(*db, m);
    CHECK(!drift.empty());
    CHECK(!drift.has_destructive());
    bool replaced = false;
    for (const auto& op : drift.operations) {
        replaced = replaced || (op.kind == schemata::OperationKind::create_trigger &&
                                op.object == "trg_rows_touched_on_update");
    }
    CHECK(replaced);

    DiffOptions heal;
    heal.ignore_fingerprint = true;
    CHECK_NOTHROW(schemata::ensure_schema(*db, m, heal));

    CHECK_EQ(count_of(*db, "SELECT COUNT(*) FROM sqlite_master WHERE type = 'trigger'"),
             std::int64_t{1});
    CHECK(text_of(*db, "SELECT sql FROM sqlite_master WHERE type = 'trigger'").find("rowid") ==
          std::string::npos);
    CHECK(schemata::verify_schema(*db, m).empty());
    CHECK(schemata::ensure_schema(*db, m, heal).diff.empty());
}

TEST(sqlite, an_integer_primary_key_without_autoincrement_reads_as_identity) {
    // `INTEGER PRIMARY KEY` is the rowid alias whether or not AUTOINCREMENT
    // follows, and SQLite gives it a key on every insert that leaves it out.
    // Identity was read off the keyword alone, so a scaffolded model sent the
    // key as 0 -- stored as 0, and the next insert refused as a duplicate --
    // and adding .identity() by hand proposed a destructive rebuild described
    // as int64 -> int64.
    auto db = memory_db();
    db->execute("CREATE TABLE rk_orders (id INTEGER PRIMARY KEY, note TEXT NOT NULL)");
    db->execute("INSERT INTO rk_orders (id, note) VALUES (1000, 'a'), (1001, 'b')");

    {
        const auto  snapshot = read_schema(*db);
        const auto* table    = snapshot.find("rk_orders");
        CHECK(table != nullptr);
        const auto* id = table != nullptr ? table->find_column("id") : nullptr;
        CHECK(id != nullptr && id->identity);

        bool scaffolded = false;
        for (const auto& file : schemata::scaffold::emit(snapshot)) {
            scaffolded = scaffolded || file.content.find(".identity()") != std::string::npos;
        }
        CHECK(scaffolded);
    }

    Model generated;
    generated.add<ddl_reader::KeyedOrder>();
    const auto drift = schemata::verify_schema(*db, generated);
    if (!drift.empty()) {
        sch_test::fail(__FILE__, __LINE__, "a generated rowid key drifts:\n" + drift.report());
    }

    // The shape Schemata writes for an integer key the application supplies
    // is the same rowid alias, and must not start drifting either.
    Model supplied;
    supplied.add<ddl_reader::KeyedOrderSupplied>();
    CHECK(schemata::verify_schema(*db, supplied).empty());

    ddl_reader::KeyedOrder order;
    order.note = "c";
    {
        Context ctx(*db, generated);
        ctx.add(order);
        CHECK_NOTHROW(ctx.save_changes());
    }
    CHECK(order.id > 1001);

    // Only the alias. INT is an ordinary column, WITHOUT ROWID has no rowid
    // to alias, and a column-constraint PRIMARY KEY DESC is SQLite's one quirk
    // that is not an alias.
    db->execute("CREATE TABLE rk_int (id INT PRIMARY KEY, note TEXT)");
    db->execute("CREATE TABLE rk_unrowed (id INTEGER PRIMARY KEY, note TEXT) WITHOUT ROWID");
    db->execute("CREATE TABLE rk_desc (id INTEGER PRIMARY KEY DESC, note TEXT)");
    const auto snapshot = read_schema(*db);
    for (const std::string_view name : {"rk_int", "rk_unrowed", "rk_desc"}) {
        const auto* table = snapshot.find(name);
        CHECK(table != nullptr);
        const auto* id = table != nullptr ? table->find_column("id") : nullptr;
        CHECK(id != nullptr && !id->identity);
    }
}

TEST(sqlite, an_unsigned_check_removed_out_of_band_is_reported) {
    // An unsigned column is an INTEGER with CHECK (col >= 0) here, and the
    // reader never read the CHECK back: take it away and verify_schema()
    // attested the table while -5 went in. Both servers report the same
    // situation as a destructive change.
    auto db = memory_db();
    Model m;
    m.add<ddl_reader::Stock>();
    CHECK_NOTHROW(schemata::ensure_schema(*db, m));

    db->execute("CREATE TABLE uq_stock_bare (id INTEGER PRIMARY KEY AUTOINCREMENT, "
                "qty INTEGER NOT NULL)");
    db->execute("DROP TABLE uq_stock");
    db->execute("ALTER TABLE uq_stock_bare RENAME TO uq_stock");

    const auto drift = schemata::verify_schema(*db, m);
    CHECK(!drift.empty());
    CHECK(drift.has_destructive());

    DiffOptions heal;
    heal.ignore_fingerprint = true;
    CHECK_THROWS_AS(schemata::ensure_schema(*db, m, heal), schemata::schema_error);
    heal.allow_destructive = true;
    CHECK_NOTHROW(schemata::ensure_schema(*db, m, heal));

    CHECK_THROWS_AS(db->execute("INSERT INTO uq_stock (qty) VALUES (-5)"),
                    schemata::constraint_violation);
    CHECK(schemata::verify_schema(*db, m).empty());
}

TEST(sqlite, a_change_of_signedness_is_compared_through_the_unsigned_check) {
    // Signedness folded away on SQLite, so neither direction was a change:
    // an unsigned model over a signed table attested clean while negatives
    // went in, and the next unrelated rebuild re-created the CHECK and failed
    // on those rows for ever.
    auto db = memory_db();
    Model unsigned_model;
    unsigned_model.add<ddl_reader::Stock>();
    Model signed_model;
    signed_model.add<ddl_reader::StockSigned>();
    CHECK_NOTHROW(schemata::ensure_schema(*db, unsigned_model));

    // Unsigned to signed takes the CHECK away, which loses nothing.
    const auto relax = schemata::verify_schema(*db, signed_model);
    CHECK(!relax.empty());
    CHECK(!relax.has_destructive());
    CHECK_NOTHROW(schemata::ensure_schema(*db, signed_model));
    CHECK_NOTHROW(db->execute("INSERT INTO uq_stock (qty) VALUES (-1)"));
    CHECK(schemata::verify_schema(*db, signed_model).empty());

    // Signed to unsigned adds one the rows may not meet.
    const auto tighten = schemata::verify_schema(*db, unsigned_model);
    CHECK(tighten.has_destructive());
    CHECK_THROWS_AS(schemata::ensure_schema(*db, unsigned_model), schemata::schema_error);
}

TEST(sqlite, an_index_the_model_cannot_express_is_left_out_of_the_diff) {
    // No model can declare an index over an expression, a partial index, or
    // one over a generated column. Each read as an index the model had
    // dropped -- a destructive drop -- so every later change, additive ones
    // included, was refused until the application gave its indexes up.
    auto db = memory_db();
    Model person;
    person.add<ddl_reader::Person>();
    CHECK_NOTHROW(schemata::ensure_schema(*db, person));
    db->execute("INSERT INTO ix_people (email) VALUES ('ann@example.com')");
    db->execute("ALTER TABLE ix_people ADD COLUMN domain TEXT GENERATED ALWAYS AS "
                "(lower(substr(email, instr(email, '@') + 1))) VIRTUAL");
    db->execute("CREATE INDEX ix_people_lower ON ix_people (lower(email))");
    db->execute("CREATE INDEX ix_people_partial ON ix_people (email) WHERE email <> ''");
    db->execute("CREATE INDEX ix_people_domain ON ix_people (domain)");

    const auto drift = schemata::verify_schema(*db, person);
    if (!drift.empty()) {
        sch_test::fail(__FILE__, __LINE__,
                       "indexes no model can declare read as drift:\n" + drift.report());
    }

    Model nicknamed;
    nicknamed.add<ddl_reader::PersonNicknamed>();
    CHECK_NOTHROW(schemata::ensure_schema(*db, nicknamed));
    CHECK(schemata::verify_schema(*db, nicknamed).empty());
    CHECK_EQ(count_of(*db, "SELECT COUNT(*) FROM sqlite_master WHERE type = 'index' "
                           "AND name LIKE 'ix_people_%'"),
             std::int64_t{3});

    // A rebuild would still lose them, and says so rather than going ahead.
    Model relaxed;
    relaxed.add<ddl_reader::PersonRelaxed>();
    const auto refusal =
        schema_refusal([&] { (void)schemata::ensure_schema(*db, relaxed); });
    for (const std::string_view index : {"ix_people_lower", "ix_people_partial",
                                         "ix_people_domain"}) {
        CHECK(refusal.find(index) != std::string::npos);
    }
    CHECK_EQ(count_of(*db, "SELECT COUNT(*) FROM sqlite_master WHERE type = 'index' "
                           "AND name LIKE 'ix_people_%'"),
             std::int64_t{3});
}

TEST(sqlite, a_model_unique_is_satisfied_by_an_inline_unique_constraint) {
    // SQLite names the index behind an inline UNIQUE itself and will not let
    // it be dropped while the constraint stands. Matched by name alone, a
    // model declaring unique() on that column found nothing, proposed a
    // second unique index over the same column, and had it refused as
    // destructive -- so against a schema that spells uniqueness inline, which
    // is how nearly every hand-written one spells it, no model could be
    // written that served both an existing database and a fresh one.
    auto db = memory_db();
    db->execute("CREATE TABLE accounts ("
                "  id INTEGER PRIMARY KEY,"
                "  name TEXT NOT NULL UNIQUE COLLATE NOCASE)");

    Model model;
    model.add<ddl_reader::Account>();

    const auto drift = schemata::verify_schema(*db, model);
    if (!drift.empty()) {
        sch_test::fail(__FILE__, __LINE__,
                       "an inline UNIQUE read as drift: " + drift.report());
    }

    const auto result = schemata::ensure_schema(*db, model);
    CHECK_EQ(result.applied, std::size_t{0});

    // And the constraint is still the database's own, not a second index
    // beside it.
    CHECK_EQ(count_of(*db, "SELECT COUNT(*) FROM sqlite_master WHERE type = 'index' "
                           "AND tbl_name = 'accounts' AND name = 'UX_accounts_name'"),
             std::int64_t{0});
    db->execute("INSERT INTO accounts (name) VALUES ('ann')");
    CHECK_THROWS_AS(db->execute("INSERT INTO accounts (name) VALUES ('ann')"),
                    schemata::unique_violation);

    // The same model still builds a fresh database, where there is no
    // constraint to stand in and the index is the model's own.
    auto fresh = memory_db();
    CHECK_NOTHROW(schemata::ensure_schema(*fresh, model));
    CHECK(schemata::verify_schema(*fresh, model).empty());
    CHECK_EQ(count_of(*fresh, "SELECT COUNT(*) FROM sqlite_master WHERE type = 'index' "
                              "AND name = 'UX_accounts_name'"),
             std::int64_t{1});
}

TEST(sqlite, an_identity_key_is_a_plain_rowid_alias_unless_the_model_asks) {
    // AUTOINCREMENT was emitted for every identity key, so a table Schemata
    // built was spelled differently from the one a hand-written migration had
    // built beside it, and carried a sqlite_sequence row and a ceiling nobody
    // had asked for. SQLite's own advice is the plain alias.
    auto  db = memory_db();
    Model plain;
    plain.add<ddl_reader::Account>();
    CHECK_NOTHROW(schemata::ensure_schema(*db, plain));
    const auto sql = text_of(*db, "SELECT sql FROM sqlite_master WHERE name = 'accounts'");
    CHECK(sql.find("INTEGER PRIMARY KEY") != std::string::npos);
    CHECK(sql.find("AUTOINCREMENT") == std::string::npos);

    Model asked;
    asked.add<ddl_reader::Counter>();
    CHECK_NOTHROW(schemata::ensure_schema(*db, asked));
    const auto counter_sql =
        text_of(*db, "SELECT sql FROM sqlite_master WHERE name = 'counters'");
    CHECK(counter_sql.find("INTEGER PRIMARY KEY AUTOINCREMENT") != std::string::npos);

    // Either spelling is the same key to the differ, so neither drifts.
    CHECK(schemata::verify_schema(*db, plain).empty());
    CHECK(schemata::verify_schema(*db, asked).empty());
}

TEST(sqlite, a_column_defaulting_to_the_current_time_is_added_by_a_rebuild) {
    // SQLite refuses ADD COLUMN with a default that is not a constant --
    // CURRENT_TIMESTAMP, or anything in parentheses -- on a table holding rows.
    // The column was classified additive and the ADD COLUMN emitted anyway, so
    // every ensure_schema() failed on it.
    auto db = memory_db();
    Model before;
    before.add<ddl_reader::Note>();
    CHECK_NOTHROW(schemata::ensure_schema(*db, before));
    db->execute("INSERT INTO stamped_notes (body) VALUES ('one'), ('two')");

    Model after;
    after.add<ddl_reader::NoteStamped>();
    CHECK_NOTHROW(schemata::ensure_schema(*db, after));

    CHECK_EQ(count_of(*db, "SELECT COUNT(*) FROM stamped_notes"), std::int64_t{2});
    CHECK_EQ(count_of(*db, "SELECT COUNT(*) FROM stamped_notes "
                           "WHERE created_at IS NULL OR created_at = ''"),
             std::int64_t{0});
    CHECK(schemata::verify_schema(*db, after).empty());

    DiffOptions again;
    again.ignore_fingerprint = true;
    CHECK(schemata::ensure_schema(*db, after, again).diff.empty());
}

TEST(sqlite, a_view_over_a_column_the_model_drops_refuses_the_drop_by_name) {
    // SQLite checks views when a column is dropped in place, and failed with
    // its own message on every run. A rebuild switches that check off, so the
    // same drop beside any change needing one went through and left the view
    // failing on every read. The view is the user's either way, and no opt-in
    // makes breaking it the library's call.
    auto db = memory_db();
    Model legacy;
    legacy.add<ddl_reader::Legacy>();
    CHECK_NOTHROW(schemata::ensure_schema(*db, legacy));
    db->execute("INSERT INTO dc_row (keep, legacy) VALUES ('k', 'l')");
    db->execute("CREATE VIEW dc_view AS SELECT id, legacy FROM dc_row");

    DiffOptions all;
    all.allow_destructive = true;

    Model dropped;
    dropped.add<ddl_reader::LegacyDropped>();
    const auto in_place =
        schema_refusal([&] { (void)schemata::ensure_schema(*db, dropped, all); });
    CHECK(in_place.find("dc_view") != std::string::npos);
    CHECK(in_place.find("legacy") != std::string::npos);

    Model rebuilt;
    rebuilt.add<ddl_reader::LegacyDroppedRelaxed>();
    const auto by_rebuild =
        schema_refusal([&] { (void)schemata::ensure_schema(*db, rebuilt, all); });
    CHECK(by_rebuild.find("dc_view") != std::string::npos);
    CHECK(by_rebuild.find("legacy") != std::string::npos);

    CHECK_EQ(count_of(*db, "SELECT COUNT(*) FROM dc_view"), std::int64_t{1});

    // A view that does not read the column is no reason to stop.
    db->execute("DROP VIEW dc_view");
    db->execute("CREATE VIEW dc_keep AS SELECT id, keep FROM dc_row");
    CHECK_NOTHROW(schemata::ensure_schema(*db, dropped, all));
    CHECK_EQ(count_of(*db, "SELECT COUNT(*) FROM dc_keep"), std::int64_t{1});
}

// ---------------------------------------------------------------------------
// Processes racing to build one file
// ---------------------------------------------------------------------------

#define SCH_CONCURRENT_TABLE(N)                                                         \
    struct ConcurrentTable##N {                                                         \
        std::int64_t                id = 0;                                             \
        std::string                 name;                                               \
        std::optional<std::int64_t> ref;                                                \
    };                                                                                  \
    template <>                                                                         \
    struct schemata::Entity<ConcurrentTable##N> {                                       \
        static void describe(schemata::EntityBuilder<ConcurrentTable##N>& e) {          \
            e.table("conc_" #N);                                                        \
            e.key("id", &ConcurrentTable##N::id).identity();                            \
            e.prop("name", &ConcurrentTable##N::name).max_length(40).indexed();         \
            e.prop("ref", &ConcurrentTable##N::ref);                                    \
        }                                                                               \
    };

SCH_CONCURRENT_TABLE(0)
SCH_CONCURRENT_TABLE(1)
SCH_CONCURRENT_TABLE(2)
SCH_CONCURRENT_TABLE(3)
SCH_CONCURRENT_TABLE(4)
SCH_CONCURRENT_TABLE(5)
SCH_CONCURRENT_TABLE(6)
SCH_CONCURRENT_TABLE(7)

#undef SCH_CONCURRENT_TABLE

namespace {

Model concurrent_model() {
    Model m;
    m.add<ConcurrentTable0>().add<ConcurrentTable1>().add<ConcurrentTable2>();
    m.add<ConcurrentTable3>().add<ConcurrentTable4>().add<ConcurrentTable5>();
    m.add<ConcurrentTable6>().add<ConcurrentTable7>();
    return m;
}

/// One process of the race: `<database> <go file> <ready file>`.
///
/// It connects, says it is ready, and waits for the starting gun, so every
/// process reaches ensure_schema at once rather than in launch order. The
/// connection is opened first, as a replica's pool would have it: opening is
/// where the journal mode is set, and a switch that serialises the processes
/// would hide the race this is here to provoke.
int ensure_one_file_child(int argc, char** argv) {
    if (argc < 3) {
        return 3;
    }

    const auto report = [](const std::exception& e) {
        std::string said = e.what();
        for (auto& ch : said) {
            if (static_cast<unsigned char>(ch) >= 0x80) {
                ch = '?';
            }
        }
        std::printf("child: %s\n", said.c_str());
    };

    std::unique_ptr<driver::Connection> db;
    try {
        db = sqlite(std::string(argv[0]));
    } catch (const std::exception& e) {
        report(e);
        return 5;
    }

    { std::ofstream(argv[2]) << "ready"; }

    // Longer than the parent waits for everyone to be ready. The parent fires
    // the gun even when a sibling never made it, and a child that gave up on
    // the same deadline would lose that race by a millisecond.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(180);
    while (!std::filesystem::exists(argv[1])) {
        if (std::chrono::steady_clock::now() > deadline) {
            std::printf("child: no starting signal\n");
            return 4;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    try {
        (void)schemata::ensure_schema(*db, concurrent_model());
        return 0;
    } catch (const std::exception& e) {
        report(e);
        return 1;
    }
}

const sch_test::ChildRegistrar ensure_one_file_registrar{"ensure_one_file",
                                                         &ensure_one_file_child};

} // namespace

TEST(sqlite, processes_building_one_new_file_together_do_not_collide) {
    // ensure_schema read the schema and computed its diff before BEGIN
    // IMMEDIATE, and SchemaLock does nothing on SQLite on the grounds that
    // the write lock is enough. It is enough for the apply; the diff it
    // applied came from a read taken before the lock, so every process that
    // read the empty file went on to CREATE TABLE after the first had
    // committed, and died on "table already exists". Threads in one process
    // hid it; replicas starting together are separate processes.
    const auto dir = std::filesystem::temp_directory_path() /
                     std::format("schemata_concurrent_{}",
                                 std::chrono::steady_clock::now().time_since_epoch().count());
    std::filesystem::create_directories(dir);

    constexpr int kChildren     = 8;
    constexpr int kRounds       = 3;
    int           failures      = 0;
    int           unready_rounds = 0;

    for (int round = 0; round < kRounds; ++round) {
        const auto database = dir / std::format("round_{}.db", round);
        const auto go       = dir / std::format("round_{}.go", round);

        // An empty database that already exists, in WAL mode: a new
        // deployment's file, not a path nobody has opened.
        { auto created = sqlite(database.string()); }

        std::vector<std::filesystem::path> ready;
        std::vector<int>                   codes(kChildren, -1);
        std::vector<std::thread>           launchers;
        for (int i = 0; i < kChildren; ++i) {
            ready.push_back(dir / std::format("round_{}_ready_{}", round, i));
        }
        for (int i = 0; i < kChildren; ++i) {
            launchers.emplace_back([&, i] {
                codes[static_cast<std::size_t>(i)] = sch_test::run_child(
                    "ensure_one_file",
                    {database.string(), go.string(), ready[static_cast<std::size_t>(i)].string()});
            });
        }

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
        int        present  = 0;
        for (;;) {
            present = 0;
            for (const auto& file : ready) {
                present += std::filesystem::exists(file) ? 1 : 0;
            }
            if (present == kChildren || std::chrono::steady_clock::now() > deadline) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        { std::ofstream(go) << "go"; }

        for (auto& launcher : launchers) {
            launcher.join();
        }

        // A round the children were not all ready for ran them one after
        // another, and passing it would claim a race that never happened.
        // That is how this test once passed on macOS for three minutes a run.
        unready_rounds += present == kChildren ? 0 : 1;
        for (const int code : codes) {
            failures += code == 0 ? 0 : 1;
        }

        // Whoever won, the file ends as the model describes it.
        auto db = sqlite(database.string());
        CHECK(schemata::verify_schema(*db, concurrent_model()).empty());
    }

    std::error_code ignored;
    std::filesystem::remove_all(dir, ignored);

    CHECK_EQ(unready_rounds, 0);
    CHECK_EQ(failures, 0);
}

TEST(sqlite, a_read_only_file_opens_even_though_wal_is_on_by_default) {
    // Setting the journal mode is itself a write, so `PRAGMA journal_mode=WAL`
    // on a read-only file fails with SQLITE_READONLY -- and that was raised
    // out of the connect path, which made a read-only database impossible to
    // open at all. It bit only files Schemata had not written: one already in
    // WAL mode takes the pragma as a no-op.
    //
    // WAL is an optimisation the caller asked for, not something the library
    // needs. Leaving the mode alone is the honest answer to "I cannot write
    // here"; refusing to open is not.
    const auto path = std::filesystem::temp_directory_path() /
                      std::format("schemata_ro_{}.db", std::chrono::steady_clock::now()
                                                            .time_since_epoch()
                                                            .count());
    std::error_code ec;
    std::filesystem::remove(path, ec);

    // Created in rollback-journal mode, which is what a file Schemata did not
    // write most often is.
    {
        schemata::SqliteOptions options;
        options.path = path.string();
        options.wal  = false;
        auto db      = schemata::sqlite(options);
        db->execute("CREATE TABLE t (id INTEGER PRIMARY KEY, body TEXT)");
        db->execute("INSERT INTO t (body) VALUES ('kept')");
    }

    std::filesystem::permissions(path,
                                 std::filesystem::perms::owner_write |
                                     std::filesystem::perms::group_write |
                                     std::filesystem::perms::others_write,
                                 std::filesystem::perm_options::remove, ec);
    CHECK(!ec);

    {
        schemata::SqliteOptions options;
        options.path = path.string();
        // Left at its default on purpose: the point is that the default is
        // not a trap on a file nobody can write.
        CHECK(options.wal);

        std::unique_ptr<schemata::driver::Connection> db;
        CHECK_NOTHROW(db = schemata::sqlite(options));
        if (db) {
            auto stmt = db->prepare("SELECT body FROM t");
            CHECK(stmt->step());
            CHECK_EQ(stmt->get_string(0), std::string("kept"));

            // And it really is read-only: the mode was left alone, not
            // forced, so nothing was written to get here.
            auto mode = db->prepare("PRAGMA journal_mode");
            CHECK(mode->step());
            CHECK(mode->get_string(0) != std::string("wal"));
        }
    }

    std::filesystem::permissions(path, std::filesystem::perms::owner_write,
                                 std::filesystem::perm_options::add, ec);
    std::filesystem::remove(path, ec);
}

TEST(sqlite, a_cold_pool_on_a_fresh_file_does_not_race_into_wal) {
    // Switching the journal mode takes an exclusive lock on the file, and
    // SQLite does not run the busy handler for it -- so the busy timeout set
    // immediately before, which covers every other statement, did nothing
    // here. Eight threads opening a fresh file therefore had several fail at
    // once with SQLITE_BUSY. It is a cold start only: once the file is in WAL
    // mode the pragma is a no-op and never contends again, which is why it
    // survived this long.
    const auto      path = std::filesystem::temp_directory_path() /
                      "schemata_wal_race.sqlite";
    std::error_code stale;
    std::filesystem::remove(path, stale);
    std::filesystem::remove(path.string() + "-wal", stale);
    std::filesystem::remove(path.string() + "-shm", stale);

    schemata::SqliteOptions options;
    options.path = path.string();
    options.wal  = true;

    schemata::PoolOptions pool_options;
    pool_options.max_size = 8;

    std::atomic<int> failures{0};
    {
        schemata::ConnectionPool pool([options] { return schemata::sqlite(options); },
                                      pool_options);

        std::vector<std::thread> threads;
        threads.reserve(8);

        for (int i = 0; i < 8; ++i) {
            threads.emplace_back([&] {
                try {
                    auto lease = pool.acquire();
                    auto stmt  = lease.get().prepare("PRAGMA journal_mode");
                    CHECK(stmt->step());
                } catch (const std::exception&) {
                    ++failures;
                }
            });
        }
        for (auto& thread : threads) {
            thread.join();
        }
    }

    CHECK_EQ(failures.load(), 0);

    // The pool is gone, so every handle is closed and the sidecars can go.
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
    std::filesystem::remove(path.string() + "-wal", ignored);
    std::filesystem::remove(path.string() + "-shm", ignored);
}

// ---------------------------------------------------------------------------
// Ordered migrations, run identically against every engine
// ---------------------------------------------------------------------------

#include "migration_roundtrip.h"
#include "types_roundtrip.h"
#include "collation_roundtrip.h"

#define SQLITE_MIGRATION_TEST(name) TEST(sqlite, name) { sch_test::migration_roundtrip::name([] { return schemata::sqlite(":memory:"); }); }

SQLITE_MIGRATION_TEST(migrations_run_in_id_order)
SQLITE_MIGRATION_TEST(a_second_run_applies_nothing)
SQLITE_MIGRATION_TEST(the_history_records_what_ran)
SQLITE_MIGRATION_TEST(pending_lists_what_would_run)
SQLITE_MIGRATION_TEST(a_dry_run_changes_nothing)
SQLITE_MIGRATION_TEST(an_edited_migration_is_refused)
SQLITE_MIGRATION_TEST(a_migration_refusal_carries_its_kind_and_migration)
SQLITE_MIGRATION_TEST(a_partial_edit_is_refused_as_partial)
SQLITE_MIGRATION_TEST(a_description_is_not_part_of_the_checksum)
SQLITE_MIGRATION_TEST(an_edited_migration_can_be_accepted_deliberately)
SQLITE_MIGRATION_TEST(a_named_changed_migration_is_re_recorded_not_re_run)
SQLITE_MIGRATION_TEST(a_changed_migration_not_named_is_still_refused)
SQLITE_MIGRATION_TEST(an_unchanged_or_unknown_accepted_id_is_refused)
SQLITE_MIGRATION_TEST(a_partial_migration_is_not_accepted_by_name)
SQLITE_MIGRATION_TEST(migrate_and_ensure_accepts_a_named_change_once)
SQLITE_MIGRATION_TEST(two_migrations_with_one_id_are_refused)
SQLITE_MIGRATION_TEST(a_migration_without_an_id_is_refused)
SQLITE_MIGRATION_TEST(a_migration_that_fails_partway_can_be_finished)
SQLITE_MIGRATION_TEST(a_migration_edited_after_it_failed_is_refused)
SQLITE_MIGRATION_TEST(a_restarted_migration_forgets_its_old_progress)
SQLITE_MIGRATION_TEST(a_data_only_migration_fails_as_a_whole)
SQLITE_MIGRATION_TEST(a_data_only_migration_resumes_old_progress_atomically)
SQLITE_MIGRATION_TEST(a_split_seed_script_migrates_as_one_transaction)
SQLITE_MIGRATION_TEST(a_split_body_migrates_as_one_statement)
SQLITE_MIGRATION_TEST(a_failed_data_only_migration_can_be_corrected)
SQLITE_MIGRATION_TEST(a_reshape_runs_before_the_schema_and_keeps_its_rows)
SQLITE_MIGRATION_TEST(a_reshape_is_recorded_but_inert_on_a_new_database)
SQLITE_MIGRATION_TEST(a_list_may_leave_out_what_has_run)
SQLITE_MIGRATION_TEST(a_baseline_alone_builds_a_new_database)
SQLITE_MIGRATION_TEST(a_note_and_who_ran_it_are_recorded)
SQLITE_MIGRATION_TEST(the_history_reads_by_its_stable_columns_without_the_library)
SQLITE_MIGRATION_TEST(migrations_from_a_directory_run_as_their_files_say)
SQLITE_MIGRATION_TEST(a_migration_file_named_outside_ascii_is_recorded_in_utf8)
SQLITE_MIGRATION_TEST(a_history_table_without_notes_gains_them)
SQLITE_MIGRATION_TEST(a_loader_runs_only_when_its_migration_has_to)
SQLITE_MIGRATION_TEST(a_recorded_migration_moves_to_a_content_hash_quietly)
SQLITE_MIGRATION_TEST(a_loader_is_held_to_the_rules_before_anything_runs)
SQLITE_MIGRATION_TEST(a_partial_content_hashed_migration_resumes_only_as_it_was_split)
SQLITE_MIGRATION_TEST(a_dry_run_loads_what_would_run_and_nothing_inert)
SQLITE_MIGRATION_TEST(a_list_that_builds_the_old_shape_still_carries_it)
SQLITE_MIGRATION_TEST(a_migration_shortened_below_its_progress_completes)
SQLITE_MIGRATION_TEST(ids_that_differ_only_in_case_are_refused)
SQLITE_MIGRATION_TEST(an_id_too_long_to_record_is_refused)
SQLITE_MIGRATION_TEST(a_string_holding_two_statements_is_refused)
SQLITE_MIGRATION_TEST(a_semicolon_inside_a_literal_is_not_a_separator)
SQLITE_MIGRATION_TEST(a_migration_sorting_before_an_applied_one_is_refused)
SQLITE_MIGRATION_TEST(the_history_table_is_invisible_to_the_differ)
SQLITE_MIGRATION_TEST(an_empty_list_is_a_no_op)
SQLITE_MIGRATION_TEST(a_migration_with_no_statements_still_counts_as_run)
SQLITE_MIGRATION_TEST(a_migration_renamed_by_case_after_it_ran_is_refused)
SQLITE_MIGRATION_TEST(ids_a_server_collation_would_equate_are_separate_migrations)
SQLITE_MIGRATION_TEST(a_recorded_migration_nothing_names_is_refused_where_asked)
SQLITE_MIGRATION_TEST(a_missing_migration_that_never_finished_is_reported)
SQLITE_MIGRATION_TEST(a_deleted_migration_file_is_refused_and_a_superseded_one_is_not)

#define SQLITE_TYPES_TEST(name) TEST(sqlite, name) { sch_test::types_roundtrip::name([] { return schemata::sqlite(":memory:"); }); }

SQLITE_TYPES_TEST(every_integer_width_survives_the_round_trip)
SQLITE_TYPES_TEST(the_widths_schema_does_not_drift)
SQLITE_TYPES_TEST(an_unsigned_column_refuses_a_negative)
SQLITE_TYPES_TEST(the_top_of_uint64_is_stored_or_refused_but_never_wrapped)
SQLITE_TYPES_TEST(a_float_column_is_not_a_double)
SQLITE_TYPES_TEST(the_shapes_schema_does_not_drift)
SQLITE_TYPES_TEST(a_fixed_length_column_renders_as_char)
SQLITE_TYPES_TEST(a_long_text_column_gets_a_type_that_holds_it)
SQLITE_TYPES_TEST(text_and_binary_values_survive_the_round_trip)
SQLITE_TYPES_TEST(the_precise_schema_does_not_drift)
SQLITE_TYPES_TEST(a_decimal_column_is_not_a_double)
SQLITE_TYPES_TEST(decimal_values_keep_their_digits)
TEST(sqlite, decimal_precision_is_enforced_only_where_it_can_be) {
    sch_test::types_roundtrip::decimal_precision_is_enforced_only_where_it_can_be(
        [] { return schemata::sqlite(":memory:"); }, false);
}
SQLITE_TYPES_TEST(a_decimal_wider_than_a_double_is_refused)
SQLITE_TYPES_TEST(a_narrowed_timestamp_column_says_so)
SQLITE_TYPES_TEST(the_post_schema_does_not_drift)
SQLITE_TYPES_TEST(an_enumeration_reads_back_with_its_values)
SQLITE_TYPES_TEST(a_value_outside_the_enumeration_is_refused)
SQLITE_TYPES_TEST(an_enumerated_value_survives_the_round_trip)
SQLITE_TYPES_TEST(an_enum_with_a_length_converges)
SQLITE_TYPES_TEST(an_updated_row_gets_a_new_timestamp)
SQLITE_TYPES_TEST(an_explicitly_set_timestamp_is_left_alone)
SQLITE_TYPES_TEST(an_update_that_changes_nothing_moves_the_timestamp_only_on_sqlite)
SQLITE_TYPES_TEST(an_enumeration_value_holding_a_parenthesis_reads_back_whole)
SQLITE_TYPES_TEST(an_enumeration_on_a_column_named_with_a_quote_settles)
SQLITE_TYPES_TEST(a_default_that_reads_like_the_enumeration_check_settles)
SQLITE_TYPES_TEST(a_timestamp_holding_null_moves_on_update)
SQLITE_TYPES_TEST(an_update_assigning_the_timestamp_its_own_value_moves_it_only_on_sqlite)
SQLITE_TYPES_TEST(a_date_no_engine_can_read_back_is_refused_before_it_is_stored)
SQLITE_TYPES_TEST(a_stored_date_that_is_not_a_date_is_reported_by_column)

#define SQLITE_COLLATION_TEST(name) TEST(sqlite, name) { sch_test::collation_roundtrip::name([] { return schemata::sqlite(":memory:"); }); }

SQLITE_COLLATION_TEST(a_declared_collation_reaches_the_database)
SQLITE_COLLATION_TEST(a_column_that_declares_nothing_gets_the_default)
SQLITE_COLLATION_TEST(the_collated_schema_does_not_drift)
SQLITE_COLLATION_TEST(a_collation_this_model_does_not_map_is_refused)
SQLITE_COLLATION_TEST(an_unrelated_change_keeps_a_collation_the_model_never_knew)
SQLITE_COLLATION_TEST(changing_a_declared_collation_moves_the_column)

// ---------------------------------------------------------------------------
// A virtual table is nobody's to drop
// ---------------------------------------------------------------------------

namespace sqlite_fts {

/// The ordinary table beside an FTS5 index of the same name.
struct Note {
    std::int64_t               id = 0;
    std::optional<std::string> body;
};

} // namespace sqlite_fts

template <>
struct schemata::Entity<sqlite_fts::Note> {
    static void describe(schemata::EntityBuilder<sqlite_fts::Note>& e) {
        e.table("notes");
        SCH_KEY(e, id);
        SCH_PROP(e, body);
    }
};

TEST(sqlite, a_virtual_table_and_its_shadows_are_never_dropped_as_extras) {
    // drop_extra_tables proposed dropping every live table the model does not
    // map, which is every virtual table and every shadow table a module keeps
    // its data in. A model cannot declare either, so no model ever maps them;
    // dropping a shadow table leaves the virtual table that owns it corrupt,
    // with its index gone and its own definition still in place.
    auto db = memory_db();

    Model model;
    model.add<sqlite_fts::Note>();
    schemata::ensure_schema(*db, model);

    db->execute("CREATE VIRTUAL TABLE notes_fts USING fts5(title, body)");
    db->execute("INSERT INTO notes_fts (title, body) VALUES ('first', 'hello world')");
    db->execute("CREATE TABLE leftovers (id INTEGER PRIMARY KEY)");

    schemata::DiffOptions options;
    options.drop_extra_tables  = true;
    options.ignore_fingerprint = true;

    const auto snapshot = read_schema(*db);
    const auto diff     = schemata::diff_schema(model, snapshot, db->dialect(), options);

    bool drops_leftovers = false;
    for (const auto& op : diff.operations) {
        if (op.kind != schemata::OperationKind::drop_table) {
            continue;
        }
        drops_leftovers = drops_leftovers || op.table == "leftovers";
        // Neither the virtual table nor any of the five tables FTS5 keeps
        // beside it.
        CHECK(op.table.find("notes_fts") == std::string::npos);
    }

    // A table that really is an extra is still an extra.
    CHECK(drops_leftovers);

    // And after the drops run, the virtual table still answers for its rows,
    // which is the difference between a table left alone and one half dropped.
    schemata::DiffOptions applying = options;
    applying.allow_destructive     = true;
    CHECK_NOTHROW(schemata::ensure_schema(*db, model, applying));

    auto stmt = db->prepare("SELECT COUNT(*) FROM notes_fts WHERE notes_fts MATCH 'hello'");
    CHECK(stmt->step());
    CHECK_EQ(stmt->get_int64(0), std::int64_t{1});
}

// ---------------------------------------------------------------------------
// Reading a database without changing it
// ---------------------------------------------------------------------------

TEST(sqlite, a_read_only_connection_refuses_a_database_that_is_not_there) {
    // Opening read-write creates what is not there, which is right for an
    // application's own database and wrong for a tool pointed at one: a
    // mistyped path became an empty database, and the tool then reported that
    // the database had no tables.
    const auto path = std::filesystem::temp_directory_path() /
                      std::format("schemata_missing_{}.db", std::chrono::steady_clock::now()
                                                                .time_since_epoch()
                                                                .count());
    std::error_code ec;
    std::filesystem::remove(path, ec);

    schemata::SqliteOptions options;
    options.path      = path.string();
    options.read_only = true;

    CHECK_THROWS_AS((void)schemata::sqlite(options), schemata::connection_error);
    CHECK(!std::filesystem::exists(path));
}

TEST(sqlite, a_read_only_connection_changes_nothing_about_the_file) {
    // The default options ask for WAL, and switching the journal mode is
    // itself a write: it leaves a -wal and a -shm file beside the database and
    // changes the mode for every other application that opens it afterwards.
    const auto path = std::filesystem::temp_directory_path() /
                      std::format("schemata_readonly_{}.db", std::chrono::steady_clock::now()
                                                                 .time_since_epoch()
                                                                 .count());
    std::error_code ec;
    std::filesystem::remove(path, ec);

    {
        schemata::SqliteOptions options;
        options.path = path.string();
        options.wal  = false;  // as a database Schemata did not write
        auto db      = schemata::sqlite(options);
        db->execute("CREATE TABLE t (id INTEGER PRIMARY KEY, body TEXT)");
        db->execute("INSERT INTO t (body) VALUES ('kept')");
    }

    {
        schemata::SqliteOptions options;
        options.path      = path.string();
        options.read_only = true;
        CHECK(options.wal);  // left on, and ignored, because WAL is a write

        auto db   = schemata::sqlite(options);
        auto stmt = db->prepare("SELECT body FROM t");
        CHECK(stmt->step());
        CHECK_EQ(stmt->get_string(0), std::string("kept"));

        auto mode = db->prepare("PRAGMA journal_mode");
        CHECK(mode->step());
        CHECK(mode->get_string(0) != std::string("wal"));

        // And nothing can be written through it, whatever the caller asks.
        CHECK_THROWS_AS(db->execute("INSERT INTO t (body) VALUES ('no')"), schemata::error);
    }

    CHECK(!std::filesystem::exists(std::filesystem::path(path).concat("-wal")));
    CHECK(!std::filesystem::exists(std::filesystem::path(path).concat("-shm")));

    std::filesystem::remove(path, ec);
}

// ---------------------------------------------------------------------------
// The scaffold CLI, run as a program
// ---------------------------------------------------------------------------

#if defined(SCH_SCAFFOLD_CLI)

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {

/// Run the scaffold CLI with these arguments, and return its exit code.
///
/// Deliberately not the harness's run_program(), which builds one narrow
/// string and hands it to std::system: on Windows that renders the command in
/// the console's code page, which is the very step these tests exist to check.
/// Here the arguments reach the process as wide characters, exactly as a shell
/// would pass them.
[[nodiscard]] int run_scaffold(const std::vector<std::filesystem::path>& args) {
#if defined(_WIN32)
    std::wstring command = L"\"" + std::filesystem::path(SCH_SCAFFOLD_CLI).wstring() + L"\"";
    for (const auto& arg : args) {
        command += L" \"" + arg.wstring() + L"\"";
    }
    std::vector<wchar_t> mutable_command(command.begin(), command.end());
    mutable_command.push_back(L'\0');

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};

    if (CreateProcessW(nullptr, mutable_command.data(), nullptr, nullptr, FALSE, 0, nullptr,
                       nullptr, &startup, &process) == 0) {
        return -1;
    }
    WaitForSingleObject(process.hProcess, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(process.hProcess, &code);
    CloseHandle(process.hProcess);
    CloseHandle(process.hThread);
    return static_cast<int>(code);
#else
    std::string command = "\"" + std::string(SCH_SCAFFOLD_CLI) + "\"";
    for (const auto& arg : args) {
        command += " \"" + arg.string() + "\"";
    }
    return std::system(command.c_str()) == 0 ? 0 : 1;
#endif
}

/// A name with an e-acute and two Han characters, written as escapes so this
/// file stays ASCII. The bytes are UTF-8 whatever the compiler's own source
/// and execution character sets are.
[[nodiscard]] std::filesystem::path odd_named(std::u8string_view prefix) {
    std::u8string name(prefix);
    name += u8"café_測試_";

    const auto stamp =
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    name.append(stamp.begin(), stamp.end());
    return std::filesystem::path(name);
}

/// A SQLite database holding one table, in rollback-journal mode.
void write_a_database(const std::filesystem::path& path) {
    schemata::SqliteOptions options;
    // SQLite takes a file name as UTF-8 on every platform, which is not what
    // path::string() gives on Windows.
    const auto utf8 = path.u8string();
    options.path     = std::string(utf8.begin(), utf8.end());
    options.wal      = false;

    auto db = schemata::sqlite(options);
    db->execute("CREATE TABLE customers (id INTEGER PRIMARY KEY, name TEXT NOT NULL)");
}

} // namespace

TEST(sqlite, the_cli_scaffolds_through_a_path_the_ansi_code_page_cannot_spell) {
    // Windows hands a narrow main() its arguments in the process's ANSI code
    // page, so a directory named with an e-acute and a CJK character arrived
    // as question marks. The tool then reported the files it had written --
    // into a directory nobody had named -- and the one the operator asked for
    // held nothing.
    const auto base = std::filesystem::temp_directory_path() / odd_named(u8"schemata_cli_");

    std::error_code ec;
    std::filesystem::create_directories(base, ec);
    CHECK(!ec);

    const auto database = base / odd_named(u8"db_");
    write_a_database(database);

    const auto out = base / odd_named(u8"out_");

    std::filesystem::path from("sqlite:");
    from += database;  // concatenated, so it stays one argument

    CHECK_EQ(run_scaffold({"scaffold", "--from", from, "--out", out}), 0);

    // Written where it was asked for, with the name it was asked for.
    CHECK(std::filesystem::exists(out / "Customer.h"));
    CHECK(std::filesystem::exists(out / "Schema.h"));

    std::filesystem::remove_all(base, ec);
}

TEST(sqlite, the_cli_reads_the_database_without_writing_to_it) {
    // The CLI opened read-write, so scaffolding somebody's database left a
    // -wal and a -shm file beside it and switched its journal mode for every
    // application that opens it afterwards -- a lasting change to production
    // data, made by a tool that only reads.
    const auto base = std::filesystem::temp_directory_path() /
                      std::format("schemata_cli_ro_{}", std::chrono::steady_clock::now()
                                                            .time_since_epoch()
                                                            .count());
    std::error_code ec;
    std::filesystem::create_directories(base, ec);

    const auto database = base / "app.db";
    write_a_database(database);

    std::filesystem::path from("sqlite:");
    from += database;

    CHECK_EQ(run_scaffold({"scaffold", "--from", from, "--out", base / "gen"}), 0);
    CHECK(std::filesystem::exists(base / "gen" / "Customer.h"));

    CHECK(!std::filesystem::exists(std::filesystem::path(database).concat("-wal")));
    CHECK(!std::filesystem::exists(std::filesystem::path(database).concat("-shm")));

    {
        schemata::SqliteOptions options;
        options.path = database.string();
        options.wal  = false;
        auto db      = schemata::sqlite(options);
        auto mode    = db->prepare("PRAGMA journal_mode");
        CHECK(mode->step());
        CHECK(mode->get_string(0) != std::string("wal"));
    }

    std::filesystem::remove_all(base, ec);
}

TEST(sqlite, the_cli_refuses_a_database_that_is_not_there) {
    // It used to create one, scaffold the empty result, and report that the
    // database had no tables -- about a file it had made itself, a moment
    // earlier, next to the one that was meant.
    const auto base = std::filesystem::temp_directory_path() /
                      std::format("schemata_cli_missing_{}", std::chrono::steady_clock::now()
                                                                 .time_since_epoch()
                                                                 .count());
    std::error_code ec;
    std::filesystem::create_directories(base, ec);

    const auto missing = base / "not_here.db";

    std::filesystem::path from("sqlite:");
    from += missing;

    CHECK(run_scaffold({"scaffold", "--from", from, "--out", base / "gen"}) != 0);
    CHECK(!std::filesystem::exists(missing));

    std::filesystem::remove_all(base, ec);
}

#endif // SCH_SCAFFOLD_CLI

// ---------------------------------------------------------------------------
// CHECK constraints
//
// The rule a model could not say before: 85 of the checks in the schema that
// drove this work are inside a CREATE TABLE, and without a word for them a
// model that adopted such a table proposed a rebuild that would have thrown
// every one of them away.
// ---------------------------------------------------------------------------

TEST(sqlite, a_model_check_is_written_into_the_table_and_enforced) {
    auto db = memory_db();

    Model model;
    model.add<ddl_reader::Character>();
    CHECK_NOTHROW(schemata::ensure_schema(*db, model));

    // Enforced, which is the only part that matters to the database. A model
    // that emitted the clause somewhere the engine ignored it would pass every
    // text comparison in this file and protect nothing.
    CHECK_NOTHROW(db->execute("INSERT INTO hb_characters (level, gender) VALUES (10, 1)"));
    CHECK_THROWS_AS(db->execute("INSERT INTO hb_characters (level, gender) VALUES (0, 0)"),
                    schemata::check_violation);
    CHECK_THROWS_AS(db->execute("INSERT INTO hb_characters (level, gender) VALUES (10, 7)"),
                    schemata::check_violation);
    // The table constraint, which names two columns and so belongs to neither.
    CHECK_THROWS_AS(db->execute("INSERT INTO hb_characters (level, gender) VALUES (5, 1)"),
                    schemata::check_violation);
}

TEST(sqlite, a_model_check_reads_back_as_itself) {
    // The round trip: what the model wrote, through SQLite's stored CREATE
    // TABLE, back through the reader, and recognised. Without this every run
    // would propose adding a constraint the table already had -- and on SQLite
    // adding one means rebuilding the table, so the cost would be the whole
    // table copied, every start, for ever.
    auto db = memory_db();

    Model model;
    model.add<ddl_reader::Character>();
    schemata::ensure_schema(*db, model);

    const auto drift = schemata::verify_schema(*db, model);
    if (!drift.empty()) {
        sch_test::fail(__FILE__, __LINE__,
                       "a CHECK this library wrote read back as drift: " + drift.report());
    }
    CHECK_EQ(schemata::ensure_schema(*db, model).applied, std::size_t{0});
}

TEST(sqlite, a_model_check_is_satisfied_by_one_a_migration_spelled_differently) {
    // The adoption case, and the reason the comparison is on tokens. Nothing
    // here is spelled the way the model spells it: the identifiers are quoted,
    // the keywords are the other case, the operands of IN are packed, and the
    // whole of each expression carries brackets it does not need. It is the
    // same schema.
    auto db = memory_db();
    db->execute("CREATE TABLE hb_characters ("
                "  id INTEGER PRIMARY KEY,"
                "  level INTEGER NOT NULL CHECK ((\"level\" >= 1)),"
                "  gender INTEGER NOT NULL check(`gender` in(0,1)),"
                "  CONSTRAINT whatever_they_called_it "
                "    CHECK (\"gender\" = 0 or \"level\" >= 10))");

    Model model;
    model.add<ddl_reader::Character>();

    const auto drift = schemata::verify_schema(*db, model);
    if (!drift.empty()) {
        sch_test::fail(__FILE__, __LINE__,
                       "a CHECK spelled another way read as drift: " + drift.report());
    }
    CHECK_EQ(schemata::ensure_schema(*db, model).applied, std::size_t{0});
}

TEST(sqlite, a_check_the_table_does_not_have_is_drift_and_takes_a_rebuild) {
    auto db = memory_db();
    db->execute("CREATE TABLE hb_characters ("
                "  id INTEGER PRIMARY KEY,"
                "  level INTEGER NOT NULL,"
                "  gender INTEGER NOT NULL)");

    Model model;
    model.add<ddl_reader::Character>();

    db->execute("INSERT INTO hb_characters (id, level, gender) VALUES (1, 0, 0)");
    db->execute("INSERT INTO hb_characters (id, level, gender) VALUES (2, 20, 1)");

    const auto drift = schemata::verify_schema(*db, model);
    CHECK(!drift.empty());
    CHECK_EQ(drift.operations.size(), std::size_t{1});
    CHECK_EQ(to_string(drift.operations.front().kind), std::string_view("rebuild_table"));

    // Destructive, and rightly: a row already there breaks the rule, and the
    // report says how many and which.
    CHECK_EQ(to_string(drift.operations.front().severity), std::string_view("destructive"));
    CHECK(drift.report().find("level >= 1") != std::string::npos);
    CHECK(drift.report().find("1 row(s) break CHECK (level >= 1), the first keyed (id) = "
                              "('1')") != std::string::npos);

    // So it is refused until somebody says otherwise.
    CHECK_THROWS_AS(schemata::ensure_schema(*db, model), schemata::schema_error);

    // With no row breaking it, the rebuild copies every row into the new
    // table as it stands: additive, and made without being asked.
    db->execute("UPDATE hb_characters SET level = 1 WHERE id = 1");
    const auto clean = schemata::verify_schema(*db, model);
    CHECK_EQ(clean.operations.size(), std::size_t{1});
    CHECK(!clean.has_destructive());
    CHECK_NOTHROW(schemata::ensure_schema(*db, model));
    CHECK(schemata::verify_schema(*db, model).empty());
    CHECK_EQ(count_of(*db, "SELECT COUNT(*) FROM hb_characters"), std::int64_t{2});
    CHECK_THROWS_AS(db->execute("INSERT INTO hb_characters (level, gender) VALUES (0, 0)"),
                    schemata::check_violation);
}

TEST(sqlite, a_check_changed_under_its_own_name_is_an_additive_rebuild) {
    // Helbreath's HB-0451 on SQLite, where a changed CHECK takes a rebuild.
    // The live rule is the one the model redefines, not one the rebuild would
    // lose, so a loosened rule every row meets is made without being asked --
    // over the row under its name, and on the column, where SQLite keeps it
    // unnamed beside the column -- and a tightened one some row breaks is
    // refused naming it.
    const auto tiers = [](std::string_view rule, bool on_column) {
        Column id;
        id.name        = "id";
        id.type        = ColumnType::int64;
        id.primary_key = true;
        Column tier;
        tier.name = "tier";
        tier.type = ColumnType::int32;
        if (on_column) {
            tier.check = std::string(rule);
        }
        Table table;
        table.name    = "ck_tiers";
        table.columns = {id, tier};
        if (!on_column) {
            table.checks.push_back(TableCheck{"CK_ck_tiers_range", std::string(rule)});
        }
        Model model;
        model.add_table(std::move(table));
        return model;
    };
    for (const bool on_column : {false, true}) {
        const std::string what = on_column ? "column" : "table";
        auto              db   = memory_db();
        schemata::ensure_schema(*db, tiers("tier BETWEEN 1 AND 5", on_column));
        db->execute("INSERT INTO ck_tiers (id, tier) VALUES (1, 5)");

        const auto respelled =
            schemata::verify_schema(*db, tiers("(\"tier\" between 1 and 5)", on_column));
        if (!respelled.empty()) {
            sch_test::fail(__FILE__, __LINE__, what + " respelled: " + respelled.report());
        }

        const auto loose = tiers("tier BETWEEN 1 AND 6", on_column);
        const auto drift = schemata::verify_schema(*db, loose);
        CHECK_EQ(drift.operations.size(), std::size_t{1});
        if (drift.has_destructive()) {
            sch_test::fail(__FILE__, __LINE__, what + " loosened: " + drift.report());
        }
        CHECK_NOTHROW(schemata::ensure_schema(*db, loose));
        CHECK_NOTHROW(db->execute("INSERT INTO ck_tiers (id, tier) VALUES (2, 6)"));
        CHECK_THROWS_AS(db->execute("INSERT INTO ck_tiers (id, tier) VALUES (3, 7)"),
                        schemata::check_violation);
        CHECK_EQ(count_of(*db, "SELECT COUNT(*) FROM ck_tiers"), std::int64_t{2});
        const auto settled = schemata::verify_schema(*db, loose);
        if (!settled.empty()) {
            sch_test::fail(__FILE__, __LINE__, what + " after: " + settled.report());
        }

        const auto tight = tiers("tier BETWEEN 1 AND 4", on_column);
        CHECK(schemata::verify_schema(*db, tight).has_destructive());
        CHECK_THROWS_AS(schemata::ensure_schema(*db, tight), schemata::schema_error);
        db->execute("UPDATE ck_tiers SET tier = 4");
        CHECK_NOTHROW(schemata::ensure_schema(*db, tight));
        CHECK_THROWS_AS(db->execute("INSERT INTO ck_tiers (id, tier) VALUES (3, 5)"),
                        schemata::check_violation);
        CHECK(schemata::verify_schema(*db, tight).empty());
    }
}

TEST(sqlite, a_second_unnamed_check_beside_a_column_is_the_databases_own) {
    // An unnamed CHECK beside a column is the model's column CHECK only where
    // it is the one there. Beside another, it was taken for the model's rule
    // redefined and the rebuild dropped it.
    auto db = memory_db();
    db->execute("CREATE TABLE ck_pair (id INTEGER PRIMARY KEY, tier INTEGER NOT NULL "
                "CHECK (tier > 0) CHECK (tier < 100))");
    db->execute("INSERT INTO ck_pair (id, tier) VALUES (1, 5)");

    Column id;
    id.name        = "id";
    id.type        = ColumnType::int64;
    id.primary_key = true;
    Column tier;
    tier.name  = "tier";
    tier.type  = ColumnType::int32;
    tier.check = "tier > 0";
    Table table;
    table.name    = "ck_pair";
    table.columns = {id, tier};
    Model model;
    model.add_table(std::move(table));

    const auto drift = schemata::verify_schema(*db, model);
    if (!drift.empty()) {
        sch_test::fail(__FILE__, __LINE__, drift.report());
    }
    CHECK_EQ(schemata::ensure_schema(*db, model).applied, std::size_t{0});
    CHECK_THROWS_AS(db->execute("INSERT INTO ck_pair (id, tier) VALUES (2, 100)"),
                    schemata::check_violation);
}

TEST(sqlite, a_new_foreign_key_every_row_meets_is_an_additive_rebuild) {
    // The pilot's R35 on SQLite. A new key means a rebuild, which copies every
    // row and then checks the keys; an orphan rolls it back. So the table is
    // asked first: with none, the rebuild costs nothing and is made without
    // being asked; with one, it is refused naming the rows. A row holding
    // NULL in the key passes.
    auto db = memory_db();
    db->execute("CREATE TABLE fk_parent (id INTEGER PRIMARY KEY)");
    db->execute("CREATE TABLE fk_child (id INTEGER PRIMARY KEY, parent_id INTEGER)");
    db->execute("INSERT INTO fk_parent (id) VALUES (1)");
    db->execute("INSERT INTO fk_child (id, parent_id) VALUES (1, 1), (2, NULL), (3, 99)");

    const auto integer = [](std::string name, bool key, bool nullable) {
        Column c;
        c.name        = std::move(name);
        c.type        = ColumnType::int64;
        c.primary_key = key;
        c.nullable    = nullable;
        return c;
    };
    Table parent;
    parent.name    = "fk_parent";
    parent.columns = {integer("id", true, false)};
    Table child;
    child.name    = "fk_child";
    child.columns = {integer("id", true, false), integer("parent_id", false, true)};
    ForeignKey fk;
    fk.name               = "FK_fk_child_parent";
    fk.columns            = {"parent_id"};
    fk.referenced_table   = "fk_parent";
    fk.referenced_columns = {"id"};
    child.foreign_keys.push_back(fk);
    Model model;
    model.add_table(parent);
    model.add_table(child);

    const auto drift = schemata::verify_schema(*db, model);
    CHECK(drift.has_destructive());
    CHECK(drift.report().find("1 row(s) reference no row of 'fk_parent' (foreign key "
                              "'FK_fk_child_parent'), the first (parent_id) = ('99')") !=
          std::string::npos);
    CHECK_THROWS_AS(schemata::ensure_schema(*db, model), schemata::schema_error);

    db->execute("DELETE FROM fk_child WHERE id = 3");
    CHECK(!schemata::verify_schema(*db, model).has_destructive());
    CHECK_NOTHROW(schemata::ensure_schema(*db, model));
    CHECK(schemata::verify_schema(*db, model).empty());
    CHECK_EQ(count_of(*db, "SELECT COUNT(*) FROM fk_child"), std::int64_t{2});
    CHECK_THROWS_AS(db->execute("INSERT INTO fk_child (id, parent_id) VALUES (4, 42)"),
                    schemata::constraint_violation);
}

TEST(sqlite, a_check_naming_a_column_the_run_adds_is_asked_with_the_value_the_rows_take) {
    // A CHECK over the row naming a column this run adds cannot be put to the
    // rows as it stands: the column is not there to read. Asked anyway, SQLite
    // read the double-quoted name it had no column for as a string,
    // `'extra' < 3`, and answered for that -- no row broke it, the rebuild was
    // additive, and it failed copying a row whose `extra` took the default 5.
    // Every row takes that default, so the rule is asked with it in the
    // column's place: the row breaks it, and the rebuild is destructive,
    // saying how many; empty, it costs nothing and is made.
    auto db = memory_db();
    db->execute("CREATE TABLE ck_items (id INTEGER PRIMARY KEY, qty INTEGER)");
    db->execute("INSERT INTO ck_items (id, qty) VALUES (1, 5)");

    Column id;
    id.name        = "id";
    id.type        = ColumnType::int64;
    id.primary_key = true;
    Column qty;
    qty.name     = "qty";
    qty.type     = ColumnType::int64;
    qty.nullable = true;
    Column extra;
    extra.name        = "extra";
    extra.type        = ColumnType::int64;
    extra.default_sql = "5";
    TableCheck small;
    small.name       = "CK_ck_items_small";
    small.expression = "\"extra\" < 3";
    Table table;
    table.name    = "ck_items";
    table.columns = {id, qty, extra};
    table.checks  = {small};
    Model model;
    model.add_table(table);

    const auto drift = schemata::verify_schema(*db, model);
    CHECK(drift.has_destructive());
    CHECK(drift.report().find("on column 'extra' this run adds") != std::string::npos);
    CHECK(drift.report().find("1 row(s) break CHECK (\"extra\" < 3) with 'extra' = 5, the "
                              "first keyed (id) = ('1')") != std::string::npos);
    CHECK_THROWS_AS(schemata::ensure_schema(*db, model), schemata::schema_error);
    CHECK_EQ(count_of(*db, "SELECT COUNT(*) FROM ck_items"), std::int64_t{1});

    db->execute("DELETE FROM ck_items");
    CHECK(!schemata::verify_schema(*db, model).has_destructive());
    CHECK_NOTHROW(schemata::ensure_schema(*db, model));
    CHECK(schemata::verify_schema(*db, model).empty());
    CHECK_THROWS_AS(db->execute("INSERT INTO ck_items (id, qty, extra) VALUES (2, 1, 7)"),
                    schemata::check_violation);

    // A nullable column with no default holds NULL in every row, which the
    // rule lets through: the rebuild adding it is additive, rows and all.
    db->execute("INSERT INTO ck_items (id, qty, extra) VALUES (3, 1, 2)");
    Column note;
    note.name     = "note";
    note.type     = ColumnType::int64;
    note.nullable = true;
    note.check    = "note > 0";
    table.columns.push_back(note);
    Model noted;
    noted.add_table(table);
    const auto nullable = schemata::verify_schema(*db, noted);
    if (nullable.has_destructive()) {
        sch_test::fail(__FILE__, __LINE__, nullable.report());
    }
    CHECK_NOTHROW(schemata::ensure_schema(*db, noted));
    CHECK(schemata::verify_schema(*db, noted).empty());
    CHECK_EQ(count_of(*db, "SELECT COUNT(*) FROM ck_items WHERE note IS NULL"),
             std::int64_t{1});
    CHECK_THROWS_AS(db->execute("INSERT INTO ck_items (id, qty, extra, note) VALUES (4, 1, 2, "
                                "0)"),
                    schemata::check_violation);
}

TEST(sqlite, an_added_columns_check_waits_for_a_backfill_on_opt_in) {
    // SCH-0044: the same refusal as above, held back instead under
    // DiffOptions::hold_back_for_backfill -- the column goes in, the CHECK
    // waits, and the run after the backfill adds it, or refuses it without one.
    auto db = memory_db();
    db->execute("CREATE TABLE ck_levels (id INTEGER PRIMARY KEY)");
    db->execute("INSERT INTO ck_levels (id) VALUES (1), (2)");

    Column id;
    id.name        = "id";
    id.type        = ColumnType::int64;
    id.primary_key = true;
    Column lvl;
    lvl.name        = "lvl";
    lvl.type        = ColumnType::int64;
    lvl.default_sql = "0";
    lvl.check       = "lvl <> '0'";
    Table table;
    table.name    = "ck_levels";
    table.columns = {id, lvl};
    Model model;
    model.add_table(table);

    schemata::DiffOptions hold;
    hold.hold_back_for_backfill = true;
    const auto held = schemata::ensure_schema(*db, model, hold);
    CHECK_EQ(held.deferred_checks.size(), std::size_t{1});
    CHECK_EQ(count_of(*db, "SELECT COUNT(*) FROM ck_levels WHERE lvl = 0"), std::int64_t{2});
    CHECK_THROWS_AS(schemata::ensure_schema(*db, model), schemata::schema_error);
    CHECK_THROWS_AS(schemata::ensure_schema(*db, model, hold), schemata::schema_error);

    db->execute("UPDATE ck_levels SET lvl = 1");
    CHECK_NOTHROW(schemata::ensure_schema(*db, model, hold));
    CHECK(schemata::verify_schema(*db, model).empty());
    CHECK_THROWS_AS(db->execute("INSERT INTO ck_levels (id, lvl) VALUES (3, 0)"),
                    schemata::check_violation);
}

TEST(sqlite, the_value_an_added_column_gives_is_read_as_the_column_holds_it) {
    // SQLite gives a bare number no affinity and an INTEGER column its own, so
    // `lvl <> '0'` turns the string into 0 for a column holding 0 and is
    // false, where `(0) <> '0'` compares a number with a string and is true.
    // Asked with the bare default, no row broke the rule, the rebuild was
    // additive, and it failed copying the rows. The default is read as the
    // column holds it, and the rebuild is destructive, saying how many.
    auto db = memory_db();
    db->execute("CREATE TABLE ck_levels (id INTEGER PRIMARY KEY)");
    db->execute("INSERT INTO ck_levels (id) VALUES (1), (2)");

    Column id;
    id.name        = "id";
    id.type        = ColumnType::int64;
    id.primary_key = true;
    const auto grown = [&](ColumnType type, bool nullable, std::string default_sql,
                           std::string check) {
        Column lvl;
        lvl.name        = "lvl";
        lvl.type        = type;
        lvl.nullable    = nullable;
        lvl.default_sql = std::move(default_sql);
        lvl.check       = std::move(check);
        Table table;
        table.name    = "ck_levels";
        table.columns = {id, lvl};
        Model model;
        model.add_table(table);
        return model;
    };

    for (const std::string rule : {"lvl <> '0'", "lvl NOT IN ('0')"}) {
        const auto drift = schemata::verify_schema(*db, grown(ColumnType::int64, false, "0",
                                                              rule));
        CHECK(drift.has_destructive());
        CHECK(drift.report().find(std::format("2 row(s) break CHECK ({}) with 'lvl' = 0, the "
                                              "first keyed (id) = ('1')",
                                              rule)) != std::string::npos);
        CHECK_THROWS_AS(
            schemata::ensure_schema(*db, grown(ColumnType::int64, false, "0", rule)),
            schemata::schema_error);
    }

    // TRUE, FALSE and a negative number are read the same way, and so is an
    // explicit DEFAULT NULL on a nullable column: NULL, which the rule lets
    // through.
    const auto clean = [&](const Model& model, int line) {
        const auto drift = schemata::verify_schema(*db, model);
        if (drift.has_destructive()) {
            sch_test::fail(__FILE__, line, drift.report());
        }
    };
    clean(grown(ColumnType::boolean, false, "TRUE", "lvl = '1'"), __LINE__);
    const auto falsy = grown(ColumnType::boolean, false, "FALSE", "lvl = '1'");
    CHECK(schemata::verify_schema(*db, falsy).report().find(
              "2 row(s) break CHECK (lvl = '1') with 'lvl' = FALSE") != std::string::npos);
    clean(grown(ColumnType::int64, false, "-5", "lvl = '-5'"), __LINE__);
    const auto negative = grown(ColumnType::int64, false, "-5", "lvl >= 0");
    CHECK(schemata::verify_schema(*db, negative).report().find(
              "2 row(s) break CHECK (lvl >= 0) with 'lvl' = -5") != std::string::npos);
    const auto nulled = grown(ColumnType::int64, true, "NULL", "lvl <> '0'");
    clean(nulled, __LINE__);
    CHECK_NOTHROW(schemata::ensure_schema(*db, nulled));
    CHECK_EQ(count_of(*db, "SELECT COUNT(*) FROM ck_levels WHERE lvl IS NULL"),
             std::int64_t{2});
    CHECK_THROWS_AS(db->execute("INSERT INTO ck_levels (id, lvl) VALUES (3, 0)"),
                    schemata::check_violation);
}

TEST(sqlite, a_check_the_model_does_not_declare_is_left_alone) {
    // The other direction, and the stance this library takes everywhere else:
    // a database may enforce more than the model says. Proposing to drop what
    // the model has no words for is how a differ makes an application's own
    // rules its business.
    //
    // `gender <> 9` rather than `gender >= 0` on purpose: the second is the
    // library's own spelling for an unsigned column, and the reader claims it
    // as one -- which is a statement about the column's type rather than a
    // constraint left over for anybody to keep.
    auto db = memory_db();
    db->execute("CREATE TABLE hb_characters ("
                "  id INTEGER PRIMARY KEY,"
                "  level INTEGER NOT NULL,"
                "  gender INTEGER NOT NULL CHECK (gender <> 9))");

    Model model;
    model.add<ddl_reader::CharacterUnchecked>();

    CHECK(schemata::verify_schema(*db, model).empty());
    CHECK_EQ(schemata::ensure_schema(*db, model).applied, std::size_t{0});
    CHECK_THROWS_AS(db->execute("INSERT INTO hb_characters (level, gender) VALUES (1, 9)"),
                    schemata::check_violation);
}

TEST(sqlite, a_rebuild_says_which_check_it_would_take_away) {
    // And when something else does force the table to be rebuilt, the rule
    // nobody modelled is named rather than quietly regenerated away.
    auto db = memory_db();
    db->execute("CREATE TABLE hb_characters ("
                "  id INTEGER PRIMARY KEY,"
                "  level INTEGER NOT NULL,"
                "  gender INTEGER NOT NULL CHECK (gender <> 9))");

    Model model;
    model.add<ddl_reader::Character>();

    const auto drift = schemata::verify_schema(*db, model);
    CHECK_EQ(drift.operations.size(), std::size_t{1});
    const auto& report = drift.operations.front().description;

    // The model's own three are being added, and are not losses.
    CHECK(report.find("add CHECK (level >= 1)") != std::string::npos);
    // The application's is, and is named.
    CHECK(report.find("CHECK (gender <> 9)") != std::string::npos);
}

TEST(sqlite, a_check_on_a_column_with_an_enumeration_keeps_both) {
    // `one_of` already writes a CHECK of its own on SQLite. A model that also
    // declares one has to end up with both, and the reader has to hand both
    // back -- the derived one into `allowed`, the model's into the diff.
    auto db = memory_db();

    Model model;
    model.add<ddl_reader::Ticket>();
    schemata::ensure_schema(*db, model);

    CHECK(schemata::verify_schema(*db, model).empty());
    CHECK_THROWS_AS(db->execute("INSERT INTO tickets (state, weight) VALUES ('nope', 1)"),
                    schemata::check_violation);
    CHECK_THROWS_AS(db->execute("INSERT INTO tickets (state, weight) VALUES ('open', 0)"),
                    schemata::check_violation);
    CHECK_NOTHROW(db->execute("INSERT INTO tickets (state, weight) VALUES ('open', 1)"));
}

TEST(sqlite, a_non_negative_check_on_a_signed_column_is_the_models_own) {
    // `CHECK (x >= 0)` on an INTEGER is what SQLite uses to mean unsigned, so
    // the reader takes it back as an unsigned type. A model declaring the same
    // rule on a signed member wrote exactly that CHECK and then read it back as
    // a column of the wrong signedness with its own CHECK missing: drift on
    // both counts, on every run, and a rebuild that could never converge.
    // Forty-five of the checks in the schema that drove this have that shape.
    auto db = memory_db();

    Model model;
    model.add<ddl_reader::Timing>();
    schemata::ensure_schema(*db, model);

    const auto drift = schemata::verify_schema(*db, model);
    if (!drift.empty()) {
        sch_test::fail(__FILE__, __LINE__,
                       "a non-negative CHECK read back as drift: " + drift.report());
    }
    CHECK_EQ(schemata::ensure_schema(*db, model).applied, std::size_t{0});
    CHECK_THROWS_AS(db->execute("INSERT INTO timings (duration_ms) VALUES (-1)"),
                    schemata::check_violation);
}

TEST(sqlite, a_non_negative_check_a_migration_wrote_is_matched_on_a_signed_column) {
    auto db = memory_db();
    db->execute("CREATE TABLE timings ("
                "  id INTEGER PRIMARY KEY,"
                "  duration_ms INTEGER NOT NULL CHECK (duration_ms   >= 0))");

    Model model;
    model.add<ddl_reader::Timing>();

    const auto drift = schemata::verify_schema(*db, model);
    if (!drift.empty()) {
        sch_test::fail(__FILE__, __LINE__,
                       "a migration's non-negative CHECK read as drift: " + drift.report());
    }
    CHECK_EQ(schemata::ensure_schema(*db, model).applied, std::size_t{0});
}

TEST(sqlite, a_signed_column_that_declares_no_check_still_sees_the_one_it_lacks) {
    // The fix must not hide the case it sits beside: a model with no rule
    // against a column that refuses negatives is still a difference, and still
    // says so.
    auto db = memory_db();
    db->execute("CREATE TABLE timings ("
                "  id INTEGER PRIMARY KEY,"
                "  duration_ms INTEGER NOT NULL CHECK (duration_ms >= 0))");

    Model model;
    model.add<ddl_reader::TimingUnchecked>();
    CHECK(!schemata::verify_schema(*db, model).empty());
}

namespace {

/// verify_schema() reports nothing, or the test fails with what it did report.
template <typename Entity>
void matches(const char* file, int line, schemata::driver::Connection& db) {
    Model model;
    model.add<Entity>();
    const auto drift = schemata::verify_schema(db, model);
    if (!drift.empty()) {
        sch_test::fail(file, line, "unexpected drift: " + drift.report());
    }
}

} // namespace

TEST(sqlite, two_check_clauses_match_one_conjunction) {
    // The pilot's repro. The table refuses exactly the rows the model does, and
    // was proposed a destructive rebuild to say so in one clause instead of two.
    for (const auto* ddl : {
             "CREATE TABLE ranged (id INTEGER PRIMARY KEY,"
             "  x INTEGER NOT NULL CHECK (x >= 0) CHECK (x <= 10))",
             "CREATE TABLE ranged (id INTEGER PRIMARY KEY,"
             "  x INTEGER NOT NULL CHECK (x <= 10) CHECK (x >= 0))",
         }) {
        auto db = memory_db();
        db->execute(ddl);
        matches<ddl_reader::Ranged>(__FILE__, __LINE__, *db);
    }
}

TEST(sqlite, two_check_clauses_match_one_conjunction_without_the_unsigned_reading) {
    // The same, with nothing the reader would take for an unsigned column --
    // so the fix is about conjunctions, not only about `>= 0`.
    auto db = memory_db();
    db->execute("CREATE TABLE ranged (id INTEGER PRIMARY KEY,"
                "  x INTEGER NOT NULL CHECK (x >= 1) CHECK (x <= 10))");
    matches<ddl_reader::RangedFromOne>(__FILE__, __LINE__, *db);
}

TEST(sqlite, one_conjunction_matches_a_model_that_splits_it) {
    auto db = memory_db();
    db->execute("CREATE TABLE ranged (id INTEGER PRIMARY KEY,"
                "  x INTEGER NOT NULL CHECK (x >= 0 AND x <= 10))");
    matches<ddl_reader::RangedSplit>(__FILE__, __LINE__, *db);
    matches<ddl_reader::Ranged>(__FILE__, __LINE__, *db);
}

TEST(sqlite, an_unsigned_member_matches_a_conjunction_that_refuses_negatives) {
    // `x >= 0` inside a larger rule is still what makes the column unsigned.
    auto db = memory_db();
    db->execute("CREATE TABLE ranged (id INTEGER PRIMARY KEY,"
                "  x INTEGER NOT NULL CHECK (x >= 0 AND x <= 10))");
    matches<ddl_reader::RangedUnsigned>(__FILE__, __LINE__, *db);
}

TEST(sqlite, a_conjunction_the_model_does_not_declare_leaves_a_signed_member_signed) {
    // The rule above reads a column as unsigned for a member that is. For one
    // that is not, and a model that says nothing about the CHECK, the table's
    // rule is left where it is -- not reported as a column of the wrong
    // signedness and rebuilt away.
    auto db = memory_db();
    db->execute("CREATE TABLE ranged (id INTEGER PRIMARY KEY,"
                "  x INTEGER NOT NULL CHECK (x >= 0 AND x <= 10))");
    matches<ddl_reader::RangedPlain>(__FILE__, __LINE__, *db);
}

TEST(sqlite, a_rule_over_the_row_leaves_signed_members_signed) {
    // `a >= 0` and `b >= 0` are terms of one table constraint the model
    // declares, on two members that are signed.
    auto db = memory_db();
    db->execute("CREATE TABLE pairs (id INTEGER PRIMARY KEY,"
                "  a INTEGER NOT NULL, b INTEGER NOT NULL,"
                "  CONSTRAINT CK_pairs_non_negative CHECK (a >= 0 AND b >= 0))");
    matches<ddl_reader::Pair>(__FILE__, __LINE__, *db);
}

TEST(sqlite, a_signed_member_may_declare_its_rule_over_the_row) {
    // The one spelling the reader takes for unsigned, written beside the
    // column, and declared by the model as a table constraint instead.
    auto db = memory_db();
    db->execute("CREATE TABLE ranged (id INTEGER PRIMARY KEY,"
                "  x INTEGER NOT NULL CHECK (x >= 0))");
    matches<ddl_reader::RangedOverRow>(__FILE__, __LINE__, *db);

    // And what the library writes for that model reads back as it.
    auto fresh = memory_db();
    Model model;
    model.add<ddl_reader::RangedOverRow>();
    schemata::ensure_schema(*fresh, model);
    matches<ddl_reader::RangedOverRow>(__FILE__, __LINE__, *fresh);
}

TEST(sqlite, a_conjunction_with_a_term_the_table_lacks_is_still_drift) {
    // The other half. Matching term by term must not turn "some of it" into
    // "all of it".
    auto db = memory_db();
    db->execute("CREATE TABLE ranged (id INTEGER PRIMARY KEY,"
                "  x INTEGER NOT NULL CHECK (x >= 0))");

    Model model;
    model.add<ddl_reader::Ranged>();
    const auto drift = schemata::verify_schema(*db, model);
    CHECK(!drift.empty());
    CHECK(drift.report().find("add CHECK (x >= 0 AND x <= 10)") != std::string::npos);
}

TEST(sqlite, a_rebuild_keeps_a_conjunction_the_model_splits_and_names_one_it_does_not) {
    // A rule the model accounts for term by term is not a loss; one with a
    // term nothing accounts for still is. `x` is nullable here and not in the
    // model, which is what forces the rebuild.
    auto db = memory_db();
    db->execute("CREATE TABLE ranged (id INTEGER PRIMARY KEY,"
                "  x INTEGER CHECK (x >= 0 AND x <= 10),"
                "  CHECK (x <> 5 AND x <> 6))");

    Model model;
    model.add<ddl_reader::RangedSplit>();
    const auto drift = schemata::verify_schema(*db, model);
    CHECK_EQ(drift.operations.size(), std::size_t{1});
    const auto& description = drift.operations.front().description;
    CHECK(description.find("CHECK (x <> 5 AND x <> 6)") != std::string::npos);
    CHECK(description.find("CHECK (x >= 0 AND x <= 10)") == std::string::npos);
}

TEST(sqlite, a_foreign_key_whose_generated_name_is_too_long_still_applies) {
    // The library named the key, then refused the name it had chosen: 65
    // characters against a limit of 64. The only way past was to name the
    // constraint by hand.
    Model model;
    model.add<ddl_reader::StatusEffect>();
    model.add<ddl_reader::StatusEffectDamageModifier>();

    const auto problems = model.validate(Dialect::sqlite);
    for (const auto& problem : problems) {
        sch_test::fail(__FILE__, __LINE__, "unexpected: " + problem);
    }

    auto db = memory_db();
    CHECK_NOTHROW(schemata::ensure_schema(*db, model));
    CHECK(schemata::verify_schema(*db, model).empty());
    CHECK_EQ(schemata::ensure_schema(*db, model).applied, std::size_t{0});
}

namespace {

[[nodiscard]] Model sky_model() {
    Model model;
    model.collation("ci", Dialect::sqlite, "NOCASE");
    model.add<ddl_reader::SkyState>();
    return model;
}

} // namespace

TEST(sqlite, a_text_key_the_table_does_not_hold_to_not_null_is_drift) {
    // SQLite's oldest quirk: a PRIMARY KEY on a rowid table does not imply NOT
    // NULL. This table stores a NULL key -- two, if asked -- while the table the
    // model builds refuses one. Every key used to be read as NOT NULL whatever
    // the table said, so the two attested as the same schema. The pilot found
    // it by writing a NULL into both.
    auto db = memory_db();
    db->execute("CREATE TABLE sky_state (map VARCHAR(32) PRIMARY KEY COLLATE NOCASE,"
                "  weather INTEGER NOT NULL)");
    CHECK_NOTHROW(db->execute("INSERT INTO sky_state (map, weather) VALUES (NULL, 1)"));
    db->execute("DELETE FROM sky_state");

    const auto model = sky_model();
    const auto drift = schemata::verify_schema(*db, model);
    CHECK_EQ(drift.operations.size(), std::size_t{1});
    CHECK(drift.has_destructive());  // a NULL key already there would fail it

    schemata::DiffOptions options;
    options.allow_destructive = true;
    CHECK_NOTHROW(schemata::ensure_schema(*db, model, options));
    CHECK(schemata::verify_schema(*db, model).empty());
    CHECK_THROWS_AS(db->execute("INSERT INTO sky_state (map, weather) VALUES (NULL, 1)"),
                    schemata::not_null_violation);
}

TEST(sqlite, a_fingerprint_recorded_under_older_rules_is_not_trusted) {
    // The case above, as a database a release candidate had already aligned.
    // v0.1.0-rc.3 read every key as NOT NULL, so it found sky_state in line
    // and recorded the model's fingerprint -- and a model that has not
    // changed hashes the same, so ensure_schema() trusted that record and
    // never read the table verify_schema() now reports.
    auto       db    = memory_db();
    const auto model = sky_model();
    schemata::ensure_schema(*db, model);
    db->execute("DROP TABLE sky_state");
    db->execute("CREATE TABLE sky_state (map VARCHAR(32) PRIMARY KEY COLLATE NOCASE,"
                "  weather INTEGER NOT NULL)");
    // What v0.1.0-rc.3 recorded for this model.
    db->execute("UPDATE __schemata_meta SET value = 'a27488c28aeefa3f'"
                " WHERE key = 'model_fingerprint'");

    CHECK_THROWS_AS(schemata::ensure_schema(*db, model), schemata::schema_error);

    schemata::DiffOptions options;
    options.allow_destructive = true;
    const auto healed = schemata::ensure_schema(*db, model, options);
    CHECK(!healed.skipped_by_fingerprint);
    CHECK_EQ(healed.diff.operations.size(), std::size_t{1});

    // And once healed, trusted again.
    CHECK(schemata::ensure_schema(*db, model).skipped_by_fingerprint);
    CHECK(schemata::verify_schema(*db, model).empty());
}

TEST(sqlite, a_key_the_engine_holds_to_not_null_is_not_drift) {
    // Where SQLite does refuse a NULL key the pragma says so, and nothing
    // changes: NOT NULL written out, WITHOUT ROWID, and the rowid alias,
    // which never stores a NULL because it replaces one with a new rowid.
    const auto model = sky_model();
    for (const auto* ddl : {
             "CREATE TABLE sky_state (map VARCHAR(32) NOT NULL PRIMARY KEY COLLATE NOCASE,"
             "  weather INTEGER NOT NULL)",
             "CREATE TABLE sky_state (map VARCHAR(32) PRIMARY KEY COLLATE NOCASE,"
             "  weather INTEGER NOT NULL) WITHOUT ROWID",
         }) {
        auto db = memory_db();
        db->execute(ddl);
        const auto drift = schemata::verify_schema(*db, model);
        if (!drift.empty()) {
            sch_test::fail(__FILE__, __LINE__, std::string(ddl) + " -> " + drift.report());
        }
    }

    auto db = memory_db();
    db->execute("CREATE TABLE timings (id INTEGER PRIMARY KEY, duration_ms INTEGER NOT NULL)");
    Model keyed;
    keyed.add<ddl_reader::TimingUnchecked>();
    CHECK(schemata::verify_schema(*db, keyed).empty());
}

TEST(sqlite, a_table_with_a_nullable_key_still_scaffolds) {
    // A model cannot declare a nullable key, and emit() holds every scaffold
    // to validate(). Read honestly, the key came back nullable and the
    // scaffold of a database that had one refused to exist.
    auto db = memory_db();
    db->execute("CREATE TABLE sky_state (map TEXT PRIMARY KEY, weather INTEGER NOT NULL)");

    std::vector<schemata::scaffold::GeneratedFile> files;
    CHECK_NOTHROW(files = schemata::scaffold::emit(schemata::read_schema(*db)));
    std::string entity;
    for (const auto& file : files) {
        if (file.path == "SkyState.h") {
            entity = file.content;
        }
    }
    CHECK(entity.find("std::string map") != std::string::npos);
    CHECK(entity.find("accepts NULL in 'map'") != std::string::npos);
}

TEST(sqlite, a_unique_index_under_another_collation_is_drift) {
    // The pilot's control. The model's name is unique without regard to case;
    // the index was replaced by one comparing bytes, after which 'probe_map'
    // went in beside 'Probe_Map' -- and verify_schema() said nothing.
    Model model;
    model.collation("ci", Dialect::sqlite, "NOCASE");
    model.add<ddl_reader::Map>();

    auto db = memory_db();
    schemata::ensure_schema(*db, model);
    CHECK(schemata::verify_schema(*db, model).empty());

    db->execute("DROP INDEX UX_maps_internal_name");
    db->execute("CREATE UNIQUE INDEX UX_maps_internal_name ON maps (internal_name COLLATE BINARY)");
    db->execute("INSERT INTO maps (internal_name) VALUES ('Probe_Map')");
    CHECK_NOTHROW(db->execute("INSERT INTO maps (internal_name) VALUES ('probe_map')"));

    const auto drift = schemata::verify_schema(*db, model);
    CHECK(!drift.empty());
    // Destructive, and here it would fail: those two rows are one row to the
    // index the model wants.
    CHECK(drift.has_destructive());

    // By key: `= 'probe_map'` compares under the column's NOCASE and would
    // take both rows with it.
    db->execute("DELETE FROM maps WHERE id = (SELECT MAX(id) FROM maps)");
    CHECK_EQ(count_of(*db, "SELECT COUNT(*) FROM maps"), std::int64_t{1});
    schemata::DiffOptions options;
    options.allow_destructive = true;
    // The index was changed behind the model's back, so the recorded
    // fingerprint still matches and would skip the read altogether.
    options.ignore_fingerprint = true;
    CHECK_NOTHROW(schemata::ensure_schema(*db, model, options));
    CHECK(schemata::verify_schema(*db, model).empty());
    CHECK_THROWS_AS(db->execute("INSERT INTO maps (internal_name) VALUES ('PROBE_MAP')"),
                    schemata::unique_violation);
}

TEST(sqlite, an_ordinary_index_under_another_collation_is_still_carried) {
    // The rule this sits beside: an index that enforces nothing only decides
    // which queries it can serve, and its collation is carried, not compared.
    Model model;
    model.collation("ci", Dialect::sqlite, "NOCASE");
    model.add<ddl_reader::MapIndexed>();

    auto db = memory_db();
    schemata::ensure_schema(*db, model);
    db->execute("DROP INDEX IX_maps_internal_name");
    db->execute("CREATE INDEX IX_maps_internal_name ON maps (internal_name COLLATE BINARY)");

    const auto drift = schemata::verify_schema(*db, model);
    if (!drift.empty()) {
        sch_test::fail(__FILE__, __LINE__, "unexpected drift: " + drift.report());
    }
}

TEST(sqlite, a_run_that_changes_nothing_writes_nothing) {
    // The fingerprint was rewritten on every run that read the schema, so an
    // ensure_schema() that reported nothing applied had still written a row.
    auto  db = memory_db();
    Model model;
    model.add<ddl_reader::Account>();
    schemata::ensure_schema(*db, model);

    const auto before = count_of(*db, "SELECT total_changes()");
    schemata::DiffOptions options;
    options.ignore_fingerprint = true;
    const auto result = schemata::ensure_schema(*db, model, options);
    CHECK_EQ(result.applied, std::size_t{0});
    CHECK(!result.skipped_by_fingerprint);
    CHECK_EQ(count_of(*db, "SELECT total_changes()"), before);
}

// ---------------------------------------------------------------------------
// STRICT tables
// ---------------------------------------------------------------------------

namespace strict_tables {

/// Every kind of member there is, in a table held to its types.
struct Reading {
    std::int64_t               id     = 0;
    std::int32_t               count  = 0;
    std::uint32_t              level  = 0;
    bool                       active = false;
    double                     ratio  = 0;
    double                     price  = 0;
    std::string                code;
    std::string                name;
    std::string                status;
    schemata::timestamp        taken_at{};
    schemata::date             taken_on{};
    schemata::Blob             payload;
    std::optional<std::string> note;
};

/// The same table, with nothing said about STRICT.
struct ReadingLoose {
    std::int64_t               id     = 0;
    std::int32_t               count  = 0;
    std::uint32_t              level  = 0;
    bool                       active = false;
    double                     ratio  = 0;
    double                     price  = 0;
    std::string                code;
    std::string                name;
    std::string                status;
    schemata::timestamp        taken_at{};
    schemata::date             taken_on{};
    schemata::Blob             payload;
    std::optional<std::string> note;
};

/// The loose one again, grown two columns SQLite would refuse on a STRICT
/// table if they were spelled the way a loose one spells them.
struct ReadingWider {
    std::int64_t                id     = 0;
    std::int32_t                count  = 0;
    std::uint32_t               level  = 0;
    bool                        active = false;
    double                      ratio  = 0;
    double                      price  = 0;
    std::string                 code;
    std::string                 name;
    std::string                 status;
    schemata::timestamp         taken_at{};
    schemata::date              taken_on{};
    schemata::Blob              payload;
    std::optional<std::string>  note;
    std::optional<std::string>  label;
    std::optional<double>       tax;
};

template <typename R>
void describe_reading(schemata::EntityBuilder<R>& e) {
    e.table("readings");
    e.key("id", &R::id).identity();
    e.prop("count", &R::count);
    e.prop("level", &R::level);
    e.prop("active", &R::active);
    e.prop("ratio", &R::ratio);
    e.prop("price", &R::price).decimal(10, 2);
    e.prop("code", &R::code).max_length(3).fixed_length();
    e.prop("name", &R::name).max_length(32);
    e.prop("status", &R::status).one_of({"open", "closed"});
    e.prop("taken_at", &R::taken_at);
    e.prop("taken_on", &R::taken_on);
    e.prop("payload", &R::payload);
    e.prop("note", &R::note);
}

} // namespace strict_tables

template <>
struct schemata::Entity<strict_tables::Reading> {
    static void describe(schemata::EntityBuilder<strict_tables::Reading>& e) {
        strict_tables::describe_reading(e);
        e.strict();
    }
};

template <>
struct schemata::Entity<strict_tables::ReadingLoose> {
    static void describe(schemata::EntityBuilder<strict_tables::ReadingLoose>& e) {
        strict_tables::describe_reading(e);
    }
};

template <>
struct schemata::Entity<strict_tables::ReadingWider> {
    static void describe(schemata::EntityBuilder<strict_tables::ReadingWider>& e) {
        strict_tables::describe_reading(e);
        e.prop("label", &strict_tables::ReadingWider::label).max_length(16);
        e.prop("tax", &strict_tables::ReadingWider::tax).decimal(8, 2);
    }
};

namespace {

template <typename T>
[[nodiscard]] Model model_of() {
    Model model;
    model.add<T>();
    return model;
}

template <typename R>
[[nodiscard]] R sample_reading() {
    R r;
    r.count    = -7;
    r.level    = 3;
    r.active   = true;
    r.ratio    = 0.25;
    r.price    = 1234.5;
    r.code     = "EUR";
    r.name     = "north gauge";
    r.status   = "open";
    r.taken_at = schemata::timestamp{std::chrono::microseconds{1'700'000'000'123'456LL}};
    r.taken_on = std::chrono::year{2026} / 9 / 16;
    r.payload  = bytes_of({0, 1, 254, 255});
    r.note     = "calibrated";
    return r;
}

template <typename A, typename B>
void same_reading(const char* file, int line, const A& a, const B& b) {
    const bool same = a.count == b.count && a.level == b.level && a.active == b.active &&
                      a.ratio == b.ratio && a.price == b.price && a.code == b.code &&
                      a.name == b.name && a.status == b.status && a.taken_at == b.taken_at &&
                      a.taken_on == b.taken_on && a.payload == b.payload && a.note == b.note;
    if (!same) {
        sch_test::fail(file, line, "the reading did not come back as it was saved");
    }
}

/// Skip where this SQLite cannot make a STRICT table. The floor legs run
/// below 3.37, and `strict_is_refused_where_sqlite_cannot_create_it` is what
/// they test instead.
void needs_strict(driver::Connection& db) {
    if (parse_server_version(db.server_version()) < ServerVersion{3, 37, 0}) {
        SKIP("STRICT needs SQLite 3.37; this is " + db.server_version());
    }
}

[[nodiscard]] std::string table_sql(driver::Connection& db, std::string_view table) {
    auto stmt = db.prepare("SELECT sql FROM sqlite_master WHERE type = 'table' AND name = ?");
    stmt->bind(0, table);
    return stmt->step() ? stmt->get_string(0) : std::string{};
}

[[nodiscard]] bool is_strict(driver::Connection& db, std::string_view table) {
    const auto  snapshot = schemata::read_schema(db);
    const auto* found    = snapshot.find(table);
    return found != nullptr && found->strict;
}

} // namespace

TEST(sqlite, a_strict_table_is_written_strict_and_reads_back_as_the_model) {
    auto db = memory_db();
    needs_strict(*db);
    const auto model = model_of<strict_tables::Reading>();

    schemata::ensure_schema(*db, model);
    const auto sql = table_sql(*db, "readings");
    CHECK(sql.ends_with(") STRICT"));
    // Six type names are all a STRICT table takes.
    for (const auto* refused : {"VARCHAR", "CHAR(", "DECIMAL"}) {
        if (sql.find(refused) != std::string::npos) {
            sch_test::fail(__FILE__, __LINE__, std::format("{} in: {}", refused, sql));
        }
    }
    CHECK(is_strict(*db, "readings"));

    // The table the model built is the table the model describes, including
    // where STRICT made it spell a decimal as REAL.
    const auto drift = schemata::verify_schema(*db, model);
    if (!drift.empty()) {
        sch_test::fail(__FILE__, __LINE__, "unexpected drift: " + drift.report());
    }
    schemata::DiffOptions reread;
    reread.ignore_fingerprint = true;
    CHECK_EQ(schemata::ensure_schema(*db, model, reread).applied, std::size_t{0});

    // Every kind of value goes in and comes out through a table that checks.
    Context ctx(*db, model);
    auto    saved = sample_reading<strict_tables::Reading>();
    ctx.add(saved);
    CHECK_EQ(ctx.save_changes(), std::size_t{1});
    const auto rows = schemata::from<strict_tables::Reading>(*db, model).to_vector();
    CHECK_EQ(rows.size(), std::size_t{1});
    same_reading(__FILE__, __LINE__, rows.front(), saved);

    // And what it is there for: a writer that is not this library.
    CHECK_THROWS_AS(db->execute("UPDATE readings SET count = 'many'"),
                    schemata::constraint_violation);
    CHECK_THROWS_AS(db->execute("UPDATE readings SET payload = 'text'"),
                    schemata::constraint_violation);
}

TEST(sqlite, a_table_made_strict_is_rebuilt_and_keeps_its_rows) {
    auto db = memory_db();
    needs_strict(*db);

    const auto loose = model_of<strict_tables::ReadingLoose>();
    schemata::ensure_schema(*db, loose);
    Context before(*db, loose);
    auto    saved = sample_reading<strict_tables::ReadingLoose>();
    before.add(saved);
    CHECK_EQ(before.save_changes(), std::size_t{1});

    const auto model = model_of<strict_tables::Reading>();
    const auto drift = schemata::verify_schema(*db, model);
    CHECK_EQ(drift.operations.size(), std::size_t{1});
    // A row already there may hold what the column's type now refuses.
    CHECK(drift.has_destructive());
    CHECK(drift.report().find("make the table STRICT") != std::string::npos);
    CHECK_THROWS_AS(schemata::ensure_schema(*db, model), schemata::schema_error);
    CHECK(!is_strict(*db, "readings"));

    schemata::DiffOptions options;
    options.allow_destructive = true;
    CHECK_NOTHROW(schemata::ensure_schema(*db, model, options));
    CHECK(is_strict(*db, "readings"));
    CHECK(schemata::verify_schema(*db, model).empty());

    // VARCHAR(32), CHAR(3) and DECIMAL(10,2) were the loose table's words for
    // these columns, and a STRICT table refuses every one of them.
    const auto sql = table_sql(*db, "readings");
    CHECK(sql.find("VARCHAR") == std::string::npos);
    CHECK(sql.find("DECIMAL") == std::string::npos);

    const auto rows = schemata::from<strict_tables::Reading>(*db, model).to_vector();
    CHECK_EQ(rows.size(), std::size_t{1});
    same_reading(__FILE__, __LINE__, rows.front(), saved);
}

TEST(sqlite, a_row_a_strict_table_would_refuse_fails_the_rebuild_and_changes_nothing) {
    auto db = memory_db();
    needs_strict(*db);

    schemata::ensure_schema(*db, model_of<strict_tables::ReadingLoose>());
    // Text in an INTEGER column, which a loose table keeps as text.
    db->execute("INSERT INTO readings (count, level, active, ratio, price, code, name, status, "
                "taken_at, taken_on, payload) VALUES ('many', 1, 0, 0.5, 1.5, 'EUR', 'n', "
                "'open', '2026-09-16 00:00:00.000000', '2026-09-16', x'00')");

    schemata::DiffOptions options;
    options.allow_destructive = true;
    CHECK_THROWS_AS(
        schemata::ensure_schema(*db, model_of<strict_tables::Reading>(), options),
        schemata::constraint_violation);

    CHECK(!is_strict(*db, "readings"));
    CHECK_EQ(count_of(*db, "SELECT COUNT(*) FROM readings WHERE count = 'many'"),
             std::int64_t{1});
    CHECK(schemata::verify_schema(*db, model_of<strict_tables::ReadingLoose>()).empty());
}

TEST(sqlite, a_strict_table_the_model_does_not_declare_stays_strict) {
    // A model that says nothing about STRICT says nothing against it: the
    // table is not rebuilt to take it away, and a column added to it is one
    // it accepts -- which VARCHAR(16) and DECIMAL(8,2), the loose spellings of
    // these two, are not.
    auto db = memory_db();
    needs_strict(*db);
    schemata::ensure_schema(*db, model_of<strict_tables::Reading>());

    const auto loose = schemata::verify_schema(*db, model_of<strict_tables::ReadingLoose>());
    if (!loose.empty()) {
        sch_test::fail(__FILE__, __LINE__, "unexpected drift: " + loose.report());
    }

    const auto wider  = model_of<strict_tables::ReadingWider>();
    const auto result = schemata::ensure_schema(*db, wider);
    CHECK_EQ(result.diff.operations.size(), std::size_t{2});
    for (const auto& op : result.diff.operations) {
        CHECK(op.kind == schemata::OperationKind::add_column);
    }
    CHECK(is_strict(*db, "readings"));
    const auto drift = schemata::verify_schema(*db, wider);
    if (!drift.empty()) {
        sch_test::fail(__FILE__, __LINE__, "unexpected drift: " + drift.report());
    }
}

TEST(sqlite, a_rebuild_keeps_a_table_strict_that_the_model_declares_strict) {
    // The rebuild regenerates the table from the model, and a model that asks
    // for STRICT gets it back -- so STRICT is not something the rebuild loses,
    // and a widening one needs no opt-in.
    const auto model = model_of<strict_tables::Reading>();
    auto       built = memory_db();
    needs_strict(*built);
    schemata::ensure_schema(*built, model);

    // The same table with `note` held to NOT NULL, which the model relaxes.
    auto sql = table_sql(*built, "readings");
    const auto note = sql.find("\"note\" TEXT");
    CHECK(note != std::string::npos);
    sql.insert(note + std::string_view("\"note\" TEXT").size(), " NOT NULL");

    auto db = memory_db();
    db->execute(sql);
    CHECK(is_strict(*db, "readings"));

    const auto drift = schemata::verify_schema(*db, model);
    CHECK_EQ(drift.operations.size(), std::size_t{1});
    CHECK(!drift.has_destructive());
    CHECK(drift.report().find("STRICT") == std::string::npos);

    CHECK_NOTHROW(schemata::ensure_schema(*db, model));
    CHECK(is_strict(*db, "readings"));
    CHECK(schemata::verify_schema(*db, model).empty());
}

TEST(sqlite, a_rebuild_names_a_strict_the_model_does_not_declare) {
    // The other side: regenerated from a model that never mentions it, the
    // table would come back loose, and that is a loss to be asked about.
    auto built = memory_db();
    needs_strict(*built);
    schemata::ensure_schema(*built, model_of<strict_tables::Reading>());
    auto sql = table_sql(*built, "readings");
    const auto note = sql.find("\"note\" TEXT");
    CHECK(note != std::string::npos);
    sql.insert(note + std::string_view("\"note\" TEXT").size(), " NOT NULL");

    auto db = memory_db();
    db->execute(sql);

    const auto loose = model_of<strict_tables::ReadingLoose>();
    const auto drift = schemata::verify_schema(*db, loose);
    CHECK_EQ(drift.operations.size(), std::size_t{1});
    CHECK(drift.has_destructive());
    CHECK(drift.report().find("STRICT") != std::string::npos);

    // Taken, the table is loose, and says DECIMAL again: REAL was only ever
    // how a STRICT table could hold one.
    schemata::DiffOptions options;
    options.allow_destructive = true;
    CHECK_NOTHROW(schemata::ensure_schema(*db, loose, options));
    CHECK(!is_strict(*db, "readings"));
    CHECK(table_sql(*db, "readings").find("\"price\" DECIMAL(10,2)") != std::string::npos);
    const auto after = schemata::verify_schema(*db, loose);
    if (!after.empty()) {
        sch_test::fail(__FILE__, __LINE__, "unexpected drift: " + after.report());
    }
}

TEST(sqlite, a_rebuild_reason_says_what_changed_about_a_column) {
    // The pilot's report: "alter column 'status_effects.display_id': text ->
    // text", which is the SQLite half of the same wording -- a rebuild lists
    // its reasons, and this one named no change at all.
    const auto loose = model_of<strict_tables::ReadingLoose>();
    auto       built = memory_db();
    schemata::ensure_schema(*built, loose);

    auto       sql  = table_sql(*built, "readings");
    const auto note = sql.find("\"note\" TEXT");
    CHECK(note != std::string::npos);
    sql.insert(note + std::string_view("\"note\" TEXT").size(), " NOT NULL");

    auto db = memory_db();
    db->execute(sql);

    const auto said = schemata::verify_schema(*db, loose).report();
    CHECK(said.find("NOT NULL -> nullable") != std::string::npos);
    CHECK(said.find("text -> text") == std::string::npos);
}

TEST(sqlite, the_librarys_own_tables_are_strict_too) {
    // A database whose tables are all STRICT bar Schemata's two is a question
    // somebody has to answer. Both hold nothing but storage classes, and
    // nothing but this library writes to either.
    auto db = memory_db();
    needs_strict(*db);
    schemata::ensure_schema(*db, model_of<strict_tables::ReadingLoose>());
    schemata::migrate(*db, {schemata::Migration{"0001_probe", "probe", {"SELECT 1"}}});

    for (const auto* table : {"__schemata_meta", "__schemata_migrations"}) {
        const auto sql = table_sql(*db, table);
        if (!sql.ends_with(" STRICT")) {
            sch_test::fail(__FILE__, __LINE__, std::format("{} is not STRICT: {}", table, sql));
        }
    }
}

TEST(sqlite, a_strict_table_scaffolds_strict) {
    auto db = memory_db();
    needs_strict(*db);
    schemata::ensure_schema(*db, model_of<strict_tables::Reading>());

    bool strict = false;
    for (const auto& file : schemata::scaffold::emit(schemata::read_schema(*db))) {
        strict = strict || file.content.find("e.strict();") != std::string::npos;
    }
    CHECK(strict);
}

TEST(sqlite, strict_is_refused_where_sqlite_cannot_create_it) {
    auto db = memory_db();
    if (parse_server_version(db->server_version()) >= ServerVersion{3, 37, 0}) {
        SKIP("this SQLite has STRICT; the floor legs below 3.37 run this");
    }
    const auto model = model_of<strict_tables::Reading>();
    CHECK_THROWS_AS(schemata::ensure_schema(*db, model), schemata::schema_error);
    CHECK_THROWS_AS(schemata::verify_schema(*db, model), schemata::schema_error);
    CHECK(table_sql(*db, "readings").empty());

    // A model that asks for nothing new is unaffected.
    CHECK_NOTHROW(schemata::ensure_schema(*db, model_of<strict_tables::ReadingLoose>()));
}

// A connection is one database on SQLite, so a target schema is refused
// before anything is read, on every entry point that takes one.
TEST(sqlite, a_target_schema_is_refused) {
    auto db = schemata::sqlite(":memory:");

    schemata::DiffOptions target;
    target.schema = "world";
    CHECK_THROWS_AS((void)schemata::ensure_schema(*db, model_of<strict_tables::ReadingLoose>(),
                                                  target),
                    schemata::schema_error);
    CHECK_THROWS_AS((void)schemata::read_schema(*db, "world"), schemata::schema_error);
    CHECK_THROWS_AS((void)schemata::applied_migrations(*db, "world"), schemata::schema_error);
    CHECK_THROWS_AS((void)schemata::recorded_fingerprint(*db, "world"), schemata::schema_error);

    schemata::MigrateOptions into;
    into.schema = "world";
    CHECK_THROWS_AS(
        (void)schemata::migrate(*db, {schemata::Migration{"0001_x", "", {"SELECT 1"}}}, into),
        schemata::schema_error);
}

TEST(sqlite, the_statement_cache_lends_one_statement_per_caller) {
    auto db = schemata::sqlite(":memory:");
    schemata::driver::StatementCacheOptions cache;
    cache.max_statements = 4;
    db->set_statement_cache(cache);
    db->execute("CREATE TABLE sc (id INTEGER PRIMARY KEY, v INTEGER)");
    for (std::int64_t i = 1; i <= 3; ++i) {
        (void)schemata::execute_sql(*db, "INSERT INTO sc (id, v) VALUES (?, ?)",
                                    {schemata::Value(i), schemata::Value(i * 10)});
    }
    CHECK_EQ(db->cached_statements(), std::size_t{1});

    // The same SQL inside the loop over its own rows: a second statement,
    // not the one being read.
    const std::string_view sql = "SELECT v FROM sc WHERE id >= ? ORDER BY id";
    int rows = 0;
    {
        auto outer = db->prepare_cached(sql);
        outer->bind(0, std::int64_t{1});
        while (outer->step()) {
            auto inner = db->prepare_cached(sql);
            inner->bind(0, std::int64_t{3});
            CHECK(inner->step());
            CHECK_EQ(inner->get_int64(0), std::int64_t{30});
            ++rows;
        }
    }
    CHECK_EQ(rows, 3);
    CHECK_EQ(db->cached_statements(), std::size_t{2});

    // The table goes and comes back another shape: kept statements do not
    // block the DROP, which then empties the cache, so none runs against the
    // old table.
    db->execute("DROP TABLE sc");
    CHECK_EQ(db->cached_statements(), std::size_t{0});
    db->execute("CREATE TABLE sc (id INTEGER PRIMARY KEY, extra TEXT, v INTEGER)");
    (void)schemata::execute_sql(*db, "INSERT INTO sc (id, v) VALUES (?, ?)",
                                {schemata::Value(std::int64_t{7}),
                                 schemata::Value(std::int64_t{70})});
    {
        auto again = db->prepare_cached(sql);
        again->bind(0, std::int64_t{1});
        CHECK(again->step());
        CHECK_EQ(again->get_int64(0), std::int64_t{70});
    }

    // Shrinking closes the least recently used; zero closes the rest.
    cache.max_statements = 1;
    db->set_statement_cache(cache);
    CHECK_EQ(db->cached_statements(), std::size_t{1});
    cache.max_statements = 0;
    db->set_statement_cache(cache);
    CHECK_EQ(db->cached_statements(), std::size_t{0});
}

TEST(sqlite, a_statement_lent_across_a_clear_is_not_kept) {
    // Lent before the cache was emptied -- by clear_statement_cache(), a
    // session reset or a switch of schema -- a statement may have been
    // prepared under what the clear was for, and is closed as it comes back.
    auto db = schemata::sqlite(":memory:");
    db->execute("CREATE TABLE t (id INTEGER PRIMARY KEY)");
    schemata::driver::StatementCacheOptions cache;
    cache.max_statements = 4;
    db->set_statement_cache(cache);

    const std::string_view sql = "SELECT 1";
    {
        auto lent = db->prepare_cached(sql);
        db->clear_statement_cache();
        CHECK(lent->step());
    }
    CHECK_EQ(db->cached_statements(), std::size_t{0});
    {
        auto lent = db->prepare_cached(sql);
        db->reset_session();
    }
    CHECK_EQ(db->cached_statements(), std::size_t{0});

    // Lent after it, kept as ever.
    { auto lent = db->prepare_cached(sql); }
    CHECK_EQ(db->cached_statements(), std::size_t{1});

    // And one whose step threw is closed rather than kept.
    const std::string_view insert = "INSERT INTO t (id) VALUES (?)";
    (void)schemata::execute_sql(*db, insert, {schemata::Value(std::int64_t{1})});
    CHECK_EQ(db->cached_statements(), std::size_t{2});
    CHECK_THROWS_AS(
        (void)schemata::execute_sql(*db, insert, {schemata::Value(std::int64_t{1})}),
        schemata::unique_violation);
    CHECK_EQ(db->cached_statements(), std::size_t{1});
    (void)schemata::execute_sql(*db, insert, {schemata::Value(std::int64_t{2})});
    CHECK_EQ(db->cached_statements(), std::size_t{2});
}

TEST(sqlite, ddl_sent_through_the_connection_empties_the_statement_cache) {
    using schemata::driver::changes_schema;
    CHECK(changes_schema("CREATE TABLE t (id INT)"));
    CHECK(changes_schema("  -- a note\n alter table t add column v int"));
    CHECK(changes_schema("/* first */ DROP TABLE t"));
    CHECK(changes_schema("RENAME TABLE t TO u"));
    CHECK(changes_schema("truncate t"));
    CHECK(changes_schema("/*!40101 ALTER TABLE t ENGINE=InnoDB */"));
    CHECK(!changes_schema("SELECT * FROM t"));
    CHECK(!changes_schema("INSERT INTO t VALUES (1)"));
    CHECK(!changes_schema("UPDATE t SET v = 1"));
    CHECK(!changes_schema("DELETE FROM t"));
    CHECK(!changes_schema("USE other"));
    CHECK(!changes_schema("GRANT SELECT ON t TO someone"));
    CHECK(!changes_schema("-- CREATE TABLE t\nSELECT 1"));
    CHECK(!changes_schema("CREATED"));

    auto db = schemata::sqlite(":memory:");
    db->execute("CREATE TABLE t (id INTEGER PRIMARY KEY, a INTEGER)");
    schemata::driver::StatementCacheOptions cache;
    cache.max_statements = 8;
    db->set_statement_cache(cache);

    std::int64_t next = 0;
    const auto   fill = [&] {
        ++next;
        (void)schemata::execute_sql(*db, "INSERT INTO t (id) VALUES (?)",
                                    {schemata::Value(next)});
        (void)schemata::execute_sql(*db, "UPDATE t SET id = id WHERE id = ?",
                                    {schemata::Value(next)});
        auto stmt = db->prepare_cached("SELECT id FROM t ORDER BY id");
        CHECK(stmt->step());
    };

    // Rows only: nothing is emptied, by a cached statement or by execute().
    fill();
    CHECK_EQ(db->cached_statements(), std::size_t{3});
    db->execute("INSERT INTO t (id) VALUES (100)");
    db->execute("UPDATE t SET a = 1");
    db->execute("DELETE FROM t WHERE id = 100");
    db->execute("SELECT id FROM t");
    CHECK_EQ(db->cached_statements(), std::size_t{3});

    // DDL through execute(), past a comment and in lower case.
    db->execute("CREATE INDEX t_a ON t (a)");
    CHECK_EQ(db->cached_statements(), std::size_t{0});
    fill();
    CHECK_EQ(db->cached_statements(), std::size_t{3});
    db->execute("/* rename */ alter table t rename column a to b");
    CHECK_EQ(db->cached_statements(), std::size_t{0});

    // DDL through a prepared statement.
    fill();
    CHECK_EQ(db->cached_statements(), std::size_t{3});
    {
        auto drop = db->prepare("DROP INDEX t_a");
        CHECK(!drop->step());
    }
    CHECK_EQ(db->cached_statements(), std::size_t{0});

    // DDL the library sends itself: migrate() goes through the same watch.
    fill();
    CHECK_EQ(db->cached_statements(), std::size_t{3});
    (void)schemata::migrate(
        *db, {schemata::Migration{"0001_m", "", {"CREATE TABLE m (id INTEGER)"}}});
    CHECK_EQ(db->cached_statements(), std::size_t{0});
}

// ---------------------------------------------------------------------------
// Multi-row inserts and upserts, run identically against every engine
// ---------------------------------------------------------------------------

#include "bulk_roundtrip.h"

#define SQLITE_BULK_TEST(name) TEST(sqlite, name) { sch_test::bulk_roundtrip::name([] { return schemata::sqlite(":memory:"); }); }

SQLITE_BULK_TEST(insert_many_spans_several_statements)
SQLITE_BULK_TEST(insert_many_leaves_generated_keys_to_the_engine)
SQLITE_BULK_TEST(insert_rows_past_the_parameter_limit)
SQLITE_BULK_TEST(upsert_many_inserts_and_overwrites)
SQLITE_BULK_TEST(upsert_many_gives_new_entities_generated_keys)
SQLITE_BULK_TEST(upsert_overwrites_only_the_update_columns)
SQLITE_BULK_TEST(upsert_with_no_update_columns_leaves_rows_alone)
SQLITE_BULK_TEST(upsert_rows_writes_a_table_the_model_does_not_hold)
SQLITE_BULK_TEST(a_failure_in_a_later_statement_writes_nothing)
SQLITE_BULK_TEST(a_call_inside_a_transaction_joins_it)
SQLITE_BULK_TEST(a_bad_call_is_refused_with_nothing_sent)
SQLITE_BULK_TEST(a_context_writes_many_rows)
SQLITE_BULK_TEST(a_bulk_write_is_kept_prepared_by_its_shape)
SQLITE_BULK_TEST(the_short_statements_kept_are_bounded)
SQLITE_BULK_TEST(a_repeated_write_earns_its_place_in_a_full_cache)
SQLITE_BULK_TEST(a_write_that_never_repeats_displaces_nothing)
SQLITE_BULK_TEST(a_small_full_cache_keeps_half_at_most)
SQLITE_BULK_TEST(the_partial_statements_kept_follow_the_option)
SQLITE_BULK_TEST(every_row_count_writes_its_rows)
SQLITE_BULK_TEST(a_call_joins_a_transaction_begun_as_raw_sql)
SQLITE_BULK_TEST(a_kept_statement_that_fails_is_closed)

// The bound on partial statements reaches a pool's connections through its
// options, like the rest of the statement cache's.
TEST(sqlite, a_pool_hands_its_connections_the_partial_statement_bound) {
    namespace bulk = sch_test::bulk_roundtrip;
    schemata::PoolOptions options;
    options.max_size                                    = 1;
    options.statement_cache.max_statements              = 8;
    options.statement_cache.max_partial_bulk_statements = 2;
    schemata::ConnectionPool pool([] { return schemata::sqlite(":memory:"); }, options);

    auto lease = pool.acquire();
    lease->execute("CREATE TABLE kp (id BIGINT PRIMARY KEY, v BIGINT)");
    std::int64_t next = 1;
    for (std::size_t rows = 1; rows <= 5; ++rows) {
        CHECK_EQ(schemata::insert_rows(*lease, "kp", {"id", "v"}, bulk::pairs(next, rows)),
                 static_cast<std::int64_t>(rows));
        CHECK_EQ(lease->cached_statements(), std::min<std::size_t>(rows, 2));
    }
}

// SQLite prepares in the process, so a call is not cut to the 4,096
// parameters a MySQL-family statement binds by default: 5,000 rows of two
// columns go in one statement, which binds too many to be kept. Cut at
// 2,048 rows the cache would hold the full statement and the short one.
TEST(sqlite, a_bulk_write_is_not_cut_to_the_mysql_default) {
    namespace bulk = sch_test::bulk_roundtrip;
    auto db = bulk::open_keeping([] { return schemata::sqlite(":memory:"); }, 8);
    if (db->max_parameters() < 10000) {
        SKIP("this SQLite binds fewer than 10,000 parameters to a statement");
    }
    std::int64_t next = 1;
    CHECK_EQ(schemata::insert_rows(*db, "kp", {"id", "v"}, bulk::pairs(next, 5000)),
             std::int64_t{5000});
    CHECK_EQ(db->cached_statements(), std::size_t{0});
    CHECK_EQ(bulk::kp_rows(*db), std::int64_t{5000});
}

// ---------------------------------------------------------------------------
// Reads and writes by table and column name, run identically against every
// engine
// ---------------------------------------------------------------------------

#include "rows_roundtrip.h"

#define SQLITE_ROWS_TEST(name) TEST(sqlite, name) { sch_test::rows_roundtrip::name([] { return schemata::sqlite(":memory:"); }); }

SQLITE_ROWS_TEST(select_rows_reads_the_columns_named)
SQLITE_ROWS_TEST(select_rows_with_a_model_reads_as_the_model_says)
SQLITE_ROWS_TEST(a_filter_combines_its_conditions)
SQLITE_ROWS_TEST(starts_with_takes_its_prefix_literally)
SQLITE_ROWS_TEST(count_and_max_read_one_value)
SQLITE_ROWS_TEST(insert_row_returns_the_generated_key)
SQLITE_ROWS_TEST(update_rows_counts_the_rows_matched)
SQLITE_ROWS_TEST(delete_rows_counts_its_own_table)
SQLITE_ROWS_TEST(a_limited_delete_purges_in_batches)
SQLITE_ROWS_TEST(a_limited_delete_orders_and_refuses)
SQLITE_ROWS_TEST(a_limited_delete_with_a_model_takes_the_key_order)
SQLITE_ROWS_TEST(a_write_refuses_an_empty_filter)
SQLITE_ROWS_TEST(a_name_no_identifier_can_be_is_refused)
SQLITE_ROWS_TEST(for_each_row_reads_in_place_and_stops_when_told)
SQLITE_ROWS_TEST(a_text_view_is_the_rows_own_text)
SQLITE_ROWS_TEST(a_view_outlives_a_second_read_of_its_column)
SQLITE_ROWS_TEST(a_context_reads_and_writes_by_name)
SQLITE_ROWS_TEST(aggregate_rows_sums_per_group)
SQLITE_ROWS_TEST(aggregate_rows_reads_min_max_and_count)
SQLITE_ROWS_TEST(aggregate_rows_over_nothing_is_no_rows)
SQLITE_ROWS_TEST(aggregate_rows_refuses_before_sending)
SQLITE_ROWS_TEST(aggregate_rows_keeps_null_aggregates_and_reads_decimal_and_date)

// A limited delete picks its rows by rowid, under a name no column takes, and
// on a WITHOUT ROWID table by its primary key, one column or several.
TEST(sqlite, a_limited_delete_names_its_rows_on_every_kind_of_table) {
    using schemata::OrderBy;
    using schemata::Value;
    namespace where = schemata::where;
    auto db = schemata::sqlite(":memory:");
    const auto count = [&](std::string_view table) {
        return schemata::rows_from_sql<std::int64_t>(
                   *db, std::string("SELECT COUNT(*) FROM ") + std::string(table))
            .front();
    };
    const auto fill = [&](std::string_view ddl, std::string_view table) {
        db->execute(ddl);
        for (std::int64_t i = 1; i <= 10; ++i) {
            db->execute(std::format("INSERT INTO {} (a, b, at) VALUES ({}, {}, {})", table,
                                    i % 2, i, 11 - i));
        }
    };

    fill("CREATE TABLE wr (a BIGINT, b BIGINT, at BIGINT, PRIMARY KEY (a, b)) WITHOUT ROWID",
         "wr");
    CHECK_EQ(schemata::delete_rows(*db, "wr", where::lt("at", 6), schemata::DeleteLimit{3, {OrderBy::asc("at")}}),
             std::int64_t{3});
    CHECK_EQ(count("wr"), std::int64_t{7});
    CHECK_EQ(schemata::rows_from_sql<std::int64_t>(*db, "SELECT MIN(at) FROM wr").front(),
             std::int64_t{4});

    fill("CREATE TABLE w1 (b BIGINT PRIMARY KEY, a BIGINT, at BIGINT) WITHOUT ROWID", "w1");
    CHECK_EQ(schemata::delete_rows(*db, "w1", where::all(), schemata::DeleteLimit{4, {OrderBy::desc("b")}}),
             std::int64_t{4});
    CHECK_EQ(schemata::rows_from_sql<std::int64_t>(*db, "SELECT MAX(b) FROM w1").front(),
             std::int64_t{6});

    // A column named rowid: the rowid is reached as _rowid_ instead.
    db->execute("CREATE TABLE shadow (rowid BIGINT, a BIGINT, b BIGINT, at BIGINT)");
    for (std::int64_t i = 1; i <= 10; ++i) {
        db->execute(std::format(
            "INSERT INTO shadow (rowid, a, b, at) VALUES (7, {}, {}, {})", i % 2, i, i));
    }
    CHECK_EQ(schemata::delete_rows(*db, "shadow", where::all(), schemata::DeleteLimit{4, {OrderBy::asc("at")}}),
             std::int64_t{4});
    CHECK_EQ(count("shadow"), std::int64_t{6});

    // Every name of the rowid taken, and no key: refused.
    db->execute("CREATE TABLE hidden (rowid BIGINT, _rowid_ BIGINT, oid BIGINT)");
    db->execute("INSERT INTO hidden VALUES (1, 1, 1)");
    CHECK_THROWS_AS(schemata::delete_rows(*db, "hidden", where::all(), schemata::DeleteLimit{1}),
                    schemata::query_build_error);
    CHECK_EQ(count("hidden"), std::int64_t{1});
}

namespace limited_delete {
struct Pair {
    std::int64_t a  = 0;
    std::int64_t b  = 0;
    std::int64_t at = 0;
};
} // namespace limited_delete

template <>
struct schemata::Entity<limited_delete::Pair> {
    static void describe(schemata::EntityBuilder<limited_delete::Pair>& e) {
        e.table("pairs");
        e.key("a", &limited_delete::Pair::a);
        e.key("b", &limited_delete::Pair::b);
        SCH_PROP(e, at);
    }
};

// With a model and no order, a WITHOUT ROWID table's composite key, ascending,
// picks the rows; a target schema is refused (SCH-0048).
TEST(sqlite, a_limited_delete_takes_a_composite_key_order) {
    using schemata::DeleteLimit;
    using schemata::OrderBy;
    using schemata::Value;
    namespace where = schemata::where;
    auto db = schemata::sqlite(":memory:");
    schemata::Model model;
    model.add<limited_delete::Pair>();
    const auto ints = [&](std::string_view sql) {
        return schemata::rows_from_sql<std::int64_t>(*db, sql);
    };

    db->execute("CREATE TABLE pairs (a BIGINT, b BIGINT, at BIGINT, PRIMARY KEY (a, b)) "
                "WITHOUT ROWID");
    db->execute("INSERT INTO pairs VALUES (2, 1, 0), (1, 2, 0), (1, 1, 0), (2, 2, 0)");
    CHECK_EQ(schemata::delete_rows(*db, model, "pairs", where::all(), DeleteLimit{3}),
             std::int64_t{3});
    // (1, 1), (1, 2), (2, 1) went; (2, 2) is left.
    CHECK(ints("SELECT a * 10 + b FROM pairs") == std::vector<std::int64_t>{22});

    // A SQLite connection is one database: a target schema is refused, as it
    // is for every other call, before anything is sent.
    schemata::TableTarget aux;
    aux.schema = "aux";
    CHECK_THROWS_AS(schemata::delete_rows(*db, "pairs", where::all(), DeleteLimit{1}, aux),
                    schemata::schema_error);
    CHECK(ints("SELECT COUNT(*) FROM pairs") == std::vector<std::int64_t>{1});
}

// SQLite's generated key is a rowid alias: a table's one primary-key column
// declared exactly INTEGER, in a rowid table, and not DESC. Every other key
// leaves insert_row() nothing to give back, though the row has a rowid.
TEST(sqlite, insert_row_gives_back_a_rowid_alias_and_no_other_key) {
    using schemata::Value;
    auto db = schemata::sqlite(":memory:");
    const auto key = [&](std::string_view ddl) {
        db->execute("DROP TABLE IF EXISTS k");
        db->execute(ddl);
        return schemata::insert_row(*db, "k", {"v"}, {Value("x")});
    };

    CHECK(key("CREATE TABLE k (id INTEGER PRIMARY KEY, v TEXT)") ==
          std::optional<std::int64_t>(1));
    CHECK(key("CREATE TABLE k (id integer PRIMARY KEY AUTOINCREMENT, v TEXT)") ==
          std::optional<std::int64_t>(1));
    CHECK(key("CREATE TABLE k (v TEXT, id INTEGER, PRIMARY KEY (id))") ==
          std::optional<std::int64_t>(1));
    CHECK(!key("CREATE TABLE k (id BIGINT PRIMARY KEY, v TEXT)").has_value());
    CHECK(!key("CREATE TABLE k (id INTEGER PRIMARY KEY DESC, v TEXT)").has_value());
    CHECK(!key("CREATE TABLE k (a INTEGER, b INTEGER, v TEXT, PRIMARY KEY (a, b))")
               .has_value());
    CHECK(!key("CREATE TABLE k (v TEXT)").has_value());

    // WITHOUT ROWID has no rowid for the key to be an alias of; the key has
    // to be written.
    db->execute("DROP TABLE k");
    db->execute("CREATE TABLE k (id INTEGER PRIMARY KEY, v TEXT) WITHOUT ROWID");
    CHECK(!schemata::insert_row(*db, "k", {"id", "v"}, {Value(std::int64_t{7}), Value("x")})
               .has_value());

    // Written explicitly: that key.
    db->execute("DROP TABLE k");
    db->execute("CREATE TABLE k (id INTEGER PRIMARY KEY, v TEXT)");
    CHECK(schemata::insert_row(*db, "k", {"id", "v"}, {Value(std::int64_t{42}), Value("x")}) ==
          std::optional<std::int64_t>(42));
    CHECK(schemata::insert_row(*db, "k", {"v"}, {Value("y")}) ==
          std::optional<std::int64_t>(43));
}

// What a DELETE's cascade takes is left out of the count on SQLite as on the
// servers; a trigger's writes are too.
TEST(sqlite, delete_rows_counts_neither_a_cascade_nor_a_trigger) {
    using schemata::Value;
    namespace where = schemata::where;
    auto db = schemata::sqlite(":memory:");
    db->execute("CREATE TABLE p (id INTEGER PRIMARY KEY)");
    db->execute("CREATE TABLE c (id INTEGER PRIMARY KEY, p_id INTEGER REFERENCES p (id) "
                "ON DELETE CASCADE)");
    db->execute("CREATE TABLE log (id INTEGER PRIMARY KEY, note TEXT)");
    db->execute("CREATE TRIGGER p_gone AFTER DELETE ON p BEGIN "
                "INSERT INTO log (note) VALUES ('gone'); DELETE FROM log WHERE id < 0; END");
    db->execute("INSERT INTO p (id) VALUES (1), (2)");
    db->execute("INSERT INTO c (id, p_id) VALUES (1, 1), (2, 1), (3, 2)");

    CHECK_EQ(schemata::delete_rows(*db, "p", where::eq("id", 1)), std::int64_t{1});
    CHECK_EQ(schemata::count_rows(*db, "c"), std::int64_t{1});
    CHECK_EQ(schemata::count_rows(*db, "log"), std::int64_t{1});
}

// A schema copy is the MySQL family's: a SQLite database is one file, copied
// whole by the backup API or VACUUM INTO, and ensure_schema() changes it in
// one transaction. Asked for, either is refused before anything is read.
TEST(sqlite, a_schema_copy_is_refused_and_names_the_way_to_copy_the_file) {
    auto db = memory_db();
    db->execute("CREATE TABLE t (id INTEGER PRIMARY KEY, v INTEGER)");
    try {
        (void)copy_schema(*db, "main", "backup");
        CHECK(false);
    } catch (const schema_error& e) {
        CHECK(std::string_view(e.what()).find("VACUUM INTO") != std::string_view::npos);
    }

    DiffOptions options;
    options.allow_destructive = true;
    options.backup            = true;
    CHECK_THROWS_AS((void)ensure_schema(*db, Model{}, options), schema_error);
    options.backup        = false;
    options.backup_schema = "backup";
    CHECK_THROWS_AS((void)ensure_schema(*db, Model{}, options), schema_error);
    CHECK(recorded_fingerprint(*db).empty());
}

// The rules a model opts into reach ensure_schema() through DiffOptions and
// verify_schema() through its own argument: refused there before anything is
// read, and the same model built without them.
TEST(sqlite, a_rule_the_model_opts_into_is_applied_by_ensure_and_verify) {
    auto  db = memory_db();
    Model model;
    model.add<sample::Category>().add<sample::Item>();  // items.category_id has no index

    DiffOptions options;
    options.validation.foreign_keys_indexed = true;
    try {
        (void)ensure_schema(*db, model, options);
        CHECK(false);
    } catch (const schema_error& e) {
        CHECK(std::string_view(e.what()).find("table 'items': foreign key") !=
              std::string_view::npos);
    }
    CHECK(list_tables(*db).empty());

    ValidateOptions rule;
    rule.foreign_keys_indexed = true;
    CHECK_THROWS_AS((void)verify_schema(*db, model, {}, {}, rule), schema_error);

    (void)ensure_schema(*db, model);
    CHECK(verify_schema(*db, model).empty());
    CHECK_THROWS_AS((void)verify_schema(*db, model, {}, {}, rule), schema_error);
    Context ctx(*db, model);
    CHECK_THROWS_AS((void)ctx.verify_schema({}, {}, rule), schema_error);
}

// ---------------------------------------------------------------------------
// Column order (SCH-0034)
// ---------------------------------------------------------------------------

namespace {

/// `co_t` with its columns in `order`: `id` its key, every other a nullable INT.
Model ordered_table(std::initializer_list<std::string_view> order) {
    Table table;
    table.name = "co_t";
    for (const auto name : order) {
        Column column;
        column.name     = std::string(name);
        column.type     = ColumnType::int32;
        column.nullable = true;
        if (name == "id") {
            column.type        = ColumnType::int64;
            column.nullable    = false;
            column.primary_key = true;
        }
        table.columns.push_back(column);
    }
    Model model;
    model.add_table(std::move(table));
    return model;
}

std::string sqlite_order(driver::Connection& db) {
    auto        stmt = db.prepare("SELECT name FROM pragma_table_info('co_t') ORDER BY cid");
    std::string out;
    while (stmt->step()) {
        out += (out.empty() ? "" : ",") + stmt->get_string(0);
    }
    return out;
}

} // namespace

// SQLite cannot place a column: a new one goes in last, and its place is a
// notice -- never drift -- until a run asks for the rebuild that moves it.
TEST(sqlite, a_new_column_mid_model_goes_last_and_moves_on_request) {
    auto db = memory_db();
    (void)ensure_schema(*db, ordered_table({"id", "a", "b"}));
    db->execute("INSERT INTO co_t (id, a, b) VALUES (1, 2, 3)");

    const auto wanted = ordered_table({"id", "a", "n", "b"});
    const auto added  = ensure_schema(*db, wanted);
    CHECK_EQ(added.diff.operations.size(), std::size_t{1});
    CHECK(added.diff.operations[0].kind == OperationKind::add_column);
    CHECK_EQ(sqlite_order(*db), std::string("id,a,b,n"));

    const auto drift = verify_schema(*db, wanted);
    if (!drift.empty() || drift.notices.size() != 1 ||
        drift.notices[0].find("'n'") == std::string::npos) {
        ::sch_test::fail(__FILE__, __LINE__, drift.report());
    }
    DiffOptions again;
    again.ignore_fingerprint = true;
    const auto left = ensure_schema(*db, wanted, again);
    CHECK_EQ(left.applied, std::size_t{0});
    CHECK_EQ(left.diff.notices.size(), std::size_t{1});

    DiffOptions reorder;
    reorder.reorder_columns = true;
    const auto moved = ensure_schema(*db, wanted, reorder);
    if (moved.diff.operations.size() != 1 ||
        moved.diff.operations[0].kind != OperationKind::rebuild_table ||
        moved.diff.has_destructive()) {
        ::sch_test::fail(__FILE__, __LINE__, moved.diff.report());
    }
    CHECK_EQ(sqlite_order(*db), std::string("id,a,n,b"));
    auto stmt = db->prepare("SELECT a, b FROM co_t WHERE id = 1");
    CHECK(stmt->step());
    CHECK_EQ(stmt->get_int64(0), std::int64_t{2});
    CHECK_EQ(stmt->get_int64(1), std::int64_t{3});

    CHECK_EQ(ensure_schema(*db, wanted, reorder).applied, std::size_t{0});
    const auto clean = verify_schema(*db, wanted);
    CHECK(clean.empty());
    CHECK(clean.notices.empty());
}

// A move on SQLite is a rebuild, which writes CREATE TABLE from the model. A
// rebuild for the move alone keeps each column's live default, which the
// differ does not compare: the move changes the column's place and nothing
// else.
TEST(sqlite, a_rebuild_for_a_move_alone_keeps_the_live_default) {
    auto db = memory_db();
    db->execute("CREATE TABLE co_t (b INT DEFAULT 9, id INTEGER NOT NULL PRIMARY KEY, a INT)");
    db->execute("INSERT INTO co_t (id, b, a) VALUES (1, 4, 3)");

    DiffOptions reorder;
    reorder.reorder_columns = true;
    const auto moved = ensure_schema(*db, ordered_table({"id", "a", "b"}), reorder);
    if (moved.diff.operations.size() != 1 || moved.diff.has_destructive()) {
        ::sch_test::fail(__FILE__, __LINE__, moved.diff.report());
    }
    CHECK_EQ(sqlite_order(*db), std::string("id,a,b"));
    auto stmt =
        db->prepare("SELECT dflt_value FROM pragma_table_info('co_t') WHERE name = 'b'");
    CHECK(stmt->step());
    CHECK_EQ(stmt->get_string(0), std::string("9"));
    db->execute("INSERT INTO co_t (id, a) VALUES (2, 1)");
    auto row = db->prepare("SELECT b FROM co_t WHERE id = 2");
    CHECK(row->step());
    CHECK_EQ(row->get_int64(0), std::int64_t{9});
}
