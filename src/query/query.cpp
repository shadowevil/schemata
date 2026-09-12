#include <schemata/query/query.h>

#include <algorithm>
#include <cstddef>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>

#include <schemata/core/identifier.h>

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

// ---------------------------------------------------------------------------
// include()
// ---------------------------------------------------------------------------

namespace {

/// How many keys go into one `IN` list.
///
/// Bounded because every engine has a ceiling on placeholders per statement
/// -- SQLITE_MAX_VARIABLE_NUMBER, and max_prepared_stmt_count on the MySQL
/// family -- and because a list in the tens of thousands stops the planner
/// using the index it was meant to use. Chunking costs one round trip per
/// 500 distinct parents, which is still a constant next to a query per row.
constexpr std::size_t in_list_chunk = 500;

/// A stable string for grouping rows by key value.
///
/// Values compare by alternative and content but are not hashable, and a
/// linear scan would make loading a navigation quadratic in the number of
/// parents. The prefix keeps the integer 1 from colliding with the text "1".
std::string group_key(const Value& value) {
    switch (value.storage().index()) {
        case 1:
            return value.as_bool() ? "i1" : "i0";
        case 2:
            return "i" + std::to_string(value.as_int64());
        case 3:
            return "d" + std::to_string(value.as_real());
        case 4:
            return "t" + value.as_text();
        case 5: {
            const Blob& bytes = value.as_blob();
            return "b" + std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        }
        default:
            return "n";
    }
}

/// The column on the principal side that a foreign key points at.
///
/// Read from the declared foreign key when there is one, so a key that
/// references a unique column rather than the primary key still lines up.
/// Falls back to the principal's single primary key column, which is what a
/// navigation declared without a matching `belongs_to` has to mean.
const Column* referenced_column(const Table& dependent, const Table& principal,
                                const Column& foreign_key) {
    for (const ForeignKey& fk : dependent.foreign_keys) {
        if (fk.columns.size() == 1 && fk.columns.front() == foreign_key.name &&
            fk.referenced_table == principal.name && fk.referenced_columns.size() == 1) {
            return principal.find_column(fk.referenced_columns.front());
        }
    }

    const auto keys = principal.key_columns();
    return keys.size() == 1 ? keys.front() : nullptr;
}

void load_one(driver::Connection& connection, const Model& model, const Table& table,
              const Navigation& nav, const std::vector<void*>& entities) {
    const Table* target = model.find(nav.target);
    if (target == nullptr) {
        throw query_build_error(std::format(
            "schemata: include('{}') on '{}' needs the related entity registered in the "
            "model; call add<T>() for it",
            nav.name, table.name));
    }

    // A collection hangs off the principal and its key lives on the target;
    // a reference is the other way round. Everything below is written once in
    // terms of the two sides rather than twice in terms of the two cases.
    const Table& dependent = nav.collection ? *target : table;
    const Table& principal = nav.collection ? table : *target;

    const Column* foreign_key = dependent.find_member(nav.foreign_key);
    if (foreign_key == nullptr) {
        throw query_build_error(std::format(
            "schemata: the foreign key behind navigation '{}' on '{}' is not mapped as a "
            "column of '{}'",
            nav.name, table.name, dependent.name));
    }

    const Column* referenced = referenced_column(dependent, principal, *foreign_key);
    if (referenced == nullptr) {
        throw query_build_error(std::format(
            "schemata: navigation '{}' on '{}' cannot be loaded: '{}' has no single-column "
            "key for '{}.{}' to match against",
            nav.name, table.name, principal.name, dependent.name, foreign_key->name));
    }

    // `local` is read off the entities already in hand; `remote` is what the
    // second query filters on, and always belongs to the target table.
    const Column& local  = nav.collection ? *referenced : *foreign_key;
    const Column& remote = nav.collection ? *foreign_key : *referenced;

    // Clearing as we go means including twice replaces rather than appends,
    // and that an entity with no related rows ends up empty rather than
    // keeping whatever it was constructed with.
    std::unordered_map<std::string, std::vector<void*>> by_key;
    std::vector<Value>                                  wanted;
    for (void* entity : entities) {
        nav.clear(entity);

        const Value key = local.get(entity);
        if (key.is_null()) {
            continue;  // an absent foreign key points at nothing
        }

        const auto [slot, inserted] = by_key.try_emplace(group_key(key));
        if (inserted) {
            wanted.push_back(key);
        }
        slot->second.push_back(entity);
    }
    if (wanted.empty()) {
        return;
    }

    const Dialect     dialect       = connection.dialect();
    const std::string quoted_target = quote_identifier(target->name, dialect);

    std::string columns;
    std::size_t remote_index = 0;
    for (std::size_t i = 0; i < target->columns.size(); ++i) {
        if (i != 0) {
            columns += ", ";
        }
        columns += quoted_target + "." + quote_identifier(target->columns[i].name, dialect);
        if (&target->columns[i] == &remote) {
            // Its position in the select list, so each related row can be
            // handed back to the entities that asked for it without a second
            // lookup by name.
            remote_index = i;
        }
    }

    // Related rows come back in key order rather than whatever the engine
    // finds convenient, so a collection holds the same rows in the same order
    // on every engine and a test can say what it expects.
    std::string order;
    if (const auto target_keys = target->key_columns(); target_keys.size() == 1) {
        order = " ORDER BY " + quoted_target + "." +
                quote_identifier(target_keys.front()->name, dialect);
    }

    const std::string prefix = "SELECT " + columns + " FROM " + quoted_target + " WHERE " +
                               quoted_target + "." + quote_identifier(remote.name, dialect) +
                               " IN (";

    for (std::size_t start = 0; start < wanted.size(); start += in_list_chunk) {
        const auto first = static_cast<std::ptrdiff_t>(start);
        const auto count =
            static_cast<std::ptrdiff_t>(std::min(in_list_chunk, wanted.size() - start));

        std::string sql = prefix;
        for (std::ptrdiff_t i = 0; i < count; ++i) {
            sql += i == 0 ? "?" : ", ?";
        }
        sql += ")";
        sql += order;

        // Named rather than a temporary: the MySQL driver keeps pointers into
        // what it is handed until the statement executes.
        const std::vector<Value> chunk(wanted.begin() + first, wanted.begin() + first + count);

        auto stmt = connection.prepare(sql);
        bind_params(*stmt, chunk);

        while (stmt->step()) {
            const Value key = read_column(*stmt, static_cast<int>(remote_index), remote.type);
            if (key.is_null()) {
                continue;
            }
            const auto slot = by_key.find(group_key(key));
            if (slot == by_key.end()) {
                continue;  // the engine matched something nobody asked for
            }
            for (void* entity : slot->second) {
                nav.attach(entity, *target, *stmt);
            }
        }
    }
}

} // namespace

void load_included(driver::Connection& connection, const Model& model, const Table& table,
                   const std::vector<MemberKey>& includes,
                   const std::vector<void*>&     entities) {
    for (const MemberKey& key : includes) {
        const Navigation* nav = table.find_navigation(key);
        if (nav == nullptr) {
            throw query_build_error(std::format(
                "schemata: include() names a member of '{}' that describe() does not declare "
                "as a navigation",
                table.name));
        }
        if (!nav->clear || !nav->attach) {
            throw query_build_error(std::format(
                "schemata: navigation '{}' on '{}' has no accessors and cannot be loaded",
                nav->name, table.name));
        }
        load_one(connection, model, table, *nav, entities);
    }
}

} // namespace schemata
