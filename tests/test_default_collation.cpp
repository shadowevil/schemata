// A model's default collation, without a server.
//
// Every table is created DEFAULT CHARSET=utf8mb4 on the MySQL family, and a
// table that names its character set takes that set's default collation, not
// the database's. So a database made COLLATE utf8mb4_0900_bin still got
// utf8mb4_0900_ai_ci tables from ensure_schema(). The model's default is what
// reaches them; the MySQL and MariaDB suites prove it against a server.

#include "harness.h"

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <schemata/core/error.h>
#include <schemata/model/entity.h>
#include <schemata/schema/differ.h>
#include <schemata/schema/snapshot.h>
#include <schemata/sql/ddl.h>

using namespace schemata;

namespace {

struct DcAccount {
    std::int64_t id{};
    std::string  name;
};

} // namespace

template <>
struct schemata::Entity<DcAccount> {
    static void describe(EntityBuilder<DcAccount>& e) {
        e.table("dc_accounts");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, name).max_length(20);
    }
};

namespace {

Model binary_model() {
    Model m;
    m.add<DcAccount>();
    m.collation("bin", Dialect::mysql, "utf8mb4_0900_bin")
        .collation("bin", Dialect::mariadb, "utf8mb4_bin")
        .default_collation("bin");
    return m;
}

std::string create_statement(const Model& m, Dialect dialect) {
    const auto diff = diff_schema(m, SchemaSnapshot{}, dialect);
    for (const auto& op : diff.operations) {
        if (op.kind == OperationKind::create_table) {
            return op.statements.front();
        }
    }
    return {};
}

bool mentions(const std::vector<std::string>& problems, std::string_view text) {
    return std::any_of(problems.begin(), problems.end(), [&](const std::string& p) {
        return p.find(text) != std::string::npos;
    });
}

} // namespace

TEST(core, a_default_collation_reaches_the_tables_a_model_creates) {
    const auto m = binary_model();
    CHECK(m.validate(Dialect::mysql).empty());
    CHECK(m.validate(Dialect::mariadb).empty());
    CHECK(m.validate(Dialect::sqlite).empty());  // no table default there, so no mapping needed

    CHECK(create_statement(m, Dialect::mysql)
              .ends_with("DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_0900_bin"));
    CHECK(create_statement(m, Dialect::mariadb)
              .ends_with("DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_bin"));
    CHECK(create_statement(m, Dialect::sqlite).find("COLLATE") == std::string::npos);

    Model plain;
    plain.add<DcAccount>();
    CHECK(create_statement(plain, Dialect::mysql).ends_with("DEFAULT CHARSET=utf8mb4"));
}

TEST(core, a_default_collation_is_part_of_the_fingerprint_only_when_set) {
    Model plain;
    plain.add<DcAccount>();
    Model mapped;
    mapped.add<DcAccount>();
    mapped.collation("bin", Dialect::mysql, "utf8mb4_0900_bin")
        .collation("bin", Dialect::mariadb, "utf8mb4_bin");

    // The mapping alone moves it, as it always has; the default moves it again.
    CHECK(plain.fingerprint() != mapped.fingerprint());
    CHECK(mapped.fingerprint() != binary_model().fingerprint());
    CHECK(binary_model().fingerprint() == binary_model().fingerprint());
}

TEST(core, a_default_collation_the_servers_cannot_take_is_refused) {
    Model unmapped;
    unmapped.add<DcAccount>();
    unmapped.collation("bin", Dialect::mysql, "utf8mb4_0900_bin").default_collation("bin");
    CHECK(unmapped.validate(Dialect::mysql).empty());
    CHECK(mentions(unmapped.validate(Dialect::mariadb), "not mapped for mariadb"));

    Model latin;
    latin.add<DcAccount>();
    latin.collation("l", Dialect::mysql, "latin1_bin").default_collation("l");
    CHECK(mentions(latin.validate(Dialect::mysql), "not a utf8mb4 collation"));
}
