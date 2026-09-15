# Trial G -- transactions, the change tracker, and Context

Round 3. An adversarial trial against the **installed package**, aimed at what
round 2 changed in this area, on the principle that new code is the least
tested code: transaction state moved onto `driver::Connection` (items 2, 3,
21), the `save_within()` generation token (5), `enter()` keeping the original
snapshot (4), savepoint marks (6, 29), stale foreign keys after rollback (7),
key columns counting as work (9), and `Context` refusing a temporary `Model`
(15).

15 test programs (`t01`-`t15`), each built twice (against libmysql 8.4 and
against MariaDB Connector/C 12.3), plus `x_tempmodel` (nine compile cases for
item 15) and `p_status` (a raw client-API probe used only to check a proposed
fix, not a repro). Debug/x64, MSVC 19.51.36257, CMake 4.3.0-rc1, "Visual
Studio 18 2026" generator. SQLite 3.53.4 (vendored), MySQL 8.4.8, MariaDB
12.3.3; both servers at the default `innodb_rollback_on_timeout=0`. Sources
and captured output are in the sandbox
`scratchpad/round3/g` (`tNN_*.cpp`, `out_tNN.txt`).

**Verification status.** All fourteen findings are **confirmed statically
against the source**, with file:line references in place. One observation
inside G10 (an unrelated object at the reused address being overwritten) is
on the run's word, because address reuse is up to the heap; the mechanism
behind it is confirmed.

**Summary.** Round 2's transaction work holds wherever the connection's count
and the server agree, and wherever the change tracker is used in the shapes
its tests use. It breaks in three places. (1) The count drifts from the
server in cases the fix did not model, and nothing but `commit()` ever asks
the server: a lock-wait timeout is treated as a rollback when it is not (G1),
a real server-side rollback is not seen by `save_changes()` (G2), and DDL
through the Context's own raw-SQL forwarder still commits silently (G3). (2)
The tracker's staging records an entity only the *first* time a transaction
touches it, which loses later work on savepoint rollback (G5) and on
whole-transaction rollback (G6). (3) Item 4's "keep the first snapshot" is
blind to an object that now holds a different row, so `remove()` deletes the
row it held before (G7). Eight findings are tier 1.

---

## G1. A lock-wait timeout is treated as a rollback; the open transaction is abandoned and the next `begin()` commits it

**Duplicate rows. MySQL, MariaDB. No MySQL-family misuse needed. SQLite n/a.**

Round 2 records 1205 alongside 1213 as "ended the transaction". With the
default `innodb_rollback_on_timeout=0`, 1205 rolls back only the *statement*;
the transaction stays open with every earlier statement applied. Because the
driver now reports the transaction lost, `Connection::rollback()` sends no
`ROLLBACK`, the tracker puts the work back as pending, and the orphaned
transaction is committed implicitly by the next `START TRANSACTION`.

Plain `save_changes()`, no Scope: the insert lands, the following UPDATE
waits on a row another session holds (`t01_lockwait.cpp` L1):

```
  server 8.4.8 innodb_rollback_on_timeout=0
--- L1 plain save_changes() (no Scope): insert lands, then an UPDATE times out ---
  save_changes THREW: schemata: executing statement: Lock wait timeout exceeded; try restarting transaction (mysql 1205)
  after failure: a.in_transaction()=false p.id=0 tracked=2
  innodb_trx for A (seen from B): [thread 807 RUNNING rows_modified=1]
  committed authors (fresh conn): <none>
  retry save_changes() ...
  retry save=2 p.id=2
  committed authors (fresh conn): (1,P)(2,P)
```

The server still shows A's transaction running with one row modified after
Schemata has declared it gone. The retry's `START TRANSACTION` commits the
first `P`, then inserts it again.

The retry-loop shape, `transaction()` re-run after the timeout (L2):

```
  attempt 1 THREW: schemata: executing statement: Lock wait timeout exceeded; try restarting transaction (mysql 1205)
    in_transaction=false q.id=0 trx=[thread 807 RUNNING rows_modified=1]
  attempt 2 committed, q.id=4
  committed authors (fresh conn): (3,Q)(4,Q)
```

A caller that catches 1205 inside the Scope and retries the statement, which
is valid on this server setting, is refused at commit with a message that is
false, and the work is committed later anyway by an unrelated save (L3):

```
  statement retry save=1
  in-txn authors seen by A: (5,R)
  scope THREW: schemata: the transaction this commit belongs to is no longer open on the server. ...
      so the work inside it did not survive and committing now would report success for nothing.
      Treat it as rolled back and retry it.
  in_transaction=false r.id=0 trx=[thread 807 RUNNING rows_modified=2]
  committed authors (fresh conn): <none>  items: (1,9,seed)
  now an unrelated save_changes() on A ...
  save=3
  committed authors (fresh conn): (5,R)(6,R)  items: (1,30,seed)(2,0,other)
```

MariaDB 12.3.3 is identical line for line (`innodb_rollback_on_timeout=0`,
thread 813).

**Confirmed in source.** `ends_the_transaction()`
(`src/drivers/mysql/mysql_driver.cpp:126-130`) returns true for 1205
unconditionally, although its own comment at `:118-121` says a lock-wait
timeout ends the transaction only "wherever innodb_rollback_on_timeout is
set". Both statement paths set the flag from it (`:274-278`, `:677-679`), and
`server_in_transaction()` then answers `false` (`:744-746`).
`Connection::rollback()` (`src/driver/driver.cpp:63-77`) clears the count and
returns at `:73-75` without calling `do_rollback()`. `Connection::commit()`
(`:45-53`) clears the count and throws without sending anything, so nothing
ever closes the server transaction. `ChangeTracker::save_changes()`
(`src/query/tracker.cpp:321-331`) reaches that same skipped rollback.
`do_begin()` (`mysql_driver.cpp:727-730`) sends `START TRANSACTION`, which the
server treats as an implicit COMMIT of the orphan.

`p_status.cpp` reads `SERVER_STATUS_IN_TRANS` directly from both client
libraries and shows the transaction still open after 1205, closed after
1213:

```
  A   UPDATE t SET v = 2 WHERE id = 1               err=1205 IN_TRANS=1
  A   DO 0                                          err=0    IN_TRANS=1
  A   UPDATE t SET v = v + 1 WHERE id = 2           err=1213 IN_TRANS=1
  A   DO 0                                          err=0    IN_TRANS=0
```

(The flag after an error packet is stale, since an ERR packet carries no
status. The next OK packet is authoritative.)

**Fix.** Take 1205 out of `ends_the_transaction()`, or read
`@@innodb_rollback_on_timeout` once at connect. Better, answer
`server_in_transaction()` from the status flag (see G3), with one no-op round
trip after 1205/1213. Independently, on the MySQL family `rollback()` should
always send `ROLLBACK` when the count says open: with nothing open the server
treats it as a harmless no-op, and it is the only thing that can close an
orphan like this one.

---

## G2. When the server ends the transaction itself, `save_changes()` keeps joining it and each statement autocommits

**Duplicate rows, silent loss, and a write to the wrong row. All three.**

`in_transaction()` is the count alone. After the engine rolls the transaction
back (SQLite `RAISE(ROLLBACK)` from a trigger, InnoDB choosing this session
as a deadlock victim), `Context::save_changes()` still routes to
`save_within()`. Each later statement then commits on its own, is staged as
belonging to the transaction, and is put back to pending when `commit()`
refuses and tells the caller to retry.

The batch-import shape, which skips a row the database refuses and carries
on (`t02_engine_rollback.cpp` R1, SQLite, trigger `RAISE(ROLLBACK)` on one
name):

```
  saved a1 id=1  (in_transaction=true)
  skipped bad: schemata: step: audit refused this author (sqlite 1811)
  saved a3 id=1  (in_transaction=true)
  saved a4 id=2  (in_transaction=true)
  committed so far (other connection): (1,a3)(2,a4)
  scope.commit() THREW: schemata: the transaction this commit belongs to is no longer open on the server. ...
      Treat it as rolled back and retry it.
  committed: (1,a3)(2,a4)  ids: a1=0 a3=0 a4=0
  retrying as the message says ...
  retry save=3
  committed after retry: (1,a3)(2,a4)(3,a1)(4,a3)(5,a4)
```

`a3` and `a4` were committed the moment they were saved and are written twice.
Note `a1` and `a3` both held id 1 while tracked.

If the skip handler takes a `Context::savepoint()` (R2), SQLite's `SAVEPOINT`
quietly starts a fresh transaction. `require_transaction()` passes on the
count, `commit()` then succeeds, and `a1`, whose row went with the engine
rollback, is baselined as saved while holding another row's id:

```
  ctx.savepoint("after_bad") accepted
  saved a3 id=6  (in_transaction=true)
  saved a4 id=7  (in_transaction=true)
  scope.commit() returned normally
  committed: (6,a3)(7,a4)  ids: a1=6 a3=6 a4=7
  retry save=0
  edit a1 (id=6) and save=1 -> committed: (6,a1-edited)(7,a4)
```

`a1` is lost with no error, and editing it afterwards overwrote `a3`'s row.

MySQL/MariaDB, same batch shape, with this session made the deadlock victim
(the other session had modified 59 rows, D2):

```
    A victim=true : schemata: executing statement: Deadlock found when trying to get lock; try restarting transaction (mysql 1213)
  row b1 skipped after: schemata: executing statement: Deadlock found when trying to get lock;
  row b2 saved id=4
  row b3 saved id=5
  committed so far: (4,b2)(5,b3)
  scope.commit() THREW: schemata: the transaction this commit belongs to is no longer open on the server. ...
  committed: (4,b2)(5,b3)  tracked=3 ids b1=0 b2=0 b3=0
  retry save=3
  committed after retry: (4,b2)(5,b3)(6,b1)(7,b2)(8,b3)
```

Identical on MariaDB. When the deadlock propagates out of `transaction()`
instead, the handling is correct (see "What held").

**Confirmed in source.** `Connection::in_transaction()`
(`include/schemata/driver/driver.h:150`) returns the count.
`server_in_transaction()` is `protected` (`:235`), so neither the tracker nor
`Context` can consult it. Its only callers are `commit()` and `rollback()` in
`src/driver/driver.cpp:45` and `:73`. `Context::save_changes()`
(`context.h:254-257`) and `ChangeTracker::save_within()`
(`src/query/tracker.cpp:360-366`) test the count only, and so does
`Context::require_transaction()` (`context.h:436-446`), which is the whole of
item 29's refusal. The message at `driver.cpp:47-52` asserts "the work inside
it did not survive", which is false for everything written after the drift.

**Fix.** Make the public `in_transaction()` consult `server_in_transaction()`
(it is free on SQLite and, with G3's fix, on the MySQL family). When the
count says open and the server says closed, `save_within()`, `savepoint()`
and `release_savepoint()`/`rollback_to()` should raise "the transaction ended
underneath you" before issuing anything. Better still, check after every
statement on a connection whose count is open, so the first statement that
runs outside the caller's transaction is the one that raises.

---

## G3. DDL through `Context::execute_sql()` inside a Scope still commits implicitly, and the retry duplicates

**Duplicate rows. MySQL, MariaDB. SQLite correct.**

Item 2 refused `ensure_schema()` and `migrate()` inside a transaction. It did
not cover the Context's own raw forwarder, whose doc says it runs "inside
whatever transaction it is in" (`t03_ddl_execsql.cpp`):

```
--- X1: CREATE INDEX IX_scratch_v ON items (v) ---
  in-txn DDL accepted; committed view now: (1,A)
  attempt 1 THREW: later step failed  a.id=0 in_transaction=false
  attempt 2 committed a.id=2
  committed: (1,A)(2,A)
--- X2: TRUNCATE TABLE items ---
  in-txn DDL accepted; committed view now: (3,A)
  attempt 1 THREW: later step failed  a.id=0 in_transaction=false
  attempt 2 committed a.id=4
  committed: (3,A)(4,A)
```

Identical on MariaDB. SQLite X1 commits `(1,A)` once, because SQLite DDL is
transactional. `CREATE TEMPORARY TABLE` (X3) does not implicitly commit and is
correct on both servers.

**Confirmed in source.** `Context::execute_sql()` (`context.h:199-202`)
forwards with no DDL awareness. The refusal lives only in
`refuse_inside_a_transaction()` in `src/schema/manage.cpp` (check at `:266`)
and its twin in `migrate.cpp:592`. The MySQL driver cannot see the implicit
commit: `server_in_transaction()` returns `nullopt` unless 1205/1213 was seen
(`mysql_driver.cpp:744-746`).

The documentation says otherwise. `driver.h:230-233` says "Both engines can
answer -- `sqlite3_get_autocommit`, and the MySQL client's
`SERVER_STATUS_IN_TRANS` -- ... so asking costs no round trip". The comment
at `mysql_driver.cpp:757-759` points at a function `note_transaction_ended_by`
that does not exist. The reason efb7aff's message gives for not reading the
flag ("MariaDB Connector/C does not" expose it) does not hold for the
installed Connector/C 12.3: `mariadb_get_infov()` with
`MARIADB_CONNECTION_SERVER_STATUS` is declared at
`include/mysql/mysql.h:299` and `:573`, and libmysqlclient has
`MYSQL::server_status` (`include/mysql.h:317`). The driver is already
compiled once per flavour (`src/CMakeLists.txt:157`, `:181`). `p_status.cpp`
reads the flag through both and sees the implicit commit on the DDL's own OK
packet:

```
  A   START TRANSACTION                             err=0    IN_TRANS=1
  A   INSERT INTO t VALUES (4,0)                    err=0    IN_TRANS=1
  A   CREATE INDEX ix_v ON t (v)                    err=0    IN_TRANS=0
```

**Fix.** Implement `server_in_transaction()` from the status flag, with one
`#if SCHEMATA_FLAVOUR_MARIADB` branch. With G2's per-statement check, the DDL
statement itself then raises "this statement committed your transaction",
before the caller's rollback can re-pend committed work. Correct the two
comments.

---

## G4. Catching a failed multi-entity save inside a Scope and carrying on writes the parent twice

**Duplicate rows. All three.**

`save_within()` that fails partway leaves the statements before the failure
applied inside the caller's still-open transaction, but puts every entity
back to pending with its key withdrawn. Forget the offending child, save
again, commit, and the parent is inserted twice (`t15_partial_save.cpp` P1):

```
--- P1 in a Scope: new author + book with a bad reference; skip the book, carry on ---
  save THREW (caught): schemata: step: FOREIGN KEY constraint failed (sqlite 787)
  p.id=0 tracked=1  in-txn authors: (1,P)
  save again = 1 p.id=2  in-txn authors: (1,P)(2,P)
  committed: (1,P)(2,P)
```

MySQL and MariaDB are identical (1452). Wrapping the attempt in a
`Context::savepoint()` and rolling back to it (P2) is correct on all three:
`committed: (3,Q)` / `(4,Q)`.

**Confirmed in source.** `save_within()`'s catch
(`src/query/tracker.cpp:393-401`) undoes the written keys and rethrows
without rebaselining. Its doc (`tracker.h:138-140`) assumes "the caller's
rollback" follows. `Context::save_changes()`'s doc (`context.h:226-232`) says
nothing of the kind, and round 2's test for this path
(`tests/context_roundtrip.h:299-320`) only ever lets the Scope roll back.
Statement-level failure does not end the transaction on any of the three
engines, so the earlier INSERT survives.

**Fix.** Inside a caller's transaction, make each `save_within()` atomic on
its own: `SAVEPOINT` before `apply_all`, `ROLLBACK TO` on failure, `RELEASE`
on success. All three engines support savepoints inside a transaction. This
also keeps G5's marks consistent.

---

## G5. `rollback_to()` does not restore an entity staged before the savepoint and saved again after it

**Silent lost update / lost delete. All three. Item 6's fix is incomplete.**

`save_within()` records an entity only the first time a transaction touches
it. A savepoint mark is a count of those records. Work saved after the
savepoint on an entity already recorded before it is never marked, so
`rollback_to()` takes the rows back and leaves the tracker baselined at the
undone values (`t04_savepoint_restage.cpp`):

```
--- S1 update before the savepoint, update after it, rollback_to, commit ---
  save#1 (v=2) = 1
  save#2 (v=3) = 1
  in txn: (1,3,orig)
  after rollback_to: (1,2,orig)  entity v=3
  committed: (1,2,orig)  entity v=3
  save_changes() afterwards = 0
--- S2 insert before the savepoint, remove after it, rollback_to, commit ---
  delete save = 1
  after rollback_to: (1,X)
  committed: (1,X)  tracked=1  save_changes()=0
--- S3 insert before, rename after, rollback_to, commit ---
  rename save = 1
  committed: (1,X)(2,Y)  entity name=Y-renamed  save_changes()=0
```

Identical on MySQL and MariaDB. The tested shape, an entity first touched
after the savepoint (S4), is correct: `save_changes()=1`, `(3,Z)` / `(4,Z)`.

**Confirmed in source.** `save_within()` (`src/query/tracker.cpp:376-389`)
skips any entity `already` present anywhere in `staged_->entries`.
`stage_mark()` (`:415-420`) is just the sizes. `rollback_within_to()`
(`:443-455`) restores only entries at indices past the mark, and an entity
whose one record sits before the mark is not among them.
`Context::rollback_to()` (`context.h:279-289`) relies on that.

**Fix.** Record every save, not only the first: append an `Entry` for each
entity each time. `rollback_within_to()` already walks newest-first so the
oldest record since the mark wins. `rollback_within()` has to walk
newest-first too, so the state at transaction start wins.

---

## G6. Whole-transaction rollback loses a later `remove()` of an entity the transaction already touched

**Silent loss of the retried work. All three.**

The same first-touch-only recording, from the other side. Update then
remove, both saved in one transaction that then fails: on retry the entity is
no longer tracked at all, so neither the update nor the delete is retried
(`t10_rollback_state.cpp` R1). And `rollback_within()` overwrites a
`remove()` registered after a save (R3):

```
--- R1 update saved, then remove() saved, same transaction; it fails; retry ---
  attempt 1 failed: a later step failed
  retry save=0
  attempt committed
  committed: (1,0,one)(2,0,two)(3,0,three)
--- R3 update saved, remove() NOT yet saved, rollback, save ---
  save_changes()=1
  committed: (1,0,one)(2,7,two)(3,0,three)
--- R4 control (round-2 D shape): remove() saved then rollback -> retryable ---
  save_changes()=1
  committed: (1,0,one)(2,7,two)
```

R1's retry reports success with row 1 neither updated nor deleted. R3 applies
the update and never the delete that was the caller's last word. Identical on
MySQL and MariaDB. (Add then remove in one failed transaction, R2, happens to
end right: the entity is dropped and nothing is written.)

**Confirmed in source.** The removed entity's first record has state
`unchanged` (`tracker.cpp:376-389`). The second save's `rebaseline()` drops it
from `entries_` (`:289-291`). `rollback_within()` (`:480-495`) re-adds a
missing entity only when `saved.state == EntityState::removed`, so it is
simply gone. For R3, `rollback_within()` overwrites `it->state` of an entity
still tracked (`:485-486`). `tracker.h:194-195` promises "Entities the caller
has tracked since the save are left alone".

**Fix.** G5's "record every save" gives the latest state as well as the first.
On rollback, restore the *first* snapshot (the row as it was) with the
*latest* intent: an entity removed by a later save comes back as `removed`,
and an entity re-registered since the save keeps its live state.

---

## G7. `enter()` keeps the old snapshot when an object is reused for a different row, and `remove()` deletes the old row

**Silent wrong-row delete; silent lost update. All three. A regression from
item 4.**

Item 4 made re-registration keep the first snapshot so a changed key cannot
retarget a DELETE. That same retention now applies when one object is reused
to hold another row, which is what reassignment and loop locals do
(`t07_enter_snapshot.cpp`):

```
--- E1 one Item variable reused for two rows: touch row 1, then remove row 2 ---
  save (touch row 1) = 1
  slot now holds id=2 note=row2
  save (remove row 2) = 1
  committed: (2,0,row2)(3,0,row3)(4,0,row4)(5,0,row5)(6,0,row6)
--- E2 loop-local optional at the same stack slot ---
  iteration id=3 address=0x7be97aea40
  iteration id=4 address=0x7be97aea40
  committed: (2,0,row2)(4,0,row4)(5,0,row5)(6,0,row6)
--- E3 reload-and-retrack after a bulk update, then set the old value ---
  bulk update affected 1; committed: (2,0,row2)(4,0,row4)(5,50,row5)(6,0,row6)
  set v=0, save_changes() = 0
  committed: (2,0,row2)(4,0,row4)(5,50,row5)(6,0,row6)
```

E1 asked to delete row 2 and deleted row 1. The object is alive throughout,
so this is not the documented lifetime hazard. E2 is the loop shape
`tracker.h:37-44` warns about, now deleting the previous iteration's row
rather than merely sending a stale UPDATE. E3 follows `track()`'s own doc
("call this after materialising a row"), and the change back to 0 is
discarded because the snapshot still says 0. Identical on MySQL and MariaDB.
Item 4's own case holds (E4: key changed 6->1, `remove()` deletes row 6).

**Confirmed in source.** `enter()` (`src/query/tracker.cpp:40-70`)
re-captures only when the table differs or the snapshot is empty (`:57-59`)
and otherwise keeps it (`:61-69`). Before efb7aff it cleared and re-captured
on every re-registration (`git show efb7aff -- src/query/tracker.cpp`: removed
`existing.snapshot.clear(); if (state != EntityState::added) { existing.snapshot = capture(...); }`),
so E1 deleted row 2. `apply_rest()` deletes by `entry.snapshot` (`:268-271`).

**Fix.** The alternative round 2's own plan offered: on re-registration as
`unchanged` or `removed`, compare the live key with the snapshot's key and
**refuse** when they differ. That covers item 4's case and E1/E2 without
guessing which row was meant. With that refusal in place, `track()` can go
back to re-capturing on a key match, which fixes E3 and matches its doc.

---

## G8. The generation token is per connection, so staging from one connection passes as live in another's transaction

**Duplicate rows. All three. Item 5's guard bypassed.**

Every new connection starts its generation at 0. A standalone tracker with
unresolved staging from connection 1's first transaction sees "the same
transaction" in connection 2's first transaction (`t05_generation.cpp`):

```
--- G1 same shape, second transaction on ANOTHER (fresh) connection ---
  c1 gen=1 save_within=1 first.id=2
  committed: (2,first)
  c2 gen=1
  save_within(c2)=1 (guard did not fire)
  after rollback: first.id=0 second.id=0 tracked=2
  save_changes(c2)=2
  committed: (2,first)(3,first)(4,second)
```

MySQL/MariaDB: `(2,first)(4,first)(5,second)`. The same sequence on one
connection is refused as item 5 intends (G0). A pool that has closed and
reopened connections hands out generation 1 again, and a destroyed connection
replaced by a new one does the same.

**Confirmed in source.** `transaction_generation_` is a per-object member
starting at 0 (`driver.h:247`), incremented in `begin()` (`driver.cpp:28`).
`Staged` holds only the number (`tracker.h:254`), and
`require_live_staging()` (`tracker.cpp:342-345`) compares the number, never
the connection.

**Fix.** Draw generations from one process-wide `std::atomic<std::uint64_t>`,
so no two transactions on any two connections ever share a value. That is
one line in `begin()`, and it needs no connection identity, which a pooled
address could not provide anyway.

---

## G9. A finished Scope still resolves the Context's staging, and a second Scope is now legal while it lives

**Duplicate rows / lost rows. All three. Enabled by item 21.**

Item 21 made `begin()` legal after `commit()` while the first Scope is still
alive. `Scope::commit()` and `rollback()` no-op the transaction once finished,
but still resolve the Context's staging, which by then belongs to the second
Scope (`t11_scope_reuse.cpp`):

```
--- C1 s1 committed; s2 open with a save; s1.rollback(); s2.commit() ---
  before: b.id=2 staged=true
  after s1.rollback(): b.id=0 staged=false
  committed: (1,a)(2,b)
  save_changes()=1 -> committed: (1,a)(2,b)(3,b)
--- C2 s1 committed; s2 open with a save; s1.commit() again; s2 rolls back ---
  after s2.rollback(): c.id=4 committed: <none>
  save_changes()=0 -> committed: <none>
```

Identical on all three. Tier 2 rather than 1 only because the trigger is a
resolve call on a Scope that has already finished, which round 2's Trial D
checked and found harmless while no second Scope could exist.

**Confirmed in source.** `Scope::commit()` (`context.h:328-338`) calls
`commit_within()` and clears `savepoints_` after `transaction_.commit()`,
which returns early when finished (`:61-64`). `Scope::rollback()`
(`:340-344`) calls `rollback_within()` unconditionally. `~Scope` (`:325`)
clears `savepoints_` even when finished, so destroying a committed Scope
discards a live Scope's savepoint marks.

**Fix.** Return early from `Scope::commit()` and `rollback()` when
`transaction_.finished()` was already true on entry, and clear `savepoints_`
in `~Scope` only when this Scope's transaction was the one open.

---

## G10. Rollback writes the key back into an entity the caller has `forget()`-ed, including a destroyed one

**Latent use-after-free (tier 2, as item 15). All three.**

`forget()` is documented as "the way to release an entity that is about to go
out of scope". Rollback still reads and writes the key of every entity whose
generated key was staged (`t06_forget_write.cpp`):

```
--- F1 forget() after the save, object still alive, then rollback ---
  saved kept.id=1
  after rollback kept.id=0 (caller set 4242 after forget)
--- F3 as F2, with the debug heap keeping freed blocks (DELAY_FREE) ---
  saved tmp.id=1
  _CrtCheckMemory before rollback = 1
HEAP CORRUPTION DETECTED: on top of Free block at 0x000001856E788D80.
CRT detected that the application wrote to a heap buffer that was freed.
DAMAGED located at 0x000001856E788D80 is 48 bytes long.
  _CrtCheckMemory after rollback = 0
```

F3 reproduces on all three. On the first MySQL run (without DELAY_FREE) the
heap happened to reuse the block for an unrelated live object, and rollback
overwrote it. That observation is on the run's word, since reuse is up to the
heap:

```
  saved tmp.id=2 at 0x24b546e2eb0
  new unrelated Author at 0x24b546e2eb0 (same=true), id=777777
  after rollback victim.id=0
```

**Confirmed in source.** `release()` (`src/query/tracker.cpp:84-90`) erases
only from `entries_`. `staged_->keys` keeps the `WrittenKey` with its raw
`entity` pointer. `undo_written_keys()` (`:173-185`), reached from
`rollback_within()` (`:477`) and `rollback_within_to()` (`:433-436`), calls
`get()` on it (added by item 7, `:179`) and then `set()`. `tracker.h:194-195`
says a forgotten entity is left alone.

**Fix.** Have `release()` also drop the entity's `WrittenKey`s and staged
`Entry`s, and `clear()` drop them all, or undo only keys whose entity is still
in `entries_`.

---

## G11. SQLite: a COMMIT refused as busy leaves the transaction open while the connection believes it closed, wedging every connection on the file

**Blocked, plus silent loss of raw writes. SQLite (rollback-journal mode,
`wal = false`).**

In rollback-journal mode, `COMMIT` returns `SQLITE_BUSY` while a reader holds
a shared lock, "and the transaction remains active". `Connection::commit()`
clears its count first on the stated belief that a refused COMMIT has ended
the transaction (`t08_commit_busy.cpp`):

```
--- B1 reader holds SHARED across the writer's COMMIT ---
  in-txn save=1 a.id=2
  transaction() THREW: schemata: executing 'COMMIT': database is locked (sqlite 5)
  writer.in_transaction()=false a.id=0 tracked=1
  reader released its lock
--- B2 what the writer can do now ---
  ctx.begin() THREW: schemata: executing 'BEGIN IMMEDIATE': cannot start a transaction within a transaction (sqlite 1)
  ctx.save_changes() THREW: schemata: executing 'BEGIN IMMEDIATE': cannot start a transaction within a transaction (sqlite 1)
  ctx.execute_sql(UPDATE) affected=1
--- B3 what every OTHER connection on the file can do now ---
  third: SELECT THREW: schemata: preparing 'SELECT id, name FROM authors ORDER BY id': database is locked (sqlite 5)
  third: write THREW: schemata: executing 'BEGIN IMMEDIATE': database is locked (sqlite 5)
--- B4 writer closed ---
  third: SELECT -> (1,seed)
```

Even after the reader lets go, the writer cannot begin or save, and no API in
Schemata commits or rolls back what it holds. It keeps the pending lock, so
every other connection on the file can neither read nor write. The
`execute_sql` UPDATE reports 1 affected row and is lost when the connection
closes. In a pool, that connection stays in the idle list and the outage
lasts until the pool is torn down.

**Confirmed in source.** `Connection::commit()` (`src/driver/driver.cpp:55-60`)
sets `in_transaction_ = false` before `do_commit()`, with the comment "A
COMMIT the server refuses has ended the transaction just as surely as one it
accepted -- it rolls back rather than leaving it open". That is false for
SQLite's busy COMMIT. `Transaction::commit()` (`context.h:61-67`) sets
`finished_` before calling it, so `~Transaction` never rolls back.
`Scope::commit()` (`:329-335`) then re-pends the work.

**Fix.** In `Connection::commit()`, on failure, ask `server_in_transaction()`.
If the server is still in the transaction, issue `do_rollback()` (which makes
the Scope's `rollback_within()` true) before rethrowing, or restore the count
so the RAII guard rolls back.

---

## G12. The pool returns a connection with a transaction open, and the next borrower silently joins it

**Tier 4 (the trigger is a caller abandoning a raw `begin()`; the outcome is a
save reported and never committed). All three.**

`t09_pool.cpp`, `max_size = 1`:

```
--- P1 a borrower abandons a raw begin() ---
  idle=1 in_use=0
  next borrower: in_transaction()=true
  save_changes()=1 a.id=1 has_staged_work=true
  other connection sees authors: <none>
  third borrower: in_transaction()=true its own view: (1,A)
  third borrower ensure_schema THREW: schemata: ensure_schema() cannot run inside a transaction you opened. ...
  after close_idle, other connection sees authors: <none> items: <none>
```

The third borrower is told about "a transaction you opened" that it never
opened. The same gap passes on G1's orphaned server transaction, where the
count is already false.

**Confirmed in source.** `Lease::release()` (`src/context/pool.cpp:97-126`)
pushes the connection back to `idle` without looking at `in_transaction()`.
`acquire()` (`:186-198`) validates only `is_alive()`.

**Fix.** On release, `rollback()` a connection whose count is open (or
`discard()` it). On the MySQL family, also send `ROLLBACK` unconditionally to
close any orphan like G1's.

---

## G13. SQLite: item 7's stale-key refusal blocks unrelated work once a withdrawn id is legitimately reused

**False positive. SQLite only; MySQL/MariaDB unaffected (ids are not reused).**

A batch is rolled back and abandoned (`forget()` both entities, `clear()`
the tracker). Another writer then legitimately gets the withdrawn id, and an
existing book referencing it cannot even be renamed (`t12_stale_fk.cpp` K1):

```
  p.id=0 bk.author_id=1
  batch abandoned: forget both, clear(); tracked=0
  other writer: authors=(1,OTHER) books=(1,1,other book)
  rename THREW: schemata: 'books.author_id' still holds 1, the key of a 'authors' row whose insert was rolled back. ...
```

MySQL/MariaDB: `other writer: authors=(2,OTHER) books=(2,2,other book)` and
`rename an existing, unrelated book: save=1`. The refused UPDATE would not
even have written `author_id`.

**Confirmed in source.** `require_no_stale_foreign_keys()`
(`src/query/tracker.cpp:203-239`) checks every non-removed entry's
foreign-key value, including `unchanged` entries whose FK column matches the
snapshot and will not be sent. `stale_keys_` is cleared only by a successful
`rebaseline()` (`:281`), not by `clear()` (`tracker.h:92`) or `forget()`.

**Fix.** Check only entries that will write the column (`added`, or
`unchanged` with the FK differing from the snapshot), and clear `stale_keys_`
in `clear()`.

---

## G14. `Query` accepts a temporary `Model`, which item 15 closed for `Context` and `ChangeTracker`

**Consistency (tier 4). All three.**

`x_tempmodel.cpp` case 8, `schemata::Query<Author> q(*db, make_model());`
compiles, and the first use crashes:

```
X8 compiled: Query accepted a temporary Model
Segmentation fault      build/Debug/x_tempmodel_8.exe   (exit 139)
```

**Confirmed in source.** `Query(driver::Connection&, const Model&)`
(`include/schemata/query/query.h:87-88`) has no deleted rvalue twin, and the
plan it builds keeps `const Model* model_` (`include/schemata/query/plan.h:160`).

**Fix.** `Query(driver::Connection&, const Model&&) = delete;`, as
`context.h:126-127` and `tracker.h:57` do.

---

## What held

**Item 3, nesting on the connection** (`t14_holds.cpp` H1, all three). A bare
`Transaction` beside a Scope, `begin()` on a second Context over the same
connection, and `transaction()` inside a Scope are all refused before any
statement is sent. `ensure_schema()` is refused inside a Scope and inside a
bare `Transaction`.

**Item 21 and the commit guard** (H2). begin/commit/begin with the first Scope
still alive is accepted. A second `commit()` on a finished Scope sends
nothing. `Connection::commit()` with nothing open is refused, and
`rollback()` with nothing open is quiet.

**Item 2 where the server does end the transaction and the error propagates.**
With this session made the deadlock victim deterministically (the other
session modified 59 rows; D could not arrange this in round 2), an exception
leaving `transaction()` is handled exactly right on MySQL and MariaDB: no
stray ROLLBACK, `innodb_trx` shows no open transaction, and the retry commits
exactly one row (`t02` D1: `committed: (2,D1)`). A `KILL` of our own
connection between two saves (`t13_kill.cpp` K1) and a session
`wait_timeout` expiring before commit (K2) both leave the work pending, commit
nothing, and fail loudly on the next save (2013/2006). The pool drops a
killed connection on checkout and the next borrower's save commits (K3:
`next borrower save=1 committed=(3,w)`). `CREATE TEMPORARY TABLE` inside a
Scope is correctly not treated as a commit (`t03` X3).

**Item 4 in its own case** (`t07` E4). A key changed on a tracked entity
followed by `remove()` deletes the snapshotted row.

**Item 5 on one connection** (`t05` G0). Unresolved staging is refused in the
next transaction on the same connection. A second Context that joined
another Context's Scope is refused afterwards as well (`t14` H5), though it
then needs `tracker().commit_within()`, which the message does not mention.

**Item 6 for the shapes its tests use.** An entity first touched after the
savepoint is restored and retried (`t04` S4). Release keeps the work. A
savepoint around a failed multi-entity save is the correct remedy for G4
(`t15` P2). Re-taking a savepoint name and rolling back to an earlier one
leaves the tracker and server consistent, and a later `rollback_to()` of the
discarded name is refused by name rather than guessed (`t14` H6).

**Item 7 at depth.** Three levels, author <- book <- chapter, all
hand-propagated and rolled back: the grandchild is refused by name
(`'chapters.book_id' still holds 2, the key of a 'books' row ...`), and the
parent-first re-save produces `authors=(2,A3) books=(2,2,B3)
chapters=(1,2,C3)`. A self-referencing `nodes.parent_id` is refused the same
way (`t12` K2, K3; all three engines).

**Item 9** (`t14` H3). A key-only change on an explicit key and on an
identity key, with nothing else pending, is refused with the guard's message.
Restoring the key saves 0.

**Item 15** (`x_tempmodel.cpp`). Refused at compile time for a prvalue model,
`std::move(m)`, a member of a temporary, a pool lease with a prvalue,
`std::optional<Context>::emplace`, `std::make_unique<Context>`, and
`ChangeTracker` with a prvalue. An accessor returning a reference into a
temporary compiles, which no overload set can see (case 7, not a finding).

**Item 29** (`t14` H4). `savepoint()` and `release_savepoint()` outside a
transaction are refused on all three.

**Wraparound** of the 64-bit generation is not reachable in practice.

---

## Suspicions not reproduced

- **Other MySQL-family errors that roll back the whole transaction** but are
  not in `ends_the_transaction()`, e.g. 1206 (lock table full). Not
  triggerable without server configuration this trial may not change.
- **SQLite `SQLITE_FULL`/`SQLITE_IOERR`/`SQLITE_NOMEM`**, which may roll back
  the transaction automatically. That is the same class as G2, but whether
  SQLite rolls back is not deterministic, so G2 was reproduced with
  `RAISE(ROLLBACK)` instead.
- **`ChangeTracker` is copyable**, entries and staging included, so two
  copies would each insert the same entities. Not pursued; it needs an
  explicit copy.
- **`SET autocommit=0` through `execute_sql()`**, which leaves `Query::update()`
  outside a Scope uncommitted until the next `START TRANSACTION`. Not pursued
  as a finding; it is caller-owned raw session state.

## Not reached

- Item 8 (NaN) on the save paths: the trial model had no floating-point
  column.
- Composite keys under G7's reuse shape. The code path is the same `enter()`
  and was not run separately.
- `migrate()` inside a transaction (only `ensure_schema()` was attacked).

---

## Cleanup

Every database was created as `schemata_trial_g_<suffix>` (`lockwait`,
`engrb`, `ddl`, `savepoint`, `gen`, `forget`, `enter`, `pool`, `rbstate`,
`scope`, `stalefk`, `kill`, `holds`, `partial`, `status`) and dropped by exact
name after a prefix check. No statement touched any `hbw_*` schema, and no
`SET GLOBAL` or server change was made. The only `KILL`s were of connection
ids the trial's own programs had opened. Final check on both servers:

```
== port 3306
server 8.4.8 reachable
0
== port 3307
server 12.3.3-MariaDB reachable
0
```

`SELECT schema_name FROM information_schema.schemata WHERE schema_name LIKE
'schemata_trial_g%'` returned no rows on either server. SQLite files live
only in the sandbox (`scratchpad/round3/g/data`).
