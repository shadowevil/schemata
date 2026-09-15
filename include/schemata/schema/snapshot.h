#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <schemata/core/types.h>
#include <schemata/driver/driver.h>
#include <schemata/sql/dialect.h>

namespace schemata {

/// One column as it exists in a live database.
struct SnapshotColumn {
    std::string name;

    /// The engine's type, normalised into Schemata's vocabulary.
    ///
    /// Necessarily lossy on SQLite, which has affinities rather than types
    /// and cannot distinguish a boolean from an integer or a timestamp from
    /// any other text. The differ compares at whatever granularity the engine
    /// can actually represent -- see `comparable_type`.
    ColumnType type = ColumnType::text;

    /// The type exactly as the engine spelled it, kept for scaffolding.
    ///
    /// `VARCHAR(255)` and `TEXT` normalise to the same ColumnType, but only
    /// one of them is what the database actually says.
    std::string declared_type;

    bool nullable    = false;
    bool primary_key = false;
    bool identity    = false;

    std::optional<int>         max_length;
    std::optional<std::string> default_sql;

    // The same shape a model column carries, read back off the server. Every
    // one of these has to survive the round trip or the differ sees drift on
    // a database that already matches -- see `column_matches`.
    bool                     fixed_length = false;
    std::optional<int>       precision;
    std::optional<int>       scale;
    std::vector<std::string> allowed;
    bool                     on_update_now = false;

    /// Whether the server computes this column from an expression.
    ///
    /// Read on the MySQL family, from `EXTRA`. Such a column cannot be written
    /// -- an INSERT naming it is refused by MySQL and by MariaDB -- and a
    /// model has no read-only column to map it to, so the scaffolder leaves
    /// it out, and the differ does not propose dropping it for being absent
    /// from the model. SQLite's `pragma_table_info` does not report generated
    /// columns at all, so none is marked there.
    bool generated = false;

    /// The collation the engine reports, as the engine spells it.
    ///
    /// Unlike everything else here this is not normalised into a Schemata
    /// vocabulary, because there is no portable one to normalise into: the
    /// three engines share no collation names and the correspondence between
    /// them depends on the data rather than on the engines.
    ///
    /// Read for two reasons. A model that declares a collation is compared
    /// against it; a model that does not has this carried back into any
    /// statement that rewrites the column, so the rewrite does not silently
    /// reset it.
    std::string collation;
};

struct SnapshotIndex {
    std::string              name;
    std::vector<std::string> columns;
    bool                     unique = false;

    /// True when this index is the primary key rather than a separate object.
    ///
    /// Both engines report the primary key as an index. Treating it as one
    /// would make the differ try to drop and recreate it on every run.
    bool primary = false;

    /// True when this index exists only to back a constraint.
    ///
    /// InnoDB creates an index for a foreign key whose columns are not
    /// already indexed, and names it after the constraint; SQLite creates
    /// one for an inline UNIQUE. Neither is a separate object: the model
    /// never declares it, the server refuses to drop it while the
    /// constraint stands, and diffing it would propose a destructive drop
    /// on every run -- which makes ensure_schema refuse the whole diff,
    /// legitimate operations included.
    bool constraint_backed = false;
};

struct SnapshotForeignKey {
    std::string              name;
    std::vector<std::string> columns;
    std::string              referenced_table;
    std::vector<std::string> referenced_columns;
    ReferentialAction        on_delete = ReferentialAction::no_action;
    ReferentialAction        on_update = ReferentialAction::no_action;
};

/// A trigger as the database holds it. SQLite only.
struct SnapshotTrigger {
    std::string name;

    /// The `CREATE TRIGGER` text, exactly as `sqlite_master` stores it.
    std::string sql;

    /// Whether this is the trigger standing in for `on_update_now`.
    ///
    /// One Schemata wrote and Schemata owns: a rebuild regenerates it from
    /// the model rather than replaying the stored text, so the column's
    /// current declaration is what ends up in the database. The rest are the
    /// user's and go back exactly as they were found.
    bool modelled = false;
};

struct SnapshotTable {
    std::string                     name;
    std::vector<SnapshotColumn>     columns;
    std::vector<SnapshotIndex>      indexes;
    std::vector<SnapshotForeignKey> foreign_keys;

    /// The AUTOINCREMENT high-water mark, when the table has one.
    ///
    /// SQLite keeps it in `sqlite_sequence`, and `DROP TABLE` deletes the row
    /// along with the table. A rebuild that did not put it back would let the
    /// next insert reuse an id a deleted row once had -- which is the one
    /// thing AUTOINCREMENT exists to prevent, and the reason Schemata emits
    /// it rather than settling for a plain rowid alias.
    std::optional<std::int64_t> identity_sequence;

    /// The table's default collation, as the engine spells it.
    ///
    /// Read for the scaffolder alone, and never diffed: Schemata models a
    /// column's collation, not a table's. What it buys is judgement about
    /// which columns are worth scaffolding a collation for -- a column that
    /// merely inherits its table's default is not making a claim, and
    /// reproducing it explicitly would turn three deliberate columns into
    /// three hundred lines of noise.
    ///
    /// Empty on SQLite, which has no table default; a column there either
    /// names a collation or is BINARY.
    std::string collation;

    /// Whether this is a virtual table: FTS5, R*Tree and the like. SQLite only.
    ///
    /// Its columns are whatever its module declares, it has no primary key,
    /// and no model can create or alter one, so the scaffolder writes no
    /// entity for it.
    bool virtual_table = false;

    /// The virtual table this one keeps its data for, or empty. SQLite only.
    ///
    /// A virtual table's module stores what it holds in ordinary tables named
    /// after it -- `notes_fts_data`, `notes_fts_idx` and three more for FTS5 --
    /// which only the module may write. Recognised by the suffixes SQLite's
    /// own modules use, and only beside a virtual table of the name they
    /// extend, so an application's `notes_fts_archive` is not taken for one.
    std::string shadow_of;

    /// Every trigger attached to this table.
    ///
    /// SQLite only, and read for two reasons. A table rebuild drops the
    /// table, which drops its triggers with it, so the procedure has to put
    /// them back: Schemata does not model triggers and never diffs them, and
    /// this is what it takes not to destroy one silently. And a trigger name
    /// is scoped to the database rather than to the table, so the name
    /// standing in for `on_update_now` on one table can be held by a trigger
    /// on another -- which has to be visible before it can be dealt with.
    std::vector<SnapshotTrigger> triggers;

    /// Find a column or an index by name, without regard to ASCII case -- the
    /// way every engine here compares those names.
    [[nodiscard]] const SnapshotColumn*     find_column(std::string_view wanted) const;
    [[nodiscard]] const SnapshotIndex*      find_index(std::string_view wanted) const;
    [[nodiscard]] const SnapshotForeignKey* find_foreign_key(std::string_view wanted) const;
    [[nodiscard]] std::vector<const SnapshotColumn*> key_columns() const;
};

/// A live schema, read back.
struct SchemaSnapshot {
    Dialect                    dialect = Dialect::sqlite;
    std::vector<SnapshotTable> tables;

    /// Whether this server stored table names folded to lower case.
    ///
    /// `lower_case_table_names` is non-zero by default on Windows and macOS
    /// and zero on Linux, so the same MySQL model is case-sensitive on one
    /// host and not on another. It is read rather than assumed, because
    /// guessing either way produces drift that never converges: a model
    /// declaring `OrderLine` against a folding server finds no `OrderLine`,
    /// proposes creating it on every run, and the healing run fails with
    /// "table 'orderline' already exists".
    ///
    /// Table names only. Both servers store column and index names with the
    /// case they were declared in, whatever this is set to -- and compare them
    /// without regard to it, which is why `SnapshotTable::find_column` and
    /// `find_index` fold ASCII case on every engine.
    ///
    /// Always true on SQLite, which keeps a table name's case and compares it
    /// without regard to ASCII case, so `ord_case` and `Ord_Case` are one table
    /// there on every host.
    bool folds_table_names = false;

    /// Whether this engine can drop a column in place.
    ///
    /// SQLite gained `ALTER TABLE ... DROP COLUMN` in 3.35, and the SQLite a
    /// distribution ships is often older: 3.34 on Debian 11 and RHEL 9. Where
    /// this is false the differ rebuilds the table without the column instead
    /// -- the same destructive change, made the long way round, and refused
    /// without the same opt-in. True for a snapshot built by hand.
    bool drops_columns_in_place = true;

    /// Find a table, under whatever name-folding this server does.
    [[nodiscard]] const SnapshotTable* find(std::string_view wanted) const;

    /// Whether `a` and `b` name the same table on this server.
    [[nodiscard]] bool same_table_name(std::string_view a, std::string_view b) const;
};

/// Read the live schema through a connection.
///
/// Implemented entirely in terms of SQL over the abstract Connection --
/// `information_schema` on the MySQL family, `pragma_*` on SQLite -- so it
/// lives in sch_core rather than in an engine archive, and needs no vendor
/// header.
///
/// Schemata's own bookkeeping tables and the engines' internal tables are
/// excluded, so the differ never proposes dropping them. So are views: a
/// model describes tables, and a view is not one -- reporting them would have
/// the differ propose dropping every view in the schema. They are invisible
/// here rather than protected, so nothing else in the library knows about
/// them either.
[[nodiscard]] SchemaSnapshot read_schema(driver::Connection& connection);

/// The granularity at which two types can be told apart on this engine.
///
/// SQLite stores affinities, not types: `BOOLEAN`, `INT` and `BIGINT` are
/// indistinguishable once written, as are `TEXT`, `DATETIME` and `DATE`. A
/// differ that compared Schemata's own ColumnType there would report drift
/// forever on a database that is in fact correct.
///
/// Collapsing both sides through this function before comparing is what
/// makes a no-change run produce an empty diff.
[[nodiscard]] ColumnType comparable_type(ColumnType type, Dialect dialect);

/// The type a column was declared as, where the engine keeps only an affinity.
///
/// On SQLite `SnapshotColumn::type` is the affinity SQLite derives from the
/// declared type, which decides how a value is stored and not what the
/// application meant by the column. DATETIME, DATE, BOOLEAN and DECIMAL all
/// have NUMERIC affinity, and a column declared with no type at all has BLOB
/// affinity, which only means that nothing is converted. This reads the
/// declaration for what it says:
///
///     DATETIME, TIMESTAMP     timestamp
///     DATE                    date
///     BOOLEAN, BOOL           boolean
///     DECIMAL, NUMERIC        decimal
///     no declared type        text
///     any other NUMERIC one   text     -- TIME, JSON, UUID, MONEY, STRING, ANY
///
/// and leaves every type SQLite's own rules already name -- the integers, the
/// text types, BLOB, REAL, FLOAT and DOUBLE -- as the affinity says.
///
/// The scaffolder maps a column by this, and the differ accepts a model column
/// of this type as matching the live one. Refusing that would report drift
/// against the very database a model was scaffolded from, and the only heal on
/// offer is rebuilding the application's table to change nothing but its
/// declared types.
///
/// `column.type`, unchanged, on the MySQL family, which keeps the type itself,
/// and for a column whose declared type is not the one its affinity came from
/// -- a snapshot built by hand.
[[nodiscard]] ColumnType declared_column_type(const SnapshotColumn& column, Dialect dialect);

/// The granularity at which two referential actions can be told apart.
///
/// The same argument as `comparable_type`, for the same reason. InnoDB
/// implements RESTRICT and NO ACTION identically and the two servers do not
/// even agree on what to call the result: for one constraint written the
/// same way, MySQL reports NO ACTION and MariaDB reports RESTRICT. SQLite
/// does distinguish them, so only the MySQL family is folded.
///
/// Both sides must be passed through this before comparing. Folding only
/// the value read back would trade one permanent drift for another, since a
/// model that asks for RESTRICT explicitly would then never match.
[[nodiscard]] ReferentialAction comparable_action(ReferentialAction action, Dialect dialect);

/// The granularity at which two collation names can be told apart.
///
/// The third of these, and the same argument again. Collation names are
/// case-insensitive on all three engines, so the comparison folds case while
/// emission stays verbatim. And on SQLite a column with no `COLLATE` clause
/// is `BINARY`, so absent and `BINARY` have to compare equal or a model that
/// says `BINARY` drifts against the database that agrees with it.
///
/// What it deliberately does *not* do is relate one engine's names to
/// another's. `NOCASE` folds the 26 ASCII letters and nothing else, so
/// whether it agrees with `utf8mb4_0900_ai_ci` depends on what is in the
/// column -- a claim about the data that only its owner can make, and the
/// reason a model declares the correspondence rather than inheriting one.
[[nodiscard]] std::string comparable_collation(std::string_view name, Dialect dialect);

/// The prefix reserved for Schemata's bookkeeping tables.
inline constexpr std::string_view internal_table_prefix = "__schemata_";

} // namespace schemata
