#include <schemata/scaffold/emit.h>

#include <algorithm>
#include <format>
#include <set>
#include <string_view>

namespace schemata::scaffold {
namespace {

/// Every C++20 keyword, plus the alternative operator spellings.
///
/// A column called `class` or `operator` is perfectly legal in a database
/// and cannot be a member name, so the set has to be complete rather than
/// the handful one thinks of first.
const std::set<std::string_view>& keywords() {
    static const std::set<std::string_view> all{
        "alignas",   "alignof",  "and",      "and_eq",     "asm",        "auto",
        "bitand",    "bitor",    "bool",     "break",      "case",       "catch",
        "char",      "char8_t",  "char16_t", "char32_t",   "class",      "compl",
        "concept",   "const",    "consteval","constexpr",  "constinit",  "const_cast",
        "continue",  "co_await", "co_return","co_yield",   "decltype",   "default",
        "delete",    "do",       "double",   "dynamic_cast","else",      "enum",
        "explicit",  "export",   "extern",   "false",      "float",      "for",
        "friend",    "goto",     "if",       "inline",     "int",        "long",
        "mutable",   "namespace","new",      "noexcept",   "not",        "not_eq",
        "nullptr",   "operator", "or",       "or_eq",      "private",    "protected",
        "public",    "register", "reinterpret_cast",       "requires",   "return",
        "short",     "signed",   "sizeof",   "static",     "static_assert",
        "static_cast","struct",  "switch",   "template",   "this",       "thread_local",
        "throw",     "true",     "try",      "typedef",    "typeid",     "typename",
        "union",     "unsigned", "using",    "virtual",    "void",       "volatile",
        "wchar_t",   "while",    "xor",      "xor_eq",
    };
    return all;
}

[[nodiscard]] bool is_identifier_char(char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
           c == '_';
}

[[nodiscard]] char lower(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

[[nodiscard]] char upper(char c) noexcept {
    return (c >= 'a' && c <= 'z') ? static_cast<char>(c - 'a' + 'A') : c;
}

[[nodiscard]] bool ends_with(std::string_view text, std::string_view suffix) {
    return text.size() > suffix.size() && text.ends_with(suffix);
}

/// A rough English singular. Documented as rough in the header.
[[nodiscard]] std::string singular(std::string_view name) {
    if (ends_with(name, "ies")) {
        return std::string(name.substr(0, name.size() - 3)) + "y";
    }
    for (const auto suffix : {"sses", "shes", "ches", "xes", "zes"}) {
        if (ends_with(name, suffix)) {
            return std::string(name.substr(0, name.size() - 2));
        }
    }
    // "status" and "address" are not plurals; "ss" never pluralises to "s".
    if (ends_with(name, "ss") || ends_with(name, "us")) {
        return std::string(name);
    }
    if (ends_with(name, "s")) {
        return std::string(name.substr(0, name.size() - 1));
    }
    return std::string(name);
}

/// `blog_posts` -> `BlogPosts`. Separators are dropped.
[[nodiscard]] std::string pascal_case(std::string_view name) {
    std::string out;
    bool        capitalise = true;
    for (const char c : name) {
        if (!is_identifier_char(c) || c == '_') {
            capitalise = true;
            continue;
        }
        out += capitalise ? upper(c) : lower(c);
        capitalise = false;
    }
    return out;
}

/// The struct's members, each value-initialised.
///
/// The braces are not decoration. `std::int64_t id;` leaves the field
/// indeterminate, and so does `schemata::timestamp t;` -- chrono's duration
/// has a defaulted default constructor, so its representation is
/// uninitialised too. An entity is a plain struct a caller declares on the
/// stack, so reading one before assigning it has to be safe.
void append_members(std::string& out, const SnapshotTable& table) {
    for (const auto& column : table.columns) {
        out += std::format("    {} {}{{}};\n", cpp_type(column), identifier(column.name));
    }
}

/// True when a single-column unique index covers this column.
///
/// Uniqueness is not a column property in a live schema: both engines report
/// it as an index, which is also how the DDL emitter writes it. Reading it
/// back the same way is what keeps a scaffolded model from drifting against
/// the database it was scaffolded from.
[[nodiscard]] bool column_is_unique(const SnapshotTable& table, std::string_view column) {
    for (const auto& index : table.indexes) {
        if (index.unique && !index.primary && index.columns.size() == 1 &&
            index.columns.front() == column) {
            return true;
        }
    }
    return false;
}

/// The chained calls that describe one column.
[[nodiscard]] std::string column_options(const SnapshotTable&  table,
                                         const SnapshotColumn& column) {
    std::string out;
    if (column.identity) {
        out += ".identity()";
    }

    // Before max_length, because one_of() decides the type and the length
    // follows from the values rather than from anything declared.
    if (!column.allowed.empty()) {
        std::string values;
        for (const auto& value : column.allowed) {
            if (!values.empty()) {
                values += ", ";
            }
            values += std::format("\"{}\"", value);
        }
        out += std::format(".one_of({{{}}})", values);
    } else if (column.max_length) {
        out += std::format(".max_length({})", *column.max_length);
        if (column.fixed_length) {
            out += ".fixed_length()";
        }
    }

    if (column.type == ColumnType::decimal) {
        // Both parts, always. A bare DECIMAL means (10,0), so emitting only
        // one of them would scaffold a different column from the one read.
        out += std::format(".decimal({}, {})",
                           column.precision.value_or(default_decimal_precision),
                           column.scale.value_or(0));
    } else if (column.type == ColumnType::timestamp && column.precision &&
               *column.precision != default_timestamp_precision) {
        out += std::format(".precision({})", *column.precision);
    }

    if (column.on_update_now) {
        out += ".on_update_now()";
    }

    if (column_is_unique(table, column.name)) {
        out += ".unique()";
    }
    if (column.default_sql) {
        // Emitted as a string literal, so a default containing a quote has
        // to survive the trip. Anything else is passed through verbatim,
        // since a default is schema rather than a value.
        std::string escaped;
        for (const char c : *column.default_sql) {
            if (c == '\\' || c == '"') {
                escaped += '\\';
            }
            escaped += c;
        }
        out += std::format(".default_sql(\"{}\")", escaped);
    }
    return out;
}

[[nodiscard]] std::string action_name(ReferentialAction action) {
    switch (action) {
        case ReferentialAction::cascade:     return "cascade";
        case ReferentialAction::set_null:    return "set_null";
        case ReferentialAction::set_default: return "set_default";
        case ReferentialAction::restrict_:   return "restrict_";
        case ReferentialAction::no_action:   break;
    }
    return "no_action";
}

/// True when this table exists only to join two others.
///
/// The signal is a primary key made of exactly two columns, each of which is
/// a single-column foreign key. That is the shape of a join table and
/// nothing else, so it is worth calling out even though the model layer has
/// no many-to-many declaration to emit for it yet.
[[nodiscard]] bool looks_like_a_join_table(const SnapshotTable& table) {
    std::vector<std::string> key;
    for (const auto& column : table.columns) {
        if (column.primary_key) {
            key.push_back(column.name);
        }
    }
    if (key.size() != 2) {
        return false;
    }
    int covered = 0;
    for (const auto& name : key) {
        for (const auto& fk : table.foreign_keys) {
            if (fk.columns.size() == 1 && fk.columns.front() == name) {
                ++covered;
                break;
            }
        }
    }
    return covered == 2;
}

} // namespace

std::string identifier(std::string_view name) {
    std::string out;
    for (const char c : name) {
        out += is_identifier_char(c) ? c : '_';
    }
    if (out.empty()) {
        return "field_";
    }
    if (out.front() >= '0' && out.front() <= '9') {
        out.insert(out.begin(), '_');
    }
    if (keywords().contains(out)) {
        out += '_';
    }
    return out;
}

std::string entity_name(std::string_view table) {
    auto name = pascal_case(singular(table));
    if (name.empty()) {
        return "Entity";
    }
    if (name.front() >= '0' && name.front() <= '9') {
        name.insert(name.begin(), '_');
    }
    if (keywords().contains(name)) {
        name += '_';
    }
    return name;
}

std::string cpp_type(const SnapshotColumn& column) {
    std::string base;
    switch (column.type) {
        case ColumnType::boolean:   base = "bool"; break;
        case ColumnType::int8:      base = "std::int8_t"; break;
        case ColumnType::int16:     base = "std::int16_t"; break;
        case ColumnType::int32:     base = "std::int32_t"; break;
        case ColumnType::int64:     base = "std::int64_t"; break;
        case ColumnType::uint8:     base = "std::uint8_t"; break;
        case ColumnType::uint16:    base = "std::uint16_t"; break;
        case ColumnType::uint32:    base = "std::uint32_t"; break;
        case ColumnType::uint64:    base = "std::uint64_t"; break;
        case ColumnType::real32:    base = "float"; break;
        case ColumnType::real:      base = "double"; break;
        case ColumnType::decimal:
            // A double, because C++ has no decimal type and the column
            // builder carries the precision separately. `validate()` refuses
            // a precision a double cannot round-trip, so this is exact for
            // every DECIMAL it will accept.
            base = "double";
            break;
        case ColumnType::text:      base = "std::string"; break;
        case ColumnType::blob:      base = "schemata::Blob"; break;
        case ColumnType::timestamp: base = "schemata::timestamp"; break;
        case ColumnType::date:      base = "schemata::date"; break;
    }
    return column.nullable ? std::format("std::optional<{}>", base) : base;
}

std::vector<GeneratedFile> emit(const SchemaSnapshot& snapshot, const Options& options) {
    std::vector<GeneratedFile> files;

    const std::string ns    = options.name_space;
    const std::string open  = ns.empty() ? "" : std::format("namespace {} {{\n\n", ns);
    const std::string close = ns.empty() ? "" : std::format("\n}} // namespace {}\n", ns);

    /// `ns::Name`, or just `Name` at global scope.
    const auto qualified = [&ns](std::string_view name) {
        return ns.empty() ? std::string(name) : std::format("{}::{}", ns, name);
    };

    // -- one header per entity --------------------------------------------

    for (const auto& table : snapshot.tables) {
        const auto name = entity_name(table.name);

        std::string out;
        out += std::format("// Generated by schemata scaffold from table '{}'.\n",
                           table.name);
        out += "// Re-running the scaffold overwrites this file.\n\n";
        out += "#pragma once\n\n";
        out += "#include <cstdint>\n#include <optional>\n#include <string>\n"
               "#include <vector>\n\n";
        out += "#include <schemata/core/types.h>\n\n";
        out += open;

        if (looks_like_a_join_table(table)) {
            out += "/// A join table: its primary key is exactly two foreign keys.\n"
                   "/// Schemata has no many-to-many declaration yet, so this is mapped\n"
                   "/// as an ordinary entity with two relationships.\n";
        }

        out += std::format("struct {} {{\n", name);
        append_members(out, table);

        if (options.custom_hooks) {
            out += std::format("\n    // Hand-written members go in this file; the\n"
                               "    // scaffold never touches it.\n"
                               "#include \"{}.custom.inl\"\n",
                               name);
        }
        out += "};\n";
        out += close;

        files.push_back({std::format("{}.h", name), std::move(out)});
    }

    // -- the context header -----------------------------------------------

    std::string ctx;
    ctx += "// Generated by schemata scaffold.\n";
    ctx += "//\n";
    ctx += "// Every describe() lives here rather than beside its struct, because\n";
    ctx += "// belongs_to<Parent> needs Parent to be a complete type and two entities\n";
    ctx += "// that reference each other cannot both include the other.\n";
    ctx += "//\n";
    ctx += "// Re-running the scaffold overwrites this file.\n\n";
    ctx += "#pragma once\n\n";
    ctx += "#include <schemata/model/entity.h>\n#include <schemata/model/model.h>\n\n";

    for (const auto& table : snapshot.tables) {
        ctx += std::format("#include \"{}.h\"\n", entity_name(table.name));
    }
    ctx += "\n";

    for (const auto& table : snapshot.tables) {
        const auto name = entity_name(table.name);
        const auto full = qualified(name);

        ctx += "template <>\n";
        ctx += std::format("struct schemata::Entity<{}> {{\n", full);
        ctx += std::format("    static void describe(schemata::EntityBuilder<{}>& e) {{\n",
                           full);
        ctx += std::format("        e.table(\"{}\");\n", table.name);

        for (const auto& column : table.columns) {
            const auto member  = identifier(column.name);
            const auto call    = column.primary_key ? "key" : "prop";
            const auto options_text = column_options(table, column);

            // The macro form requires the member name to match the column
            // name exactly. When sanitising changed it, the explicit call is
            // the only correct spelling.
            if (member == column.name) {
                ctx += std::format("        SCH_{}(e, {}){};\n",
                                   column.primary_key ? "KEY" : "PROP", member,
                                   options_text);
            } else {
                ctx += std::format("        e.{}(\"{}\", &{}::{}){};\n", call, column.name,
                                   full, member, options_text);
            }
        }

        // Explicit indexes, skipping the ones that back a constraint and the
        // ones unique() already implies.
        for (const auto& index : table.indexes) {
            if (index.primary || index.constraint_backed) {
                continue;
            }
            if (index.unique && index.columns.size() == 1) {
                continue;  // emitted as .unique() on the column
            }
            ctx += "        e.index({";
            for (std::size_t i = 0; i < index.columns.size(); ++i) {
                ctx += i == 0 ? "\"" : ", \"";
                ctx += index.columns[i];
                ctx += "\"";
            }
            ctx += std::format("}}, {}, \"{}\");\n", index.unique ? "true" : "false",
                               index.name);
        }

        for (const auto& fk : table.foreign_keys) {
            if (fk.columns.size() != 1) {
                ctx += std::format(
                    "        // Composite foreign key '{}' is not expressible yet; "
                    "declare it by hand.\n",
                    fk.name);
                continue;
            }
            const auto parent = qualified(entity_name(fk.referenced_table));
            ctx += std::format("        e.belongs_to<{}>(&{}::{})\n", parent, full,
                               identifier(fk.columns.front()));
            ctx += std::format("            .on_delete(schemata::ReferentialAction::{})\n",
                               action_name(fk.on_delete));
            ctx += std::format("            .on_update(schemata::ReferentialAction::{})\n",
                               action_name(fk.on_update));
            ctx += std::format("            .constraint_name(\"{}\");\n", fk.name);
        }

        ctx += "    }\n};\n\n";
    }

    ctx += std::format("/// Every scaffolded entity, registered.\n"
                       "inline schemata::Model make_{}_model() {{\n"
                       "    schemata::Model m;\n",
                       [&] {
                           std::string lowered;
                           for (const char c : options.context) {
                               lowered += lower(c);
                           }
                           return lowered;
                       }());
    for (const auto& table : snapshot.tables) {
        ctx += std::format("    m.add<{}>();\n", qualified(entity_name(table.name)));
    }
    ctx += "    return m;\n}\n";

    files.push_back({std::format("{}.h", options.context), std::move(ctx)});
    return files;
}

} // namespace schemata::scaffold
