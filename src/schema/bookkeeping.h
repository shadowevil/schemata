#pragma once

#include <string>
#include <string_view>

#include <schemata/driver/driver.h>
#include <schemata/model/model.h>
#include <schemata/schema/differ.h>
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

/// What `__schemata_meta` records of a model's schema bindings: one
/// `alias=name` a line, in alias order, for every alias its keys name, or
/// empty when no key names another schema. Compared whole by the
/// fingerprint's fast path, so the database is read again when any alias has
/// moved.
///
/// \param folds_names whether the server folds schema names
///        (`lower_case_table_names` non-zero). The names are then recorded
///        with ASCII upper case lowered, as the server stores and compares
///        them, so `World_X` and `world_x` are one binding there and changing
///        one spelling for the other is not a move.
[[nodiscard]] std::string binding_record(const Model& model, const SchemaBindings& bindings,
                                         bool folds_names);

} // namespace schemata::detail
