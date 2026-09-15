#pragma once

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <schemata/model/model.h>
#include <schemata/sql/dialect.h>

namespace schemata {

/// DDL generation.
///
/// Pure string production: nothing here touches a connection, so every
/// statement Schemata can emit is testable against a golden expectation with
/// no database present. That is where the majority of dialect regressions
/// get caught.

/// Render a column's type in this dialect.
///
/// The pivot of the type system. `ColumnType` is engine-neutral; this is the
/// only place that knows what each engine calls it.
[[nodiscard]] std::string column_type_sql(const Column& column, Dialect dialect);

/// The engine's own collation for each column of one table, by column name.
///
/// Collation aliases are a model concept and resolving one needs the model,
/// so nothing below ever sees an alias: by the time DDL is generated a
/// collation is whatever this engine calls it, or nothing at all. That keeps
/// these functions pure string production, which is what makes every
/// statement Schemata can emit testable without a database.
///
/// Two things put an entry in here, and they are indistinguishable by the
/// time they arrive: a collation the model asked for, and one the database
/// already had that a rewrite must not destroy.
class ColumnCollations {
public:
    void set(std::string_view column, std::string_view collation);

    /// The collation for a column, or empty when it has none.
    [[nodiscard]] std::string_view get(std::string_view column) const noexcept;

    [[nodiscard]] bool empty() const noexcept { return entries_.empty(); }

private:
    std::vector<std::pair<std::string, std::string>> entries_;
};

/// Render one column's definition as it appears inside CREATE TABLE.
///
/// `inline_primary_key` asks for SQLite's special form, where a single
/// integer identity key must be spelled `INTEGER PRIMARY KEY AUTOINCREMENT`
/// on the column itself rather than in a separate clause.
///
/// `collation` is the engine's own name, emitted verbatim as `COLLATE <name>`
/// and refused outright if it is not a bare word -- see `collation_problem`.
///
/// It defaults to nothing so that a caller rendering a column for its own sake
/// -- a test, a tool printing DDL -- need not carry one. **Any caller emitting
/// a statement that will run against a live table must pass it**, including
/// when the model says nothing: a `MODIFY` that omits the collation resets the
/// column to the table default, and a rebuild regenerates the table without
/// it. `collation_for()` in the differ is what works out which value that is.
[[nodiscard]] std::string column_definition_sql(const Column&    column,
                                                Dialect          dialect,
                                                bool             inline_primary_key,
                                                std::string_view collation = {});

/// `CREATE TABLE`, including primary key and foreign key clauses.
///
/// Unique constraints are *not* emitted as constraints. They are unique
/// indexes, because that is how both engines report them when read back:
/// MySQL lists them in `STATISTICS` and SQLite in `pragma_index_list`.
/// Emitting them the way they are read keeps the differ from seeing drift that
/// is not there.
///
/// By default every index is left to `table_index_statements`. With
/// `with_indexes` on the MySQL family they are declared inside this statement
/// instead -- `UNIQUE KEY` and `KEY` under the same names and columns, which
/// read back identically -- so that a new table and its indexes arrive in one
/// statement where every statement commits on its own. SQLite has no inline
/// index syntax, and `with_indexes` changes nothing there.
[[nodiscard]] std::string create_table_sql(const Table& table, Dialect dialect,
                                           const ColumnCollations& collations   = {},
                                           bool                    with_indexes = false);

/// The triggers a table needs that its column definitions could not express.
///
/// Empty on the MySQL family, which says `ON UPDATE CURRENT_TIMESTAMP` in the
/// column itself. SQLite has no such clause, so a column that asks for it
/// gets an `AFTER UPDATE` trigger instead -- one per column, named after it,
/// so that adding or dropping one touches nothing else.
[[nodiscard]] std::vector<std::string> table_trigger_statements(const Table& table,
                                                                Dialect     dialect);

/// The name of the trigger backing `on_update_now` for one column.
[[nodiscard]] std::string on_update_trigger_name(std::string_view table,
                                                 std::string_view column);

/// Drop a trigger. SQLite scopes trigger names per database, not per table,
/// so no table is named here.
[[nodiscard]] std::string drop_trigger_sql(std::string_view name, Dialect dialect);

/// Every index statement for a table, including those implied by a column
/// marked unique.
[[nodiscard]] std::vector<std::string> table_index_statements(const Table& table,
                                                              Dialect      dialect);

/// The name of the unique index implied by a column marked `unique()`.
///
/// Deterministic, so that the differ can match what it reads back against
/// what the model implies.
[[nodiscard]] std::string implicit_unique_index_name(std::string_view table,
                                                     std::string_view column);

[[nodiscard]] std::string create_index_sql(std::string_view table, const Index& index,
                                           Dialect dialect);
[[nodiscard]] std::string drop_index_sql(std::string_view table, std::string_view index,
                                         Dialect dialect);

[[nodiscard]] std::string drop_table_sql(std::string_view table, Dialect dialect);

/// `ALTER TABLE ... RENAME TO ...`. The one ALTER all three engines agree on.
[[nodiscard]] std::string rename_table_sql(std::string_view from, std::string_view to,
                                           Dialect dialect);

/// `ALTER TABLE ... ADD COLUMN`.
///
/// SQLite restricts this more than MySQL does: the column cannot be a
/// primary key or unique, and cannot be NOT NULL without a default. Callers
/// that need those must rebuild the table instead.
[[nodiscard]] std::string add_column_sql(std::string_view table, const Column& column,
                                         Dialect dialect, std::string_view collation = {});

[[nodiscard]] std::string drop_column_sql(std::string_view table, std::string_view column,
                                          Dialect dialect);

/// `ALTER TABLE ... MODIFY COLUMN`, for the MySQL family only.
///
/// SQLite has no equivalent at all, which is why the differ has to be able
/// to express a table rebuild rather than only a list of ALTERs.
[[nodiscard]] std::string modify_column_sql(std::string_view table, const Column& column,
                                            Dialect dialect,
                                            std::string_view collation = {});

[[nodiscard]] std::string add_foreign_key_sql(std::string_view table, const ForeignKey& fk,
                                              Dialect dialect);
[[nodiscard]] std::string drop_foreign_key_sql(std::string_view table, std::string_view name,
                                               Dialect dialect);

/// True when a single integer identity primary key must be declared inline.
///
/// SQLite's `AUTOINCREMENT` is only legal on a column declared exactly
/// `INTEGER PRIMARY KEY`, so such a table cannot use a separate primary key
/// clause.
[[nodiscard]] bool uses_inline_identity_key(const Table& table, Dialect dialect);

} // namespace schemata
