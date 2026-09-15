# Plan: hardening, round 4

The merged result of three adversarial trials, run against the **installed
package** in sandboxes outside the git tree, on SQLite 3.53.4, MySQL 8.4.8 and
MariaDB 12.3.3 (both servers at `lower_case_table_names = 1`), with the
package built from `aa755b9`:

- J -- transaction bookkeeping under fault injection, and ledger soaks
- K -- the differ, the schema reader, and `ensure_schema`/`verify_schema`/`migrate`
  under a moving model, concurrency and interruption
- L -- the query layer at its limits, and adopting an existing SQLite database
  (the shape of the first production user)

Individual reports: [`trials/trial-j-faults.md`](trials/trial-j-faults.md),
[`trials/trial-k-schema.md`](trials/trial-k-schema.md),
[`trials/trial-l-adoption.md`](trials/trial-l-adoption.md). Their `file:line`
citations are against `aa755b9`.

## Why

Round 3 closed 47 items. This round was run before calling the library
production ready, and was aimed at two things: round 3's own fixes, and the
first real deployment -- an application with its own SQLite database, adopted
by scaffolding. Between them the trials produced 5, 11 and 21 findings.

**Round 3's fixes held.** J's fault matrix -- lock-wait timeout, KILL QUERY,
KILL CONNECTION and deadlock at every statement position in four caller shapes,
87 cases per server -- found no divergence in three runs, and 2,300 tracker
fuzz seeds found none either. K walked a model A -> B -> C -> A -> B -> A with
rows and every step settled; 144 processes released together into
`ensure_schema()` and `migrate()` produced no failure and ran every migration
once; every SQLite kill left the old schema or the new one. 500 SQLite process
kills on WAL did no damage. Beside an old application writing the same WAL
file, about 780,000 commits lost nothing.

**What broke falls into four shapes.**

1. *The SQLite reader sees columns, not tables.* It reads `pragma_table_info`
   and recognises exactly the CHECK text Schemata emits. Everything else in the
   stored `CREATE TABLE` -- user CHECKs, table UNIQUE, generated columns,
   DEFERRABLE, `WITHOUT ROWID`, `STRICT`, declared types, the unsigned CHECK --
   is invisible, so a rebuild regenerates the table without it and verify
   attests clean (1, 16, 18), and a trigger written onto a WITHOUT ROWID table
   breaks every UPDATE (6).
2. *The scaffolder trusts SQLite's affinity for the C++ type.* Affinity decides
   how SQLite stores a value, not what the application meant: DATETIME, DATE
   and BOOLEAN become `double`, untyped columns `Blob`, a rowid key is not
   identity, and the output does not pass `validate()` (9-11, 22).
3. *The differ has no notion of what it cannot model.* A primary-key change
   (2), an expression index (23), a storage engine (17) or a foreign key on a
   retyped key (5) is either invisible or permanent drift.
4. *A transaction's end is inferred from one flag.* A COMMIT whose reply is
   lost is taken for a rollback (3); a statement that ends the transaction and
   opens another leaves the flag set (4); a rollback by any error but 1213 or
   1205 is taken for DDL's implicit commit (30).

## Verification

Before this plan was written, the cause of every finding below was checked
against the source independently of the trials' runs, except items 22, 23, 33
and 35 (L13, L14, L19, L21) and item 20 (J4), which rest on the trials' runs
and their static confirmation. Item 19 was found by the coordinator's own
probe while the trials ran.

After the round, the MariaDB server's `hbw_*` schemas were compared against a
metadata baseline taken before any trial ran (144 tables and views, create and
update times, row estimates): identical. No `schemata_*` database was left on
either server, and no `schemata*` user.

**The pilot gate.** L's verdict on adopting an existing SQLite database was
"not safely, today", with items 1, 9, 11, 22 and 23 named as what must change
before a pilot can be recommended. Those are the gate for step 6 of the
production-readiness plan.

---

## Ordering

Severity first. Every item needs a regression test that fails without its fix.

### Tier 1 -- data corruption, loss, and permanent wedges

| # | Finding | Severity | Engines | Source | Status |
|---|---|---|---|---|---|
| **1** | A SQLite rebuild regenerates the table from the model and discards user CHECKs, table UNIQUE, generated columns, DEFERRABLE, `WITHOUT ROWID`, `STRICT` and declared types -- a widening one with no opt-in -- then attests clean | silent constraint loss | sqlite | K3, L1 | |
| **2** | A primary-key change is invisible to the differ; `remove()` then deletes every row sharing the model's key | wrong-row delete | all | K2 | |
| **3** | A COMMIT whose reply is lost is treated as rolled back: keys are withdrawn, committed work is re-pended, and the retry duplicates it | duplicate rows | mysql, mariadb | J1 | |
| **4** | A statement that ends the transaction and opens another (`CALL` doing COMMIT; START TRANSACTION, or raw `START TRANSACTION` on MariaDB) is not seen | duplicates / loss | mysql, mariadb | J2 | |
| **5** | A key column referenced by a foreign key cannot be retyped (both servers) or lengthened (MariaDB) | permanent wedge | mysql, mariadb | K1 | |
| **6** | The `on_update_now` trigger is keyed on `rowid`: on a WITHOUT ROWID table every UPDATE fails for every client; beside a column named `rowid` it stamps other rows | broken writes, wrong rows | sqlite | L2 | |
| **7** | A `date{}`, an invalid date or a year above 9999 is stored and can never be read back; one such row makes the whole table unreadable, through `std::invalid_argument` | unreadable data | sqlite, mariadb | L3 | |
| **8** | The server reader hides tables that exist (`sqlite_*`, MariaDB system-versioned): phantom `create table`, 1050 on every run after | permanent wedge | mysql, mariadb | L4 | |

### Tier 2 -- silent wrong results and phantom drift

| # | Finding | Severity | Engines | Source | Status |
|---|---|---|---|---|---|
| **9** | Scaffolded DATETIME/DATE/TIME/TIMESTAMP/BOOLEAN and other unrecognised types read as `double`; `parse_decimal` accepts a numeric prefix | silent truncation | sqlite | L5 | |
| **10** | Untyped and `ANY` columns scaffold to `Blob`; a write changes the stored type | silent type change | sqlite | L6 | |
| **11** | `INTEGER PRIMARY KEY` without AUTOINCREMENT is not identity: an insert stores key 0; fixing it by hand is a destructive rebuild described `int64 -> int64` | wrong key | sqlite | L7 | |
| **12** | `Context::find()` does not track the entity its documentation says it tracks | silent lost write | all | L8 | |
| **13** | Inserts bind every column, so a column default never applies to a Schemata insert | wrong values | all | L9 | |
| **14** | `SUM` over an int64 overflow returns 0 on the servers; `expr.h` describes SQLite wrongly | wrong result | mysql, mariadb | L10 | |
| **15** | `TINYINT(1)` is scaffolded as `bool`: a stored 5 is written back as 1 | silent value change | mysql, mariadb | L11 | |
| **16** | The SQLite unsigned CHECK is never read back: removal and signedness changes attest clean, and a later rebuild wedges | silent, then wedge | sqlite | K4 | |
| **17** | The storage engine is never read: a model foreign key on a MyISAM table is "applied", never exists, and drifts for ever | silent + drift | mysql, mariadb | K5 | |
| **18** | The SQLite enumeration CHECK is found by raw text: a quoted column name or a CHECK-like default gives a rebuild on every run | phantom drift | sqlite | K6, L12 | |
| **19** | SQLite `on_update_now` never moves a column holding NULL, and overwrites an UPDATE that sets the column to its current value; DESIGN.md says an explicit set keeps its value on all three | divergence, wrong doc | sqlite | probe | |
| **20** | `from_sql()` over a `CALL` returns no rows, silently | wrong result | mysql, mariadb | J4 | |
| **21** | The pool does not reset session state: a borrower that leaves `autocommit=0` makes the next borrower's reported-successful writes roll back on return | silent loss | mysql, mariadb | J5 | |

### Tier 3 -- blocked work

| # | Finding | Severity | Engines | Source | Status |
|---|---|---|---|---|---|
| **22** | The scaffolder reports success for schemas its own `validate()` refuses (expression indexes as column `""`, generated-column indexes, FTS shadow tables, no key, `DECIMAL(19,4)`, TEXT prefix indexes) | blocked | all | L13 | |
| **23** | An index the model cannot express is permanent destructive drift; every later additive change is refused | blocked | sqlite | L14 | |
| **24** | `ADD COLUMN ... NOT NULL DEFAULT CURRENT_TIMESTAMP` is classified additive; SQLite refuses it on every run | blocked | sqlite | L15 | |
| **25** | Server scaffold maps generated columns as writable and BIT as `std::string`: no row of such a table can be inserted | blocked | mysql, mariadb | L16 | |
| **26** | `schemata.exe` cannot open a SQLite path holding a non-ASCII character | blocked | sqlite (CLI) | L17 | |
| **27** | A first build interrupted before its `CREATE UNIQUE INDEX` is refused by every default run | blocked | mysql, mariadb | K7 | |
| **28** | A table renamed by case only needs `allow_destructive`; foreign-key names are compared byte-exact | blocked | mysql, mariadb | K8 | |
| **29** | SQLite: a user view over a dropped column blocks `DROP COLUMN` for ever, or breaks silently beside a rebuild | blocked / inconsistent | sqlite | K9 | |
| **30** | A whole-transaction rollback by any error but 1213/1205 (MariaDB 1020, a handler's ROLLBACK) is reported as possibly committed, and the retry loop is refused | blocked | mysql, mariadb | J3 | |

### Tier 4 -- guards, messages and consistency

| # | Finding | Severity | Engines | Source | Status |
|---|---|---|---|---|---|
| **31** | Adding or restoring `on_update_now` on the MySQL family is destructive, described `timestamp -> timestamp` | guard, message | mysql, mariadb | K10 | |
| **32** | Read-only operations change the database: scaffold and `verify_schema` switch it to WAL; the CLI creates a mistyped path | consistency | sqlite | L18 | |
| **33** | The 5 s busy timeout does not absorb a co-tenant writer, and `SQLITE_BUSY` has no retryable error class | consistency | sqlite | L19 | |
| **34** | `validate()` admits `sqlite_` and `__schemata_` table names | guard | all | L20 | |
| **35** | Undocumented divergences: server `AVG` precision, the sign of -0.0, invalid UTF-8 text | consistency | all | L21 | |

### Tier 5 -- documentation and the test suite

| # | Finding | Status |
|---|---|---|
| **36** | A changed default lands only as a side effect of unrelated work, at different steps per engine; undocumented (K11) | |
| **37** | Tests index a result (`.front()`, `[0]`) without checking its size, about 200 sites; on a regression that is undefined behaviour, and a crash takes the whole suite executable down with every later result (seen on SQLite 3.34 and MySQL 9) | |
| **38** | MariaDB `a_lock_wait_timeout_does_not_abandon_the_transaction` failed once under trial load and passed on two reruns; its message was not captured | |

---

## Notes

**Items 1, 6, 16 and 18 are one reader.** The SQLite reader needs a tokeniser
over `sqlite_master.sql` -- string literals blanked, identifiers unquoted --
that recovers table options, column and table CHECKs, UNIQUE constraints,
generated columns, DEFERRABLE and the unsigned CHECK. With it, a rebuild can
refuse (or carry) what it would lose, the trigger can key on the primary key,
and the two CHECK searches stop matching raw text.

**Items 9, 10, 11, 15, 22 and 25 are the scaffolder reading what was declared
rather than how it is stored.** `declared_type` is already read.

**Items 3, 4 and 30 are one classification.** What ended a transaction is
decided today by whether one status flag is set and whether the error was 1213
or 1205. A COMMIT that fails on a dead connection has an unknown outcome and
must say so; a failing DML statement that takes the transaction with it rolled
back; only DDL, and a CALL, can have committed; and statements that end or open
a transaction have no business running inside one through `execute_sql()`.

**Items 6 and 19 change the trigger's text, and DESIGN.md explains why that was
avoided:** the reader recognises the library's trigger by its text, so a new
text reads every existing trigger as somebody else's. The fix has to recognise
both texts and replace the old one as an additive heal.

**Item 37 is fixed in the harness, not at 200 call sites.** The harness already
runs itself as a child process for the concurrency tests; a crashed run can be
resumed after the test it announced last, which is reported as crashed.

**Leads not filed.** J saw one plain `SQLITE_BUSY` on a first `BEGIN IMMEDIATE`
despite a 10 s timeout, and a remove and re-add of the same explicit key in one
save failing (inserts appear to run before deletes). Neither was traced; both
get a test before they are dismissed.
