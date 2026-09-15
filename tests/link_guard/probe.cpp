// Links both MySQL-family archives on purpose, and must not link.
//
// Built only by the `link_guard` test, which passes when the linker reports
// the duplicate symbol mysql_driver.cpp defines in both flavours. Taking the
// address of each factory is what pulls both driver objects in, as any
// program that used both would.
//
// The addresses go through a volatile store, which the compiler has to
// perform. Merely comparing them against nullptr is not enough: a function's
// address is never null, an optimiser knows it, and folding the comparison
// away takes the references with it -- then neither driver object is pulled
// from its archive, nothing collides, and the probe links. That is what it
// did in Release, where the guard read as broken and was not.

#include <schemata/mariadb.h>
#include <schemata/mysql.h>

int main() {
    auto* volatile mysql_factory   = &schemata::mysql;
    auto* volatile mariadb_factory = &schemata::mariadb;
    return (mysql_factory != nullptr && mariadb_factory != nullptr) ? 0 : 1;
}
