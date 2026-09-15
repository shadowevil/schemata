// The client library a MySQL-family suite really runs against.
//
// Compiled into each MySQL-family test executable, against the headers of
// the client that executable's archive was built for. The header states the
// version it belongs to; mysql_get_client_info() answers from whatever
// library the process actually loaded. They agree only when the calls reach
// the client the archive was built against.
//
// They did not, for as long as one executable linked both archives. The two
// import libraries export the same mysql_* functions, the linker bound every
// call to the first it read, and the MariaDB suite ran against Oracle's
// client -- green, and never once exercising MariaDB Connector/C.

#include "harness.h"

#include <cstdlib>
#include <string>

#include <mysql.h>

namespace {

void check_the_loaded_client(const char* user_variable) {
    // The suite's own switch. With no server configured the whole suite is
    // skipped, and one test that needs no server should not turn that into
    // a pass.
    if (std::getenv(user_variable) == nullptr) {
        SKIP("no server configured for this suite");
    }

    // Connector/C answers with its own package version (3.x), not the server
    // version its headers also carry; Oracle's client answers with the
    // version LIBMYSQL_VERSION states. Different enough that neither can be
    // mistaken for the other.
#if defined(MARIADB_PACKAGE_VERSION)
    const std::string built_against = MARIADB_PACKAGE_VERSION;
#else
    const std::string built_against = LIBMYSQL_VERSION;
#endif
    const std::string loaded = mysql_get_client_info();
    if (loaded != built_against) {
        ::sch_test::fail(__FILE__, __LINE__,
                         "the loaded client library reports version " + loaded +
                             ", but this archive was built against " + built_against +
                             ": the mysql_* calls are reaching another client");
    }
}

} // namespace

#if defined(SCH_TEST_CLIENT_MARIADB)
#  if !defined(MARIADB_CLIENT_VERSION_STR)
#    error "The mariadb suite is compiled against headers that are not MariaDB Connector/C's."
#  endif
TEST(mariadb, the_loaded_client_library_is_the_one_the_archive_was_built_for) {
    check_the_loaded_client("SCHEMATA_TEST_MARIADB_USER");
}
#else
#  if defined(MARIADB_CLIENT_VERSION_STR)
#    error "The mysql suite is compiled against MariaDB Connector/C's headers."
#  endif
TEST(mysql, the_loaded_client_library_is_the_one_the_archive_was_built_for) {
    check_the_loaded_client("SCHEMATA_TEST_MYSQL_USER");
}
#endif
