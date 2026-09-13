# Trial F -- the scaffolder, its guards, and the shipped package

Round 2. An adversarial trial against the **installed package**, aimed at the
reverse-engineering path: escaping of database metadata into generated C++,
the collision guard added in round 1, the round trip over real schemas,
enumeration and text fidelity, identifier validation, and the package as a
consumer actually sees it.

Method: a real CMake consumer project against `pkg/`, plus the `schemata.exe`
CLI. Every claim was produced by creating a schema, scaffolding it,
**compiling the scaffold**, and running `verify_schema` against the live
database. Harness soundness was proved with a negative control -- adding an
unmodelled column produced

```
[destructive] drop column 't.sentinel_extra' (not in the model)
```

so `DRIFT: none` is a real result and not a vacuous pass.

**Verification status.** F1, F2, F3, F5, F6, F7 and F8 have been **confirmed
statically against the source**, independently of the trial's runs; each is
noted in place. F4 is on the trial's word.

This trial found **no crashes in the library** and **no data loss**. What it
found is a single structural gap -- *the scaffolder does not hold its own
output to the rules the rest of the library enforces* -- showing up in four
places, plus one real phantom-drift path, one packaging defect, and one
false-positive refusal that locks out entire writing systems.

---

## F1. A column named `NULL` generates C++ that does not compile

**Build break. Any engine that permits the name.**

`identifier()` escapes C++ *keywords* (`class` -> `class_`, `int` -> `int_`,
`operator` -> `operator_`, `template` -> `template_`) but not standard
*macros*.

```sql
create table t(id int auto_increment primary key, `NULL` varchar(32) null);
```

```
schemata scaffold --from mysql://root@localhost:3306/... --out gen_null
```

```cpp
struct T {
    std::int32_t id{};
    std::optional<std::string> NULL{};
};
```

```
gen_null\T.h(17,32): error C2059: syntax error: 'constant'
gen_null\T.h(17,36): error C2334: unexpected token(s) preceding '{'; skipping apparent function body
gen_null\NullCtx.h(21,9): error C2589: 'constant': illegal token on right side of '::'
gen_null\NullCtx.h(21,9): error C2062: type '<error>' unexpected
```

`NULL` breaks unconditionally -- `<string>` defines it. With `<windows.h>`
included before the generated headers, which is the default in a great many
Windows codebases, `interface` and `small` break too:

```
gen_macro\T.h(19,32): error C2236: unexpected token 'struct'. Did you forget a ';'?    <- column `interface`
gen_macro\T.h(20,32): error C2628: 'std::optional<std::string>' followed by 'char' is illegal  <- column `small`
```

The scaffolder reports success (exit 0) and hands back a header that cannot
be compiled.

**Fix.** Extend the reserved-word list `identifier()` consults from keywords
to keywords *plus* the standard macro set (`NULL`, `errno`, `assert`), and
add the common platform macros that collide in practice (`min`, `max`,
`interface`, `small`, `far`, `near`). Suffix with `_` exactly as the keyword
path already does.

---

## F2. The scaffolder emits models its own `validate()` rejects

**Silent wrong result / usability. All engines.**

One structural gap with three demonstrations. The scaffolder applies the
collision guard but does **not** apply `identifier_problem()` to what it
writes, nor the `one_of()` rules to the enumerations it reads. Each of these
is a legal, existing database schema; each scaffolds with exit 0; each
compiles clean; each throws the moment the consumer uses it.

**(a) Control characters in identifiers (MySQL/MariaDB).** MySQL accepted all
of `has\nnewline`, `has\ttab`, `has\rcr`, `ctrl\x01soh`, `esc\x1bhere`,
`del\x7fx` as column names.

```
EXCEPTION: schemata: the model has 6 problem(s):
  - t.has
newline: identifier contains a control character
  - t.has	tab: identifier contains a control character
  - t.hascr: identifier contains a control character
  - t.ctrlsoh: identifier contains a control character
  - t.eschere: identifier contains a control character
  - t.delx: identifier contains a control character
```

**(b) Trailing space in an identifier (SQLite).** A SQLite table
`trailing space ` scaffolds and compiles, then:

```
VALIDATE: table 'trailing space ': identifier ends with a space
EXCEPTION: schemata: the model has 1 problem(s):
  - table 'trailing space ': identifier ends with a space
```

**(c) `one_of()` values containing a quote or a backslash (MySQL/MariaDB).**

```
EXCEPTION: schemata: the model has 12 problem(s):
  - e_backslash.v: one_of() value 'a\b' contains a quote or a backslash. The engines escape
    those differently, so the column would accept different values on each
  - e_quotes.v: one_of() value ''single' contains a quote or a backslash. ...
  - e_sqlinject.v: one_of() value 'z'; drop table t; --' contains a quote or a backslash. ...
```

The scaffolder's whole job is to reverse-engineer existing schemas, and it
reports success on schemas it already knows the rest of the library will
refuse. The failure lands at runtime in the consumer's program rather than at
scaffold time, where it could say something useful.

**Fix.** Run `identifier_problem()` over every emitted table, column, index
and foreign-key name, and the `one_of()` rule over every enumeration, in the
same pass as `guard_generatable()`. Refuse with the same shape of message.
The collision guard already proves the pattern works.

---

## F3. Invalid UTF-8 passes `identifier_problem()`, and MySQL then truncates the name into permanent phantom drift

**Phantom drift / silent wrong result. MySQL. MariaDB fails loudly; SQLite
unaffected.**

The reworked check correctly refuses characters outside the BMP but does not
validate UTF-8 at all, so an ill-formed sequence sails through. The realistic
trigger on a cp1252 machine is a name read from a latin-1 config file, or a
`substr()` that splits a multi-byte character.

Column name = `caf` + `0xE9`:

```
column name bytes: 63 61 66 e9
identifier_problem(mysql)  = OK (accepted)
identifier_problem(sqlite) = OK (accepted)
model.validate(): 0 problem(s)

ensure_schema: applied 1 statement(s)
   SQL: CREATE TABLE `t` (
  `id` INT NOT NULL AUTO_INCREMENT,
  `caf?` VARCHAR(16) NOT NULL,
  PRIMARY KEY (`id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4

verify_schema: DRIFT against the schema it just created
2 difference(s) between the model and the database:
  [destructive] add column 't.caf?'
  [destructive] drop column 't.caf' (not in the model)

verify_schema (2nd run): 2 operation(s)
server has column: 63 61 66   ("caf")
```

MySQL created the column as `caf`, dropping the invalid byte; the model
believes it is `caf\xE9`. The diff never converges, and because both
operations are classified destructive, `ensure_schema` refuses the **entire**
diff from then on -- the schema is un-healable without `allow_destructive`.

Engine split, verified:

| engine | behaviour |
| --- | --- |
| MySQL 8.4 | silent truncation, permanent phantom drift |
| MariaDB 12.3 | server refuses loudly: `Invalid utf8mb4 character string: 'caf\xE9' (mariadb 1300)` |
| SQLite | stores the bytes verbatim, `verify_schema: no drift` |

MariaDB's refusal is still a library gap -- validation should have caught it
-- but it is not silent.

**Fix.** `identifier_problem()` already walks the string to count characters
and detect astral code points. Have that same walk reject ill-formed UTF-8:
truncated sequences, lone continuation bytes, overlongs, surrogates,
`0xFE`/`0xFF`. One extra branch in code that already exists.

---

## F4. `SnapshotColumn::allowed` does not decode MySQL's `\n` and `\r` escapes in `ENUM` DDL

**Silent wrong result. MySQL, MariaDB.**

`allowed` is documented public API reporting what the server stores. It
handles `''`, `\\` and `\'` correctly, but not `\n` or `\r`.

Server DDL for `enum('a\nb','c\td','e\rf')`:

```
SHOW CREATE: b"  `v` enum('a\\nb','c\td','e\\rf') DEFAULT NULL,"
info_schema: b"enum('a\\nb','c\td','e\\rf')"
```

The tab is a literal byte; the newline and CR come back as two-character
backslash escapes. Library versus server, byte for byte:

```
newline      lib=3    asked=3     DIFFERS from what we asked    insert-roundtrip: FAILED at [0, 2]
      [0] asked=b'a\nb'  lib=b'a\\nb'
      [2] asked=b'e\rf'  lib=b'e\\rf'
```

Ground truth, by inserting each:

```
real newline a<LF>b    ACCEPTED, stored bytes=b'a\nb'
library value          REJECTED: (1265, "Data truncated for column 'v' at row 1")
```

So `allowed[0]` is a 4-character string the server will not accept, standing
in for the 3-character member it holds. The scaffold carries it through:
`SCH_PROP(e, v).one_of({"a\\nb", "c\td", "e\\rf"});`

Mitigating: the mis-decode always leaves a stray backslash, so F2(c) catches
it as a validation error rather than letting it become silent drift.

**Fix.** Extend the unescape table used when parsing the `ENUM` spelling to
cover `\n \r \0 \b \Z` alongside the `\\` and `\'` it already handles.

---

## F5. `--namespace` and `--context` are pasted into the generated C++ unvalidated

**Code injection (operator-supplied) / usability. All engines.**

Every name taken from the *database* is carefully escaped. The two names
taken from the *command line* are not checked at all.

```
schemata scaffold --from sqlite:... --out ctxbad --context "1bad name!" --namespace "not a ns!"
  ctxbad\1bad name!.h
scaffolded 1 table(s) into ctxbad
```

```cpp
namespace not a ns! {
} // namespace not a ns!
struct schemata::Entity<not a ns!::T> {
inline schemata::Model make_1bad name!_model() {
```

Exit 0, "scaffolded 1 table(s)", output does not compile. It is a genuine
injection channel rather than mere mangling:

```
schemata scaffold ... --namespace "x{}int*pwned=nullptr;namespace_y"
```

```cpp
namespace x{}int*pwned=nullptr;namespace_y {
} // namespace x{}int*pwned=nullptr;namespace_y
struct schemata::Entity<x{}int*pwned=nullptr;namespace_y::T> {
    m.add<x{}int*pwned=nullptr;namespace_y::T>();
```

The generated header now declares a global and opens a different namespace.
It is the operator's own argument, so this is a footgun rather than a
privilege boundary -- but it becomes one the moment `--namespace` is fed from
a CI variable or a config file.

**Fix.** Validate `--context` against the existing identifier rules and
reject rather than silently rewrite (the file name and factory name must stay
predictable). Validate `--namespace` as a `::`-separated list of identifiers,
since `a::b` is legitimate and already works.

---

## F6. `find_package(Schemata CONFIG REQUIRED)` hard-requires MySQL *and* MariaDB even for a SQLite-only consumer, and no `COMPONENTS` name works

**Packaging. Every consumer.**

A clean consumer linking only `Schemata::core` + `Schemata::sqlite`,
configured with only `CMAKE_PREFIX_PATH`:

```
CMake Error at .../FindPackageHandleStandardArgs.cmake:290 (message):
  Could NOT find MySQLClient (missing: MySQLClient_LIBRARY MySQLClient_INCLUDE_DIR)
Call Stack (most recent call first):
  .../pkg/lib/cmake/Schemata/modules/FindMySQLClient.cmake:21 (find_package_handle_standard_args)
  .../CMakeFindDependencyMacro.cmake:93 (find_package)
  .../pkg/lib/cmake/Schemata/SchemataConfig.cmake:40 (find_dependency)
  CMakeLists.txt:5 (find_package)
```

`SchemataConfig.cmake` calls `find_dependency(MySQLClient)` and
`find_dependency(MariaDBClient)` unconditionally, before any target is
requested. The config explains *why* it must resolve them before reading the
targets file -- but that is exactly what components are for, and components
are broken: `check_required_components(Schemata)` is present but no
`Schemata_<comp>_FOUND` is ever set, so **every** component name fails even
with all libraries found:

```
COMPONENTS core   -> FAILED
COMPONENTS sqlite -> FAILED
COMPONENTS mysql  -> FAILED
COMPONENTS Sqlite -> FAILED
COMPONENTS SQLite -> FAILED
```

```
  Found package configuration file: .../SchemataConfig.cmake
  but it set Schemata_FOUND to FALSE so package "Schemata" is considered to be NOT FOUND.
```

A consumer who only wants SQLite must install two database client libraries
they will never link, and the documented escape hatch is a trap.

**Fix.** Set `Schemata_core_FOUND` / `_sqlite_FOUND` / `_mysql_FOUND` /
`_mariadb_FOUND` in the config; gate each `find_dependency` on whether that
component was requested, defaulting to all when none are named; and split the
targets file per engine so an unrequested engine's link interface is never
read.

Note this contradicts nothing in `tests/consumer`, which links *every* engine
present and therefore never exercises the partial case.

---

## F7. Non-ASCII identifiers are mangled byte-wise, so two same-length non-ASCII names in one table are refused outright

**False positive. All engines. The guard is correct; the mangling upstream is
not.**

`identifier()` replaces each non-ASCII **byte** with `_`, destroying all
information. `名前` (6 bytes) and `住所` (6 bytes) both become `______`. The
collision guard then -- correctly, on the evidence it has -- refuses:

```
schemata: schemata: this schema cannot be scaffolded into distinct C++; 1 collision(s):
  - columns '名前' and '住所' of table 't' both generate the member '______'
  - columns 'имя' and 'адр' of table 't' both generate the member '______'
  - tables '住所' and '名前' both generate the entity 'Entity', so both would be written
    to 'Entity.h' and only one would survive
  - columns 'prénom' and 'prènom' of table 't' both generate the member 'pr__nom'
```

This is not exotic. It means a Japanese, Chinese, Korean, Russian, Greek,
Hebrew, Arabic or Thai schema with two same-length non-ASCII columns in any
one table **cannot be scaffolded at all**, and two-character CJK column names
always collide with each other.

Classed as a defect rather than a design decision because the guard's message
frames it as a property of the schema ("both generate the member") when it is
a property of the mangling.

**Fix.** Mangle per code point rather than per byte, and encode non-ASCII code
points distinguishably (`u540D_u524D`); failing that, disambiguate with a
numeric suffix rather than refusing.

---

## F8. Error messages carry a doubled `schemata: schemata: ` prefix

**Usability. All engines.**

```
schemata: schemata: this schema cannot be scaffolded into distinct C++; 5 collision(s):
schemata: schemata: cannot open 'does/not/exist.db': unable to open database file
schemata: schemata: connecting to localhost:3306 as 'root': Access denied for user 'root'@'localhost' (using password: YES) (mysql 1045)
```

Argument-parsing errors have one, correctly:

```
schemata: unknown option '--wat'
schemata: --context needs a value
```

The library exception text already begins `schemata: ` and the CLI prepends
its own.

**Fix.** Print `e.what()` unprefixed for exceptions originating in the
library.

---

## What did not break

The larger half of the result. Everything below was actively attacked and
held.

**Round 1's escaping fix holds completely.** 25 hostile column names created
on MySQL, scaffolded, compiled with no errors *and no warnings*, verified
byte-for-byte against the server:

```
TABLE b't': 25 columns byte-identical
RESULT: ALL BYTE-IDENTICAL
DRIFT: none
```

Names included `has"quote`, `has\back`, `ends_bs\` (trailing backslash -- the
classic literal-terminator break), `ends_dq"`, `mix\"end`, `a*/b`, `a??/b`,
`a????b`, `first name`, `a.b`, `class`, `int`, `operator`, `template`, `max`,
`interface`, `#include <cstdio>`, `#define EVIL 1`, `café`, `中文列`,
`éaccent`, `123start`, `a{b}c`, `%s %d {} {0}`. Emitted forms are correct:
`e.prop("ends_bs\\", ...)`, `e.prop("mix\\\"end", ...)`, control characters as
zero-padded 3-digit octal (`"ctrl\001soh"`, `"esc\033here"`, `"del\177x"` --
the padding matters, a 1- or 2-digit octal escape followed by a digit would
swallow it). Format-string-shaped names are passed as data, never as a
format. Raw UTF-8 is written without a BOM and MSVC 19.51 round-tripped it
exactly.

Critically, **the mapping is not silently wrong**: where the mangled member
name differs from the column name the scaffolder emits the explicit
`e.prop("first name", &T::first_name)` form, and only uses `SCH_PROP` (which
derives the column name from the member) when the two are identical. That was
the round-1 defect and it is closed.

**Index and foreign-key names held.** `idx"quote`, `idx\slash`, `idx\`,
`idx*/block`, `idx??/tri`, `idx 名前`, `#define IDX`, and FK `fk"quote`, all
created on MySQL, generated correctly (`e.index({"a","b"}, false, "idx\\");`,
`.constraint_name("fk\"quote")`), compiled clean, `DRIFT: none`. The
FK-backing index was correctly recognised as `constraint_backed` and not
emitted as a separate object.

**The round trip on all seven real `hbw_*` schemas held perfectly.** 116 base
tables, 1489 columns, scaffolded from live MariaDB, compiled, verified
against the database they came from:

```
hbw_accounts   DRIFT: none      hbw_admin_dashboard  DRIFT: none
hbw_characters DRIFT: none      hbw_commerce         DRIFT: none
hbw_logistics  DRIFT: none      hbw_q224_control     DRIFT: none
hbw_world      DRIFT: none
```

All seven compiled with zero errors. The 28 views in `hbw_world` were
correctly excluded (82 objects -> 54 tables). `verify_schema` wrote nothing:
no `__schemata_meta` appeared in any `hbw_*` database.

**The identifier length limit is exactly right and counts characters, not
bytes.** Probed at the boundary in four encodings and cross-checked against
what MySQL actually accepts:

| name | bytes | library | MySQL server |
| --- | --- | --- | --- |
| 64 x ASCII | 64 | OK | OK |
| 65 x ASCII | 65 | `65 characters, limit is 64` | refused (1059) |
| 64 x `é` | 128 | OK | OK |
| 65 x `é` | 130 | `65 characters, limit is 64` | refused (1059) |
| 64 x `中` | 192 | OK | OK |
| 65 x `中` | 195 | `65 characters, limit is 64` | refused (1059) |
| 64 x `a`+combining acute | 192 | `128 characters, limit is 64` | refused (1059) |

Exact agreement at every boundary, including that combining marks count
separately -- which is what MySQL does too. No length bypass found: 200 x
`0xFF` reports "200 characters", 100 x `0xC3` reports "100 characters".

**The BMP guard prevents a real silent corruption.** MySQL *accepts* a
`CREATE` with an astral identifier and then stores `?`:

```
len1_4byte    lib: identifier contains a character outside the Basic Multilingual Plane...
              server: OK-but-changed:3f
mixed_astral  "ok_<emoji>" -> server stored 6f6b5f3f ("ok_?")
```

Without the guard you would get a column named `?` while the model believed
otherwise. Refusing is right and the message explains why.

**Path traversal through table names into generated file paths held.** SQLite
tables named `../../pwned_traversal`, `..\..\pwned_backslash`,
`C:/absolute_pwned`, `sub/dir/nested`, `trailing_dot.` all produced files
**inside** `--out` and nowhere else. Windows reserved device names (`aux`,
`con`, `prn`, `com1`) produced `Aux.h`/`Con.h`/`Prn.h`/`Com1.h` which both
created and compiled correctly on Windows 11 + MSVC 19.51. Whole set compiled
clean, `DRIFT: none`.

**The collision guard fires on everything constructible, names both sides, and
is transactional.**

```
- columns 'a*/b' and 'a/*b' of table 't' both generate the member 'a__b'
- columns 'first name' and 'first-name' of table 't' both generate the member 'first_name'
- columns 'a b' and 'a_b' of table 't' both generate the member 'a_b'
- tables 'user' and 'users' both generate the entity 'User', so both would be written
  to 'User.h' and only one would survive
- tables '1x' and '_1x' both generate the entity '_1x', ...
- tables '---' and '___' both generate the entity 'Entity', ...
- table 'schemas' generates the entity 'Schema', which is also the context name;
  pass --context to name the context something else
```

The context clash even names the remedy. **Nothing is written on refusal,
even over a populated output directory** -- scaffolding a good schema, then
introducing both a collision and a new valid table, and re-running:

```
exit=1
### files AFTER the refused run:
  Alpha.h  6C1E410979F8  346b     <- byte-identical to before
  Beta.h   00597071244E  344b     <- byte-identical to before
  PCtx.h   76AFDF05AAF8  1028b    <- byte-identical to before
```

No `Gamma.h`, no partial write, no clobbering.

**No false positives other than F7.** Unicode normalisation does *not*
wrongly collide: NFC `café` and NFD `café` produce distinct members `caf__`
and `cafe__`, distinct entities `Caf` and `Cafe`, and both round-trip to
`DRIFT: none`. `person`/`people` stay distinct; `user_id`/`userId`/
`user_name` stay distinct.

**Enumerations held byte for byte, apart from F4.** Values containing single
quotes, double quotes, backticks, backslashes (including a trailing one and
`\\`), commas, parentheses, injection-shaped payloads (`x'),('injected`,
`z'; drop table t; --`), an empty member, 300 members, a 250-character
member, and BMP Unicode (`naïve`, `日本語`, `Ω`, combining marks) all came
back byte-identical to what the server stored, each confirmed by
round-tripping the library's value through an `INSERT`.

**The CLI is well-behaved on bad input.** Exit codes are meaningful (2 =
usage, 1 = runtime), messages are specific, connection failures are fast:

```
malformed conn (no scheme)    exit=1  schemata: 'localhost/db' does not name a supported engine
malformed conn (no db)        exit=1  expected <engine>://<user>@<host>[:<port>]/<database>
mysql wrong password    47ms  exit=1  Access denied ... (using password: YES) (mysql 1045)
mysql nonexistent db    47ms  exit=1  Unknown database 'no_such_db_xyz' (mysql 1049)
mysql wrong port       4117ms exit=1  Can't connect to MySQL server on 'localhost:3399' (10061) (mysql 2003)
out dir is a file             exit=1  could not create 'sq/paths.db': Cannot create a file when that file already exists.
out dir missing parents       exit=0  (creates them)
--version                     exit=0  0.1.0
```

`--dry-run` combined with `--namespace`, `--context` and `--custom-hooks`
listed 11 files and wrote none (`Test-Path .\dryout` -> `False`), including
when pointed at an unwritable path. The password is genuinely never accepted
on the command line.

**Package consumption from a path with a space works.** `C:\...\consumer with
space\` configured, built and ran a SQLite-only app with no MySQL/MariaDB DLLs
on `PATH` at runtime -- once F6 is worked around by supplying the hints.

---

## Attribution -- server behaviour, not library defects

Recorded so they are not mistaken for findings.

- MySQL and MariaDB both strip trailing spaces from `ENUM` members
  (`'trail '` -> `'trail'`); the library correctly reports what was stored.
- MySQL refuses case-only-duplicate `ENUM` members (`Column 'v' has
  duplicated value 'Value' in ENUM`), and both MySQL and SQLite fold case in
  column names, so case-only collisions cannot be constructed here.
- **Astral characters in `ENUM` values cannot be read back by anyone.**
  `information_schema.COLUMNS.COLUMN_TYPE` is utf8mb3 on both servers and
  `SHOW CREATE TABLE` agrees, so both report `enum('plain','emoji?')` while
  the column genuinely holds the emoji (insert + select returns
  `b'emoji\xf0\x9f\x98\x80'`). The library reads `emoji?`, scaffolds
  `one_of({"plain", "emoji?"})`, and -- because the scaffolder and differ
  share a reader -- reports `DRIFT: none`. The round trip closes but the model
  is silently wrong about reality, and deploying it to a fresh database would
  create an enumeration that cannot hold the existing rows. A server
  limitation with a library consequence worth a documented warning.

---

## Not reached

- `--custom-hooks` only via `--dry-run`; no `.inl` files were created and
  compiled.
- The query and DML layer entirely: `include()`, the materialiser, the
  tracker, the pool.
- `ensure_schema` against the hostile schemas. Only `verify_schema` was used
  on production databases, and `ensure_schema` on scratch only for the
  invalid-UTF-8 case. Whether *repair* statements for hostile names are
  correctly quoted is untested.
- Case-only collisions are untestable on this machine (MySQL on Windows folds
  table-name case; both fold column-name case). On Linux MySQL with
  `lower_case_table_names=0` two tables differing only in case are possible.
- A second compiler. All C++ results are MSVC 19.51 only. Raw UTF-8 without a
  BOM is the one place GCC/Clang, or MSVC with `/source-charset:.1252`, would
  plausibly differ.
- `collation_problem()` and the collation round trip were not probed.

---

## Cleanup

All `schemata_test_f_*` databases dropped from both servers. Production
databases identical to the opening baseline:

```
mysql hbw_*/test: IDENTICAL to baseline
maria hbw_*/test: IDENTICAL to baseline
OVERALL: UNCHANGED

hbw_accounts 14 | hbw_admin_dashboard 6 | hbw_characters 14 | hbw_commerce 4
hbw_logistics 22 | hbw_q224_control 2 | hbw_world 82 | test db objects: 0
```

No `__schemata_meta` in any `hbw_*` database or in `test`, confirming
`verify_schema` does not write.
