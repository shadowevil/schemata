# Trial B -- multi-tenant SaaS event platform

An adversarial trial against the **shipped package**, aimed at the runtime:
the connection pool, transactions, the change tracker, migrations, schema
evolution and volume.

A multi-tenant model -- `Tenant`, `User`, `ApiKey`, `Event`, `EventProperty`,
`Subscription`, `Invoice`, `MigrationAudit`, with foreign keys, enumerations,
decimals, fixed-length columns and a `has_many` navigation -- plus **19 trial
executables**, driven against SQLite, MySQL 8.4.8 and MariaDB 12.3.3.

This trial found the only **crash** and the only **data loss** of the three.

**Verification status.** D1, D2, D3 and D6 have been **confirmed statically
against the source**, independently of the trial's runs. Each is noted in
place. D4, D5 and D8 are on the trial's word.

---

## D1. Destroying a `ConnectionPool` while a thread waits in `acquire()`

**Access violation. Engine-independent -- pure `sch_core`. The worst finding
of any trial.**

```
variant E (outstanding lease, no waiter, pool destroyed)  -> exit 0            5/5  [documented, works]
variant A (waiter satisfied BEFORE destruction)           -> exit 0            3/3
variant B (pool destroyed while waiter blocked)           -> exit -1073741819  5/5
variant C (same, then release into the dead pool)         -> exit -1073741819  3/3
variant D (same, then lease falls out of scope)           -> exit -1073741819  3/3
```

`0xC0000005`, 10 runs out of 10.

**Confirmed in source.** `ConnectionPool::acquire` (`src/context/pool.cpp:141`)
takes `std::unique_lock lock(state_->mutex)` and then dereferences the
**member** `state_` on every line of its loop, including after it blocks at

```cpp
state_->available.wait_until(lock, deadline)     // pool.cpp:199
```

`state_` is `std::shared_ptr<Lease::State>` held by the pool object
(`pool.h:122`), and `~ConnectionPool() = default;` (`pool.cpp:139`) destroys
it. A waiter holds **no lease**, so nothing else owns the state -- the blocked
thread resumes and reads a destroyed object, and the mutex it holds is already
gone. The destructor also never notifies, so the waiter is not even woken.

The header's promise -- *"the shared state is kept alive by the leases
themselves"* -- is precisely the invariant `acquire()` breaks, because the one
participant that cannot hold a lease is the one waiting for it.

**Shape of the fix.** `auto state = state_;` as the first line of `acquire()`,
so a waiter co-owns the state it is about to block on, and every subsequent
`state_->` becomes `state->`. Plus `available.notify_all()` in
`~ConnectionPool()` so waiters wake at destruction instead of blocking out
their full `checkout_timeout`. Both are needed: the copy fixes the lifetime,
the notify fixes the stall.

## D2. `save_changes()` inside a transaction re-baselines before the commit

**Silent data loss. All three engines.**

```
inside the transaction:        t.id=5  rows=1
after rollback:                t.id=5  rows=0  tracked=1
after the retry save_changes():        rows=0
```

Insert inside `ctx.transaction(...)`; the body throws; the row is correctly
rolled back. But the entity is left tracked as **`unchanged`**, carrying the
phantom identity the server assigned inside the doomed transaction. The
obvious retry --

```cpp
t.name = "retried";
ctx.save_changes();
```

-- emits an `UPDATE` that matches nothing and **reports success**. The
`INSERT` can never be re-issued. The work is gone with no error anywhere.

**Confirmed in source.** `ChangeTracker::save_within`
(`src/query/tracker.cpp:255`) runs `apply_all` then `rebaseline()`
unconditionally on the success path. Its own comment reasons carefully about
the *throwing* path --

> Deliberately no try/catch: the caller owns the transaction, so the rollback
> is theirs to make. Leaving the entries un-baselined on the way out is what
> lets them retry with the same pending changes.

-- and never considers the case where the **save succeeds and the transaction
later rolls back**. That is the gap. There is no
`AcceptAllChangesOnSuccess: false` equivalent and no warning in the docs.

**Shape of the fix.** The re-baseline has to be deferred to the commit, not
the save. `Scope` already knows when that happens; the tracker needs to hold
the applied entries pending and baseline them from `Scope::commit()`, dropping
them on rollback.

## D3. Nested transactions silently commit the enclosing one

**Data divergence, three engines behaving three ways.**

```
mysql/mariadb  after the outer rollback:  D1_outer present=1  D1_inner present=1
mysql/mariadb  uncommitted outer begin():  a=1  b=1          <- both committed
sqlite         both 0  ("cannot start a transaction within a transaction")
```

The outer transaction's **own work survived its own rollback**, because the
inner `START TRANSACTION` implicitly committed it.

**Confirmed in source.** `Context` carries `in_transaction_`
(`context.h:293`), but `Scope`'s constructor sets it `true` **without checking
whether it is already true** (`context.h:197`), and the destructor sets it
`false` **unconditionally** (`context.h:207`). So an inner scope ending leaves
the Context believing it is no longer in a transaction while the outer is
still open, and the next `save_changes()` opens -- and implicitly commits --
another one.

The flag exists and is read by `save_changes()`; nothing enforces it. The
comment two lines above the constructor even states the assumption --

> which neither engine would nest anyway

-- which is true of SQLite, which *refuses*, and false of MySQL and MariaDB,
which **silently commit**. This is exactly the cross-engine divergence the
library exists to remove.

**Shape of the fix.** `Scope`'s constructor throws when `in_transaction_` is
already set, with a message naming the outer scope; the destructor restores
the previous value rather than clearing. If nesting is ever to be supported it
has to be savepoints underneath, which the library already implements and
tested clean.

## D4. `on_update_now()` is invisible to the differ on SQLite -- both directions

**Silent schema drift. SQLite only. Also reported by Trials A (11) and C (6),
which found the scaffolding half; this is the differ half.**

```
A: plain table + model WITH the clause
   verify_schema -> 0 drift ops ;  ensure_schema -> 0 statements
   trigger never created ; UPDATE leaves the column at '2020-01-01 00:00:00.000000'
B: triggered table + model WITHOUT the clause
   verify_schema -> 0 drift ops ;  ensure_schema -> 0 statements
   trigger survives and still rewrites the column on every UPDATE
mysql/mariadb: 1 alter_column each direction, behaviour correct both ways
```

Direction A: a declared behaviour silently does not exist. Direction B is
worse -- writes to that column are silently overwritten by a trigger the model
no longer asks for. `verify_schema()`, the documented deploy gate, reports
clean in both cases.

Taken with Trial A's 11 and Trial C's 6, SQLite's `on_update_now` is
unmodelled end to end: the reader does not detect it, the differ does not
compare it, and the scaffolder does not emit it.

## D5. SQLite pool cold start races on `PRAGMA journal_mode=WAL`

**Startup failure on a fresh database file.**

Eight threads opening the same fresh file through one pool:

```
default (wal=true)        : 9-12 of 20 rounds fail   (two runs: 12/20, then 9/20)
same, busy_timeout = 20s  : 9-10 of 20 rounds fail   <- the busy timeout does NOT cover it
wal = false               :  0 of 20 rounds fail
error: query_error "schemata: executing 'PRAGMA journal_mode=WAL': database is locked (sqlite 5)"
```

WAL is on by default *because* a connection pool needs it, and
`sqlite3_busy_timeout` is already set before the pragma -- the source comment
says so -- but SQLite does not run the busy handler for a journal-mode switch.
Once the file is in WAL mode it never recurs, so this is a cold-start and
first-deploy failure only. It also escapes `acquire()` as `query_error` rather
than `connection_error`.

## D6. `ensure_schema()` has no cross-process lock on the MySQL family

**Startup crash and a raw engine error. Medium.**

Three replicas started together:

```
mysql   rounds 1/2/3 : 2 of 3 replicas THREW, final drift ops=0
mariadb round  1     : 2 of 3 replicas THREW, final drift ops=0
sqlite  rounds 1/2/3 : 0 of 3 replicas threw
[mysql/R3] THREW: ... 'CREATE TABLE `tenants` ...': Table 'tenants' already exists (mysql 1050)
```

**Confirmed in source.** `GET_LOCK` appears only in `src/schema/migrate.cpp`
(line 468) and nowhere else. `migrate()` takes an advisory lock for its whole
run and `migrate.h:144` explains at length why; `ensure_schema()` takes
nothing, while being advertised as cheap enough to leave on in production --
which is exactly the configuration that runs it on N replicas at once.

The end state is correct, so this is a startup crash and a raw engine error
where *"another process is building the schema"* belongs, not corruption.

## D7. The shipped CMake package is not self-contained

**Third independent report -- Trial A finding 9, Trial C finding 13.**

```
CMake Error at .../SchemataTargets.cmake:97 (set_target_properties):
  The link interface of target "Schemata::mariadb" contains: MariaDB::client
  but the target was not found.
```

`SchemataConfig.cmake` is `PACKAGE_INIT` + `include(SchemataTargets.cmake)` +
`check_required_components`, with no `find_dependency()` for the imported
targets its own export references. A consumer following the documented recipe
cannot configure at all. Trial B worked around it by declaring both imported
targets by hand.

All three trials hit this independently, and it is the only finding that did.

## D8. `remove()` does not refuse `order_by()`, contrary to its own header

**Docs wrong. Minor. All three engines.**

The header states take/skip/order_by *"are **not** honoured here and are
refused rather than ignored"*. `take` and `skip` are refused with a good
message; `order_by()` is **silently ignored**.

Same file: `take(-5)` returns 0 rows and `skip(-5)` behaves as `skip(0)`, both
bound as parameters with no diagnostic.

---

## What did not break

Trial B's negative results are unusually strong, and several cover ground the
other two trials never reached.

- **Change tracker** -- all green on three engines: 5000 tracked inserts with
  correct identity read-back and distinct ids; a second `save_changes()` runs
  **0** statements; mutating 3 of 5000 emits exactly 3 `UPDATE`s at the right
  rows; `forget()` mid-flight, double `add()`, add-then-remove, `clear()` with
  work pending, child-registered-before-parent ordering, and a 2000-row
  identity burst -- all correct. **Mutating a tracked entity's primary key is
  caught** with an excellent message rather than emitting a wrong `WHERE`.
- **Migrations** -- out-of-order ids, changed checksums, duplicate ids,
  case-only-differing ids, multi-statement strings (with a semicolon inside a
  string literal correctly allowed), 190 vs 191-character ids, `dry_run`,
  empty id: every one refused or accepted correctly, with a diagnostic naming
  the offender.
- **The migration lock holds.** Two real processes, a non-idempotent backfill,
  all three engines: the backfill lands **exactly once**, the loser waits and
  applies nothing. SQLite repeated five times, all clean. (Note the contrast
  with D6 -- `migrate()` is locked, `ensure_schema()` is not.)
- **Schema evolution v1 through v4** -- widening lengths and integers,
  added and dropped indexes, a nullability change, enum widening, a changed
  referential action, SQLite table rebuilds. `verify_schema` empty after every
  step, **every diff converged after one apply** (checked with
  `ignore_fingerprint` forcing a real read), all rows survived, on all three
  engines. This is the central claim of the library and it holds.
- **Fingerprint fast path** -- changing *only* precision, only decimal
  precision/scale, only `one_of`, only collation, only `fixed_length`, only
  `on_update_now`: each changes the fingerprint, none is skipped, all three
  engines.
- **Pool liveness** -- `KILL`ing a pooled idle connection from another
  session: the next `acquire()` transparently opens a fresh one. A statement
  on a killed *leased* connection raises `connection_error` (not
  `query_error`), `is_alive()` reports false, `discard()` recovers the pool.
  The headline claim is real.
- **Pool under load** -- the timeout message is excellent (*"no connection
  came free within 200 ms; the pool is at its limit of 2..."*); leases return
  on exception (20 unwinds, 0 leaks); `discard()` genuinely closes rather than
  parking; double release/discard and move dances are safe; a throwing factory
  does not consume a slot; a null factory result is rejected; a `Context`
  whose lease outlives its pool keeps working; **2400 short Contexts over
  `max_size=3` from 12 threads, 0 errors, 0 leaks**.
- **Volume** -- 30 000 rows on each engine: `count()` == `to_vector().size()`
  filtered and unfiltered, every row exactly once, 60 deep pages with `skip()`
  covering every row with no repeats and the deepest page exact, `include()`
  fan-out over 30 000 parents attaching every child to the right parent,
  `include()` twice replacing rather than appending, and `any()`/`first()`/
  `count()` consistent on empty matches.
- **Transactions** (the parts that are not D2/D3) -- commit and rollback,
  rollback leaving nothing behind, savepoints (`rollback_to` and
  `release_savepoint`) correct on all three, a `Transaction` moved out of its
  scope stays open, and a duplicate-key `save_changes()` raises
  `unique_violation` leaving zero rows **with the entries still pending for
  retry** -- which is the behaviour D2 fails to deliver for the
  transaction-rollback case.

## Honest gaps, as the trial reported them

- **One hang** in an early `t_evolve` run (process alive, ~0 CPU, minutes),
  **not reproducible**. A dedicated probe exercised the same failed-SQLite-
  rebuild path cleanly in 215 ms leaving the connection usable. The trial
  attributes it to its own harness -- an unhandled C++ exception hitting
  Windows error reporting -- and did **not** report it as a defect. Worth
  keeping in mind if a hang is ever seen again.
- An early "emails wiped" result was **the trial's own bug**: tracked entities
  going out of scope each loop iteration, which the header explicitly
  documents as caller UB. Not a defect -- but the trial flags the design
  hazard, that raw pointers with no identity map produce silent wrong
  `UPDATE`s rather than a diagnostic.
- **Not covered**: MySQL `wait_timeout` expiry over real hours (simulated with
  `KILL`), savepoints under concurrency, composite primary keys, the
  `scaffold/emit` API (Trial C's ground), and blob/decimal boundary values.

## Cleanup

Two leftover databases from the concurrent-migration and ensure-race harnesses
-- whose processes are killed by design -- were found and dropped, then
re-checked:

```
mysql:   SHOW DATABASES LIKE 'schemata\_test\_%'  -> 0
mariadb: SHOW DATABASES LIKE 'schemata\_test\_%'  -> 0
```

MySQL holds only `information_schema, mysql, performance_schema, sys`.
MariaDB's real data is intact and untouched: `hbw_accounts,
hbw_admin_dashboard, hbw_characters, hbw_commerce, hbw_logistics,
hbw_q224_control, hbw_world, test` plus the system databases. Nothing outside
the trial's own sandbox was written.
