#include <schemata/model/model.h>

#include <algorithm>
#include <format>
#include <set>

#include <schemata/core/identifier.h>
#include <schemata/sql/ddl.h>

namespace schemata {
namespace {

/// FNV-1a, 64-bit.
///
/// Chosen for being short, dependency-free and stable across platforms and
/// runs. This is a change detector, not a security primitive: it decides
/// whether to skip reading the live schema, and a collision costs a
/// needless skip rather than a wrong migration -- the differ still runs
/// whenever the hash differs.
constexpr std::uint64_t fnv_offset = 1469598103934665603ULL;
constexpr std::uint64_t fnv_prime  = 1099511628211ULL;

void hash_into(std::uint64_t& h, std::string_view text) {
    for (const char c : text) {
        h ^= static_cast<unsigned char>(c);
        h *= fnv_prime;
    }
    // A separator, so that {"ab","c"} and {"a","bc"} do not collide.
    h ^= 0xFFu;
    h *= fnv_prime;
}

} // namespace

// ---------------------------------------------------------------------------
// Table
// ---------------------------------------------------------------------------

const Column* Table::find_column(std::string_view wanted) const {
    const auto it = std::find_if(columns.begin(), columns.end(),
                                 [&](const Column& c) { return c.name == wanted; });
    return it == columns.end() ? nullptr : &*it;
}

const Navigation* Table::find_navigation(const MemberKey& key) const {
    const auto it = std::find_if(navigations.begin(), navigations.end(),
                                 [&](const Navigation& n) { return n.member == key; });
    return it == navigations.end() ? nullptr : &*it;
}

const Column* Table::find_member(const MemberKey& key) const {
    const auto it = std::find_if(columns.begin(), columns.end(),
                                 [&](const Column& c) { return c.member == key; });
    return it == columns.end() ? nullptr : &*it;
}

std::vector<const Column*> Table::key_columns() const {
    std::vector<const Column*> keys;
    for (const auto& c : columns) {
        if (c.primary_key) {
            keys.push_back(&c);
        }
    }
    return keys;
}

// ---------------------------------------------------------------------------
// Model
// ---------------------------------------------------------------------------

const Table* Model::find(std::type_index entity) const {
    const auto it = std::find_if(tables_.begin(), tables_.end(),
                                 [&](const Table& t) { return t.entity == entity; });
    return it == tables_.end() ? nullptr : &*it;
}

const Table* Model::find_table(std::string_view wanted) const {
    const auto it = std::find_if(tables_.begin(), tables_.end(),
                                 [&](const Table& t) { return t.name == wanted; });
    return it == tables_.end() ? nullptr : &*it;
}

void Model::resolve_references() {
    for (auto& table : tables_) {
        for (auto& fk : table.foreign_keys) {
            if (!fk.referenced_table.empty()) {
                continue;  // already resolved
            }
            const Table* target = find(fk.referenced_entity);
            if (target == nullptr) {
                continue;  // may be registered later; validate() reports it if not
            }

            fk.referenced_table = target->name;
            for (const Column* key : target->key_columns()) {
                fk.referenced_columns.push_back(key->name);
            }

            if (fk.name.empty()) {
                fk.name = std::format("FK_{}_{}_{}", table.name, target->name,
                                      fk.columns.empty() ? "" : fk.columns.front());
            }
        }
    }
}

std::string Model::fingerprint() const {
    // Tables are hashed in name order rather than declaration order: the
    // order entities were registered in is not a property of the schema.
    std::vector<const Table*> ordered;
    ordered.reserve(tables_.size());
    for (const auto& t : tables_) {
        ordered.push_back(&t);
    }
    std::sort(ordered.begin(), ordered.end(),
              [](const Table* a, const Table* b) { return a->name < b->name; });

    std::uint64_t h = fnv_offset;

    for (const Table* table : ordered) {
        hash_into(h, "T");
        hash_into(h, table->name);

        // Columns keep declaration order, because that is the order they are
        // created in and is visible in the database.
        for (const auto& c : table->columns) {
            hash_into(h, "C");
            hash_into(h, c.name);
            hash_into(h, to_string(c.type));
            hash_into(h, c.nullable ? "null" : "notnull");
            hash_into(h, c.primary_key ? "pk" : "");
            hash_into(h, c.identity ? "id" : "");
            hash_into(h, c.unique ? "uq" : "");
            hash_into(h, c.max_length ? std::to_string(*c.max_length) : "");
            hash_into(h, c.default_sql.value_or(""));
        }

        // Indexes and foreign keys are hashed in name order: unlike columns,
        // the order they were declared in has no meaning.
        std::vector<const Index*> indexes;
        for (const auto& i : table->indexes) {
            indexes.push_back(&i);
        }
        std::sort(indexes.begin(), indexes.end(),
                  [](const Index* a, const Index* b) { return a->name < b->name; });
        for (const Index* i : indexes) {
            hash_into(h, "I");
            hash_into(h, i->name);
            hash_into(h, i->unique ? "uq" : "");
            for (const auto& c : i->columns) {
                hash_into(h, c);
            }
        }

        std::vector<const ForeignKey*> keys;
        for (const auto& f : table->foreign_keys) {
            keys.push_back(&f);
        }
        std::sort(keys.begin(), keys.end(),
                  [](const ForeignKey* a, const ForeignKey* b) { return a->name < b->name; });
        for (const ForeignKey* f : keys) {
            hash_into(h, "F");
            hash_into(h, f->name);
            for (const auto& c : f->columns) {
                hash_into(h, c);
            }
            hash_into(h, f->referenced_table);
            for (const auto& c : f->referenced_columns) {
                hash_into(h, c);
            }
            hash_into(h, to_sql(f->on_delete));
            hash_into(h, to_sql(f->on_update));
        }
    }

    return std::format("{:016x}", h);
}

std::vector<std::string> Model::validate(Dialect dialect) const {
    std::vector<std::string> problems;

    std::set<std::string> seen_tables;

    // SQLite keeps indexes in a database-wide namespace, so two tables
    // cannot share an index name there even though MySQL allows it. The
    // generated names (IX_<table>_<column>, UX_<table>_<column>) carry the
    // table already, so this only catches a hand-written collision -- or one
    // produced by declaring properties before e.table(), which leaves the
    // table name empty in the generated name.
    std::set<std::string> seen_indexes;

    for (const auto& table : tables_) {
        if (const auto bad = identifier_problem(table.name, dialect)) {
            problems.push_back(std::format("table '{}': {}", table.name, *bad));
        }
        if (!seen_tables.insert(table.name).second) {
            problems.push_back(std::format("table '{}' is mapped more than once", table.name));
        }

        if (table.columns.empty()) {
            problems.push_back(std::format("table '{}' has no columns", table.name));
        }

        std::set<std::string> seen_columns;
        int                   identity_count = 0;

        for (const auto& c : table.columns) {
            if (const auto bad = identifier_problem(c.name, dialect)) {
                problems.push_back(std::format("{}.{}: {}", table.name, c.name, *bad));
            }
            if (!seen_columns.insert(c.name).second) {
                problems.push_back(
                    std::format("{}.{} is declared more than once", table.name, c.name));
            }

            if (c.identity) {
                ++identity_count;
                if (!c.primary_key) {
                    problems.push_back(std::format(
                        "{}.{} is an identity column but not part of the primary key",
                        table.name, c.name));
                }
                if (c.type != ColumnType::int32 && c.type != ColumnType::int64) {
                    problems.push_back(std::format(
                        "{}.{} is an identity column but its type is {}; "
                        "only integers can be generated",
                        table.name, c.name, to_string(c.type)));
                }
            }

            if (c.primary_key && c.nullable) {
                // Both engines force a primary key column to NOT NULL
                // whatever the DDL asked for, so the model and the live
                // schema can never agree and every run reports drift. The
                // fix is in the entity: drop the std::optional.
                problems.push_back(std::format(
                    "{}.{} is part of the primary key but is declared nullable; "
                    "a key column cannot be std::optional",
                    table.name, c.name));
            }

            if (c.unique) {
                // The index backing a unique column is named at emit time,
                // so its name never passes through the checks below.
                const auto implied = implicit_unique_index_name(table.name, c.name);
                if (const auto bad = identifier_problem(implied, dialect)) {
                    problems.push_back(std::format(
                        "{}.{} is unique, and the index name that implies ('{}') {}",
                        table.name, c.name, implied, *bad));
                }
            }

            if (c.max_length && *c.max_length <= 0) {
                problems.push_back(std::format("{}.{}: max_length must be positive",
                                               table.name, c.name));
            }
            if (c.max_length && c.type != ColumnType::text) {
                problems.push_back(std::format(
                    "{}.{}: max_length applies to text columns, but the type is {}",
                    table.name, c.name, to_string(c.type)));
            }
        }

        // Both engines allow at most one generated column per table.
        if (identity_count > 1) {
            problems.push_back(std::format(
                "table '{}' declares {} identity columns; at most one is supported",
                table.name, identity_count));
        }

        if (dialect == Dialect::sqlite && identity_count == 1 &&
            table.key_columns().size() > 1) {
            // SQLite spells a generated key as INTEGER PRIMARY KEY
            // AUTOINCREMENT on the column itself, which only exists for a
            // single-column key. With a composite key the keyword is simply
            // dropped, the column reads back as not generated, and the
            // resulting diff asks for a table rebuild that SQLite cannot do.
            problems.push_back(std::format(
                "table '{}' has an identity column inside a composite primary key, "
                "which SQLite cannot express",
                table.name));
        }

        if (table.key_columns().empty()) {
            problems.push_back(std::format(
                "table '{}' has no primary key; rows could not be updated or deleted "
                "by identity",
                table.name));
        }

        for (const auto& index : table.indexes) {
            if (const auto bad = identifier_problem(index.name, dialect)) {
                problems.push_back(std::format("index '{}': {}", index.name, *bad));
            }
            if (!seen_indexes.insert(index.name).second) {
                problems.push_back(std::format(
                    "index '{}' on '{}' shares its name with another index; "
                    "SQLite keeps index names unique across the database",
                    index.name, table.name));
            }
            if (index.columns.empty()) {
                problems.push_back(std::format("index '{}' names no columns", index.name));
            }
            for (const auto& column : index.columns) {
                if (table.find_column(column) == nullptr) {
                    problems.push_back(std::format(
                        "index '{}' names column '{}', which {} does not have",
                        index.name, column, table.name));
                }
            }
        }

        for (const auto& fk : table.foreign_keys) {
            if (fk.referenced_table.empty()) {
                problems.push_back(std::format(
                    "table '{}' has a foreign key on '{}' whose target entity is not "
                    "registered; add it to the model",
                    table.name, fk.columns.empty() ? "?" : fk.columns.front()));
                continue;
            }
            if (const auto bad = identifier_problem(fk.name, dialect)) {
                problems.push_back(std::format("foreign key '{}': {}", fk.name, *bad));
            }
            if (fk.columns.size() != fk.referenced_columns.size()) {
                problems.push_back(std::format(
                    "foreign key '{}' has {} column(s) but references {}; "
                    "the referenced table's primary key does not match",
                    fk.name, fk.columns.size(), fk.referenced_columns.size()));
            }
            if (fk.referenced_columns.empty()) {
                problems.push_back(std::format(
                    "foreign key '{}' references '{}', which has no primary key",
                    fk.name, fk.referenced_table));
            }

            if (is_mysql_family(dialect) &&
                (fk.on_delete == ReferentialAction::set_default ||
                 fk.on_update == ReferentialAction::set_default)) {
                // InnoDB parses SET DEFAULT and then rejects it, so the
                // CREATE TABLE fails outright. It is legal on SQLite.
                problems.push_back(std::format(
                    "foreign key '{}' asks for SET DEFAULT, which InnoDB does not "
                    "support",
                    fk.name));
            }

            // SET NULL against a non-nullable column fails at write time, not
            // at migration time, which makes it worth catching here.
            if (fk.on_delete == ReferentialAction::set_null ||
                fk.on_update == ReferentialAction::set_null) {
                for (const auto& name : fk.columns) {
                    const Column* c = table.find_column(name);
                    if (c != nullptr && !c->nullable) {
                        problems.push_back(std::format(
                            "foreign key '{}' uses SET NULL but {}.{} is not nullable; "
                            "declare the member as std::optional",
                            fk.name, table.name, name));
                    }
                }
            }
        }
    }

    return problems;
}

} // namespace schemata
