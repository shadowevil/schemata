#include "mysql_family_tests.h"

#include <schemata/mysql.h>

namespace {

constexpr std::string_view kPrefix = "MYSQL";
constexpr std::uint16_t    kPort   = 3306;

// Named here rather than in the shared header so this translation unit
// references only the engine it links.
const sch_test::ConnectFn kConnect = [](schemata::MySqlOptions o) {
    return schemata::mysql(std::move(o));
};

} // namespace

#define MYSQL_TEST(name)                                                       \
    TEST(mysql, name) { sch_test::mysql_family::name(kPrefix, kPort, kConnect); }

MYSQL_TEST(connects)
MYSQL_TEST(rejects_bad_credentials)
MYSQL_TEST(round_trips_every_scalar_type)
MYSQL_TEST(distinguishes_null_from_empty)
MYSQL_TEST(round_trips_a_long_string)
MYSQL_TEST(round_trips_utf8mb4)
MYSQL_TEST(handles_binary_blob)
MYSQL_TEST(iterates_multiple_rows)
MYSQL_TEST(reset_allows_reexecution)
MYSQL_TEST(reports_column_names)
MYSQL_TEST(reports_affected_rows_and_last_insert_id)
MYSQL_TEST(prepared_insert_reports_affected_rows)
MYSQL_TEST(maps_unique_violation)
MYSQL_TEST(maps_not_null_violation)
MYSQL_TEST(maps_foreign_key_violation)
MYSQL_TEST(maps_syntax_error_as_query_error)
MYSQL_TEST(maps_missing_table_as_query_error)
MYSQL_TEST(error_carries_dialect_code_and_sqlstate)
MYSQL_TEST(commit_persists)
MYSQL_TEST(rollback_discards)
MYSQL_TEST(savepoints_nest)
MYSQL_TEST(ddl_causes_implicit_commit)

TEST(mysql, reports_mysql_dialect) {
    sch_test::mysql_family::reports_expected_dialect(
        kPrefix, kPort, kConnect, schemata::Dialect::mysql);
}
