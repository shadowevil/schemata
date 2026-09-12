# Plan: the type vocabulary

Growing `ColumnType` and the column builder until a real schema can be
expressed exactly rather than approximately.

## Why

Schemata's eight storage classes cover what a new schema needs and not what an
existing one has. Surveyed against a live MariaDB schema of 114 tables and
1147 columns, 899 columns (78%) were expressible exactly and 248 were not:

| what is lost | columns | example |
|---|---|---|
| `unsigned` -> signed | 125 | `bigint(20) unsigned` |
| `smallint` -> `int` | 36 | `smallint(6)` |
| `datetime(n)` -> `datetime(6)` | 28 | `datetime(3)` |
| `tinyint` -> `int` | 27 | `tinyint(4)` |
| `timestamp` -> `datetime` | 11 | `timestamp` |
| TEXT size variant -> `text` | 11 | `longtext` |
| `enum` -> `varchar`/`text` | 10 | `enum('ok','denied','error')` |
| `decimal` -> `double` | 6 | `decimal(5,2)` |
| `char(n)` -> `varchar(n)` | 4 | `char(64)` |
| `varbinary(n)` -> `blob` | 1 | `varbinary(16)` |
| `float` -> `double` | 1 | `float` |

None of it is exotic: that schema has no JSON, no SET, no spatial types, no
generated columns and no MEDIUMINT. It is ordinary SQL that Schemata could not
yet say.

Three of these are not cosmetic. `bigint unsigned` is most of the 125, and a
signed `int64` misrepresents anything above 2^63 rather than merely storing it
differently. `decimal` -> `double` is lossy by construction. A `longtext`
rendered as `TEXT` truncates at 64KB.

(An earlier draft of this table counted 1485 columns and 335 losses. That
included the schema's 28 views, which have columns in `information_schema` and
no DDL of their own. The figures above are base tables only, which is what a
model describes.)

## What "exactly" can mean on each engine

On MySQL and MariaDB, all 1485. Every type above is native to both.

On SQLite, three things are physics rather than choices, because SQLite has
five storage classes and no more:

- **`uint64` above 2^63.** `INTEGER` is signed 64-bit; there is no
  representation. Handled by refusing loudly rather than storing a wrapped
  value: a `CHECK (c >= 0)` catches the wrapped bit pattern at the database,
  and the binding refuses before it gets there.
- **`DECIMAL(p,s)`.** No exact decimal type. A `double` round-trips any
  decimal with 15 or fewer significant digits exactly, so `p <= 15` is exact
  and `p > 15` is refused rather than silently approximated.
- **`ENUM`.** No native enum. `VARCHAR(n)` plus `CHECK (c IN (...))` accepts
  exactly the same set of values under a different type name.

`ON UPDATE CURRENT_TIMESTAMP` needs a trigger on SQLite, which the rebuild
path already emits and the reader already reads.

One thing is refused outright on MySQL rather than emulated: **a default on a
TEXT or BLOB column**. See "Known divergences" in DESIGN.md -- the
parenthesised form MySQL does accept reads back tagged with the client
connection's character set, which is permanent phantom drift.

## Shape of the change

`ColumnType` gains `int8`, `int16`, `uint8`, `uint16`, `uint32`, `uint64`,
`real32` and `decimal`. `Column` gains `fixed_length`, `precision`, `scale`,
`allowed` and `on_update_now`. `max_length` starts applying to blobs, and
starts selecting the narrowest type that holds it rather than always meaning
`VARCHAR`.

`comparable_type()` is the seam that makes this affordable: it already
collapses what an engine cannot tell apart, so every new integer type folds to
one thing on SQLite and stays distinct on the MySQL family. Nothing else in
the differ needs to know how many integer types there are.

Every phase does the whole vertical -- model, DDL, reader, differ, scaffold --
because a type the writer emits and the reader cannot read back is phantom
drift, which is the failure this project exists to avoid. Each phase ends with
a test that applies the schema twice and asserts the second run is empty.

## Status

| Phase | Item | State |
|---|---|---|
| T1 | Sized and unsigned integers, `float` | done |
| T2 | `CHAR(n)`, `VARBINARY(n)`, TEXT/BLOB size variants | done |
| T3 | `DECIMAL(p,s)` and `DATETIME(p)` | done |
| T4 | `ENUM`, native and as a CHECK | done |
| T5 | `ON UPDATE CURRENT_TIMESTAMP` | done |
| T6 | Unsigned binding through the driver interface | done |
| T7 | Scaffold the real schema as a committed example | done |

## Phase T1 -- sized and unsigned integers, and float

`int8`, `int16`, `uint8`, `uint16`, `uint32`, `uint64`, `real32`.

- MySQL family: `TINYINT`, `SMALLINT`, `INT`, `BIGINT`, each with an
  `UNSIGNED` suffix for the unsigned half; `FLOAT` for `real32`.
- SQLite: `INTEGER` for all of them, `REAL` for `real32`, plus
  `CHECK ("c" >= 0)` on every unsigned column.
- `comparable_type` folds all eight integer types plus `boolean` to one on
  SQLite, and `real32` to `real`.
- Converters: `std::uint8_t` and friends map by size and signedness rather
  than by size alone.
- Widening classification: `int8 -> int16 -> int32 -> int64` is widening, as
  is `uintN -> uintM` for M > N. Signed to unsigned and back is destructive
  in both directions.

The `CHECK` has to survive the reader, or the first `ensure_schema` after a
scaffold proposes a rebuild. SQLite keeps it in `sqlite_master.sql`, which
the reader already parses for defaults.

## Phase T2 -- fixed length, binary length, and size variants

`Column::fixed_length` and `max_length` on blobs.

| model | MySQL family | SQLite |
|---|---|---|
| text, length n, not fixed | `VARCHAR(n)` | `VARCHAR(n)` |
| text, length n, fixed | `CHAR(n)` | `CHAR(n)` |
| text, length > 16383 | narrowest of `TEXT`/`MEDIUMTEXT`/`LONGTEXT` | `TEXT` |
| text, no length | `TEXT` | `TEXT` |
| blob, length n, not fixed | `VARBINARY(n)` | `BLOB` |
| blob, length n, fixed | `BINARY(n)` | `BLOB` |
| blob, no length | `BLOB` | `BLOB` |

16383 is where `VARCHAR` stops being possible: MySQL's row limit is 65535
bytes and utf8mb4 is four per character. Above it `max_length` selects a
size variant instead, which is what makes a scaffolded `longtext` render
back as `LONGTEXT`.

The reader must normalise the other way: `CHARACTER_MAXIMUM_LENGTH` is
populated for every textual column, so plain `TEXT` reads back as 65535 and
has to become "no declared length" or every unbounded column drifts.

`CHAR(n)` pads with spaces on the MySQL family and does not on SQLite. That
is a divergence for DESIGN.md, not something to paper over.

## Phase T3 -- decimal and datetime precision

`Column::precision` and `Column::scale`.

`DECIMAL(p,s)` on all three engines -- SQLite accepts the spelling and gives
it NUMERIC affinity. Carried in C++ as a `double`, declared with
`.decimal(p, s)`, and refused by `validate()` when `p > 15`, which is where a
double stops round-tripping decimal digits exactly.

`DATETIME(p)` for `p` in 0..6, defaulting to 6, which is what
`ColumnType::timestamp` renders today. SQLite stores text and the library
formats it, so precision is a matter of how many digits are written.

## Phase T4 -- enum

`Column::allowed`, declared with `.one_of({...})` on a `std::string` member.

- MySQL family: `ENUM('a','b')`, read back by parsing `COLUMN_TYPE`.
- SQLite: `VARCHAR(n) CHECK ("c" IN ('a','b'))`, where n is the longest
  value, read back from `sqlite_master.sql`.

Empty is refused; so is a duplicate value; so is a value containing a
quote that the two engines would escape differently.

## Phase T5 -- on update current_timestamp

`Column::on_update_now`.

- MySQL family: `ON UPDATE CURRENT_TIMESTAMP(p)` in the column definition,
  read back from `information_schema.COLUMNS.EXTRA`.
- SQLite: an `AFTER UPDATE` trigger per column, which the rebuild path
  already carries and the reader already reads.

## Phase T6 -- unsigned through the driver

`driver::Statement::bind(int, std::uint64_t)`.

Without it a `uint64` above 2^63 reaches the server as a negative `int64`.
MySQL's `MYSQL_BIND` has `is_unsigned` and the value is stored correctly;
SQLite has nowhere to put it and throws instead of wrapping.

Touches all three drivers and the value model. Done alongside T1 rather
than last as planned: `uint64` does not work at all without it, so leaving it
until the end would have meant shipping a type whose top half was wrong.

`Value` gained a `std::uint64_t` alternative for the same reason -- folding it
into `int64_t` makes a large unsigned value indistinguishable from a negative
one the moment it is stored. Reading is the other half: a `BIGINT UNSIGNED`
fetched into a buffer declared signed makes the client clamp anything above
2^63 to the signed maximum, silently, so the result bind now takes
`is_unsigned` from the column's own field flags.

## Phase T7 -- the real schema as a committed example

All 114 tables scaffolded into `examples/hbw/` and compiled by `hbw_check`, so
that the claim "a real schema is expressible" is checked by the compiler on
every build rather than asserted in a document.

1136 of the 1147 columns are expressed exactly. The 11 that are not are all
`TIMESTAMP`, which becomes `DATETIME` -- a decision rather than a gap, argued
in `examples/hbw/README.md`.

Verified end to end on both engines:

- **SQLite** -- five of the six databases apply and then report no drift.
  `logistics` is refused before any DDL runs, because the source schema names
  an index `idx_ts` on four different tables: ordinary where index names are
  per-table, impossible where they are per-database.
- **MySQL 8.4.8** -- five of the six apply and report no drift. `characters`
  is refused for one column, `character_prefs.ui_layout`, which is
  `TEXT NOT NULL DEFAULT ''` on MariaDB and cannot be expressed on MySQL at
  any version.

Both refusals are real properties of the schema rather than defects in it, and
both are reported with a message naming the column and what to do about it.

*Later:* both have since been answered in the example -- the index names
qualified with their tables, the default dropped -- so all six now apply and
report no drift on SQLite, MySQL 8.4.8 and MariaDB 12.3.3. What each fix cost
is written up under Portability in `examples/hbw/README.md`; the paragraph
above stands as the record of what this plan found.

### What the exercise found

Seven faults, none of which the hand-written test schemas had reached:

- `validate()` refused `AUTO_INCREMENT` on an unsigned key -- the commonest
  surrogate key there is.
- `uses_inline_identity_key` did not recognise one either, so such a key came
  out as an ordinary `PRIMARY KEY` clause with no `AUTOINCREMENT`, read back
  as not generated, and drifted on every run.
- The TEXT-default rule caught `ENUM` columns, which render as their own type
  and can carry a default perfectly well.
- It also caught `VARBINARY(n)`, which is not a large object whatever its
  `ColumnType` says.
- And it caught `DEFAULT NULL`, which MySQL takes without complaint because it
  is not storing a value so much as saying there is none. That was 20 columns.
- `index_key_bytes` called an `ENUM` unindexable. It is stored as a position:
  one byte.
- The duplicate-index-name rule fired on every dialect with a message
  explaining a SQLite restriction.

Two more were divergences rather than bugs. MariaDB reports a nullable
column's absent default as the four-character string `NULL` where MySQL
reports SQL NULL, so the same schema read from the two servers produced two
different models; the reader now folds them together. And the current-time
default is spelled three ways -- `current_timestamp()`, `CURRENT_TIMESTAMP`,
and SQLite's bare keyword, which is a syntax error with the parentheses -- so
a model scaffolded from one engine would not apply to another over
punctuation. That one spelling is now recognised and re-emitted per dialect;
every other default is still passed through verbatim.
