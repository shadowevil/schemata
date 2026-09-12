# Trial C -- CMS and the reverse-engineering round trip

An adversarial trial against the **shipped package**, aimed at the boundary
between a database and the model that describes it: scaffolding, identifiers,
text and encoding, collations, and the query DSL.

Nine entities -- `Site`, `Page`, `Revision`, `Author`, `Tag`, `PageTag`,
`Comment`, `MediaAsset`, `Redirect` -- plus 30 standalone probe programs, each
its own executable. Everything ran against SQLite, MySQL 8.4.8 and MariaDB
12.3.3, and the trial also pointed `read_schema` and `scaffold::emit` at the
**real MariaDB production schemas**, read-only: 116 tables across 7 databases.

**Verification status.** As reported by the trial, with its reproductions and
captured output. Findings 1, 2 and 3 have since been **confirmed statically
against the source**, independently of the trial's runs:

- **1** -- `src/scaffold/emit.cpp` writes a database-sourced value into a C++
  string literal at lines 161, 190, 387, 402, 422 and 441. Exactly one of the
  six escapes (line 207, `default_sql`).
- **2** -- `comparable_length` (`src/schema/differ.cpp:41`) folds a length away
  for a column that renders as `TEXT`, but has no case for one that renders as
  `ENUM`. The model keeps its length; the reader reports none.
- **3** -- `require_representable` (`include/schemata/sql/expr.h:217`) guards
  only `std::integral<Given>`, so a floating comparand falls through to the
  bare `static_cast<Wanted>` at line 244. The function's own doc comment
  describes precisely the hazard it then fails to prevent.

The rest are still on the trial's word.

---

## 1. The scaffolder writes database metadata into C++ source unescaped

**Code injection, and a silent mismapping. The most severe finding of any
trial.**

`scaffold::emit` writes table names, column names and `one_of` values straight
into C++ string literals with no escaping. `default_sql` **is** escaped, and
that asymmetry is what says oversight rather than design.

Proven end to end. A column named

```
a", &model::Victim::id); std::puts("INJECTED BY A COLUMN NAME"); e.prop("b
```

produces a header that **compiles cleanly** and, when the model factory runs:

```
-- calling make_ctx_model() --
INJECTED BY A COLUMN NAME
```

The quiet variant is the one that will actually bite, because it needs no
attacker at all -- only a backslash in a name:

```
database 'a\b'  (615c62)   ->  model 'a\x08'  (6108)    *** MISMAPPED ***
database 'c\td' (635c7464) ->  model 'c\x09d' (630964)  *** MISMAPPED ***
database 'e\nf' (655c6e66) ->  model 'e\x0af' (650a66)  *** MISMAPPED ***
```

The emitted `e.prop("a\b", ...)` compiles and maps a **different column**. A
`"` or a newline breaks the build instead, which is the benign outcome.

**Why this matters beyond the obvious.** D8 claims the injection surface is
closed structurally: identifiers are quoted on emit, collations are restricted
to bare words. Both hold -- the trials found no SQL injection at all. But
there is a **third boundary** nobody guarded: database metadata flowing into
generated C++ source. The scaffolder is the one component that turns data it
read from a server into code, and it is the one that does not escape.

**Shape of the fix.** Escape every value the emitter writes into a string
literal, the way `default_sql` already is. Separately, consider refusing
outright anything that cannot be represented -- the same structural answer
used for collations -- since a column name containing a newline is not
something a generated model can honestly carry.

## 2. `one_of()` with `max_length()` never converges

**MySQL, MariaDB. Phantom drift, refused as destructive, forever.**

```cpp
e.prop("status", &T::status).max_length(16).one_of({"draft", "published"});
```

`ensure_schema` creates `ENUM('draft','published')` and discards the length;
`read_schema` returns `max_length = none`; the differ compares the model's 16
against nothing and reports:

```
[destructive] alter column 'enum_max.status': text -> text
  stmt: ALTER TABLE `enum_max` MODIFY COLUMN `status` ENUM('draft','published') ... NOT NULL
```

on every run:

```
pass 0: ensure applied=1, verify drift=1
pass 1: ensure applied=1, verify drift=1
pass 2: ensure applied=1, verify drift=1
pass 3: ensure applied=1, verify drift=1
```

`verify_schema` as a deploy gate can never pass, and `ensure_schema` rewrites
the table -- a full InnoDB rebuild -- on every startup. Dropping
`.max_length(16)` fixes it. SQLite is unaffected.

The trial nominated this as the one to fix first, on the grounds that it is a
one-line model idiom taken straight from the documentation's own examples.

**Shape of the fix.** `comparable_length` should fold a length to nothing when
the column is an enumeration, since that is what the reader will report.
Alternatively `validate()` should refuse the combination -- but folding is
better, because the length is harmless and meaningful on SQLite.

## 3. Floating-point comparands bypass the range guard

**All three engines. Undefined behaviour, inverted filters, and it reaches
`remove()`.**

`detail::require_representable` only fires when **both** sides are integral,
so a `double` or `float` comparand takes the unguarded
`static_cast<Wanted>` path:

```
int64  3e9   vs int32  column -> refused (guard works)
double 3e9   vs int32  column -> int64 -2147483648
double -1    vs uint32 column -> int64 4294967295
double 1e300 vs int32  column -> int64 -2147483648
double NaN   vs int32  column -> int64 -2147483648
float  3e9   vs int32  column -> int64 -2147483648
```

Out-of-range floating-to-integral conversion is undefined behaviour, not
merely wrong. And it reaches deletion, which is exactly the hazard
`expr.h` already spells out for the integer case:

```
rows before: 4
remove(views > 3.0e9) deleted: 4
rows after:  0
```

A filter written to match nothing matched everything.

**Shape of the fix.** Extend `require_representable` to the
floating-to-integral case: reject NaN, reject infinities, and reject a value
outside the destination's range before the cast happens.

## 4. The scaffolder emits non-compiling and colliding C++

**Compile failure, or silent loss of a table.**

- **Member collisions.** Column names differing only in non-identifier
  characters collapse to one member: `a.b`, `a b` and `a-b` all become `a_b`,
  producing `struct Collide { std::int64_t a_b{}; std::int64_t a_b{};
  std::int64_t a_b{}; }`. Likewise `cafe` with an acute and a grave accent
  both become `caf__`.
- **Duplicate file paths.** Tables that singularise alike produce two
  `GeneratedFile`s with the **same `path`**: `page` and `pages` both give
  `Page.h`. Writing them to disk silently loses one, and the context header
  includes `Page.h` twice, declares `struct Page` twice, specialises
  `Entity<Page>` twice, and calls `m.add<model::Page>()` twice -- which is a
  documented no-op, so even after fixing the build by hand **one table is
  silently unmapped**.
- `Options::context` colliding with an entity name does the same thing.

The documentation claims collision protection -- "the tool checks every target
before writing any of them" -- but that is the CLI's overwrite guard, and it
does not cover duplicate paths produced *inside* one `emit()`.

## 5. Named UNIQUE indexes do not survive the round trip

**All three engines. Phantom drift, refused as destructive. Found against real
production schemas.**

Discovered independently against `hbw_logistics.challenges` and
`hbw_world.drop_balance_profiles`, then minimised. A
`UNIQUE KEY uq_challenge_name (name)` scaffolds to
`SCH_PROP(e, name).max_length(96).unique();`, which loses the index's name.
Diffed back against the database it came from:

```
[destructive] create_index : create index 'UX_challenges_name' on 'challenges'
[destructive] drop_index   : drop index 'uq_challenge_name' on 'challenges' (not in the model)
```

Both destructive, so `ensure_schema` refuses the whole diff and
`verify_schema` never goes clean -- for a model scaffolded from that very
database. This is the round trip failing on ordinary real-world input.

## 6. SQLite `on_update_now()` is lost by the round trip

**Information loss. Also reported by Trial A (finding 11).**

The reader keeps the trigger text in `SnapshotTable::triggers` but leaves
`SnapshotColumn::on_update_now` false:

```
snapshot page.updated.on_update_now = FALSE  *** the trigger was not recognised ***
snapshot page.triggers = 1
scaffolded line: SCH_PROP(e, updated);
```

A database rebuilt from the scaffold has no trigger -- confirmed by snapshot
comparison, `triggers# original='1' rebuilt='0'` -- and the column silently
stops updating. `verify_schema` reports clean against both, because triggers
are not diffed. MySQL and MariaDB correctly emit `.on_update_now()`.

## 7. `read_schema` does not un-escape a backslash in an ENUM definition

**MySQL, MariaDB. Wrong result from a public API.**

```
server stores member 3 as 'c\d'   (hex 635c64,   3 bytes)
read_schema reports  member 'c\\d' (hex 635c5c64, 4 bytes)
```

A doubled quote `''` is handled correctly; `\\` is not.
`SnapshotColumn::allowed` is public API returning wrong data. By coincidence
the scaffolder's own missing escaping (finding 1) cancels this one out in the
emitted C++, which is not a defence of either.

## 8. `verify_schema` and `ensure_schema` disagree about model validity

**Inconsistency, bad diagnostic.**

Against a real `ENUM('plain','a''b')` column, using the model the scaffolder
emits:

```
validate(mysql): 1 problem(s)
verify_schema: 0 drift op(s)
ensure_schema THREW: schemata: the model has 1 problem(s):
  - m.kind: one_of() value 'a'b' contains a quote or a backslash...
```

So a database whose ENUM holds a quote or backslash can be read, scaffolded
correctly, **attested as a perfect match**, and never managed.
`verify_schema` does not validate; `ensure_schema` does.

## 9. `identifier_problem` counts bytes where the servers count characters

**Both MySQL-family engines. Refuses a name the server accepts.**

```
64-character (128-byte) identifier: server=ACCEPTED,
    identifier_problem=identifier is 128 bytes, limit is 64
    *** Schemata refuses a name the server accepts ***
```

`core/identifier.h` itself says "MySQL and MariaDB cap identifiers at 64
**characters**", while `max_identifier_length` is documented "in bytes" and
implemented as bytes. Scaffolding a real database with such a column yields a
model `ensure_schema` then refuses.

## 10. `validate()` misses case-only duplicate columns

**All three engines. Documented behaviour not delivered.**

Columns `Foo`, `foo` and `FOO` pass `validate()` on every dialect, then:

```
EXCEPTION: 'CREATE TABLE `t_case` (...)': Duplicate column name 'foo' (mysql 1060)
EXCEPTION: duplicate column name: foo (sqlite 1)
```

`Model::validate` is documented to catch "duplicate columns ... that would
otherwise surface as a failed migration". Note this is the same class of
defect as Trial A's finding 1 -- Schemata comparing names case-sensitively
where the engines do not.

## 11. Four-byte UTF-8 in schema metadata drifts permanently

**MySQL, MariaDB. Permanently red gate, and a permanently failing startup.**

The trial checked the root cause and was careful about attribution: both
servers' `information_schema.COLUMNS.COLUMN_TYPE` is `utf8mb3`, and
`SHOW CREATE TABLE` on MariaDB renders the same `?`, while the stored *value*
round-trips fine. So the truncation is server-side, not in Schemata's reader.
Schemata's **reaction** is its own, though:

```
read_schema post.kind declared='enum('draft','published','?')'
verify drift: 1   [destructive] alter column 'post.kind': text -> text
drift after healing: 1
```

Un-appliable, forever. Worse on a column *name*: `ensure_schema` throws on
every run (`ADD COLUMN col<emoji>` -> "Duplicate column name 'col?'").

No data loss was observed -- the failing ADD aborts the diff before any DROP
-- so the honest classification is a permanently red gate, not corruption.

Related: MariaDB refuses any four-byte character in an identifier outright
(error 1300) while `validate(Dialect::mariadb)` accepts it. Another
`validate()` gap.

## 12. `int8_t` and `uint8_t` columns cannot be compared against anything

**Usability. Compile error at every predicate.**

`detail::is_character_v` classifies `signed char` and `unsigned char` -- which
*are* `std::int8_t` and `std::uint8_t` on MSVC -- as character types, and
`Comparand` excludes them. `prop()` maps them happily, but:

```
error C2676: binary '==': 'schemata::ColumnExpr<Row,int8_t>' does not define this operator
```

including `col(&Row::tiny) == std::int8_t{5}`. `int16_t` is fine. The
exclusion is aimed at `char` and catches the fixed-width aliases as
collateral.

## 13. The installed package cannot be consumed for the MySQL archives

**Packaging. The same defect Trial A reported as its finding 9, independently
confirmed. Distinct from the `EXPORT_NAME` defect already fixed in `e4a3bf8`.**

```
CMake Error at .../SchemataTargets.cmake:97 (set_target_properties):
  The link interface of target "Schemata::mariadb" contains: MariaDB::client
  but the target was not found.
```

`SchemataTargets.cmake` puts `MySQL::client` and `MariaDB::client` in the link
interfaces; `SchemataConfig.cmake` never `find_dependency()`s them and the
package ships neither find-module. The trial had to define both imported
targets by hand to link at all.

## 14. Smaller findings

- **`max_varchar_length = 16383` is unusable with any second column.**
  `VARCHAR(16383)` alone is accepted; with a `BIGINT` primary key it is
  refused, because the row cap is 65535 bytes. 16381 is the practical ceiling.
  The constant's doc comment overclaims.
- **SQLite's `on_update_now` trigger writes three fractional digits**
  (`strftime('%Y-%m-%d %H:%M:%f')`), while `entity.h` says SQLite "writes all
  six regardless".
- **`identifier_problem` refuses a trailing space but accepts a leading one.**
- **`read_schema` silently excludes views** -- 28 of 82 objects in
  `hbw_world`. The documented exclusions are only bookkeeping and
  engine-internal tables.
- **SQLite's `rebuild_table` operation leaves `SchemaOperation::object`
  empty.**
- **On SQLite a `max_length` change produces no DDL and no drift** (live
  `VARCHAR(20)` vs model `40` gives zero operations), so the declared type
  goes stale. Arguably correct under affinity, but undocumented.

---

## What did not break

- **The headline round trip closes.** CMS model -> `ensure_schema` ->
  `read_schema` -> `scaffold::emit` -> compile -> `verify_schema` = **zero
  drift on all three engines**. A fresh database rebuilt from the scaffolded
  model matched the original field for field, except the SQLite trigger of
  finding 6.
- **Full type matrix clean on all three**: bool, int8-64, uint8-64, float,
  double, `decimal(10,2)` and `(15,4)`, TEXT/MEDIUMTEXT/LONGTEXT, CHAR,
  BLOB/VARBINARY/BINARY, DATETIME(0/3/6), DATE, nullable, defaults -- zero
  drift.
- **No SQL injection found.** SQL keywords, spaces, dots, `$`, `-`, brackets,
  embedded double quotes, backticks and single quotes, plus explicit payloads
  `x"); DROP TABLE t;--` and the backtick equivalent, all created, inserted,
  selected, filtered and verified correctly on all three engines. Delimiter
  doubling is applied correctly in both families. **The SQL boundary holds --
  it is the C++ boundary in finding 1 that does not.**
- **Text round-trips byte for byte on all three engines**: emoji, combining
  marks, precomposed forms, CJK, Hebrew, U+202E, newline, tab, CRLF, embedded
  NUL, trailing space, backslash, quote, `%`, `_` -- all identical, all usable
  in `where()`.
- **Collations behave exactly as documented** on all three: declare and wear
  gives a clean diff; changing a mapping is correctly destructive with an
  exact description; an undeclared collation survived an unrelated widening;
  an unmapped alias is refused with a good message; and `Model::collation`
  threw `schema_error` for every malformed name tried, including
  `utf8mb4_bin; DROP TABLE t`.
- **The query DSL is otherwise solid**: `in({})` emits `WHERE 1 = 0`,
  `not_in({})` emits `WHERE 1 = 1`, deep negation matched a hand-written C++
  oracle exactly, `count()` agreed with `to_vector().size()`, `OFFSET` without
  `LIMIT` handled on MySQL, `remove()` refused `take()`/`skip()` with a good
  message, `include()` on a **text** foreign key filled 5 of 5 navigations
  correctly, `include()` of a non-navigation refused at the call site, and
  out-of-range **integer** comparands correctly refused.
- **The real MariaDB held up.** 116 tables across 7 production schemas: no
  reader failure, no emitter exception, no member or entity-name collision, no
  name that would break a string literal. `hbw_world` (54 tables) and
  `hbw_logistics` (22) scaffolded, compiled, and diffed to only finding 5.
  `validate(sqlite)` produced what the trial called a genuinely excellent
  portability report about duplicate index names across tables.

## Not reached

Migrations entirely. `ConnectionPool`, concurrency, savepoints and transaction
rollback. `ChangeTracker` beyond add and save. `include()` for `has_many`
fan-out. Composite-key `find()`. The `--custom-hooks` option. SQLite
`identity_sequence` preservation across a rebuild. `DiffOptions::
drop_extra_tables` and the destructive opt-in paths in depth.

## Cleanup

Every database the trial created was named `schemata_test_c_*` and all were
dropped from both servers. The real MariaDB data was read-only throughout:
`hbw_*` table counts unchanged, and an independent `information_schema` sweep
confirmed **no `__schemata_` bookkeeping table exists in any `hbw_*`
database** -- so `verify_schema()` is genuinely non-writing, as documented.
