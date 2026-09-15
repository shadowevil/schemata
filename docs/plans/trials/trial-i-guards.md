# Trial I -- value guards, identifiers, the scaffolder, and packaging

Round 3. An adversarial trial aimed at round 2's own fixes -- the tier-1 NaN
bind refusal (efb7aff), the tier-2 UTF-8 identifier validation, floating
comparand guard and scaffolder self-checks (5e8356d), the tier-3 C++
keyword/macro escaping and per-archive packaging (cfd9abd), and the tier-4
non-ASCII escaping, `--namespace`/`--context` validation and `find()` runtime
comparand guard (00f5f8b) -- on the principle that new code is the least tested
code. Everything runs against the **installed package** at
`round3/stage`, consumed with `find_package(Schemata CONFIG REQUIRED)` and a
`CMAKE_PREFIX_PATH`, public headers only.

Three linked guard programs (`v01_nonfinite.cpp`, `v03_identifier.cpp`,
`v04_keyguard.cpp`), a scaffold compile-and-validate harness over 19 hostile
SQLite schemas (`i/scaf/`, each output compiled under `/W4 /WX` with
`<windows.h>` included first and its `make_*_model()` run through `validate()`),
a packaging matrix (`i/pkg/`), and a set of CLI invocations against the
installed `stage/bin/schemata.exe`. Toolchain: MSVC 19.51.36257 (cl
14.51.36231) via Visual Studio 18 2026, CMake 4.3.0-rc1 + Ninja, Windows 11
26200. Engines: SQLite (the amalgamation vendored in the package), MySQL 8.4.8
on 127.0.0.1:3306, MariaDB 12.3.3 on 127.0.0.1:3307.

Six findings. **All six are confirmed statically against the source.** Two are
build breaks the scaffolder reports success on (I1, I2), one is a
standard-library escaping gap (I3), one is a query-comparand divergence the NaN
bind guard introduced (I4), one is a `find()`/`where()` disagreement the
item-25 fix did not actually close for unsigned keys (I5), and one is a
packaging/CLI runtime-dependency hole (I6). The larger half of what round 2
changed was attacked and held; that is recorded at the end.

---

## I1. The scaffolder writes a column's collation into the generated model factory unescaped and unchecked -- a build break, and a code-injection channel from database metadata

**Build break / code injection (schema-supplied). All engines; demonstrated on
SQLite, where a collation name is an arbitrary string.**

Round 2's item 13 reworked `guard_generatable` to run `identifier_problem()`
over every table, column, index and foreign-key name and the `one_of()` rule
over every enumeration, "so it reported success on databases whose model
`validate()` immediately refuses". Round 2's item 23 stopped `--namespace` and
`--context` being "pasted into the generated C++ unvalidated". Both passed over
the one string that is read from the database, reaches the generated source,
**and is written there raw**: a column's collation.

`.collation("...")` inside the entity's `describe()` is escaped with
`cpp_literal`. The collation emitted into the model factory
`make_<ctx>_model()` is not, and no rule is ever run over it. Three
demonstrations, all from SQLite databases whose collations were registered by
an ordinary application (`sqlite3_create_collation`) and referenced with
`COLLATE "<name>"`:

**(a) A benign non-bare-word collation -- the scaffolder reports success on a
model its own rules reject** (`i/scaf/dbs/s06_collation.db`, collation
`my-coll`):

```
$ schemata scaffold --from sqlite:dbs/s06_collation.db --out gen/s06_collation
scaffolded 1 table(s) into gen/s06_collation        <- exit 0

# compiling the output and running make_schema_model():
s06_collation: THREW schemata: collation alias 'my-coll' for sqlite: collation
  name 'my-coll' is not a bare word; letters, digits and underscores only
```

`Collations::add` refuses anything that is not a bare word (it is the injection
surface, `src/model/model.cpp:260-271`), so the generated factory throws the
moment it is called -- the exact "emits a model its own rules reject" shape
item 13 set out to close.

**(b) A newline in the collation -- the generated header does not compile**
(`i/scaf/dbs/s08_collation_newline.db`):

```
gen/s08_collation_newline/Schema.h(41): error C2001: newline in string literal
gen/s08_collation_newline/Schema.h(42): error C2144: syntax error: 'int' should be preceded by ')'
```

The factory line came out as
`m.collation("nl<LF>int injected2 = 2;", schemata::Dialect::sqlite, ...)` --
the raw newline breaks the literal.

**(c) A crafted collation -- arbitrary C++ compiled and executed inside
`make_schema_model()`** (`i/scaf/dbs/s07b_inject_runs.db`, collation
`NOCASE", schemata::Dialect::sqlite, "NOCASE"); std::puts("INJECTED: ..."); //`):

```
gen/s07b_inject_runs/Schema.h:
  m.collation("NOCASE", schemata::Dialect::sqlite, "NOCASE"); std::puts("INJECTED:
    statement from a SQLite collation name ran inside make_schema_model()"); //", ...);

# the compiled harness, run:
INJECTED: statement from a SQLite collation name ran inside make_schema_model()
```

The scaffold reported success (exit 0) in every case.

**Confirmed in source.** `src/scaffold/emit.cpp:392-394` escapes the entity's
own clause -- `out += std::format(".collation(\"{}\")", cpp_literal(collation))`
-- but the factory emission at `src/scaffold/emit.cpp:910-913` and the
commented-out neighbours at `:917-922` interpolate the collation raw:
`m.collation(\"{0}\", schemata::Dialect::{1}, \"{0}\")`. `guard_generatable`
(`src/scaffold/emit.cpp:556-644`) checks table/column/index/foreign-key names
and `one_of()` values but never calls `collation_problem()` on the collations
it is about to emit, so neither the non-bare-word case nor the quote/newline
case is caught. This is the same class as F2/item 13 and F5/item 23, in the
function both fixes edited.

**Fix.** In `guard_generatable`, run `collation_problem()` over every
`deliberate_collation` the emit will write (it already collects them), refusing
with the same message shape as the name checks; and pass the collation through
`cpp_literal` at `emit.cpp:910-921` as the entity clause already does. The
bare-word rule alone closes the injection, since a bare word cannot carry a
quote, a newline or a `);`.

---

## I2. Two generated entities whose names differ only in case overwrite each other on a case-insensitive filesystem, and the collision guard does not see it

**Build break / silent loss of one table's mapping. All engines; the platform
this ships on (Windows, macOS) is where it bites.**

The scaffold's collision guard (commit 8e1c661, "Refuse a schema the scaffolder
cannot turn into distinct C++") compares entity names with exact string
equality. Two names that differ only in case are distinct C++ identifiers, so
the guard passes them -- but `<Name>.h` and `<name>.h` are the **same file** on
NTFS, so writing both silently drops one, and the context header then includes,
declares and registers an entity whose struct is no longer there.

`i/scaf/dbs/s17_plural_case.db` -- tables `order_items` and `orderitems`, a
plural/singular pair an ordinary schema can hold:

```
$ schemata scaffold --from sqlite:dbs/s17_plural_case.db --out gen/s17_plural_case
  gen/s17_plural_case\OrderItem.h        <- order_items -> "OrderItem"
  gen/s17_plural_case\Orderitem.h        <- orderitems  -> "Orderitem"
scaffolded 2 table(s) into gen/s17_plural_case          <- exit 0

# on disk afterwards:
OrderItem.h   Schema.h                                  <- only ONE entity file

# Schema.h still references both:
#include "OrderItem.h"
#include "Orderitem.h"                                  <- same file
    m.add<model::OrderItem>();
    m.add<model::Orderitem>();

# compiling it:
gen/s17_plural_case/Schema.h(18): error C2039: 'OrderItem': is not a member of 'model'
```

Same outcome for `--context user` beside a `users` table (entity `User.h`
overwrites context `user.h`, `i/scaf/dbs/s03_ctx_case.db`), for a table named
`é` beside a column-safe `u0000e9` where the round-2 escape yields `U0000E9` vs
`U0000e9` (`i/scaf/dbs/s02_escape_case.db`), and for two tables `ab_c`/`abc`
(`i/scaf/dbs/s01_casefile.db`). Every one scaffolds with exit 0 and then does
not compile.

**Confirmed in source.** `guard_generatable` keys its entity map on the exact
string (`src/scaffold/emit.cpp:603-611`, `entities.emplace(name, ...)`) and
tests the context clash with `if (name == options.context)`
(`src/scaffold/emit.cpp:612`). `entity_name`/`identifier`
(`src/scaffold/emit.cpp:648-690`) preserve case, and each entity is written to
`<name>.h` (`:770`, `:928`). Nothing folds case, so a collision that exists
only on a case-insensitive filesystem is invisible to a guard whose entire job
is to prevent one file from silently overwriting another -- the case its own
doc comment describes at `:452-457`.

**Fix.** Key the collision map (entities and the context name) on a
case-folded copy of the name, and report the clash with both original
spellings, exactly as the exact-match path already does. This is the platform
where the scaffolder runs.

---

## I3. The reserved-macro list omits standard-library macros it claims to cover, so a column named `EDOM`, `ERANGE`, `INT_MAX` or `CHAR_BIT` generates a header that does not compile

**Build break. All engines.**

Round 2's item 16 added a macro set to the keyword escaper, documented as
covering "the C and C++ standard libraries, `<windows.h>` and the compilers'
non-strict predefines". The standard-library half is materially incomplete: it
lists `errno`, `EOF`, `NULL`, `RAND_MAX`, `SEEK_*` but not the `<cerrno>` and
`<climits>` macros that `<string>` and `<cstdint>` -- both included by every
generated header -- pull in transitively.

`i/scaf/dbs/s18_stdmacros.db`, columns `EDOM`, `ERANGE`, `INT_MAX`, `CHAR_BIT`,
scaffolded (exit 0) and compiled **without `<windows.h>`**, only the standard
headers the generated file itself includes, `/W4 /WX`:

```
gen/s18_stdmacros/T.h(17): error C2059: syntax error: 'constant'   <- EDOM
gen/s18_stdmacros/T.h(18): error C2059: syntax error: 'constant'   <- ERANGE
gen/s18_stdmacros/T.h(19): error C2059: syntax error: 'constant'   <- INT_MAX
gen/s18_stdmacros/T.h(20): error C2059: syntax error: 'constant'   <- CHAR_BIT
```

(`SEEK_SET` in the same table came out `SEEK_SET_` -- it is on the list.)

With `<windows.h>` included first, as the prompt requires every scaffold output
to tolerate, a further set breaks that are object-like macros in `<windows.h>`
but absent from the list: `ABSOLUTE`, `RELATIVE`, `TRANSPARENT`, `OPAQUE`,
`DOMAIN`, `OVERFLOW`, `UNDERFLOW`, `CALLBACK`, `WINAPI`, and the **upper-case**
`FAR`/`NEAR`/`PASCAL` -- the list has only the lower-case `far`/`near`/`pascal`,
though `<windef.h>` defines both cases (`i/scaf/dbs/s05b_macros.db`, columns
`T01`..`T30`, each its own header):

```
gen/s05b_macros/T08.h(17): error C2059: syntax error: 'constant'   <- OVERFLOW
gen/s05b_macros/T13.h(17): error C2226: syntax error: unexpected type 'std::optional<int64_t>'   <- FAR (expands to empty)
gen/s05b_macros/T16.h(17): error C2059: syntax error: '{'          <- CALLBACK (expands to __stdcall)
```

**Confirmed in source.** The set at `src/scaffold/emit.cpp:114-135` has no
`EDOM`/`ERANGE`/`INT_MAX`/`CHAR_BIT`/`SIZE_MAX` in its "C and C++ standard
libraries" block, and no `DOMAIN`/`OVERFLOW`/`ABSOLUTE`/`CALLBACK`/`WINAPI`/
upper-case `FAR`/`NEAR`/`PASCAL` in its `<windows.h>` block; `is_reserved`
(`:139`) consults only `keywords()` and this set. The design deliberately does
not claim completeness for arbitrary consumer macros, but the standard-library
omissions fall inside the scope it *does* claim, and break with no consumer
header at all.

**Fix.** Add the `<cerrno>`/`<climits>`/`<cstdio>` macros the block already
means to cover (`EDOM`, `ERANGE`, `INT_MAX`, `UINT_MAX`, `LONG_MAX`, `CHAR_BIT`,
`SIZE_MAX`, `SEEK_*` are present but the errno/limits ones are not), the
upper-case `FAR`/`NEAR`/`PASCAL`, and the common `<windows.h>` GDI/error macros
(`ABSOLUTE`, `RELATIVE`, `TRANSPARENT`, `OPAQUE`, `DOMAIN`, `OVERFLOW`,
`UNDERFLOW`, `CALLBACK`, `WINAPI`). The list stays a best-effort set, but a
best-effort set should at least cover the standard library its comment names.

---

## I4. The NaN/infinity bind guard fires on query comparands too, so a filter using an infinite bound throws on SQLite while it runs on the MySQL family

**Silent divergence / misleading message. SQLite only; MySQL and MariaDB accept
the same comparand.**

Round 2's item 8 made `SQLiteStatement::bind(double)` refuse any non-finite
value, so a NaN is not silently stored as NULL. That `bind` is also the path
every query comparand, `from_sql` parameter and `execute_sql` parameter takes,
and nothing there is being stored -- yet the same refusal fires, with a message
that talks about storage.

`v01_nonfinite.cpp`, a `double` column `d` holding `1.5`:

```
                                   sqlite                              mysql   mariadb
where(d < +inf).count()            THREW "positive infinity cannot     OK 1    OK 1
                                    be stored in a SQLite REAL column"
where(d == NaN).count()            THREW "NaN cannot be stored ..."    OK 0    OK 0
from_sql "... WHERE d > ?" (-inf)  THREW "negative infinity cannot     OK 1    OK 1
                                    be stored ..."
```

`where(d < +inf)` is a perfectly ordinary "everything finite" filter, and
`where(d == NaN)` is a well-defined "match nothing" that the servers answer
correctly (0 rows). On SQLite both are refused, with an error insisting the
value "cannot be stored in a SQLite REAL column" though the statement is a
`SELECT` that stores nothing. So a query that runs on two of the three engines
throws on the third, and the message points the caller at a column they are not
writing to.

**Confirmed in source.** `src/drivers/sqlite/sqlite_driver.cpp:129-152` guards
`bind(double)` unconditionally on `!std::isfinite(value)`, and `bind_params`
(`src/query/query.cpp:47-48`) routes every real-valued comparand and raw-SQL
parameter through that same `bind`. There is no separate path for a value that
is being compared rather than stored, and the message is written only for the
storage case.

**Fix.** The storage refusal is right and should stay. Either bind non-finite
comparands as they are (the servers accept them in a comparison, and `= NaN`
harmlessly matches nothing), or route storage binds and parameter binds through
distinct entry points so the refusal -- and its message -- apply only where a
value is actually being written to a column.

---

## I5. `find()` still disagrees with `where()` on an unsigned key: it refuses a valid uint64 key the row genuinely has, and silently matches nothing for an out-of-range one

**Blocked work + find()/where() inconsistency. MySQL, MariaDB (unsigned keys);
the item-25 guard runs on the wrong value.**

Round 2's item 25 added `require_key_matches` so that `find<T>(k)` and
`where(col == k)` "disagree about nothing". They still do, because the guard
runs *after* `to_key_value` has already collapsed the key: any integral key is
cast to `std::int64_t` before the guard ever sees it, so a `std::uint64_t`
above 2^63 is judged as the negative int64 it wrapped to.

`v04_keyguard.cpp`, a `std::uint64_t` primary-key column `bigs.id`, seeded with
`id = 2^63 + 5 = 9223372036854775813` (a valid `BIGINT UNSIGNED`):

```
=== mysql (identical on mariadb) ===
where(BigS::id == big).first()   -> OK found label=big-row     <- correct
find<BigS>(big)                  -> THREW "the value compared against this
                                    column does not fit its type, and narrowing
                                    it would change the query's meaning ..."
```

`where()` binds the unsigned value, finds the row, and is right. `find()` --
the same key, the same column -- refuses it with a message claiming it does not
fit, though it fits the column exactly and the row is right there. A uint64
primary key at or above 2^63 cannot be fetched by `find()` at all.

The mirror case, an `int64` column with a `uint64` literal above its range,
reproduces the *original* item-25 bug that was declared fixed:

```
where(SignS::id == umax) [int64 col]   -> THREW (correctly out of range)
find<SignS>(umax)                      -> OK nullopt   <- silently "not there"
```

`where()` raises; `find()` quietly returns `nullopt`, "which looks exactly like
a row that is not there" -- the sentence item 25's own commit uses to describe
what it set out to eliminate.

**Confirmed in source.** `Context::to_key_value`
(`include/schemata/context/context.h:419-434`) casts every integral key with
`static_cast<std::int64_t>(key)` (`:425-426`), so `9223372036854775813u`
becomes `-9223372036854775803` before anything checks it. `require_key_matches`
(`include/schemata/sql/expr.h:442-468`) then sees `int64_t` storage
(`:456-457`) and calls `require_key_representable(type, key.as_int64())` on the
wrapped value -- for a `uint64` column that is `std::in_range<uint64_t>(negative)
== false`, hence the false "does not fit". The `where()` path never loses the
type: `operand_value<std::uint64_t>` (`expr.h:474-486`) runs
`require_representable<uint64_t, uint64_t>` on the true value and passes it. The
guard added for item 25 is applied to a value `to_key_value` has already
corrupted.

**Fix.** Preserve the unsigned key: in `to_key_value` carry a `std::uint64_t`
into `Value{std::uint64_t}` rather than casting through `int64_t` (Value already
has the alternative), so `require_key_matches` judges the real value and the
`where()` and `find()` paths agree.

---

## I6. Packaging and CLI: the installed `schemata.exe` cannot start without `libmysql.dll`, and a `--namespace` that shadows `std` or `schemata` generates a header that does not compile

**Usability / packaging. All engines.**

Two smaller gaps in the shipped package. The component split (item 19) itself
held -- that is recorded under "What held".

**(a) `stage/bin/schemata.exe` fails to launch without Oracle's `libmysql.dll`
on `PATH`**, even for `--version` or a SQLite-only scaffold, and MariaDB's own
DLLs do not satisfy it:

```
PATH = system32 only                    -> exit 0xC0000135 (STATUS_DLL_NOT_FOUND), no output
PATH += MariaDB 12.3\bin                 -> exit 0xC0000135 (still missing libmysql.dll)
PATH += MySQL 8.4\bin                     -> exit 0, prints 0.1.0
```

The CLI links every engine archive, so it carries a hard dynamic dependency on
`libmysql.dll` (dumpbin: `libmysql.dll`), which the package neither bundles nor
documents. On any machine without the MySQL client on `PATH` the tool dies with
a bare Windows error code and no message -- including a user who only wants to
scaffold a SQLite file.

**(b) `--namespace` accepts a `::`-separated identifier list but not a segment
that shadows a namespace the generated code depends on.** `guard_option_names`
validates each segment as a plain identifier, so `app::std` and `app::schemata`
pass, and then the generated struct headers -- which write `std::int64_t`,
`std::optional`, `schemata::Blob`, `schemata::timestamp` unqualified from the
root -- bind those names inside the caller's namespace:

```
--namespace app::std       gen/.../Model.h: error C2039: 'int64_t' is not a member of 'app::std'
--namespace app::schemata  gen/.../Widget.h: error C2039: 'Blob' is not a member of 'app::schemata'
--namespace schemata       gen/.../Entity.h: error C2990: 'schemata::Entity': non-class template
                              has already been declared as a class template
```

Exit 0 in each case, output does not compile. This is the residue of item 23:
the argument is validated for syntax but not for the two names the generated
code will look up unqualified.

**Confirmed in source.** (a) The scaffold target links `sch_mysql` (and thus
`libmysql`) unconditionally; the install ships no client DLL and
`tests/consumer/CMakeLists.txt` only runs `--version`, which needs the DLL
present to exit 0. (b) `guard_option_names`
(`src/scaffold/emit.cpp:513-554`) checks each namespace segment with
`is_usable_identifier` only; the generated headers reference `std::` and
`schemata::` from the root inside `namespace <ns> {` (`emit.cpp:728-771` opens
the namespace around members that name `schemata::Blob`/`schemata::timestamp`
via `cpp_type`, `:692-719`).

**Fix.** (a) Either static-link the CLI's client dependency, or install the
client DLLs beside `schemata.exe`, or document the `PATH` requirement in the
package and fail with a message rather than a bare load error. (b) Refuse a
`--namespace` whose segment set intersects `{std, schemata}`, or qualify the
generated references as `::std::`/`::schemata::` so a shadowing namespace cannot
capture them.

---

## Suspicions I could not turn into a reproduced defect

- **`to_key_value` on a `double` key that is a whole number out of the double's
  exact-integer range.** `find<T>(9007199254740993.0)` against an `int64` key
  rounds to `9007199254740992.0` before the guard, but the guard accepts it
  (it is finite, whole and in range) and the column stores the same rounded
  value, so the lookup is self-consistent and I could not make it return a
  wrong row. Recorded because it shares I5's root cause and may bite a column
  whose stored values are not themselves rounded.
- **Non-character code points and U+FEFF in identifiers.** `identifier_problem`
  accepts U+FEFF (BOM) and the non-characters U+FFFE, U+FDD0 (v03). All are
  valid BMP, stored and described identically by every engine, so I found no
  drift; noted only because they are the kind of thing a stricter validator
  might refuse.

## Behaviour attributable to the servers or the compiler, not the library

- SQLite refuses to *store* a `uint64` above 2^63 (its own signed-64-bit
  integer), so I5's uint64-key case is a MySQL/MariaDB phenomenon; on SQLite the
  storage refusal fires first and the row cannot exist. That refusal is correct
  and is the library relaying an engine limit.
- MySQL and MariaDB both reject NaN/+-inf on a real column with error 1264
  (`v01`), independent of Schemata's own guard; the SQLite guard exists because
  SQLite alone would have stored NaN as NULL.

## What held, and how hard it was pushed

- **The UTF-8 identifier validation (item 11) is airtight.** `v03` put overlong
  `/` (`C0 AF`) and NUL (`C0 80`), a lone surrogate (`ED A0 80`), a CESU-8
  surrogate pair for an emoji, a lone continuation byte, a truncated 3-byte
  lead, a 5-byte lead (`F8`), an embedded NUL, and astral characters through
  `identifier_problem`. Every ill-formed sequence was refused with a precise,
  byte-offset message on both dialects; the astral guard fired on MySQL and
  passed on SQLite as designed; and character counting stayed exact at the
  64-character boundary for two-byte (`é`) and four-byte (emoji) characters and
  for a 64-ascii + 1-astral name (reported as 65). No bypass found.
- **The `find()` comparand guard closes the fractional and out-of-range cases it
  was built for.** `find<T>(1.5)`, `find<T>(NaN)`, `find<T>(+inf)` and
  out-of-range *signed* integers are all refused with the same messages as
  `where()`. Only the `uint64`/`to_key_value` seam (I5) slips past.
- **The floating comparand guard (item 12) holds for narrowing.**
  `col(&f32) == 1e-300` (narrows to zero) and `== 1e308` (narrows to infinity)
  are refused; `set(&f32, 1e-300)` and `Query::update(set(...))` refuse the same
  way, so the bulk-write path shares the guard. NaN passes the guard and is then
  caught at bind on every engine.
- **The NaN storage refusal (item 8) works on every write path.** `v01` drove
  NaN and +-inf through `save_changes()` insert, `Query::update(set(...))`,
  `execute_sql` parameters and an `optional<double>` column; SQLite refused at
  bind, the MySQL family with 1264, and the seed row survived every attempt
  unchanged. (The over-reach onto *read* comparands is I4.)
- **The keyword/macro escaping holds for everything on the list.** `near`,
  `far`, `IN`, `OUT`, `OPTIONAL`, `CONST`, `DELETE`, `ERROR`, `TRUE`, `NULL`,
  `interface`, `small`, `min`, `max` and the contextual `final`/`override`/
  `import`/`module` (which are legal member names) all came out correctly, and
  reserved-form members like `_Upper`, `__`, `a__b` and a leading-digit `1st`
  scaffolded and compiled. Only the macros genuinely absent from the list break
  (I3).
- **The non-ASCII per-code-point escaping (item 22) holds.** A two-character CJK
  name no longer collapses to `______`; distinct code points produce distinct
  `uXXXXXX` members, and NFC/NFD variants stay distinct. The only fallout is the
  case-insensitive-filename collision when two escapes differ solely in hex-digit
  case (I2), which is a filesystem property rather than a mangling one.
- **The packaging component split (item 19) works.** Against the installed
  stage with no client roots supplied: `COMPONENTS sqlite` and `COMPONENTS core`
  configure and build without MySQL or MariaDB present; `COMPONENTS mysql`/
  `mariadb` correctly require their own client; `find_package` twice in one
  project (sqlite then mysql) accumulates both targets and builds; a wrong-case
  `Sqlite` and an unknown `bogus` fail with a clear message naming what the
  package was built with and the case hint; a Release consumer builds and runs
  against the Debug-only install. No unrequested engine's targets file is read.
- **The CLI prefix and password handling (item 27) hold.** Every runtime
  failure path -- bad password, unknown database, wrong port, unopenable file,
  unknown engine, empty database -- prints exactly one `schemata:` prefix; usage
  errors exit 2, runtime errors exit 1, success 0; a password placed in the
  connection URL is treated as part of the username and never accepted, so the
  password comes only from `SCHEMATA_PASSWORD`.

## Cleanup

The only database created was `schemata_trial_i_v`, on both servers, dropped by
exact name after re-checking the `schemata_trial_i_` prefix. Final check:

```
server 3306: SELECT schema_name ... LIKE 'schemata_trial_i%'  -> (empty)
server 3307: SELECT schema_name ... LIKE 'schemata_trial_i%'  -> (empty)
```

No `hbw_*` schema was read or written by this trial; nothing was pointed at
MariaDB 3307 that writes. All work was done in
`round3/i/`, outside the git tree.
