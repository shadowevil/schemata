#include <schemata/query/query.h>

#include <span>
#include <string_view>

namespace schemata {

void bind_params(driver::Statement& stmt, const std::vector<Value>& params) {
    for (std::size_t i = 0; i < params.size(); ++i) {
        const auto  index = static_cast<int>(i);
        const Value& value = params[i];

        // Null first, and not through kind(): a null Value reports itself as
        // text, since it carries no type of its own. Switching on kind()
        // alone would bind an empty string for every NULL.
        if (value.is_null()) {
            stmt.bind_null(index);
            continue;
        }

        switch (value.kind()) {
            case ColumnType::boolean:
                stmt.bind(index, value.as_bool());
                break;
            case ColumnType::real:
                stmt.bind(index, value.as_real());
                break;
            case ColumnType::blob:
                stmt.bind(index, std::span<const std::byte>{value.as_blob()});
                break;
            case ColumnType::text:
                stmt.bind(index, std::string_view{value.as_text()});
                break;
            default:
                // int32, int64, timestamp and date all reach the driver as
                // one of the five alternatives above; only int64 lands here.
                stmt.bind(index, value.as_int64());
                break;
        }
    }
}

} // namespace schemata
