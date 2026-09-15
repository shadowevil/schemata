# Trial H -- the differ, the schema reader, and ensure/verify/migrate

Round 3. An adversarial trial against the **installed package**. It targets
what round 2 changed in the schema layer, on the principle that new code is
the least tested code. The round-2 items in scope:

- the dependency sort of destructive operations (item 1);
- table-name folding (10) and UTF-8 identifier limits (11);
- ENUM decoding (14);
- trigger-name reclaim and body comparison (17, 30), plus the added-column
  trigger fixed alongside 17;
- the VARBINARY/BLOB cut-over (18);
- WAL on read-only files (20);
- the lock-timeout clamp (24), and the migration runner around all of these.

13 probe programs (`t01`-`t13`, plus `common.h` and `spawn.h`), built per
engine into 30 executables. Debug/x64, MSVC 19.51.36257 through the Visual
Studio 18 2026 generator. They were built against `scratchpad\round3\stage`
only, through `find_package(Schemata CONFIG REQUIRED)` and public headers.

Engines: the SQLite bundled in the package, MySQL 8.4.8 and MariaDB 12.3.3.
Both servers report `lower_case_table_names = 1`, the Windows default.
Sources are in `scratchpad\round3\h\src`.

**Verification status.** H1-H17 and H19 have been **confirmed statically
against the source**, each noted in place with file and line. H18 is
confirmed for its duplicate-value half; its NUL half is on the run's word.

The trial found **five new permanent wedges**. Two are shapes the item-1
sort cannot reach, because the drop travels inside a *build-up* operation.
It also found three phantom drifts in exactly the code items 10 and 18
touched. Two findings hit item 17/30 directly:

- a trigger-name collision, which the item-17 reclaim turns into a ping-pong
  that silently disables one column's `on_update_now`;
- a stale trigger, left by an ordinary rename, that `verify_schema()`
  attests as clean.

| # | Finding | Tier | Engines |
|---|---|---|---|
| H1 | Index narrowed under its own name while one of its columns is dropped | 1 wedge | sqlite |
| H2 | FK keeps `constraint_name()` while moving to a new column; old column dropped | 1 wedge | mysql, mariadb |
| H3 | `indexed()`/`unique()` removed from a foreign-key column | 1 wedge | mysql, mariadb |
| H4 | Extra table references a column the model drops; `drop_table` scheduled last | 1 wedge | mysql, mariadb |
| H5 | Generated trigger names collide across tables: fresh build never succeeds, existing one ping-pongs | 1 wedge / silent | sqlite |
| H6 | FK to a mixed-case table drifts for ever on a folding server | 2 drift | mysql, mariadb |
| H7 | Non-ASCII upper-case table name: E2 again | 2 drift + crash | mysql, mariadb |
| H8 | Out-of-band rename the model follows leaves a trigger `verify_schema()` cannot see | 2 silent, then wedge | sqlite |
| H9 | `MEDIUMTEXT`, `LONGTEXT`, `LONGBLOB` lengths never converge | 2 drift | mysql, mariadb |
| H10 | Enumeration value containing `)` | 2 drift | sqlite |
| H11 | Column renamed by case only | 3 blocked | all |
| H12 | SQLite table names compared case-sensitively; model tables differing in case pass `validate()` | 3 blocked | sqlite (validate: all) |
| H13 | `drop_extra_tables` gives up on an FK cycle it could remove | 3 blocked | all |
| H14 | `fixed_length()` above 255 passes `validate()` | 3 blocked | mysql, mariadb |
| H15 | Any index over `BINARY(n)`/`VARBINARY(n)` refused by `validate()` | 3 blocked | mysql, mariadb |
| H16 | Concurrent `ensure_schema()` on SQLite: raw "table already exists" | 3 blocked | sqlite |
| H17 | Migration ids equal under the server's collation pass the duplicate check | 3 blocked | mysql, mariadb |
| H18 | `one_of()` values the engines refuse pass `validate()` | 4 guard | all |
| H19 | `on_update_now()` fires on a no-op UPDATE on SQLite only | 4 divergence | all |

---

## H1. SQLite: an index narrowed under its own name while one of its columns is dropped wedges the schema

**Permanent wedge. SQLite. MySQL and MariaDB correct.**

Model v1 declares `e.index({"a", "b"}, false, "IX_ord_a_pair")`. v2 drops `b`
and declares `e.index({"a"}, false, "IX_ord_a_pair")`, the natural edit when a
column leaves a composite index. `t01_order.cpp` scenario A:

```
  plan(v1 -> v2):
     drop_column      destructive ord_a.b
        ALTER TABLE "ord_a" DROP COLUMN "b"
     create_index     additive    ord_a.IX_ord_a_pair
        DROP INDEX "IX_ord_a_pair"
        CREATE INDEX "IX_ord_a_pair" ON "ord_a" ("a")
  ensure(v2) THREW: schemata: executing 'ALTER TABLE "ord_a" DROP COLUMN "b"': error in index
  IX_ord_a_pair after drop column: no such column: "b" - should this be a string literal in
  single-quotes? (sqlite 1)
  ensure(v2 retry) THREW: [identical]
```

This is E1a exactly, reached through the one door item 1 left open. MySQL and
MariaDB apply the same plan (`applied=3`) and verify clean.

**Confirmed in source.** A changed index becomes a single `create_index`
operation carrying both statements: `differ.cpp:472-476` pushes
`drop_index_sql` into it when `live != nullptr`. `operation_phase` puts
`create_index` in phase 4 (`differ.cpp:1089-1090`), after `drop_column` in
phase 3 (`:1079-1085`). The sort at `:1319-1322` orders operations, not
statements, so the embedded `DROP INDEX` still runs after the column drop.
Only an index that leaves the model entirely gets a phase-2 `drop_index`
(`:483-506`).

**Fix.** Split a recreate into a phase-2 `drop_index` operation and a phase-4
`create_index` operation. The same split fixes H2.

---

## H2. MySQL family: a foreign key that keeps its `constraint_name()` while moving to a new column wedges on the old column's drop

**Permanent wedge. MySQL, MariaDB. SQLite correct (rebuild).**

v1 declares `belongs_to<BP>(&BC1::p1).constraint_name("FK_ord_bc_owner")`. v2
replaces `p1` with `p2` and keeps the name. `t01_order.cpp` scenario B, MySQL:

```
  plan(v1 -> v2):
     add_column       additive    ord_bc.p2
        ALTER TABLE `ord_bc` ADD COLUMN `p2` BIGINT
     drop_column      destructive ord_bc.p1
        ALTER TABLE `ord_bc` DROP COLUMN `p1`
     add_foreign_key  destructive ord_bc.FK_ord_bc_owner
        ALTER TABLE `ord_bc` DROP FOREIGN KEY `FK_ord_bc_owner`
        ALTER TABLE `ord_bc` ADD CONSTRAINT `FK_ord_bc_owner` FOREIGN KEY (`p2`) REFERENCES `ord_bp` (`id`)
  ensure(v2) THREW: schemata: executing 'ALTER TABLE `ord_bc` DROP COLUMN `p1`': Cannot drop column
  'p1': needed in a foreign key constraint 'FK_ord_bc_owner' (mysql 1828)
  ensure(v2 retry) THREW: [identical]
  verify(v2): DRIFT, 2 op(s)
     drop_column      destructive ord_bc.p1
     add_foreign_key  destructive ord_bc.FK_ord_bc_owner
```

MariaDB fails the same way, on every retry: `Cannot drop index
'FK_ord_bc_owner': needed in a foreign key constraint (mariadb 1553)`. The
first run has already committed `ADD COLUMN p2`, as the verify output shows,
so the database is half-moved and stays that way.

Control B3 makes the same move with the default FK name, so the old key is a
separate `drop_foreign_key`. It applies cleanly on all three engines, which
is the E1c fix holding.

**Confirmed in source.** `differ.cpp:703-706` puts `DROP FOREIGN KEY` inside
the `add_foreign_key` operation whenever a live key of that name exists. That
operation is phase 5 (`:1091-1092`). A phase-1 `drop_foreign_key` is only
produced for a live key no model key claims (`:762-770`). On the MySQL family
claiming is by name (`:741-742`), so a key that keeps its name never gets
one.

**Fix.** As H1: emit the drop half as its own phase-1 `drop_foreign_key`.

---

## H3. MySQL family: removing `indexed()` or `unique()` from a foreign-key column wedges on `DROP INDEX`

**Permanent wedge. MySQL, MariaDB. SQLite correct.**

A `belongs_to` column that is also `indexed()` is the ordinary way to make
joins on it fast. InnoDB then uses that index for the constraint and creates
none of its own. `t11_fkindex.cpp`, MySQL:

```
=== J1: p1 indexed() + FK; model removes indexed() ===
  indexes: (IX_fk_child_p1,p1)(PRIMARY,id)
  plan(v2 index removed):
     drop_index       destructive fk_child.IX_fk_child_p1
        DROP INDEX `IX_fk_child_p1` ON `fk_child`
  ensure(v2) THREW: schemata: executing 'DROP INDEX `IX_fk_child_p1` ON `fk_child`': Cannot drop
  index 'IX_fk_child_p1': needed in a foreign key constraint (mysql 1553)
  ensure(v2 retry) THREW: [identical]
```

J2, with `unique()` removed, is the same with `UX_fk_child_p1`. MariaDB fails
identically (1553) for both. SQLite drops the index and verifies clean.

This is not code round 2 changed, but it is the teardown item 1 exists to
order. No ordering of the current operations passes it: the index can only go
once another index covers the key.

**Confirmed in source.** `mark_constraint_backed_indexes`
(`reader.cpp:1119-1128`) treats an index as backing a key only when the index
*name* equals the constraint name. That holds for the index InnoDB creates
itself and never for a user index InnoDB adopted. `diff_indexes` then
proposes the drop (`differ.cpp:483-506`).

**Fix.** Two options, neither tried here:

- When the dropped index is the only live index whose leading columns are a
  remaining key's columns, replace it in a single
  `ALTER TABLE ... DROP INDEX x, ADD INDEX <fk name> (cols)`.
- Treat such an index as constraint-backed, and report rather than drop it.

---

## H4. `drop_extra_tables`: an extra table that references a column the model drops blocks its own removal

**Permanent wedge. MySQL, MariaDB. SQLite correct.**

A leftover `legacy_child` has a foreign key onto `ord_cp.code`. The model
drops `code` and its `unique()`, and the run asks for extra tables to go.
`t01_order.cpp` scenario C, MySQL:

```
  plan(v1 -> v2):
     drop_index       destructive ord_cp.UX_ord_cp_code
        DROP INDEX `UX_ord_cp_code` ON `ord_cp`
     drop_column      destructive ord_cp.code
        ALTER TABLE `ord_cp` DROP COLUMN `code`
     drop_table       destructive legacy_child
        DROP TABLE `legacy_child`
  ensure(v2) THREW: schemata: executing 'DROP INDEX `UX_ord_cp_code` ON `ord_cp`': Cannot drop index
  'UX_ord_cp_code': needed in a foreign key constraint (mysql 1553)
  ensure(v2 retry) THREW: [identical]
  tables: (__schemata_meta)(legacy_child)(ord_cp)
```

MariaDB fails identically (1553). The table the run was told to drop is the
one thing in the way, and it is scheduled last. SQLite applies all three
operations and verifies clean.

**Confirmed in source.** Every `drop_table` is appended after all per-table
work (`differ.cpp:1338-1349`). `drop_order` sorts only among tables that are
all going (`:1130-1178`). Its doc (`:1106-1110`) considers a kept table
referencing a dropped one, but not a dropped table referencing a kept table's
column.

**Fix.** Run extra-table drops after the kept tables' teardown phases (0-2)
and before their column phase. Dropping a child is always safe. A kept
table's own key onto an extra table is a phase-1 `drop_foreign_key`, which
still comes first.

---

## H5. SQLite: two `on_update_now` columns whose generated trigger names coincide -- a fresh build never succeeds, and an existing one ping-pongs

**Permanent wedge on a fresh database; silent loss of `on_update_now` on an
existing one. SQLite.**

`on_update_trigger_name` builds `trg_<table>_<column>_on_update`.
`order_item.updated_at` and `order.item_updated_at` therefore both produce
`trg_order_item_updated_at_on_update`, and `validate()` passes the model.
`t02_trigger_s.cpp` T1a, on a fresh database:

```
  validate: 0 problem(s)
  ensure(fresh) THREW: schemata: executing 'CREATE TRIGGER "trg_order_item_updated_at_on_update"
  AFTER UPDATE ON "order_item" ...': trigger "trg_order_item_updated_at_on_update" already exists (sqlite 1)
  ensure(fresh retry) THREW: [identical]
  tables: <none>
```

T1b builds `order_item` first, adds `order` later, and sets
`allow_destructive`. On every run the item-17 reclaim takes the name back
from the other table, alternating, and reports success each time:

```
  ensure(v2 run 1): applied=3 ops=2 skipped=0
    triggers: (trg_order_item_updated_at_on_update,order)
  verify(v2 run 1): DRIFT, 2 op(s)
     drop_trigger     destructive order.trg_order_item_updated_at_on_update
     create_trigger   additive    order_item.trg_order_item_updated_at_on_update
  ensure(v2 run 2): applied=2 ops=2 skipped=0
    triggers: (trg_order_item_updated_at_on_update,order_item)
  verify(v2 run 2): DRIFT, 2 op(s)
     drop_trigger     destructive order_item.trg_order_item_updated_at_on_update
     create_trigger   additive    order.trg_order_item_updated_at_on_update
  [runs 3 and 4 alternate the same way]
  order_item after UPDATE: (b,2026-09-15 17:52:57.206)
  order after UPDATE: (m,2000-01-01 00:00:00.000000)
```

Whichever table lost the last run has a column declared `on_update_now` that
does not update, after an `ensure_schema()` that returned normally.
`verify_schema()` never comes back clean. Without `allow_destructive` the
first run is refused instead, and the model can never be applied at all.

**Confirmed in source.**

- `on_update_trigger_name` (`ddl.cpp:431-433`) joins table and column with
  `_`, which either may contain, so different pairs can produce one name.
- `validate()` checks SQLite's database-wide *index* names
  (`model.cpp:693-700`) but has no equivalent for trigger names.
- `triggers_held_elsewhere` (`differ.cpp:1199-1225`) treats a trigger of the
  wanted name on any other table as a leftover to reclaim.
- `read_sqlite_triggers` (`reader.cpp:868-871`) recognises the same trigger
  as the modelled one of whichever table it sits on. Each table therefore
  sees the other as the squatter.

**Fix.** Refuse the collision in `validate()`, naming both columns. This is
needed on SQLite, and on every dialect if models are meant to be portable.
Changing the naming scheme would orphan every existing trigger, since
recognition is by name, so refusal is the cheaper and safer fix.

---

## H6. MySQL family: a foreign key to a mixed-case table drifts for ever on a folding server

**Phantom drift; healing needs `allow_destructive` and rewrites the key on
every run. MySQL and MariaDB with `lower_case_table_names != 0`. SQLite
unaffected.**

This is item 10's own example one step further: `OrderLine` with
`belongs_to<OrderHead>`. `t01_order.cpp` scenario G, MySQL, on a database the
call has just built:

```
  ensure(fresh): applied=2 ops=2 skipped=0
  verify(after build): DRIFT, 1 op(s)
     add_foreign_key  destructive OrderLine.FK_OrderLine_OrderHead_head_id
        ALTER TABLE `OrderLine` DROP FOREIGN KEY `FK_OrderLine_OrderHead_head_id`
        ALTER TABLE `OrderLine` ADD CONSTRAINT `FK_OrderLine_OrderHead_head_id` FOREIGN KEY (`head_id`) REFERENCES `OrderHead` (`id`)
  fk rows: (FK_OrderLine_OrderHead_head_id,orderline,orderhead)
  ensure(heal (ignore_fingerprint only)) THREW: schemata: refusing to apply 1 destructive operation(s); ...
  - recreate foreign key 'FK_OrderLine_OrderHead_head_id' on 'OrderLine'
  ensure(heal (all options)): applied=2 ops=1 skipped=0
  verify(after heal): DRIFT, 1 op(s)
     add_foreign_key  destructive OrderLine.FK_OrderLine_OrderHead_head_id
```

MariaDB behaves identically. The damage reaches past this one key. The
phantom operation is destructive, so every `ignore_fingerprint` healing run
on that database is refused whole unless it also opts into destruction. With
the opt-in, the key is dropped and re-added on each run; on InnoDB with
`foreign_key_checks` on, adding a key copies the table.

**Confirmed in source.** `foreign_key_matches` compares
`wanted.referenced_table == actual.referenced_table` byte for byte
(`differ.cpp:305`). The reader takes `REFERENCED_TABLE_NAME` as the server
reports it (`reader.cpp:1194`), and a folding server reports it lower-cased
(`orderhead` above). Item 10 folded `SchemaSnapshot::find`
(`reader.cpp:1306-1311`) and `model_declares` (`differ.cpp:1117-1128`), and
nothing else.

**Fix.** Compare `referenced_table` through `SchemaSnapshot::same_table_name`,
which means passing the snapshot or its fold flag into `foreign_key_matches`.
SQLite's shape match in `find_live_foreign_key` (`:670-675`) needs the same
change once H12 is fixed.

---

## H7. MySQL family: a non-ASCII upper-case table name reproduces E2 exactly

**Phantom drift + crash on healing. MySQL, MariaDB
(`lower_case_table_names = 1`). SQLite unaffected.**

`e.table("Ärger")`. `t01_order.cpp` scenario I, MySQL:

```
  ensure(fresh): applied=1 ops=1 skipped=0
  stored name: (__schemata_meta)(\xC3\xA4rger)
  verify(after build): DRIFT, 1 op(s)
     create_table     additive    \xC3\x84rger
  ensure(heal) THREW: schemata: executing 'CREATE TABLE `\xC3\x84rger` (...)': Table
  '\xC3\xA4rger' already exists (mysql 1050)
```

MariaDB behaves identically. The server stored `ärger`, which means it folds
non-ASCII letters too.

**Confirmed in source.** `same_table_name` folds `A`-`Z` only, and its
comment says why: *"ASCII only, deliberately. That is what
`lower_case_table_names` does"* (`reader.cpp:1292-1303`). Both servers show
otherwise.

**Fix.** Two options:

- For names containing a byte >= 0x80, fold through the server itself, e.g.
  `SELECT LOWER(CONVERT(? USING utf8mb3))`. This is untested against each
  server's file-name fold.
- Refuse upper-case non-ASCII table names in `guard_server` when the server
  reports that it folds.

---

## H8. SQLite: a table or column renamed out of band, with the model following, leaves a trigger `verify_schema()` cannot see

**Silent wrong result, attested clean; then a permanent wedge. SQLite.**

Take the ordinary rename: `ALTER TABLE tt RENAME TO tt_new`, then
`e.table("tt_new")` in the model. SQLite carries the trigger across and
rewrites its body for the new table, but keeps the old name.
`t02_trigger_s.cpp` T2:

```
  triggers after rename: (trg_tt_updated_at_on_update,tt_new,CREATE TRIGGER "trg_tt_updated_at_on_update"
  AFTER UPDATE ON "tt_new" FOR EACH ROW WHEN NEW."updated_at" = OLD."updated_at" BEGIN UPDATE "tt_new"
  SET "updated_at" = strftime('%Y-%m-%d %H:%M:%f', 'now') WHERE rowid = NEW.rowid; END)
  ensure(v2): applied=1 ops=1 skipped=0
  verify(v2 after ensure): clean
  triggers: (trg_tt_new_updated_at_on_update,tt_new)(trg_tt_updated_at_on_update,tt_new)
```

Two triggers now do one job, and the schema reads clean. Next the model
removes `on_update_now()` (`t10_rename_s.cpp` R1):

```
  plan(v2 clause removed):
     drop_trigger     destructive tt_new.trg_tt_new_updated_at_on_update
  ensure(v2 clause removed): applied=1 ops=1 skipped=0
  verify(v2): clean
  triggers: (trg_tt_updated_at_on_update,tt_new)
  after UPDATE title: (b,2026-09-15 17:58:46.739)
```

The column still updates itself on every UPDATE, yet `verify_schema()` says
the schema matches a model in which it does not. R2 reaches the same state
directly, with a model that follows the rename and has no clause at all:
`verify(v1 tt_new, no clause): clean`, and the column still updates.

Dropping the column afterwards is D4 again:

```
  ensure(v3 column dropped) THREW: schemata: executing 'ALTER TABLE "tt_new" DROP COLUMN "updated_at"':
  error in trigger trg_tt_updated_at_on_update after drop column: no such column: NEW.updated_at (sqlite 1)
  ensure(v3 retry) THREW: [identical]
```

`ALTER TABLE tc RENAME COLUMN updated_at TO modified_at` behaves the same
(T3).

This reopens the attestation hole item 30 closed. The item-30 commit and the
plan (`07-HARDENING-2.md:313-316`) say item 17 already handles a trigger moved
by a rename. Item 17 handles it only when the model keeps the *old* name.

**Confirmed in source.** `read_sqlite_triggers` marks a trigger as the
library's only when its name equals
`on_update_trigger_name(<current table>, <current column>)`
(`reader.cpp:868-871`). A renamed table or column fails that test, so the
trigger is recorded as `modelled = false`, the user's. `diff_triggers` only
ever drops modelled triggers (`differ.cpp:641-645`). A rebuild replays
unmodelled triggers verbatim (`:889-900`), so the stale trigger survives even
a rebuild of that table.

**Fix.** Recognise the generated trigger by its body as well as its name. A
trigger on this table whose text equals the generated statement for one of
its columns, apart from the name, is the library's whatever it is called.
Mark it modelled, and the differ then drops the stray name and recreates the
trigger under the right one if the column still declares the clause.

---

## H9. MySQL family: `MEDIUMTEXT`, `LONGTEXT` and `LONGBLOB` lengths never converge

**Phantom drift; the heal is a destructive `MODIFY` on every run. MySQL,
MariaDB.**

`t03_cutover_m.cpp` uses one table per length: `ensure_schema`, then
`verify_schema`. MySQL:

```
-- text len=65536
   ensure applied=1
   column: (mediumtext)
   verify: DRIFT
     alter_column     destructive cut.data
        ALTER TABLE `cut` MODIFY COLUMN `data` MEDIUMTEXT COLLATE utf8mb4_0900_ai_ci NOT NULL
-- text len=16777215
   ensure applied=1
   column: (mediumtext)
   verify: clean
-- text len=16777216
   ensure applied=1
   column: (longtext)
   verify: DRIFT
     alter_column     destructive cut.data
        ALTER TABLE `cut` MODIFY COLUMN `data` LONGTEXT COLLATE utf8mb4_0900_ai_ci NOT NULL
-- blob len=70000
   ensure applied=1
   column: (mediumblob)
   verify: clean
-- blob len=16777216
   ensure applied=1
   column: (longblob)
   verify: DRIFT
     alter_column     destructive cut.data
        ALTER TABLE `cut` MODIFY COLUMN `data` LONGBLOB NOT NULL
```

Text lengths 70000 and 100000000 and blob length 100000000 drift the same
way. MariaDB is identical, with collation `utf8mb4_uca1400_ai_ci`.

Above 65535, the only text length that converges is exactly 16777215, and no
blob length above 16777215 converges. A scaffolded `LONGTEXT` comes back as
`max_length(2147483647)` and converges; a hand-written `max_length(100000)`
never will.

**Confirmed in source.** `comparable_length` (`differ.cpp:42-67`) handles
four ranges:

- text in `(16383, 65535]` folds to no length;
- blob in `(65532, 65535]` folds to no length;
- blob in `(65535, 16777215]` folds to `max_mediumtext_length`;
- nothing covers text in `(65535, 16777215]`, or the long variants of either
  type.

The reader reports `MEDIUMTEXT`/`MEDIUMBLOB` as `max_mediumtext_length`, and
`LONGTEXT`/`LONGBLOB` as `max_declarable_length` = 2147483647
(`reader.cpp:1008-1013`, `types.h:131`). Item 18 added the blob branch at
`:58-61` and left this asymmetry in place.

**Fix.** For both types, map `(65535, 16777215]` to `max_mediumtext_length`
and anything above 16777215 to `max_declarable_length`.

---

## H10. SQLite: an enumeration value containing `)` drifts for ever

**Phantom drift; the heal is a table rebuild. SQLite. MySQL family correct.**

`one_of({"x,y", "(p)", "q)", "r("})`, `t04_enum.cpp`:

```
-- values {'x,y', '(p)', 'q)', 'r('}
   ensure applied=1
   read back: {'x,y', '(p'}  declared=VARCHAR(3)
   verify: DRIFT
     rebuild_table    widening    en
   stored: (x,y)((p))(q))(r()
```

The rebuild is classified as widening, so every `ignore_fingerprint` run
performs it and copies the table. MySQL and MariaDB read all four values back
and verify clean.

**Confirmed in source.** `sqlite_allowed_values` ends the list at
`ddl.find(')', from)` (`reader.cpp:238`). That is the first `)` anywhere,
including one inside a quoted value, and the truncated text then goes to a
parser that does understand quoting. `validate()` refuses only quotes and
backslashes in values (`model.cpp:475-486`).

**Fix.** Find the closing parenthesis on `blank_quoted(ddl)`
(`reader.cpp:263`), which already masks quoted runs while keeping offsets.

---

## H11. Every engine: a column renamed by case only can never be applied

**Blocked. SQLite, MySQL, MariaDB.**

`e.prop("name", ...)` becomes `e.prop("Name", ...)`. `t01_order.cpp` scenario
E, SQLite:

```
  plan(v1 -> v2):
     add_column       destructive ord_e.Name
        ALTER TABLE "ord_e" ADD COLUMN "Name" VARCHAR(40) NOT NULL
     drop_column      destructive ord_e.name
        ALTER TABLE "ord_e" DROP COLUMN "name"
  ensure(v2) THREW: schemata: executing 'ALTER TABLE "ord_e" ADD COLUMN "Name" VARCHAR(40) NOT NULL':
  duplicate column name: Name (sqlite 1)
  ensure(v2 retry) THREW: [identical]
```

MySQL fails with `Duplicate column name 'Name' (mysql 1060)`, MariaDB with
`(mariadb 1060)`, both on every retry. The plan also calls a rename that
loses nothing a destructive "drop column".

A rename by accent only, `cafe` to `café`, gives two different columns on
every engine and applies cleanly (E2).

**Confirmed in source.** `SnapshotTable::find_column` and `Table::find_column`
compare bytes (`reader.cpp:1256-1260`, `model.cpp:86-90`), and the differ
uses them at `differ.cpp:384` and `:438`. `validate()` states the opposite
rule, *"Column names are case-insensitive on every engine here"*
(`model.cpp:299`), and enforces it for duplicates (`:354`).

**Fix.** Match columns and indexes with the same ASCII fold `validate()` uses.
A case-only difference then is no difference, which is the truth on every
engine.

---

## H12. SQLite: table names are case-insensitive, and the snapshot says they are not

**Blocked. SQLite. The `validate()` half: all engines.**

`e.table("ord_case")` becomes `e.table("Ord_Case")`. On MySQL and MariaDB,
item 10 now makes this a no-op (`plan(v1 -> v2): (no operations)`). On SQLite
(`t01_order.cpp` F):

```
  plan(v1 -> v2):
     create_table     additive    Ord_Case
     drop_table       destructive ord_case
  ensure(v2) THREW: schemata: executing 'CREATE TABLE "Ord_Case" (...)': table "Ord_Case" already exists (sqlite 1)
  ensure(v2 retry) THREW: [identical]
```

A model declaring both `ord_dup` and `ORD_DUP` (scenario H) passes
`validate()` on every engine and fails on every engine:

- `table "ord_dup" already exists (sqlite 1)`
- `Table 'ord_dup' already exists (mysql 1050)`
- `(mariadb 1050)`

**Confirmed in source.** `SchemaSnapshot::folds_table_names` is documented as
*"Always false on SQLite, which preserves case and compares it"*
(`snapshot.h:174`). SQLite preserves case, but compares it ASCII
case-insensitively. `read_sqlite` never sets the flag
(`reader.cpp:900-915`), so `same_table_name` compares bytes (`:1286-1288`).
`validate()` checks duplicate table names by exact string (`model.cpp:339`),
unlike columns (`:354`).

**Fix.** Set `folds_table_names = true` on SQLite (an ASCII fold, which is
SQLite's own rule), and fold table names in `validate()`'s duplicate check.

---

## H13. `drop_extra_tables` gives up on a foreign-key cycle it could remove

**Blocked. MySQL always; SQLite and MariaDB when referencing rows exist.**

Two leftover tables reference each other, with one row each.
`t01_order.cpp` D, MySQL:

```
  plan(drop extras):
     drop_table       destructive cyc_a
     drop_table       destructive cyc_b
  ensure(drop extras) THREW: schemata: executing 'DROP TABLE `cyc_a`': Cannot drop table 'cyc_a'
  referenced by a foreign key constraint 'fk_b_a' on table 'cyc_b'. (mysql 3730)
  ensure(drop extras retry) THREW: [identical]
```

SQLite fails with `FOREIGN KEY constraint failed (sqlite 787)`, MariaDB with
`Cannot delete or update a parent row: a foreign key constraint fails
(mariadb 1451)`. A self-referencing table with rows (D2) drops cleanly
everywhere.

**Confirmed in source.** `drop_order` detects the cycle and emits the tables
as they stand. Its justification is that *"No order helps"* and that
reordering *"could not have worked either"* (`differ.cpp:1166-1173`). An
order does help. The snapshot holds every constraint of both tables, so the
MySQL family can drop the cycle's foreign keys first. SQLite can run the
drops with `foreign_keys` off, which `ensure_schema` already does for a
rebuild (`manage.cpp:392-395`).

**Fix.** For a cycle, first remove the constraints between the cycle's
tables: emit `drop_foreign_key` for them on the MySQL family, or run the
drops with foreign keys off on SQLite. Then emit the drops.

---

## H14. `fixed_length()` above 255 passes `validate()` and is refused by both servers

**Blocked. MySQL, MariaDB.**

`t03_cutover_m.cpp`, MySQL:

```
-- text len=256 fixed
   ensure THREW: ... `data` CHAR(256) NOT NULL ...: Column length too big for column 'data' (max = 255); use BLOB or TEXT instead (mysql 1074)
-- text len=16383 fixed
   ensure THREW: ... `data` CHAR(16383) NOT NULL ...: Column length too big for column 'data' (max = 255); use BLOB or TEXT instead (mysql 1074)
-- blob len=256 fixed
   ensure THREW: ... `data` BINARY(256) NOT NULL ...: Column length too big for column 'data' (max = 255); use BLOB or TEXT instead (mysql 1074)
-- blob len=65532 fixed
   ensure THREW: ... `data` BINARY(65532) NOT NULL ...: Column length too big for column 'data' (max = 255); use BLOB or TEXT instead (mysql 1074)
```

MariaDB fails identically (1074). A fixed length of 255 applies and verifies
clean for both types.

**Confirmed in source.** `validate()` bounds a fixed length by
`max_varchar_length` / `max_varbinary_length` (`model.cpp:575-586`). The
renderer emits `CHAR(n)`/`BINARY(n)` up to the same constants
(`ddl.cpp:168-169`, `:203-204`), and `comparable_fixed` uses them too
(`differ.cpp:75-79`). Item 18 moved the blob ceiling on exactly that
`validate()` line from 65535 to 65532. The real ceiling for both types is
255.

**Fix.** Add `max_fixed_length = 255` to `types.h` and use it in all three
places.

---

## H15. `validate()` refuses any index over a `BINARY(n)` or `VARBINARY(n)` column -- UUID keys included

**Blocked, and `verify_schema()` throws on a schema the servers built.
MySQL, MariaDB.**

In `t12_binindex_m.cpp` both servers accept `BINARY(16)` as a unique index
and as a primary key. The model describing exactly those tables is refused
by `validate()`, `verify_schema()` and `ensure_schema()`. MySQL:

```
  sql ok: CREATE UNIQUE INDEX UX_bin_uuid_uuid ON bin_uuid (uuid)
  sql ok: CREATE TABLE bin_key (id BINARY(16) NOT NULL, v VARCHAR(20) NOT NULL, PRIMARY KEY (id)) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4
  indexes: (bin_key,PRIMARY,id)(bin_uuid,PRIMARY,id)(bin_uuid,UX_bin_uuid_uuid,uuid)
  verify(unique BINARY(16)) THREW: schemata: the model has 1 problem(s):
  - index 'UX_bin_uuid_uuid' covers 'bin_uuid.uuid', which is a blob with no declared length; MySQL
    refuses to index one at all and MariaDB silently indexes something else. ...
  verify(BINARY(16) primary key) THREW: schemata: the model has 1 problem(s):
  - index 'PRIMARY' covers 'bin_key.id', which is a blob with no declared length; ...
```

MariaDB behaves identically. The message is also false: both columns declare
`max_length(16)`.

**Confirmed in source.** `index_key_bytes` returns `nullopt` for every blob,
whatever its length (`model.cpp:73-74`). `check_key_length` reports `nullopt`
as "no declared length" (`:640-648`). `renders_as_lob` a few lines above
(`:38-40`) already knows `VARBINARY(n)` is not a large object; item 18
changed that function and not this one.

**Fix.** For a blob with `max_length <= max_varbinary_length`, return
`*max_length`: bytes, not four bytes per character.

---

## H16. SQLite: concurrent `ensure_schema()` calls fail with a raw "table already exists"

**Blocked (startup failure). SQLite. MySQL and MariaDB correct.**

`t06_concurrent.cpp` releases 12 processes together against one fresh
database, for four rounds:

```
t06_concurrent on sqlite
  round 1: child 0 THREW: schemata: executing 'CREATE TABLE "conc_0" (\n  "id" INTEGER PRIMARY KEY
  AUTOINCREMENT,\n  "name" VARCHAR(40) NOT NULL,\n  "ref" INTEGER\n)': table "conc_0" already exists (sqlite 1)
  [10 more in round 1]
round 1: children ok=1 failed=11, verify=clean
round 2: children ok=6 failed=6, verify=clean
round 3: children ok=12 failed=0, verify=clean
round 4: children ok=10 failed=2, verify=clean
total failed children: 19

t06_concurrent on mysql
round 1: children ok=12 failed=0, verify=clean
[rounds 2-4 the same]
total failed children: 0
```

MariaDB: `total failed children: 0`. On SQLite the schema ends correct, but
the losing processes die at startup on the engine error the advisory lock
exists to prevent on the MySQL family.

This was not introduced by round 2: the read has been outside the
transaction since `005c66a`. Round 1's thread test (D) never caught it, and
`efb7aff` restructured this function without moving the read.

**Confirmed in source.** `ensure_schema` reads the snapshot and computes the
diff (`manage.cpp:346-347`) before `connection.begin()` (`:417`).
`SchemaLock` does nothing on SQLite (`schema_lock.h:36-38`), on the stated
grounds that the write lock *"taken at BEGIN IMMEDIATE"* is enough
(`:30-32`). That is true of the apply, not of the read the diff came from.

**Fix.** On SQLite, take `BEGIN IMMEDIATE` before reading, then re-check the
fingerprint and read the snapshot inside the transaction. A rebuild needs
`foreign_keys` set outside a transaction; when the diff turns out to need
one, roll back, set the pragmas, begin again and re-read.

---

## H17. Migration ids that MySQL or MariaDB consider equal still pass the duplicate check

**Blocked partway through a run. MySQL, MariaDB. SQLite has a worse
variant.**

`t08_migrate.cpp` M1 puts `0001_café` and `0001_cafe` in one list. MySQL:

```
  migrate(list) THREW: schemata: executing statement: Duplicate entry '0001_caf\xC3\xA9' for key
  '__schemata_migrations.PRIMARY' (mysql 1062)
    history: (0001_cafe,1,1)
    tables: (m_two)
  migrate(retry) THREW: [identical]
```

MariaDB fails identically. MariaDB's default collation also pads trailing
spaces, so `0003_x` and `0003_x ` fail the same way there (M3), while MySQL
and SQLite apply both.

M2 records an id as `0001_Init`, then renames it `0001_init` in source. Both
servers fail with a raw 1062. SQLite runs the migration a *second* time: only
`table m_init already exists (sqlite 1)` stopped it, and a data migration
would have applied twice.

**Confirmed in source.** `guard_list`'s comment names the hazard: it says
`utf8mb4_0900_ai_ci` *"ignores case and accents"*, and that otherwise the
engine raises a duplicate-key error partway through the run
(`migrate.cpp:298-303`). The code then folds ASCII case only (`lower`,
`:59-67`, applied at `:318`). The history table's key takes the database's
default collation (`:36-42`), and every lookup of an id against history is
an exact byte match (`:380`, `:554`, `pending_from` at `:252`).

**Fix.** Give the history `id` a column type the servers compare bytewise,
e.g. `VARBINARY(760)`, with an `ALTER` for existing tables. `utf8mb4_bin`
itself pads spaces on both servers. The ASCII case fold then becomes a
portability warning rather than a correctness guard.

---

## H18. `one_of()` values the engines refuse pass `validate()`

**Blocked with an engine error. MySQL and MariaDB for duplicates, SQLite for
NUL. Guard.**

`t04_enum.cpp`, MySQL:

```
-- values {'A', 'a'}
   ensure THREW: schemata: executing 'CREATE TABLE `en` (... `v` ENUM('A','a') NOT NULL, ...)': Column 'v'
   has duplicated value 'A' in ENUM (mysql 1291)
-- values {'caf\xC3\xA9', 'cafe'}
   ensure THREW: ... Column 'v' has duplicated value 'caf\xC3\xA9' in ENUM (mysql 1291)
```

MariaDB fails identically; SQLite applies both sets. SQLite, however, fails
to create the table for `{"nul\0byte", "z"}`, which both servers store and
read back exactly:

```
-- values {'nul\x00byte', 'z'}
   ensure THREW: schemata: executing 'CREATE TABLE "en" (\n  "id" INTEGER PRIMARY KEY AUTOINCREMENT,\n  "v" VARCHAR(8) NOT NULL CHECK ("v" IN ('nul
```

The message itself is cut at the NUL, which also hides SQLite's reason.

**Confirmed in source** for the duplicate half: `validate()` compares values
by exact bytes (`model.cpp:452-460`), while the MySQL family compares ENUM
members under the column's collation. The NUL half is **on the run's word**.
`identifier_problem` refuses a NUL in a name for the same class of reason
(`identifier.cpp:191-193`).

**Fix.** On the MySQL family, fold at least ASCII case in the duplicate check,
as is already done for columns. Refuse NUL in a value on every engine.

---

## H19. SQLite: `on_update_now()` fires on an UPDATE that changes nothing; MySQL and MariaDB do not

**Cross-engine divergence. All three. Round-1 code, surfaced here.**

In `t13_addcol.cpp` v3, the column is first set explicitly. Then
`UPDATE addcol SET title = 'changed'` runs on a row whose title is already
`'changed'`:

```
t13_addcol on sqlite
  after UPDATE title: (changed,2026-09-15 18:02:10.675)
t13_addcol on mysql
  after UPDATE title: (changed,2000-01-01 00:00:00.000000)
t13_addcol on mariadb
  after UPDATE title: (changed,2000-01-01 00:00:00.000000)
```

The servers change the timestamp only when some value in the row actually
changes. The trigger changes it on any UPDATE that does not set the column.

**Confirmed in source.** The trigger's condition is `WHEN NEW.<col> =
OLD.<col>` and nothing else (`ddl.cpp:463-468`). `on_update_now()`'s doc says
the SQLite trigger "does the same thing" as the MySQL clause
(`entity.h:177-186`).

**Fix.** Document the difference. A test in the WHEN clause for "any other
column changed" would close it, but it changes the generated text. Item 30
would then read every existing trigger as hijacked and propose a destructive
replacement, so the reader first needs to accept the old body.

---

## Suspicions not reproduced

- **`enable_wal` compares an extended result code against a primary one.**
  `sqlite3_extended_result_codes(handle, 1)` runs at `sqlite_driver.cpp:467`,
  before `enable_wal` at `:479`, so the pragma's return code is extended.
  Item 20's check is `rc == SQLITE_READONLY` (`:433`).
  - A plain read-only file returns plain 8 and passes (W1-W6, W8).
  - `SQLITE_READONLY_DIRECTORY`, `_CANTINIT`, `_RECOVERY` and `_ROLLBACK` are
    8 plus a high byte, so they would fall through to the raise.
  - Constructing one needs a directory the process cannot write. On Windows
    that means an ACL change, which this trial's rules exclude.
  - A read-only copy with a rollback journal beside it (W5) opened without
    error.

  Fix regardless: `(rc & 0xFF) == SQLITE_READONLY`.
- **H6 and H7 on other `lower_case_table_names` settings.** Neither 0 (the
  Linux default) nor 2 (macOS) could be tested here. With 0 the server keeps
  the declared case in `REFERENCED_TABLE_NAME`, so H6 should not occur. With
  2 the server stores declared case and compares folded, and whether the
  reader agrees with that was not tested.
- **The item-1 commit mentions suppressing a `DROP INDEX` the MySQL family
  removes implicitly.** No such suppression exists in `differ.cpp`. With
  index drops in phase 2, before any column drop, none is needed: scenario A
  on MySQL and MariaDB (index narrowed, same name, column dropped) applied
  and verified clean. Recorded so nobody goes looking for it.

## Behaviour attributed to the servers

- **Identifier length against the file-system path.**
  - A 64 x U+4E2D table name fails on MySQL (`3913 ... path length too long`)
    and on MariaDB (`1005 ... errno: 38 "Filename too long"`).
  - A 64 x U+00E9 name fails on MySQL (3913), but MariaDB accepts it and
    verifies clean.
  - `validate()` counts characters correctly and refuses 65 (`identifier is
    65 characters, limit is 64`). The limit that bites is the OS encoding of
    the name under a Windows data directory.
- **Column-name folding.** Both servers fold column names beyond ASCII:
  `ÉTÉ` and `été` in one table give 1060. They are accent-sensitive: `cafe`
  and `café` coexist on every engine. `validate()`'s fold is ASCII-only by
  documented choice (`model.cpp:305-307`).
- **Row size.** `VARCHAR(16383)` and `VARBINARY(65532)` beside a `BIGINT` key
  fail with 1118 on both servers. That is the row cap documented on both
  constants in `types.h`.
- **Defaults on large objects.** MariaDB 12.3 accepts `BLOB DEFAULT 'x'` and
  `TEXT DEFAULT 'x'` and verifies them clean. MySQL's refusal is caught by
  `validate()` beforehand.
- **ENUM member comparison.** MySQL and MariaDB compare ENUM members under
  the collation (1291 for `A`/`a` and `café`/`cafe`); SQLite's CHECK does
  not. H18 is the library not reflecting this.
- **`ON UPDATE CURRENT_TIMESTAMP` fires only when the row actually changes.**
  That is the server half of H19.
- **SQLite with a directory named `<db>-wal`** fails with 526 whatever `wal`
  is set to (W7).

## What held

**Item 1, wherever the drop is its own operation.**

- The FK move with a default name (B3) planned
  `drop_foreign_key, add_column, drop_column, add_foreign_key`, applied 4
  statements and verified clean on all three engines.
- The index narrowed under its own name with a column dropped (A) applied
  and verified clean on MySQL and MariaDB.
- The extra table referencing a dropped column (C) is correct on SQLite: the
  index, the column and the table all go, and it verifies clean.
- A self-referencing extra table with rows (D2) is clean on all three.
- `t13_addcol.cpp` drops an indexed column and adds an `on_update_now` column
  in one run. SQLite planned `drop_index, add_column, drop_column,
  create_trigger`; all three engines applied it and verified clean.
- The following SQLite rebuild (a nullability change, a column dropped, a
  second clause added) leaves exactly one trigger, and it fires.
- Refusal is all-or-nothing: with a destructive operation pending and no
  opt-in, nothing is applied (G, `heal (ignore_fingerprint only)`).

**Item 10.** A table renamed by case only is a no-op on MySQL and MariaDB.
Mixed-case tables without foreign keys build and verify clean.

**Item 11.**

- 65 characters are refused; 64 two- or three-byte characters count as 64.
  SQLite builds such names and verifies them clean.
- NFC/NFD pairs and a trailing NBSP converge on every engine.

**Item 14.** MySQL and MariaDB read back exactly, and verify clean, values
containing:

- `\t`, `\n`, `\r`, `\r\n`, `\0`, `\x01`, `\x1A`;
- commas, `(`, `)`, `%`, `_` and spaces;
- the empty string.

Every value is insertable. Backslash and quote are refused by `validate()`.
SQLite matches everywhere except H10 and the NUL half of H18.

**Items 17 and 30.**

- T2 and T3: the heal creates the correctly named trigger.
- T4: six runs toggling the clause, with rebuilds in between, gave trigger
  counts 1, 0, 1, 0, 1, 1. Each run verified clean, and the trigger fires at
  the end.
- T5: an out-of-band rename `tt -> tmp_tt -> tt` leaves the body
  byte-identical and verify clean.
- T6: a rebuild of the table holding a reclaimed name does not replay it
  (`triggers: (trg_tt_updated_at_on_update,tt)`, verify clean).
- The added-column fix: verify is clean immediately after the add on all
  three engines, and the column updates.

**Item 18.** Every blob boundary through 16777215 renders the intended type
and verifies clean on both servers: 255, 3072, 65533, 65535, 65536, 70000
and 16777215. 65532 is blocked only by the documented row cap.

- Text 255, 16384, 65535 and exactly 16777215 are clean.
- A default on 16384-text or 65533-blob is refused by `validate()` on MySQL,
  and accepted and clean on MariaDB.
- The index key limit is exact at 768/769 characters.

**Item 20.** Every one of these opens with `wal = true`, keeps its journal
mode, and reads:

- a read-only rollback-journal file (W1);
- a `mode=ro` URI (W2);
- a closed WAL file made read-only (W3);
- a WAL file held open by another connection, then made read-only, opened
  both plain and `mode=ro` (W4);
- a read-only copy with a rollback journal beside it (W5);
- a read-only empty `-wal` (W6) or `-shm` (W8);
- `:memory:` (W9).

**Item 24.** Measured on both servers, for `ensure_schema` and `migrate`
alike:

- `INT_MIN`, -2147483647, -1 and 0 are refused in 0 ms with "within 0s".
- 1 is refused after about 1000 ms.
- `INT_MAX` and 100000000, with the holder releasing after 2 s, succeed in
  2011-2132 ms.
- A child process holding the lock, killed with `TerminateProcess`, releases
  it: the next `ensure_schema` succeeded in 15 ms on MySQL and 110 ms on
  MariaDB.
- 12 processes over 4 rounds against each server: 48 of 48 succeeded.

**Migrations.**

- Reversing the order of the list is a no-op.
- SQLite's single-transaction run left history untouched after M2's failure.
- The checksum's per-piece separator (`hash.h`) keeps `{"ab","c"}` and
  `{"a","bc"}` distinct (checked statically).

## Not reached

- Servers with `lower_case_table_names` 0 or 2.
- MySQL-family migration resume after a failure midway through a migration,
  beyond M1's partial commit.
- Primary-key column changes on SQLite (`DROP COLUMN` of a key column).
- The scaffolder's round trip of these shapes, and `ConnectionPool`.
- A SQLite hot journal that actually yields `SQLITE_READONLY_ROLLBACK`.

## Cleanup

24 databases were created on each server, `schemata_trial_h_o_a` through
`schemata_trial_h_addcol`. Each was dropped by exact name through a helper
that refuses any name without the `schemata_trial_h_` prefix. No statement
named an `hbw_*` schema. The only server-wide query was the
`information_schema.schemata` filter below. Final check:

```
port 3306 :
  (end of list)
port 3307 :
  (end of list)
```

The SQLite files remain in `scratchpad\round3\h\data\` as evidence.
