# Plan: sch_sqlite

SQLite backend. Links a system SQLite or the public-domain amalgamation
supplied by the implementer; neither is vendored.

Easiest engine to test (in-memory databases, no server, no credentials) and
the hardest to migrate (no real `ALTER`, no real types). Do it first: the
test loop is instant, and the awkward parts expose differ bugs that would be
much slower to find against a server.

## Status

| Phase | Item | State |
|---|---|---|
| 1 | Connect, WAL, busy timeout, foreign keys | done |
| 2 | Prepared statements: bind, step, column | done |
| 3 | Transactions and savepoints | done |
| 4 | Schema reader | done |
| 5 | Type affinity normalisation | done |
| 6 | DDL emitter, including table rebuild | done |

## Phase 1 -- connect

Done. `sqlite3_open_v2` with `READWRITE | CREATE | URI`, then in order:

1. `sqlite3_busy_timeout` **first**, so the pragmas below wait for a
   competing writer rather than failing outright on a contended file.
2. `PRAGMA journal_mode=WAL` -- skipped for `:memory:`, which has no WAL.
3. `PRAGMA foreign_keys=ON` -- off by default in SQLite, which silently
   turns every declared relationship into documentation.

`sqlite3_close_v2` rather than `close` in the destructor: it succeeds with
unfinalised statements outstanding, deferring the close until the last one is
released. Destructors must not fail.

## Phase 2 -- prepared statements

`sqlite3_prepare_v2`, the `sqlite3_bind_*` family, `sqlite3_step`, the
`sqlite3_column_*` family, `sqlite3_finalize`.

Watch for:

- **Parameter indices are 1-based.** Column indices are 0-based. In the same
  API. This will be gotten wrong at least once.
- `SQLITE_TRANSIENT` vs `SQLITE_STATIC` on text and blob binds. Use
  `TRANSIENT` unless the buffer provably outlives the step, because the
  failure mode of guessing wrong is a use-after-free rather than an error.
- `sqlite3_step` returns `SQLITE_ROW` or `SQLITE_DONE` on success; anything
  else is an error, and the message comes from `sqlite3_errmsg` on the
  *connection*, not the statement.
- Column type is per-value, not per-column (see phase 5). `sqlite3_column_type`
  reports what this row actually holds.

Tests: bind and read back every type in D7, nulls, empty strings, embedded
NULs in blobs, large blobs, parameter count mismatches.

## Phase 3 -- transactions and savepoints

`BEGIN` / `COMMIT` / `ROLLBACK`, with `SAVEPOINT` / `RELEASE` /
`ROLLBACK TO` for nesting. RAII scope guard that rolls back if not committed.

SQLite has exactly one writer at a time. `BEGIN IMMEDIATE` acquires the write
lock up front rather than on first write, which converts a mid-transaction
`SQLITE_BUSY` into a clean failure at the start. Prefer it for anything that
will write.

Tests: commit, rollback, rollback on scope exit, nesting, nested rollback
leaving the outer transaction intact, concurrent writers hitting the busy
timeout.

## Phase 4 -- schema reader

No `information_schema`. The sources are:

| Need | Source |
|---|---|
| Tables | `sqlite_master WHERE type='table'` |
| Columns | `pragma_table_info(t)` -- or `table_xinfo` for hidden/generated columns |
| Foreign keys | `pragma_foreign_key_list(t)` |
| Indexes | `pragma_index_list(t)`, then `pragma_index_info(i)` per index |
| Original DDL | `sqlite_master.sql` |

Exclude `sqlite_%` internal tables and the `__schemata_%` bookkeeping tables
from the snapshot, or the differ will try to drop them.

`pragma_table_info` does not report unique constraints -- those appear as
auto-indexes in `pragma_index_list` with `origin` of `u` (unique constraint)
or `pk` (primary key). Distinguishing those from explicitly created indexes
matters, because the differ must not try to `CREATE INDEX` for something a
constraint already implies.

Tests: build a schema with every feature, read it back, assert the snapshot.

## Phase 5 -- type affinity normalisation

**The fiddliest part of the whole project.** Budget accordingly.

SQLite has no column types, only affinities, and it derives the affinity from
whatever string appeared in the DDL using five rules applied in order
(`INT` substring means INTEGER affinity, `CHAR`/`CLOB`/`TEXT` means TEXT, and
so on). `VARCHAR(255)`, `TEXT` and `NVARCHAR` all collapse to TEXT affinity.

If the differ compares declared type strings, it reports drift forever on a
database that is in fact correct. It must compare *affinities*, normalised
through the same rules SQLite itself uses.

Corollary: SQLite cannot tell you a column was declared `VARCHAR(255)` in any
way the differ can act on, so length constraints are not enforceable there.
Record the declared string in the snapshot for scaffolding, compare only the
affinity for diffing.

Tests: the affinity rules directly, against the table in the SQLite docs.
Then round-trip: create with every spelling, read back, assert no drift.

## Phase 6 -- DDL emitter and the table rebuild

SQLite supports `CREATE TABLE`, `DROP TABLE`, `CREATE INDEX`, `DROP INDEX`,
`ALTER TABLE ... RENAME TO`, `ALTER TABLE ... RENAME COLUMN`,
`ALTER TABLE ... ADD COLUMN`, and `ALTER TABLE ... DROP COLUMN` (3.35+).

It supports nothing else. No `ALTER COLUMN`, no `DROP CONSTRAINT`, no adding
a constraint to an existing table.

`ADD COLUMN` additionally cannot take a non-constant default, cannot be
`PRIMARY KEY` or `UNIQUE`, and cannot be `NOT NULL` without a default.

Everything the differ cannot express as one of those becomes a **table
rebuild**, which is a documented twelve-step procedure:

1. `PRAGMA foreign_keys=OFF`
2. Begin a transaction
3. Record existing indexes, triggers and views from `sqlite_master`
4. Create the new table under a temporary name
5. Copy the data across with `INSERT INTO ... SELECT`
6. Drop the old table
7. Rename the new table into place
8. Recreate indexes, triggers and views
9. `PRAGMA foreign_key_check`
10. Commit
11. `PRAGMA foreign_keys=ON`
12. Verify

Steps 1 and 11 are outside the transaction because `foreign_keys` is a no-op
inside one. Step 9 is what catches a rebuild that silently orphaned rows.

The differ must therefore produce a *rebuild plan*, not just a list of
`ALTER` statements. Design phase 7 of the core plan with this in mind: if the
operation list assumes ALTERs, SQLite will not fit it.

Done, with two departures from the list above.

**Step 7 is pinned to legacy behaviour.** `PRAGMA legacy_alter_table=ON`
brackets the rename. Without it SQLite 3.25 and later rewrites references to
the renamed table inside views and triggers, and errors outright on a view
left pointing at the table just dropped -- so the documented procedure needs
the flag that turns the clever rename back into a plain one.

**Steps 3 and 8 cover triggers, not views.** Triggers are read into the
snapshot as their `CREATE TRIGGER` text and replayed after the rename,
because `DROP TABLE` takes them with it and Schemata does not model them, so
nothing else would put them back. Views are untouched: SQLite stores a view
as text and never validates it until it is used, so one over a rebuilt table
keeps working by itself.

**What a rebuild cannot preserve.** Implicit rowids. Copying the rows gives
every one of them a new rowid, so anything keyed on `rowid` rather than on a
declared key -- an FTS5 external-content index, a replayed trigger that reads
it -- points somewhere else afterwards. Schemata models none of those, and
the AUTOINCREMENT high-water mark of a declared integer key *is* preserved
(read from `sqlite_sequence` into the snapshot and put back after the
rename), so this only bites a table whose key is not an integer.

The differ produces the rebuild plan, which is what phase 7 of the core plan
was told to leave room for. All of a table's differences fold into a *single*
rebuild operation: two column changes and a foreign key change are one copy
of the table, not three, and the rebuild's severity is the worst of
everything it absorbs, so one that also drops a column is refused like the
drop would be. The scaffolding that cannot live in a statement list --
`foreign_keys` off, `foreign_key_check`, `foreign_keys` back on -- belongs to
`ensure_schema`, because the pragma is a no-op inside a transaction.

Tests: `test_rebuild.cpp` pins the statement order without a database (copy
before drop, drop before rename, rename before the indexes, since index names
are schema-wide). `rebuild_sqlite.h` runs the whole thing live with data
present: a widening change, a dropped column, a foreign key added and
removed, a trigger recreated and re-fired, an identity key that keeps
generating, a rebuild that would orphan rows rolled back, and enforcement
restored on both the success and the failure path.

## Test environment

In-memory (`:memory:`) for speed, plus a temp-file database for anything
touching WAL or concurrency, since `:memory:` has neither. No credentials, no
server, no cleanup beyond deleting the temp file.
