# Plan: hardening, round 3

The merged result of three further adversarial trials, run against the
**installed package** in sandboxes outside the git tree, on SQLite 3.53.4,
MySQL 8.4.8 and MariaDB 12.3.3 (both servers at `lower_case_table_names = 1`
and `innodb_rollback_on_timeout = 0`, the Windows defaults):

- G -- transactions, the change tracker and `Context`
- H -- the differ, the schema reader, and `ensure_schema`/`verify_schema`/`migrate`
- I -- value guards, identifiers, the scaffolder and packaging

Individual reports: [`trials/trial-g-transactions.md`](trials/trial-g-transactions.md),
[`trials/trial-h-schema.md`](trials/trial-h-schema.md),
[`trials/trial-i-guards.md`](trials/trial-i-guards.md).

## Why

Round 2 closed 33 items and taught one lesson: round 1's fixes had introduced
regressions. This round was aimed squarely at round 2's own fixes, in the three
areas they touched. Between them the trials produced 14, 19 and 6 findings.

**Round 2's fixes held wherever they were attacked on their own terms.** The
nesting refusal, the commit guard, deadlock and `KILL` handling where the error
propagates, key-only changes, UTF-8 identifier validation, the float narrowing
guard, the packaging component split, the lock-timeout clamp, WAL on read-only
files and the trigger reclaim all survived deliberate attack.

**What broke is the edges of those fixes, and three shapes account for most of
it.**

1. *The connection's count of open transactions is never checked against the
   server after the fact.* A lock-wait timeout is treated as a rollback when it
   is not (G1), a real server-side rollback is invisible to `save_changes()`
   (G2), DDL through the Context's own raw forwarder still commits silently
   (G3), and a refused SQLite `COMMIT` leaves the transaction open while the
   count says closed (G11). The comment explaining why the MySQL driver does not
   read `SERVER_STATUS_IN_TRANS` is wrong about MariaDB Connector/C, which
   exposes it through `mariadb_get_infov`.
2. *The tracker's staging records an entity only the first time a transaction
   touches it* (G5, G6), and item 4's "keep the first snapshot" cannot tell a
   changed key from an object reused for a different row (G7).
3. *Item 1's dependency sort orders operations, not statements.* A recreate
   carries its own `DROP` inside a build-up operation (H1, H2), extra-table
   drops are appended after everything (H4), and an index InnoDB adopted for a
   foreign key cannot be dropped at all (H3). Four new permanent wedges.

## Verification

Before this plan was written, the cause of every finding below was checked
against the source independently of the trials' runs, except G2, G6, G9, G10,
G13 and H8, which rest on the trial's static confirmation and its runs. I6's
missing-DLL half was also reproduced independently before the round began.

After the round, the MariaDB server's `hbw_*` schemas were compared against a
metadata baseline taken before any trial ran (144 tables and views, create and
update times, row estimates): identical. No `schemata_*` database was left on
either server.

---

## Ordering

Severity first. Every item needs a regression test that fails without its fix.

### Tier 1 -- data corruption, loss, and permanent wedges

| # | Finding | Severity | Engines | Source | Status |
|---|---|---|---|---|---|
| **1** | Lock-wait timeout (1205) treated as a rollback; the open transaction is abandoned and the next `START TRANSACTION` commits it | duplicate rows | mysql, mariadb | G1 | fixed |
| **2** | A transaction the server ended itself is still joined by `save_changes()`; each statement autocommits | duplicates, loss, wrong row | all | G2 | fixed |
| **3** | DDL through `Context::execute_sql()` inside a Scope commits implicitly, and the retry duplicates | duplicate rows | mysql, mariadb | G3 | fixed |
| **4** | A failed multi-entity `save_within()` caught and retried inside the Scope writes the parent twice | duplicate rows | all | G4 | fixed |
| **5** | `rollback_to()` does not restore an entity staged before the savepoint and saved again after it | lost update/delete | all | G5 | fixed |
| **6** | Whole-transaction rollback loses a later `remove()` of an entity the transaction already touched | silent loss | all | G6 | fixed |
| **7** | `enter()` keeps the old snapshot when an object is reused for another row; `remove()` deletes the previous row | wrong-row delete | all | G7 | fixed |
| **8** | The generation token is per connection and starts at 0, so staging from one connection passes as live on another | duplicate rows | all | G8 | fixed |
| **9** | An index narrowed under its own name while one of its columns is dropped | permanent wedge | sqlite | H1 | fixed |
| **10** | A foreign key keeping `constraint_name()` while moving to a new column | permanent wedge | mysql, mariadb | H2 | fixed |
| **11** | `indexed()`/`unique()` removed from a foreign-key column InnoDB adopted the index for | permanent wedge | mysql, mariadb | H3 | fixed |
| **12** | An extra table referencing a column the model drops is dropped last | permanent wedge | mysql, mariadb | H4 | fixed |
| **13** | Generated trigger names collide across tables: a fresh build never succeeds, an existing one ping-pongs | wedge / silent loss | sqlite | H5 | fixed |

### Tier 2 -- silent wrong results and phantom drift

| # | Finding | Severity | Engines | Source | Status |
|---|---|---|---|---|---|
| **14** | A finished Scope still resolves the Context's staging after a second Scope has begun | duplicates / loss | all | G9 | fixed |
| **15** | Rollback writes a key back into an entity the caller has `forget()`-ed, including a destroyed one | latent UAF | all | G10 | fixed |
| **16** | A foreign key to a mixed-case table drifts for ever on a folding server | phantom drift | mysql, mariadb | H6 | fixed |
| **17** | A non-ASCII upper-case table name: item 10's drift again, and 1050 on heal | drift + crash | mysql, mariadb | H7 | fixed |
| **18** | An out-of-band rename the model follows leaves a trigger `verify_schema()` attests as clean | silent, then wedge | sqlite | H8 | fixed |
| **19** | `MEDIUMTEXT`, `LONGTEXT` and `LONGBLOB` lengths never converge | phantom drift | mysql, mariadb | H9 | fixed |
| **20** | An enumeration value containing `)` truncates the parsed list | phantom drift | sqlite | H10 | fixed |

### Tier 3 -- blocked work and build breaks

| # | Finding | Severity | Engines | Source | Status |
|---|---|---|---|---|---|
| **21** | SQLite: a `COMMIT` refused as busy leaves the transaction open while the connection believes it closed | blocked, raw writes lost | sqlite | G11 | fixed |
| **22** | A column renamed by case only can never be applied | blocked | all | H11 | fixed |
| **23** | SQLite table names compared case-sensitively; model tables differing only in case pass `validate()` | blocked | sqlite (validate: all) | H12 | fixed |
| **24** | `drop_extra_tables` gives up on a foreign-key cycle it could remove | blocked | all | H13 | fixed |
| **25** | `fixed_length()` above 255 passes `validate()`; both servers refuse it | blocked | mysql, mariadb | H14 | fixed |
| **26** | Any index over `BINARY(n)`/`VARBINARY(n)` refused by `validate()`, UUID keys included | blocked | mysql, mariadb | H15 | fixed |
| **27** | Concurrent `ensure_schema()` on SQLite reads the schema before `BEGIN IMMEDIATE` | blocked at startup | sqlite | H16 | fixed |
| **28** | Migration ids equal under the server's collation pass the duplicate check; a case-renamed id re-runs on SQLite | blocked / re-run | all | H17 | fixed |
| **29** | The scaffolder writes a collation into the model factory unescaped and unchecked | build break, injection | all | I1 | fixed |
| **30** | Two generated entities differing only in case overwrite each other on a case-insensitive filesystem | build break | all | I2 | fixed |
| **31** | The reserved-macro list omits `<cerrno>`/`<climits>` and several `<windows.h>` macros | build break | all | I3 | fixed |
| **32** | `find()` casts an unsigned key through `int64_t` before item 25's guard sees it | blocked / inconsistent | mysql, mariadb | I5 | fixed |

### Tier 4 -- guards, messages and consistency

| # | Finding | Severity | Engines | Source | Status |
|---|---|---|---|---|---|
| **33** | The pool returns a connection with a transaction open, and the next borrower joins it | usability | all | G12 | fixed |
| **34** | Item 7's stale-key refusal blocks unrelated work once a withdrawn id is legitimately reused; `clear()` does not reset it | false positive | sqlite | G13 | fixed |
| **35** | `Query` accepts a temporary `Model` | consistency | all | G14 | fixed |
| **36** | `one_of()` values the engines refuse pass `validate()`: case duplicates on the MySQL family, NUL on SQLite | guard | all | H18 | fixed |
| **37** | SQLite `on_update_now()` fires on an UPDATE that changes nothing; the servers do not | divergence | all | H19 | documented |
| **38** | The NaN/infinity bind refusal fires on query comparands too, on SQLite only | divergence | sqlite | I4 | fixed |
| **39** | The installed `schemata.exe` cannot start without `libmysql.dll`; `--namespace` segments `std`/`schemata` pass and generate broken headers | packaging | all | I6 | fixed |

### Tier 5 -- documentation found by the audit alongside this round

| # | Finding | Status |
|---|---|---|
| **40** | CMake minimum stated as 3.21; `FILE_SET` needs 3.23 | fixed |
| **41** | README requirements name MSVC 19.29 while the `vs` preset needs Visual Studio 2026 | fixed |
| **42** | `tests/README.md`: four suites (there are six), `core` misdescribed, a build directory that does not exist | fixed |
| **43** | `Transaction`'s doc recommends the connection's raw savepoint, which round 2 item 6 showed loses tracked work | fixed |
| **44** | README examples use members the structs shown do not declare, and a collation alias nothing maps | fixed |
| **45** | Stale names and claims: "Migrator", `Differ`, `schema_error` for a failed migration, "two aliases", `count_distinct` optional, a tab in `manage.h` | fixed |
| **46** | `examples/hbw` predates the unique-index naming change and is not compiled by CI | fixed |
| **47** | The locale fix for MySQL-family `AVG` (plan 08 item 10) has no regression test | fixed |

---

## Notes

**Items 1, 2, 3 and 21 are one fix.** Nothing but `commit()` ever asks the
server whether the transaction is still there, and on the MySQL family nothing
can answer except after 1205 or 1213. Both client libraries carry the answer on
every OK packet: libmysqlclient in `MYSQL::server_status`, MariaDB Connector/C
through `mariadb_get_infov(MARIADB_CONNECTION_SERVER_STATUS)`. The driver is
compiled once per flavour already, so one `#if` reads it on both.

**Items 9 and 10 are one fix.** A recreate is two operations, not one: its drop
belongs in the teardown phase and its create in the build-up phase, or the sort
cannot place the drop before the column it depends on.

---

## Outcome

All 47 items are closed: 46 fixed, and item 37 documented and pinned by a test
rather than changed (see DESIGN.md, "An UPDATE that changes nothing moves
`on_update_now` only on SQLite"). Every fix carries a regression test that was
seen failing without it, bar that one.

Behaviour a caller can notice:

- **Transactions the server ended are refused.** After a deadlock, a
  lock-wait timeout, a trigger's `RAISE(ROLLBACK)` or DDL's implicit commit,
  `save_changes()`, `save_within()` and `commit()` raise instead of carrying
  on. `Connection::transaction_loss()` says which it was, and the pool resets a
  connection returned with a transaction open.
- **`validate()` refuses more:** tables differing only in case,
  `fixed_length()` past 255, enumeration values the servers call equal or that
  hold a NUL, and SQLite trigger-name collisions. BINARY and VARBINARY indexes
  stop being refused.
- **The MySQL-family migration history key becomes `VARBINARY(760)`.** An
  existing `VARCHAR(190)` key is converted by a one-time `ALTER TABLE` on the
  next `migrate()` run by a user with the ALTER privilege. A user without it
  keeps the old key and migrates as before (as first shipped, the conversion
  refused that user outright; the upgrade tests caught it).
- **`Query` and `from<T>()` refuse a temporary `Model`** at compile time.

**Found while fixing: `sch_mysql` and `sch_mariadb` could share a binary.**
Both client import libraries export the same `mysql_*` symbols, so a target
linking both archives bound every call to whichever library the linker read
first -- one of the two drivers then talked to a client it was not built
against. It is refused twice now: in CMake through the exported
`COMPATIBLE_INTERFACE_STRING SCHEMATA_MYSQL_FAMILY_CLIENT`, and at link time
through a symbol both archives define. The tests split into `sch_tests` and
`sch_tests_mariadb`, each checking at run time that the client it loaded is the
one it was built for; the CLI links one of the two, serves both schemes, and
delay-loads the client.

Item 46: `examples/hbw` was regenerated from the live schemas with the current
scaffolder -- only unique constraints changed, now named indexes -- and both
portability edits were reapplied. CI builds it and runs `hbw_check`.

Item 47: `an_average_reads_the_same_under_a_comma_decimal_locale` runs on all
three engines, and skips where no comma-decimal locale is installed.

**Item 27's test raced nothing on macOS, and failed once.** CI's sqlite suite
took 182 s on macOS against under a second on Linux: the harness launched
children with `std::system`, which serialises on macOS, so the eight
processes ran one after another. The parent then waited out its 60 s
readiness deadline each round, and a child whose own 60 s deadline began a few
milliseconds earlier could give up just before the starting signal -- which is
what failed a docs-only commit. `run_child` now uses `posix_spawnp` and a wait
on that one pid (checked on Linux: eight 1 s children in 1008 ms), each child
waits longer than the parent, and a round the children were not all ready for
fails the test rather than passing it.
