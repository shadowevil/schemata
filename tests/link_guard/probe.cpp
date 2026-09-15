// Links both MySQL-family archives on purpose, and must not link.
//
// Built only by the `link_guard` test, which passes when the linker reports
// the duplicate symbol mysql_driver.cpp defines in both flavours. Taking the
// address of each factory is what pulls both driver objects in, as any
// program that used both would.

#include <schemata/mariadb.h>
#include <schemata/mysql.h>

int main() {
    const auto* const mysql_factory   = &schemata::mysql;
    const auto* const mariadb_factory = &schemata::mariadb;
    return (mysql_factory != nullptr && mariadb_factory != nullptr) ? 0 : 1;
}
