# Trial L -- the query layer at its limits, and adopting an existing SQLite database

Round 4. An adversarial trial against the **installed package** (`scratchpad\round4\stage`, Schemata 0.1.0).

(Saved by the coordinator from the trial agent's final message; the agent's environment refused the file write. Every program and captured `out_*.txt` is beside this file.)

Two parts:

- **Part 1 -- round 3's guard fixes and the query layer.** Items 29-32, 35, 36, 38, 39 of `09-HARDENING-3.md`; value binding at each type's limits; the same query over the same data on all three engines; identifiers `validate()` admits that an engine mishandles or the reverse; the scaffolder on hostile schemas; the CLI and the CMake package on a clean consumer.
- **Part 2 -- the pilot shape.** The first production user will be an application that already has its own SQLite database. So: build a database the way a non-Schemata application would; scaffold it with the installed `schemata.exe`; compile the output; point `verify_schema` and `ensure_schema` at the original; read and write the existing rows; evolve the model the way a team would next; run the old application (Python `sqlite3`) and a Schemata program against the same WAL file from separate processes for more than 5 minutes; and open awkward files (read-only, non-ASCII path, hot journal, stale `-wal`).

## Environment

MSVC 19.51.36257 via "Visual Studio 18 2026", Debug/x64, C++20, CMake 4.3.0-rc1. Every program is a small CMake consumer using `find_package(Schemata CONFIG REQUIRED COMPONENTS ...)` against the stage, public headers only. Engines: the bundled SQLite 3.53.4, MySQL 8.4.8 on 3306, MariaDB 12.3.3 on 3307, both servers `lower_case_table_names=1`. Old application: Python 3.13.12 `sqlite3`. Servers: only `schemata_test_<digits>` databases the programs created, dropped by exact name; nothing in `hbw_*` touched; no GLOBAL variable changed; no users created.

Sources and output, all under `L\`:
- `p\` -- pilot database, scaffold, adoption, evolution: `mkdb.py`, `dump.py`, `postcheck.py`, `fix_gen.py`, `evolve.py`, `mkgen6.py`, `adopt\adopt.cpp`, `out_*.txt`
- `v\` -- query layer: `values.cpp`, `parity.cpp`, `idents.cpp`, `out_values2.txt`, `out_parity.txt`, `out_idents.txt`
- `h\` -- hostile schemas: `mkhostile.py`, `mksrv.cpp`, `hostile.cpp`, `fixgen.py`, `out_hostile_*.txt`
- `c\` -- coexistence and awkward files: `coexist.cpp`, `py_app.py`, `run_co.ps1`, `verify_co.py`, `crash.py`, `awkward.cpp`, `upath.cpp`, `out_co_*`, `out_cpp*`, `out_py_*`
- `awk\` -- awkward-file output; `k\` -- package consumers and the CLI with no client DLLs on PATH; `out_cleanup.txt` -- server clean-up check.

**Verification status.** Every finding was reproduced by a program with captured output, and its cause read in the source (file:line in place). Confirmed only statically: L9 on the servers (engine-independent path, run on SQLite only); L3 on MySQL under a permissive `sql_mode` (the default mode refused the value).

## Summary

**Adoption is where Schemata is weakest today.** The scaffold maps declared types through SQLite's affinity rules, so every `DATETIME`, `DATE`, `TIMESTAMP` and `BOOLEAN` column becomes `double` and `'2019-03-18 14:45:10'` reads silently as `2019` (L5); untyped columns become `Blob` (L6); `INTEGER PRIMARY KEY` is not identity (L7).

**Schema operations damage the application's database.** Any SQLite rebuild regenerates the table from the model, silently losing `WITHOUT ROWID`, `STRICT`, `CHECK`, `UNIQUE`, generated columns and declared types -- and a merely widening change does it with no opt-in (L1). Adding `on_update_now` to a `WITHOUT ROWID` table is classed additive and makes every `UPDATE` on that table fail for every client, the old application included (L2). An index the model cannot express is permanent destructive drift, so every additive change is refused until the application's indexes are dropped (L14). A `NOT NULL DEFAULT CURRENT_TIMESTAMP` column is classified additive and SQLite refuses it (L15).

**On the query side**, `SUM` over a 64-bit overflow returns `0` on both servers (L10); a `schemata::date{}`, an invalid date or a year above 9999 is stored and can never be read back, and on SQLite and MariaDB one such row makes the whole table unreadable (L3); the server reader hides tables that exist, so `verify_schema` reports "create table" forever and `ensure_schema` fails on every re-read (L4).

**What held.** Coexistence: three runs of 330 s each, about 780,000 commits, no lost write, integrity and foreign-key checks clean. Hot journal, stale `-wal` and read-only files handled correctly. NaN, infinity and uint64 refused identically everywhere. Identifier quoting and the scaffolder's keyword and collision guards held.

| # | Finding | Tier | Engines |
|---|---|---|---|
| L1 | SQLite rebuilds regenerate the table from the model and silently discard what it cannot express; a widening rebuild does so with no opt-in | 1 | sqlite |
| L2 | The `on_update_now` trigger is keyed on `rowid`: on a WITHOUT ROWID table every UPDATE fails for all clients; beside a column named `rowid` it stamps other rows | 1 | sqlite |
| L3 | A date or timestamp Schemata stores and can never read back; one row makes the whole table unreadable | 1 | sqlite, mariadb |
| L4 | The server reader hides tables that exist (`sqlite_*`, MariaDB system-versioned): phantom `create table`, `ensure_schema` fails on every re-read | 1 | mysql, mariadb |
| L5 | Scaffolded DATETIME/DATE/TIME/TIMESTAMP/BOOLEAN/ANY/STRING/JSON/UUID/MONEY columns read as `double`: silently truncated, or the query throws | 2 | sqlite |
| L6 | Untyped columns scaffold to `Blob`; values arrive as the bytes of their text, and a write changes the stored type | 2 | sqlite |
| L7 | `INTEGER PRIMARY KEY` without AUTOINCREMENT is not identity: an insert stores id 0; fixing it by hand is a destructive rebuild described as `int64 -> int64` | 2 | sqlite |
| L8 | `Context::find()` does not track the entity its documentation says it tracks | 2 | all |
| L9 | Inserts through a scaffolded entity override every column default | 2 | all |
| L10 | `SUM` over an int64 overflow returns 0 on the servers; the header's description of SQLite is wrong | 2 | mysql, mariadb |
| L11 | `TINYINT(1)` is scaffolded as `bool`: a stored 5 reads `true` and is written back as 1 | 2 | mysql, mariadb |
| L12 | `one_of()` on a column whose name holds `"` gives phantom drift, with a table rebuild on every `ensure_schema` | 2 | sqlite |
| L13 | The scaffolder reports success for schemas whose model its own `validate()` refuses | 3 | all |
| L14 | An index the model cannot express is permanent destructive drift; every later additive change is refused | 3 | sqlite |
| L15 | `ADD COLUMN ... NOT NULL DEFAULT CURRENT_TIMESTAMP` is classified additive; SQLite refuses it | 3 | sqlite |
| L16 | Server scaffold maps generated columns as writable and BIT as `std::string`: no row of such a table can be inserted | 3 | mysql, mariadb |
| L17 | `schemata.exe` cannot open a SQLite database whose path contains a non-ASCII character | 3 | sqlite (CLI) |
| L18 | Read-only operations change the application's database: scaffold and `verify_schema` switch it to WAL permanently; a mistyped path creates a database | 4 | sqlite |
| L19 | The default 5 s busy timeout does not absorb contention from another process's writer; `SQLITE_BUSY` surfaces as a generic `query_error` with no retryable class | 4 | sqlite |
| L20 | `validate()` admits table names that SQLite or the library itself reserve, and one that MySQL on Windows cannot store | 4 | all |
| L21 | Undocumented result divergences: `AVG` precision, the sign of -0.0, invalid UTF-8 | 4 | all |

---

## The pilot database

`p\mkdb.py` writes the kind of schema an application grows on its own: `INTEGER PRIMARY KEY` with and without `AUTOINCREMENT`; TEXT dates in three styles (`DATETIME DEFAULT CURRENT_TIMESTAMP`, ISO `...T...Z` text, `DATE`); `REAL` and `NUMERIC(10,2)` money; booleans as `BOOLEAN` and as `INTEGER CHECK IN (0,1)`; untyped columns (`notes`, and a key/value `settings` table with an untyped value); a generated column; two `WITHOUT ROWID` tables; a `STRICT` table with `ANY`; one view; three application triggers; partial, expression, `COLLATE NOCASE`, generated-column and `DESC` indexes; an FTS5 table; `user_version = 7`; foreign keys with `ON DELETE CASCADE`. Seeded with 200 customers, 50 products, 1,000 orders, 3,017 order lines and 500 events, plus a copy built with foreign keys off that holds orphan rows. `dump.py` renders every row with its `typeof()`; `postcheck.py` runs rolled-back probes of every constraint the application relies on.

---

## L1. SQLite rebuilds regenerate the table from the model and silently discard what it cannot express; a widening rebuild does so with no opt-in

**Integrity loss, and a break in the old application.** SQLite.

**E5 -- widening, no opt-in.** gen5 makes `products.title` optional. `ensure_schema` with default options applies one operation, `[widening] rebuild table 'products' (alter column 'products.title': text -> text)`. `postcheck e5` afterwards:
```
probe [products discontinued=5 is refused]: ACCEPTED        <- CHECK (discontinued IN (0,1)) gone
table list: ... ('products', 0, 0)                          <- was ('products', 1, 0): WITHOUT ROWID gone
```
The rebuild also rewrote `NUMERIC(10,2)` to `DECIMAL(10,2)` and `FLOAT` to `REAL`, and dropped `COLLATE NOCASE` from `ix_products_title_nocase` (only that last loss is documented: DESIGN, "An index's own collation is not carried").

**E4 -- destructive, with opt-in.** gen4 corrects the scaffolded types. The opt-in describes three rebuilds by their column changes only. `postcheck e4`:
```
probe [duplicate customer email is refused]: ACCEPTED        <- inline UNIQUE gone
probe [order status outside the CHECK list is refused]: ACCEPTED
probe [events STRICT refuses text in an INTEGER column]: ACCEPTED
probe [generated column email_domain readable]: REJECTED no such column: email_domain
```
Also: `ix_events_time (occurred_at DESC)` came back ascending, and `events.extra`'s integers and reals became text.

**Identity added by hand, with opt-in** (`p\out_identity.txt`): the `orders` rebuild again lost `CHECK (status IN ...)` and rewrote `shipped_on DATE` and `paid_at TIMESTAMP` to `DECIMAL(10,0)`.

**The old application notices declared types.** Python opening the database with `detect_types=PARSE_DECLTYPES` stops getting `date`/`datetime` objects (`p\out_decltypes.txt`):
```
original: declared shipped_on='DATE' paid_at='TIMESTAMP' -> python gets date datetime.date(2024, 4, 20), datetime datetime.datetime(2024, 3, 25, 12, 0, 0, 511193)
after identity rebuild: declared 'DECIMAL(10,0)' 'DECIMAL(10,0)' -> python gets str '2024-04-20', str '2024-03-25 12:00:00.511193'
after retype rebuild:   declared 'TEXT' 'TEXT'                   -> python gets str '2024-04-20', str '2024-03-25 12:00:00.511193'
```

**Held in every rebuild:** every row, the application's triggers, the view and FTS, foreign-key integrity, the AUTOINCREMENT high-water mark, `user_version`.

**Expected.** A rebuild keeps what it does not model, or refuses. Dropping a constraint is never "widening".

**Cause.** `rebuild_operation` (`differ.cpp:1035-1159`) takes severity from column reasons only (`:1045-1062`), builds `CREATE TABLE` (`:1084-1085`) and indexes (`:1135-1137`) from the model, and carries only triggers over from the live table (`:1145-1156`). The SQLite reader never captures `CHECK` beyond the exact `one_of` shape (`reader.cpp:222-250`), `WITHOUT ROWID` or `STRICT`, generated columns (`pragma_table_info` hides them, `reader.cpp:614-615`), or the declared type beyond its affinity (`reader.cpp:535-557`). Constraint-backed `UNIQUE` indexes are read (`reader.cpp:701-702`) but never scaffolded (`emit.cpp:971`).

**Fix.** Parse `sqlite_master.sql` for table options, `CHECK`s, generated columns, `UNIQUE` constraints and declared types; carry them through the rebuild, or make any rebuild of such a table destructive; list them in the operation's description.

## L2. The SQLite `on_update_now` trigger is keyed on `rowid`

**Every UPDATE fails for all clients, or other rows are silently updated.** SQLite.

**A. On a WITHOUT ROWID table.** gen3b adds `updated_at` with `.on_update_now()` to `Product`; `products` is `WITHOUT ROWID`. The plan is all additive and applied with default options (`[additive] create trigger 'trg_products_updated_at_on_update'`). The old application's own statement then fails (`postcheck e2`):
```
probe [app UPDATE on products works]: REJECTED no such column: rowid
```

**B. Beside a column named `rowid`** (`v\idents.cpp`). Three rows share the value 7 in that column; only row 1 is updated:
```
    id=1 touched=2026-09-15 21:18:15.439000
    id=2 touched=2026-09-15 21:18:15.439000   <-- CHANGED, but was not updated
    id=3 touched=2026-09-15 21:18:15.439000   <-- CHANGED, but was not updated
```
MySQL and MariaDB are correct; `validate()` passed the model on all three.

**Cause.** `ddl.cpp:476-483` emits `WHERE rowid = NEW.rowid`, commented "WITHOUT ROWID is never written" -- but it is written onto tables Schemata did not emit. Neither the reader nor `identifier_problem` (`identifier.cpp:154-231`) knows about WITHOUT ROWID or the rowid aliases.

**Fix.** Key the trigger on the primary-key columns (`WHERE pk = NEW.pk AND ...`).

## L3. A date or timestamp Schemata stores and can never read back

**Unreadable stored data.** SQLite, MariaDB. `v\out_values2.txt`, SQLite:
```
[timestamp 10000-01-01] ... STORED but READ THREW (class std::invalid_argument): '10000-01-01 00:00:00.000000' is not a valid timestamp: expected '-' at offset 4
[date default-constructed (0000-00-00)] ... STORED but READ THREW (class std::invalid_argument): '0000-00-00' is not a valid date
[date 2024-02-30 (invalid)] ... STORED but READ THREW
whole-table to_vector THREW
```
MariaDB stores `0000-00-00` the same way and throws on read, whole-table read included. MySQL refused all three under its default `sql_mode`.

**The realistic trigger** is a non-optional `schemata::date` member nobody set: value-initialised to `date{}`, written as `0000-00-00`. From then on every query touching that row throws, and the exception is `std::invalid_argument`, outside `schemata::error`.

**Cause.** Writing: `ValueConverter<date/timestamp>::to_value` (`converter.h:194`, `:184`) formats without checking; `format_date` (`value.cpp:106-111`) never calls `ok()`; `format_timestamp` writes `{:04}`, which grows to five digits past 9999 (`value.cpp:96`). Reading: the parser requires exactly four year digits (`value.cpp:38`) and a valid date from `ok()` (`:47-50`). No `sql_mode` is set anywhere under `src\`.

**Fix.** Refuse `!ok()` dates and years outside 0000-9999 in `require_storable` (`dml.cpp:103`); throw a `schemata::error` from the parsers.

## L4. The server reader hides tables that exist

**Permanent wedge.** MySQL, MariaDB.

**A. A table named `sqlite_x`** (`v\idents.cpp`, both servers). `validate` reports 0 problems; the first `ensure_schema` creates the table and inserts into it. Then:
```
  verify: 1 op(s)   [   additive] create table 'sqlite_x'
  THREW ... executing 'CREATE TABLE `sqlite_x` (...)': Table 'sqlite_x' already exists (mysql 1050)
```
(The failing call is `ensure_schema` with `ignore_fingerprint`, standing in for the next model change; MariaDB 1050 as well.) After the first real model change every `ensure_schema` fails.

**B. A MariaDB system-versioned table** (`CREATE TABLE versioned ... WITH SYSTEM VERSIONING`). The scaffold reports "scaffolded 7 table(s)" and silently has no entity for it. With an entity added by hand:
```
  [   additive] create table 'versioned'
ensure(allow_destructive) THREW ... Table 'versioned' already exists (mariadb 1050)
```

**Cause.** `is_internal` (`reader.cpp:41-43`) filters the `sqlite_` prefix on every engine, and the server table list applies it (`:1305`) and keeps only `TABLE_TYPE = 'BASE TABLE'` (`:1301`).

**Fix.** Apply the `sqlite_` filter on SQLite only; accept `SYSTEM VERSIONED` as a table type; have the scaffolder report any table type it skips.

## L5. Scaffolded date, boolean and text-like columns read as `double`

**Silent wrong values.** SQLite. The scaffold emits `std::optional<double> created_at` with `.decimal(10, 0)`, `double is_active`, `std::optional<double> birthday`. `p\out_read_fixed.txt`:
```
customer id=1 name='Jana Novak' ... created_at=2019 is_active=1 ... birthday=1951
```
(stored `'2019-03-18 14:45:10'` and `'1951-07-25'`; `orders.paid_at` reads `2024`). Text not beginning with a digit throws and fails the whole query -- `events.extra ANY = 'tag-2'`, `BOOLEAN = 'true'`: `'true' came back from a decimal column and is not a number` (`h\out_hostile_rt_sqlite.txt`). `h\gen\EveryType.h` shows the same `double` mapping for `TIME`, `STRING`, `JSON`, `UUID` and `MONEY`.

**Cause.** `sqlite_affinity` (`reader.cpp:535-557`) maps every unrecognised type to `decimal`; `cpp_type` maps `decimal` to `double` (`emit.cpp:855-861`); `parse_decimal` (`materialise.cpp:22-37`) checks `ec` but never `ptr == last`, so it returns the numeric prefix, and with no prefix throws `std::invalid_argument` (`:32`).

**Fix.** Scaffold from `declared_type`, which is already read (`reader.cpp:621`): `DATETIME`/`TIMESTAMP` -> `timestamp`, `DATE` -> `date`, `BOOLEAN` -> `bool`, anything else -> `std::string`. Require `parse_decimal` to consume the whole text and throw a `schemata::error` when it does not.

## L6. Untyped columns scaffold to `Blob`

**Silent type change the old application sees.** SQLite. `customers.notes` and `settings.value` become `std::optional<schemata::Blob>`, so a stored integer arrives as the bytes of its text (`x'3133333136'` for 13316). Updating `settings.max_cart` through the member changed the stored value from `25` (integer) to `'30'` (blob); the old code's `int(row[0])` now gets `b'30'` (`p\dump_w5.txt` vs `dump_orig.txt`).

**Cause.** An empty declared type maps to `blob` (`reader.cpp:543-545`), then to `schemata::Blob` (`emit.cpp:863`).

**Fix.** Scaffold untyped and `ANY` columns as `std::string` with a comment; longer term, a variant value type.

## L7. `INTEGER PRIMARY KEY` without AUTOINCREMENT is not identity

**Silent wrong key.** SQLite. `p\out_adopt_ensure_write.txt`:
```
insert order (id left 0): 1 -> id=0
insert second order THREW: UNIQUE constraint failed: orders.id (sqlite 1555)
```
The application's audit trigger logged `entity_id 0`. Adding `.identity()` by hand (gen6) gives `[destructive] rebuild table 'orders' (alter column 'orders.id': int64 -> int64)`; with opt-in it turns the key into `AUTOINCREMENT` and loses the status CHECK as in L1. After it, inserts get ids 1001 and 1002.

**Cause.** Identity is set only when the DDL says `AUTOINCREMENT` (`reader.cpp:593-608`, `:663-671`); `insert_statement` sends every non-identity column, including the 0 key (`dml.cpp:85-105`).

**Fix.** Treat a single-column rowid alias as identity; keep AUTOINCREMENT as a separate flag the scaffolder emits and the differ describes.

## L8. `Context::find()` does not track

**Silent lost write.** All engines. `context.h:149-154`: "Load a row by primary key, tracking it so changes to it are saved". The run:
```
find(3): balance=1239.13 ...
save_changes after modifying the found copy: 0
save_changes after track()+modify: 1
```

**Cause.** The body (`context.h:155-169`) returns `query<T>().where(...).first()` by value and never calls `track`.

**Fix.** Correct the documentation ("untracked copy; pass it to `track()`"), or track an out-parameter.

## L9. Inserts through a scaffolded entity override every column default

**Silent wrong values against the application's expectations.** All engines; run on SQLite. The scaffold emits `.default_sql("CURRENT_TIMESTAMP")` and `.default_sql("1")` with members value-initialised. A `Customer` inserted through Schemata gets `created_at NULL` and `is_active 0` (`p\dump_w5.txt`); the old code's own `INSERT` of the same row gets the current time and `1`. Neither `default_sql`'s documentation (`entity.h:226-233`) nor DESIGN says defaults never apply to Schemata's inserts.

**Cause.** `insert_statement` binds every non-identity column (`dml.cpp:85-105`); members are emitted as `{}` (`emit.cpp:359`).

**Fix.** Omit an empty `optional` column that has a default from the INSERT, and make such columns optional in the scaffold; document the rule.

## L10. `SUM` over an int64 overflow returns 0 on the servers

**Silent wrong result.** MySQL, MariaDB (the header error is tier 5). `v\out_parity.txt`:
```
sqlite   Q06 sum(big): THREW step: integer overflow (sqlite 1)
mysql    Q06 sum(big): 0     Q07 sum(ubig) (2^63 total): 0
mariadb  Q06 sum(big): 0     Q07 sum(ubig) (2^63 total): 0
```
`expr.h:746-750` claims the limit is documented and that SQLite "would have spilled to a float" -- SQLite raises, and the servers return 0.

**Cause.** `MySqlStatement::get_int64` parses the DECIMAL text with `from_chars` and ignores the result (`mysql_driver.cpp:440-443`).

**Fix.** Check `from_chars` (and `parse_double`) and raise `query_error` on failure; correct the header.

## L11. `TINYINT(1)` is scaffolded as `bool`

**Silent value change.** MySQL, MariaDB. A row with `t_tinyint1 = 5`, scaffolded as `std::optional<bool>` and copied through the entity (`h\out_hostile_rt2_*.txt`):
```
  DIFFERS t_tinyint1: original 35 -> written back 31      (hex of text "5" -> "1")
```
DESIGN documents only the forward mapping `bool` -> `TINYINT(1)` (`DESIGN.md:226`).

**Cause.** `mysql_type` maps any signed `TINYINT(1)` to boolean (`reader.cpp:1008-1013`); `ValueConverter<bool>` narrows with `!= 0` (`converter.h:39-48`).

**Fix.** Scaffold `std::int8_t` unless the column holds only 0 and 1, or say so in the generated code.

## L12. `one_of()` on a column whose name holds `"` gives phantom drift

**Phantom drift, repeated rebuild.** SQLite. (Round 3's H10 was `)` in a value; this is a quote in the column name. Same cause as trial K's K6.) `v\idents.cpp`:
```
  verify: 1 op(s)   [   widening] rebuild table 'idt' (alter column 'idt.a"b': text -> text)
  ensure again (ignore_fingerprint): 1 op(s), 7 statement(s)
```
MySQL and MariaDB clean; an `a)b` column clean everywhere.

**Cause.** The needle `CHECK ("{}" IN (` is built from the raw name (`reader.cpp:233`); the emitted DDL doubles the quote, so it never matches.

**Fix.** Build the needle with `quote_identifier(column, Dialect::sqlite)`.

## L13. The scaffolder reports success for schemas its own `validate()` refuses

**Blocked work.** All engines. On the pilot database: "scaffolded 15 table(s)", and the model fails validation:
```
  - index 'ix_customers_domain' names column 'email_domain', which customers does not have
  - index 'ix_customers_email_lower' names column '', which customers does not have
  - table 'notes_fts' has no primary key
```
The five FTS5 shadow tables were also scaffolded as entities. Hostile schemas, all exit 0 (`h\out_hostile_*.txt`): `DECIMAL(19,4)` passes on all three although the `cpp_type` comment at `emit.cpp:856-859` claims `validate()` refuses it; a table with no primary key passes on all three; a MySQL functional index `((lower(name)))` becomes `e.index({""}, ...)`; a prefix index on `TEXT` passes on both servers.

**Cause.** `guard_generatable` (`emit.cpp:664-793`) never applies the model rules; a NULL index column name becomes `""` (`reader.cpp:704-708`); `pragma_table_info` hides the generated column (`:614-615`); `sqlite_table_names` includes virtual and shadow tables (`:559-570`).

**Fix.** Validate the would-be model before writing any file; skip virtual tables and their shadow tables; emit an unmodellable index as a comment.

## L14. An index the model cannot express is permanent destructive drift

**Blocked work.** SQLite. After the minimal hand-fix for L13, `verify_schema` against the original database reports two `[destructive] drop index` operations (`ix_customers_domain`, `ix_customers_email_lower`). The team's first real change (gen3: a column, an index, a table) is refused whole (E0 in `p\out_evolve.txt`). The only way forward is `allow_destructive`, which drops the application's `lower(email)` lookup index and the index on the generated column, and has to be passed on every change after -- switching off the protection L1 and L7 need. With the indexes gone, E1 applies cleanly.

**Cause.** An index in the database but not in the model is a destructive `drop_index` (`differ.cpp:526`); `ensure_schema` refuses the whole diff when anything in it is destructive (`manage.h:25-30`); no model construct can declare such an index.

**Fix.** Treat indexes the reader cannot model as unmanaged -- left out of the diff and reported as a note -- or add `e.unmanaged_index(name)`.

## L15. `ADD COLUMN ... NOT NULL DEFAULT CURRENT_TIMESTAMP` is classified additive

**Blocked work.** SQLite. E3:
```
THREW ... executing 'ALTER TABLE "orders" ADD COLUMN "created_utc" TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP': Cannot add a column with non-constant default (sqlite 1)
```
`verify_schema` still reports `[additive] add column`, and every `ensure_schema` fails. Nothing half-applied (one transaction).

**Cause.** A column with a default is always additive (`differ.cpp:455-456`); the default is emitted verbatim (`ddl.cpp:609`).

**Fix.** On SQLite, plan a rebuild for a non-literal default, or refuse it in `validate()`.

## L16. Server scaffold maps generated columns as writable and BIT as `std::string`

**Blocked work.** MySQL, MariaDB. Copying row k=1 of `every_type` through the scaffolded entity:
```
MySQL   (all mapped)         : The value specified for generated column 't_gen_v' ... is not allowed. (mysql 3105)
MySQL   (generated unmapped) : Data too long for column 't_bit1' at row 1 (mysql 1406)
MariaDB (all mapped)         : Data too long for column 't_bit1' at row 1 (mariadb 1406)
MariaDB (BIT unmapped)       : The value specified for generated column 't_gen_v' ... has been ignored (mariadb 1906)
```
With both unmapped, every other type round-trips (see What held).

**Cause.** `EXTRA` is checked only for `AUTO_INCREMENT` (`reader.cpp:1109`), so generated columns look writable; `BIT` falls through to `text` (`reader.cpp:1047-1048`) and is bound as a string.

**Fix.** Read `GENERATED` from `EXTRA` and scaffold such columns read-only (skipped by INSERT and UPDATE); map `BIT(n)` to an unsigned integer.

## L17. `schemata.exe` cannot open a SQLite database whose path contains a non-ASCII character

**Blocked work.** SQLite CLI. The same database in three directories (`awk\out_cli_paths.txt`):
```
path with spaces only         -> would write 16 file(s) for 15 table(s)   exit=0
path with Latin-1 (e-acute)   -> cannot open '...\caf? dir\pilot copy.db': unable to open database file   exit=1
path with CJK                 -> cannot open '...\?? dir\pilot copy.db': unable to open database file     exit=1
```
The library opens the same path fine when given UTF-8 (`awk\out_upath.txt`: open, verify, read and a tracked write all succeed).

**Cause.** `main(int, char**)` (`tools\scaffold\main.cpp:303-304`) receives the ANSI code page, and `open()` passes those bytes to SQLite, which requires UTF-8 (`main.cpp:233`).

**Fix.** `wmain` or `CommandLineToArgvW`, converted to UTF-8; `--out` has the same problem.

## L18. Read-only operations change the application's database

**Consistency.** SQLite. `schemata.exe scaffold` switched a `journal_mode=delete` database to `wal` permanently. `verify_schema` -- documented "Attest only: report drift without changing anything" (`manage.h:49-50`) -- does the same (`journal before verify: delete`, `after verify: wal`). WAL needs shared memory, is unsafe on network filesystems, and adds `-wal` and `-shm` files the application's backups do not know about. A mistyped path:
```
nonexistent path -> schemata: the database has no tables to scaffold   exit=1; file now exists: True; size: 4096
```

**Cause.** The driver always opens `READWRITE|CREATE` (`sqlite_driver.cpp:493`) and enables WAL by default (`:518-522`); the CLI uses the defaults (`main.cpp:233`). The library default is documented (`sqlite.h:22-34`); its use by the CLI and its effect on "attest only" are not.

**Fix.** CLI: open `SQLITE_OPEN_READONLY` with `wal=false` and refuse a missing file. Offer a read-only option for verification.

## L19. The default busy timeout does not absorb contention from another process; `SQLITE_BUSY` has no retryable class

**Consistency (no data loss).** SQLite. `c\run_co.ps1` runs three processes against one WAL file for 330 s: `py_app.py writer` (raw SQL, `BEGIN IMMEDIATE`, a ledger row, an order, 1-3 lines, a counter and a balance), `py_app.py maint` (reads the view, `wal_checkpoint(TRUNCATE)` every 20 s), and `coexist.exe` (a `Context` writer doing the same through the scaffolded model, plus a reader thread).

| run | busy timeout | Python commits | Schemata commits | Python errors | Schemata SQLITE_BUSY | lost writes | integrity / FK |
|---|---|---|---|---|---|---|---|
| 1 | 5 s | 204,700 | 72,891 | 0 | 5 (270-300 s) | 0 | ok / 0 |
| diag | 5 s | 227,590 | 69,173 | 0 | 2 (123.0 s, 183.1 s) | 0 | ok / 0 |
| busy20 | 20 s | 158,846 | 47,726 | 0 | 0 | 0 | ok / 0 |

Every error was `executing 'BEGIN IMMEDIATE': database is locked (sqlite 5)`. The diagnostic run timestamped every error and checkpoint: no checkpoint ran in the 5 s before either error (nearest at 122.4 s, 0.13 s long, and 163.2 s, 1.24 s long). So it is writer starvation -- SQLite's polling busy handler lost every race for 5 s. With 20 s nothing surfaced, even with checkpoints up to 4.8 s.

**Held in every run:** failed transactions rolled back whole with nothing logged; every logged commit is in the ledger and nothing unlogged is; counters match; the application's `order_items_total` trigger consistent; `integrity_check` ok; `foreign_key_check` empty.

**Why it is a finding.** DESIGN presents WAL plus a busy timeout as what makes concurrency work (`DESIGN.md:265-266`), but the 5 s default was not enough beside a busy co-tenant, and when it fails the error is a bare `query_error` with native code 5 (`error.h:73`, via `sqlite_driver.cpp:49`), with no busy or lock-timeout class to catch and retry.

**Fix.** A documented retryable `busy_error` for SQLITE_BUSY/LOCKED (and MySQL 1205/1213); an optional retry policy on `Context::transaction`; document that the timeout is not fair against another writer.

## L20. `validate()` admits reserved and unstorable table names

**Guard.** All engines. `v\out_idents.txt`:
```
table 'sqlite_x'         validate 0; SQLite: object name reserved for internal use (sqlite 1); servers: see L4
table '__schemata_meta'  validate 0; all three: preparing 'INSERT INTO "__schemata_meta" ("key","value")...': no column named key
64 x U+00E9 table name   validate 0; MySQL: path length too long for table (mysql 3913)   (MariaDB and SQLite accept it)
```

**Cause.** `identifier_problem` (`identifier.cpp:154-231`) has no reserved-prefix rule. The MySQL limit comes from how Windows filenames encode non-ASCII table names.

**Fix.** Refuse the `sqlite_` and `__schemata_` prefixes on every dialect; document the server filename limit.

## L21. Undocumented result divergences

**Consistency.** All engines.
- `AVG` over integers (1, 1, 2): SQLite `1.3333333333333333`; MySQL and MariaDB `1.3333`. The header says only "Always fractional" (`expr.h:793`); the servers return DECIMAL scaled by `div_precision_increment`, parsed from text.
- -0.0 keeps its sign on MySQL, loses it on SQLite and MariaDB.
- Invalid UTF-8 text: stored by SQLite, refused by both servers (1366). Identifiers get a UTF-8 guard; values do not.

None is in DESIGN, which does document the collation divergences (`DESIGN.md:321-408`).

**Fix.** Cast integer `AVG` to DOUBLE on the MySQL family; document the other two, or guard invalid UTF-8 at bind time.

---

## What held

- **Binding** (`v\out_values2.txt`). NaN, +inf and float NaN refused before the statement is built, same message on all three. uint64 >= 2^63 refused on SQLite, round-trips on the servers. Round-trip: int64 min/max, int32 min, denorm_min, DBL_MAX, FLT_MAX; embedded NUL, including as a `where()` comparand ("a" does not match "a\0b"); 4-byte UTF-8; 32,000 bytes of 2-byte text; 3 MiB blobs everywhere, 70 MiB on SQLite; timestamps at microsecond precision from 0001-01-01 to 9999-12-31 23:59:59.999999 on all engines, including 1969-12-31 23:59:59.999999. `d < +inf` works on SQLite now (item 38). A 70 MiB blob over `max_allowed_packet` on the servers is refused with a clean `connection_error`.
- **Parity** (`v\out_parity.txt`). All three agree on count, integer SUM, AVG over nullable int32, `count_distinct`, min/max of uint64 and timestamps, `group_by` + `having`, `skip` without `take`, `take(0)`, `skip` past the end, empty `in()`, NULLs first ascending and last descending, ASCII `LIKE`, and microsecond timestamp predicates. Two documented differences: equality and ordering of `north`/`North`/`north `/`Arger` (A-umlaut) follow the collation divergence (`DESIGN.md:321-408`), and the server `update()` count for a no-op follows `context.h:258-264`.
- **Identifiers.** Names with all three quote characters, a dot, a leading space, `?`, or the reserved word `select` created, inserted and verified clean twice on all three engines. `validate()` correctly refused columns differing only in case, SQLite's schema-wide index namespace, and auto-generated names over 64 characters.
- **Scaffolder naming** (items 29-31, 39). Keywords became `class_`, `delete_`, `int_`; `std`, `schemata`, `model`, `e`, `m`, `_2fast`, `a_b`, `ev_il` and `cafe`-with-accent (`cafu0000E9`) compiled at /W4; table and column collisions refused, naming every clash. With no client DLL on PATH, `schemata.exe --version`, `--help` and a SQLite scaffold work, and a MySQL scaffold names the missing DLL.
- **Server types** (L16's columns unmapped), byte for byte on both servers: `SET`, `ENUM`, `JSON`, `YEAR`; `TIME '-838:59:59'`, `DATETIME(6)`, `TIMESTAMP(3) ON UPDATE`; `DECIMAL(15,2)`; `BIGINT UNSIGNED` max, `INT UNSIGNED`, `SMALLINT`, `MEDIUMINT`; `FLOAT 0.1`, `DOUBLE`; `MEDIUMTEXT`, `LONGBLOB`, `BINARY(16)`, `VARBINARY`, `CHAR(36)`.
- **Packaging.** Every components-based consumer built; a MariaDB-only consumer configures, builds and connects; a consumer naming no components needs every client, which is documented (`SchemataConfig.cmake:27-50`, README).
- **Adoption.** Additive evolution (a column, an index, a table with two foreign keys) applied cleanly once L14's indexes were gone; `verify_schema` then clean, and all constraints, triggers, the view, FTS, `user_version` and the generated column intact. Rebuilds preserved rows, application triggers, the view, FTS, the AUTOINCREMENT sequence and FK integrity. Pre-existing orphans were neither refused nor blamed. A tracked update writes only the changed columns, so the application's `AFTER UPDATE OF balance` trigger fired as for its own updates.
- **Coexistence.** About 780,000 commits across three runs: no lost or unlogged write; integrity and FK clean; application triggers consistent.
- **Awkward files.** Hot journal (a process killed mid-transaction, 224 KB `-journal`): rolled back on first use -- no CRASHED names, 3,017 lines, no marker row, integrity ok. Stale WAL (killed with autocheckpoint off, 412 KB `-wal`): all 50 committed rows visible, uncommitted ones not. Read-only file, rollback and WAL mode: open, verify and read work; writes fail cleanly. UTF-8 non-ASCII path through the library: works.

## Server clean-up

Checked at the end with the servers' own clients (`L\out_cleanup.txt`): 3306 `SHOW DATABASES LIKE 'schemata%'` -> one row, `schemata_test_773205919244000`; 3306 `mysql.user LIKE 'schemata%'` -> empty; 3307 `SHOW DATABASES LIKE 'schemata%'` -> one row, `schemata_test_774084132552000`.

Neither remaining database belongs to this trial: trial L's names are at most 9 digits (`rng() % 1000000000`); these are 15 digits, matching trial J's generator (`J\common.h:137`, timestamp + pid + counter). Trial J was still running; an earlier check found two different J-format names that had disappeared by the final check. Per the rules, not touched.

Every database this trial created was dropped by exact name, each drop logged: `values` 453118028, 257820038, 409744245, 569630692; `parity` 588049797, 442577612; `mksrv` 690303744, 923495862, 21963037, 504167177, 119176081, 613875337, 705876543, 289642866; `idents` one per case, no DROP FAILED line. No server users created; no GLOBAL variable changed.

## Verdict

**Not safely, today.** Reading and writing alongside the old code works: coexistence, crash recovery and the binding guards all held. What stops a team is the path from scaffold to the first schema change:

1. **The scaffold misreads the schema**: dates and booleans come back as numbers (L5); untyped columns change storage class on write (L6); the rowid key inserts 0 (L7); inserts ignore defaults (L9); the output does not validate without hand edits (L13).
2. **The first schema change can damage the database**: a widening change rebuilds a table without asking, dropping CHECK, WITHOUT ROWID and declared types (L1); `on_update_now` on a WITHOUT ROWID table stops the old application's updates (L2).
3. **Ordinary evolution is blocked**: expression and partial indexes force `allow_destructive` on every change (L14), which removes exactly the protection 1 and 2 need; a `CURRENT_TIMESTAMP` column cannot be added (L15).

A team that hand-types the scaffold and keeps every change strictly additive can work today, provided its database has no expression indexes, no WITHOUT ROWID table with `on_update_now`, and no column widening. **L1, L5, L7, L13 and L14 are what must change before a pilot can be recommended.**

---

## Findings, one line each

```
L1  | 1 | sqlite          | SQLite rebuilds regenerate the table from the model and silently discard CHECK/UNIQUE/WITHOUT ROWID/STRICT/generated columns/declared types; a widening rebuild does so with no opt-in
L2  | 1 | sqlite          | on_update_now trigger keyed on rowid: on a WITHOUT ROWID table every UPDATE fails for all clients; beside a column named rowid it stamps other rows
L3  | 1 | sqlite, mariadb | date{} / invalid date / year > 9999 is stored and can never be read back; one row makes the table unreadable
L4  | 1 | mysql, mariadb  | Server reader hides existing tables (sqlite_*, MariaDB system-versioned): phantom create table, ensure_schema fails on every re-read
L5  | 2 | sqlite          | Scaffolded DATETIME/DATE/TIME/TIMESTAMP/BOOLEAN/ANY/STRING/JSON/UUID/MONEY read as double: '2019-03-18 14:45:10' reads 2019, others throw
L6  | 2 | sqlite          | Untyped columns scaffold to Blob; values arrive as text bytes, a write changes the stored type (25 -> '30' blob)
L7  | 2 | sqlite          | INTEGER PRIMARY KEY without AUTOINCREMENT is not identity: insert stores id 0; fixing it is a destructive rebuild described as int64 -> int64
L8  | 2 | all             | Context::find() does not track despite its documentation; changes are silently not saved
L9  | 2 | all             | Inserts through a scaffolded entity override every column default (created_at NULL, is_active 0)
L10 | 2 | mysql, mariadb  | SUM over an int64 overflow returns 0; expr.h wrongly says SQLite would spill to a float (it raises)
L11 | 2 | mysql, mariadb  | TINYINT(1) scaffolded as bool: stored 5 reads true and is written back as 1
L12 | 2 | sqlite          | one_of() on a column whose name holds a double quote: phantom drift, table rebuild on every ensure_schema
L13 | 3 | all             | Scaffolder reports success for schemas whose model validate() refuses (expression/functional index as column '', generated-column index, FTS tables, no PK, DECIMAL(19,4), TEXT prefix index)
L14 | 3 | sqlite          | An index the model cannot express is permanent destructive drift; every additive change refused until the app's indexes are dropped
L15 | 3 | sqlite          | ADD COLUMN NOT NULL DEFAULT CURRENT_TIMESTAMP classified additive; SQLite refuses it, every ensure_schema fails
L16 | 3 | mysql, mariadb  | Server scaffold maps generated columns as writable and BIT as std::string: no row of such a table can be inserted
L17 | 3 | sqlite (CLI)    | schemata.exe cannot open a SQLite path containing a non-ASCII character (ANSI argv)
L18 | 4 | sqlite          | Read-only operations change the app's database: scaffold and verify_schema switch it to WAL permanently; a mistyped path creates a database
L19 | 4 | sqlite          | Default 5 s busy timeout does not absorb a co-tenant writer (7 SQLITE_BUSY in 11 min; 0 at 20 s); surfaces as generic query_error, no retryable class
L20 | 4 | all             | validate() admits sqlite_* and __schemata_meta table names, and a non-ASCII name MySQL on Windows cannot store
L21 | 4 | all             | Undocumented divergences: AVG precision on servers (1.3333), -0.0 sign on SQLite/MariaDB, invalid UTF-8 stored by SQLite only
```
