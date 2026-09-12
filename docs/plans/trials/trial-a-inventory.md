# Trial A -- warehouse inventory

An adversarial trial against the **shipped package** rather than the source
tree: headers, the four archives and the docs site, consumed through
`find_package(Schemata)` exactly as an implementer would. The trial had no
access to `src/` except to diagnose something it had already reproduced.

Eight entities -- `Warehouse`, `Supplier`, `Product`, `StockLevel`,
`Shipment`, `ShipmentLine`, `PriceHistory`, `AuditEntry` -- using the awkward
corners deliberately: optionals, `decimal` money, timestamp precision, `date`,
`Blob`, an enum stored as text through a custom `ValueConverter`, `one_of()`,
`fixed_length()` hashes, unsigned integers, unbounded text, `on_update_now()`,
a self-referencing foreign key, all three navigation kinds, cascade/restrict/
set-null, and collation aliases. Plus a 77-case type matrix, an identifier
battery, an evolution sequence and a scaffold round trip.

Everything ran against SQLite, MySQL 8.4.8 and MariaDB 12.3.3.

**Verification status.** Findings below are as reported by the trial, with
reproductions it ran and output it captured. Only finding 1's mechanism has
been independently confirmed here so far (see the note under it). The rest are
credible and specific but are not yet reproduced outside the trial -- doing
that is the first step of the fixing work, not a formality.

---

## 1. Any uppercase letter in a table name drifts forever

**MySQL, MariaDB. Phantom drift, then a hard startup failure.**

```
=== mysql : table "Warehouse" ===
ensure #1: applied 2
read_schema() tables: <warehouse>
verify_schema right after ensure_schema: 1 op(s)
   create_table : create table 'Warehouse'
ensure #3 (ignore_fingerprint) THREW: Table 'warehouse' already exists (mysql 1050)
```

The server stores the name folded to lower case; `SchemaSnapshot::find`
compares case-sensitively, so the differ never finds the table it just
created. It proposes creating it again on every run, and the first model
change that invalidates the fingerprint turns that proposal into a statement
that fails.

Column and index names with uppercase are unaffected. SQLite is clean.

**Confirmed here:** both local servers report
`lower_case_table_names = 1`, which is the **default on Windows and macOS**.
On Linux the default is `0`, where names are case-sensitive and this does not
reproduce -- which is why the CI that now passes would never have caught it.
Any Linux deployment that sets `lower_case_table_names=1` for portability is
also affected.

This is the EF Core naming convention, so a PascalCase table name is the
obvious thing for the library's intended audience to write. It is a trap
rather than a corner.

**Shape of the fix.** The same argument as `comparable_collation`: fold both
sides before comparing, on the MySQL family only. Whether to fold
unconditionally or to read `@@lower_case_table_names` and fold only when the
server does is the decision to make -- reading it is more precise and costs
one query at snapshot time.

## 2. `max_length` between the TEXT ceilings never converges

**MySQL, MariaDB. Phantom drift, refused as destructive.**

```
model 100         declared=varchar(100) snapshot max_length=100         drift=0
model 16384       declared=text         snapshot max_length=<none>      drift=0
model 65535       declared=text         snapshot max_length=<none>      drift=0
model 65536       declared=mediumtext   snapshot max_length=16777215    drift=1
model 16777215    declared=mediumtext   snapshot max_length=16777215    drift=0
model 16777216    declared=longtext     snapshot max_length=2147483647  drift=1
model 2147483647  declared=longtext     snapshot max_length=2147483647  drift=0
```

`TEXT` reads back with no length, so `comparable_length` folding the model's
16384..65535 band to nothing makes that band agree. `MEDIUMTEXT` and
`LONGTEXT` read back as their **ceiling**, so only a model naming the ceiling
exactly agrees. Everything in between emits, on every run:

```
alter_column/destructive [probe] alter column 'probe.v': text -> text
  SQL: ALTER TABLE `probe` MODIFY COLUMN `v` MEDIUMTEXT ... NOT NULL
```

A `MODIFY` to the type it already has, classified destructive, so the second
`ensure_schema()` throws.

This contradicts `core/types.h`, which says a column read back as `LONGTEXT`
reports `max_declarable_length` "so the round trip closes". It closes at the
ceilings only.

**Shape of the fix.** `comparable_length` already folds the VARCHAR/TEXT
cut-over; it needs the same treatment for the MEDIUMTEXT and LONGTEXT bands --
fold any model length in a band to that band's ceiling, since that is what the
reader will report.

## 3. NaN written to a nullable double silently becomes NULL

**SQLite. Silent data loss.**

```
=== money on sqlite ===
  *** FAIL: NaN written to a NULLABLE double came back as NULL -- silent data loss
  Inf stored, read back inf
=== money on mysql ===
  NaN into nullable double THREW: Out of range value for column 'maybe' (mysql 1264)
```

`sqlite3_bind_double(NaN)` stores NULL and the driver passes it through
unchecked. On a NOT NULL column it at least surfaces, but as a misleading
`not_null_violation`.

Notably the same driver **does** check the analogous case for `uint64` above
2^63 and refuses it with a good message, so the pattern to follow already
exists a few lines away.

## 4. SQLite cannot add a NOT NULL column to a populated table

**SQLite. Evolution blocked, by both available routes.**

```
[add NULLABLE column to a table with rows]        additive     -> converged
[add NOT NULL column WITH default]                additive     -> converged
[add NOT NULL column WITHOUT default]             destructive
      SQL: ALTER TABLE "add_t" ADD COLUMN "b" VARCHAR(20) NOT NULL
  *** FAIL: Cannot add a NOT NULL column with default value NULL (sqlite 1)
[add NOT NULL column WITHOUT default, EMPTY table]             -> converged
```

`sql/ddl.h` documents this SQLite restriction on `add_column_sql` and says
callers needing it "must rebuild the table instead" -- the differ does not take
that path.

And when another pending change *does* force the rebuild path, the rebuild
fails too:

```
ensure_schema THREW: executing 'INSERT INTO "__schemata_rebuild_evo" ("id","name","num")
  SELECT "id","name","num" FROM "evo"': NOT NULL constraint failed: __schemata_rebuild_evo.extra
```

The rebuild copies only the pre-existing columns into a table whose new column
is NOT NULL with no default. The schema is then wedged: three further
evolution steps all failed on the same statement.

All three MySQL-family cases pass.

## 5. `remove()` silently ignores `order_by()`

**All three engines. Documented contract violated.**

`query.h` says: *"`take()`, `skip()` and `order_by()` are **not** honoured here
and are refused rather than ignored."*

```
ok: take(3).remove() refused as documented
ok: skip(3).remove() refused as documented
rows still 10
*** FAIL: order_by(n).remove() was NOT refused: it deleted 10 row(s), 0 left
```

`QueryPlan::delete_sql` guards on `limit_ || offset_` and never looks at
`orderings_`. A caller who trusts the header believes the call was rejected
when it in fact deleted everything.

## 6. Constraint normalisation is incomplete in two places

**Wrong exception type. `error.h` promises the same logical violation raises
the same C++ type on every engine.**

| Case | SQLite | MySQL / MariaDB |
|---|---|---|
| duplicate unique | `unique_violation` (2067) | `unique_violation` (1062) |
| insert bad FK | `foreign_key_violation` (787) | `foreign_key_violation` (1452) |
| **delete parent with child** | **`constraint_violation`, unclassified (1811)** | `foreign_key_violation` (1451) |
| **value outside `one_of()`** | `check_violation` (275) | **`database_error` (1265)** |
| NOT NULL | `not_null_violation` (1299) | `not_null_violation` (1048) |

`catch (foreign_key_violation&)` misses parent-delete on SQLite; native 1811 is
unmapped although its sibling 787 is. `catch (constraint_violation&)` misses
`one_of` violations on the MySQL family entirely, since 1265 is not in the
constraint branch at all.

Related hazard worth recording: on a server with non-strict `sql_mode`, 1265
is a *warning*, so an out-of-range `one_of` value would silently store `''` --
the MySQL family gets `ENUM` rather than a CHECK, so nothing else stops it.

## 7. `decimal(p, s)` is not enforced on SQLite

**Wrong result across engines, no diagnostic.** `DECIMAL(10,2)`:

| written | SQLite reads | MySQL / MariaDB read |
|---|---|---|
| 1.005 | 1.005 | 1.01 |
| 1.004999 | 1.004999 | 1.00 |
| 123.456789 | 123.456789 | 123.46 |

SQLite gets the right declared type -- the scaffolder even recovers
`.decimal(12, 4)` from it -- but NUMERIC affinity does no rounding.
`ColumnBuilder::decimal` promises "the engine then holds the digits rather
than the nearest binary fraction to them", and the docs' type table lists
`DECIMAL(p,s)` for both families with no caveat.

Same money code, different stored values per engine. Either the claim needs
narrowing to the MySQL family, or the value layer has to round -- and D7's
argument against rounding in the value layer applies here as it does to
timestamp precision, so this may be a documentation fix rather than a code
one.

## 8. "Unbounded" text is 64 KB on the MySQL family

**Documentation wrong.** `Column::max_length`: *"Absent means unbounded, which
renders as `TEXT`."* On MySQL and MariaDB `TEXT` holds 65535 bytes.

```
ok: unbounded text 65535 (len 65535)
[unbounded text 65536] INSERT THREW query_error: Data too long for column 'big' (mysql 1406)
```

SQLite is genuinely unbounded. A model that omits `max_length` because the
field really is unbounded gets a 64 KB cap on two of the three engines.

## 9. The installed package cannot be consumed for the MySQL archives

**Packaging. Distinct from the `EXPORT_NAME` defect already fixed in
`e4a3bf8`.**

```
CMake Error at schemata/lib/cmake/Schemata/SchemataTargets.cmake:97:
  The link interface of target "Schemata::mariadb" contains: MariaDB::client
  but the target was not found.
```

`SchemataTargets.cmake` puts `MySQL::client` and `MariaDB::client` in the link
interfaces, but `SchemataConfig.cmake` never `find_dependency()`s them and the
package ships no `FindMySQLClient.cmake` / `FindMariaDBClient.cmake`. The
trial had to hand-roll both imported targets to link at all.

The docs only cover in-tree consumption (`sch_core`, `find_package(MySQL)`),
never the installed `Schemata::` package -- so there is a documentation gap
behind the packaging one.

## 10. `alter column 'X.y': text -> text`

**Bad diagnostic.** `SchemaOperation::description` is documented as "in a form
fit for a drift report", but for a column alteration it prints only the
`ColumnType`, which is identical on both sides for every length change, every
nullability change, and the phantom drift of finding 2:

```
alter_column/widening    alter column 'evo.name': text -> text   (VARCHAR 50->100)
alter_column/widening    alter column 'evo.name': text -> text   (NOT NULL -> NULL)
alter_column/destructive alter column 'evo.name': text -> text   (NULL -> NOT NULL)
alter_column/destructive alter column 'evo.name': text -> text   (VARCHAR 100->50)
```

Four different operations describing themselves identically. Against the
standard of the other diagnostics in this library, this one stands out.

## 11. `on_update_now()` is lost when scaffolding SQLite

**Scaffold fidelity.**

```
<         SCH_PROP(e, updated_at);
---
>         SCH_PROP(e, updated_at).on_update_now();
```

The snapshot *does* read SQLite triggers, and the rebuild correctly re-emits
them -- but the scaffolder never maps the on-update trigger back to
`.on_update_now()`. Deploy the regenerated model to a fresh SQLite database
and the column silently stops auto-updating.

Timestamp `precision()` and blob `max_length()` are also lost on SQLite; that
much follows from affinity and is documented.

## 12. A dangling `Model` is guarded for `ChangeTracker` but not for `Query`

**Hardening gap.** `ChangeTracker(const Model&&) = delete` catches the
temporary at compile time. `Query<T>`, `from()` and `Context` have no
equivalent.

- A `Query<T>` outliving its `Model`: access violation `0xC0000005`, no
  diagnostic.
- A tracked entity destroyed before `save_changes()`: used after free,
  `save_changes()` returns 1 and writes garbage.

Both are documented as the caller's responsibility, so this is hardening
rather than a defect -- but the library already demonstrates it knows how to
close exactly this hole, one line away.

---

## What did not break

The trial's own summary: *"This is a genuinely solid library; the above is
what survived a hard search."* Recorded because it is evidence, and because it
bounds what the findings above mean.

- **The realistic 8-entity model is clean on all three engines.** `validate`
  clean, `ensure_schema` then `verify_schema` empty, second `ensure_schema`
  applied 0 statements, fingerprint fast path hit, recorded fingerprint equal
  to the model's.
- **77-case type matrix**: zero drift on SQLite; zero on the MySQL family
  except finding 2. Every `ColumnType`, lengths across every boundary,
  `fixed_length`, decimals to 15 digits, all seven timestamp precisions,
  `one_of`, `on_update_now`, collation aliases, unique, indexed, defaults,
  non-identity keys, every `std::optional` variant.
- **`scaffold::emit` round-trips.** The generated header compiled back in and
  verified clean against the database it came from, on all three engines --
  foreign key actions, constraint names, composite index names, `one_of` value
  lists and collations included.
- **No SQL injection across 18 hostile identifiers x 3 engines.** A sentinel
  table survived every probe including `t"; DROP TABLE sentinel; --`. Quoting
  handled double quotes, backticks, brackets, spaces, unicode, keywords,
  leading digits, dots and backslashes; `identifier_problem()` refused
  trailing spaces, control characters and 65 bytes while passing 64.
- **Data round-trips** at every boundary tried: empty string, exactly
  `max_length`, 4-byte UTF-8, embedded NUL, unbounded text to 65535, empty
  `Blob` (correctly distinct from NULL), blob of all 256 byte values, `uint64`
  at 2^63-1, 2^63 and 2^64-1, dates at year 1 and 9999, timestamps at epoch
  and year 9999 and pre-epoch, negative decimals.
- **`uint64` above 2^63 on SQLite is refused rather than wrapped**, with what
  the trial called one of the best error messages it saw.
- **Evolution converges in one apply** and preserves data: widen, add index,
  relax and tighten nullability, add columns, int32 to int64, narrow, add
  unique, drop column, drop index -- every step converged, all seeded rows
  survived, on all three engines. Severity classification is discriminating
  rather than blanket.
- **Nothing is silently destroyed.** The SQLite rebuild preserved an
  out-of-band trigger and the AUTOINCREMENT high-water mark. An out-of-band
  index is dropped, but appears in the diff as a destructive operation needing
  an opt-in -- reported, not silent.
- **Transactions**: explicit rollback and a throwing lambda both left nothing
  behind; a partially-violating `save_changes` rolled back the good insert
  too; the connection stayed usable after every failure.
- **`ConnectionPool`**: 8 threads x 5 units over `max_size = 4`, 40 inserts, 0
  errors, all three engines. A lease outliving its pool works as documented.
- **`migrate()`**: idempotent, dry-run executes nothing, and every malformed
  case -- changed checksum, out-of-order id, duplicate id, two statements in
  one string, a 195-character id, ids differing only in case -- refused with a
  message explaining the actual hazard. SQLite's all-or-nothing claim held;
  the MySQL family resumed exactly as `migrate.h` documents.
- **Query DSL**: 14 predicate and count cases exact on all three engines,
  including empty `in{}`, empty-predicate identity, `take(0)`, `take(-1)`,
  `skip(1000)`, and refusal of an out-of-range comparand.
- **`include()`**: `has_many`, `has_one` and a self-referencing `has_many` all
  loaded correctly.
- **Change tracker**: identity read-back, minimal UPDATE, no-op save costing no
  round trip, tracked delete, `forget()`, cascade. It also caught a genuine
  dangling-entity bug in the trial's own test code with a precise message.

## Not reached

`migrate()`'s lock under two concurrent processes; savepoints; composite
primary keys and the documented SQLite composite-key-plus-identity trap;
`DiffOptions::drop_extra_tables`; pool `checkout_timeout` exhaustion,
`max_idle` reaping and `Lease::discard()`; MySQL over a unix socket or a
non-utf8mb4 charset; non-strict `sql_mode`, where findings 6 and 8 would
likely turn from errors into silent truncation; `Blob` at MEDIUMBLOB and
LONGBLOB sizes.

## Cleanup

Every database the trial created was dropped from both servers. MariaDB's real
schemas were untouched and no write was issued against anything without the
`schemata_test_` prefix.
