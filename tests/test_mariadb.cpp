#include "mysql_family_tests.h"

#include <schemata/mariadb.h>

namespace {

constexpr std::string_view kPrefix = "MARIADB";
constexpr std::uint16_t    kPort   = 3307;

const sch_test::ConnectFn kConnect = [](schemata::MySqlOptions o) {
    return schemata::mariadb(std::move(o));
};

} // namespace

#define MARIADB_TEST(name)                                                     \
    TEST(mariadb, name) { sch_test::mysql_family::name(kPrefix, kPort, kConnect); }

MARIADB_TEST(connects)
MARIADB_TEST(rejects_bad_credentials)
MARIADB_TEST(round_trips_every_scalar_type)
MARIADB_TEST(distinguishes_null_from_empty)
MARIADB_TEST(rebinding_over_a_null_sends_the_new_value)
MARIADB_TEST(an_unbound_parameter_is_null)
MARIADB_TEST(booleans_round_trip_through_a_reused_statement)
MARIADB_TEST(a_null_number_reads_back_as_zero)
MARIADB_TEST(a_double_no_int64_can_hold_is_refused)
MARIADB_TEST(round_trips_a_long_string)
MARIADB_TEST(round_trips_utf8mb4)
MARIADB_TEST(handles_binary_blob)
MARIADB_TEST(iterates_multiple_rows)
MARIADB_TEST(reset_allows_reexecution)
MARIADB_TEST(reports_column_names)
MARIADB_TEST(reports_affected_rows_and_last_insert_id)
MARIADB_TEST(last_insert_id_after_an_explicit_key_or_no_auto_increment)
MARIADB_TEST(prepared_insert_reports_affected_rows)
MARIADB_TEST(enum_values_read_back_exactly_as_stored)
MARIADB_TEST(a_blob_too_long_for_varbinary_is_promoted)
MARIADB_TEST(a_negative_lock_timeout_means_the_same_on_both)
MARIADB_TEST(maps_unique_violation)
MARIADB_TEST(maps_not_null_violation)
MARIADB_TEST(maps_foreign_key_violation)
MARIADB_TEST(maps_syntax_error_as_query_error)
MARIADB_TEST(maps_missing_table_as_query_error)
MARIADB_TEST(error_carries_dialect_code_and_sqlstate)
MARIADB_TEST(commit_persists)
MARIADB_TEST(concurrent_ensure_schema_does_not_collide)
MARIADB_TEST(enum_backslash_is_unescaped_when_read)
MARIADB_TEST(rollback_discards)
MARIADB_TEST(savepoints_nest)
MARIADB_TEST(ddl_causes_implicit_commit)
MARIADB_TEST(find_reaches_an_unsigned_key_above_the_signed_range)
MARIADB_TEST(a_table_name_the_server_folds_past_ascii_is_refused)
MARIADB_TEST(every_long_text_and_blob_length_converges)
MARIADB_TEST(an_index_over_a_fixed_binary_column_is_built)
MARIADB_TEST(a_history_table_from_before_bytewise_ids_is_upgraded)
MARIADB_TEST(a_generated_column_and_a_bit_column_scaffold_and_round_trip)
MARIADB_TEST(a_literal_default_is_read_as_sql_on_both_servers)
MARIADB_TEST(an_index_the_model_cannot_express_is_left_out_of_the_diff)
MARIADB_TEST(a_foreign_key_on_a_table_that_cannot_enforce_one_is_refused)
MARIADB_TEST(a_table_named_like_sqlites_own_is_read)
MARIADB_TEST(a_check_is_created_enforced_and_read_back)
MARIADB_TEST(a_check_holding_a_string_literal_reads_back_as_itself)
MARIADB_TEST(a_check_changed_under_its_own_name_is_replaced)
MARIADB_TEST(a_check_the_server_prints_another_way_is_not_replaced)
MARIADB_TEST(a_rule_is_printed_by_the_server_whatever_the_session_says)
MARIADB_TEST(a_check_split_or_joined_under_its_name_is_replaced_once)
MARIADB_TEST(a_check_redefined_under_its_name_in_another_case_is_replaced)
MARIADB_TEST(a_check_redefined_as_its_column_goes_is_dropped_first)
MARIADB_TEST(a_check_redefined_as_its_column_moves_is_dropped_first)
MARIADB_TEST(a_column_level_check_from_before_rc12_is_replaced)
MARIADB_TEST(a_new_column_is_added_at_its_model_place)
MARIADB_TEST(a_new_column_beside_a_generated_one_lands_in_place)
MARIADB_TEST(a_column_out_of_model_order_is_a_notice)
MARIADB_TEST(a_move_the_server_will_not_make_in_place_is_a_notice)
MARIADB_TEST(a_moved_column_keeps_what_the_model_does_not_say)
MARIADB_TEST(a_moved_column_keeps_its_escapes_under_no_backslash_escapes)
MARIADB_TEST(a_check_reads_back_as_itself_under_no_backslash_escapes)
MARIADB_TEST(a_check_is_matched_however_spelled_and_added_where_missing)
MARIADB_TEST(a_check_the_rows_already_break_fails_the_alter)
MARIADB_TEST(two_checks_match_one_conjunction)
MARIADB_TEST(a_strict_table_is_an_ordinary_table_on_the_server)
MARIADB_TEST(found_rows_counts_the_rows_an_update_matched)
MARIADB_TEST(session_statements_hold_across_a_reset)
MARIADB_TEST(a_failing_session_statement_fails_the_connection)
MARIADB_TEST(a_session_statement_failing_on_reset_leaves_a_plain_session)
MARIADB_TEST(a_transaction_statement_is_refused_as_a_session_statement)
MARIADB_TEST(a_read_timeout_ends_a_statement_that_runs_long)
MARIADB_TEST(ssl_required_encrypts)
MARIADB_TEST(ensure_database_creates_and_sets_its_default)
MARIADB_TEST(a_name_no_identifier_can_be_is_refused_unsent)
MARIADB_TEST(a_model_default_collation_reaches_the_tables_it_creates)
MARIADB_TEST(a_named_schema_is_ensured_without_moving_the_session)
MARIADB_TEST(two_schemas_keep_their_own_migration_history)
MARIADB_TEST(a_target_schema_needs_a_session_schema_to_return_to)
MARIADB_TEST(a_lost_transaction_still_gets_its_schema_back)
MARIADB_TEST(the_schema_lock_is_released_by_the_name_it_was_taken_under)
MARIADB_TEST(schema_and_table_exists_look_in_a_named_schema)
MARIADB_TEST(read_schema_sends_as_many_statements_for_fifteen_tables_as_for_three)
MARIADB_TEST(list_tables_names_what_read_schema_reads_in_one_statement)
MARIADB_TEST(a_named_schema_is_found_as_the_server_finds_a_database)
MARIADB_TEST(a_unique_index_sharing_a_checks_name_holds_no_check)
MARIADB_TEST(rerunning_a_statement_sends_no_reset)
MARIADB_TEST(the_statement_cache_prepares_once)
MARIADB_TEST(a_pool_keeping_sessions_keeps_prepared_statements)
MARIADB_TEST(a_cached_statement_reads_the_table_as_it_is_now)
MARIADB_TEST(a_cached_statement_that_failed_is_not_kept)
MARIADB_TEST(a_statement_refused_for_a_new_column_leaves_the_connection_usable)
MARIADB_TEST(a_cached_statement_sees_a_rename_only_through_its_own_connection)
MARIADB_TEST(a_pool_keeping_sessions_passes_a_rename_on)
MARIADB_TEST(a_returning_insert_refused_for_a_new_column_says_it_ran)
MARIADB_TEST(the_statement_cache_lends_one_statement_per_caller)
MARIADB_TEST(a_cached_statement_follows_the_session_into_another_schema)
MARIADB_TEST(a_table_under_another_default_collation_is_healed)
MARIADB_TEST(a_default_collation_recorded_by_rc10_is_healed)
MARIADB_TEST(a_column_left_on_an_old_default_is_moved_onto_the_models)
MARIADB_TEST(a_default_collation_recorded_by_rc11_is_read_again)
MARIADB_TEST(a_key_lifted_around_a_collation_move_is_asked_for_orphans)
MARIADB_TEST(a_foreign_key_differing_only_by_name_is_renamed_in_place)
MARIADB_TEST(a_refused_rename_leaves_the_key_and_the_session_as_they_were)
MARIADB_TEST(a_rename_that_cannot_be_told_apart_is_not_guessed)
MARIADB_TEST(a_key_renamed_while_its_columns_widen_goes_back_under_its_new_name)
MARIADB_TEST(a_key_covered_and_renamed_in_one_change_takes_one_run)
MARIADB_TEST(a_dump_restored_key_covered_and_renamed_takes_one_run)
MARIADB_TEST(an_index_left_under_a_covered_keys_name_is_reported_and_dropped)
MARIADB_TEST(a_key_covered_without_a_rename_ends_with_one_index)
MARIADB_TEST(an_index_under_a_covered_keys_name_recorded_by_rc14_is_dropped)
MARIADB_TEST(a_covered_key_lifted_around_its_column_goes_back_on_the_declared_index)
MARIADB_TEST(a_covering_index_recreated_in_the_run_takes_the_keys_own_index)
MARIADB_TEST(the_primary_key_covering_a_key_takes_its_own_index_away)
MARIADB_TEST(a_primary_key_moved_onto_a_renamed_key_takes_one_run)
MARIADB_TEST(two_covered_keys_sharing_an_index_end_on_the_declared_one)
MARIADB_TEST(a_key_moves_from_a_dropped_index_to_the_declared_one_in_one_run)
MARIADB_TEST(a_dropped_index_whose_name_the_run_reuses_takes_one_run)
MARIADB_TEST(a_replacement_goes_as_the_primary_key_arrives)
MARIADB_TEST(a_replacement_for_a_renamed_key_is_named_as_the_model_names_it)
MARIADB_TEST(a_prefix_index_under_the_declared_name_covers_no_key)
MARIADB_TEST(a_column_check_is_named_alike_however_it_arrives)
MARIADB_TEST(without_a_default_a_columns_collation_is_its_own)
MARIADB_TEST(a_new_rule_every_row_meets_is_additive)
MARIADB_TEST(a_collation_move_under_a_unique_index_is_refused_where_rows_collide)
MARIADB_TEST(a_key_added_as_its_columns_move_is_asked_under_the_new_collation)
MARIADB_TEST(a_collation_move_under_a_check_is_refused_where_a_row_breaks_it)
MARIADB_TEST(a_check_added_as_its_column_moves_is_asked_under_the_new_collation)
MARIADB_TEST(a_move_under_a_check_comparing_it_with_another_collation_is_not_asked)
MARIADB_TEST(a_rule_on_a_column_the_run_adds_is_asked_with_the_value_the_rows_take)
MARIADB_TEST(a_check_over_two_columns_that_both_move_is_not_asked)
MARIADB_TEST(a_held_rule_re_added_as_its_column_moves_is_asked_under_the_new_collation)
MARIADB_TEST(a_check_added_as_its_column_changes_character_set_is_not_asked)
MARIADB_TEST(a_check_added_as_its_column_is_retyped_to_text_names_no_character_set)
MARIADB_TEST(a_unique_index_over_two_moving_columns_is_not_asked)
MARIADB_TEST(a_collation_move_on_a_table_with_a_generated_column_is_not_asked)
MARIADB_TEST(a_rule_on_an_added_column_is_asked_whatever_its_default)
MARIADB_TEST(a_rule_on_an_added_column_waits_for_a_backfill_on_opt_in)
MARIADB_TEST(a_table_that_cannot_be_asked_is_reported_at_its_worst)
// A CHECK written beside its column is the column's on MariaDB alone.
MARIADB_TEST(a_columns_own_check_survives_its_column_being_redefined)

namespace sch_test::mysql_family {

/// `versioned`, which the database keeps WITH SYSTEM VERSIONING.
struct Versioned {
    std::int64_t id = 0;
    std::string  v;
};

} // namespace sch_test::mysql_family

template <>
struct schemata::Entity<sch_test::mysql_family::Versioned> {
    static void describe(schemata::EntityBuilder<sch_test::mysql_family::Versioned>& e) {
        e.table("versioned");
        SCH_KEY(e, id);
        SCH_PROP(e, v).max_length(10);
    }
};

TEST(mariadb, a_system_versioned_table_is_a_table) {
    // MariaDB reports a table WITH SYSTEM VERSIONING under a TABLE_TYPE of its
    // own, and the reader took 'BASE TABLE' alone. The table was invisible: a
    // model declaring it proposed CREATE TABLE on every run and failed with
    // 1050, and the scaffolder left it out without a word.
    auto  s  = sch_test::mysql_family::scratch(kPrefix, kPort, kConnect);
    auto& db = s.db();
    db.execute("CREATE TABLE versioned (id BIGINT NOT NULL, v VARCHAR(10) NOT NULL, "
               "PRIMARY KEY (id)) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 WITH SYSTEM VERSIONING");

    CHECK(schemata::read_schema(db).find("versioned") != nullptr);

    schemata::Model m;
    m.add<sch_test::mysql_family::Versioned>();

    schemata::DiffOptions again;
    again.ignore_fingerprint = true;
    schemata::EnsureResult result;
    CHECK_NOTHROW(result = schemata::ensure_schema(db, m, again));
    CHECK(result.diff.empty());
    CHECK(schemata::verify_schema(db, m).empty());
}

namespace sch_test::mysql_family {

/// The same `versioned` table, with the model asking for a longer column.
struct VersionedWider {
    std::int64_t id = 0;
    std::string  v;
};

/// `versioned_x`, whose period columns are declared by name rather than left
/// implicit.
struct VersionedExplicit {
    std::int64_t id = 0;
    std::string  v;
};

} // namespace sch_test::mysql_family

template <>
struct schemata::Entity<sch_test::mysql_family::VersionedWider> {
    static void describe(schemata::EntityBuilder<sch_test::mysql_family::VersionedWider>& e) {
        e.table("versioned");
        SCH_KEY(e, id);
        SCH_PROP(e, v).max_length(40);
    }
};

template <>
struct schemata::Entity<sch_test::mysql_family::VersionedExplicit> {
    static void describe(schemata::EntityBuilder<sch_test::mysql_family::VersionedExplicit>& e) {
        e.table("versioned_x");
        SCH_KEY(e, id);
        SCH_PROP(e, v).max_length(10);
    }
};

TEST(mariadb, a_change_to_a_system_versioned_table_is_refused_before_the_server_refuses_it) {
    // The server will not add, change or drop a column on a system-versioned
    // table, move its primary key, or create a unique index over it, unless
    // @@system_versioning_alter_history says what becomes of the history
    // (4119). Now that such a table is read, the differ proposes exactly those
    // ALTERs -- and they were sent, to be refused partway through a plan with a
    // message about a variable and nothing about the model.
    auto  s  = sch_test::mysql_family::scratch(kPrefix, kPort, kConnect);
    auto& db = s.db();
    db.execute("CREATE TABLE versioned (id BIGINT NOT NULL, v VARCHAR(10) NOT NULL, "
               "PRIMARY KEY (id)) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 WITH SYSTEM VERSIONING");

    schemata::Model wider;
    wider.add<sch_test::mysql_family::VersionedWider>();

    schemata::DiffOptions everything;
    everything.allow_destructive  = true;
    everything.ignore_fingerprint = true;

    std::string said;
    try {
        (void)schemata::ensure_schema(db, wider, everything);
    } catch (const schemata::schema_error& e) {
        said = e.what();
    }
    CHECK(said.find("versioned") != std::string::npos);
    CHECK(said.find("system_versioning_alter_history") != std::string::npos);
    CHECK(said.find("4119") != std::string::npos);
    // The way through is a session's to take, never the server's.
    CHECK(said.find("GLOBAL") == std::string::npos);

    // The deploy gate says the same thing rather than reporting drift that
    // ensure_schema() would refuse.
    CHECK_THROWS_AS(schemata::verify_schema(db, wider), schemata::schema_error);

    // And nothing was sent: the column is as it was.
    const auto  snapshot = schemata::read_schema(db);
    const auto* table    = snapshot.find("versioned");
    CHECK(table != nullptr);
    if (table != nullptr) {
        const auto* column = table->find_column("v");
        CHECK(column != nullptr);
        if (column != nullptr) {
            CHECK(column->max_length == 10);
        }
    }
}

TEST(mariadb, the_period_columns_of_a_system_versioned_table_are_left_to_the_server) {
    // Declared by name, a table's period columns are listed like any other
    // column. The differ read them as columns no model declares and proposed
    // dropping them: destructive drift on every run, and a drop the server
    // refuses anyway. Left implicit they are invisible, so only one of the two
    // spellings ever drifted.
    auto  s  = sch_test::mysql_family::scratch(kPrefix, kPort, kConnect);
    auto& db = s.db();
    db.execute("CREATE TABLE versioned_x (id BIGINT NOT NULL, v VARCHAR(10) NOT NULL, "
               "rs TIMESTAMP(6) GENERATED ALWAYS AS ROW START, "
               "re TIMESTAMP(6) GENERATED ALWAYS AS ROW END, "
               "PERIOD FOR SYSTEM_TIME(rs, re), PRIMARY KEY (id)) "
               "ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 WITH SYSTEM VERSIONING");

    const auto  snapshot = schemata::read_schema(db);
    const auto* table    = snapshot.find("versioned_x");
    CHECK(table != nullptr);
    if (table != nullptr) {
        CHECK_EQ(table->columns.size(), std::size_t{2});
        CHECK(table->find_column("rs") == nullptr);
        CHECK(table->find_column("re") == nullptr);
    }

    schemata::Model m;
    m.add<sch_test::mysql_family::VersionedExplicit>();

    schemata::DiffOptions again;
    again.ignore_fingerprint = true;
    schemata::EnsureResult result;
    CHECK_NOTHROW(result = schemata::ensure_schema(db, m, again));
    CHECK(result.diff.empty());
    CHECK(schemata::verify_schema(db, m).empty());
}

TEST(mariadb, reports_mariadb_dialect) {
    // The point of a separate archive: a MariaDB server must be recognised
    // as MariaDB, because its DDL differs from MySQL's even though the
    // client API does not.
    sch_test::mysql_family::reports_expected_dialect(
        kPrefix, kPort, kConnect, schemata::Dialect::mariadb);
}

// Connector/C encrypts only when asked, and a CA file counts as asking, so
// disabled has to leave one unused -- here, one that does not exist, which
// would fail the handshake if it were read.
TEST(mariadb, ssl_disabled_is_a_plain_connection) {
    auto s       = sch_test::mysql_family::scratch(kPrefix, kPort, kConnect);
    auto options = sch_test::mysql_family::scratch_options(kPrefix, kPort, s);
    options.ssl_mode = schemata::SslMode::disabled;
    options.ssl_ca   = "no-such-ca.pem";
    auto plain       = kConnect(options);
    CHECK(sch_test::mysql_family::session_status(*plain, "Ssl_cipher").empty());

    // And the reason: under any other mode the missing file is read.
    options.ssl_mode = schemata::SslMode::preferred;
    CHECK_THROWS_AS((void)kConnect(options), schemata::connection_error);
}

TEST(mariadb, json_is_longtext_with_a_check) {
    // The trap from the MariaDB plan: JSON is not a type there, it is
    // LONGTEXT carrying an automatic json_valid check. A differ that does
    // not know this tries to drop that constraint on every run, forever.
    auto s = sch_test::mysql_family::scratch(kPrefix, kPort, kConnect);
    auto& db = s.db();
    db.execute("CREATE TABLE t (doc JSON)");

    auto stmt = db.prepare(
        "SELECT DATA_TYPE FROM information_schema.COLUMNS "
        "WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 't' AND COLUMN_NAME = 'doc'");
    CHECK(stmt->step());
    CHECK_EQ(stmt->get_string(0), std::string("longtext"));
}

TEST(mariadb, a_trigger_following_one_that_is_not_there_is_the_statements_error) {
    // 4031 is MySQL's ER_CLIENT_INTERACTION_TIMEOUT, a lost connection, and
    // MariaDB's ER_REFERENCED_TRG_DOES_NOT_EXIST, a CREATE TRIGGER naming a
    // trigger to follow that is not there. Here it is the statement's error,
    // and the connection goes on.
    auto  s  = sch_test::mysql_family::scratch(kPrefix, kPort, kConnect);
    auto& db = s.db();
    db.execute("CREATE TABLE t (id INT PRIMARY KEY)");

    int  code = 0;
    bool lost = false;
    try {
        db.execute("CREATE TRIGGER trg_a BEFORE INSERT ON t FOR EACH ROW "
                   "FOLLOWS no_such_trigger SET NEW.id = NEW.id");
    } catch (const schemata::connection_error& e) {
        lost = true;
        code = e.native_code();
    } catch (const schemata::query_error& e) {
        code = e.native_code();
    }
    CHECK(!lost);
    CHECK_EQ(code, 4031);
    CHECK_EQ(sch_test::mysql_family::session_int(db, "SELECT 1"), std::int64_t{1});
}

// ---------------------------------------------------------------------------
// Schema management, run identically against every engine
// ---------------------------------------------------------------------------

#include "schema_roundtrip.h"

#define MARIADB_SCHEMA_TEST(name)                                                  TEST(mariadb, name) {                                                             auto options = sch_test::server_options(kPrefix, kPort);                     if (!options) {                                                                   SKIP("SCHEMATA_TEST_MARIADB_USER not set");                                }                                                                             sch_test::ScratchDatabase scratch(*options, kConnect);                         sch_test::schema_roundtrip::name(                                                  [&scratch] { return scratch.connect(); });                           }

MARIADB_SCHEMA_TEST(ensure_creates_the_schema)
MARIADB_SCHEMA_TEST(verify_reports_no_drift_after_ensure)
MARIADB_SCHEMA_TEST(ensure_is_idempotent)
MARIADB_SCHEMA_TEST(fingerprint_is_recorded)
MARIADB_SCHEMA_TEST(columns_round_trip_with_their_properties)
MARIADB_SCHEMA_TEST(unique_columns_read_back_as_unique_indexes)
MARIADB_SCHEMA_TEST(primary_key_is_not_diffed_as_an_index)
MARIADB_SCHEMA_TEST(foreign_keys_round_trip)
MARIADB_SCHEMA_TEST(tables_are_created_in_dependency_order)
MARIADB_SCHEMA_TEST(an_added_column_is_applied)
MARIADB_SCHEMA_TEST(a_column_removed_behind_our_back_is_healed)
MARIADB_SCHEMA_TEST(the_fingerprint_fast_path_does_not_see_outside_changes)
MARIADB_SCHEMA_TEST(destructive_operations_are_refused_by_default)
MARIADB_SCHEMA_TEST(unknown_tables_are_left_alone_by_default)
MARIADB_SCHEMA_TEST(a_camel_cased_table_name_does_not_drift)
MARIADB_SCHEMA_TEST(a_column_is_dropped_even_when_an_index_covers_it)
MARIADB_SCHEMA_TEST(a_column_is_dropped_even_when_a_foreign_key_needs_it)
MARIADB_SCHEMA_TEST(a_column_is_dropped_even_when_a_trigger_names_it)
MARIADB_SCHEMA_TEST(extra_tables_are_dropped_parents_last)
MARIADB_SCHEMA_TEST(an_unindexed_foreign_key_does_not_drift)
MARIADB_SCHEMA_TEST(an_explicit_restrict_action_does_not_drift)
MARIADB_SCHEMA_TEST(a_second_run_over_a_plain_relation_changes_nothing)
MARIADB_SCHEMA_TEST(a_self_referencing_table_gets_its_foreign_key)
MARIADB_SCHEMA_TEST(a_live_schema_scaffolds_back_into_entities)
MARIADB_SCHEMA_TEST(an_invalid_model_is_refused_before_touching_the_database)
MARIADB_SCHEMA_TEST(verify_and_ensure_agree_about_an_invalid_model)
MARIADB_SCHEMA_TEST(an_index_narrowed_under_its_own_name_survives_its_column_going)
MARIADB_SCHEMA_TEST(a_named_foreign_key_can_move_to_another_column)
MARIADB_SCHEMA_TEST(removing_indexed_from_a_foreign_key_column_converges)
MARIADB_SCHEMA_TEST(removing_unique_from_a_foreign_key_column_converges)
MARIADB_SCHEMA_TEST(an_extra_table_referencing_a_dropped_column_goes_first)
MARIADB_SCHEMA_TEST(extra_tables_in_a_reference_cycle_are_dropped)
MARIADB_SCHEMA_TEST(a_foreign_key_to_a_mixed_case_table_does_not_drift)
MARIADB_SCHEMA_TEST(a_column_renamed_by_case_only_is_no_change)
MARIADB_SCHEMA_TEST(a_table_renamed_by_case_only_is_no_change)
MARIADB_SCHEMA_TEST(a_primary_key_moved_to_another_column_is_applied_only_on_opt_in)
MARIADB_SCHEMA_TEST(a_new_key_into_a_table_this_run_creates_waits_for_the_seed)
MARIADB_SCHEMA_TEST(a_baseline_filled_before_the_new_table_waits_for_the_seed)
MARIADB_SCHEMA_TEST(a_key_still_orphaned_after_the_seed_is_refused)
MARIADB_SCHEMA_TEST(a_deferring_run_forgets_the_fingerprint_it_had)
MARIADB_SCHEMA_TEST(migrate_and_ensure_runs_the_post_seed_pass)
MARIADB_SCHEMA_TEST(a_key_into_a_table_already_there_is_not_deferred)
MARIADB_SCHEMA_TEST(a_key_into_a_table_already_there_waits_for_the_backfill)
MARIADB_SCHEMA_TEST(a_backfill_that_misses_a_row_fails_the_post_columns_pass)
MARIADB_SCHEMA_TEST(a_check_on_a_new_and_an_old_column_waits_for_the_backfill)
MARIADB_SCHEMA_TEST(a_new_key_column_into_a_new_table_waits_for_both)
MARIADB_SCHEMA_TEST(a_check_that_cannot_be_asked_on_a_new_column_waits_for_the_backfill)
MARIADB_SCHEMA_TEST(a_kept_check_is_not_held_for_another_reasons_rebuild)
MARIADB_SCHEMA_TEST(a_decimal_default_is_asked_of_the_rows_in_one_run)
MARIADB_SCHEMA_TEST(a_decimal_default_that_breaks_a_row_is_refused)
MARIADB_SCHEMA_TEST(a_negative_decimal_default_is_asked)
MARIADB_SCHEMA_TEST(a_decimal_default_over_its_scale_stays_unknowable)
MARIADB_SCHEMA_TEST(an_integer_default_on_a_decimal_column_is_asked)
MARIADB_SCHEMA_TEST(a_double_default_is_asked_of_the_rows)
MARIADB_SCHEMA_TEST(a_double_default_that_breaks_a_row_is_refused)
MARIADB_SCHEMA_TEST(a_quoted_numeric_default_is_asked_of_the_rows)
MARIADB_SCHEMA_TEST(a_quoted_default_on_two_columns_with_a_check_between_them_applies)
MARIADB_SCHEMA_TEST(a_quoted_non_numeric_default_stays_unknowable)
MARIADB_SCHEMA_TEST(a_quoted_exponent_default_stays_unknowable)
MARIADB_SCHEMA_TEST(a_quoted_default_that_breaks_a_row_is_refused)
MARIADB_SCHEMA_TEST(a_quoted_default_pair_that_breaks_a_row_is_refused)
MARIADB_SCHEMA_TEST(a_quoted_plus_signed_default_is_asked)
MARIADB_SCHEMA_TEST(an_integer_default_over_18_digits_stays_unknowable)
MARIADB_SCHEMA_TEST(a_double_default_is_probed_as_the_double_it_is)
MARIADB_SCHEMA_TEST(a_decimal_default_over_its_integer_digits_stays_unknowable)
MARIADB_SCHEMA_TEST(a_float_default_stays_unknowable)
MARIADB_SCHEMA_TEST(a_signed_padded_decimal_default_is_asked)
MARIADB_SCHEMA_TEST(a_negative_zero_decimal_default_is_asked)
MARIADB_SCHEMA_TEST(a_decimal_default_under_hold_back_is_asked_not_held)
MARIADB_SCHEMA_TEST(a_breaking_decimal_default_under_hold_back_is_held)
MARIADB_SCHEMA_TEST(a_breaking_check_waits_under_allow_destructive)
MARIADB_SCHEMA_TEST(a_check_on_a_new_column_waits_for_the_after_columns_backfill)
MARIADB_SCHEMA_TEST(migrate_and_ensure_runs_the_after_columns_pass)
MARIADB_SCHEMA_TEST(after_columns_migrations_run_once)
MARIADB_SCHEMA_TEST(a_check_on_a_new_column_without_a_backfill_is_refused)
MARIADB_SCHEMA_TEST(after_columns_on_a_new_database_holds_nothing_back)
MARIADB_SCHEMA_TEST(after_columns_and_the_seed_wait_in_one_run)
MARIADB_SCHEMA_TEST(before_seed_writes_what_the_seed_needs_in_one_call)
MARIADB_SCHEMA_TEST(a_throwing_before_seed_stops_the_startup_and_the_next_completes)
MARIADB_SCHEMA_TEST(before_seed_on_a_fresh_database)
MARIADB_SCHEMA_TEST(a_hook_that_writes_the_parent_then_a_failing_seed_resumes)
MARIADB_SCHEMA_TEST(a_hook_that_writes_the_parent_then_throws_resumes)
MARIADB_SCHEMA_TEST(a_hook_that_leaves_a_transaction_open_is_refused)
MARIADB_SCHEMA_TEST(an_orphaned_parent_with_an_unrelated_seed_via_startup_options)
MARIADB_SCHEMA_TEST(an_orphaned_parent_with_an_unrelated_seed_via_the_old_overload)
MARIADB_SCHEMA_TEST(a_check_on_a_column_already_there_is_not_deferred)
MARIADB_SCHEMA_TEST(a_new_columns_own_check_waits_for_the_backfill)
MARIADB_SCHEMA_TEST(a_key_on_an_empty_table_goes_in_on_the_first_run)
MARIADB_SCHEMA_TEST(a_key_every_row_holds_null_in_goes_in_on_the_first_run)
MARIADB_SCHEMA_TEST(two_keys_into_new_tables_wait_together)
MARIADB_SCHEMA_TEST(a_composite_key_half_arriving_waits_for_the_seed)
MARIADB_SCHEMA_TEST(a_key_column_a_foreign_key_references_can_be_widened)
MARIADB_SCHEMA_TEST(a_text_key_a_foreign_key_references_can_be_lengthened)
MARIADB_SCHEMA_TEST(a_table_renamed_by_case_only_keeps_its_foreign_keys)
MARIADB_SCHEMA_TEST(a_first_build_reads_every_index_back_as_declared)
MARIADB_SCHEMA_TEST(a_new_table_can_reference_a_key_the_same_run_widens)
MARIADB_SCHEMA_TEST(table_exists_answers_for_base_tables_only)
MARIADB_SCHEMA_TEST(a_not_null_column_goes_into_an_empty_table)
MARIADB_SCHEMA_TEST(a_not_null_column_is_refused_on_a_table_with_rows)
MARIADB_SCHEMA_TEST(a_retired_check_is_dropped_and_the_rows_kept)
MARIADB_SCHEMA_TEST(a_retired_compound_check_keeps_the_declared_rule)
MARIADB_SCHEMA_TEST(a_retired_table_is_dropped_where_it_is_there)
MARIADB_SCHEMA_TEST(a_renamed_column_keeps_its_rows)
MARIADB_SCHEMA_TEST(a_rename_already_made_is_a_no_op)
MARIADB_SCHEMA_TEST(a_new_database_takes_a_renamed_column_as_declared)
MARIADB_SCHEMA_TEST(a_renamed_column_can_change_type_in_the_same_run)
MARIADB_SCHEMA_TEST(a_rename_onto_a_column_already_there_is_refused_with_a_notice)
MARIADB_SCHEMA_TEST(a_rename_from_a_declared_column_is_refused)
MARIADB_SCHEMA_TEST(a_rename_is_one_statement_on_the_servers)
MARIADB_SCHEMA_TEST(a_renamed_key_column_with_a_check_and_an_index_keeps_its_rows)
MARIADB_SCHEMA_TEST(a_renamed_referenced_column_with_a_check_keeps_its_rows)
MARIADB_SCHEMA_TEST(a_renamed_primary_key_keeps_the_keys_onto_it)
MARIADB_SCHEMA_TEST(a_rename_on_a_mixed_case_table_does_not_churn_its_check)
MARIADB_SCHEMA_TEST(a_rename_chain_or_case_only_rename_is_refused)
MARIADB_SCHEMA_TEST(an_unowned_key_into_an_owners_table_syncs_and_cascades)
MARIADB_SCHEMA_TEST(an_unowned_key_waits_for_its_table_and_is_added_later)
MARIADB_SCHEMA_TEST(an_unowned_key_onto_columns_that_are_not_a_key_is_refused)
MARIADB_SCHEMA_TEST(an_unowned_key_over_orphaned_rows_is_destructive)
MARIADB_SCHEMA_TEST(an_unowned_key_onto_a_composite_or_unique_key_is_matched_per_engine)
MARIADB_SCHEMA_TEST(an_unowned_key_finds_its_table_in_another_case)
MARIADB_SCHEMA_TEST(migrate_and_ensure_waits_for_an_unowned_table)

// ---------------------------------------------------------------------------
// Querying, run identically against every engine
// ---------------------------------------------------------------------------

#include "query_roundtrip.h"

#define MARIADB_QUERY_TEST(name) TEST(mariadb, name) { auto options = sch_test::server_options(kPrefix, kPort); if (!options) { SKIP("SCHEMATA_TEST_MARIADB_USER not set"); } sch_test::ScratchDatabase scratch(*options, kConnect); sch_test::query_roundtrip::name([&scratch] { return scratch.connect(); }); }

MARIADB_QUERY_TEST(every_column_materialises)
MARIADB_QUERY_TEST(a_null_column_materialises_as_nullopt)
MARIADB_QUERY_TEST(a_boolean_survives_being_stored_as_a_number)
MARIADB_QUERY_TEST(a_timestamp_keeps_its_microseconds)
MARIADB_QUERY_TEST(ordering_is_applied_by_the_database)
MARIADB_QUERY_TEST(descending_order_reverses_it)
MARIADB_QUERY_TEST(take_and_skip_page_the_result)
MARIADB_QUERY_TEST(count_ignores_paging)
MARIADB_QUERY_TEST(first_returns_nothing_when_no_row_matches)
MARIADB_QUERY_TEST(composed_predicates_reach_the_database_intact)
MARIADB_QUERY_TEST(in_and_like_run_against_the_server)
MARIADB_QUERY_TEST(a_null_test_finds_the_null_row)
MARIADB_QUERY_TEST(a_comparand_is_never_interpolated)
MARIADB_QUERY_TEST(remove_deletes_only_matching_rows)
MARIADB_QUERY_TEST(an_empty_table_yields_an_empty_vector)
MARIADB_QUERY_TEST(aggregates_agree_with_the_rows)
MARIADB_QUERY_TEST(an_aggregate_respects_the_filter)
MARIADB_QUERY_TEST(an_aggregate_over_no_rows_is_null_and_not_zero)
MARIADB_QUERY_TEST(an_average_reads_the_same_under_a_comma_decimal_locale)
MARIADB_QUERY_TEST(a_decimal_reads_the_same_under_a_comma_decimal_locale)
MARIADB_QUERY_TEST(an_average_of_whole_numbers_reads_the_same_on_every_engine)
MARIADB_QUERY_TEST(a_projection_returns_only_what_it_names)
MARIADB_QUERY_TEST(a_grouped_query_returns_one_row_per_group)
MARIADB_QUERY_TEST(having_narrows_the_groups_and_not_the_rows)
MARIADB_QUERY_TEST(a_grouped_result_can_be_ordered_by_its_aggregate)
MARIADB_QUERY_TEST(distinct_collapses_repeated_values)
MARIADB_QUERY_TEST(a_query_the_engines_would_disagree_about_is_refused)
MARIADB_QUERY_TEST(a_bulk_update_writes_every_matching_row)
MARIADB_QUERY_TEST(a_bulk_update_can_write_a_null)
MARIADB_QUERY_TEST(a_bulk_update_of_a_key_is_refused_on_every_engine)
MARIADB_QUERY_TEST(a_parent_can_be_filtered_by_a_child_column)
MARIADB_QUERY_TEST(where_none_finds_the_orphans)
MARIADB_QUERY_TEST(a_child_can_be_filtered_by_its_parent_column)
MARIADB_QUERY_TEST(a_relationship_filter_does_not_duplicate_the_parent)
MARIADB_QUERY_TEST(a_relationship_filter_composes_with_an_ordinary_one)
MARIADB_QUERY_TEST(raw_sql_materialises_entities_by_name)
MARIADB_QUERY_TEST(raw_sql_missing_a_mapped_column_is_refused)
MARIADB_QUERY_TEST(raw_sql_reads_arbitrary_columns_as_the_types_named)
MARIADB_QUERY_TEST(raw_sql_asking_for_more_columns_than_it_returns_is_refused)
MARIADB_QUERY_TEST(execute_sql_binds_its_parameters)
MARIADB_QUERY_TEST(a_non_finite_value_compares_but_is_never_stored)
MARIADB_QUERY_TEST(find_refuses_an_unsigned_key_its_column_cannot_hold)
MARIADB_QUERY_TEST(a_boolean_column_holding_another_number_is_refused)
MARIADB_QUERY_TEST(a_total_past_the_int64_range_raises_on_every_engine)

// ---------------------------------------------------------------------------
// Writing through the change tracker, run identically against every engine
// ---------------------------------------------------------------------------

#include "tracker_roundtrip.h"

#define MARIADB_TRACKER_TEST(name) TEST(mariadb, name) { auto options = sch_test::server_options(kPrefix, kPort); if (!options) { SKIP("SCHEMATA_TEST_MARIADB_USER not set"); } sch_test::ScratchDatabase scratch(*options, kConnect); sch_test::tracker_roundtrip::name([&scratch] { return scratch.connect(); }); }

MARIADB_TRACKER_TEST(add_inserts_a_row)
MARIADB_TRACKER_TEST(a_generated_key_is_read_back_into_the_entity)
MARIADB_TRACKER_TEST(saving_twice_does_not_repeat_the_insert)
MARIADB_TRACKER_TEST(a_tracked_change_becomes_a_minimal_update)
MARIADB_TRACKER_TEST(an_unchanged_entity_costs_no_statement)
MARIADB_TRACKER_TEST(a_materialised_row_can_be_tracked_and_updated)
MARIADB_TRACKER_TEST(remove_deletes_the_row)
MARIADB_TRACKER_TEST(deletes_run_children_first)
MARIADB_TRACKER_TEST(inserts_run_parents_first)
MARIADB_TRACKER_TEST(a_failed_save_leaves_nothing_behind)
MARIADB_TRACKER_TEST(forget_discards_a_pending_change)
MARIADB_TRACKER_TEST(re_registering_replaces_the_pending_state)
MARIADB_TRACKER_TEST(a_delete_follows_the_snapshotted_key)
MARIADB_TRACKER_TEST(a_key_changed_before_remove_is_refused_rather_than_guessed)
MARIADB_TRACKER_TEST(an_object_reused_for_another_row_is_refused_rather_than_deleting_the_first)
MARIADB_TRACKER_TEST(tracking_a_reloaded_row_again_takes_a_fresh_snapshot)
MARIADB_TRACKER_TEST(a_key_changed_on_its_own_is_refused_like_any_other)
MARIADB_TRACKER_TEST(a_save_with_nothing_pending_opens_no_transaction)
MARIADB_TRACKER_TEST(an_unregistered_entity_is_refused)
MARIADB_TRACKER_TEST(a_removed_key_can_be_added_again_in_the_same_save)
MARIADB_TRACKER_TEST(a_re_added_key_still_deletes_the_rows_removed_beneath_it_first)
MARIADB_TRACKER_TEST(a_re_added_key_beside_an_update_still_pointing_at_it_is_refused)
MARIADB_TRACKER_TEST(a_keyed_write_that_reaches_more_than_one_row_is_rolled_back)

// ---------------------------------------------------------------------------
// Context and transactions, run identically against every engine
// ---------------------------------------------------------------------------

#include "context_roundtrip.h"

#define MARIADB_CONTEXT_TEST(name) TEST(mariadb, name) { auto options = sch_test::server_options(kPrefix, kPort); if (!options) { SKIP("SCHEMATA_TEST_MARIADB_USER not set"); } sch_test::ScratchDatabase scratch(*options, kConnect); sch_test::context_roundtrip::name([&scratch] { return scratch.connect(); }); }

MARIADB_CONTEXT_TEST(a_context_builds_and_queries)
MARIADB_CONTEXT_TEST(find_loads_a_row_by_key)
MARIADB_CONTEXT_TEST(a_found_row_is_saved_only_once_it_is_tracked)
MARIADB_CONTEXT_TEST(a_key_that_cannot_be_the_key_is_refused)
MARIADB_CONTEXT_TEST(a_write_that_matches_no_row_is_not_an_error)
MARIADB_CONTEXT_TEST(a_committed_transaction_keeps_its_work)
MARIADB_CONTEXT_TEST(an_uncommitted_transaction_rolls_back)
MARIADB_CONTEXT_TEST(save_changes_joins_an_open_transaction)
MARIADB_CONTEXT_TEST(the_transaction_helper_commits_on_success)
MARIADB_CONTEXT_TEST(the_transaction_helper_rolls_back_on_a_throw)
MARIADB_CONTEXT_TEST(the_transaction_helper_returns_a_value)
MARIADB_CONTEXT_TEST(a_context_over_a_pool_lease_shares_the_database)
MARIADB_CONTEXT_TEST(a_failed_save_inside_a_transaction_leaves_it_retryable)
MARIADB_CONTEXT_TEST(a_save_inside_a_rolled_back_transaction_stays_pending)
MARIADB_CONTEXT_TEST(a_committed_transaction_still_baselines_the_save)
MARIADB_CONTEXT_TEST(a_second_transaction_on_one_context_is_refused)
MARIADB_CONTEXT_TEST(a_bare_transaction_beside_a_scope_is_refused)
MARIADB_CONTEXT_TEST(a_second_context_on_one_connection_is_refused)
MARIADB_CONTEXT_TEST(committing_nothing_is_refused_rather_than_reported_as_saved)
MARIADB_CONTEXT_TEST(schema_work_inside_a_transaction_is_refused)
MARIADB_CONTEXT_TEST(staging_left_unresolved_is_refused_rather_than_repeated)
MARIADB_CONTEXT_TEST(save_within_needs_a_transaction_to_be_within)
MARIADB_CONTEXT_TEST(a_committed_scope_can_be_followed_by_another)
MARIADB_CONTEXT_TEST(a_savepoint_rollback_takes_its_saves_back_with_it)
MARIADB_CONTEXT_TEST(a_released_savepoint_keeps_its_work)
MARIADB_CONTEXT_TEST(a_savepoint_outside_a_transaction_is_refused)
MARIADB_CONTEXT_TEST(a_rolled_back_parent_key_is_not_written_into_a_child)
MARIADB_CONTEXT_TEST(a_failed_save_caught_inside_a_scope_leaves_nothing_applied)
MARIADB_CONTEXT_TEST(rollback_to_restores_an_entity_saved_on_both_sides_of_the_savepoint)
MARIADB_CONTEXT_TEST(a_rolled_back_transaction_keeps_the_last_word_on_each_entity)
MARIADB_CONTEXT_TEST(staging_from_another_connections_transaction_is_refused)
MARIADB_CONTEXT_TEST(a_finished_scope_leaves_a_later_scopes_work_alone)
MARIADB_CONTEXT_TEST(a_forgotten_entity_is_not_written_by_a_rollback)
MARIADB_CONTEXT_TEST(a_withdrawn_key_is_only_refused_where_it_would_be_written)
MARIADB_CONTEXT_TEST(clear_lets_go_of_withdrawn_keys)
MARIADB_CONTEXT_TEST(a_commit_issued_as_raw_sql_inside_a_scope_is_reported)
MARIADB_CONTEXT_TEST(transaction_control_sent_as_raw_sql_inside_a_transaction_is_refused_unsent)
MARIADB_CONTEXT_TEST(a_default_applies_only_to_rows_other_code_inserts)

// Where the server and the connection's count can disagree. MySQL family only:
// the lock wait, the deadlock and the implicit commit are all InnoDB's.
MARIADB_TEST(a_lock_wait_timeout_does_not_abandon_the_transaction)
MARIADB_TEST(a_lock_wait_timeout_caught_inside_a_scope_can_be_retried)
MARIADB_TEST(a_lock_wait_timeout_is_a_lock_timeout)
MARIADB_TEST(a_deadlock_is_a_deadlock)
MARIADB_TEST(a_deadlock_victim_does_not_carry_on_outside_its_transaction)
MARIADB_TEST(ddl_through_execute_sql_inside_a_scope_is_reported)
MARIADB_TEST(a_commit_whose_reply_is_lost_is_left_for_the_caller_to_resolve)
MARIADB_TEST(a_procedure_that_ends_the_transaction_is_not_reported_as_ddl)
MARIADB_TEST(from_sql_reads_the_rows_a_procedure_returns)
MARIADB_TEST(a_pooled_connection_does_not_hand_its_session_on)

// MariaDB's own: MySQL has no snapshot-isolation write conflict.
MARIADB_TEST(a_write_conflict_under_snapshot_isolation_is_retried_by_the_transaction_loop)

// ---------------------------------------------------------------------------
// Loading navigations with include(), run identically against every engine
// ---------------------------------------------------------------------------

#include "include_roundtrip.h"

#define MARIADB_INCLUDE_TEST(name) TEST(mariadb, name) { auto options = sch_test::server_options(kPrefix, kPort); if (!options) { SKIP("SCHEMATA_TEST_MARIADB_USER not set"); } sch_test::ScratchDatabase scratch(*options, kConnect); sch_test::include_roundtrip::name([&scratch] { return scratch.connect(); }); }

MARIADB_INCLUDE_TEST(a_navigation_stays_empty_without_include)
MARIADB_INCLUDE_TEST(a_collection_navigation_loads_its_children)
MARIADB_INCLUDE_TEST(a_child_row_materialises_in_full)
MARIADB_INCLUDE_TEST(a_reference_navigation_loads_the_parent)
MARIADB_INCLUDE_TEST(including_twice_replaces_rather_than_appends)
MARIADB_INCLUDE_TEST(include_applies_to_the_page_that_was_taken)
MARIADB_INCLUDE_TEST(first_loads_its_navigations_too)
MARIADB_INCLUDE_TEST(an_empty_result_runs_no_second_query)
MARIADB_INCLUDE_TEST(a_self_referencing_collection_loads)
MARIADB_INCLUDE_TEST(a_null_foreign_key_leaves_the_reference_empty)
MARIADB_INCLUDE_TEST(a_row_with_a_null_foreign_key_joins_no_collection)
MARIADB_INCLUDE_TEST(a_predicate_still_narrows_the_parents)
MARIADB_INCLUDE_TEST(including_a_column_is_refused_at_the_call)
MARIADB_INCLUDE_TEST(an_unregistered_related_entity_is_refused)
MARIADB_INCLUDE_TEST(a_key_the_engine_matches_but_the_library_cannot_is_refused)
MARIADB_INCLUDE_TEST(a_text_key_that_matches_exactly_still_loads)
MARIADB_INCLUDE_TEST(any_does_not_pay_for_an_include)

// ---------------------------------------------------------------------------
// Two-table joins (SCH-0049), run identically against every engine
// ---------------------------------------------------------------------------

#include "join_roundtrip.h"

#define MARIADB_JOIN_TEST(name) TEST(mariadb, name) { auto options = sch_test::server_options(kPrefix, kPort); if (!options) { SKIP("SCHEMATA_TEST_MARIADB_USER not set"); } sch_test::ScratchDatabase scratch(*options, kConnect); sch_test::join_roundtrip::name([&scratch] { return scratch.connect(); }); }

MARIADB_JOIN_TEST(fifty_friends_with_names_in_one_statement)
MARIADB_JOIN_TEST(colliding_columns_land_on_their_own_side)
MARIADB_JOIN_TEST(a_filter_on_either_side_narrows)
MARIADB_JOIN_TEST(order_and_take_page_the_join)
MARIADB_JOIN_TEST(an_empty_join_returns_no_rows)
MARIADB_JOIN_TEST(a_multi_column_key_joins_on_every_column)
MARIADB_JOIN_TEST(a_left_join_keeps_unmatched_rows_empty)
MARIADB_JOIN_TEST(a_member_of_neither_side_is_refused)
MARIADB_JOIN_TEST(skip_without_take_pages_from_the_offset)
MARIADB_JOIN_TEST(count_ignores_take_and_skip)
MARIADB_JOIN_TEST(a_context_joins_and_left_joins)
MARIADB_JOIN_TEST(a_left_join_filter_on_the_right_drops_unmatched_rows)

// Joins by table and column name (SCH-0051)
#include "rows_join_roundtrip.h"

#define MARIADB_ROWS_JOIN_TEST(name) TEST(mariadb, name) { auto options = sch_test::server_options(kPrefix, kPort); if (!options) { SKIP("SCHEMATA_TEST_MARIADB_USER not set"); } sch_test::ScratchDatabase scratch(*options, kConnect); sch_test::rows_join_roundtrip::name([&scratch] { return scratch.connect(); }); }

MARIADB_ROWS_JOIN_TEST(a_join_by_name_reads_fifty_friends_with_names)
MARIADB_ROWS_JOIN_TEST(a_left_join_by_name_keeps_unmatched_left_rows)
MARIADB_ROWS_JOIN_TEST(join_by_name_keeps_colliding_columns_apart)
MARIADB_ROWS_JOIN_TEST(join_by_name_orders_and_pages)
MARIADB_ROWS_JOIN_TEST(join_by_name_refusals)

// ---------------------------------------------------------------------------
// Ordered migrations, run identically against every engine
// ---------------------------------------------------------------------------

#include "migration_roundtrip.h"
#include "types_roundtrip.h"
#include "collation_roundtrip.h"

#define MARIADB_MIGRATION_TEST(name) TEST(mariadb, name) { auto options = sch_test::server_options(kPrefix, kPort); if (!options) { SKIP("SCHEMATA_TEST_MARIADB_USER not set"); } sch_test::ScratchDatabase scratch(*options, kConnect); sch_test::migration_roundtrip::name([&scratch] { return scratch.connect(); }); }

MARIADB_MIGRATION_TEST(migrations_run_in_id_order)
MARIADB_MIGRATION_TEST(a_second_run_applies_nothing)
MARIADB_MIGRATION_TEST(the_history_records_what_ran)
MARIADB_MIGRATION_TEST(pending_lists_what_would_run)
MARIADB_MIGRATION_TEST(a_dry_run_changes_nothing)
MARIADB_MIGRATION_TEST(an_edited_migration_is_refused)
MARIADB_MIGRATION_TEST(a_migration_refusal_carries_its_kind_and_migration)
MARIADB_MIGRATION_TEST(a_partial_edit_is_refused_as_partial)
MARIADB_MIGRATION_TEST(a_description_is_not_part_of_the_checksum)
MARIADB_MIGRATION_TEST(an_edited_migration_can_be_accepted_deliberately)
MARIADB_MIGRATION_TEST(a_named_changed_migration_is_re_recorded_not_re_run)
MARIADB_MIGRATION_TEST(a_changed_migration_not_named_is_still_refused)
MARIADB_MIGRATION_TEST(an_unchanged_or_unknown_accepted_id_is_refused)
MARIADB_MIGRATION_TEST(a_partial_migration_is_not_accepted_by_name)
MARIADB_MIGRATION_TEST(migrate_and_ensure_accepts_a_named_change_once)
MARIADB_MIGRATION_TEST(allow_changed_with_a_listed_partial_id_restarts_it)
MARIADB_MIGRATION_TEST(allow_changed_does_not_excuse_an_unchanged_listed_id)
MARIADB_MIGRATION_TEST(an_unfinished_migration_without_progress_is_not_accepted_by_name)
MARIADB_MIGRATION_TEST(two_migrations_with_one_id_are_refused)
MARIADB_MIGRATION_TEST(a_migration_without_an_id_is_refused)
MARIADB_MIGRATION_TEST(a_migration_that_fails_partway_can_be_finished)
MARIADB_MIGRATION_TEST(a_migration_edited_after_it_failed_is_refused)
MARIADB_MIGRATION_TEST(a_restarted_migration_forgets_its_old_progress)
MARIADB_MIGRATION_TEST(a_data_only_migration_fails_as_a_whole)
MARIADB_MIGRATION_TEST(a_data_only_migration_resumes_old_progress_atomically)
MARIADB_MIGRATION_TEST(a_split_seed_script_migrates_as_one_transaction)
MARIADB_MIGRATION_TEST(a_split_body_migrates_as_one_statement)
MARIADB_MIGRATION_TEST(a_failed_data_only_migration_can_be_corrected)
MARIADB_MIGRATION_TEST(a_reshape_runs_before_the_schema_and_keeps_its_rows)
MARIADB_MIGRATION_TEST(a_reshape_is_recorded_but_inert_on_a_new_database)
MARIADB_MIGRATION_TEST(a_list_may_leave_out_what_has_run)
MARIADB_MIGRATION_TEST(a_baseline_alone_builds_a_new_database)
MARIADB_MIGRATION_TEST(a_note_and_who_ran_it_are_recorded)
MARIADB_MIGRATION_TEST(the_history_reads_by_its_stable_columns_without_the_library)
MARIADB_MIGRATION_TEST(migrations_from_a_directory_run_as_their_files_say)
MARIADB_MIGRATION_TEST(a_migration_file_named_outside_ascii_is_recorded_in_utf8)
MARIADB_MIGRATION_TEST(a_history_table_without_notes_gains_them)
MARIADB_MIGRATION_TEST(a_loader_runs_only_when_its_migration_has_to)
MARIADB_MIGRATION_TEST(a_recorded_migration_moves_to_a_content_hash_quietly)
MARIADB_MIGRATION_TEST(a_loader_is_held_to_the_rules_before_anything_runs)
MARIADB_MIGRATION_TEST(a_partial_content_hashed_migration_resumes_only_as_it_was_split)
MARIADB_MIGRATION_TEST(a_dry_run_loads_what_would_run_and_nothing_inert)
MARIADB_MIGRATION_TEST(a_list_that_builds_the_old_shape_still_carries_it)
MARIADB_MIGRATION_TEST(a_migration_shortened_below_its_progress_completes)
MARIADB_MIGRATION_TEST(ids_that_differ_only_in_case_are_refused)
MARIADB_MIGRATION_TEST(an_id_too_long_to_record_is_refused)
MARIADB_MIGRATION_TEST(a_string_holding_two_statements_is_refused)
MARIADB_MIGRATION_TEST(a_semicolon_inside_a_literal_is_not_a_separator)
MARIADB_MIGRATION_TEST(a_migration_sorting_before_an_applied_one_is_refused)
MARIADB_MIGRATION_TEST(the_history_table_is_invisible_to_the_differ)
MARIADB_MIGRATION_TEST(an_empty_list_is_a_no_op)
MARIADB_MIGRATION_TEST(a_migration_with_no_statements_still_counts_as_run)
MARIADB_MIGRATION_TEST(a_migration_renamed_by_case_after_it_ran_is_refused)
MARIADB_MIGRATION_TEST(ids_a_server_collation_would_equate_are_separate_migrations)
MARIADB_MIGRATION_TEST(a_recorded_migration_nothing_names_is_refused_where_asked)
MARIADB_MIGRATION_TEST(a_missing_migration_that_never_finished_is_reported)
MARIADB_MIGRATION_TEST(a_deleted_migration_file_is_refused_and_a_superseded_one_is_not)

#define MARIADB_TYPES_TEST(name) TEST(mariadb, name) { auto options = sch_test::server_options(kPrefix, kPort); if (!options) { SKIP("SCHEMATA_TEST_MARIADB_USER not set"); } sch_test::ScratchDatabase scratch(*options, kConnect); sch_test::types_roundtrip::name([&scratch] { return scratch.connect(); }); }
#define MARIADB_TYPES_TEST_ARG(name, arg) TEST(mariadb, name) { auto options = sch_test::server_options(kPrefix, kPort); if (!options) { SKIP("SCHEMATA_TEST_MARIADB_USER not set"); } sch_test::ScratchDatabase scratch(*options, kConnect); sch_test::types_roundtrip::name([&scratch] { return scratch.connect(); }, arg); }

MARIADB_TYPES_TEST(every_integer_width_survives_the_round_trip)
MARIADB_TYPES_TEST(the_widths_schema_does_not_drift)
MARIADB_TYPES_TEST(an_unsigned_column_refuses_a_negative)
MARIADB_TYPES_TEST(the_top_of_uint64_is_stored_or_refused_but_never_wrapped)
MARIADB_TYPES_TEST(a_float_column_is_not_a_double)
MARIADB_TYPES_TEST(the_shapes_schema_does_not_drift)
MARIADB_TYPES_TEST(a_fixed_length_column_renders_as_char)
MARIADB_TYPES_TEST(a_long_text_column_gets_a_type_that_holds_it)
MARIADB_TYPES_TEST(text_and_binary_values_survive_the_round_trip)
MARIADB_TYPES_TEST(the_precise_schema_does_not_drift)
MARIADB_TYPES_TEST(a_decimal_column_is_not_a_double)
MARIADB_TYPES_TEST(decimal_values_keep_their_digits)
MARIADB_TYPES_TEST_ARG(decimal_precision_is_enforced_only_where_it_can_be, true)
MARIADB_TYPES_TEST(a_decimal_wider_than_a_double_is_refused)
MARIADB_TYPES_TEST(a_narrowed_timestamp_column_says_so)
MARIADB_TYPES_TEST(the_post_schema_does_not_drift)
MARIADB_TYPES_TEST(an_enumeration_reads_back_with_its_values)
MARIADB_TYPES_TEST(a_value_outside_the_enumeration_is_refused)
MARIADB_TYPES_TEST(an_enumerated_value_survives_the_round_trip)
MARIADB_TYPES_TEST(an_enum_with_a_length_converges)
MARIADB_TYPES_TEST(an_updated_row_gets_a_new_timestamp)
MARIADB_TYPES_TEST(an_explicitly_set_timestamp_is_left_alone)
MARIADB_TYPES_TEST(an_update_that_changes_nothing_moves_the_timestamp_only_on_sqlite)
MARIADB_TYPES_TEST(an_enumeration_value_holding_a_parenthesis_reads_back_whole)
MARIADB_TYPES_TEST(an_enumeration_on_a_column_named_with_a_quote_settles)
MARIADB_TYPES_TEST(a_default_that_reads_like_the_enumeration_check_settles)
MARIADB_TYPES_TEST(a_timestamp_holding_null_moves_on_update)
MARIADB_TYPES_TEST(an_update_assigning_the_timestamp_its_own_value_moves_it_only_on_sqlite)
MARIADB_TYPES_TEST(a_date_no_engine_can_read_back_is_refused_before_it_is_stored)
MARIADB_TYPES_TEST(a_stored_date_that_is_not_a_date_is_reported_by_column)

#define MARIADB_COLLATION_TEST(name) TEST(mariadb, name) { auto options = sch_test::server_options(kPrefix, kPort); if (!options) { SKIP("SCHEMATA_TEST_MARIADB_USER not set"); } sch_test::ScratchDatabase scratch(*options, kConnect); sch_test::collation_roundtrip::name([&scratch] { return scratch.connect(); }); }

MARIADB_COLLATION_TEST(a_declared_collation_reaches_the_database)
MARIADB_COLLATION_TEST(a_column_that_declares_nothing_gets_the_default)
MARIADB_COLLATION_TEST(the_collated_schema_does_not_drift)
MARIADB_COLLATION_TEST(a_collation_this_model_does_not_map_is_refused)
MARIADB_COLLATION_TEST(an_unrelated_change_keeps_a_collation_the_model_never_knew)
MARIADB_COLLATION_TEST(changing_a_declared_collation_moves_the_column)

// ---------------------------------------------------------------------------
// Multi-row inserts and upserts, run identically against every engine
// ---------------------------------------------------------------------------

#include "bulk_roundtrip.h"

#define MARIADB_BULK_TEST(name) TEST(mariadb, name) { auto options = sch_test::server_options(kPrefix, kPort); if (!options) { SKIP("SCHEMATA_TEST_MARIADB_USER not set"); } sch_test::ScratchDatabase scratch(*options, kConnect); sch_test::bulk_roundtrip::name([&scratch] { return scratch.connect(); }); }

MARIADB_BULK_TEST(insert_many_spans_several_statements)
MARIADB_BULK_TEST(insert_many_leaves_generated_keys_to_the_engine)
MARIADB_BULK_TEST(insert_rows_past_the_parameter_limit)
MARIADB_BULK_TEST(upsert_many_inserts_and_overwrites)
MARIADB_BULK_TEST(upsert_many_gives_new_entities_generated_keys)
MARIADB_BULK_TEST(upsert_overwrites_only_the_update_columns)
MARIADB_BULK_TEST(upsert_with_no_update_columns_leaves_rows_alone)
MARIADB_BULK_TEST(upsert_rows_writes_a_table_the_model_does_not_hold)
MARIADB_BULK_TEST(a_failure_in_a_later_statement_writes_nothing)
MARIADB_BULK_TEST(a_call_inside_a_transaction_joins_it)
MARIADB_BULK_TEST(a_bad_call_is_refused_with_nothing_sent)
MARIADB_BULK_TEST(a_context_writes_many_rows)
MARIADB_BULK_TEST(a_bulk_write_is_kept_prepared_by_its_shape)
MARIADB_BULK_TEST(the_short_statements_kept_are_bounded)
MARIADB_BULK_TEST(a_repeated_write_earns_its_place_in_a_full_cache)
MARIADB_BULK_TEST(a_write_that_never_repeats_displaces_nothing)
MARIADB_BULK_TEST(a_small_full_cache_keeps_half_at_most)
MARIADB_BULK_TEST(the_partial_statements_kept_follow_the_option)
MARIADB_BULK_TEST(every_row_count_writes_its_rows)
MARIADB_BULK_TEST(a_call_joins_a_transaction_begun_as_raw_sql)
MARIADB_BULK_TEST(a_kept_statement_that_fails_is_closed)

// What the MySQL family alone does with them.
MARIADB_TEST(a_bulk_upsert_keys_only_on_a_unique_key)
MARIADB_TEST(a_bulk_upsert_counts_an_unchanged_row_under_found_rows)
MARIADB_TEST(a_bulk_write_prepares_its_full_statements_once)
MARIADB_TEST(a_repeated_one_row_bulk_write_is_one_execute)
MARIADB_TEST(a_repeated_bulk_write_of_one_shape_is_one_execute)
MARIADB_TEST(a_bulk_write_reads_the_packet_once_per_session)
MARIADB_TEST(a_bulk_write_is_cut_to_4096_parameters_by_default)
MARIADB_TEST(a_repeated_bulk_write_in_a_full_cache_is_one_execute_from_its_third_call)
MARIADB_TEST(ninety_nine_row_counts_are_kept_under_a_raised_bound)
MARIADB_TEST(a_varying_row_count_prepares_nothing_after_warm_up)
MARIADB_TEST(a_row_count_that_repeats_is_one_execute_as_before)
MARIADB_TEST(a_composed_call_is_all_or_nothing)
MARIADB_TEST(a_short_statement_is_composed_only_where_it_can_be)
MARIADB_TEST(a_row_count_sent_often_earns_a_kept_place)
MARIADB_TEST(row_counts_that_take_turns_displace_nothing)
MARIADB_TEST(the_shapes_composed_are_bounded_by_the_cache)
MARIADB_TEST(a_bulk_write_joins_a_transaction_only_the_server_knows)
MARIADB_TEST(a_bulk_write_is_cut_to_the_packet)
MARIADB_TEST(a_bulk_upsert_finds_the_table_a_statement_would)
MARIADB_TEST(a_bulk_write_leaves_the_callers_savepoints_alone)
MARIADB_TEST(a_bulk_write_reaches_a_named_schema_without_moving_the_session)
MARIADB_TEST(a_bulk_upsert_reads_a_tables_keys_once_per_connection)
MARIADB_TEST(a_statement_refused_a_privilege_is_not_a_connection_error)
MARIADB_TEST(a_bulk_write_into_a_schema_dropped_since_is_a_schema_error)
MARIADB_TEST(a_session_the_server_ended_is_a_connection_error)

// ---------------------------------------------------------------------------
// Reads and writes by table and column name, run identically against every
// engine
// ---------------------------------------------------------------------------

#include "rows_roundtrip.h"

#define MARIADB_ROWS_TEST(name) TEST(mariadb, name) { auto options = sch_test::server_options(kPrefix, kPort); if (!options) { SKIP("SCHEMATA_TEST_MARIADB_USER not set"); } sch_test::ScratchDatabase scratch(*options, kConnect); sch_test::rows_roundtrip::name([&scratch] { return scratch.connect(); }); }

MARIADB_ROWS_TEST(select_rows_reads_the_columns_named)
MARIADB_ROWS_TEST(select_rows_with_a_model_reads_as_the_model_says)
MARIADB_ROWS_TEST(a_filter_combines_its_conditions)
MARIADB_ROWS_TEST(starts_with_takes_its_prefix_literally)
MARIADB_ROWS_TEST(count_and_max_read_one_value)
MARIADB_ROWS_TEST(insert_row_returns_the_generated_key)
MARIADB_ROWS_TEST(update_rows_counts_the_rows_matched)
MARIADB_ROWS_TEST(delete_rows_counts_its_own_table)
MARIADB_ROWS_TEST(a_limited_delete_purges_in_batches)
MARIADB_ROWS_TEST(a_limited_delete_orders_and_refuses)
MARIADB_ROWS_TEST(a_limited_delete_with_a_model_takes_the_key_order)
MARIADB_ROWS_TEST(a_write_refuses_an_empty_filter)
MARIADB_ROWS_TEST(a_name_no_identifier_can_be_is_refused)
MARIADB_ROWS_TEST(for_each_row_reads_in_place_and_stops_when_told)
MARIADB_ROWS_TEST(a_text_view_is_the_rows_own_text)
MARIADB_ROWS_TEST(a_view_outlives_a_second_read_of_its_column)
MARIADB_ROWS_TEST(a_context_reads_and_writes_by_name)
MARIADB_ROWS_TEST(aggregate_rows_sums_per_group)
MARIADB_ROWS_TEST(aggregate_rows_reads_min_max_and_count)
MARIADB_ROWS_TEST(aggregate_rows_over_nothing_is_no_rows)
MARIADB_ROWS_TEST(aggregate_rows_refuses_before_sending)
MARIADB_ROWS_TEST(aggregate_rows_keeps_null_aggregates_and_reads_decimal_and_date)

// What the MySQL family alone does with them.
MARIADB_TEST(rows_by_name_reach_a_named_schema_without_moving_the_session)
MARIADB_TEST(a_join_by_name_reaches_two_named_schemas_from_information_schema)
MARIADB_TEST(an_update_counts_the_rows_it_matched_with_or_without_found_rows)
MARIADB_TEST(starts_with_reads_a_range_of_the_columns_index)
MARIADB_TEST(insert_row_reads_a_tables_generated_key_once_per_connection)
MARIADB_TEST(a_read_by_name_types_values_as_the_server_sends_them)

// A copy of the schema before a destructive change.
MARIADB_TEST(ensure_copies_the_schema_before_a_destructive_change)
MARIADB_TEST(ensure_copies_nothing_without_a_destructive_change)
MARIADB_TEST(a_backup_name_that_cannot_be_made_is_refused_first)
MARIADB_TEST(copy_schema_copies_every_table_and_row)
MARIADB_TEST(a_copy_refuses_a_table_that_keeps_no_rows_of_its_own)
MARIADB_TEST(a_copy_that_fails_leaves_nothing_behind)
MARIADB_TEST(an_error_value_row_is_held_to_its_own_warnings)
MARIADB_TEST(an_error_value_row_needs_a_warning_count)
MARIADB_TEST(a_stamped_backup_name_counts_characters)
MARIADB_TEST(a_uuid_keyed_table_is_copied_in_pages)
MARIADB_TEST(a_copy_reads_one_snapshot_and_blocks_no_writer)

// Rules a model opts into.
MARIADB_TEST(a_rule_the_model_opts_into_is_applied_by_ensure_and_verify)
