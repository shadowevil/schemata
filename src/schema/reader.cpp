#include <schemata/schema/snapshot.h>

#include <algorithm>
#include <cctype>
#include <format>

#include <schemata/core/error.h>
#include <schemata/core/identifier.h>

namespace schemata {
namespace {

/// Uppercase the ASCII letters and nothing else.
///
/// Deliberately not std::toupper, which follows the host program's global C
/// locale -- something a library has no control over. Under tr_TR on glibc
/// it leaves 'i' alone, so a SQLite column declared `int` would stop
/// matching "INT", fall through the affinity rules to NUMERIC, and produce a
/// destructive rebuild proposal for a database that is perfectly correct.
/// Every keyword compared here is ASCII, so nothing else is wanted.
[[nodiscard]] std::string upper(std::string_view text) {
    std::string out(text);
    for (char& c : out) {
        if (c >= 'a' && c <= 'z') {
            c = static_cast<char>(c - 'a' + 'A');
        }
    }
    return out;
}

[[nodiscard]] bool contains(std::string_view haystack, std::string_view needle) {
    return haystack.find(needle) != std::string_view::npos;
}

/// ASCII whitespace, for the same locale reason as `upper`.
[[nodiscard]] constexpr bool is_space(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

[[nodiscard]] bool is_internal(std::string_view table) {
    return table.starts_with(internal_table_prefix) || table.starts_with("sqlite_");
}

/// Report what the engine said, faithfully.
///
/// The servers disagree about what to call an unspecified rule -- MySQL says
/// NO ACTION where MariaDB says RESTRICT for identical DDL -- but that is
/// reconciled when comparing, in `comparable_action`, so that the model is
/// folded the same way the snapshot is. Folding here instead would normalise
/// one side only.
[[nodiscard]] ReferentialAction parse_action(std::string_view text) {
    const auto t = upper(text);
    if (t == "CASCADE") return ReferentialAction::cascade;
    if (t == "SET NULL") return ReferentialAction::set_null;
    if (t == "SET DEFAULT") return ReferentialAction::set_default;
    if (t == "RESTRICT") return ReferentialAction::restrict_;
    return ReferentialAction::no_action;
}

/// Pull an integer length out of a declared type such as `VARCHAR(255)`.
[[nodiscard]] std::optional<int> parse_length(std::string_view declared) {
    const auto open = declared.find('(');
    if (open == std::string_view::npos) {
        return std::nullopt;
    }
    const auto close = declared.find(')', open);
    if (close == std::string_view::npos) {
        return std::nullopt;
    }
    // SQLite accepts any declared type string at all, so the digits here are
    // not bounded by anything the engine enforces: `VARCHAR(99999999999)` is
    // a legal table definition. Accumulating that into an int is undefined
    // behaviour, so anything past what a column could plausibly declare is
    // treated as no length rather than overflowed.
    constexpr int ceiling = 1 << 30;

    int value = 0;
    for (std::size_t i = open + 1; i < close; ++i) {
        if (declared[i] < '0' || declared[i] > '9') {
            return std::nullopt;  // a scale, as in DECIMAL(10,2)
        }
        value = value * 10 + (declared[i] - '0');
        if (value > ceiling) {
            return std::nullopt;
        }
    }
    return value > 0 ? std::optional<int>{value} : std::nullopt;
}

// ---------------------------------------------------------------------------
// SQLite
// ---------------------------------------------------------------------------

/// Apply SQLite's five type-affinity rules, in order.
///
/// SQLite derives a column's affinity from whatever string appeared in the
/// DDL, so `VARCHAR(255)`, `NVARCHAR` and `TEXT` all end up identical. These
/// are the rules from the SQLite documentation, and reproducing them exactly
/// is what stops the differ reporting drift on a correct database.
/// The two numbers out of `DECIMAL(p,s)`.
///
/// Absent when the type declares neither, which is a bare `DECIMAL` and means
/// the engine's own defaults rather than nothing at all.
[[nodiscard]] std::pair<std::optional<int>, std::optional<int>> parse_precision_scale(
    std::string_view declared) {
    const auto open = declared.find('(');
    if (open == std::string_view::npos) {
        return {std::nullopt, std::nullopt};
    }
    const auto close = declared.find(')', open);
    if (close == std::string_view::npos) {
        return {std::nullopt, std::nullopt};
    }

    const auto inside = declared.substr(open + 1, close - open - 1);
    const auto comma  = inside.find(',');

    const auto number = [](std::string_view text) -> std::optional<int> {
        int value = 0;
        bool any  = false;
        for (const char c : text) {
            if (c == ' ') {
                continue;
            }
            if (c < '0' || c > '9') {
                return std::nullopt;
            }
            value = value * 10 + (c - '0');
            any   = true;
        }
        return any ? std::optional<int>{value} : std::nullopt;
    };

    if (comma == std::string_view::npos) {
        // DECIMAL(p) means a scale of zero, which is a real answer rather
        // than a missing one.
        return {number(inside), std::optional<int>{0}};
    }
    return {number(inside.substr(0, comma)), number(inside.substr(comma + 1))};
}

/// The quoted values inside a `(...)` list, in order.
///
/// Shared by both engines because both spell it the same way once the
/// surrounding syntax is stripped: `enum('ok','denied')` on the MySQL family
/// and `IN ('ok','denied')` in a SQLite CHECK. A doubled quote inside a
/// literal is one quote, which is how both engines write one -- Schemata
/// itself refuses to declare such a value, but it may well be reading a
/// schema it did not write.
[[nodiscard]] std::vector<std::string> parse_quoted_list(std::string_view text) {
    std::vector<std::string> values;

    std::size_t at = 0;
    while (at < text.size()) {
        if (text[at] != '\'') {
            ++at;
            continue;
        }

        ++at;  // past the opening quote
        std::string value;
        while (at < text.size()) {
            if (text[at] == '\'') {
                if (at + 1 < text.size() && text[at + 1] == '\'') {
                    value += '\'';
                    at += 2;
                    continue;
                }
                ++at;  // closing quote
                break;
            }
            value += text[at];
            ++at;
        }
        values.push_back(std::move(value));
    }

    return values;
}

/// The values of a SQLite enumeration, recovered from the table's own DDL.
///
/// SQLite has no enumeration, so `one_of` renders as a `CHECK (c IN (...))`
/// that `pragma_table_info` does not report -- only the stored CREATE TABLE
/// text has it. Matched on the exact shape Schemata emits: a CHECK written
/// some other way reads as no enumeration rather than as a wrong one, which
/// is the safe direction. The cost is that a hand-written schema does not get
/// its CHECK recognised; the alternative is parsing arbitrary SQL to decide
/// whether an expression happens to mean the same thing.
[[nodiscard]] std::vector<std::string> sqlite_allowed_values(std::string_view ddl,
                                                             std::string_view column) {
    const auto needle = std::format("CHECK (\"{}\" IN (", column);
    const auto at     = ddl.find(needle);
    if (at == std::string_view::npos) {
        return {};
    }

    const auto from  = at + needle.size();
    const auto close = ddl.find(')', from);
    if (close == std::string_view::npos) {
        return {};
    }

    return parse_quoted_list(ddl.substr(from, close - from));
}

[[nodiscard]] ColumnType sqlite_affinity(std::string_view declared) {
    const auto t = upper(declared);
    if (contains(t, "INT")) {
        return ColumnType::int64;
    }
    if (contains(t, "CHAR") || contains(t, "CLOB") || contains(t, "TEXT")) {
        return ColumnType::text;
    }
    if (t.empty() || contains(t, "BLOB")) {
        return ColumnType::blob;
    }
    if (contains(t, "REAL") || contains(t, "FLOA") || contains(t, "DOUB")) {
        return ColumnType::real;
    }
    // NUMERIC affinity, which is what DECIMAL and NUMERIC both land on and
    // what SQLite gives anything it does not otherwise recognise. Reported as
    // `decimal` rather than `real` because that is the only thing a column
    // reaching here can have been declared as: `real` has its own rule above,
    // and every other type Schemata emits matches an earlier one. Calling it
    // `real` would make a DECIMAL column read back as a DOUBLE and drift
    // against the model that asked for it.
    return ColumnType::decimal;
}

[[nodiscard]] std::vector<std::string> sqlite_table_names(driver::Connection& c) {
    std::vector<std::string> names;
    auto stmt = c.prepare("SELECT name FROM sqlite_master WHERE type = 'table' "
                          "ORDER BY name");
    while (stmt->step()) {
        auto name = stmt->get_string(0);
        if (!is_internal(name)) {
            names.push_back(std::move(name));
        }
    }
    return names;
}

/// The original CREATE TABLE text, used only to detect AUTOINCREMENT.
///
/// SQLite exposes no other way to tell a declared AUTOINCREMENT from a plain
/// INTEGER PRIMARY KEY, which is a rowid alias and behaves almost the same.
[[nodiscard]] std::string sqlite_table_ddl(driver::Connection& c, const std::string& table) {
    auto stmt = c.prepare("SELECT sql FROM sqlite_master WHERE type = 'table' AND name = ?");
    stmt->bind(0, std::string_view{table});
    if (stmt->step() && !stmt->is_null(0)) {
        return stmt->get_string(0);
    }
    return {};
}

/// True when the DDL declares an AUTOINCREMENT primary key.
///
/// Searching the whole CREATE TABLE text for the bare keyword would also
/// match a column named `autoincrement_mode`, a default, or a CHECK
/// expression -- and a false positive marks the key as identity, which the
/// model then disagrees with, which on SQLite produces a table rebuild that
/// is not implemented. AUTOINCREMENT is only legal directly after PRIMARY
/// KEY, so that is what is matched.
[[nodiscard]] bool declares_autoincrement(std::string_view ddl) {
    const auto text = upper(ddl);
    for (std::size_t at = text.find("AUTOINCREMENT"); at != std::string::npos;
         at            = text.find("AUTOINCREMENT", at + 1)) {
        // Walk back over whitespace and check the token before it.
        std::size_t end = at;
        while (end > 0 && is_space(text[end - 1])) {
            --end;
        }
        static constexpr std::string_view key = "KEY";
        if (end >= key.size() && text.compare(end - key.size(), key.size(), key) == 0) {
            return true;
        }
    }
    return false;
}

void read_sqlite_columns(driver::Connection& c, SnapshotTable& table) {
    const std::string ddl         = sqlite_table_ddl(c, table.name);
    const bool        has_autoinc = declares_autoincrement(ddl);

    auto stmt = c.prepare("SELECT name, type, \"notnull\", dflt_value, pk "
                          "FROM pragma_table_info(?) ORDER BY cid");
    stmt->bind(0, std::string_view{table.name});

    while (stmt->step()) {
        SnapshotColumn column;
        column.name          = stmt->get_string(0);
        column.declared_type = stmt->get_string(1);
        column.type          = sqlite_affinity(column.declared_type);
        column.primary_key   = stmt->get_int64(4) > 0;
        // pragma_table_info reports notnull = 0 for an INTEGER PRIMARY KEY,
        // because that column is the rowid alias rather than an ordinary
        // NOT NULL column. Taking it at its word would make every identity
        // key look nullable and drift forever against a model that declares
        // it otherwise. A primary key cannot hold a null in any schema
        // Schemata emits, so it is recorded as non-nullable.
        column.nullable      = stmt->get_int64(2) == 0 && !column.primary_key;
        // Only where a parenthesised number actually is a length. The same
        // syntax carries precision and scale on DECIMAL(5,2), and reading the
        // 5 as a maximum length would have every decimal column drift against
        // a model that never declared one.
        if (column.type == ColumnType::text) {
            column.allowed = sqlite_allowed_values(ddl, column.name);
        }

        if (column.type == ColumnType::text || column.type == ColumnType::blob) {
            column.max_length = parse_length(column.declared_type);
            // SQLite stores what it is given whatever the type says, so a
            // declared CHAR(n) is a statement of intent that survives into a
            // scaffold rather than something the engine enforces. Read back so
            // the model and the snapshot agree about what was written.
            column.fixed_length = upper(column.declared_type).starts_with("CHAR");
        } else if (column.type == ColumnType::decimal) {
            const auto parts  = parse_precision_scale(column.declared_type);
            column.precision  = parts.first;
            column.scale      = parts.second;
        }
        if (!stmt->is_null(3)) {
            column.default_sql = stmt->get_string(3);
        }
        table.columns.push_back(std::move(column));
    }

    // AUTOINCREMENT is only legal on a single INTEGER PRIMARY KEY, so the
    // keyword in the DDL identifies exactly one column.
    if (has_autoinc && table.key_columns().size() == 1) {
        for (auto& column : table.columns) {
            if (column.primary_key) {
                column.identity = true;
            }
        }
    }
}

void read_sqlite_indexes(driver::Connection& c, SnapshotTable& table) {
    struct Listed {
        std::string name;
        bool        unique;
        std::string origin;
    };
    std::vector<Listed> listed;

    {
        auto stmt = c.prepare("SELECT name, \"unique\", origin FROM pragma_index_list(?)");
        stmt->bind(0, std::string_view{table.name});
        while (stmt->step()) {
            listed.push_back({stmt->get_string(0), stmt->get_int64(1) != 0,
                              stmt->get_string(2)});
        }
    }

    for (const auto& entry : listed) {
        SnapshotIndex index;
        index.name   = entry.name;
        index.unique = entry.unique;
        // pragma_index_list reports three origins: 'c' for an index created
        // by CREATE INDEX, 'pk' for the one backing the primary key, and 'u'
        // for the one backing an inline UNIQUE column constraint. Only 'c'
        // is a separate object. The other two are named by SQLite
        // (sqlite_autoindex_<table>_<n>), never appear in a model, and
        // cannot be dropped while the constraint stands.
        index.primary           = entry.origin == "pk";
        index.constraint_backed = entry.origin != "c";

        auto stmt = c.prepare("SELECT name FROM pragma_index_info(?) ORDER BY seqno");
        stmt->bind(0, std::string_view{entry.name});
        while (stmt->step()) {
            index.columns.push_back(stmt->get_string(0));
        }
        table.indexes.push_back(std::move(index));
    }
}

/// The primary key columns of a table, in key order.
[[nodiscard]] std::vector<std::string> sqlite_primary_key(driver::Connection& c,
                                                          const std::string&  table) {
    std::vector<std::pair<std::int64_t, std::string>> keys;

    // Declaration order (`cid`), deliberately, not the key's own ordinal
    // (`pk`). This list is compared against the model's `key_columns()`,
    // which is in declaration order, so a table declaring
    // `PRIMARY KEY (b, a)` over columns declared `a, b` has to line up the
    // same way on both sides or it drifts forever.
    auto stmt = c.prepare("SELECT name, cid FROM pragma_table_info(?) WHERE pk > 0");
    stmt->bind(0, std::string_view{table});
    while (stmt->step()) {
        keys.emplace_back(stmt->get_int64(1), stmt->get_string(0));
    }
    std::sort(keys.begin(), keys.end());

    std::vector<std::string> names;
    names.reserve(keys.size());
    for (auto& [position, name] : keys) {
        names.push_back(std::move(name));
    }
    return names;
}

void read_sqlite_foreign_keys(driver::Connection& c, SnapshotTable& table) {
    struct Row {
        std::int64_t id;
        std::string  referenced_table;
        std::string  from;
        std::string  to;
        std::string  on_update;
        std::string  on_delete;
    };
    std::vector<Row> rows;

    auto stmt = c.prepare("SELECT id, \"table\", \"from\", \"to\", on_update, on_delete "
                          "FROM pragma_foreign_key_list(?) ORDER BY id, seq");
    stmt->bind(0, std::string_view{table.name});
    while (stmt->step()) {
        rows.push_back({stmt->get_int64(0), stmt->get_string(1), stmt->get_string(2),
                        stmt->is_null(3) ? std::string{} : stmt->get_string(3),
                        stmt->get_string(4), stmt->get_string(5)});
    }

    // Group by id: one foreign key may span several columns.
    for (std::size_t i = 0; i < rows.size();) {
        const std::int64_t id = rows[i].id;

        SnapshotForeignKey fk;
        fk.referenced_table = rows[i].referenced_table;
        fk.on_delete        = parse_action(rows[i].on_delete);
        fk.on_update        = parse_action(rows[i].on_update);

        while (i < rows.size() && rows[i].id == id) {
            fk.columns.push_back(rows[i].from);
            if (!rows[i].to.empty()) {
                fk.referenced_columns.push_back(rows[i].to);
            }
            ++i;
        }

        // A reference written without naming the target columns points at the
        // referenced table's primary key, and pragma_foreign_key_list reports
        // NULL for it rather than filling it in. Leaving it empty would make
        // the key match nothing in the model, which since the rebuild landed
        // means silently rebuilding the table on every single run.
        if (fk.referenced_columns.empty() && !fk.referenced_table.empty()) {
            fk.referenced_columns = sqlite_primary_key(c, fk.referenced_table);
        }

        // SQLite does not report constraint names at all. Synthesising the
        // same name the emitter would have chosen lets the differ match a key
        // it created rather than proposing to drop and recreate it forever.
        fk.name = std::format("FK_{}_{}_{}", table.name, fk.referenced_table,
                              fk.columns.empty() ? "" : fk.columns.front());

        table.foreign_keys.push_back(std::move(fk));
    }
}

/// The AUTOINCREMENT high-water mark, when there is one.
///
/// `sqlite_sequence` only exists once some table has been created with
/// AUTOINCREMENT, so its absence is an ordinary answer rather than a fault.
void read_sqlite_sequence(driver::Connection& c, SnapshotTable& table) {
    try {
        auto stmt = c.prepare("SELECT seq FROM sqlite_sequence WHERE name = ?");
        stmt->bind(0, std::string_view{table.name});
        if (stmt->step() && !stmt->is_null(0)) {
            table.identity_sequence = stmt->get_int64(0);
        }
    } catch (const database_error&) {
        // No sqlite_sequence at all: nothing in this database is
        // AUTOINCREMENT, so there is no high-water mark to preserve.
    }
}

/// The CREATE TRIGGER text of every trigger on a table.
///
/// Read so the rebuild can put them back: DROP TABLE takes its triggers with
/// it, and Schemata does not model them, so nothing else would.
void read_sqlite_triggers(driver::Connection& c, SnapshotTable& table) {
    auto stmt = c.prepare("SELECT sql FROM sqlite_master WHERE type = 'trigger' "
                          "AND tbl_name = ? AND sql IS NOT NULL");
    stmt->bind(0, std::string_view{table.name});
    while (stmt->step()) {
        table.triggers.push_back(stmt->get_string(0));
    }
}

[[nodiscard]] SchemaSnapshot read_sqlite(driver::Connection& c) {
    SchemaSnapshot snapshot;
    snapshot.dialect = Dialect::sqlite;

    for (const auto& name : sqlite_table_names(c)) {
        SnapshotTable table;
        table.name = name;
        read_sqlite_columns(c, table);
        read_sqlite_indexes(c, table);
        read_sqlite_foreign_keys(c, table);
        read_sqlite_triggers(c, table);
        read_sqlite_sequence(c, table);
        snapshot.tables.push_back(std::move(table));
    }
    return snapshot;
}

// ---------------------------------------------------------------------------
// MySQL family
// ---------------------------------------------------------------------------

/// Normalise a MySQL type into Schemata's vocabulary.
///
/// `data_type` is the bare name; `column_type` carries the display width,
/// which is the only thing distinguishing a boolean from a small integer.
[[nodiscard]] ColumnType mysql_type(std::string_view data_type,
                                    std::string_view column_type) {
    const auto d = upper(data_type);
    const auto c = upper(column_type);

    // UNSIGNED lives in COLUMN_TYPE, never in DATA_TYPE: information_schema
    // reports `bigint(20) unsigned` as data type `bigint`, so reading the
    // bare name alone loses half the type.
    const bool no_sign = contains(c, "UNSIGNED");

    if (d == "TINYINT") {
        // TINYINT(1) is how both engines spell a boolean. Losing this
        // distinction would make the differ rewrite every boolean column.
        if (c.starts_with("TINYINT(1)") && !no_sign) {
            return ColumnType::boolean;
        }
        return no_sign ? ColumnType::uint8 : ColumnType::int8;
    }
    if (d == "SMALLINT") {
        return no_sign ? ColumnType::uint16 : ColumnType::int16;
    }
    if (d == "MEDIUMINT" || d == "INT" || d == "INTEGER") {
        // MEDIUMINT is three bytes and C++ has no such type, so it reads as
        // the four-byte one. Widening rather than narrowing: every MEDIUMINT
        // value fits, and the only cost is that re-emitting the model would
        // declare INT. Recorded in `declared_type` for scaffolding.
        return no_sign ? ColumnType::uint32 : ColumnType::int32;
    }
    if (d == "BIGINT") {
        return no_sign ? ColumnType::uint64 : ColumnType::int64;
    }
    if (d == "FLOAT") {
        return ColumnType::real32;
    }
    if (d == "DOUBLE") {
        return ColumnType::real;
    }
    if (d == "DECIMAL" || d == "NUMERIC") {
        return ColumnType::decimal;
    }
    if (d == "DATE") {
        return ColumnType::date;
    }
    if (d == "DATETIME" || d == "TIMESTAMP") {
        return ColumnType::timestamp;
    }
    if (d == "BINARY" || d == "VARBINARY" || d.ends_with("BLOB")) {
        return ColumnType::blob;
    }
    // CHAR, VARCHAR, the TEXT family, ENUM, SET and JSON all land here.
    return ColumnType::text;
}

/// The declared length of a MySQL textual or binary column, as the model
/// would have had to declare it to produce this type.
///
/// `CHARACTER_MAXIMUM_LENGTH` is populated for every one of these, so it
/// cannot be used on its own: plain `TEXT` reports 65535, and recording that
/// would make every column the model left unbounded read back as bounded and
/// drift forever. The type name is what says which of the two a length means.
struct TextShape {
    std::optional<int> max_length;
    bool               fixed = false;
};

[[nodiscard]] TextShape mysql_text_shape(std::string_view data_type,
                                         std::optional<int> declared) {
    const auto d = upper(data_type);

    // Genuinely declared lengths, where the number is the model's own.
    if (d == "CHAR" || d == "BINARY") {
        return {declared, true};
    }
    if (d == "VARCHAR" || d == "VARBINARY") {
        return {declared, false};
    }

    // Size variants, where the length is the type's ceiling rather than
    // anything anyone asked for. Reported as that ceiling so the writer picks
    // the same type back.
    if (d == "TINYTEXT" || d == "TINYBLOB") {
        return {max_tinytext_length, false};
    }
    if (d == "MEDIUMTEXT" || d == "MEDIUMBLOB") {
        return {max_mediumtext_length, false};
    }
    if (d == "LONGTEXT" || d == "LONGBLOB") {
        return {max_declarable_length, false};
    }

    // Plain TEXT and BLOB are the unbounded spelling: no declared length.
    return {std::nullopt, false};
}

void read_mysql_columns(driver::Connection& c, SnapshotTable& table) {
    auto stmt = c.prepare(
        "SELECT COLUMN_NAME, DATA_TYPE, COLUMN_TYPE, IS_NULLABLE, COLUMN_DEFAULT, "
        "       EXTRA, CHARACTER_MAXIMUM_LENGTH, COLUMN_KEY, "
        "       NUMERIC_PRECISION, NUMERIC_SCALE, DATETIME_PRECISION "
        "FROM information_schema.COLUMNS "
        "WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = ? "
        "ORDER BY ORDINAL_POSITION");
    stmt->bind(0, std::string_view{table.name});

    while (stmt->step()) {
        SnapshotColumn column;
        column.name          = stmt->get_string(0);
        column.declared_type = stmt->get_string(2);
        column.type          = mysql_type(stmt->get_string(1), column.declared_type);
        column.nullable      = upper(stmt->get_string(3)) == "YES";
        column.identity      = contains(upper(stmt->get_string(5)), "AUTO_INCREMENT");

        if (!stmt->is_null(4)) {
            auto value = stmt->get_string(4);

            // MariaDB reports a nullable column with no default as the
            // four-character string "NULL"; MySQL reports SQL NULL for the
            // same column. Left alone, the same schema read from the two
            // servers produces two different models -- and the MariaDB one
            // then emits `DEFAULT NULL` where the MySQL one emits nothing,
            // which is a difference in text rather than in meaning.
            //
            // Only for a nullable column. On a NOT NULL column the word is a
            // real, if futile, default and saying so is the reader's job.
            if (!(column.nullable && upper(value) == "NULL")) {
                column.default_sql = std::move(value);
            }
        }
        const auto data_type = upper(stmt->get_string(1));
        if (column.type == ColumnType::text || column.type == ColumnType::blob) {
            std::optional<int> declared;
            if (!stmt->is_null(6)) {
                const auto raw = stmt->get_int64(6);
                declared = raw > max_declarable_length
                               ? max_declarable_length
                               : static_cast<int>(raw);
            }
            const auto shape   = mysql_text_shape(data_type, declared);
            column.max_length  = shape.max_length;
            column.fixed_length = shape.fixed;
        }

        if (column.type == ColumnType::decimal) {
            if (!stmt->is_null(8)) {
                column.precision = static_cast<int>(stmt->get_int64(8));
            }
            if (!stmt->is_null(9)) {
                column.scale = static_cast<int>(stmt->get_int64(9));
            }
        }

        if (data_type == "ENUM") {
            // `enum('ok','denied')` -- the values are the type. Reported as
            // text with a set of allowed values rather than as a kind of its
            // own, so that everything already true of a text column stays
            // true of this one.
            column.allowed    = parse_quoted_list(column.declared_type);
            column.max_length = std::nullopt;
        }

        column.on_update_now = contains(upper(stmt->get_string(5)), "ON UPDATE CURRENT_TIMESTAMP");

        if (column.type == ColumnType::timestamp) {
            // Populated for DATETIME and TIMESTAMP and null for everything
            // else, so it needs no guarding beyond the type.
            if (!stmt->is_null(10)) {
                column.precision = static_cast<int>(stmt->get_int64(10));
            }
        }

        table.columns.push_back(std::move(column));
    }
}

/// Flag the indexes InnoDB created on its own to back a foreign key.
///
/// When a foreign key's columns are not already indexed, InnoDB creates an
/// index for them and gives it the constraint's name. Nothing in the model
/// declares that index, so without this the differ proposes dropping it --
/// destructive, so `ensure_schema` refuses the entire diff, and the server
/// would refuse the drop anyway while the constraint stands.
///
/// Naming is the only signal available: `information_schema.STATISTICS` does
/// not say why an index exists. Matching on the name is exact rather than
/// heuristic, because InnoDB copies the constraint name verbatim.
void mark_constraint_backed_indexes(SnapshotTable& table) {
    for (SnapshotIndex& index : table.indexes) {
        const bool backs_a_key =
            std::any_of(table.foreign_keys.begin(), table.foreign_keys.end(),
                        [&](const SnapshotForeignKey& fk) { return fk.name == index.name; });
        if (backs_a_key) {
            index.constraint_backed = true;
        }
    }
}

void read_mysql_indexes(driver::Connection& c, SnapshotTable& table) {
    auto stmt = c.prepare(
        "SELECT INDEX_NAME, NON_UNIQUE, COLUMN_NAME "
        "FROM information_schema.STATISTICS "
        "WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = ? "
        "ORDER BY INDEX_NAME, SEQ_IN_INDEX");
    stmt->bind(0, std::string_view{table.name});

    // STATISTICS reports one row per index *column*, so a composite index
    // arrives spread across several rows in SEQ_IN_INDEX order.
    while (stmt->step()) {
        const auto name   = stmt->get_string(0);
        const bool unique = stmt->get_int64(1) == 0;
        const auto column = stmt->get_string(2);

        auto it = std::find_if(table.indexes.begin(), table.indexes.end(),
                               [&](const SnapshotIndex& i) { return i.name == name; });
        if (it == table.indexes.end()) {
            SnapshotIndex index;
            index.name    = name;
            index.unique  = unique;
            index.primary = name == "PRIMARY";
            table.indexes.push_back(std::move(index));
            it = std::prev(table.indexes.end());
        }
        it->columns.push_back(column);
    }

    // The primary key is reported as an index named PRIMARY; mark the columns
    // rather than treating it as a separate object.
    if (const auto* primary = table.find_index("PRIMARY")) {
        for (const auto& name : primary->columns) {
            for (auto& column : table.columns) {
                if (column.name == name) {
                    column.primary_key = true;
                }
            }
        }
    }
}

void read_mysql_foreign_keys(driver::Connection& c, SnapshotTable& table) {
    auto stmt = c.prepare(
        "SELECT k.CONSTRAINT_NAME, k.COLUMN_NAME, k.REFERENCED_TABLE_NAME, "
        "       k.REFERENCED_COLUMN_NAME, r.DELETE_RULE, r.UPDATE_RULE "
        "FROM information_schema.KEY_COLUMN_USAGE k "
        "JOIN information_schema.REFERENTIAL_CONSTRAINTS r "
        "  ON r.CONSTRAINT_SCHEMA = k.CONSTRAINT_SCHEMA "
        " AND r.CONSTRAINT_NAME = k.CONSTRAINT_NAME "
        "WHERE k.TABLE_SCHEMA = DATABASE() AND k.TABLE_NAME = ? "
        "  AND k.REFERENCED_TABLE_NAME IS NOT NULL "
        "ORDER BY k.CONSTRAINT_NAME, k.ORDINAL_POSITION");
    stmt->bind(0, std::string_view{table.name});

    // REFERENTIAL_CONSTRAINTS is what carries ON DELETE and ON UPDATE;
    // KEY_COLUMN_USAGE alone would silently report a cascade as no action.
    while (stmt->step()) {
        const auto name = stmt->get_string(0);

        auto it = std::find_if(table.foreign_keys.begin(), table.foreign_keys.end(),
                               [&](const SnapshotForeignKey& f) { return f.name == name; });
        if (it == table.foreign_keys.end()) {
            SnapshotForeignKey fk;
            fk.name             = name;
            fk.referenced_table = stmt->get_string(2);
            fk.on_delete        = parse_action(stmt->get_string(4));
            fk.on_update        = parse_action(stmt->get_string(5));
            table.foreign_keys.push_back(std::move(fk));
            it = std::prev(table.foreign_keys.end());
        }
        it->columns.push_back(stmt->get_string(1));
        it->referenced_columns.push_back(stmt->get_string(3));
    }
}

[[nodiscard]] SchemaSnapshot read_mysql(driver::Connection& c) {
    SchemaSnapshot snapshot;
    snapshot.dialect = c.dialect();

    std::vector<std::string> names;
    {
        // DATABASE() rather than a configured name: Schemata manages the
        // tables in the schema it is connected to, not the server.
        auto stmt = c.prepare("SELECT TABLE_NAME FROM information_schema.TABLES "
                              "WHERE TABLE_SCHEMA = DATABASE() AND TABLE_TYPE = 'BASE TABLE' "
                              "ORDER BY TABLE_NAME");
        while (stmt->step()) {
            auto name = stmt->get_string(0);
            if (!is_internal(name)) {
                names.push_back(std::move(name));
            }
        }
    }

    for (const auto& name : names) {
        SnapshotTable table;
        table.name = name;
        read_mysql_columns(c, table);
        read_mysql_indexes(c, table);
        read_mysql_foreign_keys(c, table);
        mark_constraint_backed_indexes(table);
        snapshot.tables.push_back(std::move(table));
    }
    return snapshot;
}

} // namespace

// ---------------------------------------------------------------------------

const SnapshotColumn* SnapshotTable::find_column(std::string_view wanted) const {
    const auto it = std::find_if(columns.begin(), columns.end(),
                                 [&](const SnapshotColumn& c) { return c.name == wanted; });
    return it == columns.end() ? nullptr : &*it;
}

const SnapshotIndex* SnapshotTable::find_index(std::string_view wanted) const {
    const auto it = std::find_if(indexes.begin(), indexes.end(),
                                 [&](const SnapshotIndex& i) { return i.name == wanted; });
    return it == indexes.end() ? nullptr : &*it;
}

const SnapshotForeignKey* SnapshotTable::find_foreign_key(std::string_view wanted) const {
    const auto it =
        std::find_if(foreign_keys.begin(), foreign_keys.end(),
                     [&](const SnapshotForeignKey& f) { return f.name == wanted; });
    return it == foreign_keys.end() ? nullptr : &*it;
}

std::vector<const SnapshotColumn*> SnapshotTable::key_columns() const {
    std::vector<const SnapshotColumn*> keys;
    for (const auto& c : columns) {
        if (c.primary_key) {
            keys.push_back(&c);
        }
    }
    return keys;
}

const SnapshotTable* SchemaSnapshot::find(std::string_view wanted) const {
    const auto it = std::find_if(tables.begin(), tables.end(),
                                 [&](const SnapshotTable& t) { return t.name == wanted; });
    return it == tables.end() ? nullptr : &*it;
}

ReferentialAction comparable_action(ReferentialAction action, Dialect dialect) {
    if (is_mysql_family(dialect) && action == ReferentialAction::restrict_) {
        // InnoDB implements RESTRICT and NO ACTION identically, and the two
        // servers report the same constraint under different names.
        return ReferentialAction::no_action;
    }
    return action;
}

ColumnType comparable_type(ColumnType type, Dialect dialect) {
    if (is_mysql_family(dialect)) {
        return type;  // MySQL distinguishes everything Schemata can express
    }

    // SQLite keeps affinities, not types. Every integer width and both
    // signednesses share one storage class, so folding them together is not
    // a loss of precision here -- it is the precision SQLite has. Comparing
    // any finer would report drift on a database that is exactly right.
    if (is_integer(type)) {
        return ColumnType::int64;
    }

    switch (type) {
        case ColumnType::boolean:
            return ColumnType::int64;
        case ColumnType::text:
        case ColumnType::timestamp:
        case ColumnType::date:
            return ColumnType::text;
        case ColumnType::real32:
        case ColumnType::real:
            return ColumnType::real;
        case ColumnType::decimal:
            // NUMERIC affinity, which is its own thing: SQLite stores an
            // integer where it can and a real otherwise. Kept distinct so a
            // DECIMAL column is not confused with a REAL one.
            return ColumnType::decimal;
        case ColumnType::blob:
            return ColumnType::blob;
        default:
            return type;
    }
}

SchemaSnapshot read_schema(driver::Connection& connection) {
    return is_mysql_family(connection.dialect()) ? read_mysql(connection)
                                                 : read_sqlite(connection);
}

} // namespace schemata
