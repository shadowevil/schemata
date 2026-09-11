#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace schemata {

/// A UTC instant with microsecond resolution.
///
/// Microseconds rather than the `system_clock` default because that is what
/// the storage can actually hold: `DATETIME(6)` is the finest MySQL offers,
/// and pretending to nanoseconds would silently truncate on every write.
///
/// One of only two aliases in the public surface. Both exist because the
/// underlying spellings are unreasonable to type, not because Schemata
/// wants types of its own.
using timestamp = std::chrono::sys_time<std::chrono::microseconds>;

/// A calendar date with no time and no zone.
using date = std::chrono::year_month_day;

/// Binary data. `std::byte` rather than `char` so that binary and text can
/// never be confused at the boundary.
using Blob = std::vector<std::byte>;

/// The storage classes a column can have, independent of engine.
///
/// This is the pivot of the type system: C++ types map to a ColumnType, and
/// each dialect renders a ColumnType as its own SQL. Neither side knows
/// about the other.
enum class ColumnType {
    boolean,
    int32,
    int64,
    real,
    text,
    blob,
    timestamp,
    date,
};

[[nodiscard]] constexpr std::string_view to_string(ColumnType t) noexcept {
    switch (t) {
        case ColumnType::boolean:   return "boolean";
        case ColumnType::int32:     return "int32";
        case ColumnType::int64:     return "int64";
        case ColumnType::real:      return "real";
        case ColumnType::text:      return "text";
        case ColumnType::blob:      return "blob";
        case ColumnType::timestamp: return "timestamp";
        case ColumnType::date:      return "date";
    }
    return "unknown";
}

/// What a foreign key does when the referenced row goes away.
enum class ReferentialAction {
    no_action,
    restrict_,
    cascade,
    set_null,
    set_default,
};

[[nodiscard]] constexpr std::string_view to_sql(ReferentialAction a) noexcept {
    switch (a) {
        case ReferentialAction::no_action:   return "NO ACTION";
        case ReferentialAction::restrict_:   return "RESTRICT";
        case ReferentialAction::cascade:     return "CASCADE";
        case ReferentialAction::set_null:    return "SET NULL";
        case ReferentialAction::set_default: return "SET DEFAULT";
    }
    return "NO ACTION";
}

} // namespace schemata
