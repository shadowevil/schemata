# Plan: sch_core

The engine-agnostic half. Pure standard C++20 -- no vendor headers, no
platform conditionals, nothing to link beyond the standard library.

Everything here is testable without a database, which is the point: the bulk
of the suite must run in CI with no server, no container and no credentials.
Only the engine plans need live instances.

## Status

| Phase | Item | State |
|---|---|---|
| 0 | Dialect enum, identifier quoting and validation | done |
| 0 | Error hierarchy (Q4 decided: exceptions) | done |
| 0 | Abstract `driver::Connection` and `Statement` | done |
| 1 | Value model and type mapping | done |
| 2 | Entity metadata: `describe()`, `EntityBuilder`, `Model` | done |
| 3 | `Expr` AST and SQL emitter | done |
| 4 | Query DSL | done |
| 5 | Materialiser | done |
| 6 | Change tracker and `save_changes()` | done |
| 7 | `SchemaSnapshot` and `Differ` | done |
| 8 | Migration history and `Migrator` | done |
| 9 | `ConnectionPool` and `Context` | done |
| 10 | Scaffold code emitter | done |

## Phase 0 -- foundation

Done: `Dialect`, `identifier_delimiter`, `quote_identifier`,
`identifier_problem`, `max_identifier_length`.

**Q4 is decided: exceptions**, with a typed hierarchy rooted at
`schemata::error`. A `Result<T>` in C++20 means hand-rolling a custom type
that then appears in the return type of every fallible function, which cuts
against D7. The genuine objection -- that a constraint violation is expected
rather than exceptional -- is answered by API shape instead: operations whose
failure is routine are spelled so failure is not an error (`find()` returns
`std::optional<T>`). See D11 in DESIGN.md.

`constraint_violation` and its subtypes are normalised across engines: the
same logical violation raises the same C++ type from SQLite, MySQL and
MariaDB, which report entirely unrelated numbers for it.

Tests: 16 core cases covering quoting round-trips, delimiter doubling, NUL
and empty rejection, length limits, trailing-space rejection. No database.

## Phase 1 -- value model

A `Value` variant covering the D7 type table, plus `ValueConverter<T>` as the
customisation point for enums and user types.

Decisions to make here:

- Datetime representation is per-dialect (D7): `DATETIME(6)` on the MySQL
  family, ISO-8601 `TEXT` on SQLite. The conversion belongs in the value
  layer, not in each driver, so both drivers see the same `Value`.
- `std::vector<std::byte>` for BLOB rather than `std::string`, so binary and
  text never get confused at the boundary.

Tests: round-trip every type through `Value`, converter registration,
null handling for `std::optional<T>`.

## Phase 2 -- entity metadata

`describe()` runs once at startup and produces a runtime `Model`:

    template <> struct schemata::Entity<User> {
        static void describe(schemata::EntityBuilder<User>& e) {
            e.table("users");
            e.key(&User::id).identity();
            e.prop(&User::email).max_length(255).required().unique();
            e.has_many(&User::posts).with_one(&Post::author)
             .foreign_key(&Post::author_id).on_delete(schemata::Cascade);
        }
    };

Member pointers serve two masters: the compile-time handle for the query DSL,
and the runtime offset the materialiser writes through.

Column names default to member names unchanged -- snake_case in, snake_case
out -- because inventing a naming convention costs more surprise than it
saves typing.

Validate every identifier through `identifier_problem()` at model-build time,
not at migration time. A model with a 70-character column name should fail
before it ever reaches a server.

Tests: model construction, default naming, override naming, relationship
wiring, duplicate column detection, identifier validation failures.

## Phase 3 -- Expr AST and SQL emitter

Per D1: operators are templates one layer deep, and lower immediately to
runtime `Expr` nodes.

    col(&User::email) == email        ->  Binary{Eq, Column{users.email}, Param{0}}

The emitter walks `Expr` and produces SQL text plus an ordered parameter
list. It is dialect-aware but backend-free: emitting MySQL SQL must not
require a MySQL connection.

This is the single most testable component in the project. Golden-file tests
comparing emitted SQL per dialect, with zero database, should catch the large
majority of dialect regressions.

Tests: every operator, precedence and parenthesisation, parameter ordering,
identifier quoting inside expressions, all three dialects.

## Phase 4 -- query DSL

    db.query<User>()
      .where(col(&User::email) == email && col(&User::active) == true)
      .order_by(desc(&User::created_at))
      .take(20)
      .to_vector();

Type errors surface at the surface: `col(&User::email) == 5` must not
compile. Use concepts for the constraint so the diagnostic is one line.

`include()` populates value navigations (D3). No lazy loading, no cursors.

Done: `where`, `order_by`/`asc`/`desc`, `take`, `skip`, `to_vector`, `first`,
`count`, `any`, `remove`, `to_sql`, `include`. `QueryPlan` holds everything
that does not depend on the entity type, so the SQL building is compiled once
rather than once per entity, and is testable without naming an entity.

`include()` runs a second statement rather than a join -- a deliberate
departure from what phase 5 first assumed. See "Loading a navigation" in
DESIGN.md for why.

Navigations are declared in `describe()` with `has_many` and `has_one`. They
are recorded on the `Table` beside the columns but are not columns: they do
not reach the DDL, the fingerprint, an INSERT or a SELECT, which is why
declaring one can never cause drift.

## Phase 5 -- materialiser

Result rows to entities, writing through member pointers, handling
nullability and converters.

Done: scalar materialisation, reading positionally in the model's declaration
order so a column added out of band cannot shift the mapping. Covered against
all three live engines, including the cases where the engine stores something
differently from how C++ spells it -- a boolean as a number, a timestamp as
text with microseconds, a null as distinct from empty.

The join shape this phase originally reserved -- one parent row arriving
repeated across its children, to be collapsed on the way in -- is not needed.
`include()` fetches related rows in their own statement, so every row the
materialiser sees belongs to exactly one entity and nothing has to be
de-duplicated. Related rows go through the same `materialise()` as a
top-level query, reached through the type-erased `attach` the navigation
carries.

## Phase 6 -- change tracker

Snapshot on `track()`, diff on `save_changes()`, emit minimal UPDATEs.
Explicit `add()`, `track()`, `remove()` and `forget()` alongside.

Ordering follows the foreign keys: inserts parent-first, deletes in reverse.
Tables in a cycle keep the order they were registered in, since no automatic
ordering can tell which row of a self-referencing table comes first.

The whole batch runs in one transaction, so a violation partway takes the
rest with it. A generated key is read back into the entity after its insert.

One thing it deliberately does not do: fill in a child's foreign key from a
parent added in the same call. Navigations are value containers with no link
back to the parent object (D3), so nothing can know that `post.author_id` was
meant to follow `user.id`. Save the parent, assign the key, save the child.
Deletes have no such gap.

Row statements live in `sql/dml.h` alongside the DDL emitters, take the
entity as `const void*` through the model's type-erased accessors, and so are
neither templates nor dependent on a database.

## Phase 7 -- SchemaSnapshot and Differ

`SchemaSnapshot` is the engine-neutral description of a live schema. Each
engine plan supplies a reader that produces one.

`Differ(desired: Model, actual: SchemaSnapshot) -> vector<SchemaOperation>`.

The safety rail from D4 lives here: classify each operation as additive,
widening, or destructive, and refuse the destructive ones unless opted in.

Done, including the rebuild plan the SQLite plan asked this phase to leave
room for. An operation carries a *list* of statements rather than one, so a
table rebuild is an operation like any other: on the MySQL family a column
change is an `ALTER`, and on SQLite everything a table needs folds into a
single `rebuild_table` whose statements create the table beside the old one,
copy the rows across and swap them over. A rebuild's severity is the worst of
everything it absorbs, so one that also drops a column is refused like the
drop would be.

A foreign key the database has and the model does not is reported too, on
both families: a constraint nobody declared still refuses writes, and
attesting to a schema means saying so.

What cannot live in a statement list is the scaffolding around a SQLite
rebuild -- `foreign_keys` off, `foreign_key_check`, `foreign_keys` back on --
because that pragma is a no-op inside a transaction. `ensure_schema` owns it.

Tests: hand-built `Model` against hand-built `SchemaSnapshot`, no database.
Every operation kind, plus the no-drift case, which must produce an empty
diff -- the phantom-drift bug class is the one that makes a differ useless.
The rebuild's statement order is pinned separately in `test_rebuild.cpp`.

## Phase 8 -- migration history and Migrator

`__schemata_migrations` records applied migrations; `__schemata_meta` holds
the model fingerprint from D4.

Done. A `Migration` is an id, a description and an ordered list of
statements, and `migrate()` applies the pending ones in id order.

**Hand-written SQL only, deliberately.** The plan originally said "some
generated by the differ and some hand-written". Generating them would mean
storing the previous model to diff against, which is the snapshot file EF
Core keeps and a second source of truth this library does not want -- and it
would duplicate what `ensure_schema()` already does better, since that
diffs against the database rather than against a record of what someone
believed the database to be. So migrations carry only the steps a differ can
never infer: renames, backfills, data moves. The usual startup is both, in
order -- `migrate()` first, then `ensure_schema()`.

**Checksums.** The statements are hashed with the id and recorded, so
editing a migration that has already run is reported rather than silently
ignored. The database holds what it used to say, and nothing will ever apply
the difference. `MigrateOptions::allow_changed` forgives it and updates the
record, which is the right answer when the edit genuinely changes nothing.

**Resumption.** MySQL DDL is non-transactional (see the MySQL plan), so
progress is recorded after every statement and a migration that fails resumes
from the statement after the last one that got through. On SQLite the whole
migration is a transaction and there is nothing to resume. A migration that
failed *and was edited since* is refused either way: statement 3 of the
version the database got through is not necessarily statement 3 of this one.

Tests: 15 cases run against all three engines -- ordering asserted by SQL
that fails in any other order rather than by reading the history back, the
history contents, a dry run, both refusals, resumption, and an empty list
that does not even create the history table.

## Phase 9 -- ConnectionPool and Context

Done. The pool owns connections, validates liveness on checkout, evicts idle
ones above `min_size`, and hands out RAII leases. A lease may outlive the
pool: the shared state is kept alive by the leases, so a lease returned
during shutdown closes its connection rather than writing through a dangling
pointer.

The factory is a callback rather than connection options, which is what keeps
the pool in sch_core -- it never names an engine, so it needs no vendor
header and works with whichever archive was linked.

`Context` holds one lease, a model and a change tracker, and is
single-thread-affine per D9. `Transaction` is the RAII guard; `Context::Scope`
is the same thing plus the Context's own bookkeeping, so `save_changes()`
inside one joins the open transaction rather than nesting -- which neither
engine supports, and which MySQL would fail at silently by committing
whatever was in flight.

Tests: 14 pool cases against a fake connection, which is the only way to make
"the server hung up while it was idle" deterministic, plus 10 Context cases
per engine against a live server.

## Phase 10 -- scaffold emitter

Takes a `SchemaSnapshot` and emits C++. Shares the reader with the differ so
the two can never drift.

Output shape follows EF Core: one file per entity plus one context file
holding every `describe()` block.

C++ has no partial classes, so hand edits are preserved via an
`#include "User.custom.inl"` hook inside the generated struct. Pragmatic and
ugly; the alternatives are worse.

Relationship inference: FK constraints become navigations, and a table whose
primary key is exactly two foreign keys becomes a many-to-many join.

Done. `schemata scaffold --from <connection> --out <dir>`, with the emitter
in sch_core so it is testable without a tool or a database.

Naming: a table becomes a singular PascalCase entity, columns keep their
database spelling as member names. A name that is a C++ keyword or is not a
valid identifier is repaired, and where that changes the spelling the
explicit `prop("col", &T::member)` form is emitted instead of the macro,
since the macro requires the two to match.

A single-column unique index becomes `.unique()` rather than an explicit
index, because that is how the DDL emitter writes it -- scaffolding it back
as an index would produce a model that drifts against the database it came
from. Indexes backing a constraint are skipped for the same reason.

Composite foreign keys are flagged in a comment rather than mis-emitted, and
a join table (a primary key of exactly two single-column foreign keys) is
called out, since the model layer has no many-to-many declaration yet.

Tests: 17 fixture cases with no database, plus one per engine that scaffolds
a schema Schemata itself built.
