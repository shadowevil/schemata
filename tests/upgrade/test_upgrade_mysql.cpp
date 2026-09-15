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

TEST(upgrade_mysql, a_user_without_alter_still_migrates) {
    sch_upgrade::migrate_without_alter("mysql", "MYSQL", 3306, connect);
}
