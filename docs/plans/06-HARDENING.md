# Plan: hardening

The merged result of three adversarial trials -- A (inventory), B (SaaS event
platform), C (CMS and the reverse-engineering round trip) -- run against the
**shipped package** in sandboxes outside the git tree, on SQLite, MySQL 8.4.8
and MariaDB 12.3.3.

Individual reports: [`trials/trial-a-inventory.md`](trials/trial-a-inventory.md),
[`trials/trial-b-platform.md`](trials/trial-b-platform.md),
[`trials/trial-c-cms.md`](trials/trial-c-cms.md).

## Why

The trials were asked to break the library, and between them they produced 12,
8 and 14 findings. What matters is not the count but the distribution:

**The core held.** Schema evolution converged after one apply at every step on
every engine. The migration lock holds across real processes with a
non-idempotent backfill. The change tracker was correct across 5000 tracked
inserts, and catches a mutated primary key rather than emitting a wrong
`WHERE`. 30 000-row volume tests agreed with hand-written oracles. No SQL
injection was found by any trial, against any engine, with any payload --
D8's structural claim about quoting and collation holds exactly as written.
The headline round trip -- model, ensure, read, scaffold, compile, verify --
closes with zero drift on all three engines.

**The edges did not.** Every serious finding is at a boundary the design
documents never quite claimed: a pool destroyed while a thread waits in it, a
tracker baselined at the wrong moment, a transaction nested by accident, a
length compared against a column that cannot report one, a database name
written into a C++ string literal.

**Three trials hit the same packaging defect independently**, and none of them
could build against the shipped package without hand-written workarounds. That
is the single most reported problem here.

## What this plan does not include

Findings the trials attributed to their own harnesses, and one unreproducible
hang that Trial B investigated and declined to report. Both are recorded in
the trial files rather than here.

---

## Ordering

Severity first, then cost. Within a tier, the cheapest fix first, because
every one of these needs a regression test and the tier-1 items are all small.

| # | Finding | Severity | Engines | Sources | Status |
|---|---|---|---|---|---|
| **1** | Pool destroyed under a waiter -- access violation | crash | all | B-D1 | **done** `2be4224` |
| **2** | `save_changes()` in a transaction baselines before commit | data loss | all | B-D2 | **done** `0be2eb7` |
| **3** | Nested transactions implicitly commit the outer | data loss | mysql, mariadb | B-D3 | **done** `0be2eb7` |
| **4** | Float comparands skip the range guard | UB, wrong deletes | all | C-4 | **done** `087685b` |
| **5** | Scaffolder writes metadata into C++ unescaped | injection, mismap | all | C-1 | **done** |
| **6** | Shipped package is not self-contained | blocker | all | A-9, B-D7, C-13 | **done** `9116342` |
| **7** | Scaffold binary is never installed | blocker | all | (found in review) | **done** `9116342` |
| **8** | `one_of()` + `max_length()` never converges | phantom drift | mysql, mariadb | C-2 | **done** |
| **9** | Named UNIQUE indexes lost in round trip | phantom drift | all | C-6 | **done** |
| **10** | SQLite `on_update_now()` unmodelled end to end | silent drift | sqlite | A-11, B-D4, C-7 | **done** |
| **11** | `ensure_schema()` takes no cross-process lock | startup crash | mysql, mariadb | B-D6 | **done** |
| **12** | SQLite pool cold start races on `PRAGMA journal_mode=WAL` | startup failure | sqlite | B-D5 | **done** |
| **13** | Case-sensitivity gaps in `validate()` | failed migration | all | A-1, C-11 | **done** |
| **14** | Scaffolder emits non-compiling / colliding C++ | build failure, lost table | all | C-5 | **done** |
| **15** | `verify_schema` does not validate; `ensure_schema` does | inconsistency | all | C-9 | **done** |
| **16** | `identifier_problem` counts bytes, servers count characters | false refusal | mysql, mariadb | C-10 | **done** |
| **17** | ENUM `\\` not un-escaped by `read_schema` | wrong API result | mysql, mariadb | C-8 | **done** |
| **18** | 4-byte UTF-8 in metadata drifts permanently | red gate | mysql, mariadb | C-12 | **done** |
| **19** | `int8_t`/`uint8_t` columns cannot be compared | usability | all | C-13 | **done** |
| **20** | Documentation corrections | docs | -- | A, B-D8, C-14 | **done** |

Items 1, 2, 3, 4, 5, 6, 8 and 11 were **confirmed statically against the
source** during the merge; the rest stand on the trials' reproductions.

Tier 1 is fixed. Each regression test was checked against
the unfixed source first: item 1's takes the runner down with an access
violation, items 2 and 3 fail on all three engines, and item 4's fails on its
first assertion. Full suite after the fixes, against SQLite, MySQL 8.4.8 and
MariaDB 12.3.3: **735 passed, 0 failed, 0 skipped**.

Item 4 grew a second half afterwards. A **fractional** comparand against an
integral column was left alone at first -- it is what the cast itself does,
and refusing it rejects code that compiles today -- but it is the same defect
one step quieter: `view_count < 10.5` becomes `< 10` and stops matching the
10 the written predicate includes. Nothing is out of range and nothing is
undefined; the query just means something else. An integral column now takes
whole numbers only, whatever type they arrive as, so `count == 5.0` still
works and `count == 5.5` does not.

---

## Tier 1 -- crash and data loss

### 1. `ConnectionPool::acquire()` reads its state after the pool dies

`src/context/pool.cpp:141`. `acquire()` dereferences the **member** `state_`
throughout its loop, including after blocking at `state_->available.wait_until`
(line 199). A waiter holds no lease, so when the pool is destroyed nothing
owns the state and the woken thread reads a destroyed object. 10 access
violations in 10 runs, engine-independent. `~ConnectionPool() = default`
(line 139) also never notifies, so waiters are not woken at all.

The header promises *"the shared state is kept alive by the leases
themselves"*. The one participant that cannot hold a lease is the one waiting
for it.

**Fix.** `auto state = state_;` as the first statement of `acquire()`, and
every `state_->` below it becomes `state->`. Add `available.notify_all()` to
`~ConnectionPool()`, which means giving it a body. The copy fixes the
lifetime; the notify fixes the stall.

**Regression test.** `test_pool_destroyed_under_waiter` -- fill a pool of 1,
block a thread in `acquire()`, destroy the pool, join. The waiter must return
or throw, not fault, and must not wait out its full `checkout_timeout`.

### 2. `save_within()` baselines on success, before the caller's commit

`src/query/tracker.cpp:255`. `apply_all` then `rebaseline()` unconditionally.
If the caller's transaction later rolls back, entities are left tracked as
`unchanged` carrying an identity the server no longer has. The natural retry
emits an `UPDATE` matching nothing **and reports success**. The insert can
never be re-issued.

The function's own comment reasons about the path where the *save* throws, and
never about the path where the save succeeds and the *transaction* rolls back.

**Fix.** The baseline belongs to the commit, not the save. `save_within` holds
the applied entries pending; `Context::Scope::commit()` baselines them; the
`Scope` destructor drops them on rollback. This makes `Scope` and the tracker
aware of each other, which they currently are not -- the larger of the tier-1
changes, and worth doing carefully.

**Regression test.** `test_tracker_not_baselined_until_commit` -- insert
inside a scope, roll back, assert the entity is still pending as an insert and
that a retry issues an `INSERT` and produces a row.

### 3. `Scope` neither refuses nor restores nesting

`include/schemata/context/context.h:197` sets `in_transaction_ = true` without
checking it, and line 207 clears it unconditionally. So an inner scope ending
convinces the Context it is no longer in a transaction, and the next
`save_changes()` opens another one -- which MySQL and MariaDB treat as an
implicit commit of everything outstanding. The outer transaction's own work
survived its own rollback. SQLite refuses outright.

The comment at line 192 states the assumption -- *"which neither engine would
nest anyway"* -- which is true of SQLite and false of the MySQL family.

**Fix.** Throw from `Scope`'s constructor when `in_transaction_` is already
set, naming the outer scope; restore the previous value in the destructor
rather than clearing. Real nesting, if ever wanted, is savepoints underneath
-- already implemented and tested clean.

**Regression test.** `test_nested_transaction_refused` on all three engines,
plus an assertion that the outer transaction's work does not survive its
rollback.

### 4. Float comparands bypass `require_representable`

`include/schemata/sql/expr.h:217`. The guard is
`if constexpr (std::integral<Wanted> && std::integral<Given> ...)`, so a
`double` or `float` falls through to the bare `static_cast<Wanted>` at line
244. Out-of-range floating-to-integral conversion is undefined behaviour, and
it reaches `remove()`: `remove(views > 3.0e9)` deleted 4 rows of 4.

The function's doc comment describes this exact hazard for the integer case.

**Fix.** Extend the guard to floating `Given` with integral `Wanted`: reject
NaN, reject infinities, reject anything outside the destination range, with
the message already written.

**Regression test.** `test_float_comparand_out_of_range` -- NaN, +/-inf, 3e9
against int32, -1 against uint32, each expecting `query_build_error`.

---

## Tier 2 -- the package cannot be consumed

### 5. The scaffolder writes database metadata into C++ literals unescaped

`src/scaffold/emit.cpp` writes a database-sourced value into a string literal
at lines 161 (`one_of` values), 190 (collation), 387 (table name), 402 (column
name), 422 (index name) and 441 (FK constraint name). **Exactly one escapes**
-- line 207, `default_sql`. That asymmetry is what marks it an oversight.

A column named `a", &model::Victim::id); std::puts("INJECTED"); e.prop("b`
produces a header that compiles and executes. The variant that needs no
attacker is worse: `a\b` emits `e.prop("a\b")`, which compiles and maps a
**different column** (`615c62` -> `6108`).

This is a third boundary. The SQL boundary held against everything all three
trials threw at it; nothing guards metadata flowing into generated *source*.

**Fix.** Escape at all six sites -- factor out the escaper already at line
200. Then refuse outright what cannot be honestly represented, as collations
already are: a column name containing a newline should stop the scaffold with
a diagnostic, not produce a header.

**Regression test.** `test_scaffold_escapes_metadata` -- a table whose column
names carry `"`, `\`, newline and tab; assert the emitted text is a valid C++
literal and round-trips to the original byte sequence.

### 6. The shipped CMake package is not self-contained

Reported independently by **all three trials**, and the only finding that was.

```
CMake Error at .../SchemataTargets.cmake:97 (set_target_properties):
  The link interface of target "Schemata::mariadb" contains: MariaDB::client
  but the target was not found.
```

`SchemataConfig.cmake` is `PACKAGE_INIT` + `include(SchemataTargets.cmake)` +
`check_required_components`, with no `find_dependency()` for the imported
targets its own export references, and the package ships no find-modules. Every
trial had to declare `MySQL::client` and `MariaDB::client` by hand to link.

Distinct from the `EXPORT_NAME` defect already fixed in `e4a3bf8` -- that one
made the target names wrong, this one makes their dependencies unfindable.

**Fix.** Install the find-modules the build already uses and
`find_dependency()` them from `SchemataConfig.cmake.in`, guarded by which
engines were actually built. Note this is the one place the "never ship vendor
files" rule needs care: shipping a *find-module* is not shipping a vendor
library -- it locates what the implementer supplied.

**Regression test.** The `find_package` consumer smoke test added for
`e4a3bf8`, extended to configure and **link** each engine archive. In-tree
tests cannot reach this class of defect; only a real consumer build can.

### 7. The scaffold binary is never installed

`src/CMakeLists.txt:196` installs `${_schemata_targets}` and
`${_schemata_vendor_targets}` -- the four archives -- and nothing else. There
is no `install(TARGETS schemata_scaffold)` and no `RUNTIME DESTINATION`
anywhere in the project. `SCHEMATA_BUILD_SCAFFOLD` also defaults to
`SCHEMATA_STANDALONE`, so a project consuming Schemata never even builds it.

The tool itself is fine. Built in-tree it works exactly as documented:

```
$ schemata scaffold --from mariadb://root@localhost:3307/hbw_characters --out ... --dry-run
would write 15 file(s) for 14 table(s):
  AuctionListing.h  Character.h  CharacterItem.h  ...  Schema.h
```

But `cmake --install` yields headers, archives and CMake config with no
`schemata` executable, so the scaffolding workflow -- point it at a database
you already have, get entities -- is unavailable to anyone who installs the
package. Scaffolding from a live connection is one of the project's stated
reasons to exist.

**Fix.** Install the target with a `RUNTIME DESTINATION`, and decide
deliberately whether `SCHEMATA_BUILD_SCAFFOLD` should default ON for a
consuming build or stay opt-in with the install rule active only when built.
It links every engine that was built, which is the one argument for keeping it
opt-in.

**Regression test.** Extend the consumer smoke test to assert the installed
tree contains the executable and that `--version` runs from it.

---

## Tier 3 -- phantom drift

Each of these produces a diff that cannot be applied, against a database that
already matches -- the failure mode the project names as central.

### 8. `one_of()` with `max_length()` never converges

`src/schema/differ.cpp:41`. `comparable_length` folds a length away for a
column rendering as `TEXT` but has no case for one rendering as `ENUM`. The
model keeps 16, the reader reports none, and the differ emits a destructive
`MODIFY` on every run -- four passes, drift=1 every time. `verify_schema` as a
deploy gate can never pass, and `ensure_schema` rebuilds the table at every
startup.

Trial C nominated this as the first thing to fix, on the grounds that it is a
one-line idiom taken from the documentation's own examples.

**Fix.** Fold the length to `nullopt` when `allowed` is non-empty, in the same
shape as the existing `TEXT` case. Folding beats refusing in `validate()`,
because the length is harmless and meaningful on SQLite.

**Regression test.** `test_enum_with_max_length_converges` -- ensure twice,
assert the second produces no operations, on all three engines.

### 9. Named UNIQUE indexes are lost in the round trip

Found against real production tables (`hbw_logistics.challenges`,
`hbw_world.drop_balance_profiles`). `UNIQUE KEY uq_challenge_name (name)`
scaffolds to `.unique()`, losing the name. Diffed back against the database it
came from, it produces both a destructive create and a destructive drop, so
`ensure_schema` refuses the whole diff. All three engines. This is the round
trip failing on ordinary real input.

**Fix.** Either emit a named single-column unique index rather than `.unique()`
when the live index has a non-default name, or teach the differ to treat a
single-column unique index as equivalent to a column-level `unique()`
regardless of name. The first is more honest; the second is more forgiving of
hand-written models. Probably both.

**Regression test.** `test_named_unique_index_round_trip` -- create, read,
scaffold, diff, assert zero operations.

### 10. SQLite `on_update_now()` is unmodelled end to end

Reported by all three trials, each finding a different half:

- the **reader** leaves `SnapshotColumn::on_update_now` false though it keeps
  the trigger text in `SnapshotTable::triggers` (A-11, C-7)
- the **differ** compares it in neither direction (B-D4)
- the **scaffolder** therefore emits no `.on_update_now()` (C-7)

Both directions are silent. A model declaring the clause against a plain table
gets no trigger and no drift; a model omitting it against a triggered table
leaves the trigger in place, silently overwriting writes to that column. MySQL
and MariaDB are correct in both directions.

**Fix.** Recognise the trigger shape the library itself emits when reading, so
the snapshot carries `on_update_now`, and let the differ compare it. The
generated trigger has a known form, so this is pattern-matching what Schemata
wrote, not parsing arbitrary SQL. A trigger that does not match the shape
should stay in `triggers` and be preserved, as now.

**Regression test.** `test_sqlite_on_update_now_round_trip`, both directions:
declared-but-absent must create, present-but-undeclared must drop.

### 11. `ensure_schema()` has no cross-process lock

`GET_LOCK` appears only in `src/schema/migrate.cpp:468`. `migrate()` holds an
advisory lock for its whole run and `migrate.h:144` explains why at length;
`ensure_schema()` takes nothing, while being advertised as cheap enough to
leave on in production -- which is precisely the configuration that runs it on
every replica at once. Two of three replicas threw, with a raw
`Table 'tenants' already exists (mysql 1050)`. The end state is correct, so
this is a startup crash, not corruption.

**Fix.** Take the same advisory lock `migrate()` uses, named after the schema.
The machinery exists; it needs applying at the second call site.

**Regression test.** `test_ensure_schema_concurrent` -- N threads or processes
calling `ensure_schema` on one fresh database, asserting none throws.

### 12. SQLite pool cold start races on `PRAGMA journal_mode=WAL`

9 to 12 of 20 rounds fail with eight threads opening a fresh file. A 20-second
`busy_timeout` does **not** help -- SQLite does not run the busy handler for a
journal-mode switch. `wal = false` is clean. Recurs only on a database file
not yet in WAL mode, so it is a cold-start and first-deploy failure. Escapes
as `query_error` where `connection_error` belongs.

**Fix.** Retry the pragma on `SQLITE_BUSY` with a short backoff, or serialise
the first-connection pragma within the pool. Classify the escape as
`connection_error`.

**Regression test.** `test_sqlite_pool_cold_start` -- N threads against one
fresh file, asserting no failures.

---

## Tier 4 -- correctness at the edges

### 13. Case-sensitivity gaps in `validate()`

Trial A found it for identifiers generally (A-1); Trial C found columns
differing only in case passing `validate()` on every dialect and then failing
the migration with `Duplicate column name 'foo'` on MySQL and SQLite alike.
`Model::validate` is documented to catch *"duplicate columns ... that would
otherwise surface as a failed migration"*, so this is documented behaviour not
delivered. Related: MariaDB refuses a 4-byte character in an identifier
outright (error 1300) while `validate(Dialect::mariadb)` accepts it.

**Fix.** Compare names case-insensitively when checking for duplicates, on
every dialect, since no supported engine allows two columns differing only in
case.

**Regression test.** `test_validate_case_only_duplicates` across all dialects.

### 14. The scaffolder emits non-compiling and colliding C++

Three distinct collisions: column names differing only in non-identifier
characters collapse to one member (`a.b`, `a b`, `a-b` all become `a_b`);
tables that singularise alike produce two `GeneratedFile`s with the **same
path** (`page` and `pages` both give `Page.h`), so writing loses one and the
context header includes, declares, specialises and registers it twice -- the
duplicate `add<T>()` being a documented no-op, one table ends up **silently
unmapped** even after the build is fixed by hand; and `Options::context`
colliding with an entity name does the same.

The docs claim collision protection, but that is the CLI's overwrite guard,
which does not cover duplicate paths produced inside one `emit()`.

**Fix.** Detect collisions in `emit()` -- member names within an entity,
`GeneratedFile::path` across the set, and the context name against all of them
-- and either disambiguate deterministically or refuse with a diagnostic
naming both tables. Refusing is better: a silently unmapped table is the worst
outcome available.

**Regression test.** `test_scaffold_collisions` -- the three cases above.

### 15. `verify_schema` does not validate, `ensure_schema` does

A database whose ENUM holds a quote or backslash can be read, scaffolded
correctly, attested by `verify_schema` as a perfect match, and then refused by
`ensure_schema` with *"the model has 1 problem(s)"*. Two entry points, two
answers about the same model.

**Fix.** `verify_schema` validates too, and reports the problems as drift it
cannot assess rather than returning clean.

**Regression test.** `test_verify_and_ensure_agree`.

### 16. `identifier_problem` counts bytes where the servers count characters

A 64-character, 128-byte identifier is accepted by both servers and refused by
Schemata. `core/identifier.h` says "64 **characters**" while
`max_identifier_length` is documented and implemented in bytes. Scaffolding a
real database with such a column produces a model `ensure_schema` then
refuses.

**Fix.** Count UTF-8 code points for the MySQL family. Decide and document
what SQLite's limit is -- it has none worth enforcing.

**Regression test.** `test_identifier_length_counts_characters`.

### 17. `read_schema` does not un-escape `\\` in an ENUM definition

The server stores `c\d` (3 bytes); `read_schema` reports `c\\d` (4). A doubled
quote is handled; a backslash is not. `SnapshotColumn::allowed` is public API
returning wrong data. It currently cancels out against finding 5's missing
escaping, which is a coincidence and not a defence -- **fix both together or
the round trip breaks in a new place.**

**Regression test.** `test_enum_backslash_round_trip`, and an assertion that
5 and 17 compose.

### 18. Four-byte UTF-8 in schema metadata drifts permanently

Both servers' `information_schema.COLUMNS.COLUMN_TYPE` is `utf8mb3`, so a
4-byte character in an ENUM member comes back as `?` -- server-side, confirmed
by `SHOW CREATE TABLE` rendering the same, while the stored *value*
round-trips fine. The truncation is not Schemata's; the reaction is. The
result is an un-appliable destructive diff forever, and on a column *name*,
`ensure_schema` throwing on every run. No data loss observed -- the failing
`ADD` aborts the diff before any `DROP`.

**Fix.** Detect a `?` in read metadata where the model has a non-ASCII
character and report it as *"this server cannot describe this identifier"*
rather than as drift. A clear refusal beats a permanently red gate.

**Regression test.** `test_utf8mb4_metadata_diagnosed`.

### 19. `int8_t` and `uint8_t` columns cannot be compared

`detail::is_character_v` classifies `signed char` and `unsigned char` -- which
*are* `std::int8_t`/`std::uint8_t` on MSVC -- as character types, and
`Comparand` excludes them. `prop()` maps them happily, so the column works
until the first predicate, which fails to compile. `int16_t` is fine.

**Fix.** Exclude `char`, `wchar_t`, `char8_t`, `char16_t`, `char32_t` by name
rather than excluding all narrow integer types.

**Regression test.** `test_int8_comparands_compile`.

---

## Tier 5 -- documentation

Each of these is a place the documentation states something the code does not
do. Correcting the docs is the fix unless noted.

- `remove()` claims take/skip/`order_by` are "refused rather than ignored";
  `order_by()` is silently ignored (B-D8). **Refuse it** -- the docs are right
  and the code is wrong. `take(-5)`/`skip(-5)` also pass through with no
  diagnostic.
- `max_varchar_length = 16383` is unusable with any second column; the row cap
  makes 16381 the practical ceiling. The constant's comment overclaims.
- SQLite's `on_update_now` trigger writes three fractional digits; `entity.h`
  says SQLite "writes all six regardless".
- `identifier_problem` refuses a trailing space but accepts a leading one.
- `read_schema` silently excludes views (28 of 82 objects in `hbw_world`);
  the documented exclusions are only bookkeeping and engine-internal tables.
- SQLite's `rebuild_table` operation leaves `SchemaOperation::object` empty.
- On SQLite a `max_length` change alone produces no DDL and no drift, so the
  declared type goes stale. Arguably correct under affinity, but undocumented
  (B and C both noticed).
- `differ.h:112` references a "migration generator (D4)" that does not exist.
- The design hazard Trial B flagged from its own mistake: tracked entities are
  raw pointers with no identity map, so an entity going out of scope while
  tracked produces silent wrong `UPDATE`s rather than a diagnostic. Documented
  as caller UB; worth stating more loudly, and worth considering whether it
  can be detected.

---

## Sequencing

1. **Tier 1** first and alone, each with its test. These are a crash and two
   ways to lose data; nothing else competes.
2. **Tier 2** next -- items 6 and 7 together, since both are the install rules
   and both need the same consumer smoke test to prove. Item 5 belongs here
   because it is the other thing that makes the product unusable as shipped,
   and it must land with item 17.
3. **Tier 3** as one pass over the differ and reader. Items 8, 9 and 10 are
   all "the model says something the reader cannot report", and are likely to
   share a shape.
4. **Tier 4** individually; they are independent.
5. **Tier 5** last, as a single documentation pass, except the `order_by`
   refusal which is a code change.

No fix lands without a regression test, and the tier-2 items need a test that
runs **outside** the source tree -- the defects there are invisible to in-tree
tests by construction, which is how they survived this long.
