#include <schemata/query/materialise.h>

#include <format>

#include <schemata/core/error.h>

namespace schemata {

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

        case ColumnType::int32:
        case ColumnType::int64:
            return Value{row.get_int64(index)};

        case ColumnType::real:
            return Value{row.get_double(index)};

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

} // namespace schemata
