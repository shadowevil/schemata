#include <schemata/query/materialise.h>

#include <format>

#include <charconv>
#include <stdexcept>
#include <string>
#include <string_view>

#include <schemata/core/error.h>

namespace schemata {
namespace {

/// Read the digits a DECIMAL column hands back.
///
/// `from_chars` rather than `strtod` or a stream: neither of those can be
/// stopped from following the host program's global C locale, where a comma
/// is the decimal separator -- and `12.34` parsed under one of those locales
/// stops at the point and silently becomes 12. A library has no business
/// depending on what its caller set that to.
[[nodiscard]] double parse_decimal(std::string_view text) {
    double value = 0.0;
    const auto* first = text.data();
    const auto* last  = first + text.size();

    const auto result = std::from_chars(first, last, value);
    if (result.ec != std::errc{}) {
        // The same kind of failure parse_timestamp reports, and the same
        // type: nothing went wrong at the server, the text simply is not what
        // a decimal column is supposed to hand back.
        throw std::invalid_argument(std::format(
            "schemata: '{}' came back from a decimal column and is not a number",
            text));
    }
    return value;
}

} // namespace

Value read_column(const driver::Statement& row, int index, ColumnType type) {
    if (row.is_null(index)) {
        return Value{};
    }

    switch (type) {
        case ColumnType::boolean:
            // Read as an integer rather than through get_bool: both engines
            // store a boolean as a number, and the converter is where the
            // narrowing belongs.
            return Value{row.get_int64(index)};

        case ColumnType::int8:
        case ColumnType::int16:
        case ColumnType::int32:
        case ColumnType::int64:
        case ColumnType::uint8:
        case ColumnType::uint16:
        case ColumnType::uint32:
        case ColumnType::uint64:
            // All of them arrive as a 64-bit integer and the converter
            // narrows. A uint64 above 2^63 is the one value this cannot
            // carry, which is why the drivers refuse to store one rather
            // than letting it come back wrong.
            return Value{row.get_int64(index)};

        case ColumnType::real32:
        case ColumnType::real:
            return Value{row.get_double(index)};

        case ColumnType::decimal:
            // Read as text and converted here rather than fetched as a
            // double. MySQL hands a DECIMAL back as digits precisely so that
            // the client library does not round it on the way, and taking it
            // as a double would throw that away before anything could look at
            // it. `validate()` has already refused any precision a double
            // cannot carry, so this conversion is exact for every DECIMAL a
            // model is allowed to declare.
            return Value{parse_decimal(row.get_string(index))};

        case ColumnType::timestamp:
        case ColumnType::date:
            // Carried as text in the engines' own format, which
            // parse_timestamp and parse_date read back.
            return Value{row.get_string(index)};

        case ColumnType::text:
            return Value{row.get_string(index)};

        case ColumnType::blob:
            return Value{row.get_blob(index)};
    }

    throw query_build_error(
        std::format("schemata: column {} has an unknown type; the model is corrupt", index));
}

void materialise(const Table& table, const driver::Statement& row, void* entity) {
    // Checked once rather than trusted: fed a statement with fewer columns,
    // the SQLite driver's accessors have no bounds check and quietly yield
    // NULL, while the MySQL driver throws std::out_of_range -- an unmapped
    // type outside the D11 hierarchy. Neither is a useful answer.
    if (row.column_count() < static_cast<int>(table.columns.size())) {
        throw query_build_error(std::format(
            "schemata: '{}' has {} mapped column(s) but the result has {}; "
            "the statement does not select what this entity maps",
            table.name, table.columns.size(), row.column_count()));
    }

    for (std::size_t i = 0; i < table.columns.size(); ++i) {
        const Column& column = table.columns[i];
        if (!column.set) {
            // A column with no setter cannot be read back into an entity.
            // describe() always installs one, so reaching this means the
            // table was assembled by something else.
            throw query_build_error(std::format(
                "schemata: column '{}.{}' has no accessor and cannot be materialised",
                table.name, column.name));
        }
        column.set(entity, read_column(row, static_cast<int>(i), column.type));
    }
}

namespace detail {

void materialise_row(const Table& table, const driver::Statement& row, void* entity) {
    materialise(table, row, entity);
}

} // namespace detail

} // namespace schemata
