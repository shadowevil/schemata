# Trial E -- composite keys, relationships, migrations at scale, value fidelity

Round 2. An adversarial trial against the **installed package**, aimed at
everything round 1 explicitly never reached: composite primary keys,
`include()` fan-out over `has_many`, the destructive opt-in paths, savepoints
under concurrency, blob and decimal boundary values, migrations at scale with
`--custom-hooks`, and SQLite `identity_sequence` preservation across a
rebuild.

A multi-tenant warehouse/inventory domain -- 8 entities with 2-, 3- and
4-column primary keys, text and nullable key columns, self-referencing and
text-keyed navigations -- driven by **18 probe programs, ~2,900 lines**,
against SQLite 3.53.4, MySQL 8.4.8 and MariaDB 12.3.3.

**Verification status.** E1a, E1b, E1c, E2, E3, E5 and E6 have been
**confirmed statically against the source**, independently of the trial's runs; each is
noted in place. E6's `remove()` half is confirmed too, but its root cause is
*not* the one the trial proposed -- see the note there. E4, E5, E7, E8, E9 and
E10 are on the trial's word.

The trial found **three permanent schema wedges** sharing one root cause, one
**phantom drift** on the most natural spelling a user could write, and two
silent cross-engine value divergences.

---

## E1. Destructive operations carry no dependency ordering

**Permanent schema wedge. Three shapes, one defect.**

### E1a. `drop_column` before the `drop_index` that covers it

**All three engines.**

Model v1 has `SCH_PROP(e, tag).max_length(40).indexed("IX_doc_tag")`; v2
removes `tag`. The planned diff:

```
drop_column doc.tag
    ALTER TABLE "doc" DROP COLUMN "tag"
drop_index doc.IX_doc_tag
    DROP INDEX "IX_doc_tag"
```

**Confirmed in source.** `build_diff` calls `diff_columns` before
`diff_indexes` before `diff_foreign_keys` (`src/schema/differ.cpp:1010-1013`)
and appends each one's operations in that order. Nothing re-sorts them
afterwards, so a drop always precedes the drop that must come first.

On **SQLite** the column drop is refused and the diff can never be applied:

```
R1 error: schemata: executing 'ALTER TABLE "doc" DROP COLUMN "tag"': error in index
IX_doc_tag after drop column: no such column: "tag" - should this be a string literal
in single-quotes? (sqlite 1)
R1 column 'tag' still present: yes
R1 index IX_doc_tag still present: yes
[FAIL] R1: a SECOND ensure_schema succeeded
[FAIL] R1: no drift after two runs
```

On **MySQL/MariaDB** the column drop succeeds, the engine auto-drops the
orphaned index, and the explicit `DROP INDEX` then fails on an object that no
longer exists:

```
R1 error: schemata: executing 'DROP INDEX `IX_doc_tag` ON `doc`': Can't DROP
'IX_doc_tag'; check that column/key exists (mysql 1091)
mariadb 1091: Can't DROP INDEX `IX_doc_tag`; check that it exists
```

There the end state is correct and a second run succeeds -- but the first run
throws and the fingerprint is not recorded, so a startup calling
`ensure_schema()` dies on a deploy that in fact worked.

Removing an indexed column is routine. On SQLite the model can never again be
applied.

### E1b. `DROP TABLE` not ordered by foreign key

**MySQL/MariaDB always; SQLite when referenced rows exist.**

Two out-of-model tables, `aaa_parent` referenced by `zzz_child`. Drops come
out in name order, the reverse of what is safe:

```
planned diff:
  drop_table aaa_parent    DROP TABLE `aaa_parent`
  drop_table zzz_child     DROP TABLE `zzz_child`

R2 error: schemata: executing 'DROP TABLE `aaa_parent`': Cannot drop table
'aaa_parent' referenced by a foreign key constraint 'FK_zzz' on table 'zzz_child'. (mysql 3730)
R2 aaa_parent: still there, zzz_child: still there
mariadb 1451: Cannot delete or update a parent row: a foreign key constraint fails
sqlite  787: FOREIGN KEY constraint failed
```

**Confirmed in source.** `src/schema/differ.cpp:1030` walks `actual.tables`
in the order the reader produced (name order) and appends a `drop_table` per
entry. `creation_order()` -- which topologically sorts by foreign key -- exists
at `differ.cpp:876` and is called only for creates, at `differ.cpp:952`.

Neither table ever goes; repeat runs make no progress. `drop_extra_tables`
exists for exactly this -- clearing migration leftovers -- and a leftover set
of two related tables is the normal shape of one.

### E1c. `drop_column` before the `drop_foreign_key` that needs it

**MySQL, MariaDB.**

```
planned diff:
  drop_column doc.other_id          ALTER TABLE `doc` DROP COLUMN `other_id`
  drop_foreign_key doc.FK_doc_other ALTER TABLE `doc` DROP FOREIGN KEY `FK_doc_other`
  drop_table other                  DROP TABLE `other`

R3 error: schemata: executing 'ALTER TABLE `doc` DROP COLUMN `other_id`': Cannot drop
column 'other_id': needed in a foreign key constraint 'FK_doc_other' (mysql 1828)
mariadb 1553: Cannot drop index 'FK_doc_other': needed in a foreign key constraint
```

**Fix (all three).** Order destructive operations by dependency before
applying: `drop_index` and `drop_foreign_key` must precede the `drop_column`
they cover, and `drop_table` operations must be topologically sorted by the
*snapshot's* foreign keys and emitted in reverse creation order -- the library
already ships `creation_order()` doing exactly this for creates, it is simply
not consulted for drops. On the MySQL family, additionally suppress a
`DROP INDEX` whose index the engine removes implicitly with its last column.

Repro: `src/t7_droporder.cpp`, scenarios R1/R2/R3.

---

## E2. A mixed-case table name produces permanent phantom drift, and the healing run crashes

**Phantom drift + crash. MySQL, MariaDB** (any server with
`lower_case_table_names != 0` -- the default on Windows and macOS). **SQLite
unaffected.**

```cpp
e.table("OrderLine");   // camel case, as an EF Core user would write it
```

```
== mysql ==
  [info] lower_case_table_names = 1
  [ok]   model validates
  [info] first ensure_schema applied 1
  [info] table in the database: [orderline]
  [FAIL] no drift right after creating the table
  [info] 1 difference(s) between the model and the database:
  [   additive] create table 'OrderLine'

  [info] second ensure_schema applied 0, skipped_by_fingerprint=yes
  [FAIL] a healing run with ignore_fingerprint succeeds
  [info]   schemata: executing 'CREATE TABLE `OrderLine` (...)':
           Table 'orderline' already exists (mysql 1050)
```

**Confirmed in source.** `SchemaSnapshot::find` (`src/schema/reader.cpp:1188`)
matches with `t.name == wanted`, a byte comparison with no folding. The
`comparable_action` helper that implements exactly the fold-both-sides pattern
this needs sits immediately below it at `reader.cpp:1194`.

The server folds the table name; the differ compares it case-sensitively, so
it never finds the table it just created. The damage is masked **only** by the
fingerprint fast path, and both documented escapes from that path break:

- `verify_schema()` -- documented as "suitable as a deploy gate or a startup
  assertion" -- reports permanent additive drift on a database that is
  correct.
- `DiffOptions::ignore_fingerprint` -- documented as "set this when healing
  out-of-band changes is the point" -- throws `1050 Table already exists`.

**Scope is precisely table names.** Mixed-case *column* and *index* names were
checked in the same run and are clean on all three engines:

```
== mysql: mixed-case column and index names ==
  [ok]   no drift for mixed-case column/index names
  [ok]   healing run succeeds for mixed-case column/index
```

`e.table("OrderLine")` is the most natural spelling in a library whose stated
model is EF Core, where the default table name *is* the class name. The
failure is invisible on a fresh build and appears the first time someone runs
the deploy gate.

**Fix.** The differ already has this pattern three times -- `comparable_type`,
`comparable_action`, `comparable_collation`. Add `comparable_table_name`
folding case on the MySQL family when the server reports
`lower_case_table_names != 0`, applied to both sides. Alternatively have
`validate()` refuse a non-lower-case table name for those dialects, which at
least fails loudly at the point of the mistake.

Repro: `src/t18_casedrift.cpp`.

---

## E3. `Context` accepts a temporary `Model`; `ChangeTracker` deliberately refuses one

**Latent use-after-free presenting as a silent no-op. All engines,
compile-time.**

`ChangeTracker` declares `explicit ChangeTracker(const Model&&) = delete` with
the comment *"A tracker outlives the expression that made it, so a temporary
model would dangle from the first call onwards. Refused at compile time rather
than left to surface as a crash somewhere else."* `Context` -- "the front
door" in its own header -- has no such deletion and holds the same
`const Model*`.

**Confirmed in source.** `include/schemata/query/tracker.h:56` carries the
deletion; `include/schemata/context/context.h` deletes only copy construction
and assignment (lines 117-118).

```
== compile-time lifetime guards ==
  [ok]   ChangeTracker refuses a temporary Model at compile time
  [FAIL] Context also refuses a temporary Model at compile time
```

Hit for real while writing an unrelated test.
`Context c(*db, note_model()); c.ensure_schema();` compiled, ran, and:

```
[FAIL] threw: schemata: executing 'DELETE FROM note': no such table: note (sqlite 1)
```

`ensure_schema()` read a destroyed `Model`, saw no tables, created nothing,
and reported success. It did not crash; it silently did nothing.

`Model app_model() { ... }` factory functions are the idiom **the scaffolder
itself generates** (`make_warehouseschema_model()`), so
`Context ctx(db, make_warehouseschema_model())` is the obvious thing to write.

**Fix.** `Context(driver::Connection&, const Model&&) = delete;` and
`Context(ConnectionPool::Lease, const Model&&) = delete;`. One line each, and
the guard already exists next door. Worth the same for `from(connection,
model)`, whose header documents the hazard in prose but does not enforce it.

Repro: `src/t17_sweep.cpp`.

---

## E4. `.decimal(precision, scale)` is silently not honoured on SQLite

**Silent cross-engine divergence / docs. SQLite.**

Identical model, identical C++, different stored values. `money` is
`DECIMAL(12,4)`, `whole` is `DECIMAL(15,0)`:

| written | MySQL / MariaDB store | SQLite stores |
| --- | --- | --- |
| `1.00005` -> money | `1.0001` | `1.00005` |
| `1.4` -> whole | `1` | `1.4` |
| `2.5` -> whole | `3` | `2.5` |
| `1.0e9` -> money | **rejected**, `mysql 1264 Out of range value` | **silently stored as `1000000000`** |

```
== sqlite: decimal boundaries ==
  [info] decimal 'rounds up' engine: 1.00005 | 1.4 | 5.0e-11
  [info] decimal overflow (1e9 into DECIMAL(12,4)): <accepted>
  [info]   stored as: 1000000000
== mysql: decimal boundaries ==
  [info] decimal 'rounds up' engine: 1.0001 | 1 | 0.0000000001
  [info] decimal overflow: Out of range value for column 'money' at row 1 (mysql 1264)
```

This *is* SQLite's behaviour -- NUMERIC affinity, not DECIMAL -- so the engine
is doing the folding. The defect is that the library does not say so.
`.decimal()`'s header reads *"The engine then holds the digits rather than the
nearest binary fraction to them"* with no SQLite caveat, while the
neighbouring `max_length()` and `precision()` docs both carry explicit ones.
The omission reads as an oversight, not a decision.

`.decimal()` exists for money. A team that develops against SQLite and deploys
to MySQL will see totals change, and an over-range value SQLite accepts is
rejected in production.

**Fix.** Document it in `ColumnBuilder::decimal` in the same voice as the
neighbouring caveats. For stronger parity the SQLite driver could round to
`scale` on bind and range-check against `precision` -- it already does exactly
this class of check for `uint64`.

Repro: `src/t9_values.cpp`.

---

## E5. A NaN `double` silently becomes NULL on SQLite

**Silent data loss. SQLite.**

Into a **nullable** `double` column (`std::optional<double>`):

```
== sqlite: NaN into a nullable double ==
  [info] accepted. IS NULL -> 1, read back as <null>
== mysql: NaN into a nullable double ==
  [info] refused: Out of range value for column 'value' at row 1 (mysql 1264)
  [ok]   NaN is refused rather than silently changed
```

MariaDB matches MySQL. On a **non-nullable** column SQLite does raise, but
blames the wrong thing entirely:

```
[info] double NaN: refused -- schemata: step: NOT NULL constraint failed: real_row.d (sqlite 1299)
```

A caller who definitely assigned that column is told it was null.

`+/-Inf` diverges the other way: SQLite stores and returns both bit-exactly;
MySQL and MariaDB reject both with 1264.

**Confirmed in source.** `src/drivers/sqlite/sqlite_driver.cpp:129` calls
`sqlite3_bind_double` with no check at all, three lines after the `uint64`
range check at :119 that produces the exemplary message quoted below. SQLite
stores a NaN double as NULL -- that part is the engine -- but the asymmetry
between the two binds is the library's.

A NaN sentinel reaching a nullable measurement column is stored as NULL with
no error, and nothing downstream can tell it from "not measured".

**Fix.** The SQLite driver should refuse a non-finite `double` at bind time,
exactly as it already refuses an out-of-range `uint64` -- that refusal even
carries an exemplary message. Reusing the pattern makes all three engines
agree and replaces the misleading NOT-NULL diagnostic.

Repro: `src/t10_nanzero.cpp`.

---

## E6. Changing a primary key column is loudly refused -- unless nothing else changed, then silently ignored

**Inconsistent diagnostic. All three engines. No data loss.**

Change a key column *and* an ordinary column, and the message is excellent:

```
[info] throw: schemata: 'warehouse.code' is part of the primary key and was changed on a
tracked entity; delete the row and insert the new one instead
```

Change *only* the key column and the same mistake passes silently:

```
== sqlite: composite key mutated alone ==
  [info] save_changes returned 0 statement(s); affected_rows=1
  [info] throw: <none>
  [info]   row: 1 | NORTH | North depot
```

Identical on MySQL and MariaDB.

**Confirmed in source, and the trial named the mechanism correctly.** The
guard lives in `update_statement` (`src/sql/dml.cpp:128-136`) and does run
before the `assignments.empty()` early return -- but `ChangeTracker::has_work`
(`src/query/tracker.cpp:73-88`) never reaches it, because its per-column loop
skips exactly the columns the guard is about:

```cpp
if (column.identity || column.primary_key || !column.get) {
    continue;
}
```

With only a key column changed, `has_work()` is false, `save_changes` returns
0 before opening a transaction, and `update_statement` is never called.

To its credit the tracker's snapshot is **not** poisoned: a later real edit
still trips the guard correctly (verified in `t3_lostwrite.cpp` case A), so no
data is lost.

### The `remove()` half has a different, more serious cause

The trial reported `remove()` after a key mutation as silently deleting
nothing and attributed it to the same has-work gate. That is **not** what is
happening -- `has_work()` returns true immediately for any entry whose state
is not `unchanged`, so the gate is not involved.

The real cause is in `ChangeTracker::enter` (`src/query/tracker.cpp:40-51`).
Re-registering an already-tracked entity **re-captures its snapshot**:

```cpp
existing.table = table;
existing.state = state;
existing.snapshot.clear();
if (state != EntityState::added) {
    existing.snapshot = capture(*table, entity);
}
```

So `track(e); e.key = "NEW"; remove(e);` replaces the original snapshot with
the mutated one, and the DELETE then addresses a key that was never in the
table. It deletes nothing, silently.

This defeats a protection the code explicitly believes it has.
`apply_rest` deletes by `entry.snapshot` rather than the live entity, and says
why (`tracker.cpp:185-187`):

> By the snapshotted key, not the entity's current one: a key changed on a
> tracked entity would otherwise address a different row entirely, and delete
> it.

The comment is right about the hazard and the call site is right about the
remedy -- but `enter()` has already overwritten the snapshot that remedy
depends on. On a key whose new value *does* exist, this deletes the wrong row
rather than none, which turns a silent no-op into silent data loss.

**Fix.** Two parts. (a) Have `has_work()` count primary-key columns so the
existing `update_statement` guard is reached and the same mistake gets the
same message either way. (b) In `enter()`, do not re-capture the snapshot for
an entry that already has one -- keep the original, which is the whole point
of a snapshot -- or refuse outright when the re-captured key differs from the
one held.

Repro: `src/t2_keymutate.cpp`.

---

## E7. A savepoint outside a transaction commits on the MySQL family and rolls back on SQLite

**Silent cross-engine divergence. All three engines.**

```cpp
db->savepoint("loose");
insert_a_row();
db->rollback_to("loose");
db->release_savepoint("loose");
```

```
== sqlite: S4 savepoint with no transaction open ==
  [info] throw: <none>
  [info] rows after a loose savepoint round trip: ''
== mysql: S4 savepoint with no transaction open ==
  [info] throw: schemata: executing 'ROLLBACK TO SAVEPOINT `loose`': SAVEPOINT loose
         does not exist (mysql 1305)
  [info] rows after a loose savepoint round trip: 'Z '
```

MariaDB matches MySQL. SQLite's `SAVEPOINT` opens a transaction, so the row is
rolled back; the MySQL family's does not, so the row is already committed by
the time `ROLLBACK TO` is attempted -- and the rollback the caller asked for
never happens.

Genuinely each server's own behaviour. Reported because the library's stated
purpose is to remove exactly this class of divergence ("that divergence is
exactly the kind this library exists to remove" -- `migrate.h`), and nothing
in `driver.h`'s savepoint documentation mentions it. Normalise or document;
right now it is neither.

**Fix (if normalising).** Have `savepoint()` refuse, or implicitly `begin()`,
when no transaction is open -- the `Connection` already tracks transaction
state for `Context::Scope`'s nesting guard.

Repro: `src/t8_savepoint.cpp`, S4.

---

## E8. `validate()` accepts any table or column name, while collation names must be bare words

**Inconsistency / docs. All engines. Not a security finding.**

`Model::validate()` is documented to catch "illegal identifiers". It accepts
this without comment:

```cpp
e.table("ev\"il; DROP TABLE item; --");
e.prop(...).column("col\"; DROP TABLE item; --");
```

```
[info] validate() problems for a table named 'ev"il; DROP TABLE item; --': 0
[info] ensure_schema: <succeeded>
[ok]   the canary row survived a table name full of SQL
[info] table in the database: [ev"il; DROP TABLE item; --]
```

**There is no injection** -- the quoting holds, the canary row survived, and on
SQLite the schema round-trips through the differ cleanly. It is an
inconsistency: `Collations::add` enforces a strict bare-word rule for the same
stated reason, and rejects everything the table name was allowed:

```
collation name [with space] -> ... is not a bare word; letters, digits ...
collation name [with"quote] -> ... is not a bare word ...
collation name []           -> collation name is empty
```

On MySQL such a name *also* triggers E2's case-folding drift, so a weird name
is not harmless there.

**Fix.** Either extend `validate()`'s identifier rule to table and column names
on the same bare-word basis, or soften the doc comment, which currently
promises a check that is not performed.

Repro: `src/t17_sweep.cpp`.

---

## E9. Composite keys cannot participate in any declared relationship

**Capability gap. Fails loudly and early. All engines.**

Two hard walls, both caught by `validate()` with clear messages rather than
producing broken SQL.

**`has_many` cannot target a composite-keyed parent.** `Warehouse` has PK
`(tenant_id, code)`; declaring
`e.has_many("bins", &Warehouse::bins, &Bin::wh_code)`:

```
validate: navigation 'bins' on 'warehouse' matches against 'warehouse', whose primary
key is 2 column(s); include() can only follow a single-column key
```

Note this blocks `ensure_schema()` entirely -- the model cannot even create its
tables -- although a navigation reaches nothing in the schema.

**`belongs_to` cannot express a multi-column foreign key.** It takes exactly
one member pointer, so a reference to a 2-column key is structurally
malformed, and `validate()` says so precisely:

```
validate: foreign key 'FK_dock_a_depot_depot_region' has 1 column(s) but references 2;
          the referenced table's primary key does not match
```

Two `belongs_to` calls (one per column) produce two malformed single-column
keys, both refused. Identical on SQLite and MySQL.

**The trial's read: deliberate, and honestly signposted** -- `find()`'s refusal
is exemplary ("`find() takes a single-column primary key; query by hand for a
composite one`"). But the combined effect is worth stating plainly, because no
single doc comment does: **a composite-keyed table is fully usable on its own
-- DDL, CRUD, querying, ordering, paging, scaffolding all work perfectly --
and is completely inert relationally.** Nothing may reference it and nothing
may navigate from it.

**Fix (if closing the gap).** A `belongs_to<Parent>(m1, m2, ...)` variadic
overload, and an `include()` matching on a key tuple rather than a scalar.
Failing that, one sentence in `EntityBuilder::key()` saying what a composite
key gives up.

Repro: `src/t1_composite.cpp`, `src/t16_compositefk.cpp`.

---

## E10. No optimistic concurrency -- design observation, not a defect

An `UPDATE` or `DELETE` matching zero rows is not reported:

```
== sqlite: B. UPDATE that matches no row ==
  [info] save_changes: 1 statement(s); affected_rows=0
  [info] throw: <none>
== sqlite: C. DELETE that matches no row ==
  [info] save_changes: 1 statement(s); affected_rows=0
```

EF Core raises `DbUpdateConcurrencyException` here. Schemata documents no
concurrency token anywhere, so this reads as a deliberate omission -- but a
user arriving from EF Core will assume the guarantee exists. Worth one
sentence in `save_changes()`.

---

## What did not break

The larger half of the result. All of this was attacked deliberately and held.

**Composite primary keys -- the core works completely. 23/23 on each engine,
69 checks.** 2-, 3- and 4-column keys, including text and nullable columns:
`ensure_schema` builds the right PK in declaration order; `read_schema` reads
it back in the same order; insert, minimal `UPDATE` and `DELETE` target the
correct row; a key's second component may repeat under a different first
component; `order_by` + `skip`/`take` paging is stable against an explicit
oracle (`{0,1,2,10,11,12,20,21,22,100}` exactly); no drift before or after.

```
[info] stock_line PK = (tenant_id,wh_code,bin_code,sku)
[ok]   read_schema preserves key column order
[ok]   composite-key UPDATE did not touch the other tenant
[ok]   the right bin went / the look-alike bin stayed
```

**`include()` fan-out -- not one child lost, duplicated or misplaced. 27/27 on
each engine, 81 checks.** Checked against a hand-built oracle map, never
eyeballed: 3,000 children on one parent; 201 parents with 0-4 each; 40 with
none; a TEXT foreign key; 43 children with a NULL FK; self-referencing
parent/child/grandchild; two navigations on one parent at once; `include()`
called twice; `include()` with `where` + `order_by` + `skip(3).take(7)`.

```
[ok]   no child lost or duplicated: 3400 == 3400
[ok]   NULL-keyed children attach to nobody: 257 of 300
[ok]   include() twice does not duplicate: 3
[ok]   children on a page belong to the paged parents
```

**The `IN` list is chunked.** Expected to be the easy kill -- SQLite's
`SQLITE_MAX_VARIABLE_NUMBER` and MySQL's hard 65,535-placeholder protocol
limit. It is not:

```
== sqlite with 66000 parents ==   [ok] children attached: 66000 of 66000
== mysql  with 66000 parents ==   [ok] children attached: 66000 of 66000
```

**Migrations -- 62/62 across all three engines.** A 200-step chain applied
exactly once each (`n=199`, verified); a second run a true no-op; `dry_run`
executes and records nothing while still reporting all 200 ids; one migration
that creates, alters twice, inserts, alters again and backfills; interleaving
with `ensure_schema` in both orders with no drift; `__schemata_migrations`
invisible to `read_schema` while ordinary migrated tables stay visible.

Failure and resume behave exactly as the header documents, and the documented
one-statement replay window did not open:

```
== mysql: 3. failure and resume ==
  [info] history: 0001_partial steps=2 complete=no
  [ok]   no statement ran twice: 3 rows (want 3)
== sqlite: 3. failure and resume ==
  [info] mig_log after the failure: 0        <- whole run is one transaction
  [ok]   no statement ran twice: 3 rows (want 3)
```

Eight concurrent `migrate()` calls from eight threads, on all three engines:
`ok=8 failed=0 n=1`, one history row. Every guard rail fires with a message
explaining the *reason* -- multi-statement strings, duplicate ids, ids
differing only in case, over-long ids, changed checksums, out-of-order ids,
and the `allow_changed` / `allow_out_of_order` escapes. The best diagnostics
in the library:

```
schemata: migrations '0001_case' and '0001_CASE' differ only in case. The history table
compares ids under the server's collation, which on MySQL ignores case, so these are two
migrations here and one row there.
```

**Savepoints -- 15/15 on each engine.** Nested `sp1`/`sp2`,
`rollback_to("sp1")`, more work, then commit -> `'A D '` exactly. A double
`release_savepoint` is reported and the connection survives it. `rollback_to`
a released or orphaned savepoint is reported, never silently reused. A
savepoint left open at commit is implicitly released and the connection stays
reusable. **Savepoint names are properly quoted** -- `sp"; DROP TABLE note;
--`, `sp'; ...`, backticks and spaces all accepted as literal names with table
and data intact; an empty name rejected (`schemata: empty SQL identifier`).
Under a 6-connection pool, 6 threads x 25 transactions each doing
savepoint-then-rollback: `errors=0 committed=150 keep=150 drop=0` on all three
engines -- not one rolled-back row survived.

**Blobs -- flawless on all three engines.** Empty (stored empty, `IS NULL ->
0`, not NULL), a single NUL, NUL in the middle, all 256 byte values, invalid
UTF-8 (`80 BF C3 F0 9F FE FF`), 1 MiB and 5 MiB -- every one byte-exact in
both directions, with a NULL blob staying null alongside.

**Integers -- every width at both extremes round-trips**, and the one
impossible case is refused with the best error message in the library:

```
schemata: 18446744073709551615 does not fit a SQLite INTEGER, which is signed 64-bit.
Values above 9223372036854775807 have no representation in SQLite and would read back as
negative; store the column as text, or keep it under the limit.
```

**Floats and doubles -- bit-exact** for smallest normal, smallest subnormal,
largest finite, most negative, epsilon, 17 significant digits, one-third, and
2^53+1, on all three engines. MySQL was perfect on all 44 value checks
including every decimal case.

**`-0.0`** is lost on SQLite and MariaDB but preserved on MySQL -- **the
engines', not the library's.** SQLite cannot represent it at all; arithmetic
performed entirely inside SQLite yields `+0.0`:

```
id=1 typeof=real v=0.0 printf=0.0e+00      -- from '-1.0 * 0.0'
id=3 typeof=real v=0.0 printf=0.0e+00      -- bound parameter
```

For MariaDB, the same library code preserves it on MySQL and loses it on
MariaDB, placing it in the server/client.

**SQLite `identity_sequence` across a rebuild -- clean, 6/6.** 10 rows
inserted, all deleted, a nullability-and-width change forcing a full rebuild:
the high-water mark survived (`10 -> 10`) and the next id was `11`, not `1`. A
second rebuild with rows present kept `16` and produced `17`. No id ever
collided with one a deleted row had held, and surviving data came through
intact.

**The scaffolder round-trips a composite-keyed schema.** Scaffolded from live
SQLite and MySQL, **compiled the generated headers**, and the generated model
reported **no drift against the database it came from** on both. The 4-column
key came back in the right order, and rows were inserted and deleted through
the generated composite-key entity.

`--custom-hooks` works exactly as documented: it emits the
`#include "<Entity>.custom.inl"` hook, the build fails until you create the
file (`error C1083: Cannot open include file: 'Bin.custom.inl'` -- which the
header explicitly predicts), and **re-scaffolding overwrites the generated
headers and leaves the hand-written `.inl` byte-identical**, hand-written
member and all.

**The destructive opt-in itself is sound** -- the *ordering* is what fails, not
the gate. `drop_extra_tables` off by default leaves unknown tables alone; on
without `allow_destructive` refuses with every table named and applies
nothing; a diff mixing additive and destructive work is refused **whole**,
with the additive half verifiably not landing; `__schemata_meta` and
`__schemata_migrations` are never proposed for dropping and stay invisible to
`read_schema`.

```
schemata: refusing to apply 3 destructive operation(s); set DiffOptions::allow_destructive
for this call if that is intended:
  - drop table 'legacy_audit' (not in the model)
  - drop table 'legacy_child' (not in the model)
  - drop table 'legacy_parent' (not in the model)
```

**Values are always bound, never interpolated.** Thirteen hostile strings --
quotes, backslashes, backticks, `semi; DROP TABLE item; --`, newlines/tabs,
`%` and `_`, em-dash and emoji, Polish diacritics, an embedded NUL, a 200-byte
string, a BOM -- all round-trip byte for byte on SQLite and MySQL, are findable
by `==`, work under `like()`, and a `%` in the data behaves as data rather
than a wildcard.

**The minimal-UPDATE change tracker is genuinely minimal.** Two tracked copies
of the same row, each editing a different column, saved in sequence: both
edits survive, neither clobbers the other (`name=Writer A
region=writer-b-region`).

---

## Not reached

- **`rebuild_table` in depth.** Exercised twice via `t12_seq` and clean, but
  not attacked: rebuilds with triggers attached (`SnapshotTable::triggers`
  exists specifically to preserve them), rebuilds with inbound foreign keys
  from other tables, or a rebuild interrupted partway.
- **`ConnectionPool` lifecycle edges.** Used heavily under concurrency and
  flawless, but `Lease::discard()`, `close_idle()`, `min_size` retention,
  `max_idle` expiry, `checkout_timeout` exhaustion and a lease outliving the
  pool were not tested.
- **`ensure_schema`'s advisory lock.** Concurrent `migrate()` was tested (8
  threads, clean); concurrent `ensure_schema()` and `lock_timeout_seconds`
  were not.
- **`Collations` end to end** -- its identifier validation was probed for E8,
  but no real collation was round-tripped through DDL and the differ.
- **`on_update_now()`**, the SQLite `AFTER UPDATE` trigger emulating it, and
  its interaction with a table rebuild -- a likely spot, given rebuilds drop
  triggers.
- **Timestamp and date boundaries** -- year 1/9999, the pre-1970 range,
  DST-adjacent instants, sub-microsecond truncation, `precision()` narrowing.
- **`one_of()` / ENUM** and its SQLite `CHECK ... IN` emulation, including a
  value removed from the set while rows still hold it.
- **Cross-engine scaffold portability** -- scaffolding from MySQL and applying
  the generated model to SQLite, where the int32 -> int64 affinity widening
  observed here would likely show up as drift.

---

## Cleanup

```
== mysql (dropping scratch) ==
  [info] [MINE]   schemata_test_e_scaffold  -> dropped
=== VERIFY ===  scratch databases found: 0
== mariadb ==   scratch databases found: 0
  hbw_accounts / hbw_admin_dashboard / hbw_characters / hbw_commerce /
  hbw_logistics / hbw_q224_control / hbw_world / test   all present
```

No Schemata bookkeeping table exists in any `hbw_*` or `test` schema. Table
counts intact (`hbw_world` 82, `hbw_logistics` 22, `hbw_accounts` 14,
`hbw_characters` 14, `hbw_admin_dashboard` 6, `hbw_commerce` 4,
`hbw_q224_control` 2). Recent `update_time` values in those schemas are the
**live application's own traffic** -- `hbw_logistics.server_session` and
`server_heartbeat` written seconds apart during the run, on a server with
70,929 connections over 133,176 seconds of uptime. Every MariaDB connection
selected either no database or a `schemata_test_e_*` one; no cross-schema
statement was issued.
