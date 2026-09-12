#include <schemata/model/model.h>

#include <algorithm>
#include <format>
#include <set>

#include <schemata/core/hash.h>
#include <schemata/core/identifier.h>
#include <schemata/sql/ddl.h>

namespace schemata {

namespace {

/// InnoDB's ceiling on one index entry, in bytes.
///
/// 3072 for the DYNAMIC row format both servers default to. SQLite has no
/// such limit, and neither does any other part of Schemata.
constexpr int innodb_max_key_bytes = 3072;

/// True when a column renders as one of the large-object types.
///
/// `TEXT`, `BLOB` and their size variants -- the ones MySQL will not give a
/// default and will not index without a prefix length. `VARCHAR(n)` and
/// `VARBINARY(n)` are neither, however long they are, which is why this asks
/// what the column renders as rather than what its ColumnType says.
[[nodiscard]] bool renders_as_lob(const Column& column) {
    if (!column.allowed.empty()) {
        return false;  // an ENUM, whatever its ColumnType
    }
    if (column.type == ColumnType::text) {
        return !column.max_length || *column.max_length > max_varchar_length;
    }
    if (column.type == ColumnType::blob) {
        return !column.max_length || *column.max_length > max_text_length;
    }
    return false;
}

/// What one column costs inside an index entry, at utf8mb4's four bytes a
/// character. Absent when the column cannot be indexed whole at all.
[[nodiscard]] std::optional<int> index_key_bytes(const Column& column) {
    if (!column.allowed.empty()) {
        // An enumeration is stored as its position, not its text: one byte up
        // to 255 values and two beyond. Treating it as the text it renders
        // from would call a perfectly indexable column unindexable.
        return column.allowed.size() <= 255 ? 1 : 2;
    }

    if (is_integer(column.type)) {
        return integer_width(column.type);
    }

    switch (column.type) {
        case ColumnType::boolean:   return 1;
        case ColumnType::real32:    return 4;
        case ColumnType::real:      return 8;
        case ColumnType::decimal:
            // Four decimal digits to nine bytes, plus a partial group.
            // InnoDB's own packing, and the reason a DECIMAL is so much
            // cheaper to index than its digit count suggests.
            return (column.precision.value_or(10) / 9) * 4 +
                   (column.precision.value_or(10) % 9 + 1) / 2 + 1;
        case ColumnType::date:      return 3;
        case ColumnType::timestamp: return 8;  // DATETIME(6)
        case ColumnType::text:
            return column.max_length ? std::optional<int>{*column.max_length * 4}
                                     : std::nullopt;
        case ColumnType::blob:
            return std::nullopt;
        default:
            return std::nullopt;
    }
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

    detail::Fnv1a h;

    for (const Table* table : ordered) {
        h.add("T");
        h.add(table->name);

        // Columns keep declaration order, because that is the order they are
        // created in and is visible in the database.
        for (const auto& c : table->columns) {
            h.add("C");
            h.add(c.name);
            h.add(to_string(c.type));
            h.add(c.nullable ? "null" : "notnull");
            h.add(c.primary_key ? "pk" : "");
            h.add(c.identity ? "id" : "");
            h.add(c.unique ? "uq" : "");
            h.add(c.max_length ? std::to_string(*c.max_length) : "");
            h.add(c.default_sql.value_or(""));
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
            h.add("I");
            h.add(i->name);
            h.add(i->unique ? "uq" : "");
            for (const auto& c : i->columns) {
                h.add(c);
            }
        }

        std::vector<const ForeignKey*> keys;
        for (const auto& f : table->foreign_keys) {
            keys.push_back(&f);
        }
        std::sort(keys.begin(), keys.end(),
                  [](const ForeignKey* a, const ForeignKey* b) { return a->name < b->name; });
        for (const ForeignKey* f : keys) {
            h.add("F");
            h.add(f->name);
            for (const auto& c : f->columns) {
                h.add(c);
            }
            h.add(f->referenced_table);
            for (const auto& c : f->referenced_columns) {
                h.add(c);
            }
            h.add(to_sql(f->on_delete));
            h.add(to_sql(f->on_update));
        }
    }

    return h.hex();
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
                if (!is_integer(c.type)) {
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

            // MySQL cannot give a TEXT or BLOB column a default. Not at any
            // version -- the manual allows one only "written as an
            // expression", and the parenthesised form is not usable here:
            // MySQL records the client connection's character set into it, so
            // information_schema reports the default back as `_cp850'x'` or
            // `_utf8mb4'x'` depending on how the connection was made. The
            // differ would then see a column that never matches its model and
            // propose the same change on every single run.
            //
            // MariaDB stores and returns a plain literal from 10.2.1, which
            // `ensure_schema` checks against the live server -- this rule only
            // covers what is impossible regardless of version.
            // An enumeration renders as ENUM(...) rather than TEXT and can
            // carry a default perfectly well, so `allowed` excuses it from
            // the rule below.
            // `DEFAULT NULL` is the exception: MySQL takes it on a TEXT or
            // BLOB column perfectly happily, because it is not storing a
            // value so much as saying there is none. Only a real default is
            // refused.
            const bool null_default =
                c.default_sql && (*c.default_sql == "NULL" || *c.default_sql == "null");

            if (dialect == Dialect::mysql && c.default_sql && !null_default &&
                renders_as_lob(c)) {
                problems.push_back(std::format(
                    "{}.{} declares a default and renders as {}, which MySQL cannot "
                    "give a default at any version. Give the column a max_length so "
                    "it renders as {}, or drop the default and set the value on "
                    "insert",
                    table.name, c.name, c.type == ColumnType::blob ? "BLOB" : "TEXT",
                    c.type == ColumnType::blob ? "VARBINARY(n)" : "VARCHAR(n)"));
            }

            if (c.max_length && *c.max_length <= 0) {
                problems.push_back(std::format("{}.{}: max_length must be positive",
                                               table.name, c.name));
            }
            if (c.max_length && c.type != ColumnType::text && c.type != ColumnType::blob) {
                problems.push_back(std::format(
                    "{}.{}: max_length applies to text and blob columns, but the type "
                    "is {}",
                    table.name, c.name, to_string(c.type)));
            }
            if (!c.allowed.empty()) {
                if (c.type != ColumnType::text) {
                    problems.push_back(std::format(
                        "{}.{}: one_of() lists the values a text column accepts, but "
                        "the type is {}",
                        table.name, c.name, to_string(c.type)));
                }

                std::set<std::string> seen;
                for (const auto& value : c.allowed) {
                    if (!seen.insert(value).second) {
                        problems.push_back(std::format(
                            "{}.{}: one_of() lists '{}' twice; MySQL numbers an "
                            "enumeration by position, so a repeated value is two "
                            "different stored values that read back the same",
                            table.name, c.name, value));
                    }
                    if (value.find('\'') != std::string::npos ||
                        value.find('\\') != std::string::npos) {
                        // The engines do not agree about escaping: MySQL treats
                        // a backslash as an escape character by default and
                        // SQLite does not, so the same literal would mean two
                        // different things in the two schemas.
                        problems.push_back(std::format(
                            "{}.{}: one_of() value '{}' contains a quote or a "
                            "backslash. The engines escape those differently, so the "
                            "column would accept different values on each",
                            table.name, c.name, value));
                    }
                }
            }

            if (c.on_update_now && c.type != ColumnType::timestamp) {
                problems.push_back(std::format(
                    "{}.{}: on_update_now() sets the column to the current time, but "
                    "the type is {}",
                    table.name, c.name, to_string(c.type)));
            }

            if (c.type == ColumnType::decimal) {
                const int p = c.precision.value_or(default_decimal_precision);
                const int q = c.scale.value_or(0);

                if (p < 1) {
                    problems.push_back(std::format(
                        "{}.{}: a decimal needs at least one digit of precision",
                        table.name, c.name));
                } else if (p > max_exact_decimal_digits) {
                    // The value travels through a double, which stops being
                    // reversible past 15 significant decimal digits. Storing
                    // a wider column would mean writing a number the library
                    // cannot read back, which is worse than refusing it.
                    problems.push_back(std::format(
                        "{}.{} asks for a decimal of {} digits; a double carries {} "
                        "exactly and the value travels through one, so the digits "
                        "beyond that would not come back. Narrow the column, or hold "
                        "the value as text and do the arithmetic yourself",
                        table.name, c.name, p, max_exact_decimal_digits));
                }
                if (q < 0) {
                    problems.push_back(std::format("{}.{}: a decimal scale cannot be "
                                                   "negative",
                                                   table.name, c.name));
                } else if (q > p) {
                    problems.push_back(std::format(
                        "{}.{} asks for a decimal with {} digits after the point out "
                        "of {} in total; the scale cannot exceed the precision",
                        table.name, c.name, q, p));
                }
            } else if (c.scale) {
                problems.push_back(std::format(
                    "{}.{}: a scale applies to a decimal column, but the type is {}",
                    table.name, c.name, to_string(c.type)));
            }

            if (c.type == ColumnType::timestamp && c.precision) {
                if (*c.precision < 0 || *c.precision > default_timestamp_precision) {
                    problems.push_back(std::format(
                        "{}.{} asks for {} fractional-second digits; the MySQL family "
                        "stores 0 to {} and schemata::timestamp holds {}",
                        table.name, c.name, *c.precision, default_timestamp_precision,
                        default_timestamp_precision));
                }
            } else if (c.precision && c.type != ColumnType::decimal) {
                problems.push_back(std::format(
                    "{}.{}: a precision applies to a decimal or timestamp column, but "
                    "the type is {}",
                    table.name, c.name, to_string(c.type)));
            }

            if (c.fixed_length && !c.max_length) {
                problems.push_back(std::format(
                    "{}.{} asks for a fixed length and declares no max_length; there "
                    "is no length to pad to. Add max_length, or drop fixed_length",
                    table.name, c.name));
            }
            if (c.fixed_length && c.max_length &&
                *c.max_length > (c.type == ColumnType::blob ? max_text_length
                                                            : max_varchar_length)) {
                // Above the cut-over the column renders as a TEXT or BLOB
                // variant, which has no fixed form at all. Silently dropping
                // the padding would be a column that is not what it says.
                problems.push_back(std::format(
                    "{}.{} asks for a fixed length of {}, which is longer than a "
                    "CHAR or BINARY column can be; at that length the column renders "
                    "as a TEXT or BLOB variant, which is never padded",
                    table.name, c.name, *c.max_length));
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

        // An index entry the MySQL family cannot store as declared.
        //
        // Worth catching in the model rather than at migration time, because
        // the two servers fail differently and only one of them fails
        // loudly: MySQL refuses outright (1170 for an unbounded column, 1071
        // for an over-long key), while MariaDB accepts the statement and
        // quietly substitutes something else -- a hash index for a unique
        // one, a 768-byte prefix for the rest. Neither substitution is what
        // the model asked for, and neither shows up as drift afterwards,
        // since an index type and a prefix length are not part of the
        // snapshot.
        const auto check_key_length = [&](std::string_view             index_name,
                                          const std::vector<std::string>& columns) {
            if (!is_mysql_family(dialect)) {
                return;
            }

            int total = 0;
            for (const auto& name : columns) {
                const Column* c = table.find_column(name);
                if (c == nullptr) {
                    continue;  // already reported
                }
                const auto bytes = index_key_bytes(*c);
                if (!bytes) {
                    problems.push_back(std::format(
                        "index '{}' covers '{}.{}', which is {} with no declared "
                        "length; MySQL refuses to index one at all and MariaDB "
                        "silently indexes something else. Give the column a "
                        "max_length, or leave it out of the index",
                        index_name, table.name, c->name,
                        c->type == ColumnType::blob ? "a blob" : "unbounded text"));
                    return;
                }
                total += *bytes;
            }

            if (total > innodb_max_key_bytes) {
                problems.push_back(std::format(
                    "index '{}' on '{}' needs {} bytes an entry at four bytes a "
                    "character, over InnoDB's {}-byte limit; MySQL refuses it and "
                    "MariaDB silently indexes something else. Shorten the columns or "
                    "index fewer of them",
                    index_name, table.name, total, innodb_max_key_bytes));
            }
        };

        // The primary key is an index too, and the commonest place to put a
        // string that turns out to have no length.
        {
            std::vector<std::string> key_names;
            for (const Column* c : table.key_columns()) {
                key_names.push_back(c->name);
            }
            if (!key_names.empty()) {
                check_key_length("PRIMARY", key_names);
            }
        }

        for (const auto& c : table.columns) {
            if (c.unique) {
                check_key_length(implicit_unique_index_name(table.name, c.name), {c.name});
            }
        }

        for (const auto& index : table.indexes) {
            check_key_length(index.name, index.columns);

            if (const auto bad = identifier_problem(index.name, dialect)) {
                problems.push_back(std::format("index '{}': {}", index.name, *bad));
            }
            // SQLite only. Index names are per-database there and per-table
            // on the MySQL family, so `idx_ts` on four tables is ordinary in
            // a MySQL schema and impossible in a SQLite one. Refusing it
            // everywhere would mean a model scaffolded from a real MySQL
            // database could not be applied back to the database it came
            // from, which is too high a price for a portability warning.
            if (dialect == Dialect::sqlite && !seen_indexes.insert(index.name).second) {
                problems.push_back(std::format(
                    "index '{}' on '{}' shares its name with another index; SQLite "
                    "keeps index names unique across the whole database, where the "
                    "MySQL family keeps them unique only within a table. Rename it to "
                    "something like '{}_{}' if this model has to run on SQLite too",
                    index.name, table.name, table.name, index.name));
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

        // Navigations reach no schema, so nothing here can cause drift --
        // but every one of these mistakes would otherwise wait until someone
        // called include() and then throw from inside a query.
        for (const auto& nav : table.navigations) {
            const Table* target = find(nav.target);
            if (target == nullptr) {
                // Not a problem with the model. A navigation reaches no
                // schema, so a model that maps only one side of a
                // relationship is a perfectly ordinary narrow model -- the
                // missing entity costs nothing until something calls
                // include(), which says so there.
                continue;
            }

            // A collection hangs off the principal and its key lives on the
            // target; a reference is the other way round.
            const Table& dependent = nav.collection ? *target : table;
            const Table& principal = nav.collection ? table : *target;

            if (dependent.find_member(nav.foreign_key) == nullptr) {
                problems.push_back(std::format(
                    "the foreign key behind navigation '{}' on '{}' is not mapped as a "
                    "column of '{}'; declare it with prop() first",
                    nav.name, table.name, dependent.name));
                continue;
            }

            if (principal.key_columns().size() != 1) {
                problems.push_back(std::format(
                    "navigation '{}' on '{}' matches against '{}', whose primary key is "
                    "{} column(s); include() can only follow a single-column key",
                    nav.name, table.name, principal.name, principal.key_columns().size()));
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
