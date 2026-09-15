#pragma once

// MySQL backend.
//
// Include this header and link sch_mysql, which links Oracle's MySQL C
// client library. For MariaDB Connector/C, use <schemata/mariadb.h> and
// sch_mariadb instead -- instead, not as well: the two clients export the
// same functions, so the archives cannot share a binary. Either reaches
// either server; the dialect is read from the server, not the archive.

#include <cstdint>
#include <memory>
#include <string>

#include <schemata/driver/driver.h>

namespace schemata {

struct MySqlOptions {
    std::string   host     = "localhost";
    std::uint16_t port     = 3306;
    std::string   user;
    std::string   password;
    std::string   database;

    /// Connection character set.
    ///
    /// utf8mb4 rather than utf8: MySQL's "utf8" is a three-byte subset that
    /// cannot represent anything outside the basic multilingual plane, so
    /// emoji and a good deal of CJK silently fail to round-trip.
    std::string charset = "utf8mb4";

    /// Unix domain socket path, used instead of TCP when non-empty.
    std::string socket;
};

[[nodiscard]] std::unique_ptr<driver::Connection> mysql(MySqlOptions options);

} // namespace schemata
