# Trial K -- the differ, the schema reader, and ensure/verify/migrate under change, concurrency and interruption

Round 4. An adversarial trial against the **installed package**, aimed at the schema layer round 3 rebuilt, under three conditions it had not been put through together: a model that keeps changing, many processes starting at once, and a run cut off halfway.

(Saved by the coordinator from the trial agent's final message; the agent's environment refused the file write. Sources `src\t01`-`t07`, `common.h`, every `out_*.txt` and the SQLite files are beside this file.)

What was attacked, and why:

1. **Round 3's fixes** (`09-HARDENING-3.md` items 9-13, 16-20, 22-28, its Notes "items 9 and 10 are one fix", and the history-key Outcome). New code is the least tested code, and these are the places a moving model reaches: A -> B -> C -> back, renames next to drops, keys and indexes changing in the same run as their columns, case-only renames on folding servers, `allow_destructive` and `drop_extra_tables`. After every step: `verify_schema()` empty, a forced re-read (`ignore_fingerprint`) applies nothing, every row that should survive did.
2. **Concurrency and interruption.** Eight processes released together into `ensure_schema()` then `migrate()`; `TerminateProcess` inside a SQLite rebuild, inside a migration, between a statement and its record, inside the history-key `ALTER`; `KILL QUERY` / `KILL CONNECTION` of the program's own connection during long `ALTER`s. `manage.h` promises the next run finishes a failed one.
3. **Leads.** Defaults never compared; SQLite's unsigned `CHECK` never read back; generally, every part of a definition written into DDL but not read or not compared; and objects Schemata did not create living on tables it manages (views, triggers, generated columns, partial and expression indexes, user `CHECK`s).

## Environment

MSVC 19.51.36257 via "Visual Studio 18 2026", CMake 4.3.0-rc1, Debug/x64, C++20. Built against `scratchpad\round4\stage` only, via `find_package(Schemata CONFIG REQUIRED COMPONENTS ...)` and public headers. Each probe built twice: `<probe>_my` links `Schemata::sqlite` + `Schemata::mysql`, `<probe>_ma` links `Schemata::sqlite` + `Schemata::mariadb`; no executable links both server archives. Engines: the SQLite bundled in the package, MySQL 8.4.8 on 3306, MariaDB 12.3.3 on 3307, both servers `lower_case_table_names = 1`. Programs in `K\src`; captured output `K\out_<probe>_<engine>[_<scenario>].txt`; SQLite files in `K\data`.

| Program | What it does |
|---|---|
| `common.h` | Scratch DBs `schemata_test_1111<pid><nnn>`, dropped by exact name after re-checking the shape; `settled()` = verify + forced re-read |
| `t01_fkpk.cpp` | Key columns under change: FK key retyped, text key lengthened, primary key moved, `constraint_name()` renamed, tables renamed by case |
| `t02_seq.cpp` | A three-table model walked A->B->C->A->B->A with rows, `allow_destructive` and `drop_extra_tables` |
| `t03_blind.cpp` | Definition parts written but not read/compared: defaults, SQLite unsigned CHECK, enum CHECK recognition, storage engine, ON UPDATE |
| `t04_userobj.cpp` | User objects: generated column, CHECKs, table UNIQUE, DEFERRABLE FK, views, triggers, partial/expression/prefix indexes |
| `t05_conc.cpp` | 8 processes released together into ensure + migrate, on a fresh DB and on one needing changes, 3 rounds each |
| `t06_kill.cpp` | `TerminateProcess` mid SQLite rebuild, mid SQLite migration, between migration statements, between a statement and its record, mid history-key ALTER, mid first build |
| `t07_killq.cpp` | `KILL QUERY` / `KILL CONNECTION` (id from `SELECT CONNECTION_ID()` on the worker's own connection) during a MODIFY, a CREATE INDEX, a first build's CREATE UNIQUE INDEX, the history-key ALTER and a progress record |

**Verification status.** Every finding has a captured run and a cause confirmed in source with file:line. The servers' own reactions (error codes, MyISAM accepting an FK, a server finishing a killed client's statement) are confirmed by run only. Fixes marked "untested" were not tried.

## Summary

Eleven findings, three tier 1: a key column referenced by a foreign key can never be widened on the MySQL family; a primary-key change is invisible to the differ, and a later `remove()` deletes every row sharing the model's key; and a SQLite rebuild run without any opt-in silently discards user CHECKs, a table UNIQUE, a generated column and DEFERRABLE, then attests clean.

Concurrency and interruption held almost everywhere: 144 released processes, 0 failures, every migration exactly once; every SQLite kill left the database exactly at the old schema or the new one; every server kill released the lock and was finished by the next run. The exception: a first build cut off between `CREATE TABLE` and its `CREATE UNIQUE INDEX` is refused by the next default run for ever (K7), contrary to `manage.h`.

| # | Finding | Tier | Engines |
|---|---|---|---|
| K1 | A key column referenced by a FK cannot be retyped (both servers) or lengthened (MariaDB) | 1 wedge | mysql, mariadb |
| K2 | Primary-key change invisible; `remove()` then deletes every row sharing the model's key | 1 wrong-row delete | all |
| K3 | SQLite rebuild without opt-in discards user CHECKs, table UNIQUE, generated columns, DEFERRABLE; attests clean | 1 silent constraint loss | sqlite |
| K4 | SQLite unsigned CHECK never read back: removal/signedness invisible, a later rebuild wedges | 2 silent, then wedge | sqlite |
| K5 | Storage engine never read: on MyISAM a model FK is "applied", never exists, drifts for ever | 2 silent + drift | mysql, mariadb |
| K6 | SQLite enum CHECK found by raw text: quoted column name or default literal gives a rebuild every run | 2 drift | sqlite |
| K7 | First build interrupted before its CREATE UNIQUE INDEX is refused by every default `ensure_schema()` | 3 blocked | mysql, mariadb |
| K8 | Table renamed by case only on a folding server needs `allow_destructive`; FKs dropped and re-added | 3 blocked | mysql, mariadb |
| K9 | SQLite: user view over a dropped column blocks DROP COLUMN; beside a rebuild the drop succeeds and breaks the view | 3 blocked / inconsistent | sqlite |
| K10 | Restoring/adding `on_update_now` on the MySQL family is destructive, described "timestamp -> timestamp" | 4 guard, message | mysql, mariadb |
| K11 | A changed default lands only as a side effect of unrelated work, at different steps per engine; undocumented | 5 doc | all |

---

## K1. MySQL family: a key column referenced by a foreign key cannot be retyped or lengthened, and every run fails

**Tier 1, permanent wedge.** MySQL (retype), MariaDB (retype and lengthen). SQLite is correct: it stores neither integer widths nor text lengths, so there is nothing to run.

**Repro.** `t01_fkpk.cpp` scenario `fk_retype`. v1: `rt_parent.id` an `int32_t` identity key, `rt_child.parent_id` an `int32_t` with `belongs_to<RtParent>`. v2 makes both `int64_t`. MySQL:
```
  plan(v1 -> v2):
     alter_column     widening    rt_parent.id
        ALTER TABLE `rt_parent` MODIFY COLUMN `id` BIGINT NOT NULL AUTO_INCREMENT
     alter_column     widening    rt_child.id
     alter_column     widening    rt_child.parent_id
  ensure(v2 BIGINT keys) THREW: schemata: executing 'ALTER TABLE `rt_parent` MODIFY COLUMN `id` BIGINT NOT NULL
  AUTO_INCREMENT': Referencing column 'parent_id' and referenced column 'id' in foreign key constraint
  'FK_rt_child_rt_parent_parent_id' are incompatible. (mysql 3780)
  ensure(v2 retry) THREW: [identical]
  ensure(v2 all options) THREW: [identical]
  verify(v2): DRIFT, 3 op(s)
  rows: (2,2)
  ensure(v3 BIGINT UNSIGNED keys, all options) THREW: [identical, 3780]
```
MariaDB fails the same plan every run with `Cannot change column 'id': used in a foreign key constraint ... (mariadb 1833)`. Scenario `fk_textlen` (a `VARCHAR(20)` text key and its FK column lengthened to 40) applies and settles on MySQL, and fails every run on MariaDB: `Cannot change column 'code': used in a foreign key constraint 'FK_tl_child_tl_parent_code' (mariadb 1833)`.

**Observed.** Nothing half-applied -- the first statement fails -- but the model can never be applied, and every other change in the same model is blocked with it.

**Expected.** The constraint lifted and restored around the column work, or the change refused with a message naming the foreign key.

**Cause.** `diff_columns` emits one `alter_column` per changed column and never looks at foreign keys on either side (`differ.cpp:463-494`); `modify_column_sql` writes a bare MODIFY (`ddl.cpp:621-635`). The only `drop_foreign_key` the differ emits is for a live key no model key claims (`differ.cpp:1001-1023`). Nothing in `src` sets `foreign_key_checks` (grep: no match).

**Fix.** When an `alter_column` changes the type or length of a column that is the source or target of a foreign key, emit a phase-1 `drop_foreign_key` and a phase-5 `add_foreign_key` for each such constraint -- the teardown/build-up split round 3 introduced for items 9 and 10 -- with the severity of the column change. (Alternative, MySQL only, untested: `SET foreign_key_checks = 0` around the MODIFYs.)

## K2. Every engine: a primary-key change is invisible, and `remove()` then deletes every row sharing the model's key

**Tier 1, wrong-row delete, attested clean.** All three engines.

**Repro.** `t01_fkpk.cpp` scenario `pk_change`: v1 `key("id")`, `prop("code")`; v2 `prop("id")`, `key("code")`; v3 both keys. MySQL (`out_t01_fkpk_mysql_pk_change.txt`; MariaDB and SQLite identical):
```
  live primary key: (id)
  fingerprint v1=2b7c55cdaf3d7503 v2=243a014b49baa1bf
  ensure(v2 key code): applied=0 ops=0 skipped=false
  verify(v2): clean
  forced re-read(v2): nothing to apply
  live primary key: (id)
  sql ok: INSERT INTO pk_row (id, code, name) VALUES (3, 'A', 'dup of A')
  rows: (1,A,first)(2,B,second)(3,A,dup of A)
  find('A'): id=1 name=first
  remove(that one entity): save_changes() = 1
  rows after removing one entity: (2,B,second)
  ensure(v3 composite key (id, code)): applied=0 ops=0 skipped=false
  verify(v3): clean
  live primary key: (id)
```

**Observed.** The fingerprint changed and the live schema was read, yet the diff is empty. Verify attests a table keyed on `id` matches a model keyed on `code`. The database accepts two rows the model says are one, and removing one entity reports 1 and deletes both.

**Expected.** The key change reported, then applied as destructive (`DROP/ADD PRIMARY KEY`, or a rebuild on SQLite) or refused by name; and a delete addressed by key that removes more than one row not reported as success.

**Cause.** `column_matches` never compares `primary_key` (`differ.cpp:173-244`). `diff_indexes` skips the live primary key (`differ.cpp:571`) and the model's key is not among the desired indexes. There is no operation kind for a key (`differ.h:12-25`). `differ.cpp` never reads `primary_key` or `key_columns` (grep: no match), although the reader records them (`reader.cpp:623`, `reader.cpp:1355-1363`). The DELETE's WHERE is built from the model's key columns (`dml.cpp:30-36`, `dml.cpp:179-186`), and the tracker counts one entity regardless of rows affected (`tracker.cpp:370-371`); no affected-rows check exists in `src/query`.

**Fix.** Compare the model's key columns with `SnapshotTable::key_columns()` and treat a difference as destructive (a rebuild reason on SQLite). In `save_changes()`, check `affected_rows()` after a keyed DELETE/UPDATE and roll back when more than one row was hit.

## K3. SQLite: a rebuild without opt-in discards user CHECKs, table UNIQUE, generated columns and DEFERRABLE, then attests clean

**Tier 1, silent loss of integrity constraints.** SQLite.

**Repro.** `t04_userobj.cpp` scenario `sqlite_objects` (rerun with a fresh parent id; `out_t04_userobj_sqlite_sqlite_objects.txt`). `uo_item` hand-made with exactly the model's columns plus a column CHECK `price >= 0`, a VIRTUAL generated column `total`, an FK `DEFERRABLE INITIALLY DEFERRED`, `UNIQUE(a, b)` and a table CHECK `qty < 1000`; a view `uo_view` selecting `total`; a user trigger `uo_audit` logging inserts. v1 settles over it and all three bad inserts are refused. v2 makes `qty` nullable:
```
     rebuild_table    widening    uo_item
        CREATE TABLE "__schemata_rebuild_uo_item" ( "id" INTEGER PRIMARY KEY AUTOINCREMENT, "parent_id" INTEGER,
        "price" REAL NOT NULL, "qty" INTEGER, "a" VARCHAR(20), "b" VARCHAR(20), CONSTRAINT
        "FK_uo_item_uo_parent_parent_id" FOREIGN KEY ("parent_id") REFERENCES "uo_parent" ("id") )
        ... CREATE TRIGGER uo_audit ...
  ensure(v2 qty nullable, default options): applied=8 ops=1 skipped=false
  settled(v2): YES
  sql ok: INSERT INTO uo_item (...) VALUES (NULL, -1, 1, 'neg', 'price')
  sql ok: INSERT INTO uo_item (...) VALUES (NULL, 1, 5000, 'big', 'qty')
  sql ok: INSERT INTO uo_item (...) VALUES (NULL, 1, 1, 'x', 'y')
  sql FAILED: [inside BEGIN] INSERT ... VALUES (98, ...) -> FOREIGN KEY constraint failed (sqlite 787)
  view: THREW: ... no such column: total (sqlite 1)
```

**Observed.** A default-options run removed both CHECKs, the UNIQUE and the generated column and made the deferred FK immediate: invalid and duplicate rows are now accepted and the user's view is broken. Rows and the trigger survived. Verify says clean.

**Expected.** DESIGN.md: destructive operations "are refused by default"; D12: "Never destroy". In scenario `sqlite_indexes` the differ does exactly this right -- it refuses, without opt-in, a rebuild that would lose user indexes, and names them.

**Docs.** D12 mentions the rebuild regenerating `CREATE TABLE` from the model -- "anything the model does not know about is simply gone" -- only as motivation for collations, and lists as known gaps an index's collation and a partial `WHERE`. CHECK, UNIQUE, GENERATED and DEFERRABLE are not listed.

**Cause.** `rebuild_operation` creates the staging table from the model (`differ.cpp:1078-1085`), which writes model columns, primary key and FKs only (`ddl.cpp:489-545`). Only unmodelled triggers are carried across (`differ.cpp:1145-1156`). Severity is built from the reasons and the superseded ops only (`differ.cpp:1052-1062`). The reader cannot see these objects: `pragma_table_info` omits generated columns (`reader.cpp:614-615`; `table_xinfo` shows `total` hidden=2), the only CHECK parsed is the enum needle (`reader.cpp:233`), and `sqlite_master` is read only for tables, table DDL and triggers (`reader.cpp:561`, `577`, `930`).

**Fix.** Cheap: compare the live DDL with the DDL the model generates, and when the live one holds a CHECK, UNIQUE, GENERATED or DEFERRABLE clause the model's does not, mark the rebuild destructive and name what would be lost. Complete: carry those clauses into the staging table, the way triggers are carried.

## K4. SQLite: the unsigned CHECK is never read back

**Tier 2, silent, then permanent wedge.** SQLite (MySQL and MariaDB correct).

**Repro.** `t03_blind.cpp`. `unsigned_removed`: a `uint32_t` column rendered `CHECK ("qty" >= 0)`, table rebuilt by hand without the CHECK:
```
  verify(v1 after the unsigned constraint was removed out of band): clean
  forced re-read(...): nothing to apply
  sql ok: INSERT INTO uq_row (qty, n) VALUES (-5, 'negative')
```
Both servers report the same situation as `alter_column destructive ... int32 -> uint32`. `unsigned_signedness`:
```
-- built unsigned, model becomes signed
  ensure(v2 signed): applied=0 ops=0     verify: clean     [CHECK still there; -1 refused]
-- built signed, model becomes unsigned
  ensure(v3 unsigned, allow_destructive): applied=0 ops=0   verify: clean   [-4 accepted]
-- then an unrelated widening change: n becomes nullable
     rebuild_table    widening    uq_row
  ensure(v4 n nullable) THREW: schemata: executing 'INSERT INTO "__schemata_rebuild_uq_row" ("id", "qty", "n")
  SELECT "id", "qty", "n" FROM "uq_row"': CHECK constraint failed: qty (sqlite 275)
  ensure(v4 retry, all options) THREW: [identical]
```

**Observed.** Signedness changes and a removed CHECK are attested clean; the first unrelated change needing a rebuild re-creates the CHECK and fails every run, with a bare CHECK message naming neither the signedness change nor the rows.

**Expected.** As the servers do: the change reported destructive and refused without opt-in.

**Cause.** CHECK written at `ddl.cpp:435-437`. `comparable_type` folds signedness away on SQLite (`reader.cpp:1426-1432`); `column_matches` has no other signedness test (`differ.cpp:173-244`); the reader recovers only the enum CHECK (`reader.cpp:231-250`). The rebuild regenerates the CHECK and copies rows with INSERT ... SELECT (`differ.cpp:1084-1085`, `1100-1103`).

**Fix.** Recover `CHECK ("<col>" >= 0)` from the DDL (with K6's quoting fix) and compare it on SQLite: unsigned -> signed widening, signed -> unsigned destructive.

## K5. MySQL family: the storage engine is never read

**Tier 2, silent missing constraint plus phantom drift.** MySQL and MariaDB.

**Repro.** `t03_blind.cpp` scenario `table_engine`: `en_child` moved to MyISAM out of band, then v2 adds `belongs_to`:
```
  verify(v1 after en_child moved to MyISAM): clean
  ensure(v2 adds a foreign key): applied=1 ops=1 skipped=false
        ALTER TABLE `en_child` ADD CONSTRAINT `FK_en_child_en_parent_pid` FOREIGN KEY (`pid`) REFERENCES `en_parent` (`id`)
  ddl(en_child): ... KEY `FK_en_child_en_parent_pid` (`pid`) ) ENGINE=MyISAM ...      [mariadb]
  verify(v2): DRIFT, 2 op(s)   drop_index destructive + add_foreign_key destructive
  ensure(v2 heal): applied=2   verify(v2 after heal): DRIFT, the same 2 ops, every run
  sql ok: INSERT INTO en_child (pid) VALUES (999)
```

**Observed.** `ensure_schema()` reports success for a foreign key that does not exist; an orphan row is accepted; verify never comes back clean; every heal drops the index and re-adds the ghost key, and every `ignore_fingerprint` run of the model is refused without opt-in. (MyISAM silently accepting the FK is server behaviour, by run.)

**Expected.** Schemata creates tables `ENGINE=InnoDB` because FKs need it (`ddl.cpp:537-542`); a table on another engine reported, and a model FK on it refused. D12 calls storage engine a property "of the same shape" as collation, but nothing handles it.

**Cause.** The table query reads only `TABLE_NAME` and `TABLE_COLLATION` (`reader.cpp:1299-1302`); nothing in `src/schema` reads ENGINE (grep). The index MyISAM keeps is not marked constraint-backed (`reader.cpp:1319`) and is proposed for dropping (`differ.cpp:566-589`).

**Fix.** Read ENGINE; in `guard_server`, refuse FKs on or to a non-InnoDB table, naming the table and engine; have verify report such tables.

## K6. SQLite: the enum CHECK is found by raw text

**Tier 2, phantom drift, heal is a rebuild every run.** SQLite (MySQL family correct).

**Repro.** `t03_blind.cpp` scenarios `enum_quote_name` and `enum_in_default`:
```
        CREATE TABLE "eq_row" ( ..., "we""ird" VARCHAR(1) NOT NULL CHECK ("we""ird" IN ('a','b')) )
  read back we"ird: declared=VARCHAR(1) allowed={ }
  verify: DRIFT  rebuild_table widening eq_row
  forced re-read: PHANTOM applied=5 ops=1      [heal again: applied=7]

        CREATE TABLE "eq_row" ( ..., "v" VARCHAR(40) NOT NULL DEFAULT 'CHECK ("v" IN (''zz''))' )
  read back v: declared=VARCHAR(40) allowed={ '' '' '\n' }
  verify: DRIFT  rebuild_table widening eq_row
  forced re-read: PHANTOM applied=7 ops=1
```

**Cause.** The needle `CHECK ("{}" IN (` is built from the raw column name (`reader.cpp:233`) while the DDL doubles the quote via `quote_identifier` (`ddl.cpp:426`), so it never matches; and it is searched in the raw DDL (`reader.cpp:234`), so a string literal can match first -- only the closing parenthesis uses `blank_quoted` (`reader.cpp:244`). Round 3 item 20 fixed the closing half of this parse; this is the opening half.

**Fix.** Build the needle with `quote_identifier(column, sqlite)` and search a copy of the DDL with string literals blanked (identifier quoting kept).

## K7. MySQL family: a first build interrupted before its CREATE UNIQUE INDEX is refused by every default run

**Tier 3, blocked until opt-in.** MySQL and MariaDB.

**Repro.** `t07_killq.cpp` scenario `unique_first_build`, a real interruption: a worker thread runs `ensure_schema()` on a fresh DB; the main connection, seeing `kqx_row` appear, takes `LOCK TABLES kqx_row READ` (holding the worker's CREATE UNIQUE INDEX on a metadata lock) and `KILL CONNECTION`s the worker's own `CONNECTION_ID()`. MySQL (MariaDB identical):
```
  attempt 1: table created, CREATE UNIQUE INDEX waiting: (Query,Waiting for table metadata lock,CREATE UNIQUE INDEX ...)
  sql ok: KILL CONNECTION 24661
  worker: THREW: ... 'CREATE UNIQUE INDEX `UX_kqx_row_code` ON `kqx_row` (`code`)': Lost connection ... (mysql 2013)
  indexes(kqx_row): (PRIMARY,id)
  verify(after the interrupted first build): DRIFT  create_index destructive kqx_row.UX_kqx_row_code
  ensure(rerun, default options) THREW: schemata: refusing to apply 1 destructive operation(s); ... - create index 'UX_kqx_row_code' on 'kqx_row'
  ensure(rerun again, default options) THREW: [identical]
  ensure(rerun, allow_destructive): applied=1 ops=1
```
`t06_kill.cpp` `server_first_build` reaches the same state deterministically with the same refusal. (`TerminateProcess` does not: the server finishes the orphaned statement. Realistic triggers are a lost connection, a KILL, or `lock_wait_timeout` on the metadata lock.)

**Observed.** An empty table whose index is simply the rest of the build; every restart with default options refuses, with no hint that this is an unfinished build.

**Expected.** `manage.h:37-42`: "a failure partway leaves the earlier ones in place ... the next run re-reads the live schema and finishes the job"; `manage.cpp:405-408` repeats it; `differ.cpp:427`: "Indexes travel with the table so the two can never be applied apart".

**Cause.** The `create_table` operation holds CREATE TABLE (primary key and FKs inline, `ddl.cpp:489-545`) followed by each index as a separate statement (`differ.cpp:427-430`, `ddl.cpp:582-593`), applied one at a time with implicit commits (`manage.cpp:405-409`). On rerun a unique `create_index` is destructive by kind (`differ.cpp:525-526`).

**Fix.** On the MySQL family, emit indexes inline in CREATE TABLE (`UNIQUE KEY` / `KEY`), so a table and its indexes arrive in one statement; or treat a unique `create_index` on an empty table as additive.

## K8. MySQL family: a table renamed by case only needs `allow_destructive`, and its FKs are dropped and re-added

**Tier 3, blocked.** MySQL and MariaDB with `lower_case_table_names = 1` (SQLite clean).

**Repro.** `t01_fkpk.cpp` scenario `case_table_fk`: `ct_parent`/`ct_child` -> `CT_Parent`/`CT_Child`, FK at its default name:
```
  ensure(v2 CT_Parent/CT_Child, default options) THREW: schemata: refusing to apply 2 destructive operation(s); ...
  - drop foreign key 'FK_ct_child_ct_parent_pid' on 'CT_Child' (not in the model) - add foreign key 'FK_CT_Child_CT_Parent_pid' on 'CT_Child'
  verify(v2 (renamed by case only)): DRIFT, 2 op(s)
  ensure(v2 all options): applied=2   verify: clean
```

**Observed.** DESIGN D4 says of folding servers that "renaming by case alone is no change"; here it blocks every default run of the model, and applying it re-adds each default-named FK (InnoDB re-validates every row). A `constraint_name()` changed by case only (`fk_rename` v3) does the same; D4 does not list constraint names, so that half is consistency rather than contradiction.

**Cause.** The default FK name embeds the declared table spellings (`model.cpp:153-155`). On the MySQL family the live key is found byte-exact by name (`differ.cpp:897-898` -> `reader.cpp:1348-1353`) and claimed byte-exact (`differ.cpp:993-994`). Item 22 folded column and index names (`reader.cpp:1334-1346`), not FK names.

**Fix.** Fold FK names with `same_identifier` in `find_foreign_key` and the claim loop. (Untested: whether a server with `lower_case_table_names = 0` allows two FK names differing only in case.)

## K9. SQLite: a user view over a dropped column blocks DROP COLUMN for ever, unless a rebuild happens in the same run

**Tier 3, blocked alone; silently broken beside a rebuild.** SQLite.

**Repro.** `t04_userobj.cpp` scenario `dropcol_view`:
```
  sql ok: CREATE VIEW dc_view AS SELECT id, legacy FROM dc_row
  ensure(v2 legacy dropped, allow_destructive) THREW: ... 'ALTER TABLE "dc_row" DROP COLUMN "legacy"': error in view dc_view after drop column: no such column: legacy (sqlite 1)
  ensure(v2 retry) THREW: [identical]
  ensure(v3 legacy dropped and keep nullable (rebuild), allow_destructive): applied=7   settled(v3): YES
  view: THREW: ... no such column: legacy (sqlite 1)
```
MySQL and MariaDB drop the column and leave the view invalid (1356), which is their own behaviour.

**Observed.** The outcome depends on whether an unrelated edit forces a rebuild: alone, blocked for ever with a raw engine error; beside a rebuild, it succeeds, the view breaks, verify says clean.

**Cause.** `drop_column` is a plain DROP COLUMN (`ddl.cpp:615-619`) run with `legacy_alter_table = OFF`; the rebuild turns `legacy_alter_table` on first (`manage.cpp:441-444`, `:498`), specifically avoiding the view check. The reader never reads views (`reader.cpp:561`).

**Fix.** Find views referencing the table and refuse both paths with one message naming the view and the column.

## K10. MySQL family: restoring or adding `on_update_now` is destructive, described "timestamp -> timestamp"

**Tier 4, guard and message.** MySQL and MariaDB (SQLite correct: an additive `create_trigger`).

**Repro.** `t03_blind.cpp` scenario `onupdate_removed`:
```
  sql ok: ALTER TABLE ou_row MODIFY touched DATETIME(6) NOT NULL
  verify: DRIFT  alter_column destructive ou_row.touched
        ALTER TABLE `ou_row` MODIFY COLUMN `touched` DATETIME(6) NOT NULL ON UPDATE CURRENT_TIMESTAMP(6)
  ensure(heal) THREW: schemata: refusing to apply 1 destructive operation(s); ... - alter column 'ou_row.touched': timestamp -> timestamp
```
Adding `on_update_now()` to an existing column takes the same path (confirmed statically).

**Cause.** `column_matches` sees the difference (`differ.cpp:235-237`); `column_change_severity` has no branch for it and falls through to `return Severity::destructive` (`differ.cpp:307`); the description prints only the types (`differ.cpp:471-473`).

**Fix.** Classify a difference in `on_update_now` alone as widening, and describe it ("on update clause added/removed").

## K11. A changed default lands only as a side effect of unrelated work, differently per engine

**Tier 5, documentation.** All engines.

**Repro.** `t03_blind.cpp` scenario `default_change` -- the default in force after each step (verify clean at every step, every engine):

| Step | SQLite | MySQL | MariaDB |
|---|---|---|---|
| v1 DEFAULT 'new' | new | new | new |
| v2 DEFAULT 'open' only | new | new | new |
| v3 + status lengthened (MODIFY) | new | open | open |
| v4 + another column nullable (SQLite rebuild) | open | open | open |

**Docs.** `differ.h:142-147` documents that defaults are not compared and are "still emitted on CREATE" -- intended, not the finding. It does not say that every MODIFY also emits the default (`ddl.cpp:621-635` via `ddl.cpp:407-409`), and so does every SQLite rebuild (`differ.cpp:1084-1085`).

**Fix.** Document it in `differ.h` and DESIGN.md, and recommend a migration for changing a default.

---

## Behaviour attributed to the engines

- **SQLite DROP COLUMN does not check triggers**: a trigger naming the dropped column fails at the next UPDATE, and a rebuild replays it verbatim. MySQL and MariaDB fail the same way (1054).
- **Servers dropping a column a view uses** leave the view invalid (1356); MySQL also drops a CHECK referencing only that column.
- **MyISAM** accepts `FOREIGN KEY` and keeps only an index.
- **Lengthening a VARCHAR FK column in place**: MySQL 8.4 allows it; MariaDB 12.3 refuses (1833).
- **`TerminateProcess` of a client does not stop its statement**: the server finishes it and holds GET_LOCK until then (in t06 the history-key ALTER completed after the kill and the next `migrate()` waited 12.6 s, then succeeded; a progress UPDATE blocked on a row lock completed once the lock was released). Only KILL interrupts a statement.

## What held

**Round 3 fixes under a moving model (t02, all three engines).** A->B->C->A->B->A with rows; after every step `settled: YES`, a forced re-read with `drop_extra_tables` gave `ops=0 applied=0`, `ROWS OK`. B: column renamed by case (item 22), `unique` -> `indexed`, a unique column added, an `on_update_now` column dropped, FK `on_delete` changed, an index renamed by case and narrowed onto the FK column (items 9, 11), an extra table dropped with `drop_extra_tables`. C: the FK column dropped while the key moves to a new column under `constraint_name()` (item 10), an index moved to new columns under its old name, a nullability rebuild; then back to A, recreating columns, trigger and extra table. `fk_rename` v1->v2, `fk_textlen` on MySQL, `case_table_fk` on SQLite (items 16, 23).

**Concurrency (t05).** 8 processes released together into ensure + migrate: 3 rounds on a fresh DB (SQLite with the file absent) and 3 rounds on a v1 DB with 2000 rows per table released at v2 (a SQLite rebuild, server MODIFYs, a new index, a three-statement migration with a backfill). 144 processes, 0 failures, every round settled, every migration run exactly once, backfill once (2000,2000,0). Item 27 holds.

**Interruption, SQLite (t06).** 300 000-row rebuild (697 ms uninterrupted): kills at 5-400 ms left the old schema, the kill at 600 ms found the new one committed; never a `__schemata_rebuild_*` leftover; `quick_check` ok, `foreign_key_check` empty, rows and user trigger intact; the final run settled. 1 000 000-row migration: kills at 5-700 ms left no history and no tables; the rerun applied everything once.

**Interruption, servers (t06/t07).** Kill inside statement 2 of 3: `steps=1`, rerun ran 2 and 3 once. KILL QUERY (1317) / KILL CONNECTION (2013) on a 1 000 000-row MODIFY: table unchanged, `GET_LOCK(...,0)` from a new connection succeeded at once, after KILL QUERY the same connection usable and holding no lock. KILL QUERY during the CREATE INDEX after a committed MODIFY: the default rerun finished and settled. History-key ALTER on 600 000 rows killed by TerminateProcess, KILL QUERY and KILL CONNECTION: key stayed varchar, rows kept, lock free; the next `migrate()` converted it and recorded the pending migration. Kill between a statement and its record (the UPDATE waiting on a row lock, then KILL CONNECTION): the statement re-ran once (x=2), exactly as `migrate.h:172-180` and DESIGN.md document.

**User objects.** Server CHECKs, a view and a trigger verify clean, survive a MODIFY and still enforce. Server generated columns and expression/prefix indexes read without a crash and are reported as destructive drops, never applied without opt-in. A SQLite rebuild that would lose partial/expression indexes is refused without opt-in and names them. On the servers an enum on a column named `we"ird` and a CHECK-like default both settle. The SQLite ON UPDATE heal is additive. Unsigned removal is detected on the servers.

**Definition parts, written vs. read and compared:**

| Part | Read | Compared | Result |
|---|---|---|---|
| type / integer width | all | all (SQLite folds widths by design) | held; K1 on keys |
| unsigned | servers; SQLite **no** | servers; SQLite **no** | K4 |
| length / fixed length | all | MySQL family only (by design) | held |
| NOT NULL, identity | all | all | held |
| DEFAULT | all | no (documented) | K11 |
| ON UPDATE | all | all | K10 (severity) |
| enumeration | servers; SQLite by text | all | K6 |
| primary key membership | all | **no** | K2 |
| FK columns / target / actions | all | all | held |
| FK name | all | MySQL family byte-exact | K8 |
| ENGINE=InnoDB | **no** | **no** | K5 |
| index name / columns / unique | all | all | held |
| user CHECK / UNIQUE / GENERATED / DEFERRABLE (SQLite) | **no** | no | K3 |

Not attacked here: decimal precision/scale, timestamp precision, collation (re-attack), table default charset.

## Observations, not findings

- On the servers, processes that lose the lock race still re-read the whole live schema: the fingerprint is checked only before the lock (`manage.cpp:591`), whereas SQLite re-checks it inside (`manage.cpp:475`). Time, not correctness.
- Some probe inserts failed for reasons unrelated to any conclusion (over-long strings 1406, `INSERT ... DEFAULT VALUES` on the servers, `ADD INVISIBLE INDEX` word order, MariaDB lacking functional-index syntax).

## Not reached

`lower_case_table_names` 0 or 2; round 3 items 12, 13 (beyond trigger recreation in t02), 17, 19, 25, 26 as targets of their own; the `foreign_key_checks = 0` workaround for K1; a SQLite kill during a WAL checkpoint.

## Clean-up

Every database Trial K created was named `schemata_test_1111<pid><nnn>` and dropped by exact name after re-checking it against `^schemata_test_[0-9]+$` immediately before the DROP. No server user was created, no statement named an `hbw_*` schema, no GLOBAL variable was changed, and every KILL used an id from `SELECT CONNECTION_ID()` on this program's own worker connection.

`SHOW DATABASES LIKE 'schemata%'` on both servers, users on 3306:
```
port 3306:  8.4.8           schemata_test_642509536576000
port 3307:  12.3.3-MariaDB  schemata_test_642667816820000
users on 3306: (none)
```
Checked again minutes later:
```
port 3306:  schemata_test_730953329620000
port 3307:  schemata_test_613875337, schemata_test_642667816820000, schemata_test_731306836844000
users on 3306: (none)
```
The list is not empty and changes between checks. None of these names carries Trial K's `schemata_test_1111` prefix; trials J and L were running against the same servers at the same time. Rule 1 forbids dropping databases this program did not create, so they were left alone. No Trial K database remains on either server, and there are no `schemata%` users on 3306. Re-run the check once J and L have finished. The SQLite files remain in `K\data\` as evidence.
