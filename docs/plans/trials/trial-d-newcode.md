# Trial D -- the new and changed behaviour

Round 2. An adversarial trial against the **installed package**, aimed
squarely at what round 1 changed, on the principle that new code is the least
tested code: change-tracker staging inside transactions, the nested-transaction
refusal, the `ensure_schema` advisory lock, SQLite `on_update_now` trigger
modelling, the WAL cold-start retry, and the comparand guards.

15 test programs (`t01`-`t14`, `t99`), Debug/x64, MSVC 19.51, against the
installed package only.

**Verification status.** D1, D2, D6, D8, D9, D10, D11 and D15 have been
**confirmed statically against the source**, independently of the trial's
runs; each is noted in place. D3, D4, D5, D7, D12, D13 and D14 are on the
trial's word.

This trial found the round's **worst outcomes**: two paths that duplicate
committed rows, one that loses a committed row silently, and one that attaches
a child to the wrong parent with no error.

---

## D1. `Transaction::commit()` cannot tell a real COMMIT from a no-op on the MySQL family

**Duplicate rows / silent data loss. MySQL, MariaDB. SQLite correct.**

`commit()` issues `COMMIT` and treats success as proof the transaction
committed. On the MySQL family `COMMIT` with no open transaction succeeds
silently, and DDL inside a transaction implicitly commits. Round 1's staging
makes this *worse* than it was: what used to be one row is now two.

Save inside a scope, call `ensure_schema()` for a second model, roll back
(`t05_txn2.cpp` U1):

```
--- U1 DDL (ensure_schema) inside a Scope -> implicit commit on MySQL family ---
  in-txn rows=(1,will-it-survive) n.id=1
  ensure_schema applied=1
  after rollback rows=(1,will-it-survive) tracked=1 n.id=0
  retry save=1 rows=(1,will-it-survive)(2,will-it-survive)  <-- duplicate
```

The row survived the rollback, but `rollback_within()` put the insert back as
pending and reset `n.id` to 0, so the retry inserted it a second time.
Identical on MariaDB. On SQLite the inner `BEGIN` is refused by the engine and
the outcome is correct (1 row).

The commit half, with the transaction ended underneath the scope
(`t04_txn.cpp` T15):

```
--- T15 raw ROLLBACK underneath a Scope, then scope.commit() ---
  commit after raw rollback: returned normally
  tracked=1 rows=<none> a.id=27
  retry save=0 rows=<none>
```

MySQL/MariaDB: `sc.commit()` returns normally, `commit_within()` baselines the
insert, the row does not exist, and `save_changes()` reports nothing to do.
Silent loss. SQLite gets this right -- `commit after raw rollback threw: ...
cannot commit - no transaction is active`.

The production shape of the commit half is a deadlock (error 1213 rolls the
whole transaction back server-side). The trial built `t14_deadlock.cpp` but
InnoDB consistently chose the *other* session as victim, so that specific path
is unproven; the class is proven on the two triggers above.

**Confirmed in source.** `in_transaction_` is consulted in exactly two places
(`include/schemata/context/context.h`): line 187, to route `save_changes` to
`save_within`, and line 251, in `refuse_if_nested`. Neither `ensure_schema`
nor `migrate` looks at it. `Transaction::commit()` returns early on
`finished_` and otherwise calls `connection_->commit()` with no check that a
transaction is actually open.

**Fix.** Refuse `ensure_schema()`/`migrate()` while `Context::in_transaction_`
is set on the MySQL family -- the same guard `Scope` already applies to itself.
For the commit half, track whether a transaction is believed open on the
`Connection` and have `Transaction::commit()` raise rather than no-op when it
is not.

---

## D2. The nested-transaction refusal is per-`Context`, not per-connection

**Duplicate rows. MySQL, MariaDB.**

Round 1's `Scope::refuse_if_nested` consults only the Context's own flag. A
bare `Transaction`, or a second `Context` over the same connection, walks
straight past it.

`t04_txn.cpp` T14, raw `Transaction`:

```
--- T14 raw Transaction on the same connection as a Scope ---
  raw Transaction CONSTRUCTED (no refusal)
  rows now=(26,raw)
  after scope rollback rows=(26,raw) tracked=1
```

`t05_txn2.cpp` U2, two Contexts over one connection -- the more realistic
shape:

```
--- U2 two Contexts over ONE connection, each opening a Scope ---
  A saved in txn, rows=(3,ctxA)
  B.begin() SUCCEEDED (no refusal)
  after B rollback rows=(3,ctxA)
  after A rollback rows=(3,ctxA)  (A tracked=1)
  FINAL rows=<none>   <- SQLite; on MySQL: (3,ctxA)
```

On MySQL the row survives both rollbacks *and* stays pending in A's tracker --
the D1 duplicate setup. SQLite refuses both (`cannot start a transaction
within a transaction`). So the invariant `Transaction`'s own doc comment
asserts is enforced by the engine on the one engine where violating it is
harmless, and unenforced on the two where it destroys data.

**Confirmed in source.** `Transaction`'s constructor is
`explicit Transaction(driver::Connection& connection) : connection_(&connection)
{ connection_->begin(); }` -- unconditional, with no nesting check anywhere.
`refuse_if_nested` (context.h:251) reads `context.in_transaction_`, a member of
`Context`, not of the connection.

**Fix.** Put the depth flag on `driver::Connection` and have `Transaction`'s
constructor refuse, not just `Context::Scope`.

---

## D3. Retrying a rolled-back parent+child transaction is not safe

**Silent wrong result on SQLite; permanently stuck on MySQL/MariaDB. All
three.**

`rollback_within()` restores the parent's generated key but cannot restore the
copy the caller propagated into the child, so the retry inserts a parent with
a *new* id while the child still carries the old one.

SQLite, with an unrelated writer taking the freed id (`t04_txn.cpp` T17):

```
--- T17 parent+child rollback, ANOTHER writer takes the next id, then retry ---
  in-txn a.id=16 b.author_id=16
  after rollback a.id=0 b.author_id=16 tracked=2
  interloper inserted with id=16
  retry save=2 a.id=17 b.author_id=16
  authors=(16,OTHER)(17,P)
  books=(2,16,C)
```

Book "C" is now attached to author "OTHER", not to its own parent "P". No
error, no constraint violation.

MySQL/MariaDB, which do not reuse ids, turn it into permanent failure
(`t04_txn.cpp` T2):

```
  retry THREW schemata: executing statement: Cannot add or update a child row: a foreign key
  constraint fails (`schemata_test_d_txn`.`books`, CONSTRAINT `FK_books_authors_author_id`
  FOREIGN KEY (`author_id`) REFERENCES `authors` (`id`)) (mysql 1452)
  authors=<none> books=<none>
```

Every subsequent `save_changes()` fails identically -- `b.author_id` is frozen
at a value that will never exist. The work is not retryable, contradicting
round 1's own claim that *"rollback puts it back so the work stays
retryable"*.

`rollback_within()`'s doc shows the author considered this hazard and restored
the parent key for it; the mitigation covers only half the problem.

**Fix.** At minimum document that a scope which propagated a generated key by
hand is not retryable after rollback. Better: have `rollback_within()` leave a
flag that makes the next `save_changes()` raise rather than write a stale key.

---

## D4. SQLite: a column carrying `on_update_now()` can never be dropped

**Permanently blocked. SQLite.**

The differ emits `DROP COLUMN` with no preceding `DROP TRIGGER`, and SQLite
refuses because the trigger body references `NEW.<column>`. `t07_dropcol.cpp`
W1:

```
  plan(S1 -> S2):
     drop_column t 'updated_at'
        ALTER TABLE "t" DROP COLUMN "updated_at"
  ensure(S2 (drop updated_at)) THREW:
     schemata: executing 'ALTER TABLE "t" DROP COLUMN "updated_at"': error in trigger
     trg_t_updated_at_on_update after drop column: no such column: NEW.updated_at (sqlite 1)
  retry:
  ensure(S2 again) THREW:  [identical]
```

Renaming the column in the model hits the same wall (W2), and so does dropping
one of two `on_update_now` columns (`t06_trigger.cpp` V6). No option --
`allow_destructive`, `ignore_fingerprint`, `drop_extra_tables` -- gets past it.
The diff *is* atomic on failure (W5: `columns after failed diff: id title
updated_at`), so nothing is corrupted; the schema simply can never move
forward.

This is round 1 item 17's trigger modelling meeting the ordering defect Trial
E found independently (E1): it is the same missing dependency sort, on a new
object kind.

**Fix.** Emit `DROP TRIGGER <on_update_trigger_name(table, column)>` ahead of a
`drop_column` whose snapshot column has `on_update_now`, ordered before the
drop.

---

## D5. SQLite: an existing trigger holding the library's generated name blocks `ensure_schema()` forever

**Blocked. SQLite.**

Trigger names are database-scoped in SQLite but `on_update_trigger_name()` is
derived from table and column only, with no `IF NOT EXISTS` and no collision
handling. The whole diff -- `CREATE TABLE` included -- rolls back, forever.

The realistic trigger is an ordinary out-of-band table rename
(`t07_dropcol.cpp` W4):

```
  -- after rename --
     table    t_old       on t_old
     trigger  trg_t_updated_at_on_update   on t_old
  ensure(S1 heal) THREW:
     schemata: executing 'CREATE TRIGGER "trg_t_updated_at_on_update" AFTER UPDATE ON "t" ...':
     trigger "trg_t_updated_at_on_update" already exists (sqlite 1)
```

`drop_extra_tables = true` does **not** rescue it (W6) -- the
`CREATE TABLE`+trigger runs before the `DROP TABLE`. The message also never
says the name is taken by a trigger on a *different* table, which is the one
fact needed to diagnose it.

**Fix.** Drop the name unconditionally before creating it (SQLite has
`DROP TRIGGER IF EXISTS`), or order `drop_table` before `create_table`, or
add a collision check with a clearer message.

---

## D6. `max_length()` on a `Blob` column is never promoted out of `VARBINARY(n)`

**Blocked. MySQL, MariaDB.**

The `text` path promotes at `max_varchar_length` (16383 -> `TEXT`). The `blob`
path applies no ceiling at all until 65536. `t12_ddl.cpp`:

```
-- text --
  len=16383       mysql=VARCHAR(16383)
  len=16384       mysql=TEXT
-- blob --
  len=16384       mysql=VARBINARY(16384)
  len=65532       mysql=VARBINARY(65532)
  len=65535       mysql=VARBINARY(65535)
  len=65536       mysql=MEDIUMBLOB
```

`VARBINARY`'s hard ceiling is 65532, and the row cap bites well below it:

```
  blob 65535 on mysql:   THREW ... `data` VARBINARY(65535) NOT NULL ... : Row size too large.
      The maximum row size for the used table type, not counting BLOBs, is 65535. (mysql 1118)
  blob 65535 on mariadb: THREW ... : Column length too big for column 'data'
      (max = 65532); use BLOB or TEXT instead (mariadb 1074)
  text 65535 on mysql:   applied=1 OK
```

`Model::validate()` does not catch it either, and `max_length(65535)` on a blob
is the natural thing to write -- the library's own `max_text_length` constant
is exactly 65535.

**Confirmed in source.** `src/sql/ddl.cpp:195` gates the `VARBINARY` branch on
`length <= max_text_length` (65535), where the text path uses
`max_varchar_length` (16383). `VARBINARY(65535)` is therefore emitted and the
server refuses it.

**Fix.** Apply the same size-variant promotion to blobs, with the ceiling at
`max_varchar_length` (or 65532 for a binary-specific bound).

---

## D7. Savepoints and the change tracker silently lose work

**Data loss. All three.**

Round 1's nested-transaction refusal message actively recommends
`savepoint()`, but the tracker has no savepoint-aware counterpart to
`rollback_within()`. `t11_misc.cpp` Y6:

```
--- Y6 savepoints under a Context transaction ---
  in-txn parents=2
  after rollback_to parents=1 tracked=2 p2.id=2
  after commit parents=1 tracked=2
  save again=0 parents=1  <-- p2 lost silently
```

`p2` was rolled back to the savepoint, then `sc.commit()` baselined it as
saved. It is gone, `save_changes()` returns 0, and `p2.id` still holds the key
of a row that never survived. Same on all three engines.

The refusal message pointing at savepoints is what makes this a round-1
regression rather than a pre-existing gap: it sends the caller at a path that
loses their work.

**Fix.** Either document that savepoints must not be mixed with the tracker,
or expose `ChangeTracker` marks that pair with `savepoint()`/`rollback_to()`.

---

## D8. A primary-key change is silently discarded when it is the only pending change

**Silent wrong result. All three.**

Independently found by Trial E (E6). The guard exists and its message is good,
but `has_work()` does not count a key-column difference as work, so the guard
is only reached when something *else* is pending. `t13_keychange.cpp`:

```
=== K1 composite key changed on a tracked entity, nothing else pending ===
  seeded: (1,10,owner)
  save_changes() = 0  (no exception)
  db: (1,10,owner)   entity: (1,99,owner)
  now make something ELSE pending and save again:
  save_changes() THREW schemata: 'members.user_id' is part of the primary key and was changed
  on a tracked entity; delete the row and insert the new one instead

=== K3 single-column non-identity key changed on a tracked entity ===
  key-only change save = 0
  key+value change THREW schemata: 'singles.id' is part of the primary key and was changed ...
```

Identical on MySQL and MariaDB. `save_changes()` reports success on a change
it threw away, and the same entity state raises the moment an unrelated entity
joins the tracker.

**Fix.** Have `has_work()` treat any snapshot difference -- key columns
included -- as work, so the existing guard always fires. See E6 for the
related `remove()` path, which is worse.

---

## D9. `Scope::commit()` does not release the Context's transaction flag

**Usability. All three. A direct round-1 regression.**

Only `~Scope` clears `in_transaction_`. After an explicit commit the Scope
reports `finished() == 1` while the Context still insists a transaction is
open, and the error message is factually false. `t04_txn.cpp` T11b:

```
--- T11b commit() then begin() again with the Scope still in scope ---
  phase1 committed, sc.finished=1 rows=(12,phase1)
  phase2 REFUSED: schemata: this Context already has a transaction open, and neither engine
  nests them -- SQLite refuses a second BEGIN, ...
```

The two-phase shape -- `begin`/work/`commit`, then more work in a second
transaction -- inside one function is ordinary and is now refused.

**Confirmed in source.** In `Context::Scope`, `in_transaction_ = false`
appears only in `~Scope()` (context.h:213). `commit()` and `rollback()` call
`commit_within()`/`rollback_within()` on the tracker and leave the flag set.

**Fix.** Clear `context_->in_transaction_` in `commit()` and `rollback()` as
well as in the destructor.

---

## D10. `real32` (float) columns have no comparand guard at all

**Silent wrong result. All three.**

Round 1's `require_representable` fires only for integral columns, so a
`double` comparand against a `float` member is `static_cast<float>`ed
unchecked. `t03_exec_bounds.cpp`, three rows of which two have `f32 == 0`:

```
  f32 == 1e-300  (!!)   n=2  ... WHERE "rows_t"."f32" = ?  || f64:0
  f32 == 0.0            n=2  ... WHERE "rows_t"."f32" = ?  || f64:0
  f32 == 1e308   (!!)   n=0  ... WHERE "rows_t"."f32" = ?  || f64:inf
  f32 <  1e308   (!!)   n=3  ... WHERE "rows_t"."f32" < ?  || f64:inf
```

`price == 1e-300` becomes `price = 0` and matches every zero row -- the exact
class of "the query simply means something else" the guard was added for, and
it reaches `remove()` as readily as `to_vector()`. The overflow case is also
formally UB (`[conv.double]`) before it becomes `inf`. Identical on all three
engines.

**Confirmed in source.** Both branches of `require_representable`
(`include/schemata/sql/expr.h:256` and `:263`) are gated on
`constexpr bool integral_column = std::integral<Wanted> && !std::same_as<Wanted, bool>`
(`:254`), so a `float` or `double` column takes neither.

**Fix.** Extend `require_representable` to floating columns: refuse a value
that is finite but overflows or flushes to zero on narrowing to `Wanted`.

---

## D11. `lock_timeout_seconds < 0` means opposite things on the two engines

**Usability / docs. MySQL vs MariaDB.**

Passed straight to `GET_LOCK`, unvalidated. `t10_negto.cpp`, lock held 6s:

```
=== MYSQL: lock_timeout_seconds = -1 while the lock is held 6s ===
  lock_timeout=-1 -> waited 5315ms : ok applied=1
=== MARIADB: lock_timeout_seconds = -1 while the lock is held 6s ===
  lock_timeout=-1 -> waited 20ms : THREW schemata: another process is building the schema of
  this database and did not finish within -1s.
```

Wait-forever on MySQL, fail-instantly on MariaDB. A deploy that computes the
timeout and lands on a negative value hangs on one engine and fails on the
other. The message rendering `-1s` is its own tell.

**Confirmed in source.** `src/schema/schema_lock.h:40` binds the value
straight through -- `stmt->bind(0, static_cast<std::int64_t>(timeout_seconds))`
-- with no clamping or validation, and the failure message at :50 formats the
raw value, which is why it reads `-1s`.

**Fix.** Clamp negatives to 0 and say so, or reject them in the options.

---

## D12. A hand-edited `on_update_now` trigger with the right name is invisible to `verify_schema()`

**Phantom attestation. SQLite. Probably deliberate.**

`t06_trigger.cpp` V2 -- the library's trigger replaced with one of the same
name and a hostile body:

```
  verify(A) drift=0
  ensure(A again) applied=0
  ensure(ignore_fingerprint+destructive) applied=0
  title=HIJACKED updated_at=2000-01-01 00:00:00.000000  <-- on_update_now silently not applied
```

Round 1 item 17's header says the reader recognises the trigger *by name*, so
this is by design -- but it means `verify_schema()` attests a database as
matching while the behaviour the model declared is absent and an arbitrary
statement runs on every UPDATE. Comparing the body, or a normalised hash of
it, would close it at the cost of the drift-forever risk the differ avoids
elsewhere.

---

## D13. The default `SqliteOptions::wal = true` makes a read-only database file unopenable

**Usability. SQLite.**

`t08_wal.cpp` X8, a file created in rollback-journal mode and then made
read-only:

```
  busy_timeout=    0ms ->      1ms  THREW schemata: executing 'PRAGMA journal_mode=WAL':
      attempt to write a readonly database (sqlite 8)
  busy_timeout= 3000ms ->      0ms  THREW  [same]
```

A file already *in* WAL mode opens fine (X4), so this bites only read-only
databases not written by Schemata. WAL is an optimisation the caller asked
for, not a requirement; treating `SQLITE_READONLY` from that pragma as "leave
the mode alone" would open the file. At minimum the `wal` doc comment should
say a read-only file needs `wal = false`. The error text does name the pragma,
which is a good hint.

---

## D14. Hand-driven `save_within()` with no resolve loses work, and a stale `staged_` duplicates rows in a *later* transaction

**Data loss / duplication. All three. Documented as the caller's job, but
unguarded.**

`t04_txn.cpp` T19 -- loss:

```
  no resolve called: tracked=1 a.id=19 rows=<none>
  save_changes=0 rows=<none>
```

`t05_txn2.cpp` U3 -- the worse half, where stale staging corrupts a
*subsequent* transaction:

```
  after txn1 (no commit_within) rows=(2,first) tracked=1 n1.id=2
  after txn2 rollback rows=(2,first) tracked=2 n1.id=0 n2.id=0
  save_changes=2 rows=(2,first)(3,first)(4,second)  <-- duplicate of 'first'
```

"first" was committed in txn1. Because `commit_within()` was never called,
txn2's `save_within()` merged into the stale staging and txn2's
`rollback_within()` un-baselined it, so it was inserted again. Same on MySQL.

`save_within()` cannot distinguish a legitimate second save inside one
transaction from a first save in a *new* one, because nothing tells it the
transaction changed. This is the sharpest critique of round 1 item 2's design:
the staging is correct given correct pairing, and has no way to detect
incorrect pairing.

**Fix.** Give `driver::Connection` a transaction-open/generation query the
tracker can consult, or have `save_within` take the `Transaction`/`Scope` as a
token.

---

## D15. `find()` bypasses the comparand guard

**Consistency. All three. Minor.**

`Context::to_key_value` casts any integral to `int64` and any float to
`double` with no `require_representable`. `t11_misc.cpp` Y5: `find<Parent>(1.5)`,
`find(nan)`, `find(1e308)` and `find("bob")` against a `BIGINT` key all return
`none` rather than raising, while the equivalent
`where(col(&Parent::id) == 1.5)` throws. Harmless in practice -- nothing
matches, nothing wraps -- but the two paths disagree about the same mistake.

**Confirmed in source.** `Context::to_key_value` (context.h:318-330) casts by
shape -- `static_cast<std::int64_t>` for any integral, `static_cast<double>`
for any floating point -- and never calls `require_representable`.

---

## What did not break

**The integer comparand guards are exact.** `t01_comparand.cpp` sweeps every
width int8..uint64 at the limit, limit +/- 1, as integral and as floating, plus
`-0.0`, denormals, `float` vs `double`, `1e308`, `inf`, `NaN`, 2^53, 2^63,
2^64, and the same through `in()`/`not_in()`. Every boundary lands correctly:
`i8 == 127` OK / `== 128` refused; `i8 == -128.0` OK / `-128.5` refused as
*fractional* -- the right complaint, which is the fix made at the very end of
round 1; `u8 == -0.0` OK -> `i64:0`; `u8 == denorm_min` refused;
`i64 == 9223372036854775807.0` refused (that literal rounds to 2^63) while
`9223372036854774784.0` is accepted and binds exactly;
`u64 == UINT64_MAX` binds `u64:18446744073709551615`;
`i32 > 3000000000LL` refused. `in(i32, {})` emits `1 = 0`. Nothing legitimate
was refused that was not already out of range in C++ before the library saw
it.

**The emitted SQL and bound parameters are right for everything accepted.**
`t03_exec_bounds.cpp` executed each accepted boundary against all three
engines with matching rows seeded; every one returned `n=1` with the correct
`Value` alternative (`i64` for signed and uint32, `u64` for uint64). SQLite
correctly refuses `u64 > 2^63` at bind time with a clear message; MySQL and
MariaDB store and return it exactly.

**SQLite WAL cold start is solid** -- round 1 item 12 holds. 16 and 32 threads
opening the same brand-new file simultaneously -> `ok=32 fail=0
wrong_mode=0`; same with `busy_timeout` of 0ms and 1ms; same with
`wal=false`; 8 and 16 threads each running `ensure_schema` + an insert ->
`ok=16 fail=0 rows=16`; 12 separate processes cold-starting one file ->
`processes ok=8 failed=0, rows=8 mode=wal` (4 lost their output to the trial's
own redirect collision, not to the library). The retry is correctly bounded:
`busy_timeout=3000ms` blocked by a held reader took 3012ms then raised, and a
non-busy error (readonly) failed in 0ms with no retry.

**The MySQL/MariaDB advisory lock is sound** -- round 1 item 11 holds. 12
threads mixing `ensure_schema` and `migrate` in both orders on one database ->
`ok=12 failed=0`, exactly the 6 expected tables, clean history (`0001_a
steps=1 complete=1` x3). Two different databases concurrently -> `ok=8
failed=0`, and `performance_schema` shows two distinct lock names held at once
(`schemata_migrate_4eb575af...` and `schemata_migrate_d9c0810e...`), so it does
not serialise unrelated schemas. `lock_timeout_seconds=0` -> 24ms failure with
a clear message; `=1` -> 1032ms. Killing the connection holding the lock
released it (`after kill user locks: <none>`) and the next run proceeded in
41ms -- no leak. Four sequential calls on one connection: 121ms, no
self-deadlock. Same on MariaDB.

**The SQLite trigger machinery works everywhere except D4 and D5** -- round 1
item 17 otherwise holds. `t06_trigger.cpp`: the trigger fires on update,
correctly leaves the column alone when the statement set it explicitly
(`after explicit set: 1999-01-01`), survives `ADD COLUMN` exactly once and
still fires, survives a type-change rebuild and a nullability rebuild exactly
once (`trigger count = 1`), and an unrelated hand-written trigger survives a
rebuild exactly once (`audit rows before rebuild = 1` -> `after rebuild = 2`).
Dropping the `on_update_now()` clause emits `drop_trigger` and the column
really stops updating. Dropping the trigger by hand *is* reported as drift --
`[additive] create trigger 'trg_docs_updated_at_on_update' so 'docs.updated_at'
updates itself` -- and healed by `ignore_fingerprint`. Two `on_update_now`
columns both get their own trigger and both fire.

**Change-tracker staging is correct in every rollback shape constructible
except D3 and D7** -- round 1 item 2 substantially holds. `t04_txn.cpp`
T1-T13: two saves in one transaction then rollback -> both pending again, keys
reset to 0, retry writes both correctly; `add()` after a save then rollback ->
both pending; `forget()` after a save -> stays forgotten (`tracked=1`);
`clear()` after a save -> `tracked=0` and the key still restored; mutating an
entity between save and rollback -> the mutation is kept and the retry writes
the *new* value; `remove()` inside a transaction then rollback -> the row comes
back and the delete is retryable; an update inside a transaction then rollback
-> the row's old value is restored, the entity keeps its new one, the retry
applies it; a `Scope` destroyed by a thrown exception and a `transaction()`
lambda that throws -> both leave the work pending and the Context reusable;
`rollback()` twice and `commit()` then `rollback()` on one Scope -> no
double-restore, no resurrection of committed work (`save again=0`); a failed
save inside a transaction leaves everything pending and retryable after
`forget()`ing the offending entity. `Transaction` move-out-of-scope leaves the
connection usable and the moved-to object unfinished.

**`ensure_schema` atomicity on SQLite holds.** After the D4 failure mid-diff,
`columns after failed diff: id title updated_at` -- the `ADD COLUMN` preceding
the failing `DROP COLUMN` was rolled back.

**Everything else reached.** `take(-1)`/`take(0)`/`skip(-1)` are clamped and
bound as parameters (`LIMIT ? || i64:0`, and `i64:9223372036854775807`
synthesised when only an offset is given) -- no dialect divergence.
`include()` over `has_many` at 1500 and at 40000 parents / 80000 children
attaches every row correctly (`empty=0`) in a bounded number of statements,
well past SQLite's variable limit; including the same navigation twice
replaces rather than appends. `drop_extra_tables` is correctly gated. Blob
round-trip: empty, a single `0x00`, 64 NULs, all 256 byte values, 60000 bytes
-- all byte-identical; `decimal(15,4)` round-trips. Composite primary keys
create, insert, update, delete and query correctly, and `find()` refuses them
with the right message.

---

## Not reached

- Cross-**process** contention for the MySQL/MariaDB advisory lock (threads
  only; the multi-process test was SQLite WAL).
- Making Context A the deadlock victim, so D1's commit half can be shown via a
  deadlock rather than via DDL.
- `ConnectionPool` under load, and `Lease::discard()` / poisoning after an
  abandoned transaction.
- The scaffold CLI -- completely untouched (Trial F's ground).
- Collations, `one_of()`/ENUM, timestamp `precision()`, `date` boundary
  values, `fixed_length()`.
- The migration checksum / out-of-order / duplicate-id gates, and
  resume-after-partial-failure on the MySQL family (Trial E's ground; clean
  there).

---

## Cleanup

```
================ MYSQL 3306 ================
  databases: information_schema, mysql, performance_schema, sys
  -> no schemata_test_d_* databases present
  -> no __schemata_* tables anywhere on this server

================ MARIADB 3307 ================
  databases: hbw_accounts, hbw_admin_dashboard, hbw_characters, hbw_commerce,
             hbw_logistics, hbw_q224_control, hbw_world, information_schema,
             mysql, performance_schema, sys, test
  -> no schemata_test_d_* databases present
  -> no __schemata_* tables anywhere on this server
    hbw_accounts        14 tables  ~194 rows
    hbw_admin_dashboard  6 tables  ~46 rows
    hbw_characters      14 tables  ~400 rows
    hbw_commerce         4 tables  ~8 rows
    hbw_logistics       22 tables  ~1512 rows
    hbw_q224_control     2 tables  ~1 rows
    hbw_world           82 tables  ~21251 rows
```

Nine `schemata_test_d_*` databases created, all dropped. No `__schemata_meta`
or `__schemata_migrations` anywhere on either server. `test` still present and
still empty. The `hbw_logistics` row estimate read 1512 in one pass and 1522
in another -- InnoDB's `information_schema.TABLE_ROWS` estimate fluctuating
under the live application's own traffic, not a write; no statement was issued
against any `hbw_*` database beyond two read-only `information_schema`
queries.
