#pragma once

#include <string_view>

#include <schemata/driver/driver.h>
#include <schemata/sql/dialect.h>

namespace schemata::detail {

/// `STRICT` for the library's own two tables, where this engine has it.
///
/// The meta table and the migration history are Schemata's, so they are held
/// to what Schemata asks of anyone else's: every column of both is already a
/// storage class, and nothing but this library writes to either. A database
/// whose tables are all STRICT bar these two is a question somebody has to
/// answer, and the pilot's changelog had to.
///
/// New tables only. Both are created with `CREATE TABLE IF NOT EXISTS`, which
/// leaves one an older release wrote exactly as it is -- loose, and correct,
/// since the values in it were written by this library either way.
[[nodiscard]] inline std::string_view sqlite_strict_suffix(driver::Connection& c) {
    if (is_mysql_family(c.dialect())) {
        return {};
    }
    const auto version = parse_server_version(c.server_version());
    return !version.known() || version >= ServerVersion{3, 37, 0} ? " STRICT" : "";
}

} // namespace schemata::detail
