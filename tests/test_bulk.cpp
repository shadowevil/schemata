// Multi-row writes without a database: the SQL each engine is sent, and how
// the rows are cut into statements.
//
// What the engines make of it is in bulk_roundtrip.h. The cut is pinned here
// because a server's max_allowed_packet cannot be lowered for one session, so
// the only budget a live test can meet is the real one.

#include "harness.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include <schemata/core/error.h>
#include <schemata/query/bulk.h>

using namespace schemata;
using detail::BulkChunkLimits;
using detail::BulkUpsert;

namespace {

const std::vector<std::string> columns{"id", "name", "qty"};

std::string sql(Dialect dialect, ServerVersion version, const BulkUpsert* upsert,
                std::size_t rows = 2, std::string_view table = "items") {
    return detail::bulk_sql(dialect, version, table, columns, upsert).text(rows);
}

std::vector<std::vector<Value>> rows_of(std::size_t count, std::size_t text_bytes) {
    std::vector<std::vector<Value>> rows;
    for (std::size_t i = 0; i < count; ++i) {
        rows.push_back(
            {Value(static_cast<std::int64_t>(i)), Value(std::string(text_bytes, 'x'))});
    }
    return rows;
}

} // namespace

TEST(core, a_bulk_insert_is_one_statement_of_many_rows) {
    CHECK_EQ(sql(Dialect::sqlite, {}, nullptr),
             std::string(R"(INSERT INTO "items" ("id", "name", "qty") VALUES (?, ?, ?), )"
                         R"((?, ?, ?))"));
    CHECK_EQ(sql(Dialect::mysql, {8, 4, 0}, nullptr, 1),
             std::string("INSERT INTO `items` (`id`, `name`, `qty`) VALUES (?, ?, ?)"));
}

TEST(core, a_sqlite_upsert_names_its_conflict_target) {
    const BulkUpsert upsert{{"id"}, {"name", "qty"}};
    CHECK_EQ(sql(Dialect::sqlite, {}, &upsert, 1),
             std::string(R"(INSERT INTO "items" ("id", "name", "qty") VALUES (?, ?, ?) )"
                         R"(ON CONFLICT ("id") DO UPDATE SET "name" = excluded."name", )"
                         R"("qty" = excluded."qty")"));

    const BulkUpsert nothing{{"id"}, {}};
    CHECK_EQ(sql(Dialect::sqlite, {}, &nothing, 1),
             std::string(R"(INSERT INTO "items" ("id", "name", "qty") VALUES (?, ?, ?) )"
                         R"(ON CONFLICT ("id") DO NOTHING)"));
}

TEST(core, a_mysql_upsert_names_the_new_row_from_8_0_19) {
    const BulkUpsert upsert{{"id"}, {"name", "qty"}};
    const std::string head = "INSERT INTO `items` (`id`, `name`, `qty`) VALUES (?, ?, ?)";

    CHECK_EQ(sql(Dialect::mysql, {8, 0, 19}, &upsert, 1),
             head + " AS `schemata_row` ON DUPLICATE KEY UPDATE `name` = "
                    "`schemata_row`.`name`, `qty` = `schemata_row`.`qty`");
    // A version the server would not say is taken for a current one.
    CHECK_EQ(sql(Dialect::mysql, {}, &upsert, 1), sql(Dialect::mysql, {9, 1, 0}, &upsert, 1));

    CHECK_EQ(sql(Dialect::mysql, {8, 0, 18}, &upsert, 1),
             head + " ON DUPLICATE KEY UPDATE `name` = VALUES(`name`), `qty` = VALUES(`qty`)");
    CHECK_EQ(sql(Dialect::mariadb, {11, 8, 0}, &upsert, 1),
             head + " ON DUPLICATE KEY UPDATE `name` = VALUE(`name`), `qty` = VALUE(`qty`)");

    // Nothing to overwrite: the first key column set to itself.
    const BulkUpsert nothing{{"id", "name"}, {}};
    CHECK_EQ(sql(Dialect::mysql, {8, 4, 0}, &nothing, 1),
             head + " ON DUPLICATE KEY UPDATE `id` = `id`");
    CHECK_EQ(sql(Dialect::mariadb, {11, 8, 0}, &nothing, 1),
             head + " ON DUPLICATE KEY UPDATE `id` = `id`");

    // The alias never takes the table's own name, in any case.
    CHECK(sql(Dialect::mysql, {8, 4, 0}, &upsert, 1, "Schemata_Row")
              .find("AS `schemata_row_` ON DUPLICATE KEY UPDATE `name` = `schemata_row_`.") !=
          std::string::npos);
}

// A target schema qualifies the table in the statement itself, so no USE is
// sent and the text -- the statement cache's key -- differs by schema.
TEST(core, a_bulk_statement_names_its_target_schema) {
    const BulkUpsert upsert{{"id"}, {"qty"}};
    CHECK_EQ(detail::bulk_sql(Dialect::mysql, {8, 4, 0}, "items", columns, &upsert, "hb_world")
                 .text(1),
             std::string("INSERT INTO `hb_world`.`items` (`id`, `name`, `qty`) VALUES (?, ?, "
                         "?) AS `schemata_row` ON DUPLICATE KEY UPDATE `qty` = "
                         "`schemata_row`.`qty`"));
    CHECK_EQ(detail::bulk_sql(Dialect::mariadb, {11, 8, 0}, "items", columns, nullptr, "a`b")
                 .text(1),
             std::string("INSERT INTO `a``b`.`items` (`id`, `name`, `qty`) VALUES (?, ?, ?)"));
}

TEST(core, a_bulk_statement_binds_no_more_than_the_engine_allows) {
    BulkChunkLimits limits;
    limits.columns        = 7;
    limits.max_parameters = 65535;
    CHECK_EQ(detail::bulk_rows_per_statement(limits), std::size_t{9362});

    limits.max_rows = 100;
    CHECK_EQ(detail::bulk_rows_per_statement(limits), std::size_t{100});
    limits.max_rows = 20000;
    CHECK_EQ(detail::bulk_rows_per_statement(limits), std::size_t{9362});

    // 70,000 parameters' worth: two statements, the second short.
    limits.max_rows = 0;
    std::vector<std::vector<Value>> rows(10000, std::vector<Value>(7, Value(std::int64_t{1})));
    CHECK(detail::plan_bulk_chunks(rows, limits) == std::vector<std::size_t>({9362, 638}));

    limits.max_parameters = 999;
    CHECK(detail::plan_bulk_chunks(rows, limits).size() == std::size_t{71});

    // A row wider than a statement may bind.
    limits.columns = 1000;
    CHECK_THROWS_AS((void)detail::bulk_rows_per_statement(limits), query_build_error);
}

TEST(core, a_mysql_family_statement_binds_4096_parameters_by_default) {
    BulkChunkLimits limits;
    limits.columns            = 11;
    limits.max_parameters     = 65535;
    limits.default_parameters = detail::bulk_default_parameters;
    CHECK_EQ(detail::bulk_default_parameters, std::size_t{4096});
    CHECK_EQ(detail::bulk_rows_per_statement(limits), std::size_t{372});

    // 4,684 rows of 11 columns: twelve statements of one text, and a short one.
    std::vector<std::vector<Value>> rows(4684, std::vector<Value>(11, Value(std::int64_t{1})));
    auto expected = std::vector<std::size_t>(12, 372);
    expected.push_back(220);
    CHECK(detail::plan_bulk_chunks(rows, limits) == expected);

    // max_rows_per_statement set is honoured as it was, up to the parameters.
    limits.max_rows = 500;
    CHECK_EQ(detail::bulk_rows_per_statement(limits), std::size_t{500});
    limits.max_rows = 65535;
    CHECK_EQ(detail::bulk_rows_per_statement(limits), std::size_t{5957});
    CHECK(detail::plan_bulk_chunks(rows, limits) == std::vector<std::size_t>({4684}));
    limits.max_rows = 0;

    // A row wider than the default is still a row to a statement, and the
    // parameter limit still bounds a statement where it is the lower.
    limits.columns = 5000;
    CHECK_EQ(detail::bulk_rows_per_statement(limits), std::size_t{1});
    limits.columns        = 3;
    limits.max_parameters = 999;
    CHECK_EQ(detail::bulk_rows_per_statement(limits), std::size_t{333});

    // No default, as on SQLite: as many as the parameters allow.
    limits.columns            = 11;
    limits.max_parameters     = 32766;
    limits.default_parameters = 0;
    CHECK_EQ(detail::bulk_rows_per_statement(limits), std::size_t{2978});
}

TEST(core, the_statement_cache_options_take_the_partial_bound_last) {
    // Sixteen unless set, under the name the rule has had.
    const driver::StatementCacheOptions defaults;
    CHECK_EQ(defaults.max_statements, std::size_t{0});
    CHECK_EQ(defaults.max_partial_bulk_statements, std::size_t{16});
    CHECK_EQ(detail::bulk_kept_shorts, std::size_t{16});

    // Added at the end, so what initialised the two fields before it still
    // does, by position and by name.
    const driver::StatementCacheOptions by_position{64, std::chrono::seconds(10)};
    CHECK_EQ(by_position.max_statements, std::size_t{64});
    CHECK(by_position.max_idle == std::chrono::seconds(10));
    CHECK_EQ(by_position.max_partial_bulk_statements, std::size_t{16});

    const driver::StatementCacheOptions by_name{.max_statements = 256,
                                                .max_partial_bulk_statements = 128};
    CHECK_EQ(by_name.max_statements, std::size_t{256});
    CHECK(by_name.max_idle == std::chrono::seconds(300));
    CHECK_EQ(by_name.max_partial_bulk_statements, std::size_t{128});
}

TEST(core, a_bulk_statement_is_cut_to_the_packet) {
    BulkChunkLimits limits;
    limits.columns        = 2;
    limits.max_parameters = 65535;
    limits.fixed_bytes    = 100;
    limits.row_text_bytes = 8;
    limits.table          = "t";

    // Each row: 8 of text, 11 for the number, 1000 + 12 for the string.
    const auto rows     = rows_of(10, 1000);
    const auto row_size = std::size_t{8 + 11 + 1000 + 12};
    CHECK_EQ(detail::bulk_value_bytes(rows[0][1]), std::size_t{1012});

    // Room for three rows and not four.
    limits.packet_budget = 100 + 3 * row_size + row_size / 2;
    CHECK(detail::plan_bulk_chunks(rows, limits) == std::vector<std::size_t>({3, 3, 3, 1}));

    // Exactly four.
    limits.packet_budget = 100 + 4 * row_size;
    CHECK(detail::plan_bulk_chunks(rows, limits) == std::vector<std::size_t>({4, 4, 2}));

    // The packet and the row bound together: whichever is less.
    limits.max_rows = 2;
    CHECK(detail::plan_bulk_chunks(rows, limits) == std::vector<std::size_t>({2, 2, 2, 2, 2}));

    // No packet, no cut but the others.
    limits.max_rows      = 0;
    limits.packet_budget = 0;
    CHECK(detail::plan_bulk_chunks(rows, limits) == std::vector<std::size_t>({10}));
}

TEST(core, a_row_too_large_for_any_statement_is_refused_naming_it) {
    BulkChunkLimits limits;
    limits.columns        = 2;
    limits.max_parameters = 65535;
    limits.fixed_bytes    = 100;
    limits.row_text_bytes = 8;
    limits.table          = "t";
    limits.packet_budget  = 5000;

    auto rows = rows_of(5, 1000);
    rows[3][1] = Value(std::string(6000, 'x'));

    std::string message;
    try {
        (void)detail::plan_bulk_chunks(rows, limits);
    } catch (const query_build_error& e) {
        message = e.what();
    }
    CHECK(message.find("row 3 of the write to 't'") != std::string::npos);
    CHECK(message.find("max_allowed_packet") != std::string::npos);
}

TEST(core, a_value_is_counted_at_its_full_width) {
    CHECK_EQ(detail::bulk_value_bytes(Value()), std::size_t{3});
    // Bound as a BIGINT, so eight bytes like any number.
    CHECK_EQ(detail::bulk_value_bytes(Value(true)), std::size_t{11});
    CHECK_EQ(detail::bulk_value_bytes(Value(std::int64_t{1})), std::size_t{11});
    CHECK_EQ(detail::bulk_value_bytes(Value(std::uint64_t{1})), std::size_t{11});
    CHECK_EQ(detail::bulk_value_bytes(Value(1.5)), std::size_t{11});
    CHECK_EQ(detail::bulk_value_bytes(Value(std::string(""))), std::size_t{12});
    // Bytes, not characters: four of them for one emoji.
    CHECK_EQ(detail::bulk_value_bytes(Value(std::string("\xF0\x9F\x98\x80"))),
             std::size_t{16});
    CHECK_EQ(detail::bulk_value_bytes(Value(Blob(100))), std::size_t{112});
}
