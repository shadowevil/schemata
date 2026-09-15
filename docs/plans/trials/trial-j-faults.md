# Trial J (round 4) -- transaction bookkeeping under faults, and ledger soaks

(Saved by the coordinator from the trial agent's final message; the agent's environment refused the file write. Every program and captured `out_*.txt` is beside this file.)

## What was attacked and why

- **Round 3's fixes (items 1-8, 14, 15, 21, 33, 34):** loss recording and the server-status read; refusals by `save_changes`, `save_within` and `commit`; tracker staging, savepoints and `rollback_to`, `forget`, `clear`, reused objects; the generation token; the pool's reset on return.
- **Shapes the regression tests don't use:** CALL, statements that end the transaction and open another, errors other than 1213/1205, pooled session state.
- **Faults:** KILL QUERY, KILL CONNECTION, deadlock and lock-wait timeout at every statement position and during COMMIT, in 4 caller shapes; `wait_timeout` expiry; SQLite TerminateProcess mid-transaction and mid-COMMIT on WAL; SQLITE_BUSY at BEGIN, at a statement and at COMMIT.
- **Soaks:** a ledger soak per engine with pooled threads and injected faults, checked against an independent ledger.

## Environment

Windows 11, Visual Studio 18 2026, x64 Debug, C++20. Built against the installed package `round4\stage`, public headers only; repository HEAD aa755b9. Every program built twice: `_my` (core + sqlite + mysql) and `_ma` (core + sqlite + mariadb). MySQL 8.4.8 on 3306 (TLS, log_bin=1); MariaDB 12.3.3 on 3307 (`innodb_snapshot_isolation=ON`, log_bin=0).

| Program | What it covers |
|---|---|
| `common.h`, `model.h` | Shared harness and the Author/Book/Item model |
| `proxy.h` | In-process TCP proxy that can drop or hold the n-th server response (works over TLS) |
| `j01_status.cpp` | Server-status cases: START TRANSACTION, CALL, handler ROLLBACK, 1020, KILL QUERY; SQLite engine rollbacks |
| `j02_commit.cpp` | Faults around COMMIT (C1-C5) x `save_changes` / Scope / `transaction()` |
| `j03_matrix.cpp` | Fault x position x shape matrix with an oracle |
| `j04_idle_pool.cpp` | `wait_timeout` and pool cases |
| `j05_tracker_fuzz.cpp` | Differential fuzz of the tracker |
| `j06_sqlite_faults.cpp` | Process kills and BUSY |
| `j07_repros.cpp` | Minimal repros |
| `j08_soak.cpp` | Ledger soak |
| `j09_shapes.cpp` | Remaining shapes |

**Verification status.** Every finding has a program with captured output, and every cause was read at the cited file:line (stage headers identical to the repository). All findings confirmed both by run and statically.

## Summary

Five findings. J1 and J2 (tier 1): the transaction state goes wrong and a normal retry duplicates or loses rows. J3 (tier 3): retry loops on MariaDB get blocked. J4 and J5 (tier 2): silent wrong results.

Holding up under faults: the matrix of 87 cases per server stayed consistent through three full runs, every fault landing in the last; the tracker fuzz found nothing; SQLite survived 500 process kills with no damage; the SQLite and MariaDB 330 s soaks held; the MySQL 330 s soak diverged once, through J1.

| # | Finding | Tier | Engines |
|---|---|---|---|
| J1 | A COMMIT whose reply is lost is treated as rolled back; committed work is re-pended and the retry duplicates it | 1 | mysql, mariadb |
| J2 | A statement that ends the transaction and opens another is not seen | 1 | mysql, mariadb |
| J3 | A whole-transaction rollback by any code but 1213/1205 is reported as possibly committed; the retry loop is blocked | 3 | mariadb (1020); both (handler ROLLBACK) |
| J4 | `from_sql()` over a CALL returns no rows, silently | 2 | mysql, mariadb |
| J5 | The pool rolls back a borrower's autocommitted writes after an earlier borrower left autocommit=0 | 2 | mysql, mariadb |

---

## J1. A COMMIT whose reply is lost is treated as rolled back; the committed work is re-pended and the retry duplicates it

**Tier 1.** MySQL, MariaDB.

**Repro.** `j02_commit.cpp` cases C1 (the proxy drops the OK packet after the server ran COMMIT) and C2 (KILL CONNECTION after COMMIT ran). Diverges in all three modes (`save_changes`, Scope `commit`, `transaction()`) on both servers: 6 of 15 cases (`out_j02_mysql.txt`, `out_j02_mariadb.txt`).
```
THREW connection_error 2013: schemata: executing 'COMMIT': Lost connection to MySQL server during query (mysql 2013)
proxy fired=true loss=none in_transaction=false a1.id=0 a2.id=0 b1.id=0 tracked=4 staged=false
database: authors=(1,seed)(2,a1)(3,a2) books=(1,1,b1) items=(1,42,slow)
retry (fresh Context): save_changes()=3 -> authors=(1,seed)(2,a1)(3,a2)(4,a1)(5,a2) books=(1,1,b1)(2,1,b1)
VERDICT: DIVERGED (authors=5 expect 3, books=2 expect 1)
```

**In the soak.** `out_j08_soak_mysql.txt`: 558 commits failed with 2013 after the server committed them, found and adopted by uid lookup. In one, the lookup ran before the server finished committing; the retry duplicated `t1-e4274` and `t1-e4275` -- LEDGER DIVERGED. Following the library's own state instead (`--follow-library`, 90 s, 108 kills aimed at COMMIT): MySQL 2 duplicated accounts and 15 duplicated entries (`out_j08_follow_mysql.txt`); MariaDB 3 and 20 (`out_j08_follow_mariadb.txt`).

**Observed.** The failure reports `loss=none`, keys are cleared to 0, the entities go back to pending, and the retry writes them again.

**Expected.** The outcome reported as unknown (`outcome_unknown`), staging kept until the caller resolves it. C3 and C5 (COMMIT never reached the server) show both outcomes happen, so the library cannot pick one.

**Cause.** `src/driver/driver.cpp:105-107` clears the count, then sends COMMIT; on the throw, `:116` asks `server_in_transaction()`. On a dead connection `DO 0` fails, so `src/drivers/mysql/mysql_driver.cpp:828-836` returns nullopt, and `driver.cpp:108-123` rethrows without setting `loss_`. `include/schemata/context/context.h:353-359` then calls `resolve_without_commit()`, and `:388-394` runs `rollback_within()` because the loss is not `outcome_unknown`. `src/query/tracker.cpp:420-430` withdraws the keys (`undo_written_keys`). The doc at `include/schemata/driver/driver.h:233-236` promises "a failed commit always means nothing happened".

**Fix.** When COMMIT fails with a connection error, or the status cannot be read afterwards, set `outcome_unknown`; do not withdraw keys or re-pend work; leave the staging for `commit_within()` / `rollback_within()` and raise a distinct "outcome unknown" error. Correct the doc.

## J2. A statement that ends the transaction and opens another is not seen

**Tier 1.** MySQL, MariaDB.

**Repro.** `j01_status.cpp` (`out_j01_mysql.txt`, `out_j01_mariadb.txt`).

S1, `CALL p_commit_restart()` (COMMIT; START TRANSACTION) between two saves, then the Scope rolls back:
```
CALL accepted: in_transaction=true loss=none committed so far=(3,s1-before)
after rollback: x.id=0 y.id=0 tracked=2 staged=false loss=none committed=(3,s1-before)
retry save_changes()=2 committed=(3,s1-before)(5,s1-before)(6,s1-after)
```
The committed row was re-pended and duplicated.

S2, `CALL p_rollback_restart()` then commit:
```
commit returned normally
x.id=7 y.id=8 tracked=2 committed=(8,s2-after)
```
Row 7 was lost, while x keeps id 7 and is treated as saved.

S0, MariaDB only: `execute_sql("START TRANSACTION")` inside a Scope is accepted; it implicitly commits (1,s0), and the retry adds (2,s0). MySQL refuses to prepare it (1295).

**Observed.** No error; the loss stays `none`.

**Expected.** `context.h:202-207`: a statement that ends the transaction raises `query_error`.

**Cause.** `driver.cpp:203-223` (`after_statement`) only notices when the server status flag says "not in a transaction"; after COMMIT; START TRANSACTION the flag is set again. `mysql_driver.cpp:631-634` and `:825-843` read only that flag.

**Fix.** Refuse START TRANSACTION, BEGIN, XA and CALL through `execute_sql` / `from_sql` inside a transaction; or compare a server transaction id before and after.

## J3. A whole-transaction rollback by any code but 1213/1205 is reported as possibly committed, and the retry loop is blocked

**Tier 3.** MariaDB (1020); both servers (handler ROLLBACK).

**Repro.** `j07_repros.cpp` R1 on MariaDB (`out_j07.txt`). The documented `transaction()` retry loop, a save before a read-modify-write that another session races:
```
attempt 1: query_error 1020 -> retrying. loss=outcome_unknown staged=true audit.id=1
attempt 2: query_build_error (not retryable by the loop): schemata: this tracker still holds work staged inside a transaction that has since ended...
database: authors=<none> items=(1,15,balance)
```
Also `j01` S4 (EXIT HANDLER ROLLBACK; RESIGNAL 1062, both servers) and S5. The message claims "a DDL statement commits implicitly... may already be committed", but nothing was committed. S5b (no earlier save) recovers on attempt 2.

**Cause.** `mysql_driver.cpp:138-142` treats only 1213 and 1205 as rollbacks; its comment at `:134-137` assumes any other transaction-ending error is DDL. `driver.cpp:243-246` sets `outcome_unknown` with the DDL message; `context.h:388-394` leaves the staging unresolved; `tracker.cpp:437-456` refuses the next save.

**Fix.** Add 1020 to the rollback codes; classify by statement kind (a failing DML statement ending the transaction means rolled back; only DDL or CALL means unknown); keep the DDL wording for DDL only.

## J4. `from_sql()` over a CALL returns no rows, silently

**Tier 2.** MySQL, MariaDB.

**Repro.** `j07_repros.cpp` R2 (`out_j07.txt`), both servers; also `j09` F1 and `j01` S3.
```
SELECT through from_sql -> 2 rows
CALL through from_sql -> 0 rows
CALL through rows_from_sql THREW query_build_error: schemata: 2 column(s) were asked for but the statement returns 0
```

**Cause.** Result metadata is read only at prepare (`mysql_driver.cpp:290-309`); for CALL it is absent there, so `step()` returns false at `:394-397` and `execute_once` ends at `:576-578` without storing the result. `from_sql` (`include/schemata/query/query.h:584-593`) has no check; `rows_from_sql` gives a misleading message (`query.h:619-623`).

**Fix.** Re-read metadata after execute when `mysql_stmt_field_count() > 0` and drain `mysql_stmt_next_result`; or refuse CALL with a clear error.

## J5. The pool rolls back a borrower's autocommitted writes after an earlier borrower left autocommit=0

**Tier 2.** MySQL, MariaDB.

**Repro.** `j04_idle_pool.cpp` P5 (`out_j04.txt`), both servers.
```
second borrower: execute_sql affected=1 Query::update affected=1 in_transaction=false
after it returned, other connection sees items=(1,0,p5)
third borrower: @@autocommit=0
```
The update is gone, and the session setting leaks on to the next borrower.

**Cause.** On release, `src/context/pool.cpp:114-117` only calls `reset_transaction()`; `driver.cpp:152-163` then rolls back because the server reports a transaction open, and that transaction holds the second borrower's reported-successful writes. No session reset anywhere in `src/`, contradicting "never inherits" at `include/schemata/context/pool.h:89-95`.

**Fix.** `mysql_reset_connection` on release, or at least `SET autocommit=1`; document what gets reset.

---

## What held

**`j03` matrix** (4 shapes x LWT/KQ/KC/DL at positions 0-5 = 87 cases per server): 0 divergences in 3 full runs per server. Final run with the timer fallback, every fault landed on both servers: LWT 20 x 1205; KQ 20 x 1317 plus 4 at k=0 with no query to kill; KC 24 x 2013; DL 19 x 1213 reported `rolled_back`; 63 cases retried to the exact oracle.

**`j02` COMMIT faults other than J1.** C3 (KILL CONNECTION while COMMIT is held: server rolled back, retry exact), C4 (KILL QUERY during COMMIT: commit completed and reported done), C5 (connection drops with COMMIT unsent): consistent in every mode on both servers.

**Refusals, savepoints and the tracker.** No false refusals: F1 (CALL inside a Scope); every soak had 0 staged-left-unresolved, 0 phantom-pending, 0 stuck units. SQLite engine rollbacks detected (Q1 ON CONFLICT ROLLBACK, Q2 SQLITE_FULL). `j05` tracker fuzz: 0 of 1500 seeds diverging on SQLite, 0 of 400 on MySQL, 0 of 400 on MariaDB. F2 (forget and re-add across a savepoint), F3 (reused-object guard, then forget/track/rollback), F4 (`clear()` then rollback, documented) correct.

**Generation token and pool.** The generation token stops staging carried across two leases (P6). The pool resets a raw transaction on return (P4, P7), including the soaks' abandoned raw begins (130 SQLite, 166 MySQL, 163 MariaDB). `wait_timeout` (P1-P3): the idle Context fails cleanly; a commit in a Scope fails with nothing committed; the pool replaces dead idle connections.

**SQLite process kills and BUSY.** 200 kills in the first run, 300 in the second (116 mid-transaction, 89 at COMMIT, 94 after COMMIT). After every kill `integrity_check` ok, `foreign_key_check` empty, 0 partial batches, 767 batches committed. The survivor ran 4057 transactions; all 8114 rows exact. BUSY B1-B4b: BEGIN, a statement, and COMMIT in rollback-journal mode each fail cleanly and retry exactly with a short timeout, and succeed with a long one.

**Soaks (330 s each).**

| Engine | Threads | Units | Rate | Faults / errors | Verdict |
|---|---|---|---|---|---|
| SQLite | 4 | 20,732 | 62.2/s | BUSY 2145, engine rollbacks 1919 | ledger held |
| MariaDB | 6 | 26,433 | 79.3/s | KILL QUERY 363, KILL CONNECTION 627, 1213 x121, in-doubt adopted 443 | ledger held |
| MySQL | 6 | 27,097 | 81.2/s | KILL QUERY 379, KILL CONNECTION 607, 1213 x150 | diverged once, through J1 |

The 1134 per-unit divergences in the MySQL output are the same two duplicated rows reported again on each later check.

## Coverage notes and what was not reached

- **j03 fault landing.** In the first two runs `information_schema.innodb_trx` often never showed LOCK WAIT for a blocked victim; those faults missed (20 on MySQL, 40 on MariaDB) and fell through to a 1205 at 20 s. A 1.5 s timer fallback fixed it; the final runs landed every fault.
- **Not reached:** KILL QUERY landing on ROLLBACK TO SAVEPOINT; `innodb_rollback_on_timeout=1` (needs a server restart); SQLite IOERR and NOMEM; a kill proven to land inside the WAL write.
- **Avoided on purpose:** FTWRL and binlog group-commit delay (global/shared settings); a trigger SLEEP plus the proxy used instead.
- **Unexplained, not filed:** one j06 child got plain SQLITE_BUSY (extended code 5) on its first BEGIN IMMEDIATE despite a 10 s busy timeout. No effect on data; cause not traced.
- **Seen in passing, not filed:** removing and adding the same explicit key in one save fails, apparently because inserts run before deletes. Not confirmed at file:line.

## Clean-up

Checked after every program had exited: `SHOW DATABASES LIKE 'schemata%'` 0 rows on 3306 and 3307; `SELECT user FROM mysql.user WHERE user LIKE 'schemata%'` 0 rows on 3306. No server users created, no GLOBAL variable changed, nothing in `hbw_*` touched. Every KILL targeted an id from `SELECT CONNECTION_ID()` on that program's own connection. Each scratch database was dropped by exact name after re-checking its prefix. SQLite files stay under `J\data`.

---

## Findings, one line each

```
J1 | 1 | mysql, mariadb | A COMMIT whose reply is lost is treated as rolled back; the tracker re-pends committed work and the retry duplicates it
J2 | 1 | mysql, mariadb | A statement that ends the transaction and opens another is not seen (CALL; START TRANSACTION via execute_sql on MariaDB)
J3 | 3 | mariadb (1020); both (handler ROLLBACK) | A whole-transaction rollback by any code but 1213/1205 is reported as possibly committed; the retry loop is blocked
J4 | 2 | mysql, mariadb | from_sql() over a CALL returns no rows, silently
J5 | 2 | mysql, mariadb | The pool rolls back a borrower's autocommitted writes after an earlier borrower left autocommit=0
```
