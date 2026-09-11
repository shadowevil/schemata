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
MARIADB_TEST(round_trips_a_long_string)
MARIADB_TEST(round_trips_utf8mb4)
MARIADB_TEST(handles_binary_blob)
MARIADB_TEST(iterates_multiple_rows)
MARIADB_TEST(reset_allows_reexecution)
MARIADB_TEST(reports_column_names)
MARIADB_TEST(reports_affected_rows_and_last_insert_id)
MARIADB_TEST(prepared_insert_reports_affected_rows)
MARIADB_TEST(maps_unique_violation)
MARIADB_TEST(maps_not_null_violation)
MARIADB_TEST(maps_foreign_key_violation)
MARIADB_TEST(maps_syntax_error_as_query_error)
MARIADB_TEST(maps_missing_table_as_query_error)
MARIADB_TEST(error_carries_dialect_code_and_sqlstate)
MARIADB_TEST(commit_persists)
MARIADB_TEST(rollback_discards)
MARIADB_TEST(savepoints_nest)
MARIADB_TEST(ddl_causes_implicit_commit)

TEST(mariadb, reports_mariadb_dialect) {
    // The point of a separate archive: a MariaDB server must be recognised
    // as MariaDB, because its DDL differs from MySQL's even though the
    // client API does not.
    sch_test::mysql_family::reports_expected_dialect(
        kPrefix, kPort, kConnect, schemata::Dialect::mariadb);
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
