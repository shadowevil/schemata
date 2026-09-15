// The writer: lays the upgrade fixture down with an older Schemata.
//
// Built against one baseline commit by writer/CMakeLists.txt and run by
// sch_tests_upgrade, which owns the database and hands its path or name in.
// Nothing here creates or drops a database.
//
//     writer_sqlite_<commit>   <database file>
//     writer_mysql_<commit>    <scratch database name>
//     writer_mariadb_<commit>  <scratch database name>

#include "fixture.h"

#include <cstdio>
#include <cstdlib>
#include <exception>
#include <memory>
#include <stdexcept>
#include <string>

#include <schemata/schema/manage.h>

#if defined(SCH_UPGRADE_WRITER_SQLITE)
#include <schemata/sqlite.h>
#elif defined(SCH_UPGRADE_WRITER_MYSQL)
#include <schemata/mysql.h>
#elif defined(SCH_UPGRADE_WRITER_MARIADB)
#include <schemata/mariadb.h>
#else
#error "writer.cpp is built with one SCH_UPGRADE_WRITER_<ENGINE> defined"
#endif

namespace {

#if defined(SCH_UPGRADE_WRITER_SQLITE)

std::unique_ptr<schemata::driver::Connection> open(const std::string& path) {
    return schemata::sqlite(path);
}

#else

std::string env_or(const std::string& name, const std::string& fallback) {
    const char* value = std::getenv(name.c_str());
    return value == nullptr || *value == '\0' ? fallback : std::string(value);
}

std::unique_ptr<schemata::driver::Connection> open(const std::string& database) {
    // The same rule the test suite's own scratch databases keep: nothing that
    // does not carry the prefix is ever touched.
    if (database.rfind("schemata_test_", 0) != 0) {
        throw std::runtime_error("refusing '" + database + "', which is not a scratch database");
    }
#if defined(SCH_UPGRADE_WRITER_MYSQL)
    const std::string prefix = "SCHEMATA_TEST_MYSQL_";
    const std::string port   = "3306";
#else
    const std::string prefix = "SCHEMATA_TEST_MARIADB_";
    const std::string port   = "3307";
#endif
    schemata::MySqlOptions options;
    options.host     = env_or(prefix + "HOST", "localhost");
    options.port     = static_cast<std::uint16_t>(std::stoi(env_or(prefix + "PORT", port)));
    options.user     = env_or(prefix + "USER", "");
    options.password = env_or(prefix + "PASSWORD", "");
    options.database = database;
#if defined(SCH_UPGRADE_WRITER_MYSQL)
    return schemata::mysql(options);
#else
    return schemata::mariadb(options);
#endif
}

#endif

/// The console here takes ASCII only, and an engine message can carry more.
std::string ascii(std::string text) {
    for (auto& ch : text) {
        if (static_cast<unsigned char>(ch) >= 0x80) {
            ch = '?';
        }
    }
    return text;
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::printf("usage: writer <database>\n");
        return 2;
    }
    try {
        auto db = open(argv[1]);
        (void)schemata::ensure_schema(*db, sch_upgrade::model());
        sch_upgrade::seed(*db);
        (void)schemata::migrate(*db, sch_upgrade::migrations());
        return 0;
    } catch (const std::exception& e) {
        std::printf("writer: %s\n", ascii(e.what()).c_str());
        return 1;
    }
}
