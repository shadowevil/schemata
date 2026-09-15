#include "upgrade_evolution.h"
#include "upgrade_server.h"

#include <schemata/mysql.h>

namespace {

const sch_test::ConnectFn connect = [](schemata::MySqlOptions options) {
    return schemata::mysql(std::move(options));
};

} // namespace

TEST(upgrade_mysql, a_database_from_every_baseline_is_taken_over) {
    sch_upgrade::take_over_on_server("mysql", "MYSQL", 3306, connect);
}

TEST(upgrade_mysql, a_changed_model_is_applied_to_every_baseline) {
    const auto options = sch_test::server_options("MYSQL", 3306);
    if (!options) {
        SKIP("SCHEMATA_TEST_MYSQL_USER not set");
    }
    for (const auto& baseline : sch_upgrade::baselines()) {
        sch_test::ScratchDatabase scratch(*options, connect);
        sch_upgrade::lay_down("mysql", baseline, scratch.name());
        sch_upgrade::evolve(baseline, [&] { return scratch.connect(); });
    }
}

TEST(upgrade_mysql, a_user_without_alter_still_migrates) {
    sch_upgrade::migrate_without_alter("mysql", "MYSQL", 3306, connect);
}
