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
| **1** | A SQLite rebuild regenerates the table from the model and discards user CHECKs, table UNIQUE, generated columns, DEFERRABLE, `WITHOUT ROWID`, `STRICT` and declared types -- a widening one with no opt-in -- then attests clean | silent constraint loss | sqlite | K3, L1 | fixed |
| **2** | A primary-key change is invisible to the differ; `remove()` then deletes every row sharing the model's key | wrong-row delete | all | K2 | fixed |
| **3** | A COMMIT whose reply is lost is treated as rolled back: keys are withdrawn, committed work is re-pended, and the retry duplicates it | duplicate rows | mysql, mariadb | J1 | fixed |
| **4** | A statement that ends the transaction and opens another (`CALL` doing COMMIT; START TRANSACTION, or raw `START TRANSACTION` on MariaDB) is not seen | duplicates / loss | mysql, mariadb | J2 | fixed |
| **5** | A key column referenced by a foreign key cannot be retyped (both servers) or lengthened (MariaDB) | permanent wedge | mysql, mariadb | K1 | fixed |
| **6** | The `on_update_now` trigger is keyed on `rowid`: on a WITHOUT ROWID table every UPDATE fails for every client; beside a column named `rowid` it stamps other rows | broken writes, wrong rows | sqlite | L2 | fixed |
| **7** | A `date{}`, an invalid date or a year above 9999 is stored and can never be read back; one such row makes the whole table unreadable, through `std::invalid_argument` | unreadable data | sqlite, mariadb | L3 | fixed |
| **8** | The server reader hides tables that exist (`sqlite_*`, MariaDB system-versioned): phantom `create table`, 1050 on every run after | permanent wedge | mysql, mariadb | L4 | fixed |

### Tier 2 -- silent wrong results and phantom drift

| # | Finding | Severity | Engines | Source | Status |
|---|---|---|---|---|---|
| **9** | Scaffolded DATETIME/DATE/TIME/TIMESTAMP/BOOLEAN and other unrecognised types read as `double`; `parse_decimal` accepts a numeric prefix | silent truncation | sqlite | L5 | fixed |
| **10** | Untyped and `ANY` columns scaffold to `Blob`; a write changes the stored type | silent type change | sqlite | L6 | fixed |
| **11** | `INTEGER PRIMARY KEY` without AUTOINCREMENT is not identity: an insert stores key 0; fixing it by hand is a destructive rebuild described `int64 -> int64` | wrong key | sqlite | L7 | fixed |
| **12** | `Context::find()` does not track the entity its documentation says it tracks | silent lost write | all | L8 | documented |
| **13** | Inserts bind every column, so a column default never applies to a Schemata insert | wrong values | all | L9 | documented |
| **14** | `SUM` over an int64 overflow returns 0 on the servers; `expr.h` describes SQLite wrongly | wrong result | mysql, mariadb | L10 | fixed |
| **15** | `TINYINT(1)` is scaffolded as `bool`: a stored 5 is written back as 1 | silent value change | mysql, mariadb | L11 | fixed |
| **16** | The SQLite unsigned CHECK is never read back: removal and signedness changes attest clean, and a later rebuild wedges | silent, then wedge | sqlite | K4 | fixed |
| **17** | The storage engine is never read: a model foreign key on a MyISAM table is "applied", never exists, and drifts for ever | silent + drift | mysql, mariadb | K5 | fixed |
| **18** | The SQLite enumeration CHECK is found by raw text: a quoted column name or a CHECK-like default gives a rebuild on every run | phantom drift | sqlite | K6, L12 | fixed |
| **19** | SQLite `on_update_now` never moves a column holding NULL, and overwrites an UPDATE that sets the column to its current value; DESIGN.md says an explicit set keeps its value on all three | divergence, wrong doc | sqlite | probe | fixed |
| **20** | `from_sql()` over a `CALL` returns no rows, silently | wrong result | mysql, mariadb | J4 | fixed |
| **21** | The pool does not reset session state: a borrower that leaves `autocommit=0` makes the next borrower's reported-successful writes roll back on return | silent loss | mysql, mariadb | J5 | fixed |

### Tier 3 -- blocked work

| # | Finding | Severity | Engines | Source | Status |
|---|---|---|---|---|---|
| **22** | The scaffolder reports success for schemas its own `validate()` refuses (expression indexes as column `""`, generated-column indexes, FTS shadow tables, no key, `DECIMAL(19,4)`, TEXT prefix indexes) | blocked | all | L13 | fixed |
| **23** | An index the model cannot express is permanent destructive drift; every later additive change is refused | blocked | sqlite | L14 | fixed |
| **24** | `ADD COLUMN ... NOT NULL DEFAULT CURRENT_TIMESTAMP` is classified additive; SQLite refuses it on every run | blocked | sqlite | L15 | fixed |
| **25** | Server scaffold maps generated columns as writable and BIT as `std::string`: no row of such a table can be inserted | blocked | mysql, mariadb | L16 | fixed |
| **26** | `schemata.exe` cannot open a SQLite path holding a non-ASCII character | blocked | sqlite (CLI) | L17 | fixed |
| **27** | A first build interrupted before its `CREATE UNIQUE INDEX` is refused by every default run | blocked | mysql, mariadb | K7 | fixed |
| **28** | A table renamed by case only needs `allow_destructive`; foreign-key names are compared byte-exact | blocked | mysql, mariadb | K8 | fixed |
| **29** | SQLite: a user view over a dropped column blocks `DROP COLUMN` for ever, or breaks silently beside a rebuild | blocked / inconsistent | sqlite | K9 | fixed |
| **30** | A whole-transaction rollback by any error but 1213/1205 (MariaDB 1020, a handler's ROLLBACK) is reported as possibly committed, and the retry loop is refused | blocked | mysql, mariadb | J3 | fixed |

### Tier 4 -- guards, messages and consistency

| # | Finding | Severity | Engines | Source | Status |
|---|---|---|---|---|---|
| **31** | Adding or restoring `on_update_now` on the MySQL family is destructive, described `timestamp -> timestamp` | guard, message | mysql, mariadb | K10 | fixed |
| **32** | Read-only operations change the database: scaffold and `verify_schema` switch it to WAL; the CLI creates a mistyped path | consistency | sqlite | L18 | fixed |
| **33** | The 5 s busy timeout does not absorb a co-tenant writer, and `SQLITE_BUSY` has no retryable error class | consistency | sqlite | L19 | fixed |
| **34** | `validate()` admits `sqlite_` and `__schemata_` table names | guard | all | L20 | fixed |
| **35** | Undocumented divergences: server `AVG` precision, the sign of -0.0, invalid UTF-8 text | consistency | all | L21 | fixed |

### Tier 5 -- documentation and the test suite

| # | Finding | Status |
|---|---|---|
| **36** | A changed default lands only as a side effect of unrelated work, at different steps per engine; undocumented (K11) | documented |
| **37** | Tests index a result (`.front()`, `[0]`) without checking its size, about 200 sites; on a regression that is undefined behaviour, and a crash takes the whole suite executable down with every later result (seen on SQLite 3.34 and MySQL 9) | fixed |
| **38** | MariaDB `a_lock_wait_timeout_does_not_abandon_the_transaction` failed once under trial load and passed on two reruns; its message was not captured | fixed |

### Found while fixing this round

Each was found by the work on another item, and confirmed at `file:line` by
whoever found it.

| # | Finding | Severity | Engines | Status |
|---|---|---|---|---|
| **39** | A new table whose foreign key references a column the same diff retypes is created before the column changes (`create_table` ranks 40, column work 53), so the CREATE fails (3780 / errno 150). Item 5's lift cannot help: there is no live key yet | blocked | mysql, mariadb | fixed |
| **40** | A MariaDB system-versioned table is now read (item 8), but every `ALTER` the differ proposes for one is refused by the server with 4119, and nothing refuses it up front | blocked | mariadb | fixed |
| **41** | `get_int64`'s real path casts a double to `std::int64_t` unchecked, which is undefined outside the integer's range; item 14 checked only the text path | silent wrong result | mysql, mariadb | fixed |
| **42** | After item 35, `an_average_reads_the_same_under_a_comma_decimal_locale` no longer reaches `parse_double` on the servers, because `AVG` comes back as a real: the locale fix it pins is unexercised there | test coverage | mysql, mariadb | fixed |
| **43** | `drop_extra_tables` proposes dropping any live table the model does not map, which includes a virtual table's shadow tables (`..._data`, `_idx`, `_content`): dropping one corrupts the FTS table that owns it | data corruption | sqlite | fixed |
| **44** | A scaffolded foreign key whose parent table is not in the snapshot still emits `belongs_to<Parent>`, naming a type no generated header declares, so the output does not compile | blocked | all | fixed |
| **45** | MySQL reports a string column default unquoted where MariaDB and SQLite quote it, so a scaffolded `.default_sql("x")` renders invalid DDL on MySQL -- and an unquoted default cannot be told from an expression such as `uuid()` | blocked | mysql | fixed |
| **46** | `Context::transaction()` raises MSVC's C4702 (unreachable code) at an instantiation whose body always throws -- an ordinary way to abandon a transaction. MSVC only reports it with optimisation on, so a consumer building Release with `/WX` gets a build break inside our header that no Debug build shows | blocked (consumer) | all | fixed |
| **47** | The `link_guard` probe compares each factory's address against `nullptr`. An optimiser knows a function's address is never null, folds the comparison, and drops both references -- so neither driver object is pulled from its archive, nothing collides, and the probe links. The test reported the guard broken in Release when the guard was sound | test coverage | mysql + mariadb | fixed |
| **48** | CI built Debug in every one of its 17 jobs, so no warning that needs optimisation was ever seen -- which is how 46 and 47 reached `main` | test coverage | all | fixed |
| **49** | No target declares `cxx_std_20`. `CMAKE_CXX_STANDARD` at the top of this project governs its own targets and says nothing to a consumer, so a program linking `Schemata::sqlite` compiled at its compiler's default and met the public headers as a parse failure in `sql/dialect.h` (`std::string_view` is not a member of `std`). Every way of consuming the library is affected: subdirectory, FetchContent and the installed package | blocked (consumer) | all | fixed |
| **50** | `tests/consumer` sets `CMAKE_CXX_STANDARD` itself, which is why nothing saw 49; and nothing at all built the `add_subdirectory` shape, which is the one most consumers reach for first | test coverage | all | fixed |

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

Both were traced in the end, and both had a cause.

- The `SQLITE_BUSY` is real and not a bug: the busy timeout is a wait, not a
  queue, so a writer in another process can hold the lock for longer than it.
  What was wrong is that the failure had no retryable class. It is a
  `lock_timeout` now, pinned by `sqlite.a_database_locked_past_the_busy_timeout_is_a_lock_timeout`.
- The re-add was a real ordering bug, fixed with item 3's work and pinned on
  all three engines by `a_re_added_key_still_deletes_the_rows_removed_beneath_it_first`
  and `a_re_added_key_beside_an_update_still_pointing_at_it_is_refused`.

---

## Outcome

All 48 items are closed: 45 fixed, 3 documented (12, 13, 36 -- each is
behaviour that was correct and described wrongly, so the description changed).
Every fix carries a regression test that was seen failing without it.

Items 46-48 were found last, by building Release before tagging. CI had built
Debug in all 17 jobs, so every warning that needs an optimiser was invisible
to it; `portable` now runs both build types, and the packaging steps stay on
Debug because what they check does not vary by build type.

The work was split five ways -- the SQLite reader and rebuild, the server's
keys and engines, transactions and the tracker, values and queries, the
scaffolder -- each on its own branch, each merging `main` back into itself
before being taken. The one signature the split contended over was
`create_table_sql`, which two groups extended independently; it now reads
`create_table_sql(table, dialect, collations, types, with_indexes)`.

**The pilot gate is passed.** Items 1, 9, 11, 22 and 23 are fixed, and the
scaffolder's output is now compiled by the suite rather than only compared as
text.

After the round the MariaDB server's `hbw_*` schemas were compared against the
same metadata baseline again: 144 tables and views, identical. No `schemata%`
database on either server, and no `schemata%` user.
