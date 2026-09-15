# Plan: hardening, round 2

The merged result of three further adversarial trials -- D (the new and
changed behaviour), E (composite keys, relationships, migrations at scale,
value fidelity), F (the scaffolder, its guards, and the shipped package) --
run against the **installed package** in sandboxes outside the git tree, on
SQLite 3.53.4, MySQL 8.4.8 and MariaDB 12.3.3.

Individual reports: [`trials/trial-d-newcode.md`](trials/trial-d-newcode.md),
[`trials/trial-e-warehouse.md`](trials/trial-e-warehouse.md),
[`trials/trial-f-scaffold.md`](trials/trial-f-scaffold.md).

## Why

Round 1 closed 20 items. This round was aimed deliberately at what round 1
*changed* (D), at the ground round 1 never reached (E), and at the guards
round 1 *added* (F). Between them the trials produced 15, 10 and 8 findings.
The distribution is what matters.

**Round 1's fixes held where they were tested directly.** The escaping fix is
airtight -- 25 hostile column names compiled clean and round-tripped byte-exact,
with the mangled-name case correctly emitting the explicit `e.prop("first
name", &T::first_name)` form. The advisory lock does not serialise unrelated
schemas and releases on a killed connection. The WAL cold-start retry survived
32 threads and 12 processes on a brand-new file. The comparand guards are
exact at every integer boundary, including the fractional refusal added at the
very end of the round. The collision guard fires on everything constructible,
names both sides, and writes nothing on refusal. All seven real `hbw_*`
schemas -- 116 tables, 1489 columns -- scaffold, compile and diff clean.

**What round 1 did not do is order the diff.** Three trials hit the same
missing dependency sort from four directions: a column dropped before its
index (E), before its foreign key (E), before its `on_update_now` trigger (D),
and tables dropped in name order rather than reverse-creation order (E). On
SQLite two of these wedge the schema permanently -- no option, no retry, no
escape. `creation_order()` already does this topological sort, and is
consulted only for creates.

**Round 1's transaction work introduced two regressions and left one design
hole.** `Scope::commit()` never clears `in_transaction_`, so a
begin/commit/begin sequence is now refused with a message that is factually
false (D9). The refusal message recommends `savepoint()`, which silently loses
tracked work (D7). And `save_within()` cannot tell a second save inside one
transaction from a first save in a new one, so an unpaired `commit_within()`
duplicates a committed row in a *later* transaction (D14). The staging is
correct given correct pairing and has no way to detect incorrect pairing.

**The scaffolder does not hold its own output to the rules the rest of the
library enforces** (F2). It applies the collision guard added in round 1 but
never runs `identifier_problem()` or the `one_of()` rules over what it emits,
so it reports success on legal database schemas the consumer's own
`validate()` will refuse at runtime.

**Two trials found the same defect independently**: `has_work()` skips primary
key columns, so a key change with nothing else pending is silently discarded
(D8, E6). Pursuing E6 further turned up something worse that neither trial
saw: `ChangeTracker::enter` re-captures the snapshot on re-registration,
defeating the protection `apply_rest` explicitly documents.

## Verification

20 of the 33 items below were **confirmed statically against the source**
before this plan was written, independently of the trials' runs -- items 1, 2,
3, 4, 8, 9, 10, 11, 12, 13, 15, 16, 18, 19, 21, 22, 23, 24, 25 and 27. The
trial files note each one in place. The remainder rest on the trials' runs: items
5, 6, 7, 14, 17, 20 and 26, plus the tier-5 documentation items, which are
judgements rather than claims about code.

One trial attribution was corrected: Trial E blamed the `has_work()` gate for
its `remove()` finding. That is not the cause, and the real one (item 4) is
materially more serious.

## What this plan does not include

Behaviour the trials correctly attributed to the servers rather than the
library, recorded in the trial files: MySQL/MariaDB stripping trailing spaces
from `ENUM` members; `-0.0` lost on SQLite and MariaDB but kept on MySQL;
astral characters in `ENUM` values being unreadable through utf8mb3
`information_schema` on both servers. Also excluded: Trial D's
`t14_deadlock.cpp`, which did not reproduce because InnoDB consistently chose
the other session as victim.

---

## Ordering

Severity first, then cost. Within a tier the cheapest fix first, because every
one of these needs a regression test that fails without it.

### Tier 1 -- data corruption and loss

| # | Finding | Severity | Engines | Sources | Status |
|---|---|---|---|---|---|
| **1** | Destructive operations carry no dependency ordering: column dropped before its index, its FK, or its `on_update_now` trigger; tables dropped in name order | permanent wedge | all | E-1a/b/c, D-4 | **done** |
| **2** | `Transaction::commit()` cannot tell a real COMMIT from a no-op; DDL inside a `Scope` implicitly commits, then the retry duplicates the row | duplicate rows, silent loss | mysql, mariadb | D-1 | **done** |
| **3** | Nested-transaction refusal is per-`Context`, not per-connection -- a bare `Transaction` or a second `Context` walks past it | duplicate rows | mysql, mariadb | D-2 | **done** |
| **4** | `ChangeTracker::enter` re-captures the snapshot on re-registration, so `remove()` after a key change deletes the wrong row or none | silent data loss | all | E-6 (cause corrected) | **done** |
| **5** | Unpaired `save_within()` merges into stale staging and duplicates a committed row in a *later* transaction | duplicate rows | all | D-14 | **done** |
| **6** | Savepoints under a `Context` transaction silently lose tracked work -- and the nesting refusal recommends them | data loss | all | D-7 | **done** |
| **7** | Retrying a rolled-back parent+child scope writes a stale foreign key: wrong parent on SQLite, permanently stuck on the MySQL family | silent wrong result | all | D-3 | **done** |
| **8** | NaN into a nullable `double` is silently stored as NULL; the non-nullable case blames NOT NULL | silent data loss | sqlite | E-5 | **done** |

### Tier 2 -- silent wrong results and phantom drift

| # | Finding | Severity | Engines | Sources | Status |
|---|---|---|---|---|---|
| **9** | `has_work()` skips primary key columns, so a key-only change is discarded and `save_changes()` reports success | silent wrong result | all | D-8, E-6 | **done** |
| **10** | A mixed-case table name never matches the folded name the server stored: permanent drift, and `ignore_fingerprint` throws 1050 | phantom drift + crash | mysql, mariadb | E-2 | **done** |
| **11** | `identifier_problem()` does not validate UTF-8; MySQL truncates the ill-formed name and the diff never converges | phantom drift | mysql | F-3 | **done** |
| **12** | Floating-point columns take no comparand guard at all -- `f32 == 1e-300` becomes `f32 = 0` | silent wrong result | all | D-10 | **done** |
| **13** | The scaffolder emits models its own `validate()` rejects: control characters, trailing spaces, `one_of()` values with quotes or backslashes | silent wrong result | all | F-2 | **done** |
| **14** | `SnapshotColumn::allowed` does not decode `\n` and `\r` in `ENUM` DDL, reporting a value the server will not accept | silent wrong result | mysql, mariadb | F-4 | **done** |
| **15** | `Context` accepts a temporary `Model` where `ChangeTracker` deletes it; `ensure_schema()` then silently does nothing | latent UAF | all | E-3 | **done** |

### Tier 3 -- blocked work and build breaks

| # | Finding | Severity | Engines | Sources | Status |
|---|---|---|---|---|---|
| **16** | A column named `NULL` generates uncompilable C++; `<windows.h>` widens this to `interface`, `small`, `min`, `max` | build break | all | F-1 | **done** |
| **17** | An existing SQLite trigger holding the generated name blocks `ensure_schema()` permanently; `drop_extra_tables` does not rescue it | blocked | sqlite | D-5 | **done** |
| **18** | `max_length()` on a blob is never promoted out of `VARBINARY(n)`; the server refuses the DDL above 65532 | blocked | mysql, mariadb | D-6 | **done** |
| **19** | `find_package(Schemata)` hard-requires MySQL *and* MariaDB for a SQLite-only consumer, and every `COMPONENTS` name fails | packaging | all | F-6 | **done** |

### Tier 4 -- guards, messages and consistency

| # | Finding | Severity | Engines | Sources | Status |
|---|---|---|---|---|---|
| **20** | `SqliteOptions::wal = true` makes a read-only database file unopenable | usability | sqlite | D-13 | **done** |
| **21** | `Scope::commit()` does not clear `in_transaction_`, so begin/commit/begin is refused with a false message | usability | all | D-9 | **done** (fell out of item 3) |
| **22** | Non-ASCII identifiers are mangled per byte, so any two same-length non-ASCII names in one table are refused outright | false positive | all | F-7 | **done** |
| **23** | `--namespace` and `--context` are pasted into generated C++ unvalidated -- an injection channel from a CI variable | injection | all | F-5 | **done** |
| **24** | `lock_timeout_seconds < 0` waits forever on MySQL and fails instantly on MariaDB | usability | mysql, mariadb | D-11 | **done** |
| **25** | `find()` bypasses the comparand guard that `where()` applies to the same mistake | consistency | all | D-15 | **done** |
| **26** | `validate()` accepts any table or column name while `Collations::add` demands a bare word | consistency | all | E-8 | **done** (documented; the rules differ by design) |
| **27** | CLI errors from library exceptions carry a doubled `schemata: schemata: ` prefix | usability | all | F-8 | **done** |

### Tier 5 -- documentation and design decisions

| # | Finding | Severity | Engines | Sources | Status |
|---|---|---|---|---|---|
| **28** | `.decimal(precision, scale)` is not honoured on SQLite and the header carries no caveat, unlike its neighbours | docs | sqlite | E-4 | **done** (documented; not enforced on SQLite by design) |
| **29** | A savepoint outside a transaction commits on the MySQL family and rolls back on SQLite | docs | all | E-7 | **done** (`Context::savepoint()` refuses; raw call documented) |
| **30** | A hand-edited `on_update_now` trigger with the right name is invisible to `verify_schema()` | docs | sqlite | D-12 | **done** (fixed, not merely documented) |
| **31** | A composite-keyed table is fully usable alone and completely inert relationally; no single doc comment says so | docs | all | E-9 | **done** (documented) |
| **32** | No optimistic concurrency: an `UPDATE`/`DELETE` matching zero rows is not reported, where EF Core raises | docs | all | E-10 | **done** (documented) |
| **33** | Astral characters in `ENUM` values cannot be read back through utf8mb3 `information_schema`, so the round trip closes on a model that is wrong about reality | docs | mysql, mariadb | F (attribution) | **done** (guard already present; documented) |

---

## Notes on the tier-1 items

**Item 1 is one fix, not four.** `build_diff` appends `diff_columns`,
`diff_indexes`, `diff_triggers` and `diff_foreign_keys` in that order
(`src/schema/differ.cpp:1010-1013`) and nothing re-sorts afterwards; extra
tables are appended in `actual.tables` order at `:1030`. The fix is a
dependency sort over the operation list before it is applied, plus reverse
creation order for `drop_table` -- `creation_order()` at `:876` already does
the topological half and is called only for creates, at `:952`. On the MySQL
family, a `DROP INDEX` whose index the engine removes implicitly with its last
column must additionally be suppressed.

**Items 2, 3 and 5 all reduce to the same missing fact**: nothing on
`driver::Connection` knows whether a transaction is open. `in_transaction_` is
a `Context` member consulted in exactly two places
(`include/schemata/context/context.h:187` and `:251`). Moving that state onto
the connection fixes the nesting refusal (3), lets `Transaction::commit()`
raise instead of no-op (2), and gives `save_within()` the generation token it
needs to detect an unpaired resolve (5). It also makes item 21 fall out.

**Item 4 defeats a protection the code believes it has.** `apply_rest` deletes
by `entry.snapshot` rather than the live entity and says why at
`src/query/tracker.cpp:185-187` -- *"a key changed on a tracked entity would
otherwise address a different row entirely, and delete it"*. But `enter()`
(`:40-51`) overwrites that snapshot whenever an already-tracked entity is
re-registered, which is exactly what `remove()` does. Keep the original
snapshot, or refuse when the re-captured key differs from the one held.

**Item 9 is reached through item 4's neighbour.** The guard in
`update_statement` (`src/sql/dml.cpp:128-136`) is correct and well worded; it
is simply never called, because `has_work()` (`src/query/tracker.cpp:73-88`)
skips `column.primary_key` in its per-column loop. Counting key columns as
work is the whole fix.

**Item 8 is an asymmetry inside one function.**
`src/drivers/sqlite/sqlite_driver.cpp:129` calls `sqlite3_bind_double`
unguarded, three lines after the `uint64` range check at `:119` whose message
is the best in the library. The same shape of check is what is missing.

---

## Notes on the tier-3 items

**Item 16's list cannot be complete, and says so.** A keyword is a fact about
C++ and that set is exhaustive; a macro is whatever the consumer's headers
defined. The set added covers the C and C++ standard libraries, `<windows.h>`
and the compilers' non-strict predefines, which is where the collisions that
actually happen come from. Two decisions worth keeping: only *object-like*
macros are escaped, because a function-like one expands only before a `(` and
`std::string assert{};` is a perfectly good member; and the same list applies
on every platform, because a generated header whose member names depend on
where it was produced is a header that cannot be checked in.

**Item 17 is reclaimed rather than forced.** `DROP TRIGGER IF EXISTS` before
every `CREATE TRIGGER` would have unwedged it in one line, and nobody would
ever have seen what it took away. Instead the snapshot now records a trigger's
name as well as its text, the differ can see which table is holding the name,
and it emits a named destructive `drop_trigger` that appears in the plan and
in `verify_schema`. A rebuild of the holding table is stopped from replaying
the same trigger straight back afterwards.

**Item 18 is one cut-over written in two units.** `max_varchar_length` is
16383 characters and `max_varbinary_length` is 65532 bytes: the same
65535-byte row, at utf8mb4's four bytes a character, less the length prefix
and the null flag. The old blob path had no cut-over at all below 65536, so
`max_length(65535)` -- the number a caller reaches for, since it is the
library's own `max_text_length` -- rendered as `VARBINARY(65535)`, which both
servers refuse. Five places shared the wrong constant: the renderer, the
`renders_as_lob` test that governs defaults and index prefixes, `validate()`'s
fixed-length check, the differ's `comparable_length`, and the manage-time
default guard. Changing the renderer alone would have traded a blocked schema
for permanent drift.

**Item 19 needed the export split, not just the config.** Setting
`Schemata_<comp>_FOUND` fixes `COMPONENTS` being refused, but a single targets
file still names every client library in every archive's link interface, so
reading it at all is what forces the consumer to find them. One export set per
archive is what lets an unrequested engine go unread. Verified by linking and
running a consumer against a full install with both client find-modules
disabled outright -- a REQUIRED `find_package` for a disabled module is a hard
error, so it configures only if the config genuinely never asks.

**Found while fixing item 17, and fixed with it.** `diff_triggers` walked the
model's columns and skipped any the snapshot did not have, so a column being
*added* in that same run never got the trigger standing in for its
`on_update_now`. The column arrived without the clause it was declared with,
`ensure_schema()` reported success, and a `verify_schema()` immediately
afterwards -- the documented deploy gate -- reported drift on a schema that had
just been applied. It healed on the next run, which is worse rather than
better: nothing about the first run said anything was left over. SQLite only,
since the MySQL family writes the clause into the column definition.

---

## Notes on the tier-4 items

**Item 22 was narrowed after the first attempt overshot.** Escaping every
non-identifier code point turned `user-name` into `u00002Dname`, which made
every ordinary name worse to fix a problem ASCII never had. ASCII punctuation
keeps the underscore it has always had; only code points at or above U+0080
are spelled out. Two names differing only in punctuation still collide, and
the collision guard still says so -- that part was never the defect.

The escape is six hex digits with no separator, and that is load-bearing
rather than tidy: any separator would be an underscore, and one landing beside
a real underscore in the name would produce `__`, which C++ reserves to the
implementation everywhere.

**Item 24 is clamped, not refused.** Zero already means "do not wait", which
is the documented shape for a deploy that would rather retry, and it is the
reading both engines share. Refusing a negative value outright would turn a
MySQL deploy that has been running for months into a hard failure over an
arithmetic slip that never mattered there. The failure message now reports the
value actually used, which is what made `within -1s` such a good tell.

**Item 25 needed a runtime twin of a compile-time guard.**
`where(col(&User::id) == 1.5)` knows the member's C++ type; `find<User>(1.5)`
cannot, because a key converts by shape so that `find<User>(7)` works whether
the column is int32 or int64. `require_key_representable` dispatches on the
declared `ColumnType` and calls the same `require_representable` with the same
messages, so the two paths now disagree about nothing. Returning `nullopt` was
the worst available answer: it is exactly what a row that is not there looks
like.

**Item 26 is documentation, and deliberately not a code change.** The finding
reads as a hole -- `validate()` accepts `ev"il; DROP TABLE item; --` while
`Collations::add` refuses a space -- and the tempting fix is to make identifier
names bare words too. That would refuse names real databases hold and that
scaffold perfectly well today. The rules differ because the surfaces differ:
an identifier is quoted by delimiter doubling, which is the complete escape in
both families, so its rule only has to cover what the server will refuse; a
collation cannot be portably quoted at all, so there the rule is the whole
defence. Both doc comments now say this, and a test pins the behaviour so the
"fix" cannot be applied by accident. Its test therefore guards a future
regression rather than proving a present one -- the only item in this plan
where that is true.

**Item 24's proof is a hang.** With the clamp removed, the MySQL suite does
not fail -- it stops, inside `GET_LOCK`, for ever. That is the finding exactly
as reported, and it is why the verification for this one was run per engine:
MariaDB fails fast with `within -1s` and can be asserted on, MySQL has to be
observed and then killed.

---

## Notes on the tier-5 items

Tier 5 was classified as documentation. One of the five turned out not to be.

**Item 30 was fixed rather than documented, because it was an attestation
hole.** The reader recognised the `on_update_now` trigger by its name alone,
so replacing the library's trigger with one of the same name and any body at
all made the schema read clean for ever: `verify_schema()` -- the documented
deploy gate -- attested a database in which the column that was supposed to
update itself never did, while an arbitrary statement ran on every UPDATE.
That is the worst shape a check can fail in. Not a wrong answer, but a
confident right one about something it never looked at, in the one function
this library offers as proof that a schema is what the model says.

Comparing the body is safe here in a way it would not be for a hand-written
object: the trigger is generated, and SQLite stores `CREATE TRIGGER` text
exactly as given, so the comparison is against a string this library wrote --
verified byte-identical before the change was made. The one thing that
rewrites it is `ALTER TABLE ... RENAME`. This paragraph originally said a
trigger moved to a renamed table is not that table's trigger any more and
item 17 handles it; round 3 item 18 (H8) showed otherwise -- a model that
follows an out-of-band rename was attested clean while its trigger still
wrote to the old name. The reader now recognises the carried trigger by its
body and has it replaced. A mismatched body is now reported as no clause at all and the differ
drops and recreates it, which needed `diff_triggers` walking the snapshot's
triggers as well as the model's columns: a hijacked trigger belongs to no
model column, so nothing driven from the model could see it.

**Item 28 is documented and deliberately not enforced.** SQLite has affinities
rather than types, so `.decimal(12, 4)` is a spelling there and not a rule:
1.00005 stays 1.00005 where the MySQL family rounds it to 1.0001, and 1e9 is
stored where the MySQL family refuses it with 1264. Schemata could round on
bind to match, and does not. That would have the library rewrite a value the
caller supplied, on one engine only, to satisfy another engine's rules -- a
claim about the data that only its owner can make. The doc now says so
bluntly, names the boundary cases, and points at storing minor units in an
integer column, which means the same thing everywhere.

**Item 32 is documented and not closed.** EF Core raises on an UPDATE that
matches no row; Schemata returns normally. The obvious cheap check -- treat
zero affected rows as a lost update -- is not portable: the MySQL family
reports rows *changed* rather than rows *matched*, so a row that is present
and already holds the new values reports zero there and one on SQLite.
Closing it properly means a version column, which is a feature. The doc says
what is not promised, why the cheap version is unavailable, and how to get
the guarantee from the model you already have.

**Every documentation claim added here has a test behind it.** The composite
key's three refusals, the astral enumeration value, the decimal divergence per
engine, and the silent zero-row write are all asserted, including the halves
that must keep working -- a composite-keyed table alone still validates
clean, and an astral value in an ordinary text column is untouched. A doc
comment nothing checks is a doc comment that goes stale, and two of these are
about money and lost writes.
