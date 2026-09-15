#include "upgrade_server.h"

#include <schemata/mariadb.h>

namespace {

const sch_test::ConnectFn connect = [](schemata::MySqlOptions options) {
    return schemata::mariadb(std::move(options));
};

} // namespace

TEST(upgrade_mariadb, a_database_from_every_baseline_is_taken_over) {
    sch_upgrade::take_over_on_server("mariadb", "MARIADB", 3307, connect);
}

TEST(upgrade_mariadb, a_user_without_alter_still_migrates) {
    sch_upgrade::migrate_without_alter("mariadb", "MARIADB", 3307, connect);
}
